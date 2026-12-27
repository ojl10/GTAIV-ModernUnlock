#include "core/config.hpp"

#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>

namespace ModernUnlock {

ModConfig Config::s_config{};

namespace {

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

using IniMap = std::unordered_map<std::string, std::unordered_map<std::string, std::string>>;

IniMap ParseIniFile(const std::wstring& path, std::vector<std::string>& warnings) {
    IniMap sections;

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
            sections[currentSection][key] = std::move(val);
        }
    }

    return sections;
}

const std::string* FindKey(const IniMap& ini, const char* section, const char* key) {
    auto sIt = ini.find(ToLowerAscii(section));
    if (sIt == ini.end()) {
        return nullptr;
    }
    auto kIt = sIt->second.find(ToLowerAscii(key));
    if (kIt == sIt->second.end()) {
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

    static const char* kDefaultIni =
        "; GTAIV.ModernUnlock.ini - Auto-generated default configuration\n\n"
        "[Boot]\n"
        "CheckDependencies=1\n"
        "CrashLogger=1\n"
        "SkipStartupSleep=1\n"
        "ForceBorderlessWindowed=1\n"
        "DisableMemRestrictions=1\n\n"
        "[VRAM]\n"
        "FixModernVRAM=1\n"
        "OverrideVRAM_MB=0\n"
        "MinVRAM_MB=2048\n"
        "ExpandStreamingArenaMB=400\n\n"
        "[Framerate]\n"
        "UnlockLoadingFPS=1\n"
        "FixMillisecondClocks=1\n"
        "FixHighFPSPhysics=1\n"
        "FixAiAndTrafficHighFPS=1\n"
        "FixCameraHighFPS=1\n"
        "CameraAutoCenterDelayMs=2500\n"
        "TargetFPS=0\n"
        "CutsceneFPSLimit=60\n"
        "MinigameFPSLimit=30\n"
        "QTECapHotkey=0x79\n"
        "QTECapFPS=30\n\n"
        "[Logging]\n"
        "Verbose=1\n";

    fputs(kDefaultIni, f);
    fclose(f);
}

void Config::Load(const std::wstring& iniPath) {
    WriteDefaultIfMissing(iniPath);

    ModConfig cfg{};
    const IniMap ini = ParseIniFile(iniPath, cfg.warnings);

    // [Boot]
    cfg.checkDependencies       = ReadBool(ini, "Boot", "CheckDependencies", true, cfg.warnings);
    cfg.crashLogger             = ReadBool(ini, "Boot", "CrashLogger", true, cfg.warnings);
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
    }
    cfg.targetFPS = rawTargetFps;

    int32_t rawCutsceneFps = ReadInt32(ini, "Framerate", "CutsceneFPSLimit", 60, cfg.warnings);
    if (rawCutsceneFps < 0) {
        cfg.warnings.push_back("[Framerate] CutsceneFPSLimit < 0; clamped to 0 (unlocked).");
        rawCutsceneFps = 0;
    } else if (rawCutsceneFps > 0 && rawCutsceneFps < 15) {
        cfg.warnings.push_back("[Framerate] CutsceneFPSLimit=" + std::to_string(rawCutsceneFps) +
                               " below playable minimum 15; clamped to 15 FPS.");
        rawCutsceneFps = 15;
    }
    cfg.cutsceneFPSLimit = rawCutsceneFps;

    int32_t rawMinigameFps = ReadInt32(ini, "Framerate", "MinigameFPSLimit", 30, cfg.warnings);
    if (rawMinigameFps < 0) {
        cfg.warnings.push_back("[Framerate] MinigameFPSLimit < 0; clamped to 0 (unlocked).");
        rawMinigameFps = 0;
    } else if (rawMinigameFps > 0 && rawMinigameFps < 15) {
        cfg.warnings.push_back("[Framerate] MinigameFPSLimit=" + std::to_string(rawMinigameFps) +
                               " below playable minimum 15; clamped to 15 FPS.");
        rawMinigameFps = 15;
    }
    cfg.minigameFPSLimit = rawMinigameFps;

    cfg.qteCapHotkey = ReadUInt32HexOrDec(ini, "Framerate", "QTECapHotkey", 0x79, cfg.warnings);

    int32_t rawQteFps = ReadInt32(ini, "Framerate", "QTECapFPS", 30, cfg.warnings);
    int32_t clampedQteFps = std::clamp(rawQteFps, 15, 60);
    if (clampedQteFps != rawQteFps) {
        cfg.warnings.push_back("[Framerate] QTECapFPS=" + std::to_string(rawQteFps) +
                               " out of range [15, 60]; clamped to " + std::to_string(clampedQteFps) + " FPS.");
    }
    cfg.qteCapFPS = clampedQteFps;

    // [Logging]
    cfg.verbose = ReadBool(ini, "Logging", "Verbose", true, cfg.warnings);

    s_config = std::move(cfg);
}

const ModConfig& Config::Get() {
    return s_config;
}

} // namespace ModernUnlock
