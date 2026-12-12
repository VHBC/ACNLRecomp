// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

/// The program with its window: sets up Qt, opens the game's own window (window.h) and runs until it closes.
/// (The name is the one the program's main, acnl_app/main.cpp, has always called.)
int LaunchQtFrontend(int argc, char* argv[]);
