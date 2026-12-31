#include "recorder/analysis.hpp"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace ModernUnlock::Flight {

namespace {

std::string Format(const char* fmt, ...) {
    char buf[600]{};
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    return buf;
}

std::string Lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    }
    return s;
}

template <size_t N>
bool StartsWithAny(const std::string& s, const char* const (&list)[N]) {
    return std::any_of(std::begin(list), std::end(list), [&](const char* p) { return s.rfind(p, 0) == 0; });
}

std::string Plural(uint32_t n, const char* one, const char* many) {
    return Format("%u %s", n, n == 1 ? one : many);
}

const char* ExceptionName(uint32_t code) {
    switch (code) {
    case 0xC0000005: return "access violation";
    case 0xC00000FD: return "stack overflow";
    case 0xC0000094: return "division by zero";
    case 0xC000001D: return "illegal instruction";
    case 0xC0000017: return "out of memory";
    case 0xC0000006: return "a file could not be read";
    case 0xC0000096: return "privileged instruction";
    case 0x80000003: return "breakpoint";
    case 0xE06D7363: return "C++ error";
    default:         return "error";
    }
}

struct Module {
    std::string text;
    const char* tip; // null = none
};

Module DescribeCulprit(const std::string& name) {
    switch (KindOf(name)) {
    case ModuleKind::ThisMod:
        return { "It happened inside this mod (GTAIV.ModernUnlock).",
                 "Please report this crash with the .log and .dmp files. Until then, switch off the newest [HighFPS] "
                 "options in GTAIV.ModernUnlock.ini one by one." };
    case ModuleKind::OtherMod:
        return { "It happened inside another mod, " + name + ".",
                 "Move that mod out of the game folder and play for a while without it, or look for a newer version." };
    case ModuleKind::Graphics:
        return { "It happened inside the graphics driver or its DirectX layer (" + name + ").",
                 "Update the graphics driver. If it keeps happening, try another DXVK version, and switch off "
                 "overclocking and driver features such as forced antialiasing." };
    case ModuleKind::OverlayTool:
        return { "It happened inside an overlay or recording tool (" + name + ").",
                 "Switch that overlay off for GTA IV. Several overlays at once often get in each other's way." };
    case ModuleKind::Audio:
        return { "It happened inside the sound system (" + name + ").",
                 "Set the Windows sound output to 24 bit, 48000 Hz and unplug or switch off sound devices you do not use." };
    case ModuleKind::Windows:
        return { "It happened inside Windows (" + name + "), called from code that could not be identified.", nullptr };
    case ModuleKind::Game:
        return { "It happened inside the game itself.", nullptr };
    default:
        return { name.empty() || name[0] == '<' ? std::string("It happened at an address that belongs to no program file, "
                                                             "which usually means that memory was damaged earlier.")
                                                : "It happened inside " + name + ".",
                 nullptr };
    }
}

// The last event of a type within `windowMs` before `atMs`.
const Event* FindRecent(const File& f, EventType type, uint32_t atMs, uint32_t windowMs) {
    for (uint32_t i = f.events.Count(); i-- > 0;) {
        const Event& e = f.events.At(i);
        if (e.ms > atMs) continue;
        if (atMs - e.ms > windowMs) break;
        if (e.type == type) return &e;
    }
    return nullptr;
}

uint32_t EndMs(const File& f) {
    if (f.exitKind == ExitKind::Crash) return f.crashMs;
    return f.exitMs ? f.exitMs : f.aliveMs;
}

