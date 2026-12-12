// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// The game's recompiled code, where it comes from (recomp_game.h): built into the program, or (ACNL_GAME_DLL, the
// program as it is handed out) the library acnl_game.dll the player's computer makes from their own game file.

#pragma once

#include <string>

namespace Core {

enum class RecompGameState {
    Ready,    // the game's code is there (always, in a program with it built in)
    Missing,  // no acnl_game.dll yet
    Outdated, // one made for another version of the program: build it again
    Broken,   // there, but it does not load
};

/// Finds and loads acnl_game.dll if that has not been done yet; *why: what is wrong, for the player
RecompGameState RecompGameLoad(std::string* why = nullptr);

/// Whether the program has the game's code built in (no library to make)
bool RecompGameBuiltIn();

/// The stamp a library must have for this program (empty in a program with the game built in)
std::string RecompGameStamp();

/// Where the builder puts the library: <user folder>/game/acnl_game.dll
std::string RecompGameLibraryPath();

/// Lets go of a loaded library that is out of date, so a new build can take its place (not once a game ran)
void RecompGameUnload();

} // namespace Core

#ifdef ACNL_GAME_DLL
extern "C" {
#include "core/arm/recomp/recomp_game.h"
extern RecompGameTables recomp_game; // the loaded library's tables; empty ones before
}
#endif
