// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The recomp's own address space for the game (Os::Space, os_kernel.h): which of the game's addresses is what.

   The game's 4 GB of addresses are kept as a list of areas, each free or one stretch of memory with a state (code,
   private, shared, an alias, ...) and a permission. On top of that list:

     the heap              the game commits memory at addresses it picks (0x08000000 up); the RAM for it comes from
                           the top of the game's region, in as many pieces as it takes
     linear memory         RAM whose address is its place in the RAM plus a constant (what the GPU is given): from
                           the bottom of the region, in one piece
     aliases               the same memory at a second address (how a code module read into the heap becomes code)
     thread storage        0x200 bytes per thread, eight to a page
     shared blocks         memory a service and the game both see (the controls' page, the GPU's command queues)

   What it stands on is Os::Ram: the RAM, the regions it is handed out from, the page table the CPU and the GPU look
   addresses up in, and the areas the loader left when the kernel took over. What every call answers, and in which
   order things are done, follows the emulator's kernel: the game was only ever seen to work against that. */

#include <algorithm>
#include <cstring>
#include <map>
#include <vector>
#include "common/logging/log.h"
#include "core/arm/recomp/os/os_kernel.h"

namespace Os {

namespace {

constexpr u32 Res(u32 description, u32 module, u32 summary, u32 level) {
    return description | module << 10 | summary << 21 | level << 27;
}
constexpr u32 kMisalignedAddress = Res(1009, 6, 7, 28), kMisalignedSize = Res(1010, 6, 7, 28),
              kInvalidCombination = Res(1006, 6, 7, 28), kInvalidAddress = Res(1013, 6, 7, 28),
              kInvalidAddressState = Res(1013, 6, 5, 28), kOutOfHeapMemory = Res(1011, 6, 3, 25),
              kOutOfMemory = Res(1011, 1, 3, 27), kWrongPermission = Res(46, 6, 8, 27),
              kNotImplemented = Res(1012, 6, 7, 28), kInvalidEnumValue = Res(1005, 1, 7, 27);

constexpr u32 kPage = 0x1000, kPageMask = 0xFFF;
constexpr u32 kEnd = 0x40000000; // the game's addresses end here
constexpr u32 kHeap = 0x08000000, kHeapEnd = 0x10000000, kSharedEnd = 0x14000000, kOldLinear = 0x14000000;
constexpr u32 kTls = 0x1FF82000, kTlsSize = 0x200;
constexpr u32 kRamPhysical = 0x20000000; // the RAM's physical address
// permissions: 1 read, 2 write, 4 execute
constexpr u32 kNone = 0, kReadWrite = 3, kDontCare = 0x10000000;
// states, as QueryMemory reports them
enum : u8 { Free = 0, Io = 2, Static = 3, Code = 4, Private = 5, Shared = 6, Continuous = 7, Aliased = 8, AliasData = 9, AliasCode = 10, Locked = 11 };
constexpr u32 kBase = 2; // the region the kernel's own memory and the services' comes from

struct Vma {
    u32 base = 0, size = 0;
    bool free = true;
    u32 permission = kNone;
    u8 state = Free;
    u8* host = nullptr; // the memory behind its first byte

    bool MergesWith(const Vma& next) const {
        if (permission != next.permission || state != next.state || free != next.free) {
            return false;
        }
        return free || host + size == next.host;
    }
};

class OwnSpace;

/// A block of shared memory.
struct Block {
    OwnSpace* space = nullptr;
    bool of_game = false;
    u32 size = 0, permission = 0, other_permission = 0;
    u32 base_address = 0;                         // where in the game's memory it was made from (0: memory of its own)
    std::vector<std::pair<u8*, u32>> backing;     // the memory, in pieces
    u32 held_region = 0, held_offset = 0;         // memory of its own: where in the RAM
    ~Block();
};

class OwnSpace final : public Space {
public:
    OwnSpace(Ram& ram_, const Program* program, SystemPages* pages_) : ram(ram_), pages(pages_), start(ram_.Loaded()) {
        Vma all;
        all.size = kEnd;
        vmas.emplace(0, all);
        if (program) {
            Boot(*program);
            return;
        }
        for (const Ram::Area& area : start.areas) { // what the loader mapped: taken as it is
            const auto carved = Carve(area.base, area.size);
            if (carved.first != 0) {
                LOG_ERROR(Core_ARM11, "os: the loader's area at {:08X} ({:#x} bytes) overlaps another", area.base, area.size);
                continue;
            }
            Vma& vma = carved.second->second;
            vma.free = false;
            vma.permission = area.permission;
            vma.state = static_cast<u8>(area.state);
            vma.host = area.host;
            Merge(carved.second);
        }
        ram.Region(start.region, &region_base, &region_size);
        memory_used = start.memory_used;
        committed = start.used[1];
        tls_pages = start.tls_pages;
        LOG_INFO(Core_ARM11,
                 "os: the recomp's own address space: {} areas from the loader, {:#x} bytes used, linear memory at {:08X}",
                 vmas.size(), memory_used, start.linear_area);
    }

