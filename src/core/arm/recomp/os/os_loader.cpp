// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The recomp's own loader: reads the game out of its file (a decrypted .3ds card image) into an Os::Program, what
   the kernel and the address space start from. Nothing here knows the emulator.

   The file, as far as it matters:
     the card (NCSD)        a header naming up to eight partitions, in units of 0x200 bytes; the first is the game
     the game (NCCH)        a header: its ID, and where its three parts are
       the extended header  where the code goes (text, read-only data, data, the zeroed part after it), the stack's
                            size, the first thread's priority and core, and what the kernel should allow and map
       ExeFS                a small file system: ".code" is the program, its three segments one after the other
       RomFS                the game's data files (not read here: the file service's business)

   The game may also be the program by itself (.cxi) or in an installable file (.cia): ProgramOffset finds it. Its
   code may be compressed (the 3DS's own scheme, BlzDecompress). Encrypted files are refused with a reason: the
   player decrypts their copy first (GodMode9). */

#include <cstring>
#include "common/file_util.h"
#include "common/logging/log.h"
#include "core/arm/recomp/os/os_kernel.h"

namespace Os {

namespace {

constexpr u32 kUnit = 0x200, kPage = 0x1000;

u32 U32(const std::vector<u8>& d, std::size_t at) {
    u32 v;
    std::memcpy(&v, d.data() + at, 4);
    return v;
}
u64 U64(const std::vector<u8>& d, std::size_t at) {
    u64 v;
    std::memcpy(&v, d.data() + at, 8);
    return v;
}

bool Read(FileUtil::IOFile& f, u64 offset, std::size_t size, std::vector<u8>& out) {
    out.resize(size);
    return f.Seek(static_cast<s64>(offset), SEEK_SET) && f.ReadBytes(out.data(), size) == size;
}

u32 BigU32(const std::vector<u8>& d, std::size_t at) {
    return static_cast<u32>(d[at]) << 24 | static_cast<u32>(d[at + 1]) << 16 | static_cast<u32>(d[at + 2]) << 8 |
           d[at + 3];
}

/// The 3DS's code compression: LZ77 read from the end backwards; the last 8 bytes say how. In place.
bool BlzDecompress(std::vector<u8>& data) {
    if (data.size() < 8) {
        return false;
    }
    const u32 info = U32(data, data.size() - 8), extra = U32(data, data.size() - 4);
    const u32 header = info >> 24, encoded = info & 0xFFFFFF;
    if (encoded > data.size() || header < 8 || header > encoded) {
        return false;
    }
    const std::size_t packed = data.size();
    data.resize(packed + extra);
    std::size_t src = packed - header, dst = data.size();
    const std::size_t stop = packed - encoded;
    while (src > stop) {
        u8 flags = data[--src];
        for (int i = 0; i < 8 && src > stop; i++, flags <<= 1) {
            if (flags & 0x80) {
                if (src < stop + 2) {
                    return false;
                }
                src -= 2;
                const u32 v = data[src] | data[src + 1] << 8;
                const std::size_t n = ((v >> 12) & 0xF) + 3, back = (v & 0xFFF) + 3;
                for (std::size_t k = 0; k < n; k++) {
                    if (dst == 0 || dst - 1 + back >= data.size()) {
                        return false;
                    }
                    dst--;
                    data[dst] = data[dst + back];
                }
            } else {
                if (dst == 0) {
                    return false;
                }
                data[--dst] = data[--src];
            }
        }
    }
    return true;
}

} // namespace

bool ProgramOffset(const std::string& rom_path, u64* at, std::string* why) {
    std::string none;
    std::string& reason = why ? *why : none;
    FileUtil::IOFile f(rom_path, "rb");
    std::vector<u8> head, ncch;
    if (!f.IsOpen() || !Read(f, 0, 0x200, head)) {
        reason = "the game's file cannot be read";
        return false;
    }
    u64 base = 0;
    bool cia_encrypted = false;
    if (std::memcmp(head.data() + 0x100, "NCSD", 4) == 0) { // a card image: the first partition
        base = static_cast<u64>(U32(head, 0x120)) * kUnit;
    } else if (std::memcmp(head.data() + 0x100, "NCCH", 4) == 0) { // the program by itself
        base = 0;
    } else if (U32(head, 0) == 0x2020) { // an installable file: header, certificates, ticket, TMD, then the contents
        const auto align = [](u64 x) { return (x + 63) & ~u64{63}; };
        const u64 tmd_at = align(0x2020) + align(U32(head, 8)) + align(U32(head, 12));
        const u32 tmd_size = U32(head, 16);
        std::vector<u8> tmd;
        if (tmd_size < 0x200 || tmd_size > 0x100000 || !Read(f, tmd_at, tmd_size, tmd)) {
            reason = "the .cia file is damaged";
            return false;
        }
        std::size_t sig = 0;
        switch (BigU32(tmd, 0)) {
        case 0x10000: case 0x10003: sig = 0x200 + 0x3C; break;
        case 0x10001: case 0x10004: sig = 0x100 + 0x3C; break;
        case 0x10002: case 0x10005: sig = 0x3C + 0x40; break;
        default: reason = "the .cia file is damaged"; return false;
        }
        const std::size_t h = 4 + sig, chunks = h + 0xC4 + 64 * 0x24;
        const u32 count = static_cast<u32>(tmd[h + 0x9E]) << 8 | tmd[h + 0x9F];
        u64 pos = align(tmd_at + tmd_size);
        bool found = false;
        for (u32 i = 0; i < count && chunks + i * 0x30 + 0x30 <= tmd.size(); i++) {
            const std::size_t c = chunks + i * 0x30;
            const u32 index = static_cast<u32>(tmd[c + 4]) << 8 | tmd[c + 5];
            const u32 type = static_cast<u32>(tmd[c + 6]) << 8 | tmd[c + 7];
            const u64 size = static_cast<u64>(BigU32(tmd, c + 8)) << 32 | BigU32(tmd, c + 12);
            if (index == 0) {
                base = pos;
                cia_encrypted = type & 1;
                found = true;
                break;
            }
            pos += align(size);
        }
        if (!found) {
            reason = "the .cia file has no game in it";
            return false;
        }
    } else {
        reason = "the file is not a 3DS game (.3ds, .cci, .cxi or .cia)";
        return false;
    }
    if (cia_encrypted || !Read(f, base, 0x200, ncch) || std::memcmp(ncch.data() + 0x100, "NCCH", 4) != 0) {
        reason = "the game's file is encrypted: decrypt it first (GodMode9: \"Decrypt file\")";
        return false;
    }
    if (!(ncch[0x188 + 7] & 0x04)) {
        reason = "the game's file is encrypted: decrypt it first (GodMode9: \"Decrypt file\")";
        return false;
    }
    *at = base;
    return true;
}

u64 ProgramIdOf(const std::string& rom_path) {
    u64 game = 0;
    if (!ProgramOffset(rom_path, &game)) {
        return 0;
    }
    FileUtil::IOFile f(rom_path, "rb");
    std::vector<u8> ncch;
    if (!f.IsOpen() || !Read(f, game, 0x200, ncch)) {
        return 0;
    }
    return U64(ncch, 0x118);
}

std::vector<u8> IconOf(const std::string& rom_path) {
    u64 game = 0;
    if (!ProgramOffset(rom_path, &game)) {
        return {};
    }
    FileUtil::IOFile f(rom_path, "rb");
    std::vector<u8> ncch, exefs;
    if (!f.IsOpen() || !Read(f, game, 0x200, ncch) || U32(ncch, 0x1A4) == 0) {
        return {}; // (not a program, encrypted, or no ExeFS)
    }
    const u64 exefs_at = game + static_cast<u64>(U32(ncch, 0x1A0)) * kUnit;
    if (!Read(f, exefs_at, 0x200, exefs)) {
        return {};
    }
    for (int i = 0; i < 10; i++) { // the ExeFS header: ten entries of name (8), offset, size
        if (std::memcmp(exefs.data() + 16 * i, "icon\0\0\0\0", 8) != 0) {
            continue;
        }
        std::vector<u8> icon;
        if (!Read(f, exefs_at + 0x200 + U32(exefs, 16 * i + 8), U32(exefs, 16 * i + 12), icon)) {
            return {};
        }
        return icon;
    }
    return {};
}

u32 MemoryMode(const Program& program, bool new_model) {
    if (!new_model) {
        return program.system_mode; // (0, or what the game's file asks for)
    }
    return program.new_model_mode == 2 ? 7 : 6;
}

std::optional<Program> LoadProgram(const std::string& rom_path, std::string* why) {
    const auto fail = [why](const char* reason) -> std::optional<Program> {
        *why = reason;
        return std::nullopt;
    };
    FileUtil::IOFile f(rom_path, "rb"); // (the program's file layer: on a phone the path is a content address)
    if (!f.IsOpen()) {
        return fail("the game's file cannot be opened");
    }
    std::vector<u8> ncch, ex, exefs;
    u64 game = 0;
    if (!ProgramOffset(rom_path, &game, why)) {
        return std::nullopt;
    }
    if (!Read(f, game, 0x200, ncch)) {
        return fail("the game's file cannot be read");
    }
    if (U32(ncch, 0x180) < 0x400 || !Read(f, game + 0x200, 0x400, ex)) {
        return fail("the game's file has no extended header");
    }
    const bool compressed = ex[0x0D] & 1; // (most games' code is: BlzDecompress below)

    Program p;
    p.name = std::string(reinterpret_cast<const char*>(ex.data()), strnlen(reinterpret_cast<const char*>(ex.data()), 8));
    p.program_id = U64(ncch, 0x118);
    // Where the code goes: each segment an address, a size in pages, and how many bytes of it the file has
    p.text = {U32(ex, 0x10), U32(ex, 0x14) * kPage};
    p.rodata = {U32(ex, 0x20), U32(ex, 0x24) * kPage};
    const u32 bss = (U32(ex, 0x3C) + 0xFFF) & ~0xFFFu;          // the zeroed part, after the data
    p.data = {U32(ex, 0x30), U32(ex, 0x34) * kPage + bss};
    p.stack_size = U32(ex, 0x1C);
    p.entry = p.text.addr;
    // What the game is to the system (the "ARM11 local capabilities" at 0x200)
    p.new_model_mode = ex[0x20D];
    // ACNL (Welcome amiibo, USA), the game this build was recompiled for: the New 3DS 178 MB memory mode instead
    // of its 124 MB one, the extra going into its regular heap, which the recompiled game's native mod sizes its
    // own heaps from (recomp/patches.txt, "G."). (The emulator's loader does the same.)
    if (U64(ex, 0x200) == 0x0004000000198E00ull && p.new_model_mode == 1) {
        p.new_model_mode = 2;
    }
    p.core = ex[0x20E] & 3;
    p.system_mode = ex[0x20E] >> 4;
    p.priority = ex[0x20F];
    const u16 schedule = static_cast<u16>(ex[0x210] | ex[0x211] << 8);
    const u32 max_cpu = schedule & 0x7F, schedule_mode = (schedule >> 7) & 1;
    if (ex[0x36F] != 0) {
        return fail("the game's file is not an application's");
    }
    // Its share of the second core: what it may ask for at most, and what it has before it asks
    if (schedule_mode == 0 && max_cpu == 0) { // (a game from before these were set: the system's defaults)
        p.cpu_limit = 80;
        p.cpu_share = 25;
    } else {
        p.cpu_limit = max_cpu;
        p.cpu_share = 0;
    }
    // What the kernel allows and maps for it (28 descriptors at 0x370; told apart by their leading one bits)
    p.region = 0;
    for (std::size_t i = 0; i < 28; i++) {
        const u32 d = U32(ex, 0x370 + 4 * i), type = d >> 20;
        if (d == 0xFFFFFFFF) {
            continue;
        }
        if ((type & 0xFF8) == 0xFF0) { // flags: bit 6 shared device memory, bits 8-11 the region its memory is from
            p.shared_device_memory = (d >> 6) & 1;
            const u32 region = (d >> 8) & 0xF; // 1 application, 2 system, 3 base
            p.region = region >= 1 && region <= 3 ? region - 1 : 0;
        } else if ((type & 0xFFE) == 0xFF8) { // a range of addresses to map: this descriptor and the next
            if (i + 1 >= 28 || ((U32(ex, 0x370 + 4 * (i + 1)) >> 20) & 0xFFE) != 0xFF8) {
                continue;
            }
            const u32 end = U32(ex, 0x370 + 4 * ++i);
            Program::Mapping m;
            m.addr = d << 12;
            m.size = m.addr < (end << 12) ? (end << 12) - m.addr : 0;
            m.read_only = (d >> 20) & 1;
            m.flag = (end >> 20) & 1;
            p.mappings.push_back(m);
        } else if ((type & 0xFFF) == 0xFFE) { // one page to map
            p.mappings.push_back({d << 12, kPage, false, false});
        } else if ((type & 0xFE0) == 0xFC0) { // the kernel version it was made for
            p.kernel_version = d & 0xFFFF;
        }
    }

    // The program itself: ".code" in ExeFS
    const u64 exefs_at = game + static_cast<u64>(U32(ncch, 0x1A0)) * kUnit;
    if (!Read(f, exefs_at, 0x200, exefs)) {
        return fail("the game's file has no ExeFS");
    }
    for (std::size_t i = 0; i < 8; i++) {
        if (std::memcmp(exefs.data() + 16 * i, ".code\0\0\0", 8) != 0) {
            continue;
        }
        const u32 offset = U32(exefs, 16 * i + 8), size = U32(exefs, 16 * i + 12);
        const u32 whole = p.text.size + p.rodata.size + p.data.size;
        if (size > whole) {
            return fail("the game's code is bigger than its extended header says");
        }
        if (!Read(f, exefs_at + 0x200 + offset, size, p.image)) {
            return fail("the game's code cannot be read");
        }
        if (compressed && (!BlzDecompress(p.image) || p.image.size() > whole)) {
            return fail("the game's code does not decompress");
        }
        p.image.resize(whole, 0); // (the zeroed part)
        return p;
    }
    return fail("the game's file has no code");
}

} // namespace Os
