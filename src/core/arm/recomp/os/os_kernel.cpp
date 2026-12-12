// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The recomp's own kernel (os_kernel.h). What it does, and in which order, follows the emulator's kernel step by
   step wherever the game can tell the difference (who runs next, what a wait answers, what a request costs in
   time): the game was only ever seen to work against that behaviour.

   Scheduling, as the 3DS does it: each core runs the ready thread of its with the best priority (the lowest number),
   first come first served among equals; a thread runs until it waits, or until a better one becomes ready. The
   game's threads on the second core only get the share of it the game asked for (the limiter below). */

#include <algorithm>
#include <array>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <vector>
#include "common/logging/log.h"
#include "core/arm/recomp/os/os_kernel.h"
#include "core/arm/recomp/os_census.h"

namespace Os {

namespace {

// ---- results (the 3DS's own codes) ----
constexpr u32 Res(u32 description, u32 module, u32 summary, u32 level) {
    return description | module << 10 | summary << 21 | level << 27;
}
// modules: 1 the kernel, 6 OS, 25 srv, 36 FND; summaries: 2 would block, 3 out of resource, 4 not found, 5 invalid
// state, 7 invalid argument, 8 wrong argument, 10 status changed; levels: 1 info, 25 status, 26 temporary,
// 27 permanent, 28 usage
constexpr u32 kInvalidHandle = Res(1015, 1, 7, 27); // 0xD8E007F7
constexpr u32 kTimeout = Res(1022, 6, 10, 1);       // 0x09401BFE
constexpr u32 kOutOfRange = Res(1021, 6, 7, 28);
constexpr u32 kNotAuthorized = Res(1002, 6, 8, 27);
constexpr u32 kInvalidPointer = Res(1014, 1, 7, 27);
constexpr u32 kNotFound = Res(1018, 1, 4, 27);
constexpr u32 kPortNameTooLong = Res(30, 6, 7, 28);
constexpr u32 kOutOfHandles = Res(19, 1, 3, 27);
constexpr u32 kWrongLockingThread = Res(31, 1, 7, 27);
constexpr u32 kInvalidResultValue = Res(1023, 1, 5, 27);
constexpr u32 kInvalidEnumValueFnd = Res(1005, 36, 7, 27);
constexpr u32 kInvalidCombination = Res(1006, 6, 7, 28);
constexpr u32 kInvalidCombinationKernel = Res(1006, 1, 8, 27);
constexpr u32 kMisalignedSize = Res(1010, 6, 7, 28);
constexpr u32 kInvalidAddress = Res(1013, 6, 7, 28);
constexpr u32 kInvalidEntry = Res(1013, 1, 7, 27);
constexpr u32 kOutOfThreads = Res(12, 6, 3, 25);
constexpr u32 kServiceNotRegistered = Res(1, 25, 2, 26); // 0xD0406401
constexpr u32 kNoRoomForBlock = Res(1011, 1, 3, 27);

constexpr s64 kClock = 268111856; // CPU ticks a second
constexpr s64 kMostNs = INT64_MAX / kClock; // more nanoseconds than this do not multiply without overflowing
constexpr s64 NsToTicks(s64 ns) {
    if (ns / 1000000000 > kMostNs) {
        return INT64_MAX;
    }
    return ns > kMostNs ? kClock * (ns / 1000000000) : kClock * ns / 1000000000;
}
constexpr u32 kLowestPriority = 63;
constexpr Handle kCurrentThread = 0xFFFF8000, kCurrentProcess = 0xFFFF8001;
constexpr s64 kRequestNs = 39000; // what a request to a service takes: the caller sleeps that long, others run
constexpr u32 kCpuTime = 9;       // the resource "CPU time on the second core"

class Kern;
struct KThread;
struct KMutex;
struct KArbiter;

struct KObject : std::enable_shared_from_this<KObject> {
    enum class Kind { Thread, Event, Mutex, Semaphore, Arbiter, Session, Block, Process, Limit };
    explicit KObject(Kind kind_) : kind(kind_) {}
    virtual ~KObject() = default;
    const Kind kind;
};

/// Something a thread can wait for.
struct Waitable : KObject {
    using KObject::KObject;
    virtual bool ShouldWait(const KThread* thread) const = 0;
    virtual void Acquire(KThread* thread) = 0;
    virtual void AddWaiter(const std::shared_ptr<KThread>& thread) {
        if (std::find(waiters.begin(), waiters.end(), thread) == waiters.end()) {
            waiters.push_back(thread);
        }
    }
    virtual void RemoveWaiter(KThread* thread) {
        const auto it = std::find_if(waiters.begin(), waiters.end(), [thread](const auto& p) { return p.get() == thread; });
        if (it != waiters.end()) { // (a thread may wait for one object under several handles)
            waiters.erase(it);
        }
    }
    std::vector<std::shared_ptr<KThread>> waiters;
    std::function<void()> notify; // a service that wants to know when it is signalled
};

enum class Status { Running, Ready, WaitArbiter, WaitSleep, WaitRequest, WaitAny, WaitAll, Dormant, Dead };

struct KThread final : Waitable {
    KThread() : Waitable(Kind::Thread) {}
    bool ShouldWait(const KThread*) const override { // (waiting for a thread: for its end)
        return status != Status::Dead;
    }
    void Acquire(KThread*) override {}

