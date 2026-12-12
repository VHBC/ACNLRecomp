// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <compare>
#include <concepts>
#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <string>
#include <tuple>
#include <vector>
#include <type_traits>
#include "core/arm/recomp/native/native.h"

/// The mod's C code (Vins Additions: blob/*.c, compiled for the 3DS and loaded into the game) done in the program's
/// own C++, a file at a time (the user's go-ahead, 2026-11-13). A ported file keeps the logic of its C file line for
/// line; what differs is how it reaches the game, which this header provides:
///
///   P<T>             a pointer into the game's memory (4 bytes, as the game stores one): *p, p[i], p->field, p + n
///   FN(addr, R, A..) a game function by address, called as the game calls it (words in r0-r3 and on its stack,
///                    floats in s0..)
///   Local<T>         a variable on the game's stack: what a ported function hands to the game by address
///   BLOB_VAR(T, x)   one of the mod's own variables, where the C code keeps it (the files not ported yet, and the
///                    mod's assembly, read the same one): a variable other files use
///   PORT_VAR(T, x)   a variable of the ported file's own (a C `static`), in memory the game can reach too, so its
///                    address may be handed to the game; all zero at each game start, like the C code's
///   GS("text")       a string constant where the game can read it
///   CB("name")       the address the game calls for a ported function that is a callback (the C code's own function
///                    of that name, replaced like any other)
///   ENTRY(fn)        the replacement for a function of the C code (recomp/hooks.txt, by its name): the arguments
///                    come out of the registers as the C signature says
///
/// The C code stays in the game and runs wherever a file is not ported or its port is switched off (a name in
/// <user>/config/native_off.txt or the environment variable ACNL_NATIVE_OFF: the file's name, or "all").
/// Rules that the compiler does not check:
///   - the address of a C++ local or static never goes to the game (use Local<T>, or the mod's own variable);
///   - a struct read with p->field must have the layout the 3DS build gives it: only fixed-size integers, floats,
///     arrays and P<T> members (static_assert its size).
namespace Native::Port {

/// The game thread a ported function runs on (set on the way in, and again after every call into the game).
extern Ctx* cur;

// ---- the game's memory ----------------------------------------------------------------------------------------------

/// [a, a + n) as the program's own memory, when it is plain RAM in one piece; null otherwise (a page the graphics
/// card caches, unmapped, or pieces that are not next to each other here): then it is read and written through the
/// emulator.
u8* Direct(u32 a, u32 n);
void ReadBytes(u32 a, void* to, u32 n);
void WriteBytes(u32 a, const void* from, u32 n);

template <class T>
T Load(u32 a) {
    T v;
    if constexpr (sizeof(T) == 1) {
        const u8 x = mem_r8(cur, a);
        std::memcpy(&v, &x, 1);
    } else if constexpr (sizeof(T) == 2) {
        const u16 x = mem_r16(cur, a);
        std::memcpy(&v, &x, 2);
    } else if constexpr (sizeof(T) == 4) {
        const u32 x = mem_r32(cur, a);
        std::memcpy(&v, &x, 4);
    } else {
        ReadBytes(a, &v, sizeof(T));
    }
    return v;
}

template <class T>
void Store(u32 a, const T& v) {
    if constexpr (sizeof(T) == 1) {
        u8 x;
        std::memcpy(&x, &v, 1);
        mem_w8(cur, a, x);
    } else if constexpr (sizeof(T) == 2) {
        u16 x;
        std::memcpy(&x, &v, 2);
        mem_w16(cur, a, x);
    } else if constexpr (sizeof(T) == 4) {
        u32 x;
        std::memcpy(&x, &v, 4);
        mem_w32(cur, a, x);
    } else {
        WriteBytes(a, &v, sizeof(T));
    }
}

// ---- P<T>: a pointer into the game's memory -------------------------------------------------------------------------

template <class T>
struct P;
template <class T>
struct Ref;
template <class T>
struct Hold;

template <class T>
struct IsP : std::false_type {};
template <class T>
struct IsP<P<T>> : std::true_type {};
template <class T>
concept Pointer = IsP<std::remove_cv_t<T>>::value;
/// What is read and written as a value: numbers, enums and pointers
template <class T>
concept Scalar = std::is_arithmetic_v<T> || std::is_enum_v<T> || Pointer<T>;

/// Only the constant 0 becomes a pointer by itself (as in C); any other number needs P<T>(number).
struct Null {
    consteval Null(int zero) {
        if (zero != 0) {
            throw "only 0 converts to a game pointer by itself";
        }
    }
};

template <class T>
constexpr u32 SizeOf = sizeof(T);
template <>
inline constexpr u32 SizeOf<void> = 1; // (pointer arithmetic on void* counts bytes, as GNU C has it)
template <>
inline constexpr u32 SizeOf<const void> = 1;

template <class T>
struct P {
    u32 a = 0;

