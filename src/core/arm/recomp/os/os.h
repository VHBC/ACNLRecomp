// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The recomp's own system layer: the services the game talks to, written for this one game.

   The game (recompiled, but still a 3DS program) asks the system for everything through requests to named services
   ("fs:USER", "gsp::Gpu", ...): a command buffer of 32-bit words in the calling thread's storage, answered in place.
   The services here read and answer that buffer as it is in the game's memory, and reach the system underneath only
   through Host below (kernel objects, the game's memory, time), which the recomp's own kernel implements (os_kernel.h).

   Every start runs on this system alone: the own kernel, loader, linker, storage, system pages, run loop and every
   service here. Of the emulator only its CPU cores, RAM, timer queue, graphics, sound, input devices and cameras are
   left underneath, used as libraries (os_parts.cpp). What the game asks and what each service answers can be
   recorded and compared with an earlier recording (os_census.h; the recomp project's tools/os_trace_diff.py). */

#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "common/common_types.h"

namespace Os {

/// A handle as the game has it.
using Handle = u32;
/// A kernel object a service holds on to (an event, a mutex, a block of shared memory, a session).
using Obj = std::shared_ptr<void>;

enum class Reset { OneShot, Sticky, Pulse };

class Service;

/// A path as the 3DS's file system takes it: 1 nothing, 2 binary, 3 text (ASCII), 4 text (UTF-16).
struct LowPath {
    u32 type = 1;
    std::vector<u8> data;
};

/// An open file.
class FileData {
public:
    virtual ~FileData() = default;
    /// -> the result; *done: how many bytes were read / written
    virtual u32 Read(u64 offset, u32 size, u8* out, u32* done) = 0;
    virtual u32 Write(u64 offset, u32 size, bool flush, bool stamp, const u8* in, u32* done) = 0;
    virtual u64 Size() = 0;
    virtual void Resize(u64 size) = 0;
    virtual void Flush() = 0;
    virtual void Close() = 0;
};

/// An open directory, read entry by entry: an entry is 0x228 bytes (the name in UTF-16, the 8.3 name, the flags
/// directory / hidden / archive / read-only, the size).
class DirData {
public:
    virtual ~DirData() = default;
    /// Reads up to `count` entries into `entries` (count x 0x228 bytes). -> how many
    virtual u32 Read(u32 count, u8* entries) = 0;
    virtual void Close() = 0;
};

/// Where the game's files are: its own data (RomFS), its save, its extra data, the SD card, the system's shared
/// archives. Archives are opened by the 3DS's archive ID and path and named by a number from then on; every call
/// answers with a 3DS result (0: fine).
class Storage {
public:
    virtual ~Storage() = default;
    struct Format {
        u32 total_size = 0, directories = 0, files = 0;
        u8 duplicate = 0;
    };
    struct Resource {
        u32 sector_bytes, cluster_bytes, clusters, free_clusters;
    };
    virtual u32 OpenArchive(u32 id, const LowPath& path, u64* archive) = 0;
    virtual u32 CloseArchive(u64 archive) = 0;
    virtual u32 OpenFile(u64 archive, const LowPath& path, u32 mode, u32 attributes, std::unique_ptr<FileData>* file) = 0;
    virtual u32 OpenDirectory(u64 archive, const LowPath& path, std::unique_ptr<DirData>* dir) = 0;
    virtual u32 DeleteFile(u64 archive, const LowPath& path) = 0;
    virtual u32 RenameFile(u64 from, const LowPath& from_path, u64 to, const LowPath& to_path) = 0;
    virtual u32 DeleteDirectory(u64 archive, const LowPath& path, bool with_contents) = 0;
    virtual u32 CreateFile(u64 archive, const LowPath& path, u64 size, u32 attributes) = 0;
    virtual u32 CreateDirectory(u64 archive, const LowPath& path, u32 attributes) = 0;
    virtual u32 RenameDirectory(u64 from, const LowPath& from_path, u64 to, const LowPath& to_path) = 0;
    virtual u32 FreeBytes(u64 archive, u64* bytes) = 0;
    /// (the save's "commit" is one)
    virtual u32 Control(u64 archive, u32 action, u8* in, u32 in_size, u8* out, u32 out_size) = 0;
    /// The game's own save, made new.
    virtual u32 FormatSave(const Format& format, u32 directory_buckets, u32 file_buckets) = 0;
    virtual u32 FormatInfo(u32 id, const LowPath& path, Format* format) = 0;
    virtual u32 CreateExtData(u32 media, u8 unknown, u32 high, u32 low, const u8* icon, u32 icon_size, const Format& format,
                              u64 total_size) = 0;
    virtual u32 DeleteExtData(u32 media, u8 unknown, u32 high, u32 low) = 0;
    /// How big and how full a medium is (0 the console's memory, 1 the SD card).
    virtual u32 MediaResource(u32 media, Resource* resource) = 0;
    /// Whether there is an SD card.
    virtual bool SdCard() = 0;
};

/// The graphics library under gsp::Gpu: the 3DS's GPU as the game drives it.
class Gfx {
public:
    virtual ~Gfx() = default;
    /// A GPU register, by its offset in the register block.
    virtual u32 ReadReg(u32 offset) = 0;
    virtual void WriteReg(u32 offset, u32 value) = 0;
    /// One GX command of the game's queue, 0x20 bytes: draw a command list, fill memory, transfer / copy to a frame
    /// buffer, ...
    virtual void Execute(const u8* command) = 0;
    /// A screen's (0 top, 1 bottom) next frame buffer: 7 words {which, address left eye, right eye, stride, format,
    /// shown, unknown}.
    virtual void SetBufferSwap(u32 screen, const u32* info) = 0;
    virtual void ForceBlack(bool on) = 0;
    /// The GPU's interrupts from now on: 0 / 1 a memory fill is done, 2 / 3 the top / bottom screen's vertical
    /// blank, 4 a transfer is done, 5 a command list is done, 6 a DMA is done; and how long from now each is due.
    virtual void OnInterrupt(std::function<void(u32 id, u64 delay_ns)> handler) = 0;
    /// The game takes the screens: what the library sets up per game (first: it did not have them already).
    virtual void GameTakesScreens(bool first) = 0;
    /// A service wrote into the game's memory there: what the library has cached of it no longer holds.
    virtual void MemoryChanged(u32 addr, u32 size) = 0;
    /// Timing the library knows of: this game needs its "transfer done" late; every interrupt as late as a 3DS's.
    virtual bool LateCopies() = 0;
    virtual bool SlowInterrupts() = 0;
};

/// The sound library under dsp::DSP: the 3DS's sound chip (the DSP) as the game's sound code drives it.
class Audio {
public:
    virtual ~Audio() = default;
    virtual u16 RecvData(u32 reg) = 0;
    virtual bool RecvDataIsReady(u32 reg) = 0;
    virtual void SetSemaphore(u16 value) = 0;
    /// The pipes between the game and the chip (2: audio).
    virtual void PipeWrite(u32 pipe, const u8* data, u32 size) = 0;
    virtual u32 PipeReadable(u32 pipe) = 0;
    virtual std::vector<u8> PipeRead(u32 pipe, u32 size) = 0;
    /// The program the game loads into the chip.
    virtual void LoadComponent(const u8* program, u32 size) = 0;
    virtual void UnloadComponent() = 0;
    /// The chip's interrupts from now on: type 0, 1, or 2 = of a pipe.
    virtual void OnInterrupt(std::function<void(u32 type, u32 pipe)> handler) = 0;
    virtual bool Headphones() = 0;
};

/// A camera under cam:u: where the picture comes from (a webcam, an image, the viewfinder window), as the player's
/// settings say. The numbers are the 3DS's own (flip, effect, format, frame rate: os_cam.cpp).
class Camera {
public:
    virtual ~Camera() = default;
    virtual void StartCapture() = 0;
    virtual void StopCapture() = 0;
    /// The size of the picture, and the part of the sensor's 640 x 480 it is taken from.
    virtual void SetResolution(u16 width, u16 height, u16 crop_x0, u16 crop_y0, u16 crop_x1, u16 crop_y1) = 0;
    virtual void SetFlip(int flip) = 0;
    virtual void SetEffect(int effect) = 0;
    virtual void SetFormat(int format) = 0;
    virtual void SetFrameRate(int rate) = 0;
    /// One picture, in the format set: 16 bits a pixel.
    virtual std::vector<u16> ReceiveFrame() = 0;
    virtual bool IsPreviewAvailable() = 0;
};

/// The amiibo reader as the player reaches it: "holding a figure to the reader" is picking an amiibo file in the
/// window's menu. The own nfc:u offers this while it exists.
class AmiiboSlot {
public:
    virtual ~AmiiboSlot() = default;
    /// The game is waiting for a tag / has one.
    virtual bool Searching() = 0;
    virtual bool Active() = 0;
    virtual bool Load(const std::string& path) = 0;
    virtual void Remove() = 0;
};
AmiiboSlot* OwnAmiiboSlot();

/// The controls under hid:USER: what the player presses, as their settings bind it.
class Input {
public:
    virtual ~Input() = default;
    struct Pad {
        /// The 3DS's buttons: bit 0 A, 1 B, 2 Select, 3 Start, 4 Right, 5 Left, 6 Up, 7 Down, 8 R, 9 L, 10 X, 11 Y.
        u32 buttons = 0;
        float circle_x = 0, circle_y = 0; ///< the Circle Pad, -1 .. 1 (up and right positive)
        bool touching = false;
        float touch_x = 0, touch_y = 0; ///< where on the bottom screen, 0 .. 1 from its top left
    };
    virtual Pad ReadPad() = 0;
    /// The motion sensors: acceleration in g, turning in degrees a second.
    virtual void ReadMotion(float* accel, float* gyro) = 0;
    /// The 3D slider and the volume slider, 0 .. 1.
    virtual float Slider3d() = 0;
    virtual float Volume() = 0;
    /// How much longer than it should the last frame took (the gyroscope's readings are stretched by it).
    virtual float TimeStretch() = 0;
};

/// The game's code modules: files of code (CRO) it maps into its memory and unloads again as it goes (the areas of
/// the town, the indoors, the shops). The library under ldr:ro links one into the rest of the code and takes it out
/// again; the service decides what happens when. Every call that can fail answers with a 3DS result (0: fine).
class Linker {
public:
    virtual ~Linker() = default;
    /// The module whose file is mapped at an address (root: the list every module hangs on, the main program's
    /// own "CRS").
    class Module {
    public:
        virtual ~Module() = default;
        virtual std::string Name() = 0;
        virtual void InitRoot() = 0;
        /// Offsets in the file become addresses / back.
        virtual u32 Rebase(u32 root, u32 size, u32 data_addr, u32 data_size, u32 bss_addr, u32 bss_size, bool is_root) = 0;
        virtual void Unrebase(bool is_root) = 0;
        virtual u32 VerifyHash(u32 size, u32 crr) = 0;
        /// Its references to the other modules are filled in, and theirs to it / taken out.
        virtual u32 Link(u32 root, bool link_on_load_fix) = 0;
        virtual u32 Unlink(u32 root) = 0;
        virtual u32 ClearRelocations() = 0;
        /// Into / out of the root's list.
        virtual void Register(u32 root, bool auto_link) = 0;
        virtual void Unregister(u32 root) = 0;
        /// Drops what linking needed and is not needed after (by level). -> the size that stays
        virtual u32 Fix(u32 level) = 0;
        virtual bool IsFixed() = 0;
        virtual u32 FixedSize() = 0;
        virtual u32 FileSize() = 0;
        virtual bool IsLoaded() = 0;
        virtual void ExecutablePages(u32* begin, u32* size) = 0;
    };
    virtual std::unique_ptr<Module> At(u32 addr) = 0;
    /// The game's memory at `source` also (and from then only) appears at `target` / back. perm: 1 read, 2 write,
    /// 4 execute.
    virtual u32 Map(u32 target, u32 source, u32 size, u32 perm) = 0;
    virtual u32 Unmap(u32 target, u32 source, u32 size, u32 perm) = 0;
    virtual u32 Protect(u32 addr, u32 size, u32 perm) = 0;
    /// Whether that range is ordinary memory of the game's (private, read / write).
    virtual bool IsPlainMemory(u32 addr, u32 size) = 0;
    /// Code there changed: whatever runs it must look again.
    virtual void CodeChanged(u32 addr, u32 size) = 0;
};

/// The system under the services.
class Host {
public:
    virtual ~Host() = default;

    /// The game's memory at one of its addresses (nullptr: nothing is mapped there). Valid to the end of its page;
    /// Block() for anything that may cross one.
    virtual u8* Mem(u32 addr) = 0;
    virtual void ReadBlock(u32 addr, void* out, u32 size) = 0;
    virtual void WriteBlock(u32 addr, const void* in, u32 size) = 0;

    virtual Obj NewEvent(Reset reset, const char* name) = 0;
    virtual Obj NewMutex(bool locked, const char* name) = 0;
    virtual Obj NewSemaphore(s32 initial, s32 max, const char* name) = 0;
    /// A block of memory the game can map (MapMemoryBlock): the service's own view of it comes back in *data.
    /// perm bits: 1 read, 2 write. fixed_addr: where the game must see it (0: wherever it maps it).
    virtual Obj NewShared(u32 size, u32 own_perm, u32 game_perm, u32 fixed_addr, const char* name, u8** data) = 0;
    /// A session served by `service` (a file, a directory: the game gets a handle to send it requests).
    virtual Obj NewSession(std::shared_ptr<Service> service, const char* name) = 0;

    /// A new session with the named service (what srv: hands out). nullptr: *result says why.
    virtual Obj Connect(const std::string& service, u32* result) = 0;

    /// A handle to the object in the game's table (what an answer carries).
    virtual Handle Give(const Obj& obj) = 0;
    /// The object behind a handle the game passed (nullptr: no such handle).
    virtual Obj Take(Handle handle) = 0;
    /// The service's view of a block of shared memory the game made and passed, and its size.
    virtual u8* SharedData(const Obj& shared, u32* size) = 0;

    virtual void Signal(const Obj& event) = 0;
    virtual void Clear(const Obj& event) = 0;
    /// Runs fn every time the event is signalled (by the game too: an event that is a message to the service).
    virtual void OnSignal(const Obj& event, std::function<void()> fn) = 0;

    /// The game's process ID (what the "calling process" descriptor of a request stands for).
    virtual u32 ProcessId() = 0;
    /// The game's title ID (0: not known).
    virtual u64 TitleId() = 0;
    /// Emulated time: CPU ticks since the start (268,111,856 a second).
    virtual u64 Ticks() = 0;
    /// Runs fn once, after ns nanoseconds of emulated time, on the emulation thread.
    virtual void After(s64 ns, std::function<void()> fn) = 0;
    /// ... after that many CPU ticks.
    virtual void AfterTicks(s64 ticks, std::function<void()> fn) = 0;
    /// The user's folder (ends with a separator): saves, extra data, system files live under it.
    virtual std::string UserDir() = 0;

    /// The game's files.
    virtual Storage& Files() = 0;
    /// The GPU.
    virtual Gfx& Graphics() = 0;
    /// The sound chip.
    virtual Audio& Sound() = 0;
    /// The controls.
    virtual Input& Controls() = 0;
    /// The module linker.
    virtual Linker& Modules() = 0;
    /// Camera number `index` (0 the outer right one, 1 the inner one, 2 the outer left one), as the player set it
    /// up; whether the player changed the cameras' settings since this was last asked.
    virtual std::unique_ptr<Camera> NewCamera(int index) = 0;
    virtual bool CamerasChanged() = 0;

    /// The system's page every program sees: the 3D light, where the 3D slider is (0 .. 1).
    virtual void SetLed3d(u8 state) = 0;
    virtual void SetSlider3d(float value) = 0;

    /// How much of the second CPU core the game's threads there may use, in percent (the game sets it): -> result
    virtual u32 SetAppCpuLimit(u32 percent) = 0;
    virtual u32 AppCpuLimit(u32* percent) = 0;
    /// Whether the console is a New 3DS (the game asks; it gets more memory and CPU there).
    virtual bool NewModel() = 0;
};

/// One request: the calling thread's command buffer, in the game's memory. A service reads the request from it and
/// writes its answer over it.
struct Request {
    Host& os;
    u32* cmd;          ///< 64 words: [0] the header, then the normal words, then the translated ones
    u32* statics;      ///< 32 words after it: the thread's receive buffers (descriptor, address) by number
    const void* session; ///< which connection this came over (services with per-connection state)

    u32 Command() const {
        return cmd[0] >> 16;
    }
    u32 NormalWords() const {
        return (cmd[0] >> 6) & 0x3f;
    }
    /// The header of an answer to this command: `normal` words follow it (the result first), then `translate`.
    void Answer(u32 normal, u32 translate, u32 result = 0) {
        cmd[0] = (cmd[0] & 0xffff0000u) | (normal << 6) | translate;
        cmd[1] = result;
    }
    /// The address and size the game set aside to receive static buffer `id` (0: none).
    u32 StaticAddr(u32 id, u32* size) const {
        if (size) {
            *size = statics[2 * id] >> 14;
        }
        return statics[2 * id + 1];
    }
};

/// Descriptors of the translated part of a command buffer.
constexpr u32 CopyHandles(u32 count) {
    return (count - 1) << 26;
}
constexpr u32 MoveHandles(u32 count) {
    return 0x10 | ((count - 1) << 26);
}
constexpr u32 StaticBuffer(u32 size, u32 id) {
    return 0x2 | (size << 14) | ((id & 0xf) << 10);
}
constexpr u32 MappedBuffer(u32 size, u32 perm) {
    return 0x8 | (size << 4) | (perm << 1);
}
constexpr u32 MappedSize(u32 descriptor) {
    return descriptor >> 4;
}
constexpr u32 StaticSize(u32 descriptor) {
    return descriptor >> 14;
}

/// Results the services answer with (the 3DS's own codes).
constexpr u32 kOk = 0;

class Service {
public:
    virtual ~Service() = default;
    /// Answers one request. Unknown commands: Unknown(r).
    virtual void Handle(Request& r) = 0;
    /// A connection opened / closed (services that keep something per connection).
    virtual void Connected(const void* session) {}
    virtual void Disconnected(const void* session) {}

protected:
    /// A command this service does not have (yet): logged once per command, answered "fine" with nothing more.
    void Unknown(Request& r, const char* service);
};

/// A named service of ours: its name as the game asks for it, how many connections it takes, how to make it.
struct Entry {
    const char* name;
    u32 max_sessions;
    std::function<std::shared_ptr<Service>(Host&)> make;
};
/// Every service written so far (os_services.cpp collects them).
const std::vector<Entry>& Services();

// The services, one maker each (os_*.cpp)
std::shared_ptr<Service> MakeNdm(Host& os);
std::shared_ptr<Service> MakePtm(Host& os);
std::shared_ptr<Service> MakeCecd(Host& os);
std::shared_ptr<Service> MakeFrd(Host& os);
std::shared_ptr<Service> MakeMic(Host& os);
std::shared_ptr<Service> MakeCfg(Host& os);
std::shared_ptr<Service> MakeFs(Host& os);
std::shared_ptr<Service> MakeApt(Host& os);
std::shared_ptr<Service> MakeGsp(Host& os);
std::shared_ptr<Service> MakeDsp(Host& os);
std::shared_ptr<Service> MakeHid(Host& os);
std::shared_ptr<Service> MakeSrv(Host& os);
std::shared_ptr<Service> MakeLdr(Host& os);
std::shared_ptr<Service> MakeBoss(Host& os);
std::shared_ptr<Service> MakeY2r(Host& os);
std::shared_ptr<Service> MakeCam(Host& os);
std::shared_ptr<Service> MakeNfc(Host& os);

} // namespace Os
