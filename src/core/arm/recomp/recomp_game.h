/* The game's recompiled code as a library of its own: acnl_game.dll.

   The recompiled game can't be handed out with the program (it is the game), so the program is built without it
   (CMake ACNL_GAME_DLL) and each player's computer makes the library from their own copy of the game (builder/:
   build_game.py reads the game file, runs recomp/gen_all.py and compiles the C with the clang that comes with it).

   The library has no imports and one export, recomp_game_open: the program hands it its functions (RecompRuntime,
   recomp.h) and gets back where the library's tables are (what recomp_table.c defines, the same tables a program
   with the game built in links to). Its stamp says which recompiler, hooks.txt and patches.txt it was made with;
   the program only takes a library whose stamp is the one it was built for (the hooks have to be where the
   program's native code expects them). */
#ifndef RECOMP_GAME_H
#define RECOMP_GAME_H
#include "recomp.h"

#define RECOMP_GAME_VERSION 1

typedef struct RecompGameTables {
    u32 version, size;                      /* RECOMP_GAME_VERSION, sizeof (RecompGameTables) */
    const char *stamp;                      /* (recomp_stamp.c, written by the builder) */
    const void *entries;                    /* RecompEntry[entry_count] */
    const u32 *entry_count;
    const void *runs;                       /* RecompRun[] */
    u8 *const *okp;
    const void *modules;                    /* RecompModule[module_count] */
    const u32 *module_count;
    const u32 *mod_debug_flag;              /* [2] */
    u32 *mod_base;                          /* [module_count] */
    const void *patches;                    /* RecompPatch[patch_count] */
    const u32 *patch_count;
    const void *hooks;                      /* RecompHook[hook_count] */
    const u32 *hook_count;
    const void *ats;                        /* RecompAt[at_count] */
    const u32 *at_count;
    const void *words;                      /* RecompWord[word_count] */
    const u32 *word_count;
    const void *symbols;                    /* RecompSymbol[symbol_count] */
    const u32 *symbol_count;
} RecompGameTables;

/* the library's export: null when the runtime table is not one it knows */
typedef const RecompGameTables *(*RecompGameOpenFn)(const RecompRuntime *rt);
#define RECOMP_GAME_OPEN "recomp_game_open"

#endif
