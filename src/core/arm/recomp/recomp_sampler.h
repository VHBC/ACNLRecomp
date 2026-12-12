// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <cstdint>
#include <functional>
#include <string>

/// A sampling profiler for ARM_Recomp (ACNL_RECOMP_SAMPLE=1, Windows): another thread stops the calling thread about
/// 2000 times a second, notes where it is, and every 5 s logs the places it was found most. `describe` names a host
/// code address when it can (a recompiled function); otherwise it is shown as module+offset.
namespace Core::RecompSampler {

void Start(std::function<std::string(std::uintptr_t)> describe);

} // namespace Core::RecompSampler
