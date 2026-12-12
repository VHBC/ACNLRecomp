// Copyright 2023-2026 Citra Emulator Project / Azahar Emulator Project / 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// The system settings screen (console name, birthday, language, country, console ID, wireless address, play
// coins). ACNL recomp: the emulator's settings and ptm services are gone; these read and write the same console
// settings file the recomp's own system answers the game from (core/arm/recomp/os/os_console.h), each change at once.

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>
#include "acnl_settings/settings.h"
#include <common/string_util.h>
#include "android_common/android_common.h"
#include "core/arm/recomp/os/os_console.h"

namespace {

namespace Block = Os::Console::Block;

template <typename T>
T Get(u32 block_id) {
    T value{};
    const std::vector<u8> block = Os::Console::GetBlock(block_id);
    std::memcpy(&value, block.data(), std::min(block.size(), sizeof(T)));
    return value;
}

template <typename T>
void Set(u32 block_id, const T& value) {
    Os::Console::SetBlock(block_id, &value, sizeof(T));
}

struct UsernameBlock {
    std::array<char16_t, 10> username{};
    u32 zero{};
    u32 ng_word{};
};
static_assert(sizeof(UsernameBlock) == 0x1C);

struct ConsoleCountryInfo {
    u8 unknown[2];
    u8 state_code;
    u8 country_code;
};
static_assert(sizeof(ConsoleCountryInfo) == 4);

/// Whether a country code belongs to a region (the emulator's settings service's table)
bool IsValidRegionCountry(u32 region, u8 country_code) {
    switch (region) {
    case 0: // JPN
        return country_code == 1;
    case 1: // USA
        return (country_code >= 8 && country_code <= 52) || country_code == 153 || country_code == 156 ||
               country_code == 168 || country_code == 174;
    case 2: // EUR
    case 3: // AUS
        return (country_code >= 64 && country_code <= 127) || (country_code >= 184 && country_code <= 186) ||
               country_code == 169;
    case 4: // CHN
        return country_code == 144 || country_code == 145 || country_code == 160;
    case 5: // KOR
        return country_code == 136;
    case 6: // TWN
        return country_code == 128;
    default:
        return false;
    }
}

} // namespace

