// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include "core/arm/recomp/recomp_fiber.h"

#ifdef _WIN32
#include <windows.h>

namespace Core::RecompFiber {

// FIBER_FLAG_FLOAT_SWITCH: each fiber keeps its own floating point control state (the guest's rounding mode must not
// leak into the emulator, and the other way round).

Handle ThisThread() {
    if (IsThreadAFiber()) {
        return GetCurrentFiber();
    }
    return ConvertThreadToFiberEx(nullptr, FIBER_FLAG_FLOAT_SWITCH);
}

Handle Create(void (*fn)(void*), void* arg, std::size_t stack_size) {
    return CreateFiberEx(64 * 1024, stack_size, FIBER_FLAG_FLOAT_SWITCH, reinterpret_cast<LPFIBER_START_ROUTINE>(fn),
                         arg);
}

void Switch(Handle to) {
    SwitchToFiber(to);
}

void Destroy(Handle fiber) {
    DeleteFiber(fiber);
}

} // namespace Core::RecompFiber

#elif defined(__aarch64__)
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>

// arm64 (Android: bionic has no makecontext/swapcontext): a hand-written switch. It keeps what a call must preserve
// (x19-x30, sp, d8-d15) plus FPCR, so each fiber keeps its own rounding mode, like FIBER_FLAG_FLOAT_SWITCH on Windows.
//
// Saved frame, 176 bytes at the fiber's sp: x19..x30 at 0..88, d8..d15 at 96..152, FPCR at 160, 8 bytes padding.
extern "C" __attribute__((naked, noinline)) void recomp_fiber_swap_a64(void** /*save_sp*/, void* /*load_sp*/) {
    asm volatile("sub sp, sp, #176\n"
                 "stp x19, x20, [sp, #0]\n"
                 "stp x21, x22, [sp, #16]\n"
                 "stp x23, x24, [sp, #32]\n"
                 "stp x25, x26, [sp, #48]\n"
                 "stp x27, x28, [sp, #64]\n"
                 "stp x29, x30, [sp, #80]\n"
                 "stp d8, d9, [sp, #96]\n"
                 "stp d10, d11, [sp, #112]\n"
                 "stp d12, d13, [sp, #128]\n"
                 "stp d14, d15, [sp, #144]\n"
                 "mrs x9, fpcr\n"
                 "str x9, [sp, #160]\n"
                 "mov x9, sp\n"
                 "str x9, [x0]\n"
                 "mov sp, x1\n"
                 "ldr x9, [sp, #160]\n"
                 "msr fpcr, x9\n"
                 "ldp d14, d15, [sp, #144]\n"
                 "ldp d12, d13, [sp, #128]\n"
                 "ldp d10, d11, [sp, #112]\n"
                 "ldp d8, d9, [sp, #96]\n"
                 "ldp x29, x30, [sp, #80]\n"
                 "ldp x27, x28, [sp, #64]\n"
                 "ldp x25, x26, [sp, #48]\n"
                 "ldp x23, x24, [sp, #32]\n"
                 "ldp x21, x22, [sp, #16]\n"
                 "ldp x19, x20, [sp, #0]\n"
                 "add sp, sp, #176\n"
                 "ret\n");
}

// A new fiber's first switch "returns" here (its x30), with fn in x19 and arg in x20. fn never returns.
extern "C" __attribute__((naked, noinline)) void recomp_fiber_start_a64() {
    asm volatile("mov x0, x20\n"
                 "blr x19\n"
                 "brk #0\n");
}

