add_library(acnl_core STATIC EXCLUDE_FROM_ALL
    3ds.h
    arm/arm_interface.h
    arm/exception_handler.cpp
    arm/exception_handler.h
    arm/recomp/arm_recomp.cpp
    arm/recomp/os/os.h
    arm/recomp/os/os_apt.cpp
    arm/recomp/os/os_parts.cpp
    arm/recomp/os/os_parts.h
    arm/recomp/os/os_boss.cpp
    arm/recomp/os/os_cam.cpp
    arm/recomp/os/os_cfg.cpp
    arm/recomp/os/os_clock.cpp
    arm/recomp/os/os_clock.h
    arm/recomp/os/os_mem.cpp
    arm/recomp/os/os_mem.h
    arm/recomp/os/os_console.cpp
    arm/recomp/os/os_console.h
    arm/recomp/os/os_cro.cpp
    arm/recomp/os/os_cro.h
    arm/recomp/os/os_disk.cpp
    arm/recomp/os/os_disk.h
    arm/recomp/os/os_dsp.cpp
    arm/recomp/os/os_fs.cpp
    arm/recomp/os/os_gsp.cpp
    arm/recomp/os/os_hid.cpp
    arm/recomp/os/os_host_input.h
    arm/recomp/os/os_ipc.h
    arm/recomp/os/os_keys.cpp
    arm/recomp/os/os_keys.h
    arm/recomp/os/os_kernel.cpp
    arm/recomp/os/os_kernel.h
    arm/recomp/os/os_ldr.cpp
    arm/recomp/os/os_lock.h
    arm/recomp/os/os_nfc.cpp
    arm/recomp/os/os_loader.cpp
    arm/recomp/os/os_srv.cpp
    arm/recomp/os/os_services.cpp
    arm/recomp/os/os_pages.cpp
    arm/recomp/os/os_paths.cpp
    arm/recomp/os/os_paths.h
    arm/recomp/os/os_regions.cpp
    arm/recomp/os/os_romfs.cpp
    arm/recomp/os/os_romfs.h
    arm/recomp/os/os_small.cpp
    arm/recomp/os/os_storage.cpp
    arm/recomp/os/os_storage.h
    arm/recomp/os/os_sysdata.cpp
    arm/recomp/os/os_sysdata.h
    arm/recomp/os/os_y2r.cpp
    arm/recomp/os/os_space.cpp
    arm/recomp/os_census.cpp
    arm/recomp/os_census.h
    arm/recomp/arm_recomp.h
    arm/recomp/native/designs.cpp
    arm/recomp/native/ftr_limit.cpp
    arm/recomp/native/glue.cpp
    arm/recomp/native/hfps.cpp
    arm/recomp/native/native.cpp
    arm/recomp/native/native.h
    arm/recomp/native/port.cpp
    arm/recomp/native/port.h
    arm/recomp/native/port_aichat.cpp
    arm/recomp/native/port_anim.cpp
    arm/recomp/native/port_balloon.cpp
    arm/recomp/native/port_buy.cpp
    arm/recomp/native/port_cave.cpp
    arm/recomp/native/port_design.cpp
    arm/recomp/native/port_dpages.cpp
    arm/recomp/native/port_fish.cpp
    arm/recomp/native/port_fpcam.cpp
    arm/recomp/native/port_items.cpp
    arm/recomp/native/port_kiss.cpp
    arm/recomp/native/port_custom_items.h
    arm/recomp/native/port_friend.cpp
    arm/recomp/native/port_ftrvram.cpp
    arm/recomp/native/port_game.h
    arm/recomp/native/port_interact.cpp
    arm/recomp/native/port_layer1.cpp
    arm/recomp/native/port_looks.cpp
    arm/recomp/native/port_main.cpp
    arm/recomp/native/port_modvars.cpp
    arm/recomp/native/port_npc_names.h
    arm/recomp/native/port_outdoor.cpp
    arm/recomp/native/port_pet.cpp
    arm/recomp/native/port_pet.h
    arm/recomp/native/port_kiss_data.h
    arm/recomp/native/port_pet_data.h
    arm/recomp/native/port_potting.cpp
    arm/recomp/native/port_sellbox.cpp
    arm/recomp/native/port_stones.cpp
    arm/recomp/native/port_under.cpp
    arm/recomp/native/port_vmenu_layout.h
    arm/recomp/native/port_villagers.cpp
    arm/recomp/native/port_vui.cpp
    arm/recomp/native/port_wear.cpp
    arm/recomp/native/sound.cpp
    arm/recomp/native/title.cpp
    arm/recomp/native/aichat_font.h
    arm/recomp/native/villager_chat.cpp
    arm/recomp/recomp.h
    arm/recomp/recomp_fiber.cpp
    arm/recomp/recomp_fiber.h
    arm/recomp/recomp_sampler.cpp
    arm/recomp/recomp_sampler.h
    arm/skyeye_common/arm_regformat.h
    arm/skyeye_common/vfp/asm_vfp.h
    core.cpp
    core.h
    global.h
    arm/recomp/os/os_default_keys.h
    types3ds/cam.h
    types3ds/dsp.h
    types3ds/gsp_command.h
    types3ds/gsp_framebuffer.h
    types3ds/gsp_interrupt.h
    types3ds/mii.cpp
    types3ds/mii.h
    types3ds/result.h
    types3ds/smdh.cpp
    types3ds/smdh.h
    frontend/camera/blank_camera.cpp
    frontend/camera/blank_camera.h
    frontend/camera/factory.cpp
    frontend/camera/factory.h
    frontend/camera/interface.cpp
    frontend/camera/interface.h
    frontend/emu_window.cpp
    frontend/emu_window.h
    frontend/framebuffer_layout.cpp
    frontend/framebuffer_layout.h
    frontend/image_interface.cpp
    frontend/image_interface.h
    perf_stats.cpp
    perf_stats.h
    precompiled_headers.h
)

