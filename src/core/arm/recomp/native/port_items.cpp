// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The mod's blob/items.c, ported (port.h).

   Custom furniture, read at boot from romfs:/Item/Model/Custom/<folder>/ (item.json + model.bcres).

   Item IDs 0x372B..0x3FFF (one slot per custom piece, the json "id" 1..NSLOT) come after the game's last item.
   tools/build_mod.py raises the game's item count to ITEM_COUNT and sends these to the mod:
     c_item_rec / c_indoor_rec   the per-item data (Item/Param/Item.bin 30-byte and ItemIndoor.bin 5-byte
                                 records): a piece copies a stock template's records (json "type" + "size",
                                 or "template") with its own price and flags
     item_models                 the model-name table (stock at 0x871ac4): "Custom/<folder>/model", so the game
                                 loads Item/Model/Custom/<folder>/model.bcres
     c_item_name                 the name (the stock article tag + the json "name")
     c_item_icon                 the pocket icon's name (FUN_00536130: item -> "icn_NNN", a texture of
                                 Layout/ItemWin/item_icon_tex.arc, from the table at 0x878990 by Item.bin +0x00): a
                                 piece's own when its json has "icon" (the pattern roller's icn_vroll, which the mod's
                                 item_icon_tex.arc adds: tools/build_item_icons.py)
     c_bit_*                     the per-item bit lists (catalog, "got it" and the like): the save's lists hold
                                 0xBA words = NATIVE_COUNT items; past that, lists inside the save are mirrored
                                 in shadow lists keyed by their offset in the save, written to
                                 data:/vins_furniture.dat whenever the game commits its save and read back after
                                 it loads the save
     c_cat_list                  the catalog's furniture list gets the pieces the player has collected
     c_item_pick / _multipick    shops and gifts
   Slots: a piece's json "id" pins it to that slot; pieces without one are numbered automatically, and the
   folder -> slot assignment is kept in vins_furniture.dat with the save, so a piece keeps its slot when others
   are added or removed (new pieces take the lowest free slot, in folder-name order; a removed piece's slot stays
   reserved). Pieces are read at boot and numbered then; once the save (and its .dat) loads, the numbering is
   redone with the remembered assignments.
   A slot with no piece (an item saved with a piece that has since been removed) stands in as the dummy: a
   wooden box called "missing furniture" - or, for a slot the .dat remembers as clothing, a plain stock piece of
   clothing of that shape (a worn top must not turn into furniture).

   Tools (json "type": "tool", "template": a stock tool's id, the watering can 0x335D by default; the pattern roller,
   2026-11-16, json "roller": true): the template's Item.bin record kept whole (its tool kind, icon, hand), only the
   price the json's; the model is the folder's as for furniture (the hand's model comes from the same name table); not
   in the furniture catalog, shops or gifts.

   Clothing (json "type": "top", "dress" or "bottoms", with "shape"): the same machinery; the template is a regular
   stock piece of clothing of that shape (Item.bin +0x0f = 0x18 + its mesh in Outfit.bin: onpL onpH onpN shtL shtH
   shtN onpW shtH_nml pntL pntH skt), found once Item.bin is loaded; model.bcres holds the texture ("cloth" 32x128
   RGBA4 for tops and dresses, "btms" 32x64 ETC1A4 for bottoms; Player/tops_mdl, btms_mdl give the meshes).
   Hung on a wall, a top or dress becomes another item: the stock ones have TopsWall / OnePieceWall twins (kinds
   0x93 / 0x94, id + 0x1039, made by FUN_006b9858 from the kind table). A custom top or dress gets a second slot
   for its twin (assigned and remembered in the .dat like the piece's own, reg pad bit 15); the twin copies the
   template's stock twin record with the piece's colours, and has the piece's model and name.

   Head wear (2026-11-18; json "type": "hat" with "shape" cap / ornament / whole_head / wig / tall / hood / helmet /
   face_mask, or "type": "accessory"): the same as clothing with Item.bin kind 0x0c / 0x0d and +0x0f the category
   (0x29 .. 0x30, accessories 0x01), which decides the player's head under a hat (findings/headwear.md). The template
   is a chosen stock piece of the category (headwear_default; json "template" names another stock hat or accessory,
   the category stays the json's). model.bcres is the whole model in the head bone's space, as the stock ones; its
   parts with a material named "h" take the player's hair colour (wigs). Catalog pages 0x0c / 0x0d, the shops' hat and
   accessory slots, the debug storage list; a removed folder's saved piece stands in as the category's stock piece.

   In the port: the pieces, the .dat image and the slot tables are in the arena (the game is handed a piece's
   path, records and name text); item_models, custom_kind and the counters read over RPC stay the C code's. The
   json reader works on the program's own copy of a text; its exported functions (villagers.c's port calls them
   by name) copy the game's text in and hand back the game's addresses. */

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "common/logging/log.h"
#include "core/arm/recomp/native/port_game.h"
#include "core/core.h"
#include "core/arm/recomp/os/os_mem.h"

namespace Native::Port {

namespace {

#undef NAME_MAX /* (a system header's: this file's is the mod's, from port_custom_items.h) */
#include "core/arm/recomp/native/port_custom_items.h"

#define NSLOT (ITEM_COUNT - STOCK_COUNT)
#define PIECE_MAX 1000 /* custom pieces loaded at most (any of the NSLOT IDs) */
#define item_index FN(0x768da0, int, P<const u16>)
#define item_id FN(0x30b6b8, u32, P<const void>)                       /* item -> id */
#define file_read FN(0x125b38, int, P<u32>, P<const char>, P<void>, int) /* (holder {heap, buf, size, owned}, path, heap, align) */
#define data_heap FN(0x3045a8, P<void>, u32)
#define indoor_mgr FN(0x5b3ec4, P<u8>)
#define rand_n FN(0x2ff6f4, int, int) /* 0 .. n-1 */
#define item_set FN(0x2fcbb0, void, P<u32>, u32) /* (item, id): a plain item */
#define item_copy FN(0x2fc8e8, void, P<u32>, P<const u32>)
#define save_write FN(0x1b8e44, int, P<const char>, int, P<const void>, u32, int) /* data:<path>, offset, buf, size */
#define save_read FN(0x1b8b74, int, P<const char>, int, P<void>, u32)
#define msg_text FN(0x75be20, int, P<void>, P<u32>, P<const char>, int) /* (msgmgr, WordRes {vt, text, len}, file, idx) */
P<u8> item_bin() {
    return *P<P<u8>>(0xa1838c + 4);
}
P<u8> fdmgr() {
    return *P<P<u8>>(0x9752e0);
}
P<u8> save_buf() {
    return *P<P<u8>>(0x95bf74);
}
#define SAVE_SIZE 0x89b00u
#define DAT_PATH "/vins_furniture.dat"
#define STOCK_MODELS 0x871ac4u
#define SCRATCH 12288 /* the C code's json_scratch: the most of a file that is read */

BLOB_VAR(u32[ITEM_COUNT], item_models);
#define item_models (v_item_models.get())
BLOB_VAR(custom_kind_t, custom_kind); /* debug storage list: count = pieces found */
#define custom_kind (v_custom_kind.get())
PORT_VAR(u16[NSLOT], slot_list); /* their slots, in order */
#define slot_list (v_slot_list.get())
#define NONE 0xFFFF

struct Piece {
    u8 used, rec_ok, shop, gifts;
    u8 shop_chance, gift_chance;    /* percent of a furniture pick it takes */
    u8 catalog, text_ok;            /* json "catalog"; name text built */
    u8 sellable, article;           /* json "sellable"; json "article" code, 0xff = automatic */
    u8 series, colors, style, pers; /* Item.bin +0x0c, +0x18, +0x15 low nibble; json "gift_personalities" mask */
    u8 season[4];                   /* json "season": from month, day, to month, day (0 = all year) */
    s32 sell_price;                 /* json "sell_price", -1 = price / 4 as the game does */
    s16 table_h;                    /* json "table_height" (tiles) in game units, -1 = the template's */
    u8 indoor[5];                   /* ItemIndoor record handed to the game when table_h is set */
    u16 tmpl;                       /* template item id */
    u8 kind;                        /* json "kind": Item.bin +0x11 over the template's, 0 = the template's */
    u16 pinned, slot;               /* json "id" (0 = automatic); the slot it has (0-based) or NONE */
    s32 price;                      /* -1: the template's */
    char path[NAME_PATH];           /* "Custom/<folder>/model" */
    u16 name[NAME_MAX + 1];
    u16 text[8 + NAME_MAX + 1]; /* what the game shows: the article tag + the name */
    u8 rec[30];
    u8 cloth, shape, gender; /* worn pieces: Item.bin kind (6 top, 7 dress, 9 bottoms, 0x0c hat, 0x0d accessory;
                                0 furniture), +0x0f (shape / head-wear category), +0x1a */
    u8 wrec_ok;              /* wrec built */
    u16 wall;                /* tops and dresses: the wall twin's slot, or NONE */
    u8 wrec[30];             /* the twin's Item.bin record */
    u8 tool, roller;         /* json "type": "tool" (a stock tool's record kept whole); json "roller": the pattern roller */
    char icon[16];           /* json "icon": its pocket icon (a texture of item_icon_tex.arc), "" = the template's */
    u8 hide_nose;            /* json "hide_nose": head wear that hides the player's nose while worn (nose_tick) */
};
PORT_VAR(Piece[PIECE_MAX], pieces); /* the pieces found (npieces of them) */
#define pieces (v_pieces.get())
PORT_VAR(Piece, missing_piece); /* every slot without a piece */
#define missing_piece (v_missing_piece.get())
/* worn pieces by Item.bin +0x0f: clothing 0x18-0x22, hats 0x29-0x30, accessories 0x01 -> 0 .. NWEAR-1 (-1: not worn) */
#define NWEAR 20
int wear_index(int sh) {
    return sh >= 0x18 && sh <= 0x22 ? sh - 0x18 : sh >= 0x29 && sh <= 0x30 ? 11 + sh - 0x29 : sh == 0x01 ? 19 : -1;
}
int wear_shape(int k) {
    return k < 11 ? 0x18 + k : k < 19 ? 0x29 + k - 11 : 0x01;
}
PORT_VAR(Piece[NWEAR], missing_cloth); /* ... remembered as worn: by wear_index of the shape */
#define missing_cloth (v_missing_cloth.get())
PORT_VAR(u8[NSLOT], slot_shape); /* the .dat's clothing shape per slot (0: furniture or unknown) */
#define slot_shape (v_slot_shape.get())
PORT_VAR(u8[NSLOT], slot_wall); /* the slot holds a wall twin (of the piece by_slot gives, or a missing one) */
#define slot_wall (v_slot_wall.get())
#define WALL_OFS (0x34ce - 0x2495) /* stock clothing -> its wall twin (both kinds) */
#define REG_WALL 0x8000            /* .dat reg pad: the entry is the folder's wall twin */
PORT_VAR(u16[NSLOT], by_slot); /* slot -> index in pieces[], or NONE */
#define by_slot (v_by_slot.get())
PORT_VAR(int, npieces);
#define npieces (v_npieces.get())
PORT_VAR(u16[PIECE_MAX], order); /* pieces[] indexes in folder-name order */
#define order (v_order.get())
BLOB_VAR(int, custom_found); /* pieces loaded / folders skipped (bad json, duplicate or out-of-range id) */
#define custom_found (v_custom_found.get())
BLOB_VAR(int, custom_bad);
#define custom_bad (v_custom_bad.get())
Piece* at_slot(int slot) {
    if (slot < 0 || slot >= NSLOT) {
        return &missing_piece;
    }
    if (by_slot[slot] != NONE) {
        return &pieces[by_slot[slot]];
    }
    int w = wear_index(slot_shape[slot]);
    return w >= 0 ? &missing_cloth[w] : &missing_piece;
}
/* worn pieces: the Item.bin kind of a shape, and a regular stock piece of it */
int shape_kind(int sh) {
    if (sh == 0x01) {
        return 0x0d; /* accessories */
    }
    if (sh >= 0x29 && sh <= 0x30) {
        return 0x0c; /* hats and helmets ("Cap") */
    }
    return sh >= 0x20 ? 9 : (sh <= 0x1a || sh == 0x1e) ? 7 : 6;
}
/* head wear: the stock piece each category copies (findings/headwear.md): red cap, red ribbon, diving mask, afro wig,
   Roman helmet, stripe knit cap, football helmet, red ogre mask (0x29 .. 0x30), blue glasses (0x01). Checked against
   Item.bin before use; also what a piece stands on while Item.bin is not loaded yet. */
u16 headwear_default(int sh) {
    static const u16 hats[8] = {0x280b, 0x2848, 0x28a8, 0x2894, 0x28a7, 0x2888, 0x28a5, 0x28b1};
    return sh == 0x01 ? 0x28f5 : sh >= 0x29 && sh <= 0x30 ? hats[sh - 0x29] : 0;
}
PORT_VAR(u16[NWEAR], cloth_tmpl);
#define cloth_tmpl (v_cloth_tmpl.get())
u16 cloth_template(int sh) {
    const int w = wear_index(sh);
    if (w < 0) {
        return 0;
    }
    if (cloth_tmpl[w]) {
        return cloth_tmpl[w];
    }
    P<u8> base = item_bin();
    if (!base) {
        return 0;
    }
    const int kind = shape_kind(sh);
    if (const u16 d = headwear_default(sh)) { /* head wear: the chosen piece, if it is what it should be */
        u8 r[30];
        ReadBytes((base + (d - 0x2000) * 30).a, r, 30);
        if (r[0xa] == kind && r[0xf] == sh) {
            LOG_INFO(Core_ARM11, "native port: items: head wear category 0x{:02x} copies 0x{:04x}", sh, d);
            return cloth_tmpl[w] = d;
        }
        LOG_WARNING(Core_ARM11, "native port: items: 0x{:04x} is not head wear category 0x{:02x}: searching", d, sh);
    }
    /* clothing: +0x0d 10 = the shops' everyday stock; head wear: 0x2d */
    const bool head = kind == 0x0c || kind == 0x0d;
    const int lo = (head ? 0x280b : 0x2495) - 0x2000, hi = (head ? 0x292e : 0x2776) - 0x2000;
    const u8 everyday = head ? 0x2d : 10;
    std::vector<u8> rows(static_cast<size_t>(hi - lo + 1) * 30);
    ReadBytes((base + lo * 30).a, rows.data(), static_cast<u32>(rows.size()));
    for (int pass = 0; pass < 2; pass++) {
        for (int i = lo; i <= hi; i++) {
            const u8* r = &rows[static_cast<size_t>(i - lo) * 30];
            if (r[0xa] == kind && r[0xf] == sh && (pass || r[0xd] == everyday)) {
                return cloth_tmpl[w] = static_cast<u16>(0x2000 + i);
            }
        }
    }
    return 0;
}
/* a worn piece's record while its template is not known yet (Item.bin not loaded): a stock piece of its kind */
u16 wear_fallback(int sh) {
    const u16 d = headwear_default(sh);
    return d ? d : 0x2493;
}

/* ---- tiny json reader: flat objects, "key": "string" | number | true | false (on the program's own copy) ---- */
const char* hjfind(const char* j, const char* key) {
    for (const char* p = j; *p; p++) {
        if (*p != '"') {
            continue;
        }
        const char *k = key, *q = p + 1;
        while (*k && *q == *k) {
            k++;
            q++;
        }
        if (*k || *q != '"') {
            continue;
        }
        q++;
        while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') {
            q++;
        }
        if (*q != ':') {
            continue;
        }
        q++;
        while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') {
            q++;
        }
        return q;
    }
    return nullptr;
}
int hjint(const char* j, const char* key, int def) {
    const char* p = hjfind(j, key);
    if (!p) {
        return def;
    }
    int neg = 0, v = 0, base = 10, any = 0;
    if (*p == '"') {
        p++; /* "0x2c7a" as a string is fine too */
    }
    if (*p == '-') {
        neg = 1;
        p++;
    }
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        base = 16;
        p += 2;
    }
    for (;; p++) {
        int d;
        if (*p >= '0' && *p <= '9') {
            d = *p - '0';
        } else if (base == 16 && *p >= 'a' && *p <= 'f') {
            d = *p - 'a' + 10;
        } else if (base == 16 && *p >= 'A' && *p <= 'F') {
            d = *p - 'A' + 10;
        } else {
            break;
        }
        v = static_cast<int>(static_cast<u32>(v) * static_cast<u32>(base) + static_cast<u32>(d)); /* (wraps, as on the 3DS) */
        any = 1;
    }
    return any ? (neg ? static_cast<int>(0u - static_cast<u32>(v)) : v) : def;
}
int hjbool(const char* j, const char* key, int def) { /* true / false / 0 / 1 */
    const char* p = hjfind(j, key);
    if (!p) {
        return def;
    }
    if (*p == 't') {
        return 1;
    }
    if (*p == 'f') {
        return 0;
    }
    return hjint(j, key, def) != 0;
}
/* string value -> UTF-16 (from UTF-8), at most max chars; returns the length or -1 */
int hjstr16(const char* j, const char* key, u16* out, int max) {
    const u8* p = reinterpret_cast<const u8*>(hjfind(j, key));
    if (!p || *p != '"') {
        return -1;
    }
    p++;
    int n = 0;
    while (*p && *p != '"' && n < max) {
        u32 c = *p++;
        if (c == '\\' && *p) {
            c = *p++;
        } else if (c >= 0xE0 && p[0] && p[1]) {
            c = ((c & 0x0F) << 12) | ((p[0] & 0x3Fu) << 6) | (p[1] & 0x3Fu);
            p += 2;
        } else if (c >= 0xC0 && p[0]) {
            c = ((c & 0x1F) << 6) | (p[0] & 0x3Fu);
            p++;
        }
        out[n++] = static_cast<u16>(c);
    }
    out[n] = 0;
    return n;
}
int hjis(const char* j, const char* key, const char* val) {
    const char* p = hjfind(j, key);
    if (!p || *p != '"') {
        return 0;
    }
    p++;
    while (*val && *p == *val) {
        p++;
        val++;
    }
    return !*val && *p == '"';
}
int clamp100(int v) {
    return v < 0 ? 0 : v > 100 ? 100 : v;
}
/* "key": a decimal number (0.75) -> round(value * scale), or def */
int jfixed(const char* j, const char* key, int scale, int def) {
    const char* p = hjfind(j, key);
    if (!p) {
        return def;
    }
    if (*p == '"') {
        p++;
    }
    int neg = 0, whole = 0, frac = 0, fd = 1, any = 0;
    if (*p == '-') {
        neg = 1;
        p++;
    }
    while (*p >= '0' && *p <= '9') {
        whole = whole * 10 + *p++ - '0';
        any = 1;
    }
    if (*p == '.') {
        for (p++; *p >= '0' && *p <= '9' && fd < 100000; p++) {
            frac = frac * 10 + *p - '0';
            fd *= 10;
            any = 1;
        }
    }
    if (!any) {
        return def;
    }
    int v = whole * scale + (frac * scale + fd / 2) / fd;
    return neg ? -v : v;
}
/* comments outside strings: from // to the end of the line, and block comments (item.json may explain itself) */
void hjstrip(char* t) {
    char* o = t;
    int str = 0;
    while (*t) {
        if (str) {
            if (*t == '\\' && t[1]) {
                *o++ = *t++;
                *o++ = *t++;
                continue;
            }
            if (*t == '"') {
                str = 0;
            }
            *o++ = *t++;
        } else if (t[0] == '/' && t[1] == '/') {
            while (*t && *t != '\n') {
                t++;
            }
        } else if (t[0] == '/' && t[1] == '*') {
            t += 2;
            while (*t && !(t[0] == '*' && t[1] == '/')) {
                t++;
            }
            if (*t) {
                t += 2;
            }
        } else {
            if (*t == '"') {
                str = 1;
            }
            *o++ = *t++;
        }
    }
    *o = 0;
}
int lower(int c) {
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}
/* the string at p (pointing at its opening quote) equals s, ignoring case */
int hstreq(const char* p, const char* s) {
    if (*p != '"') {
        return 0;
    }
    p++;
    while (*s && lower(static_cast<u8>(*p)) == lower(static_cast<u8>(*s))) {
        p++;
        s++;
    }
    return !*s && *p == '"';
}
/* index of the string at p in names[n], or -1 */
int hname_index(const char* p, const char* const* names, int n) {
    for (int i = 0; i < n; i++) {
        if (names[i][0] && hstreq(p, names[i])) {
            return i;
        }
    }
    return -1;
}
/* "key": "name" or ["name", ...] -> calls back with each string (pointing at its quote); returns the count */
template <class F>
int hjlist(const char* j, const char* key, F each) {
    const char* p = hjfind(j, key);
    if (!p) {
        return 0;
    }
    if (*p == '"') {
        each(p);
        return 1;
    }
    if (*p != '[') {
        return 0;
    }
    int n = 0;
    for (p++; *p && *p != ']'; p++) {
        if (*p != '"') {
            continue;
        }
        each(p);
        n++;
        for (p++; *p && *p != '"'; p++) {
            if (*p == '\\' && p[1]) {
                p++;
            }
        }
        if (!*p) {
            break;
        }
    }
    return n;
}
void add_color(const char* p, u8* c) {
    int k = hname_index(p, color_names, sizeof color_names / sizeof *color_names);
    if (k < 0) {
        return;
    }
    if (!(*c & 0xf0)) {
        *c = static_cast<u8>(*c | (k + 1) << 4);
    } else if (!(*c & 0x0f)) {
        *c = static_cast<u8>(*c | (k + 1));
    }
}
void add_pers(const char* p, u8* m) {
    int k = hname_index(p, personality_names, 8);
    if (k < 0 && hstreq(p, "uchi")) {
        k = 7;
    }
    if (k >= 0) {
        *m = static_cast<u8>(*m | 1 << k);
    }
}
/* "MM-DD" at p (a quoted string) -> month, day; 0 when malformed */
int hmonth_day(const char* p, u8* md) {
    if (!p || *p != '"') {
        return 0;
    }
    int m = 0, d = 0;
    p++;
    while (*p >= '0' && *p <= '9') {
        m = m * 10 + *p++ - '0';
    }
    if (*p++ != '-') {
        return 0;
    }
    while (*p >= '0' && *p <= '9') {
        d = d * 10 + *p++ - '0';
    }
    if (m < 1 || m > 12 || d < 1 || d > 31) {
        return 0;
    }
    md[0] = static_cast<u8>(m);
    md[1] = static_cast<u8>(d);
    return 1;
}

/* A string of the game's (up to its NUL, at most max bytes), read a page at a time. */
std::string GameText(P<const char> s, u32 max = 0x10000) {
    std::string out;
    if (!s) {
        return out;
    }
    char chunk[256];
    for (u32 at = s.a; at - s.a < max;) {
        const u32 n = std::min<u32>(sizeof chunk, 0x1000 - (at & 0xfff));
        ReadBytes(at, chunk, n);
        const void* z = std::memchr(chunk, 0, n);
        if (z) {
            out.append(chunk, static_cast<size_t>(static_cast<const char*>(z) - chunk));
            return out;
        }
        out.append(chunk, n);
        at += n;
    }
    return out;
}

/* ---- the reader's functions as the C code has them (game strings in, game addresses out) ---- */
P<const char> jfind(P<const char> j, P<const char> key) {
    const std::string hj = GameText(j), hk = GameText(key);
    const char* r = hjfind(hj.c_str(), hk.c_str());
    return r ? j + static_cast<u32>(r - hj.c_str()) : P<const char>();
}
int jint(P<const char> j, P<const char> key, int def) {
    return hjint(GameText(j).c_str(), GameText(key).c_str(), def);
}
int jbool(P<const char> j, P<const char> key, int def) {
    return hjbool(GameText(j).c_str(), GameText(key).c_str(), def);
}
int jstr16(P<const char> j, P<const char> key, P<u16> out, int max) {
    std::vector<u16> tmp(static_cast<size_t>(max < 0 ? 0 : max) + 1);
    const int n = hjstr16(GameText(j).c_str(), GameText(key).c_str(), tmp.data(), max);
    if (n >= 0) {
        WriteBytes(out.a, tmp.data(), static_cast<u32>(n + 1) * 2);
    }
    return n;
}
int jis(P<const char> j, P<const char> key, P<const char> val) {
    return hjis(GameText(j).c_str(), GameText(key).c_str(), GameText(val).c_str());
}
void jstrip(P<char> t) {
    std::string s = GameText(t);
    hjstrip(s.data());
    WriteBytes(t.a, s.c_str(), static_cast<u32>(std::strlen(s.c_str())) + 1);
}
int streq(P<const char> p, P<const char> s) {
    return hstreq(GameText(p).c_str(), GameText(s).c_str());
}
int name_index(P<const char> p, P<const u32> names, int n) {
    const std::string hp = GameText(p);
    for (int i = 0; i < n; i++) {
        const std::string nm = GameText(P<const char>(names[i].get()));
        if (!nm.empty() && hstreq(hp.c_str(), nm.c_str())) {
            return i;
        }
    }
    return -1;
}
int jlist(P<const char> j, P<const char> key, u32 each, P<void> ctx) {
    const std::string hj = GameText(j);
    return hjlist(hj.c_str(), GameText(key).c_str(), [&](const char* p) {
        FN(each, void, P<const char>, P<void>)(j + static_cast<u32>(p - hj.c_str()), ctx);
    });
}
int month_day(P<const char> p, P<u8> md) {
    if (!p) {
        return 0;
    }
    u8 v[2];
    const int r = hmonth_day(GameText(p, 64).c_str(), v);
    if (r) {
        md[0] = v[0];
        md[1] = v[1];
    }
    return r;
}

/* ---- romfs folder listing through the game's file device ------------------------------------------- */
struct SStr { /* sead::FixedSafeString */
    u32 vt, p;
    s32 cap;
    char buf[NAME_PATH + 32];
};
static_assert(sizeof(SStr) == 92);
void sstr_set(P<SStr> s, const std::string& a, const std::string& b, const std::string& c) {
    SStr v{};
    v.vt = 0x904950;
    v.p = s.a + static_cast<u32>(offsetof(SStr, buf));
    v.cap = sizeof v.buf;
    const std::string t = a + b + c;
    const size_t n = std::min<size_t>(t.size(), sizeof v.buf - 1);
    std::memcpy(v.buf, t.data(), n);
    v.buf[n] = 0;
    WriteBytes(s.a, &v, sizeof v);
}
P<const char> sstr_text(P<SStr> s) {
    return P<const char>(s.a + static_cast<u32>(offsetof(SStr, buf)));
}
struct Dent { /* sead::DirectoryEntry, 0x110 */
    u32 vt, name;
    s32 cap;
    char buf[256];
    u8 is_dir, pad[3];
};
static_assert(sizeof(Dent) == 0x110);

P<u8> rom_device() {
    P<u8> mgr = fdmgr();
    if (!mgr) {
        return 0;
    }
    P<u8> dev = *P<P<u8>>(mgr + 0x1c); /* default device */
    if (dev && *P<u32>(dev) == 0x904734) {
        dev = *P<P<u8>>(dev + 0x50); /* sead::MainFileDevice -> its device */
    }
    if (!dev || *P<u32>(dev) != 0x90431c) {
        return 0; /* sead::CtrFileDevice */
    }
    return dev;
}

PORT_VAR(P<void>, heap);
#define heap (v_heap.get())
P<char> read_text(P<const char> path, P<u32> holder) { /* whole file */
    for (int i = 0; i < 4; i++) {
        holder[i] = 0;
    }
    if (!file_read(holder, path, heap, 0x20) || !holder[1]) {
        return 0;
    }
    return P<char>(holder[1].get());
}
void free_file(P<u32> holder) {
    if (holder[0] && holder[1]) {
        FN(U32(U32(holder[0].get()) + 0x1c), void, P<void>, P<void>)(P<void>(holder[0].get()), P<void>(holder[1].get()));
    }
}

/* Calls each(the name in the game's memory, the name, is_dir) for the entries of a romfs folder (not "." ones); 0
   when there is no such folder. */
template <class F>
int rom_list_h(const std::string& path, F each, int max) {
    P<u8> dev = rom_device();
    if (!dev) {
        return 0;
    }
    const u32 vt = *P<u32>(dev);
    Local<u32[16]> handle;
    Local<SStr> dir;
    sstr_set(dir.ptr(), path, "", "");
    if (!FN(U32(vt + 0x58), P<void>, P<void>, P<void>, P<void>)(dev, handle, dir)) {
        return 0;
    }
    Local<Dent> e;
    Local<u32> got;
    const P<const char> name_at(e.a + static_cast<u32>(offsetof(Dent, buf)));
    for (int guard = 0; guard < max; guard++) {
        *got = 0;
        *P<u32>(e.a) = 0x904950;
        *P<u32>(e.a + 4) = name_at.a;
        *P<u32>(e.a + 8) = 256;
        *P<u8>(name_at.a) = 0;
        *P<u8>(e.a + static_cast<u32>(offsetof(Dent, is_dir))) = 0;
        if (!FN(U32(vt + 0x60), int, P<void>, P<u32>, P<void>, P<void>, u32)(dev, got, handle, e, 1) || !*got) {
            break;
        }
        Dent d;
        ReadBytes(e.a, &d, sizeof d);
        d.buf[255] = 0;
        if (d.buf[0] && d.buf[0] != '.') {
            each(name_at, std::string(d.buf), static_cast<int>(d.is_dir));
        }
    }
    FN(U32(vt + 0x5c), int, P<void>, P<void>)(dev, handle);
    return 1;
}
int rom_list(P<const char> path, u32 each, int max) {
    return rom_list_h(
        GameText(path, 512),
        [each](P<const char> name, const std::string&, int is_dir) { FN(each, void, P<const char>, int)(name, is_dir); },
        max);
}

#define TOOL_FIRST 0x334C /* the stock tools (axe .. windmills): templates of json "type": "tool" */
#define TOOL_LAST 0x33A0
#define TOOL_DEFAULT 0x335D /* the watering can */
u16 pick_template(const char* j) {
    int t = hjint(j, "template", 0);
    if (hjis(j, "type", "tool")) {
        return static_cast<u16>(t >= TOOL_FIRST && t <= TOOL_LAST ? t : TOOL_DEFAULT);
    }
    if (t >= 0x29DF && t <= 0x30CB) {
        return static_cast<u16>(t);
    }
    int size = hjis(j, "size", "2x2") ? 2 : (hjis(j, "size", "1x2") || hjis(j, "size", "2x1")) ? 1 : 0;
    int place = hjbool(j, "wall", 0) ? 1 : hjbool(j, "on_table", 0) ? 2 : 0;
    if (place) {
        size = 0; /* wall and table-top pieces are 1x1 */
    }
    const int nt = sizeof templates / sizeof templates[0];
    for (int pass = 0; pass < 2; pass++) {
        for (int k = 0; k < nt; k++) { /* the type at this size and placement */
            if (templates[k].size == size && templates[k].place == place && hjis(j, "type", templates[k].type)) {
                return templates[k].id;
            }
        }
        for (int k = 0; k < nt; k++) { /* that type has none: plain at this size and placement */
            if (templates[k].size == size && templates[k].place == place && templates[k].type[0] == 'p') {
                return templates[k].id;
            }
        }
        place = 0; /* nothing for this placement: on the floor */
    }
    return DUMMY_TEMPLATE;
}

PORT_VAR(int, got_model);
#define got_model (v_got_model.get())
void load_piece(const std::string& folder) {
    if (folder.size() > 32) {
        custom_bad++; /* folder names: up to 32 characters */
        return;
    }
    got_model = 0;
    rom_list_h(
        "Item/Model/Custom/" + folder,
        [](P<const char>, const std::string& name, int is_dir) {
            if (!is_dir && name == "model.bcres") {
                got_model = 1;
            }
        },
        64);
    if (!got_model) {
        custom_bad++; /* no model.bcres: the game would load a missing file */
        return;
    }
    Local<SStr> p;
    Local<u32[4]> h;
    sstr_set(p.ptr(), "Item/Model/Custom/", folder, "/item.json");
    P<char> jt = read_text(sstr_text(p.ptr()), h);
    if (!jt) {
        custom_bad++;
        return;
    }
    const u32 size = h[2];
    const u32 n = size < SCRATCH - 1 ? size : SCRATCH - 1; /* a copy, NUL-terminated */
    std::vector<char> tv(n + 1);
    ReadBytes(jt.a, tv.data(), n);
    tv[n] = 0;
    free_file(h);
    char* text = tv.data();
    hjstrip(text);
    int id = hjint(text, "id", 0);
    if (id < 0 || id > NSLOT || npieces >= PIECE_MAX) {
        custom_bad++;
        return;
    }
    Piece* c = &pieces[npieces];
    std::memset(c, 0, sizeof *c);
    if (hjstr16(text, "name", c->name, NAME_MAX) <= 0) {
        custom_bad++;
        return;
    }
    c->pinned = static_cast<u16>(id);
    c->tmpl = pick_template(text);
    int ck = hjis(text, "type", "top")         ? 6
             : hjis(text, "type", "dress")     ? 7
             : hjis(text, "type", "bottoms")   ? 9
             : hjis(text, "type", "hat")       ? 0x0c
             : hjis(text, "type", "accessory") ? 0x0d
                                               : 0;
    if (ck) { /* clothing and head wear: the template comes with Item.bin (c_item_rec) */
        static const char* const sh_tops[3] = {"short", "long", "sleeveless"};
        static const char* const sh_btms[3] = {"pants", "shorts", "skirt"};
        static const u8 tops[3] = {0x1c, 0x1b, 0x1d}, dress[3] = {0x19, 0x18, 0x1a}, btms[3] = {0x20, 0x21, 0x22};
        /* hats: the category decides the head under it (Item.bin +0x0f 0x29 .. 0x30, findings/headwear.md): a cap
           (hair cut flat), an ornament (full hair), the whole head (no head), a wig or a tall helmet (bald with
           ears), a hood or a helmet (bald), a face mask (full hair) */
        static const char* const sh_hats[8] = {"cap",  "ornament", "whole_head", "wig",
                                               "tall", "hood",     "helmet",     "face_mask"};
        const char* sv = hjfind(text, "shape");
        int k = sv ? hname_index(sv, ck == 0x0c ? sh_hats : ck == 9 ? sh_btms : sh_tops, ck == 0x0c ? 8 : 3) : -1;
        if (k < 0) {
            k = 0;
        }
        c->cloth = static_cast<u8>(ck);
        c->shape = ck == 6 ? tops[k] : ck == 7 ? dress[k] : ck == 9 ? btms[k] : ck == 0x0c ? 0x29 + k : 0x01;
        c->tmpl = 0;
        if (ck == 0x0c || ck == 0x0d) { /* a json "template": another stock hat / accessory to copy (its category
                                           stays the json's: piece_rec) */
            const int t = hjint(text, "template", 0);
            c->tmpl = static_cast<u16>(t >= 0x280b && t <= 0x292e ? t : 0);
            c->hide_nose = static_cast<u8>(hjbool(text, "hide_nose", 0));
        }
        static const char* const genders[3] = {"female", "male", "both"};
        const char* g = hjfind(text, "gender");
        int gk = g ? hname_index(g, genders, 3) : -1;
        c->gender = gk >= 0 ? static_cast<u8>(gk) : 2;
    }
    if (hjis(text, "type", "tool")) {
        c->tool = 1;
        c->roller = static_cast<u8>(hjbool(text, "roller", 0));
    }
    {
        u16 ic[16];
        int n = hjstr16(text, "icon", ic, 15);
        int i = 0;
        for (; i < n; i++) {
            c->icon[i] = static_cast<char>(ic[i]);
        }
        c->icon[i] = 0;
    }
    c->price = hjint(text, "price", -1);
    c->kind = static_cast<u8>(hjint(text, "kind", 0));
    c->shop = static_cast<u8>(hjbool(text, "shop", 1));
    c->gifts = static_cast<u8>(hjbool(text, "gifts", 1));
    int ch = clamp100(hjint(text, "chance", 10));
    c->shop_chance = static_cast<u8>(clamp100(hjint(text, "shop_chance", ch)));
    c->gift_chance = static_cast<u8>(clamp100(hjint(text, "gift_chance", ch)));
    c->catalog = static_cast<u8>(hjbool(text, "catalog", 1));
    c->sellable = static_cast<u8>(hjbool(text, "sellable", 1));
    int th = jfixed(text, "table_height", 32, -1); /* tiles -> game units (a tile is 32) */
    c->table_h = static_cast<s16>(th < 0 ? -1 : th > 255 ? 255 : th);
    c->sell_price = hjint(text, "sell_price", -1);
    static const char* const articles[5] = {"", "a", "an", "the", "some"};
    const char* a = hjfind(text, "article");
    int ak = a ? hname_index(a, articles, 5) : -1;
    c->article = static_cast<u8>(a && (hstreq(a, "none") || hstreq(a, "")) ? 0 : ak > 0 ? ak : 0xff);
    const char* sr = hjfind(text, "series");
    int sk = sr ? hname_index(sr, series_names, sizeof series_names / sizeof *series_names) : -1;
    c->series = static_cast<u8>(sk >= 0 ? sk : 0x65); /* 0x65 "other": no series */
    hjlist(text, "colors", [c](const char* q) { add_color(q, &c->colors); });
    const char* st = hjfind(text, "style");
    int tk = st ? hname_index(st, style_names, sizeof style_names / sizeof *style_names) : -1;
    c->style = static_cast<u8>(tk > 0 ? tk : 0);
    hjlist(text, "gift_personalities", [c](const char* q) { add_pers(q, &c->pers); });
    const char* se = hjfind(text, "season");
    if (se && *se == '{' &&
        !(hmonth_day(hjfind(se, "from"), &c->season[0]) && hmonth_day(hjfind(se, "to"), &c->season[2]))) {
        c->season[0] = 0;
    }
    const std::string m = ("Custom/" + folder + "/model").substr(0, sizeof(SStr::buf) - 1);
    for (int i = 0; i < NAME_PATH; i++) {
        c->path[i] = i < NAME_PATH - 1 && i < static_cast<int>(m.size()) ? m[static_cast<size_t>(i)] : 0;
    }
    c->used = 1;
    c->slot = NONE;
    npieces++;
    custom_found++;
}

void scan() {
    rom_list_h(
        "Item/Model/Custom",
        [](P<const char>, const std::string& name, int is_dir) {
            if (is_dir) {
                load_piece(name);
            }
        },
        PIECE_MAX + 64);
}

/* Whole romfs file into the shared data heap: -> its bytes (size in holder[2]); free with rom_free(holder). */
P<void> rom_read(P<const char> path, P<u32> holder) {
    return read_text(path, holder);
}
void rom_free(P<u32> holder) {
    free_file(holder);
}

/* folder of a piece: path "Custom/<folder>/model" */
int folder_cmp(const Piece* c, const char* f) { /* 0 when c's folder is f (f up to 32 chars) */
    const char* p = c->path + 7;
    int i = 0;
    for (; i < 32 && f[i]; i++) {
        if (p[i] != f[i]) {
            return 1;
        }
    }
    return !(p[i] == '/' && (i == 32 || !f[i]));
}
int folder_lt(const Piece* a, const Piece* b) {
    const char *p = a->path + 7, *q = b->path + 7;
    while (*p == *q && *p != '/') {
        p++;
        q++;
    }
    if (*p == '/') {
        return *q != '/';
    }
    if (*q == '/') {
        return 0;
    }
    return static_cast<u8>(*p) < static_cast<u8>(*q);
}

void assign();
/* The self-test (ACNL_PORT_SELFTEST): the C code's own load right after ours, at boot (later on the game's data heap
   is another one, which reads no files), with the same empty .dat: the pieces found, the custom list and every model
   path; ours put back afterwards. TestItems reports it. */
int boot_checks = 0, boot_differ = 0;
void boot_compare() {
    const std::vector<u32> models(item_models, item_models + ITEM_COUNT);
    const custom_kind_t kind = custom_kind;
    const int found = custom_found, bad = custom_bad;
    custom_found = custom_bad = 0;
    CallOriginal("items_init", {});
    auto check = [](bool same) {
        boot_checks++;
        if (!same) {
            boot_differ++;
        }
    };
    check(custom_found == found && custom_bad == bad);
    check(custom_kind.first == kind.first && custom_kind.last == kind.last && custom_kind.count == kind.count);
    int differ = 0;
    for (int i = 0; i < ITEM_COUNT; i++) {
        const std::string theirs = StrOf(P<const char>(item_models[i]), 64),
                          ours = StrOf(P<const char>(models[static_cast<size_t>(i)]), 64);
        if (theirs != ours && differ++ < 3) {
            LOG_INFO(Core_ARM11, "native port: items: model {:x}: the C code's {}, ours {}", i, theirs, ours);
        }
    }
    check(differ == 0);
    LOG_INFO(Core_ARM11,
             "native port: items: at boot, the C code's load: {} pieces ({} skipped), list {:x}-{:x} ({}); ours: {} ({}), "
             "list {:x}-{:x} ({}); {} model paths differ",
             custom_found, custom_bad, custom_kind.first, custom_kind.last, custom_kind.count, found, bad, kind.first,
             kind.last, kind.count, differ);
    std::memcpy(item_models, models.data(), sizeof(u32) * ITEM_COUNT);
    custom_kind = kind;
    custom_found = found;
    custom_bad = bad;
}
/* ---- head wear that hides the player's nose (json "hide_nose", 2026-11-18) -------------------------------------
   The nose is a small pyramid of 5 triangles in the head model's eye mesh (material "e"), coloured by one texel of the
   eye picture (findings/headwear.md): on all 70 head models (Player/head_mdl) they are the triangles whose three UVs
   are near (0.5, 0.125). A player model's head files are in its head bank: model +0x15c / +0x160 = the BankTable at
   FUN_001c4384() + 0x1034 (count at +4) and the slot; a bank is table + 0xc + slot * 0x518 and has two file holders
   (the head swaps when a hat changes) at bank + 0x6c + k * 0x108, the file at holder + 8 (FUN_0027133c, FUN_004ee55c,
   FUN_00271d60). When a model is set up the game copies its index buffers into VRAM (an index stream's location
   address at +0x20, seen on every set-up model at the title) and the GPU draws from that copy, so while a piece with
   "hide_nose" is worn the nose triangles are made degenerate there (all three indices one vertex: nothing is drawn)
   and the file's bytes are written back after. Every frame the copy is compared with the file and is written only
   when it is exactly the stored or the hidden form, so a buffer the game set up again is simply done again.
   (The first version painted the nose out of the face's eye textures: the pyramid stayed as a skin-coloured bump.) */
int nose_wanted = 0; /* some piece hides the nose */

struct NoseMesh {
    u32 file = 0;           /* the head file */
    u32 fd = 0;             /* its eye mesh's index stream (+0x20: the copy in VRAM, 0 until set up) */
    u32 raw = 0, isz = 0;   /* the indices in the file, bytes per index */
    u32 n = 0;              /* how many indices */
    u32 tris[8] = {}, ntri = 0; /* the nose triangles */
    int state = 0;          /* 1 found, -1 not found */
    int shown = -1;         /* what was last logged: 1 hidden, 0 as stored */
};
NoseMesh nose_mesh[2];

s32 g_s32(u32 a) {
    return static_cast<s32>(U32(a));
}
u32 g_rel(u32 a) { /* a CGFX self-relative pointer -> its target (0 when null) */
    return U32(a) ? a + static_cast<u32>(g_s32(a)) : 0;
}
void nose_gpu(u32 addr, u32 size) { /* the GPU's caches drop what they hold of these bytes */
    Core::System::GetInstance().Memory().RasterizerFlushVirtualRegion(addr, size, Os::FlushMode::Invalidate);
}

f32 nose_f32(u32 a) {
    const u32 b = U32(a);
    f32 f;
    std::memcpy(&f, &b, 4);
    return f;
}
/* one component of a vertex attribute (GL format) */
f32 nose_comp(u32 a, u32 fmt, u32 j) {
    switch (fmt) {
    case 0x1406:
        return nose_f32(a + 4 * j);
    case 0x1402:
        return static_cast<s16>(static_cast<u16>(*P<u16>(a + 2 * j)));
    case 0x1401:
        return static_cast<u8>(*P<u8>(a + j));
    case 0x1400:
        return static_cast<s8>(static_cast<u8>(*P<u8>(a + j)));
    }
    return -1000.0f;
}
u32 nose_index(u32 raw, u32 isz, u32 i) {
    return isz == 2 ? static_cast<u32>(static_cast<u16>(*P<u16>(raw + 2 * i))) : static_cast<u32>(static_cast<u8>(*P<u8>(raw + i)));
}
/* a head file's eye mesh (material "e"): its index stream and the nose triangles -> m; false if not found */
bool nose_find(u32 file, NoseMesh& m) {
    m.fd = m.raw = m.isz = m.n = m.ntri = 0;
    if (!file || U32(file) != 0x58464743u) { /* "CGFX" */
        return false;
    }
    const u32 dat = file + (U32(file + 4) >> 16); /* header size (u16 at +6) */
    if (U32(dat) != 0x41544144u || !U32(dat + 8)) { /* "DATA", models */
        return false;
    }
    const u32 models = g_rel(dat + 0xc);
    if (!models || U32(models) != 0x54434944u || !U32(models + 8)) { /* "DICT" */
        return false;
    }
    const u32 cmdl = g_rel(models + 0x1c + 12);
    const u32 mats = cmdl && U32(cmdl + 0xbc) ? g_rel(cmdl + 0xc0) : 0;
    if (!mats || U32(mats) != 0x54434944u) {
        return false;
    }
    const u32 nmesh = U32(cmdl + 0xb4), meshes = g_rel(cmdl + 0xb8), nshape = U32(cmdl + 0xc4),
              shapes = g_rel(cmdl + 0xc8);
    for (u32 k = 0; k < nmesh && k < 16; k++) {
        const u32 me = g_rel(meshes + 4 * k);
        const u32 si = me ? U32(me + 0x18) : ~0u, mi = me ? U32(me + 0x1c) : ~0u;
        if (si >= nshape || mi >= U32(mats + 8) ||
            StrOf(P<const char>(g_rel(mats + 0x1c + 0x10 * mi + 8)), 4) != "e") {
            continue;
        }
        const u32 sh = g_rel(shapes + 4 * si);
        const u32 vb = sh ? g_rel(g_rel(sh + 0x3c)) : 0;
        if (!vb || U32(vb) != 0x40000002u) {
            return false;
        }
        const u32 stride = U32(vb + 0x24), vraw = g_rel(vb + 0x18), nv = stride ? U32(vb + 0x14) / stride : 0;
        u32 uv_fmt = 0, uv_off = 0;
        f32 uv_scale = 1.0f;
        bool uv = false;
        for (u32 a = 0; a < U32(vb + 0x28) && a < 16; a++) {
            const u32 at = g_rel(g_rel(vb + 0x2c) + 4 * a);
            if (at && U32(at) == 0x40000001u && U32(at + 4) == 4 && U32(at + 0x28) >= 2) { /* texture coordinate 0 */
                uv_fmt = U32(at + 0x24);
                uv_scale = nose_f32(at + 0x2c);
                uv_off = U32(at + 0x30);
                uv = true;
            }
        }
        const u32 sub = sh ? g_rel(g_rel(sh + 0x30)) : 0, face = sub ? g_rel(g_rel(sub + 0x10)) : 0,
                  fd = face ? g_rel(g_rel(face + 4)) : 0;
        if (!uv || !vraw || !fd) {
            return false;
        }
        m.isz = U32(fd) == 0x1401 ? 1 : U32(fd) == 0x1403 ? 2 : 0;
        m.n = m.isz ? U32(fd + 8) / m.isz : 0;
        m.raw = g_rel(fd + 0xc);
        m.fd = fd;
        if (!m.isz || !m.raw || m.n > 1024) {
            return false;
        }
        for (u32 t = 0; t < m.n / 3 && m.ntri < 8; t++) {
            bool nose = true;
            for (u32 j = 0; j < 3 && nose; j++) {
                const u32 i = nose_index(m.raw, m.isz, 3 * t + j);
                const u32 v = vraw + i * stride + uv_off;
                const f32 s = nose_comp(v, uv_fmt, 0) * uv_scale, w = nose_comp(v, uv_fmt, 1) * uv_scale;
                nose = i < nv && std::fabs(s - 0.5f) < 0.06f && std::fabs(w - 0.125f) < 0.06f;
            }
            if (nose) {
                m.tris[m.ntri++] = t;
            }
        }
        return m.ntri > 0;
    }
    return false;
}
/* the indices as stored (file) and with the nose triangles degenerate (hid); -> byte count */
u32 nose_forms(const NoseMesh& m, u8 (&file)[2048], u8 (&hid)[2048]) {
    const u32 bytes = m.n * m.isz;
    ReadBytes(m.raw, file, bytes);
    std::memcpy(hid, file, bytes);
    for (u32 k = 0; k < m.ntri; k++) {
        const u32 at = 3 * m.tris[k] * m.isz;
        std::memcpy(&hid[at + m.isz], &file[at], m.isz);
        std::memcpy(&hid[at + 2 * m.isz], &file[at], m.isz);
    }
    return bytes;
}
/* the copy the GPU draws (VRAM) to the wanted form; -> 1 written, 0 already so / not set up, -1 neither form */
int nose_apply(NoseMesh& m, bool hide) {
    const u32 loc = U32(m.fd + 0x20);
    if (!loc) {
        return 0;
    }
    u8 file[2048], hid[2048], cur[2048];
    const u32 bytes = nose_forms(m, file, hid);
    ReadBytes(loc, cur, bytes);
    const bool stored = !std::memcmp(cur, file, bytes), hidden = !std::memcmp(cur, hid, bytes);
    if (!stored && !hidden) {
        return -1;
    }
    if (hide == hidden) {
        return 0;
    }
    WriteBytes(loc, hide ? hid : file, bytes);
    nose_gpu(loc, bytes);
    return 1;
}
/* a head bank file of a player model (k: the bank's two holders), or 0 */
u32 nose_head_file(u32 model, int k) {
    const u32 table = U32(model + 0x15c), slot = U32(model + 0x160);
    if (!table || slot >= 64 || slot >= U32(table + 4)) {
        return 0;
    }
    return U32(table + 0xc + slot * 0x518 + 0x6c + static_cast<u32>(k) * 0x108 + 8);
}
/* the worn hat (+0) or accessory (+4) of a player save block hides the nose */
bool nose_hidden_by(u32 block) {
    for (u32 off : {0x0au, 0x0eu}) {
        const u32 id = *P<u16>(block + off) & 0x7fffu;
        if (id >= CUSTOM_FIRST && id < CUSTOM_FIRST + NSLOT) {
            const Piece* c = at_slot(static_cast<int>(id - CUSTOM_FIRST));
            if (c->used && c->hide_nose) {
                return true;
            }
        }
    }
    return false;
}
void nose_model(u32 model, bool hide) {
    for (int k = 0; k < 2; k++) {
        NoseMesh& m = nose_mesh[k];
        const u32 file = nose_head_file(model, k);
        if (file != m.file) { /* a head loaded (or gone) */
            m = NoseMesh{};
            m.file = file;
            if (file) {
                m.state = nose_find(file, m) ? 1 : -1;
                if (m.state > 0) {
                    LOG_INFO(Core_ARM11, "native port: items: nose: head file {:#x} (bank holder {}): {} nose triangles of "
                             "{}, index stream {:#x}", file, k, m.ntri, m.n / 3, m.fd);
                } else {
                    LOG_WARNING(Core_ARM11, "native port: items: nose: head file {:#x} (bank holder {}): no nose found",
                                file, k);
                }
            }
        }
        if (m.state <= 0) {
            continue;
        }
        const int r = nose_apply(m, hide);
        if (r > 0 && m.shown != static_cast<int>(hide)) {
            m.shown = hide;
            LOG_INFO(Core_ARM11, "native port: items: nose {} (head file {:#x}, VRAM {:#x})", hide ? "hidden" : "shown again",
                     file, static_cast<u32>(U32(m.fd + 0x20)));
        } else if (r < 0 && m.shown != 2) {
            m.shown = 2;
            LOG_WARNING(Core_ARM11, "native port: items: nose: head file {:#x}: the VRAM copy at {:#x} is neither as stored "
                        "nor hidden (not written)", file, static_cast<u32>(U32(m.fd + 0x20)));
        }
    }
}
void nose_load() { /* at boot: is there a piece that hides the nose */
    nose_wanted = 0;
    for (int i = 0; i < npieces; i++) {
        nose_wanted |= pieces[i].used && pieces[i].hide_nose;
    }
}

void items_init() {
    ReadBytes(STOCK_MODELS, item_models, STOCK_COUNT * 4);
    missing_piece.tmpl = DUMMY_TEMPLATE;
    heap = data_heap(U32(0x975338));
    scan();
    for (int i = 0; i < npieces; i++) {
        order[i] = static_cast<u16>(i); /* folder-name order (insertion sort of indexes) */
    }
    for (int i = 1; i < npieces; i++) {
        u16 v = order[i];
        int j = i;
        for (; j > 0 && folder_lt(&pieces[v], &pieces[order[j - 1]]); j--) {
            order[j] = order[j - 1];
        }
        order[j] = v;
    }
    assign();
    int tools = 0;
    for (int i = 0; i < npieces; i++) {
        tools += pieces[i].tool;
    }
    LOG_INFO(Core_ARM11, "native port: items: {} custom pieces ({} tools), {} folders skipped", npieces, tools, custom_bad);
    nose_load();
    if (std::getenv("ACNL_PORT_SELFTEST") && CCodeThere()) {
        boot_compare();
    }
}
/* the item ID of the custom piece in folder f (up to 32 chars), or 0 (none loaded, or no slot yet) */
u32 custom_item_of(P<const char> f) {
    const std::string hf = GameText(f, 64);
    for (int i = 0; i < npieces; i++) {
        if (pieces[i].used && !folder_cmp(&pieces[i], hf.c_str()) && pieces[i].slot != NONE) {
            return CUSTOM_FIRST + pieces[i].slot;
        }
    }
    return 0;
}
int custom_id_at(u32 k) { /* the debug storage list: k-th piece's id, or -(count) */
    return k < custom_kind.count ? CUSTOM_FIRST + slot_list[k] : -static_cast<int>(custom_kind.count);
}

/* ---- the game's per-item data accessors ------------------------------------------------------------ */
P<const u8> piece_rec(Piece* c, P<u8> base) {
    if (!c->rec_ok) {
        if (c->shape && !c->tmpl) {
            c->tmpl = cloth_template(c->shape);
            if (!c->tmpl) {
                return base + (wear_fallback(c->shape) - 0x2000) * 30;
            }
        }
        u16 t = c->tmpl ? c->tmpl : DUMMY_TEMPLATE; /* (Item.bin not read yet: the default shirt for now) */
        ReadBytes((base + (t - 0x2000) * 30).a, c->rec, 30);
        if (c->used && c->kind) {
            c->rec[0x11] = c->kind;
        }
        if (c->used && c->price >= 0) {
            c->rec[2] = static_cast<u8>(c->price & 0xff);
            c->rec[3] = static_cast<u8>((c->price >> 8) & 0xff);
        }
        if (c->used && c->tool) {
            /* a tool: the template's record whole (its kind, icon, the hand's way of holding it); the price above */
        } else if (c->used && c->cloth) { /* clothing keeps the template's style and colours */
            if (c->style) {
                c->rec[0x15] = static_cast<u8>((c->rec[0x15] & 0xf0) | c->style); /* unless the json gives them */
            }
            if (c->colors) {
                c->rec[0x18] = c->colors;
            }
            c->rec[0x1a] = c->gender; /* 0 girls, 1 boys, 2 both */
            if (c->cloth == 0x0c || c->cloth == 0x0d) { /* head wear: the json's kind and category (a json
                                                            "template" may name a stock piece of another) */
                c->rec[0x0a] = c->cloth;
                c->rec[0x0f] = c->shape;
            }
            if (!c->catalog) {
                c->rec[0x1c] &= static_cast<u8>(~0x10);
            }
            if (!c->sellable) {
                c->rec[0x1c] |= 0x80;
            }
        } else if (c->used) {
            c->rec[0x0c] = c->series;
            c->rec[0x0e] = 1; /* price multiplier */
            c->rec[0x15] = static_cast<u8>((c->rec[0x15] & 0xf0) | c->style);
            c->rec[0x18] = c->colors;
            if (!c->catalog) {
                c->rec[0x1c] &= static_cast<u8>(~0x10); /* not in the catalog */
            }
            if (!c->sellable) {
                c->rec[0x1c] |= 0x80; /* not for sale or trade */
            }
        }
        c->rec[6] = c->rec[7] = 0; /* no Cyrus remake (its index: the template's fabrics) */
        c->rec_ok = 1;
    }
    return GuestOf(&c->rec[0]);
}
/* FUN_00536130 done here whole (the hook replaces it: CallOriginal would reach the old C code's empty stand-in, not the
   game's function: every icon showed the leaf, the user's report 2026-11-16). The name table at 0x878990 (0x1fb
   entries) by Item.bin +0x00; icons 0x136 and 0x151 step on by the item's own number (FUN_006bf18c); else entry 0. */
#define ICON_NAMES 0x878990u
#define ICON_COUNT 0x1fbu
P<const u8> c_item_rec(P<const u16> id);
P<const char> c_item_icon(P<const u16> id) {
    const P<u32> names = P<u32>(ICON_NAMES);
    int idx = item_index(id);
    if (idx >= STOCK_COUNT) {
        Piece* c = at_slot(idx - STOCK_COUNT);
        if (c->icon[0]) {
            return P<const char>(GuestOf(&c->icon[0]).a);
        }
    }
    P<const u8> r = c_item_rec(id);
    if (!r) {
        return P<const char>(names[0]);
    }
    u32 v = *P<const u16>(r.a);
    if (v >= ICON_COUNT) {
        return P<const char>(names[0]);
    }
    if (v == 0x136 || v == 0x151) {
        const float f = FN(0x6bf18c, float, P<const u16>)(id);
        v += f > 0.0f ? static_cast<u32>(f) : 0u;
        if (v >= ICON_COUNT) {
            return P<const char>(names[0]);
        }
    }
    return P<const char>(names[v]);
}
P<const u8> c_item_rec(P<const u16> id) {
    int idx = item_index(id);
    P<u8> base = item_bin();
    if (idx < 0 || !base) {
        return 0;
    }
    if (idx < STOCK_COUNT) {
        return base + idx * 30;
    }
    Piece* c = at_slot(idx - STOCK_COUNT);
    if (!slot_wall[idx - STOCK_COUNT] || (c->cloth != 6 && c->cloth != 7)) {
        return piece_rec(c, base);
    }
    if (!c->wrec_ok) { /* a wall twin: the template's stock twin */
        P<const u8> pr = piece_rec(c, base);
        if (!c->rec_ok || !c->tmpl) {
            return base + (0x34ce - 0x2000) * 30;
        }
        ReadBytes((base + (c->tmpl + WALL_OFS - 0x2000) * 30).a, c->wrec, 30);
        c->wrec[0x18] = pr[0x18]; /* with the piece's colours */
        c->wrec_ok = 1;
    }
    return GuestOf(&c->wrec[0]);
}

P<const u8> c_indoor_rec(P<const u16> id) {
    P<u8> m = indoor_mgr();
    int idx = item_index(id);
    if (!m || idx < 0) {
        return 0;
    }
    P<u8> table = *P<P<u8>>(m + 0xc74);
    if (!table) {
        return 0;
    }
    if (idx >= STOCK_COUNT) {
        int wall = slot_wall[idx - STOCK_COUNT];
        Piece* c = at_slot(idx - STOCK_COUNT);
        if (c->shape && !c->tmpl) {
            c->tmpl = cloth_template(c->shape);
        }
        idx = (c->tmpl ? c->tmpl : c->shape ? (headwear_default(c->shape) ? headwear_default(c->shape) : 0x2495)
                                             : DUMMY_TEMPLATE) -
              0x2000;
        if (wall && (c->cloth == 6 || c->cloth == 7)) {
            return table + (idx + WALL_OFS) * 5; /* the stock twin's */
        }
        if (c->used && c->table_h >= 0) { /* the template's record with this table's surface height */
            ReadBytes((table + idx * 5).a, c->indoor, 5);
            c->indoor[3] = static_cast<u8>(c->table_h);
            return GuestOf(&c->indoor[0]);
        }
    }
    return table + idx * 5;
}

/* ---- names ----------------------------------------------------------------------------------------------- */
/* The game appends an item's name with FUN_00312a4c(msgmgr, string, "STR_Item_name", index) after checking the
   index against the file's message count (patched out for custom items, build_mod.py). Custom names: the
   stock wooden box's article tag (the loaded language's grammar data) with English "a"/"an" fixed up for the
   name, then the json name, appended as a WordRes {0x90a570, text, 0x3fffffff}. */
const u16 missing[] = {'m', 'i', 's', 's', 'i', 'n', 'g', ' ', 'f', 'u', 'r', 'n', 'i', 't', 'u', 'r', 'e', 0};
P<const u16> piece_text(int slot, P<void> mgr, P<const char> file) {
    Piece* c = at_slot(slot);
    if (c->text_ok) {
        return GuestOf(&c->text[0]);
    }
    Local<u32[3]> r;
    r[0] = 0x90a570;
    P<const u16> stock = msg_text(mgr, r, file, DUMMY_TEMPLATE - 0x2000) ? P<const u16>(r[1].get()) : P<const u16>();
    int n = 0;
    if (stock && stock[0] == 0x0E) { /* tag: 0E group type size data */
        int len = 4 + (stock[3] + 1) / 2;
        if (len > 8) {
            len = 8;
        }
        for (; n < len; n++) {
            c->text[n] = stock[n];
        }
    }
    const u16* src = c->used ? c->name : missing;
    if (n >= 5 && (c->text[4] & 0xff) == 0) { /* English: the article code is the tag's second byte */
        u16 c0 = static_cast<u16>(src[0] | 0x20);
        int art = c->used && c->article != 0xff                                          ? c->article
                  : (c0 == 'a' || c0 == 'e' || c0 == 'i' || c0 == 'o' || c0 == 'u') ? 2
                                                                                     : 1;
        c->text[4] = static_cast<u16>(art << 8);
    }
    for (int k = 0; src[k] && k < NAME_MAX; k++) {
        c->text[n++] = src[k];
    }
    c->text[n] = 0;
    c->text_ok = stock ? 1 : 0;
    return GuestOf(&c->text[0]);
}
int c_item_name(P<void> mgr, P<void> sb, P<const char> file, int idx) {
    if (idx < STOCK_COUNT) {
        return FN(0x312a4c, int, P<void>, P<void>, P<const char>, int)(mgr, sb, file, idx);
    }
    if (idx >= ITEM_COUNT) {
        return 0;
    }
    Local<u32[3]> ref;
    ref[0] = 0x90a570;
    ref[1] = piece_text(idx - STOCK_COUNT, mgr, file).a;
    ref[2] = 0x3fffffff;
    FN(U32(U32(sb) + 0x14), void, P<void>, P<u32>)(sb, ref);
    return 1;
}
P<const u16> custom_name(int slot) { /* the bare name, for the debug search */
    Piece* c = at_slot(slot);
    return c->used ? P<const u16>(GuestOf(&c->name[0])) : P<const u16>();
}

/* ---- per-item bit lists past the save's own (vins_furniture.dat) -------------------------------------- */
#define SHADOW_BYTES ((ITEM_COUNT - NATIVE_COUNT + 7) / 8)
struct DatField {
    u32 off;
    u8 bits[SHADOW_BYTES];
};
struct DatReg {
    char folder[32];
    u16 slot, pad;
};
struct Dat {
    u32 magic, version, count, town; /* town: town_key() (0: any) */
    u32 native, fields, fbytes, nslot; /* version 3: the layout (versions 1-2: f[] follows the first 16 bytes) */
    DatField f[SHADOW_FIELDS];
    u32 nreg, pad2; /* version 2+: folder -> slot, every piece ever seen */
    DatReg reg[NSLOT];
};
static_assert(sizeof(DatField) == 4 + SHADOW_BYTES && sizeof(DatReg) == 36);
static_assert(offsetof(Dat, nreg) == 32 + SHADOW_FIELDS * sizeof(DatField) && sizeof(Dat) == offsetof(Dat, reg) + NSLOT * 36);
PORT_VAR(Dat, dat);
#define dat (v_dat.get())
#define DAT_MAGIC 0x31444656u /* 'VFD1' */
void dat_mark() {
    dat.magic = DAT_MAGIC;
    dat.version = 3;
    dat.native = NATIVE_COUNT;
    dat.fields = SHADOW_FIELDS;
    dat.fbytes = SHADOW_BYTES;
    dat.nslot = NSLOT;
}
void dat_clear() {
    std::memset(&dat, 0, sizeof(Dat));
}
/* vins_furniture.dat is there but could not be read (save_read: 1 read, 5 no such file, other: a failure; or the
   file is not ours or is cut short): it is never written this session, since that would replace the folder -> slot
   numbering in it with a new one (2026-11-26: every failure counted as "no file"). */
PORT_VAR(int, dat_keep);
#define dat_keep (v_dat_keep.get())
int dat_read_body(P<const char> path);
/* Read vins_furniture.dat whatever its layout: -> 1, or 0 (nothing usable). Bits of a file whose item numbering
   differs (NATIVE_COUNT) mean other items and are dropped; other sizes are copied as far as both reach. */
int dat_read() {
    dat_clear();
    dat_keep = 0;
    const P<const char> path = GS(DAT_PATH);
    const int r = save_read(path, 0, GuestOf(&dat), 16);
    if (r == 5 || (r == 1 && dat.magic == 0)) {
        return 0; /* (no file yet, or an empty one) */
    }
    if (r != 1 || dat.magic != DAT_MAGIC || !dat_read_body(path)) {
        dat_keep = 1;
        LOG_CRITICAL(Core_ARM11, "native port: items: vins_furniture.dat could not be read ({}): left as it is, not "
                                 "written this session (custom pieces may show as other pieces until it reads again)",
                     r);
        return 0;
    }
    return 1;
}
int dat_read_body(P<const char> path) {
    u32 ver = dat.version, cnt = dat.count, hdr = 16;
    u32 native = NATIVE_COUNT, fields = SHADOW_FIELDS, fbytes = SHADOW_BYTES; /* versions 1-2: this build's */
    if (ver >= 3) {
        Local<u32[4]> lay;
        if (save_read(path, 16, lay, 16) != 1) {
            return 0;
        }
        native = lay[0];
        fields = lay[1];
        fbytes = lay[2];
        hdr = 32;
        if (fields > 1024 || fbytes > 0x4000) {
            return 0;
        }
    }
    if (cnt > fields) {
        return 0;
    }
    dat.count = 0;
    if (native == NATIVE_COUNT && cnt) {
        if (fields == SHADOW_FIELDS && fbytes == SHADOW_BYTES) {
            if (save_read(path, static_cast<int>(hdr), GuestOf(&dat.f[0]), sizeof dat.f) != 1) {
                return 0;
            }
            dat.count = cnt;
        } else {
            u32 n = cnt < SHADOW_FIELDS ? cnt : SHADOW_FIELDS, nb = fbytes < SHADOW_BYTES ? fbytes : SHADOW_BYTES;
            for (u32 i = 0; i < n; i++) {
                u32 at = hdr + i * (4 + fbytes);
                if (save_read(path, static_cast<int>(at), GuestOf(&dat.f[i].off), 4) != 1) {
                    return 0;
                }
                if (nb && save_read(path, static_cast<int>(at + 4), GuestOf(&dat.f[i].bits[0]), nb) != 1) {
                    return 0;
                }
            }
            dat.count = n;
        }
    }
    if (ver >= 2) {
        Local<u32[2]> rg;
        u32 at = hdr + fields * (4 + fbytes);
        if (save_read(path, static_cast<int>(at), rg, 8) != 1) {
            return 0;
        }
        u32 n = rg[0] < NSLOT ? static_cast<u32>(rg[0]) : NSLOT;
        if (n && save_read(path, static_cast<int>(at + 8), GuestOf(&dat.reg[0]), n * sizeof(DatReg)) != 1) {
            return 0;
        }
        dat.nreg = n;
    }
    dat_mark();
    return 1;
}

BLOB_VAR(u32, shadow_full); /* lists refused for want of room (read over RPC) */
#define shadow_full (v_shadow_full.get())
u8* shadow(P<const void> bits, int create) {
    P<u8> save = save_buf();
    u32 off = bits.a - save.a;
    if (!save || off >= SAVE_SIZE) {
        return nullptr; /* a temporary list: as the game, no room */
    }
    for (u32 i = 0; i < dat.count && i < SHADOW_FIELDS; i++) {
        if (dat.f[i].off == off) {
            return dat.f[i].bits;
        }
    }
    if (!create || dat.count >= SHADOW_FIELDS) {
        shadow_full++;
        return nullptr;
    }
    dat_mark();
    dat.f[dat.count].off = off;
    std::memset(dat.f[dat.count].bits, 0, SHADOW_BYTES);
    return dat.f[dat.count++].bits;
}
int bit_op(P<u32> bits, int idx, int op) { /* op 0 test, 1 set, 2 clear */
    if (idx < 0 || idx >= ITEM_COUNT) {
        return 0;
    }
    if (idx < NATIVE_COUNT) {
        u32 m = 1u << (idx & 31);
        if (op == 1) {
            bits[idx >> 5] |= m;
        } else if (op == 2) {
            bits[idx >> 5] &= ~m;
        } else {
            return (bits[idx >> 5] & m) != 0;
        }
        return 1;
    }
    u8* s = shadow(bits, op == 1);
    if (!s) {
        return 0;
    }
    idx -= NATIVE_COUNT;
    u8 m = static_cast<u8>(1 << (idx & 7));
    if (op == 1) {
        s[idx >> 3] |= m;
    } else if (op == 2) {
        s[idx >> 3] &= static_cast<u8>(~m);
    } else {
        return (s[idx >> 3] & m) != 0;
    }
    return 1;
}
u32 c_bit_set(P<u32> bits, P<const u16> id) { /* FUN_0024a5f4 */
    return static_cast<u32>(bit_op(bits, item_index(id), 1));
}
u32 c_bit_clear(P<u32> bits, P<const u16> id) { /* FUN_0024a63c */
    return static_cast<u32>(bit_op(bits, item_index(id), 2));
}
u32 c_bit_get(P<u32> bits, P<const u16> id) { /* FUN_00770438, FUN_007701b8 */
    return static_cast<u32>(bit_op(bits, item_index(id), 0));
}
void c_bit_got(P<u32> bits, P<const void> it) { /* FUN_00303094: set by raw id */
    u32 id = item_id(it);
    if (id - 0x2000 < ITEM_COUNT) {
        bit_op(bits, static_cast<int>(id - 0x2000), 1);
    }
}

/* the town the save is of: player 1's record holds its town ID (save +0x10c) and name (+0x10e, 8 UTF-16) */
u32 town_key() {
    P<const u8> s = save_buf();
    if (!s) {
        return 0;
    }
    u8 b[0x11e - 0x10c];
    ReadBytes(s.a + 0x10c, b, sizeof b);
    u32 h = 2166136261u;
    for (u8 v : b) {
        h = (h ^ v) * 16777619u;
    }
    return h ? h : 1;
}
void other_town() { /* another town's collected bits: not this one's */
    u32 t = town_key();
    if (dat.town && t && dat.town != t) {
        for (u32 i = 0; i < SHADOW_FIELDS; i++) {
            dat.f[i].off = 0;
        }
        dat.count = 0; /* (the folder -> slot list stays: numbering only) */
    }
    if (t) {
        dat.town = t;
    }
}

BLOB_FN(int, orig_save_commit, int); /* start.S */
BLOB_FN(int, orig_save_load);
BLOB_FN(void, cvil_save); /* villagers.c */
BLOB_FN(void, cvil_load);
BLOB_FN(void, kiss_reset);
BLOB_FN(void, l1_forget);
BLOB_FN(void, dsn_save); /* design.c */
BLOB_FN(void, dsn_load);
PORT_VAR(int, commit_seen); /* this save task ran FUN_001b9400 */
#define commit_seen (v_commit_seen.get())
void write_ours() {
    if (dat.magic == DAT_MAGIC && !dat_keep) {
        other_town();
        save_write(GS(DAT_PATH), 0, GuestOf(&dat), static_cast<u32>(sizeof(Dat)), 0);
    }
    cvil_save();
    dsn_save();
    LoveSave(); /* the relationships (port_kiss.cpp): data:/vins_love.dat */
    RollerSave(); /* the pattern roller's letter (port_dpages.cpp): data:/vins_roller.dat */
    Native::VillagerChatSaved(); /* the Claude letters posted since the last save are in this one */
}
int c_save_commit(int a) { /* FUN_001b9400: a save's commit (and full write) */
    write_ours();
    commit_seen = 1;
    return orig_save_commit(a);
}
/* FUN_001d3588(task, arg) ends the save task FUN_001d3720 (bl at 0x1d3c80 and 0x1d3ce0). The task calls
   FUN_001b9400 only when its flags (*(task+4)+8) have one of 0x401f800 and not 0x8000000; the others write
   sections of garden_plus.dat directly (FUN_001b8408 / 84f8): ours are written there too. Not after a load
   (flags & 0x3e == 2), nor after a failed task. */
void c_save_done(P<u8> task, int arg) {
    P<u8> t = *P<P<u8>>(task + 4);
    if (!commit_seen && t && *P<u32>(t + 0x2c) == 2 && (*P<u32>(t + 8) & 0x3e) != 2) {
        write_ours();
    }
    commit_seen = 0;
    FN(0x1d3588, void, P<u8>, int)(task, arg);
}
int c_save_load() { /* FUN_001b96a0: the whole save read */
    int r = orig_save_load();
    if (!dat_read()) {
        dat_clear();
    }
    other_town();
    assign(); /* again, with this save's remembered slots */
    cvil_load();
    dsn_load();
    kiss_reset(); /* kiss.c: no villager of the old session is held */
    LoveLoad();   /* the relationships (port_kiss.cpp) of this save */
    RollerLoad2(); /* the pattern roller's letter (port_dpages.cpp) */
    l1_forget();  /* layer1.c: the table tops are this save's now */
    return r;
}

/* ---- slot numbering ---------------------------------------------------------------------------------------
   1. pinned pieces (json "id") take their slot, unless another piece has it or the .dat remembers it for another
      folder (then they are numbered as in 2 and 3);
   2. pieces the .dat remembers take their slot again, unless a pinned piece has it;
   3. new pieces take the lowest slot that is neither used nor remembered for another folder nor found in the
      save (an item of a piece that existed before the .dat remembered slots, e.g. one pinned by "id" and since
      removed: its slot must not become another piece), in folder order.
   Every assignment is (re)recorded, so the next save keeps it.
   4. then each top and dress gets its wall twin's slot: the remembered one, or the lowest free as in 3. */
int reg_find(const Piece* c, int wall) { /* the folder's entry (wall: its twin's) */
    for (u32 i = 0; i < dat.nreg; i++) {
        if (!folder_cmp(c, dat.reg[i].folder) && !(dat.reg[i].pad & REG_WALL) == !wall) {
            return static_cast<int>(i);
        }
    }
    return -1;
}
void reg_put(const Piece* c, int wall) {
    int i = reg_find(c, wall);
    if (i < 0) {
        if (dat.nreg >= NSLOT) {
            return;
        }
        i = static_cast<int>(dat.nreg++);
        const char* f = c->path + 7; /* "Custom/<folder>/model" */
        int k = 0;
        for (; k < 32 && f[k] && f[k] != '/'; k++) {
            dat.reg[i].folder[k] = f[k];
        }
        for (; k < 32; k++) {
            dat.reg[i].folder[k] = 0;
        }
    }
    dat.reg[i].slot = wall ? c->wall : c->slot;
    dat.reg[i].pad = static_cast<u16>(c->shape | (wall ? REG_WALL : 0)); /* clothing: its shape */
    dat_mark();
}
int slot_owner_other(const Piece* c, int s) { /* the .dat gives slot s to another folder (or a twin) */
    for (u32 i = 0; i < dat.nreg; i++) {
        if (dat.reg[i].slot == s && (folder_cmp(c, dat.reg[i].folder) || (dat.reg[i].pad & REG_WALL))) {
            return 1;
        }
    }
    return 0;
}
/* the other half of slot s (a piece of clothing <-> its wall twin), or NONE */
int partner(int s) {
    if (s < 0 || s >= NSLOT) {
        return NONE;
    }
    if (by_slot[s] != NONE) {
        const Piece* c = &pieces[by_slot[s]];
        return slot_wall[s] ? c->slot : c->wall;
    }
    for (u32 i = 0; i < dat.nreg; i++) { /* a missing piece: by the .dat's folder */
        if (dat.reg[i].slot != s) {
            continue;
        }
        for (u32 j = 0; j < dat.nreg; j++) {
            if (!((dat.reg[i].pad ^ dat.reg[j].pad) & REG_WALL) || dat.reg[j].slot >= NSLOT) {
                continue;
            }
            int k = 0;
            while (k < 32 && dat.reg[i].folder[k] == dat.reg[j].folder[k]) {
                k++;
            }
            if (k == 32) {
                return dat.reg[j].slot;
            }
        }
    }
    return NONE;
}
void assign() {
    static u8 reserved[NSLOT];
    for (int i = 0; i < NSLOT; i++) {
        by_slot[i] = NONE;
        reserved[i] = 0;
        slot_shape[i] = 0;
        slot_wall[i] = 0;
    }
    for (int k = 0; k < NWEAR; k++) {
        missing_cloth[k].shape = static_cast<u8>(wear_shape(k));
        missing_cloth[k].cloth = static_cast<u8>(shape_kind(wear_shape(k)));
    }
    for (u32 i = 0; i < dat.nreg; i++) {
        u32 s = dat.reg[i].slot, sh = dat.reg[i].pad & 0xffu;
        if (s >= NSLOT || wear_index(static_cast<int>(sh)) < 0) {
            continue;
        }
        slot_shape[s] = static_cast<u8>(sh);
        slot_wall[s] = (dat.reg[i].pad & REG_WALL) != 0;
    }
    for (int k = 0; k < npieces; k++) {
        pieces[k].slot = pieces[k].wall = NONE;
    }
    for (u32 i = 0; i < dat.nreg; i++) {
        if (dat.reg[i].slot < NSLOT) {
            reserved[dat.reg[i].slot] = 1;
        }
    }
    P<const u8> sv = save_buf(); /* custom item ids anywhere in the loaded save */
    if (sv && dat.nreg) {        /* (no .dat: nothing to tell them apart by) */
        static std::vector<u16> words;
        words.resize(SAVE_SIZE / 2);
        ReadBytes(sv.a, words.data(), SAVE_SIZE);
        for (u32 i = 0; i < SAVE_SIZE / 2; i++) {
            u32 id = words[i] & 0x7fffu;
            if (id >= CUSTOM_FIRST && id < CUSTOM_FIRST + NSLOT) {
                reserved[id - CUSTOM_FIRST] = 1;
            }
        }
    }
    for (int k = 0; k < npieces; k++) { /* 1. pinned */
        Piece* c = &pieces[order[k]];
        int s = c->pinned - 1;
        if (!c->pinned || by_slot[s] != NONE || slot_owner_other(c, s)) {
            continue;
        }
        by_slot[s] = order[k];
        c->slot = static_cast<u16>(s);
    }
    for (int k = 0; k < npieces; k++) { /* 2. remembered */
        Piece* c = &pieces[order[k]];
        if (c->slot != NONE) {
            continue;
        }
        int r = reg_find(c, 0);
        if (r >= 0 && dat.reg[r].slot < NSLOT && by_slot[dat.reg[r].slot] == NONE) {
            c->slot = dat.reg[r].slot;
            by_slot[c->slot] = order[k];
        }
    }
    int next = 0;
    for (int k = 0; k < npieces; k++) { /* 3. new */
        Piece* c = &pieces[order[k]];
        if (c->slot != NONE) {
            continue;
        }
        while (next < NSLOT && (by_slot[next] != NONE || reserved[next])) {
            next++;
        }
        if (next >= NSLOT) {
            break;
        }
        c->slot = static_cast<u16>(next);
        by_slot[next] = order[k];
    }
    for (int k = 0; k < npieces; k++) { /* 4. wall twins */
        Piece* c = &pieces[order[k]];
        if (c->slot == NONE || (c->cloth != 6 && c->cloth != 7)) {
            continue;
        }
        int r = reg_find(c, 1), s = r >= 0 ? dat.reg[r].slot : NONE;
        if (s >= NSLOT || by_slot[s] != NONE) {
            while (next < NSLOT && (by_slot[next] != NONE || reserved[next])) {
                next++;
            }
            if (next >= NSLOT) {
                continue;
            }
            s = next;
        }
        c->wall = static_cast<u16>(s);
        by_slot[s] = order[k];
        slot_wall[s] = 1;
        slot_shape[s] = c->shape;
    }
    for (int k = 0; k < npieces; k++) { /* remember them all */
        if (pieces[k].slot != NONE) {
            reg_put(&pieces[k], 0);
        }
        if (pieces[k].wall != NONE) {
            reg_put(&pieces[k], 1);
        }
    }
    custom_kind.count = 0;
    int last = 0;
    for (int i = 0; i < NSLOT; i++) {
        u16 ct = by_slot[i] == NONE && slot_shape[i] ? cloth_template(slot_shape[i]) : 0; /* missing clothing */
        item_models[STOCK_COUNT + i] = by_slot[i] != NONE
                                           ? GuestOf(&pieces[by_slot[i]].path[0]).a
                                           : static_cast<u32>(U32(STOCK_MODELS + 4u * ((ct ? ct : DUMMY_TEMPLATE) - 0x2000)));
        if (by_slot[i] != NONE && !slot_wall[i]) {
            slot_list[custom_kind.count++] = static_cast<u16>(i);
            last = i + 1;
        }
    }
    custom_kind.last = static_cast<u16>(CUSTOM_FIRST + (last ? last - 1 : 0));
}

/* ---- wall twins -------------------------------------------------------------------------------------------- */
/* FUN_006b9858(item, from, to): an item of kind `from` -> the one at the same index in kind `to` (an empty item
   past its end), 0 when the item is not of kind `from`. The pairs 6 <-> 0x93 (tops) and 7 <-> 0x94 (dresses)
   hang clothing on a wall (FUN_006ba4c8, from 0x19fb5c) and take it down (FUN_006ba62c, 0x6ba614). Custom
   clothing: its twin's slot. FUN_006b9798 does 0x94 -> 7 itself: c_wall_back. */
BLOB_FN(int, orig_kind_conv, P<u16>, u32, u32); /* start.S */
int c_kind_conv(P<u16> it, u32 from, u32 to) {
    int s = (*it & 0x7fff) - CUSTOM_FIRST;
    int hang = (from == 6 || from == 7) && to == from + 0x8d, down = (from == 0x93 || from == 0x94) && to == from - 0x8d;
    if (s < 0 || s >= NSLOT || !(hang || down)) {
        return orig_kind_conv(it, from, to);
    }
    P<const u8> r = c_item_rec(it);
    if (!r || r[0xa] != from) {
        return 0;
    }
    int p = partner(s);
    if (p == NONE || (slot_wall[p] != 0) != (hang != 0)) {
        return orig_kind_conv(it, from, to); /* none: as the game */
    }
    *it = static_cast<u16>((*it & 0x8000) | (CUSTOM_FIRST + p));
    return 1;
}
BLOB_FN(int, orig_wall_back, P<u16>); /* start.S */
int c_wall_back(P<u16> it) {
    int s = (*it & 0x7fff) - CUSTOM_FIRST;
    if (s >= 0 && s < NSLOT && slot_wall[s]) {
        P<const u8> r = c_item_rec(it);
        if (r && (r[0xa] == 0x93 || r[0xa] == 0x94)) {
            return c_kind_conv(it, r[0xa], r[0xa] - 0x8du);
        }
    }
    return orig_wall_back(it);
}

/* ---- the catalog's furniture list --------------------------------------------------------------------- */
/* FUN_001b0070(catalog, out u16 ids[], kind, mode) fills a catalog page's id list from the player's collected
   bits (player + 0x6c20) and returns the count. The furniture lists (kind 5) hold up to 0x6ED ids, one per
   stock piece; a player never has them all, so the collected custom pieces go into the room left. */
BLOB_FN(int, orig_cat_list, P<void>, P<u16>, u32, int);
BLOB_VAR(u32, cat_bits_ptr); /* main.c: the debug catalog's own bits */
#define cat_bits_ptr (v_cat_bits_ptr.get())
int c_cat_list(P<void> cat, P<u16> out, u32 kind, int mode) {
    int n = orig_cat_list(cat, out, kind, mode);
    int ck = kind & 0xff;
    if (!npieces || !(ck == 5 ? mode == 0 : (ck == 6 || ck == 7 || ck == 9 || ck == 0x0c || ck == 0x0d))) {
        return n; /* (furniture mode 1: the 20 0xB2 pieces' own tab) */
    }
    P<u32> bits = cat_bits_ptr ? P<u32>(cat_bits_ptr) : P<u32>(*P<P<u8>>(*P<P<u8>>(0x1b017c) + 0x234) + 0x6c20);
    /* Each list holds as many ids as the game has stock pieces of that kind (the catalog's arrays, FUN_001c7210:
       furniture 0x6ED, tops 493, dresses 107, bottoms 127, hats 234, accessories 58). 2026-11-28: 0x6ED was used
       for every kind, so custom clothing ran over the end of the smaller lists, into the next tab's. */
    const int room = ck == 5 ? 0x6ED : ck == 6 ? 493 : ck == 7 ? 107 : ck == 9 ? 127 : ck == 0x0c ? 234 : 58;
    for (int k = 0; k < npieces && n < room; k++) {
        Piece* c = &pieces[order[k]];
        if (c->slot == NONE || !c->catalog || c->tool || c->cloth != (ck == 5 ? 0 : ck)) {
            continue;
        }
        /* the player's collected bits, or the debug catalog's own (all ones, or the debug search's hits: custom
           pieces have their bits there too, at STOCK_COUNT + slot; listing them all buried the search results under
           every custom piece, the user 2026-11-19) */
        const int i = STOCK_COUNT + c->slot;
        if (cat_bits_ptr ? (i >= 0xBA * 32 || !((bits[i >> 5] >> (i & 31)) & 1u)) /* (our arrays: plain bits) */
                         : !bit_op(bits, i, 0)) {                                    /* (the save's: + shadow) */
            continue;
        }
        out[n++] = static_cast<u16>(CUSTOM_FIRST + c->slot);
    }
    return n;
}

/* FUN_001af914(_, u16 ids[], n): the catalog's sort by a key table (*(0xa18690 + 0xd0), one u16 per stock item).
   Replaced: the same selection sort, custom pieces (past the table) keyed last. */
u32 sort_key(P<const u16> key, u32 id) {
    return id - 0x2000 < STOCK_COUNT ? static_cast<u32>(key[id - 0x2000]) : 0xffffu;
}
void c_item_sort(u32 unused, P<u16> ids, int n) {
    (void)unused;
    if (n < 2) {
        return;
    }
    P<const u16> key = *P<P<const u16>>(0xa18690 + 0xd0);
    std::vector<u16> v(static_cast<size_t>(n));
    ReadBytes(ids.a, v.data(), static_cast<u32>(n) * 2);
    for (int i = 0; i < n - 1; i++) {
        u32 ki = sort_key(key, v[i]);
        for (int j = i + 1; j < n; j++) {
            if (sort_key(key, v[j]) < ki) {
                std::swap(v[i], v[j]);
                ki = sort_key(key, v[i]);
            }
        }
    }
    WriteBytes(ids.a, v.data(), static_cast<u32>(n) * 2);
}

/* ---- shops and gifts: the game's random item picks ----------------------------------------------------
   Item sources build a candidate bit list over every item index and pick from it:
     FUN_003004c4(out[], n, bits)  picks n different items: the shops' daily stock ("shop" in the json)
     FUN_002fea2c(out, bits)       picks one: villager gifts, letters, rewards ("gifts")
   A furniture pick (a stock furniture result, or a list holding furniture) goes to one random eligible piece with
   that piece's chance (one roll, however many pieces there are). For one-item picks it must not cost more than
   the dearest furniture in the list (some gift sources cap the price), and the list must hold a broad choice of
   furniture (a themed list, e.g. one series, stays stock). */
#define BROAD_LIST 40
BLOB_FN(P<void>, orig_pick, P<void>, P<const u32>, u32, u32);     /* start.S */
BLOB_FN(P<void>, orig_multipick, P<u32>, u32, P<const u32>, u32); /* start.S */
int rec_price(P<const u8> r) {
    return r[2] | r[3] << 8;
}
int is_furniture(u32 id) {
    id &= 0x7fff;
    return id >= 0x29DF && id <= 0x30CB;
}
/* json "season": only between those dates (inclusive; "12-15" to "01-10" wraps the new year) */
int in_season(const Piece* c) {
    if (!c->season[0]) {
        return 1;
    }
    P<const u8> dt = FN(0x2fb378, P<const u8>)(); /* the game's date: +4 month, +5 day */
    int now = dt[4] * 32 + dt[5], a = c->season[0] * 32 + c->season[1], b = c->season[2] * 32 + c->season[3];
    return a <= b ? (now >= a && now <= b) : (now >= a || now <= b);
}
/* json "gift_personalities": the giving villager's personality, when the gift has one (-1 = unknown) */
PORT_VAR_INIT(int, gift_pers, -1);
#define gift_pers (v_gift_pers.get())
BLOB_FN(P<void>, orig_gift_src, P<void>, u32, P<u8>, u32); /* start.S */
P<void> c_gift_src(P<void> out, u32 src, P<u8> rec, u32 b) { /* FUN_005baa00: an item from a villager (rec = its
                                                                record of the player, inside the villager's slot) */
    int old = gift_pers;
    P<u8> v = U32(0x95BF74) ? P<u8>(U32(0x95BF74) + 0x292A4) : P<u8>(); /* 10 villager slots, 0x2518 bytes each */
    gift_pers = v && rec >= v && rec < v + 10 * 0x2518 ? static_cast<int>(v[(rec - v) / 0x2518 * 0x2518 + 0x2e]) : -1;
    P<void> r = orig_gift_src(out, src, rec, b);
    gift_pers = old;
    return r;
}
BLOB_FN(P<void>, orig_mail_present, P<void>, u32, u32, u32, P<void>);
P<void> c_mail_present(P<void> out, u32 a, u32 pers, u32 b, P<void> c) { /* FUN_00166730: a villager's mailed present */
    int old = gift_pers;
    gift_pers = pers < 8 ? static_cast<int>(pers) : -1;
    P<void> r = orig_mail_present(out, a, pers, b, c);
    gift_pers = old;
    return r;
}
int gift_ok(const Piece* c) {
    if (!c->gifts || !in_season(c)) {
        return 0;
    }
    if (!c->pers) {
        return 1;
    }
    return gift_pers >= 0 && gift_pers < 8 && (c->pers >> gift_pers & 1);
}

/* the price the game pays for an item (FUN_007696b4: price / 4; negative = it will not buy it) */
BLOB_FN(int, orig_sell_price, P<const u16>, int);
int c_sell_price(P<const u16> it, int mode) {
    int r = orig_sell_price(it, mode);
    int idx = item_index(it);
    if (idx < STOCK_COUNT || idx >= ITEM_COUNT) {
        return r;
    }
    Piece* c = at_slot(idx - STOCK_COUNT);
    if (!c->used) {
        return r;
    }
    if (!c->sellable) {
        return -100;
    }
    return c->sell_price >= 0 ? c->sell_price : r;
}

struct PickLog {
    u32 n;
    struct {
        u32 ra;
        s16 maxp;
        u16 got;
    } e[16];
};
static_assert(sizeof(PickLog) == 4 + 16 * 8);
BLOB_VAR(PickLog, pick_log); /* read over RPC */
#define pick_log (v_pick_log.get())
void logpick(u32 ra, int maxp, u32 got) {
    u32 k = pick_log.n++ & 15;
    pick_log.e[k].ra = ra;
    pick_log.e[k].maxp = static_cast<s16>(maxp > 0x7fff ? 0x7fff : maxp);
    pick_log.e[k].got = static_cast<u16>(got);
}

P<void> c_item_pick(P<void> out, P<const u32> bits, u32 a, u32 b) {
    const u32 ra = cur->r[14]; /* (the C code's __builtin_return_address(0): lr on the way in) */
    P<u8> base = item_bin();
    if (!npieces || !base) {
        return orig_pick(out, bits, a, b);
    }
    int maxp = -1, nf = 0;
    for (int idx = 0x29DF - 0x2000; idx <= 0x30CB - 0x2000; idx++) {
        if ((bits[idx >> 5] >> (idx & 31)) & 1) {
            int p = rec_price(base + idx * 30);
            if (p > maxp) {
                maxp = p;
            }
            nf++;
        }
    }
    if (maxp < 0 || nf < BROAD_LIST) {
        return orig_pick(out, bits, a, b); /* no furniture, or a themed list */
    }
    static u16 ok[PIECE_MAX];
    int ne = 0;
    {
        Local<u16[2]> id;
        for (int k = 0; k < npieces; k++) {
            Piece* c = &pieces[k];
            id[0] = static_cast<u16>(CUSTOM_FIRST + c->slot);
            if (c->slot == NONE || c->cloth || c->tool || !gift_ok(c) || rec_price(c_item_rec(id)) > maxp) {
                continue; /* (furniture picks) */
            }
            ok[ne++] = static_cast<u16>(k);
        }
    }
    if (ne) {
        Piece* c = &pieces[ok[rand_n(ne)]];
        if (rand_n(100) < c->gift_chance) {
            Local<u32> it;
            item_set(it, CUSTOM_FIRST + c->slot);
            item_copy(P<u32>(out), it);
            logpick(ra, maxp, CUSTOM_FIRST + c->slot);
            return out;
        }
    }
    P<void> r = orig_pick(out, bits, a, b);
    logpick(ra, maxp, *P<u16>(out));
    return r;
}

P<void> c_item_multipick(P<u32> out, u32 n, P<const u32> bits, u32 b) {
    const u32 ra = cur->r[14];
    P<void> r = orig_multipick(out, n, bits, b);
    if (!npieces) {
        return r;
    }
    static u8 taken[NSLOT];
    std::memset(taken, 0, sizeof taken);
    for (u32 k = 0; k < n; k++) { /* pieces already in this stock */
        u32 id = out[k] & 0x7fffu;
        if (id >= CUSTOM_FIRST && id < CUSTOM_FIRST + NSLOT) {
            taken[id - CUSTOM_FIRST] = 1;
        }
    }
    static u16 ok[PIECE_MAX];
    P<u8> ib = item_bin();
    for (u32 k = 0; k < n; k++) {
        u32 sid = (out[k] & 0x7fffu) - 0x2000;
        int ck = is_furniture(out[k]) ? 0 : (ib && sid < STOCK_COUNT) ? static_cast<int>(ib[sid * 30 + 0xa]) : -1; /* furniture, clothing or head wear */
        if (ck != 0 && ck != 6 && ck != 7 && ck != 9 && ck != 0x0c && ck != 0x0d) {
            continue;
        }
        int ne = 0;
        for (int j = 0; j < npieces; j++) {
            Piece* c = &pieces[j];
            if (c->slot != NONE && c->cloth == ck && !c->tool && c->shop && !taken[c->slot] && in_season(c)) {
                ok[ne++] = static_cast<u16>(j);
            }
        }
        Piece* c = ne ? &pieces[ok[rand_n(ne)]] : nullptr;
        if (c && rand_n(100) < c->shop_chance) { /* one roll for this shop slot */
            Local<u32> it;
            item_set(it, CUSTOM_FIRST + c->slot);
            item_copy(out + k, it);
            taken[c->slot] = 1;
        }
        logpick(ra, -2, out[k]);
    }
    return r;
}

/* ---- the self-test's buffers (the game's memory: the C code's json functions read them too) ---- */
PORT_VAR(char[2][512], t_doc);
PORT_VAR(u16[2][40], t_out);
PORT_VAR(u8[2][2], t_md);
PORT_VAR(u32[4], t_names);

} // namespace

