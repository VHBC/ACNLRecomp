// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The mod's blob/cave.c, ported (port.h).

   The secret waterfall room ("the cave").

   No new room ID: the cave borrows the local player's own LEFT room scene (PlayerHouseN_Left, room 7 + 6N; its shell
   idr_room_1W_8_e has the doorway on the east wall, so the cave is entered from the right). A room's whole contents
   are one 0x302-byte record in the save (flags incl. size and light, 10x10 floor items, 8x8 table tops, wallpaper,
   floor, music; vapecord's ACNL_Room), the basement's at save + 0x5D900 + N * 0x1228 + 0x18 + 2 * 0x302. So:
   - going in: the real record is put aside, the cave's record goes into its place, then a room warp (FUN_00304c68,
     as vapecord's room warper) into that scene. The game then runs it as the player's own room: placing, moving,
     storage, everything works as at home.
   - every room change goes through FUN_005b5b78 (mgr, room, pos, rot, ...); while in the cave, leaving to any other
     room (the stairs) is turned into a warp to the town at the spot the player went in from.
   - the furniture itself is NOT read from the record when the room is entered: every house room has a map object
     (FUN_002fe7cc(room - 1), built when the save loads) whose 16x16 item layers (map +0x30 floor, +0x34 table tops,
     0x400 bytes each) the room runs on. So those two layers are swapped too.
   - once the player is out (another room, no change pending) record and layers are taken back into the cave buffer
     and the real room goes back. A save made while inside writes the real room (cave_stage, around every save
     staging copy), the cave itself lives in data:/vins_cave.dat (written whenever the game commits a save). */

#include <vector>
#include "common/logging/log.h"
#include "core/arm/recomp/native/port_game.h"
#include "core/arm/recomp/os/os_storage.h"

namespace Native::Port {

namespace {

#define CAVE_SHELL_ID 0x11f /* the 8x8 left-room shell idr_room_1W_8_e, the cave's room */

#define save_write FN(0x1b8e44, int, P<const char>, int, P<const void>, u32, int)
#define save_read FN(0x1b8b74, int, P<const char>, int, P<void>, u32)
#define SAVE_BUF (P<u8>(*P<P<u8>>(0x95bf74))) /* = save file offset 0 */
#define local_index FN(0x2ff8b0, int, int)    /* (4): the local player's save slot */
#define room_warp FN(0x304c68, int, int, int, int, int) /* (room, 1, 1, 0) */
#define map_of FN(0x2fe7cc, P<u8>, int)       /* map object of room + 1 */
#define LAYER 0x400                           /* one 16x16 item layer */
#define house_of FN(0x30fbb4, P<u8>, P<u8>, int) /* (save + 0x5D900, slot) -> that player's house */
#define room_vsize FN(0x6fae98, u32, P<u8>, int) /* (house, room index) -> size code from the record */
#define MAP_VSIZE 0x50 /* map object: cached size code (vapecord RoomData.visualSize; set when the save loads, so a
                          swapped record alone kept the left room's 4x4: user screenshot 2026-11-06) */
#define ROOM_INDEX 4   /* left */
#define col_of FN(0x75291c, P<u8>, P<u8>, int, int) /* (map, 0, 0) -> acre 0's collision block; the grid is at +0x1c */
#define COL_GRID 0x1c
#define COL 0xa00 /* (the map builder FUN_006a6408 copies it at save load; it does not follow +0x50, so the cave walked
                     like 4x4 in an 8x8 look). The 8x8 shell's grid: cave_col(), from the player's game files. */
#define SHELL_NAMES (P<P<const char>>(0x94e4c4)) /* acre / room model names by model ID ("Bg/Indoor/Models/%s.bcres") */
#define NEXT_ROOM (*P<u8>(*P<u32>(0x2f74d4) + 3)) /* 0xa5 = no change pending */

#define REC 0x302
#define HOUSE0 0x5D900
#define HOUSE_SIZE 0x1228
#define BF_REC (0x18 + 4 * REC) /* house room 4 = left (0 mid, 1 2F, 2 BF, 3 right, 5 back) */
#define CAVE_WALL 0x23aa        /* dig-site wall (wall_stratum: rock layers, fossils) */
#define CAVE_FLOOR 0x241c       /* mossy carpet */
#define CAVE_PATH "/vins_cave.dat"
#define CAVE_MAGIC 0x56414356 /* "VCAV" */

BLOB_FN(int, orig_room_go, P<void>, int, P<float>, P<s16>, u32, u32, u32, u32, u32); /* start.S */
BLOB_FN(void, stones_arriving);                                                    /* stones.c */

struct Cave {
    u32 magic, version;
    u8 rec[REC];
    u8 pad[2];
    u8 layer[2][LAYER];
};
static_assert(sizeof(Cave) == 0xB0C); /* (the file /vins_cave.dat is this, as the C code wrote it) */
PORT_VAR(Cave, cave);
#define cave (v_cave.get())
PORT_VAR(u8[REC], real);
#define real (GuestOf(&v_real.get()[0]))
PORT_VAR(u8[REC], tmp);
#define tmp (GuestOf(&v_tmp.get()[0]))
PORT_VAR(u8[2][LAYER], real_layer);
#define real_layer(l) (GuestOf(&v_real_layer.get()[l][0]))
PORT_VAR(u32, real_vsize);
#define real_vsize (v_real_vsize.get())

/* The cave's own wallpaper and floor (the user's art, the mod's tools/build_cave_tex.py -> romfs Item/Model/Vins/):
   while the cave is in, the two stock items it uses load from there instead (items.c item_models = the game's
   item -> model name table, "Item/Model/<name>.bcres"); everywhere else they stay the stock dig-site wall and mossy
   carpet. */
Needs need_item_models{"item_models"};
#define item_models (P<P<const char>>(Sym("item_models")))
PORT_VAR(P<const char>[2], real_model);
#define real_model (v_real_model.get())
PORT_VAR(int, models_in);
#define models_in (v_models_in.get())
PORT_VAR(P<const char>, real_shell);
#define real_shell (v_real_shell.get())
PORT_VAR(u32, shell_id);
#define shell_id (v_shell_id.get())
/// The 8x8 shell's walk collision: its block of Bg/Data/idr_jmp.bin (one 0xa00-byte block per room model from ID
/// 0x109), read once from the player's own copy of the game. nullptr: not readable (the room keeps its own).
const u8* cave_col() {
    static std::vector<u8> col;
    static bool tried = false;
    if (!tried) {
        tried = true;
        std::vector<u8> jmp;
        const std::size_t at = static_cast<std::size_t>(CAVE_SHELL_ID - 0x109) * COL;
        if (Os::ReadGameFile("/Bg/Data/idr_jmp.bin", &jmp) && jmp.size() >= at + COL) {
            col.assign(jmp.begin() + at, jmp.begin() + at + COL);
        } else {
            LOG_ERROR(Core_ARM11, "cave: the 8x8 room's walk collision (Bg/Data/idr_jmp.bin) could not be read");
        }
    }
    return col.empty() ? nullptr : col.data();
}
void shell_swap(u32 model) { /* model ID: the cave's shell in; 0: back */
    if (shell_id) {
        SHELL_NAMES[shell_id] = real_shell;
        shell_id = 0;
    }
    if (model == CAVE_SHELL_ID) {
        real_shell = SHELL_NAMES[model];
        SHELL_NAMES[model] = GS("idr_cave");
        shell_id = model;
    }
}
void models_swap(int in) {
    static const u16 ids[2] = {CAVE_WALL, CAVE_FLOOR};
    static const char* const ours[2] = {"Vins/cave_wall", "Vins/cave_floor"};
    if (in == models_in) {
        return;
    }
    for (int i = 0; i < 2; i++) {
        if (in) {
            real_model[i] = item_models[ids[i] - 0x2000];
            item_models[ids[i] - 0x2000] = GS(ours[i]);
        } else {
            item_models[ids[i] - 0x2000] = real_model[i];
        }
    }
    models_in = in;
}
PORT_VAR(u8[COL], real_col);
#define real_col (GuestOf(&v_real_col.get()[0]))
PORT_VAR(int, col_saved);
#define col_saved (v_col_saved.get())
enum { CV_OFF, CV_REQ, CV_IN };
PORT_VAR(int, cv_state);
#define cv_state (v_cv_state.get())
PORT_VAR(int, cv_slot);
#define cv_slot (v_cv_slot.get())
PORT_VAR(int, cv_wait);
#define cv_wait (v_cv_wait.get())
PORT_VAR(float[3], cv_pos);
#define cv_pos (v_cv_pos.get())
PORT_VAR(s16[3], cv_rot);
#define cv_rot (v_cv_rot.get())

void copy(P<void> d, P<const void> s, u32 n) { /* (game memory to game memory) */
    std::vector<u8> buf(n);
    ReadBytes(s.a, buf.data(), n);
    WriteBytes(d.a, buf.data(), n);
}
void put32(u8* p, u32 v) {
    std::memcpy(p, &v, 4);
}
u32 get32(const u8* p) {
    u32 v;
    std::memcpy(&v, p, 4);
    return v;
}
P<u8> bf(int slot) {
    return SAVE_BUF + HOUSE0 + slot * HOUSE_SIZE + BF_REC;
}
int cave_room() {
    return 7 + 6 * cv_slot;
}
void take_out(int restore);
P<u8> layer(int i) {
    P<u8> m = map_of(cave_room() - 1);
    return m ? P<u8>(*P<P<u8>>(m + 0x30 + 4 * i)) : P<u8>();
}
#define CAVE_REC (GuestOf(&cave.rec[0]))
#define CAVE_LAYER(l) (GuestOf(&cave.layer[l][0]))

void fresh() { /* an empty 8x8 cave */
    u8* r = cave.rec;
    for (int i = 0; i < REC; i++) {
        r[i] = 0;
    }
    r[0x1d] = 0xff;
    r[0x1e] = 4; /* (as unused rooms) size 4 = 8x8 */
    for (int i = 0x22; i < 0x62; i++) {
        r[i] = 0xff; /* the two active-state bitmaps, as unused rooms */
    }
    for (int i = 0; i < 100 + 64 + 4; i++) {
        put32(r + 0x62 + i * 4, 0x7ffe);
    }
    put32(r + 0x2f2, CAVE_WALL);
    put32(r + 0x2f6, CAVE_FLOOR);
    for (int l = 0; l < 2; l++) {
        for (int i = 0; i < LAYER / 4; i++) {
            put32(cave.layer[l] + 4 * i, 0x7ffe);
        }
    }
    cave.pad[0] = cave.pad[1] = 0; /* (the "set up" bits, below) */
    cave.magic = CAVE_MAGIC;
    cave.version = 2;
}

void cave_load() { /* a save was loaded (design.c dsn_load) */
    cv_state = CV_OFF; /* (the buffer holds the real room again) */
    models_swap(0);
    shell_swap(0);
    if (save_read(GS(CAVE_PATH), 0, GuestOf(&cave), sizeof(Cave)) != 1 || cave.magic != CAVE_MAGIC || cave.version != 2) {
        fresh();
    }
}
void cave_save() { /* the game commits its save (design.c dsn_save) */
    if (cave.magic != CAVE_MAGIC) {
        fresh();
    }
    if (cv_state == CV_IN && SAVE_BUF) {
        take_out(0);
    }
    save_write(GS(CAVE_PATH), 0, GuestOf(&cave), sizeof(Cave), 0);
}
void cave_stage(int begin) { /* around every save staging copy: the real room */
    if (cv_state != CV_IN || !SAVE_BUF) {
        return;
    }
    if (begin) {
        copy(tmp, bf(cv_slot), REC);
        copy(bf(cv_slot), real, REC);
    } else {
        copy(bf(cv_slot), tmp, REC);
    }
}

int cave_request() { /* debug menu: 0 ok, < 0 why not */
    if (cv_state != CV_OFF) {
        return -1;
    }
    if (room_id() != 0) {
        return -2;
    }
    cv_state = CV_REQ;
    cv_wait = 0;
    return 0;
}

void take_out(int restore) { /* the live cave -> buffer; restore: the real room back */
    copy(CAVE_REC, bf(cv_slot), REC);
    for (int l = 0; l < 2; l++) {
        if (layer(l)) {
            copy(CAVE_LAYER(l), layer(l), LAYER);
        }
    }
    if (!restore) {
        return;
    }
    copy(bf(cv_slot), real, REC);
    for (int l = 0; l < 2; l++) {
        if (layer(l)) {
            copy(layer(l), real_layer(l), LAYER);
        }
    }
    P<u8> m = map_of(cave_room() - 1);
    if (m) {
        *P<u32>(m + MAP_VSIZE) = real_vsize;
    }
    if (m && col_saved && col_of(m, 0, 0)) {
        copy(col_of(m, 0, 0) + COL_GRID, real_col, COL);
    }
    col_saved = 0;
    models_swap(0);
    shell_swap(0);
}

/* The cave's own pieces, put in once (the user, 2026-11-07): the custom furniture "moon_slab" in the middle of the
   room and "moon_statue" two tiles north of it (the user's own pieces; their item IDs are per save, so looked up by
   folder). The floor of the 8x8 shell (idr_room_1W_8_e) is tiles x 4..11, y 5..12 of the room's 16x16 item layer
   (Bg/Data/idr_jmp.bin attr 0x0e; back wall row 4, doorway (12, 10..11)). A tile already taken: the nearest free
   one. Done once each (bits in cave.pad[0], saved with the cave), so moving or taking them away sticks. */
#define SEED_SLAB 1
#define SEED_STATUE 2
#define SEED_BACK2 4 /* the statue two tiles back (moved once if it was one) */
BLOB_FN(u32, custom_item_of, P<const char>); /* items.c */
u32 floor_at(int x, int y) {
    return get32(cave.layer[0] + 4 * (y * 16 + x));
}
void floor_set(int x, int y, u32 v) {
    put32(cave.layer[0] + 4 * (y * 16 + x), v);
}
int floor_free(int x, int y) {
    if (x < 4 || x > 11 || y < 5 || y > 12) {
        return 0;
    }
    return (floor_at(x, y) & 0xffff) == 0x7ffe;
}
int put_near(int x, int y, u32 id, int* px, int* py) { /* -> 1 put (at *px, *py) */
    for (int r = 0; r < 8; r++) {
        for (int dy = -r; dy <= r; dy++) {
            for (int dx = -r; dx <= r; dx++) {
                if ((dx < 0 ? -dx : dx) != r && (dy < 0 ? -dy : dy) != r) {
                    continue; /* the ring at distance r */
                }
                if (!floor_free(x + dx, y + dy)) {
                    continue;
                }
                floor_set(x + dx, y + dy, id & 0xffff);
                *px = x + dx;
                *py = y + dy;
                return 1;
            }
        }
    }
    return 0;
}
int find_item(u32 id, int* px, int* py) { /* -> 1: the first tile of the floor holding id */
    for (int y = 5; y <= 12; y++) {
        for (int x = 4; x <= 11; x++) {
            if ((floor_at(x, y) & 0x7fff) == (id & 0x7fff)) {
                *px = x;
                *py = y;
                return 1;
            }
        }
    }
    return 0;
}
void seed() {
    int sx = 7, sy = 9, qx, qy;
    u32 slab = custom_item_of(GS("moon_slab")), statue = custom_item_of(GS("moon_statue"));
    if (!(cave.pad[0] & SEED_SLAB)) {
        if (slab && put_near(7, 9, slab, &sx, &sy)) {
            cave.pad[0] |= SEED_SLAB;
        }
    } else if (slab) {
        find_item(slab, &sx, &sy);
    }
    if (!(cave.pad[0] & SEED_STATUE)) {
        if (statue && put_near(sx, sy - 2, statue, &qx, &qy)) {
            cave.pad[0] |= SEED_STATUE | SEED_BACK2;
        }
    } else if (!(cave.pad[0] & SEED_BACK2) && slab && statue) { /* placed one back by the first build: one more */
        int bx, by;
        if (find_item(slab, &bx, &by) && find_item(statue, &qx, &qy) && qx == bx && qy == by - 1 && floor_free(bx, by - 2)) {
            floor_set(bx, by - 2, floor_at(qx, qy));
            floor_set(qx, qy, 0x7ffe);
        }
        cave.pad[0] |= SEED_BACK2;
    }
}

void enter_at(P<const float> ret, s16 yaw) { /* in; the way out leads to ret, facing yaw */
    if (!SAVE_BUF) {
        cv_state = CV_OFF;
        return;
    }
    if (cave.magic != CAVE_MAGIC) {
        fresh();
    }
    cv_slot = local_index(4) & 3;
    if (!layer(0) || !layer(1)) {
        cv_state = CV_OFF;
        return;
    }
    seed();
    for (int i = 0; i < 3; i++) {
        cv_pos[i] = ret[i];
    }
    cv_rot[0] = cv_rot[2] = 0;
    cv_rot[1] = yaw;
    copy(real, bf(cv_slot), REC);
    put32(cave.rec + 0x2f2, CAVE_WALL); /* the fixed cave look */
    put32(cave.rec + 0x2f6, CAVE_FLOOR);
    cave.rec[0x1e] = 4; /* 8x8 */
    copy(bf(cv_slot), CAVE_REC, REC);
    for (int l = 0; l < 2; l++) {
        copy(real_layer(l), layer(l), LAYER);
        copy(layer(l), CAVE_LAYER(l), LAYER);
    }
    P<u8> m = map_of(cave_room() - 1);
    real_vsize = *P<u32>(m + MAP_VSIZE);
    u32 model = room_vsize(house_of(SAVE_BUF + HOUSE0, cv_slot), ROOM_INDEX) & 0xffff;
    *P<u16>(m + MAP_VSIZE) = static_cast<u16>(model); /* acre 0's model ID: the 8x8 shell */
    P<u8> col = col_of(m, 0, 0);
    if (col) {
        col += COL_GRID;
    }
    col_saved = 0;
    if (col && model == CAVE_SHELL_ID && cave_col()) {
        copy(real_col, col, COL);
        WriteBytes(col.a, cave_col(), COL);
        col_saved = 1;
    }
    shell_swap(model);
    models_swap(1);
    cv_state = CV_IN;
    if (!room_warp(cave_room(), 1, 1, 0)) { /* refused: undo */
        copy(bf(cv_slot), real, REC);
        for (int l = 0; l < 2; l++) {
            copy(layer(l), real_layer(l), LAYER);
        }
        *P<u32>(m + MAP_VSIZE) = real_vsize;
        if (col_saved) {
            copy(col, real_col, COL);
        }
        col_saved = 0;
        models_swap(0);
        shell_swap(0);
        cv_state = CV_OFF;
    }
}
PORT_VAR(int, cv_fall); /* entered by the waterfall (stones.c): out the same way */
#define cv_fall (v_cv_fall.get())
void enter(P<u8> pl) {
    cv_fall = 0;
    enter_at(P<const float>(pl + 0x14), 0);
}
/* The stepping stones' last hop (stones.c): straight in, back out on the bank (ret, facing away from the fall). */
int cave_from_fall(P<const float> ret, s16 yaw) {
    if (cv_state != CV_OFF || room_id() != 0 || NEXT_ROOM != 0xa5) {
        return 0;
    }
    cv_fall = 1;
    enter_at(ret, yaw);
    return cv_state == CV_IN;
}

/* ---- dark and damp: a water roar and drips while inside ----------------------------------------------
   Sounds start like the game's room ambiences (FUN_001d7f24): FUN_006b1d88(*0x94d080, &handle, id) starts one into a
   handle (the sound clears the handle itself when it ends, so a handle is never zeroed by hand), FUN_004c5110(sound,
   frames, s0 = volume) moves its volume (the rain does it this way), FUN_00136e58(sound, frames) stops it.
   Only sounds whose data is always loaded in a house play here: GROUP_STATIC (0) and GROUP_HOUSE (5). The town's own
   SE_ENV_WATERFALL is in GROUP_VILLAGE / ISLAND / DOWNTOWN / AUTOCAMP, not loaded in rooms. */
#define SND (P<void>(*P<P<void>>(0x94d080)))
#define snd_start FN(0x6b1d88, void, P<void>, P<u32>, u32)
#define snd_vol FN(0x4c5110, void, u32, int, float)
#define snd_stop FN(0x136e58, void, u32, int)
#define SE_WATERFALL 0x1000786   /* the town's waterfall: plays here (user-tested 2026-11-06) */
#define SE_LEAK_BUCKET 0x10008b7 /* leaky bucket furniture drips (user's pick) */
#define ROAR_VOL 0.55f           /* as auditioned: a muffled waterfall behind the wall */
#define DRIP_VOL 1.0f
PORT_VAR(u32, roar_h); /* (the sounds write their own handles: in the game's reach) */
PORT_VAR(u32, drip_h);
PORT_VAR(u32, amb_rng);
#define amb_rng (v_amb_rng.get())
PORT_VAR(int, amb_on);
#define amb_on (v_amb_on.get())
PORT_VAR(int, amb_t);
#define amb_t (v_amb_t.get())
PORT_VAR(int, drip_t);
#define drip_t (v_drip_t.get())
BLOB_VAR(u32, cave_roar_id); /* (the debug page can change it for this session) */
#define cave_roar_id (v_cave_roar_id.get())
/* Music (the user, 2026-11-07): their "Waterfall Room ost", quiet and looping under the roar and the drips. It is the
   game's stream STRM_SE_FUR_MNH_MEAT_IT (sound 0x10000e2: player 7, stereo, archive volume 40) with its file
   replaced (romfs Sound/stream/, the mod's tools/build_cave_music.py): the Italian voice of the Monster Hunter meat
   furniture, which the USA game never plays. Streams need no sound group, so it plays in a room. Stopped by
   something while inside: again 2 s later. */
#define MUSIC_ID 0x10000e2
const float music_vols[] = {0.25f, 0.35f, 0.5f, 0.7f, 1.0f};
PORT_VAR_INIT(int, music_v, 2); /* 0.5: about 5 dB under the quietest room music */
#define music_v (v_music_v.get())
PORT_VAR(u32, music_h);
PORT_VAR(int, music_t);
#define music_t (v_music_t.get())
u32 rnd() {
    amb_rng ^= amb_rng << 13;
    amb_rng ^= amb_rng >> 17;
    amb_rng ^= amb_rng << 5;
    return amb_rng;
}
u32 f2u(float f) { /* (u32)f as the 3DS does it: below 0 is 0, too big is the most */
    return !(f > 0.0f) ? 0u : f >= 4294967296.0f ? 0xffffffffu : static_cast<u32>(f);
}
void play(u32& h, u32 id, int fade, float vol) {
    if (!SND) {
        return;
    }
    snd_start(SND, GuestOf(&h), id);
    if (h) {
        snd_vol(h, 0, fade ? 0.0f : vol);
        if (fade) {
            snd_vol(h, fade, vol);
        }
    }
}
void amb_tick() {
    u32& roar = v_roar_h.get();
    u32& drip = v_drip_h.get();
    u32& music = v_music_h.get();
    int in = cv_state == CV_IN && room_id() == cave_room() && NEXT_ROOM == 0xa5;
    if (!in) {
        if (amb_on && roar) {
            snd_stop(roar, 30); /* leaving: fade out with the screen */
        }
        if (amb_on && drip) {
            snd_stop(drip, 30);
        }
        if (amb_on && music) {
            snd_stop(music, 30);
        }
        amb_on = 0;
        amb_t = 0;
        return;
    }
    if (!amb_rng) {
        amb_rng = 0x2545f491u ^ f2u(cv_pos[0]) ^ (f2u(cv_pos[2]) << 9);
    }
    if (!amb_on) { /* just arrived: let the room's own sounds set up */
        if (++amb_t < 20) {
            return;
        }
        play(roar, cave_roar_id, 90, ROAR_VOL);
        play(music, MUSIC_ID, 120, music_vols[music_v]); /* fades in over 2 s */
        amb_on = 1;
        drip_t = 60 + rnd() % 120;
        music_t = 0;
        return;
    }
    if (music) {
        music_t = 0;
    } else if (++music_t >= 120) {
        music_t = 0;
        play(music, MUSIC_ID, 120, music_vols[music_v]);
    }
    if (drip) {
        return; /* the drips still going (it clears its own handle) */
    }
    if (--drip_t <= 0) { /* then a pause of 1.5 - 6 s and again */
        play(drip, SE_LEAK_BUCKET, 0, DRIP_VOL);
        drip_t = 90 + rnd() % 270;
    }
}

/* Debug page: the music's volume, the next step (heard at once if it is playing) -> its percent. */
int cave_music_pct() {
    return static_cast<int>(music_vols[music_v] * 100.0f + 0.5f);
}
int cave_music_step() {
    music_v = (music_v + 1) % static_cast<int>(sizeof music_vols / sizeof music_vols[0]);
    if (v_music_h.get()) {
        snd_vol(v_music_h.get(), 20, music_vols[music_v]);
    }
    return cave_music_pct();
}

/* Debug page: hear candidates anywhere (loops toggle on / off). */
PORT_VAR(u32, aud_h);
PORT_VAR_INIT(int, aud_i, -1);
#define aud_i (v_aud_i.get())
int cave_audition(u32 id, int loop, int row) { /* -> 1 now playing, 0 stopped */
    u32& aud = v_aud_h.get();
    if (loop && aud_i == row && aud) {
        snd_stop(aud, 20);
        aud_i = -1;
        return 0;
    }
    if (aud && aud_i >= 0) {
        snd_stop(aud, 10);
    }
    play(aud, id, 0, loop ? ROAR_VOL : 1.0f);
    aud_i = loop ? row : -1;
    return 1;
}

void cave_tick(P<u8> pl) { /* local player, every frame (main.c) */
    amb_tick();
    if (cv_state == CV_REQ) {
        if (room_id() != 0 || NEXT_ROOM != 0xa5) {
            cv_state = CV_OFF;
            return;
        }
        if (pl[0x1a9] != 6) { /* idle, the menu box gone */
            cv_wait = 0;
            return;
        }
        if (++cv_wait >= 20) {
            enter(pl);
        }
        return;
    }
    if (cv_state == CV_IN && room_id() != cave_room() && NEXT_ROOM == 0xa5) { /* out: the cave goes home */
        if (!SAVE_BUF) {
            cv_state = CV_OFF;
            return;
        }
        take_out(1);
        cv_state = CV_OFF;
    }
}

/* The house-room buttons on the touch screen belong to BsMenuRoomLightSwitch (*0x950020; layouts in
   Layout/room/room.arc): the light switch (pane +0x478, N_swich_00), the secret storage (button 0, under +0x47c) and
   the furniture grid (button 1, under +0x480). The cave only clears the light switch + storage slot (slot 124, at
   0x327430 where both paths meet: the mod's cave_sw_stub); the storage button is tested on its OWN root pane
   (+0x5d8): hidden too. Panes are made again with each new panel (every menu close), so this runs every time.
   Research: the mod project's work/findings/cave_buttons.md */
int c_cave_switch(P<u8> panel) { /* -> 1: no light switch / storage (made while the room change may still be going:
                                    room byte = old room) */
    if (!(cv_state == CV_IN && (room_id() == cave_room() || NEXT_ROOM == cave_room()))) {
        return 0;
    }
    P<u8> storage = *P<P<u8>>(panel + 0x5d8);
    if (storage) {
        storage[0xb7] &= ~1;
    }
    return 1;
}

/* FUN_005b5b78 entry (slot 123): every room change with a place to arrive at. */
int c_room_go(P<void> mgr, int room, P<float> pos, P<s16> rot, u32 p5, u32 p6, u32 p7, u32 p8, u32 p9) {
    if (cv_state == CV_IN && room_id() == cave_room() && room != cave_room()) {
        if (cv_fall) {
            stones_arriving(); /* back out through the waterfall */
        }
        /* arrive idle (state 6), as the door-to-town exit in FUN_005b6378 (*0x881b48 = 6) */
        return orig_room_go(mgr, 0, GuestOf(&cv_pos[0]), GuestOf(&cv_rot[0]), 6, 0, 0, 1, 1);
    }
    return orig_room_go(mgr, room, pos, rot, p5, p6, p7, p8, p9);
}

} // namespace

bool InstallCave() {
    if (const u8* col = cave_col()) { /* read now: a missing file shows in the log at start, not in the cave */
        u32 sum = 0;
        for (u32 i = 0; i < COL; i++) {
            sum = sum * 31 + col[i];
        }
        LOG_INFO(Core_ARM11, "cave: the 8x8 room's walk collision read from the game's data (sum {:08X})", sum);
    }
    return InstallFile("cave", {{"cave_load", ENTRY(cave_load)},
                                {"cave_save", ENTRY(cave_save)},
                                {"cave_stage", ENTRY(cave_stage)},
                                {"cave_request", ENTRY(cave_request)},
                                {"cave_from_fall", ENTRY(cave_from_fall)},
                                {"cave_music_pct", ENTRY(cave_music_pct)},
                                {"cave_music_step", ENTRY(cave_music_step)},
                                {"cave_audition", ENTRY(cave_audition)},
                                {"cave_tick", ENTRY(cave_tick)},
                                {"c_cave_switch", ENTRY(c_cave_switch)},
                                {"c_room_go", ENTRY(c_room_go)}});
}

} // namespace Native::Port
