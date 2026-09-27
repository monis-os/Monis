/* Scalable TrueType text: stb_truetype on top of Monis libc, glyph cache,
 * DejaVuSans/'?' fallback. See ttf.h for the public API. */
#include <ttf.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <assert.h>
#include <math.h>
#include <monis/gfx.h>   /* utf8_next() */

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_malloc(x, u)   ((void)(u), malloc(x))
#define STBTT_free(x, u)     ((void)(u), free(x))
#define STBTT_assert(x)      assert(x)
#define STBTT_strlen(x)      strlen(x)
#define STBTT_memcpy         memcpy
#define STBTT_memset         memset
#define STBTT_ifloor(x)      ((int)floor(x))
#define STBTT_iceil(x)       ((int)ceil(x))
#define STBTT_sqrt(x)        sqrt(x)
#define STBTT_pow(x, y)      pow(x, y)
#define STBTT_fmod(x, y)     fmod(x, y)
#define STBTT_cos(x)         cos(x)
#define STBTT_acos(x)        acos(x)
#define STBTT_fabs(x)        fabs(x)
#include "../../third_party/stb/stb_truetype.h"

#define TTF_DIRECT_MAX    0x250
#define TTF_HASH_BUCKETS  191
#define TTF_CACHE_CAP     (8u * 1024u * 1024u)
#define TTF_MAX_FACES     32
#define TTF_MAX_FONTS     96
#define TTF_FALLBACK_PATH "/usr/share/fonts/DejaVuSans.ttf"

struct glyph_bitmap {
    int16_t w, h;
    int16_t bx, by;     /* offset from (pen_x, baseline_y) to bitmap top-left */
    int16_t advance;
    uint8_t *bits;      /* w*h coverage bytes, NULL if nothing to draw */
};

struct glyph_entry {
    uint32_t cp;
    struct glyph_bitmap gb;
    struct glyph_entry *next;
};

struct ttf_face {
    char *path;
    unsigned char *data;
    stbtt_fontinfo info;
    struct ttf_font *sizes;
    struct ttf_face *next;
};

static struct ttf_face *g_faces;
static struct ttf_font *g_fonts[TTF_MAX_FONTS];
static int g_nfonts;
static size_t g_cache_bytes;
static uint64_t g_clock;
static struct ttf_face *g_fallback_face;   /* DejaVuSans, opened lazily */
static bool g_fallback_tried;

/* ---- face / font lifecycle -------------------------------------------- */

struct ttf_face *ttf_open(const char *path)
{
    for (struct ttf_face *f = g_faces; f; f = f->next)
        if (strcmp(f->path, path) == 0)
            return f;

    FILE *fp = fopen(path, "rb");
    if (!fp)
        return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long size = ftell(fp);
    if (size <= 0) { fclose(fp); return NULL; }
    rewind(fp);

    unsigned char *data = malloc((size_t)size);
    if (!data) { fclose(fp); return NULL; }
    size_t got = fread(data, 1, (size_t)size, fp);
    fclose(fp);
    if (got != (size_t)size) { free(data); return NULL; }

    struct ttf_face *face = malloc(sizeof(*face));
    if (!face) { free(data); return NULL; }
    face->path = strdup(path);
    face->data = data;
    face->sizes = NULL;
    if (!face->path || !stbtt_InitFont(&face->info, data, stbtt_GetFontOffsetForIndex(data, 0))) {
        free(face->path);
        free(data);
        free(face);
        return NULL;
    }

    face->next = g_faces;
    g_faces = face;
    return face;
}

