// Copyright 2014-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "common/common_types.h"
#include "common/thread.h"
#include "common/vector_math.h"
#include "core/arm/arm_interface.h"
#include "core/perf_stats.h"

namespace Frontend {
class EmuWindow;
class ImageInterface;
} // namespace Frontend

namespace Os {
class Mem;
}

namespace AcnlAudio {
class SoundChip;
}

namespace AcnlVideo {
class CustomTexManager;
class GPU;
} // namespace AcnlVideo

namespace Os {
class Clock;
}

namespace Core {

class ARM_Interface;

/// ACNL recomp: what is left of the emulator's core object. The game runs on the recomp's own system (its kernel,
/// loader, services and storage: arm/recomp/os); this holds the parts that system stands on: the CPU cores, the
/// RAM, the timer queue, and the emulator's graphics and sound code.
class System {
public:
    /**
     * Gets the instance of the System singleton class.
     * @returns Reference to the instance of the System singleton class.
     */
    [[nodiscard]] static System& GetInstance() {
        return s_instance;
    }

    /// Enumeration representing the return values of the System Initialize and Load process.
    enum class ResultStatus : u32 {
        Success,                    ///< Succeeded
        ErrorNotInitialized,        ///< Error trying to use core prior to initialization
        ErrorGetLoader,             ///< Error finding the correct application loader
        ErrorSystemMode,            ///< Error determining the system mode
        ErrorLoader,                ///< Error loading the specified application
        ErrorLoader_ErrorEncrypted, ///< Error loading the specified application due to encryption
        ErrorLoader_ErrorInvalidFormat, ///< Error loading the specified application due to an
                                        /// invalid format
        ErrorLoader_ErrorGbaTitle, ///< Error loading the specified application as it is GBA Virtual
                                   ///< Console
        ErrorLoader_ErrorPatches,  ///< Generic error while loading patches for an application
        ErrorLoader_ErrorPatchesInvalidTitle, ///< A patch was loaded for the incorrect application
        ErrorSystemFiles,                     ///< Error in finding system files
        ErrorSavestate,                       ///< Error saving or loading
        ErrorArticDisconnected,               ///< Error when artic base disconnects
        ErrorN3DSApplication,        ///< Error launching New 3DS application in Old 3DS mode
        ErrorCoreExceptionRaised,    ///< The CPU emulation raised an exception
        ErrorSavestateBuildMismatch, ///< Tried to load savestate from a different Azahar version
        ShutdownRequested,           ///< Emulated program requested a system shutdown
        ErrorUnknown                 ///< Any other error
    };

    explicit System();
    ~System();

    /**
     * Run the core CPU loop: one turn of the recomp's own kernel over the cores.
     * @param tight_loop Unused (the own kernel always runs full slices).
     * @return Result status, indicating whethor or not the operation succeeded.
     */
    [[nodiscard]] ResultStatus RunLoop(bool tight_loop = true);

    /**
     * Runs ProcessPendingWork until the deadline, sleeping in between until either the deadline
     * passes or NotifyPendingWork is called. The frame limiter calls this instead of sleeping.
     * Must be called from the emulation thread.
     */
    void ProcessPendingWorkUntil(std::chrono::steady_clock::time_point deadline);

    /**
     * Wakes up the emulation thread if it is waiting in ProcessPendingWorkUntil, so that newly
     * queued work is processed right away. This function is thread safe.
     */
    void NotifyPendingWork();

    /// Shutdown the emulated system.
    void Shutdown();

    /// Shutdown and then load again
    void Reset();

    enum class Signal : u32 { None, Shutdown, Reset };

    bool SendSignal(Signal signal, u32 param = 0);

    /// Request reset of the system
    void RequestReset() {
        SendSignal(Signal::Reset);
    }

    /// Request shutdown of the system
    void RequestShutdown() {
        SendSignal(Signal::Shutdown);
    }

    /**
     * Load an executable application.
     * @param emu_window Reference to the host-system window used for video output and keyboard
     *                   input.
     * @param filepath String path to the executable application to load on the host file system.
     * @returns ResultStatus code, indicating if the operation succeeded.
     */
    [[nodiscard]] ResultStatus Load(Frontend::EmuWindow& emu_window, const std::string& filepath,
                                    Frontend::EmuWindow* secondary_window = {});

    /**
     * Indicates if the emulated system is powered on (all subsystems initialized and able to run an
     * application).
     * @returns True if the emulated system is powered on, otherwise false.
     */
    [[nodiscard]] bool IsPoweredOn() const {
        return is_powered_on;
    }

    /// Prepare the core emulation for a reschedule
    void PrepareReschedule();

    [[nodiscard]] PerfStats::Results GetAndResetPerfStats();

    [[nodiscard]] PerfStats::Results GetLastPerfStats();

    double GetStableFrameTimeScale();

    /// For the recomp's own loop over the cores: which core counts as the running one.
    void SetRunningCore(u32 core_id);

    [[nodiscard]] ARM_Interface& GetRunningCore() {
        return *running_core;
    };

    /**
     * Gets a reference to the emulated CPU.
     * @param core_id The id of the core requested.
     * @returns A reference to the emulated CPU.
     */
    [[nodiscard]] ARM_Interface& GetCore(u32 core_id) {
        return *cpu_cores[core_id];
    };

    [[nodiscard]] const ARM_Interface& GetCore(u32 core_id) const {
        return *cpu_cores[core_id];
    };

    [[nodiscard]] u32 GetNumCores() const {
        return static_cast<u32>(cpu_cores.size());
    }

    void InvalidateCacheRange(u32 start_address, std::size_t length) {
        for (const auto& cpu : cpu_cores) {
            cpu->InvalidateCacheRange(start_address, length);
        }
    }

