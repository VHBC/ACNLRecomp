// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The mod's hooks into the game, done natively.

   Vins Additions reached its code through code.ips patches: a branch at a game address into a slot of the blob's jump
   table (blob/start.S), often through a "guarded cave" (stock code until the blob is loaded) or a little assembly
   stub that moved registers about. Here each such place is a hooks.txt "at" line instead: the recompiled game runs a
   function of this file in place of that one instruction (native.h HookAt), and the mod's build leaves the patch out
   (tools/build_mod.py reads hooks.txt). What the hook calls is the mod's function as the program runs it now: its
   native port (port_*.cpp), straight through its hook slot (SlotOf), not through its address in the blob.

   hooks.txt says what to do in the line's name (its comment lists them): "bl:FN", "blt:FN", "blne:FN" and "b:FN" go
   to Generic below; any other name to a handler of its own (Custom).

   A hook sets c->r[15] to where the game goes on: r15 holds the next instruction on the way in; its own address runs
   the replaced instruction after all (the stock path); the caller's return address returns.

   Since 2026-11-14 the mod has no blob and no code.ips at all: the last caves (outdoor furniture, the title's look
   preview, the debug item giver, body paint, the VRAM getter) are handlers here too, and so are the mod's few functions
   that had no C original (the start.S orig_* stubs, walk-through-walls). The game's plain patches are
   recomp/patches.txt. */

#include <array>
#include <cstring>
#include <string>
#include <unordered_map>
#include <utility>
#include "common/logging/log.h"
#include "core/arm/recomp/native/native.h"
#include "core/arm/recomp/native/port.h" /* (Port::GS: a string the game can read) */

