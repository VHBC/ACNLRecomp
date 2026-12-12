// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// Volume by kind of sound, for the in-game menu. The game's sound archive (nw::snd) has 18 sound players (BCSAR ids
// 0x4000000 + k: PLAYER_BGM, PLAYER_SE_ENV, ...), each a 0x5C-byte object in a table at archive player +0x1C (count at
// +0x18; FUN_004c05f8 is GetSoundPlayer), with its volume at +0x3C, set by FUN_004bf4bc(float volume (s0), player).
// The game sets that volume itself, so it is not overwritten: what the game asks for is multiplied by the slider of
// the player's kind, and kept, so a slider moved later is applied to it again (on the next frame).

#include <algorithm>
#include <array>
#include "core/arm/recomp/native/native.h"

namespace Native {

std::array<std::atomic<int>, SOUND_KINDS> sound_volume{100, 100, 100, 100, 100};
std::atomic<int> sound_version{0};

namespace {

constexpr u32 PLAYERS = 18;
constexpr u32 PLAYER_SIZE = 0x5c;
constexpr u32 PLAYER_VOLUME = 0x3c;
constexpr u32 ARCHIVE_PLAYERS = 0x1c, ARCHIVE_COUNT = 0x18;

// each player's kind: 0 music, 1 voices, 2 effects, 3 ambience, 4 menus
constexpr std::array<int, PLAYERS> KIND = {
    0, // PLAYER_BGM
    0, // PLAYER_BGM_FANFARE
    0, // PLAYER_BGM_MU
    0, // PLAYER_BGM_HORNET
    1, // PLAYER_DOUBUTSUGO (animalese)
    4, // PLAYER_SE_SYSTEM
    2, // PLAYER_SE_ACT
    2, // PLAYER_SE_OBJ
    2, // PLAYER_SE_FUR_LV
    2, // PLAYER_SE_FUR_TRG
    2, // PLAYER_SE_FOOT
    3, // PLAYER_SE_ENV
    2, // PLAYER_SE_MELODY
    2, // PLAYER_SE_HANIWA
    0, // PLAYER_BGM_RM
    2, // PLAYER_SE_TV
    2, // PLAYER_SE_SESSION
    2, // PLAYER_SE_ACROSS_STAGE
};

u32 archive;                          // the sound archive player, as the game asks it for its players
std::array<float, PLAYERS> game_vol;  // what the game last asked each player's volume to be
std::array<bool, PLAYERS> game_known; // ... if it did, or it was read before we changed it
int applied_version = -1;
Fn get_player_orig, set_volume_orig;

float Factor(u32 k) {
    return static_cast<float>(std::clamp(sound_volume[KIND[k]].load(), 0, 100)) / 100.0f;
}

int IndexOf(Ctx* c, u32 player) { // a player's k, -1 if it isn't one of the archive's
    if (!archive) {
        return -1;
    }
    const u32 base = R32(c, archive + ARCHIVE_PLAYERS), count = std::min(R32(c, archive + ARCHIVE_COUNT), PLAYERS);
    if (player < base || (player - base) % PLAYER_SIZE) {
        return -1;
    }
    const u32 k = (player - base) / PLAYER_SIZE;
    return k < count ? static_cast<int>(k) : -1;
}

void GetPlayer(Ctx* c) { // FUN_004c05f8(archive, id) -> its player
    archive = c->r[0];
    get_player_orig(c);
}

void SetVolume(Ctx* c) { // FUN_004bf4bc(float volume, player)
    const int k = IndexOf(c, c->r[0]);
    if (k >= 0) {
        const float v = std::max(c->s.f[0], 0.0f);
        game_vol[k] = v;
        game_known[k] = true;
        c->s.f[0] = v * Factor(k);
    }
    set_volume_orig(c);
}

} // namespace

void SoundTick(Ctx* c) {
    const int version = sound_version;
    if (version == applied_version || !archive) {
        return;
    }
    applied_version = version;
    const u32 base = R32(c, archive + ARCHIVE_PLAYERS), count = std::min(R32(c, archive + ARCHIVE_COUNT), PLAYERS);
    for (u32 k = 0; k < count; k++) {
        const u32 vol = base + k * PLAYER_SIZE + PLAYER_VOLUME;
        if (!game_known[k]) { // never set by the game since we came: what it is now is the game's
            game_vol[k] = RF(c, vol);
            game_known[k] = true;
        }
        WF(c, vol, game_vol[k] * Factor(k));
    }
}

void ResetSound() {
    archive = 0;
    game_known.fill(false);
    applied_version = -1;
}

bool InstallSound() {
    return Hook("0x4c05f8", GetPlayer, &get_player_orig) && Hook("0x4bf4bc", SetVolume, &set_volume_orig);
}

} // namespace Native
