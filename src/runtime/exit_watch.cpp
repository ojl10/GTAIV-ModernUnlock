#include "runtime/exit_watch.hpp"
#include "core/hook.hpp"
#include "core/logger.hpp"
#include "core/paths.hpp"
#include "recorder/recorder.hpp"

#include <windows.h>
#include <string>

namespace ModernUnlock::ExitWatch {

namespace {

using TerminateProcessFn = BOOL(WINAPI*)(HANDLE, UINT);
using MessageBoxAFn = int(WINAPI*)(HWND, LPCSTR, LPCSTR, UINT);
using MessageBoxWFn = int(WINAPI*)(HWND, LPCWSTR, LPCWSTR, UINT);

TerminateProcessFn g_terminateProcess = nullptr;
MessageBoxAFn g_messageBoxA = nullptr;
MessageBoxWFn g_messageBoxW = nullptr;

BOOL WINAPI HookedTerminateProcess(HANDLE process, UINT exitCode) {
    if (process == GetCurrentProcess() || GetProcessId(process) == GetCurrentProcessId()) {
        LOG_INFO("The game ends itself (exit code %u).", exitCode);
        Recorder::MarkExit(Flight::ExitKind::Terminated, exitCode);
    }
    return g_terminateProcess(process, exitCode);
}

void NoteMessage(const char* text) {
    LOG_WARN("The game shows a message: %s", text ? text : "");
    Recorder::AddEvent(Flight::EventType::GameMessage, 0, 0, 0, text);
}

int WINAPI HookedMessageBoxA(HWND owner, LPCSTR text, LPCSTR caption, UINT type) {
    NoteMessage(text);
    return g_messageBoxA(owner, text, caption, type);
}

int WINAPI HookedMessageBoxW(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type) {
    NoteMessage(Paths::ToUtf8(text ? text : L"").c_str());
    return g_messageBoxW(owner, text, caption, type);
}

template <typename Fn>
void Hook(const char* dll, const char* name, Fn hook, Fn& original) {
    original = reinterpret_cast<Fn>(HookIAT(dll, name, reinterpret_cast<void*>(hook)));
    if (!original) LOG_DEBUG("%s is not imported by the game; not watched.", name);
}

template <typename Fn>
void Unhook(const char* dll, const char* name, Fn& original) {
    if (original) HookIAT(dll, name, reinterpret_cast<void*>(original));
    original = nullptr;
}

} // namespace

void Install() {
    Hook<TerminateProcessFn>("kernel32.dll", "TerminateProcess", &HookedTerminateProcess, g_terminateProcess);
    Hook<MessageBoxAFn>("user32.dll", "MessageBoxA", &HookedMessageBoxA, g_messageBoxA);
    Hook<MessageBoxWFn>("user32.dll", "MessageBoxW", &HookedMessageBoxW, g_messageBoxW);
}

void Remove() {
    Unhook("kernel32.dll", "TerminateProcess", g_terminateProcess);
    Unhook("user32.dll", "MessageBoxA", g_messageBoxA);
    Unhook("user32.dll", "MessageBoxW", g_messageBoxW);
}

} // namespace ModernUnlock::ExitWatch