/* Every frame of the local player (port_main.cpp hook_player_exec): its nose follows the worn head wear. */
void NoseTick(P<u8> pl) {
    if (!nose_wanted || !pl) {
        return;
    }
    const u32 block = U32(0xAAF14C); /* the current player's save block (the outfit at +0x0a: hat, +0x0e accessory) */
    const bool hide = block && nose_hidden_by(block);
    static int last = -1;
    const u32 m = (pl + 0x1b4).a;
    if (hide != (last == 1)) { /* (diagnostic, once per change: what the model's head bank holds) */
        last = hide;
        LOG_INFO(Core_ARM11, "native port: items: nose: {} (hat {:#x}, accessory {:#x}); head bank {:#x}/{}: files {:#x} {:#x}",
                 hide ? "a worn piece hides it" : "shown", block ? static_cast<u32>(*P<u16>(block + 0x0a)) : 0u,
                 block ? static_cast<u32>(*P<u16>(block + 0x0e)) : 0u, static_cast<u32>(U32(m + 0x15c)),
                 static_cast<u32>(U32(m + 0x160)), nose_head_file(m, 0), nose_head_file(m, 1));
    }
    nose_model(m, hide);
}

void NoseTestHeads();
bool NoseTestVram();
/* VINS_NOSE_TEST=1 (debug, a plain boot test; the title has no player): (1) the nose is found in every head model as
   the ROM has it (read here); (2) the index streams of the models set up at the title: their VRAM copies are read
   and compared with their files, and one is written (made degenerate and back), checking what nose_apply relies on. */
