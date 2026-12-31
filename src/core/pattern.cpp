#include "core/pattern.hpp"

#include <windows.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace ModernUnlock {

namespace {

std::mutex g_writeMutex;
uintptr_t g_testImageBase = 0;

struct PatternByte {
    uint8_t value;
    bool wildcard;
};

std::vector<PatternByte> ParsePattern(const char* str) {
    std::vector<PatternByte> out;
    if (!str) return out;

    const char* p = str;
    while (*p) {
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p) break;

        if (*p == '?') {
            out.push_back({ 0, true });
            while (*p == '?') ++p;
        } else {
            char* end = nullptr;
            unsigned long val = std::strtoul(p, &end, 16);
            if (end == p) {
                ++p;
                continue;
            }
            out.push_back({ static_cast<uint8_t>(val & 0xFF), false });
            p = end;
        }
    }
    return out;
}

bool IsReadableProtection(DWORD protect) {
    if ((protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) {
        return false;
    }
    const DWORD baseProtect = protect & 0xFF;
    return baseProtect == PAGE_READONLY ||
           baseProtect == PAGE_READWRITE ||
           baseProtect == PAGE_WRITECOPY ||
           baseProtect == PAGE_EXECUTE_READ ||
           baseProtect == PAGE_EXECUTE_READWRITE ||
           baseProtect == PAGE_EXECUTE_WRITECOPY;
}

struct ExecRange {
    uintptr_t start;
    size_t size;
};

std::vector<ExecRange> GetExecutableRanges(HMODULE mod) {
    std::vector<ExecRange> ranges;
    if (!mod) return ranges;

    auto base = reinterpret_cast<uintptr_t>(mod);
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return ranges;
    if (dos->e_lfanew < static_cast<LONG>(sizeof(IMAGE_DOS_HEADER)) || dos->e_lfanew > 0x100000) {
        return ranges;
    }

    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return ranges;
    if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) return ranges;

    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        if ((sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0 && sec->Misc.VirtualSize > 0) {
            ranges.push_back({
                base + sec->VirtualAddress,
                static_cast<size_t>(sec->Misc.VirtualSize)
            });
        }
    }

    // Fallback: whole image if no executable section flags found
    if (ranges.empty()) {
        ranges.push_back({ base, static_cast<size_t>(nt->OptionalHeader.SizeOfImage) });
    }
    return ranges;
}

void ScanContiguousSpan(uintptr_t start, size_t size, const std::vector<PatternByte>& pat,
                        std::vector<uintptr_t>& out, bool stopOnFirst) {
    if (pat.empty() || size < pat.size()) return;

    const auto* mem = reinterpret_cast<const uint8_t*>(start);
    const size_t patLen = pat.size();
    const size_t limit = size - patLen;

    for (size_t i = 0; i <= limit; ++i) {
        bool match = true;
        for (size_t j = 0; j < patLen; ++j) {
            if (!pat[j].wildcard && mem[i + j] != pat[j].value) {
                match = false;
                break;
            }
        }
        if (match) {
            out.push_back(start + i);
            if (stopOnFirst) return;
        }
    }
}

void ScanRangeInto(uintptr_t start, size_t size, const std::vector<PatternByte>& pat,
                   std::vector<uintptr_t>& out, bool stopOnFirst) {
    if (!start || pat.empty() || size < pat.size()) return;

    const uintptr_t rangeEnd = (size > (UINTPTR_MAX - start)) ? UINTPTR_MAX : (start + size);
    uintptr_t cur = start;
    uintptr_t spanStart = 0;
    uintptr_t spanEnd = 0;

    while (cur < rangeEnd) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof(mbi)) != sizeof(mbi)) {
            break;
        }

        const uintptr_t regionBase = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t regionEnd = (mbi.RegionSize > (UINTPTR_MAX - regionBase))
                                    ? UINTPTR_MAX
                                    : (regionBase + mbi.RegionSize);
        const uintptr_t clampedStart = std::max(cur, regionBase);
        const uintptr_t clampedEnd = std::min(rangeEnd, regionEnd);

        const bool readable = (mbi.State == MEM_COMMIT) && IsReadableProtection(mbi.Protect);
        if (readable && clampedEnd > clampedStart) {
            if (spanStart == 0) {
                spanStart = clampedStart;
                spanEnd = clampedEnd;
            } else if (clampedStart == spanEnd) {
                spanEnd = clampedEnd;
            } else {
                ScanContiguousSpan(spanStart, spanEnd - spanStart, pat, out, stopOnFirst);
                if (stopOnFirst && !out.empty()) return;
                spanStart = clampedStart;
                spanEnd = clampedEnd;
            }
        } else if (spanStart != 0) {
            ScanContiguousSpan(spanStart, spanEnd - spanStart, pat, out, stopOnFirst);
            if (stopOnFirst && !out.empty()) return;
            spanStart = 0;
            spanEnd = 0;
        }

        if (regionEnd <= cur) break;
        cur = regionEnd;
    }

    if (spanStart != 0) {
        ScanContiguousSpan(spanStart, spanEnd - spanStart, pat, out, stopOnFirst);
    }
}

} // namespace

