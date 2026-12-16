/* LSPC model: line-based renderer for sprites (incl. zoom, sticky chains, auto animation) and the FIX layer,
 * plus VRAM port and raster timer. VRAM layout:
 *   $0000-$6FFF SCB1  tile numbers/attributes (64 words per sprite)
 *   $7000-$74FF FIX map (40 columns x 32 rows, column-wise)
 *   $8000       SCB2  zoom ($8000+n: bits 11-8 horizontal, 7-0 vertical)
 *   $8200       SCB3  Y/sticky/height
 *   $8400       SCB4  X */
#include "ngcd.h"
void ngl_irq_mark(int lvl, int pos);
#include <string.h>
#include <math.h>
#include <stdlib.h>
static int watch_vram = -1;
/* diagnostics: NGL_LSPCLOG=prefix:F[:N] records frame F (and the next N-1) for the LSPC simulation (tools/lspc_sim): prefix.vram
   (VRAM at the start of the frame), prefix.lo (zoom table), prefix.wr (LSPC register writes with line and
   pixel) and prefix.spr (the sprites drawn per line) */
static FILE *lspclog_wr, *lspclog_spr, *lspclog_pix;
static long lspclog_frame = -1, lspclog_frames = 1;
static char lspclog_prefix[512];
static int lspclog_vpos(void) { return ng->vpos + 264 * (int)((long)ng->frame - lspclog_frame); }
static int vram_log(uint16_t a, int pos);
static void vram_retime(int idx, int pos);

#define MAX_SPRITES      381
#define MAX_PER_LINE     96

/* byte k of a tile row -> bit plane spr_plane[k]; can be overridden via NGL_SPR_PLANES (diagnostics) */
static int spr_plane[4] = { 1, 0, 3, 2 };  /* NGCD: words byte-swapped compared to the cartridge format */

static uint32_t color_lut[0x10000];
static uint8_t  hzoom_mask[16][16];  /* [zoom][source pixel] = visible? */

/* order in which pixels are added when zooming horizontally. */
static const uint8_t hzoom_order[16] = { 8, 4, 12, 2, 14, 6, 10, 0, 9, 3, 15, 7, 13, 1, 11, 5 };

uint32_t video_color(uint16_t c)
{
    return color_lut[c];
}

