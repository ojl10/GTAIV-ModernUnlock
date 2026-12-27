#pragma once

namespace ModernUnlock {

void InstallBootDiagnosticsAndFixes();
void InstallVramAndMemoryPatches();
void InstallFramerateUnlockPatches();

void RemoveBootDiagnosticsAndFixes();
void RemoveVramAndMemoryPatches();
void RemoveFramerateUnlockPatches();

inline void RemoveAllPatches() {
    RemoveFramerateUnlockPatches();
    RemoveVramAndMemoryPatches();
    RemoveBootDiagnosticsAndFixes();
}

} // namespace ModernUnlock
