// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The mod's blob/looks.c, ported (port.h).

   Debug looks editor (live on the player) and town-music switch. Research: the mod project's
   work/findings/debug_looks_music.md */

#include "common/logging/log.h"
#include "core/arm/recomp/native/port_game.h"

namespace Native::Port {

namespace {

#define look_refresh FN(0x68a80c, void, P<void>) /* save -> player -> model; parts reload over frames */
#define tan_shade FN(0x712c48, u32, P<void>)     /* (block + 4) -> model tan value */
#define scene_obj FN(0x308340, P<void>)
#define room_reload FN(0x5b5b78, int, P<void>, int, P<float>, P<s16>, int, int, int, int, int)

/* attribute: 0 hair style, 1 hair colour, 2 eye colour, 3 skin tone (tan), 4 eye shape (face) */
const u8 look_off[5] = {4, 5, 7, 8, 6};
const u8 look_max[5] = {0x22, 0x10, 6, 0x10, 0xC};

/* Step one attribute by +1/-1 (wrapping) and show it on the live player. Returns 1 if the player model is
   refreshing (wait for looks_busy() to clear before the next window), 0 if nothing to wait for (face). */
int looks_step(P<u8> pl, int attr, int dir) {
    P<u8> blk = save_selected();
    if (!blk || attr < 0 || attr > 4) {
        return 0;
    }
    /* the skin byte is tone | body paint << 4 (Harriet's): only the tone steps, the paint stays (stepping the whole
       byte wiped the paint and reset the tone) */
    const u8 keep = attr == 3 ? static_cast<u8>(blk[look_off[attr]] & 0xf0) : 0;
    int v = (attr == 3 ? blk[look_off[attr]] & 0x0f : static_cast<int>(blk[look_off[attr]])) + dir, n = look_max[attr];
    if (v < 0) {
        v = n - 1;
    }
    if (v >= n) {
        v = 0;
    }
    blk[look_off[attr]] = static_cast<u8>(v | keep);
    if (attr == 4) {
        return 0; /* face: shown by a room reload when done */
    }
    if (attr == 3) {
        *P<u32>(pl + 0x1B4 + 0x1C0) = tan_shade(blk + 4);
    }
    look_refresh(pl);
    return 1;
}
int looks_busy(P<u8> pl) {
    return (pl[0x173] & 0x20) != 0;
}

/* Re-enter the room where the player stands (screen fades) so a new face is built. */
int looks_reload(P<u8> pl) {
    Local<float[3]> pos;
    pos[0] = *P<float>(pl + 0x14);
    pos[1] = *P<float>(pl + 0x18);
    pos[2] = *P<float>(pl + 0x1C);
    Local<s16[3]> rot;
    rot[0] = 0;
    rot[1] = *P<s16>(pl + 0x2E);
    rot[2] = 0;
    return room_reload(scene_obj(), room_id(), pos, rot, 6, 0, 0, 1, 1);
}

/* Town music: the music manager's per-frame update (vtable word 0x8EBCC8) sets the music's volume fader (sound +0xb8:
   start, target, frames, counter; FUN_004c5110 sets it, FUN_00134440 reads it). Right after, the target is scaled by
   music_vol / 10, remembering the game's own target (a target that is not ours is a new one from the game), so its
   fades still play, only quieter. Sound effects and ambience are separate sounds. */
BLOB_VAR(int, music_vol); /* 0-10 (debug "Town music" slider) */
#define music_vol (v_music_vol.get())
/* Secret debug mode: the Debug tab. Distribution builds of the mod (build_blob.py --dist, VINS_DIST): hold L during
   Isabelle's title conversation (room 0x63). Other builds: always on, and this program's launcher sets the mod's
   debug_on from its Debug mode switch before the game starts. This port is the "other builds" code: the title is
   not watched. */
BLOB_VAR(int, debug_on);
#define debug_on (v_debug_on.get())
PORT_VAR(int, was_title);
#define was_title (v_was_title.get())
PORT_VAR(P<u8>, scale_last);
PORT_VAR(float, scale_game);
PORT_VAR(float, scale_ours);
void music_scale(P<u8> snd) {
    P<u8>& last = v_scale_last.get();
    float& game = v_scale_game.get();
    float& ours = v_scale_ours.get();
    P<float> f = P<float>(snd + 0xb8);
    if (snd != last || f[1] != ours) {
        game = f[1]; /* the game's target (new sound, or it set one) */
    }
    last = snd;
    ours = music_vol >= 10 ? game : game * static_cast<float>(music_vol) / 10.0f;
    f[1] = ours;
}
void c_bgm_update(P<u8> bgm) {
    int title = room_id() == 0x63;
    was_title = title;
    FN(0x1d7828, void, P<void>)(bgm);
    P<u8> snd = P<u8>(U32(bgm + 0x10));
    if (snd) {
        music_scale(snd);
    }
}

/* The Contra code turns debug mode on (or off again) in the middle of a game (the user's request, 2026-11-11):
   Up Up Down Down Left Right Left Right B A on the D-pad. Read as the game's own presses (FUN_00521d3c: buttons
   pressed this tick, nothing while input is locked, so not inside menus or talks); sead pad bits: D-pad up 0x10000,
   down 0x20000, left 0x40000, right 0x80000, B 2, A 1. Called once a logic tick (main.c, the player's execute).
   The Debug tab itself appears the next time the tab bar brings its tabs in (opening and closing any menu, or a
   room change): its show filter (FUN_006d4e94 -> c_tab5_shown) only runs then. */
PORT_VAR(int, konami_at);
PORT_VAR(int, konami_idle);
void konami_tick() {
    static const u32 seq[10] = {0x10000, 0x10000, 0x20000, 0x20000, 0x40000, 0x80000, 0x40000, 0x80000, 2, 1};
    int& at = v_konami_at.get();
    int& idle = v_konami_idle.get();
    u32 got = 0;
    for (int k = 0; k < 6; k++) {
        static const u32 keys[6] = {0x10000, 0x20000, 0x40000, 0x80000, 2, 1};
        if (FN(0x521d3c, int, u32)(keys[k])) {
            got = keys[k];
        }
    }
    if (!got) { /* 2 s with nothing: start over */
        if (at && ++idle > 60) {
            at = 0;
        }
        return;
    }
    idle = 0;
    if (got != seq[at]) {
        at = got == seq[0];
        return;
    }
    if (++at < 10) {
        return;
    }
    at = 0;
    debug_on = !debug_on;
    FN(0x58d3b4, void, u32, float)(0x100040f, 0.0f); /* the menus' "decided" sound */
}

/* Bottom-left tab shown? Stock: only online (FUN_00300904). With debug mode: always. */
int c_tab5_shown() {
    return debug_on || FN(0x300904, int)();
}

/* Skin tone by name, like Isabelle's title menu: Lightest, Light, Medium, Dark, Darkest. */
int looks_set(P<u8> pl, int attr, int value) {
    P<u8> blk = save_selected();
    if (!blk || attr < 0 || attr > 4) {
        return 0;
    }
    /* Body paint (the mod's tools/build_mod.py, section AJ): the skin byte is tone | paint << 4, paint 1-4 (white,
       green, blue, violet). 0x10-0x40 here puts a paint on over the tone that is there, 0x80 takes it off; a plain
       tone 0-15 replaces both. */
    if (attr == 3 && value >= 0x10) {
        value = (value & 0x70) | (blk[8] & 0xf);
    }
    blk[look_off[attr]] = static_cast<u8>(value);
    if (attr == 4) {
        return 0;
    }
    if (attr == 3) {
        *P<u32>(pl + 0x1B4 + 0x1C0) = tan_shade(blk + 4);
    }
    look_refresh(pl);
    return 1;
}

/* Harriet's body paint (romfs: the mod's tools/build_paint.py; event 7, parameter 0x7040 + k through c_pot_event).
   It rides on her colour-contacts job, so her machine plays (the user 2026-11-12): in the chair, k 0-3 picks a paint and 5 the wash; her talk then goes to the contacts flow, where a branch
   the recomp answers (native/title.cpp: paint_pending) skips the eye questions. There: 6, before the machine: the eye
   colour she is to put in is the one the player has (her handler's two words: before +0x2e2, wanted +0x2e8), and the
   skin is already written, save and model, so the machine's own reload of the model shows it; 7, after it: a reload
   in case hers left the parts alone; 8: the job is over. */
BLOB_VAR(int, paint_pending); /* 0 none, 1-4 a paint, 6 wash it off */
#define paint_pending (v_paint_pending.get())
int paint_event(P<u8> recept, u32 k) {
    P<u8> pl = player_get_local(4, 0), blk = save_selected();
    if (k < 6) {
        paint_pending = static_cast<int>(k) + 1;
    } else if (k == 8) {
        paint_pending = 0;
    } else if (pl && blk) {
        if (k == 6) {
            *P<u16>(recept + 0x2e2) = *P<u16>(recept + 0x2e8) = blk[7];
            blk[8] = static_cast<u8>((blk[8] & 0xf) | (paint_pending < 5 ? paint_pending << 4 : 0));
            *P<u32>(pl + 0x1B4 + 0x1C0) = tan_shade(blk + 4);
        } else {
            look_refresh(pl);
        }
    }
    return 1;
}

/* Walking / running / swimming speed: the game's movement factors (data, same places vapecord's speed
   changer uses), scaled from their stock values. */
const u32 spd_f[4] = {0x886878, 0x886880, 0x886950, 0x5D41B0}; /* floats; the last is swimming */
PORT_VAR(float[4], spd_stock);
#define spd_stock (v_spd_stock.get())
PORT_VAR(u8, spd_slide);
#define spd_slide (v_spd_slide.get())
PORT_VAR(int, spd_saved);
#define spd_saved (v_spd_saved.get())
void speed_set(int mult_x2) { /* mult_x2: 2 = normal, 3 = 1.5x, 4 = 2x, 6 = 3x */
    if (!spd_saved) {
        for (int i = 0; i < 4; i++) {
            spd_stock[i] = *P<float>(spd_f[i]);
        }
        spd_slide = U8(0x88689C);
        spd_saved = 1;
    }
    float m = mult_x2 * 0.5f;
    for (int i = 0; i < 4; i++) {
        *P<float>(spd_f[i]) = spd_stock[i] * m;
    }
    U8(0x88689C) = static_cast<u8>(spd_slide * mult_x2 / 2);
}

} // namespace

/// "Is the bottom-left tab shown": the C code's answer and this file's, with debug mode on and off.
int TestLooks() {
    const int kept = debug_on;
    int differ = 0;
    for (int on = 0; on < 2; on++) {
        debug_on = on;
        differ += static_cast<int>(CallOriginal("c_tab5_shown", {})) != c_tab5_shown();
    }
    debug_on = kept;
    LOG_INFO(Core_ARM11, "native port: looks: {} of 2 tab answers differ from the C code's (debug mode is {})", differ,
             kept ? "on" : "off");
    return differ ? 1 : 0;
}

bool InstallLooks() {
    return InstallFile("looks", {{"looks_step", ENTRY(looks_step)},
                                 {"looks_busy", ENTRY(looks_busy)},
                                 {"looks_reload", ENTRY(looks_reload)},
                                 {"c_bgm_update", ENTRY(c_bgm_update)},
                                 {"konami_tick", ENTRY(konami_tick)},
                                 {"c_tab5_shown", ENTRY(c_tab5_shown)},
                                 {"looks_set", ENTRY(looks_set)},
                                 {"paint_event", ENTRY(paint_event)},
                                 {"speed_set", ENTRY(speed_set)}});
}

} // namespace Native::Port