    u8* Mem(u32 addr) override {
        return ram.Mem(addr);
    }
    void ReadBlock(u32 addr, void* out, u32 size) override {
        ram.ReadBlock(addr, out, size);
    }
    void WriteBlock(u32 addr, const void* in, u32 size) override {
        ram.WriteBlock(addr, in, size);
    }
    bool Valid(u32 addr) override {
        return ram.Valid(addr);
    }

    u32 Control(u32* out_addr, u32 addr0, u32 addr1, u32 size, u32 operation, u32 permissions) override {
        constexpr u32 kFreeOp = 1, kCommit = 3, kMap = 4, kUnmap = 5, kProtect = 6, kLinear = 0x10000, kRegionMask = 0xF00;
        if ((addr0 & kPageMask) != 0 || (addr1 & kPageMask) != 0) {
            return kMisalignedAddress;
        }
        if ((size & kPageMask) != 0) {
            return kMisalignedSize;
        }
        operation &= ~kRegionMask;
        if ((permissions & kReadWrite) != permissions) {
            return kInvalidCombination;
        }
        switch (operation & 0xFF) {
        case kFreeOp: {
            u32 result;
            if (addr0 >= kHeap && addr0 < kHeapEnd) {
                result = HeapFree(addr0, size);
            } else if (addr0 >= LinearBase() && addr0 < LinearLimit()) {
                result = LinearFree(addr0, size);
            } else {
                return kInvalidAddress;
            }
            if (result == 0) {
                *out_addr = addr0;
            }
            return result;
        }
        case kCommit:
            return operation & kLinear ? LinearCommit(out_addr, addr0, size, permissions)
                                       : HeapCommit(out_addr, addr0, size, permissions, Private, false);
        case kMap:
            return Alias(addr0, addr1, size, permissions, false);
        case kUnmap:
            return Unalias(addr0, addr1, size, permissions, false);
        case kProtect:
            return ReprotectRange(addr0, size, permissions);
        default:
            LOG_ERROR(Core_ARM11, "os: ControlMemory operation {:08X}", operation);
            return kInvalidCombination;
        }
    }

    u32 Query(u32 addr, Area* area) override {
        auto vma = Find(addr);
        if (vma == vmas.end()) {
            return kInvalidAddress;
        }
        // (neighbours of the same state and permission count as one area, whatever memory is behind them)
        const u32 permission = vma->second.permission;
        const u8 state = vma->second.state;
        auto lower = vma;
        while (lower != vmas.begin()) {
            const auto before = std::prev(lower);
            if (before->second.permission != permission || before->second.state != state) {
                break;
            }
            lower = before;
        }
        auto upper = vma;
        for (auto after = std::next(upper); after != vmas.end(); ++after) {
            if (after->second.permission != permission || after->second.state != state) {
                break;
            }
            upper = after;
        }
        area->base = lower->second.base;
        area->size = upper->second.base + upper->second.size - lower->second.base;
        area->permission = permission;
        area->state = state;
        return 0;
    }

    u32 NewTls() override {
        std::size_t page = 0, slot = 0;
        bool found = false;
        for (page = 0; page < tls_pages.size() && !found; page++) {
            for (slot = 0; slot < 8; slot++) {
                if (!(tls_pages[page] & (1u << slot))) {
                    found = true;
                    break;
                }
            }
            if (found) {
                break;
            }
        }
        if (!found) { // a new page, from the base region
            page = tls_pages.size();
            slot = 0;
            u32 offset = 0;
            if (!ram.TakeLow(kBase, kPage, &offset)) {
                LOG_ERROR(Core_ARM11, "os: no memory for another page of thread storage");
                return 0;
            }
            memory_used += kPage;
            tls_pages.push_back(0);
            MapBacking(kTls + static_cast<u32>(page) * kPage, ram.At(offset), kPage, Locked);
        }
        tls_pages[page] |= static_cast<u8>(1u << slot);
        const u32 addr = kTls + static_cast<u32>(page) * kPage + static_cast<u32>(slot) * kTlsSize;
        const std::vector<u8> zero(kTlsSize, 0);
        ram.WriteBlock(addr, zero.data(), kTlsSize);
        return addr;
    }
    void FreeTls(u32 addr) override {
        const u32 page = (addr - kTls) / kPage, slot = ((addr - kTls) % kPage) / kTlsSize;
        if (page < tls_pages.size()) {
            tls_pages[page] &= static_cast<u8>(~(1u << slot));
        }
    }

