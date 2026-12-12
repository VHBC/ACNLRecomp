// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The recomp's own storage (os_storage.h): which archive is what, on top of the folder archives (os_disk.h) and the
   game's data image (os_romfs.h). What each archive answers, down to the result codes, is what the emulator's
   answered: the game was only ever seen to work against that, and its save depends on it. */

#include <cstring>
#include <map>
#include <set>
#include "common/file_util.h"
#include "common/logging/log.h"
#include "core/arm/recomp/os/os_disk.h"
#include "core/arm/recomp/os/os_kernel.h" // (ProgramOffset)
#include "core/arm/recomp/os/os_romfs.h"
#include "core/arm/recomp/os/os_storage.h"

namespace Os {

namespace {

using Disk::ArchiveBackend;
using Disk::DirectoryBackend;
using Disk::FileBackend;
using Disk::Mode;
using Disk::Path;

// The archives, by the 3DS's ID
constexpr u32 kSelf = 3, kSave = 4, kExtData = 6, kSharedExtData = 7, kSdmc = 9, kSdmcWriteOnly = 0xA,
              kBossExtData = 0x12345678, kSystemData = 0x2345678A;
constexpr u32 kUnit = 0x200;

constexpr Result kNotImplemented(ErrorDescription::NotImplemented, ErrorModule::FS, ErrorSummary::NotSupported,
                                 ErrorLevel::Permanent);

// ---- files and directories as the file service takes them ----

class OwnFile final : public FileData {
public:
    explicit OwnFile(std::unique_ptr<FileBackend> backend_) : backend(std::move(backend_)) {}
    u32 Read(u64 offset, u32 size, u8* out, u32* done) override {
        const auto read = backend->Read(offset, size, out);
        *done = read.Succeeded() ? static_cast<u32>(*read < size ? *read : size) : 0;
        return read.Code().raw;
    }
    u32 Write(u64 offset, u32 size, bool flush, bool stamp, const u8* in, u32* done) override {
        const auto written = backend->Write(offset, size, flush, stamp, in);
        *done = written.Succeeded() ? static_cast<u32>(*written) : 0;
        return written.Code().raw;
    }
    u64 Size() override {
        return backend->GetSize();
    }
    void Resize(u64 size) override {
        backend->SetSize(size);
    }
    void Flush() override {
        backend->Flush();
    }
    void Close() override {
        backend->Close();
    }

private:
    std::unique_ptr<FileBackend> backend;
};

class OwnDir final : public DirData {
public:
    explicit OwnDir(std::unique_ptr<DirectoryBackend> backend_) : backend(std::move(backend_)) {}
    u32 Read(u32 count, u8* entries) override {
        std::vector<Disk::Entry> list(count);
        const u32 read = backend->Read(count, list.data());
        std::memcpy(entries, list.data(), static_cast<std::size_t>(read) * sizeof(Disk::Entry));
        return read;
    }
    void Close() override {
        backend->Close();
    }

private:
    std::unique_ptr<DirectoryBackend> backend;
};

/// A file of an archive that is read both here and from the fallback, and compared (StorageConfig::check).
class CheckedFile final : public FileData {
public:
    CheckedFile(std::unique_ptr<FileData> ours_, std::unique_ptr<FileData> theirs_, std::string what_)
        : ours(std::move(ours_)), theirs(std::move(theirs_)), what(std::move(what_)) {}
    u32 Read(u64 offset, u32 size, u8* out, u32* done) override {
        const u32 result = ours->Read(offset, size, out, done);
        std::vector<u8> other(size);
        u32 other_done = 0;
        const u32 other_result = theirs->Read(offset, size, other.data(), &other_done);
        reads++;
        bytes += *done;
        if (reads % 500 == 0) {
            LOG_INFO(Core_ARM11, "os: storage check: {}: {} reads so far, {:#x} bytes, {} differences from the emulator's", what, reads,
                     bytes, differences);
        }
        if (result != other_result || *done != other_done || std::memcmp(out, other.data(), *done) != 0) {
            if (differences++ < 8) {
                LOG_ERROR(Core_ARM11, "os: storage check: {} read {:#x}+{:#x}: {:08X} {:#x} bytes, the emulator's {:08X} {:#x} bytes{}",
                          what, offset, size, result, *done, other_result, other_done,
                          result == other_result && *done == other_done ? ", different bytes" : "");
            }
        }
        return result;
    }
    u32 Write(u64 offset, u32 size, bool flush, bool stamp, const u8* in, u32* done) override {
        return ours->Write(offset, size, flush, stamp, in, done);
    }
    u64 Size() override {
        const u64 size = ours->Size();
        if (size != theirs->Size() && differences++ < 8) {
            LOG_ERROR(Core_ARM11, "os: storage check: {} is {:#x} bytes, the emulator's {:#x}", what, size, theirs->Size());
        }
        return size;
    }
    void Resize(u64 size) override {
        ours->Resize(size);
    }
    void Flush() override {
        ours->Flush();
    }
    void Close() override {
        LOG_INFO(Core_ARM11, "os: storage check: {}: {} reads, {:#x} bytes, {} differences from the emulator's", what, reads, bytes,
                 differences);
        ours->Close();
        theirs->Close();
    }

private:
    std::unique_ptr<FileData> ours, theirs;
    std::string what;
    u64 reads = 0, bytes = 0, differences = 0;
};

// ---- the game's own data ----

/// A RomFS image as a file: the game reads it as one stream and finds its files in it itself.
class RomFsFile final : public FileBackend {
public:
    explicit RomFsFile(std::shared_ptr<Disk::RomFSReader> reader_) : reader(std::move(reader_)) {}
    ResultVal<std::size_t> Read(u64 offset, std::size_t length, u8* buffer) const override {
        return reader->ReadFile(offset, length, buffer);
    }
    ResultVal<std::size_t> Write(u64, std::size_t, bool, bool, const u8*) override {
        return std::size_t{0};
    }
    u64 GetSize() const override {
        return reader->GetSize();
    }
    bool SetSize(u64) const override {
        return false;
    }
    bool Close() override {
        return true;
    }
    void Flush() const override {}

private:
    std::shared_ptr<Disk::RomFSReader> reader;
};

/// A whole image in memory (the system's data that comes with the program).
class MemoryFile final : public FileBackend {
public:
    explicit MemoryFile(std::vector<u8> bytes_) : bytes(std::move(bytes_)) {}
    ResultVal<std::size_t> Read(u64 offset, std::size_t length, u8* buffer) const override {
        if (offset >= bytes.size()) {
            return std::size_t{0};
        }
        const std::size_t n = static_cast<std::size_t>(std::min<u64>(length, bytes.size() - offset));
        std::memcpy(buffer, bytes.data() + offset, n);
        return n;
    }
    ResultVal<std::size_t> Write(u64, std::size_t, bool, bool, const u8*) override {
        return std::size_t{0};
    }
    u64 GetSize() const override {
        return bytes.size();
    }
    bool SetSize(u64) const override {
        return false;
    }
    bool Close() override {
        return true;
    }
    void Flush() const override {}

private:
    std::vector<u8> bytes;
};

/// The icon, the banner or the logo: read whole or not at all.
class SectionFile final : public FileBackend {
public:
    explicit SectionFile(std::shared_ptr<std::vector<u8>> data_) : data(std::move(data_)) {}
    ResultVal<std::size_t> Read(u64 offset, std::size_t length, u8* buffer) const override {
        if (offset != 0) {
            return Disk::ResultUnsupportedOpenFlags;
        }
        if (length != data->size()) {
            return Disk::ResultIncorrectExefsReadSize;
        }
        std::memcpy(buffer, data->data(), data->size());
        return data->size();
    }
    ResultVal<std::size_t> Write(u64, std::size_t, bool, bool, const u8*) override {
        return Disk::ResultUnsupportedOpenFlags;
    }
    u64 GetSize() const override {
        return data->size();
    }
    bool SetSize(u64) const override {
        return false;
    }
    bool Close() override {
        return true;
    }
    void Flush() const override {}

private:
    std::shared_ptr<std::vector<u8>> data;
};

/// What the game's card image holds besides its code.
struct GameData {
    std::shared_ptr<Disk::RomFSReader> romfs;
    std::shared_ptr<std::vector<u8>> icon, banner, logo;
};

/// An archive nothing can be changed in.
class ReadOnlyArchive : public ArchiveBackend {
public:
    Result DeleteFile(const Path&) const override {
        return Disk::ResultUnsupportedOpenFlags;
    }
    Result RenameFile(const Path&, const Path&) const override {
        return Disk::ResultUnsupportedOpenFlags;
    }
    Result DeleteDirectory(const Path&) const override {
        return Disk::ResultUnsupportedOpenFlags;
    }
    Result DeleteDirectoryRecursively(const Path&) const override {
        return Disk::ResultUnsupportedOpenFlags;
    }
    Result CreateFile(const Path&, u64, u32) const override {
        return Disk::ResultUnsupportedOpenFlags;
    }
    Result CreateDirectory(const Path&, u32) const override {
        return Disk::ResultUnsupportedOpenFlags;
    }
    Result RenameDirectory(const Path&, const Path&) const override {
        return Disk::ResultUnsupportedOpenFlags;
    }
    ResultVal<std::unique_ptr<DirectoryBackend>> OpenDirectory(const Path&) override {
        return Disk::ResultUnsupportedOpenFlags;
    }
    u64 GetFreeBytes() const override {
        return 0;
    }
};

/// The game's own archive: its data image, and the icon, banner and logo by name.
class SelfArchive final : public ReadOnlyArchive {
public:
    explicit SelfArchive(const GameData& game_) : game(game_) {}
    std::string GetName() const override {
        return "the game's own data";
    }
    ResultVal<std::unique_ptr<FileBackend>> OpenFile(const Path& path, const Mode&, u32) override {
        if (path.GetType() != Disk::LowPathType::Binary) {
            return Disk::ResultInvalidPath;
        }
        const std::vector<u8> binary = path.AsBinary();
        if (binary.size() != 12) { // what (0 the data, 2 a named section, 5 an update's data), then the name
            return Disk::ResultInvalidPath;
        }
        u32 type;
        std::memcpy(&type, binary.data(), 4);
        switch (type) {
        case 0:
            if (!game.romfs) {
                return Disk::ResultRomfsNotFound;
            }
            return std::make_unique<RomFsFile>(game.romfs);
        case 5: // (an installed update's data: there is none; with one, the whole archive is the fallback's)
            return Disk::ResultRomfsNotFound;
        case 1:
            return Disk::ResultCommandNotAllowed;
        case 2: {
            const char* const raw = reinterpret_cast<const char*>(binary.data() + 4);
            const std::string name(raw, strnlen(raw, 8));
            const std::shared_ptr<std::vector<u8>>* section =
                name == "icon" ? &game.icon : name == "logo" ? &game.logo : name == "banner" ? &game.banner : nullptr;
            if (!section) {
                return Disk::ResultInvalidPath;
            }
            if (!*section) {
                return Disk::ResultExefsSectionNotFound;
            }
            return std::make_unique<SectionFile>(*section);
        }
        default:
            return Disk::ResultInvalidPath;
        }
    }

private:
    GameData game;
};

/// One of the system's data archives (the Mii parts, the bad word list, ...), from what comes with the program.
class SystemDataArchive final : public ArchiveBackend {
public:
    SystemDataArchive(u64 title_, const StorageConfig& config_) : title(title_), config(config_) {}
    std::string GetName() const override {
        return "system data";
    }
    ResultVal<std::unique_ptr<FileBackend>> OpenFile(const Path& path, const Mode&, u32) override {
        if (path.GetType() != Disk::LowPathType::Binary || path.AsBinary().size() != 0x14) {
            return Disk::ResultInvalidPath;
        }
        std::vector<u8> data;
        if (config.system_data) {
            data = config.system_data(static_cast<u32>(title >> 32), static_cast<u32>(title));
        }
        if (data.empty()) {
            return Disk::ResultNotFound;
        }
        return std::make_unique<MemoryFile>(std::move(data));
    }
    Result DeleteFile(const Path&) const override {
        return Result(ErrorDescription::NoData, ErrorModule::FS, ErrorSummary::Canceled, ErrorLevel::Status);
    }
    Result RenameFile(const Path&, const Path&) const override {
        return ResultUnknown;
    }
    Result DeleteDirectory(const Path&) const override {
        return ResultUnknown;
    }
    Result DeleteDirectoryRecursively(const Path&) const override {
        return ResultUnknown;
    }
    Result CreateFile(const Path&, u64, u32) const override {
        return Result(ErrorDescription::NotAuthorized, ErrorModule::FS, ErrorSummary::NotSupported, ErrorLevel::Permanent);
    }
    Result CreateDirectory(const Path&, u32) const override {
        return ResultUnknown;
    }
    Result RenameDirectory(const Path&, const Path&) const override {
        return ResultUnknown;
    }
    ResultVal<std::unique_ptr<DirectoryBackend>> OpenDirectory(const Path&) override {
        return ResultUnknown;
    }
    u64 GetFreeBytes() const override {
        return 0;
    }

private:
    u64 title;
    const StorageConfig& config;
};

// ---- the game's card image: where its data, icon, banner and logo are ----

u32 U32(const std::vector<u8>& d, std::size_t at) {
    u32 v;
    std::memcpy(&v, d.data() + at, 4);
    return v;
}

bool ReadAt(FileUtil::IOFile& f, u64 offset, std::size_t size, std::vector<u8>& out) {
    out.resize(size);
    return size == 0 || f.ReadAtBytes(out.data(), size, offset) == size;
}

/// -> what the card image holds; *why when the image is not one this reads (the archive is the fallback's then)
bool LoadGameData(const StorageConfig& config, GameData& game, std::string* why) {
    u64 base = 0; // (where the game is in its file: a card image, the program alone or a .cia, os_loader.cpp)
    if (!ProgramOffset(config.rom_path, &base, why)) {
        return false;
    }
    FileUtil::IOFile f(config.rom_path, "rb");
    std::vector<u8> ncch, exefs;
    if (!f.IsOpen() || !ReadAt(f, base, 0x200, ncch)) {
        *why = "the game's file cannot be read";
        return false;
    }
    if (FileUtil::Exists(config.rom_path + ".romfs")) {
        *why = "a .romfs file next to the game's file takes the place of its data";
        return false;
    }
    if (!config.update_title.empty() && FileUtil::Exists(config.update_title)) {
        *why = "an update of the game is installed";
        return false;
    }
    // The data: after a 0x1000-byte header of checksums, one layer of mods over the other
    const u64 romfs_at = base + static_cast<u64>(U32(ncch, 0x1B0)) * kUnit + 0x1000;
    const u64 romfs_size = static_cast<u64>(U32(ncch, 0x1B4)) * kUnit;
    if (romfs_size > 0x1000) {
        auto plain = std::make_shared<Disk::FileRomFS>(config.rom_path, romfs_at, romfs_size - 0x1000);
        if (!plain->IsOpen()) {
            *why = "the game's file cannot be opened a second time";
            return false;
        }
        game.romfs = std::move(plain);
        for (const StorageConfig::Layer& layer : config.layers) {
            if (!layer.data) {
                continue;
            }
            game.romfs = std::make_shared<Disk::LayeredFS>(std::move(game.romfs), layer.romfs, layer.romfs_ext, true, layer.mounts);
        }
    }
    // The icon, banner and logo: a mod's file by that name, else the card's own
    const u64 exefs_at = base + static_cast<u64>(U32(ncch, 0x1A0)) * kUnit;
    const bool has_exefs = U32(ncch, 0x1A4) != 0 && ReadAt(f, exefs_at, 0x200, exefs);
    const auto section = [&](const char* name, const char* file_name) -> std::shared_ptr<std::vector<u8>> {
        std::vector<std::string> paths; // (a later mod's goes over an earlier one's)
        for (auto it = config.layers.rbegin(); it != config.layers.rend(); ++it) {
            if (!it->root.empty()) {
                paths.push_back(it->root + "exefs/" + file_name);
                paths.push_back(it->root + file_name);
            }
        }
        paths.push_back(config.rom_path + ".exefsdir/" + file_name);
        for (const std::string& path : paths) {
            FileUtil::IOFile file(path, "rb");
            if (file.IsOpen()) {
                auto data = std::make_shared<std::vector<u8>>(file.GetSize());
                file.Seek(0, SEEK_SET);
                if (file.ReadBytes(data->data(), data->size()) == data->size()) {
                    return data;
                }
            }
        }
        if (!has_exefs) {
            return nullptr;
        }
        auto data = std::make_shared<std::vector<u8>>();
        if (std::strcmp(name, "logo") == 0 && U32(ncch, 0x198) && U32(ncch, 0x19C)) { // (its own region of the card)
            return ReadAt(f, base + static_cast<u64>(U32(ncch, 0x198)) * kUnit, static_cast<std::size_t>(U32(ncch, 0x19C)) * kUnit, *data)
                       ? data
                       : nullptr;
        }
        for (std::size_t i = 0; i < 8; i++) {
            char entry[9] = {};
            std::memcpy(entry, exefs.data() + 16 * i, 8);
            if (std::strcmp(entry, name) == 0) {
                return ReadAt(f, exefs_at + 0x200 + U32(exefs, 16 * i + 8), U32(exefs, 16 * i + 12), *data) ? data : nullptr;
            }
        }
        return nullptr;
    };
    game.icon = section("icon", "icon.bin");
    game.banner = section("banner", "banner.bnr");
    game.logo = section("logo", "logo.bcma.lz");
    return true;
}

// ---- the storage ----

/// The game's data the last own storage made: ReadGameFile reads from it.
std::weak_ptr<Disk::RomFSReader> game_romfs;

class OwnStorage final : public Storage {
public:
    OwnStorage(const StorageConfig& config_, Storage& fallback_) : config(config_), fallback(fallback_) {
        std::string why;
        game_ok = LoadGameData(config, game, &why);
        if (!game_ok) {
            LOG_ERROR(Core_ARM11, "os: storage: the game's own data stays the emulator's: {}", why);
        }
        LOG_INFO(Core_ARM11, "os: the recomp's own storage: save {}, extra data {}, SD card {}, {} layers of mods over the game's data{}",
                 config.save_dir, config.game_extdata.empty() ? config.sd_extdata : config.game_extdata, config.sdmc_dir,
                 config.layers.size(), config.check ? "; every read of the game's data is compared with the emulator's" : "");
        MakeSharedExtData();
        if (game_ok) {
            game_romfs = game.romfs;
        }
    }
    /// The system's shared extra data 0xF000000B (play coins, Mii data): a console makes it at its first setup and
    /// the emulator's play-coin service at start. Without it the game stops itself at start (it opens the archive and
    /// gives up on "not formatted"), so a new user folder gets an empty one; the game fills it.
    void MakeSharedExtData() {
        const std::string folder = ExtDataFolder(kSharedExtData, ExtDataPath(0, 0, 0xF000000B), true);
        if (FileUtil::Exists(folder + "metadata")) {
            return;
        }
        FileUtil::CreateFullPath(folder + "user/");
        FileUtil::CreateFullPath(folder + "boss/");
        FileUtil::IOFile file(folder + "metadata", "wb");
        const Disk::ArchiveFormatInfo info{};
        if (!file.IsOpen() || file.WriteBytes(&info, sizeof(info)) != sizeof(info)) {
            LOG_ERROR(Core_ARM11, "os: storage: could not make the system's shared extra data in {}", folder);
            return;
        }
        LOG_INFO(Core_ARM11, "os: storage: made the system's shared extra data (play coins, Mii data) in {}", folder);
    }

