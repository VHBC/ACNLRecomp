// Copyright 2015-2024 Citra Emulator Project / Azahar Emulator Project / 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* cam:u, the cameras. The game drives them like hardware: it activates a camera on a port, sets its picture size,
   format and frame rate, tells where in its memory a frame should go (SetReceiving), starts capturing and waits for
   the "frame received" event, again and again; it uses them for the QR code reader.

   The service is the emulator's (hle/service/cam/cam.cpp), ported line by line onto the raw command buffer
   (os_ipc.h). The picture itself comes from Os::Camera (os.h): a webcam, an image, the viewfinder window. */

#include <algorithm>
#include <array>
#include <atomic>
#include <deque>
#include <future>
#include <memory>
#include <vector>
#include "common/bit_set.h"
#include "common/logging/log.h"
#include "common/swap.h"
#include "core/arm/recomp/os/os_ipc.h"

namespace Os {

namespace {

constexpr s64 msToCycles(int ms) {
    return 268111856ll * ms / 1000;
}

// ---- what a camera can be told (the 3DS's numbers) ----


enum CameraIndex {
    OuterRightCamera = 0,
    InnerCamera = 1,
    OuterLeftCamera = 2,

    NumCameras = 3,
};

enum class Effect : u8 {
    NoEffect = 0,
    Mono = 1,
    Sepia = 2,
    Negative = 3,
    Negafilm = 4,
    Sepia01 = 5,
};

enum class Flip : u8 {
    NoFlip = 0,
    Horizontal = 1,
    Vertical = 2,
    Reverse = 3,
};

enum class Size : u8 {
    VGA = 0,
    QVGA = 1,
    QQVGA = 2,
    CIF = 3,
    QCIF = 4,
    DS_LCD = 5,
    DS_LCDx4 = 6,
    CTR_TOP_LCD = 7,
    CTR_BOTTOM_LCD = QVGA,
};

enum class FrameRate : u8 {
    Rate_15 = 0,
    Rate_15_To_5 = 1,
    Rate_15_To_2 = 2,
    Rate_10 = 3,
    Rate_8_5 = 4,
    Rate_5 = 5,
    Rate_20 = 6,
    Rate_20_To_5 = 7,
    Rate_30 = 8,
    Rate_30_To_5 = 9,
    Rate_15_To_10 = 10,
    Rate_20_To_10 = 11,
    Rate_30_To_10 = 12,
};

enum class ShutterSoundType : u8 {
    Normal = 0,
    Movie = 1,
    MovieEnd = 2,
};

enum class WhiteBalance : u8 {
    BalanceAuto = 0,
    Balance3200K = 1,
    Balance4150K = 2,
    Balance5200K = 3,
    Balance6000K = 4,
    Balance7000K = 5,
    BalanceMax = 6,
    BalanceNormal = BalanceAuto,
    BalanceTungsten = Balance3200K,
    BalanceWhiteFluorescentLight = Balance4150K,
    BalanceDaylight = Balance5200K,
    BalanceCloudy = Balance6000K,
    BalanceHorizon = Balance6000K,
    BalanceShade = Balance7000K,
};

enum class PhotoMode : u8 {
    Normal = 0,
    Portrait = 1,
    Landscape = 2,
    Nightview = 3,
    Letter0 = 4,
};

enum class LensCorrection : u8 {
    Off = 0,
    On70 = 1,
    On90 = 2,
    Dark = Off,
    Normal = On70,
    Bright = On90,
};

enum class Contrast : u8 {
    Pattern01 = 1,
    Pattern02 = 2,
    Pattern03 = 3,
    Pattern04 = 4,
    Pattern05 = 5,
    Pattern06 = 6,
    Pattern07 = 7,
    Pattern08 = 8,
    Pattern09 = 9,
    Pattern10 = 10,
    Pattern11 = 11,
    Low = Pattern05,
    Normal = Pattern06,
    High = Pattern07,
};

enum class OutputFormat : u8 {
    YUV422 = 0,
    RGB565 = 1,
};


struct StereoCameraCalibrationData {
    u8 isValidRotationXY; ///< Bool indicating whether the X and Y rotation data is valid.
    INSERT_PADDING_BYTES(3);
    float_le scale;        ///< Scale to match the left camera image with the right.
    float_le rotationZ;    ///< Z axis rotation to match the left camera image with the right.
    float_le translationX; ///< X axis translation to match the left camera image with the right.
    float_le translationY; ///< Y axis translation to match the left camera image with the right.
    float_le rotationX;    ///< X axis rotation to match the left camera image with the right.
    float_le rotationY;    ///< Y axis rotation to match the left camera image with the right.
    float_le angleOfViewRight; ///< Right camera angle of view.
    float_le angleOfViewLeft;  ///< Left camera angle of view.
    float_le distanceToChart;  ///< Distance between cameras and measurement chart.
    float_le distanceCameras;  ///< Distance between left and right cameras.
    s16_le imageWidth;         ///< Image width.
    s16_le imageHeight;        ///< Image height.
    INSERT_PADDING_BYTES(16);
};
static_assert(sizeof(StereoCameraCalibrationData) == 64,
              "StereoCameraCalibrationData structure size is wrong");

/**
 * Resolution parameters for the camera.
 * The native resolution of 3DS camera is 640 * 480. The captured image will be cropped in the
 * region [crop_x0, crop_x1] * [crop_y0, crop_y1], and then scaled to size width * height as the
 * output image. Note that all cropping coordinates are inclusive.
 */
struct Resolution {
    u16 width;
    u16 height;
    u16 crop_x0;
    u16 crop_y0;
    u16 crop_x1;
    u16 crop_y1;
};

struct PackageParameterWithoutContext {
    u8 camera_select;
    s8 exposure;
    WhiteBalance white_balance;
    s8 sharpness;
    bool auto_exposure;
    bool auto_white_balance;
    FrameRate frame_rate;
    PhotoMode photo_mode;
    Contrast contrast;
    LensCorrection lens_correction;
    bool noise_filter;
    u8 padding;
    s16 auto_exposure_window_x;
    s16 auto_exposure_window_y;
    s16 auto_exposure_window_width;
    s16 auto_exposure_window_height;
    s16 auto_white_balance_window_x;
    s16 auto_white_balance_window_y;
    s16 auto_white_balance_window_width;
    s16 auto_white_balance_window_height;
    INSERT_PADDING_WORDS(4);
};

static_assert(sizeof(PackageParameterWithoutContext) == 44,
              "PackageParameterCameraWithoutContext structure size is wrong");

struct PackageParameterWithContext {
    u8 camera_select;
    u8 context_select;
    Flip flip;
    Effect effect;
    Size size;
    INSERT_PADDING_BYTES(3);
    INSERT_PADDING_WORDS(3);

