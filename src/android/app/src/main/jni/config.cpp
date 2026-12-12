// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The phone's settings file (config.h), read with the project's own reader (acnl_settings/settings.h; 2026-11-21:
   it was the emulator's ini reader with a list of default file contents, jni/default_ini.h). The file keeps its
   name, its sections and its keys, since the app's settings screens (Kotlin) write it; a key of theirs that the game
   has no use for any more is skipped. */

#include <array>
#include <string>
#include "acnl_settings/settings.h"
#include "common/android_utils.h"
#include "common/file_util.h"
#include "common/logging/backend.h"
#include "common/logging/log.h"
#include "core/core.h"
#include "core/types3ds/cam.h"
#include "jni/camera/ndk_camera.h"
#include "jni/config.h"
#include "jni/input_manager.h"

namespace {

// (the power button has no place on the touch pad: its entry stays 0, as it always was)
const std::array<int, Settings::NativeButton::NumButtons> default_buttons = {
    InputManager::N3DS_BUTTON_A,     InputManager::N3DS_BUTTON_B,
    InputManager::N3DS_BUTTON_X,     InputManager::N3DS_BUTTON_Y,
    InputManager::N3DS_DPAD_UP,      InputManager::N3DS_DPAD_DOWN,
    InputManager::N3DS_DPAD_LEFT,    InputManager::N3DS_DPAD_RIGHT,
    InputManager::N3DS_TRIGGER_L,    InputManager::N3DS_TRIGGER_R,
    InputManager::N3DS_BUTTON_START, InputManager::N3DS_BUTTON_SELECT,
    InputManager::N3DS_BUTTON_DEBUG, InputManager::N3DS_BUTTON_GPIO14,
    InputManager::N3DS_BUTTON_ZL,    InputManager::N3DS_BUTTON_ZR,
    InputManager::N3DS_BUTTON_HOME,
};

const std::array<int, Settings::NativeAnalog::NumAnalogs> default_analogs{{
    InputManager::N3DS_CIRCLEPAD,
    InputManager::N3DS_STICK_C,
}};

// The phone's settings screens keep the speed limit's on / off switch as a key of its own
Settings::Setting<bool> use_frame_limit{"Renderer", "use_frame_limit", true};

} // Anonymous namespace

Config::Config() {
    Reload();
}

Config::~Config() = default;

void Config::Reload() {
    auto& values = Settings::values;

    Settings::InputProfile defaults;
    for (int i = 0; i < Settings::NativeButton::NumButtons; ++i) {
        defaults.buttons[i] = InputManager::GenerateButtonParamPackage(default_buttons[i]);
    }
    for (int i = 0; i < Settings::NativeAnalog::NumAnalogs; ++i) {
        defaults.analogs[i] = InputManager::GenerateAnalogParamPackage(default_analogs[i]);
    }
    // What holds when the file says nothing: every setting's default, the touch pad for the buttons, the phone's
    // own cameras. Not while a game runs (2026-12-03, A12-2): the settings screens write every key, so the file is
    // read over the values in use; resetting first let the game's threads see the defaults for a moment (one sound
    // buffer at full volume, the speed limit at 100%)
    if (!Core::System::GetInstance().IsPoweredOn()) {
        Settings::Reset();
        values.current_input_profile = defaults;
        using namespace Service::CAM;
        values.camera_name.fill("ndk");
        values.camera_config[OuterRightCamera] = std::string{Camera::NDK::BackCameraPlaceholder};
        values.camera_config[InnerCamera] = std::string{Camera::NDK::FrontCameraPlaceholder};
        values.camera_config[OuterLeftCamera] = std::string{Camera::NDK::BackCameraPlaceholder};
        values.camera_flip.fill(0);
        values.pp_shader_name = ""; // (its default depends on the 3D mode: chosen below when the file names none)
    }

    const std::string path = FileUtil::GetUserPath(FileUtil::UserPath::ConfigDir) + "config.ini";
    // FileUtil's paths here start at the app's folder seen as "/" ("/config/config.ini"); the settings reader opens
    // real paths, so it gets the real one (2026-11-26: it was handed the "/" one, found nothing at every start, and
    // the header below then emptied the file the settings screens had written)
    const std::string real_path = AndroidUtils::CanUseRawFS() ? AndroidUtils::TranslateFilePath(path) : path;
    if (Settings::Load(real_path)) {
        LOG_INFO(Config, "Settings read from {}", real_path);
    } else if (FileUtil::Exists(path)) {
        LOG_ERROR(Config, "Could not read {}: the defaults are used, the file is left as it is", real_path);
    } else {
        LOG_WARNING(Config, "No {} yet: making one, starting from the defaults", path);
        FileUtil::CreateFullPath(path);
        FileUtil::WriteStringToFile(true, path,
                                    "# Animal Crossing: New Leaf recomp - settings (written by the app's settings "
                                    "screens)\n");
    }

    for (int i = 0; i < Settings::NativeButton::NumButtons; ++i) {
        if (values.current_input_profile.buttons[i].empty()) {
            values.current_input_profile.buttons[i] = defaults.buttons[i];
        }
    }
    for (int i = 0; i < Settings::NativeAnalog::NumAnalogs; ++i) {
        if (values.current_input_profile.analogs[i].empty()) {
            values.current_input_profile.analogs[i] = defaults.analogs[i];
        }
    }

    if (!use_frame_limit.GetValue()) {
        values.frame_limit = 0;
    }
    if (values.pp_shader_name.GetValue().empty()) {
        if (values.render_3d.GetValue() == Settings::StereoRenderOption::Anaglyph) {
            values.pp_shader_name = "Dubois (builtin)";
        } else if (values.render_3d.GetValue() == Settings::StereoRenderOption::Interlaced) {
            values.pp_shader_name = "Horizontal (builtin)";
        } else {
            values.pp_shader_name = "None (builtin)";
        }
    }
    // (an older file can hold a layout number there is no layout for)
    if (const int layout = static_cast<int>(values.layout_option.GetValue()); layout < 0 || layout > 5) {
        values.layout_option = Settings::LayoutOption::LargeScreen;
    }

    // The log was started before the settings were read: it takes its filter from here
    Common::Log::Filter filter;
    filter.ParseFilterString(values.log_filter.GetValue());
    Common::Log::SetGlobalFilter(filter);
    Common::Log::SetRegexFilter(values.log_regex_filter.GetValue());
}
