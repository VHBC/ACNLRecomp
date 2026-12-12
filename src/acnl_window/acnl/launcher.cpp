// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTimeEdit>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFormLayout>
#include <QSlider>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QCameraDevice>
#include <QInputDialog>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMediaDevices>
#include <QMessageBox>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QVBoxLayout>
#include "acnl_audio/output.h"
#include "acnl_window/acnl/chat_history.h"
#include "acnl_window/acnl/instance.h"
#include "acnl_window/acnl/launcher.h"
#include "acnl_window/acnl/mod_manager.h"
#include "acnl_window/acnl/save_library.h"
#include "acnl_window/acnl/window_settings.h"
#include "acnl_window/util/graphics_device_info.h"
#include "acnl_settings/settings.h"
#include "core/arm/recomp/os/os_paths.h"
#include "core/arm/recomp/recomp_events.h"
#include "acnl_video/gpu.h"

namespace ACNL {

namespace {

// a warm, paper-and-leaf look, scoped to the launcher so Azahar's own dialogs keep their theme
const char* STYLE = R"(
#AcnlLauncher { background: #f7f0dc; }
#AcnlLauncher QLabel { color: #4a3b26; }
#AcnlLauncher #Title { font-size: 26px; font-weight: 700; color: #3f6b2a; }
#AcnlLauncher #Subtitle { font-size: 13px; color: #8a7652; }
#AcnlLauncher #Playing { font-size: 14px; }
#AcnlLauncher #Small { font-size: 12px; color: #8a7652; }
#AcnlLauncher #Card { background: #fffaf0; border: 2px solid #e6d8b5; border-radius: 16px; }
#AcnlLauncher #CardTitle { font-size: 17px; font-weight: 700; color: #4a3b26; }
#AcnlLauncher QPushButton {
    background: #efe3c4; color: #4a3b26; border: none; border-radius: 12px; padding: 8px 14px; font-size: 13px; }
#AcnlLauncher QPushButton:hover { background: #e6d6ad; }
#AcnlLauncher QPushButton:disabled { color: #b9a988; background: #f1e9d4; }
#AcnlLauncher #Play {
    background: #5aa83c; color: white; font-size: 22px; font-weight: 700; border-radius: 22px; padding: 14px 40px; }
#AcnlLauncher #Play:hover { background: #4e9634; }
#AcnlLauncher #Link { background: transparent; color: #3f6b2a; padding: 2px 4px; text-decoration: underline; }
#AcnlLauncher #Options { background: #fffaf0; border: 2px solid #e6d8b5; border-radius: 14px; }
#AcnlLauncher QComboBox, #AcnlLauncher QDateTimeEdit {
    background: #fffdf6; color: #4a3b26; border: 1px solid #e0cfa6; border-radius: 8px; padding: 4px 8px; font-size: 13px; }
#AcnlLauncher QCheckBox { color: #4a3b26; font-size: 13px; }
#AcnlLauncher QLineEdit {
    background: #fffdf6; color: #4a3b26; border: 1px solid #e0cfa6; border-radius: 8px; padding: 4px 8px; font-size: 13px; }
#AcnlLauncher QSlider::groove:horizontal { height: 10px; background: #efe3c4; border-radius: 5px; }
#AcnlLauncher QSlider::sub-page:horizontal { background: #8fd65f; border-radius: 5px; }
#AcnlLauncher QSlider::handle:horizontal {
    background: #5aa83c; border: 3px solid #fbf4df; width: 20px; margin: -8px 0; border-radius: 13px; }
#AcnlLauncher QSlider::handle:horizontal:hover, #AcnlLauncher QSlider::handle:horizontal:focus { background: #f6c94a; }
#AcnlLauncher QTabWidget::pane { background: #fffaf0; border: 2px solid #e6d8b5; border-radius: 12px; top: -2px; }
#AcnlLauncher QTabBar::tab {
    background: #efe3c4; color: #4a3b26; padding: 7px 14px; margin-right: 4px; font-size: 13px;
    border-top-left-radius: 10px; border-top-right-radius: 10px; }
#AcnlLauncher QTabBar::tab:hover { background: #e6d6ad; }
#AcnlLauncher QTabBar::tab:selected { background: #fffaf0; font-weight: 700; border: 2px solid #e6d8b5; border-bottom: none; }
#AcnlLauncher QListWidget {
    background: transparent; border: none; font-size: 14px; color: #4a3b26; outline: none; }
#AcnlLauncher QListWidget::item { background: #f8eed6; border-radius: 10px; padding: 10px; margin: 3px 0; }
#AcnlLauncher QListWidget::item:selected { background: #d8ecc8; color: #2f4f1f; }
)";

constexpr char MOD_DIR[] = "/load/mods/0004000000198E00";   // the emulator's own mod folder (no mods folder to manage)
constexpr u64 PROGRAM_ID = 0x0004000000198E00;
constexpr char DEBUG_BIN[] = "romfs/Layout/Vins/vmenu.arc"; // (a file only the mod with the Debug tab has: its menu box)

/// "PC time + 3 days 2 h" and the like: the game clock's distance from the PC's
QString Shift(qint64 s) {
    if (s > -60 && s < 60) {
        return QStringLiteral("same as your PC");
    }
    const qint64 a = s < 0 ? -s : s;
    const qint64 days = a / 86400, hours = a % 86400 / 3600, minutes = a % 3600 / 60;
    QStringList parts;
    if (days) {
        parts << QStringLiteral("%1 day%2").arg(days).arg(days == 1 ? QString() : QStringLiteral("s"));
    }
    if (hours) {
        parts << QStringLiteral("%1 h").arg(hours);
    }
    if (minutes && !days) {
        parts << QStringLiteral("%1 min").arg(minutes);
    }
    return QStringLiteral("PC time %1 %2").arg(s < 0 ? QStringLiteral("-") : QStringLiteral("+"),
                                               parts.join(QLatin1Char(' ')));
}

QString When(const QDateTime& t) {
    if (!t.isValid()) {
        return QStringLiteral("never played here");
    }
    return QStringLiteral("played %1").arg(QLocale().toString(t, QLocale::ShortFormat));
}

} // namespace

