// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The mod's blob/buy.c, ported (port.h).

   "I want to buy that": Hold R + A facing a piece of furniture in a villager's own home, and the villager offers to
   sell it (user request 2026-11-10). The game has this sale already, for a visit the villager invited the player to
   (flow NNPC_Q09_Trading: offer, refusals, not enough Bells, full pockets, the villager fetches the piece and hands it
   over, and the piece leaves its home for good: FUN_00112d34 empties that furniture slot of its save record). All
   of that is reused; this file only starts it outside a visit and sets the rules the user asked for:
     - 3 x the item's base price (the game's own sale asks 60-90 %),
     - one piece per villager per day, six pieces a day in all (kept in /vins_buy.dat),
     - a villager sometimes says no to a piece for the day (25 %); a friendship of 200 or more never says no. The
       game's own reasons for a no are dropped for everyone, except a piece with something standing on it.
   How the game starts it (ModuleIndoor, the host's AI 0xb56b38 in the analysis image): the furniture the player
   faces (FUN_00691b34) is looked up in the home's table of 12 places (FUN_00318fbc, 6 bytes each, x at +4, y at
   +5); the talk handler (the villager actor + 0x10e8) gets +0x2d8 = what FUN_00691b34 returned (2, or 1 for a piece
   with something on it) and +0x2d9 = the place's index, and the talk reason npc+0x1034 = 0x12. The indoor villager's
   execute then starts the talk (FUN_00578054) and its flow pick names Q09_Trading. The flow's handlers keep the
   price in handler +0x270 (the Bells check, the text and the payment all read it) and the refusal's kind in +0x27c
   (0-5: the six refusal lines).
   The mod's tools/build_buy.py adds four BRANCH 0x60 nodes to the flow, answered here (buy_branch), and the lines
   for the two limits to <P>_Q09_Trade2. */

#include "core/arm/recomp/native/port_game.h"