void ComputeFrameStats(const File& f, Analysis& out) {
    if (f.playedMs > 0) out.averageFps = static_cast<float>(f.playedFrames) * 1000.0f / static_cast<float>(f.playedMs);
    const uint32_t wanted = std::max(1u, f.playedFrames / 100);
    uint32_t taken = 0;
    double ms = 0.0;
    for (uint32_t i = kHistogramBuckets; i-- > 0 && taken < wanted;) {
        const uint32_t n = std::min(f.histogram[i], wanted - taken);
        ms += n * (i + 0.5) * 0.25;
        taken += n;
    }
    if (taken > 0 && f.playedFrames > 0) out.low1Fps = static_cast<float>(taken * 1000.0 / ms);
    for (size_t c = 0; c < static_cast<size_t>(HitchCause::Count); ++c) {
        if (static_cast<HitchCause>(c) != HitchCause::Transition) out.hitches += f.hitchCount[c];
    }
}

void AddUnique(std::vector<std::string>& list, const std::string& s) {
    if (std::find(list.begin(), list.end(), s) == list.end()) list.push_back(s);
}

void AdviseMemory(const File& f, Analysis& out) {
    if (f.arenaMB > 256) {
        AddUnique(out.advice, Format("Set ExpandStreamingArenaMB=256 in GTAIV.ModernUnlock.ini (it is %u now). That leaves "
                                     "more room for everything else.", f.arenaMB));
    }
    AddUnique(out.advice, "Lower View Distance, Detail Distance or Texture Quality one step, and remove very large "
                          "texture mods. GTA IV can only use 4 GB, however much memory the PC has.");
    if (!f.vulkan) {
        AddUnique(out.advice, "Use DXVK (the installer offers it): it keeps most textures outside the game's own memory.");
    }
}

// What was going on right before the end; helps to tell a pattern from bad luck.
std::string Circumstances(const File& f, uint32_t endMs) {
    std::vector<std::string> parts;
    if (FindRecent(f, EventType::FocusLost, endMs, 10000) || FindRecent(f, EventType::FocusGained, endMs, 10000)) {
        parts.emplace_back("you had switched to or from another window seconds before");
    }
    if (f.seconds.Count() > 0 && (f.seconds.At(f.seconds.Count() - 1).flags & kLoading)) {
        parts.emplace_back("a loading screen was up");
    } else if (FindRecent(f, EventType::LoadingEnd, endMs, 15000)) {
        parts.emplace_back("a loading screen had just finished");
    }
    if (f.seconds.Count() > 0 && (f.seconds.At(f.seconds.Count() - 1).flags & kCutscene)) {
        parts.emplace_back("a cutscene was playing");
    }
    const std::string script = CleanText(f.lastScript, sizeof(f.lastScript));
    if (!script.empty()) parts.push_back("the mission script \"" + script + "\" was running");
    if (FindRecent(f, EventType::SettingsReloaded, endMs, 30000)) {
        parts.emplace_back("the mod's settings had just been changed");
    }

    std::string text;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) text += i + 1 == parts.size() ? " and " : ", ";
        text += parts[i];
    }
    if (!text.empty()) text = "At that moment, " + text + ".";
    return text;
}