Launcher::Launcher(const QString& user_dir, const QString& sdmc_dir, const QString& fallback_game, QWidget* parent)
    : QWidget(parent), library(std::make_unique<SaveLibrary>(user_dir, sdmc_dir)),
      mods(std::make_unique<ModManager>(QCoreApplication::applicationDirPath() + QStringLiteral("/mods"))),
      settings_path(user_dir + QStringLiteral("/acnl_launcher.ini")), user_dir(user_dir) {
    setObjectName(QStringLiteral("AcnlLauncher"));
    setAttribute(Qt::WA_StyledBackground, true);
    setStyleSheet(QString::fromUtf8(STYLE));

    game_path = QSettings(settings_path, QSettings::IniFormat).value(QStringLiteral("game")).toString();
    if (game_path.isEmpty() || !QFileInfo::exists(game_path)) {
        game_path = fallback_game;
    }

    // left: the game and Play
    icon_label = new QLabel;
    icon_label->setFixedSize(144, 144);
    icon_label->setAlignment(Qt::AlignCenter);
    title_label = new QLabel;
    title_label->setObjectName(QStringLiteral("Title"));
    title_label->setWordWrap(true);
    title_label->setAlignment(Qt::AlignCenter);
    auto* subtitle = new QLabel(QStringLiteral("Welcome amiibo  ·  recompiled for PC"));
    subtitle->setObjectName(QStringLiteral("Subtitle"));
    subtitle->setAlignment(Qt::AlignCenter);
    playing_label = new QLabel;
    playing_label->setObjectName(QStringLiteral("Playing"));
    playing_label->setAlignment(Qt::AlignCenter);
    playing_label->setWordWrap(true);
    play_button = new QPushButton(QStringLiteral("Play"));
    play_button->setObjectName(QStringLiteral("Play"));
    play_button->setCursor(Qt::PointingHandCursor);
    game_label = new QLabel;
    game_label->setObjectName(QStringLiteral("Small"));
    game_label->setAlignment(Qt::AlignCenter);
    game_label->setWordWrap(true);
    auto* change_game = new QPushButton(QStringLiteral("Change game file"));
    change_game->setObjectName(QStringLiteral("Link"));
    change_game->setCursor(Qt::PointingHandCursor);
    // options: the game clock (Azahar's System settings) and the mod's debug mode
    auto* options = new QWidget;
    options->setObjectName(QStringLiteral("Options"));
    options->setAttribute(Qt::WA_StyledBackground, true);
    auto* clock_title = new QLabel(QStringLiteral("<b>Game clock</b>"));
    clock_mode = new QComboBox;
    clock_mode->addItem(QStringLiteral("Runs with your PC's clock"));
    clock_mode->addItem(QStringLiteral("Starts at this time every launch"));
    clock_edit = new QDateTimeEdit;
    clock_edit->setCalendarPopup(true);
    clock_edit->setDisplayFormat(QStringLiteral("ddd d MMM yyyy  HH:mm"));
    clock_edit->setMinimumDateTime(QDateTime(QDate(2000, 1, 1), QTime(0, 0)));
    clock_edit->setMaximumDateTime(QDateTime(QDate(2099, 12, 31), QTime(23, 59)));
    clock_hint = new QLabel;
    clock_hint->setObjectName(QStringLiteral("Small"));
    auto* clock_now = new QPushButton(QStringLiteral("Use PC time"));
    clock_now->setObjectName(QStringLiteral("Link"));
    clock_now->setCursor(Qt::PointingHandCursor);
    debug_box = new QCheckBox(QStringLiteral("Debug mode (the mod's Debug tab)"));
    auto* fps_title = new QLabel(QStringLiteral("<b>Frame rate</b>"));
    fps_mode = new QComboBox;
    fps_mode->addItem(QString(), 0);                         // "Match the display": its text set in LoadFps
    for (int hz : {60, 75, 90, 120, 144}) {
        fps_mode->addItem(QStringLiteral("%1 fps").arg(hz), hz);
    }
    fps_mode->setToolTip(QStringLiteral(
        "Frames shown a second. The game itself keeps its own pace; the frames between are drawn in between.\n"
        "Higher than your display's refresh rate shows nothing more: with VSync on, the display's rate is used."));
    motion_mode = new QComboBox;
    motion_mode->addItem(QStringLiteral("Smooth (a frame or two behind)"), true);
    motion_mode->addItem(QStringLiteral("Predicted (no delay, can overshoot)"), false);
    motion_mode->setToolTip(QStringLiteral(
        "How the frames between the game's 30 steps a second are made.\n"
        "Smooth: between the last two steps, exact but 1/30 s behind.\n"
        "Predicted: carried on from the last step, no delay, but the camera springs back when you stop."));
    auto* fps_row = new QHBoxLayout;
    fps_row->addWidget(fps_title);
    fps_row->addWidget(fps_mode, 1);
    fps_row->addWidget(motion_mode, 1);
    screen_layout = new QComboBox;
    screen_layout->setObjectName(QStringLiteral("ScreenLayout"));
    const auto add_layout = [this](const QString& label, Settings::LayoutOption value) {
        screen_layout->addItem(label, static_cast<int>(value));
    };
    add_layout(QStringLiteral("Default (stacked)"), Settings::LayoutOption::Default);
    add_layout(QStringLiteral("Single screen"), Settings::LayoutOption::SingleScreen);
    add_layout(QStringLiteral("Large screen"), Settings::LayoutOption::LargeScreen);
    add_layout(QStringLiteral("Side by side"), Settings::LayoutOption::SideScreen);
    add_layout(QStringLiteral("Separate windows"), Settings::LayoutOption::SeparateWindows);
    add_layout(QStringLiteral("Hybrid"), Settings::LayoutOption::HybridScreen);
    add_layout(QStringLiteral("Custom (saved positions)"), Settings::LayoutOption::CustomLayout);
    screen_layout->setToolTip(QStringLiteral(
        "Used the next time you press Play. Default keeps both screens in one window.\n"
        "Custom uses the existing custom screen positions; this launcher does not edit them yet."));
    const int saved_layout = QSettings(settings_path, QSettings::IniFormat)
                                 .value(QStringLiteral("screen_layout"), 0).toInt();
    const int layout_index = screen_layout->findData(saved_layout);
    screen_layout->setCurrentIndex(layout_index < 0 ? 0 : layout_index);
    auto* screen_row = new QHBoxLayout;
    auto* screen_label = new QLabel(QStringLiteral("<b>Screen layout</b>"));
    screen_label->setBuddy(screen_layout);
    screen_row->addWidget(screen_label);
    screen_row->addWidget(screen_layout, 1);
    auto* clock_row = new QHBoxLayout;
    clock_row->addWidget(clock_mode, 1);
    clock_row->addWidget(clock_edit, 1);
    auto* hint_row = new QHBoxLayout;
    hint_row->addWidget(clock_hint, 1);
    hint_row->addWidget(clock_now);
    auto* options_layout = new QVBoxLayout(options);
    options_layout->setContentsMargins(16, 12, 16, 12);
    options_layout->addWidget(clock_title);
    options_layout->addLayout(clock_row);
    options_layout->addLayout(hint_row);
    options_layout->addSpacing(6);
    options_layout->addSpacing(6);
    options_layout->addLayout(fps_row);
    options_layout->addSpacing(6);
    options_layout->addLayout(screen_row);
    options_layout->addSpacing(6);
    options_layout->addWidget(debug_box);

    auto* settings = new QPushButton(QStringLiteral("Settings"));
    mods_button = new QPushButton(QStringLiteral("Mods"));
    mods_button->setToolTip(QStringLiteral("The mods in the game's mods folder: which are on, and their order"));
    auto* quit = new QPushButton(QStringLiteral("Quit"));

    auto* left = new QVBoxLayout;
    left->addStretch(2);
    left->addWidget(icon_label, 0, Qt::AlignHCenter);
    left->addSpacing(8);
    left->addWidget(title_label);
    left->addWidget(subtitle);
    left->addSpacing(28);
    left->addWidget(playing_label);
    left->addSpacing(10);
    left->addWidget(play_button, 0, Qt::AlignHCenter);
    left->addStretch(2);
    left->addWidget(options);
    left->addStretch(1);
    left->addWidget(game_label);
    left->addWidget(change_game, 0, Qt::AlignHCenter);
    auto* bottom = new QHBoxLayout;
    bottom->addStretch();
    bottom->addWidget(settings);
    bottom->addWidget(mods_button);
    bottom->addWidget(quit);
    bottom->addStretch();
    left->addSpacing(10);
    left->addLayout(bottom);

    // right: the saves
    auto* card = new QWidget;
    card->setObjectName(QStringLiteral("Card"));
    card->setAttribute(Qt::WA_StyledBackground, true);
    auto* card_title = new QLabel(QStringLiteral("Saves"));
    card_title->setObjectName(QStringLiteral("CardTitle"));
    auto* card_hint = new QLabel(QStringLiteral("Pick the town to play. Each save keeps its own mod data."));
    card_hint->setObjectName(QStringLiteral("Small"));
    card_hint->setWordWrap(true);
    save_list = new QListWidget;
    save_list->setSelectionMode(QAbstractItemView::SingleSelection);
    load_button = new QPushButton(QStringLiteral("Use this save"));
    auto* import_button = new QPushButton(QStringLiteral("Import…"));
    rename_button = new QPushButton(QStringLiteral("Rename"));
    duplicate_button = new QPushButton(QStringLiteral("Copy"));
    export_button = new QPushButton(QStringLiteral("Export…"));
    delete_button = new QPushButton(QStringLiteral("Delete"));
    chats_button = new QPushButton(QStringLiteral("Chats…"));
    chats_button->setToolTip(QStringLiteral("The villagers' chats in this town: read them, or make a villager forget"));
    auto* row1 = new QHBoxLayout;
    row1->addWidget(load_button, 2);
    row1->addWidget(import_button, 1);
    auto* row2 = new QHBoxLayout;
    row2->addWidget(rename_button);
    row2->addWidget(duplicate_button);
    row2->addWidget(export_button);
    row2->addWidget(delete_button);
    row2->addWidget(chats_button);
    auto* card_layout = new QVBoxLayout(card);
    card_layout->setContentsMargins(20, 18, 20, 18);
    card_layout->addWidget(card_title);
    card_layout->addWidget(card_hint);
    card_layout->addSpacing(6);
    card_layout->addWidget(save_list, 1);
    card_layout->addLayout(row1);
    card_layout->addLayout(row2);

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(36, 28, 36, 28);
    layout->setSpacing(36);
    layout->addLayout(left, 5);
    layout->addWidget(card, 6);

    connect(play_button, &QPushButton::clicked, this, &Launcher::OnPlay);
    connect(clock_mode, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { StoreClock(); });
    connect(clock_edit, &QDateTimeEdit::dateTimeChanged, this, [this] { StoreClock(); });
    connect(clock_now, &QPushButton::clicked, this, [this] {
        {
            const QSignalBlocker b1(clock_mode), b2(clock_edit);
            clock_mode->setCurrentIndex(0);
            clock_edit->setDateTime(QDateTime::currentDateTime());
        }
        StoreClock();
    });
    connect(fps_mode, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        QSettings(settings_path, QSettings::IniFormat).setValue(QStringLiteral("frame_rate"), fps_mode->currentData());
    });
    connect(motion_mode, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        QSettings(settings_path, QSettings::IniFormat).setValue(QStringLiteral("smooth"), motion_mode->currentData());
    });
    connect(debug_box, &QCheckBox::toggled, this, [this](bool on) {
        QSettings(settings_path, QSettings::IniFormat).setValue(QStringLiteral("debug_mode"), on);
    });
    connect(screen_layout, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        QSettings(settings_path, QSettings::IniFormat)
            .setValue(QStringLiteral("screen_layout"), screen_layout->currentData());
    });
    connect(settings, &QPushButton::clicked, this, [this] { OpenSettings(); });
    connect(mods_button, &QPushButton::clicked, this, &Launcher::OnMods);
    connect(quit, &QPushButton::clicked, this, &Launcher::QuitRequested);
    connect(change_game, &QPushButton::clicked, this, [this] { ChooseGame(); });
    connect(load_button, &QPushButton::clicked, this, &Launcher::OnLoad);
    connect(import_button, &QPushButton::clicked, this, &Launcher::OnImport);
    connect(rename_button, &QPushButton::clicked, this, &Launcher::OnRename);
    connect(duplicate_button, &QPushButton::clicked, this, &Launcher::OnDuplicate);
    connect(export_button, &QPushButton::clicked, this, &Launcher::OnExport);
    connect(delete_button, &QPushButton::clicked, this, &Launcher::OnDelete);
    connect(chats_button, &QPushButton::clicked, this, &Launcher::OnChats);
    connect(save_list, &QListWidget::itemSelectionChanged, this, &Launcher::UpdateButtons);
    connect(save_list, &QListWidget::itemDoubleClicked, this, [this] { OnLoad(); });

    LoadGameInfo();
    Refresh();
    {   // a game started without Play (from the command line) uses the active save too
        QString save_dir, metadata, extdata;
        if (library->ActivePaths(&save_dir, &metadata, &extdata)) {
            Os::Paths::SetSave(save_dir.toStdString(), metadata.toStdString(), extdata.toStdString());
        }
    }
    ApplyMods(); // (a game started without Play gets the mods too)
    LoadClock();
    LoadDebug();
    LoadFps();
}

