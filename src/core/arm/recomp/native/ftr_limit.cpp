// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The town's furniture limit, 48 -> 200 (2026-11-19, the user;
   C:/Projects/acnl-outdoor-furniture/work/findings/furniture_limit.md).

   The count itself is the room table 0x889308 (rooms 0, 0x5e, 0x5f), and most of what the game sized by 48 or 50 is
   a byte patch (recomp/patches.txt "F."): FUN_005b42fc's clamp, the actor slot table moved to the mod's memory
   (FTR_SLOTS, 256 long) with its bound checks, the occupancy grid read unsigned, the memory sizes. The parts that need
   more than a byte are here, each a hooks.txt "at" handler that always runs (no stock path before the mod starts: the
   tables must agree from the first town on, the title's):
   - BsFtrMgr's model banks: its BankTable at mgr+0x14 (vtable 0x8f9178; 50 entries of 0x14 inline, then a 50-bit
     map at +0x3f4) keeps its header (+4 count, +8 used, +0xa last), but the entries and the map are the mod's, 256
     of each. bank_first / bank_at / bank_at1 replace the instructions that make an entry's address: setup
     FUN_00690674, release FUN_00691394, the destructor FUN_008251e4, check FUN_00825154, get FUN_0082d090 and the
     readers FUN_00570750, FUN_005733b4, FUN_007511bc (each `add rD, container, idx5, lsl #2` with idx5 = idx * 5,
     then +0xc: the entry). bank_bits is the map's address in is_used / set / clear, bank_bits_clear the clear-all.
     bank_first_new (setup's) also builds the entries as the manager's constructor builds its inline ones.
   - ScStage's sound banks (one "FtrSoundObject" heap of 0x400 per piece; an actor that gets none deletes itself, which
     is what held the town at 50): the same BankTable template (Bank<1024>, vtable 0x8f9100) at ScStage+0x18, made by
     ScStage's setup FUN_006118bc (clamp 0x32 -> 0x100), released by FUN_00612048, read by FUN_0018b7cc,
     FUN_00574cfc and FUN_00751514; its destructor and deleting destructor (0x824cdc, 0x824bec) each walk the
     entries. snd_* are the same handlers over its own entries and map (ftr_snd_banks / ftr_snd_used).
   - The furniture actors' pool 0x98af24 {element size, count, base, 56-bit map in place}: its alloc FUN_00694178 and
     free FUN_00694034 natively with a 256-bit map of the mod's, reset where the pool is made (FUN_0069409c).
   - The banks' video memory: setup alternates each bank's two heaps between rootVramA (3 MB) and rootVramB (12 MB in
     our build: patches D4); banks past the first 48 take both from rootVramB (200 banks would overrun rootVramA).
   - The round shadows (BsShadowViewMgr): a static pool of 100 objects of 0x8c at 0xabe1a4 on a free list (head
     0x957318, next at +0x88), linked at each scene's setup by FUN_006eeef4; every piece keeps one (actor +0x5c4),
     and the town's other users (an Outdoor-module object at its +0x4b0, unchecked) found it empty past ~60 pieces.
     shadow_more chains 256 more (ftr_shadows) after the last of the 100.
   Also by byte patches only: the furniture's collision boxes (FUN_005761c8 -> FUN_0061479c) go into the third of the
   game's four shape lists {?, count, 100 entries} (0x986be0 / 0x986d78 / 0x986f10 / 0x9870a8, back to back; the add
   FUN_006f7e90 has no bound), so 150 pieces wrote over the fourth's count and a stray call followed: that list's three
   users point at ftr_shapes (512) now. */

#include <algorithm>
#include "common/logging/log.h"
#include "core/arm/recomp/native/native.h"

