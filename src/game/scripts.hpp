#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace ModernUnlock::Scripts {

inline constexpr size_t kNameSize = 24;

struct Script {
    uint32_t threadId = 0;
    bool onMission = false; // runs a mission or a minigame
    char name[kNameSize]{};
};

using List = std::array<Script, 160>;

// Copies the running script threads. Safe from any thread: memory that is gone is skipped, not touched.
size_t Snapshot(List& out);

// Name of the script a thread runs. False if `thread` is not a script thread.
bool ReadName(uintptr_t thread, char (&out)[kNameSize]);

} // namespace ModernUnlock::Scripts
