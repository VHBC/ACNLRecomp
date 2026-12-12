// Copyright 2014-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <cmath>
#include <stdexcept>
#include <utility>
#include "acnl_audio/sound_chip.h"
#include "common/arch.h"
#include "common/file_util.h"
#include "common/logging/log.h"
#include "common/scope_exit.h"
#include "acnl_settings/settings.h"
#include "core/arm/arm_interface.h"
#include "core/arm/recomp/arm_recomp.h"
#include "core/arm/recomp/arm_recomp.h"
#include "core/arm/recomp/os/os_parts.h"
#include "core/arm/recomp/os/os_paths.h"
#include "core/core.h"
#include "core/arm/recomp/os/os_clock.h"
#include "core/frontend/image_interface.h"
#include "core/global.h"
#include "core/arm/recomp/os/os_mem.h"
#include "acnl_video/custom_textures/custom_tex_manager.h"
#include "acnl_video/gpu.h"
#include "acnl_video/renderer_base.h"

namespace Core {

/*static*/ System System::s_instance;

template <>
Core::System& Global() {
    return System::GetInstance();
}

System::System() {
    // Wait for the next frame while sleeping (the frame limiter's callback)
    frame_limiter.SetWaitCallback([this](std::chrono::steady_clock::time_point deadline) {
        ProcessPendingWorkUntil(deadline);
    });
}

System::~System() = default;

namespace {
/// (ACNL recomp) texture replacement was switched on for this start only, because a mod brings a texture pack

} // namespace

/// For the recomp's own loop over the cores, which core counts as the running one.
void System::SetRunningCore(u32 core_id) {
    running_core = cpu_cores[core_id].get();
    timing->SetCurrent(core_id);
}

System::ResultStatus System::RunLoop(bool) {
    status = ResultStatus::Success;

    if (!IsPoweredOn()) {
        return ResultStatus::ErrorNotInitialized;
    }

    Signal signal{Signal::None};
    {
        std::scoped_lock lock{signal_mutex};
        if (current_signal != Signal::None) {
            signal = current_signal;
            current_signal = Signal::None;
        }
    }
    switch (signal) {
    case Signal::Reset:
        Reset();
        return ResultStatus::Success;
    case Signal::Shutdown:
        return ResultStatus::ShutdownRequested;
    default:
        break;
    }

    // The recomp's own kernel drives the cores (arm/recomp/os/os_kernel.cpp)
    Os::KernelRunOnce();
    return status;
}

void System::ProcessPendingWorkUntil(std::chrono::steady_clock::time_point deadline) {
    while (pending_work_event.WaitUntil(deadline)) {
    }
}

void System::NotifyPendingWork() {
    pending_work_event.Set();
}

bool System::SendSignal(System::Signal signal, u32 param) {
    std::scoped_lock lock{signal_mutex};
    if (current_signal != signal && current_signal != Signal::None) {
        LOG_ERROR(Core, "Unable to {} as {} is ongoing", static_cast<u32>(signal),
                  static_cast<u32>(current_signal));
        return false;
    }
    current_signal = signal;
    signal_param = param;
    return true;
}

System::ResultStatus System::Load(Frontend::EmuWindow& emu_window, const std::string& filepath,
                                  Frontend::EmuWindow* secondary_window) {
    Settings::ResetTemporaryFrameLimit();
    FileUtil::SetCurrentRomPath(filepath);
    // The recomp's own loader reads the game file (arm/recomp/os/os_loader.cpp); the rest of its system is made
    // when the game first runs (Os::InstallOwn)
    if (!Os::PrepareAlone(filepath)) {
        LOG_CRITICAL(Core, "The recomp's own loader cannot read {}", filepath);
        return ResultStatus::ErrorLoader_ErrorInvalidFormat;
    }
    title_id = Os::PreparedTitleId();

    // (ACNL recomp) a mod that is on can bring a texture pack: <mod>/textures/, in the emulator's custom texture
    // format (PNGs of any size named by the hash of the game's texture, pack.json). Replacement is then on for this
    // start (before Init: the rasterizer cache reads the setting when it is made); Shutdown puts the setting back.
    std::vector<std::string> mod_packs;
    for (const std::string& mod : Os::Paths::Mods(title_id)) {
        if (FileUtil::IsDirectory(mod + "textures")) {
            mod_packs.push_back(mod + "textures/");
        }
    }
    Settings::values.mod_textures = Settings::values.mod_textures_there = !mod_packs.empty();

    const u32 num_cores = Settings::values.is_new_3ds ? 4 : 2;
    ResultStatus init_result{Init(emu_window, secondary_window, Os::PreparedMemoryMode(), num_cores)};
    if (init_result != ResultStatus::Success) {
        LOG_CRITICAL(Core, "Failed to initialize system (Error {})!",
                     static_cast<u32>(init_result));
        System::Shutdown();
        return init_result;
    }

    perf_stats = std::make_unique<PerfStats>(title_id);

    if (Settings::values.dump_textures) {
        custom_tex_manager->PrepareDumping(title_id);
    }
    if (Settings::CustomTextures()) {
        custom_tex_manager->SetModPacks(std::move(mod_packs));
        custom_tex_manager->FindCustomTextures();
    }

    status = ResultStatus::Success;
    m_emu_window = &emu_window;
    m_secondary_window = secondary_window;
    m_filepath = filepath;

    // Reset counters and set time origin to current frame
    [[maybe_unused]] const PerfStats::Results result = GetAndResetPerfStats();
    perf_stats->BeginSystemFrame();
    return status;
}

void System::PrepareReschedule() {
    running_core->PrepareReschedule();
    curr_core_reschedule_pending = true;
}

PerfStats::Results System::GetAndResetPerfStats() {
    return (perf_stats && timing) ? perf_stats->GetAndResetStats(timing->GlobalTimeUs())
                                  : PerfStats::Results{};
}

PerfStats::Results System::GetLastPerfStats() {
    return perf_stats ? perf_stats->GetLastStats() : PerfStats::Results{};
}

double System::GetStableFrameTimeScale() {
    return perf_stats->GetStableFrameTimeScale();
}

void System::Reschedule() {
    if (!curr_core_reschedule_pending) {
        return;
    }

    curr_core_reschedule_pending = false;
    Os::KernelReschedule(running_core->GetID());
}

System::ResultStatus System::Init(Frontend::EmuWindow& emu_window,
                                  Frontend::EmuWindow* secondary_window, u32 memory_mode,
                                  u32 num_cores) {
    // Notification for system initialization.
    if (on_init_callback) {
        on_init_callback(true);
    }
    SCOPE_EXIT({
        if (on_init_callback) {
            on_init_callback(false);
        }
    });

    memory = std::make_unique<Os::Mem>(*this);

    // (the count starts at a fixed number when the settings say so, else at a random one, as a 3DS's would)
    timing = std::make_unique<::Os::Clock>(
        num_cores, Settings::values.cpu_clock_percentage.GetValue(),
        Settings::values.init_ticks_type.GetValue() == Settings::InitTicks::Fixed
            ? static_cast<s64>(Settings::values.init_ticks_override.GetValue())
            : -1);

    // Every core runs the recompiled game (ARM_Recomp). There is no JIT (2026-11-21): the ACNL_RECOMP switch that
    // chose between the two is gone with it.
    cpu_cores.reserve(num_cores);
    for (u32 i = 0; i < num_cores; ++i) {
        cpu_cores.push_back(std::make_shared<ARM_Recomp>(*this, *memory, i, timing->TimerOf(i)));
    }
    running_core = cpu_cores[0].get();
    timing->SetCurrent(0);

    // The sound chip's stand-in (the project's own, acnl_audio) and its way out to the speakers
    sound_chip = std::make_unique<AcnlAudio::SoundChip>(*this, Memory(), Clock());
    sound_chip->SetOutput(Settings::values.output_device.GetValue());
    sound_chip->EnableStretching(Settings::values.enable_audio_stretching.GetValue());

    // The recomp's own system: its kernel and services are made at the first reschedule
    Os::InstallOwn(*this);

    if (!registered_image_interface) {
        registered_image_interface = std::make_shared<Frontend::ImageInterface>();
    }

    custom_tex_manager = std::make_unique<AcnlVideo::CustomTexManager>(*this);

    // (the recomp's own graphics service takes the GPU's interrupts when it is made)
    gpu = std::make_unique<AcnlVideo::GPU>(*this, emu_window, secondary_window);

    SetInfoLEDColor({});

    LOG_DEBUG(Core, "Initialized OK (memory mode {})", memory_mode);

    is_powered_on = true;

    return ResultStatus::Success;
}

AcnlVideo::GPU& System::GPU() {
    return *gpu;
}

::Os::Clock& System::Clock() {
    return *timing;
}

const ::Os::Clock& System::Clock() const {
    return *timing;
}

Os::Mem& System::Memory() {
    return *memory;
}

const Os::Mem& System::Memory() const {
    return *memory;
}

AcnlVideo::CustomTexManager& System::CustomTexManager() {
    return *custom_tex_manager;
}

const AcnlVideo::CustomTexManager& System::CustomTexManager() const {
    return *custom_tex_manager;
}

void System::RegisterImageInterface(std::shared_ptr<Frontend::ImageInterface> image_interface) {
    registered_image_interface = std::move(image_interface);
}

void System::Shutdown() {
    // Shutdown emulation session
    is_powered_on = false;

    gpu.reset();
    perf_stats.reset();
    custom_tex_manager.reset();
    Settings::values.mod_textures = Settings::values.mod_textures_there = false; // (the mods' packs: this run's only)
    sound_chip.reset();
    Os::ShutdownOwn(); // (the recomp's own system, before the memory and cores it stands on go)
    cpu_cores.clear();
    timing.reset();

    memory.reset();

    SetInfoLEDColor({});

    LOG_DEBUG(Core, "Shutdown OK");
}

void System::Reset() {
    // Shuts the system down and loads the game again
    Shutdown();
    [[maybe_unused]] const System::ResultStatus result =
        Load(*m_emu_window, m_filepath, m_secondary_window);
}

void System::ApplySettings() {
    if (gpu) {
#ifndef ANDROID
        gpu->Renderer().UpdateCurrentFramebufferLayout();
#endif
        auto& settings = gpu->Renderer().Settings();
        settings.bg_color_update_requested = true;
        settings.shader_update_requested = true;
    }

    if (IsPoweredOn()) {
        // ACNL recomp: a screen refresh faster than the 3DS's gets as much more emulated CPU (Native::InstallAll does
        // this at each start); a settings change in the game must keep it, or 120 Hz gets half the CPU per frame
        const u32 percent = Settings::values.cpu_clock_percentage.GetValue();
        const double scale = static_cast<double>(AcnlVideo::FRAME_TICKS) / AcnlVideo::RefreshTicks();
        Clock().SetSpeed(scale > 1.0 ? static_cast<u32>(std::ceil(percent * scale)) : percent);
        sound_chip->SetOutput(Settings::values.output_device.GetValue());
        sound_chip->EnableStretching(Settings::values.enable_audio_stretching.GetValue());

        Os::BindingsChanged(); // (the recomp's own input and camera services read the same settings)
        Os::CamerasChangedNow();
    }
}

} // namespace Core
