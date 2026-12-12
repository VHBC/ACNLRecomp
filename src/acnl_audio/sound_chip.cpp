// Copyright 2017-2026 Citra Emulator Project / Azahar Emulator Project / 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// The stand-in for the console's sound chip (sound_chip.h).
// (ACNL recomp: the project's own since 2026-11-21; it was the emulator's audio_core/hle/hle.cpp and
//  audio_core/dsp_interface.cpp, here in one.)

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include "acnl_audio/chip/common.h"
#include "acnl_audio/chip/mixers.h"
#include "acnl_audio/chip/shared_memory.h"
#include "acnl_audio/chip/source.h"
#include "acnl_audio/output.h"
#include "acnl_audio/sound_chip.h"
#include "acnl_audio/time_stretch.h"
#include "acnl_audio/types.h"
#include "acnl_settings/settings.h"
#include "common/assert.h"
#include "common/common_types.h"
#include "common/hash.h"
#include "common/logging/log.h"
#include "common/ring_buffer.h"
#include "core/arm/recomp/os/os_clock.h"
#include "core/arm/recomp/os/os_mem.h"
#include "core/core.h"

using InterruptType = Service::DSP::InterruptType;

namespace AcnlAudio {

// The value below is the "perfect" mathematical ratio of ARM11 cycles per audio frame, samples per
// frame * teaklite cycles per sample * 2 ARM11 cycles/teaklite cycle
// (160 * 4096 * 2) = (1310720)
//
// This value has been verified against a rough hardware test with hardware and LLE
static constexpr u64 audio_frame_ticks = samples_per_frame * 4096 * 2ull; ///< Units: ARM11 cycles

struct SoundChip::Impl final {
    Impl(Core::System& system, Os::Mem& memory, Os::Clock& clock);
    ~Impl();

    // ---- the chip ----

    void Initialize();
    void Sleep();
    void Wakeup();

    void ResetPipes();
    void WriteU16(DspPipe pipe_number, u16 value);
    void AudioPipeWriteStructAddresses();

    std::size_t CurrentRegionIndex() const;
    Chip::SharedMemory& ReadRegion();
    Chip::SharedMemory& WriteRegion();

    StereoFrame16 GenerateCurrentFrame();
    bool Tick();
    void AudioTickCallback(s64 cycles_late);

    // ---- on to the speakers ----

    void OutputFrame(StereoFrame16 frame);
    void OutputCallback(s16* buffer, std::size_t num_frames);

    Core::System& system;
    Os::Clock& clock;
    Os::Clock::Kind* tick_event{};

    DspState dsp_state = DspState::Off;
    std::array<std::vector<u8>, num_dsp_pipe> pipe_data{};

    Chip::DspMemory* dsp_memory;        ///< the memory the game shares with the chip
    Chip::DspMemory backup_dsp_memory;  ///< (kept while the chip sleeps)

    std::array<Chip::Source, Chip::num_sources> sources{{
        Chip::Source(0),  Chip::Source(1),  Chip::Source(2),  Chip::Source(3),  Chip::Source(4),
        Chip::Source(5),  Chip::Source(6),  Chip::Source(7),  Chip::Source(8),  Chip::Source(9),
        Chip::Source(10), Chip::Source(11), Chip::Source(12), Chip::Source(13), Chip::Source(14),
        Chip::Source(15), Chip::Source(16), Chip::Source(17), Chip::Source(18), Chip::Source(19),
        Chip::Source(20), Chip::Source(21), Chip::Source(22), Chip::Source(23),
    }};
    Chip::Mixers mixers{};

    InterruptHandler interrupt_handler{};

