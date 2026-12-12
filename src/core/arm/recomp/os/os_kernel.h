// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The recomp's own kernel: the game's threads and who runs when, events, mutexes, semaphores, address arbiters,
   handles, requests to the services (os.h), and the system calls the game makes for all of it.

   It is written for this one game (a play session uses 27 system calls: os_census.h) and stands on three things it
   does not know the inside of:

     Machine   the CPU cores (the recompiled code's threads: run this one, save that one) and emulated time
     Space     the game's address space (what is mapped where), its thread storage, blocks of shared memory
     the libraries of os.h (files, graphics, sound, controls) and the module linker, handed on to the services

   Machine is the emulator's CPU cores and timer queue (os_parts.cpp); Ram and Space are the recomp's own
   (os_parts.cpp AloneRam, os_space.cpp). Every start runs on this kernel, with every service its own. */

#pragma once

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "core/arm/recomp/os/os.h"

namespace Os {

/// The registers of a thread that is not running.
struct Regs {
    u32 r[16]{};
    u32 cpsr = 0;
    u32 vfp[64]{};
    u32 fpscr = 0;
    u32 fpexc = 0;
};

/// The CPU cores and emulated time.
class Machine {
public:
    virtual ~Machine() = default;
    virtual u32 Cores() = 0;
    /// The core that runs now (or whose clock just fired).
    virtual u32 RunningCore() = 0;
    /// The running thread's registers, as its core has them now.
    virtual u32 Reg(int n) = 0;
    virtual void SetReg(int n, u32 value) = 0;
    /// A core's registers into / out of a thread (tls: the thread's local storage, how the CPU tells threads apart).
    virtual void Save(u32 core, Regs& regs) = 0;
    virtual void Load(u32 core, const Regs& regs, u32 tls) = 0;
    /// What a thread switch does to a CPU: an exclusive load before it no longer counts.
    virtual void ClearExclusive(u32 core) = 0;
    /// The running core stops as soon as it can, so the scheduler gets a look.
    virtual void Stop() = 0;
    /// The running core's clock: CPU ticks (268,111,856 a second).
    virtual u64 Ticks() = 0;
    /// The running thread used this much time (a system call's cost).
    virtual void AddTicks(u64 ticks) = 0;
    /// Runs fn once, that many ticks from now on the running core's clock / on core's clock. late: how many ticks
    /// after its time it runs.
    virtual void After(s64 ticks, std::function<void(s64 late)> fn) = 0;
    virtual void AfterOn(u32 core, s64 ticks, std::function<void(s64 late)> fn) = 0;

    /// The clock of whichever core is furthest; one core's clock.
    virtual u64 GlobalTicks() = 0;
    virtual u64 CoreTicks(u32 core) = 0;
    /// For the loop that drives the cores (OwnKernel::RunOnce): this core is the one that runs now; its clock
    /// catches up and what is due on it happens; how long it may run before something is due, and how long it
    /// is to run; it has nothing to run until then; it runs its thread; its thread stops as soon as it can.
    virtual void SetRunning(u32 core) = 0;
    virtual void Advance(u32 core) = 0;
    virtual s64 MaxSlice(u32 core) = 0;
    virtual void SetSlice(u32 core, s64 ticks) = 0;
    virtual void Idle(u32 core) = 0;
    virtual void Run(u32 core) = 0;
    virtual void StopCore(u32 core) = 0;
    /// The 3D light and slider in the system's page, when that page is not the recomp's own.
    virtual void SetLed3d(u8 state) = 0;
    virtual void SetSlider3d(float value) = 0;

    /// The game's first thread, as the loader set it up.
    struct First {
        u32 id = 1, core = 0, priority = 0x30, tls = 0;
        Regs regs;
    };
    virtual First MainThread() = 0;
    virtual std::string UserDir() = 0;
    virtual bool NewModel() = 0;
};

/// The game's address space.
class Space {
public:
    virtual ~Space() = default;
    virtual u8* Mem(u32 addr) = 0;
    virtual void ReadBlock(u32 addr, void* out, u32 size) = 0;
    virtual void WriteBlock(u32 addr, const void* in, u32 size) = 0;
    virtual bool Valid(u32 addr) = 0;

    /// The system call ControlMemory as a whole (heap and linear memory: commit, free, map, protect). -> result
    virtual u32 Control(u32* out_addr, u32 addr0, u32 addr1, u32 size, u32 operation, u32 permissions) = 0;
    struct Area {
        u32 base = 0, size = 0, permission = 0, state = 0;
    };
    virtual u32 Query(u32 addr, Area* area) = 0;

    /// A thread's local storage (0x200 bytes, zeroed): 0 when there is no room.
    virtual u32 NewTls() = 0;
    virtual void FreeTls(u32 addr) = 0;

    /// A block of shared memory. of_game: made by the game out of its own memory at addr (or anywhere: 0), else by a
    /// service. *data: the maker's own view of it. -> the block (nullptr: *result says why)
    virtual Obj NewBlock(bool of_game, u32 size, u32 permission, u32 other_permission, u32 addr, const char* name, u8** data,
                         u32* result) = 0;
    virtual u32 MapBlock(const Obj& block, u32 addr, u32 permission, u32 other_permission) = 0;
    virtual u32 UnmapBlock(const Obj& block, u32 addr) = 0;
    virtual u8* BlockData(const Obj& block, u32* size) = 0;

    /// For the module loader: the memory at source also (and from then only) appears at target, as code / back;
    /// permissions of a stretch (1 read, 2 write, 4 execute); whether a stretch is plain memory of the game's
    /// (private, read / write).
    virtual u32 Alias(u32 target, u32 source, u32 size, u32 perm) = 0;
    virtual u32 Unalias(u32 target, u32 source, u32 size, u32 perm) = 0;
    virtual u32 Protect(u32 addr, u32 size, u32 perm) = 0;
    virtual bool IsPlain(u32 addr, u32 size) = 0;

    /// Numbers the game asks the kernel for: about its process (GetProcessInfo), and what it may use / uses of a
    /// resource (0 priority, 1 memory, ..., 9 CPU time on the second core).
    virtual u32 ProcessInfo(u32 type, s64* out) = 0;
    virtual s64 Limit(u32 resource) = 0;
    virtual s64 LimitUsed(u32 resource) = 0;
    virtual u32 ProcessId() = 0;
};

/// The game as its file describes it (os_loader.cpp): where its code goes and what it asks of the system.
struct Program {
    struct Segment {
        u32 addr = 0, size = 0; ///< whole pages
    };
    std::string name;
    u64 program_id = 0;
    Segment text, rodata, data; ///< data: with the zeroed part after it
    std::vector<u8> image;      ///< their bytes, one segment after the other
    u32 entry = 0, stack_size = 0;
    u32 priority = 0x30, core = 0; ///< the first thread's
    u32 system_mode = 0, new_model_mode = 0;
    u32 kernel_version = 0;
    u32 region = 0; ///< where its memory comes from: 0 the application's, 1 the system's, 2 the base
    bool shared_device_memory = false;
    u32 cpu_limit = 0, cpu_share = 0; ///< of the second core, in percent: the most it may ask for, what it has
    /// Memory that is not RAM to show at addresses of the game's: video memory, the sound chip's.
    struct Mapping {
        u32 addr = 0, size = 0;
        bool read_only = false, flag = false;
    };
    std::vector<Mapping> mappings;
};
/// Reads the game out of its file. nullopt: *why says what about the file is not handled.
std::optional<Program> LoadProgram(const std::string& rom_path, std::string* why);

/// The console's memory under the recomp's own address space (os_space.cpp): the RAM, the regions it is handed out
/// from, the page table that says which address of the game's is which piece of it, and what the loader put where
/// before the kernel took over.
class Ram {
public:
    virtual ~Ram() = default;
    /// The game's memory by address, as the CPU sees it.
    virtual u8* Mem(u32 addr) = 0;
    virtual void ReadBlock(u32 addr, void* out, u32 size) = 0;
    virtual void WriteBlock(u32 addr, const void* in, u32 size) = 0;
    virtual bool Valid(u32 addr) = 0;

    /// The RAM by offset from its start; whether host memory is a piece of it (and where).
    virtual u8* At(u32 offset) = 0;
    virtual bool Holds(const u8* host, u32* offset) = 0;

    /// The regions the RAM is handed out from: 0 the application's, 1 the system's, 2 the base (the kernel's own
    /// and the services'). Taken from the top in as many pieces as it takes, lowest first (empty: not enough);
    /// from the bottom in one piece; at a given place; given back.
    struct Piece {
        u32 offset, size;
    };
    virtual void Region(u32 region, u32* base, u32* size) = 0;
    virtual std::vector<Piece> TakeHigh(u32 region, u32 size) = 0;
    virtual bool TakeLow(u32 region, u32 size, u32* offset) = 0;
    virtual bool TakeAt(u32 region, u32 offset, u32 size) = 0;
    virtual void Give(u32 region, u32 offset, u32 size) = 0;

    /// The page table: the RAM at offset shows at the game's address / nothing does.
    virtual void Map(u32 addr, u32 size, u32 offset) = 0;
    virtual void Unmap(u32 addr, u32 size) = 0;

    /// What the loader left.
    struct Area {
        u32 base, size, permission, state;
        u8* host;
    };
    struct Start {
        std::vector<Area> areas;      ///< everything mapped: the code, the stack, the system's pages, video memory
        u32 region = 0;               ///< where the game's memory comes from
        u32 linear_area = 0x14000000; ///< the address the start of the RAM has as linear memory
        bool shared_device_memory = false;
        s64 memory_used = 0;
        std::vector<u8> tls_pages;    ///< per page of thread storage, which of its eight places are taken (bits)
        std::array<s64, 10> limits{}, used{}; ///< by resource: what the game may use, and uses at the start
        u32 process_id = 0;
        bool new_model = false; ///< the console is a New 3DS
        bool loaded = true;     ///< a loader ran before the recomp's own (false: nothing to adopt or compare with)
    };
    virtual Start Loaded() = 0;

    /// For a start from the recomp's own loader: what the emulator's loader mapped and took of the RAM goes back;
    /// the system's two pages (its settings, the clock and such) show at their addresses; memory that is not RAM
    /// (by its physical address: video memory, the sound chip's) shows at an address. -> the memory behind each
    virtual void Reset() = 0;
    virtual void MapSystemPages(u8** config, u8** shared) = 0;
    /// Memory of the program's own (not RAM) shows at an address: the recomp's own system pages.
    virtual void MapHost(u32 addr, u32 size, u8* host) = 0;
    virtual u8* MapPhysical(u32 addr, u32 size, u32 physical) = 0;
};

/// The two pages the kernel shows every program (os_pages.cpp): what the system is, and what changes (the clock,
/// the 3D slider and light).
/// Where the game's program (its NCCH header) starts in its file: a card image (.3ds, .cci), the program by itself
/// (.cxi) or an installable file (.cia), decrypted. False, with *why for the player, for anything else.
bool ProgramOffset(const std::string& rom_path, u64* at, std::string* why = nullptr);
/// A game file's title ID alone (0: not a card image the recomp's own loader reads).
u64 ProgramIdOf(const std::string& rom_path);
/// A game file's icon and titles (its ExeFS "icon" file, an SMDH; empty: none, or not a file the loader reads).
std::vector<u8> IconOf(const std::string& rom_path);
/// The console's memory mode for a program, as a 3DS's system picks it when it starts one (0 a 3DS's usual; 2 to
/// 5 what an old game's file asks for; 6 a New 3DS's usual, 7 its larger one).
u32 MemoryMode(const Program& program, bool new_model);

/// Which RAM is handed out, by region (os_regions.cpp): what Ram's Region / TakeHigh / TakeLow / TakeAt / Give
/// answer when the RAM's bookkeeping is the recomp's own. The sizes of the three regions go by the console's
/// memory mode (0 a 3DS's usual, 6 a New 3DS's).
class Regions {
public:
    explicit Regions(u32 memory_mode);
    ~Regions();
    void Region(u32 region, u32* base, u32* size);
    std::vector<Ram::Piece> TakeHigh(u32 region, u32 size);
    bool TakeLow(u32 region, u32 size, u32* offset);
    bool TakeAt(u32 region, u32 offset, u32 size);
    void Give(u32 region, u32 offset, u32 size);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

class SystemPages {
public:
    virtual ~SystemPages() = default;
    virtual u8* Config() = 0; ///< 0x1000 bytes each
    virtual u8* Shared() = 0;
    virtual void SetLed3d(u8 state) = 0;
    virtual void SetSlider3d(float value) = 0;
};
struct PagesConfig {
    bool fixed_clock = false; ///< the clock starts at fixed_time (seconds since 1970), not at the PC's time
    s64 fixed_time = 0, clock_offset = 0;
    u32 memory_mode = 0, app_memory = 0, system_memory = 0, base_memory = 0; ///< how the RAM is split
    float slider_3d = 0;
    std::string mac_file; ///< the console's wireless address, as text
};
std::unique_ptr<SystemPages> MakePages(Machine& machine, const PagesConfig& config);

/// program: the game from the recomp's own loader (nullptr: the address space starts from what the emulator's
/// loader mapped). pages: the recomp's own system pages (nullptr: the emulator's).
std::unique_ptr<Space> MakeSpace(Ram& ram, const Program* program, SystemPages* pages);

/// Everything the kernel is made of.
struct Parts {
    Machine& machine;
    Space& space;
    Storage& files;
    Gfx& graphics;
    Audio& sound;
    Input& controls;
    Linker& modules;
    /// The cameras: number `index` as the player set it up; whether those settings changed since last asked.
    std::function<std::unique_ptr<Camera>(int index)> new_camera;
    std::function<bool()> cameras_changed;
    /// The game's title ID.
    u64 title_id = 0;
    /// The game from the recomp's own loader: the kernel makes its first thread itself (nullptr: the machine's).
    const Program* program = nullptr;
    /// The recomp's own system pages (nullptr: the machine's).
    SystemPages* pages = nullptr;
    /// A service the kernel has none of by that name, from somewhere else (nullptr: there is none there either).
    std::function<std::shared_ptr<Service>(Host& os, const std::string& name)> borrow;
};

class OwnKernel {
public:
    virtual ~OwnKernel() = default;
    /// The services' side of it.
    virtual Host& AsHost() = 0;
    /// A service the game can ask for by name.
    virtual void AddService(const Entry& entry) = 0;
    /// From the run loop: picks the thread `core` runs next and puts it on the CPU.
    virtual void Reschedule(u32 core) = 0;
    /// Whether `core` has a thread to run (else it idles to its next timed event).
    virtual bool HasThread(u32 core) = 0;
    /// From the CPU: the running thread makes system call `number`.
    virtual void Svc(u32 number) = 0;
    /// One turn of the loop that drives the cores: every core runs its thread for a slice of time, the clocks are
    /// kept together, what is due happens.
    virtual void RunOnce() = 0;
};

std::unique_ptr<OwnKernel> MakeKernel(const Parts& parts);

} // namespace Os
