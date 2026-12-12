// Copyright 2017-2026 Citra Emulator Project / Azahar Emulator Project / 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// The amiibo keys (os_keys.h): the emulator's key store (core/hw/aes/key.cpp) reduced to the keys the amiibo
// reader uses, read from the same places in the same order.

#include <cstdio>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <cryptopp/aes.h>
#include <cryptopp/modes.h>
#include "common/common_paths.h"
#include "common/file_util.h"
#include "common/logging/log.h"
#include "common/string_util.h"
#include "core/arm/recomp/os/os_keys.h"
#ifdef ENABLE_BUILTIN_KEYBLOB
#include "core/arm/recomp/os/os_default_keys.h"
#endif

namespace Os::Keys {

namespace {

// 128-bit arithmetic on keys as the 3DS's key scrambler does it (big-endian numbers)
Key Lrot(const Key& in, u32 rot) {
    Key out;
    rot %= 128;
    const u32 byte_shift = rot / 8, bit_shift = rot % 8;
    for (u32 i = 0; i < 16; i++) {
        const u32 a = (i + byte_shift) % 16, b = (i + byte_shift + 1) % 16;
        out[i] = static_cast<u8>(((in[a] << bit_shift) | (in[b] >> (8 - bit_shift))) & 0xFF);
    }
    return out;
}
Key Add(const Key& a, const Key& b) {
    Key out;
    u32 carry = 0;
    for (int i = 15; i >= 0; i--) {
        const u32 sum = a[i] + b[i] + carry;
        carry = sum >> 8;
        out[i] = static_cast<u8>(sum & 0xFF);
    }
    return out;
}
Key Xor(const Key& a, const Key& b) {
    Key out;
    for (int i = 0; i < 16; i++) {
        out[i] = a[i] ^ b[i];
    }
    return out;
}

Key HexToKey(const std::string& hex) {
    if (hex.size() < 32) {
        throw std::invalid_argument("hex string is too short");
    }
    Key key{};
    for (std::size_t i = 0; i < key.size(); ++i) {
        key[i] = static_cast<u8>(std::stoi(hex.substr(i * 2, 2), nullptr, 16));
    }
    return key;
}

std::vector<u8> HexToVector(const std::string& hex) {
    std::vector<u8> vector(hex.size() / 2);
    for (std::size_t i = 0; i < vector.size(); ++i) {
        vector[i] = static_cast<u8>(std::stoi(hex.substr(i * 2, 2), nullptr, 16));
    }
    return vector;
}

std::optional<std::pair<std::size_t, std::string>> ParseNfcSecretName(const std::string& full_name) {
    std::size_t index;
    int end;
    if (std::sscanf(full_name.c_str(), "nfcSecret%zd%n", &index, &end) == 1) {
        return std::make_pair(index, full_name.substr(end));
    }
    return std::nullopt;
}

struct Store {
    // The emulator's default generator constant (the key store sets it before reading the keys file)
    Key generator = HexToKey("1ff9e9aac5fe0408024591dc5d52768a");
    std::optional<Key> slot39_x, nfc_key_y;
    std::array<NfcSecret, 2> secrets;
    Key nfc_iv{};

    /// One "name=value" line of a keys file: only the amiibo keys are taken.
    void Line(const std::string& line, bool generator_allowed) {
        if (line.empty() || line.starts_with("#")) {
            return;
        }
        const auto parts = Common::SplitString(line, '=');
        if (parts.size() != 2) {
            return;
        }
        const std::string& name = parts[0];
        if (const auto secret = ParseNfcSecretName(name)) {
            if (secret->first >= secrets.size()) {
                return;
            }
            const auto value = HexToVector(parts[1]);
            if (secret->second == "Phrase") {
                secrets[secret->first].phrase = value;
            } else if (secret->second == "Seed") {
                secrets[secret->first].seed = value;
            } else if (secret->second == "HmacKey") {
                secrets[secret->first].hmac_key = value;
            }
            return;
        }
        Key key;
        try {
            key = HexToKey(parts[1]);
        } catch (const std::logic_error&) {
            return;
        }
        if (name == "generatorConstant" && generator_allowed) {
            generator = key;
        } else if (name == "nfcKeyY") {
            nfc_key_y = key;
        } else if (name == "nfcIv") {
            nfc_iv = key;
        } else if (name == "slot0x39KeyX") {
            slot39_x = key;
        }
    }

