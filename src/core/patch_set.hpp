#pragma once

#include "core/hook.hpp"
#include "core/pattern.hpp"

#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace ModernUnlock {

// Byte patches and mid-function hooks that belong together and are undone together.
class PatchSet {
public:
    PatchSet() = default;
    PatchSet(const PatchSet&) = delete;
    PatchSet& operator=(const PatchSet&) = delete;

    bool Bytes(uintptr_t addr, const void* data, size_t size) {
        if (!addr || !data || !size) return false;
        const auto* current = reinterpret_cast<const uint8_t*>(addr);
        std::vector<uint8_t> original(current, current + size);
        if (!Pattern::WriteBytes(addr, data, size)) return false;
        m_patches.push_back({ addr, std::move(original) });
        return true;
    }

    template <typename T>
    bool Value(uintptr_t addr, const T& value) {
        return Bytes(addr, &value, sizeof(T));
    }

    bool Nop(uintptr_t addr, size_t size) {
        const std::vector<uint8_t> nops(size, 0x90);
        return Bytes(addr, nops.data(), nops.size());
    }

    bool Call(uintptr_t addr, const void* target) {
        uint8_t code[5] = { 0xE8 };
        const auto rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(target) - (addr + 5));
        std::memcpy(code + 1, &rel, sizeof(rel));
        return Bytes(addr, code, sizeof(code));
    }

    // `stolenBytes` must be >= 5 and end on an instruction boundary; no jump may land inside.
    bool Mid(uintptr_t addr, MidHookCallback callback, size_t stolenBytes, void* userData = nullptr) {
        MidHook hook;
        if (!hook.Install(addr, callback, stolenBytes, userData)) return false;
        m_hooks.push_back(std::move(hook));
        return true;
    }

    // Replaces every 32-bit occurrence of `oldAddr` in [start, start + size) by `newAddr`: makes a function read
    // one of this mod's variables instead of the game's. Returns how many were replaced.
    size_t RepointOperands(uintptr_t start, size_t size, const void* oldAddr, const void* newAddr) {
        size_t count = 0;
        const auto needle = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(oldAddr));
        for (uintptr_t p = start; p + 4 <= start + size; ++p) {
            uint32_t value;
            std::memcpy(&value, reinterpret_cast<const void*>(p), sizeof(value));
            if (value == needle && Value(p, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(newAddr)))) {
                ++count;
                p += 3;
            }
        }
        return count;
    }

    void RemoveAll() {
        for (auto& hook : m_hooks) hook.Remove();
        m_hooks.clear();
        for (auto it = m_patches.rbegin(); it != m_patches.rend(); ++it) {
            Pattern::WriteBytes(it->addr, it->original.data(), it->original.size());
        }
        m_patches.clear();
    }

private:
    struct Patch {
        uintptr_t addr;
        std::vector<uint8_t> original;
    };
    std::vector<Patch> m_patches;
    std::vector<MidHook> m_hooks;
};

} // namespace ModernUnlock
