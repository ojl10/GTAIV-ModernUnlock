#include "core/config.hpp"
#include "default_ini.hpp"

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <utility>

namespace ModernUnlock {

namespace {

const ModConfig g_defaultConfig{};

// Points at an immutable object. Superseded ones are leaked on purpose: other threads may still hold a
// reference, a reload is a rare manual action, and one object is a few hundred bytes.
std::atomic<const ModConfig*> g_config{ &g_defaultConfig };

std::string TrimAscii(std::string_view sv) {
    size_t start = 0;
    while (start < sv.size() && (sv[start] == ' ' || sv[start] == '\t' || sv[start] == '\r' || sv[start] == '\n')) {
        ++start;
    }
    size_t end = sv.size();
    while (end > start && (sv[end - 1] == ' ' || sv[end - 1] == '\t' || sv[end - 1] == '\r' || sv[end - 1] == '\n')) {
        --end;
    }
    return std::string(sv.substr(start, end - start));
}

std::string ToLowerAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string StripInlineComment(std::string_view sv) {
    for (size_t i = 0; i < sv.size(); ++i) {
        if (sv[i] == ';' || sv[i] == '#') {
            return TrimAscii(sv.substr(0, i));
        }
    }
    return TrimAscii(sv);
}

bool DecodeIniBytesToUtf8(const std::string& raw, std::string& outUtf8) {
    if (raw.empty()) {
        outUtf8.clear();
        return true;
    }

    const auto* bytes = reinterpret_cast<const unsigned char*>(raw.data());
    const size_t len = raw.size();

    // UTF-8 BOM: EF BB BF
    if (len >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF) {
        outUtf8.assign(raw.data() + 3, len - 3);
        return true;
    }

    // UTF-16LE BOM: FF FE
    if (len >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE) {
        const size_t wcharCount = (len - 2) / sizeof(wchar_t);
        if (wcharCount == 0) {
            outUtf8.clear();
            return true;
        }
        std::wstring wide(wcharCount, L'\0');
        std::memcpy(wide.data(), raw.data() + 2, wcharCount * sizeof(wchar_t));
        int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                         nullptr, 0, nullptr, nullptr);
        if (needed <= 0) {
            return false;
        }
        outUtf8.resize(static_cast<size_t>(needed));
        WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                            outUtf8.data(), needed, nullptr, nullptr);
        return true;
    }

    // Validate strict UTF-8 first
    int wideLen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw.data(), static_cast<int>(len), nullptr, 0);
    if (wideLen > 0) {
        outUtf8 = raw;
        return true;
    }

    // Fallback to system ANSI code page -> UTF-16 -> UTF-8
    wideLen = MultiByteToWideChar(CP_ACP, 0, raw.data(), static_cast<int>(len), nullptr, 0);
    if (wideLen <= 0) {
        outUtf8 = raw;
        return false;
    }
    std::wstring wide(static_cast<size_t>(wideLen), L'\0');
    MultiByteToWideChar(CP_ACP, 0, raw.data(), static_cast<int>(len), wide.data(), wideLen);
    int utf8Len = WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideLen, nullptr, 0, nullptr, nullptr);
    if (utf8Len <= 0) {
        outUtf8 = raw;
        return false;
    }
    outUtf8.resize(static_cast<size_t>(utf8Len));
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideLen, outUtf8.data(), utf8Len, nullptr, nullptr);
    return true;
}

struct IniSection {
    std::unordered_map<std::string, std::string> values;
    std::vector<std::string> order; // keys as first seen
};
using IniMap = std::unordered_map<std::string, IniSection>;