static void clear_font_cache(struct ttf_font *font)
{
    struct glyph_bitmap **direct = font->direct;
    for (int i = 0; i < TTF_DIRECT_MAX; i++) {
        if (direct[i]) {
            free(direct[i]->bits);
            free(direct[i]);
            direct[i] = NULL;
        }
    }
    struct glyph_entry **hash = font->hash;
    for (int i = 0; i < TTF_HASH_BUCKETS; i++) {
        struct glyph_entry *e = hash[i];
        while (e) {
            struct glyph_entry *next = e->next;
            free(e->gb.bits);
            free(e);
            e = next;
        }
        hash[i] = NULL;
    }
    g_cache_bytes -= font->bytes;
    font->bytes = 0;
}

static void evict_for(size_t need)
{
    while (g_cache_bytes + need > TTF_CACHE_CAP) {
        int idx = -1;
        uint64_t best = 0;
        bool found_used = false;
        for (int i = 0; i < g_nfonts; i++) {
            if (g_fonts[i]->bytes == 0)
                continue;
            if (!found_used || g_fonts[i]->last_used < best) {
                best = g_fonts[i]->last_used;
                idx = i;
                found_used = true;
            }
        }
        if (idx < 0)
            break; /* nothing left to evict; allow the cap to be exceeded */
        clear_font_cache(g_fonts[idx]);
    }
}

struct ttf_font *ttf_size(struct ttf_face *face, int px)
{
    if (!face)
        return NULL;
    for (struct ttf_font *f = face->sizes; f; f = f->next_size)
        if (f->px == px)
            return f;

    struct ttf_font *font = calloc(1, sizeof(*font));
    if (!font)
        return NULL;
    font->direct = calloc(TTF_DIRECT_MAX, sizeof(struct glyph_bitmap *));
    font->hash = calloc(TTF_HASH_BUCKETS, sizeof(struct glyph_entry *));
    if (!font->direct || !font->hash) {
        free(font->direct);
        free(font->hash);
        free(font);
        return NULL;
    }

    font->face = face;
    font->px = px;
    font->scale = stbtt_ScaleForPixelHeight(&face->info, (float)px);

    int ascent, descent, line_gap;
    stbtt_GetFontVMetrics(&face->info, &ascent, &descent, &line_gap);
    font->ascent = (int)(ascent * font->scale + 0.5f);
    font->descent = (int)(descent * font->scale - 0.5f); /* <= 0 */
    font->line_h = (int)((ascent - descent + line_gap) * font->scale + 0.5f);
    if (font->line_h < font->ascent - font->descent)
        font->line_h = font->ascent - font->descent;

    font->next_size = face->sizes;
    face->sizes = font;

    if (g_nfonts < TTF_MAX_FONTS)
        g_fonts[g_nfonts++] = font;

    return font;
}

/* ---- glyph rendering / cache -------------------------------------------- */

static struct glyph_bitmap *render_glyph(struct ttf_font *font, uint32_t cp)
{
    struct glyph_bitmap *gb = malloc(sizeof(*gb));
    if (!gb)
        return NULL;

    stbtt_fontinfo *info = &font->face->info;
    int adv, lsb;
    stbtt_GetCodepointHMetrics(info, (int)cp, &adv, &lsb);
    gb->advance = (int16_t)(adv * font->scale + 0.5f);

    int x0, y0, x1, y1;
    stbtt_GetCodepointBitmapBox(info, (int)cp, font->scale, font->scale, &x0, &y0, &x1, &y1);
    int w = x1 - x0, h = y1 - y0;
    if (w <= 0 || h <= 0) {
        gb->w = gb->h = gb->bx = gb->by = 0;
        gb->bits = NULL;
        return gb;
    }

    uint8_t *bits = malloc((size_t)w * (size_t)h);
    if (!bits) {
        free(gb);
        return NULL;
    }
    stbtt_MakeCodepointBitmap(info, bits, w, h, w, font->scale, font->scale, (int)cp);
    gb->w = (int16_t)w;
    gb->h = (int16_t)h;
    gb->bx = (int16_t)x0;
    gb->by = (int16_t)y0;
    gb->bits = bits;
    return gb;
}

static struct glyph_bitmap *get_glyph(struct ttf_font *font, uint32_t cp);

