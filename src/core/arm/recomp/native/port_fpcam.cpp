// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The mod's blob/fpcam.c, ported (port.h).

   Debug: first person camera.

   BsCamera's execute (FUN_0068f6c8) updates its game camera (CameraGame, BsCamera +0x1a4: target Vec3 at +0x24, eye
   at +0x30, two s16 angles at +0x1c / +0x1e for the up vector), then FUN_0068ecd8(bs, camera, view matrix, game
   camera, 1) builds the view from those (through the town's rolling-world curve). At that call (bl at 0x68f704,
   the main camera) the eye goes to the player's head, looking the way the player faces, and the game camera's own
   values are put back right after, so its next update carries on from where it was and switching off is instant.
   The camera's up vector is built from the angles (FUN_004f1e44: (0,1,0) turned by -pitch +0x1c, yaw +0x1e and the
   rolling world's roll), not from eye and target, so the angles are zeroed for the call too (else the view rolls).
   Live (town): game camera +0x04 the player's position, +0x14 30.0 (field of view), +0x1c pitch 6917, +0x20 300.0
   distance; target = player + (0, 30, 16), eye = target + 300 x (0, sin pitch, cos pitch).
   Head: the player skeleton's head bone is at 26.4 units, the top of the head at 37.4; the eye sits at FP_HEIGHT,
   a little in front of the face. Yaw: actor +0x2e, 0 = +Z, 0x4000 = +X (FUN_00565cc0 is atan2(dx, dz)). */

#include "common/logging/log.h"
#include "core/arm/recomp/native/port_game.h"

