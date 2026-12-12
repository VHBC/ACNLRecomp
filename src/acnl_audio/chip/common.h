// Copyright 2016 Citra Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// (ACNL recomp: part of the project's own sound module, src/acnl_audio, since 2026-11-21; it was the
//  emulator's audio_core/hle/common.h.)

#pragma once

#include <algorithm>
#include <cstddef>

namespace AcnlAudio::Chip {

constexpr std::size_t num_sources = 24;

/**
 * This performs the filter operation defined by FilterT::ProcessSample on the frame in-place.
 * FilterT::ProcessSample is called sequentially on the samples.
 */
template <typename FrameT, typename FilterT>
void FilterFrame(FrameT& frame, FilterT& filter) {
    std::transform(frame.begin(), frame.end(), frame.begin(),
                   [&filter](const auto& sample) { return filter.ProcessSample(sample); });
}

} // namespace AcnlAudio::Chip