void AnalyzeCrash(const File& f, Analysis& out) {
    const CrashInfo& c = f.crash;
    const bool outOfMemory = c.freeMB < 200 || c.largestMB < 24 || c.code == 0xC0000017;
    const std::string culprit = Culprit(c);
    out.verdict = Verdict::Crash;
    out.level = Level::Bad;

    if (outOfMemory) {
        out.headline = "The game crashed because it ran out of memory.";
        out.summary = Format("GTA IV is a 32-bit game and can use 4 GB at most. When it crashed, only %u MB of that were "
                             "left, the largest piece being %u MB.", c.freeMB, c.largestMB);
        AdviseMemory(f, out);
    } else {
        switch (KindOf(culprit)) {
        case ModuleKind::ThisMod:     out.headline = "The game crashed inside this mod."; break;
        case ModuleKind::OtherMod:    out.headline = "The game crashed inside the mod " + culprit + "."; break;
        case ModuleKind::Graphics:    out.headline = "The game crashed in the graphics driver."; break;
        case ModuleKind::OverlayTool: out.headline = "The game crashed in an overlay tool."; break;
        case ModuleKind::Audio:       out.headline = "The game crashed in the sound system."; break;
        default:                      out.headline = "The game crashed."; break;
        }
        const Module m = DescribeCulprit(culprit);
        out.summary = m.text;
        if (m.tip) out.advice.emplace_back(m.tip);
        if (c.freeMB < 400) {
            out.summary += Format(" Memory was getting short too: %u MB of the game's 4 GB were left.", c.freeMB);
            AdviseMemory(f, out);
        }
        if (KindOf(culprit) == ModuleKind::Game || KindOf(culprit) == ModuleKind::Unknown) {
            for (uint32_t i = 0; i < std::min<uint32_t>(c.frameCount, 24); ++i) {
                const std::string name = CleanText(c.frames[i].module, sizeof(c.frames[i].module));
                if (KindOf(name) == ModuleKind::OtherMod) {
                    out.findings.push_back({ Level::Warning, "Another mod was involved",
                                             name + " was among the last callers. It may have caused the crash even though "
                                                    "the error showed up elsewhere." });
                    out.advice.push_back("Try playing without " + name + " for a while.");
                    break;
                }
            }
        }
    }
    const std::string circumstances = Circumstances(f, f.crashMs);
    if (!circumstances.empty()) out.summary += " " + circumstances;

    std::string detail = Format("Error 0x%08X, %s, at %s+0x%X", c.code, ExceptionName(c.code),
                                CleanText(c.module, sizeof(c.module)).c_str(), c.rva);
    if (c.access == AccessKind::Read || c.access == AccessKind::Write) {
        detail += Format(", %s address 0x%08X", c.access == AccessKind::Read ? "reading" : "writing", c.accessTarget);
        if (c.accessTarget < 0x10000) detail += " (usually an object that was missing)";
    }
    detail += ".";
    const std::string dump = CleanText(c.dumpFile, sizeof(c.dumpFile));
    if (!dump.empty()) detail += " A developer can open crashes\\" + dump + " in a debugger.";
    out.findings.push_back({ Level::Info, "Technical details", detail });
}

void AnalyzeStutter(const File& f, Analysis& out) {
    const uint32_t minutes = std::max(1u, f.playedMs / 60000);
    const float perMinute = static_cast<float>(out.hitches) / static_cast<float>(minutes);
    if (f.playedMs < 60000) return;
    if (out.hitches == 0) {
        out.findings.push_back({ Level::Good, "No stutter", "Not a single noticeable stutter outside loading screens." });
        return;
    }

    size_t top = 0;
    for (size_t c = 0; c < static_cast<size_t>(HitchCause::Count); ++c) {
        if (static_cast<HitchCause>(c) != HitchCause::Transition && f.hitchMs[c] > f.hitchMs[top]) top = c;
    }
    uint64_t lostMs = 0;
    for (size_t c = 0; c < static_cast<size_t>(HitchCause::Count); ++c) {
        if (static_cast<HitchCause>(c) != HitchCause::Transition) lostMs += f.hitchMs[c];
    }
    const auto share = static_cast<uint32_t>(f.hitchMs[top] * 100ull / std::max<uint64_t>(1, lostMs));
    std::string text = Plural(out.hitches, "stutter", "stutters") + Format(" in %u min of play. ", minutes);
    switch (static_cast<HitchCause>(top)) {
    case HitchCause::Disk:
        text += Format("The largest part of the lost time (%u%%) came from loading data from the disk while playing.", share);
        if (perMinute >= 1.0f) {
            out.advice.emplace_back("Against stutter while driving: install the game on an SSD, exclude its folder from "
                                    "virus scans, and lower View Distance a little.");
        }
        break;
    case HitchCause::Graphics:
        text += Format("The largest part of the lost time (%u%%) was spent waiting for the graphics card or its driver. "
                       "In the first hours with DXVK that is normal: it prepares each effect once.", share);
        if (perMinute >= 1.0f) {
            out.advice.emplace_back("Against graphics stutter: lower Shadow Quality and Reflection Resolution, or set a fixed "
                                    "TargetFPS that the PC can always hold.");
        }
        break;
    case HitchCause::Memory:
        text += Format("The largest part of the lost time (%u%%) came while memory was short, when the game keeps throwing data out "
                       "and loading it again.", share);
        AdviseMemory(f, out);
        break;
    default:
        text += Format("The largest part of the lost time (%u%%) went into the game's own work on the processor, such as "
                       "traffic and pedestrians.", share);
        if (perMinute >= 1.0f) {
            out.advice.emplace_back("Against stutter from the processor: lower Vehicle Density and Shadow Quality.");
        }
        break;
    }
    out.findings.push_back({ perMinute >= 3.0f ? Level::Warning : Level::Info,
                             perMinute >= 3.0f ? "Frequent stutter" : perMinute >= 1.0f ? "Some stutter" : "Little stutter", text });
}

