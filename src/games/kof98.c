/* the KOF98 module (src/widescreen.c has the registry): widescreen for The King of Fighters '98, ported from kof98recomp (src/game.c, MIT, Copyright (c) 2026
 * sp00nznet; https://github.com/danilopaulinodasilva/kof98recomp). The reasoning behind every entry is in that
 * file and its docs/game-notes.md; the short version:
 *
 * Stage backgrounds are layers of 32 sprite columns (a 512-pixel ring). The game streams tiles into the columns
 * near the camera and hides the rest; both ranges are immediates sized for 320 pixels, so a wider screen widens
 * them by the margin on each side. Stages are 768 pixels wide, so the camera range shrinks by the (rounded)
 * margin and the stage corners (wall carries) move in with it. Margins stop at 80 pixels: the streaming window
 * must fit the 512-pixel ring.
 *
 * Other screens are drawn for 320 pixels: their backgrounds (20 columns at X 0..304) get copies of their own
 * columns in the margins, mirrored or repeated, for a known list of backgrounds. kof98recomp also paints new
 * margin art for the two stone backgrounds (assets/kof98, bundled); without it they are mirrored.
 *
 * The patches are applied to the P-ROM (and the 68000's view of its first MB) after loading, only when every
 * original word matches, before the program's id is taken: the widened program is translated (and cached) on its
 * own, once per width (main.c, tools/recomp_ngcd.py --width). */
#include "widescreen.h"
#include "platform.h"
#include "miniz.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* addr, original value, change per pixel of margin, slack in pixels, margin rounded up to whole columns */
static const struct { uint32_t addr; uint16_t orig; int per_px, slack, round; } kof98_wide[] = {
    /* tile streaming window: set up (two layer kinds), then followed */
    { 0x007B58, 0x0010, 1, 0, 1 }, { 0x007B60, 0x0160, 2, 0, 1 },
    { 0x007BF4, 0x0010, 1, 0, 1 }, { 0x007BFE, 0x0150, 1, 0, 1 },
    { 0x0083D6, 0x0150, 1, 0, 1 }, { 0x0083EE, 0x0010, 1, 0, 1 },
    { 0x008694, 0x0150, 1, 0, 1 }, { 0x0086AC, 0x0010, 1, 0, 1 },
    /* visible columns: x + offset must be within limit (as x << 7, and x) */
    { 0x007FCA, 0x0780, 128, 8, 0 }, { 0x007FCE, 0xA600, 256, 8, 0 },
    { 0x007FEE, 0x0780, 128, 8, 0 }, { 0x007FF2, 0xA600, 256, 8, 0 },
    { 0x00802C, 0x000F, 1, 8, 0 },   { 0x008030, 0x014C, 2, 8, 0 },
    { 0x008054, 0x000F, 1, 8, 0 },   { 0x008058, 0x014C, 2, 8, 0 },
    /* the same for layers with a height per column (railings, floors) */
    { 0x00824C, 0x0780, 128, 8, 0 }, { 0x008250, 0xA600, 256, 8, 0 },
    { 0x008278, 0x0780, 128, 8, 0 }, { 0x00827C, 0xA600, 256, 8, 0 },
    { 0x0082C2, 0x000F, 1, 8, 0 },   { 0x0082C6, 0x014C, 2, 8, 0 },
    { 0x0082F2, 0x000F, 1, 8, 0 },   { 0x0082F6, 0x014C, 2, 8, 0 },
    /* camera limits, set up by each of the nine stages (the high word of 16.16 x) */
    { 0x091182, 0x0000, 1, 0, 1 },   { 0x09118A, 0x01C0, -1, 0, 1 },
    { 0x091504, 0x0000, 1, 0, 1 },   { 0x09150C, 0x01C0, -1, 0, 1 },
    { 0x09192A, 0x0000, 1, 0, 1 },   { 0x091932, 0x01C0, -1, 0, 1 },
    { 0x091A6E, 0x0000, 1, 0, 1 },   { 0x091A76, 0x01C0, -1, 0, 1 },
    { 0x0920BA, 0x0000, 1, 0, 1 },   { 0x0920C2, 0x01C0, -1, 0, 1 },
    { 0x0922B0, 0x0000, 1, 0, 1 },   { 0x0922B8, 0x01C0, -1, 0, 1 },
    { 0x092656, 0x0000, 1, 0, 1 },   { 0x09265E, 0x01C0, -1, 0, 1 },
    { 0x092824, 0x0000, 1, 0, 1 },   { 0x09282C, 0x01C0, -1, 0, 1 },
    { 0x092AE6, 0x0000, 1, 0, 1 },   { 0x092AEE, 0x01C0, -1, 0, 1 },
    /* stage corners, world X 32 and 736: the test, then where a carry stands */
    { 0x018098, 0x0020, 1, 0, 1 },   { 0x0180A2, 0x02E0, -1, 0, 1 },
    { 0x025628, 0x0020, 1, 0, 1 },   { 0x025636, 0x02E0, -1, 0, 1 },
    { 0x02571A, 0x0020, 1, 0, 1 },   { 0x025728, 0x02E0, -1, 0, 1 },
    { 0x016B84, 0x0020, 1, 0, 1 },   { 0x016B90, 0x02E0, -1, 0, 1 },
    { 0x016B9A, 0x0020, 1, 0, 1 },   { 0x016BA6, 0x02E0, -1, 0, 1 },
};
#define N_WIDE (sizeof kof98_wide / sizeof kof98_wide[0])
#define MAX_MARGIN 80

/* backgrounds of 320-pixel screens, known by their first tile: period > 0 repeats every `period` columns
   instead of mirroring, colour 1 draws the copies in palette index 1 (the character select's gradient),
   bands: extend only while every column shows the same tiles. `art`: margins from kof98recomp's painted art
   (assets/kof98/, KOF98_ASSETS overrides), the background's X 0 at art_x in the image (art_xl for the left
   margin: mode select shows the stone 16 pixels on); without the file they are mirrored. */
