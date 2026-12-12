// Copyright 2014-2026 Citra Emulator Project / Azahar Emulator Project / 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// The console's settings file on a first start (os_console.h): the emulator's settings service's own way of
// making it (hle/service/cfg: cfg_defaults.cpp's default blocks, Module::FormatConfig, CreateConfigBlock,
// GenerateConsoleUniqueId, GenerateRandomMAC), as it is.

#include <array>
#include <cstring>
#include <string_view>
#include <unordered_map>
#include <cryptopp/osrng.h>
#include <cryptopp/sha.h>
#include <fmt/ranges.h>
#include <fmt/format.h>
#include "common/common_funcs.h"
#include "common/file_util.h"
#include "common/logging/log.h"
#include "common/string_util.h"
#include "common/swap.h"
#include "core/arm/recomp/os/os_console.h"

namespace Os::Console {

namespace {

// ---- the blocks (hle/service/cfg/cfg.h) ----
enum ConfigBlockID {
    UserTimeOffsetBlockID = 0x00030001,
    BacklightControlsBlockID = 0x00050001,
    StereoCameraSettingsBlockID = 0x00050005,
    BacklightControlNew3dsBlockID = 0x00050009,
    SoundOutputModeBlockID = 0x00070001,
    ConsoleUniqueID1BlockID = 0x00090000,
    ConsoleUniqueID2BlockID = 0x00090001,
    ConsoleUniqueID3BlockID = 0x00090002,
    UsernameBlockID = 0x000A0000,
    BirthdayBlockID = 0x000A0001,
    LanguageBlockID = 0x000A0002,
    CountryInfoBlockID = 0x000B0000,
    CountryNameBlockID = 0x000B0001,
    StateNameBlockID = 0x000B0002,
    LatitudeLongitudeBlockID = 0x000B0003,
    RestrictedPhotoExchangeBlockID = 0x000C0000,
    CoppacsRestrictionBlockID = 0x000C0001,
    ParentalRestrictionEmailBlockID = 0x000C0002,
    EULAVersionBlockID = 0x000D0000,
    Unknown_0x000E0000 = 0x000E0000,
    ConsoleModelBlockID = 0x000F0004,
    XDeviceTokenBlockID = 0x000F0006,
    SystemSetupRequiredBlockID = 0x00110000,
    DebugModeBlockID = 0x00130000,
    ClockSequenceBlockID = 0x00150000,
    ServerType = 0x00150002,
    Unknown_0x00160000 = 0x00160000,
    MiiverseAccessKeyBlockID = 0x00170000,
};

enum SystemModel { NEW_NINTENDO_3DS_XL = 4 };
enum SystemLanguage { LANGUAGE_EN = 1 };
enum SoundOutputMode { SOUND_STEREO = 1 };

struct EULAVersion {
    u8 minor{};
    u8 major{};
    INSERT_PADDING_BYTES(2);
};
static_assert(sizeof(EULAVersion) == 4);

struct UsernameBlock {
    /// Exactly 20 bytes long, padded with zeros at the end if necessary
    std::array<char16_t, 10> username{};
    u32 zero{};
    u32 ng_word{};
};
static_assert(sizeof(UsernameBlock) == 0x1C);

struct BirthdayBlock {
    u8 month{}; ///< The month of the birthday
    u8 day{};   ///< The day of the birthday
};
static_assert(sizeof(BirthdayBlock) == 2);

struct ConsoleModelInfo {
    u8 model{};                  ///< The console model (3DS, 2DS, etc)
    std::array<u8, 3> unknown{}; ///< Unknown data
};
static_assert(sizeof(ConsoleModelInfo) == 4);

struct ConsoleCountryInfo {
    std::array<u8, 2> unknown{}; ///< Unknown data
    u8 state_code{};             ///< The state or province code.
    u8 country_code{};           ///< The country code of the console
};
static_assert(sizeof(ConsoleCountryInfo) == 4);

struct BacklightControls {
    u8 power_saving_enabled{}; ///< Whether power saving mode is enabled.
    u8 brightness_level{};     ///< The configured brightness level.
};
static_assert(sizeof(BacklightControls) == 2);

struct New3dsBacklightControls {
    std::array<u8, 4> unknown_1{}; ///< Unknown data
    u8 auto_brightness_enabled{};  ///< Whether auto brightness is enabled.
    std::array<u8, 3> unknown_2{}; ///< Unknown data
};
static_assert(sizeof(New3dsBacklightControls) == 8);

/// Access control flags for config blocks
enum class AccessFlag : u16 {
    UserRead = 1 << 1,    ///< Readable by user applications (cfg:u)
    SystemWrite = 1 << 2, ///< Writable by system applications and services (cfg:s / cfg:i)
    SystemRead = 1 << 3,  ///< Readable by system applications and services (cfg:s / cfg:i)