    Resolution GetResolution() const;
};

static_assert(sizeof(PackageParameterWithContext) == 20,
              "PackageParameterWithContext structure size is wrong");

struct PackageParameterWithContextDetail {
    u8 camera_select;
    u8 context_select;
    Flip flip;
    Effect effect;
    Resolution resolution;
    INSERT_PADDING_WORDS(3);

    Resolution GetResolution() const {
        return resolution;
    }
};

static_assert(sizeof(PackageParameterWithContextDetail) == 28,
              "PackageParameterWithContextDetail structure size is wrong");


/// A camera as the service drives it.
struct Impl {
    explicit Impl(std::unique_ptr<Camera> device_) : device(std::move(device_)) {}
    void StartCapture() {
        device->StartCapture();
    }
    void StopCapture() {
        device->StopCapture();
    }
    void SetResolution(const Resolution& r) {
        device->SetResolution(r.width, r.height, r.crop_x0, r.crop_y0, r.crop_x1, r.crop_y1);
    }
    void SetFlip(Flip flip) {
        device->SetFlip(static_cast<int>(flip));
    }
    void SetEffect(Effect effect) {
        device->SetEffect(static_cast<int>(effect));
    }
    void SetFormat(OutputFormat format) {
        device->SetFormat(static_cast<int>(format));
    }
    void SetFrameRate(FrameRate rate) {
        device->SetFrameRate(static_cast<int>(rate));
    }
    std::vector<u16> ReceiveFrame() {
        return device->ReceiveFrame();
    }
    bool IsPreviewAvailable() {
        return device->IsPreviewAvailable();
    }
    std::unique_ptr<Camera> device;
};

constexpr std::array<Resolution, 8> PRESET_RESOLUTION{{
    {640, 480, 0, 0, 639, 479},  // VGA
    {320, 240, 0, 0, 639, 479},  // QVGA
    {160, 120, 0, 0, 639, 479},  // QQVGA
    {352, 288, 26, 0, 613, 479}, // CIF
    {176, 144, 26, 0, 613, 479}, // QCIF
    {256, 192, 0, 0, 639, 479},  // DS_LCD
    {512, 384, 0, 0, 639, 479},  // DS_LCDx4
    {400, 240, 0, 48, 639, 431}, // CTR_TOP_LCD
}};

// latency in ms for each frame rate option
constexpr std::array<int, 13> LATENCY_BY_FRAME_RATE{{
    67,  // Rate_15
    67,  // Rate_15_To_5
    67,  // Rate_15_To_2
    100, // Rate_10
    118, // Rate_8_5
    200, // Rate_5
    50,  // Rate_20
    50,  // Rate_20_To_5
    33,  // Rate_30
    33,  // Rate_30_To_5
    67,  // Rate_15_To_10
    50,  // Rate_20_To_10
    33,  // Rate_30_To_10
}};

constexpr Result ResultInvalidEnumValue(ErrorDescription::InvalidEnumValue, ErrorModule::CAM,
                                        ErrorSummary::InvalidArgument, ErrorLevel::Usage);
constexpr Result ResultOutOfRange(ErrorDescription::OutOfRange, ErrorModule::CAM,
                                  ErrorSummary::InvalidArgument, ErrorLevel::Usage);

Resolution PackageParameterWithContext::GetResolution() const {
    return PRESET_RESOLUTION[static_cast<int>(size)];
}

template <int max_index>
class CommandParamBitSet : public BitSet8 {
public:
    explicit CommandParamBitSet(u8 command_param) : BitSet8(command_param) {}

    bool IsValid() const {
        return m_val < (1 << max_index);
    }

    bool IsSingle() const {
        return IsValid() && Count() == 1;
    }
};

using PortSet = CommandParamBitSet<2>;
using ContextSet = CommandParamBitSet<2>;
using CameraSet = CommandParamBitSet<3>;


class Cam final : public Service, public std::enable_shared_from_this<Cam> {
public:
    explicit Cam(Host& os_) : os(os_) {
        for (PortConfig& port : ports) {
            port.completion_event = Ev{&os, os.NewEvent(Reset::Sticky, "cam: frame received")};
            port.buffer_error_interrupt_event = Ev{&os, os.NewEvent(Reset::OneShot, "cam: buffer error")};
            port.vsync_interrupt_event = Ev{&os, os.NewEvent(Reset::OneShot, "cam: frame start")};
        }
    }
    ~Cam() override {
        CancelReceiving(0);
        CancelReceiving(1);
    }

    void Handle(Request& r) override {
        switch (r.Command()) {
        case 0x0001:
            StartCapture(r);
            break;
        case 0x0002:
            StopCapture(r);
            break;
        case 0x0003:
            IsBusy(r);
            break;
        case 0x0004:
            ClearBuffer(r);
            break;
        case 0x0005:
            GetVsyncInterruptEvent(r);
            break;
        case 0x0006:
            GetBufferErrorInterruptEvent(r);
            break;
        case 0x0007:
            SetReceiving(r);
            break;
        case 0x0008:
            IsFinishedReceiving(r);
            break;
        case 0x0009:
            SetTransferLines(r);
            break;
        case 0x000A:
            GetMaxLines(r);
            break;
        case 0x000B:
            SetTransferBytes(r);
            break;
        case 0x000C:
            GetTransferBytes(r);
            break;
        case 0x000D:
            GetMaxBytes(r);
            break;
        case 0x000E:
            SetTrimming(r);
            break;
        case 0x000F:
            IsTrimming(r);
            break;
        case 0x0010:
            SetTrimmingParams(r);
            break;
        case 0x0011:
            GetTrimmingParams(r);
            break;
        case 0x0012:
            SetTrimmingParamsCenter(r);
            break;
        case 0x0013:
            Activate(r);
            break;
        case 0x0014:
            SwitchContext(r);
            break;
        case 0x001D:
            FlipImage(r);
            break;
        case 0x001E:
            SetDetailSize(r);
            break;
        case 0x001F:
            SetSize(r);
            break;
        case 0x0020:
            SetFrameRate(r);
            break;
        case 0x0022:
            SetEffect(r);
            break;
        case 0x0025:
            SetOutputFormat(r);
            break;
        case 0x0029:
            SynchronizeVsyncTiming(r);
            break;
        case 0x002A:
            GetLatestVsyncTiming(r);
            break;
        case 0x002B:
            GetStereoCameraCalibrationData(r);
            break;
        case 0x0033:
            SetPackageParameterWithoutContext(r);
            break;
        case 0x0034:
            SetPackageParameterWithContext(r);
            break;
        case 0x0035:
            SetPackageParameterWithContextDetail(r);
            break;
        case 0x0036:
            GetSuitableY2rStandardCoefficient(r);
            break;
        case 0x0038:
            PlayShutterSound(r);
            break;
        case 0x0039:
            DriverInitialize(r);
            break;
        case 0x003A:
            DriverFinalize(r);
            break;
        default:
            Unknown(r, "cam:u");
        }
    }

private:
    

