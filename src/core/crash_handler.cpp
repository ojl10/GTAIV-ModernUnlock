#include "core/crash_handler.hpp"
#include "core/hook.hpp"
#include "core/logger.hpp"
#include "core/paths.hpp"

#include <windows.h>
#include <dbghelp.h>
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <iterator>

namespace ModernUnlock {

namespace {

using SetFilterFn = LPTOP_LEVEL_EXCEPTION_FILTER(WINAPI*)(LPTOP_LEVEL_EXCEPTION_FILTER);
using MiniDumpWriteDumpFn = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE,
                                          PMINIDUMP_EXCEPTION_INFORMATION, PMINIDUMP_USER_STREAM_INFORMATION,
                                          PMINIDUMP_CALLBACK_INFORMATION);

CrashHandlerOptions g_options;
bool g_installed = false;
LPTOP_LEVEL_EXCEPTION_FILTER g_originalFilter = nullptr;
std::atomic<LPTOP_LEVEL_EXCEPTION_FILTER> g_chain{ nullptr }; // the filter that would be active without this mod
void* g_origIatSetFilter = nullptr;
MiniDumpWriteDumpFn g_writeDump = nullptr;

// The report is written on a thread of its own: the crashed one may have no stack left.
HANDLE g_requestEvent = nullptr;
HANDLE g_doneEvent = nullptr;
HANDLE g_workerThread = nullptr;
std::atomic<EXCEPTION_POINTERS*> g_crashPointers{ nullptr };
std::atomic<DWORD> g_crashThread{ 0 };
std::atomic<bool> g_stopWorker{ false };
CrashInfo g_info;

void ResolveModule(uintptr_t addr, char* outName, size_t outNameSize, uint32_t& outRva) {
    std::snprintf(outName, outNameSize, "<unknown>");
    outRva = 0;

    HMODULE hMod = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(addr), &hMod) || !hMod) {
        return;
    }
    outRva = static_cast<uint32_t>(addr - reinterpret_cast<uintptr_t>(hMod));

    static wchar_t widePath[1024]; // worker thread only
    const DWORD len = GetModuleFileNameW(hMod, widePath, static_cast<DWORD>(std::size(widePath)));
    if (len == 0) return;
    const wchar_t* baseName = widePath;
    for (DWORD i = 0; i < len && widePath[i]; ++i) {
        if (widePath[i] == L'\\' || widePath[i] == L'/') baseName = &widePath[i + 1];
    }
    char full[260]{};
    if (WideCharToMultiByte(CP_UTF8, 0, baseName, -1, full, sizeof(full), nullptr, nullptr) > 0) {
        std::snprintf(outName, outNameSize, "%.*s", static_cast<int>(outNameSize - 1), full);
    }
}

void EmitLine(const char* fmt, ...) {
    char buf[512]{};
    va_list args;
    va_start(args, fmt);
    const int n = std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    if (n > 0) Logger::EmergencyLog(buf);
}

bool IsCommitted(uintptr_t addr, bool executable) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof(mbi)) != sizeof(mbi)) return false;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) return false;
    constexpr DWORD kExec = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return !executable || (mbi.Protect & kExec);
}

// Is `addr` the instruction after a call?
bool IsReturnAddress(uintptr_t addr) {
    if (addr < 0x10000 || !IsCommitted(addr, true) || !IsCommitted(addr - 7, true)) return false;
    const auto* p = reinterpret_cast<const uint8_t*>(addr);
    if (p[-5] == 0xE8) return true;                                       // call rel32
    if (p[-2] == 0xFF && (p[-1] & 0x38) == 0x10 && (p[-1] >> 6) != 1 &&   // call reg / [reg]
        (p[-1] >> 6) != 2) return true;
    if (p[-3] == 0xFF && ((p[-2] & 0xF8) == 0x50 || p[-2] == 0x14)) return true; // call [reg+disp8] / [sib]
    if (p[-4] == 0xFF && p[-3] == 0x54) return true;                      // call [sib+disp8]
    if (p[-6] == 0xFF && (p[-5] == 0x15 || (p[-5] & 0xF8) == 0x90)) return true; // call [abs] / [reg+disp32]
    if (p[-7] == 0xFF && (p[-6] == 0x14 || p[-6] == 0x94)) return true;   // call [index*4+abs]
    return false;
}

