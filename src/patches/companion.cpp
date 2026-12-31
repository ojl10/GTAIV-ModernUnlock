#include "patches/companion.hpp"
#include "core/paths.hpp"

#include <windows.h>

namespace ModernUnlock {

bool IsFusionFixPresent() {
    static const wchar_t* const kNames[] = { L"GTAIV.EFLC.FusionFix.asi", L"FusionFix.asi" };
    static const wchar_t* const kFolders[] = { L"", L"plugins\\", L"scripts\\", L"update\\" }; // where the ASI loader looks
    const std::wstring exeFolder = Paths::ExeFolder();
    for (const wchar_t* name : kNames) {
        if (GetModuleHandleW(name)) return true;
        for (const wchar_t* folder : kFolders) {
            if (Paths::Exists(exeFolder + folder + name)) return true;
        }
    }
    return false;
}

} // namespace ModernUnlock