    u32 id = 0, core = 0, tls = 0;
    u32 nominal = 0, priority = 0; // priority: the nominal one, or a better one lent by a thread waiting for its mutex
    Status status = Status::Dormant;
    Regs regs;
    std::vector<std::shared_ptr<Waitable>> wait_objects;
    u32 wait_address = 0;
    /// What its wait answers when it ends: nothing more, a result, a result and which object, or (a timed wait on an
    /// arbiter) its place in the arbiter's list.
    enum class Wake { None, Result, ResultAndIndex, Arbiter } wake = Wake::None;
    std::shared_ptr<KArbiter> wake_arbiter;
    u64 wait_serial = 0; // goes up with every wake: a timeout of an earlier wait knows it is stale
    std::set<std::shared_ptr<KMutex>> held, pending;
};

struct KEvent final : Waitable {
    explicit KEvent(Reset reset_) : Waitable(Kind::Event), reset(reset_) {}
    bool ShouldWait(const KThread*) const override {
        return !signaled;
    }
    void Acquire(KThread*) override {
        if (reset == Reset::OneShot) {
            signaled = false;
        }
    }
    Reset reset;
    bool signaled = false;
};

struct KMutex final : Waitable {
    explicit KMutex(Kern& k_) : Waitable(Kind::Mutex), k(k_) {}
    bool ShouldWait(const KThread* thread) const override {
        return lock_count > 0 && thread != holder.get();
    }
    void Acquire(KThread* thread) override;
    void AddWaiter(const std::shared_ptr<KThread>& thread) override;
    void RemoveWaiter(KThread* thread) override;
    void UpdatePriority();
    std::shared_ptr<KMutex> Self() {
        return std::static_pointer_cast<KMutex>(shared_from_this());
    }
    Kern& k;
    int lock_count = 0;
    u32 priority = 0; // the best priority among the threads waiting for it
    std::shared_ptr<KThread> holder;
};

struct KSemaphore final : Waitable {
    KSemaphore() : Waitable(Kind::Semaphore) {}
    bool ShouldWait(const KThread*) const override {
        return available <= 0;
    }
    void Acquire(KThread*) override {
        if (available > 0) {
            --available;
        }
    }
    s32 available = 0, max = 0;
};

struct KArbiter final : KObject {
    KArbiter() : KObject(Kind::Arbiter) {}
    std::vector<std::shared_ptr<KThread>> waiting;
};

struct KSession final : KObject {
    KSession(std::shared_ptr<Service> service_, std::string name_)
        : KObject(Kind::Session), service(std::move(service_)), name(std::move(name_)) {}
    ~KSession() override {
        service->Disconnected(this);
    }
    const std::shared_ptr<Service> service;
    const std::string name;
};

struct KBlock final : KObject {
    explicit KBlock(Obj block_) : KObject(Kind::Block), block(std::move(block_)) {}
    Obj block; // the address space's own object
};

struct KPlain final : KObject { // the game's process, its resource limit: handles that only name them
    using KObject::KObject;
};

/// The second core's time, shared between the system and the game as the game asked (APT SetAppCpuTimeLimit): of
/// every 2 ms the game's threads there may run that share; for the rest they are parked.
struct Limiter {
    bool active = false;
    bool system_turn = false;
    u32 percent = 0;
    u64 serial = 0; // of the tick that counts
    std::deque<std::shared_ptr<KThread>> parked;
};

class Kern final : public OwnKernel, public Host {
public:
    explicit Kern(const Parts& parts) : p(parts), m(parts.machine), space(parts.space) {
        cores.resize(m.Cores());
        process = std::make_shared<KPlain>(KObject::Kind::Process);
        limit = std::make_shared<KPlain>(KObject::Kind::Limit);
        for (u16 i = 0; i < kHandles; i++) {
            generations[i] = static_cast<u16>(i + 1);
        }
        // The game's first thread: as its file says (the recomp's own loader), or where the machine's loader left it
        Machine::First first = m.MainThread();
        if (p.program) {
            Machine::First own;
            own.id = 1;
            own.core = p.program->core;
            own.priority = p.program->priority;
            own.tls = space.NewTls();
            own.regs.r[13] = 0x10000000; // the stack ends where the heap's addresses end
            own.regs.r[15] = p.program->entry;
            own.regs.cpsr = 0x10 | ((p.program->entry & 1) << 5);
            own.regs.fpscr = 0x03C00010; // default NaN, flush to zero, round toward zero; "inexact" set
            if (first.id != 0 && // (0: the machine's loader did not run, there is no thread of its to compare with)
                (own.id != first.id || own.core != first.core || own.priority != first.priority || own.tls != first.tls ||
                 std::memcmp(&own.regs, &first.regs, sizeof(Regs)) != 0)) {
                LOG_ERROR(Core_ARM11,
                          "os: the first thread differs from the emulator's: id {} core {} priority {} storage {:08X} pc {:08X} sp "
                          "{:08X} cpsr {:x} fpscr {:x}; the emulator's {} {} {} {:08X} {:08X} {:08X} {:x} {:x}",
                          own.id, own.core, own.priority, own.tls, own.regs.r[15], own.regs.r[13], own.regs.cpsr, own.regs.fpscr,
                          first.id, first.core, first.priority, first.tls, first.regs.r[15], first.regs.r[13], first.regs.cpsr,
                          first.regs.fpscr);
            }
            first = own;
        }
        auto thread = std::make_shared<KThread>();
        thread->id = first.id;
        thread->core = first.core;
        thread->nominal = thread->priority = first.priority;
        thread->tls = first.tls;
        thread->regs = first.regs;
        next_thread_id = first.id + 1;
        default_core = first.core;
        cores[thread->core].threads.push_back(thread);
        MakeReady(thread.get());
        counts[2] = 1;
        // The second core's share, as the game's file asks for it before the game says otherwise
        cpu_percent_max = static_cast<u32>(space.Limit(kCpuTime));
        cpu_percent = static_cast<u32>(space.LimitUsed(kCpuTime));
        UpdateLimiter();
        LOG_INFO(Core_ARM11, "os: the recomp's own kernel runs this start: first thread {} on core {}, priority {}, at {:08X}",
                 first.id, first.core, first.priority, first.regs.r[15]);
    }

    // ---- OwnKernel ----
    Host& AsHost() override {
        return *this;
    }
    void AddService(const Entry& entry) override {
        services[entry.name] = entry.make(*this);
    }
    bool HasThread(u32 core) override {
        return cores[core].current != nullptr;
    }
    void Reschedule(u32 core) override {
        KThread* const cur = cores[core].current.get();
        KThread* const next = PopNext(core);
        if (!cur && !next) {
            return;
        }
        Switch(core, next);
    }
    void Svc(u32 number) override;

    /// One turn of the loop. The cores take turns on one thread of the PC, each for a slice of emulated time no
    /// longer than until something is due on any of them; a core whose clock fell behind (the others ran longer
    /// than their slice) first catches up alone.
    void RunOnce() override {
        const u32 count = static_cast<u32>(cores.size());
        const u64 global = m.GlobalTicks();
        s64 most_behind = 0;
        u32 behind = 0;
        for (u32 core = 0; core < count; core++) {
            if (m.CoreTicks(core) < global) {
                const s64 delay = static_cast<s64>(global - m.CoreTicks(core));
                m.SetRunning(core);
                m.Advance(core);
                m.StopCore(core);
                Reschedule(core);
                m.SetSlice(core, delay);
                if (most_behind < delay) {
                    most_behind = delay;
                    behind = core;
                }
            }
        }
        if (most_behind > 100) { // (a few ticks apart is not worth a turn)
            m.SetRunning(behind);
            RunCore(behind);
            return;
        }
        s64 slice = kClock / 234;
        for (u32 core = 0; core < count; core++) {
            m.SetRunning(core);
            m.Advance(core);
            m.StopCore(core);
            Reschedule(core);
            slice = std::min(slice, m.MaxSlice(core));
        }
        for (u32 core = 0; core < count; core++) {
            m.SetSlice(core, slice);
            const u64 before = m.CoreTicks(core);
            m.SetRunning(core);
            RunCore(core);
            slice = static_cast<s64>(m.CoreTicks(core) - before); // (the next core runs as long as this one did)
        }
    }

