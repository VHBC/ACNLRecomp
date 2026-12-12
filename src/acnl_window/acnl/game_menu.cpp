// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include <algorithm>
#include <array>
#include <climits>
#include <cstdlib>
#include <map>
#include <tuple>
#include <QAbstractButton>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QSlider>
#include <QStackedWidget>
#include <QStyle>
#include <QVBoxLayout>
#include "acnl_window/acnl/game_menu.h"
#include "acnl_window/acnl/window_settings.h"
#include "common/param_package.h"
#include "acnl_settings/settings.h"
#include "acnl_input/main.h"
#include "common/file_util.h"
#include "core/arm/recomp/recomp_events.h"
#include "acnl_video/gpu.h"
#include <QSettings>

namespace ACNL {

namespace {

// paper, leaf and wood: the game's own menus
const char* STYLE = R"(
#Panel { background: #fbf4df; border: 4px solid #e2cf9f; border-radius: 26px; }
#Banner { background: #5aa83c; border-radius: 18px; }
#Banner QLabel { color: white; font-size: 22px; font-weight: 800; }
#Panel QLabel { color: #4a3b26; font-size: 15px; }
#Panel #Hint { color: #9a8560; font-size: 12px; }
#Tab { background: #efe3c4; color: #6b5636; border: 3px solid transparent; border-radius: 16px; padding: 5px 15px;
       font-size: 15px; font-weight: 700; }
#Tab:hover { background: #e6d6ad; }
#Tab[current="true"] { background: #f6c94a; color: #4a3b26; }
#Tab:focus { border-color: #5aa83c; }
#Panel QPushButton#Action { background: #efe3c4; color: #4a3b26; border: 3px solid transparent; border-radius: 16px;
       padding: 7px 19px; font-size: 15px; font-weight: 700; }
#Panel QPushButton#Action:hover { background: #e6d6ad; }
#Panel QPushButton#Action:focus { border-color: #5aa83c; }
#Panel QPushButton#Action[armed="true"] { background: #f6c94a; }
#Panel QPushButton#Resume { background: #5aa83c; color: white; border: 3px solid transparent; border-radius: 18px;
       padding: 7px 27px; font-size: 16px; font-weight: 800; }
#Panel QPushButton#Resume:hover { background: #4e9634; }
#Panel QPushButton#Resume:focus { border-color: #f6c94a; }
#Panel QComboBox { background: #fffdf6; color: #4a3b26; border: 2px solid #e2cf9f; border-radius: 10px; padding: 4px 10px;
       font-size: 14px; min-width: 200px; }
#Panel QComboBox:focus { border-color: #5aa83c; background: #fff3cf; }
#Panel QCheckBox { color: #4a3b26; font-size: 15px; padding: 3px 6px; border-radius: 8px; }
#Panel QCheckBox:focus { background: #f6e3a1; }
#Row { border: 3px solid transparent; border-radius: 14px; }
#Row[current="true"] { background: #f6e3a1; border-color: #5aa83c; }
#Row[current="true"] QLabel { font-weight: 800; }
#Panel QPushButton#Bind { background: #fffdf6; color: #4a3b26; border: 2px solid #e2cf9f; border-radius: 10px;
       padding: 4px 10px; font-size: 13px; min-width: 150px; }
#Panel QPushButton#Bind:hover { border-color: #5aa83c; }
#Panel QPushButton#Bind:focus { border-color: #5aa83c; background: #fff3cf; }
#Panel QPushButton#Bind[waiting="true"] { background: #f6c94a; border-color: #d9a520; }
#Panel QPushButton#KeyBind { background: #fffdf6; color: #4a3b26; border: 2px solid #e2cf9f; border-radius: 10px;
       padding: 4px 6px; font-size: 13px; min-width: 70px; }
#Panel QPushButton#KeyBind:hover { border-color: #5aa83c; }
#Panel QPushButton#KeyBind:focus { border-color: #5aa83c; background: #fff3cf; }
#Panel QPushButton#KeyBind[waiting="true"] { background: #f6c94a; border-color: #d9a520; }
#Panel #Arrow { color: #5aa83c; font-size: 16px; font-weight: 800; }
#Panel QPushButton#Small { background: #efe3c4; color: #4a3b26; border: 2px solid transparent; border-radius: 10px;
       padding: 2px 8px; font-size: 13px; min-width: 40px; }
#Panel QPushButton#Small:focus { border-color: #5aa83c; }
#Panel QSlider::groove:horizontal { height: 10px; background: #efe3c4; border-radius: 5px; }
#Panel QSlider::sub-page:horizontal { background: #8fd65f; border-radius: 5px; }
#Panel QSlider::handle:horizontal { background: #5aa83c; border: 3px solid #fbf4df; width: 20px; margin: -8px 0;
       border-radius: 13px; }
#Row[current="true"] QSlider::handle:horizontal { background: #f6c94a; border: 3px solid #5aa83c; width: 24px;
       margin: -10px 0; border-radius: 15px; }
#Row[current="true"] QSlider::groove:horizontal { background: #fffdf6; }
)";

QPushButton* Button(const QString& text, const char* name) {
    auto* b = new QPushButton(text);
    b->setObjectName(QString::fromLatin1(name));
    b->setCursor(Qt::PointingHandCursor);
    return b;
}

QString LauncherIni() {
    return QString::fromStdString(FileUtil::GetUserPath(FileUtil::UserPath::UserDir)) +
           QStringLiteral("acnl_launcher.ini");
}

/// pressing the right stick, on any controller: nothing on the 3DS uses it
constexpr const char* MENU_BUTTON_DEFAULT = "api:controller,button:8,engine:sdl,maptype:all,name:Right Stick press";

/// can the controller's highlight go here
bool Navigable(QWidget* w) {
    return w->isVisible() && w->isEnabled() && (w->focusPolicy() & Qt::TabFocus) &&
           (qobject_cast<QAbstractButton*>(w) || qobject_cast<QSlider*>(w) || qobject_cast<QComboBox*>(w));
}

QRect RectIn(QWidget* top, QWidget* w) {
    return QRect(w->mapTo(top, QPoint(0, 0)), w->size());
}

