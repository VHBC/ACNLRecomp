// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The pet's planner and pose makers: the pat's two animations, made for the villager in front of the player.

   Third version (the user's clips, 2026-11-15). A villager's head is a ball
   about 10 in radius whose top is 32 to 57 above the ground; the player's shoulder is 25 high and its arm 13.5 long,
   so it cannot reach over one, and leaning in to try puts its own big head in the villager's face. So the villager
   OFFERS its head: it bows (hips, chest, neck) until the top of its head is about shoulder high in front of the
   player, and the player, upright, lays a hand on it with a bent arm and ruffles it.

   Nothing here is a file: when the pat starts, PetPlanFor works out, from the villager's measured joints and its
   species' skull, how deep it bows, where the palm rests and where the player has to stand (walk closer first; or,
   when the bow would come too close, hop back in the animation and forward again after); PetMakeVillager and
   PetMakePlayer then write the frames into the tracks of the two place holders "vins_petted_live" and
   "vins_pet_live" (romfs Vins/Anim/vins_pet.bcres), which play like any custom animation (port_anim.cpp).

   This is the mod's tools/build_pet_anim.py in C++, line for line (that script draws the stick figures the poses
   were judged by, and writes port_pet_data.h: the timeline, the player's skeleton and standing pose, which villagers
   share, the skulls, and test cases that TestPet() makes again and compares at boot). Changing the motion = change
   BOTH the same way, rerun the script, rebuild.

   The kiss (second version, 2026-11-15: "do something similar for the kisses ... they always clipped") is made the
   same way, further down: tools/build_kiss_anim.py in C++ (its head has the idea: the two faces meet at one point,
   on a line tilted so the heights match, each head square to it), port_kiss_data.h, the place holders
   "vins_kiss_live" / "vins_kissed_live" (vins_kiss.bcres), TestKiss().

   The hug (the user's request, 2026-11-16; second version the same day: the player slid too
   much after) at the end: tools/build_hug_anim.py works out every species' hold offline (its head has the idea and
   why: front to front a little to the side, both leaning back so the heads lie cheek to cheek, the villager's head
   turned as far as its snout needs, the player crouching for small ones) and writes port_hug_data.h; here both actors
   blend between standing and the hold along the timeline, and the player's legs are made for its steps in and back
   (the script's gait and leg IK: every foot stays where it was put down while port_kiss.cpp moves the actor by
   HugProgress). The place holders "vins_hug_live" / "vins_hugged_live" (vins_hug.bcres), TestHug(). */

#include <cmath>
#include <cstring>
#include "common/logging/log.h"
#include "core/arm/recomp/native/port_game.h"
#include "core/arm/recomp/native/port_pet.h"
#include "core/arm/recomp/native/port_cheek_data.h"
#include "core/arm/recomp/native/port_hug_data.h"
#include "core/arm/recomp/native/port_kiss_data.h"
#include "core/arm/recomp/native/port_pet_data.h"