namespace Native {

namespace {

/// The mod has started (blob_init ran, at the game's Item.bin load: mod_start below). What the guarded caves tested
/// as "the blob is loaded": hooks into the mod's functions run the stock instruction until then.
bool mod_ready = false;
bool blob_loaded(Ctx*) {
    return mod_ready;
}

/// The next time the game enters the function at this address, its native hook ("b:FN") lets the stock function run:
/// the mod's orig_* (the old start.S stubs that ran a hooked function's first instruction and jumped on).
u32 stock_once = 0;

/// The mod's function `name` as the program runs it (its native port once installed), on the guest's registers.
struct Mod {
    std::string name;
    Fn* slot = nullptr;
    void operator()(Ctx* c) {
        if (!slot) {
            slot = SlotOf(name.c_str());
        }
        (*slot)(c);
    }
};
Mod* ModOf(const std::string& name) { // one per function, made once
    static std::unordered_map<std::string, Mod> mods;
    Mod& m = mods[name];
    m.name = name;
    return &m;
}

/// A call replaced by a call of the mod's function with the same arguments (r0-r3, the stack as the game set it).
void call_here(Ctx* c, Mod& fn, bool thumb) {
    const u32 next = c->r[15];
    c->r[14] = next | (thumb ? 1 : 0);
    fn(c);
    c->r[15] = next;
}

/// The address of one of the mod's variables (hooks.txt / the blob's symbols).
u32 var(const char* name) {
    const u32 a = Symbol(name);
    if (!a) {
        LOG_ERROR(Core_ARM11, "native: glue: the mod has no '{}'", name);
    }
    return a;
}

// ---- the generic kinds -------------------------------------------------------------------------------------------
enum class Kind { Bl, BlThumb, BlNe, BlEq, B, Pre, Or, Note };
struct Site {
    Kind kind;
    Mod* fn;
};
std::unordered_map<u32, Site> sites; // by the instruction's address

/// r0-r3, ip and lr of the guest, kept around a call of ours that may change them
struct Keep {
    Ctx* c;
    u32 r[4], ip, lr;
    explicit Keep(Ctx* cc) : c(cc), ip(cc->r[12]), lr(cc->r[14]) {
        std::memcpy(r, c->r, sizeof r);
    }
    void back() {
        std::memcpy(c->r, r, sizeof r);
        c->r[12] = ip;
        c->r[14] = lr;
    }
};
void Generic(Ctx* c) {
    const u32 at = c->r[15] - 4; // (a Thumb bl pair is 4 bytes too)
    if (stock_once == at) {
        stock_once = 0;
        c->r[15] = at;
        return;
    }
    const auto it = sites.find(at);
    if (it == sites.end() || !blob_loaded(c)) {
        c->r[15] = at; // stock
        return;
    }
    Site& s = it->second;
    switch (s.kind) {
    case Kind::Bl:
        call_here(c, *s.fn, false);
        break;
    case Kind::BlThumb:
        call_here(c, *s.fn, true);
        break;
    case Kind::BlNe:
        if (!c->z) {
            call_here(c, *s.fn, false);
        }
        break;
    case Kind::BlEq:
        if (c->z) {
            call_here(c, *s.fn, false);
        }
        break;
    case Kind::B: // in place of the function (or a tail call): lr is the caller's; back to it
        (*s.fn)(c);
        c->r[15] = c->r[14];
        break;
    case Kind::Pre: { // at an entry: FN first; nonzero = done (back to the caller, the arguments as they were)
        Keep keep(c);
        call_here(c, *s.fn, false);
        const u32 done = c->r[0];
        keep.back();
        c->r[15] = done ? c->r[14] : at;
        break;
    }
    case Kind::Or: { // at an entry: FN's nonzero result is the answer (r1 = the first argument, as the cave left it)
        Keep keep(c);
        call_here(c, *s.fn, false);
        const u32 r = c->r[0];
        keep.back();
        if (r) {
            c->r[0] = r;
            c->r[1] = keep.r[0];
            c->r[15] = c->r[14];
        } else {
            c->r[15] = at;
        }
        break;
    }
    case Kind::Note: { // at an entry: FN is told (everything kept), then the stock function
        Keep keep(c);
        call_here(c, *s.fn, false);
        keep.back();
        c->r[15] = at;
        break;
    }
    }
}

// ---- handlers of their own (the stubs of start.S) -------------------------------------------------------------------
int village(Ctx* c) { // the room is one of the town's (layer1.c village)
    return static_cast<int>(Call(c, 0x2f74e0, {0x20, Call(c, 0x2f74c8)}));
}

/* 0x6d54d0: the tab bar has just decided which tab was pressed (r4 = BsMenuTab, r8 = index; r0-r3 free there). A
   nonzero result from c_tab_pressed takes the tab bar's own "not now" path at 0x6d55f8; otherwise the replaced
   instruction (ldr r0, =0x94fd88) and on (start.S tab_stub). */
void TabPressed(Ctx* c) {
    const u32 pc = c->r[15] - 4;
    if (!blob_loaded(c)) {
        c->r[15] = pc;
        return;
    }
    static Mod* fn = ModOf("c_tab_pressed");
    const u32 lr = c->r[14];
    c->r[0] = c->r[4];
    c->r[1] = c->r[8];
    call_here(c, *fn, false);
    c->r[14] = lr;
    c->r[15] = c->r[0] ? 0x6d55f8 : pc;
}

/* blx r1 at 0x21a5a4, 0x21adf0, 0x21afd8: the catalog's "is this item unavailable?" (list->vt[0x28]): never while
   the debug catalog is open (start.S cat_gate). */
void CatGate(Ctx* c) {
    const u32 pc = c->r[15] - 4;
    static u32 open = 0;
    if (!open) {
        open = var("vins_cat_open");
    }
    if (blob_loaded(c) && open && R8(c, open)) {
        c->r[0] = 0; // (the call's result: available)
        return;
    }
    c->r[15] = pc;
}

/* 0x1b0098, in place of add r7, r7, #0xc20: the catalog's list builder takes the save's "collected" bits from
   r7 + 0xc20; while the debug catalog is open, our own bit array instead (start.S cat_bits). */
void CatBits(Ctx* c) {
    static u32 ptr = 0;
    if (!ptr) {
        ptr = var("cat_bits_ptr");
    }
    c->r[7] += 0xc20;
    const u32 bits = blob_loaded(c) && ptr ? R32(c, ptr) : 0;
    if (bits) {
        c->r[7] = bits;
    }
}

/* 0x19a8cc, bl room_flag(8, room): also true for "place on a table top" in the town; r5 = the Item (start.S
   place_gate_stub: r2 = r5, then c_place_gate). */
void PlaceGate(Ctx* c) {
    if (!blob_loaded(c)) {
        c->r[15] -= 4;
        return;
    }
    static Mod* fn = ModOf("c_place_gate");
    c->r[2] = c->r[5];
    call_here(c, *fn, false);
}

/* 0x56ed6c (actor r4) and 0x570e68 (actor r5): bl FUN_00582b1c, a piece's initial on/off state; the actor goes along
   in onoff_actor so the town (no bitmap) can use the item's default (start.S onoff_stub_r4 / _r5). */
void OnOff(Ctx* c, int actor_reg) {
    if (!blob_loaded(c)) {
        c->r[15] -= 4;
        return;
    }
    static u32 actor = 0;
    if (!actor) {
        actor = var("onoff_actor");
    }
    static Mod* fn = ModOf("c_onoff");
    if (actor) {
        W32(c, actor, c->r[actor_reg]);
    }
    call_here(c, *fn, false);
}
void OnOff4(Ctx* c) {
    OnOff(c, 4);
}
void OnOff5(Ctx* c) {
    OnOff(c, 5);
}

/* 0x164f70, bl FUN_002fcaf4 in the drop check FUN_00164ea8 (r0 = the tile's item, r8 = the check's mode; r1 free):
   c_drop_empty(item, mode) (start.S drop_empty_stub). */
void DropEmpty(Ctx* c) {
    if (!blob_loaded(c)) {
        c->r[15] -= 4;
        return;
    }
    static Mod* fn = ModOf("c_drop_empty");
    c->r[1] = c->r[8];
    call_here(c, *fn, false);
}

/* 0x327430, in place of ldr r0, [r4, #0x478] (BsMenuRoomLightSwitch "In" enter; r4 = the panel): in the cave no light
   switch or storage slot (r5 = 0); r1-r3 kept, no flags read before the next cmp (start.S cave_sw_stub). */
void CaveSwitch(Ctx* c) {
    const u32 pc = c->r[15] - 4;
    if (!blob_loaded(c)) {
        c->r[15] = pc;
        return;
    }
    static Mod* fn = ModOf("c_cave_switch");
    Keep keep(c);
    c->r[0] = c->r[4];
    call_here(c, *fn, false);
    const u32 off = c->r[0];
    keep.back();
    if (off) {
        c->r[5] = 0;
    }
    c->r[0] = R32(c, c->r[4] + 0x478);
}

/* 0x575840 in FUN_00575824 (a furniture piece's footprint into the map), in place of ldrb r0, [r6, #0x5ec] (its mode;
   2 = the catalog preview's way out): the stepping stones (items 0x3d02 / 0x3d03, tools/build_stones.py) stand in the
   river, their item must not go into the map (start.S stone_commit_stub; r1-r3 free there). */
void StoneCommit(Ctx* c) {
    u32 mode = R8(c, c->r[6] + 0x5ec);
    const u32 item = (mem_r16(c, c->r[6] + 0x5e4) & 0x7fffu) - 0x3d02;
    if (item <= 1) {
        mode = 2;
    }
    c->r[0] = mode;
    c->r[1] = item;
    c->r[2] = 0x3d02;
}

/* 0x60028c, the flow runner's "replace the current flow" (r0 = runner): dropped while flow_block is set, so a talk cut
   short by the Interact button starts no follow-up flow (blob/kiss.c; start.S replace_stub). */
void Replace(Ctx* c) {
    static u32 block = 0;
    if (!block) {
        block = var("flow_block");
    }
    if (blob_loaded(c) && block && R32(c, block)) {
        c->r[15] = c->r[14]; // bx lr
        return;
    }
    c->r[15] -= 4;
}

/* 0x165308, blx r3: the object's event handler (r0 = actor, r2 = event); then c_chest_event(actor, event) answers
   storage furniture in the town; r0-r3 as they were before the call (start.S chest_stub). */
void Chest(Ctx* c) {
    const u32 pc = c->r[15] - 4;
    if (!blob_loaded(c)) {
        c->r[15] = pc;
        return;
    }
    static Mod* fn = ModOf("c_chest_event");
    Keep keep(c);
    const u32 next = c->r[15];
    c->r[14] = next;
    rt_call(c, keep.r[3]);
    c->r[0] = keep.r[0];
    c->r[1] = keep.r[2];
    call_here(c, *fn, false);
    keep.back();
    c->r[14] = next;
    c->r[15] = next;
}

/* Layer 1 of the occupancy grid in a village room: our 64x80 grid (blob/layer1.c); elsewhere stock. Entries of
   0x7457e8 (lookup: grid, x, y, layer = r3), 0x4e9738 (write) and 0x4e9894 (clear) (their layer the 5th argument, at
   [sp]) (start.S l1get_stub, l1set_stub, l1clr_stub). */
void L1(Ctx* c, u32 layer, const char* name) {
    const u32 pc = c->r[15] - 4;
    if (!blob_loaded(c) || layer != 1) {
        c->r[15] = pc;
        return;
    }
    Keep keep(c);
    const int town = village(c);
    keep.back();
    if (!town) {
        c->r[15] = pc;
        return;
    }
    (*ModOf(name))(c);
    c->r[15] = c->r[14];
}
void L1Get(Ctx* c) {
    L1(c, c->r[3], "c_l1_get");
}
void L1Set(Ctx* c) {
    L1(c, R32(c, c->r[13]), "c_l1_set");
}
void L1Clr(Ctx* c) {
    L1(c, R32(c, c->r[13]), "c_l1_clr");
}
/* 0x4e9dc8, 0x4e74d8, 0x4e1204: the occupancy resets: our grid too (l1_reset), then the replaced instruction. */
void L1Reset(Ctx* c) {
    const u32 pc = c->r[15] - 4;
    if (blob_loaded(c)) {
        static Mod* fn = ModOf("l1_reset");
        Keep keep(c);
        call_here(c, *fn, false);
        keep.back();
    }
    c->r[15] = pc;
}

/* 0x257b64, in place of bl FUN_00258734 (the pocket design screen decides a control: r0 = screen, r1 = index):
   c_dsn_decide; nonzero = our button, which changed the state itself, so the stock "selected" state change after the
   call (0x257b68..0x257b74) is skipped (was the DSNCAVE). */
void DsnDecide(Ctx* c) {
    const u32 pc = c->r[15] - 4;
    if (!blob_loaded(c)) {
        c->r[15] = pc;
        return;
    }
    static Mod* fn = ModOf("c_dsn_decide");
    call_here(c, *fn, false);
    if (c->r[0]) {
        c->r[15] = 0x257b78;
    }
}

/* 0x59045c and 0x59047c, in place of ldr r0, [r4, #0x68] (a ground object's flags, as FUN_00590298 reads them; r4 =
   the object): c_tile_flags(object) adds 0x800 for pattern tiles with transparent pixels (was the FLAGCAVE). */
void TileFlags(Ctx* c) {
    if (!blob_loaded(c)) {
        c->r[15] -= 4;
        return;
    }
    static Mod* fn = ModOf("c_tile_flags");
    c->r[0] = c->r[4];
    call_here(c, *fn, false);
}

/* The entry of the IFlowRecept event dispatcher 0x5d908c (r0 recept, r1 flow, r2 node; r3 free): event ids
   0xF0..0xF3 (the villager chat) go to c_flow_event, which answers the dispatcher's caller; any other is stock (was
   start.S flow_event_stub behind a guard). */
void FlowEvent(Ctx* c) {
    const u32 pc = c->r[15] - 4;
    if (!blob_loaded(c)) {
        c->r[15] = pc;
        return;
    }
    const u32 id = mem_r16(c, R32(c, c->r[2] + 4) + 0xa);
    if (id - 0xf0 > 7) { /* (0xF0..0xF3 the villager chat, 0xF4.. the pattern roller: port_dpages.cpp) */
        c->r[15] = pc;
        return;
    }
    static Mod* fn = ModOf("c_flow_event");
    (*fn)(c);
    c->r[15] = c->r[14];
}

/* 0x758254 in FUN_00758204 (a letter's sender line: r4 = the letter, r5 = its kind, mail + 0x271), in place of
   cmp r5, #0x23 / bhs: the line is message table[kind] (0x88e7f8) of Script/Str/SYS_2D_Mail. Sable's letter with the
   pattern roller (port_dpages.cpp) has the Nintendo letter's kind 0x1e (a kind of its own, 0x23, crashed the game
   when the letter was opened: the reader at 0x758bbc takes kinds >= 0x23 for a person's letter) but plain lacy paper
   (stationery index +0x26f == 3; the Nintendo letter is on Nintendo paper, index 0x42): that one gets message number 38, which no stock letter has, and the fetch at 0x758668 (c_mail_sender,
   port_dpages.cpp) puts "From the Able Sisters" in for it (a message added to SYS_2D_Mail fails the game's
   message-count check and the game hangs). Everything else as stock (r0 = the table, r6 = the message, then the
   kind-0x1b test; 0x23 and up where the stock bhs goes). */
void MailKind(Ctx* c) {
    const u32 k = c->r[5];
    if (k >= 0x23) {
        c->r[15] = 0x758688;
        return;
    }
    const u32 mail = c->r[4];
    const bool sable = k == 0x1e && mem_r8(c, mail + 0x26f) == 3; /* lacy paper (0x2242 - the stationery's first, 0x223f:
                                                                     table 0x877770 by kind 0x29); Nintendo paper is 0x42 */
    c->r[0] = 0x88e7f8;
    c->r[6] = sable ? 38 : R32(c, 0x88e7f8 + 4 * k);
    c->r[15] = k == 0x1b ? 0x758584 : 0x75864c;
}

/* The entry of FUN_005d97a8, the branch handler every character's flow asks first (r0 = the IFlowRecept, r1 = the
   int the case index goes to, r2 = the node; returns 1 when answered): BRANCH ids 0xF8..0xFF go to c_flow_branch
   (the pattern roller at Mabel's, port_dpages.cpp); any other is stock. */
void FlowBranch(Ctx* c) {
    const u32 pc = c->r[15] - 4;
    if (!blob_loaded(c)) {
        c->r[15] = pc;
        return;
    }
    const u32 id = mem_r16(c, R32(c, c->r[2] + 4) + 0xa);
    if (id - 0xf8 > 7) {
        c->r[15] = pc;
        return;
    }
    static Mod* fn = ModOf("c_flow_branch");
    (*fn)(c);
    c->r[15] = c->r[14];
}

/* The entry of FUN_0048df04 (a model is about to be drawn: r2 = its node): the frame rate's c_mesh_node(node) first,
   everything kept, then the stock function (was the DRAWCAVE). */
void MeshNode(Ctx* c) {
    const u32 pc = c->r[15] - 4;
    if (blob_loaded(c)) {
        static Mod* fn = ModOf("c_mesh_node");
        Keep keep(c);
        c->r[0] = c->r[2];
        call_here(c, *fn, false);
        keep.back();
    }
    c->r[15] = pc;
}

/* The entry of FUN_005692b4 (a layout records its command list; r0 = the layout): the frame rate's c_rec_before(lyt),
   the stock function, then c_rec_after(lyt) (was the RECCAVE). The stock function is run by calling it again: that
   call passes this hook once (rec_inner). */
bool rec_inner = false;
void Rec(Ctx* c) {
    const u32 pc = c->r[15] - 4;
    if (rec_inner || !blob_loaded(c)) {
        rec_inner = false;
        c->r[15] = pc;
        return;
    }
    static Mod* before = ModOf("c_rec_before");
    static Mod* after = ModOf("c_rec_after");
    const u32 lyt = c->r[0], lr = c->r[14];
    Keep keep(c);
    call_here(c, *before, false);
    keep.back();
    rec_inner = true;
    c->r[14] = lr;
    rt_call(c, pc);
    const u32 r0 = c->r[0];
    c->r[0] = lyt;
    call_here(c, *after, false);
    c->r[0] = r0;
    c->r[14] = lr;
    c->r[15] = lr;
}

/* 0x5901e4 in the ground-pattern draw callback 0x5901dc: instead of its five instructions working out
   &table[obj->index] (r0 = the tile object, r1 = the field object), c_tile_tex(index, manager, tile) gives the word
   holding the texture's GPU address (our own table for the extra pages); on at 0x5901f8 with r0 = that word, r1 = the
   manager (was the TILECAVE). */
void TileTex(Ctx* c) {
    const u32 pc = c->r[15] - 4;
    if (!blob_loaded(c)) {
        c->r[15] = pc;
        return;
    }
    static Mod* fn = ModOf("c_tile_tex");
    const u32 tile = c->r[0], mgr = R32(c, c->r[1] + 0xc);
    c->r[0] = R8(c, tile + 0x11e);
    c->r[1] = mgr;
    c->r[2] = tile;
    call_here(c, *fn, false);
    c->r[1] = mgr;
    c->r[15] = 0x5901f8;
}

/* The entries of FUN_005c44a0, FUN_005c4f3c, FUN_005c4fd0 (a player's worn piece k = 0, 1, 2 and its design record;
   r0 = the player): c_worn_rec(player, k) in their place (was the WORNCAVE). */
void Worn(Ctx* c) {
    const u32 pc = c->r[15] - 4;
    if (!blob_loaded(c)) {
        c->r[15] = pc;
        return;
    }
    static Mod* fn = ModOf("c_worn_rec");
    c->r[1] = pc == 0x5c44a0 ? 0 : pc == 0x5c4f3c ? 1 : 2;
    (*fn)(c);
    c->r[15] = c->r[14];
}

/* 0x5a0548, the end of the ground-event validator FUN_005a0410 for the kinds that need an empty tile (pop {r4-r6,
   lr}; b FUN_002fcaf4; r0 = the tile's item, r4 = the event): c_event_empty(item, kind >> 2) answers the validator's
   caller instead (was start.S event_empty_stub). */
void EventEmpty(Ctx* c) {
    const u32 pc = c->r[15] - 4;
    if (!blob_loaded(c)) {
        c->r[15] = pc;
        return;
    }
    static Mod* fn = ModOf("c_event_empty");
    c->r[1] = R8(c, c->r[4] + 0xc) >> 2;
    const u32 sp = c->r[13];
    c->r[4] = R32(c, sp);
    c->r[5] = R32(c, sp + 4);
    c->r[6] = R32(c, sp + 8);
    c->r[14] = R32(c, sp + 12);
    c->r[13] = sp + 16;
    (*fn)(c);
    c->r[15] = c->r[14];
}

/* 0x3050e8 (b FUN_0053579c, the Item.bin loader stage): the mod starts here, once a game: blob_init (main.c's, native),
   then the stock branch. (This was the blob loader cave at 0x14df98, which read romfs:/Vins/debug.bin into 0xAF9000.) */
void ModStart(Ctx* c) {
    const u32 pc = c->r[15] - 4;
    if (!mod_ready) {
        Keep keep(c);
        Port::ArenaHost(); // (the mod's variables, at their starting values)
        mod_ready = true;
        static Mod* init = ModOf("blob_init");
        call_here(c, *init, false);
        keep.back();
        LOG_INFO(Core_ARM11, "native: glue: the mod started (native only: no blob)");
    }
    c->r[15] = pc;
}

// ---- helpers for the outdoor-furniture caves ----------------------------------------------------------------------
u16 R16(Ctx* c, u32 a) {
    return mem_r16(c, a);
}
void W16(Ctx* c, u32 a, u16 v) {
    mem_w16(c, a, v);
}
/// A call of one of the mod's functions by name (its address of its own: Symbol), with word arguments; r0.
u32 ModCall(Ctx* c, const char* name, std::initializer_list<u32> args) {
    return Call(c, Symbol(name), args);
}
/// flags as `cmp a, b` leaves them
void SetCmp(Ctx* c, u32 a, u32 b) {
    const u32 r = a - b;
    c->n = r >> 31;
    c->z = r == 0;
    c->c = a >= b;
    c->v = ((a ^ b) & (a ^ r)) >> 31;
}
/// An item id (PLACED_MARK ignored) that can stand in a room: furniture, pictures, gyroids, fossils, ... (the game's
/// own test FUN_0030b654 on an Item {id, flags 0}) (was the ISFTR cave)
bool placeable(Ctx* c, u32 id) {
    const u32 sp = c->r[13];
    const u32 item = (sp - 8) & ~7u;
    c->r[13] = item;
    W32(c, item, id & 0x7fff);
    W32(c, item + 4, 0);
    const u32 r = Call(c, 0x30b654, {item});
    c->r[13] = sp;
    return r != 0;
}
constexpr u32 MAILBOX = 0x944e00; // +16 the frame counter (port_outdoor.cpp), +0x40 PLACE_MODE (port_layer1.cpp)

/* F. 0x68ffa8, bl FUN_0030b654 in BsFtrMgr's startup scan (r0 = the map's item): in a village room only items
   carrying PLACED_MARK that can stand in a room become furniture actors (no seashells, fruit, ...). */
void FtrFilter(Ctx* c) {
    const u32 item = c->r[0];
    if (village(c)) {
        const u32 id = R16(c, item);
        if (!(id & 0x8000) || !placeable(c, id)) {
            c->r[0] = 0;
            return;
        }
    }
    c->r[0] = Call(c, 0x30b654, {item});
}

/* H. The entry of AcFtr's matrix builder FUN_00750a48(actor, out): in a village room the rolling-world (drum) matrix
   from the actor's position (+0x554 / +0x564 / +0x574) and c_yaw(actor) (FUN_0052e294(out, pos, yaw)); elsewhere
   stock (indoors, the campground). r0-r3 as they came. */
void DrumMtx(Ctx* c) {
    const u32 pc = c->r[15] - 4;
    Keep keep(c);
    if (!village(c)) {
        keep.back();
        c->r[15] = pc;
        return;
    }
    const u32 actor = keep.r[0], out = keep.r[1], sp = c->r[13];
    const u32 pos = (sp - 16) & ~7u;
    c->r[13] = pos;
    W32(c, pos, R32(c, actor + 0x554));
    W32(c, pos + 4, R32(c, actor + 0x564));
    W32(c, pos + 8, R32(c, actor + 0x574));
    const u32 yaw = ModCall(c, "c_yaw", {actor});
    Call(c, 0x52e294, {out, pos, yaw});
    c->r[13] = sp;
    keep.back();
    c->r[15] = keep.lr;
}

/* I. 0x19bba8, add r4, r4, #1 in the pocket item menu builder FUN_0019b288 (r4 = option count, r6 = the item, r8 =
   the option just added, fp = buttons, sb / sl = its parameters, name buffer at sp+0x138): after Drop (0xF), offer
   "Place in room" (0x16, private command 0x7e) for furniture in a village room, alone, with a furniture manager,
   not wall-mounted. */
void PlaceOption(Ctx* c) {
    c->r[4] += 1;
    if (c->r[8] != 0xf || !village(c) || Call(c, 0x2fc900) || !R32(c, 0x94f310) || !placeable(c, R16(c, c->r[6])) ||
        Call(c, 0x303acc, {c->r[6]})) {
        return;
    }
    Call(c, 0x5e34c4, {c->r[11] + (c->r[4] << 5), c->r[13] + 0x138, 0x16, 0, c->r[9], 0x7e, c->r[10]});
    c->r[4] += 1;
}

/* J. 0x19e8b0, cmp r0, #0x2a in the selection handler (r0 = the command): 0x7e = put down (0) with PLACE_MODE set (the
   frame counter | 1, held 10 s: port_layer1.cpp); any other clears it. Then the replaced cmp and mov r5, r0. */
void PlaceSelect(Ctx* c) {
    u32 mode = 0;
    if (c->r[0] == 0x7e) {
        mode = R32(c, MAILBOX + 16) | 1;
        c->r[0] = 0;
    }
    W32(c, MAILBOX + 0x40, mode);
    c->r[1] = MAILBOX;
    c->r[2] = mode;
    SetCmp(c, c->r[0], 0x2a);
    c->r[5] = c->r[0];
    c->r[15] = 0x19e8b8;
}

/* M. 0x4e1098, 0x4e7220: bl FUN_005b4724 ("furniture may be rearranged here"): or a village room. */
void RearrangeGate(Ctx* c) {
    u32 r = Call(c, 0x5b4724, {c->r[0], c->r[1], c->r[2], c->r[3]});
    if (!r) {
        r = static_cast<u32>(village(c));
    }
    c->r[0] = r;
}

/* M / Q / S / T / X. bl room_flag(8, room) at the furniture handling's room tests: or a village room (FLAG8OR4). */
void Flag8or4(Ctx* c) {
    const u32 room = c->r[1];
    u32 r = Call(c, 0x2f74e0, {c->r[0], room});
    if (!r) {
        r = Call(c, 0x2f74e0, {0x20, room});
    }
    c->r[0] = r;
}

/* P. 0x764538, ands r0, r0, #1 (player+0x8c7 bit 0, "pressing against furniture", which stays 0 in town): or a
   village room. The caller tests the flags. */
void TouchGate(Ctx* c) {
    c->r[0] &= 1;
    if (!c->r[0]) {
        c->r[0] = static_cast<u32>(village(c));
    }
    c->n = c->r[0] >> 31;
    c->z = c->r[0] == 0;
}

/* R. 0x67bf10, ldrb r0, [r5, #1] at the start of the A handler's outdoor branch (FUN_0067bec0; r4 = player, r7):
   try the furniture grab (FUN_0066a554) first; grabbed: return 1 (add sp, #0x20; pop {r4-r8, pc}). */
void AGrab(Ctx* c) {
    if (Call(c, 0x66a554, {c->r[4], c->r[7]})) {
        const u32 sp = c->r[13] + 0x20;
        for (int i = 0; i < 5; i++) {
            c->r[4 + i] = R32(c, sp + 4 * i);
        }
        c->r[13] = sp + 24;
        c->r[0] = 1;
        c->r[15] = R32(c, sp + 20);
        return;
    }
    c->r[0] = R8(c, c->r[5] + 1);
}

/* V. The entries of isBuried (0x2fcb9c) / isWatered (0x2fd000) (r0 = the Item): furniture keeps its facing in item
   flag bits 14-15, which outdoors mean watered / buried: "no" for items with PLACED_MARK (isBuried "yes" to the
   town rating's count, Thumb caller lr 0x2fafed, so displayed furniture is not counted as dropped). */
void RotRead(Ctx* c) {
    const u32 pc = c->r[15] - 4;
    if (!(R16(c, c->r[0]) & 0x8000)) {
        c->r[15] = pc;
        return;
    }
    c->r[0] = pc == 0x2fcb9c && c->r[14] == 0x2fafed ? 1 : 0;
    c->r[15] = c->r[14];
}
/* V. The entries of set/clear watered (0x2fe3fc, 0x6bbbbc) and set/clear buried (0x2ff800, 0x6b9b5c): left alone for
   items with PLACED_MARK. */
void RotWrite(Ctx* c) {
    const u32 pc = c->r[15] - 4;
    c->r[15] = R16(c, c->r[0]) & 0x8000 ? c->r[14] : pc;
}

/* W. 0x59dbe4, bl room_flag(0x10000000, room) (the campground's "skip tiles with furniture") in the ground object
   builder FUN_0059dab8 (r5 = the map tile): also for marked items in a village room. */
void LeafSkip(Ctx* c) {
    u32 r = Call(c, 0x2f74e0, {c->r[0], c->r[1]});
    if (!r && village(c)) {
        r = R16(c, c->r[5]) & 0x8000;
    }
    c->r[0] = r;
}

/* Y. The entry of FUN_006b9924 (flags &= 0x3fff, only for items going to the Lost & Found): PLACED_MARK goes too.
   Then the replaced ldrh r1, [r0, #2]. */
void LostFound(Ctx* c) {
    const u32 item = c->r[0];
    W16(c, item, R16(c, item) & 0x7fff);
    c->r[1] = R16(c, item + 2);
}

/* Z. 0x5b4728 (push {r4-r6, lr}, FUN_005b4724 "rearrangeable room?"): yes for ModuleIndoor (a caller past the main
   program) in a village room, so it plays the "bump" sound when a push / pull / rotate is refused. */
void Bump(Ctx* c) {
    const u32 pc = c->r[15] - 4;
    if (c->r[14] >= 0x840000) {
        Keep keep(c);
        const int town = village(c);
        keep.back();
        if (town) {
            c->r[0] = 1;
            c->r[15] = c->r[14];
            return;
        }
    }
    c->r[15] = pc;
}

/* AA. 0x5705ac, bl FUN_00693410 ("the room has house lighting") before AcFtr's lamp fade: or a village room. */
void LampGate(Ctx* c) {
    u32 r = Call(c, 0x693410, {c->r[0], c->r[1], c->r[2], c->r[3]});
    if (!r) {
        r = static_cast<u32>(village(c));
    }
    c->r[0] = r;
}
/* AA. 0x57061c, bl FUN_006a98b0 before the room-light calls: those stay house-only (and FUN_00693410 says). */
void LampSet(Ctx* c) {
    u32 r = Call(c, 0x6a98b0, {c->r[0], c->r[1], c->r[2], c->r[3]});
    if (r) {
        r = Call(c, 0x693410, {r, c->r[1], c->r[2], c->r[3]});
    }
    c->r[0] = r;
}

// ---- AC. The title screen's "Change my look" events and character preview ----------------------------------------
/* Dialogue flows run event 7 through FUN_0029d960, which calls the talk recept's virtual +0x140 (blx r3 at 0x29da14,
   r1 = the node's first parameter). Parameter 0x70xx: Leif's flower potting (port_potting.cpp c_pot_event). The
   modified SYS_Start flow (tools/build_title.py) sends field << 8 | value: 1 face, 2 eye colour, 3 tan, 6 hair colour
   (that byte of the selected player's save block), 4 show the preview, 5 hide it, 7 / 8 next / previous face. The
   preview is the game's player look-alike NPC (AcNpcDemoDollPlayer, profile *0x887220) spawned under BsNpcMgr from the
   save block; it reads the look only when built, so every change respawns it. PV (game memory, rodata padding): +0 the
   doll, +4 its BsNpcMgr, +8 spawn argument {2, save*}, +0x10 position, +0x1c rotation, +0x22 its phase (1 spin in, 2
   spinning in, 3 spinning out). LOOK: the last look set, put back after "I'm ready" reloads the save (look_reapply). */
constexpr u32 PV = 0x944e60, LOOK = 0x944e84, NPC_MGR = 0x950148, DOLL_VT = 0x8f3b4c;
void LookAnim(Ctx* c, u32 model, u32 id, u32 loop, u32 flags, float blend) {
    c->s.f[0] = 0.0f;
    c->s.f[1] = 1.0f;
    c->s.f[2] = c->s.f[3] = c->s.f[4] = blend;
    Call(c, 0x1ce548, {model, id, loop, flags, 0});
}
float LookFrame(Ctx* c, u32 doll) {
    Call(c, 0x70acac, {doll + 0xb24, 0});
    return c->s.f[0];
}
/// appear / vanish like the player's clothes change: animation 0x16 (menu_change1), a smoke puff, its sound
void LookSpin(Ctx* c, u32 doll) {
    const u32 model = doll + 0xb24;
    LookAnim(c, model, 0x16, 0, 0xf, 0.0f);
    const u32 sp = c->r[13];
    const u32 mtx = (sp - 0x38) & ~7u;
    c->r[13] = mtx;
    if (Call(c, 0x70ab44, {model, mtx, R32(c, model + 0xa0), 0})) {
        Call(c, 0x20758c, {6, mtx, 0});
    }
    Call(c, 0x1c0c54, {doll + 0x9b4, 0x1000530});
    c->r[13] = sp;
}
void LookForget(Ctx* c) { // the doll deleted, if it is still ours under the live manager
    const u32 mgr = R32(c, NPC_MGR), doll = R32(c, PV), its = R32(c, PV + 4);
    W32(c, PV, 0);
    if (doll && its == mgr && R32(c, doll) == DOLL_VT) {
        Call(c, 0x5204b0, {doll});
    }
}
u32 LookHideStep(Ctx* c) { // 1: gone; 2: still spinning out, run the event again next frame
    const u32 doll = R32(c, PV);
    if (doll && R32(c, PV + 4) == R32(c, NPC_MGR) && R32(c, doll) == DOLL_VT) {
        const u8 phase = R8(c, PV + 0x22);
        if (phase == 3) {
            if (LookFrame(c, doll) < 9.0f) { // (where the real clothes change swaps the outfit, under the smoke)
                return 2;
            }
        } else if (phase != 1) {
            LookSpin(c, doll);
            W8(c, PV + 0x22, 3);
            return 2;
        }
    }
    LookForget(c);
    W8(c, PV + 0x22, 0);
    return 1;
}
u32 LookEvent(Ctx* c, u32 param) {
    const u32 field = param >> 8;
    if (field == 5) {
        return LookHideStep(c);
    }
    if (field != 4) {
        const u32 block = Call(c, 0x2fb94c); // the selected player's save block
        if (!block) {
            return 1;
        }
        u32 off, v;
        if (field >= 7) { // next / previous face, 12 of them, wrapping
            off = 6;
            v = R8(c, block + 6) + (field == 7 ? 1 : static_cast<u32>(-1));
            if (v == 12) {
                v = 0;
            }
            if (static_cast<s32>(v) < 0) {
                v = 11;
            }
        } else {
            off = (field == 6 ? 0 : field) + 5; // hair colour +5, face +6, eye colour +7, tan +8
            v = param & 0xff;
        }
        W8(c, block + off, static_cast<u8>(v));
        W32(c, LOOK, block); // starting the game re-reads the save file over it: remembered
        W32(c, LOOK + 4, R32(c, block + 4));
        W8(c, LOOK + 8, R8(c, block + 8));
        if (!R32(c, PV)) {
            return 1; // no preview showing
        }
    }
    LookForget(c); // show (again)
    const u32 mgr = R32(c, NPC_MGR);
    if (!mgr) {
        return 1;
    }
    const u32 block = Call(c, 0x2fb94c);
    if (!block) {
        return 1;
    }
    W32(c, PV + 8, 2);
    W32(c, PV + 0xc, block);
    WF(c, PV + 0x10, 300.0f);
    WF(c, PV + 0x14, 0.0f);
    WF(c, PV + 0x18, 448.0f);
    W32(c, PV + 0x1c, 0);
    W16(c, PV + 0x20, 0);
    const u32 doll = Call(c, 0x57b9dc, {R16(c, 0x887220), mgr, PV + 8, PV + 0x10, PV + 0x1c});
    W32(c, PV, doll);
    W32(c, PV + 4, mgr);
    W8(c, PV + 0x22, 1); // spin in as soon as it is alive
    return 1;
}
/* 0x29da14, blx r3 (the talk recept's event 7): the potting events, the look events, else stock. */
void Event7(Ctx* c) {
    const u32 pc = c->r[15] - 4, param = c->r[1];
    if ((param >> 8) == 0x70 && mod_ready) {
        static Mod* pot = ModOf("c_pot_event");
        call_here(c, *pot, false);
        return;
    }
    if (param < 0x100 || (param >> 8) == 0x70) {
        c->r[15] = pc;
        return;
    }
    c->r[0] = LookEvent(c, param);
}
/* AcNpcDemoDollPlayer's execute (its vtable word 0x8f3b70, stock 0x2c4c38): the stock one, then our preview doll's
   spin in / back to its idle animation (23.0: where the clothes change's pose ends; a 14-frame blend). */
void DollTick(Ctx* c) {
    const u32 doll = c->r[0], lr = c->r[14];
    Call(c, 0x2c4c38, {doll, c->r[1], c->r[2], c->r[3]});
    if (R32(c, PV) == doll) {
        const u8 phase = R8(c, PV + 0x22);
        if (phase == 1) {
            LookSpin(c, doll);
            W8(c, PV + 0x22, 2);
        } else if (phase == 2 && LookFrame(c, doll) >= 23.0f) {
            LookAnim(c, doll + 0xb24, R16(c, doll + 0x830), 1, 0, 14.0f);
            W8(c, PV + 0x22, 0);
        }
    }
    c->r[0] = 2;
    c->r[15] = lr;
}
/* 0x526520, mov r0, #1 at the end of "I'm ready"'s post-load callback FUN_005264e0: the remembered look back into the
   same (still selected) player block, so the stock write stores it. One-shot. */
void LookReapply(Ctx* c) {
    const u32 block = R32(c, LOOK);
    W32(c, LOOK, 0);
    if (block && block == R32(c, 0xaaf14c)) {
        W32(c, block + 4, R32(c, LOOK + 4));
        W8(c, block + 8, R8(c, LOOK + 8));
    }
    c->r[0] = 1;
}

// ---- AD. The debug item giver: the storage screen lists every item ------------------------------------------------
/* The tab bar's bottom-left tab opens the storage screen (menu 0x89; port_main.cpp c_tab_req sets DBG); its data
   source (ChangeStockWarehouse's vtable 0x8f4728) then serves four tabs of item categories: taking an item leaves it
   in the list, items dropped onto the list are discarded. DBG: +0 the flag, +4 ten scratch Items. */
constexpr u32 DBG = 0x944e90, DBG_PAGES = 180, MENU_FLAGS = 0x94fd58;
const u8 dbg_tab0[] = {0xfe, 0x05, 0xff}; // 0xfe: the custom furniture found at boot (custom_id_at)
const u8 dbg_tab1[] = {0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x19, 0x03, 0x04, 0xff};
const u8 dbg_tab2[] = {0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x2b, 0x2c, 0x2d, 0x33, 0x34, 0x35,
                       0x36, 0x37, 0x38, 0x39, 0x3a, 0x3b, 0x3c, 0x3d, 0x3e, 0x3f, 0x40, 0xff};
const u8 dbg_tab3[] = {0x01, 0x02, 0x0e, 0x0f, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x1a, 0x1b, 0x1c,
                       0x1d, 0x1e, 0x1f, 0x20, 0x21, 0x22, 0x23, 0x2e, 0x2f, 0x30, 0x31, 0x32, 0x41, 0x42, 0x43, 0x44,
                       0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x4b, 0x4c, 0x4d, 0x4e, 0x4f, 0x50, 0x51, 0x52, 0x53, 0x54,
                       0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x5b, 0x5c, 0x5d, 0x5e, 0x5f, 0x60, 0x61, 0x62, 0xff};
const u8* const dbg_tabs[] = {dbg_tab0, dbg_tab1, dbg_tab2, dbg_tab3};
/// the stock method at `stock` with the guest's registers as they are, back to the caller
void Forward(Ctx* c, u32 stock) {
    const u32 lr = c->r[14];
    rt_call(c, stock);
    c->r[14] = lr;
    c->r[15] = lr;
}
void DbgPages(Ctx* c) { // vins_dbg_pages (port_main.cpp c_grid_pages' stock way): the page count
    if (!R8(c, DBG)) {
        Forward(c, 0x31ccd0);
        return;
    }
    const u32 cab = c->r[0], lr = c->r[14];
    Call(c, 0x31ccd0, {cab, c->r[1], c->r[2], c->r[3]});
    W32(c, cab + 0x1870, DBG_PAGES);
    c->r[15] = lr;
}
void DbgGet(Ctx* c) { // vins_dbg_get (c_grid_get's stock way): the item at a slot of the page shown
    if (!R8(c, DBG)) {
        Forward(c, 0x723c68);
        return;
    }
    const u32 cab = c->r[0], lr = c->r[14];
    const u32 slot = Call(c, R32(c, R32(c, cab) + 0x28), {cab, c->r[1]});
    const u32 tab = R32(c, cab + 0x185c);
    s32 k = static_cast<s32>((R32(c, cab + 0x1860 + 4 * tab) - 1) * 10 + slot);
    u32 id = 0x7ffe; // empty unless found
    for (const u8* cat = dbg_tabs[tab & 3]; *cat != 0xff; cat++) {
        if (*cat == 0xfe) {
            const s32 r = static_cast<s32>(ModCall(c, "custom_id_at", {static_cast<u32>(k)}));
            if (r > 0) {
                id = static_cast<u32>(r);
                break;
            }
            k += r; // past the pieces (-r of them)
            continue;
        }
        const u32 rec = Call(c, 0x5359fc, {*cat}); // the category: +0 first id, +4 count
        const s32 count = static_cast<s32>(R32(c, rec + 4));
        if (k >= count) {
            k -= count;
            continue;
        }
        id = R16(c, rec) + static_cast<u32>(k);
        break;
    }
    const u32 at = DBG + 4 + 4 * slot;
    W32(c, at, id & 0xffff);
    c->r[0] = at;
    c->r[15] = lr;
}
void DbgSet(Ctx* c) { // vins_dbg_set (vtable 0x8f4744): writes into the list are discarded
    if (!R8(c, DBG)) {
        Forward(c, 0x31cc54);
        return;
    }
    c->r[15] = c->r[14];
}
void DbgEmpty(Ctx* c) { // vins_dbg_empty (vtable 0x8f474c): no free slot in the list
    if (!R8(c, DBG)) {
        Forward(c, 0x31c9c4);
        return;
    }
    c->r[0] = 0xffffffff;
    c->r[15] = c->r[14];
}
/* vins_chest_close (BsMenuChest's destroy, vtable word 0x8eb8bc): the stock one; the debug list goes off and the tab
   bar is told the menu is gone (MENU_FLAGS bits 8 and 0x10, which c_tab_req set for it). */
void ChestClose(Ctx* c) {
    const u32 lr = c->r[14];
    rt_call(c, 0x1c3c90);
    if (R8(c, DBG)) {
        W8(c, DBG, 0);
        W32(c, MENU_FLAGS, R32(c, MENU_FLAGS) & ~0x18u);
    }
    c->r[14] = lr;
    c->r[15] = lr;
}
/* 0x6d2ff4, mov r1, #0 (the stock storage button): not the debug list. */
void DbgClear(Ctx* c) {
    W8(c, DBG, 0);
    c->r[1] = 0;
}

/* AN. 0x1953dc, orr r1, r1, r3: the paint (u16 at editor +0x9e6) set from the palette every frame; the transparent
   swatch overrides it (edit_paint, port_dpages.cpp). */
void Paint(Ctx* c) {
    c->r[1] |= c->r[3];
    static const u32 paint = Symbol("edit_paint");
    const u32 p = paint ? R32(c, paint) : 0;
    if (p) {
        c->r[1] = p;
    }
}

/* D4. The entry of the GL driver's "end of VRAM area" getter FUN_00121824 (A 0x1f2fffff, B 0x1f5fffff): B ends at
   0x1fefffff when the kernel config page (0x1FF80080) announces our emulator's 15 MB of VRAM (azaharplus memory.h);
   the two "is it VRAM" range tests take the larger range (recomp/patches.txt). */
void VramEnd(Ctx* c) {
    const u32 area = c->r[0];
    c->r[0] = area == 0x20000 ? 0x1f2fffff
              : area == 0x30000 ? 0x1f5fffff + (R32(c, 0x1FF80080) == 0xF00000 ? 0x900000 : 0)
                                : 0;
    c->r[15] = c->r[14];
}

/* Animated furniture outdoors (the user 2026-11-20: placing a "lab bench" in town crashed). Two furniture classes
   (the lab bench's, vtable 0x8f81f0 slot 44 FUN_006310d8, and FUN_0018cb0c's) build their animation players only in
   rooms FUN_007516a4 allows (none of the room flags 0x20 / 0x200 / 0x40000000; the town has one), but their per-frame
   code plays them whenever the piece is not in mode 2 / 3: a piece shown in town ran FUN_00572a20 on an unbuilt
   skeletal player (actor +0x2c8: +0x14 its model, +0xc a heap holder) and called through a null heap. At those calls
   (0x630ef0, 0x631044, 0x18ca28; r0 = the actor): in a room where they build nothing, the call is skipped (the piece
   just doesn't animate there); everywhere else it runs as before. */
void FtrAnimGuard(Ctx* c) {
    u32 r[4];
    const u32 r12 = c->r[12];
    std::memcpy(r, c->r, sizeof r);
    auto s = c->s;
    const u32 allowed = Call(c, 0x7516a4, {r[0]});
    std::memcpy(c->r, r, sizeof r); /* the call's own arguments back (and s0, its float) */
    c->r[12] = r12;
    c->s = s;
    if (allowed) {
        c->r[15] -= 4; /* the call runs */
        return;
    } /* (else: on to the next instruction, the call skipped) */
    static bool told = false;
    if (!told) {
        told = true;
        LOG_INFO(Core_ARM11, "native: glue: animated furniture (item {:#x}) here: no animation in this room, not played",
                 r[0] ? R32(c, r[0] + 0x5e4) & 0x7fff : 0u);
    }
}

/* AJ. Body paint: the skin byte (player block +8: 0-15 a tone, paint << 4 for paints 1-4) to a level: the entry of
   FUN_00712c48 (r0 = the block - 4): tones 0-7 as the game, paints levels 8-11. */
void SkinLevel(Ctx* c) {
    const u32 b = R8(c, c->r[0] + 4);
    c->r[0] = (b < 0x10 ? b >> 1 : (b >> 4) + 7) & 0xf;
    c->r[15] = c->r[14];
}
/* AJ. The entry of FUN_0020ce2c(rgb out, level): the colour of a level: the game's table of 8 (0xad55ea), our four
   paints (white FDFCF8, green B7CF95, blue 90CFF8, violet B9A5FE) for levels 8-11. */
void SkinRgb(Ctx* c) {
    static const u8 paints[4][3] = {{0xfd, 0xfc, 0xf8}, {0xb7, 0xcf, 0x95}, {0x90, 0xcf, 0xf8}, {0xb9, 0xa5, 0xfe}};
    const u32 out = c->r[0], level = c->r[1];
    for (u32 i = 0; i < 3; i++) {
        const u8 v = level < 8 ? R8(c, 0xad55ea + level * 3 + i) : level < 12 ? paints[level - 8][i] : 0;
        W8(c, out + i, v);
    }
    c->r[15] = c->r[14];
}

// ---- walk-through-walls: the player's movement FUN_0064f610 with its collision off --------------------------------
/* move_noclip(actor, mode) (port_main.cpp, the debug menu's noclip / the kiss's ghost): the stock movement with eight
   of its instructions switched while it runs (was a copy of the function in the blob, tools/build_blob.py
   NOCLIP_PATCH): four conditional branches past the wall checks taken always, two more, and two stores of the
   pushed-back position dropped. */
bool noclip_on = false;
void Noclip(Ctx* c) {
    const u32 pc = c->r[15] - 4;
    if (!noclip_on) {
        c->r[15] = pc;
        return;
    }
    switch (pc) {
    case 0x64f924: c->r[15] = 0x64fb7c; break;
    case 0x64f93c: c->r[15] = 0x64fa8c; break;
    case 0x64faa0: c->r[15] = 0x64faac; break;
    case 0x64fb18: c->r[15] = 0x64fb70; break;
    case 0x64fbe8: c->r[15] = 0x64fc88; break;
    case 0x64fc14: c->r[15] = 0x64fdb0; break;
    default: break; // 0x64fbcc, 0x64fbe4: the stores left out
    }
}
void MoveNoclip(Ctx* c) {
    const u32 lr = c->r[14];
    const bool was = noclip_on;
    noclip_on = true;
    rt_call(c, 0x64f610);
    noclip_on = was;
    c->r[14] = lr;
    c->r[15] = lr;
}

/* The mod's orig_*: the hooked function's stock code (its native "b:" hook passes once). */
struct Orig {
    const char* name;
    u32 entry;
};
const Orig origs[] = {
    {"orig_npc_branch", 0x6331b8}, {"orig_npc_talkflow", 0x634e58}, {"orig_npc_talk", 0x578054},
    {"orig_talk_req", 0x52c1a0},   {"orig_flowname", 0x2371cc},     {"orig_npc_req1", 0x52c8c4},
    {"orig_npc_req2", 0x52ca50},   {"orig_npc_req3", 0x52cacc},     {"orig_npc_req4", 0x52cbe0},
    {"orig_check_req", 0x52c4d8},  {"orig_pick", 0x2fea2c},         {"orig_multipick", 0x3004c4},
    {"orig_cat_list", 0x1b0070},   {"orig_save_commit", 0x1b9400},  {"orig_save_load", 0x1b96a0},
    {"orig_gift_src", 0x5baa00},   {"orig_mail_present", 0x166730}, {"orig_sell_price", 0x7696b4},
    {"orig_can_move", 0x576280},   {"orig_room_go", 0x5b5b78},      {"orig_save_stage", 0x5ca688},
    {"orig_kind_conv", 0x6b9858},  {"orig_wall_back", 0x6b9798},
};
template <int K>
void OrigFn(Ctx* c) {
    const u32 lr = c->r[14];
    stock_once = origs[K].entry;
    rt_call(c, origs[K].entry);
    c->r[14] = lr;
    c->r[15] = lr;
}
template <int... K>
constexpr std::array<Fn, sizeof...(K)> OrigTable(std::integer_sequence<int, K...>) {
    return {&OrigFn<K>...};
}
const auto orig_fns = OrigTable(std::make_integer_sequence<int, std::size(origs)>{});

const std::unordered_map<std::string, Fn>& customs() {
    static const std::unordered_map<std::string, Fn> m = {
        {"tab_pressed", TabPressed}, {"cat_gate", CatGate},       {"cat_bits", CatBits},   {"place_gate", PlaceGate},
        {"onoff4", OnOff4},          {"onoff5", OnOff5},          {"drop_empty", DropEmpty}, {"cave_sw", CaveSwitch},
        {"stone_commit", StoneCommit}, {"replace", Replace},      {"chest", Chest},        {"l1get", L1Get},
        {"l1set", L1Set},            {"l1clr", L1Clr},            {"l1reset", L1Reset},
        {"dsn_decide", DsnDecide},   {"tile_flags", TileFlags},   {"flow_event", FlowEvent},
        {"flow_branch", FlowBranch}, {"mail_kind", MailKind},
        {"mesh_node", MeshNode},     {"rec", Rec},                {"tile_tex", TileTex},   {"worn", Worn},
        {"event_empty", EventEmpty}, {"mod_start", ModStart},
        {"ftr_filter", FtrFilter},   {"drum_mtx", DrumMtx},       {"place_option", PlaceOption},
        {"place_select", PlaceSelect}, {"rearrange_gate", RearrangeGate}, {"flag8or4", Flag8or4},
        {"touch_gate", TouchGate},   {"a_grab", AGrab},           {"rot_read", RotRead},   {"rot_write", RotWrite},
        {"leaf_skip", LeafSkip},     {"lost_found", LostFound},   {"bump", Bump},          {"lamp_gate", LampGate},
        {"lamp_set", LampSet},       {"event7", Event7},          {"look_reapply", LookReapply},
        {"dbg_clear", DbgClear},     {"paint", Paint},            {"vram_end", VramEnd},   {"skin_level", SkinLevel},
        {"skin_rgb", SkinRgb},       {"noclip", Noclip},          {"ftr_anim_guard", FtrAnimGuard},
    };
    return m;
}

} // namespace

void GlueWords(Ctx* c) {
    u32 set = 0;
    for (u32 i = 0; i < WordCount(); i++) {
        const u32 at = WordAddr(i), fn = Symbol(WordName(i)), now = R32(c, at);
        if (!fn || now != WordStock(i)) {
            LOG_ERROR(Core_ARM11, "native: glue: word at {:#x} for '{}' left alone (the mod's {:#x}, the word {:#x} not {:#x})",
                      at, WordName(i), fn, now, WordStock(i));
            continue;
        }
        W32(c, at, fn);
        set++;
    }
    LOG_INFO(Core_ARM11, "native: glue: {} of {} vtable words point at the mod now", set, WordCount());
}

void ResetGlue() {
    mod_ready = false; // a new game: the mod starts again at its Item.bin load
    stock_once = 0;
    noclip_on = false;
}

bool InstallGlue() {
    u32 generic = 0, own = 0;
    bool ok = AtCount() > 0;
    // the mod's functions with no C original (hooks.txt names, glue.cpp code)
    for (u32 k = 0; k < std::size(origs); k++) {
        ok &= Hook(origs[k].name, orig_fns[k]);
    }
    ok &= Hook("move_noclip", MoveNoclip);
    ok &= Hook("vins_dbg_pages", DbgPages);
    ok &= Hook("vins_dbg_get", DbgGet);
    ok &= Hook("vins_dbg_set", DbgSet);
    ok &= Hook("vins_dbg_empty", DbgEmpty);
    ok &= Hook("vins_chest_close", ChestClose);
    ok &= Hook("vins_doll_tick", DollTick);
    for (u32 i = 0; i < AtCount(); i++) {
        const std::string name = AtName(i);
        const auto colon = name.find(':');
        if (colon != std::string::npos) {
            const std::string kind = name.substr(0, colon), fn = name.substr(colon + 1);
            static const std::unordered_map<std::string, Kind> kinds = {
                {"bl", Kind::Bl}, {"blt", Kind::BlThumb}, {"blne", Kind::BlNe}, {"bleq", Kind::BlEq},
                {"b", Kind::B},   {"pre", Kind::Pre},     {"or", Kind::Or},     {"note", Kind::Note}};
            const auto kit = kinds.find(kind);
            const Kind k = kit != kinds.end() ? kit->second : Kind::B;
            if (kit == kinds.end()) {
                LOG_ERROR(Core_ARM11, "native: glue: unknown kind in hooks.txt \"{}\"", name);
                ok = false;
                continue;
            }
            if (!SlotOf(fn.c_str())) {
                LOG_ERROR(Core_ARM11, "native: glue: the mod has no replaceable '{}' (hooks.txt \"{}\")", fn, name);
                ok = false;
                continue;
            }
            sites[AtAddr(i)] = Site{k, ModOf(fn)};
            HookAtIndex(i, Generic);
            generic++;
            continue;
        }
        const auto it = customs().find(name);
        const Fn fn = it != customs().end() ? it->second : FtrLimitHandler(name.c_str()); // (ftr_limit.cpp)
        if (!fn) {
            LOG_ERROR(Core_ARM11, "native: glue: no handler for hooks.txt \"at {:#x} {}\"", AtAddr(i), name);
            ok = false;
            continue;
        }
        HookAtIndex(i, fn);
        own++;
    }
    LOG_INFO(Core_ARM11, "native: glue: {} hooks into the game ({} plain calls / entries, {} stubs)", generic + own,
             generic, own);
    return ok;
}

void InstallFtrLimitOnly() {
    u32 n = 0;
    for (u32 i = 0; i < AtCount(); i++) {
        const std::string name = AtName(i);
        if (name.find(':') != std::string::npos) {
            continue;
        }
        if (const Fn fn = FtrLimitHandler(name.c_str())) {
            HookAtIndex(i, fn);
            n++;
        }
    }
    LOG_INFO(Core_ARM11, "native: glue: only the {} furniture-limit handlers (the plain patches need them)", n);
}

} // namespace Native