IniMap ParseIniFile(const std::wstring& path, std::vector<std::string>& warnings, bool* opened = nullptr) {
    IniMap sections;
    if (opened) *opened = false;

    HANDLE hFile = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return sections;
    }

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart <= 0) {
        CloseHandle(hFile);
        return sections;
    }
    if (opened) *opened = true;

    // Cap INI size at 4 MB to avoid excessive allocations
    constexpr LONGLONG kMaxIniBytes = 4LL * 1024 * 1024;
    if (fileSize.QuadPart > kMaxIniBytes) {
        CloseHandle(hFile);
        warnings.push_back("INI file exceeds 4 MB limit; falling back to defaults.");
        return sections;
    }

    std::string raw(static_cast<size_t>(fileSize.QuadPart), '\0');
    DWORD totalRead = 0;
    while (totalRead < static_cast<DWORD>(raw.size())) {
        DWORD chunk = 0;
        if (!ReadFile(hFile, raw.data() + totalRead, static_cast<DWORD>(raw.size()) - totalRead, &chunk, nullptr) || chunk == 0) {
            break;
        }
        totalRead += chunk;
    }
    CloseHandle(hFile);
    raw.resize(totalRead);

    std::string utf8;
    DecodeIniBytesToUtf8(raw, utf8);

    std::string currentSection;
    size_t pos = 0;
    while (pos < utf8.size()) {
        size_t nl = utf8.find('\n', pos);
        std::string_view lineView;
        if (nl == std::string::npos) {
            lineView = std::string_view(utf8).substr(pos);
            pos = utf8.size();
        } else {
            lineView = std::string_view(utf8).substr(pos, nl - pos);
            pos = nl + 1;
        }

        std::string line = TrimAscii(lineView);
        if (line.empty() || line[0] == ';' || line[0] == '#') {
            continue;
        }

        if (line[0] == '[') {
            size_t close = line.find(']');
            if (close != std::string::npos) {
                currentSection = ToLowerAscii(TrimAscii(std::string_view(line).substr(1, close - 1)));
                sections[currentSection]; // remember that the section exists, even if it stays empty
            }
            continue;
        }

        size_t eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }

        std::string key = ToLowerAscii(TrimAscii(std::string_view(line).substr(0, eq)));
        std::string val = StripInlineComment(std::string_view(line).substr(eq + 1));
        if (!key.empty()) {
            IniSection& section = sections[currentSection];
            if (section.values.find(key) == section.values.end()) {
                section.order.push_back(key);
            }
            section.values[key] = std::move(val);
        }
    }

    return sections;
}

const std::string* FindKey(const IniMap& ini, const char* section, const char* key) {
    auto sIt = ini.find(ToLowerAscii(section));
    if (sIt == ini.end()) {
        return nullptr;
    }
    auto kIt = sIt->second.values.find(ToLowerAscii(key));
    if (kIt == sIt->second.values.end()) {
        return nullptr;
    }
    return &kIt->second;
}

std::string SanitizeForLog(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) {
        if (c == '\0') {
            out += "\\0";
        } else {
            out.push_back(c);
        }
    }
    return out;
}

bool ParseStrictInt32(const std::string& str, int32_t& outVal) {
    if (str.empty() || str.find('\0') != std::string::npos) return false;
    errno = 0;
    char* end = nullptr;
    long v = std::strtol(str.c_str(), &end, 10);
    if (end == str.c_str() || static_cast<size_t>(end - str.c_str()) != str.size() || errno == ERANGE) {
        return false;
    }
    if (v < INT32_MIN || v > INT32_MAX) {
        return false;
    }
    outVal = static_cast<int32_t>(v);
    return true;
}

bool ParseStrictUInt32AutoBase(const std::string& str, uint32_t& outVal) {
    if (str.empty() || str[0] == '-' || str.find('\0') != std::string::npos) return false;
    errno = 0;
    char* end = nullptr;
    unsigned long v = std::strtoul(str.c_str(), &end, 0);
    if (end == str.c_str() || static_cast<size_t>(end - str.c_str()) != str.size() || errno == ERANGE) {
        return false;
    }
    outVal = static_cast<uint32_t>(v);
    return true;
}