    // ---- Host (the services' side) ----
    u8* Mem(u32 addr) override {
        return space.Mem(addr);
    }
    void ReadBlock(u32 addr, void* out, u32 size) override {
        space.ReadBlock(addr, out, size);
    }
    void WriteBlock(u32 addr, const void* in, u32 size) override {
        space.WriteBlock(addr, in, size);
    }
    Obj NewEvent(Reset reset, const char*) override {
        return std::make_shared<KEvent>(reset);
    }
    Obj NewMutex(bool locked, const char*) override {
        auto mutex = std::make_shared<KMutex>(*this);
        if (locked && Cur()) {
            mutex->Acquire(Cur());
        }
        return mutex;
    }
    Obj NewSemaphore(s32 initial, s32 max, const char*) override {
        auto semaphore = std::make_shared<KSemaphore>();
        semaphore->available = initial;
        semaphore->max = max;
        return semaphore;
    }
    Obj NewShared(u32 size, u32 own_perm, u32 game_perm, u32 fixed_addr, const char* name, u8** data) override {
        u32 result = 0;
        Obj block = space.NewBlock(false, size, own_perm, game_perm, fixed_addr, name, data, &result);
        if (!block) {
            LOG_ERROR(Core_ARM11, "os: no shared memory of {:#x} bytes for {} ({:08X})", size, name, result);
            return {};
        }
        return std::make_shared<KBlock>(std::move(block));
    }
    Obj NewSession(std::shared_ptr<Service> service, const char* name) override {
        auto session = std::make_shared<KSession>(std::move(service), name);
        session->service->Connected(session.get());
        return session;
    }
    Obj Connect(const std::string& service, u32* result) override {
        auto it = services.find(service);
        if (it == services.end() && p.borrow) {
            if (auto borrowed = p.borrow(*this, service)) {
                it = services.emplace(service, std::move(borrowed)).first;
            }
        }
        if (it == services.end()) {
            static std::set<std::string> told;
            if (told.insert(service).second) {
                LOG_ERROR(Core_ARM11, "os: the game asks for service {}, which the recomp does not have yet", service);
            }
            *result = kServiceNotRegistered;
            return {};
        }
        *result = 0;
        return NewSession(it->second, service.c_str());
    }
    Handle Give(const Obj& obj) override {
        if (!obj) {
            return 0;
        }
        Handle handle = 0;
        if (NewHandle(&handle, std::static_pointer_cast<KObject>(obj)) != 0) {
            LOG_ERROR(Core_ARM11, "os: the game's handle table is full");
            return 0;
        }
        return handle;
    }
    Obj Take(Handle handle) override {
        return Get(handle);
    }
    u8* SharedData(const Obj& shared, u32* size) override {
        const auto block = As<KBlock>(std::static_pointer_cast<KObject>(shared), KObject::Kind::Block);
        return block ? space.BlockData(block->block, size) : nullptr;
    }
    void Signal(const Obj& event) override {
        if (const auto e = As<KEvent>(std::static_pointer_cast<KObject>(event), KObject::Kind::Event)) {
            SignalEvent(*e);
        }
    }
    void Clear(const Obj& event) override {
        if (const auto e = As<KEvent>(std::static_pointer_cast<KObject>(event), KObject::Kind::Event)) {
            e->signaled = false;
        }
    }
    void OnSignal(const Obj& event, std::function<void()> fn) override {
        if (const auto e = As<KEvent>(std::static_pointer_cast<KObject>(event), KObject::Kind::Event)) {
            e->notify = std::move(fn);
        }
    }
    u32 ProcessId() override {
        return space.ProcessId();
    }
    u64 TitleId() override {
        return p.title_id;
    }
    u64 Ticks() override {
        return m.Ticks();
    }
    void After(s64 ns, std::function<void()> fn) override {
        AfterTicks(NsToTicks(ns), std::move(fn));
    }
    void AfterTicks(s64 ticks, std::function<void()> fn) override {
        m.After(ticks, [fn = std::move(fn)](s64) { fn(); });
    }
    std::string UserDir() override {
        return m.UserDir();
    }
    Storage& Files() override {
        return p.files;
    }
    Gfx& Graphics() override {
        return p.graphics;
    }
    Audio& Sound() override {
        return p.sound;
    }
    Input& Controls() override {
        return p.controls;
    }
    Linker& Modules() override {
        return p.modules;
    }
    std::unique_ptr<Camera> NewCamera(int index) override {
        return p.new_camera(index);
    }
    bool CamerasChanged() override {
        return p.cameras_changed();
    }
    void SetLed3d(u8 state) override {
        if (p.pages) {
            p.pages->SetLed3d(state);
        } else {
            m.SetLed3d(state);
        }
    }
    void SetSlider3d(float value) override {
        if (p.pages) {
            p.pages->SetSlider3d(value);
        } else {
            m.SetSlider3d(value);
        }
    }
    u32 SetAppCpuLimit(u32 percent) override {
        if (percent <= cpu_percent_max) {
            cpu_percent = percent;
            UpdateLimiter();
        }
        return 0;
    }
    u32 AppCpuLimit(u32* percent) override {
        *percent = cpu_percent;
        return 0;
    }
    bool NewModel() override {
        return m.NewModel();
    }

    // ---- for the objects ----
    void Stop() {
        stop_asked = true;
        m.Stop();
    }
    /// A thread's priority follows the mutexes it holds: the best of its own and of whoever waits for them.
    void UpdatePriority(KThread* thread) {
        u32 best = thread->nominal;
        for (const auto& mutex : thread->held) {
            best = std::min(best, mutex->priority);
        }
        Boost(thread, best);
    }
    void WakeAll(Waitable& object);

private:
    struct CoreState {
        std::array<std::deque<KThread*>, kLowestPriority + 1> ready;
        std::shared_ptr<KThread> current;
        std::vector<std::shared_ptr<KThread>> threads; // every living thread of this core
    };

    template <typename T>
    static std::shared_ptr<T> As(const std::shared_ptr<KObject>& object, KObject::Kind kind) {
        return object && object->kind == kind ? std::static_pointer_cast<T>(object) : nullptr;
    }
    static std::shared_ptr<Waitable> AsWaitable(const std::shared_ptr<KObject>& object) {
        using Kind = KObject::Kind;
        if (object && (object->kind == Kind::Thread || object->kind == Kind::Event || object->kind == Kind::Mutex ||
                       object->kind == Kind::Semaphore)) {
            return std::static_pointer_cast<Waitable>(object);
        }
        return nullptr;
    }
    /// An object the game makes: it counts against the game's limit of its kind while it lives.
    template <typename T, typename... Args>
    std::shared_ptr<T> Counted(u32 resource, Args&&... args) {
        counts[resource]++;
        return std::shared_ptr<T>(new T(std::forward<Args>(args)...), [this, resource](T* object) {
            counts[resource]--;
            delete object;
        });
    }

    KThread* Cur() {
        return cores[m.RunningCore()].current.get();
    }
    /// A core's slice: its thread runs (or its clock just moves on), then the scheduler looks if anything asked.
    void RunCore(u32 core) {
        stop_asked = false;
        if (!cores[core].current) {
            m.Idle(core);
            stop_asked = true;
        } else {
            m.Run(core);
        }
        if (stop_asked) {
            stop_asked = false;
            Reschedule(core);
        }
    }

    // ---- handles: as the 3DS numbers them (the slot, and how often slots were given out) ----
    static constexpr u16 kHandles = 4096;
    u32 NewHandle(Handle* out, std::shared_ptr<KObject> object) {
        const u16 slot = next_free;
        if (slot >= kHandles) {
            return kOutOfHandles;
        }
        next_free = generations[slot];
        const u16 generation = next_generation++;
        if (next_generation >= (1 << 15)) {
            next_generation = 1;
        }
        generations[slot] = generation;
        objects[slot] = std::move(object);
        *out = generation | (static_cast<u32>(slot) << 15);
        return 0;
    }
    bool ValidHandle(Handle handle) const {
        const u32 slot = handle >> 15;
        return slot < kHandles && objects[slot] != nullptr && generations[slot] == (handle & 0x7FFF);
    }
    std::shared_ptr<KObject> Get(Handle handle) {
        if (handle == kCurrentThread) {
            return cores[m.RunningCore()].current;
        }
        if (handle == kCurrentProcess) {
            return process;
        }
        return ValidHandle(handle) ? objects[handle >> 15] : nullptr;
    }
    u32 CloseHandle(Handle handle) {
        if (!ValidHandle(handle)) {
            return kInvalidHandle;
        }
        const u16 slot = static_cast<u16>(handle >> 15);
        const std::shared_ptr<KObject> last = std::move(objects[slot]); // (it may end here, after the table is right)
        objects[slot] = nullptr;
        generations[slot] = next_free;
        next_free = slot;
        return 0;
    }

