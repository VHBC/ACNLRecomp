// Copyright 2022-2024 Citra Emulator Project / Azahar Emulator Project / 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* nfc:u, the amiibo reader. The game starts the reader, waits for the "a tag is in range" event, mounts the tag,
   reads what is on it (which figure, its owner and name, the game's own data area), may write that back, and lets
   the tag go. The player "holds a figure to the reader" by picking an amiibo file in the window's menu
   (Os::AmiiboSlot, os.h); a tag left alone for three seconds goes out of range by itself.

   The service, the tag logic and the amiibo crypto are the emulator's (hle/service/nfc/), ported line by line onto
   the raw command buffer (os_ipc.h). The keys the crypto needs are the console's key store (core/hw/aes). */

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <ctime>
#include <memory>
#include <span>
#include <string>
#include <vector>
#include <boost/crc.hpp>
#include <cryptopp/aes.h>
#include <cryptopp/hmac.h>
#include <cryptopp/modes.h>
#include <cryptopp/osrng.h>
#include <cryptopp/sha.h>
#include "common/bit_field.h"
#include "common/common_types.h"
#include "common/file_util.h"
#include "common/logging/log.h"
#include "common/string_util.h"
#include "common/swap.h"
#include "core/arm/recomp/os/os_ipc.h"
#include "core/types3ds/mii.h"
#include "core/arm/recomp/os/os_keys.h"

namespace Os {

namespace {

constexpr u64 msToCycles(u64 ms) {
    return 268111856ull * ms / 1000;
}

std::atomic<AmiiboSlot*> g_slot{nullptr};

// ---- what is on a tag (the 3DS's and the tag's own layouts) ----

static constexpr std::size_t amiibo_name_length = 0xA;
static constexpr std::size_t application_id_version_offset = 0x1c;
static constexpr std::size_t counter_limit = 0xffff;

enum class ServiceType : u32 {
    User,
    Debug,
    System,
};

enum class CommunicationState : u8 {
    Idle = 0,
    SearchingForAdapter = 1,
    Initialized = 2,
    Active = 3,
};

enum class ConnectionState : u8 {
    Success = 0,
    NoAdapter = 1,
    Lost = 2,
};

enum class DeviceState : u32 {
    NotInitialized = 0,
    Initialized = 1,
    SearchingForTag = 2,
    TagFound = 3,
    TagRemoved = 4,
    TagMounted = 5,
    TagPartiallyMounted = 6, // Validate this one seems to have other name
};

enum class ModelType : u32 {
    Amiibo,
};

enum class MountTarget : u32 {
    None,
    Rom,
    Ram,
    All,
};

enum class AmiiboType : u8 {
    Figure,
    Card,
    Yarn,
	Band,
	Block,
};

enum class AmiiboSeries : u8 {
    SuperSmashBros,
    SuperMario,
    ChibiRobo,
    YoshiWoollyWorld,
    Splatoon,
    AnimalCrossing,
    EightBitMario,
    Skylanders,
    Unknown8,
    TheLegendOfZelda,
    ShovelKnight,
    Unknown11,
    Kiby,
    Pokemon,
    MarioSportsSuperstars,
    MonsterHunter,
    BoxBoy,
    Pikmin,
    FireEmblem,
    Metroid,
    Others,
    MegaMan,
    Diablo,
	PowerPros,
	MonsterHunterRise,
	YuGiOh,
	DonkeyKong,
	XenobladeChronicles3,
	MyMarioWoodenBlocks,
	StreetFighter6,
	KirbyAirRiders,
	Unknown31,
	Unknown32,
	Pragmata,
};

enum class TagType : u32 {
    None,
    Type1, // ISO14443A RW 96-2k bytes 106kbit/s
    Type2, // ISO14443A RW/RO 540 bytes 106kbit/s
    Type3, // Sony Felica RW/RO 2k bytes 212kbit/s
    Type4, // ISO14443A RW/RO 4k-32k bytes 424kbit/s
    Type5, // ISO15693 RW/RO 540 bytes 106kbit/s
};

enum class PackedTagType : u8 {
    None,
    Type1, // ISO14443A RW 96-2k bytes 106kbit/s
    Type2, // ISO14443A RW/RO 540 bytes 106kbit/s
    Type3, // Sony Felica RW/RO 2k bytes 212kbit/s
    Type4, // ISO14443A RW/RO 4k-32k bytes 424kbit/s
    Type5, // ISO15693 RW/RO 540 bytes 106kbit/s
};

// Verify this enum. It might be completely wrong default protocol is 0x0
enum class TagProtocol : u32 {
    None,
    TypeA = 1U << 0, // ISO14443A
    TypeB = 1U << 1, // ISO14443B
    TypeF = 1U << 2, // Sony Felica
    Unknown1 = 1U << 3,
    Unknown2 = 1U << 5,
    All = 0xFFFFFFFFU,
};

// Verify this enum. It might be completely wrong default protocol is 0x0
enum class PackedTagProtocol : u8 {
    None,
    TypeA = 1U << 0, // ISO14443A
    TypeB = 1U << 1, // ISO14443B
    TypeF = 1U << 2, // Sony Felica
    Unknown1 = 1U << 3,
    Unknown2 = 1U << 5,
    All = 0xFF,
};

enum class AppAreaVersion : u8 {
    Nintendo3DS = 0,
    NintendoWiiU = 1,
    Nintendo3DSv2 = 2,
    NintendoSwitch = 3,
    NotSet = 0xFF,
};

using UniqueSerialNumber = std::array<u8, 7>;
using LockBytes = std::array<u8, 2>;
using HashData = std::array<u8, 0x20>;
using ApplicationArea = std::array<u8, 0xD8>;
using AmiiboName = std::array<u16_be, amiibo_name_length>;
using DataBlock = std::array<u8, 0x10>;
using KeyData = std::array<u8, 0x6>;

struct TagUuid {
    UniqueSerialNumber uid;
    u8 nintendo_id;
    LockBytes lock_bytes;
};
static_assert(sizeof(TagUuid) == 10, "TagUuid is an invalid size");

struct WriteDate {
    u16 year;
    u8 month;
    u8 day;
};
static_assert(sizeof(WriteDate) == 0x4, "WriteDate is an invalid size");

struct AmiiboDate {
    u16 raw_date{};

    u16 GetValue() const {
        return Common::swap16(raw_date);
    }

    u16 GetYear() const {
        return static_cast<u16>(((GetValue() & 0xFE00) >> 9) + 2000);
    }
    u8 GetMonth() const {
        return static_cast<u8>((GetValue() & 0x01E0) >> 5);
    }
    u8 GetDay() const {
        return static_cast<u8>(GetValue() & 0x001F);
    }

    WriteDate GetWriteDate() const {
        if (!IsValidDate()) {
            return {
                .year = 2000,
                .month = 1,
                .day = 1,
            };
        }
        return {
            .year = GetYear(),
            .month = GetMonth(),
            .day = GetDay(),
        };
    }

    void SetYear(u16 year) {
        const u16 year_converted = static_cast<u16>((year - 2000) << 9);
        raw_date = Common::swap16((GetValue() & ~0xFE00) | year_converted);
    }
    void SetMonth(u8 month) {
        const u16 month_converted = static_cast<u16>(month << 5);
        raw_date = Common::swap16((GetValue() & ~0x01E0) | month_converted);
    }
    void SetDay(u8 day) {
        const u16 day_converted = static_cast<u16>(day);
        raw_date = Common::swap16((GetValue() & ~0x001F) | day_converted);
    }

    bool IsValidDate() const {
        const bool is_day_valid = GetDay() > 0 && GetDay() < 32;
        const bool is_month_valid = GetMonth() > 0 && GetMonth() < 13;
        const bool is_year_valid = GetYear() >= 2000;
        return is_year_valid && is_month_valid && is_day_valid;
    }
};
static_assert(sizeof(AmiiboDate) == 2, "AmiiboDate is an invalid size");

struct Settings {
    union {
        u8 raw{};

        BitField<0, 4, u8> font_region;
        BitField<4, 1, u8> amiibo_initialized;
        BitField<5, 1, u8> appdata_initialized;
    };
};
static_assert(sizeof(Settings) == 1, "AmiiboDate is an invalid size");

struct AmiiboSettings {
    Settings settings;
    u8 country_code_id;
    u16_be crc_counter; // Incremented each time crc is changed
    AmiiboDate init_date;
    AmiiboDate write_date;
    u32_be crc;
    AmiiboName amiibo_name; // UTF-16 text
};
static_assert(sizeof(AmiiboSettings) == 0x20, "AmiiboSettings is an invalid size");

struct AmiiboModelInfo {
    u16 character_id;
    u8 character_variant;
    AmiiboType amiibo_type;
    u16_be model_number;
    AmiiboSeries series;
    PackedTagType tag_type;
    INSERT_PADDING_BYTES(0x4); // Unknown
};
static_assert(sizeof(AmiiboModelInfo) == 0xC, "AmiiboModelInfo is an invalid size");

struct NTAG215Password {
    u32 PWD;  // Password to allow write access
    u16 PACK; // Password acknowledge reply
    u16 RFUI; // Reserved for future use
};
static_assert(sizeof(NTAG215Password) == 0x8, "NTAG215Password is an invalid size");

#pragma pack(1)
struct EncryptedAmiiboFile {
    u8 constant_value;                 // Must be A5
    u16_be write_counter;              // Number of times the amiibo has been written?
    u8 amiibo_version;                 // Amiibo file version
    AmiiboSettings settings;           // Encrypted amiibo settings
    HashData hmac_tag;                 // Hash
    AmiiboModelInfo model_info;        // Encrypted amiibo model info
    HashData keygen_salt;              // Salt
    HashData hmac_data;                // Hash
    Mii::ChecksummedMiiData owner_mii; // Encrypted Mii data
    u64_be application_id;             // Encrypted Game id
    u16_be application_write_counter;  // Encrypted Counter
    u32_be application_area_id;        // Encrypted Game id
    u8 application_id_byte;
    u8 unknown;
    u64 mii_extension;
    std::array<u32, 0x5> unknown2;
    u32_be register_info_crc;
    ApplicationArea application_area; // Encrypted Game data
};
static_assert(sizeof(EncryptedAmiiboFile) == 0x1F8, "AmiiboFile is an invalid size");

struct NTAG215File {
    LockBytes lock_bytes;      // Tag UUID
    u16 static_lock;           // Set defined pages as read only
    u32 compability_container; // Defines available memory
    HashData hmac_data;        // Hash
    u8 constant_value;         // Must be A5
    u16_be write_counter;      // Number of times the amiibo has been written?
    u8 amiibo_version;         // Amiibo file version
    AmiiboSettings settings;
    Mii::ChecksummedMiiData owner_mii; // Mii data
    u64_be application_id;             // Game id
    u16_be application_write_counter;  // Counter
    u32_be application_area_id;
    u8 application_id_byte;
    u8 unknown;
    u64 mii_extension;
    std::array<u32, 0x5> unknown2;
    u32_be register_info_crc;
    ApplicationArea application_area; // Game data
    HashData hmac_tag;                // Hash
    UniqueSerialNumber uid;           // Unique serial number
    u8 nintendo_id;                   // Tag UUID
    AmiiboModelInfo model_info;
    HashData keygen_salt;     // Salt
    u32 dynamic_lock;         // Dynamic lock
    u32 CFG0;                 // Defines memory protected by password
    u32 CFG1;                 // Defines number of verification attempts
    NTAG215Password password; // Password data
};
static_assert(sizeof(NTAG215File) == 0x21C, "NTAG215File is an invalid size");
static_assert(std::is_trivially_copyable_v<NTAG215File>, "NTAG215File must be trivially copyable.");
#pragma pack()

struct EncryptedNTAG215File {
    TagUuid uuid;                    // Unique serial number
    u16 static_lock;                 // Set defined pages as read only
    u32 compability_container;       // Defines available memory
    EncryptedAmiiboFile user_memory; // Writable data
    u32 dynamic_lock;                // Dynamic lock
    u32 CFG0;                        // Defines memory protected by password
    u32 CFG1;                        // Defines number of verification attempts
    NTAG215Password password;        // Password data
};
static_assert(sizeof(EncryptedNTAG215File) == 0x21C, "EncryptedNTAG215File is an invalid size");
static_assert(std::is_trivially_copyable_v<EncryptedNTAG215File>,
              "EncryptedNTAG215File must be trivially copyable.");

struct SerializableAmiiboFile {
    union {
        std::array<u8, 0x21C> raw;
        NTAG215File file;
    };
};
static_assert(sizeof(SerializableAmiiboFile) == 0x21C, "SerializableAmiiboFile is an invalid size");
static_assert(std::is_trivially_copyable_v<SerializableAmiiboFile>,
              "SerializableAmiiboFile must be trivially copyable.");

struct SerializableEncryptedAmiiboFile {
    union {
        std::array<u8, 0x21C> raw;
        EncryptedNTAG215File file;
    };
};
static_assert(sizeof(SerializableEncryptedAmiiboFile) == 0x21C,
              "SerializableEncryptedAmiiboFile is an invalid size");
static_assert(std::is_trivially_copyable_v<SerializableEncryptedAmiiboFile>,
              "SerializableEncryptedAmiiboFile must be trivially copyable.");

struct TagInfo {
    u16 uuid_length;
    PackedTagProtocol protocol;
    PackedTagType tag_type;
    UniqueSerialNumber uuid;
    std::array<u8, 0x21> extra_data;
};
static_assert(sizeof(TagInfo) == 0x2C, "TagInfo is an invalid size");

struct TagInfo2 {
    u16 uuid_length;
    INSERT_PADDING_BYTES(0x1);
    PackedTagType tag_type;
    UniqueSerialNumber uuid;
    std::array<u8, 0x21> extra_data;
    TagProtocol protocol;
    std::array<u8, 0x30> extra_data2;
};
static_assert(sizeof(TagInfo2) == 0x60, "TagInfo2 is an invalid size");

struct CommonInfo {
    WriteDate last_write_date;
    u16 application_write_counter;
    u16 character_id;
    u8 character_variant;
    AmiiboSeries series;
    u16 model_number;
    AmiiboType amiibo_type;
    u8 version;
    u16 application_area_size;
    INSERT_PADDING_BYTES(0x30);
};
static_assert(sizeof(CommonInfo) == 0x40, "CommonInfo is an invalid size");

struct ModelInfo {
    u16 character_id;
    u8 character_variant;
    AmiiboSeries series;
    u16 model_number;
    AmiiboType amiibo_type;
    INSERT_PADDING_BYTES(0x2F);
};
static_assert(sizeof(ModelInfo) == 0x36, "ModelInfo is an invalid size");

struct RegisterInfo {
    Mii::ChecksummedMiiData mii_data;
    AmiiboName amiibo_name;
    INSERT_PADDING_BYTES(0x2); // Zero string terminator
    u8 flags;
    u8 font_region;
    WriteDate creation_date;
    INSERT_PADDING_BYTES(0x2C);
};
static_assert(sizeof(RegisterInfo) == 0xA8, "RegisterInfo is an invalid size");

struct RegisterInfoPrivate {
    Mii::ChecksummedMiiData mii_data;
    AmiiboName amiibo_name;
    INSERT_PADDING_BYTES(0x2); // Zero string terminator
    u8 flags;
    u8 font_region;
    WriteDate creation_date;
    INSERT_PADDING_BYTES(0x28);
};
static_assert(sizeof(RegisterInfoPrivate) == 0xA4, "RegisterInfoPrivate is an invalid size");
static_assert(std::is_trivial_v<RegisterInfoPrivate>, "RegisterInfoPrivate must be trivial.");
static_assert(std::is_trivially_copyable_v<RegisterInfoPrivate>,
              "RegisterInfoPrivate must be trivially copyable.");

struct AdminInfo {
    u64_be application_id;
    u32_be application_area_id;
    u16 crc_counter;
    u8 flags;
    PackedTagType tag_type;
    AppAreaVersion app_area_version;
    INSERT_PADDING_BYTES(0x7);
    INSERT_PADDING_BYTES(0x28);
};
static_assert(sizeof(AdminInfo) == 0x40, "AdminInfo is an invalid size");


enum class CommunicationMode : u8 {
    NotInitialized = 0,
    Ntag = 1,
    Amiibo = 2,
    TrainTag = 3,
};


// ---- the result codes ----


namespace ErrCodes {
enum {
    InvalidArgumentValue = 80,
    InvalidArgument = 81,

    InvalidChecksum = 200,

    Failed = 320,
    OperationFailed = 328,
    DataAccessFailed = 336,
    FatalError = 384,
    Unexpected = 392,

    InvalidOperation = 512,
    NotSupported = 522,
    NeedRestore = 528,
    NeedFormat = 536,
    NeedCreate = 544,
    NeedRegister = 552,
    AlreadyCreated = 560,
    AccessIdMisMatch = 568,
    NotBroken = 576,
    UidMisMatch = 584,
    InvalidFormatVersion = 592,

    NotImplemented = 600,
    Sleep = 608,
    WifiOff = 616,
    UpdateRequired = 624,
    IrFunctionError = 640,
    NfcTargetError = 648,
    ConnectCanceled = 656,
};
} // namespace ErrCodes

constexpr Result ResultInvalidArgumentValue(ErrCodes::InvalidArgumentValue, ErrorModule::NFC,
                                            ErrorSummary::InvalidArgument, ErrorLevel::Status);
constexpr Result ResultInvalidArgument(ErrCodes::InvalidArgument, ErrorModule::NFC,
                                       ErrorSummary::InvalidArgument, ErrorLevel::Status);
constexpr Result ResultInvalidOperation(ErrCodes::InvalidOperation, ErrorModule::NFC,
                                        ErrorSummary::InvalidState, ErrorLevel::Status);
constexpr Result ResultNotSupported(ErrCodes::NotSupported, ErrorModule::NFC,
                                    ErrorSummary::InvalidState, ErrorLevel::Status);
constexpr Result ResultNeedFormat(ErrCodes::NeedFormat, ErrorModule::NFC,
                                  ErrorSummary::InvalidState, ErrorLevel::Status);
constexpr Result ResultOperationFailed(ErrCodes::OperationFailed, ErrorModule::NFC,
                                       ErrorSummary::InvalidState, ErrorLevel::Status);
constexpr Result ResultNeedCreate(ErrCodes::NeedCreate, ErrorModule::NFC,
                                  ErrorSummary::InvalidState, ErrorLevel::Status);
constexpr Result ResultNeedRegister(ErrCodes::NeedRegister, ErrorModule::NFC,
                                    ErrorSummary::InvalidState, ErrorLevel::Status);
constexpr Result ResultAlreadyCreated(ErrCodes::AlreadyCreated, ErrorModule::NFC,
                                      ErrorSummary::InvalidState, ErrorLevel::Status);
constexpr Result ResultAccessIdMisMatch(ErrCodes::AccessIdMisMatch, ErrorModule::NFC,
                                        ErrorSummary::InvalidState, ErrorLevel::Status);
constexpr Result ResultSleep(ErrCodes::Sleep, ErrorModule::NFC, ErrorSummary::InvalidState,
                             ErrorLevel::Status);
constexpr Result ResultWifiOff(ErrCodes::WifiOff, ErrorModule::NFC, ErrorSummary::InvalidState,
                               ErrorLevel::Status);


/// The Mii an amiibo made here carries as its owner.
struct StandardMii {
    Mii::ChecksummedMiiData selected_mii_data;
};
StandardMii GetStandardMiiResult() {
    Mii::MiiData mii_data;
    mii_data.version = 0x03;
    mii_data.mii_options.raw = 0x00;
    mii_data.mii_pos.raw = 0x10;
    mii_data.console_identity.raw = 0x30;
    mii_data.system_id = 0xD285B6B300C8850A;
    mii_data.mii_id = 0x98391EE4;
    mii_data.mac = {0x40, 0xF4, 0x07, 0xB7, 0x37, 0x10};
    mii_data.pad = 0x0000;
    mii_data.mii_details.raw = 0xA600;
    mii_data.mii_name = {'A', 'z', 'a', 'h', 'a', 'r', 'P', 'l', 'u', 's'};
    mii_data.height = 0x40;
    mii_data.width = 0x40;
    mii_data.face_style.raw = 0x00;
    mii_data.face_details.raw = 0x00;
    mii_data.hair_style = 0x21;
    mii_data.hair_details.raw = 0x01;
    mii_data.eye_details.raw = 0x02684418;
    mii_data.eyebrow_details.raw = 0x26344614;
    mii_data.nose_details.raw = 0x8112;
    mii_data.mouth_details.raw = 0x1768;
    mii_data.mustache_details.raw = 0x0D00;
    mii_data.beard_details.raw = 0x0029;
    mii_data.glasses_details.raw = 0x0052;
    mii_data.mole_details.raw = 0x4850;
    mii_data.author_name = {u'f', u'l', u'T', u'o', u'b', u'i'};

    StandardMii result;
    result.selected_mii_data = mii_data;
    return result;
}

// ---- the amiibo crypto ----
namespace AmiiboCrypto {

// Byte locations in Service::NFC::NTAG215File
constexpr std::size_t HMAC_DATA_START = 0x8;
constexpr std::size_t SETTINGS_START = 0x2c;
constexpr std::size_t WRITE_COUNTER_START = 0x29;
constexpr std::size_t HMAC_TAG_START = 0x1B4;
constexpr std::size_t UUID_START = 0x1D4;
constexpr std::size_t DYNAMIC_LOCK_START = 0x208;

using DrgbOutput = std::array<u8, 0x20>;

struct HashSeed {
    u16_be magic;
    std::array<u8, 0xE> padding;
    UniqueSerialNumber uid_1;
    u8 nintendo_id_1;
    UniqueSerialNumber uid_2;
    u8 nintendo_id_2;
    std::array<u8, 0x20> keygen_salt;
};
static_assert(sizeof(HashSeed) == 0x40, "HashSeed is an invalid size");

struct CryptoCtx {
    std::array<char, 480> buffer;
    bool used;
    std::size_t buffer_size;
    s16 counter;
};

struct DerivedKeys {
    std::array<u8, 0x10> aes_key;
    std::array<u8, 0x10> aes_iv;
    std::array<u8, 0x10> hmac_key;
};
static_assert(sizeof(DerivedKeys) == 0x30, "DerivedKeys is an invalid size");

/// Validates that the amiibo file is not corrupted
bool IsAmiiboValid(const EncryptedNTAG215File& ntag_file);

/// Validates that the amiibo file is not corrupted
bool IsAmiiboValid(const NTAG215File& ntag_file);

/// Converts from encrypted file format to encoded file format
NTAG215File NfcDataToEncodedData(const EncryptedNTAG215File& nfc_data);

/// Converts from encoded file format to encrypted file format
EncryptedNTAG215File EncodedDataToNfcData(const NTAG215File& encoded_data);

// Generates Seed needed for key derivation
HashSeed GetSeed(const NTAG215File& data);

// Middle step on the generation of derived keys
std::vector<u8> GenerateInternalKey(const Keys::NfcSecret& secret, const HashSeed& seed);

// Initializes mbedtls context
void CryptoInit(CryptoCtx& ctx, CryptoPP::HMAC<CryptoPP::SHA256>& hmac_ctx,
                std::span<const u8> hmac_key, std::span<const u8> seed);

// Feeds data to mbedtls context to generate the derived key
void CryptoStep(CryptoCtx& ctx, CryptoPP::HMAC<CryptoPP::SHA256>& hmac_ctx, DrgbOutput& output);

// Generates the derived key from amiibo data
DerivedKeys GenerateKey(const Keys::NfcSecret& secret, const NTAG215File& data);

// Encodes or decodes amiibo data
void Cipher(const DerivedKeys& keys, const NTAG215File& in_data, NTAG215File& out_data);

/// Decodes encripted amiibo data returns true if output is valid
/// kind (when asked for): 0 an encrypted dump whose check sums fit, 1 a dump that is already decrypted (taken as it
/// is), 2 neither fits (decrypted anyway, as before: what comes out may be nonsense).
bool DecodeAmiibo(const EncryptedNTAG215File& encrypted_tag_data, NTAG215File& tag_data, int* kind = nullptr);

/// Encodes plain amiibo data returns true if output is valid
bool EncodeAmiibo(const NTAG215File& tag_data, EncryptedNTAG215File& encrypted_tag_data);



bool IsAmiiboValid(const EncryptedNTAG215File& ntag_file) {
    const auto& amiibo_data = ntag_file.user_memory;
    LOG_DEBUG(Core_ARM11, "uuid_lock=0x{0:x}", ntag_file.static_lock);
    LOG_DEBUG(Core_ARM11, "compability_container=0x{0:x}", ntag_file.compability_container);
    LOG_DEBUG(Core_ARM11, "write_count={}", static_cast<u16>(amiibo_data.write_counter));

    LOG_DEBUG(Core_ARM11, "character_id=0x{0:x}", amiibo_data.model_info.character_id);
    LOG_DEBUG(Core_ARM11, "character_variant={}", amiibo_data.model_info.character_variant);
    LOG_DEBUG(Core_ARM11, "amiibo_type={}", amiibo_data.model_info.amiibo_type);
    LOG_DEBUG(Core_ARM11, "model_number=0x{0:x}",
              static_cast<u16>(amiibo_data.model_info.model_number));
    LOG_DEBUG(Core_ARM11, "series={}", amiibo_data.model_info.series);
    LOG_DEBUG(Core_ARM11, "tag_type=0x{0:x}", amiibo_data.model_info.tag_type);

    LOG_DEBUG(Core_ARM11, "tag_dynamic_lock=0x{0:x}", ntag_file.dynamic_lock);
    LOG_DEBUG(Core_ARM11, "tag_CFG0=0x{0:x}", ntag_file.CFG0);
    LOG_DEBUG(Core_ARM11, "tag_CFG1=0x{0:x}", ntag_file.CFG1);

    // Validate UUID
    constexpr u8 CT = 0x88; // As defined in `ISO / IEC 14443 - 3`
    if ((CT ^ ntag_file.uuid.uid[0] ^ ntag_file.uuid.uid[1] ^ ntag_file.uuid.uid[2]) !=
        ntag_file.uuid.uid[3]) {
        return false;
    }
    if ((ntag_file.uuid.uid[4] ^ ntag_file.uuid.uid[5] ^ ntag_file.uuid.uid[6] ^
         ntag_file.uuid.nintendo_id) != ntag_file.uuid.lock_bytes[0]) {
        return false;
    }

    // Check against all know constants on an amiibo binary
    if (ntag_file.static_lock != 0xE00F) {
        return false;
    }
    if (ntag_file.compability_container != 0xEEFF10F1U) {
        return false;
    }
    if (amiibo_data.model_info.tag_type != PackedTagType::Type2) {
        return false;
    }
    if ((ntag_file.dynamic_lock & 0xFFFFFF) != 0x0F0001U) {
        return false;
    }
    if (ntag_file.CFG0 != 0x04000000U) {
        return false;
    }
    if (ntag_file.CFG1 != 0x5F) {
        return false;
    }
    return true;
}

bool IsAmiiboValid(const NTAG215File& ntag_file) {
    return IsAmiiboValid(EncodedDataToNfcData(ntag_file));
}

NTAG215File NfcDataToEncodedData(const EncryptedNTAG215File& nfc_data) {
    NTAG215File encoded_data{};

    encoded_data.uid = nfc_data.uuid.uid;
    encoded_data.nintendo_id = nfc_data.uuid.nintendo_id;
    encoded_data.static_lock = nfc_data.static_lock;
    encoded_data.compability_container = nfc_data.compability_container;
    encoded_data.hmac_data = nfc_data.user_memory.hmac_data;
    encoded_data.constant_value = nfc_data.user_memory.constant_value;
    encoded_data.write_counter = nfc_data.user_memory.write_counter;
    encoded_data.amiibo_version = nfc_data.user_memory.amiibo_version;
    encoded_data.settings = nfc_data.user_memory.settings;
    encoded_data.owner_mii = nfc_data.user_memory.owner_mii;
    encoded_data.application_id = nfc_data.user_memory.application_id;
    encoded_data.application_write_counter = nfc_data.user_memory.application_write_counter;
    encoded_data.application_area_id = nfc_data.user_memory.application_area_id;
    encoded_data.application_id_byte = nfc_data.user_memory.application_id_byte;
    encoded_data.unknown = nfc_data.user_memory.unknown;
    encoded_data.mii_extension = nfc_data.user_memory.mii_extension;
    encoded_data.unknown2 = nfc_data.user_memory.unknown2;
    encoded_data.register_info_crc = nfc_data.user_memory.register_info_crc;
    encoded_data.application_area = nfc_data.user_memory.application_area;
    encoded_data.hmac_tag = nfc_data.user_memory.hmac_tag;
    encoded_data.lock_bytes = nfc_data.uuid.lock_bytes;
    encoded_data.model_info = nfc_data.user_memory.model_info;
    encoded_data.keygen_salt = nfc_data.user_memory.keygen_salt;
    encoded_data.dynamic_lock = nfc_data.dynamic_lock;
    encoded_data.CFG0 = nfc_data.CFG0;
    encoded_data.CFG1 = nfc_data.CFG1;
    encoded_data.password = nfc_data.password;

    return encoded_data;
}

EncryptedNTAG215File EncodedDataToNfcData(const NTAG215File& encoded_data) {
    EncryptedNTAG215File nfc_data{};

    nfc_data.uuid.uid = encoded_data.uid;
    nfc_data.uuid.nintendo_id = encoded_data.nintendo_id;
    nfc_data.uuid.lock_bytes = encoded_data.lock_bytes;
    nfc_data.static_lock = encoded_data.static_lock;
    nfc_data.compability_container = encoded_data.compability_container;
    nfc_data.user_memory.hmac_data = encoded_data.hmac_data;
    nfc_data.user_memory.constant_value = encoded_data.constant_value;
    nfc_data.user_memory.write_counter = encoded_data.write_counter;
    nfc_data.user_memory.amiibo_version = encoded_data.amiibo_version;
    nfc_data.user_memory.settings = encoded_data.settings;
    nfc_data.user_memory.owner_mii = encoded_data.owner_mii;
    nfc_data.user_memory.application_id = encoded_data.application_id;
    nfc_data.user_memory.application_write_counter = encoded_data.application_write_counter;
    nfc_data.user_memory.application_area_id = encoded_data.application_area_id;
    nfc_data.user_memory.application_id_byte = encoded_data.application_id_byte;
    nfc_data.user_memory.unknown = encoded_data.unknown;
    nfc_data.user_memory.mii_extension = encoded_data.mii_extension;
    nfc_data.user_memory.unknown2 = encoded_data.unknown2;
    nfc_data.user_memory.register_info_crc = encoded_data.register_info_crc;
    nfc_data.user_memory.application_area = encoded_data.application_area;
    nfc_data.user_memory.hmac_tag = encoded_data.hmac_tag;
    nfc_data.user_memory.model_info = encoded_data.model_info;
    nfc_data.user_memory.keygen_salt = encoded_data.keygen_salt;
    nfc_data.dynamic_lock = encoded_data.dynamic_lock;
    nfc_data.CFG0 = encoded_data.CFG0;
    nfc_data.CFG1 = encoded_data.CFG1;
    nfc_data.password = encoded_data.password;

    return nfc_data;
}

HashSeed GetSeed(const NTAG215File& data) {
    HashSeed seed{
        .magic = data.write_counter,
        .padding = {},
        .uid_1 = data.uid,
        .nintendo_id_1 = data.nintendo_id,
        .uid_2 = data.uid,
        .nintendo_id_2 = data.nintendo_id,
        .keygen_salt = data.keygen_salt,
    };

    return seed;
}

std::vector<u8> GenerateInternalKey(const Keys::NfcSecret& secret, const HashSeed& seed) {
    static constexpr std::size_t FULL_SEED_LENGTH = 0x10;
    const std::size_t seed_part1_len = FULL_SEED_LENGTH - secret.seed.size();
    const std::size_t string_size = secret.phrase.size();
    std::vector<u8> output(string_size + seed_part1_len);

    // Copy whole type string
    memccpy(output.data(), secret.phrase.data(), '\0', string_size);

    // Append (FULL_SEED_LENGTH - secret.seed.size()) from the input seed
    memcpy(output.data() + string_size, &seed, seed_part1_len);

    // Append all bytes from secret.seed
    output.insert(output.end(), secret.seed.begin(), secret.seed.end());

    output.insert(output.end(), seed.uid_1.begin(), seed.uid_1.end());
    output.emplace_back(seed.nintendo_id_1);
    output.insert(output.end(), seed.uid_2.begin(), seed.uid_2.end());
    output.emplace_back(seed.nintendo_id_2);

    auto nfc_key = Keys::AmiiboDataKey(); // (the console's key slot 0x39 with the NFC key Y)
    auto nfc_iv = Keys::AmiiboIv();

    // Decrypt the keygen salt using the NFC key and IV.
    CryptoPP::CTR_Mode<CryptoPP::AES>::Decryption d;
    d.SetKeyWithIV(nfc_key.data(), nfc_key.size(), nfc_iv.data(), nfc_iv.size());
    std::array<u8, sizeof(seed.keygen_salt)> decrypted_salt{};
    d.ProcessData(reinterpret_cast<unsigned char*>(decrypted_salt.data()),
                  reinterpret_cast<const unsigned char*>(seed.keygen_salt.data()),
                  seed.keygen_salt.size());
    output.insert(output.end(), decrypted_salt.begin(), decrypted_salt.end());

    return output;
}

void CryptoInit(CryptoCtx& ctx, CryptoPP::HMAC<CryptoPP::SHA256>& hmac_ctx,
                std::span<const u8> hmac_key, std::span<const u8> seed) {
    // Initialize context
    ctx.used = false;
    ctx.counter = 0;
    ctx.buffer_size = sizeof(ctx.counter) + seed.size();
    memcpy(ctx.buffer.data() + sizeof(u16), seed.data(), seed.size());

    // Initialize HMAC context
    hmac_ctx.SetKey(hmac_key.data(), hmac_key.size());
}

void CryptoStep(CryptoCtx& ctx, CryptoPP::HMAC<CryptoPP::SHA256>& hmac_ctx, DrgbOutput& output) {
    // If used at least once, reinitialize the HMAC
    if (ctx.used) {
        hmac_ctx.Restart();
    }

    ctx.used = true;

    // Store counter in big endian, and increment it
    ctx.buffer[0] = static_cast<u8>(ctx.counter >> 8);
    ctx.buffer[1] = static_cast<u8>(ctx.counter >> 0);
    ctx.counter++;

    // Do HMAC magic
    hmac_ctx.CalculateDigest(
        output.data(), reinterpret_cast<const unsigned char*>(ctx.buffer.data()), ctx.buffer_size);
}

DerivedKeys GenerateKey(const Keys::NfcSecret& secret, const NTAG215File& data) {
    const auto seed = GetSeed(data);

    // Generate internal seed
    const std::vector<u8> internal_key = GenerateInternalKey(secret, seed);

    // Initialize context
    CryptoCtx ctx{};
    CryptoPP::HMAC<CryptoPP::SHA256> hmac_ctx;
    CryptoInit(ctx, hmac_ctx, secret.hmac_key, internal_key);

    // Generate derived keys
    DerivedKeys derived_keys{};
    std::array<DrgbOutput, 2> temp{};
    CryptoStep(ctx, hmac_ctx, temp[0]);
    CryptoStep(ctx, hmac_ctx, temp[1]);
    memcpy(&derived_keys, temp.data(), sizeof(DerivedKeys));

    return derived_keys;
}

void Cipher(const DerivedKeys& keys, const NTAG215File& in_data, NTAG215File& out_data) {
    CryptoPP::CTR_Mode<CryptoPP::AES>::Decryption d2;
    d2.SetKeyWithIV(keys.aes_key.data(), keys.aes_key.size(), keys.aes_iv.data(),
                    keys.aes_iv.size());

    constexpr std::size_t encrypted_data_size = HMAC_TAG_START - SETTINGS_START;
    d2.ProcessData(reinterpret_cast<unsigned char*>(&out_data.settings),
                   reinterpret_cast<const unsigned char*>(&in_data.settings), encrypted_data_size);

    // Copy the rest of the data directly
    out_data.uid = in_data.uid;
    out_data.nintendo_id = in_data.nintendo_id;
    out_data.lock_bytes = in_data.lock_bytes;
    out_data.static_lock = in_data.static_lock;
    out_data.compability_container = in_data.compability_container;

    out_data.constant_value = in_data.constant_value;
    out_data.write_counter = in_data.write_counter;

    out_data.model_info = in_data.model_info;
    out_data.keygen_salt = in_data.keygen_salt;
    out_data.dynamic_lock = in_data.dynamic_lock;
    out_data.CFG0 = in_data.CFG0;
    out_data.CFG1 = in_data.CFG1;
    out_data.password = in_data.password;
}

static constexpr std::size_t HMAC_KEY_SIZE = 0x10;

bool DecodeAmiibo(const EncryptedNTAG215File& encrypted_tag_data, NTAG215File& tag_data, int* kind) {
    if (kind) {
        *kind = 0;
    }
    if (!Keys::AmiiboSecretsAvailable()) {
        return false;
    }

    auto unfixed_info = Keys::AmiiboSecret(0);
    auto locked_secret = Keys::AmiiboSecret(1);

    // Generate keys
    NTAG215File encoded_data = NfcDataToEncodedData(encrypted_tag_data);
    const auto data_keys = GenerateKey(unfixed_info, encoded_data);
    const auto tag_keys = GenerateKey(locked_secret, encoded_data);

    // Decrypt
    Cipher(data_keys, encoded_data, tag_data);
	
	if((u8)tag_data.model_info.amiibo_type > 4)
	{
		LOG_DEBUG(Core_ARM11, "Unexpected amiibo_type {}", (u8)tag_data.model_info.amiibo_type);
		
		if((u8)encoded_data.model_info.amiibo_type <= 4)
		{
			LOG_DEBUG(Core_ARM11, "Unencrypted amiibo data");
			
			tag_data = encoded_data;
		}
	}

    // Regenerate tag HMAC. Note: order matters, data HMAC depends on tag HMAC!
    constexpr std::size_t input_length = DYNAMIC_LOCK_START - UUID_START;
    CryptoPP::HMAC<CryptoPP::SHA256> tag_hmac(tag_keys.hmac_key.data(), HMAC_KEY_SIZE);
    tag_hmac.CalculateDigest(reinterpret_cast<unsigned char*>(&tag_data.hmac_tag),
                             reinterpret_cast<const unsigned char*>(&tag_data.uid), input_length);

    // Regenerate data HMAC
    constexpr std::size_t input_length2 = DYNAMIC_LOCK_START - WRITE_COUNTER_START;
    CryptoPP::HMAC<CryptoPP::SHA256> data_hmac(data_keys.hmac_key.data(), HMAC_KEY_SIZE);
    data_hmac.CalculateDigest(reinterpret_cast<unsigned char*>(&tag_data.hmac_data),
                              reinterpret_cast<const unsigned char*>(&tag_data.write_counter),
                              input_length2);

    const bool fits = tag_data.hmac_data == encrypted_tag_data.user_memory.hmac_data &&
                      tag_data.hmac_tag == encrypted_tag_data.user_memory.hmac_tag;
    if (!fits) {
        // A dump that is already decrypted (amiitool's): its check sums fit the data as it stands. It used to be
        // decrypted a second time (the test above can never tell: the model info is not encrypted), the game got
        // nonsense, and a write then replaced the player's file with that nonsense encrypted. 2026-11-28
        NTAG215File plain = encoded_data;
        tag_hmac.CalculateDigest(reinterpret_cast<unsigned char*>(&plain.hmac_tag),
                                 reinterpret_cast<const unsigned char*>(&plain.uid), input_length);
        data_hmac.CalculateDigest(reinterpret_cast<unsigned char*>(&plain.hmac_data),
                                  reinterpret_cast<const unsigned char*>(&plain.write_counter), input_length2);
        if (plain.hmac_data == encrypted_tag_data.user_memory.hmac_data) {
            LOG_INFO(Core_ARM11, "The amiibo file is a decrypted dump: used as it is");
            tag_data = plain;
            if (kind) {
                *kind = 1;
            }
            return true;
        }
        LOG_ERROR(Core_ARM11, "The amiibo file's check sums don't fit, encrypted or decrypted");
        if (kind) {
            *kind = 2;
        }
    }

    return true;
}

bool EncodeAmiibo(const NTAG215File& tag_data, EncryptedNTAG215File& encrypted_tag_data) {
    if (!Keys::AmiiboSecretsAvailable()) {
        return false;
    }

    auto unfixed_info = Keys::AmiiboSecret(0);
    auto locked_secret = Keys::AmiiboSecret(1);

    // Generate keys
    const auto data_keys = GenerateKey(unfixed_info, tag_data);
    const auto tag_keys = GenerateKey(locked_secret, tag_data);

    NTAG215File encoded_tag_data{};

    // Generate tag HMAC
    constexpr std::size_t input_length = DYNAMIC_LOCK_START - UUID_START;
    constexpr std::size_t input_length2 = HMAC_TAG_START - WRITE_COUNTER_START;
    CryptoPP::HMAC<CryptoPP::SHA256> tag_hmac(tag_keys.hmac_key.data(), HMAC_KEY_SIZE);
    tag_hmac.CalculateDigest(reinterpret_cast<unsigned char*>(&encoded_tag_data.hmac_tag),
                             reinterpret_cast<const unsigned char*>(&tag_data.uid), input_length);

    // Generate data HMAC
    CryptoPP::HMAC<CryptoPP::SHA256> data_hmac(data_keys.hmac_key.data(), HMAC_KEY_SIZE);
    data_hmac.Update(reinterpret_cast<const unsigned char*>(&tag_data.write_counter),
                     input_length2);
    data_hmac.Update(reinterpret_cast<unsigned char*>(&encoded_tag_data.hmac_tag),
                     sizeof(HashData));
    data_hmac.Update(reinterpret_cast<const unsigned char*>(&tag_data.uid), input_length);
    data_hmac.Final(reinterpret_cast<unsigned char*>(&encoded_tag_data.hmac_data));

    // Encrypt
    Cipher(data_keys, tag_data, encoded_tag_data);

    // Convert back to hardware
    encrypted_tag_data = EncodedDataToNfcData(encoded_tag_data);

    return true;
}

} // namespace AmiiboCrypto

// ---- the reader ----
bool makeAmiiboFile(std::string id, std::string filePath);
	
class NfcDevice {
public:
    NfcDevice(Host& os_);
    ~NfcDevice();

    bool LoadAmiibo(std::string filename);
    void UnloadAmiibo();
    void CloseAmiibo();

    void Initialize();
    void Finalize();

    Result StartCommunication();
    Result StopCommunication();
    Result StartDetection(TagProtocol allowed_protocol);
    Result StopDetection();
    Result Mount();
    Result MountAmiibo();
    Result PartiallyMount();
    Result PartiallyMountAmiibo();
    Result ResetTagScanState();
    Result Flush();
    /// What DecodeAmiibo found the loaded file to be: a decrypted dump (1) or one whose check sums fit neither way
    /// (2) is never written back, so the player's file stays as it is.
    void NoteDumpKind(int kind) {
        is_plain_amiibo = kind == 1;
        if (kind != 0 && !is_write_protected) {
            is_write_protected = true;
            LOG_WARNING(Core_ARM11, "This amiibo file is read only for the game (kind {}): nothing is written to it", kind);
        }
    }

    Result GetTagInfo2(TagInfo2& tag_info) const;
    Result GetTagInfo(TagInfo& tag_info) const;
    Result GetCommonInfo(CommonInfo& common_info) const;
    Result GetModelInfo(ModelInfo& model_info) const;
    Result GetRegisterInfo(RegisterInfo& register_info) const;
    Result GetAdminInfo(AdminInfo& admin_info) const;

    Result DeleteRegisterInfo();
    Result SetRegisterInfoPrivate(const RegisterInfoPrivate& register_info);
    Result RestoreAmiibo();
    Result Format();

    Result OpenApplicationArea(u32 access_id);
    Result GetApplicationAreaId(u32& application_area_id) const;
    Result GetApplicationArea(std::vector<u8>& data) const;
    Result SetApplicationArea(std::span<const u8> data);
    Result CreateApplicationArea(u32 access_id, std::span<const u8> data);
    Result RecreateApplicationArea(u32 access_id, std::span<const u8> data);
    Result DeleteApplicationArea();
    Result ApplicationAreaExist(bool& has_application_area);

    constexpr u32 GetApplicationAreaSize() const;
    DeviceState GetCurrentState() const;
    Result GetCommunicationStatus(CommunicationState& status) const;
    Result CheckConnectionState() const;

    Ev GetActivateEvent() const;
    Ev GetDeactivateEvent() const;

    /// Automatically removes the nfc tag after x ammount of time.
    /// If called multiple times the counter will be restarted.
    void RescheduleTagRemoveEvent();

private:
    time_t GetCurrentTime() const;
    void SetAmiiboName(AmiiboSettings& settings, const AmiiboName& amiibo_name);
    AmiiboDate GetAmiiboDate() const;
    u64 RemoveVersionByte(u64 application_id) const;
    void UpdateSettingsCrc();
    void UpdateRegisterInfoCrc();

    void BuildAmiiboWithoutKeys();

    Ev tag_in_range_event;
    Ev tag_out_of_range_event;
    // (the timer that takes the tag away: a newer one, or none, replaces an older one by this number)
    u64 remove_serial = 0;
    std::shared_ptr<int> life = std::make_shared<int>(0);

    bool is_initalized{};
    bool is_data_moddified{};
    bool is_app_area_open{};
    bool is_plain_amiibo{};
    bool is_write_protected{};
    bool is_tag_in_range{};
    TagProtocol allowed_protocols{};
    DeviceState device_state{DeviceState::NotInitialized};
    ConnectionState connection_state = ConnectionState::Success;
    CommunicationState communication_state = CommunicationState::Idle;

    std::string amiibo_filename = "";

    SerializableAmiiboFile tag{};
    SerializableEncryptedAmiiboFile encrypted_tag{};
    Host& os;
};

NfcDevice::NfcDevice(Host& os_) : os{os_} {
    tag_in_range_event = Ev{&os, os.NewEvent(Reset::OneShot, "nfc: a tag is in range")};
    tag_out_of_range_event = Ev{&os, os.NewEvent(Reset::OneShot, "nfc: the tag is out of range")};
}

NfcDevice::~NfcDevice() = default;

static std::array<u8, 8> hexToBin(const std::string& hex) {
    std::array<u8, 8> bytes;

    for (unsigned int i = 0; i < hex.length(); i += 2) {
        std::string byteString = hex.substr(i, 2);
        bytes[i/2] = static_cast<u8>(std::strtol(byteString.c_str(), nullptr, 16));
    }
	
    return bytes;
}

static EncryptedNTAG215File getAmiibo(std::string id, std::string name = "+Amiibo+")
{
	EncryptedNTAG215File genFile = {};
	
	const unsigned char amiibo_header[17] = {
		0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 
		0xff, 0x48, 0x0f, 0xe0, 0xf1, 0x10, 0xff, 0xee, 
		0xa5
	};
	
	const unsigned char amiibo_footer[9] = {
		0x01, 0x00, 0x0F, 0xBD, 0x00, 0x00, 0x00, 0x04, 
		0x5F
	};

	unsigned char *pGenFile = (unsigned char*)(&genFile);
	
	memcpy(pGenFile, amiibo_header, sizeof(amiibo_header));
	memcpy(pGenFile + 84, hexToBin(id.substr(1)).data(), 8);
	memcpy(pGenFile + 520, amiibo_footer, sizeof(amiibo_footer));
	
	CryptoPP::AutoSeededRandomPool rng;
	rng.GenerateBlock((unsigned char*)&genFile.uuid, sizeof(genFile.uuid));
	
	genFile.uuid.uid[0] = 4;
	
	genFile.uuid.uid[3] = 0x88 ^ genFile.uuid.uid[0] ^ genFile.uuid.uid[1] ^ genFile.uuid.uid[2];
	genFile.uuid.lock_bytes[0] = genFile.uuid.uid[4] ^ genFile.uuid.uid[5] ^ genFile.uuid.uid[6] ^ genFile.uuid.nintendo_id;
	
    genFile.user_memory.owner_mii = GetStandardMiiResult().selected_mii_data;
	genFile.user_memory.settings.settings.amiibo_initialized.Assign(1);
	
	genFile.user_memory.settings.write_date.SetYear(static_cast<u16>(2005));
	genFile.user_memory.settings.write_date.SetMonth(static_cast<u8>(11));
	genFile.user_memory.settings.write_date.SetDay(static_cast<u8>(5));
	
    genFile.user_memory.settings.init_date.SetYear(static_cast<u16>(2005));
    genFile.user_memory.settings.init_date.SetMonth(static_cast<u8>(11));
    genFile.user_memory.settings.init_date.SetDay(static_cast<u8>(5));
	
	auto amiibo_name = Common::UTF8ToUTF16(name);
	for (int i = 0; i < amiibo_name.length(); i++) {
        genFile.user_memory.settings.amiibo_name[i] = static_cast<u16_be>(amiibo_name[i]);
    }
	
	NTAG215File tmpFile = AmiiboCrypto::NfcDataToEncodedData(genFile);
	AmiiboCrypto::EncodeAmiibo(tmpFile, genFile);
		
	return genFile;
}

bool makeAmiiboFile(std::string id, std::string filePath)
{
	bool res = true;
	std::string name;
	EncryptedNTAG215File genFile;
	auto filepath_elems = FileUtil::SplitPathComponents(filePath);
	
	name = filepath_elems.back();
	name.resize(name.length() - 4);
	name.resize(9);
	genFile = getAmiibo(id, name);

	FileUtil::Delete(filePath);
	FileUtil::IOFile amiibo_file(filePath, "wb");
	
	if (res && !amiibo_file.IsOpen()) {
		LOG_ERROR(Core_ARM11, "Could not open amiibo file \"{}\"", filePath);
		res = false;
	}

	if (res && !amiibo_file.WriteBytes(&genFile, sizeof(EncryptedNTAG215File))) {
		LOG_ERROR(Core_ARM11, "Could not write to amiibo file \"{}\"", filePath);
		res = false;
	}

	amiibo_file.Close();
	
	if(!res) {
		FileUtil::Delete(filePath);
	}
	
	return res;
}

bool NfcDevice::LoadAmiibo(std::string filename) {
	bool isGenerated = false;
	EncryptedNTAG215File genFile = {};
	static EncryptedNTAG215File previousFile = {};
	
	LOG_ERROR(Core_ARM11, "LoadAmiibo = {}", filename);
	
	if(filename == "@previous")
	{
		LOG_ERROR(Core_ARM11, "previous amiibo");
		is_write_protected = true;
		memcpy(&tag.raw, &previousFile, sizeof(EncryptedNTAG215File));
	}
	else if(filename.length() == 17 && filename[0] == '@')	// generate from id
	{
		genFile = getAmiibo(filename);
		is_write_protected = true;
		isGenerated = true;
	}
	else
	{
		FileUtil::IOFile amiibo_file(filename, "rb");

		if (!is_initalized) {
			LOG_ERROR(Core_ARM11, "Not initialized");
			return false;
		}

		if (device_state != DeviceState::SearchingForTag) {
			LOG_ERROR(Core_ARM11, "Application is not looking for amiibos, current state {}",
					  device_state);
			return false;
		}

		if (!amiibo_file.IsOpen()) {
			LOG_ERROR(Core_ARM11, "Could not open amiibo file \"{}\"", filename);
			return false;
		}

		if (!amiibo_file.ReadBytes(&tag.file, sizeof(tag.file))) {
			LOG_ERROR(Core_ARM11, "Could not read amiibo data from file \"{}\"", filename);
			tag.file = {};
			return false;
		}		

		is_write_protected = false;
	}
	
	amiibo_filename = filename;
    device_state = DeviceState::TagFound;
    is_tag_in_range = true;
    tag_out_of_range_event->Clear();
    tag_in_range_event->Signal();

    RescheduleTagRemoveEvent();

	if (isGenerated) {
        LOG_INFO(Core_ARM11, "Using generated amiibo");
		encrypted_tag.file = genFile;
		previousFile = encrypted_tag.file;
		
		tag.file = {};
		
        return true;
    }

    LOG_INFO(Core_ARM11, "Loading amiibo with keys");
	if(AmiiboCrypto::IsAmiiboValid(tag.file))
	{
		LOG_INFO(Core_ARM11, "Raw NTAG215 amiibo file");
		encrypted_tag.file = AmiiboCrypto::EncodedDataToNfcData(tag.file);
	}
	else
	{
		memcpy(&encrypted_tag.raw, &tag.raw, sizeof(EncryptedNTAG215File));
	}
	
	tag.file = {};

    return true;
}

void NfcDevice::UnloadAmiibo() {
    is_tag_in_range = false;
    amiibo_filename = "";
    CloseAmiibo();
}

void NfcDevice::CloseAmiibo() {
    if (device_state == DeviceState::NotInitialized || device_state == DeviceState::Initialized ||
        device_state == DeviceState::SearchingForTag || device_state == DeviceState::TagRemoved) {
        return;
    }

    LOG_INFO(Core_ARM11, "Amiibo removed");

    if (device_state == DeviceState::TagMounted ||
        device_state == DeviceState::TagPartiallyMounted) {
        ResetTagScanState();
    }

    device_state = DeviceState::TagRemoved;
    encrypted_tag.file = {};
    tag.file = {};
    tag_in_range_event->Clear();
    tag_out_of_range_event->Signal();
}

Ev NfcDevice::GetActivateEvent() const {
    return tag_in_range_event;
}

Ev NfcDevice::GetDeactivateEvent() const {
    return tag_out_of_range_event;
}

void NfcDevice::Initialize() {
    device_state = DeviceState::Initialized;
    encrypted_tag.file = {};
    tag.file = {};
    is_initalized = true;
}

void NfcDevice::Finalize() {
    if (device_state == DeviceState::TagMounted) {
        ResetTagScanState();
    }
    if (device_state == DeviceState::SearchingForTag || device_state == DeviceState::TagRemoved) {
        StopDetection();
    }
    device_state = DeviceState::NotInitialized;
    connection_state = ConnectionState::Success;
    communication_state = CommunicationState::Idle;
    is_initalized = false;
}

Result NfcDevice::StartCommunication() {
    const auto connection_result = CheckConnectionState();
    if (connection_result.IsError()) {
        return connection_result;
    }

    if (device_state != DeviceState::Initialized ||
        communication_state != CommunicationState::Idle) {
        return ResultInvalidOperation;
    }

    communication_state = CommunicationState::SearchingForAdapter;

    // This is a hack. This mode needs to change when the tag reader has completed the initalization
    communication_state = CommunicationState::Initialized;
    return ResultSuccess;
}

Result NfcDevice::StopCommunication() {
    const auto connection_result = CheckConnectionState();
    if (connection_result.IsError()) {
        return connection_result;
    }

    if (communication_state == CommunicationState::Idle) {
        return ResultInvalidOperation;
    }

    if (device_state == DeviceState::TagMounted ||
        device_state == DeviceState::TagPartiallyMounted) {
        ResetTagScanState();
    }

    device_state = DeviceState::Initialized;
    communication_state = CommunicationState::Idle;
    return ResultSuccess;
}

Result NfcDevice::StartDetection(TagProtocol allowed_protocol) {
    const auto connection_result = CheckConnectionState();
    if (connection_result.IsError()) {
        return connection_result;
    }

    if (device_state != DeviceState::Initialized && device_state != DeviceState::TagRemoved &&
        communication_state != CommunicationState::Initialized) {
        return ResultInvalidOperation;
    }

    // Ensure external device is active
    if (communication_state == CommunicationState::Idle) {
        StartCommunication();
    }

    device_state = DeviceState::SearchingForTag;
    allowed_protocols = allowed_protocol;

    if (is_tag_in_range) {
        LoadAmiibo(amiibo_filename);
    }

    return ResultSuccess;
}

Result NfcDevice::StopDetection() {
    const auto connection_result = CheckConnectionState();
    if (connection_result.IsError()) {
        return connection_result;
    }

    if (device_state == DeviceState::TagMounted ||
        device_state == DeviceState::TagPartiallyMounted) {
        ResetTagScanState();
    }

    if (device_state == DeviceState::TagFound || device_state == DeviceState::SearchingForTag) {
        CloseAmiibo();
    }

    if (device_state == DeviceState::TagFound || device_state == DeviceState::SearchingForTag ||
        device_state == DeviceState::TagRemoved) {
        // TODO: Stop console search mode here
        device_state = DeviceState::Initialized;
        connection_state = ConnectionState::Success;
        return ResultSuccess;
    }

    LOG_ERROR(Core_ARM11, "Wrong device state {}", device_state);
    return ResultInvalidOperation;
}

Result NfcDevice::Flush() {
    if (device_state != DeviceState::TagMounted) {
        LOG_ERROR(Core_ARM11, "Wrong device state {}", device_state);
        const auto connection_result = CheckConnectionState();
        if (connection_result.IsSuccess()) {
            return ResultInvalidOperation;
        }
        return connection_result;
    }

    // Ensure the tag will not be removed in the middle of a write
    RescheduleTagRemoveEvent();

    auto& settings = tag.file.settings;

    const auto& current_date = GetAmiiboDate();
    if (settings.write_date.raw_date != current_date.raw_date) {
        settings.write_date = current_date;
        UpdateSettingsCrc();
    }

    tag.file.write_counter++;

    if (is_write_protected) {
        LOG_ERROR(Core_ARM11, "No keys available skipping write request");
        return ResultSuccess;
    }

	if (!AmiiboCrypto::EncodeAmiibo(tag.file, encrypted_tag.file)) {
		LOG_ERROR(Core_ARM11, "Failed to encode data");
		return ResultOperationFailed;
	}

	if (amiibo_filename.empty()) {
		LOG_ERROR(Core_ARM11, "Tried to use UpdateStoredAmiiboData on a nonexistant file.");
		return ResultOperationFailed;
	}

    // (once per file: the dump as the player had it, kept beside it before the game's first write)
    if (!FileUtil::Exists(amiibo_filename + ".bak") && FileUtil::Exists(amiibo_filename)) {
        FileUtil::Copy(amiibo_filename, amiibo_filename + ".bak");
    }
    FileUtil::IOFile amiibo_file(amiibo_filename, "wb");
    bool write_failed = false;

    if (!amiibo_file.IsOpen()) {
        LOG_ERROR(Core_ARM11, "Could not open amiibo file \"{}\"", amiibo_filename);
        write_failed = true;
    }

	if (!write_failed &&
		!amiibo_file.WriteBytes(&encrypted_tag.file, sizeof(EncryptedNTAG215File))) {
		LOG_ERROR(Core_ARM11, "Could not write to amiibo file \"{}\"", amiibo_filename);
		write_failed = true;
	}

    amiibo_file.Close();

    if (write_failed) {
        return ResultOperationFailed;
    }

    is_data_moddified = false;

    return ResultSuccess;
}

Result NfcDevice::Mount() {
    if (device_state != DeviceState::TagFound) {
        LOG_ERROR(Core_ARM11, "Wrong device state {}", device_state);
        const auto connection_result = CheckConnectionState();
        if (connection_result.IsSuccess()) {
            return ResultInvalidOperation;
        }
        return connection_result;
    }

    if (!AmiiboCrypto::IsAmiiboValid(encrypted_tag.file)) {
        LOG_ERROR(Core_ARM11, "Not an amiibo");
        return ResultNotSupported;
    }

    int dump_kind = 0;
    if (!AmiiboCrypto::DecodeAmiibo(encrypted_tag.file, tag.file, &dump_kind)) {
        LOG_ERROR(Core_ARM11, "Can't decode amiibo {}", device_state);
        return ResultNeedFormat;
    }
    NoteDumpKind(dump_kind);

    device_state = DeviceState::TagMounted;
    return ResultSuccess;
}

Result NfcDevice::MountAmiibo() {
    TagInfo tag_info{};
    const auto result = GetTagInfo(tag_info);

    if (result.IsError()) {
        return result;
    }

    if (tag_info.tag_type != PackedTagType::Type2) {
        return ResultNotSupported;
    }

    return Mount();
}

Result NfcDevice::PartiallyMount() {
    if (device_state != DeviceState::TagFound) {
        LOG_ERROR(Core_ARM11, "Wrong device state {}", device_state);
        const auto connection_result = CheckConnectionState();
        if (connection_result.IsSuccess()) {
            return ResultInvalidOperation;
        }
        return connection_result;
    }

    if (!AmiiboCrypto::IsAmiiboValid(encrypted_tag.file)) {
        LOG_ERROR(Core_ARM11, "Not an amiibo");
        return ResultNotSupported;
    }

    int dump_kind = 0;
    if (!AmiiboCrypto::DecodeAmiibo(encrypted_tag.file, tag.file, &dump_kind)) {
        LOG_ERROR(Core_ARM11, "Can't decode amiibo {}", device_state);
        return ResultNeedFormat;
    }
    NoteDumpKind(dump_kind);

    device_state = DeviceState::TagPartiallyMounted;
    return ResultSuccess;
}

Result NfcDevice::PartiallyMountAmiibo() {
    TagInfo tag_info{};
    const auto result = GetTagInfo(tag_info);

    if (result.IsError()) {
        return result;
    }

    if (tag_info.tag_type != PackedTagType::Type2) {
        return ResultNotSupported;
    }

    return PartiallyMount();
}
Result NfcDevice::ResetTagScanState() {
    if (device_state != DeviceState::TagMounted &&
        device_state != DeviceState::TagPartiallyMounted) {
        LOG_ERROR(Core_ARM11, "Wrong device state {}", device_state);
        const auto connection_result = CheckConnectionState();
        if (connection_result.IsSuccess()) {
            return ResultInvalidOperation;
        }
        return connection_result;
    }

    device_state = DeviceState::TagFound;
    is_app_area_open = false;

    return ResultSuccess;
}

Result NfcDevice::GetTagInfo2(TagInfo2& tag_info) const {
    tag_info = {
        .uuid_length = static_cast<u16>(encrypted_tag.file.uuid.uid.size()),
        .tag_type = PackedTagType::Type2,
        .uuid = encrypted_tag.file.uuid.uid,
        .extra_data = {}, // Used on non amiibo tags
        .protocol = TagProtocol::None,
        .extra_data2 = {}, // Used on non amiibo tags
    };

    return ResultSuccess;
}

Result NfcDevice::GetTagInfo(TagInfo& tag_info) const {
    if (device_state != DeviceState::TagFound && device_state != DeviceState::TagMounted &&
        device_state != DeviceState::TagPartiallyMounted) {
        LOG_ERROR(Core_ARM11, "Wrong device state {}", device_state);
        const auto connection_result = CheckConnectionState();
        if (connection_result.IsSuccess()) {
            return ResultInvalidOperation;
        }
        return connection_result;
    }

    tag_info = {
        .uuid_length = static_cast<u16>(encrypted_tag.file.uuid.uid.size()),
        .protocol = PackedTagProtocol::None,
        .tag_type = PackedTagType::Type2,
        .uuid = encrypted_tag.file.uuid.uid,
        .extra_data = {}, // Used on non amiibo tags
    };

    return ResultSuccess;
}

Result NfcDevice::GetCommonInfo(CommonInfo& common_info) const {
    if (device_state != DeviceState::TagMounted) {
        LOG_ERROR(Core_ARM11, "Wrong device state {}", device_state);
        const auto connection_result = CheckConnectionState();
        if (connection_result.IsSuccess()) {
            return ResultInvalidOperation;
        }
        return connection_result;
    }

    const auto& settings = tag.file.settings;
    const auto& model_info_data = tag.file.model_info;

    // TODO: Validate this data
    common_info = {
        .last_write_date = settings.write_date.GetWriteDate(),
        .application_write_counter = tag.file.application_write_counter,
        .character_id = model_info_data.character_id,
        .character_variant = model_info_data.character_variant,
        .series = model_info_data.series,
        .model_number = model_info_data.model_number,
        .amiibo_type = model_info_data.amiibo_type,
        .version = tag.file.amiibo_version,
        .application_area_size = sizeof(ApplicationArea),
    };

    return ResultSuccess;
}

Result NfcDevice::GetModelInfo(ModelInfo& model_info) const {
    if (device_state != DeviceState::TagMounted &&
        device_state != DeviceState::TagPartiallyMounted) {
        LOG_ERROR(Core_ARM11, "Wrong device state {}", device_state);
        const auto connection_result = CheckConnectionState();
        if (connection_result.IsSuccess()) {
            return ResultInvalidOperation;
        }
        return connection_result;
    }

    const auto& model_info_data = encrypted_tag.file.user_memory.model_info;
    model_info = {
        .character_id = model_info_data.character_id,
        .character_variant = model_info_data.character_variant,
        .series = model_info_data.series,
        .model_number = model_info_data.model_number,
        .amiibo_type = model_info_data.amiibo_type,
    };

    return ResultSuccess;
}

Result NfcDevice::GetRegisterInfo(RegisterInfo& register_info) const {
    if (device_state != DeviceState::TagMounted) {
        LOG_ERROR(Core_ARM11, "Wrong device state {}", device_state);
        const auto connection_result = CheckConnectionState();
        if (connection_result.IsSuccess()) {
            return ResultInvalidOperation;
        }
        return connection_result;
    }

    if (tag.file.settings.settings.amiibo_initialized == 0)
	{
        register_info = {};
    }
	else
	{
		const auto& settings = tag.file.settings;

		// TODO: Validate this data
		register_info = {
			.mii_data = tag.file.owner_mii,
			.amiibo_name = settings.amiibo_name,
			.flags = static_cast<u8>(settings.settings.raw & 0xf),
			.font_region = settings.country_code_id,
			.creation_date = settings.init_date.GetWriteDate(),
		};
	}

    return ResultSuccess;
}

Result NfcDevice::GetAdminInfo(AdminInfo& admin_info) const {
    if (device_state != DeviceState::TagMounted) {
        LOG_ERROR(Core_ARM11, "Wrong device state {}", device_state);
        const auto connection_result = CheckConnectionState();
        if (connection_result.IsSuccess()) {
            return ResultInvalidOperation;
        }
        return connection_result;
    }

    u8 flags = static_cast<u8>(tag.file.settings.settings.raw >> 0x4);
    if (tag.file.settings.settings.amiibo_initialized == 0) {
        flags = flags & 0xfe;
    }

    u64 application_id = 0;
    u32 application_area_id = 0;
    AppAreaVersion app_area_version = AppAreaVersion::NotSet;
    if (tag.file.settings.settings.appdata_initialized != 0) {
        application_id = tag.file.application_id;
        app_area_version =
            static_cast<AppAreaVersion>(application_id >> application_id_version_offset & 0xf);

        switch (app_area_version) {
        case AppAreaVersion::Nintendo3DS:
        case AppAreaVersion::Nintendo3DSv2:
            app_area_version = AppAreaVersion::Nintendo3DS;
            break;
        case AppAreaVersion::NintendoWiiU:
            app_area_version = AppAreaVersion::NintendoWiiU;
            break;
        default:
            app_area_version = AppAreaVersion::NotSet;
            break;
        }

        // Restore application id to original value
        if (application_id >> 0x38 != 0) {
            const u8 application_byte = tag.file.application_id_byte & 0xf;
            application_id = RemoveVersionByte(application_id) |
                             (static_cast<u64>(application_byte) << application_id_version_offset);
        }

        application_area_id = tag.file.application_area_id;
    }

    // TODO: Validate this data
    admin_info = {
        .application_id = application_id,
        .application_area_id = application_area_id,
        .crc_counter = tag.file.settings.crc_counter,
        .flags = flags,
        .tag_type = PackedTagType::Type2,
        .app_area_version = app_area_version,
    };

    return ResultSuccess;
}

Result NfcDevice::DeleteRegisterInfo() {
    // This is a hack to get around a HW issue
    if (device_state == DeviceState::TagFound) {
        Mount();
    }

    if (device_state != DeviceState::TagMounted) {
        LOG_ERROR(Core_ARM11, "Wrong device state {}", device_state);
        const auto connection_result = CheckConnectionState();
        if (connection_result.IsSuccess()) {
            return ResultInvalidOperation;
        }
        return connection_result;
    }

    if (tag.file.settings.settings.amiibo_initialized == 0) {
        return ResultNeedRegister;
    }

    CryptoPP::AutoSeededRandomPool rng;
    const std::size_t mii_data_size = sizeof(tag.file.owner_mii);
    std::array<CryptoPP::byte, mii_data_size> buffer{};
    rng.GenerateBlock(buffer.data(), mii_data_size);

    memcpy(&tag.file.owner_mii, buffer.data(), mii_data_size);
    memcpy(&tag.file.settings.amiibo_name, buffer.data(), sizeof(tag.file.settings.amiibo_name));
    tag.file.unknown = rng.GenerateByte();
    tag.file.unknown2[0] = rng.GenerateWord32();
    tag.file.unknown2[1] = rng.GenerateWord32();
    tag.file.register_info_crc = rng.GenerateWord32();
    tag.file.settings.init_date.raw_date = static_cast<u32>(rng.GenerateWord32());
    tag.file.settings.settings.font_region.Assign(0);
    tag.file.settings.settings.amiibo_initialized.Assign(0);
    tag.file.settings.country_code_id = 0;

    return Flush();
}

Result NfcDevice::SetRegisterInfoPrivate(const RegisterInfoPrivate& register_info) {
    if (device_state != DeviceState::TagMounted) {
        LOG_ERROR(Core_ARM11, "Wrong device state {}", device_state);
        const auto connection_result = CheckConnectionState();
        if (connection_result.IsSuccess()) {
            return ResultInvalidOperation;
        }
        return connection_result;
    }

    auto& settings = tag.file.settings;

    if (tag.file.settings.settings.amiibo_initialized == 0) {
        settings.init_date = GetAmiiboDate();
        settings.write_date = GetAmiiboDate();
    }

    settings.amiibo_name = register_info.amiibo_name;
    tag.file.owner_mii = register_info.mii_data;
    tag.file.owner_mii.FixChecksum();
    tag.file.mii_extension = {};
    tag.file.unknown = 0;
    tag.file.unknown2 = {};
    settings.country_code_id = 0;
    settings.settings.font_region.Assign(0);
    settings.settings.amiibo_initialized.Assign(1);

    UpdateRegisterInfoCrc();

    return Flush();
}

Result NfcDevice::RestoreAmiibo() {
    if (device_state != DeviceState::TagMounted) {
        LOG_ERROR(Core_ARM11, "Wrong device state {}", device_state);
        const auto connection_result = CheckConnectionState();
        if (connection_result.IsSuccess()) {
            return ResultInvalidOperation;
        }
        return connection_result;
    }

    // TODO: Load amiibo from backup on system
    LOG_ERROR(Core_ARM11, "Not Implemented");
    return ResultSuccess;
}

Result NfcDevice::Format() {
    auto Result = DeleteApplicationArea();
    auto Result2 = DeleteRegisterInfo();

    if (Result.IsError()) {
        return Result;
    }

    if (Result2.IsError()) {
        return Result2;
    }

    return ResultSuccess;
}

Result NfcDevice::OpenApplicationArea(u32 access_id) {
    if (device_state != DeviceState::TagMounted) {
        LOG_ERROR(Core_ARM11, "Wrong device state {}", device_state);
        const auto connection_result = CheckConnectionState();
        if (connection_result.IsSuccess()) {
            return ResultInvalidOperation;
        }
        return connection_result;
    }

    if (tag.file.settings.settings.appdata_initialized.Value() == 0) {
        LOG_WARNING(Core_ARM11, "Application area is not initialized");
        return ResultNeedCreate;
    }

    if (tag.file.application_area_id != access_id) {
        LOG_WARNING(Core_ARM11, "Wrong application area id");
        return ResultAccessIdMisMatch;
    }

    is_app_area_open = true;

    return ResultSuccess;
}

Result NfcDevice::GetApplicationAreaId(u32& application_area_id) const {
    application_area_id = {};

    if (device_state != DeviceState::TagMounted) {
        LOG_ERROR(Core_ARM11, "Wrong device state {}", device_state);
        const auto connection_result = CheckConnectionState();
        if (connection_result.IsSuccess()) {
            return ResultInvalidOperation;
        }
        return connection_result;
    }

    if (tag.file.settings.settings.appdata_initialized.Value() == 0) {
        LOG_WARNING(Core_ARM11, "Application area is not initialized");
        return ResultNeedCreate;
    }

    application_area_id = tag.file.application_area_id;

    return ResultSuccess;
}

Result NfcDevice::GetApplicationArea(std::vector<u8>& data) const {
    if (device_state != DeviceState::TagMounted) {
        LOG_ERROR(Core_ARM11, "Wrong device state {}", device_state);
        const auto connection_result = CheckConnectionState();
        if (connection_result.IsSuccess()) {
            return ResultInvalidOperation;
        }
        return connection_result;
    }

    if (!is_app_area_open) {
        LOG_ERROR(Core_ARM11, "Application area is not open");
        return ResultInvalidOperation;
    }

    if (tag.file.settings.settings.appdata_initialized.Value() == 0) {
        LOG_ERROR(Core_ARM11, "Application area is not initialized");
        return ResultNeedCreate;
    }

    if (data.size() > sizeof(ApplicationArea)) {
        data.resize(sizeof(ApplicationArea));
    }

    memcpy(data.data(), tag.file.application_area.data(), data.size());

    return ResultSuccess;
}

Result NfcDevice::SetApplicationArea(std::span<const u8> data) {
    if (device_state != DeviceState::TagMounted) {
        LOG_ERROR(Core_ARM11, "Wrong device state {}", device_state);
        const auto connection_result = CheckConnectionState();
        if (connection_result.IsSuccess()) {
            return ResultInvalidOperation;
        }
        return connection_result;
    }

    if (data.size() == 0) {
        LOG_ERROR(Core_ARM11, "Data buffer is null");
        return ResultInvalidArgument;
    }

    if (data.size() > sizeof(ApplicationArea)) {
        LOG_ERROR(Core_ARM11, "Wrong data size {}", data.size());
        return ResultInvalidArgumentValue;
    }

    if (!is_app_area_open) {
        LOG_ERROR(Core_ARM11, "Application area is not open");
        return ResultInvalidOperation;
    }

    if (tag.file.settings.settings.appdata_initialized.Value() == 0) {
        LOG_ERROR(Core_ARM11, "Application area is not initialized");
        return ResultNeedCreate;
    }

    std::memcpy(tag.file.application_area.data(), data.data(), data.size());

    // Fill remaining data with random numbers
    CryptoPP::AutoSeededRandomPool rng;
    const std::size_t data_size = sizeof(ApplicationArea) - data.size();
    std::vector<CryptoPP::byte> buffer(data_size);
    rng.GenerateBlock(buffer.data(), data_size);
    memcpy(tag.file.application_area.data() + data.size(), buffer.data(), data_size);

    if (tag.file.application_write_counter != counter_limit) {
        tag.file.application_write_counter++;
    }

    is_data_moddified = true;

    return ResultSuccess;
}

Result NfcDevice::CreateApplicationArea(u32 access_id, std::span<const u8> data) {
    if (device_state != DeviceState::TagMounted) {
        LOG_ERROR(Core_ARM11, "Wrong device state {}", device_state);
        const auto connection_result = CheckConnectionState();
        if (connection_result.IsSuccess()) {
            return ResultInvalidOperation;
        }
        return connection_result;
    }

    if (tag.file.settings.settings.appdata_initialized.Value() != 0) {
        LOG_ERROR(Core_ARM11, "Application area already exist");
        return ResultAlreadyCreated;
    }

    return RecreateApplicationArea(access_id, data);
}

Result NfcDevice::RecreateApplicationArea(u32 access_id, std::span<const u8> data) {
    if (device_state != DeviceState::TagMounted) {
        LOG_ERROR(Core_ARM11, "Wrong device state {}", device_state);
        const auto connection_result = CheckConnectionState();
        if (connection_result.IsSuccess()) {
            return ResultInvalidOperation;
        }
        return connection_result;
    }

    if (data.size() > sizeof(ApplicationArea)) {
        LOG_ERROR(Core_ARM11, "Wrong data size {}", data.size());
        return ResultInvalidArgumentValue;
    }

    if (is_app_area_open) {
        LOG_ERROR(Core_ARM11, "Application area is open");
        return ResultInvalidOperation;
    }

    std::memcpy(tag.file.application_area.data(), data.data(), data.size());

    // Fill remaining data with random numbers
    CryptoPP::AutoSeededRandomPool rng;
    const std::size_t data_size = sizeof(ApplicationArea) - data.size();
    std::vector<CryptoPP::byte> buffer(data_size);
    rng.GenerateBlock(buffer.data(), data_size);
    memcpy(tag.file.application_area.data() + data.size(), buffer.data(), data_size);

    if (tag.file.application_write_counter != counter_limit) {
        tag.file.application_write_counter++;
    }

    u64 application_id{};
    if ((application_id = os.TitleId()) != 0) {
        tag.file.application_id_byte =
            static_cast<u8>(application_id >> application_id_version_offset & 0xf);
        tag.file.application_id =
            RemoveVersionByte(application_id) |
            (static_cast<u64>(AppAreaVersion::Nintendo3DSv2) << application_id_version_offset);
    }
    tag.file.settings.settings.appdata_initialized.Assign(1);
    tag.file.application_area_id = access_id;
    tag.file.unknown = {};
    tag.file.unknown2 = {};

    UpdateRegisterInfoCrc();

    return Flush();
}

Result NfcDevice::DeleteApplicationArea() {
    // This is a hack to get around a HW issue
    if (device_state == DeviceState::TagFound) {
        Mount();
    }

    if (device_state != DeviceState::TagMounted) {
        LOG_ERROR(Core_ARM11, "Wrong device state {}", device_state);
        const auto connection_result = CheckConnectionState();
        if (connection_result.IsSuccess()) {
            return ResultInvalidOperation;
        }
        return connection_result;
    }

    if (tag.file.settings.settings.appdata_initialized == 0) {
        return ResultNeedCreate;
    }

    CryptoPP::AutoSeededRandomPool rng;
    constexpr std::size_t data_size = sizeof(ApplicationArea);
    std::array<CryptoPP::byte, data_size> buffer{};
    rng.GenerateBlock(buffer.data(), data_size);

    if (tag.file.application_write_counter != counter_limit) {
        tag.file.application_write_counter++;
    }

    // Reset data with random bytes
    memcpy(tag.file.application_area.data(), buffer.data(), data_size); //
    memcpy(&tag.file.application_id, buffer.data(), sizeof(u64));
    tag.file.application_area_id = rng.GenerateWord32();
    tag.file.application_id_byte = rng.GenerateByte();
    tag.file.settings.settings.appdata_initialized.Assign(0);
    tag.file.unknown = {};
    tag.file.unknown2 = {};
    is_app_area_open = false;

    UpdateRegisterInfoCrc();

    return Flush();
}

Result NfcDevice::ApplicationAreaExist(bool& has_application_area) {
    if (device_state != DeviceState::TagMounted) {
        LOG_ERROR(Core_ARM11, "Wrong device state {}", device_state);
        const auto connection_result = CheckConnectionState();
        if (connection_result.IsSuccess()) {
            return ResultInvalidOperation;
        }
        return connection_result;
    }

    has_application_area = tag.file.settings.settings.appdata_initialized.Value() != 0;

    return ResultSuccess;
}

constexpr u32 NfcDevice::GetApplicationAreaSize() const {
    return sizeof(ApplicationArea);
}

DeviceState NfcDevice::GetCurrentState() const {
    return device_state;
}

Result NfcDevice::GetCommunicationStatus(CommunicationState& status) const {
    if (communication_state == CommunicationState::Idle ||
        communication_state == CommunicationState::SearchingForAdapter) {
        status = communication_state;
        return ResultSuccess;
    }

    if (communication_state == CommunicationState::Initialized ||
        communication_state == CommunicationState::Active) {
        status = CommunicationState::Initialized;
        return ResultSuccess;
    }

    return ResultInvalidOperation;
}

Result NfcDevice::CheckConnectionState() const {
    if (connection_state == ConnectionState::Lost) {
        return ResultSleep;
    }

    if (connection_state == ConnectionState::NoAdapter) {
        return ResultWifiOff;
    }

    return ResultSuccess;
}

void NfcDevice::SetAmiiboName(AmiiboSettings& settings, const AmiiboName& amiibo_name) {
    // Convert from little endian to big endian
    for (std::size_t i = 0; i < amiibo_name_length; i++) {
        settings.amiibo_name[i] = static_cast<u16_be>(amiibo_name[i]);
    }
}

time_t NfcDevice::GetCurrentTime() const {
    // (the second of the two clock entries of the system's shared page, as the game sees it)
    u64 date_time = 0;
    os.ReadBlock(0x1FF81040, &date_time, 8);
    const auto console_time = date_time / 1000;

    // 3DS console time uses Jan 1 1900 as internal epoch,
    // so we use the seconds between 1900 and 2000 as base console time
    constexpr u64 START_DATE = 3155673600ULL;

    // 3DS system does't allow user to set a time before Jan 1 2000,
    // so we use it as an auxiliary epoch to calculate the console time.
    std::tm epoch_tm;
    epoch_tm.tm_sec = 0;
    epoch_tm.tm_min = 0;
    epoch_tm.tm_hour = 0;
    epoch_tm.tm_mday = 1;
    epoch_tm.tm_mon = 0;
    epoch_tm.tm_year = 100;
    epoch_tm.tm_isdst = 0;
    s64 epoch = std::mktime(&epoch_tm);
    return static_cast<time_t>(console_time - START_DATE + epoch);
}

AmiiboDate NfcDevice::GetAmiiboDate() const {
    auto now = GetCurrentTime();
    tm local_tm = *localtime(&now);
    AmiiboDate amiibo_date{};

    amiibo_date.SetYear(static_cast<u16>(local_tm.tm_year + 1900));
    amiibo_date.SetMonth(static_cast<u8>(local_tm.tm_mon + 1));
    amiibo_date.SetDay(static_cast<u8>(local_tm.tm_mday));

    return amiibo_date;
}

u64 NfcDevice::RemoveVersionByte(u64 application_id) const {
    return application_id & ~(0xfULL << application_id_version_offset);
}

void NfcDevice::UpdateSettingsCrc() {
    auto& settings = tag.file.settings;

    if (settings.crc_counter != counter_limit) {
        settings.crc_counter++;
    }

    // TODO: this reads data from a global, find what it is
    std::array<u8, 8> unknown_input{};
    boost::crc_32_type crc;
    crc.process_bytes(&unknown_input, sizeof(unknown_input));
    settings.crc = crc.checksum();
}

void NfcDevice::UpdateRegisterInfoCrc() {
#pragma pack(push, 1)
    struct CrcData {
        Mii::ChecksummedMiiData mii;
        u8 application_id_byte;
        u8 unknown;
        u64 mii_extension;
        std::array<u32, 0x5> unknown2;
    };
    static_assert(sizeof(CrcData) == 0x7e, "CrcData is an invalid size");
#pragma pack(pop)

    const CrcData crc_data{
        .mii = tag.file.owner_mii,
        .application_id_byte = tag.file.application_id_byte,
        .unknown = tag.file.unknown,
        .mii_extension = tag.file.mii_extension,
        .unknown2 = tag.file.unknown2,
    };

    boost::crc_32_type crc;
    crc.process_bytes(&crc_data, sizeof(CrcData));
    tag.file.register_info_crc = crc.checksum();
}

void NfcDevice::BuildAmiiboWithoutKeys() {
    auto& settings = tag.file.settings;
    const auto default_mii = GetStandardMiiResult();

    tag.file = AmiiboCrypto::NfcDataToEncodedData(encrypted_tag.file);

    // Common info
    tag.file.write_counter = 0;
    tag.file.amiibo_version = 0;
    settings.write_date = GetAmiiboDate();

    // Register info
    SetAmiiboName(settings, {'c', 'i', 't', 'r', 'A', 'm', 'i', 'i', 'b', 'o'});
    settings.settings.font_region.Assign(0);
    settings.init_date = GetAmiiboDate();
    tag.file.owner_mii = default_mii.selected_mii_data;

    // Admin info
    settings.settings.amiibo_initialized.Assign(1);
    settings.settings.appdata_initialized.Assign(0);
}

void NfcDevice::RescheduleTagRemoveEvent() {
    /// The interval at which the amiibo will be removed automatically 3s
    static constexpr u64 amiibo_removal_interval = msToCycles(3 * 1000);

    remove_serial++;

    if (device_state != DeviceState::TagFound && device_state != DeviceState::TagMounted &&
        device_state != DeviceState::TagPartiallyMounted) {
        return;
    }

    os.AfterTicks(static_cast<s64>(amiibo_removal_interval), [this, alive = std::weak_ptr<int>(life), mine = remove_serial] {
        if (!alive.expired() && remove_serial == mine) {
            UnloadAmiibo();
        }
    });
}


// ---- the service ----
class Nfc final : public Service, public AmiiboSlot {
public:
    explicit Nfc(Host& os_) : os(os_), device(os_) {
        before = g_slot.exchange(this);
    }
    ~Nfc() override {
        AmiiboSlot* self = this;
        g_slot.compare_exchange_strong(self, before);
    }

    void Handle(Request& r) override {
        switch (r.Command()) {
        case 0x0001:
            Initialize(r);
            break;
        case 0x0002:
            Finalize(r);
            break;
        case 0x0003:
            Connect(r);
            break;
        case 0x0004:
            Disconnect(r);
            break;
        case 0x0005:
            StartDetection(r);
            break;
        case 0x0006:
            StopDetection(r);
            break;
        case 0x0007:
            Mount(r);
            break;
        case 0x0008:
            Unmount(r);
            break;
        case 0x0009:
            Flush(r);
            break;
        case 0x000B:
            GetActivateEvent(r);
            break;
        case 0x000C:
            GetDeactivateEvent(r);
            break;
        case 0x000D:
            GetStatus(r);
            break;
        case 0x000F:
            GetTargetConnectionStatus(r);
            break;
        case 0x0010:
            GetTagInfo2(r);
            break;
        case 0x0011:
            GetTagInfo(r);
            break;
        case 0x0012:
            GetConnectResult(r);
            break;
        case 0x0013:
            OpenApplicationArea(r);
            break;
        case 0x0014:
            CreateApplicationArea(r);
            break;
        case 0x0015:
            ReadApplicationArea(r);
            break;
        case 0x0016:
            WriteApplicationArea(r);
            break;
        case 0x0017:
            GetNfpRegisterInfo(r);
            break;
        case 0x0018:
            GetNfpCommonInfo(r);
            break;
        case 0x0019:
            InitializeCreateInfo(r);
            break;
        case 0x001A:
            MountRom(r);
            break;
        case 0x001B:
            GetIdentificationBlock(r);
            break;
        default:
            Unknown(r, "nfc:u");
        }
    }

    // The player's side (the window's amiibo menu; called with the system lock held, like a request)
    bool Searching() override {
        return device.GetCurrentState() == DeviceState::SearchingForTag;
    }
    bool Active() override {
        const auto state = device.GetCurrentState();
        return state == DeviceState::TagFound || state == DeviceState::TagMounted || state == DeviceState::TagPartiallyMounted;
    }
    bool Load(const std::string& path) override {
        return device.LoadAmiibo(path);
    }
    void Remove() override {
        device.UnloadAmiibo();
    }

private:
    void Initialize(Request& r) {
        Rp rp(r);
        const auto communication_mode = rp.PopEnum<CommunicationMode>();

        LOG_INFO(Core_ARM11, "called, communication_mode={}", communication_mode);

        Rb rb = rp.MakeBuilder(1, 0);

        if (nfc_mode != CommunicationMode::NotInitialized) {
            rb.Push(ResultInvalidOperation);
            return;
        }

        Result result = ResultSuccess;
        switch (communication_mode) {
        case CommunicationMode::Ntag:
        case CommunicationMode::Amiibo:
            device.Initialize();
            break;
        case CommunicationMode::TrainTag:
            LOG_ERROR(Core_ARM11, "CommunicationMode  {} not implemented", communication_mode);
            break;
        default:
            result = ResultInvalidArgumentValue;
            break;
        }

        if (result.IsSuccess()) {
            nfc_mode = communication_mode;
        }

        rb.Push(result);
    }

    void Finalize(Request& r) {
        Rp rp(r);
        const auto communication_mode = rp.PopEnum<CommunicationMode>();

        LOG_INFO(Core_ARM11, "called, communication_mode={}", communication_mode);

        Rb rb = rp.MakeBuilder(1, 0);

        if (nfc_mode != communication_mode) {
            rb.Push(ResultInvalidOperation);
            return;
        }

        Result result = ResultSuccess;
        switch (communication_mode) {
        case CommunicationMode::Ntag:
        case CommunicationMode::Amiibo:
            device.Finalize();
            break;
        case CommunicationMode::TrainTag:
            LOG_ERROR(Core_ARM11, "CommunicationMode  {} not implemented", communication_mode);
            break;
        default:
            result = ResultInvalidArgumentValue;
            break;
        }

        if (result.IsSuccess()) {
            nfc_mode = CommunicationMode::NotInitialized;
        }

        rb.Push(result);
    }

    void Connect(Request& r) {
        Rp rp(r);

        LOG_WARNING(Core_ARM11, "(STUBBED) called");

        Rb rb = rp.MakeBuilder(1, 0);
        if (nfc_mode == CommunicationMode::TrainTag) {
            LOG_ERROR(Core_ARM11, "CommunicationMode  {} not implemented", nfc_mode);
            rb.Push(ResultSuccess);
            return;
        }

        // TODO: call start communication instead
        const auto result = device.StartCommunication();
        rb.Push(result);
    }

    void Disconnect(Request& r) {
        Rp rp(r);

        LOG_WARNING(Core_ARM11, "(STUBBED) called");

        Rb rb = rp.MakeBuilder(1, 0);
        if (nfc_mode == CommunicationMode::TrainTag) {
            LOG_ERROR(Core_ARM11, "CommunicationMode  {} not implemented", nfc_mode);
            rb.Push(ResultSuccess);
            return;
        }

        // TODO: call stop communication instead
        const auto result = device.StopCommunication();
        rb.Push(result);
    }

    void StartDetection(Request& r) {
        Rp rp(r);
        u16 in_val = rp.Pop<u16>();

        LOG_INFO(Core_ARM11, "called, in_val={:04x}", in_val);

        Result result = ResultSuccess;
        switch (nfc_mode) {
        case CommunicationMode::Ntag:
        case CommunicationMode::Amiibo:
            // in_val probably correlates to the tag protocol to be detected
            result = device.StartDetection(TagProtocol::All);
            break;
        default:
            result = ResultInvalidArgumentValue;
            break;
        }

        Rb rb = rp.MakeBuilder(1, 0);
        rb.Push(result);
    }

    void StopDetection(Request& r) {
        Rp rp(r);

        LOG_INFO(Core_ARM11, "called");

        Result result = ResultSuccess;
        switch (nfc_mode) {
        case CommunicationMode::Ntag:
        case CommunicationMode::Amiibo:
            result = device.StopDetection();
            break;
        case CommunicationMode::TrainTag:
            LOG_ERROR(Core_ARM11, "CommunicationMode  {} not implemented", nfc_mode);
            break;
        default:
            result = ResultInvalidOperation;
            break;
        }

        Rb rb = rp.MakeBuilder(1, 0);
        rb.Push(result);
    }

    void Mount(Request& r) {
        Rp rp(r);

        LOG_INFO(Core_ARM11, "called");

        device.RescheduleTagRemoveEvent();

        Result result = ResultSuccess;
        switch (nfc_mode) {
        case CommunicationMode::Ntag:
            result = device.Mount();
            break;
        case CommunicationMode::Amiibo:
            result = device.MountAmiibo();
            break;
        default:
            result = ResultInvalidOperation;
            break;
        }

        Rb rb = rp.MakeBuilder(1, 0);
        rb.Push(result);
    }

    void Unmount(Request& r) {
        Rp rp(r);

        LOG_INFO(Core_ARM11, "called");

        Result result = ResultSuccess;
        switch (nfc_mode) {
        case CommunicationMode::Ntag:
        case CommunicationMode::Amiibo:
            result = device.ResetTagScanState();
            break;
        default:
            result = ResultInvalidOperation;
            break;
        }

        Rb rb = rp.MakeBuilder(1, 0);
        rb.Push(result);
    }

    void Flush(Request& r) {
        Rp rp(r);

        LOG_INFO(Core_ARM11, "called");

        Result result = ResultSuccess;
        switch (nfc_mode) {
        case CommunicationMode::Ntag:
            LOG_ERROR(Core_ARM11, "CommunicationMode  {} not implemented", nfc_mode);
            break;
        case CommunicationMode::Amiibo:
            result = device.Flush();
            break;
        default:
            result = ResultInvalidOperation;
            break;
        }

        Rb rb = rp.MakeBuilder(1, 0);
        rb.Push(result);
    }

    void GetActivateEvent(Request& r) {
        Rp rp(r);

        LOG_INFO(Core_ARM11, "called");

        if (nfc_mode == CommunicationMode::TrainTag) {
            LOG_ERROR(Core_ARM11, "CommunicationMode  {} not implemented", nfc_mode);
            Rb rb = rp.MakeBuilder(1, 0);
            rb.Push(ResultInvalidOperation);
            return;
        }

        Rb rb = rp.MakeBuilder(1, 2);
        rb.Push(ResultSuccess);
        rb.PushCopyObjects(device.GetActivateEvent());
    }

    void GetDeactivateEvent(Request& r) {
        Rp rp(r);

        LOG_INFO(Core_ARM11, "called");

        if (nfc_mode == CommunicationMode::TrainTag) {
            LOG_ERROR(Core_ARM11, "CommunicationMode  {} not implemented", nfc_mode);
            Rb rb = rp.MakeBuilder(1, 0);
            rb.Push(ResultInvalidOperation);
            return;
        }

        Rb rb = rp.MakeBuilder(1, 2);
        rb.Push(ResultSuccess);
        rb.PushCopyObjects(device.GetDeactivateEvent());
    }

    void GetStatus(Request& r) {
        Rp rp(r);
        DeviceState state = DeviceState::NotInitialized;

        LOG_DEBUG(Core_ARM11, "called");

        if (nfc_mode == CommunicationMode::TrainTag) {
            LOG_ERROR(Core_ARM11, "CommunicationMode  {} not implemented", nfc_mode);
        } else {
            state = device.GetCurrentState();
        }

        Rb rb = rp.MakeBuilder(2, 0);
        rb.Push(ResultSuccess);
        rb.PushEnum(state);
    }

    void GetTargetConnectionStatus(Request& r) {
        Rp rp(r);

        LOG_DEBUG(Core_ARM11, "called");

        if (nfc_mode == CommunicationMode::TrainTag) {
            LOG_ERROR(Core_ARM11, "CommunicationMode  {} not implemented", nfc_mode);
            Rb rb = rp.MakeBuilder(2, 0);
            rb.Push(ResultSuccess);
            rb.PushEnum(CommunicationState::Idle);
            return;
        }

        CommunicationState status{};
        const auto result = device.GetCommunicationStatus(status);
        Rb rb = rp.MakeBuilder(2, 0);
        rb.Push(result);
        rb.PushEnum(status);
    }

    void GetTagInfo2(Request& r) {
        Rp rp(r);

        LOG_INFO(Core_ARM11, "called");

        device.RescheduleTagRemoveEvent();

        if (nfc_mode == CommunicationMode::TrainTag) {
            LOG_ERROR(Core_ARM11, "CommunicationMode  {} not implemented", nfc_mode);
            Rb rb = rp.MakeBuilder(25, 0);
            rb.Push(ResultSuccess);
            rb.PushRaw<TagInfo2>({});
            return;
        }

        TagInfo2 tag_info{};
        const auto result = device.GetTagInfo2(tag_info);
        Rb rb = rp.MakeBuilder(25, 0);
        rb.Push(result);
        rb.PushRaw<TagInfo2>(tag_info);
    }

    void GetTagInfo(Request& r) {
        Rp rp(r);

        LOG_INFO(Core_ARM11, "called");

        device.RescheduleTagRemoveEvent();

        if (nfc_mode == CommunicationMode::TrainTag) {
            LOG_ERROR(Core_ARM11, "CommunicationMode  {} not implemented", nfc_mode);
            Rb rb = rp.MakeBuilder(12, 0);
            rb.Push(ResultSuccess);
            rb.PushRaw<TagInfo>({});
            return;
        }

        TagInfo tag_info{};
        const auto result = device.GetTagInfo(tag_info);
        Rb rb = rp.MakeBuilder(12, 0);
        rb.Push(result);
        rb.PushRaw<TagInfo>(tag_info);
    }

    void GetConnectResult(Request& r) {
        Rp rp(r);

        Rb rb = rp.MakeBuilder(2, 0);
        rb.Push(ResultSuccess);
        rb.Push(0);
        LOG_WARNING(Core_ARM11, "(STUBBED) called");
    }

    void OpenApplicationArea(Request& r) {
        Rp rp(r);
        u32 access_id = rp.Pop<u32>();

        LOG_INFO(Core_ARM11, "called, access_id={}", access_id);

        device.RescheduleTagRemoveEvent();

        if (nfc_mode != CommunicationMode::Amiibo) {
            Rb rb = rp.MakeBuilder(1, 0);
            rb.Push(ResultInvalidOperation);
            return;
        }

        const auto result = device.OpenApplicationArea(access_id);

        Rb rb = rp.MakeBuilder(1, 0);
        rb.Push(result);
    }

    void CreateApplicationArea(Request& r) {
        Rp rp(r);
        u32 access_id = rp.Pop<u32>();
        u32 size = rp.Pop<u32>();
        std::vector<u8> buffer = rp.PopStaticBuffer();

        LOG_INFO(Core_ARM11, "called, size={}", size);

        if (buffer.size() > size) {
            buffer.resize(size);
        }

        if (nfc_mode != CommunicationMode::Amiibo) {
            Rb rb = rp.MakeBuilder(1, 0);
            rb.Push(ResultInvalidOperation);
            return;
        }

        const auto result = device.CreateApplicationArea(access_id, buffer);

        Rb rb = rp.MakeBuilder(1, 0);
        rb.Push(result);
    }

    void ReadApplicationArea(Request& r) {
        Rp rp(r);
        u32 size = rp.Pop<u32>();

        LOG_INFO(Core_ARM11, "called, size={}", size);

        device.RescheduleTagRemoveEvent();

        if (nfc_mode != CommunicationMode::Amiibo) {
            Rb rb = rp.MakeBuilder(1, 0);
            rb.Push(ResultInvalidOperation);
            return;
        }

        std::vector<u8> buffer(size);
        const auto result = device.GetApplicationArea(buffer);

        Rb rb = rp.MakeBuilder(1, 2);
        rb.Push(result);
        rb.PushStaticBuffer(buffer, 0);
    }

    void WriteApplicationArea(Request& r) {
        Rp rp(r);
        u32 size = rp.Pop<u32>();
        std::vector<u8> tag_uuid_info = rp.PopStaticBuffer();
        std::vector<u8> buffer = rp.PopStaticBuffer();

        LOG_INFO(Core_ARM11, "called, size={}", size);

        if (buffer.size() > size) {
            buffer.resize(size);
        }

        if (nfc_mode != CommunicationMode::Amiibo) {
            Rb rb = rp.MakeBuilder(1, 0);
            rb.Push(ResultInvalidOperation);
            return;
        }

        const auto result = device.SetApplicationArea(buffer);

        Rb rb = rp.MakeBuilder(1, 0);
        rb.Push(result);
    }

    void GetNfpRegisterInfo(Request& r) {
        Rp rp(r);

        LOG_INFO(Core_ARM11, "called");

        device.RescheduleTagRemoveEvent();

        if (nfc_mode != CommunicationMode::Amiibo) {
            Rb rb = rp.MakeBuilder(1, 0);
            rb.Push(ResultInvalidOperation);
            return;
        }

        RegisterInfo settings_info{};
        const auto result = device.GetRegisterInfo(settings_info);

        Rb rb = rp.MakeBuilder(43, 0);
        rb.Push(result);
        rb.PushRaw<RegisterInfo>(settings_info);
    }

    void GetNfpCommonInfo(Request& r) {
        Rp rp(r);

        LOG_INFO(Core_ARM11, "called");

        device.RescheduleTagRemoveEvent();

        if (nfc_mode != CommunicationMode::Amiibo) {
            Rb rb = rp.MakeBuilder(1, 0);
            rb.Push(ResultInvalidOperation);
            return;
        }

        CommonInfo amiibo_config{};
        const auto result = device.GetCommonInfo(amiibo_config);

        Rb rb = rp.MakeBuilder(17, 0);
        rb.Push(result);
        rb.PushRaw<CommonInfo>(amiibo_config);
    }

    void InitializeCreateInfo(Request& r) {
        Rp rp(r);

        LOG_INFO(Core_ARM11, "called");

        if (nfc_mode != CommunicationMode::Amiibo) {
            Rb rb = rp.MakeBuilder(1, 0);
            rb.Push(ResultInvalidOperation);
            return;
        }

        using InitialStruct = std::array<u8, 0x3c>;
        InitialStruct empty{};

        Rb rb = rp.MakeBuilder(16, 0);
        rb.Push(ResultSuccess);
        rb.PushRaw<InitialStruct>(empty);
    }

    void MountRom(Request& r) {
        Rp rp(r);

        LOG_INFO(Core_ARM11, "called");

        Result result = ResultSuccess;
        switch (nfc_mode) {
        case CommunicationMode::Ntag:
            result = device.PartiallyMount();
            break;
        case CommunicationMode::Amiibo:
            result = device.PartiallyMountAmiibo();
            break;
        default:
            result = ResultInvalidOperation;
            break;
        }

        Rb rb = rp.MakeBuilder(1, 0);
        rb.Push(result);
    }

    void GetIdentificationBlock(Request& r) {
        Rp rp(r);

        LOG_INFO(Core_ARM11, "called");

        device.RescheduleTagRemoveEvent();

        if (nfc_mode != CommunicationMode::Amiibo) {
            Rb rb = rp.MakeBuilder(1, 0);
            rb.Push(ResultInvalidOperation);
            return;
        }

        ModelInfo model_info{};
        const auto result = device.GetModelInfo(model_info);

        Rb rb = rp.MakeBuilder(14, 0);
        rb.Push(result);
        rb.PushRaw<ModelInfo>(model_info);
    }

    void Format(Request& r) {
        Rp rp(r);
        [[maybe_unused]] u32 unknown1 = rp.Pop<u32>();
        [[maybe_unused]] u32 unknown2 = rp.Pop<u32>();
        [[maybe_unused]] u32 unknown3 = rp.Pop<u32>();
        [[maybe_unused]] std::vector<u8> buffer = rp.PopStaticBuffer();

        const auto result = device.Format();

        Rb rb = rp.MakeBuilder(1, 0);
        rb.Push(result);
        LOG_WARNING(Core_ARM11, "(STUBBED) called");
    }

    void GetAdminInfo(Request& r) {
        Rp rp(r);

        LOG_INFO(Core_ARM11, "called");

        device.RescheduleTagRemoveEvent();

        if (nfc_mode != CommunicationMode::Amiibo) {
            Rb rb = rp.MakeBuilder(1, 0);
            rb.Push(ResultInvalidOperation);
            return;
        }

        AdminInfo admin_info{};
        const auto result = device.GetAdminInfo(admin_info);

        Rb rb = rp.MakeBuilder(17, 0);
        rb.Push(result);
        rb.PushRaw<AdminInfo>(admin_info);
    }

    void GetEmptyRegisterInfo(Request& r) {
        Rp rp(r);

        LOG_INFO(Core_ARM11, "called");

        if (nfc_mode != CommunicationMode::Amiibo) {
            Rb rb = rp.MakeBuilder(1, 0);
            rb.Push(ResultInvalidOperation);
            return;
        }

        Rb rb = rp.MakeBuilder(43, 0);
        rb.Push(ResultSuccess);
        rb.PushRaw<RegisterInfo>({});
    }

    void SetRegisterInfo(Request& r) {
        Rp rp(r);
        const auto register_info = rp.PopRaw<RegisterInfoPrivate>();

        LOG_INFO(Core_ARM11, "called");

        if (nfc_mode != CommunicationMode::Amiibo) {
            Rb rb = rp.MakeBuilder(1, 0);
            rb.Push(ResultInvalidOperation);
            return;
        }

        const auto result = device.SetRegisterInfoPrivate(register_info);

        Rb rb = rp.MakeBuilder(1, 0);
        rb.Push(result);
    }

    void DeleteRegisterInfo(Request& r) {
        Rp rp(r);

        LOG_INFO(Core_ARM11, "called");

        if (nfc_mode != CommunicationMode::Amiibo) {
            Rb rb = rp.MakeBuilder(1, 0);
            rb.Push(ResultInvalidOperation);
            return;
        }

        const auto result = device.DeleteRegisterInfo();

        Rb rb = rp.MakeBuilder(1, 0);
        rb.Push(result);
    }

    void DeleteApplicationArea(Request& r) {
        Rp rp(r);

        LOG_INFO(Core_ARM11, "called");

        if (nfc_mode != CommunicationMode::Amiibo) {
            Rb rb = rp.MakeBuilder(1, 0);
            rb.Push(ResultInvalidOperation);
            return;
        }

        const auto result = device.DeleteApplicationArea();

        Rb rb = rp.MakeBuilder(1, 0);
        rb.Push(result);
    }

    void ExistsApplicationArea(Request& r) {
        Rp rp(r);

        if (nfc_mode != CommunicationMode::Amiibo) {
            Rb rb = rp.MakeBuilder(1, 0);
            rb.Push(ResultInvalidOperation);
            return;
        }

        bool has_application_area = false;
        const auto result = device.ApplicationAreaExist(has_application_area);

        Rb rb = rp.MakeBuilder(0x2, 0);
        rb.Push(result);
        rb.Push(has_application_area);
        LOG_INFO(Core_ARM11, "called");
    }


    Host& os;
    CommunicationMode nfc_mode = CommunicationMode::NotInitialized;
    NfcDevice device;
    AmiiboSlot* before = nullptr; // (the reader there was before this one: a test's own goes again)
};

} // namespace

AmiiboSlot* OwnAmiiboSlot() {
    return g_slot;
}

std::shared_ptr<Service> MakeNfc(Host& os) {
    return std::make_shared<Nfc>(os);
}

bool MakeAmiiboFile(const std::string& id, const std::string& path) {
    return makeAmiiboFile(id, path);
}

} // namespace Os
