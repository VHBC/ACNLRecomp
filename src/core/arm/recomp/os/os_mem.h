// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>
#include "common/common_types.h"

/* The game's memory (2026-11-21, step 2 of leaving the emulator: this replaces its Memory::MemorySystem).

   Two things live here:
   - the RAM of a 3DS as four plain blocks (main memory "FCRAM", video memory "VRAM", the New 3DS's extra block and
     the sound processor's), each with the physical address the hardware gives it. The graphics and sound libraries
     address them physically.
   - the page table: for each 4 KB page of the game's 4 GB address space, where it is in host memory (or nowhere).
     The recompiled code reads the pointer array directly (recomp.h: one load and an add per access); everything
     that does not have a plain pointer comes here (Read / Write below).

   Pages the renderer has a cached copy of (textures and frame buffers it keeps on the graphics card) have no plain
   pointer: a read first has the renderer write its copy back, a write has it drop the copy. The renderer says which
   pages those are (MarkCached).

   What address ranges are mapped, and to what, is decided by os_space.cpp (the recomp's address space); this file
   only keeps the table and the blocks. */

namespace Core {
class System;
}

namespace Os {

constexpr u32 RAM_PAGE_BITS = 12;
constexpr u32 RAM_PAGE_SIZE = 1u << RAM_PAGE_BITS;
constexpr u32 RAM_PAGE_MASK = RAM_PAGE_SIZE - 1;
constexpr std::size_t RAM_PAGES = std::size_t{1} << (32 - RAM_PAGE_BITS);

/// Physical addresses: where the hardware has each block
enum : PAddr {
    IO_AREA_PADDR = 0x10100000,
    IO_AREA_SIZE = 0x00400000,
    VRAM_PADDR = 0x18000000,
    VRAM_SIZE = 0x00F00000,
    VRAM_PADDR_END = VRAM_PADDR + VRAM_SIZE,
    N3DS_EXTRA_RAM_PADDR = 0x1F000000,
    N3DS_EXTRA_RAM_SIZE = 0x00400000, // (New 3DS only)
    DSP_RAM_PADDR = 0x1FF00000,
    DSP_RAM_SIZE = 0x00080000,
    FCRAM_PADDR = 0x20000000,
    FCRAM_SIZE = 0x08000000,      // a 3DS's 128 MB
    FCRAM_N3DS_SIZE = 0x10000000, // a New 3DS's 256 MB
    FCRAM_PADDR_END = FCRAM_PADDR + FCRAM_SIZE,
    FCRAM_N3DS_PADDR_END = FCRAM_PADDR + FCRAM_N3DS_SIZE,
};

/// Addresses in a program's own view that the renderer's cache knows of
enum : VAddr {
    LINEAR_HEAP_VADDR = 0x14000000,
    LINEAR_HEAP_SIZE = 0x08000000,
    LINEAR_HEAP_VADDR_END = LINEAR_HEAP_VADDR + LINEAR_HEAP_SIZE,
    IO_AREA_VADDR = 0x1EC00000,
    VRAM_VADDR = 0x1F000000,
    VRAM_VADDR_END = VRAM_VADDR + VRAM_SIZE,
    NEW_LINEAR_HEAP_VADDR = 0x30000000,
    NEW_LINEAR_HEAP_SIZE = 0x10000000,
    NEW_LINEAR_HEAP_VADDR_END = NEW_LINEAR_HEAP_VADDR + NEW_LINEAR_HEAP_SIZE,
};

enum class PageKind : u8 {
    Unmapped,
    Plain,     ///< has a pointer in PageTable::pointers
    GpuCached, ///< mapped, but the renderer holds a copy: no pointer, every access asks it first
};

struct PageTable {
    std::array<u8*, RAM_PAGES> pointers;
    std::array<PageKind, RAM_PAGES> kinds;