    Obj NewBlock(bool of_game, u32 size, u32 permission, u32 other_permission, u32 addr, const char* name, u8** data,
                 u32* result) override {
        auto block = std::make_shared<Block>();
        block->space = this;
        block->of_game = of_game;
        block->size = size;
        block->permission = permission;
        block->other_permission = other_permission;
        *result = 0;
        if (addr == 0) { // memory of its own, in one piece from the bottom of a region
            const u32 region = of_game && start.shared_device_memory ? start.region : kBase;
            u32 offset = 0;
            if (!ram.TakeLow(region, size, &offset)) {
                LOG_ERROR(Core_ARM11, "os: no memory for a shared block of {:#x} bytes ({})", size, name);
                *result = kOutOfMemory;
                return {};
            }
            std::memset(ram.At(offset), 0, size);
            block->backing = {{ram.At(offset), size}};
            block->held_region = region;
            block->held_offset = offset;
            if (of_game) {
                memory_used += size;
            }
        } else { // made of the game's own memory there
            *result = ChangeState(addr, size, Private, kReadWrite, Locked, permission & 7);
            if (*result != 0) {
                return {};
            }
            block->backing = BackingBlocks(addr, size);
        }
        block->base_address = addr;
        if (data) {
            *data = block->backing.empty() ? nullptr : block->backing[0].first;
        }
        return block;
    }
    u32 MapBlock(const Obj& obj, u32 addr, u32 permission, u32 other_permission) override {
        Block& block = *std::static_pointer_cast<Block>(obj);
        const u32 allowed = block.of_game ? block.permission : block.other_permission; // (the game is who maps)
        if (block.base_address == 0 && other_permission != kDontCare) {
            return kInvalidCombination; // memory of its own can only be mapped "don't care"
        }
        if (permission & ~allowed) {
            return kInvalidCombination;
        }
        if (block.base_address != 0 && other_permission == kDontCare) {
            return kInvalidCombination;
        }
        if (other_permission != kDontCare && (block.permission & ~other_permission)) {
            return kWrongPermission;
        }
        if (addr != 0 && (addr < kHeap || addr + block.size >= kSharedEnd)) {
            return kInvalidAddress;
        }
        u32 target = addr;
        if (block.base_address == 0 && target == 0) { // where its RAM shows as linear memory (the old place, always)
            target = block.held_offset + kOldLinear;
        }
        const auto vma = Find(target);
        if (vma == vmas.end() || !vma->second.free || vma->second.base + vma->second.size < target + block.size) {
            return kInvalidAddressState;
        }
        u32 at = target;
        for (const auto& [host, size] : block.backing) {
            const auto mapped = MapBacking(at, host, size, Shared);
            Reprotect(mapped, permission & 7);
            at += size;
        }
        return 0;
    }
    u32 UnmapBlock(const Obj& obj, u32 addr) override {
        return UnmapRange(addr, std::static_pointer_cast<Block>(obj)->size);
    }
    u8* BlockData(const Obj& obj, u32* size) override {
        const auto block = std::static_pointer_cast<Block>(obj);
        if (size) {
            *size = block->size;
        }
        return block->backing.empty() ? nullptr : block->backing[0].first;
    }

    u32 Alias(u32 target, u32 source, u32 size, u32 perm) override {
        return Alias(target, source, size, perm, true);
    }
    u32 Unalias(u32 target, u32 source, u32 size, u32 perm) override {
        return Unalias(target, source, size, perm, true);
    }
    u32 Protect(u32 addr, u32 size, u32 perm) override {
        return ReprotectRange(addr, size, perm);
    }
    bool IsPlain(u32 addr, u32 size) override {
        for (auto vma = Find(addr); vma != vmas.end(); ++vma) {
            if (vma->second.permission != kReadWrite || vma->second.state != Private) {
                return false;
            }
            if (vma->second.base + vma->second.size >= addr + size) {
                return true;
            }
        }
        return false;
    }

