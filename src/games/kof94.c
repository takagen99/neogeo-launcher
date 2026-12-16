/* the KOF94 module (src/widescreen.c has the registry). Work in progress (docs/KOF94-NOTES.md).
 *
 * Stage layers (all stages are 768 pixels wide). The layer routine at $001C7E draws a layer object (A4) as
 * columns from a ring of 32 sprite slots: +$60 is the number of columns (22 for most stage layers, set by
 * "move.b #n,($60,A4)" in each layer's setup), +$6C the ring slot of the first column (from the scroll +$78:
 * $0021AA at the start, $1908/$1956 during a fight), and the column X follows from that slot. Tiles are streamed
 * one column at a time as the camera moves ($18B0 on the right: ring index +20; $18C6 on the left: index -2).
 * For a wider picture (L = the margin in columns, at most 4):
 *   - layers get 2L more columns (where that lands in 23-31, a count no layer has, so the routines below can
 *     tell a widened layer from the others),
 *   - their first column moves L columns left (+$6C at $21AA, $1948, $198C),
 *   - the streaming loads the columns L further out on both sides,
 *   - one window column is re-streamed every frame ($1C7E), for the columns the stage-start fill and the
 *     vertical streaming leave out,
 *   - the camera's limits (and the parallax layers') move inwards by the margin on both sides,
 *   - menu pictures (layers without a map, e.g. the team select) are drawn as on the board, unwidened.
 * The routines live in unused, zero-filled P-ROM near the end of the first MB. On with the Widescreen setting;
 * still to do (step by step, docs/KOF94-NOTES.md): the other screens, the text rows. NGL_KOF94_SHIFT=L, NGL_KOF94_COLS=N,
 * NGL_KOF94_CAMLEFT=hex and NGL_KOF94_NOREFRESH are for investigation. */
#include "widescreen.h"
#include "platform.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static int g_add, g_shift;   /* the columns added to a widened layer, and its first column's shift (kof94_patch) */
static bool kof94_match(const char *set) { return !strcasecmp(set, "kof94"); }

static void put(uint32_t a, const uint8_t *b, size_t n)
{
    memcpy(ng->prom + a, b, n);
    if (a + n <= 0x100000) memcpy(ng->ram + a, b, n);     /* the 68000's view of the first MB */
}

static const uint8_t start_orig[28] = { 0x08, 0x2C, 0x00, 0x02, 0x00, 0x6E, 0x66, 0x12, 0x30, 0x2C, 0x00, 0x78, 0xE8, 0x48,
                                        0x02, 0x40, 0x00, 0x1F, 0xD0, 0x6C, 0x00, 0x6A, 0x39, 0x40, 0x00, 0x6C, 0x4E, 0x75 };
static const uint8_t draw_orig[8] = { 0x3E, 0x2C, 0x00, 0x6C, 0x9E, 0x6C, 0x00, 0x6A };
static const uint8_t camera_orig[6] = { 0x2B, 0x41, 0x50, 0x10, 0x4E, 0x75 };   /* $35BD2: move.l D1,($5010,A5) / rts */
static const uint8_t tail_orig[14] = { 0x02, 0x42, 0x00, 0x1F, 0xD4, 0x6C, 0x00, 0x6A, 0x39, 0x42, 0x00, 0x6C, 0x4E, 0x75 };

