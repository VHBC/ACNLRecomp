// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The small services: the ones the game only tells things to, or asks for something there is none of on a PC
   (background downloads, the step counter, StreetPass, the friend list, the microphone). Each answers what the
   emulator's own service answers (compared word for word: os_census.h), nothing more. */

#include <cstring>
#include "common/logging/log.h"
#include "core/arm/recomp/os/os.h"

namespace Os {

void Service::Unknown(Request& r, const char* service) {
    static u32 seen[64];
    static int count;
    const u32 key = r.cmd[0];
    bool known = false;
    for (int i = 0; i < count; i++) {
        known |= seen[i] == key;
    }
    if (!known) {
        if (count < 64) {
            seen[count++] = key;
        }
        LOG_ERROR(Core_ARM11, "os: {} has no command {:04X} yet (header {:08X}, first words {:08X} {:08X} {:08X})", service,
                  r.Command(), r.cmd[0], r.cmd[1], r.cmd[2], r.cmd[3]);
    }
    // Answered as the emulator answers a command it has not: "fine", with nothing more. Most callers carry on, which
    // has kept games going there; the log line above says what to write.
    r.Answer(1, 0);
}

namespace {

/// ndm:u, the network daemon manager (background downloads, StreetPass scanning): the game switches the daemons
/// off and on around what it does. There are none.
class Ndm final : public Service {
public:
    void Handle(Request& r) override {
        switch (r.Command()) {
        case 0x0006: // SuspendDaemons (which)
        case 0x0007: // ResumeDaemons (which)
        case 0x0014: // OverrideDefaultDaemons (which)
        case 0x0008: // SuspendScheduler (how)
        case 0x0009: // ResumeScheduler
        case 0x0016: // ResetDefaultDaemons
        case 0x0001: // EnterExclusiveState (which, the calling process)
        case 0x0002: // LeaveExclusiveState (the calling process)
            r.Answer(1, 0);
            break;
        default:
            Unknown(r, "ndm:u");
        }
    }
};

/// ptm:u, power and the step counter. A PC has no battery to run down and counts no steps.
class Ptm final : public Service {
public:
    void Handle(Request& r) override {
        switch (r.Command()) {
        case 0x0005: // GetAdapterState: plugged in
            r.Answer(2, 0);
            r.cmd[2] = 1;
            break;
        case 0x0006: // GetShellState: open
            r.Answer(2, 0);
            r.cmd[2] = 1;
            break;
        case 0x0007: // GetBatteryLevel: full (5)
            r.Answer(2, 0);
            r.cmd[2] = 5;
            break;
        case 0x0008: // GetBatteryChargeState: not charging
            r.Answer(2, 0);
            r.cmd[2] = 0;
            break;
        case 0x0009: // GetPedometerState: not counting
            r.Answer(2, 0);
            r.cmd[2] = 0;
            break;
        case 0x000C: // GetTotalStepCount
            r.Answer(2, 0);
            r.cmd[2] = 0;
            break;
        default:
            Unknown(r, "ptm:u");
        }
    }
};

/// cecd:u, StreetPass. The game looks into its StreetPass box at the start; there is none.
class Cecd final : public Service {
public:
    void Handle(Request& r) override {
        switch (r.Command()) {
        case 0x0012: { // OpenAndRead (size, title, path type, open flags; calling process; a buffer to fill): no such file
            const u32 descriptor = r.cmd[7], addr = r.cmd[8];
            r.Answer(2, 2, 0xC8810BEF);
            r.cmd[2] = 0; // bytes read
            r.cmd[3] = descriptor;
            r.cmd[4] = addr;
            break;
        }
        default:
            Unknown(r, "cecd:u");
        }
    }
};

/// frd:u, the friend list. Nobody is online and the list is empty.
class Frd final : public Service {
public:
    void Handle(Request& r) override {
        switch (r.Command()) {
        case 0x0032: // SetClientSdkVersion (version; calling process)
        case 0x0021: // SetNotificationMask (mask)
            r.Answer(1, 0);
            break;
        case 0x0001: // HasLoggedIn
        case 0x0002: // IsOnline
            r.Answer(2, 0);
            r.cmd[2] = 0;
            break;
        case 0x0005: // GetMyFriendKey: principal id, padding, the friend code (all zero: none)
            r.Answer(5, 0);
            r.cmd[2] = r.cmd[3] = r.cmd[4] = r.cmd[5] = 0;
            break;
        case 0x0008: // GetMyPresence: a presence record of 0x12C bytes, empty
            Fill(r, 0x12C, 1);
            break;
        case 0x0011: { // GetFriendKeyList (from, how many): none, and room for that many keys of 16 bytes, empty
            const u32 count = r.cmd[2];
            Fill(r, count * 16, 2);
            break;
        }
        default:
            Unknown(r, "frd:u");
        }
    }

private:
    /// Answers with `size` zero bytes in the game's receive buffer 0, after `normal` words (the result; then, with
    /// 2, a count of zero).
    static void Fill(Request& r, u32 size, u32 normal) {
        u32 room = 0;
        const u32 addr = r.StaticAddr(0, &room);
        std::vector<u8> zero(size, 0);
        if (addr && size) {
            r.os.WriteBlock(addr, zero.data(), size);
        }
        r.Answer(normal, 2);
        if (normal == 2) {
            r.cmd[2] = 0;
        }
        r.cmd[normal + 1] = StaticBuffer(size, 0);
        r.cmd[normal + 2] = addr;
    }
};

/// mic:u, the microphone. The game sets it up (it listens for blowing in a few places); nothing is ever heard.
class Mic final : public Service {
public:
    void Handle(Request& r) override {
        switch (r.Command()) {
        case 0x0001: // MapSharedMem (size; a block of the game's memory to record into)
            shared = r.os.Take(r.cmd[3]);
            r.Answer(1, 0);
            break;
        case 0x0002: // UnmapSharedMem
            shared.reset();
            r.Answer(1, 0);
            break;
        case 0x0003: // StartSampling (encoding, rate, offset, size, loop)
        case 0x0004: // AdjustSampling (rate)
        case 0x0005: // StopSampling
        case 0x0008: // SetGain (gain)
        case 0x000A: // SetPower (on)
        case 0x000D: // SetClamp (on)
        case 0x000F: // SetAllowShellClosed (on)
        case 0x0010: // SetClientVersion (version)
            if (r.Command() == 0x0008) {
                gain = static_cast<u8>(r.cmd[1]);
            } else if (r.Command() == 0x000A) {
                power = static_cast<u8>(r.cmd[1]);
            }
            r.Answer(1, 0);
            break;
        case 0x0006: // IsSampling
            r.Answer(2, 0);
            r.cmd[2] = 0;
            break;
        case 0x0007: // GetBufferFullEvent
            if (!full) {
                full = r.os.NewEvent(Reset::OneShot, "mic:u buffer full");
            }
            r.Answer(1, 2);
            r.cmd[2] = CopyHandles(1);
            r.cmd[3] = r.os.Give(full);
            break;
        case 0x0009: // GetGain
            r.Answer(2, 0);
            r.cmd[2] = gain;
            break;
        case 0x000B: // GetPower
            r.Answer(2, 0);
            r.cmd[2] = power;
            break;
        case 0x000E: // GetClamp
            r.Answer(2, 0);
            r.cmd[2] = 0;
            break;
        default:
            Unknown(r, "mic:u");
        }
    }

private:
    Obj shared, full;
    u8 gain = 0, power = 0;
};

} // namespace

std::shared_ptr<Service> MakeNdm(Host&) {
    return std::make_shared<Ndm>();
}
std::shared_ptr<Service> MakePtm(Host&) {
    return std::make_shared<Ptm>();
}
std::shared_ptr<Service> MakeCecd(Host&) {
    return std::make_shared<Cecd>();
}
std::shared_ptr<Service> MakeFrd(Host&) {
    return std::make_shared<Frd>();
}
std::shared_ptr<Service> MakeMic(Host&) {
    return std::make_shared<Mic>();
}

} // namespace Os
