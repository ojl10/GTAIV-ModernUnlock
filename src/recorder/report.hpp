#pragma once

#include "recorder/analysis.hpp"
#include "recorder/flight_format.hpp"

#include <string>

namespace ModernUnlock::Flight {

// A self-contained HTML page: no network access, works offline.
std::string BuildHtml(const File& f, const Analysis& a);

// Writes "Last session report.html" and a dated copy in reports\. Returns the path, or empty on failure.
std::wstring WriteReport(const File& f, const Analysis& a, const std::wstring& folder, size_t keep);

// Is a session worth a report? The game sometimes starts twice, and the first try ends before its first frame.
bool IsWorthReporting(const File& f);

} // namespace ModernUnlock::Flight
