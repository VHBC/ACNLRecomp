// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include <algorithm>
#include <array>
#include <cfenv>
#include <chrono>
#include <cstdio>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <cstdlib>
#include <cstring>
#include "common/file_util.h"
#include "common/logging/log.h"
#include "core/arm/recomp/arm_recomp.h"
#include "core/arm/recomp/native/native.h"
#include "core/arm/recomp/native/port.h"
#include "core/arm/recomp/os/os_parts.h"
#include "core/arm/recomp/recomp_events.h"
#include "core/arm/recomp/recomp_fiber.h"
#include "core/arm/recomp/recomp_sampler.h"
#include "core/core.h"
#include "core/arm/recomp/os/os_clock.h"
#include "core/arm/recomp/os/os_mem.h"

extern "C" {
typedef void (*RecompFn)(Ctx*);
struct RecompEntry {
    u32 addr;      // guest entry
    u32 sum;       // of the instructions it was made from
    u32 run_first; // its runs of consecutive instructions in recomp_runs
    u32 run_count;
    RecompFn fn;
};
struct RecompRun {
    u32 start;
    u32 words;
};
// Generated (recomp_table.c), or recomp_stub.c when the game's code is not compiled in; in the program as it is
// handed out (ACNL_GAME_DLL), the tables of the library the player's computer built (recomp_game_host.h).
#ifndef ACNL_GAME_DLL
extern const RecompEntry recomp_entries[];
#endif
#ifndef ACNL_GAME_DLL
extern const u32 recomp_entry_count;
#endif
#ifndef ACNL_GAME_DLL
extern const RecompRun recomp_runs[];
#endif
#ifndef ACNL_GAME_DLL
extern u8* const recomp_okp[]; // per entry, its flag (ok_XXXXXXXX): its instructions still match the loaded code
#endif
// The game's code modules (CROs): their functions are table entries first..first+count-1, translated for code at
// vbase; recomp_mod_base[k] is where the loader put module k's code (set by RecompCroLoaded).
struct RecompModule {
    const char* name;
    u32 vbase, code_offset, code_size, first, count;
};
#ifndef ACNL_GAME_DLL
extern const RecompModule recomp_modules[];
#endif
#ifndef ACNL_GAME_DLL
extern const u32 recomp_module_count;
#endif
#ifndef ACNL_GAME_DLL
extern const u32 recomp_mod_debug_flag[2];
#endif
#ifndef ACNL_GAME_DLL
extern u32 recomp_mod_base[];
#endif
// recomp/patches.txt: the plain patches the code was recompiled with, put into the loaded game too
struct RecompPatch {
    u32 addr, size;
    const u8 *stock, *data;
};
#ifndef ACNL_GAME_DLL
extern const RecompPatch recomp_patches[];
#endif
#ifndef ACNL_GAME_DLL
extern const u32 recomp_patch_count;
#endif
}
#ifdef ACNL_GAME_DLL
#include "core/arm/recomp/recomp_game_host.h"
#define recomp_entries (static_cast<const RecompEntry*>(recomp_game.entries))
#define recomp_entry_count (*recomp_game.entry_count)
#define recomp_runs (static_cast<const RecompRun*>(recomp_game.runs))
#define recomp_okp (recomp_game.okp)
#define recomp_modules (static_cast<const RecompModule*>(recomp_game.modules))
#define recomp_module_count (*recomp_game.module_count)
#define recomp_mod_debug_flag (recomp_game.mod_debug_flag)
#define recomp_mod_base (recomp_game.mod_base)
#define recomp_patches (static_cast<const RecompPatch*>(recomp_game.patches))
#define recomp_patch_count (*recomp_game.patch_count)
#endif

namespace Core {

namespace {
constexpr u32 RETURN_TRAP = 0xFFFF0000; // lr for calls into the JIT: code there stops it (ARM_Dynarmic::SetReturnTrap)
constexpr u32 SVC_EXIT_THREAD = 0x09;

/// The last events of all guest threads, dumped to the log when the JIT stops somewhere that is not code
/// (ACNL_RECOMP_TRACE=1). kind: 'R' a request (a = its number, b = arg0), 'J' a JIT run (a = how it ended:
/// 0 trap, 1 stopped, 2 handoff, b = where it started).
struct TraceEvent {
    char kind;
    u32 tls, a, b, depth, sp, lr, pc;
};
std::array<TraceEvent, 4096> trace_ring{};
std::size_t trace_next = 0;
const bool trace_on = std::getenv("ACNL_RECOMP_TRACE") != nullptr;

void TraceAdd(char kind, u32 tls, u32 a, u32 b, u32 depth, const Ctx& c) {
    if (trace_on) {
        trace_ring[trace_next++ % trace_ring.size()] = {kind, tls, a, b, depth, c.r[13], c.r[14], c.r[15]};
    }
}

void TraceDump(const char* why, std::size_t last = 512) {
    if (!trace_on) {
        return;
    }
    const std::size_t n = std::min({trace_next, trace_ring.size(), last});
    LOG_CRITICAL(Core_ARM11, "recomp: {}; the last {} events:", why, n);
    for (std::size_t i = trace_next - n; i < trace_next; i++) {
        const TraceEvent& e = trace_ring[i % trace_ring.size()];
        LOG_CRITICAL(Core_ARM11, "  {} {:08x} {} {:08x} d{} sp {:08x} lr {:08x} pc {:08x}", e.kind, e.tls, e.a, e.b,
                     e.depth, e.sp, e.lr, e.pc);
    }
}

// What runs at each word of the code the recompiled functions cover, null where nothing (or nothing that matches the
// loaded code): every call by register asks, so this is one load, not a search. Built by BuildLookup.
std::vector<RecompFn> lookup_table;
u32 lookup_base = 0;
// Thumb functions (their table address has bit 0 set): by that odd address
std::unordered_map<u32, RecompFn> lookup_thumb;

/// Entries of the main program and the mod (the modules' come after them in the table).
u32 MainCount() {
    return recomp_module_count && recomp_modules[0].count ? recomp_modules[0].first : recomp_entry_count;
}

/// A loaded module: its functions by offset into its code.
struct LoadedModule {
    u32 k = 0, base = 0, size = 0;
    std::vector<RecompFn> arm;                 // by offset / 4
    std::unordered_map<u32, RecompFn> thumb;   // by offset | 1
};
std::vector<LoadedModule> loaded_modules;

/// What is not native yet (always on): every address the JIT was asked to run since the game started, with how often,
/// and the recompiled functions left unused because the loaded code differs from what they were made from. Written
/// to <user>/log/jit_calls.txt while the game runs (every 10 emulated seconds when something is new) and when it
/// stops. recomp/gen_all.py takes addresses from such a file (recomp/jit_seen.txt) as function entries, so a play
/// session shows what to add. Module code is named by module and offset into its code: modules load anywhere.
struct JitCensus {
    std::unordered_map<u64, u64> calls;    // main program: the address (bit 0: Thumb); a module: (k + 1) << 32 | offset
    std::unordered_map<u64, u8> unmatched; // the same keys: entries whose loaded code differs
    std::unordered_map<u32, u64> retry_at; // a late entry that did not match on a call: when to check it again
    bool dirty = false;
    u64 next_write = 0;