/// The mods: the ones that are on, in their order, are what the emulator loads in place of its own mod folder.
void Launcher::ApplyMods() {
    mods->Reload();
    mods_button->setVisible(mods->Available());
    if (!mods->Available()) {
        return;
    }
    Os::Paths::SetMods(PROGRAM_ID, mods->ActiveDirs());
    const int on = mods->EnabledCount();
    mods_button->setText(on ? QStringLiteral("Mods (%1)").arg(on) : QStringLiteral("Mods"));
}

void Launcher::OnMods() {
    ModManagerDialog(*mods, QString::fromUtf8(STYLE), this).exec();
    ApplyMods();
    LoadDebug();
}

QString Launcher::DebugFile() const {
    return mods->Available() ? mods->Find(QLatin1String(DEBUG_BIN))
                             : user_dir + QLatin1String(MOD_DIR) + QLatin1Char('/') + QLatin1String(DEBUG_BIN);
}

void Launcher::ApplyScreenLayout() {
    Settings::values.layout_option =
        static_cast<Settings::LayoutOption>(screen_layout->currentData().toInt());
}

void Launcher::SetScreenLayout(int layout) {
    const int i = screen_layout->findData(layout);
    if (i >= 0) {
        screen_layout->setCurrentIndex(i); // (its own handler saves it for the next Play)
    }
}

double Launcher::DisplayHz() const {
    const QScreen* s = screen();
    return s ? s->refreshRate() : 60.0;
}

void Launcher::LoadFps() {
    const QSignalBlocker b(fps_mode);
    fps_mode->setItemText(0, QStringLiteral("Match the display (%1 fps)").arg(qRound(DisplayHz())));
    const int want = QSettings(settings_path, QSettings::IniFormat).value(QStringLiteral("frame_rate"), 0).toInt();
    const int i = fps_mode->findData(want);
    fps_mode->setCurrentIndex(i < 0 ? 0 : i);
    const QSignalBlocker b2(motion_mode);
    const bool smooth = QSettings(settings_path, QSettings::IniFormat).value(QStringLiteral("smooth"), true).toBool();
    motion_mode->setCurrentIndex(smooth ? 0 : 1);
}

