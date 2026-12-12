// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <chrono>
#include <condition_variable>
#include <csetjmp>
#include <memory>
#include <mutex>
#include <thread>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include "core/arm/arm_interface.h"

#ifndef RECOMP_FASTMEM
#define RECOMP_FASTMEM // the same memory access as the recompiled code: page table first, rt_mem_* for the rest
#endif
extern "C" {
#include "core/arm/recomp/recomp.h"
}

namespace Os {
class Mem;
struct PageTable;
} // namespace Os

#include "core/arm/recomp/arm_nojit.h"

namespace Core {

using JitCore = ARM_NoJit; // (arm_nojit.h: there is no JIT; this stands where it was)
class System;

/**
 * A CPU core whose game code was recompiled ahead of time into native functions (see recomp/armrecomp.py in the
 * project). Everything else (code that was not recompiled, or that no longer matches what was) runs on a dynarmic
 * core it owns, the way the plain JIT core would.
 *
 * Each guest thread runs on a fiber of its own (recomp_fiber.h), because a thread can stop in the middle of a
 * recompiled function (a svc that blocks, the end of a time slice) and has to continue from there later. The fibers
 * belong to the emulator thread: Run() switches to the current guest thread's fiber, which switches back when it
 * asks for something the kernel or the JIT has to do. Memory that is not plain RAM is read right on the fiber.
 */
class ARM_Recomp final : public ARM_Interface {
public:
    ARM_Recomp(Core::System& system, Os::Mem& memory, u32 core_id,
               std::shared_ptr<::Os::Clock::Timer> timer);
    ~ARM_Recomp() override;

    void Run() override;
    void Step() override;

    void SetPC(u32 addr) override;
    u32 GetPC() const override;
    u32 GetReg(int index) const override;
    void SetReg(int index, u32 value) override;
    u32 GetVFPReg(int index) const override;
    void SetVFPReg(int index, u32 value) override;
    u32 GetVFPSystemReg(VFPSystemRegister reg) const override;
    void SetVFPSystemReg(VFPSystemRegister reg, u32 value) override;
    u32 GetCPSR() const override;
    void SetCPSR(u32 cpsr) override;
    u32 GetCP15Register(CP15Register reg) const override;
    void SetCP15Register(CP15Register reg, u32 value) override;

    void SaveContext(ThreadContext& ctx) override;
    void LoadContext(const ThreadContext& ctx) override;

    void PrepareReschedule() override;

    void ClearInstructionCache() override;
    void InvalidateCacheRange(u32 start_address, std::size_t length) override;
    void ClearExclusiveState() override;
    void SetPageTable(const std::shared_ptr<Os::PageTable>& page_table) override;

    bool HasSingleInstructionBreakAccuracy() override {
        return false;
    }

    /// What a guest thread asks of the emulator thread. Returned: a recompiled function the JIT handed over to
    /// (ARM_Dynarmic::SetHandoff) returned, the JIT carries on from its return address (ctx.r[15]).
    enum class Request { None, Yield, Svc, Call, Read, Write, Unimpl, Exit, Returned };

    /// How a run of the JIT ended.
    enum class Fallback { Returned, Stopped, Handoff };

    struct GuestThread;

    /// Called on a guest thread by the runtime (recompiled code): stop and let the emulator thread do `req`.
    void Ask(GuestThread& g, Request req);

    /// The game's module loader (ldr:ro) loaded module `name` with its file at cro_address / unloaded it: its
    /// recompiled functions are checked against the code there and used, or no longer.
    void ModuleLoaded(const std::string& name, u32 cro_address);
    void ModuleUnloaded(const std::string& name);

    /// Memory that is not plain RAM (the page table has no pointer for it), for the runtime's slow path. Guest fibers
    /// run on the emulator thread, so this is done right away.
    u32 SlowRead(u32 addr, u32 size);
    void SlowWrite(u32 addr, u32 size, u32 value);

protected:
    std::shared_ptr<Os::PageTable> GetPageTable() const override;

private:
    GuestThread& Current() const;
    GuestThread* ThreadFor(u32 tls, bool create);
    void Resume(GuestThread& g);
    Fallback RunFallback(GuestThread& g);
    void LoadInto(GuestThread& g, const ThreadContext& ctx);
    void VerifyImage();
    void GuestMain(GuestThread* g);
    static void FiberEntry(void* guest_thread);
    void EndThread(GuestThread& g);

    Core::System& system;
    Os::Mem& memory;
    std::unique_ptr<JitCore> jit;                   // code that was not recompiled (or the stand-in: arm_nojit.h)
    std::shared_ptr<Os::PageTable> page_table;

    std::unordered_map<u32, std::unique_ptr<GuestThread>> threads; // by TLS address
    GuestThread* current = nullptr;
    std::unique_ptr<GuestThread> idle;              // registers when no guest thread is current
    ThreadContext pending{};
    bool has_pending = false;
    bool reschedule = false;
    bool verified = false;
    bool enabled = false;                           // some recompiled code matches the loaded game
    bool jit_active = false;                        // inside jit->Run(): the kernel's svc reads its registers
    void* main_fiber = nullptr;                     // the emulator thread, as a fiber (RecompFiber)
    u32 cp15_uprw = 0;
};

/// One guest thread: its registers and the fiber its recompiled code runs on.
struct ARM_Recomp::GuestThread {
    Ctx ctx{};
    ARM_Recomp* owner = nullptr;
    u32 tls = 0;
    u32 entry = 0;
    u32 fpexc = 0;
    void* fiber = nullptr;          // RecompFiber handle, made when it first runs
    bool started = false;
    bool in_jit = false;            // it carries on in the JIT: its fiber stack is not used any more
    bool thumb = false;             // its CPSR T bit while the JIT runs it
    Request req = Request::None;
    int depth = 0;                  // Ask() nesting on its fiber (diagnostics)
    std::chrono::steady_clock::time_point woke; // when its fiber got the CPU (profiling)
    std::vector<std::pair<u32, u32>> handoffs; // (function, sp) of each handoff still running, to check its return
    u32 enter = 0;                  // set by the emulator thread: run this recompiled function, then ask Returned
    u32 arg0 = 0, arg1 = 0, arg2 = 0;
    u32 result = 0;
};

} // namespace Core
