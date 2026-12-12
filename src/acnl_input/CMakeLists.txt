# The player's input devices: the keyboard, controllers (SDL), keys as a stick or as touches, the mouse as tilt.
# (ACNL recomp: the project's own since 2026-11-21; it was the emulator's input_common.)
add_library(acnl_input STATIC EXCLUDE_FROM_ALL
    analog_from_button.cpp
    analog_from_button.h
    keyboard.cpp
    keyboard.h
    main.cpp
    main.h
    motion_emu.cpp
    motion_emu.h
    precompiled_headers.h
    touch_from_button.cpp
    touch_from_button.h
    sdl/sdl.cpp
    sdl/sdl.h
)

if(ENABLE_SDL2)
    target_sources(acnl_input PRIVATE
        sdl/sdl_impl.cpp
        sdl/sdl_joystick.cpp
        sdl/sdl_impl.h
    )
    target_link_libraries(acnl_input PRIVATE SDL2::SDL2)
    target_compile_definitions(acnl_input PRIVATE HAVE_SDL2)
endif()

create_target_directory_groups(acnl_input)
target_link_libraries(acnl_input PUBLIC acnl_core PRIVATE acnl_common ${Boost_LIBRARIES})

if (CITRA_USE_PRECOMPILED_HEADERS)
    target_precompile_headers(acnl_input PRIVATE precompiled_headers.h)
endif()