/// The emulated screens' refresh rate for this start: about 60 is the 3DS's own (59.83 Hz, the game exactly as it is).
void Launcher::ApplyFps() {
    const int chosen = fps_mode->currentData().toInt();
    double hz = chosen ? chosen : DisplayHz();
    // With VSync on, a frame rate above the display's cannot be shown: the display takes a frame per refresh, the
    // game waits for it, and everything (the music too) ran slow by display / chosen (120 fps on a 60 Hz screen:
    // half speed, on Vulkan). The display's rate is used then.
    if (const double shown = DisplayHz(); Settings::values.use_vsync.GetValue() && shown > 0 && hz > shown + 2.0) {
        hz = shown;
    }
    AcnlVideo::SetRefreshRate(hz > 0 && (hz < 58.0 || hz > 62.0) ? hz : 0.0);
    Core::RecompSetInterpolate(motion_mode->currentData().toBool());
    AcnlVideo::SetAntiAliasing(QSettings(settings_path, QSettings::IniFormat).value(QStringLiteral("fxaa"), false).toBool());
    Core::RecompSetTextSpeed( // the in-game menu's Game tab sets it
        QSettings(settings_path, QSettings::IniFormat).value(QStringLiteral("text_speed"), 100).toInt());
    for (int k = 0; k < 5; k++) { // volume by kind of sound (the in-game menu sets them)
        Core::RecompSetSoundVolume(
            k, QSettings(settings_path, QSettings::IniFormat).value(QStringLiteral("sound_%1").arg(k), 100).toInt());
    }
    // the villager chat (Settings, Villager chat tab): the whole feature, and its extras (the model is read by the
    // chat itself: chat_model)
    const QSettings ini(settings_path, QSettings::IniFormat);
    Core::RecompChatSetup(ini.value(QStringLiteral("chat_on"), true).toBool(), std::string());
    Core::RecompChatOptions(ini.value(QStringLiteral("chat_letters"), true).toBool(),
                            ini.value(QStringLiteral("chat_callbacks"), true).toBool());
}

Launcher::~Launcher() = default;

QString Launcher::GameTitle() const {
    return game_title;
}

QPixmap Launcher::GameIcon() const {
    return game_icon;
}

