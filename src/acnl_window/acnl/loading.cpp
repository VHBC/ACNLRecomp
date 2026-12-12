// Copyright 2014-2026 Citra Emulator Project / Azahar Emulator Project / 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// The loading screen of the game's own window (loading.h): the emulator's own (loading_screen.cpp), as it is.

#include <unordered_map>
#include <QGraphicsOpacityEffect>
#include <QImage>
#include <QLabel>
#include <QPainter>
#include <QPixmap>
#include <QProgressBar>
#include <QPropertyAnimation>
#include <QString>
#include <QStyleOption>
#include <QTime>
#include <fmt/format.h>
#include "acnl_window/acnl/loading.h"
#include "common/logging/log.h"
#include "ui_loading.h"
#include "acnl_video/rasterizer_interface.h"

namespace ACNL {

constexpr char PROGRESSBAR_STYLE_PREPARE[] = R"(
QProgressBar {}
QProgressBar::chunk {})";

constexpr char PROGRESSBAR_STYLE_DECOMPILE[] = R"(
QProgressBar {
  background-color: black;
  border: 2px solid white;
  border-radius: 4px;
  padding: 2px;
}
QProgressBar::chunk {
  background-color: #fd8507;
  width: 1px;
})";

constexpr char PROGRESSBAR_STYLE_BUILD[] = R"(
QProgressBar {
  background-color: black;
  border: 2px solid white;
  border-radius: 4px;
  padding: 2px;
}
QProgressBar::chunk {
  background-color: #ffe402;
  width: 1px;
})";

constexpr char PROGRESSBAR_STYLE_COMPLETE[] = R"(
QProgressBar {
  background-color: #fd8507;
  border: 2px solid white;
  border-radius: 4px;
  padding: 2px;
}
QProgressBar::chunk {
  background-color: #ffe402;
})";

// Definitions for the differences in text and styling for each stage
const static std::unordered_map<AcnlVideo::LoadCallbackStage, const char*> stage_translations{
    {AcnlVideo::LoadCallbackStage::Prepare, QT_TRANSLATE_NOOP("Loading", "Loading...")},
    {AcnlVideo::LoadCallbackStage::Preload,
     QT_TRANSLATE_NOOP("Loading", "Preloading Textures %1 / %2")},
    {AcnlVideo::LoadCallbackStage::Decompile,
     QT_TRANSLATE_NOOP("Loading", "Preparing Shaders %1 / %2")},
    {AcnlVideo::LoadCallbackStage::Build, QT_TRANSLATE_NOOP("Loading", "Loading %3 %1 / %2")},
    {AcnlVideo::LoadCallbackStage::Complete, QT_TRANSLATE_NOOP("Loading", "Launching...")},
};
const static std::unordered_map<AcnlVideo::LoadCallbackStage, const char*> progressbar_style{
    {AcnlVideo::LoadCallbackStage::Prepare, PROGRESSBAR_STYLE_PREPARE},
    {AcnlVideo::LoadCallbackStage::Preload, PROGRESSBAR_STYLE_BUILD},
    {AcnlVideo::LoadCallbackStage::Decompile, PROGRESSBAR_STYLE_DECOMPILE},
    {AcnlVideo::LoadCallbackStage::Build, PROGRESSBAR_STYLE_BUILD},
    {AcnlVideo::LoadCallbackStage::Complete, PROGRESSBAR_STYLE_COMPLETE},
};

Loading::Loading(QWidget* parent)
    : QWidget(parent), ui(std::make_unique<Ui::AcnlLoading>()),
      previous_stage(AcnlVideo::LoadCallbackStage::Complete) {
    ui->setupUi(this);
    setMinimumSize(400, 240);

    // Create a fade out effect to hide this loading screen widget.
    // When fading opacity, it will fade to the parent widgets background color, which is why we
    // create an internal widget named fade_widget that we use the effect on, while keeping the
    // loading screen widget's background color black. This way we can create a fade to black effect
    opacity_effect = new QGraphicsOpacityEffect(this);
    opacity_effect->setOpacity(1);
    ui->fade_parent->setGraphicsEffect(opacity_effect);
    fadeout_animation = std::make_unique<QPropertyAnimation>(opacity_effect, "opacity");
    fadeout_animation->setDuration(500);
    fadeout_animation->setStartValue(1);
    fadeout_animation->setEndValue(0);
    fadeout_animation->setEasingCurve(QEasingCurve::OutBack);

    // After the fade completes, hide the widget and reset the opacity
    connect(fadeout_animation.get(), &QPropertyAnimation::finished, [this] {
        hide();
        opacity_effect->setOpacity(1);
        emit Hidden();
    });
    connect(this, &Loading::LoadProgress, this, &Loading::OnLoadProgress,
            Qt::QueuedConnection);
    qRegisterMetaType<AcnlVideo::LoadCallbackStage>();
}