    constexpr P() = default;
    constexpr P(Null) {}
    constexpr P(std::nullptr_t) {}
    constexpr explicit P(u32 addr) : a(addr) {}
    /// From another pointer type: by itself to and from void*, and to the const of the same type, as in C
    template <class U>
        requires(!std::same_as<U, T>)
    constexpr explicit(!(std::is_void_v<T> || std::is_void_v<U> || std::same_as<std::remove_const_t<T>, U>))
        P(P<U> o)
        : a(o.a) {}

    constexpr explicit operator bool() const {
        return a != 0;
    }
    constexpr explicit operator u32() const {
        return a;
    }
    friend constexpr bool operator==(P x, P y) {
        return x.a == y.a;
    }
    friend constexpr auto operator<=>(P x, P y) {
        return x.a <=> y.a;
    }

    constexpr P operator+(std::integral auto n) const {
        return P(a + static_cast<u32>(n) * SizeOf<T>);
    }
    constexpr P operator-(std::integral auto n) const {
        return P(a - static_cast<u32>(n) * SizeOf<T>);
    }
    constexpr s32 operator-(P o) const {
        return static_cast<s32>(a - o.a) / static_cast<s32>(SizeOf<T>);
    }
    constexpr P& operator+=(std::integral auto n) {
        a += static_cast<u32>(n) * SizeOf<T>;
        return *this;
    }
    constexpr P& operator-=(std::integral auto n) {
        a -= static_cast<u32>(n) * SizeOf<T>;
        return *this;
    }
    constexpr P& operator++() {
        a += SizeOf<T>;
        return *this;
    }
    constexpr P operator++(int) {
        const P old = *this;
        a += SizeOf<T>;
        return old;
    }
    constexpr P& operator--() {
        a -= SizeOf<T>;
        return *this;
    }
    constexpr P operator--(int) {
        const P old = *this;
        a -= SizeOf<T>;
        return old;
    }

    /// *p and p[i]: a number or pointer as a Ref (read when used, written when assigned), a struct as a Hold, an
    /// array as the pointer to its first element
    auto operator*() const
        requires(!std::is_void_v<T>)
    {
        return At(a);
    }
    auto operator[](std::integral auto i) const
        requires(!std::is_void_v<T>)
    {
        return At(a + static_cast<u32>(i) * SizeOf<T>);
    }
    /// p->field: the struct for the length of the expression
    Hold<T> operator->() const
        requires std::is_class_v<T>
    {
        return Hold<T>(a);
    }

private:
    static auto At(u32 addr) {
        if constexpr (std::is_array_v<T>) {
            return P<std::remove_extent_t<T>>(addr);
        } else if constexpr (Scalar<T>) {
            return Ref<T>{addr};
        } else {
            return Hold<T>(addr);
        }
    }
};

/// A number or pointer in the game's memory: reads when a value is wanted, writes when assigned.
template <class T>
struct Ref {
    using V = std::remove_cv_t<T>;
    u32 a;

