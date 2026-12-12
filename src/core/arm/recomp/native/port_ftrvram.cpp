// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The mod's blob/ftrvram.c, ported (port.h).

   Bigger furniture geometry: a model's vertex / index buffers may spill from its bank's VRAM heaps into the shared VRAM.

   BsFtrMgr's setup (FUN_00690674) gives every furniture model bank, besides its model-file buffer (literal 0x690a78,
   StageHeap), two small VRAM heaps its vertex and index buffers go into: FUN_00566b68(size, "<bank>VramA" /
   "<bank>VramB", parent, ...), 0x5014 and 0x157c bytes (literals 0x690a9c / 0x690f78), children of the graphics
   memory manager's (*0x952b8c) rootVramA (+0xc, 3 MB at 0x1f000000) / rootVramB (+0x10, 0x1f300000), both
   ssys::ma::VramExpHeap (+0x2c last offset, +0x30 base). The GL driver allocates through graphic::MemoryMgr (vtable
   0x90abc0; *0x9752ec): slot 2 alloc FUN_00616fd8(m, area, type, ?, size), slot 3 free FUN_00616f40(m, area, ?, ?,
   ptr); areas 0x20000 / 0x30000 use the heaps at m+0x18 / m+0x1c, which point at a bank's heaps while its model
   loads. A model bigger than ~20 KB of vertices got no buffer (address 0) and the GPU hung (seen live: test_big, three
   of five vertex buffers at 0).
   Tried first and dropped: geometry in main memory (a VRAM heap over SystemHeap: the GL driver makes GPU addresses by
   the area asked for, VRAM, so it hung at the title; the files' location flags are overwritten by the loader).
   Here: a failed VRAM allocation is retried in the root it belongs to (the shared, ~1 MB free in town) and remembered,
   and its free goes back to that root (bank heaps are carved from the roots' ranges, so an address alone cannot tell;
   the same holds for the vertex buffers put in the second half, remembered in a list of their own).
   Real VRAM throughout. */

#include "common/logging/log.h"
#include "core/arm/recomp/native/port_game.h"

namespace Native::Port {

namespace {

#define gfx_alloc_stock FN(0x616fd8, P<void>, P<u8>, u32, u32, u32, u32)
#define gfx_free_stock FN(0x616f40, void, P<u8>, u32, u32, u32, P<void>)
#define GFX_ROOTS (*P<P<u8>>(0x952b8c)) /* +0xc rootVramA, +0x10 rootVramB */

P<u8> root_of(u32 area) {
    P<u8> g = GFX_ROOTS;
    return !g ? P<u8>() : area == 0x20000 ? P<u8>(*P<P<u8>>(g + 0xc)) : area == 0x30000 ? P<u8>(*P<P<u8>>(g + 0x10)) : P<u8>();
}
/* The buffers we put somewhere other than the heap they were asked from, each list kept packed (its count first):
   spilled = in the root of their area; in_b = vertex buffers (area 0x20000) put in the second half. Room for every
   buffer of 200 displayed pieces (2026-11-28: one list of 256, sized for the 48 pieces of before; full, an index
   buffer got address 0, which hangs the GPU). */
#define SPILL_MAX 1024
PORT_VAR(u32, spill_n);
#define spill_n (v_spill_n.get())
PORT_VAR(u32[SPILL_MAX], spilled);
#define spilled (v_spilled.get())
PORT_VAR(u32, in_b_n);
#define in_b_n (v_in_b_n.get())
PORT_VAR(u32[SPILL_MAX], in_b);
#define in_b (v_in_b.get())
BLOB_VAR(u32, ftr_vram_spills); /* (read over RPC) */
#define ftr_vram_spills (v_ftr_vram_spills.get())
BLOB_VAR(u32, ftr_vram_spill_fail);
#define ftr_vram_spill_fail (v_ftr_vram_spill_fail.get())
/* Our own emulator build offers 15 MB of video memory instead of the console's 6 (it says so in the kernel's
   config page, where a console and other emulators have 0); the game's second video heap, rootVramB, then reaches
   to 0x1FF00000 (build_mod.py, patch D4). A request for the first half (area 0x20000) that finds it full goes into
   that big second half: the address alone decides the physical address, the area is only where to look. */
#define VRAM_EXT (*P<u32>(0x1FF80080) == 0xF00000)
BLOB_VAR(u32, ftr_vram_b); /* requests answered from the second half */
#define ftr_vram_b (v_ftr_vram_b.get())

/* Remembers a buffer; a full list is said in the log (the buffer is used all the same: its free then goes the
   game's own way, which is better than no buffer at all) */
template <typename N, typename L>
void note(N& n, L& list, u32 addr, const char* what) {
    if (n < SPILL_MAX) {
        list[n] = addr;
        n = n + 1;
    } else {
        LOG_CRITICAL(Core_ARM11, "native port: ftrvram: more than {} {} furniture buffers: {:#x} is not remembered",
                     SPILL_MAX, what, addr);
    }
}
/* Takes a buffer off a list: was it there? */
template <typename N, typename L>
bool forget(N& n, L& list, u32 addr) {
    const u32 count = n < SPILL_MAX ? static_cast<u32>(n) : SPILL_MAX;
    for (u32 k = 0; k < count; k++) {
        if (list[k] == addr) {
            list[k] = static_cast<u32>(list[count - 1]);
            n = count - 1;
            return true;
        }
    }
    return false;
}

/* The game's alloc / free with the heap of the area swapped for another one for the call */
P<void> alloc_in(P<u8> heap, P<u8> m, u32 area, u32 type, u32 a3, u32 size) {
    P<P<u8>> cur_heap = P<P<u8>>(m + (area == 0x20000 ? 0x18 : 0x1c));
    P<u8> keep = *cur_heap;
    *cur_heap = heap;
    P<void> p = gfx_alloc_stock(m, area, type, a3, size);
    *cur_heap = keep;
    return p;
}
void free_in(P<u8> heap, P<u8> m, u32 area, u32 a2, u32 a3, P<void> ptr) {
    P<P<u8>> cur_heap = P<P<u8>>(m + (area == 0x20000 ? 0x18 : 0x1c));
    P<u8> keep = *cur_heap;
    *cur_heap = heap;
    gfx_free_stock(m, area, a2, a3, ptr);
    *cur_heap = keep;
}

P<void> c_gfx_alloc(P<u8> m, u32 area, u32 type, u32 a3, u32 size) {
    P<void> p = gfx_alloc_stock(m, area, type, a3, size);
    P<u8> root = root_of(area);
    if (p || !root) {
        return p;
    }
    P<u8> cur = *P<P<u8>>(m + (area == 0x20000 ? 0x18 : 0x1c));
    if (cur != root) { /* the bank's heap is full: the shared VRAM */
        p = alloc_in(root, m, area, type, a3, size);
        if (p) {
            note(spill_n, spilled, p.a, "spilled");
            ftr_vram_spills++;
            return p;
        }
    }
    P<u8> root_b = root_of(0x30000);
    if (area == 0x20000 && VRAM_EXT && root_b) {
        p = alloc_in(root_b, m, area, type, a3, size);
        if (p) {
            note(in_b_n, in_b, p.a, "second-half");
            ftr_vram_b++;
            return p;
        }
    }
    ftr_vram_spill_fail++;
    LOG_CRITICAL(Core_ARM11, "native port: ftrvram: no video memory for a buffer of {:#x} bytes (area {:#x})", size, area);
    return 0;
}
/* A buffer goes back where it came from: by the lists, never by its address. (2026-11-28: every vertex buffer at
   0x1F300000 or above counted as "one we put in the second half"; but the vertex heaps of odd banks, and since the
   limit of 200 of every bank from 48 on, lie up there themselves, so their own buffers were freed into rootVramB
   instead of into the bank's heap.) */
void c_gfx_free(P<u8> m, u32 area, u32 a2, u32 a3, P<void> ptr) {
    P<u8> root = root_of(area);
    if (ptr && area == 0x20000 && in_b_n && forget(in_b_n, in_b, ptr.a)) {
        if (P<u8> root_b = root_of(0x30000)) {
            free_in(root_b, m, area, a2, a3, ptr);
            return;
        }
    } else if (ptr && root && spill_n && forget(spill_n, spilled, ptr.a)) { /* one of ours: back to the root */
        free_in(root, m, area, a2, a3, ptr);
        return;
    }
    gfx_free_stock(m, area, a2, a3, ptr);
}

} // namespace

bool InstallFtrVram() {
    return InstallFile("ftrvram", {{"c_gfx_alloc", ENTRY(c_gfx_alloc)}, {"c_gfx_free", ENTRY(c_gfx_free)}});
}

} // namespace Native::Port
