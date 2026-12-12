// Copyright 2017-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include <cstring>
#include <algorithm>
#include <map>
#include <memory>
#include <vector>

#include "common/string_util.h"
#include "core/arm/recomp/os/os_parts.h"
#include "core/types3ds/smdh.h"
#include "jni/android_common/android_common.h"
#include "jni/id_cache.h"

namespace {

struct GameInfoData {
    Loader::SMDH smdh;
    u64 title_id = 0;
    bool loaded = false;
    bool is_encrypted = false;
    std::string file_type = "";
    bool is_insertable = false;
};

/// (ACNL recomp: read by the recomp's own loader, which reads unencrypted card images (.3ds) only)
GameInfoData* GetNewGameInfoData(const std::string& path) {
    GameInfoData* gid = new GameInfoData();
    std::memset(&gid->smdh, 0, sizeof(Loader::SMDH));
    const u64 program_id = Os::GameTitleIdOf(path);
    if (program_id == 0) {
        return gid;
    }
    const std::vector<u8> smdh = Os::GameIconOf(path);
    if (smdh.size() >= sizeof(Loader::SMDH)) {
        std::memcpy(&gid->smdh, smdh.data(), sizeof(Loader::SMDH));
    }
    gid->loaded = true;
    gid->title_id = program_id;
    gid->file_type = "CCI";
    return gid;
}

} // namespace

extern "C" {

static GameInfoData* GetPointer(JNIEnv* env, jobject obj) {
    return reinterpret_cast<GameInfoData*>(env->GetLongField(obj, IDCache::GetGameInfoPointer()));
}

JNIEXPORT jlong JNICALL Java_org_citra_citra_1emu_model_GameInfo_initialize(JNIEnv* env, jclass,
                                                                            jstring j_path) {
    GameInfoData* game_info_data = GetNewGameInfoData(GetJString(env, j_path));
    return reinterpret_cast<jlong>(game_info_data);
}

JNIEXPORT jboolean JNICALL Java_org_citra_citra_1emu_model_GameInfo_isValid(JNIEnv* env,
                                                                            jobject obj) {
    return GetPointer(env, obj)->loaded;
}

JNIEXPORT jboolean JNICALL Java_org_citra_citra_1emu_model_GameInfo_isEncrypted(JNIEnv* env,
                                                                                jobject obj) {
    return GetPointer(env, obj)->is_encrypted;
}

JNIEXPORT void JNICALL Java_org_citra_citra_1emu_model_GameInfo_finalize(JNIEnv* env, jobject obj) {
    delete GetPointer(env, obj);
}

jstring Java_org_citra_citra_1emu_model_GameInfo_getTitle(JNIEnv* env, jobject obj) {
    Loader::SMDH* smdh = &GetPointer(env, obj)->smdh;
    if (!smdh->IsValid()) {
        return ToJString(env, "");
    }

    Loader::SMDH::TitleLanguage language = Loader::SMDH::TitleLanguage::English;

    // Get the title from SMDH in UTF-16 format
    std::u16string title{reinterpret_cast<char16_t*>(
        smdh->titles[static_cast<std::size_t>(language)].long_title.data())};

    return ToJString(env, Common::UTF16ToUTF8(title).data());
}

jstring Java_org_citra_citra_1emu_model_GameInfo_getCompany(JNIEnv* env, jobject obj) {
    Loader::SMDH* smdh = &GetPointer(env, obj)->smdh;
    if (!smdh->IsValid()) {
        return ToJString(env, "");
    }

    Loader::SMDH::TitleLanguage language = Loader::SMDH::TitleLanguage::English;

    // Get the Publisher's name from SMDH in UTF-16 format
    char16_t* publisher;
    publisher = reinterpret_cast<char16_t*>(
        smdh->titles[static_cast<std::size_t>(language)].publisher.data());

    return ToJString(env, Common::UTF16ToUTF8(publisher).data());
}

jlong Java_org_citra_citra_1emu_model_GameInfo_getTitleID(JNIEnv* env, jobject obj) {
    return static_cast<jlong>(GetPointer(env, obj)->title_id);
}

jstring Java_org_citra_citra_1emu_model_GameInfo_getRegions(JNIEnv* env, jobject obj) {
    Loader::SMDH* smdh = &GetPointer(env, obj)->smdh;
    if (!smdh->IsValid()) {
        return ToJString(env, "");
    }

    using GameRegion = Loader::SMDH::GameRegion;
    static const std::map<GameRegion, const char*> regions_map = {
        {GameRegion::Japan, "Japan"},   {GameRegion::NorthAmerica, "North America"},
        {GameRegion::Europe, "Europe"}, {GameRegion::Australia, "Australia"},
        {GameRegion::China, "China"},   {GameRegion::Korea, "Korea"},
        {GameRegion::Taiwan, "Taiwan"}};
    std::vector<GameRegion> regions = smdh->GetRegions();

    if (regions.empty()) {
        return ToJString(env, "Invalid region");
    }

    const bool region_free =
        std::all_of(regions_map.begin(), regions_map.end(), [&regions](const auto& it) {
            return std::find(regions.begin(), regions.end(), it.first) != regions.end();
        });

    if (region_free) {
        return ToJString(env, "Region free");
    }

    const std::string separator = "|";
    std::string result = regions_map.at(regions.front());
    for (auto region = ++regions.begin(); region != regions.end(); ++region) {
        result += separator + regions_map.at(*region);
    }

    return ToJString(env, result);
}

jintArray Java_org_citra_citra_1emu_model_GameInfo_getIcon(JNIEnv* env, jobject obj) {
    Loader::SMDH* smdh = &GetPointer(env, obj)->smdh;
    if (!smdh->IsValid()) {
        return nullptr;
    }

    // Always get a 48x48(large) icon
    std::vector<u16> icon_data = smdh->GetIcon(true);
    if (icon_data.empty()) {
        return nullptr;
    }

    jintArray icon = env->NewIntArray(static_cast<jsize>(icon_data.size() / 2));
    env->SetIntArrayRegion(icon, 0, env->GetArrayLength(icon),
                           reinterpret_cast<jint*>(icon_data.data()));

    return icon;
}

jboolean Java_org_citra_citra_1emu_model_GameInfo_isSystemTitle(JNIEnv* env, jobject obj) {
    return ((GetPointer(env, obj)->title_id >> 32) & 0xFFFFFFFF) == 0x00040010;
}

jboolean Java_org_citra_citra_1emu_model_GameInfo_getIsVisibleSystemTitle(JNIEnv* env,
                                                                          jobject obj) {
    Loader::SMDH* smdh = &GetPointer(env, obj)->smdh;
    if (!smdh->IsValid()) {
        return false;
    }

    return smdh->flags.visible;
}

jstring Java_org_citra_citra_1emu_model_GameInfo_getFileType(JNIEnv* env, jobject obj) {
    std::string& file_type = GetPointer(env, obj)->file_type;

    return ToJString(env, file_type);
}
jboolean Java_org_citra_citra_1emu_model_GameInfo_getIsInsertable(JNIEnv* env, jobject obj) {
    return GetPointer(env, obj)->is_insertable;
}
}