    std::atomic<bool> enable_time_stretching = false;
    std::atomic<bool> performing_time_stretching = false;
    std::atomic<bool> flushing_time_stretcher = false;
    Common::RingBuffer<s16, 0x2000, 2> fifo; ///< finished frames, waiting for the output to ask for them
    std::array<s16, 2> last_frame{};
    TimeStretcher time_stretcher;
    // The way out to the speakers. Made anew only when the device chosen changes (2026-11-28: at every settings
    // change, so each step of the volume slider closed and reopened the sound device), or when the device was lost.
    std::mutex output_lock;                ///< held to make or drop `output`
    std::string output_name;               ///< the device it was made for
    std::atomic<bool> output_lost{false};  ///< its device went away (set on the output's thread)
    std::chrono::steady_clock::time_point output_retry{};
    void MakeOutput();                     ///< (output_lock held)
    std::unique_ptr<Output> output; ///< (last: its thread uses the members above)
};

SoundChip::Impl::Impl(Core::System& system_, Os::Mem& memory, Os::Clock& clock_)
    : system(system_), clock(clock_) {
    dsp_memory = reinterpret_cast<Chip::DspMemory*>(memory.GetDspMemory(0));
    dsp_memory->raw_memory.fill(0);

    for (auto& source : sources) {
        source.SetMemory(memory);
    }

    tick_event = clock.Register("AcnlAudio::SoundChip frame", [this](u64, s64 cycles_late) {
        this->AudioTickCallback(cycles_late);
    });
    clock.Schedule(audio_frame_ticks, tick_event);
}

SoundChip::Impl::~Impl() {
    output.reset(); // (its thread stops asking for samples before the rest goes)
    clock.Unschedule(tick_event, 0);
}

void SoundChip::Impl::Initialize() {
    // TODO(PabloMK7): This is NOT the right way to do this,
    // but it is close enough. This makes sure the DSP state
    // is clean and consistent every time the HW is initialized,
    // but what is exactly reset needs to be figured out.
    dsp_memory->raw_memory.fill(0);
    mixers.Reset();
    for (auto& s : sources) {
        s.Reset();
    }
    ResetPipes();
}

void SoundChip::Impl::Sleep() {
    // TODO(PabloMK7): This is NOT the right way to do this,
    // but it is close enough. What state is saved on
    // real hardware still not figured out.
    backup_dsp_memory.raw_memory = dsp_memory->raw_memory;
    mixers.Sleep();
    for (auto& s : sources) {
        s.Sleep();
    }
}

void SoundChip::Impl::Wakeup() {
    // TODO(PabloMK7): This is NOT the right way to do this,
    // but it is close enough. What state is restored on
    // real hardware still not figured out.
    dsp_memory->raw_memory = backup_dsp_memory.raw_memory;
    backup_dsp_memory.raw_memory.fill(0);
    mixers.Wakeup();
    for (auto& s : sources) {
        s.Wakeup();
    }
    ResetPipes();
}

void SoundChip::Impl::ResetPipes() {
    for (auto& data : pipe_data) {
        data.clear();
    }
}

void SoundChip::Impl::WriteU16(DspPipe pipe_number, u16 value) {
    const std::size_t pipe_index = static_cast<std::size_t>(pipe_number);

    std::vector<u8>& data = pipe_data.at(pipe_index);
    // Little endian
    data.emplace_back(value & 0xFF);
    data.emplace_back(value >> 8);
}

void SoundChip::Impl::AudioPipeWriteStructAddresses() {
    // These struct addresses are DSP dram addresses.
    // See also: DSP_DSP::ConvertProcessAddressFromDspDram
    static const std::array<u16, 15> struct_addresses = {
        0x8000 + offsetof(Chip::SharedMemory, frame_counter) / 2,
        0x8000 + offsetof(Chip::SharedMemory, source_configurations) / 2,
        0x8000 + offsetof(Chip::SharedMemory, source_statuses) / 2,
        0x8000 + offsetof(Chip::SharedMemory, adpcm_coefficients) / 2,
        0x8000 + offsetof(Chip::SharedMemory, dsp_configuration) / 2,
        0x8000 + offsetof(Chip::SharedMemory, dsp_status) / 2,
        0x8000 + offsetof(Chip::SharedMemory, final_samples) / 2,
        0x8000 + offsetof(Chip::SharedMemory, intermediate_mix_samples) / 2,
        0x8000 + offsetof(Chip::SharedMemory, compressor) / 2,
        0x8000 + offsetof(Chip::SharedMemory, dsp_debug) / 2,
        0x8000 + offsetof(Chip::SharedMemory, unknown10) / 2,
        0x8000 + offsetof(Chip::SharedMemory, unknown11) / 2,
        0x8000 + offsetof(Chip::SharedMemory, unknown12) / 2,
        0x8000 + offsetof(Chip::SharedMemory, unknown13) / 2,
        0x8000 + offsetof(Chip::SharedMemory, unknown14) / 2,
    };

    // Begin with a u16 denoting the number of structs.
    WriteU16(DspPipe::Audio, static_cast<u16>(struct_addresses.size()));
    // Then write the struct addresses.
    for (u16 addr : struct_addresses) {
        WriteU16(DspPipe::Audio, addr);
    }
    // Signal that we have data on this pipe.
    interrupt_handler(InterruptType::Pipe, DspPipe::Audio);
}

std::size_t SoundChip::Impl::CurrentRegionIndex() const {
    // The region with the higher frame counter is chosen unless there is wraparound.
    // This function only returns a 0 or 1.
    const u16 frame_counter_0 = dsp_memory->region_0.frame_counter;
    const u16 frame_counter_1 = dsp_memory->region_1.frame_counter;

    if (frame_counter_0 == 0xFFFFu && frame_counter_1 != 0xFFFEu) {
        // Wraparound has occurred.
        return 1;
    }

    if (frame_counter_1 == 0xFFFFu && frame_counter_0 != 0xFFFEu) {
        // Wraparound has occurred.
        return 0;
    }

    return (frame_counter_0 > frame_counter_1) ? 0 : 1;
}

Chip::SharedMemory& SoundChip::Impl::ReadRegion() {
    return CurrentRegionIndex() == 0 ? dsp_memory->region_0 : dsp_memory->region_1;
}

Chip::SharedMemory& SoundChip::Impl::WriteRegion() {
    return CurrentRegionIndex() != 0 ? dsp_memory->region_0 : dsp_memory->region_1;
}

StereoFrame16 SoundChip::Impl::GenerateCurrentFrame() {
    Chip::SharedMemory& read = ReadRegion();
    Chip::SharedMemory& write = WriteRegion();

    std::array<QuadFrame32, 3> intermediate_mixes = {};

    // Generate intermediate mixes
    for (std::size_t i = 0; i < Chip::num_sources; i++) {
        write.source_statuses.status[i] =
            sources[i].Tick(read.source_configurations.config[i], read.adpcm_coefficients.coeff[i]);
        for (std::size_t mix = 0; mix < 3; mix++) {
            sources[i].MixInto(intermediate_mixes[mix], mix);
        }
    }

    // Generate final mix
    write.dsp_status = mixers.Tick(read.dsp_configuration, read.intermediate_mix_samples,
                                   write.intermediate_mix_samples, intermediate_mixes);

    StereoFrame16 output_frame = mixers.GetOutput();

    // Write current output frame to the shared memory region
    for (std::size_t samplei = 0; samplei < output_frame.size(); samplei++) {
        for (std::size_t channeli = 0; channeli < output_frame[0].size(); channeli++) {
            write.final_samples.pcm16[samplei][channeli] = s16_le(output_frame[samplei][channeli]);
        }
    }

    return output_frame;
}

bool SoundChip::Impl::Tick() {
    const bool is_on = dsp_state == DspState::On;

    if (is_on) {
        // TODO: Check dsp::DSP semaphore (which indicates emulated application has finished writing
        // to shared memory region)
        StereoFrame16 current_frame = GenerateCurrentFrame();

        OutputFrame(std::move(current_frame));
    }

    return is_on;
}

void SoundChip::Impl::AudioTickCallback(s64 cycles_late) {
    if (Tick()) {
        // TODO(merry): Signal all the other interrupts as appropriate.
        interrupt_handler(InterruptType::Pipe, DspPipe::Audio);
    }

    // Reschedule recurrent event
    const double time_scale =
        Settings::values.enable_realtime_audio
            ? std::max(0.01, // Arbitrary small value to prevent time_scale from approaching zero
                       system.GetStableFrameTimeScale())
            : 1.0;
    s64 adjusted_ticks = static_cast<s64>(audio_frame_ticks / time_scale - cycles_late);
    clock.Schedule(adjusted_ticks, tick_event);
}

void SoundChip::Impl::OutputFrame(StereoFrame16 frame) {
    // The device went away (headphones switched off, a headset unplugged): opened again, every two seconds until
    // it works; a named device that is gone falls back to the default one (output.cpp).
    if (output_lost.load(std::memory_order_relaxed)) [[unlikely]] {
        const auto now = std::chrono::steady_clock::now();
        if (now >= output_retry) {
            output_retry = now + std::chrono::seconds(2);
            if (std::unique_lock lock{output_lock, std::try_to_lock}; lock.owns_lock()) {
                LOG_WARNING(Audio_DSP, "the sound device was lost: opening it again");
                MakeOutput();
            }
        }
    }
    fifo.Push(frame.data(), frame.size()); // (with nobody playing it just fills up)
}

void SoundChip::Impl::MakeOutput() {
    // The stream in use goes first, so the two never ask for samples at once
    output.reset();
    output_lost = false;
    output = std::make_unique<Output>(
        output_name, [this](s16* buffer, std::size_t num_frames) { OutputCallback(buffer, num_frames); },
        [this] { output_lost = true; });
}

// (on the output's thread)
void SoundChip::Impl::OutputCallback(s16* buffer, std::size_t num_frames) {
    // Determine if we should stretch based on the current emulation speed.
    // TODO: Only activate audio stretching when emulation speed goes below 95% threshold
    //       (see #2487) -OS
    if (performing_time_stretching && !enable_time_stretching) {
        // If we just stopped stretching, flush the stretcher before returning to normal output.
        flushing_time_stretcher = true;
    }
    performing_time_stretching = enable_time_stretching.load();

    std::size_t frames_written = 0;
    if (performing_time_stretching) {
        const std::vector<s16> in{fifo.Pop()};
        const std::size_t num_in{in.size() / 2};
        frames_written = time_stretcher.Process(in.data(), num_in, buffer, num_frames);
    } else {
        if (flushing_time_stretcher) {
            time_stretcher.Flush();
            frames_written = time_stretcher.Process(nullptr, 0, buffer, num_frames);
            flushing_time_stretcher = false;

            // Make sure any frames that did not fit are cleared from the time stretcher,
            // so that they do not bleed into the next time the stretcher is enabled.
            time_stretcher.Clear();
        }
        frames_written += fifo.Pop(buffer, num_frames - frames_written);
    }

    if (frames_written > 0) {
        std::memcpy(&last_frame[0], buffer + 2 * (frames_written - 1), 2 * sizeof(s16));
    }

    // Hold last emitted frame; this prevents popping.
    for (std::size_t i = frames_written; i < num_frames; i++) {
        std::memcpy(buffer + 2 * i, &last_frame[0], 2 * sizeof(s16));
    }

    // Implementation of the hardware volume slider
    // A cubic curve is used to approximate a linear change in human-perceived loudness
    const float linear_volume = std::clamp(Settings::Volume(), 0.0f, 1.0f);
    if (linear_volume != 1.0) {
        const float volume_scale_factor = linear_volume * linear_volume * linear_volume;
        for (std::size_t i = 0; i < num_frames; i++) {
            buffer[i * 2 + 0] = static_cast<s16>(buffer[i * 2 + 0] * volume_scale_factor);
            buffer[i * 2 + 1] = static_cast<s16>(buffer[i * 2 + 1] * volume_scale_factor);
        }
    }
}

// ---- the chip as the rest of the program sees it ----

SoundChip::SoundChip(Core::System& system, Os::Mem& memory, Os::Clock& clock)
    : impl(std::make_unique<Impl>(system, memory, clock)) {}

SoundChip::~SoundChip() = default;

u16 SoundChip::RecvData(u32 register_number) {
    ASSERT_MSG(register_number == 0, "Unknown register_number {}", register_number);

    // Application reads this after requesting DSP shutdown, to verify the DSP has indeed shutdown
    // or slept.

    switch (impl->dsp_state) {
    case DspState::On:
        return 0;
    case DspState::Off:
    case DspState::Sleeping:
        return 1;
    default:
        UNREACHABLE();
        break;
    }
}

bool SoundChip::RecvDataIsReady(u32 register_number) const {
    ASSERT_MSG(register_number == 0, "Unknown register_number {}", register_number);
    return true;
}

void SoundChip::SetSemaphore(u16 semaphore_value) {
    // Nothing to do: the tables are read at the next sound frame
}

std::vector<u8> SoundChip::PipeRead(DspPipe pipe_number, std::size_t length) {
    const std::size_t pipe_index = static_cast<std::size_t>(pipe_number);

    if (pipe_index >= num_dsp_pipe) {
        LOG_ERROR(Audio_DSP, "pipe_number = {} invalid", pipe_index);
        return {};
    }

    if (length > UINT16_MAX) { // Can only read at most UINT16_MAX from the pipe
        LOG_ERROR(Audio_DSP, "length of {} greater than max of {}", length, UINT16_MAX);
        return {};
    }

    std::vector<u8>& data = impl->pipe_data[pipe_index];

    if (length > data.size()) {
        LOG_WARNING(
            Audio_DSP,
            "pipe_number = {} is out of data, application requested read of {} but {} remain",
            pipe_index, length, data.size());
        length = static_cast<u32>(data.size());
    }

    if (length == 0)
        return {};

    std::vector<u8> ret(data.begin(), data.begin() + length);
    data.erase(data.begin(), data.begin() + length);
    return ret;
}

std::size_t SoundChip::GetPipeReadableSize(DspPipe pipe_number) const {
    const std::size_t pipe_index = static_cast<std::size_t>(pipe_number);

    if (pipe_index >= num_dsp_pipe) {
        LOG_ERROR(Audio_DSP, "pipe_number = {} invalid", pipe_index);
        return 0;
    }

    return impl->pipe_data[pipe_index].size();
}

void SoundChip::PipeWrite(DspPipe pipe_number, std::span<const u8> buffer) {
    switch (pipe_number) {
    case DspPipe::Audio: {
        if (buffer.size() != 4) {
            LOG_ERROR(Audio_DSP, "DspPipe::Audio: Unexpected buffer length {} was written",
                      buffer.size());
            return;
        }

        enum class StateChange {
            Initialize = 0,
            Shutdown = 1,
            Wakeup = 2,
            Sleep = 3,
        };

        // Waking up from sleep garbles some of the structs in the memory region. (TODO:
        // Implement this.) Applications store away the state of these structs before
        // sleeping and reset it back after wakeup on behalf of the DSP.

        switch (static_cast<StateChange>(buffer[0])) {
        case StateChange::Initialize:
            LOG_INFO(Audio_DSP, "Application has requested initialization of DSP hardware");
            impl->Initialize();
            impl->AudioPipeWriteStructAddresses();
            impl->dsp_state = DspState::On;
            break;
        case StateChange::Shutdown:
            LOG_INFO(Audio_DSP, "Application has requested shutdown of DSP hardware");
            impl->dsp_state = DspState::Off;
            break;
        case StateChange::Wakeup:
            LOG_INFO(Audio_DSP, "Application has requested wakeup of DSP hardware");
            impl->Wakeup();
            impl->AudioPipeWriteStructAddresses();
            impl->dsp_state = DspState::On;
            break;
        case StateChange::Sleep:
            LOG_INFO(Audio_DSP, "Application has requested sleep of DSP hardware");
            impl->Sleep();
            impl->AudioPipeWriteStructAddresses();
            impl->dsp_state = DspState::Sleeping;
            break;
        default:
            LOG_ERROR(Audio_DSP,
                      "Application has requested unknown state transition of DSP hardware {}",
                      buffer[0]);
            impl->dsp_state = DspState::Off;
            break;
        }

        return;
    }
    case DspPipe::Binary:
        // The AAC decoder's pipe. The game's code never writes to it (its two pipe writes, at 0x463fd0 and
        // 0x4649d8, both go to the Audio pipe), so the decoder is not part of this program.
        LOG_ERROR(Audio_DSP, "the game wrote {} bytes to the AAC decoder's pipe, which this program "
                             "has no decoder for",
                  buffer.size());
        return;
    default:
        LOG_ERROR(Audio_DSP, "pipe_number = {} unimplemented",
                  static_cast<std::size_t>(pipe_number));
        return;
    }
}

void SoundChip::SetInterruptHandler(InterruptHandler handler) {
    impl->interrupt_handler = std::move(handler);
}

void SoundChip::LoadComponent(std::span<const u8> component_data) {
    // The chip's own program is not needed here. Only log some info
    LOG_INFO(Service_DSP, "Firmware hash: {:#018x}",
             Common::ComputeHash64<Common::HashAlgo64::CityHash>(component_data.data(),
                                                                 component_data.size()));
    // Some versions of the firmware have the location of DSP structures listed here.
    if (component_data.size() > 0x37C) {
        LOG_INFO(
            Service_DSP, "Structures hash: {:#018x}",
            Common::ComputeHash64<Common::HashAlgo64::CityHash>(component_data.data() + 0x340, 60));
    }
}

void SoundChip::UnloadComponent() {
    // Nothing to do
}

void SoundChip::SetOutput(std::string_view device) {
    std::scoped_lock lock{impl->output_lock};
    if (impl->output && impl->output_name == device && !impl->output_lost) {
        return; // (the same device, and it plays)
    }
    impl->output_name = device;
    impl->MakeOutput();
}

void SoundChip::EnableStretching(bool enable) {
    impl->enable_time_stretching = enable;
}

} // namespace AcnlAudio