bool ReadBool(const IniMap& ini, const char* section, const char* key, bool defaultVal,
              std::vector<std::string>& warnings) {
    const std::string* raw = FindKey(ini, section, key);
    if (!raw || raw->empty()) return defaultVal;

    if (raw->find('\0') == std::string::npos) {
        std::string lower = ToLowerAscii(*raw);
        if (lower == "1" || lower == "true" || lower == "yes" || lower == "on") return true;
        if (lower == "0" || lower == "false" || lower == "no" || lower == "off") return false;

        int32_t num = 0;
        if (ParseStrictInt32(*raw, num)) {
            return num != 0;
        }
    }

    warnings.push_back(std::string("[") + section + "] " + key + "='" + SanitizeForLog(*raw) +
                       "' is invalid; using default (" + (defaultVal ? "1" : "0") + ").");
    return defaultVal;
}

int32_t ReadInt32(const IniMap& ini, const char* section, const char* key, int32_t defaultVal,
                  std::vector<std::string>& warnings) {
    const std::string* raw = FindKey(ini, section, key);
    if (!raw || raw->empty()) return defaultVal;

    int32_t val = 0;
    if (ParseStrictInt32(*raw, val)) {
        return val;
    }

    warnings.push_back(std::string("[") + section + "] " + key + "='" + SanitizeForLog(*raw) +
                       "' is not a valid integer; using default (" + std::to_string(defaultVal) + ").");
    return defaultVal;
}

uint32_t ReadUInt32HexOrDec(const IniMap& ini, const char* section, const char* key, uint32_t defaultVal,
                            std::vector<std::string>& warnings) {
    const std::string* raw = FindKey(ini, section, key);
    if (!raw || raw->empty()) return defaultVal;

    uint32_t val = 0;
    if (ParseStrictUInt32AutoBase(*raw, val)) {
        return val;
    }

    char hexBuf[32]{};
    std::snprintf(hexBuf, sizeof(hexBuf), "0x%X", defaultVal);
    warnings.push_back(std::string("[") + section + "] " + key + "='" + SanitizeForLog(*raw) +
                       "' is not a valid integer/hex value; using default (" + hexBuf + ").");
    return defaultVal;
}

int32_t ReadClampedInt32(const IniMap& ini, const char* section, const char* key, int32_t defaultVal,
                         int32_t lo, int32_t hi, std::vector<std::string>& warnings) {
    const int32_t raw = ReadInt32(ini, section, key, defaultVal, warnings);
    const int32_t val = std::clamp(raw, lo, hi);
    if (val != raw) {
        warnings.push_back(std::string("[") + section + "] " + key + "=" + std::to_string(raw) + " out of range [" +
                           std::to_string(lo) + ", " + std::to_string(hi) + "]; clamped to " + std::to_string(val) + ".");
    }
    return val;
}

// 0 = no cap, otherwise 15..300
int32_t ReadFpsCap(const IniMap& ini, const char* section, const char* key, int32_t defaultVal,
                   std::vector<std::string>& warnings) {
    const int32_t raw = ReadInt32(ini, section, key, defaultVal, warnings);
    int32_t val = raw;
    if (raw < 0) {
        val = 0;
        warnings.push_back(std::string("[") + section + "] " + key + " < 0; clamped to 0 (unlocked).");
    } else if (raw > 0 && raw < 15) {
        val = 15;
        warnings.push_back(std::string("[") + section + "] " + key + "=" + std::to_string(raw) +
                           " below playable minimum 15; clamped to 15 FPS.");
    }
    return std::min(val, kEngineMaxFps);
}

std::vector<MissionCap> ReadMissionCaps(const IniMap& ini, std::vector<MissionCap> defaults,
                                        std::vector<std::string>& warnings) {
    auto it = ini.find("missioncaps");
    if (it == ini.end()) {
        return defaults; // an INI from an older version: keep the built-in list
    }
    std::vector<MissionCap> caps;
    for (const std::string& name : it->second.order) {
        const std::string& raw = it->second.values.at(name);
        int32_t fps = 0;
        if (!ParseStrictInt32(raw, fps)) {
            warnings.push_back("[MissionCaps] " + SanitizeForLog(name) + "='" + SanitizeForLog(raw) +
                               "' is not a number; ignored.");
            continue;
        }
        fps = std::max(fps, 0); // 0 = never cap these scripts
        if (fps > 0 && fps < 15) {
            warnings.push_back("[MissionCaps] " + SanitizeForLog(name) + "=" + std::to_string(fps) +
                               " below playable minimum 15; clamped to 15 FPS.");
            fps = 15;
        }
        caps.push_back({ name, std::min(fps, kEngineMaxFps) });
    }
    return caps;
}

} // namespace