void Launcher::LoadGameInfo() {
    // our own title and icon (dist/acnl/acnl_icon.svg); the file's are "ACNL - Welcome amiibo" and a 48 px one
    game_title = QStringLiteral("Animal Crossing: New Leaf");
    game_icon = QPixmap(QStringLiteral(":/icons/default/256x256/acnl.png"));
    title_label->setText(game_title);
    icon_label->setPixmap(game_icon.scaled(144, 144, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    game_label->setText(game_path.isEmpty()
                            ? QStringLiteral("No game file chosen yet")
                            : QStringLiteral("Game file: %1").arg(QFileInfo(game_path).fileName()));
    emit GameInfoChanged();
}

bool Launcher::ChooseGame() {
    const QString file = QFileDialog::getOpenFileName(
        this, QStringLiteral("Choose the game file"), QFileInfo(game_path).absolutePath(),
        QStringLiteral("3DS games (*.3ds *.cci *.cxi *.cia *.app);;All files (*)"));
    if (file.isEmpty()) {
        return false;
    }
    game_path = file;
    QSettings(settings_path, QSettings::IniFormat).setValue(QStringLiteral("game"), game_path);
    LoadGameInfo();
    return true;
}

void Launcher::UseGameIfNone(const QString& file) {
    if ((!game_path.isEmpty() && QFileInfo::exists(game_path)) || file.isEmpty() || !QFileInfo::exists(file)) {
        return;
    }
    game_path = file;
    QSettings(settings_path, QSettings::IniFormat).setValue(QStringLiteral("game"), game_path);
    LoadGameInfo();
}

QString Launcher::SelectedId() const {
    const auto items = save_list->selectedItems();
    return items.isEmpty() ? QString() : items.first()->data(Qt::UserRole).toString();
}

void Launcher::Refresh() {
    const QString keep = SelectedId();
    const QSignalBlocker block(save_list);
    save_list->clear();
    for (const SaveSlot& s : library->Slots()) {
        const bool in_use = s.id == library->ActiveId();
        auto* item = new QListWidgetItem(QStringLiteral("%1%2\n%3")
                                             .arg(s.name, in_use ? QStringLiteral("   ●  in use") : QString(),
                                                  When(s.last_played)));
        item->setData(Qt::UserRole, s.id);
        QFont f = item->font();
        f.setBold(in_use);
        item->setFont(f);
        save_list->addItem(item);
        if (s.id == (keep.isEmpty() ? library->ActiveId() : keep)) {
            item->setSelected(true);
        }
    }
    UpdateButtons();

    const SaveSlot* active = library->Find(library->ActiveId());
    playing_label->setText(active ? QStringLiteral("Save: <b>%1</b>").arg(active->name.toHtmlEscaped())
                                  : QStringLiteral("No save yet: the game starts a new town"));
}

void Launcher::UpdateButtons() {
    const QString sel = SelectedId();
    const bool any = !sel.isEmpty();
    load_button->setEnabled(any && sel != library->ActiveId());
    rename_button->setEnabled(any);
    duplicate_button->setEnabled(any);
    export_button->setEnabled(any);
    delete_button->setEnabled(any && sel != library->ActiveId());
    chats_button->setEnabled(any);
}

/// The settings people change, in the launcher's look; the rest of Azahar's (controls) behind a button.
void Launcher::OpenSettings(int first_tab) {
    QDialog d(this);
    d.setWindowTitle(QStringLiteral("Settings"));
    d.setObjectName(QStringLiteral("AcnlLauncher"));
    d.setAttribute(Qt::WA_StyledBackground, true);
    d.setStyleSheet(QString::fromUtf8(STYLE));
    d.setMinimumWidth(520);

    const auto page = [](QFormLayout** form) {
        auto* w = new QWidget;
        *form = new QFormLayout(w);
        (*form)->setContentsMargins(16, 14, 16, 14);
        (*form)->setVerticalSpacing(9);
        return w;
    };
    const auto small = [](const QString& text) {
        auto* l = new QLabel(text);
        l->setObjectName(QStringLiteral("Small"));
        l->setWordWrap(true);
        return l;
    };

    // ---- Graphics ----
    auto* api = new QComboBox;
    api->addItem(QStringLiteral("Vulkan"), static_cast<int>(Settings::GraphicsAPI::Vulkan));
    api->addItem(QStringLiteral("OpenGL"), static_cast<int>(Settings::GraphicsAPI::OpenGL));
    api->setCurrentIndex(std::max(0, api->findData(static_cast<int>(Settings::values.graphics_api.GetValue()))));
    auto* card = new QComboBox; // which graphics card Vulkan draws on
#ifdef ENABLE_VULKAN
    {
        const std::vector<QString> cards = GetVulkanPhysicalDevices();
        for (std::size_t i = 0; i < cards.size(); i++) {
            card->addItem(cards[i], static_cast<int>(i));
        }
    }
#endif
    if (card->count() == 0) {
        card->addItem(QStringLiteral("The default one"), static_cast<int>(Settings::values.physical_device.GetValue()));
    }
    card->setCurrentIndex(std::max(0, card->findData(static_cast<int>(Settings::values.physical_device.GetValue()))));
    const auto card_usable = [api, card] {
        card->setEnabled(api->currentData().toInt() == static_cast<int>(Settings::GraphicsAPI::Vulkan) && card->count() > 1);
    };
    card_usable();
    connect(api, &QComboBox::currentIndexChanged, &d, card_usable);
    auto* res = new QComboBox;
    for (int n = 1; n <= 10; n++) {
        res->addItem(QStringLiteral("%1x  (%2 x %3)").arg(n).arg(400 * n).arg(240 * n), n);
    }
    res->setCurrentIndex(std::max(0, res->findData(static_cast<int>(Settings::values.resolution_factor.GetValue()))));
    auto* filter = new QComboBox;
    const std::pair<const char*, Settings::TextureFilter> filters[] = {
        {"None", Settings::TextureFilter::NoFilter},   {"Anime4K", Settings::TextureFilter::Anime4K},
        {"Bicubic", Settings::TextureFilter::Bicubic}, {"ScaleForce", Settings::TextureFilter::ScaleForce},
        {"xBRZ", Settings::TextureFilter::xBRZ},       {"MMPX", Settings::TextureFilter::MMPX}};
    for (const auto& [name, f] : filters) {
        filter->addItem(QString::fromLatin1(name), static_cast<int>(f));
    }
    filter->setCurrentIndex(std::max(0, filter->findData(static_cast<int>(Settings::values.texture_filter.GetValue()))));
    auto* vsync = new QCheckBox(QStringLiteral("VSync (no tearing)"));
    vsync->setChecked(Settings::values.use_vsync.GetValue());
    auto* async = new QCheckBox(QStringLiteral("Compile shaders in the background (less stutter)"));
    async->setChecked(Settings::values.async_shader_compilation.GetValue());
    auto* disk_cache = new QCheckBox(QStringLiteral("Keep every shader and build them all while the game loads"));
    disk_cache->setToolTip(QStringLiteral(
        "Shaders the game has used are saved and built before play starts, so they are never built mid-game again.\n"
        "Only shaders never seen before are built while playing (once). Off: everything is built while playing."));
    disk_cache->setChecked(Settings::values.use_disk_shader_cache.GetValue());
    auto* fxaa = new QCheckBox(QStringLiteral("Anti-aliasing (FXAA: smoother edges)"));
    fxaa->setChecked(QSettings(settings_path, QSettings::IniFormat).value(QStringLiteral("fxaa"), false).toBool());
    {   // (only the Vulkan renderer has it: on OpenGL the box did nothing)
        const auto fxaa_for_api = [api, fxaa] {
            const bool vulkan = api->currentData().toInt() == static_cast<int>(Settings::GraphicsAPI::Vulkan);
            fxaa->setEnabled(vulkan);
            fxaa->setToolTip(vulkan ? QString() : QStringLiteral("Only with the Vulkan renderer."));
        };
        fxaa_for_api();
        connect(api, &QComboBox::currentIndexChanged, fxaa, fxaa_for_api);
    }

    QFormLayout* graphics_form = nullptr;
    QWidget* graphics_page = page(&graphics_form);
    graphics_form->addRow(QStringLiteral("Renderer"), api);
    graphics_form->addRow(QStringLiteral("Graphics card"), card);
    graphics_form->addRow(QStringLiteral("Resolution"), res);
    graphics_form->addRow(QStringLiteral("Texture filter"), filter);
    graphics_form->addRow(QString(), vsync);
    graphics_form->addRow(QString(), async);
    graphics_form->addRow(QString(), disk_cache);
    graphics_form->addRow(QString(), fxaa);

    // ---- Sound ----
    // The in-game menu's own sliders: the volume, and each kind of sound by itself
    QFormLayout* sound_form = nullptr;
    QWidget* sound_page = page(&sound_form);
    const auto slider_row = [&d, sound_form](const QString& name, int value) {
        auto* slider = new QSlider(Qt::Horizontal);
        slider->setRange(0, 100);
        slider->setValue(value);
        slider->setMinimumHeight(28);
        auto* label = new QLabel(QStringLiteral("%1%").arg(value));
        label->setMinimumWidth(44);
        connect(slider, &QSlider::valueChanged, &d, [label](int v) { label->setText(QStringLiteral("%1%").arg(v)); });
        auto* row = new QHBoxLayout;
        row->addWidget(slider, 1);
        row->addWidget(label);
        sound_form->addRow(name, row);
        return slider;
    };
    QSlider* const volume = slider_row(QStringLiteral("Volume"), qRound(Settings::values.volume.GetValue() * 100.0f));
    static const char* const kSoundKinds[5] = {"Music", "Voices", "Effects", "Ambience", "Menus"};
    QSlider* kind_sliders[5];
    for (int k = 0; k < 5; k++) {
        // (from where the in-game menu keeps them: the game is only told them when it starts)
        kind_sliders[k] = slider_row(
            QString::fromLatin1(kSoundKinds[k]),
            QSettings(settings_path, QSettings::IniFormat).value(QStringLiteral("sound_%1").arg(k), 100).toInt());
    }
    auto* output = new QComboBox; // where the sound plays
    output->addItem(QStringLiteral("The PC's default"), QString::fromUtf8(AcnlAudio::auto_device_name));
    for (const std::string& device : AcnlAudio::ListOutputDevices()) {
        output->addItem(QString::fromStdString(device), QString::fromStdString(device));
    }
    {
        const QString now = QString::fromStdString(Settings::values.output_device.GetValue());
        if (output->findData(now) < 0) { // (a device that is not plugged in now: kept as it is)
            output->addItem(now, now);
        }
        output->setCurrentIndex(output->findData(now));
    }

    sound_form->addRow(QStringLiteral("Plays on"), output);
    sound_form->addRow(QString(), small(QStringLiteral("The same sliders as the in-game menu's Sound page.")));

    // ---- Game and window ----
    auto* speed = new QComboBox;
    for (int pct : {50, 75, 100, 125, 150, 200}) {
        speed->addItem(QStringLiteral("%1%").arg(pct), pct);
    }
    speed->addItem(QStringLiteral("Unlimited"), 0);
    const int limit = static_cast<int>(Settings::values.frame_limit.GetValue());
    if (speed->findData(limit) < 0) {
        speed->addItem(QStringLiteral("%1%").arg(limit), limit);
    }
    speed->setCurrentIndex(speed->findData(limit));
    auto* fullscreen = new QCheckBox(QStringLiteral("Start the game in fullscreen"));
    fullscreen->setChecked(UISettings::values.fullscreen.GetValue());
    auto* confirm = new QCheckBox(QStringLiteral("Ask before closing while a game is running"));
    confirm->setChecked(UISettings::values.confirm_before_closing.GetValue());
    auto* pause_back = new QCheckBox(QStringLiteral("Pause the game while another program is in front"));
    pause_back->setChecked(UISettings::values.pause_when_in_background.GetValue());
    auto* mute_back = new QCheckBox(QStringLiteral("Mute the game while another program is in front"));
    mute_back->setChecked(UISettings::values.mute_when_in_background.GetValue());
    auto* hide_mouse = new QCheckBox(QStringLiteral("Hide the mouse pointer when it rests on the game"));
    hide_mouse->setChecked(UISettings::values.hide_mouse.GetValue());
    auto* shots = new QLineEdit(QString::fromStdString(UISettings::values.screenshot_path.GetValue()));
    shots->setPlaceholderText(QStringLiteral("The program's own folder (screenshots)"));
    auto* shots_pick = new QPushButton(QStringLiteral("Choose…"));
    connect(shots_pick, &QPushButton::clicked, &d, [&d, shots] {
        const QString dir = QFileDialog::getExistingDirectory(&d, QStringLiteral("Where screenshots go"), shots->text());
        if (!dir.isEmpty()) {
            shots->setText(dir);
        }
    });
    auto* shots_row = new QHBoxLayout;
    shots_row->addWidget(shots, 1);
    shots_row->addWidget(shots_pick);

    QFormLayout* window_form = nullptr;
    QWidget* window_page = page(&window_form);
    window_form->addRow(QStringLiteral("Speed limit"), speed);
    window_form->addRow(QString(), fullscreen);
    window_form->addRow(QString(), confirm);
    window_form->addRow(QString(), pause_back);
    window_form->addRow(QString(), mute_back);
    window_form->addRow(QString(), hide_mouse);
    window_form->addRow(QStringLiteral("Screenshots"), shots_row);

    // ---- Hotkeys (keyboard; the controller's menu and turbo buttons are under Controls) ----
    static const std::pair<const char*, const char*> kHotkeys[] = {
        {"Fullscreen", "Fullscreen on / off"},
        {"Capture Screenshot", "Take a screenshot"},
        {"Continue/Pause Emulation", "Pause / continue"},
        {"Toggle Turbo Mode", "Turbo on / off"},
        {"Increase Speed Limit", "Speed limit up"},
        {"Decrease Speed Limit", "Speed limit down"},
        {"Audio Mute/Unmute", "Mute / unmute"},
        {"Audio Volume Up", "Volume up"},
        {"Audio Volume Down", "Volume down"},
        {"Swap Screens", "Swap the two screens"},
        {"Rotate Screens Upright", "Turn the screens upright"},
        {"Load Amiibo", "Hold an amiibo to the reader"},
        {"Remove Amiibo", "Take the amiibo away"},
        {"Restart Emulation", "Restart the game"},
        {"Stop Emulation", "Back to the launcher"},
        {"Exit Game", "Quit"},
    };
    const QString hotkey_group = QStringLiteral("Main Window");
    const auto hotkey_now = [&hotkey_group](const QString& name) {
        for (const auto& s : UISettings::values.shortcuts) {
            if (s.group == hotkey_group && s.name == name) {
                return QKeySequence::fromString(s.shortcut.keyseq, QKeySequence::NativeText);
            }
        }
        return QKeySequence();
    };
    QFormLayout* hotkey_form = nullptr;
    QWidget* hotkey_page = page(&hotkey_form);
    hotkey_form->setVerticalSpacing(5);
    std::vector<std::pair<QString, QKeySequenceEdit*>> hotkey_edits;
    for (const auto& [name, label] : kHotkeys) {
        auto* edit = new QKeySequenceEdit(hotkey_now(QString::fromLatin1(name)));
        edit->setClearButtonEnabled(true);
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
        edit->setMaximumSequenceLength(1);
#endif
        hotkey_form->addRow(QString::fromLatin1(label), edit);
        hotkey_edits.emplace_back(QString::fromLatin1(name), edit);
    }
    hotkey_form->addRow(QString(), small(QStringLiteral(
                                       "Click a box and press the keys. The in-game menu opens with F1 or Esc; the "
                                       "controller's buttons for the menu and turbo are under Controls.")));

    // ---- Cameras ----
    const QList<QCameraDevice> webcams = QMediaDevices::videoInputs();
    struct CameraRow {
        QComboBox* source;
        QComboBox* webcam;
    };
    const auto camera_row = [&](int index) {
        CameraRow row{new QComboBox, new QComboBox};
        row.source->addItem(QStringLiteral("The viewfinder window, or a picture"), QStringLiteral("image"));
        row.source->addItem(QStringLiteral("A webcam"), QStringLiteral("qt"));
        row.source->addItem(QStringLiteral("Nothing (black)"), QStringLiteral("blank"));
        const QString name = QString::fromStdString(Settings::values.camera_name[index]);
        row.source->setCurrentIndex(std::max(0, row.source->findData(name)));
        row.webcam->addItem(QStringLiteral("The PC's default webcam"), QString());
        for (const QCameraDevice& cam : webcams) {
            row.webcam->addItem(cam.description(), cam.description());
        }
        if (name == QStringLiteral("qt")) {
            const QString config = QString::fromStdString(Settings::values.camera_config[index]);
            if (row.webcam->findData(config) < 0) {
                row.webcam->addItem(config, config);
            }
            row.webcam->setCurrentIndex(row.webcam->findData(config));
        }
        QComboBox* source = row.source;
        QComboBox* webcam = row.webcam;
        const auto usable = [source, webcam] { webcam->setEnabled(source->currentData().toString() == QStringLiteral("qt")); };
        usable();
        connect(source, &QComboBox::currentIndexChanged, &d, usable);
        return row;
    };
    const CameraRow outer = camera_row(0), inner = camera_row(1);
    QFormLayout* camera_form = nullptr;
    QWidget* camera_page = page(&camera_form);
    camera_form->addRow(QStringLiteral("<b>Outer cameras</b>"), small(QStringLiteral("What the QR code reader looks through.")));
    camera_form->addRow(QStringLiteral("Shows"), outer.source);
    camera_form->addRow(QStringLiteral("Webcam"), outer.webcam);
    camera_form->addRow(QStringLiteral("<b>Inner camera</b>"), small(QStringLiteral("The one that faces the player.")));
    camera_form->addRow(QStringLiteral("Shows"), inner.source);
    camera_form->addRow(QStringLiteral("Webcam"), inner.webcam);

    // ---- Villager chat (the user's request, 2026-12-11) ----
    const QSettings chat_ini(settings_path, QSettings::IniFormat);
    auto* chat_on = new QCheckBox(QStringLiteral("Talk with villagers through Claude"));
    chat_on->setToolTip(QStringLiteral(
        "Hold R and press A on a villager to chat. Also: villagers who come over to chat, their letters, gifts and gossip.\n"
        "Off: holding R is a normal talk, and none of the chat's visits, letters or gossip happen."));
    chat_on->setChecked(chat_ini.value(QStringLiteral("chat_on"), true).toBool());
    auto* chat_model = new QComboBox;
    chat_model->addItem(QStringLiteral("Claude Opus 5.5 (the best answers)"), QStringLiteral("claude-opus-5-5"));
    chat_model->addItem(QStringLiteral("Claude Sonnet 5.5 (faster)"), QStringLiteral("claude-sonnet-5-5"));
    chat_model->addItem(QStringLiteral("Claude Haiku 5.5 (fastest)"), QStringLiteral("claude-haiku-5-5"));
    {
        const QString now = chat_ini.value(QStringLiteral("chat_model"), QStringLiteral("claude-opus-5-5")).toString();
        if (chat_model->findData(now) < 0) { // (one set by hand: kept)
            chat_model->addItem(now, now);
        }
        chat_model->setCurrentIndex(chat_model->findData(now));
    }
    auto* chat_letters = new QCheckBox(QStringLiteral("Villagers answer your letters"));
    chat_letters->setToolTip(QStringLiteral(
        "A letter you send a villager at the post office gets a reply written by Claude, about what you wrote."));
    chat_letters->setChecked(chat_ini.value(QStringLiteral("chat_letters"), true).toBool());
    auto* chat_callbacks = new QCheckBox(QStringLiteral("Villagers bring up your chats in normal talks"));
    chat_callbacks->setToolTip(QStringLiteral(
        "Now and then a normal talk starts with a line about something from your last chat with that villager."));
    chat_callbacks->setChecked(chat_ini.value(QStringLiteral("chat_callbacks"), true).toBool());
    {
        const auto chat_usable = [chat_on, chat_model, chat_letters, chat_callbacks] {
            for (QWidget* w : {static_cast<QWidget*>(chat_model), static_cast<QWidget*>(chat_letters),
                               static_cast<QWidget*>(chat_callbacks)}) {
                w->setEnabled(chat_on->isChecked());
            }
        };
        chat_usable();
        connect(chat_on, &QCheckBox::toggled, &d, chat_usable);
    }
    QFormLayout* chat_form = nullptr;
    QWidget* chat_page = page(&chat_form);
    chat_form->addRow(QString(), chat_on);
    chat_form->addRow(QStringLiteral("Model"), chat_model);
    chat_form->addRow(QString(), chat_letters);
    chat_form->addRow(QString(), chat_callbacks);
    chat_form->addRow(QString(), small(QStringLiteral(
                                     "Uses Claude Code (claude.exe) on your Claude subscription. A faster model answers "
                                     "sooner; the villagers' notes are always kept by Haiku.")));

    auto* tabs = new QTabWidget;
    tabs->addTab(graphics_page, QStringLiteral("Graphics"));
    tabs->addTab(sound_page, QStringLiteral("Sound"));
    tabs->addTab(window_page, QStringLiteral("Game and window"));
    tabs->addTab(hotkey_page, QStringLiteral("Hotkeys"));
    tabs->addTab(camera_page, QStringLiteral("Cameras"));
    tabs->addTab(chat_page, QStringLiteral("Villager chat"));
    tabs->setCurrentIndex(std::clamp(first_tab, 0, tabs->count() - 1));

    auto* controls = new QPushButton(QStringLiteral("Controls…"));
    controls->setToolTip(QStringLiteral("Buttons, sticks, the menu button and turbo"));
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    auto* bottom = new QHBoxLayout;
    bottom->addWidget(controls);
    bottom->addStretch();
    bottom->addWidget(buttons);
    auto* layout = new QVBoxLayout(&d);
    layout->setContentsMargins(24, 20, 24, 20);
    auto* hint = new QLabel(QStringLiteral("Graphics, sound device, camera and villager chat changes apply the next time you press Play."));
    hint->setObjectName(QStringLiteral("Small"));
    layout->addWidget(tabs);
    layout->addSpacing(8);
    layout->addWidget(hint);
    layout->addLayout(bottom);
    connect(buttons, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    bool open_controls = false;
    connect(controls, &QPushButton::clicked, &d, [&] {
        open_controls = true;
        d.reject();
    });
    if (d.exec() == QDialog::Accepted) {
        Settings::values.graphics_api = static_cast<Settings::GraphicsAPI>(api->currentData().toInt());
        Settings::values.physical_device = static_cast<u32>(card->currentData().toInt());
        Settings::values.resolution_factor = static_cast<u32>(res->currentData().toInt());
        Settings::values.texture_filter = static_cast<Settings::TextureFilter>(filter->currentData().toInt());
        Settings::values.use_vsync = vsync->isChecked();
        Settings::values.async_shader_compilation = async->isChecked();
        Settings::values.use_disk_shader_cache = disk_cache->isChecked();
        QSettings(settings_path, QSettings::IniFormat).setValue(QStringLiteral("fxaa"), fxaa->isChecked());
        {
            QSettings ini(settings_path, QSettings::IniFormat);
            ini.setValue(QStringLiteral("chat_on"), chat_on->isChecked());
            ini.setValue(QStringLiteral("chat_model"), chat_model->currentData().toString());
            ini.setValue(QStringLiteral("chat_letters"), chat_letters->isChecked());
            ini.setValue(QStringLiteral("chat_callbacks"), chat_callbacks->isChecked());
        }
        Settings::values.frame_limit = speed->currentData().toDouble();
        Settings::values.volume = static_cast<float>(volume->value()) / 100.0f;
        for (int k = 0; k < 5; k++) { // (kept where the in-game menu keeps them, and set for the next game)
            QSettings(settings_path, QSettings::IniFormat).setValue(QStringLiteral("sound_%1").arg(k), kind_sliders[k]->value());
            Core::RecompSetSoundVolume(k, kind_sliders[k]->value());
        }
        Settings::values.output_device = output->currentData().toString().toStdString();

        UISettings::values.fullscreen = fullscreen->isChecked();
        UISettings::values.confirm_before_closing = confirm->isChecked();
        UISettings::values.pause_when_in_background = pause_back->isChecked();
        UISettings::values.mute_when_in_background = mute_back->isChecked();
        UISettings::values.hide_mouse = hide_mouse->isChecked();
        UISettings::values.screenshot_path = shots->text().trimmed().toStdString();

        for (const auto& [name, edit] : hotkey_edits) {
            const QString keys = edit->keySequence().toString(QKeySequence::NativeText);
            bool found = false;
            for (auto& s : UISettings::values.shortcuts) {
                if (s.group == hotkey_group && s.name == name) {
                    s.shortcut.keyseq = keys;
                    found = true;
                }
            }
            if (!found && !keys.isEmpty()) {
                UISettings::values.shortcuts.push_back(
                    {name, hotkey_group, UISettings::ContextualShortcut({keys, QString(), Qt::ApplicationShortcut})});
            }
        }

        // A camera keeps what it was given (a picture's path) unless what it shows changed
        const auto store_camera = [](int index, const CameraRow& row) {
            const std::string name = row.source->currentData().toString().toStdString();
            std::string config = name == Settings::values.camera_name[index] ? Settings::values.camera_config[index] : std::string();
            if (name == "qt") {
                config = row.webcam->currentData().toString().toStdString();
            }
            Settings::values.camera_name[index] = name;
            Settings::values.camera_config[index] = config;
        };
        store_camera(0, outer); // (outer right)
        store_camera(2, outer); // (outer left: the same)
        store_camera(1, inner);

        emit SettingsChanged();
    }
    if (open_controls) {
        emit SettingsRequested();
    }
}

void Launcher::GameStopped() {
    library->Played();
    Refresh();
    LoadClock();
}

void Launcher::showEvent(QShowEvent* event) {
    LoadClock(); // with the PC's clock, the time shown moves on
    QWidget::showEvent(event);
}

void Launcher::LoadClock() {
    const QSignalBlocker b1(clock_mode), b2(clock_edit);
    const bool fixed = Settings::values.init_clock.GetValue() == Settings::InitClock::FixedTime;
    clock_mode->setCurrentIndex(fixed ? 1 : 0);
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    clock_edit->setDateTime(QDateTime::fromSecsSinceEpoch(
        fixed ? static_cast<qint64>(Settings::values.init_time.GetValue())
              : now + Settings::values.init_time_offset.GetValue()));
    clock_hint->setText(fixed ? QStringLiteral("the clock runs on from there while you play")
                              : Shift(Settings::values.init_time_offset.GetValue()));
}

void Launcher::StoreClock() {
    const qint64 at = clock_edit->dateTime().toSecsSinceEpoch();
    if (clock_mode->currentIndex() == 1) {
        Settings::values.init_clock = Settings::InitClock::FixedTime;
        Settings::values.init_time = static_cast<u64>(at);
    } else {
        Settings::values.init_clock = Settings::InitClock::SystemTime;
        qint64 shift = at - QDateTime::currentSecsSinceEpoch();
        if (shift > -60 && shift < 60) {
            shift = 0;
        }
        Settings::values.init_time_offset = shift;
    }
    clock_hint->setText(clock_mode->currentIndex() == 1
                            ? QStringLiteral("the clock runs on from there while you play")
                            : Shift(Settings::values.init_time_offset.GetValue()));
    emit SettingsChanged();
}

/// The mod's debug switch: a setting of the program's (the mod is native code in it), given before each start. Usable
/// while the mod with the Debug tab is on.
bool Launcher::DebugUsable(QString* why) const {
    const QString file = DebugFile();
    if (file.isEmpty() || !QFileInfo::exists(file)) {
        *why = QStringLiteral("The mod with the Debug tab (Vins Additions) is not on.");
        return false;
    }
    return true;
}

void Launcher::LoadDebug() {
    // The Debug tab belongs to the mod that has it (Vins Additions): with that mod off, there is nothing to switch
    // (the user, 2026-11-13). On but another build than the game was recompiled with: shown, greyed out, with why.
    const QString file = DebugFile();
    debug_box->setVisible(!file.isEmpty() && QFileInfo::exists(file));
    QString why;
    const bool usable = DebugUsable(&why);
    debug_box->setEnabled(usable);
    debug_box->setToolTip(usable ? QStringLiteral("Off: the Debug tab stays hidden.") : why);
    const QSignalBlocker b(debug_box);
    debug_box->setChecked(
        usable && QSettings(settings_path, QSettings::IniFormat).value(QStringLiteral("debug_mode"), false).toBool());
}

void Launcher::ApplyDebug() {
    QString why;
    if (!DebugUsable(&why)) {
        return;
    }
    Core::RecompSetModDebug(debug_box->isChecked());
}

void Launcher::OnPlay() {
    if ((game_path.isEmpty() || !QFileInfo::exists(game_path)) && !ChooseGame()) {
        return;
    }
    if (SyncBusy()) { // (a town in the middle of being copied would start half there: instance.h)
        QMessageBox::information(this, QStringLiteral("Play"),
                                 QStringLiteral("Sync saves with phone is copying towns right now. Press Play again "
                                                "when it is done."));
        return;
    }
    // the game reads and writes the active save in the save library itself (no copy on the SD card)
    QString save_dir, metadata, extdata;
    library->PrepareForPlay(&save_dir, &metadata, &extdata);
    Os::Paths::SetSave(save_dir.toStdString(), metadata.toStdString(), extdata.toStdString());
    Refresh();
    ApplyMods(); // (the mods folder may have changed by hand since)
    LoadDebug();
    ApplyDebug();
    debug_started = debug_box->isEnabled() && debug_box->isChecked();
    ApplyFps();
    emit PlayRequested(game_path);
}

void Launcher::OnLoad() {
    const QString id = SelectedId();
    if (id.isEmpty() || id == library->ActiveId()) {
        return;
    }
    QString error;
    if (!library->Activate(id, &error)) {
        QMessageBox::warning(this, QStringLiteral("Saves"), error);
    }
    Refresh();
}

void Launcher::OnImport() {
    QMessageBox ask(this);
    ask.setWindowTitle(QStringLiteral("Import a save"));
    ask.setText(QStringLiteral("Where is the save?"));
    ask.setInformativeText(QStringLiteral(
        "Pick garden_plus.dat itself, or a folder that contains it somewhere: a Checkpoint or JKSM backup, an SD card "
        "dump, or another emulator's user folder (Azahar, Citra, Lime3DS)."));
    QPushButton* file = ask.addButton(QStringLiteral("Pick the file…"), QMessageBox::AcceptRole);
    QPushButton* folder = ask.addButton(QStringLiteral("Pick a folder…"), QMessageBox::AcceptRole);
    ask.addButton(QMessageBox::Cancel);
    ask.exec();
    QString path;
    if (ask.clickedButton() == file) {
        path = QFileDialog::getOpenFileName(this, QStringLiteral("Choose the save file"), QString(),
                                            QStringLiteral("New Leaf save (garden_plus.dat garden.dat);;All files (*)"));
    } else if (ask.clickedButton() == folder) {
        path = QFileDialog::getExistingDirectory(this, QStringLiteral("Choose the folder with the save"));
    }
    if (path.isEmpty()) {
        return;
    }
    const QString found = SaveLibrary::FindSaveFolder(path);
    if (found.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("Import a save"),
                             QStringLiteral("No New Leaf save in there (no garden_plus.dat or garden.dat)."));
        return;
    }
    bool ok = false;
    const QString name = QInputDialog::getText(
        this, QStringLiteral("Import a save"),
        QStringLiteral("Found a save in\n%1\n\nName it:").arg(QDir::toNativeSeparators(found)), QLineEdit::Normal,
        QStringLiteral("My town"), &ok);
    if (!ok) {
        return;
    }
    QString error;
    const QString id = library->Import(found, name, &error);
    if (id.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("Import a save"), error);
        return;
    }
    Refresh();
    for (int i = 0; i < save_list->count(); ++i) {
        save_list->item(i)->setSelected(save_list->item(i)->data(Qt::UserRole).toString() == id);
    }
    if (QMessageBox::question(this, QStringLiteral("Import a save"),
                              QStringLiteral("Imported. Use it now?")) == QMessageBox::Yes) {
        OnLoad();
    }
}

void Launcher::OnRename() {
    const SaveSlot* s = library->Find(SelectedId());
    if (!s) {
        return;
    }
    bool ok = false;
    const QString name = QInputDialog::getText(this, QStringLiteral("Rename"), QStringLiteral("Name:"),
                                               QLineEdit::Normal, s->name, &ok);
    if (ok) {
        if (!library->Rename(s->id, name)) {
            QMessageBox::warning(this, QStringLiteral("Rename"),
                                 QStringLiteral("Could not rename its folder (is a file in it open?)."));
        }
        Refresh();
    }
}

void Launcher::OnDuplicate() {
    const SaveSlot* s = library->Find(SelectedId());
    if (!s) {
        return;
    }
    bool ok = false;
    const QString name = QInputDialog::getText(this, QStringLiteral("Copy"), QStringLiteral("Name of the copy:"),
                                               QLineEdit::Normal, s->name + QStringLiteral(" (copy)"), &ok);
    if (!ok) {
        return;
    }
    QString error;
    if (library->Duplicate(s->id, name, &error).isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("Copy"), error);
    }
    Refresh();
}

