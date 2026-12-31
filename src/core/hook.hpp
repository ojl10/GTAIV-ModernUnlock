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
//   pushfd -> pushad -> sub esp, 128 -> movdqu xmm0..xmm7
struct HookContext {
    XmmReg xmm0;     // +0x00
    XmmReg xmm1;     // +0x10
    XmmReg xmm2;     // +0x20
    XmmReg xmm3;     // +0x30
    XmmReg xmm4;     // +0x40
    XmmReg xmm5;     // +0x50
    XmmReg xmm6;     // +0x60
    XmmReg xmm7;     // +0x70
    uint32_t edi;    // +0x80
    uint32_t esi;    // +0x84
    uint32_t ebp;    // +0x88
    uint32_t esp;    // +0x8C (as pushad saw it, after pushfd; popad ignores it)
    uint32_t ebx;    // +0x90
    uint32_t edx;    // +0x94
    uint32_t ecx;    // +0x98
    uint32_t eax;    // +0x9C
    uint32_t eflags; // +0xA0

    // ESP as the hooked instruction would see it.
    uintptr_t OriginalEsp() const { return static_cast<uintptr_t>(esp) + 4; }

    template <typename T>
    T& Stack(size_t offset) const {
        return *reinterpret_cast<T*>(OriginalEsp() + offset);
    }
};
#pragma pack(pop)

static_assert(sizeof(HookContext) == 0xA4, "HookContext must be 0xA4 bytes on x86");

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

// Exact-boundary x86 mid-function hook preserving GPRs, EFLAGS, and XMM0..XMM7.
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
