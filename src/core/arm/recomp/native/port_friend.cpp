// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The mod's blob/friend.c, ported (port.h).

   Debug: view and set friendship with the town's villagers, with text made at run time.
   Messages whose stock text starts with "@V<n>" (SYS_Player labels 226/227, the mod's tools/build_sysplayer.py) get
   the text made here instead: the message window's call to LMS GetText (bl 0x1597e0 at 0x601f60) goes through
   c_gettext. Names come from the resident STR_NNpc_name the way the game names villagers (FUN_0056d874: ID ->
   Npc/Normal/ConstPack.bin entry -> label; the ID -> message index map is port_npc_names.h). */

#include "common/logging/log.h"
#include "core/arm/recomp/native/port_game.h"

namespace Native::Port {

namespace {

#include "core/arm/recomp/native/port_npc_names.h"

#define VIL_SLOTS (P<u8>(U32(0x95BF74)) + 0x292A4)           /* 10 villager slots, 0x2518 bytes each */
#define rec_of FN(0x309eb8 | 1, P<u8>, P<void>, P<void>)    /* villager's record of a player (Thumb) */

P<u8> fr_vil(int k) {
    if (!U32(0x95BF74) || k < 0 || k >= 10) {
        return 0;
    }
    P<u8> v = VIL_SLOTS + k * 0x2518;
    return *P<u16>(v + 0x2c) < NPC_NAME_COUNT ? v : P<u8>(); /* 0xffff: nobody lives there */
}
P<u8> fr_rec(P<u8> v) {
    return v && U32(0xAAF14C) ? rec_of(v, P<u8>(U32(0xAAF14C)) + 0x55A6) : P<u8>();
}
int fr_get(P<u8> v) { /* 0..255, -1 = never met */
    P<u8> r = fr_rec(v);
    return r ? ((r[0xB9] >> 1) | ((r[0xBA] & 1) << 7)) : -1;
}
int fr_set(P<u8> v, int x) {
    P<u8> r = fr_rec(v);
    if (!r) {
        return 0;
    }
    if (x < 0) {
        x = 0;
    }
    if (x > 255) {
        x = 255;
    }
    r[0xB9] = static_cast<u8>((r[0xB9] & 1) | ((x & 0x7f) << 1));
    r[0xBA] = static_cast<u8>((r[0xBA] & ~1) | (x >> 7));
    return 1;
}

/* ---- text building (UTF-16 with the game's tags) ------------------------------------------------- */
PORT_VAR(u16[7][320], dyn); /* (the game shows these: in its reach) */
u16* dyn_row(int k) {
    return v_dyn.get()[k];
}
P<u16> dp;                  /* where put_c writes, and how far (set before every use) */
int dn;
void put_c(u16 c) {
    if (dn < 318) {
        dp[dn++] = c;
    }
}
void put_s(const char* s) {
    while (*s) {
        put_c(static_cast<u8>(*s++));
    }
}
void put_n(int x) {
    char b[8];
    int i = 0;
    if (x < 0) {
        put_c('-');
        x = -x;
    }
    do {
        b[i++] = static_cast<char>('0' + x % 10);
        x /= 10;
    } while (x && i < 7);
    while (i) {
        put_c(static_cast<u16>(b[--i]));
    }
}
BLOB_FN(P<const u16>, cvil_name_of_id, u32); /* villagers.c */
void put_name(P<u8> v) { /* the villager's name, tags skipped */
    u16 id = *P<u16>(v + 0x2c);
    P<const u16> cn = cvil_name_of_id(id); /* a custom villager borrowing this stock ID */
    if (cn && cn[0]) {
        for (int i = 0; i < 40 && cn[i]; i++) {
            put_c(cn[i]);
        }
        return;
    }
    P<void> mgr = P<void>(U32(0x95debc));
    Local<u32[3]> r;
    r[0] = 0x90a570;
    if (id < NPC_NAME_COUNT && npc_name_idx[id] != 0xffff && mgr &&
        msg_get(mgr, r, P<const char>(0x895cb8) /* "STR_NNpc_name" */, npc_name_idx[id]) && r[1]) {
        P<const u16> s = P<const u16>(r[1]);
        for (int i = 0; i < 40 && s[i]; i++) {
            if (s[i] == 0x0e) { /* tag: 0e group type len data */
                i += 3 + s[i + 3] / 2;
                continue;
            }
            put_c(s[i]);
        }
        return;
    }
    put_s("Villager #");
    put_n(id);
}
PORT_VAR(u16[64], name_tmp);
/* The villager's name into out (UTF-16, tags skipped), for the menu box (blob/vui.c). */
void vil_name(P<u8> v, P<u16> out, int cap) {
    P<u16> odp = dp;
    int odn = dn;
    u16* tmp = v_name_tmp.get();
    dp = GuestOf(tmp);
    dn = 0;
    if (v) {
        put_name(v);
    } else {
        put_s("?");
    }
    int n = 0;
    for (; n < dn && n < cap - 1 && n < 63; n++) {
        out[n] = tmp[n];
    }
    out[n] = 0;
    dp = odp;
    dn = odn;
}
PORT_VAR(u8[0x30], name_rec);
void vil_name_id(u32 id, P<u16> out, int cap) { /* the same by villager ID */
    u8* rec = v_name_rec.get();
    const u16 id16 = static_cast<u16>(id);
    std::memcpy(rec + 0x2c, &id16, 2);
    vil_name(GuestOf(rec), out, cap);
}
void put_choice(int n) { /* choice tag for n options; B picks the last */
    put_c(0x0e);
    put_c(15);
    put_c(static_cast<u16>(n - 2 + 5));
    put_c(static_cast<u16>(2 * n));
    for (int i = 0; i < n; i++) {
        put_c(0);
    }
}

/* ---- the two windows ------------------------------------------------------------------------------ */
BLOB_FN(int, cvil_town_full); /* villagers.c */
BLOB_FN(int, cvil_status, int);
BLOB_VAR(int, fr_page); /* list page; villager slot of the detail window */
#define fr_page (v_fr_page.get())
BLOB_VAR(int, fr_slot);
#define fr_slot (v_fr_slot.get())
BLOB_VAR(int, cv_page); /* villagers windows */
#define cv_page (v_cv_page.get())
BLOB_VAR(int, cv_shown);
#define cv_shown (v_cv_shown.get())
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
BLOB_VAR(u8[6], fr_map); /* list window: option -> slot (0xff = More/Back) */
#define fr_map (v_fr_map.get())
BLOB_VAR(int, fr_count);
#define fr_count (v_fr_count.get())
BLOB_VAR(int, canim_count); /* blob/anim.c */
#define canim_count (v_canim_count.get())
BLOB_VAR(int, canim_page);
#define canim_page (v_canim_page.get())
BLOB_VAR(int, canim_shown);
#define canim_shown (v_canim_shown.get())
BLOB_FN(P<const char>, canim_name, int);
BLOB_VAR(int, cvil_count); /* blob/villagers.c */
#define cvil_count (v_cvil_count.get())
BLOB_FN(P<const u16>, cvil_name, int);
BLOB_VAR(P<u8>, walk_msg_vil); /* blob/kiss.c */
#define walk_msg_vil (v_walk_msg_vil.get())

int fr_list_slots(int* out) {
    int n = 0;
    for (int k = 0; k < 10; k++) {
        if (fr_vil(k)) {
            out[n++] = k;
        }
    }
    return n;
}
P<const u16> fr_text(int which) {
    dp = GuestOf(&dyn_row(which)[0]);
    dn = 0;
    if (which == 0) { /* list */
        int all[10], n = fr_list_slots(all);
        int first = fr_page * 5, more = n > first + 5;
        if (first >= n) {
            fr_page = 0;
            first = 0;
            more = n > 5;
        }
        int shown = n - first < 5 ? n - first : 5;
        put_s("Whose friendship? (Best friends\nfrom 200, the most is 255.)");
        put_choice(shown + 1);
        fr_count = shown + 1;
        for (int i = 0; i < shown; i++) {
            P<u8> v = fr_vil(all[first + i]);
            int f = fr_get(v);
            fr_map[i] = static_cast<u8>(all[first + i]);
            put_c('\n');
            put_name(v);
            put_s(" (");
            if (f < 0) {
                put_s("not met");
            } else {
                put_n(f);
            }
            put_c(')');
        }
        fr_map[shown] = 0xff;
        put_s(more ? "\nMore..." : "\nBack");
    } else if (which == 3) { /* custom animations (blob/anim.c) */
        int first = canim_page * 5;
        if (first >= canim_count) {
            canim_page = 0;
            first = 0;
        }
        int shown = canim_count - first < 5 ? canim_count - first : 5;
        int more = canim_count > first + 5;
        if (!canim_count) {
            put_s("No custom animations found.\n(romfs/Vins/Anim/*.bcres)");
        } else {
            put_s("Play which animation?\n(Walk to stop a looping one.)");
        }
        put_choice(shown + 1);
        canim_shown = shown;
        for (int i = 0; i < shown; i++) {
            P<const char> n = canim_name(first + i);
            put_c('\n');
            for (int c = 0; n[c] && c < 24; c++) {
                put_c(static_cast<u8>(n[c]));
            }
        }
        put_s(more ? "\nMore..." : "\nBack");
    } else if (which == 4) { /* custom villagers (blob/villagers.c) */
        int first = cv_page * 5;
        if (first >= cvil_count) {
            cv_page = 0;
            first = 0;
        }
        int shown = cvil_count - first < 5 ? cvil_count - first : 5;
        int more = cvil_count > first + 5;
        if (!cvil_count) {
            put_s("No custom villagers found.\n(romfs/Npc/Custom/)");
        } else {
            put_s("Which custom villager should\nmove in?");
        }
        put_choice(shown + 1);
        cv_shown = shown;
        for (int i = 0; i < shown; i++) {
            P<const u16> n = cvil_name(first + i);
            int st = cvil_status(first + i);
            put_c('\n');
            for (int c = 0; n[c] && c < 15; c++) {
                put_c(n[c]);
            }
            if (st) {
                put_s(st == 1 ? " (in town)" : " (moving in)");
            }
        }
        put_s(more ? "\nMore..." : "\nBack");
    } else if (which == 5) { /* the resident they replace */
        int all[10], n = fr_list_slots(all);
        int room = !cvil_town_full();                         /* room in town: the empty plot first */
        int first = who_page * 5 - (room && who_page ? 1 : 0); /* (it takes a place on the first page) */
        if (first >= n) {
            who_page = 0;
            first = 0;
        }
        int plot = room && who_page == 0;
        int per = plot ? 4 : 5;
        int shown = n - first < per ? n - first : per;
        who_more = n > first + per;
        put_s(plot ? "Move into the empty plot, or\nreplace someone?" : "Who moves out to make room?");
        put_choice(shown + plot + 1);
        who_count = shown + plot + 1;
        if (plot) {
            who_map[0] = 0xfe;
            put_s("\nThe empty plot (tomorrow)");
        }
        for (int i = 0; i < shown; i++) {
            who_map[i + plot] = static_cast<u8>(all[first + i]);
            put_c('\n');
            put_name(fr_vil(all[first + i]));
        }
        who_map[shown + plot] = 0xff;
        put_s(who_more ? "\nMore..." : "\nBack");
    } else if (which == 6) { /* the replacement's result */
        if (cv_result == 3) {
            put_s("They'll move into the empty plot\ntomorrow. Save, then come back.");
        } else if (cv_result == 0) {
            put_s("Done! Go into a building and\nback out to meet them.");
        } else if (cv_result == 1) {
            put_s("Every villager of that species\nis already in use.");
        } else if (cv_result == 4) {
            put_s("Someone is already moving in.\nTry again once they arrive.");
        } else if (cv_result == 5) {
            put_s("They already live here (or are\nmoving in).");
        } else {
            put_s("That didn't work.");
        }
    } else if (which == 2) { /* a walk ended (blob/kiss.c walk_end) */
        put_s("You had a lovely walk with ");
        if (walk_msg_vil && *P<u16>(walk_msg_vil + 0x2c) < NPC_NAME_COUNT) {
            put_name(walk_msg_vil);
        } else {
            put_s("your friend");
        }
        put_s(".");
    } else { /* one villager */
        P<u8> v = fr_vil(fr_slot);
        int f = fr_get(v);
        if (!v) {
            put_s("That villager has moved away.");
            put_choice(2);
            put_s("\nBack\nDone");
        } else if (f < 0) {
            put_name(v);
            put_s(" hasn't met you yet.");
            put_choice(2);
            put_s("\nBack\nDone");
        } else {
            put_name(v);
            put_s("'s friendship: ");
            put_n(f);
            put_s(" / 255");
            put_choice(5);
            put_s("\nMax (255)\nBest friends (200)\nFriends (100)\nStrangers (0)\nBack");
        }
    }
    put_c(0);
    return P<const u16>(GuestOf(&dyn_row(which)[0]));
}

/* bl 0x1597e0 at 0x601f60 (guarded): LMS GetText for the message window. */
P<const u16> c_gettext(P<void> msbt, int idx) {
    P<const u16> t = FN(0x1597e0, P<const u16>, P<void>, int)(msbt, idx);
    if (t && t[0] == '@' && t[1] == 'V' && t[2] >= '0' && t[2] <= '6') {
        return fr_text(t[2] - '0');
    }
    return t;
}

} // namespace

/// Villager names (every stock ID, as the menu box asks for them) and the friendship list window's text: the C
/// code's and this file's, character for character. (Names need the game's text loaded: else both say "Villager #".)
int TestFriend() {
    Local<u16[64]> theirs;
    Local<u16[64]> mine;
    int differ = 0, named = 0;
    for (u32 id = 0; id < NPC_NAME_COUNT; id++) {
        CallOriginal("vil_name_id", {id, theirs.a, 64});
        vil_name_id(id, mine.ptr(), 64);
        bool same = true;
        for (int i = 0; i < 64; i++) {
            if (theirs[i] != mine[i]) {
                same = false;
                break;
            }
            if (!mine[i]) {
                break;
            }
        }
        differ += !same;
        named += mine[0] != 'V'; /* (not "Villager #n") */
    }
    std::string first;
    for (int i = 0; i < 20 && mine[i]; i++) {
        first += static_cast<char>(mine[i] < 128 ? static_cast<int>(mine[i]) : '?');
    }
    LOG_INFO(Core_ARM11, "native port: friend: {} of {} villager names from the game's text (the last: {}), {} differ from the C code's",
             named, NPC_NAME_COUNT, first, differ);
    return differ ? 1 : 0;
}

bool InstallFriend() {
    return InstallFile("friend", {{"fr_vil", ENTRY(fr_vil)},
                                  {"fr_get", ENTRY(fr_get)},
                                  {"fr_set", ENTRY(fr_set)},
                                  {"vil_name", ENTRY(vil_name)},
                                  {"vil_name_id", ENTRY(vil_name_id)},
                                  {"c_gettext", ENTRY(c_gettext)}});
}

} // namespace Native::Port
