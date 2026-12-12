// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* srv:, the service manager: the one port the game knows by name. It asks here for a session with every other
   service ("fs:USER", "gsp::Gpu", ...). */

#include <cstring>
#include <string>
#include "common/logging/log.h"
#include "core/arm/recomp/os/os.h"

namespace Os {

namespace {

constexpr u32 kInvalidNameSize = 0xD9006405, kNameContainsNul = 0xD9006407;

class Srv final : public Service {
public:
    void Handle(Request& r) override {
        u32* const c = r.cmd;
        switch (r.Command()) {
        case 0x0001: // RegisterClient (the calling process)
            r.Answer(1, 0);
            break;
        case 0x0002: // EnableNotification -> a semaphore that counts the system's notifications (there are none)
            notifications = r.os.NewSemaphore(0, 16, "srv: notifications");
            r.Answer(1, 2);
            c[2] = CopyHandles(1);
            c[3] = r.os.Give(notifications);
            break;
        case 0x0005: { // GetServiceHandle (the name: 8 bytes, its length, flags) -> a session with it
            char bytes[8];
            std::memcpy(bytes, &c[1], 8);
            const u32 length = c[3];
            if (length == 0 || length > 8) {
                r.Answer(1, 0, kInvalidNameSize);
                break;
            }
            const std::string name(bytes, length);
            if (name.find('\0') != std::string::npos) {
                r.Answer(1, 0, kNameContainsNul);
                break;
            }
            u32 result = 0;
            const Obj session = r.os.Connect(name, &result);
            if (!session) {
                r.Answer(1, 0, result);
                break;
            }
            r.Answer(1, 2);
            c[2] = MoveHandles(1);
            c[3] = r.os.Give(session);
            break;
        }
        case 0x0009: // Subscribe (a notification)
        case 0x000A: // Unsubscribe
        case 0x000C: // PublishToSubscriber (a notification, flags)
            r.Answer(1, 0);
            break;
        case 0x000B: // ReceiveNotification -> which
            r.Answer(2, 0);
            c[2] = 0;
            break;
        default:
            Unknown(r, "srv:");
        }
    }

private:
    Obj notifications;
};

} // namespace

std::shared_ptr<Service> MakeSrv(Host&) {
    return std::make_shared<Srv>();
}

} // namespace Os