    // Commonly used combinations for convenience
    System = SystemRead | SystemWrite,
    Global = UserRead | SystemRead | SystemWrite,
};

// ---- the file (hle/service/cfg/cfg.cpp) ----
constexpr u32 CONFIG_SAVEFILE_SIZE = 0x8000;
constexpr u32 CONFIG_FILE_MAX_BLOCK_ENTRIES = 1479;

/// Block header in the config savedata file
struct SaveConfigBlockEntry {
    u32 block_id;       ///< The id of the current block
    u32 offset_or_data; ///< This is the absolute offset to the block data if the size is greater
                        /// than 4 bytes, otherwise it contains the data itself
    u16 size;                ///< The size of the block
    AccessFlag access_flags; ///< The access control flags of the block
};

/// The header of the config savedata file, contains information about the blocks in the file
struct SaveFileConfig {
    u16 total_entries;       ///< The total number of set entries in the config file
    u16 data_entries_offset; ///< The offset where the data for the blocks start, this is hardcoded
                             /// to 0x455C as per hardware
    SaveConfigBlockEntry block_entries[CONFIG_FILE_MAX_BLOCK_ENTRIES]; ///< The block headers
    u32 unknown; ///< This field is unknown, possibly padding, 0 has been observed in hardware
};
static_assert(sizeof(SaveFileConfig) == 0x455C);

// ---- the default blocks (hle/service/cfg/cfg_defaults.cpp) ----
struct ConfigBlockDefaults {
    AccessFlag access_flags;
    const u8* data;
    std::size_t size;

