#include "core/hook.hpp"
#include "core/pattern.hpp"

#include <windows.h>
#include <cstring>
#include <vector>

namespace ModernUnlock {

namespace {

// Decode x86-32 instructions across the entire stolen slice, relocating E8/E9 rel32 targets
// and rejecting truncated instructions or un-relocatable branches (EB, 70..7F, E0..E3, 0F 80..8F).
bool CopyAndRelocate(uint8_t* dst, uintptr_t srcAddr, size_t len) {
    if (!dst || !srcAddr || len == 0) {
        return false;
    }

    std::memcpy(dst, reinterpret_cast<const void*>(srcAddr), len);

    size_t i = 0;
    while (i < len) {
        bool opSizeOverride = false;
        bool addrSizeOverride = false;
        size_t prefixCount = 0;

        while (i < len && prefixCount < 14) {
            const uint8_t b = dst[i];
            if (b == 0x66) {
                opSizeOverride = true;
                ++i;
                ++prefixCount;
            } else if (b == 0x67) {
                addrSizeOverride = true;
                ++i;
                ++prefixCount;
            } else if (b == 0xF0 || b == 0xF2 || b == 0xF3 ||
                       b == 0x26 || b == 0x2E || b == 0x36 || b == 0x3E || b == 0x64 || b == 0x65) {
                ++i;
                ++prefixCount;
            } else {
                break;
            }
        }

        if (i >= len) {
            return false;
        }

        const uint8_t op = dst[i++];
        const size_t immWordSize = opSizeOverride ? 2 : 4;
        const size_t moffsSize = addrSizeOverride ? 2 : 4;

        auto consumeBytes = [&](size_t count) -> bool {
            if (i + count > len) {
                return false;
            }
            i += count;
            return true;
        };

        auto consumeModRm = [&](uint8_t& outReg) -> bool {
            if (i >= len) {
                return false;
            }
            const uint8_t modrm = dst[i++];
            const uint8_t mod = (modrm >> 6) & 3;
            outReg = (modrm >> 3) & 7;
            const uint8_t rm = modrm & 7;

            size_t dispBytes = 0;
            if (addrSizeOverride) {
                if ((mod == 0 && rm == 6) || mod == 2) {
                    dispBytes = 2;
                } else if (mod == 1) {
                    dispBytes = 1;
                }
            } else {
                if (mod != 3 && rm == 4) {
                    if (i >= len) {
                        return false;
                    }
                    const uint8_t sib = dst[i++];
                    const uint8_t base = sib & 7;
                    if (mod == 0 && base == 5) {
                        dispBytes = 4;
                    }
                }
                if ((mod == 0 && rm == 5) || mod == 2) {
                    dispBytes = 4;
                } else if (mod == 1) {
                    dispBytes = 1;
                }
            }

            return consumeBytes(dispBytes);
        };

        uint8_t reg = 0;

        if (op == 0x0F) {
            if (i >= len) {
                return false;
            }
            const uint8_t op2 = dst[i++];

            // Reject un-relocatable conditional near branches inside stolen bytes
            if (op2 >= 0x80 && op2 <= 0x8F) {
                return false;
            }

            // Two-byte 0F opcodes with no ModR/M
            if (op2 == 0x31 || op2 == 0x77 ||
                op2 == 0xA0 || op2 == 0xA1 || op2 == 0xA2 ||
                op2 == 0xA8 || op2 == 0xA9 ||
                (op2 >= 0xC8 && op2 <= 0xCF)) {
                continue;
            }

            // Two-byte 0F opcodes with ModR/M + imm8
            if (op2 == 0x70 || (op2 >= 0x71 && op2 <= 0x73) ||
                op2 == 0xA4 || op2 == 0xAC || op2 == 0xBA ||
                op2 == 0xC2 || (op2 >= 0xC4 && op2 <= 0xC6)) {
                if (!consumeModRm(reg) || !consumeBytes(1)) {
                    return false;
                }
                continue;
            }

            // Two-byte 0F opcodes with ModR/M only
            if ((op2 >= 0x10 && op2 <= 0x1F) ||
                (op2 >= 0x28 && op2 <= 0x2F) ||
                (op2 >= 0x40 && op2 <= 0x4F) ||
                (op2 >= 0x50 && op2 <= 0x6F) ||
                (op2 >= 0x74 && op2 <= 0x76) ||
                op2 == 0x7E || op2 == 0x7F ||
                (op2 >= 0x90 && op2 <= 0x9F) ||
                op2 == 0xA3 || op2 == 0xA5 || op2 == 0xAB || op2 == 0xAD || op2 == 0xAF ||
                op2 == 0xB0 || op2 == 0xB1 || op2 == 0xB3 ||
                op2 == 0xB6 || op2 == 0xB7 || op2 == 0xBB || op2 == 0xBC || op2 == 0xBD ||
                op2 == 0xBE || op2 == 0xBF ||
                op2 == 0xC0 || op2 == 0xC1 || op2 == 0xC7 ||
                (op2 >= 0xD0 && op2 <= 0xFE)) {
                if (!consumeModRm(reg)) {
                    return false;
                }
                continue;
            }

            // Unknown or 3-byte 0F escape (0F 38 / 0F 3A)
            return false;
        }

        // Reject un-relocatable short branches and far calls/jumps
        if (op == 0xEB || (op >= 0x70 && op <= 0x7F) || (op >= 0xE0 && op <= 0xE3) ||
            op == 0x9A || op == 0xEA) {
            return false;
        }

        // Relocate 32-bit relative CALL (E8) and JMP (E9)
        if (op == 0xE8 || op == 0xE9) {
            if (opSizeOverride || i + 4 > len) {
                return false;
            }
            int32_t oldRel = 0;
            std::memcpy(&oldRel, dst + i, sizeof(oldRel));
            const uintptr_t absTarget = (srcAddr + i + 4) + static_cast<intptr_t>(oldRel);
            const int32_t newRel = static_cast<int32_t>(absTarget - (reinterpret_cast<uintptr_t>(dst + i) + 4));
            std::memcpy(dst + i, &newRel, sizeof(newRel));
            i += 4;
            continue;
        }

        // ALU r/m, r and r, r/m (00..3B low 2 bits)
        if (op < 0x40 && (op & 0x07) <= 3) {
            if (!consumeModRm(reg)) {
                return false;
            }
            continue;
        }

        // ALU AL, imm8 (04, 0C, 14, 1C, 24, 2C, 34, 3C)
        if (op < 0x40 && (op & 0x07) == 4) {
            if (!consumeBytes(1)) {
                return false;
            }
            continue;
        }

        // ALU EAX, imm16/32 (05, 0D, 15, 1D, 25, 2D, 35, 3D)
        if (op < 0x40 && (op & 0x07) == 5) {
            if (!consumeBytes(immWordSize)) {
                return false;
            }
            continue;
        }

        // 1-byte opcodes with no operands
        if ((op < 0x40 && ((op & 0x07) == 6 || (op & 0x07) == 7)) ||
            (op >= 0x40 && op <= 0x61) ||
            (op >= 0x6C && op <= 0x6F) ||
            (op >= 0x90 && op <= 0x9F) ||
            (op >= 0xA4 && op <= 0xA7) ||
            (op >= 0xAA && op <= 0xAF) ||
            op == 0xC3 || op == 0xC9 || op == 0xCB || op == 0xCC || op == 0xCE || op == 0xCF ||
            op == 0xD6 || op == 0xD7 ||
            (op >= 0xEC && op <= 0xEF) ||
            op == 0xF4 || op == 0xF5 || (op >= 0xF8 && op <= 0xFD)) {
            continue;
        }

        // ModR/M-only 1-byte opcodes
        if (op == 0x62 || op == 0x63 ||
            (op >= 0x84 && op <= 0x8F) ||
            op == 0xC4 || op == 0xC5 ||
            (op >= 0xD0 && op <= 0xD3) ||
            (op >= 0xD8 && op <= 0xDF) ||
            op == 0xFE || op == 0xFF) {
            if (!consumeModRm(reg)) {
                return false;
            }
            continue;
        }

        // ModR/M + imm8
        if (op == 0x6B || op == 0x80 || op == 0x82 || op == 0x83 ||
            op == 0xC0 || op == 0xC1 || op == 0xC6) {
            if (!consumeModRm(reg) || !consumeBytes(1)) {
                return false;
            }
            continue;
        }

        // ModR/M + imm16/32
        if (op == 0x69 || op == 0x81 || op == 0xC7) {
            if (!consumeModRm(reg) || !consumeBytes(immWordSize)) {
                return false;
            }
            continue;
        }

        // Group 3: F6 /0 /1 (imm8) and F7 /0 /1 (imm16/32); /2../7 have no immediate
        if (op == 0xF6 || op == 0xF7) {
            if (!consumeModRm(reg)) {
                return false;
            }
            if (reg == 0 || reg == 1) {
                if (!consumeBytes(op == 0xF6 ? 1 : immWordSize)) {
                    return false;
                }
            }
            continue;
        }

        // Immediate-only opcodes
        if (op == 0x6A || op == 0xA8 || (op >= 0xB0 && op <= 0xB7) ||
            op == 0xCD || op == 0xD4 || op == 0xD5 || (op >= 0xE4 && op <= 0xE7)) {
            if (!consumeBytes(1)) {
                return false;
            }
            continue;
        }

        if (op == 0xC2 || op == 0xCA) {
            if (!consumeBytes(2)) {
                return false;
            }
            continue;
        }

        if (op == 0xC8) {
            if (!consumeBytes(3)) {
                return false;
            }
            continue;
        }

        if (op == 0x68 || op == 0xA9 || (op >= 0xB8 && op <= 0xBF)) {
            if (!consumeBytes(immWordSize)) {
                return false;
            }
            continue;
        }

        if (op >= 0xA0 && op <= 0xA3) {
            if (!consumeBytes(moffsSize)) {
                return false;
            }
            continue;
        }

        return false;
    }

    return true;
}

void EmitBytes(std::vector<uint8_t>& buf, const void* data, size_t len) {
    const auto* b = static_cast<const uint8_t*>(data);
    buf.insert(buf.end(), b, b + len);
}

void EmitU32(std::vector<uint8_t>& buf, uint32_t v) {
    EmitBytes(buf, &v, sizeof(v));
}

} // namespace

InlineHook::~InlineHook() {
    Remove();
}

bool InlineHook::Install(uintptr_t target, void* detour, size_t stolenBytes) {
    if (m_installed || !target || !detour || stolenBytes < 5 || stolenBytes > sizeof(m_originalBytes)) {
        return false;
    }

    std::memcpy(m_originalBytes, reinterpret_cast<const void*>(target), stolenBytes);

    void* tramp = VirtualAlloc(nullptr, stolenBytes + 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) {
        return false;
    }

    auto* trampBytes = static_cast<uint8_t*>(tramp);
    if (!CopyAndRelocate(trampBytes, target, stolenBytes)) {
        VirtualFree(tramp, 0, MEM_RELEASE);
        return false;
    }

    // Append JMP back to target + stolenBytes
    trampBytes[stolenBytes] = 0xE9;
    uintptr_t jmpFrom = reinterpret_cast<uintptr_t>(trampBytes + stolenBytes);
    uintptr_t jmpTo = target + stolenBytes;
    int32_t relBack = static_cast<int32_t>(jmpTo - (jmpFrom + 5));
    std::memcpy(trampBytes + stolenBytes + 1, &relBack, sizeof(relBack));
    FlushInstructionCache(GetCurrentProcess(), tramp, stolenBytes + 5);

    if (!Pattern::WriteJmp(target, reinterpret_cast<uintptr_t>(detour), stolenBytes)) {
        VirtualFree(tramp, 0, MEM_RELEASE);
        return false;
    }

    m_target = target;
    m_stolenBytes = stolenBytes;
    m_trampoline = tramp;
    m_installed = true;
    return true;
}

void InlineHook::Remove() {
    if (!m_installed) return;
    Pattern::WriteBytes(m_target, m_originalBytes, m_stolenBytes);
    if (m_trampoline) {
        VirtualFree(m_trampoline, 0, MEM_RELEASE);
        m_trampoline = nullptr;
    }
    m_installed = false;
}

MidHook::~MidHook() {
    Remove();
}

MidHook::MidHook(MidHook&& other) noexcept
    : m_target(other.m_target),
      m_stolenBytes(other.m_stolenBytes),
      m_stub(other.m_stub),
      m_installed(other.m_installed) {
    std::memcpy(m_originalBytes, other.m_originalBytes, sizeof(m_originalBytes));
    other.m_target = 0;
    other.m_stolenBytes = 0;
    other.m_stub = nullptr;
    other.m_installed = false;
}

MidHook& MidHook::operator=(MidHook&& other) noexcept {
    if (this != &other) {
        Remove();
        m_target = other.m_target;
        m_stolenBytes = other.m_stolenBytes;
        m_stub = other.m_stub;
        m_installed = other.m_installed;
        std::memcpy(m_originalBytes, other.m_originalBytes, sizeof(m_originalBytes));
        other.m_target = 0;
        other.m_stolenBytes = 0;
        other.m_stub = nullptr;
        other.m_installed = false;
    }
    return *this;
}

bool MidHook::Install(uintptr_t target, MidHookCallback callback, size_t stolenBytes, void* userData) {
    if (m_installed || !target || !callback || stolenBytes < 5 || stolenBytes > sizeof(m_originalBytes)) {
        return false;
    }

    std::memcpy(m_originalBytes, reinterpret_cast<const void*>(target), stolenBytes);

    // Allocate executable stub first so we know its exact virtual address for rel32 CALL/JMP
    constexpr size_t kStubCapacity = 512;
    void* stub = VirtualAlloc(nullptr, kStubCapacity, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) {
        return false;
    }

    const uintptr_t stubBase = reinterpret_cast<uintptr_t>(stub);
    std::vector<uint8_t> code;
    code.reserve(256);

    // Save EFLAGS, GPRs, and XMM0..XMM7, then save &HookContext in callee-saved EBX
    // and enforce 16-byte stack alignment before calling cdecl callback(ctx, userData).
    const uint8_t prologue[] = {
        0x9C,                               // pushfd
        0x60,                               // pushad
        0x81, 0xEC, 0x80, 0x00, 0x00, 0x00, // sub esp, 0x80 (XMM0..XMM7)
        0xF3, 0x0F, 0x7F, 0x04, 0x24,       // movdqu [esp+0x00], xmm0
        0xF3, 0x0F, 0x7F, 0x4C, 0x24, 0x10, // movdqu [esp+0x10], xmm1
        0xF3, 0x0F, 0x7F, 0x54, 0x24, 0x20, // movdqu [esp+0x20], xmm2
        0xF3, 0x0F, 0x7F, 0x5C, 0x24, 0x30, // movdqu [esp+0x30], xmm3
        0xF3, 0x0F, 0x7F, 0x64, 0x24, 0x40, // movdqu [esp+0x40], xmm4
        0xF3, 0x0F, 0x7F, 0x6C, 0x24, 0x50, // movdqu [esp+0x50], xmm5
        0xF3, 0x0F, 0x7F, 0x74, 0x24, 0x60, // movdqu [esp+0x60], xmm6
        0xF3, 0x0F, 0x7F, 0x7C, 0x24, 0x70, // movdqu [esp+0x70], xmm7
        0x89, 0xE3,                         // mov ebx, esp (&HookContext)
        0x83, 0xE4, 0xF0,                   // and esp, -16
        0x83, 0xEC, 0x08,                   // sub esp, 8 (aligned after 2 pushes)
        0xFC                                // cld (the callback expects DF clear)
    };
    EmitBytes(code, prologue, sizeof(prologue));

    // cdecl call: callback(HookContext* ctx, void* userData)
    code.push_back(0x68); // push imm32 (userData)
    EmitU32(code, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(userData)));
    code.push_back(0x53); // push ebx (ctx)

