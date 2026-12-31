#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace ModernUnlock {

// Pattern scanner over the main executable's (.text / executable) sections.
// Pattern format: hex bytes separated by spaces, '?' or '??' as wildcards.
// Example: "8B 0D ? ? ? ? 83 EC ? 33 C0"
class Pattern {
public:
    // The scanned image: the main executable, or a mapped copy of it in the offline tests.
    static uintptr_t ImageBase();
    static void SetImageBaseForTesting(uintptr_t base);

    static uintptr_t Find(const char* pattern, intptr_t offset = 0);
    static uintptr_t FindUnique(const char* pattern, intptr_t offset = 0, size_t* outCount = nullptr);
    static std::vector<uintptr_t> FindAll(const char* pattern);
    static uintptr_t FindInRange(uintptr_t start, size_t size, const char* pattern, intptr_t offset = 0);

    // Resolve a 32-bit relative CALL (E8) or JMP (E9) destination at `insnAddr`.
    static uintptr_t ResolveRel32(uintptr_t insnAddr, size_t opSize = 1);

    // Resolve a 32-bit conditional jump (0F 8x rel32) destination at `insnAddr`.
    static uintptr_t ResolveJccRel32(uintptr_t insnAddr);

    // Safe memory patch helpers
    static bool WriteBytes(uintptr_t addr, const void* data, size_t size);
    static bool WriteNop(uintptr_t addr, size_t size);
    static bool WriteJmp(uintptr_t from, uintptr_t to, size_t padSize = 5);
    static bool WriteCall(uintptr_t from, uintptr_t to);

    template <typename T>
    static bool WriteValue(uintptr_t addr, const T& value) {
        return WriteBytes(addr, &value, sizeof(T));
    }

    template <typename T>
    static T ReadValue(uintptr_t addr) {
        return *reinterpret_cast<const T*>(addr);
    }
};

} // namespace ModernUnlock