namespace Core::RecompFiber {

namespace {
struct Fiber {
    void* sp = nullptr;      ///< the saved frame while it is not running
    void* map = nullptr;     ///< its stack (a guard page at the low end); null for a thread's own fiber
    std::size_t map_size = 0;
};
thread_local Fiber* current = nullptr;
thread_local Fiber main_fiber;
constexpr std::size_t FRAME = 176;
} // namespace

Handle ThisThread() {
    if (!current) {
        current = &main_fiber;
    }
    return current;
}

Handle Create(void (*fn)(void*), void* arg, std::size_t stack_size) {
    const auto page = static_cast<std::size_t>(sysconf(_SC_PAGESIZE)); // 4 or 16 KB
    stack_size = (stack_size + page - 1) & ~(page - 1);
    auto* f = new Fiber;
    f->map_size = stack_size + page;
    f->map = mmap(nullptr, f->map_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (f->map == MAP_FAILED) {
        std::abort();
    }
    mprotect(f->map, page, PROT_NONE); // an overflow faults instead of writing over other memory
    auto* frame = reinterpret_cast<std::uint64_t*>(static_cast<char*>(f->map) + f->map_size - FRAME);
    std::memset(frame, 0, FRAME);
    frame[0] = reinterpret_cast<std::uint64_t>(fn);                       // x19
    frame[1] = reinterpret_cast<std::uint64_t>(arg);                      // x20
    frame[11] = reinterpret_cast<std::uint64_t>(&recomp_fiber_start_a64); // x30
    std::uint64_t fpcr;
    asm volatile("mrs %0, fpcr" : "=r"(fpcr));
    frame[20] = fpcr; // starts with the creating thread's mode; the guest sets its own
    f->sp = frame;
    return f;
}

void Switch(Handle to) {
    Fiber* from = current;
    current = static_cast<Fiber*>(to);
    recomp_fiber_swap_a64(&from->sp, current->sp);
}

void Destroy(Handle fiber) {
    auto* f = static_cast<Fiber*>(fiber);
    if (f == &main_fiber) {
        return;
    }
    if (f->map) {
        munmap(f->map, f->map_size);
    }
    delete f;
}

} // namespace Core::RecompFiber

#else
#include <cstdint>
#include <cstdlib>
#include <ucontext.h>

// Other POSIX hosts (x86-64 Linux, ...): ucontext. Slower than a hand-written switch (it saves the signal mask), but
// correct.
namespace Core::RecompFiber {

namespace {
struct Fiber {
    ucontext_t context;
    void* stack = nullptr;
};
thread_local Fiber* current = nullptr;
thread_local Fiber main_fiber;
} // namespace

Handle ThisThread() {
    if (!current) {
        current = &main_fiber;
    }
    return current;
}

Handle Create(void (*fn)(void*), void* arg, std::size_t stack_size) {
    auto* f = new Fiber;
    f->stack = std::malloc(stack_size);
    getcontext(&f->context);
    f->context.uc_stack.ss_sp = f->stack;
    f->context.uc_stack.ss_size = stack_size;
    f->context.uc_link = nullptr;
    // makecontext passes ints: split the two pointers
    const auto fp = reinterpret_cast<std::uintptr_t>(fn), ap = reinterpret_cast<std::uintptr_t>(arg);
    makecontext(&f->context,
                reinterpret_cast<void (*)()>(+[](unsigned f_lo, unsigned f_hi, unsigned a_lo, unsigned a_hi) {
                    const auto fn2 = reinterpret_cast<void (*)(void*)>((std::uintptr_t{f_hi} << 32) | f_lo);
                    fn2(reinterpret_cast<void*>((std::uintptr_t{a_hi} << 32) | a_lo));
                }),
                4, static_cast<unsigned>(fp), static_cast<unsigned>(fp >> 32), static_cast<unsigned>(ap),
                static_cast<unsigned>(ap >> 32));
    return f;
}

void Switch(Handle to) {
    Fiber* from = current;
    current = static_cast<Fiber*>(to);
    swapcontext(&from->context, &current->context);
}

void Destroy(Handle fiber) {
    auto* f = static_cast<Fiber*>(fiber);
    std::free(f->stack);
    delete f;
}

} // namespace Core::RecompFiber
#endif
