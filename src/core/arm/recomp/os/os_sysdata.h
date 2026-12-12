// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <vector>
#include "common/common_types.h"

namespace Os {

/// One of the system's data archives that come with the program as open source stand-ins (the Mii data, the
/// country list, the shared font, the bad word list): its RomFS image by title ID, or empty when there is none.
std::vector<u8> BuiltInSystemArchive(u32 high, u32 low);

} // namespace Os
