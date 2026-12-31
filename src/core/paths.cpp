#include "core/paths.hpp"

#include <algorithm>
#include <cwchar>
#include <vector>

namespace ModernUnlock::Paths {

namespace {

std::wstring g_pluginBase;
std::wstring g_dataFolder;

std::wstring EnvVar(const wchar_t* name) {
    const DWORD len = GetEnvironmentVariableW(name, nullptr, 0);
    if (len == 0) return {};
    std::wstring buf(len, L'\0');
    const DWORD written = GetEnvironmentVariableW(name, buf.data(), len);
    if (written == 0 || written >= len) return {};
    buf.resize(written);
    return buf;
}

bool IsWritableFolder(const std::wstring& folder) {
    if (!EnsureFolder(folder)) return false;
    const std::wstring probe = folder + L".write-test";
    HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

} // namespace

std::wstring ModulePath(HMODULE mod) {
    std::wstring buf(512, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(mod, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) return {};
        if (len < buf.size() || buf.size() >= 32768) {
            buf.resize(len);
            return buf;
        }
        buf.resize(buf.size() * 2);
    }
}

std::wstring FolderOf(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring{} : path.substr(0, slash + 1);
}

std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

bool Exists(const std::wstring& path) {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool EnsureFolder(const std::wstring& path) {
    std::wstring p = path;
    while (!p.empty() && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
    if (p.empty()) return false;
    if (CreateDirectoryW(p.c_str(), nullptr)) return true;
    const DWORD attrs = GetFileAttributesW(p.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY);
}

void Init(HMODULE self) {
    g_pluginBase = ModulePath(self);
    const size_t slash = g_pluginBase.find_last_of(L"\\/");
    const size_t dot = g_pluginBase.find_last_of(L'.');
    if (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash)) {
        g_pluginBase.resize(dot);
    }

    g_dataFolder = g_pluginBase + L"\\";
    if (!IsWritableFolder(g_dataFolder)) {
        std::wstring local = EnvVar(L"LOCALAPPDATA");
        if (!local.empty()) {
            if (local.back() != L'\\' && local.back() != L'/') local.push_back(L'\\');
            local += L"GTAIV.ModernUnlock\\";
            if (IsWritableFolder(local)) g_dataFolder = local;
        }
    }
}

const std::wstring& PluginBase() { return g_pluginBase; }
std::wstring ExeFolder() { return FolderOf(ModulePath(nullptr)); }
const std::wstring& DataFolder() { return g_dataFolder; }

void PruneFiles(const std::wstring& folder, const wchar_t* mask, size_t keep) {
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((folder + mask).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) names.emplace_back(fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);

    if (names.size() <= keep) return;
    std::sort(names.begin(), names.end());
    for (size_t i = 0; i < names.size() - keep; ++i) {
        DeleteFileW((folder + names[i]).c_str());
    }
}

std::wstring TimeStamp(const SYSTEMTIME& st) {
    wchar_t buf[32]{};
    std::swprintf(buf, 32, L"%04u%02u%02u-%02u%02u%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

std::wstring TimeStampNow() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    return TimeStamp(st);
}

} // namespace ModernUnlock::Paths
