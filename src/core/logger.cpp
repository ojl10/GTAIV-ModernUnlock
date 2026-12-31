#include "core/logger.hpp"
#include "core/paths.hpp"

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace ModernUnlock {

namespace {

std::mutex g_logMutex;
HANDLE g_logHandle = INVALID_HANDLE_VALUE;
std::atomic<HANDLE> g_atomicLogHandle{ INVALID_HANDLE_VALUE };
std::atomic<bool> g_verbose{ true };

const char* LevelToStr(LogLevel level) {
    switch (level) {
        case LogLevel::Info:  return "INFO ";
        case LogLevel::Warn:  return "WARN ";
        case LogLevel::Error: return "ERROR";
        case LogLevel::Debug: return "DEBUG";
    }
    return "INFO ";
}

// Moves the log of the last session into the archive folder, named by when it was last written.
void ArchiveOldLog(const std::wstring& path, const std::wstring& archiveFolder, size_t keep) {
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (archiveFolder.empty() || !GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info) ||
        (info.nFileSizeHigh == 0 && info.nFileSizeLow == 0) || !Paths::EnsureFolder(archiveFolder)) {
        return;
    }
    FILETIME local{};
    SYSTEMTIME st{};
    if (!FileTimeToLocalFileTime(&info.ftLastWriteTime, &local) || !FileTimeToSystemTime(&local, &st)) {
        GetLocalTime(&st);
    }
    const std::wstring dst = archiveFolder + L"GTAIV.ModernUnlock-" + Paths::TimeStamp(st) + L".log";
    if (!MoveFileExW(path.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
        CopyFileW(path.c_str(), dst.c_str(), FALSE);
    }
    Paths::PruneFiles(archiveFolder, L"GTAIV.ModernUnlock-*.log", keep);
}

HANDLE OpenLogHandle(const std::wstring& path) {
    return CreateFileW(
        path.c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
}

void WriteRawHandle(HANDLE h, const char* data, size_t len) {
    if (h == INVALID_HANDLE_VALUE || !data || len == 0) return;
    DWORD totalWritten = 0;
    while (totalWritten < static_cast<DWORD>(len)) {
        DWORD chunk = 0;
        if (!WriteFile(h, data + totalWritten, static_cast<DWORD>(len) - totalWritten, &chunk, nullptr) || chunk == 0) {
            break;
        }
        totalWritten += chunk;
    }
}

std::wstring GetEnvVarW(const wchar_t* name) {
    DWORD len = GetEnvironmentVariableW(name, nullptr, 0);
    if (len == 0) return {};
    std::wstring buf(len, L'\0');
    DWORD written = GetEnvironmentVariableW(name, buf.data(), len);
    if (written == 0 || written >= len) return {};
    buf.resize(written);
    return buf;
}

std::wstring GetTempDirW() {
    DWORD len = GetTempPathW(0, nullptr);
    if (len == 0) return {};
    std::wstring buf(len, L'\0');
    DWORD written = GetTempPathW(len, buf.data());
    if (written == 0 || written >= len) return {};
    buf.resize(written);
    return buf;
}

} // namespace

void Logger::Init(const std::wstring& logPath, bool verbose, const std::wstring& archiveFolder, size_t keep) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    g_verbose.store(verbose, std::memory_order_relaxed);

    if (g_logHandle != INVALID_HANDLE_VALUE) {
        g_atomicLogHandle.store(INVALID_HANDLE_VALUE, std::memory_order_release);
        FlushFileBuffers(g_logHandle);
        CloseHandle(g_logHandle);
        g_logHandle = INVALID_HANDLE_VALUE;
    }

    std::wstring activePath = logPath;
    ArchiveOldLog(activePath, archiveFolder, keep);
    HANDLE h = OpenLogHandle(activePath);
    bool usedFallback = false;

    if (h == INVALID_HANDLE_VALUE) {
        std::wstring localAppData = GetEnvVarW(L"LOCALAPPDATA");
        if (!localAppData.empty()) {
            if (localAppData.back() != L'\\' && localAppData.back() != L'/') {
                localAppData.push_back(L'\\');
            }
            std::wstring dir = localAppData + L"GTAIV.ModernUnlock";
            CreateDirectoryW(dir.c_str(), nullptr);
            std::wstring candidate = dir + L"\\GTAIV.ModernUnlock.log";
            ArchiveOldLog(candidate, archiveFolder, keep);
            h = OpenLogHandle(candidate);
            if (h != INVALID_HANDLE_VALUE) {
                activePath = candidate;
                usedFallback = true;
            }
        }
    }

    if (h == INVALID_HANDLE_VALUE) {
        std::wstring tempDir = GetTempDirW();
        if (!tempDir.empty()) {
            if (tempDir.back() != L'\\' && tempDir.back() != L'/') {
                tempDir.push_back(L'\\');
            }
            std::wstring candidate = tempDir + L"GTAIV.ModernUnlock.log";
            h = OpenLogHandle(candidate);
            if (h != INVALID_HANDLE_VALUE) {
                activePath = candidate;
                usedFallback = true;
            }
        }
    }

    g_logHandle = h;
    g_atomicLogHandle.store(h, std::memory_order_release);

    if (g_logHandle != INVALID_HANDLE_VALUE) {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        char header[512]{};
        int n = std::snprintf(header, sizeof(header),
            "========================================================================\n"
            " GTAIV.ModernUnlock ASI Plugin Log  (%04u-%02u-%02u %02u:%02u:%02u)\n"
            "========================================================================\n",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        if (n > 0) {
            WriteRawHandle(g_logHandle, header, static_cast<size_t>(std::min<int>(n, sizeof(header) - 1)));
        }

        if (usedFallback) {
            std::string primaryUtf8 = Paths::ToUtf8(logPath);
            std::string activeUtf8 = Paths::ToUtf8(activePath);
            char warnLine[1024]{};
            int wn = std::snprintf(warnLine, sizeof(warnLine),
                "[%02u:%02u:%02u.%03u] [WARN ] Primary log path unwritable ('%s'); using fallback '%s'.\n",
                st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                primaryUtf8.c_str(), activeUtf8.c_str());
            if (wn > 0) {
                WriteRawHandle(g_logHandle, warnLine, static_cast<size_t>(std::min<int>(wn, sizeof(warnLine) - 1)));
            }
        }

        FlushFileBuffers(g_logHandle);
    }
}

void Logger::Shutdown(bool processTerminating) {
    if (processTerminating) {
        // Under DLL_PROCESS_DETACH with lpReserved != nullptr, other threads may have been
        // terminated while holding g_logMutex or CRT locks. Do NOT acquire mutexes or call CRT fclose.
        return;
    }

    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logHandle != INVALID_HANDLE_VALUE) {
        static constexpr char kShutdownMsg[] = "=== Logger shutting down ===\n";
        WriteRawHandle(g_logHandle, kShutdownMsg, sizeof(kShutdownMsg) - 1);
        FlushFileBuffers(g_logHandle);
        g_atomicLogHandle.store(INVALID_HANDLE_VALUE, std::memory_order_release);
        CloseHandle(g_logHandle);
        g_logHandle = INVALID_HANDLE_VALUE;
    }
}

void Logger::SetVerbose(bool verbose) {
    g_verbose.store(verbose, std::memory_order_relaxed);
}

void Logger::Log(LogLevel level, const char* fmt, ...) {
    if (level == LogLevel::Debug && !g_verbose.load(std::memory_order_relaxed)) {
        return;
    }

    char buffer[2048];
    va_list args;
    va_start(args, fmt);
    int len = std::vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);
    if (len < 0) {
        return;
    }
    buffer[sizeof(buffer) - 1] = '\0';

    WriteLine(level, buffer);
}