    u32 OpenArchive(u32 id, const LowPath& low, u64* archive) override {
        const Path path = ToPath(low);
        std::unique_ptr<ArchiveBackend> backend;
        Slot slot;
        slot.id = id;
        switch (id) {
        case kSelf:
            if (!game_ok) {
                return Foreign(id, low, archive);
            }
            backend = std::make_unique<SelfArchive>(game);
            slot.checked = config.check;
            break;
        case kSave:
            if (!FileUtil::Exists(config.save_dir)) {
                return Disk::ResultNotFormatted.raw;
            }
            backend = std::make_unique<Disk::SaveDataArchive>(config.save_dir);
            break;
        case kExtData:
        case kSharedExtData:
        case kBossExtData: {
            const std::string folder = ExtDataFolder(id, path, true) + (id == kBossExtData ? "boss/" : "user/");
            if (!FileUtil::Exists(folder)) {
                return id == kSharedExtData ? Disk::ResultNotFormatted.raw : Disk::ResultNotFoundInvalidState.raw;
            }
            backend = Disk::MakeExtSaveDataArchive(folder);
            break;
        }
        case kSdmc:
        case kSdmcWriteOnly:
            if (!config.sd_card) {
                return Disk::ResultNotFound.raw;
            }
            if (id == kSdmc) {
                backend = std::make_unique<Disk::SDMCArchive>(config.sdmc_dir);
            } else {
                backend = std::make_unique<Disk::SDMCWriteOnlyArchive>(config.sdmc_dir);
            }
            break;
        case kSystemData: {
            if (path.GetType() != Disk::LowPathType::Binary || path.AsBinary().size() != 0x10) {
                return Disk::ResultInvalidPath.raw;
            }
            u64 title;
            std::memcpy(&title, path.AsBinary().data(), 8);
            if (FileUtil::Exists(fmt::format("{}{:08x}/{:08x}/content/", config.nand_titles, static_cast<u32>(title >> 32),
                                             static_cast<u32>(title)))) {
                return Foreign(id, low, archive); // (a console's own copy is installed: read by the fallback)
            }
            backend = std::make_unique<SystemDataArchive>(title, config);
            slot.checked = config.check;
            break;
        }
        default:
            return Foreign(id, low, archive);
        }
        if (slot.checked) { // (a test: the same archive from the fallback, to compare what is read)
            if (fallback.OpenArchive(id, low, &slot.theirs) != 0) {
                slot.checked = false;
            }
        }
        slot.backend = std::move(backend);
        *archive = next_handle;
        slots.emplace(next_handle++, std::move(slot));
        return 0;
    }
    u32 CloseArchive(u64 archive) override {
        const auto it = slots.find(archive);
        if (it == slots.end()) {
            return Disk::ResultInvalidArchiveHandle.raw;
        }
        u32 result = 0;
        if (it->second.backend) {
            it->second.backend->Close();
            if (it->second.checked) {
                fallback.CloseArchive(it->second.theirs);
            }
        } else {
            result = fallback.CloseArchive(it->second.theirs);
        }
        slots.erase(it);
        return result;
    }
    u32 OpenFile(u64 archive, const LowPath& path, u32 mode, u32 attributes, std::unique_ptr<FileData>* file) override {
        Slot* const slot = Find(archive);
        if (!slot) {
            return Disk::ResultInvalidArchiveHandle.raw;
        }
        if (!slot->backend) {
            return fallback.OpenFile(slot->theirs, path, mode, attributes, file);
        }
        Mode m;
        m.hex = mode;
        auto opened = slot->backend->OpenFile(ToPath(path), m, attributes);
        if (opened.Failed()) {
            return opened.Code().raw;
        }
        *file = std::make_unique<OwnFile>(std::move(opened).Unwrap());
        if (slot->checked) {
            std::unique_ptr<FileData> theirs;
            if (fallback.OpenFile(slot->theirs, path, mode, attributes, &theirs) == 0 && theirs) {
                *file = std::make_unique<CheckedFile>(std::move(*file), std::move(theirs),
                                                      fmt::format("archive {:08X} file {}", slot->id, ToPath(path).DebugStr()));
            } else {
                LOG_ERROR(Core_ARM11, "os: storage check: archive {:08X} file {} opens here, not in the emulator's", slot->id,
                          ToPath(path).DebugStr());
            }
        }
        return 0;
    }
    u32 OpenDirectory(u64 archive, const LowPath& path, std::unique_ptr<DirData>* dir) override {
        Slot* const slot = Find(archive);
        if (!slot) {
            return Disk::ResultInvalidArchiveHandle.raw;
        }
        if (!slot->backend) {
            return fallback.OpenDirectory(slot->theirs, path, dir);
        }
        auto opened = slot->backend->OpenDirectory(ToPath(path));
        if (opened.Failed()) {
            return opened.Code().raw;
        }
        *dir = std::make_unique<OwnDir>(std::move(opened).Unwrap());
        return 0;
    }
    u32 DeleteFile(u64 archive, const LowPath& path) override {
        Slot* const slot = Find(archive);
        if (!slot) {
            return Disk::ResultInvalidArchiveHandle.raw;
        }
        return slot->backend ? slot->backend->DeleteFile(ToPath(path)).raw : fallback.DeleteFile(slot->theirs, path);
    }
    u32 RenameFile(u64 from, const LowPath& from_path, u64 to, const LowPath& to_path) override {
        Slot *const a = Find(from), *const b = Find(to);
        if (!a || !b) {
            return Disk::ResultInvalidArchiveHandle.raw;
        }
        if (!a->backend && !b->backend) {
            return fallback.RenameFile(a->theirs, from_path, b->theirs, to_path);
        }
        return a == b ? a->backend->RenameFile(ToPath(from_path), ToPath(to_path)).raw : kNotImplemented.raw;
    }
    u32 DeleteDirectory(u64 archive, const LowPath& path, bool with_contents) override {
        Slot* const slot = Find(archive);
        if (!slot) {
            return Disk::ResultInvalidArchiveHandle.raw;
        }
        if (!slot->backend) {
            return fallback.DeleteDirectory(slot->theirs, path, with_contents);
        }
        return (with_contents ? slot->backend->DeleteDirectoryRecursively(ToPath(path)) : slot->backend->DeleteDirectory(ToPath(path))).raw;
    }
    u32 CreateFile(u64 archive, const LowPath& path, u64 size, u32 attributes) override {
        Slot* const slot = Find(archive);
        if (!slot) {
            return Disk::ResultInvalidArchiveHandle.raw;
        }
        return slot->backend ? slot->backend->CreateFile(ToPath(path), size, attributes).raw
                             : fallback.CreateFile(slot->theirs, path, size, attributes);
    }
    u32 CreateDirectory(u64 archive, const LowPath& path, u32 attributes) override {
        Slot* const slot = Find(archive);
        if (!slot) {
            return Disk::ResultInvalidArchiveHandle.raw;
        }
        return slot->backend ? slot->backend->CreateDirectory(ToPath(path), attributes).raw
                             : fallback.CreateDirectory(slot->theirs, path, attributes);
    }
    u32 RenameDirectory(u64 from, const LowPath& from_path, u64 to, const LowPath& to_path) override {
        Slot *const a = Find(from), *const b = Find(to);
        if (!a || !b) {
            return Disk::ResultInvalidArchiveHandle.raw;
        }
        if (!a->backend && !b->backend) {
            return fallback.RenameDirectory(a->theirs, from_path, b->theirs, to_path);
        }
        return a == b ? a->backend->RenameDirectory(ToPath(from_path), ToPath(to_path)).raw : kNotImplemented.raw;
    }
    u32 FreeBytes(u64 archive, u64* bytes) override {
        Slot* const slot = Find(archive);
        if (!slot) {
            *bytes = 0;
            return Disk::ResultInvalidArchiveHandle.raw;
        }
        if (!slot->backend) {
            return fallback.FreeBytes(slot->theirs, bytes);
        }
        *bytes = slot->backend->GetFreeBytes();
        return 0;
    }
    u32 Control(u64 archive, u32 action, u8* in, u32 in_size, u8* out, u32 out_size) override {
        Slot* const slot = Find(archive);
        if (!slot) {
            return Disk::ResultInvalidArchiveHandle.raw;
        }
        if (!slot->backend) {
            return fallback.Control(slot->theirs, action, in, in_size, out, out_size);
        }
        // The save's "commit": what the game wrote to its files goes on the disk now, each file whole (os_disk.cpp)
        if (slot->id == kSave && !Disk::PutHeldOnDisk(config.save_dir)) {
            return Disk::ResultInsufficientSpace.raw;
        }
        return 0;
    }
    u32 FormatSave(const Format& format, u32, u32) override {
        // The save made new: an empty folder, and a note of what it was formatted with
        Disk::ForgetHeld(config.save_dir);
        FileUtil::DeleteDirRecursively(config.save_dir);
        FileUtil::CreateFullPath(config.save_dir);
        FileUtil::IOFile file(config.save_metadata, "wb");
        if (file.IsOpen()) {
            const Disk::ArchiveFormatInfo info = ToInfo(format);
            file.WriteBytes(&info, sizeof(info));
        }
        return 0;
    }
    u32 FormatInfo(u32 id, const LowPath& low, Format* format) override {
        std::string note;
        switch (id) {
        case kSave:
            note = config.save_metadata;
            break;
        case kExtData:
        case kSharedExtData:
        case kBossExtData:
            note = ExtDataFolder(id, ToPath(low), false) + "metadata"; // (by the path as given: the emulator's way)
            break;
        case kSdmc:
        case kSdmcWriteOnly:
            return config.sd_card ? ResultUnknown.raw : kNotImplemented.raw;
        case kSystemData:
            return ResultUnknown.raw;
        case kSelf:
            if (game_ok) {
                return Disk::ResultInvalidPath.raw;
            }
            [[fallthrough]];
        default:
            return fallback.FormatInfo(id, low, format);
        }
        FileUtil::IOFile file(note, "rb");
        if (!file.IsOpen()) {
            return Disk::ResultNotFormatted.raw;
        }
        Disk::ArchiveFormatInfo info = {};
        file.ReadBytes(&info, sizeof(info));
        format->total_size = info.total_size;
        format->directories = info.number_directories;
        format->files = info.number_files;
        format->duplicate = info.duplicate_data;
        return 0;
    }
    u32 CreateExtData(u32 media, u8, u32 high, u32 low, const u8* icon, u32 icon_size, const Format& format, u64) override {
        // media: 0 the console's memory (the system's shared extra data), else the SD card
        const u32 id = media == 0 ? kSharedExtData : kExtData;
        const Path path = ExtDataPath(media, high, low);
        const std::string corrected = ExtDataFolder(id, path, true);
        FileUtil::CreateFullPath(corrected + "user/");
        FileUtil::CreateFullPath(corrected + "boss/");
        FileUtil::IOFile file(corrected + "metadata", "wb");
        if (!file.IsOpen()) {
            return ResultUnknown.raw;
        }
        const Disk::ArchiveFormatInfo info = ToInfo(format);
        file.WriteBytes(&info, sizeof(info));
        FileUtil::IOFile icon_file(ExtDataFolder(id, path, false) + "icon", "wb"); // (by the path as given, again)
        icon_file.WriteBytes(icon, icon_size);
        return 0;
    }
    u32 DeleteExtData(u32 media, u8, u32 high, u32 low) override {
        if (media > 1) {
            return ResultUnknown.raw;
        }
        const std::string folder = ExtDataFolder(media == 0 ? kSharedExtData : kExtData, ExtDataPath(media, high, low), false);
        if (FileUtil::Exists(folder) && !FileUtil::DeleteDirRecursively(folder)) {
            return ResultUnknown.raw;
        }
        return 0;
    }
    u32 MediaResource(u32, Resource* resource) override {
        *resource = {512, 16384, 0x80000, 0x80000}; // 8 GB, all of it free
        return 0;
    }
    bool SdCard() override {
        return config.sd_card;
    }

private:
    struct Slot {
        u32 id = 0;
        std::unique_ptr<ArchiveBackend> backend; // ours (nullptr: the fallback's, by `theirs`)
        u64 theirs = 0;
        bool checked = false;
    };