static const struct { uint32_t tile; int period, colour, bands; const char *art; int art_x, art_xl; } kof98_bg[] = {
    { 0x07417, 0, 0, 0, "stone.png", 80, 80 },     /* stone: how to play, ranking */
    { 0x07425, 0, 0, 0, "stone.png", 96, 80 },     /* the same 16 pixels on: mode select */
    { 0x07416, 0, 0, 0 },                           /* continue */
    { 0x0787E, 0, 1, 0 },                           /* character select: blue to red */
    { 0x07824, 10, 1, 0 },                          /* and its "K.O.F." lettering */
    { 0x097B6, 0, 0, 0, "stone-red.png", 80, 80 }, /* red stone behind the title logo */
    { 0x094FC, 0, 0, 0 }, { 0x09B72, 0, 0, 0 },     /* intro */
    { 0x0D23F, 0, 0, 0 }, { 0x0D526, 0, 0, 0 },
    { 0x099BC, 0, 0, 0 },                           /* intro: Kyo from behind (top rows in the bars' tile) */
    { 0x08DD0, 0, 0, 0 }, { 0x08EE8, 0, 0, 0 },     /* team story */
    { 0x0E15F, 0, 0, 0 }, { 0x0E1A7, 0, 0, 0 }, { 0x0E1F3, 0, 0, 0 },   /* continue countdown */
    { 0x0E237, 0, 0, 0 }, { 0x0E273, 0, 0, 0 }, { 0x0E29B, 0, 0, 0 },
    { 0x0E2C3, 0, 0, 0 }, { 0x0E2D7, 0, 0, 0 }, { 0x0E2EB, 0, 0, 0 },
    { 0x07612, 0, 0, 0 },                           /* the white flash of a K.O. */
    { 0x09128, 0, 0, 1 },                           /* letterbox bars: title, intro */
};
#define N_BG (sizeof kof98_bg / sizeof kof98_bg[0])

/* 8-bit indexed PNG (colour type 3, no interlace) -> indices; NULL otherwise */
static uint8_t *read_indexed_png(const char *path, int *w, int *h, uint8_t rgb[768])
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *d = n > 33 && n < (16 << 20) ? malloc((size_t)n) : NULL;
    if (!d || fread(d, 1, (size_t)n, f) != (size_t)n || memcmp(d, "\x89PNG", 4)) { fclose(f); free(d); return NULL; }
    fclose(f);
    uint8_t *idat = NULL; size_t ilen = 0; int ok = 0;
    memset(rgb, 0, 768);
    for (long p = 8; p + 12 <= n;) {
        uint32_t len = rd32(d + p); const uint8_t *t = d + p + 4, *c = d + p + 8;
        if (p + 12 + (long)len > n) break;
        if (!memcmp(t, "IHDR", 4)) { *w = (int)rd32(c); *h = (int)rd32(c + 4); ok = c[8] == 8 && c[9] == 3 && c[12] == 0; }
        else if (!memcmp(t, "PLTE", 4)) memcpy(rgb, c, len < 768 ? len : 768);
        else if (!memcmp(t, "IDAT", 4)) { idat = realloc(idat, ilen + len); memcpy(idat + ilen, c, len); ilen += len; }
        p += 12 + len;
    }
    free(d);
    if (!ok || !idat || *w <= 0 || *h <= 0 || *w > 4096 || *h > 4096) { free(idat); return NULL; }
    size_t stride = (size_t)*w + 1, rawn = stride * (size_t)*h;
    uint8_t *raw = malloc(rawn), *out = malloc((size_t)*w * *h);
    size_t got = tinfl_decompress_mem_to_mem(raw, rawn, idat, ilen, TINFL_FLAG_PARSE_ZLIB_HEADER);
    free(idat);
    if (got != rawn) { free(raw); free(out); return NULL; }
    for (int y = 0; y < *h; y++) {             /* PNG filters, 1 byte per pixel */
        uint8_t ft = raw[y * stride], *cur = raw + y * stride + 1, *prev = y ? raw + (y - 1) * stride + 1 : NULL;
        for (int x = 0; x < *w; x++) {
            int a = x ? cur[x - 1] : 0, b = prev ? prev[x] : 0, c = (x && prev) ? prev[x - 1] : 0, v = cur[x];
            switch (ft) {
            case 1: v += a; break;
            case 2: v += b; break;
            case 3: v += (a + b) / 2; break;
            case 4: { int pp = a + b - c, pa = abs(pp - a), pb = abs(pp - b), pc = abs(pp - c);
                      v += pa <= pb && pa <= pc ? a : pb <= pc ? b : c; } break;
            }
            cur[x] = (uint8_t)v;
        }
        memcpy(out + (size_t)y * *w, cur, (size_t)*w);
    }
    free(raw);
    return out;
}

/* 16-pixel columns cut from the art, made once per background and X */
static struct { uint8_t *png; int w, h, tried; } art[N_BG];
/* the columns cut so far; each column's pixels are allocated on their own, since the renderer keeps the pointers
   handed out this frame (NglExtraSprite.art): pixels inside the growing array moved with realloc and left those
   dangling (a crash in the attract sequence, when a new column was cut after others in the same frame) */
static struct { int bg, x, empty; uint8_t *px; } *cols;
static int ncols;

/* any listed background takes art from bg_<first tile>.png (a template is the picture at X 80 with
   80-pixel margins), the picture's X 0 at 80 in the image */
static const char *art_name(int bg, char *buf, size_t n)
{
    if (kof98_bg[bg].art) return kof98_bg[bg].art;
    snprintf(buf, n, "bg_%05X.png", kof98_bg[bg].tile);
    return buf;
}
static int art_x0(int bg, int x) { return kof98_bg[bg].art ? (x < 0 ? kof98_bg[bg].art_xl : kof98_bg[bg].art_x) : 80; }

