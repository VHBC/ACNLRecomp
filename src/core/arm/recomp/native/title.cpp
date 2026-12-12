// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// Debug mode (the launcher's switch, the mod's debug_on): no "Last time you left without saving" from Isabelle.
//
// Her title conversation (SYS_Start2.msbf) branches at node 17 on condition 0x60 with parameter 1, which the title
// module (PlSelect+0x1908) answers with its flag for a session that ended without saving (this+0x5C0): case 1 leads
// (through condition 0x1e) to the warning, case 0 straight on. The module asks the game's handlers first, from
// NpcSpTalkRecept's branch handler FUN_0029da30(recept, int* case, FlowNode*), so answering there wins.

#include "core/arm/recomp/native/native.h"

namespace Native {

namespace {

constexpr u32 FN_ROOM = 0x2f74c8;      // the room the player is in
constexpr u32 ROOM_TITLE = 0x63;       // Isabelle's title conversation
constexpr u32 NODE_RAW = 4;            // FlowNode wrapper: the 16-byte FLW3 node
constexpr u32 RAW_PARAM = 4;           // u32: lo16 the branch's parameter
constexpr u32 RAW_CONDITION = 0xa;     // u16: a branch's condition id
constexpr u32 COND_LEFT_UNSAVED = 0x60; // with parameter 1

u32 sym_debug, sym_paint;
Fn branch_orig;

void TitleBranch(Ctx* c) {
    const u32 args[4] = {c->r[0], c->r[1], c->r[2], c->r[3]};
    const u32 out_case = args[1], node = args[2];
    // Harriet's body paint (the mod's tools/build_paint.py): in her contacts flow, branch 0x60 with parameter 0x7001
    // asks whether a paint was chosen in the chair (case 1: round her eye questions), 0x7002 whether it is the wash
    // (case 1: no charge). The mod's paint_pending: 0 none, 1-4 a paint, 6 the wash.
    if (node && sym_paint) {
        const u32 raw = R32(c, node + NODE_RAW);
        const u32 param = raw ? R32(c, raw + RAW_PARAM) & 0xffff : 0;
        if (raw && mem_r16(c, raw + RAW_CONDITION) == COND_LEFT_UNSAVED && (param == 0x7001 || param == 0x7002)) {
            const u32 pending = R32(c, sym_paint);
            W32(c, out_case, param == 0x7001 ? (pending != 0) : (pending == 6));
            c->r[0] = 1; // handled
            Return(c);
            return;
        }
    }
    if (node && R32(c, sym_debug)) {
        const u32 raw = R32(c, node + NODE_RAW);
        if (raw && (mem_r16(c, raw + RAW_CONDITION) == COND_LEFT_UNSAVED) && (R32(c, raw + RAW_PARAM) & 0xffff) == 1) {
            if (Call(c, FN_ROOM) == ROOM_TITLE) {
                W32(c, out_case, 0); // as after a saved session
                c->r[0] = 1;         // handled
                Return(c);
                return;
            }
            // Another conversation with the same condition and parameter (Cyrus's has one: the user's crash,
            // 2026-11-11, the handler entered with the room number 0x2b as its object): the call above used r0-r3.
            for (int k = 0; k < 4; k++) {
                c->r[k] = args[k];
            }
        }
    }
    branch_orig(c);
}

} // namespace

bool InstallTitle() {
    sym_debug = Symbol("debug_on");
    sym_paint = Symbol("paint_pending"); // 0 with a mod build that has no body paint
    return sym_debug && Hook("0x29da30", TitleBranch, &branch_orig);
}

} // namespace Native
