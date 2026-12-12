// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// What the Android launcher and game menu (org.citra.citra_emu.acnl) set in the emulator: the same calls the PC
// launcher and in-game menu make (acnl_window/acnl).

#include <string>
#include <vector>
#include <jni.h>
#include "acnl_settings/settings.h"
#include "common/string_util.h"
#include "core/arm/recomp/os/os_parts.h"
#include "core/arm/recomp/os/os_paths.h"
#include "core/arm/recomp/recomp_events.h"
#include "jni/id_cache.h"
#include "acnl_video/gpu.h"

namespace {
std::string FromJava(JNIEnv* env, jstring s) {
    if (!s) {
        return {};
    }
    const char* chars = env->GetStringUTFChars(s, nullptr);
    std::string out = chars ? chars : "";
    if (chars) {
        env->ReleaseStringUTFChars(s, chars);
    }
    return out;
}

/// Real UTF-8 (GetStringUTFChars gives Java's modified UTF-8, which is wrong for emoji): for what the player types
std::string Utf8FromJava(JNIEnv* env, jstring s) {
    if (!s) {
        return {};
    }
    const jsize n = env->GetStringLength(s);
    const jchar* chars = env->GetStringChars(s, nullptr);
    if (!chars) {
        return {};
    }
    const std::u16string u(reinterpret_cast<const char16_t*>(chars), static_cast<std::size_t>(n));
    env->ReleaseStringChars(s, chars);
    return Common::UTF16ToUTF8(u);
}

/// A Kotlin callback that threw must not leave the exception pending on this native thread
void ClearException(JNIEnv* env) {
    if (env->ExceptionCheck()) {
        env->ExceptionDescribe();
        env->ExceptionClear();
    }
}

jmethodID s_chat_ask = nullptr, s_chat_helper = nullptr;
} // namespace