static bool kof94_patch(const char *set, int width)
{
    (void)set;
    int margin = (width - SCREEN_W) / 2;
    int L = (margin + 15) / 16;
    if (getenv("NGL_KOF94_SHIFT")) L = atoi(getenv("NGL_KOF94_SHIFT"));
    if (L > 4) L = 4;   /* 22 + 2L stays below 32 (the widest 480 picture keeps 16 black pixels each side) */
    int cols = 22 + 2 * L;
    if (getenv("NGL_KOF94_COLS")) cols = atoi(getenv("NGL_KOF94_COLS"));
    if (L < 0 || L > 7 || cols < 22 || cols > 32) return false;
    if (memcmp(ng->prom + 0x21AA, start_orig, sizeof start_orig) || memcmp(ng->prom + 0x1948, tail_orig, sizeof tail_orig)
        || memcmp(ng->prom + 0x198C, tail_orig, sizeof tail_orig) || memcmp(ng->prom + 0x1C7E, draw_orig, sizeof draw_orig)
        || memcmp(ng->prom + 0x35BD2, camera_orig, sizeof camera_orig)) {
        port_log("kof94: unexpected program at the layer routine - not patched\n");
        return false;
    }
    static const uint8_t sr_orig[12] = { 0x70, 0x14, 0x61, 0x00, 0x00, 0x54, 0x20, 0x3C, 0x00, 0x00, 0x01, 0x40 };
    static const uint8_t sl_orig[16] = { 0x70, 0x00, 0x30, 0x3C, 0xFF, 0xFE, 0x61, 0x00, 0x00, 0x3A, 0x70, 0x00, 0x30, 0x3C, 0xFF, 0xE0 };
    if (memcmp(ng->prom + 0x18B0, sr_orig, sizeof sr_orig) || memcmp(ng->prom + 0x18C6, sl_orig, sizeof sl_orig)) {
        port_log("kof94: unexpected program at the column streaming - not patched\n");
        return false;
    }
    /* four routines in unused (zero) space near the end of the first MB */
    const uint32_t t1 = 0x0FF800, t2 = 0x0FF840, t3 = 0x0FF880, t4 = 0x0FF900, t5 = 0x0FF980, t6 = 0x0FFA00;
    for (uint32_t a = t1; a < t6 + 0x40; a++) if (ng->prom[a]) { port_log("kof94: no free space for the layer routines\n"); return false; }

    /* layers of n columns (n <= 22) get n + 2L when that falls in 23-31, a range no layer has originally
     * (they have 11-22 or 32): the routines below recognise a widened layer by it (+$60), and by being unzoomed
     * (+$68 = $FF), and leave every other layer as it was */
    const int add = cols - 22;
    g_add = add; g_shift = L;
    int n = 0;
    for (uint32_t a = 0; a + 6 <= 0x100000 && a + 6 <= ng->prom_size; a += 2) {
        const uint8_t *q = ng->prom + a;
        if (q[0] == 0x19 && q[1] == 0x7C && q[2] == 0 && q[4] == 0 && q[5] == 0x60 && q[3] <= 22 && q[3] + add >= 23 && q[3] + add <= 31) {
            uint8_t c = (uint8_t)(q[3] + add); put(a + 3, &c, 1); n++; }
    }
#define IS_WIDE(skip) 0x0C, 0x2C, 0x00, 0xFF, 0x00, 0x68, 0x66, (uint8_t)((skip) + 16), \
                      0x0C, 0x2C, 0x00, 23, 0x00, 0x60, 0x65, (uint8_t)((skip) + 8), 0x0C, 0x2C, 0x00, 31, 0x00, 0x60, 0x62, (uint8_t)(skip)
    /* (IS_WIDE(k): cmpi.b #$FF,($68,A4) / bne.s / cmpi.b #23,($60,A4) / bcs.s / cmpi.b #31,($60,A4) / bhi.s, all
     * skipping the next k bytes) */

    /* $21AA: +$6C = +$6A + (((scroll >> 4) - L) & 31) */
    uint8_t r1[] = {
        0x08, 0x2C, 0x00, 0x02, 0x00, 0x6E,        /* btst #2,($6E,A4) */
        0x66, 0x2C,                                /* bne.s done */
        0x30, 0x2C, 0x00, 0x78,                    /* move.w ($78,A4),D0 */
        0xE8, 0x48,                                /* lsr.w #4,D0 */
        IS_WIDE(2),
        (uint8_t)(0x51 | (L & 7) << 1), 0x40,      /* subq.w #L,D0 (L 1-7; 0 = nop below) */
        0x02, 0x40, 0x00, 0x1F,                    /* andi.w #$1F,D0 */
        0xD0, 0x6C, 0x00, 0x6A,                    /* add.w ($6A,A4),D0 */
        0x39, 0x40, 0x00, 0x6C,                    /* move.w D0,($6C,A4) */
        0x4E, 0x75 };                              /* done: rts */
    if (L == 0) { r1[38] = 0x4E; r1[39] = 0x71; }  /* nop */
    /* $1948 and $198C, the end of $1908 and $1956 (streaming), which keep +$6C during a fight: the same */
    uint8_t r2[] = {
        IS_WIDE(2),
        (uint8_t)(0x51 | (L & 7) << 1), 0x42,      /* subq.w #L,D2 */
        0x02, 0x42, 0x00, 0x1F,                    /* andi.w #$1F,D2 */
        0xD4, 0x6C, 0x00, 0x6A,                    /* add.w ($6A,A4),D2 */
        0x39, 0x42, 0x00, 0x6C,                    /* move.w D2,($6C,A4) */
        0x4E, 0x75 };                              /* rts */
    if (L == 0) { r2[24] = 0x4E; r2[25] = 0x71; }
    /* column streaming: $18B0 loads the column entering on the right (ring index +20 via $1908, map X +320 via
     * $199A, then the loader $1B4E), $18C6 the one on the left (index -2, X -32); L columns further out */
    const uint16_t rx = (uint16_t)(0x140 + 16 * L), li = (uint16_t)(0xFFFE - L), lx = (uint16_t)(0xFFE0 - 16 * L);
    uint8_t r3[] = {
        0x70, 0x14,                                /* moveq #$14,D0 */
        IS_WIDE(2),
        0x70, (uint8_t)(0x14 + L),                 /* moveq #$14+L,D0 */
        0x4E, 0xB9, 0x00, 0x00, 0x19, 0x08,        /* jsr $1908 */
        0x20, 0x3C, 0x00, 0x00, 0x01, 0x40,        /* move.l #$140,D0 */
        IS_WIDE(6),
        0x20, 0x3C, 0x00, 0x00, (uint8_t)(rx >> 8), (uint8_t)rx,
        0x4E, 0xB9, 0x00, 0x00, 0x19, 0x9A,        /* jsr $199A */
        0x4E, 0xF9, 0x00, 0x00, 0x1B, 0x4E };      /* jmp $1B4E */
    uint8_t r4[] = {
        0x70, 0x00, 0x30, 0x3C, 0xFF, 0xFE,        /* moveq #0,D0 / move.w #-2,D0 */
        IS_WIDE(4),
        0x30, 0x3C, (uint8_t)(li >> 8), (uint8_t)li,
        0x4E, 0xB9, 0x00, 0x00, 0x19, 0x08,        /* jsr $1908 */
        0x70, 0x00, 0x30, 0x3C, 0xFF, 0xE0,        /* moveq #0,D0 / move.w #-$20,D0 */
        IS_WIDE(4),
        0x30, 0x3C, (uint8_t)(lx >> 8), (uint8_t)lx,
        0x4E, 0xB9, 0x00, 0x00, 0x19, 0x9A,        /* jsr $199A */
        0x4E, 0xF9, 0x00, 0x00, 0x1B, 0x4E };      /* jmp $1B4E */
    /* $1C7E, where the layer drawing reads +$6C: first re-stream one column of the window per frame (the
     * counter is the layer object's unused last byte, +$FF), so columns the stage-start fill ($244C, 32 columns
     * of map chunks) or the vertical streaming (24 columns) did not cover are right within half a second.
     * A layer's first 4 frames get 8 columns each (all 32): a scene that scrolls by quickly (the intro's "THE",
     * a stencil over a light layer) otherwise showed its L-1 unfilled columns as bright bars for ~10 frames.
     * The counter then runs 32-255 and back to 32, so the burst does not come back in a fight. */
    uint8_t r5[] = {
        IS_WIDE(78),
        0x48, 0xE7, 0xFF, 0xFE,                    /* movem.l D0-D7/A0-A6,-(A7) */
        /* loop: */
        0x70, 0x00,                                /* moveq #0,D0 */
        0x10, 0x2C, 0x00, 0xFF,                    /* move.b ($FF,A4),D0 */
        0x52, 0x2C, 0x00, 0xFF,                    /* addq.b #1,($FF,A4) */
        0x66, 0x06,                                /* bne.s +6 */
        0x19, 0x7C, 0x00, 0x20, 0x00, 0xFF,        /* move.b #32,($FF,A4): wrapped, stay past the burst */
        0x02, 0x40, 0x00, 0x1F,                    /* andi.w #$1F,D0 */
        (uint8_t)(0x51 | ((2 + L) & 7) << 1), 0x40, /* subq.w #2+L,D0: ring index -2-L .. 29-L */
        0x3A, 0x00,                                /* move.w D0,D5 */
        0x4E, 0xB9, 0x00, 0x00, 0x19, 0x08,        /* jsr $1908 */
        0x70, 0x00,                                /* moveq #0,D0 */
        0x30, 0x05,                                /* move.w D5,D0 */
        0xE9, 0x48,                                /* lsl.w #4,D0 */
        0x4E, 0xB9, 0x00, 0x00, 0x19, 0x9A,        /* jsr $199A */
        0x4E, 0xB9, 0x00, 0x00, 0x1B, 0x4E,        /* jsr $1B4E */
        0x28, 0x6F, 0x00, 0x30,                    /* movea.l (48,A7),A4: the layer object, as saved */
        0x10, 0x2C, 0x00, 0xFF,                    /* move.b ($FF,A4),D0 */
        0x0C, 0x00, 0x00, 0x20,                    /* cmpi.b #32,D0 */
        0x62, 0x06,                                /* bhi.s done: past the first 32 frames */
        0x02, 0x00, 0x00, 0x07,                    /* andi.b #7,D0 */
        0x66, 0xBA,                                /* bne.s loop (-70): 8 columns per frame */
        /* done: */
        0x4C, 0xDF, 0x7F, 0xFF,                    /* movem.l (A7)+,D0-D7/A0-A6 */
        0x3E, 0x2C, 0x00, 0x6C, 0x9E, 0x6C, 0x00, 0x6A,  /* the replaced move.w ($6C,A4),D7 / sub.w ($6A,A4),D7 */
        0x4E, 0x75 };                              /* rts */
#undef IS_WIDE
    _Static_assert(sizeof r1 <= 0x40 && sizeof r2 <= 0x40 && sizeof r3 <= 0x80 && sizeof r4 <= 0x80 && sizeof r5 <= 0x80, "routine sizes");
    put(t1, r1, sizeof r1);
    put(t2, r2, sizeof r2);
    put(t3, r3, sizeof r3);
    put(t4, r4, sizeof r4);
    put(t5, r5, sizeof r5);
    if (!getenv("NGL_KOF94_NOREFRESH")) {
        uint8_t h[8] = { 0x4E, 0xB9, (uint8_t)(t5 >> 24), (uint8_t)(t5 >> 16), (uint8_t)(t5 >> 8), (uint8_t)t5, 0x4E, 0x71 };
        put(0x1C7E, h, sizeof h);                  /* jsr t5 / nop */
    }
    uint8_t j[6] = { 0x4E, 0xF9 };
    uint32_t at[5] = { 0x21AA, 0x1948, 0x198C, 0x18B0, 0x18C6 }, to[5] = { t1, t2, t2, t3, t4 };
    for (int i = 0; i < 5; i++) {
        j[2] = (uint8_t)(to[i] >> 24); j[3] = (uint8_t)(to[i] >> 16); j[4] = (uint8_t)(to[i] >> 8); j[5] = (uint8_t)to[i];
        put(at[i], j, sizeof j);
    }
    /* the camera's limits, set for every stage by $35B3A: the camera ($5008 left, $4FFC right) and the two
     * parallax layers ($500C/$5000, $5010/$5004), longs with the pixels in the high word. The stages' ends lie
     * 8 pixels inside the original picture: every limit moves margin + 8 pixels inwards, in each layer's own
     * pixels (the layers' limits follow from the camera's at a slower or faster rate, so the routine's end, its
     * last store and rts, becomes a jmp to the adjustment) */
    int cl = margin + 8, cr = margin + 8;
    if (getenv("NGL_KOF94_CAMLEFT")) cl = atoi(getenv("NGL_KOF94_CAMLEFT"));
    if (getenv("NGL_KOF94_CAMRIGHT")) cr = atoi(getenv("NGL_KOF94_CAMRIGHT"));
    uint8_t r6[56] = { 0x2B, 0x41, 0x50, 0x10 };               /* move.l D1,($5010,A5) */
    static const uint16_t lim_at[6] = { 0x5008, 0x500C, 0x5010, 0x4FFC, 0x5000, 0x5004 };
    for (int i = 0; i < 6; i++) {
        uint8_t *q = r6 + 4 + 8 * i;
        q[0] = i < 3 ? 0x06 : 0x04; q[1] = 0xAD;                 /* addi.l / subi.l #imm,(d16,A5) */
        int v = i < 3 ? cl : cr;
        q[2] = (uint8_t)(v >> 8); q[3] = (uint8_t)v; q[4] = 0; q[5] = 0;
        q[6] = (uint8_t)(lim_at[i] >> 8); q[7] = (uint8_t)lim_at[i];
    }
    r6[52] = 0x4E; r6[53] = 0x75;                             /* rts */
    put(t6, r6, 54);
    uint8_t jc[6] = { 0x4E, 0xF9, (uint8_t)(t6 >> 24), (uint8_t)(t6 >> 16), (uint8_t)(t6 >> 8), (uint8_t)t6 };
    put(0x35BD2, jc, sizeof jc);

    /* the fighters may go into the margins. $28B8 and $2916 keep a fighter between the camera + 43 and + 277 (the
     * board's picture less a border): bsr $28AA with D1 = 43, D2 = 234, then the place at the camera + 43 or
     * + 277; the camera follows ($36720, $36916: twice each, a fighter outside the camera + 80 ... + 240 moves it).
     * Both ranges widen by the margin on each side, so the fighters stop as far from the wide picture's edges as
     * they did from the board's. Each instruction is checked before it is changed. */
    {
        const int m = margin;
        struct { uint32_t at; uint16_t op, orig; int value; } fix[] = {
            { 0x28C8, 0x323C, 0x002B, 43 - m },  { 0x28CC, 0x343C, 0x00EA, 234 + 2 * m },
            { 0x28EE, 0x0640, 0x002B, 43 - m },  { 0x2904, 0x0640, 0x0115, 277 + m },
            { 0x2926, 0x323C, 0x002B, 43 - m },  { 0x292A, 0x343C, 0x00EA, 234 + 2 * m },
            { 0x2948, 0x0640, 0x002B, 43 - m },  { 0x2958, 0x0640, 0x0115, 277 + m },
            { 0x36740, 0x323C, 0x0050, 80 - m }, { 0x36744, 0x343C, 0x00A0, 160 + 2 * m },
            { 0x36776, 0x323C, 0x0050, 80 - m }, { 0x3677A, 0x343C, 0x00A0, 160 + 2 * m },
            { 0x36932, 0x323C, 0x0050, 80 - m }, { 0x36936, 0x343C, 0x00A0, 160 + 2 * m },
            { 0x36968, 0x323C, 0x0050, 80 - m }, { 0x3696C, 0x343C, 0x00A0, 160 + 2 * m },
        };
        bool ok = !getenv("NGL_KOF94_EDGES");     /* (NGL_KOF94_EDGES=1: keep the board's edges, for comparison) */
        for (size_t i = 0; i < sizeof fix / sizeof *fix && ok; i++)
            ok = rd16(ng->prom + fix[i].at) == fix[i].op && rd16(ng->prom + fix[i].at + 2) == fix[i].orig;
        if (ok)
            for (size_t i = 0; i < sizeof fix / sizeof *fix; i++) {
                uint8_t v[2] = { (uint8_t)((uint16_t)fix[i].value >> 8), (uint8_t)fix[i].value };
                put(fix[i].at + 2, v, 2);
            }
        else port_log("kof94: the fighters keep the board's screen edges\n");
    }
    port_log("kof94: %d stage layers widened by %d columns, shifted %d columns left (work in progress)\n", n, add, L);
    return n > 0;
}

