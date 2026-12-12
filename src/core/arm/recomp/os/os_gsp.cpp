// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* gsp::Gpu, the graphics service: how the game reaches the GPU. The game shares a page of memory with it, with

     0x000 + 0x40 x thread   an interrupt queue per client thread: u8 first, u8 count, u8 error, u8 flags (bit 0:
                             no vertical blanks), u32 missed top blanks, u32 missed bottom blanks, u8 slots[0x34];
     0x200 + 0x40 x (2 x thread + screen)   the next frame buffer of a screen: u8 which of the two, u8 dirty, then two
                             frame buffer records of 7 words at +4 and +0x20;
     0x800 + 0x200 x thread  the GX command queue: u32 {first, count, status, stop}, then at +0x20 fifteen commands
                             of 0x20 bytes (draw a command list, fill memory, transfer / copy to a frame buffer...),

   queues commands and asks for them to be run (TriggerCmdReqQueue), and is told of the GPU's interrupts (a command
   list is done, a transfer is done, a screen's vertical blank) through the queue and an event it waits on.

   The GPU itself is Os::Gfx's business (os.h): this file is the service around it. */

#include <cstring>
#include <map>
#include "common/logging/log.h"
#include "core/arm/recomp/os/os.h"

namespace Os {

namespace {

// results of the graphics module (10)
constexpr u32 kFirstInitialization = 0x00002A07; // 519, a success: what the first registration answers
constexpr u32 kAlreadyDone = 0x00002BEB;         // 1003, a success: the game has the screens already
constexpr u32 kBusy = 0xC8402BF0;                // 1008, would block: another client has them
constexpr u32 kRegsOutOfRange = 0xE0E02A01;      // 513: a register address out of range or not on a word
constexpr u32 kRegsMisaligned = 0xE0E02BF2;      // 1010: a size that is not whole words
constexpr u32 kRegsTooMany = 0xE0E02BEC;         // 1004: more than 0x80 bytes of registers at once
constexpr u32 kNone = 0xFFFFFFFF;
constexpr u32 kThreads = 4;
enum Interrupt : u32 { PSC0, PSC1, PDC0, PDC1, PPF, P3D, DMA };

class Gsp final : public Service {
public:
    explicit Gsp(Host& os_) : os(os_) {
        shared = os.NewShared(0x1000, 3, 3, 0, "gsp::Gpu shared memory", &mem);
    }

    void Connected(const void* session) override {
        Client client;
        for (u32 id = 0; id < kThreads; id++) {
            if (!used[id]) {
                client.thread = id;
                break;
            }
        }
        used[client.thread] = true;
        clients[session] = client;
    }
    void Disconnected(const void* session) override {
        const auto it = clients.find(session);
        if (it == clients.end()) {
            return;
        }
        if (rights == it->second.thread) {
            rights = kNone;
        }
        used[it->second.thread] = false;
        clients.erase(it);
    }