    // call rel32 callback
    uintptr_t callInsnAddr = stubBase + code.size();
    code.push_back(0xE8);
    int32_t relCall = static_cast<int32_t>(reinterpret_cast<uintptr_t>(callback) - (callInsnAddr + 5));
    EmitU32(code, static_cast<uint32_t>(relCall));

    // Restore ESP to &HookContext, then restore XMM0..XMM7, GPRs, EFLAGS
    const uint8_t epilogue[] = {
        0x89, 0xDC,                         // mov esp, ebx
        0xF3, 0x0F, 0x6F, 0x04, 0x24,       // movdqu xmm0, [esp+0x00]
        0xF3, 0x0F, 0x6F, 0x4C, 0x24, 0x10, // movdqu xmm1, [esp+0x10]
        0xF3, 0x0F, 0x6F, 0x54, 0x24, 0x20, // movdqu xmm2, [esp+0x20]
        0xF3, 0x0F, 0x6F, 0x5C, 0x24, 0x30, // movdqu xmm3, [esp+0x30]
        0xF3, 0x0F, 0x6F, 0x64, 0x24, 0x40, // movdqu xmm4, [esp+0x40]
        0xF3, 0x0F, 0x6F, 0x6C, 0x24, 0x50, // movdqu xmm5, [esp+0x50]
        0xF3, 0x0F, 0x6F, 0x74, 0x24, 0x60, // movdqu xmm6, [esp+0x60]
        0xF3, 0x0F, 0x6F, 0x7C, 0x24, 0x70, // movdqu xmm7, [esp+0x70]
        0x81, 0xC4, 0x80, 0x00, 0x00, 0x00, // add esp, 0x80
        0x61,                               // popad
        0x9D                                // popfd
    };
    EmitBytes(code, epilogue, sizeof(epilogue));