void Config::WriteDefaultIfMissing(const std::wstring& iniPath) {
    DWORD attrs = GetFileAttributesW(iniPath.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        return;
    }

    FILE* f = _wfopen(iniPath.c_str(), L"w");
    if (!f) {
        return;
    }

    fputs(kDefaultIni, f);
    fclose(f);
}

namespace {

std::atomic<bool> g_companion{ false };

ModConfig ReadConfig(const IniMap& ini, ModConfig cfg) {
    // [Boot]
    cfg.checkDependencies       = ReadBool(ini, "Boot", "CheckDependencies", true, cfg.warnings);
    cfg.crashLogger             = ReadBool(ini, "Boot", "CrashLogger", true, cfg.warnings);
    cfg.crashDumps              = ReadBool(ini, "Boot", "CrashDumps", true, cfg.warnings);
    cfg.skipStartupSleep        = ReadBool(ini, "Boot", "SkipStartupSleep", true, cfg.warnings);
    cfg.forceBorderlessWindowed = ReadBool(ini, "Boot", "ForceBorderlessWindowed", true, cfg.warnings);
    cfg.disableMemRestrictions  = ReadBool(ini, "Boot", "DisableMemRestrictions", true, cfg.warnings);

    // [VRAM]
    cfg.fixModernVRAM           = ReadBool(ini, "VRAM", "FixModernVRAM", true, cfg.warnings);

    int32_t rawOverride = ReadInt32(ini, "VRAM", "OverrideVRAM_MB", 0, cfg.warnings);
    if (rawOverride < 0) {
        cfg.warnings.push_back("[VRAM] OverrideVRAM_MB < 0; clamped to 0 (auto-detect).");
        cfg.overrideVRAM_MB = 0;
    } else if (rawOverride == 0) {
        cfg.overrideVRAM_MB = 0;
    } else {
        uint32_t clamped = std::clamp(static_cast<uint32_t>(rawOverride), 512u, 4095u);
        if (clamped != static_cast<uint32_t>(rawOverride)) {
            cfg.warnings.push_back("[VRAM] OverrideVRAM_MB=" + std::to_string(rawOverride) +
                                   " out of safe 32-bit range [512, 4095]; clamped to " + std::to_string(clamped) + " MB.");
        }
        cfg.overrideVRAM_MB = clamped;
    }

    int32_t rawMinVram = ReadInt32(ini, "VRAM", "MinVRAM_MB", 2048, cfg.warnings);
    uint32_t clampedMinVram = static_cast<uint32_t>(std::clamp(rawMinVram, 512, 4095));
    if (static_cast<int32_t>(clampedMinVram) != rawMinVram) {
        cfg.warnings.push_back("[VRAM] MinVRAM_MB=" + std::to_string(rawMinVram) +
                               " out of safe 32-bit range [512, 4095]; clamped to " + std::to_string(clampedMinVram) + " MB.");
    }
    cfg.minVRAM_MB = clampedMinVram;

    int32_t rawArena = ReadInt32(ini, "VRAM", "ExpandStreamingArenaMB", 400, cfg.warnings);
    uint32_t clampedArena = static_cast<uint32_t>(std::clamp(rawArena, 0, 512));
    if (static_cast<int32_t>(clampedArena) != rawArena) {
        cfg.warnings.push_back("[VRAM] ExpandStreamingArenaMB=" + std::to_string(rawArena) +
                               " out of range [0, 512]; clamped to " + std::to_string(clampedArena) + " MB.");
    }
    cfg.expandStreamingArenaMB = clampedArena;
    cfg.adaptiveStreaming = ReadBool(ini, "VRAM", "AdaptiveStreaming", true, cfg.warnings);

    // [Framerate]
    cfg.unlockLoadingFPS       = ReadBool(ini, "Framerate", "UnlockLoadingFPS", true, cfg.warnings);
    cfg.fixMillisecondClocks   = ReadBool(ini, "Framerate", "FixMillisecondClocks", true, cfg.warnings);
    cfg.fixHighFPSPhysics      = ReadBool(ini, "Framerate", "FixHighFPSPhysics", true, cfg.warnings);
    cfg.fixAiAndTrafficHighFPS = ReadBool(ini, "Framerate", "FixAiAndTrafficHighFPS", true, cfg.warnings);
    cfg.fixCameraHighFPS       = ReadBool(ini, "Framerate", "FixCameraHighFPS", true, cfg.warnings);

    int32_t rawCamDelay = ReadInt32(ini, "Framerate", "CameraAutoCenterDelayMs", 2500, cfg.warnings);
    if (rawCamDelay < -1) {
        cfg.warnings.push_back("[Framerate] CameraAutoCenterDelayMs < -1; clamped to -1 (always disabled on foot).");
        rawCamDelay = -1;
    } else if (rawCamDelay > 60000) {
        cfg.warnings.push_back("[Framerate] CameraAutoCenterDelayMs > 60000; clamped to 60000 ms.");
        rawCamDelay = 60000;
    }
    cfg.cameraAutoCenterDelayMs = rawCamDelay;

    int32_t rawTargetFps = ReadInt32(ini, "Framerate", "TargetFPS", 0, cfg.warnings);
    if (rawTargetFps > 0 && rawTargetFps < 15) {
        cfg.warnings.push_back("[Framerate] TargetFPS=" + std::to_string(rawTargetFps) +
                               " below playable minimum 15; clamped to 15 FPS.");
        rawTargetFps = 15;
    } else if (rawTargetFps > kEngineMaxFps) {
        cfg.warnings.push_back("[Framerate] TargetFPS=" + std::to_string(rawTargetFps) +
                               " is above the engine's ceiling; clamped to 300 FPS.");
        rawTargetFps = kEngineMaxFps;
    }
    cfg.targetFPS = rawTargetFps;

    cfg.cutsceneFPSLimit   = ReadFpsCap(ini, "Framerate", "CutsceneFPSLimit", 60, cfg.warnings);
    cfg.minigameFPSLimit   = ReadFpsCap(ini, "Framerate", "MinigameFPSLimit", 30, cfg.warnings);
    cfg.backgroundFPSLimit = ReadFpsCap(ini, "Framerate", "BackgroundFPSLimit", 30, cfg.warnings);

    cfg.qteCapHotkey = ReadUInt32HexOrDec(ini, "Framerate", "QTECapHotkey", 0x79, cfg.warnings);

    int32_t rawQteFps = ReadInt32(ini, "Framerate", "QTECapFPS", 30, cfg.warnings);
    int32_t clampedQteFps = std::clamp(rawQteFps, 15, 60);
    if (clampedQteFps != rawQteFps) {
        cfg.warnings.push_back("[Framerate] QTECapFPS=" + std::to_string(rawQteFps) +
                               " out of range [15, 60]; clamped to " + std::to_string(clampedQteFps) + " FPS.");
    }
    cfg.qteCapFPS = clampedQteFps;

    // [HighFPS]
    cfg.fixWater           = ReadBool(ini, "HighFPS", "FixWater", true, cfg.warnings);
    cfg.fixHelicopters     = ReadBool(ini, "HighFPS", "FixHelicopters", true, cfg.warnings);
    cfg.fixCameraShake     = ReadBool(ini, "HighFPS", "FixCameraShake", true, cfg.warnings);
    cfg.fixAimZoom         = ReadBool(ini, "HighFPS", "FixAimZoom", true, cfg.warnings);
    cfg.fixDrunkDriving    = ReadBool(ini, "HighFPS", "FixDrunkDriving", true, cfg.warnings);
    cfg.fixLadders         = ReadBool(ini, "HighFPS", "FixLadders", true, cfg.warnings);
    cfg.fixScriptedObjects = ReadBool(ini, "HighFPS", "FixScriptedObjects", true, cfg.warnings);
    cfg.fixInterface       = ReadBool(ini, "HighFPS", "FixInterface", true, cfg.warnings);

    // [MissionCaps]
    cfg.missionCaps = ReadMissionCaps(ini, ModConfig{}.missionCaps, cfg.warnings);

    // [Overlay]
    cfg.showOverlay   = ReadBool(ini, "Overlay", "ShowOverlay", false, cfg.warnings);
    cfg.overlayHotkey = ReadUInt32HexOrDec(ini, "Overlay", "OverlayHotkey", 0x7A, cfg.warnings);
    cfg.overlayCorner = ReadClampedInt32(ini, "Overlay", "OverlayCorner", 1, 0, 3, cfg.warnings);
    cfg.overlayScale  = ReadClampedInt32(ini, "Overlay", "OverlayScale", 100, 50, 300, cfg.warnings);
    cfg.showMessages  = ReadBool(ini, "Overlay", "ShowMessages", true, cfg.warnings);

    // [FlightRecorder]
    cfg.recorderEnabled = ReadBool(ini, "FlightRecorder", "Enabled", true, cfg.warnings);
    cfg.recorderReport  = ReadClampedInt32(ini, "FlightRecorder", "Report", 2, 0, 2, cfg.warnings);
    cfg.keepReports     = ReadClampedInt32(ini, "FlightRecorder", "KeepReports", 10, 1, 100, cfg.warnings);

    // [Compatibility]
    {
        const std::string* raw = FindKey(ini, "Compatibility", "FusionFixCompanion");
        if (raw && !raw->empty() && ToLowerAscii(*raw) != "auto") {
            cfg.fusionFixCompanion = ReadBool(ini, "Compatibility", "FusionFixCompanion", true, cfg.warnings) ? 1 : 0;
        }
    }

    // [Logging]
    cfg.verbose = ReadBool(ini, "Logging", "Verbose", true, cfg.warnings);
    cfg.keepLogs = ReadClampedInt32(ini, "Logging", "KeepLogs", 10, 1, 100, cfg.warnings);

    if (g_companion.load(std::memory_order_relaxed)) {
        cfg.companion = true;
        cfg.skipStartupSleep = false;
        cfg.forceBorderlessWindowed = false;
        cfg.disableMemRestrictions = false;
        cfg.fixModernVRAM = false;
        cfg.expandStreamingArenaMB = 0;
        cfg.adaptiveStreaming = false;
        cfg.unlockLoadingFPS = false;
        cfg.fixMillisecondClocks = false;
        cfg.fixHighFPSPhysics = false;
        cfg.fixAiAndTrafficHighFPS = false;
        cfg.fixCameraHighFPS = false;
        cfg.fixWater = false;
        cfg.fixHelicopters = false;
        cfg.fixCameraShake = false;
        cfg.fixAimZoom = false;
        cfg.fixDrunkDriving = false;
        cfg.fixLadders = false;
        cfg.fixScriptedObjects = false;
        cfg.fixInterface = false;
        cfg.targetFPS = 0;
        cfg.cutsceneFPSLimit = 0;
        cfg.minigameFPSLimit = 0;
    }
    return cfg;
}

} // namespace