    static Path ToPath(const LowPath& path) {
        return Path(static_cast<Disk::LowPathType>(path.type), path.data);
    }
    static Disk::ArchiveFormatInfo ToInfo(const Format& format) {
        Disk::ArchiveFormatInfo info{};
        info.total_size = format.total_size;
        info.number_directories = format.directories;
        info.number_files = format.files;
        info.duplicate_data = format.duplicate;
        return info;
    }
    static Path ExtDataPath(u32 media, u32 high, u32 low) {
        std::vector<u8> binary(12);
        std::memcpy(binary.data(), &media, 4);
        std::memcpy(binary.data() + 4, &low, 4);
        std::memcpy(binary.data() + 8, &high, 4);
        return Path(std::move(binary));
    }
    /// The folder of an extra data archive: the path names it (media, ID low, ID high). corrected: the system's
    /// shared ones are always under the same high ID.
    std::string ExtDataFolder(u32 id, const Path& path, bool corrected) const {
        u32 words[3] = {};
        const std::vector<u8> binary = path.AsBinary();
        std::memcpy(words, binary.data(), std::min<std::size_t>(binary.size(), 12));
        u32 low = words[1], high = words[2];
        const bool shared = id == kSharedExtData;
        if (shared && corrected) {
            high = 0x48000;
        }
        if (!shared && high == 0 && low == config.game_extdata_id && !config.game_extdata.empty()) {
            return config.game_extdata; // the game's own: kept with its save
        }
        return fmt::format("{}{:08X}/{:08X}/", shared ? config.nand_extdata : config.sd_extdata, high, low);
    }
    Slot* Find(u64 archive) {
        const auto it = slots.find(archive);
        return it == slots.end() ? nullptr : &it->second;
    }
    /// An archive this storage does not have: the fallback's.
    u32 Foreign(u32 id, const LowPath& low, u64* archive) {
        if (told.insert(id).second) {
            LOG_INFO(Core_ARM11, "os: storage: archive {:08X} is the emulator's", id);
        }
        Slot slot;
        slot.id = id;
        const u32 result = fallback.OpenArchive(id, low, &slot.theirs);
        if (result != 0) {
            return result;
        }
        *archive = next_handle;
        slots.emplace(next_handle++, std::move(slot));
        return 0;
    }

