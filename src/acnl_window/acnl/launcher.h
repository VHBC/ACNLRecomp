// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <memory>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QDateTimeEdit;
class QLabel;
class QListWidget;
class QPushButton;

namespace ACNL {

class ModManager;
class SaveLibrary;

/// The start screen in place of Azahar's game list: the game, Play, and the saves (import, switch, rename, copy,
/// export, delete), and the mods (the "mods" folder next to the program). Settings live in
/// <user>/acnl_launcher.ini.
class Launcher : public QWidget {
    Q_OBJECT

public:
    Launcher(const QString& user_dir, const QString& sdmc_dir, const QString& fallback_game, QWidget* parent);
    ~Launcher() override;

    QString GamePath() const {
        return game_path;
    }
    /// The game's own title (from the file), for the window title
    QString GameTitle() const;
    /// The game file Play starts, if none is chosen yet (one dropped onto ACNL.exe)
    void UseGameIfNone(const QString& file);
    QPixmap GameIcon() const;

    /// The game stopped: its save goes back into its slot.
    void GameStopped();

    /// Apply the saved launcher choice of screen layout (at each start of the game).
    void ApplyScreenLayout();
    /// The in-game menu chose a layout (Settings::LayoutOption): the Screen layout box shows and keeps it
    void SetScreenLayout(int layout);

    /// The settings window (graphics, sound, game and window, hotkeys, cameras), opened on one of its tabs.
    void OpenSettings(int first_tab = 0);

    /// the Debug mode switch was on when the game started
    bool DebugMode() const {
        return debug_started;
    }

signals:
    void PlayRequested(const QString& game_path);
    /// the settings window's Controls button: the main window shows the controls page
    void SettingsRequested();
    void QuitRequested();
    void GameInfoChanged();
    /// a setting in Settings::values changed (the game clock): save the config
    void SettingsChanged();

protected:
    void showEvent(QShowEvent* event) override;

private:
    void Refresh();
    void LoadClock();
    void StoreClock();
    bool DebugUsable(QString* why) const;
    void LoadDebug();
    void ApplyDebug();
    double DisplayHz() const;
    void LoadFps();
    void ApplyFps();
    void UpdateButtons();
    void LoadGameInfo();
    bool ChooseGame();
    QString SelectedId() const;
    void OnPlay();
    void OnLoad();
    void OnImport();
    void OnRename();
    void OnDuplicate();
    void OnExport();
    void OnDelete();
    void OnChats();
    void OnMods();
    /// The enabled mods go to the emulator (when there is a mods folder to manage) and the Mods button shows their count
    void ApplyMods();
    /// The mod's debug.bin as the game gets it
    QString DebugFile() const;

    std::unique_ptr<SaveLibrary> library;
    std::unique_ptr<ModManager> mods;
    QString settings_path;
    QString user_dir;
    QString game_path;
    QString game_title;
    QPixmap game_icon;

    QLabel* icon_label;
    QLabel* title_label;
    QLabel* playing_label;
    QLabel* game_label;
    QPushButton* play_button;
    QComboBox* clock_mode;
    QDateTimeEdit* clock_edit;
    QLabel* clock_hint;
    QCheckBox* debug_box;
    bool debug_started = false;
    QComboBox* fps_mode;
    QComboBox* motion_mode;
    QComboBox* screen_layout;
    QListWidget* save_list;
    QPushButton* load_button;
    QPushButton* rename_button;
    QPushButton* duplicate_button;
    QPushButton* export_button;
    QPushButton* delete_button;
    QPushButton* chats_button;
    QPushButton* mods_button;
};

} // namespace ACNL
