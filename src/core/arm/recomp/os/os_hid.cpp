// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* hid:USER, the controls: the game never asks for the buttons; it maps a page of memory this service keeps filling
   with the newest states (the buttons and the Circle Pad 234 times a second, the touch screen with them, the
   accelerometer 104 and the gyroscope 101 times a second once the game switches them on), eight entries of history
   each (32 for the gyroscope), and waits on an event for each kind.

   What the player actually presses is Os::Input's business (os.h): this file is the service around it. */

#include <cmath>
#include <cstddef>
#include <cstring>
#include "common/logging/log.h"
#include "core/arm/recomp/os/os.h"

namespace Os {

namespace {

// The shared page, as the 3DS has it
struct PadEntry {
    u32 state, pressed, released; // the buttons now, the ones newly down, newly up
    s16 circle_x, circle_y;
};
struct TouchEntry {
    u16 x, y;
    u32 valid; // 1: the screen is touched there
};
struct Axes {
    s16 x, y, z;
};
struct Shared {
    struct {
        s64 reset_ticks, reset_ticks_before; // when entry 0 was last written, and the time before
        u32 index;                           // the newest entry
        u32 pad0;
        float slider_3d;
        u32 state;
        u32 raw_circle;
        u32 pad1;
        PadEntry entries[8];
    } pad;
    struct {
        s64 reset_ticks, reset_ticks_before;
        u32 index;
        u32 pad0;
        TouchEntry raw;
        TouchEntry entries[8];
    } touch;
    struct {
        s64 reset_ticks, reset_ticks_before;
        u32 index;
        u32 pad0;
        Axes raw;
        u16 pad1;
        Axes entries[8];
    } accelerometer;
    struct {
        s64 reset_ticks, reset_ticks_before;
        u32 index;
        u32 pad0;
        Axes raw;
        u16 pad1;
        Axes entries[32];
    } gyroscope;
};
static_assert(offsetof(Shared, touch) == 0xA8 && offsetof(Shared, accelerometer) == 0x108 && offsetof(Shared, gyroscope) == 0x158,
              "the hid page is laid out as the 3DS's");

constexpr s64 kClock = 268111856; // CPU ticks a second
constexpr s64 kPadTicks = kClock / 234, kAccelerometerTicks = kClock / 104, kGyroscopeTicks = kClock / 101;
constexpr float kAccelerometerUnit = 512.0f, kGyroscopeUnit = 14.375f; // raw units per g, per degree a second
constexpr int kCircleMax = 0x9A;                                      // the Circle Pad's furthest reading

class Hid final : public Service, public std::enable_shared_from_this<Hid> {
public:
    explicit Hid(Host& os_) : os(os_) {
        u8* data = nullptr;
        shared = os.NewShared(0x1000, 3, 1, 0, "hid:USER shared memory", &data);
        mem = reinterpret_cast<Shared*>(data);
        pad_1 = os.NewEvent(Reset::OneShot, "hid pad or touch 1");
        pad_2 = os.NewEvent(Reset::OneShot, "hid pad or touch 2");
        accelerometer = os.NewEvent(Reset::OneShot, "hid accelerometer");
        gyroscope = os.NewEvent(Reset::OneShot, "hid gyroscope");
        debug_pad = os.NewEvent(Reset::OneShot, "hid debug pad");
    }
    /// The pad's updates start (the service has to be owned by a shared_ptr by now: the timers hold on to it).
    void Start() {
        Every(kPadTicks, [](Hid& hid) {
            hid.UpdatePad();
            return true;
        });
    }

