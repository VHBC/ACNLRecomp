// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The mod's blob/vui.c, ported (port.h).

   The mod's own bottom-screen menu box (romfs Layout/Vins/vmenu.arc, the mod's tools/build_vmenu.py): a tall choice
   bubble with a title row and 9 rows, the pointing-hand cursor and a scroll line; pages of rows (blob/vui.h), B goes
   back. Hosted by BsMenuBg (the checkered bottom background, in every room with the tab bar): its create builds
   ours, its execute runs ours, its draw draws ours above the menus and dialogs, its teardown and destructor free
   ours. The pages themselves are the mod's (tables in its memory, their functions its code: blob/main.c), read and
   called where they are. Research: the mod project's work/findings/custom_ui.md */

#include <cstdlib>
#include <string>
#include "common/logging/log.h"
#include "core/arm/recomp/native/port_game.h"

namespace Native::Port {

namespace {

#include "core/arm/recomp/native/port_vmenu_layout.h" /* ROWS, BOX_TOP, ROW_Y0, ... (tools/build_vmenu.py) */

/* A page of the box (blob/vui.h vui_page_t), as the mod keeps it: its functions are the mod's code. */
struct VuiPage {
    u32 title;    /* the title row (ASCII), unless title_fn gives one */
    u32 title_fn; /* void (u16 *out, int cap) */
    u32 count_fn; /* int (void): rows (asked again after every choice) */
    u32 label;    /* void (int i, u16 *out, int cap): row i's text, UTF-16 */
    u32 choose;   /* int (int i): A or a second tap on row i: VUI_STAY / VUI_BACK / VUI_CLOSE */
    u32 leave;    /* void (void), optional: the page is left (B, or VUI_BACK) */
    u32 value;    /* void (int i, u16 *out, int cap), optional: row i's value column (right-aligned) */
    u32 adjust;   /* int (int i, int dir), optional: Left / Right on row i: 1 = changed it */
    u32 enabled;  /* int (int i), optional: 0 = row i greyed out, not choosable */
    u32 tabs;     /* const vui_page_t *const *: a page of tabs: these pages (their titles name the tabs), */
    s32 ntabs;    /* switched with L / R or a tap; up to 4 */
};
static_assert(sizeof(VuiPage) == 44);
enum { VUI_STAY, VUI_BACK, VUI_CLOSE };
using PageP = P<const VuiPage>;
VuiPage page_of(PageP p) {
    return p ? (*p).get() : VuiPage{};
}

#define SCRL_TOP (BOX_TOP + SCRL_Y - SCRL_CAP) /* the scroll line's top, under its cap */
#define PRIORITY 0xb0                          /* draw order: menus 0x80-0x9f, dialogs 0xa0-0xa3 */
#define ARC "Layout/Vins/vmenu.arc"
#define LYT_FILE "m_design_scrn.bclyt" /* (since 2026-11-19 the archive is made from m_design.arc: build_vmenu2.py) */

#define arc_ctor FN(0x1207d8, P<void>, P<void>)
#define arc_dtor FN(0x567ef0, P<void>, P<void>)
#define lyt_ctor FN(0x125e3c, P<void>, P<void>)
#define lyt_dtor FN(0x5bf744, P<void>, P<void>)
#define arc_load FN(0x567e24, int, P<void>, P<const char>)               /* 0 until loaded */
#define lyt_build FN(0x569184, int, P<void>, P<const char>, P<void>, int)
#define lyt_calc FN(0x568c10, void, P<void>)                             /* animate + matrices, per frame */
#define lyt_draw FN(0x569e6c, void, P<void>, P<void>, int)               /* register for a screen (1 = bottom) */
#define renderer FN(0x1323bc, P<void>)
#define lyt_release FN(0x1323b4, void, P<void>, int)
#define pane_find FN(0x56878c, P<u8>, P<void>, P<const char>)
#define text_find FN(0x568a80, P<u8>, P<void>, P<const char>)
#define pane_move FN(0x4b71c8, void, P<void>, P<float>)                  /* SetTranslate */
#define TOUCH 0xad56e0
#define FONTS (P<void>(*P<P<void>>(0x9529bc)))                           /* the game's font manager */
#define font_name FN(0x7480d0, P<u8>, P<void>, int)                      /* -> a string object (+4 the name) */
#define font_get FN(0x52e6c8, P<void>, P<void>, int)
#define font_add FN(0x4b4c6c, P<void>, P<void>, P<const char>, P<void>)  /* (archive + 0xc, name, font) */

u32 vt(P<void> obj, u32 off) { /* an object's virtual function */
    return U32(U32(obj) + off);
}

PORT_VAR(u8[0x248], arc_buf);
#define arc (GuestOf(&v_arc_buf.get()[0]))
PORT_VAR(u8[0x14c], lyt_buf);
#define lyt (GuestOf(&v_lyt_buf.get()[0]))
enum { V_NONE, V_LOADING, V_READY, V_FAILED };
PORT_VAR(int, state);
#define state (v_state.get())
PORT_VAR(int, load_timer);
#define load_timer (v_load_timer.get())
PORT_VAR(int, built);
#define built (v_built.get())
PORT_VAR(P<u8>, host);
#define host (v_host.get())
struct Panes {
    P<u8> t_row[ROWS], s_row[ROWS], n_row[ROWS], n_cur, p_knob, n_scrl, t_title, s_title;
    P<u8> v_row[ROWS], n_title, n_tab[TABS], t_tab[TABS];
    /* the look of 2026-11-19 (build_vmenu2.py): the first page's icons, ON / OFF switches, the lines between rows,
       the tabs' pills (chosen / not) */
    P<u8> p_ico[MAIN_ICONS], p_on[ROWS], p_off[ROWS], p_div[ROWS - 1], n_ton[TABS], n_tof[TABS];
};
PORT_VAR(Panes, panes);
#define t_row (v_panes.get().t_row)
#define s_row (v_panes.get().s_row)
#define n_row (v_panes.get().n_row)
#define n_cur (v_panes.get().n_cur)
#define p_knob (v_panes.get().p_knob)
#define n_scrl (v_panes.get().n_scrl)
#define t_title (v_panes.get().t_title)
#define s_title (v_panes.get().s_title)
#define v_row (v_panes.get().v_row)
#define n_title (v_panes.get().n_title)
#define n_tab (v_panes.get().n_tab)
#define t_tab (v_panes.get().t_tab)
#define p_ico (v_panes.get().p_ico)
#define p_on (v_panes.get().p_on)
#define p_off (v_panes.get().p_off)
#define p_div (v_panes.get().p_div)
#define n_ton (v_panes.get().n_ton)
#define n_tof (v_panes.get().n_tof)

/* ---- the pages shown ---------------------------------------------------------------------------------- */
#define DEPTH 8
struct StackEntry { /* (members named apart from the file's own sel / top) */
    PageP page;
    int e_sel, e_top, e_tab;
};
PORT_VAR(StackEntry[DEPTH], stack);
#define stack (v_stack.get())
PORT_VAR(int, depth); /* stack[depth - 1] is shown */
#define depth (v_depth.get())
PORT_VAR(int, count);
#define count (v_count.get())
PORT_VAR(int, sel);
#define sel (v_sel.get())
PORT_VAR(int, top);
#define top (v_top.get())
PORT_VAR(int, open_);
#define open_ (v_open_.get())
PORT_VAR(int, dirty);
#define dirty (v_dirty.get())
PORT_VAR(int, dragging);
#define dragging (v_dragging.get())
PORT_VAR(int, status_t);
#define status_t (v_status_t.get())
PORT_VAR(u16[ROWS][64], sbuf);
#define sbuf (v_sbuf.get())
PORT_VAR(u16[ROWS][32], vbuf);
#define vbuf (v_vbuf.get())
PORT_VAR(u16[64], tbuf);
#define tbuf (v_tbuf.get())
PORT_VAR(u16[64], status_buf);
#define status_buf (v_status_buf.get())
PORT_VAR(u16[TABS][32], nb_buf);
PORT_VAR(u16[64], full_buf);
template <class T>
P<T> G(T* host_ptr) { /* a buffer of ours as the game sees it */
    return GuestOf(host_ptr);
}
/* the page whose rows are shown: the stacked page, or its current tab */
PageP cur() {
    if (!depth) {
        return 0;
    }
    PageP p = stack[depth - 1].page;
    const VuiPage pg = page_of(p);
    return pg.ntabs ? PageP(*P<u32>(pg.tabs + 4 * stack[depth - 1].e_tab)) : p;
}
int row_on(PageP p, int i) {
    const VuiPage pg = page_of(p);
    return !pg.enabled || FN(pg.enabled, int, int)(i);
}

void vui_put(P<u16> out, int cap, P<const char> s) {
    int n = 0;
    for (; s && s[n] && n < cap - 1; n++) {
        out[n] = static_cast<u8>(s[n]);
    }
    out[n] = 0;
}
void cat_str(P<u16> out, int cap, const char* s) { /* (vui_cat for a string of ours) */
    int n = 0;
    while (n < cap - 1 && out[n]) {
        n++;
    }
    for (; s && *s && n < cap - 1; s++) {
        out[n++] = static_cast<u8>(*s);
    }
    out[n] = 0;
}
void vui_cat(P<u16> out, int cap, P<const char> s) {
    int n = 0;
    while (n < cap - 1 && out[n]) {
        n++;
    }
    for (int k = 0; s && s[k] && n < cap - 1; k++) {
        out[n++] = static_cast<u8>(s[k]);
    }
    out[n] = 0;
}
void vui_cat_n(P<u16> out, int cap, int x) {
    char b[12], o[13];
    int i = 0, k = 0;
    if (x < 0) {
        o[k++] = '-';
        x = -x;
    }
    do {
        b[i++] = static_cast<char>('0' + x % 10);
        x /= 10;
    } while (x && i < 10);
    while (i) {
        o[k++] = b[--i];
    }
    o[k] = 0;
    cat_str(out, cap, o);
}

/* ---- keys -----------------------------------------------------------------------------------------------
   The sead controller (*0x9752d4; the active one's +4 pressed, +0xc repeat), sead's bits. (BsMenuMgr's own key words
   +0x48 / +0x50 use another layout: Up 0x400, Down 0x800; seen in game.) */
enum { K_A = 1, K_B = 2, K_L = 0x2000, K_R = 0x4000, K_UP = 0x10000, K_DOWN = 0x20000, K_LEFT = 0x40000, K_RIGHT = 0x80000 };
P<u8> pad() {
    P<u8> m = *P<P<u8>>(0x9752d4);
    if (!m || !*P<u32>(m + 0xd0) || !*P<P<u8>>(m + 0xd8)) {
        return 0;
    }
    return **P<P<P<u8>>>(m + 0xd8);
}
void keys(u32* pressed, u32* repeat) {
    P<u8> p = pad();
    u32 t = p ? static_cast<u32>(*P<u32>(p + 4)) : 0;
    *pressed = t;
    *repeat = t | (p ? static_cast<u32>(*P<u32>(p + 0xc)) : 0);
}

void set_text(P<u8> tb, P<const u16> s) {
    if (!tb) {
        return;
    }
    FN(vt(tb, 0x78), void, P<void>, P<const u16>, int)(tb, s, 0); /* TextBox::SetString */
}
void visible(P<u8> p, int on) {
    if (p) {
        p[0xb7] = static_cast<u8>((p[0xb7] & ~1) | (on ? 1 : 0));
    }
}
void move_x(P<u8> p, float x) {
    if (!p) {
        return;
    }
    Local<float[3]> v;
    v[0] = x;
    v[1] = *P<float>(p + 0x2c);
    v[2] = *P<float>(p + 0x30);
    pane_move(p, v);
}
void move_y(P<u8> p, float y) {
    if (!p) {
        return;
    }
    Local<float[3]> v;
    v[0] = *P<float>(p + 0x28);
    v[1] = y;
    v[2] = *P<float>(p + 0x30);
    pane_move(p, v);
}

/* The debug menu's look: since 2026-11-19 the panes carry their own colours (Fable's art, build_vmenu2.py: cream card,
   green tag, brown ink), so nothing is tinted any more (the old box was green frames tinted over a dark fill). */
void apply_tint() {}
/* the text's vertex colours (TextBox +0xd8 top RGBA, +0xdc bottom; SetVtxColorElement) */
void colour8(P<u8> tb, const u8* c) {
    if (tb) {
        for (int i = 0; i < 8; i++) {
            tb[0xd8 + i] = c[i];
        }
    }
}
const u8 TITLE_C[8] = {255, 249, 228, 255, 255, 249, 228, 255},   /* cream on the green tag */
         STATUS_C[8] = {255, 240, 150, 255, 255, 222, 100, 255},  /* a status line: yellow on the tag */
         ROW_C[8] = {88, 54, 28, 255, 88, 54, 28, 255},          /* the ink */
         ROW_SEL_C[8] = {66, 38, 16, 255, 66, 38, 16, 255},      /* on the yellow band */
         GREY_C[8] = {180, 161, 138, 255, 180, 161, 138, 255},   /* can't be chosen */
         TAB_ON_C[8] = {255, 249, 228, 255, 255, 249, 228, 255}, TAB_C[8] = {96, 124, 66, 255, 96, 124, 66, 255};
void page_title(PageP p, u16* o) { /* (o: a buffer of ours) */
    o[0] = 0;
    if (!p) {
        return;
    }
    const VuiPage pg = page_of(p);
    if (pg.title_fn) {
        FN(pg.title_fn, void, P<u16>, int)(G(o), 64);
    } else {
        vui_put(G(o), 64, P<const char>(pg.title));
    }
}
void show_title() { /* the page's title (or its tabs), or a status line for a moment */
    PageP p = depth ? stack[depth - 1].page : PageP();
    const VuiPage pg = p ? page_of(p) : VuiPage{};
    int tabs = p && pg.ntabs && !status_t;
    visible(n_title, !tabs);
    for (int k = 0; k < TABS; k++) {
        visible(n_tab[k], tabs && k < pg.ntabs);
        if (!tabs || k >= pg.ntabs) {
            continue;
        }
        move_x(n_tab[k], (static_cast<float>(k) - static_cast<float>(pg.ntabs - 1) / 2) * TAB_W); /* centred, however many */
        u16(&nb)[TABS][32] = v_nb_buf.get();
        u16* full = v_full_buf.get();
        page_title(PageP(*P<u32>(pg.tabs + 4 * k)), full);
        int n = 0;
        for (; full[n] && n < 31; n++) {
            nb[k][n] = full[n];
        }
        nb[k][n] = 0;
        const int chosen = k == stack[depth - 1].e_tab;
        colour8(t_tab[k], chosen ? TAB_ON_C : TAB_C);
        visible(n_ton[k], chosen);
        visible(n_tof[k], !chosen);
        set_text(t_tab[k], G(&nb[k][0]));
    }
    if (tabs) {
        return;
    }
    if (status_t) {
        colour8(t_title, STATUS_C);
        set_text(t_title, G(&status_buf[0]));
        set_text(s_title, G(&status_buf[0]));
        return;
    }
    page_title(p, tbuf);
    colour8(t_title, TITLE_C);
    set_text(t_title, G(&tbuf[0]));
    set_text(s_title, G(&tbuf[0]));
}
void refresh() {
    PageP p = cur();
    const VuiPage pg = p ? page_of(p) : VuiPage{};
    count = p ? FN(pg.count_fn, int)() : 0;
    if (sel >= count) {
        sel = count ? count - 1 : 0;
    }
    if (top > sel) {
        top = sel;
    }
    if (count <= ROWS) {
        top = 0;
    } else if (top > count - ROWS) {
        top = count - ROWS;
    }
    if (sel >= top + ROWS) {
        top = sel - ROWS + 1;
    }
    show_title();
    /* the first page: an icon left of each row (P_ico_nn in its rows' order), the text moved over for it */
    const int main_page = p && p.a == ModVarAddr("PG_MAIN") && count <= MAIN_ICONS;
    for (int i = 0; i < MAIN_ICONS; i++) {
        const int shown = main_page && i < count && i >= top && i < top + ROWS;
        visible(p_ico[i], shown);
        if (shown) {
            move_y(p_ico[i], ROW_Y0 + ROW_DY * static_cast<float>(i - top));
        }
    }
    /* the dotted lines between rows: one pane for all eight (each pane costs commands), shown when the rows fill
       the box */
    visible(p_div[0], count - top >= ROWS);
    for (int r = 0; r < ROWS; r++) {
        int i = top + r, on = i < count && row_on(p, i);
        const u8* c = !on ? GREY_C : i == sel ? ROW_SEL_C : ROW_C; /* greyed, under the cursor, plain */
        colour8(t_row[r], c);
        colour8(v_row[r], c);
        move_x(t_row[r], main_page ? TEXT_X + ICON_SHIFT : TEXT_X);
        sbuf[r][0] = 0;
        vbuf[r][0] = 0;
        if (i < count) {
            FN(pg.label, void, int, P<u16>, int)(i, G(&sbuf[r][0]), 64);
        }
        int sw = 0; /* a value of exactly ON / OFF: a switch instead of the word (1 on, 2 off) */
        if (i < count && pg.value) {
            FN(pg.value, void, int, P<u16>, int)(i, G(&vbuf[r][0]), 32);
            const u16* v = &vbuf[r][0];
            sw = v[0] == 'O' && v[1] == 'N' && !v[2] ? 1 : v[0] == 'O' && v[1] == 'F' && v[2] == 'F' && !v[3] ? 2 : 0;
            if (pg.adjust && on && i == sel && !sw) { /* a value Left / Right changes: < x > */
                u16 t[32];
                int n = 0;
                t[n++] = '<';
                t[n++] = ' ';
                for (int k = 0; vbuf[r][k] && n < 28; k++) {
                    t[n++] = vbuf[r][k];
                }
                t[n++] = ' ';
                t[n++] = '>';
                t[n] = 0;
                for (int k = 0; k <= n; k++) {
                    vbuf[r][k] = t[k];
                }
            }
        }
        set_text(t_row[r], G(&sbuf[r][0]));
        set_text(s_row[r], G(&sbuf[r][0]));
        set_text(v_row[r], G(&vbuf[r][0]));
        visible(v_row[r], vbuf[r][0] != 0 && !sw); /* (not drawn when empty) */
        visible(p_on[r], sw == 1);
        visible(p_off[r], sw == 2);
        visible(n_row[r], i < count);
    }
    visible(n_cur, count > 0);
    move_y(n_cur, ROW_Y0 + ROW_DY * (sel - top));
    visible(n_scrl, count > ROWS);
    if (count > ROWS) {
        move_y(p_knob, -SCRL_CAP - KNOB / 2 - (TRACK - KNOB) * static_cast<float>(top) / static_cast<float>(count - ROWS));
    }
    dirty = 0;
}

/* Text panes find their fonts (the layout's fnl1: Garden_msg_size16, Garden_ruby) through the archive object; the
   game's menus register the two global fonts on theirs before building (0x1fb83c). Without a font a text pane
   takes no string. */
void add_fonts_to(P<u8> a) {
    P<void> fm = FONTS;
    if (!fm) {
        return;
    }
    for (int n = 0; n < 2; n++) {
        P<u8> o = font_name(fm, n);
        if (!o) {
            continue;
        }
        FN(vt(o, 8), void, P<void>)(o);
        font_add(a + 0xc, *P<P<const char>>(o + 4), font_get(fm, n));
    }
}
void add_fonts() {
    add_fonts_to(arc);
}

void string_buffer(P<u8> tb, int len) { /* a text box's own string buffer (TextBox vt+0x70) */
    FN(vt(tb, 0x70), void, P<void>, int, int)(tb, len, 0);
}
void setup_panes() {
    for (int r = 0; r < ROWS; r++) {
        const std::string num{static_cast<char>('0' + r / 10), static_cast<char>('0' + r % 10)};
        t_row[r] = text_find(lyt, GS(("T_row_" + num).c_str()));
        s_row[r] = text_find(lyt, GS(("S_row_" + num).c_str()));
        n_row[r] = pane_find(lyt, GS(("N_row_" + num).c_str()));
        v_row[r] = text_find(lyt, GS(("V_row_" + num).c_str()));
        P<u8> tbs[3] = {t_row[r], s_row[r], v_row[r]};
        for (int k = 0; k < 3; k++) { /* string buffers */
            if (tbs[k]) {
                string_buffer(tbs[k], k < 2 ? 64 : 32); /* values: 32 */
            }
        }
    }
    for (int k = 0; k < TABS; k++) {
        const std::string num(1, static_cast<char>('0' + k));
        t_tab[k] = text_find(lyt, GS(("T_tab_" + num).c_str()));
        n_tab[k] = pane_find(lyt, GS(("N_tab_" + num).c_str()));
        if (t_tab[k]) {
            string_buffer(t_tab[k], 32);
        }
    }
    for (int i = 0; i < MAIN_ICONS; i++) {
        const std::string num{static_cast<char>('0' + i / 10), static_cast<char>('0' + i % 10)};
        p_ico[i] = pane_find(lyt, GS(("P_ico_" + num).c_str()));
    }
    for (int r = 0; r < ROWS; r++) {
        const std::string num{static_cast<char>('0' + r / 10), static_cast<char>('0' + r % 10)};
        p_on[r] = pane_find(lyt, GS(("P_on_" + num).c_str()));
        p_off[r] = pane_find(lyt, GS(("P_off_" + num).c_str()));

    }
    for (int k = 0; k < TABS; k++) {
        const std::string num(1, static_cast<char>('0' + k));
        n_ton[k] = pane_find(lyt, GS(("N_ton_" + num).c_str()));
        n_tof[k] = pane_find(lyt, GS(("N_tof_" + num).c_str()));
    }
    p_div[0] = pane_find(lyt, GS("P_div"));
    n_title = pane_find(lyt, GS("N_title"));
    n_cur = pane_find(lyt, GS("N_cur"));
    p_knob = pane_find(lyt, GS("P_knob"));
    n_scrl = pane_find(lyt, GS("N_scrl"));
    t_title = text_find(lyt, GS("T_title"));
    s_title = text_find(lyt, GS("S_title"));
    for (int k = 0; k < 2; k++) {
        P<u8> tb = k ? s_title : t_title;
        if (tb) {
            string_buffer(tb, 64);
        }
    }
    apply_tint();
}

/* ---- the host's steps ------------------------------------------------------------------------------- */
/* The layout's GPU command list (the 4th argument of the build) comes from a pool every layout shares. 0x4000
   overflowed once the box had value columns (the item list crashed); 0x10000 left too little for others (the
   pockets' ltr_icon failed to build: a crash); so did 0x6000. Building it on open and freeing it on close froze the
   game, so it is built once, small: the value columns and tabs have no shadows and are hidden on pages without them
   (the text drawn is what fills the list). 2026-11-20: the new look (more picture panes) drew up to 0x75d0 into 0x4800
   and wrote over the graphics heap past it (a corrupt free list: the item list's layout crashed, the game crawled);
   the sliced pieces are one pane each now and the list 0x10000: graphicHeap has 8.7 MB free (the notes above are from
   when it had about 1). Text is most of it (a row of 16 letters and its value ~1.5 KB); the self-test (test copy,
   ACNL_VUI_SELFTEST) measured 0x4b20 (first page), 0x5c30 (Toggles), 0x6cc0 (UI test's long list); a page past three
   quarters is logged once (vui_exec). */
#define CMD_SIZE 0x10000
int build_layout() {
    if (built) {
        return 1;
    }
    lyt_ctor(lyt);
    *P<u32>(lyt + 0xec) = arc.a; /* the layout's archive */
    if (!lyt_build(lyt, GS(LYT_FILE), 0, CMD_SIZE)) {
        lyt_dtor(lyt);
        return 0;
    }
    built = 1;
    lyt[0xc] = PRIORITY;
    setup_panes();
    dirty = 1;
    return 1;
}
void drop_layout() {
    if (!built) {
        return;
    }
    lyt_release(lyt, 0);
    lyt_dtor(lyt);
    built = 0;
}
void vui_free() {
    if (state == V_NONE) {
        return;
    }
    open_ = 0;
    drop_layout();
    arc_dtor(arc);
    state = V_NONE;
    host = 0;
}
void vui_init(P<u8> bg) {
    vui_free();
    arc_ctor(arc);
    state = V_LOADING;
    load_timer = 0;
    host = bg;
}
void back() { /* B: the page before, or close at the first */
    PageP p = depth ? stack[depth - 1].page : PageP(), c = cur();
    if (c && c != p) {
        const VuiPage cg = page_of(c);
        if (cg.leave) {
            FN(cg.leave, void)();
        }
    }
    if (p) {
        const VuiPage pg = page_of(p);
        if (pg.leave) {
            FN(pg.leave, void)();
        }
    }
    if (depth > 1) {
        depth--;
        sel = stack[depth - 1].e_sel;
        top = stack[depth - 1].e_top;
        dirty = 1;
    } else {
        depth = 0;
        open_ = 0;
    }
}
void choose() {
    PageP p = cur();
    int d = depth;
    if (!row_on(p, sel)) {
        return; /* greyed out */
    }
    stack[depth - 1].e_sel = sel;
    stack[depth - 1].e_top = top;
    const VuiPage pg = page_of(p);
    int r = pg.choose ? FN(pg.choose, int, int)(sel) : VUI_STAY;
    if (r == VUI_CLOSE) {
        depth = 0;
        open_ = 0;
        return;
    }
    if (r == VUI_BACK && depth == d) {
        back();
    }
    dirty = 1;
}
void set_tab(int k) {
    if (k == stack[depth - 1].e_tab) {
        return;
    }
    stack[depth - 1].e_tab = k;
    sel = 0;
    top = 0;
    dirty = 1;
}
/* The box's GPU command list (lyt +0x100 its id; the driver's lists hash on id & 0x1f from 0xadf8c0 +0x1c, chained at
   +0x40: +8 its size, +0xc what the last frame used). */
int vui_open_page(PageP p, int start);
u32 cmd_used(u32* size) {
    const u32 id = U32(lyt + 0x100);
    int n = 0;
    for (u32 o = U32(0xadf8c0 + 0x1c + 4 * (id & 0x1f)); o && n < 64; o = U32(o + 0x40), n++) {
        if (U32(o) == id) {
            *size = U32(o + 8);
            return U32(o + 0xc);
        }
    }
    *size = 0;
    return 0;
}
void vui_push(PageP p, int start);
void set_tab(int k);
/* (test copy only, environment ACNL_VUI_SELFTEST: its boot test) the box opened on a few pages by itself, each one's
   command list use logged (2026-11-20: the new look overran CMD_SIZE and corrupted the graphics heap) */
void self_test() {
    static const bool on = std::getenv("ACNL_VUI_SELFTEST") != nullptr;
    static int t = 0;
    static u32 peak = 0;
    if (!on || state != V_READY) {
        return;
    }
    static const char* const steps[] = {"PG_MAIN", "PG_TOGGLES", "PG_UITEST", "tab 1", "tab 2", nullptr};
    t++;
    u32 size = 0;
    const u32 used = open_ ? cmd_used(&size) : 0;
    if (used > peak) {
        peak = used;
    }
    if (t % 60 != 0 || t / 60 > 6) {
        return;
    }
    const int k = t / 60 - 1;
    if (k > 0) {
        LOG_INFO(Core_ARM11, "native port: vui: self-test: {} drew {:#x} of {:#x} bytes of commands at most", steps[k - 1], peak,
                 size);
    }
    peak = 0;
    const char* s = steps[k];
    if (!s) {
        open_ = 0;
        return;
    }
    if (k == 0) {
        vui_open_page(PageP(ModVarAddr(s)), 0);
    } else if (s[0] == 'P') {
        vui_push(PageP(ModVarAddr(s)), 0);
    } else {
        set_tab(s[4] - '0');
    }
}
void vui_exec() {
    self_test();
    if (state == V_READY && open_) { /* the last frame's commands, against the list's size (see CMD_SIZE) */
        static bool warned = false;
        u32 size = 0;
        const u32 used = warned ? 0 : cmd_used(&size);
        if (size && used > size / 4 * 3) {
            warned = true;
            LOG_WARNING(Core_ARM11, "native port: vui: a page drew {:#x} of {:#x} bytes of GPU commands: CMD_SIZE wants to grow",
                        used, size);
        }
    }
    if (state == V_LOADING) {
        if (arc_load(arc, GS(ARC))) {
            add_fonts();
            state = build_layout() ? V_READY : V_FAILED;
            static int told = 0; /* (once a game run) */
            if (!told++) {
                LOG_INFO(Core_ARM11, "native port: vui: the menu box {}", state == V_READY ? "is ready" : "could not be built");
            }
        } else if (++load_timer > 600) {
            state = V_FAILED; /* no such file */
            LOG_ERROR(Core_ARM11, "native port: vui: {} did not load", ARC);
        }
        return;
    }
    if (state != V_READY || !open_) {
        return;
    }
    u32 trig, rep;
    keys(&trig, &rep);
    int old_sel = sel, old_top = top;
    if (rep & K_DOWN) {
        sel = sel + 1 < count ? sel + 1 : 0;
    }
    if (rep & K_UP) {
        sel = sel > 0 ? sel - 1 : count - 1;
    }
    PageP cp = cur();
    const VuiPage cpg = page_of(cp);
    int lr = (rep & K_RIGHT) ? 1 : (rep & K_LEFT) ? -1 : 0;
    if (lr && count > 0 && cpg.adjust && row_on(cp, sel)) { /* a value: change it */
        if (FN(cpg.adjust, int, int, int)(sel, lr)) {
            dirty = 1;
        }
    } else if (lr > 0) { /* else a page */
        sel += ROWS;
        if (sel >= count) {
            sel = count - 1;
        }
    } else if (lr < 0) {
        sel -= ROWS;
        if (sel < 0) {
            sel = 0;
        }
    }
    const VuiPage spg = page_of(stack[depth - 1].page);
    int tabd = (trig & K_R) ? 1 : (trig & K_L) ? -1 : 0;
    if (tabd && spg.ntabs > 1) {
        set_tab((stack[depth - 1].e_tab + tabd + spg.ntabs) % spg.ntabs);
    }
    const int held = U8(TOUCH), edge = U8(TOUCH + 1), tx = *P<s16>(TOUCH + 0xa), ty = *P<s16>(TOUCH + 0xc);
    int sx = 160 + static_cast<int>(BOX_W / 2) - 30; /* the scroll column (right edge of the box) */
    if (!held) {
        dragging = 0;
    } else if (edge && tx >= sx && count > ROWS) {
        dragging = 1; /* a touch that began on it */
    }
    if (dragging) { /* scroll with it wherever it goes, until let go */
        int y = ty - static_cast<int>(120.0f - SCRL_TOP + KNOB / 2); /* the knob's centre's range on screen */
        int span = static_cast<int>(TRACK - KNOB);
        int nt = y < 0 ? 0 : (y * (count - ROWS) + span / 2) / span;
        top = nt < 0 ? 0 : nt > count - ROWS ? count - ROWS : nt;
        if (sel < top) {
            sel = top;
        }
        if (sel >= top + ROWS) {
            sel = top + ROWS - 1;
        }
    } else if (held && edge && spg.ntabs && ty < static_cast<int>(120.0f - BOX_TOP - ROW_Y0) - 10) { /* a tab */
        int x = tx - 160 + static_cast<int>(TAB_W * spg.ntabs / 2); /* (the tabs are centred) */
        int k = x >= 0 ? x / static_cast<int>(TAB_W) : -1;
        if (k >= 0 && k < spg.ntabs) {
            set_tab(k);
        }
    } else if (held && edge) { /* a tap on a row: the cursor there; again: choose it */
        int x = tx, y = ty;
        int y0 = static_cast<int>(120.0f - BOX_TOP - ROW_Y0) - 10; /* the first row's top edge on screen; rows 20 apart */
        int r = y >= y0 ? (y - y0) / 20 : -1;
        int vx = 160 + static_cast<int>(VAL_RIGHT) - static_cast<int>(VAL_W) / 2; /* the value column's middle */
        if (x > 160 - static_cast<int>(BOX_W / 2) && x < sx && r >= 0 && r < ROWS && top + r < count) {
            if (sel == top + r && cpg.adjust && cpg.value && x > vx - 50 && row_on(cp, sel)) { /* on its value: */
                if (FN(cpg.adjust, int, int, int)(sel, x < vx ? -1 : 1)) {
                    dirty = 1; /* the left half less, the right more */
                }
            } else if (sel == top + r) {
                choose();
                return;
            } else {
                sel = top + r;
            }
        }
    }
    if (count > 0) {
        if (sel < top) {
            top = sel;
        }
        if (sel >= top + ROWS) {
            top = sel - ROWS + 1;
        }
    }
    if ((trig & K_A) && count > 0) {
        choose();
        return;
    }
    if (trig & K_B) {
        back();
        return;
    }
    if (status_t && --status_t == 0) {
        show_title();
    }
    if (dirty || sel != old_sel || top != old_top) {
        refresh();
    }
    lyt_calc(lyt);
}
void vui_draw() {
    if (state == V_READY && open_ && built) {
        lyt_draw(renderer(), lyt, 1);
    }
}

/* Leif's planter screen (romfs Layout/Vins/vpot.arc, the mod's tools/build_vpot.py; potting runs it): two layouts of
   an archive loaded for the occasion, bottom screen and top, built, run and drawn here beside the box. */
#define POT_ARC "Layout/Vins/vpot.arc"
#define SELL_ARC "Layout/Vins/vsell.arc"
const char* const pot_file[2] = {"m_design_scrn.bclyt", "m_design_icon.bclyt"};
const char* const sell_file[1] = {"m_design_scrn.bclyt"};
const char* parc_path; /* (meaningful while pstate is not 0) */
const char* const* parc_files;
int parc_count;
PORT_VAR(u8[0x248], parc_buf);
#define parc (GuestOf(&v_parc_buf.get()[0]))
PORT_VAR(u8[2][0x14c], plyt_buf);
P<u8> plyt(int i) {
    return GuestOf(&v_plyt_buf.get()[i][0]);
}
PORT_VAR(int, pstate); /* 0 none, 1 loading, 2 ready, 3 failed */
#define pstate (v_pstate.get())
PORT_VAR(int, ptimer);
#define ptimer (v_ptimer.get())
PORT_VAR(int, pbuilt);
#define pbuilt (v_pbuilt.get())
PORT_VAR(int, pshow);
#define pshow (v_pshow.get())
void pot_ui_stop() {
    pshow = 0;
    for (int i = 0; i < pbuilt; i++) {
        lyt_release(plyt(i), 0);
        lyt_dtor(plyt(i));
    }
    pbuilt = 0;
    if (pstate) {
        arc_dtor(parc);
    }
    pstate = 0;
}
int ui_start(const char* path, const char* const* files, int n) {
    if (!pstate) {
        parc_path = path;
        parc_files = files;
        parc_count = n;
        arc_ctor(parc);
        pstate = 1;
        ptimer = 0;
    }
    return pstate;
}
int pot_ui_start() { /* -> 2 ready, 3 failed, else still loading */
    return ui_start(POT_ARC, pot_file, 2);
}
int sell_ui_start() {
    return ui_start(SELL_ARC, sell_file, 1);
}
void pot_ui_show(int on) {
    pshow = on;
}
P<u8> pot_ui_pane(P<const char> name) {
    return pbuilt ? pane_find(plyt(0), name) : P<u8>();
}
P<u8> pot_ui_text(P<const char> name) {
    return pbuilt ? text_find(plyt(0), name) : P<u8>();
}
void pot_ui_say(P<u8> tb, P<const u16> s) {
    set_text(tb, s);
}
void pot_ui_move(P<u8> p, float x, float y) {
    if (!p) {
        return;
    }
    Local<float[3]> v;
    v[0] = x;
    v[1] = y;
    v[2] = 0.0f;
    pane_move(p, v);
}
void pot_ui_exec() {
    if (pstate == 1) {
        if (arc_load(parc, GS(parc_path))) {
            add_fonts_to(parc);
            pstate = 2;
            for (int i = 0; i < parc_count; i++) {
                lyt_ctor(plyt(i));
                *P<u32>(plyt(i) + 0xec) = parc.a;
                if (!lyt_build(plyt(i), GS(parc_files[i]), 0, 0x3000)) {
                    lyt_dtor(plyt(i));
                    pstate = 3;
                    break;
                }
                plyt(i)[0xc] = PRIORITY;
                pbuilt = i + 1;
            }
        } else if (++ptimer > 600) {
            pstate = 3; /* no such file */
        }
        return;
    }
    if (pstate == 2 && (pshow & 1)) {
        lyt_calc(plyt(0));
        lyt_calc(plyt(1));
    }
    if (pstate == 2 && (pshow & 2)) {
        lyt_calc(plyt(0));
    }
}
void pot_ui_draw() {
    if (pstate == 2 && (pshow & 1)) {
        lyt_draw(renderer(), plyt(0), 1);
        lyt_draw(renderer(), plyt(1), 0);
    }
    if (pstate == 2 && (pshow & 2)) {
        lyt_draw(renderer(), plyt(0), 0);
    }
}
/* The Interact menu's screen (romfs Layout/Vins/vint.arc, the mod's tools/build_vint.py; port_interact.cpp runs it):
   an archive of its own beside the planter / sell one (both may be loaded at once), one bottom-screen layout, loaded
   when the Interact button is tapped and dropped when the menu closes. */
#define INT_ARC "Layout/Vins/vint.arc"
#define INT_FILE "m_design_scrn.bclyt"
#define INT_CMD 0x4800
PORT_VAR(u8[0x248], iarc_buf);
#define iarc (GuestOf(&v_iarc_buf.get()[0]))
PORT_VAR(u8[0x14c], ilyt_buf);
#define ilyt (GuestOf(&v_ilyt_buf.get()[0]))
PORT_VAR(int, istate); /* 0 none, 1 loading, 2 ready, 3 failed */
#define istate (v_istate.get())
PORT_VAR(int, itimer);
#define itimer (v_itimer.get())
PORT_VAR(int, ibuilt);
#define ibuilt (v_ibuilt.get())
PORT_VAR(int, ishow);
#define ishow (v_ishow.get())
void int_ui_stop() {
    ishow = 0;
    if (ibuilt) {
        lyt_release(ilyt, 0);
        lyt_dtor(ilyt);
    }
    ibuilt = 0;
    if (istate) {
        arc_dtor(iarc);
    }
    istate = 0;
}
int int_ui_start() { /* -> 2 ready, 3 failed, else still loading */
    if (!istate) {
        if (!host) {
            return 3; /* (no room for it to live in: no menu background here) */
        }
        arc_ctor(iarc);
        istate = 1;
        itimer = 0;
    }
    return istate;
}
void int_ui_show(int on) {
    ishow = on;
}
P<u8> int_ui_pane(P<const char> name) {
    return ibuilt ? pane_find(ilyt, name) : P<u8>();
}
P<u8> int_ui_text(P<const char> name) {
    return ibuilt ? text_find(ilyt, name) : P<u8>();
}
void int_ui_exec() {
    if (istate == 1) {
        if (arc_load(iarc, GS(INT_ARC))) {
            add_fonts_to(iarc);
            lyt_ctor(ilyt);
            *P<u32>(ilyt + 0xec) = iarc.a;
            if (!lyt_build(ilyt, GS(INT_FILE), 0, INT_CMD)) {
                lyt_dtor(ilyt);
                istate = 3;
                return;
            }
            ilyt[0xc] = PRIORITY;
            ibuilt = 1;
            istate = 2;
        } else if (++itimer > 600) {
            istate = 3; /* no such file */
        }
        return;
    }
    if (istate == 2 && ishow) {
        lyt_calc(ilyt);
    }
}
void int_ui_draw() {
    if (istate == 2 && ishow) {
        lyt_draw(renderer(), ilyt, 1);
    }
}
void vui_keys(P<u32> pressed, P<u32> repeat) {
    u32 t, r;
    keys(&t, &r);
    *pressed = t;
    *repeat = r;
}

/* BsMenuBg (vtable 0x8f8904) slots, through the jump table */
int c_bg_create(P<u8> bg) {
    int r = FN(0x694f0c, int, P<void>)(bg);
    if (r == 2) {
        vui_init(bg);
    }
    return r;
}
int c_bg_exec(P<u8> bg) {
    if (bg == host) {
        vui_exec();
        pot_ui_exec();
        int_ui_exec();
    }
    return FN(0x69511c, int, P<void>)(bg);
}
int c_bg_draw(P<u8> bg) {
    int r = FN(0x694eb0, int, P<void>)(bg);
    if (bg == host) {
        vui_draw();
        pot_ui_draw();
        int_ui_draw();
    }
    return r;
}
int c_bg_stop(P<u8> bg) {
    if (bg == host) {
        open_ = 0;
        drop_layout();
        pot_ui_stop();
        int_ui_stop();
    }
    return FN(0x6951d8, int, P<void>)(bg);
}
P<void> c_bg_dtor(P<u8> bg) {
    if (bg == host) {
        pot_ui_stop();
        int_ui_stop();
        vui_free();
    }
    return FN(0x6954b0, P<void>, P<void>)(bg);
}
P<void> c_bg_ddtor(P<u8> bg) {
    if (bg == host) {
        pot_ui_stop();
        int_ui_stop();
        vui_free();
    }
    return FN(0x69551c, P<void>, P<void>)(bg);
}

/* ---- for the menus (main.c) ------------------------------------------------------------------------- */
int vui_ready() {
    return state == V_READY;
}
void vui_push(PageP p, int start);
int vui_open_page(PageP p, int start) {
    if (state != V_READY || !p || !build_layout()) {
        return 0;
    }
    depth = 0;
    status_t = 0;
    vui_push(p, start);
    open_ = 1;
    dragging = 0;
    return 1;
}
void vui_push(PageP p, int start) {
    if (depth) {
        stack[depth - 1].e_sel = sel;
        stack[depth - 1].e_top = top;
    }
    if (depth >= DEPTH) {
        depth = DEPTH - 1;
    }
    stack[depth].page = p;
    stack[depth].e_sel = start;
    stack[depth].e_top = 0;
    stack[depth].e_tab = 0;
    depth++;
    sel = start < 0 ? 0 : start;
    top = sel >= ROWS ? sel - ROWS + 1 : 0;
    dirty = 1;
}
void vui_status(P<const char> s) {
    vui_put(G(&status_buf[0]), 64, s);
    status_t = 75;
    dirty = 1;
}
int vui_is_open() {
    return open_;
}

} // namespace

/// The text helpers every menu page uses: the C code's and this file's, for a set of strings and numbers.
int TestVui() {
    Local<u16[64]> theirs;
    Local<u16[64]> mine;
    int differ = 0;
    const char* texts[] = {"", "A", "Debug menu", "Town music", "0123456789012345678901234567890123456789012345678901234567890123456789"};
    const int nums[] = {0, 7, -42, 100, 2147483647, -2147483647};
    const auto same = [&]() {
        for (int i = 0; i < 64; i++) {
            if (theirs[i] != mine[i]) {
                return false;
            }
            if (!mine[i]) {
                return true;
            }
        }
        return true;
    };
    for (const char* t : texts) {
        for (const int cap : {1, 8, 64}) {
            CallOriginal("vui_put", {theirs.a, static_cast<u32>(cap), GS(t).a});
            vui_put(mine.ptr(), cap, GS(t));
            differ += !same();
            CallOriginal("vui_cat", {theirs.a, static_cast<u32>(cap), GS("+cat").a});
            vui_cat(mine.ptr(), cap, GS("+cat"));
            differ += !same();
            for (const int n : nums) {
                CallOriginal("vui_cat_n", {theirs.a, static_cast<u32>(cap), static_cast<u32>(n)});
                vui_cat_n(mine.ptr(), cap, n);
                differ += !same();
            }
        }
    }
    LOG_INFO(Core_ARM11, "native port: vui: {} of {} texts differ from the C code's", differ, 5 * 3 * 8);
    return differ ? 1 : 0;
}

bool InstallVui() {
    return InstallFile("vui", {{"vui_put", ENTRY(vui_put)},
                               {"vui_cat", ENTRY(vui_cat)},
                               {"vui_cat_n", ENTRY(vui_cat_n)},
                               {"pot_ui_stop", ENTRY(pot_ui_stop)},
                               {"pot_ui_start", ENTRY(pot_ui_start)},
                               {"sell_ui_start", ENTRY(sell_ui_start)},
                               {"pot_ui_show", ENTRY(pot_ui_show)},
                               {"pot_ui_pane", ENTRY(pot_ui_pane)},
                               {"pot_ui_text", ENTRY(pot_ui_text)},
                               {"pot_ui_say", ENTRY(pot_ui_say)},
                               {"pot_ui_move", ENTRY(pot_ui_move)},
                               {"vui_keys", ENTRY(vui_keys)},
                               {"int_ui_start", ENTRY(int_ui_start)},
                               {"int_ui_stop", ENTRY(int_ui_stop)},
                               {"int_ui_show", ENTRY(int_ui_show)},
                               {"int_ui_pane", ENTRY(int_ui_pane)},
                               {"int_ui_text", ENTRY(int_ui_text)},
                               {"c_bg_create", ENTRY(c_bg_create)},
                               {"c_bg_exec", ENTRY(c_bg_exec)},
                               {"c_bg_draw", ENTRY(c_bg_draw)},
                               {"c_bg_stop", ENTRY(c_bg_stop)},
                               {"c_bg_dtor", ENTRY(c_bg_dtor)},
                               {"c_bg_ddtor", ENTRY(c_bg_ddtor)},
                               {"vui_ready", ENTRY(vui_ready)},
                               {"vui_open_page", ENTRY(vui_open_page)},
                               {"vui_push", ENTRY(vui_push)},
                               {"vui_status", ENTRY(vui_status)},
                               {"vui_is_open", ENTRY(vui_is_open)}});
}

} // namespace Native::Port
