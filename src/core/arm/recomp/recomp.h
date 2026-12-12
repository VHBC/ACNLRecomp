/* What recompiled ARM11 code needs: the guest CPU state and the operations it is written in.
   One Ctx per guest thread. A recompiled function works on r0-r15 and the flags in locals and writes them back to the
   Ctx around everything that leaves it (calls, returns, svc, yields), because the kernel and the other side read and
   write a stopped thread's state there. Memory and everything that leaves the CPU (svc, coprocessor, calls into code that was
   not translated) go through the runtime functions declared at the end, which the host (the test harness, later
   AzaharPlus) provides. */
#ifndef RECOMP_H
#define RECOMP_H
#include <stdint.h>
#include <string.h>

typedef uint8_t u8;   typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t s8;    typedef int16_t s16;  typedef int32_t s32;  typedef int64_t s64;

typedef struct Ctx {
    u32 r[16];
    u32 n, z, c, v, q;                      /* flags, each 0 or 1 */
    u32 ge;                                 /* GE[3:0] */
    union { u32 u[32]; float f[32]; u64 x[16]; double d[16]; } s;   /* VFPv2: s0-s31 = d0-d15 */
    u32 fpscr;                              /* with its N Z C V in bits 31-28 */
    u32 tls;                                /* CP15 c13 c0 3, TPIDRURO */
    u32 excl_addr, excl_valid;              /* the local exclusive monitor */
    void *host;
    s64 ticks;                              /* what is left of the time slice; the code takes its length off as it runs */
    u8 **pages;                             /* the guest page table: host pointer per 4 KB page, null for the slow path */
} Ctx;

/* ---- provided by the host ---- */
/* The host's functions as a table: how the game's code reaches them when it is a library of its own (RECOMP_DLL,
   acnl_game.dll, which the player's computer builds from their own copy of the game: recomp_game.h). Built into the
   program instead, the game's code calls them directly. */
