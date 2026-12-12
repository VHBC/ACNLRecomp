// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// The mod's higher frame rate (blob/hfps.c, where the full story is), done natively and for any screen refresh rate:
// the same replacements of the mod's own functions (its caves in the game stay as they are), in C++ on the guest's
// memory.
//
// The game shows a frame every second refresh of the 3DS (59.83 Hz) and counts frames, not time. Here the framework's
// interval is 1 and the emulated screens refresh at the display's rate (AcnlVideo::RefreshTicks, set by the launcher),
// while the logic (and its input step, which must go with it) keeps the game's own pace: it runs at the first frame
// after each tick boundary, a tick being two 3DS refreshes of emulated time. Every other frame only draws, at its
// phase through the tick (0 to 1, counted in refreshes since the logic ran: frames are shown at refreshes): the camera
// is carried that far on, every model mesh is carried on by that much of its last tick's change (world matrix, bones,
// skinning pose; put back after the draw), layouts registered by the logic (fades, wipes) are registered again, UI
// panes are shown that far between the last tick and this one (a frame behind: UI jumps and stops dead, where
// carrying on would overshoot), and what a held-up object counts on per tick is restored. At 60 Hz the phase is 0.5:
// the mod's 50%. The mod's hfps_ahead (debug Toggles, 50 by default) scales it, and with hfps_on off the frames
// between only draw (at the 3DS's own rate the game then runs as stock).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <vector>
#include "common/logging/log.h"
#include "core/arm/recomp/native/native.h"
#include "core/arm/recomp/native/port.h"
#include "core/core.h"
#include "core/arm/recomp/os/os_clock.h"
#include "acnl_video/gpu.h"