void Repolish(QWidget* w) {
    w->style()->unpolish(w);
    w->style()->polish(w);
}

/// a binding as text: keys by name (Azahar's ButtonToText leaves those to the frontend)
QString BindingText(const Common::ParamPackage& p) {
    if (p.Get("engine", "") == "keyboard") {
        return QKeySequence(p.Get("code", 0)).toString();
    }
    QString text = QString::fromStdString(AcnlInput::ButtonToText(p));
    // (a controller's face buttons are kept as "A / <the PlayStation mark>", and that mark does not survive the
    // settings file's trips to disk and back: the letter alone)
    const int cut = text.indexOf(QStringLiteral(" / "));
    if (cut > 0 && std::any_of(text.cbegin() + cut, text.cend(), [](QChar c) { return c.unicode() > 127; })) {
        text = text.left(cut);
    }
    return text;
}

} // namespace

std::string GameMenu::MenuButtonParam() {
    return QSettings(LauncherIni(), QSettings::IniFormat)
        .value(QStringLiteral("menu_button"), QString::fromLatin1(MENU_BUTTON_DEFAULT))
        .toString()
        .toStdString();
}

GameMenu::GameMenu(QWidget* parent, const QPixmap& icon)
    : QWidget(parent, Qt::Tool | Qt::FramelessWindowHint) {
    setAttribute(Qt::WA_TranslucentBackground);
    setStyleSheet(QString::fromUtf8(STYLE));
    setFocusPolicy(Qt::StrongFocus);

    auto* panel = new QWidget;
    panel->setObjectName(QStringLiteral("Panel"));
    panel->setAttribute(Qt::WA_StyledBackground, true);
    panel->setFixedWidth(620);

    // banner: leaf and title
    auto* banner = new QWidget;
    banner->setObjectName(QStringLiteral("Banner"));
    banner->setAttribute(Qt::WA_StyledBackground, true);
    auto* leaf = new QLabel;
    leaf->setPixmap(icon.scaled(40, 40, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    auto* title = new QLabel(QStringLiteral("Menu"));
    auto* banner_row = new QHBoxLayout(banner);
    banner_row->setContentsMargins(16, 8, 16, 8);
    banner_row->addWidget(leaf);
    banner_row->addWidget(title, 1);

    // tabs
    auto* tab_row = new QHBoxLayout;
    tab_row->addStretch();
    const QStringList names = {QStringLiteral("Sound"), QStringLiteral("Graphics"), QStringLiteral("Screen"),
                               QStringLiteral("Controls"), QStringLiteral("Game")};
    for (int i = 0; i < names.size(); i++) {
        auto* t = Button(names[i], "Tab");
        connect(t, &QPushButton::clicked, this, [this, i] { ShowPage(i); });
        tabs.append(t);
        tab_row->addWidget(t);
    }
    tab_row->addStretch();

    // Sound: a row per slider (name, slider, value), the whole row lit while its slider has the focus
    auto* sound = new QWidget;
    auto* sv = new QVBoxLayout(sound);
    sv->setSpacing(2);
    const auto slider_row = [sv](const QString& name, QSlider*& s, QLabel*& l) {
        auto* row = new QWidget;
        row->setObjectName(QStringLiteral("Row"));
        row->setAttribute(Qt::WA_StyledBackground, true);
        auto* h = new QHBoxLayout(row);
        h->setContentsMargins(10, 3, 10, 3);
        auto* label = new QLabel(name);
        label->setMinimumWidth(96);
        s = new QSlider(Qt::Horizontal);
        s->setRange(0, 100);
        l = new QLabel;
        l->setMinimumWidth(48);
        h->addWidget(label);
        h->addWidget(s, 1);
        h->addWidget(l);
        sv->addWidget(row);
    };
    slider_row(QStringLiteral("Volume"), volume, volume_label);
    const char* kind_names[5] = {"Music", "Voices", "Effects", "Ambience", "Menus"};
    for (int k = 0; k < 5; k++) {
        slider_row(QString::fromLatin1(kind_names[k]), kinds[k], kind_labels[k]);
    }
    sv->addStretch(1);

    // Graphics
    auto* graphics = new QWidget;
    auto* gg = new QGridLayout(graphics);
    res = new QComboBox;
    for (int n = 1; n <= 10; n++) {
        res->addItem(QStringLiteral("%1x  (%2 x %3)").arg(n).arg(400 * n).arg(240 * n), n);
    }
    filter = new QComboBox;
    const std::pair<const char*, Settings::TextureFilter> filters[] = {
        {"None", Settings::TextureFilter::NoFilter},   {"Anime4K", Settings::TextureFilter::Anime4K},
        {"Bicubic", Settings::TextureFilter::Bicubic}, {"ScaleForce", Settings::TextureFilter::ScaleForce},
        {"xBRZ", Settings::TextureFilter::xBRZ},       {"MMPX", Settings::TextureFilter::MMPX}};
    for (const auto& [name, f] : filters) {
        filter->addItem(QString::fromLatin1(name), static_cast<int>(f));
    }
    motion = new QComboBox;
    motion->addItem(QStringLiteral("Smooth (a frame or two behind)"), true);
    motion->addItem(QStringLiteral("Predicted (no delay, can overshoot)"), false);
    vsync = new QCheckBox(QStringLiteral("VSync (no tearing)"));
    fxaa = new QCheckBox(QStringLiteral("Anti-aliasing (FXAA)"));
    gg->addWidget(new QLabel(QStringLiteral("Resolution")), 0, 0);
    gg->addWidget(res, 0, 1);
    gg->addWidget(new QLabel(QStringLiteral("Texture filter")), 1, 0);
    gg->addWidget(filter, 1, 1);
    gg->addWidget(new QLabel(QStringLiteral("Motion")), 2, 0);
    gg->addWidget(motion, 2, 1);
    gg->addWidget(vsync, 3, 1);
    gg->addWidget(fxaa, 4, 1);
    gg->setRowStretch(5, 1);

    // Game
    auto* game = new QWidget;
    auto* gm = new QGridLayout(game);
    speed = new QComboBox;
    for (int pct : {50, 75, 100, 125, 150, 200}) {
        speed->addItem(QStringLiteral("%1%").arg(pct), pct);
    }
    speed->addItem(QStringLiteral("Unlimited"), 0);
    turbo_speed = new QComboBox;
    for (int pct : {150, 200, 300, 400}) {
        turbo_speed->addItem(QStringLiteral("%1%").arg(pct), pct);
    }
    turbo_speed->addItem(QStringLiteral("Unlimited"), 0);
    turbo_speed->setToolTip(QStringLiteral("How fast turbo mode runs (its button: Controls tab)"));
    gm->addWidget(new QLabel(QStringLiteral("Speed limit")), 0, 0);
    gm->addWidget(speed, 0, 1);
    gm->addWidget(new QLabel(QStringLiteral("Turbo speed")), 1, 0);
    gm->addWidget(turbo_speed, 1, 1);
    text_speed = new QComboBox;
    text_speed->addItem(QStringLiteral("Slow"), 50);
    text_speed->addItem(QStringLiteral("Normal"), 100);
    text_speed->addItem(QStringLiteral("Fast"), 200);
    text_speed->addItem(QStringLiteral("Very fast"), 400);
    text_speed->addItem(QStringLiteral("Instant"), 0);
    text_speed->setToolTip(QStringLiteral("How fast the text types when someone talks"));
    gm->addWidget(new QLabel(QStringLiteral("Text speed")), 2, 0);
    gm->addWidget(text_speed, 2, 1);
    gm->setRowStretch(3, 1);

    pages = new QStackedWidget;
    pages->addWidget(sound);
    pages->addWidget(graphics);
    pages->addWidget(BuildScreen());
    pages->addWidget(controls_page = BuildControls());
    pages->addWidget(game);
    pages->setMinimumHeight(220);

    auto* hint = new QLabel(QStringLiteral("Close: Esc, F1 or B    Tabs: L / R"));
    hint->setObjectName(QStringLiteral("Hint"));
    auto* leave = leave_button = Button(QStringLiteral("Back to the launcher"), "Action");
    auto* resume = resume_button = Button(QStringLiteral("Resume"), "Resume");
    auto* bottom = new QHBoxLayout;
    bottom->addWidget(hint);
    bottom->addStretch();
    bottom->addWidget(leave);
    bottom->addWidget(resume);

    auto* pl = new QVBoxLayout(panel);
    pl->setContentsMargins(22, 18, 22, 18);
    pl->setSpacing(14);
    pl->addWidget(banner);
    pl->addLayout(tab_row);
    pl->addWidget(pages, 1);
    pl->addLayout(bottom);

    auto* outer = new QVBoxLayout(this);
    outer->addStretch();
    outer->addWidget(panel, 0, Qt::AlignHCenter);
    outer->addStretch();

    // live: sound at once, the rest applied to the running game
    connect(volume, &QSlider::valueChanged, this, [this](int v) {
        volume_label->setText(QStringLiteral("%1%").arg(v));
        if (!loading) {
            Settings::values.volume = static_cast<float>(v) / 100.0f;
            emit ApplyNow({});
        }
    });
    for (int k = 0; k < 5; k++) {
        connect(kinds[k], &QSlider::valueChanged, this, [this, k](int v) {
            kind_labels[k]->setText(QStringLiteral("%1%").arg(v));
            if (!loading) {
                Core::RecompSetSoundVolume(k, v); // live
                QSettings(QString::fromStdString(FileUtil::GetUserPath(FileUtil::UserPath::UserDir)) +
                              QStringLiteral("acnl_launcher.ini"),
                          QSettings::IniFormat)
                    .setValue(QStringLiteral("sound_%1").arg(k), v);
            }
        });
    }
    connect(res, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        if (!loading) {
            Settings::values.resolution_factor = static_cast<u32>(res->currentData().toInt());
            emit ApplyNow({QStringLiteral("resolution_factor")});
        }
    });
    connect(filter, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        if (!loading) {
            Settings::values.texture_filter = static_cast<Settings::TextureFilter>(filter->currentData().toInt());
            emit ApplyNow({QStringLiteral("texture_filter")});
        }
    });
    connect(vsync, &QCheckBox::toggled, this, [this](bool on) {
        if (!loading) {
            Settings::values.use_vsync = on;
            emit ApplyNow({QStringLiteral("use_vsync")});
        }
    });
    connect(fxaa, &QCheckBox::toggled, this, [this](bool on) {
        if (!loading) {
            AcnlVideo::SetAntiAliasing(on); // live: the next frame is presented with it
            QSettings(QString::fromStdString(FileUtil::GetUserPath(FileUtil::UserPath::UserDir)) +
                          QStringLiteral("acnl_launcher.ini"),
                      QSettings::IniFormat)
                .setValue(QStringLiteral("fxaa"), on);
        }
    });
    connect(motion, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        if (!loading) {
            Core::RecompSetInterpolate(motion->currentData().toBool());
        }
    });
    connect(speed, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        if (!loading) {
            Settings::values.frame_limit = speed->currentData().toDouble();
            emit ApplyNow({QStringLiteral("frame_limit")});
        }
    });
    connect(turbo_speed, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        if (!loading) {
            Settings::values.turbo_limit = turbo_speed->currentData().toDouble();
            emit ApplyNow({QStringLiteral("turbo_limit")});
        }
    });
    connect(text_speed, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        if (!loading) {
            const int percent = text_speed->currentData().toInt();
            Core::RecompSetTextSpeed(percent); // live
            QSettings(LauncherIni(), QSettings::IniFormat).setValue(QStringLiteral("text_speed"), percent);
        }
    });
    // a slider's row lights up while it has the focus (the slider alone is hard to see)
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget* old_focus, QWidget* new_focus) {
        const auto row_of = [this](QWidget* w) -> QWidget* {
            for (; w && w != this; w = w->parentWidget()) {
                if (w->objectName() == QLatin1String("Row")) {
                    return w;
                }
            }
            return nullptr;
        };
        QWidget* was = row_of(old_focus);
        QWidget* now = row_of(new_focus);
        if (was == now) {
            return;
        }
        for (QWidget* r : {was, now}) {
            if (!r) {
                continue;
            }
            r->setProperty("current", r == now);
            Repolish(r);
            for (QWidget* c : r->findChildren<QWidget*>()) {
                Repolish(c);
            }
        }
    });
    connect(resume, &QPushButton::clicked, this, &GameMenu::Resume);
    // pressed twice (a question box would need the mouse): the first press warns, the second leaves
    connect(leave, &QPushButton::clicked, this, [this] {
        if (leave_armed) {
            emit Leave();
            return;
        }
        leave_armed = true;
        leave_button->setText(QStringLiteral("Again to leave (unsaved play is lost)"));
        leave_button->setProperty("armed", true);
        Repolish(leave_button);
        QTimer::singleShot(4000, this, [this] {
            leave_armed = false;
            leave_button->setText(QStringLiteral("Back to the launcher"));
            leave_button->setProperty("armed", false);
            Repolish(leave_button);
        });
    });
    pad_timer.setInterval(16);
    connect(&pad_timer, &QTimer::timeout, this, &GameMenu::PadTick);
    ShowPage(0);
}