    operator V() const {
        return Load<V>(a);
    }
    V get() const {
        return Load<V>(a);
    }
    const Ref& operator=(V v) const
        requires(!std::is_const_v<T>)
    {
        Store<V>(a, v);
        return *this;
    }
    const Ref& operator=(const Ref& o) const
        requires(!std::is_const_v<T>)
    {
        Store<V>(a, o.get());
        return *this;
    }
    template <class U>
    const Ref& operator=(const Ref<U>& o) const
        requires(!std::is_const_v<T>)
    {
        Store<V>(a, static_cast<V>(o.get()));
        return *this;
    }
#define PORT_REF_OP(op)                                                                                                \
    template <class U>                                                                                                 \
    const Ref& operator op##=(const U& v) const                                                                        \
        requires(!std::is_const_v<T>)                                                                                  \
    {                                                                                                                  \
        Store<V>(a, static_cast<V>(Load<V>(a) op v));                                                                  \
        return *this;                                                                                                  \
    }
    PORT_REF_OP(+)
    PORT_REF_OP(-)
    PORT_REF_OP(*)
    PORT_REF_OP(/)
    PORT_REF_OP(%)
    PORT_REF_OP(|)
    PORT_REF_OP(&)
    PORT_REF_OP(^)
    PORT_REF_OP(<<)
    PORT_REF_OP(>>)
#undef PORT_REF_OP
    V operator++() const {
        V v = Load<V>(a);
        ++v;
        Store<V>(a, v);
        return v;
    }
    V operator++(int) const {
        const V old = Load<V>(a);
        V v = old;
        ++v;
        Store<V>(a, v);
        return old;
    }
    V operator--() const {
        V v = Load<V>(a);
        --v;
        Store<V>(a, v);
        return v;
    }
    V operator--(int) const {
        const V old = Load<V>(a);
        V v = old;
        --v;
        Store<V>(a, v);
        return old;
    }
    P<T> operator&() const {
        return P<T>(a);
    }

    // A pointer kept in the game's memory is used like the pointer it holds
    explicit operator bool() const
        requires Pointer<T>
    {
        return get().a != 0;
    }
    auto operator*() const
        requires Pointer<T>
    {
        return *get();
    }
    auto operator->() const
        requires Pointer<T>
    {
        return get().operator->();
    }
    auto operator[](std::integral auto i) const
        requires Pointer<T>
    {
        return get()[i];
    }
    auto operator+(std::integral auto n) const
        requires Pointer<T>
    {
        return get() + n;
    }
    auto operator-(std::integral auto n) const
        requires Pointer<T>
    {
        return get() - n;
    }
};

/// A struct in the game's memory for the length of an expression: the memory itself when it can be used as it is,
/// else a copy, whose changed bytes go back at the end of the expression.
template <class T>
struct Hold {
    using V = std::remove_cv_t<T>;
    static_assert(std::is_trivially_copyable_v<V>);
    u32 a;
    V* p;
    std::unique_ptr<u8[]> copy; // [as read][working]

    explicit Hold(u32 addr) : a(addr) {
        if (u8* direct = Direct(addr, sizeof(V))) {
            p = reinterpret_cast<V*>(direct);
        } else {
            copy.reset(new u8[2 * sizeof(V)]);
            ReadBytes(addr, copy.get(), sizeof(V));
            std::memcpy(copy.get() + sizeof(V), copy.get(), sizeof(V));
            p = reinterpret_cast<V*>(copy.get() + sizeof(V));
        }
    }
    Hold(Hold&&) = default;
    Hold(const Hold&) = delete;
    ~Hold() {
        if (copy) {
            const u8* was = copy.get();
            const u8* now = was + sizeof(V);
            for (u32 i = 0; i < sizeof(V); i++) {
                if (was[i] != now[i]) {
                    mem_w8(cur, a + i, now[i]);
                }
            }
        }
    }
    T* operator->() const {
        return p;
    }
    T& get() const {
        return *p;
    }
    operator T&() const {
        return *p;
    }
    const Hold& operator=(const V& v) const
        requires(!std::is_const_v<T>)
    {
        *p = v;
        return *this;
    }
    P<T> operator&() const {
        return P<T>(a);
    }
};

// ---- calling the game -----------------------------------------------------------------------------------------------

/// Runs game code at `addr` with these argument words (the fifth on go on its stack) and floats (s0 on).
void CallGuest(u32 addr, const u32* words, int nwords, const float* floats, int nfloats);

template <class T>
u32 ArgWord(const T& v) {
    if constexpr (Pointer<T>) {
        return v.a;
    } else if constexpr (std::is_enum_v<T>) {
        return static_cast<u32>(static_cast<std::underlying_type_t<T>>(v));
    } else {
        static_assert(std::is_integral_v<T> && sizeof(T) <= 4, "an argument the game takes in a register");
        return static_cast<u32>(v); // (a signed one is sign-extended, as the caller of a C function does)
    }
}

template <class Sig>
struct GFn;
template <class R, class... A>
struct GFn<R(A...)> {
    u32 addr;

