// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The mod's blob/fish.c, ported (port.h).

   Aim the fishing rod (the user, 2026-11-07): hold A with a fishing rod to aim, let go to cast to the mark.
   A tap still casts straight ahead, as in the stock game. B while aiming lowers the rod again (no cast).

   The stock cast (research: the mod project's work/findings/fishing_aim.md):
   - A with a fishing rod (held item category 3): the A handler FUN_0067bec0 calls FUN_0066fb94 (its only call, bl at
     0x67c018). That asks FUN_00763b7c (its only call, bl at 0x66fc5c) for the landing spot: 94 units ahead along
     the player's yaw, y = ground (FUN_006c5c60); 1 if that ground is not above the player's feet and
     FUN_006f9230(16.0, spot) finds water all round it. 1: FUN_00659f14 -> player state 0xB0 (the cast); 0:
     FUN_0067f208 -> 0xB1 (the float drops on land and comes back). The spot goes into the state's argument (+0x14,
     x and z * 4), which is also what other players get.
   - The float flies 38 frames (rod object state 3, FUN_006c1f48) on an arc that ends on the spot exactly: its
     horizontal part closes what is left over the frames left. So any distance lands where it is aimed.
   Here: c_rod_a (slot 126 on that bl) holds a new press back. Let go within HOLD_T ticks, the press is handed back
   (input block +0x91a bit 6, where the stock reads it: the stick read c_stick runs before the A handler in the same
   tick) and the stock casts as before. Held longer: the Circle Pad moves a mark (camera-relative, kept MARK_MIN..
   MARK_MAX from the player), the player turns to it and one of the game's own effects pulses on it. Letting go
   hands the press back with the player facing the mark, and c_cast_target (slot 127 on the second bl) gives the
   mark as the landing spot, with the stock's two tests. */

#include <cmath>
#include "common/logging/log.h"
#include "core/arm/recomp/native/port_game.h"