QWidget* GameMenu::BuildScreen() {
    auto* page = new QWidget;
    auto* grid = new QGridLayout(page);
    // the launcher's own list (its Screen layout box is kept the same: the window tells it)
    screen_layout = new QComboBox;
    const std::pair<const char*, Settings::LayoutOption> layouts[] = {
        {"Default (stacked)", Settings::LayoutOption::Default},
        {"Single screen", Settings::LayoutOption::SingleScreen},
        {"Large screen", Settings::LayoutOption::LargeScreen},
        {"Side by side", Settings::LayoutOption::SideScreen},
        {"Separate windows", Settings::LayoutOption::SeparateWindows},
        {"Hybrid", Settings::LayoutOption::HybridScreen},
        {"Custom (saved positions)", Settings::LayoutOption::CustomLayout}};
    for (const auto& [name, option] : layouts) {
        screen_layout->addItem(QString::fromLatin1(name), static_cast<int>(option));
    }
    screen_layout->setToolTip(QStringLiteral("Where the top and bottom screens go in the window"));
    swap_screens = new QCheckBox(QStringLiteral("Swap the screens (the bottom screen first)"));
    upright_screens = new QCheckBox(QStringLiteral("Upright (for a display turned on its side)"));
    large_size = new QComboBox;
    for (int n : {2, 3, 4, 5, 6}) {
        large_size->addItem(QStringLiteral("%1x the small screen").arg(n), static_cast<double>(n));
    }
    large_size->setToolTip(QStringLiteral("How much bigger the large screen is (Large screen layout)"));
    small_place = new QComboBox;
    using P = Settings::SmallScreenPosition;
    const std::pair<const char*, P> places[] = {
        {"Right, at the top", P::TopRight},   {"Right, in the middle", P::MiddleRight},
        {"Right, at the bottom", P::BottomRight}, {"Left, at the top", P::TopLeft},
        {"Left, in the middle", P::MiddleLeft}, {"Left, at the bottom", P::BottomLeft},
        {"Above the large screen", P::AboveLarge}, {"Below the large screen", P::BelowLarge}};
    for (const auto& [name, place] : places) {
        small_place->addItem(QString::fromLatin1(name), static_cast<int>(place));
    }
    small_place->setToolTip(QStringLiteral("Where the small screen goes (Large screen layout)"));
    auto* hint = new QLabel(QStringLiteral("The picture changes when the game runs again. The Swap Screens and Rotate "
                                           "Screens Upright hotkeys (launcher Settings) do the same."));
    hint->setObjectName(QStringLiteral("Hint"));
    hint->setWordWrap(true);
    grid->addWidget(new QLabel(QStringLiteral("Layout")), 0, 0);
    grid->addWidget(screen_layout, 0, 1);
    grid->addWidget(swap_screens, 1, 1);
    grid->addWidget(upright_screens, 2, 1);
    grid->addWidget(new QLabel(QStringLiteral("Large screen")), 3, 0);
    grid->addWidget(large_size, 3, 1);
    grid->addWidget(new QLabel(QStringLiteral("Small screen")), 4, 0);
    grid->addWidget(small_place, 4, 1);
    grid->addWidget(hint, 5, 0, 1, 2);
    grid->setRowStretch(6, 1);

    // live, as the graphics are: the window applies it to the running game and saves it
    connect(screen_layout, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        UpdateScreenRows();
        if (!loading) {
            Settings::values.layout_option = static_cast<Settings::LayoutOption>(screen_layout->currentData().toInt());
            emit ApplyNow({QStringLiteral("layout_option")});
        }
    });
    connect(swap_screens, &QCheckBox::toggled, this, [this](bool on) {
        if (!loading) {
            Settings::values.swap_screen = on;
            emit ApplyNow({QStringLiteral("swap_screen")});
        }
    });
    connect(upright_screens, &QCheckBox::toggled, this, [this](bool on) {
        if (!loading) {
            Settings::values.upright_screen = on;
            emit ApplyNow({QStringLiteral("upright_screen")});
        }
    });
    connect(large_size, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        if (!loading) {
            Settings::values.large_screen_proportion = static_cast<float>(large_size->currentData().toDouble());
            emit ApplyNow({QStringLiteral("large_screen_proportion")});
        }
    });
    connect(small_place, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        if (!loading) {
            Settings::values.small_screen_position = static_cast<P>(small_place->currentData().toInt());
            emit ApplyNow({QStringLiteral("small_screen_position")});
        }
    });
    UpdateScreenRows();
    return page;
}

