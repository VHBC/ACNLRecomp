// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// The system data archives that come with the program (os_sysdata.h). The data are the open source stand-ins
// the emulator ships (externals: generated headers); the emulator's file code asks here for them too.

#include <iterator>
#include "bad_word_list.app.romfs.h"
#include "core/arm/recomp/os/os_sysdata.h"
#include "country_list.app.romfs.h"
#include "mii.app.romfs.h"
#include "shared_font.app.romfs.h"

namespace Os {

std::vector<u8> BuiltInSystemArchive(u32 high, u32 low) {
    if (high == 0x0004009B) { // shared data
        if (low == 0x00010202) { // the Mii data
            return std::vector<u8>(std::begin(MII_DATA), std::end(MII_DATA));
        }
        if (low == 0x00010402) { // the country list
            return std::vector<u8>(std::begin(COUNTRY_LIST_DATA), std::end(COUNTRY_LIST_DATA));
        }
        if (low == 0x00014002 || low == 0x00014102 || low == 0x00014202 || low == 0x00014302) { // the shared fonts
            return std::vector<u8>(std::begin(SHARED_FONT_DATA), std::end(SHARED_FONT_DATA));
        }
    } else if (high == 0x000400DB && low == 0x00010302) { // system data: the bad word list
        return std::vector<u8>(std::begin(BAD_WORD_LIST_DATA), std::end(BAD_WORD_LIST_DATA));
    }
    return {};
}

} // namespace Os