    /// The console's boot ROM dump, if there is one: its key X of slots 0x38 to 0x3B (as the key store reads it).
    void BootRom() {
        const std::string path = FileUtil::GetUserPath(FileUtil::UserPath::SysDataDir) + BOOTROM9;
        FileUtil::IOFile file(path, "rb");
        if (!file || file.GetSize() != 65536) {
            return;
        }
        // (the key section at 55760: keys X 0x2C, 0x30 and 0x34 come before the one shared by 0x38 to 0x3B)
        file.Seek(55760 + 3 * 16, SEEK_SET);
        Key key;
        if (file.ReadArray(key.data(), key.size()) == key.size()) {
            slot39_x = key;
        }
    }

    /// The keys file, or the key blob built into the program when there is none: its ":AES" section.
    void KeysFile() {
        const std::string path = FileUtil::GetUserPath(FileUtil::UserPath::SysDataDir) + KEYS_FILE;
        std::string text;
        if (FileUtil::Exists(path)) {
            FileUtil::ReadFileToString(true, path, text);
        } else {
#ifdef ENABLE_BUILTIN_KEYBLOB
            std::vector<u8> kiv(16);
            text.assign(default_keys_enc_size, ' ');
            CryptoPP::CBC_Mode<CryptoPP::AES>::Decryption(kiv.data(), kiv.size(), kiv.data())
                .ProcessData(reinterpret_cast<u8*>(text.data()), default_keys_enc, text.size());
#endif
        }
        std::istringstream s(text);
        std::string mode;
        std::string line;
        while (std::getline(s, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.starts_with(":")) {
                mode = line.substr(1);
                continue;
            }
            if (mode == "AES") {
                Line(line, true);
            }
        }
    }

    /// The older keys file (no sections; no generator constant there).
    void AesKeysFile() {
        const std::string path = FileUtil::GetUserPath(FileUtil::UserPath::SysDataDir) + AES_KEYS;
        std::string text;
        if (!FileUtil::Exists(path) || !FileUtil::ReadFileToString(true, path, text)) {
            return;
        }
        std::istringstream s(text);
        std::string line;
        while (std::getline(s, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            Line(line, false);
        }
    }
};

bool Complete(const Store& s) {
    for (const NfcSecret& secret : s.secrets) {
        if (secret.phrase.empty() || secret.seed.empty() || secret.hmac_key.empty()) {
            return false;
        }
    }
    return s.slot39_x && s.nfc_key_y; // (and the data key can be made)
}

Store& TheStore() {
    static Store store;
    static std::once_flag once;
    std::call_once(once, [] {
        store.BootRom();
        store.KeysFile();
        store.AesKeysFile();
        // (nothing in here may ask TheStore() again: the call_once is still running and would wait for itself)
        LOG_INFO(Core_ARM11, "os: amiibo keys: {}", Complete(store) ? "found" : "not all found");
    });
    return store;
}

} // namespace

bool AmiiboSecretsAvailable() {
    return Complete(TheStore());
}

const NfcSecret& AmiiboSecret(int which) {
    return TheStore().secrets.at(static_cast<std::size_t>(which));
}

Key AmiiboDataKey() {
    const Store& s = TheStore();
    if (s.slot39_x && s.nfc_key_y) { // NormalKey = (((KeyX ROL 2) XOR KeyY) + constant) ROL 87
        return Lrot(Add(Xor(Lrot(*s.slot39_x, 2), *s.nfc_key_y), s.generator), 87);
    }
    return Key{}; // (as the emulator's key store: no key without both halves)
}

const Key& AmiiboIv() {
    return TheStore().nfc_iv;
}

} // namespace Os::Keys