    struct ContextConfig {
        Flip flip{Flip::NoFlip};
        Effect effect{Effect::NoEffect};
        OutputFormat format{OutputFormat::YUV422};
        Resolution resolution = {0, 0, 0, 0, 0, 0};
    };

    struct CameraConfig {
        std::unique_ptr<Impl> impl;
        std::array<ContextConfig, 2> contexts;
        int current_context{0};
        FrameRate frame_rate{FrameRate::Rate_15};
    };

    struct PortConfig {
        int camera_id{0};

        bool is_active{false}; // set when the port is activated by an Activate call.

        // set if SetReceiving is called when is_busy = false. When StartCapture is called then,
        // this will trigger a receiving process and reset itself.
        bool is_pending_receiving{false};

        // set when StartCapture is called and reset when StopCapture is called.
        bool is_busy{false};

        bool is_receiving{false}; // set when there is an ongoing receiving process.

        bool is_trimming{false};
        u16 x0{0}; // x-coordinate of starting position for trimming
        u16 y0{0}; // y-coordinate of starting position for trimming
        u16 x1{0}; // x-coordinate of ending position for trimming
        u16 y1{0}; // y-coordinate of ending position for trimming

        u16 transfer_bytes{256};

        Ev completion_event;
        Ev buffer_error_interrupt_event;
        Ev vsync_interrupt_event;

        std::deque<s64> vsync_timings;

        std::future<std::vector<u16>> capture_result; // will hold the received frame.
        VAddr dest{0};    // the destination address of the receiving process
        u32 dest_size{0}; // the destination size of the receiving process

        void Clear() {
            completion_event->Clear();
            buffer_error_interrupt_event->Clear();
            vsync_interrupt_event->Clear();
            vsync_timings.clear();
            is_receiving = false;
            is_active = false;
            is_pending_receiving = false;
            is_busy = false;
            is_trimming = false;
            x0 = 0;
            y0 = 0;
            x1 = 0;
            y1 = 0;
            transfer_bytes = 256;
        }
    };


    // Things that happen a while later: a frame is in (per port), a camera starts its next frame (per port)
    enum { kCompletion, kVsync };
    void Schedule(int kind, u64 port_id, s64 ticks) {
        const u64 mine = ++serials[kind][port_id];
        os.AfterTicks(ticks, [self = weak_from_this(), kind, port_id, mine] {
            const auto cam = self.lock();
            if (!cam || cam->serials[kind][port_id] != mine) {
                return;
            }
            if (kind == kCompletion) {
                cam->CompletionEventCallBack(port_id, 0);
            } else {
                cam->VsyncInterruptEventCallBack(port_id, 0);
            }
        });
    }
    void Unschedule(int kind, u64 port_id) {
        ++serials[kind][port_id];
    }

    void CompletionEventCallBack(u64 port_id, s64) {
        PortConfig& port = ports[port_id];
        const CameraConfig& camera = cameras[port.camera_id];
        const auto buffer = port.capture_result.get();

        if (port.is_trimming) {
            u32 trim_width;
            u32 trim_height;
            const int original_width = camera.contexts[camera.current_context].resolution.width;
            const int original_height = camera.contexts[camera.current_context].resolution.height;
            if (port.x1 <= port.x0 || port.y1 <= port.y0 || port.x1 > original_width ||
                port.y1 > original_height) {
                LOG_ERROR(Core_ARM11, "Invalid trimming coordinates x0={}, y0={}, x1={}, y1={}",
                          port.x0, port.y0, port.x1, port.y1);
                trim_width = 0;
                trim_height = 0;
            } else {
                trim_width = port.x1 - port.x0;
                trim_height = port.y1 - port.y0;
            }

            u32 trim_size = (port.x1 - port.x0) * (port.y1 - port.y0) * 2;
            if (port.dest_size != trim_size) {
                LOG_ERROR(Core_ARM11, "The destination size ({}) doesn't match the source ({})!",
                          port.dest_size, trim_size);
            }

            const u32 src_offset = port.y0 * original_width + port.x0;
            const u16* src_ptr = buffer.data() + src_offset;
            // Note: src_size_left is int because it can be negative if the buffer size doesn't match.
            int src_size_left = static_cast<int>((buffer.size() - src_offset) * sizeof(u16));
            VAddr dest_ptr = port.dest;
            // Note: dest_size_left and line_bytes are int to match the type of src_size_left.
            int dest_size_left = static_cast<int>(port.dest_size);
            const int line_bytes = static_cast<int>(trim_width * sizeof(u16));

            for (u32 y = 0; y < trim_height; ++y) {
                int copy_length = std::min({line_bytes, dest_size_left, src_size_left});
                if (copy_length <= 0) {
                    break;
                }
                os.WriteBlock(dest_ptr, src_ptr, copy_length);
                dest_ptr += copy_length;
                dest_size_left -= copy_length;
                src_ptr += original_width;
                src_size_left -= original_width * sizeof(u16);
            }
        } else {
            std::size_t buffer_size = buffer.size() * sizeof(u16);
            if (port.dest_size != buffer_size) {
                LOG_ERROR(Core_ARM11, "The destination size ({}) doesn't match the source ({})!",
                          port.dest_size, buffer_size);
            }
            os.WriteBlock(port.dest, buffer.data(),
                                       std::min<std::size_t>(port.dest_size, buffer_size));
        }

        port.is_receiving = false;
        port.completion_event->Signal();
    }

    static constexpr std::size_t MaxVsyncTimings = 5;

    void VsyncInterruptEventCallBack(u64 port_id, s64 cycles_late) {
        PortConfig& port = ports[port_id];
        const CameraConfig& camera = cameras[port.camera_id];

        if (!port.is_active) {
            return;
        }

        const u64 cam_ticks = os.Ticks(), cam_hz = 268111856; // (split: the product ran over 64 bits after 19 h)
        port.vsync_timings.emplace_front(
            static_cast<s64>(cam_ticks / cam_hz * 1000000 + cam_ticks % cam_hz * 1000000 / cam_hz));
        if (port.vsync_timings.size() > MaxVsyncTimings) {
            port.vsync_timings.pop_back();
        }
        port.vsync_interrupt_event->Signal();

        Schedule(kVsync, port_id, msToCycles(LATENCY_BY_FRAME_RATE[static_cast<int>(camera.frame_rate)]) - cycles_late);
    }