    static u64 Key(u32 addr) {
        for (const LoadedModule& l : loaded_modules) {
            if ((addr & ~1u) >= l.base && (addr & ~1u) < l.base + l.size) {
                return (static_cast<u64>(l.k + 1) << 32) | (addr - l.base);
            }
        }
        return addr;
    }
    static std::string Name(u64 key) {
        const u32 k = static_cast<u32>(key >> 32);
        return fmt::format("{} {:08x}", k ? recomp_modules[k - 1].name : "main", static_cast<u32>(key));
    }
    void Called(u32 addr) {
        if (calls[Key(addr)]++ == 0) {
            dirty = true;
        }
    }
    void Clear() {
        calls.clear();
        unmatched.clear();
        retry_at.clear();
        dirty = false;
        next_write = 0;
    }
    void Write() {
        dirty = false;
        std::vector<std::pair<u64, u64>> v(calls.begin(), calls.end());
        std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        std::string s = "# Code the JIT ran instead of recompiled code since this game start: where, how many calls\n";
        for (const auto& [key, n] : v) {
            s += fmt::format("{} {}\n", Name(key), n);
        }
        s += "# Recompiled functions not used: the loaded code differs from what they were made from\n";
        std::vector<u64> u;
        for (const auto& [key, one] : unmatched) {
            u.push_back(key);
        }
        std::sort(u.begin(), u.end());
        for (const u64 key : u) {
            s += fmt::format("unmatched {}\n", Name(key));
        }
        FileUtil::WriteStringToFile(true, FileUtil::GetUserPath(FileUtil::UserPath::LogDir) + "jit_calls.txt", s);
    }
};
JitCensus jit_census;

void BuildLookup() {
    lookup_table.clear();
    lookup_thumb.clear();
    const u32 main_count = MainCount();
    if (main_count == 0) {
        return;
    }
    lookup_base = recomp_entries[0].addr & ~3u;
    const u32 last = recomp_entries[main_count - 1].addr;
    lookup_table.assign(((last - lookup_base) >> 2) + 1, nullptr);
    for (u32 i = 0; i < main_count; i++) {
        if (!*recomp_okp[i]) {
            continue;
        }
        const u32 a = recomp_entries[i].addr;
        if (a & 1) {
            lookup_thumb[a] = recomp_entries[i].fn;
        } else {
            lookup_table[(a - lookup_base) >> 2] = recomp_entries[i].fn;
        }
    }
}

/// The recompiled function at addr (bit 0: Thumb), or null.
RecompFn Lookup(u32 addr) {
    if (addr & 1) {
        const auto it = lookup_thumb.find(addr);
        if (it != lookup_thumb.end()) {
            return it->second;
        }
    } else {
        const u32 k = (addr - lookup_base) >> 2;
        if (!(addr & 3) && k < lookup_table.size() && lookup_table[k]) {
            return lookup_table[k];
        }
    }
    for (const LoadedModule& m : loaded_modules) {
        const u32 off = addr - m.base;
        if (off >= m.size) {
            continue;
        }
        if (addr & 1) {
            const auto it = m.thumb.find(off);
            return it != m.thumb.end() ? it->second : nullptr;
        }
        return !(off & 3) ? m.arm[off >> 2] : nullptr;
    }
    return nullptr;
}

void ToThreadContext(const Ctx& c, u32 fpexc, ARM_Interface::ThreadContext& tc) {
    for (int i = 0; i < 16; i++) {
        tc.cpu_registers[i] = c.r[i];
    }
    tc.cpsr = cpsr_get(const_cast<Ctx*>(&c));
    tc.fpu_registers.fill(0);
    for (int i = 0; i < 32; i++) {
        tc.fpu_registers[i] = c.s.u[i];
    }
    tc.fpscr = c.fpscr;
    tc.fpexc = fpexc;
}

void FromThreadContext(Ctx& c, u32& fpexc, const ARM_Interface::ThreadContext& tc) {
    for (int i = 0; i < 16; i++) {
        c.r[i] = tc.cpu_registers[i];
    }
    cpsr_set_flags(&c, tc.cpsr, 1);
    for (int i = 0; i < 32; i++) {
        c.s.u[i] = tc.fpu_registers[i];
    }
    c.fpscr = tc.fpscr;
    fpexc = tc.fpexc;
}
} // namespace

/// Where the host time goes (ACNL_RECOMP_PROFILE=1): a summary in the log every 2 s. Only one of the emulator
/// thread and the guest threads runs at a time (they hand over through a mutex), so plain counters are enough.
const bool recomp_prof_on = std::getenv("ACNL_RECOMP_PROFILE") != nullptr;
struct RecompProfile {
    using Clock = std::chrono::steady_clock;
    Clock::time_point window = Clock::now();
    u64 run_ns = 0, resume_ns = 0, native_ns = 0, jit_ns = 0, svc_ns = 0;
    u64 resumes = 0, jit_runs = 0;
    std::array<u64, 9> requests{};
    std::unordered_map<u32, u64> calls, handoffs, svcs, svc_us, slow_pages;
    u64 slow_ns = 0, slow_count = 0;

    static u64 Ns(Clock::time_point a, Clock::time_point b) {
        return static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count());
    }
    static std::string Top(const std::unordered_map<u32, u64>& m, std::size_t n) {
        std::vector<std::pair<u64, u32>> v;
        v.reserve(m.size());
        for (const auto& [k, c] : m) {
            v.emplace_back(c, k);
        }
        std::partial_sort(v.begin(), v.begin() + std::min(n, v.size()), v.end(), std::greater<>());
        std::string s;
        for (std::size_t i = 0; i < std::min(n, v.size()); i++) {
            s += fmt::format(" {:08x}x{}", v[i].second, v[i].first);
        }
        return s;
    }
    void MaybeReport() {
        const auto now = Clock::now();
        const u64 wall = Ns(window, now);
        if (wall < 2'000'000'000ull) {
            return;
        }
        const double ms = 1e-6, per_s = 1e9 / static_cast<double>(wall);
        LOG_ERROR(Core_ARM11,
                  "recomp profile (per s): CPU {:.0f} ms = native {:.0f} + handshakes {:.0f} ({} resumes, {:.1f} us "
                  "each) + JIT {:.0f} ({} runs) + svc {:.0f} + other {:.0f}",
                  run_ns * ms * per_s, native_ns * ms * per_s, (resume_ns - native_ns) * ms * per_s,
                  static_cast<u64>(resumes * per_s), resumes ? (resume_ns - native_ns) / 1000.0 / resumes : 0.0,
                  jit_ns * ms * per_s, static_cast<u64>(jit_runs * per_s), svc_ns * ms * per_s,
                  (run_ns - resume_ns - jit_ns - svc_ns) * ms * per_s);
        LOG_ERROR(Core_ARM11,
                  "recomp profile (per s): requests yield {} svc {} call {} read {} write {} unimpl {} returned {}",
                  static_cast<u64>(requests[1] * per_s), static_cast<u64>(requests[2] * per_s),
                  static_cast<u64>(requests[3] * per_s), static_cast<u64>(requests[4] * per_s),
                  static_cast<u64>(requests[5] * per_s), static_cast<u64>(requests[6] * per_s),
                  static_cast<u64>(requests[8] * per_s));
        LOG_ERROR(Core_ARM11, "recomp profile: top JIT calls{}", Top(calls, 12));
        LOG_ERROR(Core_ARM11, "recomp profile: top handoffs{}", Top(handoffs, 12));
        LOG_ERROR(Core_ARM11, "recomp profile: top svcs{}", Top(svcs, 8));
        LOG_ERROR(Core_ARM11, "recomp profile: svc time (us){}", Top(svc_us, 8));
        LOG_ERROR(Core_ARM11, "recomp profile (per s): slow memory {} accesses, {:.0f} ms; top pages{}", static_cast<u64>(slow_count * per_s), slow_ns * ms * per_s, Top(slow_pages, 10));
        *this = RecompProfile{};
        window = now;
    }
};
RecompProfile recomp_prof;

ARM_Recomp* recomp_instance = nullptr; // for the module loader's events (RecompCroLoaded)

