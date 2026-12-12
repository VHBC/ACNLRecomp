// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The mod's blob/anim.c, ported (port.h).

   Custom player animations (made with the Blender add-on): every .bcres in romfs Vins/Anim/ is loaded at boot and
   its skeletal animations (DATA slot 9) are listed by the debug menu.

   Playing one never replaces a stock animation. The game turns an animation ID into its resource through the
   table at ANIM_MGR + 0xe80 (16-byte entries, the first word the CANM; FUN_0076f954), read once when the model
   binds it (FUN_001abd24 -> FUN_004eedec). So the stand-still entry (0xc nml_wait1) is aimed at ours just for
   that call and put back at once; the model then plays our CANM under ID 0xc (its face follows the wait's),
   and its own idle requests for 0xc leave it alone. Walking starts the walk as usual. A one-shot animation
   returns to the stock wait when it ends (canim_tick). */

#include "common/logging/log.h"
#include <cstdlib>
#include "core/arm/recomp/native/port_game.h"

namespace Native::Port {

namespace {

#define ANIM_MGR 0xa14b5c
#define WAIT_ID 0xc
#define ANIM_ENTRY (P<u32>(ANIM_MGR + 0xe80 + WAIT_ID * 0x10))
#define model_anim FN(0x1ce548, void, P<void>, int, int, int, int, float, float, float, float, float)
#define model_frame FN(0x70acac, float, P<void>, int)
#define PL_MODEL 0x1b4 /* player actor -> its model */

BLOB_FN(int, rom_list, P<const char>, P<void>, int); /* items.c: (path, each(name, is_dir), max) */
BLOB_FN(P<u8>, rom_read, P<const char>, P<u32>);
BLOB_FN(void, rom_free, P<u32>);

#define POOL_SIZE 0xA0000 /* (0x20000 until the pet animations, 214 KB, 2026-11-14; 0x60000 until the cheek kiss, 2026-11-16: all the
                             files came to 407 KB) */
#define CANIM_MAX 64
PORT_VAR(u8[POOL_SIZE], pool); /* (in the game's reach: the models point into it) */
#define pool (v_pool.get())
PORT_VAR(u32, pool_used);
#define pool_used (v_pool_used.get())
struct canim {
    P<const char> name;
    P<u8> res;
    float frames;
    u8 loop;
};
PORT_VAR(canim[CANIM_MAX], anims);
#define anims (v_anims.get())
BLOB_VAR(int, canim_count);
#define canim_count (v_canim_count.get())
BLOB_VAR(int, canim_skipped); /* loaded / files that did not fit or were not CGFX */
#define canim_skipped (v_canim_skipped.get())
/* (canim_page, canim_shown: the debug menu's list, blob/friend.c, are the C code's own still) */

// The file's own numbers, read where they are (a .bcres has them at any offset)
u16 h16(const u8* p) {
    u16 v;
    std::memcpy(&v, p, 2);
    return v;
}
u32 h32(const u8* p) {
    u32 v;
    std::memcpy(&v, p, 4);
    return v;
}
float hf(const u8* p) {
    float v;
    std::memcpy(&v, p, 4);
    return v;
}
s32 rel(const u8* p) {
    return static_cast<s32>(h32(p));
}

void add_file(P<const char> name, int is_dir) {
    int n = 0;
    while (name[n]) {
        n++;
    }
    if (is_dir || n < 7 || n > 48) {
        return;
    }
    P<const char> x = name + n - 6;
    if (!(x[0] == '.' && (x[1] | 32) == 'b' && (x[2] | 32) == 'c' && (x[3] | 32) == 'r' && (x[4] | 32) == 'e' &&
          (x[5] | 32) == 's')) {
        return;
    }
    static const char dir[] = "Vins/Anim/";
    Local<char[64]> path;
    for (int i = 0; i < 10; i++) {
        path[i] = dir[i];
    }
    for (int i = 0; i <= n; i++) {
        path[10 + i] = name[i];
    }
    Local<u32[4]> h;
    P<u8> f = rom_read(path, h);
    if (!f) {
        canim_skipped++;
        return;
    }
    u32 size = h[2];
    if (size < 0x14 + 0x88 || f[0] != 'C' || f[1] != 'G' || f[2] != 'F' || f[3] != 'X' || pool_used + size > POOL_SIZE) {
        rom_free(h);
        canim_skipped++;
        return;
    }
    u8* res = pool + pool_used; /* kept for good: the models point into it */
    ReadBytes(f.a, res, size);
    rom_free(h);
    pool_used = (pool_used + size + 15) & ~15u;
    u8* data = res + h16(res + 6);
    u8* slot = data + 8 + 8 * 9; /* skeletal animations */
    u32 count = h32(slot);
    if (!count) {
        return;
    }
    u8* dict = slot + 4 + rel(slot + 4);
    for (u32 i = 0; i < count && canim_count < CANIM_MAX; i++) {
        u8* node = dict + 0x1c + 0x10 * i;
        u8* canm = node + 12 + rel(node + 12);
        if (canm[0] != 'C' || canm[1] != 'A' || canm[2] != 'N' || canm[3] != 'M') {
            continue;
        }
        canim* a = &anims[canim_count++];
        a->name = P<const char>(GuestOf(node + 8 + rel(node + 8)));
        a->res = GuestOf(canm);
        a->frames = hf(canm + 0x14);
        a->loop = h32(canm + 0x10) & 1;
    }
}

void canim_init() {
    rom_list(GS("Vins/Anim"), CB("add_file"), 256);
    LOG_INFO(Core_ARM11, "native port: anim: {} animations, {} files skipped, {:#x} of {:#x} bytes of the pool used", canim_count,
             canim_skipped, pool_used, POOL_SIZE);
    if (std::getenv("ACNL_PORT_SELFTEST")) {
        std::string names;
        for (int k = 0; k < canim_count; k++) {
            names += (k ? ", " : "") + StrOf(anims[k].name) + " (" + std::to_string(static_cast<int>(anims[k].frames)) +
                     (anims[k].loop ? " frames, loops)" : " frames)");
        }
        LOG_INFO(Core_ARM11, "native port: anim: {} animations, {} files skipped, {:#x} bytes: {}", canim_count,
                 canim_skipped, pool_used, names);
    }
}
P<const char> canim_name(int k) {
    return k >= 0 && k < canim_count ? anims[k].name : P<const char>();
}

int canim_find(P<const char> name) { /* index of the animation called name, or -1 */
    for (int k = 0; k < canim_count; k++) {
        P<const char> a = anims[k].name;
        int i = 0;
        while (a[i] && a[i] == name[i]) {
            i++;
        }
        if (!a[i] && !name[i]) {
            return k;
        }
    }
    return -1;
}
/* Animation k's CANM itself, in the pool (port_pet.cpp writes the frames of its place holder into it). */
P<u8> canim_res(int k) {
    return k >= 0 && k < canim_count ? anims[k].res : P<u8>();
}
float canim_frames(int k) {
    return k >= 0 && k < canim_count ? anims[k].frames : 0.0f;
}
/* Bind custom animation k to a model (a player's: actor + 0x1b4); loop -1 = as exported. Nothing watches it. */
void canim_start(P<u8> model, int k, int loop) {
    if (k < 0 || k >= canim_count || !model) {
        return;
    }
    u32 keep = ANIM_ENTRY[0];
    ANIM_ENTRY[0] = anims[k].res.a;
    model_anim(model, WAIT_ID, loop < 0 ? anims[k].loop : loop, 0xF, 0, 0.0f, 1.0f, 6.0f, 6.0f, 6.0f);
    ANIM_ENTRY[0] = keep;
}

/* For a model that is not played through model_anim (a villager's, kiss.c sit_play): the wait's entry aimed at
   animation k for the caller's own play call, and put back with what this returned. */
u32 canim_aim(int k) {
    u32 keep = ANIM_ENTRY[0];
    if (k >= 0 && k < canim_count) {
        ANIM_ENTRY[0] = anims[k].res.a;
    }
    return keep;
}
void canim_unaim(u32 keep) {
    ANIM_ENTRY[0] = keep;
}

PORT_VAR(P<u8>, playing_model);
#define playing_model (v_playing_model.get())
PORT_VAR_INIT(int, playing, -1);
#define playing (v_playing.get())
PORT_VAR(int, play_ticks);
#define play_ticks (v_play_ticks.get())
PORT_VAR(float, play_prev);
#define play_prev (v_play_prev.get())
/* Play custom animation k; a one-shot goes back to standing when it ends (canim_tick). */
void canim_play(P<u8> model, int k) {
    if (k < 0 || k >= canim_count || !model) {
        return;
    }
    canim_start(model, k, -1);
    playing_model = model;
    playing = k;
    play_ticks = 0;
    play_prev = 0.0f;
}
/* Once per frame: a one-shot animation that has ended goes back to the stock wait. */
void canim_tick(P<u8> pl) {
    if (playing < 0) {
        return;
    }
    P<u8> m = playing_model;
    if (m != pl + PL_MODEL || *P<u16>(m + 0x70) != WAIT_ID) { /* something else took over */
        playing = -1;
        return;
    }
    float f = model_frame(m, 0);
    int ended = f >= anims[playing].frames - 0.5f || f < play_prev ||
                ++play_ticks > static_cast<int>(anims[playing].frames) * 2 + 30;
    play_prev = f;
    if (!anims[playing].loop && ended) {
        model_anim(m, WAIT_ID, 1, 0xF, 0, 0.0f, 1.0f, 8.0f, 8.0f, 8.0f);
        playing = -1;
    }
}

} // namespace

bool InstallAnim() {
    return InstallFile("anim", {{"add_file", ENTRY(add_file)},
                                {"canim_init", ENTRY(canim_init)},
                                {"canim_name", ENTRY(canim_name)},
                                {"canim_find", ENTRY(canim_find)},
                                {"canim_frames", ENTRY(canim_frames)},
                                {"canim_res", ENTRY(canim_res)},
                                {"canim_start", ENTRY(canim_start)},
                                {"canim_aim", ENTRY(canim_aim)},
                                {"canim_unaim", ENTRY(canim_unaim)},
                                {"canim_play", ENTRY(canim_play)},
                                {"canim_tick", ENTRY(canim_tick)}});
}

} // namespace Native::Port
