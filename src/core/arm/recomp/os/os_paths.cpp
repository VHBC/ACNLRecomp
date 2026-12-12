// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include <fmt/format.h>
#include "common/file_util.h"
#include "core/arm/recomp/os/os_paths.h"

namespace Os::Paths {

namespace {

u64 managed_title = 0;
bool managed = false;
std::vector<std::string> managed_folders;
std::string save_dir, save_metadata, extdata_dir;

} // namespace

u64 ModTitle(u64 program_id) {
    constexpr u64 kUpdate = 0x0000000e'00000000;
    if ((program_id & 0x000000ff'00000000) == kUpdate) { // an update: its game's mods
        return program_id & ~kUpdate;
    }
    return program_id;
}

void SetMods(u64 program_id, std::vector<std::string> folders) {
    managed_title = ModTitle(program_id);
    managed_folders = std::move(folders);
    managed = true;
}

std::vector<std::string> Mods(u64 program_id) {
    if (managed && ModTitle(program_id) == managed_title) {
        return managed_folders;
    }
    return {fmt::format("{}mods/{:016X}/", FileUtil::GetUserPath(FileUtil::UserPath::LoadDir), ModTitle(program_id))};
}

const std::vector<std::pair<std::string, std::string>>& AssetFolders() {
    static const std::vector<std::pair<std::string, std::string>> folders = {
        {"Furniture/", "/Item/Model/Custom/"},
        {"Clothing/", "/Item/Model/Custom/"},
        {"Villagers/", "/Npc/Custom/"},
        {"Animations/", "/Vins/Anim/"},
    };
    return folders;
}

void SetSave(const std::string& save, const std::string& metadata, const std::string& extdata) {
    save_dir = save;
    save_metadata = metadata;
    extdata_dir = extdata;
}

const std::string& Save() {
    return save_dir;
}

const std::string& SaveMetadata() {
    return save_metadata;
}

const std::string& ExtData() {
    return extdata_dir;
}

} // namespace Os::Paths