    ConfigBlockDefaults(AccessFlag access_flags_, const void* data_, std::size_t size_)
        : access_flags(access_flags_), data(reinterpret_cast<const u8*>(data_)), size(size_) {}
};

constexpr std::size_t NUM_LOCATION_NAMES = 0x10;
constexpr std::size_t LOCATION_NAME_SIZE = 0x40;
constexpr auto MakeLocationNames(std::u16string_view input) {
    std::array<std::array<u16_le, LOCATION_NAME_SIZE>, NUM_LOCATION_NAMES> out{};
    for (std::size_t i = 0; i < NUM_LOCATION_NAMES; ++i) {
        std::copy(input.cbegin(), input.cend(), out[i].data());
    }
    return out;
}

constexpr u8 UNITED_STATES_COUNTRY_ID = 49;
constexpr u8 WASHINGTON_DC_STATE_ID = 2;

constexpr u64_le DEFAULT_USER_TIME_OFFSET = 0;
constexpr BacklightControls DEFAULT_BACKLIGHT_CONTROLS{0, 2};
/**
 * TODO(Subv): Find out what this actually is, these values fix some NaN uniforms in some games,
 * for example Nintendo Zone
 * Thanks Normmatt for providing this information
 */
constexpr std::array<float, 8> DEFAULT_STEREO_CAMERA_SETTINGS = {
    62.0f, 289.0f, 76.80000305175781f, 46.08000183105469f,
    10.0f, 5.0f,   55.58000183105469f, 21.56999969482422f,
};
constexpr New3dsBacklightControls DEFAULT_NEW_3DS_BACKLIGHT_CONTROLS{{0, 0, 0, 0}, 0, {0, 0, 0}};
constexpr u8 DEFAULT_SOUND_OUTPUT_MODE = SOUND_STEREO;
// NOTE: These two are placeholders. They are randomly generated elsewhere, rather than using fixed
// constants.
constexpr u64_le DEFAULT_CONSOLE_ID = 0;
constexpr u32_le DEFAULT_CONSOLE_RANDOM_NUMBER = 0;
constexpr UsernameBlock DEFAULT_USERNAME{{u"AZAHAR"}, 0, 0};
constexpr BirthdayBlock DEFAULT_BIRTHDAY{11, 7}; // November 7th, 2024
constexpr u8 DEFAULT_LANGUAGE = LANGUAGE_EN;
constexpr ConsoleCountryInfo DEFAULT_COUNTRY_INFO{
    {0, 0}, WASHINGTON_DC_STATE_ID, UNITED_STATES_COUNTRY_ID};
constexpr std::array<std::array<u16_le, LOCATION_NAME_SIZE>, NUM_LOCATION_NAMES>
    DEFAULT_COUNTRY_NAMES = MakeLocationNames(u"United States");
constexpr std::array<std::array<u16_le, LOCATION_NAME_SIZE>, NUM_LOCATION_NAMES>
    DEFAULT_STATE_NAMES = MakeLocationNames(u"Washington DC");
constexpr u32_le DEFAULT_LATITUDE_LONGITUDE = 0;
constexpr std::array<u8, 0xC0> DEFAULT_RESTRICTED_PHOTO_EXCHANGE_SETTINGS = {};
constexpr std::array<u8, 0x14> DEFAULT_COPPACS_RESTRICTION_SETTINGS = {};
constexpr std::array<u8, 0x200> DEFAULT_PARENTAL_RESTRICTION_EMAIL = {};
constexpr EULAVersion DEFAULT_EULA_VERSION{0x7F, 0x7F};
constexpr u8 DEFAULT_0x000E0000_DATA = 0;
constexpr ConsoleModelInfo DEFAULT_CONSOLE_MODEL{NEW_NINTENDO_3DS_XL, {0, 0, 0}};
constexpr std::array<u8, 0x28> DEFAULT_X_DEVICE_TOKEN = {};
constexpr u32_le DEFAULT_SYSTEM_SETUP_REQUIRED_FLAG = 1;
constexpr u32_le DEFAULT_DEBUG_MODE_FLAG = 0;
constexpr u32_le DEFAULT_CLOCK_SEQUENCE = 0;
constexpr const char DEFAULT_SERVER_TYPE[4] = {'L', '1', '\0', '\0'};
constexpr u32_le DEFAULT_0x00160000_DATA = 0;
constexpr u32_le DEFAULT_MIIVERSE_ACCESS_KEY = 0;

// (an unordered map keyed the same way as the emulator's: the blocks come out of it in the same order)
const std::unordered_map<ConfigBlockID, ConfigBlockDefaults> DEFAULT_CONFIG_BLOCKS = {
    {UserTimeOffsetBlockID,
     {AccessFlag::Global, &DEFAULT_USER_TIME_OFFSET, sizeof(DEFAULT_USER_TIME_OFFSET)}},
    {BacklightControlsBlockID,
     {AccessFlag::System, &DEFAULT_BACKLIGHT_CONTROLS, sizeof(DEFAULT_BACKLIGHT_CONTROLS)}},
    {StereoCameraSettingsBlockID,
     {AccessFlag::Global, &DEFAULT_STEREO_CAMERA_SETTINGS, sizeof(DEFAULT_STEREO_CAMERA_SETTINGS)}},
    {BacklightControlNew3dsBlockID,
     {AccessFlag::System, &DEFAULT_NEW_3DS_BACKLIGHT_CONTROLS,
      sizeof(DEFAULT_NEW_3DS_BACKLIGHT_CONTROLS)}},
    {SoundOutputModeBlockID,
     {AccessFlag::Global, &DEFAULT_SOUND_OUTPUT_MODE, sizeof(DEFAULT_SOUND_OUTPUT_MODE)}},
    {ConsoleUniqueID1BlockID,
     {AccessFlag::Global, &DEFAULT_CONSOLE_ID, sizeof(DEFAULT_CONSOLE_ID)}},
    {ConsoleUniqueID2BlockID,
     {AccessFlag::Global, &DEFAULT_CONSOLE_ID, sizeof(DEFAULT_CONSOLE_ID)}},
    {ConsoleUniqueID3BlockID,
     {AccessFlag::Global, &DEFAULT_CONSOLE_RANDOM_NUMBER, sizeof(DEFAULT_CONSOLE_RANDOM_NUMBER)}},
    {UsernameBlockID, {AccessFlag::Global, &DEFAULT_USERNAME, sizeof(DEFAULT_USERNAME)}},
    {BirthdayBlockID, {AccessFlag::Global, &DEFAULT_BIRTHDAY, sizeof(DEFAULT_BIRTHDAY)}},
    {LanguageBlockID, {AccessFlag::Global, &DEFAULT_LANGUAGE, sizeof(DEFAULT_LANGUAGE)}},
    {CountryInfoBlockID, {AccessFlag::Global, &DEFAULT_COUNTRY_INFO, sizeof(DEFAULT_COUNTRY_INFO)}},
    {CountryNameBlockID,
     {AccessFlag::Global, &DEFAULT_COUNTRY_NAMES, sizeof(DEFAULT_COUNTRY_NAMES)}},
    {StateNameBlockID, {AccessFlag::Global, &DEFAULT_STATE_NAMES, sizeof(DEFAULT_STATE_NAMES)}},
    {LatitudeLongitudeBlockID,
     {AccessFlag::Global, &DEFAULT_LATITUDE_LONGITUDE, sizeof(DEFAULT_LATITUDE_LONGITUDE)}},
    {RestrictedPhotoExchangeBlockID,
     {AccessFlag::Global, &DEFAULT_RESTRICTED_PHOTO_EXCHANGE_SETTINGS,
      sizeof(DEFAULT_RESTRICTED_PHOTO_EXCHANGE_SETTINGS)}},
    {CoppacsRestrictionBlockID,
     {AccessFlag::Global, &DEFAULT_COPPACS_RESTRICTION_SETTINGS,
      sizeof(DEFAULT_COPPACS_RESTRICTION_SETTINGS)}},
    {ParentalRestrictionEmailBlockID,
     {AccessFlag::Global, &DEFAULT_PARENTAL_RESTRICTION_EMAIL,
      sizeof(DEFAULT_PARENTAL_RESTRICTION_EMAIL)}},
    {EULAVersionBlockID, {AccessFlag::Global, &DEFAULT_EULA_VERSION, sizeof(DEFAULT_EULA_VERSION)}},
    {Unknown_0x000E0000,
     {AccessFlag::Global, &DEFAULT_0x000E0000_DATA, sizeof(DEFAULT_0x000E0000_DATA)}},
    {ConsoleModelBlockID,
     {AccessFlag::System, &DEFAULT_CONSOLE_MODEL, sizeof(DEFAULT_CONSOLE_MODEL)}},
    {XDeviceTokenBlockID,
     {AccessFlag::System, &DEFAULT_X_DEVICE_TOKEN, sizeof(DEFAULT_X_DEVICE_TOKEN)}},
    {SystemSetupRequiredBlockID,
     {AccessFlag::System, &DEFAULT_SYSTEM_SETUP_REQUIRED_FLAG,
      sizeof(DEFAULT_SYSTEM_SETUP_REQUIRED_FLAG)}},
    {DebugModeBlockID,
     {AccessFlag::Global, &DEFAULT_DEBUG_MODE_FLAG, sizeof(DEFAULT_DEBUG_MODE_FLAG)}},
    {ClockSequenceBlockID,
     {AccessFlag::System, &DEFAULT_CLOCK_SEQUENCE, sizeof(DEFAULT_CLOCK_SEQUENCE)}},
    {ServerType, {AccessFlag::Global, DEFAULT_SERVER_TYPE, sizeof(DEFAULT_SERVER_TYPE)}},
    {Unknown_0x00160000,
     {AccessFlag::Global, &DEFAULT_0x00160000_DATA, sizeof(DEFAULT_0x00160000_DATA)}},
    {MiiverseAccessKeyBlockID,
     {AccessFlag::Global, &DEFAULT_MIIVERSE_ACCESS_KEY, sizeof(DEFAULT_MIIVERSE_ACCESS_KEY)}},
};

// ---- building the file (hle/service/cfg/cfg.cpp: CreateConfigBlock, SetConfigBlock) ----
void CreateConfigBlock(std::vector<u8>& buffer, u32 block_id, u16 size, AccessFlag access_flags, const void* data) {
    SaveFileConfig* config = reinterpret_cast<SaveFileConfig*>(buffer.data());
    if (config->total_entries >= CONFIG_FILE_MAX_BLOCK_ENTRIES) {
        return;
    }

    // Insert the block header with offset 0 for now
    config->block_entries[config->total_entries] = {block_id, 0, size, access_flags};
    if (size > 4) {
        u32 offset = config->data_entries_offset;
        // Perform a search to locate the next offset for the new data
        // use the offset and size of the previous block to determine the new position
        for (int i = config->total_entries - 1; i >= 0; --i) {
            // Ignore the blocks that don't have a separate data offset
            if (config->block_entries[i].size > 4) {
                offset = config->block_entries[i].offset_or_data + config->block_entries[i].size;
                break;
            }
        }

        config->block_entries[config->total_entries].offset_or_data = offset;

        // Write the data at the new offset
        std::memcpy(&buffer[offset], data, size);
    } else {
        // The offset_or_data field in the header contains the data itself if it's 4 bytes or less
        std::memcpy(&config->block_entries[config->total_entries].offset_or_data, data, size);
    }

    ++config->total_entries;
}

void SetConfigBlock(std::vector<u8>& buffer, u32 block_id, u32 size, const void* input) {
    SaveFileConfig* config = reinterpret_cast<SaveFileConfig*>(buffer.data());
    for (u32 i = 0; i < config->total_entries; i++) {
        SaveConfigBlockEntry& entry = config->block_entries[i];
        if (entry.block_id != block_id || entry.size != size) {
            continue;
        }
        if (size > 4) {
            std::memcpy(&buffer[entry.offset_or_data], input, size);
        } else {
            std::memcpy(&entry.offset_or_data, input, size);
        }
        return;
    }
}

std::string MacToString(u64 mac) {
    return fmt::format("{:02X}:{:02X}:{:02X}:{:02X}:{:02X}:{:02X}", (mac >> (5 * 8)) & 0xFF, (mac >> (4 * 8)) & 0xFF,
                       (mac >> (3 * 8)) & 0xFF, (mac >> (2 * 8)) & 0xFF, (mac >> (1 * 8)) & 0xFF, (mac >> (0 * 8)) & 0xFF);
}

} // namespace

std::string SettingsPath() {
    return FileUtil::GetUserPath(FileUtil::UserPath::NANDDir) +
           "data/00000000000000000000000000000000/sysdata/00010017/00000000/config";
}

std::string MacPath() {
    return FileUtil::GetUserPath(FileUtil::UserPath::SysDataDir) + "/mac.txt";
}

std::vector<u8> NewSettings() {
    std::vector<u8> buffer(CONFIG_SAVEFILE_SIZE, 0);
    // Create the header
    SaveFileConfig* config = reinterpret_cast<SaveFileConfig*>(buffer.data());
    // This value is hardcoded, taken from 3dbrew, verified by hardware, it's always the same value
    config->data_entries_offset = 0x455C;

    // Fill the config with default block data.
    for (const auto& [id, block] : DEFAULT_CONFIG_BLOCKS) {
        CreateConfigBlock(buffer, id, static_cast<u16>(block.size), block.access_flags, block.data);
    }

    // Generate a new console unique ID. (The emulator takes the low part from the console's friend code seed
    // when the console's own files are there; without them, as here, it is random.)
    CryptoPP::AutoSeededRandomPool rng;
    const u32 random_number = rng.GenerateWord32(0, 0xFFFF);
    u64_le local_friend_code_seed;
    rng.GenerateBlock(reinterpret_cast<CryptoPP::byte*>(&local_friend_code_seed), sizeof(local_friend_code_seed));
    const u64 console_id = (local_friend_code_seed & 0x3FFFFFFFF) | (static_cast<u64>(random_number) << 48);

    const u64_le console_id_le = console_id;
    SetConfigBlock(buffer, ConsoleUniqueID1BlockID, sizeof(console_id_le), &console_id_le);
    SetConfigBlock(buffer, ConsoleUniqueID2BlockID, sizeof(console_id_le), &console_id_le);
    const u32_le random_number_le = random_number;
    SetConfigBlock(buffer, ConsoleUniqueID3BlockID, sizeof(random_number_le), &random_number_le);
    return buffer;
}

std::string NewMac() {
    static const std::array<std::pair<u64, u64>, 16> ranges = {{
        {0x182A7B000000ULL, 0x182A7BFFFFFFULL},
        {0x2C10C1000000ULL, 0x2C10C1FFFFFFULL},
        {0x342FBD000000ULL, 0x342FBDFFFFFFULL},
        {0x34AF2C000000ULL, 0x34AF2CFFFFFFULL},
        {0x40D28A000000ULL, 0x40D28AFFFFFFULL},
        {0x40F407000000ULL, 0x40F407FFFFFFULL},
        {0x48A5E7000000ULL, 0x48A5E7FFFFFFULL},
        {0x582F40000000ULL, 0x582F40FFFFFFULL},
        {0x68BD13000000ULL, 0x68BD13FFFFFFULL},
        {0x58BDA3000000ULL, 0x58BDA3FFFFFFULL},
        {0x5C521E000000ULL, 0x5C521EFFFFFFULL},
        {0x606BFF000000ULL, 0x606BFFFFFFFFULL},
        {0x64B5C6000000ULL, 0x64B5C6FFFFFFULL},
        {0x78A2A0000000ULL, 0x78A2A0FFFFFFULL},
        {0x7CBB8A000000ULL, 0x7CBB8AFFFFFFULL},
        {0x8CCDE8000000ULL, 0x8CCDE8FFFFFFULL},
    }};
    CryptoPP::AutoSeededRandomPool rng;
    const auto& range = ranges[rng.GenerateWord32(0, static_cast<CryptoPP::word32>(ranges.size() - 1))];
    const u64 mac = range.first + rng.GenerateWord32(0, static_cast<CryptoPP::word32>(range.second - range.first));
    return MacToString(mac);
}

bool EnsureSettings() {
    bool made = false;
    const std::string settings = SettingsPath();
    if (!FileUtil::Exists(settings)) {
        FileUtil::CreateFullPath(settings);
        const std::vector<u8> buffer = NewSettings();
        FileUtil::IOFile file(settings, "wb");
        if (file.IsOpen() && file.WriteBytes(buffer.data(), buffer.size()) == buffer.size()) {
            LOG_INFO(Core_ARM11, "os: made the console's settings file (a first start): {}", settings);
            made = true;
        } else {
            LOG_ERROR(Core_ARM11, "os: could not write the console's settings file {}", settings);
        }
    }
    const std::string mac_path = MacPath();
    if (!FileUtil::Exists(mac_path)) {
        FileUtil::CreateFullPath(mac_path);
        const std::string mac = NewMac();
        FileUtil::IOFile file(mac_path, "wb");
        if (file.IsOpen() && file.WriteBytes(mac.data(), mac.size()) == mac.size()) {
            LOG_INFO(Core_ARM11, "os: made the console's wireless address ({})", mac);
            made = true;
        }
    }
    return made;
}

namespace {
/// One block of the settings file as it is on disk (empty: no file, or no such block).
std::vector<u8> ReadBlock(u32 block_id) {
    std::vector<u8> buffer;
    FileUtil::IOFile file(SettingsPath(), "rb");
    if (!file.IsOpen() || file.GetSize() < sizeof(SaveFileConfig)) {
        return {};
    }
    buffer.resize(static_cast<std::size_t>(file.GetSize()));
    if (file.ReadBytes(buffer.data(), buffer.size()) != buffer.size()) {
        return {};
    }
    const SaveFileConfig* config = reinterpret_cast<const SaveFileConfig*>(buffer.data());
    for (u32 i = 0; i < config->total_entries && i < CONFIG_FILE_MAX_BLOCK_ENTRIES; i++) {
        const SaveConfigBlockEntry& entry = config->block_entries[i];
        if (entry.block_id != block_id) {
            continue;
        }
        if (entry.size <= 4) {
            std::vector<u8> out(entry.size);
            std::memcpy(out.data(), &entry.offset_or_data, entry.size);
            return out;
        }
        if (static_cast<std::size_t>(entry.offset_or_data) + entry.size > buffer.size()) {
            return {};
        }
        return {buffer.begin() + entry.offset_or_data, buffer.begin() + entry.offset_or_data + entry.size};
    }
    return {};
}
} // namespace

std::string Username() {
    const std::vector<u8> block = ReadBlock(UsernameBlockID);
    if (block.size() < sizeof(UsernameBlock)) {
        return "";
    }
    UsernameBlock username_block;
    std::memcpy(&username_block, block.data(), sizeof(username_block));
    // (not null-terminated when it is the full ten characters)
    std::u16string username(username_block.username.data(), std::size(username_block.username));
    if (const std::size_t pos = username.find(u'\0'); pos != std::u16string::npos) {
        username.erase(pos);
    }
    return Common::UTF16ToUTF8(username);
}

std::string ConsoleIdHash() {
    const std::vector<u8> block = ReadBlock(ConsoleUniqueID2BlockID);
    u64_le console_id = 0;
    if (block.size() >= sizeof(console_id)) {
        std::memcpy(&console_id, block.data(), sizeof(console_id));
    }
    std::array<u8, sizeof(console_id)> bytes;
    std::memcpy(bytes.data(), &console_id, sizeof(console_id));
    std::array<u8, CryptoPP::SHA256::DIGESTSIZE> hash;
    CryptoPP::SHA256().CalculateDigest(hash.data(), bytes.data(), bytes.size());
    return fmt::format("{:02x}", fmt::join(hash.begin(), hash.end(), ""));
}

namespace {
const std::array<u8, 187> default_subregion = {{
    0, 2, 0,  0, 0, 0, 0, 0, // 0-7
    1, 2, 2,  1, 1, 1, 2, 2, // 8-15
    2, 1, 2,  1, 2, 2, 2, 1, // 16-23
    2, 2, 2,  1, 1, 1, 2, 2, // 24-31
    2, 2, 2,  1, 2, 1, 1, 2, // 32-39
    2, 2, 2,  2, 1, 1, 2, 2, // 40-47
    1, 2, 2,  1, 2, 0, 0, 0, // 48-55
    0, 0, 0,  0, 0, 0, 0, 0, // 56-63
    2, 2, 2,  2, 2, 1, 2, 6, // 64-71
    1, 2, 18, 1, 8, 2, 2, 2, // 72-79
    2, 1, 2,  2, 1, 2, 1, 2, // 80-87
    1, 1, 1,  1, 1, 1, 2, 2, // 88-95
    7, 2, 2,  2, 9, 1, 2, 1, // 96-103
    2, 2, 2,  2, 2, 2, 2, 1, // 104-111
    1, 1, 1,  1, 1, 1, 1, 1, // 112-119
    1, 1, 1,  1, 1, 1, 1, 1, // 120-127
    2, 0, 0,  0, 0, 0, 0, 0, // 128-135
    2, 0, 0,  0, 0, 0, 0, 0, // 136-143
    1, 0, 0,  0, 0, 0, 0, 0, // 144-151
    0, 1, 0,  0, 2, 0, 0, 0, // 152-159
    2, 0, 0,  0, 0, 0, 0, 0, // 160-167
    2, 2, 0,  0, 0, 0, 2, 0, // 168-175
    0, 0, 0,  0, 0, 0, 0, 0, // 176-183
    1, 1, 1,                 // 184-186
}};


/// The play coins' file: in the shared extra data 0xF000000B (as the recomp's own storage names its folder)
std::string GameCoinPath() {
    return FileUtil::GetUserPath(FileUtil::UserPath::NANDDir) +
           "data/00000000000000000000000000000000/extdata/00048000/F000000B/user/gamecoin.dat";
}

struct GameCoin {
    u32 magic;               ///< Magic number: 0x4F00
    u16 total_coins;         ///< Total Play Coins
    u16 total_coins_on_date; ///< Total Play Coins obtained on the date stored below.
    u32 step_count;          ///< Total step count at the time a new Play Coin was obtained.
    u32 last_step_count;     ///< Step count for the day the last Play Coin was obtained
    u16 year;
    u8 month;
    u8 day;
};
static_assert(sizeof(GameCoin) == 0x14);
constexpr GameCoin kDefaultGameCoin = {0x4F00, 42, 0, 0, 0, 2014, 12, 29};

GameCoin ReadGameCoin() {
    GameCoin coin = kDefaultGameCoin;
    FileUtil::IOFile file(GameCoinPath(), "rb");
    if (file.IsOpen() && file.ReadBytes(&coin, sizeof(coin)) == sizeof(coin)) {
        return coin;
    }
    return kDefaultGameCoin;
}
} // namespace

std::vector<u8> GetBlock(u32 block_id) {
    return ReadBlock(block_id);
}

bool SetBlock(u32 block_id, const void* data, u32 size) {
    const std::string path = SettingsPath();
    std::vector<u8> buffer;
    {
        FileUtil::IOFile file(path, "rb");
        if (!file.IsOpen() || file.GetSize() < sizeof(SaveFileConfig)) {
            return false;
        }
        buffer.resize(static_cast<std::size_t>(file.GetSize()));
        if (file.ReadBytes(buffer.data(), buffer.size()) != buffer.size()) {
            return false;
        }
    }
    const std::vector<u8> before = buffer;
    SetConfigBlock(buffer, block_id, size, data);
    if (buffer == before && ReadBlock(block_id).size() != size) {
        return false; // (no block of that number and size)
    }
    FileUtil::IOFile file(path, "wb");
    return file.IsOpen() && file.WriteBytes(buffer.data(), buffer.size()) == buffer.size();
}

u8 DefaultSubregion(u8 country) {
    return country < default_subregion.size() ? default_subregion[country] : 0;
}

void NewConsoleId() {
    CryptoPP::AutoSeededRandomPool rng;
    const u32 random_number = rng.GenerateWord32(0, 0xFFFF);
    u64_le local_friend_code_seed;
    rng.GenerateBlock(reinterpret_cast<CryptoPP::byte*>(&local_friend_code_seed), sizeof(local_friend_code_seed));
    const u64_le console_id = (local_friend_code_seed & 0x3FFFFFFFF) | (static_cast<u64>(random_number) << 48);
    const u32_le random_number_le = random_number;
    SetBlock(ConsoleUniqueID1BlockID, &console_id, sizeof(console_id));
    SetBlock(ConsoleUniqueID2BlockID, &console_id, sizeof(console_id));
    SetBlock(ConsoleUniqueID3BlockID, &random_number_le, sizeof(random_number_le));
}

std::string Mac() {
    EnsureSettings();
    std::string mac;
    FileUtil::ReadFileToString(true, MacPath(), mac);
    return mac;
}

void SetMac(const std::string& mac) {
    FileUtil::IOFile file(MacPath(), "wb");
    if (file.IsOpen()) {
        file.WriteBytes(mac.data(), mac.size());
    }
}

u16 PlayCoins() {
    return ReadGameCoin().total_coins;
}

void SetPlayCoins(u16 coins) {
    GameCoin coin = ReadGameCoin();
    coin.total_coins = coins;
    const std::string path = GameCoinPath();
    FileUtil::CreateFullPath(path);
    FileUtil::IOFile file(path, "wb");
    if (file.IsOpen()) {
        file.WriteBytes(&coin, sizeof(coin));
    }
}

} // namespace Os::Console
