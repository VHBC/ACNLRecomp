// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include <algorithm>
#include <random>
#include "common/assert.h"
#include "common/logging/log.h"
#include "core/arm/recomp/os/os_clock.h"

namespace Os {

Clock::Clock(std::size_t cores, u32 speed_percent, s64 base_ticks) {
    const s64 base = base_ticks >= 0 ? base_ticks : RandomBase();
    timers.resize(cores);
    for (auto& timer : timers) {
        timer = std::make_shared<Timer>(base);
    }
    SetSpeed(speed_percent);
    current = timers[0].get();
}

s64 Clock::RandomBase() {
    // (32 bits: far from overflowing the count)
    std::mt19937 random(std::random_device{}());
    return random();
}

void Clock::SetSpeed(u32 speed_percent) {
    for (auto& timer : timers) {
        timer->scale = 100.0 / speed_percent;
    }
}

Clock::Kind* Clock::Register(const std::string& name, Callback callback) {
    Kind& kind = kinds[name];
    kind.name = name;
    if (callback) {
        kind.callback = std::move(callback);
    }
    return &kind;
}

void Clock::Schedule(s64 ticks_from_now, const Kind* kind, std::uintptr_t id, std::size_t core) {
    ASSERT(kind != nullptr);
    Timer* timer = current;
    if (core != CURRENT) {
        ASSERT(core < timers.size());
        timer = timers[core].get();
    }
    const s64 time = static_cast<s64>(timer->GetTicks() + ticks_from_now);
    if (timer != current) {
        std::scoped_lock lock{timer->waiting_lock};
        timer->waiting.push_back(Timer::Due{time, 0, id, kind});
        return;
    }
    // due before the slice ends: the slice ends there
    if (!timer->advancing) {
        timer->CutSlice(ticks_from_now);
    }
    timer->queue.push_back(Timer::Due{time, timer->next_order++, id, kind});
    std::push_heap(timer->queue.begin(), timer->queue.end(), std::greater<>());
}

void Clock::Unschedule(const Kind* kind, std::uintptr_t id) {
    for (auto& timer : timers) {
        const auto rest = std::remove_if(timer->queue.begin(), timer->queue.end(), [&](const Timer::Due& due) {
            return due.kind == kind && due.id == id;
        });
        if (rest != timer->queue.end()) {
            timer->queue.erase(rest, timer->queue.end());
            std::make_heap(timer->queue.begin(), timer->queue.end(), std::greater<>());
        }
    }
}

void Clock::SetCurrent(std::size_t core) {
    current = timers[core].get();
}

s64 Clock::Ticks() const {
    return current->GetTicks();
}

s64 Clock::GlobalTicks() const {
    u64 most = 0;
    for (const auto& timer : timers) {
        most = std::max(most, timer->GetTicks());
    }
    return static_cast<s64>(most);
}

std::chrono::microseconds Clock::GlobalTimeUs() const {
    // (whole seconds and the rest apart: ticks * 1000000 ran over a signed 64 bits after 9.5 hours of play)
    const s64 ticks = GlobalTicks(), hz = static_cast<s64>(CLOCK_HZ);
    return std::chrono::microseconds{ticks / hz * 1000000 + ticks % hz * 1000000 / hz};
}

std::shared_ptr<Clock::Timer> Clock::TimerOf(std::size_t core) {
    return timers[core];
}

Clock::Timer::Timer(s64 base_ticks) : executed_ticks(base_ticks) {}

Clock::Timer::~Timer() = default;

u64 Clock::Timer::GetTicks() const {
    u64 ticks = static_cast<u64>(executed_ticks);
    if (!advancing) {
        ticks += slice_length - downcount;
    }
    return ticks;
}

void Clock::Timer::AddTicks(u64 ticks) {
    downcount -= static_cast<u64>(ticks * scale);
}

u64 Clock::Timer::GetIdleTicks() const {
    return idled_ticks;
}

void Clock::Timer::CutSlice(s64 ticks) {
    ticks = std::max<s64>(0, ticks);
    if (downcount > ticks) {
        slice_length -= downcount - ticks;
        downcount = ticks;
    }
}

void Clock::Timer::TakeWaiting() {
    std::scoped_lock lock{waiting_lock};
    for (Due& due : waiting) {
        due.order = next_order++;
        queue.push_back(due);
        std::push_heap(queue.begin(), queue.end(), std::greater<>());
    }
    waiting.clear();
}

s64 Clock::Timer::GetMaxSliceLength() const {
    if (!queue.empty()) {
        ASSERT(queue.front().time - executed_ticks > 0);
        return queue.front().time - executed_ticks;
    }
    return MAX_SLICE;
}

void Clock::Timer::Advance() {
    TakeWaiting();

    executed_ticks += slice_length - downcount;
    idled_ticks = 0;
    slice_length = 0;
    downcount = 0;

    advancing = true;
    while (!queue.empty() && queue.front().time <= executed_ticks) {
        const Due due = queue.front();
        std::pop_heap(queue.begin(), queue.end(), std::greater<>());
        queue.pop_back();
        if (due.kind->callback) {
            due.kind->callback(due.id, static_cast<int>(executed_ticks - due.time));
        } else {
            LOG_ERROR(Core, "clock: '{}' is due and has nothing to call", due.kind->name);
        }
    }
    advancing = false;
}

void Clock::Timer::SetNextSlice(s64 max_slice_length) {
    slice_length = max_slice_length;
    if (!queue.empty()) {
        slice_length = static_cast<int>(std::min<s64>(queue.front().time - executed_ticks, max_slice_length));
    }
    downcount = slice_length;
}

void Clock::Timer::Idle() {
    idled_ticks += downcount;
    downcount = 0;
}

s64 Clock::Timer::GetDowncount() const {
    return downcount;
}

} // namespace Os
