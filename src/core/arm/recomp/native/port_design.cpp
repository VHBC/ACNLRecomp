// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The mod's blob/design.c, ported (port.h).

   The pocket design screen's "pattern storage" button (book icon, bottom left).

   BsMenuMyDesign (menu 1, profile 0x222) builds its layout in FUN_0025a458; for the round Mii button it does
   FUN_0056878c(layout obj+0x310, "B_chara_00") (the tap area), FUN_004b4fc0(layout, "G_Mii", 1) (the panes the
   button animations move), FUN_002b6a00(button obj+0x2140, {bounding, group, 0, 0, 0, index 0, 0}) and
   FUN_002f7508(controller obj+0x205c, button, 1) (binds the touch / select animations and adds it to the
   controller), then FUN_0025ab64 shows or hides N_Mii. The mod's tools/build_design_layout.py adds our twin N_vbook
   (B_vbook_00, G_vbook) to Layout/mydsnWin/m_design.arc; c_dsn_setup (in place of that FUN_0025ab64 call)
   registers it the same way, on a control of our own (ctor FUN_002b6de0, 0x110 bytes like the menu's).
   A decided control's index (+0xc8) reaches FUN_00258734(screen, index) at 0x257b64, followed by the change to
   the "selected" state (table 0x851d24 +0x20); c_dsn_decide takes our index instead.
   But the screen locks that controller (+0x2130 bit 8, FUN_0025a904 every frame) unless the icon grid hands it
   the focus, which it does not while N_Mii is hidden: touches on our button never reached it. So c_dsn_tick (after
   the controller's update, bl at 0x25aa2c) does the button's touch itself with the control's own methods: vt+0x14
   hit test (touch point *0xad56e0 +0xa/+0xc; +0 held, +1 pressed / released this frame), vt+0x1c(on, sound)
   highlight + touch sound + touch anim, vt+0x24 the "ok" anims + decide sound, vt+0x2c true while those play,
   vt+0x30 steps them a frame (nothing else does). Only in the browsing state (FUN_00257864).

   The QR button (bottom right, where the Mii button goes) is the book's twin: N_vqr, B_vqr_00, G_vqr, its own
   control, so its own copies of the animations. It is only there when ModuleShop is: see c_room_modules. A press
   swaps the page control for two wide buttons, Scan and Make (N_vqrm); one of those asks for a pattern, and the
   grid's next decide goes to the QR menu instead of the pattern's option list (c_dsn_decide). A design has to come
   from that decide: the grid's own cursor reads -1 once a touch has left it (FUN_007234f8, focus bit +0xd4).

   The pattern roller's tool mode (2026-11-16, port_dpages.cpp): while the roller is in the player's hand a decide on
   a design loads it into the roller (its record slot: FUN_00712850(player + 0x2c, index), as the screen's Place does)
   instead of opening its option list, and the green box P_vroll (tools/build_design_layout.py) sits on the loaded
   design: each frame it takes the position the game gives that design's picture P_dsgn_NN. Tool mode shows: the
   screen's base P_baseC turns green (its material's white colour, +0x14 of the material at picture +0x13c; pink
   255,155,200 put back after), and T_vroll names the loaded design (the user, 2026-11-16: the message after the screen
   was shut came late, no clear green selector, the menu still pink). */

#include "common/logging/log.h"
#include "core/arm/recomp/native/port_game.h"

namespace Native::Port {

namespace {

#define find_pane FN(0x56878c, P<u8>, P<void>, P<const char>)
#define find_group FN(0x4b4fc0, P<void>, P<void>, P<const char>, int)
#define ctrl_ctor FN(0x2b6de0, P<void>, P<void>)
#define ctrl_set FN(0x2b6a00, void, P<void>, P<u32>)
#define ctrl_add FN(0x2f7508, void, P<void>, P<void>, int)
#define dsn_decide FN(0x258734, void, P<u8>, int)
#define dsn_menu_ui FN(0x25ab64, void, P<u8>)
#define VBOOK_INDEX 0x56 /* our control's index (design slots are 0..9) */
#define VQR_INDEX 0x59

u32 vt(P<void> obj, u32 off) { /* an object's virtual function (the C code's VT(c, off)) */
    return U32(U32(obj) + off);
}

PORT_VAR(u32[0x110 / 4], vbook_ctrl_buf);
#define vbook_ctrl (P<u8>(GuestOf(&v_vbook_ctrl_buf.get()[0])))
PORT_VAR(u32[0x110 / 4], vqr_ctrl_buf);
#define vqr_ctrl (P<u8>(GuestOf(&v_vqr_ctrl_buf.get()[0])))
PORT_VAR(P<u8>, vbtn); /* the button in use: vbook_ctrl or vqr_ctrl */
#define vbtn (v_vbtn.get())
PORT_VAR(int, vqr_on); /* the QR button is up */
#define vqr_on (v_vqr_on.get())
PORT_VAR(int, vbook_held); /* touch on our button */
#define vbook_held (v_vbook_held.get())
PORT_VAR(int, vbook_ok); /* its confirm anim playing */
#define vbook_ok (v_vbook_ok.get())
PORT_VAR(int, vstore_pending); /* our storage screen: to open / open / seen; the pattern screen to reopen after it */
#define vstore_pending (v_vstore_pending.get())
PORT_VAR(int, vstore_on);
#define vstore_on (v_vstore_on.get())
PORT_VAR(int, vstore_seen);
#define vstore_seen (v_vstore_seen.get())
PORT_VAR(int, vstore_back);
#define vstore_back (v_vstore_back.get())
PORT_VAR(P<u8>, vbook_screen); /* the screen our control was added to */
#define vbook_screen (v_vbook_screen.get())
/* The page arrows (blob/dpages.c): controls like the book's for the hit test and the sounds only. Not added to the
   controller: its animations are one object shared by all its controls, so an arrow's press lit the book (seen). */
PORT_VAR(u32[4][0x110 / 4], arrow_ctrl_buf); /* +: the Scan and Make buttons */
P<u8> arrow_ctrl(int k) {
    return P<u8>(GuestOf(&v_arrow_ctrl_buf.get()[k][0]));
}
PORT_VAR(int, arrow_held); /* 1 / 2: that arrow is pressed */
#define arrow_held (v_arrow_held.get())
PORT_VAR(P<u8>, page_text);
#define page_text (v_page_text.get())
PORT_VAR(P<u8>, page_pane);
#define page_pane (v_page_pane.get())
PORT_VAR(P<u8>, qr_panel); /* N_vqrm, N_vqrb, T_vhint, N_vsc, N_vmk */
#define qr_panel (v_qr_panel.get())
PORT_VAR(P<u8>, qr_pills);
#define qr_pills (v_qr_pills.get())
PORT_VAR(P<u8>, qr_hint);
#define qr_hint (v_qr_hint.get())
PORT_VAR(P<u8>[2], qr_pill);
#define qr_pill (v_qr_pill.get())
void row_panes(P<u8> screen); /* the key row (below) */
PORT_VAR(int, qr_ui); /* 0 off, 1 the two buttons, 2 pick for a scan, 3 pick for a code, 4 not enough memory */
#define qr_ui (v_qr_ui.get())
BLOB_VAR(int, dpage);
#define dpage (v_dpage.get())
BLOB_FN(void, dpage_go, int); /* blob/dpages.c */
BLOB_FN(void, dpage_label, P<u8>);
BLOB_FN(void, dpage_icons, P<u8>);
BLOB_FN(void, dpage_tick);
BLOB_FN(int, qr_room);
void design_qr(int mode, u32 slot);
BLOB_VAR(int, mod_shop);
#define mod_shop (v_mod_shop.get())
BLOB_VAR(u32, dsn_presses); /* (read over RPC) */
#define dsn_presses (v_dsn_presses.get())
BLOB_VAR(u32, dsn_calls);
#define dsn_calls (v_dsn_calls.get())
BLOB_VAR(u32, dsn_last_index);
#define dsn_last_index (v_dsn_last_index.get())
BLOB_VAR(u32, dsn_state);
#define dsn_state (v_dsn_state.get())

BLOB_VAR(u32, dsn_bg_kind); /* BsMenuBg (*0x94f708) +0x614 kind / +0x61c frame as the pattern screen had them (read
                               over RPC) */
#define dsn_bg_kind (v_dsn_bg_kind.get())
BLOB_VAR(u32, dsn_bg_frame);
#define dsn_bg_frame (v_dsn_bg_frame.get())
PORT_VAR(int, vstore_back_seen);
#define vstore_back_seen (v_vstore_back_seen.get())
PORT_VAR(P<u8>, roll_box); /* P_vroll, and the ten designs' pictures */
#define roll_box (v_roll_box.get())
PORT_VAR(P<u8>, roll_base); /* P_baseC's material; its own white colour */
#define roll_base (v_roll_base.get())
PORT_VAR(u32, roll_base_rgba);
#define roll_base_rgba (v_roll_base_rgba.get())
PORT_VAR(P<u8>, roll_text); /* T_vroll; the slot its line names (-1: none written) */
#define roll_text (v_roll_text.get())
PORT_VAR_INIT(int, roll_named, -1);
#define roll_named (v_roll_named.get())
PORT_VAR(u16[64], roll_line);
#define ROLL_GREEN 0xff78d696u /* RGBA in memory order: 150, 214, 120, 255 */
/* the screen's other pink parts and their tool-mode greens: materials (black + white RGBA at material +0x10) and
   vertex colours (Picture +0x140, 4 RGBA: top left, top right, bottom left, bottom right); the stock colours are kept
   at setup and put back */
struct RollTint {
    const char* pane;
    int vtx; /* 0: the material's colours, 1: the vertex colours */
    u8 green[16];
};
const RollTint ROLL_TINTS[] = {
    {"P_baseT", 0, {90, 170, 80, 0, 150, 214, 120, 255}},
    {"P_baseB", 0, {90, 170, 80, 0, 150, 214, 120, 255}},
    {"P_vbk_btn", 1, {60, 180, 74, 255, 60, 180, 74, 255, 38, 150, 58, 255, 38, 150, 58, 255}},
    {"P_vbk_btn1", 1, {226, 255, 230, 255, 226, 255, 230, 255, 196, 240, 204, 255, 196, 240, 204, 255}},
    {"P_vqr_btn", 1, {60, 180, 74, 255, 60, 180, 74, 255, 38, 150, 58, 255, 38, 150, 58, 255}},
    {"P_vqr_btn1", 1, {226, 255, 230, 255, 226, 255, 230, 255, 196, 240, 204, 255, 196, 240, 204, 255}},
};
constexpr int ROLL_NTINT = static_cast<int>(sizeof(ROLL_TINTS) / sizeof(ROLL_TINTS[0]));
PORT_VAR(P<u8>[ROLL_NTINT], roll_tint_at); /* where each one's colours are (0: not in this layout) */
#define roll_tint_at (v_roll_tint_at.get())
PORT_VAR(u8[ROLL_NTINT][16], roll_tint_own);
#define roll_tint_own (v_roll_tint_own.get())
PORT_VAR_INIT(int, roll_tinted, -1); /* the look last put on (1 green, 0 stock) */
#define roll_tinted (v_roll_tinted.get())
void roll_tint(int tool) {
    if (tool == roll_tinted) {
        return;
    }
    for (int i = 0; i < ROLL_NTINT; i++) {
        if (roll_tint_at[i]) {
            const u8* c = tool ? ROLL_TINTS[i].green : roll_tint_own[i];
            WriteBytes(roll_tint_at[i].a, c, ROLL_TINTS[i].vtx ? 16 : 8);
        }
    }
    roll_tinted = tool;
}
void roll_tint_find(P<u8> screen) {
    roll_tinted = -1;
    for (int i = 0; i < ROLL_NTINT; i++) {
        P<u8> p = find_pane(screen + 0x310, GS(ROLL_TINTS[i].pane));
        P<u8> at;
        if (p && *P<u32>(p) == 0x901c70) { /* (a Picture) */
            at = ROLL_TINTS[i].vtx ? p + 0x140 : *P<P<u8>>(p + 0x13c) + 0x10;
            if (!ROLL_TINTS[i].vtx && !*P<P<u8>>(p + 0x13c)) {
                at = P<u8>();
            }
        }
        roll_tint_at[i] = at;
        for (int k = 0; at && k < 16; k++) {
            roll_tint_own[i][k] = at[k];
        }
    }
}
PORT_VAR(P<u8>[10], roll_dsgn);
#define roll_dsgn (v_roll_dsgn.get())
/* The rows: P_dsgn_00..04 sit in N_P_T, 05..09 in N_P_B, each at its row's height (+32 / -32), while the box sits in
   N_B_B (the bottom row's touch areas): it takes the design's spot in its row plus that row's offset, less its own
   parent's (the user's test, 2026-11-16: a design of the top row showed the box on the one below it).
   A pane's place is x at +0x28 and y at +0x2c (as port_vui.cpp's move_y reads them): the first versions copied +0x24
   and +0x28, so the box followed the design's column and never its row (the user's second report).

   Picking again (the same report: "still cant pick other patterns until closing and reopening the menu"; the log: the
   second tap loaded the first design again): a decide locks the grid's controller (screen + 0x464) until the browsing
   state is ENTERED again, which the game does when the option list closes (FUN_008177a0(screen + 0xa4, 0x257864, 0)
   runs the state's enter function FUN_00257c58: the grid re-armed by FUN_0029b5fc / FUN_0029aeac, +0x406d cleared).
   Tool mode opens no list, so it enters the state again itself, ROLL_REARM frames after the pick (the icon's own
   "picked" animation plays first). */
PORT_VAR(P<u8>[3], roll_rows); /* N_P_T, N_P_B, the box's parent N_B_B */
#define roll_rows (v_roll_rows.get())
#define ROLL_REARM 10
PORT_VAR(int, roll_rearm); /* frames until the browsing state is entered again (0: none pending) */
#define roll_rearm (v_roll_rearm.get())
#define DSN_BROWSE_FN 0x257864u
void roll_box_tick(P<u8> screen) {
    if (!roll_box) {
        return;
    }
    P<u8> pl = *P<P<u8>>(0xaaef18 + 0x234);
    int at = -1;
    if (roll_rearm > 0 && --roll_rearm == 0 && *P<u32>(screen + 0xb0) == DSN_BROWSE_FN) {
        FN(0x8177a0, void, P<u8>, u32, u32)(screen + 0xa4, DSN_BROWSE_FN, 0); /* the grid takes picks again */
    }
    if (RollerHeld() && pl && dpage == RollerPage()) { /* (on the page it was loaded from) */
        const int slot = RollerSlot();
        for (int i = 0; i < 10 && at < 0; i++) { /* the grid place showing that record slot */
            if (static_cast<int>(FN(0x712850, u32, P<u8>, u32)(pl + 0x2c, static_cast<u32>(i))) == slot) {
                at = i;
            }
        }
    }
    (void)screen;
    const int tool = RollerHeld();
    if (roll_base) { /* the screen green in tool mode, its own pink otherwise */
        *P<u32>(roll_base + 0x14) = tool ? ROLL_GREEN : roll_base_rgba;
    }
    roll_tint(tool);
    if (roll_text) {
        roll_text[0xb7] = static_cast<u8>((roll_text[0xb7] & ~1) | (tool ? 1 : 0));
        const int slot = RollerSlot() + RollerPage() * 16; /* (the line's key: the slot on its page) */
        if (tool && slot != roll_named && pl) { /* "Pattern Roller: <the design's title>" (record +0, 20 letters) */
            static const char* const head = "Pattern Roller: ";
            u16 line[64];
            int n = 0;
            for (int i = 0; head[i]; i++) {
                line[n++] = static_cast<u16>(head[i]);
            }
            P<const u16> title = RollerTitle();
            for (int i = 0; title && i < 20 && title[i] && n < 62; i++) {
                line[n++] = title[i];
            }
            line[n] = 0;
            WriteBytes(GuestOf(&v_roll_line.get()[0]).a, line, static_cast<u32>(n + 1) * 2);
            FN(vt(roll_text, 0x78), void, P<void>, P<const u16>, int)(roll_text, GuestOf(&v_roll_line.get()[0]), 0);
            roll_named = slot;
        }
    }
    if (at < 0 || !roll_dsgn[at]) {
        roll_box[0xb7] &= static_cast<u8>(~1);
        return;
    }
    P<u8> row = roll_rows[at < 5 ? 0 : 1], par = roll_rows[2];
    float x = *P<float>(roll_dsgn[at] + 0x28), y = *P<float>(roll_dsgn[at] + 0x2c);
    if (row && par) {
        x += *P<float>(row + 0x28) - *P<float>(par + 0x28);
        y += *P<float>(row + 0x2c) - *P<float>(par + 0x2c);
    }
    *P<float>(roll_box + 0x28) = x;
    *P<float>(roll_box + 0x2c) = y;
    roll_box[0xb4] = 255; /* (the pane's alpha: the stock frame it copies starts at 0) */
    roll_box[0xb7] |= 1;
}
void control(P<u8> c, P<void> bnd, P<void> grp, u32 index) { /* a control of ours: ctor, set, its sounds */
    ctrl_ctor(c);
    Local<u32[7]> p;
    p[0] = bnd.a;
    p[1] = grp.a;
    p[5] = index;
    ctrl_set(c, p);
    *P<u32>(c + 0xcc) = 0x100040f; /* decide / touch sounds, */
    *P<u32>(c + 0xd0) = 0x100040e;
    c[0xda] = 1; /* as FUN_0025ab64 does for a shown Mii button */
    c[0xdb] = 1;
    c[0xdc] = 1;
}
void c_dsn_setup(P<u8> screen) {
    dsn_menu_ui(screen);
    P<u8> bg = *P<P<u8>>(0x94f708);
    if (bg && !vstore_back_seen) {
        dsn_bg_kind = *P<u32>(bg + 0x614);
        dsn_bg_frame = *P<u32>(bg + 0x61c);
    }
    vstore_back_seen = 0;
    P<void> bnd = find_pane(screen + 0x310, GS("B_vbook_00"));
    P<void> grp = bnd ? find_group(screen + 0x310, GS("G_vbook"), 1) : P<void>();
    if (!bnd || !grp) {
        return; /* an older m_design.arc: no button */
    }
    P<u8> pane = find_pane(screen + 0x310, GS("N_vbook"));
    if (pane) {
        pane[0xb7] |= 1; /* shown (nw::lyt pane flag bit 0, as N_Mii's) */
    }
    P<u8> c = vbook_ctrl;
    control(c, bnd, grp, VBOOK_INDEX);
    vbook_held = vbook_ok = 0;
    ctrl_add(screen + 0x205c, c, 1);
    vbook_screen = screen;
    vqr_on = 0;
    vbtn = 0;
    int mii_up = 0;
    P<void> qbnd = mod_shop ? P<void>(find_pane(screen + 0x310, GS("B_vqr_00"))) : P<void>();
    P<void> qgrp = qbnd ? find_group(screen + 0x310, GS("G_vqr"), 1) : P<void>();
    if (qgrp) {
        P<u8> q = vqr_ctrl, qp = find_pane(screen + 0x310, GS("N_vqr")), pl = *P<P<u8>>(0xaaef18 + 0x234);
        control(q, qbnd, qgrp, VQR_INDEX);
        ctrl_add(screen + 0x205c, q, 1);
        if (qp) {
            qp[0xb7] |= 1;
            if (pl && pl[0x5540]) { /* the Mii button is up (as FUN_0025ab64): it has this corner, so we sit beside it
                                       and the page control moves over. Pane x: +0x28 */
                P<u8> pg = find_pane(screen + 0x310, GS("N_vpage"));
                *P<float>(qp + 0x28) = 69.0f;
                if (pg) {
                    *P<float>(pg + 0x28) = -30.0f;
                }
                mii_up = 1;
            }
        }
        vqr_on = 1;
    }
    static const char* const bnds[4] = {"B_vprv", "B_vnxt", "B_vscan", "B_vmake"};
    arrow_held = 0;
    for (int k = 0; k < 4; k++) {
        P<u8> a = arrow_ctrl(k);
        control(a, find_pane(screen + 0x310, GS(bnds[k])), 0, VBOOK_INDEX + 1 + k);
        *P<u32>(a + 0x1c) = *P<u32>(screen + 0x205c + 0xc); /* the hit test's layout, as FUN_002f7508 sets it */
    }
    P<u8> pg = page_pane = find_pane(screen + 0x310, GS("N_vpage"));
    if (pg) {
        pg[0xb7] |= 1;
    }
    qr_ui = 0;
    qr_panel = find_pane(screen + 0x310, GS("N_vqrm"));
    qr_pills = find_pane(screen + 0x310, GS("N_vqrb"));
    qr_hint = find_pane(screen + 0x310, GS("T_vhint"));
    qr_pill[0] = find_pane(screen + 0x310, GS("N_vsc"));
    qr_pill[1] = find_pane(screen + 0x310, GS("N_vmk"));
    if (vqr_on && qr_panel && mii_up) { /* narrower, between the book and the moved QR button */
        *P<float>(qr_panel + 0x28) = -20.0f;
        *P<float>(qr_panel + 0x40) = 0.72f;
        *P<float>(qr_panel + 0x44) = 0.72f;
    }
    page_text = find_pane(screen + 0x310, GS("T_vpage"));
    roll_box = find_pane(screen + 0x310, GS("P_vroll")); /* (0 with an older m_design.arc) */
    roll_text = find_pane(screen + 0x310, GS("T_vroll"));
    roll_tint_find(screen);
    roll_named = -1;
    roll_rearm = 0;
    P<u8> base = find_pane(screen + 0x310, GS("P_baseC"));
    roll_base = base ? *P<P<u8>>(base + 0x13c) : P<u8>();
    if (roll_base) {
        roll_base_rgba = *P<u32>(roll_base + 0x14);
    }
    for (int i = 0; i < 10; i++) {
        char nm[12] = {'P', '_', 'd', 's', 'g', 'n', '_', '0', static_cast<char>('0' + i), 0};
        roll_dsgn[i] = find_pane(screen + 0x310, GS(nm));
    }
    roll_rows[0] = find_pane(screen + 0x310, GS("N_P_T"));
    roll_rows[1] = find_pane(screen + 0x310, GS("N_P_B"));
    roll_rows[2] = find_pane(screen + 0x310, GS("N_B_B"));
    row_panes(screen);
    dpage_label(page_text);
    if (dpage) {
        dpage_icons(screen); /* reopened on another page: its designs and order */
    }
}

/* The screen's layout is built here (bl FUN_00569184 at 0x25a5a8): our page number needs a font, which a layout finds
   through its archive (screen +0xc8) and only while it is built; this screen has no text of its own, so it never
   registers the two global fonts as the menus with text do (as vui add_fonts, 0x1fb83c). */
void c_dsn_build(P<u8> layout, u32 a, u32 b, u32 c) {
    P<void> fm = *P<P<void>>(0x9529bc);
    P<u8> arc = layout - 0x310 + 0xc8;
    for (int n = 0; fm && n < 2; n++) {
        P<u8> o = FN(0x7480d0, P<u8>, P<void>, int)(fm, n);
        if (!o) {
            continue;
        }
        FN(vt(o, 8), void, P<void>)(o);
        FN(0x4b4c6c, P<void>, P<void>, P<const char>, P<void>)(arc + 0xc, *P<P<const char>>(o + 4),
                                                               FN(0x52e6c8, P<void>, P<void>, int)(fm, n));
    }
    FN(0x569184, void, P<u8>, u32, u32, u32)(layout, a, b, c);
}

void vbook_action(P<u8> screen);
void pane_show(P<u8> p, int on) {
    if (p) {
        p[0xb7] = static_cast<u8>((p[0xb7] & ~1) | (on != 0));
    }
}
void qr_ui_set(int m) {
    qr_ui = m;
    pane_show(qr_panel, m != 0);
    pane_show(qr_pills, m == 1);
    pane_show(qr_hint, m >= 2);
    pane_show(page_pane, m == 0);
    static const char* const say[3] = {"Choose a slot to replace", "Choose a pattern", "Not enough memory here"};
    if (m >= 2 && qr_hint) {
        FN(vt(qr_hint, 0x78), void, P<void>, P<const u16>, int)(qr_hint, GS16(say[m - 2]), 0);
    }
}
void qr_toggle() {
    qr_ui_set(qr_ui ? 0 : qr_room() ? 1 : 4);
}
int c_dsn_decide(P<u8> screen, int index) {
    dsn_calls++;
    dsn_last_index = static_cast<u32>(index);
    if (screen == vbook_screen && (qr_ui == 2 || qr_ui == 3) && index >= 0 && index < 10) {
        int mode = qr_ui - 1;
        P<u8> pl = *P<P<u8>>(0xaaef18 + 0x234);
        qr_ui_set(0);
        if (pl) {
            design_qr(mode, FN(0x712850, u32, P<u8>, u32)(pl + 0x2c, index));
        }
        return 1;
    }
    if (screen == vbook_screen && qr_ui == 0 && index >= 0 && index < 10 && RollerHeld()) { /* the roller's tool mode */
        P<u8> pl = *P<P<u8>>(0xaaef18 + 0x234);
        if (pl) {
            RollerLoad(static_cast<int>(FN(0x712850, u32, P<u8>, u32)(pl + 0x2c, static_cast<u32>(index))));
        }
        roll_rearm = ROLL_REARM;
        return 1; /* (no option list: the screen stays browsing) */
    }
    if ((index != VBOOK_INDEX && index != VQR_INDEX) || screen != vbook_screen) {
        dsn_decide(screen, index);
        return 0;
    }
    if (index == VQR_INDEX) {
        qr_toggle();
    } else {
        vbook_action(screen);
    }
    return 1;
}

#define TOUCH 0xad56e0
#define DSN_BROWSE 0x257864 /* the screen's state while the grid takes input */

void vbook_action(P<u8> screen) {
    dsn_presses++;
    (void)screen;
    U32(0x94fd58) |= 0x20; /* close: MENU_FLAGS "close now", as the tab bar's back / B does (debug_tab_close.md);
                              design_tick opens ours */
    vstore_pending = 1;
}

void pill_scale(int k, float v) { /* a pressed wide button sinks a little: pane scale +0x40 */
    if (qr_pill[k]) {
        *P<float>(qr_pill[k] + 0x40) = v;
        *P<float>(qr_pill[k] + 0x44) = v;
    }
}

/* Keys for the bottom row (book, page arrows or Scan / Make, QR). The stock grid only ever hands its key focus to the
   Mii button, so the row keeps a focus of its own: Down from the grid's bottom row moves onto it, Left / Right along
   it, A presses, Up goes back to the patterns (a touch also leaves it). While the row has the focus the grid's update
   (bl FUN_0029b6f8 at 0x25a9a0 -> c_dsn_grid) is skipped, so the grid neither moves nor decides on those keys. The
   focused button is drawn a little bigger: the arrows have no animations of their own (see arrow_ctrl). */
enum { RK_A = 1, RK_UP = 0x10000, RK_DOWN = 0x20000, RK_LEFT = 0x40000, RK_RIGHT = 0x80000 };
enum { R_BOOK, R_LEFT, R_RIGHT, R_QR };
PORT_VAR(int, row_on);
#define row_on (v_row_on.get())
PORT_VAR(int, row_at);
#define row_at (v_row_at.get())
PORT_VAR_INIT(int, row_shown, -1);
#define row_shown (v_row_shown.get())
PORT_VAR(int, row_shown_ui);
#define row_shown_ui (v_row_shown_ui.get())
PORT_VAR_INIT(int, hover_at, -1); /* under the C-stick hand */
#define hover_at (v_hover_at.get())
PORT_VAR(P<u8>[6][2], row_pane); /* book, prev, next, scan, make, QR: picture (+ shadow) */
#define row_pane (v_row_pane.get())
u32 row_keys() {
    P<u8> m = *P<P<u8>>(0x9752d4);
    if (!m || !*P<u32>(m + 0xd0) || !*P<P<u8>>(m + 0xd8)) {
        return 0;
    }
    return *P<u32>(P<u8>(**P<P<P<u8>>>(m + 0xd8)) + 4); /* pressed this frame (sead bits, as vui) */
}
void row_panes(P<u8> screen) {
    static const char* const names[6][2] = {{"N_vbook", nullptr}, {"P_vprv", "P_vprv_s"}, {"P_vnxt", "P_vnxt_s"},
                                            {"N_vsc", nullptr},   {"N_vmk", nullptr},     {"N_vqr", nullptr}};
    for (int i = 0; i < 6; i++) {
        for (int j = 0; j < 2; j++) {
            row_pane[i][j] = names[i][j] ? find_pane(screen + 0x310, GS(names[i][j])) : P<u8>();
        }
    }
    row_on = 0;
    row_shown = -1;
}
int row_slot(int at, int ui) {
    return at == R_BOOK ? 0 : at == R_QR ? 5 : ui == 1 ? 2 + at : at;
}
void row_scale(int slot, float v) {
    for (int j = 0; j < 2; j++) {
        P<u8> p = row_pane[slot][j];
        if (p) {
            *P<float>(p + 0x40) = v;
            *P<float>(p + 0x44) = v;
        }
    }
}
void row_show() { /* the focused button bigger, the one before back */
    int at = row_on ? row_at : hover_at;
    if (at == row_shown && qr_ui == row_shown_ui) {
        return;
    }
    if (row_shown >= 0) {
        row_scale(row_slot(row_shown, row_shown_ui), 1.0f);
    }
    if (at >= 0) {
        row_scale(row_slot(at, qr_ui), 1.18f);
    }
    row_shown = at;
    row_shown_ui = qr_ui;
}
void row_leave() {
    row_on = 0;
    row_show();
}
int row_ok(int at) {
    return at != R_QR || vqr_on;
}
void row_press(P<u8> screen) {
    P<u8> c;
    if (row_at == R_BOOK || row_at == R_QR) { /* as a touch released over it: the ok animation, then c_dsn_tick acts */
        c = row_at == R_BOOK ? vbook_ctrl : vqr_ctrl;
        vbtn = c;
        FN(vt(c, 0x24), void, P<u8>)(c);
        vbook_ok = 1;
        if (row_at == R_BOOK) {
            row_leave(); /* the screen closes */
        }
        return;
    }
    int k = qr_ui * 2 + (row_at == R_RIGHT);
    P<u8> a = arrow_ctrl(k);
    FN(vt(a, 0x38), void, P<u8>)(a); /* the decide sound */
    if (k >= 2) { /* Scan / Make: now pick a pattern in the grid */
        row_leave();
        qr_ui_set(k);
        return;
    }
    dpage_go((dpage + (k == 0 ? -1 : 1) + 13) % 13);
    dpage_label(page_text);
    dpage_icons(screen);
}
/* The C-stick hand (New 3DS): the menu manager FUN_006d1e64 has it on at +0x40, its point at *(+0x1f4)+0x4c0; a
   control's vt+0x18 is the hit test against it (vt+0x14 is the touch one). Stock buttons take A over it as a tap. */
int ptr_mode() {
    P<u8> m = FN(0x6d1e64, P<u8>)();
    return m && m[0x40];
}
P<u8> row_ctrl(int at) {
    if (at == R_BOOK) {
        return vbook_ctrl;
    }
    if (at == R_QR) {
        return vqr_on ? vqr_ctrl : P<u8>();
    }
    return arrow_ctrl(qr_ui * 2 + (at == R_RIGHT));
}
int ptr_over() {
    for (int at = R_BOOK; at <= R_QR; at++) {
        P<u8> c = row_ctrl(at);
        if (c && FN(vt(c, 0x18), int, P<u8>)(c)) {
            return at;
        }
    }
    return -1;
}
void c_dsn_grid(P<u8> grid) { /* in place of FUN_0029b6f8(screen + 0x464) */
    P<u8> screen = grid - 0x464;
    int ours = screen == vbook_screen && dsn_state == DSN_BROWSE && qr_ui <= 1 && !vbook_ok && !vbook_held && !arrow_held;
    if (!ours || U8(TOUCH)) {
        row_on = 0;
        hover_at = -1;
        row_show();
        FN(0x29b6f8, void, P<u8>)(grid);
        return;
    }
    u32 k = row_keys();
    if (ptr_mode()) { /* the hand: over one of ours, A presses it */
        row_on = 0;
        hover_at = ptr_over();
        if (hover_at >= 0 && (k & RK_A)) {
            row_at = hover_at;
            hover_at = -1;
            row_press(screen);
            row_show();
            return; /* the grid does not see this A */
        }
        row_show();
        FN(0x29b6f8, void, P<u8>)(grid);
        return;
    }
    hover_at = -1;
    if (!row_on) {
        int at = FN(0x7234f8, int, P<u8>)(grid); /* the grid's cursor: 0-4 top row, 5-9 bottom, < 0 none */
        if ((k & RK_DOWN) && at >= 5 && at <= 9) {
            static const u8 col[5] = {R_BOOK, R_LEFT, R_LEFT, R_RIGHT, R_QR};
            row_at = col[at - 5];
            if (!row_ok(row_at)) {
                row_at = R_RIGHT;
            }
            row_on = 1;
            FN(vt(vbook_ctrl, 0x3c), void, P<u8>)(vbook_ctrl); /* the touch sound as a move cue */
            row_show();
            return;
        }
        FN(0x29b6f8, void, P<u8>)(grid);
        return;
    }
    if (k & RK_UP) {
        row_leave();
        return;
    }
    if (k & (RK_LEFT | RK_RIGHT)) {
        int d = (k & RK_LEFT) ? -1 : 1, at = row_at + d;
        while (at >= R_BOOK && at <= R_QR && !row_ok(at)) {
            at += d;
        }
        if (at >= R_BOOK && at <= R_QR && at != row_at) {
            row_at = at;
            FN(vt(vbook_ctrl, 0x3c), void, P<u8>)(vbook_ctrl);
        }
    } else if (k & RK_A) {
        row_press(screen);
    }
    row_show();
}

void c_dsn_tick(P<u8> ctl) { /* in place of FUN_002f71e4(screen + 0x205c) */
    FN(0x2f71e4, void, P<u8>)(ctl);
    P<u8> screen = ctl - 0x205c, c = vbtn ? vbtn : vbook_ctrl;
    if (screen != vbook_screen) {
        return;
    }
    roll_box_tick(screen);
    dsn_state = *P<u32>(screen + 0xb0);
    if (vbook_ok) { /* the confirm animation (stepped here: vt+0x30, the locked controller does not), then act */
        if (vbook_ok++ < 30 && FN(vt(c, 0x2c), int, P<u8>)(c)) {
            FN(vt(c, 0x30), void, P<u8>)(c);
            return;
        }
        vbook_ok = 0;
        if (c == vqr_ctrl) {
            qr_toggle();
        } else {
            vbook_action(screen);
        }
        return;
    }
    int held = U8(TOUCH), edge = U8(TOUCH + 1);
    if (arrow_held) { /* a page arrow or wide button: acts on release over it */
        int k = arrow_held - 1;
        P<u8> a = arrow_ctrl(k);
        if (held) {
            return;
        }
        int hit = FN(vt(a, 0x14), int, P<u8>)(a), d = k == 0 ? -1 : 1;
        arrow_held = 0;
        if (k >= 2) {
            pill_scale(k - 2, 1.0f);
        }
        if (hit) {
            FN(vt(a, 0x38), void, P<u8>)(a); /* the decide sound */
            if (k >= 2) {
                qr_ui_set(k);
                return;
            }
            dpage_go((dpage + d + 13) % 13);
            dpage_label(page_text);
            dpage_icons(screen);
        }
        return;
    }
    if (!vbook_held) {
        if (held && edge && dsn_state == DSN_BROWSE && qr_ui <= 1) {
            for (int k = qr_ui * 2; k < qr_ui * 2 + 2; k++) {
                P<u8> a = arrow_ctrl(k);
                if (FN(vt(a, 0x14), int, P<u8>)(a)) {
                    arrow_held = k + 1;
                    FN(vt(a, 0x3c), void, P<u8>)(a); /* touch sound */
                    if (k >= 2) {
                        pill_scale(k - 2, 0.94f);
                    }
                    return;
                }
            }
        }
        if (held && edge && dsn_state == DSN_BROWSE) {
            c = vbook_ctrl;
            if (!FN(vt(c, 0x14), int, P<u8>)(c)) {
                c = vqr_on ? vqr_ctrl : P<u8>();
            }
            if (c && FN(vt(c, 0x14), int, P<u8>)(c)) {
                vbtn = c;
                vbook_held = 1;
                FN(vt(c, 0x1c), void, P<u8>, int, int)(c, 1, 1);
            }
        }
        return;
    }
    int hit = FN(vt(c, 0x14), int, P<u8>)(c);
    if (held) {
        if (hit != c[0xd7]) {
            FN(vt(c, 0x1c), void, P<u8>, int, int)(c, hit, 0);
        }
        return;
    }
    vbook_held = 0; /* released */
    if (c[0xd7]) {
        FN(vt(c, 0x1c), void, P<u8>, int, int)(c, 0, 0);
        FN(vt(c, 0x24), void, P<u8>)(c);
        vbook_ok = 1;
    }
}

/* The storage screen. BsMenuMyDesignKeep (menu 0x5d, profile 0x224; at Able Sisters) shows the pocket designs
   beside ChangeStockMyDesign's pages of 4. All its design data comes from FUN_001df40c() = S (the shop's design
   data, *0x982068 when the byte *0x982064 is set; 0 in town): occupancy bit i (+4 when odd) of
   S[0x25f84 + (list*6+page)/2] set = filled, design S + 4 + ((list*6+page)*4 + i) * 0x870 (FUN_0076ef60 /
   FUN_0076ef28), 72 designs. c_able_data (FUN_001df40c, guarded cave) returns our own buffer of that shape while
   our storage screen is open, so the shop's data is never touched. */
#define VSTORE_SIZE 0x26000 /* > 0x25f84 + 9 occupancy bytes */
PORT_VAR(u8[VSTORE_SIZE], vstore_buf);
#define vstore (P<u8>(GuestOf(&v_vstore_buf.get()[0])))
PORT_VAR(int, qr_mode); /* a QR menu: 1 scan, 2 make, to open / open */
#define qr_mode (v_qr_mode.get())
PORT_VAR(int, qr_on);
#define qr_on (v_qr_on.get())
PORT_VAR(u32, qr_slot);
#define qr_slot (v_qr_slot.get())
#define MENU_OPEN (*P<u32>(0x98c500)) /* the current menu process */
#define menu_free FN(0x6d1d40, int)    /* no menu open and no request pending */
#define menu_request_ FN(0x6d1ffc, int, int, int) /* (menu id, arg) -> 0 refused */

u32 c_able_data() {
    if (vstore_on) {
        return vstore.a;
    }
    return U8(0x982064) ? static_cast<u32>(U32(0x982068)) : 0;
}
u32 c_able_data_w() { /* FUN_001df368: the same, for writing (the stores go through it: FUN_006cce5c; also locked by
                         *0x98207d) */
    if (vstore_on) {
        return vstore.a;
    }
    return (static_cast<signed char>(U8(0x982064)) & ~static_cast<signed char>(U8(0x98207d))) ? static_cast<u32>(U32(0x982068)) : 0;
}

PORT_VAR(int, tab_locked);
#define tab_locked (v_tab_locked.get())
PORT_VAR(u32[2], tab_keep); /* the tab bar's two button managers, locked meanwhile */
#define tab_keep (v_tab_keep.get())
void tab_lock(int on) { /* +0x568 / +0x6ec bit 8 (as the item giver's opening): no touch, so no click sounds */
    P<u8> mgr = *P<P<u8>>(0x94fd3c), tab = mgr ? P<u8>(*P<P<u8>>(mgr + 0x1e0)) : P<u8>();
    if (!tab) {
        tab_locked = 0;
        return;
    }
    if (on) {
        if (!tab_locked) {
            tab_keep[0] = *P<u32>(tab + 0x568) & 8;
            tab_keep[1] = *P<u32>(tab + 0x6ec) & 8;
            tab_locked = 1;
        }
        *P<u32>(tab + 0x568) |= 8;
        *P<u32>(tab + 0x6ec) |= 8;
    } else if (tab_locked) {
        *P<u32>(tab + 0x568) = (*P<u32>(tab + 0x568) & ~8u) | tab_keep[0];
        *P<u32>(tab + 0x6ec) = (*P<u32>(tab + 0x6ec) & ~8u) | tab_keep[1];
        tab_locked = 0;
    }
}

/* The QR menus, opened as the book opens the storage screen: the same close, wait and reopen, but they read the shop's
   design data as it is (vstore_on stays off). The wrappers are the ones the sewing machine calls (ModuleShop +0x299c /
   +0x2ad8) with the design's record index, *0x94fda0. */
void design_qr(int mode, u32 slot) {
    U32(0x94fda0) = slot;
    qr_slot = slot;
    qr_mode = mode;
    U32(0x94fd58) |= 0x20;
    vstore_pending = 1;
}

/* ---- the pages on the design picker (the user's report, 2026-11-11: at Cyrus, only the page last open,
   with no buttons to change the page). The picker an NPC opens (BsMenuMyDesignSelect, menus 0x4e-0x5c,
   vtable 0x8f444c; Cyrus's is 0x50) is built like the pattern screen: the same layout file (so our N_vpage with its
   arrows and counter is in it, hidden), the layout at +0x310 and the ten icons at +0x6bc, of the same class. So the
   page control is shown there too and a flip is the pattern screen's: dpage_go, the counter, the icons. Polled (no
   hook of the picker): the open menu's node (MENU_OPEN) is the screen + 0x14. Only while the picker browses (its
   state function +0xa8 = 0x319a6c), by a touch on an arrow (N_vpage's place on screen +-DS_X, from the pane's own
   matrix) or L / R. */
#define DS_X 20 /* the arrows: this far either side of the centre */
PORT_VAR(P<u8>, ds_screen);
#define ds_screen (v_ds_screen.get())
PORT_VAR(P<u8>, ds_page);
#define ds_page (v_ds_page.get())
int ds_hit(int next) {
    int x = *P<s16>(TOUCH + 0xa) - 160 - static_cast<int>(*P<float>(ds_page + 0x8c)) + (next ? -DS_X : DS_X);
    int y = 120 - static_cast<int>(*P<float>(ds_page + 0x9c)) - *P<s16>(TOUCH + 0xc);
    return x > -18 && x < 18 && y > -22 && y < 22;
}
void dsel_tick() {
    P<u8> n = P<u8>(MENU_OPEN.get()), screen = n ? n - 0x14 : P<u8>();
    if (!screen || *P<u32>(screen) != 0x8f444c) {
        ds_screen = 0;
        return;
    }
    /* Nothing before the picker browses: the menu's node is there from the moment the screen object is made, with
       its layout not built yet (the first build looked a pane up right then: a call through a null pointer, the
       user's crash on opening the picker, 2026-11-11; in the crashed game the state function was still 0). */
    if (*P<u32>(screen + 0xa8) != 0x319a6c) {
        return;
    }
    if (screen != ds_screen) { /* its first browsing frame */
        ds_screen = screen;
        ds_page = find_pane(screen + 0x310, GS("N_vpage"));
        if (ds_page) {
            ds_page[0xb7] |= 1;
        }
        /* This screen has Quit and Confirm along the bottom, 78 pixels apart (the user's screenshot: at the pattern
           screen's +-46 the arrows sat half under them). So here: close together in that gap, and no page number
           (the user: it would take the room the arrows need). The panes are this screen's own copy of the layout. */
        static const char* const nm[5] = {"P_vprv", "P_vprv_s", "P_vnxt", "P_vnxt_s", "T_vpage"};
        for (int k = 0; k < 5; k++) {
            P<u8> p = find_pane(screen + 0x310, GS(nm[k]));
            if (!p) {
                continue;
            }
            if (k == 4) {
                p[0xb7] &= ~1;
            } else {
                *P<float>(p + 0x28) = static_cast<float>((k < 2 ? -DS_X : DS_X) + (k & 1));
            }
        }
    }
    if (!ds_page) {
        return;
    }
    int d = FN(0x521d3c, int, u32)(0x4000) - FN(0x521d3c, int, u32)(0x2000); /* R / L pressed */
    if (U8(TOUCH) && U8(TOUCH + 1)) {
        d = ds_hit(1) - ds_hit(0);
    }
    if (!d) {
        return;
    }
    FN(0x58d3b4, void, u32, float)(0x100040f, 0.0f);
    dpage_go((dpage + d + 13) % 13);
    dpage_icons(screen);
}

void design_tick() { /* every frame (main.c) */
    dpage_tick();
    dsel_tick();
    tab_lock(vstore_pending || vstore_on || vstore_back || qr_on);
    if (vstore_back) { /* back to the pattern screen (the tab bar still has it as its menu: Close left the game
                          "thinking") */
        if (menu_free() && menu_request_(1, 1)) {
            vstore_back = 0;
            vstore_back_seen = 1;
            FN(0x694918, void, u32, int)(U32(0x94f708), dsn_bg_kind); /* BsMenuBg: the kind the pattern screen had
                       (the storage screen sets its plaid, kind 1, then 0 / 0xd; 10 = a room default, not the pencils) */
        }
        return;
    }
    if (vstore_pending) {
        if (!menu_free()) {
            return;
        }
        int ok = qr_mode == 1   ? FN(0x6d2a00, int, u32)(qr_slot)
                 : qr_mode == 2 ? FN(0x6d2f94, int, u32)(qr_slot)
                                : menu_request_(0x5d, 0); /* scan 0x81, make 0x80 */
        if (ok) {
            vstore_pending = 0;
            vstore_on = !qr_mode;
            qr_on = qr_mode != 0;
            vstore_seen = 0;
        }
        return;
    }
    if (!vstore_on && !qr_on) {
        return;
    }
    if (MENU_OPEN) {
        vstore_seen = 1;
    } else if (vstore_seen && U8(MENU_REQ + 2) == 1) { /* ours has closed */
        vstore_on = qr_on = qr_mode = 0;
        vstore_back = 1;
    }
}

int design_busy() { /* main.c: tabs refused meanwhile */
    return vstore_pending || vstore_on || vstore_back || qr_on;
}

/* Saved in data:/vins_designs.dat beside the save: the whole storage block as the screen keeps it (designs at
   +4, slot k = (list*6+page)*4+i at +4 + k*0x870; occupancy bit k&7 of byte +0x25f84 + (k>>3)), with our magic
   in its first word (the shop data's checksum, which the screen does not use), in one write from offset 0 like
   the other .dat files. Written whenever the game commits its save (items.c write_ours), read after the save
   loads; no file = empty storage. Shared by the town's players. */
#define VS_PATH "/vins_designs.dat"
#define VS_MAGIC 0x4e534456 /* "VDSN" */
#define VS_BYTES (0x25f84 + 12)
#define save_write FN(0x1b8e44, int, P<const char>, int, P<const void>, u32, int)
#define save_read FN(0x1b8b74, int, P<const char>, int, P<void>, u32)

BLOB_FN(void, dpage_save); /* the other files' saves, beside this one */
BLOB_FN(void, dpage_load);
BLOB_FN(void, sell_save);
BLOB_FN(void, sell_load);
BLOB_FN(void, cave_save);
BLOB_FN(void, cave_load);
BLOB_FN(void, stones_save);
BLOB_FN(void, stones_load);
BLOB_FN(void, buy_save);
BLOB_FN(void, buy_load);
/* vins_designs.dat is there but could not be read (save_read: 1 read, 5 no such file, other: a failure; or it is not
   ours): never written this session, so the 72 stored designs in it are not replaced by an empty storage (2026-11-26:
   every failure counted as "no file") */
PORT_VAR(int, vs_keep);
#define vs_keep (v_vs_keep.get())
void dsn_save() {
    if (!vs_keep) {
        *P<u32>(vstore) = VS_MAGIC;
        save_write(GS(VS_PATH), 0, vstore, VS_BYTES, 0);
    }
    dpage_save();
    sell_save();
    cave_save();
    stones_save();
    buy_save();
}
void dsn_load() {
    const int r = save_read(GS(VS_PATH), 0, vstore, VS_BYTES);
    vs_keep = r != 5 && (r != 1 || (*P<u32>(vstore) != VS_MAGIC && *P<u32>(vstore) != 0));
    if (vs_keep) {
        LOG_CRITICAL(Core_ARM11, "native port: design: vins_designs.dat could not be read ({}): left as it is, not "
                                 "written this session",
                     r);
    }
    if (r != 1 || *P<u32>(vstore) != VS_MAGIC) {
        for (int i = 0; i < 12; i++) {
            vstore[0x25f84 + i] = 0; /* none: empty storage */
        }
    }
    dpage_load();
    sell_load();
    cave_load();
    stones_load();
    buy_load();
}

} // namespace

bool InstallDesign() {
    return InstallFile("design", {{"c_dsn_setup", ENTRY(c_dsn_setup)},
                                  {"c_dsn_build", ENTRY(c_dsn_build)},
                                  {"c_dsn_decide", ENTRY(c_dsn_decide)},
                                  {"c_dsn_grid", ENTRY(c_dsn_grid)},
                                  {"c_dsn_tick", ENTRY(c_dsn_tick)},
                                  {"c_able_data", ENTRY(c_able_data)},
                                  {"c_able_data_w", ENTRY(c_able_data_w)},
                                  {"design_qr", ENTRY(design_qr)},
                                  {"design_tick", ENTRY(design_tick)},
                                  {"design_busy", ENTRY(design_busy)},
                                  {"dsn_save", ENTRY(dsn_save)},
                                  {"dsn_load", ENTRY(dsn_load)}});
}

} // namespace Native::Port