    u32 ProcessInfo(u32 type, s64* out) override {
        if (type == 0 || type == 2) { // the memory it uses
            *out = memory_used;
            return *out % kPage != 0 ? kMisalignedSize : 0;
        }
        if (type == 20) { // physical minus virtual address of its linear memory
            *out = static_cast<u32>(kRamPhysical - start.linear_area); // (32 bits: it wraps)
            return 0;
        }
        if (type == 1 || (type >= 3 && type <= 8)) {
            return 0;
        }
        return type >= 21 && type <= 23 ? kNotImplemented : kInvalidEnumValue;
    }
    s64 Limit(u32 resource) override {
        return resource < start.limits.size() ? start.limits[resource] : 0;
    }
    s64 LimitUsed(u32 resource) override {
        return resource == 1 ? committed : resource < start.used.size() ? start.used[resource] : 0;
    }
    u32 ProcessId() override {
        return start.process_id;
    }

    /// A block ended: its memory goes back.
    void Ended(Block& block) {
        if (block.base_address == 0) {
            if (!block.backing.empty()) {
                ram.Give(block.held_region, block.held_offset, block.size);
            }
            if (block.of_game) {
                memory_used -= block.size;
            }
        } else if (block.of_game) {
            ChangeState(block.base_address, block.size, Locked, kNone, Private, kReadWrite);
        }
    }

private:
    using Iter = std::map<u32, Vma>::iterator;