typedef struct RecompRuntime {
    u32 version, size;                      /* RECOMP_RUNTIME_VERSION, sizeof (RecompRuntime) */
    u8  (*rt_mem_r8)(Ctx *c, u32 a);
    u16 (*rt_mem_r16)(Ctx *c, u32 a);
    u32 (*rt_mem_r32)(Ctx *c, u32 a);
    void (*rt_mem_w8)(Ctx *c, u32 a, u8 v);
    void (*rt_mem_w16)(Ctx *c, u32 a, u16 v);
    void (*rt_mem_w32)(Ctx *c, u32 a, u32 v);
    void (*rt_yield)(Ctx *c);
    void (*rt_svc)(Ctx *c, u32 imm, u32 pc);
    void (*rt_call)(Ctx *c, u32 target);
    void (*rt_jump)(Ctx *c, u32 target);
    void (*rt_jump_far)(Ctx *c, u32 target);
    void (*rt_unimpl)(Ctx *c, u32 pc, u32 word);
    u32 (*rt_cp15_read)(Ctx *c, u32 crn, u32 op1, u32 crm, u32 op2);
    void (*rt_cp15_write)(Ctx *c, u32 crn, u32 op1, u32 crm, u32 op2, u32 v);
} RecompRuntime;
#define RECOMP_RUNTIME_VERSION 1
#ifdef RECOMP_DLL
extern RecompRuntime recomp_rt;             /* (recomp_game_dll.c) */
#define rt_mem_r8 (recomp_rt.rt_mem_r8)
#define rt_mem_r16 (recomp_rt.rt_mem_r16)
#define rt_mem_r32 (recomp_rt.rt_mem_r32)
#define rt_mem_w8 (recomp_rt.rt_mem_w8)
#define rt_mem_w16 (recomp_rt.rt_mem_w16)
#define rt_mem_w32 (recomp_rt.rt_mem_w32)
#define rt_yield (recomp_rt.rt_yield)
#define rt_svc (recomp_rt.rt_svc)
#define rt_call (recomp_rt.rt_call)
#define rt_jump (recomp_rt.rt_jump)
#define rt_jump_far (recomp_rt.rt_jump_far)
#define rt_unimpl (recomp_rt.rt_unimpl)
#define rt_cp15_read (recomp_rt.rt_cp15_read)
#define rt_cp15_write (recomp_rt.rt_cp15_write)
#endif
#ifdef RECOMP_FASTMEM
/* RAM straight through the page table; anything else (MMIO, pages the GPU caches, unmapped) through the host's slow path */
#ifndef RECOMP_DLL
u8  rt_mem_r8(Ctx *c, u32 a);  u16 rt_mem_r16(Ctx *c, u32 a);  u32 rt_mem_r32(Ctx *c, u32 a);
void rt_mem_w8(Ctx *c, u32 a, u8 v);  void rt_mem_w16(Ctx *c, u32 a, u16 v);  void rt_mem_w32(Ctx *c, u32 a, u32 v);
#endif
#define FAST_R(T, n, slow) static inline T mem_r##n(Ctx *c, u32 a) { u8 *p = c->pages[a >> 12];     if (__builtin_expect(p && (a & 0xfff) <= 0x1000 - sizeof(T), 1)) { T v; memcpy(&v, p + (a & 0xfff), sizeof(T)); return v; } return slow(c, a); }
#define FAST_W(T, n, slow) static inline void mem_w##n(Ctx *c, u32 a, T v) { u8 *p = c->pages[a >> 12];     if (__builtin_expect(p && (a & 0xfff) <= 0x1000 - sizeof(T), 1)) { memcpy(p + (a & 0xfff), &v, sizeof(T)); return; } slow(c, a, v); }
FAST_R(u8, 8, rt_mem_r8) FAST_R(u16, 16, rt_mem_r16) FAST_R(u32, 32, rt_mem_r32)
FAST_W(u8, 8, rt_mem_w8) FAST_W(u16, 16, rt_mem_w16) FAST_W(u32, 32, rt_mem_w32)
static inline u64 mem_r64(Ctx *c, u32 a) { return (u64)mem_r32(c, a) | (u64)mem_r32(c, a + 4) << 32; }
static inline void mem_w64(Ctx *c, u32 a, u64 v) { mem_w32(c, a, (u32)v); mem_w32(c, a + 4, (u32)(v >> 32)); }
#else
u8  mem_r8(Ctx *c, u32 a);   u16 mem_r16(Ctx *c, u32 a);  u32 mem_r32(Ctx *c, u32 a);  u64 mem_r64(Ctx *c, u32 a);
void mem_w8(Ctx *c, u32 a, u8 v);  void mem_w16(Ctx *c, u32 a, u16 v);  void mem_w32(Ctx *c, u32 a, u32 v);
void mem_w64(Ctx *c, u32 a, u64 v);
#endif
#ifndef RECOMP_DLL
void rt_yield(Ctx *c);                                   /* the time slice is used up: let the host run its events */
void rt_svc(Ctx *c, u32 imm, u32 pc);                    /* pc: the svc's own address */
void rt_call(Ctx *c, u32 target);                        /* call code by address (bit 0: Thumb); returns when it returns */
void rt_jump(Ctx *c, u32 target);                        /* a jump out of the function by register: a tail call, or a
                                                            return (r15 = target) when it is a return address */
void rt_jump_far(Ctx *c, u32 target);                    /* a Thumb computed jump that left its function: a tail call,
                                                            logged (a switch discovery did not read) */
#endif
static inline void rt_hook(Ctx *c, void (*f)(Ctx *)) { f(c); }   /* hooks.txt "at": native code at one
                                                            instruction (armrecomp.py Fn.at_hook) */
#ifndef RECOMP_DLL
void rt_unimpl(Ctx *c, u32 pc, u32 word);                /* an instruction the recompiler could not translate */
u32  rt_cp15_read(Ctx *c, u32 crn, u32 op1, u32 crm, u32 op2);
void rt_cp15_write(Ctx *c, u32 crn, u32 op1, u32 crm, u32 op2, u32 v);
#endif

/* ---- flags ---- */
/* Recompiled functions keep the flags (and r0-r15) in locals fl_n fl_z fl_c fl_v (r0..r15), written back to the Ctx
   around calls and returns (armrecomp.py): these helpers work on the locals. */