namespace Native {

namespace {

constexpr u32 BANKS = FTR_BANKS, POOL_USED = FTR_POOL_USED;
constexpr u32 MAX = FTR_SLOT_MAX, ENTRY = 0x14;
constexpr u32 POOL = 0x98af24;  // {element size, count, base, map}
constexpr u32 ALLOC_VT = 0x906120; // ssys::ma::HeapAllocator (an entry's +4)
constexpr u32 VRAM_SHARED_FROM = 48; // banks from here on: both heaps from rootVramB

/// The two tables: their entries and map in the mod's memory, and the entries' class (Bank<96000>, FUN_007f5e78;
/// Bank<1024>, FUN_007f40e4).
struct Table {
    u32 entries, used, vtable;
};
constexpr Table TABLES[2] = {{FTR_BANKS, FTR_BANK_USED, 0x8f7484}, {FTR_SND_BANKS, FTR_SND_USED, 0x8f72cc}};

void Zero(Ctx* c, u32 at, u32 n) {
    for (u32 i = 0; i < n; i++) {
        W8(c, at + i, 0);
    }
}

/* Setup's first entry (`add r4, fp, #0xc` / `add r4, r5, #0xc`): the entries built (vtable, an empty heap holder at
   +4; +8 the heap, +0xc / +0x10 the VRAM heaps stay as release left them: 0), the map cleared. */
template <int T>
void FirstNew(Ctx* c) {
    for (u32 i = 0; i < MAX; i++) {
        W32(c, TABLES[T].entries + i * ENTRY, TABLES[T].vtable);
        W32(c, TABLES[T].entries + i * ENTRY + 4, ALLOC_VT);
    }
    Zero(c, TABLES[T].used, MAX / 8);
    c->r[4] = TABLES[T].entries;
}
/* release's and the destructors' first entry into r4 */
template <int T>
void First(Ctx* c) {
    c->r[4] = TABLES[T].entries;
}
/* `add r0, <table>, r0, lsl #2` (r0 = idx * 5; +0xc follows) */
template <int T>
void At(Ctx* c) {
    c->r[0] = TABLES[T].entries - 0xc + c->r[0] * 4;
}
/* `add r0, <table>, r1, lsl #2` (r1 = idx * 5) */
template <int T>
void At1(Ctx* c) {
    c->r[0] = TABLES[T].entries - 0xc + c->r[1] * 4;
}
/* `add r0, r0, #0x3f4` in is_used / set / clear (their bound is 0x100 now: patches.txt) */
template <int T>
void Bits(Ctx* c) {
    c->r[0] = TABLES[T].used;
}
/* clear-all (`add r0, r0, #0x3f4; b FUN_00779598`, 7 bytes) */
template <int T>
void BitsClear(Ctx* c) {
    Zero(c, TABLES[T].used, MAX / 8);
    Return(c);
}

/* After setup's loop (0x690b08, fp = the container): how many banks it made, and any without memory (logged when it
   changes). */
void BankReport(Ctx* c) {
    static u32 last_count = ~0u, last_bad = ~0u;
    const u32 bt = c->r[11], count = R32(c, bt + 4);
    u32 no_heap = 0, no_vram = 0;
    for (u32 i = 0; i < count && i < MAX; i++) {
        const u32 e = BANKS + i * ENTRY;
        no_heap += R32(c, e + 8) == 0;
        no_vram += (R32(c, e + 0xc) == 0) + (R32(c, e + 0x10) == 0);
    }
    if (count != last_count || no_heap + no_vram != last_bad) {
        last_count = count;
        last_bad = no_heap + no_vram;
        LOG_INFO(Core_ARM11, "native: ftr limit: {} furniture banks made (pool of {}, {} bytes each); {} without memory, "
                 "{} video heaps missing", count, R32(c, POOL + 4), R32(c, POOL), no_heap, no_vram);
    }
    c->r[15] -= 4; // (the instruction runs)
}

/* Setup's `ldr r1, [r1, r8, lsl #2]` / `ldr r1, [r1, r2, lsl #2]`: the getter of the parent heap for VramA / VramB
   from the table at r1 (0x982358: rootVramA's, rootVramB's); r7 the bank. */
void VramPick(Ctx* c, u32 k) {
    const u32 table = c->r[1];
    c->r[1] = R32(c, table + (c->r[7] >= VRAM_SHARED_FROM ? 4 : k * 4));
}
void VramPickA(Ctx* c) {
    VramPick(c, c->r[8]);
}
void VramPickB(Ctx* c) {
    VramPick(c, c->r[2]);
}

/* The end of the shadow pool's setup FUN_006eeef4 (0x6eef70, its 100 objects linked, the last's next 0): ours after
   them. Built once as the pool's constructor FUN_006eee70 builds one (it marks +0x85 0x1b), then as the setup does
   (+0x84 8, +0x88 the next). */
void ShadowMore(Ctx* c) {
    constexpr u32 FIRST = 0xabe1a4, SIZE = 0x8c, STOCK = 100;
    for (u32 i = 0; i < FTR_SHADOW_EXTRA; i++) {
        const u32 o = FTR_SHADOWS + i * SIZE;
        if (R8(c, o + 0x85) != 0x1b) {
            Zero(c, o, SIZE);
            W32(c, o + 0x7c, 0x3f800000); // 1.0
            W8(c, o + 0x85, 0x1b);
        }
        W8(c, o + 0x84, 8);
        W32(c, o + 0x88, i + 1 < FTR_SHADOW_EXTRA ? o + SIZE : 0);
    }
    W32(c, FIRST + (STOCK - 1) * SIZE + 0x88, FTR_SHADOWS);
    c->r[15] -= 4; // (the instruction runs)
}

/* The pool's alloc FUN_00694178(pool): the first free element, 0 if none. Other pools (none known): stock. */
void PoolAlloc(Ctx* c) {
    const u32 pool = c->r[0];
    if (pool != POOL) {
        c->r[15] -= 4;
        return;
    }
    const u32 n = std::min(R32(c, pool + 4), MAX);
    c->r[0] = 0;
    u32 i = 0;
    for (; i < n; i++) {
        const u8 b = R8(c, POOL_USED + i / 8);
        if (!((b >> (i & 7)) & 1)) {
            W8(c, POOL_USED + i / 8, static_cast<u8>(b | (1u << (i & 7))));
            c->r[0] = R32(c, pool + 8) + R32(c, pool) * i;
            break;
        }
    }
    // the log: each 25th element the first time it is used in this game, and a full pool once
    static u32 logged = 0;
    if ((c->r[0] && (i + 1) % 25 == 0 && i + 1 > logged) || (!c->r[0] && logged != ~0u)) {
        const u32 mgr = R32(c, 0x94f310);
        const u32 banks = mgr ? R32(c, mgr + 0x14 + 8) & 0xffff : 0;
        logged = c->r[0] ? i + 1 : ~0u;
        LOG_INFO(Core_ARM11, "native: ftr limit: {} furniture actors (pool of {}; {} banks in use)",
                 c->r[0] ? i + 1 : n, n, banks);
    }
    Return(c);
}
/* The pool's free FUN_00694034(pool, element): 1 if it was one of the pool's. */
void PoolFree(Ctx* c) {
    const u32 pool = c->r[0], p = c->r[1];
    if (pool != POOL) {
        c->r[15] -= 4;
        return;
    }
    const u32 n = std::min(R32(c, pool + 4), MAX), base = R32(c, pool + 8), size = R32(c, pool);
    c->r[0] = 0;
    for (u32 i = 0; i < n; i++) {
        if (base + size * i == p) {
            W8(c, POOL_USED + i / 8, static_cast<u8>(R8(c, POOL_USED + i / 8) & ~(1u << (i & 7))));
            c->r[0] = 1;
            break;
        }
    }
    Return(c);
}
/* The pool's making FUN_0069409c(pool, count) (only when it has none: count 0): the map cleared, then stock. */
void PoolSetup(Ctx* c) {
    if (c->r[0] == POOL && R32(c, POOL + 4) == 0) {
        Zero(c, POOL_USED, MAX / 8);
    }
    c->r[15] -= 4;
}

} // namespace

Fn FtrLimitHandler(const char* name) {
    static const struct {
        const char* name;
        Fn fn;
    } handlers[] = {
        {"bank_first_new", FirstNew<0>}, {"bank_first", First<0>},   {"bank_at", At<0>},
        {"bank_at1", At1<0>},            {"bank_bits", Bits<0>},     {"bank_bits_clear", BitsClear<0>},
        {"snd_first_new", FirstNew<1>},  {"snd_first", First<1>},    {"snd_at", At<1>},
        {"snd_at1", At1<1>},             {"snd_bits", Bits<1>},      {"snd_bits_clear", BitsClear<1>},
        {"bank_report", BankReport},     {"vram_pick_a", VramPickA}, {"vram_pick_b", VramPickB},
        {"pool_alloc", PoolAlloc},       {"pool_free", PoolFree},    {"pool_setup", PoolSetup},
        {"shadow_more", ShadowMore},
    };
    for (const auto& h : handlers) {
        if (std::strcmp(h.name, name) == 0) {
            return h.fn;
        }
    }
    return nullptr;
}

} // namespace Native