/* Far planes. On a stage's ends the layers behind must keep to their own art, as everything else does (the idea
 * behind cps2recomp's far planes, fight/wide_ends.h: a plane slower than the camera has art for the board's camera
 * range only). KOF94 moves its far layer with the parallax position $1050 (A5 = $108000), whose limits our
 * routine at $35B3A already moves in by the margin; but when the camera stops at a limit the stage drives that
 * layer to targets of its own, $5018 (left) and $5014 (right), set by each stage's code, which knew nothing of
 * the margin: the layer then jumped back out to the old ends and the margins showed past its art. Those two are
 * moved in by the same margin + 8 here, in C, whenever a stage has just set them. */
static uint32_t rd32w(uint32_t a) { const uint8_t *p = ng->ram + a; return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static void wr32w(uint32_t a, uint32_t v) { uint8_t *p = ng->ram + a; p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

static void kof94_far_planes(int margin)
{
    /* a moved target carries a marker in its fraction (low word 1: 1/65536 of a pixel), so it is in the game's own
       RAM and not in a variable here: run-ahead, rewind and online play load states, which then cannot leave a
       target moved twice or not at all. The stages write whole pixels (low word 0). */
    static const uint32_t at[2] = { 0x108000 + 0x5018, 0x108000 + 0x5014 };
    const int m = margin + 8;
    for (int i = 0; i < 2; i++) {
        uint32_t v = rd32w(at[i]);
        if (!v || (v & 0xFFFF) == 1) continue;  /* none, or moved already */
        v = ((i == 0 ? v + ((uint32_t)m << 16) : v - ((uint32_t)m << 16)) & 0xFFFF0000u) | 1;
        wr32w(at[i], v);
        if (getenv("NGL_WIDE_DEBUG")) port_log("kof94: far layer %s target %d\n", i ? "right" : "left", (int)(v >> 16));
    }
}

/* A menu's picture (the team select's background: one picture of 320 columns, its halves, watermark and logo
 * all of its own tiles; nothing in it repeats) is continued into the margins as KOF98's menus are: with its own
 * sprite columns, mirrored at each edge: its outermost column, back and forth (the next ones already hold the
 * flags panel's border, which would show in the margin), so
 * the blue half goes on to the left and the red half to the right. Only a picture with art in all of its 20
 * columns (the background, not a panel, the globe or a fighter), only outside fights (a stage can have a
 * layer without a map too). A painted margin (an art template, as KOF98's stones) can replace this later. */
/* two sprite columns with the same tiles and palettes */
static bool same_column(const uint16_t *vram, int a, int b, int rows)
{
    if (rows > 32) rows = 32;
    for (int r = 0; r < rows; r++)
        if (vram[a * 64 + r * 2] != vram[b * 64 + r * 2] || vram[a * 64 + r * 2 + 1] != vram[b * 64 + r * 2 + 1]) return false;
    return true;
}

static int menu_extend(const uint16_t *vram, int base, int first, int cols, const int *sx, const int *srows, int margin,
                       bool only_bands, NglExtraSprite *out, int n_out, int max)
{
    if (margin <= 0) return n_out;
    int at[20];                                         /* the slot drawn at each of the picture's 20 columns */
    for (int k = 0; k < 20; k++) at[k] = -1;
    for (int i = 0; i < cols && i < 32; i++) {
        int n = base + ((first - base + i) & 31);
        if (n < 1 || n >= 381 || !srows[n]) continue;
        int x = sx[n] >= 448 ? sx[n] - 512 : sx[n];
        if (x >= 0 && x < SCREEN_W && (x & 15) == 0) at[x >> 4] = n;
    }
    /* only the background: a picture with art in every one of the 20 columns (not a panel, the globe, a fighter) */
    for (int k = 0; k < 20; k++) {
        if (at[k] < 0) return n_out;
        int rows = srows[at[k]] > 32 ? 32 : srows[at[k]], filled = 0;
        for (int r = 0; r < rows; r++) filled += vram[at[k] * 64 + r * 2] != 0;
        if (only_bands ? filled == 0 : filled * 2 < rows) return n_out;   /* (a band can be a few rows: the Game
                                                                             Over screen's top bar, 3 of 16) */
    }
    /* during a fight only a band: all 20 columns alike (the continue screen's black bars over the stage) */
    if (only_bands)
        for (int k = 1; k < 20; k++)
            for (int r = 0; r < srows[at[0]] && r < 32; r++)
                if (vram[at[k] * 64 + r * 2] != vram[at[0] * 64 + r * 2] || vram[at[k] * 64 + r * 2 + 1] != vram[at[0] * 64 + r * 2 + 1])
                    return n_out;
    /* a picture (not a band) has its text - the taglines, the watermark, the team labels - spanning to its very
       edges: mirrored back and forth the letters break up into fragments ("re-futur-re-futur...") in the margins,
       so the picture's margin takes the edge column's own dominant colour per row instead (in a text row that is
       the background behind the letters): the blue half goes on to the left and the red half to the right */
    const bool flat = !only_bands;
    for (int c = 1; 16 - 16 * c > -margin && n_out < max; c++) {          /* the left margin */
        int n = at[0];                                  /* its edge column, mirrored back and forth */
        int i = (c - 1) % 2;
        NglExtraSprite *e = &out[n_out++];
        memset(e, 0, sizeof *e);
        e->slot = (uint16_t)n; e->flip = i == 0; e->x = (uint16_t)((-16 * c) & 0x1FF); e->colour = flat ? 0xFF : 0;
    }
    for (int c = 1; SCREEN_W + 16 * (c - 1) < SCREEN_W + margin && n_out < max; c++) {   /* the right margin */
        int n = at[19];
        int i = (c - 1) % 2;
        NglExtraSprite *e = &out[n_out++];
        memset(e, 0, sizeof *e);
        e->slot = (uint16_t)n; e->flip = i == 0; e->x = (uint16_t)((SCREEN_W + 16 * (c - 1)) & 0x1FF); e->colour = flat ? 0xFF : 0;
    }
    return n_out;
}

/* the player's painted How to Play margins, loaded once (NULL: none, the background is mirrored instead) */
extern uint32_t *ngl_png_load(const char *path, int *w, int *h);
static uint32_t *htp_art;
static int htp_w;
static bool howtoplay_art(void)
{
    static int tried;
    if (!tried) {
        tried = 1;
        char path[1100];
        int w = 0, h = 0;
        snprintf(path, sizeof path, "%s/assets/kof94/bg_howtoplay.png", plat_exe_dir());
        uint32_t *img = ngl_png_load(path, &w, &h);
        if (img && w >= 80 + SCREEN_W && h >= SCREEN_H) { htp_art = img; htp_w = w; port_log("kof94: margin art %s\n", path); }
        else free(img);
    }
    return htp_art != NULL;
}

/* one tile (or none) all the way down: a map's filler past its art */
static bool filler_column(const uint16_t *vram, int n, int rows)
{
    for (int r = 1; r < rows && r < 32; r++)
        if (vram[n * 64 + r * 2] != vram[n * 64] || vram[n * 64 + r * 2 + 1] != vram[n * 64 + 1]) return false;
    return true;
}

/* A map-less layer, widened like every layer, draws g_add columns past its own count (from its first, +$6C, in its
 * ring of 32). Where its art goes on there (an intro's picture: Daimon's arm) they stay; where it does not, they
 * show the ring wrapped round to the start of its art (the globe again) or nothing but one filler tile: those are
 * hidden, column by column (also over a stage: the Game Over scene's filler was a black strip in the red flash) */
static void hide_extra_columns(const uint16_t *vram, int base, int first, int cols, const int *srows)
{
    if (g_add <= 0 || cols < 23 || cols > 31) return;
    int own = cols - g_add;
    for (int i = own; i < cols; i++) {
        int n = base + ((first - base + i) & 31), m = base + ((first - base + i - own) & 31);
        if (n < 1 || n >= 381 || !srows[n]) continue;
        if (filler_column(vram, n, srows[n]) || same_column(vram, n, m, srows[n])) ngl_slot_hide[n] = 1;
    }
}

/* Stage ends. A layer slower than the camera (Korea's and Italy's far layers: camera / 2) moves in by only part
 * of the margin when the camera's limit does, so at the stage's end the wide picture reaches past its art: the
 * map's filler tile (Korea: $00004, dark) filled the outer columns of the left margin. Filler columns in the
 * margins next to art take that art instead, mirrored at the seam (column by column outwards, as the menus' edges
 * are continued), drawn at the layer's own priority; columns inside the board's picture are left as the game
 * drew them. */
static int stage_ends(const uint16_t *vram, const int *sx, const int *srows, int margin, NglExtraSprite *out, int n_out,
                      int max)
{
    for (int k = 0; k < 0x30; k++) {
        const uint8_t *o = ng->ram + 0x108000 + k * 0x100 + 0x7C;
        if (o[0x68] != 0xFF || o[0x60] < 23 || o[0x60] > 31) continue;   /* a widened, unzoomed layer */
        if (!(o[0x74] | o[0x75] | o[0x76] | o[0x77])) continue;          /* with a map: a stage layer */
        if (!(o[0] | o[1] | o[2] | o[3])) continue;
        int base = o[0x6A] << 8 | o[0x6B], first = o[0x6C] << 8 | o[0x6D], cols = o[0x60];
        if (base < 1 || base + 32 > 381) continue;
        int slot[32], x[32];
        bool fill[32];
        for (int i = 0; i < cols; i++) {                /* the columns left to right, from the first (+$6C) */
            int n = base + ((first - base + i) & 31);
            slot[i] = n;
            x[i] = sx[n] >= 448 ? sx[n] - 512 : sx[n];
            fill[i] = srows[n] && filler_column(vram, n, srows[n]);
        }
        for (int side = 0; side < 2; side++) {
            int a = -1;                                 /* the outermost column with art on this side */
            for (int j = 0; j < cols && a < 0; j++) {
                int i = side ? cols - 1 - j : j;
                if (srows[slot[i]] && !fill[i]) a = i;
            }
            if (a < 0) continue;
            for (int d = 1; n_out < max; d++) {        /* outwards from the art: d columns past it */
                int i = side ? a + d : a - d, src = side ? a - (d - 1) : a + (d - 1);
                if (i < 0 || i >= cols || !fill[i]) break;
                if (side ? x[i] + 16 <= SCREEN_W || x[i] >= SCREEN_W + margin : x[i] >= 0 || x[i] + 16 <= -margin) continue;
                if (src < 0 || src >= cols || fill[src] || !srows[slot[src]]) src = a;
                ngl_slot_hide[slot[i]] = 1;
                NglExtraSprite *e = &out[n_out++];
                memset(e, 0, sizeof *e);
                e->slot = (uint16_t)slot[src]; e->flip = 1; e->x = (uint16_t)(x[i] & 0x1FF);
            }
        }
    }
    return n_out;
}

static int kof94_extend(const uint16_t *vram, int screen_w, NglExtraSprite *out, int max)
{
    const int margin = (screen_w - SCREEN_W) / 2;
    int n_out = 0;
    static int sx[381], sy[381], srows[381];
    int x = 0, y = 0, rows = 0, zx = 15;
    for (int n = 1; n < 381; n++) {
        uint16_t ctl = vram[0x8200 + n], zoom = vram[0x8000 + n];
        if (ctl & 0x40) x = (x + zx + 1) & 0x1FF;
        else { y = ctl >> 7; x = vram[0x8400 + n] >> 7; rows = ctl & 0x3F; }
        zx = (zoom >> 8) & 0x0F;
        sx[n] = x; sy[n] = y; srows[n] = rows;
    }
    /* a fight: a widened stage layer is being drawn. Its object (work RAM, $100 apart, at $xx7C: $10907C...)
       has +$68 = $FF and +$60 = 23-31, and the drawing routine's column refresh (t5) counts +$FF every frame */
    if (getenv("NGL_SPR_DUMP")) {                 /* investigation: the sprites of the last frame, to a file */
        char dp[600]; snprintf(dp, sizeof dp, getenv("NGL_SPR_DUMP"), (unsigned long long)ng->frame);
        FILE *df = fopen(dp, "w");
        if (df) {
            for (int n = 1; n < 381; n++) if (srows[n]) {
                fprintf(df, "spr %3d x %3d y %3d rows %2d:", n, sx[n], sy[n], srows[n]);
                for (int r = 0; r < srows[n] && r < 32; r++)
                    fprintf(df, " %05X", (unsigned)(vram[n * 64 + r * 2] | (vram[n * 64 + r * 2 + 1] & 0xF0) << 12));
                fputc(10, df);
            }
            fclose(df);
        }
    }
    if (getenv("NGL_KOF94_LAYERS")) {           /* investigation: the stage layer objects, every frame */
        for (int k = 0; k < 0x30; k++) {
            const uint8_t *o = ng->ram + 0x108000 + k * 0x100 + 0x7C;
            if (!o[0x60] || o[0x60] > 32) continue;
            uint32_t map = (uint32_t)o[0x74] << 24 | o[0x75] << 16 | o[0x76] << 8 | o[0x77];
            port_log("layer %06X cols %2d zoom %02X slot %3d first %3d scroll %5d y %5d x18 %5d map %06X w %d h? %d routine %06X frame %llu\n", 0x108000 + k * 0x100 + 0x7C,
                     o[0x60], o[0x68], (o[0x6A] << 8 | o[0x6B]), (o[0x6C] << 8 | o[0x6D]), (int16_t)(o[0x78] << 8 | o[0x79]),
                     (int16_t)(o[0x7C] << 8 | o[0x7D]), (int16_t)(o[0x18] << 8 | o[0x19]), map,
                     map < 0x100000 ? ng->ram[map] : -1, map < 0x100000 ? ng->ram[map + 1] : -1,
                     (unsigned)((uint32_t)o[0] << 24 | o[1] << 16 | o[2] << 8 | o[3]), (unsigned long long)ng->frame);
        }
    }
    /* A menu's picture (the team select's) is a layer without a map (+$74 = 0): loaded once, never scrolled, and
       usually painted for the board's 320 columns only. Widened, its extra columns showed its own art again (the
       globe and logo repeated): those are hidden, the others kept; the margins get the picture's own
       continuation (menu_extend). Stage layers (with a map) are left alone. */
    /* a fight (or How to Play, which plays on a stage): a widened stage layer - one with a map - is in use; from
       the first frame of a round, so that a stage's own layers without a map are never taken for a menu's */
    bool fight = false;
    for (int k = 0; k < 0x30 && !fight; k++) {
        const uint8_t *o = ng->ram + 0x108000 + k * 0x100 + 0x7C;
        fight = o[0x68] == 0xFF && o[0x60] >= 23 && o[0x60] <= 31 && (o[0x74] | o[0x75] | o[0x76] | o[0x77]) &&
                (o[0] | o[1] | o[2] | o[3]);
    }
    /* How to Play (its background's layer object runs $03B948 on that screen only, from the attract or after
       the level select): the player's painted margins replace every menu layer's columns outside the picture */
    bool htp = false;
    for (int k = 0; k < 0x30 && !htp; k++) htp = rd32w(0x108000 + k * 0x100 + 0x7C) == 0x03B948;
    htp = htp && howtoplay_art();
    if (htp) { ngl_margin_art = htp_art; ngl_margin_art_w = htp_w; ngl_margin_art_x0 = 80; }
    if (fight) n_out = stage_ends(vram, sx, srows, margin, out, n_out, max);
    for (int k = 0; k < 0x30; k++) {
        uint8_t *o = ng->ram + 0x108000 + k * 0x100 + 0x7C;
        if (o[0x68] != 0xFF || !o[0x60] || o[0x60] > 32) continue;
        if (o[0x74] | o[0x75] | o[0x76] | o[0x77]) continue;          /* a map: a stage layer */
        if (!(o[0] | o[1] | o[2] | o[3])) continue;                    /* no routine: not in use */
        int base = o[0x6A] << 8 | o[0x6B];
        if (base < 1 || base + 32 > 381) continue;
        /* How to Play's background (its layer object runs $03B948 on that screen only): the player's painted
           margins (assets/kof94/bg_howtoplay.png, 480 x 224, the board's picture at X 80), drawn by the
           renderer in full colour under the sprites; the layer's own columns outside the picture are hidden */
        if (htp) {
            for (int i = 0; i < 32; i++) {
                int n = base + i, x = sx[n] >= 448 ? sx[n] - 512 : sx[n];
                if (srows[n] && (x <= -16 || x >= SCREEN_W)) ngl_slot_hide[n] = 1;
            }
            continue;
        }
        if (fight) {
            /* over the stage: a band only (the continue screen's black bars), the layer otherwise left as it is;
               the Game Over scene (its layer object runs $045A14), a full picture over the stage's, is continued
               as a menu's picture is (the margins otherwise kept the red backdrop of the flash before it) */
            hide_extra_columns(vram, base, o[0x6C] << 8 | o[0x6D], o[0x60], srows);
            bool scene = rd32w(0x108000 + k * 0x100 + 0x7C) == 0x045A14;
            n_out = menu_extend(vram, base, o[0x6C] << 8 | o[0x6D], o[0x60], sx, srows, margin, !scene, out, n_out, max);
            continue;
        }
        int first = o[0x6C] << 8 | o[0x6D];
        int cols = o[0x60];
        hide_extra_columns(vram, base, first, cols, srows);
        /* the team select's logo ("The King of Fighters '94") is left out, as asked: it shares this layer with the
           globe's land; its tiles ($03E40-$03E66 and the outline drawn with them) are those in its palettes */
        {
            uint8_t logo_pal[4]; int npal = 0;
            bool land = false, own = false;            /* (own: the ring holds the logo's or land's tiles) */
            for (int i = 0; i < 32 && !own; i++) {          /* the layer's first column can be the picture's blank
                edge: logo or land tiles anywhere in the ring mark it as the team select's */
                int n = base + i;
                if (n < 1 || n >= 381) continue;
                for (int r = 0; r < srows[n] && r < 32; r++) {
                    uint32_t t = vram[n * 64 + r * 2] | (uint32_t)(vram[n * 64 + r * 2 + 1] & 0xF0) << 12;
                    own = (t >= 0x04200 && t < 0x04245) || (t >= 0x03E40 && t < 0x03E67);
                    if (own) break;
                }
            }
            for (int i = 0; i < 32 && own; i++)
                for (int r = 0; r < srows[base + i] && r < 32; r++) {
                    int n = base + i;
                    uint32_t t = vram[n * 64 + r * 2] | (uint32_t)(vram[n * 64 + r * 2 + 1] & 0xF0) << 12;
                    uint8_t pl = (uint8_t)(vram[n * 64 + r * 2 + 1] >> 8);
                    land |= t >= 0x04200 && t < 0x04245;
                    if (t >= 0x03E40 && t < 0x03E67) {
                        bool seen = false;
                        for (int q = 0; q < npal; q++) seen |= logo_pal[q] == pl;
                        if (!seen && npal < 4) logo_pal[npal++] = pl;
                    }
                }
            if (getenv("NGL_KOF94_NOMASK") == NULL && own && npal && land)                  /* the logo's own tiles and those in its palettes (its outline);
                                                         the globe's rim ($41C6-$41FC, not land) stays: hiding
                                                         everything but the land left the rim out, with the space
                                                         behind it showing through as a black notch */
                for (int i = 0; i < 32; i++)
                    for (int r = 0; r < srows[base + i] && r < 32; r++) {
                        int n = base + i;
                        uint32_t t = vram[n * 64 + r * 2] | (uint32_t)(vram[n * 64 + r * 2 + 1] & 0xF0) << 12;
                        uint8_t pl = (uint8_t)(vram[n * 64 + r * 2 + 1] >> 8);
                        if (!t) continue;
                        bool hide = (t >= 0x03E40 && t < 0x03E67)
                                   || ((t >= 0x041C6 && t <= 0x041FC) && (pl & 0x0F) != 4);
                        for (int q = 0; q < npal; q++) hide |= logo_pal[q] == pl;
                        if (hide) ngl_slot_rowmask[n] |= 1u << r;
                    }
        }
        n_out = menu_extend(vram, base, first, cols, sx, srows, margin, false, out, n_out, max);
    }
    if (getenv("NGL_HIDE_SLOTS")) {            /* investigation: NGL_HIDE_SLOTS=a-b hides those sprite slots */
        int h0 = 0, h1 = -1;
        sscanf(getenv("NGL_HIDE_SLOTS"), "%d-%d", &h0, &h1);
        for (int n = h0; n <= h1 && n < 381; n++) if (n > 0) ngl_slot_hide[n] = 1;
    }
    return n_out;
}

static void kof94_logic(int screen_w) { kof94_far_planes((screen_w - SCREEN_W) / 2); }

const WideModule wide_kof94 = {
    .name = "kof94",
    .match = kof94_match,
    .patch = kof94_patch,
    .extend = kof94_extend,
    .frame = NULL,
    .shadow_palette = -1,
    /* fights in widescreen on the original clock lose 6-8 % of their frames to slowdown (52 and 64 of 800 frames
       from two fights' states; 10 in 4:3). 125 % still left 2-7 lag frames, 150 % none */
    .wide_cpu_speed = 150,
    .logic = kof94_logic,
};
