// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* Where the recomp's own system (os.h) meets what it still stands on of the emulator: its CPU cores, RAM and timer
   queue (core/core.h), the graphics chip's stand-in and renderers (acnl_video, the project's own), the sound chip's stand-in (acnl_audio, the project's own), input devices and cameras (core/frontend),
   used as libraries. The game's kernel, loader, services and storage are all the recomp's own. */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <unordered_map>
#include <fmt/format.h>
#include "acnl_audio/sound_chip.h"
#include "common/file_util.h"
#include "common/hacks/hack_manager.h"
#include "common/logging/log.h"
#include "acnl_settings/settings.h"
#include "core/arm/arm_interface.h"
#include "core/arm/recomp/os/os.h"
#include "core/arm/recomp/os/os_parts.h"
#include "core/arm/recomp/os/os_console.h"
#include "core/arm/recomp/os/os_cro.h"
#include "core/arm/recomp/os/os_disk.h"
#include "core/arm/recomp/os/os_kernel.h"
#include "core/arm/recomp/os/os_lock.h"
#include "core/arm/recomp/os/os_paths.h"
#include "core/arm/recomp/os/os_storage.h"
#include "core/arm/recomp/os/os_sysdata.h"
#include "core/core.h"
#include "core/arm/recomp/os/os_clock.h"
#include "core/frontend/camera/factory.h"
#include "core/frontend/camera/interface.h"
#include "core/arm/recomp/os/os_host_input.h"
#include "core/arm/recomp/os/os_mem.h"
#include "core/perf_stats.h"
#include "core/types3ds/cam.h"
#include "core/types3ds/dsp.h"
#include "core/types3ds/gsp_command.h"
#include "core/types3ds/gsp_framebuffer.h"
#include "core/types3ds/gsp_interrupt.h"
#include "acnl_video/gpu.h"
#include "acnl_video/pica/pica_core.h"
#include "acnl_video/rasterizer_interface.h"
#include "acnl_video/renderer_base.h"
#include "acnl_video/right_eye_disabler.h"