void GameMenu::UpdateScreenRows() {
    const bool large = screen_layout->currentData().toInt() == static_cast<int>(Settings::LayoutOption::LargeScreen);
    large_size->setEnabled(large); // (disabled boxes are skipped by the controller's highlight)
    small_place->setEnabled(large);
}

QWidget* GameMenu::BuildControls() {
    auto* page = new QWidget;
    auto* grid = new QGridLayout(page);
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(6);
    using B = Settings::NativeButton::Values;
    const std::pair<const char*, int> buttons[] = {
        {"A", B::A},         {"B", B::B},          {"X", B::X},          {"Y", B::Y},
        {"L", B::L},         {"R", B::R},          {"ZL", B::ZL},        {"ZR", B::ZR},
        {"Start", B::Start}, {"Select", B::Select}, {"D-pad up", B::Up}, {"D-pad down", B::Down},
        {"D-pad left", B::Left}, {"D-pad right", B::Right}, {"Home", B::Home}};
    int row = 0, col = 0;
    for (const auto& [name, id] : buttons) {
        auto* b = new QPushButton;
        b->setObjectName(QStringLiteral("Bind"));
        b->setCursor(Qt::PointingHandCursor);
        const int button = id;
        connect(b, &QPushButton::clicked, this, [this, b, button] {
            Capture(b, false, [this, button](const std::string& p) {
                Settings::values.current_input_profile.buttons[button] = p;
                emit ControlsChanged();
            });
        });
        button_rows.emplace_back(id, b);
        grid->addWidget(new QLabel(QString::fromLatin1(name)), row, col * 2);
        grid->addWidget(b, row, col * 2 + 1);
        if (++col == 2) {
            col = 0;
            row++;
        }
    }
    if (col) {
        row++;
    }
    // sticks: a controller stick, or four keys (a row of their own under it)
    const std::pair<const char*, int> sticks[] = {{"Circle Pad", Settings::NativeAnalog::CirclePad},
                                                  {"C-Stick", Settings::NativeAnalog::CStick}};
    for (const auto& [name, id] : sticks) {
        const int analog = id;
        auto* b = new QPushButton;
        b->setObjectName(QStringLiteral("Bind"));
        b->setCursor(Qt::PointingHandCursor);
        b->setToolTip(QStringLiteral("Click, then move a controller stick to use it for the %1.")
                          .arg(QString::fromLatin1(name)));
        connect(b, &QPushButton::clicked, this, [this, b, analog] {
            Capture(b, true, [this, analog](const std::string& p) {
                Settings::values.current_input_profile.analogs[analog] = p;
                emit ControlsChanged();
            });
        });
        stick_rows.emplace_back(id, std::string{}, b);
        grid->addWidget(new QLabel(QString::fromLatin1(name)), row, 0);
        grid->addWidget(b, row, 1, 1, 3);
        row++;
        auto* dirs = new QHBoxLayout;
        for (const char* dir : {"up", "down", "left", "right"}) {
            static const std::map<std::string, QString> arrow_of = {
                {"up", QStringLiteral("↑")}, {"down", QStringLiteral("↓")},
                {"left", QStringLiteral("←")}, {"right", QStringLiteral("→")}};
            auto* arrow = new QLabel(arrow_of.at(dir));
            arrow->setObjectName(QStringLiteral("Arrow"));
            auto* d = new QPushButton;
            d->setObjectName(QStringLiteral("KeyBind"));
            d->setCursor(Qt::PointingHandCursor);
            d->setToolTip(QStringLiteral("%1 %2 on the keyboard (or a controller button)")
                              .arg(QString::fromLatin1(name), QString::fromLatin1(dir)));
            const std::string direction = dir;
            connect(d, &QPushButton::clicked, this, [this, d, analog, direction] {
                capture_keys_only = true;
                Capture(d, false, [this, analog, direction](const std::string& p) {
                    // keys make an analog_from_button stick: start one from the defaults if it is a real stick
                    Common::ParamPackage stick{Settings::values.current_input_profile.analogs[analog]};
                    if (stick.Get("engine", "") != "analog_from_button") {
                        const auto& k = UISettings::default_analogs[analog];
                        stick = Common::ParamPackage{
                            AcnlInput::GenerateAnalogParamFromKeys(k[0], k[1], k[2], k[3], k[4], 0.5f)};
                    }
                    stick.Set(direction, p);
                    Settings::values.current_input_profile.analogs[analog] = stick.Serialize();
                    emit ControlsChanged();
                });
            });
            stick_rows.emplace_back(id, direction, d);
            dirs->addWidget(arrow);
            dirs->addWidget(d, 1);
            dirs->addSpacing(6);
        }
        auto* keys = new QLabel(QStringLiteral("   keys"));
        keys->setObjectName(QStringLiteral("Hint"));
        grid->addWidget(keys, row, 0);
        grid->addLayout(dirs, row, 1, 1, 3);
        row++;
    }
    // the controller button for this menu (the main window watches it during play)
    menu_bind = new QPushButton;
    menu_bind->setObjectName(QStringLiteral("Bind"));
    menu_bind->setCursor(Qt::PointingHandCursor);
    menu_bind->setToolTip(QStringLiteral("A controller button that opens and closes this menu (F1 and Esc always do)"));
    connect(menu_bind, &QPushButton::clicked, this, [this] {
        capture_pad_only = true;
        Capture(menu_bind, false, [this](const std::string& p) {
            QSettings(LauncherIni(), QSettings::IniFormat).setValue(QStringLiteral("menu_button"), QString::fromStdString(p));
            emit HotkeysChanged();
        });
    });
    grid->addWidget(new QLabel(QStringLiteral("Open this menu")), row, 0);
    grid->addWidget(menu_bind, row, 1, 1, 3);
    row++;
    // a key or controller button for turbo mode: Azahar's own "Toggle Turbo Mode" hotkey (one binding, not two)
    QSettings(LauncherIni(), QSettings::IniFormat).remove(QStringLiteral("turbo_button")); // (a test build kept its own)
    turbo_bind = new QPushButton;
    turbo_bind->setObjectName(QStringLiteral("Bind"));
    turbo_bind->setCursor(Qt::PointingHandCursor);
    turbo_bind->setToolTip(QStringLiteral("A key or controller button that turns turbo mode on and off (its speed: "
                                          "Game tab)"));
    connect(turbo_bind, &QPushButton::clicked, this, [this] {
        Capture(turbo_bind, false, [this](const std::string& p) {
            const Common::ParamPackage bound{p};
            if (bound.Get("engine", "") == "keyboard") {
                emit TurboBound({}, bound.Get("code", 0));
            } else {
                emit TurboBound(QString::fromStdString(p), 0);
            }
        });
    });
    grid->addWidget(new QLabel(QStringLiteral("Turbo on / off")), row, 0);
    grid->addWidget(turbo_bind, row, 1, 1, 3);
    row++;
    auto* hint = new QLabel(QStringLiteral("Click a box (or pick it with A), then press the key or controller button for "
                                           "it (for a stick's box, move the stick). Esc cancels."));
    hint->setObjectName(QStringLiteral("Hint"));
    hint->setWordWrap(true);
    auto* reset = new QPushButton(QStringLiteral("Reset to defaults"));
    reset->setObjectName(QStringLiteral("Small"));
    reset->setCursor(Qt::PointingHandCursor);
    connect(reset, &QPushButton::clicked, this, &GameMenu::ResetControls);
    grid->addWidget(hint, row, 0, 1, 4);
    row++;
    grid->addWidget(reset, row, 3);

    poll_timer.setInterval(100);
    connect(&poll_timer, &QTimer::timeout, this, [this] {
        for (auto& poller : pollers) {
            const Common::ParamPackage p = poller->GetNextInput();
            // a release, as Azahar takes it; a stick's keys take keys and buttons, not a stick's axis
            if (p.Has("engine") && !p.Has("down") && !(capture_keys_only && p.Has("axis"))) {
                EndCapture(p.Serialize());
                return;
            }
        }
    });
    capture_timeout.setSingleShot(true);
    connect(&capture_timeout, &QTimer::timeout, this, [this] { EndCapture({}); });
    return page;
}

