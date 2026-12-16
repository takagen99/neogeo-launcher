/* HD replacements for single pictures (KOF98's win portraits). A game module finds the picture on the
 * screen each frame (ngl_hd: its rectangle, its sprite slots, the image file); the renderer leaves the
 * low-resolution sprites out and marks the pixels where something lies above the picture (ngl_hd_mask); here
 * the frame is scaled up HD_SCALE times and the HD image (PNG, any size, with alpha) is drawn into the
 * rectangle, under whatever lay above it. */
#include "ngcd.h"
#include "miniz.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

NglHd   ngl_hd;
uint8_t ngl_hd_mask[MAX_SCREEN_W * SCREEN_H];

/* ---------- PNG: 8-bit grey, RGB, RGBA or indexed, not interlaced -> ARGB --------------------------------- */
static uint32_t *png_load(const char *path, int *w, int *h)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *d = n > 33 && n < (64 << 20) ? malloc((size_t)n) : NULL;
    if (!d || fread(d, 1, (size_t)n, f) != (size_t)n || memcmp(d, "\x89PNG", 4)) { fclose(f); free(d); return NULL; }
    fclose(f);
    int bd = 0, ct = 0, il = 0, ntrns = 0;
    uint8_t plte[768] = { 0 }, trns[256];
    memset(trns, 255, sizeof trns);
    uint8_t *idat = NULL; size_t ilen = 0;
    for (long p = 8; p + 12 <= n;) {
        uint32_t len = rd32(d + p); const uint8_t *t = d + p + 4, *c = d + p + 8;
        if (p + 12 + (long)len > n) break;
        if (!memcmp(t, "IHDR", 4)) { *w = (int)rd32(c); *h = (int)rd32(c + 4); bd = c[8]; ct = c[9]; il = c[12]; }
        else if (!memcmp(t, "PLTE", 4)) memcpy(plte, c, len < 768 ? len : 768);
        else if (!memcmp(t, "tRNS", 4)) { ntrns = (int)(len < 256 ? len : 256); memcpy(trns, c, (size_t)ntrns); }
        else if (!memcmp(t, "IDAT", 4)) { idat = realloc(idat, ilen + len); memcpy(idat + ilen, c, len); ilen += len; }
        p += 12 + len;
    }
    free(d);
    int bpp = ct == 6 ? 4 : ct == 2 ? 3 : ct == 4 ? 2 : 1;
    if (bd != 8 || il || !(ct == 0 || ct == 2 || ct == 3 || ct == 4 || ct == 6) || *w <= 0 || *h <= 0 || *w > 8192 || *h > 8192) {
        port_log("hd: %s: only 8-bit, non-interlaced PNG files are supported\n", path);
        free(idat); return NULL;
    }
    size_t stride = (size_t)*w * bpp + 1, rawn = stride * (size_t)*h;
    uint8_t *raw = malloc(rawn);
    if (tinfl_decompress_mem_to_mem(raw, rawn, idat, ilen, TINFL_FLAG_PARSE_ZLIB_HEADER) != rawn) { free(idat); free(raw); return NULL; }
    free(idat);
    uint32_t *out = malloc((size_t)*w * *h * 4);
    for (int y = 0; y < *h; y++) {
        uint8_t ft = raw[y * stride], *cur = raw + y * stride + 1, *prev = y ? raw + (y - 1) * stride + 1 : NULL;
        for (size_t x = 0; x < stride - 1; x++) {
            int a = x >= (size_t)bpp ? cur[x - bpp] : 0, b = prev ? prev[x] : 0, c = (x >= (size_t)bpp && prev) ? prev[x - bpp] : 0, v = cur[x];
            switch (ft) {
            case 1: v += a; break;
            case 2: v += b; break;
            case 3: v += (a + b) / 2; break;
            case 4: { int pp = a + b - c, pa = abs(pp - a), pb = abs(pp - b), pc = abs(pp - c);
                      v += pa <= pb && pa <= pc ? a : pb <= pc ? b : c; } break;
            }
            cur[x] = (uint8_t)v;
        }
        for (int x = 0; x < *w; x++) {
            const uint8_t *s = cur + x * bpp;
            uint32_t r, g, b, al = 255;
            switch (ct) {
            case 6: r = s[0]; g = s[1]; b = s[2]; al = s[3]; break;
            case 2: r = s[0]; g = s[1]; b = s[2]; break;
            case 4: r = g = b = s[0]; al = s[1]; break;
            case 3: r = plte[s[0] * 3]; g = plte[s[0] * 3 + 1]; b = plte[s[0] * 3 + 2]; al = trns[s[0]]; break;
            default: r = g = b = s[0]; break;
            }
            out[(size_t)y * *w + x] = al << 24 | r << 16 | g << 8 | b;
        }
    }
    free(raw);
    return out;
}