    // ---- a start from the recomp's own loader ----
    struct Seen { // an area, for comparing two starts
        u32 base, size, permission, state;
        bool in_ram;
        u32 offset; // in the RAM
        const u8* host;
        u32 sum;    // of its contents (RAM only)
        bool operator==(const Seen& o) const {
            return base == o.base && size == o.size && permission == o.permission && state == o.state && in_ram == o.in_ram &&
                   (in_ram ? offset == o.offset && sum == o.sum : host == o.host);
        }
    };
    Seen See(u32 base, u32 size, u32 permission, u32 state, u8* host) {
        Seen seen{base, size, permission, state, false, 0, host, 0x811C9DC5};
        seen.in_ram = ram.Holds(host, &seen.offset);
        if (seen.in_ram) {
            for (u32 i = 0; i < size; i++) {
                seen.sum = (seen.sum ^ host[i]) * 0x01000193;
            }
        }
        return seen;
    }
    /// The game's memory as its file says, in the order the 3DS's own loader makes it; then compared, area by area
    /// and byte by byte, with what the emulator's loader had made of the same file.
    void Boot(const Program& p) {
        std::vector<Seen> theirs;
        for (const Ram::Area& a : start.areas) {
            if (a.base < kTls) { // (thread storage comes with the first thread)
                theirs.push_back(See(a.base, a.size, a.permission, a.state, a.host));
            }
        }
        const Ram::Start reference = start;
        ram.Reset();

        start.region = p.region;
        start.linear_area = p.kernel_version < 0x22C ? kOldLinear : 0x30000000;
        start.shared_device_memory = p.shared_device_memory;
        start.tls_pages.clear();
        ram.Region(start.region, &region_base, &region_size);
        // The code: text (read, execute), read-only data, data with the zeroed part after it (read, write)
        u32 at = 0, out = 0;
        const auto segment = [&](const Program::Segment& s, u32 permission, u8 state) {
            if (HeapCommit(&out, s.addr, s.size, permission, state, true) != 0) {
                LOG_CRITICAL(Core_ARM11, "os: no room for the game's code at {:08X} ({:#x} bytes)", s.addr, s.size);
                return;
            }
            u32 done = 0;
            for (const auto& [host, size] : BackingBlocks(s.addr, s.size)) {
                std::memcpy(host, p.image.data() + at + done, size);
                done += size;
            }
            at += s.size;
        };
        segment(p.text, 5, Code);
        segment(p.rodata, 1, Code);
        segment(p.data, kReadWrite, Private);
        // The first thread's stack, ending where the heap's addresses end
        HeapCommit(&out, kHeapEnd - p.stack_size, p.stack_size, kReadWrite, Locked, true);
        // The system's two pages, read-only
        u8 *config = nullptr, *shared = nullptr;
        if (pages) {
            config = pages->Config();
            shared = pages->Shared();
            ram.MapHost(0x1FF80000, kPage, config);
            ram.MapHost(0x1FF81000, kPage, shared);
        } else {
            ram.MapSystemPages(&config, &shared);
        }
        Reprotect(MapBacking(0x1FF80000, config, kPage, Shared), 1);
        Reprotect(MapBacking(0x1FF81000, shared, kPage, Shared), 1);
        // Memory that is not RAM, where the game's file asks for it
        static constexpr struct {
            u32 addr, physical, size;
        } kOther[] = {{0x1F000000, 0x18000000, 0x00F00000},  // video memory (before the next: they overlap)
                      {0x1EC00000, 0x10100000, 0x00400000},  // the hardware's registers (never mapped: asked through services)
                      {0x1FF00000, 0x1FF00000, 0x00080000},  // the sound chip's memory
                      {0x1E800000, 0x1F000000, 0x003E0000}}; // a New 3DS's extra memory
        for (const Program::Mapping& m : p.mappings) {
            if (m.addr + m.size < m.addr) {
                continue;
            }
            for (const auto& other : kOther) {
                if (m.addr < other.addr || m.addr + m.size > other.addr + other.size) {
                    continue;
                }
                if (other.physical != 0x10100000) {
                    // Video memory: all of ours (15 MB, memory.h VRAM_SIZE, the ACNL build's patches D4), not just the
                    // console's 6 MB the game's file asks for, or the game's writes past 0x1F600000 (rootVramB's
                    // extra, which the furniture banks past 48 use) fail as unmapped (2026-11-19).
                    const u32 size = m.addr == 0x1F000000 && other.addr == 0x1F000000 ? other.size : m.size;
                    u8* const host = ram.MapPhysical(m.addr, size, other.physical + (m.addr - other.addr));
                    if (host) {
                        Reprotect(MapBacking(m.addr, host, size, m.flag ? Static : Io), m.read_only ? 1 : kReadWrite);
                    }
                }
                break;
            }
        }
        // What the game may use: an application's limits
        const s64 commit_limit = reference.new_model && p.new_model_mode == 0
                                     ? (p.system_mode == 2 ? 96 : p.system_mode == 3 ? 80 : 64) * 0x100000ll
                                     : region_size;
        start.limits = {0x18, commit_limit, 0x20, 0x20, 0x20, 8, 8, 0x10, 2, p.cpu_limit};
        start.used = {0, committed, 1, 0, 0, 0, 0, 0, 0, p.cpu_share};
        start.memory_used = memory_used;
        // The check against the emulator's loader
        std::vector<Seen> ours;
        for (const auto& [base, vma] : vmas) {
            if (!vma.free) {
                ours.push_back(See(vma.base, vma.size, vma.permission, vma.state, vma.host));
            }
        }
        // (one number for all of it: every area's place, size, rights, place in the RAM and bytes. The same game
        // file gives the same number on every start, with or without the emulator's loader.)
        u32 digest = 0x811C9DC5;
        for (const Seen& a : ours) {
            for (const u32 v : {a.base, a.size, a.permission, a.state, static_cast<u32>(a.in_ram), a.in_ram ? a.offset : 0, a.in_ram ? a.sum : 0}) {
                digest = (digest ^ v) * 0x01000193;
            }
        }
        if (!reference.loaded) { // (no loader ran before this one: nothing to check against)
            LOG_INFO(Core_ARM11,
                     "os: the recomp's own loader made the game's memory: {} areas, {:#x} bytes, checksum {:08X} (the emulator's "
                     "loader did not run)",
                     ours.size(), memory_used, digest);
            return;
        }
        u32 differences = 0;
        const auto differs = [&](const std::string& what) {
            if (differences++ < 12) {
                LOG_ERROR(Core_ARM11, "os: the recomp's loader and the emulator's differ: {}", what);
            }
        };
        if (ours.size() != theirs.size()) {
            differs(fmt::format("{} areas, the emulator's has {}", ours.size(), theirs.size()));
        }
        for (std::size_t i = 0; i < std::min(ours.size(), theirs.size()); i++) {
            if (pages && (ours[i].base == 0x1FF80000 || ours[i].base == 0x1FF81000) && ours[i].base == theirs[i].base &&
                ours[i].size == theirs[i].size) {
                // The system's pages are the recomp's own: what they say must be the same, the clock aside (the
                // counter and the two clock entries of the second page), and the two pages may count as one area
                for (u32 at = 0; at < ours[i].size; at++) {
                    const u32 addr = ours[i].base + at;
                    const bool clock = addr >= 0x1FF81000 && (addr < 0x1FF81004 || (addr >= 0x1FF81020 && addr < 0x1FF81060));
                    if (!clock && ours[i].host[at] != theirs[i].host[at]) {
                        differs(fmt::format("the system's page byte {:08X}: {:02X}, the emulator's {:02X}", addr, ours[i].host[at],
                                            theirs[i].host[at]));
                    }
                }
                continue;
            }
            if (!(ours[i] == theirs[i])) {
                const Seen &a = ours[i], &b = theirs[i];
                differs(fmt::format("area {:08X}+{:x} perm {} state {} ram {} at {:x} sum {:08X}; the emulator's {:08X}+{:x} perm {} "
                                    "state {} ram {} at {:x} sum {:08X}",
                                    a.base, a.size, a.permission, a.state, a.in_ram, a.offset, a.sum, b.base, b.size, b.permission,
                                    b.state, b.in_ram, b.offset, b.sum));
            }
        }
        if (start.region != reference.region || start.linear_area != reference.linear_area ||
            start.shared_device_memory != reference.shared_device_memory) {
            differs(fmt::format("region {} linear {:08X} shared device memory {}; the emulator's {} {:08X} {}", start.region,
                                start.linear_area, start.shared_device_memory, reference.region, reference.linear_area,
                                reference.shared_device_memory));
        }
        if (memory_used + kPage != reference.memory_used) { // (theirs has the first thread's storage already)
            differs(fmt::format("{:#x} bytes used before the first thread, the emulator's {:#x} with it", memory_used,
                                reference.memory_used));
        }
        for (u32 i = 0; i < 10; i++) {
            if (start.limits[i] != reference.limits[i] || start.used[i] != reference.used[i]) {
                differs(fmt::format("resource {}: limit {} used {}; the emulator's {} {}", i, start.limits[i], start.used[i],
                                    reference.limits[i], reference.used[i]));
            }
        }
        if (differences == 0) {
            LOG_INFO(Core_ARM11,
                     "os: the recomp's own loader made the game's memory: {} areas, {:#x} bytes, checksum {:08X}; the same as the "
                     "emulator's loader made (addresses, places in the RAM, every byte, limits)",
                     ours.size(), memory_used, digest);
        }
    }