    void StartReceiving(int port_id) {
        PortConfig& port = ports[port_id];
        port.is_receiving = true;

        // launches a capture task asynchronously
        CameraConfig& camera = cameras[port.camera_id];
        port.capture_result = std::async(std::launch::async, [&camera, &port, this] {
            if (os.CamerasChanged()) {
                // reinitialize the camera according to new settings
                camera.impl->StopCapture();
                LoadCameraImplementation(camera, port.camera_id);
                camera.impl->StartCapture();
            }
            return camera.impl->ReceiveFrame();
        });

        // schedules a completion event according to the frame rate. The event will block on the
        // capture task if it is not finished within the expected time
        Schedule(kCompletion, port_id, msToCycles(LATENCY_BY_FRAME_RATE[static_cast<int>(camera.frame_rate)]));
    }

    void CancelReceiving(int port_id) {
        if (!ports[port_id].is_receiving)
            return;
        LOG_WARNING(Core_ARM11, "tries to cancel an ongoing receiving process.");
        Unschedule(kCompletion, port_id);
        ports[port_id].capture_result.wait();
        ports[port_id].is_receiving = false;
    }

    void ActivatePort(int port_id, int camera_id) {
        if (ports[port_id].is_busy && ports[port_id].camera_id != camera_id) {
            CancelReceiving(port_id);
            cameras[ports[port_id].camera_id].impl->StopCapture();
            ports[port_id].is_busy = false;
        }
        ports[port_id].is_active = true;
        ports[port_id].camera_id = camera_id;
        Schedule(kVsync, port_id, msToCycles(LATENCY_BY_FRAME_RATE[static_cast<int>(cameras[camera_id].frame_rate)]));
    }

    void StartCapture(Request& r) {
        Rp rp(r);
        const PortSet port_select(rp.Pop<u8>());

        Rb rb = rp.MakeBuilder(1, 0);

        if (port_select.IsValid()) {
            for (int i : port_select) {
                auto& port = ports[i];
                if (port.is_busy) {
                    LOG_WARNING(Core_ARM11, "port {} already started", i);
                    continue;
                }
                if (!port.is_active) {
                    // This doesn't return an error, but seems to put the camera in an undefined
                    // state
                    LOG_ERROR(Core_ARM11, "port {} hasn't been activated", i);
                    continue;
                }
                auto& camera = cameras[port.camera_id];
                if (!camera.impl) {
                    LoadCameraImplementation(camera, port.camera_id);
                }
                camera.impl->StartCapture();
                port.is_busy = true;
                if (port.is_pending_receiving) {
                    port.is_pending_receiving = false;
                    StartReceiving(i);
                }
            }
            rb.Push(ResultSuccess);
        } else {
            LOG_ERROR(Core_ARM11, "invalid port_select={}", port_select.m_val);
            rb.Push(ResultInvalidEnumValue);
        }

        LOG_DEBUG(Core_ARM11, "called, port_select={}", port_select.m_val);
    }

    void StopCapture(Request& r) {
        Rp rp(r);
        const PortSet port_select(rp.Pop<u8>());

        Rb rb = rp.MakeBuilder(1, 0);

        if (port_select.IsValid()) {
            for (int i : port_select) {
                if (ports[i].is_busy) {
                    CancelReceiving(i);
                    cameras[ports[i].camera_id].impl->StopCapture();
                    ports[i].is_busy = false;
                } else {
                    LOG_WARNING(Core_ARM11, "port {} already stopped", i);
                }
            }
            rb.Push(ResultSuccess);
        } else {
            LOG_ERROR(Core_ARM11, "invalid port_select={}", port_select.m_val);
            rb.Push(ResultInvalidEnumValue);
        }

        LOG_DEBUG(Core_ARM11, "called, port_select={}", port_select.m_val);
    }

    void IsBusy(Request& r) {
        Rp rp(r);
        const PortSet port_select(rp.Pop<u8>());

        Rb rb = rp.MakeBuilder(2, 0);

        if (port_select.IsValid()) {
            bool is_busy = true;
            // Note: the behaviour on no or both ports selected are verified against real 3DS.
            for (int i : port_select) {
                is_busy &= ports[i].is_busy;
            }
            rb.Push(ResultSuccess);
            rb.Push(is_busy);
        } else {
            LOG_ERROR(Core_ARM11, "invalid port_select={}", port_select.m_val);
            rb.Push(ResultInvalidEnumValue);
            rb.Skip(1, false);
        }

        LOG_DEBUG(Core_ARM11, "called, port_select={}", port_select.m_val);
    }

    void ClearBuffer(Request& r) {
        Rp rp(r);
        const PortSet port_select(rp.Pop<u8>());

        Rb rb = rp.MakeBuilder(1, 0);
        rb.Push(ResultSuccess);

        LOG_WARNING(Core_ARM11, "(STUBBED) called, port_select={}", port_select.m_val);
    }

    void GetVsyncInterruptEvent(Request& r) {
        Rp rp(r);
        const PortSet port_select(rp.Pop<u8>());

        Rb rb = rp.MakeBuilder(1, 2);
        if (port_select.IsSingle()) {
            int port = *port_select.begin();
            rb.Push(ResultSuccess);
            rb.PushCopyObjects(ports[port].vsync_interrupt_event);
        } else {
            LOG_ERROR(Core_ARM11, "invalid port_select={}", port_select.m_val);
            rb.Push(ResultInvalidEnumValue);
            rb.PushNoObject();
        }

        LOG_WARNING(Core_ARM11, "(STUBBED) called, port_select={}", port_select.m_val);
    }

    void GetBufferErrorInterruptEvent(Request& r) {
        Rp rp(r);
        const PortSet port_select(rp.Pop<u8>());

        Rb rb = rp.MakeBuilder(1, 2);
        if (port_select.IsSingle()) {
            int port = *port_select.begin();
            rb.Push(ResultSuccess);
            rb.PushCopyObjects(ports[port].buffer_error_interrupt_event);
        } else {
            LOG_ERROR(Core_ARM11, "invalid port_select={}", port_select.m_val);
            rb.Push(ResultInvalidEnumValue);
            rb.PushNoObject();
        }

        LOG_WARNING(Core_ARM11, "(STUBBED) called, port_select={}", port_select.m_val);
    }

    void SetReceiving(Request& r) {
        Rp rp(r);
        const VAddr dest = rp.Pop<u32>();
        const PortSet port_select(rp.Pop<u8>());
        const u32 image_size = rp.Pop<u32>();
        const u16 trans_unit = rp.Pop<u16>();
        rp.PopObject();

        Rb rb = rp.MakeBuilder(1, 2);
        if (port_select.IsSingle()) {
            int port_id = *port_select.begin();
            PortConfig& port = ports[port_id];
            CancelReceiving(port_id);
            port.completion_event->Clear();
            port.dest = dest;
            port.dest_size = image_size;

            if (port.is_busy) {
                StartReceiving(port_id);
            } else {
                port.is_pending_receiving = true;
            }

            rb.Push(ResultSuccess);
            rb.PushCopyObjects(port.completion_event);
        } else {
            LOG_ERROR(Core_ARM11, "invalid port_select={}", port_select.m_val);
            rb.Push(ResultInvalidEnumValue);
            rb.PushNoObject();
        }

        LOG_DEBUG(Core_ARM11, "called, addr=0x{:X}, port_select={}, image_size={}, trans_unit={}",
                  dest, port_select.m_val, image_size, trans_unit);
    }

