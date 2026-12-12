// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <cstdint>
#include <string>
#include "common/common_types.h"

/// What the game asks of the 3DS's system (the census the recomp's own system layer is written from): every system
/// call by number, every service the game talks to and each request by its command, counted; and, on request, every
/// request and its answer word for word (the answers the own services are checked against).
///
/// Off unless the environment has ACNL_OS_CENSUS=1 (counts: <user>/log/os_census.txt, rewritten every few seconds)
/// or =2 (also the trace: <user>/log/os_ipc_trace.txt).
namespace Core {

bool OsCensusOn();
/// A system call (svc) by its number.
void OsCensusSvc(u32 number);
/// A system call with its registers r0-r5 before and after (the trace only): "s number | in | out". For calls
/// whose answer is complete when they return (memory, handles), to compare two kernels' answers.
void OsCensusSvcResult(u32 number, const u32* in, const u32* out);
/// A request to a service (or to one of its files / directories: `service` names what serves it) as it arrives:
/// the thread's command buffer.
void OsCensusRequest(const std::string& service, const u32* cmd);
/// ... and its answer as it goes back. deferred: the service put the thread (`thread`: anything that tells threads
/// apart) to sleep and answers when it wakes: OsCensusLater then.
void OsCensusAnswer(const std::string& service, const u32* cmd, bool deferred, std::uintptr_t thread);
/// A deferred answer, written to the woken thread's command buffer. In the trace: "= service | request | answer".
void OsCensusLater(std::uintptr_t thread, const u32* cmd);

} // namespace Core
