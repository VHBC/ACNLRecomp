// Copyright 2014-2026 Citra Emulator Project / Azahar Emulator Project / 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// The program with its window (app.h): Qt set up the way the emulator's front end set it up (its last function,
// citra_qt.cpp's LaunchQtFrontend), and the game's own window in place of the emulator's main window.

#include <algorithm>
#include <clocale>
#include <cmath>
#include <memory>
#include <QApplication>
#include <QGuiApplication>
#include <QMessageBox>
#include <QRect>
#include <QScreen>
#include "acnl_window/acnl/app.h"
#include "acnl_window/acnl/instance.h"
#include "acnl_window/acnl/window.h"
#include "acnl_window/qt_image_interface.h"
#include "common/file_util.h"
#include "common/microprofile.h"
#include "common/scope_exit.h"
#include "core/core.h"
#ifdef __APPLE__
#include "acnl_window/qt_swizzle.h"
#include "common/apple_authorization.h"
#endif

namespace {

Qt::HighDpiScaleFactorRoundingPolicy GetHighDpiRoundingPolicy() {
#ifdef _WIN32
    // For Windows, we want to avoid scaling artifacts on fractional scaling ratios.
    // This is done by setting the optimal scaling policy for the primary screen.

    // Create a temporary QApplication.
    int temp_argc = 0;
    char** temp_argv = nullptr;
    QApplication temp{temp_argc, temp_argv};

    // Get the current screen geometry.
    const QScreen* primary_screen = QGuiApplication::primaryScreen();
    if (!primary_screen) {
        return Qt::HighDpiScaleFactorRoundingPolicy::PassThrough;
    }

    const QRect screen_rect = primary_screen->geometry();
    const qreal real_ratio = primary_screen->devicePixelRatio();
    const qreal real_width = std::trunc(screen_rect.width() * real_ratio);
    const qreal real_height = std::trunc(screen_rect.height() * real_ratio);

    // Recommended minimum width and height for proper window fit.
    // Any screen with a lower resolution than this will still have a scale of 1.
    constexpr qreal minimum_width = 1350.0;
    constexpr qreal minimum_height = 900.0;

    const qreal width_ratio = std::max(1.0, real_width / minimum_width);
    const qreal height_ratio = std::max(1.0, real_height / minimum_height);

    // Get the lower of the 2 ratios and truncate, this is the maximum integer scale.
    const qreal max_ratio = std::trunc(std::min(width_ratio, height_ratio));

    if (max_ratio > real_ratio) {
        return Qt::HighDpiScaleFactorRoundingPolicy::Round;
    } else {
        return Qt::HighDpiScaleFactorRoundingPolicy::Floor;
    }
#else
    // Other OSes should be better than Windows at fractional scaling.
    return Qt::HighDpiScaleFactorRoundingPolicy::PassThrough;
#endif
}

} // namespace

int LaunchQtFrontend(int argc, char* argv[]) {
#ifdef __APPLE__
    // Ensure that the linker doesn't optimize qt_swizzle.mm out of existence.
    QtSwizzle::Dummy();
#endif

#if MICROPROFILE_ENABLED
    MicroProfileOnThreadCreate("Frontend");
    SCOPE_EXIT({ MicroProfileShutdown(); });
#endif

    // (The names Qt files its own settings under: kept as they were, so nothing Qt stored moves.)
    QCoreApplication::setOrganizationName(QStringLiteral("ACNL Recomp"));
    QCoreApplication::setOrganizationDomain(QStringLiteral("acnl.recomp.local"));
    QCoreApplication::setApplicationName(QStringLiteral("ACNL Recomp"));
    QGuiApplication::setDesktopFileName(QStringLiteral("local.acnl.recomp"));

    const auto rounding_policy = GetHighDpiRoundingPolicy();
    QApplication::setHighDpiScaleFactorRoundingPolicy(rounding_policy);

#ifdef __APPLE__
    auto bundle_dir = FileUtil::GetBundleDirectory();
    if (bundle_dir) {
        FileUtil::SetCurrentDir(bundle_dir.value() + "..");
    }
#endif

#ifdef ENABLE_OPENGL
    QCoreApplication::setAttribute(Qt::AA_DontCheckOpenGLContextThreadAffinity);
    QCoreApplication::setAttribute(Qt::AA_ShareOpenGLContexts);
#endif

    QApplication app(argc, argv);

    // One program at a time per user folder (instance.h)
    if (!ACNL::TakeInstanceLock(FileUtil::GetUserPath(FileUtil::UserPath::UserDir))) {
        QMessageBox::information(nullptr, QStringLiteral("Animal Crossing: New Leaf"),
                                 QStringLiteral("The game is already open."));
        return 0;
    }

    // Required when using .qrc resources from within a static library: the themes (the window's style sheets
    // and icons, the launcher's leaf among them).
    Q_INIT_RESOURCE(theme_colorful);
    Q_INIT_RESOURCE(theme_colorful_dark);
    Q_INIT_RESOURCE(theme_colorful_midnight_blue);
    Q_INIT_RESOURCE(theme_default);
    Q_INIT_RESOURCE(theme_qdarkstyle);
    Q_INIT_RESOURCE(theme_qdarkstyle_midnight_blue);

    // Qt changes the locale and causes issues in float conversion using std::to_string() when
    // generating shaders
    setlocale(LC_ALL, "C");

    auto& system{Core::System::GetInstance()};

    // Register Qt image interface
    system.RegisterImageInterface(std::make_shared<QtImageInterface>());

    ACNL::Window window(system);

#ifdef __APPLE__
    // Register microphone permission check.
    system.RegisterMicPermissionCheck(&AppleAuthorization::CheckAuthorizationForMicrophone);
#endif

    QObject::connect(&app, &QGuiApplication::applicationStateChanged, &window, &ACNL::Window::OnAppFocusStateChanged);

    // Process any pending events before executing the app (prevents freeze-on-boot on macOS)
    app.processEvents();

    return app.exec();
}
