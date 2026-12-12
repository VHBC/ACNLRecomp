// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The mod's blob/villagers.c, ported (port.h).

   Custom villagers, read at boot from romfs:/Npc/Custom/<folder>/ (villager.json + model.bcres).

   A custom villager borrows the ID of a stock villager of its species (the "alias") for as long as it lives in the
   town. The save's per-villager lists are sized for exactly the game's 399 IDs, so no new IDs are made. While the
   alias is in use the stock villager is never in the town, so the ID means the custom villager everywhere:
     ConstPack / Package records (Npc/Normal, holders 0xa83aec / 0xa8349c) are patched in place for the alias:
       personality, birthday, house style and colours; clothes, song, wallpaper, carpet, umbrella, furniture and
       room template. What the json leaves out comes from its "base" villager (else the borrowed one).
     c_npc_text      name and default catchphrase (STR_NNpc_name / STR_NNpc_habit lookups by the model code)
     c_npc_model     "Npc/Normal/Model/%s.bcres" -> Npc/Custom/<folder>/model.bcres (or the base's model)
     c_room_template room templates 0x50.. -> the json's house layout (npc_room.bin otherwise)
   A custom house's template number is 0x50 + the villager's slot (0..9), stable for as long as it lives there (the
   game copies the number into the slot at +0x24f0 and reads it from there); before it moves in, 0x5a + its alias
   index. Which stock ID carries which folder is kept in vins_villagers.dat next to the save. A remembered folder
   that is gone at load gives the stock villager back (its default items and template are written into its slot).
   The json is read by the mod's own little reader (blob/items.c jfind, jint, ...), on the text where the mod keeps it. */

#include <vector>
#include "common/logging/log.h"
#include "core/arm/recomp/native/port_game.h"

namespace Native::Port {

namespace {

#define CP_DATA (P<u8>(*P<P<u8>>(0xa83aec + 4))) /* ConstPack: 0x22-byte records */
#define PK_DATA (P<u8>(*P<P<u8>>(0xa8349c + 4))) /* Package: 0x58-byte records */
#define NSTOCK 399
#define SAVE_BUF (P<u8>(*P<P<u8>>(0x95bf74)))
#define SLOTS 0x292A4 /* villager slots in the save, 10 x 0x2518 */
#define SLOT_SIZE 0x2518
#define VIL_MAX 64
#define ALIAS_MAX 10
#define TEMPLATE0 0x50                /* npc_room.bin has 80 templates */
#define PLANNED (SLOTS + 0x196f0)     /* u16: the villager who moves in next (an invited camper...): FUN_0010cb10
                                         installs it, plot and all */
#define CAMPER (SLOTS + 0x17676)      /* the campsite's camper: a villager record (ID at +0x2c, 0xffff: none), one
                                         day; flags word at SLOTS + 0x172f0 (bit 4: agreed to move in) */
#define save_write FN(0x1b8e44, int, P<const char>, int, P<const void>, u32, int)
#define save_read FN(0x1b8b74, int, P<const char>, int, P<void>, u32)
#define msg_label FN(0x3083e4, int, P<void>, P<void>, P<const char>, P<const char>) /* (mgr, sb, file, label) */
#define slot_init FN(0x30bd9c | 1, void, P<u8>, u32, u32, P<void>) /* Thumb: (slot, id, 0, town) */
#define save_root FN(0x2fae84, P<u8>)

/* the mod's json reader (blob/items.c), on text in the game's memory */
BLOB_FN(P<const char>, jfind, P<const char>, P<const char>);
BLOB_FN(int, jint, P<const char>, P<const char>, int);
BLOB_FN(int, jstr16, P<const char>, P<const char>, P<u16>, int);
BLOB_FN(void, jstrip, P<char>);
BLOB_FN(int, streq, P<const char>, P<const char>);
BLOB_FN(int, month_day, P<const char>, P<u8>);
BLOB_FN(int, rom_list, P<const char>, P<void>, int);
BLOB_FN(P<char>, rom_read, P<const char>, P<u32>);
BLOB_FN(void, rom_free, P<u32>);
BLOB_VAR(char[12288], json_scratch); /* items.c: shared with the custom items' loader */
int jint_(P<const char> j, const char* key, int def) {
    return jint(j, GS(key), def);
}
P<const char> jfind_(P<const char> j, const char* key) {
    return jfind(j, GS(key));
}
/* index of the string at p in names[n], or -1 (the C code's name_index, with our names) */
int name_index(P<const char> p, const char* const* names, int n) {
    for (int i = 0; i < n; i++) {
        if (names[i][0] && streq(p, GS(names[i]))) {
            return i;
        }
    }
    return -1;
}

const char* const species_names[35] = {
    "cat",   "elephant", "sheep",    "bear",    "dog",   "squirrel", "rabbit",     "duck",    "hippo",
    "wolf",  "mouse",    "pig",      "chicken", "bull",  "cow",      "bird",       "frog",    "alligator",
    "goat",  "tiger",    "anteater", "koala",   "horse", "octopus",  "lion",       "bear cub", "rhinoceros",
    "gorilla", "ostrich", "kangaroo", "eagle",  "penguin", "monkey", "hamster",    "deer"};
const char* const pers_names[8] = {"lazy", "jock", "cranky", "smug", "normal", "peppy", "snooty", "sisterly"};

struct spot {
    u16 item;
    u8 x, y, rot, custom; /* custom: 1 + index in crefs (a custom piece), or 0 */
};
struct cvil {
    char folder[33];
    u8 species, pers, bmonth, bday, has_model, nspots, used;
    signed char chance; /* % per random move-in, or -1: as a stock villager */
    u16 name[16], phrase[12];
    u32 kit[5];        /* clothes, song, wallpaper, carpet, umbrella (0: base's) */
    u8 kit_custom[5];  /* ... or "custom:<folder>": 1 + index in crefs */
    spot spots[16];    /* the house: furniture and where it stands */
    spot tables[4];    /* small items the game sets on its tables (furniture 10-13) */
    spot walls[2];     /* wall items (furniture 14-15): x = side, y = place */
    u8 ntables, nwalls;
    u8 style, wallc, roofc; /* exterior; 0xff: the base villager's */
    u8 door, fence, smoke;  /* its door (0-21), fence (0-22), chimney effect (0-5) */
    char base[6];           /* json "base": a stock villager's model code */
};
PORT_VAR(cvil[VIL_MAX], vils); /* (names and folders are handed to the game: in its reach) */
#define vils (v_vils.get())
#define CREF_MAX 64
PORT_VAR(char[CREF_MAX][33], crefs); /* custom furniture folders named by houses */
#define crefs (v_crefs.get())
PORT_VAR(int, ncrefs);
#define ncrefs (v_ncrefs.get())
BLOB_FN(u32, custom_item_of, P<const char>); /* items.c */
u16 spot_item(const spot* s) { /* a custom piece's ID depends on the save's slots */
    if (!s->custom) {
        return s->item;
    }
    u32 id = custom_item_of(GuestOf(&crefs[s->custom - 1][0]));
    return id ? static_cast<u16>(id) : 0x7ffe;
}
BLOB_VAR(int, cvil_count);
#define cvil_count (v_cvil_count.get())
BLOB_VAR(int, cvil_bad);
#define cvil_bad (v_cvil_bad.get())

/* ---- loading ------------------------------------------------------------------------------------------- */
cvil* cur_vil; /* (the C code's `cur`: the villager being loaded) */
void has_file(P<const char> name, int is_dir) {
    const char* m = "model.bcres";
    int i = 0;
    while (m[i] && name[i] == m[i]) {
        i++;
    }
    if (!is_dir && !m[i] && !name[i]) {
        cur_vil->has_model = 1;
    }
}
void path3(P<char> o, int cap, const char* a, const char* b, const char* c) {
    int n = 0;
    for (const char* s = a; s && *s && n < cap - 1; s++) {
        o[n++] = *s;
    }
    for (const char* s = b; s && *s && n < cap - 1; s++) {
        o[n++] = *s;
    }
    for (const char* s = c; s && *s && n < cap - 1; s++) {
        o[n++] = *s;
    }
    o[n] = 0;
}
/* the objects of an array "key": [ {..}, {..} ], each handed over NUL-terminated */
PORT_VAR(char[256], obj_buf);
void jobjects(P<const char> j, const char* key, void (*each)(P<char>, cvil*), cvil* ctx) {
    P<const char> p = jfind_(j, key);
    if (!p || *p != '[') {
        return;
    }
    char* obj = v_obj_buf.get();
    for (p++; *p && *p != ']'; p++) {
        if (*p != '{') {
            continue;
        }
        int n = 0, depth = 0, str = 0;
        for (; *p; p++) {
            if (!str && *p == '{') {
                depth++;
            }
            if (!str && *p == '}' && --depth == 0) {
                break;
            }
            if (*p == '"' && p[-1] != '\\') {
                str = !str;
            }
            if (n < 256 - 1) {
                obj[n++] = *p;
            }
        }
        obj[n] = 0;
        each(GuestOf(obj + 1), ctx);
        if (!*p) {
            break;
        }
    }
}
int read_item(P<char> o, spot* s);
void add_spot(P<char> o, cvil* c) {
    if (c->nspots >= 10) {
        return;
    }
    spot* s = &c->spots[c->nspots];
    if (!read_item(o, s)) {
        return;
    }
    c->nspots++;
    int x = jint_(o, "x", 0), y = jint_(o, "y", 0), r = jint_(o, "rot", 0);
    s->x = static_cast<u8>(x < 0 ? 0 : x > 5 ? 5 : x); /* the 6x6 floor */
    s->y = static_cast<u8>(y < 0 ? 0 : y > 5 ? 5 : y);
    s->rot = static_cast<u8>(r & 3);
}
const char* const side_names[4] = {"left", "right", "back", "front"};
void add_wall(P<char> o, cvil* c) {
    if (c->nwalls >= 2) {
        return;
    }
    spot* s = &c->walls[c->nwalls];
    if (!read_item(o, s)) {
        return;
    }
    c->nwalls++;
    P<const char> sd = jfind_(o, "side");
    int k = sd ? name_index(sd, side_names, 4) : -1, p = jint_(o, "pos", 0);
    s->x = static_cast<u8>(k < 0 ? 2 : k);
    s->y = static_cast<u8>(p < 0 ? 0 : p > 5 ? 5 : p);
}
void add_table(P<char> o, cvil* c) {
    if (c->ntables < 4 && read_item(o, &c->tables[c->ntables])) {
        c->ntables++;
    }
}
/* a custom piece's folder (romfs Item/Model/Custom), q at its first character, ended by '"' -> 1 + its index in
   crefs, or 0 */
int cref_add(P<const char> q) {
    char f[33];
    int n = 0, cref;
    for (; *q && *q != '"' && n < 32; q++) {
        f[n++] = *q;
    }
    f[n] = 0;
    for (cref = 0; cref < ncrefs; cref++) {
        int i = 0;
        while (f[i] && f[i] == crefs[cref][i]) {
            i++;
        }
        if (f[i] == crefs[cref][i]) {
            break;
        }
    }
    if (cref == ncrefs) {
        if (ncrefs >= CREF_MAX) {
            return 0;
        }
        for (int i = 0; i <= n; i++) {
            crefs[ncrefs][i] = f[i];
        }
        ncrefs++;
    }
    return cref + 1;
}
/* "id": an item ID, or "custom": "<folder>" (a custom piece; its ID depends on the save) -> s->item / s->custom */
int read_item(P<char> o, spot* s) {
    int id = jint_(o, "id", -1), cref = 0;
    P<const char> cu = jfind_(o, "custom"); /* "custom": "<folder>" (romfs Item/Model/Custom) */
    if (cu && *cu == '"') {
        cref = cref_add(cu + 1);
        if (!cref) {
            return 0;
        }
        id = 0x7ffe;
    } else if (id < 0x2000 || id > 0x3fff) {
        return 0;
    }
    s->item = static_cast<u16>(id);
    s->custom = static_cast<u8>(cref);
    return 1;
}
void load_vil(P<const char> folder_g, int is_dir) {
    if (!is_dir || cvil_count >= VIL_MAX) {
        return;
    }
    const std::string folder = StrOf(folder_g, 40);
    int fl = 0;
    while (folder[fl] && fl <= 32) {
        fl++;
    }
    if (fl > 32) {
        cvil_bad++;
        return;
    }
    Local<char[80]> path;
    Local<u32[4]> h;
    path3(path, 80, "Npc/Custom/", folder.c_str(), "/villager.json");
    P<char> j = rom_read(path, h);
    if (!j) {
        cvil_bad++;
        return;
    }
    char(&scratch)[12288] = v_json_scratch.get();
    P<char> text = GuestOf(&scratch[0]);
    u32 n = h[2] < sizeof scratch - 1 ? static_cast<u32>(h[2]) : static_cast<u32>(sizeof scratch - 1);
    ReadBytes(j.a, scratch, n);
    scratch[n] = 0;
    rom_free(h);
    jstrip(text);
    cvil* c = &vils[cvil_count];
    std::memset(c, 0, sizeof *c);
    for (int i = 0; i < fl; i++) {
        c->folder[i] = folder[i];
    }
    P<const char> sp = jfind_(text, "species");
    int k = sp ? name_index(sp, species_names, 35) : -1;
    if (k < 0 || jstr16(text, GS("name"), GuestOf(&c->name[0]), 15) <= 0) {
        cvil_bad++;
        return;
    }
    c->species = static_cast<u8>(k);
    P<const char> pe = jfind_(text, "personality");
    k = pe ? name_index(pe, pers_names, 8) : -1;
    if (k < 0 && pe && streq(pe, GS("uchi"))) {
        k = 7;
    }
    c->pers = static_cast<u8>(k < 0 ? 4 : k); /* default: normal */
    if (jstr16(text, GS("catchphrase"), GuestOf(&c->phrase[0]), 10) <= 0) {
        c->phrase[0] = 'h';
        c->phrase[1] = 'i';
        c->phrase[2] = 0;
    }
    Local<u8[2]> md;
    if (month_day(jfind_(text, "birthday"), md)) {
        c->bmonth = md[0];
        c->bday = md[1];
    }
    static const char* const kit[5] = {"clothes", "song", "wallpaper", "carpet", "umbrella"};
    for (int i = 0; i < 5; i++) {
        int v = jint_(text, kit[i], 0);
        c->kit[i] = v > 0x2000 && v < 0x4000 ? static_cast<u32>(v) : 0;
        P<const char> q = jfind_(text, kit[i]); /* "clothes": "custom:<folder>" (custom clothing) */
        if (q && q[0] == '"' && q[1] == 'c' && q[2] == 'u' && q[3] == 's' && q[4] == 't' && q[5] == 'o' && q[6] == 'm' &&
            q[7] == ':') {
            c->kit_custom[i] = static_cast<u8>(cref_add(q + 8));
        }
    }
    jobjects(text, "furniture", add_spot, c);
    jobjects(text, "wall_items", add_wall, c);
    jobjects(text, "table_items", add_table, c);
    int st = jint_(text, "house_style", -1), wc = jint_(text, "wall_color", -1), rc = jint_(text, "roof_color", -1);
    c->style = static_cast<u8>(st >= 0 && st <= 5 ? st : 0xff);
    c->wallc = static_cast<u8>(wc >= 0 && wc <= 9 ? wc : 0xff);
    c->roofc = static_cast<u8>(rc >= 0 && rc <= 9 ? rc : 0xff);
    c->door = static_cast<u8>(jint_(text, "door", 0xff));
    c->fence = static_cast<u8>(jint_(text, "fence", 0xff));
    c->smoke = static_cast<u8>(jint_(text, "smoke", 0xff));
    int ch = jint_(text, "chance", -1);
    c->chance = static_cast<signed char>(ch < 0 ? -1 : ch > 100 ? 100 : ch);
    P<const char> b = jfind_(text, "base"); /* "base": "cat00" */
    if (b && *b == '"') {
        for (int i = 0; i < 5 && b[1 + i] && b[1 + i] != '"'; i++) {
            c->base[i] = b[1 + i];
        }
    }
    cur_vil = c;
    path3(path, 80, "Npc/Custom/", folder.c_str(), nullptr);
    rom_list(path, CB("has_file"), 16);
    c->used = 1;
    cvil_count++;
}
void cvil_init() {
    rom_list(GS("Npc/Custom"), CB("load_vil"), VIL_MAX + 16);
}

/* ---- the aliases ------------------------------------------------------------------------------------------ */
#define DAT_PATH "/vins_villagers.dat"
#define DAT_MAGIC 0x31445656 /* 'VVD1' */
struct Alias {
    u16 stock, sum; /* sum: of the items last written */
    char folder[32];
};
struct Dat {
    u32 magic, n;
    Alias a[ALIAS_MAX];
};
static_assert(sizeof(Dat) == 368); /* (the file /vins_villagers.dat is this, as the C code wrote it) */
PORT_VAR(Dat, dat);
#define dat (v_dat.get())
PORT_VAR(int, dat_bad); /* the .dat could not be read: never overwrite it */
#define dat_bad (v_dat_bad.get())
PORT_VAR(int[ALIAS_MAX], vil_of); /* alias -> index in vils, or -1 (folder gone) */
#define vil_of (v_vil_of.get())
PORT_VAR(u8[ALIAS_MAX][0x22], cp_keep);
#define cp_keep (v_cp_keep.get())
PORT_VAR(u8[ALIAS_MAX][0x58], pk_keep);
#define pk_keep (v_pk_keep.get())
PORT_VAR(u8[ALIAS_MAX], patched);
#define patched (v_patched.get())

int folder_is(const char* a, const char* b) { /* a: up to 32 chars, not always terminated */
    int i = 0;
    for (; i < 32 && a[i] && a[i] == b[i]; i++) {
    }
    return i == 32 ? !b[32] : a[i] == b[i];
}
int find_vil(const char* folder) {
    for (int i = 0; i < cvil_count; i++) {
        if (folder_is(folder, vils[i].folder)) {
            return i;
        }
    }
    return -1;
}
P<u8> cp_rec(u32 id) {
    return CP_DATA && id < NSTOCK ? CP_DATA + id * 0x22 : P<u8>();
}
P<u8> pk_rec(u32 id) {
    return PK_DATA && id < NSTOCK ? PK_DATA + id * 0x58 : P<u8>();
}
P<u8> slot_ptr(int s) {
    return SAVE_BUF ? SAVE_BUF + SLOTS + s * SLOT_SIZE : P<u8>();
}
int slot_of(u32 id) { /* the town slot of a villager ID, or -1 */
    for (int s = 0; s < 10; s++) {
        if (SAVE_BUF && *P<u16>(slot_ptr(s) + 0x2c) == id) {
            return s;
        }
    }
    return -1;
}
int in_town(u32 id) {
    return slot_of(id) >= 0;
}
u16 planned_id() {
    return SAVE_BUF ? static_cast<u16>(*P<u16>(SAVE_BUF + PLANNED)) : 0xffff;
}
u16 camper_id() {
    return SAVE_BUF ? static_cast<u16>(*P<u16>(SAVE_BUF + CAMPER + 0x2c)) : 0xffff;
}
int kept(u32 id) { /* an alias still needed */
    return in_town(id) || id == planned_id() || id == camper_id();
}
int alias_of_id(u32 id) {
    for (u32 k = 0; k < dat.n; k++) {
        if (dat.a[k].stock == id) {
            return static_cast<int>(k);
        }
    }
    return -1;
}
int aliased(u32 id) {
    return alias_of_id(id) >= 0;
}
int base_id(const cvil* v) { /* the json's "base" as a stock ID, or -1 */
    if (!v->base[0] || !CP_DATA) {
        return -1;
    }
    for (u32 id = 0; id < NSTOCK; id++) {
        P<const u8> c = cp_rec(id);
        int i = 0;
        while (i < 5 && v->base[i] == static_cast<char>(c[10 + i])) {
            i++;
        }
        if (i == 5 || (!v->base[i] && !c[10 + i])) {
            return static_cast<int>(id);
        }
    }
    return -1;
}

/* furniture i (0..15) of a custom house: 0-9 floor, 10-13 on tables, 14-15 on walls */
int has_house(const cvil* v) {
    return v->nspots || v->ntables || v->nwalls;
}
u16 house_item(const cvil* v, int i) {
    if (i < 10) {
        return i < v->nspots ? spot_item(&v->spots[i]) : 0x7ffe;
    }
    if (i < 14) {
        return i - 10 < v->ntables ? spot_item(&v->tables[i - 10]) : 0x7ffe;
    }
    return i - 14 < v->nwalls ? spot_item(&v->walls[i - 14]) : 0x7ffe;
}

/* The save guards each of its parts with a CRC-32C stored in front of it. The game checks the parts in memory as
   well as on load, so after writing into the save the CRCs must follow (otherwise: "The save data is corrupted").
   The villagers' part (0x292A0) and the town's (0x53424, where the game's own new-villager setup may write). */
u32 crc32c(const u8* p, u32 n) {
    u32 c = 0xffffffff;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) {
            c = (c >> 1) ^ (0x82F63B78 & (0u - (c & 1)));
        }
    }
    return ~c;
}
void fix_crc() {
    static const u32 parts[3][2] = {{0x292A0, 0x22BC8}, {0x53424, 0x1E4D8}, {0x4BE80, 0x44B8}}; /* villagers, town
                                                                                                   map, buildings */
    P<u8> s = SAVE_BUF;
    if (s) {
        std::vector<u8> buf;
        for (int i = 0; i < 3; i++) {
            buf.resize(parts[i][1]);
            ReadBytes(s.a + parts[i][0] + 4, buf.data(), parts[i][1]);
            *P<u32>(s + parts[i][0]) = crc32c(buf.data(), parts[i][1]);
        }
    }
}
void put32(P<u8> p, u32 v) { /* +0x249a is not aligned */
    p[0] = static_cast<u8>(v);
    p[1] = static_cast<u8>(v >> 8);
    p[2] = static_cast<u8>(v >> 16);
    p[3] = static_cast<u8>(v >> 24);
}

void unpatch(int k) {
    if (!patched[k]) {
        return;
    }
    P<u8> c = cp_rec(dat.a[k].stock), p = pk_rec(dat.a[k].stock);
    if (c) {
        WriteBytes(c.a, cp_keep[k], 0x22);
    }
    if (p) {
        WriteBytes(p.a, pk_keep[k], 0x58);
    }
    patched[k] = 0;
}
void unpatch_all() {
    for (int k = 0; k < ALIAS_MAX; k++) {
        unpatch(k);
    }
}
/* Alias k's records become the custom villager's. Template: 0x50 + its slot in town, 0x5a + k before it lives here. */
void patch(int k) {
    unpatch(k);
    if (k >= static_cast<int>(dat.n) || vil_of[k] < 0) {
        return;
    }
    cvil* v = &vils[vil_of[k]];
    P<u8> c = cp_rec(dat.a[k].stock), p = pk_rec(dat.a[k].stock);
    if (!c || !p) {
        return;
    }
    ReadBytes(c.a, cp_keep[k], 0x22);
    ReadBytes(p.a, pk_keep[k], 0x58);
    patched[k] = 1;
    int b = base_id(v); /* what the json leaves out: the base villager's */
    if (b >= 0 && b != dat.a[k].stock) {
        P<const u8> bc = cp_rec(b), bp = pk_rec(b);
        c[3] = bc[3];
        c[0x1d] = static_cast<u8>((c[0x1d] & 0x0f) | (bc[0x1d] & 0xf0)); /* birthday (day; month: high nibble) */
        c[8] = bc[8];                                                     /* house parts */
        c[9] = bc[9];
        c[0x1d] = static_cast<u8>((c[0x1d] & 0xf0) | (bc[0x1d] & 0x0f)); /* house style */
        c[0x1e] = bc[0x1e];                                               /* wall and roof colours */
        c[0x1f] = static_cast<u8>((c[0x1f] & 0x0f) | (bc[0x1f] & 0xf0));
        for (int i = 0; i < 0x54; i++) {
            p[i] = bp[i]; /* kit, furniture */
        }
        p[0x56] = bp[0x56]; /* and its room template */
    }
    c[0x1c] = static_cast<u8>((c[0x1c] & 0x0f) | v->pers << 4);
    if (v->bmonth) { /* day; month: high nibble */
        c[3] = v->bday;
        c[0x1d] = static_cast<u8>((c[0x1d] & 0x0f) | v->bmonth << 4);
    }
    if (v->style != 0xff) {
        c[0x1d] = static_cast<u8>((c[0x1d] & 0xf0) | v->style); /* the house: style, wall and roof colours */
    }
    if (v->wallc != 0xff) {
        c[0x1e] = static_cast<u8>((c[0x1e] & 0x0f) | v->wallc << 4);
    }
    if (v->roofc != 0xff) {
        c[0x1e] = static_cast<u8>((c[0x1e] & 0xf0) | v->roofc);
    }
    if (v->door <= 21) {
        c[8] = v->door; /* (ConstPack +8, +9, +0x1f high nibble) */
    }
    if (v->fence <= 22) {
        c[9] = v->fence;
    }
    if (v->smoke <= 5) {
        c[0x1f] = static_cast<u8>((c[0x1f] & 0x0f) | v->smoke << 4);
    }
    for (int i = 0; i < 5; i++) { /* (a custom piece's ID depends on the save's slots) */
        u32 id = v->kit_custom[i] ? custom_item_of(GuestOf(&crefs[v->kit_custom[i] - 1][0])) : v->kit[i];
        if (id) {
            put32(p + 4 * i, id);
        }
    }
    if (has_house(v)) { /* the house: its own furniture and layout */
        for (int i = 0; i < 16; i++) {
            put32(p + 20 + 4 * i, house_item(v, i));
        }
        int s = slot_of(dat.a[k].stock);
        p[0x56] = static_cast<u8>(s >= 0 ? TEMPLATE0 + s : TEMPLATE0 + 10 + k);
    }
}
void patch_all() {
    for (u32 k = 0; k < dat.n; k++) {
        patch(static_cast<int>(k));
    }
}

/* An alias goes (the table stays packed; the planned one's template number follows its index). */
void remove_alias(int k) {
    unpatch_all();
    for (int m = k; m + 1 < static_cast<int>(dat.n); m++) {
        dat.a[m] = dat.a[m + 1];
        vil_of[m] = vil_of[m + 1];
    }
    dat.n--;
    vil_of[dat.n] = -1;
    patch_all();
}

/* What a villager's slot should hold (kit, 16 furniture, room template) = its (patched) Package record. The slot is
   rewritten when that differs from what was last written: the json changed, or its house came or went. Gifts the
   villager got since are replaced, as the json describes the house. */
u16 record_sum(P<const u8> p) {
    u32 s = 7;
    for (int i = 0; i < 0x54; i++) {
        s = s * 31 + p[i];
    }
    s = s * 31 + p[0x56];
    return static_cast<u16>((s ^ s >> 16) | 1);
}
void write_slot(P<u8> sl, P<const u8> p) {
    for (int i = 0; i < 0x54; i++) {
        sl[0x249a + i] = p[i];
    }
    sl[0x249a + 0x56] = p[0x56]; /* +0x24f0: the room template the game reads */
}
void sync_items(int k) {
    int s = slot_of(dat.a[k].stock);
    P<u8> p = pk_rec(dat.a[k].stock);
    if (s < 0 || !p || vil_of[k] < 0) {
        return;
    }
    u16 sum = record_sum(p);
    if (dat.a[k].sum == sum) {
        return;
    }
    write_slot(slot_ptr(s), p);
    dat.a[k].sum = sum;
    fix_crc();
}

void resolve() {
    unpatch_all();
    if (dat.magic != DAT_MAGIC || dat.n > ALIAS_MAX) {
        dat.magic = DAT_MAGIC;
        dat.n = 0;
    }
    u16 planned = planned_id();
    u32 n = 0; /* a custom villager who moved away frees its alias */
    for (u32 k = 0; k < dat.n; k++) {
        if (kept(dat.a[k].stock)) {
            dat.a[n++] = dat.a[k];
        }
    }
    dat.n = n;
    for (u32 k = 0; k < dat.n; k++) {
        vil_of[k] = find_vil(dat.a[k].folder);
    }
    for (u32 k = dat.n; k < ALIAS_MAX; k++) {
        vil_of[k] = -1;
    }
    for (u32 k = 0; k < dat.n; k++) { /* a plan for someone who already lives here: cancel */
        if (dat.a[k].stock != planned || in_town(planned)) {
            continue;
        }
        for (u32 m = 0; m < dat.n; m++) {
            if (m != k && in_town(dat.a[m].stock) && folder_is(dat.a[m].folder, dat.a[k].folder)) {
                for (u32 j = k; j + 1 < dat.n; j++) {
                    dat.a[j] = dat.a[j + 1];
                    vil_of[j] = vil_of[j + 1];
                }
                dat.n--;
                vil_of[dat.n] = -1;
                *P<u16>(SAVE_BUF + PLANNED) = 0xffff;
                fix_crc();
                break;
            }
        }
        break;
    }
    for (u32 k = 0; k < dat.n; k++) { /* folder gone: the stock villager comes back */
        if (vil_of[k] >= 0) {
            continue;
        }
        int s = slot_of(dat.a[k].stock);
        P<u8> p = pk_rec(dat.a[k].stock);
        if (s >= 0 && p) {
            write_slot(slot_ptr(s), p);
            fix_crc();
        }
        for (u32 j = k; j + 1 < dat.n; j++) {
            dat.a[j] = dat.a[j + 1];
            vil_of[j] = vil_of[j + 1];
        }
        dat.n--;
        vil_of[dat.n] = -1;
        k--;
    }
    patch_all();
    for (u32 k = 0; k < dat.n; k++) {
        sync_items(static_cast<int>(k));
    }
}
void cvil_save() {
    if (dat.magic == DAT_MAGIC && !dat_bad) {
        save_write(GS(DAT_PATH), 0, GuestOf(&dat), sizeof(Dat), 0);
    }
}
void cvil_load() {
    unpatch_all(); /* (the previous load's, while dat still names them) */
    std::memset(&dat, 0, sizeof(Dat));
    int r = save_read(GS(DAT_PATH), 0, GuestOf(&dat), sizeof(Dat));
    dat_bad = r != 1 && r != 5; /* 5: there is no such file yet */
    if (r != 1) {
        std::memset(&dat, 0, sizeof(Dat));
    }
    resolve();
}

/* the alias whose stock ID's model code is at code (a ConstPack record's +10, or an equal string) */
int alias_of_code(P<const char> code) {
    for (u32 k = 0; k < dat.n; k++) {
        if (vil_of[k] < 0) {
            continue;
        }
        P<const u8> c = cp_rec(dat.a[k].stock);
        if (!c) {
            continue;
        }
        if (code.a == (c + 10).a) {
            return static_cast<int>(k);
        }
        int i = 0;
        while (i < 5 && code[i] == static_cast<char>(c[10 + i])) {
            i++;
        }
        if (i == 5 && !code[5]) {
            return static_cast<int>(k);
        }
    }
    return -1;
}

/* ---- hooks -------------------------------------------------------------------------------------------------- */
/* The custom villager's name when this stock ID carries one, else 0 (for code that reads names itself: friend). */
P<const u16> cvil_name_of_id(u32 id) {
    int k = alias_of_id(id);
    return k >= 0 ? P<const u16>(GuestOf(&vils[vil_of[k]].name[0])) : P<const u16>();
}
/* bl 0x3083e4 in the villager name (0x56d8c0) and default catchphrase (0x3122ec, Thumb) lookups */
int c_npc_text(P<void> mgr, P<void> sb, P<const char> file, P<const char> label) {
    int k = alias_of_code(label);
    if (k >= 0) {
        cvil* v = &vils[vil_of[k]];
        const std::string f = StrOf(file);
        const u16* t = f == "STR_NNpc_name" ? v->name : f == "STR_NNpc_habit" ? v->phrase : nullptr;
        if (t) {
            Local<u32[3]> ref;
            ref[0] = 0x90a570;
            ref[1] = GuestOf(t).a;
            ref[2] = 0x3fffffff;
            FN(U32(U32(sb) + 0x14), void, P<void>, P<u32>)(sb, ref);
            return 1;
        }
    }
    return msg_label(mgr, sb, file, label);
}
/* bl 0x30f48c formatting "Npc/Normal/Model/%s.bcres" (0x69662c, 0x2041fc) */
int c_npc_model(P<void> str, P<const char> fmt, P<const char> code, u32 r3) {
    int k = code ? alias_of_code(code) : -1;
    if (k >= 0) {
        cvil* v = &vils[vil_of[k]];
        if (v->has_model) {
            return FN(0x30f48c, int, P<void>, P<const char>, P<const char>)(str, GS("Npc/Custom/%s/model.bcres"),
                                                                           GuestOf(&v->folder[0]));
        }
        int b = base_id(v); /* no model of its own: its base villager's */
        if (b >= 0) {
            return FN(0x30f48c, int, P<void>, P<const char>, P<const char>, u32)(str, fmt, P<const char>(cp_rec(b) + 10), r3);
        }
    }
    return FN(0x30f48c, int, P<void>, P<const char>, P<const char>, u32)(str, fmt, code, r3);
}
/* 0x318fbc: room template idx of npc_room.bin (6-byte entries: rotation code, 0x60, 0, 0, x, y) -> out.
   The room grid is 16 x 16; a villager's floor is x 5..10 (left to right), y 8..13 (back to front), and the rings
   around it are the walls. Entry i places the villager's furniture i (its saved list, slot +0x24ae), anchored at
   its back-left tile. Rotation 0 faces the front, 1 right, 2 back, 3 left. Entries 10-11 place furniture 14-15 (wall
   items) on a wall line (x 4 left, 11 right; y 7 back, 14 front), codes 0..3 by side; furniture 10-13 the game
   sets on tables itself (FUN_0011ac4c). Custom numbers: 0x50 + slot, 0x5a + alias (see the top). A custom number
   that no longer names a custom house gets the stock villager's own template, never one past the file's 80. */
int c_room_template(P<u8> out, u32 size, u32 idx) {
    static const u8 code_of_rot[4] = {2, 0, 3, 1}; /* the builder: code 2 -> 0, 0 -> 1, 3 -> 2, 1 -> 3 */
    if (idx >= TEMPLATE0) {
        int k = -1, stock = -1;
        if (idx < TEMPLATE0 + 10) {
            P<u8> sl = slot_ptr(static_cast<int>(idx - TEMPLATE0));
            if (sl) {
                stock = *P<u16>(sl + 0x2c);
                k = alias_of_id(static_cast<u32>(stock));
            }
        } else if (idx < TEMPLATE0 + 10 + ALIAS_MAX && idx - TEMPLATE0 - 10 < dat.n) {
            k = static_cast<int>(idx - TEMPLATE0 - 10);
            stock = dat.a[k].stock;
        }
        if (k >= 0 && vil_of[k] >= 0 && has_house(&vils[vil_of[k]])) {
            cvil* v = &vils[vil_of[k]];
            for (u32 i = 0; i < 12 && (i + 1) * 6 <= size; i++) {
                P<u8> e = out + i * 6;
                e[1] = 0x60;
                e[2] = 0;
                e[3] = 0;
                if (i < 10) {
                    const spot* s = i < v->nspots ? &v->spots[i] : nullptr;
                    e[0] = code_of_rot[s ? s->rot : 0];
                    e[4] = static_cast<u8>((s ? s->x : 0) + 5); /* floor tile -> room grid */
                    e[5] = static_cast<u8>((s ? s->y : 0) + 8);
                } else { /* the walls: x 4 / 11 (left / right), y 7 / 14 (back / front); facing in */
                    const spot* s = i - 10 < v->nwalls ? &v->walls[i - 10] : nullptr;
                    int side = s ? s->x : 2, pos = s ? s->y : 0;
                    e[0] = static_cast<u8>(side); /* code 0 left wall (faces right), 1 right, 2 back, 3 front */
                    e[4] = static_cast<u8>(side == 0 ? 4 : side == 1 ? 11 : 5 + pos);
                    e[5] = static_cast<u8>(side == 2 ? 7 : side == 3 ? 14 : 8 + pos);
                }
            }
            return 1;
        }
        int tmpl = -1; /* the stock villager's own, or template 0 */
        if (k >= 0 && patched[k]) {
            tmpl = pk_keep[k][0x56];
        } else if (stock >= 0 && pk_rec(static_cast<u32>(stock))) {
            tmpl = pk_rec(static_cast<u32>(stock))[0x56];
        }
        idx = tmpl >= 0 && static_cast<u8>(tmpl) < TEMPLATE0 ? static_cast<u8>(tmpl) : 0;
    }
    FN(0x200ab4, u32, P<void>, P<void>, u32, u32)(P<void>(0x9b3ce0), out, size, idx);
    return 1;
}

/* ---- normal move-ins --------------------------------------------------------------------------------------------
   The game's random move-in (FUN_0010fc1c) picks a stock villager with FUN_0030f204 and installs it with
   FUN_003089d4(villagers, &id, 1) (slot setup, house plot). At the call (Thumb bl at 0x10fe78) a custom villager not
   in town can take the move-in instead: it borrows a free stock ID of its species (its json "base" if free) and the
   game installs that one, with the records already patched. Its json "chance":
     0..100  that percent, every random move-in;
     -1      (the default) the game's own odds: the game first chooses the personality the town needs, then any
             villager of it (FUN_0030f204, uniformly); a custom villager of that personality is one more candidate.
   The planned move-in (FUN_0010cb10, Thumb bl at 0x10cb2a: an invited camper, or the debug menu's empty plot) is
   left as planned. After either installs a villager, a custom one's room template becomes 0x50 + its slot. */
#define install_stock FN(0x3089d4 | 1, int, P<u8>, P<u16>, int)
#define rand_n FN(0x2ff6f4, int, int)
int in_use(int i) {
    for (u32 k = 0; k < dat.n; k++) {
        if (vil_of[k] == i) {
            return 1;
        }
    }
    return 0;
}
int taken(u32 id) {
    return kept(id) || aliased(id);
}
u32 free_stock_of(const cvil* v) { /* its base if free, else a random free one of its kind */
    int b = base_id(v);
    if (b >= 0 && cp_rec(static_cast<u32>(b))[2] == v->species && !taken(static_cast<u32>(b))) {
        return static_cast<u32>(b);
    }
    u32 n = 0, pick = NSTOCK;
    for (u32 id = 0; id < NSTOCK; id++) { /* reservoir: uniformly, as the game picks */
        P<u8> c = cp_rec(id);
        if (!c || c[2] != v->species || (c[0x1c] & 0x0f) || taken(id)) {
            continue;
        }
        if (rand_n(static_cast<int>(++n)) == 0) {
            pick = id;
        }
    }
    return pick;
}
int take_alias(int i, u32 id) { /* -> the new alias index (records patched) */
    int k = static_cast<int>(dat.n++);
    dat.magic = DAT_MAGIC;
    dat.a[k].stock = static_cast<u16>(id);
    for (int b = 0; b < 32; b++) {
        dat.a[k].folder[b] = vils[i].folder[b];
    }
    vil_of[k] = i;
    patch(k);
    return k;
}
/* A custom villager who left in this session: its stock ID becomes the stock villager again (the game may pick it). */
void prune() {
    for (int k = static_cast<int>(dat.n) - 1; k >= 0; k--) {
        if (!kept(dat.a[k].stock)) {
            remove_alias(k);
        }
    }
}
/* After the game installed a villager in slot s: a custom one gets its template number and its slot record. */
void installed(int s) {
    if (s < 0 || s > 9) {
        return;
    }
    int k = alias_of_id(*P<u16>(slot_ptr(s) + 0x2c));
    if (k < 0 || vil_of[k] < 0) {
        return;
    }
    patch(k); /* (now 0x50 + s) */
    P<u8> p = pk_rec(dat.a[k].stock);
    if (!p) {
        return;
    }
    write_slot(slot_ptr(s), p);
    dat.a[k].sum = record_sum(p);
    fix_crc();
}
int becomes(int i, P<u16> id) { /* custom villager i takes this move-in */
    u32 b = free_stock_of(&vils[i]);
    if (b >= NSTOCK) {
        return 0;
    }
    take_alias(i, b);
    *id = static_cast<u16>(b);
    return 1;
}
/* A custom villager may take the place of the stock villager *id the game picked (json "chance", see above). */
void maybe_custom(P<u16> id) {
    prune();
    if (cvil_count && dat.n < ALIAS_MAX && cp_rec(*id) && !aliased(*id)) {
        int order[VIL_MAX], n = 0, done = 0;
        for (int i = 0; i < cvil_count; i++) {
            if (vils[i].chance > 0 && !in_use(i)) {
                order[n++] = i;
            }
        }
        for (int i = n - 1; i > 0; i--) {
            int j = rand_n(i + 1), t = order[i];
            order[i] = order[j];
            order[j] = t;
        }
        for (int m = 0; m < n && !done; m++) {
            if (rand_n(100) < vils[order[m]].chance) {
                done = becomes(order[m], id);
            }
        }
        if (!done) { /* the game's odds: one candidate among its kind */
            int pers = cp_rec(*id)[0x1c] >> 4, m = 0, stock = 0;
            for (int i = 0; i < cvil_count; i++) {
                if (vils[i].chance < 0 && vils[i].pers == pers && !in_use(i)) {
                    order[m++] = i;
                }
            }
            if (m) {
                for (u32 s2 = 0; s2 < NSTOCK; s2++) {
                    P<u8> c = cp_rec(s2);
                    if (c && (c[0x1c] >> 4) == pers && !(c[0x1c] & 0x0f) && !taken(s2)) {
                        stock++;
                    }
                }
                int r = rand_n(stock + m);
                if (r < m) {
                    becomes(order[r], id);
                }
            }
        }
    }
}
int c_movein(P<u8> villagers, P<u16> id, int flag) {
    maybe_custom(id);
    int s = install_stock(villagers, id, flag);
    installed(s);
    return s;
}
int c_movein_planned(P<u8> villagers, P<u16> id, int flag) {
    int s = install_stock(villagers, id, flag);
    installed(s);
    return s;
}

/* ---- the campsite --------------------------------------------------------------------------------------------
   Each day without a camper, FUN_005b71bc (the day's update; only with the campsite, public works 0xc6 or 0x5f)
   may pick one: uniformly among the stock villagers not in town, not recently here (FUN_00111f4c) and not special
   (ConstPack +0x1c low nibble), then FUN_0010c884(camper record, id) sets the record up from the villager's
   ConstPack / Package records (b at 0x5b73ec -> c_camper). A custom villager may take the pick as it may a move-in
   (json "chance"); the records are already patched, so the camper is the custom one (the catchphrase lookup
   in there, Thumb blx 0x3083e4 at 0x10c8da, goes to c_npc_text as well). The camper stays the day; invited, it
   becomes the planned move-in (PLANNED) and arrives through c_movein_planned, or (flags bit 4) its record is
   copied into a slot by FUN_0010ef44 (Thumb bl at 0x10cb60 -> c_camper_movein). Its alias lives as long as it is
   the camper, the planned one or a resident. */
#define camper_setup FN(0x10c884, void, P<u8>, u32)
#define camper_movein FN(0x10ef44 | 1, int, P<u8>, int) /* Thumb: a camper who agreed moves in -> slot or < 0 */
int c_camper_movein(P<u8> villagers, int arg) { /* Thumb bl at 0x10cb60, in the day's move-ins */
    int s = camper_movein(villagers, arg);
    installed(s);
    return s;
}
int c_camper(P<u8> rec, u32 id) {
    Local<u16> v;
    *v = static_cast<u16>(id);
    maybe_custom(v);
    camper_setup(rec, *v);
    return 0;
}

/* ---- the debug menu: replace a resident with a custom villager -------------------------------------------- */
/* (the C code's cvil_folder and cvil_species are left out: nothing calls them, the mod's build drops them) */
P<const u16> cvil_name(int i) {
    return i >= 0 && i < cvil_count ? P<const u16>(GuestOf(&vils[i].name[0])) : P<const u16>();
}
/* where custom villager i is: 0 nowhere, 1 in town, 2 moving in, 3 at the campsite */
int cvil_status(int i) {
    for (u32 k = 0; k < dat.n; k++) {
        if (vil_of[k] == i) {
            return in_town(dat.a[k].stock) ? 1 : dat.a[k].stock == planned_id() ? 2 : 3;
        }
    }
    return 0;
}
/* Custom villager i camps at the campsite today (whoever camps there now leaves). The tent is only built when the
   town loads: it shows after the save is reloaded. 0: done; 1: no free stock villager of its species; 2: no room in
   the alias table; 5: already here (in town, moving in or camping); 6: no campsite. */
int cvil_camp(int i) {
    P<u8> s = SAVE_BUF;
    if (!s || i < 0 || i >= cvil_count || !cp_rec(0)) {
        return 2;
    }
    if (!FN(0x3094f0, int, int)(0xc6) && !FN(0x3094f0, int, int)(0x5f)) {
        return 6;
    }
    prune();
    if (cvil_status(i)) {
        return 5;
    }
    int old = alias_of_id(camper_id()); /* a custom camper makes way */
    if (old < 0 && dat.n >= ALIAS_MAX) {
        return 2;
    }
    u32 id = free_stock_of(&vils[i]);
    if (id >= NSTOCK) {
        return 1;
    }
    *P<u32>(s + SLOTS + 0x172f0) &= ~0x10u; /* not (yet) agreed to move in */
    FN(0x308354 | 1, void, P<u8>)(s + CAMPER); /* (Thumb) the game's record clear */
    if (old >= 0) {
        remove_alias(old);
    }
    take_alias(i, id);
    camper_setup(s + CAMPER, id); /* the game's own camper setup */
    fix_crc();
    return 0;
}
/* Custom villager i moves into the town's empty plot the next day, the way an invited camper does. 0: planned;
   1: no free stock villager of its species; 2: no room; 4: someone else is already moving in; 5: already here. */
int cvil_plan(int i) {
    P<u8> s = SAVE_BUF;
    if (!s || i < 0 || i >= cvil_count || !cp_rec(0)) {
        return 2;
    }
    prune();
    if (dat.n >= ALIAS_MAX) {
        return 2;
    }
    if (cvil_status(i)) {
        return 5;
    }
    if (planned_id() != 0xffff) {
        return 4;
    }
    int free = 0;
    for (int k = 0; k < 10; k++) {
        if (*P<u16>(slot_ptr(k) + 0x2c) == 0xffff) {
            free = 1;
        }
    }
    if (!free) {
        return 2;
    }
    u32 id = free_stock_of(&vils[i]);
    if (id >= NSTOCK) {
        return 1;
    }
    take_alias(i, id);
    *P<u16>(s + PLANNED) = static_cast<u16>(id);
    fix_crc();
    return 0;
}
int cvil_town_full() {
    if (!SAVE_BUF) {
        return 1;
    }
    for (int k = 0; k < 10; k++) {
        if (*P<u16>(slot_ptr(k) + 0x2c) == 0xffff) {
            return 0;
        }
    }
    return 1;
}

/* Custom villager i moves into slot (0..9), replacing whoever lives there. 0: done; 1: no free stock villager of its
   species to borrow; 2: bad arguments or no room in the table; 5: it already lives here. Nothing changes unless it
   succeeds. */
int cvil_replace(int i, int slot) {
    P<u8> s = SAVE_BUF;
    if (!s || i < 0 || i >= cvil_count || slot < 0 || slot > 9 || !cp_rec(0)) {
        return 2;
    }
    prune();
    if (cvil_status(i)) {
        return 5;
    }
    P<u8> sl = slot_ptr(slot);
    int old = alias_of_id(*P<u16>(sl + 0x2c)); /* the old resident's alias goes */
    if (old < 0 && dat.n >= ALIAS_MAX) {
        return 2;
    }
    u32 id = free_stock_of(&vils[i]); /* (the old resident's ID is still in town: not picked) */
    if (id >= NSTOCK) {
        return 1;
    }
    if (old >= 0) {
        remove_alias(old);
    }
    take_alias(i, id);
    slot_init(sl, id, 0, save_root() + 0x62138); /* the game's own new-villager setup */
    installed(slot);
    return 0;
}

/* ---- the debug menu's Residents page --------------------------------------------------------------------------
   Buildings: save +0x4BE88, 58 x {u16 id, u8 x, u8 y} (0xfc: none), under the CRC at +0x4BE80 (+0x44B8). A villager
   in slot s lives in building 0x08 + s. x, y: tiles of the 7x6-acre map (world position / 32). The house
   (Strc/data/hobj/npc_house, a 16x16 grid around it) covers x-2..x+2, y-2..y+2, with its path at x-1..x+1, y+3; the
   door faces +y. A villager's whereabouts: slot +0x250e (1: at home for the day, set each morning by FUN_0010e7ac)
   and +0x250f (0 out in town, 2 at home, others: shops and the like, see FUN_006a183c). Changes show when the town
   is next loaded (a trip into a building). */
#define BUILDINGS 0x4BE88
#define NBUILD 58
#define rec_clear FN(0x308354 | 1, void, P<u8>) /* Thumb: a villager record emptied */
#define cur_map FN(0x6a5e34, P<void>)
#define item_at FN(0x2feb00, P<u32>, P<void>, int, int, int) /* (map, x, y, layer) */
#define world_tile FN(0x3171b4, void, P<int>, P<int>, P<void>)
P<u8> building(int id) { /* its entry, or 0 */
    P<u8> b = SAVE_BUF ? SAVE_BUF + BUILDINGS : P<u8>();
    for (int i = 0; b && i < NBUILD; i++) {
        if (*P<u16>(b + 4 * i) == id) {
            return b + 4 * i;
        }
    }
    return 0;
}
P<u8> building_free() {
    P<u8> b = SAVE_BUF ? SAVE_BUF + BUILDINGS : P<u8>();
    for (int i = 0; b && i < NBUILD; i++) {
        if (*P<u16>(b + 4 * i) == 0xfc) {
            return b + 4 * i;
        }
    }
    return 0;
}
u16 res_id(int s) {
    P<u8> sl = slot_ptr(s);
    return sl ? static_cast<u16>(*P<u16>(sl + 0x2c)) : 0xffff;
}
int res_home(int s) {
    P<u8> sl = slot_ptr(s);
    return sl && sl[0x250f] == 2;
}
/* where the player stands, as building tiles; 0 outside the town */
int player_tile(int* x, int* y) {
    P<u8> pl = player_get_local(4, 0);
    if (!pl || !village()) {
        return 0;
    }
    *x = static_cast<int>(*P<float>(pl + 0x14) / 32.0f);
    *y = static_cast<int>(*P<float>(pl + 0x1c) / 32.0f);
    return 1;
}
/* House of slot s goes to (x, y), path where the player stands. 0 done; 1 not in town; 2 too close to another
   building (named in *other); 3 off the map; 4 no building table room */
int put_house(int s, int x, int y, P<u16> other) {
    if (x < 18 || x > 93 || y < 18 || y > 77) {
        return 3; /* inside the land acres, clear of the edges */
    }
    P<u8> b = SAVE_BUF + BUILDINGS, mine = building(0x08 + s);
    for (int i = 0; i < NBUILD; i++) {
        P<u8> e = b + 4 * i;
        u16 id = *P<u16>(e);
        if (id == 0xfc || e == mine) {
            continue;
        }
        int dx = e[2] - x, dy = e[3] - y;
        if (dx < 0) {
            dx = -dx;
        }
        if (dy < 0) {
            dy = -dy;
        }
        if (dx < 5 && dy < 6) { /* (5 wide, 6 deep with the path) */
            *other = id;
            return 2;
        }
    }
    if (!mine) {
        mine = building_free();
    }
    if (!mine) {
        return 4;
    }
    *P<u16>(mine) = static_cast<u16>(0x08 + s);
    mine[2] = static_cast<u8>(x);
    mine[3] = static_cast<u8>(y);
    P<void> map = cur_map(); /* the ground under it: nothing left lying there */
    for (int dy = -2; map && dy <= 3; dy++) {
        for (int dx = -2; dx <= 2; dx++) {
            if (dy == 3 && (dx < -1 || dx > 1)) {
                continue;
            }
            Local<float[3]> w;
            w[0] = (x + dx) * 32.0f + 16.0f;
            w[1] = 0.0f;
            w[2] = (y + dy) * 32.0f + 16.0f;
            Local<int[2]> t;
            world_tile(t.ptr(), t.ptr() + 1, w);
            P<u32> it = item_at(map, t[0], t[1], 0);
            if (it) {
                *it = (*it & 0xffff0000u) | 0x7ffe;
            }
        }
    }
    return 0;
}
int res_move_house(int s, P<u16> other) {
    int x, y;
    if (s < 0 || s > 9 || res_id(s) == 0xffff) {
        return 4;
    }
    if (!player_tile(&x, &y)) {
        return 1;
    }
    int r = put_house(s, x, y - 3, other);
    if (!r) {
        fix_crc();
    }
    return r;
}
/* A villager moves into the first free slot at once, house where the player stands: stock villager id (ci < 0), or
   custom villager ci borrowing a free stock ID of its species. 0 done; 1 not in town; 2 too close (other); 3 off
   the map; 4 no room; 5 already here; 6 not a villager (or its species all in use) */
int add_now(u32 id, int ci, P<u16> other) {
    int x, y;
    prune();
    if (ci >= 0) {
        if (ci >= cvil_count) {
            return 6;
        }
        if (cvil_status(ci)) {
            return 5;
        }
        if (dat.n >= ALIAS_MAX) {
            return 4;
        }
        id = free_stock_of(&vils[ci]);
        if (id >= NSTOCK) {
            return 6;
        }
    } else {
        if (!cp_rec(id) || (cp_rec(id)[0x1c] & 0x0f)) {
            return 6;
        }
        if (taken(id)) {
            return 5;
        }
    }
    if (!player_tile(&x, &y)) {
        return 1;
    }
    y -= 3; /* the player stands on the path */
    int s = -1;
    for (int k = 0; k < 10 && s < 0; k++) {
        if (res_id(k) == 0xffff) {
            s = k;
        }
    }
    if (s < 0) {
        return 4;
    }
    if (x < 18 || x > 93 || y < 18 || y > 77) {
        return 3;
    }
    for (int i = 0; i < NBUILD; i++) { /* check the spot before anything changes */
        P<u8> e = SAVE_BUF + BUILDINGS + 4 * i;
        u16 bid = *P<u16>(e);
        if (bid == 0xfc || bid == 0x08 + s) {
            continue;
        }
        int dx = e[2] - x, dy = e[3] - y;
        if (dx < 5 && dx > -5 && dy < 6 && dy > -6) {
            *other = bid;
            return 2;
        }
    }
    if (!building(0x08 + s) && !building_free()) {
        return 4;
    }
    if (ci >= 0) {
        take_alias(ci, id); /* (its records patched before the setup reads them) */
    }
    Local<u16> v;
    *v = static_cast<u16>(id);
    int got = install_stock(SAVE_BUF + SLOTS, v, 0); /* the game's setup, as a settled resident */
    if (got < 0 || got > 9) {
        prune();
        return 4;
    }
    put_house(got, x, y, other);
    P<u8> sl = slot_ptr(got);
    sl[0x2508] = 0; /* moved in, at home */
    sl[0x250e] = 1;
    sl[0x250f] = 2;
    installed(got); /* a custom one: its house template and items */
    fix_crc();
    return 0;
}
int res_add(u32 id, P<u16> other) {
    return add_now(id, -1, other);
}
int res_add_custom(int ci, P<u16> other) {
    return add_now(0, ci, other);
}
/* Slot s moves out now: record and house gone. 0 done; 4 empty slot */
int res_remove(int s) {
    if (s < 0 || s > 9 || res_id(s) == 0xffff) {
        return 4;
    }
    rec_clear(slot_ptr(s));
    P<u8> b = building(0x08 + s);
    if (b) {
        *P<u16>(b) = 0xfc;
        b[2] = b[3] = 0;
    }
    prune(); /* a custom villager's borrowed ID goes back */
    fix_crc();
    return 0;
}
/* Slot s (or every resident, s < 0) at home (1) or out in town (0) */
void res_where(int s, int home) {
    for (int k = s < 0 ? 0 : s; k <= (s < 0 ? 9 : s); k++) {
        P<u8> sl = slot_ptr(k);
        if (!sl || res_id(k) == 0xffff) {
            continue;
        }
        sl[0x250e] = home ? 1 : 0;
        sl[0x250f] = home ? 2 : 0;
    }
    fix_crc();
}
/* the stock villagers who could move in now (not in town, not borrowed, not planned or camping, not special), in ID
   order; their count */
int res_candidates(P<u16> out, int max) {
    int n = 0;
    prune();
    for (u32 id = 0; id < NSTOCK && n < max; id++) {
        P<u8> c = cp_rec(id);
        if (c && !(c[0x1c] & 0x0f) && !taken(id)) {
            out[n++] = static_cast<u16>(id);
        }
    }
    return n;
}
P<const char> res_species(u32 id) {
    P<u8> c = cp_rec(id);
    return c && c[2] < 35 ? GS(species_names[c[2]]) : GS("");
}

} // namespace

