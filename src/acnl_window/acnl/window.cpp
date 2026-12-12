// Copyright 2014-2025 Citra Emulator Project / Azahar Emulator Project / 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// The game's own window (window.h). Each part does what the emulator's main window (citra_qt.cpp) did for the game
// with its launcher shown, in the same order and with the same settings.

#include <algorithm>
#include <array>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QMessageBox>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScreen>
#include <QSettings>
#include <QShortcut>
#include <QStyleHints>
#include <QTextStream>
#include <QVBoxLayout>
#include <fmt/format.h>
#ifdef _WIN32
#include <windows.h>
#endif
#ifdef HAVE_SDL2
#include <SDL.h>
#endif
#include "acnl_window/acnl/chat_input.h"
#include "acnl_window/acnl/game_menu.h"
#include "acnl_window/acnl/game_builder.h"
#include "acnl_window/acnl/launcher.h"
#include "acnl_window/acnl/loading.h"
#include "acnl_window/acnl/picture.h"
#include "acnl_window/acnl/window.h"
#include "acnl_window/camera/desktop_viewfinder.h"
#include "acnl_window/camera/qt_multimedia_camera.h"
#include "acnl_window/camera/still_image_camera.h"
#include "acnl_window/acnl/window_settings.h"
#include "common/arch.h"
#include "common/file_util.h"
#include "common/logging/backend.h"
#include "common/logging/log.h"
#include "common/memory_detect.h"
#include "common/scm_rev.h"
#include "acnl_settings/settings.h"
#include "core/arm/exception_handler.h"
#include "core/arm/recomp/os/os_parts.h"
#include "core/arm/recomp/recomp_events.h"
#include "core/core.h"
#include "core/frontend/camera/factory.h"
#include "core/arm/recomp/os/os_lock.h"
#include "acnl_input/main.h"
#include "acnl_video/gpu.h"
#include "acnl_video/renderer_base.h"

// There is a bug in the QT implementation on MSYS2 builds that cause corners to appear when the app is switched to
// fullscreen. It is fixed by manually disabling corners through the DWM API (as the emulator's main window does).
#if defined(_WIN32) && !defined(_MSC_VER)
#define ACNL_NEEDS_ROUND_CORNERS_FIX
#include <dwmapi.h>
#endif

namespace ACNL {

namespace {

constexpr int kMouseHideMs = 2500;
constexpr int kRecentFiles = 10;
constexpr int kVolumeSteps = 100;

#ifdef ACNL_NEEDS_ROUND_CORNERS_FIX
class CornerManager {
public:
    static CornerManager& instance() {
        static CornerManager inst;
        return inst;
    }

    void blockRoundedCorners(QWidget* widget, bool block) {
        HWND hwnd = reinterpret_cast<HWND>(widget->winId());
        DWORD pref;

        if (block) {
            pref = DWMWCP_DEFAULT;
            if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &pref, sizeof(pref)))) {
                original_prefs[hwnd] = pref;
            } else {
                original_prefs[hwnd] = DWMWCP_DEFAULT;
            }

            pref = DWMWCP_DONOTROUND;
            DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &pref, sizeof(pref));
        } else {
            auto it = original_prefs.find(hwnd);
            if (it == original_prefs.end())
                return;

            pref = it->second;

            DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &pref, sizeof(pref));

            original_prefs.erase(it);
        }
    }

private:
    CornerManager() = default;
    ~CornerManager() = default;

    std::unordered_map<HWND, DWORD> original_prefs;
};
#endif

void BlockRoundedCorners([[maybe_unused]] QWidget* widget, [[maybe_unused]] bool block) {
#ifdef ACNL_NEEDS_ROUND_CORNERS_FIX
    CornerManager::instance().blockRoundedCorners(widget, block);
#endif
}

bool IsDarkMode() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    // Use colorScheme for Qt 6.5 and later
    const auto scheme = QGuiApplication::styleHints()->colorScheme();
    return scheme == Qt::ColorScheme::Dark;
#else
    // Fallback for Qt 6.4: Check the window palette
    QPalette palette = QGuiApplication::palette();
    return palette.color(QPalette::Window).lightness() < 128; // Rough check for dark mode
#endif
}

} // namespace