static const uint8_t *art_column(int bg, int x)
{
    char nb[2][32];
    if (!art[bg].tried) {
        art[bg].tried = 1;
        for (int i = 0; i < bg; i++)
            if (!strcmp(art_name(i, nb[0], 32), art_name(bg, nb[1], 32)) && art[i].png) { art[bg] = art[i]; break; }
        if (!art[bg].png) {
            char path[1100];
            const char *dir = getenv("KOF98_ASSETS");
            if (dir) snprintf(path, sizeof path, "%s/%s", dir, art_name(bg, nb[0], 32));
            else snprintf(path, sizeof path, "%s/assets/kof98/%s", plat_exe_dir(), art_name(bg, nb[0], 32));
            FILE *probe = fopen(path, "rb");
            if (!probe) { if (kof98_bg[bg].art) port_log("widescreen: no margin art at %s - mirrored\n", path); return NULL; }
            fclose(probe);
            uint8_t rgb[768];
            uint8_t *png = read_indexed_png(path, &art[bg].w, &art[bg].h, rgb);
            /* colours an editor added become the nearest of the background's 15 */
            for (int i = 0; png && i < art[bg].w * art[bg].h; i++) {
                if (png[i] < 16) continue;
                const uint8_t *c = rgb + png[i] * 3;
                int best = 1, best_d = 1 << 30;
                for (int k = 1; k < 16; k++) {
                    int dr = c[0] - rgb[k * 3], dg = c[1] - rgb[k * 3 + 1], db = c[2] - rgb[k * 3 + 2], dd = dr * dr + dg * dg + db * db;
                    if (dd < best_d) { best_d = dd; best = k; }
                }
                png[i] = (uint8_t)best;
            }
            art[bg].png = png;
            port_log(png ? "widescreen: margin art %s\n" : "widescreen: no margin art at %s - mirrored\n", path);
        }
    }
    if (!art[bg].png) return NULL;
    for (int i = 0; i < ncols; i++)
        if (cols[i].bg == bg && cols[i].x == x) return cols[i].empty ? NULL : cols[i].px;
    void *grown = realloc(cols, sizeof *cols * (size_t)(ncols + 1));
    uint8_t *px = malloc(16 * 512);
    if (!grown || !px) { free(px); if (grown) cols = grown; return NULL; }
    cols = grown;
    cols[ncols].px = px;
    cols[ncols].bg = bg; cols[ncols].x = x;
    memset(px, 0, 16 * 512);
    int x0 = art_x0(bg, x) + x, any = 0;
    for (int y = 0; y < art[bg].h && y < 512; y++)
        for (int i = 0; i < 16; i++)
            if (x0 + i >= 0 && x0 + i < art[bg].w) any |= px[y * 16 + i] = art[bg].png[y * art[bg].w + x0 + i];
    cols[ncols].empty = !any;          /* the picture's own place: the other methods */
    ncols++;
    return any ? px : NULL;
}

/* a user's art (bg_<tile>.png, not the bundled margin art) painted in the middle as well (X 80-399, the original
   picture) replaces the whole picture, not only the margins */
static bool art_is_full(int bg)
{
    static signed char st[N_BG];
    if (!st[bg]) {
        art_column(bg, 0);
        st[bg] = -1;
        if (!kof98_bg[bg].art && art[bg].png && art[bg].w >= 80 + SCREEN_W)
            for (int y = 0; y < art[bg].h && st[bg] < 0; y++)
                for (int x = 80; x < 80 + SCREEN_W; x++) if (art[bg].png[y * art[bg].w + x]) { st[bg] = 1; break; }
    }
    return st[bg] > 0;
}

static uint32_t first_tile(const uint16_t *vram, int n, int rows)
{
    if (rows > 32) rows = 32;
    for (int i = 0; i < rows; i++) {
        uint32_t code = vram[n * 64 + i * 2] | (((uint32_t)vram[n * 64 + i * 2 + 1] << 12) & 0xF0000u);
        if (code) return code;
    }
    return 0;
}

static int same_columns(const uint16_t *vram, int first, int last, int rows)
{
    if (rows > 32) rows = 32;
    for (int n = first + 1; n <= last; n++)
        if (memcmp(vram + n * 64, vram + first * 64, (size_t)rows * 2 * sizeof(uint16_t))) return 0;
    return 1;
}

/* Fights (beyond kof98recomp):
 * - Stage layers are runs of separate (not sticky) sprites 16 pixels apart on one line. A slow far layer can
 *   run out of art before the edge of a wide picture when the camera is at a stage end (KOF98's Korea stage:
 *   its sky and buildings start 25 pixels in at the left end). A gap that lies wholly in a margin is filled
 *   with the layer's own edge columns, mirrored, as the menus' backgrounds are.
 * - The combo pop-ups ("RUSH n HITS", and the other messages drawn the same way) are rows of separate
 *   sprites, 6 tiles high, in palettes $90-$9F: they move out by the margin, to the edge of their side.
 * - The credits (fix layer row 29) are spread to the edges. */
/* a fix layer cell whose tile has no pixels */
static bool fix_blank(const uint16_t *vram, int col, int row)
{
    uint32_t code = vram[0x7000 + col * 32 + row] & 0xFFF;
    uint32_t size = ng->fix_size ? ng->fix_size : 0x20000;
    const uint8_t *t = ng->fix + ((code * 32) & (size - 1));
    for (int i = 0; i < 32; i++) if (t[i]) return false;
    return true;
}