Loading::~Loading() = default;

void Loading::Prepare(const QPixmap& icon, const QString& title) {
    if (icon.isNull()) {
        ui->icon->clear();
    } else {
        ui->icon->setPixmap(icon.scaled(96, 96, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    }
    ui->title->setText(tr("Now Loading\n%1").arg(title));
    eta_shown = false;
    OnLoadProgress(AcnlVideo::LoadCallbackStage::Prepare, 0, 0, "");
}

void Loading::OnLoadComplete() {
    fadeout_animation->start(QPropertyAnimation::KeepWhenStopped);
}

void Loading::OnLoadProgress(AcnlVideo::LoadCallbackStage stage, std::size_t value,
                                   std::size_t total, const std::string& object) {
    using namespace std::chrono;
    const auto now = high_resolution_clock::now();
    // reset the timer if the stage changes
    if (stage != previous_stage) {
        ui->progress_bar->setStyleSheet(QString::fromUtf8(progressbar_style.at(stage)));
        // Hide the progress bar during the prepare stage
        if (stage == AcnlVideo::LoadCallbackStage::Prepare) {
            ui->progress_bar->hide();
        } else {
            ui->progress_bar->show();
        }
        previous_stage = stage;
    }
    // update the max of the progress bar if the number of shaders change
    if (total != previous_total) {
        ui->progress_bar->setMaximum(static_cast<int>(total));
        previous_total = total;
    }

    // calculate a simple rolling average after the first shader is loaded
    if (value > 0) {
        rolling_average -= rolling_average / NumberOfDataPoints;
        rolling_average += (now - previous_time) / NumberOfDataPoints;
    }

    QString estimate;

    // After 25 shader load times were put into the rolling average, determine if the ETA is long
    // enough to show it
    if (value > NumberOfDataPoints &&
        (eta_shown || rolling_average * (total - value) > ETABreakPoint)) {
        if (!eta_shown) {
            eta_shown = true;
        }
        const auto eta_mseconds = std::chrono::duration_cast<std::chrono::milliseconds>(
            rolling_average * (total - value));
        const auto limited_mseconds = std::max<long>(eta_mseconds.count(), 1000);
        estimate = tr("Estimated Time %1")
                       .arg(QTime(0, 0, 0, 0)
                                .addMSecs(static_cast<int>(limited_mseconds))
                                .toString(QStringLiteral("mm:ss")));
    }

    // update labels and progress bar
    ui->stage->setText(GetStageTranslation(stage, value, total, object));
    ui->value->setText(estimate);
    ui->progress_bar->setValue(static_cast<int>(value));
    previous_time = now;
}

void Loading::paintEvent(QPaintEvent* event) {
    QStyleOption opt;
    opt.initFrom(this);
    QPainter p(this);
    style()->drawPrimitive(QStyle::PE_Widget, &opt, &p, this);
    QWidget::paintEvent(event);
}

QString Loading::GetStageTranslation(AcnlVideo::LoadCallbackStage stage, std::size_t value,
                                           std::size_t total, const std::string& object) {
    const auto& stg = tr(stage_translations.at(stage));
    if (stage == AcnlVideo::LoadCallbackStage::Build) {
        return stg.arg(value).arg(total).arg(QString::fromStdString(object));
    } else if (stage == AcnlVideo::LoadCallbackStage::Decompile ||
               stage == AcnlVideo::LoadCallbackStage::Preload) {
        return stg.arg(value).arg(total);
    } else {
        return stg;
    }
}

void Loading::Clear() {}

} // namespace ACNL
