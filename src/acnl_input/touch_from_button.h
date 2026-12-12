// Copyright 2020 Citra Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <memory>
#include "core/arm/recomp/os/os_host_input.h"

namespace AcnlInput {

/**
 * A touch device factory that takes a list of button devices and combines them into a touch device.
 */
class TouchFromButtonFactory final : public HostInput::Factory<HostInput::TouchDevice> {
public:
    /**
     * Creates a touch device from a list of button devices
     */
    std::unique_ptr<HostInput::TouchDevice> Create(const Common::ParamPackage& params) override;
};

} // namespace AcnlInput
