// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include "common/logging/log.h"
#include "acnl_settings/settings.h"
#include "core/arm/recomp/native/native.h"
#include "core/arm/recomp/native/port.h"
#include "core/core.h"
#include "core/arm/recomp/os/os_clock.h"
#include "acnl_video/gpu.h"

extern "C" {
typedef void (*RecompFn)(Ctx*);
// Generated from recomp/hooks.txt (recomp_table.c; none in recomp_stub.c)
struct RecompHook {
    const char* name;
    u32 addr;
    RecompFn* slot; // what the function calls (f_X -> *slot), the translation o_X to begin with
    RecompFn orig;
};
struct RecompSymbol {
    const char* name;
    u32 addr;
};
#ifndef ACNL_GAME_DLL
extern const RecompHook recomp_hooks[];
#endif
#ifndef ACNL_GAME_DLL
extern const u32 recomp_hook_count;
#endif
#ifndef ACNL_GAME_DLL
extern const RecompSymbol recomp_symbols[];
#endif
struct RecompAt { // hooks.txt "at": native code at one instruction
    const char* name;
    u32 addr;
    RecompFn* slot; // empty: the instruction itself
};
#ifndef ACNL_GAME_DLL
extern const RecompAt recomp_ats[];
#endif
#ifndef ACNL_GAME_DLL
extern const u32 recomp_at_count;
#endif
struct RecompWord { // hooks.txt "word"
    const char* name;
    u32 addr, stock;
};
#ifndef ACNL_GAME_DLL
extern const RecompWord recomp_words[];
#endif
#ifndef ACNL_GAME_DLL
extern const u32 recomp_word_count;
#endif
#ifndef ACNL_GAME_DLL
extern const u32 recomp_symbol_count;
#endif
}
#ifdef ACNL_GAME_DLL // (the tables of the library the player's computer built: recomp_game_host.h)
#include "core/arm/recomp/recomp_game_host.h"
#define recomp_hooks (static_cast<const RecompHook*>(recomp_game.hooks))
#define recomp_hook_count (*recomp_game.hook_count)
#define recomp_symbols (static_cast<const RecompSymbol*>(recomp_game.symbols))
#define recomp_symbol_count (*recomp_game.symbol_count)
#define recomp_ats (static_cast<const RecompAt*>(recomp_game.ats))
#define recomp_at_count (*recomp_game.at_count)
#define recomp_words (static_cast<const RecompWord*>(recomp_game.words))
#define recomp_word_count (*recomp_game.word_count)
#endif

