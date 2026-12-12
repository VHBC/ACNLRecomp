// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* APT, the applet manager: how a 3DS program is told about the world outside it (it has been started, the HOME
   button, the lid, a system applet on top) and takes turns with the system's applets on the screens.

   On a PC the game is the only thing running: it registers, is "woken up" once (the parameter every application
   gets at its start), and from then on nothing interrupts it. The system applets it can call up (the Mii picker,
   the error screen, the HOME menu) are not here yet: the commands for them answer "unknown" and are logged. */

#include <cstring>
#include "common/logging/log.h"
#include "core/arm/recomp/os/os.h"

namespace Os {

namespace {

// results of the applet module (51), status (25)
constexpr u32 kNoParameter = 0xC8A0CFEF;      // 1007 no data, invalid state
constexpr u32 kAlreadyRegistered = 0xC8A0CFFC; // 1020 already exists, invalid state
constexpr u32 kNoSuchApplet = 0xC880CFFA;     // 1018 not found
constexpr u32 kApplication = 0x300;           // the applet ID of the running application
constexpr u32 kWakeup = 1;                    // the parameter's signal: "you have been started"

class Apt final : public Service {
public:
    explicit Apt(Host& os) {
        lock = os.NewMutex(false, "APT lock");
        notification_event = os.NewEvent(Reset::OneShot, "APT notification");
        parameter_event = os.NewEvent(Reset::OneShot, "APT parameter");
    }

    void Handle(Request& r) override {
        u32* const c = r.cmd;
        switch (r.Command()) {
        case 0x0001: { // GetLockHandle (attributes): the mutex the game's APT calls take turns with
            const u32 attributes = c[1];
            r.Answer(3, 2);
            c[2] = attributes;
            c[3] = 0; // the power button's state
            c[4] = CopyHandles(1);
            c[5] = r.os.Give(lock);
            break;
        }
        case 0x0002: { // Initialize (applet ID, attributes): the game's two events; its start is announced
            if (initialized) {
                r.Answer(1, 0, kAlreadyRegistered);
                break;
            }
            initialized = registered = true;
            has_parameter = true;
            parameter = {0, kWakeup, {}};
            r.os.Signal(parameter_event);
            r.Answer(1, 3);
            c[2] = CopyHandles(2);
            c[3] = r.os.Give(notification_event);
            c[4] = r.os.Give(parameter_event);
            break;
        }
        case 0x0003: // Enable (attributes)
            registered = true;
            r.Answer(1, 0);
            break;
        case 0x0009: // IsRegistered (applet ID)
            r.Answer(2, 0);
            c[2] = c[1] == kApplication && registered;
            break;
        case 0x000B: // InquireNotification (applet ID): what the notification event was about (0: nothing)
            if (c[1] != kApplication || !registered) {
                r.Answer(1, 0, kNoSuchApplet);
                break;
            }
            r.Answer(2, 0);
            c[2] = notification;
            notification = 0;
            break;
        case 0x000D:   // ReceiveParameter (applet ID, buffer size): the waiting parameter, taken
        case 0x000E: { // GlanceParameter: the same, left waiting
            const u32 app = c[1], room = c[2];
            if (!has_parameter) {
                r.Answer(1, 0, kNoParameter);
                break;
            }
            if (app != kApplication) {
                r.Answer(1, 0, kNoSuchApplet);
                break;
            }
            const u32 size = static_cast<u32>(parameter.data.size()) < room ? static_cast<u32>(parameter.data.size()) : room;
            std::vector<u8> data = parameter.data;
            data.resize(room); // (the buffer always comes back at its full size)
            const u32 addr = r.StaticAddr(0, nullptr);
            if (addr && room) {
                r.os.WriteBlock(addr, data.data(), room);
            }
            const u32 sender = parameter.sender, signal = parameter.signal;
            if (r.Command() == 0x000D) {
                has_parameter = false;
            }
            r.Answer(4, 4);
            c[2] = sender;
            c[3] = signal;
            c[4] = size;
            c[5] = MoveHandles(1);
            c[6] = 0; // (no object comes with a wake-up)
            c[7] = StaticBuffer(room, 0);
            c[8] = addr;
            break;
        }
        case 0x003E: // ReplySleepQuery (applet ID, the answer)
        case 0x003F: // ReplySleepNotificationComplete (applet ID)
        case 0x0043: // NotifyToWait (applet ID)
            r.Answer(1, 0);
            break;
        case 0x004B: { // AppletUtility (which, input size, output size; the input): nothing to do; utility 6 answers 1
            const u32 which = c[1], out_size = c[3];
            std::vector<u8> out(out_size, 0);
            if (which == 6 && out_size) {
                out[0] = 1;
            }
            const u32 addr = r.StaticAddr(0, nullptr);
            if (addr && out_size) {
                r.os.WriteBlock(addr, out.data(), out_size);
            }
            r.Answer(2, 2);
            c[2] = 0; // the utility's own result
            c[3] = StaticBuffer(out_size, 0);
            c[4] = addr;
            break;
        }
        case 0x004F: // SetAppCpuTimeLimit (1, percent): how much of the second core the game's threads there may use
            r.Answer(1, 0, r.os.SetAppCpuLimit(c[2]));
            break;
        case 0x0050: { // GetAppCpuTimeLimit (1)
            u32 percent = 0;
            const u32 result = r.os.AppCpuLimit(&percent);
            r.Answer(2, 0, result);
            c[2] = percent;
            break;
        }
        case 0x0055: // SetScreenCapturePostPermission (permission)
            capture_permission = c[1] & 0xF;
            r.Answer(1, 0);
            break;
        case 0x0056: // GetScreenCapturePostPermission
            r.Answer(2, 0);
            c[2] = capture_permission;
            break;
        case 0x0101: // GetTargetPlatform: 0 the old 3DS, 1 the New 3DS
        case 0x0102: // CheckNew3DS
            r.Answer(2, 0);
            c[2] = r.os.NewModel();
            break;
        default:
            Unknown(r, "APT");
        }
    }

private:
    struct Parameter {
        u32 sender, signal;
        std::vector<u8> data;
    };
    Obj lock, notification_event, parameter_event;
    bool initialized = false, registered = false, has_parameter = false;
    Parameter parameter{};
    u32 notification = 0, capture_permission = 0;
};

} // namespace

std::shared_ptr<Service> MakeApt(Host& os) { // (the same one under its three names: APT:A, APT:U, APT:S)
    static std::weak_ptr<Service> made;
    static Host* made_for;
    std::shared_ptr<Service> apt = made_for == &os ? made.lock() : nullptr;
    if (!apt) {
        apt = std::make_shared<Apt>(os);
        made = apt;
        made_for = &os;
    }
    return apt;
}

} // namespace Os
