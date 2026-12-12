// Copyright 2026 ACNL recomp project. GPLv2 or later.
#pragma once
#include "core/frontend/camera/factory.h"
namespace Camera {
// Construct on GUI thread. Creation and frame delivery never wait for GUI input.
std::unique_ptr<CameraFactory> MakeDesktopViewfinderFactory();
}