static int kof98_fight(const uint16_t *vram, const int *sx, const int *sy, const int *srows, const int *full,
                       int margin, NglExtraSprite *out, int n_out, int max)
{
    const int W = SCREEN_W + 2 * margin;
    bool fight = false;
    for (int s = 1; s < 381;) {
        int e = s;
        while (e + 1 < 381 && !(vram[0x8200 + e + 1] & 0x40) && sy[e + 1] == sy[s] && full[e + 1] &&
               sx[e + 1] == ((sx[e] + 16) & 0x1FF)) e++;
        int len = e - s + 1;
        if (len >= 24 && full[s] && !(vram[0x8200 + s] & 0x40)) {          /* a stage layer */
            fight = true;
            /* the visible columns in screen order (screen x = hardware x + margin; the last 32 of the ring are left of the picture) */
            int lo = 1 << 20, hi = -(1 << 20), lo_n = -1, hi_n = -1;
            for (int n = s; n <= e; n++) {
                if (!srows[n]) continue;
                int x = (sx[n] + margin) & 0x1FF; if (x >= 0x200 - 32) x -= 0x200;   /* just left of the picture */
                if (x < lo) { lo = x; lo_n = n; }
                if (x > hi) { hi = x; hi_n = n; }
            }
            if (lo_n < 0) { s = e + 1; continue; }
            if (getenv("NGL_WIDE_DEBUG")) {
                int tiles = 0, cells = 0;
                for (int n = s; n <= e; n++) for (int r = 0; r < srows[n] && r < 32; r++, cells++) tiles += vram[n * 64 + r * 2] != 0;
                port_log("layer %d-%d y %d rows %d visible screen x %d..%d (W %d) tiles %d/%d\n", s, e, sy[s], srows[s], lo, hi + 16, W, tiles, cells);
            }
            /* the neighbour of a column in screen order: the next slot round the ring */
            #define RING(n, d) (s + (((n) - s + (d)) % len + len) % len)
            if (lo > 0 && lo <= margin + 8)                    /* a gap at the left, inside the margin */
                for (int c = 1, src = lo_n; lo - 16 * c > -16 && n_out < max; c++) {
                    NglExtraSprite *x = &out[n_out++];
                    memset(x, 0, sizeof *x);
                    x->slot = (uint16_t)src; x->flip = 1;
                    x->x = (uint16_t)((lo - 16 * c - margin) & 0x1FF);
                    int nx = RING(src, 1);
                    if (srows[nx]) src = nx;
                }
            if (hi + 16 < W && hi + 16 >= W - margin - 8)       /* and at the right */
                for (int c = 1, src = hi_n; hi + 16 * c < W && n_out < max; c++) {
                    NglExtraSprite *x = &out[n_out++];
                    memset(x, 0, sizeof *x);
                    x->slot = (uint16_t)src; x->flip = 1;
                    x->x = (uint16_t)((hi + 16 * c - margin) & 0x1FF);
                    int nx = RING(src, -1);
                    if (srows[nx]) src = nx;
                }
            #undef RING
        }
        s = e + 1;
    }
    /* the credits (fix row 29) go to the edges on every screen, while the middle of the row is empty */
    {
        bool mid_empty = true;
        for (int col = 18; col <= 21; col++) mid_empty &= fix_blank(vram, col, 29);
        if (mid_empty) ngl_fix_spread |= 1u << 29;
    }
    if (!fight) return n_out;
    /* the small "WINNER" tag (palette $79) slides up over the winner's life bar and is parked with its bottom
       16 lines still on screen, which a CRT's overscan hid: hide it while it is parked above the top */
    for (int n = 1; n < 381; n++) {
        if (vram[0x8200 + n] & 0x40 || !srows[n] || srows[n] > 3) continue;
        int top = (0x200 - sy[n]) & 0x1FF;
        if (top < 0x1C0) continue;                    /* starts above the visible lines */
        bool tag = false;
        for (int k = n; k < 381 && (k == n || (vram[0x8200 + k] & 0x40)); k++)
            for (int r = 0; r < srows[n]; r++) tag |= (vram[k * 64 + r * 2 + 1] >> 8) == 0x79 && vram[k * 64 + r * 2];
        if (!tag) continue;
        for (int k = n; k < 381 && (k == n || (vram[0x8200 + k] & 0x40)); k++) ngl_slot_hide[k] = 1;
    }
    /* text rows that go to the edges, only while the middle of the row is empty, so a centred announcement is
       never split: the messages beside the fighters (rows 9-22: "RUSH n HITS", "COUNTER", "YOU LOST.",
       "ADVANTAGE GIVEN. GOOD LUCK!", ...) */
    bool side_text[2] = { false, false };
    static int mid_busy[32];             /* frames since the row last showed text in its middle (a centred line
                                            that blinks or is redrawn can leave the middle empty for a frame:
                                            it must not jump to the edges then) */
    for (int row = 9; row <= 22; row++) {
        bool mid_empty = true;
        for (int col = 18; col <= 21; col++) mid_empty &= fix_blank(vram, col, row);
        if (!mid_empty) { mid_busy[row] = 60; continue; }
        if (mid_busy[row] > 0) { mid_busy[row]--; continue; }
        ngl_fix_spread |= 1u << row;
        if (getenv("NGL_WIDE_DEBUG")) {
            char m[41]; bool any = false;
            for (int col = 0; col < 40; col++) { m[col] = fix_blank(vram, col, row) ? '.' : '#'; any |= m[col] == '#'; }
            m[40] = 0;
            if (any) port_log("spread row %d frame %llu %s\n", row, (unsigned long long)ng->frame, m);
        }
        if (row <= 11)
            for (int col = 1; col < 39; col++) if (!fix_blank(vram, col, row)) side_text[col >= 20] = true;
    }
    /* the combo count's digits are sprites (palettes $Cx, up to 4 tiles high, beside the message): they move
       with the message on their side */
    if (side_text[0] || side_text[1])
        for (int n = 1; n < 381; n++) {
            if (vram[0x8200 + n] & 0x40 || !srows[n] || srows[n] > 4 || (vram[n * 64 + 1] >> 12) != 0xC) continue;
            int top = ((0x200 - sy[n]) & 0x1FF) - FIRST_VIS_LINE;
            if (top < 24 || top > 80) continue;
            int right = sx[n] + 8 >= SCREEN_W / 2 && sx[n] < 0x1C0;
            if (!side_text[right]) continue;
            for (int k = n; k < 381; k++) {          /* the sprite and the columns stuck to it */
                if (k > n && !(vram[0x8200 + k] & 0x40)) break;
                ngl_slot_dx[k] = (int16_t)(right ? margin : -margin);
            }
        }
    return n_out;
}