uintptr_t Pattern::ImageBase() {
    return g_testImageBase ? g_testImageBase : reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
}

void Pattern::SetImageBaseForTesting(uintptr_t base) {
    g_testImageBase = base;
}

uintptr_t Pattern::Find(const char* pattern, intptr_t offset) {
    auto pat = ParsePattern(pattern);
    if (pat.empty()) return 0;

    auto ranges = GetExecutableRanges(reinterpret_cast<HMODULE>(ImageBase()));
    std::vector<uintptr_t> hits;
    for (const auto& r : ranges) {
        ScanRangeInto(r.start, r.size, pat, hits, true);
        if (!hits.empty()) {
            return static_cast<uintptr_t>(static_cast<intptr_t>(hits[0]) + offset);
        }
    }
    return 0;
}

uintptr_t Pattern::FindUnique(const char* pattern, intptr_t offset, size_t* outCount) {
    auto hits = FindAll(pattern);
    if (outCount) {
        *outCount = hits.size();
    }
    if (hits.size() != 1) {
        return 0;
    }
    return static_cast<uintptr_t>(static_cast<intptr_t>(hits[0]) + offset);
}

std::vector<uintptr_t> Pattern::FindAll(const char* pattern) {
    std::vector<uintptr_t> hits;
    auto pat = ParsePattern(pattern);
    if (pat.empty()) return hits;

    auto ranges = GetExecutableRanges(reinterpret_cast<HMODULE>(ImageBase()));
    for (const auto& r : ranges) {
        ScanRangeInto(r.start, r.size, pat, hits, false);
    }
    return hits;
}

uintptr_t Pattern::FindInRange(uintptr_t start, size_t size, const char* pattern, intptr_t offset) {
    auto pat = ParsePattern(pattern);
    if (pat.empty()) return 0;

    std::vector<uintptr_t> hits;
    ScanRangeInto(start, size, pat, hits, true);
    if (hits.empty()) return 0;
    return static_cast<uintptr_t>(static_cast<intptr_t>(hits[0]) + offset);
}

uintptr_t Pattern::ResolveRel32(uintptr_t insnAddr, size_t opSize) {
    int32_t rel = *reinterpret_cast<const int32_t*>(insnAddr + opSize);
    return insnAddr + opSize + sizeof(int32_t) + static_cast<intptr_t>(rel);
}

uintptr_t Pattern::ResolveJccRel32(uintptr_t insnAddr) {
    // 0F 8x <rel32> -> 2-byte opcode + 4-byte displacement
    return ResolveRel32(insnAddr, 2);
}

bool Pattern::WriteBytes(uintptr_t addr, const void* data, size_t size) {
    if (!addr || !data || size == 0) return false;

    std::lock_guard<std::mutex> lock(g_writeMutex);
    DWORD oldProtect = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(addr), size, PAGE_EXECUTE_READWRITE, &oldProtect)) {
        return false;
    }

    std::memcpy(reinterpret_cast<void*>(addr), data, size);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(addr), size);

    DWORD unused = 0;
    VirtualProtect(reinterpret_cast<void*>(addr), size, oldProtect, &unused);
    return true;
}

bool Pattern::WriteNop(uintptr_t addr, size_t size) {
    if (!addr || size == 0) return false;
    std::vector<uint8_t> nops(size, 0x90);
    return WriteBytes(addr, nops.data(), nops.size());
}

bool Pattern::WriteJmp(uintptr_t from, uintptr_t to, size_t padSize) {
    if (!from || !to || padSize < 5) return false;
    std::vector<uint8_t> patch(padSize, 0x90);
    patch[0] = 0xE9;
    int32_t rel = static_cast<int32_t>(to - (from + 5));
    std::memcpy(patch.data() + 1, &rel, sizeof(rel));
    return WriteBytes(from, patch.data(), patch.size());
}

bool Pattern::WriteCall(uintptr_t from, uintptr_t to) {
    if (!from || !to) return false;
    uint8_t patch[5];
    patch[0] = 0xE8;
    int32_t rel = static_cast<int32_t>(to - (from + 5));
    std::memcpy(patch + 1, &rel, sizeof(rel));
    return WriteBytes(from, patch, sizeof(patch));
}

} // namespace ModernUnlock