// The game is built without frame pointers, so a proper walk needs its symbols. Everything on the stack that
// points right behind a call instruction is listed instead: the real callers are among these, in order.
uint32_t ScanStack(uintptr_t esp, CrashFrame* out, uint32_t maxFrames) {
    uint32_t n = 0;
    uintptr_t page = 0;
    esp &= ~uintptr_t{ 3 };
    for (size_t i = 0; i < 2048 && n < maxFrames; ++i, esp += 4) {
        if ((esp & ~uintptr_t{ 0xFFF }) != page) {
            if (!IsCommitted(esp, false)) break;
            page = esp & ~uintptr_t{ 0xFFF };
        }
        const uintptr_t value = *reinterpret_cast<const uintptr_t*>(esp);
        if (!IsReturnAddress(value)) continue;
        CrashFrame& f = out[n];
        f.address = static_cast<uint32_t>(value);
        ResolveModule(value, f.module, sizeof(f.module), f.rva);
        if (f.rva != 0) ++n; // skip code outside of modules (this mod's own hook stubs)
    }
    return n;
}

bool WriteDumpFile(const wchar_t* prefix, EXCEPTION_POINTERS* ep, DWORD threadId, char* outName, size_t outNameSize) {
    if (!g_writeDump || g_options.dumpFolder.empty()) return false;

    const std::wstring name = std::wstring(prefix) + L"-" + Paths::TimeStampNow() + L".dmp";
    if (!Paths::EnsureFolder(g_options.dumpFolder)) return false;
    HANDLE file = CreateFileW((g_options.dumpFolder + name).c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;

    MINIDUMP_EXCEPTION_INFORMATION mei{};
    mei.ThreadId = threadId;
    mei.ExceptionPointers = ep;
    const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo |
                                                 MiniDumpWithUnloadedModules);
    BOOL ok = g_writeDump(GetCurrentProcess(), GetCurrentProcessId(), file, type, ep ? &mei : nullptr, nullptr, nullptr);
    if (!ok) { // little memory left: the smallest kind may still work
        SetFilePointer(file, 0, nullptr, FILE_BEGIN);
        SetEndOfFile(file);
        ok = g_writeDump(GetCurrentProcess(), GetCurrentProcessId(), file, MiniDumpNormal, ep ? &mei : nullptr, nullptr, nullptr);
    }
    CloseHandle(file);
    if (!ok) {
        DeleteFileW((g_options.dumpFolder + name).c_str());
        return false;
    }
    std::snprintf(outName, outNameSize, "%s", Paths::ToUtf8(name).c_str());
    return true;
}

