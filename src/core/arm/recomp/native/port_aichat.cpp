// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The mod's blob/aichat.c, ported (port.h).

   Talking with a villager through Claude: hold R and press A on a villager.
   The talk runs the branch tools/build_aichat.py adds to NNPC_ApB_Nickname: a greeting, then flow EVENTs and
   BRANCH 0x60 nodes answered here, with ai_bridge doing the work (native/villager_chat.cpp: a text box over the game
   for the player's line, Claude Code for the answer):
     EVENT 0xF0  ask: the text box is up until the player sends or cancels (2 = still open)
     BRANCH 0x6b 1 = a line was sent
     "Hmm..." then EVENT 0xF1  wait: until the answer is in (2 = still answering)
     BRANCH 0x6a / 0x69  the answer's pages in the villager's own speech bubble (insert tag 5.0, a message per mood)
     "Anything else?" [Say something -> ask again / That's all! -> BRANCH 0x68 end]
   Flow EVENT ids 0xF0..0xF3 reach c_flow_event through the hook on the IFlowRecept event dispatcher 0x5d908c
   (build_mod.py, slot 128). The chat only starts when ai_bridge(READY) says it can (the native bridge, with the chat
   switched on): otherwise holding R is a normal talk.
   It works wherever a resident is: in town and in its own home through the flow pick FUN_00634e58 (kiss.c
   c_npc_talkflow), visiting the player's house or out on Main Street through the talk's start (kiss.c c_talk_start).
   The chat's message windows use frame 7 of msg_win_win_color.bclan: Claude colours (c_win_color, build_msgwin.py).

   In the port: ai_bridge stays the hook native/villager_chat.cpp already replaces (called by name, as before); what
   the bridge and the game read (ai_info, the page and text buffers, the Word view) is in the arena. */

#include <cstddef>
#include <cstring>
#include <string>
#include <vector>
#include "core/arm/recomp/native/port_game.h"

namespace Native::Port {

namespace {

#define P_CHAT 0x6c  /* entry: 1 = this talk is a chat (R was held when it started) */
#define P_SEND 0x6b  /* after the text box: 1 = a line was sent, 0 = cancelled */
#define P_READY 0x6a /* 1..12 = a page with that mood, 0 = (still answering), 13 = nothing */
#define P_PAGE 0x69  /* after a page: 0 = the answer is done, 1..12 = the next page with that mood */
#define P_END 0x68   /* the player said goodbye */
#define P_GIFT 0x6d  /* after the reply: 1 = the villager hands over the gift it gave (EVENT 0x17 next) */
#define P_GIVEN 0x6e /* after the hand-over: the gift is in the pockets (else we put it there) */
#define P_CB 0x64    /* a plain talk's callback line: 1..12 its next page's mood, 0 = done (on to the stock talk) */
#define CB_FLOW "NNPC_Talk_Seq" /* the plain talk (FUN_00634e58's default pick): the only one that gets a callback */
#define EV_ASK 0xF0
#define EV_WAIT 0xF1
#define MOODS 12

#define PAD_R 0x4000          /* sead pad held bits (+0x110): L 0x2000, R 0x4000 */
#define WORD_VIEW 0x90a538u   /* script::Word over a u16 buffer (FUN_003083bc's vtable): {vtable, buffer, capacity} */
#define NAME_WORD 0x90a3e8u   /* the tag 5.0 holder's class: a Word with an inline buffer of 9 (FUN_0081e8d0) */
#define TEXT_SLOT 0x1904      /* insert + 0x1904 = the tag 5.0 holder */
#define PAGE_MAX 200          /* 3 lines of the narrowest letters (56 a line) + 2 breaks + 0 */

enum {
    AI_BEGIN, AI_SEND, AI_POLL, AI_END, AI_ASK, AI_WAIT, AI_READY, AI_GIFT, AI_LETTER, AI_LETTER_DONE, AI_APPROACH,
    AI_LETTER_NOW, AI_EMOTE, AI_CALLBACK, AI_CB_PAGE, AI_LETTER_IN
};
#define SE_GIFT 0x010003ce                       /* SE_SYS_BALLOON_ITEM_GET: the gift lands in the pockets */
#define pocket_free FN(0x7241b0, int, P<void>)   /* a free pocket's index, -1 = full (layer1.c) */
#define AI_FRAME 7                               /* msg_win_win_color.bclan frame 7 = Claude colours */

BLOB_VAR(u32, ai_npc); /* the villager being chatted with (kiss.c reads it) */
#define ai_npc (v_ai_npc.get())
PORT_VAR(u32, ai_cb); /* the villager whose plain talk opens with a callback line (no chat: ai_npc stays 0) */
#define ai_cb (v_ai_cb.get())
PORT_VAR(u32, ai_cb_left); /* ... its line is done and the plain talk asked for: should the flow come back to B_CHAT
                              before that takes over, the talk ends there (B_CHAT 4) rather than run the stock nickname
                              talk */
#define ai_cb_left (v_ai_cb_left.get())
PORT_VAR(int, ai_cb_shown); /* a page of it is up (the talk window's reset before that is the talk's own start) */
#define ai_cb_shown (v_ai_cb_shown.get())
PORT_VAR(int, ai_sent); /* the last text box sent a line */
#define ai_sent (v_ai_sent.get())
PORT_VAR(int, ai_look); /* message windows in the chat's colours: 1 = on, 2 = one more (bye); 3 = a callback line:
                           the stock window, only the palette whitened (the line is an insert) */
#define ai_look (v_ai_look.get())
PORT_VAR(u32, ai_tinted); /* the window whose text has the chat colours */
#define ai_tinted (v_ai_tinted.get())
PORT_VAR(u16[PAGE_MAX], ai_page);
PORT_VAR(u16[PAGE_MAX], ai_text);
PORT_VAR(u16[24], ai_name);
PORT_VAR(u32[3], ai_view); /* {vtable, buffer, capacity}: what the insert copies from */
P<u16> page_buf() {
    return GuestOf(&v_ai_page.get()[0]);
}
P<u16> text_buf() {
    return GuestOf(&v_ai_text.get()[0]);
}
P<u16> name_buf() {
    return GuestOf(&v_ai_name.get()[0]);
}
PORT_VAR(u32, ai_slot); /* the tag 5.0 holder lent ai_text, and its own buffer */
#define ai_slot (v_ai_slot.get())
PORT_VAR(u32, ai_slot_buf);
#define ai_slot_buf (v_ai_slot_buf.get())
PORT_VAR(u32, ai_slot_cap);
#define ai_slot_cap (v_ai_slot_cap.get())

BLOB_FN(void, vil_name, P<u8>, P<u16>, int); /* friend.c */
BLOB_FN(P<u8>, fr_vil, int);                 /* friend.c: the k-th resident's save slot, 0 = nobody lives there */
BLOB_FN(u32, gift_pick, P<u16>, int);        /* main.c: a modest random item and its name */
BLOB_FN(int, ai_bridge, int, P<u16>, int, P<u8>); /* replaced by native/villager_chat.cpp */

/* What the native bridge reads at BEGIN (native/villager_chat.cpp; keep the layout): the town's residents, 52 bytes
   each; then a gift the villager could give today (0 = none) and whether the pockets are full. */
struct AiResident {
    u32 slot;
    u16 name[24];
};
struct AiInfo {
    AiResident town[10]; /* +0 */
    u32 gift;            /* +520: item id */
    u16 gift_name[40];   /* +524 */
    u32 pockets_full;    /* +604 */
    u32 came;            /* +608: the villager walked up to the player (kiss.c): it speaks first */
    u32 place;           /* +612: 0 out in town, 1 the villager's own home, 2 the player's house, 3 Main Street */
    u32 letter;          /* +616: LETTER_IN: the player's letter (gift / gift_name: the present attached to it) */
};
static_assert(sizeof(AiResident) == 52 && offsetof(AiInfo, gift) == 520 && offsetof(AiInfo, gift_name) == 524 &&
              offsetof(AiInfo, pockets_full) == 604 && offsetof(AiInfo, place) == 612 &&
              offsetof(AiInfo, letter) == 616);
PORT_VAR(AiInfo, ai_info);
#define ai_info (v_ai_info.get())
PORT_VAR(int, ai_came); /* this chat's villager came over: its opening line is the first answer */
#define ai_came (v_ai_came.get())
PORT_VAR(int, ai_opener); /* ... not shown yet (after it the player answers: B_GIFT 2 -> ASK) */
#define ai_opener (v_ai_opener.get())
BLOB_VAR(int, ai_came_talk); /* the talk of a villager-started chat has begun (kiss.c approach_tick) */
#define ai_came_talk (v_ai_came_talk.get())

/* The gift's hand-over is the game's own: the talk's TalkDemo (recept + 0x118, FUN_0023623c) runs state 3 for flow
   EVENT 0x17 param 0 (tools/build_aichat.py GIVE). */
#define DEMO_ITEM 0x130                                  /* recept + 0x118 + 0x18: the item it hands over */
#define pocket_item FN(0x724424, P<u32>, P<u8>, int, int) /* (pockets, slot, 0) -> the slot's item */
PORT_VAR(u32, ai_gift); /* the gift being handed over */
#define ai_gift (v_ai_gift.get())
PORT_VAR(int, ai_gift_had); /* how many of it were in the pockets before */
#define ai_gift_had (v_ai_gift_had.get())

int pocket_count(u32 id) {
    P<u8> p = save_selected();
    if (!p || !save_block_ok(p + 0x55A6)) {
        return 0;
    }
    int n = 0;
    for (int i = 0; i < 16; i++) {
        P<u32> it = pocket_item(p + 0x6BD0, i, 0);
        if (it && (*it & 0x7fff) == (id & 0x7fff)) {
            n++;
        }
    }
    return n;
}

/* B_GIFT: the villager gave its gift in the answer: the TalkDemo gets it, EVENT 0x17 next hands it over */
int ai_gift_start(P<u8> recept) {
    u32 id = static_cast<u32>(ai_bridge(AI_GIFT, P<u16>(), 0, P<u8>()));
    if (!id || id > 0xffff) {
        return 0;
    }
    item_make(P<u16>(recept + DEMO_ITEM), id);
    recept[DEMO_ITEM + 8] = 0; /* TalkDemo + 0x20: an item (not Bells) */
    ai_gift = id;
    ai_gift_had = pocket_count(id);
    return 1;
}

/* ---- letters (the user's request, 2026-11-09): a villager's Claude-written letter is sent the way the game sends
   its villagers' letters (FUN_001119ac) ---- */
#define L_GREETING 0x68
#define L_BODY 0xaa
#define L_SIGN 0x22c
#define L_NAMEPOS 0x26e
#define MAIL_PREFIX 0x881168u /* char *[8]: the personalities' mail file prefixes */
struct AiLetter {             /* LETTER's (526 bytes) */
    u32 vid, namepos;
    u16 greeting[33], body[193], sign[33];
};
static_assert(sizeof(AiLetter) == 528);

void put16(P<u8> dst, const u16* src, int cap) {
    std::vector<u16> v(static_cast<size_t>(cap), 0);
    for (int i = 0; src[i] && i < cap - 1; i++) {
        v[static_cast<size_t>(i)] = src[i];
    }
    WriteBytes(dst.a, v.data(), static_cast<u32>(cap) * 2);
}

int ai_post(P<u8> v, const AiLetter& l) {
    P<u8> p = save_selected();
    if (!p || !save_block_ok(p + 0x55A6)) {
        return 0;
    }
    Local<u32[0x280 / 4]> mail;
    Local<char[40]> file;
    int pers = FN(0x2fe4c0, int, P<u8>)(v) & 7;
    Local<u32> paper; /* the personality's stationery (an item) */
    FN(0x30ddc0, void, P<u32>, int)(paper, pers);
    std::string f = "Mail_" + StrOf(P<const char>(U32(MAIL_PREFIX + 4u * static_cast<u32>(pers)).get()), 255).substr(0, 15) +
                    "_SendNormal";
    WriteBytes(file.a, f.c_str(), static_cast<u32>(f.size()) + 1);
    const P<u8> m(mail.a);
    FN(0x2ff368, int, P<u8>)(m);
    int ok = FN(0x30dfa0, int, P<u8>, P<const char>, int, P<u8>, P<u8>, P<u32>, P<void>)(m, file, 1, v, p + 0x55A6,
                                                                                          paper, P<void>());
    if (ok) {
        put16(m + L_GREETING, l.greeting, 33);
        m[L_NAMEPOS] = static_cast<u8>(l.namepos);
        put16(m + L_BODY, l.body, 193);
        put16(m + L_SIGN, l.sign, 33);
        ok = FN(0x30da04 | 1, int, P<u8>, P<u8>, P<u8>, int, int, int)(v, m, p + 0x55A6, 1, 1, 0);
    }
    FN(0x2f77e8, void, P<u8>)(m);
    FN(0x2f777c, void, P<u32>)(paper);
    return ok;
}

/* From the player's frame hook, in town: every 2 seconds outside a chat, a letter that's due gets posted */
PORT_VAR(u32, letter_frames);
#define letter_frames (v_letter_frames.get())
void letter_tick() {
    if (++letter_frames % 60 || ai_npc) {
        return;
    }
    Local<AiLetter> ll;
    if (ai_bridge(AI_LETTER, P<u16>(ll.a), static_cast<int>(sizeof(AiLetter)), P<u8>()) != 1) {
        return;
    }
    AiLetter l;
    ReadBytes(ll.a, &l, sizeof l);
    P<u8> v;
    for (int k = 0; k < 10 && !v; k++) {
        P<u8> s = fr_vil(k);
        if (s && *P<u16>(s + 0x2c) == static_cast<u16>(l.vid)) {
            v = s;
        }
    }
    ai_bridge(AI_LETTER_DONE, P<u16>(), v ? (ai_post(v, l) ? 1 : 0) : 2, P<u8>()); /* 2: moved away: dropped */
}

/* ---- the player's letters (the user's pick, 2026-12-11) ----
   The post office hands each letter for a resident over at 0x1bbcf4 (FUN_001bbc30: blne 0x1127ac, the ARM veneer of
   Thumb 0x1127b4; work/findings/player_letters.md): (villager save slot, letter). The stock function keeps the letter
   and, behind its own rolls, adds a summary to the villager's record of the sender (rec + 0xa6, 4 x 4 bytes) that the
   next day's reply pass (FUN_005b8840) answers. Only a letter that got one is passed on: Claude writes the reply
   (native/villager_chat.cpp LetterInOp), which goes over the stock reply's text. */
#define L_SENDER 0x34 /* the sender's id (the receiver's at +0) */
#define L_ITEM 0x274  /* the present attached (0x7ffe none) */
void neighbours(); /* (below) */
int c_letter_in(P<u8> vil, P<u8> letter) {
    P<u8> rec = vil && letter ? FN(0x309eb8 | 1, P<u8>, P<u8>, P<u8>)(vil, letter + L_SENDER) : P<u8>();
    u8 before[16] = {}, after[16] = {};
    if (rec) {
        ReadBytes((rec + 0xa6).a, before, 16);
    }
    int r = FN(0x1127b4 | 1, int, P<u8>, P<u8>)(vil, letter);
    if (!rec) {
        return r;
    }
    ReadBytes((rec + 0xa6).a, after, 16);
    if (std::memcmp(before, after, 16) == 0) {
        return r; /* the villager won't answer this one (the game's own rolls) */
    }
    vil_name(vil, name_buf(), 24);
    neighbours();
    u32 item = *P<u16>(letter + L_ITEM) & 0x7fff;
    ai_info.gift = item != 0x7ffe ? item : 0;
    ai_info.gift_name[0] = 0;
    if (ai_info.gift) {
        ItemNameOf(item, GuestOf(&ai_info.gift_name[0]), 40);
    }
    ai_info.pockets_full = 0;
    ai_info.came = 0;
    ai_info.place = 0;
    ai_info.letter = letter.a;
    ai_bridge(AI_LETTER_IN, name_buf(), static_cast<int>(GuestOf(&ai_info).a), vil);
    ai_info.letter = 0;
    return r;
}

/* B_GIVEN: after the hand-over the gift must be in the pockets; if the game didn't put it there, we do */
void ai_gift_done() {
    if (!ai_gift) {
        return;
    }
    if (pocket_count(ai_gift) <= ai_gift_had) {
        Local<u16[2]> it;
        item_make(it, ai_gift);
        P<u8> p = save_selected();
        if (p && save_block_ok(p + 0x55A6) && give_pockets(p + 0x6BD0, it, 0, 1)) {
            FN(0x58d3b4, void, u32, float)(SE_GIFT, 0.0f);
        }
    }
    ai_gift = 0;
}

int r_held() { /* as looks.c key_held, without the game's input-lock test */
    u32 c = U32(0x9752d4);
    if (!c || !U32(c + 0xd0)) {
        return 0;
    }
    u32 pad = U32(U32(c + 0xd8));
    return pad && (U32(pad + 0x110) & PAD_R);
}

void neighbours() { /* the town's residents, for gossip */
    for (int k = 0; k < 10; k++) {
        P<u8> v = fr_vil(k);
        ai_info.town[k].slot = v.a;
        ai_info.town[k].name[0] = 0;
        if (v) {
            vil_name(v, GuestOf(&ai_info.town[k].name[0]), 24);
        }
    }
}
/* BEGIN: the chat's villager, its neighbours, a gift it could give today (the bridge starts Claude) */
void ai_begin(P<u8> npc, int came) {
    P<u8> slot = *P<P<u8>>(npc + 0x1028);
    u16 prof = *P<u16>(npc + 0xC); /* 0x192 a town villager, 0x191 indoors, 0x194 Main Street */
    ai_info.place = prof == 0x194   ? 3
                    : prof != 0x191 ? 0
                    : FN(0x5b6a10, int, int)(FN(0x2f74c8, int)()) ? 2 /* a room of the player's house */
                                                                   : 1;
    vil_name(slot, name_buf(), 24);
    neighbours();
    P<u8> p = save_selected();
    int ok = p && save_block_ok(p + 0x55A6);
    ai_info.gift = ok ? gift_pick(GuestOf(&ai_info.gift_name[0]), 40) : 0;
    ai_info.pockets_full = ok && pocket_free(p + 0x6BD0) < 0;
    ai_info.came = static_cast<u32>(came);
    ai_bridge(AI_BEGIN, name_buf(), static_cast<int>(GuestOf(&ai_info).a), slot);
}

/* A villager comes over to chat (kiss.c approach_tick): who, of the candidates {friendship << 16 | id}; -1 = nobody.
   force: the debug menu's "Call a villager over" */
int ai_approach_pick(P<u32> cands, int n, int force) {
    return ai_npc ? -1 : ai_bridge(AI_APPROACH, P<u16>(cands), n, P<u8>(static_cast<u32>(force)));
}
/* The debug menu: this resident writes the player a letter now (posted as soon as Claude has written it) */
int ai_letter_now(P<u8> slot) {
    if (!slot) {
        return 0;
    }
    vil_name(slot, name_buf(), 24);
    neighbours();
    ai_info.gift = 0;
    ai_info.pockets_full = 0;
    ai_info.came = 0;
    ai_info.place = 0;
    return ai_bridge(AI_LETTER_NOW, name_buf(), static_cast<int>(GuestOf(&ai_info).a), slot) == 1;
}

/* The player's own reaction to their line (*blushes*): only its animation and icon play during the talk, the way
   state 0xAF does it (FUN_00654170 starts, FUN_0065de40 steps); then back to standing (0xc) with the eyes open. */
#define pl_emo_start FN(0x654170, void, P<u8>, u32)
#define pl_emo_step FN(0x65de40, int, P<u8>, u32, int)
#define pl_anim FN(0x1ce548, void, P<void>, int, int, int, int, float, float, float, float, float)
#define face_of FN(0x271d60, P<u8>, P<void>)
#define face_eye FN(0x31d7f4, void, P<void>, int, int, int, float, float)
#define emo_fx FN(0x269bd8, int, P<u8>, int, int, int) /* the emotion's effects (4 at +4); '$' = all off */
PORT_VAR(u32, ai_emo);
#define ai_emo (v_ai_emo.get())
PORT_VAR(int, ai_emo_t);
#define ai_emo_t (v_ai_emo_t.get())
void ai_emote() {
    u32 e = static_cast<u32>(ai_bridge(AI_EMOTE, P<u16>(), 0, P<u8>()));
    P<u8> pl = player_get_local(4, 0);
    if (!e || e > 0x2e || !pl || ai_emo) {
        return;
    }
    pl_emo_start(pl, e);
    ai_emo = e;
    ai_emo_t = 0;
}
void ai_emote_tick(P<u8> pl) { /* main.c, every frame of the local player */
    if (!ai_emo || !pl) {
        return;
    }
    if (pl_emo_step(pl, ai_emo, 1) || ++ai_emo_t > 300) {
        pl_anim(pl + 0x1b4, 0xc, 1, 0xF, 0, 0.0f, 1.0f, 8.0f, 8.0f, 8.0f); /* standing, as after the kiss's lean */
        P<u8> f = face_of(pl + 0x1b4);
        /* The effects (the blush) go off when the emotion's next step starts, which a talk never lets happen: so
           end it as the neutral emotion does (FUN_00269208's reset). */
        emo_fx(pl + 0xcfc + 4, 0x24, 0, 0);
        *P<u16>(pl + 0xcfc + 0x402) = 0;
        if (f) {
            face_eye(f, 0xc, 1, 1, 0.0f, 1.0f);
            f[0x17] = 0;
            *P<u16>(f + 0x10) = 0xfa;
            *P<u16>(f + 0x12) = 0xfb;
        }
        ai_emo = 0;
    }
}
/* ... it sets off: Claude writes its opening line while it walks (0 = a chat is on already) */
int ai_approach_begin(P<u8> npc) {
    if (ai_npc || !npc || !*P<P<u8>>(npc + 0x1028)) {
        return 0;
    }
    ai_begin(npc, 1);
    ai_npc = npc.a;
    ai_came = 1;
    ai_opener = 1;
    ai_came_talk = 0;
    ai_look = 0;
    return 1;
}
/* ... it came to nothing (the player went off, the villager couldn't get there): the chat that never was ends */
void ai_approach_end() {
    if (ai_came && !ai_came_talk) {
        if (ai_npc) {
            ai_bridge(AI_END, P<u16>(), 0, P<u8>());
        }
        ai_npc = 0;
    }
    if (!ai_came_talk) {
        ai_came = 0;
        ai_opener = 0;
    }
}

/* The tag 5.0 holder gets its own buffer back */
void lend_back() {
    if (ai_slot && U32(ai_slot) == NAME_WORD && U32(ai_slot + 4) == text_buf().a) {
        U32(ai_slot + 4) = ai_slot_buf;
        U32(ai_slot + 8) = ai_slot_cap;
    }
    ai_slot = 0;
}
/* A chat whose talk ended some other way than its goodbye (kiss.c approach_tick sees no talk for 10 s): let it go */
void ai_chat_drop() {
    if (ai_npc) {
        ai_bridge(AI_END, P<u16>(), 0, P<u8>());
    }
    ai_npc = 0;
    ai_came = 0;
    ai_opener = 0;
    ai_came_talk = 0;
    ai_look = 0; /* the next window puts the game's own colours back (it stayed 1: every later window, signs and
                    shops too, kept the chat's colours until the next villager talk) */
    lend_back();
}

/* Villager talk flow choice (kiss.c c_npc_talkflow): the player started this talk holding R -> our chat; the
   villager that came over to chat -> our chat, it speaks first. */
int ai_talkflow(P<u8> recept) {
    P<u8> npc = *P<P<u8>>(recept + 0xf0);
    u32 mode = U32(0x9516a0 + 0xc);
    int came = ai_came && npc && npc.a == ai_npc && !ai_came_talk;
    if (!came && (!npc || !*P<P<u8>>(npc + 0x1028) || !mode || U8(mode + 0x19) != 1 || !r_held() ||
                  ai_bridge(AI_READY, P<u16>(), 0, P<u8>()) != 1)) {
        ai_look = 0;
        return 0;
    }
    if (came) {
        ai_came_talk = 1;
    } else if (ai_came) { /* another chat: BEGIN replaces that one */
        ai_came = 0;
        ai_opener = 0;
        ai_came_talk = 0;
    }
    ai_npc = npc.a; /* a talk with a villager that has a save record */
    ai_look = 1;
    FN(0x2371cc, void, P<void>, P<const char>)(recept, GS("ApB_Nickname"));
    return 1;
}

/* Callbacks (the user's request, 2026-12-11): now and then a plain talk (A without R) opens with a line about
   something from the last chat with that villager, written by Claude after the chat (native/villager_chat.cpp
   CallbackOp: it decides, and has the pages). Only the stock plain talk (CB_FLOW, just picked by FUN_00634e58: its
   name is the talk handler's flow string, recept + 0x7c + 0xc, buffer at +0x10), not a villager with a request on
   (its runtime entry's +0x24, 0x21 = none: a quest, moving out...), not while walking (the caller checks). Our
   branch of ApB_Nickname shows the pages (B_CHAT 3 -> P_CB), then P_CB 0 replaces the flow with CB_FLOW: the plain
   talk goes on as the game had it. kiss.c c_npc_talkflow calls this when ai_talkflow didn't take the talk. */
int ai_callback_flow(P<u8> recept) {
    ai_cb = 0;
    ai_cb_left = 0;
    ai_cb_shown = 0;
    P<u8> npc = *P<P<u8>>(recept + 0xf0);
    u32 mode = U32(0x9516a0 + 0xc);
    if (ai_npc || ai_came || !npc || !*P<P<u8>>(npc + 0x1028) || !mode || U8(mode + 0x19) != 1 || r_held()) {
        return 0;
    }
    P<u8> rt = *P<P<u8>>(npc + 0x102c);
    if (rt && rt[0x24] != 0x21) {
        return 0;
    }
    u32 flow = U32(recept + 0x7c + 0x10);
    if (!flow || StrOf(P<const char>(flow), 32) != CB_FLOW) {
        return 0;
    }
    if (ai_bridge(AI_CALLBACK, P<u16>(), 0, *P<P<u8>>(npc + 0x1028)) != 1) {
        return 0;
    }
    ai_cb = npc.a;
    ai_look = 3;
    FN(0x2371cc, void, P<void>, P<const char>)(recept, GS("ApB_Nickname"));
    return 1;
}

/* Insert tag 5.0 = the page. TalkInsert vt+0x6c copies from a script::Word into the tag 5.0 holder, which only takes
   8 letters: during a chat its buffer is ai_text. */
void say(P<u8> recept, P<u16> text) {
    u32 ctx = U32(U32(recept + 0x80) + 4);
    if (!ctx) {
        return;
    }
    u32 ins = U32(U32(ctx + 0x354) + 4);
    if (!ins) {
        return;
    }
    u32 slot = ins + TEXT_SLOT;
    if (U32(slot) == NAME_WORD && U32(slot + 4) != text_buf().a) {
        lend_back();
        ai_slot = slot;
        ai_slot_buf = U32(slot + 4);
        ai_slot_cap = U32(slot + 8);
        U32(slot + 4) = text_buf().a;
        U32(slot + 8) = PAGE_MAX;
    }
    u32(&view)[3] = v_ai_view.get();
    view[0] = WORD_VIEW;
    view[1] = text.a;
    view[2] = PAGE_MAX;
    FN(U32(U32(ins) + 0x6c), void, u32, P<void>)(ins, GuestOf(&view[0]));
}

/* BRANCH 0x60 nodes of the chat (kiss.c c_npc_branch): 1 = answered */
int ai_branch(P<u8> recept, int prm, P<int> result) {
    if (prm == P_CB) { /* the callback's pages, then on to the plain talk */
        P<u8> npc = *P<P<u8>>(recept + 0xf0);
        int k = ai_cb && npc.a == ai_cb ? ai_bridge(AI_CB_PAGE, page_buf(), PAGE_MAX, P<u8>()) : 0;
        if (k >= 1 && k <= MOODS) {
            say(recept, page_buf());
            ai_cb_shown = 1;
            *result = k;
            return 1;
        }
        ai_cb_shown = 0;
        ai_cb_left = ai_cb;
        ai_cb = 0;
        ai_look = 0; /* the stock talk's first window puts the palette back */
        lend_back();
        FN(0x60028c, void, P<void>, P<const char>, int)(P<u8>(*P<P<u8>>(recept + 0x84)), GS(CB_FLOW), 0);
        *result = 0;
        return 1;
    }
    if (prm < P_END || prm > P_GIVEN) {
        return 0;
    }
    P<u8> npc = *P<P<u8>>(recept + 0xf0);
    int ours = ai_npc && npc.a == ai_npc, r = 0;
    if (prm == P_CHAT) {
        if (!ours && ai_cb && npc.a == ai_cb) {
            r = 3; /* a plain talk with a callback line first */
        } else if (!ours && ai_cb_left && npc.a == ai_cb_left) {
            r = 4; /* (the plain talk didn't take over: end) */
            ai_cb_left = 0;
        } else if (ours && ai_came) {
            r = 2; /* it came over: begun already, its opening line is coming */
        } else if (ours) {
            ai_begin(npc, 0);
            r = 1;
        }
    } else if (prm == P_SEND) {
        r = ours && ai_sent;
    } else if (prm == P_READY || prm == P_PAGE) {
        int k = ours ? ai_bridge(AI_POLL, page_buf(), PAGE_MAX, P<u8>()) : -1;
        if (k >= 1 && k <= MOODS) {
            say(recept, page_buf());
            r = k;
        } else if (prm == P_READY) {
            r = k == 0 ? 0 : MOODS + 1;
        }
    } else if (prm == P_GIFT) {
        r = ours && ai_gift_start(recept);
        if (!r && ours && ai_opener) {
            r = 2; /* its opening line: now the player answers (ASK) */
        }
        ai_opener = 0;
    } else if (prm == P_GIVEN) {
        if (ours) {
            ai_gift_done();
        }
    } else if (ours) { /* P_END */
        ai_bridge(AI_END, P<u16>(), 0, P<u8>());
        ai_npc = 0;
        ai_came = 0;
        ai_opener = 0;
        ai_came_talk = 0;
        lend_back();
        ai_look = 2; /* the goodbye still in the chat's colours */
    }
    *result = r;
    return 1;
}

/* Flow EVENTs 0xF0..0xF3 (slot 128, from the dispatcher hook): 1 = done, 2 = run again next frame */
int c_flow_event(P<u8> irecept, P<void> flow, P<u8> node) {
    (void)flow;
    int id = *P<u16>(U32(node + 4) + 0xa);
    if (id >= 0xF4) { /* the pattern roller (port_dpages.cpp) */
        return RollerFlowEvent(id);
    }
    P<u8> npc = *P<P<u8>>(irecept - 0x7c + 0xf0); /* the IFlowRecept is the talk recept's +0x7c */
    if (!ai_npc || npc.a != ai_npc) {
        return 1; /* not our chat: nothing to do */
    }
    if (id == EV_ASK) {
        int k = ai_bridge(AI_ASK, P<u16>(), 0, P<u8>());
        if (k == 2) {
            return 2;
        }
        ai_sent = k == 1;
        if (ai_sent) {
            ai_emote(); /* *blushes*: the player reacts while the villager thinks */
        }
        return 1;
    }
    if (id == EV_WAIT) {
        return ai_bridge(AI_WAIT, P<u16>(), 0, P<u8>()) == 2 ? 2 : 1;
    }
    return 1;
}

/* The text boxes' colours: the window colour animation (msg_win_win_color.bclan, window +0xa80) bound to the text
   groups at `frame` and applied once, as FUN_006e59c0 does for G_winColor. */
void tint_text(u32 win, int frame) {
    static const char* const groups[2] = {"G_txt__00", "G_txt_01"};
    u32 lay = win + 0x460, anim = win + 0xa80, g[2];
    for (int k = 0; k < 2; k++) {
        g[k] = FN(0x4b4fc0, u32, u32, P<const char>, int)(lay, GS(groups[k]), 1); /* the group by name */
        if (g[k]) {
            FN(0x568630, void, u32, u32, u32, int)(lay, anim, g[k], 0); /* bind */
        }
    }
    FN(0x5697e0, void, u32, float)(anim, static_cast<float>(frame)); /* frame */
    FN(0x568c10, void, u32)(lay);                                     /* apply */
    for (int k = 0; k < 2; k++) {
        if (g[k]) {
            FN(0x568984, void, u32, u32, u32, int)(lay, anim, g[k], 0); /* unbind */
        }
    }
}

/* The message palette: Script/CTR_GardenPlus.msbp's CLR1, read straight from the loaded file by the message
   library; during a chat all but Default are white = the chat's orange. The loaded file: message system 0x95deac
   +8 = its project resource, +0x114 = the file data. */
#define MSG_SYSTEM 0x95deacu
#define PAL_MAX 8
PORT_VAR(u32, ai_pal); /* the palette while it is whitened (0 = stock colours) */
#define ai_pal (v_ai_pal.get())
PORT_VAR(u32, ai_pal_n);
#define ai_pal_n (v_ai_pal_n.get())
PORT_VAR(u32[PAL_MAX], ai_pal_saved);
#define ai_pal_saved (v_ai_pal_saved.get())

u32 msg_palette(u32* n) {
    u32 res = U32(MSG_SYSTEM + 8);
    if (!res) {
        return 0;
    }
    u32 d = U32(res + 0x114);
    if (!d || U32(d) != 0x5067734d || U32(d + 4) != 0x6e426a72) {
        return 0; /* "MsgPrjBn" */
    }
    u32 nsec = *P<u16>(d + 0xe), off = 0x20;
    for (u32 i = 0; i < nsec && i < 16; i++) {
        if (U32(d + off) == 0x31524c43) { /* "CLR1": count, RGBA... */
            *n = U32(d + off + 16);
            return d + off + 20;
        }
        off = (off + 16 + U32(d + off + 4) + 15) & ~15u;
    }
    return 0;
}

void chat_palette(int on) {
    if (on && !ai_pal) {
        u32 n = 0, p = msg_palette(&n);
        if (!p || n < 2 || n > PAL_MAX) {
            return;
        }
        for (u32 i = 0; i < n; i++) {
            ai_pal_saved[i] = U32(p + 4 * i);
            if (i) {
                U32(p + 4 * i) = 0xffffffffu;
            }
        }
        ai_pal = p;
        ai_pal_n = n;
    } else if (!on && ai_pal) {
        for (u32 i = 1; i < ai_pal_n; i++) {
            U32(ai_pal + 4 * i) = ai_pal_saved[i];
        }
        ai_pal = 0;
    }
}

/* start.S win_color_stub (0x602570, bl 0x6e59c0): a message starts and its window gets the colour frame for its
   speaker. Our windows (main.c win_color) and the AI chat (frame 7: Claude colours, text included) override it;
   the first message after a chat puts the stock text colours and palette back. */
BLOB_VAR(int, win_color); /* kiss.c */
#define win_color (v_win_color.get())
void c_win_color(u32 win, int frame) {
    int plain = ai_look == 3; /* a callback line: the stock window, the palette whitened */
    int chat = ai_look != 0 && !plain;
    if (ai_look == 2) {
        ai_look = 0;
    }
    if (win_color >= 0) {
        frame = win_color;
    }
    if (chat) {
        frame = AI_FRAME;
    }
    FN(0x6e59c0, void, u32, int)(win, frame);
    if (chat || (ai_tinted && win == ai_tinted)) {
        tint_text(win, frame);
        ai_tinted = chat ? win : 0;
    }
    chat_palette(chat || plain);
}

} // namespace

/* The talk window's reset (native/villager_chat.cpp TalkReset): a callback cut short leaves nothing behind (only
   once a page of it was up: a reset before that may be its own talk starting) */
void AiCallbackTalkOver(Ctx* c) {
    if (!ai_cb_shown) {
        return;
    }
    ai_cb_shown = 0;
    ai_cb_left = 0;
    Ctx* const before = cur;
    cur = c;
    if (ai_look == 3) {
        ai_look = 0;
    }
    if (ai_cb && !ai_npc) {
        lend_back();
    }
    ai_cb = 0;
    cur = before;
}

int PostLetter(P<u8> v, const char* greeting, int namepos, const char* body, const u16* sign) {
    AiLetter l{};
    l.vid = v ? *P<u16>(v + 0x2c) : 0;
    l.namepos = static_cast<u32>(namepos);
    for (int i = 0; greeting[i] && i < 32; i++) {
        l.greeting[i] = static_cast<u16>(static_cast<u8>(greeting[i]));
    }
    for (int i = 0; body[i] && i < 192; i++) {
        l.body[i] = static_cast<u16>(static_cast<u8>(body[i]));
    }
    for (int i = 0; sign[i] && i < 32; i++) {
        l.sign[i] = sign[i];
    }
    return v ? ai_post(v, l) : 0;
}

bool InstallAichat() {
    return InstallFile("aichat", {{"letter_tick", ENTRY(letter_tick)},
                                  {"r_held", ENTRY(r_held)},
                                  {"ai_approach_pick", ENTRY(ai_approach_pick)},
                                  {"ai_letter_now", ENTRY(ai_letter_now)},
                                  {"ai_emote_tick", ENTRY(ai_emote_tick)},
                                  {"ai_approach_begin", ENTRY(ai_approach_begin)},
                                  {"ai_approach_end", ENTRY(ai_approach_end)},
                                  {"ai_chat_drop", ENTRY(ai_chat_drop)},
                                  {"ai_talkflow", ENTRY(ai_talkflow)},
                                  {"ai_callback_flow", ENTRY(ai_callback_flow)},
                                  {"c_letter_in", ENTRY(c_letter_in)},
                                  {"ai_branch", ENTRY(ai_branch)},
                                  {"c_flow_event", ENTRY(c_flow_event)},
                                  {"c_win_color", ENTRY(c_win_color)}});
}

} // namespace Native::Port