void RecompSetSoundVolume(int kind, int percent) {
    if (kind >= 0 && kind < Native::SOUND_KINDS) {
        Native::sound_volume[kind] = percent;
        Native::sound_version++;
    }
}

int RecompSoundVolume(int kind) {
    return kind >= 0 && kind < Native::SOUND_KINDS ? Native::sound_volume[kind].load() : 100;
}

void RecompSetMusicVolume(int v) {
    Native::music_wanted = v;
}

int RecompMusicVolume() {
    return Native::music_now;
}

void RecompSetTextSpeed(int percent) {
    Native::text_speed = percent;
}

int RecompTextSpeed() {
    return Native::text_speed;
}

void RecompSetInterpolate(bool on) {
    Native::SetInterpolate(on);
}

bool RecompModDebugFlag(u32* offset, u32* file_size) {
    *offset = recomp_mod_debug_flag[0];
    *file_size = recomp_mod_debug_flag[1];
    return *file_size != 0;
}

void RecompSetModDebug(bool on) {
    Native::Port::mod_debug = on ? 1 : 0;
}

void RecompTimeMark(u64 ticks) {
    static u64 next = 10ull * 268'111'856ull;
    if (ticks >= next) {
        LOG_ERROR(Core_ARM11, "recomp: emulated {} s", next / 268'111'856ull);
        next += 10ull * 268'111'856ull;
    }
    // A test (ACNL_TEST_STOP_AFTER = emulated seconds): the game is closed the way the window's "stop" closes it
    static const u64 stop_at = [] {
        const char* const e = std::getenv("ACNL_TEST_STOP_AFTER");
        return e ? std::strtoull(e, nullptr, 10) * 268'111'856ull : 0;
    }();
    static bool stopped = false;
    static const u64 first = ticks; // (the clock starts anywhere in its first 16 s: counted from the first look at it)
    if (stop_at && ticks - first >= stop_at && !stopped) {
        stopped = true;
        LOG_INFO(Core_ARM11, "recomp: test: closing the game after {} emulated s", stop_at / 268'111'856ull);
        Core::System::GetInstance().RequestShutdown();
    }
}

void RecompCroLoaded(const std::string& name, u32 cro_address) {
    if (recomp_instance) {
        recomp_instance->ModuleLoaded(name, cro_address);
    }
}

void RecompCroUnloaded(const std::string& name) {
    if (recomp_instance) {
        recomp_instance->ModuleUnloaded(name);
    }
}

/// For Core::LogException: the events that led to a guest exception (once).
void RecompTraceDumpNow(const char* why) {
    static bool dumped = false;
    if (!dumped) {
        dumped = true;
        TraceDump(why, 2000);
    }
}

ARM_Recomp::ARM_Recomp(Core::System& system_, Os::Mem& memory_, u32 core_id,
                       std::shared_ptr<::Os::Clock::Timer> timer_)
    : ARM_Interface(core_id, timer_), system(system_), memory(memory_), jit(std::make_unique<JitCore>()),
      idle(std::make_unique<GuestThread>()) {
    idle->owner = this;
    current = idle.get();
    jit->SetReturnTrap(RETURN_TRAP);
    SetPageTable(memory.GetCurrentPageTable());
    if (core_id == 0) {
        recomp_instance = this;
    }
}

ARM_Recomp::~ARM_Recomp() {
    if (recomp_instance == this) {
        recomp_instance = nullptr;
        if (!jit_census.calls.empty() || !jit_census.unmatched.empty()) {
            jit_census.Write();
        }
    }
    for (auto& [tls, g] : threads) {
        EndThread(*g);
    }
}


/// Free a guest thread's fiber. Its stack is dropped as it is: recompiled frames own nothing that needs unwinding.
void ARM_Recomp::EndThread(GuestThread& g) {
    if (g.fiber) {
        RecompFiber::Destroy(g.fiber);
        g.fiber = nullptr;
    }
}

// ---- which code is ours ----

namespace {
/// Do entry i's instructions (and literals) in guest memory still sum to what it was recompiled from?
bool EntryMatches(const std::array<u8*, Os::RAM_PAGES>& pointers, u32 i, u32 delta = 0) {
    const RecompEntry& e = recomp_entries[i];
    u32 sum = 0x811C9DC5;
    for (u32 r = 0; r < e.run_count; r++) {
        const RecompRun& run = recomp_runs[e.run_first + r];
        for (u32 k = 0; k < run.words; k++) {
            const u32 a = run.start + 4 * k + delta; // delta: a module's load address minus its placeholder base
            const u8* p = pointers[a >> Os::RAM_PAGE_BITS];
            if (!p) {
                return false;
            }
            u32 w;
            std::memcpy(&w, p + (a & Os::RAM_PAGE_MASK), 4);
            sum = (sum ^ w) * 0x01000193;
        }
    }
    return sum == e.sum;
}

// Entries that did not match at the start: code the game loads itself later (the mod's C code, copied into memory
// during startup) matches then. Rechecked every emulated second for the first two minutes (ReverifyLate).
std::vector<u32> unverified;
bool mismatch_told = false; // this start's "not the game this program was made from" was shown (Run)
std::vector<u8> blocked; // turned off on purpose (ACNL_RECOMP_ONLY / _OFF): never enabled later
u64 next_reverify = 0;
} // namespace

