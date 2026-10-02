/* Wallpaper presets (docs/design/rail.md #6, #8): rendered identically by the
 * desktop at full size and by Settings at thumbnail size. Integer math only
 * (the kernel has no FPU). */
#ifndef MONIS_WALLPAPER_H
#define MONIS_WALLPAPER_H

#include <stdint.h>

#define WALLPAPER_COUNT 6
extern const char *const wallpaper_names[WALLPAPER_COUNT];

/* Fills px (w*h, stride w) with 0x00RRGGBB for preset 0..WALLPAPER_COUNT-1. */
void wallpaper_render(uint32_t *px, int w, int h, int preset);

#endif