void NoseTestAll() { /* from the fg's tick (it reads files: not from the system frame hook, which crashed) */
    static bool done = false;
    if (!done) {
        done = true;
        NoseTestHeads();
    }
}
void NoseTestFrame() { /* from the system frame hook (hfps.cpp FrameSys): memory only */
    static int frame = 0, vram_runs = 0;
    frame++;
    if (frame > 300 && frame % 60 == 0 && vram_runs < 8) { /* (until the title's models are set up) */
        vram_runs += NoseTestVram() ? 8 : 1;
    }
}
void NoseTestHeads() {
    int total = 0, read = 0, five = 0;
    std::string odd;
    auto head = [&](const std::string& name) {
        total++;
        Local<SStr> p;
        Local<u32[4]> h;
        sstr_set(p.ptr(), "Player/head_mdl/" + name + ".bcres", "", "");
        P<char> file = read_text(sstr_text(p.ptr()), h);
        if (!file) {
            odd += " " + name + "(not read)";
            return;
        }
        read++;
        NoseMesh m;
        const bool ok = nose_find(file.a, m);
        five += ok && m.ntri == 5;
        if (!ok || m.ntri != 5) {
            odd += " " + name + "(" + std::to_string(m.ntri) + ")";
        }
        free_file(h);
    };
    for (const char* g : {"boy", "girl"}) {
        for (int i = 0; i < 16; i++) {
            for (const char ab : {'a', 'b'}) {
                head(std::string(g) + static_cast<char>('0' + i / 10) + static_cast<char>('0' + i % 10) + ab);
            }
        }
        head(std::string(g) + "_msd_a");
        head(std::string(g) + "_msd_b");
    }
    head("bald");
    head("bald_ear");
    LOG_INFO(Core_ARM11, "native port: items: nose test: ROM head files: {} of {} read, {} with the 5 nose triangles{}{}",
             read, total, five, odd.empty() ? "" : "; odd:", odd);
}
/* is the page of `a` mapped (any kind: the GPU-cached pages the fast path skips too) */
bool nose_mapped(u32 a, u32 n) {
    const auto pt = Core::System::GetInstance().Memory().GetCurrentPageTable();
    for (u32 page = a >> 12; pt && page <= (a + n - 1) >> 12; page++) {
        if (pt->kinds[page] == Os::PageKind::Unmapped) {
            return false;
        }
    }
    return pt != nullptr;
}
bool NoseTestVram() { /* -> the write test ran */
    int files = 0, streams = 0, in_vram = 0, same = 0, direct = 0;
    u32 test_loc = 0, test_raw = 0, test_isz = 0;
    for (u32 g = 0x30000000; g < 0x30800000; g += 0x80) {
        if (!nose_mapped(g, 4) || U32(g) != 0x58464743u) {
            continue;
        }
        const u32 dsec = g + (U32(g + 4) >> 16);
        if (!nose_mapped(dsec, 16) || U32(dsec) != 0x41544144u || !U32(dsec + 8)) {
            continue;
        }
        files++;
        const u32 models = g_rel(dsec + 0xc);
        if (!models || !nose_mapped(models, 12) || U32(models) != 0x54434944u) {
            continue;
        }
        for (u32 e = 0; e < U32(models + 8) && e < 8; e++) {
            const u32 cmdl = g_rel(models + 0x1c + 0x10 * e + 12);
            if (!cmdl || !nose_mapped(cmdl, 0xd0)) {
                continue;
            }
            for (u32 s = 0; s < U32(cmdl + 0xc4) && s < 16; s++) {
                const u32 sh = g_rel(g_rel(cmdl + 0xc8) + 4 * s);
                const u32 sub = sh ? g_rel(g_rel(sh + 0x30)) : 0, face = sub ? g_rel(g_rel(sub + 0x10)) : 0,
                          fd = face ? g_rel(g_rel(face + 4)) : 0;
                if (!fd || !nose_mapped(fd, 0x28)) {
                    continue;
                }
                const u32 isz = U32(fd) == 0x1401 ? 1 : U32(fd) == 0x1403 ? 2 : 0, bytes = U32(fd + 8),
                          raw = g_rel(fd + 0xc), loc = U32(fd + 0x20);
                if (!isz || !raw || bytes < 6 || bytes > 2048) {
                    continue;
                }
                streams++;
                if (loc < 0x1F000000u || loc + bytes > 0x1FF00000u) { /* (VRAM: 15 MB in our build, port_ftrvram.cpp) */
                    continue;
                }
                if (!nose_mapped(loc, bytes) || !nose_mapped(raw, bytes)) {
                    continue;
                }
                in_vram++;
                direct += Direct(loc, bytes) != nullptr;
                u8 a[2048], b[2048];
                ReadBytes(raw, a, bytes);
                ReadBytes(loc, b, bytes);
                if (!std::memcmp(a, b, bytes)) {
                    same++;
                    if (!test_loc) {
                        test_loc = loc, test_raw = raw, test_isz = isz;
                    }
                }
            }
        }
    }
    int wrote = 0, restored = 0;
    if (test_loc) { /* the first triangle made degenerate, read back, then as stored again */
        u8 orig[6], deg[6], back[6];
        ReadBytes(test_raw, orig, 3 * test_isz);
        std::memcpy(deg, orig, 3 * test_isz);
        std::memcpy(&deg[test_isz], orig, test_isz);
        std::memcpy(&deg[2 * test_isz], orig, test_isz);
        WriteBytes(test_loc, deg, 3 * test_isz);
        nose_gpu(test_loc, 3 * test_isz);
        ReadBytes(test_loc, back, 3 * test_isz);
        wrote = !std::memcmp(back, deg, 3 * test_isz);
        WriteBytes(test_loc, orig, 3 * test_isz);
        nose_gpu(test_loc, 3 * test_isz);
        ReadBytes(test_loc, back, 3 * test_isz);
        restored = !std::memcmp(back, orig, 3 * test_isz);
    }
    LOG_INFO(Core_ARM11, "native port: items: nose test: {} model files in FCRAM, {} index streams, {} set up in VRAM ({} "
             "mapped directly), {} identical to their file; write test at {:#x}: written {}, restored {}", files, streams,
             in_vram, direct, same, test_loc, wrote, restored);
    return test_loc != 0;
}

