// Copyright 2020-2026 Citra Emulator Project / Azahar Emulator Project / 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The recomp's own storage, the game's data: its RomFS image (one stream of bytes the game's own code finds its
   files in) read out of the card image, and the same image with mods laid over it (LayeredFS: a mod's files replace
   or add to the game's, and the image's tables are rebuilt to say so). The layering is the emulator's (its
   file_sys/layered_fs and patch), ported: the image the game reads must be byte for byte what it was. */

#pragma once

#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include "common/common_types.h"
#include "common/file_util.h"
#include "common/swap.h"

namespace Os::Disk {

/// A RomFS image, readable.
class RomFSReader {
public:
    virtual ~RomFSReader() = default;
    virtual std::size_t GetSize() const = 0;
    virtual std::size_t ReadFile(std::size_t offset, std::size_t length, u8* buffer) = 0;
};

/// A stretch of a file on the PC (the game's data in its card image).
class FileRomFS final : public RomFSReader {
public:
    FileRomFS(const std::string& path, u64 offset_, u64 size_) : file(path, "rb"), offset(offset_), size(size_) {}
    bool IsOpen() const {
        return file.IsOpen();
    }
    std::size_t GetSize() const override {
        return static_cast<std::size_t>(size);
    }
    std::size_t ReadFile(std::size_t at, std::size_t length, u8* buffer) override {
        if (at >= size) {
            return 0;
        }
        length = static_cast<std::size_t>(std::min<u64>(length, size - at));
        return length ? file.ReadAtBytes(buffer, length, offset + at) : 0;
    }

private:
    FileUtil::IOFile file;
    u64 offset, size;
};

/// What applying a patch file to one of the game's files came to.
enum class PatchResult { Success, ErrorPatches, ErrorPatchesInvalidTitle };
namespace Patch {
PatchResult ApplyIpsPatch(const std::vector<u8>& patch, std::vector<u8>& buffer);
PatchResult ApplyBpsPatch(const std::vector<u8>& patch, std::vector<u8>& buffer);
} // namespace Patch

struct RomFSHeader {
    struct Descriptor {
        u32_le offset;
        u32_le length;
    };
    u32_le header_length;
    Descriptor directory_hash_table;
    Descriptor directory_metadata_table;
    Descriptor file_hash_table;
    Descriptor file_metadata_table;
    u32_le file_data_offset;
};
static_assert(sizeof(RomFSHeader) == 0x28, "Size of RomFSHeader is not correct");

/**
 * LayeredFS implementation. This basically adds a layer to another RomFSReader.
 *
 * patch_path: Path for RomFS replacements. Files present in this path replace or create
 * corresponding files in RomFS.
 * patch_ext_path: Path for RomFS extensions. Files present in this path:
 *  - When with an extension of ".stub", remove the corresponding file in the RomFS.
 *  - When with an extension of ".ips" or ".bps", patch the file in the RomFS.
 * mounts: more host folders like patch_path, each put at a directory of the RomFS instead of its root:
 * {host folder with a trailing separator, RomFS directory as "/Item/Model/Custom/"}. A mod's simple asset folders.
 */
class LayeredFS : public RomFSReader {
public:
    using Mounts = std::vector<std::pair<std::string, std::string>>;

    explicit LayeredFS(std::shared_ptr<RomFSReader> romfs, std::string patch_path,
                       std::string patch_ext_path, bool load_relocations = true,
                       const Mounts& mounts = {});
    ~LayeredFS() override;

    std::size_t GetSize() const override;
    std::size_t ReadFile(std::size_t offset, std::size_t length, u8* buffer) override;

    bool DumpRomFS(const std::string& target_path);

    /// One file of the data, whole, by its path ("/Bg/Data/idr_jmp.bin"), as the game reads it (mods laid over).
    bool ReadPath(const std::string& path, std::vector<u8>* out);

private:
    struct File;
    struct Directory {
        std::string name;
        std::string path; // with trailing '/'
        std::vector<std::unique_ptr<File>> files;
        std::vector<std::unique_ptr<Directory>> directories;
        Directory* parent;
    };

    std::string ReadName(u32 offset, u32 name_length);

    // Loads the current directory, then its children.
    // Returns offset of the next sibling directory to load (0xFFFFFFFF if the last directory)
    u32 LoadDirectory(Directory& current, u32 offset);

    // Load the file at offset.
    // Returns offset of the next sibling file to load (0xFFFFFFFF if the last file)
    u32 LoadFile(Directory& parent, u32 offset);

    // Load replace/create relocations
    void LoadRelocations();

    // The files of the host folder `host` (trailing separator) replace / are created in the directory
    // `at` ("/" or "/a/b/"), which is made when the RomFS has none
    void LoadTree(const std::string& host, const std::string& at);

    // Load patch/remove relocations
    void LoadExtRelocations();

    // Calculate the offset of a single directory add it to the map and list of directories
    void PrepareBuildDirectory(Directory& current);

    // Calculate the offset of a single file add it to the map and list of files
    void PrepareBuildFile(File& current);

    // Recursively generate a sequence of files and directories and their offsets for all
    // children of current. (The current directory itself is not handled.)
    void PrepareBuild(Directory& current);

    void BuildDirectories();
    void BuildFiles();

    // Recursively extract a directory and all its contents to target_path
    // target_path should be without trailing '/'.
    bool ExtractDirectory(Directory& current, const std::string& target_path);

    void RebuildMetadata();

    void Load();

    std::shared_ptr<RomFSReader> romfs;
    std::string patch_path;
    std::string patch_ext_path;
    bool load_relocations;
    std::vector<std::string> mount_hosts;  // more folders like patch_path ...
    std::vector<std::string> mount_points; // ... and the RomFS directory each one's files go into

    RomFSHeader header;
    Directory root;
    std::unordered_map<std::string, File*> file_path_map;
    std::unordered_map<std::string, Directory*> directory_path_map;
    std::map<u64, File*> data_offset_map; // assigned data offset -> file
    std::vector<u8> metadata;             // Includes header, hash table and metadata

    // Used for rebuilding header
    std::vector<u32_le> directory_hash_table;
    std::vector<u32_le> file_hash_table;

    std::unordered_map<Directory*, u32>
        directory_metadata_offset_map;        // directory -> metadata offset
    std::vector<Directory*> directory_list;   // sequence of directories to be written to metadata
    u64 current_directory_offset{};           // current directory metadata offset
    std::vector<u8> directory_metadata_table; // rebuilt directory metadata table

    std::unordered_map<File*, u32> file_metadata_offset_map; // file -> metadata offset
    std::vector<File*> file_list;        // sequence of files to be written to metadata
    u64 current_file_offset{};           // current file metadata offset
    std::vector<u8> file_metadata_table; // rebuilt file metadata table
    u64 current_data_offset{};           // current assigned data offset
};

} // namespace Os::Disk