/* for others (present.cpp's side art): a PNG as ARGB, malloc'ed; NULL if it cannot be read */
uint32_t *ngl_png_load(const char *path, int *w, int *h) { return png_load(path, w, h); }

/* ---------- the image, scaled once to the size it is drawn at ------------------------------------------------ */
static struct { char path[1100]; uint32_t *src; int sw, sh; uint32_t *scaled; int w, h; bool failed; } img;

double ngl_pixel_aspect = 1.0;   /* width / height of a game pixel on the screen (present.cpp) */

static bool hd_load(const char *path)
{
    if (strcmp(path, img.path)) {
        free(img.src); free(img.scaled);
        memset(&img, 0, sizeof img);
        snprintf(img.path, sizeof img.path, "%s", path);
        img.src = png_load(path, &img.sw, &img.sh);
        img.failed = !img.src;
        if (img.src) port_log("hd: %s (%dx%d)\n", path, img.sw, img.sh);
    }
    return !img.failed;
}

static const uint32_t *hd_image(const char *path, int w, int h)
{
    if (!hd_load(path) || w <= 0 || h <= 0) return NULL;
    if (img.scaled && img.w == w && img.h == h) return img.scaled;
    free(img.scaled);
    img.scaled = malloc((size_t)w * h * 4); img.w = w; img.h = h;
    /* box filter when shrinking, bilinear when growing, in premultiplied colour so edges do not darken */
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            double fx0 = (double)x * img.sw / w, fx1 = (double)(x + 1) * img.sw / w;
            double fy0 = (double)y * img.sh / h, fy1 = (double)(y + 1) * img.sh / h;
            double acc[4] = { 0, 0, 0, 0 }, wsum = 0;
            if (fx1 - fx0 <= 1 && fy1 - fy0 <= 1) {                  /* bilinear */
                double sx = (x + 0.5) * img.sw / w - 0.5, sy = (y + 0.5) * img.sh / h - 0.5;
                int x0 = (int)floor(sx), y0 = (int)floor(sy);
                double tx = sx - x0, ty = sy - y0;
                for (int k = 0; k < 4; k++) {
                    int xx = x0 + (k & 1), yy = y0 + (k >> 1);
                    xx = xx < 0 ? 0 : xx >= img.sw ? img.sw - 1 : xx;
                    yy = yy < 0 ? 0 : yy >= img.sh ? img.sh - 1 : yy;
                    double wt = ((k & 1) ? tx : 1 - tx) * ((k >> 1) ? ty : 1 - ty);
                    uint32_t p = img.src[(size_t)yy * img.sw + xx];
                    double a = (p >> 24) / 255.0;
                    acc[0] += wt * a; acc[1] += wt * a * ((p >> 16) & 255); acc[2] += wt * a * ((p >> 8) & 255); acc[3] += wt * a * (p & 255);
                    wsum += wt;
                }
            } else {                                                  /* box */
                for (int yy = (int)fy0; yy < (int)ceil(fy1) && yy < img.sh; yy++)
                    for (int xx = (int)fx0; xx < (int)ceil(fx1) && xx < img.sw; xx++) {
                        uint32_t p = img.src[(size_t)yy * img.sw + xx];
                        double a = (p >> 24) / 255.0;
                        acc[0] += a; acc[1] += a * ((p >> 16) & 255); acc[2] += a * ((p >> 8) & 255); acc[3] += a * (p & 255);
                        wsum += 1;
                    }
            }
            double a = wsum ? acc[0] / wsum : 0;
            uint32_t out = 0;
            if (a > 0) out = (uint32_t)lround(a * 255) << 24 | (uint32_t)lround(acc[1] / acc[0]) << 16 |
                             (uint32_t)lround(acc[2] / acc[0]) << 8 | (uint32_t)lround(acc[3] / acc[0]);
            img.scaled[(size_t)y * w + x] = out;
        }
    return img.scaled;
}

