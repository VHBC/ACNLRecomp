// Copyright 2016-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// (ACNL recomp: part of the project's own sound module, src/acnl_audio, since 2026-11-21; it was the
//  emulator's audio_core/hle/mixers.h.)

#pragma once

#include <array>
#include "acnl_audio/types.h"
#include "acnl_audio/chip/effects.h"
#include "acnl_audio/chip/shared_memory.h"

namespace AcnlAudio::Chip {

class Mixers final {
public:
    Mixers() {
        Reset();
    }

    void Reset();

    void Sleep();
    void Wakeup();

    DspStatus Tick(DspConfiguration& config, const IntermediateMixSamples& read_samples,
                   IntermediateMixSamples& write_samples, const std::array<QuadFrame32, 3>& input);

    StereoFrame16 GetOutput() const {
        return current_frame;
    }

private:
    StereoFrame16 current_frame = {};
    StereoFrame16 backup_frame = {}; // TODO(PabloMK7): Check if we actually need this

    using OutputFormat = DspConfiguration::OutputFormat;

    struct MixerState {
        std::array<float, 3> intermediate_mixer_volume = {};

        std::array<bool, 2> aux_bus_enable = {};
        std::array<QuadFrame32, 3> intermediate_mix_buffer = {};

        // Effect index i applies to intermediate_mix_buffer[i + 1].
        std::array<DelayEffect, 2> delay_effect = {};
        std::array<ReverbEffect, 2> reverb_effect = {};

        OutputFormat output_format = OutputFormat::Stereo;
    };

    MixerState state;
    MixerState backup_state;

    /// INTERNAL: Update our internal state based on the current config.
    void ParseConfig(DspConfiguration& config);
    /// INTERNAL: Read samples from shared memory that have been modified by the ARM11.
    void AuxReturn(const IntermediateMixSamples& read_samples);
    /// INTERNAL: Write samples to shared memory for the ARM11 to modify.
    void AuxSend(IntermediateMixSamples& write_samples, const std::array<QuadFrame32, 3>& input);
    /// INTERNAL: Apply the delay and reverb effects.
    void ApplyEffects();
    /// INTERNAL: Mix current_frame.
    void MixCurrentFrame();
    /// INTERNAL: Downmix from quadraphonic to stereo based on status.output_format and accumulate
    /// into current_frame.
    void DownmixAndMixIntoCurrentFrame(float gain, const QuadFrame32& samples);
    /// INTERNAL: Generate DspStatus based on internal state.
    DspStatus GetCurrentStatus() const;
};

} // namespace AcnlAudio::Chip