extern "C" {

/// The town the game plays: its save folder (with a trailing '/'), format file and extdata folder (trailing '/'),
/// in the emulator's own paths ("/acnl_saves/..." under the user folder).
JNIEXPORT void JNICALL Java_org_citra_citra_1emu_NativeLibrary_acnlSetSaveRedirect(JNIEnv* env, jobject,
                                                                                   jstring save_dir,
                                                                                   jstring metadata,
                                                                                   jstring extdata_dir) {
    Os::Paths::SetSave(FromJava(env, save_dir), FromJava(env, metadata), FromJava(env, extdata_dir));
}

/// Before a start: the mod manager's mods that are on, in load order ("/mods/<folder>/", as the native file layer names
/// them); they take the place of load/mods/<title>/ (os_paths.h).
JNIEXPORT void JNICALL Java_org_citra_citra_1emu_NativeLibrary_acnlSetMods(JNIEnv* env, jobject, jobjectArray folders) {
    std::vector<std::string> dirs;
    const jsize n = folders ? env->GetArrayLength(folders) : 0;
    for (jsize i = 0; i < n; i++) {
        auto* s = static_cast<jstring>(env->GetObjectArrayElement(folders, i));
        dirs.push_back(FromJava(env, s));
        env->DeleteLocalRef(s);
    }
    Os::Paths::SetMods(0x0004000000198E00ull, std::move(dirs));
}

/// Before a start: the emulated screens' refresh rate (0: the 3DS's own 59.83 Hz).
JNIEXPORT void JNICALL Java_org_citra_citra_1emu_NativeLibrary_acnlSetRefreshRate(JNIEnv*, jobject, jdouble hz) {
    AcnlVideo::SetRefreshRate(hz);
}

/// Motion: the frames between game ticks interpolated (true) or predicted. Live.
JNIEXPORT void JNICALL Java_org_citra_citra_1emu_NativeLibrary_acnlSetInterpolate(JNIEnv*, jobject,
                                                                                  jboolean smooth) {
    Core::RecompSetInterpolate(smooth == JNI_TRUE);
}

/// FXAA on the final picture (Vulkan). Live.
JNIEXPORT void JNICALL Java_org_citra_citra_1emu_NativeLibrary_acnlSetAntiAliasing(JNIEnv*, jobject, jboolean on) {
    AcnlVideo::SetAntiAliasing(on == JNI_TRUE);
}

/// Volume by kind of sound (0 music, 1 voices, 2 effects, 3 ambience, 4 menus), 0-100. Live.
JNIEXPORT void JNICALL Java_org_citra_citra_1emu_NativeLibrary_acnlSetSoundVolume(JNIEnv*, jobject, jint kind,
                                                                                  jint percent) {
    Core::RecompSetSoundVolume(kind, percent);
}

/// How fast talk text types, percent of the game's own (100: untouched, 0: a page at once). Live.
JNIEXPORT void JNICALL Java_org_citra_citra_1emu_NativeLibrary_acnlSetTextSpeed(JNIEnv*, jobject, jint percent) {
    Core::RecompSetTextSpeed(percent);
}

/// The emulator's output volume, 0-1. Live (the config file keeps it for the next start).
JNIEXPORT void JNICALL Java_org_citra_citra_1emu_NativeLibrary_acnlSetMasterVolume(JNIEnv*, jobject,
                                                                                   jfloat volume) {
    Settings::values.volume = volume;
}

/// The mod's debug switch (the mod is native code in this build: no debug.bin).
JNIEXPORT void JNICALL Java_org_citra_citra_1emu_NativeLibrary_acnlSetModDebug(JNIEnv*, jobject, jboolean on) {
    Core::RecompSetModDebug(on == JNI_TRUE);
}

/// (Before the mod was native.) The old debug switch: (offset << 32) | size of romfs/Vins/debug.bin for the mod build the game was recompiled
/// with, or -1 when there is none.
JNIEXPORT jlong JNICALL Java_org_citra_citra_1emu_NativeLibrary_acnlModDebugFlag(JNIEnv*, jobject) {
    u32 offset = 0, size = 0;
    if (!Core::RecompModDebugFlag(&offset, &size)) {
        return -1;
    }
    return (static_cast<jlong>(offset) << 32) | static_cast<jlong>(size);
}

/// The villager chat (core native/villager_chat.cpp): on or off, and the token of the chat helper in Termux. The first
/// call also gives the core its text box and its way to start the helper: NativeLibrary.acnlChatAsk and
/// acnlChatStartHelper (org.citra.citra_emu.acnl.AcnlChat).
JNIEXPORT void JNICALL Java_org_citra_citra_1emu_NativeLibrary_acnlChatSetup(JNIEnv* env, jobject, jboolean enabled,
                                                                            jstring token) {
    Core::RecompChatSetup(enabled == JNI_TRUE, FromJava(env, token));
    if (s_chat_ask) {
        return;
    }
    // a method that isn't there throws NoSuchMethodError: clear it before the next JNI call (else ART aborts)
    jclass lib = IDCache::GetNativeLibraryClass();
    s_chat_ask = env->GetStaticMethodID(lib, "acnlChatAsk", "(Ljava/lang/String;)V");
    ClearException(env);
    s_chat_helper = env->GetStaticMethodID(lib, "acnlChatStartHelper", "()V");
    ClearException(env);
    if (!s_chat_ask || !s_chat_helper) {
        s_chat_ask = s_chat_helper = nullptr;
        return; // no text box: the chat can't take the player's line, so it stays off
    }
    Core::SetRecompChatAsk([](const std::string& villager) { // on the emulation thread
        JNIEnv* e = IDCache::GetEnvForThread();
        jstring name = e->NewStringUTF(villager.c_str());
        e->CallStaticVoidMethod(IDCache::GetNativeLibraryClass(), s_chat_ask, name);
        ClearException(e);
        e->DeleteLocalRef(name);
    });
    Core::SetRecompChatHelper([] { // on the chat's own thread
        JNIEnv* e = IDCache::GetEnvForThread();
        e->CallStaticVoidMethod(IDCache::GetNativeLibraryClass(), s_chat_helper);
        ClearException(e);
    });
}

/// The chat's text box closed: `sent` = the player sent `text`, else they cancelled.
JNIEXPORT void JNICALL Java_org_citra_citra_1emu_NativeLibrary_acnlChatAnswered(JNIEnv* env, jobject, jstring text,
                                                                               jboolean sent) {
    Core::RecompChatAnswered(Utf8FromJava(env, text), sent == JNI_TRUE);
}

} // extern "C"
