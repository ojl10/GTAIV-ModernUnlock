#pragma once

#include <cstdint>

namespace ModernUnlock {

struct VasSnapshot {
    uint64_t totalFreeMB;
    uint64_t largestFreeBlockMB;
};

VasSnapshot QueryProcessVas();
void InstallCrashHandler();
void RemoveCrashHandler();

} // namespace ModernUnlock