    if (code.size() + stolenBytes + 5 > kStubCapacity) {
        VirtualFree(stub, 0, MEM_RELEASE);
        return false;
    }

    // Copy stub so far and append relocated stolen original instructions
    std::memcpy(stub, code.data(), code.size());
    size_t stolenOffset = code.size();
    auto* stubBytes = static_cast<uint8_t*>(stub);
    if (!CopyAndRelocate(stubBytes + stolenOffset, target, stolenBytes)) {
        VirtualFree(stub, 0, MEM_RELEASE);
        return false;
    }

    // Append JMP back to target + stolenBytes
    size_t jmpOffset = stolenOffset + stolenBytes;
    stubBytes[jmpOffset] = 0xE9;
    int32_t relBack = static_cast<int32_t>((target + stolenBytes) - (stubBase + jmpOffset + 5));
    std::memcpy(stubBytes + jmpOffset + 1, &relBack, sizeof(relBack));

    FlushInstructionCache(GetCurrentProcess(), stub, jmpOffset + 5);

    if (!Pattern::WriteJmp(target, stubBase, stolenBytes)) {
        VirtualFree(stub, 0, MEM_RELEASE);
        return false;
    }

    m_target = target;
    m_stolenBytes = stolenBytes;
    m_stub = stub;
    m_installed = true;
    return true;
}

