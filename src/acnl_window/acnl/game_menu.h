// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <QElapsedTimer>
#include <QTimer>
#include <QWidget>
#include "core/arm/recomp/os/os_host_input.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QSlider;
class QPushButton;
class QStackedWidget;

namespace Common {
class ParamPackage;
}
namespace AcnlInput::Polling {
class DevicePoller;
}

namespace ACNL {

/// The in-game menu (F1 or Esc, or the controller's menu button): drawn over the game in the launcher's look, no Azahar
/// UI. Settings take effect at once (graphics and the screen layout through System::ApplySettings, sound live). The game is paused while it
/// is open (by the main window). It can be used with a controller: the game's own buttons when they are on one.
class GameMenu : public QWidget {
    Q_OBJECT

public:
    GameMenu(QWidget* parent, const QPixmap& icon);
    ~GameMenu() override;

    /// Over `game` (the render window), with the current settings. Not in a game (over the launcher, from its
    /// settings): there is nothing to leave, the button says Close, and the Controls page is the one shown.
    void Open(QWidget* game, bool in_game = true);
    /// let go of the controller (before AcnlInput::Shutdown)
    void ReleaseDevices();
    /// waiting for a key or button to bind (the menu button must not close the menu then)
    bool Capturing() const {
        return capturing != nullptr;
    }

    /// The controller button that opens and closes the menu during play (acnl_launcher.ini "menu_button"; default:
    /// pressing the right stick, on any controller)
    static std::string MenuButtonParam();
    /// how the turbo binding reads (Azahar's "Toggle Turbo Mode" hotkey, kept by the main window)
    void SetTurboText(const QString& text);

signals:
    void Resume();
    void Leave();
    /// a graphics/game setting changed: apply it to the running game and save the config
    void ApplyNow(const QStringList& changed_keys);
    /// the controls changed (Settings::values.current_input_profile): reload the input devices and save
    void ControlsChanged();
    /// the menu button's binding changed (MenuButtonParam)
    void HotkeysChanged();
    /// a new binding for turbo mode: a controller button (its param) or a key (Qt key code); the main window puts it
    /// into Azahar's "Toggle Turbo Mode" hotkey, the one place turbo is bound
    void TurboBound(const QString& controller_param, int key);

protected:
    void paintEvent(QPaintEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    bool event(QEvent* e) override;

private:
    void Load();
    void ShowPage(int i);
    QWidget* BuildScreen();
    /// the large screen's size and the small screen's place only mean something in the Large screen layout
    void UpdateScreenRows();
    QWidget* BuildControls();
    void UpdateControlLabels();
    /// wait for a key, controller button (stick: false) or a moved stick (true); then `done` with the binding
    void Capture(QPushButton* b, bool stick, std::function<void(const std::string&)> done);
    void EndCapture(const std::string& result);
    void ResetControls();

    // Controller navigation while open
    enum PadAction { PadUp, PadDown, PadLeft, PadRight, PadConfirm, PadBack, PadClose, PadTabPrev, PadTabNext, PadCount };
    void PadStart();
    void PadTick();
    void PadDo(int action);
    void PadMove(int dx, int dy);
    void PadFocusFirst();

    QStackedWidget* pages;
    QList<QWidget*> tabs;
    QSlider* volume;
    QLabel* volume_label;
    QSlider* kinds[5];       ///< volume by kind of sound: music, voices, effects, ambience, menus
    QLabel* kind_labels[5];
    QCheckBox* vsync;
    QCheckBox* fxaa;
    QComboBox* res;
    QComboBox* filter;
    QComboBox* motion;
    // Screen: how the two screens are laid out (Settings::values.layout_option and the rest of Azahar's [Layout])
    QComboBox* screen_layout = nullptr;
    QCheckBox* swap_screens = nullptr;
    QCheckBox* upright_screens = nullptr;
    QComboBox* large_size = nullptr;  ///< large_screen_proportion: how many times bigger the large screen is
    QComboBox* small_place = nullptr; ///< small_screen_position
    QWidget* controls_page = nullptr; ///< the page shown first over the launcher
    QComboBox* speed;
    QPushButton* resume_button;
    QPushButton* leave_button;
    bool leave_armed = false; ///< "Back to the launcher" pressed once: the next press leaves
    bool loading = false;

    // Controls: one button per 3DS button, and per stick its binding and four keyboard directions
    std::vector<std::pair<int, QPushButton*>> button_rows;            // (Settings::NativeButton, its button)
    std::vector<std::tuple<int, std::string, QPushButton*>> stick_rows; // (NativeAnalog, "" or direction, button)
    QPushButton* menu_bind = nullptr;  ///< the menu button's binding
    QPushButton* turbo_bind = nullptr; ///< the turbo hotkey's binding
    QString turbo_text;
    QComboBox* turbo_speed = nullptr;
    QComboBox* text_speed = nullptr; ///< how fast talk text types (percent of the game's own; 0 = at once)
    QPushButton* capturing = nullptr;
    bool capture_stick = false;
    bool capture_keys_only = false; ///< a stick's direction: keys and buttons, no axes
    bool capture_pad_only = false;  ///< the menu button: controller buttons, no keys (F1 / Esc already are)
    std::function<void(const std::string&)> capture_done;
    std::vector<std::unique_ptr<AcnlInput::Polling::DevicePoller>> pollers;
    QTimer poll_timer, capture_timeout;

    std::unique_ptr<HostInput::ButtonDevice> pad_buttons[PadCount];
    std::unique_ptr<HostInput::AnalogDevice> pad_stick;
    bool pad_down[PadCount] = {};
    qint64 pad_repeat_at[PadCount] = {};
    bool pad_armed = false; ///< everything let go once since opening (or a capture): only then do presses count
    QElapsedTimer pad_clock;
    QTimer pad_timer;
};

} // namespace ACNL
