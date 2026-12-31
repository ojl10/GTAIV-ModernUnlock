#pragma once

#include <windows.h>
#include <string>

namespace ModernUnlock::Paths {

// Full path of a module, or empty.
std::wstring ModulePath(HMODULE mod);

// Folder of a file path, with a trailing backslash (empty if there is none).
std::wstring FolderOf(const std::wstring& path);

std::string ToUtf8(const std::wstring& w);

bool Exists(const std::wstring& path);
bool EnsureFolder(const std::wstring& path);

// Remembers where the plugin lives. Call once at start-up.
void Init(HMODULE self);

const std::wstring& PluginBase();  // "...\plugins\GTAIV.ModernUnlock" (no extension)
std::wstring ExeFolder();          // folder of GTAIV.exe, with a trailing backslash

// Folder for logs, crash dumps, recordings and reports, with a trailing backslash:
// "...\plugins\GTAIV.ModernUnlock\", or %LOCALAPPDATA%\GTAIV.ModernUnlock\ if that is not writable.
const std::wstring& DataFolder();

// Deletes the oldest files matching folder\mask until at most `keep` are left. Names must sort by age.
void PruneFiles(const std::wstring& folder, const wchar_t* mask, size_t keep);

// "20261231-235959" in local time.
std::wstring TimeStamp(const SYSTEMTIME& st);
std::wstring TimeStampNow();

} // namespace ModernUnlock::Paths