Window::Window(Core::System& system_) : system{system_} {
    Common::Log::Initialize();
    Common::Log::Start();
    LOG_INFO(Frontend, "{}", config.Note());

    // Safe initial layout before the launcher choice is applied at game start.
    Settings::values.layout_option = Settings::LayoutOption::Default;

    // The game to start right away: the last argument, when it is not an option (-f / -w: fullscreen or not)
    const QStringList args = QApplication::arguments();
    QString start_path;
    std::optional<bool> fullscreen_override;
    for (int i = 1; i < args.size(); ++i) {
        if (args[i] == QStringLiteral("--fullscreen") || args[i] == QStringLiteral("-f")) {
            fullscreen_override = true;
        } else if (args[i] == QStringLiteral("--windowed") || args[i] == QStringLiteral("-w")) {
            fullscreen_override = false;
        } else if (i == args.size() - 1 && !args[i].startsWith(QChar::fromLatin1('-'))) {
            start_path = args[i];
        }
    }

    // register types to use in slots and signals
    qRegisterMetaType<std::size_t>("std::size_t");
    qRegisterMetaType<Core::System::ResultStatus>("Core::System::ResultStatus");
    qRegisterMetaType<std::string>("std::string");

    // The cameras: the desktop viewfinder for "image" (ACNL_VIEWFINDER=0: the image picker), a webcam for "qt"
    qt_cameras = std::make_shared<Camera::QtMultimediaCameraHandlerFactory>();
    if (qgetenv("ACNL_VIEWFINDER") != "0") {
        Camera::RegisterFactory("image", Camera::MakeDesktopViewfinderFactory());
        LOG_INFO(Service_CAM, "Desktop QR viewfinder enabled (set ACNL_VIEWFINDER=0 for image picker)");
    } else {
        Camera::RegisterFactory("image", std::make_unique<Camera::StillImageCameraFactory>());
    }
    Camera::RegisterFactory("qt", std::make_unique<Camera::QtMultimediaCameraFactory>(qt_cameras));

    central = new QWidget(this);
    layout = new QHBoxLayout(central);
    layout->setContentsMargins(0, 0, 0, 0);
    setCentralWidget(central);
    resize(1081, 730);

    default_theme_paths = QIcon::themeSearchPaths();
    UpdateUITheme();


    // What the hotkeys act on
    const auto action = [this](const QString& text, bool checkable) {
        auto* a = new QAction(text, this);
        a->setCheckable(checkable);
        return a;
    };
    act_fullscreen = action(tr("Fullscreen"), true);
    act_pause = action(tr("Pause"), false);
    act_stop = action(tr("Stop"), false);
    act_restart = action(tr("Restart"), false);
    act_screenshot = action(tr("Capture Screenshot"), false);
    act_swap_screens = action(tr("Swap Screens"), true);
    act_upright_screens = action(tr("Rotate Upright"), true);
    act_load_amiibo = action(tr("Load Amiibo"), false);
    act_remove_amiibo = action(tr("Remove Amiibo"), false);
    act_exit = action(tr("Exit"), false);
    act_remove_amiibo->setEnabled(false);

    InitializeWidgets();
    InitializeHotkeys();

    // Where the window was, and how it was
    {
        // geometry: 55% of the window contents are in the upper screen half, 45% in the lower half
        const QRect screen_rect = screen()->geometry();
        const int w = screen_rect.width() * 2 / 3;
        const int h = screen_rect.height() / 2;
        const int x = (screen_rect.x() + screen_rect.width()) / 2 - w / 2;
        const int y = (screen_rect.y() + screen_rect.height()) / 2 - h * 55 / 100;
        setGeometry(x, y, w, h);
    }
    restoreGeometry(UISettings::values.geometry);
    render_window->restoreGeometry(UISettings::values.renderwindow_geometry);
    secondary_window->restoreGeometry(UISettings::values.secondarywindow_geometry);
    act_fullscreen->setChecked(UISettings::values.fullscreen.GetValue());
    act_swap_screens->setChecked(Settings::values.swap_screen.GetValue());
    act_upright_screens->setChecked(Settings::values.upright_screen.GetValue());
    if (fullscreen_override) {
        act_fullscreen->setChecked(*fullscreen_override);
    }

    // The hotkeys' actions: they work on this window and on the picture
    const auto connect_action = [this](QAction* a, const auto& fn) {
        a->setMenuRole(QAction::NoRole);
        connect(a, &QAction::triggered, this, fn);
        addAction(a);
        render_window->addAction(a);
    };
    connect_action(act_exit, &QMainWindow::close);
    connect_action(act_load_amiibo, &Window::OnLoadAmiibo);
    connect_action(act_remove_amiibo, &Window::OnRemoveAmiibo);
    connect_action(act_pause, &Window::OnPauseContinueGame);
    connect_action(act_stop, &Window::OnStopAsked);
    connect_action(act_restart, [this] {
        if (ConfirmStop(tr("Restart the game?"))) {
            SetTurboEnabled(false); // (the new start runs at normal speed: the turbo state must say so)
            BootGame(QString(game_path));
        }
    });
    connect_action(act_fullscreen, &Window::ToggleFullscreen);
    connect_action(act_swap_screens, &Window::OnSwapScreens);
    connect_action(act_upright_screens, &Window::OnRotateScreens);
    connect_action(act_screenshot, &Window::OnCaptureScreenshot);
    UpdateActions();

    connect(this, &Window::EmulationStarting, render_window, &Picture::OnEmulationStarting);
    connect(this, &Window::EmulationStopping, render_window, &Picture::OnEmulationStopping);
    connect(this, &Window::EmulationStarting, secondary_window, &Picture::OnEmulationStarting);
    connect(this, &Window::EmulationStopping, secondary_window, &Picture::OnEmulationStopping);
    connect(render_window, &Picture::FirstFrameDisplayed, this, &Window::OnLoadComplete);
    connect(&status_timer, &QTimer::timeout, this, &Window::UpdateStatus);

    LOG_INFO(Frontend, "ACNL recomp: its own window | {} | {}-{}", Common::g_build_fullname, Common::g_scm_branch,
             Common::g_scm_desc);
    const auto& mem_info = Common::GetMemInfo();
    LOG_INFO(Frontend, "Host RAM: {:.2f} GiB", mem_info.total_physical_memory / (1024.0 * 1024.0 * 1024.0));
    UpdateWindowTitle();

    if (!launcher->GameIcon().isNull()) {
        const QIcon icon(launcher->GameIcon());
        setWindowIcon(icon);
        render_window->setWindowIcon(icon);
        secondary_window->setWindowIcon(icon);
    }

    show();

    mouse_hide_timer.setInterval(kMouseHideMs);
    connect(&mouse_hide_timer, &QTimer::timeout, this, &Window::HideMouseCursor);

    // A test (ACNL_TEST_OPEN = "settings", "settings:<tab>" or "controls"): that window is opened at the start
    if (const QByteArray open = qgetenv("ACNL_TEST_OPEN"); !open.isEmpty() && start_path.isEmpty()) {
        QTimer::singleShot(1200, this, [this, open] {
            if (open.startsWith("settings")) {
                launcher->OpenSettings(open.contains(':') ? open.mid(open.indexOf(':') + 1).toInt() : 0);
            } else if (open == "controls") {
                OpenControls();
            }
        });
    }

    if (!start_path.isEmpty()) {
        BootGame(start_path);
    }
}

Window::~Window() {
    // Will get automatically deleted otherwise
    if (!render_window->parent()) {
        delete render_window;
    }
}

void Window::InitializeWidgets() {
    render_window = new Picture(this, emu_thread.get(), system, false);
    secondary_window = new Picture(this, emu_thread.get(), system, true);
    render_window->hide();
    secondary_window->hide();
    secondary_window->setParent(nullptr);

    QString fallback_game;
    for (const QString& f : UISettings::values.recent_files) {
        if (QFileInfo::exists(f)) {
            fallback_game = f;
            break;
        }
    }
    launcher = new Launcher(QString::fromStdString(FileUtil::GetUserPath(FileUtil::UserPath::UserDir)),
                            QString::fromStdString(FileUtil::GetUserPath(FileUtil::UserPath::SDMCDir)), fallback_game, this);
    layout->addWidget(launcher);
    connect(launcher, &Launcher::PlayRequested, this, [this](const QString& path) { BootGame(path); });
    connect(launcher, &Launcher::SettingsRequested, this, &Window::OpenControls);
    connect(launcher, &Launcher::SettingsChanged, this, &Window::OnLauncherSettingsChanged);
    connect(launcher, &Launcher::QuitRequested, this, &QWidget::close);
    connect(launcher, &Launcher::GameInfoChanged, this, [this] {
        if (!launcher->GameIcon().isNull()) {
            setWindowIcon(launcher->GameIcon());
            render_window->setWindowIcon(launcher->GameIcon());
        }
        UpdateWindowTitle();
    });

    auto* menu_key = new QShortcut(QKeySequence(Qt::Key_F1), this);
    menu_key->setContext(Qt::ApplicationShortcut);
    connect(menu_key, &QShortcut::activated, this, &Window::ShowPauseMenu);

    fps_overlay = new QLabel(this, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus);
    fps_overlay->setAttribute(Qt::WA_TranslucentBackground);
    fps_overlay->setAttribute(Qt::WA_TransparentForMouseEvents);
    fps_overlay->setAttribute(Qt::WA_ShowWithoutActivating);
    fps_overlay->setStyleSheet(QStringLiteral(
        "QLabel { color: #ffffff; background: rgba(0, 0, 0, 150); border-radius: 6px; padding: 3px 8px;"
        " font-size: 14px; font-weight: 700; }"));
    fps_overlay->hide();
    fps_overlay_timer.setInterval(200); // keeps it on the game while the window moves
    connect(&fps_overlay_timer, &QTimer::timeout, this, &Window::PlaceFpsOverlay);
    amiibo_poll.setInterval(300);
    connect(&amiibo_poll, &QTimer::timeout, this, &Window::CheckAmiiboScan);

    loading_screen = new Loading(this);
    loading_screen->hide();
    layout->addWidget(loading_screen);
    connect(loading_screen, &Loading::Hidden, this, [this] {
        loading_screen->Clear();
        if (emulation_running) {
            render_window->show();
            render_window->setFocus();
            render_window->activateWindow();
        }
    });

    // The picture is in this window
    layout->addWidget(render_window);
    render_window->setFocusPolicy(Qt::StrongFocus);

    AcnlInput::Init();

    // the villager chat asks for the player's line on the emulation thread: the text box opens on the GUI thread
    Core::SetRecompChatAsk([this](const std::string& villager) {
        QMetaObject::invokeMethod(
            this,
            [this, who = QString::fromStdString(villager)] {
                if (!chat_input) {
                    chat_input = new ChatInput(this, launcher->GameIcon());
                }
                chat_input->Ask(render_window, who);
            },
            Qt::QueuedConnection);
    });

    // the in-game menu's controller button (made here: input devices need AcnlInput::Init)
    menu_button_timer.setInterval(16);
    connect(&menu_button_timer, &QTimer::timeout, this, [this] {
        if (!menu_button) {
            menu_button = HostInput::CreateDevice<HostInput::ButtonDevice>(GameMenu::MenuButtonParam());
            menu_button_down = true; // held while it changed: wait for a new press
        }
        const bool down = menu_button->GetStatus();
        if (game_menu && game_menu->isVisible() && game_menu->Capturing()) {
            menu_button_down = true; // being bound: it is the menu's input now
            return;
        }
        if (down && !menu_button_down && emulation_running) {
            ShowPauseMenu(); // opens, or closes when open
        }
        menu_button_down = down;
    });
    menu_button_timer.start();

    toast = new QLabel(this, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus);
    toast->setAttribute(Qt::WA_TranslucentBackground);
    toast->setAttribute(Qt::WA_TransparentForMouseEvents);
    toast->setAttribute(Qt::WA_ShowWithoutActivating);
    toast->setStyleSheet(QStringLiteral(
        "QLabel { color: #4a3b26; background: #fbf4df; border: 3px solid #e2cf9f; border-radius: 14px;"
        " padding: 6px 18px; font-size: 16px; font-weight: 800; }"));
    toast->hide();
    toast_timer.setSingleShot(true);
    connect(&toast_timer, &QTimer::timeout, toast, &QLabel::hide);
}