void ReportCrash(EXCEPTION_POINTERS* ep, DWORD threadId) {
    const EXCEPTION_RECORD* rec = ep->ExceptionRecord;
    const CONTEXT* ctx = ep->ContextRecord;
    CrashInfo& info = g_info;
    info = CrashInfo{};
    info.code = rec->ExceptionCode;
    info.address = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rec->ExceptionAddress));
    info.threadId = threadId;
    ResolveModule(info.address, info.module, sizeof(info.module), info.rva);
    if ((rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION || rec->ExceptionCode == EXCEPTION_IN_PAGE_ERROR) &&
        rec->NumberParameters >= 2) {
        const ULONG_PTR op = rec->ExceptionInformation[0];
        info.access = op == 0 ? AccessKind::Read : op == 1 ? AccessKind::Write : AccessKind::Execute;
        info.accessTarget = static_cast<uint32_t>(rec->ExceptionInformation[1]);
    }
    const VasSnapshot vas = QueryProcessVas();
    info.freeMB = static_cast<uint32_t>(vas.totalFreeMB);
    info.largestMB = static_cast<uint32_t>(vas.largestFreeBlockMB);

    // The essentials first, in case something below fails too.
    EmitLine("================= UNHANDLED EXCEPTION =================");
    EmitLine("Exception Code : 0x%08X", info.code);
    EmitLine("Fault Address  : 0x%08X (%s + 0x%X), thread %u", info.address, info.module, info.rva, info.threadId);
    if (info.access != AccessKind::None) {
        EmitLine("AccessViolation: %s at 0x%08X",
                 info.access == AccessKind::Read ? "READ" : info.access == AccessKind::Write ? "WRITE" : "EXECUTE",
                 info.accessTarget);
    }
    EmitLine("Registers      : EAX=0x%08lX EBX=0x%08lX ECX=0x%08lX EDX=0x%08lX", ctx->Eax, ctx->Ebx, ctx->Ecx, ctx->Edx);
    EmitLine("                 ESI=0x%08lX EDI=0x%08lX EBP=0x%08lX ESP=0x%08lX EIP=0x%08lX",
             ctx->Esi, ctx->Edi, ctx->Ebp, ctx->Esp, ctx->Eip);
    EmitLine("32-bit VAS     : Free=%u MB | LargestContiguousBlock=%u MB", info.freeMB, info.largestMB);
    if (info.freeMB < 256 || info.largestMB < 32) {
        EmitLine("HINT: the game ran out of 32-bit address space. Lower Texture Quality, View Distance or ExpandStreamingArenaMB.");
    }
    if (g_options.onCrash) g_options.onCrash(info);

    info.frameCount = ScanStack(ctx->Esp, info.frames, static_cast<uint32_t>(std::size(info.frames)));
    EmitLine("Return addresses on the stack (%u):", info.frameCount);
    for (uint32_t i = 0; i < info.frameCount; ++i) {
        EmitLine("  [%02u] 0x%08X (%s + 0x%X)", i, info.frames[i].address, info.frames[i].module, info.frames[i].rva);
    }
    if (g_options.onCrash) g_options.onCrash(info);

    if (WriteDumpFile(L"crash", ep, threadId, info.dumpFile, sizeof(info.dumpFile))) {
        EmitLine("Crash dump     : %s", info.dumpFile);
        if (g_options.onDumpWritten) g_options.onDumpWritten(info.dumpFile);
    }
    EmitLine("=======================================================");
}

DWORD WINAPI WorkerThread(void*) {
    while (WaitForSingleObject(g_requestEvent, INFINITE) == WAIT_OBJECT_0 && !g_stopWorker.load()) {
        if (EXCEPTION_POINTERS* ep = g_crashPointers.load(std::memory_order_acquire)) {
            ReportCrash(ep, g_crashThread.load());
        }
        SetEvent(g_doneEvent);
    }
    return 0;
}

LONG WINAPI CrashFilter(EXCEPTION_POINTERS* ep) {
    const DWORD self = GetCurrentThreadId();
    DWORD expected = 0;
    if (g_crashThread.compare_exchange_strong(expected, self)) {
        if (ep && ep->ExceptionRecord && ep->ContextRecord) {
            g_crashPointers.store(ep, std::memory_order_release);
            if (g_workerThread && SetEvent(g_requestEvent)) {
                WaitForSingleObject(g_doneEvent, 30000);
            } else {
                ReportCrash(ep, self);
            }
        }
    } else if (expected == self) {
        // A filter further down the chain calls back into this one: end the loop here.
        return EXCEPTION_CONTINUE_SEARCH;
    } else {
        // A second thread crashed while the first one is being reported: let that finish.
        WaitForSingleObject(g_doneEvent, 30000);
        SetEvent(g_doneEvent);
    }

    const auto next = g_chain.load(std::memory_order_acquire);
    return next && next != &CrashFilter ? next(ep) : EXCEPTION_CONTINUE_SEARCH;
}

LPTOP_LEVEL_EXCEPTION_FILTER WINAPI HookedSetUnhandledExceptionFilter(LPTOP_LEVEL_EXCEPTION_FILTER filter) {
    return g_chain.exchange(filter, std::memory_order_acq_rel);
}

} // namespace

