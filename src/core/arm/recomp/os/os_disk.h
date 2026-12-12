// Copyright 2014-2024 Citra Emulator Project / Azahar Emulator Project / 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The recomp's own storage, the part that is folders on the PC: the 3DS's paths, files and directories of a host
   folder as the 3DS's file system shows them, and the three kinds of archive that are such folders (the game's
   save, its extra data, the SD card). Ported from the emulator's file_sys (archive_backend, path_parser,
   disk_archive, savedata_archive, archive_extsavedata, archive_sdmc): what each call does and answers is unchanged,
   so saves behave as they did; the emulator's timing model, save states and network play are not in it. */

#pragma once

#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include "common/bit_field.h"
#include "common/common_types.h"
#include "common/file_util.h"
#include "common/swap.h"
#include "core/types3ds/result.h"

namespace Os::Disk {

namespace ErrCodes {
enum {
    RomFSNotFound = 100,
    ArchiveNotMounted = 101,
    FileNotFound = 112,
    PathNotFound = 113,
    GameCardNotInserted = 141,
    NotFound = 120,
    FileAlreadyExists = 180,
    DirectoryAlreadyExists = 185,
    AlreadyExists = 190,
    InsufficientSpace = 210,
    InvalidOpenFlags = 230,
    DirectoryNotEmpty = 240,
    NotAFile = 250,
    NotFormatted = 340, ///< This is used by the FS service when creating a SaveData archive
    ExeFSSectionNotFound = 567,
    CommandNotAllowed = 630,
    InvalidReadFlag = 700,
    InvalidPath = 702,
    WriteBeyondEnd = 705,
    UnsupportedOpenFlags = 760,
    IncorrectExeFSReadSize = 761,
    UnexpectedFileOrDirectory = 770,
};
}

constexpr Result ResultInvalidPath(ErrCodes::InvalidPath, ErrorModule::FS,
                                   ErrorSummary::InvalidArgument, ErrorLevel::Usage);
constexpr Result ResultUnsupportedOpenFlags(ErrCodes::UnsupportedOpenFlags, ErrorModule::FS,
                                            ErrorSummary::NotSupported, ErrorLevel::Usage);
constexpr Result ResultInvalidOpenFlags(ErrCodes::InvalidOpenFlags, ErrorModule::FS,
                                        ErrorSummary::Canceled, ErrorLevel::Status);
constexpr Result ResultInvalidReadFlag(ErrCodes::InvalidReadFlag, ErrorModule::FS,
                                       ErrorSummary::InvalidArgument, ErrorLevel::Usage);
constexpr Result ResultFileNotFound(ErrCodes::FileNotFound, ErrorModule::FS, ErrorSummary::NotFound,
                                    ErrorLevel::Status);
constexpr Result ResultPathNotFound(ErrCodes::PathNotFound, ErrorModule::FS, ErrorSummary::NotFound,
                                    ErrorLevel::Status);
constexpr Result ResultNotFound(ErrCodes::NotFound, ErrorModule::FS, ErrorSummary::NotFound,
                                ErrorLevel::Status);
constexpr Result ResultUnexpectedFileOrDirectory(ErrCodes::UnexpectedFileOrDirectory,
                                                 ErrorModule::FS, ErrorSummary::NotSupported,
                                                 ErrorLevel::Usage);
constexpr Result ResultUnexpectedFileOrDirectorySdmc(ErrCodes::NotAFile, ErrorModule::FS,
                                                     ErrorSummary::Canceled, ErrorLevel::Status);
constexpr Result ResultDirectoryAlreadyExists(ErrCodes::DirectoryAlreadyExists, ErrorModule::FS,
                                              ErrorSummary::NothingHappened, ErrorLevel::Status);
constexpr Result ResultFileAlreadyExists(ErrCodes::FileAlreadyExists, ErrorModule::FS,
                                         ErrorSummary::NothingHappened, ErrorLevel::Status);
constexpr Result ResultAlreadyExists(ErrCodes::AlreadyExists, ErrorModule::FS,
                                     ErrorSummary::NothingHappened, ErrorLevel::Status);
constexpr Result ResultDirectoryNotEmpty(ErrCodes::DirectoryNotEmpty, ErrorModule::FS,
                                         ErrorSummary::Canceled, ErrorLevel::Status);
constexpr Result ResultGamecardNotInserted(ErrCodes::GameCardNotInserted, ErrorModule::FS,
                                           ErrorSummary::NotFound, ErrorLevel::Status);
constexpr Result ResultIncorrectExefsReadSize(ErrCodes::IncorrectExeFSReadSize, ErrorModule::FS,
                                              ErrorSummary::NotSupported, ErrorLevel::Usage);
constexpr Result ResultRomfsNotFound(ErrCodes::RomFSNotFound, ErrorModule::FS,
                                     ErrorSummary::NotFound, ErrorLevel::Status);
constexpr Result ResultCommandNotAllowed(ErrCodes::CommandNotAllowed, ErrorModule::FS,
                                         ErrorSummary::WrongArgument, ErrorLevel::Permanent);
constexpr Result ResultExefsSectionNotFound(ErrCodes::ExeFSSectionNotFound, ErrorModule::FS,
                                            ErrorSummary::NotFound, ErrorLevel::Status);
constexpr Result ResultInsufficientSpace(ErrCodes::InsufficientSpace, ErrorModule::FS,
                                         ErrorSummary::OutOfResource, ErrorLevel::Status);

/// Returned when a function is passed an invalid archive handle.
constexpr Result ResultInvalidArchiveHandle(ErrCodes::ArchiveNotMounted, ErrorModule::FS,
                                            ErrorSummary::NotFound,
                                            ErrorLevel::Status); // 0xC8804465
constexpr Result ResultWriteBeyondEnd(ErrCodes::WriteBeyondEnd, ErrorModule::FS,
                                      ErrorSummary::InvalidArgument, ErrorLevel::Usage);

/**
 * Variant of ResultNotFound returned in some places in the code. Unknown if these usages are
 * correct or a bug.
 */
constexpr Result ResultNotFoundInvalidState(ErrCodes::NotFound, ErrorModule::FS,
                                            ErrorSummary::InvalidState, ErrorLevel::Status);
constexpr Result ResultNotFormatted(ErrCodes::NotFormatted, ErrorModule::FS,
                                    ErrorSummary::InvalidState, ErrorLevel::Status);


/// How a path is given: nothing, bytes, text (ASCII), text (UTF-16).
enum class LowPathType : u32 {
    Invalid = 0,
    Empty = 1,
    Binary = 2,
    Char = 3,
    Wchar = 4,
};

union Mode {
    u32 hex = 0;
    BitField<0, 1, u32> read_flag;
    BitField<1, 1, u32> write_flag;
    BitField<2, 1, u32> create_flag;
};

class Path {
public:
    Path() : type(LowPathType::Invalid) {}
    Path(const char* path) : type(LowPathType::Char), string(path) {}
    Path(std::string path) : type(LowPathType::Char), string(std::move(path)) {}
    Path(std::vector<u8> binary_data) : type(LowPathType::Binary), binary(std::move(binary_data)) {}
    Path(LowPathType type, std::vector<u8> data);