void Launcher::OnExport() {
    const SaveSlot* s = library->Find(SelectedId());
    if (!s) {
        return;
    }
    const QString dir = QFileDialog::getExistingDirectory(this, QStringLiteral("Export \"%1\" to").arg(s->name));
    if (dir.isEmpty()) {
        return;
    }
    QString error;
    if (!library->Export(s->id, dir, &error)) {
        QMessageBox::warning(this, QStringLiteral("Export"), error);
    } else {
        QMessageBox::information(this, QStringLiteral("Export"),
                                 QStringLiteral("Saved a copy of \"%1\" in a folder of that name in\n%2")
                                     .arg(s->name, QDir::toNativeSeparators(dir)));
    }
}

void Launcher::OnDelete() {
    const SaveSlot* s = library->Find(SelectedId());
    if (!s) {
        return;
    }
    if (QMessageBox::warning(this, QStringLiteral("Delete"),
                             QStringLiteral("Delete \"%1\" for good? Export it first if you might want it back.")
                                 .arg(s->name),
                             QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
        return;
    }
    QString error;
    if (!library->Remove(s->id, &error)) {
        QMessageBox::warning(this, QStringLiteral("Delete"), error);
    }
    Refresh();
}

void Launcher::OnChats() {
    const SaveSlot* s = library->Find(SelectedId());
    if (!s) {
        return;
    }
    ChatHistory(this, library->TownDir(s->id), s->name).exec();
}

} // namespace ACNL
