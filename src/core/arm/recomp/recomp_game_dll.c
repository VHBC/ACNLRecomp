/* The rest of acnl_game.dll (recomp_game.h): built by the player's computer with gen_all.py's output and the stamp
   the builder writes (recomp_stamp.c), compiled with RECOMP_DLL and linked with nothing but compiler-rt's builtins
   (-nostdlib): the few C library functions the generated code can need are here. */
#include "recomp_game.h"
#include <emmintrin.h>

RecompRuntime recomp_rt;

typedef void (*RecompFn)(Ctx *);
struct RecompEntry { u32 addr, sum, run_first, run_count; RecompFn fn; };
struct RecompRun { u32 start, words; };
struct RecompModule { const char *name; u32 vbase, code_offset, code_size, first, count; };
struct RecompHook { const char *name; u32 addr; void (**slot)(Ctx *); void (*orig)(Ctx *); };
struct RecompAt { const char *name; u32 addr; void (**slot)(Ctx *); };
struct RecompWord { const char *name; u32 addr, stock; };
struct RecompSymbol { const char *name; u32 addr; };
struct RecompPatch { u32 addr, size; const u8 *stock, *data; };

extern const struct RecompEntry recomp_entries[];
extern const u32 recomp_entry_count;
extern const struct RecompRun recomp_runs[];
extern u8 *const recomp_okp[];
extern const struct RecompModule recomp_modules[];
extern const u32 recomp_module_count;
extern const u32 recomp_mod_debug_flag[2];
extern u32 recomp_mod_base[];
extern const struct RecompPatch recomp_patches[];
extern const u32 recomp_patch_count;
extern const struct RecompHook recomp_hooks[];
extern const u32 recomp_hook_count;
extern const struct RecompAt recomp_ats[];
extern const u32 recomp_at_count;
extern const struct RecompWord recomp_words[];
extern const u32 recomp_word_count;
extern const struct RecompSymbol recomp_symbols[];
extern const u32 recomp_symbol_count;
extern const char recomp_stamp[];

static RecompGameTables tables;

__declspec(dllexport) const RecompGameTables *recomp_game_open(const RecompRuntime *rt) {
    if (!rt || rt->version != RECOMP_RUNTIME_VERSION || rt->size != sizeof(RecompRuntime)) {
        return 0;
    }
    recomp_rt = *rt;
    tables.version = RECOMP_GAME_VERSION;
    tables.size = sizeof(RecompGameTables);
    tables.stamp = recomp_stamp;
    tables.entries = recomp_entries;
    tables.entry_count = &recomp_entry_count;
    tables.runs = recomp_runs;
    tables.okp = recomp_okp;
    tables.modules = recomp_modules;
    tables.module_count = &recomp_module_count;
    tables.mod_debug_flag = recomp_mod_debug_flag;
    tables.mod_base = recomp_mod_base;
    tables.patches = recomp_patches;
    tables.patch_count = &recomp_patch_count;
    tables.hooks = recomp_hooks;
    tables.hook_count = &recomp_hook_count;
    tables.ats = recomp_ats;
    tables.at_count = &recomp_at_count;
    tables.words = recomp_words;
    tables.word_count = &recomp_word_count;
    tables.symbols = recomp_symbols;
    tables.symbol_count = &recomp_symbol_count;
    return &tables;
}

/* the library's entry point (no C runtime to start) */
int __stdcall recomp_game_entry(void *module, unsigned reason, void *reserved) {
    (void)module; (void)reason; (void)reserved;
    return 1;
}

/* what the compiler may call for the generated code */
double sqrt(double x) { return _mm_cvtsd_f64(_mm_sqrt_sd(_mm_set_sd(x), _mm_set_sd(x))); }
float sqrtf(float x) { return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(x))); }
void *memcpy(void *d, const void *s, size_t n) {
    void *r = d;
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
    return r;
}
void *memmove(void *d, const void *s, size_t n) {
    unsigned char *dp = (unsigned char *)d;
    const unsigned char *sp = (const unsigned char *)s;
    if (dp <= sp || dp >= sp + n) {
        return memcpy(d, s, n);
    }
    dp += n - 1; sp += n - 1;
    __asm__ volatile("std; rep movsb; cld" : "+D"(dp), "+S"(sp), "+c"(n) : : "memory");
    return d;
}
void *memset(void *d, int v, size_t n) {
    void *r = d;
    __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(v) : "memory");
    return r;
}
__attribute__((no_builtin)) int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *x = (const unsigned char *)a, *y = (const unsigned char *)b;
    for (; n; n--, x++, y++) {
        if (*x != *y) {
            return *x - *y;
        }
    }
    return 0;
}