    void IsFinishedReceiving(Request& r) {
        Rp rp(r);
        const PortSet port_select(rp.Pop<u8>());

        Rb rb = rp.MakeBuilder(2, 0);
        if (port_select.IsSingle()) {
            int port = *port_select.begin();
            bool is_busy = ports[port].is_receiving || ports[port].is_pending_receiving;
            rb.Push(ResultSuccess);
            rb.Push(!is_busy);
        } else {
            LOG_ERROR(Core_ARM11, "invalid port_select={}", port_select.m_val);
            rb.Push(ResultInvalidEnumValue);
            rb.Skip(1, false);
        }

        LOG_DEBUG(Core_ARM11, "called, port_select={}", port_select.m_val);
    }

    void SetTransferLines(Request& r) {
        Rp rp(r);
        const PortSet port_select(rp.Pop<u8>());
        const u16 transfer_lines = rp.Pop<u16>();
        const u16 width = rp.Pop<u16>();
        const u16 height = rp.Pop<u16>();

        Rb rb = rp.MakeBuilder(1, 0);
        if (port_select.IsValid()) {
            for (int i : port_select) {
                ports[i].transfer_bytes = transfer_lines * width * 2;
            }
            rb.Push(ResultSuccess);
        } else {
            LOG_ERROR(Core_ARM11, "invalid port_select={}", port_select.m_val);
            rb.Push(ResultInvalidEnumValue);
        }

        LOG_WARNING(Core_ARM11, "(STUBBED) called, port_select={}, lines={}, width={}, height={}",
                    port_select.m_val, transfer_lines, width, height);
    }

    void GetMaxLines(Request& r) {
        Rp rp(r);
        const u16 width = rp.Pop<u16>();
        const u16 height = rp.Pop<u16>();

        Rb rb = rp.MakeBuilder(2, 0);

        // Note: the result of the algorithm below are hwtested with width < 640 and with height < 480
        constexpr u32 MIN_TRANSFER_UNIT = 256;
        constexpr u32 MAX_BUFFER_SIZE = 2560;
        if (width * height * 2 % MIN_TRANSFER_UNIT != 0) {
            rb.Push(ResultOutOfRange);
            rb.Skip(1, false);
        } else {
            u32 lines = MAX_BUFFER_SIZE / width;
            if (lines > height) {
                lines = height;
            }
            Result result = ResultSuccess;
            while (height % lines != 0 || (lines * width * 2 % MIN_TRANSFER_UNIT != 0)) {
                --lines;
                if (lines == 0) {
                    result = ResultOutOfRange;
                    break;
                }
            }
            rb.Push(result);
            rb.Push(lines);
        }

        LOG_DEBUG(Core_ARM11, "called, width={}, height={}", width, height);
    }

    void SetTransferBytes(Request& r) {
        Rp rp(r);
        const PortSet port_select(rp.Pop<u8>());
        const u16 transfer_bytes = rp.Pop<u16>();
        const u16 width = rp.Pop<u16>();
        const u16 height = rp.Pop<u16>();

        Rb rb = rp.MakeBuilder(1, 0);
        if (port_select.IsValid()) {
            for (int i : port_select) {
                ports[i].transfer_bytes = transfer_bytes;
            }
            rb.Push(ResultSuccess);
        } else {
            LOG_ERROR(Core_ARM11, "invalid port_select={}", port_select.m_val);
            rb.Push(ResultInvalidEnumValue);
        }

        LOG_WARNING(Core_ARM11, "(STUBBED)called, port_select={}, bytes={}, width={}, height={}",
                    port_select.m_val, transfer_bytes, width, height);
    }

    void GetTransferBytes(Request& r) {
        Rp rp(r);
        const PortSet port_select(rp.Pop<u8>());

        Rb rb = rp.MakeBuilder(2, 0);
        if (port_select.IsSingle()) {
            int port = *port_select.begin();
            rb.Push(ResultSuccess);
            rb.Push(ports[port].transfer_bytes);
        } else {
            LOG_ERROR(Core_ARM11, "invalid port_select={}", port_select.m_val);
            rb.Push(ResultInvalidEnumValue);
            rb.Skip(1, false);
        }

        LOG_WARNING(Core_ARM11, "(STUBBED)called, port_select={}", port_select.m_val);
    }

    void GetMaxBytes(Request& r) {
        Rp rp(r);
        const u16 width = rp.Pop<u16>();
        const u16 height = rp.Pop<u16>();

        Rb rb = rp.MakeBuilder(2, 0);

        // Note: the result of the algorithm below are hwtested with width < 640 and with height < 480
        constexpr u32 MIN_TRANSFER_UNIT = 256;
        constexpr u32 MAX_BUFFER_SIZE = 2560;
        if (width * height * 2 % MIN_TRANSFER_UNIT != 0) {
            rb.Push(ResultOutOfRange);
            rb.Skip(1, false);
        } else {
            u32 bytes = MAX_BUFFER_SIZE;

            while (width * height * 2 % bytes != 0) {
                bytes -= MIN_TRANSFER_UNIT;
            }

            rb.Push(ResultSuccess);
            rb.Push(bytes);
        }

        LOG_DEBUG(Core_ARM11, "called, width={}, height={}", width, height);
    }

    void SetTrimming(Request& r) {
        Rp rp(r);
        const PortSet port_select(rp.Pop<u8>());
        const bool trim = rp.Pop<bool>();

        Rb rb = rp.MakeBuilder(1, 0);
        if (port_select.IsValid()) {
            for (int i : port_select) {
                ports[i].is_trimming = trim;
            }
            rb.Push(ResultSuccess);
        } else {
            LOG_ERROR(Core_ARM11, "invalid port_select={}", port_select.m_val);
            rb.Push(ResultInvalidEnumValue);
        }

        LOG_DEBUG(Core_ARM11, "called, port_select={}, trim={}", port_select.m_val, trim);
    }

    void IsTrimming(Request& r) {
        Rp rp(r);
        const PortSet port_select(rp.Pop<u8>());

        Rb rb = rp.MakeBuilder(2, 0);
        if (port_select.IsSingle()) {
            int port = *port_select.begin();
            rb.Push(ResultSuccess);
            rb.Push(ports[port].is_trimming);
        } else {
            LOG_ERROR(Core_ARM11, "invalid port_select={}", port_select.m_val);
            rb.Push(ResultInvalidEnumValue);
            rb.Skip(1, false);
        }

        LOG_DEBUG(Core_ARM11, "called, port_select={}", port_select.m_val);
    }