static int kof98_extend(const uint16_t *vram, int screen_w, NglExtraSprite *out, int max)
{
    static int sx[381], sy[381], srows[381], full[381];
    int x = 0, y = 0, rows = 0, zoom_x = 0, n_out = 0;
    wide_seen_reset();
    int margin = (screen_w - SCREEN_W) / 2;
    for (int n = 0; n < 381; n++) {
        uint16_t ctl = vram[0x8200 + n], zoom = vram[0x8000 + n];
        if (ctl & 0x40) x = (x + zoom_x + 1) & 0x1FF;
        else { y = ctl >> 7; x = vram[0x8400 + n] >> 7; rows = ctl & 0x3F; }
        zoom_x = (zoom >> 8) & 0x0F;
        sx[n] = x; sy[n] = y; srows[n] = rows; full[n] = zoom_x == 15;
    }
    if (getenv("NGL_SPR_DUMP")) {                 /* investigation: the sprites of the last frame, to a file */
        char dp[600]; snprintf(dp, sizeof dp, getenv("NGL_SPR_DUMP"), (unsigned long long)ng->frame);   /* may hold %llu */
        FILE *df = fopen(dp, "w");
        if (df) {
            for (int n = 1; n < 381; n++) if (srows[n])
                fprintf(df, "spr %3d x %3d y %3d rows %2d sticky %d tile %05X pal %02X zoom %04X%c", n, sx[n], sy[n], srows[n], (vram[0x8200 + n] >> 6) & 1,
                        (unsigned)(vram[n * 64] | (vram[n * 64 + 1] & 0xF0) << 12), vram[n * 64 + 1] >> 8, vram[0x8000 + n], 10);
            for (int n = 1; n < 381; n++) if (srows[n]) {
                fprintf(df, "col %3d:", n);
                for (int r = 0; r < srows[n] && r < 32; r++) fprintf(df, " %05X/%02X", (unsigned)(vram[n * 64 + r * 2] | (vram[n * 64 + r * 2 + 1] & 0xF0) << 12), vram[n * 64 + r * 2 + 1] >> 8);
                fputc(10, df);
            }
            fclose(df);
        }
    }
    /* blocks of art that touch the 320-pixel picture's left or right edge (chained columns, not a full-width
       background): mirrored into the margins when every tile belongs to a listed effect */
    static const struct { uint32_t lo, hi; uint8_t pal_lo, pal_hi; } kof98_edge[] = {
        { 0x0E400, 0x0EC00, 0x5D, 0x5E },        /* intro: the fire around Kyo */
    };
    for (int h = 1; h < 381; h++) {
        if ((vram[0x8200 + h] & 0x40) || !srows[h] || !full[h]) continue;
        int last = h;
        while (last + 1 < 381 && (vram[0x8200 + last + 1] & 0x40)) last++;
        int x0 = sx[h], x1 = sx[last] + 16;
        bool at_left = x0 == 0, at_right = x1 == SCREEN_W;
        if (!at_left && !at_right) { h = last; continue; }
        int kind = -1;
        for (size_t i = 0; i < sizeof kof98_edge / sizeof *kof98_edge && kind < 0; i++) {
            bool ok = true, any = false;
            for (int k = h; k <= last && ok; k++)
                for (int r = 0; r < srows[h] && r < 32 && ok; r++) {
                    uint32_t t = vram[k * 64 + r * 2] | (uint32_t)(vram[k * 64 + r * 2 + 1] & 0xF0) << 12;
                    uint8_t p = vram[k * 64 + r * 2 + 1] >> 8;
                    if (!t) continue;
                    any = true;
                    ok = t >= kof98_edge[i].lo && t < kof98_edge[i].hi && p >= kof98_edge[i].pal_lo && p <= kof98_edge[i].pal_hi;
                }
            if (ok && any) kind = (int)i;
        }
        if (kind >= 0) {
            int len = last - h + 1;
            for (int c = 1; at_left && 16 - 16 * c > -margin && n_out < max; c++) {
                NglExtraSprite *e = &out[n_out++];
                memset(e, 0, sizeof *e);
                int m = len < 2 ? len : 2, i = (c - 1) % (2 * m);   /* the outer 2 columns (Kyo's hair reaches the 3rd), mirrored back and forth */
                e->slot = (uint16_t)(h + (i < m ? i : 2 * m - 1 - i)); e->flip = i < m;
                e->x = (uint16_t)((-16 * c) & 0x1FF);
            }
            for (int c = 1; at_right && SCREEN_W + 16 * (c - 1) < SCREEN_W + margin && n_out < max; c++) {
                NglExtraSprite *e = &out[n_out++];
                memset(e, 0, sizeof *e);
                int m = len < 2 ? len : 2, i = (c - 1) % (2 * m);
                e->slot = (uint16_t)(last - (i < m ? i : 2 * m - 1 - i)); e->flip = i < m;
                e->x = (uint16_t)((SCREEN_W + 16 * (c - 1)) & 0x1FF);
            }
        }
        h = last;
    }
    for (int s = 0; s + 20 <= 381; s++) {
        if (sx[s] != 0 || srows[s] == 0 || !full[s]) continue;
        int k = 1;
        while (k < 20 && sx[s + k] == 16 * k && sy[s + k] == sy[s] && srows[s + k] == srows[s] && full[s + k]) k++;
        if (k < 20) continue;
        /* a layer that already reaches into the margins (a fight's stage) */
        if ((s > 0 && sx[s - 1] == 496 && srows[s - 1] && sy[s - 1] == sy[s]) ||
            (s + 20 < 381 && sx[s + 20] == 320 && srows[s + 20] && sy[s + 20] == sy[s])) continue;
        /* art may leave an edge column empty for the overscan: the picture's edge is then the next column */
        int a = 0, b = 19;
        while (a < b && !first_tile(vram, s + a, srows[s])) a++;
        while (b > a && !first_tile(vram, s + b, srows[s])) b--;
        if (a > 2 || b < 17) continue;
        int filled = 0, cells = 0;       /* how much of the row has tiles */
        for (int k = a; k <= b; k++)
            for (int r = 0; r < srows[s] && r < 32; r++, cells++)
                filled += (vram[(s + k) * 64 + r * 2] | (vram[(s + k) * 64 + r * 2 + 1] & 0xF0)) != 0;
        uint32_t t = first_tile(vram, s + a, srows[s]);
        int bg = -1;
        for (size_t i = 0; i < N_BG; i++) if (kof98_bg[i].tile == t) bg = (int)i;
        if (bg >= 0 && kof98_bg[bg].bands && !same_columns(vram, s + a, s + b, srows[s])) {
            /* a picture whose top rows use the letterbox bars' tile ($09128): known by its first other tile */
            t = 0; bg = -1;
            for (int r = 0; r < srows[s] && r < 32 && !t; r++) {
                uint32_t c0 = vram[(s + a) * 64 + r * 2] | (uint32_t)(vram[(s + a) * 64 + r * 2 + 1] & 0xF0) << 12;
                if (c0 && c0 != 0x09128) t = c0;
            }
            for (size_t i = 0; i < N_BG; i++) if (kof98_bg[i].tile == t && !kof98_bg[i].bands) bg = (int)i;
        }
        if (bg < 0 && getenv("NGL_WIDE_DEBUG")) port_log("unknown background %05X at slots %d-%d frame %llu\n", (unsigned)t, s + a, s + b, (unsigned long long)ng->frame);
        /* the win screen's slash is a stroke across a row of mostly empty columns that can start with a listed
           tile ($08EE8): no copies of it into the margins */
        if (bg >= 0 && kof98_bg[bg].tile == 0x08EE8 && 2 * filled < cells) continue;
        if (bg < 0) {
            /* a solid full-width fill no list knows, mostly one tile (the white that widens from the win screen's
               slash; not the story texts, whose tiles all differ): the renderer continues it into the margins
               along its own edges (video.c) */
            if (4 * filled < 3 * cells) continue;
            uint32_t most = 0; int most_n = 0;
            for (int k = a; k <= b && most_n * 2 < filled; k++)
                for (int r = 0; r < srows[s] && r < 32; r++) {
                    uint32_t c0 = vram[(s + k) * 64 + r * 2] | (uint32_t)(vram[(s + k) * 64 + r * 2 + 1] & 0xF0) << 12;
                    if (!c0 || c0 == most) continue;
                    int cnt = 0;
                    for (int k2 = a; k2 <= b; k2++)
                        for (int r2 = 0; r2 < srows[s] && r2 < 32; r2++)
                            cnt += (vram[(s + k2) * 64 + r2 * 2] | (uint32_t)(vram[(s + k2) * 64 + r2 * 2 + 1] & 0xF0) << 12) == c0;
                    if (cnt > most_n) { most_n = cnt; most = c0; }
                }
            if (most_n * 2 < filled) continue;
            ngl_fill_s0 = s + a; ngl_fill_s1 = s + b;
            s += 19;
            continue;
        }
        if (kof98_bg[bg].bands && !same_columns(vram, s + a, s + b, srows[s])) continue;
        wide_seen_add((WideBackground){ kof98_bg[bg].tile, s, a, b, vram[(s + a) * 64 + 1] >> 8 });
        if (getenv("NGL_WIDE_DEBUG")) port_log("background %05X at slots %d-%d\n", (unsigned)t, s + a, s + b);
        int period = kof98_bg[bg].period, colour = kof98_bg[bg].colour;
        uint16_t pal = vram[(s + a) * 64 + 1] >> 8;
        if (art_is_full(bg))                 /* the art replaces the picture's 20 columns too (drawn with its first) */
            for (int k = 0; k < 20 && n_out < max; k++) {
                if (k != a) ngl_slot_hide[s + k] = 1;
                else ngl_slot_bare[s + k] = 1;     /* it carries the art: only its copies */
                const uint8_t *px = art_column(bg, 16 * k);
                if (!px) continue;
                NglExtraSprite *e = &out[n_out++];
                memset(e, 0, sizeof *e);
                e->slot = (uint16_t)(s + a); e->x = (uint16_t)(16 * k); e->art = px; e->pal = pal;
            }
        for (int c = 1; 16 * (a - c) + 16 > -margin && n_out < max; c++) {
            NglExtraSprite *e = &out[n_out++];
            memset(e, 0, sizeof *e);
            e->colour = (uint8_t)colour;
            e->x = (uint16_t)((16 * (a - c)) & 0x1FF);
            if ((e->art = art_column(bg, 16 * (a - c)))) { e->slot = (uint16_t)(s + a); e->pal = pal; continue; }
            if (period >= c) { e->slot = (uint16_t)(s + a + period - c); e->flip = 0; }
            else             { e->slot = (uint16_t)(s + a + c - 1);      e->flip = 1; }
        }
        for (int c = 1; 16 * (b + c) < SCREEN_W + margin && n_out < max; c++) {
            NglExtraSprite *e = &out[n_out++];
            memset(e, 0, sizeof *e);
            e->colour = (uint8_t)colour;
            e->x = (uint16_t)((16 * (b + c)) & 0x1FF);
            if ((e->art = art_column(bg, 16 * (b + c)))) { e->slot = (uint16_t)(s + a); e->pal = pal; continue; }
            if (period >= c) { e->slot = (uint16_t)(s + b - period + c); e->flip = 0; }
            else             { e->slot = (uint16_t)(s + b - c + 1);      e->flip = 1; }
        }
        s += 19;
    }
    return kof98_fight(vram, sx, sy, srows, full, margin, out, n_out, max);
}

