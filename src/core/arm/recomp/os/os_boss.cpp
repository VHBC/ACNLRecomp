// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* boss:U, SpotPass: downloads the console fetches in the background (the game looks for new items and letters from
   Nintendo when a town loads). Nothing is ever downloaded here: the game finds no tasks and no data, which is what
   it found on the emulator's service with an empty SpotPass store. */

#include "common/logging/log.h"
#include "core/arm/recomp/os/os.h"

namespace Os {

namespace {

constexpr u32 kTaskNotFound = 0xC8A0F833;

class Boss final : public Service {
public:
    void Handle(Request& r) override {
        u32* const c = r.cmd;
        switch (r.Command()) {
        case 0x0001: // InitializeSession (the program's ID; the calling process)
            r.Answer(1, 0);
            break;
        case 0x0004: // GetStorageInfo
            r.Answer(2, 0);
            c[2] = 0;
            break;
        case 0x0009: // SetOptoutFlag (the player does not want SpotPass)
            optout = static_cast<u8>(c[1]);
            r.Answer(1, 0);
            break;
        case 0x000A: // GetOptoutFlag
            r.Answer(2, 0);
            c[2] = optout;
            break;
        case 0x000C: { // UnregisterTask (the task name's size, ?; the name): there is no such task
            const u32 descriptor = c[3], addr = c[4];
            r.Answer(1, 2, kTaskNotFound);
            c[2] = descriptor;
            c[3] = addr;
            break;
        }
        case 0x0010: { // GetNsDataIdList (filter, room, from; a buffer for the IDs of what was downloaded): nothing
            const u32 descriptor = c[5], addr = c[6];
            r.Answer(3, 2);
            c[2] = 0; // how many
            c[3] = 0;
            c[4] = descriptor;
            c[5] = addr;
            break;
        }
        case 0x0018: { // UpdateTaskCount (the task name's size, a count; the name)
            const u32 descriptor = c[3], addr = c[4];
            r.Answer(1, 2);
            c[2] = descriptor;
            c[3] = addr;
            break;
        }
        case 0x001B: { // GetTaskServiceStatus (the task name's size; the name)
            const u32 descriptor = c[2], addr = c[3];
            r.Answer(2, 2);
            c[2] = 1;
            c[3] = descriptor;
            c[4] = addr;
            break;
        }
        default:
            Unknown(r, "boss:U");
        }
    }

private:
    u8 optout = 0;
};

} // namespace

std::shared_ptr<Service> MakeBoss(Host&) {
    return std::make_shared<Boss>();
}

} // namespace Os