create_target_directory_groups(acnl_core)

# The mod's C code ported to C++ (arm/recomp/native/port*.cpp) reads the game's memory through its own struct types
file(GLOB ACNL_PORT_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/arm/recomp/native/port*.cpp")
set_source_files_properties(${ACNL_PORT_SOURCES} PROPERTIES COMPILE_OPTIONS "-fno-strict-aliasing;-ffp-contract=off")

target_link_libraries(acnl_core PUBLIC acnl_common PRIVATE acnl_audio acnl_video)

# The game's code recompiled to C (the ACNL recomp project's recomp/gen_all.py), linked into the core for ARM_Recomp.
# Without it a stub: ARM_Recomp then finds nothing that matches the loaded game and the JIT runs everything.
set(ACNL_RECOMP_GEN_DIR "" CACHE PATH "Directory of gen_all.py's output")
# The program as it is handed out: no game in it. The player's computer builds the game's code from their own game
# file into acnl_game.dll (builder/build_game.py; arm/recomp/recomp_game.h), which the program loads.
option(ACNL_GAME_DLL "Build without the game's code: it comes from acnl_game.dll, made by the builder" OFF)
set(ACNL_RECOMP_DIR "${PROJECT_SOURCE_DIR}/../recomp" CACHE PATH "The recompiler (recomp/ of the ACNL recomp project)")
set(ACNL_RECOMP_FUNCS "${PROJECT_SOURCE_DIR}/../work/funcs_main.tsv" CACHE FILEPATH "The recompiler's function list")
target_sources(acnl_core PRIVATE arm/recomp/recomp_game_host.cpp arm/recomp/recomp_game_host.h arm/recomp/recomp_game.h)
if (ACNL_GAME_DLL)
    if (ACNL_RECOMP_GEN_DIR)
        message(FATAL_ERROR "ACNL_GAME_DLL and ACNL_RECOMP_GEN_DIR: one or the other")
    endif()
    # The stamp a library must carry: from everything that decides what the builder makes (builder/build_game.py
    # works it out the same way: STAMP_FILES there, in this order)
    set(ACNL_GAME_STAMP_FILES
        "${ACNL_RECOMP_DIR}/armrecomp.py" "${ACNL_RECOMP_DIR}/discover.py" "${ACNL_RECOMP_DIR}/cro.py"
        "${ACNL_RECOMP_DIR}/gen_all.py" "${ACNL_RECOMP_DIR}/hooks.txt" "${ACNL_RECOMP_DIR}/patches.txt"
        "${ACNL_RECOMP_DIR}/jit_seen.txt" "${ACNL_RECOMP_FUNCS}"
        "${CMAKE_CURRENT_SOURCE_DIR}/arm/recomp/recomp.h" "${CMAKE_CURRENT_SOURCE_DIR}/arm/recomp/recomp_game.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/arm/recomp/recomp_game_dll.c")
    set(stamp_text "")
    foreach(f IN LISTS ACNL_GAME_STAMP_FILES)
        if (NOT EXISTS "${f}")
            message(FATAL_ERROR "ACNL_GAME_DLL: ${f} is missing")
        endif()
        get_filename_component(name "${f}" NAME)
        file(SHA256 "${f}" hash)
        string(APPEND stamp_text "${name}\n${hash}\n")
    endforeach()
    string(SHA256 stamp_hash "${stamp_text}")
    string(SUBSTRING "${stamp_hash}" 0 16 ACNL_GAME_STAMP)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${ACNL_GAME_STAMP_FILES})
    message(STATUS "ACNL_GAME_DLL: the game's code comes from acnl_game.dll, stamp ${ACNL_GAME_STAMP}")
    target_compile_definitions(acnl_core PUBLIC ACNL_GAME_DLL ACNL_GAME_STAMP="${ACNL_GAME_STAMP}")
    file(WRITE "${CMAKE_BINARY_DIR}/acnl_game_stamp.txt" "${ACNL_GAME_STAMP}")