u32 RollerItemId() {
    for (int i = 0; i < npieces; i++) {
        if (pieces[i].used && pieces[i].roller && pieces[i].slot != NONE) {
            return CUSTOM_FIRST + pieces[i].slot;
        }
    }
    return 0;
}

bool InstallItems() {
    return InstallFile("items", {{"jfind", ENTRY(jfind)},
                                 {"jint", ENTRY(jint)},
                                 {"jbool", ENTRY(jbool)},
                                 {"jstr16", ENTRY(jstr16)},
                                 {"jis", ENTRY(jis)},
                                 {"jstrip", ENTRY(jstrip)},
                                 {"streq", ENTRY(streq)},
                                 {"name_index", ENTRY(name_index)},
                                 {"jlist", ENTRY(jlist)},
                                 {"month_day", ENTRY(month_day)},
                                 {"rom_list", ENTRY(rom_list)},
                                 {"rom_read", ENTRY(rom_read)},
                                 {"rom_free", ENTRY(rom_free)},
                                 {"items_init", ENTRY(items_init)},
                                 {"custom_item_of", ENTRY(custom_item_of)},
                                 {"custom_id_at", ENTRY(custom_id_at)},
                                 {"c_item_rec", ENTRY(c_item_rec)},
                                 {"c_item_icon", ENTRY(c_item_icon)},
                                 {"c_indoor_rec", ENTRY(c_indoor_rec)},
                                 {"c_item_name", ENTRY(c_item_name)},
                                 {"custom_name", ENTRY(custom_name)},
                                 {"c_bit_set", ENTRY(c_bit_set)},
                                 {"c_bit_clear", ENTRY(c_bit_clear)},
                                 {"c_bit_get", ENTRY(c_bit_get)},
                                 {"c_bit_got", ENTRY(c_bit_got)},
                                 {"town_key", ENTRY(town_key)},
                                 {"c_save_commit", ENTRY(c_save_commit)},
                                 {"c_save_done", ENTRY(c_save_done)},
                                 {"c_save_load", ENTRY(c_save_load)},
                                 {"c_kind_conv", ENTRY(c_kind_conv)},
                                 {"c_wall_back", ENTRY(c_wall_back)},
                                 {"c_cat_list", ENTRY(c_cat_list)},
                                 {"c_item_sort", ENTRY(c_item_sort)},
                                 {"c_gift_src", ENTRY(c_gift_src)},
                                 {"c_mail_present", ENTRY(c_mail_present)},
                                 {"c_sell_price", ENTRY(c_sell_price)},
                                 {"c_item_pick", ENTRY(c_item_pick)},
                                 {"c_item_multipick", ENTRY(c_item_multipick)}});
}