void Logger::WriteLine(LogLevel level, const char* msg) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logHandle == INVALID_HANDLE_VALUE) {
        return;
    }

    SYSTEMTIME st{};
    GetLocalTime(&st);

    char line[2304];
    int n = std::snprintf(line, sizeof(line), "[%02u:%02u:%02u.%03u] [%s] %s\n",
                          st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                          LevelToStr(level), msg ? msg : "");
    if (n > 0) {
        size_t writeLen = static_cast<size_t>(std::min<int>(n, sizeof(line) - 1));
        WriteRawHandle(g_logHandle, line, writeLen);
        FlushFileBuffers(g_logHandle);
    }
}

void Logger::EmergencyLog(const char* msg) {
    if (!msg || !*msg) {
        return;
    }

    std::unique_lock<std::mutex> lock(g_logMutex, std::try_to_lock);
    HANDLE h = g_atomicLogHandle.load(std::memory_order_acquire);

    const size_t msgLen = std::strlen(msg);
    const bool hasNewline = (msgLen > 0 && msg[msgLen - 1] == '\n');

    if (h != INVALID_HANDLE_VALUE) {
        WriteRawHandle(h, msg, msgLen);
        if (!hasNewline) {
            WriteRawHandle(h, "\n", 1);
        }
        if (lock.owns_lock()) {
            FlushFileBuffers(h);
        }
    }

    OutputDebugStringA(msg);
    if (!hasNewline) {
        OutputDebugStringA("\n");
    }
}

} // namespace ModernUnlock