void ARM_Recomp::VerifyImage() {
    // The other cores' instances (2026-11-21: every core runs the recompiled game, not only the first) share what
    // the first one checked: the tables, the patches and the native mods are the process's, done once a game start.
    if (recomp_instance && recomp_instance != this) {
        if (!recomp_instance->verified) {
            recomp_instance->VerifyImage();
        }
        verified = true;
        enabled = recomp_instance->enabled;
        return;
    }
    verified = true;
    if (!page_table || recomp_entry_count == 0) {
        LOG_INFO(Core_ARM11, "recomp: no recompiled code in this build, the JIT runs everything");
        return;
    }
    auto& pointers = page_table->GetPointerArray();
    u32 ok = 0;
    // A new start (the process may have run the game before: Android, the PC launcher's Play after Back): an earlier
    // start's modules are gone (they stayed listed at their old addresses and took the calls meant for the new ones:
    // a crash on the second start), and its late checks are over.
    loaded_modules.clear();
    jit_census.Clear();
    next_reverify = 0;
    mismatch_told = false;
    unverified.clear();
    blocked.assign(recomp_entry_count, 0);
    // The plain patches (recomp/patches.txt, once the mod's code.ips): the code was recompiled with them, so the game
    // gets them too before anything runs, each only over the stock bytes it was made for.
    {
        u32 put = 0, already = 0, other = 0;
        for (u32 k = 0; k < recomp_patch_count; k++) {
            const RecompPatch& p = recomp_patches[k];
            u8* const at = pointers[p.addr >> Os::RAM_PAGE_BITS];
            u8* const end = pointers[(p.addr + p.size - 1) >> Os::RAM_PAGE_BITS];
            if (!at || !end || end != at + (((p.addr + p.size - 1) & ~Os::RAM_PAGE_MASK) -
                                            (p.addr & ~Os::RAM_PAGE_MASK))) {
                other++;
                continue;
            }
            u8* const mem = at + (p.addr & Os::RAM_PAGE_MASK);
            if (std::memcmp(mem, p.data, p.size) == 0) {
                already++;
            } else if (std::memcmp(mem, p.stock, p.size) == 0) {
                std::memcpy(mem, p.data, p.size);
                put++;
            } else {
                other++;
                LOG_ERROR(Core_ARM11, "recomp: patch at {:08x} left out: not the stock bytes there", p.addr);
            }
        }
        if (recomp_patch_count) {
            LOG_INFO(Core_ARM11, "recomp: {} of {} plain patches put in ({} there already, {} left out)", put,
                     recomp_patch_count, already, other);
        }
    }
    const u32 main_count = MainCount(); // the modules' are checked when they are loaded (ModuleLoaded)
    for (u32 i = 0; i < main_count; i++) {
        *recomp_okp[i] = EntryMatches(pointers, i);
        ok += *recomp_okp[i];
        if (!*recomp_okp[i]) {
            unverified.push_back(i);
        }
    }
    for (u32 i = main_count; i < recomp_entry_count; i++) {
        *recomp_okp[i] = 0;
    }
    enabled = ok * 2 > main_count;
    // Bisection (tools/bisect.py): ACNL_RECOMP_ONLY=lo-hi keeps only the functions at those table positions; the
    // JIT runs the rest.
    if (const char* only = std::getenv("ACNL_RECOMP_ONLY"); enabled && only) {
        unsigned lo = 0, hi = 0;
        if (std::sscanf(only, "%u-%u", &lo, &hi) == 2) {
            u32 kept = 0;
            for (u32 i = 0; i < recomp_entry_count; i++) {
                if (i < lo || i >= hi) {
                    *recomp_okp[i] = 0;
                    blocked[i] = 1;
                }
                kept += *recomp_okp[i];
            }
            LOG_INFO(Core_ARM11, "recomp: ACNL_RECOMP_ONLY={}: {} functions kept", only, kept);
        }
    }
    // ACNL_RECOMP_OFF=i,j,a-b: these table positions run on the JIT (a-b: a up to b, not b). (Ranges added
    // 2026-11-19: since the mod is native only, ACNL_RECOMP_ONLY ranges that leave out the mod's own entries make
    // the JIT jump to their keys, where there is no code; tools/music_bisect.py turns game code off around them.)
    if (const char* off = std::getenv("ACNL_RECOMP_OFF"); enabled && off) {
        u32 turned = 0;
        for (const char* p = off; *p;) {
            char* end = nullptr;
            const unsigned long i = std::strtoul(p, &end, 10);
            if (end == p) {
                break;
            }
            unsigned long last = i + 1;
            if (*end == '-') {
                const char* q = end + 1;
                last = std::strtoul(q, &end, 10);
                if (end == q) {
                    break;
                }
            }
            for (unsigned long k = i; k < last && k < recomp_entry_count; k++) {
                *recomp_okp[k] = 0;
                blocked[k] = 1;
                turned++;
            }
            p = *end == ',' ? end + 1 : end;
        }
        LOG_INFO(Core_ARM11, "recomp: ACNL_RECOMP_OFF: {} functions on the JIT", turned);
        LOG_INFO(Core_ARM11, "recomp: ACNL_RECOMP_OFF={}", off);
    }
    BuildLookup();
    if (enabled) {
        jit->SetHandoff([](u32 addr) { return Lookup(addr) != nullptr; });
    }
    LOG_INFO(Core_ARM11, "recomp: {} of {} recompiled functions match the loaded code; {}", ok, recomp_entry_count,
             enabled ? "using them" : "not this game, the JIT runs everything");
    if (enabled) {
        Native::InstallAll(); // native code replacing recompiled functions (native/)
    }
}

void ARM_Recomp::ModuleLoaded(const std::string& name, u32 cro_address) {
    static const bool no_modules = std::getenv("ACNL_RECOMP_NOMODULES") != nullptr; // diagnostics
    if (!verified) {
        VerifyImage();
    }
    if (!enabled || no_modules) {
        return;
    }
    for (u32 k = 0; k < recomp_module_count; k++) {
        const RecompModule& m = recomp_modules[k];
        if (name != m.name || m.count == 0) {
            continue;
        }
        const u32 base = cro_address + m.code_offset;
        recomp_mod_base[k] = base;
        std::erase_if(loaded_modules, [k](const LoadedModule& l) { return l.k == k; });
        LoadedModule lm;
        lm.k = k;
        lm.base = base;
        lm.size = m.code_size;
        lm.arm.assign((m.code_size >> 2) + 1, nullptr);
        auto& pointers = page_table->GetPointerArray();
        u32 ok = 0;
        for (u32 i = m.first; i < m.first + m.count; i++) {
            *recomp_okp[i] = !blocked[i] && EntryMatches(pointers, i, base - m.vbase);
            if (!*recomp_okp[i]) {
                jit_census.unmatched[(static_cast<u64>(k + 1) << 32) | (recomp_entries[i].addr - m.vbase)] = 1;
                jit_census.dirty = true;
                continue;
            }
            ok++;
            const u32 off = recomp_entries[i].addr - m.vbase; // bit 0: Thumb
            if (off & 1) {
                lm.thumb[off] = recomp_entries[i].fn;
            } else {
                lm.arm[off >> 2] = recomp_entries[i].fn;
            }
        }
        loaded_modules.push_back(std::move(lm));
        jit->ClearInstructionCache(); // its code must hand over to the recompiled functions now
        LOG_INFO(Core_ARM11, "recomp: module {} at {:08x}: {} of {} functions match", name, base, ok, m.count);
        return;
    }
}

void ARM_Recomp::ModuleUnloaded(const std::string& name) {
    for (u32 k = 0; k < recomp_module_count; k++) {
        const RecompModule& m = recomp_modules[k];
        if (name != m.name) {
            continue;
        }
        for (u32 i = m.first; i < m.first + m.count; i++) {
            *recomp_okp[i] = 0;
        }
        std::erase_if(loaded_modules, [k](const LoadedModule& l) { return l.k == k; });
        jit->ClearInstructionCache();
        LOG_INFO(Core_ARM11, "recomp: module {} unloaded", name);
        return;
    }
}

// ---- guest threads ----

ARM_Recomp::GuestThread& ARM_Recomp::Current() const {
    return *current;
}

ARM_Recomp::GuestThread* ARM_Recomp::ThreadFor(u32 tls, bool create) {
    auto it = threads.find(tls);
    if (it != threads.end()) {
        return it->second.get();
    }
    if (!create) {
        return nullptr;
    }
    auto g = std::make_unique<GuestThread>();
    g->owner = this;
    g->tls = tls;
    g->ctx.host = g.get();
    g->ctx.tls = tls;
    g->ctx.pages = page_table ? page_table->GetPointerArray().data() : nullptr;
    auto* raw = g.get();
    threads.emplace(tls, std::move(g));
    return raw;
}

void ARM_Recomp::FiberEntry(void* guest_thread) {
    auto* g = static_cast<GuestThread*>(guest_thread);
    g->owner->GuestMain(g);
}

/// A guest thread's fiber: its entry, then (a fiber must never return) back to the emulator for good.
void ARM_Recomp::GuestMain(GuestThread* g) {
    g->woke = std::chrono::steady_clock::now();
    fpscr_apply(&g->ctx);
    RecompFn fn = Lookup(g->entry);
    if (fn) {
        fn(&g->ctx);
    } else {
        g->arg0 = g->entry; // not ours: the JIT runs it, as a call (what it calls that is ours comes back)
        Ask(*g, Request::Call);
    }
    while (true) {
        Ask(*g, Request::Exit); // its entry returned
    }
}

