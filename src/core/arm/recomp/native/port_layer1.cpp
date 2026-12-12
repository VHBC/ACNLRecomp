// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The mod's blob/layer1.c, ported (port.h).

   Items on top of displayed furniture in the town: a second item layer for the town map, kept in the save,
   a town-sized occupancy grid for it, placing on top, pickup rules and facing.
   Research: the mod project's work/findings/town_layer1_storage.md, town_layer1_interaction.md. */

#include <chrono>
#include "core/arm/recomp/native/port_game.h"

namespace Native::Port {

namespace {

BLOB_FN(int, sell_is, u32); /* blob/sellbox.c */

#define SAVE (*P<P<u8>>(0x95BF74))
#define TOWN_L0 (SAVE + 0x534D8) /* acre 0, layer 0 (file offset == buffer offset) */
#define SIDE_OFF 0x5CD00         /* 2 KB of save the game never uses (grass-wear rows 104..119) */
#define EMPTY 0x00007FFEu
#define SLOTS (P<P<u8>>(FTR_SLOTS)) /* furniture actor slots (moved from 0x9c7a14: ftr_limit.cpp) */
#define MAILBOX 0x944e00           /* +0x40 PLACE_MODE (Display chosen) */
#define L1_MAGIC 0x42543131u       /* "11TB" */

struct L1Hdr {
    u32 magic, stamp;
    u16 count, ver;
    u32 pad;
};
struct L1Ent {
    u8 x, y;
    u16 rsv;
    u32 item;
};
static_assert(sizeof(L1Hdr) == 16 && sizeof(L1Ent) == 8);
#define L1_MAX ((2048 - sizeof(L1Hdr)) / sizeof(L1Ent))

/* the layer-1 item words for the 20 town acres, and the layer-1 occupancy (furniture slot index or 0xff): the mod's
   own (the game reads the first through the acres; the mod's start-up fills both) */
BLOB_VAR(u32[20][256], L1MAP);
#define L1MAP (v_L1MAP.get())
BLOB_VAR(u8[64 * 80], L1GRID);
#define L1GRID (v_L1GRID.get())
PORT_VAR(u32, g_stamp);
#define g_stamp (v_g_stamp.get())
PORT_VAR(u32, g_seq);
#define g_seq (v_g_seq.get())
PORT_VAR(u32, g_ready);
#define g_ready (v_g_ready.get())
PORT_VAR(u32, g_town);
#define g_town (v_g_town.get())
BLOB_FN(u32, town_key); /* items.c */

/* (port_game.h: room_flag, room_id) */
int village_() {
    return room_flag(0x20, room_id());
}

/* ---- the layer-1 map buffers and their copy in the save ---------------------------------------- */
P<L1Hdr> side() {
    return SAVE ? P<L1Hdr>(SAVE + SIDE_OFF) : P<L1Hdr>();
}
void l1_clear() {
    for (int a = 0; a < 20; a++) {
        for (int t = 0; t < 256; t++) {
            L1MAP[a][t] = EMPTY;
        }
    }
}
void l1_unpack() {
    P<L1Hdr> h = side();
    l1_clear();
    g_stamp = 0xFFFFFFFFu;
    g_town = town_key();
    if (!h || h->magic != L1_MAGIC || h->count > L1_MAX) {
        return;
    }
    P<L1Ent> e = P<L1Ent>(h + 1);
    const unsigned count = h->count;
    for (unsigned i = 0; i < count; i++) {
        const L1Ent ent = e[i].get();
        unsigned x = ent.x - 16u, y = ent.y - 16u;
        if (x < 80 && y < 64) {
            L1MAP[(y >> 4) * 5 + (x >> 4)][(y & 15) * 16 + (x & 15)] = ent.item;
        }
    }
    g_stamp = h->stamp;
}
u32 tick_low() { /* (the C code's svcGetSystemTick: only for a stamp unlike any other boot's) */
    return static_cast<u32>(std::chrono::steady_clock::now().time_since_epoch().count());
}
/* Write the layer-1 words into the save copy if they changed (called every half second in the town). */
void l1_pack() {
    P<L1Hdr> h = side();
    if (!h || !g_ready) {
        return;
    }
    static L1Ent tmp[L1_MAX]; /* (only here: never handed to the game) */
    unsigned n = 0;
    for (int a = 0; a < 20; a++) {
        for (int t = 0; t < 256; t++) {
            u32 v = L1MAP[a][t];
            if ((v & 0x7FFF) == 0x7FFE || n >= L1_MAX) {
                continue;
            }
            tmp[n].x = static_cast<u8>((a % 5) * 16 + 16 + (t & 15));
            tmp[n].y = static_cast<u8>((a / 5) * 16 + 16 + (t >> 4));
            tmp[n].rsv = 0;
            tmp[n].item = v;
            n++;
        }
    }
    if (n == 0 && h->magic != L1_MAGIC) {
        return; /* never used: leave the stock zeros alone */
    }
    P<L1Ent> e = P<L1Ent>(h + 1);
    int same = h->magic == L1_MAGIC && h->count == n;
    for (unsigned i = 0; same && i < n; i++) {
        const L1Ent ent = e[i].get();
        if (ent.x != tmp[i].x || ent.y != tmp[i].y || ent.item != tmp[i].item) {
            same = 0;
        }
    }
    if (same) {
        return;
    }
    for (unsigned i = 0; i < L1_MAX; i++) {
        if (i < n) {
            e[i] = tmp[i];
        } else {
            e[i] = L1Ent{0, 0, 0, 0};
        }
    }
    h->magic = L1_MAGIC;
    h->ver = 1;
    h->count = static_cast<u16>(n);
    h->pad = 0;
    h->stamp = g_stamp = ((tick_low() ^ (++g_seq << 20)) << 1) | 1; /* unlike any other boot's */
}
/* FUN_005ca688(src, size, offset) copies a part of the save into the staging copy every write is made from:
   the table tops go into the save first (not only every half second: a lamp taken off a table and saved at once
   would come back on the table and in the pockets). */
BLOB_FN(int, orig_save_stage, P<void>, u32, u32); /* start.S */
BLOB_FN(void, dpage_stage, int);                  /* dpages.c: the save holds the player's own designs */
BLOB_FN(void, cave_stage, int);                   /* cave.c: ... and the real basement */
int c_save_stage(P<void> src, u32 size, u32 off) {
    l1_pack();
    dpage_stage(1);
    cave_stage(1);
    int r = orig_save_stage(src, size, off);
    cave_stage(0);
    dpage_stage(0);
    return r;
}
/* A save was loaded: the layer in RAM is the old one until the town map is built again (not packed till then). */
void l1_forget() {
    g_ready = 0;
}

/* Replaces the acre setup call (0x57bc20: acre->layer0, acre->layer1) at the three town-map builders. */
void l1_link(P<u32> acre, P<u32> l0, P<u32> l1) {
    acre[1] = l0.a;
    acre[2] = l1.a;
    if (!SAVE) {
        return;
    }
    int off = static_cast<int>(l0.a - TOWN_L0.a);
    if (off < 0 || (off & 0x3FF) || (off >> 10) >= 20) {
        return;
    }
    if (off == 0) { /* once per build: is the save copy someone else's? */
        P<L1Hdr> h = side();
        u32 s = (h->magic == L1_MAGIC) ? static_cast<u32>(h->stamp) : 0xFFFFFFFFu;
        if (s != g_stamp || !g_ready || town_key() != g_town) {
            l1_unpack(); /* another save's: its own tops */
        }
        g_ready = 1;
    }
    acre[2] = GuestOf(&L1MAP[off >> 10][0]).a;
}

/* ---- layer-1 occupancy grid for the town (the stock one is 16x16) ------------------------------- */
int l1_idx(int x, int y) {
    unsigned c = x - 16, r = y - 16;
    return (c < 80 && r < 64) ? static_cast<int>(r * 80 + c) : -1;
}
int slot_of(P<void> a) {
    for (int i = 0; i < static_cast<int>(FTR_SLOT_MAX); i++) {
        if (P<void>(SLOTS[i].get()) == a) {
            return i;
        }
    }
    return -1;
}
void l1_reset() {
    for (int i = 0; i < 64 * 80; i++) {
        L1GRID[i] = 0xff;
    }
}
int c_l1_get(P<void> grid, int x, int y, u32 layer) {
    int i = l1_idx(x, y);
    if (i < 0 || L1GRID[i] == 0xff) {
        return -1;
    }
    P<u8> a = SLOTS[L1GRID[i]];
    if (!a || a[0x7b4] != 1) { /* stale cell */
        L1GRID[i] = 0xff;
        return -1;
    }
    return L1GRID[i];
}
int c_l1_set(P<void> grid, P<void> a, int x, int y, u32 layer) {
    int i = l1_idx(x, y), s = slot_of(a);
    if (i < 0 || s < 0) {
        return 0;
    }
    L1GRID[i] = static_cast<u8>(s);
    return 1;
}
int c_l1_clr(P<void> grid, P<void> a, int x, int y, u32 layer) {
    int i = l1_idx(x, y);
    if (i < 0) {
        return 0;
    }
    L1GRID[i] = 0xff;
    return 1;
}

/* -> 1 when tile (x, y) has an item on top in the map but no actor for it (a move would wipe it) */
int l1_orphan(int x, int y) {
    unsigned c = x - 16u, r = y - 16u;
    if (!g_ready || c >= 80 || r >= 64) {
        return 0;
    }
    u32 v = L1MAP[(r >> 4) * 5 + (c >> 4)][(r & 15) * 16 + (c & 15)] & 0x7fff;
    if (v == 0x7ffe || v == 0x7ffc) {
        return 0; /* empty; a stray filler may be wiped */
    }
    return c_l1_get(0, x, y, 1) < 0;
}

/* ---- placing on top: the pocket menu's "place" goes the indoor way when a table top is free ---- */
#define place_find FN(0x691754, int, P<void>, P<void>, int) /* (out placement, Item*, 1) -> 0 = ok */
#define spawn_place FN(0x6904b4, int, P<void>)
BLOB_FN(int, place_mode_fresh); /* outdoor.c */
int c_place_gate(int mask, int room, P<u16> item) {
    int r = room_flag(mask, room); /* stock: flag 8 (indoor) */
    if (r || !village_() || !place_mode_fresh() || FN(0x2fc900, int)()) {
        return r;
    }
    Local<u16[2]> it;
    it[0] = static_cast<u16>(item[0] & 0x7fff);
    it[1] = 0;
    if (!FN(0x30b654, int, P<void>)(it)) {
        return 0; /* only what can be placed in a room */
    }
    Local<u8[12]> out;
    if (place_find(out, item, 1) != 0 || out[7] != 1) {
        return 0; /* not onto a table: the usual Display */
    }
    U32(MAILBOX + 0x40) = 0; /* Display handled here */
    return 1;                /* -> the indoor place path */
}
int c_place_spawn(P<u16> pl) {
    if (village_()) {
        pl[0] |= 0x8000; /* PLACED_MARK, like every displayed piece */
    }
    return spawn_place(pl);
}

/* ---- facing of an item on top: its table's facing plus its own ----------------------------------- */
int c_yaw(P<u8> a) {
    s16 yaw = *P<s16>(a + 0x2e);
    s16 ps = *P<s16>(a + 0x60c);
    if (a[0x7b4] == 1 && ps >= 0 && ps < static_cast<int>(FTR_SLOT_MAX) && SLOTS[ps]) {
        yaw = static_cast<s16>(*P<s16>(P<u8>(SLOTS[ps]) + 0x2e) + *P<s16>(a + 0x60e));
    }
    return yaw;
}

/* ---- pickup (replaces the outdoor pickup call at 0x67824c) -------------------------------------- */
#define outdoor_pick FN(0x660a4c, int, P<void>, int, int, int, int, int)
#define ftr_in_front FN(0x691210, int, P<void>, int)
#define ftr_slots FN(0x4ea048, P<void>)
#define ftr_actor_at FN(0x4e958c, P<u8>, P<void>, int)
#define ftr_index_of FN(0x7455cc, int, P<void>, P<void>)
#define front_point FN(0x7635c4, void, P<void>, P<void>)
#define world_tile FN(0x3171b4, void, P<int>, P<int>, P<void>)
#define grid_get FN(0x4e0cb0, P<void>)
#define grid_actor FN(0x4e9a28, P<u8>, P<void>, int, int, int)
#define base_has_top FN(0x750ed0, int, P<void>)
#define variant_norm FN(0x6ba62c, void, P<void>)
#define save_by_index FN(0x2fe8a8, P<u8>, int)
#define pocket_free FN(0x7241b0, int, P<void>)
#define item_pockets FN(0x769840, int, P<void>)
#define set_state FN(0x64d0b8, int, P<void>, int, int, int)
BLOB_FN(int, ftr_on_map, P<u8>); /* outdoor.c */
int c_pick(P<u8> pl, int a1, int a2, int a3, int s0, int query) {
    P<u8> rec = pl + 0xba4, a;
    int idx = ftr_in_front(rec, 0);
    if (idx >= 0) {
        a = ftr_actor_at(ftr_slots(), idx);
    }
    if (!a) {
        Local<float[3]> v;
        Local<int[2]> t;
        front_point(pl, v);
        world_tile(t.ptr(), t.ptr() + 1, v);
        const int tx = t[0], ty = t[1];
        P<void> g = grid_get();
        a = grid_actor(g, tx, ty, 1); /* something on top first */
        if (!a) {
            a = grid_actor(g, tx, ty, 0);
        }
    }
    if (!a || a[0x5ec] == 3 || !(*P<u16>(a + 0x5e4) & 0x8000)) {
        return outdoor_pick(pl, -1, -1, 0, 0, query);
    }
    if (sell_is(*P<u16>(a + 0x5e4))) {
        return 0; /* the sell box stays by Re-Tail */
    }
    if (a[0x5f8] != 2) {
        return 0; /* busy */
    }
    if (FN(0x2fc900, int)()) {
        return 0; /* others in the session: not synced, so not here */
    }
    if (!ftr_on_map(a)) { /* built over: only the actor */
        if (!query) {
            FN(0x5204b0, void, P<void>)(a);
        }
        return 0;
    }
    int layer = a[0x7b4];
    if (layer == 0 && base_has_top(a)) {
        return 0; /* take what is on it first, as indoors */
    }
    if (query) {
        return 1;
    }
    for (int i = 0; i < 3; i++) {
        (P<u32>(rec))[i] = *P<u32>(a + 0x554 + 0x10 * i);
    }
    u32 item = *P<u32>(a + 0x5e4) & ~0x8000u;
    *P<u32>(rec + 0xc) = item;
    *P<u32>(rec + 0x10) = item;
    *P<u32>(rec + 0x14) = layer ? 0 : 0x41a00000; /* 0.0 / 20.0 */
    rec[0x18] = static_cast<u8>(layer);
    rec[0x19] = static_cast<u8>(layer);
    variant_norm(rec + 0x10);
    int index = ftr_index_of(ftr_slots(), a);
    if (index < 0) {
        return 0;
    }
    *P<s32>(pl + 0xba0) = index;
    P<u8> p = save_by_index(pl[0x1ac]);
    if (p && pocket_free(p + 0x6bd0) < 0 && item_pockets(rec + 0x10)) {
        sys_msg(pl, 0x18, 0, rec); /* pockets full */
        return 1;
    }
    return set_state(pl, 0x43, 0, 0);
}

/* ---- initial on/off state of a piece spawned from the town map ------------------------------------
   Indoors it comes from the room's saved on/off bitmap; the town has none, so the lookup answered "off":
   lamps came back unlit, gyroids switched off, hats on their stands and clothes on mannequins invisible
   (those are only drawn while "on"). In the town use the item's default, as Display does. */
BLOB_VAR(P<u8>, onoff_actor); /* (written by the mod's stub in start.S just before) */
#define onoff_actor (v_onoff_actor.get())
#define onoff_stock FN(0x582b1c, int, int, int, int, int)
#define item_record FN(0x5361a8, P<u8>, P<void>)
int c_onoff(int x, int y, int layer, int room) {
    if (!village_() || !onoff_actor) {
        return onoff_stock(x, y, layer, room);
    }
    P<u8> rec = item_record(onoff_actor + 0x5e4);
    return rec ? !(rec[0x1d] & 1) : 0;
}

/* ---- gyroid songs in the town ----------------------------------------------------------------------
   A gyroid's dance follows its song, and the songs (sound group 0x6000006: wave archive plus one sequence
   per gyroid, about 1 MB) are only loaded for house rooms. Once per town visit: make a sound slot for it
   (slot 3, from the stage's sound heap if it has room, else StageHeap) and load the group; when it is in,
   restart the gyroids that gave up waiting for their song. */
#define SDM (P<u8>(*P<P<u8>>(0x94cd20)))
#define SLOTH(s) (*P<P<void>>(SDM + 0x14 + 4 * (s)))
#define FTRMGR (*P<u32>(0x94f310))
enum { GY_SLOT = 3, GY_SIZE = 0x108000, GY_SIZE_BIG = 0x1F0000 };
/* Groups loaded into slot 3, one after another: gyroid songs (0x6000006), then the house main group
   (0x6000005), which holds the instruments for furniture slide/rotate sounds and a few other furniture
   sounds (work/findings/move_sounds.md). The second only if the big slot could be made. */
const u32 gy_groups[2] = {0x6000006, 0x6000005};
PORT_VAR(int, gy_group);
#define gy_group (v_gy_group.get())
PORT_VAR(int, gy_ngroups);
#define gy_ngroups (v_gy_ngroups.get())
PORT_VAR(u32, gy_mgr);
#define gy_mgr (v_gy_mgr.get())
PORT_VAR(int, gy_step);
#define gy_step (v_gy_step.get())
PORT_VAR(int, gy_timer);
#define gy_timer (v_gy_timer.get())
u32 vt(P<void> obj, u32 off) { /* an object's virtual function */
    return U32(U32(obj) + off);
}
int heap_room(P<void> h) {
    return h ? FN(vt(h, 0x40), int, P<void>, int)(h, 0x20) : 0;
}
#define SLOT_STATE(s) (*P<u8>(SDM + 0x2c + (s) * 0x18 + 0xc))
#define SLOT_ID(s) (*P<u32>(SDM + 0x2c + (s) * 0x18 + 0x14))
void gyroid_tick() {
    if (!SDM || !FTRMGR) {
        return;
    }
    if (gy_mgr != FTRMGR) { /* a new visit to the town */
        gy_mgr = FTRMGR;
        gy_step = 0;
        gy_timer = 0;
    }
    switch (gy_step) {
    case 0: /* let the scene's own sound set-up and clean-up finish first */
        if (++gy_timer < 90) {
            break;
        }
        if (!SLOTH(GY_SLOT)) { /* the game deletes slots 2..4 when a scene ends: make it anew */
            P<void> par = *P<P<void>>(0x952c98); /* SoundExtStageHeap */
            u32 size = GY_SIZE_BIG;
            if (heap_room(par) < static_cast<int>(size) + 0x40) {
                par = *P<P<void>>(0x952c3c); /* StageHeap */
            }
            if (heap_room(par) < static_cast<int>(size) + 0x40) {
                size = GY_SIZE; /* gyroids only */
            }
            if (heap_room(par) < static_cast<int>(size) + 0x40) {
                gy_step = 9;
                break;
            }
            P<void> h = FN(0x2fd108, P<void>, u32, P<void>, u32)(0x30, par, 0x20);
            SLOTH(GY_SLOT) = FN(0x12c048, P<void>, P<void>, u32, P<void>)(h, size, par);
            if (!SLOTH(GY_SLOT)) {
                gy_step = 9;
                break;
            }
            SLOT_STATE(GY_SLOT) = 0; /* a request record left from a heap that no longer exists */
            gy_ngroups = (size == GY_SIZE_BIG) ? 2 : 1;
        } else if (!gy_ngroups) {
            gy_ngroups = 1;
        }
        gy_group = 0;
        gy_step = 1;
        gy_timer = 0;
        break;
    case 1: /* request the next group (one request at a time per slot) */
        if (!FN(0x71d2e4, int, P<void>, int)(SDM, GY_SLOT)) {
            FN(0x2bc94c, int, P<void>, u32, int)(SDM, gy_groups[gy_group], GY_SLOT);
            gy_step = 2;
            gy_timer = 0;
        }
        break;
    case 2: /* wait until it is in, then the next one */
        if (!SLOTH(GY_SLOT)) {
            gy_step = 0;
            break;
        }
        if (SLOT_STATE(GY_SLOT) == 3 && SLOT_ID(GY_SLOT) == gy_groups[gy_group]) {
            if (++gy_group < gy_ngroups) {
                gy_step = 1;
            } else {
                gy_step = 3;
            }
            gy_timer = 0;
        } else if (SLOT_STATE(GY_SLOT) == 4 || ++gy_timer > 900) {
            gy_step = gy_group ? 3 : 9; /* the house group failed: keep the gyroid songs */
        }
        break;
    case 3: /* twice a second: restart gyroids still waiting for their song */
        if (!SLOTH(GY_SLOT)) {
            gy_step = 0;
            gy_timer = 0;
            break;
        }
        if (++gy_timer < 30) {
            break;
        }
        gy_timer = 0;
        for (int i = 0; i < static_cast<int>(FTR_SLOT_MAX); i++) {
            P<u8> a = SLOTS[i];
            if (a && *P<u16>(a + 0xc) == 0xCB && a[0x5f8] == 2 && a[0x834] == 1 && *P<s16>(a + 0x858) < 0 &&
                *P<u32>(a + 0x300)) {
                FN(vt(a, 0x98), int, P<void>, int, int, int)(a, 1, -1, -1);
            }
        }
        break;
    }
}

/* ---- wardrobes and dressers in the town ------------------------------------------------------------
   A press on storage furniture starts the player's "check object" mode 2, which sends events 3 and 4 to the
   chest and waits for it. The chest (ModuleFtr) ignores event 4 outside houses, so the player waited
   forever. Answer it here: put the chest on its open path (as its own handler does), and take the town map
   down so the closet menu the chest requests can appear; bring the map back when the closet closes.
   Research: work/findings/outdoor_wardrobe.md */
#define G_TABCMD 0x94fd14 /* tab bar command (0 out, 1 in, 2 in + map) */
#define G_PANEL 0x94fd15  /* town map (0 take down, 1 create) */
#define chest_release FN(0x52c790, int, P<void>)
#define mode_active_ FN(0x3170f8, int, int, int)
#define menu_can_open_ FN(0x6d1d40, int)
enum { W_IDLE, W_WAIT_MENU, W_MENU };
struct Ward {
    s32 state, timer;
};
PORT_VAR(Ward, ward);
#define ward (v_ward.get())
void bottom_down();
void bottom_up();
BLOB_FN(void, sell_begin, P<u8>); /* blob/sellbox.c */
/* Lets the check go without a word to the bottom screen, for a chest that opens nothing of its own. BsMenuMgr
   (FUN_006d4190) steps mgr +0x42 while mode 2 waits with +0x1a other than 2: 0 to 1 and 2, then 3 and 0 when it
   stops. BsMenuMain hides tabs and map at 1 and brings them back at 3. There is no step out of 1, so a chest released
   here, +0x1a = 1 for the one frame the wait stage then lasts, left it at 1: tabs and map gone and the save menu
   refused until the next check, one frame again, walked it on. +0x1a = 2 is the same to the wait (FUN_0018973c),
   and the end (FUN_00189648) only skips event 0xe, for a chest that was open, and this call. */
void chest_done() {
    P<u8> mode = *P<P<u8>>(0x9516a0 + 0xc);
    if (mode) {
        mode[0x1a] = 2;
    }
    FN(0x52d0dc, void)();
}
void c_chest_event(P<u8> actor, int ev) {
    if (ev != 4 || !actor || *P<u16>(actor + 0xc) != 0xC7 || !village_()) {
        return;
    }
    if (actor[0x835] != 0) {
        return; /* the chest reacted itself */
    }
    P<u8> mgr = P<u8>(U32(0x94fd3c));
    int busy = FN(vt(actor, 0xf0), int, P<void>)(actor);
    if (busy || !mgr || !menu_can_open_() || ward.state != W_IDLE) {
        chest_release(actor);
        return;
    }
    if (sell_is(*P<u16>(actor + 0x5e4))) { /* the sell box has its own screen */
        chest_done();
        sell_begin(actor);
        return;
    }
    actor[0x835] = 1; /* the chest's open path */
    bottom_down();    /* tabs out, map down (as BsMenuMain) */
    ward.state = W_WAIT_MENU;
    ward.timer = 0;
}
/* The bottom screen's tabs and town map: taken down (as BsMenuMain does for a menu) and brought back. */
void bottom_down() {
    P<u8> mgr = P<u8>(U32(0x94fd3c));
    U8(G_TABCMD) = 0; /* tabs out, map down */
    if (mgr && U32(mgr + 0x1e4)) {
        U8(G_PANEL) = 0;
    } else {
        U32(0x94fd58) = (U32(0x94fd58) & ~2u) | 4;
    }
}
void bottom_up() {
    P<u8> mgr = P<u8>(U32(0x94fd3c)), tab = mgr ? P<u8>(U32(mgr + 0x1e0)) : P<u8>();
    if (mgr && U32(mgr + 0x1e4) == 0) { /* map and tabs back */
        U8(G_PANEL) = 1;
        U8(G_TABCMD) = 2;
    } else if (tab && U32(tab + 0x20) == 0x6d5128) {
        U8(G_TABCMD) = 1;
    }
}
void wardrobe_restore() {
    bottom_up();
    ward.state = W_IDLE;
}
void wardrobe_tick() {
    switch (ward.state) {
    case W_WAIT_MENU:
        if (U8(0x94fd0c + 2) == 3 || U32(0x98c500)) { /* closet spawned */
            ward.state = W_MENU;
            break;
        }
        if (!mode_active_(2, 0) || ++ward.timer > 600) {
            if (U8(0x94fd0c + 2) == 2) {
                U8(0x94fd0c + 2) = 1; /* cancel a request that never spawned */
            }
            wardrobe_restore();
        }
        break;
    case W_MENU:
        if (menu_can_open_()) {
            wardrobe_restore(); /* closet closed */
        }
        break;
    }
}

} // namespace

bool InstallLayer1() {
    return InstallFile("layer1", {{"village", ENTRY(village_)},
                                  {"l1_pack", ENTRY(l1_pack)},
                                  {"c_save_stage", ENTRY(c_save_stage)},
                                  {"l1_forget", ENTRY(l1_forget)},
                                  {"l1_link", ENTRY(l1_link)},
                                  {"l1_orphan", ENTRY(l1_orphan)},
                                  {"l1_reset", ENTRY(l1_reset)},
                                  {"c_l1_get", ENTRY(c_l1_get)},
                                  {"c_l1_set", ENTRY(c_l1_set)},
                                  {"c_l1_clr", ENTRY(c_l1_clr)},
                                  {"c_place_gate", ENTRY(c_place_gate)},
                                  {"c_place_spawn", ENTRY(c_place_spawn)},
                                  {"c_yaw", ENTRY(c_yaw)},
                                  {"c_pick", ENTRY(c_pick)},
                                  {"c_onoff", ENTRY(c_onoff)},
                                  {"gyroid_tick", ENTRY(gyroid_tick)},
                                  {"c_chest_event", ENTRY(c_chest_event)},
                                  {"bottom_down", ENTRY(bottom_down)},
                                  {"bottom_up", ENTRY(bottom_up)},
                                  {"wardrobe_tick", ENTRY(wardrobe_tick)}});
}

} // namespace Native::Port