namespace Native::Port {

namespace {

using namespace PetData;

struct V3 {
    float x, y, z;
};
struct Q {
    float x, y, z, w;
};
V3 operator+(V3 a, V3 b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}
V3 operator-(V3 a, V3 b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}
V3 operator*(V3 a, float k) {
    return {a.x * k, a.y * k, a.z * k};
}
float dot(V3 a, V3 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
V3 cross(V3 a, V3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
float length(V3 a) {
    return std::sqrt(dot(a, a));
}
V3 unit(V3 a) {
    const float l = length(a);
    return {a.x / l, a.y / l, a.z / l};
}
V3 lerp(V3 a, V3 b, float t) {
    return a + (b - a) * t;
}
Q qmul(Q a, Q b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
Q qconj(Q q) {
    return {-q.x, -q.y, -q.z, q.w};
}
Q qnorm(Q q) {
    const float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    return {q.x / n, q.y / n, q.z / n, q.w / n};
}
Q qaxis(V3 axis, float ang) {
    const float s = std::sin(ang / 2);
    return {axis.x * s, axis.y * s, axis.z * s, std::cos(ang / 2)};
}
V3 qrot(Q q, V3 v) {
    const Q p = qmul(qmul(q, Q{v.x, v.y, v.z, 0.0f}), qconj(q));
    return {p.x, p.y, p.z};
}
Q slerp(Q a, Q b, float t) {
    float d = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (d < 0) {
        b = {-b.x, -b.y, -b.z, -b.w};
        d = -d;
    }
    if (d > 0.9995f) {
        return qnorm({a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t});
    }
    const float th = std::acos(d), s = std::sin(th);
    const float ka = std::sin((1 - t) * th) / s, kb = std::sin(t * th) / s;
    return {ka * a.x + kb * b.x, ka * a.y + kb * b.y, ka * a.z + kb * b.z, ka * a.w + kb * b.w};
}
/// the shortest rotation taking direction a to direction b (both unit)
Q arc(V3 a, V3 b) {
    const float d = dot(a, b);
    if (d > 0.999999f) {
        return {0.0f, 0.0f, 0.0f, 1.0f};
    }
    if (d < -0.999999f) {
        const V3 ax = unit(std::fabs(a.y) < 0.9f ? cross(a, V3{0.0f, 1.0f, 0.0f}) : cross(a, V3{1.0f, 0.0f, 0.0f}));
        return {ax.x, ax.y, ax.z, 0.0f};
    }
    const V3 ax = cross(a, b);
    return qnorm({ax.x, ax.y, ax.z, 1.0f + d});
}
float smooth(float t) {
    t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
    return t * t * (3 - 2 * t);
}
const V3 AX{1.0f, 0.0f, 0.0f}, AY{0.0f, 1.0f, 0.0f}, AZ{0.0f, 0.0f, 1.0f};
constexpr float PI = 3.14159265358979f;

Q r0(int b) {
    return {R0[b][0], R0[b][1], R0[b][2], R0[b][3]};
}
Q w0(int b) {
    return {W0[b][0], W0[b][1], W0[b][2], W0[b][3]};
}
Q bw(int b) {
    return {BW[b][0], BW[b][1], BW[b][2], BW[b][3]};
}
V3 tt(int b) {
    return {T[b][0], T[b][1], T[b][2]};
}
V3 xb(int b) { /* where the bone's own x axis points in the bind pose */
    return qrot(bw(b), AX);
}

/// two bones from S toward target, bending toward pole: the first bone's direction, the second's; -> how far short
float ik2(V3 S, V3 target, float l1, float l2, V3 pole, V3* u1, V3* u2) {
    const V3 d = target - S;
    const float dist = length(d);
    const float lo = std::fabs(l1 - l2) + 0.2f, hi = l1 + l2 - 0.05f;
    const float reach = dist < lo ? lo : dist > hi ? hi : dist;
    const V3 dh = dist > 1e-6f ? unit(d) : V3{0.0f, -1.0f, 0.0f};
    V3 p = pole - dh * dot(pole, dh);
    p = length(p) > 1e-6f ? unit(p) : AZ;
    float ca = (l1 * l1 + reach * reach - l2 * l2) / (2 * l1 * reach);
    ca = ca < -1.0f ? -1.0f : ca > 1.0f ? 1.0f : ca;
    const float a = std::acos(ca);
    *u1 = unit(dh * std::cos(a) + p * std::sin(a));
    const V3 E = S + *u1 * l1;
    *u2 = unit(S + dh * reach - E);
    return dist - reach;
}

float clampf(float v, float lo, float hi) {
    return v < lo ? lo : v > hi ? hi : v;
}
/// the ruffle at frame f: where in its swing (-1..1), how fast (-1..1)
void strokes(int f, float* st, float* vel) {
    if (f < T_ON || f > T_OFF) {
        *st = 0.0f;
        *vel = 0.0f;
        return;
    }
    const float ph = static_cast<float>(f - T_ON) / (T_OFF - T_ON);
    *st = std::sin(2 * PI * STROKES * ph);
    *vel = std::cos(2 * PI * STROKES * ph);
}

// ---- the villager --------------------------------------------------------------------------------------------------
struct VTrunk {
    Q wb, wc, wh;
    float on, st, after;
};
/// the villager's bow of depth s at frame f (f < 0: held, still): world rotations of base / chest / head
VTrunk vtrunk(int f, float s) {
    VTrunk t;
    if (f < 0) {
        t.on = 1.0f;
        t.st = 0.0f;
        t.after = 0.0f;
    } else {
        const float ff = static_cast<float>(f);
        t.on = f <= T_RISE0 ? smooth((ff - T_BOW0) / (T_BOW1 - T_BOW0)) : 1.0f - smooth((ff - T_RISE0) / (T_RISE1 - T_RISE0));
        float vel;
        strokes(f, &t.st, &vel);
        t.after = std::sin(PI * clampf((ff - (T_RISE1 - 8)) / 14.0f, 0.0f, 1.0f)); // a pleased lift at the end
    }
    const float ab = BOW_HIPS * s * t.on, ac = BOW_CHEST * s * t.on;
    const float ah = BOW_HEAD * s * t.on + 0.05f * t.st - 0.10f * t.after;
    t.wb = qmul(qaxis(AX, ab), w0(base));
    t.wc = qmul(qmul(qaxis(AX, ab + ac), qaxis(AZ, 0.04f * t.st)), w0(chest));
    t.wh = qmul(qmul(qaxis(AX, ab + ac + ah), qaxis(AZ, -0.07f * t.st)), w0(head));
    return t;
}
/// the villager at frame f: local rotations of the bones
void vpose(int f, float s, Q* rot) {
    const VTrunk t = vtrunk(f, s);
    for (int b = 0; b < BONES; b++) {
        rot[b] = r0(b);
    }
    rot[base] = t.wb;
    rot[chest] = qmul(qconj(t.wb), t.wc);
    rot[head] = qmul(qconj(t.wc), t.wh);
    rot[waist] = qmul(qconj(t.wb), w0(waist)); // the legs stay as they stood
    const float lean = (BOW_HIPS + BOW_CHEST) * s * t.on;
    for (int side = 0; side < 2; side++) { // the arms hang (they follow the bow only partly), come out a little and
        const int arm = side ? Rarm1 : Larm1; // flap with the ruffles
        const float sgn = side ? -1.0f : 1.0f;
        const Q wa = qmul(qaxis(AX, 0.35f * lean), w0(arm));
        rot[arm] = qmul(qmul(qconj(t.wc), wa), qaxis(AZ, sgn * (0.10f * t.on + 0.07f * t.st + 0.14f * t.after)));
    }
}
/// where the bow of depth s puts the head (the villager's own space): its middle, the spot the palm rests on (round_
/// from straight above toward the front, no further than the top of the head has turned), how far round that is
void vhead(const float* geo, float s, float round_, V3* F, V3* K, float* phi) {
    const VTrunk t = vtrunk(-1, s);
    const V3 B{geo[0], geo[1], geo[2]}, Tc{geo[3], geo[4], geo[5]}, Th{geo[6], geo[7], geo[8]}, Tf{geo[9], geo[10], geo[11]};
    *F = B + qrot(t.wb, Tc) + qrot(t.wc, Th) + qrot(t.wh, Tf);
    const float tau = (BOW_HIPS + BOW_CHEST + BOW_HEAD) * s;
    *phi = tau < round_ ? tau : round_;
    *K = *F + V3{0.0f, geo[12] * std::cos(*phi), geo[12] * std::sin(*phi)};
}

// ---- the player ----------------------------------------------------------------------------------------------------
struct Trunk {
    V3 base_t;
    Q wb, wc, wh, ww;
};
/// the trunk for the weight shift u (0 .. 1 forward), how much the body takes part (e) and the ruffle (st)
Trunk body(float u, float e, float st, float H, float Z) {
    Trunk t;
    t.base_t = {0.0f, BASE_Y - SHIFT_DROP * u * e - 0.2f * e * st * st, SHIFT * u * e};
    const float lean = LEAN * e;
    t.wb = qmul(qaxis(AX, 0.5f * lean), w0(base));
    t.wc = qmul(qmul(qaxis(AY, YAW * e + 0.03f * st), qaxis(AX, lean)), qmul(qaxis(AZ, 0.03f * st), w0(chest)));
    const float nod = clampf(std::atan2(HEAD_Y - H, Z > 4.0f ? Z : 4.0f) * 0.3f, 0.0f, 0.12f); // it looks at its hand
    t.wh = qmul(qmul(qaxis(AY, 0.12f * e), qaxis(AX, nod * e)), qmul(qaxis(AZ, 0.04f * st * e), w0(head)));
    t.ww = w0(waist);
    return t;
}
/// the hop back (and forward again at the end) at frame f: how far back the body is, how high off the ground
void hop(int f, float back, float* hz, float* hy) {
    if (back <= 0.0f) {
        *hz = 0.0f;
        *hy = 0.0f;
        return;
    }
    const float ff = static_cast<float>(f);
    const float t = clampf(f <= T_OUT0 ? (ff - HOP0) / HOP_T : 1.0f - (ff - (T_OUT0 + 2)) / HOP_T, 0.0f, 1.0f);
    *hz = back * smooth(t);
    *hy = HOP_H * (back / 4.0f < 1.0f ? back / 4.0f : 1.0f) * std::sin(PI * t);
}
V3 shoulder(const Trunk& t) {
    const V3 c = t.base_t + qrot(t.wb, tt(chest));
    return c + qrot(t.wc, tt(Rarm1));
}
/// where the palm rests, where it hovers before, which way the fingers point, which way is off the head
void contact(float H, float Z, float phi, V3* on, V3* hover, V3* tan, V3* n) {
    *n = {0.0f, std::cos(phi), -std::sin(phi)};
    *tan = {0.0f, std::sin(phi), std::cos(phi)};
    *on = V3{-0.8f, H, Z} + *n * 0.5f;
    *hover = *on + *n * 3.2f + *tan * -1.0f;
}
/// shoulder to wrist with the palm on the head and the body at u: at rest (*d), and at the ruffle's far end (*df)
void far_(float H, float Z, float phi, float u, float* d, float* df) {
    V3 on, hover, tan, n;
    contact(H, Z, phi, &on, &hover, &tan, &n);
    const V3 S = shoulder(body(u, 1.0f, 0.0f, H, Z));
    const V3 wrist = on - unit(tan + V3{0.15f, 0.0f, 0.0f}) * PALM;
    *d = length(wrist - S);
    const float a = length(wrist + tan * -STROKE_AMP - S), b = length(wrist + tan * STROKE_AMP - S);
    *df = a > b ? a : b;
}
/// the weight shift forward: as far as the arm needs
float solve_u(float H, float Z, float phi) {
    int k = 0;
    while (k < 20) {
        float d, df;
        far_(H, Z, phi, 0.05f * static_cast<float>(k), &d, &df);
        if (d <= COMFORT && df <= STRETCH) {
            break;
        }
        k++;
    }
    return 0.05f * static_cast<float>(k);
}
/// how far ahead a spot H high may be for the arm to be easy with the body at u
float reach(float H, float phi, float u) {
    float z = 30.0f;
    while (z > 4.0f) {
        float d, df;
        far_(H, z, phi, u, &d, &df);
        if (d <= COMFORT && df <= STRETCH) {
            break;
        }
        z -= 0.25f;
    }
    return z;
}

/// the player at frame f: local rotations of the bones (PetData's order) and the base's translation (the right hand
/// pats). The palm's spot is H high and Z ahead of where the player stands; back: it hops that far back first, and
/// forward again after
void pose(int f, float H, float Z, float phi, float u, float back, Q* rot, V3* base_t) {
    const float ff = static_cast<float>(f);
    const float e = f <= T_OUT0 ? smooth(ff / T_IN) : 1.0f - smooth((ff - T_OUT0) / (T_OUT1 - T_OUT0));
    float st, vel, hz, hy;
    strokes(f, &st, &vel);
    hop(f, back, &hz, &hy);
    Trunk t = body(u, e, st, H, Z + back);
    t.base_t = t.base_t + V3{0.0f, hy, -hz};
    for (int b = 0; b < BONES; b++) {
        rot[b] = r0(b);
    }
    *base_t = t.base_t;
    rot[base] = t.wb;
    rot[chest] = qmul(qconj(t.wb), t.wc);
    rot[head] = qmul(qconj(t.wc), t.wh);
    rot[waist] = qmul(qconj(t.wb), t.ww);
    // the other arm hangs, a little back, and swings with the ruffles
    const Q wl = qmul(qaxis(AX, -0.12f * e + 0.05f * st), w0(Larm1));
    rot[Larm1] = qmul(qconj(t.wc), wl);
    // the palm
    V3 on, hover, tan, n;
    contact(H, Z, phi, &on, &hover, &tan, &n);
    const V3 hand = unit(tan + V3{0.15f, 0.0f, 0.0f} + n * (-0.22f * vel)); // the wrist trails each ruffle
    V3 palm;
    if (f <= T_HOVER) {
        palm = hover;
    } else if (f <= T_ON) {
        palm = lerp(hover, on, smooth((ff - T_HOVER) / (T_ON - T_HOVER)));
    } else if (f <= T_OFF) {
        palm = on + tan * (-STROKE_AMP * st) + (V3{0.5f * vel, 0.0f, 0.0f} + n * (0.3f * st * st));
    } else if (f <= T_LIFT) {
        palm = lerp(on, hover, smooth((ff - T_OFF) / (T_LIFT - T_OFF)));
    } else {
        palm = hover;
    }
    V3 wrist = palm - hand * PALM;
    const V3 idle = V3{P0_RHAND[0], P0_RHAND[1], P0_RHAND[2]} + V3{0.0f, hy, -hz};
    const float k = f < T_HOVER ? smooth(ff / T_HOVER) : f > T_LIFT ? 1.0f - smooth((ff - T_LIFT) / (N - 2 - T_LIFT)) : 1.0f;
    if (k < 1.0f) { // up from / down to the hanging hand, round the hip
        const V3 mid{idle.x - 2.0f, (idle.y + wrist.y) * 0.5f, wrist.z * 0.6f};
        wrist = lerp(lerp(idle, mid, k), lerp(mid, wrist, k), k);
    }
    const V3 S = shoulder(t);
    V3 u1, u2;
    ik2(S, wrist, ARM, ARM, V3{-0.75f, -1.0f, -0.15f}, &u1, &u2);
    const Q w1 = qmul(arc(xb(Rarm1), u1), bw(Rarm1));
    const Q w2 = qmul(arc(xb(Rarm2), u2), bw(Rarm2));
    const Q w3 = qmul(arc(u2, hand), qmul(w2, Q{REST_RHAND[0], REST_RHAND[1], REST_RHAND[2], REST_RHAND[3]}));
    const float wa = f <= T_LIFT ? smooth(ff / 10.0f) : 1.0f - smooth((ff - (N - 14)) / 12.0f);
    rot[Rarm1] = slerp(r0(Rarm1), qnorm(qmul(qconj(t.wc), w1)), wa);
    rot[Rarm2] = slerp(r0(Rarm2), qnorm(qmul(qconj(w1), w2)), wa);
    rot[Rhand] = slerp(r0(Rhand), qnorm(qmul(qconj(w2), w3)), wa);
    // the legs: a half step in with the weight (the right foot), the other where it stood; both come along in the hop
    float sp, mp;
    bool moving;
    if (f <= T_OUT0) {
        sp = smooth((ff - 2) / 12.0f);
        moving = f > 2 && f < 14;
        mp = (ff - 2) / 12.0f;
    } else {
        sp = 1.0f - smooth((ff - (T_OUT0 + 2)) / 12.0f);
        moving = f > T_OUT0 + 2 && f < T_OUT0 + 14;
        mp = (ff - T_OUT0 - 2) / 12.0f;
    }
    const float fz = STEP_FOOT * SHIFT * u * sp;
    const float lift = moving ? 1.3f * std::sin(PI * mp) * u : 0.0f;
    for (int side = 0; side < 2; side++) {
        const int b1 = side ? Rfoot1 : Lfoot1, b2 = b1 + 1, b3 = b1 + 2;
        const V3 foot = (side ? V3{P0_RFOOT3[0], P0_RFOOT3[1] + lift, P0_RFOOT3[2] + fz}
                              : V3{P0_LFOOT3[0], P0_LFOOT3[1], P0_LFOOT3[2]}) +
                        V3{0.0f, 1.3f * hy, -hz};
        const V3 hip = t.base_t + qrot(t.ww, tt(b1));
        V3 v1, v2;
        ik2(hip, foot, LEG1, LEG2, V3{side ? -0.25f : 0.25f, 0.0f, 1.0f}, &v1, &v2);
        const Q t1 = qmul(arc(xb(b1), v1), bw(b1));
        const Q t2 = qmul(arc(xb(b2), v2), bw(b2));
        rot[b1] = slerp(r0(b1), qnorm(qmul(qconj(t.ww), t1)), e);
        rot[b2] = slerp(r0(b2), qnorm(qmul(qconj(t1), t2)), e);
        rot[b3] = slerp(r0(b3), qnorm(qmul(qconj(t2), w0(b3))), e);
    }
}
/// the same pose with left and right swapped (the left hand pats): every bone's turn away from standing, mirrored and
/// given to its partner
void mirrored(Q* rot, V3* base_t) {
    Q w[BONES], wm[BONES];
    for (int b = 0; b < BONES; b++) { // (parents come first)
        w[b] = PARENT[b] >= 0 ? qmul(w[PARENT[b]], rot[b]) : rot[b];
    }
    for (int b = 0; b < BONES; b++) {
        const Q d = qmul(w[b], qconj(w0(b)));
        wm[MIRROR[b]] = qmul(Q{d.x, -d.y, -d.z, d.w}, w0(MIRROR[b]));
    }
    for (int b = 0; b < BONES; b++) {
        rot[b] = qnorm(PARENT[b] >= 0 ? qmul(qconj(wm[PARENT[b]]), wm[b]) : wm[b]);
    }
    base_t->x = -base_t->x;
}

// ---- the kiss (tools/build_kiss_anim.py, line for line) ------------------------------------------------------------
namespace KD = KissData;

/// the player's kiss point, from its head's middle (head level)
V3 kn0() {
    return {0.0f, -std::sin(KD::ALPHA), std::cos(KD::ALPHA)};
}
/// for the lean L and the kiss's line g: the player's lean, how far its body rises (falls), the villager's lean
void krules(float L, float g, float* lp, float* vy, float* lv) {
    const float down = clampf((g - 0.25f) / 0.40f, 0.0f, 1.0f), up = clampf((0.15f - g) / 0.30f, 0.0f, 1.0f);
    const float vdown = clampf((0.10f - g) / 0.30f, 0.0f, 1.0f), vup = clampf((g - 0.15f) / 0.35f, 0.0f, 1.0f);
    *lp = L + KD::BOW_P * down - (L + 0.04f) * up;
    *vy = -KD::VY_DOWN * down + KD::VY_UP * up;
    *lv = L + KD::BOW_V * vdown - (L + 0.08f) * vup;
}
/// how far the villager tilts its head: its kiss point stays within ROLL_SIDE of the middle
float vroll(const float* face) {
    const float a = std::fabs(face[0]);
    return clampf(KD::ROLL_SIDE / (a > 0.1f ? a : 0.1f), 0.08f, KD::ROLL);
}
/// the player's kiss point with its body leaning lp and its base where it stands: height, how far ahead
void pcontact(float lp, float g, float* y, float* z) {
    const Q wb = qmul(qaxis(AX, KD::LEAN_HIPS * lp), w0(base));
    const Q wc = qmul(qaxis(AX, lp), w0(chest));
    const Q wh = qmul(qaxis(AX, g - KD::ALPHA), bw(head));
    const V3 F = V3{0.0f, BASE_Y, 0.0f} + qrot(wb, tt(chest)) + qrot(wc, tt(head)) +
                 qrot(wh, V3{KD::FEEL_T[0], KD::FEEL_T[1], KD::FEEL_T[2]});
    *y = F.y - KD::RP * std::sin(g);
    *z = F.z + KD::RP * std::cos(g);
}
/// the villager's side (its own space): where the player's kiss point has to be: height, how far ahead of its root
void vcontact(const float* geo, const float* face, float lv, float g, float* y, float* z) {
    const V3 B{geo[0], geo[1], geo[2]}, Tc{geo[3], geo[4], geo[5]}, Th{geo[6], geo[7], geo[8]}, Tf{geo[9], geo[10], geo[11]};
    const Q wb = qmul(qaxis(AX, KD::LEAN_HIPS * lv), w0(base));
    const Q wc = qmul(qaxis(AX, lv), w0(chest));
    const Q wh = qmul(qaxis(AX, -g), bw(head));
    const V3 F = B + qrot(wb, Tc) + qrot(wc, Th) + qrot(wh, Tf);
    const V3 K = F + qrot(qaxis(AX, -g), V3{0.0f, face[0] * std::cos(vroll(face)), face[1] + KD::GAP});
    *y = K.y;
    *z = K.z;
}
float gap_at(const float* geo, const float* face, float L, float g) {
    float lp, vy, lv, py, pz, ky, kz;
    krules(L, g, &lp, &vy, &lv);
    pcontact(lp, g, &py, &pz);
    vcontact(geo, face, lv, g, &ky, &kz);
    return py + vy - ky;
}
/// the kiss's line: tilted so both kiss points are equally high
float solve_g(const float* geo, const float* face, float L) {
    float lo = KD::G_LO, hi = KD::G_HI;
    if (gap_at(geo, face, L, lo) <= 0.0f) {
        return lo;
    }
    if (gap_at(geo, face, L, hi) >= 0.0f) {
        return hi;
    }
    for (int i = 0; i < 22; i++) {
        const float mid = 0.5f * (lo + hi);
        if (gap_at(geo, face, L, mid) > 0.0f) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return 0.5f * (lo + hi);
}
struct KAt {
    float g, lp, lv, H, zv, fz;
};
/// with the lean L_NOM + k steps: the line, the leans, the kiss point's height and how far ahead of the villager, how
/// far forward the player's weight has to go
KAt plan_at(const float* geo, const float* face, float D, int k) {
    KAt a;
    const float L = KD::L_NOM + KD::L_STEP * static_cast<float>(k);
    a.g = solve_g(geo, face, L);
    float vy, py, pz;
    krules(L, a.g, &a.lp, &vy, &a.lv);
    vcontact(geo, face, a.lv, a.g, &a.H, &a.zv);
    pcontact(a.lp, a.g, &py, &pz);
    a.fz = (D - a.zv) - pz;
    return a;
}
/// how far in the player is (0 .. 1), its rock back before, the kiss's sway, the bounce after
void ktimes(int f, float* e, float* ant, float* sway, float* bounce) {
    const float ff = static_cast<float>(f);
    *e = f <= KD::T_REL ? smooth((ff - KD::T_IN0) / (KD::T_KISS - KD::T_IN0)) : 1.0f - smooth((ff - KD::T_REL) / (KD::T_OUT - KD::T_REL));
    *ant = std::sin(PI * clampf(ff / 12.0f, 0.0f, 1.0f));
    *sway = std::sin(PI * clampf((ff - KD::T_KISS) / (KD::T_REL - KD::T_KISS), 0.0f, 1.0f));
    const float t = clampf((ff - KD::T_BOUNCE) / (KD::N - 6 - KD::T_BOUNCE), 0.0f, 1.0f);
    *bounce = std::fabs(std::sin(2 * PI * t)) * (1.0f - 0.5f * t);
}
/// the hop back (and forward again after the kiss) at frame f: how far back the body is, how high off the ground
void khop(int f, float back, float* hz, float* hy) {
    if (back <= 0.0f) {
        *hz = 0.0f;
        *hy = 0.0f;
        return;
    }
    const float ff = static_cast<float>(f);
    const float t = clampf(f <= KD::T_REL ? (ff - KD::HOP0) / KD::HOP_T : 1.0f - (ff - (KD::T_REL + 4)) / KD::HOP_T, 0.0f, 1.0f);
    *hz = back * smooth(t);
    *hy = KD::HOP_H * (back / 4.0f < 1.0f ? back / 4.0f : 1.0f) * std::sin(PI * t);
}
/// how far the player's body rises and goes forward so its kiss point is H high and Z ahead of where it stands
void kshifts(float H, float Z, float g, float lp, float back, float* vy, float* fz) {
    float cy, cz;
    pcontact(lp, g, &cy, &cz);
    *vy = clampf(H - cy, KD::VY_MIN, KD::VY_MAX);
    *fz = clampf(Z + back - cz, KD::FZ_LO, KD::FZ_HI);
}
/// the player at frame f: local rotations of the bones, the base's translation
void kpose(int f, float g, float lp, float vy, float fz, float back, Q* rot, V3* base_t) {
    const float ff = static_cast<float>(f);
    float e, ant, sway, bounce, hz, hy;
    ktimes(f, &e, &ant, &sway, &bounce);
    khop(f, back, &hz, &hy);
    const float lean = lp * e - 0.06f * ant * (1.0f - e) - 0.05f * bounce;
    const float up = vy * e + KD::BOUNCE_H * bounce;
    *base_t = {0.0f, BASE_Y + up + hy, fz * e - 0.5f * ant * (1.0f - e) - hz};
    const Q wb = qmul(qaxis(AX, KD::LEAN_HIPS * lean), w0(base));
    const Q wc = qmul(qaxis(AX, lean), w0(chest));
    const Q wk = qmul(qmul(qaxis(AX, g - KD::ALPHA), qaxis(kn0(), KD::ROLL + KD::ROLL_SWAY * sway)), bw(head)); // in the kiss
    const Q wh = qmul(qaxis(AZ, -0.08f * bounce), slerp(w0(head), wk, e));
    const Q ww = w0(waist);
    for (int b = 0; b < BONES; b++) {
        rot[b] = r0(b);
    }
    rot[base] = wb;
    rot[chest] = qmul(qconj(wb), wc);
    rot[head] = qmul(qconj(wc), wh);
    rot[waist] = qmul(qconj(wb), ww);
    for (int side = 0; side < 2; side++) { // the arms trail behind; out with the bounce
        const int arm = side ? Rarm1 : Larm1;
        const float sgn = side ? -1.0f : 1.0f;
        const Q wa = qmul(qaxis(AX, 0.8f * lean + 0.30f * e), w0(arm));
        rot[arm] = qmul(qmul(qconj(wc), wa), qaxis(AZ, sgn * (0.10f * e + 0.25f * bounce)));
    }
    // the legs: a half step in with the weight (the right foot), the other where it stood; on the toes when the body
    // is up; both come along in the hop
    const float heel = vy * e > 0.0f ? vy * e : 0.0f;
    const float air = KD::BOUNCE_H * bounce;
    const float step = KD::STEP_FOOT * (fz > 0.0f ? fz : 0.0f);
    float sp, mp;
    bool moving;
    if (f <= KD::T_REL) {
        sp = smooth((ff - KD::T_IN0) / 12.0f);
        moving = f > KD::T_IN0 && f < KD::T_IN0 + 12;
        mp = (ff - KD::T_IN0) / 12.0f;
    } else {
        sp = 1.0f - smooth((ff - (KD::T_REL + 2)) / 12.0f);
        moving = f > KD::T_REL + 2 && f < KD::T_REL + 14;
        mp = (ff - KD::T_REL - 2) / 12.0f;
    }
    const float lift = moving ? 1.3f * std::sin(PI * mp) * (step / 3.0f < 1.0f ? step / 3.0f : 1.0f) : 0.0f;
    const float wl = f <= KD::N - 12 ? smooth(ff / 6.0f) : 1.0f - smooth((ff - (KD::N - 12)) / 10.0f);
    const float tip = (heel + air) / 1.2f;
    const Q toes = qaxis(AX, 0.30f * (tip < 1.0f ? tip : 1.0f));
    for (int side = 0; side < 2; side++) {
        const int b1 = side ? Rfoot1 : Lfoot1, b2 = b1 + 1, b3 = b1 + 2;
        const V3 foot = (side ? V3{P0_RFOOT3[0], P0_RFOOT3[1] + lift, P0_RFOOT3[2] + step * sp}
                              : V3{P0_LFOOT3[0], P0_LFOOT3[1], P0_LFOOT3[2]}) +
                        V3{0.0f, 0.7f * heel + 0.85f * air + 1.3f * hy, -hz};
        const V3 hip = *base_t + qrot(ww, tt(b1));
        V3 v1, v2;
        ik2(hip, foot, LEG1, LEG2, V3{side ? -0.25f : 0.25f, 0.0f, 1.0f}, &v1, &v2);
        const Q t1 = qmul(arc(xb(b1), v1), bw(b1));
        const Q t2 = qmul(arc(xb(b2), v2), bw(b2));
        rot[b1] = slerp(r0(b1), qnorm(qmul(qconj(ww), t1)), wl);
        rot[b2] = slerp(r0(b2), qnorm(qmul(qconj(t1), t2)), wl);
        rot[b3] = slerp(r0(b3), qnorm(qmul(qconj(t2), qmul(toes, w0(b3)))), wl);
    }
}
/// the villager at frame f: local rotations of the bones
void vkpose(int f, float g, float lv, float roll, Q* rot) {
    const float ff = static_cast<float>(f);
    const float ev = f <= KD::TV_REL ? smooth((ff - KD::TV_IN0) / (KD::T_KISS - KD::TV_IN0))
                                     : 1.0f - smooth((ff - KD::TV_REL) / (KD::TV_OUT - KD::TV_REL));
    const float sway = std::sin(PI * clampf((ff - KD::T_KISS) / (KD::T_REL - KD::T_KISS), 0.0f, 1.0f));
    const float t = clampf((ff - KD::TV_HAPPY) / (KD::N - 4 - KD::TV_HAPPY), 0.0f, 1.0f);
    const float wig = std::sin(4 * PI * t) * std::sin(PI * t), lift = std::sin(PI * t); // pleased: a wiggle, a lift
    const float lean = lv * ev - 0.04f * lift;
    const Q wb = qmul(qaxis(AX, KD::LEAN_HIPS * lean), w0(base));
    const Q wc = qmul(qmul(qaxis(AX, lean), qaxis(AZ, 0.06f * wig)), w0(chest));
    const Q wk = qmul(qmul(qaxis(AX, -g), qaxis(AZ, roll + KD::ROLL_SWAY * sway)), bw(head)); // the head in the kiss
    const Q wh = qmul(qmul(qaxis(AZ, -0.08f * wig), qaxis(AX, -0.10f * lift)), slerp(w0(head), wk, ev));
    for (int b = 0; b < BONES; b++) {
        rot[b] = r0(b);
    }
    rot[base] = wb;
    rot[chest] = qmul(qconj(wb), wc);
    rot[head] = qmul(qconj(wc), wh);
    rot[waist] = qmul(qconj(wb), w0(waist)); // the legs stay as they stood
    for (int side = 0; side < 2; side++) { // the arms hang, come out a little, flap after
        const int arm = side ? Rarm1 : Larm1;
        const float sgn = side ? -1.0f : 1.0f;
        const Q wa = qmul(qaxis(AX, 0.5f * lean + 0.10f * ev), w0(arm));
        rot[arm] = qmul(qmul(qconj(wc), wa), qaxis(AZ, sgn * (0.12f * ev + 0.14f * lift + 0.07f * wig)));
    }
}

// ---- the place holders' tracks -------------------------------------------------------------------------------------
BLOB_FN(int, canim_find, P<const char>); /* anim.c */
BLOB_FN(P<u8>, canim_res, int);
u32 h32(const u8* p) {
    u32 v;
    std::memcpy(&v, p, 4);
    return v;
}
s32 rel(const u8* p) {
    return static_cast<s32>(h32(p));
}
float hf(const u8* p) {
    float v;
    std::memcpy(&v, p, 4);
    return v;
}
void put(u8* p, float v) {
    std::memcpy(p, &v, 4);
}
/// A place holder animation of the scripts' (every bone of PetData baked over n frames): its tracks.
struct Tracks {
    int k = -1; // its animation index, -1: no such file, or not the place holder
    u8* rots[BONES] = {};
    u8* trans = nullptr; // the base's translation (the player's only)
};
Tracks tracks_of(const char* name, int n) {
    Tracks t;
    const int k = canim_find(GS(name));
    const P<u8> res = k >= 0 ? canim_res(k) : P<u8>();
    u8* const canm = res ? HostOf(res.a, 0x28) : nullptr;
    if (!canm || h32(canm + 0x18) != static_cast<u32>(BONES) || hf(canm + 0x14) != static_cast<float>(n)) {
        return t;
    }
    u8* const dict = canm + 0x1c + rel(canm + 0x1c);
    for (int i = 0; i < BONES; i++) {
        u8* const node = dict + 0x1c + 0x10 * i;
        const char* const name_ = reinterpret_cast<const char*>(node + 8 + rel(node + 8));
        u8* const el = node + 12 + rel(node + 12);
        for (int b = 0; b < BONES; b++) {
            if (std::strcmp(name_, NAME[b]) == 0 && h32(el + 8) == 8 && h32(el + 0xc)) {
                t.rots[b] = el + 0xc + rel(el + 0xc);
                if (b == base && h32(el + 0x10)) {
                    t.trans = el + 0x10 + rel(el + 0x10);
                }
            }
        }
    }
    for (int b = 0; b < BONES; b++) {
        if (!t.rots[b] || hf(t.rots[b] + 4) != static_cast<float>(n)) {
            return t;
        }
    }
    t.k = k;
    return t;
}
/// One frame's rotations into the tracks (frames 0..N and a copy of the last, as the file has them); no sign flips.
void put_frame(const Tracks& t, int f, const Q* rot, Q* last) {
    for (int b = 0; b < BONES; b++) {
        Q q = rot[b];
        if (f && q.x * last[b].x + q.y * last[b].y + q.z * last[b].z + q.w * last[b].w < 0) {
            q = {-q.x, -q.y, -q.z, -q.w};
        }
        last[b] = q;
        u8* const p = t.rots[b] + 0x10 + 20 * f;
        put(p, q.x);
        put(p + 4, q.y);
        put(p + 8, q.z);
        put(p + 12, q.w);
    }
}

// ---- the hug: both blend between standing and their species' hold (tools/build_hug_anim.py's timeline); the player
//      steps in and back, each foot staying where it was put down ----------------------------------------------------
namespace HD = HugData;
struct HW {
    float e, a_open, a_wrap, sway, sq, bounce, knee;
};
float hramp(float f, int t0, int t1) {
    return smooth((f - static_cast<float>(t0)) / static_cast<float>(t1 - t0));
}
HW hweights(int fi) {
    const float f = static_cast<float>(fi);
    HW w;
    if (fi <= HD::T_REL) {
        w.e = hramp(f, HD::T_IN0, HD::T_IN);
        w.a_open = hramp(f, HD::T_OPEN0, HD::T_OPEN);
        w.a_wrap = hramp(f, HD::T_WRAP0, HD::T_WRAP);
        w.knee = hramp(f, HD::T_KNEE0, HD::T_KNEE);
    } else {
        w.e = 1.0f - hramp(f, HD::T_OUT0, HD::T_OUT);
        w.a_wrap = 1.0f - hramp(f, HD::T_REL, HD::T_UNWRAP);
        w.a_open = 1.0f - hramp(f, HD::T_DOWN0, HD::T_DOWN);
        w.knee = 1.0f - hramp(f, HD::T_RISE0, HD::T_RISE);
    }
    const float k = clampf((f - static_cast<float>(HD::T_SWAY0)) / 8.0f, 0.0f, 1.0f) *
                    clampf((static_cast<float>(HD::T_SWAY1) - f) / 8.0f, 0.0f, 1.0f);
    w.sway = HD::SWAY * k * std::sin(2 * PI * (f - static_cast<float>(HD::T_SWAY0)) / HD::SWAY_PERIOD);
    const float a = (f - HD::T_SQ1) / 5.0f, b = (f - HD::T_SQ2) / 5.0f;
    w.sq = HD::SQUEEZE * (std::exp(-a * a) + std::exp(-b * b));
    const float t = clampf((f - static_cast<float>(HD::T_BOUNCE)) / static_cast<float>(HD::N - 4 - HD::T_BOUNCE), 0.0f, 1.0f);
    w.bounce = std::fabs(std::sin(2 * PI * t)) * (1.0f - 0.5f * t);
    return w;
}
/// how much of the way in the body is at frame f (0 .. 1)
float hprogress(float f) {
    if (f <= static_cast<float>(HD::T_STEP1)) {
        return hramp(f, HD::T_STEP0, HD::T_STEP1);
    }
    return 1.0f - hramp(f, HD::T_BACK0, HD::T_BACK1);
}
/// the steps at frame f for a way in of A: each foot (0 left, 1 right): how far ahead of where it stands under the
/// body, how high it is lifted
void hgait(int fi, float A, float* dz, float* lift) {
    const float f = static_cast<float>(fi);
    const bool in = fi <= HD::T_STEP1;
    const float u = clampf(in ? (f - HD::T_STEP0) / static_cast<float>(HD::T_STEP1 - HD::T_STEP0)
                              : (f - HD::T_BACK0) / static_cast<float>(HD::T_BACK1 - HD::T_BACK0),
                           0.0f, 1.0f);
    const float a = in ? 0.0f : A, b = in ? A : 0.0f, sign = b > a ? 1.0f : -1.0f;
    const float p = a + (b - a) * smooth(u);
    float at[2] = {a, a};
    lift[0] = lift[1] = 0.0f;
    for (int i = 0; i < HD::SWINGS; i++) {
        const int side = in ? (i & 1 ? 0 : 1) : (i & 1 ? 1 : 0); /* in: right, left, ...; back: left, right, ... */
        float q = b; /* the last two: where the body stops */
        if (i < HD::SWINGS - 2) { /* put down ahead of where the body will be */
            q = a + (b - a) * smooth(static_cast<float>(i + 1) / static_cast<float>(HD::SWINGS)) + sign * HD::LEAD;
            q = sign > 0 ? (q < b ? q : b) : (q > b ? q : b);
        }
        const float s = clampf(u * static_cast<float>(HD::SWINGS) - static_cast<float>(i), 0.0f, 1.0f);
        if (s >= 1.0f) {
            at[side] = q;
        } else if (s > 0.0f) {
            at[side] = at[side] + (q - at[side]) * smooth(s);
            lift[side] = HD::LIFT * std::sin(PI * s);
        }
    }
    dz[0] = at[0] - p;
    dz[1] = at[1] - p;
}
/// the legs for a base `by` high and each foot (dz ahead, lifted) (+ up: off the ground in a hop), into rot;
/// -> the base's height (lowered as far as the legs need to reach both feet)
float hlegs(Q* rot, float by, const float* dz, const float* lift, float up) {
    const Q ww = w0(waist);
    const float leg_max = LEG1 + LEG2 - HD::LEG_SLACK;
    V3 tgt[2];
    for (int s = 0; s < 2; s++) {
        tgt[s] = {HD::FOOT0[s][0], HD::FOOT0[s][1] + lift[s] + up, HD::FOOT0[s][2] + dz[s]};
        const float hx = HD::HIP[s][0] - tgt[s].x, hz = HD::HIP[s][2] - tgt[s].z;
        const float room = leg_max * leg_max - hx * hx - hz * hz;
        const float top = tgt[s].y + std::sqrt(room > 0.0f ? room : 0.0f) - HD::HIP[s][1];
        by = by < top ? by : top;
    }
    for (int s = 0; s < 2; s++) {
        const int b1 = s ? Rfoot1 : Lfoot1, b2 = b1 + 1, b3 = b1 + 2;
        const V3 hip{HD::HIP[s][0], by + HD::HIP[s][1], HD::HIP[s][2]};
        V3 v1, v2;
        ik2(hip, tgt[s], LEG1, LEG2, V3{s ? -0.5f : 0.5f, 0.0f, 1.0f}, &v1, &v2);
        const Q t1 = qmul(arc(xb(b1), v1), bw(b1)), t2 = qmul(arc(xb(b2), v2), bw(b2));
        rot[b1] = qnorm(qmul(qconj(ww), t1));
        rot[b2] = qnorm(qmul(qconj(t1), t2));
        rot[b3] = qnorm(qmul(qconj(t2), w0(b3)));
    }
    return by;
}
Q hq(const float (*H)[4], int b) {
    return {H[b][0], H[b][1], H[b][2], H[b][3]};
}
/// the pose at frame f of an actor whose hold is H (local rotations); sway_sign: the two sway the same way in the
/// world; -> the weights
HW hblend(int f, const float (*H)[4], float open_scale, float sway_sign, Q* rot) {
    const HW w = hweights(f);
    for (int b = 0; b < BONES; b++) {
        rot[b] = slerp(r0(b), hq(H, b), w.e);
    }
    for (int side = 0; side < 2; side++) { /* out to open, then round to the hold */
        const int a = side ? Rarm1 : Larm1;
        for (int k = 0; k < 2; k++) {
            const int b = a + k;
            const Q op = slerp(r0(b), hq(HD::OPEN, 2 * side + k), open_scale);
            rot[b] = slerp(slerp(r0(b), op, w.a_open), hq(H, b), w.a_wrap);
        }
        rot[a + 2] = slerp(r0(a + 2), hq(H, a + 2), w.a_wrap);
    }
    rot[base] = qmul(qaxis(AZ, sway_sign * w.sway), rot[base]);
    rot[chest] = qmul(qaxis(AX, w.sq), rot[chest]);
    rot[waist] = qmul(qconj(rot[base]), w0(waist)); /* the legs hang as they stood, whatever the hips do */
    return w;
}
void hpose(int f, int sp, Q* rot, V3* base_t) {
    const HW w = hblend(f, HD::HOLD_P[sp], 1.0f, -1.0f, rot);
    const float up = HD::BOUNCE_H * w.bounce;
    float dz[2], lift[2];
    hgait(f, HD::STEP[sp], dz, lift);
    *base_t = {0.0f, hlegs(rot, BASE_Y + HD::KNEES[sp] * w.knee + up, dz, lift, up), 0.0f};
}
void vhpose(int f, int sp, Q* rot) {
    hblend(f, HD::HOLD_V[sp], HD::V_OPEN, 1.0f, rot);
    const float t = clampf((static_cast<float>(f) - HD::TV_HAPPY) / static_cast<float>(HD::N - 4 - HD::TV_HAPPY), 0.0f, 1.0f);
    const float wig = std::sin(4 * PI * t) * std::sin(PI * t), lift = std::sin(PI * t); /* pleased: a wiggle, a lift */
    rot[chest] = qmul(qaxis(AZ, 0.06f * wig), rot[chest]);
    rot[head] = qmul(qmul(qaxis(AZ, -0.08f * wig), qaxis(AX, -0.10f * lift)), rot[head]);
}

// ---- the cheek kiss (the relationships' phase 2: tools/build_cheek_anim.py's timeline) ----------------------------
namespace CD = CheekData;
float cramp(float f, int a, int b) {
    return smooth((f - static_cast<float>(a)) / static_cast<float>(b - a));
}
struct CW {
    float turn, knee, touch, lean, hands;
};
CW cweights(int fi) {
    const float f = static_cast<float>(fi);
    return {cramp(f, CD::T_TURN0, CD::T_TURN) - cramp(f, CD::T_UNTURN0, CD::T_UNTURN),
            cramp(f, CD::T_KNEE0, CD::T_KNEE) - cramp(f, CD::T_UNTURN0, CD::T_UNTURN),
            cramp(f, CD::T_TOUCH0, CD::T_TOUCH) - cramp(f, CD::T_UNTOUCH0, CD::T_UNTOUCH),
            cramp(f, CD::T_IN0, CD::T_IN) - cramp(f, CD::T_OUT0, CD::T_OUT),
            cramp(f, CD::T_HANDS0, CD::T_HANDS) - cramp(f, CD::T_HANDS_OFF0, CD::T_HANDS_OFF)};
}
float cprogress(float f) {
    if (f <= static_cast<float>(CD::T_STEP1)) {
        return cramp(f, CD::T_STEP0, CD::T_STEP1);
    }
    return 1.0f - cramp(f, CD::T_BACK0, CD::T_BACK1);
}
/// two steps in (right, left) and back (left, right), each foot straight to where the body stops
void cgait(int fi, float A, float* dz, float* lift) {
    const float f = static_cast<float>(fi);
    const bool in = fi <= CD::T_STEP1;
    const float u = clampf(in ? (f - CD::T_STEP0) / static_cast<float>(CD::T_STEP1 - CD::T_STEP0)
                              : (f - CD::T_BACK0) / static_cast<float>(CD::T_BACK1 - CD::T_BACK0),
                           0.0f, 1.0f);
    const float a = in ? 0.0f : A, b = in ? A : 0.0f;
    const float p = a + (b - a) * smooth(u);
    float at[2] = {a, a};
    lift[0] = lift[1] = 0.0f;
    for (int i = 0; i < CD::SWINGS; i++) {
        const int side = in ? (i & 1 ? 0 : 1) : (i & 1 ? 1 : 0);
        const float s = clampf(u * static_cast<float>(CD::SWINGS) - static_cast<float>(i), 0.0f, 1.0f);
        if (s >= 1.0f) {
            at[side] = b;
        } else if (s > 0.0f) {
            at[side] = at[side] + (b - at[side]) * smooth(s);
            lift[side] = CD::LIFT * std::sin(PI * s);
        }
    }
    dz[0] = at[0] - p;
    dz[1] = at[1] - p;
}
/// the right hand on its way to the cheek: IK to a point along the line (from the shoulder), blended in from the arm
/// as it hangs over the first quarter
void ctouch_arm(Q* rot, float touch) {
    if (touch <= 0.0f) {
        return;
    }
    const V3 rest{CD::HAND_REST[0], CD::HAND_REST[1], CD::HAND_REST[2]};
    const V3 cheek{CD::HAND_CHEEK[0], CD::HAND_CHEEK[1], CD::HAND_CHEEK[2]};
    V3 u1, u2;
    ik2(V3{0.0f, 0.0f, 0.0f}, lerp(rest, cheek, touch), ARM, ARM, V3{CD::TOUCH_POLE[0], CD::TOUCH_POLE[1], CD::TOUCH_POLE[2]},
        &u1, &u2);
    const Q t1 = qmul(arc(xb(Rarm1), u1), bw(Rarm1)), t2 = qmul(arc(xb(Rarm2), u2), bw(Rarm2));
    const Q ik1 = qnorm(qmul(qconj(w0(chest)), t1)), ik2_ = qnorm(qmul(qconj(t1), t2));
    const float k = touch * 4.0f < 1.0f ? touch * 4.0f : 1.0f;
    rot[Rarm1] = slerp(r0(Rarm1), ik1, k);
    rot[Rarm2] = slerp(r0(Rarm2), ik2_, k);
}
void cpose(int f, int sp, Q* rot, V3* base_t) {
    const CW w = cweights(f);
    for (int b = 0; b < BONES; b++) {
        rot[b] = slerp(slerp(r0(b), hq(CD::P_TURN, b), w.turn), hq(CD::P_TOUCH, b), w.touch);
    }
    ctouch_arm(rot, w.touch);
    float dz[2], lift[2];
    cgait(f, CD::STEP[sp], dz, lift);
    *base_t = {0.0f, hlegs(rot, BASE_Y + CD::KNEES[sp] * w.knee, dz, lift, 0.0f), 0.0f};
}
void vcpose(int f, int sp, Q* rot) {
    const CW w = cweights(f);
    for (int b = 0; b < BONES; b++) {
        const bool arm = b == Larm1 || b == Larm2 || b == Lhand || b == Rarm1 || b == Rarm2 || b == Rhand;
        rot[b] = slerp(r0(b), hq(CD::HOLD_V[sp], b), arm ? w.hands : w.lean);
    }
    const float fl = static_cast<float>(f);
    const float k = clampf((fl - CD::T_NUZ0) / 6.0f, 0.0f, 1.0f) * clampf((CD::T_NUZ1 - fl) / 6.0f, 0.0f, 1.0f);
    const float nuz = CD::NUZ[sp] * k * std::sin(2 * PI * (fl - CD::T_NUZ0) / 10.0f); /* a little nuzzle */
    rot[head] = qmul(qaxis(AZ, nuz), rot[head]);
    const float t = clampf((fl - CD::TV_HAPPY) / static_cast<float>(CD::N - 10 - CD::TV_HAPPY), 0.0f, 1.0f);
    const float wig = std::sin(4 * PI * t) * std::sin(PI * t), lift = std::sin(PI * t); /* pleased */
    rot[chest] = qmul(qaxis(AZ, 0.07f * wig), rot[chest]);
    rot[head] = qmul(qmul(qaxis(AZ, -0.09f * wig), qaxis(AX, -0.10f * lift)), rot[head]);
}

/* The entries the mod's names still stand for (recomp/hooks.txt): the player's pat with the usual palm, how far a
   spot may be. port_kiss.cpp calls PetMakePlayer / PetPlanFor themselves. */
int pet_anim_make(float H, float Z, int left) {
    return PetMakePlayer(H, Z, PHI, 0.0f, left);
}
float pet_reach_max(float H, int) {
    return reach(H, PHI, 0.6f);
}

} // namespace

PetPlan PetPlanFor(const float* geo, float D) {
    V3 F, K;
    float phi, s;
    int k = 0;
    while (true) {
        s = S_MIN + 0.05f * static_cast<float>(k);
        vhead(geo, s, PHI, &F, &K, &phi);
        if (K.y <= H_GOOD || s >= S_MAX - 1e-4f) {
            break;
        }
        k++;
    }
    int j = 0;
    while (K.y > H_HIGH && PHI + 0.05f * static_cast<float>(j + 1) <= PHI_MAX + 1e-4f) { // still high: further round
        j++;
        vhead(geo, s, PHI + 0.05f * static_cast<float>(j), &F, &K, &phi);
    }
    const float R = geo[12], H = K.y, Z = D - K.z;
    const float room = (R + HEAD_R + GAP) * (R + HEAD_R + GAP) - (HEAD_Y - F.y) * (HEAD_Y - F.y); // the heads GAP apart
    const float need = HEAD_FWD + (room > 0 ? std::sqrt(room) : 0.0f) - R * std::sin(phi);
    const float r5 = reach(H, phi, 0.5f), r6 = reach(H, phi, 0.6f), r1 = reach(H, phi, 0.15f);
    const float m = need < r5 ? need : r5, lo = Z_NEAR > m ? Z_NEAR : m, hi = r6 > lo ? r6 : lo;
    PetPlan p{s, phi, H, Z, 0.0f, 0.0f};
    if (Z > hi) {
        const float to = r1 < hi ? r1 : hi;
        p.walk = Z - (lo > to ? lo : to);
        if (p.walk < 1.0f) {
            p.walk = 0.0f;
        }
    } else if (Z < lo - 0.75f) {
        p.back = lo - Z < BACK_MAX ? lo - Z : BACK_MAX;
    }
    return p;
}

float PetSkull(const char* code) {
    for (int i = 0; code && i < SKULLS; i++) {
        if (std::strncmp(code, SKULL_CODE[i], 3) == 0) {
            return SKULL[i];
        }
    }
    return SKULL_ANY;
}

const float* PetAnyGeo() { /* cat00's joints */
    static const float cat[13] = {0.0f, 10.2399f, 0.0f, 4.4425f, 0.0091f, -0.1041f, 7.218f, 0.0f, 0.0f, 8.2977f, -0.0091f, 0.1041f, SKULL_ANY};
    return cat;
}

int PetMakePlayer(float H, float Z, float phi, float back, int left) {
    const Tracks t = tracks_of("vins_pet_live", N);
    if (t.k < 0 || !t.trans) {
        return -1;
    }
    const float u = solve_u(H, Z + back, phi);
    Q last[BONES];
    for (int f = 0; f <= N + 1; f++) {
        Q rot[BONES];
        V3 bt;
        pose(f > N ? N : f, H, Z, phi, u, back, rot, &bt);
        if (left) {
            mirrored(rot, &bt);
        }
        put_frame(t, f, rot, last);
        u8* const p = t.trans + 0x10 + 16 * f;
        put(p, bt.x);
        put(p + 4, bt.y);
        put(p + 8, bt.z);
    }
    return t.k;
}

int PetMakeVillager(float s) {
    const Tracks t = tracks_of("vins_petted_live", N);
    if (t.k < 0) {
        return -1;
    }
    Q last[BONES];
    for (int f = 0; f <= N + 1; f++) {
        Q rot[BONES];
        vpose(f > N ? N : f, s, rot);
        put_frame(t, f, rot, last);
    }
    return t.k;
}

/// The planner and the pose makers against the script's own answers (port_pet_data.h): -> how many checks failed.
int TestPet() {
    int failed = 0;
    float worst = 0.0f;
    const auto off = [](const Q& q, const float* t) {
        const float sign = q.x * t[0] + q.y * t[1] + q.z * t[2] + q.w * t[3] < 0 ? -1.0f : 1.0f;
        return std::fabs(q.x * sign - t[0]) + std::fabs(q.y * sign - t[1]) + std::fabs(q.z * sign - t[2]) + std::fabs(q.w * sign - t[3]);
    };
    for (int i = 0; i < TEST_PLANS; i++) {
        const PetPlan p = PetPlanFor(TEST_GEO[i], TEST_GEO[i][13]);
        const float got[6] = {p.s, p.phi, p.H, p.Z, p.walk, p.back};
        for (int k = 0; k < 6; k++) {
            if (std::fabs(got[k] - TEST_PLAN[i][k]) > 2e-3f) {
                LOG_ERROR(Core_ARM11, "native port: pet: plan {} number {} is {} here, {} in the script", i, k, got[k], TEST_PLAN[i][k]);
                failed++;
            }
        }
    }
    for (int c = 0; c < TEST_CASES; c++) {
        const float* in = TEST_IN[c];
        const float u = solve_u(in[0], in[1] + in[3], in[2]);
        if (std::fabs(u - in[4]) > 1e-4f) {
            LOG_ERROR(Core_ARM11, "native port: pet: case {}: the weight shifts {} here, {} in the script", c, u, in[4]);
            failed++;
        }
        for (int i = 0; i < TEST_COUNT; i++) {
            Q rot[BONES];
            V3 bt;
            pose(TEST_FRAME[i], in[0], in[1], in[2], u, in[3], rot, &bt);
            if (in[5] != 0.0f) {
                mirrored(rot, &bt);
            }
            for (int b = 0; b < BONES; b++) {
                const float d = off(rot[b], TEST_ROT[c][i][b]);
                worst = d > worst ? d : worst;
            }
            const float* tb = TEST_BASE[c][i];
            const float d = std::fabs(bt.x - tb[0]) + std::fabs(bt.y - tb[1]) + std::fabs(bt.z - tb[2]);
            worst = d > worst ? d : worst;
        }
    }
    for (int i = 0; i < TEST_COUNT; i++) {
        Q rot[BONES];
        vpose(TEST_FRAME[i], TEST_S, rot);
        for (int b = 0; b < BONES; b++) {
            const float d = off(rot[b], TEST_VROT[i][b]);
            worst = d > worst ? d : worst;
        }
    }
    if (worst > 4e-3f) {
        LOG_ERROR(Core_ARM11, "native port: pet: the pose makers are {} off the script's frames", worst);
        failed++;
    } else if (!failed) {
        LOG_INFO(Core_ARM11, "native port: pet: the planner and the pose makers give the script's answers (largest difference {})", worst);
    }
    return failed;
}

// ---- the kiss ------------------------------------------------------------------------------------------------------
KissPlan KissPlanFor(const float* geo, const float* face, float D) {
    int k = 0;
    KAt a = plan_at(geo, face, D, k);
    float walk = 0.0f, back = 0.0f;
    if (a.fz > KD::FZ_MAX) {
        while (a.fz > KD::FZ_MAX && KD::L_NOM + KD::L_STEP * static_cast<float>(k + 1) <= KD::L_MAX + 1e-4f) {
            k++;
            a = plan_at(geo, face, D, k);
        }
        if (a.fz > KD::FZ_MAX) { // still too far: walk up to it and lean in as liked
            a = plan_at(geo, face, D, 0);
            walk = a.fz - KD::FZ_NOM;
        }
    } else if (a.fz < KD::FZ_MIN) {
        while (a.fz < KD::FZ_MIN && KD::L_NOM + KD::L_STEP * static_cast<float>(k - 1) >= KD::L_MIN - 1e-4f) {
            k--;
            a = plan_at(geo, face, D, k);
        }
        if (a.fz < KD::FZ_MIN) {
            back = KD::FZ_MIN - a.fz < KD::BACK_MAX ? KD::FZ_MIN - a.fz : KD::BACK_MAX;
        }
    }
    return {a.g, a.lp, a.lv, a.H, a.zv, walk, back};
}

const float* KissFace(const char* code) {
    for (int i = 0; code && i < KD::FACES; i++) {
        if (std::strncmp(code, KD::FACE_CODE[i], 3) == 0) {
            return KD::FACE[i];
        }
    }
    return KD::FACE_ANY;
}

const float* SpeciesGeo(const char* code) {
    for (int i = 0; code && i < KD::FACES; i++) {
        if (std::strncmp(code, KD::FACE_CODE[i], 3) == 0) {
            return KD::GEO[i];
        }
    }
    return nullptr;
}

float KissRoll(const float* face) {
    return vroll(face);
}

int KissFrames() {
    return KD::N;
}
int KissEyesShut() {
    return KD::T_CLOSE;
}
int KissEyesOpen() {
    return KD::T_OPEN;
}

float KissRetreat(float frame) {
    const float t = clampf((frame - KD::T_BOUNCE) / (KD::N - 6 - KD::T_BOUNCE), 0.0f, 1.0f);
    return t < 0.5f ? 1.2f * t : 0.6f + 0.8f * (t - 0.5f);
}

int KissMakePlayer(float H, float Z, float g, float lp, float back) {
    const Tracks t = tracks_of("vins_kiss_live", KD::N);
    if (t.k < 0 || !t.trans) {
        return -1;
    }
    float vy, fz;
    kshifts(H, Z, g, lp, back, &vy, &fz);
    Q last[BONES];
    for (int f = 0; f <= KD::N + 1; f++) {
        Q rot[BONES];
        V3 bt;
        kpose(f > KD::N ? KD::N : f, g, lp, vy, fz, back, rot, &bt);
        put_frame(t, f, rot, last);
        u8* const p = t.trans + 0x10 + 16 * f;
        put(p, bt.x);
        put(p + 4, bt.y);
        put(p + 8, bt.z);
    }
    return t.k;
}

int KissMakeVillager(float g, float lv, float roll) {
    const Tracks t = tracks_of("vins_kissed_live", KD::N);
    if (t.k < 0) {
        return -1;
    }
    Q last[BONES];
    for (int f = 0; f <= KD::N + 1; f++) {
        Q rot[BONES];
        vkpose(f > KD::N ? KD::N : f, g, lv, roll, rot);
        put_frame(t, f, rot, last);
    }
    return t.k;
}

/// The kiss's planner and pose makers against the script's own answers (port_kiss_data.h): -> how many checks failed.
int TestKiss() {
    int failed = 0;
    float worst = 0.0f;
    const auto off = [](const Q& q, const float* t) {
        const float sign = q.x * t[0] + q.y * t[1] + q.z * t[2] + q.w * t[3] < 0 ? -1.0f : 1.0f;
        return std::fabs(q.x * sign - t[0]) + std::fabs(q.y * sign - t[1]) + std::fabs(q.z * sign - t[2]) + std::fabs(q.w * sign - t[3]);
    };
    for (int i = 0; i < KD::TESTS; i++) {
        const float* geo = KD::TEST_GEO[i];
        const KissPlan p = KissPlanFor(geo, geo + 12, geo[14]);
        const float got[7] = {p.g, p.lp, p.lv, p.H, p.zv, p.walk, p.back};
        for (int k = 0; k < 7; k++) {
            if (std::fabs(got[k] - KD::TEST_PLAN[i][k]) > 3e-3f) {
                LOG_ERROR(Core_ARM11, "native port: kiss: plan {} number {} is {} here, {} in the script", i, k, got[k], KD::TEST_PLAN[i][k]);
                failed++;
            }
        }
        const float* in = KD::TEST_IN[i];
        float vy, fz;
        kshifts(in[0], in[1], in[2], in[3], in[4], &vy, &fz);
        if (std::fabs(vy - in[5]) > 2e-3f || std::fabs(fz - in[6]) > 2e-3f || std::fabs(vroll(geo + 12) - in[8]) > 1e-4f) {
            LOG_ERROR(Core_ARM11, "native port: kiss: case {}: the body rises {} and goes {} forward here, {} and {} in the script", i,
                      vy, fz, in[5], in[6]);
            failed++;
        }
        for (int c = 0; c < KD::TEST_COUNT; c++) {
            Q rot[BONES];
            V3 bt;
            kpose(KD::TEST_FRAME[c], in[2], in[3], in[5], in[6], in[4], rot, &bt);
            for (int b = 0; b < BONES; b++) {
                const float d = off(rot[b], KD::TEST_ROT[i][c][b]);
                worst = d > worst ? d : worst;
            }
            const float* tb = KD::TEST_BASE[i][c];
            const float d = std::fabs(bt.x - tb[0]) + std::fabs(bt.y - tb[1]) + std::fabs(bt.z - tb[2]);
            worst = d > worst ? d : worst;
            vkpose(KD::TEST_FRAME[c], in[2], in[7], in[8], rot);
            for (int b = 0; b < BONES; b++) {
                const float dv = off(rot[b], KD::TEST_VROT[i][c][b]);
                worst = dv > worst ? dv : worst;
            }
        }
    }
    if (worst > 4e-3f) {
        LOG_ERROR(Core_ARM11, "native port: kiss: the pose makers are {} off the script's frames", worst);
        failed++;
    } else if (!failed) {
        LOG_INFO(Core_ARM11, "native port: kiss: the planner and the pose makers give the script's answers (largest difference {})", worst);
    }
    return failed;
}

// ---- the hug -------------------------------------------------------------------------------------------------------
int HugSpecies(const char* code) {
    int cat = 0;
    for (int i = 0; i < HD::SPECIES; i++) {
        if (code && std::strncmp(code, HD::CODE[i], 3) == 0) {
            return i;
        }
        if (std::strcmp(HD::CODE[i], "cat") == 0) {
            cat = i;
        }
    }
    return cat; /* (a cat's hold for a code the table has not) */
}
int HugKnown(const char* code) {
    for (int i = 0; code && i < HD::SPECIES; i++) {
        if (std::strncmp(code, HD::CODE[i], 3) == 0) {
            return 1;
        }
    }
    return 0;
}
float HugAhead(int sp) {
    return HD::DIST[sp];
}
float HugSide(int sp) {
    return HD::SIDE[sp];
}
int HugFrames() {
    return HD::N;
}
int HugEyesShut() {
    return HD::T_CLOSE;
}
int HugEyesOpen() {
    return HD::T_SHUT_OPEN;
}
float HugStep(int sp) {
    return HD::STEP[sp];
}
float HugProgress(float frame) {
    return hprogress(frame);
}

int HugMakePlayer(int sp) {
    const Tracks t = tracks_of("vins_hug_live", HD::N);
    if (t.k < 0 || !t.trans) {
        return -1;
    }
    Q last[BONES];
    for (int f = 0; f <= HD::N + 1; f++) {
        Q rot[BONES];
        V3 bt;
        hpose(f > HD::N ? HD::N : f, sp, rot, &bt);
        put_frame(t, f, rot, last);
        u8* const p = t.trans + 0x10 + 16 * f;
        put(p, bt.x);
        put(p + 4, bt.y);
        put(p + 8, bt.z);
    }
    return t.k;
}

int HugMakeVillager(int sp) {
    const Tracks t = tracks_of("vins_hugged_live", HD::N);
    if (t.k < 0) {
        return -1;
    }
    Q last[BONES];
    for (int f = 0; f <= HD::N + 1; f++) {
        Q rot[BONES];
        vhpose(f > HD::N ? HD::N : f, sp, rot);
        put_frame(t, f, rot, last);
    }
    return t.k;
}

/// The hug's pose makers against the script's own frames (port_hug_data.h): -> how many checks failed.
int TestHug() {
    float worst = 0.0f;
    const auto off = [](const Q& q, const float* t) {
        const float sign = q.x * t[0] + q.y * t[1] + q.z * t[2] + q.w * t[3] < 0 ? -1.0f : 1.0f;
        return std::fabs(q.x * sign - t[0]) + std::fabs(q.y * sign - t[1]) + std::fabs(q.z * sign - t[2]) + std::fabs(q.w * sign - t[3]);
    };
    for (int i = 0; i < HD::TESTS; i++) {
        const int sp = HD::TEST_SPECIES[i];
        for (int c = 0; c < HD::TEST_COUNT; c++) {
            Q rot[BONES];
            V3 bt;
            hpose(HD::TEST_FRAME[c], sp, rot, &bt);
            for (int b = 0; b < BONES; b++) {
                const float d = off(rot[b], HD::TEST_ROT[i][c][b]);
                worst = d > worst ? d : worst;
            }
            const float* tb = HD::TEST_BASE[i][c];
            const float d = std::fabs(bt.x - tb[0]) + std::fabs(bt.y - tb[1]) + std::fabs(bt.z - tb[2]);
            worst = d > worst ? d : worst;
            const float dp = std::fabs(hprogress(static_cast<float>(HD::TEST_FRAME[c])) - HD::TEST_PROGRESS[c]);
            worst = dp > worst ? dp : worst;
            vhpose(HD::TEST_FRAME[c], sp, rot);
            for (int b = 0; b < BONES; b++) {
                const float dv = off(rot[b], HD::TEST_VROT[i][c][b]);
                worst = dv > worst ? dv : worst;
            }
        }
    }
    if (worst > 4e-3f) {
        LOG_ERROR(Core_ARM11, "native port: hug: the pose makers are {} off the script's frames", worst);
        return 1;
    }
    LOG_INFO(Core_ARM11, "native port: hug: the pose makers give the script's frames (largest difference {})", worst);
    return 0;
}

// ---- the cheek kiss -------------------------------------------------------------------------------------------------
float CheekAhead(int sp) {
    return CD::DIST[sp];
}
float CheekSide(int sp) {
    return CD::SIDE[sp];
}
float CheekStep(int sp) {
    return CD::STEP[sp];
}
int CheekFrames() {
    return CD::N;
}
int CheekEyesShut() {
    return CD::T_CLOSE;
}
int CheekEyesOpen() {
    return CD::T_SHUT_OPEN;
}
float CheekProgress(float frame) {
    return cprogress(frame);
}
int CheekMakePlayer(int sp) {
    const Tracks t = tracks_of("vins_cheek_live", CD::N);
    if (t.k < 0 || !t.trans) {
        return -1;
    }
    Q last[BONES];
    for (int f = 0; f <= CD::N + 1; f++) {
        Q rot[BONES];
        V3 bt;
        cpose(f > CD::N ? CD::N : f, sp, rot, &bt);
        put_frame(t, f, rot, last);
        u8* const p = t.trans + 0x10 + 16 * f;
        put(p, bt.x);
        put(p + 4, bt.y);
        put(p + 8, bt.z);
    }
    return t.k;
}
int CheekMakeVillager(int sp) {
    const Tracks t = tracks_of("vins_cheeked_live", CD::N);
    if (t.k < 0) {
        return -1;
    }
    Q last[BONES];
    for (int f = 0; f <= CD::N + 1; f++) {
        Q rot[BONES];
        vcpose(f > CD::N ? CD::N : f, sp, rot);
        put_frame(t, f, rot, last);
    }
    return t.k;
}
/// The cheek kiss's pose makers against the script's own frames (port_cheek_data.h): -> how many checks failed.
int TestCheek() {
    float worst = 0.0f;
    const auto off = [](const Q& q, const float* t) {
        const float sign = q.x * t[0] + q.y * t[1] + q.z * t[2] + q.w * t[3] < 0 ? -1.0f : 1.0f;
        return std::fabs(q.x * sign - t[0]) + std::fabs(q.y * sign - t[1]) + std::fabs(q.z * sign - t[2]) + std::fabs(q.w * sign - t[3]);
    };
    for (int i = 0; i < HD::SPECIES && i < CD::SPECIES; i++) {
        if (std::strcmp(HD::CODE[i], CD::CODE[i]) != 0) {
            LOG_ERROR(Core_ARM11, "native port: cheek: species {} is {} here, {} in the hug's table", i, CD::CODE[i], HD::CODE[i]);
            return 1;
        }
    }
    for (int i = 0; i < CD::TESTS; i++) {
        const int sp = CD::TEST_SPECIES[i];
        for (int c = 0; c < CD::TEST_COUNT; c++) {
            Q rot[BONES];
            V3 bt;
            cpose(CD::TEST_FRAME[c], sp, rot, &bt);
            for (int b = 0; b < BONES; b++) {
                const float d = off(rot[b], CD::TEST_ROT[i][c][b]);
                worst = d > worst ? d : worst;
            }
            const float* tb = CD::TEST_BASE[i][c];
            const float d = std::fabs(bt.x - tb[0]) + std::fabs(bt.y - tb[1]) + std::fabs(bt.z - tb[2]);
            worst = d > worst ? d : worst;
            const float dp = std::fabs(cprogress(static_cast<float>(CD::TEST_FRAME[c])) - CD::TEST_PROGRESS[c]);
            worst = dp > worst ? dp : worst;
            vcpose(CD::TEST_FRAME[c], sp, rot);
            for (int b = 0; b < BONES; b++) {
                const float dv = off(rot[b], CD::TEST_VROT[i][c][b]);
                worst = dv > worst ? dv : worst;
            }
        }
    }
    if (worst > 4e-3f) {
        LOG_ERROR(Core_ARM11, "native port: cheek: the pose makers are {} off the script's frames", worst);
        return 1;
    }
    LOG_INFO(Core_ARM11, "native port: cheek: the pose makers give the script's frames (largest difference {})", worst);
    return 0;
}

bool InstallPet() {
    return InstallFile("pet", {{"pet_anim_make", ENTRY(pet_anim_make)}, {"pet_reach_max", ENTRY(pet_reach_max)}});
}

} // namespace Native::Port