#define NZ(x)  do { u32 _x = (x); fl_n = _x >> 31; fl_z = _x == 0; } while (0)
static inline u32 add_cf(u32 a, u32 b, u32 cin, u32 *n, u32 *z, u32 *cc, u32 *v) {   /* a + b + cin, setting N Z C V */
    u64 r = (u64)a + b + cin;
    u32 res = (u32)r;
    *n = res >> 31; *z = res == 0; *cc = (u32)(r >> 32);
    *v = ((~(a ^ b) & (a ^ res)) >> 31) & 1;
    return res;
}
#define add_c(c_, a, b, cin) add_cf((a), (b), (cin), &fl_n, &fl_z, &fl_c, &fl_v)
/* the locals to the Ctx and back (comma expressions, so they wrap a call: (RC_SPILL, f(c), RC_RELOAD)) */
#define RC_SPILL_F (c->n = fl_n, c->z = fl_z, c->c = fl_c, c->v = fl_v)
#define RC_RELOAD_F (fl_n = c->n, fl_z = c->z, fl_c = c->c, fl_v = c->v)
#define RC_SPILL (c->r[0] = r0, c->r[1] = r1, c->r[2] = r2, c->r[3] = r3, c->r[4] = r4, c->r[5] = r5, c->r[6] = r6, \
    c->r[7] = r7, c->r[8] = r8, c->r[9] = r9, c->r[10] = r10, c->r[11] = r11, c->r[12] = r12, c->r[13] = r13,         \
    c->r[14] = r14, c->r[15] = r15, RC_SPILL_F)
#define RC_RELOAD (r0 = c->r[0], r1 = c->r[1], r2 = c->r[2], r3 = c->r[3], r4 = c->r[4], r5 = c->r[5], r6 = c->r[6],   \
    r7 = c->r[7], r8 = c->r[8], r9 = c->r[9], r10 = c->r[10], r11 = c->r[11], r12 = c->r[12], r13 = c->r[13],         \
    r14 = c->r[14], r15 = c->r[15], RC_RELOAD_F)
#define SUB_C(a, b) add_c(c, (a), ~(u32)(b), 1)
#define SBC_C(a, b) add_c(c, (a), ~(u32)(b), fl_c)

/* ---- the barrel shifter: value, and the carry it shifts out (only kept when an S instruction asks) ---- */
static inline u32 lsl_c(u32 x, u32 n, u32 *co) {
    if (n == 0) return x;
    if (n < 32) { *co = (x >> (32 - n)) & 1; return x << n; }
    *co = n == 32 ? (x & 1) : 0; return 0;
}
static inline u32 lsr_c(u32 x, u32 n, u32 *co) {
    if (n == 0) return x;
    if (n < 32) { *co = (x >> (n - 1)) & 1; return x >> n; }
    *co = n == 32 ? (x >> 31) : 0; return 0;
}
static inline u32 asr_c(u32 x, u32 n, u32 *co) {
    if (n == 0) return x;
    if (n < 32) { *co = (x >> (n - 1)) & 1; return (u32)((s32)x >> n); }
    *co = x >> 31; return (u32)((s32)x >> 31);
}
static inline u32 ror_c(u32 x, u32 n, u32 *co) {          /* by register: n is Rs[7:0] */
    if (n == 0) return x;
    n &= 31;
    if (n == 0) { *co = x >> 31; return x; }
    u32 r = (x >> n) | (x << (32 - n));
    *co = r >> 31; return r;
}
static inline u32 rrx_c(u32 x, u32 cin, u32 *co) { *co = x & 1; return (x >> 1) | (cin << 31); }

/* ---- conditions ---- */
#define C_EQ (fl_z)
#define C_NE (!fl_z)
#define C_CS (fl_c)
#define C_CC (!fl_c)
#define C_MI (fl_n)
#define C_PL (!fl_n)
#define C_VS (fl_v)
#define C_VC (!fl_v)
#define C_HI (fl_c && !fl_z)
#define C_LS (!fl_c || fl_z)
#define C_GE (fl_n == fl_v)
#define C_LT (fl_n != fl_v)
#define C_GT (!fl_z && fl_n == fl_v)
#define C_LE (fl_z || fl_n != fl_v)

static inline u32 ror32(u32 x, u32 n) { n &= 31; return n ? (x >> n) | (x << (32 - n)) : x; }
static inline u32 clz32(u32 x) { return x ? (u32)__builtin_clz(x) : 32; }
static inline u32 sat_s(Ctx *c, s64 v, int bits) {        /* SSAT to a signed `bits`-bit range, setting Q */
    s64 hi = ((s64)1 << (bits - 1)) - 1, lo = -((s64)1 << (bits - 1));
    if (v > hi) { c->q = 1; return (u32)hi; }
    if (v < lo) { c->q = 1; return (u32)lo; }
    return (u32)v;
}
static inline u32 sat_u(Ctx *c, s64 v, int bits) {
    s64 hi = ((s64)1 << bits) - 1;
    if (v > hi) { c->q = 1; return (u32)hi; }
    if (v < 0) { c->q = 1; return 0; }
    return (u32)v;
}

