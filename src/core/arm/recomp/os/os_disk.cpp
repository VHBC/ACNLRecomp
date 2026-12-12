// Copyright 2014-2024 Citra Emulator Project / Azahar Emulator Project / 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The recomp's own storage, the part that is folders on the PC (os_disk.h): the emulator's, ported. */

#include <algorithm>
#include <chrono>
#include <cstring>
#include <iomanip>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif
#include "common/assert.h"
#include "common/error.h"
#include "common/logging/log.h"
#include "common/string_util.h"
#include "core/arm/recomp/os/os_disk.h"

namespace Os::Disk {

// ---- paths ----

Path::Path(LowPathType type, std::vector<u8> data) : type(type) {
    switch (type) {
    case LowPathType::Binary: {
        binary = std::move(data);
        break;
    }

    case LowPathType::Char: {
        string.resize(data.size() - 1); // Data is always null-terminated.
        std::memcpy(string.data(), data.data(), string.size());
        break;
    }

    case LowPathType::Wchar: {
        u16str.resize(data.size() / 2 - 1); // Data is always null-terminated.
        std::memcpy(u16str.data(), data.data(), u16str.size() * sizeof(char16_t));
        break;
    }

    default:
        break;
    }
}

std::string Path::DebugStr() const {
    switch (GetType()) {
    case LowPathType::Invalid:
    default:
        return "[Invalid]";
    case LowPathType::Empty:
        return "[Empty]";
    case LowPathType::Binary: {
        std::stringstream res;
        res << "[Binary: ";
        for (unsigned byte : binary)
            res << std::hex << std::setw(2) << std::setfill('0') << byte;
        res << ']';
        return res.str();
    }
    case LowPathType::Char:
        return "[Char: " + AsString() + ']';
    case LowPathType::Wchar:
        return "[Wchar: " + AsString() + ']';
    }
}

std::string Path::AsString() const {
    switch (GetType()) {
    case LowPathType::Char:
        return string;
    case LowPathType::Wchar:
        return Common::UTF16ToUTF8(u16str);
    case LowPathType::Empty:
        return {};
    case LowPathType::Invalid:
    case LowPathType::Binary:
    default:
        // TODO(yuriks): Add assert
        LOG_ERROR(Core_ARM11, "LowPathType cannot be converted to string!");
        return {};
    }
}

std::u16string Path::AsU16Str() const {
    switch (GetType()) {
    case LowPathType::Char:
        return Common::UTF8ToUTF16(string);
    case LowPathType::Wchar:
        return u16str;
    case LowPathType::Empty:
        return {};
    case LowPathType::Invalid:
    case LowPathType::Binary:
    default:
        // TODO(yuriks): Add assert
        LOG_ERROR(Core_ARM11, "LowPathType cannot be converted to u16string!");
        return {};
    }

    UNREACHABLE();
}

std::vector<u8> Path::AsBinary() const {
    switch (GetType()) {
    case LowPathType::Binary:
        return binary;
    case LowPathType::Char:
        return std::vector<u8>(string.begin(), string.end());
    case LowPathType::Wchar: {
        // use two u8 for each character of u16str
        std::vector<u8> to_return(u16str.size() * 2);
        for (std::size_t i = 0; i < u16str.size(); ++i) {
            u16 tmp_char = u16str.at(i);
            *reinterpret_cast<u16*>(to_return.data() + i * 2) = tmp_char;
        }
        return to_return;
    }
    case LowPathType::Empty:
        return {};
    case LowPathType::Invalid:
    default:
        // TODO(yuriks): Add assert
        LOG_ERROR(Core_ARM11, "LowPathType cannot be converted to binary!");
        return {};
    }
}

// ---- a text path on the host ----

PathParser::PathParser(const Path& path) {
    if (path.GetType() != LowPathType::Char && path.GetType() != LowPathType::Wchar) {
        is_valid = false;
        return;
    }

    auto path_string = path.AsString();
    if (path_string.size() == 0 || path_string[0] != '/') {
        is_valid = false;
        return;
    }

    // Filter out invalid characters for the host system.
    // Although some of these characters are valid on 3DS, they are unlikely to be used by games.
    if (std::find_if(path_string.begin(), path_string.end(), [](char c) {
            static const std::set<char> invalid_chars{'<', '>', '\\', '|', ':', '\"', '*', '?'};
            return invalid_chars.find(c) != invalid_chars.end();
        }) != path_string.end()) {
        is_valid = false;
        return;
    }

    path_sequence = Common::SplitString(path_string, '/');

    auto begin = path_sequence.begin();
    auto end = path_sequence.end();
    end = std::remove_if(begin, end, [](std::string& str) { return str == "" || str == "."; });
    path_sequence = std::vector<std::string>(begin, end);

    // checks if the path is out of bounds.
    int level = 0;
    for (auto& node : path_sequence) {
        if (node == "..") {
            --level;
            if (level < 0) {
                is_valid = false;
                return;
            }
        } else {
            ++level;
        }
    }

    is_valid = true;
    is_root = level == 0;
}

PathParser::HostStatus PathParser::GetHostStatus(std::string_view mount_point) const {
    std::string path{mount_point};
    if (!FileUtil::IsDirectory(path))
        return InvalidMountPoint;
    if (path_sequence.empty()) {
        return DirectoryFound;
    }

    for (auto iter = path_sequence.begin(); iter != path_sequence.end() - 1; iter++) {
        if (path.back() != '/')
            path += '/';
        path += *iter;

        if (!FileUtil::Exists(path))
            return PathNotFound;
        if (FileUtil::IsDirectory(path))
            continue;
        return FileInPath;
    }

    path += "/" + path_sequence.back();
    if (!FileUtil::Exists(path))
        return NotFound;
    if (FileUtil::IsDirectory(path))
        return DirectoryFound;
    return FileFound;
}

std::string PathParser::BuildHostPath(std::string_view mount_point) const {
    std::string path{mount_point};
    for (auto& node : path_sequence) {
        if (path.back() != '/')
            path += '/';
        path += node;
    }
    return path;
}


// ---- host files and directories ----

ResultVal<std::size_t> DiskFile::Read(const u64 offset, const std::size_t length,
                                      u8* buffer) const {
    if (!mode.read_flag)
        return ResultInvalidOpenFlags;

    file->Seek(offset, SEEK_SET);
    return file->ReadBytes(buffer, length);
}

ResultVal<std::size_t> DiskFile::Write(const u64 offset, const std::size_t length, const bool flush,
                                       const bool update_timestamp, const u8* buffer) {
    if (!mode.write_flag)
        return ResultInvalidOpenFlags;

    file->Seek(offset, SEEK_SET);
    std::size_t written = file->WriteBytes(buffer, length);
    if (written != length) { // (a full disk or an error: the game is told, not handed a short count as success)
        LOG_CRITICAL(Core_ARM11, "os: a write of {:#x} bytes to {} failed", length, file->Filename());
        return ResultInsufficientSpace;
    }
    if (flush && !file->Flush()) {
        LOG_CRITICAL(Core_ARM11, "os: flushing {} failed", file->Filename());
        return ResultInsufficientSpace;
    }
    return written;
}

u64 DiskFile::GetSize() const {
    return file->GetSize();
}

bool DiskFile::SetSize(const u64 size) const {
    file->Resize(size);
    file->Flush();
    return true;
}

bool DiskFile::Close() {
    return file->Close();
}

DiskDirectory::DiskDirectory(const std::string& path) {
    directory.size = FileUtil::ScanDirectoryTree(path, directory);
    directory.isDirectory = true;
    children_iterator = directory.children.begin();
}

u32 DiskDirectory::Read(const u32 count, Entry* entries) {
    u32 entries_read = 0;

    while (entries_read < count && children_iterator != directory.children.cend()) {
        const FileUtil::FSTEntry& file = *children_iterator;
        // Directory entries are exposed to the guest as UTF-16. Normalize host UTF-8 names first
        // so host Unicode normalization differences do not leak into guest-visible SDMC paths.
#if defined(__APPLE__)
        const std::string filename = Common::NormalizeNFDToNFC(file.virtualName);
#else
        const std::string& filename = file.virtualName;
#endif
        const std::u16string filename_utf16 = Common::UTF8ToUTF16(filename);
        Entry& entry = entries[entries_read];

        LOG_TRACE(Core_ARM11, "File {}: size={} dir={}", filename, file.size, file.isDirectory);

        std::fill(std::begin(entry.filename), std::end(entry.filename), u'\0');

        const std::size_t copy_length = std::min(filename_utf16.size(), FILENAME_LENGTH - 1);
        for (std::size_t j = 0; j < copy_length; ++j) {
            entry.filename[j] = filename_utf16[j];
        }

        FileUtil::SplitFilename83(filename, entry.short_name, entry.extension);

        entry.is_directory = file.isDirectory;
        entry.is_hidden = (!filename.empty() && filename[0] == '.');
        entry.is_read_only = 0;
        entry.file_size = file.size;

        // We emulate a SD card where the archive bit has never been cleared, as it would be on
        // most user SD cards.
        // Some homebrews (blargSNES for instance) are known to mistakenly use the archive bit as a
        // file bit.
        entry.is_archive = !file.isDirectory;

        ++entries_read;
        ++children_iterator;
    }
    return entries_read;
}

// ---- the save's files: held in memory while open, put on the disk whole ----
//
// A 3DS keeps the save it had until the game commits it (ControlArchive): a crash or a power cut in the middle of a
// save leaves the old save. The emulator wrote every write straight into the one file, so the same interruption (or a
// full disk) left a file that was half old save and half new. Here a save file is read once when the game opens it
// and changed in memory; it goes on the disk as a whole new file, written beside the old one, flushed to the disk and
// renamed over it in one step, when the game flushes, closes or commits, and when the game stops.

namespace {

constexpr u64 kMostHeld = 64ull << 20; // (a save file is under 1 MB: a size past this is nonsense from the game)

struct HeldFile {
    std::string path; ///< where it goes; empty once the file was deleted, renamed or formatted under it
    std::vector<u8> data;
    bool dirty = false;
    ~HeldFile();
};

std::mutex& HeldLock() {
    static std::mutex lock;
    return lock;
}
std::map<std::string, std::weak_ptr<HeldFile>>& HeldFiles() {
    static std::map<std::string, std::weak_ptr<HeldFile>> files;
    return files;
}

/// path is the folder or file at or under which key is (an empty path: everything)
bool Under(const std::string& key, const std::string& path) {
    if (path.empty() || key == path) {
        return true;
    }
    return key.size() > path.size() && key.compare(0, path.size(), path) == 0 &&
           (path.back() == '/' || key[path.size()] == '/');
}

/// The held bytes as the file on the disk: a new file beside it, flushed to the disk, renamed over it.
bool PutOnDisk(HeldFile& f) {
    if (f.path.empty()) {
        f.dirty = false;
        return true;
    }
    const std::string partial = f.path + ".new";
    bool ok = false;
    {
        FileUtil::IOFile file(partial, "wb");
        if (file.IsOpen()) {
            ok = f.data.empty() || file.WriteBytes(f.data.data(), f.data.size()) == f.data.size();
            ok = ok && file.Flush();
            if (ok) {
                const int fd = file.GetFd();
                if (fd >= 0) {
#ifdef _WIN32
                    ok = _commit(fd) == 0;
#else
                    ok = fsync(fd) == 0;
#endif
                }
            }
            ok = file.Close() && ok;
        }
    }
    // (a virus scanner may hold the file a moment: a few tries)
    for (int attempt = 0; ok && attempt < 5; ++attempt) {
        if (FileUtil::Rename(partial, f.path)) {
            f.dirty = false;
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    LOG_CRITICAL(Core_ARM11, "os: could not write the save file {} ({:#x} bytes): it stays as it was on the disk", f.path,
                 f.data.size());
    FileUtil::Delete(partial);
    return false;
}

HeldFile::~HeldFile() {
    if (dirty) {
        PutOnDisk(*this);
    }
}

/// The held file at a path the game opens (read from the disk the first time); null: it could not be read, and the
/// file is used straight from the disk as before.
std::shared_ptr<HeldFile> Hold(const std::string& path) {
    std::scoped_lock lock{HeldLock()};
    auto& files = HeldFiles();
    if (const auto it = files.find(path); it != files.end()) {
        if (std::shared_ptr<HeldFile> held = it->second.lock()) {
            return held;
        }
        files.erase(it);
    }
    FileUtil::IOFile file(path, "rb");
    if (!file.IsOpen()) {
        return nullptr;
    }
    auto held = std::make_shared<HeldFile>();
    held->path = path;
    const u64 size = file.GetSize();
    if (size > kMostHeld) {
        return nullptr;
    }
    held->data.resize(static_cast<std::size_t>(size));
    if (size && file.ReadBytes(held->data.data(), held->data.size()) != held->data.size()) {
        LOG_ERROR(Core_ARM11, "os: could not read the save file {}: used straight from the disk", path);
        return nullptr;
    }
    file.Close();
    if (FileUtil::Exists(path + ".new")) { // (a write cut off before its rename: the file itself is whole)
        FileUtil::Delete(path + ".new");
    }
    files[path] = held;
    return held;
}

/// A connection to a held file: what DiskFile does, on the bytes in memory.
class HeldSaveFile final : public FileBackend {
public:
    HeldSaveFile(std::shared_ptr<HeldFile> held_, const Mode& mode_) : held(std::move(held_)) {
        mode.hex = mode_.hex;
    }
    ResultVal<std::size_t> Read(u64 offset, std::size_t length, u8* buffer) const override {
        if (!mode.read_flag) {
            return ResultInvalidOpenFlags;
        }
        const std::vector<u8>& data = held->data;
        if (offset >= data.size()) {
            return std::size_t{0};
        }
        const std::size_t count = static_cast<std::size_t>(std::min<u64>(length, data.size() - offset));
        std::memcpy(buffer, data.data() + offset, count);
        return count;
    }
    ResultVal<std::size_t> Write(u64 offset, std::size_t length, bool flush, bool, const u8* buffer) override {
        if (!mode.write_flag) {
            return ResultInvalidOpenFlags;
        }
        if (length) {
            if (offset + length > kMostHeld) {
                return ResultInsufficientSpace;
            }
            std::vector<u8>& data = held->data;
            if (offset + length > data.size()) {
                data.resize(static_cast<std::size_t>(offset + length)); // (past the end: the gap is zeros, as on disk)
            }
            std::memcpy(data.data() + offset, buffer, length);
            held->dirty = true;
        }
        if (flush && held->dirty && !PutOnDisk(*held)) {
            return ResultInsufficientSpace;
        }
        return length;
    }
    u64 GetSize() const override {
        return held->data.size();
    }
    bool SetSize(u64 size) const override {
        if (size > kMostHeld) {
            return false;
        }
        held->data.resize(static_cast<std::size_t>(size));
        held->dirty = true;
        return PutOnDisk(*held);
    }
    bool Close() override {
        return !held->dirty || PutOnDisk(*held);
    }
    void Flush() const override {
        if (held->dirty) {
            PutOnDisk(*held);
        }
    }

private:
    Mode mode;
    std::shared_ptr<HeldFile> held;
};

std::vector<std::shared_ptr<HeldFile>> HeldUnder(const std::string& path) {
    std::scoped_lock lock{HeldLock()};
    std::vector<std::shared_ptr<HeldFile>> found;
    for (const auto& [key, weak] : HeldFiles()) {
        if (Under(key, path)) {
            if (std::shared_ptr<HeldFile> held = weak.lock()) {
                found.push_back(std::move(held));
            }
        }
    }
    return found;
}

} // namespace

bool PutHeldOnDisk(const std::string& path) {
    bool ok = true;
    for (const std::shared_ptr<HeldFile>& held : HeldUnder(path)) {
        if (held->dirty) {
            ok = PutOnDisk(*held) && ok;
        }
    }
    return ok;
}

void ForgetHeld(const std::string& path) {
    std::scoped_lock lock{HeldLock()};
    auto& files = HeldFiles();
    for (auto it = files.begin(); it != files.end();) {
        if (!Under(it->first, path)) {
            ++it;
            continue;
        }
        if (std::shared_ptr<HeldFile> held = it->second.lock()) {
            held->path.clear(); // (a connection still open to it writes nowhere from now on)
            held->dirty = false;
        }
        it = files.erase(it);
    }
}

// ---- the save: a folder ----

ResultVal<std::unique_ptr<FileBackend>> SaveDataArchive::OpenFile(const Path& path,
                                                                  const Mode& mode,
                                                                  u32 attributes) {
    LOG_DEBUG(Core_ARM11, "called path={} mode={:01X}", path.DebugStr(), mode.hex);

    const PathParser path_parser(path);

    if (!path_parser.IsValid()) {
        LOG_ERROR(Core_ARM11, "Invalid path {}", path.DebugStr());
        return ResultInvalidPath;
    }

    if (mode.hex == 0) {
        LOG_ERROR(Core_ARM11, "Empty open mode");
        return ResultUnsupportedOpenFlags;
    }

    if (mode.create_flag && !mode.write_flag) {
        LOG_ERROR(Core_ARM11, "Create flag set but write flag not set");
        return ResultUnsupportedOpenFlags;
    }

    const auto full_path = path_parser.BuildHostPath(mount_point);

    switch (path_parser.GetHostStatus(mount_point)) {
    case PathParser::InvalidMountPoint:
        LOG_CRITICAL(Core_ARM11, "(unreachable) Invalid mount point {}", mount_point);
        return ResultFileNotFound;
    case PathParser::PathNotFound:
        LOG_ERROR(Core_ARM11, "Path not found {}", full_path);
        return ResultPathNotFound;
    case PathParser::FileInPath:
    case PathParser::DirectoryFound:
        LOG_ERROR(Core_ARM11, "Unexpected file or directory in {}", full_path);
        return ResultUnexpectedFileOrDirectory;
    case PathParser::NotFound:
        if (!mode.create_flag) {
            LOG_ERROR(Core_ARM11, "Non-existing file {} can't be open without mode create.",
                      full_path);
            return ResultFileNotFound;
        } else {
            // Create the file
            FileUtil::CreateEmptyFile(full_path);
        }
        break;
    case PathParser::FileFound:
        break; // Expected 'success' case
    }

    if (std::shared_ptr<HeldFile> held = Hold(full_path)) {
        return std::make_unique<HeldSaveFile>(std::move(held), mode);
    }
    FileUtil::IOFile file(full_path, mode.write_flag ? "r+b" : "rb");
    if (!file.IsOpen()) {
        LOG_CRITICAL(Core_ARM11, "(unreachable) Unknown error opening {}", full_path);
        return ResultFileNotFound;
    }
    return std::make_unique<DiskFile>(std::move(file), mode);
}

Result SaveDataArchive::DeleteFile(const Path& path) const {
    const PathParser path_parser(path);

    if (!path_parser.IsValid()) {
        LOG_ERROR(Core_ARM11, "Invalid path {}", path.DebugStr());
        return ResultInvalidPath;
    }

    const auto full_path = path_parser.BuildHostPath(mount_point);

    switch (path_parser.GetHostStatus(mount_point)) {
    case PathParser::InvalidMountPoint:
        LOG_CRITICAL(Core_ARM11, "(unreachable) Invalid mount point {}", mount_point);
        return ResultFileNotFound;
    case PathParser::PathNotFound:
        LOG_ERROR(Core_ARM11, "Path not found {}", full_path);
        return ResultPathNotFound;
    case PathParser::FileInPath:
    case PathParser::DirectoryFound:
    case PathParser::NotFound:
        LOG_ERROR(Core_ARM11, "File not found {}", full_path);
        return ResultFileNotFound;
    case PathParser::FileFound:
        break; // Expected 'success' case
    }

    ForgetHeld(full_path);
    if (FileUtil::Delete(full_path)) {
        return ResultSuccess;
    }

    LOG_CRITICAL(Core_ARM11, "(unreachable) Unknown error deleting {}", full_path);
    return ResultFileNotFound;
}

Result SaveDataArchive::RenameFile(const Path& src_path, const Path& dest_path) const {
    const PathParser path_parser_src(src_path);

    // TODO: Verify these return codes with HW
    if (!path_parser_src.IsValid()) {
        LOG_ERROR(Core_ARM11, "Invalid src path {}", src_path.DebugStr());
        return ResultInvalidPath;
    }

    const PathParser path_parser_dest(dest_path);

    if (!path_parser_dest.IsValid()) {
        LOG_ERROR(Core_ARM11, "Invalid dest path {}", dest_path.DebugStr());
        return ResultInvalidPath;
    }

    const auto src_path_full = path_parser_src.BuildHostPath(mount_point);
    const auto dest_path_full = path_parser_dest.BuildHostPath(mount_point);

    PutHeldOnDisk(src_path_full); // (what the game wrote goes along under the new name)
    ForgetHeld(src_path_full);
    ForgetHeld(dest_path_full);
    if (FileUtil::Rename(src_path_full, dest_path_full)) {
        return ResultSuccess;
    }

    // TODO(yuriks): This code probably isn't right, it'll return a Status even if the file didn't
    // exist or similar. Verify.
    return Result(ErrorDescription::NoData, ErrorModule::FS, // TODO: verify description
                  ErrorSummary::NothingHappened, ErrorLevel::Status);
}

template <typename T>
static Result DeleteDirectoryHelper(const Path& path, const std::string& mount_point, T deleter) {
    const PathParser path_parser(path);

    if (!path_parser.IsValid()) {
        LOG_ERROR(Core_ARM11, "Invalid path {}", path.DebugStr());
        return ResultInvalidPath;
    }

    if (path_parser.IsRootDirectory())
        return ResultDirectoryNotEmpty;

    const auto full_path = path_parser.BuildHostPath(mount_point);

    switch (path_parser.GetHostStatus(mount_point)) {
    case PathParser::InvalidMountPoint:
        LOG_CRITICAL(Core_ARM11, "(unreachable) Invalid mount point {}", mount_point);
        return ResultPathNotFound;
    case PathParser::PathNotFound:
    case PathParser::NotFound:
        LOG_ERROR(Core_ARM11, "Path not found {}", full_path);
        return ResultPathNotFound;
    case PathParser::FileInPath:
    case PathParser::FileFound:
        LOG_ERROR(Core_ARM11, "Unexpected file or directory {}", full_path);
        return ResultUnexpectedFileOrDirectory;
    case PathParser::DirectoryFound:
        break; // Expected 'success' case
    }

    ForgetHeld(full_path);
    if (deleter(full_path)) {
        return ResultSuccess;
    }

    LOG_ERROR(Core_ARM11, "Directory not empty {}", full_path);
    return ResultDirectoryNotEmpty;
}

Result SaveDataArchive::DeleteDirectory(const Path& path) const {
    return DeleteDirectoryHelper(path, mount_point, FileUtil::DeleteDir);
}

Result SaveDataArchive::DeleteDirectoryRecursively(const Path& path) const {
    return DeleteDirectoryHelper(
        path, mount_point, [](const std::string& p) { return FileUtil::DeleteDirRecursively(p); });
}

Result SaveDataArchive::CreateFile(const Path& path, u64 size, u32 attributes) const {
    const PathParser path_parser(path);

    if (!path_parser.IsValid()) {
        LOG_ERROR(Core_ARM11, "Invalid path {}", path.DebugStr());
        return ResultInvalidPath;
    }

    const auto full_path = path_parser.BuildHostPath(mount_point);

    switch (path_parser.GetHostStatus(mount_point)) {
    case PathParser::InvalidMountPoint:
        LOG_CRITICAL(Core_ARM11, "(unreachable) Invalid mount point {}", mount_point);
        return ResultFileNotFound;
    case PathParser::PathNotFound:
        LOG_ERROR(Core_ARM11, "Path not found {}", full_path);
        return ResultPathNotFound;
    case PathParser::FileInPath:
        LOG_ERROR(Core_ARM11, "Unexpected file in path {}", full_path);
        return ResultUnexpectedFileOrDirectory;
    case PathParser::DirectoryFound:
    case PathParser::FileFound:
        LOG_ERROR(Core_ARM11, "{} already exists", full_path);
        return ResultFileAlreadyExists;
    case PathParser::NotFound:
        break; // Expected 'success' case
    }

    if (size == 0) {
        if (allow_zero_size_create) {
            FileUtil::CreateEmptyFile(full_path);
            return ResultSuccess;
        } else {
            LOG_DEBUG(Core_ARM11, "Zero-size file is not supported");
            return ResultUnsupportedOpenFlags;
        }
    }

    FileUtil::IOFile file(full_path, "wb");
    // Creates a sparse file (or a normal file on filesystems without the concept of sparse files)
    // We do this by seeking to the right size, then writing a single null byte.
    if (file.Seek(size - 1, SEEK_SET) && file.WriteBytes("", 1) == 1) {
        return ResultSuccess;
    }

    LOG_ERROR(Core_ARM11, "Too large file");
    return Result(ErrorDescription::TooLarge, ErrorModule::FS, ErrorSummary::OutOfResource,
                  ErrorLevel::Info);
}

Result SaveDataArchive::CreateDirectory(const Path& path, u32 attributes) const {
    const PathParser path_parser(path);

    if (!path_parser.IsValid()) {
        LOG_ERROR(Core_ARM11, "Invalid path {}", path.DebugStr());
        return ResultInvalidPath;
    }

    const auto full_path = path_parser.BuildHostPath(mount_point);

    switch (path_parser.GetHostStatus(mount_point)) {
    case PathParser::InvalidMountPoint:
        LOG_CRITICAL(Core_ARM11, "(unreachable) Invalid mount point {}", mount_point);
        return ResultFileNotFound;
    case PathParser::PathNotFound:
        LOG_ERROR(Core_ARM11, "Path not found {}", full_path);
        return ResultPathNotFound;
    case PathParser::FileInPath:
        LOG_ERROR(Core_ARM11, "Unexpected file in path {}", full_path);
        return ResultUnexpectedFileOrDirectory;
    case PathParser::DirectoryFound:
    case PathParser::FileFound:
        LOG_ERROR(Core_ARM11, "{} already exists", full_path);
        return ResultDirectoryAlreadyExists;
    case PathParser::NotFound:
        break; // Expected 'success' case
    }

    if (FileUtil::CreateDir(mount_point + path.AsString())) {
        return ResultSuccess;
    }

    LOG_CRITICAL(Core_ARM11, "(unreachable) Unknown error creating {}", mount_point);
    return Result(ErrorDescription::NoData, ErrorModule::FS, ErrorSummary::Canceled,
                  ErrorLevel::Status);
}

Result SaveDataArchive::RenameDirectory(const Path& src_path, const Path& dest_path) const {
    const PathParser path_parser_src(src_path);

    // TODO: Verify these return codes with HW
    if (!path_parser_src.IsValid()) {
        LOG_ERROR(Core_ARM11, "Invalid src path {}", src_path.DebugStr());
        return ResultInvalidPath;
    }

    const PathParser path_parser_dest(dest_path);

    if (!path_parser_dest.IsValid()) {
        LOG_ERROR(Core_ARM11, "Invalid dest path {}", dest_path.DebugStr());
        return ResultInvalidPath;
    }

    const auto src_path_full = path_parser_src.BuildHostPath(mount_point);
    const auto dest_path_full = path_parser_dest.BuildHostPath(mount_point);

    PutHeldOnDisk(src_path_full);
    ForgetHeld(src_path_full);
    ForgetHeld(dest_path_full);
    if (FileUtil::Rename(src_path_full, dest_path_full)) {
        return ResultSuccess;
    }

    // TODO(yuriks): This code probably isn't right, it'll return a Status even if the file didn't
    // exist or similar. Verify.
    return Result(ErrorDescription::NoData, ErrorModule::FS, // TODO: verify description
                  ErrorSummary::NothingHappened, ErrorLevel::Status);
}

ResultVal<std::unique_ptr<DirectoryBackend>> SaveDataArchive::OpenDirectory(const Path& path) {
    const PathParser path_parser(path);

    if (!path_parser.IsValid()) {
        LOG_ERROR(Core_ARM11, "Invalid path {}", path.DebugStr());
        return ResultInvalidPath;
    }

    const auto full_path = path_parser.BuildHostPath(mount_point);

    switch (path_parser.GetHostStatus(mount_point)) {
    case PathParser::InvalidMountPoint:
        LOG_CRITICAL(Core_ARM11, "(unreachable) Invalid mount point {}", mount_point);
        return ResultFileNotFound;
    case PathParser::PathNotFound:
    case PathParser::NotFound:
        LOG_ERROR(Core_ARM11, "Path not found {}", full_path);
        return ResultPathNotFound;
    case PathParser::FileInPath:
    case PathParser::FileFound:
        LOG_ERROR(Core_ARM11, "Unexpected file in path {}", full_path);
        return ResultUnexpectedFileOrDirectory;
    case PathParser::DirectoryFound:
        break; // Expected 'success' case
    }

    return std::make_unique<DiskDirectory>(full_path);
}

u64 SaveDataArchive::GetFreeBytes() const {
    // TODO: Stubbed to return 32MiB
    return 1024 * 1024 * 32;
}


// ---- extra data: a folder whose files keep their size ----

/**
 * A modified version of DiskFile for fixed-size file used by ExtSaveData
 * The file size can't be changed by SetSize or Write.
 */
class FixSizeDiskFile : public DiskFile {
public:
    FixSizeDiskFile(FileUtil::IOFile&& file, const Mode& mode) : DiskFile(std::move(file), mode) {
        size = GetSize();
    }

    bool SetSize(u64 size) const override {
        return false;
    }

    ResultVal<std::size_t> Write(u64 offset, std::size_t length, bool flush, bool update_timestamp,
                                 const u8* buffer) override {
        if (offset > size) {
            return ResultWriteBeyondEnd;
        } else if (offset == size) {
            return 0ULL;
        }

        if (offset + length > size) {
            length = size - offset;
        }

        return DiskFile::Write(offset, length, flush, update_timestamp, buffer);
    }

private:
    u64 size{};
};

/**
 * Archive backend for general extsave data archive type.
 * The behaviour of ExtSaveDataArchive is almost the same as SaveDataArchive, except for
 *  - file size can't be changed once created (thus creating zero-size file and openning with create
 *    flag are prohibited);
 *  - always open a file with read+write permission.
 */
class ExtSaveDataArchive : public SaveDataArchive {
public:
    explicit ExtSaveDataArchive(const std::string& mount_point) : SaveDataArchive(mount_point, false) {}

    std::string GetName() const override {
        return "ExtSaveDataArchive: " + mount_point;
    }

    ResultVal<std::unique_ptr<FileBackend>> OpenFile(const Path& path, const Mode& mode,
                                                     u32 attributes) override {
        LOG_DEBUG(Core_ARM11, "called path={} mode={:01X}", path.DebugStr(), mode.hex);

        const PathParser path_parser(path);

        if (!path_parser.IsValid()) {
            LOG_ERROR(Core_ARM11, "Invalid path {}", path.DebugStr());
            return ResultInvalidPath;
        }

        if (mode.hex == 0) {
            LOG_ERROR(Core_ARM11, "Empty open mode");
            return ResultUnsupportedOpenFlags;
        }

        if (mode.create_flag) {
            LOG_ERROR(Core_ARM11, "Create flag is not supported");
            return ResultUnsupportedOpenFlags;
        }

        const auto full_path = path_parser.BuildHostPath(mount_point);

        switch (path_parser.GetHostStatus(mount_point)) {
        case PathParser::InvalidMountPoint:
            LOG_CRITICAL(Core_ARM11, "(unreachable) Invalid mount point {}", mount_point);
            return ResultFileNotFound;
        case PathParser::PathNotFound:
            LOG_DEBUG(Core_ARM11, "Path not found {}", full_path);
            return ResultPathNotFound;
        case PathParser::FileInPath:
        case PathParser::DirectoryFound:
            LOG_DEBUG(Core_ARM11, "Unexpected file or directory in {}", full_path);
            return ResultUnexpectedFileOrDirectory;
        case PathParser::NotFound:
            LOG_DEBUG(Core_ARM11, "{} not found", full_path);
            return ResultFileNotFound;
        case PathParser::FileFound:
            break; // Expected 'success' case
        }

        FileUtil::IOFile file(full_path, "r+b");
        if (!file.IsOpen()) {
            LOG_CRITICAL(Core_ARM11, "(unreachable) Unknown error opening {}", full_path);
            return ResultFileNotFound;
        }

        Mode rwmode;
        rwmode.write_flag.Assign(1);
        rwmode.read_flag.Assign(1);
        return std::make_unique<FixSizeDiskFile>(std::move(file), rwmode);
    }

};

std::unique_ptr<ArchiveBackend> MakeExtSaveDataArchive(const std::string& mount_point) {
    return std::make_unique<ExtSaveDataArchive>(mount_point);
}


// ---- the SD card: a folder ----

ResultVal<std::unique_ptr<FileBackend>> SDMCArchive::OpenFile(const Path& path, const Mode& mode,
                                                              u32 attributes) {
    Mode modified_mode;
    modified_mode.hex = mode.hex;

    // SDMC archive always opens a file with at least read permission
    modified_mode.read_flag.Assign(1);

    return OpenFileBase(path, modified_mode);
}

ResultVal<std::unique_ptr<FileBackend>> SDMCArchive::OpenFileBase(const Path& path,
                                                                  const Mode& mode) const {
    LOG_DEBUG(Core_ARM11, "called path={} mode={:01X}", path.DebugStr(), mode.hex);

    const PathParser path_parser(path);

    if (!path_parser.IsValid()) {
        LOG_ERROR(Core_ARM11, "Invalid path {}", path.DebugStr());
        return ResultInvalidPath;
    }

    if (mode.hex == 0) {
        LOG_ERROR(Core_ARM11, "Empty open mode");
        return ResultInvalidOpenFlags;
    }

    if (mode.create_flag && !mode.write_flag) {
        LOG_ERROR(Core_ARM11, "Create flag set but write flag not set");
        return ResultInvalidOpenFlags;
    }

    const auto full_path = path_parser.BuildHostPath(mount_point);

    switch (path_parser.GetHostStatus(mount_point)) {
    case PathParser::InvalidMountPoint:
        LOG_CRITICAL(Core_ARM11, "(unreachable) Invalid mount point {}", mount_point);
        return ResultNotFound;
    case PathParser::PathNotFound:
    case PathParser::FileInPath:
        LOG_DEBUG(Core_ARM11, "Path not found {}", full_path);
        return ResultNotFound;
    case PathParser::DirectoryFound:
        LOG_DEBUG(Core_ARM11, "{} is not a file", full_path);
        return ResultUnexpectedFileOrDirectorySdmc;
    case PathParser::NotFound:
        if (!mode.create_flag) {
            LOG_DEBUG(Core_ARM11, "Non-existing file {} can't be open without mode create.",
                      full_path);
            return ResultNotFound;
        } else {
            // Create the file
            FileUtil::CreateEmptyFile(full_path);
        }
        break;
    case PathParser::FileFound:
        break; // Expected 'success' case
    }

    FileUtil::IOFile file(full_path, mode.write_flag ? "r+b" : "rb");
    if (!file.IsOpen()) {
        LOG_CRITICAL(Core_ARM11, "Error opening {}: {}", full_path, Common::GetLastErrorMsg());
        return ResultNotFound;
    }
    return std::make_unique<DiskFile>(std::move(file), mode);
}

Result SDMCArchive::DeleteFile(const Path& path) const {
    const PathParser path_parser(path);

    if (!path_parser.IsValid()) {
        LOG_ERROR(Core_ARM11, "Invalid path {}", path.DebugStr());
        return ResultInvalidPath;
    }

    const auto full_path = path_parser.BuildHostPath(mount_point);

    switch (path_parser.GetHostStatus(mount_point)) {
    case PathParser::InvalidMountPoint:
        LOG_CRITICAL(Core_ARM11, "(unreachable) Invalid mount point {}", mount_point);
        return ResultNotFound;
    case PathParser::PathNotFound:
    case PathParser::FileInPath:
    case PathParser::NotFound:
        LOG_DEBUG(Core_ARM11, "{} not found", full_path);
        return ResultNotFound;
    case PathParser::DirectoryFound:
        LOG_ERROR(Core_ARM11, "{} is not a file", full_path);
        return ResultUnexpectedFileOrDirectorySdmc;
    case PathParser::FileFound:
        break; // Expected 'success' case
    }

    ForgetHeld(full_path);
    if (FileUtil::Delete(full_path)) {
        return ResultSuccess;
    }

    LOG_CRITICAL(Core_ARM11, "(unreachable) Unknown error deleting {}", full_path);
    return ResultNotFound;
}

Result SDMCArchive::RenameFile(const Path& src_path, const Path& dest_path) const {
    const PathParser path_parser_src(src_path);

    // TODO: Verify these return codes with HW
    if (!path_parser_src.IsValid()) {
        LOG_ERROR(Core_ARM11, "Invalid src path {}", src_path.DebugStr());
        return ResultInvalidPath;
    }

    const PathParser path_parser_dest(dest_path);

    if (!path_parser_dest.IsValid()) {
        LOG_ERROR(Core_ARM11, "Invalid dest path {}", dest_path.DebugStr());
        return ResultInvalidPath;
    }

    const auto src_path_full = path_parser_src.BuildHostPath(mount_point);
    const auto dest_path_full = path_parser_dest.BuildHostPath(mount_point);

    PutHeldOnDisk(src_path_full); // (what the game wrote goes along under the new name)
    ForgetHeld(src_path_full);
    ForgetHeld(dest_path_full);
    if (FileUtil::Rename(src_path_full, dest_path_full)) {
        return ResultSuccess;
    }

    // TODO(yuriks): This code probably isn't right, it'll return a Status even if the file didn't
    // exist or similar. Verify.
    return Result(ErrorDescription::NoData, ErrorModule::FS, // TODO: verify description
                  ErrorSummary::NothingHappened, ErrorLevel::Status);
}

template <typename T>
static Result SdmcDeleteDirectoryHelper(const Path& path, const std::string& mount_point, T deleter) {
    const PathParser path_parser(path);

    if (!path_parser.IsValid()) {
        LOG_ERROR(Core_ARM11, "Invalid path {}", path.DebugStr());
        return ResultInvalidPath;
    }

    if (path_parser.IsRootDirectory())
        return ResultInvalidOpenFlags;

    const auto full_path = path_parser.BuildHostPath(mount_point);

    switch (path_parser.GetHostStatus(mount_point)) {
    case PathParser::InvalidMountPoint:
        LOG_CRITICAL(Core_ARM11, "(unreachable) Invalid mount point {}", mount_point);
        return ResultNotFound;
    case PathParser::PathNotFound:
    case PathParser::NotFound:
        LOG_ERROR(Core_ARM11, "Path not found {}", full_path);
        return ResultNotFound;
    case PathParser::FileInPath:
    case PathParser::FileFound:
        LOG_ERROR(Core_ARM11, "Unexpected file in path {}", full_path);
        return ResultUnexpectedFileOrDirectorySdmc;
    case PathParser::DirectoryFound:
        break; // Expected 'success' case
    }

    ForgetHeld(full_path);
    if (deleter(full_path)) {
        return ResultSuccess;
    }

    LOG_ERROR(Core_ARM11, "Directory not empty {}", full_path);
    return ResultUnexpectedFileOrDirectorySdmc;
}

Result SDMCArchive::DeleteDirectory(const Path& path) const {
    return SdmcDeleteDirectoryHelper(path, mount_point, FileUtil::DeleteDir);
}

Result SDMCArchive::DeleteDirectoryRecursively(const Path& path) const {
    return SdmcDeleteDirectoryHelper(
        path, mount_point, [](const std::string& p) { return FileUtil::DeleteDirRecursively(p); });
}

Result SDMCArchive::CreateFile(const Path& path, u64 size, u32 attributes) const {
    const PathParser path_parser(path);

    if (!path_parser.IsValid()) {
        LOG_ERROR(Core_ARM11, "Invalid path {}", path.DebugStr());
        return ResultInvalidPath;
    }

    const auto full_path = path_parser.BuildHostPath(mount_point);

    switch (path_parser.GetHostStatus(mount_point)) {
    case PathParser::InvalidMountPoint:
        LOG_CRITICAL(Core_ARM11, "(unreachable) Invalid mount point {}", mount_point);
        return ResultNotFound;
    case PathParser::PathNotFound:
    case PathParser::FileInPath:
        LOG_ERROR(Core_ARM11, "Path not found {}", full_path);
        return ResultNotFound;
    case PathParser::DirectoryFound:
        LOG_ERROR(Core_ARM11, "{} already exists", full_path);
        return ResultUnexpectedFileOrDirectorySdmc;
    case PathParser::FileFound:
        LOG_ERROR(Core_ARM11, "{} already exists", full_path);
        return ResultAlreadyExists;
    case PathParser::NotFound:
        break; // Expected 'success' case
    }

    if (size == 0) {
        FileUtil::CreateEmptyFile(full_path);
        return ResultSuccess;
    }

    FileUtil::IOFile file(full_path, "wb");
    // Creates a sparse file (or a normal file on filesystems without the concept of sparse files)
    // We do this by seeking to the right size, then writing a single null byte.
    if (file.Seek(size - 1, SEEK_SET) && file.WriteBytes("", 1) == 1) {
        return ResultSuccess;
    }

    LOG_ERROR(Core_ARM11, "Too large file");
    return Result(ErrorDescription::TooLarge, ErrorModule::FS, ErrorSummary::OutOfResource,
                  ErrorLevel::Info);
}

Result SDMCArchive::CreateDirectory(const Path& path, u32 attributes) const {
    const PathParser path_parser(path);

    if (!path_parser.IsValid()) {
        LOG_ERROR(Core_ARM11, "Invalid path {}", path.DebugStr());
        return ResultInvalidPath;
    }

    const auto full_path = path_parser.BuildHostPath(mount_point);

    switch (path_parser.GetHostStatus(mount_point)) {
    case PathParser::InvalidMountPoint:
        LOG_CRITICAL(Core_ARM11, "(unreachable) Invalid mount point {}", mount_point);
        return ResultNotFound;
    case PathParser::PathNotFound:
    case PathParser::FileInPath:
        LOG_ERROR(Core_ARM11, "Path not found {}", full_path);
        return ResultNotFound;
    case PathParser::DirectoryFound:
    case PathParser::FileFound:
        LOG_DEBUG(Core_ARM11, "{} already exists", full_path);
        return ResultAlreadyExists;
    case PathParser::NotFound:
        break; // Expected 'success' case
    }

    if (FileUtil::CreateDir(mount_point + path.AsString())) {
        return ResultSuccess;
    }

    LOG_CRITICAL(Core_ARM11, "(unreachable) Unknown error creating {}", mount_point);
    return Result(ErrorDescription::NoData, ErrorModule::FS, ErrorSummary::Canceled,
                  ErrorLevel::Status);
}

Result SDMCArchive::RenameDirectory(const Path& src_path, const Path& dest_path) const {
    const PathParser path_parser_src(src_path);

    // TODO: Verify these return codes with HW
    if (!path_parser_src.IsValid()) {
        LOG_ERROR(Core_ARM11, "Invalid src path {}", src_path.DebugStr());
        return ResultInvalidPath;
    }

    const PathParser path_parser_dest(dest_path);

    if (!path_parser_dest.IsValid()) {
        LOG_ERROR(Core_ARM11, "Invalid dest path {}", dest_path.DebugStr());
        return ResultInvalidPath;
    }

    const auto src_path_full = path_parser_src.BuildHostPath(mount_point);
    const auto dest_path_full = path_parser_dest.BuildHostPath(mount_point);

    if (FileUtil::Rename(src_path_full, dest_path_full)) {
        return ResultSuccess;
    }

    // TODO(yuriks): This code probably isn't right, it'll return a Status even if the file didn't
    // exist or similar. Verify.
    return Result(ErrorDescription::NoData, ErrorModule::FS, // TODO: verify description
                  ErrorSummary::NothingHappened, ErrorLevel::Status);
}

ResultVal<std::unique_ptr<DirectoryBackend>> SDMCArchive::OpenDirectory(const Path& path) {
    const PathParser path_parser(path);

    if (!path_parser.IsValid()) {
        LOG_ERROR(Core_ARM11, "Invalid path {}", path.DebugStr());
        return ResultInvalidPath;
    }

    const auto full_path = path_parser.BuildHostPath(mount_point);

    switch (path_parser.GetHostStatus(mount_point)) {
    case PathParser::InvalidMountPoint:
        LOG_CRITICAL(Core_ARM11, "(unreachable) Invalid mount point {}", mount_point);
        return ResultNotFound;
    case PathParser::PathNotFound:
    case PathParser::NotFound:
    case PathParser::FileFound:
        LOG_DEBUG(Core_ARM11, "{} not found", full_path);
        return ResultNotFound;
    case PathParser::FileInPath:
        LOG_DEBUG(Core_ARM11, "Unexpected file in path {}", full_path);
        return ResultUnexpectedFileOrDirectorySdmc;
    case PathParser::DirectoryFound:
        break; // Expected 'success' case
    }

    return std::make_unique<DiskDirectory>(full_path);
}

u64 SDMCArchive::GetFreeBytes() const {
    // TODO: Stubbed to return 1GiB
    return 1024 * 1024 * 1024;
}

ResultVal<std::unique_ptr<FileBackend>> SDMCWriteOnlyArchive::OpenFile(const Path& path,
                                                                       const Mode& mode,
                                                                       u32 attributes) {
    if (mode.read_flag) {
        LOG_ERROR(Core_ARM11, "Read flag is not supported");
        return ResultInvalidReadFlag;
    }
    return SDMCArchive::OpenFileBase(path, mode);
}

ResultVal<std::unique_ptr<DirectoryBackend>> SDMCWriteOnlyArchive::OpenDirectory(const Path& path) {
    LOG_ERROR(Core_ARM11, "Not supported");
    return ResultUnsupportedOpenFlags;
}


} // namespace Os::Disk