namespace Native::Port {

namespace {

#define FP_HEIGHT 33.0f  /* eye height above the player's feet */
#define FP_FORWARD 9.0f  /* in front of the face, out of the head */
#define FP_LOOK 100.0f   /* distance to the point looked at */
#define FP_DROP 12.0f    /* ... that much lower: a slight downward look */
#define cam_view FN(0x68ecd8, void, P<void>, P<void>, P<float>, P<u8>, int)

BLOB_VAR(int, fp_on); /* debug Toggles: first person */
#define fp_on (v_fp_on.get())
PORT_VAR(s16, fp_heading); /* where the camera looks (tank controls turn it) */
#define fp_heading (v_fp_heading.get())
PORT_VAR(int, fp_ready); /* fp_heading taken from the player since fp_on */
#define fp_ready (v_fp_ready.get())

float fp_sin(float x) { /* x in [-pi, pi] */
    float x2 = x * x;
    return x * (1.0f - x2 / 6.0f * (1.0f - x2 / 20.0f * (1.0f - x2 / 42.0f * (1.0f - x2 / 72.0f))));
}
void yaw_dir(s16 yaw, float* sx, float* cz) {
    float a = static_cast<float>(yaw) * (3.14159265f / 32768.0f); /* s16: -pi .. pi */
    *sx = fp_sin(a);
    float b = a + 1.57079633f; /* cos a = sin(a + pi/2) */
    if (b > 3.14159265f) {
        b -= 6.28318531f;
    }
    *cz = fp_sin(b);
}

void fp_dir(s16 yaw, P<float> sx, P<float> cz) {
    float s, c;
    yaw_dir(yaw, &s, &c);
    *sx = s;
    *cz = c;
}
BLOB_FN(int, pv_view, P<float>, P<float>);                              /* blob/potting.c: the planter preview */
BLOB_FN(void, hfps_cam_note, P<void>, P<void>, P<float>, P<u8>);        /* blob/hfps.c */
BLOB_FN(void, hfps_cam_none);
void fp_proj(P<u8> cam, int on);
void c_cam_view(P<void> bs, P<void> cam, P<float> mat, P<u8> gc, int is_main) { /* bl FUN_0068ecd8 at 0x68f704 */
    Local<float[3]> pe;
    Local<float[3]> pa;
    int pv = is_main && gc && pv_view(pe, pa);
    if (is_main) {
        fp_proj(P<u8>(cam), fp_on || pv); /* (also the debug zoom) */
    }
    if (pv) { /* as first person, below: the eye for this call only */
        hfps_cam_none();
        P<float> at = P<float>(gc + 0x24), eye = P<float>(gc + 0x30);
        float keep[6];
        P<s16> ang = P<s16>(gc + 0x1c);
        s16 keep_ang[2] = {ang[0], ang[1]};
        for (int i = 0; i < 3; i++) {
            keep[i] = at[i];
            keep[3 + i] = eye[i];
            at[i] = pa[i];
            eye[i] = pe[i];
        }
        ang[0] = ang[1] = 0;
        cam_view(bs, cam, mat, gc, is_main);
        for (int i = 0; i < 3; i++) {
            at[i] = keep[i];
            eye[i] = keep[3 + i];
        }
        ang[0] = keep_ang[0];
        ang[1] = keep_ang[1];
        return;
    }
    if (!fp_on) {
        fp_ready = 0;
    }
    P<u8> pl = fp_on && is_main && gc ? player_get_local(4, 0) : P<u8>();
    if (!pl) {
        cam_view(bs, cam, mat, gc, is_main);
        if (is_main && gc) {
            hfps_cam_note(bs, cam, mat, gc);
        }
        return;
    }
    hfps_cam_none();
    P<float> at = P<float>(gc + 0x24), eye = P<float>(gc + 0x30);
    float keep[6];
    P<s16> ang = P<s16>(gc + 0x1c);
    s16 keep_ang[2] = {ang[0], ang[1]};
    for (int i = 0; i < 3; i++) {
        keep[i] = at[i];
        keep[3 + i] = eye[i];
    }
    ang[0] = ang[1] = 0; /* the up vector: straight up (+ the town's curve) */
    if (!fp_ready) {
        fp_heading = *P<s16>(pl + 0x2e);
        fp_ready = 1;
    }
    float sx, cz;
    yaw_dir(fp_heading, &sx, &cz);
    P<const float> p = P<const float>(pl + 0x14);
    eye[0] = p[0] + sx * FP_FORWARD;
    eye[1] = p[1] + FP_HEIGHT;
    eye[2] = p[2] + cz * FP_FORWARD;
    at[0] = eye[0] + sx * FP_LOOK;
    at[1] = eye[1] - FP_DROP;
    at[2] = eye[2] + cz * FP_LOOK;
    cam_view(bs, cam, mat, gc, is_main);
    for (int i = 0; i < 3; i++) {
        at[i] = keep[i];
        eye[i] = keep[3 + i];
    }
    ang[0] = keep_ang[0];
    ang[1] = keep_ang[1];
}

/* Tank controls. The player's input step FUN_0068d410 (from 0x64e0d0) reads the Circle Pad through FUN_00521e74 (its
   only caller, bl at 0x68d8ac: -> the sead controller's left stick, pad +0x11c x / +0x120 y, up = +y; zeros while
   input is locked) and walks toward atan2(x, -y) + the camera's yaw (FUN_0057ba08(target, eye) of the game camera).
   In first person: left / right turn fp_heading, up / down become a stick that walks along it (forward / back,
   as far as the stick is pushed), and while not walking the player faces fp_heading. */
#define stick_stock FN(0x521e74, P<float>)
#define yaw_between FN(0x57ba08, s16, P<const float>, P<const float>)
#define FP_TURN 0x200 /* yaw per frame at full left / right */
#define FP_DEAD 0.2f
BLOB_FN(P<float>, stones_stick, P<u8>, P<float>); /* stones.c: the stepping stones take the input */
BLOB_FN(P<float>, fish_stick, P<u8>, P<float>);   /* fish.c: aiming the fishing rod takes it */
BLOB_FN(P<float>, sit_stick, P<u8>, P<float>);    /* kiss.c: sitting with a villager on a walk */
PORT_VAR(float[2], stick_out);                    /* (the C code's `static float out[2]`: the game reads it) */
P<float> c_stick() {
    P<float> st = stick_stock();
    P<float> ov = stones_stick(player_get_local(4, 0), st);
    if (ov) {
        return ov;
    }
    ov = sit_stick(player_get_local(4, 0), st);
    if (ov) {
        return ov;
    }
    ov = fish_stick(player_get_local(4, 0), st);
    if (ov) {
        return ov;
    }
    ov = RollerStick(player_get_local(4, 0), st); /* the pattern roller: A held back / rolling at half speed */
    if (ov) {
        return ov;
    }
    P<u8> pl = fp_on && fp_ready ? player_get_local(4, 0) : P<u8>();
    if (!pl || !st) {
        return st;
    }
    float* out = v_stick_out.get();
    float x = st[0], y = st[1];
    if (x > FP_DEAD || x < -FP_DEAD) {
        fp_heading -= static_cast<s16>(x * FP_TURN); /* right: clockwise from above (+X to +Z) */
    }
    if (y < FP_DEAD && y > -FP_DEAD) { /* standing: face the way the camera looks */
        out[0] = out[1] = 0.0f;
        *P<s16>(pl + 0x2e) = fp_heading;
        return GuestOf(out);
    }
    P<u8> bs = *P<P<u8>>(0x94edd4); /* BsCamera (FUN_0068f4e8 stores it), its game camera's yaw */
    P<u8> gc = bs ? P<u8>(*P<P<u8>>(bs + 0x1a4)) : P<u8>();
    s16 cam = gc ? yaw_between(P<const float>(gc + 0x24), P<const float>(gc + 0x30)) : 0;
    float sx, cz;
    yaw_dir(static_cast<s16>(fp_heading - cam), &sx, &cz);
    out[0] = sx * y; /* atan2(x, -y) = heading - camera yaw (y < 0: back) */
    out[1] = -cz * y;
    return GuestOf(out);
}

/* Field of view. The camera at BsCamera +0x14 (set up by FUN_004f1ed0) has its projection parameters at +0x10:
   FUN_0054a98c(params, near s0, far s1, fovy s2 (radians), aspect s3) stores near +0x94, far +0x98, fovy +0x9c,
   sin / cos / tan of fovy / 2 at +0xa0..+0xa8, aspect +0xac and sets the changed flag +0x04; the projection is built
   from those during the camera's update (vt+8, right after FUN_0068ecd8). Town: fovy 0.384 (22 degrees), aspect
   1.667, near 50, far 1750. In first person the setter is called with fp_fov and a near plane by the eye (again
   when fp_fov changes or the scene brings a new camera); switched off, with the camera's own values.
   (FUN_007467c8, called after the update, only copies these values elsewhere: changing them there does nothing.) */
#define FP_NEAR 4.0f
#define proj_set FN(0x54a98c, void, P<u8>, float, float, float, float)
BLOB_VAR(int, fp_fov); /* degrees, vertical (debug Toggles: 15-30; wider breaks Azahar's top screen display, seen in
                          game) */
#define fp_fov (v_fp_fov.get())
PORT_VAR(P<u8>, proj_applied); /* the camera that has first person's (or the zoom's) projection */
PORT_VAR(u8[0x400], cam_scratch); /* (hfps.cpp: a frustum built for comparing, CamScratch) */
#define cam_scratch (v_cam_scratch.get())
PORT_VAR(int, proj_applied_fov); /* what it has: first person's fov in degrees, or -zoom */
PORT_VAR(float, proj_applied_fovy); /* the fovy we set (the game setting its own is seen by a change) */
PORT_VAR(float[4], proj_keep); /* its own near, far, fovy, aspect */
/* Debug camera zoom (2026-11-17, the user): the main camera's fovy divided by the zoom, its near plane kept. The town camera's target is
   the player + (0, 30, 16), about head height, so the view closes in on the face. First person wins over it. */
PORT_VAR_INIT(int, cam_zoom, 1);
void fp_proj(P<u8> cam, int on) {
    P<u8>& applied = v_proj_applied.get();
    int& applied_fov = v_proj_applied_fov.get();
    float& applied_fovy = v_proj_applied_fovy.get();
    float* keep = v_proj_keep.get();
    if (!cam) {
        return;
    }
    P<u8> pp = cam + 0x10;
    if (applied && applied != cam) {
        applied = 0; /* another scene's camera: its values are its own */
    }
    if (applied && *P<float>(pp + 0x9c) != applied_fovy) {
        applied = 0; /* the game set its own projection (a scene change): take it as the camera's own */
    }
    const int zoom = v_cam_zoom.get() > 1 ? v_cam_zoom.get() : 1;
    if (!on && zoom == 1) {
        if (applied) {
            proj_set(pp, keep[0], keep[1], keep[2], keep[3]);
            applied = 0;
        }
        return;
    }
    const int want = on ? fp_fov : -zoom;
    if (applied && applied_fov == want) {
        return;
    }
    if (!applied) {
        P<float> f = P<float>(pp + 0x94);
        keep[0] = f[0];
        keep[1] = f[1];
        keep[2] = f[2];
        keep[3] = *P<float>(pp + 0xac);
    }
    if (on) {
        proj_set(pp, FP_NEAR, keep[1], static_cast<float>(fp_fov) / 57.29578f, keep[3]);
    } else {
        proj_set(pp, keep[0], keep[1], keep[2] / static_cast<float>(zoom), keep[3]);
    }
    applied = cam;
    applied_fov = want;
    applied_fovy = *P<float>(pp + 0x9c);
}

} // namespace

u32 CamScratch() { /* a 0x400-byte buffer in the game's reach (hfps.cpp builds a frustum into it to compare) */
    return GuestOf(&cam_scratch[0]).a;
}
int CamZoom() {
    return v_cam_zoom.get();
}

void SetCamZoom(int zoom) {
    v_cam_zoom.get() = zoom < 1 ? 1 : zoom;
}

/// The camera's direction for a yaw: the C code's two numbers and this file's, bit for bit, all round the circle.
int TestFpCam() {
    Local<float[2]> theirs;
    Local<float[2]> mine;
    int differ = 0;
    for (int yaw = -32768; yaw < 32768; yaw += 37) {
        CallOriginal("fp_dir", {static_cast<u32>(yaw), theirs.a, theirs.a + 4});
        fp_dir(static_cast<s16>(yaw), mine.ptr(), mine.ptr() + 1);
        differ += *P<u32>(theirs.a) != *P<u32>(mine.a) || *P<u32>(theirs.a + 4) != *P<u32>(mine.a + 4);
    }
    LOG_INFO(Core_ARM11, "native port: fpcam: {} of 1772 directions differ from the C code's", differ);
    return differ ? 1 : 0;
}

bool InstallFpCam() {
    return InstallFile("fpcam", {{"fp_dir", ENTRY(fp_dir)}, {"c_cam_view", ENTRY(c_cam_view)}, {"c_stick", ENTRY(c_stick)}});
}

} // namespace Native::Port