void GameMenu::UpdateControlLabels() {
    const auto& profile = Settings::values.current_input_profile;
    for (const auto& [id, b] : button_rows) {
        b->setText(BindingText(Common::ParamPackage{profile.buttons[id]}));
    }
    for (const auto& [id, dir, b] : stick_rows) {
        const Common::ParamPackage stick{profile.analogs[id]};
        const bool keys = stick.Get("engine", "") == "analog_from_button";
        if (dir.empty()) {
            if (keys) {
                b->setText(QStringLiteral("Keys (below)  -  click to use a controller stick"));
            } else if (stick.Has("engine")) {
                b->setText(QStringLiteral("Controller stick (axes %1, %2)")
                               .arg(QString::fromStdString(stick.Get("axis_x", "?")),
                                    QString::fromStdString(stick.Get("axis_y", "?"))));
            } else {
                b->setText(QStringLiteral("Not set  -  click, then move a stick"));
            }
        } else {
            const QString key = keys ? QString::fromStdString(AcnlInput::AnalogToText(stick, dir)) : QString();
            b->setText(key.isEmpty() ? QStringLiteral("-") : key);
        }
    }
    if (menu_bind) {
        const Common::ParamPackage menu{MenuButtonParam()};
        const QString text = BindingText(menu);
        menu_bind->setText(menu.Get("maptype", "") == "all" ? text + QStringLiteral("  (any controller)") : text);
    }
    if (turbo_bind) {
        turbo_bind->setText(turbo_text.isEmpty() ? QStringLiteral("Not set  -  click, then press a key or button")
                                                 : turbo_text);
    }
}