    void SetTrimmingParams(Request& r) {
        Rp rp(r);
        const PortSet port_select(rp.Pop<u8>());
        const u16 x0 = rp.Pop<u16>();
        const u16 y0 = rp.Pop<u16>();
        const u16 x1 = rp.Pop<u16>();
        const u16 y1 = rp.Pop<u16>();

        Rb rb = rp.MakeBuilder(1, 0);
        if (port_select.IsValid()) {
            for (int i : port_select) {
                ports[i].x0 = x0;
                ports[i].y0 = y0;
                ports[i].x1 = x1;
                ports[i].y1 = y1;
            }
            rb.Push(ResultSuccess);
        } else {
            LOG_ERROR(Core_ARM11, "invalid port_select={}", port_select.m_val);
            rb.Push(ResultInvalidEnumValue);
        }

        LOG_DEBUG(Core_ARM11, "called, port_select={}, x0={}, y0={}, x1={}, y1={}", port_select.m_val,
                  x0, y0, x1, y1);
    }

    void GetTrimmingParams(Request& r) {
        Rp rp(r);
        const PortSet port_select(rp.Pop<u8>());

        Rb rb = rp.MakeBuilder(5, 0);
        if (port_select.IsSingle()) {
            int port = *port_select.begin();
            rb.Push(ResultSuccess);
            rb.Push(ports[port].x0);
            rb.Push(ports[port].y0);
            rb.Push(ports[port].x1);
            rb.Push(ports[port].y1);
        } else {
            LOG_ERROR(Core_ARM11, "invalid port_select={}", port_select.m_val);
            rb.Push(ResultInvalidEnumValue);
            rb.Skip(4, false);
        }

        LOG_DEBUG(Core_ARM11, "called, port_select={}", port_select.m_val);
    }

    void SetTrimmingParamsCenter(Request& r) {
        Rp rp(r);
        const PortSet port_select(rp.Pop<u8>());
        const u16 trim_w = rp.Pop<u16>();
        const u16 trim_h = rp.Pop<u16>();
        const u16 cam_w = rp.Pop<u16>();
        const u16 cam_h = rp.Pop<u16>();

        Rb rb = rp.MakeBuilder(1, 0);
        if (port_select.IsValid()) {
            for (int i : port_select) {
                ports[i].x0 = (cam_w - trim_w) / 2;
                ports[i].y0 = (cam_h - trim_h) / 2;
                ports[i].x1 = ports[i].x0 + trim_w;
                ports[i].y1 = ports[i].y0 + trim_h;
            }
            rb.Push(ResultSuccess);
        } else {
            LOG_ERROR(Core_ARM11, "invalid port_select={}", port_select.m_val);
            rb.Push(ResultInvalidEnumValue);
        }

        LOG_DEBUG(Core_ARM11, "called, port_select={}, trim_w={}, trim_h={}, cam_w={}, cam_h={}",
                  port_select.m_val, trim_w, trim_h, cam_w, cam_h);
    }

    void Activate(Request& r) {
        Rp rp(r);
        const CameraSet camera_select(rp.Pop<u8>());

        Rb rb = rp.MakeBuilder(1, 0);
        if (camera_select.IsValid()) {
            if (camera_select.m_val == 0) { // deactive all
                for (int i = 0; i < 2; ++i) {
                    if (ports[i].is_busy) {
                        CancelReceiving(i);
                        cameras[ports[i].camera_id].impl->StopCapture();
                        ports[i].is_busy = false;
                    }
                    ports[i].is_active = false;
                    Unschedule(kVsync, i);
                }
                rb.Push(ResultSuccess);
            } else if (camera_select[0] && camera_select[1]) {
                LOG_ERROR(Core_ARM11, "camera 0 and 1 can't be both activated");
                rb.Push(ResultInvalidEnumValue);
            } else {
                if (camera_select[0]) {
                    ActivatePort(0, 0);
                } else if (camera_select[1]) {
                    ActivatePort(0, 1);
                }

                if (camera_select[2]) {
                    ActivatePort(1, 2);
                }
                rb.Push(ResultSuccess);
            }
        } else {
            LOG_ERROR(Core_ARM11, "invalid camera_select={}", camera_select.m_val);
            rb.Push(ResultInvalidEnumValue);
        }

        LOG_DEBUG(Core_ARM11, "called, camera_select={}", camera_select.m_val);
    }

    void SwitchContext(Request& r) {
        Rp rp(r);
        const CameraSet camera_select(rp.Pop<u8>());
        const ContextSet context_select(rp.Pop<u8>());

        Rb rb = rp.MakeBuilder(1, 0);
        if (camera_select.IsValid() && context_select.IsSingle()) {
            int context = *context_select.begin();
            for (int camera : camera_select) {
                cameras[camera].current_context = context;
                const ContextConfig& context_config = cameras[camera].contexts[context];
                cameras[camera].impl->SetFlip(context_config.flip);
                cameras[camera].impl->SetEffect(context_config.effect);
                cameras[camera].impl->SetFormat(context_config.format);
                cameras[camera].impl->SetResolution(context_config.resolution);
            }
            rb.Push(ResultSuccess);
        } else {
            LOG_ERROR(Core_ARM11, "invalid camera_select={}, context_select={}", camera_select.m_val,
                      context_select.m_val);
            rb.Push(ResultInvalidEnumValue);
        }

        LOG_DEBUG(Core_ARM11, "called, camera_select={}, context_select={}", camera_select.m_val,
                  context_select.m_val);
    }

    void FlipImage(Request& r) {
        Rp rp(r);
        const CameraSet camera_select(rp.Pop<u8>());
        const Flip flip = rp.PopEnum<Flip>();
        const ContextSet context_select(rp.Pop<u8>());

        Rb rb = rp.MakeBuilder(1, 0);
        if (camera_select.IsValid() && context_select.IsValid()) {
            for (int index : camera_select) {
                auto& camera = cameras[index];
                for (int context : context_select) {
                    camera.contexts[context].flip = flip;
                    if (camera.current_context != context) {
                        continue;
                    }
                    if (!camera.impl) {
                        LoadCameraImplementation(camera, index);
                    }
                    camera.impl->SetFlip(flip);
                }
            }
            rb.Push(ResultSuccess);
        } else {
            LOG_ERROR(Core_ARM11, "invalid camera_select={}, context_select={}", camera_select.m_val,
                      context_select.m_val);
            rb.Push(ResultInvalidEnumValue);
        }

        LOG_DEBUG(Core_ARM11, "called, camera_select={}, flip={}, context_select={}",
                  camera_select.m_val, flip, context_select.m_val);
    }

