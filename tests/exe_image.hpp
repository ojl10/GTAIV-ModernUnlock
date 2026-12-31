#pragma once

// Maps GTAIV.exe into this process the way Windows would (sections and relocations, no imports) and runs single
// pieces of its code with chosen register values. The game itself is never started.

#include <windows.h>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace ExeTest {

constexpr uintptr_t kPreferredBase = 0x400000;

class Image {
public:
    bool Load(const std::string& path) {
        std::ifstream in(path, std::ios::binary);
        const std::vector<char> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (file.size() < 0x1000) return false;
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(file.data());
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(file.data() + dos->e_lfanew);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || nt->Signature != IMAGE_NT_SIGNATURE) return false;

        m_size = nt->OptionalHeader.SizeOfImage;
        m_base = static_cast<uint8_t*>(VirtualAlloc(nullptr, m_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
        if (!m_base) return false;
        std::memcpy(m_base, file.data(), nt->OptionalHeader.SizeOfHeaders);
        const auto* section = IMAGE_FIRST_SECTION(nt);
        for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
            const DWORD n = std::min(section->SizeOfRawData, section->Misc.VirtualSize);
            std::memcpy(m_base + section->VirtualAddress, file.data() + section->PointerToRawData, n);
        }

        const uint32_t delta = static_cast<uint32_t>(Base() - nt->OptionalHeader.ImageBase);
        const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
        for (uint32_t off = 0; off < dir.Size;) {
            const auto* block = reinterpret_cast<const IMAGE_BASE_RELOCATION*>(m_base + dir.VirtualAddress + off);
            if (block->SizeOfBlock < sizeof(*block)) break;
            const auto* entry = reinterpret_cast<const uint16_t*>(block + 1);
            for (uint32_t i = 0; i < (block->SizeOfBlock - sizeof(*block)) / 2; ++i) {
                if ((entry[i] >> 12) != IMAGE_REL_BASED_HIGHLOW) continue;
                *reinterpret_cast<uint32_t*>(m_base + block->VirtualAddress + (entry[i] & 0xFFF)) += delta;
            }
            off += block->SizeOfBlock;
        }
        return true;
    }

    uintptr_t Base() const { return reinterpret_cast<uintptr_t>(m_base); }
    // Address in this copy for an address in the exe on disk.
    uintptr_t At(uintptr_t va) const { return Base() + (va - kPreferredBase); }
    template <typename T>
    T& Var(uintptr_t va) const { return *reinterpret_cast<T*>(At(va)); }

    // Replaces a function by a test double.
    void Redirect(uintptr_t va, const void* target) const {
        auto* p = reinterpret_cast<uint8_t*>(At(va));
        const auto rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(target) - (At(va) + 5));
        p[0] = 0xE9;
        std::memcpy(p + 1, &rel, 4);
    }

private:
    uint8_t* m_base = nullptr;
    size_t m_size = 0;
};

struct Regs {
    float xmm[8][4]{};
    uint32_t eax = 0, ecx = 0, edx = 0, ebx = 0, ebp = 0, esi = 0, edi = 0;
    uint32_t esp = 0;
};

// Runs the code in [start, end) and returns the registers at `end`. The bytes at `end` are borrowed for a jump back.
class Runner {
public:
    Runner() {
        m_code = static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
        m_stack.resize(65536);
        uint8_t* p = m_code;
        const auto b = [&](std::initializer_list<int> bytes) { for (int x : bytes) *p++ = static_cast<uint8_t>(x); };
        const auto addr = [&](const void* a) { const auto v = reinterpret_cast<uintptr_t>(a); std::memcpy(p, &v, 4); p += 4; };

        b({ 0x60, 0x89, 0x25 }); addr(&m_savedEsp);                          // pushad; mov [savedEsp], esp
        for (int i = 0; i < 8; ++i) { b({ 0xF3, 0x0F, 0x6F, 0x05 | (i << 3) }); addr(m_regs.xmm[i]); } // movdqu xmmI,[..]
        b({ 0x8B, 0x25 }); addr(&m_regs.esp);
        b({ 0xA1 }); addr(&m_regs.eax);
        b({ 0x8B, 0x0D }); addr(&m_regs.ecx);
        b({ 0x8B, 0x15 }); addr(&m_regs.edx);
        b({ 0x8B, 0x1D }); addr(&m_regs.ebx);
        b({ 0x8B, 0x2D }); addr(&m_regs.ebp);
        b({ 0x8B, 0x35 }); addr(&m_regs.esi);
        b({ 0x8B, 0x3D }); addr(&m_regs.edi);
        b({ 0xFF, 0x25 }); addr(&m_target);                                  // jmp [target]

        m_exit = p;
        b({ 0xA3 }); addr(&m_regs.eax);
        b({ 0x89, 0x0D }); addr(&m_regs.ecx);
        b({ 0x89, 0x15 }); addr(&m_regs.edx);
        b({ 0x89, 0x1D }); addr(&m_regs.ebx);
        b({ 0x89, 0x2D }); addr(&m_regs.ebp);
        b({ 0x89, 0x35 }); addr(&m_regs.esi);
        b({ 0x89, 0x3D }); addr(&m_regs.edi);
        b({ 0x89, 0x25 }); addr(&m_regs.esp);
        for (int i = 0; i < 8; ++i) { b({ 0xF3, 0x0F, 0x7F, 0x05 | (i << 3) }); addr(m_regs.xmm[i]); }
        b({ 0x8B, 0x25 }); addr(&m_savedEsp);
        b({ 0x61, 0xC3 });                                                   // popad; ret
    }

    // The stack the code will see; index 0 is [esp].
    uint32_t* Stack() { return m_stack.data() + m_stack.size() / 2; }
    float& StackFloat(size_t offset) { return *reinterpret_cast<float*>(reinterpret_cast<uint8_t*>(Stack()) + offset); }

    Regs Run(uintptr_t start, uintptr_t end, const Regs& in) {
        auto* at = reinterpret_cast<uint8_t*>(end);
        uint8_t saved[5];
        std::memcpy(saved, at, 5);
        const auto rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(m_exit) - (end + 5));
        at[0] = 0xE9;
        std::memcpy(at + 1, &rel, 4);
        m_regs = in;
        m_regs.esp = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(Stack()));
        m_target = start;
        reinterpret_cast<void (*)()>(m_code)();
        std::memcpy(at, saved, 5);
        return m_regs;
    }

private:
    uint8_t* m_code = nullptr;
    uint8_t* m_exit = nullptr;
    Regs m_regs;
    uint32_t m_savedEsp = 0;
    uintptr_t m_target = 0;
    std::vector<uint32_t> m_stack;
};

} // namespace ExeTest