namespace Native::Port {

namespace {

#define rod_a_stock FN(0x66fb94, int, P<u8>, int)                /* (player, query): the rod's A */
#define cast_spot_stock FN(0x763b7c, int, P<u8>, P<float>)       /* -> the stock landing spot; 1 = water */
#define ground_at FN(0x6c5c60, float, P<const float>, int)
#define water_round FN(0x6f9230, int, float, P<const float>)     /* (radius, spot): water all round it */
#define fx_height FN(0x6c81f8, float, P<const float>, int)       /* the height effects use: water surface or ground */
#define yaw_to FN(0x57ba08, s16, P<const float>, P<const float>) /* atan2(dx, dz): 0 = +Z, 0x4000 = +X */
#define ptcl_init FN(0x3166a8, void, P<void>)                    /* SeadParticleHandle (0x18 bytes) constructor */
#define ptcl_start FN(0x2073dc, int, P<void>, u32, P<const float>, P<const s16>, P<const float>, int, int)
#define ptcl_move FN(0x2e6500, void, P<void>, P<const float>, P<const s16>, int)
#define ptcl_stop FN(0x2e6368, int, P<void>)                     /* fades it out; fine on a dead or unused handle */
#define UNIT_SCALE (P<const float>(0xae5664))                    /* "no scale" */
#define NEXT_ROOM (*P<u8>(*P<u32>(0x2f74d4) + 3))                /* 0xa5 = no room change pending */
BLOB_FN(void, fp_dir, s16, P<float>, P<float>);                  /* fpcam.c */

#define HOLD_T 6         /* ticks (30 a second) A must stay down before aiming starts; shorter = the stock cast */
#define MARK_MIN 40.0f   /* the mark's distance from the player (the stock cast: 94; a tile is 32) */
#define MARK_MAX 160.0f
#define MARK_SPEED 4.0f  /* units a tick at a full push; a light push moves it slower (speed ~ push squared) */
#define DEAD 0.15f
#define TURN_MAX 0x800   /* yaw a tick while turning to the mark */
#define PULSE 20         /* ticks between the mark's effects */
#define FX_LAND 0x23d    /* cgu_ply_down_dust: the mark on land (the float would drop there and come back) */
#define PAD_B 2          /* sead pad bit */
#define A_BIT 0x40       /* input block +0x91a pressed / +0x91b held */
#define MARK_N 3         /* at most this many copies of the mark's effect */

BLOB_VAR(int, fish_aim_on); /* debug Switches */
#define fish_aim_on (v_fish_aim_on.get())
BLOB_VAR(int, fish_mark_n); /* copies of the mark's effect on the spot (1..MARK_N): more = brighter (one was too
                               dim) */
#define fish_mark_n (v_fish_mark_n.get())
const struct {
    u16 id;
    const char* name;
} marks[] = {
    /* the mark on water (Particle/seadPtcl.ptcl ids) */
    {0x244, "ripple"},     /* cgu_ripple */
    {0x0fb, "can ripple"}, /* cg_joro_hamon: watering can water on water */
    {0x0e8, "splash"},     /* cg_fsh_floatin: the float landing */
    {0x14c, "swim ring"},  /* cg_ply_swimripple */
    {0x0ec, "wake"},       /* cg_fsh_floatwait: a float in a current */
};
#define N_MARKS static_cast<int>(sizeof marks / sizeof marks[0])
PORT_VAR(int, mark_i);
#define mark_i (v_mark_i.get())
P<const char> fish_mark_name() {
    return GS(marks[mark_i].name);
}
void fish_mark_step(int dir) {
    mark_i = (mark_i + dir + N_MARKS) % N_MARKS;
}

enum { FA_OFF, FA_HOLD, FA_AIM, FA_CAST };
struct FaState {
    int mode, t, pulse, wet, ticked, miss, aimed;
    P<u8> pl;
    float m[3];
};
PORT_VAR(FaState, fa);
#define fa (v_fa.get())
PORT_VAR(u32[MARK_N][6], fx_h); /* the mark's effect handles */
#define fx_h (v_fx_h.get())
PORT_VAR(int, fx_ready);
#define fx_ready (v_fx_ready.get())
PORT_VAR(s16[4], no_rot);
#define no_rot (P<const s16>(GuestOf(&v_no_rot.get()[0])))
#define FA_M (P<const float>(GuestOf(&fa.m[0]))) /* the mark, as the game reads it */

float f_sqrt(float v) {
    return std::sqrt(v);
}
P<u8> pad() {
    P<u8> m = *P<P<u8>>(0x9752d4);
    if (!m || !*P<u32>(m + 0xd0) || !*P<P<u8>>(m + 0xd8)) {
        return 0;
    }
    return **P<P<P<u8>>>(m + 0xd8);
}
void mark_off() {
    for (int i = 0; fx_ready && i < MARK_N; i++) {
        ptcl_stop(GuestOf(&fx_h[i][0]));
    }
}
void aim_off() {
    mark_off();
    fa.mode = FA_OFF;
    fa.pl = 0;
}

/* The landing spot at the mark, with the stock's tests: 1 = water (the cast), 0 = not (the float drops and comes
   back). */
int spot_at(P<u8> pl, const float* m, P<float> out) {
    Local<float[3]> p;
    p[0] = m[0];
    p[1] = 0.0f;
    p[2] = m[2];
    p[1] = ground_at(p, 0);
    if (out) {
        out[0] = p[0];
        out[1] = p[1];
        out[2] = p[2];
    }
    if (P<float>(pl + 0x14)[1] < p[1]) {
        return 0; /* higher than the player's feet */
    }
    return water_round(16.0f, p) != 0;
}

void face_mark(P<u8> pl, int snap) {
    s16 y = *P<s16>(pl + 0x2e), d = static_cast<s16>(yaw_to(P<const float>(pl + 0x14), FA_M) - y);
    if (!snap) {
        d = d > TURN_MAX ? TURN_MAX : d < -TURN_MAX ? -TURN_MAX : d;
    }
    y = static_cast<s16>(y + d);
    *P<s16>(pl + 0x2e) = y;
    *P<s16>(pl + 0x34) = y; /* yaw and last frame's yaw */
}

/* The stick moves the mark as it would walk the player: up = away from the camera. */
void move_mark(P<const float> st) {
    float x = st ? static_cast<float>(st[0]) : 0.0f, y = st ? static_cast<float>(st[1]) : 0.0f, m2 = x * x + y * y;
    if (m2 <= DEAD * DEAD) {
        return;
    }
    if (m2 > 1.0f) {
        float k = 1.0f / f_sqrt(m2);
        x *= k;
        y *= k;
        m2 = 1.0f;
    }
    P<u8> bs = *P<P<u8>>(0x94edd4), gc = bs ? P<u8>(*P<P<u8>>(bs + 0x1a4)) : P<u8>(); /* BsCamera, its game camera */
    s16 cam = gc ? yaw_to(P<const float>(gc + 0x24), P<const float>(gc + 0x30)) : 0;  /* target -> eye: stick down */
    Local<float[2]> sc;
    float v = MARK_SPEED * f_sqrt(m2);
    fp_dir(cam, sc.ptr(), sc.ptr() + 1); /* right = (c, -s), up = (-s, -c) */
    const float s = sc[0], c = sc[1];
    fa.m[0] += (x * c - y * s) * v;
    fa.m[2] += (-x * s - y * c) * v;
}
void keep_in_reach(P<u8> pl) {
    P<const float> pp = P<const float>(pl + 0x14);
    float dx = fa.m[0] - pp[0], dz = fa.m[2] - pp[2], d = f_sqrt(dx * dx + dz * dz);
    if (d < 0.5f) { /* on the player: ahead of them */
        Local<float[2]> sc;
        fp_dir(*P<s16>(pl + 0x2e), sc.ptr(), sc.ptr() + 1);
        dx = sc[0];
        dz = sc[1];
        d = 1.0f;
    }
    float k = d > MARK_MAX ? MARK_MAX / d : d < MARK_MIN ? MARK_MIN / d : 1.0f;
    fa.m[0] = pp[0] + dx * k;
    fa.m[2] = pp[2] + dz * k;
}
void mark_tick(P<u8> pl) {
    if (!fx_ready) {
        for (int i = 0; i < MARK_N; i++) {
            ptcl_init(GuestOf(&fx_h[i][0]));
        }
        fx_ready = 1;
    }
    Local<float[3]> p;
    p[0] = fa.m[0];
    p[1] = 0.0f;
    p[2] = fa.m[2];
    int wet = spot_at(pl, fa.m, 0), n = fish_mark_n < 1 ? 1 : fish_mark_n > MARK_N ? MARK_N : fish_mark_n;
    p[1] = fx_height(p, 0);
    if (--fa.pulse <= 0 || wet != fa.wet) { /* new ones (the old ones fade) */
        fa.pulse = PULSE;
        fa.wet = wet;
        for (int i = 0; i < MARK_N; i++) { /* n copies on the same spot: brighter */
            if (i < n) {
                ptcl_start(GuestOf(&fx_h[i][0]), wet ? marks[mark_i].id : FX_LAND, p, no_rot, UNIT_SCALE, 1, 0); /* as the rod's */
            } else {
                ptcl_stop(GuestOf(&fx_h[i][0]));
            }
        }
    } else {
        for (int i = 0; i < n; i++) {
            ptcl_move(GuestOf(&fx_h[i][0]), p, no_rot, 1);
        }
    }
}

/* The A handler's rod call (bl FUN_0066fb94 at 0x67c018, slot 126). query: only asking whether A would do something. */
int c_rod_a(P<u8> pl, int query) {
    if (query || !fish_aim_on || pl != player_get_local(4, 0) || room_flag(0x10000000, room_id())) {
        return rod_a_stock(pl, query); /* (campground rooms read A elsewhere) */
    }
    if (fa.mode == FA_CAST) { /* the press handed back: cast */
        int r = rod_a_stock(pl, 0); /* -> c_cast_target */
        aim_off();
        return r;
    }
    if (fa.mode != FA_OFF) {
        return 1;
    }
    fa.mode = FA_HOLD;
    fa.pl = pl;
    fa.t = 0;
    fa.aimed = 0;
    fa.miss = 0;
    fa.ticked = 1;
    return 1; /* held back: a tap, or the start of an aim */
}

/* The cast's landing spot (bl FUN_00763b7c at 0x66fc5c, slot 127). */
int c_cast_target(P<u8> pl, P<float> out) {
    if (fa.mode != FA_CAST || !fa.aimed || pl != fa.pl) {
        return cast_spot_stock(pl, out);
    }
    return spot_at(pl, fa.m, out);
}

/* From the stick read (c_stick, fpcam.c), the local player's input step; st = the real stick. -> the stick to give
   the game (0: the real one). The buttons of this tick are already in the input block here. */
PORT_VAR(float[2], stick_zero); /* (the C code's `static float zero[2]`: the game reads it) */
P<float> fish_stick(P<u8> pl, P<float> st) {
    if (fa.mode == FA_OFF || fa.mode == FA_CAST) {
        return 0;
    }
    if (pl != fa.pl) {
        aim_off();
        return 0;
    }
    const P<float> zero = GuestOf(&v_stick_zero.get()[0]);
    fa.ticked = 1;
    P<u8> p = pad();
    if (p && (*P<u32>(p + 4) & PAD_B)) { /* B: no cast */
        aim_off();
        pl[0x91a] = pl[0x91b] = 0;
        return zero;
    }
    if (!(pl[0x91b] & A_BIT)) { /* let go: the cast */
        if (fa.mode == FA_AIM) {
            face_mark(pl, 1);
            fa.aimed = 1;
        }
        mark_off();
        fa.mode = FA_CAST;
        pl[0x91a] = A_BIT; /* A pressed, for the A handler later this tick */
        pl[0x91b] = 0;
        return zero;
    }
    pl[0x91a] = pl[0x91b] = 0; /* meanwhile no walking, tools or talks */
    if (fa.mode == FA_HOLD) {
        if (++fa.t < HOLD_T) {
            return zero;
        }
        Local<float[3]> t;
        cast_spot_stock(pl, t); /* the mark starts where the stock would cast */
        fa.m[0] = t[0];
        fa.m[1] = t[1];
        fa.m[2] = t[2];
        fa.mode = FA_AIM;
        fa.pulse = 0;
        fa.wet = -1;
    }
    move_mark(st);
    keep_in_reach(pl);
    face_mark(pl, 0);
    return zero;
}

/* Every tick after the local player's execute (main.c hook_player_exec). */
void fish_tick(P<u8> pl) {
    if (fa.mode == FA_OFF) {
        return;
    }
    if (fa.mode == FA_CAST || pl != fa.pl || NEXT_ROOM != 0xa5) { /* (CAST: A went elsewhere) */
        aim_off();
        return;
    }
    if (fa.ticked) {
        fa.miss = 0;
    } else if (++fa.miss >= 2) { /* no input step: a talk, an event, a menu */
        aim_off();
        return;
    }
    fa.ticked = 0;
    if (fa.mode == FA_AIM) {
        mark_tick(pl);
    }
}

} // namespace

/// The fishing mark's names as the debug menu steps through them: the C code's text and this file's.
int TestFish() {
    int differ = 0;
    std::string names;
    for (int i = 0; i < N_MARKS; i++) {
        const std::string theirs = StrOf(P<const char>(CallOriginal("fish_mark_name", {})));
        const std::string mine = StrOf(fish_mark_name());
        differ += theirs != mine;
        names += (i ? ", " : "") + mine;
        CallOriginal("fish_mark_step", {1}); // (each keeps its own place in the list)
        fish_mark_step(1);
    }
    LOG_INFO(Core_ARM11, "native port: fish: marks {}; {} of {} names differ from the C code's", names, differ, N_MARKS);
    return differ ? 1 : 0;
}

bool InstallFish() {
    return InstallFile("fish", {{"fish_mark_name", ENTRY(fish_mark_name)},
                                {"fish_mark_step", ENTRY(fish_mark_step)},
                                {"c_rod_a", ENTRY(c_rod_a)},
                                {"c_cast_target", ENTRY(c_cast_target)},
                                {"fish_stick", ENTRY(fish_stick)},
                                {"fish_tick", ENTRY(fish_tick)}});
}

} // namespace Native::Port