    /// The stand-in for the console's sound chip (acnl_audio/sound_chip.h; it was the emulator's DSP()).
    [[nodiscard]] AcnlAudio::SoundChip& Sound() {
        return *sound_chip;
    }

    [[nodiscard]] AcnlVideo::GPU& GPU();

    /// The game's clock and timer queue (arm/recomp/os/os_clock.h)
    [[nodiscard]] ::Os::Clock& Clock();

    /// Gets a const reference to the timing system
    [[nodiscard]] const ::Os::Clock& Clock() const;

    /// The game's memory (arm/recomp/os/os_mem.h)
    [[nodiscard]] Os::Mem& Memory();

    /// Gets a const reference to the memory system
    [[nodiscard]] const Os::Mem& Memory() const;

    /// Gets a reference to the custom texture cache system
    [[nodiscard]] AcnlVideo::CustomTexManager& CustomTexManager();

    /// Gets a const reference to the custom texture cache system
    [[nodiscard]] const AcnlVideo::CustomTexManager& CustomTexManager() const;

    std::unique_ptr<PerfStats> perf_stats;
    FrameLimiter frame_limiter;

    void SetStatus(ResultStatus new_status, const char* details = nullptr) {
        status = new_status;
        if (details) {
            status_details = details;
        }
    }

    [[nodiscard]] const std::string& GetStatusDetails() const {
        return status_details;
    }

    /// The running game's title ID (read by the recomp's own loader, known from the start of Load).
    [[nodiscard]] u64 TitleId() const {
        return title_id;
    }

    /// Image interface

    void RegisterImageInterface(std::shared_ptr<Frontend::ImageInterface> image_interface);

    [[nodiscard]] std::shared_ptr<Frontend::ImageInterface> GetImageInterface() const {
        return registered_image_interface;
    }

    /// Function for checking OS microphone permissions.
    void RegisterMicPermissionCheck(const std::function<bool()>& permission_func) {
        mic_permission_func = permission_func;
    }

    /// Fires the callback when System::Init() is called. Called with
    /// true when initialization starts, and with false once its done.
    void RegisterOnInitCallback(const std::function<void(bool)>& init_callback) {
        on_init_callback = init_callback;
    }

    [[nodiscard]] bool HasMicPermission() {
        return !mic_permission_func || mic_permission_granted ||
               (mic_permission_granted = mic_permission_func());
    }

    /// Applies any changes to settings to this core instance.
    void ApplySettings();

    // This returns the 3DS notification LED RGB value.
    // Keep in mind this is used as a PWM duty cycle on real HW,
    // so the percieved LED brightness is not linear.
    const Common::Vec3<u8>& GetInfoLEDColor() const {
        return info_led_color;
    }

    void SetInfoLEDColor(const Common::Vec3<u8>& color) {
        if (color == info_led_color)
            return;

        info_led_color = color;
        if (info_led_color_changed) {
            info_led_color_changed();
        }
    }

    void RegisterInfoLEDColorChanged(const std::function<void()>& func) {
        info_led_color_changed = func;
    }

    void RegisterCoreLoopThreadId() {
        core_loop_thread_id = std::this_thread::get_id();
    }

    std::thread::id GetCoreLoopThreadId() {
        return core_loop_thread_id;
    }

private:
    /**
     * Initialize the emulated system.
     * @param emu_window Reference to the host-system window used for video output and keyboard
     *                   input.
     * @param memory_mode The console's memory mode for the game (picked by the recomp's own loader).
     * @return ResultStatus code, indicating if the operation succeeded.
     */
    [[nodiscard]] ResultStatus Init(Frontend::EmuWindow& emu_window,
                                    Frontend::EmuWindow* secondary_window, u32 memory_mode,
                                    u32 num_cores);

    /// Reschedule the core emulation
    void Reschedule();

    /// ARM11 CPU core
    std::vector<std::shared_ptr<ARM_Interface>> cpu_cores;
    ARM_Interface* running_core = nullptr;

    /// The sound chip's stand-in
    std::unique_ptr<AcnlAudio::SoundChip> sound_chip;

    /// When true, signals that a reschedule should happen
    bool curr_core_reschedule_pending{};

    std::unique_ptr<AcnlVideo::GPU> gpu;

    /// Custom texture cache system
    std::unique_ptr<AcnlVideo::CustomTexManager> custom_tex_manager;

    /// Image interface
    std::shared_ptr<Frontend::ImageInterface> registered_image_interface;

    std::unique_ptr<Os::Mem> memory;
    std::unique_ptr<::Os::Clock> timing;


private:
    static System s_instance;

    Common::Event pending_work_event;

    std::atomic_bool is_powered_on{};

    ResultStatus status = ResultStatus::Success;
    std::string status_details = "";
    /// Saved variables for reset
    Frontend::EmuWindow* m_emu_window;
    Frontend::EmuWindow* m_secondary_window;
    std::string m_filepath;
    u64 title_id = 0;

    std::mutex signal_mutex;
    Signal current_signal;
    u32 signal_param;

    std::function<bool()> mic_permission_func;
    bool mic_permission_granted = false;

    std::function<void(bool)> on_init_callback;

    Common::Vec3<u8> info_led_color;
    std::function<void()> info_led_color_changed;

    std::thread::id core_loop_thread_id{};
};

[[nodiscard]] inline ARM_Interface& GetRunningCore() {
    return System::GetInstance().GetRunningCore();
}

[[nodiscard]] inline ARM_Interface& GetCore(u32 core_id) {
    return System::GetInstance().GetCore(core_id);
}

[[nodiscard]] inline u32 GetNumCores() {
    return System::GetInstance().GetNumCores();
}

} // namespace Core
