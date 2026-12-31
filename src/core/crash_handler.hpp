#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace ModernUnlock {

struct VasSnapshot {
    uint64_t totalFreeMB;        // free address space
    uint64_t largestFreeBlockMB; // largest single free block
    uint64_t roomMB;             // free plus reserved-but-unused (the game's heap uses its reservations again)
};

VasSnapshot QueryProcessVas();

enum class AccessKind : uint32_t { None, Read, Write, Execute };

struct CrashFrame {
    uint32_t address;
    uint32_t rva;
    char module[32];
};

struct CrashInfo {
    uint32_t code;
    uint32_t address;
    uint32_t rva;
    char module[64];
    AccessKind access;
    uint32_t accessTarget;
    uint32_t threadId;
    uint32_t freeMB;
    uint32_t largestMB;
    uint32_t frameCount;
    CrashFrame frames[24];
    char dumpFile[64]; // file name in the crash folder, or empty
};

struct CrashHandlerOptions {
    std::wstring dumpFolder;     // with a trailing backslash; empty = no dump files
    size_t keepDumps = 10;
    void (*onCrash)(const CrashInfo&) = nullptr; // called before the dump file is written
    void (*onDumpWritten)(const char* fileName) = nullptr;
};

// The game sets its own unhandled-exception filter twice after plugins have loaded, which used to switch
// this one off. Its calls are now caught: this handler stays first and passes crashes on to the game's.
void InstallCrashHandler(const CrashHandlerOptions& options);
void RemoveCrashHandler();

// Puts this handler back in front if another module replaced it. Cheap; called every few seconds.
void ReassertCrashHandler();

// Writes a dump of all threads without a crash, for a game that has stopped responding.
bool WriteHangDump();

} // namespace ModernUnlock
