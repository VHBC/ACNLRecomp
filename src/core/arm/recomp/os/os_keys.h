// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The keys the amiibo reader needs (os_nfc.cpp): the two NFC secrets the tag's keys are derived from, and the key
   and IV the tag's data is encrypted with. They are read the way the emulator's key store (core/hw/aes/key.cpp)
   reads them, from the same places in the same order: the console's boot ROM dump if there is one, then the keys
   file (sysdata/keys.txt) or the key blob built into the program, then the older sysdata/aes_keys.txt. Of all the
   keys there, only the amiibo ones are taken. */

#pragma once

#include <array>
#include <vector>
#include "common/common_types.h"

namespace Os::Keys {

using Key = std::array<u8, 16>;

/// One of the two secrets an amiibo's keys are made from: 0 for its "unfixed info", 1 for its "locked secret".
struct NfcSecret {
    std::vector<u8> phrase;
    std::vector<u8> seed;
    std::vector<u8> hmac_key;
};

/// Whether both secrets were found.
bool AmiiboSecretsAvailable();
const NfcSecret& AmiiboSecret(int which);
/// The key the tag's data is encrypted with (the console's key slot 0x39 with the NFC key Y), and its IV.
Key AmiiboDataKey();
const Key& AmiiboIv();

} // namespace Os::Keys
