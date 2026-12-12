// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* dsp::DSP, the sound service: the game's sound library (nw::snd) mixes nothing itself; it loads a program into
   the 3DS's sound chip (the DSP), then every sound frame writes the state of its voices into memory it shares with
   the chip and talks to it through pipes (pipe 2: audio). The chip tells it of a finished frame with an interrupt:
   an event the game registered here.

   The chip itself is Os::Audio's business (os.h): this file is the service around it. */

#include <cstring>
#include "common/logging/log.h"
#include "core/arm/recomp/os/os.h"

namespace Os {

namespace {

constexpr u32 kPipes = 8;
constexpr u32 kDspRam = 0x1FF00000; // the chip's memory in the game's address space

class Dsp final : public Service {
public:
    explicit Dsp(Host& os_) : os(os_) {
        semaphore_event = os.NewEvent(Reset::OneShot, "dsp::DSP semaphore");
        // The game signals this event itself to pass its semaphore value on to the chip
        os.OnSignal(semaphore_event, [this] { os.Sound().SetSemaphore(preset_semaphore); });
        os.Sound().OnInterrupt([this](u32 type, u32 pipe) { Interrupt(type, pipe); });
    }

    void Handle(Request& r) override {
        u32* const c = r.cmd;
        Audio& chip = os.Sound();
        switch (r.Command()) {
        case 0x0001: // RecvData (register)
            r.Answer(2, 0);
            c[2] = chip.RecvData(c[1]);
            break;
        case 0x0002: // RecvDataIsReady (register)
            r.Answer(2, 0);
            c[2] = chip.RecvDataIsReady(c[1]);
            break;
        case 0x0007: // SetSemaphore (value)
            chip.SetSemaphore(static_cast<u16>(c[1]));
            r.Answer(1, 0);
            break;
        case 0x000C: { // ConvertProcessAddressFromDspDram (a word address in the chip's memory): where the game sees it
            const u32 address = c[1];
            r.Answer(2, 0);
            c[2] = (address << 1) + (kDspRam + 0x40000);
            break;
        }
        case 0x000D: { // WriteProcessPipe (pipe, size; the bytes)
            const u32 pipe = c[1], size = StaticSize(c[3]), addr = c[4];
            std::vector<u8> data(size);
            if (size) {
                os.ReadBlock(addr, data.data(), size);
            }
            if (pipe == 2 && size >= 4) { // audio: the chip's side of the header
                data[2] = data[3] = 0;
            } else if (pipe == 3 && size >= 8) { // binary
                data[4] = 1;
                data[5] = data[6] = data[7] = 0;
            }
            chip.PipeWrite(pipe, data.data(), size);
            r.Answer(1, 0);
            break;
        }
        case 0x000E:   // ReadPipe (pipe, peer, size)
        case 0x0010: { // ReadPipeIfPossible: nothing when there is less than asked for
            const u32 pipe = c[1], size = c[3] & 0xFFFF;
            std::vector<u8> data;
            if (chip.PipeReadable(pipe) >= size) {
                data = chip.PipeRead(pipe, size);
            }
            const u32 addr = r.StaticAddr(0, nullptr);
            const u32 got = static_cast<u32>(data.size());
            if (addr && got) {
                os.WriteBlock(addr, data.data(), got);
            }
            if (r.Command() == 0x000E) {
                r.Answer(1, 2);
                c[2] = StaticBuffer(got, 0);
                c[3] = addr;
            } else {
                r.Answer(2, 2);
                c[2] = got;
                c[3] = StaticBuffer(got, 0);
                c[4] = addr;
            }
            break;
        }
        case 0x000F: // GetPipeReadableSize (pipe, peer)
            r.Answer(2, 0);
            c[2] = chip.PipeReadable(c[1]) & 0xFFFF;
            break;
        case 0x0011: { // LoadComponent (size, program mask, data mask; the chip's program)
            const u32 size = c[1], descriptor = c[4], addr = c[5];
            std::vector<u8> program(size);
            if (size) {
                os.ReadBlock(addr, program.data(), size);
            }
            r.Answer(2, 2);
            c[2] = 1; // loaded
            c[3] = descriptor;
            c[4] = addr;
            chip.LoadComponent(program.data(), size);
            break;
        }
        case 0x0012: // UnloadComponent
            chip.UnloadComponent();
            r.Answer(1, 0);
            break;
        case 0x0013: // FlushDataCache (address, size; the process): the CPU's caches, of which there are none here
        case 0x0014: // InvalidateDataCache
        case 0x0020: // ForceHeadphoneOut (on)
            r.Answer(1, 0);
            break;
        case 0x0015: { // RegisterInterruptEvents (interrupt type, pipe; the game's event, or none to take it away)
            const u32 type = c[1], pipe = c[2], handle = c[4];
            if (Obj* slot = Slot(type, pipe)) {
                *slot = handle ? os.Take(handle) : Obj{};
            } else {
                LOG_ERROR(Core_ARM11, "os: dsp::DSP: no interrupt {} of pipe {}", type, pipe);
            }
            r.Answer(1, 0);
            break;
        }
        case 0x0016: // GetSemaphoreEventHandle
            r.Answer(1, 2);
            c[2] = CopyHandles(1);
            c[3] = os.Give(semaphore_event);
            break;
        case 0x0017: // SetSemaphoreMask (value): what signalling the semaphore event passes to the chip
            preset_semaphore = static_cast<u16>(c[1]);
            r.Answer(1, 0);
            break;
        case 0x001F: // GetHeadphoneStatus
            r.Answer(2, 0);
            c[2] = chip.Headphones();
            break;
        default:
            Unknown(r, "dsp::DSP");
        }
    }

private:
    /// The event of an interrupt: type 0, type 1, or type 2 = a pipe's.
    Obj* Slot(u32 type, u32 pipe) {
        if (type == 0) {
            return &zero;
        }
        if (type == 1) {
            return &one;
        }
        return type == 2 && pipe < kPipes ? &pipes[pipe] : nullptr;
    }
    void Interrupt(u32 type, u32 pipe) {
        Obj* slot = Slot(type, pipe);
        if (slot && *slot) {
            os.Signal(*slot);
        }
    }

    Host& os;
    Obj semaphore_event, zero, one, pipes[kPipes];
    u16 preset_semaphore = 0;
};

} // namespace

std::shared_ptr<Service> MakeDsp(Host& os) {
    return std::make_shared<Dsp>(os);
}

} // namespace Os