    void Handle(Request& r) override {
        u32* const c = r.cmd;
        Gfx& gpu = os.Graphics();
        Client& client = clients[r.session];
        switch (r.Command()) {
        case 0x0001: { // WriteHWRegs (register offset, size; the values)
            const u32 offset = c[1], size = c[2], addr = c[4];
            const u32 result = CheckRegs(offset, size);
            if (result == kOk) {
                std::vector<u32> values(size / 4);
                os.ReadBlock(addr, values.data(), size);
                for (u32 i = 0; i < size / 4; i++) {
                    gpu.WriteReg(offset + 4 * i, values[i]);
                }
            }
            r.Answer(1, 0, result);
            break;
        }
        case 0x0002: { // WriteHWRegsWithMask (register offset, size; the values; the masks)
            const u32 offset = c[1], size = c[2], addr = c[4], mask_addr = c[6];
            const u32 result = CheckRegs(offset, size);
            if (result == kOk) {
                std::vector<u32> values(size / 4), masks(size / 4);
                os.ReadBlock(addr, values.data(), size);
                os.ReadBlock(mask_addr, masks.data(), size);
                for (u32 i = 0; i < size / 4; i++) {
                    const u32 old = gpu.ReadReg(offset + 4 * i);
                    gpu.WriteReg(offset + 4 * i, (old & ~masks[i]) | (values[i] & masks[i]));
                }
            }
            r.Answer(1, 0, result);
            break;
        }
        case 0x0004: { // ReadHWRegs (register offset, size): the values into the game's receive buffer
            const u32 offset = c[1], size = c[2] < 0x80 ? c[2] : 0x80;
            if ((offset & 3) || offset >= 0x420000) {
                r.Answer(1, 0, kRegsOutOfRange);
                break;
            }
            if (size & 3) {
                r.Answer(1, 0, kRegsMisaligned);
                break;
            }
            std::vector<u32> values(size / 4);
            for (u32 i = 0; i < size / 4; i++) {
                values[i] = gpu.ReadReg(offset + 4 * i);
            }
            const u32 addr = r.StaticAddr(0, nullptr);
            if (addr && size) {
                os.WriteBlock(addr, values.data(), size);
            }
            r.Answer(1, 2);
            c[2] = StaticBuffer(size, 0);
            c[3] = addr;
            break;
        }
        case 0x0005: // SetBufferSwap (screen; a frame buffer record of 7 words)
            gpu.SetBufferSwap(c[1], &c[2]);
            r.Answer(1, 0);
            break;
        case 0x0008: // FlushDataCache (address, size; the process): the CPU's caches, of which there are none here
        case 0x0009: // InvalidateDataCache
        case 0x001F: // StoreDataCache
        case 0x0010: // SetAxiConfigQoSMode (mode)
        case 0x0011: // SetPerfLogMode (on)
        case 0x001E: // SetInternalPriorities (priority, with the screens)
            r.Answer(1, 0);
            break;
        case 0x000B: // SetLcdForceBlack (on)
            gpu.ForceBlack((c[1] & 0xFF) != 0);
            r.Answer(1, 0);
            break;
        case 0x000C: // TriggerCmdReqQueue: runs the commands the game has queued
            RunQueue(gpu);
            r.Answer(1, 0);
            break;
        case 0x0013: { // RegisterInterruptRelayQueue (flags; the game's event): its thread number and the shared page
            const u32 flags = c[1];
            client.event = os.Take(c[3]);
            client.registered = true;
            client.flags = flags;
            Listen(gpu);
            const u32 thread = client.thread;
            r.Answer(2, 2, first ? kFirstInitialization : kOk);
            first = false;
            c[2] = thread;
            c[3] = CopyHandles(1);
            c[4] = os.Give(shared);
            break;
        }
        case 0x0014: // UnregisterInterruptRelayQueue
            client.event.reset();
            client.registered = false;
            r.Answer(1, 0);
            break;
        case 0x0015:   // TryAcquireRight (the process)
        case 0x0016: { // AcquireRight (flag; the process): the game takes the screens
            Listen(gpu);
            const bool had = rights == client.thread;
            gpu.GameTakesScreens(!had);
            u32 result = kOk;
            if (had) {
                result = kAlreadyDone;
            } else if (rights != kNone) {
                result = kBusy; // (the blocking one would wait here; one game never has to)
            } else {
                rights = client.thread;
            }
            r.Answer(1, 0, result);
            break;
        }
        case 0x0017: // ReleaseRight
            if (rights == client.thread) {
                rights = kNone;
            }
            r.Answer(1, 0);
            break;
        case 0x0018: { // ImportDisplayCaptureInfo: where both screens' current frame buffers are (screen shots)
            u32 out[8];
            for (u32 screen = 0; screen < 2; screen++) {
                if (NextFrameBuffer(rights, screen)) {
                    force_swap[screen] = true;
                }
                out[4 * screen] = cached[screen][1];     // address, left eye
                out[4 * screen + 1] = cached[screen][2]; // right eye
                out[4 * screen + 2] = cached[screen][4]; // format
                out[4 * screen + 3] = cached[screen][3]; // stride
            }
            r.Answer(9, 0);
            std::memcpy(&c[2], out, sizeof(out));
            break;
        }
        case 0x001C: // SetLedForceOff (state): the 3D light
            os.SetLed3d(static_cast<u8>(c[1]));
            r.Answer(1, 0);
            break;
        default:
            Unknown(r, "gsp::Gpu");
        }
    }

private:
    struct Client {
        u32 thread = 0;
        Obj event;
        bool registered = false;
        u32 flags = 0;
    };

    static u32 CheckRegs(u32 offset, u32 size) {
        if ((offset & 3) || offset >= 0x420000) {
            return kRegsOutOfRange;
        }
        if (size > 0x80) {
            return kRegsTooMany;
        }
        if (size & 3) {
            return kRegsMisaligned;
        }
        return kOk;
    }
    void Listen(Gfx& gpu) {
        if (!listening) {
            listening = true;
            gpu.OnInterrupt([this](u32 id, u64 delay_ns) { Interrupt(id, delay_ns); });
        }
    }

