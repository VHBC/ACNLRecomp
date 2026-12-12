// Copyright 2023 Citra Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

namespace Pica {
struct DisplayTransferConfig;
struct MemoryFillConfig;
} // namespace Pica

namespace Os {
class Mem;
}

namespace AcnlVideo {
class RasterizerInterface;
}

namespace SwRenderer {

class SwBlitter {
public:
    explicit SwBlitter(Os::Mem& memory, AcnlVideo::RasterizerInterface* rasterizer);
    ~SwBlitter();

    void TextureCopy(const Pica::DisplayTransferConfig& config);

    void DisplayTransfer(const Pica::DisplayTransferConfig& config);

    void MemoryFill(const Pica::MemoryFillConfig& config);

private:
    Os::Mem& memory;
    AcnlVideo::RasterizerInterface* rasterizer;
};

} // namespace SwRenderer
