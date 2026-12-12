// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The mod's blob/wear.c, ported (port.h).

   "Wear this" (Interactions, friendship 200+): the player gives the villager a top from the pockets, and it changes
   into it on the spot and keeps wearing it.

   Picking: the stock single-item picker (FUN_006d3240, menu 9 "Give what?"), opened through the tab bar as the sell
   box does (blob/sellbox.c): open_giver(WEAR_TARGET) stops the player and takes the tabs down, c_tab_req calls
   wear_request. Everything but tops (Item.bin kind 6, custom tops included) is greyed out. Confirm leaves 1 in
   0x94fd2b and the pocket in 0x94fd25. Wearing: the villager's own clothes change, action 0x11 through the wrapper
   the talk events use (FUN_006ea7ac), at the hold's priority, so the villager stays held the whole time (talks are
   refused while it is held: interaction_rules.md). The action puts the top on the model at frame 12 and the model
   loads the texture itself; the save slot's clothes (+0x249a) make it stay. The top leaves the pockets only once
   the villager has taken it. Findings: the mod project's work/findings/pick_one_item.md, villager_wear.md. */

#include "common/logging/log.h"
#include "core/arm/recomp/native/port_game.h"

namespace Native::Port {

namespace {

#define pocket_item FN(0x724424, P<u32>, P<u8>, int, int)
#define pocket_set FN(0x2bf9cc, void, P<u8>, int, P<const u32>, int, int)
#define player_block FN(0x2fb94c, P<u8>)
#define item_valid FN(0x2fcb10, int, P<const u32>)
#define item_kind FN(0x2fcb34, int, P<const u32>)
#define grey_mask FN(0x6d1f78, u32, P<void>)
#define open_one FN(0x6d3240, void, u32, u32, u32)
#define menu_free FN(0x6d1d40, int)
#define npc_wear_req FN(0x6ea7ac, int, P<void>, int, P<const void>)
#define npc_idle FN(0x6e9c2c, int, P<void>, int, float)
#define friend_add FN(0x112f9c | 1, void, P<void>, int, P<void>, int)
#define player_go FN(0x52c698, void) /* ends the tab bar's stop (mode 7) */
#define POCKETS 0x6bd0
#define EMPTY 0x7ffe
#define TOPS 6
#define GIVE_MENU 9 /* "Give what?" */
#define MENU_NOW (*P<u32>(0x98c500))
#define MENU_STATE (*P<u8>(0x94fd0c + 2))
#define CHOSEN (*P<u8>(0x94fd2b)) /* 2 while up, 1 confirmed */
#define PICKED (*P<u8>(0x94fd25)) /* the pocket, 0xff none */
#define TAB_IDLE 0x6d5430
#define HOLD_PRIO 2
BLOB_FN(int, wear_tab_open, P<u8>);            /* blob/main.c */
BLOB_FN(void, hold_release);                   /* blob/kiss.c */
BLOB_FN(int, friendship_of, P<u8>);
BLOB_FN(void, hang_start, P<u8>, P<u8>, int);  /* blob/main.c: a talk of ours (kiss.c HG_GIVE_*) */
enum { TALK_THANKS = 5, TALK_NONE = 6 };

enum { W_IDLE, W_OPEN, W_TAB, W_MENU, W_BACK, W_WEAR, W_DONE };
PORT_VAR(int, state);
#define state (v_state.get())
PORT_VAR(int, wait);
#define wait (v_wait.get())
PORT_VAR(int, seen);
#define seen (v_seen.get())
PORT_VAR(int, pick);
#define pick (v_pick.get())
PORT_VAR(int, room);
#define room (v_room.get())
PORT_VAR(P<u8>, w_npc);
#define w_npc (v_w_npc.get())
PORT_VAR(P<u8>, w_vil);
#define w_vil (v_w_vil.get())

u32 wear_filter(P<const u32> item, int lock) { /* 0: can be picked */
    return lock || !item_valid(item) || item_kind(item) != TOPS;
}
int alive() {
    return w_npc && room == room_id() && *P<P<u8>>(w_npc + 0x1028) == w_vil;
}
u32 tab_state() {
    P<u8> mgr = *P<P<u8>>(0x94fd3c), tab = mgr ? P<u8>(*P<P<u8>>(mgr + 0x1e0)) : P<u8>();
    return tab ? static_cast<u32>(*P<u32>(tab + 0x20)) : 0;
}
void stop() {
    hold_release();
    state = W_IDLE;
    w_npc = w_vil = 0;
}
void say(int talk) { /* its reaction; the talk lets it go */
    P<u8> npc = w_npc, vil = w_vil;
    state = W_IDLE;
    w_npc = w_vil = 0;
    hang_start(npc, vil, talk);
}

int wear_has_tops() { /* anything in the pockets it could wear */
    P<u8> block = player_block();
    if (!block) {
        return 0;
    }
    for (int i = 0; i < 16; i++) {
        if (!wear_filter(pocket_item(block + POCKETS, i, 0), block[POCKETS + 0x40 + i])) {
            return 1;
        }
    }
    return 0;
}
void wear_begin(P<u8> npc, P<u8> vil) { /* the villager is held (talk_button_tick) */
    w_npc = npc;
    w_vil = vil;
    room = room_id();
    state = W_OPEN;
    wait = 0;
}
int wear_request() { /* c_tab_req: the bottom screen is ours */
    CHOSEN = 0;
    open_one(grey_mask(CB("wear_filter")), GIVE_MENU, *P<u32>(0x94fd7c));
    if (MENU_STATE != 2) {
        return 0;
    }
    state = W_MENU;
    seen = 0;
    wait = 0;
    return 1;
}
void put_on() { /* the player is free again: the villager takes it */
    P<u8> block = player_block();
    if (!block || pick < 0 || !alive()) {
        stop();
        return;
    }
    P<u32> slot_item = pocket_item(block + POCKETS, pick, 0);
    Local<u32> it;
    *it = *slot_item;
    if (wear_filter(it, block[POCKETS + 0x40 + pick]) || !npc_wear_req(w_npc + 0x78, HOLD_PRIO, it)) {
        stop();
        return;
    }
    const u32 worn = *it;
    P<u8> s = w_vil + 0x249a; /* its saved clothes (unaligned) */
    s[0] = static_cast<u8>(worn);
    s[1] = static_cast<u8>(worn >> 8);
    s[2] = static_cast<u8>(worn >> 16);
    s[3] = static_cast<u8>(worn >> 24);
    Local<u32> none;
    *none = EMPTY;
    pocket_set(block + POCKETS, pick, none, 0, 0);
    state = W_WEAR;
    wait = 0;
}
void wear_tick(P<u8> pl) {
    if (state == W_IDLE) {
        return;
    }
    if (state != W_MENU && state != W_TAB && !alive()) {
        state = W_IDLE;
        w_npc = w_vil = 0;
        return;
    }
    switch (state) {
    case W_OPEN: /* the Interactions window has to be gone */
        if (wear_tab_open(pl)) {
            state = W_TAB;
            wait = 0;
        } else if (++wait > 240) {
            stop();
        }
        break;
    case W_TAB: /* the tab bar never asked: the giver step undid its stop */
        if (++wait > 400) {
            stop();
        }
        break;
    case W_MENU:
        if (MENU_NOW) {
            seen = 1;
            break;
        }
        if (seen) {
            if (!menu_free()) {
                break;
            }
            pick = (CHOSEN == 1 && PICKED < 16) ? static_cast<int>(PICKED) : -1;
        } else if (MENU_STATE != 3 && ++wait > 600) {
            if (MENU_STATE == 2) {
                MENU_STATE = 1; /* a request that never spawned */
            }
            pick = -1;
        } else {
            break;
        }
        U32(MENU_FLAGS) &= ~0x18u; /* the menu is gone: tabs, map and the player come back */
        state = W_BACK;
        wait = 0;
        break;
    case W_BACK:
        if (tab_state() == TAB_IDLE || ++wait > 240) {
            if (mode_active(7, 0)) {
                player_go();
            }
            if (pick < 0) {
                say(TALK_NONE); /* nothing given after all */
            } else {
                put_on();
            }
        }
        break;
    case W_WEAR: { /* action 0x11: the spin, the top goes on at frame 12 */
        P<u8> c = w_npc + 0x78;
        if ((w_npc[0xa8] == 0x11 && c[0x4dc]) || ++wait > 120) {
            if (!c[0x4dc]) {
                npc_idle(c, HOLD_PRIO, 6.0f); /* the spin never started: never leave it stuck */
            }
            int f = friendship_of(w_vil); /* a gift: friendship +1 */
            if (f >= 0 && f < 255) {
                friend_add(w_vil, 1, 0, 0);
            }
            state = W_DONE;
            wait = 0;
        }
        break;
    }
    case W_DONE: /* a moment to look at it, then what it thinks */
        if (++wait > 20) {
            say(TALK_THANKS);
        }
        break;
    }
}
void wear_reset() {
    state = W_IDLE;
    w_npc = w_vil = 0;
}

} // namespace

/// "Can the villager wear this": the C code's answer and this file's for every item there is, free and locked.
int TestWear() {
    Local<u32> it;
    int differ = 0, tops = 0;
    for (u32 id = 0x2000; id < 0x4000; id++) {
        *it = id;
        for (int lock = 0; lock < 2; lock++) {
            const u32 theirs = CallOriginal("wear_filter", {it.a, static_cast<u32>(lock)});
            const u32 mine = wear_filter(it, lock);
            differ += theirs != mine;
            tops += !lock && !mine;
        }
    }
    LOG_INFO(Core_ARM11, "native port: wear: {} of 8192 items are tops, {} answers differ from the C code's", tops, differ);
    return (differ || !tops) ? 1 : 0;
}

bool InstallWear() {
    return InstallFile("wear", {{"wear_filter", ENTRY(wear_filter)},
                                {"wear_has_tops", ENTRY(wear_has_tops)},
                                {"wear_begin", ENTRY(wear_begin)},
                                {"wear_request", ENTRY(wear_request)},
                                {"wear_tick", ENTRY(wear_tick)},
                                {"wear_reset", ENTRY(wear_reset)}});
}

} // namespace Native::Port
