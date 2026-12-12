// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* fs:USER, the file system: the game's own files (its RomFS, read as one big file it finds its way in itself), its
   save, its extra data (photos, exhibition houses, DLC), the SD card and the system's shared archives (Mii data,
   the word filter). The game opens an archive, gets a number for it, opens files and directories in it by path, and
   gets a session for each: a File or a Directory below, which it then sends its reads and writes to.

   What is behind an archive is Os::Storage's business (os.h); this file is the protocol. */

#include <cstring>
#include "common/logging/log.h"
#include "core/arm/recomp/os/os.h"

namespace Os {

namespace {

// results of the file system module (17)
constexpr u32 kUnsupportedOpenFlags = 0xE0C046F8; // 760, not supported, usage: not on a sub file
constexpr u32 kWriteBeyondEnd = 0xE0E046C1;       // 705, invalid argument, usage
constexpr u32 kInvalidPath = 0xE0E046BE;          // 702, invalid argument, usage
constexpr u32 kNotImplemented = 0xD8C047F4;       // 1012, not supported, permanent: another program's save

/// A path the game passed: its type and size among the normal words, its bytes in a static buffer (the address
/// follows the descriptor).
LowPath PathAt(Request& r, u32 type, u32 size, u32 addr) {
    LowPath path;
    path.type = type;
    path.data.resize(size);
    if (size) {
        r.os.ReadBlock(addr, path.data.data(), size);
    }
    return path;
}
u64 U64(const u32* words) {
    return static_cast<u64>(words[0]) | static_cast<u64>(words[1]) << 32;
}

/// One connection to an open file. A link (OpenLinkFile) or a window on part of the file (OpenSubFile) is another
/// connection, another File on the same data.
class File final : public Service {
public:
    File(std::shared_ptr<FileData> data_, u64 offset_, u64 size_, bool sub_, u32 priority_)
        : data(std::move(data_)), offset(offset_), size(size_), sub(sub_), priority(priority_) {}

    void Handle(Request& r) override {
        switch (r.Command()) {
        case 0x0801: { // OpenSubFile (offset, size): a window on a part of this file
            const s64 from = static_cast<s64>(U64(&r.cmd[1])), length = static_cast<s64>(U64(&r.cmd[3]));
            u32 result = kOk;
            if (sub) {
                result = kUnsupportedOpenFlags;
            } else if (from < 0 || length < 0 || static_cast<u64>(from + length) > size) {
                result = kWriteBeyondEnd;
            }
            Connect(r, result, result == kOk ? std::make_shared<File>(data, from, length, true, priority) : nullptr);
            break;
        }
        case 0x0802: { // Read (offset, length; a buffer to fill)
            u64 from = U64(&r.cmd[1]);
            u32 length = r.cmd[3];
            const u32 descriptor = r.cmd[4], addr = r.cmd[5];
            if (sub && length > size) {
                length = static_cast<u32>(size);
            }
            from += offset;
            std::vector<u8> buffer(length);
            u32 done = 0;
            const u32 result = data->Read(from, length, buffer.data(), &done);
            if (result == kOk && done) {
                r.os.WriteBlock(addr, buffer.data(), done);
            }
            r.Answer(2, 2, result);
            r.cmd[2] = result == kOk ? done : 0;
            r.cmd[3] = descriptor;
            r.cmd[4] = addr;
            break;
        }
        case 0x0803: { // Write (offset, length, flags: low byte flush, next byte time stamp; the bytes)
            const u64 from = U64(&r.cmd[1]);
            const u32 length = r.cmd[3], flags = r.cmd[4], descriptor = r.cmd[5], addr = r.cmd[6];
            u32 result = kUnsupportedOpenFlags, done = 0;
            if (!sub) {
                std::vector<u8> buffer(length);
                if (length) {
                    r.os.ReadBlock(addr, buffer.data(), length);
                }
                result = data->Write(from, length, (flags & 0xFF) != 0, (flags & 0xFF00) != 0, buffer.data(), &done);
                size = data->Size();
            }
            r.Answer(2, 2, result);
            r.cmd[2] = result == kOk ? done : 0;
            r.cmd[3] = descriptor;
            r.cmd[4] = addr;
            break;
        }
        case 0x0804: // GetSize
            r.Answer(3, 0);
            r.cmd[2] = static_cast<u32>(size);
            r.cmd[3] = static_cast<u32>(size >> 32);
            break;
        case 0x0805: // SetSize (size)
            if (sub) {
                r.Answer(1, 0, kUnsupportedOpenFlags);
                break;
            }
            size = U64(&r.cmd[1]);
            data->Resize(size);
            r.Answer(1, 0);
            break;
        case 0x0808: // Close
            data->Close();
            r.Answer(1, 0);
            break;
        case 0x0809: // Flush
            if (sub) {
                r.Answer(1, 0, kUnsupportedOpenFlags);
                break;
            }
            data->Flush();
            r.Answer(1, 0);
            break;
        case 0x080A: // SetPriority (priority)
            priority = r.cmd[1];
            r.Answer(1, 0);
            break;
        case 0x080B: // GetPriority
            r.Answer(2, 0);
            r.cmd[2] = priority;
            break;
        case 0x080C: // OpenLinkFile: another connection to the whole file
            Connect(r, kOk, std::make_shared<File>(data, 0, data->Size(), false, priority));
            break;
        default:
            Unknown(r, "fs:File");
        }
    }