void MidHook::Remove() {
    if (!m_installed) return;
    Pattern::WriteBytes(m_target, m_originalBytes, m_stolenBytes);
    if (m_stub) {
        VirtualFree(m_stub, 0, MEM_RELEASE);
        m_stub = nullptr;
    }
    m_installed = false;
}

void* HookIAT(const char* dllName, const char* funcName, void* replacement) {
    const auto exe = reinterpret_cast<HMODULE>(Pattern::ImageBase());
    if (!exe || !dllName || !funcName || !replacement) return nullptr;

    auto base = reinterpret_cast<uintptr_t>(exe);
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return nullptr;
    if (dos->e_lfanew < static_cast<LONG>(sizeof(IMAGE_DOS_HEADER)) || dos->e_lfanew > 0x100000) {
        return nullptr;
    }

    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return nullptr;
    if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) return nullptr;

    const DWORD imageSize = nt->OptionalHeader.SizeOfImage;
    const auto& importDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (importDir.VirtualAddress == 0 ||
        importDir.Size < sizeof(IMAGE_IMPORT_DESCRIPTOR) ||
        importDir.VirtualAddress >= imageSize) {
        return nullptr;
    }

    auto* desc = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + importDir.VirtualAddress);
    for (; desc->Name != 0; ++desc) {
        if (desc->Name >= imageSize || desc->FirstThunk == 0 || desc->FirstThunk >= imageSize) {
            continue;
        }
        const char* modName = reinterpret_cast<const char*>(base + desc->Name);
        if (_stricmp(modName, dllName) != 0) continue;

        const DWORD origRva = desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk;
        if (origRva >= imageSize) continue;

        auto* origThunk = reinterpret_cast<const IMAGE_THUNK_DATA*>(base + origRva);
        auto* iatThunk = reinterpret_cast<IMAGE_THUNK_DATA*>(base + desc->FirstThunk);

        for (; origThunk->u1.AddressOfData != 0; ++origThunk, ++iatThunk) {
            if (IMAGE_SNAP_BY_ORDINAL(origThunk->u1.Ordinal)) continue;
            if (origThunk->u1.AddressOfData >= imageSize) continue;

            auto* importByName = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + origThunk->u1.AddressOfData);
            if (std::strcmp(reinterpret_cast<const char*>(importByName->Name), funcName) != 0) continue;

            DWORD oldProtect = 0;
            if (!VirtualProtect(&iatThunk->u1.Function, sizeof(iatThunk->u1.Function), PAGE_READWRITE, &oldProtect)) {
                return nullptr;
            }
            void* previous = reinterpret_cast<void*>(static_cast<uintptr_t>(iatThunk->u1.Function));
            iatThunk->u1.Function = static_cast<DWORD>(reinterpret_cast<uintptr_t>(replacement));
            DWORD unused = 0;
            VirtualProtect(&iatThunk->u1.Function, sizeof(iatThunk->u1.Function), oldProtect, &unused);
            return previous;
        }
    }

    return nullptr;
}

} // namespace ModernUnlock
