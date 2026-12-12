// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <functional>
#include <string>
#include "common/common_types.h"

/// What the rest of the emulator tells ARM_Recomp (implemented in arm_recomp.cpp; no-ops without one).
namespace Core {

/// ldr:ro loaded a code module (CRO) with its file at cro_address.
void RecompCroLoaded(const std::string& name, u32 cro_address);

/// ldr:ro is unloading a code module.
void RecompCroUnloaded(const std::string& name);

/// Benchmarks: logs (error level, so it is flushed) each time core 0 passes another 10 s of emulated time. Called by
/// both CPU cores' Run, so the plain JIT and the recompiled game can be timed over the same emulated stretch.
void RecompTimeMark(u64 ticks);

/// The mod's debug switch, for the launcher: where its word (debug_on) is in romfs/Vins/debug.bin and that file's size,
/// for the mod build this game was recompiled with. False when there is none.
bool RecompModDebugFlag(u32* offset, u32* file_size);
/// The mod's Debug switch (its debug_on) for the next game start: the launcher's choice. (The mod is native now; the
/// switch was a word in its debug.bin before.)
void RecompSetModDebug(bool on);

/// The launcher's Motion choice for the frames between game ticks: interpolated (true) or predicted.
void RecompSetInterpolate(bool on);

/// The in-game menu: the mod's town music volume, 0-10 (-1 from the getter: not known yet).
void RecompSetMusicVolume(int v);
/// The in-game menu: volume by kind of sound (0 music, 1 voices, 2 effects, 3 ambience, 4 menus), 0-100, live.
void RecompSetSoundVolume(int kind, int percent);
int RecompSoundVolume(int kind);
int RecompMusicVolume();
/// The in-game menu: how fast talk text types, percent of the game's own (100 = the game's, 0 = a page at once), live.
void RecompSetTextSpeed(int percent);
int RecompTextSpeed();

/// The villager chat (native/villager_chat.cpp) wants the player's line: the frontend shows its text box for the
/// villager named `villager` (called on the emulation thread; queue it to the GUI) and answers with
/// RecompChatAnswered when the box closes. Set once by the frontend; without it the chat has no input.
void SetRecompChatAsk(std::function<void(const std::string& villager)> ask);
/// The frontend's text box closed: `sent` = the player sent `text` (UTF-8), else they cancelled.
void RecompChatAnswered(const std::string& text, bool sent);
/// The chat on or off (off: holding R is a normal talk), and the token of the chat helper it talks to on Android.
void RecompChatSetup(bool enabled, const std::string& helper_token);
/// The chat's extras (the PC launcher's Villager chat tab; both on until set): villagers answer the player's letters
/// through Claude, and plain talks now and then open with a line about the last chat.
void RecompChatOptions(bool letter_replies, bool callbacks);
/// Android: the chat helper in Termux doesn't answer, so the frontend starts it (Termux's RUN_COMMAND). Called on a
/// worker thread, again every few seconds while the helper stays silent.
void SetRecompChatHelper(std::function<void()> start);

} // namespace Core
