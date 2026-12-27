#include "core/config.hpp"
#include "core/hook.hpp"
#include "core/logger.hpp"
#include "core/pattern.hpp"
#include "patches/timing_utils.hpp"

#include <windows.h>
#include <xmmintrin.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

namespace {

int g_totalAssertions = 0;
int g_failedAssertions = 0;

#define ASSERT_TRUE(cond)                                                                         \
    do {                                                                                          \
        ++g_totalAssertions;                                                                      \
        if (!(cond)) {                                                                            \
            ++g_failedAssertions;                                                                 \
            std::printf("  [FAIL] %s:%d: ASSERT_TRUE(%s)\n", __FILE__, __LINE__, #cond);        \
        }                                                                                         \
    } while (0)

#define ASSERT_FALSE(cond) ASSERT_TRUE(!(cond))

#define ASSERT_EQ(actual, expected)                                                               \
    do {                                                                                          \
        ++g_totalAssertions;                                                                      \
        const auto _a = (actual);                                                                 \
        const auto _e = (expected);                                                               \
        if (!(_a == _e)) {                                                                        \
            ++g_failedAssertions;                                                                 \
            std::printf("  [FAIL] %s:%d: ASSERT_EQ(%s == %s)\n", __FILE__, __LINE__, #actual,   \
                        #expected);                                                               \
        }                                                                                         \
    } while (0)

#define ASSERT_NE(actual, notExpected)                                                            \
    do {                                                                                          \
        ++g_totalAssertions;                                                                      \
        const auto _a = (actual);                                                                 \
        const auto _n = (notExpected);                                                            \
        if (!(_a != _n)) {                                                                        \
            ++g_failedAssertions;                                                                 \
            std::printf("  [FAIL] %s:%d: ASSERT_NE(%s != %s)\n", __FILE__, __LINE__, #actual,   \
                        #notExpected);                                                            \
        }                                                                                         \
    } while (0)

#if defined(__GNUC__) || defined(__clang__)
#define MU_NOINLINE __attribute__((noinline, used))
#define MU_TARGET_SSE __attribute__((target("sse")))
#else
#define MU_NOINLINE __declspec(noinline)
#define MU_TARGET_SSE
#endif

struct ScopedTempDir {
    std::wstring path;

    ScopedTempDir() {
        wchar_t tempRoot[MAX_PATH]{};
        DWORD len = GetTempPathW(MAX_PATH, tempRoot);
        if (len == 0 || len >= MAX_PATH) {
            std::wcscpy(tempRoot, L".\\");
        }
        wchar_t sub[128]{};
        std::swprintf(sub, 128, L"GTAIV_MU_UnitTests_%lu_%lu",
                      static_cast<unsigned long>(GetCurrentProcessId()),
                      static_cast<unsigned long>(GetTickCount()));
        path = std::wstring(tempRoot) + sub;
        CreateDirectoryW(path.c_str(), nullptr);
    }

    ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(std::filesystem::path(path), ec);
    }

    std::wstring Child(const wchar_t* name) const {
        return path + L"\\" + name;
    }
};

struct ScopedEnvVar {
    std::wstring name;
    std::wstring oldVal;
    bool hadOld = false;

    ScopedEnvVar(const wchar_t* varName, const std::wstring& newVal) : name(varName) {
        DWORD needed = GetEnvironmentVariableW(varName, nullptr, 0);
        if (needed > 0) {
            oldVal.resize(needed);
            DWORD got = GetEnvironmentVariableW(varName, oldVal.data(), needed);
            if (got > 0 && got < needed) {
                oldVal.resize(got);
                hadOld = true;
            }
        }
        SetEnvironmentVariableW(varName, newVal.c_str());
    }

    ~ScopedEnvVar() {
        if (hadOld) {
            SetEnvironmentVariableW(name.c_str(), oldVal.c_str());
        } else {
            SetEnvironmentVariableW(name.c_str(), nullptr);
        }
    }
};

bool WriteRawBytesFile(const std::wstring& filePath, const void* data, size_t size) {
    std::ofstream out(std::filesystem::path(filePath), std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return false;
    out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    return out.good();
}

std::string ReadFileAscii(const std::wstring& filePath) {
    std::ifstream in(std::filesystem::path(filePath), std::ios::binary);
    if (!in.is_open()) return {};
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// ============================================================================
// 1. Config::Load Tests
// ============================================================================
void TestConfigLoad() {
    std::printf("[TEST] Config::Load edge cases...\n");
    ScopedTempDir tmp;

    // 1a. UTF-8 BOM + whitespace trimming + inline ';' and '#' comments
    {
        const std::wstring iniPath = tmp.Child(L"utf8_bom.ini");
        std::string content = "\xEF\xBB\xBF";
        content +=
            "; Leading semicolon comment\r\n"
            "# Leading hash comment\r\n"
            "  [Boot]  ; inline comment\r\n"
            "  CheckDependencies = 0 # disable\r\n"
            "  CrashLogger = 1 ; keep\r\n"
            "  SkipStartupSleep = 0\r\n"
            "  ForceBorderlessWindowed = 1\r\n"
            "  DisableMemRestrictions = 0\r\n"
            "\r\n"
            "[VRAM] # section hash comment\r\n"
            "  FixModernVRAM = 1\r\n"
            "  OverrideVRAM_MB = 3072 ; 3 GB\r\n"
            "  MinVRAM_MB = 1024 # 1 GB\r\n"
            "  ExpandStreamingArenaMB = 256 ; MB\r\n"
            "\r\n"
            "[Framerate]\r\n"
            "  UnlockLoadingFPS = 0\r\n"
            "  FixMillisecondClocks = 1\r\n"
            "  FixHighFPSPhysics = 0\r\n"
            "  TargetFPS = -2 # G-Sync offset\r\n"
            "  CutsceneFPSLimit = 90 ; capped\r\n"
            "  MinigameFPSLimit = 45 # capped\r\n"
            "  QTECapHotkey = 0x7A ; VK_F11\r\n"
            "  QTECapFPS = 40\r\n"
            "\r\n"
            "[Logging]\r\n"
            "  Verbose = 0\r\n";

        ASSERT_TRUE(WriteRawBytesFile(iniPath, content.data(), content.size()));
        ModernUnlock::Config::Load(iniPath);
        const auto& cfg = ModernUnlock::Config::Get();

        ASSERT_FALSE(cfg.checkDependencies);
        ASSERT_TRUE(cfg.crashLogger);
        ASSERT_FALSE(cfg.skipStartupSleep);
        ASSERT_TRUE(cfg.forceBorderlessWindowed);
        ASSERT_FALSE(cfg.disableMemRestrictions);

        ASSERT_TRUE(cfg.fixModernVRAM);
        ASSERT_EQ(cfg.overrideVRAM_MB, 3072u);
        ASSERT_EQ(cfg.minVRAM_MB, 1024u);
        ASSERT_EQ(cfg.expandStreamingArenaMB, 256u);

        ASSERT_FALSE(cfg.unlockLoadingFPS);
        ASSERT_TRUE(cfg.fixMillisecondClocks);
        ASSERT_FALSE(cfg.fixHighFPSPhysics);
        ASSERT_EQ(cfg.targetFPS, -2);
        ASSERT_EQ(cfg.cutsceneFPSLimit, 90);
        ASSERT_EQ(cfg.minigameFPSLimit, 45);
        ASSERT_EQ(cfg.qteCapHotkey, 0x7Au);
        ASSERT_EQ(cfg.qteCapFPS, 40);
        ASSERT_FALSE(cfg.verbose);
        ASSERT_TRUE(cfg.warnings.empty());
    }

    // 1b. UTF-16LE BOM INI file
    {
        const std::wstring iniPath = tmp.Child(L"utf16le_bom.ini");
        const std::wstring wbody =
            L"; UTF-16LE test\r\n"
            L"[Boot]\r\n"
            L"SkipStartupSleep=0\r\n"
            L"[VRAM]\r\n"
            L"MinVRAM_MB=1536 ; 1.5 GB\r\n"
            L"[Framerate]\r\n"
            L"TargetFPS=144 # fixed\r\n"
            L"QTECapHotkey=0x78\r\n"
            L"[Logging]\r\n"
            L"Verbose=0\r\n";

        std::vector<uint8_t> bytes;
        bytes.push_back(0xFF);
        bytes.push_back(0xFE);
        for (wchar_t ch : wbody) {
            const uint16_t u = static_cast<uint16_t>(ch);
            bytes.push_back(static_cast<uint8_t>(u & 0xFF));
            bytes.push_back(static_cast<uint8_t>((u >> 8) & 0xFF));
        }

        ASSERT_TRUE(WriteRawBytesFile(iniPath, bytes.data(), bytes.size()));
        ModernUnlock::Config::Load(iniPath);
        const auto& cfg = ModernUnlock::Config::Get();

        ASSERT_FALSE(cfg.skipStartupSleep);
        ASSERT_EQ(cfg.minVRAM_MB, 1536u);
        ASSERT_EQ(cfg.targetFPS, 144);
        ASSERT_EQ(cfg.qteCapHotkey, 0x78u);
        ASSERT_FALSE(cfg.verbose);
        ASSERT_TRUE(cfg.warnings.empty());
    }

    // 1c. Invalid hex / integer tokens fall back to defaults and record warnings
    {
        const std::wstring iniPath = tmp.Child(L"invalid_tokens.ini");
        const std::string content =
            "[VRAM]\n"
            "OverrideVRAM_MB=0xGGGG\n"
            "MinVRAM_MB=notanumber\n"
            "ExpandStreamingArenaMB=12abc\n"
            "[Framerate]\n"
            "TargetFPS=abc\n"
            "CutsceneFPSLimit=12xyz\n"
            "MinigameFPSLimit=bad_int\n"
            "QTECapHotkey=bad\n"
            "QTECapFPS=nope\n";

        ASSERT_TRUE(WriteRawBytesFile(iniPath, content.data(), content.size()));
        ModernUnlock::Config::Load(iniPath);
        const auto& cfg = ModernUnlock::Config::Get();

        ASSERT_EQ(cfg.overrideVRAM_MB, 0u);
        ASSERT_EQ(cfg.minVRAM_MB, 2048u);
        ASSERT_EQ(cfg.expandStreamingArenaMB, 400u);
        ASSERT_EQ(cfg.targetFPS, 0);
        ASSERT_EQ(cfg.cutsceneFPSLimit, 60);
        ASSERT_EQ(cfg.minigameFPSLimit, 30);
        ASSERT_EQ(cfg.qteCapHotkey, 0x79u);
        ASSERT_EQ(cfg.qteCapFPS, 30);
        ASSERT_TRUE(cfg.warnings.size() >= 8);
    }

    // 1d. Bounds clamping (lower & positive FPS floor + upper bounds) and warnings
    {
        const std::wstring iniPath = tmp.Child(L"clamp_low.ini");
        const std::string content =
            "[VRAM]\n"
            "OverrideVRAM_MB=256\n"
            "MinVRAM_MB=128\n"
            "ExpandStreamingArenaMB=999\n"
            "[Framerate]\n"
            "TargetFPS=5\n"
            "CutsceneFPSLimit=10\n"
            "MinigameFPSLimit=1\n"
            "QTECapFPS=5\n";

        ASSERT_TRUE(WriteRawBytesFile(iniPath, content.data(), content.size()));
        ModernUnlock::Config::Load(iniPath);
        const auto& cfg = ModernUnlock::Config::Get();

        ASSERT_EQ(cfg.overrideVRAM_MB, 512u);
        ASSERT_EQ(cfg.minVRAM_MB, 512u);
        ASSERT_EQ(cfg.expandStreamingArenaMB, 512u);
        ASSERT_EQ(cfg.targetFPS, 15);
        ASSERT_EQ(cfg.cutsceneFPSLimit, 15);
        ASSERT_EQ(cfg.minigameFPSLimit, 15);
        ASSERT_EQ(cfg.qteCapFPS, 15);
        ASSERT_TRUE(cfg.warnings.size() >= 7);
    }

    {
        const std::wstring iniPath = tmp.Child(L"clamp_high.ini");
        const std::string content =
            "[VRAM]\n"
            "OverrideVRAM_MB=16384\n"
            "MinVRAM_MB=8192\n"
            "[Framerate]\n"
            "QTECapFPS=200\n";

        ASSERT_TRUE(WriteRawBytesFile(iniPath, content.data(), content.size()));
        ModernUnlock::Config::Load(iniPath);
        const auto& cfg = ModernUnlock::Config::Get();

        ASSERT_EQ(cfg.overrideVRAM_MB, 4095u);
        ASSERT_EQ(cfg.minVRAM_MB, 4095u);
        ASSERT_EQ(cfg.qteCapFPS, 60);
        ASSERT_TRUE(cfg.warnings.size() >= 3);
    }

    // 1e. Zero values remain 0 without clamping warnings
    {
        const std::wstring iniPath = tmp.Child(L"zeros.ini");
        const std::string content =
            "[VRAM]\n"
            "OverrideVRAM_MB=0\n"
            "ExpandStreamingArenaMB=0\n"
            "[Framerate]\n"
            "TargetFPS=0\n"
            "CutsceneFPSLimit=0\n"
            "MinigameFPSLimit=0\n"
            "QTECapHotkey=0\n";

        ASSERT_TRUE(WriteRawBytesFile(iniPath, content.data(), content.size()));
        ModernUnlock::Config::Load(iniPath);
        const auto& cfg = ModernUnlock::Config::Get();

        ASSERT_EQ(cfg.overrideVRAM_MB, 0u);
        ASSERT_EQ(cfg.expandStreamingArenaMB, 0u);
        ASSERT_EQ(cfg.targetFPS, 0);
        ASSERT_EQ(cfg.cutsceneFPSLimit, 0);
        ASSERT_EQ(cfg.minigameFPSLimit, 0);
        ASSERT_EQ(cfg.qteCapHotkey, 0u);
        ASSERT_TRUE(cfg.warnings.empty());
    }

    // 1f. WriteDefaultIfMissing creates missing file and does not overwrite existing
    {
        const std::wstring missingIni = tmp.Child(L"auto_created.ini");
        ModernUnlock::Config::WriteDefaultIfMissing(missingIni);
        std::string created = ReadFileAscii(missingIni);
        ASSERT_FALSE(created.empty());
        ASSERT_NE(created.find("QTECapHotkey=0x79"), std::string::npos);

        const std::wstring customIni = tmp.Child(L"preserve_existing.ini");
        const std::string custom = "[Boot]\nCheckDependencies=0\n";
        ASSERT_TRUE(WriteRawBytesFile(customIni, custom.data(), custom.size()));
        ModernUnlock::Config::WriteDefaultIfMissing(customIni);
        ASSERT_EQ(ReadFileAscii(customIni), custom);
    }

    // 1g. Regression: embedded NUL in UTF-16LE INI value must fail strict parsing & warn
    {
        const std::wstring iniPath = tmp.Child(L"utf16le_embedded_nul.ini");
        static constexpr wchar_t kNulIni[] = L"[Framerate]\r\nTargetFPS=123\0garbage\r\n";
        const size_t charCount = (sizeof(kNulIni) / sizeof(wchar_t)) - 1;

        std::vector<uint8_t> bytes;
        bytes.push_back(0xFF);
        bytes.push_back(0xFE);
        for (size_t i = 0; i < charCount; ++i) {
            const uint16_t u = static_cast<uint16_t>(kNulIni[i]);
            bytes.push_back(static_cast<uint8_t>(u & 0xFF));
            bytes.push_back(static_cast<uint8_t>((u >> 8) & 0xFF));
        }

        ASSERT_TRUE(WriteRawBytesFile(iniPath, bytes.data(), bytes.size()));
        ModernUnlock::Config::Load(iniPath);
        const auto& cfg = ModernUnlock::Config::Get();

        ASSERT_EQ(cfg.targetFPS, 0);
        ASSERT_FALSE(cfg.warnings.empty());
    }
}

// ============================================================================
// 2. Logger Tests
// ============================================================================
void TestLogger() {
    std::printf("[TEST] Logger fallback, EmergencyLog, and Shutdown...\n");
    ScopedTempDir tmp;

    // 2a. Normal Init + Log + SetVerbose + EmergencyLog + Shutdown(false)
    {
        const std::wstring logPath = tmp.Child(L"normal.log");
        ModernUnlock::Logger::Init(logPath, false);
        LOG_INFO("Info line %d", 1);
        LOG_DEBUG("Suppressed debug line");
        ModernUnlock::Logger::SetVerbose(true);
        LOG_DEBUG("Visible debug line %s", "ok");
        LOG_WARN("Warning line");
        LOG_ERROR("Error line");
        ModernUnlock::Logger::EmergencyLog("Emergency direct line");
        ModernUnlock::Logger::Shutdown(false);

        const std::string logText = ReadFileAscii(logPath);
        ASSERT_NE(logText.find("Info line 1"), std::string::npos);
        ASSERT_EQ(logText.find("Suppressed debug line"), std::string::npos);
        ASSERT_NE(logText.find("Visible debug line ok"), std::string::npos);
        ASSERT_NE(logText.find("Warning line"), std::string::npos);
        ASSERT_NE(logText.find("Error line"), std::string::npos);
        ASSERT_NE(logText.find("Emergency direct line"), std::string::npos);

        // Verify Shutdown(false) released file handle cleanly
        ASSERT_TRUE(DeleteFileW(logPath.c_str()) != FALSE);
    }

    // 2b. Unwritable primary path -> fallback to %LOCALAPPDATA%\GTAIV.ModernUnlock\GTAIV.ModernUnlock.log
    {
        const std::wstring localAppOverride = tmp.Child(L"localapp");
        const std::wstring tempOverride = tmp.Child(L"temp_fallback");
        CreateDirectoryW(localAppOverride.c_str(), nullptr);
        CreateDirectoryW(tempOverride.c_str(), nullptr);

        ScopedEnvVar envLocalApp(L"LOCALAPPDATA", localAppOverride);
        ScopedEnvVar envTemp(L"TEMP", tempOverride);

        // Create a regular file to act as an impossible parent directory component
        const std::wstring blockingFile = tmp.Child(L"not_a_directory");
        ASSERT_TRUE(WriteRawBytesFile(blockingFile, "x", 1));
        const std::wstring unwritablePath = blockingFile + L"\\GTAIV.ModernUnlock.log";

        ModernUnlock::Logger::Init(unwritablePath, true);
        LOG_INFO("Fallback log entry via LOCALAPPDATA");
        ModernUnlock::Logger::EmergencyLog("Emergency entry in fallback log");
        ModernUnlock::Logger::Shutdown(false);

        const std::wstring expectedFallback =
            localAppOverride + L"\\GTAIV.ModernUnlock\\GTAIV.ModernUnlock.log";
        const std::string fallbackText = ReadFileAscii(expectedFallback);
        ASSERT_NE(fallbackText.find("Fallback log entry via LOCALAPPDATA"), std::string::npos);
        ASSERT_NE(fallbackText.find("Emergency entry in fallback log"), std::string::npos);
    }

    // 2c. Secondary fallback to %TEMP%\GTAIV.ModernUnlock.log when LOCALAPPDATA is also unwritable
    {
        const std::wstring blockingFile = tmp.Child(L"not_a_dir_localapp");
        ASSERT_TRUE(WriteRawBytesFile(blockingFile, "x", 1));
        const std::wstring tempOverride = tmp.Child(L"temp_only");
        CreateDirectoryW(tempOverride.c_str(), nullptr);

        ScopedEnvVar envLocalApp(L"LOCALAPPDATA", blockingFile);
        ScopedEnvVar envTmp(L"TMP", tempOverride);
        ScopedEnvVar envTemp(L"TEMP", tempOverride);

        const std::wstring unwritablePath = blockingFile + L"\\GTAIV.ModernUnlock.log";
        ModernUnlock::Logger::Init(unwritablePath, true);
        LOG_INFO("Fallback log entry via TEMP");
        ModernUnlock::Logger::EmergencyLog("Emergency entry in TEMP log");
        ModernUnlock::Logger::Shutdown(false);

        const std::wstring expectedTempFallback = tempOverride + L"\\GTAIV.ModernUnlock.log";
        const std::string tempText = ReadFileAscii(expectedTempFallback);
        ASSERT_NE(tempText.find("Fallback log entry via TEMP"), std::string::npos);
        ASSERT_NE(tempText.find("Emergency entry in TEMP log"), std::string::npos);
    }

    // 2d. Shutdown(true) process-termination smoke check (must not deadlock or crash)
    {
        const std::wstring termLogPath = tmp.Child(L"term.log");
        ModernUnlock::Logger::Init(termLogPath, true);
        LOG_INFO("Before terminating shutdown");
        ModernUnlock::Logger::EmergencyLog("Emergency before Shutdown(true)");
        ModernUnlock::Logger::Shutdown(true);
        // Reset cleanly for any subsequent logger usage
        ModernUnlock::Logger::Shutdown(false);
        ASSERT_TRUE(true);
    }
}

// ============================================================================
// 3. Pattern Tests
// ============================================================================
MU_NOINLINE int PatternSingleMarker() {
    volatile int v = 101;
#if defined(__GNUC__) || defined(__clang__)
    __asm__ volatile(
        "jmp 1f\n\t"
        ".byte 0xC7, 0x91, 0x3A, 0xE4, 0x58, 0x0D, 0xB2, 0x7F, 0x61, 0xD3, 0x49, 0x8E\n\t"
        "1:");
#elif defined(_MSC_VER)
    __asm { jmp skip }
    __asm {
        _emit 0xC7
        _emit 0x91
        _emit 0x3A
        _emit 0xE4
        _emit 0x58
        _emit 0x0D
        _emit 0xB2
        _emit 0x7F
        _emit 0x61
        _emit 0xD3
        _emit 0x49
        _emit 0x8E
    }
skip:
#endif
    return v;
}

MU_NOINLINE int PatternDupMarkerA() {
    volatile int v = 202;
#if defined(__GNUC__) || defined(__clang__)
    __asm__ volatile(
        "jmp 1f\n\t"
        ".byte 0xD6, 0x4E, 0xA9, 0x37, 0xF1, 0x82, 0x5C, 0x19, 0xE3, 0x6B, 0x94, 0x2D\n\t"
        "1:");
#elif defined(_MSC_VER)
    __asm { jmp skip }
    __asm {
        _emit 0xD6
        _emit 0x4E
        _emit 0xA9
        _emit 0x37
        _emit 0xF1
        _emit 0x82
        _emit 0x5C
        _emit 0x19
        _emit 0xE3
        _emit 0x6B
        _emit 0x94
        _emit 0x2D
    }
skip:
#endif
    return v;
}

MU_NOINLINE int PatternDupMarkerB() {
    volatile int v = 303;
#if defined(__GNUC__) || defined(__clang__)
    __asm__ volatile(
        "jmp 1f\n\t"
        ".byte 0xD6, 0x4E, 0xA9, 0x37, 0xF1, 0x82, 0x5C, 0x19, 0xE3, 0x6B, 0x94, 0x2D\n\t"
        "1:");
#elif defined(_MSC_VER)
    __asm { jmp skip }
    __asm {
        _emit 0xD6
        _emit 0x4E
        _emit 0xA9
        _emit 0x37
        _emit 0xF1
        _emit 0x82
        _emit 0x5C
        _emit 0x19
        _emit 0xE3
        _emit 0x6B
        _emit 0x94
        _emit 0x2D
    }
skip:
#endif
    return v;
}

std::string BuildXorPattern(const uint8_t* xoredBytes, size_t count, uint8_t key, int wildcardIdx = -1) {
    std::string out;
    char hex[8]{};
    for (size_t i = 0; i < count; ++i) {
        if (i > 0) out.push_back(' ');
        if (static_cast<int>(i) == wildcardIdx) {
            out.push_back('?');
        } else {
            std::snprintf(hex, sizeof(hex), "%02X", static_cast<unsigned>(xoredBytes[i] ^ key));
            out += hex;
        }
    }
    return out;
}

void TestPattern() {
    std::printf("[TEST] Pattern FindInRange, FindUnique, ResolveRel32/JccRel32...\n");

    // Ensure marker functions are emitted and retained in .text
    volatile int markerSink = PatternSingleMarker() + PatternDupMarkerA() + PatternDupMarkerB();
    ASSERT_EQ(markerSink, 606);

    // 3a. FindInRange exact & wildcard
    {
        const uint8_t buf[] = {
            0x10, 0x20, 0x30, 0x40,
            0x8B, 0x0D, 0xAA, 0xBB, 0xCC, 0xDD, 0x83, 0xEC, 0x14,
            0x55, 0x89, 0xE5
        };
        const uintptr_t base = reinterpret_cast<uintptr_t>(buf);

        ASSERT_EQ(ModernUnlock::Pattern::FindInRange(base, sizeof(buf), "8B 0D AA BB CC DD 83 EC 14"),
                  base + 4);
        ASSERT_EQ(ModernUnlock::Pattern::FindInRange(base, sizeof(buf), "8B 0D ? ?? ? ? 83 EC ?"),
                  base + 4);
        ASSERT_EQ(ModernUnlock::Pattern::FindInRange(base, sizeof(buf), "8B 0D ? ? ? ? 83 EC ?", 2),
                  base + 6);
        ASSERT_EQ(ModernUnlock::Pattern::FindInRange(base, sizeof(buf), "DE AD BE EF"),
                  static_cast<uintptr_t>(0));
    }

    // 3b. FindUnique: single hit, duplicate hits (outCount == 2), zero hits (outCount == 0)
    {
        constexpr uint8_t kKey = 0x5A;
        const uint8_t singleXored[12] = {
            0xC7 ^ kKey, 0x91 ^ kKey, 0x3A ^ kKey, 0xE4 ^ kKey,
            0x58 ^ kKey, 0x0D ^ kKey, 0xB2 ^ kKey, 0x7F ^ kKey,
            0x61 ^ kKey, 0xD3 ^ kKey, 0x49 ^ kKey, 0x8E ^ kKey
        };
        const std::string singleExact = BuildXorPattern(singleXored, 12, kKey);
        const std::string singleWild = BuildXorPattern(singleXored, 12, kKey, 5);

        size_t count = 999;
        const uintptr_t singleAddr = ModernUnlock::Pattern::FindUnique(singleExact.c_str(), 0, &count);
        ASSERT_NE(singleAddr, static_cast<uintptr_t>(0));
        ASSERT_EQ(count, static_cast<size_t>(1));

        count = 999;
        const uintptr_t singleWildAddr = ModernUnlock::Pattern::FindUnique(singleWild.c_str(), 4, &count);
        ASSERT_EQ(singleWildAddr, singleAddr + 4);
        ASSERT_EQ(count, static_cast<size_t>(1));

        const uint8_t dupXored[12] = {
            0xD6 ^ kKey, 0x4E ^ kKey, 0xA9 ^ kKey, 0x37 ^ kKey,
            0xF1 ^ kKey, 0x82 ^ kKey, 0x5C ^ kKey, 0x19 ^ kKey,
            0xE3 ^ kKey, 0x6B ^ kKey, 0x94 ^ kKey, 0x2D ^ kKey
        };
        const std::string dupPat = BuildXorPattern(dupXored, 12, kKey);
        count = 999;
        const uintptr_t dupAddr = ModernUnlock::Pattern::FindUnique(dupPat.c_str(), 0, &count);
        ASSERT_EQ(dupAddr, static_cast<uintptr_t>(0));
        ASSERT_EQ(count, static_cast<size_t>(2));

        const uint8_t missingXored[12] = {
            0xA1 ^ kKey, 0xB2 ^ kKey, 0xC3 ^ kKey, 0xD4 ^ kKey,
            0xE5 ^ kKey, 0xF6 ^ kKey, 0x07 ^ kKey, 0x18 ^ kKey,
            0x29 ^ kKey, 0x3A ^ kKey, 0x4B ^ kKey, 0x5C ^ kKey
        };
        const std::string missingPat = BuildXorPattern(missingXored, 12, kKey);
        count = 999;
        const uintptr_t missingAddr = ModernUnlock::Pattern::FindUnique(missingPat.c_str(), 0, &count);
        ASSERT_EQ(missingAddr, static_cast<uintptr_t>(0));
        ASSERT_EQ(count, static_cast<size_t>(0));
        ASSERT_EQ(ModernUnlock::Pattern::FindUnique(missingPat.c_str(), 0, nullptr),
                  static_cast<uintptr_t>(0));
    }

    // 3c. ResolveRel32 / ResolveJccRel32 (positive & negative displacements)
    {
        uint8_t insns[32]{};
        const uintptr_t base = reinterpret_cast<uintptr_t>(insns);

        // E8 +0x1234 at base+0
        insns[0] = 0xE8;
        const int32_t posRel = 0x1234;
        std::memcpy(insns + 1, &posRel, sizeof(posRel));
        ASSERT_EQ(ModernUnlock::Pattern::ResolveRel32(base, 1),
                  base + 5 + static_cast<uintptr_t>(0x1234));

        // E9 -0x40 at base+8
        insns[8] = 0xE9;
        const int32_t negRel = -0x40;
        std::memcpy(insns + 9, &negRel, sizeof(negRel));
        ASSERT_EQ(ModernUnlock::Pattern::ResolveRel32(base + 8, 1),
                  (base + 8 + 5) - static_cast<uintptr_t>(0x40));

        // 0F 84 +0x200 at base+16
        insns[16] = 0x0F;
        insns[17] = 0x84;
        const int32_t jccPos = 0x200;
        std::memcpy(insns + 18, &jccPos, sizeof(jccPos));
        ASSERT_EQ(ModernUnlock::Pattern::ResolveJccRel32(base + 16),
                  base + 16 + 6 + static_cast<uintptr_t>(0x200));

        // 0F 85 -0x10 at base+24
        insns[24] = 0x0F;
        insns[25] = 0x85;
        const int32_t jccNeg = -0x10;
        std::memcpy(insns + 26, &jccNeg, sizeof(jccNeg));
        ASSERT_EQ(ModernUnlock::Pattern::ResolveJccRel32(base + 24),
                  (base + 24 + 6) - static_cast<uintptr_t>(0x10));
    }
}

// ============================================================================
// 4. InlineHook + MidHook Tests
// ============================================================================
ModernUnlock::InlineHook g_testInlineHook;
int g_inlineDetourCalls = 0;

int __cdecl TestInlineDetour(int x) {
    ++g_inlineDetourCalls;
    using OrigFn = int(__cdecl*)(int);
    return g_testInlineHook.Original<OrigFn>()(x) + 100;
}

struct MidHookProbeState {
    int calls = 0;
    bool regsOk = true;
    bool xmm0Ok = true;
    bool sseAlignedOk = true;
    bool sseMathOk = true;
    uint32_t seenEsp = 0;
};

MU_TARGET_SSE
void __cdecl TestMidHookCallback(ModernUnlock::HookContext* ctx, void* userData) {
    auto* state = static_cast<MidHookProbeState*>(userData);
    if (!ctx || !state) return;

    ++state->calls;
    state->seenEsp = ctx->esp;

    if (ctx->eax != 0x11223344u || ctx->ecx != 0x55667788u ||
        ctx->edx != 0x99AABBCCu || ctx->edi != 0xDEADBEEFu) {
        state->regsOk = false;
    }

    if (ctx->xmm0.f32[0] != 1.5f || ctx->xmm0.f32[1] != 2.5f ||
        ctx->xmm0.f32[2] != 3.5f || ctx->xmm0.f32[3] != 4.5f) {
        state->xmm0Ok = false;
    }

    // Exercise aligned SSE stack operations (_mm_store_ps emits movaps on aligned stack array)
    alignas(16) float alignedBuf[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    if ((reinterpret_cast<uintptr_t>(alignedBuf) & 0xFu) != 0u) {
        state->sseAlignedOk = false;
    }

    volatile __m128 v1 = _mm_set_ps(4.0f, 3.0f, 2.0f, 1.0f);
    volatile __m128 v2 = _mm_set_ps(10.0f, 20.0f, 30.0f, 40.0f);
    __m128 sum = _mm_add_ps(v1, v2);
    _mm_store_ps(alignedBuf, sum);

    if (alignedBuf[0] != 41.0f || alignedBuf[1] != 32.0f ||
        alignedBuf[2] != 23.0f || alignedBuf[3] != 14.0f) {
        state->sseMathOk = false;
    }
}

void TestHooks() {
    std::printf("[TEST] InlineHook (E8 relocation + Remove) and MidHook (SSE stack alignment)...\n");

    auto* rwx = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    ASSERT_NE(rwx, static_cast<uint8_t*>(nullptr));
    if (!rwx) return;

    // 4a. InlineHook + CopyAndRelocate with E8 inside stolen bytes
    {
        // HelperCallee at rwx + 0x000:
        //   mov eax, [esp+8]  (8B 44 24 08)  ; arg0 of TargetFunc
        //   add eax, 10       (83 C0 0A)
        //   ret               (C3)
        const uint8_t helperCode[] = { 0x8B, 0x44, 0x24, 0x08, 0x83, 0xC0, 0x0A, 0xC3 };
        std::memcpy(rwx + 0x000, helperCode, sizeof(helperCode));

        // TargetFunc at rwx + 0x040:
        //   +0x00: nop            (90)
        //   +0x01: call Helper    (E8 rel32)   -> 6 stolen bytes total!
        //   +0x06: add eax, 7     (83 C0 07)
        //   +0x09: ret            (C3)
        const uintptr_t helperAddr = reinterpret_cast<uintptr_t>(rwx + 0x000);
        const uintptr_t targetAddr = reinterpret_cast<uintptr_t>(rwx + 0x040);
        rwx[0x040] = 0x90;
        rwx[0x041] = 0xE8;
        const int32_t relCall = static_cast<int32_t>(helperAddr - (targetAddr + 1 + 5));
        std::memcpy(rwx + 0x042, &relCall, sizeof(relCall));
        rwx[0x046] = 0x83;
        rwx[0x047] = 0xC0;
        rwx[0x048] = 0x07;
        rwx[0x049] = 0xC3;

        uint8_t origSnapshot[6]{};
        std::memcpy(origSnapshot, rwx + 0x040, sizeof(origSnapshot));
        FlushInstructionCache(GetCurrentProcess(), rwx, 0x80);

        using TargetFn = int(__cdecl*)(int);
        auto fn = reinterpret_cast<TargetFn>(targetAddr);

        ASSERT_EQ(fn(5), 22);

        g_inlineDetourCalls = 0;
        ASSERT_TRUE(g_testInlineHook.Install(targetAddr, reinterpret_cast<void*>(&TestInlineDetour), 6));
        ASSERT_TRUE(g_testInlineHook.IsInstalled());
        ASSERT_EQ(rwx[0x040], 0xE9);

        ASSERT_EQ(fn(5), 122);
        ASSERT_EQ(g_inlineDetourCalls, 1);

        g_testInlineHook.Remove();
        ASSERT_FALSE(g_testInlineHook.IsInstalled());
        ASSERT_EQ(std::memcmp(rwx + 0x040, origSnapshot, sizeof(origSnapshot)), 0);
        ASSERT_EQ(fn(5), 22);
        ASSERT_EQ(g_inlineDetourCalls, 1);
    }

    // 4c. Regression: CopyAndRelocate multi-instruction stolen-bytes validation & E8 relocation
    {
        // Reject un-relocatable short jmp (EB 05) following `mov edi, edi` (8B FF)
        const uintptr_t shortJmpStub = reinterpret_cast<uintptr_t>(rwx + 0x080);
        const uint8_t shortJmpBytes[] = { 0x8B, 0xFF, 0xEB, 0x05, 0x90, 0xC3 };
        std::memcpy(rwx + 0x080, shortJmpBytes, sizeof(shortJmpBytes));
        FlushInstructionCache(GetCurrentProcess(), rwx + 0x080, sizeof(shortJmpBytes));

        ModernUnlock::InlineHook rejectHook;
        ASSERT_FALSE(rejectHook.Install(shortJmpStub, reinterpret_cast<void*>(&TestInlineDetour), 5));
        ASSERT_FALSE(rejectHook.IsInstalled());
        ASSERT_EQ(std::memcmp(rwx + 0x080, shortJmpBytes, sizeof(shortJmpBytes)), 0);

        // Reject truncated E8 following `mov edi, edi` (8B FF E8 11 22, stolenBytes = 5)
        const uintptr_t truncStub = reinterpret_cast<uintptr_t>(rwx + 0x0A0);
        const uint8_t truncBytes[] = { 0x8B, 0xFF, 0xE8, 0x11, 0x22, 0x33, 0x44, 0xC3 };
        std::memcpy(rwx + 0x0A0, truncBytes, sizeof(truncBytes));
        FlushInstructionCache(GetCurrentProcess(), rwx + 0x0A0, sizeof(truncBytes));

        ASSERT_FALSE(rejectHook.Install(truncStub, reinterpret_cast<void*>(&TestInlineDetour), 5));
        ASSERT_FALSE(rejectHook.IsInstalled());
        ASSERT_EQ(std::memcmp(rwx + 0x0A0, truncBytes, sizeof(truncBytes)), 0);

        // Accept & relocate `8B FF E8 <rel32 to helper> C3` with stolenBytes = 7
        const uintptr_t helperAddr = reinterpret_cast<uintptr_t>(rwx + 0x000);
        const uintptr_t hotpatchStub = reinterpret_cast<uintptr_t>(rwx + 0x0C0);
        rwx[0x0C0] = 0x8B;
        rwx[0x0C1] = 0xFF; // mov edi, edi
        rwx[0x0C2] = 0xE8; // call HelperCallee
        const int32_t relCall = static_cast<int32_t>(helperAddr - (hotpatchStub + 2 + 5));
        std::memcpy(rwx + 0x0C3, &relCall, sizeof(relCall));
        rwx[0x0C7] = 0xC3; // ret

        uint8_t origHotpatch[7]{};
        std::memcpy(origHotpatch, rwx + 0x0C0, sizeof(origHotpatch));
        FlushInstructionCache(GetCurrentProcess(), rwx + 0x0C0, 8);

        using TargetFn = int(__cdecl*)(int);
        auto fn2 = reinterpret_cast<TargetFn>(hotpatchStub);
        ASSERT_EQ(fn2(5), 15);

        g_inlineDetourCalls = 0;
        ASSERT_TRUE(g_testInlineHook.Install(hotpatchStub, reinterpret_cast<void*>(&TestInlineDetour), 7));
        ASSERT_TRUE(g_testInlineHook.IsInstalled());
        ASSERT_EQ(fn2(5), 115);
        ASSERT_EQ(g_inlineDetourCalls, 1);

        g_testInlineHook.Remove();
        ASSERT_FALSE(g_testInlineHook.IsInstalled());
        ASSERT_EQ(std::memcmp(rwx + 0x0C0, origHotpatch, sizeof(origHotpatch)), 0);
        ASSERT_EQ(fn2(5), 15);
    }

    // 4b. MidHook SSE stack-alignment test across all 4 mod-16 stack alignments
    {
        // Build MidDriver(uint32_t extraEspBytes, const float* inXmm0, float* outXmm0, uint32_t* outEspOk)
        // at rwx + 0x200
        std::vector<uint8_t> code;
        auto emit = [&](std::initializer_list<uint8_t> bytes) {
            code.insert(code.end(), bytes);
        };

        emit({ 0x53, 0x56, 0x57 });                         // push ebx; push esi; push edi
        emit({ 0x8B, 0x44, 0x24, 0x14 });                   // mov eax, [esp+0x14] (inXmm0)
        emit({ 0x0F, 0x10, 0x00 });                         // movups xmm0, [eax]
        emit({ 0x89, 0xE3 });                               // mov ebx, esp
        emit({ 0x2B, 0x63, 0x10 });                         // sub esp, [ebx+0x10] (extraEspBytes)
        emit({ 0x89, 0xE6 });                               // mov esi, esp
        emit({ 0xB8, 0x44, 0x33, 0x22, 0x11 });             // mov eax, 0x11223344
        emit({ 0xB9, 0x88, 0x77, 0x66, 0x55 });             // mov ecx, 0x55667788
        emit({ 0xBA, 0xCC, 0xBB, 0xAA, 0x99 });             // mov edx, 0x99AABBCC
        emit({ 0xBF, 0xEF, 0xBE, 0xAD, 0xDE });             // mov edi, 0xDEADBEEF

        const size_t hookSiteOffset = code.size();
        emit({ 0x83, 0xC0, 0x01, 0x90, 0x90, 0x90 });       // add eax, 1; nop; nop; nop (6 bytes)

        emit({ 0x39, 0xF4 });                               // cmp esp, esi
        emit({ 0x74, 0x0B });                               // je +11
        emit({ 0x8B, 0x73, 0x1C });                         // mov esi, [ebx+0x1C]
        emit({ 0xC7, 0x06, 0x00, 0x00, 0x00, 0x00 });       // mov dword ptr [esi], 0
        emit({ 0xEB, 0x09 });                               // jmp +9
        emit({ 0x8B, 0x73, 0x1C });                         // mov esi, [ebx+0x1C]
        emit({ 0xC7, 0x06, 0x01, 0x00, 0x00, 0x00 });       // mov dword ptr [esi], 1

        emit({ 0x89, 0xDC });                               // mov esp, ebx
        emit({ 0x8B, 0x73, 0x18 });                         // mov esi, [ebx+0x18] (outXmm0)
        emit({ 0x0F, 0x11, 0x06 });                         // movups [esi], xmm0
        emit({ 0x31, 0xC8 });                               // xor eax, ecx
        emit({ 0x31, 0xD0 });                               // xor eax, edx
        emit({ 0x31, 0xF8 });                               // xor eax, edi
        emit({ 0x5F, 0x5E, 0x5B, 0xC3 });                   // pop edi; pop esi; pop ebx; ret

        std::memcpy(rwx + 0x200, code.data(), code.size());
        FlushInstructionCache(GetCurrentProcess(), rwx + 0x200, code.size());

        const uintptr_t driverAddr = reinterpret_cast<uintptr_t>(rwx + 0x200);
        const uintptr_t hookSiteAddr = driverAddr + hookSiteOffset;

        using MidDriverFn = uint32_t(__cdecl*)(uint32_t, const float*, float*, uint32_t*);
        auto driver = reinterpret_cast<MidDriverFn>(driverAddr);

        const float inXmm[4] = { 1.5f, 2.5f, 3.5f, 4.5f };
        const uint32_t kExpectedMix = 0x11223345u ^ 0x55667788u ^ 0x99AABBCCu ^ 0xDEADBEEFu;

        MidHookProbeState probe{};
        ModernUnlock::MidHook midHook;
        ASSERT_TRUE(midHook.Install(hookSiteAddr, &TestMidHookCallback, 6, &probe));
        ASSERT_TRUE(midHook.IsInstalled());

        bool sawMisalignedCallerEsp = false;
        const uint32_t paddings[4] = { 0u, 4u, 8u, 12u };
        for (uint32_t pad : paddings) {
            float outXmm[4]{};
            uint32_t espOk = 0;
            const uint32_t ret = driver(pad, inXmm, outXmm, &espOk);

            ASSERT_EQ(ret, kExpectedMix);
            ASSERT_EQ(espOk, 1u);
            ASSERT_EQ(outXmm[0], 1.5f);
            ASSERT_EQ(outXmm[1], 2.5f);
            ASSERT_EQ(outXmm[2], 3.5f);
            ASSERT_EQ(outXmm[3], 4.5f);

            if ((probe.seenEsp & 0xFu) != 0u) {
                sawMisalignedCallerEsp = true;
            }
        }

        ASSERT_EQ(probe.calls, 4);
        ASSERT_TRUE(sawMisalignedCallerEsp);
        ASSERT_TRUE(probe.regsOk);
        ASSERT_TRUE(probe.xmm0Ok);
        ASSERT_TRUE(probe.sseAlignedOk);
        ASSERT_TRUE(probe.sseMathOk);

        midHook.Remove();
        ASSERT_FALSE(midHook.IsInstalled());

        float outXmmAfter[4]{};
        uint32_t espOkAfter = 0;
        const uint32_t retAfter = driver(4u, inXmm, outXmmAfter, &espOkAfter);
        ASSERT_EQ(retAfter, kExpectedMix);
        ASSERT_EQ(espOkAfter, 1u);
        ASSERT_EQ(probe.calls, 4);
    }

    VirtualFree(rwx, 0, MEM_RELEASE);
}

// ============================================================================
// 5. TimingUtils::AccumulateCarry Tests
// ============================================================================
void TestTimingUtils() {
    std::printf("[TEST] TimingUtils::AccumulateCarry...\n");

    // 5a. Standard fractional millisecond carry
    {
        // 16.6667f ms per frame (60 FPS) -> 3 frames total 50 ms (16 + 17 + 17)
        float rem = 0.0f;
        const float frameMs = 16.6667f;
        int32_t total = 0;
        for (int i = 0; i < 3; ++i) {
            const int32_t truncMs = static_cast<int32_t>(frameMs);
            const int32_t carry = ModernUnlock::TimingUtils::AccumulateCarry(rem, frameMs, truncMs);
            total += truncMs + carry;
            ASSERT_TRUE(std::isfinite(rem) && rem >= 0.0f && rem < 1.0f);
        }
        ASSERT_EQ(total, 50);

        // 16.666f across 3 frames -> 16 + 17 + 16 = 49 ms, 4th frame -> +17 = 66 ms
        rem = 0.0f;
        int32_t f1 = 16 + ModernUnlock::TimingUtils::AccumulateCarry(rem, 16.666f, 16);
        int32_t f2 = 16 + ModernUnlock::TimingUtils::AccumulateCarry(rem, 16.666f, 16);
        int32_t f3 = 16 + ModernUnlock::TimingUtils::AccumulateCarry(rem, 16.666f, 16);
        int32_t f4 = 16 + ModernUnlock::TimingUtils::AccumulateCarry(rem, 16.666f, 16);
        ASSERT_EQ(f1, 16);
        ASSERT_EQ(f2, 17);
        ASSERT_EQ(f3, 16);
        ASSERT_EQ(f4, 17);
        ASSERT_EQ(f1 + f2 + f3 + f4, 66);

        // 0.5f across 2 frames -> 0, 1
        rem = 0.0f;
        ASSERT_EQ(ModernUnlock::TimingUtils::AccumulateCarry(rem, 0.5f, 0), 0);
        ASSERT_EQ(ModernUnlock::TimingUtils::AccumulateCarry(rem, 0.5f, 0), 1);
        ASSERT_EQ(rem, 0.0f);
    }

    // 5b. NaN, +Inf, -Inf, negative floatMs, and huge floatMs safety
    {
        float rem = 0.25f;
        const float qnan = std::numeric_limits<float>::quiet_NaN();
        const float pinf = std::numeric_limits<float>::infinity();
        const float ninf = -std::numeric_limits<float>::infinity();

        ASSERT_EQ(ModernUnlock::TimingUtils::AccumulateCarry(rem, qnan, 0), 0);
        ASSERT_TRUE(std::isfinite(rem) && rem >= 0.0f && rem < 1.0f);

        ASSERT_EQ(ModernUnlock::TimingUtils::AccumulateCarry(rem, pinf, 0), 0);
        ASSERT_TRUE(std::isfinite(rem) && rem >= 0.0f && rem < 1.0f);

        ASSERT_EQ(ModernUnlock::TimingUtils::AccumulateCarry(rem, ninf, 0), 0);
        ASSERT_TRUE(std::isfinite(rem) && rem >= 0.0f && rem < 1.0f);

        ASSERT_EQ(ModernUnlock::TimingUtils::AccumulateCarry(rem, -5.5f, -5), 0);
        ASSERT_TRUE(std::isfinite(rem) && rem >= 0.0f && rem < 1.0f);

        ASSERT_EQ(ModernUnlock::TimingUtils::AccumulateCarry(rem, -0.25f, 0), 0);
        ASSERT_TRUE(std::isfinite(rem) && rem >= 0.0f && rem < 1.0f);

        ASSERT_EQ(ModernUnlock::TimingUtils::AccumulateCarry(rem, 1e12f, 0), 0);
        ASSERT_TRUE(std::isfinite(rem) && rem >= 0.0f && rem < 1.0f);

        ASSERT_EQ(ModernUnlock::TimingUtils::AccumulateCarry(rem, std::numeric_limits<float>::max(), 1), 0);
        ASSERT_TRUE(std::isfinite(rem) && rem >= 0.0f && rem < 1.0f);

        ASSERT_EQ(ModernUnlock::TimingUtils::AccumulateCarry(rem, -1e12f, 0), 0);
        ASSERT_TRUE(std::isfinite(rem) && rem >= 0.0f && rem < 1.0f);

        // Even if remainder somehow became non-finite or out of [0, 1), it must recover safely
        float badRem = qnan;
        ASSERT_EQ(ModernUnlock::TimingUtils::AccumulateCarry(badRem, 4.5f, 4), 0);
        ASSERT_TRUE(std::isfinite(badRem) && badRem >= 0.0f && badRem < 1.0f);
    }
}

} // namespace

int main() {
    static_assert(sizeof(void*) == 4, "Unit tests must be compiled as 32-bit (x86)");

    std::printf("=== GTAIV.ModernUnlock 32-bit Offline Unit Tests ===\n");
    TestConfigLoad();
    TestLogger();
    TestPattern();
    TestHooks();
    TestTimingUtils();

    std::printf("=== Summary: %d assertions run, %d failed ===\n",
                g_totalAssertions, g_failedAssertions);
    return (g_failedAssertions == 0) ? 0 : 1;
}
