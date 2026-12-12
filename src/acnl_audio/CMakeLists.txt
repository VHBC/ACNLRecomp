# The game's sound: the stand-in for the console's sound chip (its 24 voices, the mixers, the filters), the time
# stretcher and the way out to the speakers.
# (ACNL recomp: the project's own since 2026-11-21; it was the emulator's audio_core. Not carried over, as the game
#  has no use for them: the second sound chip emulation (teakra), the AAC decoder (faad2: the game never writes to
#  that pipe), the microphone inputs, the OpenAL and SDL outputs, the list of output kinds.)
if (NOT ENABLE_CUBEB)
    message(FATAL_ERROR "acnl_audio plays through cubeb: ENABLE_CUBEB has to be on")
endif()

add_library(acnl_audio STATIC EXCLUDE_FROM_ALL
    chip/common.h
    chip/effects.cpp
    chip/effects.h
    chip/filter.cpp
    chip/filter.h
    chip/mixers.cpp
    chip/mixers.h
    chip/shared_memory.h
    chip/source.cpp
    chip/source.h
    codec.cpp
    codec.h
    interpolate.cpp
    interpolate.h
    output.cpp
    output.h
    precompiled_headers.h
    sound_chip.cpp
    sound_chip.h
    time_stretch.cpp
    time_stretch.h
    types.h
)

create_target_directory_groups(acnl_audio)

target_link_libraries(acnl_audio PUBLIC acnl_common acnl_core)
target_link_libraries(acnl_audio PRIVATE SoundTouch cubeb)

if (CITRA_USE_PRECOMPILED_HEADERS)
    target_precompile_headers(acnl_audio PRIVATE precompiled_headers.h)
endif()
