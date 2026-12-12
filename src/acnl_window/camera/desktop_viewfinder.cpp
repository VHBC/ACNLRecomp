// Copyright 2026 ACNL recomp project. GPLv2 or later.
#include "core/types3ds/cam.h"
#include "acnl_window/camera/desktop_viewfinder.h"
#include "acnl_window/camera/camera_util.h"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>
#include <mutex>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QSlider>
#include <QTimer>
#include <QVBoxLayout>
#ifdef _WIN32
#include <windows.h>
#endif

namespace Camera {
namespace {
struct Feed {
    std::mutex mutex;
    QImage crop;
    int margin = 6;
    std::atomic<int> users{0};
};

QImage Compose(const QImage& source, int width, int height, int margin) {
    QImage result(width, height, QImage::Format_RGB32);
    result.fill(Qt::white);
    if (!source.isNull()) {
        const int border = std::min(width, height) * margin / 100;
        const QSize area(std::max(1, width - border * 2), std::max(1, height - border * 2));
        const QImage scaled = source.scaled(area, Qt::KeepAspectRatio, Qt::FastTransformation);
        QPainter painter(&result);
        painter.drawImage((width - scaled.width()) / 2, (height - scaled.height()) / 2, scaled);
    }
    return result;
}

// Selection coordinates are normalized: independent of monitor DPI and widget size.
class Selection final : public QWidget {
public:
    QImage image;
    QRectF selected;
    std::function<void()> changed;
    explicit Selection(QWidget* parent) : QWidget(parent) { setMinimumSize(520, 280); }
    QRectF ImageRect() const {
        if (image.isNull()) return {};
        QSizeF size = image.size();
        size.scale(this->size(), Qt::KeepAspectRatio);
        return QRectF((width() - size.width()) / 2, (height() - size.height()) / 2, size.width(), size.height());
    }
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this); p.fillRect(rect(), QColor(32, 34, 38));
        const auto target = ImageRect();
        if (target.isEmpty()) return;
        p.drawImage(target, image);
        if (!selected.isEmpty()) {
            p.setPen(QPen(QColor(0, 240, 160), 3));
            p.drawRect(QRectF(target.x() + selected.x() * target.width(), target.y() + selected.y() * target.height(),
                              selected.width() * target.width(), selected.height() * target.height()));
        }
    }
    QPointF Normalized(QPointF point) const {
        const auto r = ImageRect();
        return {std::clamp((point.x() - r.x()) / r.width(), 0.0, 1.0),
                std::clamp((point.y() - r.y()) / r.height(), 0.0, 1.0)};
    }
    void mousePressEvent(QMouseEvent* e) override {
        if (e->button() != Qt::LeftButton || !ImageRect().contains(e->position())) return;
        dragging = true; origin = Normalized(e->position()); selected = {}; update();
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        if (!dragging) return;
        selected = QRectF(origin, Normalized(e->position())).normalized(); update();
    }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if (!dragging || e->button() != Qt::LeftButton) return;
        dragging = false;
        selected = QRectF(origin, Normalized(e->position())).normalized();
        if (selected.width() * image.width() < 12 || selected.height() * image.height() < 12) selected = {};
        update(); if (changed) changed();
    }
private:
    bool dragging = false;
    QPointF origin;
};