    void Clear() {
        pointers.fill(nullptr);
        kinds.fill(PageKind::Unmapped);
    }
    /// What the recompiled code indexes (Ctx::pages)
    std::array<u8*, RAM_PAGES>& GetPointerArray() {
        return pointers;
    }
};

/// What the renderer does with its copy of a range before the game touches it
enum class FlushMode {
    Flush,              ///< write the copy back (before a read)
    Invalidate,         ///< drop the copy (before a write)
    FlushAndInvalidate, ///< both (the range is mapped elsewhere)
};

/// A piece of one RAM block: where it is on the host, and how much of the block follows
struct MemSpan {
    u8* ptr = nullptr;
    std::size_t size = 0;

    explicit operator bool() const {
        return ptr != nullptr;
    }
    u8* GetPtr() const {
        return ptr;
    }
    std::size_t GetSize() const {
        return size;
    }
    u8& operator[](std::size_t i) const {
        return ptr[i];
    }
    std::span<u8> GetWriteBytes(std::size_t count) const {
        return std::span{ptr, std::min(count, size)};
    }
};

class Mem {
public:
    explicit Mem(Core::System& system);
    ~Mem();

    // ---- the page table ----
    /// host: where the first page is; the pages after it follow there
    void MapMemoryRegion(PageTable& table, VAddr base, u32 size, u8* host);
    void UnmapRegion(PageTable& table, VAddr base, u32 size);
    void SetCurrentPageTable(std::shared_ptr<PageTable> table);
    std::shared_ptr<PageTable> GetCurrentPageTable() const;
    /// Tables whose pages follow the renderer's cache (MarkCached)
    void RegisterPageTable(std::shared_ptr<PageTable> table);
    void UnregisterPageTable(std::shared_ptr<PageTable> table);

    // ---- the game's view (the current page table) ----
    u8 Read8(VAddr addr);
    u16 Read16(VAddr addr);
    u32 Read32(VAddr addr);
    u64 Read64(VAddr addr);
    /// (nothing, quietly logged, where no page is)
    std::optional<u32> Read32OrNullopt(VAddr addr);
    void Write8(VAddr addr, u8 data);
    void Write16(VAddr addr, u16 data);
    void Write32(VAddr addr, u32 data);
    void Write64(VAddr addr, u64 data);
    std::string ReadCString(VAddr addr, std::size_t max_length);
    void ReadBlock(VAddr addr, void* out, std::size_t size);
    void WriteBlock(VAddr addr, const void* in, std::size_t size);
    /// Host memory of an address, or null (logged) where no page is. For a page the renderer has cached this is the
    /// RAM under it: the caller reads what may be stale and its writes are not seen by the renderer.
    u8* GetPointer(VAddr addr);

    // ---- the blocks, by physical address ----
    u8* GetPhysicalPointer(PAddr addr);
    MemSpan GetPhysicalRef(PAddr addr);
    bool IsValidPhysicalAddress(PAddr addr);
    u8* GetFCRAMPointer(std::size_t offset);
    u32 GetFCRAMOffset(const u8* pointer) const;
    u8* GetDspMemory(std::size_t offset) const;

    // ---- the renderer's cache ----
    void RasterizerMarkRegionCached(PAddr start, u32 size, bool cached);
    void RasterizerFlushVirtualRegion(VAddr start, u32 size, FlushMode mode);

private:
    template <typename T>
    bool ReadSlow(VAddr addr, T& value);
    template <typename T>
    void WriteSlow(VAddr addr, T value);
    template <typename T>
    T Read(VAddr addr);
    template <typename T>
    void Write(VAddr addr, T value);
    u8* UnderCache(VAddr addr) const;
    bool* CachedFlag(VAddr addr);
    u32 Pc() const;

    Core::System& system;
    std::unique_ptr<u8[]> fcram;
    std::unique_ptr<u8[]> vram;
    std::unique_ptr<u8[]> n3ds_extra;
    std::unique_ptr<u8[]> dsp;
    std::shared_ptr<PageTable> current;
    std::vector<std::shared_ptr<PageTable>> tables;
    // one flag a page: the renderer has it cached (kept apart from the tables: a page mapped later starts cached)
    std::vector<u8> cached_vram, cached_linear, cached_new_linear;
};

} // namespace Os