void AnalyzeMemory(const File& f, Analysis& out) {
    if (f.minRoomMB == UINT32_MAX) return;
    if (f.minRoomMB < 256 || f.minLargestMB < 48) {
        out.findings.push_back({ Level::Warning, "Memory nearly ran out",
                                 Format("At the lowest point the game had %u MB of its 4 GB left (largest piece %u MB). "
                                        "Below about 200 MB, crashes and missing textures become likely.",
                                        f.minRoomMB, f.minLargestMB) });
        AdviseMemory(f, out);
    } else {
        out.findings.push_back({ Level::Good, "Memory was fine",
                                 Format("There were always at least %u MB of the game's 4 GB left.", f.minRoomMB) });
    }
    if (f.minStreamingPercent < 100) {
        out.findings.push_back({ Level::Info, "Streaming was held back",
                                 Format("The mod lowered the streaming budget to %u%% for a while to keep the game from "
                                        "running out of memory. You may have seen buildings load later than usual.",
                                        f.minStreamingPercent) });
    }
}

} // namespace

std::string CleanText(const char* text, size_t size) {
    std::string out;
    for (size_t i = 0; i < size && text[i]; ++i) {
        const auto c = static_cast<unsigned char>(text[i]);
        out.push_back(c >= 0x20 && c < 0x7F ? static_cast<char>(c) : ' ');
    }
    return out;
}

ModuleKind KindOf(const std::string& moduleName) {
    const std::string n = Lower(moduleName);
    static const char* const kGraphics[] = { "d3d9", "dxvk", "vulkan", "nv", "ati", "amd", "aticfx", "ig", "intel", "d3d", "dxgi", "d3dcompiler", "wined3d" };
    static const char* const kOverlay[] = { "gameoverlay", "rtss", "discord", "obs", "graphics-hook", "medal", "overwolf", "ow-", "fraps", "socialclub", "reshade", "specialk", "bdcam", "nvspcap", "nvcamera" };
    static const char* const kAudio[] = { "xaudio", "dsound", "audioses", "wdmaud", "mmdevapi", "x3daudio", "winmm", "openal", "msacm" };
    static const char* const kWindows[] = { "ntdll", "kernel32", "kernelbase", "user32", "gdi32", "win32u", "ucrtbase", "msvcrt", "msvcp", "vcruntime", "combase", "ole32", "rpcrt4", "sechost", "advapi32", "ws2_32", "wow64" };
    if (n.empty() || n[0] == '<') return ModuleKind::Unknown;
    if (n == "gtaiv.exe") return ModuleKind::Game;
    if (n.find("modernunlock") != std::string::npos) return ModuleKind::ThisMod;
    if (n.size() > 4 && n.compare(n.size() - 4, 4, ".asi") == 0) return ModuleKind::OtherMod;
    if (n == "dinput8.dll" || n == "scripthook.dll" || n == "scripthookdotnet.dll") return ModuleKind::OtherMod;
    if (StartsWithAny(n, kOverlay)) return ModuleKind::OverlayTool; // before graphics: nvspcap, ...
    if (StartsWithAny(n, kAudio)) return ModuleKind::Audio;
    if (StartsWithAny(n, kWindows)) return ModuleKind::Windows;
    if (StartsWithAny(n, kGraphics)) return ModuleKind::Graphics;
    return ModuleKind::Unknown;
}

