// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include "common/common_types.h"

/* The game's clock and timer queue (2026-11-21, step 2 of leaving the emulator: this replaces its Core::Timing).

   Time is counted in ticks of the 3DS's processor clock. Every core has a Timer: the ticks it has run, the slice it
   may run before something is due, and the things due on it ("events": the screen refresh, the sound frame, the
   kernel's own timeouts, the camera). The run loop (os_kernel.cpp RunOnce) advances the cores in turn: Advance()
   moves a core's clock to what it ran and calls what is due, SetNextSlice() says how far it may go next, and the
   processor code (arm_recomp.cpp) counts ticks down with AddTicks() until GetDowncount() reaches zero.

   The order things run in is part of how a start goes (two things due at the same tick run in the order they were
   asked for), so this keeps exactly the arithmetic the game was tuned on. Everything here runs on the game thread;
   only a request for another core's timer waits in a locked list until that core's next Advance(). */

namespace Os {

/// Ticks a second (the ARM11's clock) and the screens' refreshes a second
constexpr u64 CLOCK_HZ = 268111856;
constexpr double SCREEN_HZ = CLOCK_HZ / static_cast<double>(4481136ull);

class Clock {
public:
    /// What runs when something is due: the number given with the request, and how many ticks late it is
    using Callback = std::function<void(std::uintptr_t id, int late)>;

    /// One kind of thing that can be due (made once with Register, then scheduled any number of times)
    struct Kind {
        Callback callback;
        std::string name;
    };

    /// The longest a core runs in one go when nothing is due sooner
    static constexpr int MAX_SLICE = CLOCK_HZ / 234;
    static constexpr std::size_t CURRENT = std::numeric_limits<std::size_t>::max();

    class Timer {
    public:
        explicit Timer(s64 base_ticks = 0);
        ~Timer();

        /// Ticks until the next thing due on this core (MAX_SLICE when nothing is)
        s64 GetMaxSliceLength() const;
        /// Moves the clock to what was run and calls everything due by then
        void Advance();
        void SetNextSlice(s64 max_slice_length = MAX_SLICE);
        /// The rest of the slice passes with nothing to run
        void Idle();
        u64 GetTicks() const;
        u64 GetIdleTicks() const;
        /// The processor ran this many ticks
        void AddTicks(u64 ticks);
        s64 GetDowncount() const;

    private:
        friend class Clock;
        struct Due {
            s64 time;
            u64 order; // among things due at the same tick: the one asked for first runs first
            std::uintptr_t id;
            const Kind* kind;
            bool operator>(const Due& right) const {
                return time != right.time ? time > right.time : order > right.order;
            }
        };
        void CutSlice(s64 ticks);
        void TakeWaiting();

        std::vector<Due> queue; // a heap, soonest first
        u64 next_order = 0;
        std::mutex waiting_lock;
        std::vector<Due> waiting; // asked for while another core's timer was the current one
        bool advancing = true;    // between Advance()'s start and its end GetTicks() is the plain count
        s64 slice_length = MAX_SLICE;
        s64 downcount = MAX_SLICE;
        s64 executed_ticks = 0;
        u64 idled_ticks = 0;
        double scale = 1.0;
    };

    /// speed_percent: the processor's speed (100 = a 3DS's). base_ticks: where the count starts (a 3DS has been on
    /// for a while when a game starts, and games seed their random numbers from it); below zero = RandomBase().
    Clock(std::size_t cores, u32 speed_percent, s64 base_ticks = -1);

    static s64 RandomBase();

    /// The Kind of that name (made if new; a callback replaces the one it had)
    Kind* Register(const std::string& name, Callback callback);
    void Schedule(s64 ticks_from_now, const Kind* kind, std::uintptr_t id = 0, std::size_t core = CURRENT);
    void Unschedule(const Kind* kind, std::uintptr_t id);

    void SetCurrent(std::size_t core);
    /// The current core's count / the furthest any core has got
    s64 Ticks() const;
    s64 GlobalTicks() const;
    std::chrono::microseconds GlobalTimeUs() const;
    void SetSpeed(u32 speed_percent);
    std::shared_ptr<Timer> TimerOf(std::size_t core);

private:
    std::unordered_map<std::string, Kind> kinds;
    std::vector<std::shared_ptr<Timer>> timers;
    Timer* current = nullptr;
};

} // namespace Os
