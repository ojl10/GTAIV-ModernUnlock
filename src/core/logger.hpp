#pragma once

#include <cstdint>
#include <string>

namespace ModernUnlock {

enum class LogLevel {
    Info,
    Warn,
    Error,
    Debug
};

class Logger {
public:
    static void Init(const std::wstring& logPath, bool verbose);
    static void Shutdown(bool processTerminating = false);
    static void SetVerbose(bool verbose);
    static void Log(LogLevel level, const char* fmt, ...);
    static void EmergencyLog(const char* msg);

private:
    static void WriteLine(LogLevel level, const char* msg);
};

} // namespace ModernUnlock

#define LOG_INFO(fmt, ...)  ::ModernUnlock::Logger::Log(::ModernUnlock::LogLevel::Info,  fmt, ##__VA_ARGS__)
#define LOG_WARN(fmt, ...)  ::ModernUnlock::Logger::Log(::ModernUnlock::LogLevel::Warn,  fmt, ##__VA_ARGS__)
#define LOG_ERROR(fmt, ...) ::ModernUnlock::Logger::Log(::ModernUnlock::LogLevel::Error, fmt, ##__VA_ARGS__)
#define LOG_DEBUG(fmt, ...) ::ModernUnlock::Logger::Log(::ModernUnlock::LogLevel::Debug, fmt, ##__VA_ARGS__)
