// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include <cstring>
#include "common/assert.h"
#include "common/logging/log.h"
#include "acnl_settings/settings.h"
#include "common/swap.h"
#include "core/arm/arm_interface.h"
#include "core/arm/exception_handler.h"
#include "core/arm/recomp/os/os_mem.h"
#include "core/core.h"
#include "acnl_video/gpu.h"
#include "acnl_video/rasterizer_interface.h"
#include "acnl_video/renderer_base.h"

namespace Os {

Mem::Mem(Core::System& system_)
    : system(system_), fcram(std::make_unique<u8[]>(FCRAM_N3DS_SIZE)), vram(std::make_unique<u8[]>(VRAM_SIZE)),
      n3ds_extra(std::make_unique<u8[]>(N3DS_EXTRA_RAM_SIZE)), dsp(std::make_unique<u8[]>(DSP_RAM_SIZE)),
      cached_vram(VRAM_SIZE / RAM_PAGE_SIZE), cached_linear(LINEAR_HEAP_SIZE / RAM_PAGE_SIZE),
      cached_new_linear(NEW_LINEAR_HEAP_SIZE / RAM_PAGE_SIZE) {}

Mem::~Mem() = default;

u32 Mem::Pc() const {
    return system.GetRunningCore().GetPC();
}

// ---- the page table ----

void Mem::SetCurrentPageTable(std::shared_ptr<PageTable> table) {
    current = std::move(table);
}

std::shared_ptr<PageTable> Mem::GetCurrentPageTable() const {
    return current;
}

void Mem::RegisterPageTable(std::shared_ptr<PageTable> table) {
    tables.push_back(std::move(table));
}

void Mem::UnregisterPageTable(std::shared_ptr<PageTable> table) {
    const auto it = std::find(tables.begin(), tables.end(), table);
    if (it != tables.end()) {
        tables.erase(it);
    }
}

void Mem::MapMemoryRegion(PageTable& table, VAddr base, u32 size, u8* host) {
    ASSERT_MSG((size & RAM_PAGE_MASK) == 0, "non-page aligned size: {:08X}", size);
    ASSERT_MSG((base & RAM_PAGE_MASK) == 0, "non-page aligned base: {:08X}", base);
    // (what the renderer has of the range belongs to what was there before)
    if (system.IsPoweredOn()) {
        RasterizerFlushVirtualRegion(base, size, FlushMode::FlushAndInvalidate);
    }
    u32 page = base >> RAM_PAGE_BITS;
    const u32 end = page + (size >> RAM_PAGE_BITS);
    for (; page != end; page++) {
        ASSERT_MSG(page < RAM_PAGES, "out of range mapping at {:08X}", page);
        if (!host) {
            table.kinds[page] = PageKind::Unmapped;
            table.pointers[page] = nullptr;
            continue;
        }
        // a page the renderer already has cached starts out cached
        const bool* const cached = CachedFlag(page << RAM_PAGE_BITS);
        if (cached && *cached) {
            table.kinds[page] = PageKind::GpuCached;
            table.pointers[page] = nullptr;
        } else {
            table.kinds[page] = PageKind::Plain;
            table.pointers[page] = host;
        }
        host += RAM_PAGE_SIZE;
    }
}

void Mem::UnmapRegion(PageTable& table, VAddr base, u32 size) {
    MapMemoryRegion(table, base, size, nullptr);
}

// ---- the renderer's cache ----

bool* Mem::CachedFlag(VAddr addr) {
    u8* flag = nullptr;
    if (addr >= VRAM_VADDR && addr < VRAM_VADDR_END) {
        flag = &cached_vram[(addr - VRAM_VADDR) >> RAM_PAGE_BITS];
    } else if (addr >= LINEAR_HEAP_VADDR && addr < LINEAR_HEAP_VADDR_END) {
        flag = &cached_linear[(addr - LINEAR_HEAP_VADDR) >> RAM_PAGE_BITS];
    } else if (addr >= NEW_LINEAR_HEAP_VADDR && addr < NEW_LINEAR_HEAP_VADDR_END) {
        flag = &cached_new_linear[(addr - NEW_LINEAR_HEAP_VADDR) >> RAM_PAGE_BITS];
    }
    static_assert(sizeof(bool) == sizeof(u8));
    return reinterpret_cast<bool*>(flag);
}

/// The RAM under a page the renderer has cached (only the three ranges it caches can be)
u8* Mem::UnderCache(VAddr addr) const {
    if (addr >= LINEAR_HEAP_VADDR && addr < LINEAR_HEAP_VADDR_END) {
        return fcram.get() + (addr - LINEAR_HEAP_VADDR);
    }
    if (addr >= NEW_LINEAR_HEAP_VADDR && addr < NEW_LINEAR_HEAP_VADDR_END) {
        return fcram.get() + (addr - NEW_LINEAR_HEAP_VADDR);
    }
    if (addr >= VRAM_VADDR && addr < VRAM_VADDR_END) {
        return vram.get() + (addr - VRAM_VADDR);
    }
    UNREACHABLE();
    return nullptr;
}

void Mem::RasterizerFlushVirtualRegion(VAddr start, u32 size, FlushMode mode) {
    const VAddr end = start + size;
    const auto check = [&](VAddr region_start, VAddr region_end, PAddr physical_region_start) {
        if (start >= region_end || end <= region_start) {
            return;
        }
        const VAddr overlap_start = std::max(start, region_start);
        const VAddr overlap_end = std::min(end, region_end);
        const PAddr physical_start = physical_region_start + (overlap_start - region_start);
        const u32 overlap_size = overlap_end - overlap_start;
        auto* const rasterizer = system.GPU().Renderer().Rasterizer();
        switch (mode) {
        case FlushMode::Flush:
            rasterizer->FlushRegion(physical_start, overlap_size);
            break;
        case FlushMode::Invalidate:
            rasterizer->InvalidateRegion(physical_start, overlap_size);
            break;
        case FlushMode::FlushAndInvalidate:
            rasterizer->FlushAndInvalidateRegion(physical_start, overlap_size);
            break;
        }
    };
    check(LINEAR_HEAP_VADDR, LINEAR_HEAP_VADDR_END, FCRAM_PADDR);
    check(NEW_LINEAR_HEAP_VADDR, NEW_LINEAR_HEAP_VADDR_END, FCRAM_PADDR);
    check(VRAM_VADDR, VRAM_VADDR_END, VRAM_PADDR);
}

void Mem::RasterizerMarkRegionCached(PAddr start, u32 size, bool cached) {
    if (start == 0) {
        return;
    }
    const u32 count = ((start + size - 1) >> RAM_PAGE_BITS) - (start >> RAM_PAGE_BITS) + 1;
    PAddr physical = start;
    for (u32 i = 0; i < count; i++, physical += RAM_PAGE_SIZE) {
        // where programs see this physical page (main memory shows in both linear heaps)
        VAddr seen[2];
        int n = 0;
        if (physical >= VRAM_PADDR && physical < VRAM_PADDR_END) {
            seen[n++] = physical - VRAM_PADDR + VRAM_VADDR;
        } else if (physical >= FCRAM_PADDR && physical < FCRAM_PADDR_END) {
            seen[n++] = physical - FCRAM_PADDR + LINEAR_HEAP_VADDR;
            seen[n++] = physical - FCRAM_PADDR + NEW_LINEAR_HEAP_VADDR;
        } else if (physical >= FCRAM_PADDR_END && physical < FCRAM_N3DS_PADDR_END) {
            seen[n++] = physical - FCRAM_PADDR + NEW_LINEAR_HEAP_VADDR;
        } else {
            // (a texture that runs past the end of video memory, for one)
            LOG_ERROR(HW_Memory, "Trying to use invalid physical address for rasterizer: {:08X} at PC 0x{:08X}",
                      physical, Pc());
        }
        for (int k = 0; k < n; k++) {
            const VAddr addr = seen[k];
            if (bool* const flag = CachedFlag(addr)) {
                *flag = cached;
            }
            for (auto& table : tables) {
                PageKind& kind = table->kinds[addr >> RAM_PAGE_BITS];
                // (a table need not have the page mapped at all)
                if (cached && kind == PageKind::Plain) {
                    kind = PageKind::GpuCached;
                    table->pointers[addr >> RAM_PAGE_BITS] = nullptr;
                } else if (!cached && kind == PageKind::GpuCached) {
                    kind = PageKind::Plain;
                    table->pointers[addr >> RAM_PAGE_BITS] = UnderCache(addr & ~RAM_PAGE_MASK);
                }
            }
        }
    }
}

// ---- the game's view ----

template <typename T>
bool Mem::ReadSlow(VAddr addr, T& value) {
    switch (current->kinds[addr >> RAM_PAGE_BITS]) {
    case PageKind::GpuCached:
        RasterizerFlushVirtualRegion(addr, sizeof(T), FlushMode::Flush);
        std::memcpy(&value, UnderCache(addr), sizeof(T));
        return true;
    case PageKind::Plain:
        ASSERT_MSG(false, "Mapped memory page without a pointer @ {:08X}", addr);
        return false;
    default:
        LOG_ERROR(HW_Memory, "unmapped Read{} @ 0x{:08X} at PC 0x{:08X}", sizeof(T) * 8, addr, Pc());
        if (Settings::values.enable_exception_handler) {
            Core::LogException(system, Core::ExceptionType::UnmappedRead);
        }
        return false;
    }
}

template <typename T>
void Mem::WriteSlow(VAddr addr, T value) {
    switch (current->kinds[addr >> RAM_PAGE_BITS]) {
    case PageKind::GpuCached:
        RasterizerFlushVirtualRegion(addr, sizeof(T), FlushMode::Invalidate);
        std::memcpy(UnderCache(addr), &value, sizeof(T));
        return;
    case PageKind::Plain:
        ASSERT_MSG(false, "Mapped memory page without a pointer @ {:08X}", addr);
        return;
    default:
        LOG_ERROR(HW_Memory, "unmapped Write{} 0x{:08X} @ 0x{:08X} at PC 0x{:08X}", sizeof(T) * 8,
                  static_cast<u64>(value), addr, Pc());
        if (Settings::values.enable_exception_handler) {
            Core::LogException(system, Core::ExceptionType::UnmappedWrite);
        }
        return;
    }
}

template <typename T>
T Mem::Read(VAddr addr) {
    T value{};
    if (const u8* const page = current->pointers[addr >> RAM_PAGE_BITS]) {
        std::memcpy(&value, page + (addr & RAM_PAGE_MASK), sizeof(T));
        return value;
    }
    ReadSlow(addr, value);
    return value;
}

template <typename T>
void Mem::Write(VAddr addr, T value) {
    if (u8* const page = current->pointers[addr >> RAM_PAGE_BITS]) {
        std::memcpy(page + (addr & RAM_PAGE_MASK), &value, sizeof(T));
        return;
    }
    WriteSlow(addr, value);
}

u8 Mem::Read8(VAddr addr) {
    return Read<u8>(addr);
}
u16 Mem::Read16(VAddr addr) {
    return Read<u16_le>(addr);
}
u32 Mem::Read32(VAddr addr) {
    return Read<u32_le>(addr);
}
u64 Mem::Read64(VAddr addr) {
    return Read<u64_le>(addr);
}
std::optional<u32> Mem::Read32OrNullopt(VAddr addr) {
    u32_le value{};
    if (const u8* const page = current->pointers[addr >> RAM_PAGE_BITS]) {
        std::memcpy(&value, page + (addr & RAM_PAGE_MASK), sizeof(value));
        return static_cast<u32>(value);
    }
    if (!ReadSlow(addr, value)) {
        return std::nullopt;
    }
    return static_cast<u32>(value);
}
void Mem::Write8(VAddr addr, u8 data) {
    Write<u8>(addr, data);
}
void Mem::Write16(VAddr addr, u16 data) {
    Write<u16_le>(addr, data);
}
void Mem::Write32(VAddr addr, u32 data) {
    Write<u32_le>(addr, data);
}
void Mem::Write64(VAddr addr, u64 data) {
    Write<u64_le>(addr, data);
}

std::string Mem::ReadCString(VAddr addr, std::size_t max_length) {
    std::string text;
    text.reserve(max_length);
    for (std::size_t i = 0; i < max_length; i++) {
        const char c = static_cast<char>(Read8(addr++));
        if (c == '\0') {
            break;
        }
        text.push_back(c);
    }
    text.shrink_to_fit();
    return text;
}

void Mem::ReadBlock(VAddr addr, void* out, std::size_t size) {
    std::size_t left = size;
    std::size_t page = addr >> RAM_PAGE_BITS;
    std::size_t offset = addr & RAM_PAGE_MASK;
    while (left > 0) {
        const std::size_t count = std::min<std::size_t>(RAM_PAGE_SIZE - offset, left);
        const VAddr at = static_cast<VAddr>((page << RAM_PAGE_BITS) + offset);
        switch (current->kinds[page]) {
        case PageKind::Plain:
            std::memcpy(out, current->pointers[page] + offset, count);
            break;
        case PageKind::GpuCached:
            RasterizerFlushVirtualRegion(at, static_cast<u32>(count), FlushMode::Flush);
            std::memcpy(out, UnderCache(at), count);
            break;
        default:
            LOG_ERROR(HW_Memory, "unmapped ReadBlock @ 0x{:08X} (start address = 0x{:08X}, size = {}) at PC 0x{:08X}",
                      at, addr, size, Pc());
            std::memset(out, 0, count);
            break;
        }
        page++;
        offset = 0;
        out = static_cast<u8*>(out) + count;
        left -= count;
    }
}

void Mem::WriteBlock(VAddr addr, const void* in, std::size_t size) {
    std::size_t left = size;
    std::size_t page = addr >> RAM_PAGE_BITS;
    std::size_t offset = addr & RAM_PAGE_MASK;
    while (left > 0) {
        const std::size_t count = std::min<std::size_t>(RAM_PAGE_SIZE - offset, left);
        const VAddr at = static_cast<VAddr>((page << RAM_PAGE_BITS) + offset);
        switch (current->kinds[page]) {
        case PageKind::Plain:
            std::memcpy(current->pointers[page] + offset, in, count);
            break;
        case PageKind::GpuCached:
            RasterizerFlushVirtualRegion(at, static_cast<u32>(count), FlushMode::Invalidate);
            std::memcpy(UnderCache(at), in, count);
            break;
        default:
            LOG_ERROR(HW_Memory,
                      "unmapped WriteBlock @ 0x{:08X} (start address = 0x{:08X}, size = {}) at PC 0x{:08X}", at, addr,
                      size, Pc());
            break;
        }
        page++;
        offset = 0;
        in = static_cast<const u8*>(in) + count;
        left -= count;
    }
}

u8* Mem::GetPointer(VAddr addr) {
    if (u8* const page = current->pointers[addr >> RAM_PAGE_BITS]) {
        return page + (addr & RAM_PAGE_MASK);
    }
    if (current->kinds[addr >> RAM_PAGE_BITS] == PageKind::GpuCached) {
        return UnderCache(addr);
    }
    LOG_ERROR(HW_Memory, "unknown GetPointer @ 0x{:08x} at PC 0x{:08X}", addr, Pc());
    return nullptr;
}

// ---- the blocks, by physical address ----

MemSpan Mem::GetPhysicalRef(PAddr addr) {
    // (an address one past a block's end is given too: callers pass the open end of a range)
    const auto in = [addr](PAddr base, u32 size) { return addr >= base && addr <= base + size; };
    if (in(VRAM_PADDR, VRAM_SIZE)) {
        return {vram.get() + (addr - VRAM_PADDR), VRAM_SIZE - (addr - VRAM_PADDR)};
    }
    if (in(DSP_RAM_PADDR, DSP_RAM_SIZE)) {
        return {dsp.get() + (addr - DSP_RAM_PADDR), DSP_RAM_SIZE - (addr - DSP_RAM_PADDR)};
    }
    if (in(FCRAM_PADDR, FCRAM_N3DS_SIZE)) {
        return {fcram.get() + (addr - FCRAM_PADDR), FCRAM_N3DS_SIZE - (addr - FCRAM_PADDR)};
    }
    if (in(N3DS_EXTRA_RAM_PADDR, N3DS_EXTRA_RAM_SIZE)) {
        return {n3ds_extra.get() + (addr - N3DS_EXTRA_RAM_PADDR), N3DS_EXTRA_RAM_SIZE - (addr - N3DS_EXTRA_RAM_PADDR)};
    }
    LOG_ERROR(HW_Memory, "Unknown GetPhysMemRegionInfo @ {:#08X} at PC {:#08X}", addr, Pc());
    return {};
}

u8* Mem::GetPhysicalPointer(PAddr addr) {
    return GetPhysicalRef(addr).ptr;
}

bool Mem::IsValidPhysicalAddress(PAddr addr) {
    return GetPhysicalRef(addr).ptr != nullptr;
}

u8* Mem::GetFCRAMPointer(std::size_t offset) {
    ASSERT(offset <= FCRAM_N3DS_SIZE);
    return fcram.get() + offset;
}

u32 Mem::GetFCRAMOffset(const u8* pointer) const {
    ASSERT(pointer >= fcram.get() && pointer <= fcram.get() + FCRAM_N3DS_SIZE);
    return static_cast<u32>(pointer - fcram.get());
}

u8* Mem::GetDspMemory(std::size_t offset) const {
    ASSERT(offset <= DSP_RAM_SIZE);
    return dsp.get() + offset;
}

} // namespace Os
