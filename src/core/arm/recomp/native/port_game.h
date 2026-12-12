// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include "core/arm/recomp/native/port.h"

/// Game functions and data (ACNL Welcome amiibo USA): the mod's blob/game.h for the ported files. Addresses from the
/// mod project's work/index/names.tsv and work/findings.
namespace Native::Port {

using s16 = std::int16_t;

#define player_exec_stock FN(0x68d0a4, void, P<void>)               /* AcPlayer execute */
#define player_move_stock FN(0x64f610, int, P<void>, int)           /* per-frame move + collision */
#define player_tan_daily FN(0x20c03c, void, P<void>, int)           /* (player save block, days) */
#define player_get_local FN(0x5c33cc, P<u8>, int, int)              /* (4, 0) -> local player actor */
#define save_selected FN(0x2fb94c, P<u8>)                           /* selected player's save block */
#define save_block_ok FN(0x2fbd54, int, P<void>)                    /* (block + 0x55A6) */
#define sys_msg FN(0x67f0c8, void, P<void>, int, int, P<void>)      /* (player, msg, file 0 = SYS_Player, look-at) */
#define msg_idle FN(0x723ad4, int, P<void>)                         /* (player + 0x68): message slot free */
#define choice_stock FN(0x2fabd8, void, P<void>, P<void>, int)
#define mode_active FN(0x3170f8, int, int, int)                     /* (mode, 0) */
#define player_stop FN(0x52c01c, int, int)                          /* (0x8b): mode-7 request, as a tab press does */
#define player_release FN(0x52c698, void)
#define menu_can_open FN(0x6d1d40, int)
#define state_change FN(0x81bb74, void, P<void>, u32, u32)          /* (fsm, state exec, 0) */
#define tab_anim_reset FN(0x2f6e14, void, P<void>)
#define wallet_add FN(0x2bfadc, void, P<void>, int)                 /* (block + 0x6BD0, n) */
#define bank_add FN(0x305a40, void, P<void>, int)                   /* (block, n) */

#define PL_STATE 0x1a9  /* player actor: current state byte (6 = idle, 0x29 = system message) */
#define PL_MSG 0x68     /* player actor: message object */
#define PL_CHOICE 0x154 /* player actor: last choice (0..3 only) */
#define MENU_MGR 0x94fd3c /* BsMenuMgr*; +0x1e0 BsMenuTab*, +0x1e4 town map */

#define menu_request FN(0x6d1ffc, int, int, int)                    /* (menu id, arg) */
#define catalog_open FN(0x6d2888, int, int)                         /* (0) = T&T catalog book */
#define catalog_destroy FN(0x21ca24, int, P<void>)
#define cat_order_stock FN(0x1e4830, void, P<void>)
#define item_make FN(0x2fcbb0, P<u16>, P<u16>, u32)                 /* (Item*, id) */
#define give_pockets FN(0x2bf814, int, P<void>, P<void>, int, int)  /* (pockets, Item*, 0, markCollected) */
#define MENU_FLAGS 0x94fd58
#define CAT_DLG 0x98c56c    /* catalog's message dialog request */
#define DBG_STORAGE 0x944e90 /* u8: storage screen shows the generated item list (patch AD) */

/* Software keyboard (BsSkb, menu 0x61) - settings as the catalog's own search (0x21bdb0..) */
#define SKB_CFG 0xad6140    /* +0x138: result 1 = Quit, 2 = Confirm */
#define SKB_MODE 0x95e0cb   /* 0xe = "Search for what?" */
#define SKB_CLOSE 0x95e0c9  /* set when Quit/Confirm pressed; the parent must close it */
#define SKB_OWNBUF 0x95e0ca
#define SKB_INIT 0x95e0e8
#define SKB_BUF 0x95e0f0
#define SKB_INST 0x950648   /* BsSkb instance or 0 */
#define MENU_REQ 0x94fd0c
#define skb_labels_default FN(0x6d2750, void)
#define msg_get FN(0x75be20, int, P<void>, P<void>, P<const char>, int) /* (msgmgr, WordRes*, file, idx) */
#define item_category FN(0x2fcb34, int, P<const void>)              /* (Item*) */

/* Used by several files (the mod's layer1.c): the room is one of the town's */
#define room_flag FN(0x2f74e0, int, int, int)
#define room_id FN(0x2f74c8, int)
inline int village() {
    return room_flag(0x20, room_id());
}

} // namespace Native::Port
