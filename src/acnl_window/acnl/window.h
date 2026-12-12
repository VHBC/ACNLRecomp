// Copyright 2014-2025 Citra Emulator Project / Azahar Emulator Project / 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The game's own window. It holds the launcher (acnl/launcher.h) while no game runs and the game's picture while one
   does, with the in-game menu (acnl/game_menu.h), the villager chat's text box (acnl/chat_input.h), the amiibo
   prompt, the hotkeys and the notes over the picture.

   It took the place of the emulator's main window (citra_qt.cpp's GMainWindow, removed from the build on
   2026-11-15), which had done this job with its own menus, game list and tools hidden. What the game used of that
   window is here, as it was there; the rest (the game list, the menu bar, movies, video dumping, multiplayer rooms,
   the debuggers, save states, CIA installing, the updater, the emulator's settings window) is gone. The settings are the launcher's own window
   and the in-game menu; the picture and the game's thread are picture.h, the hotkeys hotkeys.h, the loading
   screen loading.h, the settings file window_settings.h. The cameras are still the emulator's front end code, used as
   it is. */

#pragma once

#include <memory>
#include <string>
#include <vector>
#include <QMainWindow>
#include <QPixmap>
#include <QString>
#include <QStringList>
#include <QTimer>
#include "acnl_window/acnl/hotkeys.h"
#include "acnl_window/acnl/window_settings.h"
#include "core/core.h"
#include "core/arm/recomp/os/os_host_input.h"

class QAction;
class QLabel;

namespace Camera {
class QtMultimediaCameraHandlerFactory;
}

namespace ACNL {

class ChatInput;
class GameMenu;
class GameThread;
class Launcher;
class Loading;
class Picture;

class Window final : public QMainWindow {
    Q_OBJECT

public:
    explicit Window(Core::System& system);
    ~Window() override;

signals:
    void EmulationStarting(GameThread* emu_thread);
    void EmulationStopping();

public slots:
    /// The program came to the front / went to the back (pause and mute in the background, as the settings say).
    void OnAppFocusStateChanged(Qt::ApplicationState state);

protected:
    void closeEvent(QCloseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    void InitializeWidgets();
    void InitializeHotkeys();
    void UpdateUITheme();
    void UpdateWindowTitle();
    void UpdateActions();

    // A game: started, paused, stopped
    void BootGame(const QString& filename);
    bool LoadROM(const QString& filename);
    void ShutdownGame();
    void OnResumeGame();
    void OnPauseGame();
    void OnPauseContinueGame();
    void OnStopGame();
    void OnStopAsked();
    bool ConfirmStop(const QString& question);
    /// The game runs and is not paused (a pause holds it in the frame limiter; the game's thread counts as running)
    bool Playing() const;
    void OnLoadComplete();
    void OnCoreError(Core::System::ResultStatus result, std::string details);
    bool ShowExceptionDialog(Core::System::ResultStatus result, const std::string& details);
    void PreventOSSleep();
    void AllowOSSleep();

    // The picture
    void ToggleFullscreen();
    void ShowFullscreen();
    void HideFullscreen();
    void UpdateSecondaryWindowVisibility();
    void OnSwapScreens();
    void OnRotateScreens();
    void OnCaptureScreenshot();
    void HideMouseCursor();
    void ShowMouseCursor();
    void PlaceFpsOverlay();
    void UpdateStatus();
    void ShowToast(const QString& text);

    // Speed and sound
    bool IsTurboEnabled() const;
    void SetTurboEnabled(bool state);
    void ReloadTurbo();
    QString TurboBindingText() const;
    void SetTurboBinding(const QString& controller_param, int key);
    void AdjustSpeedLimit(bool increase);
    void OnMute();
    void OnDecreaseVolume();
    void OnIncreaseVolume();

    // Menus and prompts
    void ShowPauseMenu();
    void EnsureGameMenu();
    /// The launcher's settings: its Controls button (the in-game menu's controls page, over the launcher), and
    /// what was saved there (the hotkeys and the window's own switches take effect at once).
    void OpenControls();
    void OnLauncherSettingsChanged();
    void CheckAmiiboScan();
    void OnLoadAmiibo();
    void LoadAmiibo(const QString& filename);
    void OnRemoveAmiibo();
    bool ConfirmClose();
    void StoreRecentFile(const QString& filename);

    Core::System& system;
    UISettings::File config; ///< the settings file (before the rest: making it reads the file)
    Hotkeys hotkey_registry;
    std::shared_ptr<Camera::QtMultimediaCameraHandlerFactory> qt_cameras;
    QStringList default_theme_paths;

    QWidget* central = nullptr;
    class QHBoxLayout* layout = nullptr;
    Picture* render_window = nullptr;
    Picture* secondary_window = nullptr;
    Loading* loading_screen = nullptr;
    Launcher* launcher = nullptr;
    GameMenu* game_menu = nullptr;
    bool game_menu_paused = false;
    ChatInput* chat_input = nullptr;

    // What the hotkeys act on (the emulator's main window has these in its menu bar)
    QAction* act_fullscreen = nullptr;
    QAction* act_pause = nullptr;
    QAction* act_stop = nullptr;
    QAction* act_restart = nullptr;
    QAction* act_screenshot = nullptr;
    QAction* act_swap_screens = nullptr;
    QAction* act_upright_screens = nullptr;
    QAction* act_load_amiibo = nullptr;
    QAction* act_remove_amiibo = nullptr;
    QAction* act_exit = nullptr;

    std::unique_ptr<GameThread> emu_thread;
    bool emulation_running = false;
    QString game_title;
    QString game_path;
    bool auto_paused = false;
    bool auto_muted = false;
    bool turbo_mode_active = false;

    /// with the launcher's Debug mode: frames a second, over the game's top left corner
    QLabel* fps_overlay = nullptr;
    QTimer fps_overlay_timer;
    /// a short note over the game (turbo on / off)
    QLabel* toast = nullptr;
    QTimer toast_timer;
    /// the controller button that opens and closes the in-game menu, watched during play
    std::unique_ptr<HostInput::ButtonDevice> menu_button;
    bool menu_button_down = true;
    QTimer menu_button_timer;
    /// the game is looking for an amiibo: asked once per search
    QTimer amiibo_poll;
    bool amiibo_asked = false;
    QTimer status_timer;
    QTimer mouse_hide_timer;
};

} // namespace ACNL
