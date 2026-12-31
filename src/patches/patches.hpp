#pragma once

namespace ModernUnlock {

void InstallBootDiagnosticsAndFixes();
void InstallVramAndMemoryPatches();
void InstallFramerateUnlockPatches();
void InstallHighFpsExtras(); // needs the per-frame clock from InstallFramerateUnlockPatches

void RemoveBootDiagnosticsAndFixes();
void RemoveVramAndMemoryPatches();
void RemoveFramerateUnlockPatches();
void RemoveHighFpsExtras();

inline void RemoveAllPatches() {
    RemoveHighFpsExtras();
    RemoveFramerateUnlockPatches();
    RemoveVramAndMemoryPatches();
    RemoveBootDiagnosticsAndFixes();
}

} // namespace ModernUnlock
