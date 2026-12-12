// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The recomp's own storage (Os::Storage, os.h): where the game's files are. Every archive the game opens is one of:

     its own data            the RomFS image in its card image, with the mods laid over it (os_romfs.h), and the
                             icon, banner and logo next to its code
     its save                a folder
     extra data              a folder: the game's own (on the SD card, or with its save in the launcher's library),
                             the system's shared ones (play coins)
     the SD card             a folder
     the system's own data   the Mii parts, the bad word list, the shared font: small images that come with the
                             program (a console's own are not installed here)

   An archive it does not know is the fallback's (the emulator's storage), and the log says so. */

#pragma once

#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "core/arm/recomp/os/os.h"

namespace Os {

/// Where things are on the PC. Folders end with a separator.
struct StorageConfig {
    std::string rom_path;        ///< the game's card image
    std::string save_dir;        ///< the game's save
    std::string save_metadata;   ///< the file that notes what the save was formatted with
    std::string game_extdata;    ///< the game's own extra data when it is kept with the save ("": on the SD card)
    u32 game_extdata_id = 0x198E;
    std::string sd_extdata;      ///< extra data on the SD card: <this><high>/<low>/
    std::string nand_extdata;    ///< the system's shared extra data
    std::string sdmc_dir;        ///< the SD card
    std::string nand_titles;     ///< installed system titles: <this><high>/<low>/ (when one is there, the fallback reads it)
    std::string update_title;    ///< the game's installed update, if any (then the fallback serves the game's data)
    bool sd_card = true;
    /// The mods, in load order: a folder of replacement files, a folder of patches, and more folders of files each
    /// put at a directory of the game's data.
    struct Layer {
        std::string root;  ///< the mod's folder (a replacement icon, banner or logo may be in it)
        bool data = false; ///< whether it has any of the following
        std::string romfs, romfs_ext;
        std::vector<std::pair<std::string, std::string>> mounts;
    };
    std::vector<Layer> layers;
    /// One of the system's data archives that come with the program, by title ID (empty: there is none).
    std::function<std::vector<u8>(u32 high, u32 low)> system_data;
    /// Everything read from the game's data and the system's is read from the fallback too and compared (a test).
    bool check = false;
};

std::unique_ptr<Storage> MakeStorage(const StorageConfig& config, Storage& fallback);

/// One file of the game's data, whole, from the player's own copy of the game (mods laid over), by its path
/// ("/Bg/Data/idr_jmp.bin"), for the program's own code. false: no such file, or the own storage does not have the
/// game's data.
bool ReadGameFile(const std::string& path, std::vector<u8>* out);

/// Runs the same operations (files and folders made, written, read, listed, renamed, deleted; the wrong ones too)
/// on a scratch folder of the SD card, of the save and of the game's extra data through two storages, one after
/// the other, and compares what each answered. -> how many answers differ (each is logged)
u32 StorageSelfTest(Storage& reference, Storage& tested);

} // namespace Os