void GameMenu::Capture(QPushButton* b, bool stick, std::function<void(const std::string&)> done) {
    if (capturing) {
        EndCapture({});
    }
    capturing = b;
    capture_stick = stick;
    capture_done = std::move(done);
    b->setText(stick ? QStringLiteral("Move a stick...") : QStringLiteral("Press..."));
    b->setProperty("waiting", true);
    b->style()->unpolish(b);
    b->style()->polish(b);
    pollers = AcnlInput::Polling::GetPollers(stick ? AcnlInput::Polling::DeviceType::Analog
                                                     : AcnlInput::Polling::DeviceType::Button);
    for (auto& poller : pollers) {
        poller->Start();
    }
    setFocus();
    grabKeyboard();
    poll_timer.start();
    capture_timeout.start(5000);
}

void GameMenu::EndCapture(const std::string& result) {
    if (!capturing) {
        return;
    }
    releaseKeyboard();
    poll_timer.stop();
    capture_timeout.stop();
    for (auto& poller : pollers) {
        poller->Stop();
    }
    pollers.clear();
    capturing->setProperty("waiting", false);
    capturing->style()->unpolish(capturing);
    capturing->style()->polish(capturing);
    capturing->setFocus(Qt::OtherFocusReason); // the highlight stays on the box that was set
    capturing = nullptr;
    capture_keys_only = false;
    capture_pad_only = false;
    pad_armed = false; // the button just bound (or anything held) does nothing in the menu until it is let go
    auto done = std::move(capture_done);
    capture_done = nullptr;
    if (!result.empty() && done) {
        done(result);
    }
    UpdateControlLabels();
}

void GameMenu::ResetControls() {
    auto& profile = Settings::values.current_input_profile;
    for (int i = 0; i < Settings::NativeButton::NumButtons; i++) {
        profile.buttons[i] = AcnlInput::GenerateKeyboardParam(UISettings::default_buttons[i]);
    }
    for (int i = 0; i < Settings::NativeAnalog::NumAnalogs; i++) {
        const auto& k = UISettings::default_analogs[i];
        profile.analogs[i] = AcnlInput::GenerateAnalogParamFromKeys(k[0], k[1], k[2], k[3], k[4], 0.5f);
    }
    QSettings ini(LauncherIni(), QSettings::IniFormat);
    ini.remove(QStringLiteral("menu_button")); // back to the right stick
    ini.sync();
    UpdateControlLabels();
    emit ControlsChanged();
    emit HotkeysChanged();
}

GameMenu::~GameMenu() = default;

void GameMenu::SetTurboText(const QString& text) {
    turbo_text = text;
    if (turbo_bind) {
        UpdateControlLabels();
    }
}

void GameMenu::ShowPage(int i) {
    pages->setCurrentIndex(i);
    for (int k = 0; k < tabs.size(); k++) {
        tabs[k]->setProperty("current", k == i);
        tabs[k]->style()->unpolish(tabs[k]);
        tabs[k]->style()->polish(tabs[k]);
    }
}