    u32 LinearBase() const {
        return start.linear_area + region_base;
    }
    u32 LinearLimit() const {
        return LinearBase() + region_size;
    }

    // ---- the list of areas ----
    Iter Find(u32 addr) {
        return addr >= kEnd ? vmas.end() : std::prev(vmas.upper_bound(addr));
    }
    Iter Split(Iter vma, u32 offset) {
        Vma rest = vma->second;
        vma->second.size = offset;
        rest.base += offset;
        rest.size -= offset;
        if (!rest.free) {
            rest.host += offset;
        }
        return vmas.emplace_hint(std::next(vma), rest.base, rest);
    }
    Iter Merge(Iter vma) {
        const Iter next = std::next(vma);
        if (next != vmas.end() && vma->second.MergesWith(next->second)) {
            vma->second.size += next->second.size;
            vmas.erase(next);
        }
        if (vma != vmas.begin()) {
            const Iter before = std::prev(vma);
            if (before->second.MergesWith(vma->second)) {
                before->second.size += vma->second.size;
                vmas.erase(vma);
                vma = before;
            }
        }
        return vma;
    }
    /// The free stretch [base, base + size) as an area of its own. -> (result, the area)
    std::pair<u32, Iter> Carve(u32 base, u32 size) {
        Iter vma = Find(base);
        if (vma == vmas.end()) {
            return {kInvalidAddress, vma};
        }
        if (!vma->second.free) {
            return {kInvalidAddressState, vma};
        }
        const u32 from = base - vma->second.base, to = from + size;
        if (to > vma->second.size) {
            return {kInvalidAddressState, vma};
        }
        if (to != vma->second.size) {
            Split(vma, to);
        }
        if (from != 0) {
            vma = Split(vma, from);
        }
        return {0, vma};
    }
    /// The mapped stretch [target, target + size) as areas of its own (as many as it had). -> (result, the first)
    std::pair<u32, Iter> CarveRange(u32 target, u32 size) {
        const u32 end = target + size;
        Iter first = Find(target);
        if (first == vmas.end() || size == 0 || end < target || end > kEnd) {
            return {kInvalidAddress, first};
        }
        const Iter stop = vmas.lower_bound(end);
        for (Iter i = first; i != stop; ++i) {
            if (i->second.free) {
                return {kInvalidAddressState, first};
            }
        }
        if (target != first->second.base) {
            first = Split(first, target - first->second.base);
        }
        const Iter last = Find(end);
        if (last != vmas.end() && end != last->second.base) {
            Split(last, end - last->second.base);
        }
        return {0, first};
    }
    /// Memory appears at target (it must be free there), read / write, in the given state.
    Iter MapBacking(u32 target, u8* host, u32 size, u8 state) {
        const auto carved = Carve(target, size);
        if (carved.first != 0) {
            LOG_ERROR(Core_ARM11, "os: cannot map {:#x} bytes at {:08X}: the place is taken", size, target);
            return carved.second;
        }
        Vma& vma = carved.second->second;
        vma.free = false;
        vma.permission = kReadWrite;
        vma.state = state;
        vma.host = host;
        u32 offset = 0;
        if (ram.Holds(host, &offset)) {
            ram.Map(target, size, offset);
        }
        return Merge(carved.second);
    }
    Iter Reprotect(Iter vma, u32 permission) { // (the whole area it has become, as the emulator's kernel does it)
        if (vma == vmas.end()) {
            return vma;
        }
        vma->second.permission = permission;
        return Merge(vma);
    }
    u32 ReprotectRange(u32 target, u32 size, u32 permission) {
        auto [result, vma] = CarveRange(target, size);
        if (result != 0) {
            return result;
        }
        const u32 end = target + size;
        while (vma != vmas.end() && vma->second.base < end) {
            vma = std::next(Reprotect(vma, permission));
        }
        return 0;
    }
    u32 ChangeState(u32 target, u32 size, u8 expected_state, u32 expected_permission, u8 new_state, u32 new_permission) {
        const u32 end = target + size;
        const Iter first = Find(target);
        if (first == vmas.end()) {
            return kInvalidAddress;
        }
        const Iter stop = vmas.lower_bound(end);
        for (Iter i = first; i != stop; ++i) {
            if (i->second.state != expected_state || (i->second.permission & expected_permission) != expected_permission) {
                return kInvalidAddressState;
            }
        }
        auto [result, vma] = CarveRange(target, size);
        if (result != 0) {
            return result;
        }
        while (vma != vmas.end() && vma->second.base < end) {
            vma->second.permission = new_permission;
            vma->second.state = new_state;
            vma = std::next(Merge(vma));
        }
        return 0;
    }
    u32 UnmapRange(u32 target, u32 size) {
        auto [result, vma] = CarveRange(target, size);
        if (result != 0) {
            return result;
        }
        const u32 end = target + size;
        while (vma != vmas.end() && vma->second.base < end) {
            Vma& v = vma->second;
            ram.Unmap(v.base, v.size);
            v.free = true;
            v.permission = kNone;
            v.state = Free;
            v.host = nullptr;
            vma = std::next(Merge(vma));
        }
        return 0;
    }
    /// The memory behind [addr, addr + size), piece by piece (empty: not all of it is mapped).
    std::vector<std::pair<u8*, u32>> BackingBlocks(u32 addr, u32 size) {
        std::vector<std::pair<u8*, u32>> blocks;
        u32 at = addr;
        while (at != addr + size) {
            const Iter vma = Find(at);
            if (vma == vmas.end() || vma->second.free) {
                return {};
            }
            const u32 end = std::min(addr + size, vma->second.base + vma->second.size);
            blocks.emplace_back(vma->second.host + (at - vma->second.base), end - at);
            at = end;
        }
        return blocks;
    }

