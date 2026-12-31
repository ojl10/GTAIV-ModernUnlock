#pragma once

#include <string>

namespace ModernUnlock::Service {

// A background thread that looks after everything that is not tied to a frame: settings, memory, scripts, the
// crash handler and freezes.
void Start(const std::wstring& iniPath);
void Stop();

} // namespace ModernUnlock::Service