class Viewfinder final : public QWidget {
public:
    explicit Viewfinder(std::shared_ptr<Feed> feed_) : feed(std::move(feed_)) {
        setWindowTitle(QStringLiteral("ACNL QR Viewfinder"));
        setAttribute(Qt::WA_DeleteOnClose, false);
        resize(820, 650);
        auto* layout = new QVBoxLayout(this);
        auto* help = new QLabel(QStringLiteral("Show the QR on your desktop, then drag a box around it below. Include its white border.\n"
                               "The game scans the selected region automatically. Use Refresh / Next code to select another."), this);
        help->setWordWrap(true); layout->addWidget(help);
        auto* row = new QHBoxLayout;
        monitors = new QComboBox(this);
        for (auto* screen : QGuiApplication::screens()) {
            screens.push_back(screen);
            monitors->addItem(screen->name());
        }
        row->addWidget(monitors, 1);
        auto* refresh = new QPushButton(QStringLiteral("Refresh / Next code"), this); row->addWidget(refresh);
        live = new QCheckBox(QStringLiteral("Live"), this); row->addWidget(live);
        auto* clear = new QPushButton(QStringLiteral("Clear feed"), this); row->addWidget(clear);
        layout->addLayout(row);
        selection = new Selection(this); layout->addWidget(selection, 1);
        auto* bottom = new QHBoxLayout;
        preview = new QLabel(this); preview->setFixedSize(240, 180); bottom->addWidget(preview);
        auto* options = new QVBoxLayout;
        auto* margin_label = new QLabel(this);
        options->addWidget(margin_label);
        auto* margin = new QSlider(Qt::Horizontal, this); margin->setRange(0, 20);
        { std::lock_guard lock(feed->mutex); margin->setValue(feed->margin); }
        margin_label->setText(QStringLiteral("margin: %1%").arg(margin->value()));
        options->addWidget(margin);
        status = new QLabel(QStringLiteral("Drag a box to begin. Close this window to stop feeding images; use Back in the game to exit Scan."), this);
        status->setWordWrap(true); options->addWidget(status); bottom->addLayout(options, 1); layout->addLayout(bottom);
        selection->changed = [this] { Publish(); };
        connect(margin, &QSlider::valueChanged, this, [this, margin_label](int value) {
            margin_label->setText(QStringLiteral("margin: %1%").arg(value));
            { std::lock_guard lock(feed->mutex); feed->margin = value; } Publish();
        });
        connect(refresh, &QPushButton::clicked, this, [this] { Refresh(); });
        connect(monitors, &QComboBox::currentIndexChanged, this, [this] { Refresh(); });
        connect(clear, &QPushButton::clicked, this, [this] { selection->selected = {}; Publish(); selection->update(); });
        connect(&timer, &QTimer::timeout, this, [this] {
            if (live->isChecked() && !refreshing && isVisible()) Capture();
        });
        timer.setInterval(200);
#ifdef _WIN32
        // Exclude our controls from desktop grabs. Failed exclusion leaves snapshot mode available.
        excluded = SetWindowDisplayAffinity(reinterpret_cast<HWND>(winId()), 0x00000011) != 0;
#endif
        live->setEnabled(excluded);
        live->setChecked(excluded);
        live->setToolTip(excluded ? QStringLiteral("Uncheck to freeze the current frame") : QStringLiteral("Live capture unavailable; use Refresh for a snapshot"));
    }
    void Begin() {
        selection->selected = {}; Publish();
        Capture(); show(); timer.start();
    }
    void End() {
        timer.stop(); hide(); selection->selected = {}; Publish();
    }
protected:
    void closeEvent(QCloseEvent* e) override { End(); e->accept(); }
private:
    void Refresh() {
        if (refreshing) return;
        refreshing = true; hide(); selection->selected = {}; Publish();
        QTimer::singleShot(150, this, [this] {
            refreshing = false;
            if (feed->users.load() == 0) return;
            Capture(); show();
        });
    }
    void Capture() {
        const int index = monitors->currentIndex();
        if (index < 0 || index >= static_cast<int>(screens.size()) || !screens[index]) {
            selection->image = {}; selection->selected = {}; Publish();
            status->setText(QStringLiteral("Monitor disconnected. Exit Scan and reopen it to refresh the monitor list.")); return;
        }
        auto shot = screens[index]->grabWindow(0).toImage();
        shot.setDevicePixelRatio(1.0); // normalized selection maps to physical image pixels
        selection->image = std::move(shot); selection->update(); Publish();
    }
    void Publish() {
        QImage crop;
        if (!selection->image.isNull() && !selection->selected.isEmpty()) {
            const auto& r = selection->selected;
            const QRect pixels(qRound(r.x() * selection->image.width()), qRound(r.y() * selection->image.height()),
                               qRound(r.width() * selection->image.width()), qRound(r.height() * selection->image.height()));
            crop = selection->image.copy(pixels.intersected(selection->image.rect()));
        }
        int margin;
        { std::lock_guard lock(feed->mutex); feed->crop = crop; margin = feed->margin; }
        preview->setPixmap(QPixmap::fromImage(Compose(crop, 240, 180, margin)));
        status->setText(crop.isNull() ? QStringLiteral("No region selected. Drag around one QR code, including its white border.")
                                     : QString(QStringLiteral("Feeding %1 x %2 pixels. The game handles recognition; this is a 4:3 preview.")).arg(crop.width()).arg(crop.height()));
    }
    std::shared_ptr<Feed> feed;
    Selection* selection{};
    QComboBox* monitors{};
    QCheckBox* live{};
    QLabel *preview{}, *status{};
    std::vector<QPointer<QScreen>> screens;
    QTimer timer;
    bool refreshing = false, excluded = false;
};

