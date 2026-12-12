// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The mod's blob/balloon.c, ported (port.h).

   Balloon presents: any furniture, and a debug fly-by.

   Balloons belong to ModuleVillage (BsVillageBalloonMgr, profile 0xF0; AcBalloon, profile 0xF1). Every 300 frames at
   minutes ending in 4 the manager rolls for one; a popped balloon drops present 0x2036. Opening that present is
   the pockets' action FUN_0019dd90: it fills a bit list with FUN_002fc2a4(bits, 0x12) - the Item.bin +0x0d group
   0x12, the balloon set - or, once all of that is collected, now and then group 0xb4 or the store's stock (mode 8),
   and picks one with FUN_002fea2c (c_item_pick, items.c). build_mod.py sends it to c_balloon_list every time:
   every piece of furniture the game would let you sell or trade (Item.bin +0x1c bit 7 clear, which leaves out the
   event and special sets), with the game's own regional rule (+0x1b bit 0) - the older games' pool. The list is
   broad, so custom pieces with "gifts" join it as in other gift picks.

   The manager (u8 *) is at 0x94edc4, written by its create (Village +0x1190) and never cleared, so it is only
   trusted in town with the module where its vtable says: Village's text base = vtable - 0x20bbc. Fields: +0x594
   a balloon is out (cleared by AcBalloon's teardown, Village +0x1a0dc), +0x595 what it carries (0 present,
   1 silver slingshot, 2 golden slingshot, 3 sky egg). The start position comes from Village +0x12424
   (a random town edge at a random height above the ground); the actor is made by FUN_0057b9dc. */

#include <bit>
#include "common/logging/log.h"
#include "core/arm/recomp/native/port_game.h"

namespace Native::Port {

namespace {

#define ITEM_BIN (*P<P<u8>>(0xa1838c + 4))
#define BALLOON_MGR (*P<P<u8>>(0x94edc4))
#define VILLAGE_VT 0x20bbc  /* the manager's vtable in ModuleVillage */
#define VILLAGE_POS 0x12424 /* FUN(mgr, float pos[3]): a start position */
#define item_list_group FN(0x2fc2a4, void, P<u32>, u32)
#define actor_spawn FN(0x57b9dc, void, u32, P<void>, u32, P<float>, u32) /* (profile, parent, arg, pos, 0) */

void c_balloon_list(P<u32> bits, u32 group) { /* at 0x19ded8: bl FUN_002fc2a4(bits, 0x12) */
    P<u8> base = ITEM_BIN;
    if (!base) {
        item_list_group(bits, group);
        return;
    }
    int region = *P<u8>(FN(0x2fae84, P<u8>)() + 0x6214e) >> 4;
    for (u32 i = 0x29DF - 0x2000; i <= 0x30CB - 0x2000; i++) {
        P<const u8> r = base + i * 30;
        if (r[0xa] != 5 || (r[0x1c] & 0x80) || (region && (r[0x1b] & 1))) {
            continue;
        }
        bits[i >> 5] |= 1u << (i & 31);
    }
}

/* debug: a balloon with a present now. -> 1 sent, -1 one is already out, -2 not a town room, -3 the town has no
   balloon manager (never created), -4 the manager pointer does not lead to ModuleVillage. One at a time: the
   manager tracks one (+0x594, "the balloon" at 0x94edcc), and two at once crash the game. */
int balloon_summon() {
    P<u8> m = BALLOON_MGR;
    if (!village()) {
        return -2;
    }
    if (!m) {
        return -3;
    }
    u32 vt = U32(m), base = vt - VILLAGE_VT;
    u32 magic = vt < 0x100000 || (vt & 3) ? 0 : static_cast<u32>(U32(base + 0x80)); /* "CRO0", "FIXD" once linked */
    if ((magic != 0x304f5243 && magic != 0x44584946) || U32(base + VILLAGE_POS) != 0xE92D4070) {
        return -4;
    }
    if (m[0x594]) {
        return -1;
    }
    Local<float[3]> pos; /* { 0, 0, 0 } */
    FN(base + VILLAGE_POS, void, P<void>, P<float>)(m, pos);
    m[0x594] = 1;
    m[0x595] = 0;
    actor_spawn(0xF1, m, 0, pos, 0);
    return 1;
}

} // namespace

/// The gift list for a present: the C code's and this file's, from the same Item.bin. (Not before the game has
/// loaded Item.bin: without it both hand over to the game's own list, which reads it.)
int TestBalloon() {
    if (!ITEM_BIN) {
        LOG_INFO(Core_ARM11, "native port: balloon list not compared (Item.bin is not loaded yet)");
        return 0;
    }
    constexpr int WORDS = 0xBA; // a bit an item from 0x2000 on, as the game's lists are
    Local<u32[WORDS]> theirs;
    Local<u32[WORDS]> mine;
    CallOriginal("c_balloon_list", {theirs.a, 0x12});
    c_balloon_list(mine, 0x12);
    int differ = 0, set = 0;
    for (int i = 0; i < WORDS; i++) {
        differ += theirs[i] != mine[i];
        set += std::popcount(static_cast<u32>(mine[i]));
    }
    LOG_INFO(Core_ARM11, "native port: balloon list: {} items, {} of {} words differ from the C code's", set, differ, WORDS);
    return (differ || !set) ? 1 : 0;
}

bool InstallBalloon() {
    return InstallFile("balloon", {{"c_balloon_list", ENTRY(c_balloon_list)}, {"balloon_summon", ENTRY(balloon_summon)}});
}

} // namespace Native::Port
