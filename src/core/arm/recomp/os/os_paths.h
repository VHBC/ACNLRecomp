// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* Where the game's own things are on this PC or phone, as the launcher sets them up before a start: which mod
   folders are on, and where the town being played keeps its save. The recomp's own storage reads the game's files
   from these (os_storage.h); so does what else needs them (the villager chat's memory lies next to the save).

   Nothing here knows the emulator. Its file code asks here too, for the starts that still run on it. */

#pragma once

#include <string>
#include <utility>
#include <vector>
#include "common/common_types.h"

namespace Os::Paths {

/// The launcher's mod manager: the folders of the mods that are on for `program_id` (each with a trailing
/// separator, laid out like load/mods/<title>/: romfs/, romfs_ext/ and the asset folders below), in load order: a
/// later mod's files go over an earlier one's. They take the place of load/mods/<title>/ for that title.
void SetMods(u64 program_id, std::vector<std::string> folders);
/// The mod folders a title loads from, in load order: one entry, <user>/load/mods/<title>/, unless set above. An
/// update's title counts as its game's.
std::vector<std::string> Mods(u64 program_id);
/// The title whose mods a title uses: an update's is its game's.
u64 ModTitle(u64 program_id);

/// A mod's simple asset folders: {folder in the mod with a trailing separator, the directory of the game's data
/// its content is read as}. Custom furniture, clothing, villagers and animations: a piece is one folder dropped
/// into <mod>/Furniture/ and not deep inside <mod>/romfs/.
const std::vector<std::pair<std::string, std::string>>& AssetFolders();

/// The launcher's save library: the town being played. Its save data (a folder, with a trailing separator), its
/// format file, and its extra data folder (trailing separator). Empty: where a 3DS keeps them on its SD card.
void SetSave(const std::string& save_dir, const std::string& metadata, const std::string& extdata_dir);
const std::string& Save();
const std::string& SaveMetadata();
const std::string& ExtData();

} // namespace Os::Paths