    // ---- the heap, linear memory, aliases ----
    u32 HeapCommit(u32* out_addr, u32 target, u32 size, u32 permission, u8 state, bool anywhere) {
        if ((target < kHeap || target + size > kHeapEnd || target + size < target) && !anywhere) {
            return kInvalidAddress;
        }
        const Iter vma = Find(target);
        if (vma == vmas.end() || !vma->second.free || vma->second.base + vma->second.size < target + size) {
            return kInvalidAddressState;
        }
        const std::vector<Ram::Piece> pieces = ram.TakeHigh(start.region, size);
        if (pieces.empty()) {
            return kOutOfHeapMemory;
        }
        u32 at = target;
        for (const Ram::Piece& piece : pieces) {
            std::memset(ram.At(piece.offset), 0, piece.size);
            const Iter mapped = MapBacking(at, ram.At(piece.offset), piece.size, state);
            Reprotect(mapped, permission);
            at += piece.size;
        }
        memory_used += size;
        committed += size;
        *out_addr = target;
        return 0;
    }
    u32 HeapFree(u32 target, u32 size) {
        if (target < kHeap || target + size > kHeapEnd || target + size < target) {
            return kInvalidAddress;
        }
        if (size == 0) {
            return 0;
        }
        const auto blocks = BackingBlocks(target, size);
        if (blocks.empty()) {
            return kInvalidAddressState;
        }
        for (const auto& [host, block_size] : blocks) {
            u32 offset = 0;
            if (ram.Holds(host, &offset)) {
                ram.Give(start.region, offset, block_size);
            }
        }
        UnmapRange(target, size);
        memory_used -= size;
        committed -= size;
        return 0;
    }
    u32 LinearCommit(u32* out_addr, u32 target, u32 size, u32 permission) {
        u32 offset = 0;
        if (target == 0) {
            if (!ram.TakeLow(start.region, size, &offset)) {
                return kOutOfHeapMemory;
            }
            target = offset + start.linear_area;
        } else {
            if (target < LinearBase() || target + size > LinearLimit() || target + size < target) {
                return kInvalidAddress;
            }
            offset = target - start.linear_area;
            if (!ram.TakeAt(start.region, offset, size)) {
                return kInvalidAddressState;
            }
        }
        std::memset(ram.At(offset), 0, size);
        const Iter mapped = MapBacking(target, ram.At(offset), size, Continuous);
        Reprotect(mapped, permission);
        memory_used += size;
        committed += size;
        *out_addr = target;
        return 0;
    }
    u32 LinearFree(u32 target, u32 size) {
        if (target < LinearBase() || target + size > LinearLimit() || target + size < target) {
            return kInvalidAddress;
        }
        if (size == 0) {
            return 0;
        }
        if (const u32 result = UnmapRange(target, size)) {
            return result;
        }
        ram.Give(start.region, target - start.linear_area, size);
        memory_used -= size;
        committed -= size;
        return 0;
    }
    /// The memory at source also appears at target. The system's way (privileged: the module loader's): the source
    /// is locked away and the target is code; the game's own way: both stay usable.
    u32 Alias(u32 target, u32 source, u32 size, u32 permission, bool privileged) {
        if (!privileged && (source < kHeap || source + size > kHeapEnd || source + size < source)) {
            return kInvalidAddress;
        }
        if (source - target < size || target - source < size) { // they overlap
            if (!privileged) {
                return kInvalidAddressState;
            }
            if (source != target) {
                return kInvalidAddress;
            }
            return ChangeState(source, size, Private, kReadWrite, AliasCode, permission); // in place: only what it is
        }
        const Iter vma = Find(target);
        if (vma == vmas.end() || !vma->second.free || vma->second.base + vma->second.size < target + size) {
            return kInvalidAddressState;
        }
        if (const u32 result = ChangeState(source, size, Private, kReadWrite, privileged ? Locked : Aliased,
                                           privileged ? kNone : kReadWrite)) {
            return result;
        }
        u32 at = target;
        for (const auto& [host, block_size] : BackingBlocks(source, size)) {
            const Iter mapped = MapBacking(at, host, block_size, privileged ? AliasCode : AliasData);
            Reprotect(mapped, permission);
            at += block_size;
        }
        return 0;
    }
    u32 Unalias(u32 target, u32 source, u32 size, u32 permission, bool privileged) {
        if (!privileged && (source < kHeap || source + size > kHeapEnd || source + size < source)) {
            return kInvalidAddress;
        }
        if (source - target < size || target - source < size) {
            if (!privileged) {
                return kInvalidAddressState;
            }
            if (source != target) {
                return kInvalidAddress;
            }
            return ChangeState(source, size, AliasCode, kNone, Private, permission);
        }
        if (const u32 result = UnmapRange(target, size)) {
            return result;
        }
        return ChangeState(source, size, privileged ? Locked : Aliased, kNone, Private, permission);
    }

    Ram& ram;
    SystemPages* pages;
    Ram::Start start;
    std::map<u32, Vma> vmas; // by base address: every address up to kEnd is in exactly one
    u32 region_base = 0, region_size = 0;
    s64 memory_used = 0, committed = 0;
    std::vector<u8> tls_pages;
};

Block::~Block() {
    space->Ended(*this);
}

} // namespace

std::unique_ptr<Space> MakeSpace(Ram& ram, const Program* program, SystemPages* pages) {
    return std::make_unique<OwnSpace>(ram, program, pages);
}

} // namespace Os
