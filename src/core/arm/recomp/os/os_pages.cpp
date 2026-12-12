// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The recomp's own copies of the two pages of memory the 3DS's kernel shows every program, read-only, at fixed
   addresses (Os::SystemPages, os_kernel.h):

     0x1FF80000  what the system is: kernel and firmware versions, how the RAM is split
     0x1FF81000  what changes: the clock, the 3D slider and light, the battery, the wireless state

   The clock is how the game knows the date and time: an entry says "at CPU tick T it was this many milliseconds
   since 1900", and the game counts on from there by itself; the kernel writes a fresh entry every hour, into the
   one of two the game is not reading. Where the time starts is the player's setting (the PC's clock, or a fixed
   time, with an offset). */

#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <vector>
#include "common/file_util.h"
#include "common/logging/log.h"
#include "core/arm/recomp/os/os_kernel.h"

namespace Os {

namespace {

constexpr s64 kClock = 268111856; // CPU ticks a second

void Put32(u8* page, u32 at, u32 v) {
    std::memcpy(page + at, &v, 4);
}
void Put64(u8* page, u32 at, u64 v) {
    std::memcpy(page + at, &v, 8);
}

class Pages final : public SystemPages {
public:
    Pages(Machine& machine_, const PagesConfig& config) : m(machine_) {
        // What the system is (the values of firmware 11.17)
        u8* const c = config_page;
        c[0x02] = 0x3A; // kernel version 2.58
        c[0x03] = 0x02;
        Put64(c, 0x08, 0x0004013000008002); // the title that starts programs
        Put32(c, 0x10, 2);
        c[0x14] = 1; // a retail console
        c[0x16] = 1;
        Put32(c, 0x18, 0x0000F450); // the SDK the system was built with
        Put32(c, 0x30, config.memory_mode);
        Put32(c, 0x40, config.app_memory);
        Put32(c, 0x44, config.system_memory);
        Put32(c, 0x48, config.base_memory);
        c[0x62] = 0x3A; // firmware version 2.58
        c[0x63] = 0x02;
        Put32(c, 0x64, 2);
        Put32(c, 0x68, 0x0000F450);
        Put32(c, 0x80, 0x00F00000); // video memory
        // What changes
        u8* const s = shared_page;
        s[0x04] = 1;    // production hardware
        s[0x85] = 0x17; // the battery: full, on the adapter, charging
        s[0x86] = 1;
        s[0x66] = 3; // wireless: the best signal, connected
        s[0x67] = 2;
        SetSlider3d(config.slider_3d);
        ReadMac(config.mac_file);
        // When the clock starts
        if (config.fixed_clock) {
            init_time_s = config.fixed_time;
        } else {
            auto now = std::chrono::system_clock::now();
            const std::time_t t = std::chrono::system_clock::to_time_t(now);
            const std::tm* const local = std::localtime(&t);
            if (local && local->tm_isdst > 0) {
                now += std::chrono::hours(1);
            }
            now += std::chrono::seconds(config.clock_offset);
            init_time_s = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
        }
        UpdateTime(0);
    }

    u8* Config() override {
        return config_page;
    }
    u8* Shared() override {
        return shared_page;
    }
    void SetLed3d(u8 state) override {
        shared_page[0x84] = state;
    }
    void SetSlider3d(float value) override {
        std::memcpy(shared_page + 0x80, &value, 4);
    }

private:
    /// Milliseconds since 1900, as the game is told: the start time plus the emulated time since.
    u64 Now() const {
        // (whole seconds and the rest apart: ticks * 1000000 ran over 64 bits after 19 hours of play, and the game's
        // clock jumped back 19 hours: 2026-11-28)
        const u64 ticks = m.GlobalTicks();
        const u64 hz = static_cast<u64>(kClock);
        const s64 now_ms = init_time_s * 1000 + static_cast<s64>(ticks / hz * 1000 + ticks % hz * 1000 / hz);
        std::tm epoch{};
        epoch.tm_mday = 1;
        epoch.tm_year = 100; // 1 January 2000, in the PC's time zone
        const s64 epoch_ms = static_cast<s64>(std::mktime(&epoch)) * 1000;
        return 3155673600000ull + (now_ms > epoch_ms ? static_cast<u64>(now_ms - epoch_ms) : 0);
    }
    void UpdateTime(s64 late) {
        u32 counter;
        std::memcpy(&counter, shared_page, 4);
        u8* const entry = shared_page + (counter % 2 ? 0x20 : 0x40);
        Put64(entry, 0x00, Now());
        Put64(entry, 0x08, m.Ticks());
        Put64(entry, 0x10, kClock);
        Put64(entry, 0x18, 0);
        Put32(shared_page, 0, counter + 1);
        m.AfterOn(0, kClock * 3600 - late, [this](s64 late_now) { UpdateTime(late_now); }); // every hour
    }
    /// The console's wireless address: "40:D2:8A:E7:56:9A" in a file of the user's folder.
    void ReadMac(const std::string& path) {
        FileUtil::IOFile file(path, "rb");
        if (!file.IsOpen() || file.GetSize() > 100) {
            return;
        }
        std::string text(static_cast<std::size_t>(file.GetSize()), '\0');
        file.ReadBytes(text.data(), text.size());
        unsigned b[6];
        if (std::sscanf(text.c_str(), "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) == 6) {
            for (int i = 0; i < 6; i++) {
                shared_page[0x60 + i] = static_cast<u8>(b[i]);
            }
        }
    }

    Machine& m;
    // (two blocks of their own: side by side they would count as one area of the game's memory)
    std::vector<u8> config_block = std::vector<u8>(0x1000, 0), shared_block = std::vector<u8>(0x1000, 0);
    u8* const config_page = config_block.data();
    u8* const shared_page = shared_block.data();
    s64 init_time_s = 0;
};

} // namespace

std::unique_ptr<SystemPages> MakePages(Machine& machine, const PagesConfig& config) {
    return std::make_unique<Pages>(machine, config);
}

} // namespace Os
