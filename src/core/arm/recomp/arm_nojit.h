// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include "common/logging/log.h"
#include "core/arm/arm_interface.h"

/// The recompiled game runs without a JIT (2026-11-21, step 1 of leaving the emulator: a 17-minute play session with
/// every core on the recompiled code left log/jit_calls.txt empty; the emulator's JIT glue, arm/dynarmic, was deleted
/// with step 2). ARM_Recomp's "jit" member is the stand-in below. The last build with the JIT is kept as a reference
/// in D:/acnl-recomp/work/jit_reference; its source state is checkpoint 23 (work/checkpoints).

namespace Core {

/// What ARM_Recomp uses of ARM_Dynarmic, with nothing behind it: registers go in and out unchanged, and a run only
/// says (loudly) that code without a recompiled copy was asked for, and comes back as if the call had returned.
class ARM_NoJit {
public:
    using ThreadContext = ARM_Interface::ThreadContext;

    template <class... A>
    explicit ARM_NoJit(A&&...) {}

    void Run() {
        static int told = 0;
        if (told < 20) {
            told++;
            LOG_CRITICAL(Core_ARM11,
                         "recomp: code at {:08x} has no recompiled copy and this build has no JIT (lr {:08x}): the call "
                         "is skipped",
                         ctx.cpu_registers[15], ctx.cpu_registers[14]);
        }
        trap = true;
    }
    void Step() {
        Run();
    }
    bool TakeTrapHit() {
        const bool t = trap;
        trap = false;
        return t;
    }
    u32 TakeHandoff() {
        return 0;
    }
    bool TakeExceptionRaised() {
        return false;
    }
    void SetReturnTrap(u32) {}
    template <class F>
    void SetHandoff(F&&) {}
    void ClearInstructionCache() {}
    void InvalidateCacheRange(u32, std::size_t) {}
    void ClearExclusiveState() {}
    void PrepareReschedule() {}
    template <class T>
    void SetPageTable(const T&) {}

    void LoadContext(const ThreadContext& c) {
        ctx = c;
    }
    void SaveContext(ThreadContext& c) {
        c = ctx;
    }
    template <class R>
    void SetCP15Register(R, u32) {}
    template <class R>
    u32 GetCP15Register(R) const {
        return 0;
    }
    void SetPC(u32 v) {
        ctx.cpu_registers[15] = v;
    }
    u32 GetPC() const {
        return ctx.cpu_registers[15];
    }
    u32 GetReg(int i) const {
        return ctx.cpu_registers[i];
    }
    void SetReg(int i, u32 v) {
        ctx.cpu_registers[i] = v;
    }
    u32 GetVFPReg(int i) const {
        return ctx.fpu_registers[i];
    }
    void SetVFPReg(int i, u32 v) {
        ctx.fpu_registers[i] = v;
    }
    template <class R>
    u32 GetVFPSystemReg(R) const {
        return 0;
    }
    template <class R>
    void SetVFPSystemReg(R, u32) {}
    u32 GetCPSR() const {
        return ctx.cpsr;
    }
    void SetCPSR(u32 v) {
        ctx.cpsr = v;
    }

private:
    ThreadContext ctx{};
    bool trap = false;
};

} // namespace Core
