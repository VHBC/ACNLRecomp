// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The one lock of the system: held while a service answers the game, and by whatever else reaches into the
   system from another thread (the window's amiibo menu, the sound chip's interrupts). It used to be the emulator
   kernel's ("HLE lock"); that kernel's GetHLELock() now hands out this one, so the emulator's code that still takes
   it and the recomp's own code hold the same lock. */

#pragma once

#include <mutex>

namespace Os {

inline std::recursive_mutex& SystemLock() {
    static std::recursive_mutex lock;
    return lock;
}

} // namespace Os