    void SetDetailSize(Request& r) {
        Rp rp(r);
        const CameraSet camera_select(rp.Pop<u8>());
        Resolution resolution;
        resolution.width = rp.Pop<u16>();
        resolution.height = rp.Pop<u16>();
        resolution.crop_x0 = rp.Pop<u16>();
        resolution.crop_y0 = rp.Pop<u16>();
        resolution.crop_x1 = rp.Pop<u16>();
        resolution.crop_y1 = rp.Pop<u16>();
        const ContextSet context_select(rp.Pop<u8>());

        Rb rb = rp.MakeBuilder(1, 0);
        if (camera_select.IsValid() && context_select.IsValid()) {
            for (int index : camera_select) {
                auto& camera = cameras[index];
                for (int context : context_select) {
                    camera.contexts[context].resolution = resolution;
                    if (camera.current_context != context) {
                        continue;
                    }
                    if (!camera.impl) {
                        LoadCameraImplementation(camera, index);
                    }
                    camera.impl->SetResolution(resolution);
                }
            }
            rb.Push(ResultSuccess);
        } else {
            LOG_ERROR(Core_ARM11, "invalid camera_select={}, context_select={}", camera_select.m_val,
                      context_select.m_val);
            rb.Push(ResultInvalidEnumValue);
        }

        LOG_DEBUG(Core_ARM11,
                  "called, camera_select={}, width={}, height={}, crop_x0={}, crop_y0={}, "
                  "crop_x1={}, crop_y1={}, context_select={}",
                  camera_select.m_val, resolution.width, resolution.height, resolution.crop_x0,
                  resolution.crop_y0, resolution.crop_x1, resolution.crop_y1, context_select.m_val);
    }

    void SetSize(Request& r) {
        Rp rp(r);
        const CameraSet camera_select(rp.Pop<u8>());
        const u8 size = rp.Pop<u8>();
        const ContextSet context_select(rp.Pop<u8>());

        Rb rb = rp.MakeBuilder(1, 0);
        if (camera_select.IsValid() && context_select.IsValid()) {
            for (int index : camera_select) {
                auto& camera = cameras[index];
                for (int context : context_select) {
                    camera.contexts[context].resolution = PRESET_RESOLUTION[size];
                    if (camera.current_context != context) {
                        continue;
                    }
                    if (!camera.impl) {
                        LoadCameraImplementation(camera, index);
                    }
                    camera.impl->SetResolution(PRESET_RESOLUTION[size]);
                }
            }
            rb.Push(ResultSuccess);
        } else {
            LOG_ERROR(Core_ARM11, "invalid camera_select={}, context_select={}", camera_select.m_val,
                      context_select.m_val);
            rb.Push(ResultInvalidEnumValue);
        }

        LOG_DEBUG(Core_ARM11, "called, camera_select={}, size={}, context_select={}",
                  camera_select.m_val, size, context_select.m_val);
    }

    void SetFrameRate(Request& r) {
        Rp rp(r);
        const CameraSet camera_select(rp.Pop<u8>());
        const FrameRate frame_rate = rp.PopEnum<FrameRate>();

        Rb rb = rp.MakeBuilder(1, 0);
        if (camera_select.IsValid()) {
            for (int index : camera_select) {
                auto& camera = cameras[index];
                camera.frame_rate = frame_rate;
                if (!camera.impl) {
                    LoadCameraImplementation(camera, index);
                }
                camera.impl->SetFrameRate(frame_rate);
            }
            rb.Push(ResultSuccess);
        } else {
            LOG_ERROR(Core_ARM11, "invalid camera_select={}", camera_select.m_val);
            rb.Push(ResultInvalidEnumValue);
        }

        LOG_WARNING(Core_ARM11, "(STUBBED) called, camera_select={}, frame_rate={}",
                    camera_select.m_val, frame_rate);
    }

    void SetEffect(Request& r) {
        Rp rp(r);
        const CameraSet camera_select(rp.Pop<u8>());
        const Effect effect = rp.PopEnum<Effect>();
        const ContextSet context_select(rp.Pop<u8>());

        Rb rb = rp.MakeBuilder(1, 0);
        if (camera_select.IsValid() && context_select.IsValid()) {
            for (int index : camera_select) {
                auto& camera = cameras[index];
                for (int context : context_select) {
                    camera.contexts[context].effect = effect;
                    if (camera.current_context != context) {
                        continue;
                    }
                    if (!camera.impl) {
                        LoadCameraImplementation(camera, index);
                    }
                    camera.impl->SetEffect(effect);
                }
            }
            rb.Push(ResultSuccess);
        } else {
            LOG_ERROR(Core_ARM11, "invalid camera_select={}, context_select={}", camera_select.m_val,
                      context_select.m_val);
            rb.Push(ResultInvalidEnumValue);
        }

        LOG_DEBUG(Core_ARM11, "called, camera_select={}, effect={}, context_select={}",
                  camera_select.m_val, effect, context_select.m_val);
    }

    void SetOutputFormat(Request& r) {
        Rp rp(r);
        const CameraSet camera_select(rp.Pop<u8>());
        const OutputFormat format = rp.PopEnum<OutputFormat>();
        const ContextSet context_select(rp.Pop<u8>());

        Rb rb = rp.MakeBuilder(1, 0);
        if (camera_select.IsValid() && context_select.IsValid()) {
            for (int index : camera_select) {
                auto& camera = cameras[index];
                for (int context : context_select) {
                    camera.contexts[context].format = format;
                    if (camera.current_context != context) {
                        continue;
                    }
                    if (!camera.impl) {
                        LoadCameraImplementation(camera, index);
                    }
                    camera.impl->SetFormat(format);
                }
            }
            rb.Push(ResultSuccess);
        } else {
            LOG_ERROR(Core_ARM11, "invalid camera_select={}, context_select={}", camera_select.m_val,
                      context_select.m_val);
            rb.Push(ResultInvalidEnumValue);
        }

        LOG_DEBUG(Core_ARM11, "called, camera_select={}, format={}, context_select={}",
                  camera_select.m_val, format, context_select.m_val);
    }

    void SynchronizeVsyncTiming(Request& r) {
        Rp rp(r);
        const u8 camera_select1 = rp.Pop<u8>();
        const u8 camera_select2 = rp.Pop<u8>();

        Rb rb = rp.MakeBuilder(1, 0);
        rb.Push(ResultSuccess);

        LOG_WARNING(Core_ARM11, "(STUBBED) called, camera_select1={}, camera_select2={}",
                    camera_select1, camera_select2);
    }