void GameMenu::Load() {
    loading = true;
    UpdateControlLabels();
    volume->setValue(qRound(Settings::values.volume.GetValue() * 100.0f));
    volume_label->setText(QStringLiteral("%1%").arg(volume->value()));
    for (int k = 0; k < 5; k++) {
        kinds[k]->setValue(Core::RecompSoundVolume(k));
        kind_labels[k]->setText(QStringLiteral("%1%").arg(kinds[k]->value()));
    }
    res->setCurrentIndex(std::max(0, res->findData(static_cast<int>(Settings::values.resolution_factor.GetValue()))));
    filter->setCurrentIndex(
        std::max(0, filter->findData(static_cast<int>(Settings::values.texture_filter.GetValue()))));
    vsync->setChecked(Settings::values.use_vsync.GetValue());
    fxaa->setChecked(AcnlVideo::AntiAliasing());
    {   // (only the Vulkan renderer has it: on OpenGL the box did nothing)
        const bool vulkan = Settings::values.graphics_api.GetValue() == Settings::GraphicsAPI::Vulkan;
        fxaa->setEnabled(vulkan);
        fxaa->setToolTip(vulkan ? QString() : QStringLiteral("Only with the Vulkan renderer (the launcher's Settings)."));
    }
    screen_layout->setCurrentIndex(
        std::max(0, screen_layout->findData(static_cast<int>(Settings::values.layout_option.GetValue()))));
    swap_screens->setChecked(Settings::values.swap_screen.GetValue()); // (the hotkeys may have changed these)
    upright_screens->setChecked(Settings::values.upright_screen.GetValue());
    const double large = Settings::values.large_screen_proportion.GetValue();
    if (large_size->findData(large) < 0) { // (a size set elsewhere)
        large_size->addItem(QStringLiteral("%1x the small screen").arg(large, 0, 'g', 3), large);
    }
    large_size->setCurrentIndex(large_size->findData(large));
    small_place->setCurrentIndex(
        std::max(0, small_place->findData(static_cast<int>(Settings::values.small_screen_position.GetValue()))));
    UpdateScreenRows();
    const int limit = static_cast<int>(Settings::values.frame_limit.GetValue());
    if (speed->findData(limit) < 0) {
        speed->addItem(QStringLiteral("%1%").arg(limit), limit);
    }
    speed->setCurrentIndex(speed->findData(limit));
    const int turbo = static_cast<int>(Settings::values.turbo_limit.GetValue());
    if (turbo_speed->findData(turbo) < 0) {
        turbo_speed->addItem(QStringLiteral("%1%").arg(turbo), turbo);
    }
    turbo_speed->setCurrentIndex(turbo_speed->findData(turbo));
    text_speed->setCurrentIndex(std::max(0, text_speed->findData(Core::RecompTextSpeed())));
    loading = false;
}

void GameMenu::Open(QWidget* game, bool in_game) {
    Load();
    leave_armed = false;
    leave_button->setText(QStringLiteral("Back to the launcher"));
    leave_button->setProperty("armed", false);
    Repolish(leave_button);
    leave_button->setVisible(in_game);
    resume_button->setText(in_game ? QStringLiteral("Resume") : QStringLiteral("Close"));
    if (!in_game) {
        ShowPage(pages->indexOf(controls_page));
    }
    setGeometry(QRect(game->mapToGlobal(QPoint(0, 0)), game->size()));
    show();
    raise();
    activateWindow();
    setFocus();
    PadStart();
}

// ---- controller navigation -----------------------------------------------------------------------------------------
// The game's own buttons where they are on a controller (whatever is A in the game is A here), else the standard
// controller layout on any controller. D-pad / Circle Pad: move (left / right also change a slider or a list), A: pick,
// B or Start: back to the game, L / R: tabs. A, B and Start act when let go, so the game, running again by then, never
// sees them; directions act when pressed and repeat while held.

void GameMenu::PadStart() {
    using B = Settings::NativeButton::Values;
    const auto& profile = Settings::values.current_input_profile;
    // (action, the game's button, the standard controller button: SDL_GameControllerButton)
    const std::array<std::tuple<int, int, int>, PadCount> map = {{{PadUp, B::Up, 11},
                                                                  {PadDown, B::Down, 12},
                                                                  {PadLeft, B::Left, 13},
                                                                  {PadRight, B::Right, 14},
                                                                  {PadConfirm, B::A, 0},
                                                                  {PadBack, B::B, 1},
                                                                  {PadClose, B::Start, 6},
                                                                  {PadTabPrev, B::L, 9},
                                                                  {PadTabNext, B::R, 10}}};
    const auto any_controller = [] {
        Common::ParamPackage p;
        p.Set("engine", "sdl");
        p.Set("api", "controller");
        p.Set("maptype", "all");
        return p;
    };
    for (const auto& [action, native, standard] : map) {
        const Common::ParamPackage own{profile.buttons[native]};
        const std::string engine = own.Get("engine", "");
        if (!engine.empty() && engine != "keyboard") {
            pad_buttons[action] = HostInput::CreateDevice<HostInput::ButtonDevice>(own.Serialize());
        } else {
            Common::ParamPackage p = any_controller();
            p.Set("button", standard);
            pad_buttons[action] = HostInput::CreateDevice<HostInput::ButtonDevice>(p.Serialize());
        }
    }
    const Common::ParamPackage stick{profile.analogs[Settings::NativeAnalog::CirclePad]};
    if (stick.Get("engine", "") == "sdl") {
        pad_stick = HostInput::CreateDevice<HostInput::AnalogDevice>(stick.Serialize());
    } else {
        Common::ParamPackage p = any_controller();
        p.Set("axis_x", 0);
        p.Set("axis_y", 1);
        pad_stick = HostInput::CreateDevice<HostInput::AnalogDevice>(p.Serialize());
    }
    pad_armed = false; // e.g. the button that opened the menu: wait until it is let go
    pad_clock.start();
    pad_timer.start();
}

void GameMenu::ReleaseDevices() {
    EndCapture({});
    pad_timer.stop();
    for (auto& b : pad_buttons) {
        b.reset();
    }
    pad_stick.reset();
}