namespace Native {

bool Hook(const char* name, Fn fn, Fn* original) {
    for (u32 i = 0; i < recomp_hook_count; i++) {
        if (std::strcmp(recomp_hooks[i].name, name) == 0) {
            if (original) {
                *original = recomp_hooks[i].orig;
            }
            *recomp_hooks[i].slot = fn;
            return true;
        }
    }
    return false;
}

bool HookAt(const char* name, Fn fn) {
    for (u32 i = 0; i < recomp_at_count; i++) {
        if (std::strcmp(recomp_ats[i].name, name) == 0) {
            *recomp_ats[i].slot = fn;
            return true;
        }
    }
    return false;
}

u32 WordCount() {
    return recomp_word_count;
}
const char* WordName(u32 i) {
    return recomp_words[i].name;
}
u32 WordAddr(u32 i) {
    return recomp_words[i].addr;
}
u32 WordStock(u32 i) {
    return recomp_words[i].stock;
}

u32 AtCount() {
    return recomp_at_count;
}
const char* AtName(u32 i) {
    return recomp_ats[i].name;
}
u32 AtAddr(u32 i) {
    return recomp_ats[i].addr;
}
void HookAtIndex(u32 i, Fn fn) {
    *recomp_ats[i].slot = fn;
}

Fn* SlotOf(const char* name) {
    for (u32 i = 0; i < recomp_hook_count; i++) {
        if (std::strcmp(recomp_hooks[i].name, name) == 0) {
            return recomp_hooks[i].slot;
        }
    }
    return nullptr;
}

bool Has(const char* name) {
    for (u32 i = 0; i < recomp_hook_count; i++) {
        if (std::strcmp(recomp_hooks[i].name, name) == 0) {
            return true;
        }
    }
    return false;
}

u32 Symbol(const char* name) {
    for (u32 i = 0; i < recomp_symbol_count; i++) { // the mod's functions (their addresses of their own)
        if (std::strcmp(recomp_symbols[i].name, name) == 0) {
            return recomp_symbols[i].addr;
        }
    }
    return Port::ModVarAddr(name); // its variables and pages (port_modvars.cpp)
}

u32 Call(Ctx* c, u32 addr, std::initializer_list<u32> args) {
    const u32 lr = c->r[14], sp = c->r[13], pc = c->r[15];
    const u32 extra = args.size() > 4 ? static_cast<u32>(args.size()) - 4 : 0;
    const u32 call_sp = (sp - extra * 4) & ~7u; // the fifth argument on, at [sp]; sp 8-aligned at the call
    u32 i = 0;
    for (u32 a : args) {
        if (i < 4) {
            c->r[i] = a;
        } else {
            mem_w32(c, call_sp + (i - 4) * 4, a);
        }
        i++;
    }
    c->r[13] = call_sp;
    rt_call(c, addr);
    c->r[13] = sp;
    c->r[14] = lr;
    c->r[15] = pc; // (an "at" hook's way on: a call of the game's in the middle must not move it)
    return c->r[0];
}

// The in-game menu's music volume (the mod's music_vol, 0-10): asked for from the GUI, written on the next frame by the
// emulation thread (the GUI never writes guest memory itself); the value in the game read back each frame.
std::atomic<int> music_wanted{-1}, music_now{-1};
u32 sym_music;

void MusicTick(Ctx* c) {
    if (!sym_music) {
        return;
    }
    const int want = music_wanted.exchange(-1);
    if (want >= 0) {
        W32(c, sym_music, static_cast<u32>(want));
    }
    music_now = static_cast<int>(R32(c, sym_music));
}

// Text speed (the in-game menu's Game tab; the user's request, 2026-11-11). The talk window's typing step
// FUN_005f8eb0(seq) gives the text a budget of letters each tick: seq+0xac += seq+0xb0 (letters a tick) x a factor
// (+0xb4, or +0xb8 while the player hurries it; +0xbc when it is not negative: a pace the talk sets itself, as
// Kapp'n's song does to type in time with its music, and that is left alone). The setting scales +0xb0 for the
// length of the step only, so nothing else that reads it sees another value.
std::atomic<int> text_speed{100};
Fn text_step_orig;

void TextStep(Ctx* c) {
    const u32 seq = c->r[0];
    const int percent = text_speed;
    if (percent == 100 || seq < 0x100000 || seq >= 0x40000000) {
        text_step_orig(c);
        return;
    }
    const u32 kept = R32(c, seq + 0xb0);
    const float base = RF(c, seq + 0xb0), pace = RF(c, seq + 0xbc);
    if (!(pace < 0.0f) || !(base > 0.0f) || !(base < 1000.0f)) {
        text_step_orig(c);
        return;
    }
    WF(c, seq + 0xb0, base * (percent <= 0 ? 200.0f : static_cast<float>(percent) / 100.0f)); // 0: at once
    const u32 scaled = R32(c, seq + 0xb0);
    text_step_orig(c);
    if (R32(c, seq + 0xb0) == scaled) { // (a tag in the text may have set a new one meanwhile: that one stays)
        W32(c, seq + 0xb0, kept);
    }
}

void InstallAll() {
    static int hfps = -1; // replacements are for the process: installed once
    if (hfps < 0) {
        hfps = !std::getenv("ACNL_NATIVE_ALL_OFF") && InstallHfps();
        sym_music = Symbol("music_vol");
        LOG_INFO(Core_ARM11, "native: frame rate {}", hfps ? "installed" : "not used (the mod's own runs)");
        const bool title = !std::getenv("ACNL_NATIVE_ALL_OFF") && InstallTitle();
        LOG_INFO(Core_ARM11, "native: debug-mode title {}", title ? "installed" : "not used");
        const bool designs = !std::getenv("ACNL_NATIVE_ALL_OFF") && InstallDesigns();
        LOG_INFO(Core_ARM11, "native: pattern-page owners {}", designs ? "installed" : "not used");
        const bool sound = !std::getenv("ACNL_NATIVE_ALL_OFF") && InstallSound();
        LOG_INFO(Core_ARM11, "native: sound volumes {}", sound ? "installed" : "not used");
        const bool text = !std::getenv("ACNL_NATIVE_ALL_OFF") && Hook("0x5f8eb0", TextStep, &text_step_orig);
        LOG_INFO(Core_ARM11, "native: text speed {}", text ? "installed" : "not used");
        const bool chat = !std::getenv("ACNL_NATIVE_ALL_OFF") && InstallVillagerChat();
        LOG_INFO(Core_ARM11, "native: villager chat {}", chat ? "installed" : "not used");
        const bool glue = !std::getenv("ACNL_NATIVE_ALL_OFF") && InstallGlue();
        LOG_INFO(Core_ARM11, "native: the mod's hooks into the game {}", glue ? "installed" : "not used");
        if (!std::getenv("ACNL_NATIVE_ALL_OFF")) {
            Port::InstallAll(); // the mod's C code, the files ported so far (port.h)
        } else {
            InstallFtrLimitOnly();
        }
    }
    Port::Reset();
    ResetGlue();
    Port::ArenaHost(); // the mod's memory in the game from the start: its variables at their starting values
    ResetVillagerChat();
    // each game start: a refresh rate other than the 3DS's needs the native frame rate (the mod's would run the game
    // that much faster), and the emulated CPU as much faster, so a refresh has the time a 3DS one has
    if (const char* hz = std::getenv("ACNL_REFRESH_HZ")) { // tests started without the launcher
        AcnlVideo::SetRefreshRate(std::atof(hz));
    }
    if (!hfps) {
        AcnlVideo::SetRefreshRate(0);
    } else {
        ResetHfps();
    }
    ResetSound();
    const double scale = static_cast<double>(AcnlVideo::FRAME_TICKS) / AcnlVideo::RefreshTicks();
    const u32 percent = Settings::values.cpu_clock_percentage.GetValue();
    const u32 clock = scale > 1.0 ? static_cast<u32>(std::ceil(percent * scale)) : percent;
    Core::System::GetInstance().Clock().SetSpeed(clock);
    LOG_INFO(Core_ARM11, "native: screens refresh at {:.2f} Hz, emulated CPU at {}%",
             static_cast<double>(Os::CLOCK_HZ) / AcnlVideo::RefreshTicks(), clock);
}

} // namespace Native