    const StorageConfig config;
    Storage& fallback;
    GameData game;
    bool game_ok = false;
    std::map<u64, Slot> slots;
    u64 next_handle = 1;
    std::set<u32> told;
};

} // namespace

bool ReadGameFile(const std::string& path, std::vector<u8>* out) {
    const std::shared_ptr<Disk::RomFSReader> romfs = game_romfs.lock();
    if (!romfs) {
        return false;
    }
    if (const auto layered = std::dynamic_pointer_cast<Disk::LayeredFS>(romfs)) {
        return layered->ReadPath(path, out);
    }
    Disk::LayeredFS plain(romfs, "", "", false); // (no mods: only its table of files)
    return plain.ReadPath(path, out);
}

std::unique_ptr<Storage> MakeStorage(const StorageConfig& config, Storage& fallback) {
    return std::make_unique<OwnStorage>(config, fallback);
}

// ---- the test: the same operations through two storages ----

namespace {

LowPath Text(const std::string& s) {
    LowPath p;
    p.type = 3;
    p.data.assign(s.begin(), s.end());
    p.data.push_back(0);
    return p;
}
LowPath Wide(const std::string& s) {
    LowPath p;
    p.type = 4;
    for (const char c : s) {
        p.data.push_back(static_cast<u8>(c));
        p.data.push_back(0);
    }
    p.data.push_back(0);
    p.data.push_back(0);
    return p;
}
LowPath Empty() {
    LowPath p;
    p.type = 1;
    p.data = {0};
    return p;
}
LowPath Binary(std::vector<u8> bytes) {
    LowPath p;
    p.type = 2;
    p.data = std::move(bytes);
    return p;
}

/// One storage's answers to the script, as lines of text.
std::vector<std::string> RunScript(Storage& s, u32 archive_id, const LowPath& archive_path, bool fixed_size_files) {
    std::vector<std::string> log;
    const auto note = [&log](const std::string& what, u32 result) { log.push_back(fmt::format("{} -> {:08X}", what, result)); };
    u64 a = 0;
    const u32 opened = s.OpenArchive(archive_id, archive_path, &a);
    note("open archive", opened);
    if (opened != 0) {
        return log;
    }
    const std::string d = "/_storage_test";
    const auto file = [&](const std::string& what, const LowPath& path, u32 mode, const std::function<void(FileData&)>& then) {
        std::unique_ptr<FileData> f;
        const u32 result = s.OpenFile(a, path, mode, 0, &f);
        note(what, result);
        if (result == 0 && f) {
            if (then) {
                then(*f);
            }
            f->Close();
        }
    };
    const auto write = [&](FileData& f, u64 offset, u32 size, u8 fill) {
        const std::vector<u8> bytes(size, fill);
        u32 done = 0;
        const u32 result = f.Write(offset, size, true, false, bytes.data(), &done);
        log.push_back(fmt::format("  write {:#x}+{:#x} -> {:08X} {:#x}, size now {:#x}", offset, size, result, done, f.Size()));
    };
    const auto read = [&](FileData& f, u64 offset, u32 size) {
        std::vector<u8> bytes(size, 0xEE);
        u32 done = 0;
        const u32 result = f.Read(offset, size, bytes.data(), &done);
        u32 sum = 0x811C9DC5;
        for (u32 i = 0; i < done; i++) {
            sum = (sum ^ bytes[i]) * 0x01000193;
        }
        log.push_back(fmt::format("  read {:#x}+{:#x} -> {:08X} {:#x} sum {:08X}", offset, size, result, done, sum));
    };
    const auto list = [&](const std::string& what, const LowPath& path) {
        std::unique_ptr<DirData> dir;
        const u32 result = s.OpenDirectory(a, path, &dir);
        note(what, result);
        if (result != 0 || !dir) {
            return;
        }
        std::vector<std::string> entries;
        std::vector<u8> raw(0x228 * 4);
        while (true) {
            const u32 n = dir->Read(4, raw.data());
            for (u32 i = 0; i < n; i++) {
                const u8* const e = raw.data() + 0x228 * i;
                std::string name;
                for (std::size_t k = 0; k < 0x20C / 2 && (e[2 * k] || e[2 * k + 1]); k++) {
                    name += static_cast<char>(e[2 * k]);
                }
                u64 size;
                std::memcpy(&size, e + 0x220, 8);
                entries.push_back(fmt::format("  {} [{}.{}] dir {} hidden {} archive {} ro {} size {:#x}", name,
                                              std::string(reinterpret_cast<const char*>(e + 0x20C), 8),
                                              std::string(reinterpret_cast<const char*>(e + 0x216), 3), e[0x21C], e[0x21D], e[0x21E],
                                              e[0x21F], size));
            }
            if (n < 4) {
                break;
            }
        }
        std::sort(entries.begin(), entries.end()); // (the order a host lists a folder in is its own business)
        log.insert(log.end(), entries.begin(), entries.end());
        dir->Close();
    };

    // (leftovers of a run that did not finish)
    s.DeleteDirectory(a, Text(d), true);
    note("list a folder that is not there", [&] {
        std::unique_ptr<DirData> dir;
        return s.OpenDirectory(a, Text(d), &dir);
    }());
    note("make the folder", s.CreateDirectory(a, Text(d), 0));
    note("make it again", s.CreateDirectory(a, Text(d), 0));
    note("make a folder inside one that is not there", s.CreateDirectory(a, Text(d + "/x/y"), 0));
    note("make a folder inside it", s.CreateDirectory(a, Text(d + "/sub"), 0));
    note("make a file of 0x40 bytes", s.CreateFile(a, Text(d + "/a.bin"), 0x40, 0));
    note("make it again", s.CreateFile(a, Text(d + "/a.bin"), 0x40, 0));
    note("make a file of no bytes", s.CreateFile(a, Text(d + "/empty.bin"), 0, 0));
    note("make a file where a folder is", s.CreateFile(a, Text(d + "/sub"), 0x10, 0));
    note("make a file in a folder that is not there", s.CreateFile(a, Text(d + "/none/a.bin"), 0x10, 0));
    note("make a file under a file", s.CreateFile(a, Text(d + "/a.bin/b.bin"), 0x10, 0));
    note("make a file by a path without a leading slash", s.CreateFile(a, Text("_storage_test/c.bin"), 0x10, 0));
    note("make a file with a character a 3DS does not take", s.CreateFile(a, Text(d + "/a?.bin"), 0x10, 0));
    note("make a file by a path that leaves the archive", s.CreateFile(a, Text("/../z.bin"), 0x10, 0));
    note("make a file by an empty path", s.CreateFile(a, Empty(), 0x10, 0));
    note("make a file by a binary path", s.CreateFile(a, Binary({1, 2, 3, 4}), 0x10, 0));
    note("make a file with a long UTF-16 name", s.CreateFile(a, Wide(d + "/a long file name here.dat"), 0x20, 0));

    file("open it to read and write", Text(d + "/a.bin"), 3, [&](FileData& f) {
        log.push_back(fmt::format("  size {:#x}", f.Size()));
        read(f, 0, 0x40);
        write(f, 0, 0x10, 0x11);
        write(f, 0x30, 0x10, 0x22);
        write(f, 0x38, 0x10, 0x33); // over the end
        write(f, 0x80, 0x10, 0x44); // past the end
        read(f, 0, 0x100);
        read(f, 0x200, 0x10);
        f.Flush();
    });
    file("open it to read only", Text(d + "/a.bin"), 1, [&](FileData& f) {
        read(f, 0x8, 0x20);
        write(f, 0, 4, 0x55);
        f.Resize(0x10);
        log.push_back(fmt::format("  size after a resize to 0x10: {:#x}", f.Size()));
    });
    file("open it to write only", Text(d + "/a.bin"), 2, [&](FileData& f) {
        read(f, 0, 0x10);
        write(f, 4, 4, 0x66);
    });
    file("open it with no mode", Text(d + "/a.bin"), 0, nullptr);
    file("open it to create without write", Text(d + "/a.bin"), 5, nullptr);
    file("open a file that is not there", Text(d + "/none.bin"), 1, nullptr);
    file("open a file that is not there to write", Text(d + "/none.bin"), 2, nullptr);
    file("open a new file with create", Text(d + "/made.bin"), 7, [&](FileData& f) {
        log.push_back(fmt::format("  size {:#x}", f.Size()));
        write(f, 0, 0x30, 0x77);
        read(f, 0, 0x30);
        if (!fixed_size_files) {
            f.Resize(0x1000);
            log.push_back(fmt::format("  size after a resize to 0x1000: {:#x}", f.Size()));
            read(f, 0xFF0, 0x20);
        }
    });
    file("open a folder as a file", Text(d + "/sub"), 1, nullptr);
    file("open a file in a folder that is not there", Text(d + "/none/a.bin"), 1, nullptr);
    file("open a file under a file", Text(d + "/a.bin/b.bin"), 1, nullptr);
    file("open by a path without a leading slash", Text("_storage_test/a.bin"), 1, nullptr);
    file("open the long UTF-16 name by an ASCII path", Text(d + "/a long file name here.dat"), 1, [&](FileData& f) { read(f, 0, 0x20); });
    file("open the empty file", Text(d + "/empty.bin"), 3, [&](FileData& f) {
        log.push_back(fmt::format("  size {:#x}", f.Size()));
        write(f, 0, 8, 0x12);
        read(f, 0, 8);
    });

    list("list the folder", Text(d));
    list("list the folder with a trailing slash", Text(d + "/"));
    list("list a file", Text(d + "/a.bin"));
    list("list a folder under a file", Text(d + "/a.bin/x"));
    list("list the empty folder", Text(d + "/sub"));

    note("rename the file", s.RenameFile(a, Text(d + "/a.bin"), a, Text(d + "/b.bin")));
    note("rename a file that is not there", s.RenameFile(a, Text(d + "/a.bin"), a, Text(d + "/c.bin")));
    note("rename onto a file that is there", s.RenameFile(a, Text(d + "/b.bin"), a, Text(d + "/made.bin")));
    note("rename the folder", s.RenameDirectory(a, Text(d + "/sub"), a, Text(d + "/sub2")));
    note("rename a folder that is not there", s.RenameDirectory(a, Text(d + "/sub"), a, Text(d + "/sub3")));
    note("make a file in the renamed folder", s.CreateFile(a, Text(d + "/sub2/in.bin"), 0x8, 0));
    list("list the folder after that", Text(d));

    note("delete a file that is not there", s.DeleteFile(a, Text(d + "/a.bin")));
    note("delete a folder as a file", s.DeleteFile(a, Text(d + "/sub2")));
    note("delete the file", s.DeleteFile(a, Text(d + "/b.bin")));
    note("delete a file in a folder that is not there", s.DeleteFile(a, Text(d + "/none/a.bin")));
    note("delete a folder that has a file in it", s.DeleteDirectory(a, Text(d + "/sub2"), false));
    note("delete a file as a folder", s.DeleteDirectory(a, Text(d + "/made.bin"), false));
    note("delete a folder that is not there", s.DeleteDirectory(a, Text(d + "/none"), false));
    note("delete the root folder", s.DeleteDirectory(a, Text("/"), false));
    u64 free_bytes = 0;
    const u32 free_result = s.FreeBytes(a, &free_bytes);
    log.push_back(fmt::format("free bytes -> {:08X} {:#x}", free_result, free_bytes));
    note("commit", s.Control(a, 0, nullptr, 0, nullptr, 0));
    note("delete the folder with what is in it", s.DeleteDirectory(a, Text(d), true));
    note("delete it again", s.DeleteDirectory(a, Text(d), true));
    list("list the folder now", Text(d));
    note("close the archive", s.CloseArchive(a));
    note("close it again", s.CloseArchive(a));
    return log;
}

} // namespace

u32 StorageSelfTest(Storage& reference, Storage& tested) {
    struct Case {
        const char* name;
        u32 id;
        LowPath path;
        bool fixed_size_files;
    };
    std::vector<u8> ext(12, 0); // the game's own extra data: on the SD card (1), ID 0x198E
    const u32 words[3] = {1, 0x198E, 0};
    std::memcpy(ext.data(), words, 12);
    std::vector<u8> coins(12, 0); // the system's shared extra data with the play coins
    const u32 coin_words[3] = {0, 0xF000000B, 0};
    std::memcpy(coins.data(), coin_words, 12);
    const Case cases[] = {{"the SD card", kSdmc, Empty(), false},
                          {"the save", kSave, Empty(), false},
                          {"the game's extra data", kExtData, Binary(ext), true},
                          {"the system's shared extra data", kSharedExtData, Binary(coins), true}};
    u32 differences = 0;
    for (const Case& c : cases) {
        const std::vector<std::string> a = RunScript(reference, c.id, c.path, c.fixed_size_files);
        const std::vector<std::string> b = RunScript(tested, c.id, c.path, c.fixed_size_files);
        u32 here = 0;
        for (std::size_t i = 0; i < std::max(a.size(), b.size()); i++) {
            const std::string x = i < a.size() ? a[i] : "(nothing)", y = i < b.size() ? b[i] : "(nothing)";
            if (x != y) {
                if (here++ < 10) {
                    LOG_ERROR(Core_ARM11, "os: storage test, {}: the emulator's \"{}\", ours \"{}\"", c.name, x, y);
                }
            }
        }
        differences += here;
        LOG_INFO(Core_ARM11, "os: storage test, {}: {} answers, {} different", c.name, a.size(), here);
    }
    // Extra data made and deleted: a scratch one on the SD card and one in the console's memory
    const auto extra = [](Storage& s, u32 media, u32 low) {
        std::vector<std::string> log;
        const auto note = [&log](const std::string& what, u32 result) { log.push_back(fmt::format("{} -> {:08X}", what, result)); };
        std::vector<u8> path(12, 0);
        const u32 high = media == 0 ? 0x48000 : 0; // (the system's shared ones are all under this high ID)
        const u32 words[3] = {media, low, high};
        std::memcpy(path.data(), words, 12);
        const u32 id = media == 0 ? kSharedExtData : kExtData;
        u64 a = 0;
        note("open it before it is made", s.OpenArchive(id, Binary(path), &a));
        Storage::Format format{};
        format.total_size = 0x4000;
        format.directories = 3;
        format.files = 7;
        format.duplicate = 0;
        const std::vector<u8> icon(0x40, 0x5A);
        note("make it", s.CreateExtData(media, 0, high, low, icon.data(), static_cast<u32>(icon.size()), format, 0x20000));
        note("make it again", s.CreateExtData(media, 0, high, low, icon.data(), static_cast<u32>(icon.size()), format, 0x20000));
        Storage::Format told{};
        const u32 info = s.FormatInfo(id, Binary(path), &told);
        log.push_back(fmt::format("format info -> {:08X} {} {} {} {}", info, told.total_size, told.directories, told.files, told.duplicate));
        const u32 opened = s.OpenArchive(id, Binary(path), &a);
        note("open it", opened);
        if (opened == 0) {
            note("make a file of 0x100 bytes in it", s.CreateFile(a, Text("/f.bin"), 0x100, 0));
            note("make a file of no bytes in it", s.CreateFile(a, Text("/zero.bin"), 0, 0));
            std::unique_ptr<FileData> f;
            const u32 r = s.OpenFile(a, Text("/f.bin"), 3, 0, &f);
            note("open the file", r);
            if (r == 0 && f) {
                const std::vector<u8> bytes(0x180, 0x33);
                u32 done = 0;
                const u32 w = f->Write(0x80, 0x180, true, false, bytes.data(), &done);
                log.push_back(fmt::format("  write over its end -> {:08X} {:#x}, size {:#x}", w, done, f->Size()));
                f->Close();
            }
            note("close it", s.CloseArchive(a));
        }
        note("delete it", s.DeleteExtData(media, 0, high, low));
        note("delete it again", s.DeleteExtData(media, 0, high, low));
        note("open it after", s.OpenArchive(id, Binary(path), &a));
        return log;
    };
    for (const u32 media : {1u, 0u}) {
        const u32 low = media == 0 ? 0xF0007E57 : 0x00007E57;
        const std::vector<std::string> a = extra(reference, media, low), b = extra(tested, media, low);
        u32 here = 0;
        for (std::size_t i = 0; i < std::max(a.size(), b.size()); i++) {
            const std::string x = i < a.size() ? a[i] : "(nothing)", y = i < b.size() ? b[i] : "(nothing)";
            if (x != y && here++ < 10) {
                LOG_ERROR(Core_ARM11, "os: storage test, extra data made and deleted: the emulator's \"{}\", ours \"{}\"", x, y);
            }
        }
        differences += here;
        LOG_INFO(Core_ARM11, "os: storage test, extra data made and deleted ({}): {} answers, {} different",
                 media == 0 ? "the console's memory" : "the SD card", a.size(), here);
    }
    // What the archives say about themselves
    Storage::Format fa{}, fb{};
    for (const Case& c : cases) {
        const u32 ra = reference.FormatInfo(c.id, c.path, &fa), rb = tested.FormatInfo(c.id, c.path, &fb);
        if (ra != rb || (ra == 0 && (fa.total_size != fb.total_size || fa.directories != fb.directories || fa.files != fb.files ||
                                     fa.duplicate != fb.duplicate))) {
            differences++;
            LOG_ERROR(Core_ARM11, "os: storage test, {}: format info {:08X} {} {} {} {}, the emulator's {:08X} {} {} {} {}", c.name, rb,
                      fb.total_size, fb.directories, fb.files, fb.duplicate, ra, fa.total_size, fa.directories, fa.files, fa.duplicate);
        }
    }
    LOG_INFO(Core_ARM11, "os: storage test: {} differences between the recomp's own storage and the emulator's", differences);
    return differences;
}

} // namespace Os