    // ---- who runs ----
    void MakeReady(KThread* thread) {
        cores[thread->core].ready[thread->priority].push_back(thread);
        thread->status = Status::Ready;
    }
    void Unready(KThread* thread, u32 priority) {
        auto& queue = cores[thread->core].ready[priority];
        queue.erase(std::remove(queue.begin(), queue.end(), thread), queue.end());
    }
    void Boost(KThread* thread, u32 priority) {
        if (thread->status == Status::Ready) {
            Unready(thread, thread->priority);
            cores[thread->core].ready[priority].push_back(thread);
        }
        thread->priority = priority;
    }
    /// The best ready thread of a core: any (below == 64), or only one better than priority `below`.
    KThread* PopReady(u32 core, u32 below) {
        for (u32 priority = 0; priority < below; priority++) {
            auto& queue = cores[core].ready[priority];
            if (!queue.empty()) {
                KThread* const thread = queue.front();
                queue.pop_front();
                return thread;
            }
        }
        return nullptr;
    }
    KThread* PopNext(u32 core) {
        KThread* const thread = cores[core].current.get();
        while (true) {
            KThread* next;
            if (thread && thread->status == Status::Running) {
                next = PopReady(core, thread->priority); // it has to be better than the running one
                if (!next) {
                    next = thread;
                }
            } else {
                next = PopReady(core, kLowestPriority + 1);
            }
            if (core == 1 && next && limiter.active && limiter.system_turn) { // not the game's turn on this core
                next->status = Status::WaitSleep;
                limiter.parked.push_back(Shared(next));
                continue;
            }
            return next;
        }
    }
    void Switch(u32 core, KThread* next) {
        CoreState& c = cores[core];
        KThread* const previous = c.current.get();
        m.ClearExclusive(core);
        if (previous) {
            m.Save(core, previous->regs);
            if (previous->status == Status::Running) { // it did not wait: something better came up
                c.ready[previous->priority].push_front(previous);
                previous->status = Status::Ready;
            }
        }
        if (!next) {
            c.current = nullptr;
            return;
        }
        if (next->status != Status::Ready) { // (cannot be: it came out of the ready queue or was the running one)
            LOG_ERROR(Core_ARM11, "os: thread {} was picked to run in state {}", next->id, static_cast<int>(next->status));
            return;
        }
        c.current = Shared(next);
        Unready(next, next->priority);
        next->status = Status::Running;
        m.Load(core, next->regs, next->tls);
    }
    static std::shared_ptr<KThread> Shared(KThread* thread) {
        return std::static_pointer_cast<KThread>(thread->shared_from_this());
    }

    /// A waiting thread becomes ready (at the back of its priority).
    void Resume(KThread* thread) {
        switch (thread->status) {
        case Status::Ready:   // (woken twice before it ran)
        case Status::Running:
        case Status::Dead:
            return;
        default:
            break;
        }
        thread->wake = KThread::Wake::None;
        thread->wake_arbiter.reset();
        thread->wait_serial++;
        MakeReady(thread);
        Stop();
    }
    /// The running thread's wait ends by itself after ns nanoseconds (-1: never).
    void WakeAfter(const std::shared_ptr<KThread>& thread, s64 ns) {
        if (ns == -1) {
            return;
        }
        m.After(NsToTicks(ns), [this, thread, serial = thread->wait_serial](s64) {
            if (thread->wait_serial != serial) {
                return; // that wait is over
            }
            if (thread->status == Status::WaitAny || thread->status == Status::WaitAll || thread->status == Status::WaitArbiter) {
                if (thread->wake == KThread::Wake::Result || thread->wake == KThread::Wake::ResultAndIndex) {
                    thread->regs.r[0] = kTimeout;
                } else if (thread->wake == KThread::Wake::Arbiter && thread->wake_arbiter) {
                    auto& list = thread->wake_arbiter->waiting;
                    list.erase(std::remove(list.begin(), list.end(), thread), list.end());
                }
                for (const auto& object : thread->wait_objects) {
                    object->RemoveWaiter(thread.get());
                }
                thread->wait_objects.clear();
            }
            Resume(thread.get());
        });
    }

    void SignalEvent(KEvent& event) {
        event.signaled = true;
        WakeAll(event);
        if (event.reset == Reset::Pulse) {
            event.signaled = false;
        }
    }

    void EndThread(const std::shared_ptr<KThread>& thread) {
        if (thread->status == Status::Ready) {
            Unready(thread.get(), thread->priority);
        }
        thread->status = Status::Dead;
        thread->wait_serial++;
        WakeAll(*thread); // whoever waits for its end
        for (const auto& object : thread->wait_objects) {
            object->RemoveWaiter(thread.get());
        }
        thread->wait_objects.clear();
        for (const auto& mutex : std::set<std::shared_ptr<KMutex>>(thread->held)) { // its mutexes are free again
            mutex->lock_count = 0;
            mutex->holder = nullptr;
            WakeAll(*mutex);
        }
        thread->held.clear();
        space.FreeTls(thread->tls);
        counts[2]--;
        auto& list = cores[thread->core].threads;
        list.erase(std::remove(list.begin(), list.end(), thread), list.end());
    }

    // ---- the second core's share ----
    void UpdateLimiter() {
        limiter.percent = cpu_percent;
        limiter.serial++; // (a tick under way no longer counts)
        if (limiter.percent == 0) {
            limiter.active = false;
            Unpark();
            return;
        }
        limiter.active = true;
        LimiterTurn(0);
    }
    void Unpark() {
        while (!limiter.parked.empty()) {
            const std::shared_ptr<KThread> thread = std::move(limiter.parked.front());
            limiter.parked.pop_front();
            if (thread->status == Status::WaitSleep) {
                Resume(thread.get());
            }
        }
    }
    void LimiterTurn(s64 late) {
        limiter.system_turn = !limiter.system_turn;
        constexpr s64 interval = NsToTicks(2000000);
        s64 next = static_cast<s64>(interval * (limiter.percent / 100.f));
        if (limiter.system_turn) {
            next = interval - next;
        }
        if (next > late) {
            next -= late;
        }
        if (cores.size() < 2) {
            return;
        }
        m.AfterOn(1, next, [this, serial = limiter.serial](s64 late_now) {
            if (serial != limiter.serial) {
                return;
            }
            Unpark();
            LimiterTurn(late_now);
        });
    }

    // ---- system calls ----
    u32 R(int n) {
        return m.Reg(n);
    }
    void Out(int n, u32 value) {
        m.SetReg(n, value);
    }
    /// Whether the game may have one more of a resource (2 threads, 3 events, 4 mutexes, ...).
    bool Room(u32 resource) {
        return counts[resource] < space.Limit(resource);
    }
    s64 LimitValue(u32 resource) {
        return resource == kCpuTime ? cpu_percent_max : space.Limit(resource);
    }
    s64 LimitUsed(u32 resource) {
        if (resource == kCpuTime) {
            return cpu_percent;
        }
        return resource >= 2 && resource <= 8 ? counts[resource] : space.LimitUsed(resource);
    }
    u32 Read32(u32 addr) {
        u32 v = 0;
        space.ReadBlock(addr, &v, 4);
        return v;
    }
    u32 CreateThread(Handle* out, u32 entry, u32 arg, u32 stack_top, u32 priority, s32 processor);
    u32 WaitOne(Handle handle, s64 ns);
    u32 WaitMany(s32* out, bool* out_set, u32 handles_addr, s32 count, bool all, s64 ns);
    u32 Arbitrate(Handle handle, u32 address, u32 type, s32 value, s64 ns);
    u32 SendRequest(Handle handle);
    u32 ReleaseMutex(Handle handle);
    u32 SetPriority(Handle handle, u32 priority);
    void Sleep(s64 ns);
    void EndProcess(const char* why);

