// Copyright 2017-2026 Citra Emulator Project / Azahar Emulator Project / 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The stand-in for the console's sound chip (its DSP). The game does not send sound: it keeps tables in memory the
   chip shares with it (chip/shared_memory.h: 24 voices' settings and buffers, the mixers' settings), and the chip
   reads them once per sound frame (160 samples, about 205 times a second), plays the voices, mixes them and writes
   back how far each voice has got. This does the same on the game's clock, and sends each finished frame on to the
   speakers (output.h), stretched in time when the game runs slower or faster than it should (time_stretch.h).

   (ACNL recomp: the project's own since 2026-11-21. It was the emulator's audio_core: an interface
   (dsp_interface.h) with two sound chips behind it, a stand-in (hle/hle.h) and an emulation of the chip's own
   program (lle/lle.h, teakra). The stand-in is what the game always ran on and is what this is; the emulation, the
   AAC decoder, the microphone and the choice of output kinds went.) */

#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <span>
#include <string_view>
#include <vector>
#include "acnl_audio/types.h"
#include "common/common_types.h"
#include "core/types3ds/dsp.h"

namespace Core {
class System;
}

namespace Os {
class Clock;
class Mem;
} // namespace Os

namespace AcnlAudio {

class SoundChip final {
public:
    using InterruptHandler = std::function<void(Service::DSP::InterruptType type, DspPipe pipe)>;

    SoundChip(Core::System& system, Os::Mem& memory, Os::Clock& clock);
    ~SoundChip();

    SoundChip(const SoundChip&) = delete;
    SoundChip& operator=(const SoundChip&) = delete;

    // ---- what the game's dsp::DSP service asks of the chip ----

    /// One of the chip's reply registers (only register 0 is known): 0 = the chip is on, 1 = off or asleep.
    u16 RecvData(u32 register_number);
    bool RecvDataIsReady(u32 register_number) const;
    /// (the real chip is told here that the game has finished writing its tables; nothing to do)
    void SetSemaphore(u16 semaphore_value);

    /// Takes up to `length` bytes (at most 65535) out of a pipe; fewer when the pipe holds fewer.
    std::vector<u8> PipeRead(DspPipe pipe_number, std::size_t length);
    /// How many bytes a pipe holds.
    std::size_t GetPipeReadableSize(DspPipe pipe_number) const;
    /// The game writes to a pipe: on the Audio pipe, four bytes that switch the chip on, off, to sleep or awake.
    void PipeWrite(DspPipe pipe_number, std::span<const u8> buffer);

    /// Who is told of the chip's interrupts (one per sound frame while the chip is on).
    void SetInterruptHandler(InterruptHandler handler);

    /// The chip's program, which the game loads at its start. Not needed here: only noted in the log.
    void LoadComponent(std::span<const u8> program);
    void UnloadComponent();

    // ---- what the program around the game sets ----

    /// Opens the way out to the speakers anew, on the device of that name (output.h).
    void SetOutput(std::string_view device);
    /// Time stretching on or off (the "audio stretching" setting).
    void EnableStretching(bool enable);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace AcnlAudio
