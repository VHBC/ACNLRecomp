// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The mod's blob/main.c, ported (port.h).

   Vins Additions' entry points: the boot (blob_init), the player's hooks (tan, move, choice, execute: the per-frame
   driver of every other file), the Debug tab (item giver, catalog, keyboard search, the menu box), the debug catalog,
   the storage list's search results, a gift pick for the villager chat, the speech-bubble debug menu and the menu
   box's debug pages, and a rare night chime.

   In the port: the menu box's page tables (vui_page_t PG_*) stay in the C code (vui reads them as data); every
   function they point at is replaced by name here, and a page is handed to vui by the C code's address (Sym). The
   variables start.S, the RPC tools or other files read (vins, kbd_buf, results, cat_*) stay the C code's. */

#include <algorithm>
#include <string>
#include "core/arm/recomp/native/port_game.h"

namespace Native::Port {

namespace {

#define STOCK_COUNT 0x172b
#define ITEM_COUNT 0x2000

/* Message labels in Script/Talk/SYS_Player.umsbt (tools/build_sysplayer.py); the game looks messages up by label. */
enum {
    MSG_MENU = 200, MSG_BELLS, MSG_BELLS_DONE, MSG_TAN_OFF, MSG_TAN_ON, MSG_WALLS_ON, MSG_WALLS_OFF, MSG_MORE,
    MSG_NOT_FOUND, MSG_WHERE, MSG_LOOKS, MSG_HAIR, MSG_HCOL, MSG_ECOL, MSG_TAN, MSG_FACE, MSG_MUSIC_OFF, MSG_MUSIC_ON,
    MSG_SPEED, MSG_SPEED_SET, MSG_INTERACT, MSG_NOTHING, MSG_SWITCHES, MSG_HANGOUT, MSG_HANG_LATE, MSG_HANG_NO,
    MSG_FR_LIST, MSG_FR_ONE, MSG_WALK_END, MSG_ANIMS, MSG_CUSTOM, MSG_VLIST, MSG_VWHO, MSG_VDONE, MSG_NO_CLOTHES
};
/* Message indices in Script/Str/SYS_2D_UI.umsbt (tools/build_ui_text.py), shown by the catalog's own dialog. */
enum { UI_CAT_GOT = 584, UI_CAT_FULL = 585 };
enum { M_IDLE, M_REQ, M_WAIT, M_STATUS, M_GIVE, M_KBD, M_KBD_UP, M_RESULTS, M_LOOK_APPLY, M_HANG, M_ANIM, M_UI,
       M_INT_LOAD, M_INT, M_INT_ACT }; /* debug menu state; M_INT_*: the Interact menu (port_interact.cpp) */
#define DBG_NO_TAN (1u << 0) /* tan stays as it is */
#define DBG_NOCLIP (1u << 1) /* walk through walls */

struct VinsState {
    u32 frames; /* gameplay ticks (proves the tick runs) */
    u32 flags;  /* DBG_* switches */
    s32 menu, shown, sel, timer, stopped;
    s32 target;       /* what the Debug tab's open path opens: 0x89 storage list, 0x7C catalog */
    s32 cat_search;   /* the catalog shows search results instead of everything */
    s32 grid_results; /* the storage list shows search results instead of everything */
    u32 skb;          /* keyboard instance we still have to close */
    s32 found, found_cat; /* search hits, and how many of them the catalog can show */
    s32 cat_wallet;       /* was the top-screen wallet already shown before the catalog opened */
    s32 look_attr, look_msg, face_dirty; /* looks editor: attribute being changed, its window, face changed */
    s32 look_dir;   /* pending change (+1/-1), applied once the player is idle again; 0 = applied */
    s32 look_value; /* pending absolute value (skin tone by name), or -1 */
};
static_assert(sizeof(VinsState) == 76);
BLOB_VAR(VinsState, vins);
#define vins (v_vins.get())

#define KBD_MAX 20
#define RES_MAX 990 /* 99 pages of 10: the page label has two digits */
BLOB_VAR(u16[32], kbd_buf);
#define kbd_buf (v_kbd_buf.get())
BLOB_VAR(u16[RES_MAX], results);
#define results (v_results.get())

/* Catalog in debug mode: its list builder reads these bits instead of the save's "collected" bits. */
BLOB_VAR(u8, vins_cat_open); /* read by cat_gate (start.S) */
#define vins_cat_open (v_vins_cat_open.get())
BLOB_VAR(u32, cat_bits_ptr); /* read by cat_bits (start.S); 0 = stock */
#define cat_bits_ptr (v_cat_bits_ptr.get())
BLOB_VAR(u32[0xBA], cat_all); /* every item id 0x2000.. (one bit each) */
#define cat_all (v_cat_all.get())
BLOB_VAR(u32[0xBA], cat_found); /* search results */
#define cat_found (v_cat_found.get())
BLOB_VAR(u32[20][256], L1MAP);
#define L1MAP (v_L1MAP.get())

BLOB_FN(int, move_noclip, P<void>, int); /* copy of 0x64f610 with collision off (noclip.S) */
BLOB_FN(void, items_init);               /* items.c */
BLOB_FN(P<const u16>, custom_name, int);
BLOB_FN(void, sell_tick); /* design.c, sellbox.c */
BLOB_FN(void, design_tick);
BLOB_FN(int, design_busy);
BLOB_FN(void, letter_tick); /* aichat.c */
BLOB_FN(void, buy_tick, P<u8>); /* buy.c */
BLOB_FN(void, approach_tick, P<u8>); /* kiss.c */
BLOB_FN(void, ai_emote_tick, P<u8>); /* aichat.c */
BLOB_FN(void, l1_reset); /* layer1.c */
BLOB_FN(void, l1_pack);
BLOB_FN(void, gyroid_tick);
BLOB_FN(void, wardrobe_tick);
BLOB_FN(int, looks_step, P<u8>, int, int); /* looks.c */
BLOB_FN(int, looks_busy, P<u8>);
BLOB_FN(int, looks_reload, P<u8>);
BLOB_FN(int, looks_set, P<u8>, int, int);
BLOB_FN(void, speed_set, int);
BLOB_FN(void, bubble_tint); /* kiss.c */
BLOB_FN(int, talk_button_tick, P<u8>);
BLOB_FN(void, kiss_tick, P<u8>);
BLOB_FN(void, kiss_begin, P<u8>, P<u8>);
BLOB_FN(void, pet_begin, P<u8>, P<u8>);
/* the Interact menu's own screen (port_interact.cpp; its layout: port_vui.cpp) */
BLOB_FN(int, int_ui_start);
BLOB_FN(void, int_ui_stop);
BLOB_FN(int, interact_open, P<u8>);
BLOB_FN(void, interact_close);
BLOB_FN(int, interact_input);
enum { ACT_PET, ACT_KISS, ACT_COMPLIMENT, ACT_HANG, ACT_WALK, ACT_GIVE, ACT_MINE, ACT_THEIRS, ACT_HUG, ACT_CONFESS }; /* (as port_interact.cpp) */
BLOB_FN(void, hold_release);
BLOB_FN(void, hold_handoff);
BLOB_VAR(u32, interact_npc);
#define interact_npc (v_interact_npc.get())
BLOB_VAR(u32, interact_vil);
#define interact_vil (v_interact_vil.get())
BLOB_VAR(int, interact_kiss);
#define interact_kiss (v_interact_kiss.get())
BLOB_FN(int, hangout_hour_ok);
BLOB_FN(int, hangout_check, P<u8>, int);
BLOB_FN(int, hangout_set, P<u8>, P<u8>, int);
BLOB_FN(void, hangout_talk);
BLOB_VAR(int, walk_msg); /* kiss.c: a walk ended, show MSG_WALK_END */
#define walk_msg (v_walk_msg.get())
BLOB_FN(void, lean_tick, P<u8>);
/* the mod's own menu box (vui.c) */
enum { VUI_STAY, VUI_BACK, VUI_CLOSE };
BLOB_FN(int, vui_ready);
BLOB_FN(int, vui_open_page, P<const void>, int);
BLOB_FN(void, vui_push, P<const void>, int);
BLOB_FN(void, vui_status, P<const char>);
BLOB_FN(int, vui_is_open);
BLOB_FN(void, vui_put, P<u16>, int, P<const char>);
BLOB_FN(void, vui_cat, P<u16>, int, P<const char>);
BLOB_FN(void, vui_cat_n, P<u16>, int, int);
#define VUI_TARGET 0x1000  /* vins.target: the menu box */
#define WEAR_TARGET 0x1002 /* vins.target: "Wear this" picker (blob/wear.c) */
#define SELL_TARGET 0x1001 /* vins.target: the sell box's picker (blob/sellbox.c) */
#define INT_TARGET 0x1003  /* vins.target: the Interact menu (port_interact.cpp) */
/* A page of the debug menu: the C code's table (vui reads it), by its name. */
P<const void> PG(const char* name) {
    return P<const void>(Sym(name));
}
PORT_VAR(u32, ui_start); /* the page the box opens on */
#define ui_start (v_ui_start.get())
enum { PEND_NONE, PEND_GIVE, PEND_ANIM }; /* what to do once the box has closed */
PORT_VAR(int, pend);
#define pend (v_pend.get())
PORT_VAR(int, pend_target);
#define pend_target (v_pend_target.get())
PORT_VAR(int, pend_search);
#define pend_search (v_pend_search.get())
BLOB_FN(void, canim_init); /* anim.c */
BLOB_FN(void, canim_play, P<u8>, int);
BLOB_FN(void, canim_tick, P<u8>);
BLOB_VAR(int, canim_count);
#define canim_count (v_canim_count.get())
BLOB_VAR(int, canim_page);
#define canim_page (v_canim_page.get())
BLOB_VAR(int, canim_shown);
#define canim_shown (v_canim_shown.get())
PORT_VAR(int, anim_pick);
#define anim_pick (v_anim_pick.get())
BLOB_FN(void, cvil_init); /* villagers.c */
BLOB_FN(int, cvil_replace, int, int);
BLOB_FN(int, cvil_plan, int);
BLOB_FN(int, cvil_camp, int);
BLOB_VAR(int, cvil_count);
#define cvil_count (v_cvil_count.get())
BLOB_VAR(int, cv_page); /* friend.c */
#define cv_page (v_cv_page.get())
BLOB_VAR(int, cv_shown);
#define cv_shown (v_cv_shown.get())
BLOB_VAR(int, cv_pick);
#define cv_pick (v_cv_pick.get())
BLOB_VAR(int, cv_result);
#define cv_result (v_cv_result.get())
BLOB_VAR(int, who_page);
#define who_page (v_who_page.get())
BLOB_VAR(int, who_count);
#define who_count (v_who_count.get())
BLOB_VAR(int, who_more);
#define who_more (v_who_more.get())
BLOB_VAR(u8[6], who_map);
#define who_map (v_who_map.get())
BLOB_VAR(int, music_vol);
#define music_vol (v_music_vol.get())
BLOB_VAR(int, debug_on);
#define debug_on (v_debug_on.get())
BLOB_FN(void, konami_tick); /* looks.c */
BLOB_VAR(int, fr_page); /* friend.c */
#define fr_page (v_fr_page.get())
BLOB_VAR(int, fr_slot);
#define fr_slot (v_fr_slot.get())
BLOB_VAR(int, fr_count);
#define fr_count (v_fr_count.get())
BLOB_VAR(u8[6], fr_map);
#define fr_map (v_fr_map.get())
BLOB_FN(P<u8>, fr_vil, int);
BLOB_FN(int, fr_set, P<u8>, int);
BLOB_FN(int, fr_get, P<u8>);

/* Constant text for the game (vui_put / vui_status keep or read it): one copy in the arena. Text made up on the spot
   goes through a buffer on the game's stack. */
void put(P<u16> o, int cap, const char* s) {
    vui_put(o, cap, GS(s));
}
void cat(P<u16> o, int cap, const char* s) {
    vui_cat(o, cap, GS(s));
}
void put_text(P<u16> o, int cap, const std::string& s, bool append) {
    Local<char[96]> b;
    const u32 n = static_cast<u32>(std::min<size_t>(s.size(), 95));
    WriteBytes(b.a, s.c_str(), n);
    b[n] = 0;
    if (append) {
        vui_cat(o, cap, b);
    } else {
        vui_put(o, cap, b);
    }
}
void status(const char* s) {
    vui_status(GS(s));
}

void blob_init() {
    GlueWords(cur); /* the vtable words that point at the mod (hooks.txt "word"): the blob is in now */
    std::memset(&vins, 0, sizeof(VinsState));
    vins.sel = -1;
    vins.look_value = -1;
    vins.target = 0x89;
    vins.flags = DBG_NO_TAN; /* no tanning by default: the skin tone is the player's choice */
    for (unsigned i = 0; i < 0xBA; i++) {
        cat_all[i] = 0xFFFFFFFFu;
    }
    for (int i = 0; i < 20; i++) {
        for (int j = 0; j < 256; j++) {
            L1MAP[i][j] = 0x7FFE; /* empty layer-1 tiles */
        }
    }
    l1_reset();
    items_init();
    canim_init(); /* after items_init: it sets up the file heap */
    cvil_init();
}

/* ---- hooks ------------------------------------------------------------------------------------- */
void hook_tan(P<void> player, int days) {
    if (!(vins.flags & DBG_NO_TAN)) {
        player_tan_daily(player, days);
    }
}

BLOB_FN(int, kiss_ghost, P<void>); /* kiss.c: nothing pushes the kissing player */
BLOB_FN(int, stones_hold, P<u8>);  /* stones.c: on the stepping stones */
BLOB_FN(int, sit_hold, P<u8>);     /* kiss.c: sitting on the ground with a villager */
int hook_move(P<void> actor, int mode) {
    if (stones_hold(P<u8>(actor)) || sit_hold(P<u8>(actor))) {
        return player_move_stock(actor, 3); /* mode 3: no gravity, collision or snap back */
    }
    return ((vins.flags & DBG_NOCLIP) || kiss_ghost(actor)) ? move_noclip(actor, mode) : player_move_stock(actor, mode);
}

/* The player's message object reports the option picked in a choice window (all six, not just 0..3). */
void hook_choice(P<void> msg, P<void> opt, int sel) {
    if (vins.menu == M_WAIT) {
        vins.sel = sel;
    }
    choice_stock(msg, opt, sel);
}

/* Tab bar state 5 asks for the menu of the tab it is opening (the Debug tab asks for 0x89). The Debug menu picks
   what actually opens; either way MENU_FLAGS 8/0x10 are reported for the screen, which does not do it. */
BLOB_FN(int, sell_request); /* blob/sellbox.c */
BLOB_FN(int, wear_request); /* wear.c */
BLOB_FN(int, wear_has_tops);
BLOB_FN(void, wear_tick, P<u8>);
int c_tab_req(int id, int arg) {
    if (id == 0x89 && vins.target == WEAR_TARGET) {
        int ok = wear_request();
        if (ok) {
            U32(MENU_FLAGS) |= 0x18; /* wear.c clears them when the picker is gone */
        }
        vins.target = 0x89;
        return ok;
    }
    if (id == 0x89 && vins.target == INT_TARGET) { /* the Interact menu: the tab bar has stopped the player and taken */
        int ok = interact_open(P<u8>(interact_vil)); /* the map and tabs down */
        if (ok) {
            U32(MENU_FLAGS) |= 0x18; /* cleared when it closes (M_INT): the tab bar's state 24 closes */
            vins.menu = M_INT;
        } else {
            int_ui_stop();
            hold_release();
        }
        vins.target = 0x89;
        return ok;
    }
    if (id == 0x89 && vins.target == SELL_TARGET) { /* first: it is not a debug screen */
        int ok = sell_request();
        if (ok) {
            U32(MENU_FLAGS) |= 0x18; /* sell_done clears them: the tab bar's state 24 closes */
        }
        vins.target = 0x89;
        return ok;
    }
    if (id == 0x89 && !debug_on) {
        id = 7; /* no debug mode: the tab's stock "people here" list */
    }
    if (id != 0x89) {
        return menu_request(id, arg);
    }
    int ok;
    if (vins.target == 0x61) { /* the keyboard, set up like the catalog's search */
        const u32 c = SKB_CFG;
        for (int i = 0; i < 32; i++) {
            kbd_buf[i] = 0;
        }
        skb_labels_default();
        U32(c + 4) = 1;
        U8(c + 0x11a) = 1;
        U8(c + 0x11b) = 1;
        U8(c + 0x11c) = 1;
        U32(c + 8) = 2;
        U32(c + 0x18) = 0;
        U8(c + 0x113) = 0;
        U8(c + 0x114) = 0;
        *P<u16>(c + 0x20) = KBD_MAX;
        U8(SKB_MODE) = 0xe;
        U32(SKB_INIT) = GuestOf(&kbd_buf[0]).a;
        U32(SKB_BUF) = GuestOf(&kbd_buf[0]).a;
        U8(SKB_OWNBUF) = 0;
        ok = menu_request(0x61, arg);
        if (ok) {
            U32(MENU_REQ + 0x50) = 0xFFFFFFFFu;
            vins.menu = M_KBD;
            vins.timer = 0;
            vins.skb = 0;
        }
    } else if (vins.target == 0x7C) {
        vins.cat_wallet = U8(0x950712);
        ok = catalog_open(0);
        if (ok) {
            vins_cat_open = 1;
            cat_bits_ptr = vins.cat_search ? GuestOf(&cat_found[0]).a : GuestOf(&cat_all[0]).a;
        }
    } else if (vins.target == VUI_TARGET) { /* the menu box (blob/vui.c): the tab bar has stopped the player and */
        ok = vui_open_page(ui_start ? P<const void>(ui_start) : PG("PG_MAIN"), 0); /* taken the map and tabs down; it */
        ui_start = 0;                                                                /* brings them back when */
        pend = PEND_NONE;                                                            /* MENU_FLAGS 8 goes (M_UI) */
        if (ok) {
            vins.menu = M_UI;
        }
    } else {
        ok = menu_request(0x89, arg);
        U8(DBG_STORAGE) = static_cast<u8>(ok);
    }
    if (ok) {
        U32(MENU_FLAGS) |= 0x18;
    }
    vins.target = 0x89;
    return ok;
}

int c_cat_destroy(P<void> cat_) {
    int r = catalog_destroy(cat_);
    if (vins_cat_open) {
        /* In town two top-screen layers the catalog turned on stay: the checkered menu background and the wallet and
           clock panel. Turn both off here. */
        P<u8> bg = P<u8>(U32(0x94f708).get()); /* BsMenuBg */
        if (bg) {
            bg[0x611] = 0;
            bg[0x612] = 0;
        }
        if (!vins.cat_wallet) {
            FN(0x292ca8, int)(); /* hide the wallet panel */
        }
        vins_cat_open = 0;
        cat_bits_ptr = 0;
        U32(MENU_FLAGS) &= ~0x18u;
    }
    return r;
}

/* 0x21c6bc, bl FUN_005b43b0(room): the catalog makes its Search book's results list (+0x3bac, 0x1c24 bytes) only in
   the shop rooms 0x39-0x3C; the debug catalog opens anywhere, so its Search book did nothing elsewhere (the user
   2026-11-19: "the debug menu catalog's search doesnt function"). While the debug catalog is open: always. */
int c_cat_shop_room(int room) {
    return vins_cat_open ? 1 : FN(0x5b43b0, int, int)(room);
}

/* Catalog "order": in the debug catalog the item goes straight into the pockets, free. */
void c_cat_order(P<u8> cat_) {
    if (!vins_cat_open) {
        cat_order_stock(cat_);
        return;
    }
    const u32 dlg = CAT_DLG;
    U8(dlg) = 0;
    U32(dlg + 0x10) = 0x57;
    U32(dlg + 0x24) = 0x1e4b20; /* "OK!" button, file "SYS_2D_UI" */
    U8(dlg + 0x38) = 1;
    U8(dlg + 0x39) = 1;
    U8(dlg + 0x3a) = 0;
    u32 list = *P<u32>(cat_ + 0x1fdc);
    int id = FN(U32(U32(list) + 0x20), int, u32)(list); /* item under the cursor */
    Local<u16[2]> it;
    item_make(it, static_cast<u32>(id) & 0xffff);
    P<u8> p = save_selected();
    int ok = id != -1 && p && save_block_ok(p + 0x55A6) && give_pockets(p + 0x6BD0, it, 0, 1);
    U32(dlg + 4) = ok ? UI_CAT_GOT : UI_CAT_FULL;
    if (!ok) {
        U8(dlg + 1) = 1;
    }
}

/* Storage list: in search-result mode the pages hold the results; otherwise the generated list (patch AD). */
#define GRID_PAGES_ASM (Sym("vins_dbg_pages")) /* the generated list's page count and items (glue.cpp, once patch AD's cave) */
#define GRID_GET_ASM (Sym("vins_dbg_get"))
void c_grid_pages(P<u8> cab) {
    FN(GRID_PAGES_ASM, void, P<void>)(cab);
    if (U8(DBG_STORAGE) && vins.grid_results) {
        int pages = (vins.found + 9) / 10;
        *P<u32>(cab + 0x1870) = static_cast<u32>(pages ? pages : 1);
    }
}
P<void> c_grid_get(P<u8> cab, int idx) {
    if (!U8(DBG_STORAGE) || !vins.grid_results) {
        return FN(GRID_GET_ASM, P<void>, P<void>, int)(cab, idx);
    }
    int slot = FN(U32(U32(cab) + 0x28), int, P<void>, int)(cab, idx);
    int tab = *P<s32>(cab + 0x185c);
    int page = *P<s32>(cab + 0x1860 + 4 * tab) - 1;
    int k = page * 10 + slot;
    P<u32> scratch = P<u32>(DBG_STORAGE + 4);
    scratch[slot] = (k >= 0 && k < vins.found) ? static_cast<u32>(results[k]) : 0x7ffeu;
    return P<void>(scratch + slot);
}

/* ---- search ------------------------------------------------------------------------------------- */
P<const u32> item_names() { /* TXT2 of the loaded STR_Item_name, or 0 */
    Local<u32[3]> r;
    r[0] = 0x90a570;
    P<void> mgr = *P<P<void>>(0x95debc);
    if (!mgr || !msg_get(mgr, r, P<const char>(0x895c9c), 0)) {
        return 0;
    }
    P<const u32> t = P<const u32>(r[1] - (4 + 4 * STOCK_COUNT));
    return (t[0] == STOCK_COUNT && t[1] == 4 + 4 * STOCK_COUNT) ? t : P<const u32>();
}
u16 fold(u16 c) {
    return ((c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7)) ? static_cast<u16>(c + 32) : c;
}
int name_has(P<const u16> s, const u16* q, int qn) {
    u16 n[40];
    int len = 0;
    while (*s && len < 40) {
        if (*s == 0x0E) { /* tag: 0E group type size data */
            s += 4 + (s[3] + 1) / 2;
            continue;
        }
        if (*s == 0x0F) {
            s += 3;
            continue;
        }
        n[len++] = fold(*s++);
    }
    for (int i = 0; i + qn <= len; i++) {
        int j = 0;
        while (j < qn && n[i + j] == q[j]) {
            j++;
        }
        if (j == qn) {
            return 1;
        }
    }
    return 0;
}
int catalogable(u32 id) { /* the 15 categories the catalog books list */
    Local<u16[2]> it;
    it[0] = static_cast<u16>(id);
    switch (item_category(it)) {
    case 0x03: case 0x04: case 0x05: case 0x06: case 0x07: case 0x09: case 0x0a: case 0x0b:
    case 0x0c: case 0x0d: case 0x19: case 0x29: case 0x2c: case 0x2e: case 0x2f:
        return 1;
    default:
        return 0;
    }
}
/* A modest gift for the villager chat (aichat.c): a random stock item of the catalog's categories that sells for at
   most GIFT_PRICE bells (nothing rare: the user's rule), and its name without tags; 0 when none turned up. */
#define GIFT_PRICE 1500
u32 gift_pick(P<u16> name, int cap) {
    P<const u32> t = item_names();
    if (!t) {
        return 0;
    }
    for (int tries = 0; tries < 300; tries++) {
        int idx = 1 + FN(0x2ff6f4, int, int)(STOCK_COUNT - 1); /* rand: 0 .. n-1 */
        u32 id = 0x2000 + static_cast<u32>(idx);
        if ((id >= 0x33A7 && id <= 0x33BB) || (id >= 0x34CE && id <= 0x3725) || !catalogable(id)) {
            continue;
        }
        Local<u16[2]> it;
        item_make(it, id);
        int price = FN(0x7696b4, int, P<const u32>, int)(P<const u32>(it.a), 1); /* what Re-Tail pays (sellbox.c) */
        if (price <= 0 || price > GIFT_PRICE) {
            continue;
        }
        P<const u16> s = P<const u16>(t.a + t[idx + 1]);
        int n = 0;
        while (*s && n < cap - 1) {
            if (*s == 0x0E) { /* tag: 0E group type size data */
                s += 4 + (s[3] + 1) / 2;
                continue;
            }
            if (*s == 0x0F) {
                s += 3;
                continue;
            }
            name[n++] = *s++;
        }
        name[n] = 0;
        if (n) {
            return id;
        }
    }
    return 0;
}

void search_items(const u16* in) {
    u16 q[KBD_MAX + 1];
    int qn = 0;
    while (in[qn] && qn < KBD_MAX) {
        q[qn] = fold(in[qn]);
        qn++;
    }
    while (qn && q[qn - 1] == ' ') {
        qn--;
    }
    vins.found = vins.found_cat = 0;
    for (unsigned i = 0; i < 0xBA; i++) {
        cat_found[i] = 0;
    }
    P<const u32> t = item_names();
    if (!t || !qn) {
        return;
    }
    for (int idx = 1; idx < ITEM_COUNT && vins.found < RES_MAX; idx++) {
        u32 id = 0x2000 + static_cast<u32>(idx);
        if ((id >= 0x33A7 && id <= 0x33BB) || (id >= 0x34CE && id <= 0x3725)) {
            continue; /* player-named, wall copies */
        }
        P<const u16> nm = idx < STOCK_COUNT ? P<const u16>(t.a + t[idx + 1]) : custom_name(idx - STOCK_COUNT);
        if (!nm || !name_has(nm, q, qn)) {
            continue;
        }
        results[vins.found++] = static_cast<u16>(id);
        if (idx < 0xBA * 32) {
            cat_found[idx >> 5] |= 1u << (idx & 31);
        }
        if (catalogable(id)) {
            vins.found_cat++;
        }
    }
}
void open_giver(int target, int search) {
    vins.target = target;
    vins.cat_search = (target == 0x7C) && search;
    vins.grid_results = (target == 0x89) && search;
    vins.menu = M_GIVE;
    vins.timer = 0;
    vins.stopped = 0;
}

int free_to_show(P<u8> pl);
void hang_start(P<u8> npc, P<u8> vil, int kind) { /* a talk of ours with the villager, once the player is free */
    hold_handoff();
    if (vins.menu == M_IDLE && hangout_set(npc, vil, kind)) {
        vins.menu = M_HANG;
        vins.timer = 0;
    }
}
int wear_tab_open(P<u8> pl) { /* blob/wear.c: once the Interactions window is gone */
    if (vins.menu != M_IDLE || !free_to_show(pl)) {
        return 0;
    }
    open_giver(WEAR_TARGET, 0);
    return 1;
}
int sell_tab_open() { /* blob/sellbox.c: the player stops, tabs and map go, then c_tab_req */
    if (vins.menu != M_IDLE) {
        return 0;
    }
    open_giver(SELL_TARGET, 0);
    return 1;
}

/* Tab bar: a tab was pressed. Return 1 to refuse it (the tab bar stays as it is). */
BLOB_FN(int, kiss_active); /* kiss.c */
int c_tab_pressed(P<u8> tab, int idx) {
    (void)tab;
    if (vins.menu != M_IDLE || kiss_active()) {
        return idx != 8 && idx != 9; /* our window is busy, or the kiss */
    }
    if (design_busy()) {
        return 1; /* design.c: our pattern storage screen is up */
    }
    if (idx != 5 || !debug_on) {
        return 0;
    }
    if (mode_active(0xe, 0)) {
        return 1;
    }
    if (vui_ready()) { /* opened the item giver's way */
        ui_start = PG("PG_MAIN").a;
        open_giver(VUI_TARGET, 0);
        return 1;
    }
    vins.menu = M_REQ; /* (no menu box: the speech-bubble menu) */
    vins.timer = 0;
    return 1;
}

/* ---- debug menu (runs once per frame for the local player) -------------------------------------- */
/* Window colour while our windows are up (start.S win_color_stub): 4 = green (debug menu), 3 = purple
   (interactions). Cleared whenever the menu is idle, so other messages keep their own colour. */
BLOB_VAR(int, win_color);
#define win_color (v_win_color.get())
void show(P<u8> pl, int msg) {
    win_color = (msg == MSG_INTERACT || msg == MSG_NOTHING || msg == MSG_HANGOUT || msg == MSG_HANG_LATE ||
                 msg == MSG_HANG_NO || msg == MSG_WALK_END || msg == MSG_NO_CLOTHES)
                    ? 3
                    : 4;
    *P<s32>(pl + PL_CHOICE) = -1;
    vins.sel = -1;
    sys_msg(pl, msg, 0, 0);
    vins.shown = msg;
}
int window_done(P<u8> pl) {
    return msg_idle(pl + PL_MSG) && pl[PL_STATE] != 0x29;
}
int free_to_show(P<u8> pl) {
    return pl[PL_STATE] == 6 && msg_idle(pl + PL_MSG);
}

void give_bells(int which) {
    P<u8> p = save_selected();
    if (!p || !save_block_ok(p + 0x55A6)) {
        return;
    }
    if (which == 0) {
        wallet_add(p + 0x6BD0, 10000);
    } else if (which == 1) {
        wallet_add(p + 0x6BD0, 99999);
    } else if (which == 2) {
        bank_add(p, 1000000);
    } else {
        FN(0x303534, void, P<u8>, u32)(p + 0x6B8C, 0); /* the bank's EncInt (MONEYSET) */
    }
}

/* Item giver: do what the tab bar does when tab 5 is accepted, so its own path opens the storage list. */
void item_giver_step() {
    P<u8> mgr = P<u8>(U32(MENU_MGR).get());
    P<u8> tab = mgr ? P<u8>(*P<u32>(mgr + 0x1e0)) : P<u8>();
    if (++vins.timer > 300 || !tab) { /* gave up: undo the stop, if we made one */
        if (vins.stopped) {
            player_release();
        }
        if (vins.target == INT_TARGET) { /* the Interact menu never opened: the villager goes free */
            int_ui_stop();
            hold_release();
        }
        vins.target = 0x89;
        vins.menu = M_IDLE;
        return;
    }
    if (*P<u32>(tab + 0x20) != 0x6d5430 || !tab[0x1910] || !menu_can_open()) {
        return; /* tab bar not ready */
    }
    if (!mode_active(7, 0) && !mode_active(8, 0)) {
        if (!vins.stopped) {
            vins.stopped = player_stop(0x8b);
        }
        return;
    }
    if (*P<u32>(mgr + 0x1e4) != 0 && U8(0x94fc20) == 0) {
        return; /* town map not ready yet */
    }
    *P<u32>(tab + 0x568) |= 8;
    *P<u32>(tab + 0x6ec) |= 8;
    tab[0x191b] = 5;
    state_change(tab + 0x14, 0x6d53e4, 0); /* state 4: tabs out, then the menu opens */
    tab_anim_reset(tab + 0x494);
    tab[0x1916] = 0;
    vins.menu = M_IDLE; /* from here the stock states take over */
}

/* ---- the debug menu in the menu box (blob/vui.c) ---------------------------------------------------------
   Pages of rows under a title; A picks, B goes back (and closes on the first page). What opens a game screen (item
   list, catalog, keyboard) or plays an animation closes the box first (pend, then M_UI). The page tables are the C
   code's; these are the functions they point at. */
int close_then(int what, int target, int search) {
    pend = what;
    pend_target = target;
    pend_search = search;
    return VUI_CLOSE;
}
template <size_t N>
int rows_count(const char* const (&t)[N]) {
    return static_cast<int>(N);
}
#define PAGE_ROWS(name, ...)                                                                                           \
    const char* const name##_rows[] = {__VA_ARGS__};                                                                   \
    int name##_count() {                                                                                               \
        return rows_count(name##_rows);                                                                                \
    }                                                                                                                  \
    void name##_label(int i, P<u16> o, int cap) {                                                                      \
        put(o, cap, name##_rows[i]);                                                                                   \
    }

PAGE_ROWS(main, "Item giver", "Catalog (3D)", "Search...", "Bells...", "Looks...", "Speed...", "Toggles...",
          "Friendship...", "Residents...", "Custom content...", "Balloon fly-by", "UI test...", "Sell box looks...",
          "Island tour sounds...", "Waterfall room...", "Cave sounds...", "Villager chat...", "Finish Cyrus's order",
          "Relationships...", "Items and letters...", "Statistics...")
BLOB_FN(int, balloon_summon); /* balloon.c */
BLOB_FN(int, cave_request);   /* cave.c */
BLOB_FN(void, cave_tick, P<u8>);
BLOB_FN(void, stones_tick, P<u8>); /* stones.c */
BLOB_FN(void, stones_unlock);
BLOB_FN(void, stones_lock);
BLOB_FN(int, stones_progress, P<int>);
BLOB_FN(void, fish_tick, P<u8>); /* fish.c */
int main_choose(int i) {
    static const char* const sub[] = {nullptr,       nullptr,      nullptr,      "PG_BELLS",  "PG_LOOKS",  "PG_SPEED",
                                      "PG_TOGGLES",  "PG_FRIENDS", "PG_RES",     "PG_CUSTOM", nullptr,     "PG_UITEST",
                                      "PG_BOXES",    "PG_SOUNDS",  nullptr,      "PG_CAVESND", "PG_CHAT"};
    if (i == 0) {
        return close_then(PEND_GIVE, 0x89, 0);
    }
    if (i == 1) {
        return close_then(PEND_GIVE, 0x7C, 0);
    }
    if (i == 2) {
        return close_then(PEND_GIVE, 0x61, 0); /* the keyboard; see M_KBD */
    }
    if (i == 18) { /* the relationships (port_kiss.cpp) */
        vui_push(PG("PG_LOVE"), 0);
        return VUI_STAY;
    }
    if (i == 19) { /* items and letters */
        vui_push(PG("PG_ITEMS"), 0);
        return VUI_STAY;
    }
    if (i == 20) { /* statistics */
        vui_push(PG("PG_STATS"), 0);
        return VUI_STAY;
    }
    if (i == 14) { /* the secret waterfall room */
        vui_push(PG("PG_WATERFALL"), 0);
        return VUI_STAY;
    }
    if (i == 10) { /* closes the box to watch it, or says why not */
        int r = balloon_summon();
        if (r > 0) {
            return VUI_CLOSE;
        }
        static const char* const why[] = {"", "A balloon is already out.", "Balloons only fly in town.",
                                          "No balloon manager in this town.", "Balloon manager not found."};
        status(why[-r]);
        return VUI_STAY;
    }
    if (i == 17) {
        /* Cyrus's wait, over (the user 2026-11-11: he makes you wait 30 minutes). His record in the save, file offset
           0x66820, by player: +0x2c the piece handed in (0x7ffe: none), +0x70 seconds left. One second left: the
           game's own next count ends it. */
        P<u8> c = *P<P<u8>>(0x95bf74);
        u32 p = FN(0x2ff8b0, u32, int)(4) & 3;
        if (!c || (*P<u16>(c + 0x66820 + 0x2c + 4 * p) & 0x7fff) == 0x7ffe) {
            status("Cyrus has no piece of yours in work.");
            return VUI_STAY;
        }
        *P<u32>(c + 0x66820 + 0x70 + 4 * p) = 1;
        status("Cyrus is done: go and see him.");
        return VUI_STAY;
    }
    vui_push(sub[i] ? PG(sub[i]) : P<const void>(), 0);
    return VUI_STAY;
}

/* Statistics (the user 2026-11-20). The
   museum's records in the town data (Vapecord's GameStructs ACNL_TownData; save offsets): a donor byte per exhibit at
   0x6B300 (the player's index + 1, 0: not donated) and its date at 0x6AEB8 (u16 year, u8 month, u8 day), 274 of them:
   fossils 67 from 0, fish 72 from 0x43, sea creatures 30 from 0x8B, insects 72 from 0xA9, paintings 25 from 0xF1,
   statues 8 from 0x10A. Art = paintings + statues. The counts are the town's museum; "(you n)" when others gave too. */
struct StatRow {
    const char* label;
    u16 first, n, first2, n2;
};
const StatRow kStats[] = {{"Fish donated", 0x43, 72, 0, 0},
                          {"Insects donated", 0xA9, 72, 0, 0},
                          {"Fossils donated", 0, 67, 0, 0},
                          {"Art donated", 0xF1, 25, 0x10A, 8}};
int stats_count() {
    return static_cast<int>(std::size(kStats));
}
void stats_label(int i, P<u16> o, int cap) {
    put(o, cap, kStats[i].label);
}
void stats_value(int i, P<u16> o, int cap) {
    P<u8> s = *P<P<u8>>(0x95bf74);
    o[0] = 0;
    if (!s) {
        put(o, cap, "-");
        return;
    }
    const u32 me = (FN(0x2ff8b0, u32, int)(4) & 3) + 1;
    const StatRow& r = kStats[i];
    int all = 0, mine = 0;
    for (int part = 0; part < 2; part++) {
        const u32 first = part ? r.first2 : r.first, n = part ? r.n2 : r.n;
        for (u32 k = 0; k < n; k++) {
            const u8 who = s[0x6B300 + first + k];
            all += who != 0;
            mine += who == me;
        }
    }
    vui_cat_n(o, cap, all);
    cat(o, cap, " / ");
    vui_cat_n(o, cap, r.n + r.n2);
    if (mine != all) {
        cat(o, cap, " (you ");
        vui_cat_n(o, cap, mine);
        cat(o, cap, ")");
    }
}
int stats_choose(int i) {
    return VUI_STAY; /* (read only) */
}

/* The secret waterfall room (cave.c, stones.c): in now, the rock-hitting unlock done / undone, the progress. */
int waterfall_count() {
    return 4;
}
void waterfall_label(int i, P<u16> o, int cap) {
    static const char* const rows[] = {"Go into the cave now", "Unlock now (jingle, stones)", "Lock again (reset rocks)"};
    if (i < 3) {
        put(o, cap, rows[i]);
        return;
    }
    Local<int> lbest;
    int done = stones_progress(lbest), best = *lbest;
    std::string t = "Rocks done: 0/4 (next: 0/10 hits)";
    t[12] = static_cast<char>('0' + (done > 9 ? 9 : done));
    t[23] = static_cast<char>('0' + (best > 9 ? 9 : best));
    if (done >= 4) {
        t = "Unlocked: the stones are out";
    }
    put_text(o, cap, t, false);
}
int waterfall_choose(int i) {
    if (i == 0) {
        int r = cave_request();
        if (!r) {
            return VUI_CLOSE;
        }
        status(r == -2 ? "Only from the town." : "Already on the way.");
        return VUI_STAY;
    }
    if (i == 1) {
        stones_unlock();
        status("Unlocked.");
        return VUI_STAY;
    }
    if (i == 2) {
        stones_lock();
        status("Locked: hit 4 rocks 10 times each.");
        return VUI_STAY;
    }
    return VUI_STAY;
}

/* Island tour minigame sound effects. A plays one; the status line names it. */
#define snd_play FN(0x58d3b4, void, u32, float) /* play a sound effect by ID (as the tour code does, s0 = 0) */
struct TourSnd {
    u32 id;
    const char *row, *name;
};
const TourSnd tour_snd[] = {
    {0x10004b0, "Game start", "SE_SYS_TOUR_GAME_START"},
    {0x10004b1, "Time running out", "SE_SYS_TOUR_GAME_REMAINING"},
    {0x10004b2, "Game finish", "SE_SYS_TOUR_GAME_FINISH"},
    {0x10004bb, "Goal reached", "SE_SYS_TOUR_NORMA_CLEAR"},
    {0x10004b4, "Fish count", "SE_SYS_TOUR_FISH_COUNT"},
    {0x10004b5, "Bug count", "SE_SYS_TOUR_INSECT_COUNT"},
    {0x10004b9, "Treasure count", "SE_SYS_TOUR_TREASURE_COUNT"},
    {0x10004ba, "Dive count", "SE_SYS_TOUR_DIVE_COUNT"},
    {0x10004b3, "Hide and seek count", "SE_SYS_TOUR_HIDE_COUNT"},
    {0x10004b6, "Balloon score", "SE_SYS_TOUR_BALLOON_SCORE"},
    {0x10004b7, "Balloon bonus", "SE_SYS_TOUR_BALLOON_SCORE_BONUS"},
    {0x10004b8, "Wind shift", "SE_SYS_TOUR_GAME_WIND_SHIFT"},
    {0x10004f6, "Fossil right", "SE_SYS_TOUR_GAME_FOSSIL_RIGHT"},
    {0x1000493, "Medal roll", "SE_SYS_TOUR_MEDAL_ROLL"},
    {0x1000494, "Medal roll (end)", "SE_SYS_TOUR_MEDAL_ROLL_F"},
    {0x10004af, "Ship whistle", "SE_SYS_TOUR_SHIP_WHISTLE"},
};
std::string hex_id(u32 id) {
    static const char hex[] = "0123456789abcdef";
    return std::string{'#', hex[(id >> 12) & 15], hex[(id >> 8) & 15], hex[(id >> 4) & 15], hex[id & 15]};
}
int sounds_count() {
    return static_cast<int>(sizeof tour_snd / sizeof tour_snd[0]);
}
void sounds_label(int i, P<u16> o, int cap) {
    put(o, cap, tour_snd[i].row);
    cat(o, cap, "  ");
    put_text(o, cap, hex_id(tour_snd[i].id), true);
}
int sounds_choose(int i) {
    snd_play(tour_snd[i].id, 0.0f);
    status(tour_snd[i].name);
    return VUI_STAY;
}

/* Waterfall room sound candidates (cave.c). Loops toggle with A; "use as roar" rows set the cave's roar for this
   session. */
BLOB_FN(int, cave_audition, u32, int, int);
BLOB_VAR(u32, cave_roar_id);
#define cave_roar_id (v_cave_roar_id.get())
BLOB_FN(int, cave_music_step);
BLOB_FN(int, cave_music_pct);
struct CaveSnd {
    u32 id;
    u8 loop;
    const char *row, *name;
};
const CaveSnd cave_snd[] = {
    {0x100077e, 1, "Heavy rain (loop)", "SE_ENV_RAIN_HEAVY"},
    {0x100077d, 1, "Rain (loop)", "SE_ENV_RAIN"},
    {0x100079c, 1, "Sea, indoors (loop)", "SE_ENV_SEA_IND"},
    {0x1000786, 1, "Town waterfall (loop)", "SE_ENV_WATERFALL"},
    {0x1000781, 1, "River (loop)", "SE_ENV_RIVER"},
    {0x1000741, 0, "Water step L (drip)", "SE_ACT_WALK_L_WATER"},
    {0x1000742, 0, "Water step R (drip)", "SE_ACT_WALK_R_WATER"},
    {0x100076e, 0, "Land in water", "SE_ACT_LAND_WATER"},
    {0x100075d, 0, "Jump into water", "SE_ACT_JUMP_WATER"},
    {0x10008b7, 0, "Leaky bucket", "SE_FUR_LEAK_BUCKET"},
    {0x10000e2, 1, "Cave music (loop)", "Waterfall Room ost"},
};
#define CAVE_SND_N static_cast<int>(sizeof cave_snd / sizeof cave_snd[0])
int cavesnd_count() {
    return CAVE_SND_N + 4;
}
void cavesnd_label(int i, P<u16> o, int cap) {
    if (i == CAVE_SND_N + 3) { /* the cave music's volume (A: the next step) */
        int p = cave_music_pct();
        std::string t;
        if (p >= 100) {
            t += static_cast<char>('0' + p / 100);
        }
        if (p >= 10) {
            t += static_cast<char>('0' + p / 10 % 10);
        }
        t += static_cast<char>('0' + p % 10);
        t += '%';
        put(o, cap, "Music volume: ");
        put_text(o, cap, t, true);
        return;
    }
    if (i < CAVE_SND_N) {
        put(o, cap, cave_snd[i].row);
        cat(o, cap, "  ");
        put_text(o, cap, hex_id(cave_snd[i].id), true);
        return;
    }
    static const char* const use[] = {"Use heavy rain as roar", "Use rain as roar", "Use indoor sea as roar"};
    put(o, cap, use[i - CAVE_SND_N]);
}
int cavesnd_choose(int i) {
    if (i == CAVE_SND_N + 3) {
        cave_music_step();
        status("Music volume changed.");
        return VUI_STAY;
    }
    if (i >= CAVE_SND_N) {
        cave_roar_id = cave_snd[i - CAVE_SND_N].id;
        status("Next visit uses that roar.");
        return VUI_STAY;
    }
    int on = cave_audition(cave_snd[i].id, cave_snd[i].loop, i);
    status(cave_snd[i].loop && !on ? "Stopped." : cave_snd[i].name);
    return VUI_STAY;
}

PAGE_ROWS(bells, "Wallet: +10,000", "Wallet: +99,999", "Bank: +1,000,000", "Bank: empty it")
int bells_choose(int i) {
    give_bells(i);
    status(i == 3 ? "Bank emptied." : "Bells added.");
    return VUI_STAY;
}

/* stock pieces to judge as the sell box: into the pockets, to set down outside */
PAGE_ROWS(boxes, "Zen barrel", "Wood display stand", "Keg (lying down)", "Wooden bucket", "Exotic chest", "Barrel",
          "Wooden box")
int boxes_choose(int i) {
    static const u16 id[] = {0x2f8e, 0x2fae, 0x2b4a, 0x2eda, 0x29e8, 0x2b49, 0x2c7a};
    Local<u16[2]> it;
    P<u8> p = save_selected();
    item_make(it, id[i]);
    int ok = p && save_block_ok(p + 0x55A6) && give_pockets(p + 0x6BD0, it, 0, 1);
    status(ok ? "In your pockets." : "Pockets are full.");
    return VUI_STAY;
}

/* looks: changed at once on the player (top screen); the eye shape shows when the Looks page is left */
PORT_VAR(int, pg_look_attr); /* (the C code's static look_attr) */
#define pg_look_attr (v_pg_look_attr.get())
const char* const look_names[] = {"Hair style", "Hair color", "Eye color", "Skin tone", "Eye shape"};
int looks_count() {
    return 5;
}
void looks_label(int i, P<u16> o, int cap) {
    put(o, cap, look_names[i]);
    if (i == 3) {
        cat(o, cap, "...");
    }
}
int looks_choose(int i) {
    pg_look_attr = i;
    vui_push(PG(i == 3 ? "PG_SKIN" : "PG_LOOK_STEP"), 0);
    return VUI_STAY;
}
void looks_leave() {
    P<u8> pl = player_get_local(4, 0);
    if (vins.face_dirty && pl) {
        vins.face_dirty = 0;
        looks_reload(pl);
    }
}
PAGE_ROWS(step, "Next", "Previous")
void step_title(P<u16> o, int cap) {
    put(o, cap, look_names[pg_look_attr]);
    if (pg_look_attr == 4) {
        cat(o, cap, " (shows when you go back)");
    }
}
int step_choose(int i) {
    P<u8> pl = player_get_local(4, 0);
    if (!pl || looks_busy(pl)) {
        status("One moment...");
        return VUI_STAY;
    }
    looks_step(pl, pg_look_attr, i == 0 ? 1 : -1);
    if (pg_look_attr == 4) {
        vins.face_dirty = 1;
    }
    return VUI_STAY;
}
PAGE_ROWS(skin, "Lightest", "Light", "Medium", "Dark", "Darkest", "Paint: white", "Paint: green", "Paint: blue",
          "Paint: violet")
int skin_choose(int i) {
    static const u8 shade[9] = {0, 4, 8, 12, 15, 0x10, 0x20, 0x30, 0x40}; /* as Isabelle's menu; then the body paints */
    P<u8> pl = player_get_local(4, 0);
    if (!pl || looks_busy(pl)) {
        status("One moment...");
        return VUI_STAY;
    }
    looks_set(pl, 3, shade[i]);
    status("Skin tone set.");
    return VUI_STAY;
}

PORT_VAR(int, speed_now); /* 0 normal .. 3 fastest */
#define speed_now (v_speed_now.get())
const char* const speed_rows[] = {"Normal", "Fast (1.5x)", "Faster (2x)", "Fastest (3x)"};
int speed_count() {
    return 4;
}
void speed_label(int i, P<u16> o, int cap) {
    put(o, cap, speed_rows[i]);
    if (i == speed_now) {
        cat(o, cap, "  <");
    }
}
int speed_choose(int i) {
    static const u8 mult[4] = {2, 3, 4, 6};
    speed_set(mult[i]);
    speed_now = i;
    status("Speed set.");
    return VUI_STAY;
}

BLOB_VAR(int, fp_on); /* fpcam.c */
#define fp_on (v_fp_on.get())
BLOB_VAR(int, fp_fov);
#define fp_fov (v_fp_fov.get())
BLOB_VAR(int, style_strength); /* dpages.c: pattern styles */
#define style_strength (v_style_strength.get())
#define STYLE_STRENGTH_ROW 5
#define HFPS_ROW 6
#define HFPS_AHEAD_ROW 7
BLOB_VAR(int, hfps_on); /* hfps.c */
#define hfps_on (v_hfps_on.get())
BLOB_VAR(int, hfps_ahead);
#define hfps_ahead (v_hfps_ahead.get())
BLOB_VAR(int, fish_aim_on); /* fish.c */
#define fish_aim_on (v_fish_aim_on.get())
BLOB_VAR(int, fish_mark_n);
#define fish_mark_n (v_fish_mark_n.get())
BLOB_FN(P<const char>, fish_mark_name);
BLOB_FN(void, fish_mark_step, int);
#define FISH_ROW 8
#define FISH_MARK_ROW 9
#define FISH_BRIGHT_ROW 10
#define ZOOM_ROW 11 /* camera zoom (port_fpcam.cpp): for looking at faces up close */
#define HFPS_PARTS_ROW 12 /* hfps.cpp: one carry off at a time (finding what hides the encyclopedia's fish) */
#define FTR_COUNT_ROW 13 /* how many furniture pieces the town has (read only; the user 2026-11-19) */
const int kZoomSteps[] = {1, 2, 3, 4, 6, 8};
/* The furniture pieces standing in this room (the actor slot table, ftr_limit.cpp) and the room's limit
   (FUN_005b42fc: 200 in town). */
int ftr_here(int* limit) {
    *limit = FN(0x5b42fc, int, int)(FN(0x2f74c8, int)());
    int n = 0;
    for (u32 i = 0; i < FTR_SLOT_MAX; i++) {
        n += *P<u32>(FTR_SLOTS + i * 4) != 0;
    }
    return n;
}
int toggles_count() {
    return 14;
}
void toggles_label(int i, P<u16> o, int cap) {
    static const char* const nm[14] = {"Tan timer",     "Walk through walls", "Town music",         "First person",
                                       "First person FOV", "Style strength",  "60 fps (test)",      "60 fps model step",
                                       "Aim fishing rod",  "Aim mark",        "Aim mark brightness", "Camera zoom",
                                       "60 fps parts",     "Furniture in town"};
    put(o, cap, nm[i]);
}
void toggles_value(int i, P<u16> o, int cap) {
    if (i == FTR_COUNT_ROW) {
        if (!village()) {
            put(o, cap, "not in town");
            return;
        }
        int limit = 0;
        const int n = ftr_here(&limit);
        o[0] = 0;
        vui_cat_n(o, cap, n);
        cat(o, cap, " / ");
        vui_cat_n(o, cap, limit);
        return;
    }
    if (i == HFPS_PARTS_ROW) {
        static const char* const parts[4] = {"all", "no camera", "no models", "no UI"};
        put(o, cap, parts[HfpsSkip() & 3]);
        return;
    }
    if (i == ZOOM_ROW) {
        if (CamZoom() <= 1) {
            put(o, cap, "OFF");
        } else {
            o[0] = 0;
            vui_cat_n(o, cap, CamZoom());
            cat(o, cap, "x");
        }
        return;
    }
    if (i == FISH_MARK_ROW) {
        vui_put(o, cap, fish_mark_name());
        return;
    }
    if (i == FISH_BRIGHT_ROW) {
        o[0] = 0;
        vui_cat_n(o, cap, fish_mark_n);
        cat(o, cap, "x");
        return;
    }
    if (i == FISH_ROW) {
        put(o, cap, fish_aim_on ? "ON" : "OFF");
        return;
    }
    if (i == 4) {
        o[0] = 0;
        vui_cat_n(o, cap, fp_fov);
        cat(o, cap, " deg");
        return;
    }
    if (i == STYLE_STRENGTH_ROW) {
        o[0] = 0;
        vui_cat_n(o, cap, style_strength);
        cat(o, cap, "%");
        return;
    }
    if (i == HFPS_AHEAD_ROW) {
        o[0] = 0;
        vui_cat_n(o, cap, hfps_ahead);
        cat(o, cap, "%");
        return;
    }
    if (i == 2) { /* the music volume: a bar of 10 */
        int k = 0;
        for (; k < 10 && k < cap - 1; k++) {
            o[k] = k < music_vol ? '|' : '.';
        }
        o[k] = 0;
        return;
    }
    int on = i == HFPS_ROW ? hfps_on : i == 0 ? !(vins.flags & DBG_NO_TAN) : i == 1 ? (vins.flags & DBG_NOCLIP) != 0 : fp_on;
    put(o, cap, on ? "ON" : "OFF");
}
int toggles_choose(int i) {
    if (i == FTR_COUNT_ROW) {
        return VUI_STAY; /* (read only) */
    }
    if (i == 0) {
        vins.flags ^= DBG_NO_TAN;
    } else if (i == 1) {
        vins.flags ^= DBG_NOCLIP;
    } else if (i == 3) {
        fp_on = !fp_on;
    } else if (i == 4) {
        fp_fov = 30; /* A: back to the default */
    } else if (i == STYLE_STRENGTH_ROW) {
        style_strength = 60; /* A: back to the default */
    } else if (i == HFPS_ROW) {
        hfps_on = !hfps_on;
    } else if (i == HFPS_AHEAD_ROW) {
        hfps_ahead = 50; /* A: back to the default */
    } else if (i == FISH_ROW) {
        fish_aim_on = !fish_aim_on;
    } else if (i == FISH_MARK_ROW) {
        fish_mark_step(1);
    } else if (i == FISH_BRIGHT_ROW) {
        fish_mark_n = fish_mark_n % 3 + 1; /* A: 1x, 2x, 3x */
    } else if (i == HFPS_PARTS_ROW) {
        SetHfpsSkip(HfpsSkip() + 1); /* A: the next */
    } else if (i == ZOOM_ROW) {
        SetCamZoom(CamZoom() > 1 ? 1 : 3); /* A: off / 3x; left and right step through the zooms */
    } else {
        music_vol = music_vol ? 0 : 10; /* A: off / full */
    }
    return VUI_STAY;
}
int toggles_adjust(int i, int dir) {
    if (i == FTR_COUNT_ROW) {
        return 0;
    }
    if (i == HFPS_PARTS_ROW) {
        SetHfpsSkip(HfpsSkip() + (dir > 0 ? 1 : 3));
        return 1;
    }
    if (i == FISH_MARK_ROW) {
        fish_mark_step(dir);
        return 1;
    }
    if (i == FISH_BRIGHT_ROW) {
        int v = fish_mark_n + dir;
        if (v < 1 || v > 3) {
            return 0;
        }
        fish_mark_n = v;
        return 1;
    }
    if (i == ZOOM_ROW) {
        const int n = static_cast<int>(sizeof(kZoomSteps) / sizeof(kZoomSteps[0]));
        int k = 0;
        while (k < n - 1 && kZoomSteps[k] < CamZoom()) {
            k++;
        }
        k += dir;
        if (k < 0 || k >= n) {
            return 0;
        }
        SetCamZoom(kZoomSteps[k]);
        return 1;
    }
    if (i == STYLE_STRENGTH_ROW) { /* 0 none .. 200, 100 being the strength before the 15% cut */
        int v = style_strength + dir * 5;
        style_strength = v < 0 ? 0 : v > 200 ? 200 : v;
        return 1;
    }
    if (i == HFPS_AHEAD_ROW) { /* 0 stays put .. 400 far too far, to see that it does anything */
        int v = hfps_ahead + dir * 25;
        hfps_ahead = v < 0 ? 0 : v > 400 ? 400 : v;
        return 1;
    }
    if (i == 4) { /* FOV: 5 degrees a step */
        int v = fp_fov + dir * 5;
        if (v < 15 || v > 30) {
            return 0; /* wider breaks the top screen's display */
        }
        fp_fov = v;
        return 1;
    }
    if (i != 2) {
        toggles_choose(i);
        return 1;
    }
    int v = music_vol + dir;
    if (v < 0 || v > 10) {
        return 0;
    }
    music_vol = v;
    return 1;
}

/* friendship: the residents, then one of them */
BLOB_FN(void, vil_name, P<u8>, P<u16>, int); /* friend.c */
PORT_VAR(int[10], res_slots);
#define res_slots (v_res_slots.get())
int residents() {
    int n = 0;
    for (int k = 0; k < 10; k++) {
        if (fr_vil(k)) {
            res_slots[n++] = k;
        }
    }
    return n;
}
void friends_label(int i, P<u16> o, int cap) {
    vil_name(fr_vil(res_slots[i]), o, cap);
}
void friends_value(int i, P<u16> o, int cap) {
    int f = fr_get(fr_vil(res_slots[i]));
    o[0] = 0;
    if (f < 0) {
        put(o, cap, "not met");
    } else {
        vui_cat_n(o, cap, f);
    }
}
int friends_choose(int i) {
    fr_slot = res_slots[i];
    vui_push(PG("PG_FRIEND_ONE"), 0);
    return VUI_STAY;
}
void one_title(P<u16> o, int cap) {
    P<u8> v = fr_vil(fr_slot);
    int f = fr_get(v);
    if (!v) {
        put(o, cap, "They have moved away.");
        return;
    }
    vil_name(v, o, cap);
    if (f < 0) {
        cat(o, cap, " hasn't met you yet.");
    } else {
        cat(o, cap, ": ");
        vui_cat_n(o, cap, f);
        cat(o, cap, " / 255");
    }
}
int one_count() {
    P<u8> v = fr_vil(fr_slot);
    return v && fr_get(v) >= 0 ? 4 : 0;
}
PAGE_ROWS(levels, "Max (255)", "Best friends (200)", "Friends (100)", "Strangers (0)")
int one_choose(int i) {
    static const u8 lv[4] = {255, 200, 100, 0};
    P<u8> v = fr_vil(fr_slot);
    if (v && fr_set(v, lv[i])) {
        status("Friendship set.");
    }
    return VUI_STAY;
}

/* the villager chat through Claude, for testing (the user's request, 2026-11-09): a letter now, a villager comes over */
BLOB_FN(int, ai_letter_now, P<u8>); /* aichat.c */
BLOB_FN(int, approach_force, P<u8>); /* kiss.c */
PAGE_ROWS(chat, "A letter from...", "Call a villager over")
int chat_choose(int i) {
    if (i == 0) {
        vui_push(PG("PG_LETTER"), 0);
        return VUI_STAY;
    }
    if (approach_force(player_get_local(4, 0))) {
        return VUI_CLOSE; /* stand still: someone's on the way */
    }
    status("Nobody close enough (2-12 tiles).");
    return VUI_STAY;
}
int letter_choose(int i) {
    status(ai_letter_now(fr_vil(res_slots[i])) ? "Writing: check your mailbox soon." : "The chat isn't on.");
    return VUI_STAY;
}

/* the relationships (port_kiss.cpp; the user's request, 2026-11-16). The "Nearest" rows happen once the box is shut
   and the player stands free in town (within 30 s), on the nearest villager free to do it. */
PAGE_ROWS(love, "Partners (switch on / off)...", "Nearest: they confess to you", "Nearest: you confess to them",
          "Nearest: comes over for a hug", "Nearest: comes over for a kiss", "Nearest: comes over for a cheek kiss",
          "Nearest: hug now", "Nearest: kiss now", "Nearest: cheek kiss now", "Nearest: love letter now",
          "Partners come over", "Forget letters and no's")
/* each row's LoveDebug action (port.h); 0: the row does its own thing. The cheek kiss's work indoors too. */
const int love_acts[] = {0, 1, 2, 3, 4, 9, 5, 6, 10, 8, 0, 0};
#define LOVE_OFTEN_ROW 10
#define LOVE_FORGET_ROW 11
void love_value(int i, P<u16> o, int cap) {
    o[0] = 0;
    if (i == LOVE_OFTEN_ROW) {
        put(o, cap, LoveOften(0) ? "every 10 s" : "now and then");
    }
}
int love_choose(int i) {
    if (i == 0) {
        vui_push(PG("PG_LOVERS"), 0);
        return VUI_STAY;
    }
    if (i == LOVE_OFTEN_ROW) {
        LoveOften(1);
        return VUI_STAY;
    }
    if (i == LOVE_FORGET_ROW) {
        LoveClearPending();
        status("Letters and no's forgotten.");
        return VUI_STAY;
    }
    const int act = love_acts[i];
    if (act != 9 && act != 10 && !village()) {
        status("Only in town, outdoors.");
        return VUI_STAY;
    }
    LoveDebug(act);
    return VUI_CLOSE;
}
void lovers_value(int i, P<u16> o, int cap) {
    P<u8> v = fr_vil(res_slots[i]);
    o[0] = 0;
    const int p = v ? LovePending(v) : 0;
    put(o, cap, !v ? "" : LovePartner(v) ? "partner" : p == 1 ? "letter out" : p == 2 ? "said no" : fr_get(v) >= 200 ? "best friend" : "");
}
int lovers_choose(int i) {
    P<u8> v = fr_vil(res_slots[i]);
    if (!v) {
        return VUI_STAY;
    }
    const int on = !LovePartner(v);
    LoveSetPartner(v, on);
    if (on) {
        status("Partners now (with a pet name).");
    } else {
        status("Not partners now (old nickname back).");
    }
    return VUI_STAY;
}

/* Items and letters (the user's request, 2026-11-16). The selected player's block (*0xAAF14C): pockets +0x6BD0 (16 slots, FUN_00724424; empty = item
   0x7ffe), letters +0x7008 (10 x 0x280). Their mailbox: town FUN_002fb918() + 0x2058 + player index * 0x1b88 (FUN_001df274;
   10 x 0x280; the index: the block's place after save FUN_002fb328() + 0xa0, 0xa480 apart, as FUN_00309fbc). A letter
   slot is cleared with the game's own FUN_002ff368 (empty = mail + 0x270 & 7 == 0, FUN_00758104). */
PAGE_ROWS(items, "Sable's roller letter again", "Empty my pockets", "Empty my letters and mailbox")
P<u8> items_player() {
    return P<u8>(U32(0xAAF14C).get());
}
int items_clear_letters(P<u8> at) {
    int n = 0;
    for (int i = 0; i < 10; i++) {
        P<u8> m = at + static_cast<u32>(i) * 0x280u;
        if (m[0x270] & 7) {
            n++;
        }
        FN(0x2ff368, int, P<u8>)(m);
    }
    return n;
}
int items_choose(int i) {
    P<u8> p = items_player();
    if (!p) {
        status("No player loaded.");
        return VUI_STAY;
    }
    if (i == 0) {
        const int r = RollerDebugLetter();
        status(r == 1 ? "Sable's letter is in your mailbox." : r == 2 ? "Your mailbox is full." : "No pattern roller in this mod set.");
        return VUI_STAY;
    }
    if (i == 1) {
        int n = 0;
        for (int s = 0; s < 16; s++) {
            P<u32> it = FN(0x724424, P<u32>, P<u8>, int, int)(p + 0x6BD0, s, 0);
            if (it && (*it & 0x7fff) != 0x7ffe) {
                *it = 0x7ffe;
                n++;
            }
        }
        std::string s = "Pockets emptied (" + std::to_string(n) + " items).";
        status(s.c_str());
        return VUI_STAY;
    }
    const u32 save = FN(0x2fb328, P<u8>)().a;
    const u32 blk = p.a;
    int n = items_clear_letters(p + 0x7008);
    if (save && blk >= save + 0xa0 && (blk - save - 0xa0) % 0xa480 == 0 && (blk - save - 0xa0) / 0xa480 < 4) {
        const u32 idx = (blk - save - 0xa0) / 0xa480;
        P<u8> town = FN(0x2fb918, P<u8>)();
        if (town) {
            n += items_clear_letters(town + 0x2058 + idx * 0x1b88u);
        }
    }
    std::string s = "Letters and mailbox emptied (" + std::to_string(n) + " letters).";
    status(s.c_str());
    return VUI_STAY;
}

/* custom content: animations, villagers */
BLOB_FN(P<const char>, canim_name, int);
BLOB_FN(P<const u16>, cvil_name, int);
BLOB_FN(int, cvil_status, int);
BLOB_FN(int, cvil_town_full);
PAGE_ROWS(custom, "Animations...", "Villagers...")
int custom_choose(int i) {
    vui_push(PG(i ? "PG_VILS" : "PG_ANIMS"), 0);
    return VUI_STAY;
}
int anims_count() {
    return canim_count;
}
void anims_label(int i, P<u16> o, int cap) {
    vui_put(o, cap, canim_name(i));
}
void anims_title(P<u16> o, int cap) {
    put(o, cap, canim_count ? "Play which? (walk to stop a loop)" : "No custom animations (Vins/Anim)");
}
int anims_choose(int i) {
    anim_pick = i;
    return close_then(PEND_ANIM, 0, 0);
}
int vils_count() {
    return cvil_count;
}
void copy_name(P<const u16> n, P<u16> o, int cap, int most) {
    int k = 0;
    for (; n && n[k] && k < most && k < cap - 1; k++) {
        o[k] = n[k];
    }
    o[k] = 0;
}
void vils_label(int i, P<u16> o, int cap) {
    P<const u16> n = cvil_name(i);
    int st = cvil_status(i);
    copy_name(n, o, cap, 20);
    if (st) {
        cat(o, cap, st == 1 ? " (in town)" : st == 2 ? " (moving in)" : " (camping)");
    }
}
void vils_title(P<u16> o, int cap) {
    put(o, cap, cvil_count ? "Which one should move in?" : "No custom villagers (Npc/Custom)");
}
int vils_choose(int i) {
    cv_pick = i;
    vui_push(PG("PG_WHO"), 0);
    return VUI_STAY;
}
BLOB_FN(int, res_add_custom, int, P<u16>); /* villagers.c */
int who_plot() { /* room in town: move in now / the plot first */
    return !cvil_town_full();
}
int who_count_() { /* campsite, now, plot, the residents */
    return 1 + 2 * who_plot() + residents();
}
void who_label(int i, P<u16> o, int cap) {
    if (i == 0) {
        put(o, cap, "The campsite (today)");
        return;
    }
    i--;
    if (who_plot()) {
        if (i == 0) {
            put(o, cap, "Move in now (house here)");
            return;
        }
        if (i == 1) {
            put(o, cap, "The empty plot (tomorrow)");
            return;
        }
        i -= 2;
    }
    vil_name(fr_vil(res_slots[i]), o, cap);
}
void who_title(P<u16> o, int cap) {
    put(o, cap, who_plot() ? "Where should they go?" : "Campsite, or who moves out?");
}
int who_choose(int i) {
    static const char* const res[8] = {"Done! Go in and out of a building.", "That species is all in use.",
                                       "That didn't work.", "They move in tomorrow. Save first!",
                                       "Someone is already moving in.", "They're already here.",
                                       "This town has no campsite yet.", "Camping! Save, quit and load to see."};
    static const char* const now[7] = {"Moved in! Go in and out of a building.", "Only in town, standing outside.",
                                       "Too close to another building.", "Too close to the edge of town.",
                                       "No room for that.", "They're already here.", "That species is all in use."};
    int plot = who_plot(), r;
    residents();
    if (plot && i == 1) { /* house where the player stands (on its path) */
        Local<u16> other;
        r = res_add_custom(cv_pick, other);
        status(r >= 0 && r <= 6 ? now[r] : now[4]);
        return r == 0 ? VUI_BACK : VUI_STAY;
    }
    if (i == 0) {
        r = cvil_camp(cv_pick);
        if (r == 0) {
            r = 7;
        }
    } else if (plot && i == 2) {
        r = cvil_plan(cv_pick);
        if (r == 0) {
            r = 3;
        }
    } else {
        r = cvil_replace(cv_pick, res_slots[i - 1 - 2 * plot]);
    }
    status(r >= 0 && r <= 7 ? res[r] : res[2]);
    return VUI_BACK; /* back to the list (its status shows the result) */
}

/* residents: the ten slots (who lives there, home or out), what to do with one, who moves into an empty one.
   Changes show after a trip into a building (the town is built when it loads). villagers.c does the work. */
BLOB_FN(u16, res_id, int);
BLOB_FN(int, res_home, int);
BLOB_FN(int, res_move_house, int, P<u16>);
BLOB_FN(int, res_add, u32, P<u16>);
BLOB_FN(int, res_remove, int);
BLOB_FN(void, res_where, int, int);
BLOB_FN(int, res_candidates, P<u16>, int);
BLOB_FN(P<const char>, res_species, u32);
BLOB_FN(void, vil_name_id, u32, P<u16>, int); /* friend.c */
PORT_VAR(int, res_slot); /* the slot picked on the list */
#define res_slot (v_res_slot.get())
PORT_VAR(u16[480], res_cand); /* custom villagers first (0x8000 | index), then stock IDs */
#define res_cand (v_res_cand.get())
PORT_VAR(int, res_ncand);
#define res_ncand (v_res_ncand.get())
const char* const res_err[7] = {"Done! Go in and out of a building.", "Only in town, standing outside.",
                                "Too close to another building.", "Too close to the edge of town.",
                                "No room for that.", "They already live here.", "That isn't a villager."};
int res_count() { /* 10 slots, then everyone home / out */
    return 12;
}
void res_label(int i, P<u16> o, int cap) {
    if (i == 10) {
        put(o, cap, "Everyone home");
        return;
    }
    if (i == 11) {
        put(o, cap, "Everyone outside");
        return;
    }
    u16 id = res_id(i);
    if (id == 0xffff) {
        put(o, cap, "(empty)");
        return;
    }
    vil_name_id(id, o, cap);
}
void res_value(int i, P<u16> o, int cap) {
    o[0] = 0;
    if (i < 10 && res_id(i) != 0xffff) {
        put(o, cap, res_home(i) ? "home" : "out");
    }
}
int res_choose(int i) {
    if (i >= 10) {
        res_where(-1, i == 10);
        status(res_err[0]);
        return VUI_STAY;
    }
    res_slot = i;
    if (res_id(i) == 0xffff) {
        res_ncand = 0;
        for (int c = 0; c < cvil_count && res_ncand < 64; c++) {
            if (!cvil_status(c)) {
                res_cand[res_ncand++] = static_cast<u16>(0x8000 | c);
            }
        }
        res_ncand += res_candidates(GuestOf(&res_cand[res_ncand]), 480 - res_ncand);
        vui_push(PG("PG_RES_ADD"), 0);
    } else {
        vui_push(PG("PG_RES_ONE"), 0);
    }
    return VUI_STAY;
}
PAGE_ROWS(rone, "Send home", "Send outside", "Move house here", "Move out now...")
void rone_title(P<u16> o, int cap) {
    u16 id = res_id(res_slot);
    if (id == 0xffff) {
        put(o, cap, "Nobody lives here now.");
        return;
    }
    vil_name_id(id, o, cap);
    cat(o, cap, res_home(res_slot) ? " (at home)" : " (out)");
}
int rone_choose(int i) {
    Local<u16> other;
    if (res_id(res_slot) == 0xffff) {
        return VUI_BACK;
    }
    if (i <= 1) {
        res_where(res_slot, i == 0);
        status(res_err[0]);
        return VUI_STAY;
    }
    if (i == 2) { /* stand where the path to the door should be */
        int r = res_move_house(res_slot, other);
        status(r >= 0 && r <= 6 ? res_err[r] : res_err[4]);
        return VUI_STAY;
    }
    vui_push(PG("PG_RES_BYE"), 0);
    return VUI_STAY;
}
PAGE_ROWS(rbye, "No, keep them", "Yes, they leave now")
int rbye_choose(int i) {
    if (i == 1) {
        res_remove(res_slot);
        status("They've gone. Go in and out of a building.");
        return VUI_BACK;
    }
    return VUI_BACK;
}
int radd_count() {
    return res_ncand;
}
void radd_label(int i, P<u16> o, int cap) {
    u16 c = res_cand[i];
    if (!(c & 0x8000)) {
        vil_name_id(c, o, cap);
        return;
    }
    copy_name(cvil_name(c & 0x7fff), o, cap, 0x7fffffff);
}
void radd_value(int i, P<u16> o, int cap) {
    if (res_cand[i] & 0x8000) {
        put(o, cap, "custom");
    } else {
        vui_put(o, cap, res_species(res_cand[i]));
    }
}
int radd_choose(int i) {
    Local<u16> other;
    u16 c = res_cand[i];
    int r = c & 0x8000 ? res_add_custom(c & 0x7fff, other) : res_add(c, other);
    status(r >= 0 && r <= 6 ? res_err[r] : res_err[4]);
    return r == 0 ? VUI_BACK : VUI_STAY;
}

/* the menu box's features, to try out: tabs (L / R or a tap), values (Left / Right), greyed rows, a long list, pages,
   status lines */
PORT_VAR_INIT(int, ut_num, 5);
#define ut_num (v_ut_num.get())
PORT_VAR(int, ut_fruit);
#define ut_fruit (v_ut_fruit.get())
PORT_VAR_INIT(int, ut_on, 1);
#define ut_on (v_ut_on.get())
PORT_VAR_INIT(int, ut_vol, 6);
#define ut_vol (v_ut_vol.get())
const char* const ut_fruits[] = {"Apple", "Cherry", "Orange", "Peach", "Pear", "Coconut"};
PAGE_ROWS(utv, "Number", "Fruit", "Switch", "Volume", "Greyed out")
void utv_value(int i, P<u16> o, int cap) {
    o[0] = 0;
    if (i == 0) {
        vui_cat_n(o, cap, ut_num);
    } else if (i == 1) {
        put(o, cap, ut_fruits[ut_fruit]);
    } else if (i == 2) {
        put(o, cap, ut_on ? "ON" : "OFF");
    } else if (i == 3) {
        for (int k = 0; k < 10 && k < cap - 1; k++) {
            o[k] = k < ut_vol ? '|' : '.';
        }
        o[10] = 0;
    } else {
        put(o, cap, "--");
    }
}
int utv_adjust(int i, int dir) {
    if (i == 0) {
        ut_num += dir;
        if (ut_num < 0) {
            ut_num = 99;
        }
        if (ut_num > 99) {
            ut_num = 0;
        }
    } else if (i == 1) {
        int n = 6;
        ut_fruit = (ut_fruit + dir + n) % n;
    } else if (i == 2) {
        ut_on = !ut_on;
    } else if (i == 3) {
        ut_vol += dir;
        if (ut_vol < 0) {
            ut_vol = 0;
        }
        if (ut_vol > 10) {
            ut_vol = 10;
        }
    } else {
        return 0;
    }
    return 1;
}
int utv_enabled(int i) {
    return i != 4;
}
int utv_choose(int i) {
    if (i == 2) {
        ut_on = !ut_on;
        return VUI_STAY;
    }
    status(i == 0 ? "A on a number: nothing. Use Left/Right." : "Left / Right change values.");
    return VUI_STAY;
}
int utl_count() {
    return 40;
}
void utl_label(int i, P<u16> o, int cap) {
    put(o, cap, "Item ");
    if (i < 9) {
        cat(o, cap, "0");
    }
    vui_cat_n(o, cap, i + 1);
}
void utl_value(int i, P<u16> o, int cap) {
    o[0] = 0;
    vui_cat_n(o, cap, (i * 37 + 11) % 1000);
    cat(o, cap, " Bells");
}
int utl_choose(int i) {
    (void)i;
    status("You picked an item.");
    return VUI_STAY;
}
PAGE_ROWS(utp, "A deeper page...", "Show a status line", "Close the box")
int utp_choose(int i) {
    if (i == 0) {
        vui_push(PG("PG_UT_DEEP"), 0);
        return VUI_STAY;
    }
    if (i == 1) {
        status("Hello from the status line!");
        return VUI_STAY;
    }
    return VUI_CLOSE;
}
PAGE_ROWS(utd, "Back (or press B)", "Close the box")
int utd_choose(int i) {
    return i ? VUI_CLOSE : VUI_BACK;
}
int ut_none() {
    return 0;
}

/* after a search that found items both views can show */
PAGE_ROWS(where, "Catalog (3D)", "Item grid (all)")
int where_choose(int i) {
    return close_then(PEND_GIVE, i ? 0x89 : 0x7C, 1);
}

/* What the Interact menu's buttons do (port_interact.cpp ACT_*), with the villager held since the Interact tap. */
PORT_VAR(int, int_act_v);
#define int_act (v_int_act_v.get())
void interact_act(P<u8> pl, int act) {
    P<u8> inpc = P<u8>(interact_npc), ivil = P<u8>(interact_vil);
    switch (act) {
    case ACT_PET:
        pet_begin(inpc, ivil);
        break;
    case ACT_KISS:
        kiss_begin(inpc, ivil);
        break;
    case ACT_HUG:
        HugBegin(inpc, ivil);
        break;
    case ACT_CONFESS: /* its answer in its own talk (port_kiss.cpp, the relationships) */
        LoveConfess(inpc, ivil);
        break;
    case ACT_COMPLIMENT:
        hold_handoff();
        if (hangout_set(inpc, ivil, 3)) {
            vins.menu = M_HANG;
            vins.timer = 0;
        }
        break;
    case ACT_MINE:
    case ACT_THEIRS:
        if (!hangout_hour_ok()) {
            show(pl, MSG_HANG_LATE);
            vins.menu = M_STATUS;
        } else if (!hangout_check(inpc, act == ACT_THEIRS)) {
            show(pl, MSG_HANG_NO);
            vins.menu = M_STATUS;
        } else {
            hold_handoff();
            if (hangout_set(inpc, ivil, act == ACT_THEIRS)) {
                vins.menu = M_HANG;
                vins.timer = 0;
            }
        }
        break;
    case ACT_WALK: /* town only (the walk borrows the visit's following) */
        if (!hangout_hour_ok()) {
            show(pl, MSG_HANG_LATE);
            vins.menu = M_STATUS;
        } else if (!village() || !WalkOk(inpc)) { /* (rain or not) */
            show(pl, MSG_HANG_NO);
            vins.menu = M_STATUS;
        } else {
            hold_handoff();
            if (hangout_set(inpc, ivil, 2)) {
                vins.menu = M_HANG;
                vins.timer = 0;
            }
        }
        break;
    case ACT_GIVE: /* "what is it?", then the pockets (kiss.c, wear.c) */
        if (!wear_has_tops()) {
            hold_release();
            show(pl, MSG_NO_CLOTHES);
            vins.menu = M_STATUS;
        } else {
            hang_start(inpc, ivil, 4);
        }
        break;
    default:
        hold_release();
        break;
    }
}

void menu_tick(P<u8> pl) {
    switch (vins.menu) {
    case M_REQ:
        if (free_to_show(pl)) {
            show(pl, MSG_MENU);
            vins.menu = M_WAIT;
        } else if (++vins.timer > 120) {
            vins.menu = M_IDLE;
        }
        break;
    case M_WAIT: {
        if (!window_done(pl)) {
            break;
        }
        int s = vins.sel;
        vins.menu = M_IDLE;
        P<u8> inpc = P<u8>(interact_npc), ivil = P<u8>(interact_vil);
        if (vins.shown == MSG_MENU) {
            switch (s) {
            case 0:
                open_giver(0x89, 0);
                break;
            case 1:
                open_giver(0x7C, 0);
                break;
            case 2:
                open_giver(0x61, 0); /* keyboard; see M_KBD */
                break;
            case 3:
                show(pl, MSG_BELLS);
                vins.menu = M_WAIT;
                break;
            case 4:
                show(pl, MSG_MORE);
                vins.menu = M_WAIT;
                break;
            default: /* Close, or B */
                break;
            }
        } else if (vins.shown == MSG_WHERE) {
            if (s == 0) {
                open_giver(0x7C, 1);
            } else if (s == 1) {
                open_giver(0x89, 1);
            }
        } else if (vins.shown == MSG_MORE) {
            switch (s) {
            case 0:
                vins.face_dirty = 0;
                show(pl, MSG_LOOKS);
                vins.menu = M_WAIT;
                break;
            case 1:
                show(pl, MSG_SPEED);
                vins.menu = M_WAIT;
                break;
            case 2:
                show(pl, MSG_SWITCHES);
                vins.menu = M_WAIT;
                break;
            case 3:
                fr_page = 0;
                show(pl, MSG_FR_LIST);
                vins.menu = M_WAIT;
                break;
            case 4:
                show(pl, MSG_CUSTOM);
                vins.menu = M_WAIT;
                break;
            default: /* Back */
                show(pl, MSG_MENU);
                vins.menu = M_WAIT;
                break;
            }
        } else if (vins.shown == MSG_CUSTOM) {
            if (s == 0) {
                canim_page = 0;
                show(pl, MSG_ANIMS);
            } else if (s == 1) {
                cv_page = 0;
                show(pl, MSG_VLIST);
            } else {
                show(pl, MSG_MORE);
            }
            vins.menu = M_WAIT;
        } else if (vins.shown == MSG_VLIST) { /* custom villagers: pick one */
            if (s >= 0 && s < cv_shown) {
                cv_pick = cv_page * 5 + s;
                who_page = 0;
                show(pl, MSG_VWHO);
            } else if (s == cv_shown && cvil_count > (cv_page + 1) * 5) {
                cv_page++;
                show(pl, MSG_VLIST);
            } else {
                show(pl, MSG_CUSTOM);
            }
            vins.menu = M_WAIT;
        } else if (vins.shown == MSG_VWHO) { /* ... and the resident they replace */
            if (s >= 0 && s < who_count && who_map[s] == 0xfe) { /* the empty plot */
                cv_result = cvil_plan(cv_pick);
                if (cv_result == 0) {
                    cv_result = 3;
                }
                show(pl, MSG_VDONE);
                vins.menu = M_STATUS;
            } else if (s >= 0 && s < who_count && who_map[s] != 0xff) {
                cv_result = cvil_replace(cv_pick, who_map[s]);
                show(pl, MSG_VDONE);
                vins.menu = M_STATUS;
            } else if (s == who_count - 1 && who_more) {
                who_page++;
                show(pl, MSG_VWHO);
                vins.menu = M_WAIT;
            } else {
                show(pl, MSG_VLIST);
                vins.menu = M_WAIT;
            }
        } else if (vins.shown == MSG_ANIMS) { /* custom animations: play one once the window is gone */
            if (s >= 0 && s < canim_shown) {
                anim_pick = canim_page * 5 + s;
                vins.menu = M_ANIM;
                vins.timer = 0;
            } else if (s == canim_shown && canim_count > (canim_page + 1) * 5) {
                canim_page++;
                show(pl, MSG_ANIMS);
                vins.menu = M_WAIT;
            } else { /* Back */
                show(pl, MSG_CUSTOM);
                vins.menu = M_WAIT;
            }
        } else if (vins.shown == MSG_FR_LIST) { /* friendship: pick a villager */
            if (s >= 0 && s < fr_count && fr_map[s] != 0xff) {
                fr_slot = fr_map[s];
                show(pl, MSG_FR_ONE);
                vins.menu = M_WAIT;
            } else if (s == fr_count - 1) { /* More... / Back */
                int n = 0;
                for (int k = 0; k < 10; k++) {
                    if (fr_vil(k)) {
                        n++;
                    }
                }
                if ((fr_page + 1) * 5 < n) {
                    fr_page++;
                    show(pl, MSG_FR_LIST);
                } else {
                    show(pl, MSG_MORE);
                }
                vins.menu = M_WAIT;
            }
        } else if (vins.shown == MSG_FR_ONE) { /* friendship: set one villager's */
            static const u8 lv[4] = {255, 200, 100, 0};
            P<u8> v = fr_vil(fr_slot);
            if (v && fr_get(v) >= 0) {
                if (s >= 0 && s <= 3) {
                    fr_set(v, lv[s]);
                    show(pl, MSG_FR_ONE);
                    vins.menu = M_WAIT;
                } else { /* Back */
                    show(pl, MSG_FR_LIST);
                    vins.menu = M_WAIT;
                }
            } else if (s == 0) { /* Back; Done closes */
                show(pl, MSG_FR_LIST);
                vins.menu = M_WAIT;
            }
        } else if (vins.shown == MSG_SWITCHES) {
            switch (s) {
            case 0:
                vins.flags ^= DBG_NO_TAN;
                show(pl, (vins.flags & DBG_NO_TAN) ? MSG_TAN_OFF : MSG_TAN_ON);
                vins.menu = M_STATUS;
                break;
            case 1:
                vins.flags ^= DBG_NOCLIP;
                show(pl, (vins.flags & DBG_NOCLIP) ? MSG_WALLS_ON : MSG_WALLS_OFF);
                vins.menu = M_STATUS;
                break;
            case 2:
                music_vol = music_vol ? 0 : 10;
                show(pl, music_vol ? MSG_MUSIC_ON : MSG_MUSIC_OFF);
                vins.menu = M_STATUS;
                break;
            default: /* Back */
                show(pl, MSG_MORE);
                vins.menu = M_WAIT;
                break;
            }
        } else if (vins.shown == MSG_LOOKS) {
            static const u8 win[5] = {MSG_HAIR, MSG_HCOL, MSG_ECOL, MSG_TAN, MSG_FACE};
            if (s >= 0 && s <= 4) {
                vins.look_attr = s;
                vins.look_msg = win[s];
                show(pl, win[s]);
                vins.menu = M_WAIT;
            } else if (vins.face_dirty) { /* Done: show a new face */
                vins.face_dirty = 0;
                looks_reload(pl);
            }
        } else if (vins.shown == MSG_HANGOUT) { /* My place / Your place */
            if (s == 0 || s == 1) {
                if (!hangout_hour_ok()) {
                    show(pl, MSG_HANG_LATE);
                    vins.menu = M_STATUS;
                } else if (!hangout_check(inpc, s == 1)) {
                    show(pl, MSG_HANG_NO);
                    vins.menu = M_STATUS;
                } else {
                    hold_handoff();
                    if (hangout_set(inpc, ivil, s == 1)) {
                        vins.menu = M_HANG;
                        vins.timer = 0;
                    }
                }
            } else {
                hold_release(); /* Never mind */
            }
        } else if (vins.shown == MSG_INTERACT) {
            if (s == 0) {
                kiss_begin(inpc, ivil);
            } else if (s == 1) { /* Ask to hang out */
                show(pl, MSG_HANGOUT);
                vins.menu = M_WAIT;
            } else if (s == 3) { /* Compliment */
                hold_handoff();
                if (hangout_set(inpc, ivil, 3)) {
                    vins.menu = M_HANG;
                    vins.timer = 0;
                }
            } else if (s == 4) { /* Give top: "what is it?", then the pockets (kiss.c, wear.c) */
                if (!wear_has_tops()) {
                    hold_release();
                    show(pl, MSG_NO_CLOTHES);
                    vins.menu = M_STATUS;
                } else {
                    hang_start(inpc, ivil, 4);
                }
            } else if (s == 2) { /* Go for a walk: town only (the walk borrows the visit's following) */
                if (!hangout_hour_ok()) {
                    show(pl, MSG_HANG_LATE);
                    vins.menu = M_STATUS;
                } else if (!village() || !WalkOk(inpc)) { /* (rain or not) */
                    show(pl, MSG_HANG_NO);
                    vins.menu = M_STATUS;
                } else {
                    hold_handoff();
                    if (hangout_set(inpc, ivil, 2)) {
                        vins.menu = M_HANG;
                        vins.timer = 0;
                    }
                }
            } else {
                hold_release(); /* Never mind: let the villager go */
            }
        } else if (vins.shown == MSG_SPEED) {
            static const u8 mult[4] = {2, 3, 4, 6}; /* normal, 1.5x, 2x, 3x */
            if (s >= 0 && s <= 3) {
                speed_set(mult[s]);
                show(pl, MSG_SPEED_SET);
                vins.menu = M_STATUS;
            } else {
                show(pl, MSG_MORE);
                vins.menu = M_WAIT;
            }
        } else if (vins.shown == MSG_TAN && vins.look_msg == MSG_TAN) {
            static const u8 shade[5] = {0, 4, 8, 12, 15}; /* as Isabelle's menu */
            if (s >= 0 && s <= 4) {
                vins.look_value = shade[s];
                vins.look_dir = 0;
                vins.menu = M_LOOK_APPLY;
                vins.timer = 0;
            } else {
                show(pl, MSG_LOOKS);
                vins.menu = M_WAIT;
            }
        } else if (vins.shown == vins.look_msg && vins.look_msg) {
            if (s == 0 || s == 1) { /* Next / Previous: change it on the player */
                if (vins.look_attr == 4) {
                    vins.face_dirty = 1;
                }
                vins.look_dir = (s == 0) ? 1 : -1;
                vins.menu = M_LOOK_APPLY;
                vins.timer = 0;
            } else { /* Done: back to the parts list */
                show(pl, MSG_LOOKS);
                vins.menu = M_WAIT;
            }
        } else if (vins.shown == MSG_BELLS) {
            if (s >= 0 && s <= 2) {
                give_bells(s);
                show(pl, MSG_BELLS_DONE);
                vins.menu = M_STATUS;
            } else { /* Back */
                show(pl, MSG_MENU);
                vins.menu = M_WAIT;
            }
        }
        break;
    }
    case M_STATUS:
        if (window_done(pl)) {
            vins.menu = M_IDLE;
            if (vins.shown == MSG_NOTHING || vins.shown == MSG_HANG_LATE || vins.shown == MSG_HANG_NO) {
                hold_release();
            }
        }
        break;
    case M_HANG: /* hang out: talk to the villager once free */
        if (free_to_show(pl)) {
            hangout_talk();
            vins.menu = M_IDLE;
        } else if (++vins.timer > 240) {
            vins.menu = M_IDLE;
        }
        break;
    case M_GIVE:
        item_giver_step();
        break;
    case M_INT_LOAD: { /* Interact tapped: its screen loads; then the tab bar's way in (M_GIVE, c_tab_req) */
        const int st = int_ui_start();
        if (st == 2 && free_to_show(pl)) {
            open_giver(INT_TARGET, 0);
        } else if (st == 3 || ++vins.timer > 240) { /* no such screen here: the choice bubble, as before */
            int_ui_stop();
            vins.menu = M_IDLE;
            if (free_to_show(pl)) {
                show(pl, interact_kiss ? MSG_INTERACT : MSG_NOTHING);
                vins.menu = interact_kiss ? M_WAIT : M_STATUS;
            } else {
                hold_release();
            }
        }
        break;
    }
    case M_INT: { /* the Interact menu is open */
        P<u8> inpc = P<u8>(interact_npc), ivil = P<u8>(interact_vil);
        int r = (inpc && *P<P<u8>>(inpc + 0x1028) == ivil) ? interact_input() : -1; /* (the villager left: closed) */
        if (r == -2) {
            break;
        }
        interact_close();
        U32(MENU_FLAGS) &= ~0x18u; /* "the menu is gone": the tab bar comes back */
        if (r < 0) {
            hold_release(); /* Never mind: let the villager go */
            vins.menu = M_IDLE;
        } else {
            int_act = r;
            vins.menu = M_INT_ACT;
            vins.timer = 0;
        }
        break;
    }
    case M_INT_ACT: /* what was picked, once the player stands free again */
        if (!free_to_show(pl)) {
            if (++vins.timer > 300) {
                hold_release();
                vins.menu = M_IDLE;
            }
            break;
        }
        vins.menu = M_IDLE;
        interact_act(pl, int_act);
        break;
    case M_UI:                /* the menu box is open (c_tab_req) */
        if (!vui_is_open()) { /* closed: B on the first page, or a page closed it */
            U32(MENU_FLAGS) &= ~0x18u; /* "the menu is gone": the tab bar's state 24 closes */
            vins.menu = M_IDLE;
            if (pend == PEND_GIVE) {
                open_giver(pend_target, pend_search); /* then what the page asked for */
            } else if (pend == PEND_ANIM) {
                vins.menu = M_ANIM;
                vins.timer = 0;
            }
            pend = PEND_NONE;
        }
        break;
    case M_ANIM:
        if (free_to_show(pl)) {
            canim_play(pl + 0x1b4, anim_pick);
            vins.menu = M_IDLE;
        } else if (++vins.timer > 240) {
            vins.menu = M_IDLE;
        }
        break;
    case M_LOOK_APPLY:                                 /* change it once the player is idle, then wait for */
        if (vins.look_dir || vins.look_value >= 0) { /* the model's parts to finish reloading */
            if (!free_to_show(pl)) {
                if (++vins.timer > 240) {
                    vins.menu = M_IDLE;
                }
                break;
            }
            if (vins.look_dir) {
                looks_step(pl, vins.look_attr, vins.look_dir);
            } else {
                looks_set(pl, vins.look_attr, vins.look_value);
            }
            vins.look_dir = 0;
            vins.look_value = -1;
            vins.timer = 0;
            break;
        }
        if ((looks_busy(pl) || !free_to_show(pl)) && ++vins.timer < 240) {
            break;
        }
        show(pl, vins.look_msg);
        vins.menu = M_WAIT;
        break;
    case M_KBD: /* keyboard requested; wait for it to exist */
        if (U32(SKB_INST)) {
            vins.skb = U32(SKB_INST);
            vins.menu = M_KBD_UP;
        } else if (++vins.timer > 300) {
            vins.menu = M_IDLE;
        }
        break;
    case M_KBD_UP:
        if (vins.skb && U8(SKB_CLOSE)) { /* Quit or Confirm: close it, as its parent would */
            u32 k = vins.skb;
            vins.skb = 0;
            FN(U32(U32(k) + 0x44), void, u32)(k);
        }
        if (U32(SKB_INST) == 0) {
            U32(MENU_FLAGS) &= ~0x80u; /* the keyboard's typing state sets this; its parent clears it */
            vins.menu = M_IDLE;
            if (*P<s32>(SKB_CFG + 0x138) == 2 && kbd_buf[0]) {
                u16 q[32];
                std::memcpy(q, kbd_buf, sizeof q);
                search_items(q);
                vins.menu = M_RESULTS;
                vins.timer = 0;
            }
        }
        break;
    case M_RESULTS: /* once the tab bar is back: show the hits */
        if (!free_to_show(pl)) {
            if (++vins.timer > 300) {
                vins.menu = M_IDLE;
            }
            break;
        }
        if (vins.found == 0) {
            show(pl, MSG_NOT_FOUND);
            vins.menu = M_STATUS;
        } else if (vins.found_cat == vins.found) {
            open_giver(0x7C, 1);
        } else if (vins.found_cat == 0) {
            open_giver(0x89, 1);
        } else if (vui_ready()) { /* where to look: the menu box */
            ui_start = PG("PG_WHERE").a;
            open_giver(VUI_TARGET, 0);
        } else {
            show(pl, MSG_WHERE);
            vins.menu = M_WAIT;
        }
        break;
    }
}

/* A very rare night-time chime in town: the island tour's balloon bonus jingle, out of nowhere. Rolled once a second
   (every 30 player frames), 20:00-5:00 in the town only: 1 in 7200. Own RNG, so the game's random numbers are left
   alone. */
#define NIGHT_CHIME_SE 0x10004b7
#define NIGHT_CHIME_ODDS 7200
PORT_VAR(u32, chime_rng);
#define chime_rng (v_chime_rng.get())
void night_chime(P<u8> pl) {
    if (vins.frames % 30 || !village()) {
        return;
    }
    int h = static_cast<signed char>(FN(0x2fb378, P<u8>)()[7]);
    if (h >= 5 && h < 20) {
        return; /* 20:00-5:00 */
    }
    if (!chime_rng) {
        chime_rng = 0x9e3779b9u ^ vins.frames ^ *P<u32>(pl + 0x14) ^ (*P<u32>(pl + 0x1c) << 7);
    }
    chime_rng ^= chime_rng << 13; /* xorshift32 */
    chime_rng ^= chime_rng >> 17;
    chime_rng ^= chime_rng << 5;
    if (chime_rng % NIGHT_CHIME_ODDS == 0) {
        snd_play(NIGHT_CHIME_SE, 0.0f);
    }
}

/* Called instead of AcPlayer's execute; runs the stock one first. */
void hook_player_exec(P<void> actor) {
    if (kiss_ghost(actor)) {
        *P<u32>(P<u8>(actor) + 0x4fc + 0x2c) = 0; /* no push from the villager (kiss.c) */
    }
    player_exec_stock(actor);
    P<u8> pl = player_get_local(4, 0);
    if (P<u8>(actor) != pl) {
        return; /* once per frame: the local player only */
    }
    vins.frames++;
    if (vins.menu == M_IDLE) {
        win_color = -1;
    }
    if (talk_button_tick(pl)) { /* Interact tapped and the talk has ended: the Interact menu (its screen loads */
        if (vins.menu == M_IDLE) { /* first: M_INT_LOAD) */
            int_ui_start();
            vins.menu = M_INT_LOAD;
            vins.timer = 0;
        } else {
            hold_release(); /* our window is busy: no interactions this time */
        }
    }
    kiss_tick(pl);
    RollerTick(pl);     /* the pattern roller (port_dpages.cpp) */
    NoseTick(pl);       /* head wear that hides the nose (port_items.cpp) */
    approach_tick(pl);  /* a villager comes over to chat (kiss.c) */
    buy_tick(pl);       /* Hold R + A at a villager's furniture (buy.c) */
    ai_emote_tick(pl);  /* the player's *blushes* in a chat (aichat.c) */
    wear_tick(pl);
    lean_tick(pl);
    canim_tick(pl);
    menu_tick(pl);
    bubble_tint();
    if (walk_msg && vins.menu == M_IDLE && free_to_show(pl)) {
        walk_msg = 0;
        show(pl, MSG_WALK_END);
        vins.menu = M_STATUS;
    }
    if ((vins.frames & 31) == 0 && village()) {
        l1_pack(); /* keep the save copy of table tops current */
    }
    if (village()) {
        gyroid_tick();
    }
    if (village()) {
        letter_tick(); /* villagers' Claude-written letters (aichat.c) */
    }
    night_chime(pl);
    cave_tick(pl);
    stones_tick(pl);
    fish_tick(pl);
    wardrobe_tick();
    design_tick();
    sell_tick();
    konami_tick(); /* looks.c: the Contra code toggles debug mode */
}

} // namespace

#define E(fn) {#fn, ENTRY(fn)}
bool InstallMain() {
    return InstallFile(
        "main",
        {E(blob_init),       E(hook_tan),        E(hook_move),        E(hook_choice),     E(c_tab_req),
         E(c_cat_destroy),   E(c_cat_order),     E(c_cat_shop_room),     E(c_grid_pages),     E(c_grid_get),      E(gift_pick),
         E(hang_start),      E(wear_tab_open),   E(sell_tab_open),    E(c_tab_pressed),   E(hook_player_exec),
         E(main_count),      E(main_label),      E(main_choose),      E(stats_count),     E(stats_label),
         E(stats_value),     E(stats_choose),    E(waterfall_count), E(waterfall_label),
         E(waterfall_choose), E(sounds_count),   E(sounds_label),     E(sounds_choose),   E(cavesnd_count),
         E(cavesnd_label),   E(cavesnd_choose),  E(bells_count),      E(bells_label),     E(bells_choose),
         E(boxes_count),     E(boxes_label),     E(boxes_choose),     E(looks_count),     E(looks_label),
         E(looks_choose),    E(looks_leave),     E(step_count),       E(step_label),      E(step_title),
         E(step_choose),     E(skin_count),      E(skin_label),       E(skin_choose),     E(speed_count),
         E(speed_label),     E(speed_choose),    E(toggles_count),    E(toggles_label),   E(toggles_value),
         E(toggles_choose),  E(toggles_adjust),  E(residents),        E(friends_label),   E(friends_value),
         E(friends_choose),  E(one_title),       E(one_count),        E(levels_label),
         E(one_choose),      E(chat_count),      E(chat_label),       E(chat_choose),     E(letter_choose),
         E(custom_count),    E(custom_label),    E(custom_choose),    E(anims_count),     E(anims_label),
         E(anims_title),     E(anims_choose),    E(vils_count),       E(vils_label),      E(vils_title),
         E(vils_choose),     E(who_count_),      E(who_label),        E(who_title),       E(who_choose),
         E(res_count),       E(res_label),       E(res_value),        E(res_choose),      E(rone_count),
         E(rone_label),      E(rone_title),      E(rone_choose),      E(rbye_count),      E(rbye_label),
         E(rbye_choose),     E(radd_count),      E(radd_label),       E(radd_value),      E(radd_choose),
         E(utv_count),       E(utv_label),       E(utv_value),        E(utv_adjust),      E(utv_enabled),
         E(utv_choose),      E(utl_count),       E(utl_label),        E(utl_value),       E(utl_choose),
         E(utp_count),       E(utp_label),       E(utp_choose),       E(utd_count),       E(utd_label),
         E(utd_choose),      E(ut_none),         E(where_count),      E(where_label),     E(where_choose),
         E(love_count),      E(love_label),      E(love_value),       E(love_choose),     E(lovers_value),
         E(lovers_choose),   E(items_count),     E(items_label),      E(items_choose)});
}
#undef E

int ItemNameOf(u32 id, P<u16> name, int cap) {
    if (!name || cap < 2) {
        return 0;
    }
    name[0] = 0;
    id &= 0x7fff;
    P<const u32> t = item_names();
    if (!t || id <= 0x2000 || id >= 0x2000u + STOCK_COUNT) {
        return 0;
    }
    P<const u16> s = P<const u16>(t.a + t[id - 0x2000 + 1]);
    int n = 0;
    while (*s && n < cap - 1) {
        if (*s == 0x0E) { /* tag: 0E group type size data */
            s += 4 + (s[3] + 1) / 2;
            continue;
        }
        if (*s == 0x0F) {
            s += 3;
            continue;
        }
        name[n++] = *s++;
    }
    name[n] = 0;
    return n;
}

} // namespace Native::Port
