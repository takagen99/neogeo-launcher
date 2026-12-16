/* widescreen and per-game picture features: a registry of game modules (src/games/).
 *
 * A module can patch the loaded program for a wider picture, extend 320-pixel screens into the margins, look at
 * each frame (HD pictures) and name the palette of its flickering shadows. A game without a module, or whose
 * module cannot patch it (yet), plays in 4:3; with --wide-experimental (or NGL_WIDE_EXPERIMENTAL=1) it is
 * widened anyway, without patches, to see what the game draws in the margins on its own. */
#include "widescreen.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool ngl_wide_experimental;
void (*ngl_frame_hook)(const uint16_t *vram, int screen_w);

static const WideModule *const modules[] = { &wide_kof98, &wide_kof94 };

static const WideModule *find_module(const char *set)
{
    for (size_t i = 0; i < sizeof modules / sizeof *modules; i++)
        if (modules[i]->match(set)) return modules[i];
    return NULL;
}

/* a module that patches this set for widescreen (the library: its translation is made for the widened program) */
bool widescreen_patches(const char *set)
{
    const WideModule *m = find_module(set);
    return m && m->patch;
}

/* the backgrounds a module extended in the last frame drawn (for exporting art templates) */
static WideBackground seen[8];
static int seen_n;
void wide_seen_reset(void) { seen_n = 0; }
void wide_seen_add(WideBackground b) { if (seen_n < 8) seen[seen_n++] = b; }
int widescreen_backgrounds(WideBackground *out, int max)
{
    int n = seen_n < max ? seen_n : max;
    memcpy(out, seen, sizeof *out * (size_t)n);
    return n;
}

/* per-game renderer settings that apply at any width */
void game_features_setup(const char *set)
{
    const WideModule *m = find_module(set);
    ngl_shadow_palette = m ? m->shadow_palette : -1;
    ngl_deflicker_game = !(m && m->no_deflicker);
    ngl_frame_hook = m ? m->frame : NULL;
}

int widescreen_width_setting(int choice)
{
    static const int w[4] = { SCREEN_W, 400, 424, 480 };
    return w[choice < 0 || choice > 3 ? 0 : choice];
}

/* the widened game does more work per frame (wider layers, more columns streamed); where that runs past the
   frame on the original 68000 clock (KOF94 in fights, with its cartridge wait states), the module names the
   speed that keeps it out of slowdown: used while the game's CPU speed setting is ORIGINAL (main.c) */
static int wide_cpu;
int widescreen_cpu_speed(void) { return wide_cpu; }

static const WideModule *wide_active;
static void wide_logic(void) { wide_active->logic(ngl_screen_w); }

bool widescreen_setup(const char *set, int width)
{
    ngl_screen_w = SCREEN_W;
    ngl_extend = NULL;
    ngl_logic_hook = NULL;
    wide_cpu = 0;
    if (width <= SCREEN_W) return false;
    if (width > MAX_SCREEN_W) width = MAX_SCREEN_W;
    width &= ~1;
    const WideModule *m = find_module(set);
    bool ok = false;
    if (m && m->patch) {
        ok = m->patch(set, width);
        if (ok) {
            ngl_extend = m->extend; wide_cpu = m->wide_cpu_speed;
            wide_active = m;
            if (m->logic) ngl_logic_hook = wide_logic;
        }
    } else port_log("widescreen: %s has %s\n", set, m ? "a module without patches yet" : "no widescreen module");
    if (!ok && (ngl_wide_experimental || getenv("NGL_WIDE_EXPERIMENTAL"))) {
        ok = true;
        port_log("widescreen: experimental - %s widened without patches\n", set);
    }
    if (ok) { ngl_screen_w = width; port_log("widescreen: %s at %d pixels\n", set, width); }
    else port_log("widescreen: %s plays in 4:3\n", set);
    return ok;
}