/* ---- VFP helpers ---- */
#include <fenv.h>
/* host rounding follows FPSCR RMode (the 3DS default is toward zero); call after FPSCR changes and when a thread starts running */
#if defined(__x86_64__) || defined(_M_X64)
/* x86-64: compiled code does its float math in SSE, so only MXCSR's rounding bits matter; setting them directly is a few
   cycles (fesetround also programs the x87 unit, and MinGW's is slow: it was ~9% of the emulator thread), and they are
   only written when they change. FPSCR RMode 0 nearest, 1 up, 2 down, 3 zero = MXCSR RC 00, 10, 01, 11. */
#include <xmmintrin.h>
static inline void fpscr_apply(Ctx *c) {
    static const unsigned rc[4] = { 0x0000u, 0x4000u, 0x2000u, 0x6000u };
    unsigned want = rc[(c->fpscr >> 22) & 3], cur = _mm_getcsr();
    if ((cur & 0x6000u) != want) _mm_setcsr((cur & ~0x6000u) | want);
}
#elif defined(__aarch64__)
/* arm64: FPCR's RMode (bits 23-22) is encoded exactly like FPSCR's, so the 3DS's mode is copied straight across; FZ and DN
   stay in software (vin/vout below), as on x86-64. Written only when it changes. */
static inline void fpscr_apply(Ctx *c) {
    unsigned long long cur, want;
    __asm__ volatile("mrs %0, fpcr" : "=r"(cur));
    want = (cur & ~(3ull << 22)) | ((unsigned long long)((c->fpscr >> 22) & 3u) << 22);
    if (want != cur) __asm__ volatile("msr fpcr, %0" : : "r"(want) : "memory");
}
#else
static inline void fpscr_apply(Ctx *c) {
    static const int modes[4] = { FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO };
    if (fegetround() != modes[(c->fpscr >> 22) & 3]) fesetround(modes[(c->fpscr >> 22) & 3]);
}
#endif
/* The 3DS runs with FPSCR FZ (bit 24) and DN (bit 25) set: denormal inputs and results count as zero (keeping the sign), and
   every NaN result is the default NaN 0x7fc00000 (double 0x7ff8000000000000). */
static inline float vin_f(Ctx *c, float x) {
    u32 b; memcpy(&b, &x, 4);
    if ((c->fpscr & (1u << 24)) && (b & 0x7f800000u) == 0 && (b & 0x7fffffu)) { b &= 0x80000000u; memcpy(&x, &b, 4); }
    return x;
}
static inline float vout_f(Ctx *c, float x) {
    u32 b; memcpy(&b, &x, 4);
    if ((b & 0x7f800000u) == 0x7f800000u && (b & 0x7fffffu)) { if (c->fpscr & (1u << 25)) b = 0x7fc00000u; else b |= 0x400000u; }
    else if ((c->fpscr & (1u << 24)) && (b & 0x7f800000u) == 0 && (b & 0x7fffffu)) b &= 0x80000000u;
    memcpy(&x, &b, 4); return x;
}
static inline double vin_d(Ctx *c, double x) {
    u64 b; memcpy(&b, &x, 8);
    if ((c->fpscr & (1u << 24)) && (b & 0x7ff0000000000000ull) == 0 && (b & 0xfffffffffffffull)) { b &= 1ull << 63; memcpy(&x, &b, 8); }
    return x;
}
static inline double vout_d(Ctx *c, double x) {
    u64 b; memcpy(&b, &x, 8);
    if ((b & 0x7ff0000000000000ull) == 0x7ff0000000000000ull && (b & 0xfffffffffffffull)) {
        if (c->fpscr & (1u << 25)) b = 0x7ff8000000000000ull; else b |= 1ull << 51;
    } else if ((c->fpscr & (1u << 24)) && (b & 0x7ff0000000000000ull) == 0 && (b & 0xfffffffffffffull)) b &= 1ull << 63;
    memcpy(&x, &b, 8); return x;
}
#define VFP_CMP(a, b) do { double _a = (a), _b = (b); u32 _f; \
    if (_a != _a || _b != _b) _f = 0x3u; else if (_a == _b) _f = 0x6u; else if (_a < _b) _f = 0x8u; else _f = 0x2u; \
    c->fpscr = (c->fpscr & 0x0fffffffu) | (_f << 28); } while (0)