/* The json reader against the C code's on a made-up item.json; then the C code's whole load (its items_init, with
   this .dat) beside ours: every model path, the custom list, and each custom slot's records and price. */
int TestItems() {
    int differ = 0, n = 0;
    std::string why;
    auto check = [&](bool same, const char* what) {
        n++;
        if (!same) {
            differ++;
            if (why.empty()) {
                why = what;
            }
        }
    };
    static const char doc[] =
        "{ // a comment \"id\": 99\n \"id\": 12, \"hex\": \"0x2c7A\", \"neg\": -40, /* \"flag\": false */ \"flag\": true,"
        " \"off\": false,\n \"name\": \"Caf\xc3\xa9 \\\"chair\\\" \xe2\x98\x85\", \"type\": \"Chair\", \"size\": \"2x2\","
        " \"colors\": [\"Red\", \"blue\"], \"season\": {\"from\": \"12-15\", \"to\": \"01-10\"}, \"bad\": \"13-01\" }";
    char(&docs)[2][512] = v_t_doc.get();
    std::memcpy(docs[0], doc, sizeof doc);
    std::memcpy(docs[1], doc, sizeof doc);
    const P<char> d0 = GuestOf(&docs[0][0]), d1 = GuestOf(&docs[1][0]);
    jstrip(d0);
    CallOriginal("jstrip", {d1.a});
    check(std::memcmp(docs[0], docs[1], sizeof doc) == 0, "jstrip");
    const P<const char> j(d0);
    static const char* const keys[] = {"id", "hex", "neg", "flag", "off", "name", "type", "colors", "season", "nope"};
    for (const char* k : keys) {
        const P<const char> key = GS(k);
        check(jfind(j, key).a == CallOriginal("jfind", {j.a, key.a}), "jfind");
        check(static_cast<u32>(jint(j, key, 7)) == CallOriginal("jint", {j.a, key.a, 7}), "jint");
        check(static_cast<u32>(jbool(j, key, 5)) == CallOriginal("jbool", {j.a, key.a, 5}), "jbool");
        for (int max : {32, 3}) {
            u16(&outs)[2][40] = v_t_out.get();
            std::memset(outs, 0xcc, sizeof outs);
            const int a = jstr16(j, key, GuestOf(&outs[0][0]), max);
            const u32 b = CallOriginal("jstr16", {j.a, key.a, GuestOf(&outs[1][0]).a, static_cast<u32>(max)});
            check(static_cast<u32>(a) == b && std::memcmp(outs[0], outs[1], sizeof outs[0]) == 0, "jstr16");
        }
    }
    static const char* const is[][2] = {{"type", "Chair"}, {"type", "Chai"}, {"size", "2x2"}, {"nope", "x"}};
    for (const auto& kv : is) {
        check(static_cast<u32>(jis(j, GS(kv[0]), GS(kv[1]))) == CallOriginal("jis", {j.a, GS(kv[0]).a, GS(kv[1]).a}),
              "jis");
    }
    const P<const char> ty = jfind(j, GS("type"));
    for (const char* s : {"CHAIR", "chairs", "chai", ""}) {
        check(static_cast<u32>(streq(ty, GS(s))) == CallOriginal("streq", {ty.a, GS(s).a}), "streq");
    }
    u32(&nm)[4] = v_t_names.get();
    nm[0] = GS("lamp").a;
    nm[1] = GS("").a;
    nm[2] = GS("chair").a;
    nm[3] = GS("x").a;
    const P<const u32> names = GuestOf(&nm[0]);
    check(static_cast<u32>(name_index(ty, names, 4)) == CallOriginal("name_index", {ty.a, names.a, 4}), "name_index");
    const P<const char> se = jfind(j, GS("season"));
    for (const P<const char> p : {jfind(se, GS("from")), jfind(se, GS("to")), jfind(j, GS("bad")), ty}) {
        u8(&md)[2][2] = v_t_md.get();
        std::memset(md, 0, sizeof md);
        const int a = month_day(p, GuestOf(&md[0][0]));
        const u32 b = CallOriginal("month_day", {p.a, GuestOf(&md[1][0]).a});
        check(static_cast<u32>(a) == b && std::memcmp(md[0], md[1], 2) == 0, "month_day");
    }

    /* The load itself was compared at boot (boot_compare). The C code's .dat is never read now (its c_save_load is
       replaced): its numbering is the one without a .dat. So ours is redone without one too, beside it, for the
       records, and everything that touched is put back afterwards. ("dat" is not reachable by name: villagers.c
       has one of its own.) */
    int recs = 0;
    check(boot_checks > 0 && boot_differ == 0, "the load at boot");
    if (boot_checks > 0) {
        struct Kept {
            void* at;
            std::vector<u8> bytes;
        };
        std::vector<Kept> kept;
        auto keep = [&kept](auto& v) {
            u8* at = reinterpret_cast<u8*>(&v);
            kept.push_back({at, std::vector<u8>(at, at + sizeof v)});
        };
        keep(pieces);
        keep(missing_piece);
        keep(missing_cloth);
        keep(slot_list);
        keep(slot_shape);
        keep(slot_wall);
        keep(by_slot);
        keep(cloth_tmpl);
        keep(dat);
        keep(item_models);
        keep(custom_kind);
        const int found = custom_found, bad = custom_bad;
        dat_clear();
        assign();
        Local<u16[2]> id;
        if (item_bin()) { /* the icon names, as FUN_00536130 gives them (Item.bin +0x00 0x13e -> icn_327) */
            id[0] = 0x335C;
            id[1] = 0;
            check(StrOf(c_item_icon(id), 16) == "icn_327", "the watering can's icon");
            id[0] = 0x3354;
            check(StrOf(c_item_icon(id), 16) == "icn_323", "the fishing rod's icon");
        }
        for (int s = 0; s < NSLOT; s++) {
            if (by_slot[s] == NONE && !slot_shape[s]) {
                continue;
            }
            id[0] = static_cast<u16>(CUSTOM_FIRST + s);
            id[1] = 0;
            recs++;
            const P<const u8> a = c_item_rec(id);
            const u32 b = CallOriginal("c_item_rec", {id.ptr().a});
            u8 ra[30] = {}, rb[30] = {};
            if (a) {
                ReadBytes(a.a, ra, 30);
            }
            if (b) {
                ReadBytes(b, rb, 30);
            }
            check(!a == !b && std::memcmp(ra, rb, 30) == 0, "item records");
            const P<const u8> ia = c_indoor_rec(id);
            const u32 ib = CallOriginal("c_indoor_rec", {id.ptr().a});
            u8 xa[5] = {}, xb[5] = {};
            if (ia) {
                ReadBytes(ia.a, xa, 5);
            }
            if (ib) {
                ReadBytes(ib, xb, 5);
            }
            check(!ia == !ib && std::memcmp(xa, xb, 5) == 0, "indoor records");
            check(static_cast<u32>(c_sell_price(id, 0)) == CallOriginal("c_sell_price", {id.ptr().a, 0}), "sell price");
        }
        for (const Kept& k : kept) {
            std::memcpy(k.at, k.bytes.data(), k.bytes.size());
        }
        custom_found = found;
        custom_bad = bad;
    }
    LOG_INFO(Core_ARM11,
             "native port: items: {} pieces ({} skipped), {} custom slots compared, {} of {} checks differ{}{}",
             custom_found, custom_bad, recs, differ, n, why.empty() ? "" : " (first: ", why.empty() ? "" : why + ")");
    return differ ? 1 : 0;
}

} // namespace Native::Port
