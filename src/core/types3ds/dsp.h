// Copyright 2014-2026 Citra Emulator Project / Azahar Emulator Project / 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// The sound chip's interrupt kinds (from the emulator's dsp_dsp.h, kept for the sound code: acnl_audio).

#pragma once

#include "common/common_types.h"

namespace Service::DSP {

/// There are three types of interrupts
enum class InterruptType : u32 { Zero = 0, One = 1, Pipe = 2, Count };

} // namespace Service::DSP