VasSnapshot QueryProcessVas() {
    static const auto range = [] {
        SYSTEM_INFO si{};
        GetSystemInfo(&si);
        return std::pair{ reinterpret_cast<uintptr_t>(si.lpMinimumApplicationAddress),
                          reinterpret_cast<uintptr_t>(si.lpMaximumApplicationAddress) };
    }();

    uint64_t totalFree = 0;
    uint64_t largestFree = 0;
    uint64_t room = 0;
    MEMORY_BASIC_INFORMATION mbi{};
    uintptr_t addr = range.first;
    while (addr < range.second && VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof(mbi)) == sizeof(mbi)) {
        if (mbi.State == MEM_FREE) {
            totalFree += mbi.RegionSize;
            largestFree = std::max<uint64_t>(largestFree, mbi.RegionSize);
        }
        if (mbi.State != MEM_COMMIT) room += mbi.RegionSize;
        const uintptr_t next = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (next <= addr) break;
        addr = next;
    }
    constexpr uint64_t kMB = 1024ull * 1024ull;
    return { totalFree / kMB, largestFree / kMB, room / kMB };
}

void InstallCrashHandler(const CrashHandlerOptions& options) {
    if (g_installed) return;
    g_options = options;

    if (!g_options.dumpFolder.empty()) {
        // Loaded now: a crashing process may not be able to load anything any more.
        if (HMODULE dbghelp = LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
            g_writeDump = reinterpret_cast<MiniDumpWriteDumpFn>(
                reinterpret_cast<void*>(GetProcAddress(dbghelp, "MiniDumpWriteDump")));
        }
        if (!g_writeDump) LOG_WARN("dbghelp.dll unavailable; crashes are logged without a dump file.");
        Paths::PruneFiles(g_options.dumpFolder, L"crash-*.dmp", g_options.keepDumps);
        Paths::PruneFiles(g_options.dumpFolder, L"freeze-*.dmp", g_options.keepDumps);
    }

    g_requestEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_doneEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (g_requestEvent && g_doneEvent) {
        g_stopWorker.store(false);
        g_workerThread = CreateThread(nullptr, 0, &WorkerThread, nullptr, 0, nullptr);
    }

    g_originalFilter = SetUnhandledExceptionFilter(&CrashFilter);
    g_chain.store(g_originalFilter, std::memory_order_release);
    g_origIatSetFilter = HookIAT("kernel32.dll", "SetUnhandledExceptionFilter",
                                 reinterpret_cast<void*>(&HookedSetUnhandledExceptionFilter));
    g_installed = true;
    LOG_INFO("Crash handler installed (%s, dump files %s).",
             g_origIatSetFilter ? "stays ahead of the game's own" : "re-checked every few seconds",
             g_writeDump ? "on" : "off");
}

void ReassertCrashHandler() {
    if (!g_installed || g_crashThread.load(std::memory_order_relaxed) != 0) return;
    const auto previous = SetUnhandledExceptionFilter(&CrashFilter);
    if (previous != &CrashFilter) {
        g_chain.store(previous, std::memory_order_release);
        LOG_DEBUG("Crash handler put back in front of a filter another module had set (0x%08X).",
                  static_cast<uint32_t>(reinterpret_cast<uintptr_t>(previous)));
    }
}

bool WriteHangDump() {
    if (g_crashThread.load(std::memory_order_relaxed) != 0) return false;
    char name[64]{};
    if (!WriteDumpFile(L"freeze", nullptr, 0, name, sizeof(name))) return false;
    LOG_WARN("The game has stopped responding; wrote %s.", name);
    if (g_options.onDumpWritten) g_options.onDumpWritten(name);
    return true;
}

void RemoveCrashHandler() {
    if (!g_installed) return;
    if (g_origIatSetFilter) {
        HookIAT("kernel32.dll", "SetUnhandledExceptionFilter", g_origIatSetFilter);
        g_origIatSetFilter = nullptr;
    }
    SetUnhandledExceptionFilter(g_chain.load());
    g_chain.store(nullptr);
    if (g_workerThread) {
        g_stopWorker.store(true);
        SetEvent(g_requestEvent);
        WaitForSingleObject(g_workerThread, 2000);
        CloseHandle(g_workerThread);
        g_workerThread = nullptr;
    }
    if (g_requestEvent) CloseHandle(g_requestEvent);
    if (g_doneEvent) CloseHandle(g_doneEvent);
    g_requestEvent = g_doneEvent = nullptr;
    g_crashThread.store(0);
    g_crashPointers.store(nullptr);
    g_writeDump = nullptr;
    g_installed = false;
}

} // namespace ModernUnlock