/// On the guest's fiber: hand the CPU back with a request and wait for the next turn. While the request is served
/// the JIT may reach recompiled functions (a call into the JIT that calls back): each runs here, nested in this
/// request, and the JIT carries on from where it returns.
void ARM_Recomp::Ask(GuestThread& g, Request req) {
    g.req = req;
    g.depth++;
    struct Leave {
        GuestThread& g;
        ~Leave() {
            g.depth--;
        }
    } leave{g};
    while (true) {
        if (recomp_prof_on) {
            recomp_prof.native_ns += RecompProfile::Ns(g.woke, std::chrono::steady_clock::now());
        }
        RecompFiber::Switch(main_fiber);
        if (recomp_prof_on) {
            g.woke = std::chrono::steady_clock::now();
        }
        fpscr_apply(&g.ctx); // the kernel may have loaded another FPSCR meanwhile
        if (!g.enter) {
            return;
        }
        const u32 at = g.enter;
        g.enter = 0;
        Lookup(at)(&g.ctx);
        g.req = Request::Returned;
    }
}

/// On the emulator thread: let `g` run until it asks for something.
void ARM_Recomp::Resume(GuestThread& g) {
    g.req = Request::None;
    if (!main_fiber) {
        main_fiber = RecompFiber::ThisThread();
    }
    if (!g.started) {
        g.started = true;
        LOG_INFO(Core_ARM11, "recomp: thread {:08x} starts at {:08x}{}", g.tls, g.entry,
                 Lookup(g.entry) ? "" : " (not recompiled: the JIT runs it)");
        g.fiber = RecompFiber::Create(&ARM_Recomp::FiberEntry, &g, 8 * 1024 * 1024);
    }
    const auto t0 = recomp_prof_on ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    // the guest sets the 3DS rounding mode; the emulator's own code must not run with it (x86-64: MXCSR is all the
    // compiled code uses, and saving it is one instruction; fegetenv/fesetenv cost ~9% of the thread)
#if defined(__x86_64__) || defined(_M_X64)
    const unsigned host_mxcsr = _mm_getcsr();
    RecompFiber::Switch(g.fiber);
    _mm_setcsr(host_mxcsr);
#elif defined(__aarch64__)
    // arm64: FPCR holds the rounding mode (the fiber switch keeps one per fiber too; this is the emulator's own)
    std::uint64_t host_fpcr;
    asm volatile("mrs %0, fpcr" : "=r"(host_fpcr));
    RecompFiber::Switch(g.fiber);
    asm volatile("msr fpcr, %0" : : "r"(host_fpcr) : "memory");
#else
    std::fenv_t host_fenv;
    std::fegetenv(&host_fenv);
    RecompFiber::Switch(g.fiber);
    std::fesetenv(&host_fenv);
#endif
    if (recomp_prof_on) {
        recomp_prof.resume_ns += RecompProfile::Ns(t0, std::chrono::steady_clock::now());
        recomp_prof.resumes++;
    }
}

/// The JIT runs `g` from its context until it reaches the return trap, a recompiled function (ctx.r[15]) or the end
/// of the time slice.
ARM_Recomp::Fallback ARM_Recomp::RunFallback(GuestThread& g) {
    ThreadContext tc;
    ToThreadContext(g.ctx, g.fpexc, tc);
    if (g.thumb) {
        tc.cpsr |= 1u << 5;
    }
    const u32 start = g.ctx.r[15] | (g.thumb ? 1 : 0);
    jit->LoadContext(tc);
    jit->SetCP15Register(CP15_THREAD_URO, g.tls);
    jit->SetCP15Register(CP15_THREAD_UPRW, cp15_uprw);
    jit_active = true; // svc from JIT code read and write registers through us (System::GetRunningCore)
    const auto t0 = recomp_prof_on ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    jit->Run();
    if (recomp_prof_on) {
        recomp_prof.jit_ns += RecompProfile::Ns(t0, std::chrono::steady_clock::now());
        recomp_prof.jit_runs++;
    }
    jit_active = false;
    const bool returned = jit->TakeTrapHit();
    const bool handoff = jit->TakeHandoff() != 0;
    jit->SaveContext(tc);
    FromThreadContext(g.ctx, g.fpexc, tc);
    g.thumb = (tc.cpsr >> 5) & 1;
    const Fallback how = returned ? Fallback::Returned : handoff ? Fallback::Handoff : Fallback::Stopped;
    TraceAdd('J', g.tls, static_cast<u32>(how), start, g.depth, g.ctx);
    static bool dumped_loop = false; // TEMP diagnostics: the static constructor loop belongs to _start's call, depth 1
    if (!dumped_loop && (start & ~1u) == 0x1019ee && g.depth != 1) {
        dumped_loop = true;
        TraceDump(fmt::format("the constructor loop runs at depth {}", g.depth).c_str(), 400);
    }
    static bool dumped = false;
    const bool raised = jit->TakeExceptionRaised();
    if (!dumped && (raised || g.ctx.r[15] < 0x100000)) {
        dumped = true;
        TraceDump(fmt::format("the JIT stopped at pc {:08x}{} sp {:08x} (thread {:08x}, started at {:08x})",
                              g.ctx.r[15], raised ? " with an exception" : "", g.ctx.r[13], g.tls, start)
                      .c_str(),
                  120);
    }
    return how;
}

