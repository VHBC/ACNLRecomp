// Copyright 2017 Citra Emulator Project / 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// The sound module's basic kinds: the console's sample rate, a frame of samples, the sound chip's pipes.
// (ACNL recomp: the project's own since 2026-11-21; it was the emulator's audio_core/audio_types.h.)

#pragma once

#include <array>
#include <cstddef>
#include <deque>
#include "common/common_types.h"

namespace AcnlAudio {

/// Samples per second which the 3DS's sound hardware puts out
constexpr int native_sample_rate = 32728; // Hz

/// Samples in one sound frame (the sound chip works a frame at a time)
constexpr int samples_per_frame = 160;

/// What goes to the speakers is stereo; a voice's own output is stereo too.
using StereoFrame16 = std::array<std::array<s16, 2>, samples_per_frame>;

/// Inside, the sound chip mixes four channels.
using QuadFrame32 = std::array<std::array<s32, 4>, samples_per_frame>;

/// Signed 16-bit stereo samples, as many as there are.
using StereoBuffer16 = std::deque<std::array<s16, 2>>;

/// The pipes between the game and the sound chip. The game uses the Audio one alone (to switch the chip on and
/// off, and to read where the chip's tables are).
constexpr std::size_t num_dsp_pipe = 8;
enum class DspPipe {
    Debug = 0,
    Dma = 1,
    Audio = 2,
    Binary = 3, ///< (the AAC decoder's, which this game never writes to)
};

enum class DspState {
    Off,
    On,
    Sleeping,
};

} // namespace AcnlAudio
