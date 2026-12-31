#pragma once

#include "core/pattern.hpp"

namespace ModernUnlock {

// On Steam Complete Edition (1.2.0.59), .text 0x00401000..0x00501000 is encrypted on disk by Rockstar's .rkstr
// stub and decrypted in memory before the CRT starts. These signatures exist only in that part, so finding one
// means that the code is ready. Any of them will do: another mod may have patched some before this one looks.
// Do not add one that also matches elsewhere: it would always be found (ExeTests checks this).
// The signatures come from FusionFix's memory.ixx and framelimit.ixx (GPL-3.0), Copyright (c) ThirteenAG and contributors.
inline bool IsExecutableDecrypted() {
    static const char* const kSignatures[] = {
        "8B 0D ? ? ? ? 83 EC ? 33 C0",                                                  // available video memory
        "A1 ? ? ? ? 6A 01 8B 08 6A 00 6A 00 6A 00 6A 00 50 FF 51 0C 3D 1C 02 76 88 75", // Present
        "55 8B EC 83 E4 ? F3 0F 10 55 ? 83 EC",                                         // streaming budget
    };
    for (const char* signature : kSignatures) {
        if (Pattern::Find(signature) != 0) return true;
    }
    return false;
}

} // namespace ModernUnlock
