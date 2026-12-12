// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <cstddef>

/// Fibers for ARM_Recomp: every guest thread runs its recompiled code on a fiber of the emulator thread, so handing
/// the CPU between them is a fiber switch (tens of ns) instead of an OS thread switch (~0.6 us each way), and what
/// they ask of the emulator (memory, the JIT) runs on the thread that owns it.
namespace Core::RecompFiber {

using Handle = void*;

/// The calling thread as a fiber (turned into one the first time).
Handle ThisThread();

/// A new fiber that runs `fn(arg)` on its own stack when first switched to. `fn` must never return.
Handle Create(void (*fn)(void*), void* arg, std::size_t stack_size);

/// Run `to` until it switches back.
void Switch(Handle to);

/// Free a fiber that is not running (its stack is dropped as it is: no unwinding).
void Destroy(Handle fiber);

} // namespace Core::RecompFiber