// Lives on GUI thread. Receivers only hold plain shared frame state; no blocking GUI calls.
class Controller final : public QObject {
public:
    std::shared_ptr<Feed> feed = std::make_shared<Feed>();
    explicit Controller(QObject* parent) : QObject(parent) {}
    ~Controller() override { delete window; }
    void Reconcile() {
        if (feed->users.load() > 0) {
            if (!window) { window = new Viewfinder(feed); window->Begin(); }
        } else if (window) {
            delete window; window = nullptr;
            std::lock_guard lock(feed->mutex); feed->crop = {};
        }
    }
private:
    Viewfinder* window{};
};

class DesktopCamera final : public CameraInterface {
public:
    DesktopCamera(Controller* controller_, Service::CAM::Flip flip)
        : controller(controller_), feed(controller_->feed), base_flip(flip), effective_flip(flip) {}
    ~DesktopCamera() override { StopCapture(); }
    void StartCapture() override {
        if (active.exchange(true)) return;
        ++feed->users; Queue();
    }
    void StopCapture() override {
        if (!active.exchange(false)) return;
        --feed->users; Queue();
    }
    void SetResolution(const Service::CAM::Resolution& r) override {
        std::lock_guard lock(config_mutex); width = r.width; height = r.height;
    }
    void SetFlip(Service::CAM::Flip f) override {
        std::lock_guard lock(config_mutex);
        effective_flip = static_cast<Service::CAM::Flip>(static_cast<int>(base_flip) ^ static_cast<int>(f));
    }
    void SetEffect(Service::CAM::Effect) override {}
    void SetFormat(Service::CAM::OutputFormat f) override { std::lock_guard lock(config_mutex); format = f; }
    void SetFrameRate(Service::CAM::FrameRate) override {}
    bool IsPreviewAvailable() override { return true; }
    std::vector<u16> ReceiveFrame() override {
        int w, h; Service::CAM::OutputFormat fmt; Service::CAM::Flip flip;
        { std::lock_guard lock(config_mutex); w = width; h = height; fmt = format; flip = effective_flip; }
        if (w <= 0 || h <= 0 || w > 2048 || h > 2048) return {};
        QImage crop; int margin;
        { std::lock_guard lock(feed->mutex); crop = feed->crop; margin = feed->margin; }
        QImage canvas = Compose(crop, w, h, margin);
        return CameraUtil::ProcessImage(canvas, w, h, fmt == Service::CAM::OutputFormat::RGB565,
                                       (static_cast<int>(flip) & 1) != 0, (static_cast<int>(flip) & 2) != 0);
    }
private:
    void Queue() { QMetaObject::invokeMethod(controller, [c = controller] { c->Reconcile(); }, Qt::QueuedConnection); }
    Controller* controller; // QApplication-owned; core/cameras are shut down before QApplication.
    std::shared_ptr<Feed> feed;
    std::atomic<bool> active{false};
    std::mutex config_mutex;
    int width = 256, height = 192;
    Service::CAM::OutputFormat format = Service::CAM::OutputFormat::YUV422;
    Service::CAM::Flip base_flip, effective_flip;
};

class DesktopFactory final : public CameraFactory {
public:
    DesktopFactory() : controller(new Controller(qApp)) {}
    std::unique_ptr<CameraInterface> Create(const std::string&, const Service::CAM::Flip& flip) override {
        return std::make_unique<DesktopCamera>(controller, flip);
    }
private:
    Controller* controller;
};
}
std::unique_ptr<CameraFactory> MakeDesktopViewfinderFactory() { return std::make_unique<DesktopFactory>(); }
} // namespace Camera
