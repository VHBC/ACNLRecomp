# The game's settings and the plain-text file they are kept in.
# (ACNL recomp: the project's own since 2026-11-21; it was the emulator's common/settings, its Qt settings reader
#  and the phone's ini reader.) Depends on nothing but headers, so every other library can use it.
add_library(acnl_settings STATIC
    settings.cpp
    settings.h
)

create_target_directory_groups(acnl_settings)
