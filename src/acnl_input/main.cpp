// Copyright 2017-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include <iostream>
#include <memory>
#include <thread>
#include "common/param_package.h"
#include "acnl_input/analog_from_button.h"
#include "acnl_input/keyboard.h"
#include "acnl_input/main.h"
#include "acnl_input/motion_emu.h"
#include "acnl_input/sdl/sdl.h"
#include "acnl_input/sdl/sdl_impl.h"
#include "acnl_input/touch_from_button.h"

namespace AcnlInput {

static std::shared_ptr<Keyboard> keyboard;
static std::shared_ptr<MotionEmu> motion_emu;
static std::unique_ptr<SDL::State> sdl;

void Init() {
    keyboard = std::make_shared<Keyboard>();
    HostInput::RegisterFactory<HostInput::ButtonDevice>("keyboard", keyboard);
    HostInput::RegisterFactory<HostInput::AnalogDevice>("analog_from_button",
                                                std::make_shared<AnalogFromButton>());
    motion_emu = std::make_shared<MotionEmu>();
    HostInput::RegisterFactory<HostInput::MotionDevice>("motion_emu", motion_emu);
    HostInput::RegisterFactory<HostInput::TouchDevice>("touch_from_button",
                                               std::make_shared<TouchFromButtonFactory>());

    sdl = SDL::Init();

}

void Shutdown() {
    HostInput::UnregisterFactory<HostInput::ButtonDevice>("keyboard");
    keyboard.reset();
    HostInput::UnregisterFactory<HostInput::AnalogDevice>("analog_from_button");
    HostInput::UnregisterFactory<HostInput::MotionDevice>("motion_emu");
    motion_emu.reset();
    HostInput::UnregisterFactory<HostInput::TouchDevice>("emu_window");
    HostInput::UnregisterFactory<HostInput::TouchDevice>("touch_from_button");
    sdl.reset();
}

std::string ButtonToText(const Common::ParamPackage& param) {
    if (!param.Has("engine")) {
        return "[not set]";
    }
    const auto engine_str = param.Get("engine", "");
    // if this is a keyboard string, return the param package back as a string
    // to be handled at the frontend
    if (engine_str == "keyboard") {
        return param.Serialize();
    }

    if (engine_str == "sdl") {
        if (param.Has("hat")) {
            return "Hat " + param.Get("hat", "") + " " + param.Get("direction", "");
        } else if (param.Has("button")) {
            if (param.Get("name", "") != "")
                return param.Get("name", "");
            else
                return "Button " + param.Get("button", "");

        } else if (param.Has("axis")) {
            auto name = param.Get("name", "");
            if (name == "LT" || name == "RT")
                return name;
            else if (name != "")
                return name + param.Get("direction", "");
            else
                return "Axis " + param.Get("axis", "") + param.Get("direction", "");
        }

        return {};
    }

    return "[unknown]";
}

std::string AnalogToText(const Common::ParamPackage& param, const std::string& dir) {
    if (!param.Has("engine")) {
        return "[not set]";
    }

    const auto engine_str = param.Get("engine", "");
    if (engine_str == "analog_from_button") {
        return ButtonToText(Common::ParamPackage{param.Get(dir, "")});
    }

    const auto axis_x_str = param.Get("axis_x", "");
    const auto axis_y_str = param.Get("axis_y", "");
    const auto name_x_str = param.Get("name_x", "");
    const auto name_y_str = param.Get("name_y", "");
    static const auto plus_str = "+";
    static const auto minus_str = "-";
    if (engine_str == "sdl") {
        if (dir == "modifier") {
            return "[unused]";
        }
        if (dir == "left") {
            if (name_x_str == "")
                return "Axis " + axis_x_str + minus_str;
            else
                return name_x_str + minus_str;
        }
        if (dir == "right") {
            if (name_x_str == "")
                return "Axis " + axis_x_str + plus_str;
            else
                return name_x_str + plus_str;
        }
        if (dir == "up") {
            if (name_y_str == "")
                return "Axis " + axis_y_str + minus_str;
            else
                return name_y_str + minus_str;
        }
        if (dir == "down") {
            if (name_y_str == "")
                return "Axis " + axis_y_str + plus_str;
            else
                return name_y_str + plus_str;
        }
        return {};
    }
    return "[unknown]";
}

Keyboard* GetKeyboard() {
    return keyboard.get();
}

MotionEmu* GetMotionEmu() {
    return motion_emu.get();
}

std::string GenerateKeyboardParam(int key_code) {
    Common::ParamPackage param{
        {"engine", "keyboard"},
        {"code", std::to_string(key_code)},
    };
    return param.Serialize();
}

std::string GenerateAnalogParamFromKeys(int key_up, int key_down, int key_left, int key_right,
                                        int key_modifier, float modifier_scale) {
    Common::ParamPackage circle_pad_param{
        {"engine", "analog_from_button"},
        {"up", GenerateKeyboardParam(key_up)},
        {"down", GenerateKeyboardParam(key_down)},
        {"left", GenerateKeyboardParam(key_left)},
        {"right", GenerateKeyboardParam(key_right)},
        {"modifier", GenerateKeyboardParam(key_modifier)},
        {"modifier_scale", std::to_string(modifier_scale)},
    };
    return circle_pad_param.Serialize();
}

Common::ParamPackage GetControllerButtonBinds(const Common::ParamPackage& params, int button) {
    const auto native_button{static_cast<Settings::NativeButton::Values>(button)};
    const auto engine{params.Get("engine", "")};
    if (engine == "sdl") {
        return dynamic_cast<SDL::SDLState*>(sdl.get())->GetSDLControllerButtonBind(params,
                                                                                   native_button);
    }
    return {};
}

Common::ParamPackage GetControllerAnalogBinds(const Common::ParamPackage& params, int analog) {
    const auto native_analog{static_cast<Settings::NativeAnalog::Values>(analog)};
    const auto engine{params.Get("engine", "")};
    if (engine == "sdl") {
        return dynamic_cast<SDL::SDLState*>(sdl.get())->GetSDLControllerAnalogBindByGUID(
            params.Get("guid", "0"), params.Get("port", 0), native_analog);
    }
    return {};
}

void ReloadInputDevices() {
    // (nothing to reload: the devices are made from the bindings when the game side next reads them)
}

namespace Polling {

std::vector<std::unique_ptr<DevicePoller>> GetPollers(DeviceType type) {
    std::vector<std::unique_ptr<DevicePoller>> pollers;

#ifdef HAVE_SDL2
    pollers = sdl->GetPollers(type);
#endif

    return pollers;
}

} // namespace Polling
} // namespace AcnlInput
