#pragma once

namespace ModernUnlock {

// Is FusionFix loaded, or installed so that it will be? Both mods patch the same code, so the game crashes when
// both do all of their fixes.
bool IsFusionFixPresent();

} // namespace ModernUnlock
