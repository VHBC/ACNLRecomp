// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <string>
#include <vector>
#include "common/common_types.h"

namespace Os::Console {

/// Where the console's settings file lies (what cfg:u answers from) and the file with its wireless address.
std::string SettingsPath();
std::string MacPath();

/// A console's settings file as a new 3DS has it: the system's default blocks, with a new console ID (the
/// emulator's settings service makes the same). Two calls give two different IDs.
std::vector<u8> NewSettings();
/// A new wireless address as "40:D2:8A:E7:56:9A", in one of the ranges a 3DS's addresses come from.
std::string NewMac();

/// On a first start, when there are none yet: makes the settings file and the address file. -> whether it made one.
bool EnsureSettings();
/// The player's console name in the settings file (as the emulator's settings service reads it; "" without one).
std::string Username();
/// The console ID's SHA-256 as hex, as the emulator's multiplayer rooms identify a console by.
std::string ConsoleIdHash();

// For the phone's system settings screen: the settings file changed in place (as the emulator's settings service did)
namespace Block {
constexpr u32 SoundOutputMode = 0x00070001, ConsoleId1 = 0x00090000, ConsoleId2 = 0x00090001, ConsoleId3 = 0x00090002,
              Username = 0x000A0000, Birthday = 0x000A0001, Language = 0x000A0002, CountryInfo = 0x000B0000,
              SystemSetupRequired = 0x00110000;
}
/// A block of the settings file as it is (empty: no file or no such block); one written in place (false: no file,
/// or no block of that number and size).
std::vector<u8> GetBlock(u32 block_id);
bool SetBlock(u32 block_id, const void* data, u32 size);
/// The subregion a country code goes with (the emulator's table), for the country block.
u8 DefaultSubregion(u8 country);
/// A new console ID in the settings file.
void NewConsoleId();
/// The wireless address ("40:D2:8A:E7:56:9A"; made on a first look) and a new one written.
std::string Mac();
void SetMac(const std::string& mac);
/// The play coins (the shared extra data's gamecoin.dat; 42 without one, as the emulator's default file).
u16 PlayCoins();
void SetPlayCoins(u16 coins);

} // namespace Os::Console
