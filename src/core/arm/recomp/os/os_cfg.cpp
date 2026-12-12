// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* cfg:u, the console's settings: the user's name, birthday, language, country, sound mode, ... as blocks by ID.

   The blocks are read from the console's own settings file, in the 3DS's format, where the emulator keeps it
   (<user>/nand/data/<console>/sysdata/00010017/00000000/config), so the settings are the ones the user has. The
   file: u16 entry count, u16 0x455C, then entries of 12 bytes {u32 block ID; u32 offset of the data in the file, or
   the data itself when it is 4 bytes or less; u16 size; u16 access flags}. The game only reads. */

#include <array>
#include <cstdio>
#include <cstring>
#include <vector>
#include "common/file_util.h"
#include "common/logging/log.h"
#include "core/arm/recomp/os/os.h"

namespace Os {

namespace {

// ---- SHA-256 (the console hash the game asks for is one) ----
struct Sha256 {
    u32 h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    static u32 Ror(u32 x, int n) {
        return (x >> n) | (x << (32 - n));
    }
    void Block(const u8* p) {
        static const u32 k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
            0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
            0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
            0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
            0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
            0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        u32 w[64];
        for (int i = 0; i < 16; i++) {
            w[i] = static_cast<u32>(p[4 * i]) << 24 | static_cast<u32>(p[4 * i + 1]) << 16 | static_cast<u32>(p[4 * i + 2]) << 8 |
                   p[4 * i + 3];
        }
        for (int i = 16; i < 64; i++) {
            const u32 s0 = Ror(w[i - 15], 7) ^ Ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const u32 s1 = Ror(w[i - 2], 17) ^ Ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        u32 a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; i++) {
            const u32 t1 = hh + (Ror(e, 6) ^ Ror(e, 11) ^ Ror(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            const u32 t2 = (Ror(a, 2) ^ Ror(a, 13) ^ Ror(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += hh;
    }
    /// The digest of a short message (under 56 bytes: one block).
    static std::array<u8, 32> Of(const u8* data, u32 size) {
        Sha256 s;
        u8 block[64] = {};
        std::memcpy(block, data, size);
        block[size] = 0x80;
        const u64 bits = static_cast<u64>(size) * 8;
        for (int i = 0; i < 8; i++) {
            block[63 - i] = static_cast<u8>(bits >> (8 * i));
        }
        s.Block(block);
        std::array<u8, 32> out;
        for (int i = 0; i < 8; i++) {
            out[4 * i] = static_cast<u8>(s.h[i] >> 24);
            out[4 * i + 1] = static_cast<u8>(s.h[i] >> 16);
            out[4 * i + 2] = static_cast<u8>(s.h[i] >> 8);
            out[4 * i + 3] = static_cast<u8>(s.h[i]);
        }
        return out;
    }
};

// results of the config module (64): permanent (27), "wrong argument" (8), with the description
constexpr u32 kNotFound = 0xD90103FA;   // 1018: no such block
constexpr u32 kNotAllowed = 0xD90103EA; // 1002: the block is not for whoever asks
constexpr u32 kWrongSize = 0xD90103EC;  // 1004
constexpr u32 kUserRead = 2, kSystemRead = 8, kAnyone = 0xE; // access flags: applications may read; the system; any
constexpr u32 kRegionUsa = 1;            // the game this is written for is the American one

class Cfg final : public Service {
public:
    explicit Cfg(Host& os) {
        const std::string path = os.UserDir() + "nand/data/00000000000000000000000000000000/sysdata/00010017/00000000/config";
        FileUtil::IOFile f(path, "rb"); // (the program's file layer: a phone's storage is not reached by plain paths)
        if (f.IsOpen()) {
            file.resize(0x8000);
            const std::size_t got = f.ReadBytes(file.data(), file.size());
            if (got < 0x455C) {
                file.clear();
            }
        }
        if (file.empty()) {
            LOG_ERROR(Core_ARM11, "os: cfg:u: no console settings file at {}: every block is missing", path);
        }
    }

    void Handle(Request& r) override {
        switch (r.Command()) {
        case 0x0001: { // GetConfig (size, block ID; a buffer to fill)
            const u32 size = r.cmd[1], id = r.cmd[2], descriptor = r.cmd[3], addr = r.cmd[4];
            std::vector<u8> data(size, 0);
            const u32 result = Block(id, size, kUserRead, data.data());
            if (size) {
                r.os.WriteBlock(addr, data.data(), size); // (the emulator's service writes the zeros on an error too)
            }
            r.Answer(1, 2, result);
            r.cmd[2] = descriptor;
            r.cmd[3] = addr;
            break;
        }
        case 0x0002: // GetRegion
            r.Answer(2, 0);
            r.cmd[2] = kRegionUsa;
            break;
        case 0x0003: { // GetTransferableId (salt): a number for this console and this program, the same every time
            const u32 salt = r.cmd[1] & 0x000FFFFF;
            u8 buffer[12] = {};
            const u32 result = Block(0x00090001, 8, kAnyone, buffer); // console unique ID 2
            r.Answer(3, 0, result);
            if (result == kOk) {
                std::memcpy(buffer + 8, &salt, 4);
                const std::array<u8, 32> hash = Sha256::Of(buffer, 12);
                std::memcpy(&r.cmd[2], hash.data() + 24, 4);
                std::memcpy(&r.cmd[3], hash.data() + 28, 4);
            } else {
                r.cmd[2] = r.cmd[3] = 0;
            }
            break;
        }
        case 0x0004: // IsCoppacsSupported: the American console is
            r.Answer(2, 0);
            r.cmd[2] = 1;
            break;
        case 0x0005:   // GetSystemModel: the console model block's first byte
        case 0x0006: { // GetModelNintendo2DS: whether that is anything but a 2DS (3)
            u8 model[4] = {};
            const u32 result = Block(0x000F0004, 4, kSystemRead, model);
            r.Answer(2, 0, result);
            r.cmd[2] = r.Command() == 0x0005 ? model[0] : (model[0] != 3);
            break;
        }
        default:
            Unknown(r, "cfg:u");
        }
    }

private:
    /// A block's data by its ID: -> the result (the size and the access have to match the file's).
    u32 Block(u32 id, u32 size, u32 access, u8* out) const {
        if (file.empty()) {
            return kNotFound;
        }
        u16 count;
        std::memcpy(&count, file.data(), 2);
        for (u32 i = 0; i < count && i < 1479; i++) {
            const u8* e = file.data() + 4 + 12 * i;
            u32 entry_id, offset;
            u16 entry_size, flags;
            std::memcpy(&entry_id, e, 4);
            std::memcpy(&offset, e + 4, 4);
            std::memcpy(&entry_size, e + 8, 2);
            std::memcpy(&flags, e + 10, 2);
            if (entry_id != id) {
                continue;
            }
            if (!(flags & access)) {
                return kNotAllowed;
            }
            if (entry_size != size) {
                return kWrongSize;
            }
            if (size <= 4) {
                std::memcpy(out, e + 4, size);
            } else if (offset + size <= file.size()) {
                std::memcpy(out, file.data() + offset, size);
            } else {
                return kNotFound;
            }
            return kOk;
        }
        LOG_ERROR(Core_ARM11, "os: cfg:u: the console settings have no block {:08X} (size {})", id, size);
        return kNotFound;
    }

    std::vector<u8> file;
};

} // namespace

std::shared_ptr<Service> MakeCfg(Host& os) {
    return std::make_shared<Cfg>(os);
}

} // namespace Os
