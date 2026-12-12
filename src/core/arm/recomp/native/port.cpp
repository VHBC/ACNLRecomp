// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// What the ported files of the mod's C code stand on (port.h).

#include <cstdlib>
#include <fstream>
#include <set>
#include <string>
#include <unordered_map>
#include "common/file_util.h"
#include "common/logging/log.h"
#include "core/arm/recomp/native/port_game.h"
#include "core/core.h"
#include "core/arm/recomp/os/os_mem.h"

namespace Native::Port {

Ctx* cur = nullptr;
u32 epoch = 1;

namespace {

std::unordered_map<std::string, u32> sym_cache;
std::unordered_map<std::string, u32> string_cache;
std::unordered_map<std::string, Fn> originals; // the C code's version of each replaced function

// The arena: the ported code's own memory in the game (port.h)
std::unique_ptr<u8[]> arena; // ARENA_SIZE bytes
u32 arena_used = 0;

std::set<std::string> OffList() {
    std::set<std::string> off;
    const auto add = [&off](const std::string& text) {
        std::string word;
        for (const char ch : text + " ") {
            if (ch == ' ' || ch == ',' || ch == '\n' || ch == '\r' || ch == '\t') {
                if (!word.empty()) {
                    off.insert(word);
                }
                word.clear();
            } else {
                word += ch;
            }
        }
    };
    if (const char* env = std::getenv("ACNL_NATIVE_OFF")) {
        add(env);
    }
    std::ifstream file(FileUtil::GetUserPath(FileUtil::UserPath::ConfigDir) + "native_off.txt");
    for (std::string line; std::getline(file, line);) {
        add(line.substr(0, line.find('#')));
    }
    return off;
}

} // namespace

// ---- the game's memory ----------------------------------------------------------------------------------------------

u8* Direct(u32 a, u32 n) {
    if (!cur || !cur->pages || n == 0) {
        return nullptr;
    }
    u8* const first = cur->pages[a >> 12];
    if (!first) {
        return nullptr;
    }
    const u32 last_page = (a + n - 1) >> 12;
    for (u32 page = (a >> 12) + 1; page <= last_page; page++) {
        if (cur->pages[page] != first + ((page - (a >> 12)) << 12)) {
            return nullptr;
        }
    }
    return first + (a & 0xfff);
}

void ReadBytes(u32 a, void* to, u32 n) {
    if (const u8* direct = Direct(a, n)) {
        std::memcpy(to, direct, n);
        return;
    }
    u8* out = static_cast<u8*>(to);
    for (u32 i = 0; i < n; i++) {
        out[i] = mem_r8(cur, a + i);
    }
}

void WriteBytes(u32 a, const void* from, u32 n) {
    if (u8* direct = Direct(a, n)) {
        std::memcpy(direct, from, n);
        return;
    }
    const u8* in = static_cast<const u8*>(from);
    for (u32 i = 0; i < n; i++) {
        mem_w8(cur, a + i, in[i]);
    }
}

// ---- calling the game -----------------------------------------------------------------------------------------------

void CallGuest(u32 addr, const u32* words, int nwords, const float* floats, int nfloats) {
    Ctx* const c = cur;
    const u32 lr = c->r[14], sp = c->r[13];
    const u32 extra = nwords > 4 ? static_cast<u32>(nwords - 4) : 0;
    const u32 call_sp = (sp - extra * 4) & ~7u; // the fifth argument on, at [sp]; sp 8-aligned at the call
    for (int i = 0; i < nwords; i++) {
        if (i < 4) {
            c->r[i] = words[i];
        } else {
            mem_w32(c, call_sp + static_cast<u32>(i - 4) * 4, words[i]);
        }
    }
    for (int i = 0; i < nfloats && i < 16; i++) {
        c->s.f[i] = floats[i];
    }
    c->r[13] = call_sp;
    rt_call(c, addr);
    c->r[13] = sp;
    c->r[14] = lr;
    cur = c; // (the game may have run other threads, and their ported functions, meanwhile)
}

// ---- the mod's own code and variables ---------------------------------------------------------------------------------

bool CCodeThere() {
    return false; // (the mod's C code is gone: every file of it is native, 2026-11-14)
}

u32 Sym(const char* name) {
    const auto it = sym_cache.find(name);
    if (it != sym_cache.end()) {
        return it->second;
    }
    const u32 addr = Symbol(name);
    if (!addr) {
        LOG_ERROR(Core_ARM11, "native port: the mod has no '{}'", name);
    }
    sym_cache.emplace(name, addr);
    return addr;
}

u8* GlobHost(u32 addr, u32 size) {
    if (addr < MODVAR_BASE || addr + size > ARENA_BASE + ARENA_SIZE) {
        LOG_CRITICAL(Core_ARM11, "native port: {:#x} (+{:#x}) is not one of the mod's variables", addr, size);
        static u8 nothing[0x10000]; // (keeps a mistake from writing somewhere it matters)
        return nothing;
    }
    return ArenaHost() + (addr - ARENA_BASE);
}

u8* ArenaHost() {
    auto& memory = Core::System::GetInstance().Memory();
    const auto table = memory.GetCurrentPageTable();
    // Made at a start's first use, and again at the next start (Play again): each start has a page table of its own,
    // which must show the arena too, and the mod's variables start over as on a first start
    if (!arena || (table && table->GetPointerArray()[ARENA_BASE >> 12] != arena.get())) {
        // a range the game leaves alone: above the shared pages at 0x1FF8xxxx, below the linear heap at 0x30000000
        arena = std::make_unique<u8[]>(ARENA_SIZE); // (zeroed)
        memory.MapMemoryRegion(*memory.GetCurrentPageTable(), ARENA_BASE, ARENA_SIZE, arena.get());
        arena_used = 0x10; // (nothing lives at the very start: a pointer to it is never mistaken for "none")
        LOG_INFO(Core_ARM11, "native port: {:#x} bytes of its own memory in the game at {:#x}", ARENA_SIZE, ARENA_BASE);
        ModVarsInit(arena.get()); // the mod's variables and tables, at their fixed places (port_modvars.cpp)
    }
    return arena.get();
}

u32 ArenaAlloc(u32 size) {
    ArenaHost();
    const u32 at = (arena_used + 15) & ~15u;
    if (at + size > MODVAR_BASE - ARENA_BASE) { // (the mod's variables above)
        LOG_CRITICAL(Core_ARM11, "native port: its memory in the game is full ({:#x} more asked for)", size);
        return ARENA_BASE + 0x10; // (wrong, but inside)
    }
    arena_used = at + size;
    return ARENA_BASE + at;
}

u32 GuestAddr(const void* host) {
    const u8* const p = static_cast<const u8*>(host);
    if (arena && p >= arena.get() && p < arena.get() + ARENA_SIZE) {
        return ARENA_BASE + static_cast<u32>(p - arena.get());
    }
    LOG_CRITICAL(Core_ARM11, "native port: a pointer handed to the game is not memory the game can reach");
    return 0;
}

u8* HostOf(u32 addr, u32 size) {
    if (addr >= ARENA_BASE && addr + size <= ARENA_BASE + ARENA_SIZE) {
        return ArenaHost() + (addr - ARENA_BASE);
    }
    return nullptr;
}

P<const char> GS(const char* text) {
    const auto it = string_cache.find(text);
    if (it != string_cache.end()) {
        return P<const char>(it->second);
    }
    const u32 len = static_cast<u32>(std::strlen(text)) + 1; // with its end
    const u32 at = ArenaAlloc(len);
    std::memcpy(ArenaHost() + (at - ARENA_BASE), text, len);
    string_cache.emplace(text, at);
    return P<const char>(at);
}

P<const u16> GS16(const char* text) {
    const std::string key = std::string("\x01") + text; /* (beside GS's: the same text twice, two kinds) */
    const auto it = string_cache.find(key);
    if (it != string_cache.end()) {
        return P<const u16>(it->second);
    }
    const u32 len = static_cast<u32>(std::strlen(text)) + 1;
    const u32 at = ArenaAlloc(len * 2);
    for (u32 i = 0; i < len; i++) {
        const u16 ch = static_cast<u8>(text[i]);
        std::memcpy(ArenaHost() + (at - ARENA_BASE) + 2 * i, &ch, 2);
    }
    string_cache.emplace(key, at);
    return P<const u16>(at);
}

std::string StrOf(P<const char> s, u32 max) {
    std::string out;
    for (u32 i = 0; s && i < max; i++) {
        const char ch = s[i];
        if (!ch) {
            break;
        }
        out += ch;
    }
    return out;
}

std::vector<const char*>& NeedList() {
    static std::vector<const char*> list; // (made on first use: the ported files' statics add to it before main)
    return list;
}

Needs::Needs(const char* name) {
    NeedList().push_back(name);
}

std::vector<std::string> MissingNames() {
    std::vector<std::string> missing;
    for (const char* name : NeedList()) {
        if (!Symbol(name)) {
            missing.emplace_back(name);
        }
    }
    return missing;
}

// ---- replacing the C code's functions ---------------------------------------------------------------------------------

bool InstallFile(const char* file, std::initializer_list<Entry> entries) {
    static const std::set<std::string> off = OffList();
    if (off.count("all") || off.count(file)) {
        LOG_INFO(Core_ARM11, "native port: {} switched off (the mod's own code runs)", file);
        return false;
    }
    for (const Entry& e : entries) {
        if (!Has(e.name)) {
            LOG_INFO(Core_ARM11, "native port: {} not used (this build has no {} to replace)", file, e.name);
            return false;
        }
    }
    for (const Entry& e : entries) {
        Fn original = nullptr;
        Hook(e.name, e.fn, &original);
        originals[e.name] = original;
    }
    LOG_INFO(Core_ARM11, "native port: {} installed ({} functions)", file, entries.size());
    return true;
}

u32 CallOriginal(const char* name, std::initializer_list<u32> words) {
    const auto it = originals.find(name);
    if (it == originals.end() || !it->second) {
        LOG_ERROR(Core_ARM11, "native port: no original of {}", name);
        return 0;
    }
    Ctx* const c = cur;
    const u32 lr = c->r[14], pc = c->r[15], sp = c->r[13];
    const u32 extra = words.size() > 4 ? static_cast<u32>(words.size()) - 4 : 0;
    const u32 call_sp = (sp - extra * 4) & ~7u;
    u32 i = 0;
    for (const u32 w : words) {
        if (i < 4) {
            c->r[i] = w;
        } else {
            mem_w32(c, call_sp + (i - 4) * 4, w);
        }
        i++;
    }
    c->r[13] = call_sp;
    it->second(c); // (a translated function returns here when the code returns to its caller)
    c->r[13] = sp;
    c->r[14] = lr;
    c->r[15] = pc;
    cur = c;
    return c->r[0];
}

void InstallAll() {
    const std::vector<std::string> missing = MissingNames();
    for (const std::string& name : missing) {
        LOG_CRITICAL(Core_ARM11, "native port: the mod has no '{}', which a ported file uses", name);
    }
    LOG_INFO(Core_ARM11, "native port: {} names of the mod's code used, {} missing", NeedList().size(), missing.size());
    InstallBalloon();
    InstallUnder();
    InstallFtrVram();
    InstallFpCam();
    InstallAnim();
    InstallWear();
    InstallFish();
    InstallBuy();
    InstallLooks();
    InstallFriend();
    InstallOutdoor();
    InstallPotting();
    InstallSellbox();
    InstallLayer1();
    InstallVui();
    InstallCave();
    InstallDesign();
    InstallStones();
    InstallVillagers();
    InstallDpages();
    InstallItems();
    InstallAichat();
    InstallKiss();
    InstallInteract();
    InstallPet();
    InstallMain();
}

void Reset() {
    string_cache.clear();
    arena.reset(); // (the old game's memory map went with it)
    arena_used = 0;
    epoch++;
    cur = nullptr;
}

// ---- self-test --------------------------------------------------------------------------------------------------------

namespace {

struct TestStruct {
    u8 b;
    u16 h;
    u32 w;
    P<u8> p;
    float f;
    u8 tail[3];
};
static_assert(sizeof(TestStruct) == 20 && offsetof(TestStruct, h) == 2 && offsetof(TestStruct, w) == 4 &&
              offsetof(TestStruct, p) == 8 && offsetof(TestStruct, f) == 12);

int test_sum(int a, P<u8> b, s16 c, u8 d, int e, u32 f) {
    return a + static_cast<int>(b.a) + c + d + e * 16 + static_cast<int>(f) * 256;
}
float test_mix(float a, int x, float b) {
    return a - b + static_cast<float>(x);
}

int SelfTest(Ctx* c) {
    Ctx* const before = cur;
    cur = c;
    int failed = 0;
    const auto check = [&failed](bool ok, const char* what) {
        if (!ok) {
            failed++;
            LOG_ERROR(Core_ARM11, "native port: self-test FAILED: {}", what);
        }
    };
    const u32 sp = c->r[13];
    {
        // numbers and pointers in the game's memory
        Local<u32[4]> x;
        check(x.a < sp && (x.a & 7) == 0 && c->r[13] == x.a, "a local is below the game's stack pointer, aligned");
        x[0] = 0x12345678;
        check(mem_r32(c, x.a) == 0x12345678 && x[0] == 0x12345678u, "write and read a word");
        x[1] |= 0xff;
        x[1] += 1;
        check(mem_r32(c, x.a + 4) == 0x100, "compound assignment");
        x[2] = x[0];
        check(x[2]++ == 0x12345678u && ++x[2] == 0x1234567au && mem_r32(c, x.a + 8) == 0x1234567a, "++");
        P<u8> bytes = P<u8>(P<u32>(x));
        check(bytes[0] == 0x78 && bytes[3] == 0x12 && *(bytes + 1) == 0x56, "bytes of a word, low first");
        P<u16> halves = P<u16>(bytes);
        halves[1] = 0xbeef;
        check(x[0] == 0xbeef5678u, "write a half word");
        P<P<u32>> pp = P<P<u32>>(P<u32>(x) + 3);
        *pp = P<u32>(x);
        check(mem_r32(c, x.a + 12) == x.a && **pp == 0xbeef5678u && (*pp)[1] == 0x100u && *pp, "a pointer in memory");
        check(P<u32>(x) + 2 - P<u32>(x) == 2 && (P<u32>(x) + 1).a == x.a + 4 && P<void>(x) + 1 == P<void>(x.a + 1),
              "pointer arithmetic");
        P<u32> none = 0;
        check(!none && none == 0 && P<u32>(x) != none, "the null pointer");
    }
    check(c->r[13] == sp, "the stack pointer is back after a local");
    {
        // a struct, through the memory itself and through a copy
        Local<TestStruct> s;
        s->b = 7;
        s->h = 0x1234;
        s->w += 5;
        s->p = P<u8>(0x28000000);
        s->f = 1.5f;
        s->tail[2] = 9;
        check(mem_r8(c, s.a) == 7 && mem_r16(c, s.a + 2) == 0x1234 && mem_r32(c, s.a + 4) == 5 &&
                  mem_r32(c, s.a + 8) == 0x28000000 && mem_r32(c, s.a + 12) == 0x3fc00000 && mem_r8(c, s.a + 18) == 9,
              "struct fields land where the game has them");
        check(Direct(s.a, sizeof(TestStruct)) != nullptr, "the game's stack is plain memory");
        TestStruct copy = *P<TestStruct>(s);
        check(copy.h == 0x1234 && copy.f == 1.5f, "a struct read whole");
        u8 raw[sizeof(TestStruct)];
        ReadBytes(s.a, raw, sizeof raw);
        raw[0] = 8;
        WriteBytes(s.a, raw, sizeof raw);
        check(s->b == 8, "bytes read and written");
    }
    {
        // calling the game: six words (two on its stack), then floats. The code is written on the game's stack and
        // run by the emulator's own ARM core.
        Local<u32[10]> code; // (the second function after the first: the emulator keeps what it has translated)
        const u32 sum[8] = {0xE0800001, 0xE0800002, 0xE0800003, 0xE59D1000, // add r0,r1; r2; r3; ldr r1,[sp]
                            0xE0800201, 0xE59D1004, 0xE0800401, 0xE12FFF1E}; // +r1<<4; ldr [sp,4]; +r1<<8; bx lr
        for (int i = 0; i < 8; i++) {
            code[i] = sum[i];
        }
        const int got = FN(code.a, int, int, P<u8>, s16, u8, int, u32)(1, P<u8>(2), -3, 200, 5, 6);
        check(got == 1 + 2 - 3 + 200 + 5 * 16 + 6 * 256, "a call with six arguments");
        check(cur == c && c->r[13] == code.a, "the stack pointer and thread are back after a call");
        code[8] = 0xEE300A60; // vsub.f32 s0, s0, s1
        code[9] = 0xE12FFF1E; // bx lr
        const float fgot = FN(code.a + 32, float, float, int, float)(10.0f, 99, 2.5f);
        check(fgot == 7.5f, "a call with floats");
    }
    {
        // a replaced function gets its arguments as the game gives them
        Ctx kept = *c;
        Local<u32[2]> stack;
        stack[0] = 5;
        stack[1] = 6;
        c->r[0] = 1;
        c->r[1] = 2;
        c->r[2] = 0xfffffffd; // -3 as a word
        c->r[3] = 200;
        c->r[14] = 0x1234;
        EntryOf<&test_sum>::Run(c);
        check(c->r[0] == static_cast<u32>(1 + 2 - 3 + 200 + 5 * 16 + 6 * 256) && c->r[15] == 0x1234, "a replacement's arguments");
        c->s.f[0] = 10.0f;
        c->s.f[1] = 2.5f;
        c->r[0] = 99;
        EntryOf<&test_mix>::Run(c);
        check(c->s.f[0] == 106.5f, "a replacement's floats");
        for (int i = 0; i < 16; i++) {
            c->r[i] = kept.r[i];
        }
        std::memcpy(&c->s, &kept.s, sizeof c->s);
    }
    check(c->r[13] == sp, "the stack pointer is as it was");
    // the mod's own memory and names
    const u32 debug_on = Sym("debug_on");
    check(debug_on >= MODVAR_BASE && debug_on < ARENA_BASE + ARENA_SIZE, "the mod's names are known");
    check(Symbol("main_choose") >= 0xAF9000 && Symbol("main_choose") < 0xB00000, "the mod's functions have addresses");
    check(mem_r32(c, Sym("PG_MAIN") + 12) == Symbol("main_label") && StrOf(P<const char>(mem_r32(c, Sym("PG_MAIN")))) ==
              "Vins Additions debug menu", "the debug menu's pages are built");
    if (debug_on) {
        int& flag = Glob<int>("debug_on");
        check(static_cast<u32>(flag) == mem_r32(c, debug_on) && GuestOf(&flag).a == debug_on, "a variable of the mod");
    }
    const P<const char> text = GS("Npc/Custom");
    check(text.a >= ARENA_BASE && text[0] == 'N' && text[10] == 0 && GS("Npc/Custom") == text &&
              StrOf(text) == "Npc/Custom" && mem_r8(c, text.a + 4) == 'C',
          "a string constant the game can read");
    static PortVar<u32[4]> v_test{[](u32 (&v)[4]) { v[1] = 7; }};
    u32(&tv)[4] = v_test.get();
    tv[2] = 0xabcdef01;
    const u32 ta = GuestOf(&tv[0]).a;
    check(ta >= ARENA_BASE && (ta & 15) == 0 && mem_r32(c, ta + 4) == 7 && mem_r32(c, ta + 8) == 0xabcdef01 &&
              HostOf(ta, 16) == reinterpret_cast<u8*>(&tv[0]) && Direct(ta, 16) == HostOf(ta, 16),
          "a variable of the ported code's own, in the game's reach");
    mem_w32(c, ta + 12, 0x55aa55aa);
    check(tv[3] == 0x55aa55aa, "... written by the game, read here");
    check(village() == 0 || village() == 1, "a game function");
    check(MissingNames().empty(), "every name of the mod's code the ported files use is there");
    cur = before;
    return failed;
}

} // namespace

void FrameTick(Ctx* c) {
    static const bool testing = std::getenv("ACNL_PORT_SELFTEST") != nullptr;
    static u32 frames = 0;
    if (!testing) {
        return;
    }
    frames++;
    if (frames == 1) {
        const int failed = SelfTest(c) + TestPet() + TestKiss() + TestHug() + TestCheek();
        if (failed) {
            LOG_ERROR(Core_ARM11, "native port: self-test: {} FAILED", failed);
        } else {
            LOG_INFO(Core_ARM11, "native port: self-test passed ({:#x} of {:#x} bytes of its own memory in use)", arena_used, MODVAR_BASE - ARENA_BASE);
        }
    } else if (frames == 240) {
        // the ported files against the C code they replace, where a function only works something out (later: the
        // game has its data loaded by now). The PC build of the mod has that C code emptied out (its marker
        // vins_native_only): nothing to compare with then.
        if (!CCodeThere()) {
            LOG_INFO(Core_ARM11, "native port: the mod's C code is emptied out (native only): no comparisons");
            return;
        }
        Ctx* const before = cur;
        cur = c;
        const int failed = TestBalloon() + TestWear() + TestFpCam() + TestLooks() + TestFish() + TestSellbox() +
                           TestFriend() + TestVui() + TestVillagers() +
                           TestDpages() + TestItems();
        cur = before;
        if (failed) {
            LOG_ERROR(Core_ARM11, "native port: ported files against the C code: {} FAILED", failed);
        } else {
            LOG_INFO(Core_ARM11, "native port: ported files agree with the C code");
        }
    }
}

} // namespace Native::Port
