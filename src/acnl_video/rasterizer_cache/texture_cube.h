// Copyright 2023 Citra Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include "common/hash.h"
#include "acnl_video/pica/regs_texturing.h"
#include "acnl_video/rasterizer_cache/slot_id.h"

namespace AcnlVideo {

struct TextureCube {
    SurfaceId surface_id;
    std::array<SurfaceId, 6> face_ids;
    std::array<u64, 6> ticks;
};

struct TextureCubeConfig {
    PAddr px;
    PAddr nx;
    PAddr py;
    PAddr ny;
    PAddr pz;
    PAddr nz;
    u32 width;
    u32 levels;
    Pica::TexturingRegs::TextureFormat format;

    bool operator==(const TextureCubeConfig& rhs) const {
        return std::memcmp(this, &rhs, sizeof(TextureCubeConfig)) == 0;
    }

    bool operator!=(const TextureCubeConfig& rhs) const {
        return std::memcmp(this, &rhs, sizeof(TextureCubeConfig)) != 0;
    }

    const u64 Hash() const {
        return Common::ComputeHash64(this, sizeof(TextureCubeConfig));
    }
};

} // namespace AcnlVideo

namespace std {
template <>
struct hash<AcnlVideo::TextureCubeConfig> {
    std::size_t operator()(const AcnlVideo::TextureCubeConfig& config) const noexcept {
        return config.Hash();
    }
};
} // namespace std
