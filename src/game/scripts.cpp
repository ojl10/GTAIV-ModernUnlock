#include "game/scripts.hpp"
#include "game/game_vars.hpp"

#include <windows.h>
#include <algorithm>
#include <cstring>

namespace ModernUnlock::Scripts {

namespace {

// Layout of a script thread in the Complete Edition (checked in 1.2.0.59: its constructor clears the name with
// (this+0x70, 0x18); SET_MISSION_FLAG and SET_MINIGAME_IN_PROGRESS set +0x99).
constexpr size_t kIdOffset = 0x04;
constexpr size_t kStateOffset = 0x0C;
constexpr size_t kNameOffset = 0x70;
constexpr size_t kOnMissionOffset = 0x99;
constexpr size_t kReadSize = 0x9C;

bool Read(uintptr_t addr, void* out, size_t size) {
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(addr), out, size, &got) && got == size;
}

bool IsScriptName(const char* name) {
    size_t len = 0;
    for (; len < kNameSize && name[len]; ++len) {
        const auto c = static_cast<unsigned char>(name[len]);
        if (c <= ' ' || c >= 0x7F) return false;
    }
    return len >= 2 && len < kNameSize;
}

} // namespace

bool ReadName(uintptr_t thread, char (&out)[kNameSize]) {
    char name[kNameSize]{};
    if (thread < 0x10000 || !Read(thread + kNameOffset, name, sizeof(name)) || !IsScriptName(name)) return false;
    std::memcpy(out, name, sizeof(name));
    return true;
}

size_t Snapshot(List& out) {
    const auto& gv = GetGameVars();
    if (!gv.pScriptThreads) return 0;

    struct {
        uint32_t data;
        uint16_t count;
        uint16_t capacity;
    } array{};
    if (!Read(reinterpret_cast<uintptr_t>(gv.pScriptThreads), &array, sizeof(array)) || !array.data ||
        array.count > array.capacity) {
        return 0;
    }

    uint32_t threads[256]{};
    const size_t total = std::min<size_t>(array.count, std::size(threads));
    if (total == 0 || !Read(array.data, threads, total * sizeof(uint32_t))) return 0;

    size_t n = 0;
    for (size_t i = 0; i < total && n < out.size(); ++i) {
        uint8_t raw[kReadSize];
        if (threads[i] < 0x10000 || !Read(threads[i], raw, sizeof(raw))) continue;
        uint32_t id = 0;
        uint32_t state = 0;
        std::memcpy(&id, raw + kIdOffset, sizeof(id));
        std::memcpy(&state, raw + kStateOffset, sizeof(state));
        const char* name = reinterpret_cast<const char*>(raw + kNameOffset);
        if (id == 0 || state == 2 || !IsScriptName(name)) continue; // 0 = unused slot, 2 = ended
        Script& s = out[n++];
        s.threadId = id;
        s.onMission = raw[kOnMissionOffset] != 0;
        std::memcpy(s.name, name, kNameSize);
        s.name[kNameSize - 1] = '\0';
    }
    return n;
}

} // namespace ModernUnlock::Scripts