    /// Answers with a result and (when there is one) a new connection the game owns from now on.
    static void Connect(Request& r, u32 result, std::shared_ptr<Service> service, const char* name = "fs:File") {
        r.Answer(1, 2, result);
        r.cmd[2] = MoveHandles(1);
        r.cmd[3] = service ? r.os.Give(r.os.NewSession(std::move(service), name)) : 0;
    }

private:
    std::shared_ptr<FileData> data;
    u64 offset, size; ///< this connection's window on the file (all of it, unless it is a sub file)
    bool sub;
    u32 priority;
};

class Directory final : public Service {
public:
    explicit Directory(std::unique_ptr<DirData> data_) : data(std::move(data_)) {}

    void Handle(Request& r) override {
        switch (r.Command()) {
        case 0x0801: { // Read (how many entries; a buffer for them)
            const u32 count = r.cmd[1], descriptor = r.cmd[2], addr = r.cmd[3];
            std::vector<u8> entries(static_cast<std::size_t>(count) * 0x228);
            const u32 read = data->Read(count, entries.data());
            if (read) {
                r.os.WriteBlock(addr, entries.data(), read * 0x228);
            }
            r.Answer(2, 2);
            r.cmd[2] = read;
            r.cmd[3] = descriptor;
            r.cmd[4] = addr;
            break;
        }
        case 0x0802: // Close
            data->Close();
            r.Answer(1, 0);
            break;
        default:
            Unknown(r, "fs:Dir");
        }
    }

private:
    std::unique_ptr<DirData> data;
};

class Fs final : public Service {
public:
    void Handle(Request& r) override {
        Storage& files = r.os.Files();
        u32* const c = r.cmd;
        switch (r.Command()) {
        case 0x0801: // Initialize (the calling process)
        case 0x0861: // InitializeWithSdkVersion (version; the calling process)
            r.Answer(1, 0);
            break;
        case 0x0802: { // OpenFile (transaction; archive; path type, size; mode; attributes; the path)
            std::unique_ptr<FileData> file;
            const u32 result = files.OpenFile(U64(&c[2]), PathAt(r, c[4], c[5], c[9]), c[6], c[7], &file);
            Opened(r, result, std::move(file));
            break;
        }
        case 0x0803: { // OpenFileDirectly (transaction; archive ID, its path type, size; the file's path type, size;
                       // mode; attributes; both paths): the archive is open only for this
            const LowPath archive_path = PathAt(r, c[3], c[4], c[10]), file_path = PathAt(r, c[5], c[6], c[12]);
            const u32 mode = c[7], attributes = c[8];
            u64 archive = 0;
            u32 result = files.OpenArchive(c[2], archive_path, &archive);
            std::unique_ptr<FileData> file;
            if (result == kOk) {
                result = files.OpenFile(archive, file_path, mode, attributes, &file);
                files.CloseArchive(archive);
            } else {
                LOG_ERROR(Core_ARM11, "os: fs:USER: no archive {:08X} to open a file in directly: {:08X}", c[2], result);
            }
            Opened(r, result, std::move(file));
            break;
        }
        case 0x0804: // DeleteFile (transaction; archive; path type, size; the path)
            r.Answer(1, 0, files.DeleteFile(U64(&c[2]), PathAt(r, c[4], c[5], c[7])));
            break;
        case 0x0805:   // RenameFile (transaction; archive, path type, size; the same for the new name; both paths)
        case 0x080A: { // RenameDirectory
            const LowPath from = PathAt(r, c[4], c[5], c[11]), to = PathAt(r, c[8], c[9], c[13]);
            const u64 a = U64(&c[2]), b = U64(&c[6]);
            r.Answer(1, 0, r.Command() == 0x0805 ? files.RenameFile(a, from, b, to) : files.RenameDirectory(a, from, b, to));
            break;
        }
        case 0x0806: // DeleteDirectory (transaction; archive; path type, size; the path)
        case 0x0807: // DeleteDirectoryRecursively
            r.Answer(1, 0, files.DeleteDirectory(U64(&c[2]), PathAt(r, c[4], c[5], c[7]), r.Command() == 0x0807));
            break;
        case 0x0808: // CreateFile (transaction; archive; path type, size; attributes; the file's size; the path)
            r.Answer(1, 0, files.CreateFile(U64(&c[2]), PathAt(r, c[4], c[5], c[10]), U64(&c[7]), c[6]));
            break;
        case 0x0809: // CreateDirectory (transaction; archive; path type, size; attributes; the path)
            r.Answer(1, 0, files.CreateDirectory(U64(&c[2]), PathAt(r, c[4], c[5], c[8]), c[6]));
            break;
        case 0x080B: { // OpenDirectory (archive; path type, size; the path)
            std::unique_ptr<DirData> dir;
            const u32 result = files.OpenDirectory(U64(&c[1]), PathAt(r, c[3], c[4], c[6]), &dir);
            File::Connect(r, result, result == kOk ? std::make_shared<Directory>(std::move(dir)) : nullptr, "fs:Dir");
            break;
        }
        case 0x080C: { // OpenArchive (archive ID; path type, size; the path)
            u64 archive = 0;
            const u32 result = files.OpenArchive(c[1], PathAt(r, c[2], c[3], c[5]), &archive);
            r.Answer(3, 0, result);
            c[2] = static_cast<u32>(archive);
            c[3] = static_cast<u32>(archive >> 32);
            break;
        }
        case 0x080D: { // ControlArchive (archive; action; input size, output size; both buffers): the save's commit
            const u64 archive = U64(&c[1]);
            const u32 action = c[3], in_size = c[4], out_size = c[5], in_addr = c[7], out_addr = c[9];
            std::vector<u8> in(in_size), out(out_size);
            if (in_size) {
                r.os.ReadBlock(in_addr, in.data(), in_size);
            }
            const u32 result = files.Control(archive, action, in.data(), in_size, out.data(), out_size);
            if (result == kOk && out_size) {
                r.os.WriteBlock(out_addr, out.data(), out_size);
            }
            r.Answer(1, 0, result);
            break;
        }
        case 0x080E: // CloseArchive (archive)
            r.Answer(1, 0, files.CloseArchive(U64(&c[1])));
            break;
        case 0x080F: { // FormatThisUserSaveData (block size; directories; files; directory buckets; file buckets;
                       // duplicate data)
            Storage::Format format;
            format.directories = c[2];
            format.files = c[3];
            format.duplicate = static_cast<u8>(c[6] & 0xFF) != 0;
            format.total_size = c[1] * 512;
            r.Answer(1, 0, files.FormatSave(format, c[4], c[5]));
            break;
        }
        case 0x0812: { // GetFreeBytes (archive)
            u64 bytes = 0;
            const u32 result = files.FreeBytes(U64(&c[1]), &bytes);
            r.Answer(3, 0, result);
            c[2] = static_cast<u32>(bytes);
            c[3] = static_cast<u32>(bytes >> 32);
            break;
        }
        case 0x0814: // GetSdmcArchiveResource
        case 0x0815: // GetNandArchiveResource
        case 0x0849: { // GetArchiveResource (medium)
            Storage::Resource resource{};
            const u32 media = r.Command() == 0x0814 ? 1 : r.Command() == 0x0815 ? 0 : c[1];
            const u32 result = files.MediaResource(media, &resource);
            if (result != kOk) {
                r.Answer(1, 0, result);
                break;
            }
            r.Answer(5, 0);
            c[2] = resource.sector_bytes;
            c[3] = resource.cluster_bytes;
            c[4] = resource.clusters;
            c[5] = resource.free_clusters;
            break;
        }
        case 0x0817: // IsSdmcDetected
        case 0x0818: // IsSdmcWritable
            r.Answer(2, 0);
            c[2] = files.SdCard();
            break;
        case 0x0821: // CardSlotIsInserted: the game is not on a card
            r.Answer(2, 0);
            c[2] = 0;
            break;
        case 0x0845: { // GetFormatInfo (archive ID; path type, size; the path)
            Storage::Format format;
            const u32 result = files.FormatInfo(c[1], PathAt(r, c[2], c[3], c[5]), &format);
            r.Answer(5, 0, result);
            c[2] = result == kOk ? format.total_size : 0;
            c[3] = result == kOk ? format.directories : 0;
            c[4] = result == kOk ? format.files : 0;
            c[5] = result == kOk ? (format.duplicate != 0) : 0;
            break;
        }
        case 0x084C: { // FormatSaveData (archive ID; path type, size; block size; directories; files; directory
                       // buckets; file buckets; duplicate data; the path): only the game's own save
            Storage::Format format;
            format.total_size = c[4] * 512;
            format.directories = c[5];
            format.files = c[6];
            format.duplicate = static_cast<u8>(c[9] & 0xFF) != 0;
            u32 result;
            if (c[1] != 4) { // (the save data archive)
                result = kInvalidPath;
            } else if (c[2] != 1) { // (a path that is not empty: another program's save)
                result = kNotImplemented;
            } else {
                result = files.FormatSave(format, c[7], c[8]);
            }
            r.Answer(1, 0, result);
            break;
        }
        case 0x0851: { // CreateExtSaveData (medium, ID low, high; directories; files; size limit; icon size; the
                       // icon)
            const u32 media = c[1] & 0xFF, unknown = (c[1] >> 8) & 0xFF, low = c[2], high = c[3];
            const u32 icon_size = c[9], descriptor = c[10], addr = c[11];
            Storage::Format format;
            format.total_size = c[7]; // (the size limit's low word, as the emulator has it)
            format.directories = c[5];
            format.files = c[6];
            std::vector<u8> icon(icon_size);
            if (icon_size) {
                r.os.ReadBlock(addr, icon.data(), icon_size);
            }
            const u32 result =
                files.CreateExtData(media, static_cast<u8>(unknown), high, low, icon.data(), icon_size, format, U64(&c[7]));
            r.Answer(1, 2, result);
            c[2] = descriptor;
            c[3] = addr;
            break;
        }
        case 0x0852: // DeleteExtSaveData (medium, ID low, high)
            r.Answer(1, 0, files.DeleteExtData(c[1] & 0xFF, static_cast<u8>((c[1] >> 8) & 0xFF), c[3], c[2]));
            break;
        case 0x0862: // SetPriority (priority)
            priority = c[1];
            r.Answer(1, 0);
            break;
        case 0x0863: // GetPriority
            r.Answer(2, 0);
            c[2] = priority;
            break;
        case 0x086E: // SetThisSaveDataSecureValue (slot; value): the roll-back guard of the save, not kept
        case 0x0875: // SetSaveDataSecureValue (archive; slot; value; flush): the same, of an archive that is open
            r.Answer(1, 0);
            break;
        case 0x086F: // GetThisSaveDataSecureValue (slot): there is none; the game is "on a card"; the value 0
            r.Answer(5, 0);
            c[2] = 0;
            c[3] = 1;
            c[4] = c[5] = 0;
            break;
        default:
            Unknown(r, "fs:USER");
        }
    }

private:
    static void Opened(Request& r, u32 result, std::unique_ptr<FileData> file) {
        std::shared_ptr<Service> session;
        if (result == kOk && file) {
            std::shared_ptr<FileData> data = std::move(file);
            const u64 size = data->Size();
            session = std::make_shared<File>(std::move(data), 0, size, false, 0);
        }
        File::Connect(r, result, std::move(session));
    }

    u32 priority = 0xFFFFFFFF;
};

} // namespace

std::shared_ptr<Service> MakeFs(Host&) {
    return std::make_shared<Fs>();
}

} // namespace Os
