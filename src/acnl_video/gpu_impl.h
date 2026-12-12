// Copyright 2023 Citra Emulator Project
// Copyright 2024 Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include "core/types3ds/gsp_framebuffer.h"
#include "common/microprofile.h"
#include "core/core.h"
#include "core/arm/recomp/os/os_clock.h"
#include "acnl_video/gpu.h"
#include "acnl_video/gpu_impl.h"
#include "acnl_video/pica/pica_core.h"
#include "acnl_video/pica/regs_lcd.h"
#include "acnl_video/renderer_base.h"
#include "acnl_video/sw_blitter.h"
#include "acnl_video/right_eye_disabler.h"
#include "acnl_video/acnl_video.h"

namespace AcnlVideo {
struct GPU::Impl {
    Os::Clock& timing;
    Core::System& system;
    Os::Mem& memory;
    Pica::PicaCore pica;
    std::unique_ptr<RendererBase> renderer;
    RasterizerInterface* rasterizer;
    std::unique_ptr<SwRenderer::SwBlitter> sw_blitter;
    Os::Clock::Kind* vblank_event;
    Service::GSP::InterruptHandler signal_interrupt;

    explicit Impl(Core::System& system, Frontend::EmuWindow& emu_window,
                  Frontend::EmuWindow* secondary_window)
        : timing{system.Clock()}, system{system}, memory{system.Memory()},
          pica{memory},
          renderer{AcnlVideo::CreateRenderer(emu_window, secondary_window, pica, system)},
          rasterizer{renderer->Rasterizer()},
          sw_blitter{std::make_unique<SwRenderer::SwBlitter>(memory, rasterizer)} {}
    ~Impl() = default;
};
} // namespace AcnlVideo