// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// The mod's variables, debug-menu page tables and pattern-option table: the program's own, in the arena at fixed places
// (MODVAR_BASE on). They were the C code's ("blob", loaded by the game at 0xAF9000 until 2026-11-14); this table was
// made from its last build once (sizes, starting values) and is the one place they live now. Native::Symbol(name) and
// the ported files' BLOB_VAR / Glob / Sym reach them by name. dopt_table and item_models sit first because the game's
// code points at them (recomp/patches.txt: 0x259ae4, 0x536090, 0x536640, 0x5371d0).

#include <cstring>
#include "common/logging/log.h"
#include "core/arm/recomp/native/native.h"
#include "core/arm/recomp/native/port.h"

namespace Native::Port {
namespace {

struct ModVar {
    const char* name;
    u32 offset, size;
    std::initializer_list<u8> init; // starting value (empty: zero)
};

const ModVar mod_vars[] = {
    {"dopt_table", 0x0, 0xf8, {}},
    {"item_models", 0x100, 0x8000, {}},
    {"cave_roar_id", 0x8100, 0x4, {0x86,0x07,0x00,0x01}},
    {"dsn_bg_kind", 0x8108, 0x4, {0x0a,0x00,0x00,0x00}},
    {"style_strength", 0x8110, 0x4, {0x3c,0x00,0x00,0x00}},
    {"fish_mark_n", 0x8118, 0x4, {0x02,0x00,0x00,0x00}},
    {"fish_aim_on", 0x8120, 0x4, {0x01,0x00,0x00,0x00}},
    {"fp_fov", 0x8128, 0x4, {0x1e,0x00,0x00,0x00}},
    {"hfps_ahead", 0x8130, 0x4, {0x32,0x00,0x00,0x00}},
    {"hfps_on", 0x8138, 0x4, {0x01,0x00,0x00,0x00}},
    {"custom_kind", 0x8140, 0x8, {0x2b,0x37,0x2b,0x37,0x00,0x00,0x00,0x00}},
    {"lean_cut", 0x8148, 0x4, {0x0c,0x00,0x00,0x00}},
    {"win_color", 0x8150, 0x4, {0xff,0xff,0xff,0xff}},
    {"debug_on", 0x8158, 0x4, {0x01,0x00,0x00,0x00}},
    {"music_vol", 0x8160, 0x4, {0x0a,0x00,0x00,0x00}},
    {"pv_mode", 0x8168, 0x4, {0x01,0x00,0x00,0x00}},
    {"pv_slide", 0x8170, 0x4, {0x14,0xae,0x47,0x3f}},
    {"pv_look", 0x8178, 0x4, {0x00,0x00,0x80,0x41}},
    {"pv_eye", 0x8180, 0x4, {0x00,0x00,0xf0,0x41}},
    {"pv_radius", 0x8188, 0x4, {0x00,0x00,0x2f,0x43}},
    {"pv_top", 0x8190, 0x4, {0x00,0x00,0x00,0x41}},
    {"pv_spacing", 0x8198, 0x4, {0x00,0x00,0x80,0x42}},
    {"pv_z", 0x81a0, 0x4, {0x00,0x00,0x80,0x43}},
    {"pv_y", 0x81a8, 0x4, {0x00,0x00,0xc8,0x43}},
    {"pv_x", 0x81b0, 0x4, {0x00,0x00,0x80,0x43}},
    {"sell_dy", 0x81b8, 0x4, {0xff,0xff,0xff,0xff}},
    {"sell_dx", 0x81c0, 0x4, {0xfe,0xff,0xff,0xff}},
    {"ai_came_talk", 0x81c8, 0x4, {}},
    {"ai_npc", 0x81d0, 0x4, {}},
    {"canim_shown", 0x81d8, 0x4, {}},
    {"canim_page", 0x81e0, 0x4, {}},
    {"canim_skipped", 0x81e8, 0x4, {}},
    {"canim_count", 0x81f0, 0x4, {}},
    {"dsn_bg_frame", 0x81f8, 0x4, {}},
    {"dsn_state", 0x8200, 0x4, {}},
    {"dsn_last_index", 0x8208, 0x4, {}},
    {"dsn_calls", 0x8210, 0x4, {}},
    {"dsn_presses", 0x8218, 0x4, {}},
    {"edit_paint", 0x8220, 0x4, {}},
    {"dsn_paints", 0x8228, 0x4, {}},
    {"mod_shop", 0x8230, 0x4, {}},
    {"dpage", 0x8238, 0x4, {}},
    {"fp_on", 0x8240, 0x4, {}},
    {"fr_count", 0x8248, 0x4, {}},
    {"fr_map", 0x8250, 0x6, {}},
    {"who_map", 0x8258, 0x6, {}},
    {"who_more", 0x8260, 0x4, {}},
    {"who_count", 0x8268, 0x4, {}},
    {"who_page", 0x8270, 0x4, {}},
    {"cv_result", 0x8278, 0x4, {}},
    {"cv_pick", 0x8280, 0x4, {}},
    {"cv_shown", 0x8288, 0x4, {}},
    {"cv_page", 0x8290, 0x4, {}},
    {"fr_slot", 0x8298, 0x4, {}},
    {"fr_page", 0x82a0, 0x4, {}},
    {"ftr_vram_b", 0x82a8, 0x4, {}},
    {"ftr_vram_spill_fail", 0x82b0, 0x4, {}},
    {"ftr_vram_spills", 0x82b8, 0x4, {}},
    {"pick_log", 0x82c0, 0x84, {}},
    {"shadow_full", 0x8348, 0x4, {}},
    {"json_scratch", 0x8350, 0x3000, {}},
    {"custom_bad", 0xb350, 0x4, {}},
    {"custom_found", 0xb358, 0x4, {}},
    {"walk_msg", 0xb360, 0x4, {}},
    {"walk_msg_vil", 0xb368, 0x4, {}},
    {"flow_block", 0xb370, 0x4, {}},
    {"interact_kiss", 0xb378, 0x4, {}},
    {"interact_vil", 0xb380, 0x4, {}},
    {"interact_npc", 0xb388, 0x4, {}},
    {"onoff_actor", 0xb390, 0x4, {}},
    {"L1GRID", 0xb398, 0x1400, {}},
    {"L1MAP", 0xc798, 0x5000, {}},
    {"paint_pending", 0x11798, 0x4, {}},
    {"cat_found", 0x117a0, 0x2e8, {}},
    {"cat_all", 0x11a88, 0x2e8, {}},
    {"cat_bits_ptr", 0x11d70, 0x4, {}},
    {"vins_cat_open", 0x11d78, 0x1, {}},
    {"results", 0x11d80, 0x7bc, {}},
    {"kbd_buf", 0x12540, 0x40, {}},
    {"vins", 0x12580, 0x4c, {}},
    {"pv_actor", 0x125d0, 0x18, {}},
    {"sell_paid", 0x125e8, 0x4, {}},
    {"cvil_bad", 0x125f0, 0x4, {}},
    {"cvil_count", 0x125f8, 0x4, {}},
    // the town furniture limit (ftr_limit.cpp, native.h FTR_*): the actor slot table the game's code points at
    // (patches.txt), the model banks' entries and map, the actor pool's map, the sound banks' entries and map, 256 more round shadows, the collision box list
    {"ftr_slots", 0x13000, 0x400, {}},
    {"ftr_banks", 0x13400, 0x1400, {}},
    {"ftr_bank_used", 0x14800, 0x20, {}},
    {"ftr_pool_used", 0x14820, 0x20, {}},
    {"ftr_snd_banks", 0x14840, 0x1400, {}},
    {"ftr_snd_used", 0x15c40, 0x20, {}},
    {"ftr_shadows", 0x15c60, 0x8c00, {}},
    {"ftr_shapes", 0x1e860, 0x808, {}},
};
static_assert(MODVAR_BASE + 0x13000 == FTR_SLOTS && MODVAR_BASE + 0x13400 == FTR_BANKS &&
              MODVAR_BASE + 0x14800 == FTR_BANK_USED && MODVAR_BASE + 0x14820 == FTR_POOL_USED &&
              MODVAR_BASE + 0x14840 == FTR_SND_BANKS && MODVAR_BASE + 0x15c40 == FTR_SND_USED &&
              MODVAR_BASE + 0x15c60 == FTR_SHADOWS && FTR_SHADOW_EXTRA * 0x8c == 0x8c00 &&
              MODVAR_BASE + 0x1e860 == FTR_SHAPES && 8 + FTR_SHAPE_MAX * 4 == 0x808 &&
              FTR_SLOT_MAX * 0x14 == 0x1400, "the furniture limit's tables (native.h)");

/// dopt_table: the pocket design screen's option handlers {fn, adj} by id (FUN_00259a4c reads them through the literal
/// 0x259ae4): the game's own (an address) or the mod's (a name: its native code, by its address of its own).
struct Opt {
    const char* name;
    u32 addr;
};
const Opt dopt[] = {
    {nullptr, 0x2570d0u}, {nullptr, 0x0u},
    {nullptr, 0x2596b8u}, {nullptr, 0x0u},
    {nullptr, 0x2594b0u}, {nullptr, 0x0u},
    {nullptr, 0x257d5cu}, {nullptr, 0x0u},
    {nullptr, 0x258c0cu}, {nullptr, 0x0u},
    {"opt_edit", 0}, {nullptr, 0x0u},
    {nullptr, 0x2574d8u}, {nullptr, 0x0u},
    {nullptr, 0x257644u}, {nullptr, 0x0u},
    {nullptr, 0x256ce0u}, {nullptr, 0x0u},
    {"opt_shape", 0}, {nullptr, 0x0u},
    {"opt_dress", 0}, {nullptr, 0x0u},
    {"opt_shirt", 0}, {nullptr, 0x0u},
    {"opt_hat", 0}, {nullptr, 0x0u},
    {"opt_styles", 0}, {nullptr, 0x0u},
    {"style_0", 0}, {nullptr, 0x0u},
    {"style_1", 0}, {nullptr, 0x0u},
    {"style_2", 0}, {nullptr, 0x0u},
    {"style_3", 0}, {nullptr, 0x0u},
    {"opt_styles2", 0}, {nullptr, 0x0u},
    {"style_4", 0}, {nullptr, 0x0u},
    {"shape_0", 0}, {nullptr, 0x0u},
    {"shape_1", 0}, {nullptr, 0x0u},
    {"shape_2", 0}, {nullptr, 0x0u},
    {"shape_3", 0}, {nullptr, 0x0u},
    {"shape_4", 0}, {nullptr, 0x0u},
    {"shape_5", 0}, {nullptr, 0x0u},
    {"shape_6", 0}, {nullptr, 0x0u},
    {"shape_7", 0}, {nullptr, 0x0u},
    {"shape_8", 0}, {nullptr, 0x0u},
    {"shape_9", 0}, {nullptr, 0x0u},
    {"style_5", 0}, {nullptr, 0x0u},
};

/// The debug menu's pages (vui_page_t: title, title_fn, count, label, choose, leave, value, adjust, enabled, tabs,
/// ntabs): built in the arena at each game start; the functions are the mod's (native), by name.
struct Page {
    const char* name;
    const char* title;
    const char* fn[8];
    const char* tabs;
    u32 ntabs;
};
const Page pages[] = {
    {"PG_ANIMS", nullptr, {"anims_title", "anims_count", "anims_label", "anims_choose", nullptr, nullptr, nullptr, nullptr}, nullptr, 0},
    {"PG_BELLS", "How many Bells?", {nullptr, "bells_count", "bells_label", "bells_choose", nullptr, nullptr, nullptr, nullptr}, nullptr, 0},
    {"PG_BOXES", "Sell box candidates", {nullptr, "boxes_count", "boxes_label", "boxes_choose", nullptr, nullptr, nullptr, nullptr}, nullptr, 0},
    {"PG_CAVESND", "Cave sounds (A plays / stops)", {nullptr, "cavesnd_count", "cavesnd_label", "cavesnd_choose", nullptr, nullptr, nullptr, nullptr}, nullptr, 0},
    {"PG_CHAT", "Villager chat (Claude)", {nullptr, "chat_count", "chat_label", "chat_choose", nullptr, nullptr, nullptr, nullptr}, nullptr, 0},
    {"PG_CUSTOM", "Your custom content", {nullptr, "custom_count", "custom_label", "custom_choose", nullptr, nullptr, nullptr, nullptr}, nullptr, 0},
    {"PG_FRIENDS", "Whose friendship? (200+ is best)", {nullptr, "residents", "friends_label", "friends_choose", nullptr, "friends_value", nullptr, nullptr}, nullptr, 0},
    {"PG_FRIEND_ONE", nullptr, {"one_title", "one_count", "levels_label", "one_choose", nullptr, nullptr, nullptr, nullptr}, nullptr, 0},
    {"PG_ITEMS", "Items and letters (debug)", {nullptr, "items_count", "items_label", "items_choose", nullptr, nullptr, nullptr, nullptr}, nullptr, 0},
    {"PG_LETTER", "Who writes you a letter?", {nullptr, "residents", "friends_label", "letter_choose", nullptr, nullptr, nullptr, nullptr}, nullptr, 0},
    {"PG_LOOKS", "Which part of your look?", {nullptr, "looks_count", "looks_label", "looks_choose", "looks_leave", nullptr, nullptr, nullptr}, nullptr, 0},
    {"PG_LOOK_STEP", nullptr, {"step_title", "step_count", "step_label", "step_choose", nullptr, nullptr, nullptr, nullptr}, nullptr, 0},
    {"PG_LOVE", "Relationships (debug)", {nullptr, "love_count", "love_label", "love_choose", nullptr, "love_value", nullptr, nullptr}, nullptr, 0},
    {"PG_LOVERS", "Partners (A switches)", {nullptr, "residents", "friends_label", "lovers_choose", nullptr, "lovers_value", nullptr, nullptr}, nullptr, 0},
    {"PG_MAIN", "Vins Additions debug menu", {nullptr, "main_count", "main_label", "main_choose", nullptr, nullptr, nullptr, nullptr}, nullptr, 0},
    {"PG_RES", "Residents (changes: go in and out)", {nullptr, "res_count", "res_label", "res_choose", nullptr, "res_value", nullptr, nullptr}, nullptr, 0},
    {"PG_RES_ADD", "Who moves in? (stand at their door)", {nullptr, "radd_count", "radd_label", "radd_choose", nullptr, "radd_value", nullptr, nullptr}, nullptr, 0},
    {"PG_RES_BYE", "Move out right now? (no goodbye)", {nullptr, "rbye_count", "rbye_label", "rbye_choose", nullptr, nullptr, nullptr, nullptr}, nullptr, 0},
    {"PG_RES_ONE", nullptr, {"rone_title", "rone_count", "rone_label", "rone_choose", nullptr, nullptr, nullptr, nullptr}, nullptr, 0},
    {"PG_SKIN", "Which skin tone?", {nullptr, "skin_count", "skin_label", "skin_choose", nullptr, nullptr, nullptr, nullptr}, nullptr, 0},
    {"PG_SOUNDS", "Island tour sounds (A plays)", {nullptr, "sounds_count", "sounds_label", "sounds_choose", nullptr, nullptr, nullptr, nullptr}, nullptr, 0},
    {"PG_SPEED", "How fast should you move?", {nullptr, "speed_count", "speed_label", "speed_choose", nullptr, nullptr, nullptr, nullptr}, nullptr, 0},
    {"PG_TOGGLES", "Switches (A flips, Left/Right)", {nullptr, "toggles_count", "toggles_label", "toggles_choose", nullptr, "toggles_value", "toggles_adjust", nullptr}, nullptr, 0},
    {"PG_UITEST", "UI test", {nullptr, "ut_none", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr}, "ut_tabs", 3},
    {"PG_UT_DEEP", "A deeper page", {nullptr, "utd_count", "utd_label", "utd_choose", nullptr, nullptr, nullptr, nullptr}, nullptr, 0},
    {"PG_UT_LIST", "Long list", {nullptr, "utl_count", "utl_label", "utl_choose", nullptr, "utl_value", nullptr, nullptr}, nullptr, 0},
    {"PG_UT_PAGES", "Pages", {nullptr, "utp_count", "utp_label", "utp_choose", nullptr, nullptr, nullptr, nullptr}, nullptr, 0},
    {"PG_UT_VALUES", "Values", {nullptr, "utv_count", "utv_label", "utv_choose", nullptr, "utv_value", "utv_adjust", "utv_enabled"}, nullptr, 0},
    {"PG_VILS", nullptr, {"vils_title", "vils_count", "vils_label", "vils_choose", nullptr, nullptr, nullptr, nullptr}, nullptr, 0},
    {"PG_WATERFALL", "Waterfall room", {nullptr, "waterfall_count", "waterfall_label", "waterfall_choose", nullptr, nullptr, nullptr, nullptr}, nullptr, 0},
    {"PG_WHERE", "Some can be shown in 3D. Where?", {nullptr, "where_count", "where_label", "where_choose", nullptr, nullptr, nullptr, nullptr}, nullptr, 0},
    {"PG_WHO", nullptr, {"who_title", "who_count_", "who_label", "who_choose", nullptr, nullptr, nullptr, nullptr}, nullptr, 0},
    {"PG_STATS", "Statistics: the museum", {nullptr, "stats_count", "stats_label", "stats_choose", nullptr, "stats_value", nullptr, nullptr}, nullptr, 0},
};
const char* const ut_tabs[] = {"PG_UT_VALUES", "PG_UT_LIST", "PG_UT_PAGES"};
constexpr u32 PAGES_BASE = 0x70000; // after the variables (MODVAR_BASE + this)

} // namespace

int mod_debug = -1;

u32 ModVarAddr(const char* name) {
    for (const ModVar& v : mod_vars) {
        if (std::strcmp(v.name, name) == 0) {
            return MODVAR_BASE + v.offset;
        }
    }
    if (std::strcmp(name, "ut_tabs") == 0) {
        return MODVAR_BASE + PAGES_BASE;
    }
    for (u32 i = 0; i < std::size(pages); i++) {
        if (std::strcmp(pages[i].name, name) == 0) {
            return MODVAR_BASE + PAGES_BASE + 0x10 + 44 * i;
        }
    }
    return 0;
}

u32 ModVarSize(const char* name) {
    for (const ModVar& v : mod_vars) {
        if (std::strcmp(v.name, name) == 0) {
            return v.size;
        }
    }
    return std::strcmp(name, "ut_tabs") == 0 ? 12 : ModVarAddr(name) ? 44 : 0;
}

void ModVarsInit(u8* arena) {
    u8* const base = arena + (MODVAR_BASE - ARENA_BASE);
    for (const ModVar& v : mod_vars) {
        std::memset(base + v.offset, 0, v.size);
        u32 i = 0;
        for (const u8 b : v.init) {
            base[v.offset + i++] = b;
        }
    }
    const auto put = [base](u32 off, u32 w) { std::memcpy(base + off, &w, 4); };
    if (mod_debug >= 0) { // the launcher's Debug switch
        put(ModVarAddr("debug_on") - MODVAR_BASE, static_cast<u32>(mod_debug));
    }
    for (u32 i = 0; i < std::size(dopt); i++) {
        put(i * 4, dopt[i].name ? Symbol(dopt[i].name) : dopt[i].addr);
    }
    for (u32 i = 0; i < std::size(ut_tabs); i++) {
        put(PAGES_BASE + 4 * i, ModVarAddr(ut_tabs[i]));
    }
    for (u32 i = 0; i < std::size(pages); i++) {
        const Page& p = pages[i];
        const u32 at = PAGES_BASE + 0x10 + 44 * i;
        put(at, p.title ? GS(p.title).a : 0);
        for (u32 k = 0; k < 8; k++) {
            put(at + 4 + 4 * k, p.fn[k] ? Symbol(p.fn[k]) : 0);
        }
        put(at + 36, p.tabs ? ModVarAddr(p.tabs) : 0);
        put(at + 40, p.ntabs);
    }
}

std::vector<std::string> ModFunctionsOfPages() {
    std::vector<std::string> names;
    for (const Page& p : pages) {
        for (const char* f : p.fn) {
            if (f) {
                names.emplace_back(f);
            }
        }
    }
    for (const Opt& o : dopt) {
        if (o.name) {
            names.emplace_back(o.name);
        }
    }
    return names;
}

} // namespace Native::Port
