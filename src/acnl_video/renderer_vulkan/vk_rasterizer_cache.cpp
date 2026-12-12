// Copyright 2023 Citra Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include "acnl_video/rasterizer_cache/rasterizer_cache.h"
#include "acnl_video/renderer_vulkan/vk_texture_runtime.h"

namespace AcnlVideo {
template class RasterizerCache<Vulkan::Traits>;
} // namespace AcnlVideo