void ARM_Recomp::Run() {
    if (!verified) {
        VerifyImage();
    }
    if (!enabled) {
        // Not the game this program was made from (another region or version): nothing can run it. Said once, so
        // the window shows it; before 2026-11-28 the loading screen just stayed, with one core busy doing nothing.
        if (!mismatch_told) {
            mismatch_told = true;
            LOG_CRITICAL(Core_ARM11, "recomp: the game file's code is not the code this program was made from");
            system.SetStatus(Core::System::ResultStatus::ErrorLoader_ErrorInvalidFormat,
                             "This is not the game file this program was made for (Animal Crossing: New Leaf "
                             "Welcome amiibo, the US version).");
        }
        jit->Run();
        return;
    }
    if (break_flag) [[unlikely]] {
        return;
    }
    struct RunTimer { // the whole of Run, for the profile
        std::chrono::steady_clock::time_point t0 = recomp_prof_on ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        ~RunTimer() {
            if (recomp_prof_on) {
                recomp_prof.run_ns += RecompProfile::Ns(t0, std::chrono::steady_clock::now());
                recomp_prof.MaybeReport();
            }
        }
    } run_timer;
    static bool sampler_started = false; // ACNL_RECOMP_SAMPLE=1: where the emulator thread spends its time
    if (!sampler_started && std::getenv("ACNL_RECOMP_SAMPLE")) {
        sampler_started = true;
        std::vector<std::pair<std::uintptr_t, u32>> fns; // host code of each recompiled function, sorted
        for (u32 i = 0; i < recomp_entry_count; i++) {
            fns.emplace_back(reinterpret_cast<std::uintptr_t>(recomp_entries[i].fn), recomp_entries[i].addr);
        }
        std::sort(fns.begin(), fns.end());
        RecompSampler::Start([fns = std::move(fns)](std::uintptr_t pc) -> std::string {
            if (fns.empty() || pc < fns.front().first || pc > fns.back().first + 0x10000) {
                return {};
            }
            auto it = std::upper_bound(fns.begin(), fns.end(), std::make_pair(pc, ~0u));
            return fmt::format("f_{:08x}", std::prev(it)->second);
        });
    }
    // code the game loads after the start (the mod's C code) is checked again, once per emulated second for 2 minutes,
    // and the moment the game first calls into it (below): its very first call is native too
    const auto reverify = [this] {
        auto& pointers = page_table->GetPointerArray();
        u32 now_ok = 0;
        std::erase_if(unverified, [&](u32 i) {
            if (blocked[i] || !EntryMatches(pointers, i)) {
                return false;
            }
            *recomp_okp[i] = 1;
            now_ok++;
            return true;
        });
        if (now_ok) {
            BuildLookup();
            jit->ClearInstructionCache(); // blocks compiled before must hand over to these now
            LOG_INFO(Core_ARM11, "recomp: {} more functions match the loaded code now ({} still do not)", now_ok,
                     unverified.size());
        }
        return now_ok;
    };
    if (!unverified.empty() && GetTimer().GetTicks() >= next_reverify && next_reverify < 120ull * 268'111'856ull) {
        next_reverify = GetTimer().GetTicks() + 268'111'856ull;
        reverify();
    }
    if (GetTimer().GetTicks() >= jit_census.next_write) {
        jit_census.next_write = GetTimer().GetTicks() + 10ull * 268'111'856ull;
        if (next_reverify >= 120ull * 268'111'856ull) {
            for (const u32 i : unverified) {
                if (!blocked[i] && jit_census.unmatched.emplace(recomp_entries[i].addr, 1).second) {
                    jit_census.dirty = true;
                }
            }
        }
        if (jit_census.dirty) {
            jit_census.Write();
        }
    }
    RecompTimeMark(GetTimer().GetTicks());
    static bool alive_told = false; // tools/bisect.py's "this boot got far" mark (error level: the log flushes it)
    if (!alive_told && GetTimer().GetTicks() > 25ull * 268'111'856ull) {
        alive_told = true;
        LOG_ERROR(Core_ARM11, "recomp: alive, 25 s emulated");
    }
    GuestThread& g = Current();
    if (&g == idle.get()) {
        return;
    }
    reschedule = false;
    while (true) {
        if (GetTimer().GetDowncount() <= 0) {
            return;
        }
        if (g.in_jit || g.req == Request::Call) { // the JIT is running it (a call, or for good)
            switch (RunFallback(g)) {
            case Fallback::Stopped:
                return;
            case Fallback::Handoff: // it reached a recompiled function: the guest's host thread runs that
                g.enter = g.ctx.r[15] | (g.thumb ? 1u : 0u); // Lookup tells ARM and Thumb apart by bit 0
                g.handoffs.emplace_back(g.enter, g.ctx.r[13]);
                if (recomp_prof_on) {
                    recomp_prof.handoffs[g.enter]++;
                }
                break;
            case Fallback::Returned: // back at the trap: the guest continues after its call
                break;
            }
        }
        const s64 budget = std::max<s64>(GetTimer().GetDowncount(), 1);
        g.ctx.ticks = budget;
        Resume(g);
        const s64 used = budget - g.ctx.ticks;
        if (used > 0) {
            GetTimer().AddTicks(static_cast<u64>(used));
        }
        TraceAdd('R', g.tls, static_cast<u32>(g.req),
                 g.req == Request::Returned && !g.handoffs.empty() ? g.handoffs.back().first : g.arg0, g.depth,
                 g.ctx); // Returned: the function that returned
        if (g.req == Request::Call) {
            // A call to a function that did not match when last checked: check now. When it matches, the JIT hands
            // the call straight over to the recompiled function (its first block is the handoff).
            static std::unordered_set<u32> late; // the unverified entries' addresses (bit 0: Thumb)
            static std::size_t late_of = ~std::size_t{0};
            if (late_of != unverified.size()) {
                late_of = unverified.size();
                late.clear();
                for (const u32 i : unverified) {
                    late.insert(recomp_entries[i].addr);
                }
            }
            // (an entry that still does not match is tried again a tenth of an emulated second later at the earliest)
            bool native_now = false;
            if (late.count(g.arg0) && GetTimer().GetTicks() >= jit_census.retry_at[g.arg0]) {
                jit_census.retry_at[g.arg0] = GetTimer().GetTicks() + 26'811'185ull;
                if (reverify()) {
                    native_now = std::none_of(unverified.begin(), unverified.end(),
                                              [&](u32 i) { return recomp_entries[i].addr == g.arg0; });
                }
            }
            if (!native_now) {
                jit_census.Called(g.arg0);
            }
        }
        if (recomp_prof_on) {
            recomp_prof.requests[static_cast<std::size_t>(g.req)]++;
            if (g.req == Request::Call) {
                recomp_prof.calls[g.arg0]++;
            } else if (g.req == Request::Svc) {
                recomp_prof.svcs[g.arg0]++;
            }
        }
        switch (g.req) {
        case Request::Yield:
            return;
        case Request::Svc: {
            g.ctx.r[15] = g.arg1 + 4;
            const auto t0 = recomp_prof_on ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
            Os::KernelSvc(g.arg0); // the recomp's own kernel (os/os_kernel.h)
            if (recomp_prof_on) {
                const u64 ns = RecompProfile::Ns(t0, std::chrono::steady_clock::now());
                recomp_prof.svc_ns += ns;
                recomp_prof.svc_us[g.arg0] += ns / 1000;
            }
            if (g.arg0 == SVC_EXIT_THREAD) {
                return; // it will not be scheduled again; SetCP15Register ends its host thread when its TLS is reused
            }
            if (reschedule) {
                return;
            }
            break;
        }
        case Request::Call: { // the JIT runs it from the top of the loop until it returns to the trap
            const u32 target = g.arg0;
            g.ctx.r[14] = RETURN_TRAP;
            g.ctx.r[15] = target & ~1u;
            g.thumb = target & 1;
            break;
        }
        case Request::Returned: { // a recompiled function the JIT handed over returned: the JIT carries on
            const u32 pc = g.ctx.r[15];
            if (!g.handoffs.empty()) {
                const auto [fn, sp] = g.handoffs.back();
                g.handoffs.pop_back();
                // a function returns with the sp it was called with (not one entered mid-function, which runs the
                // rest of the one around it: the first few are dumped either way)
                static int dumped = 0;
                if (sp != g.ctx.r[13] && dumped < 5) {
                    dumped++;
                    TraceDump(fmt::format("{:08x}, handed over by the JIT with sp {:08x}, returned to {:08x} with sp "
                                          "{:08x} (thread {:08x}, {} handoffs open)",
                                          fn, sp, pc, g.ctx.r[13], g.tls, g.handoffs.size())
                                  .c_str(),
                              60);
                }
            }
            g.ctx.r[15] = pc & ~1u;
            g.thumb = pc & 1;
            g.req = Request::Call;
            break;
        }
        case Request::Read: {
            const u32 a = g.arg0;
            switch (g.arg1) {
            case 1:
                g.result = memory.Read8(a);
                break;
            case 2:
                g.result = memory.Read16(a);
                break;
            default:
                g.result = memory.Read32(a);
                break;
            }
            break;
        }
        case Request::Write: {
            const u32 a = g.arg0;
            switch (g.arg1) {
            case 1:
                memory.Write8(a, static_cast<u8>(g.arg2));
                break;
            case 2:
                memory.Write16(a, static_cast<u16>(g.arg2));
                break;
            default:
                memory.Write32(a, g.arg2);
                break;
            }
            break;
        }
        case Request::Unimpl:
            LOG_CRITICAL(Core_ARM11, "recomp: thread {:08x} reached an instruction that was not translated at {:08x} "
                         "(there is no JIT to carry on with): the thread ends", g.tls, g.arg0);
            g.ctx.r[15] = 0;
            Os::KernelSvc(SVC_EXIT_THREAD);
            return;
        case Request::Exit:
            LOG_WARNING(Core_ARM11, "recomp: thread {:08x} returned from its entry; ending it", g.tls);
            g.ctx.r[15] = 0;
            Os::KernelSvc(SVC_EXIT_THREAD);
            return;
        case Request::None:
            return;
        }
    }
}

void ARM_Recomp::Step() {
    if (!enabled) {
        jit->Step();
        return;
    }
    GuestThread& g = Current();
    ThreadContext tc;
    ToThreadContext(g.ctx, g.fpexc, tc);
    jit->LoadContext(tc);
    jit->Step();
    jit->SaveContext(tc);
    FromThreadContext(g.ctx, g.fpexc, tc);
}