/* the frame w x h with the HD picture, HD_SCALE times larger; NULL when no HD picture is on the screen */
const uint32_t *hd_compose(const uint32_t *fb, int w, int h, int *ow, int *oh)
{
    if (!ngl_hd.active) return NULL;
    const int S = HD_SCALE, W = w * S, H = h * S;
    if (!hd_load(ngl_hd.path)) return NULL;
    /* the image keeps its own proportions as seen on the screen (game pixels are ngl_pixel_aspect wide). It
     * stands where the original picture's pixels are: from their top to the rectangle's bottom edge, centred on
     * them (the picture's sprite columns can hold empty space); without them, in the rectangle */
    const int BW = ngl_hd.w * S, BH = ngl_hd.h * S;
    const double par = ngl_pixel_aspect > 0.2 && ngl_pixel_aspect < 5 ? ngl_pixel_aspect : 1.0;
    const bool seen = ngl_hd.bx1 >= ngl_hd.bx0 && ngl_hd.by0 >= ngl_hd.y && ngl_hd.by0 < ngl_hd.y + ngl_hd.h;
    int th = seen ? (ngl_hd.y + ngl_hd.h - ngl_hd.by0) * S : BH;
    int tw = (int)lround(th * (double)img.sw / img.sh / par);
    if (!seen && tw > BW) { tw = BW; th = (int)lround(BW * par * img.sh / img.sw); }
    if (tw < 1) tw = 1;
    if (th < 1) th = 1;
    const int cx = seen ? (ngl_hd.bx0 + ngl_hd.bx1 + 1) * S / 2 : ngl_hd.x * S + BW / 2;
    const int ox = cx - tw / 2, oy = ngl_hd.y * S + (BH - th);
    const uint32_t *pic = hd_image(ngl_hd.path, tw, th);
    if (!pic) return NULL;
    static uint32_t *out; static size_t cap;
    if ((size_t)W * H > cap) { free(out); cap = (size_t)W * H; out = malloc(cap * 4); }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint32_t c = fb[y * w + x];
            uint32_t *o = out + (size_t)y * S * W + (size_t)x * S;
            for (int dy = 0; dy < S; dy++, o += W) for (int dx = 0; dx < S; dx++) o[dx] = c;
        }
    for (int py = 0; py < th; py++) {
        int Y = oy + py;
        if (Y < 0 || Y >= H) continue;
        for (int px = 0; px < tw; px++) {
            int X = ox + px;
            if (X < 0 || X >= W) continue;
            if (ngl_hd_mask[(Y / S) * w + X / S]) continue;                     /* something lies above */
            uint32_t s = pic[(size_t)py * tw + px], a = s >> 24;
            if (!a) continue;
            uint32_t d = out[(size_t)Y * W + X];
            uint32_t r = (((s >> 16) & 255) * a + ((d >> 16) & 255) * (255 - a)) / 255;
            uint32_t g = (((s >> 8) & 255) * a + ((d >> 8) & 255) * (255 - a)) / 255;
            uint32_t b = ((s & 255) * a + (d & 255) * (255 - a)) / 255;
            out[(size_t)Y * W + X] = 0xFF000000u | r << 16 | g << 8 | b;
        }
    }
    *ow = W; *oh = H;
    return out;
}