    Parts p;
    Machine& m;
    Space& space;
    std::vector<CoreState> cores;
    std::map<std::string, std::shared_ptr<Service>> services;
    std::shared_ptr<KPlain> process, limit;
    std::array<std::shared_ptr<KObject>, kHandles> objects;
    std::array<u16, kHandles> generations{};
    u16 next_generation = 1, next_free = 0;
    u32 next_thread_id = 1;
    u32 default_core = 0;
    std::array<s64, 10> counts{}; // by resource: how many of its kind the game has
    u32 cpu_percent = 0, cpu_percent_max = 0;
    Limiter limiter;
    bool stop_asked = false; // something changed who should run: the scheduler looks after the slice
};

// ---- waiting ----

/// Wakes every thread waiting for the object that can have it now, best priority first (a thread waiting for all
/// of several objects only when all of them are free).
void Kern::WakeAll(Waitable& object) {
    while (true) {
        std::shared_ptr<KThread> best;
        u32 best_priority = kLowestPriority + 1;
        for (const auto& thread : object.waiters) {
            if (thread->priority >= best_priority || object.ShouldWait(thread.get())) {
                continue;
            }
            bool ready = true;
            if (thread->status == Status::WaitAll) {
                ready = std::none_of(thread->wait_objects.begin(), thread->wait_objects.end(),
                                     [&thread](const auto& o) { return o->ShouldWait(thread.get()); });
            }
            if (ready) {
                best = thread;
                best_priority = thread->priority;
            }
        }
        if (!best) {
            break;
        }
        if (best->status != Status::WaitAll) {
            object.Acquire(best.get());
        } else {
            for (const auto& o : best->wait_objects) {
                o->Acquire(best.get());
            }
        }
        if (best->wake == KThread::Wake::Result || best->wake == KThread::Wake::ResultAndIndex) {
            best->regs.r[0] = 0;
            if (best->wake == KThread::Wake::ResultAndIndex) { // which of its objects (the last, when it gave one twice)
                s32 index = -1;
                for (std::size_t i = 0; i < best->wait_objects.size(); i++) {
                    if (best->wait_objects[i].get() == &object) {
                        index = static_cast<s32>(i);
                    }
                }
                best->regs.r[1] = static_cast<u32>(index);
            }
        }
        const auto waited = best->wait_objects; // (removing changes the list)
        for (const auto& o : waited) {
            o->RemoveWaiter(best.get());
        }
        best->wait_objects.clear();
        Resume(best.get());
    }
    if (object.notify) {
        object.notify();
    }
}

void KMutex::Acquire(KThread* thread) {
    if (lock_count == 0) { // (a thread that has it already only counts one more)
        priority = thread->priority;
        thread->held.insert(Self());
        holder = std::static_pointer_cast<KThread>(thread->shared_from_this());
        k.UpdatePriority(thread);
        k.Stop();
    }
    lock_count++;
}

void KMutex::AddWaiter(const std::shared_ptr<KThread>& thread) {
    Waitable::AddWaiter(thread);
    thread->pending.insert(Self());
    UpdatePriority();
}

void KMutex::RemoveWaiter(KThread* thread) {
    Waitable::RemoveWaiter(thread);
    thread->pending.erase(Self());
    UpdatePriority();
}

/// The holder runs at the priority of the best thread waiting, so nothing in between keeps that one waiting longer.
void KMutex::UpdatePriority() {
    if (!holder) {
        return;
    }
    u32 best = kLowestPriority;
    for (const auto& waiter : waiters) {
        best = std::min(best, waiter->priority);
    }
    if (best != priority) {
        priority = best;
        k.UpdatePriority(holder.get());
    }
}

// ---- the system calls ----

u32 Kern::CreateThread(Handle* out, u32 entry, u32 arg, u32 stack_top, u32 priority, s32 processor) {
    if (priority > kLowestPriority) {
        return kOutOfRange;
    }
    if (static_cast<u32>(space.Limit(0)) > priority) { // (the game may not make threads better than its limit)
        return kNotAuthorized;
    }
    if (processor == -2) {
        processor = static_cast<s32>(default_core); // "where the game's file says"
    } else if (processor == -1) {
        processor = 0; // "any"
    }
    if (processor < 0 || static_cast<u32>(processor) >= cores.size()) {
        return kOutOfRange;
    }
    if (!Room(2)) {
        return kOutOfThreads;
    }
    if (!space.Valid(entry)) {
        return kInvalidEntry;
    }
    const u32 tls = space.NewTls();
    if (!tls) {
        return kNoRoomForBlock;
    }
    auto thread = std::make_shared<KThread>();
    thread->id = next_thread_id++;
    thread->core = static_cast<u32>(processor);
    thread->nominal = thread->priority = priority;
    thread->tls = tls;
    thread->regs.r[0] = arg;
    thread->regs.r[13] = stack_top;
    thread->regs.r[15] = entry;
    thread->regs.cpsr = 0x10 | ((entry & 1) << 5); // user mode; Thumb when the entry is odd
    thread->regs.fpscr = 0x03C00000;               // default NaN, flush to zero, round toward zero
    if (thread->core != 0) { // (the recompiled code runs on core 0 only: who else is asked for)
        LOG_INFO(Core_ARM11, "os: thread {} made on core {} (entry {:08x}, priority {})", thread->id, thread->core, entry,
                 priority);
    }
    cores[thread->core].threads.push_back(thread);
    MakeReady(thread.get());
    counts[2]++;
    Stop();
    return NewHandle(out, thread);
}

u32 Kern::SetPriority(Handle handle, u32 priority) {
    if (priority > kLowestPriority) {
        return kOutOfRange;
    }
    const auto thread = As<KThread>(Get(handle), KObject::Kind::Thread);
    if (!thread) {
        return kInvalidHandle;
    }
    if (static_cast<u32>(space.Limit(0)) > priority) {
        return kNotAuthorized;
    }
    if (thread->status == Status::Ready) {
        Unready(thread.get(), thread->priority);
        cores[thread->core].ready[priority].push_back(thread.get());
    }
    thread->nominal = thread->priority = priority;
    UpdatePriority(thread.get());
    for (const auto& mutex : std::set<std::shared_ptr<KMutex>>(thread->pending)) {
        mutex->UpdatePriority();
    }
    Stop();
    return 0;
}

void Kern::Sleep(s64 ns) {
    const std::shared_ptr<KThread> thread = cores[m.RunningCore()].current;
    if (ns == 0) { // "let the others run": nothing to do when nobody is ready
        const auto& ready = cores[thread->core].ready;
        if (std::all_of(ready.begin(), ready.end(), [](const auto& queue) { return queue.empty(); })) {
            return;
        }
    }
    thread->status = Status::WaitSleep;
    WakeAfter(thread, ns);
    Stop();
}

u32 Kern::WaitOne(Handle handle, s64 ns) {
    const auto object = AsWaitable(Get(handle));
    const std::shared_ptr<KThread> thread = cores[m.RunningCore()].current;
    if (!object) {
        return kInvalidHandle;
    }
    if (!object->ShouldWait(thread.get())) {
        object->Acquire(thread.get());
        return 0;
    }
    if (ns == 0) {
        return kTimeout;
    }
    thread->wait_objects = {object};
    object->AddWaiter(thread);
    thread->status = Status::WaitAny;
    thread->wake = KThread::Wake::Result;
    WakeAfter(thread, ns);
    Stop();
    return kTimeout; // (what it answers when nothing signals it in time; a signal puts "fine" there)
}

u32 Kern::WaitMany(s32* out, bool* out_set, u32 handles_addr, s32 count, bool all, s64 ns) {
    const std::shared_ptr<KThread> thread = cores[m.RunningCore()].current;
    if (!space.Valid(handles_addr)) {
        return kInvalidPointer;
    }
    if (count < 0) {
        return kOutOfRange;
    }
    std::vector<std::shared_ptr<Waitable>> objects(count);
    for (s32 i = 0; i < count; i++) {
        objects[i] = AsWaitable(Get(Read32(handles_addr + 4 * i)));
        if (!objects[i]) {
            return kInvalidHandle;
        }
    }
    if (all) {
        if (std::all_of(objects.begin(), objects.end(), [&](const auto& o) { return !o->ShouldWait(thread.get()); })) {
            for (const auto& o : objects) {
                o->Acquire(thread.get());
            }
            return 0; // (which object is not told in this case)
        }
        if (ns == 0) {
            return kTimeout;
        }
        thread->status = Status::WaitAll;
        for (const auto& o : objects) {
            o->AddWaiter(thread);
        }
        thread->wait_objects = std::move(objects);
        thread->wake = KThread::Wake::Result;
        WakeAfter(thread, ns);
        Stop();
        *out = -1;
        *out_set = true;
        return kTimeout;
    }
    const auto free = std::find_if(objects.begin(), objects.end(), [&](const auto& o) { return !o->ShouldWait(thread.get()); });
    if (free != objects.end()) {
        (*free)->Acquire(thread.get());
        *out = static_cast<s32>(free - objects.begin());
        *out_set = true;
        return 0;
    }
    if (ns == 0) {
        return kTimeout;
    }
    thread->status = Status::WaitAny;
    for (const auto& o : objects) {
        o->AddWaiter(thread);
    }
    thread->wait_objects = std::move(objects); // (no handles and no timeout: it waits for ever, as on a 3DS)
    thread->wake = KThread::Wake::ResultAndIndex;
    WakeAfter(thread, ns);
    Stop();
    *out = -1;
    *out_set = true;
    return kTimeout;
}

/// The address arbiter: threads wait on an address of the game's memory until another thread signals that address
/// (what the game's own locks and condition variables are built on).
u32 Kern::Arbitrate(Handle handle, u32 address, u32 type, s32 value, s64 ns) {
    const auto arbiter = As<KArbiter>(Get(handle), KObject::Kind::Arbiter);
    if (!arbiter) {
        return kInvalidHandle;
    }
    const std::shared_ptr<KThread> thread = cores[m.RunningCore()].current;
    const auto wait = [&](bool timed) {
        if (timed) {
            thread->wake = KThread::Wake::Arbiter;
            thread->wake_arbiter = arbiter;
            WakeAfter(thread, ns);
        }
        thread->wait_address = address;
        thread->status = Status::WaitArbiter;
        arbiter->waiting.push_back(thread);
    };
    switch (type) {
    case 0: { // signal: wake `value` threads waiting on the address, best priority first (negative: all of them)
        auto& list = arbiter->waiting;
        u32 woken = 0;
        if (value < 0) {
            const auto first = std::stable_partition(list.begin(), list.end(), [address](const auto& t) { return t->wait_address != address; });
            const std::vector<std::shared_ptr<KThread>> wake(first, list.end());
            list.erase(first, list.end());
            for (const auto& t : wake) {
                Resume(t.get());
            }
            woken = static_cast<u32>(wake.size());
        } else {
            for (s32 i = 0; i < value; i++) {
                const auto first = std::stable_partition(list.begin(), list.end(), [address](const auto& t) { return t->wait_address != address; });
                const auto best = std::min_element(first, list.end(), [](const auto& a, const auto& b) { return a->priority < b->priority; });
                if (best == list.end()) {
                    continue;
                }
                const std::shared_ptr<KThread> t = *best;
                list.erase(best);
                Resume(t.get());
                woken++;
            }
        }
        if (woken == 0 && thread->priority >= 49) { // (a low thread that keeps signalling nobody pays for it)
            m.AddTicks(1614);
        }
        break;
    }
    case 1: // wait if the value there is less than `value`
        if (static_cast<s32>(Read32(address)) < value) {
            wait(false);
        }
        break;
    case 3: // ... for at most ns
        if (static_cast<s32>(Read32(address)) < value) {
            wait(true);
        }
        break;
    case 2:   // take one off the value there and wait, if it is less than `value`
    case 4: { // ... for at most ns
        const s32 now = static_cast<s32>(Read32(address));
        if (now < value) {
            const u32 less = static_cast<u32>(now - 1);
            space.WriteBlock(address, &less, 4);
            wait(type == 4);
        }
        break;
    }
    default:
        LOG_ERROR(Core_ARM11, "os: ArbitrateAddress type {}", type);
        return kInvalidEnumValueFnd;
    }
    Stop();
    return type == 3 || type == 4 ? kTimeout : 0; // (the timed ones answer "timeout" whatever happens)
}

/// A request to a service: answered at once in the thread's command buffer; the thread then sleeps as long as a
/// request takes on a 3DS, which lets the other threads run.
u32 Kern::SendRequest(Handle handle) {
    const auto session = As<KSession>(Get(handle), KObject::Kind::Session);
    if (!session) {
        return kInvalidHandle;
    }
    Stop();
    const std::shared_ptr<KThread> thread = cores[m.RunningCore()].current;
    u32* const cmd = reinterpret_cast<u32*>(space.Mem(thread->tls + 0x80));
    if (cmd) {
        const bool census = ::Core::OsCensusOn();
        if (census) {
            ::Core::OsCensusRequest(session->name, cmd);
        }
        Request r{*this, cmd, cmd + 0x40, session.get()};
        session->service->Handle(r);
        if (census) {
            ::Core::OsCensusAnswer(session->name, cmd, false, 0);
        }
    }
    if (thread->status == Status::Running) {
        thread->status = Status::WaitRequest;
        WakeAfter(thread, kRequestNs);
    }
    return 0;
}

u32 Kern::ReleaseMutex(Handle handle) {
    const auto mutex = As<KMutex>(Get(handle), KObject::Kind::Mutex);
    if (!mutex) {
        return kInvalidHandle;
    }
    KThread* const thread = Cur();
    if (thread != mutex->holder.get()) {
        return kWrongLockingThread;
    }
    if (mutex->lock_count <= 0) {
        return kInvalidResultValue;
    }
    if (--mutex->lock_count == 0) {
        thread->held.erase(mutex);
        UpdatePriority(thread);
        mutex->holder = nullptr;
        WakeAll(*mutex);
        Stop();
    }
    return 0;
}

void Kern::EndProcess(const char* why) {
    LOG_CRITICAL(Core_ARM11, "os: {}: every thread of the game ends here", why);
    for (CoreState& core : cores) {
        for (const auto& thread : std::vector<std::shared_ptr<KThread>>(core.threads)) {
            EndThread(thread);
        }
    }
    Stop();
}

void Kern::Svc(u32 number) {
    ::Core::OsCensusSvc(number);
    // (the trace: the calls about memory, with what went in and what came out)
    const bool traced = ::Core::OsCensusOn() && (number == 0x01 || number == 0x02 || number == 0x1E || number == 0x1F ||
                                                 number == 0x20 || number == 0x2B);
    u32 before[6]{};
    struct Trace {
        Kern& k;
        u32 number;
        const u32* before;
        bool on;
        ~Trace() {
            if (on) {
                const u32 after[6] = {k.R(0), k.R(1), k.R(2), k.R(3), k.R(4), k.R(5)};
                ::Core::OsCensusSvcResult(number, before, after);
            }
        }
    } trace{*this, number, before, traced};
    if (traced) {
        for (int i = 0; i < 6; i++) {
            before[i] = R(i);
        }
    }
    // What each call costs in CPU ticks (measured on a 3DS; the emulator's table)
    static constexpr struct {
        u8 number;
        u16 ticks;
    } kCost[] = {{0x08, 5214}, {0x0A, 946},  {0x0B, 616},  {0x0C, 1812}, {0x14, 1324}, {0x16, 2713}, {0x17, 4329},
                 {0x18, 3285}, {0x19, 1389}, {0x1B, 5163}, {0x22, 5664}, {0x23, 2937}, {0x24, 4005}, {0x25, 6918},
                 {0x28, 340},  {0x2B, 1510}, {0x32, 5825}, {0x37, 677}};
    u32 cost = 1000;
    for (const auto& c : kCost) {
        if (c.number == number) {
            cost = c.ticks;
        }
    }
    using Kind = KObject::Kind;
    const auto ns64 = [this](int low, int high) { return static_cast<s64>(R(low) | static_cast<u64>(R(high)) << 32); };
    const auto give = [this](std::shared_ptr<KObject> object) { // -> r0 the result, r1 the new handle
        Handle handle = 0;
        const u32 result = NewHandle(&handle, std::move(object));
        Out(0, result);
        Out(1, handle);
    };
    const auto out_of = [](u32 description) { return Res(description, 6, 3, 25); }; // "the game has too many of those"
    const auto plain_perm = [](u32 p) { return p <= 3 || p == 0x10000000; };          // none, read, write, both, "don't care"

    switch (number) {
    case 0x01: { // ControlMemory (r0 what, r1 / r2 addresses, r3 size, r4 permissions) -> r1 the address
        m.AddTicks(cost);
        u32 addr = 0;
        const u32 result = space.Control(&addr, R(1), R(2), R(3), R(0), R(4));
        Out(0, result);
        Out(1, addr);
        break;
    }
    case 0x02: { // QueryMemory (r2 an address) -> r1.. the area around it: base, size, permission, state; r5 flags
        m.AddTicks(cost);
        Space::Area area;
        const u32 result = space.Query(R(2), &area);
        Out(0, result);
        Out(1, area.base);
        Out(2, area.size);
        Out(3, area.permission);
        Out(4, area.state);
        Out(5, 0);
        break;
    }
    case 0x03: // ExitProcess
        m.AddTicks(cost);
        EndProcess("the game ended itself (ExitProcess)");
        break;
    case 0x08: { // CreateThread (r0 priority, r1 entry, r2 its argument, r3 the top of its stack, r4 which core)
        m.AddTicks(cost);
        Handle handle = 0;
        const u32 result = CreateThread(&handle, R(1), R(2), R(3), R(0), static_cast<s32>(R(4)));
        Out(0, result);
        Out(1, handle);
        break;
    }
    case 0x09: // ExitThread
        m.AddTicks(cost);
        EndThread(cores[m.RunningCore()].current);
        Stop();
        break;
    case 0x0A: // SleepThread (r0, r1 nanoseconds)
        m.AddTicks(cost);
        Sleep(ns64(0, 1));
        break;
    case 0x0B: { // GetThreadPriority (r1 thread) -> r1
        m.AddTicks(cost);
        const auto thread = As<KThread>(Get(R(1)), Kind::Thread);
        Out(0, thread ? 0 : kInvalidHandle);
        if (thread) {
            Out(1, thread->priority);
        }
        break;
    }
    case 0x0C: // SetThreadPriority (r0 thread, r1 priority)
        m.AddTicks(cost);
        Out(0, SetPriority(R(0), R(1)));
        break;
    case 0x13: { // CreateMutex (r1 locked at once)
        m.AddTicks(cost);
        if (!Room(4)) {
            Out(0, out_of(13));
            break;
        }
        auto mutex = Counted<KMutex>(4, *this);
        if (R(1) != 0) {
            mutex->Acquire(Cur());
        }
        give(std::move(mutex));
        break;
    }
    case 0x14: // ReleaseMutex (r0)
        m.AddTicks(cost);
        Out(0, ReleaseMutex(R(0)));
        break;
    case 0x15: { // CreateSemaphore (r1 how many are free, r2 at most)
        m.AddTicks(cost);
        const s32 initial = static_cast<s32>(R(1)), max = static_cast<s32>(R(2));
        if (!Room(5)) {
            Out(0, out_of(14));
        } else if (initial > max) {
            Out(0, kInvalidCombinationKernel);
        } else {
            auto semaphore = Counted<KSemaphore>(5);
            semaphore->available = initial;
            semaphore->max = max;
            give(std::move(semaphore));
        }
        break;
    }
    case 0x16: { // ReleaseSemaphore (r1 semaphore, r2 how many) -> r1 how many were free before
        m.AddTicks(cost);
        const auto semaphore = As<KSemaphore>(Get(R(1)), Kind::Semaphore);
        const s32 release = static_cast<s32>(R(2));
        if (!semaphore) {
            Out(0, kInvalidHandle);
        } else if (semaphore->max < release + semaphore->available) {
            Out(0, Res(1021, 1, 7, 27));
        } else {
            const s32 before = semaphore->available;
            semaphore->available += release;
            WakeAll(*semaphore);
            Out(0, 0);
            Out(1, static_cast<u32>(before));
        }
        break;
    }
    case 0x17: { // CreateEvent (r1: 0 one waiter takes it, 1 it stays until cleared, 2 a pulse)
        m.AddTicks(cost);
        if (!Room(3)) {
            Out(0, out_of(15));
            break;
        }
        const u32 type = R(1);
        give(Counted<KEvent>(3, type == 0 ? Reset::OneShot : type == 1 ? Reset::Sticky : Reset::Pulse));
        break;
    }
    case 0x18: { // SignalEvent (r0)
        m.AddTicks(cost);
        const auto event = As<KEvent>(Get(R(0)), Kind::Event);
        if (event) {
            SignalEvent(*event);
        }
        Out(0, event ? 0 : kInvalidHandle);
        break;
    }
    case 0x19: { // ClearEvent (r0)
        m.AddTicks(cost);
        const auto event = As<KEvent>(Get(R(0)), Kind::Event);
        if (event) {
            event->signaled = false;
        }
        Out(0, event ? 0 : kInvalidHandle);
        break;
    }
    case 0x1E: { // CreateMemoryBlock (r1 address or 0, r2 size, r3 the game's permission, r0 everyone else's)
        m.AddTicks(cost);
        const u32 addr = R(1), size = R(2), mine = R(3), others = R(0);
        if (size & 0xFFF) {
            Out(0, kMisalignedSize);
        } else if (!plain_perm(mine) || !plain_perm(others)) {
            Out(0, kInvalidCombination);
        } else if (addr != 0 && (addr < 0x00100000 || addr + size > 0x14000000)) {
            Out(0, kInvalidAddress);
        } else if (!Room(7)) {
            Out(0, out_of(11));
        } else {
            u32 result = 0;
            Obj block = space.NewBlock(true, size, mine, others, addr, "the game's", nullptr, &result);
            if (!block) {
                Out(0, result);
            } else {
                give(Counted<KBlock>(7, std::move(block)));
            }
        }
        break;
    }
    case 0x1F: { // MapMemoryBlock (r0 block, r1 address, r2 the game's permission, r3 everyone else's)
        m.AddTicks(cost);
        const auto block = As<KBlock>(Get(R(0)), Kind::Block);
        const u32 perm = R(2);
        if (!block) {
            Out(0, kInvalidHandle);
        } else if (!((perm >= 1 && perm <= 7) || perm == 0x10000000)) {
            Out(0, kInvalidCombination);
        } else {
            Out(0, space.MapBlock(block->block, R(1), perm, R(3)));
        }
        break;
    }
    case 0x20: { // UnmapMemoryBlock (r0 block, r1 address)
        m.AddTicks(cost);
        const auto block = As<KBlock>(Get(R(0)), Kind::Block);
        Out(0, block ? space.UnmapBlock(block->block, R(1)) : kInvalidHandle);
        break;
    }
    case 0x21: // CreateAddressArbiter
        m.AddTicks(cost);
        if (!Room(8)) {
            Out(0, out_of(51));
        } else {
            give(Counted<KArbiter>(8));
        }
        break;
    case 0x22: // ArbitrateAddress (r0 arbiter, r1 address, r2 what, r3 value, r4 / r5 nanoseconds)
        m.AddTicks(cost);
        Out(0, Arbitrate(R(0), R(1), R(2), static_cast<s32>(R(3)), ns64(4, 5)));
        break;
    case 0x23: // CloseHandle (r0)
        m.AddTicks(cost);
        Out(0, CloseHandle(R(0)));
        break;
    case 0x24: // WaitSynchronization1 (r0 object, r2 / r3 nanoseconds)
        m.AddTicks(cost);
        Out(0, WaitOne(R(0), ns64(2, 3)));
        break;
    case 0x25: { // WaitSynchronizationN (r1 handles, r2 how many, r3 all of them, r0 / r4 nanoseconds) -> r1 which
        m.AddTicks(cost);
        s32 index = 0;
        bool set = false;
        const u32 result = WaitMany(&index, &set, R(1), static_cast<s32>(R(2)), R(3) != 0, ns64(0, 4));
        Out(0, result);
        if (set) {
            Out(1, static_cast<u32>(index));
        }
        break;
    }
    case 0x27: { // DuplicateHandle (r1)
        m.AddTicks(cost);
        auto object = Get(R(1));
        if (!object) {
            Out(0, kInvalidHandle);
        } else {
            give(std::move(object));
        }
        break;
    }
    case 0x28: { // GetSystemTick -> r0 / r1
        m.AddTicks(cost);
        const u64 ticks = m.Ticks();
        Out(0, static_cast<u32>(ticks));
        Out(1, static_cast<u32>(ticks >> 32));
        break;
    }
    case 0x2B: { // GetProcessInfo (r1 process, r2 what) -> r1 / r2
        m.AddTicks(cost);
        if (!As<KPlain>(Get(R(1)), Kind::Process)) {
            Out(0, kInvalidHandle);
            break;
        }
        s64 value = 0;
        const u32 result = space.ProcessInfo(R(2), &value);
        Out(0, result);
        Out(1, static_cast<u32>(value));
        Out(2, static_cast<u32>(static_cast<u64>(value) >> 32));
        break;
    }
    case 0x2D: { // ConnectToPort (r1 its name): the one port the game knows by name is the service manager's
        m.AddTicks(cost);
        const u32 addr = R(1);
        if (!space.Valid(addr)) {
            Out(0, kNotFound);
            break;
        }
        std::string name;
        for (u32 i = 0; i < 12; i++) {
            char c = 0;
            space.ReadBlock(addr + i, &c, 1);
            if (!c) {
                break;
            }
            name += c;
        }
        if (name.size() > 11) {
            Out(0, kPortNameTooLong);
            break;
        }
        u32 result = 0;
        Obj session = name == "srv:" ? Connect(name, &result) : Obj{};
        if (!session) {
            LOG_ERROR(Core_ARM11, "os: the game connects to port \"{}\", which the recomp does not have", name);
            Out(0, kNotFound);
        } else {
            give(std::static_pointer_cast<KObject>(session));
        }
        break;
    }
    case 0x32: // SendSyncRequest (r0 session)
        m.AddTicks(cost);
        Out(0, SendRequest(R(0)));
        break;
    case 0x35: // GetProcessId (r1 process) -> r1
        m.AddTicks(cost);
        if (As<KPlain>(Get(R(1)), Kind::Process)) {
            Out(0, 0);
            Out(1, space.ProcessId());
        } else {
            Out(0, kInvalidHandle);
        }
        break;
    case 0x37: { // GetThreadId (r1 thread) -> r1
        m.AddTicks(cost);
        const auto thread = As<KThread>(Get(R(1)), Kind::Thread);
        Out(0, thread ? 0 : kInvalidHandle);
        if (thread) {
            Out(1, thread->id);
        }
        break;
    }
    case 0x38: // GetResourceLimit (r1 process) -> r1 a handle to what the game may use
        m.AddTicks(cost);
        if (As<KPlain>(Get(R(1)), Kind::Process)) {
            give(limit);
        } else {
            Out(0, kInvalidHandle);
        }
        break;
    case 0x39:   // GetResourceLimitLimitValues (r0 where to, r1 the limit, r2 which resources, r3 how many)
    case 0x3A: { // GetResourceLimitCurrentValues
        m.AddTicks(cost);
        if (!As<KPlain>(Get(R(1)), Kind::Limit)) {
            Out(0, kInvalidHandle);
            break;
        }
        const u32 values = R(0), names = R(2), count = R(3);
        for (u32 i = 0; i < count; i++) {
            const u32 name = Read32(names + 4 * i);
            const s64 value = name > 9 ? 0 : number == 0x39 ? LimitValue(name) : LimitUsed(name);
            space.WriteBlock(values + 8 * i, &value, 8);
        }
        Out(0, 0);
        break;
    }
    case 0x3C: { // Break: the game found itself in a state it cannot go on from
        m.AddTicks(cost);
        LOG_CRITICAL(Core_ARM11, "os: the game stopped itself (Break, reason {}; lr {:08X}): its thread {} waits for ever",
                     R(0), R(14), Cur() ? Cur()->id : 0);
        if (KThread* const thread = Cur()) {
            thread->status = Status::WaitSleep;
            Stop();
        }
        break;
    }
    case 0x3D: { // OutputDebugString (r0 text, r1 length)
        m.AddTicks(cost);
        const u32 length = std::min<u32>(R(1), 1024);
        std::string text(length, '\0');
        if (length) {
            space.ReadBlock(R(0), text.data(), length);
        }
        LOG_INFO(Core_ARM11, "os: the game says: {}", text);
        break;
    }
    default: {
        static std::set<u32> told;
        if (told.insert(number).second) {
            LOG_ERROR(Core_ARM11, "os: the kernel has no system call {:02X} yet (r0-r3 {:08X} {:08X} {:08X} {:08X}, lr {:08X})",
                      number, R(0), R(1), R(2), R(3), R(14));
        }
        break;
    }
    }
}

} // namespace

std::unique_ptr<OwnKernel> MakeKernel(const Parts& parts) {
    return std::make_unique<Kern>(parts);
}

} // namespace Os