    /// The game's queued GX commands, one after the other.
    void RunQueue(Gfx& gpu) {
        if (rights == kNone || !mem) {
            return;
        }
        u8* const queue = mem + 0x800 + rights * 0x200;
        for (;;) {
            u32 head;
            std::memcpy(&head, queue, 4);
            u32 index = head & 0xFF, count = (head >> 8) & 0xFF, status = (head >> 16) & 0xFF;
            const u32 stop = head >> 24;
            if (!count) {
                break;
            }
            if (stop) {
                status = 1;
                head = (head & 0xFF00FFFF) | (status << 16);
                std::memcpy(queue, &head, 4);
                break;
            }
            if (status == 1) {
                break;
            }
            u8 command[0x20];
            std::memcpy(command, queue + 0x20 + index * 0x20, sizeof(command));
            count -= 1;
            index = (index + 1) % 0xF;
            head = (head & 0xFFFF0000) | (count << 8) | index;
            std::memcpy(queue, &head, 4);
            gpu.Execute(command);
            if (command[2]) { // (the command's own "stop after me")
                std::memcpy(&head, queue, 4);
                head = (head & 0xFF00FFFF) | (1u << 16);
                std::memcpy(queue, &head, 4);
            }
        }
    }

    /// A screen's next frame buffer, when the game has set a new one (or `thread` is nobody): -> whether it had
    bool NextFrameBuffer(u32 thread, u32 screen) {
        if (thread == kNone || !mem) {
            return false;
        }
        u8* const update = mem + 0x200 + (2 * thread + screen) * 0x40;
        if (!(update[1] & 1)) {
            return false;
        }
        std::memcpy(cached[screen], update + 4 + (update[0] & 1) * 0x1C, 0x1C);
        update[1] &= 0xFE;
        return true;
    }

    /// An interrupt of the GPU, due delay_ns from now.
    void Interrupt(u32 id, u64 delay_ns) {
        if (!mem) {
            return;
        }
        if (id == PDC0 || id == PDC1) { // a vertical blank goes to every client, at once
            for (u32 thread = 0; thread < kThreads; thread++) {
                Deliver(id, thread);
            }
            return;
        }
        if (rights == kNone) {
            return;
        }
        // The emulator's timing of the others: as late as a 3DS is when it is asked to be, else at once (but the
        // "transfer done" of the games it knows to need it late)
        Gfx& gpu = os.Graphics();
        const u64 late = gpu.LateCopies() && id == PPF ? 1000 * 1000 : 300 * 1000;
        if (gpu.SlowInterrupts()) {
            delay_ns += late;
        } else if (gpu.LateCopies() && id == PPF) {
            delay_ns += late;
        } else {
            delay_ns = 0;
        }
        const u32 thread = rights;
        if (delay_ns) {
            os.After(static_cast<s64>(delay_ns), [this, id, thread] { Deliver(id, thread); });
        } else {
            Deliver(id, thread);
        }
    }

    void Deliver(u32 id, u32 thread) {
        Client* client = nullptr;
        for (auto& [session, c] : clients) {
            if (c.registered && c.thread == thread) {
                client = &c;
            }
        }
        if (!client || !client->event) {
            return;
        }
        u8* const queue = mem + 0x40 * thread; // u8 first, count, error, flags; u32 missed x 2; slots from +0xC
        const auto put = [&] {
            if (queue[1] >= 0x34) {
                queue[2] = 1; // the queue is full
                return;
            }
            const u32 next = (queue[0] + queue[1]) % 0x34;
            queue[1] += 1;
            queue[0xC + next] = static_cast<u8>(id);
            os.Signal(client->event);
        };
        if (id != PDC0 && id != PDC1) {
            put();
            return;
        }
        if (!(queue[3] & 1)) {
            if (queue[1] >= 0x20) { // the game is behind: blanks are counted, not queued
                u32 missed;
                std::memcpy(&missed, queue + (id == PDC0 ? 4 : 8), 4);
                missed++;
                std::memcpy(queue + (id == PDC0 ? 4 : 8), &missed, 4);
            } else {
                put();
            }
        }
        const u32 screen = id == PDC0 ? 0 : 1;
        if (NextFrameBuffer(thread, screen) || force_swap[screen]) {
            force_swap[screen] = false;
            os.Graphics().SetBufferSwap(screen, cached[screen]);
        }
    }

    Host& os;
    Obj shared;
    u8* mem = nullptr;
    std::map<const void*, Client> clients;
    bool used[kThreads] = {};
    u32 rights = kNone; ///< the client thread that has the screens
    bool first = true, listening = false;
    bool force_swap[2] = {};
    u32 cached[2][7] = {};
};

} // namespace

std::shared_ptr<Service> MakeGsp(Host& os) {
    return std::make_shared<Gsp>(os);
}

} // namespace Os