std::string Culprit(const CrashInfo& c) {
    const std::string first = CleanText(c.module, sizeof(c.module));
    const ModuleKind kind = KindOf(first);
    if (kind != ModuleKind::Windows && !(kind == ModuleKind::Unknown && (first.empty() || first[0] == '<'))) return first;
    for (uint32_t i = 0; i < std::min<uint32_t>(c.frameCount, 24); ++i) {
        const std::string name = CleanText(c.frames[i].module, sizeof(c.frames[i].module));
        if (KindOf(name) != ModuleKind::Windows && KindOf(name) != ModuleKind::Unknown) return name;
    }
    return first;
}

std::string Clock(uint32_t ms) {
    const uint32_t s = ms / 1000;
    if (s >= 3600) return Format("%u:%02u:%02u", s / 3600, s / 60 % 60, s % 60);
    return Format("%u:%02u", s / 60, s % 60);
}

std::string Describe(const Event& e) {
    const std::string text = CleanText(e.text, sizeof(e.text));
    switch (e.type) {
    case EventType::Hitch: {
        static const char* const kWhy[] = { "the game's own work", "loading from disk", "graphics card or driver", "memory was short", "scene change" };
        return Format("Stutter of %u ms: %s", e.value, kWhy[std::min<size_t>(e.a, std::size(kWhy) - 1)]);
    }
    case EventType::LoadingStart:     return "Loading screen";
    case EventType::LoadingEnd:       return Format("Loading finished after %.1f s", e.value / 1000.0);
    case EventType::CutsceneStart:    return "Cutscene started";
    case EventType::CutsceneEnd:      return "Cutscene ended";
    case EventType::MissionStart:     return "Mission script started: " + text;
    case EventType::MissionEnd:       return "Mission script ended: " + text;
    case EventType::CapChanged:
        if (e.value == 0) return "FPS cap lifted";
        return Format("FPS cap now %u (%s)", e.value, CapReasonText(static_cast<CapReason>(e.a)));
    case EventType::FocusLost:        return "Switched to another window";
    case EventType::FocusGained:      return "Back in the game";
    case EventType::MemoryLow:        return Format("Memory low: %u MB left, largest piece %u MB", e.value, e.value2);
    case EventType::MemoryOk:         return Format("Memory recovered: %u MB left", e.value);
    case EventType::StreamingScale:   return Format("Streaming budget set to %u%%", e.value);
    case EventType::Hang:             return "The game stopped responding";
    case EventType::HangEnd:          return Format("The game responded again after %u s", e.value);
    case EventType::GameMessage:      return "The game showed a message: " + text;
    case EventType::SettingsReloaded: return "Mod settings reloaded";
    case EventType::DeviceError:      return Format("The graphics device reported an error (0x%08X)", e.value);
    default:                          return {};
    }
}