u32 ARM_Recomp::SlowRead(u32 addr, u32 size) {
    struct Timed {
        u32 addr;
        std::chrono::steady_clock::time_point t0 = recomp_prof_on ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        ~Timed() {
            if (recomp_prof_on) {
                recomp_prof.slow_ns += RecompProfile::Ns(t0, std::chrono::steady_clock::now());
                recomp_prof.slow_count++;
                recomp_prof.slow_pages[addr & ~0xfffu]++;
            }
        }
    } timed{addr};
    switch (size) {
    case 1:
        return memory.Read8(addr);
    case 2:
        return memory.Read16(addr);
    default:
        return memory.Read32(addr);
    }
}

void ARM_Recomp::SlowWrite(u32 addr, u32 size, u32 value) {
    struct Timed {
        u32 addr;
        std::chrono::steady_clock::time_point t0 = recomp_prof_on ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        ~Timed() {
            if (recomp_prof_on) {
                recomp_prof.slow_ns += RecompProfile::Ns(t0, std::chrono::steady_clock::now());
                recomp_prof.slow_count++;
                recomp_prof.slow_pages[addr & ~0xfffu]++;
            }
        }
    } timed{addr};
    switch (size) {
    case 1:
        memory.Write8(addr, static_cast<u8>(value));
        break;
    case 2:
        memory.Write16(addr, static_cast<u16>(value));
        break;
    default:
        memory.Write32(addr, value);
        break;
    }
}

// ---- state, as the kernel sees it ----

void ARM_Recomp::LoadInto(GuestThread& g, const ThreadContext& tc) {
    FromThreadContext(g.ctx, g.fpexc, tc);
    if (!g.started) {
        g.entry = tc.cpu_registers[15];
    }
}

void ARM_Recomp::SaveContext(ThreadContext& ctx) {
    if (!enabled) {
        jit->SaveContext(ctx);
        return;
    }
    ToThreadContext(Current().ctx, Current().fpexc, ctx);
}

void ARM_Recomp::LoadContext(const ThreadContext& ctx) {
    if (!verified) {
        VerifyImage();
    }
    if (!enabled) {
        jit->LoadContext(ctx);
        return;
    }
    pending = ctx;
    has_pending = true;
    LoadInto(*idle, ctx); // readable until the thread is known (its TLS comes right after)
}

void ARM_Recomp::SetCP15Register(CP15Register reg, u32 value) {
    if (!enabled) {
        jit->SetCP15Register(reg, value);
        return;
    }
    if (reg == CP15_THREAD_UPRW) {
        cp15_uprw = value;
        return;
    }
    if (reg != CP15_THREAD_URO) {
        return;
    }
    GuestThread* g = ThreadFor(value, true);
    if (g->started && has_pending &&
        ((g->req == Request::Svc && g->arg0 == SVC_EXIT_THREAD) || g->req == Request::Exit ||
         g->req == Request::Unimpl)) { // (Unimpl: ended at an untranslated instruction; it used to live on here)
        // the old thread with this TLS exited: free its fiber, the new one starts fresh
        EndThread(*g);
        threads.erase(value);
        g = ThreadFor(value, true);
    }
    current = g;
    if (has_pending) {
        LoadInto(*g, pending);
        has_pending = false;
    }
}

u32 ARM_Recomp::GetCP15Register(CP15Register reg) const {
    if (!enabled) {
        return jit->GetCP15Register(reg);
    }
    if (reg == CP15_THREAD_UPRW) {
        return cp15_uprw;
    }
    return reg == CP15_THREAD_URO ? Current().tls : 0;
}

void ARM_Recomp::SetPC(u32 addr) {
    if (!enabled || jit_active) {
        jit->SetPC(addr);
        return;
    }
    Current().ctx.r[15] = addr;
}
u32 ARM_Recomp::GetPC() const {
    if (!enabled || jit_active) {
        return jit->GetPC();
    }
    return Current().ctx.r[15];
}
u32 ARM_Recomp::GetReg(int index) const {
    if (!enabled || jit_active) {
        return jit->GetReg(index);
    }
    return Current().ctx.r[index];
}
void ARM_Recomp::SetReg(int index, u32 value) {
    if (!enabled || jit_active) {
        jit->SetReg(index, value);
        return;
    }
    Current().ctx.r[index] = value;
}
u32 ARM_Recomp::GetVFPReg(int index) const {
    if (!enabled || jit_active) {
        return jit->GetVFPReg(index);
    }
    return index < 32 ? Current().ctx.s.u[index] : 0;
}
void ARM_Recomp::SetVFPReg(int index, u32 value) {
    if (!enabled || jit_active) {
        jit->SetVFPReg(index, value);
        return;
    }
    if (index < 32) {
        Current().ctx.s.u[index] = value;
    }
}
u32 ARM_Recomp::GetVFPSystemReg(VFPSystemRegister reg) const {
    if (!enabled || jit_active) {
        return jit->GetVFPSystemReg(reg);
    }
    return reg == VFP_FPSCR ? Current().ctx.fpscr : Current().fpexc;
}
void ARM_Recomp::SetVFPSystemReg(VFPSystemRegister reg, u32 value) {
    if (!enabled || jit_active) {
        jit->SetVFPSystemReg(reg, value);
        return;
    }
    if (reg == VFP_FPSCR) {
        Current().ctx.fpscr = value;
    } else {
        Current().fpexc = value;
    }
}
u32 ARM_Recomp::GetCPSR() const {
    if (!enabled || jit_active) {
        return jit->GetCPSR();
    }
    return cpsr_get(&Current().ctx);
}
void ARM_Recomp::SetCPSR(u32 cpsr) {
    if (!enabled || jit_active) {
        jit->SetCPSR(cpsr);
        return;
    }
    cpsr_set_flags(&Current().ctx, cpsr, 1);
}

void ARM_Recomp::PrepareReschedule() {
    reschedule = true;
    jit->PrepareReschedule();
}

void ARM_Recomp::ClearInstructionCache() {
    jit->ClearInstructionCache();
}
void ARM_Recomp::InvalidateCacheRange(u32 start_address, std::size_t length) {
    jit->InvalidateCacheRange(start_address, length);
}
void ARM_Recomp::ClearExclusiveState() {
    Current().ctx.excl_valid = 0;
    jit->ClearExclusiveState();
}
void ARM_Recomp::SetPageTable(const std::shared_ptr<Os::PageTable>& page_table_) {
    page_table = page_table_;
    for (auto& [tls, g] : threads) {
        g->ctx.pages = page_table ? page_table->GetPointerArray().data() : nullptr;
    }
    jit->SetPageTable(page_table_);
}
std::shared_ptr<Os::PageTable> ARM_Recomp::GetPageTable() const {
    return page_table;
}

} // namespace Core

// ---- the runtime recompiled code calls (recomp.h), on its guest thread ----

using Core::ARM_Recomp;

static ARM_Recomp::GuestThread& G(Ctx* c) {
    return *static_cast<ARM_Recomp::GuestThread*>(c->host);
}

