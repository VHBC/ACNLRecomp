// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The Interact menu: the mod's own bottom-screen screen (the user's request, 2026-11-14, in place of the talk's choice bubble).

   Seven round buttons on a cream card under the villager's name tag (Pet, Kiss, Compliment / Hang out, Walk, Give top /
   Hug, alone in the middle of a third row since 2026-11-16), a line about the one chosen, and a pill at the bottom
   (Never mind). Hang out opens a second page (My place / Their
   place, Back). The stick or the D-pad moves the ring, A or a tap picks, B goes back. The layout is romfs
   Layout/Vins/vint.arc (the mod's tools/build_vint.py: GRID, PANE, GRID2, BACK there are the tables here); port_vui.cpp
   loads and draws it (int_ui_*), port_main.cpp opens it the way every screen of ours opens (the tab bar's own
   sequence: the player stopped, the tabs and the map away) and does what was picked.

   Kiss is for best friends (or debug mode) and partners: otherwise its button is pale and says so. Confess (the
   relationships, 2026-11-16: port_kiss.cpp) is pale below best friends and not there at all for a partner. */

#include "core/arm/recomp/native/port_game.h"

namespace Native::Port {

namespace {

#define TOUCH 0xad56e0 /* +0 held, +1 changed this frame, +0xa x, +0xc y */
enum { K_A = 1, K_B = 2, K_UP = 0x10000, K_DOWN = 0x20000, K_LEFT = 0x40000, K_RIGHT = 0x80000 };
#define sound FN(0x58c514, void, P<void>, u32)
#define sound_mgr FN(0x584134, P<void>)
#define SE_MOVE 0x100040e
#define SE_DECIDE 0x100040f
BLOB_FN(int, int_ui_start); /* port_vui.cpp */
BLOB_FN(void, int_ui_stop);
BLOB_FN(void, int_ui_show, int);
BLOB_FN(P<u8>, int_ui_pane, P<const char>);
BLOB_FN(P<u8>, int_ui_text, P<const char>);
BLOB_FN(void, pot_ui_say, P<u8>, P<const u16>);
BLOB_FN(void, pot_ui_move, P<u8>, float, float);
BLOB_FN(void, vui_keys, P<u32>, P<u32>);
BLOB_FN(void, vui_put, P<u16>, int, P<const char>);
BLOB_FN(void, vil_name, P<u8>, P<u16>, int); /* friend.c */
BLOB_FN(int, kiss_allowed_for, P<u8>);       /* kiss.c */

/* what a button does: port_main.cpp's interact_act knows these numbers */
enum { ACT_PET, ACT_KISS, ACT_COMPLIMENT, ACT_HANG, ACT_WALK, ACT_GIVE, ACT_MINE, ACT_THEIRS, ACT_HUG, ACT_CONFESS };
struct Button {
    const char* name;
    const char* about;
    s16 x, y;
    s8 pane, act; /* its P_ico_ / T_lab_ (and text slot); what it does */
};
#define PAGE0 8
const Button page0[PAGE0] = {{"Pet", "Give them a gentle pat on the head.", -96, 62, 0, ACT_PET},
                             {"Kiss", "A kiss for your very best friend.", 0, 62, 1, ACT_KISS},
                             {"Compliment", "Say something nice about them.", 96, 62, 2, ACT_COMPLIMENT},
                             {"Hang out", "Spend some time at home together.", -96, 8, 3, ACT_HANG},
                             {"Walk", "Take a stroll around town together.", 0, 8, 4, ACT_WALK},
                             {"Give top", "Give them something of yours to wear.", 96, 8, 5, ACT_GIVE},
                             {"Hug", "Give them a big, warm hug.", 0, -48, 8, ACT_HUG},
                             {"Confess", "Tell them how you really feel.", -96, -48, 9, ACT_CONFESS}};
const Button page1[2] = {{"My place", "Invite them over to your home.", -56, 22, 6, ACT_MINE},
                         {"Their place", "Ask to come over to their home.", 56, 22, 7, ACT_THEIRS}};
#define BACK_Y (-110)
#define SLOT_TITLE 10 /* it_text: the ten names by pane, the title, the pill */
#define SLOT_PILL 11
#define KISS_LOCKED "Only best friends kiss. Keep being kind!"
#define CONFESS_LOCKED "Become best friends first. Keep at it!"

PORT_VAR(int, it_on);
#define it_on (v_it_on.get())
PORT_VAR(int, it_page);
#define it_page (v_it_page.get())
PORT_VAR(int, it_sel); /* a button of the page; its count = the pill */
#define it_sel (v_it_sel.get())
PORT_VAR(int, it_col); /* where across the ring came down from (going up again from the pill) */
#define it_col (v_it_col.get())
PORT_VAR(int, it_kiss);
#define it_kiss (v_it_kiss.get())
PORT_VAR(int, it_confess); /* LoveCanConfess: 0 not close enough yet, 1 yes, 2 partners already (no button) */
#define it_confess (v_it_confess.get())
PORT_VAR(u32, it_frames);
#define it_frames (v_it_frames.get())
PORT_VAR(u16[12][28], it_text); /* the ten names, the title, the pill */
PORT_VAR(u16[64], it_about);

int count() {
    return it_page ? 2 : PAGE0;
}
const Button& button(int i) {
    return it_page ? page1[i] : page0[i];
}
int shown(int i) { /* the button is there (Confess is not, for a partner) */
    return it_page || page0[i].act != ACT_CONFESS || it_confess != 2;
}
/* The ring moves by where the buttons are: left / right round its row, up / down to the nearest one of the next row
   that way (x: where across it is; s: the button it is on, or count() for the pill). -> the button, or count(). */
int across(int s, int dir) {
    const int n = count(), y = button(s).y, x = button(s).x;
    int best = s, wrap = s;
    for (int i = 0; i < n; i++) {
        const Button& b = button(i);
        if (b.y != y || i == s || !shown(i)) {
            continue;
        }
        if ((b.x - x) * dir > 0 && (best == s || (b.x - button(best).x) * dir < 0)) {
            best = i; /* the next one that way */
        }
        if ((b.x - x) * dir < 0 && (wrap == s || (b.x - button(wrap).x) * dir < 0)) {
            wrap = i; /* the far end, to go round to */
        }
    }
    return best != s ? best : wrap;
}
int vertical(int y, int x, int dir) { /* dir +1 up, -1 down; y: where it is (the pill's below every row) */
    const int n = count();
    int best = n, by = 0;
    for (int i = 0; i < n; i++) {
        const Button& b = button(i);
        if ((b.y - y) * dir <= 0 || !shown(i)) {
            continue;
        }
        const int dy = (b.y - y) * dir, dx = b.x > x ? b.x - x : x - b.x;
        const int bdx = best < n ? (button(best).x > x ? button(best).x - x : x - button(best).x) : 0;
        if (best == n || dy < by || (dy == by && dx < bdx)) {
            best = i;
            by = dy;
        }
    }
    return best;
}
P<u8> pane(const char* base, int i) {
    char nm[12];
    int n = 0;
    while (base[n]) {
        nm[n] = base[n];
        n++;
    }
    nm[n] = static_cast<char>('0' + i);
    nm[n + 1] = 0;
    return base[0] == 'T' ? int_ui_text(GS(nm)) : int_ui_pane(GS(nm));
}
void show(P<u8> p, int on) {
    if (p) {
        p[0xb7] = static_cast<u8>((p[0xb7] & ~1) | (on ? 1 : 0));
    }
}
void say(P<u8> tb, int slot, const char* s) {
    const P<u16> buf = GuestOf(&v_it_text.get()[slot][0]);
    vui_put(buf, 28, GS(s));
    pot_ui_say(tb, buf);
}
/* the text's vertex colours (TextBox +0xd8 top RGBA, +0xdc bottom) */
void ink(P<u8> tb, u8 r, u8 g, u8 b) {
    if (tb) {
        for (int k = 0; k < 2; k++) {
            tb[0xd8 + 4 * k] = r;
            tb[0xd9 + 4 * k] = g;
            tb[0xda + 4 * k] = b;
            tb[0xdb + 4 * k] = 255;
        }
    }
}
void refresh() { /* the ring, the line about the chosen button */
    const int n = count();
    /* (the second page's buttons are bigger: a ring of their own, P_sel2) */
    P<u8> ring = int_ui_pane(GS(it_page ? "P_sel2" : "P_sel")), other = int_ui_pane(GS(it_page ? "P_sel" : "P_sel2"));
    P<u8> pill = int_ui_pane(GS("P_selbtn"));
    const char* about;
    show(other, 0);
    if (it_sel >= n) {
        show(ring, 0);
        show(pill, 1);
        about = it_page ? "Back to the other choices." : "Leave them be for now.";
    } else {
        const Button& b = button(it_sel);
        show(pill, 0);
        show(ring, 1);
        pot_ui_move(ring, b.x, b.y);
        about = b.act == ACT_KISS && !it_kiss ? KISS_LOCKED : b.act == ACT_CONFESS && !it_confess ? CONFESS_LOCKED : b.about;
    }
    const P<u16> buf = GuestOf(&v_it_about.get()[0]);
    vui_put(buf, 64, GS(about));
    pot_ui_say(int_ui_text(GS("T_desc")), buf);
}
void set_page(int page) {
    it_page = page;
    it_sel = 0;
    it_col = 0;
    for (int i = 0; i < PAGE0; i++) {
        show(pane("P_ico_", page0[i].pane), !page && shown(i));
        show(pane("T_lab_", page0[i].pane), !page && shown(i));
    }
    for (int i = 0; i < 2; i++) {
        show(pane("P_ico_", page1[i].pane), page);
        show(pane("T_lab_", page1[i].pane), page);
    }
    say(int_ui_text(GS("T_back")), SLOT_PILL, page ? "Back" : "Never mind");
    refresh();
}

/* Show the menu for this villager (its save slot). -> 1 shown; 0: the screen is not there (not loaded, no file) */
int interact_open(P<u8> vil) {
    if (int_ui_start() != 2) {
        return 0;
    }
    for (int i = 0; i < PAGE0; i++) {
        say(pane("T_lab_", page0[i].pane), page0[i].pane, page0[i].name);
    }
    for (int i = 0; i < 2; i++) {
        say(pane("T_lab_", page1[i].pane), page1[i].pane, page1[i].name);
    }
    const P<u16> title = GuestOf(&v_it_text.get()[SLOT_TITLE][0]);
    title[0] = 0;
    if (vil) {
        vil_name(vil, title, 28);
    }
    pot_ui_say(int_ui_text(GS("T_title")), title);
    it_kiss = kiss_allowed_for(vil);
    it_confess = vil ? LoveCanConfess(vil) : 0;
    P<u8> conf = pane("P_ico_", 9);
    if (conf) {
        conf[0xb4] = static_cast<u8>(it_confess ? 255 : 96);
    }
    if (it_confess) {
        ink(pane("T_lab_", 9), 88, 54, 28);
    } else {
        ink(pane("T_lab_", 9), 176, 160, 140);
    }
    P<u8> kiss = pane("P_ico_", ACT_KISS);
    if (kiss) {
        kiss[0xb4] = static_cast<u8>(it_kiss ? 255 : 96); /* (pane alpha) */
    }
    if (it_kiss) {
        ink(pane("T_lab_", ACT_KISS), 88, 54, 28);
    } else {
        ink(pane("T_lab_", ACT_KISS), 176, 160, 140);
    }
    it_frames = 0;
    set_page(0);
    int_ui_show(1);
    it_on = 1;
    return 1;
}

void interact_close() {
    it_on = 0;
    int_ui_stop();
}

/* One frame of the open menu. -> -2 still open; -1 never mind; else what was picked (ACT_*; never ACT_HANG: that is
   the second page). The caller closes it. */
int interact_input() {
    if (!it_on) {
        return -1;
    }
    Local<u32> tk;
    Local<u32> rk;
    vui_keys(tk, rk);
    u32 t = *tk, r = *rk;
    const int n = count();
    int s = it_sel, pick = 0;
    it_frames++;
    P<u8> ring = int_ui_pane(GS(it_page ? "P_sel2" : "P_sel")); /* the ring breathes */
    if (ring) {
        const u32 ph = it_frames % 40;
        ring[0xb4] = static_cast<u8>(255 - (ph < 20 ? ph : 40 - ph) * 5);
    }
    if (s < n) {
        if (r & K_RIGHT) {
            s = across(s, 1);
        }
        if (r & K_LEFT) {
            s = across(s, -1);
        }
        if (r & (K_DOWN | K_UP)) {
            const int dir = (r & K_UP) ? 1 : -1;
            it_col = button(s).x;
            s = vertical(button(s).y, button(s).x, dir); /* (past the top or the bottom row: the pill, as before) */
        }
    } else {
        if (r & K_UP) {
            s = vertical(-1000, it_col, 1); /* the nearest of the lowest row */
        }
        if (r & K_DOWN) {
            s = vertical(1000, it_col, -1); /* round to the top row */
        }
    }
    if (U8(TOUCH) && U8(TOUCH + 1)) {
        const int x = *P<s16>(TOUCH + 0xa) - 160, y = 120 - *P<s16>(TOUCH + 0xc);
        if (x > -62 && x < 62 && y > BACK_Y - 13 && y < BACK_Y + 13) {
            s = n;
            pick = 1;
        }
        for (int i = 0; i < n; i++) {
            if (!shown(i)) {
                continue;
            }
            const int bx = button(i).x, by = button(i).y;
            const int half = it_page ? 38 : 22, below = it_page ? 56 : 34; /* the button and its name under it */
            if (x > bx - half - 8 && x < bx + half + 8 && y < by + half && y > by - below) {
                s = i;
                pick = 1;
            }
        }
    }
    if (s != it_sel) {
        it_sel = s;
        refresh();
        if (!pick) {
            sound(sound_mgr(), SE_MOVE);
        }
    }
    if (t & K_A) {
        pick = 1;
    }
    if (t & K_B) { /* B: as the pill */
        sound(sound_mgr(), SE_DECIDE);
        if (it_page) {
            set_page(0);
            it_sel = ACT_HANG;
            refresh();
            return -2;
        }
        return -1;
    }
    if (!pick) {
        return -2;
    }
    if (it_sel >= n) { /* the pill */
        sound(sound_mgr(), SE_DECIDE);
        if (it_page) {
            set_page(0);
            it_sel = ACT_HANG;
            refresh();
            return -2;
        }
        return -1;
    }
    const int act = button(it_sel).act;
    if ((act == ACT_KISS && !it_kiss) || (act == ACT_CONFESS && !it_confess)) {
        refresh(); /* (its line says why) */
        return -2;
    }
    sound(sound_mgr(), SE_DECIDE);
    if (act == ACT_HANG) {
        set_page(1);
        return -2;
    }
    return act;
}

} // namespace

bool InstallInteract() {
    return InstallFile("interact", {{"interact_open", ENTRY(interact_open)},
                                    {"interact_close", ENTRY(interact_close)},
                                    {"interact_input", ENTRY(interact_input)}});
}

} // namespace Native::Port