/* '?' from `font`'s own face, or a blank box if even that is missing. */
static struct glyph_bitmap *question_mark(struct ttf_font *font)
{
    if (stbtt_FindGlyphIndex(&font->face->info, '?') != 0)
        return render_glyph(font, '?');
    struct glyph_bitmap *gb = malloc(sizeof(*gb));
    if (gb) {
        int adv, lsb;
        stbtt_GetCodepointHMetrics(&font->face->info, ' ', &adv, &lsb);
        gb->advance = (int16_t)(adv * font->scale + 0.5f);
        gb->w = gb->h = gb->bx = gb->by = 0;
        gb->bits = NULL;
    }
    return gb;
}

static struct glyph_bitmap *resolve_glyph(struct ttf_font *font, uint32_t cp)
{
    if (stbtt_FindGlyphIndex(&font->face->info, (int)cp) != 0)
        return render_glyph(font, cp);

    /* Fall back to DejaVuSans at the same pixel size, unless this font
     * already *is* the fallback face (avoid recursing forever). */
    bool is_fallback_face = g_fallback_face && font->face == g_fallback_face;
    if (!is_fallback_face) {
        if (!g_fallback_tried) {
            g_fallback_tried = true;
            g_fallback_face = ttf_open(TTF_FALLBACK_PATH);
        }
        if (g_fallback_face) {
            struct ttf_font *fb = ttf_size(g_fallback_face, font->px);
            if (fb && fb != font) {
                struct glyph_bitmap *gb = get_glyph(fb, cp);
                if (gb && (gb->bits || gb->advance))
                    return gb;
            }
        }
    }
    return question_mark(font);
}

static size_t glyph_bytes(const struct glyph_bitmap *gb)
{
    return sizeof(struct glyph_entry) + (size_t)gb->w * (size_t)gb->h;
}

static struct glyph_bitmap *get_glyph(struct ttf_font *font, uint32_t cp)
{
    struct glyph_bitmap **direct = font->direct;
    struct glyph_entry **hash = font->hash;

    if (cp < TTF_DIRECT_MAX && direct[cp])
        return direct[cp];
    if (cp >= TTF_DIRECT_MAX) {
        for (struct glyph_entry *e = hash[cp % TTF_HASH_BUCKETS]; e; e = e->next)
            if (e->cp == cp)
                return &e->gb;
    }

    struct glyph_bitmap *gb = resolve_glyph(font, cp);
    if (!gb)
        return NULL;

    size_t need = sizeof(struct glyph_bitmap) + (size_t)gb->w * (size_t)gb->h;
    evict_for(need);

    if (cp < TTF_DIRECT_MAX) {
        direct[cp] = gb;
        font->bytes += need;
        g_cache_bytes += need;
        return gb;
    }

    struct glyph_entry *e = malloc(sizeof(*e));
    if (!e) {
        free(gb->bits);
        free(gb);
        return NULL;
    }
    e->cp = cp;
    e->gb = *gb;
    free(gb);
    unsigned bucket = cp % TTF_HASH_BUCKETS;
    e->next = hash[bucket];
    hash[bucket] = e;
    size_t ebytes = glyph_bytes(&e->gb);
    font->bytes += ebytes;
    g_cache_bytes += ebytes;
    return &e->gb;
}

/* ---- measurement / drawing ---------------------------------------------- */

int ttf_width(struct ttf_font *font, const char *utf8, size_t len)
{
    if (!font)
        return 0;
    font->last_used = ++g_clock;

    int w = 0;
    uint32_t prev_cp = 0;
    bool have_prev = false;
    size_t i = 0;
    while (i < len) {
        uint32_t cp;
        int n = utf8_next(utf8 + i, (int)(len - i), &cp);
        struct glyph_bitmap *gb = get_glyph(font, cp);
        if (have_prev)
            w += (int)(stbtt_GetCodepointKernAdvance(&font->face->info, (int)prev_cp, (int)cp) * font->scale + 0.5f);
        w += gb ? gb->advance : 0;
        prev_cp = cp;
        have_prev = true;
        i += (size_t)n;
    }
    return w;
}

