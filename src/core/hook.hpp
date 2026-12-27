#pragma once

#include <cstddef>
#include <cstdint>

namespace ModernUnlock {

#pragma pack(push, 1)
struct XmmReg {
    union {
        float f32[4];
        double f64[2];
        uint32_t u32[4];
        uint8_t u8[16];
    };
};

// Matches the exact stack layout pushed by MidHook's x86 stub:
//   pushfd -> pushad -> sub esp, 64 -> movdqu xmm0..xmm3
struct HookContext {
    XmmReg xmm0;     // +0x00
    XmmReg xmm1;     // +0x10
    XmmReg xmm2;     // +0x20
    XmmReg xmm3;     // +0x30
    uint32_t edi;    // +0x40
    uint32_t esi;    // +0x44
    uint32_t ebp;    // +0x48
    uint32_t esp;    // +0x4C (snapshot; popad skips esp)
    uint32_t ebx;    // +0x50
    uint32_t edx;    // +0x54
    uint32_t ecx;    // +0x58
    uint32_t eax;    // +0x5C
    uint32_t eflags; // +0x60
};
#pragma pack(pop)

static_assert(sizeof(HookContext) == 0x64, "HookContext must be 0x64 bytes on x86");

using MidHookCallback = void(__cdecl*)(HookContext* ctx, void* userData);

// Exact-boundary x86 inline function hook with executable trampoline.
class InlineHook {
public:
    InlineHook() = default;
    ~InlineHook();

    InlineHook(const InlineHook&) = delete;
    InlineHook& operator=(const InlineHook&) = delete;

    // `stolenBytes` MUST be >= 5 and land on an exact x86 instruction boundary.
    bool Install(uintptr_t target, void* detour, size_t stolenBytes);
    void Remove();
    bool IsInstalled() const { return m_installed; }

    template <typename Fn>
    Fn Original() const {
        return reinterpret_cast<Fn>(m_trampoline);
    }

private:
    uintptr_t m_target = 0;
    size_t m_stolenBytes = 0;
    void* m_trampoline = nullptr;
    uint8_t m_originalBytes[32]{};
    bool m_installed = false;
};

// Exact-boundary x86 mid-function hook preserving GPRs, EFLAGS, and XMM0..XMM3.
class MidHook {
public:
    MidHook() = default;
    ~MidHook();

    MidHook(const MidHook&) = delete;
    MidHook& operator=(const MidHook&) = delete;
    MidHook(MidHook&& other) noexcept;
    MidHook& operator=(MidHook&& other) noexcept;

    // `stolenBytes` MUST be >= 5 and land on an exact x86 instruction boundary.
    bool Install(uintptr_t target, MidHookCallback callback, size_t stolenBytes, void* userData = nullptr);
    void Remove();
    bool IsInstalled() const { return m_installed; }

private:
    uintptr_t m_target = 0;
    size_t m_stolenBytes = 0;
    void* m_stub = nullptr;
    uint8_t m_originalBytes[32]{};
    bool m_installed = false;
};

// Patch an Import Address Table (IAT) entry in the main executable.
// Returns the previous function pointer on success, or nullptr if not found.
void* HookIAT(const char* dllName, const char* funcName, void* replacement);

} // namespace ModernUnlock