extern "C" {

void Java_org_citra_citra_1emu_utils_SystemSaveGame_save([[maybe_unused]] JNIEnv* env,
                                                         [[maybe_unused]] jobject obj) {
    // (each change is written at once)
}

void Java_org_citra_citra_1emu_utils_SystemSaveGame_load([[maybe_unused]] JNIEnv* env,
                                                         [[maybe_unused]] jobject obj) {
    Os::Console::EnsureSettings(); // (a first start: the file as a new 3DS has it)
}

jboolean Java_org_citra_citra_1emu_utils_SystemSaveGame_getIsSystemSetupNeeded(
    [[maybe_unused]] JNIEnv* env, [[maybe_unused]] jobject obj) {
    return (Get<u32>(Block::SystemSetupRequired) & 0xFFFF) == 0;
}

void Java_org_citra_citra_1emu_utils_SystemSaveGame_setSystemSetupNeeded(
    [[maybe_unused]] JNIEnv* env, [[maybe_unused]] jobject obj, jboolean needed) {
    Set<u32>(Block::SystemSetupRequired, needed ? 0u : 1u);
}

jstring Java_org_citra_citra_1emu_utils_SystemSaveGame_getUsername([[maybe_unused]] JNIEnv* env,
                                                                   [[maybe_unused]] jobject obj) {
    return ToJString(env, Os::Console::Username());
}

void Java_org_citra_citra_1emu_utils_SystemSaveGame_setUsername([[maybe_unused]] JNIEnv* env,
                                                                [[maybe_unused]] jobject obj,
                                                                jstring username) {
    std::u16string name = Common::UTF8ToUTF16(GetJString(env, username));
    if (name.size() > 10) {
        name.resize(10);
    }
    UsernameBlock block{};
    name.copy(block.username.data(), name.size());
    Set(Block::Username, block);
}

jshortArray Java_org_citra_citra_1emu_utils_SystemSaveGame_getBirthday(
    [[maybe_unused]] JNIEnv* env, [[maybe_unused]] jobject obj) {
    const auto birthday = Get<std::array<u8, 2>>(Block::Birthday); // month, day
    jshortArray jbirthdayArray = env->NewShortArray(2);
    jshort birthdayArray[2]{static_cast<jshort>(birthday[0]), static_cast<jshort>(birthday[1])};
    env->SetShortArrayRegion(jbirthdayArray, 0, 2, birthdayArray);
    return jbirthdayArray;
}

void Java_org_citra_citra_1emu_utils_SystemSaveGame_setBirthday([[maybe_unused]] JNIEnv* env,
                                                                [[maybe_unused]] jobject obj,
                                                                jshort jmonth, jshort jday) {
    const std::array<u8, 2> birthday{static_cast<u8>(jmonth), static_cast<u8>(jday)};
    Set(Block::Birthday, birthday);
}

jint Java_org_citra_citra_1emu_utils_SystemSaveGame_getSystemLanguage(
    [[maybe_unused]] JNIEnv* env, [[maybe_unused]] jobject obj) {
    return Get<u8>(Block::Language);
}

void Java_org_citra_citra_1emu_utils_SystemSaveGame_setSystemLanguage([[maybe_unused]] JNIEnv* env,
                                                                      [[maybe_unused]] jobject obj,
                                                                      jint jsystemLanguage) {
    Set<u8>(Block::Language, static_cast<u8>(jsystemLanguage));
}

jint Java_org_citra_citra_1emu_utils_SystemSaveGame_getSoundOutputMode(
    [[maybe_unused]] JNIEnv* env, [[maybe_unused]] jobject obj) {
    return Get<u8>(Block::SoundOutputMode);
}

void Java_org_citra_citra_1emu_utils_SystemSaveGame_setSoundOutputMode([[maybe_unused]] JNIEnv* env,
                                                                       [[maybe_unused]] jobject obj,
                                                                       jint jmode) {
    Set<u8>(Block::SoundOutputMode, static_cast<u8>(jmode));
}

jshort Java_org_citra_citra_1emu_utils_SystemSaveGame_getCountryCode([[maybe_unused]] JNIEnv* env,
                                                                     [[maybe_unused]] jobject obj) {
    return Get<ConsoleCountryInfo>(Block::CountryInfo).country_code;
}

void Java_org_citra_citra_1emu_utils_SystemSaveGame_setCountryCode([[maybe_unused]] JNIEnv* env,
                                                                   [[maybe_unused]] jobject obj,
                                                                   jshort jmode) {
    const u8 country = static_cast<u8>(jmode);
    const ConsoleCountryInfo block = {{0, 0}, Os::Console::DefaultSubregion(country), country};
    Set(Block::CountryInfo, block);
}

jint Java_org_citra_citra_1emu_utils_SystemSaveGame_getPlayCoins([[maybe_unused]] JNIEnv* env,
                                                                 [[maybe_unused]] jobject obj) {
    return Os::Console::PlayCoins();
}

void Java_org_citra_citra_1emu_utils_SystemSaveGame_setPlayCoins([[maybe_unused]] JNIEnv* env,
                                                                 [[maybe_unused]] jobject obj,
                                                                 jint jcoins) {
    Os::Console::SetPlayCoins(static_cast<u16>(jcoins));
}

jlong Java_org_citra_citra_1emu_utils_SystemSaveGame_getConsoleId([[maybe_unused]] JNIEnv* env,
                                                                  [[maybe_unused]] jobject obj) {
    return static_cast<jlong>(Get<u64>(Block::ConsoleId2));
}

void Java_org_citra_citra_1emu_utils_SystemSaveGame_regenerateConsoleId(
    [[maybe_unused]] JNIEnv* env, [[maybe_unused]] jobject obj) {
    Os::Console::NewConsoleId();
}

jstring Java_org_citra_citra_1emu_utils_SystemSaveGame_getMac(JNIEnv* env,
                                                              [[maybe_unused]] jobject obj) {
    return ToJString(env, Os::Console::Mac());
}

void Java_org_citra_citra_1emu_utils_SystemSaveGame_regenerateMac(JNIEnv* env,
                                                                  [[maybe_unused]] jobject obj) {
    Os::Console::SetMac(Os::Console::NewMac());
}

jint Java_org_citra_citra_1emu_utils_SystemSaveGame_getCountryCompatibility(
    JNIEnv* env, [[maybe_unused]] jobject obj, jint region) {
    int res = 0;
    const u8 country = Get<ConsoleCountryInfo>(Block::CountryInfo).country_code;
    if (region != -1 && // (-1: the settings screen's "auto-select")
        !IsValidRegionCountry(static_cast<u32>(region), country)) {
        res |= 1;
    }
    // (2: the console's own region data disagrees: there is none in this build)
    return res;
}

} // extern "C"
