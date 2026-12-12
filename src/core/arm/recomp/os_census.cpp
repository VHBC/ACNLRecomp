// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <utility>
#include <vector>
#include "common/file_util.h"
#include "core/arm/recomp/os_census.h"

namespace Core {

namespace {

struct Census {
    int level = 0; // 0 off, 1 counts, 2 counts and the trace
    std::mutex lock;
    std::map<u32, u64> svc;
    /// (service, command header) -> how often; the header says the command and how many words it carries
    std::map<std::pair<std::string, u32>, u64> requests;
    /// (service, command header) -> the answer's first header and result seen (the header says what comes back)
    std::map<std::pair<std::string, u32>, std::pair<u32, u32>> answers;
    u32 last_request = 0;
    std::vector<u32> last_words;
    /// thread -> the service and the request it is still waiting on an answer to
    std::map<std::uintptr_t, std::pair<std::string, std::vector<u32>>> deferred;
    std::chrono::steady_clock::time_point written = std::chrono::steady_clock::now();
    FILE* trace = nullptr;
    u64 traced = 0;

    Census() {
        const char* e = std::getenv("ACNL_OS_CENSUS");
        level = e ? std::atoi(e) : 0;
    }
    std::string Dir() const {
        return FileUtil::GetUserPath(FileUtil::UserPath::LogDir);
    }
    void Write() {
        FILE* f = std::fopen((Dir() + "os_census.txt").c_str(), "w");
        if (!f) {
            return;
        }
        std::fprintf(f, "# system calls: number, how often\n");
        for (const auto& [n, count] : svc) {
            std::fprintf(f, "svc %02X %llu\n", n, static_cast<unsigned long long>(count));
        }
        std::fprintf(f, "# requests: service, command header (command << 16 | normal words << 6 | translate words), "
                        "how often, the answer's header, its result\n");
        for (const auto& [key, count] : requests) {
            const auto a = answers.find(key);
            std::fprintf(f, "ipc %-14s %08X %8llu", key.first.c_str(), key.second, static_cast<unsigned long long>(count));
            if (a != answers.end()) {
                std::fprintf(f, "  -> %08X %08X", a->second.first, a->second.second);
            }
            std::fprintf(f, "\n");
        }
        std::fclose(f);
    }
    void Tick() {
        const auto now = std::chrono::steady_clock::now();
        if (now - written > std::chrono::seconds(3)) {
            written = now;
            Write();
            if (trace) {
                std::fflush(trace);
            }
        }
    }
    static int Words(u32 header) {
        const int n = 1 + static_cast<int>((header >> 6) & 0x3f) + static_cast<int>(header & 0x3f);
        return n > 64 ? 64 : n;
    }
    void Trace(char dir, const std::string& service, const u32* cmd) {
        if (level < 2) {
            return;
        }
        if (!trace) {
            trace = std::fopen((Dir() + "os_ipc_trace.txt").c_str(), "w");
            if (!trace) {
                level = 1;
                return;
            }
        }
        std::fprintf(trace, "%c %s", dir, service.c_str());
        const int n = Words(cmd[0]);
        for (int i = 0; i < n; i++) {
            std::fprintf(trace, " %08X", cmd[i]);
        }
        std::fprintf(trace, "\n");
        traced++;
    }
};

Census& C() {
    static Census c;
    return c;
}

} // namespace

bool OsCensusOn() {
    return C().level > 0;
}

void OsCensusSvc(u32 number) {
    Census& c = C();
    if (!c.level) {
        return;
    }
    std::scoped_lock l{c.lock};
    c.svc[number]++;
    c.Tick();
}

void OsCensusSvcResult(u32 number, const u32* in, const u32* out) {
    Census& c = C();
    if (c.level < 2) {
        return;
    }
    std::scoped_lock l{c.lock};
    if (!c.trace) {
        c.trace = std::fopen((c.Dir() + "os_ipc_trace.txt").c_str(), "w");
        if (!c.trace) {
            return;
        }
    }
    std::fprintf(c.trace, "s %02X | %08X %08X %08X %08X %08X %08X | %08X %08X %08X %08X %08X %08X\n", number, in[0], in[1],
                 in[2], in[3], in[4], in[5], out[0], out[1], out[2], out[3], out[4], out[5]);
}

void OsCensusRequest(const std::string& service, const u32* cmd) {
    Census& c = C();
    if (!c.level) {
        return;
    }
    std::scoped_lock l{c.lock};
    c.requests[{service, cmd[0]}]++;
    c.last_request = cmd[0];
    c.last_words.assign(cmd, cmd + Census::Words(cmd[0]));
    c.Trace('>', service, cmd);
}

void OsCensusLater(std::uintptr_t thread, const u32* cmd) {
    Census& c = C();
    if (!c.level) {
        return;
    }
    std::scoped_lock l{c.lock};
    const auto it = c.deferred.find(thread);
    if (it == c.deferred.end()) {
        return;
    }
    c.answers.try_emplace({it->second.first, it->second.second[0]}, cmd[0], cmd[1]);
    if (c.level >= 2 && c.trace) {
        std::fprintf(c.trace, "= %s |", it->second.first.c_str());
        for (const u32 w : it->second.second) {
            std::fprintf(c.trace, " %08X", w);
        }
        std::fprintf(c.trace, " |");
        const int n = Census::Words(cmd[0]);
        for (int i = 0; i < n; i++) {
            std::fprintf(c.trace, " %08X", cmd[i]);
        }
        std::fputc(10, c.trace);
    }
    c.deferred.erase(it);
}

void OsCensusAnswer(const std::string& service, const u32* cmd, bool deferred, std::uintptr_t thread) {
    Census& c = C();
    if (!c.level) {
        return;
    }
    std::scoped_lock l{c.lock};
    if (deferred) {
        c.deferred[thread] = {service, c.last_words};
        if (c.level >= 2 && c.trace) {
            std::fprintf(c.trace, "< %s (later)\n", service.c_str());
        }
        return;
    }
    c.answers.try_emplace({service, c.last_request}, cmd[0], cmd[1]);
    c.Trace('<', service, cmd);
}

} // namespace Core
