// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The one-time takeover of the settings from the file the emulator's code kept (window_settings.h):
   <user folder>/config/qt-config.ini, a QSettings ini file. It is read with QSettings itself, so its escapes, its
   lists and its packed window geometry come out as they went in. The file is only read, never changed.

   What that file's reader did, kept here:
   - "key\default=true" beside a key means the value does not count: the setting is at its default.
   - The controls are an array of profiles ("profiles\1\button_a"); the one in use is "profile" (from 0). There is
     one set of bindings now: the profile that was in use.
   - A hotkey is "Shortcuts\<group>\<name>\KeySeq" and "...\controller_keyseq".
   Per-game files (config/custom/<title>.ini) are not taken over: the only one there was held no value of its own. */

#include <algorithm>
#include <QFileInfo>
#include <QSettings>
#include <QVariant>
#include "acnl_window/acnl/window_settings.h"
#include "common/file_util.h"

namespace UISettings {

namespace {

// The value does not count when the old reader would have used the default instead
bool Counts(const QSettings& old, const QString& key) {
    return old.contains(key) && !old.value(key + QStringLiteral("/default"), false).toBool();
}

// A value's text. (One with commas and no quotes comes back from QSettings as a list.)
QString TextOf(const QVariant& value) {
    if (value.typeId() == QMetaType::QStringList) {
        return value.toStringList().join(QLatin1Char(','));
    }
    return value.toString();
}

// Reads `key` of the open group into a setting. False when it is not there, does not count or is empty.
bool Take(const QSettings& old, const QString& key, Settings::Entry& entry) {
    if (!Counts(old, key)) {
        return false;
    }
    const QString text = TextOf(old.value(key));
    if (text.isEmpty()) {
        return false;
    }
    entry.Parse(text.toStdString());
    return true;
}

bool TakeText(const QSettings& old, const QString& key, std::string& target) {
    if (!Counts(old, key)) {
        return false;
    }
    const QString text = TextOf(old.value(key));
    if (text.isEmpty()) {
        return false;
    }
    target = text.toStdString();
    return true;
}

} // Anonymous namespace

bool ImportOldSettings(std::string& note) {
    const std::string old_path = FileUtil::GetUserPath(FileUtil::UserPath::ConfigDir) + "qt-config.ini";
    const QString old_file = QString::fromStdString(old_path);
    if (!QFileInfo::exists(old_file)) {
        return false;
    }
    const QSettings old(old_file, QSettings::IniFormat);
    int taken = 0;

    // The game's settings: each was "<Group>\<key>", with the key it still has
    static const char* const groups[] = {"Core",    "Renderer",     "Layout",        "Audio",
                                         "System",  "Utility",      "Data Storage",  "Miscellaneous",
                                         "Debugging", "WebService", "VideoDumping",  "Camera"};
    for (Settings::Entry* entry : Settings::Entries()) {
        for (const char* group : groups) {
            const QString key = QString::fromUtf8(group) + QLatin1Char('/') + QString::fromStdString(entry->Key());
            if (old.contains(key)) {
                taken += Take(old, key, *entry);
                break;
            }
        }
    }

    // The controls: the profile that was in use
    {
        QSettings controls(old_file, QSettings::IniFormat);
        controls.beginGroup(QStringLiteral("Controls"));
        const int index = Counts(controls, QStringLiteral("profile")) ? controls.value(QStringLiteral("profile")).toInt() : 0;
        const int count = controls.beginReadArray(QStringLiteral("profiles"));
        if (count > 0) {
            controls.setArrayIndex(std::clamp(index, 0, count - 1));
            auto& profile = Settings::values.current_input_profile;
            for (int i = 0; i < Settings::NativeButton::NumButtons; ++i) {
                taken += TakeText(controls, QString::fromUtf8(Settings::NativeButton::mapping[i]), profile.buttons[i]);
            }
            for (int i = 0; i < Settings::NativeAnalog::NumAnalogs; ++i) {
                taken += TakeText(controls, QString::fromUtf8(Settings::NativeAnalog::mapping[i]), profile.analogs[i]);
            }
            taken += TakeText(controls, QStringLiteral("motion_device"), profile.motion_device);
            taken += TakeText(controls, QStringLiteral("touch_device"), profile.touch_device);
            taken += TakeText(controls, QStringLiteral("controller_touch_device"), profile.controller_touch_device);
            if (Counts(controls, QStringLiteral("use_touchpad"))) {
                profile.use_touchpad = controls.value(QStringLiteral("use_touchpad")).toBool();
                ++taken;
            }
        }
        controls.endArray();
        controls.endGroup();
    }

    // The window's own
    {
        QSettings ui(old_file, QSettings::IniFormat);
        ui.beginGroup(QStringLiteral("UI"));
        taken += Take(ui, QStringLiteral("Paths/screenshotPath"), values.screenshot_path);
        taken += Take(ui, QStringLiteral("screenshot_resolution_factor"), values.screenshot_resolution_factor);
        taken += Take(ui, QStringLiteral("fullscreen"), values.fullscreen);
        taken += Take(ui, QStringLiteral("confirmClose"), values.confirm_before_closing);
        taken += Take(ui, QStringLiteral("pauseWhenInBackground"), values.pause_when_in_background);
        taken += Take(ui, QStringLiteral("muteWhenInBackground"), values.mute_when_in_background);
        taken += Take(ui, QStringLiteral("hideInactiveMouse"), values.hide_mouse);
        if (Counts(ui, QStringLiteral("theme")) && !ui.value(QStringLiteral("theme")).toString().isEmpty()) {
            values.theme = ui.value(QStringLiteral("theme")).toString();
            ++taken;
        }
        if (ui.contains(QStringLiteral("Paths/recentFiles"))) {
            values.recent_files = ui.value(QStringLiteral("Paths/recentFiles")).toStringList();
            values.recent_files.removeAll(QString());
            ++taken;
        }
        const auto geometry = [&ui, &taken](const QString& key, QByteArray& target) {
            if (ui.contains(key)) {
                target = ui.value(key).toByteArray();
                ++taken;
            }
        };
        geometry(QStringLiteral("UILayout/geometry"), values.geometry);
        geometry(QStringLiteral("UILayout/geometryRenderWindow"), values.renderwindow_geometry);
        geometry(QStringLiteral("UILayout/geometrySecondaryWindow"), values.secondarywindow_geometry);

        ui.beginGroup(QStringLiteral("Shortcuts"));
        for (Shortcut& s : values.shortcuts) {
            ui.beginGroup(s.group);
            // (a '/' in a name was a group of its own there, the same as here; "Exit Game" was "Exit Azahar")
            ui.beginGroup(s.name == QStringLiteral("Exit Game") ? QStringLiteral("Exit Azahar") : s.name);
            if (Counts(ui, QStringLiteral("KeySeq"))) {
                s.shortcut.keyseq = TextOf(ui.value(QStringLiteral("KeySeq")));
                ++taken;
            }
            if (Counts(ui, QStringLiteral("controller_keyseq"))) {
                s.shortcut.controller_keyseq = TextOf(ui.value(QStringLiteral("controller_keyseq")));
                ++taken;
            }
            ui.endGroup();
            ui.endGroup();
        }
        ui.endGroup();
        ui.endGroup();
    }

    note = "Settings taken over from " + old_path + " (" + std::to_string(taken) + " values; that file is left as it is)";
    return true;
}

} // namespace UISettings
