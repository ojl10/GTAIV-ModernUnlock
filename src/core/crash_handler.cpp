#include "core/crash_handler.hpp"
#include "core/logger.hpp"

#include <windows.h>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace ModernUnlock {

namespace {

LPTOP_LEVEL_EXCEPTION_FILTER g_prevFilter = nullptr;
bool g_installed = false;

void ResolveAddressModuleUtf8(uintptr_t addr, char* outName, size_t outNameSize, uintptr_t& outRva) {
    std::snprintf(outName, outNameSize, "<unknown>");
    outRva = 0;

    HMODULE hMod = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(addr), &hMod) || !hMod) {
        return;
    }

    const uintptr_t modBase = reinterpret_cast<uintptr_t>(hMod);
    outRva = addr - modBase;

    wchar_t widePath[1024]{};
    DWORD len = GetModuleFileNameW(hMod, widePath, static_cast<DWORD>(sizeof(widePath) / sizeof(widePath[0])));
    if (len == 0) {
        return;
    }

    const wchar_t* baseName = widePath;
    for (DWORD i = 0; i < len; ++i) {
        if (widePath[i] == L'\\' || widePath[i] == L'/') {
            baseName = &widePath[i + 1];
        }
    }

    int converted = WideCharToMultiByte(CP_UTF8, 0, baseName, -1, outName, static_cast<int>(outNameSize), nullptr, nullptr);
    if (converted <= 0) {
        std::snprintf(outName, outNameSize, "<unknown>");
    }
}

void EmitEmergencyLine(const char* fmt, ...) {
    char buf[512]{};
    va_list args;
    va_start(args, fmt);
    int n = std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    if (n > 0) {
        buf[sizeof(buf) - 1] = '\0';
        Logger::EmergencyLog(buf);
    }
}

LONG WINAPI CrashFilter(EXCEPTION_POINTERS* ep) {
    if (ep && ep->ExceptionRecord && ep->ContextRecord) {
        const auto* rec = ep->ExceptionRecord;
        const auto* ctx = ep->ContextRecord;

        char modName[260]{};
        uintptr_t rva = 0;
        const uintptr_t faultAddr = reinterpret_cast<uintptr_t>(rec->ExceptionAddress);
        ResolveAddressModuleUtf8(faultAddr, modName, sizeof(modName), rva);

        EmitEmergencyLine("================= UNHANDLED EXCEPTION =================");
        EmitEmergencyLine("Exception Code : 0x%08lX", rec->ExceptionCode);
        EmitEmergencyLine("Fault Address  : 0x%08X (%s + 0x%X)",
                          static_cast<uint32_t>(faultAddr), modName, static_cast<uint32_t>(rva));

        if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && rec->NumberParameters >= 2) {
            const ULONG_PTR op = rec->ExceptionInformation[0];
            const ULONG_PTR target = rec->ExceptionInformation[1];
            const char* opStr = "UNKNOWN";
            if (op == 0) opStr = "READ";
            else if (op == 1) opStr = "WRITE";
            else if (op == 8) opStr = "DEP";
            EmitEmergencyLine("AccessViolation: %s at 0x%08lX", opStr, static_cast<unsigned long>(target));
        }

        EmitEmergencyLine("Registers      : EAX=0x%08lX EBX=0x%08lX ECX=0x%08lX EDX=0x%08lX",
                          ctx->Eax, ctx->Ebx, ctx->Ecx, ctx->Edx);
        EmitEmergencyLine("                 ESI=0x%08lX EDI=0x%08lX EBP=0x%08lX ESP=0x%08lX EIP=0x%08lX",
                          ctx->Esi, ctx->Edi, ctx->Ebp, ctx->Esp, ctx->Eip);

        using CaptureStackBackTraceFn = USHORT(WINAPI*)(ULONG, ULONG, PVOID*, PULONG);
        auto captureBackTrace = reinterpret_cast<CaptureStackBackTraceFn>(
            reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "RtlCaptureStackBackTrace")));
        if (!captureBackTrace) {
            captureBackTrace = reinterpret_cast<CaptureStackBackTraceFn>(
                reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlCaptureStackBackTrace")));
        }

        if (captureBackTrace) {
            void* frames[16]{};
            USHORT frameCount = captureBackTrace(0, 16, frames, nullptr);
            EmitEmergencyLine("Stack Frames   : (%u captured)", static_cast<unsigned>(frameCount));
            for (USHORT i = 0; i < frameCount; ++i) {
                const uintptr_t frameAddr = reinterpret_cast<uintptr_t>(frames[i]);
                char frameMod[260]{};
                uintptr_t frameRva = 0;
                ResolveAddressModuleUtf8(frameAddr, frameMod, sizeof(frameMod), frameRva);
                EmitEmergencyLine("  [%02u] 0x%08X (%s + 0x%X)",
                                  static_cast<unsigned>(i),
                                  static_cast<uint32_t>(frameAddr),
                                  frameMod,
                                  static_cast<uint32_t>(frameRva));
            }
        }

        VasSnapshot vas = QueryProcessVas();
        EmitEmergencyLine("32-bit VAS     : Free=%llu MB | LargestContiguousBlock=%llu MB",
                          static_cast<unsigned long long>(vas.totalFreeMB),
                          static_cast<unsigned long long>(vas.largestFreeBlockMB));
        if (vas.totalFreeMB < 256 || vas.largestFreeBlockMB < 64) {
            EmitEmergencyLine("HINT: 32-bit Virtual Address Space exhaustion detected! Try lowering Texture Quality or ExpandStreamingArenaMB.");
        }
        EmitEmergencyLine("=======================================================");
    }

    if (g_prevFilter) {
        return g_prevFilter(ep);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

} // namespace

VasSnapshot QueryProcessVas() {
    uint64_t totalFree = 0;
    uint64_t largestFree = 0;

    MEMORY_BASIC_INFORMATION mbi{};
    uintptr_t addr = 0;
    while (VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof(mbi)) == sizeof(mbi)) {
        if (mbi.State == MEM_FREE) {
            totalFree += mbi.RegionSize;
            largestFree = std::max<uint64_t>(largestFree, mbi.RegionSize);
        }
        uintptr_t next = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (next <= addr) break;
        addr = next;
    }

    return { totalFree / (1024ull * 1024ull), largestFree / (1024ull * 1024ull) };
}

void InstallCrashHandler() {
    if (!g_installed) {
        g_prevFilter = SetUnhandledExceptionFilter(CrashFilter);
        g_installed = true;
        LOG_INFO("Crash handler installed (UnhandledExceptionFilter)");
    }
}

void RemoveCrashHandler() {
    if (g_installed) {
        SetUnhandledExceptionFilter(g_prevFilter);
        g_prevFilter = nullptr;
        g_installed = false;
    }
}

} // namespace ModernUnlock