namespace Os {

namespace {

// ---- graphics: the project's own GPU stand-in (acnl_video) under the own gsp::Gpu ----
u64 GameTitleId(::Core::System& system);

class GfxPart final : public Gfx {
public:
    explicit GfxPart(Core::System& system_) : system(system_) {}
    u32 ReadReg(u32 offset) override {
        return system.GPU().ReadReg(kRegs + offset);
    }
    void WriteReg(u32 offset, u32 value) override {
        system.GPU().WriteReg(kRegs + offset, value);
    }
    void Execute(const u8* command) override {
        ::Service::GSP::Command c;
        std::memcpy(&c, command, sizeof(c));
        system.GPU().Execute(c);
    }
    void SetBufferSwap(u32 screen, const u32* info) override {
        ::Service::GSP::FrameBufferInfo fb{};
        fb.active_fb = info[0];
        fb.address_left = info[1];
        fb.address_right = info[2];
        fb.stride = info[3];
        fb.format = info[4];
        fb.shown_fb = info[5];
        fb.unknown = info[6];
        system.GPU().SetBufferSwap(screen, fb);
    }
    void ForceBlack(bool on) override {
        Pica::ColorFill fill{};
        fill.is_enabled.Assign(on);
        system.GPU().SetColorFill(fill);
    }
    void MemoryChanged(u32 addr, u32 size) override {
        system.Memory().RasterizerFlushVirtualRegion(addr, size, Os::FlushMode::FlushAndInvalidate);
    }
    void OnInterrupt(std::function<void(u32 id, u64 delay_ns)> handler) override {
        system.GPU().SetInterruptHandler(
            [handler = std::move(handler)](::Service::GSP::InterruptId id, u64 delay_ns) { handler(static_cast<u32>(id), delay_ns); });
    }
    void GameTakesScreens(bool first) override { // (what the emulator's own service does when the game acquires the right)
        const u64 program = GameTitleId(system);
        using Common::Hacks::HackAllowMode;
        using Common::Hacks::HackType;
        const bool right_eye = Common::Hacks::hack_manager.GetHackAllowMode(HackType::RIGHT_EYE_DISABLE, program) !=
                               HackAllowMode::DISALLOW;
        const bool shader_fixup = Common::Hacks::hack_manager.GetHackAllowMode(HackType::REQUIRES_SHADER_FIXUP, program,
                                                                              HackAllowMode::DISALLOW) != HackAllowMode::DISALLOW;
        late_copies = Common::Hacks::hack_manager.GetHackAllowMode(HackType::DELAY_TEXTURE_COPY_COMPLETION, program,
                                                                  HackAllowMode::DISALLOW) != HackAllowMode::DISALLOW;
        auto& gpu = system.GPU();
        gpu.ApplyPerProgramSettings(program);
        gpu.GetRightEyeDisabler().SetEnabled(right_eye);
        gpu.PicaCore().vs_setup.SetRequiresShaderFixup(shader_fixup);
        gpu.PicaCore().gs_setup.SetRequiresShaderFixup(shader_fixup);
        if (first) {
            gpu.Renderer().Rasterizer()->SwitchDiskResources(program);
        }
    }
    bool LateCopies() override {
        return late_copies;
    }
    bool SlowInterrupts() override {
        return Settings::values.simulate_3ds_gpu_timings.GetValue();
    }

private:
    static constexpr u32 kRegs = 0x1EB00000; // the GPU's registers in the 3DS's address space
    Core::System& system;
    bool late_copies = false;
};

// ---- sound: the project's own sound chip stand-in (acnl_audio) under the own dsp::DSP ----
class AudioPart final : public Audio {
public:
    explicit AudioPart(Core::System& system_) : system(system_) {}
    u16 RecvData(u32 reg) override {
        return system.Sound().RecvData(reg);
    }
    bool RecvDataIsReady(u32 reg) override {
        return system.Sound().RecvDataIsReady(reg);
    }
    void SetSemaphore(u16 value) override {
        system.Sound().SetSemaphore(value);
    }
    void PipeWrite(u32 pipe, const u8* data, u32 size) override {
        system.Sound().PipeWrite(static_cast<AcnlAudio::DspPipe>(pipe), std::span<const u8>(data, size));
    }
    u32 PipeReadable(u32 pipe) override {
        return static_cast<u32>(system.Sound().GetPipeReadableSize(static_cast<AcnlAudio::DspPipe>(pipe)));
    }
    std::vector<u8> PipeRead(u32 pipe, u32 size) override {
        return system.Sound().PipeRead(static_cast<AcnlAudio::DspPipe>(pipe), size);
    }
    void LoadComponent(const u8* program, u32 size) override {
        system.Sound().LoadComponent(std::span<const u8>(program, size));
    }
    void UnloadComponent() override {
        system.Sound().UnloadComponent();
    }
    void OnInterrupt(std::function<void(u32 type, u32 pipe)> handler) override {
        system.Sound().SetInterruptHandler(
            [this, handler = std::move(handler)](::Service::DSP::InterruptType type, AcnlAudio::DspPipe pipe) {
                std::scoped_lock lock{SystemLock()}; // (the chip may run on a thread of its own)
                handler(static_cast<u32>(type), static_cast<u32>(pipe));
            });
    }
    bool Headphones() override {
        return Settings::values.simulate_headphones_plugged.GetValue();
    }

private:
    Core::System& system;
};

// ---- controls: the emulator's input devices (the player's bindings) under the own hid:USER ----
std::atomic<u32> g_bindings{1}; // goes up whenever the player's bindings change (the settings windows say so)

class InputPart final : public Input {
public:
    explicit InputPart(Core::System& system_) : system(system_) {}
    Pad ReadPad() override {
        Load();
        using namespace Settings::NativeButton;
        Pad pad;
        // (the 3DS's bit of each button, in the order the settings list them from BUTTON_HID_BEGIN)
        static constexpr struct {
            int button, bit;
        } kBits[] = {{A, 0}, {B, 1}, {Select, 2}, {Start, 3}, {Right, 4}, {Left, 5}, {Up, 6}, {Down, 7}, {R, 8}, {L, 9}, {X, 10},
                     {Y, 11}, {Debug, 12}, {Gpio14, 13}};
        for (const auto& b : kBits) {
            if (buttons[b.button - BUTTON_HID_BEGIN]->GetStatus()) {
                pad.buttons |= 1u << b.bit;
            }
        }
        std::tie(pad.circle_x, pad.circle_y) = circle_pad->GetStatus();
        std::tie(pad.touch_x, pad.touch_y, pad.touching) = touch->GetStatus();
        if (!pad.touching && touch_from_button) {
            std::tie(pad.touch_x, pad.touch_y, pad.touching) = touch_from_button->GetStatus();
        }
        if (!pad.touching && controller_touch) {
            std::tie(pad.touch_x, pad.touch_y, pad.touching) = controller_touch->GetStatus();
        }
        return pad;
    }
    void ReadMotion(float* accel, float* gyro) override {
        Load();
        Common::Vec3<float> a, g;
        std::tie(a, g) = motion->GetStatus();
        accel[0] = a.x;
        accel[1] = a.y;
        accel[2] = a.z;
        gyro[0] = g.x;
        gyro[1] = g.y;
        gyro[2] = g.z;
    }
    float Slider3d() override {
        return Settings::values.factor_3d.GetValue() / 100.0f;
    }
    float Volume() override {
        return Settings::values.volume.GetValue();
    }
    float TimeStretch() override {
        return static_cast<float>(system.perf_stats->GetLastFrameTimeScale());
    }

private:
    void Load() { // (as the emulator's own service makes its devices)
        const u32 now = g_bindings.load();
        if (loaded == now) {
            return;
        }
        loaded = now;
        const auto& profile = Settings::values.current_input_profile;
        std::transform(profile.buttons.begin() + Settings::NativeButton::BUTTON_HID_BEGIN,
                       profile.buttons.begin() + Settings::NativeButton::BUTTON_HID_END, buttons.begin(),
                       ::HostInput::CreateDevice<::HostInput::ButtonDevice>);
        circle_pad = ::HostInput::CreateDevice<::HostInput::AnalogDevice>(profile.analogs[Settings::NativeAnalog::CirclePad]);
        motion = ::HostInput::CreateDevice<::HostInput::MotionDevice>(profile.motion_device);
        touch = ::HostInput::CreateDevice<::HostInput::TouchDevice>(profile.touch_device);
        controller_touch.reset();
        if (profile.use_touchpad && profile.controller_touch_device != "") {
            controller_touch = ::HostInput::CreateDevice<::HostInput::TouchDevice>(profile.controller_touch_device);
        }
        touch_from_button.reset();
        if (profile.use_touch_from_button) {
            touch_from_button = ::HostInput::CreateDevice<::HostInput::TouchDevice>("engine:touch_from_button");
        }
    }

