// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The mod's blob/kiss.c, ported (port.h).

   Villager interactions: friendship and the "Kiss" interaction (the game has no kiss; this one is put together from
   its own reactions, turning, a heart particle and the Love jingle), holding a villager in place, "Ask to hang out",
   "Go for a walk" (with the beach ramps and sitting down together), the Interact button in the talk's choice bubble,
   the kiss lean, and villagers who come over to chat. Research: the mod's work/findings/villager_kiss.md,
   villager_hold_anim.md, villager_resume_ai.md, talk_button.md, interaction_rules.md.

   In the port: ov_brain, the function the game's override slot calls while a villager is held, is handed to the game
   as the C code's own address (CB), which this file replaces. */

#include <cmath>
#include <cstring>
#include "common/logging/log.h"
#include "core/arm/recomp/native/port_game.h"
#include "core/arm/recomp/native/port_pet.h" /* (the pet's planner and pose makers) */
#include "core/arm/recomp/native/port_pet_data.h" /* (PetData: the pet's sizes, tools/build_pet_anim.py) */

namespace Native::Port {

namespace {

BLOB_VAR(int, debug_on);
#define debug_on (v_debug_on.get())
int mode_active_kiss(int m) {
    return FN(0x3170f8, int, int, int)(m, 0);
}

#define talk_partner FN(0x52c878, P<u8>)                                   /* NPC being talked to, during a talk */
#define rec_of FN(0x309eb8 | 1, P<u8>, P<void>, P<void>)                   /* villager's record of a player (Thumb) */
#define friend_add FN(0x112f9c | 1, void, P<void>, int, P<void>, int)      /* clamps 0..255 (Thumb) */
#define pl_emotion FN(0x6739b8, int, P<u8>, int, int, int, int, int, P<s16>, int, int)
#define react_ok FN(0x5c3e84, int)
#define npc_emotion FN(0x6eb990, int, P<void>, int, int, float)
#define npc_turn FN(0x6e9be8, int, P<void>, int, P<s16>, P<s16>, int, float)
#define yaw_to FN(0x7521a4, s16, P<void>, P<void>)
#define BEST_FRIENDS 200 /* the game's top friendship level */

enum { EMO_HAPPY = 1, EMO_LOVE = 4, EMO_BASHFUL = 0x1A };
#define rand_n FN(0x2ff6f4, int, int) /* 0 <= x < n */

float F(P<u8> a) {
    return *P<float>(a);
}
void SetF(P<u8> a, float v) {
    *P<float>(a) = v;
}

/* Friendship 0..255 of the selected player with a villager slot, or -1 if they never met. */
int friendship(P<u8> villager) {
    P<u8> r = rec_of(villager, P<u8>(U32(0xAAF14C).get()) + 0x55A6);
    return r ? ((r[0xB9] >> 1) | ((r[0xBA] & 1) << 7)) : -1;
}
/* The resident villager the player is talking to (and its save slot), or 0. */
P<u8> partner_vil(P<u8>* npc_out) {
    P<u8> npc = talk_partner();
    if (!npc) {
        return 0;
    }
    u16 prof = *P<u16>(npc + 0xC);
    if (prof != 0x191 && prof != 0x192 && prof != 0x194) {
        return 0;
    }
    P<u8> v = *P<P<u8>>(npc + 0x1028), base = P<u8>(U32(0x95BF74).get()) + 0x292A4;
    if (v < base || static_cast<u32>(v - base) % 0x2518 || static_cast<u32>(v - base) / 0x2518 >= 10) {
        return 0;
    }
    if (npc_out) {
        *npc_out = npc;
    }
    return v;
}
P<u8> partner_villager(P<P<u8>> npc_out) {
    P<u8> npc;
    P<u8> v = partner_vil(&npc);
    if (v && npc_out) {
        *npc_out = npc;
    }
    return v;
}
int friendship_of(P<u8> v) { /* wear.c */
    return friendship(v);
}
int love_partner(P<u8> vil); /* (the relationships, far below) */
int kiss_allowed_for(P<u8> v) {
    return v && (debug_on || friendship(v) >= BEST_FRIENDS || love_partner(v));
}

/* ---- holding the villager in place, and its lean ----------------
   Villager actions go through its controller (npc+0x78) with priorities; the town AI asks at priority 0. While
   held, a looping "play animation" action of its own idle at priority 2 keeps it standing; every one of our requests
   uses priority 2 too. */
#define HOLD_PRIO 2
#define npc_anim FN(0x6ea834, int, P<void>, int, int, int, int, float, float) /* ctrl, prio, id, mode, restart; start, blend */
#define npc_idle FN(0x6e9c2c, int, P<void>, int, float)
void NPC_PLAY(P<u8> m, int id, int loop, int fl, float st, float sp, float bl) {
    FN(U32(U32(m)), void, P<void>, int, int, int, u32, int, float, float, float)(m, id, loop, fl, 0, 0, st, sp, bl);
}
PORT_VAR(P<u8>, h_npc);
#define h_npc (v_h_npc.get())
PORT_VAR(P<u8>, h_vil);
#define h_vil (v_h_vil.get())
PORT_VAR(int, h_on);
#define h_on (v_h_on.get())
PORT_VAR(int, h_wait);
#define h_wait (v_h_wait.get())
PORT_VAR(int, h_free); /* h_free: the villager's own talk has ended */
#define h_free (v_h_free.get())
PORT_VAR(int, k_npc_off); /* the kiss leaves the villager alone (a talk began) */
#define k_npc_off (v_k_npc_off.get())
enum { ST_OFF, ST_ASK, ST_UP, ST_DOWN, ST_SIT }; /* sitting down together on a walk (far below) */
#define SIT_ANIM 0xae                            /* chair_sitdown_wait1 */
PORT_VAR(int, st_state);
#define st_state (v_st_state.get())
void tb_reset();
void hold_release();
void hold_handoff();
int h_alive() {
    return h_npc && *P<P<u8>>(h_npc + 0x1028) == h_vil;
}
/* Letting go without killing the villager's AI: while held, the NPC execute runs our function from the game's own
   override slot npc+0x964 instead of the AI (as the stock net-hit reaction FUN_00579c9c does); at the end it calls
   the AI's own "set state 0" (back to wandering) and returns 1, the execute then clears the slot. Before a talk we
   open ourselves the slot is just dropped. Never action 0x1b (FUN_00304224): it hides the villager. */
#define OUT_VT 0x982b8           /* AcNpcOut vtable, offset in ModuleOutdoor */
#define OUT_BRAIN 0x612a8        /* its vt+0x144 (the AI) */
#define OUT_SET_STATE 0x4121c    /* AI set state (ai, state), ARM */
#define OV_DELEGATE_VT 0x905f04u /* npc+0x980: DelegateR<AcNpc,bool>, set by the ctor */
u32 out_base(P<u8> npc) { /* 0 unless a town villager of that class */
    u32 vt = *P<u32>(npc), base = vt - OUT_VT;
    if (*P<u16>(npc + 0xc) != 0x192 || U32(vt + 0x144) != base + OUT_BRAIN) {
        return 0;
    }
    return base;
}
PORT_VAR(P<u8>, ov_npc);
#define ov_npc (v_ov_npc.get())
PORT_VAR(int, ov_end);
#define ov_end (v_ov_end.get())
int ov_ours(P<u8> npc) {
    return npc && *P<P<u8>>(npc + 0x964) == npc + 0x980 && *P<u32>(npc + 0x988) == CB("ov_brain").a;
}
void ai_wander(P<u8> npc) { /* the AI's own way back to wandering */
    u32 b = out_base(npc);
    if (b) {
        FN(b + OUT_SET_STATE, void, P<u8>, u32)(npc + 0x1334, 0);
    } else {
        npc_idle(npc + 0x78, 0, 6.0f);
    }
}
int ov_brain(P<u8> npc) { /* from the NPC execute, instead of the AI (r0 = npc) */
    if (npc != ov_npc) {
        return 1; /* stale: give the AI back */
    }
    if (!ov_end) {
        return 0; /* held: the AI stays frozen */
    }
    ai_wander(npc);
    ov_npc = 0;
    ov_end = 0;
    return 1; /* done: the game clears npc+0x964 */
}
void ov_install(P<u8> npc) {
    if (ov_ours(npc)) {
        ov_npc = npc;
        ov_end = 0;
        return;
    }
    if (*P<u32>(npc + 0x964) || *P<u32>(npc + 0x980) != OV_DELEGATE_VT || !out_base(npc)) {
        return; /* a stock reaction runs */
    }
    *P<P<u8>>(npc + 0x984) = npc;
    *P<u32>(npc + 0x988) = CB("ov_brain").a;
    *P<u32>(npc + 0x98c) = 0; /* adj 0: plain function */
    *P<P<u8>>(npc + 0x964) = npc + 0x980;
    ov_npc = npc;
    ov_end = 0;
}
void ov_drop(P<u8> npc) {
    if (ov_ours(npc)) {
        *P<u32>(npc + 0x964) = 0;
    }
    if (ov_npc == npc) {
        ov_npc = 0;
        ov_end = 0;
    }
}
/* Fallback when the slot was not ours: a prio-0 idle once ours is done. */
PORT_VAR(P<u8>, r_npc);
#define r_npc (v_r_npc.get())
PORT_VAR(P<u8>, r_vil);
#define r_vil (v_r_vil.get())
PORT_VAR(int, r_t);
#define r_t (v_r_t.get())
void release_tick() {
    if (!r_npc) {
        return;
    }
    P<u8> c = r_npc + 0x78;
    if (*P<P<u8>>(r_npc + 0x1028) != r_vil || ++r_t > 180) {
        r_npc = 0;
        return;
    }
    if (c[0x474] < 0x1d || !c[0x4dc]) {
        return; /* our idle not taken or not done yet */
    }
    npc_idle(c, 0, 6.0f);
    r_npc = 0;
}
void hold_arm(P<u8> npc, P<u8> vil) {
    if (h_on && h_npc != npc) {
        hold_release(); /* never two held: the first would idle forever */
    }
    if (r_npc == npc) {
        r_npc = 0; /* held again before the release finished */
    }
    if (ov_npc && ov_npc != npc) {
        ov_drop(ov_npc);
    }
    h_npc = npc;
    h_vil = vil;
    h_on = 1;
    h_wait = 0;
    h_free = 0;
    k_npc_off = 0;
    ov_install(npc);
}
void hold_tick() {
    if (!h_on) {
        return;
    }
    if (!h_alive()) {
        h_on = 0;
        return;
    }
    /* The current interaction mode (*(0x9516a0+0xc), FUN_0052be40) and its target actor handle (+0x14). */
    P<u8> m = P<u8>(U32(0x9516a0 + 0xc).get());
    int mode_on_npc = m && *P<u32>(m + 0x14) == *P<u32>(h_npc + 0x54);
    if (!h_free) {
        if (((h_npc[0xb07] & 0x60) || mode_on_npc) && ++h_wait < 600) {
            return; /* still in its talk */
        }
        h_free = 1;
    } else if (mode_on_npc || (h_npc[0xb07] & 0x60)) {
        /* A new talk with this villager (the player pressed A): let go at once, and keep the kiss's own requests
           off the villager. */
        k_npc_off = 1;
        hold_handoff(); /* the talk owns it now */
        return;
    }
    P<u8> c = h_npc + 0x78;
    int ours_pending = c[0x474] < 0x1d && c[0x475] >= HOLD_PRIO;
    int ours_running = c[0x4dd] >= HOLD_PRIO && !c[0x4dc];
    if (!ours_pending && !ours_running) { /* stand: its own idle, looping (sitting: that pose) */
        npc_anim(c, HOLD_PRIO, st_state == ST_SIT ? SIT_ANIM : static_cast<int>(*P<u16>(h_npc + 0x830)), 0, 0, 0.0f,
                 6.0f);
    }
}
int walk_with(P<u8> npc); /* (below) this villager is the walk's companion */
void hold_release() { /* the interaction is over: back to its own life */
    if (h_on && h_alive() && walk_with(h_npc)) {
        /* the walk's companion goes on following: sending its AI back to wandering (below) ended the walk for
           every way out of the Interact menu but the talks (found 2026-11-25) */
        hold_handoff();
        return;
    }
    if (h_on && h_alive()) {
        npc_idle(h_npc + 0x78, HOLD_PRIO, 6.0f); /* ends our prio-2 action */
        if (ov_ours(h_npc) && ov_npc == h_npc) {
            ov_end = 1; /* next execute: AI to wandering, slot cleared */
        } else {
            r_npc = h_npc;
            r_vil = h_vil;
            r_t = 0;
        }
    }
    h_on = 0;
}
void hold_handoff() { /* a talk takes the villager over: just let go */
    if (h_on && h_alive()) {
        npc_idle(h_npc + 0x78, HOLD_PRIO, 6.0f);
        ov_drop(h_npc);
        r_npc = h_npc;
        r_vil = h_vil;
        r_t = 0;
    }
    h_on = 0;
}
PORT_VAR(int, pt_phase); /* the pet (far below): 3 the player turns / walks up, 4 the pat */
#define pt_phase (v_pt_phase.get())
PORT_VAR(P<u8>, pt_pl);
#define pt_pl (v_pt_pl.get())
PORT_VAR(int, pt_ghost); /* nothing pushes the petting player */
#define pt_ghost (v_pt_ghost.get())
/* Nothing pushes the player while it stands closer to the villager than their collision allows (the pat, the kiss):
   main.c hook_move takes the no-collision copy of its move meanwhile. */
int kiss_ghost(P<void> actor) {
    return actor && actor.a == pt_pl.a && pt_ghost;
}
int kiss_active() { /* (the pat or the kiss: the tab bar stays shut meanwhile, main.c c_tab_pressed) */
    return pt_phase != 0;
}
float k_sqrt(float v) { /* (vsqrt.f32: IEEE, as std::sqrt) */
    return std::sqrt(v);
}

/* "Talk to this NPC" (FUN_00578054, the A button's talk; hooked at its entry): refused for the villager while it is
   held (the Interact menu, the pat, the kiss, a walk). */
BLOB_FN(int, orig_npc_talk, P<void>); /* start.S */
BLOB_FN(int, orig_talk_req, P<void>); /* start.S */
PORT_VAR(int, kz_frames);
#define kz_frames (v_kz_frames.get())
PORT_VAR_INIT(int, pl_talk_frame, -10000); /* frame of the player's last talk request */
#define pl_talk_frame (v_pl_talk_frame.get())
PORT_VAR(int, wk_on); /* the walk (below) */
#define wk_on (v_wk_on.get())
PORT_VAR(P<u8>, wk_npc);
#define wk_npc (v_wk_npc.get())
int walk_with(P<u8> npc) {
    return wk_on && wk_npc && npc == wk_npc;
}
/* The player's own talk request (FUN_0052c1a0: talk mode 1; hooked at its entry): none while a villager is held. */
int c_talk_req(P<void> actor) {
    if (h_on) {
        return 0;
    }
    pl_talk_frame = kz_frames;
    return orig_talk_req(actor);
}
BLOB_FN(int, orig_check_req, P<void>); /* start.S */
/* "Check / talk to this" (FUN_0052c4d8, mode 2; hooked at its entry): ModuleOutdoor uses it for the walker's own
   talks with the player. Refused for the walker when the module asks; the player's A goes through c_npc_talk. */
BLOB_FN(int, stones_busy); /* stones.c */
int ours(P<const u8> npc) {
    return npc && h_on && npc.a == h_npc.a;
}
int c_check_req(P<u8> actor) {
    if (ours(actor) || stones_busy()) {
        return 0; /* (0x578054 tail-calls it; five other callers don't) */
    }
    return orig_check_req(actor);
}
int from_module(u32 ret) { /* CRO code (after the 1.5 MB blob) */
    return ret >= 0xc79000 && ret < 0x10000000;
}
int c_npc_talk(P<u8> npc) { /* -> 1 when the talk was queued (its callers check) */
    const u32 ra = cur->r[14]; /* (the C code's __builtin_return_address(0)) */
    if (ours(npc)) {
        return 0;
    }
    if (!from_module(ra)) {
        pl_talk_frame = kz_frames; /* the player's, not ModuleOutdoor's */
    }
    return orig_npc_talk(npc);
}

PORT_VAR(int, lean_state);
#define lean_state (v_lean_state.get())
BLOB_FN(void, wear_reset); /* wear.c */
void approach_reset();
void pet_reset();
void love_reset();
void love_tick(P<u8> pl);
void kiss_reset() {
    wear_reset();
    approach_reset();
    pet_reset();
    love_reset();
    if (ov_npc && h_alive() && h_npc == ov_npc) {
        ov_drop(ov_npc);
    }
    r_npc = 0; /* (its actor is gone with the room) */
    ov_npc = 0;
    ov_end = 0;
    k_npc_off = 0;
    h_on = 0;
    h_npc = 0;
    h_vil = 0;
    lean_state = 0;
    st_state = 0;
    tb_reset();
}
void pet_steps(P<u8> pl);
PORT_VAR(P<u8>, kt_last_pl);
#define kt_last_pl (v_kt_last_pl.get())
PORT_VAR_INIT(int, kt_last_room, -1);
#define kt_last_room (v_kt_last_room.get())
void kiss_tick(P<u8> pl) {
    int room = FN(0x2f74c8, int)();
    if (pl != kt_last_pl || room != kt_last_room) {
        if (kt_last_pl) {
            kiss_reset();
        }
        kt_last_pl = pl;
        kt_last_room = room;
    }
    kz_frames++;
    hold_tick();
    release_tick();
    pet_steps(pl); /* (the pat and the kiss) */
    love_tick(pl); /* (the relationships) */
}

/* ---- the Interact button in the choice bubble while talking to a villager -------------------------------
   Layout/selWin/slct_win.arc carries a hidden "Interact" button (tools/build_layout.py). It is shown at the first
   choice of a talk with a resident villager. A tap answers that choice with its cancel option, so the villager ends
   the talk; then our interactions window opens. */
P<u8> talk_obj() {
    return *P<P<u8>>(U32(0x95deac) + 0x14);
}
#define mode_cur FN(0x52be40, int) /* 0xe = no talk */
#define pane_find FN(0x56878c, P<u8>, P<void>, P<const char>)
#define touch_clear FN(0x1b732c, void, P<void>)
#define TOUCH 0xad56e0u
enum { TB_IDLE, TB_WAIT_END };
PORT_VAR(int, tb_state);
#define tb_state (v_tb_state.get())
PORT_VAR(int, tb_timer);
#define tb_timer (v_tb_timer.get())
PORT_VAR(int, tb_first);
#define tb_first (v_tb_first.get())
PORT_VAR(int, tb_closed);
#define tb_closed (v_tb_closed.get())
PORT_VAR(P<u8>, tb_talk);
#define tb_talk (v_tb_talk.get())
PORT_VAR(P<u8>, tb_npc);
#define tb_npc (v_tb_npc.get())
PORT_VAR(P<u8>, tb_vil);
#define tb_vil (v_tb_vil.get())
BLOB_VAR(u32, interact_npc); /* the villager of the open interactions window (main.c) */
#define interact_npc (v_interact_npc.get())
BLOB_VAR(u32, interact_vil);
#define interact_vil (v_interact_vil.get())
BLOB_VAR(int, interact_kiss); /* kiss offered */
#define interact_kiss (v_interact_kiss.get())
/* Set from the tap until the talk has ended: the flow runner's "replace flow" (0x60028c, start.S replace_stub) is
   dropped (NNPC_Approach's end handler would queue the goodbye). */
BLOB_VAR(int, flow_block);
#define flow_block (v_flow_block.get())
BLOB_VAR(int, win_color); /* main.c show(); read by aichat.c c_win_color */
#define win_color (v_win_color.get())
/* The bottom-screen choice bubble has no colour animation, so while our windows are up its materials get the colours
   the top window has for win_color (frames 3 and 4 of msg_win_win_color.bclan); otherwise the stock colours.
   nw::lyt: Picture (vtable 0x901c70) material at +0x13c; Window (0x901be8) frame materials: array at +0x160 of
   {u8 flip; Material *} (8 bytes), count u8 at +0x168. Material colours at +0x10: black RGBA, white RGBA. */
struct Tint {
    const char* pane;
    u8 c[3][8]; /* colours: stock, purple (3), green (4) */
};
const Tint tints[] = {
    {"P_pattern_00", {{5, 5, 0, 0, 25, 20, 0, 255}, {5, 0, 3, 0, 35, 0, 25, 255}, {0, 5, 0, 0, 0, 25, 5, 255}}},
    {"W_slct_00",
     {{255, 255, 230, 0, 255, 235, 106, 255}, {255, 215, 230, 0, 255, 127, 200, 255}, {195, 255, 180, 0, 50, 220, 85, 255}}},
    {"P_kuchi_00",
     {{255, 255, 225, 0, 255, 255, 225, 255}, {255, 215, 230, 0, 255, 215, 230, 255}, {195, 255, 180, 0, 195, 255, 180, 255}}},
    {"W_slct_sh_00",
     {{255, 200, 180, 0, 255, 200, 180, 255}, {235, 160, 200, 0, 235, 160, 200, 255}, {150, 210, 150, 0, 150, 210, 150, 255}}},
    {"P_kuchi_sh_00",
     {{255, 200, 180, 0, 255, 200, 180, 255}, {235, 160, 200, 0, 235, 160, 200, 255}, {150, 210, 150, 0, 150, 210, 150, 255}}},
};
const char* const underlines[6] = {"P_undrLine_00", "P_undrLine_01", "P_undrLine_02",
                                   "P_undrLine_03", "P_undrLine_04", "P_undrLine_05"};
const u8 underline_c[3][8] = {{0, 0, 0, 0, 255, 173, 33, 255}, {0, 0, 0, 0, 255, 127, 200, 255}, {0, 0, 0, 0, 50, 220, 85, 255}};
void mat_set(P<u8> mat, const u8* c) {
    if (mat) {
        WriteBytes((mat + 0x10).a, c, 8);
    }
}
void pane_tint(P<u8> C, const char* name, const u8* c) {
    P<u8> p = pane_find(C + 0x100, GS(name));
    if (!p) {
        return;
    }
    if (*P<u32>(p) == 0x901c70) {
        mat_set(*P<P<u8>>(p + 0x13c), c);
    } else if (*P<u32>(p) == 0x901be8) {
        P<u8> frames = *P<P<u8>>(p + 0x160);
        for (int i = 0; frames && i < p[0x168]; i++) {
            mat_set(*P<P<u8>>(frames + 8 * i + 4), c);
        }
    }
}
void bubble_tint() {
    P<u8> T = U32(0x95deac) ? talk_obj() : P<u8>();
    P<u8> C = T ? P<u8>(*P<P<u8>>(T + 0x34c)) : P<u8>();
    if (!C || *P<u32>(C) != 0x909228) {
        return;
    }
    int k = win_color == 3 ? 1 : win_color == 4 ? 2 : 0;
    for (const Tint& t : tints) {
        pane_tint(C, t.pane, t.c[k]);
    }
    for (int i = 0; i < 6; i++) {
        pane_tint(C, underlines[i], underline_c[k]);
    }
}
/* ---- "Ask to hang out": the game's own home-visit quests --------------------------------------------
   Each villager slot has a 0x50-byte runtime entry (array 0xa82c58, npc+0x102c points at it); byte +0x24 is its
   pending request (0x21 none). When a talk opens, NNPC_Approach's quest branch turns 0xe/0xf into NNPC_Q08_Req ("can
   I come over to your place?") and 0x10/0x11 into NNPC_Q09_Req ("come over to my place"), each behind the game's own
   checks. Then the game's time picker and visit take over. We set the request and open the talk as the A button
   does (FUN_00578054). */
PORT_VAR(P<u8>, hg_npc);
#define hg_npc (v_hg_npc.get())
PORT_VAR(P<u8>, hg_vil);
#define hg_vil (v_hg_vil.get())
PORT_VAR(P<u8>, hg_q);
#define hg_q (v_hg_q.get())
PORT_VAR(int, hg_state); /* state: 1 requested, 2 seen */
#define hg_state (v_hg_state.get())
PORT_VAR(int, hg_kind);
#define hg_kind (v_hg_kind.get())
PORT_VAR(int, hg_timer);
#define hg_timer (v_hg_timer.get())
PORT_VAR(int, hg_old);
#define hg_old (v_hg_old.get())
enum { HG_MINE, HG_THEIRS, HG_WALK, HG_COMPLIMENT, HG_GIVE_ASK, HG_GIVE_THANKS, HG_GIVE_NONE }; /* HG_GIVE_*: wear.c */
BLOB_FN(void, wear_begin, P<u8>, P<u8>); /* wear.c */
void walk_begin();
void walk_end(int message);
void sit_ask(P<u8> recept);
void sit_tick(P<u8> pl);
PORT_VAR(int, wk_stop); /* the player chose to end the walk (below) */
#define wk_stop (v_wk_stop.get())
int wk_is(P<u8> recept);
PORT_VAR(int, hg_flow); /* the next talk with hg_npc opens on the request */
#define hg_flow (v_hg_flow.get())
BLOB_FN(int, orig_npc_branch, P<void>, P<int>, P<void>); /* start.S */
BLOB_FN(void, orig_npc_talkflow, P<void>);
int hangout_hour_ok() {
    int h = static_cast<signed char>(FN(0x2fb378, P<u8>)()[7]);
    return h >= 6 && h < 18;
}
/* The game's own checks for offering these quests (as NNPC_Approach's quest branch does). They read only the talk
   handler's villager (+0xf0), so a stand-in handler is enough. */
/* "Go for a walk": the game's own check for "come over to my house now" (FUN_00760c70, through FUN_00761ab0 with 1)
   without its weather test (the user, 2026-11-16: FUN_00761ab0 refuses while FUN_00698ac0() says so, or while
   FUN_0058dd08() with FUN_0058e348() == 5: villagers never offer a visit in the rain). A walk is fine in the rain; the
   rest is as the game has it: not with others in the session, nothing on in town (FUN_0069fd54, FUN_00229c50), in town,
   the flag at 0x950145 clear, 6:00 to 17:59; then (760c70's own part) the player's house as the visit needs it, no other
   appointment of the player's, not the villager the player has one with, the villager's slot free (+0x250f). */
int walk_check(P<u8> npc) {
    if (FN(0x300904, int)()) {
        return 0;
    }
    if (*P<u32>(0x950148) && FN(0x69fd54, int)()) {
        return 0;
    }
    if (FN(0x229c50, int)() > 0 || !village() || *P<s8>(0x950145)) {
        return 0;
    }
    const int h = static_cast<signed char>(FN(0x2fb378, P<u8>)()[7]);
    if (h - 6 < 0 || h - 6 >= 12) {
        return 0;
    }
    P<u8> pl = *P<P<u8>>(0xAAEF18 + 0x234);
    const int who = FN(0x2ff8b0, int, int)(4);
    const u32 x = FN(0x30fbb4, u32, u32, int)(FN(0x2fb328, u32)() + 0x5d900, who);
    if (FN(0x7203d4, int, u32, int)(x, 0) < 3 && (!pl || !(pl[0x5715] & 0x10))) {
        return 0;
    }
    if (!pl || !npc) {
        return 0;
    }
    if (FN(0x309ef0, int, P<void>)(pl + 0x8dfa) && pl[0x8dfa + 9] != 3) {
        return 0; /* another appointment */
    }
    if (*P<u16>(npc + 0x9ac) == *P<u16>(pl + 0x8ec2)) {
        return 0;
    }
    P<u8> slot = *P<P<u8>>(npc + 0x1028);
    return slot && !slot[0x250f];
}
int hangout_check(P<u8> npc, int their_place) {
    Local<u8[0x100]> fake;
    *P<P<u8>>(fake.a + 0xf0) = npc;
    if (!their_place) {
        return FN(0x760c70, int, P<void>, int)(fake, 1);
    }
    if (!FN(0x761ab0, int, P<void>, int)(fake, 1)) {
        return 0;
    }
    P<u8> pl = *P<P<u8>>(0xAAEF18 + 0x234), vil = *P<P<u8>>(npc + 0x1028);
    if (!pl || !vil) {
        return 0;
    }
    if (FN(0x309ef0, int, P<void>)(pl + 0x8dfa) && pl[0x8dfa + 9] != 3) {
        return 0; /* another appointment */
    }
    if (*P<u16>(pl + 0x8ec4) == *P<u16>(npc + 0x9ac)) {
        return 0;
    }
    return vil[0x250f] == 0;
}
int hangout_set(P<u8> npc, P<u8> vil, int kind) { /* kind: HG_MINE, HG_THEIRS, HG_WALK */
    if (!npc || !vil || *P<P<u8>>(npc + 0x1028) != vil) {
        return 0;
    }
    P<u8> q = *P<P<u8>>(npc + 0x102c);
    if (!q) {
        return 0;
    }
    if (wk_on) {
        walk_end(0);
    }
    hg_q = q;
    hg_old = q[0x24];
    if (kind <= HG_WALK) {
        q[0x24] = kind == HG_THEIRS ? 0x11 : 0x0f; /* "right now" visits; the walk borrows the visit to the player's */
    }
    hg_npc = npc;
    hg_vil = vil;
    hg_kind = kind;
    hg_state = 0;
    return 1;
}
void hangout_talk() { /* once the player is free again */
    if (!hg_npc || *P<P<u8>>(hg_npc + 0x1028) != hg_vil) {
        return;
    }
    hg_state = 1;
    hg_timer = 0;
    hg_flow = 1;
    FN(0x578054, void, P<void>)(hg_npc);
}
void hangout_tick() { /* the Interact button stays off in that talk */
    if (!hg_state) {
        return;
    }
    P<u8> npc;
    partner_vil(&npc);
    if (npc == hg_npc) {
        hg_state = 2;
    } else if (hg_state == 2 && mode_cur() == 0xe) { /* the talk is over */
        hg_state = 0;
        if (hg_kind == HG_WALK) {
            walk_begin();
        }
        if (hg_kind == HG_COMPLIMENT && hg_vil) { /* a compliment: a little friendship */
            int f = friendship(hg_vil);
            if (f >= 0 && f < 255) {
                friend_add(hg_vil, 1, P<void>(), 0);
            }
        }
        /* the request flow's end handler cleared its pending request: give it back */
        if (hg_kind >= HG_COMPLIMENT && hg_q && hg_q[0x24] == 0x21 && hg_old != 0x21) {
            hg_q[0x24] = static_cast<u8>(hg_old);
        }
        if (hg_kind == HG_GIVE_ASK && hg_npc && *P<P<u8>>(hg_npc + 0x1028) == hg_vil) { /* "what is it?": hold it, */
            hold_arm(hg_npc, hg_vil);                                                   /* open the pockets */
            wear_begin(hg_npc, hg_vil);
        }
    } else if (hg_state == 1 && ++hg_timer > 300) { /* the talk never started: undo the request */
        if (hg_kind <= HG_WALK && hg_q && hg_q[0x24] == (hg_kind == HG_THEIRS ? 0x11 : 0x0f)) {
            hg_q[0x24] = static_cast<u8>(hg_old);
        }
        hg_state = 0;
        hg_flow = 0;
    }
}
int hg_forced(P<u8> recept) {
    return hg_state && hg_npc && *P<P<u8>>(recept + 0xf0) == hg_npc;
}
/* Villager talk handler slot +0x104 = FUN_00634e58 (hooked at its entry) picks the talk's flow ("NNPC_" + name,
   FUN_002371cc; normally "Talk_Seq"). For the hangout talk, start the request flow itself: no greeting. */
BLOB_FN(int, buy_branch, P<u8>, int, P<int>); /* buy.c */
BLOB_FN(int, buy_is, P<const u8>);
BLOB_FN(int, ai_talkflow, P<u8>); /* aichat.c: Hold R + A = chat */
BLOB_FN(int, ai_callback_flow, P<u8>); /* port_aichat.cpp: a plain talk opening with a line about the last chat */
BLOB_FN(int, ai_branch, P<u8>, int, P<int>);
int love_talkflow(P<u8> recept); /* (the relationships, far below) */
int love_branch(P<u8> recept, int prm, P<int> result);
PORT_VAR(P<u8>, tf_recept); /* the talk whose flow this function picked, and when */
#define tf_recept (v_tf_recept.get())
PORT_VAR(int, tf_frame);
#define tf_frame (v_tf_frame.get())
void c_npc_talkflow(P<u8> recept) {
    orig_npc_talkflow(recept);
    tf_recept = recept;
    tf_frame = kz_frames;

    if (love_talkflow(recept)) {
        return; /* the relationships' scene */
    }
    if (hg_flow && hg_forced(recept)) {
        hg_flow = 0;
        FN(0x2371cc, void, P<void>, P<const char>)(recept, GS(hg_kind == HG_THEIRS ? "Q09_Req" : "Q08_Req"));
    } else if (!hg_forced(recept)) {
        if (!ai_talkflow(recept) && !wk_is(recept)) {
            ai_callback_flow(recept);
        }
    }
}
/* Slot +0x120 = FUN_006331b8 (hooked at its entry) answers the flow's BRANCH nodes (tools/build_hangout.py's 0x60
   parameters). */
int c_npc_branch(P<u8> recept, P<int> result, P<void> info) {
    if (FN(0x7559ac, int, P<void>)(info) == 0x60) {
        int prm = FN(0x755a98, int, P<void>)(info);
        if (prm == 0x7f) { /* a hangout */
            *result = hg_forced(recept) && hg_kind <= HG_THEIRS;
            return 1;
        }
        if (prm == 0x7e) { /* a walk */
            *result = hg_forced(recept) && hg_kind == HG_WALK;
            return 1;
        }
        if (prm == 0x77) { /* a compliment */
            *result = hg_forced(recept) && hg_kind == HG_COMPLIMENT;
            return 1;
        }
        if (prm == 0x76) { /* give top: what is it, thanks, none */
            *result = hg_forced(recept) && hg_kind == HG_GIVE_ASK;
            return 1;
        }
        if (prm == 0x75) {
            *result = hg_forced(recept) && hg_kind == HG_GIVE_THANKS;
            return 1;
        }
        if (prm == 0x74) {
            *result = hg_forced(recept) && hg_kind == HG_GIVE_NONE;
            return 1;
        }
        if (prm == 0x7d) { /* (unused) */
            *result = 0;
            return 1;
        }
        if (prm == 0x7a) { /* WalkingA */
            *result = wk_is(recept) && kz_frames - pl_talk_frame < 180;
            return 1;
        }
        if (prm == 0x7c) { /* WalkingA: "call it a day" -> WalkingB's cancel */
            if (wk_is(recept)) {
                wk_stop = 1;
                FN(0x60028c, void, P<void>, P<const char>, int)(P<u8>(*P<P<u8>>(recept + 0x84)), GS("NNPC_Q08_WalkingB"), 0);
            }
            *result = 0;
            return 1;
        }
        if (prm == 0x79) { /* WalkingB: our walk */
            *result = wk_is(recept);
            return 1;
        }
        if (prm == 0x78) { /* ... stopping */
            *result = wk_stop;
            return 1;
        }
        if (prm == 0x6f) { /* WalkingA: sit down */
            sit_ask(recept);
            *result = 0;
            return 1;
        }
        if (love_branch(recept, prm, result)) {
            return 1; /* 0x65-0x67: the relationships */
        }
        if (ai_branch(recept, prm, result)) {
            return 1; /* 0x68-0x6e: chat; 0x64: a plain talk's callback line */
        }
        if (buy_branch(recept, prm, result)) {
            return 1; /* 0x70-0x73: buy.c */
        }
    }
    return orig_npc_branch(recept, result, info);
}

/* ---- "Go for a walk": the villager follows the player around town --------------------------------------
   The game's own following, borrowed from the "right now" visit to the player. While following, the villager's
   runtime entry (*(npc+0x102c)) byte +0x1e is non-zero. The talks while following are the game's NNPC_Q08_WalkingA /
   WalkingB, edited by tools/build_hangout.py (branches 0x7a, 0x7c, 0x79, 0x78). */
PORT_VAR(P<u8>, wk_vil);
#define wk_vil (v_wk_vil.get())
PORT_VAR(P<u8>, wk_q);
#define wk_q (v_wk_q.get())
PORT_VAR(int, wk_room);
#define wk_room (v_wk_room.get())
PORT_VAR(int, wk_seen);
#define wk_seen (v_wk_seen.get())
PORT_VAR(int, wk_wait);
#define wk_wait (v_wk_wait.get())
void walk_begin() { /* after the walk talk: watch the follow */
    if (!hg_npc || *P<P<u8>>(hg_npc + 0x1028) != hg_vil) {
        return;
    }
    wk_npc = hg_npc;
    wk_vil = hg_vil;
    wk_q = *P<P<u8>>(hg_npc + 0x102c);
    wk_room = FN(0x2f74c8, int)();
    wk_on = 1;
    wk_seen = 0;
    wk_wait = 0;
    wk_stop = 0;
}
int wk_alive() {
    return wk_npc && *P<P<u8>>(wk_npc + 0x1028) == wk_vil;
}
PORT_VAR(int, wk_ramps); /* the beach ramps are open for our walker */
#define wk_ramps (v_wk_ramps.get())
/* The beach ramps for a follower: the follow only walks where FUN_006a7e4c / FUN_006a748c find a way, and those refuse
   a tile in one of the two ramp rectangles town +0xf0f4 / +0xf104, or of a ground type whose flag byte (0x95dd1a +
   type) lacks bit 0 (the ramps are types 0x48 / 0x49). Open: both rectangles emptied, bit 0 given to the two ramp
   types, the walls' masks 0. Closed: as the game has them. in_town: the town object is still there. */
#define GROUND_FLAGS 0x95dd1au
PORT_VAR(u32[2], wk_rect);
#define wk_rect (v_wk_rect.get())
void ramps(int open, int in_town) {
    P<u8> town = in_town ? P<u8>(*P<P<u8>>(0x950148)) : P<u8>();
    U8(GROUND_FLAGS + 0x48) = static_cast<u8>(open);
    U8(GROUND_FLAGS + 0x49) = static_cast<u8>(open);
    for (int k = 0; town && k < 2; k++) {
        *P<u32>(town + 0xf02c + k * 0x4c + 0xc) = open ? 0u : 2u | (*P<u32>(town + 0xf130) != 0);
        P<u32> r = P<u32>(town + 0xf0f4 + k * 0x10);
        if (open) {
            if (r[0] != 0x7fffffffu) {
                wk_rect[k] = r[0];
            }
            r[0] = 0x7fffffffu;
        } else if (r[0] == 0x7fffffffu) {
            r[0] = wk_rect[k];
        }
    }
}
void walk_end_at(int message) {
    if (!wk_on) {
        return;
    }
    wk_on = 0;
    wk_stop = 0;
    if (wk_ramps) {
        wk_ramps = 0;
        ramps(0, FN(0x2f74c8, int)() == wk_room);
    }
    if (wk_q && (wk_q[0x24] == 0x21 || wk_q[0x24] == 0x0f) && hg_q == wk_q) {
        wk_q[0x24] = static_cast<u8>(hg_old); /* its own request */
    }
    if (wk_vil && message) { /* the villager's goodbye says it all: no window */
        int f = friendship(wk_vil);
        if (f >= 0 && f < 255) {
            friend_add(wk_vil, 1, P<void>(), 0);
        }
    }
}
void walk_end(int message) {
    walk_end_at(message);
}
void walk_tick() {
    if (!wk_on) {
        return;
    }
    if (!wk_alive()) {
        walk_end_at(0);
        return;
    }
    if (FN(0x2f74c8, int)() != wk_room) { /* indoors: the visit, or lost */
        walk_end_at(0);
        return;
    }
    /* The beach is part of the walk (the user's request, 2026-11-11): a visit's follow switches on walls across the
       beach ramps (town +0xf02c, +0xf078); ours: all of them off for as long as our walker is the follower. */
    P<u8> town = *P<P<u8>>(0x950148);
    if (town && *P<P<u8>>(town + 0xf130) == wk_npc) {
        ramps(1, 1);
        wk_ramps = 1;
    }
    if (wk_q && wk_q[0x1e]) {
        wk_seen = 1;
        wk_wait = 0;
        return;
    }
    if (wk_stop) { /* stopped: once the talk is over */
        if (!U32(0x9516a0 + 0xc)) {
            walk_end_at(1);
        }
        return;
    }
    if (wk_seen || ++wk_wait > 600) {
        walk_end_at(0); /* the game ended the follow, or it never began */
    }
}
int wk_is(P<u8> recept) {
    return wk_on && recept && *P<P<u8>>(recept + 0xf0) == wk_npc;
}

/* The talk's flow name ("NNPC_" + suffix, FUN_002371cc; hooked at its entry). */
BLOB_FN(void, orig_flowname, P<void>, P<const char>); /* start.S */
void c_flowname(P<u8> recept, P<const char> suffix) {
    orig_flowname(recept, suffix);
}
/* The villager's own talk requests (FUN_0052c8c4 / 0052ca50 / 0052cacc / 0052cbe0; hooked at their entries): refused
   for the walker, so the visit's complaints never come and it follows anywhere in town. */
BLOB_FN(int, orig_npc_req1, P<void>);
BLOB_FN(int, orig_npc_req2, P<void>);
BLOB_FN(int, orig_npc_req3, P<void>);
BLOB_FN(int, orig_npc_req4, P<void>);
int npc_req_refused(P<u8> npc) {
    return (wk_on && npc == wk_npc) || ours(npc);
}
int c_npc_req1(P<u8> npc) {
    return npc_req_refused(npc) ? 0 : orig_npc_req1(npc);
}
int c_npc_req2(P<u8> npc) {
    return npc_req_refused(npc) ? 0 : orig_npc_req2(npc);
}
int c_npc_req3(P<u8> npc) {
    return npc_req_refused(npc) ? 0 : orig_npc_req3(npc);
}
int c_npc_req4(P<u8> npc) {
    return npc_req_refused(npc) ? 0 : orig_npc_req4(npc);
}

/* Every villager talk starts its flow at FUN_006001f0(runner, 0) (bl at 0x23bb1c, hooked); the runner's +0x1c is the
   talk handler + 0x7c. The chat (Hold R + A) for the villagers whose flow pick never reaches FUN_00634e58 (a villager
   visiting the player's house, one on Main Street) is picked here. */
void c_talk_start(P<u8> R, int arg) {
    P<u8> io = *P<P<u8>>(R + 0x1c), npc; /* the talk handler + 0x7c */
    P<u8> recept = io ? io - 0x7c : P<u8>();
    int picked = recept && recept == tf_recept && tf_frame == kz_frames; /* c_npc_talkflow saw it already */
    tf_recept = 0;
    if (recept && !picked && partner_vil(&npc) && npc == *P<P<u8>>(recept + 0xf0) && !hg_forced(recept) &&
        !buy_is(npc)) { /* R is held for the sale too (buy.c) */
        ai_talkflow(recept);
    }
    FN(0x6001f0, void, P<void>, int)(R, arg);
}

void tb_reset() {
    tb_state = TB_IDLE;
    flow_block = 0;
    tb_talk = 0;
    tb_npc = 0;
    tb_vil = 0;
    interact_npc = 0;
    interact_vil = 0;
}
PORT_VAR(int, was_choice);
#define was_choice (v_was_choice.get())
int talk_button_tick(P<u8> pl) {
    P<u8> T = U32(0x95deac) ? talk_obj() : P<u8>();
    P<u8> C = T ? P<u8>(*P<P<u8>>(T + 0x34c)) : P<u8>();
    int choice = T && C && T[4] == 5 && *P<u32>(C) == 0x909228;
    P<u8> npc;
    P<u8> vil = partner_vil(&npc);
    if (npc != tb_talk) { /* a new conversation */
        tb_talk = npc;
        tb_first = 1;
    }
    if (was_choice && !choice) {
        tb_first = 0; /* only the first choice of a talk */
    }
    was_choice = choice;
    /* The choice window is one long-lived object whose layout stays drawn after a choice, so the button is hidden
       every frame it is not wanted, not only during a choice. */
    P<u8> btn = (C && *P<u32>(C) == 0x909228) ? pane_find(C + 0x100, GS("N_vins_btn")) : P<u8>();
    hangout_tick();
    walk_tick();
    sit_tick(pl);
    int want = btn && choice && vil && tb_first && tb_state == TB_IDLE && !hg_state && !h_on && !pt_phase;
    if (btn) {
        if (want) {
            btn[0xb7] |= 1;
        } else {
            btn[0xb7] &= static_cast<u8>(~1);
        }
    }
    switch (tb_state) {
    case TB_IDLE:
        if (want) {
            s16 x = *P<s16>(TOUCH + 0xa), y = *P<s16>(TOUCH + 0xc);
            if (U8(TOUCH) && U8(TOUCH + 1) && x >= 4 && x < 105 && y >= 204 && y < 237) { /* the pill, bottom-left */
                tb_npc = npc;
                tb_vil = vil;
                hold_arm(npc, vil); /* keep it standing until we are done */
                s32 idx = *P<s32>(C + 0xc0);
                if (idx < 0) {
                    idx = *P<s32>(C + 8) - 1;
                }
                *P<s32>(C + 0x1270) = idx; /* close the choice (cancel option) ... */
                /* ... with no reply: unset the talk handler's two one-shot "answer picked" callbacks (vt+0xa8 =
                   0x639350 for villagers), +0x1fc and +0x2b8 (the empty callback is {0, 0}). */
                P<u8> rc = *P<P<u8>>(T + 0x364);
                if (rc && U32(*P<u32>(rc) + 0xa8) == 0x639350) {
                    *P<u32>(rc + 0x1fc) = 0;
                    *P<u32>(rc + 0x200) = 0;
                    *P<u32>(rc + 0x2b8) = 0;
                    *P<u32>(rc + 0x2bc) = 0;
                }
                P<u8> R = *P<P<u8>>(U32(0x95deac) + 0x18); /* ... and end the villager's flows before */
                if (R) {
                    FN(0x6002b8, void, P<void>)(R); /* their cancel branch runs: no goodbye line */
                }
                flow_block = 1; /* nor a follow-up flow (start.S) */
                touch_clear(P<void>(TOUCH));
                btn[0xb7] &= static_cast<u8>(~1);
                tb_state = TB_WAIT_END;
                tb_timer = 0;
                tb_closed = 0;
            }
        }
        break;
    case TB_WAIT_END:
        if (mode_cur() != 0xe) {
            tb_closed = 0;
        } else if (++tb_closed > 30) {
            flow_block = 0;
        }
        if (mode_cur() == 0xe && pl[0x1a9] == 6 && FN(0x723ad4, int, P<void>)(pl + 0x68)) {
            tb_state = TB_IDLE;
            flow_block = 0;
            interact_npc = tb_npc.a;
            interact_vil = tb_vil.a;
            interact_kiss = kiss_allowed_for(tb_vil);
            return 1;
        }
        if (++tb_timer > 1800) {
            tb_state = TB_IDLE;
            flow_block = 0;
            hold_release();
        }
        break;
    }
    return 0;
}

/* ---- the first kiss's lean (nothing starts it since the kiss is made at run time, far below; its two names stay) ---
   The player plays the custom animation KISS_ANIM (romfs Vins/Anim, made with the Blender add-on) once through.
   Without it: the girl villagers' "approach" (0x1ab npc_aprG2), played on the player and frozen part-way. */
#define KISS_ANIM "cnpc_kiss"
BLOB_FN(int, canim_find, P<const char>); /* anim.c */
BLOB_FN(float, canim_frames, int);
BLOB_FN(void, canim_start, P<u8>, int, int);
BLOB_FN(u32, canim_aim, int);
BLOB_FN(void, canim_unaim, u32);
PORT_VAR(int, lean_custom);
#define lean_custom (v_lean_custom.get())
PORT_VAR(int, lean_ticks);
#define lean_ticks (v_lean_ticks.get())
PORT_VAR(float, lean_prev);
#define lean_prev (v_lean_prev.get())
#define model_anim FN(0x1ce548, void, P<void>, int, int, int, int, float, float, float, float, float)
#define model_frame FN(0x70acac, float, P<void>, int)
#define LEAN_ANIM 0x1ab
PORT_VAR(int, lean_hold);
#define lean_hold (v_lean_hold.get())
PORT_VAR(int, lean_at);
#define lean_at (v_lean_at.get())
#define face_of FN(0x271d60, P<u8>, P<void>)
#define face_eye FN(0x31d7f4, void, P<void>, int, int, int, float, float)
/* Start the lean on the player; it freezes at frame `cut` and holds for `hold` frames, then back to idle. */
void lean_start(P<u8> pl, int cut, int hold) {
    lean_custom = canim_find(GS(KISS_ANIM));
    if (lean_custom >= 0) {
        canim_start(pl + 0x1b4, lean_custom, 0); /* once through, no freeze */
    } else {
        model_anim(pl + 0x1b4, LEAN_ANIM, 0, 0xF, 0, 0.0f, 1.0f, 6.0f, 6.0f, 6.0f);
    }
    P<u8> f = face_of(pl + 0x1b4);
    if (f) {
        face_eye(f, 0x196, 1, 1, 0.0f, 1.0f); /* eyes closed (the sleep reaction's eyes) */
    }
    lean_at = cut;
    lean_hold = hold;
    lean_state = lean_custom >= 0 ? 3 : 1;
    lean_ticks = 0;
    lean_prev = 0.0f;
}
/* The custom kiss is over: something else took the model, the last frame came, the frame went back, or twice its
   length has passed whatever happened. */
int custom_done(P<u8> m) {
    float f = model_frame(m, 0), n = canim_frames(lean_custom);
    int done = *P<u16>(m + 0x70) != 0xc || f >= n - 0.5f || f < lean_prev || ++lean_ticks > static_cast<int>(n) * 2 + 30;
    lean_prev = f;
    return done;
}
void eyes_open(P<u8> m) {
    P<u8> f = face_of(m);
    if (f) {
        face_eye(f, 0xc, 1, 1, 0.0f, 1.0f);
    }
}
void lean_tick(P<u8> pl) {
    P<u8> m = pl + 0x1b4;
    u32 id = *P<u16>(m + 0x70);
    if ((lean_state == 1 || lean_state == 2) && id != LEAN_ANIM) { /* walking, a tool, a menu took the model */
        eyes_open(m);
        lean_state = 0;
        return;
    }
    if (lean_state == 1) { /* playing: freeze once the cut frame is reached */
        if (model_frame(m, 0) >= static_cast<float>(lean_at)) {
            model_anim(m, LEAN_ANIM, 0, 0xF, 0, static_cast<float>(lean_at), 0.0f, 0.0f, 0.0f, 0.0f);
            lean_state = 2;
        }
    } else if ((lean_state == 2 && --lean_hold <= 0) || /* back to standing, smoothly: after the hold, or once */
               (lean_state == 3 && custom_done(m))) {   /* the custom kiss has played */
        if (lean_state == 2 || id == 0xc) {             /* (the custom kiss plays as 0xc: still ours) */
            model_anim(m, 0xc, 1, 0xF, 0, 0.0f, 1.0f, 8.0f, 8.0f, 8.0f);
        }
        eyes_open(m); /* eyes open again */
        lean_state = 0;
    }
}

/* ---- a villager comes over to chat (the user's request, 2026-11-09) ----------
   Every 10 s, while the player stands free in town, the native bridge hears which villagers could come over
   (ai_approach_pick) and now and then picks one. Its chat begins at once, so Claude writes the opening line while it
   walks (ai_approach_begin). The walk is the game's own (route walk FUN_006e9c84 / run FUN_006e9648) at the hold's
   priority, with the AI frozen through the override slot. Next to the player the hold is handed off, and once the
   player is free the villager's own talk opens (FUN_00578054). Its flow becomes the chat and the villager speaks
   first. Anything else: the hold is released and the chat that never was is ended. */
#define npc_walk FN(0x6e9c84, int, P<void>, int, P<float>, P<s16>, int, float) /* ctrl, prio, dest xyz, turn, 0; speed */
#define npc_run FN(0x6e9648, int, P<void>, int, P<float>, P<s16>, int, float)
#define ACTORS 0x9ab57cu /* the actor list (FUN_006e45d4): +4 first node; +8 next, +0x10 actor */
#define TILE 32.0f
/* ---- sitting down together on a walk (the user's request, 2026-11-11) ----------------------------------------
   "Let's sit for a bit" in the walk talk (NNPC_Q08_WalkingA, branch 0x6f). Once the talk is over both sit down where
   they stand; the villager is held meanwhile. The chair pose (0xae) holds the body a seat's height above the feet,
   so both actors are lowered by that seat while the pose plays, and raised again as they stand up: the player's stick
   gives the game no input (fpcam.c c_stick -> sit_stick) and the move call (main.c hook_move -> sit_hold) keeps the
   lowered spot; the villager's flag byte +0xb06 has bit 3 set and bit 2 clear meanwhile. Getting down and up: our
   own vins_sitdown / vins_situp (played as the wait, ID 0xc, with its table entry aimed at ours: anim.c). Seated, the
   stick turns the player on the spot and the villager mirrors it. A stands both up. */
#define SIT_DROP 14.5f
#define SIT_N 30
#define cam_yaw FN(0x57ba08, s16, P<const float>, P<const float>) /* atan2(dx, dz) */
#define stick_yaw FN(0x565cc0, int, float, float)
PORT_VAR(int, st_t);
#define st_t (v_st_t.get())
PORT_VAR(int, st_up);
#define st_up (v_st_up.get())
PORT_VAR(int, st_fix);
#define st_fix (v_st_fix.get())
PORT_VAR(s16, st_yaw); /* the player's facing; both facings at the start */
#define st_yaw (v_st_yaw.get())
PORT_VAR(s16, st_p0);
#define st_p0 (v_st_p0.get())
PORT_VAR(s16, st_v0);
#define st_v0 (v_st_v0.get())
PORT_VAR(float, st_sx);
#define st_sx (v_st_sx.get())
PORT_VAR(float, st_sy);
#define st_sy (v_st_sy.get())
PORT_VAR(P<u8>, st_pl);
#define st_pl (v_st_pl.get())
PORT_VAR(u8, st_nflags);
#define st_nflags (v_st_nflags.get())
PORT_VAR(float, st_drop);
#define st_drop (v_st_drop.get())
PORT_VAR(float[3], st_pp);
#define st_pp (v_st_pp.get())
PORT_VAR(float, st_ny);
#define st_ny (v_st_ny.get())
PORT_VAR(float[2], sit_zero); /* the stick the game gets while sitting */
void sit_ask(P<u8> recept) {
    if (wk_is(recept) && st_state == ST_OFF) {
        st_state = ST_ASK;
        st_t = 0;
    }
}
void sit_npc(float drop) { /* the villager's height; below 0: as it was */
    if (!wk_alive()) {
        return;
    }
    if (drop < 0.0f) {
        wk_npc[0xb06] = static_cast<u8>((wk_npc[0xb06] & ~0xc) | (st_nflags & 0xc));
        drop = 0.0f;
    } else {
        wk_npc[0xb06] = static_cast<u8>((wk_npc[0xb06] | 8) & ~4);
    }
    const float y = st_ny - drop;
    SetF(wk_npc + 0x24, y);
    SetF(wk_npc + 0x18, y);
}
void sit_end() { /* at once: both as they were */
    if (st_state >= ST_UP) {
        sit_npc(-1.0f);
        /* Our get-up plays as the wait (ID 0xc) and ends on its last frame; the villager's own idle is that ID too,
           so the game's wait goes back on the model by force. */
        P<u8> mv = wk_alive() ? P<u8>(*P<P<u8>>(wk_npc + 0x68)) : P<u8>();
        if (mv && *P<u16>(mv + 0x70) == 0xc) {
            NPC_PLAY(mv, 0xc, 1, 0xF, 0.0f, 1.0f, 4.0f);
        }
        if (h_on && h_npc == wk_npc) {
            hold_handoff();
        }
        st_drop = 0.0f;
        st_fix = 1; /* (sit_hold puts the player back up once) */
    }
    st_state = ST_OFF;
}
P<float> sit_stick(P<u8> pl, P<float> st) { /* -> the stick for the game (0: the real one) */
    if (pt_phase >= 3 && pt_phase <= 4 && pl == pt_pl) { /* petting: no walking off, tools or talks meanwhile */
        pl[0x91a] = 0;
        pl[0x91b] = 0;
        return GuestOf(&v_sit_zero.get()[0]);
    }
    if (st_state < ST_UP || pl != st_pl) {
        return 0;
    }
    st_sx = st ? static_cast<float>(st[0]) : 0.0f;
    st_sy = st ? static_cast<float>(st[1]) : 0.0f;
    if (st_state == ST_SIT && st_t > 8 && (pl[0x91a] & 0x40)) {
        st_up = 1; /* A: up again */
    }
    pl[0x91a] = 0; /* no walking, tools or talks meanwhile */
    pl[0x91b] = 0;
    return GuestOf(&v_sit_zero.get()[0]);
}
int sit_hold(P<u8> pl) { /* from the move call: -> 1 while we place the player */
    if (pl != st_pl || (st_state < ST_UP && !st_fix)) {
        return 0;
    }
    const float x = st_pp[0], y = st_pp[1] - st_drop, z = st_pp[2];
    SetF(pl + 0x14, x);
    SetF(pl + 0x20, x);
    SetF(pl + 0x18, y);
    SetF(pl + 0x24, y);
    SetF(pl + 0x1c, z);
    SetF(pl + 0x28, z);
    if (st_state < ST_UP) { /* ended at once: back up, then the game's own move */
        st_fix = 0;
        return 0;
    }
    *P<s16>(pl + 0x2e) = st_yaw;
    *P<s16>(pl + 0x34) = st_yaw;
    return 1;
}
void sit_play(P<u8> pl, const char* name, int stock, float blend) { /* on both: ours, or a stock one */
    int k = canim_find(GS(name));
    P<u8> c = wk_npc + 0x78, mv = *P<P<u8>>(wk_npc + 0x68);
    if (k < 0 || !mv) { /* (the file is not there: the plain blend) */
        model_anim(pl + 0x1b4, stock, 1, 0xF, 0, 0.0f, 1.0f, blend, blend, blend);
        npc_anim(c, HOLD_PRIO, stock, 0, 1, 0.0f, blend);
        return;
    }
    canim_start(pl + 0x1b4, k, 0);
    npc_anim(c, HOLD_PRIO, 0xc, 0, 0, 0.0f, 4.0f);
    u32 keep = canim_aim(k);
    NPC_PLAY(mv, 0xc, 0, 0xF, 0.0f, 1.0f, 4.0f);
    canim_unaim(keep);
}
s16 turn_to(s16 from, s16 to) { /* a step of a turn */
    int d = static_cast<s16>(to - from);
    if (d > 0x300) {
        d = 0x300;
    } else if (d < -0x300) {
        d = -0x300;
    }
    return static_cast<s16>(from + d);
}
void sit_tick(P<u8> pl) {
    if (st_state == ST_OFF) {
        return;
    }
    st_t++;
    if (!wk_on || !wk_alive()) {
        sit_end();
        return;
    }
    int idle = pl[PL_STATE] >= 6 && pl[PL_STATE] <= 0xb; /* standing, with or without something in hand */
    P<u8> m = pl + 0x1b4;
    if (st_state == ST_ASK) { /* the talk is over, both stand free */
        if (st_t > 300 || h_on || pt_phase) {
            st_state = ST_OFF;
            return;
        }
        if (!idle || !msg_idle(pl + PL_MSG) || mode_cur() != 0xe || (wk_npc[0xb07] & 0x60)) {
            return;
        }
        hold_arm(wk_npc, wk_vil);
        st_pl = pl;
        st_nflags = wk_npc[0xb06];
        st_ny = F(wk_npc + 0x18);
        for (int i = 0; i < 3; i++) {
            st_pp[i] = F(pl + 0x14 + 4 * i);
        }
        st_yaw = st_p0 = *P<s16>(pl + 0x2e);
        st_v0 = *P<s16>(wk_npc + 0x2e);
        st_drop = 0.0f;
        st_state = ST_DOWN;
        st_t = 0;
        st_up = 0;
        sit_play(pl, "vins_sitdown", SIT_ANIM, 10.0f);
        return;
    }
    if (!h_on || h_npc != wk_npc || pl != st_pl || !idle) { /* the villager or the player was taken */
        int id = *P<u16>(m + 0x70); /* still ours (the wait's ID while getting down / up)? */
        if (id == SIT_ANIM || id == 0xc) {
            model_anim(m, 0xc, 1, 0xF, 0, 0.0f, 1.0f, 4.0f, 4.0f, 4.0f);
        }
        sit_end();
        return;
    }
    float k = static_cast<float>(st_t) / SIT_N;
    k = k >= 1.0f ? 1.0f : k * k * (3.0f - 2.0f * k);
    /* The villager mirrors the player's turning, tick for tick, from the way it faced when it sat down. */
    const s16 vy = static_cast<s16>(st_v0 - static_cast<s16>(st_yaw - st_p0));
    *P<s16>(wk_npc + 0x3a) = vy;
    *P<s16>(wk_npc + 0x2e) = vy;
    if (st_state == ST_DOWN) {
        st_drop = SIT_DROP * k;
        if (st_t >= SIT_N) { /* down: the game's sitting pose, looping */
            model_anim(m, SIT_ANIM, 1, 0xF, 0, 0.0f, 1.0f, 2.0f, 2.0f, 2.0f);
            npc_anim(wk_npc + 0x78, HOLD_PRIO, SIT_ANIM, 0, 1, 0.0f, 2.0f);
            st_state = ST_SIT;
            st_t = 0;
        }
    } else if (st_state == ST_SIT) {
        if (st_sx * st_sx + st_sy * st_sy > 0.16f) { /* the stick: look somewhere else */
            P<u8> bs = *P<P<u8>>(0x94edd4), gc = bs ? P<u8>(*P<P<u8>>(bs + 0x1a4)) : P<u8>();
            s16 cam = gc ? cam_yaw(P<const float>(gc + 0x24), P<const float>(gc + 0x30)) : static_cast<s16>(0);
            st_yaw = turn_to(st_yaw, static_cast<s16>(stick_yaw(st_sx, -st_sy) + cam));
        }
        if (st_up || (st_t > 12 && *P<u16>(m + 0x70) != SIT_ANIM)) { /* A; or a menu / tool took the model */
            sit_play(pl, "vins_situp", 0xc, 8.0f);
            st_state = ST_UP;
            st_t = 0;
        }
    } else { /* ST_UP */
        st_drop = SIT_DROP * (1.0f - k);
        if (st_t >= SIT_N) {
            model_anim(m, 0xc, 1, 0xF, 0, 0.0f, 1.0f, 4.0f, 4.0f, 4.0f);
            sit_end();
            return;
        }
    }
    sit_npc(st_drop);
}

/* ---- "Kiss" (second version, the user's request of 2026-11-15) ------------------------------------------------------------------
   The first kiss played a fixed lean on the player and a stock "approach" on the villager and slid both over the
   ground until their middles were 20 apart: heads 10 in radius, with snouts on top, always ended inside each other.
   It now runs on the pat's steps below (pt_kind 1) and is planned for the villager in front (port_pet.cpp
   KissPlanFor; the idea is at the head of the mod's tools/build_kiss_anim.py): the villager's build and its "kiss
   point" (the front of its snout / beak / trunk) come from its species' tables (port_kiss_data.h GEO, FACE: pet_site); the two faces meet at that one point on a line tilted so the heights match, each head square
   to it, so the heads touch there and nowhere else. The player walks up to the villager first (the faces meet about
   23 apart, a talk leaves them 34 to 38 apart), both animations are made on the spot and play as the wait, the
   two shut their eyes through the kiss, and in the two giddy hops that end its animation the player is taken back
   to where it stood (this file moves the actor by the animation's frame: KissRetreat), so nobody is left standing
   inside the other. Then hearts or a blush for each (1 in 3: the blush), and friendship +2.

   ---- "Pet": a pat on the head (the user's request, 2026-11-14; third version 2026-11-15) -------------------------
   Picked in the Interact menu (port_interact.cpp), with the villager held. The villager turns to the player; its
   build (the joints base, chest, head, "feel": "feel" is the MIDDLE of the head, a ball about 10 in radius: the
   second version took it for the top and put the palm in the face) and its skull come from its species' tables
   (pet_site: port_kiss_data.h GEO, port_pet_data.h SKULL, by the model code of its villager ID). Heads are as high as the player's
   own and its arm is short, so the villager offers its head: it bows, as deep as brings the top of its head to the
   player's shoulder height (port_pet.cpp PetPlanFor), and the player, upright, lays a hand on it and ruffles it.

   The pat never moves the actor (the first version slid it across the ground: "super ugly and not organic"). When
   the head will be out of reach the player walks closer first, with the game's walk (nml_walk1) at its own stride's
   speed; when the bow would come too close (big villagers), the player's animation hops back and forward again
   after. Both animations are made on the spot (port_pet.cpp) and play as the wait (ID 0xc: anim.c), so both models
   get the stock wait back by force at the end. With something in the player's hand the left hand pats.

   From the first step to the end the player takes no input (sit_stick) and nothing pushes it (kiss_ghost); if it
   walked in closer than their collision allows, that stays so until they have come apart again (pt_soft). */
#define PET_N (PetData::N)
#define held_item FN(0x70e594, P<void>, P<void>) /* (the player's model) -> the item in its hand */
#define item_tool FN(0x3117bc, int, P<void>)     /* (an item) -> its tool kind, 0: none */
#define WALK_ANIM 0xd                            /* nml_walk1 */
PORT_VAR(P<u8>, pt_npc);
#define pt_npc (v_pt_npc.get())
PORT_VAR(P<u8>, pt_vil);
#define pt_vil (v_pt_vil.get())
PORT_VAR(int, pt_t);
#define pt_t (v_pt_t.get())
PORT_VAR(float, pt_h); /* the palm's spot: above the ground, ahead of the player, how far round the head */
#define pt_h (v_pt_h.get())
PORT_VAR(float, pt_z);
#define pt_z (v_pt_z.get())
PORT_VAR(float, pt_phi);
#define pt_phi (v_pt_phi.get())
PORT_VAR(float, pt_s); /* how deep the villager bows */
#define pt_s (v_pt_s.get())
PORT_VAR(float, pt_back); /* how far the player's animation hops back */
#define pt_back (v_pt_back.get())
PORT_VAR(int, pt_left); /* the left hand pats (the right one holds something) */
#define pt_left (v_pt_left.get())
PORT_VAR(int, pt_kind); /* 0 the pat, 1 the kiss, 2 the hug */
#define pt_kind (v_pt_kind.get())
enum { PT_PAT = 0, PT_KISS = 1, PT_HUG = 2, PT_CHEEK = 3 }; /* (the hug and the cheek kiss: steps in, see hug_measure) */
int pt_steps_kind() {
    return pt_kind == PT_HUG || pt_kind == PT_CHEEK;
}
PORT_VAR(int, pt_sp); /* the hug: the species' row in its tables; where the player goes; the way it faces there; the villager's */
#define pt_sp (v_pt_sp.get())
PORT_VAR(float[2], pt_to);
#define pt_to (v_pt_to.get())
PORT_VAR(s16, pt_face);
#define pt_face (v_pt_face.get())
PORT_VAR(s16, pt_vyaw);
#define pt_vyaw (v_pt_vyaw.get())
PORT_VAR(float, pt_step); /* the hug: how far the player's animation steps in (and back) from pt_to, along pt_fw */
#define pt_step (v_pt_step.get())
PORT_VAR(float[2], pt_fw);
#define pt_fw (v_pt_fw.get())
PORT_VAR(float, pt_gam); /* the kiss: its line's tilt; how far the player leans in, the villager; its head's tilt */
#define pt_gam (v_pt_gam.get())
PORT_VAR(float, pt_lp);
#define pt_lp (v_pt_lp.get())
PORT_VAR(float, pt_lv);
#define pt_lv (v_pt_lv.get())
PORT_VAR(float, pt_roll);
#define pt_roll (v_pt_roll.get())
PORT_VAR(float, pt_went); /* the kiss: how far the player walked in; where it stood when the kiss began (x, z) */
#define pt_went (v_pt_went.get())
PORT_VAR(float[2], pt_at);
#define pt_at (v_pt_at.get())
PORT_VAR(int, pt_eyes); /* the kiss: their eyes are shut */
#define pt_eyes (v_pt_eyes.get())
PORT_VAR(float, pt_walk); /* how far the player still walks first */
#define pt_walk (v_pt_walk.get())
PORT_VAR(float[2], pt_dir); /* the way to the head (x, z) */
#define pt_dir (v_pt_dir.get())
PORT_VAR(float, pt_d0); /* how far apart the two stood before */
#define pt_d0 (v_pt_d0.get())
PORT_VAR(s16, pt_yaw);
#define pt_yaw (v_pt_yaw.get())
PORT_VAR(float, pt_prev);
#define pt_prev (v_pt_prev.get())
PORT_VAR(int, pt_ticks);
#define pt_ticks (v_pt_ticks.get())
PORT_VAR(int, pt_soft); /* frames left of "nothing pushes them" after a pat the player walked in for */
#define pt_soft (v_pt_soft.get())
PORT_VAR_INIT(int, pt_col, -1); /* the villager's own collision bits 1 and 2, while off */
#define pt_col (v_pt_col.get())
int pt_alive() {
    return pt_npc && *P<P<u8>>(pt_npc + 0x1028) == pt_vil;
}
void pet_solid(int on) { /* the villager pushes nobody away while the player stands that close */
    if (!on) {
        if (pt_alive() && pt_col < 0) {
            pt_col = pt_npc[0xb06] & 6;
            pt_npc[0xb06] &= static_cast<u8>(~6);
        }
    } else if (pt_col >= 0) {
        if (pt_alive()) {
            pt_npc[0xb06] |= static_cast<u8>(pt_col);
        }
        pt_col = -1;
    }
}
void pet_models_back(P<u8> pl) { /* ours played as the wait (or the walk was on): the stock wait again, by force */
    P<u8> m = pl ? pl + 0x1b4 : P<u8>();
    if (m && (*P<u16>(m + 0x70) == 0xc || *P<u16>(m + 0x70) == WALK_ANIM)) {
        model_anim(m, 0xc, 1, 0xF, 0, 0.0f, 1.0f, 8.0f, 8.0f, 8.0f);
    }
    P<u8> mv = pt_alive() ? P<u8>(*P<P<u8>>(pt_npc + 0x68)) : P<u8>();
    if (mv && *P<u16>(mv + 0x70) == 0xc) {
        NPC_PLAY(mv, 0xc, 1, 0xF, 0.0f, 1.0f, 6.0f);
    }
}
/* A model's face (its eye and mouth tracks), or 0: every model class answers at vtable + 0x18 (the animation bind
   FUN_001abd24 asks there to start an animation's eyes and mouth; the player's is FUN_00271d60). */
P<u8> model_face(P<u8> m) {
    return FN(U32(U32(m) + 0x18), P<u8>, P<void>)(m);
}
void pet_eyes(P<u8> pl, int shut) { /* the kiss: both shut their eyes (the sleep reaction's eyes, looping: no blink) */
    if (pt_eyes == shut) {
        return;
    }
    pt_eyes = shut;
    P<u8> f = pl ? face_of(pl + 0x1b4) : P<u8>();
    if (f) {
        face_eye(f, shut ? 0x196 : 0xc, 1, 1, 0.0f, 1.0f);
    }
    P<u8> mv = pt_alive() ? P<u8>(*P<P<u8>>(pt_npc + 0x68)) : P<u8>();
    P<u8> fv = mv ? model_face(mv) : P<u8>();
    if (fv) {
        face_eye(fv, shut ? 0x196 : 0xc, 1, 1, 0.0f, 1.0f);
    }
}
void pet_place(P<u8> pl, float x, float z) { /* the player there (its previous and last safe spots too) */
    SetF(pl + 0x14, x);
    SetF(pl + 0x1c, z);
    SetF(pl + 0x20, x);
    SetF(pl + 0x28, z);
    SetF(pl + 0x1558, x);
    SetF(pl + 0x1560, z);
}
void pet_unghost() {
    pet_solid(1);
    pt_ghost = 0;
    pt_soft = 0;
    pt_pl = 0;
}
void pet_reset() {
    pt_phase = 0;
    pt_npc = 0;
    pt_vil = 0;
    pt_pl = 0;
    pt_ghost = 0;
    pt_soft = 0;
    pt_col = -1;
    pt_eyes = 0;
}
void pet_end(P<u8> pl, int release) { /* cut short: everyone as they were */
    if (pt_phase == 4 && pt_steps_kind() && pl == pt_pl) {
        pet_place(pl, pt_to[0], pt_to[1]); /* (out of the hold: where its steps began) */
    }
    if (pt_phase >= 3 && pt_phase <= 5 && pl == pt_pl) {
        pet_models_back(pl);
        pet_eyes(pl, 0);
    }
    pet_unghost();
    if (release && h_on && h_npc == pt_npc) {
        hold_release();
    }
    pt_phase = 0;
}
/* Start it for the villager remembered when the Interact button was tapped (held since). */
void pet_begin(P<u8> npc, P<u8> vil) {
    if (!npc || !vil || *P<P<u8>>(npc + 0x1028) != vil || pt_phase) {
        hold_release();
        return;
    }
    if (pt_soft) {
        pet_unghost(); /* (the last one's) */
    }
    pt_npc = npc;
    pt_vil = vil;
    pt_kind = 0;
    pt_phase = 1;
    pt_t = 0;
}
/* The kiss: the same steps (pt_kind 1). */
void kiss_begin(P<u8> npc, P<u8> vil) {
    const int busy = pt_phase;
    pet_begin(npc, vil);
    if (!busy && pt_phase == 1) {
        pt_kind = PT_KISS;
    }
}
/* The hug: the same steps (pt_kind 2). */
void hug_begin(P<u8> npc, P<u8> vil) {
    const int busy = pt_phase;
    pet_begin(npc, vil);
    if (!busy && pt_phase == 1) {
        pt_kind = PT_HUG;
    }
}
/* The cheek kiss (the relationships' phase 2): the same steps (pt_kind 3), its own species' tables. */
void cheek_begin(P<u8> npc, P<u8> vil) {
    const int busy = pt_phase;
    pet_begin(npc, vil);
    if (!busy && pt_phase == 1) {
        pt_kind = PT_CHEEK;
    }
}
struct PetSite { /* the villager in front of the player */
    float geo[13];    /* its joints (PetPlanFor), its skull */
    float rx, ry, rz; /* its feet */
    float fx, fz;     /* the way it faces: toward the player (it has just turned to it) */
    float d0;         /* how far apart the two stand */
    int known;        /* its species is one of the table's */
    char code[4];     /* its model's code ("der") */
};
/* The villager's build comes from its species (port_kiss_data.h GEO, by the model code of its villager ID), not from
   its model's joints: FUN_0070ab44's matrices are not in the world's space outdoors (the rolled-over world without
   its flag; with it, the user's log of 2026-11-15: upside down and a thousand units off). So nothing was "measured",
   the villager's ID was read at the wrong place besides (it is at +0x2c of the resident's record), and every villager
   was planned as a cat with an average face: real cats, whose faces are flat, were left with a gap. */
void pet_site(P<u8> pl, PetSite* s) {
    s->rx = F(pt_npc + 0x14);
    s->ry = F(pt_npc + 0x18);
    s->rz = F(pt_npc + 0x1c);
    s->fx = F(pl + 0x14) - s->rx;
    s->fz = F(pl + 0x1c) - s->rz;
    s->d0 = k_sqrt(s->fx * s->fx + s->fz * s->fz);
    pt_d0 = s->d0;
    if (s->d0 > 0.01f) {
        s->fx /= s->d0;
        s->fz /= s->d0;
    } else {
        s->fx = 0.0f;
        s->fz = 1.0f;
    }
    s->code[0] = s->code[1] = s->code[2] = s->code[3] = 0;
    P<u8> cp = *P<P<u8>>(0xa83aec + 4); /* the villagers' ConstPack: 0x22 bytes each by ID, +10 the model's code */
    const u32 id = *P<u16>(pt_vil + 0x2c); /* (the resident's record: its villager ID) */
    if (cp && id < 399) {
        for (int i = 0; i < 3; i++) {
            s->code[i] = static_cast<char>(static_cast<u8>(cp[id * 0x22 + 10 + i]));
        }
    }
    const float* geo = SpeciesGeo(s->code);
    s->known = geo != nullptr;
    std::memcpy(s->geo, geo ? geo : PetAnyGeo(), 12 * sizeof(float)); /* (a cat, for a code the table has not) */
    s->geo[12] = PetSkull(s->code);
    if (!s->known) {
        LOG_INFO(Core_ARM11, "native port: pet: villager ID {} has the model code \"{}\": not a species of the table", id, s->code);
    }
}
/* The spot kf in front of the villager's feet: the way to it from the player (pt_dir, pt_yaw). -> how far it is */
float pet_aim(P<u8> pl, const PetSite& s, float kf) {
    const float kx = s.rx + s.fx * kf, kz = s.rz + s.fz * kf;
    const float dx = kx - F(pl + 0x14), dz = kz - F(pl + 0x1c), z = k_sqrt(dx * dx + dz * dz);
    if (z > 0.01f) {
        pt_dir[0] = dx / z;
        pt_dir[1] = dz / z;
    } else {
        pt_dir[0] = -s.fx;
        pt_dir[1] = -s.fz;
    }
    Local<float[3]> from;
    Local<float[3]> to;
    from[0] = 0.0f;
    from[1] = 0.0f;
    from[2] = 0.0f;
    to[0] = pt_dir[0];
    to[1] = 0.0f;
    to[2] = pt_dir[1];
    pt_yaw = cam_yaw(P<const float>(from.a), P<const float>(to.a)); /* facing the spot */
    return z;
}
void pet_measure(P<u8> pl) { /* how deep the villager bows, where the palm goes, where the player has to stand */
    PetSite s;
    pet_site(pl, &s);
    PetPlan p = PetPlanFor(s.geo, s.d0);
    const float kf = s.d0 - p.Z; /* the palm's spot: this far in front of the villager's feet (p.H above them) */
    const float z = pet_aim(pl, s, kf);
    p = PetPlanFor(s.geo, z + kf); /* (the same bow) the walk or the hop for where the spot really is */
    pt_s = p.s;
    pt_phi = p.phi;
    pt_h = p.H + (s.ry - F(pl + 0x18));
    pt_z = z;
    pt_walk = p.walk;
    pt_back = p.back;
    pt_went = 0.0f;
    P<void> held = held_item(pl + 0x1b4);
    const int tool = held ? item_tool(held) : 0;
    pt_left = tool != 0;
    LOG_INFO(Core_ARM11,
             "native port: pet: {} ({}), hips {:.1f} high, skull {:.1f}: it bows {:.2f}; the palm {:.2f} round, {:.1f} high, "
             "{:.1f} ahead (they stood {:.1f} apart); the player walks {:.1f}, hops back {:.1f}; {} hand (tool kind {})",
             s.code, s.known ? "its species' build" : "unknown: a cat's build", s.geo[1], s.geo[12], p.s, p.phi,
             static_cast<float>(pt_h), z, s.d0, p.walk, p.back, tool ? "left" : "right", tool);
}
void kiss_measure(P<u8> pl) { /* how the two faces meet, where the player has to stand */
    PetSite s;
    pet_site(pl, &s);
    const float* face = KissFace(s.code);
    KissPlan p = KissPlanFor(s.geo, face, s.d0);
    float z = pet_aim(pl, s, p.zv); /* the kiss point: p.zv in front of the villager's feet, p.H above them */
    p = KissPlanFor(s.geo, face, z + p.zv); /* ... for where the villager really is */
    z = pet_aim(pl, s, p.zv);
    pt_gam = p.g;
    pt_lp = p.lp;
    pt_lv = p.lv;
    pt_roll = KissRoll(face);
    pt_h = p.H + (s.ry - F(pl + 0x18));
    pt_z = z;
    pt_walk = p.walk;
    pt_back = p.back;
    pt_went = 0.0f;
    LOG_INFO(Core_ARM11,
             "native port: kiss: {} ({}), hips {:.1f} high, face {:.1f} up {:.1f} ahead: the line tilts {:.2f}, the player "
             "leans {:.2f}, the villager {:.2f}; the faces meet {:.1f} high, {:.1f} ahead (they stood {:.1f} apart); the player "
             "walks {:.1f}, hops back {:.1f}",
             s.code, s.known ? "its species' build" : "unknown: a cat's build", s.geo[1], face[0], face[1], p.g, p.lp, p.lv,
             static_cast<float>(pt_h), z, s.d0, p.walk, p.back);
}
/* The hug: where the player has to go. The two hold each other a little to the side (port_pet.cpp, the mod's
   tools/build_hug_anim.py): with the villager facing g (toward the player: it has just turned to it), the player's
   place in the hold is HugAhead along g and HugSide to the villager's left (its model's +x: (g.z, -g.x)), facing back
   along -g; the villager then has the player's root on its left and the player the villager's on its own left. The
   player WALKS only to the spot HugStep short of that (straight back from it), where two standing heads are clear of
   each other; from there its animation steps in, and back again after (pet_steps moves the actor by HugProgress of
   the animation's frame, the animation's feet are planted against exactly that), so nothing slides and it ends where
   its steps began. The villager's way is held at g from here to the end (pet_steps), so it does not turn after the
   player while it walks over. */
void hug_measure(P<u8> pl) {
    PetSite s;
    pet_site(pl, &s);
    const int sp = HugSpecies(s.code);
    const int ck = pt_kind == PT_CHEEK; /* (the cheek kiss: its own table, the same placing) */
    const float D = ck ? CheekAhead(sp) : HugAhead(sp), L = ck ? CheekSide(sp) : HugSide(sp), A = ck ? CheekStep(sp) : HugStep(sp);
    const float tx = s.rx + s.fx * (D + A) + s.fz * L, tz = s.rz + s.fz * (D + A) - s.fx * L;
    const float dx = tx - F(pl + 0x14), dz = tz - F(pl + 0x1c), z = k_sqrt(dx * dx + dz * dz);
    if (z > 0.01f) {
        pt_dir[0] = dx / z;
        pt_dir[1] = dz / z;
    } else {
        pt_dir[0] = -s.fx;
        pt_dir[1] = -s.fz;
    }
    Local<float[3]> from;
    Local<float[3]> to;
    from[0] = 0.0f;
    from[1] = 0.0f;
    from[2] = 0.0f;
    to[1] = 0.0f;
    to[0] = -s.fx;
    to[2] = -s.fz;
    pt_face = cam_yaw(P<const float>(from.a), P<const float>(to.a)); /* the player in the hold: back along -g */
    to[0] = s.fx;
    to[2] = s.fz;
    pt_vyaw = cam_yaw(P<const float>(from.a), P<const float>(to.a)); /* the villager: along g */
    to[0] = pt_dir[0];
    to[2] = pt_dir[1];
    pt_yaw = z > 0.5f ? cam_yaw(P<const float>(from.a), P<const float>(to.a)) : static_cast<s16>(pt_face); /* walking over */
    pt_to[0] = tx;
    pt_to[1] = tz;
    pt_fw[0] = -s.fx;
    pt_fw[1] = -s.fz;
    pt_step = A;
    pt_sp = sp;
    pt_walk = z;
    pt_z = z;
    pt_back = 0.0f;
    pt_went = 0.0f;
    LOG_INFO(Core_ARM11,
             "native port: {}: {} ({}): the player stands {:.1f} ahead of the villager and {:.1f} to its left; "
             "it walks {:.1f} to where its steps begin, {:.1f} short of that (they stood {:.1f} apart)",
             ck ? "cheek kiss" : "hug", s.code, HugKnown(s.code) ? "its species' table" : "unknown: a cat's", D, L, z, A, s.d0);
}
void pet_steps(P<u8> pl) {
    if (!pt_phase) {
        if (pt_soft > 0) { /* after a pat the player walked in for: solid again once they are apart */
            float d = 0.0f;
            if (pt_alive() && pl == pt_pl) {
                const float dx = F(pl + 0x14) - F(pt_npc + 0x14), dz = F(pl + 0x1c) - F(pt_npc + 0x1c);
                d = k_sqrt(dx * dx + dz * dz);
            }
            if (--pt_soft == 0 || !pt_alive() || pl != pt_pl || d >= pt_d0 - 0.5f) {
                pet_unghost();
            }
        }
        return;
    }
    if (!pt_alive() || !h_on || h_npc != pt_npc || (pt_phase >= 3 && pl != pt_pl)) {
        pet_end(pl, pt_alive() && h_on && h_npc == pt_npc); /* the villager left, or a talk took it over */
        return;
    }
    if (pt_phase == 1) { /* once nothing else is going on: the villager turns to the player */
        if (mode_active_kiss(1) || mode_active_kiss(2) || !react_ok()) {
            if (++pt_t > 600) {
                pet_end(pl, 1);
            }
            return;
        }
        Local<s16> y;
        *y = yaw_to(pt_npc, pl);
        npc_turn(pt_npc + 0x78, HOLD_PRIO, y, P<s16>(0x9537c2), 0, 6.0f);
        pt_phase = 2;
        pt_t = 0;
        return;
    }
    if (pt_phase == 2) {
        if (++pt_t < 14) {
            return;
        }
        if (pt_steps_kind()) {
            hug_measure(pl);
        } else if (pt_kind == PT_KISS) {
            kiss_measure(pl);
        } else {
            pet_measure(pl);
        }
        pt_pl = pl;
        pt_ghost = 1;
        pet_solid(0);
        pt_soft = 0;
        if (pt_walk > 0.0f) {
            model_anim(pl + 0x1b4, WALK_ANIM, 1, 0xF, 0, 0.0f, 1.0f, 4.0f, 4.0f, 4.0f);
        }
        pt_phase = 3;
        pt_t = 0;
        pt_ticks = 0;
        return;
    }
    if (pt_phase == 6) { /* their reactions play; then the villager goes about its day again */
        if (++pt_t >= 70) {
            if (h_on && h_npc == pt_npc) {
                hold_release();
            }
            pt_phase = 0;
            if (pt_soft) {
                pt_soft = 600; /* walked in: nothing pushes them until they are apart (or 20 s) */
            } else {
                pet_unghost();
            }
        }
        return;
    }
    const int idle = pl[PL_STATE] >= 6 && pl[PL_STATE] <= 0xb;
    if (!idle) { /* a menu, a tool, a fall: the player is elsewhere */
        pet_end(pl, 1);
        return;
    }
    P<u8> m = pl + 0x1b4;
    if (pt_steps_kind()) { /* the villager keeps facing the way the hold was planned for */
        *P<s16>(pt_npc + 0x3a) = pt_vyaw;
        *P<s16>(pt_npc + 0x2e) = pt_vyaw;
    }
    if (pt_phase == 3) { /* the player turns to where the head will be, and walks closer if that is out of reach */
        const s16 yaw = turn_to(turn_to(*P<s16>(pl + 0x2e), pt_yaw), pt_yaw);
        *P<s16>(pl + 0x2e) = yaw;
        *P<s16>(pl + 0x34) = yaw;
        if (pt_walk > 0.0f) {
            if (*P<u16>(m + 0x70) != WALK_ANIM) { /* (the idle put its wait back) */
                model_anim(m, WALK_ANIM, 1, 0xF, 0, 0.0f, 1.0f, 2.0f, 2.0f, 2.0f);
            }
            const float step = pt_walk < PetData::WALK_SPEED ? static_cast<float>(pt_walk) : PetData::WALK_SPEED;
            pet_place(pl, F(pl + 0x14) + pt_dir[0] * step, F(pl + 0x1c) + pt_dir[1] * step);
            pt_walk = pt_walk - step;
            pt_z = pt_z - step;
            pt_went = pt_went + step;
            pt_soft = 1; /* (it came closer than it stood: see the end) */
            if (pt_walk <= 0.0f) {
                pt_walk = 0.0f;
                model_anim(m, 0xc, 1, 0xF, 0, 0.0f, 1.0f, 5.0f, 5.0f, 5.0f); /* arrived: standing */
                pt_t = 0;
                if (pt_steps_kind()) { /* on the spot exactly, then turned to face back along the villager's way */
                    pet_place(pl, pt_to[0], pt_to[1]);
                    pt_yaw = pt_face;
                }
            }
            return;
        }
        if ((yaw != pt_yaw || ++pt_t < 5) && ++pt_ticks < 150) {
            return;
        }
        const int k = pt_kind == PT_CHEEK  ? CheekMakePlayer(pt_sp)
                      : pt_kind == PT_HUG  ? HugMakePlayer(pt_sp)
                      : pt_kind == PT_KISS ? KissMakePlayer(pt_h, pt_z, pt_gam, pt_lp, pt_back)
                                           : PetMakePlayer(pt_h, pt_z, pt_phi, pt_back, pt_left);
        pt_at[0] = F(pl + 0x14);
        pt_at[1] = F(pl + 0x1c);
        if (k >= 0) {
            canim_start(m, k, 0);
            const int kv = pt_kind == PT_CHEEK  ? CheekMakeVillager(pt_sp)
                           : pt_kind == PT_HUG  ? HugMakeVillager(pt_sp)
                           : pt_kind == PT_KISS ? KissMakeVillager(pt_gam, pt_lv, pt_roll)
                                                : PetMakeVillager(pt_s);
            P<u8> mv = *P<P<u8>>(pt_npc + 0x68);
            if (kv >= 0 && mv) {
                npc_anim(pt_npc + 0x78, HOLD_PRIO, 0xc, 0, 0, 0.0f, 4.0f);
                const u32 keep = canim_aim(kv);
                NPC_PLAY(mv, 0xc, 0, 0xF, 0.0f, 1.0f, 4.0f);
                canim_unaim(keep);
            }
        }
        pt_phase = k >= 0 ? 4 : 5;
        pt_t = 0;
        pt_ticks = 0;
        pt_prev = 0.0f;
        return;
    }
    if (pt_phase == 4) { /* the pat / the kiss */
        *P<s16>(pl + 0x2e) = pt_yaw;
        *P<s16>(pl + 0x34) = pt_yaw;
        const int hug = pt_steps_kind(), ck = pt_kind == PT_CHEEK;
        const int n = ck ? CheekFrames() : hug ? HugFrames() : pt_kind ? KissFrames() : PET_N;
        const float f = model_frame(m, 0);
        const int ours_ = *P<u16>(m + 0x70) == 0xc; /* (ours plays as the wait) */
        const int ended = f >= static_cast<float>(n) - 0.5f || f < pt_prev;
        const int done = !ours_ || ended || ++pt_ticks > n * 2 + 30;
        pt_prev = f;
        if (pt_kind && ours_) {
            const int shut = ck ? CheekEyesShut() : hug ? HugEyesShut() : KissEyesShut();
            const int open = ck ? CheekEyesOpen() : hug ? HugEyesOpen() : KissEyesOpen();
            pet_eyes(pl, !ended && f >= static_cast<float>(shut) && f < static_cast<float>(open));
            if (hug) { /* the actor goes with its animation's steps in and back */
                const float in = ended ? 0.0f : pt_step * (ck ? CheekProgress(f) : HugProgress(f));
                pet_place(pl, pt_to[0] + pt_fw[0] * in, pt_to[1] + pt_fw[1] * in);
                pt_soft = 1; /* (it ends nearer than a talk leaves them: see the end) */
            } else if (pt_went > 0.0f) { /* back to where it stood, in the two hops that end the kiss */
                const float r = pt_went * (ended ? 1.0f : KissRetreat(f));
                pet_place(pl, pt_at[0] - pt_dir[0] * r, pt_at[1] - pt_dir[1] * r);
                if (ended) {
                    pt_soft = 0; /* (apart again) */
                }
            }
        }
        if (!done) {
            return;
        }
        if (hug) {
            pet_place(pl, pt_to[0], pt_to[1]); /* (where its steps began, however it ended) */
        }
        pet_eyes(pl, 0);
        pet_models_back(pl);
        pt_phase = 5;
        pt_t = 0;
        return;
    }
    /* phase 5: the villager is pleased; after a kiss, hearts or now and then a bashful blush for each of them (1 in 3,
       each on its own: the game's RNG) */
    if (pt_kind == PT_CHEEK) { /* after a cheek kiss: the villager in hearts, the player blushes */
        npc_emotion(pt_npc + 0x78, HOLD_PRIO, EMO_LOVE, 6.0f);
        Local<s16> y;
        *y = yaw_to(pl, pt_npc);
        pl_emotion(pl, EMO_BASHFUL, 1, 0, 8, 0, y, 2, 0);
    } else if (pt_kind == PT_HUG) { /* after a hug: the villager happy or in hearts (1 in 2), the player in hearts */
        npc_emotion(pt_npc + 0x78, HOLD_PRIO, rand_n(2) ? EMO_LOVE : EMO_HAPPY, 6.0f);
        Local<s16> y;
        *y = yaw_to(pl, pt_npc);
        pl_emotion(pl, EMO_LOVE, 1, 0, 8, 0, y, 2, 0);
    } else if (pt_kind) {
        npc_emotion(pt_npc + 0x78, HOLD_PRIO, rand_n(3) ? EMO_LOVE : EMO_BASHFUL, 6.0f);
        Local<s16> y;
        *y = yaw_to(pl, pt_npc);
        pl_emotion(pl, rand_n(3) ? EMO_LOVE : EMO_BASHFUL, 1, 0, 8, 0, y, 2, 0);
    } else {
        npc_emotion(pt_npc + 0x78, HOLD_PRIO, EMO_HAPPY, 6.0f);
    }
    const int fr = friendship(pt_vil);
    if (fr >= 0 && fr < 255) {
        friend_add(pt_vil, pt_kind == PT_KISS || pt_kind == PT_HUG ? 2 : 1, P<void>(), 0);
    }
    pt_phase = 6;
    pt_t = 0;
}

BLOB_VAR(u32, ai_npc); /* aichat.c */
#define ai_npc (v_ai_npc.get())
BLOB_VAR(int, ai_came_talk);
#define ai_came_talk (v_ai_came_talk.get())
BLOB_FN(int, ai_approach_pick, P<u32>, int, int); /* aichat.c */
BLOB_FN(void, vil_name, P<u8>, P<u16>, int); /* friend.c */
BLOB_FN(P<u8>, fr_vil, int);
BLOB_FN(int, ai_approach_begin, P<u8>);
BLOB_FN(void, ai_approach_end);
BLOB_FN(void, ai_chat_drop);
enum { AP_OFF, AP_WALK, AP_SETTLE, AP_TALK };
PORT_VAR(P<u8>, ap_npc);
#define ap_npc (v_ap_npc.get())
PORT_VAR(P<u8>, ap_vil);
#define ap_vil (v_ap_vil.get())
PORT_VAR(int, ap_state);
#define ap_state (v_ap_state.get())
PORT_VAR(int, ap_t);
#define ap_t (v_ap_t.get())
PORT_VAR(int, ap_stuck);
#define ap_stuck (v_ap_stuck.get())
PORT_VAR(int, ap_force);
#define ap_force (v_ap_force.get())
PORT_VAR(float[2], ap_aim);
#define ap_aim (v_ap_aim.get())
PORT_VAR(float, ap_best);
#define ap_best (v_ap_best.get())

float ap_d2(P<const u8> a, P<const u8> b) {
    float dx = *P<float>(a + 0x14) - *P<float>(b + 0x14), dz = *P<float>(a + 0x1c) - *P<float>(b + 0x1c);
    return dx * dx + dz * dz;
}
void love_ap_reset(); /* (the relationships, below) */
void ap_stop() { /* it came to nothing */
    if (ap_state == AP_WALK && h_on && h_npc == ap_npc && h_alive()) {
        hold_release(); /* back to wandering */
    }
    love_ap_reset();
    ap_state = AP_OFF;
    ap_npc = 0;
    ap_vil = 0;
    ai_approach_end();
}
void approach_reset() { /* a room change (kiss_reset): the actors are gone */
    if (ap_state == AP_OFF) {
        return;
    }
    ap_state = AP_OFF;
    ap_npc = 0;
    ap_vil = 0;
    ai_approach_end();
}
void ap_aim_at(P<u8> pl) { /* a tile short of the player, on its own side */
    float px = F(pl + 0x14), pz = F(pl + 0x1c);
    float dx = F(ap_npc + 0x14) - px, dz = F(ap_npc + 0x1c) - pz, len = k_sqrt(dx * dx + dz * dz);
    if (len < 1.0f) {
        return;
    }
    Local<float[3]> dest;
    dest[0] = px + dx / len * TILE;
    dest[1] = F(ap_npc + 0x18);
    dest[2] = pz + dz / len * TILE;
    if (len > 4 * TILE) {
        npc_run(ap_npc + 0x78, HOLD_PRIO, dest, P<s16>(0x9537be), 0, 1.25f); /* as the AI's own */
    } else {
        npc_walk(ap_npc + 0x78, HOLD_PRIO, dest, P<s16>(0x9537bc), 0, 0.75f);
    }
    ap_aim[0] = px;
    ap_aim[1] = pz;
}
/* The villagers who could come over: {friendship << 16 | villager id}, and their actors. any: the debug menu's
   "Call a villager over" (also villagers the player hasn't met, from 1.5 to 12 tiles) */
int ap_candidates(P<u8> pl, u32* cand, P<u8>* who, int any) {
    int n = 0;
    float py = F(pl + 0x18), lo = any ? 2.25f : 4.0f, hi = any ? 144.0f : 81.0f;
    for (P<u8> node = *P<P<u8>>(ACTORS + 4); node && n < 10; node = *P<P<u8>>(node + 8)) {
        P<u8> a = *P<P<u8>>(node + 0x10);
        if (!a || !out_base(a) || a[0x2ca9] != 0 || a[0x1035] || *P<u32>(a + 0x964) || !(a[0xb06] & 0x40)) {
            continue;
        }
        P<u8> v = *P<P<u8>>(a + 0x1028); /* wandering, talkable, its own AI, on stage */
        int f = v ? friendship(v) : -1;
        float d = ap_d2(a, pl), dy = F(a + 0x18) - py;
        if (!v || (f < 0 && !any) || d < lo * TILE * TILE || d > hi * TILE * TILE || dy > 8.0f || dy < -8.0f) {
            continue;
        }
        cand[n] = (static_cast<u32>(f < 0 ? 0 : f) << 16) | *P<u16>(v + 0x2c);
        who[n++] = a;
    }
    return n;
}
/* The debug menu's "Call a villager over": how many could come right now (0: nobody near enough); one of them sets
   off once the menu is closed and the player stands free (within 10 s) */
int approach_force(P<u8> pl) {
    u32 cand[10];
    P<u8> who[10];
    if (!pl || !village() || ap_state != AP_OFF || ai_npc) {
        return 0;
    }
    int n = ap_candidates(pl, cand, who, 1);
    if (n) {
        ap_force = 300;
    }
    return n;
}
/* ---- Relationships (the user's request, 2026-11-16; the user's choices: both ways to become partners, any number of partners) ----------
   A villager can be the player's partner (per player, by the player's ID; any number of them). Two ways:
   - the player confesses: the Interact menu's Confess (best friends, 200+): the villager says yes in its own talk
     (tools/build_aichat.py scene 1), then they hug;
   - the villager confesses: now and then (once a game day at most, 1 in 4) a best friend writes the player a love
     letter; from the next day (or 2 minutes on) it comes over when it sees the player and asks (scene 2, Yes / No).
     A no: it won't ask again for a week.
   Partners: the villager's nickname for the player (its record +0x50, the stock nickname talk's "[n]", shown in every
   talk) becomes a pet name by its personality (the old one kept, put back if they part); kissing is allowed; each
   now and then (every 3 minutes at most, 1 in 3 of the
   10 s checks) one comes over for a hug or a kiss (the chat's approach, with a purpose). The villager chat (Claude)
   knows (villager_chat.cpp). Kept in data:/vins_love.dat beside the save (written when the game commits it).
   The talks: c_npc_talkflow opens "ApB_Nickname" for our talk; BRANCH 0x67 = the scene, 0x66 = yes (partners now),
   0x65 = no. */
#define LOVE_PATH "/vins_love.dat"
#define LOVE_MAGIC 0x45564f4cu /* "LOVE" */
#define LOVE_N 64
#define save_write_l FN(0x1b8e44, int, P<const char>, int, P<const void>, u32, int)
#define save_read_l FN(0x1b8b74, int, P<const char>, int, P<void>, u32)
enum { LV_PARTNER = 1, LV_PENDING = 2, LV_DECLINED = 4 };
struct LoveEnt {
    u16 pid, vid; /* the player's ID (its block + 0x55A6), the villager's */
    u8 flags, pad;
    u16 day;          /* the game day of: partners since / the letter / the no */
    u16 old_nick[10]; /* the villager's nickname for the player before (put back when they part) */
};
struct LoveDat {
    u32 magic, version;
    u16 letter_day, pad; /* the last game day the letters were thought about */
    LoveEnt e[LOVE_N];
};
static_assert(sizeof(LoveEnt) == 28 && sizeof(LoveDat) == 12 + 28 * LOVE_N);
PORT_VAR(LoveDat, love);
#define love (v_love.get())
/* vins_love.dat is there but could not be read (save_read: 1 read, 5 no such file, other: a failure; or it is not
   ours): never written this session, so the relationships in it are not replaced by none (2026-11-26) */
PORT_VAR(int, love_keep);
#define love_keep (v_love_keep.get())
enum { PU_NONE, PU_HUG, PU_KISS, PU_CONFESS, PU_CHEEK };
PORT_VAR(int, ap_purpose); /* the approach is the relationships' (not the chat's): what it does on arriving */
#define ap_purpose (v_ap_purpose.get())
PORT_VAR(int, lv_force); /* the debug menu: the next approach is this purpose, by the nearest villager */
#define lv_force (v_lv_force.get())
PORT_VAR(int, lv_often); /* the debug menu: partners come over at every check */
#define lv_often (v_lv_often.get())
PORT_VAR(int, lv_next); /* kz_frames before which no partner comes over */
#define lv_next (v_lv_next.get())
/* How often partners come over unasked for a hug / kiss / cheek kiss (rarer since 2026-11-19, the user; was a 3 minute gap + 1 in 3 per check in town, every room entry indoors).
   The gap is shared: a hug in town is not followed by a cheek kiss the moment you walk into their house. */
#define LV_GAP (8 * 60 * 30) /* frames (30 a second): at least 8 minutes between two */
#define LV_ODDS 4            /* in town, after the gap: 1 in 4 per 10 s check */
#define LV_ROOM_ODDS 3       /* indoors: a partner in a room just entered comes over 1 time in 3 */
PORT_VAR(int, lv_letter_at); /* kz_frames when the last love letter was posted (this session) */
#define lv_letter_at (v_lv_letter_at.get())

P<u8> love_player() { /* the selected player's block */
    return P<u8>(U32(0xAAF14C).get());
}
u16 love_pid() {
    P<u8> p = love_player();
    return p ? *P<u16>(p + 0x55A6) : static_cast<u16>(0xffff);
}
int love_today() { /* the game's date as a day number (+4 month, +5 day; +0 year) */
    P<const u8> dt = FN(0x2fb378, P<const u8>)();
    return ((*P<u16>(dt) % 100) * 13 + dt[4]) * 32 + dt[5];
}
void love_fresh() {
    std::memset(&love, 0, sizeof(LoveDat));
    love.magic = LOVE_MAGIC;
    love.version = 1;
}
LoveEnt* love_find(u16 pid, u16 vid, int create) {
    LoveEnt* free_ = nullptr;
    for (LoveEnt& e : love.e) {
        if (e.flags && e.pid == pid && e.vid == vid) {
            return &e;
        }
        if (!e.flags && !free_) {
            free_ = &e;
        }
    }
    if (!create || !free_) {
        return nullptr;
    }
    std::memset(free_, 0, sizeof(LoveEnt));
    free_->pid = pid;
    free_->vid = vid;
    return free_;
}
void love_tidy(LoveEnt* e) { /* nothing left to remember: the entry is free again */
    if (e && !(e->flags & (LV_PARTNER | LV_PENDING | LV_DECLINED))) {
        e->flags = 0;
    }
}
LoveEnt* love_of(P<u8> vil, int create) {
    if (love.magic != LOVE_MAGIC) {
        love_fresh();
    }
    return vil ? love_find(love_pid(), *P<u16>(vil + 0x2c), create) : nullptr;
}
int love_partner(P<u8> vil) {
    LoveEnt* e = love_of(vil, 0);
    return e && (e->flags & LV_PARTNER);
}
/* The pet name a partner calls the player, by its personality (0 lazy, jock, cranky, smug, normal, peppy, snooty,
   sisterly): at most 8 letters, as the stock nickname */
const char* love_pet_name(u8 personality) {
    static const char* const names[8] = {"snuggles", "honeybun", "dear", "love", "sweetie", "cutie", "darling", "babe"};
    return names[personality & 7];
}
P<u16> love_nick(P<u8> vil) { /* the villager's nickname for the player: its record of the player + 0x50, 9 letters */
    P<u8> p = love_player();
    P<u8> r = vil && p ? rec_of(vil, p + 0x55A6) : P<u8>();
    return r ? P<u16>(r + 0x50) : P<u16>();
}
void love_set(P<u8> vil, int on) {
    LoveEnt* e = love_of(vil, on);
    if (!e) {
        return;
    }
    P<u16> nick = love_nick(vil);
    if (on && !(e->flags & LV_PARTNER)) {
        if (nick) {
            for (int i = 0; i < 9; i++) {
                e->old_nick[i] = nick[i];
            }
            e->old_nick[9] = 0;
            const char* pet = love_pet_name(vil[0x2e]);
            int i = 0;
            for (; pet[i] && i < 8; i++) {
                nick[i] = static_cast<u16>(pet[i]);
            }
            for (; i < 9; i++) {
                nick[i] = 0;
            }
        }
        e->flags = static_cast<u8>((e->flags | LV_PARTNER) & ~(LV_PENDING | LV_DECLINED));
        e->day = static_cast<u16>(love_today());
    } else if (!on && (e->flags & LV_PARTNER)) {
        if (nick && e->old_nick[0]) {
            for (int i = 0; i < 9; i++) {
                nick[i] = e->old_nick[i];
            }
        }
        e->flags = static_cast<u8>(e->flags & ~LV_PARTNER);
        love_tidy(e);
    }
}

/* ---- the love letter (the villager confesses on paper first) ---- */
const char* const love_letter_body[8] = {
    "I was gonna nap, but I\nkept thinking about you.\nI think I really like you.\nLike, a lot. Can we talk\nnext time you see me?",
    "I've been training hard,\nbut my heart won't quit\nracing when you're around.\nThere's something I gotta\ntell you. Find me, OK?",
    "Don't make a big deal of\nthis. I just like having\nyou around. More than I\nshould. Come see me. I\ngot something to say.",
    "I've written this a dozen\ntimes. The truth is, you\nmake my days brighter.\nPlease find me soon. I\nhave something to ask you.",
    "I don't know how to say\nthis, so I'll write it:\nI really, really like you.\nWould you come find me?\nI'd love to talk.",
    "OMG OK here goes!!! I\nthink I LIKE like you!!!\nEek! I said it! Come find\nme, OK? I have a super\nimportant question!!!",
    "I don't usually write\nletters like this, darling.\nBut you've quite stolen\nmy heart. Do find me. I\nhave something to ask.",
    "Look, I'm not good with\nmushy stuff, so here goes:\nI like you. A lot. Come\nfind me, OK? There's\nsomething I wanna ask."};
int love_letter(P<u8> vil) {
    Local<u16[24]> gname;
    vil_name(vil, P<u16>(gname.a), 24);
    u16 name[24];
    ReadBytes(gname.a, name, sizeof name);
    name[23] = 0;
    u16 sign[33] = {};
    const char* from = "Love, ";
    int n = 0;
    for (; from[n]; n++) {
        sign[n] = static_cast<u16>(from[n]);
    }
    for (int i = 0; i < 24 && n < 32; i++, n++) {
        sign[n] = name[i];
        if (!name[i]) {
            break;
        }
    }
    if (!PostLetter(vil, "Dear ,", 5, love_letter_body[vil[0x2e] & 7], sign)) {
        LOG_INFO(Core_ARM11, "native port: love: the love letter from villager {:03x} could not be posted", static_cast<u32>(*P<u16>(vil + 0x2c)));
        return 0;
    }
    LOG_INFO(Core_ARM11, "native port: love: villager {:03x} posted a love letter", static_cast<u32>(*P<u16>(vil + 0x2c)));
    LoveEnt* e = love_of(vil, 1);
    if (e) {
        e->flags = static_cast<u8>((e->flags | LV_PENDING) & ~LV_DECLINED);
        e->day = static_cast<u16>(love_today());
    }
    lv_letter_at = kz_frames;
    return 1;
}
/* Once a game day, in town: maybe a best friend writes one (1 in 4) */
void love_letters_tick() {
    const int today = love_today();
    if (love.letter_day == static_cast<u16>(today)) {
        return;
    }
    love.letter_day = static_cast<u16>(today);
    P<u8> cand[10];
    int n = 0;
    for (int k = 0; k < 10; k++) {
        P<u8> v = fr_vil(k);
        if (!v || friendship(v) < BEST_FRIENDS) {
            continue;
        }
        LoveEnt* e = love_of(v, 0);
        if (e && ((e->flags & (LV_PARTNER | LV_PENDING)) || ((e->flags & LV_DECLINED) && today - e->day < 7 && today >= e->day))) {
            continue;
        }
        cand[n++] = v;
    }
    if (n && rand_n(4) == 0) {
        love_letter(cand[rand_n(n)]);
    }
}

/* ---- the scenes: the villager's own talk with our flow ---- */
enum { LT_OFF, LT_SETTLE, LT_OPENED, LT_TALK };
PORT_VAR(int, lt_state);
#define lt_state (v_lt_state.get())
PORT_VAR(P<u8>, lt_npc);
#define lt_npc (v_lt_npc.get())
PORT_VAR(P<u8>, lt_vil);
#define lt_vil (v_lt_vil.get())
PORT_VAR(int, lt_scene); /* 1 it answers the player's confession, 2 it confesses */
#define lt_scene (v_lt_scene.get())
PORT_VAR(int, lt_answer); /* 1 yes, 2 no */
#define lt_answer (v_lt_answer.get())
PORT_VAR(int, lt_t);
#define lt_t (v_lt_t.get())
PORT_VAR(int, lt_tries);
#define lt_tries (v_lt_tries.get())
PORT_VAR(int, lt_flow); /* 1 the opened talk's flow is still to be picked (ours), 2 picked */
#define lt_flow (v_lt_flow.get())
void love_talk_begin(P<u8> npc, P<u8> vil, int scene) {
    LOG_INFO(Core_ARM11, "native port: love: scene {} with villager {:03x} (held {})", scene, vil ? static_cast<u32>(*P<u16>(vil + 0x2c)) : 0,
             h_on && h_npc == npc);
    if (h_on) {
        hold_handoff(); /* its talk takes it over (and nobody else stays held) */
    }
    lt_tries = 0;
    lt_flow = 0;
    lt_npc = npc;
    lt_vil = vil;
    lt_scene = scene;
    lt_answer = 0;
    lt_state = LT_SETTLE;
    lt_t = 0;
}
int lt_alive() {
    return lt_npc && *P<P<u8>>(lt_npc + 0x1028) == lt_vil;
}
int lt_is(P<u8> recept) {
    return lt_state >= LT_OPENED && recept && *P<P<u8>>(recept + 0xf0) == lt_npc;
}
/* (c_npc_talkflow) our talk: the flow with the scenes */
int love_talkflow(P<u8> recept) {
    /* (The talk counts as begun, LT_TALK, a frame before its flow is picked: the user's test, 2026-11-16: so by its own flag, as the hangout's hg_flow.) */
    if (lt_state < LT_OPENED || lt_flow != 1 || !recept || *P<P<u8>>(recept + 0xf0) != lt_npc) {
        return 0;
    }
    lt_flow = 2;
    FN(0x2371cc, void, P<void>, P<const char>)(recept, GS("ApB_Nickname"));
    LOG_INFO(Core_ARM11, "native port: love: scene {}'s flow picked", lt_scene);
    return 1;
}
/* (c_npc_branch) 0x67 the scene, 0x66 yes, 0x65 no: 1 = answered */
int love_branch(P<u8> recept, int prm, P<int> result) {
    if (prm < 0x65 || prm > 0x67) {
        return 0;
    }
    int ours_ = lt_is(recept) && lt_flow == 2, r = 0;
    if (prm == 0x67) {
        r = ours_ ? lt_scene : 0;
        if (ours_) {
            LOG_INFO(Core_ARM11, "native port: love: the flow asks for the scene: {}", r);
        }
    } else if (ours_ && prm == 0x66) {
        LOG_INFO(Core_ARM11, "native port: love: yes: partners now");
        love_set(lt_vil, 1); /* partners: the next line's [n] is the pet name */
        lt_answer = 1;
    } else if (ours_) {
        LOG_INFO(Core_ARM11, "native port: love: no");
        lt_answer = 2;
        LoveEnt* e = love_of(lt_vil, 1);
        if (e) {
            e->flags = static_cast<u8>((e->flags | LV_DECLINED) & ~LV_PENDING);
            e->day = static_cast<u16>(love_today());
        }
    }
    *result = r;
    return 1;
}
void love_talk_tick(P<u8> pl) {
    if (lt_state == LT_OFF) {
        return;
    }
    if (!lt_alive()) {
        lt_state = LT_OFF;
        return;
    }
    lt_t++;
    P<u8> c = lt_npc + 0x78;
    int pfree = pl[PL_STATE] == 6 && msg_idle(pl + PL_MSG) && mode_cur() == 0xe;
    if (lt_state == LT_SETTLE) {
        /* The user's test, 2026-11-16: waiting until the villager's controller had no
           prio-2 action left never ended after the Interact menu's hold, so the talk never opened. The Compliment
           (hangout_talk) opens it at once once the player is free, and that works: so at once, after at most half a
           second's wait for the controller. */
        int pend2 = c[0x474] < 0x1d && c[0x475] >= HOLD_PRIO, run2 = c[0x4dd] >= HOLD_PRIO && !c[0x4dc];
        if (lt_t > 900) {
            LOG_INFO(Core_ARM11, "native port: love: the scene's talk never opened (player busy)");
            lt_state = LT_OFF;
            return;
        }
        if (!pfree || h_on || pt_phase || ((pend2 || run2) && lt_t < 15)) {
            return;
        }
        if (h_on && h_npc == lt_npc) {
            hold_handoff();
        }
        LOG_INFO(Core_ARM11, "native port: love: scene {} opens its talk (try {}, controller pending {} running {})", lt_scene,
                 lt_tries + 1, pend2, run2);
        lt_flow = 1;
        lt_state = LT_OPENED;
        lt_t = 0;
        FN(0x578054, void, P<void>)(lt_npc); /* its own talk with the player */
        return;
    }
    P<u8> npc;
    partner_vil(&npc);
    if (lt_state == LT_OPENED) {
        if (npc == lt_npc) {
            LOG_INFO(Core_ARM11, "native port: love: scene {}'s talk began", lt_scene);
            lt_state = LT_TALK;
        } else if (lt_t > 90) { /* it never began: again (three times) */
            if (++lt_tries < 3) {
                lt_state = LT_SETTLE;
                lt_t = 15;
            } else {
                LOG_INFO(Core_ARM11, "native port: love: scene {}'s talk did not begin (3 tries)", lt_scene);
                lt_state = LT_OFF;
            }
        }
        return;
    }
    if (npc == lt_npc || mode_cur() != 0xe) {
        return; /* still talking */
    }
    lt_state = LT_OFF;
    LOG_INFO(Core_ARM11, "native port: love: scene {}'s talk is over (answer {})", lt_scene, lt_answer);
    if (lt_answer == 1) { /* partners: a hug to seal it */
        hold_arm(lt_npc, lt_vil);
        hug_begin(lt_npc, lt_vil);
    }
}

/* ---- who is free to come over ---- */
int love_free_actor(P<u8> a) { /* wandering, talkable, its own AI, on stage (as the chat's approach asks) */
    return a && out_base(a) && a[0x2ca9] == 0 && !a[0x1035] && !*P<u32>(a + 0x964) && (a[0xb06] & 0x40);
}
/* Indoors (phase 2: the cheek kiss in a partner's house): a resident in a room (profile 0x191, its save slot one of the
   ten), not in a stock reaction. The town class's other fields are not checked: not that class. */
int love_room_actor(P<u8> a) {
    if (!a || *P<u16>(a + 0xc) != 0x191 || *P<u32>(a + 0x964) || (a[0xb07] & 0x60)) {
        return 0;
    }
    P<u8> v = *P<P<u8>>(a + 0x1028), base = P<u8>(U32(0x95BF74).get()) + 0x292A4;
    return v >= base && static_cast<u32>(v - base) % 0x2518 == 0 && static_cast<u32>(v - base) / 0x2518 < 10;
}
int love_busy(P<u8> pl) {
    return ai_npc || pl[PL_STATE] != 6 || !msg_idle(pl + PL_MSG) || mode_cur() != 0xe || pt_phase || h_on || hg_state ||
           wk_on || tb_state != TB_IDLE || lt_state || ap_state != AP_OFF;
}
/* ---- coming over (the chat's approach, with a purpose) ---- */
P<u8> love_nearest(P<u8> pl, float most_tiles) { /* the nearest villager free to come over */
    P<u8> best;
    float bd = most_tiles * most_tiles * TILE * TILE;
    for (P<u8> node = *P<P<u8>>(ACTORS + 4); node; node = *P<P<u8>>(node + 8)) {
        P<u8> a = *P<P<u8>>(node + 0x10);
        if (!(village() ? love_free_actor(a) : love_room_actor(a)) || !*P<P<u8>>(a + 0x1028)) {
            continue;
        }
        float d = ap_d2(a, pl), dy = F(a + 0x18) - F(pl + 0x18);
        if (d < bd && dy < 8.0f && dy > -8.0f) {
            bd = d;
            best = a;
        }
    }
    return best;
}
void love_come(P<u8> a, P<u8> pl, int purpose) {
    LOG_INFO(Core_ARM11, "native port: love: villager {:03x} comes over ({})", static_cast<u32>(*P<u16>(*P<P<u8>>(a + 0x1028) + 0x2c)),
             purpose == PU_HUG ? "a hug" : purpose == PU_KISS ? "a kiss" : purpose == PU_CHEEK ? "a cheek kiss" : "to confess");
    ap_npc = a;
    ap_vil = *P<P<u8>>(a + 0x1028);
    hold_arm(ap_npc, ap_vil); /* the AI frozen: the approach's walk */
    ap_purpose = purpose;
    ap_state = AP_WALK;
    ap_t = 0;
    ap_stuck = 0;
    ap_best = ap_d2(ap_npc, pl);
    ap_aim_at(pl);
}
/* (approach_tick, every 10 s while the player stands free in town; at once for the debug menu): -> 1 = one set off */
int love_pick(P<u8> pl) {
    if (lv_force) {
        const int purpose = lv_force;
        lv_force = 0;
        P<u8> a = love_nearest(pl, 12.0f);
        if (!a) {
            return 1;
        }
        if (purpose == PU_CONFESS) {
            LoveEnt* e = love_of(*P<P<u8>>(a + 0x1028), 1);
            if (e) {
                e->flags = static_cast<u8>((e->flags | LV_PENDING) & ~(LV_PARTNER | LV_DECLINED));
            }
        }
        love_come(a, pl, purpose);
        return 1;
    }
    const int today = love_today();
    P<u8> confess, partner[10];
    int np = 0;
    for (P<u8> node = *P<P<u8>>(ACTORS + 4); node; node = *P<P<u8>>(node + 8)) {
        P<u8> a = *P<P<u8>>(node + 0x10);
        if (!love_free_actor(a)) {
            continue;
        }
        float d = ap_d2(a, pl), dy = F(a + 0x18) - F(pl + 0x18);
        if (d < 2.25f * TILE * TILE || d > 81.0f * TILE * TILE || dy > 8.0f || dy < -8.0f) {
            continue; /* (as the chat's: 1.5 to 9 tiles) */
        }
        LoveEnt* e = love_of(*P<P<u8>>(a + 0x1028), 0);
        if (!e) {
            continue;
        }
        if ((e->flags & LV_PENDING) && !(e->flags & LV_PARTNER) &&
            (today != e->day || kz_frames - lv_letter_at > 3600)) { /* the letter came yesterday, or 2 minutes ago */
            confess = a;
        } else if ((e->flags & LV_PARTNER) && np < 10) {
            partner[np++] = a;
        }
    }
    if (confess) {
        love_come(confess, pl, PU_CONFESS);
        return 1;
    }
    if (!np || (!lv_often && (kz_frames - lv_next < 0 || rand_n(LV_ODDS)))) {
        return 0;
    }
    lv_next = kz_frames + LV_GAP;
    const int r = rand_n(10); /* a hug 4 in 10, a kiss 3, a cheek kiss 3 */
    love_come(partner[rand_n(np)], pl, r < 4 ? PU_HUG : r < 7 ? PU_KISS : PU_CHEEK);
    return 1;
}
/* (approach_tick) next to the player, both free: what it came for */
void love_arrived() {
    P<u8> npc = ap_npc, vil = ap_vil;
    const int purpose = ap_purpose;
    ap_state = AP_OFF;
    ap_npc = 0;
    ap_vil = 0;
    ap_purpose = PU_NONE;
    if (purpose == PU_HUG) {
        hug_begin(npc, vil);
    } else if (purpose == PU_CHEEK) {
        cheek_begin(npc, vil);
    } else if (purpose == PU_KISS) {
        kiss_begin(npc, vil);
    } else {
        love_talk_begin(npc, vil, 2); /* "will you be my partner?" */
    }
}

/* ---- the debug menu's actions (port_main.cpp "Relationships"): done once the box is closed and the player free ---- */
enum { LD_NONE, LD_THEY_CONFESS, LD_YOU_CONFESS, LD_COME_HUG, LD_COME_KISS, LD_HUG, LD_KISS, LD_FREE7 /* (was the heart greeting) */, LD_LETTER,
       LD_COME_CHEEK, LD_CHEEK };
PORT_VAR(int, ld_act);
#define ld_act (v_ld_act.get())
PORT_VAR(int, ld_t);
#define ld_t (v_ld_t.get())
void love_debug_tick(P<u8> pl) {
    if (!ld_act) {
        return;
    }
    if (++ld_t > 900) {
        ld_act = LD_NONE;
        return;
    }
    const int act = ld_act;
    const int anywhere = act == LD_COME_CHEEK || act == LD_CHEEK; /* (the cheek kiss indoors too) */
    if (love_busy(pl) || (!anywhere && !village())) {
        return;
    }
    ld_act = LD_NONE;
    if (act == LD_THEY_CONFESS || act == LD_COME_HUG || act == LD_COME_KISS || act == LD_COME_CHEEK) {
        lv_force = act == LD_THEY_CONFESS ? PU_CONFESS : act == LD_COME_HUG ? PU_HUG : act == LD_COME_KISS ? PU_KISS : PU_CHEEK;
        love_pick(pl);
        return;
    }
    P<u8> a = love_nearest(pl, 20.0f);
    P<u8> v = a ? *P<P<u8>>(a + 0x1028) : P<u8>();
    if (!v) {
        LOG_INFO(Core_ARM11, "native port: love: debug action {}: no villager near", act);
        return;
    }
    LOG_INFO(Core_ARM11, "native port: love: debug action {} on villager {:03x}", act, static_cast<u32>(*P<u16>(v + 0x2c)));
    if (act == LD_YOU_CONFESS) {
        love_talk_begin(a, v, 1);
    } else if (act == LD_HUG || act == LD_KISS || act == LD_CHEEK) {
        hold_arm(a, v);
        if (act == LD_HUG) {
            hug_begin(a, v);
        } else if (act == LD_CHEEK) {
            cheek_begin(a, v);
        } else {
            kiss_begin(a, v);
        }
    } else if (act == LD_LETTER) {
        love_letter(v);
    }
}

/* Visiting (phase 2): a partner in the room the player has just come into comes over for a cheek kiss (once a room;
   2 to 20 s after coming in, when both are free). */
PORT_VAR_INIT(int, hv_room, -1);
#define hv_room (v_hv_room.get())
PORT_VAR(int, hv_t);
#define hv_t (v_hv_t.get())
void visit_tick(P<u8> pl) {
    const int room = FN(0x2f74c8, int)();
    if (room != hv_room) {
        hv_room = room;
        hv_t = village() ? -1 : 0; /* (-1: done, or not a room) */
        if (hv_t == 0 && !lv_often && (kz_frames - lv_next < 0 || rand_n(LV_ROOM_ODDS))) {
            hv_t = -1; /* not this time (LV_GAP, LV_ROOM_ODDS) */
        }
    }
    if (hv_t < 0 || ++hv_t < 60 || love_busy(pl)) {
        if (hv_t > 600) {
            hv_t = -1;
        }
        return;
    }
    for (P<u8> node = *P<P<u8>>(ACTORS + 4); node; node = *P<P<u8>>(node + 8)) {
        P<u8> a = *P<P<u8>>(node + 0x10);
        if (!love_room_actor(a) || !love_partner(*P<P<u8>>(a + 0x1028)) || ap_d2(a, pl) > 12.0f * 12.0f * TILE * TILE) {
            continue;
        }
        hv_t = -1;
        lv_next = kz_frames + LV_GAP;
        love_come(a, pl, PU_CHEEK);
        return;
    }
}

void love_tick(P<u8> pl) { /* (kiss_tick) every frame of the local player */
    if (love.magic != LOVE_MAGIC) {
        love_fresh();
    }
    love_talk_tick(pl);
    love_debug_tick(pl);
    visit_tick(pl);
    if (village() && kz_frames % 120 == 0 && !love_busy(pl)) {
        love_letters_tick();
    }
}
void love_ap_reset() {
    ap_purpose = PU_NONE;
}
void love_reset() { /* a room change (kiss_reset): the actors are gone */
    lt_state = LT_OFF;
    ap_purpose = PU_NONE;
}

PORT_VAR(u32, ap_frames);
#define ap_frames (v_ap_frames.get())
PORT_VAR(int, ap_stale);
#define ap_stale (v_ap_stale.get())
void approach_tick(P<u8> pl) {
    ap_frames++;
    if (ap_state == AP_OFF) {
        int force = ap_force > 0;
        if (force) {
            ap_force--;
        }
        if ((!force && ap_frames % 300) || !village()) {
            return;
        }
        if (ai_npc && mode_cur() == 0xe) { /* a chat whose talk ended without its goodbye */
            if (!force && ++ap_stale >= 3) { /* (30 s: counted on the 10 s beat) */
                ai_chat_drop();
                ap_stale = 0;
            }
            return;
        }
        ap_stale = 0;
        if (ai_npc || pl[PL_STATE] != 6 || !msg_idle(pl + PL_MSG) || mode_cur() != 0xe || pt_phase || h_on || hg_state ||
            wk_on || tb_state != TB_IDLE || lt_state || ld_act) {
            return;
        }
        if (love_pick(pl)) {
            return; /* a partner comes over, or a villager to confess */
        }
        u32 cand[10];
        P<u8> who[10];
        int n = ap_candidates(pl, cand, who, force);
        if (!n) {
            return;
        }
        Local<u32[10]> gc;
        WriteBytes(gc.a, cand, sizeof cand);
        int k = ai_approach_pick(gc.ptr(), n, force);
        if (k < 0 || k >= n || !ai_approach_begin(who[k])) {
            return;
        }
        ap_force = 0;
        ap_npc = who[k];
        ap_vil = *P<P<u8>>(ap_npc + 0x1028);
        hold_arm(ap_npc, ap_vil); /* the AI frozen: our walk below */
        ap_state = AP_WALK;
        ap_t = 0;
        ap_stuck = 0;
        ap_best = ap_d2(ap_npc, pl);
        ap_aim_at(pl);
        return;
    }
    if (!ap_npc || *P<P<u8>>(ap_npc + 0x1028) != ap_vil) {
        ap_stop();
        return;
    }
    ap_t++;
    float d = ap_d2(ap_npc, pl);
    P<u8> c = ap_npc + 0x78;
    int pfree = pl[PL_STATE] == 6 && msg_idle(pl + PL_MSG) && mode_cur() == 0xe;
    if (ap_state == AP_WALK) {
        if (!h_on || h_npc != ap_npc) { /* something else took the hold */
            ap_stop();
            return;
        }
        if (mode_cur() != 0xe || ap_t > 900 || d > 144 * TILE * TILE) { /* busy, 30 s, 12 tiles */
            ap_stop();
            return;
        }
        if (d <= 2.25f * TILE * TILE) { /* next to the player (1.5 tiles): held, standing, */
            if (!pfree) {
                return; /* until the player stands free too */
            }
            if (ap_purpose) {
                love_arrived(); /* a hug, a kiss, a confession */
                return;
            }
            hold_handoff(); /* idle at prio 2, the slot dropped: its own AI */
            ap_state = AP_SETTLE;
            ap_t = 0;
            return;
        }
        if (ap_t % 60 == 0) { /* no closer in 3 s: blocked, or the player walks off */
            if (d > ap_best - 0.0625f * TILE * TILE) {
                if (++ap_stuck >= 3) {
                    ap_stop();
                    return;
                }
            } else {
                ap_stuck = 0;
            }
            if (d < ap_best) {
                ap_best = d;
            }
        }
        if (ap_t % 15 == 0) { /* the player moved, or the walk ended short of them */
            float mx = F(pl + 0x14) - ap_aim[0], mz = F(pl + 0x1c) - ap_aim[1];
            int ended = c[0x474] >= 0x1d && ((c[0x30] != 1 && c[0x30] != 2) || c[0x4dc]); /* walk 1, run 2 */
            if (mx * mx + mz * mz > 0.5625f * TILE * TILE || ended) {
                ap_aim_at(pl);
            }
        }
    } else if (ap_state == AP_SETTLE) {
        if (ai_came_talk) { /* the player's A got there first: the chat */
            ap_state = AP_OFF;
            ap_npc = 0;
            return;
        }
        if (ap_t > 60 || d > 9 * TILE * TILE) { /* the player got busy again, or left */
            ap_stop();
            return;
        }
        int pend2 = c[0x474] < 0x1d && c[0x475] >= HOLD_PRIO, run2 = c[0x4dd] >= HOLD_PRIO && !c[0x4dc];
        if (pend2 || run2 || !pfree) {
            return; /* a prio-2 action of ours would refuse the talk's prio-0 turn */
        }
        FN(0x578054, void, P<void>)(ap_npc); /* now: its own talk with the player */
        ap_state = AP_TALK;
        ap_t = 0;
    } else { /* AP_TALK: until its flow is the chat */
        if (ai_came_talk) {
            ap_state = AP_OFF;
            ap_npc = 0;
            return;
        }
        if (ap_t > 180) {
            ap_stop();
        }
    }
}

} // namespace

int WalkOk(P<u8> npc) {
    return walk_check(npc);
}
void HugBegin(P<u8> npc, P<u8> vil) {
    hug_begin(npc, vil);
}

int LovePartner(P<u8> vil) {
    return love_partner(vil);
}
int LoveCanConfess(P<u8> vil) {
    return love_partner(vil) ? 2 : (debug_on || friendship(vil) >= BEST_FRIENDS) ? 1 : 0;
}
void LoveConfess(P<u8> npc, P<u8> vil) {
    love_talk_begin(npc, vil, 1);
}
void LoveSetPartner(P<u8> vil, int on) {
    love_set(vil, on);
}
void LoveDebug(int action) {
    ld_act = action;
    ld_t = 0;
}
int LoveOften(int flip) {
    if (flip) {
        lv_often = !lv_often;
        lv_next = 0;
    }
    return lv_often;
}
int LovePending(P<u8> vil) { /* 1 a letter is out (it will come and ask), 2 it was turned down lately */
    LoveEnt* e = love_of(vil, 0);
    return !e ? 0 : (e->flags & LV_PENDING) ? 1 : (e->flags & LV_DECLINED) ? 2 : 0;
}
void LoveClearPending() {
    if (love.magic != LOVE_MAGIC) {
        love_fresh();
    }
    for (LoveEnt& e : love.e) {
        e.flags = static_cast<u8>(e.flags & ~(LV_PENDING | LV_DECLINED));
        love_tidy(&e);
    }
    love.letter_day = 0;
}
void LoveSave() {
    if (love.magic != LOVE_MAGIC) {
        love_fresh();
    }
    if (!love_keep) {
        save_write_l(GS(LOVE_PATH), 0, GuestOf(&love), static_cast<u32>(sizeof(LoveDat)), 0);
    }
}
void LoveLoad() {
    const int r = save_read_l(GS(LOVE_PATH), 0, GuestOf(&love), static_cast<u32>(sizeof(LoveDat)));
    love_keep = 0;
    if (r != 1 || love.magic != LOVE_MAGIC || love.version != 1) {
        love_keep = r != 5 && (r != 1 || love.magic != 0);
        if (love_keep) {
            LOG_CRITICAL(Core_ARM11, "native port: kiss: vins_love.dat could not be read ({}): left as it is, not "
                                     "written this session",
                         r);
        }
        love_fresh();
    }
    love_reset();
}
int LovePartnerDay(u16 pid, u16 vid) {
    if (love.magic != LOVE_MAGIC) {
        return -1;
    }
    LoveEnt* e = love_find(pid, vid, 0);
    return e && (e->flags & LV_PARTNER) ? e->day : -1;
}
const char* LovePetName(u8 personality) {
    return love_pet_name(personality);
}

bool InstallKiss() {
    return InstallFile("kiss", {{"mode_active_kiss", ENTRY(mode_active_kiss)},
                                {"partner_villager", ENTRY(partner_villager)},
                                {"friendship_of", ENTRY(friendship_of)},
                                {"kiss_allowed_for", ENTRY(kiss_allowed_for)},
                                {"ov_brain", ENTRY(ov_brain)},
                                {"hold_arm", ENTRY(hold_arm)},
                                {"hold_tick", ENTRY(hold_tick)},
                                {"hold_release", ENTRY(hold_release)},
                                {"hold_handoff", ENTRY(hold_handoff)},
                                {"kiss_ghost", ENTRY(kiss_ghost)},
                                {"kiss_begin", ENTRY(kiss_begin)},
                                {"pet_begin", ENTRY(pet_begin)},
                                {"kiss_active", ENTRY(kiss_active)},
                                {"c_talk_req", ENTRY(c_talk_req)},
                                {"c_check_req", ENTRY(c_check_req)},
                                {"c_npc_talk", ENTRY(c_npc_talk)},
                                {"kiss_reset", ENTRY(kiss_reset)},
                                {"kiss_tick", ENTRY(kiss_tick)},
                                {"bubble_tint", ENTRY(bubble_tint)},
                                {"hangout_hour_ok", ENTRY(hangout_hour_ok)},
                                {"hangout_check", ENTRY(hangout_check)},
                                {"hangout_set", ENTRY(hangout_set)},
                                {"hangout_talk", ENTRY(hangout_talk)},
                                {"c_npc_talkflow", ENTRY(c_npc_talkflow)},
                                {"c_npc_branch", ENTRY(c_npc_branch)},
                                {"c_flowname", ENTRY(c_flowname)},
                                {"c_npc_req1", ENTRY(c_npc_req1)},
                                {"c_npc_req2", ENTRY(c_npc_req2)},
                                {"c_npc_req3", ENTRY(c_npc_req3)},
                                {"c_npc_req4", ENTRY(c_npc_req4)},
                                {"c_talk_start", ENTRY(c_talk_start)},
                                {"talk_button_tick", ENTRY(talk_button_tick)},
                                {"lean_start", ENTRY(lean_start)},
                                {"lean_tick", ENTRY(lean_tick)},
                                {"sit_stick", ENTRY(sit_stick)},
                                {"sit_hold", ENTRY(sit_hold)},
                                {"approach_reset", ENTRY(approach_reset)},
                                {"approach_force", ENTRY(approach_force)},
                                {"approach_tick", ENTRY(approach_tick)}});
}

} // namespace Native::Port
