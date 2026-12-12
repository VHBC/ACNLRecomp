// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* Where the core object (core/core.h) and the window meet the recomp's own system (os.h). */

#pragma once

#include <memory>
#include <string>
#include <vector>
#include "common/common_types.h"

namespace Core {
class System;
}

namespace Os {

/// Before anything else is set up for a game start: the recomp's own loader reads the game file (false: it cannot).
bool PrepareAlone(const std::string& rom_path);
/// The title ID of the game file given to PrepareAlone, read by the recomp's own loader (0: not one it reads).
u64 PreparedTitleId();
/// The console's memory mode for that game, as a 3DS's system picks it (os_loader.cpp).
u32 PreparedMemoryMode();
/// A game file's title ID, read by the recomp's own loader (0: not a game file it reads).
u64 GameTitleIdOf(const std::string& rom_path);
/// A game file's icon and titles (an SMDH, 0x36C0 bytes; empty: none), read by the recomp's own loader.
std::vector<u8> GameIconOf(const std::string& rom_path);
/// A new amiibo file for an amiibo's ID ("@" and 16 hex digits), made by the recomp's own amiibo reader (os_nfc.cpp).
bool MakeAmiiboFile(const std::string& id, const std::string& path);

/// Once the core has its CPU cores, RAM, graphics and sound: the recomp's own system for this start (its kernel,
/// services and storage are made when the game first runs).
void InstallOwn(Core::System& system);
/// When the game is closed: the own system goes, while the parts it stands on are still there.
void ShutdownOwn();

/// The window's amiibo menu: the recomp's own amiibo reader, if the game is running.
class AmiiboMenu {
public:
    explicit AmiiboMenu(Core::System& system);
    bool IsSearchingForAmiibos();
    bool IsTagActive();
    /// These two are done on the game's thread (os_parts.cpp, OnGameThread): call them WITHOUT Os::SystemLock held,
    /// or the game's thread cannot take them over and they run on the caller's thread after 0.3 s.
    bool LoadAmiibo(const std::string& path);
    void RemoveAmiibo();
    AmiiboMenu* operator->() {
        return this;
    }
    explicit operator bool() const {
        return there;
    }
    bool operator==(std::nullptr_t) const {
        return !there;
    }

private:
    bool there = false;
};

/// The player's bindings changed (the settings windows): the own input service makes its devices anew.
void BindingsChanged();
/// ... the cameras' settings: the own camera service makes its cameras anew.
void CamerasChangedNow();

/// From the core: picks the thread `core` runs next and puts it on the CPU.
void KernelReschedule(u32 core);
/// From the CPU: the running thread makes system call `number`.
void KernelSvc(u32 number);
/// One turn of the own kernel's loop over the cores.
void KernelRunOnce();

} // namespace Os