void Window::InitializeHotkeys() {
    hotkey_registry.LoadHotkeys();
    hotkey_registry.buttonMonitor.start(16);

    const QString main_window = QStringLiteral("Main Window");

    // The hotkeys that are actions
    const auto link_action_shortcut = [&](QAction* action, const QString& action_name) {
        const auto context = hotkey_registry.GetShortcutContext(main_window, action_name);
        const auto shortcut = hotkey_registry.GetKeySequence(main_window, action_name);
        action->setShortcut(shortcut);
        action->setShortcutContext(context);
        action->setAutoRepeat(false);
        this->addAction(action);
        // handle the shortcuts that are different per-screen
        if (context == Qt::WidgetShortcut) {
            render_window->addAction(action);
            secondary_window->addAction(action);
        }
        hotkey_registry.SetAction(main_window, action_name, action);
    };
    link_action_shortcut(act_load_amiibo, QStringLiteral("Load Amiibo"));
    link_action_shortcut(act_remove_amiibo, QStringLiteral("Remove Amiibo"));
    link_action_shortcut(act_exit, QStringLiteral("Exit Game"));
    link_action_shortcut(act_restart, QStringLiteral("Restart Emulation"));
    link_action_shortcut(act_pause, QStringLiteral("Continue/Pause Emulation"));
    link_action_shortcut(act_stop, QStringLiteral("Stop Emulation"));
    link_action_shortcut(act_fullscreen, QStringLiteral("Fullscreen"));
    link_action_shortcut(act_screenshot, QStringLiteral("Capture Screenshot"));
    link_action_shortcut(act_swap_screens, QStringLiteral("Swap Screens"));
    link_action_shortcut(act_upright_screens, QStringLiteral("Rotate Screens Upright"));

    // The hotkeys that are not
    const auto connect_shortcut = [&](const QString& action_name, const auto& function) {
        const auto* hotkey = hotkey_registry.GetHotkey(main_window, action_name, this);
        connect(hotkey, &QShortcut::activated, this, function);
    };
    connect_shortcut(QStringLiteral("Exit Fullscreen"), [this] { ShowPauseMenu(); });
    connect_shortcut(QStringLiteral("Toggle Texture Dumping"),
                     [] { Settings::values.dump_textures = !Settings::values.dump_textures; });
    connect_shortcut(QStringLiteral("Toggle Custom Textures"),
                     [] {
                         // (the mods' packs: their switch for this run; without any, the player's own setting)
                         auto& v = Settings::values;
                         if (v.mod_textures_there) {
                             v.mod_textures = !v.mod_textures;
                         } else {
                             v.custom_textures = !v.custom_textures;
                         }
                     });
    connect_shortcut(QStringLiteral("Toggle Turbo Mode"), [this] {
        if (game_menu && game_menu->isVisible() && game_menu->Capturing()) {
            return; // the in-game menu is waiting for a button to bind: this press is for that
        }
        SetTurboEnabled(!IsTurboEnabled());
        if (emulation_running) {
            const int limit = static_cast<int>(Settings::values.turbo_limit.GetValue());
            ShowToast(!IsTurboEnabled() ? tr("Turbo off") : limit > 0 ? tr("Turbo on (%1%)").arg(limit) : tr("Turbo on (unlimited)"));
        }
    });
    connect_shortcut(QStringLiteral("Increase Speed Limit"), [this] { AdjustSpeedLimit(true); });
    connect_shortcut(QStringLiteral("Decrease Speed Limit"), [this] { AdjustSpeedLimit(false); });
    connect_shortcut(QStringLiteral("Audio Mute/Unmute"), &Window::OnMute);
    connect_shortcut(QStringLiteral("Audio Volume Down"), &Window::OnDecreaseVolume);
    connect_shortcut(QStringLiteral("Audio Volume Up"), &Window::OnIncreaseVolume);

    static constexpr u16 FACTOR_3D_STEP = 5;
    connect_shortcut(QStringLiteral("Decrease 3D Factor"), [] {
        const auto factor_3d = Settings::values.factor_3d.GetValue();
        if (factor_3d > 0) {
            if (factor_3d % FACTOR_3D_STEP != 0) {
                Settings::values.factor_3d = factor_3d - (factor_3d % FACTOR_3D_STEP);
            } else {
                Settings::values.factor_3d = factor_3d - FACTOR_3D_STEP;
            }
        }
    });
    connect_shortcut(QStringLiteral("Increase 3D Factor"), [] {
        const auto factor_3d = Settings::values.factor_3d.GetValue();
        if (factor_3d < 255) {
            if (factor_3d % FACTOR_3D_STEP != 0) {
                Settings::values.factor_3d = factor_3d + FACTOR_3D_STEP - (factor_3d % FACTOR_3D_STEP);
            } else {
                Settings::values.factor_3d = factor_3d + FACTOR_3D_STEP;
            }
        }
    });
}

