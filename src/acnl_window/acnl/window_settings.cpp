// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// The PC window's own settings and the settings file (window_settings.h).

#include <QKeySequence>
#include "acnl_input/main.h"
#include "acnl_window/acnl/window_settings.h"
#include "common/file_util.h"

namespace UISettings {

const Themes themes{{
    {"System", "default"},
    {"System With Colorful Icons", "colorful"},
    {"Dark", "qdarkstyle"},
    {"Dark Colorful", "colorful_dark"},
    {"Midnight Blue", "qdarkstyle_midnight_blue"},
    {"Midnight Blue Colorful", "colorful_midnight_blue"},
}};

const std::array<int, Settings::NativeButton::NumButtons> default_buttons = {
    Qt::Key_A, Qt::Key_S, Qt::Key_Z, Qt::Key_X, Qt::Key_T, Qt::Key_G, Qt::Key_F, Qt::Key_H, Qt::Key_Q,
    Qt::Key_W, Qt::Key_M, Qt::Key_N, Qt::Key_O, Qt::Key_P, Qt::Key_1, Qt::Key_2, Qt::Key_B, Qt::Key_V,
};

const std::array<std::array<int, 5>, Settings::NativeAnalog::NumAnalogs> default_analogs{{
    {
        Qt::Key_Up,
        Qt::Key_Down,
        Qt::Key_Left,
        Qt::Key_Right,
        Qt::Key_D,
    },
    {
        Qt::Key_I,
        Qt::Key_K,
        Qt::Key_J,
        Qt::Key_L,
        Qt::Key_D,
    },
}};

namespace {

const QString kHotkeyGroup = QStringLiteral("Main Window");
const QString kControllerSuffix = QStringLiteral(" (controller)");

// The window's hotkeys and their keys when the file says nothing about one (the names are what the window and the
// launcher's hotkey page look them up by).
const std::pair<const char*, const char*> kDefaultHotkeys[] = {
    {"Audio Mute/Unmute", "Ctrl+M"},
    {"Audio Volume Down", ""},
    {"Audio Volume Up", ""},
    {"Capture Screenshot", "Ctrl+P"},
    {"Continue/Pause Emulation", "F4"},
    {"Decrease 3D Factor", "Ctrl+-"},
    {"Decrease Speed Limit", "-"},
    {"Exit Game", "Ctrl+Q"},
    {"Exit Fullscreen", "Esc"},
    {"Fullscreen", "F11"},
    {"Increase 3D Factor", "Ctrl++"},
    {"Increase Speed Limit", "+"},
    {"Load Amiibo", "F2"},
    {"Remove Amiibo", "F3"},
    {"Restart Emulation", "F6"},
    {"Rotate Screens Upright", "F8"},
    {"Stop Emulation", "F5"},
    {"Swap Screens", "F9"},
    {"Toggle Custom Textures", "F7"},
    {"Toggle Texture Dumping", ""},
    {"Toggle Turbo Mode", ""},
};

// A window's place and size: Qt's packed bytes, as base64 text in the file
class BytesLine final : public Settings::Entry {
public:
    BytesLine(std::string_view key, QByteArray& target_) : Entry{"Window", key}, target{target_} {}

    std::string Text() const override {
        return target.toBase64().toStdString();
    }
    void Parse(std::string_view text) override {
        target = QByteArray::fromBase64(QByteArray(text.data(), static_cast<qsizetype>(text.size())));
    }

private:
    QByteArray& target;
};

class TextLine final : public Settings::Entry {
public:
    TextLine(std::string_view key, QString& target_) : Entry{"Window", key}, target{target_} {}

    std::string Text() const override {
        return target.toStdString();
    }
    void Parse(std::string_view text) override {
        target = QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
    }

private:
    QString& target;
};

// A list of file paths on one line, with '|' between them (no file name on Windows has one)
class PathsLine final : public Settings::Entry {
public:
    PathsLine(std::string_view key, QStringList& target_) : Entry{"Window", key}, target{target_} {}

    std::string Text() const override {
        return target.join(QLatin1Char('|')).toStdString();
    }
    void Parse(std::string_view text) override {
        target = QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()))
                     .split(QLatin1Char('|'), Qt::SkipEmptyParts);
    }

private:
    QStringList& target;
};