extern "C" {

void rt_yield(Ctx* c) {
    G(c).owner->Ask(G(c), ARM_Recomp::Request::Yield);
}

void rt_svc(Ctx* c, u32 imm, u32 pc) {
    auto& g = G(c);
    g.arg0 = imm;
    g.arg1 = pc;
    g.owner->Ask(g, ARM_Recomp::Request::Svc);
}

void rt_call(Ctx* c, u32 target) {
    if (RecompFn fn = Core::Lookup(target)) { // ARM, or Thumb when bit 0 is set
        fn(c);
        return;
    }
    auto& g = G(c);
    // Where this returns to. The JIT runs the target with lr = the trap, so afterwards r15 is the trap; a tail call
    // (b / bx rN / falling into the next function) returns from the recompiled function right after this, and when
    // the JIT had handed that function over, the JIT must carry on at the real return address, not at the trap
    // (which would end the JIT's own enclosing call early: it skipped static constructors).
    const u32 lr = c->r[14];
    g.arg0 = target;
    g.owner->Ask(g, ARM_Recomp::Request::Call);
    c->r[15] = lr;
}

void rt_unimpl(Ctx* c, u32 pc, u32 word) {
    auto& g = G(c);
    g.arg0 = pc;
    g.arg1 = word;
    g.owner->Ask(g, ARM_Recomp::Request::Unimpl); // never returns: the thread carries on in the JIT
}

u32 rt_cp15_read(Ctx* c, u32 crn, u32 op1, u32 crm, u32 op2) {
    if (crn == 13 && op1 == 0 && crm == 0 && op2 == 2) {
        return G(c).owner->GetCP15Register(CP15_THREAD_UPRW);
    }
    if (crn == 100) {
        return 0x410120B4; // FPSID of the VFP11
    }
    return 0;
}

void rt_cp15_write(Ctx* c, u32 crn, u32 op1, u32 crm, u32 op2, u32 v) {
    if (crn == 13 && op1 == 0 && crm == 0 && op2 == 2) {
        G(c).owner->SetCP15Register(CP15_THREAD_UPRW, v);
    }
    // c7 cache maintenance and barriers: nothing to do
}

/// Diagnostics: which recompiled function a host code address is in (the one whose code starts closest below it).
static u32 GuestFunctionAt(const void* host) {
    const auto h = reinterpret_cast<std::uintptr_t>(host);
    std::uintptr_t best = 0;
    u32 guest = 0;
    for (u32 i = 0; i < recomp_entry_count; i++) {
        const auto f = reinterpret_cast<std::uintptr_t>(recomp_entries[i].fn);
        if (f <= h && f > best) {
            best = f;
            guest = recomp_entries[i].addr;
        }
    }
    return guest;
}

static void CheckNullAccess(Ctx* c, u32 a, bool write, const void* from) {
    static int reported = 0;
    if (a >= 0x10000 || reported >= 3) {
        return;
    }
    reported++;
    Core::TraceDump(fmt::format("recompiled f_{:08x} {} address {:08x} (thread {:08x}, lr {:08x}, sp {:08x}, "
                                "r0-r4 {:08x} {:08x} {:08x} {:08x} {:08x})",
                                GuestFunctionAt(from), write ? "writes" : "reads", a, c->tls, c->r[14], c->r[13],
                                c->r[0], c->r[1], c->r[2], c->r[3], c->r[4])
                        .c_str(),
                    80);
}

static u32 SlowRead(Ctx* c, u32 a, u32 size) {
    auto& g = G(c);
    return g.owner->SlowRead(a, size);
}
static void SlowWrite(Ctx* c, u32 a, u32 size, u32 v) {
    G(c).owner->SlowWrite(a, size, v);
}

/// Is `t` (bit 0: Thumb) the address right after a call, so a jump there is a return?
static bool IsReturnAddress(Ctx* c, u32 t) {
    const auto word = [c](u32 a, u32& w) {
        const u8* p = c->pages ? c->pages[a >> 12] : nullptr;
        if (!p) {
            return false;
        }
        std::memcpy(&w, p + (a & 0xfff), 4);
        return true;
    };
    u32 w;
    if (t & 1) { // Thumb: bl/blx imm (two halfwords) or blx reg just before
        const u32 a = (t & ~1u) - 4;
        if (!word(a & ~3u, w)) {
            return false;
        }
        u32 w2 = w;
        if (a & 2 && !word((a & ~3u) + 4, w2)) {
            return false;
        }
        const u32 h1 = (a & 2) ? w >> 16 : w & 0xffff;
        const u32 h2 = (a & 2) ? w2 & 0xffff : w >> 16;
        return ((h1 & 0xf800) == 0xf000 && (h2 & 0xe800) == 0xe800) || (h2 & 0xff87) == 0x4780;
    }
    if (!word(t - 4, w)) {
        return false;
    }
    if ((w >> 28) != 15 && (w & 0x0f000000) == 0x0b000000) {
        return true; // bl
    }
    if ((w & 0xfe000000) == 0xfa000000 || (w & 0x0ffffff0) == 0x012fff30) {
        return true; // blx imm / blx reg
    }
    u32 w0;
    return word(t - 8, w0) && w0 == 0xe1a0e00f; // mov lr, pc; then a jump
}

/// A computed jump (add/mov pc) that leaves a Thumb function: discovery did not read that switch. Logged, so it can be
/// fixed; run as a tail call, which is right only when the target is a function.
void rt_jump_far(Ctx* c, u32 t) {
    if (RecompFn fn = Core::Lookup(t)) {
        fn(c);
        return;
    }
    static int told = 0;
    if (told < 20) {
        told++;
        LOG_ERROR(Core_ARM11, "recomp: a Thumb computed jump left its function for {:08x} (lr {:08x})", t, c->r[14]);
    }
    rt_call(c, t);
}

void rt_jump(Ctx* c, u32 t) {
    if (RecompFn fn = Core::Lookup(t)) {
        fn(c); // a tail call to something recompiled (it sets r15 when it returns)
        return;
    }
    if (IsReturnAddress(c, t)) {
        c->r[15] = t; // a return to an address that is not where lr pointed on entry (a frame entered mid-function)
        return;
    }
    rt_call(c, t); // a tail call into the JIT
}

u8 rt_mem_r8(Ctx* c, u32 a) {
    CheckNullAccess(c, a, false, __builtin_return_address(0));
    return static_cast<u8>(SlowRead(c, a, 1));
}
u16 rt_mem_r16(Ctx* c, u32 a) {
    CheckNullAccess(c, a, false, __builtin_return_address(0));
    if ((a & 0xfff) == 0xfff) {
        return static_cast<u16>(SlowRead(c, a, 1) | SlowRead(c, a + 1, 1) << 8);
    }
    return static_cast<u16>(SlowRead(c, a, 2));
}
u32 rt_mem_r32(Ctx* c, u32 a) {
    CheckNullAccess(c, a, false, __builtin_return_address(0));
    if ((a & 0xfff) > 0xffc) {
        u32 v = 0;
        for (int i = 0; i < 4; i++) {
            v |= mem_r8(c, a + i) << (8 * i);
        }
        return v;
    }
    return SlowRead(c, a, 4);
}
void rt_mem_w8(Ctx* c, u32 a, u8 v) {
    CheckNullAccess(c, a, true, __builtin_return_address(0));
    SlowWrite(c, a, 1, v);
}
void rt_mem_w16(Ctx* c, u32 a, u16 v) {
    CheckNullAccess(c, a, true, __builtin_return_address(0));
    if ((a & 0xfff) == 0xfff) {
        mem_w8(c, a, static_cast<u8>(v));
        mem_w8(c, a + 1, static_cast<u8>(v >> 8));
        return;
    }
    SlowWrite(c, a, 2, v);
}
void rt_mem_w32(Ctx* c, u32 a, u32 v) {
    CheckNullAccess(c, a, true, __builtin_return_address(0));
    if ((a & 0xfff) > 0xffc) {
        for (int i = 0; i < 4; i++) {
            mem_w8(c, a + i, static_cast<u8>(v >> (8 * i)));
        }
        return;
    }
    SlowWrite(c, a, 4, v);
}

} // extern "C"