void Window::UpdateActions() {
    for (QAction* a : {act_stop, act_restart, act_load_amiibo, act_pause, act_screenshot}) {
        a->setEnabled(emulation_running);
    }
    if (!emulation_running) {
        act_remove_amiibo->setEnabled(false);
    }
}

void Window::OnAppFocusStateChanged(Qt::ApplicationState state) {
    if (!emulation_running) {
        return;
    }
    if (UISettings::values.pause_when_in_background) {
        // (paused = the frame limiter holds the game: IsRunning() stays true through a pause, so the test on it
        // never resumed the game again)
        if (Playing() && (state & (Qt::ApplicationHidden | Qt::ApplicationInactive))) {
            auto_paused = true;
            OnPauseGame();
        } else if (!Playing() && auto_paused && state == Qt::ApplicationActive) {
            auto_paused = false;
            OnResumeGame();
        }
    }
    if (UISettings::values.mute_when_in_background) {
        if (!Settings::values.audio_muted && (state & (Qt::ApplicationHidden | Qt::ApplicationInactive))) {
            Settings::values.audio_muted = true;
            auto_muted = true;
        } else if (auto_muted && state == Qt::ApplicationActive) {
            Settings::values.audio_muted = false;
            auto_muted = false;
        }
    }
}

void Window::PreventOSSleep() {
#ifdef _WIN32
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);
#elif defined(HAVE_SDL2)
    SDL_DisableScreenSaver();
#endif
}

void Window::AllowOSSleep() {
#ifdef _WIN32
    SetThreadExecutionState(ES_CONTINUOUS);
#elif defined(HAVE_SDL2)
    SDL_EnableScreenSaver();
#endif
}

bool Window::LoadROM(const QString& filename) {
    // Shutdown previous session if the emu thread is still active...
    if (emu_thread) {
        ShutdownGame();
    }

    if (!render_window->InitRenderTarget() || !secondary_window->InitRenderTarget()) {
        LOG_CRITICAL(Frontend, "Failed to initialize render targets!");
        return false;
    }

    const auto scope = render_window->Acquire();

    const Core::System::ResultStatus result{system.Load(*render_window, filename.toStdString(), secondary_window)};
    if (result != Core::System::ResultStatus::Success) {
        LOG_CRITICAL(Frontend, "Failed to load the game ({}): error {}", filename.toStdString(), static_cast<int>(result));
        switch (result) {
        case Core::System::ResultStatus::ErrorLoader_ErrorEncrypted:
            QMessageBox::critical(this, tr("The game's file is encrypted"),
                                  tr("This copy of the game is encrypted and cannot be started. A decrypted copy is needed."));
            break;
        case Core::System::ResultStatus::ErrorN3DSApplication:
            QMessageBox::critical(this, tr("Invalid system mode"),
                                  tr("New 3DS exclusive applications cannot be loaded without enabling the New 3DS mode."));
            break;
        case Core::System::ResultStatus::ErrorGetLoader:
        case Core::System::ResultStatus::ErrorSystemMode:
        case Core::System::ResultStatus::ErrorLoader_ErrorInvalidFormat:
            QMessageBox::critical(this, tr("The game's file could not be read"),
                                  tr("The file is not a game this program can start:<br>%1").arg(filename));
            break;
        case Core::System::ResultStatus::ErrorLoader_ErrorPatches:
        case Core::System::ResultStatus::ErrorLoader_ErrorPatchesInvalidTitle:
            QMessageBox::critical(this, tr("Error applying patches"),
                                  tr("A patch could not be applied to the game.<br/>Please check the log for more details."));
            break;
        default:
            QMessageBox::critical(this, tr("The game could not be started"),
                                  tr("An error occurred while starting the game.<br/>Please see the log for more details."));
            break;
        }
        return false;
    }

    game_title = launcher->GameTitle();
    UpdateWindowTitle();
    game_path = filename;

    return true;
}

void Window::BootGame(const QString& filename) {
    if (emu_thread) {
        ShutdownGame();
    }
    // the game's code (and the mods' files) made from the player's own game file first, if not done yet
    if (!EnsureGameCode(this, filename)) {
        return;
    }
    launcher->UseGameIfNone(filename); // (a game file dropped onto ACNL.exe is the one Play starts next time)

    LOG_INFO(Frontend, "ACNL recomp: starting the game...");
    StoreRecentFile(filename); // Put the filename on top of the list

    launcher->ApplyScreenLayout(); // (the screen layout chosen in the launcher)
    act_swap_screens->setChecked(Settings::values.swap_screen.GetValue());
    act_upright_screens->setChecked(Settings::values.upright_screen.GetValue());
    LOG_INFO(Frontend, "ACNL launcher: screen layout {}", static_cast<int>(Settings::values.layout_option.GetValue()));

    system.ApplySettings();
    for (const Settings::Entry* entry : Settings::Entries()) { // the settings the game starts with, for the log
        if (entry->Section() != "Window" && entry->Section() != "Controls") {
            LOG_INFO(Config, "{}.{}: {}", entry->Section(), entry->Key(), entry->Text());
        }
    }

    // Save configurations
    if (!act_fullscreen->isChecked()) {
        UISettings::values.geometry = saveGeometry();
        UISettings::values.renderwindow_geometry = render_window->saveGeometry();
    }
    UISettings::values.fullscreen = act_fullscreen->isChecked();
    config.Save();

    if (!LoadROM(filename)) {
        render_window->ReleaseRenderTarget();
        secondary_window->ReleaseRenderTarget();
        return;
    }

    // Create and start the emulation thread
    emu_thread = std::make_unique<GameThread>(system, *render_window);
    emit EmulationStarting(emu_thread.get());
    emu_thread->start();

    connect(render_window, &Picture::Closed, this, &Window::OnStopAsked);
    connect(render_window, &Picture::MouseActivity, this, &Window::ShowMouseCursor);
    connect(secondary_window, &Picture::Closed, this, &Window::OnStopAsked);
    connect(secondary_window, &Picture::MouseActivity, this, &Window::ShowMouseCursor);
    connect(emu_thread.get(), &GameThread::LoadProgress, loading_screen, &Loading::OnLoadProgress, Qt::QueuedConnection);
    connect(emu_thread.get(), &GameThread::HideLoadingScreen, loading_screen, &Loading::OnLoadComplete);
    connect(emu_thread.get(), &GameThread::ErrorThrown, this, &Window::OnCoreError);

    // Update the GUI
    launcher->hide();
    amiibo_asked = false;
    amiibo_poll.start();
    status_timer.start(1000);

    if (UISettings::values.hide_mouse) {
        mouse_hide_timer.start();
        setMouseTracking(true);
    }

    loading_screen->Prepare(launcher->GameIcon(), launcher->GameTitle());
    loading_screen->show();

    emulation_running = true;
    if (act_fullscreen->isChecked()) {
        ShowFullscreen();
    }

    OnResumeGame();
}