// The [Hotkeys] section: "<name> = <keys>" and "<name> (controller) = <a controller button's binding>". An empty
// one means no key (not the default: a hotkey can be cleared).
class HotkeyLines final : public Settings::Table {
public:
    explicit HotkeyLines(std::vector<Shortcut>& shortcuts_) : Table{"Hotkeys"}, shortcuts{shortcuts_} {}

    void ParseLine(std::string_view key, std::string_view text) override {
        QString name = QString::fromUtf8(key.data(), static_cast<qsizetype>(key.size()));
        const QString value = QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
        const bool controller = name.endsWith(kControllerSuffix);
        if (controller) {
            name.chop(kControllerSuffix.size());
        }
        if (name == QStringLiteral("Exit Azahar")) { // (this hotkey's name in files written before 2026-11-21)
            name = QStringLiteral("Exit Game");
        }
        for (Shortcut& s : shortcuts) { // (a name the window does not have any more is left out)
            if (s.group == kHotkeyGroup && s.name == name) {
                (controller ? s.shortcut.controller_keyseq : s.shortcut.keyseq) = value;
            }
        }
    }

    std::vector<std::pair<std::string, std::string>> Lines() const override {
        std::vector<std::pair<std::string, std::string>> lines;
        for (const Shortcut& s : shortcuts) {
            if (s.group != kHotkeyGroup) {
                continue;
            }
            lines.emplace_back(s.name.toStdString(), s.shortcut.keyseq.toStdString());
            if (!s.shortcut.controller_keyseq.isEmpty()) {
                lines.emplace_back(QString{s.name + kControllerSuffix}.toStdString(),
                                   s.shortcut.controller_keyseq.toStdString());
            }
        }
        return lines;
    }

private:
    std::vector<Shortcut>& shortcuts;
};

} // Anonymous namespace

Values::Values() {
    lines.emplace_back(new BytesLine("geometry", geometry));
    lines.emplace_back(new BytesLine("picture_geometry", renderwindow_geometry));
    lines.emplace_back(new BytesLine("second_window_geometry", secondarywindow_geometry));
    lines.emplace_back(new PathsLine("recent_files", recent_files));
    lines.emplace_back(new TextLine("theme", theme));
    hotkey_lines = std::make_unique<HotkeyLines>(shortcuts);
}

Values::~Values() = default;

Values values;

File::File() {
    // What holds when the file says nothing: the keyboard for the console's buttons, the hotkeys' own keys
    auto& profile = Settings::values.current_input_profile;
    for (int i = 0; i < Settings::NativeButton::NumButtons; ++i) {
        profile.buttons[i] = AcnlInput::GenerateKeyboardParam(default_buttons[i]);
    }
    for (int i = 0; i < Settings::NativeAnalog::NumAnalogs; ++i) {
        const auto& k = default_analogs[i];
        profile.analogs[i] = AcnlInput::GenerateAnalogParamFromKeys(k[0], k[1], k[2], k[3], k[4], 0.5f);
    }
    const Settings::InputProfile default_profile = profile;
    values.theme = QString::fromUtf8(themes[0].second);
    values.shortcuts.clear();
    for (const auto& [name, keys] : kDefaultHotkeys) {
        values.shortcuts.push_back({QString::fromUtf8(name), kHotkeyGroup,
                                    ContextualShortcut{QString::fromUtf8(keys), QString(), Qt::ApplicationShortcut}});
    }

    path = FileUtil::GetUserPath(FileUtil::UserPath::ConfigDir) + "settings.ini";
    if (Settings::Load(path)) {
        note = "Settings read from " + path;
    } else {
        // No file of ours yet: a first start, or the first one since the settings were the emulator's
        if (!ImportOldSettings(note)) {
            note = "No settings file yet: starting from the defaults";
        }
        note += Settings::Save(path) ? "; written to " + path : "; " + path + " could NOT be written";
    }

    // (a button or stick with nothing bound is on its key again, as it always was at reading)
    for (int i = 0; i < Settings::NativeButton::NumButtons; ++i) {
        if (profile.buttons[i].empty()) {
            profile.buttons[i] = default_profile.buttons[i];
        }
    }
    for (int i = 0; i < Settings::NativeAnalog::NumAnalogs; ++i) {
        if (profile.analogs[i].empty()) {
            profile.analogs[i] = default_profile.analogs[i];
        }
    }
}

File::~File() {
    Save();
}

void File::Save() {
    Settings::Save(path);
}

} // namespace UISettings
