// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include "core/arm/recomp/recomp_sampler.h"

#ifdef _WIN32
#include <algorithm>
#include <chrono>
#include <thread>
#include <unordered_map>
#include <vector>
#include <windows.h>
#include "common/logging/log.h"

namespace Core::RecompSampler {

namespace {
std::string ModuleOffset(std::uintptr_t pc) {
    HMODULE module = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCSTR>(pc), &module)) {
        return fmt::format("{:x}", pc);
    }
    char name[MAX_PATH] = {};
    GetModuleFileNameA(module, name, MAX_PATH);
    std::string s = name;
    s = s.substr(s.find_last_of("\\/") + 1);
    return fmt::format("{}+{:x}", s, pc - reinterpret_cast<std::uintptr_t>(module));
}
} // namespace

void Start(std::function<std::string(std::uintptr_t)> describe) {
    HANDLE target = nullptr;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &target,
                    THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0);
    std::thread([target, describe = std::move(describe)] {
        std::unordered_map<std::uintptr_t, std::uint64_t> where; // by 16-byte host code block
        std::uint64_t samples = 0;
        auto last = std::chrono::steady_clock::now();
        while (true) {
            std::this_thread::sleep_for(std::chrono::microseconds(500));
            if (SuspendThread(target) == static_cast<DWORD>(-1)) {
                return;
            }
            CONTEXT ctx{};
            ctx.ContextFlags = CONTEXT_CONTROL;
            const bool got = GetThreadContext(target, &ctx);
            ResumeThread(target);
            if (got) {
                where[static_cast<std::uintptr_t>(ctx.Rip)]++;
                samples++;
            }
            const auto now = std::chrono::steady_clock::now();
            if (now - last < std::chrono::seconds(5) || samples == 0) {
                continue;
            }
            last = now;
            // group by what the address is: a recompiled function, or a module+offset rounded to 256 bytes
            std::unordered_map<std::string, std::uint64_t> by;
            for (const auto& [pc, n] : where) {
                std::string d = describe(pc);
                if (d.empty()) {
                    d = ModuleOffset(pc & ~std::uintptr_t{0xff});
                }
                by[d] += n;
            }
            std::vector<std::pair<std::uint64_t, std::string>> v;
            for (auto& [d, n] : by) {
                v.emplace_back(n, d);
            }
            std::sort(v.begin(), v.end(), std::greater<>());
            std::string top;
            for (std::size_t i = 0; i < std::min<std::size_t>(40, v.size()); i++) {
                top += fmt::format("\n    {:5.1f}%  {}", 100.0 * v[i].first / samples, v[i].second);
            }
            LOG_ERROR(Core_ARM11, "recomp sampler: {} samples of the emulator thread{}", samples, top);
            where.clear();
            samples = 0;
        }
    }).detach();
}

} // namespace Core::RecompSampler

#else
namespace Core::RecompSampler {
void Start(std::function<std::string(std::uintptr_t)>) {}
} // namespace Core::RecompSampler
#endif
