/* Wallpaper presets: a calm graphite base, a few large soft glows, a faint
 * vignette and film grain. See include/monis/wallpaper.h. */
#include <stddef.h>
#include <monis/wallpaper.h>

const char *const wallpaper_names[WALLPAPER_COUNT] = {
    "Graphite Glow", "Ember", "Slate", "Night", "Aurora", "Dusk"
};

struct wp_glow {
    int cx, cy, r;          /* centre as % of w/h, radius as % of w */
    uint32_t c;
    int s;                  /* strength 0..255 */
};

struct wp_def {
    uint32_t top, bottom;
    int vignette;           /* 0..64 */
    int ng;
    struct wp_glow g[6];
    int horizon;            /* Night: thin amber line at this % of the height, 0 = none */
};

static const struct wp_def defs[WALLPAPER_COUNT] = {
    /* Graphite Glow: amber bloom top-right, a cool blue pool bottom-left, a
     * whisper of violet underneath. */
    { 0x101114, 0x0A0B0E, 40, 5, {
        { 90, -10, 78, 0xF5A524, 58 },
        { 84,   2, 30, 0xFFC15E, 44 },
        { 72,  14, 36, 0xE8683A, 18 },
        { -8, 104, 62, 0x60A5FA, 38 },
        { 46, 124, 56, 0x7C5CFF, 20 } }, 0 },
    /* Ember: a warm hearth in the middle. */
    { 0x130E0B, 0x0B0909, 40, 3, {
        { 50, 52, 62, 0xE8833A, 58 },
        { 94,  6, 34, 0xF5A524, 30 },
        { 6,  98, 44, 0xC2410C, 30 } }, 0 },
    /* Slate: neutral steel, barely there. */
    { 0x15171B, 0x0B0C0F, 36, 1, {
        { 30, -6, 90, 0x94A3B8, 22 } }, 0 },
    /* Night: near black with a thin amber horizon. */
    { 0x0A0B0D, 0x050607, 30, 1, {
        { 50, 62, 56, 0xF5A524, 22 } }, 62 },
    /* Aurora: teal and blue light curtains over a cold base. */
    { 0x0A1014, 0x090B11, 40, 3, {
        { 18, 4, 64, 0x2DD4BF, 40 },
        { 78, 26, 58, 0x60A5FA, 40 },
        { 50, 108, 62, 0x8B5CF6, 36 } }, 0 },
    /* Dusk: violet sky fading into a warm horizon. */
    { 0x17121C, 0x1A110E, 40, 3, {
        { 50, -12, 76, 0x8B5CF6, 44 },
        { 12, 104, 54, 0xF472B6, 34 },
        { 88, 104, 60, 0xF5A524, 46 } }, 0 },
};

static uint32_t wp_hash(int x, int y)
{
    uint32_t h = (uint32_t)(x * 374761393 + y * 668265263);
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

static int wp_clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void wallpaper_render(uint32_t *px, int w, int h, int preset)
{
    if (preset < 0 || preset >= WALLPAPER_COUNT)
        preset = 0;
    const struct wp_def *d = &defs[preset];
    /* base vertical gradient */
    for (int y = 0; y < h; y++) {
        int t = h > 1 ? y * 256 / (h - 1) : 0;
        int r = (int)((d->top >> 16) & 0xFF) + ((int)((d->bottom >> 16) & 0xFF) - (int)((d->top >> 16) & 0xFF)) * t / 256;
        int g = (int)((d->top >> 8) & 0xFF) + ((int)((d->bottom >> 8) & 0xFF) - (int)((d->top >> 8) & 0xFF)) * t / 256;
        int b = (int)(d->top & 0xFF) + ((int)(d->bottom & 0xFF) - (int)(d->top & 0xFF)) * t / 256;
        uint32_t c = ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
        for (int x = 0; x < w; x++)
            px[(size_t)y * w + x] = c;
    }
    /* glows: additive, falloff^2 */
    for (int k = 0; k < d->ng; k++) {
        const struct wp_glow *gl = &d->g[k];
        int cx = w * gl->cx / 100, cy = h * gl->cy / 100, radius = w * gl->r / 100;
        if (radius < 1)
            continue;
        int64_t r2 = (int64_t)radius * radius;
        int x0 = cx - radius < 0 ? 0 : cx - radius, x1 = cx + radius > w ? w : cx + radius;
        int y0 = cy - radius < 0 ? 0 : cy - radius, y1 = cy + radius > h ? h : cy + radius;
        for (int y = y0; y < y1; y++) {
            for (int x = x0; x < x1; x++) {
                int64_t dx = x - cx, dy = y - cy, d2 = dx * dx + dy * dy;
                if (d2 >= r2)
                    continue;
                int t = (int)(256 - d2 * 256 / r2);
                t = t * t >> 8;
                int s = t * gl->s;                         /* 16-bit strength */
                int nz = (int)(wp_hash(x, y) & 0xFFFF);    /* dither: no banding in the soft falloff */
                uint32_t *p = &px[(size_t)y * w + x];
                int r = (int)((*p >> 16) & 0xFF) + (((int)((gl->c >> 16) & 0xFF) * s + nz) >> 16);
                int g = (int)((*p >> 8) & 0xFF) + (((int)((gl->c >> 8) & 0xFF) * s + nz) >> 16);
                int b = (int)(*p & 0xFF) + (((int)(gl->c & 0xFF) * s + nz) >> 16);
                *p = ((uint32_t)wp_clamp(r, 0, 255) << 16) | ((uint32_t)wp_clamp(g, 0, 255) << 8) | (uint32_t)wp_clamp(b, 0, 255);
            }
        }
    }
    /* thin amber horizon (Night) */
    if (d->horizon) {
        int y0 = h * d->horizon / 100;
        for (int dy = -1; dy <= 1; dy++) {
            int y = y0 + dy;
            if (y < 0 || y >= h)
                continue;
            int a = dy == 0 ? 90 : 30;
            for (int x = 0; x < w; x++) {
                uint32_t *p = &px[(size_t)y * w + x];
                int r = (int)((*p >> 16) & 0xFF), g = (int)((*p >> 8) & 0xFF), b = (int)(*p & 0xFF);
                r += (0xF5 - r) * a / 255;
                g += (0xA5 - g) * a / 255;
                b += (0x24 - b) * a / 255;
                *p = ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
            }
        }
    }
    /* vignette + grain */
    for (int y = 0; y < h; y++) {
        int ny = (y - h / 2) * 512 / (h ? h : 1);
        for (int x = 0; x < w; x++) {
            int nx = (x - w / 2) * 512 / (w ? w : 1);
            int dd = (nx * nx + ny * ny) >> 8;            /* 0 .. 512 at the corners */
            int v = (dd * dd >> 10) * d->vignette >> 8;   /* 0 .. vignette */
            uint32_t *p = &px[(size_t)y * w + x];
            int n = (int)(wp_hash(x + 7, y + 3) % 3) - 1;
            int r = wp_clamp((int)((*p >> 16) & 0xFF) * (256 - v) / 256 + n, 0, 255);
            int g = wp_clamp((int)((*p >> 8) & 0xFF) * (256 - v) / 256 + n, 0, 255);
            int b = wp_clamp((int)(*p & 0xFF) * (256 - v) / 256 + n, 0, 255);
            *p = ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
        }
    }
}