void Window::ShutdownGame() {
    if (!emulation_running) {
        return;
    }
    if (chat_input) {
        chat_input->Cancel();
    }
    fps_overlay->hide();
    fps_overlay_timer.stop();
    amiibo_poll.stop();

    if (act_fullscreen->isChecked()) {
        HideFullscreen();
    }

    AllowOSSleep();

    emu_thread->RequestStop();

    // Frame advancing must be cancelled in order to release the emu thread from waiting
    system.frame_limiter.SetFrameAdvancing(false);

    emit EmulationStopping();

    // Wait for emulation thread to complete and delete it
    emu_thread->wait();
    emu_thread = nullptr;

    // The emulation is stopped, so closing the window or not does not matter anymore
    disconnect(render_window, &Picture::Closed, this, &Window::OnStopAsked);
    disconnect(secondary_window, &Picture::Closed, this, &Window::OnStopAsked);
    disconnect(render_window, &Picture::MouseActivity, this, &Window::ShowMouseCursor);
    disconnect(secondary_window, &Picture::MouseActivity, this, &Window::ShowMouseCursor);

    render_window->hide();
    secondary_window->hide();
    loading_screen->hide();
    loading_screen->Clear();
    launcher->show();
    launcher->GameStopped();

    setMouseTracking(false);
    status_timer.stop();

    emulation_running = false;

    game_title.clear();
    UpdateWindowTitle();

    game_path.clear();

    UpdateActions();

    // When closing the game, destroy the GLWindow to clear the context after the game is closed
    render_window->ReleaseRenderTarget();
    secondary_window->ReleaseRenderTarget();
}

void Window::OnResumeGame() {
    qt_cameras->ResumeCameras();
    PreventOSSleep();
    emu_thread->SetRunning(true);
    system.frame_limiter.SetFrameAdvancing(false);
    UpdateActions();
}

void Window::OnPauseGame() {
    system.frame_limiter.SetFrameAdvancing(true);
    qt_cameras->PauseCameras();
    UpdateActions();
    AllowOSSleep();
}

void Window::OnPauseContinueGame() {
    if (emulation_running) {
        if (emu_thread->IsRunning() && !system.frame_limiter.IsFrameAdvancing()) {
            OnPauseGame();
        } else {
            OnResumeGame();
        }
    }
}

void Window::OnStopGame() {
    SetTurboEnabled(false);
    ShutdownGame();
}

bool Window::Playing() const {
    return emu_thread && emu_thread->IsRunning() && !system.frame_limiter.IsFrameAdvancing();
}

