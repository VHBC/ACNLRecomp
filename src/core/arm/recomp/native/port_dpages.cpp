// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The mod's blob/dpages.c, ported (port.h).

   Pattern pages: the pocket design screen has 13 pages of 10 instead of one.

   A player's designs: 10 records of 0x870 bytes at player + 0x2c, then the slot order (10 bytes, +0x5460). Everything
   (wear, edit, display, the storage screen) reads those by slot, so a page is a copy swapped into them: page 0 is the
   player's own 10 (the save always holds these: dpage_stage puts them back around the save's staging copy, kept in
   dhome meanwhile), pages 1..12 are the town's, kept in vins_pages.dat.

   A design on the ground is map item 0x9d (FUN_00768c28); flags: slot bits 0-3 (FUN_0076bac4), owner bits 4-7
   (FUN_0076b1e0, whose only caller is the draw setup; a player 0-3), type bits 8-11 (0 = a player's), rotation above.
   FUN_0058faa0 makes it index = slot + owner * 10 at object +0x11e, and the draw callback 0x5901dc writes
   table[index] (GPU addresses, *(*0x94ee4c + 0xc) + 0x2b28, 40 entries filled by FUN_005a2750) >> 3 to the texture
   address register. So here a tile of page p > 0 has owner p + 3 (c_place_design, the item built at 0x598340),
   index 40 up (c_tile_owner, limit at 0x590110) and c_tile_tex gives the address from our own table, of textures
   we make: 32 x 32, 16 bits, FUN_001c4bc8(ctx {pixels, w, h}, x, y, colour) writes one, palette bytes +0x58, 4-bit
   pixels +0x6c, colours u16 at 0x95c010 (as FUN_0070bd74). That write keeps each pixel's low 4 bits: they are the
   surface of the texture's mask (MyDesign/spc_msk/32x32/myD_msk_004, varying per pixel; all 15 washed the tiles
   out, seen), so they are taken from a stock tile texture the first time the town has them (dmask).
   Page 0's textures of the local player are the stock ones while page 0 is in; on another page the stock ones follow
   the records (edits go to FUN_006ab0b0, a reload reads them), so its tiles use a copy of ours (made on leaving page
   0), edits go to our texture (c_dsn_refresh) and on coming back the stock ones are refreshed. FUN_006aaf98 (a design
   changed: furniture showing it) is the page 0 designs' business only (c_dsn_tiles).

   In the port: the pages, dhome and the texture tables are in the arena (the game is handed &dtex[k] and
   &dvar[v].addr); the styles' scratch arrays are the program's own (nothing of the game's ever points at them).
   dopt_table (the pocket screen's option handlers, build_mod.py points the game at it) stays in the C code; the
   handlers it lists are replaced by name. */

#include <cstdlib>
#include <cstring>
#include <vector>
#include "common/logging/log.h"
#include "core/arm/recomp/native/port_game.h"

namespace Native::Port {

namespace {

#define DP_PAGES 13
#define DP_LIVE 0x546a /* records + slot order */
#define DP_STRIDE 0x5470
#define DP_TEX (DP_PAGES * 10) /* textures: page 0, then the town's pages */
#define DP_OWNERS 40           /* then the save's four players' page 0 designs, by tile index */
#define DP_ALL (DP_TEX + DP_OWNERS)
#define DP_TEX_BYTES 0x800
#define DP_MAGIC 0x53475056u /* "VPGS" */
#define DP_PATH "/vins_pages.dat"
#define save_write FN(0x1b8e44, int, P<const char>, int, P<const void>, u32, int)
#define save_read FN(0x1b8b74, int, P<const char>, int, P<void>, u32)
#define local_index FN(0x2ff8b0, int, int)
#define refresh_all FN(0x6ab0b0, void, P<u8>)
#define gfx_alloc FN(0x616fd8, P<void>, P<u8>, u32, u32, u32, u32)
#define gfx_phys FN(0x1435b4, u32, P<void>)
#define put_pixel FN(0x1c4bc8, void, P<u32>, u32, u32, u32)
#define tex_offset FN(0x757aa0, int, P<u32>, u32, u32)
#define find_pane FN(0x56878c, P<u8>, P<void>, P<const char>)

struct VP {
    u32 magic, version;
    u8 page[DP_PAGES - 1][DP_STRIDE];
};
static_assert(sizeof(VP) == 8 + (DP_PAGES - 1) * DP_STRIDE);
PORT_VAR(VP, vp);
#define vp (v_vp.get())
/* vins_pages.dat is there but could not be read (save_read: 1 read, 5 no such file, other: a failure; or it is not
   ours): never written this session, so its page designs are not replaced by empty pages (2026-11-26) */
PORT_VAR(int, dp_keep);
#define dp_keep (v_dp_keep.get())
PORT_VAR(u8[DP_STRIDE], dhome);
#define dhome (v_dhome.get())
BLOB_VAR(int, dpage); /* the page in the player's records */
#define dpage (v_dpage.get())
PORT_VAR(int, dlocal); /* the local player's index, while dpage != 0 */
#define dlocal (v_dlocal.get())
PORT_VAR(P<u16>, dtex_mem); /* DP_TEX textures, GPU memory */
#define dtex_mem (v_dtex_mem.get())
PORT_VAR(u32[DP_ALL], dtex); /* their GPU addresses (0: not made) */
#define dtex (v_dtex.get())
PORT_VAR_INIT(int, dbuild, DP_TEX); /* textures still to make, from here */
#define dbuild (v_dbuild.get())
PORT_VAR(u16[DP_TEX_BYTES / 2], dmask); /* the low 4 bits of a stock tile texture */
#define dmask (v_dmask.get())
PORT_VAR(int, dmask_ok);
#define dmask_ok (v_dmask_ok.get())
PORT_VAR(u8[DP_ALL], dtrans); /* the texture has transparent pixels */
#define dtrans (v_dtrans.get())
PORT_VAR(int, dwas_live); /* a player was loaded: back at the title, the save may be newer */
#define dwas_live (v_dwas_live.get())

void edit_tick();
P<u8> live() {
    P<u8> pl = *P<P<u8>>(0xaaef18 + 0x234);
    return pl ? pl + 0x2c : P<u8>();
}
P<u8> home() {
    return GuestOf(&dhome[0]);
}
P<u8> buf(int p) {
    return p ? GuestOf(&vp.page[p - 1][0]) : home();
}
void copy(P<u8> d, P<const u8> s, u32 n) {
    std::vector<u8> tmp(n);
    ReadBytes(s.a, tmp.data(), n);
    WriteBytes(d.a, tmp.data(), n);
}
int blank(P<const u8> b) { /* no slot order yet */
    return b[0x5460] == b[0x5461];
}
/* A tile index below 40 -> the design, from the save (FUN_002fb96c's layout). In memory the local player's records
   are the page in use, on the title screen too: page 0 is in dhome then. */
P<const u8> save_rec(u32 idx) {
    if (dpage && static_cast<int>(idx / 10) == dlocal) {
        return home() + (idx % 10) * 0x870;
    }
    P<u8> save = *P<P<u8>>(0x95bf74);
    return save ? P<const u8>(save + 0xa0 + (idx / 10) * 0xa480 + 0x2c + (idx % 10) * 0x870) : P<const u8>();
}
#define design_reset FN(0x1b3684, void, P<u8>) /* the game's blank design: type 9, default palette and pixels and \
                                                  name, this player's ownership (+0x2a..) */

/* A design's edge style: byte +0x6a of the record, zero in stock designs and spare in the format, so it goes
   wherever the design goes. It only colours the texture, the design's pixels stay as drawn. Regular 0.

   Inset and Bumpy are lit by the game's sun. FUN_002d6bc8 turns the town's light once a day around a fixed height,
   from the clock: towards the sun (0.5 sin t, 0.87, -0.5 cos t) with t the fraction of the day, so east at 6, south
   (behind the camera) at noon, west at 18. Its east and west are used as they are, but south is not: lit from the
   bottom of the picture a bump reads as a dent and the other way round (seen), so the light here always comes partly
   from the top of the picture. A height comes from the distance to the edge through a profile (a rounded shoulder
   for Bumpy; for Inset a rim falling inwards and a middle swelling back, a pillow), blurred so the pixel steps of
   the edge don't show in it, and each pixel is shaded by how much its slope faces the light, with a little dither as
   the texture has 16 levels a channel. sun_step goes up 64 times a day, and dpage_tick then lights the styled
   textures again, so the bright side swings across with the day. Outline adds a dark pixel outside the edge.

   Inset and Bumpy are Photoshop's Pillow Emboss and Emboss: the height runs across the edge and the ground beside
   the shape is lit too. Bumpy is one ramp up over the edge, Inset a groove along it. On a transparent pixel the
   light is white or black through its alpha, which has only levels 1 to 3 (see c_tile_fade), so it is dithered, and
   it stops at the tile. Inset2 and Bumpy2 are the pillow and shoulder inside the shape only.

   What lies past a tile's border depends on what is beside that tile, which one texture cannot know, and a path's
   pieces are different designs. So the effect is worked out on a bigger canvas, the tile and TX_M pixels of each of
   the eight tiles around it: their real pixels, a design's, or nothing (an edge) for anything else. A texture alone
   assumes it is surrounded by itself. c_tile_tex looks at the eight (tile_word), and a tile with other neighbours
   uses a copy made for them, kept in the dvar textures. */
#define DESIGN_STYLE 0x6a
BLOB_VAR(int, style_strength); /* percent, all the styles: the debug menu's Switches (not saved) */
#define style_strength (v_style_strength.get())
enum { STYLE_REGULAR, STYLE_INSET, STYLE_BUMPY, STYLE_OUTLINE, STYLE_INSET2, STYLE_BUMPY2, STYLES };
#define TX_M 6 /* pixels of the tiles around: more than the effect reaches */
#define TX_N (32 + 2 * TX_M)
const signed char sin64[64] = {0,   6,   12,  19,  24,  30,  36,  41,  45,  49,  53,  56,  59,  61,  63,  64,
                               64,  64,  63,  61,  59,  56,  53,  49,  45,  41,  36,  30,  24,  19,  12,  6,
                               0,   -6,  -12, -19, -24, -30, -36, -41, -45, -49, -53, -56, -59, -61, -63, -64,
                               -64, -64, -63, -61, -59, -56, -53, -49, -45, -41, -36, -30, -24, -19, -12, -6};
int sun_step() {
    P<const u8> c = FN(0x2fb378, P<const u8>)(); /* as FUN_002d6bc8: +7 hour, +8 minute, +9 second */
    return (c[7] * 3600 + c[8] * 60 + c[9]) * 64 / 86400 & 63;
}
u16 shade(u32 c, int k, int dither) { /* RGB in the top 12 bits; k / 64 towards white, or black if negative */
    u32 out = c & 0xf;
    for (int s = 4; s < 16; s += 4) {
        int v = static_cast<int>((c >> s) & 0xf) * 17;
        v = k > 0 ? v + (255 - v) * k / 64 : v * (64 + k) / 64;
        v = (v + dither) / 17;
        out |= static_cast<u32>(v > 15 ? 15 : v) << s;
    }
    return static_cast<u16>(out);
}
u8 tx_solid[32][32];
u8 tx_hole[TX_N][TX_N], tx_d[TX_N][TX_N], tx_o[TX_N][TX_N], tx_h[TX_N][TX_N], tx_t[TX_N][TX_N];
signed char tx_glow[32][32]; /* on a transparent pixel: white above 0, black below, alpha level */
u16 tx_col[32][32];
void tx_chamfer(u8 (*D)[TX_N]) { /* distances: 3 a pixel, 4 a diagonal */
    for (int y = 1; y < TX_N - 1; y++) {
        for (int x = 1; x < TX_N - 1; x++) {
            int d = D[y][x], n;
            if ((n = D[y][x - 1] + 3) < d) {
                d = n;
            }
            if ((n = D[y - 1][x] + 3) < d) {
                d = n;
            }
            if ((n = D[y - 1][x - 1] + 4) < d) {
                d = n;
            }
            if ((n = D[y - 1][x + 1] + 4) < d) {
                d = n;
            }
            D[y][x] = static_cast<u8>(d);
        }
    }
    for (int y = TX_N - 2; y > 0; y--) {
        for (int x = TX_N - 2; x > 0; x--) {
            int d = D[y][x], n;
            if ((n = D[y][x + 1] + 3) < d) {
                d = n;
            }
            if ((n = D[y + 1][x] + 3) < d) {
                d = n;
            }
            if ((n = D[y + 1][x + 1] + 4) < d) {
                d = n;
            }
            if ((n = D[y + 1][x - 1] + 4) < d) {
                d = n;
            }
            D[y][x] = static_cast<u8>(d);
        }
    }
}
/* height across the edge: inside minus outside, thirds of a pixel, from -12: Inset's groove, Bumpy's ramp */
const u8 across[2][25] = {{255, 255, 255, 255, 246, 223, 189, 149, 106, 66, 32, 9, 0, 9, 32, 66, 106, 149, 189, 223,
                           246, 255, 255, 255, 255},
                          {0, 0, 0, 0, 2, 9, 19, 32, 48, 66, 86, 106, 128, 149, 169, 189, 207, 223, 236, 246, 253, 255,
                           255, 255, 255}};
/* height by distance to the edge in thirds of a pixel */
const u8 profile[2][31] = {{255, 240, 201, 149, 92, 43, 9, 0, 3, 8, 17, 27, 39, 51, 64, 76,
                            88, 98, 106, 112, 115, 115, 115, 115, 115, 115, 115, 115, 115, 115, 115},
                           {0, 4, 15, 32, 54, 79, 106, 135, 163, 189, 212, 232, 246, 254, 255, 255,
                            255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255}};
#define TX_E(x, y) tx_hole[(y) + TX_M][(x) + TX_M] /* in the tile's own coordinates */
void tex_style(u32 style) {
    if (style == STYLE_OUTLINE) {
        static const signed char side[4][2] = {{0, -1}, {-1, 0}, {1, 0}, {0, 1}};
        for (int y = 0; y < 32; y++) {
            for (int x = 0; x < 32; x++) {
                if (!TX_E(x, y)) { /* a hole just past the border: no room outside, so just inside */
                    if ((x == 0 && TX_E(-1, y)) || (x == 31 && TX_E(32, y)) || (y == 0 && TX_E(x, -1)) ||
                        (y == 31 && TX_E(x, 32))) {
                        tx_col[y][x] = shade(tx_col[y][x], -32 * style_strength / 100, 8);
                    }
                    continue;
                }
                for (int k = 0; k < 4; k++) {
                    int nx = x + side[k][0], ny = y + side[k][1];
                    if (nx < 0 || ny < 0 || nx > 31 || ny > 31 || TX_E(nx, ny)) {
                        continue;
                    }
                    tx_col[y][x] = shade(tx_col[ny][nx], -32 * style_strength / 100, 8);
                    tx_solid[y][x] = 1;
                    break;
                }
            }
        }
        return;
    }
    int both = style == STYLE_INSET || style == STYLE_BUMPY;
    int bumpy = style == STYLE_BUMPY || style == STYLE_BUMPY2;
    for (int y = 0; y < TX_N; y++) {
        for (int x = 0; x < TX_N; x++) {
            tx_d[y][x] = tx_hole[y][x] ? 0 : 30;
            tx_o[y][x] = tx_hole[y][x] ? 30 : 0;
        }
    }
    tx_chamfer(tx_d);
    if (both) {
        tx_chamfer(tx_o);
    }
    for (int y = 0; y < TX_N; y++) {
        for (int x = 0; x < TX_N; x++) {
            if (both) {
                int in = tx_d[y][x] > 12 ? 12 : tx_d[y][x], out = tx_o[y][x] > 12 ? 12 : tx_o[y][x];
                tx_h[y][x] = across[bumpy][in - out + 12];
            } else {
                tx_h[y][x] = profile[bumpy][tx_d[y][x] > 30 ? 30 : tx_d[y][x]];
            }
        }
    }
    for (int pass = 0, passes = both || bumpy ? 2 : 1; pass < passes; pass++) { /* 1 2 1 each way */
        for (int y = 0; y < TX_N; y++) {
            for (int x = 0; x < TX_N; x++) {
                int v = 0;
                for (int dy = -1; dy <= 1; dy++) {
                    for (int dx = -1; dx <= 1; dx++) {
                        int ny = y + dy, nx = x + dx;
                        if (ny < 0) {
                            ny = 0;
                        } else if (ny >= TX_N) {
                            ny = TX_N - 1;
                        }
                        if (nx < 0) {
                            nx = 0;
                        } else if (nx >= TX_N) {
                            nx = TX_N - 1;
                        }
                        v += tx_h[ny][nx] << ((dx == 0) + (dy == 0));
                    }
                }
                tx_t[y][x] = static_cast<u8>(v / 16);
            }
        }
        for (int y = 0; y < TX_N; y++) {
            for (int x = 0; x < TX_N; x++) {
                tx_h[y][x] = tx_t[y][x];
            }
        }
    }
    int step = sun_step(), cosine = sin64[(step + 16) & 63];
    int sx = sin64[step], sz = -(38 + (cosine < 0 ? -cosine : cosine) * 26 / 64), gain = both ? 245 : bumpy ? 265 : 272;
    static const u8 bayer[2][2] = {{2, 10}, {14, 6}};
    for (int y = 0; y < 32; y++) {
        for (int x = 0; x < 32; x++) {
            if (TX_E(x, y) && !both) {
                continue;
            }
            int ex = x + TX_M, ey = y + TX_M;
            int gx = tx_h[ey][ex + 1] - tx_h[ey][ex - 1], gy = tx_h[ey + 1][ex] - tx_h[ey - 1][ex];
            int k = -(gx * sx + gy * sz) / gain; /* sixty-fourths: the slope against the light */
            if (k > 26) {
                k = 26;
            }
            if (k < -26) {
                k = -26;
            }
            k = k * style_strength / 100;
            if (TX_E(x, y)) { /* the ground beside it */
                int a = k < 0 ? -k : k, level = (a + bayer[y & 1][x & 1]) / 22;
                if (level > 2) {
                    level = 2;
                }
                tx_glow[y][x] = static_cast<signed char>(k < 0 ? -level : level);
            } else if (k) {
                tx_col[y][x] = shade(tx_col[y][x], k, bayer[y & 1][x & 1]);
            }
        }
    }
}
/* one design -> t; 1: it has transparent pixels. around: the nine designs, top left first, the middle being rec,
   0: none there; no around: surrounded by itself. */
int tex_fill(P<const u8> rec, P<u16> t, const P<const u8>* around) {
    u16 init[DP_TEX_BYTES / 2];
    for (int k = 0; k < DP_TEX_BYTES / 2; k++) {
        init[k] = static_cast<u16>(dmask_ok && dmask[k] ? dmask[k] : dmask_ok ? 1 : 4); /* > 0: kept */
    }
    WriteBytes(t.a, init, DP_TEX_BYTES);
    Local<u32[3]> ctx;
    ctx[0] = t.a;
    ctx[1] = 32;
    ctx[2] = 32;
    u8 r[0x870];
    ReadBytes(rec.a, r, sizeof r);
    u16 colours[15];
    for (int i = 0; i < 15; i++) {
        colours[i] = *P<u16>(0x95c010 + 2u * r[0x58 + i]);
    }
    u8 g[32][32]; /* the pixels */
    int clear = 0;
    for (u32 y = 0; y < 32; y++) {
        for (u32 x = 0; x < 32; x++) {
            u32 b = r[0x6c + y * 16 + (x >> 1)];
            g[y][x] = static_cast<u8>(x & 1 ? b >> 4 : b & 0xf);
            if (g[y][x] == 0xf) {
                clear = 1;
            }
            tx_solid[y][x] = g[y][x] != 0xf;
            tx_glow[y][x] = 0;
            tx_col[y][x] = colours[g[y][x] == 0xf ? 0 : g[y][x]];
        }
    }
    u32 style = r[DESIGN_STYLE];
    if (style && style < STYLES) {
        static u8 pix[9][0x200]; /* the nine's pixels */
        bool have[9];
        for (int i = 0; i < 9; i++) {
            P<const u8> a = around ? around[i] : rec;
            have[i] = a.a != 0;
            if (have[i]) {
                ReadBytes(a.a + 0x6c, pix[i], 0x200);
            }
        }
        for (int ey = 0; ey < TX_N; ey++) {
            int ty = ey - TX_M, cy = ty < 0 ? 0 : ty > 31 ? 2 : 1, wy = ty & 31;
            for (int ex = 0; ex < TX_N; ex++) {
                int tx = ex - TX_M, cx = tx < 0 ? 0 : tx > 31 ? 2 : 1, wx = tx & 31;
                const int i = cy * 3 + cx;
                if (!have[i]) {
                    tx_hole[ey][ex] = 1;
                    continue;
                }
                u32 b = pix[i][wy * 16 + (wx >> 1)];
                tx_hole[ey][ex] = (wx & 1 ? b >> 4 : b & 0xf) == 0xf;
            }
        }
        tex_style(style);
    }
    for (int y = 0; y < 32; y++) {
        for (int x = 0; x < 32; x++) {
            u32 c = tx_col[y][x];
            if (clear) { /* (see c_tile_fade) coverage in the low alpha values */
                static const signed char ring[8][2] = {{0, -1}, {-1, 0}, {1, 0}, {0, 1},
                                                       {-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
                int op = tx_solid[y][x], cover = op ? 4 : 0, nearc = -1;
                for (int k = 0; k < 8; k++) {
                    int nx = x + ring[k][0], ny = y + ring[k][1], wgt = k < 4 ? 2 : 1;
                    int on = nx < 0 || ny < 0 || nx > 31 || ny > 31 ? op : tx_solid[ny][nx];
                    if (on) {
                        cover += wgt;
                    }
                    if (on && nearc < 0 && nx >= 0 && ny >= 0 && nx < 32 && ny < 32) {
                        nearc = tx_col[ny][nx];
                    }
                }
                u32 off = static_cast<u32>(tex_offset(ctx, x, y)), a = static_cast<u32>((cover * 4 + 8) / 16);
                if (cover == 16) {
                    const u32 was = t[off] & 0xf;
                    a = was < 4 ? 4 : was;
                } else if (op && !a) {
                    a = 1;
                }
                int glow = tx_glow[y][x], level = glow < 0 ? -glow : glow;
                if (!op && nearc >= 0) {
                    c = static_cast<u32>(nearc); /* its neighbour's colour: smooth filtering stays clean */
                }
                if (!op && static_cast<u32>(level) > a) { /* the light on the ground */
                    a = static_cast<u32>(level);
                    c = glow > 0 ? 0xfff0 : 0;
                }
                t[off] = static_cast<u16>(a);
            }
            put_pixel(ctx, x, y, c);
        }
    }
    return clear;
}
PORT_VAR(u8[DP_ALL], dstyled); /* the texture has a style */
#define dstyled (v_dstyled.get())
#define DVARS 64     /* textures made for a tile's surroundings */
#define NB_NONE 0xff /* beside it: no design */
PORT_VAR(P<u16>, dvar_mem);
#define dvar_mem (v_dvar_mem.get())
/* k: the texture; nb: the eight around it, top left first (texture or NB_NONE); addr 0 until made, sun the step it
   was lit at */
struct DVar {
    s16 k;
    u8 nb[8], sun, pad;
    u32 addr, used;
};
static_assert(sizeof(DVar) == 20);
PORT_VAR(DVar[DVARS], dvar);
#define dvar (v_dvar.get())
PORT_VAR(u32, dvar_frame);
#define dvar_frame (v_dvar_frame.get())
void tex_make(P<const u8> rec, int i) { /* one design -> texture i */
    if (!dtex_mem) {
        return;
    }
    P<u16> t = dtex_mem + i * (DP_TEX_BYTES / 2);
    dtrans[i] = static_cast<u8>(tex_fill(rec, t, nullptr));
    dstyled[i] = rec[DESIGN_STYLE] != 0;
    dtex[i] = gfx_phys(t);
    for (int v = 0; v < DVARS; v++) { /* its copies, and those that show it beside them: again */
        int hit = dvar[v].k == i;
        for (int n = 0; n < 8; n++) {
            if (dvar[v].nb[n] == i) {
                hit = 1;
            }
        }
        if (hit) {
            dvar[v].sun = 0xff;
        }
    }
}
void tex_page(P<const u8> b, int p) {
    for (int s = 0; s < 10; s++) {
        tex_make(b + s * 0x870, p * 10 + s);
    }
}

void dpage_go(int p) {
    P<u8> l = live();
    if (!l || p == dpage || p < 0 || p >= DP_PAGES) {
        return;
    }
    copy(buf(dpage), l, DP_LIVE);
    if (!dpage) {
        dlocal = local_index(4);
        tex_page(home(), 0);
    }
    int fresh = p && blank(buf(p));
    if (fresh) {
        for (int s = 0; s < 10; s++) {
            buf(p)[0x5460 + s] = static_cast<u8>(s);
        }
    }
    copy(l, buf(p), DP_LIVE);
    dpage = p;
    if (fresh) { /* (its FUN_006aaf98 is skipped: dpage is set) */
        for (int s = 0; s < 10; s++) {
            design_reset(l + s * 0x870);
        }
        copy(buf(p), l, DP_LIVE);
        tex_page(buf(p), p);
    }
    if (!p) {
        for (int s = 0; s < 10; s++) {
            refresh_all(l + s * 0x870); /* the stock textures again */
        }
    }
}

/* Around the copy every save is made from: the save holds page 0. */
void dpage_stage(int begin) {
    P<u8> l = live();
    if (!dpage || !l) {
        return;
    }
    if (begin) {
        copy(buf(dpage), l, DP_LIVE);
        copy(l, home(), DP_LIVE);
    } else {
        copy(l, buf(dpage), DP_LIVE);
    }
}
void dpage_save() {
    P<u8> l = live();
    if (dpage && l) {
        copy(buf(dpage), l, DP_LIVE);
    }
    vp.magic = DP_MAGIC;
    vp.version = 1;
    if (!dp_keep) {
        save_write(GS(DP_PATH), 0, GuestOf(&vp), static_cast<u32>(sizeof(VP)), 0);
    }
}
void dpage_load() {
    dpage = 0;
    for (int i = 0; i < DP_ALL; i++) {
        dtex[i] = 0;
        dstyled[i] = 0;
    }
    for (int v = 0; v < DVARS; v++) {
        dvar[v].k = -1;
        dvar[v].addr = 0;
    }
    dbuild = 0;
    const int r = save_read(GS(DP_PATH), 0, GuestOf(&vp), static_cast<u32>(sizeof(VP)));
    if (r == 1 && vp.magic == DP_MAGIC && vp.version == 1) {
        dp_keep = 0;
        return;
    }
    dp_keep = r != 5 && (r != 1 || vp.magic != 0);
    if (dp_keep) {
        LOG_CRITICAL(Core_ARM11, "native port: dpages: vins_pages.dat could not be read ({}): left as it is, not "
                                 "written this session",
                     r);
    }
    for (int p = 0; p < DP_PAGES - 1; p++) {
        vp.page[p][0x5460] = vp.page[p][0x5461] = 0; /* none: unused pages */
    }
}

void mask_take() { /* (*0x94ee58 + 0x2b28: the stock table, 0 until built) */
    P<u8> mgr = *P<P<u8>>(0x94ee58);
    u32 t = mgr ? P<u32>(mgr + 0x2b28)[0].get() : 0;
    u32 src = t >= 0x18000000 && t < 0x18600000   ? t + 0x07000000  /* VRAM */
              : t >= 0x20000000 && t < 0x30000000 ? t + 0x10000000 /* device memory */
                                                  : 0;
    if (!src) {
        return;
    }
    u16 tmp[DP_TEX_BYTES / 2];
    ReadBytes(src, tmp, DP_TEX_BYTES);
    for (int k = 0; k < DP_TEX_BYTES / 2; k++) {
        dmask[k] = tmp[k] & 0xf;
    }
    dmask_ok = 1;
    dbuild = 0; /* all of them again */
}
void dpage_gfx() { /* the textures' memory and surface mask, once they can be had */
    if (!dtex_mem && *P<P<u8>>(0x9752ec)) {
        dtex_mem = P<u16>(gfx_alloc(*P<P<u8>>(0x9752ec), 0x10000, 0, 0, DP_ALL * DP_TEX_BYTES));
    }
    if (dtex_mem && !dvar_mem) {
        dvar_mem = P<u16>(gfx_alloc(*P<P<u8>>(0x9752ec), 0x10000, 0, 0, DVARS * DP_TEX_BYTES));
        for (int v = 0; v < DVARS; v++) {
            dvar[v].k = -1;
        }
    }
    if (!dmask_ok) {
        mask_take();
    }
}
P<const u8> tex_rec(int i) { /* texture i's design, 0: none */
    if (i >= DP_TEX) {
        return save_rec(static_cast<u32>(i - DP_TEX));
    }
    int p = i / 10;
    P<const u8> b = !p && !dpage && live() ? P<const u8>(live()) : P<const u8>(buf(p));
    if (blank(b)) {
        return 0;
    }
    return (p == dpage && live() ? P<const u8>(live()) : b) + (i % 10) * 0x870;
}
void dvar_build(int n, int step) { /* up to n copies still to make */
    if (!dvar_mem) {
        return;
    }
    for (int v = 0; v < DVARS && n > 0; v++) {
        if (dvar[v].k < 0 || dvar[v].sun == step) {
            continue;
        }
        P<const u8> r = tex_rec(dvar[v].k);
        if (r) {
            P<const u8> around[9];
            for (int i = 0, a = 0; i < 9; i++) {
                if (i == 4) {
                    around[i] = r;
                    continue;
                }
                around[i] = dvar[v].nb[a] == NB_NONE ? P<const u8>() : tex_rec(dvar[v].nb[a]);
                a++;
            }
            P<u16> t = dvar_mem + v * (DP_TEX_BYTES / 2);
            tex_fill(r, t, around);
            dvar[v].addr = gfx_phys(t);
            n--;
        }
        dvar[v].sun = static_cast<u8>(step);
    }
}
/* The sun moved: the styled textures and their copies, a couple a frame. */
PORT_VAR_INIT(int, rl_sun, -1);
#define rl_sun (v_rl_sun.get())
PORT_VAR_INIT(int, rl_next, DP_ALL);
#define rl_next (v_rl_next.get())
PORT_VAR(int, rl_strength);
#define rl_strength (v_rl_strength.get())
void relight_tick() {
    int step = sun_step(), n = 0;
    if (step != rl_sun) {
        rl_sun = step;
        rl_next = 0;
    }
    if (rl_strength != style_strength) { /* the slider moved */
        rl_strength = style_strength;
        rl_next = 0;
        for (int v = 0; v < DVARS; v++) {
            dvar[v].sun = 0xff;
        }
    }
    for (; n < 2 && rl_next < DP_ALL; rl_next++) {
        P<const u8> r = dstyled[rl_next] ? tex_rec(rl_next) : P<const u8>();
        if (r) {
            tex_make(r, rl_next);
            n++;
        }
    }
    dvar_frame++;
    dvar_build(3 - n, step);
}
void dpage_tick() { /* every frame: the textures, a few at a time */
    dpage_gfx();
    dlocal = local_index(4);
    edit_tick();
    for (int n = 0; n < 3 && dbuild < DP_TEX && dtex_mem; dbuild++) {
        int p = dbuild / 10, s = dbuild % 10;
        P<const u8> b = !p && !dpage && live() ? P<const u8>(live()) : P<const u8>(buf(p));
        if (blank(b)) {
            continue;
        }
        tex_make((p == dpage && live() ? P<const u8>(live()) : b) + s * 0x870, dbuild);
        n++;
    }
    relight_tick();
}

/* The tile index below 40 is owner * 10 + slot, an owner being one of the save's four players. Designs of the local
   player come from the textures above. The others', and everyone's on the title screen (no player there, so no
   dpage_tick either: it runs from the local player's execute), are made here the first time a tile asks, from the
   save (FUN_002fb96c's layout: *0x95bf74 + 0xa0 + player * 0xa480; a player's designs are at +0x2c, slot = record,
   and the save always holds page 0). Not in a dream town or with others in the session, where the tiles are not
   this save's. */
int save_tiles() {
    return FN(0x305f2c, int)() != 3 && !FN(0x2fc900, int)() && *P<P<u8>>(0x95bf74);
}
int local_tile(u32 idx) {
    return live() && idx / 10 == static_cast<u32>(dlocal);
}
#define cur_map FN(0x6a5e34, P<void>)
BLOB_FN(u32, und_tile, P<void>, int, int); /* under.c */
int tile_tex_of(u32 idx) { /* a tile index -> its texture, -1: none of ours */
    if (idx >= 40) {
        return idx - 30 < DP_TEX ? static_cast<int>(idx) - 30 : -1;
    }
    if (local_tile(idx)) {
        return static_cast<int>(idx % 10);
    }
    return save_tiles() ? DP_TEX + static_cast<int>(idx) : -1;
}
/* The word for texture k on this tile: a copy for what is around it if that is not more of itself, asked for if not
   there yet. */
P<u32> tile_word(int k, P<const u8> obj) {
    if (!dstyled[k] || !obj || !dvar_mem) {
        return GuestOf(&dtex[k]);
    }
    P<void> map = cur_map();
    if (!map) {
        return GuestOf(&dtex[k]);
    }
    static const signed char around[8][2] = {{-1, -1}, {0, -1}, {1, -1}, {-1, 0},
                                             {1, 0},   {-1, 1}, {0, 1},  {1, 1}};
    int x = *P<int>(obj + 0x28), y = *P<int>(obj + 0x2c), alone = 1;
    u8 nb[8];
    for (int i = 0; i < 8; i++) {
        u32 w = und_tile(map, x + around[i][0], y + around[i][1]); /* (under.c: also a pattern with an item on it) */
        int v = NB_NONE;
        if (w) { /* flags in the top half: slot, owner, type 0 a player's */
            u32 f = w >> 16;
            if (!(f & 0xf00)) {
                int t = tile_tex_of((f & 0xf) + ((f >> 4) & 0xf) * 10);
                if (t >= 0) {
                    v = t;
                }
            }
        }
        nb[i] = static_cast<u8>(v);
        if (v != k) {
            alone = 0;
        }
    }
    if (alone) {
        return GuestOf(&dtex[k]);
    }
    if (!live()) {
        dvar_build(1, sun_step()); /* the title screen: no dpage_tick, so as tiles ask */
    }
    int oldest = 0;
    for (int v = 0; v < DVARS; v++) {
        int same = dvar[v].k == k;
        for (int n = 0; same && n < 8; n++) {
            same = dvar[v].nb[n] == nb[n];
        }
        if (same) {
            dvar[v].used = dvar_frame;
            return dvar[v].addr ? GuestOf(&dvar[v].addr) : GuestOf(&dtex[k]);
        }
        if (dvar[v].used < dvar[oldest].used) {
            oldest = v;
        }
    }
    if (dvar[oldest].k >= 0 && dvar[oldest].used + 1 >= dvar_frame) {
        return GuestOf(&dtex[k]); /* all in view: this one stays plain */
    }
    dvar[oldest].k = static_cast<s16>(k);
    for (int n = 0; n < 8; n++) {
        dvar[oldest].nb[n] = nb[n];
    }
    dvar[oldest].addr = 0;
    dvar[oldest].sun = 0xff;
    dvar[oldest].used = dvar_frame;
    return GuestOf(&dtex[k]);
}
/* The draw callback: r0 = index, r1 = the field object, r2 = the tile; -> the word holding the GPU address. */
P<u32> c_tile_tex(u32 idx, P<u8> mgr, P<u8> obj) {
    dpage_gfx();
    if (live()) {
        dwas_live = 1;
    } else if (dwas_live) {
        dwas_live = 0;
        for (int i = DP_TEX; i < DP_ALL; i++) {
            dtex[i] = 0;
        }
    }
    if (idx >= 40) {
        u32 k = idx - 40 + 10;
        if (k < DP_TEX) { /* (the title screen has no dpage_tick to make it) */
            if (!dtex[k] && dtex_mem && dmask_ok) {
                P<const u8> r = tex_rec(static_cast<int>(k));
                if (r) {
                    tex_make(r, static_cast<int>(k));
                }
            }
            if (dtex[k]) {
                return tile_word(static_cast<int>(k), obj);
            }
        }
        idx = 0;
    } else if (local_tile(idx) && dtex[idx % 10]) {
        return tile_word(static_cast<int>(idx % 10), obj);
    } else if (save_tiles()) {
        u32 k = DP_TEX + idx;
        if (!dtex[k] && dtex_mem && dmask_ok) {
            tex_make(save_rec(idx), static_cast<int>(k));
        }
        if (dtex[k]) {
            return tile_word(static_cast<int>(k), obj);
        }
    }
    return P<u32>(mgr + 0x2b28) + idx;
}
int c_tile_owner(P<const u16> item) { /* FUN_0076b1e0 at 0x590100: type 0 takes our owners too */
    if (!(item[1] & 0xf00)) {
        return (item[1] >> 4) & 0xf;
    }
    return FN(0x76b1e0, int, P<const u16>)(item);
}
PORT_VAR_INIT(int, rl_slot, -1); /* the pattern roller (below): the design last put down from the pocket screen */
#define rl_slot (v_rl_slot.get())
PORT_VAR(int, rl_page); /* ... and the page it was on (the records hold one page at a time: a slot alone would lay
                           whatever design the page shown has there) */
#define rl_page (v_rl_page.get())
PORT_VAR(int, rl_by_roller); /* c_place_design is the roller's own (not counted toward Sable's letter) */
#define rl_by_roller (v_rl_by_roller.get())
void roller_count_hand(); /* (below) */
int c_place_design(P<u16> item, int type, u32 owner, u32 slot) { /* FUN_00304f30 at 0x598340: a design put down */
    int r = FN(0x304f30, int, P<u16>, int, u32, u32)(item, type, owner, slot);
    if (r && type == 0 && !rl_by_roller) {
        roller_count_hand();
    }
    if (r && type == 0 && slot < 10) {
        rl_slot = static_cast<int>(slot);
        rl_page = dpage;
    }
    if (r && dpage) {
        item[1] = static_cast<u16>((item[1] & ~0xf0) | ((dpage + 3) << 4));
    }
    return r;
}
/* Worn and carried designs. A design item (type 0) names an owner (bits 4-7) and a slot (bits 0-3), and the game
   made the local player's ones (FUN_00304ef0: wear from the pocket screen, FUN_006bb91c) without the page, so a
   design of another page, worn, came back as page 0's on the next reload or room. Like tiles, those items now carry
   owner page + 3 (c_local_design), and FUN_00769d2c (item -> its design record: the clothes, the item's model,
   wearing) finds them in that page's copy (c_design_rec); while another page is in, page 0's own designs (owner =
   the local player) come from dhome. A page's copy is brought up to date from the records when the page is the one
   in, and on every edit (c_dsn_refresh), so the clothes made from it follow edits. */
P<const u8> page_rec(int p, u32 slot) {
    P<u8> l = live();
    if (p == dpage && l) {
        copy(buf(p) + slot * 0x870, l + slot * 0x870, 0x870);
    }
    return blank(buf(p)) ? P<const u8>() : P<const u8>(buf(p) + slot * 0x870);
}
P<const u8> c_design_rec(P<const u16> item) { /* FUN_00769d2c at its entry: 0 = the stock lookup */
    u32 f = item[1], owner = (f >> 4) & 0xf, slot = f & 0xf;
    if ((f & 0xf00) || slot > 9) {
        return 0; /* not a player's design */
    }
    if (owner >= 4 && owner - 3 < DP_PAGES) {
        return page_rec(static_cast<int>(owner - 3), slot);
    }
    if (dpage && live() && static_cast<int>(owner) == dlocal) {
        return home() + slot * 0x870;
    }
    return 0;
}
/* The player model's designs (FUN_003189bc): FUN_005c44a0, FUN_005c4f3c and FUN_005c4fd0 take a player's worn piece
   (FUN_0071a7ec, FUN_0071a844, FUN_0071a868 of player + 10: a pointer to the item) and, when it is a design, its
   record by slot from that player's own records, whatever the owner: a pro design of another page came back as the
   same slot of the page in. Here the owner counts, as in c_design_rec. */
P<const u8> c_worn_rec(u32 player, u32 k) { /* the three, replaced; k: which (0-2) */
    static const u32 piece[3] = {0x71a7ec, 0x71a844, 0x71a868};
    P<u8> pl = FN(0x2fb96c, P<u8>, u32)(player);
    if (!pl || k > 2) {
        return 0;
    }
    P<const u16> src = FN(piece[k], P<const u16>, P<u8>)(pl + 10);
    Local<u16[2]> item;
    item[0] = src[0];
    item[1] = src[1];
    if (!FN(0x76abd4, int, P<u16>)(item) && !FN(0x76aa40, int, P<u16>)(item)) {
        return 0;
    }
    P<const u8> r = c_design_rec(item);
    return r ? r : P<const u8>(pl + 0x2c + (FN(0x76bac4, u32, P<u16>)(item) % 10) * 0x870);
}
int c_local_design(P<u16> item, u32 slot) { /* FUN_00304ef0 and FUN_006bb91c, replaced */
    u32 me = static_cast<u32>(local_index(4));
    int r = FN(0x304f30, int, P<u16>, int, u32, u32)(item, 0, me < 8 ? me : 0, slot);
    if (r && dpage) {
        item[1] = static_cast<u16>((item[1] & ~0xf0) | ((dpage + 3) << 4));
    }
    return r;
}
int c_dsn_refresh(P<u8> rec) { /* FUN_006ab0b0(design): 1 = done here */
    P<u8> l = live();
    if (!l || rec < l || rec >= l + 10 * 0x870) {
        return 0;
    }
    u32 s = static_cast<u32>(rec - l) / 0x870;
    P<u8> mine = buf(dpage) + s * 0x870; /* clothes and items made from this page's copy */
    copy(mine, rec, 0x870);
    refresh_all(mine); /* (comes back here: not the records, so stock) */
    tex_make(rec, dpage * 10 + static_cast<int>(s));
    return dpage != 0; /* page 0: the stock textures too */
}
int c_dsn_tiles() { /* FUN_006aaf98: 1 = skipped */
    return dpage != 0;
}

/* An icon's texture, FUN_0070bd74 at the five places that make icons (not its two for the world, FUN_006ab0b0:
   clothes): it shows a transparent pixel as palette colour 0, so those become the usual light checker here. */
void c_icon_tex(P<u8> d, u32 tex, int one) {
    FN(0x70bd74, void, P<u8>, u32, int)(d, tex, one);
    if (!tex) {
        return;
    }
    Local<u32[3]> ctx;
    FN(0x1c4c14, void, P<u32>, u32)(ctx, tex);
    int pages = one ? 1 : 4, split = d[0x69] < 9;
    u8 dp[0x800];
    ReadBytes(d.a + 0x6c, dp, sizeof dp);
    for (int p = 0; p < pages; p++) {
        for (u32 y = 0; y < 32; y++) {
            for (u32 x = 0; x < 32; x++) {
                u32 b = dp[(p * split) * 0x200 + y * 16 + (x >> 1)];
                if ((x & 1 ? b >> 4 : b & 0xf) == 0xf) {
                    put_pixel(ctx, x, y + static_cast<u32>(p) * 32, ((x >> 2) ^ (y >> 2)) & 1 ? 0xbbb0 : 0xfff0);
                }
            }
        }
    }
}

/* The screen: its 10 icons again from the records (the same steps as FUN_002db05c) and the page number. */
PORT_VAR(u16[12], label_s);
#define label_s (v_label_s.get())
void dpage_label(P<u8> text) {
    u16(&s)[12] = label_s;
    int n = 0, p = dpage + 1;
    if (p >= 10) {
        s[n++] = '1';
    }
    s[n++] = static_cast<u16>('0' + p % 10);
    s[n++] = '/';
    s[n++] = '1';
    s[n++] = '0' + DP_PAGES % 10;
    s[n] = 0;
    if (text) { /* TextBox::SetString */
        FN(U32(U32(text) + 0x78), void, P<u8>, P<const u16>, int)(text, GuestOf(&s[0]), 0);
    }
}
void dpage_icons(P<u8> screen) {
    P<u8> l = live();
    if (!l) {
        return;
    }
    for (int i = 0; i < 10; i++) {
        P<u8> icon = screen + 0x6bc + i * 0x290, rec = l + l[0x5460 + i] * 0x870;
        c_icon_tex(rec, *P<u32>(icon + 0x27c), 1);
        *P<P<u8>>(icon + 0x28c) = rec;
        FN(0x3206bc, void, P<u8>)(icon);
        FN(0x32069c, void, P<u8>, int)(icon, rec[0x69] < 9);
    }
}

/* Pro designs from the pocket screen. Stock sends a type < 9 away at its Edit option (FUN_00256ce0, 0x256da0)
   because the screen opens the editor (menu 0x7b, FUN_006d1e74(slot, mode) at 0x1a0cd4) with mode 9, which makes the
   design plain. The editor's request word is slot | mode << 4 (0x94f860, FUN_00194bc0): mode 0xc keeps the design's
   type (type < 6 gets the 32 x 64 canvas), and bit 12 is the 64 x 64 path a type 8 needs (FUN_00198868). */
int c_edit_open(u32 slot, int mode) {
    P<u8> l = live();
    int type = l && slot < 10 ? l[slot * 0x870 + 0x69] : 9;
    int r = FN(0x6d1e74, int, u32, int)(slot, type < 9 ? 0xc : mode);
    if (r && type == 8) {
        U32(0x94f860) |= 0x1000;
    }
    return r;
}

/* The editor's top-screen preview, BsMyDesignEditModel (made with the scene): its garment models load only in the
   Able Sisters' room (+0x19e5 = room == 0x3f, FUN_002f47d8; its other branch loads the town's signboard instead), and
   FUN_002f5110(model, design, 0) picks the model by design type at +0x19d6: a pro design elsewhere called a model
   that was never loaded (pc 0, seen). There the plain preview (0xb) stands in. */
void c_edit_model(P<u8> model, P<u8> design, int p3) {
    FN(0x2f5110, void, P<u8>, P<u8>, int)(model, design, p3);
    if (!model[0x19e5] && model[0x19d6] < 8) {
        model[0x19d6] = 0xb;
    }
}
/* The part picker turns the garment (FUN_002f4ab0 opening it, FUN_002f48c4 closing it: an animator per model at
   +0x1094 + index * 0x20). The plain preview has none (seen: pc 0 from FUN_004ee9cc), so they are skipped while it
   stands in. */
int edit_stand_in(P<const u8> model) {
    return !model[0x19e5] && model[0x19d6] == 0xb;
}
void c_edit_turn(P<u8> model) {
    if (!edit_stand_in(model)) {
        FN(0x2f4ab0, void, P<u8>)(model);
    }
}
void c_edit_back(P<u8> model) {
    if (!edit_stand_in(model)) {
        FN(0x2f48c4, void, P<u8>)(model);
    }
}

/* Change shape. The pocket screen's option list (FUN_00258734) ends with the option id's handler from the table at
   literal 0x259ae4, {fn, adj} by id (FUN_00259a4c); build_mod.py points that literal at dopt_table, the stock eight
   and ours. Edit (id 5) now opens a short list, Edit (id 8, the stock handler) / Change shape, and Change shape the
   shapes. A shape is the type byte +0x69: 0-2 dress long / short / no sleeves, 3-5 shirt the same, 6 horned hat, 7
   knit hat, 8 standee, 9 plain. The art stays as it is: FUN_001b3ab0, the editor's clean-up after a type change,
   wipes pixels outside a standee. */
#define OPT_CANCEL 7
#define UI_SHAPE 586   /* SYS_2D_UI, tools/build_ui_text.py */
#define UI_STYLE 597   /* the same: Styles, the four, More..., Inset2, Bumpy2 */
#define OPT_STYLES 13  /* the option id of Styles; its rows are the next four */
#define OPT_LIST 0x22b4 /* the screen's option list */
struct OptRow {
    u16 msg, id;
};
PortVar<char[12]> v_ui_file{[](char (&v)[12]) { std::memcpy(v, "SYS_2D_UI", 10); }};
void opt_show(P<u8> screen, const OptRow* r, int n) {
    P<u8> list = screen + OPT_LIST;
    P<const char> ui_file = GuestOf(&v_ui_file.get()[0]);
    Local<u8[6][0x20]> e;
    for (int i = 0; i < n; i++) {
        FN(0x5e35dc, P<void>, P<void>)(e[i]);
        FN(0x5e34c4, void, P<void>, P<const char>, u32, u32, u32, u32, u32)(e[i], ui_file, r[i].msg, 0, 0, r[i].id,
                                                                           r[i].id == OPT_CANCEL ? 1 : 7);
    }
    FN(0x5e49c0, void, P<u8>, int, int)(list, n, n - 1); /* B: the last row, Cancel */
    for (int i = 0; i < n; i++) {
        FN(0x5e4994, void, P<u8>, int, P<void>)(list, i, e[i]);
    }
    FN(0x5e4988, void, P<u8>)(list);
    FN(0x5d4a78, void, P<u8>, int, int, int)(list, 0, 0, 0);
    for (int i = 0; i < n; i++) {
        FN(0x5e3618, P<void>, P<void>)(e[i]);
    }
}
void opt_edit(P<u8> screen) {
    static const OptRow r[] = {{0x141, 8}, {UI_SHAPE, 9}, {UI_STYLE, OPT_STYLES}, {0xb, OPT_CANCEL}};
    opt_show(screen, r, 4);
}
void opt_styles(P<u8> screen) {
    static const OptRow r[] = {{UI_STYLE + 1, OPT_STYLES + 1}, {UI_STYLE + 2, OPT_STYLES + 2},
                               {UI_STYLE + 3, OPT_STYLES + 3}, {UI_STYLE + 4, OPT_STYLES + 4},
                               {UI_STYLE + 5, OPT_STYLES + 5}, {0xb, OPT_CANCEL}};
    opt_show(screen, r, 6);
}
void opt_styles2(P<u8> screen) {
    static const OptRow r[] = {{UI_STYLE + 6, OPT_STYLES + 6}, {UI_STYLE + 7, 30}, {0xb, OPT_CANCEL}};
    opt_show(screen, r, 3);
}
void opt_shape(P<u8> screen) {
    static const OptRow r[] = {{UI_SHAPE + 1, 10}, {UI_SHAPE + 2, 11}, {UI_SHAPE + 3, 12},
                               {UI_SHAPE + 4, 28}, {UI_SHAPE + 5, 29}, {0xb, OPT_CANCEL}};
    opt_show(screen, r, 6);
}
void opt_sleeves(P<u8> screen, int base) {
    const OptRow r[] = {{UI_SHAPE + 6, static_cast<u16>(base)},
                        {UI_SHAPE + 7, static_cast<u16>(base + 1)},
                        {UI_SHAPE + 8, static_cast<u16>(base + 2)},
                        {0xb, OPT_CANCEL}};
    opt_show(screen, r, 4);
}
void opt_dress(P<u8> screen) {
    opt_sleeves(screen, 20);
}
void opt_shirt(P<u8> screen) {
    opt_sleeves(screen, 23);
}
void opt_hat(P<u8> screen) {
    static const OptRow r[] = {{UI_SHAPE + 9, 26}, {UI_SHAPE + 10, 27}, {0xb, OPT_CANCEL}};
    opt_show(screen, r, 3);
}
/* QR codes (work/findings/qr_menu.md). The sewing machine's two menus, 0x80 make and 0x81 read, are in ModuleShop,
   loaded only in shops. c_room_modules (FUN_006a4530 at its two calls) asks for it as well wherever Indoor came up,
   unless the room did already: RequestModule keeps duplicates, and unloading one breaks the other's imports (the
   campground crash). The game has ten module slots and town uses nine, so a refusal is expected somewhere: mod_shop
   stays 0 and the button stays hidden. Both menus also make a 6 MB heap under *0x952c3c on opening (12.3 MB free
   seen in town), so with less than QR_ROOM free the button says so instead (blob/design.c qr_toggle). */
#define QR_ROOM 0x680000u
#define SAFE_STRING 0x9047f8 /* the vtable: literal 0x6a4840 */
BLOB_VAR(int, mod_shop);
#define mod_shop (v_mod_shop.get())
PORT_VAR(int, mod_indoor);
#define mod_indoor (v_mod_indoor.get())
void c_module_note(P<u8> mgr, P<const u32> name) { /* RequestModule FUN_006a42e4, before it */
    (void)mgr;
    const std::string n = StrOf(P<const char>(name[1].get()), 16);
    if (n == "Shop") {
        mod_shop = 1;
    }
    if (n == "Indoor") {
        mod_indoor = 1;
    }
}
void c_room_modules(P<u8> mgr) {
    mod_shop = mod_indoor = 0;
    FN(0x6a4530, void, P<u8>)(mgr);
    if (!mod_indoor || mod_shop) {
        return;
    }
    Local<u32[2]> name;
    name[0] = SAFE_STRING;
    name[1] = GS("Shop").a;
    mod_shop = FN(0x6a42e4, int, P<u8>, P<u32>)(mgr, name);
}
int qr_room() {
    P<u32> heap = *P<P<u32>>(0x952c3c); /* the free list's largest block: vt+0x40(heap, align) */
    return heap && FN(U32((*heap).get() + 0x40), u32, P<u32>, int)(heap, 4) >= QR_ROOM;
}
int c_dsn_refresh(P<u8> rec);
void shape_set(P<u8> screen, int type) {
    P<u8> l = live();
    int slot = FN(0x7234f8, int, P<u8>)(screen + 0x464);
    if (l && slot >= 0 && slot < 10) {
        P<u8> rec = l + l[0x5460 + slot] * 0x870;
        rec[0x69] = static_cast<u8>(type);
        dpage_icons(screen);
    }
    FN(0x257644, void, P<u8>)(screen); /* back to the grid, as Cancel */
}
void style_set(P<u8> screen, int style) {
    P<u8> l = live();
    int slot = FN(0x7234f8, int, P<u8>)(screen + 0x464);
    if (l && slot >= 0 && slot < 10) {
        P<u8> rec = l + l[0x5460 + slot] * 0x870;
        rec[DESIGN_STYLE] = static_cast<u8>(style);
        c_dsn_refresh(rec); /* the tiles in town show it at once */
    }
    FN(0x257644, void, P<u8>)(screen); /* back to the grid, as Cancel */
}
template <int N>
void style_n(P<u8> screen) {
    style_set(screen, N);
}
template <int N>
void shape_n(P<u8> screen) {
    shape_set(screen, N);
}

/* Transparent pixels: pixel value 0xF in a design.

   The editor works on a canvas of u16 RGB | index (FUN_0070ba0c fills it from the design, FUN_001b3340 writes it back
   at Done). Index 0xF there means "masked": never painted, the fill and the stamps skip it, and the write-back makes
   it 0xC. So transparency on the canvas is a reserved value: an RGB in no palette colour (table 0x95c010), with index
   14. It is the checker's two colours, CLEAR_A and CLEAR_B by position, and that lives in one place: every canvas
   write comes through FUN_001c4bf4 and every read through FUN_0070d904, and both are ours (c_canvas_write,
   c_canvas_read). Writing either value picks the square's colour, reading gives CLEAR_A for both, so the paint (the
   u16 at editor +0x9e6), fill and stamps see one value, and undo copies canvases whole so the squares stay put.
   c_canvas_load puts it where a design has 0xF, after the stock fill (which made those index 0 and the same steps as
   stock here find them again), and c_canvas_get turns it into 0xF for the write-back, where the "0xF or more -> 0xC"
   limit moved into it (the masked pixels). Changing palette colour 15 (index 14) rewrites by index, so it paints the
   transparent pixels. */
#define EDIT_VT 0x8eae94u /* BsMenuEdit */
#define MENU_NOW (U32(0x98c500).get())
#define TOUCH 0xad56e0u /* +0 held, +1 changed this frame, +0xa x, +0xc y */
#define CLEAR_A 0xeefeu /* the checker, light and dark: RGB in no colour, index 14 */
#define CLEAR_B 0xbbceu
#define CLEAR_CELL 1 /* shift: canvas pixels per square */
#define PANE_ALPHA 0xb4 /* (the pane constructor, 0x4b78e8) */
#define PANE_FLAGS 0xb7
#define EDIT_SEL 0x5c3c /* the editor's palette selection */
PORT_VAR(P<u8>, pal_layout); /* the palette layout, the swatch's green box */
#define pal_layout (v_pal_layout.get())
PORT_VAR(P<u8>, pal_hi);
#define pal_hi (v_pal_hi.get())
PORT_VAR(P<u8>[15], pal_ok); /* the colours' green boxes: P_ok_00.. */
#define pal_ok (v_pal_ok.get())
PORT_VAR(u32, paint_sel); /* the palette selection when the swatch was touched */
#define paint_sel (v_paint_sel.get())
BLOB_VAR(u32, dsn_paints); /* (read over RPC) */
#define dsn_paints (v_dsn_paints.get())
BLOB_VAR(u32, edit_paint); /* != 0: the paint, over the palette's (cave at 0x1953dc: FUN_001950dc sets +0x9e6 from
                              the palette every frame) */
#define edit_paint (v_edit_paint.get())
P<u16> canvas_at(P<u32> ctx, u32 x, u32 y) {
    return P<u16>(ctx[0].get()) + tex_offset(ctx, x, y);
}
void c_canvas_write(P<u32> ctx, u32 x, u32 y, u32 v) { /* FUN_001c4bf4 */
    v &= 0xffff;
    if (v == CLEAR_A || v == CLEAR_B) {
        v = ((x >> CLEAR_CELL) ^ (y >> CLEAR_CELL)) & 1 ? CLEAR_B : CLEAR_A;
    }
    *canvas_at(ctx, x, y) = static_cast<u16>(v);
}
u32 c_canvas_read(P<u32> ctx, u32 x, u32 y) { /* FUN_0070d904 */
    u32 v = *canvas_at(ctx, x, y);
    return v == CLEAR_B ? CLEAR_A : v;
}
#define canvas_put FN(0x1c4bf4, void, P<u32>, u32, u32, u32)
struct CanvasPart {
    s32 y0;
    u32 page, w, h;
    s8 rot, extra, pad[2];
    s32 y1;
};
static_assert(sizeof(CanvasPart) == 24);
void c_canvas_load(P<u8> d, P<void> tex, u32 part) { /* FUN_0070ba0c at its three callers */
    FN(0x70ba0c, void, P<u8>, P<void>, u32)(d, tex, part);
    if (!tex) {
        return;
    }
    Local<u32[3]> ctx;
    FN(0x1c4c14, void, P<u32>, P<void>)(ctx, tex);
    u32 v = CLEAR_A;
    u8 dp[0x800];
    ReadBytes(d.a + 0x6c, dp, sizeof dp);
    auto px = [&dp](u32 page, u32 row, u32 x) -> u32 {
        u32 b = dp[page * 0x200 + row * 16 + (x >> 1)];
        return x & 1 ? b >> 4 : b & 0xf;
    };
    if (d[0x69] == 8) { /* the standee: four pages, offset, with a shape mask */
        u8 off[8];
        u32 mask[4 * 32];
        ReadBytes(0x88e8c0, off, sizeof off);
        ReadBytes(0x88e9c8, mask, sizeof mask);
        for (u32 p = 0; p < 4; p++) {
            for (u32 y = 0; y < 32; y++) {
                for (u32 x = 0; x < 32; x++) {
                    u32 cx = off[p * 2] + x;
                    if (cx < 0x34 && !(mask[y + p * 32] & (1u << x)) && px(p, y, x) == 0xf) {
                        canvas_put(ctx, cx, off[p * 2 + 1] + y, v);
                    }
                }
            }
        }
        return;
    }
    Local<CanvasPart> lm;
    FN(0x70b7e8, void, P<u8>, P<void>, u32)(d, lm, part);
    CanvasPart m;
    ReadBytes(lm.a, &m, sizeof m);
    for (u32 x = 0; x < m.w; x++) {
        for (u32 y = 0; y < m.h; y++) {
            if (px(m.page & 3, (static_cast<u32>(m.y0) + y) & 0x1f, x & 0x1f) == 0xf) {
                if (m.rot) {
                    canvas_put(ctx, m.h - y - 1, x, v);
                } else {
                    canvas_put(ctx, x, y, v);
                }
            }
        }
    }
    if (m.extra) {
        for (u32 x = 0; x < 32; x++) {
            for (u32 y = 0; y < 16; y++) {
                if (px(3, (static_cast<u32>(m.y1) + y) & 0x1f, x) == 0xf) {
                    canvas_put(ctx, x, y + 0x20, v);
                }
            }
        }
    }
}
u32 c_canvas_get(P<u32> ctx, u32 x, u32 y) { /* FUN_0070d904 in FUN_001b3340: -> the design's index */
    u32 v = FN(0x70d904, u32, P<u32>, u32, u32)(ctx, x, y) & 0xffff;
    if (v == CLEAR_A) {
        return 0xf;
    }
    return (v & 0xf) == 0xf ? 0xc : v;
}
void c_pal_build(P<u8> layout, u32 a, u32 b, u32 c) { /* edit_palt.bclyt, bl FUN_00569184 at 0x60ed3c */
    FN(0x569184, void, P<u8>, u32, u32, u32)(layout, a, b, c);
    pal_layout = layout;
    pal_hi = find_pane(layout, GS("P_vtrans_h"));
    char name[] = "P_ok_00";
    for (int i = 0; i < 15; i++) {
        name[5] = static_cast<char>('0' + i / 10);
        name[6] = static_cast<char>('0' + i % 10);
        pal_ok[i] = find_pane(layout, GS(name));
    }
}
/* A palette colour made transparent. The screen for changing colours works on the design itself (0x98b2b8) and a
   change there sets the widget's +0x1f4b, which makes the editor reload the canvas from the design (FUN_00195dd4). So
   the transparent swatch, which stays up on that screen, turns the selected slot's pixels into 0xF in the design and
   sets the same flag; c_canvas_load then shows them as the checker. The slot keeps its colour. Back only restores the
   palette bytes, so the pixels are kept here and c_pal_back, at its two restore loops (FUN_001b3174 at 0x610180 and
   0x6104e8; 0x610480 is the preset page), puts them back. */
#define PAL_WIDGET 0x3d1c /* in the editor: EDIT_SEL is its +0x1f20 */
#define PAL_STATE 0xc
#define PAL_SETTING 0x60ff0cu /* the state: changing colours */
#define PAL_SLOT 0x1f20
#define PAL_CHANGED 0x1f4b
#define PAL_MODE 0x1f4c /* 0: not on this screen */
#define WORK_DESIGN 0x98b2b8u
#define DESIGN_PIX 0x6c
#define DESIGN_KIND 0x69 /* 9: the plain one-page pattern */
PORT_VAR(u8[0x800], pal_pixels); /* the design's pixels before the first colour went */
#define pal_pixels (v_pal_pixels.get())
PORT_VAR(int, pal_saved);
#define pal_saved (v_pal_saved.get())
void pal_clear_slot(P<u8> w) {
    const u32 pix = WORK_DESIGN + DESIGN_PIX;
    u32 slot = *P<u32>(w + PAL_SLOT), bytes = U8(WORK_DESIGN + DESIGN_KIND) == 9 ? 0x200 : 0x800;
    if (slot > 14) {
        return;
    }
    if (!pal_saved) {
        ReadBytes(pix, pal_pixels, 0x800);
        pal_saved = 1;
    }
    u8 tmp[0x800];
    ReadBytes(pix, tmp, bytes);
    for (u32 i = 0; i < bytes; i++) {
        u32 lo = tmp[i] & 0xf, hi = tmp[i] >> 4;
        if (lo == slot) {
            lo = 0xf;
        }
        if (hi == slot) {
            hi = 0xf;
        }
        tmp[i] = static_cast<u8>(hi << 4 | lo);
    }
    WriteBytes(pix, tmp, bytes);
    w[PAL_CHANGED] = 1;
}
void c_pal_back(P<u8> design, u32 slot, u32 colour) {
    FN(0x1b3174, void, P<u8>, u32, u32)(design, slot, colour);
    if (pal_saved) {
        WriteBytes(design.a + DESIGN_PIX, pal_pixels, 0x800);
        pal_saved = 0;
    }
}

void edit_tick() {
    u32 m = MENU_NOW;
    P<u8> ed = m ? P<u8>(m - 0x14) : P<u8>();
    if (!ed || *P<u32>(ed) != EDIT_VT) {
        pal_hi = 0;
        edit_paint = 0;
        pal_saved = 0;
        return;
    }
    u32 sel = *P<u32>(ed + EDIT_SEL);
    P<u8> w = ed + PAL_WIDGET;
    if (!w[PAL_MODE]) {
        pal_saved = 0; /* left with OK: those pixels stay */
    }
    if (edit_paint && sel != paint_sel) {
        edit_paint = 0; /* a colour chosen with the buttons */
    }
    if (pal_hi) {
        /* The colours' boxes go by alpha: edit_palt_select drives their visibility, never their alpha. */
        pal_hi[PANE_FLAGS] = static_cast<u8>((pal_hi[PANE_FLAGS] & ~1) | (edit_paint != 0));
        for (int i = 0; i < 15; i++) {
            if (pal_ok[i]) {
                pal_ok[i][PANE_ALPHA] = static_cast<u8>(edit_paint ? 0 : 0xff);
            }
        }
    }
    if (U8(TOUCH) && U8(TOUCH + 1)) {
        int x = *P<s16>(TOUCH + 0xa), y = *P<s16>(TOUCH + 0xc);
        if (x >= 16 && x < 52 && y >= 107 && y < 143) { /* the swatch: tools/build_edit_layout.py POS */
            if (w[PAL_MODE]) {                          /* changing colours: the selected one goes */
                if (*P<u32>(w + PAL_STATE) == PAL_SETTING) {
                    pal_clear_slot(w);
                }
            } else {
                edit_paint = CLEAR_A;
                paint_sel = sel;
                dsn_paints++;
            }
        } else if (x >= 244 && y >= 44 && y < 170) {
            edit_paint = 0; /* a palette colour */
        }
    }
}

/* On the ground: a tile with transparent pixels is blended over the ground. FUN_00590298 draws a tile; with +0x68 bit
   0x800 it calls FUN_0058fcb0 before the mesh (an object fading: its own alpha test, blend and last TEV stage) and
   afterwards drops all cached state (FUN_004f05cc(0x1fff), the material bound again). c_tile_flags gives such tiles
   that bit (only as read there: both reads at 0x59045c / 0x59047c, nothing is stored), and c_tile_fade writes, in
   place of FUN_0058fcb0: the last TEV stage's alpha = texture 0 alpha x 4, alpha test GREATER 0 and blending
   (registers as FUN_0012d5bc). A texture's alpha is also its surface (dmask), so x 4 makes every surface value of 4
   and up solid and leaves 0..3 for coverage: tex_make gives pixels away from an edge their surface (at least 4), and
   the rest a weighted count of the solid pixels around them, a one pixel feather, and transparent pixels a
   neighbour's colour for the smooth filter (FUN_00590298 sets linear, 0x5903c8). */
int tile_clear(P<const u8> obj) {
    u32 idx = obj[0x11e];
    u32 k = idx >= 40          ? idx - 30
            : local_tile(idx)  ? idx % 10
            : save_tiles()     ? DP_TEX + idx
                               : DP_ALL;
    return k < DP_ALL && dtrans[k];
}
u32 c_tile_flags(P<u8> obj) {
    u32 f = *P<u32>(obj + 0x68);
    if ((*P<u16>(obj + 0x64) & 0x7fff) == 0x9d && !(f & 0x800) && tile_clear(obj)) {
        f |= 0x800;
    }
    return f;
}
void c_tile_fade(P<u8> obj) {
    if (*P<u32>(obj + 0x68) & 0x800) { /* really fading */
        FN(0x58fcb0, void, P<u8>)(obj);
        return;
    }
    static const u32 cmd[] = {
        (3 << 16) | (3 << 20) | (3 << 24), 0x000c00f8, /* TEV5 alpha sources: texture 0 */
        0,           0x000600f9,                       /* its alpha operands: source alpha */
        0,           0x000400fa,                       /* combine: replace */
        2 << 16,     0x000400fc,                       /* scale 4 */
        1 | (6 << 4), 0x000f0104,                      /* alpha test: enabled, GREATER, reference 0 */
        0xe40100,    0x00030100,                       /* blending on */
        0x76760000,  0x000f0101,                       /* source alpha, one minus source alpha */
    };
    Local<u32> p;
    FN(0x1277dc, void, u32, P<u32>)(0x208, p);
    WriteBytes((*p).get(), cmd, sizeof cmd);
    FN(0x1279b4, void, u32)(static_cast<u32>(sizeof cmd));
}

/* ---- the self-test's buffers (the game's memory: the C code's tex_fill and canvas functions work on them too) ---- */
PORT_VAR(u8[0x870 * 4], t_recs);
PORT_VAR(u16[2][DP_TEX_BYTES / 2], t_tex);
PORT_VAR(u32[9], t_around);
PORT_VAR(u32[2][3], t_ctx);
/* (the C code's tex_fill is gone with the blob: no comparison, 2026-11-14) */

/* ---- the pattern roller (the user's request, 2026-11-16). A custom tool (port_items.cpp: json "type": "tool", "roller": true) on the watering can's
   record, so it is held and used as the can is: A plays the can's pour (animation 0x64, jyoro_raise1). Each pour
   with the roller in hand lays the design last put down from the pocket screen (rl_slot; slot 0 before any) on the
   tile in front, the way the pocket screen's "Place" does (FUN_005982d8(slot, 4): the tile in front if a design may
   go there, the design item, the game's own place request), so its rules, the pages and the visitors' copies are
   the game's.
   Its own animation (2026-11-16, the assets): while the roller is in the hand the pour's entry in the animation table
   (ANIM_MGR + 0xe80 + 0x64 * 16, its first word the body's CANM; the face's and mouth's words stay the pour's) is
   aimed at vins_roll (tools/build_roll_anim.py: the player bends and rolls the roller over the tile in front, 60
   frames like the pour, from and back to the can's carry pose), and put back when it leaves the hand. The design goes
   down when the roller touches the ground (ROLL_LAY_FRAME), not at the press. */
#define held_item FN(0x70e594, P<u16>, P<void>) /* (the player's model) -> the item in its hand */
#define POUR_ID 0x64                             /* jyoro_raise1 */
#define POUR_ENTRY (P<u32>(0xa14b5cu + 0xe80u + POUR_ID * 0x10u))
#define ROLL_ANIM "vins_roll"
#define ROLL_LAY_FRAME 16.0f
#define model_frame FN(0x70acac, float, P<void>, int)
BLOB_FN(int, canim_find, P<const char>); /* port_anim.cpp */
BLOB_FN(P<u8>, canim_res, int);
PORT_VAR(int, rl_pouring); /* this pour has laid its design */
#define rl_pouring (v_rl_pouring.get())

/* Straight ahead only (the user, 2026-11-16). The stock Place (FUN_005982d8 -> FUN_005985c4) tries nine tiles in a fixed order per facing: the one
   under the player first, then the one in front, then the diagonals and sides (tables: facings 0x5988ac, 8 of 0x2000
   with a 0x105b margin; per facing 9 candidates 0x5988b4 into dx / dy 0x5988b8 / +9). The roller takes candidate 1,
   the tile in front, with the same tests (FUN_00164ea8 free for a ground item; FUN_006140b8 when mode 4; FUN_004e36c0
   when mode 8), then puts the design down as the stock does (FUN_002fcbb0 item 0x9d, c_place_design (FUN_00304f30 +
   the pages), FUN_0059f194(0xd, ...)). -> the place request's queue index, or -1. */
static const s8 FRONT_DX[8] = {0, 1, 1, 1, 0, -1, -1, -1};
static const s8 FRONT_DY[8] = {1, 1, 0, -1, -1, -1, 0, 1};
int roller_here(s32* x, s32* y) { /* the tile the player stands on */
    Local<s32[2]> t;
    if (!FN(0x5c08dc, int, P<s32>, P<s32>, int, int)(P<s32>(t.ptr().a), P<s32>(t.ptr().a + 4), 4, 1)) {
        return 0;
    }
    *x = t[0];
    *y = t[1];
    return 1;
}
int roller_front(s32* x, s32* y) {
    P<u8> actor = FN(0x5c33cc, P<u8>, int, int)(4, 0);
    s32 hx = 0, hy = 0;
    if (!actor || !roller_here(&hx, &hy)) {
        return 0;
    }
    const s16 yaw = *P<s16>(actor + 0x2e);
    int dir = 0;
    for (int k = 0; k < 8; k++) {
        int d = static_cast<s16>(yaw - static_cast<s16>(k * 0x2000));
        if (d < 0) {
            d = -d;
        }
        if (d < 0x105b) {
            dir = k;
            break;
        }
    }
    *x = hx + FRONT_DX[dir];
    *y = hy + FRONT_DY[dir];
    return 1;
}
int roller_place_at(int slot, s32 x, s32 y) {
    P<u8> actor = FN(0x5c33cc, P<u8>, int, int)(4, 0);
    const u32 rm = FN(0x2f74c8, u32)();
    int ok = FN(0x164ea8, int, int, int, int, int, int)(x, y, 0xa5, 2, 1);
    if (ok && FN(0x2f74e0, int, u32, u32)(4, rm)) {
        ok = FN(0x6140b8, int, int, int, P<u8>)(x, y, actor + 0x14);
    }
    if (!ok && FN(0x2f74e0, int, u32, u32)(8, FN(0x2f74c8, u32)())) {
        ok = FN(0x4e36c0, int, int, int)(x, y);
    }
    if (!ok) {
        return -1;
    }
    Local<u16[2]> it;
    FN(0x2fcbb0, void, P<u16>, u32)(P<u16>(it.ptr().a), 0x9d);
    const u32 owner = FN(0x2ff8b0, u32, int)(4);
    rl_by_roller = 1;
    const int placed = c_place_design(P<u16>(it.ptr().a), 0, owner, static_cast<u32>(slot));
    rl_by_roller = 0;
    if (!placed) {
        return -1;
    }
    return FN(0x59f194, int, u32, u32, P<u16>, u32, s32, s32, u32, u32, u32, u32, u32)(
        0xd, 0x95bfdcu, P<u16>(it.ptr().a), 0x95bfdcu, x, y, 0, 0, 0, 0, 0);
}
int roller_place(int slot) { /* the tile in front */
    s32 x = 0, y = 0;
    return roller_front(&x, &y) ? roller_place_at(slot, x, y) : -1;
}
void roller_end_request(int r) { /* (see roller_tick: the roller ends its own place request) */
    if (r >= 0 && r < 4) {
        P<u8> q = P<u8>(0x9b417cu + static_cast<u32>(r) * 0x12u);
        q[0x10] = static_cast<u8>(r);
        q[0xe] = 0;
        q[0xf] = 0;
    }
}

/* Walk and roll (the user's choice, 2026-11-16). The can's A (FUN_0066a6c8 case 6: FUN_0064d0b8(player, 0x6c, 0) at
   0x66a7dc, the watering state) goes to c_can_a: with the roller the press is held back. RollerStick (from the stick
   read c_stick, before the A handler in the same tick; input block +0x91a pressed / +0x91b held, A = 0x40, as
   port_fish.cpp's aiming): let go within RW_HOLD_T ticks and the press is handed back (the stock pour: one roll);
   held longer, walk and roll: the can's carry pose (animation 5 jyoro_wait1, the arm slot model + 0x74; the game's
   FUN_006ab5dc binds the held item's pose whenever that slot's id differs) is aimed at vins_roll_walk (the roller
   held down) and the slot's id cleared so the game binds it at once; A is kept from the game (no tools, no talks), the
   stick is left alone (the game's own walk, collisions and all), and rw_tick lays the design as the player walks
   (the tile stepped onto and the one in front; nothing while standing still). Letting go puts the carry pose back the same way. */
#define A_BIT 0x40
#define RW_HOLD_T 8
#define CARRY_ID 5
#define CARRY_ENTRY (P<u32>(0xa14b5cu + 0xe80u + CARRY_ID * 0x10u))
#define ROLL_WALK_ANIM "vins_roll_walk"
enum { RW_OFF, RW_HOLD, RW_GO, RW_WALK };
PORT_VAR(int, rw_mode);
#define rw_mode (v_rw_mode.get())
PORT_VAR(int, rw_t);
#define rw_t (v_rw_t.get())
PORT_VAR(P<u8>, rw_pl);
#define rw_pl (v_rw_pl.get())
PORT_VAR(u32, rw_carry_stock); /* the carry pose's own CANM while ours stands in (0: not aimed) */
#define rw_carry_stock (v_rw_carry_stock.get())
PORT_VAR(s32[2], rw_last); /* the tile the player last stood on (walk and roll lays when it changes) */
#define rw_last (v_rw_last.get())
PORT_VAR(int, rw_tried);
#define rw_tried (v_rw_tried.get())
void rw_pose(P<u8> pl, int on) {
    if (on && !rw_carry_stock) {
        const int k = canim_find(GS(ROLL_WALK_ANIM));
        if (k < 0) {
            return;
        }
        rw_carry_stock = CARRY_ENTRY[0];
        CARRY_ENTRY[0] = canim_res(k).a;
    } else if (!on && rw_carry_stock) {
        CARRY_ENTRY[0] = rw_carry_stock;
        rw_carry_stock = 0;
    } else {
        return;
    }
    if (pl) {
        *P<u16>(pl + 0x1b4 + 0x74) = 0xffff; /* the arm slot: bound again from the table (FUN_006ab5dc) */
    }
}
void rw_off() {
    rw_pose(rw_pl, 0);
    if (rw_mode == RW_WALK) {
        LOG_INFO(Core_ARM11, "native port: roller: walk and roll ends");
    }
    rw_mode = RW_OFF;
    rw_pl = P<u8>();
}
PORT_VAR(u32, rl_pour_stock); /* the pour's own CANM while vins_roll stands in for it (0: not aimed) */
#define rl_pour_stock (v_rl_pour_stock.get())
void roll_aim(int on) {
    if (on && !rl_pour_stock) {
        const int k = canim_find(GS(ROLL_ANIM));
        if (k >= 0) {
            rl_pour_stock = POUR_ENTRY[0];
            POUR_ENTRY[0] = canim_res(k).a;
            LOG_INFO(Core_ARM11, "native port: roller: the pour plays {}", ROLL_ANIM);
        }
    } else if (!on && rl_pour_stock) {
        POUR_ENTRY[0] = rl_pour_stock;
        rl_pour_stock = 0;
    }
}
void roller_tick(P<u8> pl) {
    const u32 roller = RollerItemId();
    P<u8> m = pl ? pl + 0x1b4 : P<u8>();
    P<u16> held = m && roller ? held_item(m) : P<u16>();
    if (!held || (*held & 0x7fff) != roller) {
        roll_aim(0);
        rl_pouring = 0;
        return;
    }
    roll_aim(1);
    const int pouring = *P<u16>(m + 0x70) == POUR_ID || *P<u16>(m + 0x74) == POUR_ID; /* (the body's slot, the arms') */
    if (!pouring) {
        rl_pouring = 0;
        return;
    }
    const int pslot = *P<u16>(m + 0x70) == POUR_ID ? 0 : 1; /* (slot 0 = +0x70, as canim_tick reads it) */
    if (rl_pouring || (rl_pour_stock && model_frame(m, pslot) < ROLL_LAY_FRAME)) { /* (ours: once it touches the ground) */
        return;
    }
    rl_pouring = 1;
    /* With others in the session the request goes to them and waits for their answer (FUN_0059f194: FUN_002fc900()
       and not FUN_0030b6c4()): not with the roller (its request is ended at once below). */
    if (FN(0x2fc900, int)() && !FN(0x30b6c4, int)()) {
        LOG_INFO(Core_ARM11, "native port: roller: not while others are in the town");
        return;
    }
    const int slot = rl_slot >= 0 ? rl_slot : 0;
    if (rl_slot >= 0 && dpage != rl_page) { /* another page shown since: back to the roller's, as the player chose */
        LOG_INFO(Core_ARM11, "native port: roller: back to page {} (page {} shown)", rl_page + 1, dpage + 1);
        dpage_go(rl_page);
    }
    const int r = roller_place(slot);
    LOG_INFO(Core_ARM11, "native port: roller: design {} on the tile in front: {}", slot, r < 0 ? "not here" : "laid");
    /* The user's test, 2026-11-16: the place request (one of FOUR slots at 0x9b417c, 0x12 bytes each) is ended by the
       player's own put-down action (FUN_00596a60 from 0x2ae84c), which the pocket screen starts and the roller never
       does, so four pours filled the queue for good. The design is on the ground already (FUN_0059f194 applied it
       locally), so the request is ended here as FUN_00596a60 ends it (FUN_0059ecbc has nothing to do for kind 0xd). */
    roller_end_request(r);
}

/* Walk and roll's laying, each frame (from RollerTick): the tile in front, once per new tile. */
void rw_tick() {
    if (rw_mode != RW_WALK) {
        return;
    }
    if (!RollerHeld() || !rw_pl) {
        rw_off();
        return;
    }
    /* Only while walking (the user, 2026-11-16: holding A standing still laid the tile in front with no animation;
       their choice: "Nothing until you walk"): each time the tile under the player changes, that tile and the one in
       front get the design (rw_last: the tile stood on; the first look only notes it). Turning on the spot lays
       nothing. */
    s32 hx = 0, hy = 0;
    if (!roller_here(&hx, &hy)) {
        return;
    }
    if (!rw_tried) {
        rw_last[0] = hx;
        rw_last[1] = hy;
        rw_tried = 1;
        return;
    }
    if (hx == rw_last[0] && hy == rw_last[1]) {
        return;
    }
    rw_last[0] = hx;
    rw_last[1] = hy;
    if (FN(0x2fc900, int)() && !FN(0x30b6c4, int)()) {
        return;
    }
    const int slot = rl_slot >= 0 ? rl_slot : 0;
    if (rl_slot >= 0 && dpage != rl_page) {
        dpage_go(rl_page);
    }
    roller_end_request(roller_place_at(slot, hx, hy));
    roller_end_request(roller_place(slot));
}

/* No water from the roller (the user's test, 2026-11-16). The
   pour is the player's state with start FUN_00669e74 and frame step FUN_0065ce58 (state table 0x844204 / 0x84420c):
   the start plays the pour's sound SE_ACT_WATER_POT_POUR (FUN_0068dc14(actor, 0x10005d4, 0) at 0x669f50); each frame
   starts the spray (FUN_00207740(.., 0xfc = cg_joro_water in Particle/seadPtcl.ptcl, pos, 0) at 0x65d13c) and the
   ground's effects (FUN_00670060 at 0x65d300: 0xfb cg_joro_hamon, 0xf7 cg_joro_ato). With the roller in the hand
   those three calls are skipped; nothing uses their results. */
void c_pour_se(P<u8> actor, u32 se, u32 a2) {
    if (!RollerHeld()) {
        FN(0x68dc14, void, P<u8>, u32, u32)(actor, se, a2);
    }
}
void c_pour_fx(P<u8> a0, u32 fx, P<u8> pos, u32 a3) {
    if (!RollerHeld()) {
        FN(0x207740, void, P<u8>, u32, P<u8>, u32)(a0, fx, pos, a3);
    }
}
void c_pour_ground(P<u8> actor, P<u8> at, u32 a2) {
    if (!RollerHeld()) {
        FN(0x670060, void, P<u8>, P<u8>, u32)(actor, at, a2);
    }
}

/* Getting the roller (the user's design, 2026-11-16).
   - Each design a player puts down by hand (the pocket screen's Place: c_place_design, not the roller's own) counts;
     at RL_LETTER_AFTER, Sable writes: the letter comes the next game day (or later), posted while the player is out
     and about (checked every few seconds), with the roller attached. The game builds it as it builds the Nintendo
     letter (FUN_005c0e0c): FUN_002ff368 clear, FUN_005cc160(mail, "Mail_SP_VRoll" (tools/build_roller_mail.py: To /
     Msg / From files), to 1, msg 1, from 1, receiver (player + 0x55A6), stationery item, kind 0x1e, 0),
     FUN_00768138 attach, FUN_002ff4d4(mail, 3, 2, 0) into the mailbox, FUN_002f77e8 free.
   - After that letter, Mabel's talk offers it (tools/build_mabel.py): BRANCH 0xF9 = had the letter, 0xF8 = a free
     pocket, EVENT 0xF4 = the roller into the pockets (the stock flow pays the 620 Bells first).
   Kept per player (save block id +0x55A6) in data:/vins_roller.dat. */
#define RL_LETTER_AFTER 20       /* designs put down by hand */
#define RL_PAPER 0x2242          /* lacy paper */
#define RL_MAIL "Mail_SP_VRoll"
#define RL_KIND 0x1e             /* the letter's kind (mail + 0x271): the Nintendo letter's (it carries an item the
                                    same way); glue MailKind names it "From the Able Sisters" by its lacy paper. (0x23,
                                    a kind of its own, crashed the game when the letter was opened.) */
#define RL_BAD_KIND 0x23         /* letters posted with it (one build, 2026-11-16) are turned back to RL_KIND */
#define RL_PATH "/vins_roller.dat"
#define RL_MAGIC 0x6c6f5276u     /* "vRol" */
#define BR_POCKET 0xF8
#define BR_LETTER 0xF9
#define EV_GIVE 0xF4
#define SE_GET 0x010003ce        /* SE_SYS_BALLOON_ITEM_GET (port_aichat.cpp's gift sound) */
struct RlPlayer {
    u16 pid;     /* 0: unused */
    u16 placed;  /* designs put down by hand */
    u16 due;     /* the day number the letter was earned (0: not yet) */
    u8 sent, pad;
};
struct RlDat {
    u32 magic, version;
    RlPlayer p[8];
};
PORT_VAR(RlDat, rl_dat);
#define rl_dat (v_rl_dat.get())
P<u8> rl_player_block() {
    return P<u8>(U32(0xAAF14C).get()); /* the selected player's block (as port_kiss.cpp's love_player) */
}
int rl_today() { /* the game's date as a day number (as port_kiss.cpp's love_today) */
    P<const u8> dt = FN(0x2fb378, P<const u8>)();
    return ((*P<u16>(dt) % 100) * 13 + dt[4]) * 32 + dt[5];
}
RlPlayer* rl_me(int create) {
    P<u8> p = rl_player_block();
    if (!p) {
        return nullptr;
    }
    if (rl_dat.magic != RL_MAGIC) {
        std::memset(&rl_dat, 0, sizeof rl_dat);
        rl_dat.magic = RL_MAGIC;
        rl_dat.version = 1;
    }
    const u16 pid = *P<u16>(p + 0x55A6);
    RlPlayer* free_ = nullptr;
    for (RlPlayer& e : rl_dat.p) {
        if (e.pid == pid && pid) {
            return &e;
        }
        if (!e.pid && !free_) {
            free_ = &e;
        }
    }
    if (create && free_ && pid) {
        std::memset(free_, 0, sizeof *free_);
        free_->pid = pid;
        return free_;
    }
    return nullptr;
}
void roller_count_hand() {
    RlPlayer* e = rl_me(1);
    if (!e || e->sent || e->due) {
        return;
    }
    if (++e->placed >= RL_LETTER_AFTER) {
        e->due = static_cast<u16>(rl_today());
        LOG_INFO(Core_ARM11, "native port: roller: {} designs put down by hand: Sable writes (comes the next day)", e->placed);
    }
}
int rl_post_letter() {
    P<u8> p = rl_player_block();
    if (!p) {
        return 0;
    }
    Local<u32[0x2a0 / 4]> mail;
    Local<u16[2]> paper;
    Local<u16[2]> gift;
    const P<u8> m(mail.ptr().a);
    FN(0x2ff368, int, P<u8>)(m);
    item_make(P<u16>(paper.ptr().a), RL_PAPER);
    int ok = FN(0x5cc160, int, P<u8>, P<const char>, int, int, int, P<u8>, P<u16>, int, int)(
                 m, GS(RL_MAIL), 1, 1, 1, p + 0x55A6, P<u16>(paper.ptr().a), RL_KIND, 0) == 1;
    if (ok) {
        item_make(P<u16>(gift.ptr().a), RollerItemId());
        FN(0x768138, int, P<u8>, P<u16>, int)(m, P<u16>(gift.ptr().a), 0);
        ok = FN(0x2ff4d4, int, P<u8>, int, int, int)(m, 3, 2, 0) != 0;
    }
    FN(0x2f77e8, void, P<u8>)(m);
    return ok;
}
PORT_VAR(u32, rl_letter_frames);
#define rl_letter_frames (v_rl_letter_frames.get())
void rl_fix_letters(P<u8> at) { /* 10 letters from at: kind RL_BAD_KIND -> RL_KIND */
    for (int i = 0; i < 10; i++) {
        P<u8> m = at + static_cast<u32>(i) * 0x280u;
        if ((m[0x270] & 7) && m[0x271] == RL_BAD_KIND) {
            m[0x271] = RL_KIND;
            LOG_INFO(Core_ARM11, "native port: roller: an old letter of Sable's put right");
        }
    }
}
void rl_letter_tick() {
    if (++rl_letter_frames % 180) { /* every few seconds */
        return;
    }
    P<u8> blk = rl_player_block();
    const u32 save = FN(0x2fb328, P<u8>)().a;
    if (blk) { /* the player's letters and their mailbox (as port_main.cpp's debug page finds them) */
        rl_fix_letters(blk + 0x7008);
        if (save && blk.a >= save + 0xa0 && (blk.a - save - 0xa0) % 0xa480 == 0 && (blk.a - save - 0xa0) / 0xa480 < 4) {
            P<u8> town = FN(0x2fb918, P<u8>)();
            if (town) {
                rl_fix_letters(town + 0x2058 + (blk.a - save - 0xa0) / 0xa480 * 0x1b88u);
            }
        }
    }
    RlPlayer* e = rl_me(0);
    if (!e || e->sent || !e->due || !RollerItemId() || rl_today() == e->due) {
        return;
    }
    if (rl_post_letter()) {
        e->sent = 1;
        LOG_INFO(Core_ARM11, "native port: roller: Sable's letter is in the mailbox");
    }
}

/* Tool mode (step 2, the user's design, 2026-11-16): port_design.cpp's tap handler loads a design (its record slot, as the pocket screen's Place passes it)
   and names it on the screen. */
} // namespace

/* The dropped pattern roller's own toolbox (2026-11-16; the user, and a file of the mod's own rather than changes to the game's). The mod's model file
   Fg/Bcres/Vins/vins_fg.bcres (one model, fg_vroll_toolbox_out, on its own sheet t_vins_fg; the mod's
   tools/build_vins_fg.py) is loaded next to the game's FgItemOutside.bcres the way FUN_0059a644 loads that one (the fg
   manager's heap, ResourceLoader FUN_004ee594, the polled FUN_00317a50, FUN_004eada4 with the outdoor flags, then
   FUN_00317a88 against the fg's resources and FUN_00594d8c's), once the game's is in (fg+0x45b8 >= 7) outdoors, from the fg's own tick (bl
   FUN_0059a644 at 0x59d5d0; the fg waits for ours),, and is
   released with the game's own (bl FUN_002f73b8 for fg+0x134 at 0x59e5d0). Ground items: FUN_0058f558 takes the
   item's record (bl 0x58f574), the model name (bl FUN_005360e0 at 0x58f624) and the model in the fg file (bl
   FUN_004a6bb8 at 0x58f640); for the roller the last two go to ours. Before ours is in, the stock model shows.
   Indoors (2026-11-17; the user): the game takes the indoor name of the same table entry
   (fg_S_jyoro, from Fg/Bcres/FgItemInside.bcres), so the mod has a second file, Fg/Bcres/Vins/vins_fg_in.bcres (one
   model, fg_vroll_in: the held roller's mesh laid on the floor, on the game's fg_S_jyoro material; the mod's
   tools/build_vins_fg_in.py), loaded the same way while the fg is indoors. Every indoor item is drawn with its own
   material, but the draw key carries the model index: the roller's would be the silver can's (0x1f), and the renderer
   reuses the previous item's material and vertices while the key repeats, so indoors the roller's index byte becomes
   VFG_KEY_IN (c_fg_name). */
extern "C" u32 g_vins_watch_lo, g_vins_watch_hi, g_vins_watch_logs, g_vins_stock_idx; /* (debug) acnl_video pica/pica_core.cpp */
#define VFG_PATH "Fg/Bcres/Vins/vins_fg.bcres"
#define VFG_MODEL "fg_vroll_toolbox_out"
#define VFG_STOCK "fg_toolbox_C_out"
#define VFG_PATH_IN "Fg/Bcres/Vins/vins_fg_in.bcres"
#define VFG_MODEL_IN "fg_vroll_in"
#define VFG_KEY_IN 0xfe /* indoors, the model index in the draw key (FUN_0058fde0): one no stock model has (they are < 0xaa) */
#define FG_MGR 0x94ee4c /* +3 outdoors, +0x14 the fg object (FUN_0058f558's literal) */
#define FG_STATE 0x45b8
#define FG_IN 7         /* fg+0x45b8: 4 loading, 7 FgItemOutside in, then 8, 9 (a second file at fg+0x23c), 10 */
#define VFG_TRIES 600   /* frames to wait for the file (the fg is held meanwhile) */
enum { VFG_NONE, VFG_LOADING, VFG_READY, VFG_FAILED };
struct Vfg {
    u32 holder[0x110 / 4]; /* g3d ResourceLoader (0x108 bytes) */
    u32 fg;                /* the fg object ours was loaded with */
    int built, state, tries;
    u32 item; /* the ground item FUN_0058f558 is making */
    int ours; /* ... and it gets our model (c_fg_name), so its own material (c_fg_group) */
    int indoor; /* which file is loaded: 0 vins_fg (outdoors), 1 vins_fg_in */
    u32 stock;  /* the game's model name for the item (the fallback when ours is not in the file) */
};
PORT_VAR(Vfg, vfg);
#define vfg (v_vfg.get())
static P<u8> vfg_holder() {
    return P<u8>(GuestAddr(&vfg.holder[0]));
}
static bool vfg_indoors() {
    return !P<u8>(FG_MGR)[3];
}
static bool vfg_usable() { /* (FG_MGR+0x14 is set by the fg's tick before it makes ground items, 0 between) */
    P<u8> fg = *P<P<u8>>(FG_MGR + 0x14);
    return vfg.state == VFG_READY && fg && fg.a == vfg.fg && vfg.indoor == int(vfg_indoors()) && fg[FG_STATE] >= FG_IN;
}
static void vfg_release(const char* why) {
    if (vfg.built && vfg.state != VFG_NONE) {
        FN(0x2f73b8, void, P<u8>)(vfg_holder());
        LOG_INFO(Core_ARM11, "native port: roller toolbox: released ({})", why);
    }
    vfg.state = VFG_NONE;
    vfg.tries = 0;
    vfg.fg = 0;
}
/* From the fg's own tick (c_fg_load), with the fg object. -> 1 while ours is still loading (the fg waits for it, so
   the ground items it makes next, a dropped roller included, find it). */
static int vfg_tick(P<u8> fg) {
    static const bool nose_test = std::getenv("VINS_NOSE_TEST") != nullptr; /* (debug: port_items.cpp; this tick runs
                                                                               while an fg loads, the title's too) */
    if (nose_test) {
        NoseTestAll();
    }
    if (vfg.state != VFG_NONE && fg.a != vfg.fg) { /* a new fg without the release we hook: leave the old one */
        LOG_WARNING(Core_ARM11, "native port: roller toolbox: the fg changed without a release");
        vfg.state = VFG_NONE;
        vfg.tries = 0;
        vfg.fg = 0;
    }
    if (fg[FG_STATE] < FG_IN || vfg.state == VFG_READY || vfg.state == VFG_FAILED) {
        return 0;
    }
    /* (test switch VINS_FG_TEST_IN: the indoor file at the title screen's demo town, which counts as outdoors, to see it
       load and link without input; the roller then shows the stock box outdoors) */
    const int want = vfg_indoors() || std::getenv("VINS_FG_TEST_IN");
    if (vfg.state == VFG_NONE) {
        vfg.indoor = want;
    } else if (vfg.indoor != want) { /* (the game releases its file when the room changes; not seen) */
        return 0;
    }
    if (!vfg.built) {
        FN(0x4ee594, void, P<u8>)(vfg_holder());
        vfg.built = 1;
    }
    P<u8> heap = *P<P<u8>>(fg + 0x20);
    const char* const fname = vfg.indoor ? VFG_PATH_IN : VFG_PATH;
    Local<u32[2]> path;
    path[0] = SAFE_STRING;
    path[1] = GS(fname).a;
    if (vfg.state == VFG_NONE) {
        LOG_INFO(Core_ARM11, "native port: roller toolbox: loading {} (fg state {})", fname, int(fg[FG_STATE]));
    }
    vfg.state = VFG_LOADING;
    vfg.fg = fg.a;
    if (!FN(0x317a50, int, P<u8>, P<u32>, P<u8>, int)(vfg_holder(), P<u32>(path.ptr().a), heap, 0x80)) {
        if (++vfg.tries >= VFG_TRIES) {
            vfg.state = VFG_FAILED;
            LOG_ERROR(Core_ARM11, "native port: roller toolbox: {} did not load", fname);
            return 0;
        }
        return 1;
    }
    if (!*P<u32>(vfg_holder() + 8)) { /* done, but no file (not there, or no room): the stock box */
        vfg.state = VFG_FAILED;
        LOG_ERROR(Core_ARM11, "native port: roller toolbox: {} did not load (no file)", fname);
        return 0;
    }
    /* the outdoor flags (main memory) indoors too: the game's indoor file goes to video memory (0x30000, 0x30000,
       0x20000) and drops its IMAG (FUN_00178d78); ours is small and stays whole */
    FN(0x4eada4, void, P<u8>, u32, u32, u32)(vfg_holder(), 0x10000, 0x10000, 0x10000);
    FN(0x317a88, void, P<u8>, P<u8>, u32, int)(vfg_holder(), fg + 0x14, 0, 1);
    const u32 common = FN(0x594d8c, u32)();
    FN(0x317a88, void, P<u8>, P<u8>, u32, int)(vfg_holder(), fg + 0x14, common, 1);
    vfg.state = VFG_READY;
    /* holder+0xc: what linking left unresolved (0 = every reference found; bit 2 = a shader, DefaultShader used) */
    const char* const mname = vfg.indoor ? VFG_MODEL_IN : VFG_MODEL;
    LOG_INFO(Core_ARM11, "native port: roller toolbox: {} in after {} frames (unresolved {:#x}; {} at {:#x})", fname,
             vfg.tries, P<u32>(vfg_holder().a)[3].get(), mname,
             FN(0x4a6bb8, u32, P<u8>, P<const char>)(vfg_holder() + 8, GS(mname)));
    if (!vfg.indoor && std::getenv("VINS_GPU_WATCH")) { /* debug tool: the GPU logs the texture bound for draws from our file and the
        stock toolbox (acnl_video pica/pica_core.cpp g_vins_watch_*; work/findings/ground_items_fg.md) */
        const u32 file = P<u32>(vfg_holder().a)[2].get();
        const u32 size = P<u32>(file)[3].get();
        const u32 phys = file >= 0x30000000 ? file - 0x10000000 : file - 0x14000000 + 0x20000000;
        g_vins_watch_lo = phys;
        g_vins_watch_hi = phys + size;
        g_vins_watch_logs = 0;
        const u32 sf = P<u32>(fg.a + 0x13c)[0].get(); /* the game's FgItemOutside.bcres */
        g_vins_stock_idx = (sf >= 0x30000000 ? sf - 0x10000000 : sf - 0x14000000 + 0x20000000) + 0x682c0;
        LOG_INFO(Core_ARM11, "native port: roller toolbox: watching {:#x}..{:#x} (file {:#x}, sheet at +0x24180); "
                 "stock file {:#x}, its toolbox index buffer {:#x}", phys, phys + size, file, sf, g_vins_stock_idx);
    }
    return 0;
}
/* bl FUN_0059a644 at 0x59d5d0 in the fg's tick FUN_0059d554 (0 = still loading: the tick stops there this frame). */
int c_fg_load(P<u8> fg) {
    int r = FN(0x59a644, int, P<u8>)(fg);
    if (r && vfg_tick(fg)) {
        return 0;
    }
    return r;
}
/* bl FUN_002f73b8 at 0x59e5d0: the game's fg file goes, and ours with it. */
void c_fg_release(P<u8> holder) {
    FN(0x2f73b8, void, P<u8>)(holder);
    vfg_release("with the game's");
}
/* bl FUN_005361a8 at 0x58f574 (r0 = the ground item): note which item the model is for. */
u32 c_fg_rec(P<u16> item) {
    vfg.item = item[0];
    vfg.ours = 0;
    return FN(0x5361a8, u32, P<u16>)(item);
}
/* bl FUN_005360e0 at 0x58f624 (&the model index byte on FUN_0058f558's stack, outdoors): the roller's own model while
   ours is in. Indoors the byte is changed too: FUN_0058f558 hands it to FUN_0058fde0 as the draw key's model index. */
u32 c_fg_name(P<u8> idx, int out) {
    const u32 roller = RollerItemId();
    const u32 stock = FN(0x5360e0, u32, P<u8>, int)(idx, out);
    if (roller && (vfg.item & 0x7fff) == (roller & 0x7fff)) {
        const bool ok = vfg_usable();
        LOG_INFO(Core_ARM11, "native port: roller toolbox: a dropped roller ({:#x}): {} (outdoors {}, state {})", vfg.item,
                 ok ? "ours" : "the stock model", out, vfg.state);
        if (ok) {
            vfg.ours = 1;
            vfg.stock = stock;
            if (!out) {
                idx[0] = u8(VFG_KEY_IN);
            }
            return GS(out ? VFG_MODEL : VFG_MODEL_IN).a;
        }
    }
    return stock;
}
/* bl FUN_0074862c at 0x58f688 (the item record, outdoors): which of the game's shared sheets the item is drawn with,
   from the model-name table by the model index (1 / 2; 0 = none). The ground-item renderer FUN_00590298 draws items
   of a sheet with that sheet's template material (fg+0x45a8 / +0x45ac, key flag 0x10000000) and skips state while
   the draw key (item+0x74, FUN_0058fde0: bits 8-15 the model index, 16-27 the sheet or the index) repeats: our
   roller was drawn with the stock atlas, and as a copy of a watering can's box next to one (the user, 2026-11-16/17).
   Ours: none, so its own material and a key of its own. */
u32 c_fg_group(P<u8> rec, int out) {
    if (vfg.ours) {
        return 0;
    }
    return FN(0x74862c, u32, P<u8>, int)(rec, out);
}
/* bl FUN_004a6bb8 at 0x58f640 (fg+0x13c, the name): ours looked up in our file (the game's model if it is not there). */
u32 c_fg_model(P<u32> file, P<const char> name) {
    if (name.a == GS(VFG_MODEL).a || name.a == GS(VFG_MODEL_IN).a) {
        u32 m = vfg_usable() ? FN(0x4a6bb8, u32, P<u8>, P<const char>)(vfg_holder() + 8, name) : 0;
        if (m) {
            return m;
        }
        LOG_WARNING(Core_ARM11, "native port: roller toolbox: our model not found, the game's");
        return FN(0x4a6bb8, u32, P<u32>, P<const char>)(file, vfg.stock ? P<const char>(vfg.stock) : GS(VFG_STOCK));
    }
    return FN(0x4a6bb8, u32, P<u32>, P<const char>)(file, name);
}

void RollerTick(P<u8> pl) {
    roller_tick(pl);
    rw_tick();
    if (pl) {
        rl_letter_tick();
    }
}
int RollerFlowEvent(int id) {
    if (id != EV_GIVE) {
        return 1;
    }
    P<u8> p = rl_player_block();
    if (!p || !RollerItemId()) {
        return 1;
    }
    Local<u16[2]> it;
    item_make(P<u16>(it.ptr().a), RollerItemId());
    if (give_pockets(p + 0x6BD0, P<u16>(it.ptr().a), 0, 1)) {
        FN(0x58d3b4, void, u32, float)(SE_GET, 0.0f);
        LOG_INFO(Core_ARM11, "native port: roller: bought from Mabel");
    }
    return 1;
}
int RollerFlowBranch(int id) {
    if (id == BR_LETTER) {
        RlPlayer* e = rl_me(0);
        return e && e->sent && RollerItemId() ? 1 : 0;
    }
    if (id == BR_POCKET) {
        P<u8> p = rl_player_block();
        if (!p) {
            return 1;
        }
        for (int i = 0; i < 16; i++) {
            P<u32> s = FN(0x724424, P<u32>, P<u8>, int, int)(p + 0x6BD0, i, 0);
            if (s && (*s & 0x7fff) == 0x7ffe) {
                return 0; /* a free pocket */
            }
        }
        return 1;
    }
    return 0;
}
int RollerDebugLetter() {
    if (!RollerItemId()) {
        return 0;
    }
    RlPlayer* e = rl_me(1);
    if (!rl_post_letter()) {
        return 2;
    }
    if (e) {
        e->sent = 1;
        if (!e->due) {
            e->due = static_cast<u16>(rl_today());
        }
    }
    LOG_INFO(Core_ARM11, "native port: roller: Sable's letter posted again (debug)");
    return 1;
}
void RollerSave() {
    if (rl_dat.magic != RL_MAGIC) {
        return;
    }
    save_write(GS(RL_PATH), 0, GuestOf(&rl_dat), static_cast<u32>(sizeof(RlDat)), 0);
}
void RollerLoad2() {
    if (save_read(GS(RL_PATH), 0, GuestOf(&rl_dat), static_cast<u32>(sizeof(RlDat))) != 1 || rl_dat.magic != RL_MAGIC ||
        rl_dat.version != 1) {
        std::memset(&rl_dat, 0, sizeof rl_dat);
    }
}
/* The letter's sender line (bl FUN_005ea964 at 0x758668 in FUN_00758204: (line, ?, "SYS_2D_Mail", message, ?)):
   message 38 is the glue MailKind's mark for Sable's letter; the line gets "From the Able Sisters" the way
   FUN_00312a4c fills it (the string's vt+0x14 with a WordRes {0x90a570, text, 0x3fffffff}, as port_items.cpp's
   custom names), then FUN_005ec73c draws it as FUN_005ea964 would. */
#define RL_SENDER_MARK 38
int c_mail_sender(P<u8> line, u32 a1, P<const char> file, int msg, u32 a4) {
    if (msg != RL_SENDER_MARK) {
        return FN(0x5ea964, int, P<u8>, u32, P<const char>, int, u32)(line, a1, file, msg, a4);
    }
    P<u8> sb = line + 0x28;
    Local<u32[3]> ref;
    ref[0] = 0x90a570;
    ref[1] = GS16("From the Able Sisters").a;
    ref[2] = 0x3fffffff;
    FN(U32(U32(sb) + 0x14), void, P<u8>, P<u32>)(sb, P<u32>(ref.ptr().a));
    return FN(0x5ec73c, int, u32, u32, P<u8>, u32)(U32(line + 0x18), a1, sb, a4) ? 1 : 0;
}

/* The shared branch handler's hook (glue FlowBranch): 0xF8.. -> the case index. */
int c_flow_branch(P<u8> irecept, P<s32> result, P<u8> node) {
    (void)irecept;
    *result = RollerFlowBranch(*P<u16>(U32(node + 4) + 0xa));
    return 1;
}
/* The can's A with the roller in the hand (bl FUN_0064d0b8 at 0x66a7dc): held back, or the stock watering state. */
int c_can_a(P<u8> pl, u32 state, u32 arg) {
    if (rw_mode == RW_GO || !RollerHeld()) {
        if (rw_mode == RW_GO) {
            rw_mode = RW_OFF;
            rw_pl = P<u8>();
        }
        return FN(0x64d0b8, int, P<u8>, u32, u32)(pl, state, arg);
    }
    if (rw_mode == RW_OFF) {
        rw_mode = RW_HOLD;
        rw_t = 0;
        rw_pl = pl;
    }
    return 1;
}
/* From c_stick (port_fpcam.cpp), the local player's input this tick and the real stick. -> the stick to give the game
   (0: the real one): still while A is held back; at half while rolling (the user, 2026-11-16: 0.4; the game's walk
   speed follows how far the stick is pushed). */
#define RW_SPEED 0.4f
PORT_VAR(float[2], rw_stick); /* (the game reads it) */
P<float> RollerStick(P<u8> pl, P<float> st) {
    float* out = v_rw_stick.get();
    out[0] = out[1] = 0.0f;
    const P<float> still = GuestOf(out);
    if (rw_mode == RW_OFF || rw_mode == RW_GO) {
        return P<float>();
    }
    if (pl != rw_pl || !RollerHeld()) {
        rw_off();
        return P<float>();
    }
    const int held = pl[0x91b] & A_BIT;
    if (rw_mode == RW_HOLD) {
        if (!held) { /* a tap: the stock pour (one roll) */
            rw_mode = RW_GO;
            pl[0x91a] = A_BIT;
            pl[0x91b] = 0;
            return still;
        }
        pl[0x91a] = pl[0x91b] = 0;
        if (++rw_t < RW_HOLD_T) {
            return still;
        }
        rw_mode = RW_WALK;
        rw_tried = 0;
        rw_pose(pl, 1);
        LOG_INFO(Core_ARM11, "native port: roller: walk and roll");
        return still;
    }
    if (!held) { /* RW_WALK: let go */
        rw_off();
        pl[0x91a] = pl[0x91b] = 0;
        return P<float>();
    }
    pl[0x91a] = pl[0x91b] = 0; /* no tools, talks or pick-ups while rolling */
    if (!st) {
        return P<float>();
    }
    out[0] = st[0] * RW_SPEED;
    out[1] = st[1] * RW_SPEED;
    return still; /* (out, halved) */
}
int RollerHeld() {
    P<u8> actor = FN(0x5c33cc, P<u8>, int, int)(4, 0); /* the local player's actor */
    const u32 roller = RollerItemId();
    P<u16> held = actor && roller ? held_item(actor + 0x1b4) : P<u16>();
    return held && (*held & 0x7fff) == roller;
}
int RollerSlot() {
    return rl_slot >= 0 ? rl_slot : 0;
}
int RollerPage() {
    return rl_slot >= 0 ? rl_page : dpage;
}
P<const u16> RollerTitle() { /* the roller's design's title (record +0): from its page's store when another is shown */
    P<u8> base = rl_slot >= 0 && rl_page != dpage ? buf(rl_page) : live();
    return base ? P<const u16>((base + static_cast<u32>(RollerSlot()) * 0x870).a) : P<const u16>();
}
void RollerLoad(int slot) {
    if (slot < 0 || slot > 9) {
        return;
    }
    const int changed = slot != RollerSlot() || rl_slot < 0 || rl_page != dpage;
    rl_slot = slot;
    rl_page = dpage;
    LOG_INFO(Core_ARM11, "native port: roller: design slot {} loaded{}", slot, changed ? "" : " (again)");
}

bool InstallDpages() {
    return InstallFile("dpages", {{"dpage_go", ENTRY(dpage_go)},
                                  {"dpage_stage", ENTRY(dpage_stage)},
                                  {"dpage_save", ENTRY(dpage_save)},
                                  {"dpage_load", ENTRY(dpage_load)},
                                  {"dpage_tick", ENTRY(dpage_tick)},
                                  {"c_tile_tex", ENTRY(c_tile_tex)},
                                  {"c_tile_owner", ENTRY(c_tile_owner)},
                                  {"c_place_design", ENTRY(c_place_design)},
                                  {"c_pour_se", ENTRY(c_pour_se)},
                                  {"c_can_a", ENTRY(c_can_a)},
                                  {"c_flow_branch", ENTRY(c_flow_branch)},
                                  {"c_mail_sender", ENTRY(c_mail_sender)},
                                  {"c_fg_release", ENTRY(c_fg_release)},
                                  {"c_fg_load", ENTRY(c_fg_load)},
                                  {"c_fg_group", ENTRY(c_fg_group)},
                                  {"c_fg_rec", ENTRY(c_fg_rec)},
                                  {"c_fg_name", ENTRY(c_fg_name)},
                                  {"c_fg_model", ENTRY(c_fg_model)},
                                  {"c_pour_fx", ENTRY(c_pour_fx)},
                                  {"c_pour_ground", ENTRY(c_pour_ground)},
                                  {"c_design_rec", ENTRY(c_design_rec)},
                                  {"c_worn_rec", ENTRY(c_worn_rec)},
                                  {"c_local_design", ENTRY(c_local_design)},
                                  {"c_dsn_refresh", ENTRY(c_dsn_refresh)},
                                  {"c_dsn_tiles", ENTRY(c_dsn_tiles)},
                                  {"c_icon_tex", ENTRY(c_icon_tex)},
                                  {"dpage_label", ENTRY(dpage_label)},
                                  {"dpage_icons", ENTRY(dpage_icons)},
                                  {"c_edit_open", ENTRY(c_edit_open)},
                                  {"c_edit_model", ENTRY(c_edit_model)},
                                  {"c_edit_turn", ENTRY(c_edit_turn)},
                                  {"c_edit_back", ENTRY(c_edit_back)},
                                  {"opt_edit", ENTRY(opt_edit)},
                                  {"opt_shape", ENTRY(opt_shape)},
                                  {"opt_dress", ENTRY(opt_dress)},
                                  {"opt_shirt", ENTRY(opt_shirt)},
                                  {"opt_hat", ENTRY(opt_hat)},
                                  {"opt_styles", ENTRY(opt_styles)},
                                  {"opt_styles2", ENTRY(opt_styles2)},
                                  {"style_0", ENTRY(style_n<0>)},
                                  {"style_1", ENTRY(style_n<1>)},
                                  {"style_2", ENTRY(style_n<2>)},
                                  {"style_3", ENTRY(style_n<3>)},
                                  {"style_4", ENTRY(style_n<4>)},
                                  {"style_5", ENTRY(style_n<5>)},
                                  {"shape_0", ENTRY(shape_n<0>)},
                                  {"shape_1", ENTRY(shape_n<1>)},
                                  {"shape_2", ENTRY(shape_n<2>)},
                                  {"shape_3", ENTRY(shape_n<3>)},
                                  {"shape_4", ENTRY(shape_n<4>)},
                                  {"shape_5", ENTRY(shape_n<5>)},
                                  {"shape_6", ENTRY(shape_n<6>)},
                                  {"shape_7", ENTRY(shape_n<7>)},
                                  {"shape_8", ENTRY(shape_n<8>)},
                                  {"shape_9", ENTRY(shape_n<9>)},
                                  {"c_module_note", ENTRY(c_module_note)},
                                  {"c_room_modules", ENTRY(c_room_modules)},
                                  {"qr_room", ENTRY(qr_room)},
                                  {"c_canvas_write", ENTRY(c_canvas_write)},
                                  {"c_canvas_read", ENTRY(c_canvas_read)},
                                  {"c_canvas_load", ENTRY(c_canvas_load)},
                                  {"c_canvas_get", ENTRY(c_canvas_get)},
                                  {"c_pal_build", ENTRY(c_pal_build)},
                                  {"c_pal_back", ENTRY(c_pal_back)},
                                  {"c_tile_flags", ENTRY(c_tile_flags)},
                                  {"c_tile_fade", ENTRY(c_tile_fade)}});
}

/* The C code's tex_fill (not replaced: only ported functions call it) against ours on made-up designs, every style,
   alone and with neighbours; the canvas functions and the tile owner against their C versions. */
int TestDpages() {
    int differ = 0, n = 0, first_bad = -1;
    u8* recs = v_t_recs.get();
    for (int r = 0; r < 4; r++) {
        u8* d = recs + r * 0x870;
        for (int i = 0; i < 15; i++) {
            d[0x58 + i] = static_cast<u8>((i * 11 + r * 7) % 0x9f);
        }
        for (int y = 0; y < 32; y++) {
            for (int x = 0; x < 32; x++) {
                int dx = x - 16 + r * 3, dy = y - 16;
                u32 v = dx * dx + dy * dy < 100 + r * 60 ? static_cast<u32>(x ^ y ^ r) % 15 : 0xf;
                if (r == 3 && x < 4) {
                    v = 0xf;
                }
                u8& b = d[0x6c + y * 16 + (x >> 1)];
                b = static_cast<u8>(x & 1 ? (b & 0xf) | (v << 4) : (b & 0xf0) | v);
            }
        }
    }
    const int kept_ok = dmask_ok;
    dmask_ok = 0; /* as the C code's own (its mask is never taken: its dpage_tick no longer runs) */
    P<const u8> rp[4];
    for (int r = 0; r < 4; r++) {
        rp[r] = GuestOf(&recs[r * 0x870]);
    }
    u16(&tt)[2][DP_TEX_BYTES / 2] = v_t_tex.get();
    P<u16> t0 = GuestOf(&tt[0][0]), t1 = GuestOf(&tt[1][0]);
    const u32 blob_fill = 0; /* (the C code is gone) */
    for (int s = 0; s <= STYLES && blob_fill; s++) {
        for (int r = 0; r < 4; r++) {
            recs[r * 0x870 + DESIGN_STYLE] = static_cast<u8>(s);
        }
        for (int a = 0; a < 2; a++) {
            P<const u8> ar[9];
            for (int i = 0; i < 9; i++) {
                ar[i] = i == 4 ? rp[0] : i % 3 == 0 ? P<const u8>() : rp[1 + i % 3];
                v_t_around.get()[i] = ar[i].a;
            }
            const int c0 = tex_fill(rp[0], t0, a ? ar : nullptr);
            const int c1 = FN(blob_fill, int, P<const u8>, P<u16>, P<void>)(
                rp[0], t1, a ? P<void>(GuestOf(&v_t_around.get()[0])) : P<void>());
            n++;
            if (c0 != c1 || std::memcmp(tt[0], tt[1], DP_TEX_BYTES) != 0) {
                differ++;
                if (first_bad < 0) {
                    first_bad = s * 2 + a;
                }
            }
        }
    }
    dmask_ok = kept_ok;

    std::memset(tt, 0, sizeof tt);
    u32(&cx)[2][3] = v_t_ctx.get();
    for (int k = 0; k < 2; k++) {
        cx[k][0] = (k ? t1 : t0).a;
        cx[k][1] = 32;
        cx[k][2] = 32;
    }
    P<u32> x0 = GuestOf(&cx[0][0]), x1 = GuestOf(&cx[1][0]);
    static const u32 vals[] = {CLEAR_A, CLEAR_B, 0x1234, 0xffff00ffu, CLEAR_A | 0x10000, 0x0f0f};
    for (u32 i = 0; i < 64; i++) {
        const u32 x = (i * 7) % 32, y = (i * 13) % 32, v = vals[i % 6];
        c_canvas_write(x0, x, y, v);
        CallOriginal("c_canvas_write", {x1.a, x, y, v});
    }
    n++;
    if (std::memcmp(tt[0], tt[1], DP_TEX_BYTES) != 0) {
        differ++;
    }
    for (u32 i = 0; i < 64; i++) {
        const u32 x = (i * 7) % 32, y = (i * 13) % 32;
        n += 2;
        if (c_canvas_read(x0, x, y) != CallOriginal("c_canvas_read", {x1.a, x, y})) {
            differ++;
        }
        if (c_canvas_get(x0, x, y) != CallOriginal("c_canvas_get", {x0.a, x, y})) {
            differ++;
        }
    }

    Local<u16[2]> it;
    static const u16 flags[] = {0x0000, 0x0012, 0x00f9, 0x0105, 0x0213, 0x00a7};
    for (const u16 f : flags) {
        it[0] = 0x9d;
        it[1] = f;
        n++;
        if (static_cast<u32>(c_tile_owner(it)) != CallOriginal("c_tile_owner", {it.ptr().a})) {
            differ++;
        }
    }
    const std::string where = first_bad < 0 ? std::string()
                                            : " (first: tex_fill style " + std::to_string(first_bad / 2) +
                                                  (first_bad & 1 ? " with neighbours)" : ")");
    LOG_INFO(Core_ARM11, "native port: dpages: {} of {} checks differ{}", differ, n, where);
    return differ ? 1 : 0;
}

} // namespace Native::Port
