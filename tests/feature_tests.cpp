// Tests for everything that needs neither the game nor a graphics card. The crash tests start this program again
// as a child process, which then really crashes, freezes or is killed.

#include "core/config.hpp"
#include "core/crash_handler.hpp"
#include "core/logger.hpp"
#include "core/patch_set.hpp"
#include "core/paths.hpp"
#include "recorder/analysis.hpp"
#include "recorder/hitch.hpp"
#include "recorder/recorder.hpp"
#include "recorder/report.hpp"
#include "runtime/cap_logic.hpp"
#include "runtime/frame_limiter.hpp"
#include "runtime/overlay.hpp"
#include "runtime/streaming_control.hpp"

#include <windows.h>

#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>

using namespace ModernUnlock;
namespace fs = std::filesystem;

namespace {

int g_passed = 0;
int g_failed = 0;

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (cond) {                                                        \
            ++g_passed;                                                    \
        } else {                                                           \
            ++g_failed;                                                    \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                  \
    } while (0)

struct TempFolder {
    fs::path path;
    TempFolder() {
        static int counter = 0;
        path = fs::temp_directory_path() / ("ModernUnlockTests-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(counter++));
        fs::create_directories(path);
    }
    ~TempFolder() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    std::wstring Folder() const { return path.wstring() + L"\\"; }
};

void WriteText(const fs::path& path, const std::string& text) {
    std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
}

std::string ReadText(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

size_t CountFiles(const fs::path& folder) {
    return static_cast<size_t>(std::distance(fs::directory_iterator(folder), fs::directory_iterator()));
}

bool Contains(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

void TestCaps() {
    std::printf("Caps\n");
    CapInputs in;
    in.main = MainCap(0, 240, kEngineMaxFps);
    CHECK((DecideCap(in) == Cap{ CapReason::EngineCeiling, 300 }));
    in.cutscene = 60;
    in.mission = 30;
    CHECK((DecideCap(in) == Cap{ CapReason::Mission, 30 }));
    in.uncappedLoading = true;
    CHECK(DecideCap(in) == Cap{});
    in = {};
    in.main = MainCap(20, 240, kEngineMaxFps);
    in.mission = 30; // a higher cap never raises a lower one
    CHECK((DecideCap(in) == Cap{ CapReason::Target, 20 }));

    CHECK((MainCap(-3, 240, 300) == Cap{ CapReason::Target, 237 }));
    CHECK((MainCap(-3, 360, 300) == Cap{ CapReason::Target, 300 }));
    CHECK((MainCap(-3, 0, 300) == Cap{ CapReason::EngineCeiling, 300 }));
    CHECK((MainCap(500, 240, 300) == Cap{ CapReason::Target, 300 }));

    CapSwitch s;
    s = PressCapKey(s, false);
    CHECK((s == CapSwitch{ true, false }));  // nothing capped: cap
    s = PressCapKey(s, false);
    CHECK((s == CapSwitch{ false, false })); // and back
    s = PressCapKey(s, true);
    CHECK((s == CapSwitch{ false, true }));  // a mission caps: lift it
    s = PressCapKey(s, true);
    CHECK((s == CapSwitch{ false, false })); // the mission's cap again
}

void TestConfig() {
    std::printf("Settings\n");
    CHECK(Config::WildcardMatch("fin*", "finale1a"));
    CHECK(Config::WildcardMatch("FIN*", "fin"));
    CHECK(!Config::WildcardMatch("fin*", "afin"));
    CHECK(Config::WildcardMatch("*pool*", "minipool_1"));
    CHECK(Config::WildcardMatch("a?c", "abc"));
    CHECK(!Config::WildcardMatch("a?c", "ac"));
    CHECK(Config::WildcardMatch("*", ""));

    TempFolder temp;
    const std::wstring ini = temp.Folder() + L"test.ini";
    Config::SetCompanionMode(false);
    Config::Load(ini); // writes the default file
    CHECK(fs::exists(ini));
    const ModConfig defaults = Config::Get();
    CHECK(defaults.warnings.empty());
    const ModConfig builtIn;
    CHECK(defaults.missionCaps == builtIn.missionCaps);
    CHECK(defaults.targetFPS == builtIn.targetFPS && defaults.recorderReport == builtIn.recorderReport);
    CHECK(Config::RestartOnlyChanges(defaults, builtIn).empty()); // file and code agree on the defaults
    CHECK(Config::MissionCapFor(defaults, "FINALE1a") == 30);
    CHECK(Config::MissionCapFor(defaults, "roman1") == 0);

    WriteText(ini, "[MissionCaps]\nroman1 = 25\nroman2 = 0\nroman* = 40\nbad = x\n[Framerate]\nTargetFPS=144\n[VRAM]\nMinVRAM_MB=3000\n"
                   "[Overlay]\nShowOverlay=1\n");
    CHECK(Config::Reload(ini));
    const ModConfig& changed = Config::Get();
    CHECK(changed.targetFPS == 144 && changed.showOverlay);
    CHECK(Config::MissionCapFor(changed, "roman1") == 25); // the first match
    CHECK(Config::MissionCapFor(changed, "roman2") == 0);
    CHECK(Config::MissionCapFor(changed, "roman7") == 40);
    CHECK(Config::MissionCapFor(changed, "finale1a") == 0);
    CHECK(!changed.warnings.empty());
    const auto restart = Config::RestartOnlyChanges(defaults, changed);
    CHECK(restart.size() == 1 && restart[0] == "MinVRAM_MB");

    WriteText(ini, "");
    CHECK(!Config::Reload(ini)); // half-saved
    CHECK(Config::Get().targetFPS == 144);
    fs::remove(ini);
    CHECK(!Config::Reload(ini));
    CHECK(!fs::exists(ini));

    WriteText(ini, "[Compatibility]\nFusionFixCompanion=1\n[Framerate]\nTargetFPS=120\n");
    CHECK(Config::ReadCompanionSetting(ini) == 1);
    Config::SetCompanionMode(true);
    Config::Load(ini);
    const ModConfig& c = Config::Get();
    CHECK(c.companion && c.recorderEnabled && c.crashLogger && !c.missionCaps.empty());
    CHECK(c.targetFPS == 0); // FusionFix has its own limit
    CHECK(!c.fixModernVRAM && !c.fixHighFPSPhysics && !c.fixCameraHighFPS && !c.fixWater && !c.fixHelicopters);
    CHECK(!c.adaptiveStreaming && c.expandStreamingArenaMB == 0);
    Config::SetCompanionMode(false);
    WriteText(ini, "[Compatibility]\nFusionFixCompanion=auto\n");
    CHECK(Config::ReadCompanionSetting(ini) == -1);
}

void TestStreaming() {
    std::printf("Streaming budget\n");
    StreamingController c(StreamingController::kVulkan);
    CHECK(c.Update(2000, 900, 1000) == 1.0f);
    CHECK(c.Update(900, 200, 2000) == 1.0f);       // neither short nor plenty
    CHECK(c.Update(650, 200, 3000) < 1.0f);        // tight
    const float first = c.Scale();
    CHECK(c.Update(650, 200, 3500) == first);      // at most one cut per second
    for (uint64_t t = 5000; t < 20000; t += 1000) c.Update(100, 20, t);
    CHECK(c.Scale() == StreamingController::kMinScale);
    CHECK(c.Update(2000, 900, 21000) == StreamingController::kMinScale); // waits before giving back
    for (uint64_t t = 22000; t < 200000; t += 1000) c.Update(2000, 900, t);
    CHECK(c.Scale() == 1.0f);
}

void TestHitches() {
    std::printf("Stutter causes\n");
    using namespace Flight;
    FrameFacts f;
    f.averageMs = 7.0f;
    f.averagePresentMs = 1.0f;
    f.totalMs = 8.0f;
    CHECK(!IsHitch(f));
    f.totalMs = 60.0f;
    CHECK(IsHitch(f));
    CHECK(ClassifyHitch(f) == HitchCause::Unknown);
    f.readKB = 5000;
    CHECK(ClassifyHitch(f) == HitchCause::Disk);
    f.presentMs = 50.0f;
    CHECK(ClassifyHitch(f) == HitchCause::Graphics);
    f.transition = true;
    CHECK(ClassifyHitch(f) == HitchCause::Transition);
    f = {};
    f.averageMs = 7.0f;
    f.totalMs = 60.0f;
    f.waitMs = 53.0f; // held back by a cap: no stutter
    CHECK(!IsHitch(f));
}

std::unique_ptr<Flight::File> NewFile() {
    auto f = std::make_unique<Flight::File>();
    std::memset(static_cast<void*>(f.get()), 0, sizeof(Flight::File));
    f->magic = Flight::kMagic;
    f->format = Flight::kFormat;
    f->size = sizeof(Flight::File);
    f->minRoomMB = 900;
    f->minLargestMB = 300;
    f->minStreamingPercent = 100;
    f->frames = f->playedFrames = 60000;
    f->playedMs = f->aliveMs = f->lastFrameMs = 600000;
    f->histogram[40] = 59400; // 10 ms
    f->histogram[80] = 600;   // 20 ms
    f->arenaMB = 400;
    f->vulkan = 1;
    return f;
}

void TestAnalysis() {
    std::printf("Report texts\n");
    using namespace Flight;
    {
        auto f = NewFile();
        f->exitKind = ExitKind::Clean;
        f->exitMs = 600000;
        const Analysis a = Analyze(*f);
        CHECK(a.verdict == Verdict::Clean && a.level == Level::Good);
        CHECK(std::fabs(a.averageFps - 100.0f) < 0.5f);
        CHECK(std::fabs(a.low1Fps - 49.7f) < 0.5f);
        CHECK(a.advice.empty());
    }
    {
        auto f = NewFile();
        f->exitKind = ExitKind::Crash;
        f->crashMs = 500000;
        f->crash.code = 0xC0000005;
        f->crash.freeMB = 90;
        f->crash.largestMB = 12;
        std::strcpy(f->crash.module, "GTAIV.exe");
        const Analysis a = Analyze(*f);
        CHECK(a.verdict == Verdict::Crash && Contains(a.headline, "ran out of memory"));
        CHECK(!a.advice.empty() && Contains(a.advice[0], "ExpandStreamingArenaMB=256"));
    }
    {
        auto f = NewFile();
        f->exitKind = ExitKind::Crash;
        f->crash.code = 0xC0000005;
        f->crash.freeMB = 1500;
        f->crash.largestMB = 600;
        std::strcpy(f->crash.module, "ntdll.dll");
        f->crash.frameCount = 3;
        std::strcpy(f->crash.frames[0].module, "KERNELBASE.dll");
        std::strcpy(f->crash.frames[1].module, "SomeTrainer.asi");
        std::strcpy(f->crash.frames[2].module, "GTAIV.exe");
        CHECK(Culprit(f->crash) == "SomeTrainer.asi");
        CHECK(Contains(Analyze(*f).headline, "SomeTrainer.asi"));
        std::strcpy(f->crash.module, "nvd3dum.dll");
        CHECK(Contains(Analyze(*f).headline, "graphics driver"));
        std::strcpy(f->crash.module, "GTAIV.ModernUnlock.asi");
        CHECK(Contains(Analyze(*f).headline, "this mod"));
        std::strcpy(f->crash.module, "RTSSHooks.dll");
        CHECK(Contains(Analyze(*f).headline, "overlay"));
    }
    {
        auto f = NewFile(); // killed after 40 s without a picture
        f->lastFrameMs = 560000;
        Event e{};
        e.ms = 566000;
        e.type = EventType::Hang;
        f->events.Push(e);
        CHECK(Analyze(*f).verdict == Verdict::Froze);
        e.ms = 570000;
        e.type = EventType::HangEnd;
        f->events.Push(e);
        f->lastFrameMs = 599990;
        CHECK(Analyze(*f).verdict == Verdict::Vanished);
    }
    {
        auto f = NewFile();
        f->exitKind = ExitKind::Terminated;
        f->exitMs = 1000;
        CHECK(Analyze(*f).verdict == Verdict::Clean);
        f->exitCode = 3;
        CHECK(Analyze(*f).verdict == Verdict::SelfTerminated);
    }
    CHECK(KindOf("nvspcap.dll") == ModuleKind::OverlayTool);
    CHECK(KindOf("igd9trinity32.dll") == ModuleKind::Graphics);
    CHECK(KindOf("GTAIV.exe") == ModuleKind::Game);
    CHECK(Clock(3765000) == "1:02:45" && Clock(187000) == "3:07");

    // Text from outside must not become part of the page's code.
    auto f = NewFile();
    f->exitKind = ExitKind::Clean;
    std::strcpy(f->gpu, "<script>alert(1)</script>");
    Event e{};
    e.type = EventType::GameMessage;
    std::strcpy(e.text, "</script><img src=x onerror=1>");
    f->events.Push(e);
    const std::string html = BuildHtml(*f, Analyze(*f));
    CHECK(!Contains(html, "<script>alert") && !Contains(html, "<img"));
    CHECK(Contains(html, "&lt;script&gt;alert"));
    CHECK(!Contains(html, "http://") || html.find("http://") == html.find("http://www.w3.org/2000/svg"));
}

void TestRing() {
    std::printf("Ring buffer\n");
    Flight::Ring<int, 4> r{};
    for (int i = 0; i < 3; ++i) r.Push(i);
    CHECK(r.Count() == 3 && r.At(0) == 0 && r.At(2) == 2);
    for (int i = 3; i < 10; ++i) r.Push(i);
    CHECK(r.Count() == 4 && r.At(0) == 6 && r.At(3) == 9);
}

void TestPatchSet() {
    std::printf("Patch sets\n");
    auto* code = static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    static float a = 1.0f, b = 2.0f;
    // fld dword ptr [a]; ret
    code[0] = 0xD9;
    code[1] = 0x05;
    const auto addr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&a));
    std::memcpy(code + 2, &addr, 4);
    code[6] = 0xC3;
    const auto fn = reinterpret_cast<float (*)()>(code);
    CHECK(fn() == 1.0f);
    PatchSet set;
    CHECK(set.RepointOperands(reinterpret_cast<uintptr_t>(code), 7, &a, &b) == 1);
    CHECK(fn() == 2.0f);
    set.RemoveAll();
    CHECK(fn() == 1.0f);
    VirtualFree(code, 0, MEM_RELEASE);
}

void TestFiles() {
    std::printf("Logs and old files\n");
    TempFolder temp;
    for (int i = 0; i < 6; ++i) WriteText(temp.path / ("session-2026010" + std::to_string(i) + ".html"), "x");
    WriteText(temp.path / "mine.html", "x");
    Paths::PruneFiles(temp.Folder(), L"session-*.html", 2);
    CHECK(CountFiles(temp.path) == 3);
    CHECK(fs::exists(temp.path / "session-20260105.html") && !fs::exists(temp.path / "session-20260103.html"));

    const std::wstring log = temp.Folder() + L"GTAIV.ModernUnlock.log";
    const std::wstring archive = temp.Folder() + L"logs\\";
    Logger::Init(log, true, archive, 10);
    LOG_INFO("first session");
    Logger::Shutdown(false);
    Logger::Init(log, true, archive, 10);
    LOG_INFO("second session");
    Logger::Shutdown(false);
    CHECK(Contains(ReadText(log), "second session") && !Contains(ReadText(log), "first session"));
    CHECK(CountFiles(archive) == 1);
    CHECK(Contains(ReadText(fs::directory_iterator(archive)->path()), "first session"));
}

void TestLimiter() {
    std::printf("Frame limiter\n");
    for (const int fps : { 30, 60, 237, 300 }) {
        FrameLimiter limiter;
        limiter.Sync(fps);
        const int frames = fps / 2;
        const int64_t start = QpcNow();
        for (int i = 0; i < frames; ++i) limiter.Sync(fps);
        const double seconds = static_cast<double>(QpcNow() - start) / static_cast<double>(QpcFrequency());
        const double got = frames / seconds;
        std::printf("  %d FPS wanted, %.2f measured\n", fps, got);
        CHECK(std::fabs(got / fps - 1.0) < 0.02);
    }
    FrameLimiter::ShutdownTimers();
}

void TestOverlayText() {
    std::printf("Overlay text\n");
    Overlay::Panel p;
    p.fps = 143.6f;
    p.frameMs = 6.9f;
    p.cap = "30 FPS (mission)";
    p.script = "finale1a";
    std::string all;
    for (const auto& line : Overlay::BuildLines(p)) all += line.text + "\n";
    CHECK(Contains(all, "144") && Contains(all, "30 FPS (mission)") && Contains(all, "finale1a"));
}

// ---- Child processes ------------------------------------------------------------------------------------------

// Like the game: sets its own filter after the mod, and ends quietly.
LONG WINAPI GameFilter(EXCEPTION_POINTERS*) { return EXCEPTION_EXECUTE_HANDLER; }

void RunFrames(int count) {
    Recorder::FrameState state;
    for (int i = 0; i < count; ++i) {
        Recorder::OnFrame(i == 140 ? 80000 : 7000, 0, 500, state);
        if (i % 10 == 0) Recorder::Tick(QueryProcessVas(), 100);
        Sleep(2);
    }
}

volatile int g_deepest = INT_MAX; // not known to the compiler
int Dive(int n) {
    volatile char pad[4096];
    pad[0] = static_cast<char>(n);
    return n >= g_deepest ? 0 : n + Dive(n + 1) + pad[0];
}

int Child(const std::string& what, const std::wstring& folder) {
    SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
    Recorder::Start(folder, {});
    CrashHandlerOptions options;
    options.dumpFolder = folder + L"crashes\\";
    options.onCrash = &Recorder::OnCrash;
    options.onDumpWritten = &Recorder::OnDumpWritten;
    InstallCrashHandler(options);
    SetUnhandledExceptionFilter(&GameFilter);
    RunFrames(150);
    if (what == "crash") {
        static volatile uintptr_t bad = 0x10;
        *reinterpret_cast<volatile int*>(bad) = 1;
    } else if (what == "overflow") {
        return Dive(0);
    } else if (what == "wait") {
        for (;;) RunFrames(100);
    } else if (what == "clean") {
        Recorder::MarkExit(Flight::ExitKind::Clean, 0);
    }
    return 0;
}

std::unique_ptr<Flight::File> RunChild(const char* what, const TempFolder& temp, bool kill) {
    wchar_t self[MAX_PATH]{};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring command = L"\"" + std::wstring(self) + L"\" --child " + std::wstring(what, what + std::strlen(what)) + L" \"" +
                           temp.path.wstring() + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return nullptr;
    if (WaitForSingleObject(pi.hProcess, kill ? 4000 : 30000) == WAIT_TIMEOUT) {
        if (!kill) std::printf("  child '%s' did not end by itself\n", what);
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 5000);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    auto file = Recorder::Start(temp.Folder(), {}); // what the next start of the game would find
    Recorder::Stop();
    return file;
}

void TestRecorder() {
    std::printf("Flight recorder, with real crashes\n");
    using namespace Flight;
    {
        TempFolder temp;
        const auto f = RunChild("clean", temp, false);
        CHECK(f && f->exitKind == ExitKind::Clean && f->frames == 150);
        CHECK(f && f->hitchCount[0] + f->hitchCount[1] + f->hitchCount[2] + f->hitchCount[3] + f->hitchCount[4] == 1);
        CHECK(f && Analyze(*f).verdict == Verdict::Clean);
    }
    {
        TempFolder temp;
        const auto f = RunChild("crash", temp, false);
        CHECK(f && f->exitKind == ExitKind::Crash);
        if (f && f->exitKind == ExitKind::Crash) {
            CHECK(f->crash.code == EXCEPTION_ACCESS_VIOLATION && f->crash.accessTarget == 0x10);
            CHECK(f->crash.access == AccessKind::Write);
            CHECK(Contains(f->crash.module, "FeatureTests"));
            CHECK(f->crash.dumpFile[0] != 0 && fs::exists(temp.path / "crashes" / f->crash.dumpFile));
            const Analysis a = Analyze(*f);
            CHECK(a.verdict == Verdict::Crash);
            const std::wstring report = WriteReport(*f, a, temp.Folder(), 5);
            CHECK(!report.empty() && Contains(ReadText(report), "The game crashed"));
            CHECK(CountFiles(temp.path / "reports") == 1);
        }
    }
    {
        TempFolder temp;
        const auto f = RunChild("overflow", temp, false);
        CHECK(f && f->exitKind == ExitKind::Crash && f->crash.code == EXCEPTION_STACK_OVERFLOW);
        CHECK(f && f->crash.dumpFile[0] != 0);
    }
    {
        TempFolder temp;
        const auto f = RunChild("wait", temp, true);
        CHECK(f && f->exitKind == ExitKind::Running && f->frames > 100);
        CHECK(f && Analyze(*f).verdict == Verdict::Vanished);
    }
    {
        TempFolder temp; // damaged and foreign files are ignored
        WriteText(temp.path / "flight.bin", "not a recording");
        CHECK(!Recorder::Start(temp.Folder(), {}));
        CHECK(Recorder::IsRunning());
        Recorder::Stop();
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 4 && std::strcmp(argv[1], "--child") == 0) return Child(argv[2], fs::path(argv[3]).wstring() + L"\\");
    TestCaps();
    TestConfig();
    TestStreaming();
    TestHitches();
    TestRing();
    TestAnalysis();
    TestPatchSet();
    TestFiles();
    TestLimiter();
    TestOverlayText();
    TestRecorder();
    std::printf("\n%d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