Analysis Analyze(const File& f) {
    Analysis out;
    ComputeFrameStats(f, out);
    const uint32_t end = EndMs(f);

    // A freeze counts if no frame came for the last seconds while the process was still alive.
    const uint32_t silent = f.aliveMs > f.lastFrameMs ? f.aliveMs - f.lastFrameMs : 0;
    const Event* hang = FindRecent(f, EventType::Hang, f.aliveMs, UINT32_MAX);
    const Event* hangEnd = FindRecent(f, EventType::HangEnd, f.aliveMs, UINT32_MAX);
    const bool hanging = hang && (!hangEnd || hangEnd->ms < hang->ms);

    if (f.exitKind == ExitKind::Crash) {
        AnalyzeCrash(f, out);
    } else if (f.exitKind != ExitKind::Clean && hanging && silent >= 5000) {
        out.verdict = Verdict::Froze;
        out.level = Level::Bad;
        out.headline = "The game froze.";
        out.summary = Format("The picture stopped after %s and the game stayed frozen for %u seconds until it was closed.",
                             Clock(f.lastFrameMs).c_str(), silent / 1000);
        const std::string circumstances = Circumstances(f, f.lastFrameMs);
        if (!circumstances.empty()) out.summary += " " + circumstances;
        const std::string dump = CleanText(f.crash.dumpFile, sizeof(f.crash.dumpFile));
        if (!dump.empty()) {
            out.findings.push_back({ Level::Info, "Technical details",
                                     "A developer can open crashes\\" + dump + " in a debugger to see what every part of the "
                                     "game was waiting for." });
        }
        if (f.minRoomMB < 256) AdviseMemory(f, out);
        out.advice.emplace_back("If it always freezes at the same place, note the mission or location: that points to a script "
                                "or a damaged file. Steam can check the files (Properties, Installed Files, Verify).");
    } else if (f.exitKind == ExitKind::Running) {
        out.verdict = Verdict::Vanished;
        out.level = Level::Warning;
        out.headline = "The game ended without warning.";
        out.summary = Format("The recording stops after %s with no crash report. Either the game was closed from outside "
                             "(for example with Task Manager), the PC lost power or restarted, or the crash was so hard that "
                             "nothing could catch it.", Clock(end).c_str());
        if (f.minRoomMB < 256) {
            out.summary += " Memory had been very low, which makes a crash the likely reason.";
            AdviseMemory(f, out);
        }
    } else if (f.exitKind == ExitKind::Terminated && f.exitCode != 0) {
        out.verdict = Verdict::SelfTerminated;
        out.level = Level::Warning;
        out.headline = "The game shut itself down.";
        out.summary = Format("It ended itself with error code %u after %s.", f.exitCode, Clock(end).c_str());
    } else {
        out.verdict = Verdict::Clean;
        out.headline = "The game was closed normally.";
        out.summary = Format("You played for %s.", Clock(end).c_str());
    }

    if (f.frames == 0) {
        out.findings.insert(out.findings.begin(), { Level::Warning, "It never got to the first picture",
            "The game ended while starting up. Check that the graphics settings still fit the monitor, and that DXVK and all "
            "mods are the 32-bit versions." });
    }

    if (const Event* message = FindRecent(f, EventType::GameMessage, UINT32_MAX, UINT32_MAX)) {
        out.findings.insert(out.findings.begin(), { out.verdict == Verdict::Clean ? Level::Info : Level::Warning,
            "The game showed a message", CleanText(message->text, sizeof(message->text)) });
    }
    if (out.verdict != Verdict::Clean && FindRecent(f, EventType::DeviceError, end, 60000)) {
        out.findings.push_back({ Level::Warning, "The graphics device failed first",
                                 "Windows or the driver reset the graphics card shortly before the end. An unstable overclock, "
                                 "heat or a driver problem can do that." });
        out.advice.emplace_back("Update the graphics driver and switch off overclocking of the graphics card.");
    }
    AnalyzeMemory(f, out);
    AnalyzeStutter(f, out);

    if (out.verdict == Verdict::Clean) {
        const bool warn = std::any_of(out.findings.begin(), out.findings.end(),
                                      [](const Finding& x) { return x.level == Level::Warning; });
        if (warn) out.level = Level::Warning;
    }
    std::stable_sort(out.findings.begin(), out.findings.end(),
                     [](const Finding& a, const Finding& b) { return static_cast<int>(a.level) > static_cast<int>(b.level); });
    return out;
}

} // namespace ModernUnlock::Flight
