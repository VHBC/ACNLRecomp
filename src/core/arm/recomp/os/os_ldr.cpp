// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* ldr:ro, the module loader. The game keeps most of its code in modules (CRO files: the town, the indoors, each kind
   of shop, ...): it reads one into its memory and asks here to make it code, linked with the main program and the
   modules already loaded, and later to take it out again. A play session does that well over a hundred times.

   The service decides what happens when, in the order a 3DS does it. The linking itself is Os::Linker's (os.h); the
   recompiled functions of a module are switched on and off through recomp_events.h as it comes and goes. */

#include <map>
#include "common/logging/log.h"
#include "core/arm/recomp/os/os.h"
#include "core/arm/recomp/os_census.h"
#include "core/arm/recomp/recomp_events.h"

namespace Os {

namespace {

constexpr u32 kAlreadyInitialized = 0xD9612FF9, kNotInitialized = 0xD9612FF8, kTooSmall = 0xE0E12C1F,
              kMisalignedAddress = 0xD9012FF1, kMisalignedSize = 0xD9012FF2, kIllegalAddress = 0xE1612C0F,
              kInvalidMemoryState = 0xD8A12C08, kNotLoaded = 0xD8A12C0D, kZeroIsNotZero = 0xE1612C1D;
constexpr u32 kHeaderSize = 0x138;
constexpr u32 kImage = 0x00100000, kImageEnd = 0x04000000; // where a program's code may be
constexpr u32 kRead = 1, kReadWrite = 3, kReadExecute = 5;

class Ldr final : public Service {
public:
    explicit Ldr(Host& os_) : os(os_) {}

    void Disconnected(const void* session) override {
        roots.erase(session);
    }