    void GetLatestVsyncTiming(Request& r) {
        Rp rp(r);
        const PortSet port_select(rp.Pop<u8>());
        const u32 count = rp.Pop<u32>();

        if (!port_select.IsSingle() || count > MaxVsyncTimings) {
            Rb rb = rp.MakeBuilder(1, 2);
            rb.Push(ResultOutOfRange);
            rb.PushStaticBuffer({}, 0);
            return;
        }

        Rb rb = rp.MakeBuilder(1, 2);
        rb.Push(ResultSuccess);

        const std::size_t port_id = port_select.m_val == 1 ? 0 : 1;
        std::vector<u8> out(count * sizeof(s64_le));
        std::size_t offset = 0;
        for (const s64_le timing : ports[port_id].vsync_timings) {
            std::memcpy(out.data() + offset * sizeof(timing), &timing, sizeof(timing));
            offset++;
            if (offset >= count) {
                break;
            }
        }
        rb.PushStaticBuffer(std::move(out), 0);
    }

    void GetStereoCameraCalibrationData(Request& r) {
        Rp rp(r);
        Rb rb = rp.MakeBuilder(17, 0);

        // Default values taken from yuriks' 3DS. Valid data is required here or games using the
        // calibration get stuck in an infinite CPU loop.
        StereoCameraCalibrationData data = {};
        data.isValidRotationXY = 0;
        data.scale = 1.001776f;
        data.rotationZ = 0.008322907f;
        data.translationX = -87.70484f;
        data.translationY = -7.640977f;
        data.rotationX = 0.0f;
        data.rotationY = 0.0f;
        data.angleOfViewRight = 64.66875f;
        data.angleOfViewLeft = 64.76067f;
        data.distanceToChart = 250.0f;
        data.distanceCameras = 35.0f;
        data.imageWidth = 640;
        data.imageHeight = 480;

        rb.Push(ResultSuccess);
        rb.PushRaw(data);

        LOG_TRACE(Core_ARM11, "called");
    }

    void SetPackageParameterWithoutContext(Request& r) {
        Rp rp(r);

        PackageParameterWithoutContext package;
        rp.PopRaw(package);

        Rb rb = rp.MakeBuilder(1, 0);
        rb.Push(ResultSuccess);

        LOG_WARNING(Core_ARM11, "(STUBBED) called");
    }

    template <typename PackageParameterType>
    Result SetPackageParameter(const PackageParameterType& package) {
        const CameraSet camera_select(package.camera_select);
        const ContextSet context_select(package.context_select);

        if (camera_select.IsValid() && context_select.IsValid()) {
            for (int camera_id : camera_select) {
                CameraConfig& camera = cameras[camera_id];
                for (int context_id : context_select) {
                    ContextConfig& context = camera.contexts[context_id];
                    context.effect = package.effect;
                    context.flip = package.flip;
                    context.resolution = package.GetResolution();
                    if (context_id == camera.current_context) {
                        camera.impl->SetEffect(context.effect);
                        camera.impl->SetFlip(context.flip);
                        camera.impl->SetResolution(context.resolution);
                    }
                }
            }
            return ResultSuccess;
        } else {
            LOG_ERROR(Core_ARM11, "invalid camera_select={}, context_select={}", package.camera_select,
                      package.context_select);
            return ResultInvalidEnumValue;
        }
    }


    void SetPackageParameterWithContext(Request& r) {
        Rp rp(r);

        PackageParameterWithContext package;
        rp.PopRaw(package);

        Rb rb = rp.MakeBuilder(1, 0);
        Result result = SetPackageParameter(package);
        rb.Push(result);

        LOG_DEBUG(Core_ARM11, "called");
    }

    void SetPackageParameterWithContextDetail(Request& r) {
        Rp rp(r);

        PackageParameterWithContextDetail package;
        rp.PopRaw(package);

        Rb rb = rp.MakeBuilder(1, 0);
        Result result = SetPackageParameter(package);
        rb.Push(result);

        LOG_DEBUG(Core_ARM11, "called");
    }

    void GetSuitableY2rStandardCoefficient(Request& r) {
        Rp rp(r);
        Rb rb = rp.MakeBuilder(2, 0);
        rb.Push(ResultSuccess);
        rb.Push<u32>(0);

        LOG_WARNING(Core_ARM11, "(STUBBED) called");
    }

    void PlayShutterSound(Request& r) {
        Rp rp(r);
        u8 sound_id = rp.Pop<u8>();

        Rb rb = rp.MakeBuilder(1, 0);
        rb.Push(ResultSuccess);

        LOG_WARNING(Core_ARM11, "(STUBBED) called, sound_id={}", sound_id);
    }

    void DriverInitialize(Request& r) {
        Rp rp(r);
        Rb rb = rp.MakeBuilder(1, 0);

        for (int camera_id = 0; camera_id < NumCameras; ++camera_id) {
            CameraConfig& camera = cameras[camera_id];
            camera.current_context = 0;
            for (int context_id = 0; context_id < 2; ++context_id) {
                // Note: the following default values are verified against real 3DS
                ContextConfig& context = camera.contexts[context_id];
                context.flip = camera_id == 1 ? Flip::Horizontal : Flip::NoFlip;
                context.effect = Effect::NoEffect;
                context.format = OutputFormat::YUV422;
                context.resolution =
                    context_id == 0 ? PRESET_RESOLUTION[5 /*DS_LCD*/] : PRESET_RESOLUTION[0 /*VGA*/];
            }
            LoadCameraImplementation(camera, camera_id);
        }

        for (PortConfig& port : ports) {
            port.Clear();
        }

        initialized = true;

        rb.Push(ResultSuccess);

        LOG_DEBUG(Core_ARM11, "called");
    }

    void DriverFinalize(Request& r) {
        Rp rp(r);
        Rb rb = rp.MakeBuilder(1, 0);

        CancelReceiving(0);
        CancelReceiving(1);

        for (CameraConfig& camera : cameras) {
            camera.impl = nullptr;
        }

        initialized = false;

        rb.Push(ResultSuccess);

        LOG_DEBUG(Core_ARM11, "called");
    }


    void LoadCameraImplementation(CameraConfig& camera, int camera_id) {
        camera.impl = std::make_unique<Impl>(os.NewCamera(camera_id));
        camera.impl->SetFlip(camera.contexts[0].flip);
        camera.impl->SetEffect(camera.contexts[0].effect);
        camera.impl->SetFormat(camera.contexts[0].format);
        camera.impl->SetResolution(camera.contexts[0].resolution);
    }


    Host& os;
    bool initialized{};
    std::array<CameraConfig, NumCameras> cameras;
    std::array<PortConfig, 2> ports;
    u64 serials[2][2]{};
};

} // namespace

std::shared_ptr<Service> MakeCam(Host& os) {
    return std::make_shared<Cam>(os);
}

} // namespace Os