static inline u32 vfp_to_s32(Ctx *c, double x) {          /* round toward zero, saturating, NaN -> 0 */
    (void)c;
    if (x != x) return 0;
    if (x >= 2147483647.0) return 0x7fffffffu;
    if (x <= -2147483648.0) return 0x80000000u;
    return (u32)(s32)x;
}
static inline u32 vfp_to_u32(Ctx *c, double x) {
    (void)c;
    if (x != x || x <= 0.0) return 0;
    if (x >= 4294967295.0) return 0xffffffffu;
    return (u32)x;
}
static inline double vfp_round(Ctx *c, double x) {         /* by FPSCR RMode */
    switch ((c->fpscr >> 22) & 3) {
    case 0: return __builtin_rint(x);
    case 1: return __builtin_ceil(x);
    case 2: return __builtin_floor(x);
    default: return __builtin_trunc(x);
    }
}
static inline u32 vfp_to_s32_round(Ctx *c, double x) { return vfp_to_s32(c, vfp_round(c, x)); }
static inline u32 vfp_to_u32_round(Ctx *c, double x) { return vfp_to_u32(c, vfp_round(c, x)); }

/* ---- ARMv6 parallel add/subtract: kind 1 S, 2 Q, 3 SH, 5 U, 6 UQ, 7 UH; op 0 ADD16 1 ASX 2 SAX 3 SUB16 4 ADD8 7 SUB8 ---- */
static inline u32 par_addsub(Ctx *c, int kind, int op, u32 a, u32 b) {
    int is_signed = kind < 4, sat = (kind & 3) == 2, half = (kind & 3) == 3, ge = (kind & 3) == 1;
    u32 r = 0, g = 0;
    int lanes = op >= 4 ? 4 : 2, bits = op >= 4 ? 8 : 16;
    u32 mask = (1u << bits) - 1;
    for (int i = 0; i < lanes; i++) {
        int j = i;                                      /* which lane of b */
        int sub = 0;
        if (op == 1) { j = i ^ 1; sub = i == 0; }        /* ASX: lo = a.lo - b.hi, hi = a.hi + b.lo */
        else if (op == 2) { j = i ^ 1; sub = i == 1; }   /* SAX: lo = a.lo + b.hi, hi = a.hi - b.lo */
        else if (op == 3 || op == 7) sub = 1;
        s32 x, y;
        if (is_signed) {
            x = (s32)(a << (32 - bits * (i + 1))) >> (32 - bits);
            y = (s32)(b << (32 - bits * (j + 1))) >> (32 - bits);
        } else {
            x = (s32)((a >> (bits * i)) & mask);
            y = (s32)((b >> (bits * j)) & mask);
        }
        s32 v = sub ? x - y : x + y;
        if (half) v >>= 1;
        else if (sat) {
            s32 lo = is_signed ? -(1 << (bits - 1)) : 0, hi = is_signed ? (1 << (bits - 1)) - 1 : (s32)mask;
            if (v < lo) v = lo;
            if (v > hi) v = hi;
        }
        if (ge) {
            int set = is_signed ? v >= 0 : (sub ? x >= y : (u32)v > mask);
            if (set) g |= (bits == 16 ? 3u : 1u) << (bits == 16 ? 2 * i : i);
        }
        r |= ((u32)v & mask) << (bits * i);
    }
    if (ge) c->ge = g;
    return r;
}
static inline u32 sat16(Ctx *c, u32 x, int bits, int is_signed) {    /* SSAT16 / USAT16 */
    u32 r = 0;
    for (int i = 0; i < 2; i++) {
        s32 v = (s32)(s16)(u16)(x >> (16 * i));
        r |= ((is_signed ? sat_s(c, v, bits) : sat_u(c, v, bits)) & 0xffffu) << (16 * i);
    }
    return r;
}

/* ---- the exclusive monitor (one CPU: a reservation is an address) ---- */
static inline void ex_mark(Ctx *c, u32 a) { c->excl_addr = a; c->excl_valid = 1; }
static inline u32 ex_check(Ctx *c, u32 a) { u32 ok = c->excl_valid && c->excl_addr == a; c->excl_valid = 0; return ok; }

/* ---- CPSR as the kernel sees it ---- */
static inline u32 cpsr_get(Ctx *c) { return c->n << 31 | c->z << 30 | c->c << 29 | c->v << 28 | c->q << 27 | c->ge << 16 | 0x10; }
static inline void cpsr_set_flags(Ctx *c, u32 v, int all) {
    c->n = v >> 31; c->z = (v >> 30) & 1; c->c = (v >> 29) & 1; c->v = (v >> 28) & 1; c->q = (v >> 27) & 1;
    if (all) c->ge = (v >> 16) & 15;
}

#endif
