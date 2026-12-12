// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The PC window's own settings (where the window is, fullscreen, the hotkeys, the screenshot folder), kept in the
   same file as the game's (acnl_settings/settings.h): <user folder>/config/settings.ini.

   (2026-11-21, step 2 of leaving the emulator: this and acnl_settings replace its citra_qt/uisettings.* and
   citra_qt/configuration/config.*. The emulator's file, config/qt-config.ini, is read once, the first time there is
   no settings.ini yet, and then left alone: old_settings.cpp.) */

#pragma once

#include <array>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include <QByteArray>
#include <QString>
#include <QStringList>
#include "acnl_settings/settings.h"

namespace UISettings {

struct ContextualShortcut {
    QString keyseq;            ///< the keys, as QKeySequence writes them ("Ctrl+M")
    QString controller_keyseq; ///< a controller button's binding text, or two joined by "||"
    int context;               ///< a Qt::ShortcutContext
};

struct Shortcut {
    QString name;
    QString group;
    ContextualShortcut shortcut;
};

using Themes = std::array<std::pair<const char*, const char*>, 6>;
extern const Themes themes;

/// The keys the console's buttons and sticks are on when nothing else is bound (Qt key codes)
extern const std::array<int, Settings::NativeButton::NumButtons> default_buttons;
extern const std::array<std::array<int, 5>, Settings::NativeAnalog::NumAnalogs> default_analogs;

struct Values {
    Values();
    ~Values();

    // Where the windows are (Qt's own packed form, kept in the file as base64 text)
    QByteArray geometry;
    QByteArray renderwindow_geometry;
    QByteArray secondarywindow_geometry;

    Settings::Setting<bool> fullscreen{"Window", "fullscreen", false};
    Settings::Setting<bool> confirm_before_closing{"Window", "confirm_before_closing", true};
    Settings::Setting<bool> pause_when_in_background{"Window", "pause_when_in_background", false};
    Settings::Setting<bool> mute_when_in_background{"Window", "mute_when_in_background", false};
    Settings::Setting<bool> hide_mouse{"Window", "hide_mouse", false};

    Settings::Setting<u16> screenshot_resolution_factor{"Window", "screenshot_resolution_factor", 0};
    Settings::Setting<std::string> screenshot_path{"Window", "screenshot_path", ""};

    QStringList recent_files; ///< the games started last, newest first
    QString theme;

    /// The hotkeys: the ones of the table in window_settings.cpp, with what the file says about them
    std::vector<Shortcut> shortcuts;

private:
    std::vector<std::unique_ptr<Settings::Entry>> lines;
    std::unique_ptr<Settings::Table> hotkey_lines;
};

extern Values values;

/// The settings file. Making one reads it (the window makes it first: the rest of the window reads settings while
/// it is built); it is written by Save and once more when this goes.
class File {
public:
    File();
    ~File();

    void Save();

    /// What happened at reading, for the log (which starts after the settings are read)
    [[nodiscard]] const std::string& Note() const {
        return note;
    }

private:
    std::string path;
    std::string note;
};

/// Takes the settings over from the emulator's file, <user folder>/config/qt-config.ini (old_settings.cpp). False
/// when there is none. The file is only read.
bool ImportOldSettings(std::string& note);

} // namespace UISettings