    void Handle(Request& r) override {
        u32* const c = r.cmd;
        u32& root = roots[r.session]; // this connection's list of modules (0: not set up)
        Linker& linker = os.Modules();
        switch (r.Command()) {
        case 0x0001: { // Initialize (the root's file in memory, its size, where to map it; the calling process)
            const u32 buffer = c[1], size = c[2], addr = c[3];
            r.Answer(1, 0);
            if (root != 0) {
                c[1] = kAlreadyInitialized;
            } else if (size < kHeaderSize) {
                c[1] = kTooSmall;
            } else if ((buffer & 0xFFF) || (addr & 0xFFF)) {
                c[1] = kMisalignedAddress;
            } else if (size & 0xFFF) {
                c[1] = kMisalignedSize;
            } else if (!linker.IsPlainMemory(buffer, size)) {
                c[1] = kInvalidMemoryState;
            } else if (addr < kImage || addr + size > kImageEnd) {
                c[1] = kIllegalAddress;
            } else if (const u32 mapped = linker.Map(addr, buffer, size, kRead)) {
                c[1] = mapped;
            } else {
                const auto crs = linker.At(addr);
                crs->InitRoot();
                c[1] = crs->Rebase(0, size, 0, 0, 0, 0, true);
                if (c[1] == 0) {
                    root = addr;
                }
            }
            break;
        }
        case 0x0002: // LoadCRR (the list of the modules' checksums, its size; the calling process): not checked
        case 0x0003: // UnloadCRR
            r.Answer(1, 0);
            break;
        case 0x0004:   // LoadCRO
        case 0x0009: { // LoadCRO_New: the same, with a linking mistake of the first corrected
            const u32 buffer = c[1], addr = c[2], size = c[3], data_addr = c[4], zero = c[5], data_size = c[6], bss_addr = c[7],
                      bss_size = c[8], fix_level = c[10], crr = c[11];
            const bool auto_link = (c[9] & 0xFF) != 0, fixed_linking = r.Command() == 0x0009;
            r.Answer(2, 0);
            c[2] = 0; // the size the module keeps
            if (root == 0) {
                c[1] = kNotInitialized;
            } else if (size < kHeaderSize) {
                c[1] = kTooSmall;
            } else if ((buffer & 0xFFF) || (addr & 0xFFF)) {
                c[1] = kMisalignedAddress;
            } else if (size & 0xFFF) {
                c[1] = kMisalignedSize;
            } else if (!linker.IsPlainMemory(buffer, size)) {
                c[1] = kInvalidMemoryState;
            } else if (addr < kImage || addr + size > kImageEnd) {
                c[1] = kIllegalAddress;
            } else if (zero) {
                c[1] = kZeroIsNotZero;
            } else if (const u32 mapped = linker.Map(addr, buffer, size, kRead)) {
                c[1] = mapped;
            } else {
                const auto cro = linker.At(addr);
                const auto undo = [&](u32 result) { // (the whole file goes back to being the game's plain memory)
                    linker.Unmap(addr, buffer, size, kReadWrite);
                    c[1] = result;
                };
                if (const u32 e = cro->VerifyHash(size, crr)) {
                    undo(e);
                    break;
                }
                if (const u32 e = cro->Rebase(root, size, data_addr, data_size, bss_addr, bss_size, false)) {
                    undo(e);
                    break;
                }
                if (const u32 e = cro->Link(root, fixed_linking)) {
                    undo(e);
                    break;
                }
                cro->Register(root, auto_link);
                const u32 fixed = cro->Fix(fix_level);
                if (fixed != size) { // what linking needed and nothing needs any more goes back to the game
                    if (const u32 e = linker.Unmap(addr + fixed, buffer + fixed, size - fixed, kReadWrite)) {
                        undo(e);
                        break;
                    }
                }
                u32 code = 0, code_size = 0;
                cro->ExecutablePages(&code, &code_size);
                if (code) {
                    if (const u32 e = linker.Protect(code, code_size, kReadExecute)) {
                        undo(e);
                        break;
                    }
                }
                linker.CodeChanged(addr, size);
                LOG_INFO(Core_ARM11, "os: module \"{}\" loaded at {:08X}, to {:08X}", cro->Name(), addr, addr + fixed);
                if (::Core::OsCensusOn()) { // (for comparing two linkers: what the module, its data and the root are now)
                    LOG_INFO(Core_ARM11, "os: linked {}: file {:08X} data {:08X} zeroed {:08X} root {:08X}", cro->Name(),
                             Sum(addr, fixed), Sum(data_addr, data_size), Sum(bss_addr, bss_size),
                             Sum(root, linker.At(root)->FileSize()));
                }
                ::Core::RecompCroLoaded(cro->Name(), addr); // its recompiled functions count from here
                c[1] = 0;
                c[2] = fixed;
            }
            break;
        }
        case 0x0005: { // UnloadCRO (where it is mapped, 0, its file in memory; the calling process)
            const u32 addr = c[1], buffer = c[3];
            r.Answer(1, 0);
            const auto cro = linker.At(addr);
            if (root == 0) {
                c[1] = kNotInitialized;
            } else if (addr & 0xFFF) {
                c[1] = kMisalignedAddress;
            } else if (!cro->IsLoaded()) {
                c[1] = kNotLoaded;
            } else {
                LOG_INFO(Core_ARM11, "os: module \"{}\" unloaded", cro->Name());
                ::Core::RecompCroUnloaded(cro->Name());
                const u32 fixed = cro->FixedSize();
                cro->Unregister(root);
                if (const u32 e = cro->Unlink(root)) {
                    c[1] = e;
                    break;
                }
                if (!cro->IsFixed()) { // (so that it could be loaded again)
                    if (const u32 e = cro->ClearRelocations()) {
                        c[1] = e;
                        break;
                    }
                }
                cro->Unrebase(false);
                c[1] = linker.Unmap(addr, buffer, fixed, kReadWrite);
                linker.CodeChanged(addr, fixed);
                if (::Core::OsCensusOn()) {
                    LOG_INFO(Core_ARM11, "os: unlinked: file {:08X} root {:08X}", Sum(buffer, fixed),
                             Sum(root, linker.At(root)->FileSize()));
                }
            }
            break;
        }
        case 0x0006:   // LinkCRO (where it is mapped; the calling process)
        case 0x0007: { // UnlinkCRO
            const u32 addr = c[1];
            r.Answer(1, 0);
            const auto cro = linker.At(addr);
            if (root == 0) {
                c[1] = kNotInitialized;
            } else if (addr & 0xFFF) {
                c[1] = kMisalignedAddress;
            } else if (!cro->IsLoaded()) {
                c[1] = kNotLoaded;
            } else {
                c[1] = r.Command() == 0x0006 ? cro->Link(root, false) : cro->Unlink(root);
            }
            break;
        }
        case 0x0008: { // Shutdown (the root's file in memory; the calling process)
            const u32 buffer = c[1];
            r.Answer(1, 0);
            if (root == 0) {
                c[1] = kNotInitialized;
            } else {
                const auto crs = linker.At(root);
                crs->Unrebase(true);
                c[1] = linker.Unmap(root, buffer, crs->FileSize(), kReadWrite);
                root = 0;
            }
            break;
        }
        default:
            Unknown(r, "ldr:ro");
        }
    }

private:
    /// A checksum of a stretch of the game's memory.
    u32 Sum(u32 addr, u32 size) {
        std::vector<u8> bytes(size);
        if (size) {
            os.ReadBlock(addr, bytes.data(), size);
        }
        u32 sum = 0x811C9DC5;
        for (const u8 b : bytes) {
            sum = (sum ^ b) * 0x01000193;
        }
        return sum;
    }

    Host& os;
    std::map<const void*, u32> roots;
};

} // namespace

std::shared_ptr<Service> MakeLdr(Host& os) {
    return std::make_shared<Ldr>(os);
}

} // namespace Os
