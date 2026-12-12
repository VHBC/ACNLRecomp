// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <string>

namespace ACNL {

/// One program at a time per user folder: two would both write the same town and its library.json. Taken once at
/// start and held until the program ends; false: another copy of the program has this user folder open. (The test
/// copy has a user folder of its own, so it can run beside the installed game.)
bool TakeInstanceLock(const std::string& user_dir);

/// "Sync saves with phone" (tools/sync_saves.pyw) is copying towns right now: a town may be half copied.
bool SyncBusy();

} // namespace ACNL