/// The json reader's name lookup as used here (species, personalities, wall sides): the C code's own name_index
/// (blob/items.c, on a list of the same names in the game's memory) and this file's, for every list and a few strings
/// that are names and some that are not.
Needs need_name_index{"name_index"};
int TestVillagers() {
    int differ = 0, n = 0;
    static const char* const probe[] = {"\"cat\"", "\"Deer\"", "\"bear cub\"", "\"uchi\"", "\"lazy\"", "\"front\"",
                                        "\"\"", "cat", "\"cats\"", "\"sisterly\""};
    const auto theirs = [](const char* p, const char* const* names, int count) {
        Local<u32[35]> list;
        for (int i = 0; i < count; i++) {
            list[i] = GS(names[i]).a;
        }
        return FN(Sym("name_index"), int, P<const char>, P<void>, int)(GS(p), list, count);
    };
    for (const char* p : probe) {
        differ += name_index(GS(p), species_names, 35) != theirs(p, species_names, 35);
        differ += name_index(GS(p), pers_names, 8) != theirs(p, pers_names, 8);
        differ += name_index(GS(p), side_names, 4) != theirs(p, side_names, 4);
        n += 3;
    }
    LOG_INFO(Core_ARM11, "native port: villagers: {} custom villagers loaded ({} skipped), {} of {} name lookups differ",
             cvil_count, cvil_bad, differ, n);
    return differ ? 1 : 0;
}