namespace Native {

// (debug Toggles "60 fps parts", 2026-11-19, to find which carry hides the encyclopedia's fish): 0 all, 1 no camera,
// 2 no models, 3 no UI panes
int hfps_skip = 0;

namespace {

constexpr u32 FRAMEWORK_INTERVAL = 0x70;
constexpr u32 VT_EXEC = 0x6c;
constexpr int REFRESHES_A_TICK = 2;
constexpr u64 TICK_CYCLES = REFRESHES_A_TICK * AcnlVideo::FRAME_TICKS; // the game's tick, in emulated time
constexpr u32 VSYNC_BOTH = 0x402;
constexpr u32 FN_VSYNCS = 0x7b089c;
constexpr u32 FN_CAM_VIEW = 0x68ecd8;
constexpr u32 FN_CAM_FRUSTUM = 0x7467c8;
constexpr u32 FN_SHOW_STEP = 0x1f707c;
constexpr u32 FN_LYT_ADD = 0x569e6c;
constexpr u32 FN_INPUT_STEP = 0x5cee84;
constexpr u32 BS_GAME_CAMERA = 0x1a4;
constexpr u32 BS_FRUSTUM = 0x1ac;
constexpr u32 GC_TARGET = 0x24;
constexpr float CAM_JUMP = 40.0f;
constexpr u32 NODE_MODEL = 0x901974;
constexpr u32 NODE_SKELETAL = 0x9014bc;
constexpr u32 NODE_SCALED = 0x8c;
constexpr u32 NODE_WORLD = 0xc8;
constexpr u32 NODE_SKELETON = 0x220;
constexpr u32 SKEL_BONES = 0x40;
constexpr u32 SKEL_SKIN = 0x50;
constexpr u32 BONE_MATRIX = 0x30;
constexpr int MODELS = 4096; // a power of 2 (the mod: 512, in its memory budget)
constexpr int MODEL_HASH = 20; // 32 - log2(MODELS)
constexpr int MAX_BONES = 512; // a skeleton bigger than this is taken for garbage
constexpr int LOGIC_LAYOUTS = 64;
constexpr int PANES = 4096; // a power of 2
constexpr int PANE_HASH = 20;
constexpr int PANES_DEEP = 64;
constexpr u32 PANE_MATRIX = 0x80;
constexpr u32 PANE_SIZE = 0x48;
constexpr u32 PANE_ALPHA = 0xb5;
constexpr int PANE_VALUES = 15;
constexpr u32 PANE_CHILDREN = 0x14;
constexpr u32 PANE_SHOWN = 0xb7;
constexpr float PANE_JUMP = 120.0f;
constexpr float PANE_TURN = 0.5f;
constexpr u32 LYT_LAYOUT = 0x10;
constexpr u32 LYT_CHANGED = 0x11d;
constexpr u32 NW_LAYOUT = 0x901b9c;
constexpr u32 GAME_LAYOUT = 0x90615c;
constexpr u32 SHOW_ASKED = 0x249;
constexpr u32 SHOW_HAD = 0x24a;
constexpr int LOGIC_SHOWS = 8;
constexpr u32 LIST_TOP = 4;
constexpr u32 LIST_BOTTOM = 0x10;
constexpr float POSE_JUMP = 15.0f;
constexpr float POSE_TURN = 0.7f;

u32 sym_on, sym_ahead; // the mod's switches (its debug menu's Toggles change them)

// ---- this frame ----
int between;      // this frame only draws
float phase;      // of a frame between: how far through the tick it is shown (0 to 1)
float frame_step; // a refresh, as a part of a tick
float carry;      // models and camera are carried on by this much of a tick's change (0: they are not)
bool interpolate = true; // shown between the last tick and this one (a tick behind, never overshooting), not
                         // carried on past this one (no delay, but overshoots where a move stops)
float ui_back;    // UI panes are shown this much of a tick back from where they are
u64 tick_logic;   // the tick the logic last ran in
int tick = 1, draws;

bool Native3ds() {
    return AcnlVideo::RefreshTicks() == AcnlVideo::FRAME_TICKS;
}

// ---- the camera ----
struct {
    u32 bs, cam, gc, mat;
    float now[6], last[6];
    int ticks, noted; // noted: the tick its view was last built in the game's own way
    float held[6];    // the camera's own eye and target as last built (the game's, or ours): see CamHeld
    int carried, aimed; // (a count for the log: frames carried on, frames left alone as aimed elsewhere)
} cv;

// The camera's eye (its node's translation, written by FUN_004ee2b0) and look-at target (FUN_004f1e44): what
// FUN_0068ecd8 put there. A screen with its own 3D view can aim the same camera elsewhere after the logic built it
// (the encyclopedia's fish, 2026-11-19: with the view built again from the town's camera on the frames between, the
// fish was never in view); a camera that no longer holds what was built is left alone.
void CamHeld(Ctx* c, u32 cam, float* o) {
    const u32 node = R32(c, cam + 4), look = R32(c, cam + 8);
    for (int i = 0; i < 3; i++) {
        o[i] = node ? RF(c, node + 0x58 + i * 0x10) : 0.0f;
        o[3 + i] = look ? RF(c, look + 8 + i * 4) : 0.0f;
    }
}

void CamNote(Ctx* c) { // hfps_cam_note(bs, cam, mat, gc): a tick's view was built the game's own way
    const u32 bs = c->r[0], cam = c->r[1], mat = c->r[2], gc = c->r[3];
    if (cv.gc != gc) {
        cv.ticks = 0;
    }
    for (int i = 0; i < 6; i++) {
        cv.last[i] = cv.now[i];
        cv.now[i] = RF(c, gc + GC_TARGET + i * 4);
    }
    cv.bs = bs;
    cv.cam = cam;
    cv.mat = mat;
    cv.gc = gc;
    cv.ticks++;
    cv.noted = tick;
    CamHeld(c, cam, cv.held);
    Return(c);
}

void CamNone(Ctx* c) { // hfps_cam_none(): first person, planter preview: another eye
    cv.ticks = 0;
    cv.noted = 0;
    Return(c);
}

// The BsCamera's frustum (+0x1ac), which culls what is drawn: does it still hold what the camera gives (FN_CAM_FRUSTUM
// built again into a scratch buffer and compared, the bytes it writes only)? The encyclopedia puts its own fish view's
// frustum there after the logic (seen live 2026-11-19: +0x1b0..+0x29c held another view); carrying the camera on built
// the town's frustum again on every frame, and the fish was culled.
bool FrustumIsCameras(Ctx* c) {
    constexpr u32 SIZE = 0x200;
    static std::vector<u8> written; // which bytes FN_CAM_FRUSTUM writes (found once, with two fills)
    const u32 scratch = Port::CamScratch();
    if (!scratch) {
        return true;
    }
    std::vector<u8> a(SIZE), b(SIZE);
    if (written.empty()) {
        for (const u8 fill : {u8{0xAB}, u8{0x54}}) {
            std::vector<u8> f(SIZE, fill);
            for (u32 i = 0; i < SIZE; i += 4) {
                W32(c, scratch + i, f[i] | f[i] << 8 | f[i] << 16 | static_cast<u32>(f[i]) << 24);
            }
            Call(c, FN_CAM_FRUSTUM, {cv.cam, scratch});
            std::vector<u8>& o = fill == 0xAB ? a : b;
            for (u32 i = 0; i < SIZE; i++) {
                o[i] = R8(c, scratch + i);
            }
        }
        written.resize(SIZE);
        u32 n = 0;
        for (u32 i = 0; i < SIZE; i++) {
            written[i] = a[i] == b[i];
            n += written[i];
        }
        LOG_INFO(Core_ARM11, "native hfps: the frustum is {} bytes (compared before carrying the camera on)", n);
    }
    Call(c, FN_CAM_FRUSTUM, {cv.cam, scratch});
    for (u32 i = 0; i < SIZE; i++) {
        if (written[i] && R8(c, scratch + i) != R8(c, cv.bs + BS_FRUSTUM + i)) {
            return false;
        }
    }
    return true;
}

void CamAhead(Ctx* c) { // its view, built again `carry` of a tick on (each frame between: the last stays until the logic)
    if (hfps_skip == 1 || cv.noted != tick || cv.ticks < 2 || carry == 0.0f ||
        R32(c, cv.bs + BS_GAME_CAMERA) != cv.gc) {
        return;
    }
    float held[6];
    CamHeld(c, cv.cam, held);
    for (int i = 0; i < 6; i++) {
        if (held[i] != cv.held[i]) {
            cv.aimed++;
            return; // aimed elsewhere since (another screen's 3D view): not ours to carry on
        }
    }
    if (!FrustumIsCameras(c)) {
        cv.aimed++;
        return; // the frustum is another screen's (the encyclopedia's fish view): building it again culls its model
    }
    const u32 at = cv.gc + GC_TARGET;
    float keep[6];
    for (int i = 0; i < 6; i++) {
        const float d = cv.now[i] - cv.last[i];
        if (d > CAM_JUMP || d < -CAM_JUMP) {
            return;
        }
    }
    for (int i = 0; i < 6; i++) {
        keep[i] = RF(c, at + i * 4);
        WF(c, at + i * 4, cv.now[i] + (cv.now[i] - cv.last[i]) * carry);
    }
    Call(c, FN_CAM_VIEW, {cv.bs, cv.cam, cv.mat, cv.gc, 1});
    Call(c, R32(c, R32(c, cv.cam) + 8), {cv.cam});
    Call(c, FN_CAM_FRUSTUM, {cv.cam, cv.bs + BS_FRUSTUM});
    for (int i = 0; i < 6; i++) {
        WF(c, at + i * 4, keep[i]);
    }
    CamHeld(c, cv.cam, cv.held); // (what the next frame between will find, if no one else aims it)
    cv.carried++;
}

// ---- models ----
// A model drawn on the frames between of a tick keeps what its matrices were at this tick and the last (taken on the
// first frame between of each tick: the logic has run, the draw not yet), so every frame between of the tick carries
// it on from the same two.
struct Seen {
    u32 node;
    u32 bones; // the skeleton, if this model moved it this frame
    int tick, drawn;     // the tick its position was last noted in (logic), the frame it was last looked at
    int snap_tick;       // the tick `now` is of
    bool snap_known;     // `last` is of the tick before
    int snap_bones;      // bones in the snapshot
    bool snap_skin;      // the skinning pose too, after the bones
    float was[3], at[3], step[3];
    float world[3]; // the world translation before this frame carried it on (put back exactly)
    float scaled_last[12], scaled_now[12];
    std::vector<float> pose_last, pose_now; // bones (12 floats each), then the skinning pose's
};
std::vector<Seen> seen(MODELS);
std::vector<u16> moved(MODELS);
int moveds;

Seen* SeenTake(u32 n) {
    const u32 first = (n * 0x9E3779B1u) >> MODEL_HASH;
    u32 i = first;
    for (int k = 0; k < 16; k++, i = (i + 1) & (MODELS - 1)) {
        if (seen[i].node == n) {
            return &seen[i];
        }
    }
    i = first;
    for (int k = 0; k < 16; k++, i = (i + 1) & (MODELS - 1)) {
        if (tick - seen[i].tick > 1) {
            return &seen[i];
        }
    }
    return nullptr;
}

void Translation(Ctx* c, u32 n, u32 at, float* o) {
    for (int i = 0; i < 3; i++) {
        o[i] = RF(c, n + at + i * 0x10);
    }
}

void AddStep(Ctx* c, u32 row, const float* step, float sign) {
    for (int i = 0; i < 3; i++) {
        WF(c, row + i * 0x10, RF(c, row + i * 0x10) + step[i] * sign);
    }
}

void ReadFloats(Ctx* c, u32 m, float* o, int count) {
    for (int i = 0; i < count; i++) {
        o[i] = RF(c, m + i * 4);
    }
}

void WriteFloats(Ctx* c, u32 m, const float* v, int count) {
    for (int i = 0; i < count; i++) {
        WF(c, m + i * 4, v[i]);
    }
}

void CarryOn(Ctx* c, u32 m, const float* last, const float* now, int count, float f) {
    for (int i = 0; i < count; i++) {
        WF(c, m + i * 4, now[i] + (now[i] - last[i]) * f);
    }
}

// Bones, each carried on as a whole matrix, unless one jumped against the first bone's move (a new animation cutting
// in: carrying it on would overshoot), which then only goes along with that move.
void CarryBones(Ctx* c, u32 m, const float* last, const float* now, int bones, const float* root, float f) {
    for (int b = 0; b < bones; b++, m += BONE_MATRIX, last += 12, now += 12) {
        bool cut = false;
        for (int i = 0; i < 12 && !cut; i++) {
            float d = now[i] - last[i];
            if ((i & 3) == 3) {
                d -= root[i / 4];
            }
            const float limit = (i & 3) == 3 ? POSE_JUMP : POSE_TURN;
            cut = d > limit || d < -limit;
        }
        if (!cut) {
            CarryOn(c, m, last, now, 12, f);
            continue;
        }
        for (int i = 3; i < 12; i += 4) {
            WF(c, m + i * 4, now[i] + root[i / 4] * f);
        }
    }
}

u32 SkinOf(Ctx* c, u32 sk, int bones) { // the skinning pose, if this skeleton has one in use
    const u32 s = R32(c, sk + SKEL_SKIN);
    if (static_cast<s32>(R32(c, sk + SKEL_SKIN + 4) - s) / static_cast<s32>(BONE_MATRIX) != bones) {
        return 0;
    }
    for (int b = 0; b < bones; b++) {
        if (RF(c, s + b * BONE_MATRIX) != 0.0f || RF(c, s + b * BONE_MATRIX + 0x14) != 0.0f) {
            return s;
        }
    }
    return 0;
}

void ModelAhead(Ctx* c, Seen* e) {
    const u32 n = e->node;
    u32 sk = R32(c, n) == NODE_SKELETAL ? R32(c, n + NODE_SKELETON) : 0;
    for (int k = 0; sk && k < moveds; k++) {
        if (seen[moved[k]].bones == sk) {
            sk = 0; // moved already, by a model sharing it
        }
    }
    u32 m = 0, skin = 0;
    int bones = 0;
    if (sk) {
        m = R32(c, sk + SKEL_BONES);
        bones = static_cast<s32>(R32(c, sk + SKEL_BONES + 4) - m) / static_cast<s32>(BONE_MATRIX);
        if (bones < 0 || bones > MAX_BONES) {
            sk = 0;
            bones = 0;
        } else {
            skin = SkinOf(c, sk, bones);
        }
    }
    // the first frame between of this tick: what it is now, and what it was at the last tick
    if (e->snap_tick != tick) {
        const int floats = (bones + (skin ? bones : 0)) * 12;
        const bool had = e->snap_tick == tick - 1 && e->snap_bones == bones && e->snap_skin == (skin != 0);
        if (had) {
            std::copy(e->scaled_now, e->scaled_now + 12, e->scaled_last);
            e->pose_last.swap(e->pose_now);
        }
        e->pose_now.resize(floats);
        ReadFloats(c, n + NODE_SCALED, e->scaled_now, 12);
        if (bones) {
            ReadFloats(c, m, e->pose_now.data(), bones * 12);
        }
        if (skin) {
            ReadFloats(c, skin, e->pose_now.data() + bones * 12, bones * 12);
        }
        if (!had) {
            std::copy(e->scaled_now, e->scaled_now + 12, e->scaled_last);
            e->pose_last = e->pose_now;
        }
        e->snap_tick = tick;
        e->snap_known = had;
        e->snap_bones = bones;
        e->snap_skin = skin != 0;
    }
    float f = carry, d[3], root[3] = {0.0f, 0.0f, 0.0f};
    bool known = e->snap_known;
    for (int i = 0; i < 3; i++) {
        d[i] = e->at[i] - e->was[i];
        known = known && d[i] <= CAM_JUMP && d[i] >= -CAM_JUMP;
    }
    if (bones) {
        for (int i = 0; i < 3; i++) {
            root[i] = e->pose_now[i * 4 + 3] - e->pose_last[i * 4 + 3];
            known = known && root[i] <= CAM_JUMP && root[i] >= -CAM_JUMP;
        }
    }
    if (!known) {
        f = 0.0f;
    }
    e->bones = sk;
    for (int i = 0; i < 3; i++) {
        e->step[i] = d[i] * f;
    }
    Translation(c, n, NODE_WORLD, e->world);
    AddStep(c, n + NODE_WORLD, e->step, 1.0f);
    CarryOn(c, n + NODE_SCALED, e->scaled_last, e->scaled_now, 12, f);
    if (bones) {
        CarryBones(c, m, e->pose_last.data(), e->pose_now.data(), bones, root, f);
    }
    if (skin) {
        CarryBones(c, skin, e->pose_last.data() + bones * 12, e->pose_now.data() + bones * 12, bones, root, f);
    }
    moved[moveds++] = static_cast<u16>(e - seen.data());
}

void ModelsBack(Ctx* c) {
    for (int k = 0; k < moveds; k++) {
        Seen* e = &seen[moved[k]];
        for (int i = 0; i < 3; i++) {
            WF(c, e->node + NODE_WORLD + i * 0x10, e->world[i]);
        }
        WriteFloats(c, e->node + NODE_SCALED, e->scaled_now, 12);
        if (!e->bones) {
            continue;
        }
        const int bones = e->snap_bones;
        WriteFloats(c, R32(c, e->bones + SKEL_BONES), e->pose_now.data(), bones * 12);
        if (e->snap_skin) {
            WriteFloats(c, R32(c, e->bones + SKEL_SKIN), e->pose_now.data() + bones * 12, bones * 12);
        }
    }
    moveds = 0;
}

void MeshNode(Ctx* c) { // c_mesh_node(n): FUN_0048df04 is about to draw a mesh of n
    const u32 n = c->r[0];
    Return(c);
    const u32 vt = R32(c, n);
    if (vt != NODE_MODEL && vt != NODE_SKELETAL) {
        return;
    }
    Seen* e = SeenTake(n);
    if (!e) {
        return;
    }
    if (e->node != n) {
        e->node = n;
        e->tick = 0;
        e->drawn = 0;
        e->snap_tick = 0;
    }
    if (e->drawn == draws) {
        return; // its other meshes, the other eye
    }
    e->drawn = draws;
    if (between) {
        if (e->tick == tick && carry != 0.0f && hfps_skip != 2) {
            ModelAhead(c, e);
        }
        return;
    }
    if (tick - e->tick > 1) {
        Translation(c, n, NODE_WORLD, e->at); // new here, or back after a rest
    }
    for (int i = 0; i < 3; i++) {
        e->was[i] = e->at[i];
    }
    Translation(c, n, NODE_WORLD, e->at);
    e->tick = tick;
    if (carry != 0.0f && hfps_skip != 2) {
        ModelAhead(c, e); // interpolating: the logic's frame shows the last tick
    }
}

// ---- layouts ----
struct LogicLyt {
    u32 renderer, lyt;
    int screen;
};
std::array<LogicLyt, LOGIC_LAYOUTS> logic_lyt;
int logic_lyts, in_logic;

struct Pane {
    u32 pane;
    int tick, drawn; // the tick it was last noted in (logic), the frame it was last looked at
    float was[PANE_VALUES], at[PANE_VALUES];
    float before[PANE_VALUES]; // the tick before `was` (when known): a steady move's step, to tell a loop's reset
    bool before_known;
    bool tick_known; // `was` was really the tick before `at`
};
std::vector<Pane> panes(PANES);
std::vector<u16> moved_pane(PANES);
int moved_panes;

Pane* PaneTake(u32 pane) {
    const u32 first = (pane * 0x9E3779B1u) >> PANE_HASH;
    u32 i = first;
    for (int k = 0; k < 16; k++, i = (i + 1) & (PANES - 1)) {
        if (panes[i].pane == pane) {
            return &panes[i];
        }
    }
    i = first;
    for (int k = 0; k < 16; k++, i = (i + 1) & (PANES - 1)) {
        if (tick - panes[i].tick > 1) {
            return &panes[i];
        }
    }
    return nullptr;
}

void PaneGet(Ctx* c, u32 pane, float* v) {
    for (int i = 0; i < 12; i++) {
        v[i] = RF(c, pane + PANE_MATRIX + i * 4);
    }
    v[12] = RF(c, pane + PANE_SIZE);
    v[13] = RF(c, pane + PANE_SIZE + 4);
    v[14] = static_cast<float>(R8(c, pane + PANE_ALPHA));
}

void PaneSet(Ctx* c, u32 pane, const float* v) {
    for (int i = 0; i < 12; i++) {
        WF(c, pane + PANE_MATRIX + i * 4, v[i]);
    }
    WF(c, pane + PANE_SIZE, v[12]);
    WF(c, pane + PANE_SIZE + 4, v[13]);
    W8(c, pane + PANE_ALPHA, static_cast<u8>(std::clamp(v[14], 0.0f, 255.0f) + 0.5f));
}

bool PaneBack(Ctx* c, Pane* e, float f) { // the pane set f of a tick back from this tick, if it moved
    for (int i = 0; i < 14; i++) {
        const float d = e->at[i] - e->was[i];
        const float limit = i < 12 && (i & 3) != 3 ? PANE_TURN : PANE_JUMP;
        if (d > limit || d < -limit) {
            return false;
        }
        // a looping animation jumping back to its start (the title's scrolling background: 32 pixels against its
        // steady step): a move against the last one and much bigger is a cut, not something to slide through
        const float last = e->was[i] - e->before[i];
        if (e->before_known && last != 0.0f && (d > 0.0f) != (last > 0.0f) && std::abs(d) > 2.0f * std::abs(last)) {
            return false;
        }
    }
    float v[PANE_VALUES];
    bool moves = false;
    for (int i = 0; i < PANE_VALUES; i++) {
        const float d = (e->was[i] - e->at[i]) * f;
        moves = moves || d != 0.0f;
        v[i] = e->at[i] + d;
    }
    if (moves) {
        PaneSet(c, e->pane, v);
    }
    return moves;
}

// A layout records its command list when it changed. On the logic's frame its visible panes are noted (this tick and
// the last) and every frame shows them ui_back of a tick back; the layout is then marked changed, so the next frame
// records again, until a frame shows this tick as it is.
void RecBefore(Ctx* c) { // c_rec_before(lyt): FUN_005692b4 is about to record lyt, if it changed
    const u32 lyt = c->r[0];
    Return(c);
    moved_panes = 0;
    const u32 layout = lyt + LYT_LAYOUT;
    if (!R8(c, lyt + LYT_CHANGED) || (R32(c, layout) != GAME_LAYOUT && R32(c, layout) != NW_LAYOUT)) {
        return;
    }
    u32 stack[PANES_DEEP];
    int top = 0;
    const u32 root = R32(c, layout + 0x10);
    if (root && (R8(c, root + PANE_SHOWN) & 1)) {
        stack[top++] = root;
    }
    while (top) {
        const u32 pane = stack[--top];
        Pane* e = PaneTake(pane);
        if (e && e->drawn != draws) {
            if (e->pane != pane) {
                e->pane = pane;
                e->tick = 0;
            }
            e->drawn = draws;
            if (!between) {
                const bool known = e->tick == tick - 1;
                float v[PANE_VALUES];
                PaneGet(c, pane, v);
                e->before_known = known && e->tick_known;
                for (int i = 0; i < PANE_VALUES; i++) {
                    e->before[i] = e->was[i];
                    e->was[i] = known ? e->at[i] : v[i];
                    e->at[i] = v[i];
                }
                e->tick_known = known;
                e->tick = tick;
            }
            if (e->tick == tick && ui_back > 0.0f && moved_panes < PANES && PaneBack(c, e, ui_back)) {
                moved_pane[moved_panes++] = static_cast<u16>(e - panes.data());
            }
        }
        for (u32 p = R32(c, pane + PANE_CHILDREN); p != pane + PANE_CHILDREN && top < PANES_DEEP; p = R32(c, p)) {
            if (R8(c, p + PANE_SHOWN - 4) & 1) {
                stack[top++] = p - 4;
            }
        }
    }
}

void RecAfter(Ctx* c) { // c_rec_after(lyt): ... and has: put it back, record again on the next frame
    const u32 lyt = c->r[0];
    Return(c);
    for (int k = 0; k < moved_panes; k++) {
        PaneSet(c, panes[moved_pane[k]].pane, panes[moved_pane[k]].at);
    }
    if (moved_panes) {
        W8(c, lyt + LYT_CHANGED, 1);
    }
    moved_panes = 0;
}

void LytAdded(Ctx* c) { // c_lyt_added(renderer, lyt, screen): FUN_00569e6c is about to register a layout
    const u32 renderer = c->r[0], lyt = c->r[1];
    const int screen = static_cast<int>(c->r[2]);
    Return(c);
    if (!in_logic || logic_lyts >= LOGIC_LAYOUTS) {
        return;
    }
    logic_lyt[logic_lyts++] = {renderer, lyt, screen};
}

bool LytListed(Ctx* c, u32 renderer, u32 lyt, int screen) {
    for (u32 p = R32(c, renderer + (screen ? LIST_BOTTOM : LIST_TOP) + 4); p; p = R32(c, p + 8)) {
        if (p == lyt) {
            return true;
        }
    }
    return false;
}

void LayoutsAgain(Ctx* c) {
    for (int i = 0; i < logic_lyts; i++) {
        const LogicLyt& l = logic_lyt[i];
        if (!LytListed(c, l.renderer, l.lyt, l.screen)) {
            Call(c, FN_LYT_ADD, {l.renderer, l.lyt, static_cast<u32>(l.screen)});
        }
    }
}

// ---- held-up objects ----
std::array<u32, LOGIC_SHOWS> logic_show;
int logic_shows;

void ShowStep(Ctx* c) { // c_show_step(show): FUN_001f707c is about to run
    const u32 show = c->r[0];
    Return(c);
    if (between) {
        W8(c, show + SHOW_ASKED, R8(c, show + SHOW_HAD));
    } else if (in_logic && logic_shows < LOGIC_SHOWS) {
        logic_show[logic_shows++] = show;
    }
}

// ---- the frame ----
void FrameExec(Ctx* c) { // c_frame_exec(fw): blx of vt+0x6c at 0x54d038
    const u32 fw = c->r[0];
    const bool on = R32(c, sym_on) != 0;
    const bool stock = !on && Native3ds(); // the game's own way: a frame every second refresh, all with logic
    W32(c, fw + FRAMEWORK_INTERVAL, stock ? REFRESHES_A_TICK : 1);
    ModelsBack(c); // in case the housekeeping had no time for it
    draws++;
    MusicTick(c);
    SoundTick(c);
    Port::FrameTick(c);
    between = 0;
    const float ahead = static_cast<float>(static_cast<s32>(R32(c, sym_ahead))) / 50.0f; // 50 (%): 1
    frame_step = static_cast<float>(AcnlVideo::RefreshTicks()) / static_cast<float>(TICK_CYCLES);
    if (!stock) {
        const u32 now = Call(c, FN_VSYNCS, {VSYNC_BOTH});
        const u64 refresh = AcnlVideo::RefreshTicks();
        // where this refresh is in the game's ticks (emulated time; the count goes on from the game's start, so it
        // wraps only after two years at 60 Hz): the tick, and the phase, how far through it the frame is shown. The
        // phase is the time since the tick's boundary, also on the logic's own frame, which comes at the first
        // refresh after it: at refresh rates that do not divide the tick (75, 144 Hz) that is where it falls.
        const u64 at = static_cast<u64>(now) * refresh;
        const u64 now_tick = at / TICK_CYCLES;
        between = now_tick == tick_logic && draws > 1;
        if (!between) {
            tick_logic = now_tick;
        }
        phase = static_cast<float>(at % TICK_CYCLES) / static_cast<float>(TICK_CYCLES);
    }
    // Smooth: between the last tick and this one, so the step can't take them past either (debug "model step" at most
    // 100%, 50 by default being the true place). Predicted: carried on past this one, the full range to experiment.
    const float smooth_ahead = std::clamp(ahead, 0.0f, 1.0f);
    carry = on ? (interpolate ? (phase - 1.0f) * smooth_ahead : phase * ahead) : 0.0f;
    ui_back = on ? std::clamp(1.0f - phase - (interpolate ? 0.0f : frame_step), 0.0f, 1.0f) * smooth_ahead : 0.0f;
    if (hfps_skip == 3) {
        ui_back = 0.0f;
    }
    if (draws > 600 && draws <= 612) { // a sample of the pacing, for checks: the phase steps evenly
        LOG_INFO(Core_ARM11, "native hfps: frame {} {} phase {:.3f}", draws, between ? "between" : "logic  ", phase);
    }
    if (draws == 1200) {
        LOG_INFO(Core_ARM11, "native hfps: camera carried on {} frames, left alone {} (aimed elsewhere)", cv.carried,
                 cv.aimed);
    }
    if (draws == 600) {
        LOG_INFO(Core_ARM11, "native hfps: 600 frames, {} with logic, refresh {:.2f} Hz ({})", tick - 1,
                 static_cast<double>(Os::CLOCK_HZ) / AcnlVideo::RefreshTicks(), on ? "on" : "off");
    }
    if (between) {
        CamAhead(c);
        LayoutsAgain(c);
        for (int i = 0; i < logic_shows; i++) {
            Call(c, FN_SHOW_STEP, {logic_show[i]}); // it ran with the logic: it won't by itself
        }
        Return(c);
        return;
    }
    tick++;
    logic_lyts = 0;
    logic_shows = 0;
    in_logic = 1;
    Call(c, R32(c, R32(c, fw) + VT_EXEC), {fw});
    in_logic = 0;
    CamAhead(c); // interpolating: the view of the last tick (nothing when carry is 0)
    Return(c);
}

void FrameSys(Ctx* c) { // c_frame_sys(): bl at 0x24eaac
    static const bool nose_test = std::getenv("VINS_NOSE_TEST") != nullptr; // (debug, every frame: port_items.cpp)
    if (nose_test) { // (port code reads the game's memory through Port::cur: set it, as its hooks do)
        Ctx* const before = Port::cur;
        Port::cur = c;
        Port::NoseTestFrame();
        Port::cur = before;
    }
    ModelsBack(c);
    if (!between) {
        Call(c, FN_INPUT_STEP);
    }
    Return(c);
}

} // namespace

namespace Port {
int HfpsSkip() {
    return hfps_skip;
}
void SetHfpsSkip(int v) {
    hfps_skip = v & 3;
}
} // namespace Port

void ResetHfps() {
    between = 0;
    phase = frame_step = carry = ui_back = 0.0f;
    tick_logic = ~u64{0};
    tick = 1;
    draws = 0;
    cv = {};
    for (Seen& e : seen) {
        e.node = 0;
        e.tick = e.drawn = e.snap_tick = 0;
    }
    moveds = 0;
    for (Pane& e : panes) {
        e.pane = 0;
        e.tick = e.drawn = 0;
        e.before_known = e.tick_known = false;
    }
    moved_panes = 0;
    logic_lyts = logic_shows = in_logic = 0;
}

void SetInterpolate(bool on) {
    interpolate = on;
}

bool InstallHfps() {
    static const char* const names[] = {"c_frame_exec", "c_frame_sys",  "c_mesh_node",   "c_lyt_added",  "c_show_step",
                                        "c_rec_before", "c_rec_after",  "hfps_cam_note", "hfps_cam_none"};
    static const Fn fns[] = {FrameExec, FrameSys, MeshNode, LytAdded, ShowStep, RecBefore, RecAfter, CamNote, CamNone};
    sym_on = Symbol("hfps_on");
    sym_ahead = Symbol("hfps_ahead");
    if (!sym_on || !sym_ahead) {
        return false;
    }
    // all or none: the mod's own code keeps its state, so a mix would not work
    for (const char* n : names) {
        if (!Has(n)) {
            return false;
        }
    }
    for (int i = 0; i < 9; i++) {
        Hook(names[i], fns[i]);
    }
    return true;
}

} // namespace Native
