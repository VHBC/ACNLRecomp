// Copyright 2014-2026 Citra Emulator Project / Azahar Emulator Project / 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The game's picture and the thread the game runs on, for the game's own window (window.h).

   Picture is the widget the game is drawn in (OpenGL, Vulkan or software), and what the keyboard, the mouse and
   touch reach the game through; a second one holds the lower screen when the layout is "Separate windows".
   GameThread runs the game: it loads what the renderer keeps on disk, then turns the system's loop until told to
   stop, and reports errors and loading progress to the window.

   Both are the emulator's (citra_qt/bootmanager.h: GRenderWindow and EmuThread), as they are, without the
   debugger's single-stepping and the hook into the emulator's main window. */

#pragma once

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <QThread>
#include <QWidget>
#include "core/core.h"
#include "core/frontend/emu_window.h"

class QKeyEvent;
class QTouchEvent;


namespace Core {
class System;
}

namespace AcnlVideo {
enum class LoadCallbackStage;
}

namespace ACNL {

class GameThread final : public QThread {
    Q_OBJECT

public:
    explicit GameThread(Core::System& system_, Frontend::GraphicsContext& context);
    ~GameThread() override;

    /**
     * Start emulation (on new thread)
     * @warning Only call when not running!
     */
    void run() override;

    /**
     * Sets whether the emulation thread is running or not
     * @param running Boolean value, set the emulation thread to running if true
     * @note This function is thread-safe
     */
    void SetRunning(bool running) {
        std::unique_lock lock{running_mutex};
        this->running = running;
        lock.unlock();
        running_cv.notify_all();
    }

    /**
     * Check if the emulation thread is running or not
     * @return True if the emulation thread is running, otherwise false
     * @note This function is thread-safe
     */
    bool IsRunning() const {
        return running;
    }

    /**
     * Requests for the emulation thread to stop running
     */
    void RequestStop() {
        stop_run = true;
        SetRunning(false);
    };

private:
    bool running = false;
    std::atomic<bool> stop_run{false};
    std::mutex running_mutex;
    std::condition_variable running_cv;

    Core::System& system;
    Frontend::GraphicsContext& core_context;

signals:
    void ErrorThrown(Core::System::ResultStatus, std::string);

    void LoadProgress(AcnlVideo::LoadCallbackStage stage, std::size_t value, std::size_t total,
                      const std::string& object);

    void SwitchDiskResources(AcnlVideo::LoadCallbackStage stage, std::size_t value,
                             std::size_t total, const std::string& object);

    void HideLoadingScreen();
};

class Picture : public QWidget, public Frontend::EmuWindow {
    Q_OBJECT

public:
    Picture(QWidget* parent, GameThread* emu_thread, Core::System& system, bool is_secondary);
    ~Picture() override;

    // EmuWindow implementation.
    void MakeCurrent() override;
    void DoneCurrent() override;
    void PollEvents() override;
    std::unique_ptr<Frontend::GraphicsContext> CreateSharedContext() const override;

    void BackupGeometry();
    void RestoreGeometry();
    void restoreGeometry(const QByteArray& geometry); // overridden
    QByteArray saveGeometry();                        // overridden

    qreal windowPixelRatio() const;

    void closeEvent(QCloseEvent* event) override;

    void resizeEvent(QResizeEvent* event) override;

    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;

    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

    bool event(QEvent* event) override;

    void focusOutEvent(QFocusEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;
    bool HasFocus() const {
        return has_focus;
    }

    bool InitRenderTarget();

    /// Destroy the previous run's child_widget which should also destroy the child_window
    void ReleaseRenderTarget();

    void CaptureScreenshot(u32 res_scale, const QString& screenshot_path);

    std::pair<u32, u32> ScaleTouch(const QPointF pos) const;

public slots:

    void OnEmulationStarting(GameThread* emu_thread);
    void OnEmulationStopping();
    void OnFramebufferSizeChanged();

signals:
    /// Emitted when the window is closed
    void Closed();

    /**
     * Emitted when the guest first calls SwapBuffers. This is used to hide the loading screen
     */
    void FirstFrameDisplayed();

    /// Emitted on mouse activity. Used to signal that the mouse should be shown if it's hidden
    void MouseActivity();

private:
    void TouchBeginEvent(const QTouchEvent* event);
    void TouchUpdateEvent(const QTouchEvent* event);
    void TouchEndEvent();

    void OnMinimalClientAreaChangeRequest(std::pair<u32, u32> minimal_size) override;

#ifdef ENABLE_OPENGL
    bool InitializeOpenGL();
    bool LoadOpenGL();
#endif
#ifdef ENABLE_VULKAN
    void InitializeVulkan();
#endif

    QWidget* child_widget = nullptr;

    GameThread* emu_thread;
    Core::System& system;

    /// Main context that will be shared with all other contexts that are requested.
    /// If this is used in a shared context setting, then this should not be used directly, but
    /// should instead be shared from
    static std::unique_ptr<Frontend::GraphicsContext> main_context;

    /// Temporary storage of the screenshot taken
    QImage screenshot_image;
    QByteArray geometry;
    bool first_frame = false;
    bool has_focus = false;

protected:
    void showEvent(QShowEvent* event) override;
};

} // namespace ACNL