    void Handle(Request& r) override {
        u32* const c = r.cmd;
        switch (r.Command()) {
        case 0x000A: // GetIPCHandles: the shared page and the five events
            r.Answer(1, 7);
            c[2] = CopyHandles(6);
            c[3] = os.Give(shared);
            c[4] = os.Give(pad_1);
            c[5] = os.Give(pad_2);
            c[6] = os.Give(accelerometer);
            c[7] = os.Give(gyroscope);
            c[8] = os.Give(debug_pad);
            break;
        case 0x0011: // EnableAccelerometer
            if (++accelerometer_users == 1) {
                Every(kAccelerometerTicks, [](Hid& hid) {
                    if (hid.accelerometer_users <= 0) {
                        return false;
                    }
                    hid.UpdateAccelerometer();
                    return true;
                });
            }
            r.Answer(1, 0);
            break;
        case 0x0012: // DisableAccelerometer
            --accelerometer_users;
            r.Answer(1, 0);
            break;
        case 0x0013: // EnableGyroscopeLow
            if (++gyroscope_users == 1) {
                Every(kGyroscopeTicks, [](Hid& hid) {
                    if (hid.gyroscope_users <= 0) {
                        return false;
                    }
                    hid.UpdateGyroscope();
                    return true;
                });
            }
            r.Answer(1, 0);
            break;
        case 0x0014: // DisableGyroscopeLow
            --gyroscope_users;
            r.Answer(1, 0);
            break;
        case 0x0015: // GetGyroscopeLowRawToDpsCoefficient
            r.Answer(2, 0);
            std::memcpy(&c[2], &kGyroscopeUnit, 4);
            break;
        case 0x0016: { // GetGyroscopeLowCalibrateParam: per axis the zero point, one unit up, one unit down
            const s16 unit = 6700; // (about what a console says)
            const s16 param[10] = {0, unit, static_cast<s16>(-unit), 0, unit, static_cast<s16>(-unit), 0, unit, static_cast<s16>(-unit), 0};
            r.Answer(6, 0);
            std::memcpy(&c[2], param, 20);
            break;
        }
        case 0x0017: // GetSoundVolume: the volume slider, 0 to 0x3F
            r.Answer(2, 0);
            c[2] = static_cast<u8>(0x3F * os.Controls().Volume());
            break;
        default:
            Unknown(r, "hid:USER");
        }
    }

private:
    /// Runs step now and then every `period` ticks of emulated time (without drifting) for as long as it says so.
    void Every(s64 period, bool (*step)(Hid&)) {
        Again(period, static_cast<s64>(os.Ticks()) + period, step);
    }
    void Again(s64 period, s64 due, bool (*step)(Hid&)) {
        const s64 now = static_cast<s64>(os.Ticks());
        std::weak_ptr<Hid> self = weak_from_this();
        os.AfterTicks(due > now ? due - now : 0, [self, period, due, step] {
            if (const std::shared_ptr<Hid> hid = self.lock()) {
                if (step(*hid)) {
                    hid->Again(period, due + period, step);
                }
            }
        });
    }

    void UpdatePad() {
        const Input::Pad in = os.Controls().ReadPad();
        u32 state = in.buttons & 0x3FFF;
        // The Circle Pad: averaged over three readings; past a radius of 40 it also counts as directions
        const s16 new_x = static_cast<s16>(std::roundf(in.circle_x * kCircleMax));
        const s16 new_y = static_cast<s16>(std::roundf(in.circle_y * kCircleMax));
        const s16 x = static_cast<s16>((new_x + old_x[0] + old_x[1]) / 3), y = static_cast<s16>((new_y + old_y[0] + old_y[1]) / 3);
        old_x[0] = old_x[1];
        old_x[1] = new_x;
        old_y[0] = old_y[1];
        old_y[1] = new_y;
        if (x * x + y * y > 40 * 40) {
            const float t = std::fabs(static_cast<float>(y) / static_cast<float>(x));
            if (x != 0 && t < 1.7320508f) {
                state |= x > 0 ? 1u << 28 : 1u << 29; // right, left
            }
            if (x == 0 || t > 0.57735027f) {
                state |= y > 0 ? 1u << 30 : 1u << 31; // up, down
            }
        }
        mem->pad.state = state;
        mem->pad.index = next_pad;
        next_pad = (next_pad + 1) % 8;
        const u32 before = mem->pad.entries[(mem->pad.index + 7) % 8].state;
        PadEntry& entry = mem->pad.entries[mem->pad.index];
        entry.state = state;
        entry.pressed = (state ^ before) & state;
        entry.released = (state ^ before) & before;
        entry.circle_x = x;
        entry.circle_y = y;
        if (mem->pad.index == 0) {
            mem->pad.reset_ticks_before = mem->pad.reset_ticks;
            mem->pad.reset_ticks = static_cast<s64>(os.Ticks());
        }
        mem->touch.index = next_touch;
        next_touch = (next_touch + 1) % 8;
        TouchEntry& touch = mem->touch.entries[mem->touch.index];
        touch.x = static_cast<u16>(in.touch_x * 320);
        touch.y = static_cast<u16>(in.touch_y * 240);
        touch.valid = in.touching ? 1 : 0;
        if (mem->touch.index == 0) {
            mem->touch.reset_ticks_before = mem->touch.reset_ticks;
            mem->touch.reset_ticks = static_cast<s64>(os.Ticks());
        }
        os.Signal(pad_1);
        os.Signal(pad_2);
        mem->pad.slider_3d = os.Controls().Slider3d();
        os.SetSlider3d(mem->pad.slider_3d); // (the game reads it from the system's page too)
    }