/* The arcade set kof98 (decrypted) is the same program with two blocks moved: the stages' camera setup
   (+$CE) and one pair of corner tests (+$20). Found by matching the bytes around each kof98h address; the
   original words are still checked before anything is written. */
static uint32_t kof98_addr(const char *set, uint32_t a)
{
    if (strcasecmp(set, "kof98")) return a;
    if (a >= 0x091000 && a < 0x093000) return a + 0xCE;
    if (a >= 0x025600 && a < 0x025800) return a + 0x20;
    return a;
}

/* the object sprite composer ($0060E0) culls every object (team mates standing in the background,
 * projectiles, effects) whose screen X is past 320 or whose right edge is left of 0, so in the margins they
 * vanish, or pop in and out at the old edge. The four instructions of that test at $6280
 *     cmp.w ($64B6,A5),D5 / ble $6392 / cmpi.w #$140,D5 / bgt $6392      (D5 left edge, $64B6 = -width)
 * become a call to a routine in the P-ROM's unused space that tests against the wide picture instead:
 *     move.w D5,-(A7) / addi.w #M,(A7) / move.w ($64B6,A5),-(A7) / cmpm.w (A7)+,(A7)+ / ble.s cull
 *     cmpi.w #320+M,D5 / bgt.s cull / rts
 *     cull: addq.l #4,A7 / jmp $6392.l
 * Registers are untouched; the routine leaves through the original skip when culled. */