bool InstallVillagers() {
    return InstallFile("villagers", {{"has_file", ENTRY(has_file)},
                                     {"load_vil", ENTRY(load_vil)},
                                     {"cvil_init", ENTRY(cvil_init)},
                                     {"cvil_save", ENTRY(cvil_save)},
                                     {"cvil_load", ENTRY(cvil_load)},
                                     {"cvil_name_of_id", ENTRY(cvil_name_of_id)},
                                     {"c_npc_text", ENTRY(c_npc_text)},
                                     {"c_npc_model", ENTRY(c_npc_model)},
                                     {"c_room_template", ENTRY(c_room_template)},
                                     {"c_movein", ENTRY(c_movein)},
                                     {"c_movein_planned", ENTRY(c_movein_planned)},
                                     {"c_camper_movein", ENTRY(c_camper_movein)},
                                     {"c_camper", ENTRY(c_camper)},
                                     {"cvil_name", ENTRY(cvil_name)},
                                     {"cvil_status", ENTRY(cvil_status)},
                                     {"cvil_camp", ENTRY(cvil_camp)},
                                     {"cvil_plan", ENTRY(cvil_plan)},
                                     {"cvil_town_full", ENTRY(cvil_town_full)},
                                     {"cvil_replace", ENTRY(cvil_replace)},
                                     {"res_id", ENTRY(res_id)},
                                     {"res_home", ENTRY(res_home)},
                                     {"res_move_house", ENTRY(res_move_house)},
                                     {"res_add", ENTRY(res_add)},
                                     {"res_add_custom", ENTRY(res_add_custom)},
                                     {"res_remove", ENTRY(res_remove)},
                                     {"res_where", ENTRY(res_where)},
                                     {"res_candidates", ENTRY(res_candidates)},
                                     {"res_species", ENTRY(res_species)}});
}

} // namespace Native::Port