static void build_color_lut(void)
{
    for (int c = 0; c < 0x10000; c++) {
        int r = ((c >> 8) & 0xF) << 1 | ((c >> 14) & 1);
        int g = ((c >> 4) & 0xF) << 1 | ((c >> 13) & 1);
        int b = ((c >> 0) & 0xF) << 1 | ((c >> 12) & 1);
        int dark = (c >> 15) & 1;
        /* 5 bits + dark bit -> 6-bit intensity -> 8 bits */
        r = (r << 1 | !dark); g = (g << 1 | !dark); b = (b << 1 | !dark);
        r = r * 255 / 63; g = g * 255 / 63; b = b * 255 / 63;
        color_lut[c] = 0xFF000000u | (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
    }
}

static void build_hzoom(void)
{
    memset(hzoom_mask, 0, sizeof hzoom_mask);
    for (int z = 0; z < 16; z++)
        for (int k = 0; k <= z; k++)
            hzoom_mask[z][hzoom_order[k]] = 1;
}

/* fallback if 000-lo.lo is missing: uniform line selection. */
static void build_zoomy_fallback(void)
{
    for (int z = 0; z < 256; z++)
        for (int l = 0; l < 256; l++) {
            int src = (l <= z) ? (l * 256) / (z + 1) : 255;
            ng->zoomy[z << 8 | l] = (uint8_t)src; /* high nibble = tile, low = line */
        }
}

void video_init(const char *lo_rom_path)
{
    build_color_lut();
    build_hzoom();
    if (getenv("NGL_WATCH_VRAM")) watch_vram = (int)strtol(getenv("NGL_WATCH_VRAM"), NULL, 16);
    if (getenv("NGL_DEFLICKER")) ngl_deflicker = atoi(getenv("NGL_DEFLICKER"));   /* diagnostics, 0 = off */
    const char *pl = getenv("NGL_SPR_PLANES");
    if (ng->sys == SYS_AES) {          /* C-ROM pairs byte-interleaved: planes 0,2,1,3 (Geolith geo_lspc.c) */
        static const int cart_planes[4] = { 0, 2, 1, 3 };
        memcpy(spr_plane, cart_planes, sizeof spr_plane);
    }
    if (pl && strlen(pl) == 4) for (int k = 0; k < 4; k++) spr_plane[k] = pl[k] - '0';
    extern bool cart_have_lo;
    bool ok = ng->sys == SYS_AES && cart_have_lo;   /* cartridge: table already from the set */
    if (!ok && lo_rom_path) {
        FILE *f = fopen(lo_rom_path, "rb");
        if (f) {
            ok = fread(ng->zoomy, 1, 0x10000, f) == 0x10000;
            fclose(f);
        }
    }
    if (!ok) {
        port_log("note: 000-lo.lo not found, using a generated zoom table\n");
        build_zoomy_fallback();
    }
}

/* ---------- LSPC-Register --------------------------------------------- */
uint16_t video_lspc_read(uint32_t a)
{
    switch (a & 0xE) {
    case 0x0: case 0x2: return ng->vram[ng->vram_addr];
    case 0x4: return ng->vram_mod;
    case 0x6: case 0xE: {
        /* line counter: $F8-$FF vertical sync, $100-$10F top border, $110-$1EF picture, $1F0-$1FF bottom
           border (VBlank starts at $1F0); vpos 0 is $100, the first picture line (vpos 16) $110 */
        unsigned line = ng->vpos < 0x100 ? (unsigned)ng->vpos + 0x100 : (unsigned)ng->vpos - 8;
        return (uint16_t)(line << 7 | (ng->anim_counter & 7));
    }
    }
    return 0xFFFF;
}

void video_lspc_write(uint32_t a, uint16_t v)
{
    /* a long write (move.l) reaches the LSPC as two words; both come with the end of the instruction, but the
       68000 puts the first word on the bus 4 cycles before the second: correct its timing once the second
       arrives (only VRAM data and the timer load depend on the write time) */
    static int last_reg = -1, last_pos, last_wlog = -1, last_line = -1;
    int pos = ngl_line_pos(), reg = (int)(a & 0xE);
    if (reg == last_reg + 2 && pos == last_pos && ng->vpos == last_line) {
        if (last_reg == 0x2 && last_wlog >= 0) vram_retime(last_wlog, pos - 4);
        if (last_reg == 0xA && (ng->lspc_mode & 0x20)) ng->timer_count -= 2;
    }
    last_reg = reg; last_pos = pos; last_wlog = -1; last_line = ng->vpos;
    if (lspclog_wr) fprintf(lspclog_wr, "%d %d %x %04x\n", lspclog_vpos(), pos / 2, (unsigned)reg, v);
    switch (reg) {
    case 0x0: ng->vram_addr = v; break;
    case 0x2:
        if (ng->vram_addr == watch_vram)
            port_log("VRAM[%04x]=%04x PC=%06x frame %llu line %d\n", ng->vram_addr, v, cpu_debug_pc(), (unsigned long long)ng->frame, ng->vpos);
        last_wlog = vram_log(ng->vram_addr, pos);
        ng->vram[ng->vram_addr] = v;
        ng->vram_addr = (uint16_t)((ng->vram_addr & 0x8000) | ((ng->vram_addr + ng->vram_mod) & 0x7FFF));
        break;
    case 0x4: ng->vram_mod = v; break;
    case 0x6:
        /* enable & carry clocks the interrupt latch: enabling while the carry stays high is a rising edge */
        if (!(ng->lspc_mode & 0x10) && (v & 0x10) && ng->timer_carry) {
            if (!(ng->irq_pending & (1 << IRQ_TIMER))) {
                video_log_irq(pos / 2);
                ngl_irq_mark(IRQ_TIMER, pos);
            }
            ng->irq_pending |= 1 << IRQ_TIMER;
            cpu_update_irq();
        }
        ng->lspc_mode = v;
        break;
    case 0x8: ng->timer_reload = (ng->timer_reload & 0xFFFF) | (uint32_t)v << 16; break;
    case 0xA:
        ng->timer_reload = (ng->timer_reload & 0xFFFF0000u) | v;
        if (ng->lspc_mode & 0x20) {     /* loaded 2 pixels after the write, see run_line_68k */
            ng->timer_count = pos / 2 + 2 + (int64_t)ng->timer_reload + 1;
            NG_TIMER_LOADED();
            ngl_seg_request_break();
        }
        break;
    case 0xC: /* IRQ acknowledge: bit 1 = raster timer, bit 2 = VBlank */
        if (v & 2) ng->irq_pending &= ~(1 << IRQ_TIMER);
        if (v & 4) ng->irq_pending &= ~(1 << IRQ_VBLANK);
        cpu_update_irq();
        break;
    }
}

/* Diagnostics (art extraction): NGL_SLOTDUMP=F prints the sprite chains of frame F (slot, X, Y, height,
   palette of the first tile, chain length); NGL_HIDE_SLOTS=a-b,c-d leaves those slots out; NGL_NO_FIX=1 leaves the
   FIX layer out */
static uint8_t diag_hide[512];
static int extra_at[MAX_SPRITES + 1];   /* (tentative: defined with the widescreen state below) */
static int diag_nofix = -1;
static void diag_init(void)
{
    if (diag_nofix >= 0) return;
    diag_nofix = getenv("NGL_NO_FIX") != NULL;
    const char *h = getenv("NGL_HIDE_SLOTS");
    while (h && *h) {
        char *e; long a = strtol(h, &e, 10), b = a;
        if (*e == '-') b = strtol(e + 1, &e, 10);
        for (long i = a; i <= b && i < 512; i++) if (i >= 0) diag_hide[i] = 1;
        h = *e == ',' ? e + 1 : NULL;
    }
}
static void diag_slotdump(void)
{
    static long at = -2;
    if (at == -2) { const char *e = getenv("NGL_SLOTDUMP"); at = e ? atol(e) : -1; }
    if (at < 0 || (long)ng->frame != at) return;
    for (int n = 1; n < MAX_SPRITES; n++) {
        uint16_t scb3 = ng->vram[0x8200 + n];
        if (scb3 & 0x40) continue;
        int len = 1; while (n + len < MAX_SPRITES && (ng->vram[0x8200 + n + len] & 0x40)) len++;
        int rows = scb3 & 0x3F;
        if (!rows) continue;
        port_log("slot %3d-%3d x %3d y %3d rows %2d pal %02x tile %05x hide %d dx %d rowmask %08x bare %d extra %d\n",
                 n, n + len - 1, ng->vram[0x8400 + n] >> 7, (0x200 - (scb3 >> 7)) & 0x1FF, rows,
                 ng->vram[n * 64 + 1] >> 8, (unsigned)(ng->vram[n * 64] | (uint32_t)(ng->vram[n * 64 + 1] & 0xF0) << 12),
                 ngl_slot_hide[n], ngl_slot_dx[n], (unsigned)ngl_slot_rowmask[n], ngl_slot_bare[n],
                 extra_at[n + 1] - extra_at[n]);
    }
}

void video_end_frame(void)
{
    diag_slotdump();
    if (!(ng->lspc_mode & 0x08)) {
        if (ng->anim_timer == 0) {
            ng->anim_counter++;
            ng->anim_timer = (uint8_t)(ng->lspc_mode >> 8);
        } else {
            ng->anim_timer--;
        }
    }
}

/* ---------- pixel decoding -------------------------------------------- */
static inline int spr_pixel(const uint8_t *tile, int x, int y)
{
    int blk = (x < 8 ? 2 : 0) + (y >= 8 ? 1 : 0);
    const uint8_t *p = tile + blk * 32 + (y & 7) * 4;
    int s = x & 7;
    return ((p[0] >> s) & 1) << spr_plane[0] | ((p[1] >> s) & 1) << spr_plane[1] |
           ((p[2] >> s) & 1) << spr_plane[2] | ((p[3] >> s) & 1) << spr_plane[3];
}

static inline int fix_pixel(const uint8_t *tile, int x, int y)
{
    static const uint8_t col_off[4] = { 0x10, 0x18, 0x00, 0x08 };
    uint8_t v = tile[col_off[x >> 1] + y];
    return (x & 1) ? v >> 4 : v & 15;
}

/* ---------- widescreen (after neogeorecomp's video.c, MIT) ------------------------------------- */
int ngl_screen_w = SCREEN_W;
int (*ngl_extend)(const uint16_t *vram, int screen_w, NglExtraSprite *out, int max);
int16_t  ngl_slot_dx[384];
/* flicker to transparency. Games show some objects every other frame so a CRT blends them (shadows,
   some projectiles). Per pixel, the palette on top in the last frames is kept: a pixel that goes A-B-A is a
   flickering object and is shown as the mix of the two frames; pixels of the shadow palette darken instead. */
int      ngl_deflicker = 1;
int      ngl_deflicker_game = 1;
int      ngl_shadow_palette = -1;        /* set by a game module (KOF98: $FE), -1 none */
int      ngl_shadow_strength = 50;       /* percent of black under a shadow */
static uint16_t own_h1[MAX_SCREEN_W * SCREEN_H], own_h2[MAX_SCREEN_W * SCREEN_H];
static uint8_t  idx_h1[MAX_SCREEN_W * SCREEN_H];   /* the colour's index in its palette a frame ago */
static uint8_t  idx_h2[MAX_SCREEN_W * SCREEN_H];   /* ... and two frames ago */
static uint32_t raw_h1[MAX_SCREEN_W * SCREEN_H];
static int hist_w;

static inline uint32_t mix50(uint32_t a, uint32_t b)
{
    return 0xFF000000u | (((a & 0xFEFEFE) >> 1) + ((b & 0xFEFEFE) >> 1));
}
static inline uint32_t darken(uint32_t c, int pct)
{
    uint32_t r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;
    r = r * (100 - pct) / 100; g = g * (100 - pct) / 100; b = b * (100 - pct) / 100;
    return 0xFF000000u | r << 16 | g << 8 | b;
}
uint8_t  ngl_slot_hide[384];
uint8_t  ngl_slot_bare[384];
uint32_t ngl_hide_tile_lo, ngl_hide_tile_hi;
uint32_t ngl_slot_rowmask[384];
uint32_t ngl_fix_spread;
int      ngl_fill_s0 = 0, ngl_fill_s1 = -1;
const uint32_t *ngl_margin_art;
int      ngl_margin_art_w, ngl_margin_art_x0;
static int fill_l[SCREEN_H], fill_r[SCREEN_H];   /* per line: the fill's first and last pixel in the 320 columns */

/* copies of sprite columns asked for this frame, grouped by the sprite they copy */
#define MAX_EXTRA 256
static NglExtraSprite extra[MAX_EXTRA];
static int extra_at[MAX_SPRITES + 1];

static void collect_extra(void)
{
    NglExtraSprite got[MAX_EXTRA];
    ngl_hd.active = false;
    ngl_hd.bx0 = 0x7FFF; ngl_hd.bx1 = -1; ngl_hd.by0 = 0x7FFF;
    if (ngl_frame_hook) ngl_frame_hook(ng->vram, ngl_screen_w);
    memset(ngl_slot_dx, 0, sizeof ngl_slot_dx);
    memset(ngl_slot_hide, 0, sizeof ngl_slot_hide);
    memset(ngl_slot_bare, 0, sizeof ngl_slot_bare);
    ngl_hide_tile_lo = ngl_hide_tile_hi = 0;
    memset(ngl_slot_rowmask, 0, sizeof ngl_slot_rowmask);
    ngl_fix_spread = 0;
    ngl_fill_s0 = 0; ngl_fill_s1 = -1;
    ngl_margin_art = NULL;
    int n = ngl_extend && ngl_screen_w > SCREEN_W ? ngl_extend(ng->vram, ngl_screen_w, got, MAX_EXTRA) : 0;
    if (n > MAX_EXTRA) n = MAX_EXTRA;
    int count[MAX_SPRITES + 1] = { 0 };
    for (int i = 0; i < n; i++) if (got[i].slot < MAX_SPRITES) count[got[i].slot + 1]++;
    extra_at[0] = 0;
    for (int k = 1; k <= MAX_SPRITES; k++) extra_at[k] = extra_at[k - 1] + count[k];
    int fill[MAX_SPRITES];
    memcpy(fill, extra_at, sizeof fill);
    for (int i = 0; i < n; i++) if (got[i].slot < MAX_SPRITES) extra[fill[got[i].slot]++] = got[i];
}

/* ---------- line renderer -----------------------------------------------
 * The LSPC works on a sprite line in three steps (measured in a Verilator simulation of the MiSTer core's
 * LSPC2, transcribed from the chip by Furrtek; tools/lspc_sim):
 *   line D-2: parse - SCB3 (Y, size, sticky bit) of sprites 1, 2, ... in turn, from about pixel 1 of the line
 *             (lines start where the line counter steps), 0.8 pixels per sprite, 1.6 for a sprite that goes
 *             into the list of active sprites (up to 96);
 *   line D-1: render - list entry k reads SCB2/SCB3/SCB4 at pixel 4k and its SCB1 tile at pixel 4k+6, and
 *             draws into the line buffer (palette indexes);
 *   line D:   output - the line buffer through the palette, with the FIX layer.
 * The VRAM is read as it is at those moments: writes of the current line are logged with their pixel, and
 * vram_at() undoes the ones that come later. All three steps run at the end of a line, so a write in line L
 * reaches the parse of line L+2 or L+3 and the render of line L+1 or L+2, depending on its pixel.
 *
 * Widescreen: the line buffer is indexed by picture column (sprite X + margin, wrapping at 512: the left
 * margin shows the X values just below 512). The parse takes more sprites per line when the picture is wider
 * (hidden slots and HD picture slots don't count); collect_extra() runs before the parse of the first visible
 * line, so the game module's slot settings hold for the whole frame. */
#define LIST_MAX (MAX_PER_LINE * MAX_SCREEN_W / SCREEN_W)
static uint16_t sprbuf[2][512];          /* palette index | $8000, 0 = empty; 512 wide because of overflow */
static uint16_t sprslot[2][512];         /* the sprite slot of each pixel (HD pictures) */
static uint16_t act_list[4][LIST_MAX + 1];   /* active sprites per line (by vpos & 3), 0-terminated */

#define WLOG_MAX 1024
static struct { uint16_t addr, old; int px; } wlog[WLOG_MAX];
static int nwlog;
static uint32_t wstamp[0x8800], wline = 1;   /* written in the current line if wstamp == wline */

void video_log_irq(int px) { if (lspclog_wr) fprintf(lspclog_wr, "# irq %d %d\n", lspclog_vpos(), px); }

/* palette writes of the current line: the palette is read while the line is shown, pixel x of the picture at
   pixel 14 + x of the line (CHBL in the simulation: picture from pixel counter $10E to $0CD) */
#define PLOG_MAX 1024
static struct { uint16_t idx, old; uint8_t bank; int px; } plog[PLOG_MAX];
static int nplog;
static uint32_t pstamp[2][0x1000];

void video_pal_log(int bank, int idx)
{
    if (nplog >= PLOG_MAX) return;
    plog[nplog].idx = (uint16_t)idx; plog[nplog].bank = (uint8_t)bank; plog[nplog].old = ng->pal[bank][idx];
    plog[nplog].px = ngl_line_pos() / 2;
    nplog++;
    pstamp[bank][idx] = wline;
}

static inline uint16_t pal_at(int bank, int idx, int px)
{
    uint16_t v = ng->pal[bank][idx];
    if (pstamp[bank][idx] != wline) return v;
    for (int i = nplog - 1; i >= 0; i--)
        if (plog[i].idx == idx && plog[i].bank == bank && plog[i].px > px) v = plog[i].old;
    return v;
}

void video_line_begin(void)
{
    {   /* palette writes running over the end of the previous line belong to this line (stamped below) */
        int keep = 0;
        for (int i = 0; i < nplog; i++) if (plog[i].px >= 384) { plog[keep] = plog[i]; plog[keep].px -= 384; keep++; }
        nplog = keep;
    }
    /* writes that land after the end of the previous line (the last instruction ran over it) belong to
       this line */
    int keep = 0; wline++;
    for (int i = 0; i < nwlog; i++)
        if (wlog[i].px >= 384) { wlog[keep] = wlog[i]; wlog[keep].px -= 384; wstamp[wlog[keep].addr] = wline; keep++; }
    nwlog = keep;
    for (int i = 0; i < nplog; i++) pstamp[plog[i].bank][plog[i].idx] = wline;
    if (lspclog_frame < 0 && !lspclog_prefix[0]) {
        const char *e = getenv("NGL_LSPCLOG"); const char *c = e ? strrchr(e, ':') : NULL;
        const char *c2 = c; if (c) { while (c2 > e && c2[-1] != ':') c2--; }
        if (c && c2 > e && c2 - 1 > e && strchr(e, ':') != c) {   /* prefix:F:N */
            snprintf(lspclog_prefix, sizeof lspclog_prefix, "%.*s", (int)(c2 - 1 - e), e);
            lspclog_frame = atol(c2); lspclog_frames = atol(c + 1); if (lspclog_frames < 1) lspclog_frames = 1;
        } else if (c) { snprintf(lspclog_prefix, sizeof lspclog_prefix, "%.*s", (int)(c - e), e); lspclog_frame = atol(c + 1); }
        else lspclog_prefix[0] = 1;
    }
    if (ng->vpos == 0 && lspclog_frame >= 0 && (long)ng->frame == lspclog_frame && !lspclog_wr) {
        char p[600]; FILE *f;
        snprintf(p, sizeof p, "%s.vram", lspclog_prefix);
        if ((f = fopen(p, "wb"))) { fwrite(ng->vram, 2, 0x8800, f); fclose(f); }
        snprintf(p, sizeof p, "%s.lo", lspclog_prefix);
        if ((f = fopen(p, "wb"))) { fwrite(ng->zoomy, 1, 0x10000, f); fclose(f); }
        snprintf(p, sizeof p, "%s.wr", lspclog_prefix); lspclog_wr = fopen(p, "w");
        snprintf(p, sizeof p, "%s.spr", lspclog_prefix); lspclog_spr = fopen(p, "w");
        snprintf(p, sizeof p, "%s.pix", lspclog_prefix); lspclog_pix = fopen(p, "wb");
        {   /* graphics for the simulation: sprite tiles with their plane order, FIX tiles (unbanked part) */
            bool cart = ng->sys == SYS_AES && ng->crom;
            snprintf(p, sizeof p, "%s.gfx", lspclog_prefix);
            if ((f = fopen(p, "wb"))) {
                uint32_t n = cart ? ng->crom_size : (uint32_t)sizeof ng->spr;
                fwrite(spr_plane, sizeof spr_plane, 1, f); fwrite(&n, 4, 1, f);
                fwrite(cart ? ng->crom : ng->spr, 1, n, f); fclose(f);
            }
            snprintf(p, sizeof p, "%s.fix", lspclog_prefix);
            const uint8_t *bf = hle_board_fix();
            if ((f = fopen(p, "wb"))) {
                uint32_t n = bf ? 0x20000 : (ng->sys == SYS_AES && ng->fix_size > 0x20000 ? ng->fix_size : 0x20000);
                fwrite(bf ? bf : ng->fix, 1, n, f); fclose(f);
            }
        }
        if (lspclog_wr) fprintf(lspclog_wr, "regs %04x %04x %04x %04x %08x %02x\n", ng->vram_addr, ng->vram_mod, ng->lspc_mode, ng->anim_counter, ng->timer_reload, ng->anim_timer);
    }
    if (ng->vpos == 0 && lspclog_wr && (long)ng->frame == lspclog_frame + lspclog_frames) {
        fclose(lspclog_wr); lspclog_wr = NULL;
        if (lspclog_spr) fclose(lspclog_spr);
        lspclog_spr = NULL;
        if (lspclog_pix) fclose(lspclog_pix);
        lspclog_pix = NULL;
        lspclog_frame = -2;
    }
}

/* the LSPC carries a CPU write out in its next CPU slot: fast VRAM (SCB2-4) at pixels 1 mod 4, slow VRAM
   (SCB1, FIX) at pixels 0 mod 4 and at least one pixel later (measured in the simulation) */
static int vram_land(uint16_t a, int pos)
{
    int px = pos / 2;
    return a >= 0x8000 ? px + ((1 - px) & 3) : px + 1 + ((-(px + 1)) & 3);
}

static void vram_retime(int idx, int pos) { wlog[idx].px = vram_land(wlog[idx].addr, pos); }

static int vram_log(uint16_t a, int pos)
{
    if (a >= 0x8800 || nwlog >= WLOG_MAX) return -1;
    wlog[nwlog].addr = a; wlog[nwlog].old = ng->vram[a]; wlog[nwlog].px = vram_land(a, pos);
    wstamp[a] = wline;
    return nwlog++;
}

/* VRAM word as it was at pixel px of the current line */
static inline uint16_t vram_at(uint16_t a, int px)
{
    if (wstamp[a] != wline) return ng->vram[a];
    uint16_t v = ng->vram[a];
    for (int i = nwlog - 1; i >= 0; i--)
        if (wlog[i].addr == a && wlog[i].px > px) v = wlog[i].old;
    return v;
}

/* parse for line vpos (runs at the end of line vpos-2) */
static void parse_line(int vpos)
{
    uint16_t *list = act_list[vpos & 3];
    int nact = 0, y = 0, rows = 0, t5 = 5;          /* t5: time in 1/5 pixel */
    /* more sprites per line when wider (more background columns); a slot a widescreen module hid and the
       HD picture's slots stay in the list (sticky chains need them) but don't count */
    int counted = 0, max_per_line = MAX_PER_LINE * ngl_screen_w / SCREEN_W;
    if (max_per_line > LIST_MAX) max_per_line = LIST_MAX;
    for (int n = 1; n < MAX_SPRITES && counted < max_per_line && nact < LIST_MAX; n++) {
        uint16_t scb3 = vram_at((uint16_t)(0x8200 + n), t5 / 5);
        if (!(scb3 & 0x40)) { y = 0x200 - (scb3 >> 7); rows = scb3 & 0x3F; }
        bool on = false;
        if (rows) {
            int sline = (vpos - y) & 0x1FF;
            on = rows > 0x20 || sline < rows * 16;
        }
        if (on) {
            list[nact++] = (uint16_t)n;
            bool portrait = ngl_hd.active && n >= ngl_hd.slot0 && n <= ngl_hd.slot1;
            if (!ngl_slot_hide[n] && !portrait) counted++;
        }
        t5 += on ? 8 : 4;
    }
    list[nact] = 0;
}

/* render the list of line vpos into the line buffer (runs at the end of line vpos-1) */
static void render_sprites(int vpos)
{
    const int W = ngl_screen_w, margin = (W - SCREEN_W) / 2;
    uint16_t *line = sprbuf[vpos & 1], *lslot = sprslot[vpos & 1];
    memset(line, 0, sizeof sprbuf[0]);
    const uint16_t *list = act_list[vpos & 3];

    if (!ng->spr_disable) {
        const uint16_t *vram = ng->vram;
        int y = 0, rows = 0, zoom_y = 0xFF, x = 0, zoom_x = 0xF;
        uint8_t anim = ng->anim_counter;
        uint32_t crom_tiles = ng->crom_size / 128, crom_mask = 1;
        while (crom_mask < crom_tiles) crom_mask <<= 1;
        crom_mask--;
        bool anim_off = ng->lspc_mode & 0x08;
        (void)vram;
        /* HD picture: sprites behind it go to tline, the original picture's shape to pline; once its
           slots are done, tline joins the line except where the original picture was opaque */
        static uint16_t tline[512], tslot[512];
        static uint8_t pline[512];
        static int nocover = -1; if (nocover < 0) nocover = getenv("NGL_HD_NOCOVER") != NULL;
        const bool hdsplit = !nocover && ngl_hd.active && ngl_hd.cover0 > 0 && ngl_hd.cover0 < ngl_hd.slot0;
        bool merged = !hdsplit;
        if (hdsplit) memset(tline, 0, sizeof tline);
        if (ngl_hd.active) memset(pline, 0, sizeof pline);
#define HD_MERGE() do { for (int i_ = 0; i_ < 512; i_++) if (tline[i_] && !pline[i_]) { line[i_] = tline[i_]; lslot[i_] = tslot[i_]; } merged = true; } while (0)

        for (int k = 0; k < LIST_MAX && list[k]; k++) {
            int n = list[k], ta = 4 * k, tt = 4 * k + 6;
            if (!merged && n > ngl_hd.slot1) HD_MERGE();
            uint16_t scb2 = vram_at((uint16_t)(0x8000 + n), ta), scb3 = vram_at((uint16_t)(0x8200 + n), ta),
                     scb4 = vram_at((uint16_t)(0x8400 + n), ta);
            if (scb3 & 0x40) {
                x = (x + zoom_x + 1) & 0x1FF;
                zoom_x = (scb2 >> 8) & 0xF;
            } else {
                y = 0x200 - (scb3 >> 7);
                rows = scb3 & 0x3F;
                zoom_y = scb2 & 0xFF;
                x = scb4 >> 7;
                zoom_x = (scb2 >> 8) & 0xF;
            }
            /* the parse decided that the sprite is on this line: the render does not check the size again
               (a size changed in between does not drop it, measured in the simulation) */
            int sline = (vpos - y) & 0x1FF;
            int zline = sline & 0xFF;
            bool invert = sline & 0x100;
            if (rows > 0x20) {
                /* endless height: the pattern repeats mirrored */
                if (invert) zline ^= 0xFF;
                int period = (zoom_y + 1) << 1;
                zline %= period;
                if (zline > zoom_y) { zline = period - 1 - zline; invert = !invert; }
            } else {
                if (invert) zline ^= 0xFF;
            }
            if (ngl_slot_hide[n]) continue;          /* a widescreen module hid it (not counted by the parse) */
            if (diag_hide[n]) continue;              /* (diagnostics, NGL_HIDE_SLOTS) */
            const bool portrait = ngl_hd.active && n >= ngl_hd.slot0 && n <= ngl_hd.slot1;
            uint16_t *dline = line, *dslot = lslot;  /* where this sprite's pixels go */
            if (hdsplit && !portrait && n >= ngl_hd.cover0 && n < ngl_hd.slot0) { dline = tline; dslot = tslot; }
            uint8_t zy = ng->zoomy[zoom_y << 8 | zline];
            int tile_row = zy >> 4, pix_row = zy & 0xF;
            if (invert) { tile_row ^= 0x1F; pix_row ^= 0xF; }
            tile_row &= 0x1F;

            uint16_t lo = vram_at((uint16_t)(n * 64 + tile_row * 2), tt);
            uint16_t attr = vram_at((uint16_t)(n * 64 + tile_row * 2 + 1), tt);
            uint32_t tile = lo | (uint32_t)(attr & 0xF0) << 12;
            if (tile >= ngl_hide_tile_lo && tile < ngl_hide_tile_hi) continue;   /* left out */
            if (ngl_slot_rowmask[n] >> tile_row & 1) continue;
            if (!anim_off) {
                if (attr & 0x08) tile = (tile & ~7u) | (anim & 7);
                else if (attr & 0x04) tile = (tile & ~3u) | (anim & 3);
            }
            if (lspclog_spr && (long)ng->frame == lspclog_frame + lspclog_frames - 1) fprintf(lspclog_spr, "%d %d %d %05x %d %d\n", vpos, k, n, (unsigned)tile, pix_row ^ ((attr & 2) ? 0xF : 0), x);
            const uint8_t *td;
            if (ng->sys == SYS_AES) {     /* cartridge: C-ROM; tile number masked like the address decoding */
                if (tile >= crom_tiles) { tile &= crom_mask; if (tile >= crom_tiles) continue; }
                td = &ng->crom[tile * 128];
            } else {
                tile &= 0x7FFF; /* 4 MiB sprite RAM = 32768 tiles */
                td = &ng->spr[tile * 128];
            }
            if (attr & 2) pix_row ^= 0xF;
            uint16_t pbase = (uint16_t)((attr >> 8) << 4);
            /* the sprite itself, then the copies a widescreen module asked for (same line of the same tiles) */
            for (int e = -1; e < (margin > 0 ? extra_at[n + 1] - extra_at[n] : 0); e++) {
                if (e < 0 && ngl_slot_bare[n]) continue;
                const NglExtraSprite *cp = e < 0 ? NULL : &extra[extra_at[n] + e];
                bool hflip = (attr & 1) ^ (cp ? cp->flip : 0);
                int ox = ((cp ? cp->x : x + ngl_slot_dx[n]) + margin) & 0x1FF;
                if (cp && cp->art) {             /* margin art, drawn through palette RAM so it fades along */
                    const uint8_t *a = cp->art + (sline & 0x1FF) * 16;
                    uint16_t ab = (uint16_t)((cp->pal & 0xFF) << 4);
                    for (int i = 0; i < 16; i++, ox++) if (a[i]) {
                        if (portrait) { pline[ox & 0x1FF] = 1; continue; }
                        dline[ox & 0x1FF] = (uint16_t)(ab | a[i]) | 0x8000; dslot[ox & 0x1FF] = (uint16_t)n;
                    }
                    continue;
                }
                if (cp && cp->colour == 0xFF) {    /* the tile's main colour across the 16 pixels */
                    int count[16] = { 0 }, dom = 0;
                    for (int yy = 0; yy < 16; yy++) for (int i = 0; i < 16; i++) count[spr_pixel(td, i, yy)]++;   /* (the tile's: no streaks) */
                    for (int i = 1; i < 16; i++) if (count[i] > count[dom] || !dom) dom = count[i] ? i : dom;
                    if (dom) for (int i = 0; i < 16; i++, ox++) { dline[ox & 0x1FF] = (uint16_t)(pbase | dom) | 0x8000; dslot[ox & 0x1FF] = (uint16_t)n; }
                    continue;
                }
                for (int i = 0; i < 16; i++) {
                    int sx = hflip ? 15 - i : i;
                    if (!hzoom_mask[zoom_x][i]) continue;
                    int c = spr_pixel(td, sx, pix_row);
                    if (c && cp && cp->colour) c = cp->colour;
                    if (c && portrait) pline[ox & 0x1FF] = 1;
                    else if (c) { dline[ox & 0x1FF] = (uint16_t)(pbase | c) | 0x8000; dslot[ox & 0x1FF] = (uint16_t)n; }
                    ox++;
                }
            }
        }
        if (!merged) HD_MERGE();
#undef HD_MERGE
        if (ngl_fill_s1 >= ngl_fill_s0 && vpos >= FIRST_VIS_LINE && vpos < FIRST_VIS_LINE + SCREEN_H) {
            int Lf = vpos - FIRST_VIS_LINE, l = -1, r = -1;
            for (int i = margin; i < margin + SCREEN_W; i++)
                if (line[i] && lslot[i] >= ngl_fill_s0 && lslot[i] <= ngl_fill_s1) { if (l < 0) l = i; r = i; }
            fill_l[Lf] = l; fill_r[Lf] = r;
        }
        if (ngl_hd.active) {
            int Lp = vpos - FIRST_VIS_LINE;
            for (int i = 0; i < W; i++) if (pline[i]) {
                if (i < ngl_hd.bx0) ngl_hd.bx0 = i;
                if (i > ngl_hd.bx1) ngl_hd.bx1 = i;
                if (Lp < ngl_hd.by0) ngl_hd.by0 = Lp;
            }
        }
    }
}

/* end of line vpos: output it, render line vpos+1, parse line vpos+2 */
bool ngl_video_skip;   /* rollback: frames run again are not drawn (nothing the CPU sees depends on it) */

void (*ngl_logic_hook)(void);   /* a game module's changes to the game's RAM, once per frame */

void video_line_end(int vpos, uint32_t *framebuf)
{
    /* at the point where the module's drawing settings are taken, but also in frames that are not drawn
       (run-ahead, rewind, online play run frames again without drawing): what the CPU sees must not depend on
       drawing */
    if (ngl_logic_hook && (vpos + 2) % LINES_PER_FRAME == FIRST_VIS_LINE) ngl_logic_hook();
    if (ngl_video_skip) return;
    if (vpos >= FIRST_VIS_LINE && vpos < FIRST_VIS_LINE + SCREEN_H)
        video_render_line(vpos, &framebuf[(vpos - FIRST_VIS_LINE) * ngl_screen_w]);
    int r = (vpos + 1) % LINES_PER_FRAME, p = (vpos + 2) % LINES_PER_FRAME;
    if (r >= FIRST_VIS_LINE && r < FIRST_VIS_LINE + SCREEN_H) render_sprites(r);
    if (p == FIRST_VIS_LINE) collect_extra();   /* the game module's settings for this frame */
    if (p >= FIRST_VIS_LINE && p < FIRST_VIS_LINE + SCREEN_H) parse_line(p);
}

void video_render_line(int vpos, uint32_t *fb)
{
    const int W = ngl_screen_w, margin = (W - SCREEN_W) / 2;
    const uint16_t *pal = ng->pal[ng->pal_bank];
    uint32_t back = color_lut[pal[0xFFF]];
    for (int x = 0; x < W; x++) fb[x] = back;
    if (!ng->video_enable) return;

    /* palette indexes first; colours at the end, at each pixel's time if the palette changed in this line */
    static uint16_t pix[MAX_SCREEN_W];
    static uint16_t own[MAX_SCREEN_W];        /* palette of the top pixel, $FFFF none, $FFFE fix */
    static uint8_t pidx[MAX_SCREEN_W];        /* and its colour's index in that palette */
    const uint16_t *line = sprbuf[vpos & 1], *lslot = sprslot[vpos & 1];
    for (int i = 0; i < W; i++) {
        pix[i] = line[i] ? (line[i] & 0xFFF) : 0xFFF;
        own[i] = line[i] ? (uint16_t)((line[i] & 0xFFF) >> 4) : 0xFFFF;
        pidx[i] = line[i] ? (uint8_t)(line[i] & 15) : 0xFF;
    }

    diag_init();
    if (!ng->fix_disable && !diag_nofix) {
        int row = (vpos >> 3) & 31, py = vpos & 7;
        /* cartridge with S data > 128 KiB: row/column banks (MAME neogeo_spr.cpp, BSD-3) */
        bool banked = ng->sys == SYS_AES && ng->fix_size > 0x20000 && cart_fix_banktype;
        int gbank[34] = { 0 };
        if (banked && cart_fix_banktype == 1) {
            int bank = 0, k = 0, y = 0;
            while (y < 32) {
                if (ng->vram[0x7500 + k] == 0x0200 && (ng->vram[0x7580 + k] & 0xff00) == 0xff00) {
                    bank = ng->vram[0x7580 + k] & 3;
                    gbank[y++] = bank;
                }
                gbank[y++] = bank;
                k += 2;
            }
        }
        uint32_t fmask = (ng->sys == SYS_AES && ng->fix_size ? ng->fix_size : 0x20000) - 1;
        const uint8_t *bf = hle_board_fix();   /* the BIOS's FIX ROM (its US screen) */
        /* the fix layer covers only the hardware width. Games blank columns 0 and 39, which CRTs hid in
           the overscan; with margins they would be bars down the picture. A solid row at either edge (a band, not
           text) carries on through the margin instead. */
        int first = margin > 0 ? 1 : 0, last = margin > 0 ? 39 : 40;
        /* the LSPC reads the map entry of column col during the line, for the left 4 pixels at line pixel
           9 + 8 col and again for the right 4 at 13 + 8 col (simulation: FIX map latch before each S-ROM fetch) */
        for (int half = 0; half < 320 / 4; half++) {
            int col = half >> 1;
            if (col < first || col >= last) continue;
            uint16_t e = vram_at((uint16_t)(0x7000 + col * 32 + row), 9 + 4 * half);
            uint32_t code = e & 0xFFF;
            if (banked) {
                if (cart_fix_banktype == 1) code += 0x1000 * (gbank[(row - 2) & 31] ^ 3);
                else if (cart_fix_banktype == 3) code += 0x3000;   /* no banking: the default bank */
                else code += 0x1000 * (((ng->vram[0x7500 + ((row - 1) & 31) + 32 * (col / 6)] >> (5 - (col % 6)) * 2) & 3) ^ 3);
            }
            const uint8_t *td = bf ? &bf[((e & 0xFFF) * 32) & 0x1FFFF] : &ng->fix[(code * 32) & fmask];
            uint16_t pb = (uint16_t)((e >> 12) << 4);
            /* spread rows (e.g. the credits): the left half goes to the left edge, the right half to the right */
            bool spread = margin > 0 && (ngl_fix_spread >> row & 1);
            int cx = margin + col * 8 + (spread ? (col < 20 ? -margin : margin) : 0);
            for (int k = (half & 1) * 4; k < (half & 1) * 4 + 4; k++) {
                int c = fix_pixel(td, k, py);
                if (c) { pix[cx + k] = (uint16_t)(pb | c); own[cx + k] = 0xFFFE; }
            }
            /* a band at the edge column (checked once the column's right half is in): the next column in
               shows the same pixels on this line (a diagonal stroke ending at the edge, as the win screen's slash,
               would otherwise be smeared across the margin) */
            if (!(half & 1) || margin <= 0 || spread || (col != first && col != last - 1)) continue;
            bool solid = true;
            for (int k = 0; k < 8 && solid; k++) solid = fix_pixel(td, k, py) != 0;
            if (!solid) continue;
            int nc = col == first ? col + 1 : col - 1;
            uint16_t ne = ng->vram[0x7000 + nc * 32 + row];
            uint32_t ncode = ne & 0xFFF;
            if (banked) {
                if (cart_fix_banktype == 1) ncode += 0x1000 * (gbank[(row - 2) & 31] ^ 3);
                else if (cart_fix_banktype == 3) ncode += 0x3000;
                else ncode += 0x1000 * (((ng->vram[0x7500 + ((row - 1) & 31) + 32 * (nc / 6)] >> (5 - (nc % 6)) * 2) & 3) ^ 3);
            }
            const uint8_t *ntd = bf ? &bf[((ne & 0xFFF) * 32) & 0x1FFFF] : &ng->fix[(ncode * 32) & fmask];
            const uint16_t *pp = &pal[pb], *npp = &pal[(ne >> 12) << 4];
            bool band = true;
            for (int k = 0; k < 8 && band; k++) band = fix_pixel(ntd, k, py) && npp[fix_pixel(ntd, k, py)] == pp[fix_pixel(td, k, py)];
            if (!band) continue;
            int from = col == first ? 0 : margin + (col + 1) * 8, to = col == first ? margin + col * 8 : W;
            for (int xx = from; xx < to; xx++) pix[xx] = (uint16_t)(pb | fix_pixel(td, (xx - margin) & 7, py));
        }
    }

    if (lspclog_pix && (long)ng->frame == lspclog_frame + lspclog_frames - 1) { int16_t v = (int16_t)vpos; fwrite(&v, 2, 1, lspclog_pix); fwrite(pix + margin, 2, SCREEN_W, lspclog_pix); }
    /* picture column x is line pixel 14 + (x - margin): the margins are read just before and after the picture */
    if (nplog) for (int x = 0; x < W; x++) fb[x] = color_lut[pal_at(ng->pal_bank, pix[x], 14 + x - margin)];
    else for (int x = 0; x < W; x++) fb[x] = color_lut[pal[pix[x]]];
    /* a game module's painted margins, in full colour, where no sprite or text covers the margin */
    if (ngl_margin_art && margin > 0 && vpos >= FIRST_VIS_LINE && vpos < FIRST_VIS_LINE + SCREEN_H) {
        const uint32_t *row = ngl_margin_art + (size_t)(vpos - FIRST_VIS_LINE) * ngl_margin_art_w;
        for (int x = 0; x < margin; x++) {
            int ax = ngl_margin_art_x0 - margin + x;
            if (own[x] == 0xFFFF && ax >= 0 && ax < ngl_margin_art_w && (row[ax] >> 24)) fb[x] = row[ax] | 0xFF000000u;
            int xr = margin + SCREEN_W + x;
            ax = ngl_margin_art_x0 + SCREEN_W + x;
            if (own[xr] == 0xFFFF && ax >= 0 && ax < ngl_margin_art_w && (row[ax] >> 24)) fb[xr] = row[ax] | 0xFF000000u;
        }
    }

    int L = vpos - FIRST_VIS_LINE;
    /* HD picture: mark what lies above it (the fix layer, sprites after its slots) */
    if (ngl_hd.active && L >= ngl_hd.y && L < ngl_hd.y + ngl_hd.h && L >= 0 && L < SCREEN_H)
        for (int x = 0; x < W; x++)            /* the whole width: the HD image may reach past its rectangle */
            ngl_hd_mask[L * W + x] = own[x] == 0xFFFE || (own[x] < 0x100 && lslot[x] > ngl_hd.slot1);

    /* flicker to transparency (see above) */
    if (ngl_deflicker && ngl_deflicker_game && L >= 0 && L < SCREEN_H) {
        if (hist_w != W) {                    /* new width: no history yet */
            memset(own_h1, 0xFF, sizeof own_h1); memset(own_h2, 0xFF, sizeof own_h2); hist_w = W;
        }
        uint16_t *h1 = own_h1 + L * W, *h2 = own_h2 + L * W;
        uint32_t *r1 = raw_h1 + L * W;
        uint8_t *i1 = idx_h1 + L * W, *i2 = idx_h2 + L * W;
        /* which sprite palettes were on screen in each of the last frames ([0] = this frame, being counted) */
        static uint32_t pcnt[4][256];
        if (L == 0) { memmove(pcnt[1], pcnt[0], 3 * sizeof pcnt[0]); memset(pcnt[0], 0, sizeof pcnt[0]); }
        for (int x = 0; x < W; x++) if (own[x] < 0x100) pcnt[0][own[x]]++;
        for (int x = 0; x < W; x++) {
            uint16_t o0 = own[x], o1 = h1[x], o2 = h2[x];
            uint32_t cur = fb[x];
            /* (a palette flash - the same art in another palette every other frame, as KOF94's MAX mode - keeps
               the colour index: not flicker. A flickering object stays put, so two frames ago the pixel had the
               same colour index too. And as a whole it is on screen every other frame only: its palette alternates
               between present and absent over the last frames. Moving art - KOF94's scrolling intro letters (letter
               / gap / next letter in the same palette), KOF98's zooming "GO!" - is on screen in every frame and is
               not flicker either. The shadow palette is taken as it is: both players' shadows share it and may
               take turns.) */
            /* (the colour index tells a palette flash only where both palettes come and go, in turns: a box
               blinking over steady art - KOF94's How to Play text box - may share a colour index with it) */
            bool alt0 = o0 < 0x100 && (pcnt[1][o0] > 0) != (pcnt[2][o0] > 0) && (pcnt[2][o0] > 0) != (pcnt[3][o0] > 0);
            bool alt1 = o1 < 0x100 && (pcnt[1][o1] > 0) != (pcnt[2][o1] > 0) && (pcnt[2][o1] > 0) != (pcnt[3][o1] > 0);
            bool cand = o0 == o2 && o1 != o0 && (o0 < 0x100 || o1 < 0x100) && pidx[x] == i2[x] &&
                        (pidx[x] != i1[x] || !(alt0 && alt1));
            if (cand) {   /* the flickering one of the two (the other is what lies under it, steady) */
                bool flick = false;
                for (int s = 0; s < 2 && !flick; s++) {
                    int p = s ? o1 : o0;
                    if (p >= 0x100) continue;
                    bool p1 = pcnt[1][p] > 0, p2 = pcnt[2][p] > 0, p3 = pcnt[3][p] > 0;
                    flick = p == ngl_shadow_palette || (p1 != p2 && p2 != p3);
                }
                cand = flick;
            }
            if (cand) {
                if ((int)o0 == ngl_shadow_palette) fb[x] = darken(r1[x], ngl_shadow_strength);
                else if ((int)o1 == ngl_shadow_palette) fb[x] = darken(cur, ngl_shadow_strength);
                else fb[x] = mix50(cur, r1[x]);
            }
            h2[x] = o1; h1[x] = o0; r1[x] = cur; i2[x] = i1[x]; i1[x] = pidx[x];
        }
    }

    /* lines the game fills with one colour across its 320 columns, 8 or more alike in a row (letterbox
       bars closing in, a flash; not a single line of a picture), have that colour in the margins too, whatever
       they are drawn with: each line's colour is noted here, the margins filled on the last line */
    static uint32_t solid_c[SCREEN_H], solid_b[SCREEN_H];
    static bool solid_l[SCREEN_H];
    if (margin > 0 && L >= 0 && L < SCREEN_H) {
        uint32_t c = fb[margin];
        bool solid = true;
        for (int x = margin + 1; x < margin + SCREEN_W && solid; x++) solid = fb[x] == c;
        solid_l[L] = solid; solid_c[L] = c; solid_b[L] = back;
        if (L == SCREEN_H - 1) {
            uint32_t *frame = fb - (size_t)(SCREEN_H - 1) * W;
            for (int y = 0; y < SCREEN_H;) {
                int e = y;
                if (solid_l[y]) while (e + 1 < SCREEN_H && solid_l[e + 1] && solid_c[e + 1] == solid_c[y]) e++;
                if (solid_l[y] && e - y + 1 >= 8)
                    for (int yy = y; yy <= e; yy++) {
                        uint32_t *row = frame + (size_t)yy * W;
                        bool plain_l = true, plain_r = true;  /* (only a margin nothing is drawn in, the backdrop:
                                                                  not the credits moved to the edges, nor a picture
                                                                  continued there) */
                        for (int x = 0; x < margin && plain_l; x++) plain_l = row[x] == solid_b[yy];
                        for (int x = margin + SCREEN_W; x < W && plain_r; x++) plain_r = row[x] == solid_b[yy];
                        if (plain_l) for (int x = 0; x < margin; x++) row[x] = solid_c[yy];
                        if (plain_r) for (int x = margin + SCREEN_W; x < W; x++) row[x] = solid_c[yy];
                    }
                y = e + 1;
            }
        }
    }

    if (ng->shadow)
        for (int x = 0; x < W; x++) fb[x] = (fb[x] >> 1 & 0x7F7F7F) | 0xFF000000u;

    /* diagnostics: NGL_LAGCOUNT=from:to counts frames identical to the one before (the game skipped an update:
       slowdown) and prints the count at frame "to" */
    if (L == SCREEN_H - 1) {
        static long lag_from = -2, lag_to; static uint64_t lag_prev; static int lag_n, lag_frames;
        if (lag_from == -2) { const char *e = getenv("NGL_LAGCOUNT"); lag_from = -1; if (e) { lag_from = atol(e); const char *c = strchr(e, ':'); lag_to = c ? atol(c + 1) : lag_from + 600; } }
        if (lag_from >= 0 && (long)ng->frame >= lag_from && (long)ng->frame <= lag_to) {
            const uint32_t *frame = fb - (size_t)(SCREEN_H - 1) * W;
            uint64_t h = 1469598103934665603ull;
            for (size_t i = 0; i < (size_t)W * SCREEN_H; i++) h = (h ^ frame[i]) * 1099511628211ull;
            if ((long)ng->frame > lag_from) { lag_frames++; lag_n += h == lag_prev; }
            lag_prev = h;
            if ((long)ng->frame == lag_to) port_log("lagcount: %d of %d frames repeated (frames %ld-%ld)\n", lag_n, lag_frames, lag_from, lag_to);
        }
    }

    /* the last line: a solid fill continues into the margins. On each line it reaches the edge of the
       320 columns, it goes on to where its own edge (a straight line fitted through the lines where that edge
       lies inside the picture) crosses the line; without such lines, through the whole margin. */
    if (L == SCREEN_H - 1 && margin > 0 && ngl_fill_s1 >= ngl_fill_s0) {
        uint32_t *frame = fb - (size_t)(SCREEN_H - 1) * W;
        for (int side = 0; side < 2; side++) {
            const int *edge = side ? fill_r : fill_l, clip = side ? margin + SCREEN_W - 1 : margin;
            double n = 0, sy = 0, sx = 0, syy = 0, sxy = 0;
            for (int y = 0; y < SCREEN_H; y++)
                if (edge[y] >= 0 && edge[y] != clip && edge[y] > margin && edge[y] < margin + SCREEN_W - 1) {
                    n++; sy += y; sx += edge[y]; syy += (double)y * y; sxy += (double)y * edge[y];
                }
            double den = n * syy - sy * sy;
            bool fit = n >= 8 && den > 0;
            double q = fit ? (n * sxy - sy * sx) / den : 0, p = fit ? (sx - q * sy) / n : 0;
            for (int y = 0; y < SCREEN_H; y++) {
                if (edge[y] != clip) continue;
                uint32_t c = frame[(size_t)y * W + clip];
                if (!side) {
                    int from = fit ? (int)floor(p + q * y + 0.5) : 0;
                    if (from < 0) from = 0;
                    for (int x = from; x < margin; x++) frame[(size_t)y * W + x] = c;
                } else {
                    int to = fit ? (int)floor(p + q * y + 0.5) : W - 1;
                    if (to > W - 1) to = W - 1;
                    for (int x = margin + SCREEN_W; x <= to; x++) frame[(size_t)y * W + x] = c;
                }
            }
        }
    }
}