static const uint8_t cull_orig[16] = { 0xBA, 0x6D, 0x64, 0xB6, 0x6F, 0x00, 0x01, 0x0C,
                                       0x0C, 0x45, 0x01, 0x40, 0x6E, 0x00, 0x01, 0x04 };

static void kof98_patch_cull(int margin)
{
    const uint32_t site = 0x6280;
    if (memcmp(ng->prom + site, cull_orig, sizeof cull_orig)) { port_log("widescreen: object cull test not found - objects in the margins stay hidden\n"); return; }
    uint32_t at = 0;                                       /* 32 bytes of erased ROM ($FF), from the top of the first MB */
    for (uint32_t a = 0x0FFFE0; a >= 0x0F0000 && !at; a -= 2) {
        bool free = true;
        for (int k = 0; k < 32 && free; k++) free = ng->prom[a + k] == 0xFF;
        if (free) at = a;
    }
    if (!at) { port_log("widescreen: no free P-ROM space for the object cull routine\n"); return; }
    int m = margin + 16;
    uint8_t code[30] = {
        0x3F, 0x05,                                   /* move.w D5,-(A7) */
        0x06, 0x57, (uint8_t)(m >> 8), (uint8_t)m,     /* addi.w #M,(A7) */
        0x3F, 0x2D, 0x64, 0xB6,                       /* move.w ($64B6,A5),-(A7) */
        0xBF, 0x4F,                                   /* cmpm.w (A7)+,(A7)+ */
        0x6F, 0x08,                                   /* ble.s cull */
        0x0C, 0x45, (uint8_t)((320 + m) >> 8), (uint8_t)(320 + m),   /* cmpi.w #320+M,D5 */
        0x6E, 0x02,                                   /* bgt.s cull */
        0x4E, 0x75,                                   /* rts */
        0x58, 0x8F,                                   /* cull: addq.l #4,A7 */
        0x4E, 0xF9, 0x00, 0x00, 0x63, 0x92 };         /* jmp $6392.l */
    uint8_t call[16] = { 0x4E, 0xB9, (uint8_t)(at >> 24), (uint8_t)(at >> 16), (uint8_t)(at >> 8), (uint8_t)at,
                         0x4E, 0x71, 0x4E, 0x71, 0x4E, 0x71, 0x4E, 0x71, 0x4E, 0x71 };    /* jsr; 5 nops */
    memcpy(ng->prom + at, code, sizeof code);   memcpy(ng->ram + at, code, sizeof code);
    memcpy(ng->prom + site, call, sizeof call); memcpy(ng->ram + site, call, sizeof call);
}

/* the fighters may go into the margins. The routine at $090D42 (kof98h; $090E10 in kof98) keeps a fighter
 * between the camera ($3084,A5) + 32 and + 288: cmpi.l #$200000 / bge / addi.l #$200000 (the left edge), then
 * cmpi.l #$1200000 / bls / addi.l #$1200000 (the right); the camera follows a fighter outside its + 80 ... + 240
 * ($090D90/$090DC0: move.w #$50,D1 / move.w #$A0,D2, then the test at $3720). Both ranges widen by the margin on
 * each side; with the left edge below 0 the right test must compare signed (bls becomes ble). Every word is
 * checked first. */
static void kof98_patch_edges(const char *set, int margin)
{
    const uint32_t B = strcasecmp(set, "kof98") ? 0x090D42 : 0x090E10;
    struct { uint32_t off; uint32_t orig; int bytes; uint32_t value; } fix[] = {
        { 0x0C, 0x00200000, 4, (uint32_t)(32 - margin) << 16 },   /* cmpi.l: the left edge */
        { 0x14, 0x00200000, 4, (uint32_t)(32 - margin) << 16 },   /* addi.l */
        { 0x20, 0x01200000, 4, (uint32_t)(288 + margin) << 16 },  /* cmpi.l: the right edge */
        { 0x24, 0x63, 1, 0x6F },                                   /* bls -> ble */
        { 0x28, 0x01200000, 4, (uint32_t)(288 + margin) << 16 },  /* addi.l */
        { 0x50, 0x0050, 2, (uint32_t)(80 - margin) },              /* the camera's zone, player 1 */
        { 0x54, 0x00A0, 2, (uint32_t)(160 + 2 * margin) },
        { 0x80, 0x0050, 2, (uint32_t)(80 - margin) },              /* player 2 */
        { 0x84, 0x00A0, 2, (uint32_t)(160 + 2 * margin) },
    };
    if (getenv("NGL_KOF98_EDGES")) return;      /* (keep the board's edges, for comparison) */
    for (size_t i = 0; i < sizeof fix / sizeof *fix; i++) {
        const uint8_t *p = ng->prom + B + fix[i].off;
        uint32_t v = fix[i].bytes == 4 ? (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3] : fix[i].bytes == 2 ? rd16(p) : p[0];
        if (v != fix[i].orig) { port_log("widescreen: the fighters keep the board's screen edges ($%06X)\n", B + fix[i].off); return; }
    }
    for (size_t i = 0; i < sizeof fix / sizeof *fix; i++)
        for (int k = 0; k < fix[i].bytes; k++) {
            uint8_t b = (uint8_t)(fix[i].value >> (8 * (fix[i].bytes - 1 - k)));
            ng->prom[B + fix[i].off + k] = b;
            ng->ram[B + fix[i].off + k] = b;
        }
}