    Core::System& system;
    u32 loaded = 0;
    std::array<std::unique_ptr<::HostInput::ButtonDevice>, Settings::NativeButton::NUM_BUTTONS_HID> buttons;
    std::unique_ptr<::HostInput::AnalogDevice> circle_pad;
    std::unique_ptr<::HostInput::MotionDevice> motion;
    std::unique_ptr<::HostInput::TouchDevice> touch, controller_touch, touch_from_button;
};

// ---- cameras: the front end's camera devices (the player's settings) under the own cam:u ----
std::atomic<bool> g_cameras_changed{false};

class CameraPart final : public Camera {
public:
    explicit CameraPart(std::unique_ptr<::Camera::CameraInterface> device_) : device(std::move(device_)) {}
    void StartCapture() override {
        device->StartCapture();
    }
    void StopCapture() override {
        device->StopCapture();
    }
    void SetResolution(u16 width, u16 height, u16 crop_x0, u16 crop_y0, u16 crop_x1, u16 crop_y1) override {
        device->SetResolution(::Service::CAM::Resolution{width, height, crop_x0, crop_y0, crop_x1, crop_y1});
    }
    void SetFlip(int flip) override {
        device->SetFlip(static_cast<::Service::CAM::Flip>(flip));
    }
    void SetEffect(int effect) override {
        device->SetEffect(static_cast<::Service::CAM::Effect>(effect));
    }
    void SetFormat(int format) override {
        device->SetFormat(static_cast<::Service::CAM::OutputFormat>(format));
    }
    void SetFrameRate(int rate) override {
        device->SetFrameRate(static_cast<::Service::CAM::FrameRate>(rate));
    }
    std::vector<u16> ReceiveFrame() override {
        return device->ReceiveFrame();
    }
    bool IsPreviewAvailable() override {
        return device->IsPreviewAvailable();
    }

private:
    std::unique_ptr<::Camera::CameraInterface> device;
};

u64 GameTitleId(::Core::System& system) {
    return system.TitleId();
}

std::unique_ptr<Camera> OpenCamera(int index) {
    return std::make_unique<CameraPart>(::Camera::CreateCamera(Settings::values.camera_name[index], Settings::values.camera_config[index],
                                                               static_cast<::Service::CAM::Flip>(Settings::values.camera_flip[index])));
}

class MachinePart final : public Machine {
public:
    explicit MachinePart(Core::System& system_) : system(system_) {
        timer = system.Clock().Register("ACNL own kernel", [this](std::uintptr_t id, int late) {
            const auto it = pending.find(id);
            if (it == pending.end()) {
                return;
            }
            std::function<void(s64)> fn = std::move(it->second);
            pending.erase(it);
            fn(late);
        });
    }
    u32 Cores() override {
        return system.GetNumCores();
    }
    u32 RunningCore() override {
        return system.GetRunningCore().GetID();
    }
    u32 Reg(int n) override {
        return system.GetRunningCore().GetReg(n);
    }
    void SetReg(int n, u32 value) override {
        system.GetRunningCore().SetReg(n, value);
    }
    void Save(u32 core, Regs& regs) override {
        ::Core::ARM_Interface::ThreadContext tc;
        system.GetCore(core).SaveContext(tc);
        FromContext(regs, tc);
    }
    void Load(u32 core, const Regs& regs, u32 tls) override {
        ::Core::ARM_Interface::ThreadContext tc;
        std::copy(std::begin(regs.r), std::end(regs.r), tc.cpu_registers.begin());
        tc.cpsr = regs.cpsr;
        std::copy(std::begin(regs.vfp), std::end(regs.vfp), tc.fpu_registers.begin());
        tc.fpscr = regs.fpscr;
        tc.fpexc = regs.fpexc;
        auto& cpu = system.GetCore(core);
        cpu.LoadContext(tc);
        cpu.SetCP15Register(CP15_THREAD_URO, tls);
    }
    void ClearExclusive(u32 core) override {
        system.GetCore(core).ClearExclusiveState();
    }
    void Stop() override {
        system.PrepareReschedule();
    }
    u64 Ticks() override {
        return system.Clock().Ticks();
    }
    void AddTicks(u64 ticks) override {
        system.GetRunningCore().GetTimer().AddTicks(ticks);
    }
    void After(s64 ticks, std::function<void(s64)> fn) override {
        const std::uintptr_t id = ++next_id;
        pending.emplace(id, std::move(fn));
        system.Clock().Schedule(ticks, timer, id);
    }
    void AfterOn(u32 core, s64 ticks, std::function<void(s64)> fn) override {
        const std::uintptr_t id = ++next_id;
        pending.emplace(id, std::move(fn));
        system.Clock().Schedule(ticks, timer, id, core);
    }
    u64 GlobalTicks() override {
        return static_cast<u64>(system.Clock().GlobalTicks());
    }
    u64 CoreTicks(u32 core) override {
        return system.GetCore(core).GetTimer().GetTicks();
    }
    void SetRunning(u32 core) override {
        system.SetRunningCore(core);
    }
    void Advance(u32 core) override {
        system.GetCore(core).GetTimer().Advance();
    }
    s64 MaxSlice(u32 core) override {
        return system.GetCore(core).GetTimer().GetMaxSliceLength();
    }
    void SetSlice(u32 core, s64 ticks) override {
        system.GetCore(core).GetTimer().SetNextSlice(ticks);
    }
    void Idle(u32 core) override {
        system.GetCore(core).GetTimer().Idle();
    }
    void Run(u32 core) override {
        system.GetCore(core).Run();
    }
    void StopCore(u32 core) override {
        system.GetCore(core).PrepareReschedule();
    }
    void SetLed3d(u8) override {} // (the recomp's own system pages hold these: os_pages.cpp)
    void SetSlider3d(float) override {}
    First MainThread() override { // (the recomp's own loader makes the first thread: there is none here)
        First first;
        first.id = 0;
        return first;
    }
    std::string UserDir() override {
        return FileUtil::GetUserPath(FileUtil::UserPath::UserDir);
    }
    bool NewModel() override {
        return Settings::values.is_new_3ds.GetValue();
    }

private:
    static void FromContext(Regs& regs, const ::Core::ARM_Interface::ThreadContext& tc) {
        std::copy(tc.cpu_registers.begin(), tc.cpu_registers.end(), std::begin(regs.r));
        regs.cpsr = tc.cpsr;
        std::copy(tc.fpu_registers.begin(), tc.fpu_registers.end(), std::begin(regs.vfp));
        regs.fpscr = tc.fpscr;
        regs.fpexc = tc.fpexc;
    }

