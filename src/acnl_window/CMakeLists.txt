set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)
set(CMAKE_INCLUDE_CURRENT_DIR ON)
set(CMAKE_MODULE_PATH ${CMAKE_MODULE_PATH} ${PROJECT_SOURCE_DIR}/CMakeModules)
if (POLICY CMP0071)
    cmake_policy(SET CMP0071 NEW)
endif()

add_library(acnl_window STATIC EXCLUDE_FROM_ALL
    acnl/app.cpp
    acnl/app.h
    acnl/chat_history.cpp
    acnl/chat_history.h
    acnl/chat_input.cpp
    acnl/chat_input.h
    acnl/game_menu.cpp
    acnl/game_menu.h
    acnl/hotkeys.cpp
    acnl/hotkeys.h
    acnl/instance.cpp
    acnl/instance.h
    acnl/game_builder.cpp
    acnl/game_builder.h
    acnl/launcher.cpp
    acnl/launcher.h
    acnl/loading.cpp
    acnl/loading.h
    acnl/loading.ui
    acnl/mod_manager.cpp
    acnl/mod_manager.h
    acnl/old_settings.cpp
    acnl/picture.cpp
    acnl/picture.h
    acnl/save_library.cpp
    acnl/save_library.h
    acnl/window_settings.cpp
    acnl/window_settings.h
    acnl/window.cpp
    acnl/window.h
    camera/camera_util.cpp
    camera/camera_util.h
    camera/desktop_viewfinder.cpp
    camera/desktop_viewfinder.h
    camera/still_image_camera.cpp
    camera/still_image_camera.h
    camera/qt_camera_base.cpp
    camera/qt_camera_base.h
    camera/qt_multimedia_camera.cpp
    camera/qt_multimedia_camera.h
    precompiled_headers.h
    qt_image_interface.cpp
    qt_image_interface.h
    util/graphics_device_info.cpp
    util/graphics_device_info.h
    util/util.cpp
    util/util.h
)

target_include_directories(acnl_window PUBLIC ${CMAKE_BINARY_DIR}/src)

if (APPLE)
  target_sources(acnl_window PUBLIC
    qt_swizzle.h
    qt_swizzle.mm
  )
endif()

file(GLOB_RECURSE ICONS ${PROJECT_SOURCE_DIR}/dist/icons/*)
file(GLOB_RECURSE THEMES ${PROJECT_SOURCE_DIR}/dist/qt_themes/*)

set(LANGUAGES)

target_sources(acnl_window
    PRIVATE
        ${ICONS}
        ${LANGUAGES}
        ${THEMES}
)

if (WIN32)
    target_link_libraries(acnl_window PRIVATE Qt6::EntryPointImplementation)
endif()

if(ENABLE_SDL2)
    target_link_libraries(acnl_window PRIVATE SDL2::SDL2)
    target_compile_definitions(acnl_window PRIVATE HAVE_SDL2)
endif()

create_target_directory_groups(acnl_window)

target_link_libraries(acnl_window PRIVATE acnl_audio acnl_common acnl_core acnl_input acnl_video)
target_link_libraries(acnl_window PUBLIC Boost::boost Qt6::Widgets)
target_link_libraries(acnl_window PRIVATE nihstro-headers Qt6::Multimedia Qt6::Concurrent)
target_link_libraries(acnl_window PRIVATE ${PLATFORM_LIBRARIES} Threads::Threads)

if (MINGW)
    target_link_libraries(acnl_window PRIVATE dwmapi)
endif()

if (ENABLE_OPENGL)
    target_link_libraries(acnl_window PRIVATE glad)
endif()

if (ENABLE_VULKAN)
    target_link_libraries(acnl_window PRIVATE vulkan-headers)
endif()

if (NOT WIN32)
    find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets)
    if(Qt6_VERSION VERSION_GREATER_EQUAL "6.10.0")
        set(QT_NO_PRIVATE_MODULE_WARNING ON)
        find_package(Qt6 REQUIRED COMPONENTS GuiPrivate)
        target_link_libraries(acnl_window PUBLIC Qt6::GuiPrivate)
    else()
        target_include_directories(acnl_window PRIVATE ${Qt6Gui_PRIVATE_INCLUDE_DIRS})
    endif()
endif()

if (APPLE)
    target_link_libraries(acnl_window PRIVATE Qt6::QDarwinCameraPermissionPlugin)
elseif (UNIX)
    target_link_libraries(acnl_window PUBLIC Qt6::DBus gamemode)
endif()

target_compile_definitions(acnl_window PRIVATE
    # Use QStringBuilder for string concatenation to reduce
    # the overall number of temporary strings created.
    -DQT_USE_QSTRINGBUILDER

    # Disable implicit type narrowing in signal/slot connect() calls.
    -DQT_NO_NARROWING_CONVERSIONS_IN_CONNECT

    # Disable unsafe overloads of QProcess' start() function.
    -DQT_NO_PROCESS_COMBINED_ARGUMENT_START

    # Disable implicit QString->QUrl conversions to enforce use of proper resolving functions.
    -DQT_NO_URL_CAST_FROM_STRING

    # Disable implicit conversions from/to C strings
    -DQT_NO_CAST_FROM_ASCII
    -DQT_NO_CAST_TO_ASCII
)

if (ENABLE_WEB_SERVICE)
    target_link_libraries(acnl_window PRIVATE web_service)
endif()

if (CITRA_USE_PRECOMPILED_HEADERS)
    target_precompile_headers(acnl_window PRIVATE precompiled_headers.h)
endif()
