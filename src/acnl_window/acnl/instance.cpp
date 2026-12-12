// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// The locks between this program, a second copy of it, and the save sync tool (instance.h). Named mutexes on
// Windows; elsewhere there is nothing to share them with, and every answer is "free".

#include <functional>
#include "acnl_window/acnl/instance.h"
#ifdef _WIN32
#include <windows.h>
#endif

namespace ACNL {

bool TakeInstanceLock(const std::string& user_dir) {
#ifdef _WIN32
    // (the folder's name hashed: a mutex name can't hold path separators)
    const std::wstring name = L"ACNLRecomp.Game." + std::to_wstring(std::hash<std::string>{}(user_dir));
    static HANDLE held = nullptr;
    if (held) {
        return true;
    }
    held = CreateMutexW(nullptr, FALSE, name.c_str());
    if (held && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(held);
        held = nullptr;
        return false;
    }
#else
    (void)user_dir;
#endif
    return true;
}

bool SyncBusy() {
#ifdef _WIN32
    // (held by the sync tool only while it copies; its window alone holds ACNLRecomp.SyncSaves)
    if (HANDLE busy = OpenMutexW(SYNCHRONIZE, FALSE, L"ACNLRecomp.SyncSaves.Busy")) {
        CloseHandle(busy);
        return true;
    }
#endif
    return false;
}

} // namespace ACNL