    Core::System& system;
    Clock::Kind* timer = nullptr;
    std::unordered_map<std::uintptr_t, std::function<void(s64)>> pending;
    std::uintptr_t next_id = 0;
};

// ---- where a 3DS keeps a game's save and extra data on its SD card and in its system memory ----
constexpr char kSystemId[] = "00000000000000000000000000000000";
constexpr char kSdCardId[] = "00000000000000000000000000000000";
constexpr u64 kAcnlProgramId = 0x0004000000198E00;

std::string SaveDataPathFor(const std::string& sdmc, u64 program_id) {
    if (program_id == kAcnlProgramId && !Paths::Save().empty()) { // (the launcher's save library)
        return Paths::Save();
    }
    return fmt::format("{}Nintendo 3DS/{}/{}/title/{:08x}/{:08x}/data/00000001/", sdmc, kSystemId, kSdCardId,
                       static_cast<u32>(program_id >> 32), static_cast<u32>(program_id));
}

std::string ExtDataContainerPath(const std::string& mount_point, bool shared) {
    if (shared) {
        return fmt::format("{}data/{}/extdata/", mount_point, kSystemId);
    }
    return fmt::format("{}Nintendo 3DS/{}/{}/extdata/", mount_point, kSystemId, kSdCardId);
}

class AloneRam final : public Ram {
public:
    AloneRam(Core::System& system_, u32 memory_mode) : system(system_), regions(memory_mode), table(std::make_shared<Os::PageTable>()) {
        table->Clear();
        system.Memory().RegisterPageTable(table);
        system.Memory().UnmapRegion(*table, 0, 0x40000000);
        system.Memory().SetCurrentPageTable(table);
        for (u32 core = 0; core < system.GetNumCores(); core++) {
            system.GetCore(core).SetPageTable(table);
        }
    }
    ~AloneRam() override {
        system.Memory().UnregisterPageTable(table);
    }
    u8* Mem(u32 addr) override {
        return system.Memory().GetPointer(addr);
    }
    void ReadBlock(u32 addr, void* out, u32 size) override {
        system.Memory().ReadBlock(addr, out, size);
    }
    void WriteBlock(u32 addr, const void* in, u32 size) override {
        system.Memory().WriteBlock(addr, in, size);
    }
    bool Valid(u32 addr) override {
        const u32 page = addr >> 12;
        return table->pointers[page] != nullptr || table->kinds[page] != PageKind::Unmapped;
    }
    u8* At(u32 offset) override {
        return system.Memory().GetFCRAMPointer(offset);
    }
    bool Holds(const u8* host, u32* offset) override {
        const u8* const base = system.Memory().GetFCRAMPointer(0);
        const std::size_t size = Settings::values.is_new_3ds.GetValue() ? Os::FCRAM_N3DS_SIZE : Os::FCRAM_SIZE;
        if (!host || host < base || host >= base + size) {
            return false;
        }
        *offset = static_cast<u32>(host - base);
        return true;
    }
    void Region(u32 region, u32* base, u32* size) override {
        regions.Region(region, base, size);
    }
    std::vector<Piece> TakeHigh(u32 region, u32 size) override {
        return regions.TakeHigh(region, size);
    }
    bool TakeLow(u32 region, u32 size, u32* offset) override {
        return regions.TakeLow(region, size, offset);
    }
    bool TakeAt(u32 region, u32 offset, u32 size) override {
        return regions.TakeAt(region, offset, size);
    }
    void Give(u32 region, u32 offset, u32 size) override {
        regions.Give(region, offset, size);
    }
    void Map(u32 addr, u32 size, u32 offset) override {
        system.Memory().MapMemoryRegion(*table, addr, size, system.Memory().GetFCRAMPointer(offset));
    }
    void Unmap(u32 addr, u32 size) override {
        system.Memory().UnmapRegion(*table, addr, size);
    }
    Start Loaded() override { // (nothing was loaded: the recomp's own loader starts from an empty address space)
        Start start;
        start.loaded = false;
        start.process_id = 11; // (the number the emulator's kernel gives the first program)
        start.new_model = Settings::values.is_new_3ds.GetValue();
        return start;
    }
    void Reset() override {}
    void MapSystemPages(u8** config, u8** shared) override {
        LOG_CRITICAL(Core_ARM11, "os: the system pages are the recomp's own (os_pages.cpp); there are no others to show");
        *config = *shared = nullptr;
    }
    void MapHost(u32 addr, u32 size, u8* host) override {
        system.Memory().MapMemoryRegion(*table, addr, size, host);
    }
    u8* MapPhysical(u32 addr, u32 size, u32 physical) override {
        u8* const host = system.Memory().GetPhysicalPointer(physical);
        if (host == nullptr) {
            return nullptr;
        }
        system.Memory().MapMemoryRegion(*table, addr, size, host);
        return host;
    }

private:
    Core::System& system;
    Regions regions;
    std::shared_ptr<Os::PageTable> table;
};

/// Storage there is none of: what the recomp's own storage hands anything it does not have itself.
class NoStorage final : public Storage {
public:
    u32 OpenArchive(u32 id, const LowPath&, u64*) override {
        LOG_ERROR(Core_ARM11, "os: storage: archive {:08X} is not among the recomp's own", id);
        return None();
    }
    u32 CloseArchive(u64) override {
        return None();
    }
    u32 OpenFile(u64, const LowPath&, u32, u32, std::unique_ptr<FileData>*) override {
        return None();
    }
    u32 OpenDirectory(u64, const LowPath&, std::unique_ptr<DirData>*) override {
        return None();
    }
    u32 DeleteFile(u64, const LowPath&) override {
        return None();
    }
    u32 RenameFile(u64, const LowPath&, u64, const LowPath&) override {
        return None();
    }
    u32 DeleteDirectory(u64, const LowPath&, bool) override {
        return None();
    }
    u32 CreateFile(u64, const LowPath&, u64, u32) override {
        return None();
    }
    u32 CreateDirectory(u64, const LowPath&, u32) override {
        return None();
    }
    u32 RenameDirectory(u64, const LowPath&, u64, const LowPath&) override {
        return None();
    }
    u32 FreeBytes(u64, u64*) override {
        return None();
    }
    u32 Control(u64, u32, u8*, u32, u8*, u32) override {
        return None();
    }
    u32 FormatSave(const Format&, u32, u32) override {
        return None();
    }
    u32 FormatInfo(u32, const LowPath&, Format*) override {
        return None();
    }
    u32 CreateExtData(u32, u8, u32, u32, const u8*, u32, const Format&, u64) override {
        return None();
    }
    u32 DeleteExtData(u32, u8, u32, u32) override {
        return None();
    }
    u32 MediaResource(u32, Resource*) override {
        return None();
    }
    bool SdCard() override {
        return false;
    }

private:
    static u32 None() {
        return Disk::ResultNotFound.raw;
    }
};

// ---- this start: the game file, read by the recomp's own loader before anything else is set up ----
std::optional<Program> g_program;
std::string g_rom_path; // the game file of this start (PrepareAlone)
u64 g_title_id = 0;     // its title ID, read by the recomp's own loader

/// A start of the game on the recomp's own system: its kernel, and the emulator's parts it stands on.
struct OwnSystem {
    explicit OwnSystem(Core::System& system) : machine(system), gfx(system), audio(system), input(system) {
        // The console's settings file and wireless address: made as a new 3DS has them when there are none yet
        // (a first start on this PC or phone)
        Console::EnsureSettings();
        // The game from the recomp's own loader (read before the rest was set up: PrepareAlone)
        program = std::move(g_program);
        g_program.reset();
        const bool new_model = Settings::values.is_new_3ds.GetValue();
        const u32 mode = MemoryMode(*program, new_model);
        // The page table and the RAM's bookkeeping are the recomp's own
        ram = std::make_unique<AloneRam>(system, mode);
        // The system's two pages and the clock (os_pages.cpp)
        PagesConfig pc;
        pc.fixed_clock = Settings::values.init_clock.GetValue() == Settings::InitClock::FixedTime;
        pc.fixed_time = static_cast<s64>(Settings::values.init_time.GetValue());
        pc.clock_offset = static_cast<s64>(Settings::values.init_time_offset.GetValue());
        pc.memory_mode = mode;
        u32 base = 0;
        ram->Region(0, &base, &pc.app_memory);
        ram->Region(1, &base, &pc.system_memory);
        ram->Region(2, &base, &pc.base_memory);
        if (new_model && program->new_model_mode == 0) {
            // (a game made for the old model on a New 3DS is told the old model's share)
            pc.app_memory = program->system_mode == 2 ? 0x06000000 : program->system_mode == 3 ? 0x05000000 : 0x04000000;
        }
        pc.slider_3d = Settings::values.factor_3d.GetValue() / 100.0f;
        pc.mac_file = FileUtil::GetUserPath(FileUtil::UserPath::SysDataDir) + "/mac.txt";
        pages = MakePages(machine, pc);
        // The game's address space (os_space.cpp), code modules (os_cro.cpp) and files (os_storage.cpp)
        space = MakeSpace(*ram, &*program, pages.get());
        linker = MakeLinker(*space, [&system](u32 addr, u32 size) { system.InvalidateCacheRange(addr, size); });
        storage = MakeStorage(Where(system), no_storage);
        Parts parts{machine,
                    *space,
                    *storage,
                    gfx,
                    audio,
                    input,
                    *linker,
                    [](int index) { return OpenCamera(index); },
                    [] { return g_cameras_changed.exchange(false); },
                    program->program_id,
                    &*program,
                    pages.get(),
                    {}};
        kernel = MakeKernel(parts);
        std::string names;
        for (const Entry& e : Services()) {
            kernel->AddService(e);
            names += (names.empty() ? "" : ", ") + std::string(e.name);
        }
        LOG_INFO(Core_ARM11, "os: its services: {}", names);
    }
    /// Where the game's files are on the PC, from the emulator's settings and what the launcher set up.
    static StorageConfig Where(Core::System& system) {
        StorageConfig c;
        c.rom_path = g_rom_path;
        const u64 program_id = system.TitleId();
        const u32 high = static_cast<u32>(program_id >> 32), low = static_cast<u32>(program_id);
        const std::string sdmc = FileUtil::GetUserPath(FileUtil::UserPath::SDMCDir);
        const std::string nand = FileUtil::GetUserPath(FileUtil::UserPath::NANDDir);
        const std::string sd_titles = fmt::format("{}Nintendo 3DS/{}/{}/title/", sdmc, kSystemId, kSdCardId);
        // The save: in the launcher's library when it set that up, else where a 3DS keeps it on the SD card
        c.save_dir = SaveDataPathFor(sdmc, program_id);
        c.save_metadata = !Paths::SaveMetadata().empty() && !Paths::Save().empty()
                              ? Paths::SaveMetadata()
                              : fmt::format("{}{:08x}/{:08x}/data/00000001.metadata", sd_titles, high, low);
        c.game_extdata = Paths::ExtData();
        c.sd_extdata = ExtDataContainerPath(sdmc, false);
        c.nand_extdata = ExtDataContainerPath(nand, true);
        c.sdmc_dir = sdmc;
        c.sd_card = Settings::values.use_virtual_sd.GetValue() && FileUtil::CreateFullPath(sdmc);
        c.nand_titles = fmt::format("{}{}/title/", nand, kSystemId);
        c.update_title = fmt::format("{}0004000e/{:08x}/content/", sd_titles, low);
        for (const std::string& mod : Paths::Mods(program_id)) {
            StorageConfig::Layer layer;
            layer.root = mod;
            layer.romfs = mod + "romfs/";
            layer.romfs_ext = mod + "romfs_ext/";
            for (const auto& [folder, at] : Paths::AssetFolders()) {
                if (FileUtil::Exists(mod + folder)) {
                    layer.mounts.emplace_back(mod + folder, at);
                }
            }
            layer.data = FileUtil::Exists(layer.romfs) || FileUtil::Exists(layer.romfs_ext) || !layer.mounts.empty();
            c.layers.push_back(std::move(layer));
        }
        c.system_data = [](u32 title_high, u32 title_low) { return BuiltInSystemArchive(title_high, title_low); };
        return c;
    }