// Stop and Restart from a key or a window's close button end play at once: asked first (the in-game menu's Leave
// asks in its own way and calls OnStopGame itself).
bool Window::ConfirmStop(const QString& question) {
    if (!emu_thread || !UISettings::values.confirm_before_closing) {
        return true;
    }
    return QMessageBox::question(this, windowTitle(), question + tr("\nAnything not saved in the game is lost."),
                                 QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
}

void Window::OnStopAsked() {
    if (ConfirmStop(tr("Stop the game?"))) {
        OnStopGame();
    }
}

void Window::OnLoadComplete() {
    loading_screen->OnLoadComplete();
    UpdateSecondaryWindowVisibility();
}

void Window::ToggleFullscreen() {
    if (!emulation_running) {
        return;
    }
    if (act_fullscreen->isChecked()) {
        ShowFullscreen();
    } else {
        HideFullscreen();
    }
}

void Window::ShowFullscreen() {
    UISettings::values.geometry = saveGeometry();
    BlockRoundedCorners(this, true);
    showFullScreen();
}

void Window::HideFullscreen() {
    BlockRoundedCorners(this, false);
    showNormal();
    restoreGeometry(UISettings::values.geometry);
}

void Window::UpdateSecondaryWindowVisibility() {
    if (!emulation_running) {
        return;
    }
    if (Settings::values.layout_option.GetValue() == Settings::LayoutOption::SeparateWindows) {
        secondary_window->restoreGeometry(UISettings::values.secondarywindow_geometry);
        secondary_window->show();
    } else {
        UISettings::values.secondarywindow_geometry = secondary_window->saveGeometry();
        secondary_window->hide();
    }
    // make sure focus is on primary window whenever this changes
    QApplication::setActiveWindow(this);
}

void Window::OnSwapScreens() {
    Settings::values.swap_screen = act_swap_screens->isChecked();
    if (system.IsPoweredOn()) {
        system.GPU().Renderer().UpdateCurrentFramebufferLayout();
    }
}

void Window::OnRotateScreens() {
    Settings::values.upright_screen = act_upright_screens->isChecked();
    system.ApplySettings();
}

void Window::OnCaptureScreenshot() {
    if (!emu_thread) [[unlikely]] {
        return;
    }

    // Empty in the settings: the program's own folder, as the settings page says (an empty path used to end up as
    // the root of the drive, where nothing can be written, and nothing was shown)
    std::string path = UISettings::values.screenshot_path.GetValue();
    if (path.find("AzaharPlus/screenshots") != std::string::npos || path.find("AzaharPlus\\screenshots") != std::string::npos) {
        path.clear(); // (the default of the emulator this program once was, carried over: the own folder now)
        UISettings::values.screenshot_path = std::string{};
    }
    if (path.empty()) {
        path = FileUtil::GetUserPath(FileUtil::UserPath::UserDir) + "screenshots/";
    }
    if (!QDir().mkpath(QString::fromStdString(path))) {
        QMessageBox::information(this, tr("Screenshot"),
                                 tr("The screenshot folder \"%1\" cannot be made. Choose another one in the settings.")
                                     .arg(QString::fromStdString(path)));
        return;
    }
    static QRegularExpression expr(QStringLiteral("[\\/:?\"<>|]"));
    const std::string filename = QString(game_title).remove(expr).toStdString();
    const std::string timestamp = QDateTime::currentDateTime().toString(QStringLiteral("dd.MM.yy_hh.mm.ss.z")).toStdString();
    if (path.back() != '/' && path.back() != '\\') {
        path += '/';
    }
    path.append(fmt::format("{}_{}.png", filename, timestamp));

    auto* const screenshot_window = secondary_window->HasFocus() ? secondary_window : render_window;
    screenshot_window->CaptureScreenshot(UISettings::values.screenshot_resolution_factor.GetValue(), QString::fromStdString(path));
    // The picture is taken from the next frame drawn. A paused game (the in-game menu is open, or F4) draws just
    // that one frame and stays paused: it used to be resumed here for good, behind the menu.
    if (!Playing()) {
        system.frame_limiter.AdvanceFrame();
    }
}

void Window::HideMouseCursor() {
    if (!emu_thread || !UISettings::values.hide_mouse.GetValue()) {
        mouse_hide_timer.stop();
        ShowMouseCursor();
        return;
    }
    render_window->setCursor(QCursor(Qt::BlankCursor));
    secondary_window->setCursor(QCursor(Qt::BlankCursor));
    setCursor(QCursor(Qt::BlankCursor));
}

void Window::ShowMouseCursor() {
    unsetCursor();
    render_window->unsetCursor();
    secondary_window->unsetCursor();
    if (emu_thread && UISettings::values.hide_mouse) {
        mouse_hide_timer.start();
    }
}

void Window::mouseMoveEvent([[maybe_unused]] QMouseEvent* event) {
    ShowMouseCursor();
}

void Window::mousePressEvent([[maybe_unused]] QMouseEvent* event) {
    ShowMouseCursor();
}

void Window::mouseReleaseEvent([[maybe_unused]] QMouseEvent* event) {
    ShowMouseCursor();
}

void Window::PlaceFpsOverlay() {
    if (!render_window->isVisible() || isMinimized()) {
        fps_overlay->hide();
        return;
    }
    fps_overlay->move(render_window->mapToGlobal(QPoint(10, 10)));
}

void Window::UpdateStatus() {
    if (!emu_thread) [[unlikely]] {
        status_timer.stop();
        return;
    }
    const auto results = system.GetAndResetPerfStats();
    if (launcher->DebugMode() && render_window->isVisible()) {
        fps_overlay->setText(QStringLiteral("%1 FPS").arg(qRound(results.game_fps)));
        fps_overlay->adjustSize();
        PlaceFpsOverlay();
        fps_overlay->show();
        fps_overlay_timer.start();
    } else {
        fps_overlay->hide();
        fps_overlay_timer.stop();
    }
}

void Window::ShowToast(const QString& text) {
    if (!toast || !render_window) {
        return;
    }
    toast->setText(text);
    toast->adjustSize();
    toast->move(render_window->mapToGlobal(QPoint((render_window->width() - toast->width()) / 2, 18)));
    toast->show();
    toast->raise();
    toast_timer.start(1600);
}

bool Window::IsTurboEnabled() const {
    return turbo_mode_active;
}

void Window::SetTurboEnabled(bool state) {
    turbo_mode_active = state;
    ReloadTurbo();
}

void Window::ReloadTurbo() {
    if (IsTurboEnabled()) {
        Settings::temporary_frame_limit = Settings::values.turbo_limit.GetValue();
        Settings::is_temporary_frame_limit = true;
    } else {
        Settings::is_temporary_frame_limit = false;
    }
}

QString Window::TurboBindingText() const {
    QStringList parts;
    for (const auto& s : UISettings::values.shortcuts) {
        if (s.group == QStringLiteral("Main Window") && s.name == QStringLiteral("Toggle Turbo Mode")) {
            if (!s.shortcut.controller_keyseq.isEmpty()) {
                parts << Hotkeys::SequenceToString(s.shortcut.controller_keyseq);
            }
            const QKeySequence key = QKeySequence::fromString(s.shortcut.keyseq, QKeySequence::NativeText);
            if (!key.isEmpty()) {
                parts << key.toString(QKeySequence::NativeText);
            }
        }
    }
    return parts.join(QStringLiteral("  or  "));
}

void Window::SetTurboBinding(const QString& controller_param, int key) {
    const QString group = QStringLiteral("Main Window"), name = QStringLiteral("Toggle Turbo Mode");
    UISettings::Shortcut* entry = nullptr;
    for (auto& s : UISettings::values.shortcuts) {
        if (s.group == group && s.name == name) {
            entry = &s;
        }
    }
    if (!entry) {
        UISettings::values.shortcuts.push_back(
            {name, group, UISettings::ContextualShortcut({QString(), QString(), Qt::ApplicationShortcut})});
        entry = &UISettings::values.shortcuts.back();
    }
    // a controller button replaces the controller binding, a key the keyboard one; the other stays
    if (!controller_param.isEmpty()) {
        entry->shortcut.controller_keyseq = controller_param;
    }
    if (key) {
        entry->shortcut.keyseq = QKeySequence(key).toString(QKeySequence::NativeText);
    }
    InitializeHotkeys(); // as after the settings window's own hotkey page
    config.Save();
    if (game_menu) {
        game_menu->SetTurboText(TurboBindingText());
    }
}

void Window::AdjustSpeedLimit(bool increase) {
    const int SPEED_LIMIT_STEP = 5;
    auto active_limit = IsTurboEnabled() ? &Settings::values.turbo_limit : &Settings::values.frame_limit;
    const auto active_limit_value = active_limit->GetValue();
    if (active_limit_value == 0) { // "Unlimited" (0 is no number to step from: "+" used to make it 5%)
        if (!increase) {
            active_limit->SetValue(200);
            if (IsTurboEnabled()) {
                ReloadTurbo();
            }
        }
        return;
    }

    if (increase) {
        if (active_limit_value < 995) {
            active_limit->SetValue(active_limit_value + SPEED_LIMIT_STEP);
        }
    } else {
        if (active_limit_value > SPEED_LIMIT_STEP) {
            active_limit->SetValue(active_limit_value - SPEED_LIMIT_STEP);
        }
    }

    if (IsTurboEnabled()) {
        ReloadTurbo();
    }
}

void Window::OnMute() {
    Settings::values.audio_muted = !Settings::values.audio_muted;
}

void Window::OnDecreaseVolume() {
    Settings::values.audio_muted = false;
    const auto current_volume = static_cast<s32>(Settings::values.volume.GetValue() * kVolumeSteps);
    int step = 5;
    if (current_volume <= 30) {
        step = 2;
    }
    if (current_volume <= 6) {
        step = 1;
    }
    const auto value = static_cast<float>(std::max(current_volume - step, 0)) / kVolumeSteps;
    Settings::values.volume.SetValue(value);
}

void Window::OnIncreaseVolume() {
    Settings::values.audio_muted = false;
    const auto current_volume = static_cast<s32>(Settings::values.volume.GetValue() * kVolumeSteps);
    int step = 5;
    if (current_volume < 30) {
        step = 2;
    }
    if (current_volume < 6) {
        step = 1;
    }
    const auto value = static_cast<float>(std::min(current_volume + step, kVolumeSteps)) / kVolumeSteps;
    Settings::values.volume.SetValue(value);
}

void Window::EnsureGameMenu() {
    if (game_menu) {
        return;
    }
    game_menu = new GameMenu(this, launcher->GameIcon());
    connect(game_menu, &GameMenu::Resume, this, [this] {
        game_menu->hide();
        if (!emulation_running) { // (it was the launcher's controls page)
            activateWindow();
            return;
        }
        if (game_menu_paused) {
            OnResumeGame();
        }
        game_menu_paused = false;
        render_window->activateWindow();
        render_window->setFocus();
    });
    connect(game_menu, &GameMenu::Leave, this, [this] { // (the menu asks first: press twice)
        game_menu->hide();
        game_menu_paused = false;
        OnStopGame();
    });
    connect(game_menu, &GameMenu::HotkeysChanged, this, [this] {
        menu_button.reset(); // made again from the new binding on the next poll
    });
    connect(game_menu, &GameMenu::TurboBound, this, &Window::SetTurboBinding);
    game_menu->SetTurboText(TurboBindingText());
    connect(game_menu, &GameMenu::ControlsChanged, this, [this] {
        AcnlInput::ReloadInputDevices();
        system.ApplySettings();
        config.Save();
    });
    connect(game_menu, &GameMenu::ApplyNow, this, [this](const QStringList& keys) {
        // which of the changed settings are the screen layout's
        static const QStringList screen_keys = {QStringLiteral("layout_option"), QStringLiteral("swap_screen"),
                                                QStringLiteral("upright_screen"),
                                                QStringLiteral("large_screen_proportion"),
                                                QStringLiteral("small_screen_position")};
        bool layout_changed = false;
        for (const QString& k : keys) {
            layout_changed |= screen_keys.contains(k);
        }
        system.ApplySettings();
        if (layout_changed) {
            act_swap_screens->setChecked(Settings::values.swap_screen.GetValue()); // (the hotkeys toggle from these)
            act_upright_screens->setChecked(Settings::values.upright_screen.GetValue());
            // the launcher's choice is applied at each Play: it must be this one now
            launcher->SetScreenLayout(static_cast<int>(Settings::values.layout_option.GetValue()));
            UpdateSecondaryWindowVisibility();
            if (game_menu->isVisible()) { // (that made the main window the active one)
                game_menu->raise();
                game_menu->activateWindow();
            }
        }
        if (IsTurboEnabled()) {
            ReloadTurbo(); // a new turbo speed while it is on
        }
        config.Save();
    });
}

void Window::ShowPauseMenu() {
    if (chat_input && chat_input->isVisible()) { // Esc / F1 / the menu button while typing to a villager: never mind
        chat_input->Cancel();
        return;
    }
    if (game_menu && game_menu->isVisible()) { // (open: this closes it, in a game or over the launcher)
        emit game_menu->Resume();
        return;
    }
    if (!emulation_running) {
        return;
    }
    EnsureGameMenu();
    game_menu_paused = Playing(); // (not when F4 had paused it already: closing the menu must not resume that)
    if (game_menu_paused) {
        OnPauseGame();
    }
    game_menu->Open(render_window);
}

void Window::OpenControls() {
    if (emulation_running) {
        return; // (in a game the in-game menu has the same page)
    }
    EnsureGameMenu();
    game_menu_paused = false;
    game_menu->Open(launcher, false);
}

void Window::OnLauncherSettingsChanged() {
    config.Save();
    InitializeHotkeys(); // (the settings window's hotkey page)
    if (!emulation_running) {
        act_fullscreen->setChecked(UISettings::values.fullscreen.GetValue());
    }
}

void Window::CheckAmiiboScan() {
    if (!emu_thread || !emu_thread->IsRunning()) {
        return;
    }
    Os::AmiiboMenu nfc(system);
    if (!nfc) {
        return;
    }
    bool searching;
    {
        // never wait for the lock here: the emulator may be holding it while it waits for this (GUI) thread, as the
        // camera does for its image file dialog (a deadlock: the game froze at the QR code reader)
        std::unique_lock lock{Os::SystemLock(), std::try_to_lock};
        if (!lock.owns_lock()) {
            return;
        }
        searching = nfc->IsSearchingForAmiibos() && !nfc->IsTagActive();
    }
    if (!searching) {
        amiibo_asked = false; // a new scan asks again
        return;
    }
    if (amiibo_asked) {
        return;
    }
    amiibo_asked = true;
    const bool was_playing = Playing(); // (the in-game menu may have it paused: then it stays so)
    if (was_playing) {
        OnPauseGame();
    }
    QSettings ini(QString::fromStdString(FileUtil::GetUserPath(FileUtil::UserPath::UserDir)) + QStringLiteral("acnl_launcher.ini"),
                  QSettings::IniFormat);
    const QString filename =
        QFileDialog::getOpenFileName(this, tr("The game is looking for an amiibo"), ini.value(QStringLiteral("amiibo_dir")).toString(),
                                     tr("Amiibo File") + QStringLiteral(" (*.bin);;") + tr("All Files") + QStringLiteral(" (*.*)"));
    if (!filename.isEmpty()) {
        ini.setValue(QStringLiteral("amiibo_dir"), QFileInfo(filename).absolutePath());
        LoadAmiibo(filename);
    }
    if (emulation_running && was_playing) {
        OnResumeGame();
    }
}

void Window::OnLoadAmiibo() {
    if (!emu_thread || !emu_thread->IsRunning()) [[unlikely]] {
        return;
    }
    Os::AmiiboMenu nfc(system);
    if (!nfc) {
        return;
    }
    // (the lock only for the two looks at the reader: held over the file dialog it froze the game at its next
    // request for as long as the dialog was open)
    bool active, searching;
    {
        std::scoped_lock lock{Os::SystemLock()};
        active = nfc->IsTagActive();
        searching = nfc->IsSearchingForAmiibos();
    }
    if (active) {
        QMessageBox::warning(this, tr("Error opening amiibo data file"), tr("A tag is already in use."));
        return;
    }
    if (!searching) {
        QMessageBox::warning(this, tr("Error opening amiibo data file"), tr("Application is not looking for amiibos."));
        return;
    }
    const QString file_filter = tr("Amiibo File") + QStringLiteral(" (*.bin);;") + tr("All Files") + QStringLiteral(" (*.*)");
    const QString filename = QFileDialog::getOpenFileName(this, tr("Load Amiibo"), {}, file_filter);
    if (filename.isEmpty()) {
        return;
    }
    LoadAmiibo(filename);
}

void Window::LoadAmiibo(const QString& filename) {
    Os::AmiiboMenu nfc(system);
    if (!nfc) [[unlikely]] {
        return;
    }
    if (!nfc->LoadAmiibo(filename.toStdString())) { // (done on the game's thread: no lock here, os_parts.h)
        QMessageBox::warning(this, tr("Error opening amiibo data file"),
                             tr("Unable to open amiibo file \"%1\" for reading.").arg(filename));
        return;
    }
    act_remove_amiibo->setEnabled(true);
}

void Window::OnRemoveAmiibo() {
    Os::AmiiboMenu nfc(system);
    if (!nfc) [[unlikely]] {
        return;
    }
    nfc->RemoveAmiibo(); // (done on the game's thread: no lock here, os_parts.h)
    act_remove_amiibo->setEnabled(false);
}

bool Window::ShowExceptionDialog(Core::System::ResultStatus result, const std::string& details) {
    QDialog dialog(this);
    dialog.setWindowTitle(result == Core::System::ResultStatus::ErrorCoreExceptionRaised ? tr("An exception occurred")
                                                                                         : tr("An invalid memory access occurred"));
    dialog.setMinimumSize(600, 500);

    auto* box = new QVBoxLayout(&dialog);
    auto* label = new QLabel(result == Core::System::ResultStatus::ErrorCoreExceptionRaised
                                 ? tr("An exception occurred while executing the emulated application.")
                                 : tr("An invalid memory access occurred while executing the emulated application."));
    box->addWidget(label);

    auto* text = new QPlainTextEdit();
    text->setPlainText(QString::fromStdString(details));
    text->setReadOnly(true);
    QFont mono(QStringLiteral("Monospace"));
    mono.setStyleHint(QFont::TypeWriter);
    mono.setPointSize(10);
    text->setFont(mono);
    text->setLineWrapMode(QPlainTextEdit::NoWrap);
    box->addWidget(text);

    auto* buttons = new QHBoxLayout();
    auto* ignore_button = new QPushButton(tr("Ignore for this Session"));
    QObject::connect(ignore_button, &QPushButton::clicked, []() { Core::SetIgnoreExceptionsForSession(true); });
    buttons->addWidget(ignore_button);
    buttons->addStretch();
    auto* continue_button = new QPushButton(tr("Continue"));
    QObject::connect(continue_button, &QPushButton::clicked, &dialog, &QDialog::reject);
    buttons->addWidget(continue_button);
    auto* stop_button = new QPushButton(tr("Stop Emulation"));
    QObject::connect(stop_button, &QPushButton::clicked, &dialog, &QDialog::accept);
    buttons->addWidget(stop_button);
    box->addLayout(buttons);

    return dialog.exec() == QDialog::Accepted;
}

void Window::OnCoreError(Core::System::ResultStatus result, std::string details) {
    // Handle exception dialogs separately
    if (result == Core::System::ResultStatus::ErrorCoreExceptionRaised) {
        if (ShowExceptionDialog(result, details)) {
            if (emu_thread) {
                ShutdownGame();
                return;
            }
        }
        if (emu_thread) {
            emu_thread->SetRunning(true);
        }
        return;
    }

    // The game file is not the one the program was made from (arm_recomp.cpp): nothing to continue with
    if (result == Core::System::ResultStatus::ErrorLoader_ErrorInvalidFormat) {
        QMessageBox::critical(this, tr("Wrong game file"),
                              details.empty() ? tr("This game file cannot be played by this program.")
                                              : QString::fromStdString(details));
        if (emu_thread) {
            ShutdownGame();
        }
        return;
    }

    QString title, message;
    QMessageBox::Icon error_severity_icon;
    if (result == Core::System::ResultStatus::ErrorSystemFiles) {
        const QString common_message =
            tr("%1 is missing.<br/>Continuing may result in crashes and bugs.");
        message = common_message.arg(details.empty() ? tr("A system archive") : QString::fromStdString(details));
        title = tr("System Archive Not Found");
        error_severity_icon = QMessageBox::Icon::Critical;
    } else if (result == Core::System::ResultStatus::ErrorSavestate ||
               result == Core::System::ResultStatus::ErrorSavestateBuildMismatch) {
        title = tr("Save/load Error");
        message = QString::fromStdString(details);
        error_severity_icon = QMessageBox::Icon::Warning;
    } else {
        title = tr("Fatal Error");
        message = tr("A fatal error occurred. Check the log for details.<br/>Continuing may result in crashes and bugs.");
        error_severity_icon = QMessageBox::Icon::Critical;
    }

    QMessageBox message_box;
    message_box.setWindowTitle(title);
    message_box.setText(message);
    message_box.setIcon(error_severity_icon);
    if (error_severity_icon == QMessageBox::Icon::Critical) {
        message_box.addButton(tr("Continue"), QMessageBox::RejectRole);
        QPushButton* abort_button = message_box.addButton(tr("Quit Application"), QMessageBox::AcceptRole);
        if (result != Core::System::ResultStatus::ShutdownRequested)
            message_box.exec();

        if (result == Core::System::ResultStatus::ShutdownRequested || message_box.clickedButton() == abort_button) {
            if (emu_thread) {
                ShutdownGame();
                return;
            }
        }
    } else {
        // This block should run when the error isn't too big of a deal
        // e.g. when a save state can't be saved or loaded
        message_box.addButton(tr("OK"), QMessageBox::RejectRole);
        message_box.exec();
    }

    // Only continue if the game is still running.
    if (emu_thread) {
        emu_thread->SetRunning(true);
    }
}

bool Window::ConfirmClose() {
    if (!emu_thread || !UISettings::values.confirm_before_closing) {
        return true;
    }
    const QMessageBox::StandardButton answer = QMessageBox::question(this, windowTitle(), tr("Would you like to exit now?"),
                                                                     QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    return answer != QMessageBox::No;
}

void Window::closeEvent(QCloseEvent* event) {
    if (!ConfirmClose()) {
        event->ignore();
        return;
    }

    if (!act_fullscreen->isChecked()) {
        UISettings::values.geometry = saveGeometry();
        UISettings::values.renderwindow_geometry = render_window->saveGeometry();
    }
    if (!secondary_window->isFullScreen()) {
        UISettings::values.secondarywindow_geometry = secondary_window->saveGeometry();
    }
    UISettings::values.fullscreen = act_fullscreen->isChecked();
    hotkey_registry.SaveHotkeys();

    // Shutdown session if the emu thread is active...
    if (emu_thread) {
        ShutdownGame();
    }

    // Save settings in case they were changed from outside the configuration menu.
    config.Save();

    render_window->close();
    secondary_window->close();
    menu_button_timer.stop(); // no input device of ours may outlive the input system
    menu_button.reset();
    Core::SetRecompChatAsk(nullptr); // the chat must not ask a closed window
    if (game_menu) {
        game_menu->ReleaseDevices();
    }
    AcnlInput::Shutdown();
    QWidget::closeEvent(event);
}

void Window::StoreRecentFile(const QString& filename) {
    UISettings::values.recent_files.prepend(filename);
    UISettings::values.recent_files.removeDuplicates();
    while (UISettings::values.recent_files.size() > kRecentFiles) {
        UISettings::values.recent_files.removeLast();
    }
}

void Window::UpdateWindowTitle() {
    setWindowTitle(launcher->GameTitle());
    render_window->setWindowTitle(launcher->GameTitle());
    secondary_window->setWindowTitle(launcher->GameTitle());
}

void Window::UpdateUITheme() {
    const QString icons_base_path = QStringLiteral(":/icons/");
    QString default_theme;
    if (!IsDarkMode()) {
        default_theme = QStringLiteral("default");
    } else {
        default_theme = QStringLiteral("default_with_light_icons");
    }
    const QString default_theme_path = icons_base_path + default_theme;

    const QString& current_theme = UISettings::values.theme;
    const bool is_default_theme = current_theme == QString::fromUtf8(UISettings::themes[0].second);
    QStringList theme_paths(default_theme_paths);

    if (is_default_theme || current_theme.isEmpty()) {
        const QString theme_uri(QStringLiteral(":default/style.qss"));
        QFile f(theme_uri);
        if (f.open(QFile::ReadOnly | QFile::Text)) {
            QTextStream ts(&f);
            qApp->setStyleSheet(ts.readAll());
            setStyleSheet(ts.readAll());
        } else {
            LOG_ERROR(Frontend, "Unable to open default stylesheet, falling back to empty stylesheet");
            qApp->setStyleSheet({});
            setStyleSheet({});
        }
        theme_paths.append(default_theme_path);
        QIcon::setThemeName(default_theme);
    } else {
        const QString theme_uri(QLatin1Char{':'} + current_theme + QStringLiteral("/style.qss"));
        QFile f(theme_uri);
        if (f.open(QFile::ReadOnly | QFile::Text)) {
            QTextStream ts(&f);
            qApp->setStyleSheet(ts.readAll());
            setStyleSheet(ts.readAll());
        } else {
            LOG_ERROR(Frontend, "Unable to set style, stylesheet file not found");
        }

        const QString current_theme_path = icons_base_path + current_theme;
        theme_paths.append({default_theme_path, current_theme_path});
        QIcon::setThemeName(current_theme);
    }

    QIcon::setThemeSearchPaths(theme_paths);
}

} // namespace ACNL
