// Copyright 2016-2026 Citra Emulator Project / Azahar Emulator Project / 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// The way out to the speakers.
// (ACNL recomp: the project's own since 2026-11-21. It was the emulator's audio_core/sink.h with a list of output
//  kinds to choose from (sink_details.h: cubeb, OpenAL, SDL, none); the one in use, cubeb, is what is left.)

#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include "common/common_types.h"

namespace AcnlAudio {

/// The device name that stands for "whatever the computer plays on by default"
constexpr char auto_device_name[] = "Auto";

/**
 * One open stream to a sound device: stereo, signed 16 bit, at the console's own sample rate (the device's library
 * brings it to the device's rate). The stream asks for its samples: `fill` is called, on a thread of the sound
 * library's, with a buffer to fill and the number of stereo samples wanted.
 */
class Output {
public:
    using Fill = std::function<void(s16* samples, std::size_t count)>;

    /// @param device the device's name as ListOutputDevices gives it, or auto_device_name / nothing for the default
    /// @param lost called (on the output's thread) when the device stops for good: it was switched off or unplugged
    Output(std::string_view device, Fill fill, std::function<void()> lost = {});
    ~Output();

    Output(const Output&) = delete;
    Output& operator=(const Output&) = delete;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

/// The names of the sound devices there are to play on.
std::vector<std::string> ListOutputDevices();

} // namespace AcnlAudio