size_t ttf_fit(struct ttf_font *font, const char *utf8, size_t len, int max_w, int *used_w)
{
    if (!font) {
        if (used_w) *used_w = 0;
        return 0;
    }
    font->last_used = ++g_clock;

    int w = 0;
    size_t i = 0, last_ok = 0;
    int last_ok_w = 0;
    uint32_t prev_cp = 0;
    bool have_prev = false;
    while (i < len) {
        uint32_t cp;
        int n = utf8_next(utf8 + i, (int)(len - i), &cp);
        struct glyph_bitmap *gb = get_glyph(font, cp);
        int step = 0;
        if (have_prev)
            step += (int)(stbtt_GetCodepointKernAdvance(&font->face->info, (int)prev_cp, (int)cp) * font->scale + 0.5f);
        step += gb ? gb->advance : 0;

        if (w + step > max_w)
            break;
        w += step;
        i += (size_t)n;
        last_ok = i;
        last_ok_w = w;
        prev_cp = cp;
        have_prev = true;
    }
    if (used_w) *used_w = last_ok_w;
    return last_ok;
}

void ttf_draw(struct ttf_font *font, uint32_t *px, int stride_px,
              int clip_x0, int clip_y0, int clip_x1, int clip_y1,
              int x, int baseline_y, const char *utf8, size_t len, uint32_t rgb)
{
    if (!font || !px)
        return;
    font->last_used = ++g_clock;

    uint32_t r = (rgb >> 16) & 0xff, g = (rgb >> 8) & 0xff, b = rgb & 0xff;
    int pen_x = x;
    uint32_t prev_cp = 0;
    bool have_prev = false;
    size_t i = 0;
    while (i < len) {
        uint32_t cp;
        int n = utf8_next(utf8 + i, (int)(len - i), &cp);
        struct glyph_bitmap *gb = get_glyph(font, cp);
        if (gb) {
            if (have_prev)
                pen_x += (int)(stbtt_GetCodepointKernAdvance(&font->face->info, (int)prev_cp, (int)cp) * font->scale + 0.5f);

            if (gb->bits) {
                int gx0 = pen_x + gb->bx, gy0 = baseline_y + gb->by;
                int dx0 = gx0 < clip_x0 ? clip_x0 : gx0;
                int dy0 = gy0 < clip_y0 ? clip_y0 : gy0;
                int dx1 = gx0 + gb->w > clip_x1 ? clip_x1 : gx0 + gb->w;
                int dy1 = gy0 + gb->h > clip_y1 ? clip_y1 : gy0 + gb->h;
                for (int py = dy0; py < dy1; py++) {
                    const uint8_t *row = gb->bits + (size_t)(py - gy0) * gb->w;
                    uint32_t *out = px + (size_t)py * stride_px;
                    for (int px_ = dx0; px_ < dx1; px_++) {
                        int cov = row[px_ - gx0];
                        if (cov == 0)
                            continue;
                        uint32_t dst = out[px_];
                        if (cov == 255) {
                            out[px_] = (r << 16) | (g << 8) | b;
                            continue;
                        }
                        uint32_t dr = (dst >> 16) & 0xff, dg = (dst >> 8) & 0xff, db = dst & 0xff;
                        uint32_t nr = (r * cov + dr * (255 - cov)) / 255;
                        uint32_t ng = (g * cov + dg * (255 - cov)) / 255;
                        uint32_t nb = (b * cov + db * (255 - cov)) / 255;
                        out[px_] = (nr << 16) | (ng << 8) | nb;
                    }
                }
            }
            pen_x += gb->advance;
        }
        prev_cp = cp;
        have_prev = true;
        i += (size_t)n;
    }
}
