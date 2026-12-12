/* No recompiled game in this build (CMake ACNL_RECOMP_GEN_DIR not set): ARM_Recomp finds nothing that matches and lets
   the JIT run everything. */
#include "recomp.h"
typedef void (*RecompFn)(Ctx *);
struct RecompEntry { u32 addr, sum, run_first, run_count; RecompFn fn; };
struct RecompRun { u32 start, words; };
static u8 ok_none;
u8 *const recomp_okp[1] = {&ok_none};
const u32 recomp_entry_count = 0;
const struct RecompRun recomp_runs[1] = {{0, 0}};
const struct RecompEntry recomp_entries[1] = {{0, 0, 0, 0, 0}};
struct RecompModule { const char *name; u32 vbase, code_offset, code_size, first, count; };
const u32 recomp_module_count = 0;
u32 recomp_mod_base[1];
const struct RecompModule recomp_modules[1] = {{"", 0, 0, 0, 0, 0}};
const u32 recomp_mod_debug_flag[2] = {0, 0};
struct RecompHook { const char *name; u32 addr; void (**slot)(Ctx *); void (*orig)(Ctx *); };
struct RecompSymbol { const char *name; u32 addr; };
const u32 recomp_hook_count = 0;
const struct RecompHook recomp_hooks[1] = {{"", 0, 0, 0}};
struct RecompAt { const char *name; u32 addr; void (**slot)(Ctx *); };
const u32 recomp_at_count = 0;
const struct RecompAt recomp_ats[1] = {{"", 0, 0}};
struct RecompWord { const char *name; u32 addr, stock; };
const u32 recomp_word_count = 0;
const struct RecompWord recomp_words[1] = {{"", 0, 0}};
const u32 recomp_symbol_count = 0;
const struct RecompSymbol recomp_symbols[1] = {{"", 0}};
struct RecompPatch { u32 addr, size; const u8 *stock, *data; };
const u32 recomp_patch_count = 0;
const struct RecompPatch recomp_patches[1] = {{0, 0, 0, 0}};