    R operator()(std::type_identity_t<A>... args) const {
        u32 words[sizeof...(A) + 1];
        float floats[sizeof...(A) + 1];
        int nw = 0, nf = 0;
        (Push<A>(args, words, nw, floats, nf), ...);
        CallGuest(addr, words, nw, floats, nf);
        if constexpr (std::is_void_v<R>) {
            return;
        } else if constexpr (std::is_floating_point_v<R>) {
            static_assert(sizeof(R) == 4, "a float result (doubles are not done)");
            return cur->s.f[0];
        } else if constexpr (Pointer<R>) {
            return R(cur->r[0]);
        } else {
            return static_cast<R>(cur->r[0]);
        }
    }

private:
    template <class T>
    static void Push(const T& v, u32* words, int& nw, float* floats, int& nf) {
        if constexpr (std::is_floating_point_v<T>) {
            static_assert(sizeof(T) == 4, "a float argument (doubles are not done)");
            floats[nf++] = v;
        } else {
            words[nw++] = ArgWord(v);
        }
    }
};
/// A game function by address, as the C code's FN: FN(0x2feb00, P<u32>, P<void>, int, int, int)(map, x, y, 0)
#define FN(addr, ret, ...) (::Native::Port::GFn<ret(__VA_ARGS__)>{static_cast<u32>(addr)})
#define U8(addr) (*::Native::Port::P<u8>(addr))
#define U32(addr) (*::Native::Port::P<u32>(addr))

/// A variable on the game's stack, for as long as it is in scope (they go as they came: last made, first gone).
/// The game's stack pointer stays below it, so calls into the game leave it alone.
template <class T>
struct Local {
    using E = std::remove_extent_t<T>;
    Ctx* c;
    u32 kept, a;

