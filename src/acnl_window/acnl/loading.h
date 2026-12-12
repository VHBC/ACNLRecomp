// Copyright 2014-2026 Citra Emulator Project / Azahar Emulator Project / 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* What the game's own window shows while a game starts: the game's icon and name, and how far the renderer is
   with what it keeps on disk (shaders, textures). It fades away when the first picture arrives.

   The emulator's (citra_qt/loading_screen.h: LoadingScreen), as it is. */

#pragma once

#include <chrono>
#include <memory>
#include <QWidget>

namespace Loader {
class AppLoader;
}

namespace Ui {
class AcnlLoading;
}

namespace AcnlVideo {
enum class LoadCallbackStage;
}

class QGraphicsOpacityEffect;
class QPropertyAnimation;

namespace ACNL {

class Loading : public QWidget {
    Q_OBJECT

public:
    explicit Loading(QWidget* parent = nullptr);

    ~Loading();

    /// Call before showing the loading screen to load the widgets with the logo and banner for the
    /// currently loaded application.
    /// A new start: the game's icon and name to show.
    void Prepare(const QPixmap& icon, const QString& title);

    /// After the loading screen is hidden, the owner of this class can call this to clean up any
    /// used resources such as the logo and banner.
    void Clear();

    /// Slot used to update the status of the progress bar
    void OnLoadProgress(AcnlVideo::LoadCallbackStage stage, std::size_t value, std::size_t total,
                        const std::string& object);

    /// Hides the Loading with a fade out effect
    void OnLoadComplete();

    // In order to use a custom widget with a stylesheet, you need to override the paintEvent
    // See https://wiki.qt.io/How_to_Change_the_Background_Color_of_QWidget
    void paintEvent(QPaintEvent* event) override;

    QString GetStageTranslation(AcnlVideo::LoadCallbackStage stage, std::size_t value,
                                std::size_t total, const std::string& object = "");

signals:
    void LoadProgress(AcnlVideo::LoadCallbackStage stage, std::size_t value, std::size_t total,
                      const std::string& object);
    /// Signals that this widget is completely hidden now and should be replaced with the other
    /// widget
    void Hidden();

private:
    std::unique_ptr<Ui::AcnlLoading> ui;
    std::size_t previous_total = 0;
    AcnlVideo::LoadCallbackStage previous_stage;

    QGraphicsOpacityEffect* opacity_effect = nullptr;
    std::unique_ptr<QPropertyAnimation> fadeout_animation;

    // Variables used to keep track of the current ETA.
    // If the rolling_average * shaders_remaining > eta_break_point then we want to display the eta.
    // We don't want to always display it since showing an ETA leads people to think its taking
    // longer that it is because ETAs are often wrong
    static constexpr std::chrono::seconds ETABreakPoint = std::chrono::seconds{10};
    static constexpr std::size_t NumberOfDataPoints = 25;
    std::chrono::high_resolution_clock::time_point previous_time;
    std::chrono::duration<double> rolling_average = {};
    bool eta_shown = false;
};

} // namespace ACNL
