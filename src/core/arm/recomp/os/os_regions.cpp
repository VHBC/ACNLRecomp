// Copyright 2014-2024 Citra Emulator Project / Azahar Emulator Project / 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* Which RAM is handed out (Os::Regions, os_kernel.h): the three regions a 3DS's kernel splits the RAM into (the
   application's, the system's, the base), each a set of free stretches. Where a request lands is something the game
   sees (linear memory has the RAM's own offsets as its addresses), so the rules are the emulator's
   (hle/kernel/memory.cpp), kept as they are: the heap takes from the top, in as many pieces as it needs; linear
   memory takes the lowest stretch that fits. */

#include <boost/icl/interval_set.hpp>
#include "common/assert.h"
#include "core/arm/recomp/os/os_kernel.h"

namespace Os {

namespace {

using IntervalSet = boost::icl::interval_set<u32>;
using Interval = IntervalSet::interval_type;

// By the console's memory mode: the application's, the system's and the base region's sizes
constexpr u32 kSizes[8][3] = {
    {0x04000000, 0x02C00000, 0x01400000}, // 0: a 3DS, the usual
    {0, 0, 0},                            // 1: unused
    {0x06000000, 0x00C00000, 0x01400000}, // 2
    {0x05000000, 0x01C00000, 0x01400000}, // 3
    {0x04800000, 0x02400000, 0x01400000}, // 4
    {0x02000000, 0x04C00000, 0x01400000}, // 5
    {0x07C00000, 0x06400000, 0x02000000}, // 6: a New 3DS, the usual
    {0x0B200000, 0x02E00000, 0x02000000}, // 7
};

} // namespace

struct Regions::Impl {
    struct One {
        u32 base = 0, size = 0, used = 0;
        IntervalSet free_blocks;
    };
    One regions[3];
};

Regions::Regions(u32 memory_mode) : impl(std::make_unique<Impl>()) {
    u32 base = 0;
    for (int i = 0; i < 3; i++) {
        Impl::One& r = impl->regions[i];
        r.base = base;
        r.size = kSizes[memory_mode & 7][i];
        r.free_blocks.insert(Interval::right_open(base, base + r.size));
        base += r.size;
    }
}

Regions::~Regions() = default;

void Regions::Region(u32 region, u32* base, u32* size) {
    *base = impl->regions[region].base;
    *size = impl->regions[region].size;
}

std::vector<Ram::Piece> Regions::TakeHigh(u32 region, u32 size) {
    Impl::One& r = impl->regions[region];
    IntervalSet result;
    u32 rest = size;
    // Try allocating from the higher address
    for (auto iter = r.free_blocks.rbegin(); iter != r.free_blocks.rend(); ++iter) {
        if (iter->upper() - iter->lower() >= rest) {
            // Requested size is fulfilled with this block
            result += Interval(iter->upper() - rest, iter->upper());
            rest = 0;
            break;
        }
        result += *iter;
        rest -= iter->upper() - iter->lower();
    }
    if (rest != 0) {
        // There is no enough free space
        return {};
    }
    r.free_blocks -= result;
    r.used += size;
    std::vector<Ram::Piece> pieces;
    for (const auto& interval : result) {
        pieces.push_back({interval.lower(), interval.upper() - interval.lower()});
    }
    return pieces;
}

bool Regions::TakeLow(u32 region, u32 size, u32* offset) {
    Impl::One& r = impl->regions[region];
    // Find the first sufficient continuous block from the lower address
    for (const auto& interval : r.free_blocks) {
        if (interval.upper() - interval.lower() >= size) {
            const Interval allocated(interval.lower(), interval.lower() + size);
            *offset = allocated.lower();
            r.free_blocks -= allocated;
            r.used += size;
            return true;
        }
    }
    // No sufficient block found
    return false;
}

bool Regions::TakeAt(u32 region, u32 offset, u32 size) {
    Impl::One& r = impl->regions[region];
    const Interval interval(offset, offset + size);
    if (!boost::icl::contains(r.free_blocks, interval)) {
        // The requested range is already allocated
        return false;
    }
    r.free_blocks -= interval;
    r.used += size;
    return true;
}

void Regions::Give(u32 region, u32 offset, u32 size) {
    Impl::One& r = impl->regions[region];
    const Interval interval(offset, offset + size);
    ASSERT(!boost::icl::intersects(r.free_blocks, interval)); // must be allocated blocks
    r.free_blocks += interval;
    r.used -= size;
}

} // namespace Os