void GameMenu::PadTick() {
    if (!isVisible()) { // closed: hold nothing until the next Open
        ReleaseDevices();
        return;
    }
    if (capturing) { // a binding is being set: the controller is for that
        pad_armed = false;
        return;
    }
    bool now[PadCount];
    for (int a = 0; a < PadCount; a++) {
        now[a] = pad_buttons[a] && pad_buttons[a]->GetStatus();
    }
    if (pad_stick) {
        const auto [x, y] = pad_stick->GetStatus(); // up = +y
        now[PadUp] |= y > 0.55f;
        now[PadDown] |= y < -0.55f;
        now[PadLeft] |= x < -0.55f;
        now[PadRight] |= x > 0.55f;
    }
    if (!pad_armed) {
        for (bool d : now) {
            if (d) {
                return;
            }
        }
        pad_armed = true;
        for (bool& d : pad_down) {
            d = false;
        }
        return;
    }
    const qint64 t = pad_clock.elapsed();
    for (int a = 0; a < PadCount; a++) {
        const bool on_press = a <= PadRight || a == PadTabPrev || a == PadTabNext;
        const bool repeats = a <= PadRight;
        if (now[a] && !pad_down[a]) {
            pad_down[a] = true;
            if (on_press) {
                pad_repeat_at[a] = t + 350;
                PadDo(a);
            }
        } else if (!now[a] && pad_down[a]) {
            pad_down[a] = false;
            if (!on_press) {
                PadDo(a);
            }
        } else if (now[a] && repeats && t >= pad_repeat_at[a]) {
            pad_repeat_at[a] = t + 80;
            PadDo(a);
        }
        if (!isVisible() || capturing) { // closed, or a capture started: the rest waits
            return;
        }
    }
}

void GameMenu::PadFocusFirst() {
    QWidget* best = nullptr;
    QRect best_rect;
    for (QWidget* w : pages->currentWidget()->findChildren<QWidget*>()) {
        if (!Navigable(w)) {
            continue;
        }
        const QRect r = RectIn(this, w);
        if (!best || r.top() < best_rect.top() - 4 ||
            (std::abs(r.top() - best_rect.top()) <= 4 && r.left() < best_rect.left())) {
            best = w;
            best_rect = r;
        }
    }
    (best ? best : static_cast<QWidget*>(resume_button))->setFocus(Qt::TabFocusReason);
}

/// to the nearest control that way (on screen), preferring ones in line
void GameMenu::PadMove(int dx, int dy) {
    QWidget* from = focusWidget();
    const QPoint c0 = RectIn(this, from).center();
    QWidget* best = nullptr;
    long best_score = LONG_MAX;
    for (QWidget* w : findChildren<QWidget*>()) {
        if (w == from || !Navigable(w)) {
            continue;
        }
        const QRect r = RectIn(this, w);
        const QPoint c = r.center();
        const int along = dx ? (c.x() - c0.x()) * dx : (c.y() - c0.y()) * dy;
        const int across = dx ? std::abs(c.y() - c0.y()) : std::abs(c.x() - c0.x());
        if (along <= 6 || (dx && across > r.height())) { // not that way; sideways: only within the row
            continue;
        }
        const long score = static_cast<long>(along) + 3L * across;
        if (score < best_score) {
            best_score = score;
            best = w;
        }
    }
    if (best) {
        best->setFocus(Qt::TabFocusReason);
    }
}

void GameMenu::PadDo(int a) {
    QWidget* f = focusWidget();
    const bool focused = f && isAncestorOf(f) && Navigable(f);
    switch (a) {
    case PadTabPrev:
    case PadTabNext: {
        const int n = static_cast<int>(tabs.size());
        const int i = (pages->currentIndex() + (a == PadTabNext ? 1 : n - 1)) % n;
        const bool on_tabs = focused && tabs.contains(f);
        ShowPage(i);
        if (on_tabs) {
            tabs[i]->setFocus(Qt::TabFocusReason);
        } else {
            PadFocusFirst();
        }
        return;
    }
    case PadBack:
    case PadClose:
        emit Resume();
        return;
    default:
        break;
    }
    if (!focused) { // the first press shows where the highlight is
        PadFocusFirst();
        return;
    }
    switch (a) {
    case PadConfirm:
        if (auto* b = qobject_cast<QAbstractButton*>(f)) {
            b->click(); // a button, a tab, a check box
        } else if (auto* c = qobject_cast<QComboBox*>(f); c && c->count() > 0) {
            c->setCurrentIndex((c->currentIndex() + 1) % c->count());
        }
        return;
    case PadLeft:
    case PadRight: {
        const int d = a == PadRight ? 1 : -1;
        if (auto* s = qobject_cast<QSlider*>(f)) {
            s->setValue(s->value() + d * 5);
        } else if (auto* c = qobject_cast<QComboBox*>(f)) {
            const int i = c->currentIndex() + d;
            if (i >= 0 && i < c->count()) {
                c->setCurrentIndex(i);
            }
        } else {
            PadMove(d, 0);
        }
        return;
    }
    case PadUp:
        PadMove(0, -1);
        return;
    case PadDown:
        PadMove(0, 1);
        return;
    default:
        return;
    }
}

void GameMenu::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), QColor(40, 30, 10, 120)); // the game dimmed behind
}

// While a key is being taken for a binding, the window's own hotkeys must not fire on it (F5 used to stop the
// game, F6 to restart it, in the middle of binding them): the key press is claimed here before the shortcuts see it.
bool GameMenu::event(QEvent* e) {
    if (capturing && e->type() == QEvent::ShortcutOverride) {
        e->accept();
        return true;
    }
    return QWidget::event(e);
}

void GameMenu::keyPressEvent(QKeyEvent* event) {
    if (capturing) { // a key for the binding being set (Esc: cancel)
        if (event->key() == Qt::Key_Escape) {
            EndCapture({});
        } else if (!capture_stick && !capture_pad_only) {
            EndCapture(AcnlInput::GenerateKeyboardParam(event->key()));
        }
        return;
    }
    if (event->key() == Qt::Key_Escape || event->key() == Qt::Key_F1) {
        emit Resume();
        return;
    }
    QWidget::keyPressEvent(event);
}

} // namespace ACNL
