// Copyright 2014-2026 Citra Emulator Project / Azahar Emulator Project / 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// A screen's frame buffer as the graphics service hands it to the GPU (from the emulator's gsp_gpu.h, kept for the
// graphics code: video_core/gpu.cpp).

#pragma once

#include "common/common_types.h"

namespace Service::GSP {

struct FrameBufferInfo {
    static constexpr u32 PIXEL_FORMAT_MASK = 0x7;

    u32 active_fb; // 0 = first, 1 = second
    u32 address_left;
    u32 address_right;
    u32 stride;   // maps to 0x1EF00X90 ?
    u32 format;   // maps to 0x1EF00X70 ?
    u32 shown_fb; // maps to 0x1EF00X78 ?
    u32 unknown;

    u32 GetPixelFormat() {
        return format & PIXEL_FORMAT_MASK;
    }

    template <class Archive>
    void serialize(Archive& ar, const unsigned int) {
        ar & active_fb;
        ar & address_left;
        ar & address_right;
        ar & stride;
        ar & format;
        ar & shown_fb;
        ar & unknown;
    }
};
static_assert(sizeof(FrameBufferInfo) == 0x1c, "Struct has incorrect size");

} // namespace Service::GSP