    LowPathType GetType() const {
        return type;
    }
    std::string DebugStr() const;
    std::string AsString() const;
    std::u16string AsU16Str() const;
    std::vector<u8> AsBinary() const;

private:
    LowPathType type;
    std::vector<u8> binary;
    std::string string;
    std::u16string u16str;
};

/// What an archive was made with (FormatSaveData, CreateExtSaveData): kept next to it, told back on request.
struct ArchiveFormatInfo {
    u32_le total_size;
    u32_le number_directories;
    u32_le number_files;
    u8 duplicate_data;
};
static_assert(sizeof(ArchiveFormatInfo) == 16, "Invalid ArchiveFormatInfo size");

/// A directory entry as the 3DS reports it.
const std::size_t FILENAME_LENGTH = 0x20C / 2;
struct Entry {
    char16_t filename[FILENAME_LENGTH]; // the name (UTF-16, null-terminated)
    std::array<char, 9> short_name;     // its 8.3 name ('longfilename' -> 'LONGFI~1', null-terminated)
    char unknown1;
    std::array<char, 4> extension;      // its 8.3 extension (spaces for directories, null-terminated)
    char unknown2;
    char unknown3;
    char is_directory;
    char is_hidden;
    char is_archive;
    char is_read_only;
    u64 file_size;
};
static_assert(sizeof(Entry) == 0x228, "Directory Entry struct isn't exactly 0x228 bytes long!");
static_assert(offsetof(Entry, short_name) == 0x20C, "Wrong offset for short_name in Entry.");
static_assert(offsetof(Entry, extension) == 0x216, "Wrong offset for extension in Entry.");
static_assert(offsetof(Entry, is_archive) == 0x21E, "Wrong offset for is_archive in Entry.");
static_assert(offsetof(Entry, file_size) == 0x220, "Wrong offset for file_size in Entry.");

class FileBackend {
public:
    virtual ~FileBackend() = default;
    virtual ResultVal<std::size_t> Read(u64 offset, std::size_t length, u8* buffer) const = 0;
    virtual ResultVal<std::size_t> Write(u64 offset, std::size_t length, bool flush, bool update_timestamp,
                                         const u8* buffer) = 0;
    virtual u64 GetSize() const = 0;
    virtual bool SetSize(u64 size) const = 0;
    virtual bool Close() = 0;
    virtual void Flush() const = 0;
};

class DirectoryBackend {
public:
    virtual ~DirectoryBackend() = default;
    virtual u32 Read(u32 count, Entry* entries) = 0;
    virtual bool Close() = 0;
};

class ArchiveBackend {
public:
    virtual ~ArchiveBackend() = default;
    virtual std::string GetName() const = 0;
    virtual ResultVal<std::unique_ptr<FileBackend>> OpenFile(const Path& path, const Mode& mode, u32 attributes = 0) = 0;
    virtual Result DeleteFile(const Path& path) const = 0;
    virtual Result RenameFile(const Path& src_path, const Path& dest_path) const = 0;
    virtual Result DeleteDirectory(const Path& path) const = 0;
    virtual Result DeleteDirectoryRecursively(const Path& path) const = 0;
    virtual Result CreateFile(const Path& path, u64 size, u32 attributes = 0) const = 0;
    virtual Result CreateDirectory(const Path& path, u32 attributes = 0) const = 0;
    virtual Result RenameDirectory(const Path& src_path, const Path& dest_path) const = 0;
    virtual ResultVal<std::unique_ptr<DirectoryBackend>> OpenDirectory(const Path& path) = 0;
    virtual u64 GetFreeBytes() const = 0;
    virtual void Close() {}
};

/// A text path, checked and split: every archive that is a folder asks it what is at a path on the host.
class PathParser {
public:
    explicit PathParser(const Path& path);
    bool IsValid() const {
        return is_valid;
    }
    bool IsRootDirectory() const {
        return is_root;
    }
    enum HostStatus {
        InvalidMountPoint,
        PathNotFound,   // "/a/b/c" when "a" doesn't exist
        FileInPath,     // "/a/b/c" when "a" is a file
        FileFound,      // "/a/b/c" when "c" is a file
        DirectoryFound, // "/a/b/c" when "c" is a directory
        NotFound        // "/a/b/c" when "a/b/" exists but "c" doesn't exist
    };
    HostStatus GetHostStatus(std::string_view mount_point) const;
    std::string BuildHostPath(std::string_view mount_point) const;

private:
    std::vector<std::string> path_sequence;
    bool is_valid{};
    bool is_root{};
};

class DiskFile : public FileBackend {
public:
    DiskFile(FileUtil::IOFile&& file_, const Mode& mode_) : file(new FileUtil::IOFile(std::move(file_))) {
        mode.hex = mode_.hex;
    }
    ResultVal<std::size_t> Read(u64 offset, std::size_t length, u8* buffer) const override;
    ResultVal<std::size_t> Write(u64 offset, std::size_t length, bool flush, bool update_timestamp,
                                 const u8* buffer) override;
    u64 GetSize() const override;
    bool SetSize(u64 size) const override;
    bool Close() override;
    void Flush() const override {
        file->Flush();
    }

protected:
    Mode mode;
    std::unique_ptr<FileUtil::IOFile> file;
};

class DiskDirectory : public DirectoryBackend {
public:
    explicit DiskDirectory(const std::string& path);
    u32 Read(u32 count, Entry* entries) override;
    bool Close() override {
        return true;
    }

protected:
    FileUtil::FSTEntry directory{};
    std::vector<FileUtil::FSTEntry>::iterator children_iterator;
};

/// The game's save: a folder.
class SaveDataArchive : public ArchiveBackend {
public:
    explicit SaveDataArchive(const std::string& mount_point_, bool allow_zero_size_create_ = true)
        : mount_point(mount_point_), allow_zero_size_create(allow_zero_size_create_) {}
    std::string GetName() const override {
        return "SaveDataArchive: " + mount_point;
    }
    ResultVal<std::unique_ptr<FileBackend>> OpenFile(const Path& path, const Mode& mode, u32 attributes) override;
    Result DeleteFile(const Path& path) const override;
    Result RenameFile(const Path& src_path, const Path& dest_path) const override;
    Result DeleteDirectory(const Path& path) const override;
    Result DeleteDirectoryRecursively(const Path& path) const override;
    Result CreateFile(const Path& path, u64 size, u32 attributes) const override;
    Result CreateDirectory(const Path& path, u32 attributes) const override;
    Result RenameDirectory(const Path& src_path, const Path& dest_path) const override;
    ResultVal<std::unique_ptr<DirectoryBackend>> OpenDirectory(const Path& path) override;
    u64 GetFreeBytes() const override;

protected:
    std::string mount_point;
    bool allow_zero_size_create;
};

/// The SD card: a folder.
class SDMCArchive : public ArchiveBackend {
public:
    explicit SDMCArchive(const std::string& mount_point_) : mount_point(mount_point_) {}
    std::string GetName() const override {
        return "SDMCArchive: " + mount_point;
    }
    ResultVal<std::unique_ptr<FileBackend>> OpenFile(const Path& path, const Mode& mode, u32 attributes) override;
    Result DeleteFile(const Path& path) const override;
    Result RenameFile(const Path& src_path, const Path& dest_path) const override;
    Result DeleteDirectory(const Path& path) const override;
    Result DeleteDirectoryRecursively(const Path& path) const override;
    Result CreateFile(const Path& path, u64 size, u32 attributes) const override;
    Result CreateDirectory(const Path& path, u32 attributes) const override;
    Result RenameDirectory(const Path& src_path, const Path& dest_path) const override;
    ResultVal<std::unique_ptr<DirectoryBackend>> OpenDirectory(const Path& path) override;
    u64 GetFreeBytes() const override;

protected:
    ResultVal<std::unique_ptr<FileBackend>> OpenFileBase(const Path& path, const Mode& mode) const;
    std::string mount_point;
};

/// The SD card for writing only (what a game without full SD card access gets: photos).
class SDMCWriteOnlyArchive : public SDMCArchive {
public:
    explicit SDMCWriteOnlyArchive(const std::string& mount_point) : SDMCArchive(mount_point) {}
    std::string GetName() const override {
        return "SDMCWriteOnlyArchive: " + mount_point;
    }
    ResultVal<std::unique_ptr<FileBackend>> OpenFile(const Path& path, const Mode& mode, u32 attributes) override;
    ResultVal<std::unique_ptr<DirectoryBackend>> OpenDirectory(const Path& path) override;
};

/// Extra data: a folder whose files keep the size they were made with. -> the archive at a host folder
std::unique_ptr<ArchiveBackend> MakeExtSaveDataArchive(const std::string& mount_point);

/// The save's files are held in memory while the game has them open and go on the disk whole, replacing the old file
/// in one step (os_disk.cpp). This puts every changed one at or under path on the disk now (the game's commit, a
/// stop; an empty path: all of them). False: one could not be written (it stays as it was on the disk).
bool PutHeldOnDisk(const std::string& path = {});
/// Drops the held files at or under path (an empty path: all of them) without writing them: the files were deleted,
/// renamed or formatted, or the game stopped and they were written.
void ForgetHeld(const std::string& path = {});

} // namespace Os::Disk