    void UpdateAccelerometer() {
        float accel[3], gyro[3];
        os.Controls().ReadMotion(accel, gyro);
        mem->accelerometer.index = next_accelerometer;
        next_accelerometer = (next_accelerometer + 1) % 8;
        Axes& entry = mem->accelerometer.entries[mem->accelerometer.index];
        entry.x = static_cast<s16>(accel[0] * kAccelerometerUnit);
        entry.y = static_cast<s16>(accel[1] * kAccelerometerUnit);
        entry.z = static_cast<s16>(accel[2] * kAccelerometerUnit);
        mem->accelerometer.raw.x = static_cast<s16>(-2 * entry.x);
        mem->accelerometer.raw.z = static_cast<s16>(2 * entry.y);
        mem->accelerometer.raw.y = static_cast<s16>(-2 * entry.z);
        if (mem->accelerometer.index == 0) {
            mem->accelerometer.reset_ticks_before = mem->accelerometer.reset_ticks;
            mem->accelerometer.reset_ticks = static_cast<s64>(os.Ticks());
        }
        os.Signal(accelerometer);
    }

    void UpdateGyroscope() {
        float accel[3], gyro[3];
        os.Controls().ReadMotion(accel, gyro);
        const float scale = kGyroscopeUnit * os.Controls().TimeStretch();
        mem->gyroscope.index = next_gyroscope;
        next_gyroscope = (next_gyroscope + 1) % 32;
        Axes& entry = mem->gyroscope.entries[mem->gyroscope.index];
        entry.x = static_cast<s16>(gyro[0] * scale);
        entry.y = static_cast<s16>(gyro[1] * scale);
        entry.z = static_cast<s16>(gyro[2] * scale);
        mem->gyroscope.raw.x = entry.x;
        mem->gyroscope.raw.z = static_cast<s16>(-entry.y);
        mem->gyroscope.raw.y = entry.z;
        if (mem->gyroscope.index == 0) {
            mem->gyroscope.reset_ticks_before = mem->gyroscope.reset_ticks;
            mem->gyroscope.reset_ticks = static_cast<s64>(os.Ticks());
        }
        os.Signal(gyroscope);
    }

    Host& os;
    Obj shared, pad_1, pad_2, accelerometer, gyroscope, debug_pad;
    Shared* mem = nullptr;
    u32 next_pad = 0, next_touch = 0, next_accelerometer = 0, next_gyroscope = 0;
    s16 old_x[2] = {}, old_y[2] = {};
    int accelerometer_users = 0, gyroscope_users = 0;
};

} // namespace

std::shared_ptr<Service> MakeHid(Host& os) { // (the same one under its names: hid:USER, hid:SPVR)
    static std::weak_ptr<Service> made;
    static Host* made_for;
    std::shared_ptr<Service> hid = made_for == &os ? made.lock() : nullptr;
    if (!hid) {
        const auto fresh = std::make_shared<Hid>(os);
        fresh->Start();
        hid = fresh;
        made = hid;
        made_for = &os;
    }
    return hid;
}

} // namespace Os
