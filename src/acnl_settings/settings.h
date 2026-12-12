// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The game's settings and the file they are kept in (2026-11-21, step 2 of leaving the emulator: this replaces
   its common/settings.*, the Qt reader citra_qt/configuration/config.* and the phone's jni/config.cpp +
   default_ini.h).

   - A setting is one object: Settings::Setting<T> name{"Section", "key", default}. Making it adds it to the list the
     file is read into and written from, so a new setting needs this one line and nothing else.
   - Settings::values holds the ones the game's own parts read (the renderer, the sound, the screens, the controls).
     A front end keeps its own beside them the same way (the PC window: acnl_window/acnl/window_settings.h).
   - The file is plain text: "[Section]" lines and "key = value" lines, '#' or ';' starting a comment line. Reading
     goes by key (a key is unique; the section is only for the reader's eye), an unknown key is skipped, and a key
     that is missing, empty or not readable as its type leaves the setting as it was (its default). true / false, whole
     numbers (an enum is its number), decimal numbers, and text as it is to the end of the line.
   - There is one set of values: no per-game file and no "use the global one" switch. */

#pragma once

#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>
#include "common/common_types.h"
#include "core/types3ds/cam.h"
#if defined(ANDROID) && !defined(HAVE_LIBRETRO)
#include "common/android_utils.h"
#endif

namespace Settings {

enum class GraphicsAPI {
    Software = 0, ///< (the number an old file can hold: the software renderer is not part of the program)
    OpenGL = 1,
    Vulkan = 2,
};

enum class InitClock : u32 {
    SystemTime = 0,
    FixedTime = 1,
};

enum class InitTicks : u32 {
    Random = 0,
    Fixed = 1,
};

/// How the two screens are laid out (PC, and the phone held sideways)
enum class LayoutOption : u32 {
    Default,
    SingleScreen,
    LargeScreen,
    SideScreen,
#ifndef ANDROID
    SeparateWindows,
#endif
    HybridScreen,
    CustomLayout,
};

/// How the two screens are laid out on the phone held upright
enum class PortraitLayoutOption : u32 {
    PortraitTopFullWidth,
    PortraitCustomLayout,
    PortraitOriginal
};

enum class SecondaryDisplayLayout : u32 {
    None,
    TopScreenOnly,
    BottomScreenOnly,
    SideBySide,
    OppositeScreenOnly,
    Original,
    Hybrid,
    LargeScreen
};

/// Where the small screen is, next to the large one, in the LargeScreen layout
enum class SmallScreenPosition : u32 {
    TopRight,
    MiddleRight,
    BottomRight,
    TopLeft,
    MiddleLeft,
    BottomLeft,
    AboveLarge,
    BelowLarge
};

enum class StereoRenderOption : u32 {
    Off = 0,
    SideBySide = 1,
    SideBySideFull = 2,
    Anaglyph = 3,
    Interlaced = 4,
    ReverseInterlaced = 5,
    CardboardVR = 6
};

/// Which eye's picture is shown when 3D is off
enum class MonoRenderOption : u32 {
    LeftEye = 0,
    RightEye = 1,
};

/// On the phone: which displays get the stereo picture
enum class StereoWhichDisplay : u32 {
    None = 0, // (the same as StereoRenderOption::Off)
    Both = 1,
    PrimaryOnly = 2,
    SecondaryOnly = 3
};

enum class TextureFilter : u32 {
    NoFilter = 0,
    Anime4K = 1,
    Bicubic = 2,
    ScaleForce = 3,
    xBRZ = 4,
    MMPX = 5,
};

enum class TextureSampling : u32 {
    GameControlled = 0,
    NearestNeighbor = 1,
    Linear = 2,
};

enum class AspectRatio : u32 {
    Default = 0,
    R16_9 = 1,
    R4_3 = 2,
    R21_9 = 3,
    R16_10 = 4,
    Stretch = 5,
};

namespace NativeButton {

enum Values {
    A,
    B,
    X,
    Y,
    Up,
    Down,
    Left,
    Right,
    L,
    R,
    Start,
    Select,
    Debug,
    Gpio14,

    ZL,
    ZR,

    Home,
    Power,

    NumButtons,
};

constexpr int BUTTON_HID_BEGIN = A;
constexpr int BUTTON_IR_BEGIN = ZL;
constexpr int BUTTON_NS_BEGIN = Power;

constexpr int BUTTON_HID_END = BUTTON_IR_BEGIN;
constexpr int BUTTON_IR_END = BUTTON_NS_BEGIN;
constexpr int BUTTON_NS_END = NumButtons;

constexpr int NUM_BUTTONS_HID = BUTTON_HID_END - BUTTON_HID_BEGIN;
constexpr int NUM_BUTTONS_IR = BUTTON_IR_END - BUTTON_IR_BEGIN;
constexpr int NUM_BUTTONS_NS = BUTTON_NS_END - BUTTON_NS_BEGIN;

/// (these are the buttons' keys in the file)
constexpr std::array<const char*, NumButtons> mapping = {{
    "button_a",
    "button_b",
    "button_x",
    "button_y",
    "button_up",
    "button_down",
    "button_left",
    "button_right",
    "button_l",
    "button_r",
    "button_start",
    "button_select",
    "button_debug",
    "button_gpio14",
    "button_zl",
    "button_zr",
    "button_home",
    "button_power",
}};

} // namespace NativeButton

namespace NativeAnalog {
enum Values {
    CirclePad,
    CStick,
    NumAnalogs,
};

constexpr std::array<const char*, NumAnalogs> mapping = {{
    "circle_pad",
    "c_stick",
}};
} // namespace NativeAnalog

// ---------------------------------------------------------------------------------------------------------------
// The file

/// One "key = value" line of the file. Making one adds it to the list Load and Save go through; it leaves the list
/// when it is destroyed.
class Entry {
public:
    Entry(std::string_view section, std::string_view key);
    virtual ~Entry();
    Entry(const Entry&) = delete;
    Entry& operator=(const Entry&) = delete;

    /// The value as the file holds it
    [[nodiscard]] virtual std::string Text() const = 0;
    /// The value from the file's text (never empty). Text that cannot be read leaves the value as it was.
    virtual void Parse(std::string_view text) = 0;
    /// Back to the default, for an entry that has one of its own
    virtual void Reset() {}

    [[nodiscard]] const std::string& Section() const {
        return section;
    }
    [[nodiscard]] const std::string& Key() const {
        return key;
    }

private:
    std::string section;
    std::string key;
};

/// A whole "[Section]" whose lines somebody keeps as a list of their own (the PC window's hotkeys). Its lines can be
/// empty ("key ="): they are passed on as they are.
class Table {
public:
    explicit Table(std::string_view section);
    virtual ~Table();
    Table(const Table&) = delete;
    Table& operator=(const Table&) = delete;

    /// One line of the section, in the file's order
    virtual void ParseLine(std::string_view key, std::string_view text) = 0;
    /// The section's lines to write
    [[nodiscard]] virtual std::vector<std::pair<std::string, std::string>> Lines() const = 0;

    [[nodiscard]] const std::string& Section() const {
        return section;
    }

private:
    std::string section;
};

/// Every entry there is, in the order they were made
const std::vector<Entry*>& Entries();

/// Every entry back to its default (the phone does this before it reads its file again)
void Reset();
/// Reads the file into the entries. False when there is no such file (everything stays as it is).
bool Load(const std::string& path);
/// Writes every entry to the file (to a file beside it first, which then takes its place). False when that failed.
bool Save(const std::string& path);

// Text <-> value, for the kinds of value a setting can have
std::string ToText(bool value);
std::string ToText(long long value);
std::string ToText(unsigned long long value);
std::string ToText(double value);
std::string ToText(float value);
bool FromText(std::string_view text, bool& value);
bool FromText(std::string_view text, long long& value);
bool FromText(std::string_view text, unsigned long long& value);
bool FromText(std::string_view text, double& value);

/// A setting: a value with its default, optionally kept inside a range, and its line in the file.
template <typename Type>
class Setting final : public Entry {
public:
    Setting(std::string_view section, std::string_view key, const Type& default_val)
        : Entry{section, key}, value{default_val}, default_value{default_val} {}

    /// A setting whose value is kept between min_val and max_val
    Setting(std::string_view section, std::string_view key, const Type& default_val, const Type& min_val,
            const Type& max_val)
        : Entry{section, key}, value{default_val}, default_value{default_val}, minimum{min_val},
          maximum{max_val}, ranged{true} {}

    [[nodiscard]] const Type& GetValue() const {
        return value;
    }

    void SetValue(const Type& val) {
        Type temp{ranged ? std::clamp(val, minimum, maximum) : val};
        std::swap(value, temp);
    }

    const Type& operator=(const Type& val) {
        SetValue(val);
        return value;
    }

    explicit operator const Type&() const {
        return value;
    }

    [[nodiscard]] const Type& GetDefault() const {
        return default_value;
    }

    void Reset() override {
        value = default_value;
    }

    [[nodiscard]] std::string Text() const override {
        if constexpr (std::is_same_v<Type, std::string>) {
            return value;
        } else if constexpr (std::is_same_v<Type, bool>) {
            return ToText(value);
        } else if constexpr (std::is_enum_v<Type>) {
            return ToText(static_cast<long long>(value));
        } else if constexpr (std::is_floating_point_v<Type>) {
            return ToText(value);
        } else if constexpr (std::is_signed_v<Type>) {
            return ToText(static_cast<long long>(value));
        } else {
            return ToText(static_cast<unsigned long long>(value));
        }
    }

    void Parse(std::string_view text) override {
        if constexpr (std::is_same_v<Type, std::string>) {
            SetValue(std::string{text});
        } else if constexpr (std::is_same_v<Type, bool>) {
            if (bool v{}; FromText(text, v)) {
                SetValue(v);
            }
        } else if constexpr (std::is_floating_point_v<Type>) {
            if (double v{}; FromText(text, v)) {
                SetValue(static_cast<Type>(v));
            }
        } else if constexpr (std::is_enum_v<Type> || std::is_signed_v<Type>) {
            if (long long v{}; FromText(text, v)) {
                SetValue(static_cast<Type>(v));
            }
        } else {
            if (unsigned long long v{}; FromText(text, v)) {
                SetValue(static_cast<Type>(v));
            }
        }
    }

private:
    Type value{};
    const Type default_value{};
    const Type minimum{};
    const Type maximum{};
    const bool ranged{false};
};

/// A line of the file for a value that is kept as a plain member somewhere (one of an array, say). The value it
/// has when the file is read is its default.
template <typename Type>
class Bound final : public Entry {
public:
    Bound(std::string_view section, std::string_view key, Type& target_) : Entry{section, key}, target{target_} {}

    [[nodiscard]] std::string Text() const override {
        if constexpr (std::is_same_v<Type, std::string>) {
            return target;
        } else if constexpr (std::is_same_v<Type, bool>) {
            return ToText(target);
        } else {
            return ToText(static_cast<long long>(target));
        }
    }

    void Parse(std::string_view text) override {
        if constexpr (std::is_same_v<Type, std::string>) {
            target = std::string{text};
        } else if constexpr (std::is_same_v<Type, bool>) {
            if (bool v{}; FromText(text, v)) {
                target = v;
            }
        } else {
            if (long long v{}; FromText(text, v)) {
                target = static_cast<Type>(v);
            }
        }
    }

private:
    Type& target;
};

// ---------------------------------------------------------------------------------------------------------------
// The settings

/// What each of the console's buttons, sticks and sensors is bound to: one text each, read by the input devices
/// ("engine:sdl,guid:...,button:0", "engine:keyboard,code:65"). The front end puts its defaults in before the file
/// is read (they differ: keys on PC, the touch pad's buttons on the phone).
struct InputProfile {
    std::array<std::string, NativeButton::NumButtons> buttons;
    std::array<std::string, NativeAnalog::NumAnalogs> analogs;
    std::string motion_device = "engine:motion_emu,update_period:100,sensitivity:0.01,tilt_clamp:90.0";
    std::string touch_device = "engine:emu_window";
    std::string controller_touch_device;
    bool use_touchpad = false;
    bool use_touch_from_button = false;
    int touch_from_button_map_index = 0;
};

/// Keys that press points of the touch screen. (Kept in memory only: nothing in the game's menus edits one.)
struct TouchFromButtonMap {
    std::string name;
    std::vector<std::string> buttons;
};

struct Values {
    Values();

    // Controls
    InputProfile current_input_profile;
    std::vector<TouchFromButtonMap> touch_from_button_maps{{"default", {}}};

    // Core
    Setting<s32> cpu_clock_percentage{"Core", "cpu_clock_percentage", 100, 5, 400};

    // Data Storage
    Setting<bool> use_virtual_sd{"Data Storage", "use_virtual_sd", true};

    // System
    Setting<bool> is_new_3ds{"System", "is_new_3ds", true};
    Setting<InitClock> init_clock{"System", "init_clock", InitClock::SystemTime};
    Setting<u64> init_time{"System", "init_time", 946681277ULL};
    Setting<s64> init_time_offset{"System", "init_time_offset", 0};
    Setting<InitTicks> init_ticks_type{"System", "init_ticks_type", InitTicks::Random};
    Setting<s64> init_ticks_override{"System", "init_ticks_override", 0};

    // Renderer
    Setting<GraphicsAPI> graphics_api{"Renderer", "graphics_api",
#if defined(ENABLE_OPENGL)
                                      GraphicsAPI::OpenGL,
#elif defined(ENABLE_VULKAN)
                                      GraphicsAPI::Vulkan,
#else
#error "At least one renderer must be enabled."
#endif
                                      GraphicsAPI::OpenGL, GraphicsAPI::Vulkan};
    Setting<u32> physical_device{"Renderer", "physical_device", 0};
#ifdef ANDROID
    Setting<bool> use_gles{"Renderer", "use_gles", true};
#else
    Setting<bool> use_gles{"Renderer", "use_gles", false};
#endif
    Setting<bool> spirv_shader_gen{"Renderer", "spirv_shader_gen", true};
    Setting<bool> disable_spirv_optimizer{"Renderer", "disable_spirv_optimizer", true};
    Setting<bool> async_shader_compilation{"Renderer", "async_shader_compilation", false};
    Setting<bool> async_presentation{"Renderer", "async_presentation", true};
    Setting<bool> use_hw_shader{"Renderer", "use_hw_shader", true};
    Setting<bool> use_disk_shader_cache{"Renderer", "use_disk_shader_cache", true};
    Setting<bool> use_skip_duplicate_frames{"Renderer", "use_skip_duplicate_frames", false};
#ifdef ANDROID
    Setting<bool> shaders_accurate_mul{"Renderer", "shaders_accurate_mul", false};
    Setting<bool> use_vsync{"Renderer", "use_vsync", false};
#else
    Setting<bool> shaders_accurate_mul{"Renderer", "shaders_accurate_mul", true};
    Setting<bool> use_vsync{"Renderer", "use_vsync", true};
#endif
    Setting<bool> use_display_refresh_rate_detection{"Renderer", "use_display_refresh_rate_detection", true};
    Setting<bool> use_shader_jit{"Renderer", "use_shader_jit", true};
    Setting<u32> resolution_factor{"Renderer", "resolution_factor", 1, 0, 18};
    Setting<bool> use_integer_scaling{"Renderer", "use_integer_scaling", false};
    Setting<double> frame_limit{"Renderer", "frame_limit", 100, 0, 1000};
    Setting<double> turbo_limit{"Renderer", "turbo_limit", 200, 0, 1000};
    Setting<TextureFilter> texture_filter{"Renderer", "texture_filter", TextureFilter::NoFilter};
    Setting<TextureSampling> texture_sampling{"Renderer", "texture_sampling", TextureSampling::GameControlled};
    Setting<bool> simulate_3ds_gpu_timings{"Renderer", "simulate_3ds_gpu_timings", false};
    Setting<float> bg_red{"Renderer", "bg_red", 0.f};
    Setting<float> bg_green{"Renderer", "bg_green", 0.f};
    Setting<float> bg_blue{"Renderer", "bg_blue", 0.f};
    Setting<StereoRenderOption> render_3d{"Renderer", "render_3d", StereoRenderOption::Off};
    Setting<u32> factor_3d{"Renderer", "factor_3d", 0};
    Setting<bool> swap_eyes_3d{"Renderer", "swap_eyes_3d", false};
    Setting<StereoWhichDisplay> render_3d_which_display{"Renderer", "render_3d_which_display",
                                                        StereoWhichDisplay::None};
    Setting<MonoRenderOption> mono_render_option{"Renderer", "mono_render_option", MonoRenderOption::LeftEye};
    Setting<bool> filter_mode{"Renderer", "filter_mode", true};
    Setting<std::string> pp_shader_name{"Renderer", "pp_shader_name", "None (builtin)"};
    Setting<std::string> anaglyph_shader_name{"Renderer", "anaglyph_shader_name", "Dubois (builtin)"};
    Setting<bool> disable_right_eye_render{"Renderer", "disable_right_eye_render", false};
    Setting<u16> custom_second_layer_opacity{"Renderer", "custom_second_layer_opacity", 100};

    // Layout (the two screens)
#ifdef ANDROID
    Setting<LayoutOption> layout_option{"Layout", "layout_option", LayoutOption::LargeScreen};
    Setting<float> large_screen_proportion{"Layout", "large_screen_proportion", 2.25f, 1.f, 16.f};
    Setting<SmallScreenPosition> small_screen_position{"Layout", "small_screen_position",
                                                       SmallScreenPosition::TopRight};
    Setting<SecondaryDisplayLayout> secondary_display_layout{"Layout", "secondary_display_layout",
                                                             SecondaryDisplayLayout::None};
#else
    Setting<LayoutOption> layout_option{"Layout", "layout_option", LayoutOption::Default};
    Setting<float> large_screen_proportion{"Layout", "large_screen_proportion", 4.f, 1.f, 16.f};
    Setting<SmallScreenPosition> small_screen_position{"Layout", "small_screen_position",
                                                       SmallScreenPosition::BottomRight};
    Setting<SecondaryDisplayLayout> secondary_display_layout{"Layout", "secondary_display_layout",
                                                             SecondaryDisplayLayout::OppositeScreenOnly};
#endif
    Setting<bool> swap_screen{"Layout", "swap_screen", false};
    Setting<bool> upright_screen{"Layout", "upright_screen", false};
    Setting<int> screen_gap{"Layout", "screen_gap", 0};
    Setting<u16> custom_top_x{"Layout", "custom_top_x", 0};
    Setting<u16> custom_top_y{"Layout", "custom_top_y", 0};
    Setting<u16> custom_top_width{"Layout", "custom_top_width", 800};
    Setting<u16> custom_top_height{"Layout", "custom_top_height", 480};
    Setting<u16> custom_bottom_x{"Layout", "custom_bottom_x", 80};
    Setting<u16> custom_bottom_y{"Layout", "custom_bottom_y", 500};
    Setting<u16> custom_bottom_width{"Layout", "custom_bottom_width", 640};
    Setting<u16> custom_bottom_height{"Layout", "custom_bottom_height", 480};
    Setting<AspectRatio> aspect_ratio{"Layout", "aspect_ratio", AspectRatio::Default};
    Setting<bool> screen_top_stretch{"Layout", "screen_top_stretch", false};
    Setting<u16> screen_top_leftright_padding{"Layout", "screen_top_leftright_padding", 0};
    Setting<u16> screen_top_topbottom_padding{"Layout", "screen_top_topbottom_padding", 0};
    Setting<bool> screen_bottom_stretch{"Layout", "screen_bottom_stretch", false};
    Setting<u16> screen_bottom_leftright_padding{"Layout", "screen_bottom_leftright_padding", 0};
    Setting<u16> screen_bottom_topbottom_padding{"Layout", "screen_bottom_topbottom_padding", 0};
    Setting<PortraitLayoutOption> portrait_layout_option{"Layout", "portrait_layout_option",
                                                         PortraitLayoutOption::PortraitTopFullWidth};
    Setting<u16> custom_portrait_top_x{"Layout", "custom_portrait_top_x", 0};
    Setting<u16> custom_portrait_top_y{"Layout", "custom_portrait_top_y", 0};
    Setting<u16> custom_portrait_top_width{"Layout", "custom_portrait_top_width", 800};
    Setting<u16> custom_portrait_top_height{"Layout", "custom_portrait_top_height", 480};
    Setting<u16> custom_portrait_bottom_x{"Layout", "custom_portrait_bottom_x", 80};
    Setting<u16> custom_portrait_bottom_y{"Layout", "custom_portrait_bottom_y", 500};
    Setting<u16> custom_portrait_bottom_width{"Layout", "custom_portrait_bottom_width", 640};
    Setting<u16> custom_portrait_bottom_height{"Layout", "custom_portrait_bottom_height", 480};
    Setting<u32> cardboard_screen_size{"Layout", "cardboard_screen_size", 85};
    Setting<s32> cardboard_x_shift{"Layout", "cardboard_x_shift", 0};
    Setting<s32> cardboard_y_shift{"Layout", "cardboard_y_shift", 0};

    // Utility (textures)
    Setting<bool> dump_textures{"Utility", "dump_textures", false};
    Setting<bool> custom_textures{"Utility", "custom_textures", false};
    /// Not in the file: texture replacement is on for this run of the game because mods that are on have texture
    /// packs (set at the game's start, core.cpp), and whether they have. Read CustomTextures() for "is it on".
    /// (2026-11-28: the start used to switch custom_textures itself on for the run, and any settings save during the
    /// game then wrote it as on for good; on the phone a settings reload switched it back off mid-game.)
    bool mod_textures = false;
    bool mod_textures_there = false;
    Setting<bool> preload_textures{"Utility", "preload_textures", false};
    Setting<bool> async_custom_loading{"Utility", "async_custom_loading", true};

    // Audio
    bool audio_muted = false; ///< (not kept in the file)
    Setting<bool> enable_audio_stretching{"Audio", "enable_audio_stretching", true};
    Setting<bool> enable_realtime_audio{"Audio", "enable_realtime_audio", false};
    Setting<float> volume{"Audio", "volume", 1.f, 0.f, 1.f};
    Setting<std::string> output_device{"Audio", "output_device", "Auto"};
    Setting<bool> simulate_headphones_plugged{"Audio", "simulate_headphones_plugged", false};

    // Camera: what each of the three cameras shows (the front end puts its defaults in before the file is read)
    std::array<std::string, Service::CAM::NumCameras> camera_name;
    std::array<std::string, Service::CAM::NumCameras> camera_config;
    std::array<int, Service::CAM::NumCameras> camera_flip{};

    // Debugging
    Setting<bool> record_frame_times{"Debugging", "record_frame_times", false};
    Setting<bool> renderer_debug{"Debugging", "renderer_debug", false};
    Setting<bool> dump_command_buffers{"Debugging", "dump_command_buffers", false};
    Setting<bool> instant_debug_log{"Debugging", "instant_debug_log", false};
    Setting<bool> enable_exception_handler{"Debugging", "enable_exception_handler", false};

    // WebService (the multiplayer rooms' code reads these)
    Setting<std::string> web_api_url{"WebService", "web_api_url", "http://88.198.47.46:5000"};
    Setting<std::string> network_token{"WebService", "network_token", ""};

    // Miscellaneous
    Setting<std::string> log_filter{"Miscellaneous", "log_filter", "*:Info"};
    Setting<std::string> log_regex_filter{"Miscellaneous", "log_regex_filter", ""};
    Setting<bool> enable_gamemode{"Miscellaneous", "enable_gamemode", true};

private:
    /// The file's lines for the members above that are not Setting objects (the controls, the cameras)
    std::vector<std::unique_ptr<Entry>> bound;
};

extern Values values;

/// Texture replacement is on: the player's own switch, or the mods' packs (Values::mod_textures)
inline bool CustomTextures() {
    return values.custom_textures.GetValue() || values.mod_textures;
}

/// The sound's volume, 0 while muted
float Volume();

/// The graphics API to use, which is not always the one chosen
inline GraphicsAPI GetWorkingGraphicsAPI() {
    auto graphics_api = values.graphics_api.GetValue();
#if defined(ANDROID) && !defined(HAVE_LIBRETRO)
    if (AndroidUtils::IsUsingAngleForOpenGL()) {
        graphics_api = GraphicsAPI::Vulkan;
    }
#endif
    return graphics_api;
}

// A speed limit that holds for now and is not kept (turbo)
extern bool is_temporary_frame_limit;
extern double temporary_frame_limit;
inline void ResetTemporaryFrameLimit() {
    is_temporary_frame_limit = false;
    temporary_frame_limit = 0;
}
inline double GetFrameLimit() {
    return is_temporary_frame_limit ? temporary_frame_limit : values.frame_limit.GetValue();
}

} // namespace Settings