    MachinePart machine;
    GfxPart gfx;
    AudioPart audio;
    InputPart input;
    NoStorage no_storage;
    std::optional<Program> program;
    std::unique_ptr<AloneRam> ram;
    std::unique_ptr<SystemPages> pages;
    std::unique_ptr<Space> space;
    std::unique_ptr<Linker> linker;
    std::unique_ptr<Storage> storage;
    std::unique_ptr<OwnKernel> kernel;
};

std::unique_ptr<OwnSystem> g_own;
Core::System* g_system = nullptr;

OwnKernel& TheKernel() {
    if (!g_own) {
        g_own = std::make_unique<OwnSystem>(*g_system);
    }
    return *g_own->kernel;
}

} // namespace

void BindingsChanged() {
    g_bindings++;
}

void CamerasChangedNow() {
    g_cameras_changed = true;
}

void KernelReschedule(u32 core) {
    TheKernel().Reschedule(core);
}

// ---- work other threads hand to the game's thread ----
// The kernel's own state (the timer queue, the ready lists, the pending timers) is only ever touched by the game's
// thread, without a lock. What another thread wants done in there (the window's or the phone app's amiibo menu:
// loading one signals events and starts a timer) is queued and done here, between two turns of the kernel. If the
// game's thread does not come by (the game is paused, or stopping), the caller does it itself after a moment, under
// the system lock: the game's thread is then parked. (2026-11-28: it was always done on the caller's thread, while
// the game's thread could be in the middle of the same lists.)
namespace {
struct MailJob {
    std::function<void()> fn;
    bool done = false;
};
std::mutex g_mail_lock;
std::condition_variable g_mail_done;
std::vector<std::shared_ptr<MailJob>> g_mail;
std::atomic<bool> g_mail_waiting{false};

void DrainMail() {
    std::vector<std::shared_ptr<MailJob>> jobs;
    std::unique_lock system{SystemLock(), std::defer_lock};
    {
        std::scoped_lock lock{g_mail_lock};
        if (g_mail.empty() || !system.try_lock()) { // (the lock is taken: next turn, or the caller does it itself)
            return;
        }
        jobs.swap(g_mail);
        g_mail_waiting = false;
    }
    for (const auto& job : jobs) {
        job->fn();
    }
    system.unlock();
    {
        std::scoped_lock lock{g_mail_lock};
        for (const auto& job : jobs) {
            job->done = true;
        }
    }
    g_mail_done.notify_all();
}

void OnGameThread(std::function<void()> fn) {
    const auto job = std::make_shared<MailJob>();
    job->fn = std::move(fn);
    std::unique_lock lock{g_mail_lock};
    g_mail.push_back(job);
    g_mail_waiting = true;
    if (g_mail_done.wait_for(lock, std::chrono::milliseconds(300), [&] { return job->done; })) {
        return;
    }
    const auto it = std::find(g_mail.begin(), g_mail.end(), job);
    if (it == g_mail.end()) { // (the game's thread has it right now)
        g_mail_done.wait(lock, [&] { return job->done; });
        return;
    }
    g_mail.erase(it);
    lock.unlock();
    std::scoped_lock system{SystemLock()};
    job->fn();
}
} // namespace

void KernelRunOnce() {
    if (g_mail_waiting.load(std::memory_order_relaxed)) [[unlikely]] {
        DrainMail();
    }
    TheKernel().RunOnce();
}

void KernelSvc(u32 number) {
    Core::System& system = *g_system;
    system.perf_stats->BeginSVCProcessing();
    {
        std::scoped_lock lock{SystemLock()}; // (other threads of the program reach into the system too)
        TheKernel().Svc(number);
    }
    system.perf_stats->EndSVCProcessing();
}

bool PrepareAlone(const std::string& rom_path) {
    g_program.reset();
    g_rom_path = rom_path;
    g_title_id = ProgramIdOf(rom_path);
    std::string why;
    std::optional<Program> program = LoadProgram(rom_path, &why);
    if (!program) {
        LOG_CRITICAL(Core_ARM11, "os: the recomp's own loader cannot start this game file: {}", why);
        return false;
    }
    g_program = std::move(program);
    LOG_INFO(Core_ARM11, "os: the game file is read by the recomp's own loader");
    return true;
}

u64 PreparedTitleId() {
    return g_title_id;
}

u32 PreparedMemoryMode() {
    return g_program ? MemoryMode(*g_program, Settings::values.is_new_3ds.GetValue()) : 0;
}

u64 GameTitleIdOf(const std::string& rom_path) {
    return ProgramIdOf(rom_path);
}

std::vector<u8> GameIconOf(const std::string& rom_path) {
    return IconOf(rom_path);
}

AmiiboMenu::AmiiboMenu(Core::System& system) {
    there = system.IsPoweredOn() && OwnAmiiboSlot() != nullptr;
}
bool AmiiboMenu::IsSearchingForAmiibos() {
    AmiiboSlot* const slot = OwnAmiiboSlot();
    return slot && slot->Searching();
}
bool AmiiboMenu::IsTagActive() {
    AmiiboSlot* const slot = OwnAmiiboSlot();
    return slot && slot->Active();
}
bool AmiiboMenu::LoadAmiibo(const std::string& path) {
    bool ok = false;
    OnGameThread([&] {
        AmiiboSlot* const slot = OwnAmiiboSlot();
        ok = slot && slot->Load(path);
    });
    return ok;
}
void AmiiboMenu::RemoveAmiibo() {
    OnGameThread([] {
        if (AmiiboSlot* const slot = OwnAmiiboSlot()) {
            slot->Remove();
        }
    });
}

void ShutdownOwn() {
    const bool had = g_own != nullptr;
    // What the game wrote to its save and did not commit yet goes on the disk, before its connections go (some of
    // them can outlive the system: os_disk.cpp)
    Disk::PutHeldOnDisk();
    Disk::ForgetHeld();
    g_own.reset();
    g_program.reset();
    if (had && std::getenv("ACNL_TEST_STOP_AFTER")) {
        // (a test that closes the game: an error-level line is written to the log file at once, info lines wait)
        LOG_ERROR(Core_ARM11, "os: the recomp's own system is closed");
    } else if (had) {
        LOG_INFO(Core_ARM11, "os: the recomp's own system is closed");
    }
}

void InstallOwn(Core::System& system) {
    g_own.reset();
    g_system = &system;
    // The whole start runs on the recomp's own kernel (os_kernel.h), with every service its own. It is made when the
    // game first runs.
    LOG_INFO(Core_ARM11, "os: this start runs on the recomp's own system");
}

} // namespace Os