static bool kof98_patch(const char *set, int width)
{
    int margin = (width - SCREEN_W) / 2;
    if (margin > MAX_MARGIN) margin = MAX_MARGIN;
    if (ng->prom_size < 0x500000) return false;
    for (size_t i = 0; i < N_WIDE; i++)
        if (rd16(ng->prom + kof98_addr(set, kof98_wide[i].addr)) != kof98_wide[i].orig) {
            port_log("widescreen: unexpected program at $%06X - this KOF98 version is not supported yet\n", kof98_addr(set, kof98_wide[i].addr));
            return false;
        }
    for (size_t i = 0; i < N_WIDE; i++) {
        int m = kof98_wide[i].round ? (margin + 15) & ~15 : margin;
        uint16_t v = (uint16_t)(kof98_wide[i].orig + (m + kof98_wide[i].slack) * kof98_wide[i].per_px);
        uint32_t ad = kof98_addr(set, kof98_wide[i].addr);
        wr16(ng->prom + ad, v);
        wr16(ng->ram + ad, v);     /* the 68000's view of the first MB */
    }
    kof98_patch_cull(margin);
    kof98_patch_edges(set, margin);
    return true;
}

/* ---------- KOF98 HD win portraits (hd.c) ---------------------------------------------------------------------
 * The win screen's background is the "WINNER" stone ($08DD0 first, in the first slots); the winner's portrait
 * is the largest block there of 6+ adjacent sprite columns, 12+ tiles high, apart from that background. The
 * first tile drawn (column by column) tells the character; the HD image is assets/kof98/hd/portrait_<char>.png. */
static const struct { uint32_t tile; int chr; } kof98_portraits[] = {
#include "kof98_portraits.inc"
};

static void kof98_frame(const uint16_t *v, int screen_w)
{
    bool win = false;
    for (int n = 1; n < 8 && !win; n++) win = v[n * 64] == 0x8DD0 && !(v[n * 64 + 1] & 0xF0);
    if (!win) return;
    static int cx[381], cy[381], crow[381];
    int x = 0, y = 0, rows = 0;
    for (int n = 1; n < 381; n++) {
        uint16_t s3 = v[0x8200 + n];
        if (s3 & 0x40) x = (x + 16) & 0x1FF;
        else { x = v[0x8400 + n] >> 7; y = s3 >> 7; rows = s3 & 0x3F; }
        cx[n] = x; cy[n] = y; crow[n] = rows;
    }
    int best = 0, b0 = 0, b1 = 0;
    for (int n = 1; n < 381; n++) {
        if (crow[n] < 12) continue;
        int e = n;
        while (e + 1 < 381 && crow[e + 1] == crow[n] && cy[e + 1] == cy[n] && cx[e + 1] == ((cx[e] + 16) & 0x1FF)) e++;
        if (e - n + 1 >= 6 && !(cx[n] == 0 && e - n + 1 >= 20) && (e - n + 1) * crow[n] > best) { best = (e - n + 1) * crow[n]; b0 = n; b1 = e; }
        n = e;
    }
    if (!best) return;
    uint32_t sig = 0;
    for (int k = b0; k <= b1 && !sig; k++)
        for (int r = 0; r < crow[k] && r < 32 && !sig; r++) sig = v[k * 64 + r * 2] | (uint32_t)(v[k * 64 + r * 2 + 1] & 0xF0) << 12;
    int chr = -1;
    for (size_t i = 0; i < sizeof kof98_portraits / sizeof *kof98_portraits; i++) if (kof98_portraits[i].tile == sig) chr = kof98_portraits[i].chr;
    if (chr < 0) return;
    static signed char exists[64];          /* 0 unknown, 1 yes, -1 no (checked once per character) */
    char path[1100];
    const char *dir = getenv("KOF98_ASSETS");
    if (dir) snprintf(path, sizeof path, "%s/hd/portrait_%02X.png", dir, chr);
    else snprintf(path, sizeof path, "%s/assets/kof98/hd/portrait_%02X.png", plat_exe_dir(), chr);
    if (chr < 64 && !exists[chr]) { FILE *f = fopen(path, "rb"); exists[chr] = f ? 1 : -1; if (f) fclose(f); }
    if (chr < 64 && exists[chr] < 0) return;
    int margin = (screen_w - SCREEN_W) / 2;
    ngl_hd.active = true;
    ngl_hd.slot0 = b0; ngl_hd.slot1 = b1;
    /* behind the portrait: everything after the background (the stone: its first slot and the columns chained
       to it) - the team mates, which the original portrait covered */
    int bg = 1;
    while (bg < 8 && !(v[bg * 64] == 0x8DD0 && !(v[bg * 64 + 1] & 0xF0))) bg++;
    while (bg + 1 < b0 && ((v[0x8200 + bg + 1] & 0x40) ||                /* chained, or the next column of the run */
           (crow[bg + 1] == crow[bg] && cy[bg + 1] == cy[bg] && cx[bg + 1] == ((cx[bg] + 16) & 0x1FF)))) bg++;
    ngl_hd.cover0 = bg + 1 < b0 ? bg + 1 : 0;
    ngl_hd.x = ((cx[b0] + margin) & 0x1FF) >= 0x1C0 ? ((cx[b0] + margin) & 0x1FF) - 0x200 : ((cx[b0] + margin) & 0x1FF);
    ngl_hd.y = ((0x200 - cy[b0]) & 0x1FF) - FIRST_VIS_LINE;
    ngl_hd.w = (b1 - b0 + 1) * 16; ngl_hd.h = crow[b0] * 16;
    snprintf(ngl_hd.path, sizeof ngl_hd.path, "%s", path);
}

static bool kof98_match(const char *set) { return !strncasecmp(set, "kof98", 5); }

const WideModule wide_kof98 = {
    .name = "kof98",
    .match = kof98_match,
    .patch = kof98_patch,
    .extend = kof98_extend,
    .frame = kof98_frame,
    .shadow_palette = 0xFE,          /* the fighters' shadows */
};
