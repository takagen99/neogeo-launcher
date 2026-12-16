/* game modules for widescreen and per-game picture features (src/widescreen.c, src/games/). */
#ifndef WIDESCREEN_H
#define WIDESCREEN_H
#include "ngcd.h"

typedef struct {
    const char *name;
    bool (*match)(const char *set);                   /* is this set the module's game? */
    bool (*patch)(const char *set, int width);        /* patch the loaded program; false: not this version */
    int  (*extend)(const uint16_t *vram, int screen_w, NglExtraSprite *out, int max);   /* margin copies */
    void (*frame)(const uint16_t *vram, int screen_w);   /* every frame at any width (HD pictures) */
    int  shadow_palette;                              /* flickering shadows, -1 none */
    bool no_deflicker;                                /* flicker to transparency misreads this game (palette flashes) */
    int  wide_cpu_speed;                              /* 68000 speed (percent) the widened game needs, 0 = original */
    void (*logic)(int screen_w);                      /* widened: RAM changes every frame, drawn or not (rollback) */
} WideModule;

int widescreen_cpu_speed(void);                      /* the active module's wide_cpu_speed (widescreen on), else 0 */

extern const WideModule wide_kof98, wide_kof94;
extern bool ngl_wide_experimental;                    /* widen games without a working module, unpatched */

void wide_seen_reset(void);                          /* art templates: the backgrounds extended this frame */
void wide_seen_add(WideBackground b);

#endif
