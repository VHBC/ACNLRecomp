// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// The mod's pattern pages (blob/dpages.c): a design item of page p > 0 carries owner p + 3 (bits 4-7 of its flags), and
// FUN_00769d2c (item -> its design record, hooked by the mod: c_design_rec) finds a page's design in that page's copy,
// and page 0's in dhome while another page is in. Three places in the game bypass that, so a worn design of another
// page came back as the same slot of page 1 (or of whatever page was in). These are native: the mod has no code cave
// space left for them, so stock AzaharPlus still has the bug.
//
// 1. Items change hands through FUN_0076aff4(dst, src, owner), whose FUN_00304f30(dst, 0, owner, slot) writes a design's
//    owner as the player: FUN_00304f30 keeps a page owner the item already had for the same slot. A new item never
//    has one (FUN_002fcbb0, which gives an item its id, clears the flags).
// 2. A design item's textures (FUN_0053625c, FUN_00536aa0) take a player's design (type 0) straight from the current
//    player's records by slot and ask FUN_00769d2c only for other types. FUN_0076bab4, the type, is asked only there.
// 3. A worn piece's model (vtable 0x8ef6ac, FUN_002732d8(part, piece, which); piece = {item, records, record}) takes
//    records + slot when no record is given. It is given the item's record from FUN_00769d2c: right, and stable when
//    pages change (a page's copy, not the records the pages are swapped through).

#include "core/arm/recomp/native/native.h"