    Local() : c(cur), kept(cur->r[13]) {
        a = (kept - sizeof(T)) & ~7u;
        c->r[13] = a;
        u8 zero[sizeof(T)] = {};
        WriteBytes(a, zero, sizeof(T));
    }
    Local(const Local&) = delete;
    ~Local() {
        c->r[13] = kept;
    }
    /// As the pointer to it (or to its first element), and whatever that converts to by itself: const, void*
    template <class U>
        requires std::is_convertible_v<P<E>, P<U>>
    operator P<U>() const {
        return P<U>(P<E>(a));
    }
    P<E> ptr() const {
        return P<E>(a);
    }
    auto operator[](std::integral auto i) const {
        return P<E>(a)[i];
    }
    auto operator*() const {
        return *P<E>(a);
    }
    auto operator->() const
        requires std::is_class_v<E>
    {
        return Hold<E>(a);
    }
};

// ---- the mod's own code and variables ---------------------------------------------------------------------------------

/// The address of a function or variable of the mod's C code, by its name; 0 (and a log line) when this build's mod
/// has none.
u32 Sym(const char* name);
/// The mod's C code is all there (a full build); false for the PC build, whose C code is emptied out because every
/// file of it is ported (tools/build_blob.py; its marker symbol vins_native_only). The self-test's comparisons need it.
bool CCodeThere();
/// A variable of the mod's C code as the program's own memory: Glob<int>("debug_on") = 1.
u8* GlobHost(u32 addr, u32 size);
template <class T>
T& Glob(const char* name) {
    return *reinterpret_cast<T*>(GlobHost(Sym(name), sizeof(T)));
}
/// Game starts so far: what a ported file keeps for one game is looked up again when this changes.
extern u32 epoch;

/// A variable of the mod's C code that other files use too (BLOB_VAR): the C code's own, found once a game.
template <class T>
struct BlobVar {
    const char* name;
    T* host = nullptr;
    u32 seen = ~0u;
    T& get() {
        if (seen != epoch) {
            host = &Glob<T>(name);
            seen = epoch;
        }
        return *host;
    }
};
/// BLOB_VAR(int, fp_on);  then  #define fp_on (v_fp_on.get())
#define BLOB_VAR(type, name)                                                                                           \
    ::Native::Port::Needs need_v_##name{#name};                                                                        \
    ::Native::Port::BlobVar<type> v_##name{#name}

/// Memory of the ported code's own that the game can reach (mapped into the game at ARENA_BASE, a range it does
/// not use): new and all zero at each game start. The program's pointer and the game's address of the same byte.
constexpr u32 ARENA_BASE = 0x28000000, ARENA_SIZE = 0x400000;
u8* ArenaHost();
u32 ArenaAlloc(u32 size);
/// The mod's variables (once the C code's): fixed places in the arena from here, set to their starting values at each
/// game start (port_modvars.cpp). dopt_table and item_models first: the game's code points at them (recomp/patches.txt).
constexpr u32 MODVAR_BASE = 0x28380000;
/// A mod variable's (or debug-menu page's) address by name, 0 if none; its size.
u32 ModVarAddr(const char* name);
u32 ModVarSize(const char* name);
/// The arena was just made: the variables' starting values, the pages and dopt_table built.
void ModVarsInit(u8* arena);
/// The mod's functions the pages and dopt_table name (the self-test checks they have addresses).
std::vector<std::string> ModFunctionsOfPages();
/// The launcher's Debug switch for the next game start: 1 on, 0 off, -1 not set (the table's own value).
extern int mod_debug;

/// A variable of a ported file's own (PORT_VAR): in the arena, zero at each game start, then `init` if given.
template <class T>
struct PortVar {
    using Init = void (*)(T&);
    Init init = nullptr;
    T* host = nullptr;
    u32 at = 0, seen = ~0u;
    constexpr PortVar() = default;
    constexpr explicit PortVar(Init f) : init(f) {}
    T& get() {
        if (seen != epoch) {
            at = ArenaAlloc(sizeof(T));
            host = reinterpret_cast<T*>(ArenaHost() + (at - ARENA_BASE));
            seen = epoch;
            if (init) {
                init(*host);
            }
        }
        return *host;
    }
};
/// PORT_VAR(int, wait);  then  #define wait (v_wait.get())     PORT_VAR_INIT(int, playing, -1);
#define PORT_VAR(type, name) ::Native::Port::PortVar<type> v_##name
#define PORT_VAR_INIT(type, name, value) ::Native::Port::PortVar<type> v_##name{[](type& v) { v = value; }}

/// The game address of a byte reached through BLOB_VAR / PORT_VAR / Glob (to hand to the game); 0 and a log line
/// for anything else (a C++ local or static: the game cannot reach those).
u32 GuestAddr(const void* host);
template <class T>
P<T> GuestOf(T* host) {
    return P<T>(GuestAddr(host));
}
/// The program's pointer for a game address in the arena or the mod's memory; null for any other.
u8* HostOf(u32 addr, u32 size);
/// A string constant where the game can read it (one copy a game, however often it is asked for).
P<const char> GS(const char* text);
/// The same as UTF-16, the game's text (an ASCII string: as the C code's u"..." constants).
P<const u16> GS16(const char* text);
/// A string of the game's as a C++ one (up to `max` characters).
std::string StrOf(P<const char> s, u32 max = 255);
/// The address the game calls for a ported callback: the mod's C function of that name, replaced by its port.
inline P<void> CB(const char* name) {
    return P<void>(Sym(name));
}

/// The names of the mod's code the ported files use (BLOB_FN, BLOB_VAR): checked at each game start, so one this
/// build's mod lacks is a log line at boot, not a call to nowhere when the feature is used.
struct Needs {
    Needs(const char* name);
};
/// The names asked for that this build's mod does not have (logged as errors); empty: all there.
std::vector<std::string> MissingNames();

/// A function of the mod's C code that is not ported in this file: BLOB_FN(int, village) -> int village()
#define BLOB_FN(ret, name, ...)                                                                                        \
    inline ::Native::Port::Needs need_##name{#name};                                                                   \
    inline auto name = [](const auto&... args) -> ret {                                                                \
        static const u32 addr = ::Native::Port::Sym(#name);                                                            \
        return ::Native::Port::GFn<ret(__VA_ARGS__)>{addr}(args...);                                                   \
    }

// ---- replacing the C code's functions ---------------------------------------------------------------------------------

template <class T>
T TakeArg(Ctx* c, int& nw, int& nf) {
    if constexpr (std::is_floating_point_v<T>) {
        static_assert(sizeof(T) == 4, "a float argument (doubles are not done)");
        return c->s.f[nf++];
    } else {
        const u32 w = nw < 4 ? c->r[nw] : mem_r32(c, c->r[13] + static_cast<u32>(nw - 4) * 4);
        nw++;
        if constexpr (Pointer<T>) {
            return T(w);
        } else if constexpr (std::is_enum_v<T>) {
            return static_cast<T>(static_cast<std::underlying_type_t<T>>(w));
        } else {
            static_assert(std::is_integral_v<T> && sizeof(T) <= 4, "an argument the game gives in a register");
            return static_cast<T>(w);
        }
    }
}

template <auto F>
struct EntryOf;
template <class R, class... A, R (*F)(A...)>
struct EntryOf<F> {
    static void Run(Ctx* c) {
        Ctx* const before = cur;
        cur = c;
        int nw = 0, nf = 0;
        std::tuple<A...> args{TakeArg<A>(c, nw, nf)...}; // (a braced list: left to right)
        if constexpr (std::is_void_v<R>) {
            std::apply(F, args);
        } else {
            const R r = std::apply(F, args);
            if constexpr (std::is_floating_point_v<R>) {
                static_assert(sizeof(R) == 4);
                c->s.f[0] = r;
            } else {
                c->r[0] = ArgWord(r);
            }
        }
        cur = before;
        Return(c);
    }
};
#define ENTRY(fn) (&::Native::Port::EntryOf<&fn>::Run)

struct Entry {
    const char* name; // the C function's name (recomp/hooks.txt)
    Fn fn;
};
/// Puts a ported file in place of its C code: every function, or none (this build's mod lacks one, or the file is
/// switched off). Logs which.
bool InstallFile(const char* file, std::initializer_list<Entry> entries);
/// The C code's own version of a replaced function (the mod's code as the game has it), run with these argument
/// words; returns r0. For checks that the two agree; null result (0) and a log line when `name` was not replaced.
u32 CallOriginal(const char* name, std::initializer_list<u32> words);

/// The ported files (port_*.cpp), installed once; and at each game start, what they remember is dropped.
void InstallAll();
void Reset();
/// Each drawn frame, on the game's thread. With the environment variable ACNL_PORT_SELFTEST set (the test copy's
/// boot test), the first one checks this header's parts against known answers and logs "self-test passed" or what
/// failed.
void FrameTick(Ctx* c);
bool InstallInteract();
bool InstallPet();
int TestPet();
int TestKiss();
int TestHug();
int TestCheek();
bool InstallBalloon();
bool InstallUnder();
bool InstallFtrVram();
bool InstallFpCam();
bool InstallAnim();
bool InstallWear();
bool InstallFish();
bool InstallBuy();
bool InstallLooks();
bool InstallFriend();
bool InstallOutdoor();
bool InstallPotting();
bool InstallSellbox();
bool InstallLayer1();
bool InstallVui();
bool InstallCave();
bool InstallDesign();
bool InstallStones();
bool InstallVillagers();
bool InstallDpages();
bool InstallItems();
bool InstallAichat();
bool InstallKiss();
/// The Interact menu's Hug (port_kiss.cpp: the pat's steps, planned per species in port_pet.cpp).
void HugBegin(P<u8> npc, P<u8> vil);
/// Interact's Walk: the game's check for a visit right now without its weather test (port_kiss.cpp walk_check).
int WalkOk(P<u8> npc);
/// The pattern roller: the custom roller tool's item ID (port_items.cpp; 0: not loaded); its frame step
/// (port_dpages.cpp: each pour with it in hand lays the last placed design on the tile in front).
u32 RollerItemId();
void RollerTick(P<u8> pl);
/// head wear that hides the nose (port_items.cpp): every frame of the local player; NoseTestAll: VINS_NOSE_TEST
void NoseTick(P<u8> pl);
void NoseTestAll();
void NoseTestFrame();
/// hfps.cpp: which of the 60 fps carries is off (debug Toggles "60 fps parts"): 0 none, 1 camera, 2 models, 3 UI
int HfpsSkip();
void SetHfpsSkip(int v);
/// Its tool mode (port_dpages.cpp): the roller is in the local player's hand; the design (record slot) it lays; load
/// one (the pattern screen's tap, port_design.cpp).
int RollerHeld();
int RollerSlot();
int RollerPage(); /* the page RollerSlot is on */
/// Walk and roll (port_dpages.cpp): the stick read's look at this tick's input -> the stick to give (0: the real one).
P<float> RollerStick(P<u8> pl, P<float> st);
/// Debug camera zoom (port_fpcam.cpp; the Toggles page): 1 = off, else the main camera's field of view is that many
/// times narrower. The town camera looks at the player's head, so this zooms onto the face.
int CamZoom();
u32 CamScratch();
void SetCamZoom(int zoom);
/// Getting the roller (port_dpages.cpp): flow EVENT 0xF4.. (1 = done) and BRANCH 0xF8.. (the case index); its save file.
int RollerFlowEvent(int id);
int RollerFlowBranch(int id);
void RollerSave();
/// Debug: Sable's roller letter posted again now -> 1 posted, 2 the mailbox is full, 0 no roller.
int RollerDebugLetter();
void RollerLoad2();
P<const u16> RollerTitle();
void RollerLoad(int slot);
/// The relationships (port_kiss.cpp): the selected player's partner; whether it can confess to this villager (0 not
/// best friends yet, 1 yes, 2 partners already); the Interact menu's Confess (the villager held); set / unset a partner
/// (the villager's nickname for the player too); the debug menu's actions (1 they confess, 2 you confess, 3 come for a
/// hug, 4 come for a kiss, 5 hug, 6 kiss, 8 love letter, 9 come for a cheek kiss, 10 cheek kiss: the nearest villager,
/// once the box is shut);
/// partners come over at every check (flip: switch it); a letter is out (1) or a no lately (2); forget those; the
/// save's file; for the villager chat: the game day they became partners (-1 not partners), the pet names.
int LovePartner(P<u8> vil);
int LoveCanConfess(P<u8> vil);
void LoveConfess(P<u8> npc, P<u8> vil);
void LoveSetPartner(P<u8> vil, int on);
void LoveDebug(int action);
int LoveOften(int flip);
int LovePending(P<u8> vil);
void LoveClearPending();
void LoveSave();
void LoveLoad();
int LovePartnerDay(u16 pid, u16 vid);
const char* LovePetName(u8 personality);
/// A villager's letter to the player, posted the game's way (port_aichat.cpp): greeting with the player's name put in
/// at namepos, body (lines split by newlines), sign.
int PostLetter(P<u8> v, const char* greeting, int namepos, const char* body, const u16* sign);
/// An item's name from the game's STR_Item_name (tags stripped) into name (UTF-16, cap with its 0); 0 if none.
int ItemNameOf(u32 id, P<u16> name, int cap);
bool InstallMain();
/// Self-test parts of the ported files (each returns how many checks failed)
int TestBalloon();
int TestWear();
int TestFpCam();
int TestLooks();
int TestFish();
int TestSellbox();
int TestFriend();
int TestVui();
int TestVillagers();
int TestDpages();
int TestItems();

} // namespace Native::Port