void Config::Load(const std::wstring& iniPath) {
    WriteDefaultIfMissing(iniPath);
    ModConfig cfg{};
    const IniMap ini = ParseIniFile(iniPath, cfg.warnings);
    g_config.store(new ModConfig(ReadConfig(ini, std::move(cfg))), std::memory_order_release);
}

bool Config::Reload(const std::wstring& iniPath) {
    ModConfig cfg{};
    bool opened = false;
    const IniMap ini = ParseIniFile(iniPath, cfg.warnings, &opened);
    if (!opened || ini.empty()) return false;
    g_config.store(new ModConfig(ReadConfig(ini, std::move(cfg))), std::memory_order_release);
    return true;
}

void Config::SetCompanionMode(bool on) {
    g_companion.store(on, std::memory_order_relaxed);
}

int32_t Config::ReadCompanionSetting(const std::wstring& iniPath) {
    ModConfig cfg{};
    const IniMap ini = ParseIniFile(iniPath, cfg.warnings);
    return ReadConfig(ini, std::move(cfg)).fusionFixCompanion;
}

const ModConfig& Config::Get() {
    return *g_config.load(std::memory_order_acquire);
}

std::vector<std::string> Config::RestartOnlyChanges(const ModConfig& a, const ModConfig& b) {
    std::vector<std::string> out;
    const auto check = [&](bool changed, const char* key) {
        if (changed) out.emplace_back(key);
    };
    check(a.checkDependencies != b.checkDependencies, "CheckDependencies");
    check(a.crashLogger != b.crashLogger, "CrashLogger");
    check(a.crashDumps != b.crashDumps, "CrashDumps");
    check(a.skipStartupSleep != b.skipStartupSleep, "SkipStartupSleep");
    check(a.forceBorderlessWindowed != b.forceBorderlessWindowed, "ForceBorderlessWindowed");
    check(a.disableMemRestrictions != b.disableMemRestrictions, "DisableMemRestrictions");
    check(a.fixModernVRAM != b.fixModernVRAM, "FixModernVRAM");
    check(a.overrideVRAM_MB != b.overrideVRAM_MB, "OverrideVRAM_MB");
    check(a.minVRAM_MB != b.minVRAM_MB, "MinVRAM_MB");
    check(a.expandStreamingArenaMB != b.expandStreamingArenaMB, "ExpandStreamingArenaMB");
    check(a.unlockLoadingFPS != b.unlockLoadingFPS, "UnlockLoadingFPS");
    check(a.fixMillisecondClocks != b.fixMillisecondClocks, "FixMillisecondClocks");
    check(a.fixHighFPSPhysics != b.fixHighFPSPhysics, "FixHighFPSPhysics");
    check(a.fixAiAndTrafficHighFPS != b.fixAiAndTrafficHighFPS, "FixAiAndTrafficHighFPS");
    check(a.fixCameraHighFPS != b.fixCameraHighFPS, "FixCameraHighFPS");
    check((a.cameraAutoCenterDelayMs == 0) != (b.cameraAutoCenterDelayMs == 0), "CameraAutoCenterDelayMs");
    check(a.fixWater != b.fixWater, "FixWater");
    check(a.fixHelicopters != b.fixHelicopters, "FixHelicopters");
    check(a.fixCameraShake != b.fixCameraShake, "FixCameraShake");
    check(a.fixAimZoom != b.fixAimZoom, "FixAimZoom");
    check(a.fixDrunkDriving != b.fixDrunkDriving, "FixDrunkDriving");
    check(a.fixLadders != b.fixLadders, "FixLadders");
    check(a.fixScriptedObjects != b.fixScriptedObjects, "FixScriptedObjects");
    check(a.fixInterface != b.fixInterface, "FixInterface");
    check(a.recorderEnabled != b.recorderEnabled, "[FlightRecorder] Enabled");
    check(a.fusionFixCompanion != b.fusionFixCompanion, "FusionFixCompanion");
    return out;
}

bool Config::WildcardMatch(const char* pattern, const char* text) {
    if (!pattern || !text) return false;
    const auto lower = [](char c) { return std::tolower(static_cast<unsigned char>(c)); };
    const char* star = nullptr;
    const char* retry = nullptr;
    while (*text) {
        if (*pattern == '*') {
            star = pattern++;
            retry = text;
        } else if (*pattern == '?' || (*pattern && lower(*pattern) == lower(*text))) {
            ++pattern;
            ++text;
        } else if (star) {
            pattern = star + 1;
            text = ++retry;
        } else {
            return false;
        }
    }
    while (*pattern == '*') ++pattern;
    return *pattern == '\0';
}

int32_t Config::MissionCapFor(const ModConfig& cfg, const char* scriptName) {
    if (!scriptName || !*scriptName) return 0;
    // The first line that matches counts, so exceptions can go above a wildcard.
    for (const MissionCap& cap : cfg.missionCaps) {
        if (WildcardMatch(cap.pattern.c_str(), scriptName)) {
            return cap.fps;
        }
    }
    return 0;
}

} // namespace ModernUnlock