namespace Native {

namespace {

constexpr u32 ITEM_FLAGS = 2;       // u16: slot bits 0-3, owner 4-7, type 8-11
constexpr u32 FIRST_PAGE_OWNER = 4; // the second page is owner 4, the thirteenth 15
constexpr u32 FN_DESIGN_RECORD = 0x769d2c;

u32 sym_dpage;
Fn design_item_orig, item_type_orig, part_orig;

u32 Owner(u16 flags) {
    return (flags >> 4) & 0xf;
}
u32 Type(u16 flags) {
    return (flags >> 8) & 0xf;
}
bool AnotherPageIn(Ctx* c) {
    return sym_dpage && R32(c, sym_dpage) != 0;
}

void DesignItem(Ctx* c) { // FUN_00304f30(item, type, owner, slot) -> 1: written
    const u32 item = c->r[0], type = c->r[1], owner = c->r[2], slot = c->r[3];
    const u16 before = mem_r16(c, item + ITEM_FLAGS);
    design_item_orig(c);
    if (c->r[0] && type == 0 && owner < FIRST_PAGE_OWNER && Type(before) == 0 && Owner(before) >= FIRST_PAGE_OWNER &&
        (before & 0xf) == slot) {
        const u16 now = mem_r16(c, item + ITEM_FLAGS);
        mem_w16(c, item + ITEM_FLAGS, static_cast<u16>((now & ~0xf0u) | (Owner(before) << 4)));
    }
}

void ItemType(Ctx* c) { // FUN_0076bab4(item) -> (flags & 0xfff) >> 8
    const u16 flags = mem_r16(c, c->r[0] + ITEM_FLAGS);
    if (Type(flags) == 0 && (Owner(flags) >= FIRST_PAGE_OWNER || AnotherPageIn(c))) {
        c->r[0] = 0x10; // not 0: its two callers only ask whether it is 0
        Return(c);
        return;
    }
    item_type_orig(c);
}

void PartSetup(Ctx* c) { // FUN_002732d8(part, piece, which)
    const u32 piece = c->r[1];
    const u16 flags = piece ? mem_r16(c, piece + ITEM_FLAGS) : 0;
    if (!piece || Type(flags) != 0 || R32(c, piece + 8) != 0 ||
        !(Owner(flags) >= FIRST_PAGE_OWNER || AnotherPageIn(c))) {
        part_orig(c);
        return;
    }
    const u32 args[3] = {c->r[0], c->r[1], c->r[2]};
    const u32 rec = Call(c, FN_DESIGN_RECORD, {piece});
    c->r[0] = args[0];
    c->r[1] = args[1];
    c->r[2] = args[2];
    if (rec) {
        W32(c, piece + 8, rec);
    }
    part_orig(c);
    if (rec) {
        W32(c, piece + 8, 0);
    }
}

// ---- Furniture with a design as its fabric (Cyrus). A remade piece keeps its fabric in the low 10 bits of its flags:
// 1-7 its own fabrics, 8-0x2bc a top (item kind 6), 0x2bd-0x3cf a second kind of clothes (kind 7), and 0x3d0-0x3ff a
// design: player * 10 + slot for 0-39, the Able Sisters' eight after that (FUN_0076bb34 = which of the four,
// FUN_0076c1a4 = the number in it, FUN_006ba294 = a fabric item -> its code). No room for a page there: a design of
// another page (owner 4-15) came out as an Able Sisters design, a code past the ten bits (so a wrong body colour too)
// or none at all: the user's report 2026-11-11.
// The clothes of kind 7 are 107, so 0x328-0x3cf are never used: pages 2-13 get 0x328 + (page - 1) * 10 + slot there.
//
// Writing: FUN_006ba294 gives a page design its code, and FUN_006bb3bc (furniture <- fabric item; the remake calls it
// from a module) reads a design made with the player as owner while another page is in as that page's: the picker
// shows the page in.
// The pocket refresh FUN_004e8868 (when a save is loaded, and from FUN_005cd31c) gives every piece in the pockets
// with a player's design the current player's design of the same slot again (FUN_00304ef0, then FUN_006bb3bc): it
// wrote a page piece back as a first-page one at the next load (found 2026-11-11 with the 19:26 save in the test
// copy: 0x32a -> 0x3d2 at 28 s), and would turn a first-page piece into the page in's. There a page piece is left
// as it is, and a first-page piece gets the plain player as owner.
// Reading: FUN_0076bb34 calls the range a design (8). FUN_0076c1a4 then gives a number past 0x30, which is what keeps
// FUN_0076aff4 (an item changing hands) from writing the code again as the new owner's. The two readers that need the
// design get it here: FUN_0076c030 (fabric -> design item) and FUN_0076c288 (fabric -> player, slot), whose callers
// FUN_004e281c / FUN_004e2e54 (the fabric's texture) then make a design item of the player's and hand it to
// FUN_00537058 / FUN_005364c8: there the item gets the page as owner, so its record comes from FUN_00769d2c (the
// mod's c_design_rec: that page's copy) like every other page design.

constexpr u32 ITEM_ID = 0;
constexpr u16 DESIGN_ITEM = 0x33a7;
constexpr u32 PAGE_FABRIC = 0x328, PAGE_FABRICS = 12 * 10;
constexpr u32 FN_REMAKEABLE = 0x7684a4;
constexpr u32 FABRIC_TEX_LO = 0x4e281c, FABRIC_TEX_HI = 0x4e332c; // FUN_004e281c and FUN_004e2e54
constexpr u32 FN_CURRENT_PLAYER = 0x2ff8b0; // (4) -> the index of the player being played
constexpr u32 POCKET_REFRESH = 0x4e893c;     // FUN_004e8868's call of FUN_006bb3bc (its return address)

Fn fabric_kind_orig, fabric_design_orig, fabric_item_orig, fabric_code_orig, set_fabric_orig, tex_a_orig, tex_b_orig;
u32 pending; // a page design's flags (owner << 4 | slot) from FUN_0076c288, for the texture call that follows

bool IsDesign(Ctx* c, u32 item) {
    return item && (mem_r16(c, item + ITEM_ID) & 0x7fff) == DESIGN_ITEM;
}

// A furniture item's page design as design item flags (owner << 4 | slot); 0: its fabric is something else
u32 PageFabric(Ctx* c, u32 item) {
    const u32 code = mem_r16(c, item + ITEM_FLAGS) & 0x3ff;
    if (code < PAGE_FABRIC || code >= PAGE_FABRIC + PAGE_FABRICS || !Call(c, FN_REMAKEABLE, {item})) {
        return 0;
    }
    const u32 n = code - PAGE_FABRIC;
    return ((n / 10 + FIRST_PAGE_OWNER) << 4) | (n % 10);
}

void FabricKind(Ctx* c) { // FUN_0076bb34(item) -> 0, 1, 2, 4, 8
    const u32 item = c->r[0];
    fabric_kind_orig(c);
    if (c->r[0] == 4) {
        const u32 code = mem_r16(c, item + ITEM_FLAGS) & 0x3ff;
        if (code >= PAGE_FABRIC && code < PAGE_FABRIC + PAGE_FABRICS) {
            c->r[0] = 8;
        }
    }
}

void FabricDesign(Ctx* c) { // FUN_0076c288(item, u8* player's, u32* player, u32* slot) -> 1: a design
    const u32 args[4] = {c->r[0], c->r[1], c->r[2], c->r[3]};
    pending = 0;
    const u32 design = PageFabric(c, args[0]);
    if (!design) {
        for (int k = 0; k < 4; k++) {
            c->r[k] = args[k];
        }
        fabric_design_orig(c);
        return;
    }
    W8(c, args[1], 1);
    W32(c, args[2], 0);
    W32(c, args[3], design & 0xf);
    pending = design;
    c->r[0] = 1;
    Return(c);
}

void FabricItem(Ctx* c) { // FUN_0076c030(item* out, furniture item)
    const u32 out = c->r[0], item = c->r[1];
    const u32 design = PageFabric(c, item);
    if (!design) {
        c->r[0] = out;
        c->r[1] = item;
        fabric_item_orig(c);
        return;
    }
    mem_w16(c, out + ITEM_ID, DESIGN_ITEM);
    mem_w16(c, out + ITEM_FLAGS, static_cast<u16>(design));
    Return(c);
}

void FabricCode(Ctx* c) { // FUN_006ba294(fabric item) -> its code, -1: none
    const u32 item = c->r[0];
    if (IsDesign(c, item)) {
        const u16 flags = mem_r16(c, item + ITEM_FLAGS);
        const u32 owner = Owner(flags), slot = flags & 0xf;
        if (Type(flags) == 0 && owner >= FIRST_PAGE_OWNER && slot < 10) {
            c->r[0] = PAGE_FABRIC + (owner - FIRST_PAGE_OWNER) * 10 + slot;
            Return(c);
            return;
        }
    }
    fabric_code_orig(c);
}

void SetFabric(Ctx* c) { // FUN_006bb3bc(furniture item, fabric item) -> 1: set
    const u32 furniture = c->r[0], design = c->r[1];
    const u16 flags = IsDesign(c, design) ? mem_r16(c, design + ITEM_FLAGS) : 0;
    const bool players = IsDesign(c, design) && Type(flags) == 0 && (flags & 0xf) < 10;
    if (c->r[14] == POCKET_REFRESH) {
        // The pocket refresh: a piece of another page keeps its page, and a piece of the first page stays one, whatever
        // page is in (the mod's c_local_design made the design item with the page in as its owner).
        if (PageFabric(c, furniture)) {
            c->r[0] = 1;
            Return(c);
            return;
        }
        const u32 player = Call(c, FN_CURRENT_PLAYER, {4});
        if (players) {
            mem_w16(c, design + ITEM_FLAGS, static_cast<u16>((flags & ~0xf0u) | ((player < FIRST_PAGE_OWNER ? player : 0) << 4)));
        }
        c->r[0] = furniture;
        c->r[1] = design;
        set_fabric_orig(c);
        return;
    }
    const u32 page = sym_dpage ? R32(c, sym_dpage) : 0;
    const bool stamp = players && Owner(flags) < FIRST_PAGE_OWNER && page > 0 && page <= PAGE_FABRICS / 10;
    if (stamp) {
        mem_w16(c, design + ITEM_FLAGS, static_cast<u16>((flags & ~0xf0u) | ((page + FIRST_PAGE_OWNER - 1) << 4)));
    }
    set_fabric_orig(c);
    if (stamp) {
        mem_w16(c, design + ITEM_FLAGS, flags);
    }
}

void FabricTexture(Ctx* c, Fn orig) { // FUN_00537058 / FUN_005364c8(model, item, .., [sp+4] = a record given)
    const u32 design = pending, item = c->r[1];
    pending = 0;
    if (design && c->r[14] >= FABRIC_TEX_LO && c->r[14] < FABRIC_TEX_HI && IsDesign(c, item)) {
        const u16 flags = mem_r16(c, item + ITEM_FLAGS);
        mem_w16(c, item + ITEM_FLAGS, static_cast<u16>((flags & 0xc000) | design));
        W32(c, c->r[13] + 4, 0); // (a room that gives the current player's record by slot: the item's own instead)
    } else if (c->r[14] >= FABRIC_TEX_LO && c->r[14] < FABRIC_TEX_HI && IsDesign(c, item) &&
               Type(mem_r16(c, item + ITEM_FLAGS)) == 0 && Owner(mem_r16(c, item + ITEM_FLAGS)) >= FIRST_PAGE_OWNER) {
        // A piece of the first page in the player's own house: the game makes the design item with FUN_00304ef0,
        // which the mod's c_local_design gives the page in as owner. It is the player's first page.
        const u32 args[4] = {c->r[0], c->r[1], c->r[2], c->r[3]};
        const u32 player = Call(c, FN_CURRENT_PLAYER, {4});
        const u16 flags = mem_r16(c, item + ITEM_FLAGS);
        mem_w16(c, item + ITEM_FLAGS, static_cast<u16>((flags & ~0xf0u) | ((player < FIRST_PAGE_OWNER ? player : 0) << 4)));
        for (int k = 0; k < 4; k++) {
            c->r[k] = args[k];
        }
    }
    orig(c);
}
void FabricTexA(Ctx* c) {
    FabricTexture(c, tex_a_orig);
}
void FabricTexB(Ctx* c) {
    FabricTexture(c, tex_b_orig);
}

} // namespace

bool InstallDesigns() {
    sym_dpage = Symbol("dpage");
    const bool worn = sym_dpage && Hook("0x304f30", DesignItem, &design_item_orig) &&
                      Hook("0x76bab4", ItemType, &item_type_orig) && Hook("0x2732d8", PartSetup, &part_orig);
    const bool fabric = sym_dpage && Hook("0x76bb34", FabricKind, &fabric_kind_orig) &&
                        Hook("0x76c288", FabricDesign, &fabric_design_orig) &&
                        Hook("0x76c030", FabricItem, &fabric_item_orig) &&
                        Hook("0x6ba294", FabricCode, &fabric_code_orig) &&
                        Hook("0x6bb3bc", SetFabric, &set_fabric_orig) && Hook("0x537058", FabricTexA, &tex_a_orig) &&
                        Hook("0x5364c8", FabricTexB, &tex_b_orig);
    return worn && fabric;
}

} // namespace Native
