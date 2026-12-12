// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include "common/file_util.h"
#include "common/logging/log.h"
#include "core/arm/recomp/arm_recomp.h" // (first: the runtime the library's code calls, rt_* in recomp.h)
#include "core/arm/recomp/recomp_game_host.h"

#ifndef ACNL_GAME_DLL

namespace Core {
RecompGameState RecompGameLoad(std::string*) {
    return RecompGameState::Ready;
}
bool RecompGameBuiltIn() {
    return true;
}
std::string RecompGameStamp() {
    return {};
}
std::string RecompGameLibraryPath() {
    return {};
}
void RecompGameUnload() {}
} // namespace Core

#else

#include <mutex>
#include <windows.h>
#include "common/string_util.h"

extern "C" {
// Before a library is loaded: tables with nothing in them (as recomp_stub.c has)
static u8 empty_ok;
static u8* const empty_okp[1] = {&empty_ok};
static const u32 zero = 0;
static const u32 empty_words[8] = {};
static u32 empty_mod_base[1];
static const char* const empty_names[8] = {"", "", "", "", "", "", "", ""};

RecompGameTables recomp_game = {
    RECOMP_GAME_VERSION, sizeof(RecompGameTables), "",
    empty_words, &zero, empty_words, empty_okp,
    empty_names, &zero, empty_words, empty_mod_base,
    empty_words, &zero,
    empty_names, &zero, empty_names, &zero,
    empty_names, &zero, empty_names, &zero,
};
}

namespace Core {

namespace {
std::mutex lock;
HMODULE library = nullptr;
bool loaded = false;

RecompRuntime Runtime() {
    RecompRuntime rt{};
    rt.version = RECOMP_RUNTIME_VERSION;
    rt.size = sizeof(RecompRuntime);
    rt.rt_mem_r8 = rt_mem_r8;
    rt.rt_mem_r16 = rt_mem_r16;
    rt.rt_mem_r32 = rt_mem_r32;
    rt.rt_mem_w8 = rt_mem_w8;
    rt.rt_mem_w16 = rt_mem_w16;
    rt.rt_mem_w32 = rt_mem_w32;
    rt.rt_yield = rt_yield;
    rt.rt_svc = rt_svc;
    rt.rt_call = rt_call;
    rt.rt_jump = rt_jump;
    rt.rt_jump_far = rt_jump_far;
    rt.rt_unimpl = rt_unimpl;
    rt.rt_cp15_read = rt_cp15_read;
    rt.rt_cp15_write = rt_cp15_write;
    return rt;
}

std::string ExeDir() {
    wchar_t buf[MAX_PATH * 4];
    const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    std::wstring path(buf, n);
    const auto slash = path.find_last_of(L"\\/");
    return Common::UTF16ToUTF8(slash == std::wstring::npos ? std::wstring() : path.substr(0, slash));
}
} // namespace

bool RecompGameBuiltIn() {
    return false;
}

std::string RecompGameStamp() {
    return ACNL_GAME_STAMP;
}

std::string RecompGameLibraryPath() {
    return FileUtil::GetUserPath(FileUtil::UserPath::UserDir) + "game/acnl_game.dll";
}

RecompGameState RecompGameLoad(std::string* why) {
    std::scoped_lock guard{lock};
    std::string none;
    std::string& reason = why ? *why : none;
    if (loaded) {
        return RecompGameState::Ready;
    }
    // next to the program (a developer's copy), else in the user folder (where the builder puts it)
    std::string path = ExeDir() + "/acnl_game.dll";
    if (!FileUtil::Exists(path)) {
        path = RecompGameLibraryPath();
    }
    if (!FileUtil::Exists(path)) {
        reason = "The game's code has not been built yet.";
        return RecompGameState::Missing;
    }
    if (!library) {
        library = LoadLibraryW(Common::UTF8ToUTF16W(path).c_str());
        if (!library) {
            reason = fmt::format("The game's code ({}) does not load (Windows error {}).", path, GetLastError());
            LOG_ERROR(Core_ARM11, "recomp: {}", reason);
            return RecompGameState::Broken;
        }
    }
    const auto open = reinterpret_cast<RecompGameOpenFn>(GetProcAddress(library, RECOMP_GAME_OPEN));
    const RecompRuntime rt = Runtime();
    const RecompGameTables* t = open ? open(&rt) : nullptr;
    if (!t || t->version != RECOMP_GAME_VERSION || t->size != sizeof(RecompGameTables)) {
        reason = "The game's code was built by another version of the program.";
        FreeLibrary(library);
        library = nullptr;
        return RecompGameState::Outdated;
    }
    if (RecompGameStamp() != t->stamp) {
        reason = "The game's code was built for another version of the program.";
        LOG_WARNING(Core_ARM11, "recomp: {} has stamp {}, this program wants {}", path, t->stamp, RecompGameStamp());
        FreeLibrary(library);
        library = nullptr;
        return RecompGameState::Outdated;
    }
    recomp_game = *t;
    loaded = true;
    LOG_INFO(Core_ARM11, "recomp: the game's code from {} ({} functions, stamp {})", path, *t->entry_count,
             t->stamp);
    return RecompGameState::Ready;
}

void RecompGameUnload() {
    std::scoped_lock guard{lock};
    if (library && !loaded) {
        FreeLibrary(library);
        library = nullptr;
    }
}

} // namespace Core

#endif
