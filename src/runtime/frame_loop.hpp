#pragma once

namespace ModernUnlock::FrameLoop {

// Hooks the game's own Present call. If that code is not found, or `viaDevice` is set because another mod owns
// it, the swap chain's function table is used instead, as soon as the game has created its device.
bool Install(bool viaDevice);
void Remove();

// True once frames arrive here.
bool IsHooked();

// Service thread: completes a hook through the device when the device is there.
void PollDevice();

} // namespace ModernUnlock::FrameLoop