namespace Native::Port {

namespace {

#define ACTORS 0x9ab57c /* the actor list: +4 first node; +8 next, +0x10 actor */
#define SAVE (*P<P<u8>>(0x95BF74))
#define mode_cur FN(0x52be40, int) /* 0xe = no talk */
#define multiplayer FN(0x2fc900, int)
#define key_a FN(0x521d3c, int, u32)(1) /* as the game's own trigger */
#define item_init FN(0x2fc20c, void, P<void>)
#define item_free FN(0x2f777c, void, P<void>)
#define front_ftr FN(0x691b34, int, P<void>, int) /* -> {item, x, y} of the furniture the player faces; 0 = none */
#define home_places FN(0x318fbc, int, P<void>, int, int)
#define vil_ftr FN(0x310828, void, P<void>, P<void>, int) /* (out item, resident, index) */
#define item_valid FN(0x30b654, int, P<void>)
#define item_base FN(0x305630, int, P<void>) /* the base price (shops sell at it) */
#define date_now FN(0x56c45c, void, P<void>)
#define save_write FN(0x1b8e44, int, P<const char>, int, P<const void>, u32, int)
#define save_read FN(0x1b8b74, int, P<const char>, int, P<void>, u32)
#define BUY_PATH "/vins_buy.dat"
#define BUY_MAGIC 0x31594256u /* "VBY1" */
#define PER_DAY 6
#define REFUSE_PCT 25
#define NO_REFUSAL 200 /* friendship from which a villager never says no */
enum { P_DONE = 0x70, P_REFUSED, P_SELLING, P_LIMIT }; /* the BRANCH 0x60 parameters (tools/build_buy.py) */

BLOB_FN(int, r_held);               /* aichat.c */
BLOB_FN(int, friendship_of, P<u8>); /* kiss.c */

struct BuyState {
    u32 magic, day[2];
    u16 n, who[PER_DAY];
};
static_assert(sizeof(BuyState) == 28); /* (the file /vins_buy.dat is this, as the C code wrote it) */
PORT_VAR(BuyState, bs);
#define bs (v_bs.get())
PORT_VAR(P<u8>, buy_npc); /* the villager asked, until that talk is over */
#define buy_npc (v_buy_npc.get())
PORT_VAR(P<u8>, buy_vil);
#define buy_vil (v_buy_vil.get())
PORT_VAR(int, buy_t);
#define buy_t (v_buy_t.get())
PORT_VAR(int, buy_idle);
#define buy_idle (v_buy_idle.get())
PORT_VAR(int, a_was);
#define a_was (v_a_was.get())
PORT_VAR(int, free_was);
#define free_was (v_free_was.get())
#define player_free FN(0x5c3470, int) /* the game's own test before its trigger (FUN_005c507c(0x21, 0)) */

void buy_save() {
    bs.magic = BUY_MAGIC;
    save_write(GS(BUY_PATH), 0, GuestOf(&bs), sizeof(BuyState), 0);
}
void buy_load() {
    buy_npc = buy_vil = 0;
    if (save_read(GS(BUY_PATH), 0, GuestOf(&bs), sizeof(BuyState)) == 1 && bs.magic == BUY_MAGIC && bs.n <= PER_DAY) {
        return;
    }
    bs.day[0] = bs.day[1] = 0;
    bs.n = 0;
}
void roll_day() { /* a new day: nothing bought yet */
    Local<u8[16]> t;
    t[6] = t[7] = 0;
    date_now(t);
    u32 d0 = *P<u32>(P<u8>(t)), d1 = t[4] | t[5] << 8;
    if (d0 != bs.day[0] || d1 != bs.day[1]) {
        bs.day[0] = d0;
        bs.day[1] = d1;
        bs.n = 0;
    }
}
int buy_is(P<const u8> npc) { /* kiss.c: this talk is the sale, not a chat */
    return buy_npc && npc == buy_npc;
}

struct Facing { /* front_ftr's answer */
    u32 item;
    int x, y;
};

void buy_tick(P<u8> pl) {
    /* This runs after the player's own execute, where the same press of A may already have started something
       with the furniture, so "the player was free" is last frame's (the game's trigger does the same). */
    int a = key_a, edge = a && !a_was, was_free = free_was;
    a_was = a;
    free_was = player_free() && msg_idle(pl + PL_MSG);
    if (mode_cur() != 0xe) { /* in a talk (ours: it has begun) */
        if (buy_npc) {
            buy_t = -1;
        }
        buy_idle = 0;
        return;
    }
    if (buy_idle < 1000) {
        buy_idle++;
    }
    if (buy_npc) { /* our talk is over, or it never began (4 s) */
        if (buy_t < 0 || ++buy_t > 120) {
            buy_npc = buy_vil = 0;
        }
        return;
    }
    if (!edge || !r_held() || buy_idle < 20 || !was_free || !SAVE || multiplayer()) {
        return;
    }
    P<u8> base = SAVE + 0x292A4;
    int room = room_id();
    for (P<u8> node = *P<P<u8>>(ACTORS + 4); node; node = *P<P<u8>>(node + 8)) {
        P<u8> npc = *P<P<u8>>(node + 0x10);
        if (!npc || *P<u16>(npc + 0xC) != 0x191) {
            continue; /* a villager indoors */
        }
        P<u8> v = *P<P<u8>>(npc + 0x1028);
        if (v < base || static_cast<u32>(v - base) % 0x2518 || static_cast<u32>(v - base) / 0x2518 >= 10) {
            continue;
        }
        if (room != 0x1b + static_cast<int>(static_cast<u32>(v - base) / 0x2518)) {
            continue; /* in its own home */
        }
        P<u8> recept = npc + 0x10e8;
        if (npc[0x1034] != 0xff || *P<P<u8>>(recept + 0xf0) != npc) {
            return; /* a talk of its own is coming */
        }
        Local<Facing> f;
        Local<u8[0x48]> places;
        int idx = -1;
        item_init(f);
        int kind = front_ftr(f, 0);
        if (kind) {
            home_places(places, 0x48, static_cast<signed char>(v[0x24f0]));
            const int fx = f->x, fy = f->y;
            for (int i = 0; i < 12 && idx < 0; i++) {
                if (places[i * 6 + 4] == fx && places[i * 6 + 5] == fy) {
                    idx = i;
                }
            }
        }
        item_free(f);
        if (idx < 0) {
            return; /* not facing one of its pieces */
        }
        recept[0x2d8] = static_cast<u8>(kind);
        recept[0x2d9] = static_cast<u8>(idx);
        npc[0x1034] = 0x12; /* the game's "trading" talk */
        buy_npc = npc;
        buy_vil = v;
        buy_t = 0;
        return;
    }
}

/* The flow's added BRANCH nodes. In the game's own sale (a visit) they all answer 0: nothing changes. */
int buy_branch(P<u8> recept, int prm, P<int> result) {
    if (prm < P_DONE || prm > P_LIMIT) {
        return 0;
    }
    *result = 0;
    P<u8> npc = *P<P<u8>>(recept + 0xf0), v = buy_vil;
    if (!buy_npc || npc != buy_npc || *P<P<u8>>(npc + 0x1028) != v) {
        return 1;
    }
    u16 id = *P<u16>(v + 0x2c);
    int idx = static_cast<signed char>(recept[0x2d9]);
    roll_day();
    if (prm == P_LIMIT) { /* at the entry: 1 = this villager sold one today, 2 = six today */
        for (int i = 0; i < bs.n; i++) {
            if (bs.who[i] == id) {
                *result = 1;
                return 1;
            }
        }
        if (bs.n >= PER_DAY) {
            *result = 2;
        }
        return 1;
    }
    if (prm == P_DONE) { /* paid and handed over */
        if (bs.n < PER_DAY) {
            bs.who[bs.n++] = id;
        }
        return 1;
    }
    Local<u32> it;
    vil_ftr(it, v, idx);
    int ok = idx >= 0 && idx < 16 && item_valid(it), price = ok ? item_base(it) * 3 : 0;
    item_free(it);
    /* The game's own answer is not used: it refuses every piece a villager's home came with (reason 2, the flags
       in its static data: FUN_00310530), which is nearly all of them (user test 2026-11-10).
       Only "something stands on it" (4) is kept. Ours: a no for this piece today by chance, never from a friend. */
    int friends = friendship_of(v) >= NO_REFUSAL;
    u32 h = bs.day[0] ^ (bs.day[1] * 0x9E3779B1u) ^ (static_cast<u32>(id) << 8) ^ static_cast<u32>(idx); /* the same answer all day */
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    h *= 0x297A2D39u;
    h ^= h >> 15;
    int no = !ok || (!friends && h % 100 < REFUSE_PCT);
    if (prm == P_SELLING) { /* the game would sell: 1 = no after all (a refusal line) */
        if (no) {
            static const u8 kinds[3] = {2, 3, 5}; /* means too much / a favourite / not for sale */
            recept[0x27c] = kinds[(h >> 8) % 3];
            *result = 1;
            return 1;
        }
    } else { /* P_REFUSED, the game says no: 1 = sell it anyway */
        if (no || recept[0x27c] == 4 || recept[0x27c] > 5) {
            return 1; /* its own refusal line */
        }
        *result = 1;
    }
    *P<int>(recept + 0x270) = price < 300 ? 300 : price;
    return 1;
}

} // namespace

bool InstallBuy() {
    return InstallFile("buy", {{"buy_save", ENTRY(buy_save)},
                               {"buy_load", ENTRY(buy_load)},
                               {"buy_is", ENTRY(buy_is)},
                               {"buy_tick", ENTRY(buy_tick)},
                               {"buy_branch", ENTRY(buy_branch)}});
}

} // namespace Native::Port