endif()
if (ACNL_GAME_DLL)
    set(ACNL_RECOMP_SOURCES)
elseif (ACNL_RECOMP_GEN_DIR)
    file(GLOB ACNL_RECOMP_SOURCES CONFIGURE_DEPENDS "${ACNL_RECOMP_GEN_DIR}/recomp_*.c")
else()
    set(ACNL_RECOMP_SOURCES arm/recomp/recomp_stub.c)
endif()
if (NOT ACNL_GAME_DLL)
add_library(acnl_recomp OBJECT ${ACNL_RECOMP_SOURCES})
target_include_directories(acnl_recomp PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/arm/recomp)
target_compile_definitions(acnl_recomp PRIVATE RECOMP_FASTMEM)
# -g0 and -fno-lto: with debug info, and as ThinLTO bitcode (the release build's default), the ~200 MB of generated C
# was compiled again at every link, most of an hour each. No stack protector / clash checks in 41k small functions.
target_compile_options(acnl_recomp PRIVATE -O1 -g0 -fno-lto -fno-stack-protector -fno-stack-clash-protection
                       -frounding-math -ffp-contract=off -fno-strict-aliasing -w)
target_sources(acnl_core PRIVATE $<TARGET_OBJECTS:acnl_recomp>)
endif()

target_link_libraries(acnl_core PRIVATE Boost::boost Boost::serialization Boost::iostreams httplib)
target_link_libraries(acnl_core PUBLIC dds-ktx PRIVATE cryptopp fmt lodepng open_source_archives)
target_link_libraries(acnl_core PRIVATE libzip::zip json-headers)

if (ENABLE_WEB_SERVICE)
    target_link_libraries(acnl_core PRIVATE web_service)
endif()

if (CITRA_USE_PRECOMPILED_HEADERS)
    target_precompile_headers(acnl_core PRIVATE precompiled_headers.h)
endif()
