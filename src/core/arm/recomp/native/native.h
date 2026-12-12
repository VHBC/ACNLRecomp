// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <array>
#include <atomic>
#include <cstring>
#include <initializer_list>
#include "core/arm/recomp/arm_recomp.h" // Ctx and the guest memory access of the recompiled code (recomp.h)

/// Native code in the recompiled game: C++ that replaces recompiled functions listed in recomp/hooks.txt (the game's,
/// by address, or the mod's C code, by symbol). A replacement is called like the function it replaces: the guest's
/// arguments in r0-r3 (more on the guest stack), its result goes in r0, and it returns with Return(c). It may call any
/// guest code with Call(), which keeps r4-r11 and sp as the guest's calling convention does.
namespace Native {

using Fn = void (*)(Ctx*);

/// Replace the function `name` (as in hooks.txt). *original, if given, gets the translation, still callable.
/// False when this build does not have it.
bool Hook(const char* name, Fn fn, Fn* original = nullptr);

/// Native code at one instruction of the game (hooks.txt "at 0xADDR name [0xCONT ...]"): fn runs instead of that
/// instruction, with the guest's registers and flags in the Ctx, and sets c->r[15] to where the game goes on: the
/// next instruction (r15 holds it on the way in), a continuation hooks.txt names, the function's return address (a
/// return, after fn restored what the function had pushed), or anywhere else (a jump). The instruction's condition is
/// fn's to test. False when this build does not have it.
bool HookAt(const char* name, Fn fn);

/// What the replaceable function `name` (hooks.txt) runs now: its replacement once one is installed, else its
/// translation. Calling *SlotOf(name) runs it directly on the guest's registers (no guest call through its
/// address: that one may not be loaded yet). Null when this build does not have it.
Fn* SlotOf(const char* name);

/// The "at" lines of hooks.txt, one by one (several may share a name): their number, name and address, and
/// installing fn at the i-th.
/// hooks.txt "word 0xADDR name 0xSTOCK" lines: a word of the game's (a vtable entry) native code sets to the address of
/// the mod's `name` (glue.cpp GlueWords, once the blob is loaded).
u32 WordCount();
const char* WordName(u32 i);
u32 WordAddr(u32 i);
u32 WordStock(u32 i);
/// Sets them (main.c's blob_init, the blob just loaded): each one still holding its stock word.
void GlueWords(Ctx* c);
u32 AtCount();
const char* AtName(u32 i);
u32 AtAddr(u32 i);
void HookAtIndex(u32 i, Fn fn);

/// This build has `name` to replace.
bool Has(const char* name);

/// The address of a mod symbol listed as "data" in hooks.txt; 0 if this build has none.
u32 Symbol(const char* name);

/// Call guest code at `addr` (bit 0: Thumb), recompiled or not, with word arguments; returns r0. lr, sp and r15 are as
/// they were afterwards.
u32 Call(Ctx* c, u32 addr, std::initializer_list<u32> args = {});

/// Back to the caller (the end of every replacement).
inline void Return(Ctx* c) {
    c->r[15] = c->r[14];
}

inline u32 R32(Ctx* c, u32 a) {
    return mem_r32(c, a);
}
inline u8 R8(Ctx* c, u32 a) {
    return mem_r8(c, a);
}
inline void W32(Ctx* c, u32 a, u32 v) {
    mem_w32(c, a, v);
}
inline void W8(Ctx* c, u32 a, u8 v) {
    mem_w8(c, a, v);
}
inline float RF(Ctx* c, u32 a) {
    const u32 u = mem_r32(c, a);
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}
inline void WF(Ctx* c, u32 a, float f) {
    u32 u;
    std::memcpy(&u, &f, 4);
    mem_w32(c, a, u);
}

/// At each game start, once the recompiled game is known to be this one: the native mods install their replacements
/// (once), and the frame rate's refresh and CPU clock are set.
void InstallAll();

// The native mods (native/*.cpp): each installs itself, false if this build lacks what it needs.
bool InstallHfps();
/// Frames between ticks: between the last two (true, the default) or carried on past the last (false).
void SetInterpolate(bool on);
/// A game starts: the frame rate's history of the last one (models, panes, camera, ticks) is dropped.
void ResetHfps();
/// Each frame (from the frame rate's frame): the in-game menu's music volume.
void MusicTick(Ctx* c);
extern std::atomic<int> music_wanted, music_now;
/// The in-game menu's text speed, percent of the game's own (100: untouched, 0: a page at once).
extern std::atomic<int> text_speed;
bool InstallTitle();
bool InstallDesigns();
bool InstallSound();

/// Volume by kind of sound (0 music, 1 voices, 2 effects, 3 ambience, 4 menus), percent; a change bumps the version
constexpr int SOUND_KINDS = 5;
extern std::array<std::atomic<int>, SOUND_KINDS> sound_volume;
extern std::atomic<int> sound_version;
/// Each frame: sliders moved since the last apply go to the game's sound players.
void SoundTick(Ctx* c);
void ResetSound();

/// Talking with a villager through Claude (native/villager_chat.cpp, the mod's ai_bridge)
bool InstallVillagerChat();
/// The town's furniture limit (ftr_limit.cpp, 2026-11-19): the furniture actor slot table (stock 0x9c7a14, 48), the
/// model banks' entries and map and the actor pool's map, in the mod's memory (port_modvars.cpp, MODVAR_BASE +
/// 0x13000 on; recomp/patches.txt points the game's code at the slot table), 256 of each.
constexpr u32 FTR_SLOTS = 0x28393000, FTR_BANKS = 0x28393400, FTR_BANK_USED = 0x28394800, FTR_POOL_USED = 0x28394820;
/// ...and ScStage's sound banks (one per piece) the same way
constexpr u32 FTR_SND_BANKS = 0x28394840, FTR_SND_USED = 0x28395c40;
/// ...and 256 more round shadows (BsShadowViewMgr's pool of 100, objects of 0x8c)
constexpr u32 FTR_SHADOWS = 0x28395c60, FTR_SHADOW_EXTRA = 256;
/// ...and the furniture's collision boxes: the game's third shape list (0x986f10, room for 100, appended to with no
/// bound) moved here with room for 512 (patches.txt F.)
constexpr u32 FTR_SHAPES = 0x2839e860, FTR_SHAPE_MAX = 512;
constexpr u32 FTR_SLOT_MAX = 256;
/// Its hooks.txt "at" handlers by name (bank_*, snd_*, vram_pick_*, pool_*, shadow_more); null for any other name.
Fn FtrLimitHandler(const char* name);
/// The mod's hooks into the game that used to be code.ips patches into its jump table (glue.cpp)
bool InstallGlue();
/// With ACNL_NATIVE_ALL_OFF: only the furniture-limit handlers. The plain patches (patches.txt F.) are always in the
/// game and count on them: without them the game's bank tables are overrun at the title (found 2026-11-25).
void InstallFtrLimitOnly();
/// A game starts: the mod has not started yet (it does at the Item.bin load).
void ResetGlue();
/// A game starts: a chat left open by the last one ends (its Claude Code process too).
void ResetVillagerChat();
/// The game commits its save (port_items.cpp write_ours): the Claude letters it posted since are in the save now, and
/// leave the waiting file. On the game's fiber: the files change on a worker thread.
void VillagerChatSaved();

} // namespace Native
