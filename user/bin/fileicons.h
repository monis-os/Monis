/* user/bin/fileicons.h - per-type file icons for Files (WP-274). Original procedural
 * vector artwork on the shared anti-aliased polygon filler: a rounded page with a folded
 * corner, a category colour, a glyph and (for document-like types) an extension chip.
 * To teach Files a new extension add it to a list in FI_MAP below: one line each. */
#ifndef FILEICONS_H
#define FILEICONS_H

#include <gui.h>
#include <string.h>
#include <strings.h>
#include "vecfill.h"

enum { FI_FOLDER, FI_TEXT, FI_PDF, FI_DOC, FI_SHEET, FI_SLIDES, FI_ARCHIVE, FI_IMAGE, FI_AUDIO,
       FI_VIDEO, FI_CODE, FI_EXEC, FI_DISK, FI_FONT, FI_CONFIG, FI_UNKNOWN, FI_COUNT };

/* extension -> category (space separated, lower case). The only place to edit. */
static const struct { int cat; const char *exts; } FI_MAP[] = {
    { FI_TEXT,    "txt md markdown log text" },
    { FI_PDF,     "pdf" },
    { FI_DOC,     "doc docx odt rtf" },
    { FI_SHEET,   "xls xlsx ods csv tsv" },
    { FI_SLIDES,  "ppt pptx odp" },
    { FI_ARCHIVE, "zip tar gz tgz xz bz2 7z rar cpio zst" },
    { FI_IMAGE,   "png jpg jpeg gif webp bmp svg" },
    { FI_AUDIO,   "mp3 wav ogg flac m4a" },
    { FI_VIDEO,   "mp4 mkv webm avi mov" },
    { FI_CODE,    "c h cpp py js ts rs go java sh html css json xml yaml yml asm" },
    { FI_EXEC,    "elf exe appimage" },
    { FI_DISK,    "iso img" },
    { FI_FONT,    "ttf otf" },
    { FI_CONFIG,  "conf ini cfg" },
};

static inline bool fi_ext_in(const char *e, const char *list)
{
    size_t n = strlen(e);
    if (!n)
        return false;
    for (const char *p = list; *p;) {
        const char *sp = strchr(p, ' ');
        size_t l = sp ? (size_t)(sp - p) : strlen(p);
        if (l == n && strncasecmp(p, e, n) == 0)
            return true;
        p += l + (sp ? 1 : 0);
    }
    return false;
}

/* ext = text after the last dot ("" if none) */
static inline int fi_category(const char *ext, bool dir, bool xbit)
{
    if (dir)
        return FI_FOLDER;
    for (unsigned i = 0; i < sizeof FI_MAP / sizeof FI_MAP[0]; i++)
        if (fi_ext_in(ext, FI_MAP[i].exts))
            return FI_MAP[i].cat;
    return xbit ? FI_EXEC : FI_UNKNOWN;
}

static inline uint32_t fi_color(int cat)
{
    switch (cat) {
    case FI_FOLDER:  return 0xF2A93B;
    case FI_TEXT:    return 0x7C8AA5;
    case FI_PDF:     return 0xE5484D;
    case FI_DOC:     return 0x3B76E8;
    case FI_SHEET:   return 0x1FA463;
    case FI_SLIDES:  return 0xF2711C;
    case FI_ARCHIVE: return 0x9B6BDF;
    case FI_IMAGE:   return 0x1AA7C9;
    case FI_AUDIO:   return 0xE8478F;
    case FI_VIDEO:   return 0x7C5CF0;
    case FI_CODE:    return 0x12A58F;
    case FI_EXEC:    return 0x52606D;
    case FI_DISK:    return 0x6B7280;
    case FI_FONT:    return 0xC2552B;
    case FI_CONFIG:  return 0x8A7F72;
    default:         return 0x9AA0AB;
    }
}

/* thick line as a quad */
static inline void fi_seg(struct surface *s, float x0, float y0, float x1, float y1, float w, uint32_t c)
{
    float dx = x1 - x0, dy = y1 - y0, l = sqrtf(dx * dx + dy * dy);
    if (l < 0.01f)
        return;
    float nx = -dy / l * w * 0.5f, ny = dx / l * w * 0.5f;
    float p[8] = { x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny };
    vec_fill_poly(s, p, 4, c);
}

static inline void fi_rect(struct surface *s, float x, float y, float w, float h, uint32_t c)
{
    float p[8] = { x, y, x + w, y, x + w, y + h, x, y + h };
    vec_fill_poly(s, p, 4, c);
}

/* rounded rectangle polygon; corner mask bit0 TL, bit1 TR, bit2 BR, bit3 BL */
static inline void fi_rrect(struct surface *s, float x, float y, float w, float h, float r, int mask, uint32_t c)
{
    float p[VEC_POLY_MAX * 2];
    int n = 0;
    const int seg = 4;
    float cx[4] = { x + r, x + w - r, x + w - r, x + r };
    float cy[4] = { y + r, y + r, y + h - r, y + h - r };
    float sx[4] = { x, x + w, x + w, x };
    float sy[4] = { y, y, y + h, y + h };
    for (int k = 0; k < 4; k++) {
        if (mask & (1 << k)) {
            float a0 = 3.14159265f + (float)k * 1.5707963f;
            for (int i = 0; i <= seg; i++) {
                float a = a0 + 1.5707963f * (float)i / (float)seg;
                p[2 * n] = cx[k] + cosf(a) * r;
                p[2 * n + 1] = cy[k] + sinf(a) * r;
                n++;
            }
        } else {
            p[2 * n] = sx[k];
            p[2 * n + 1] = sy[k];
            n++;
        }
    }
    vec_fill_poly(s, p, n, c);
}

static inline void fi_circle(struct surface *s, float cx, float cy, float r, uint32_t c)
{
    float p[48];
    for (int i = 0; i < 24; i++) {
        float a = 6.2831853f * (float)i / 24.0f;
        p[2 * i] = cx + cosf(a) * r;
        p[2 * i + 1] = cy + sinf(a) * r;
    }
    vec_fill_poly(s, p, 24, c);
}

static inline void fi_folder(struct surface *s, float x, float y, float S)
{
    uint32_t col = fi_color(FI_FOLDER);
    uint32_t dark = rgb_mix(col, 0x000000, 80), light = rgb_mix(col, 0xFFFFFF, 70);
    float w = S * 0.94f, h = S * 0.72f;
    float fx = x + (S - w) / 2, fy = y + (S - h) / 2 + S * 0.05f;
    float r = S * 0.08f;
    /* back plate with the tab */
    float tab[] = { fx, fy + r, fx + r * 0.4f, fy - S * 0.07f, fx + w * 0.38f, fy - S * 0.07f,
                    fx + w * 0.46f, fy + S * 0.035f, fx + w, fy + S * 0.035f, fx + w, fy + h, fx, fy + h };
    vec_fill_poly(s, tab, 7, dark);
    fi_rrect(s, fx, fy - S * 0.01f, w, h, r, 0xF, dark);
    /* a sheet peeking out */
    fi_rect(s, fx + S * 0.07f, fy + S * 0.05f, w - S * 0.14f, S * 0.12f, 0xF4F5F8);
    /* front panel: lighter top edge, body */
    float fh = h * 0.78f, fyy = fy + h - fh;
    fi_rrect(s, fx, fyy, w, fh, r, 0xF, light);
    fi_rrect(s, fx, fyy + S * 0.025f, w, fh - S * 0.025f, r, 0xC, col);
    fi_rect(s, fx + r, fyy + S * 0.025f, w - 2 * r, r, col);
}

static inline void fi_glyph(struct surface *s, int cat, float cx, float cy, float u, uint32_t c, uint32_t bg)
{
    /* u = half extent of the glyph box */
    switch (cat) {
    case FI_TEXT:
    case FI_PDF:
    case FI_DOC:
        for (int i = 0; i < 4; i++) {
            float w = (i == 3) ? u * 1.0f : u * 1.9f;
            if (cat == FI_DOC && i == 0)
                fi_rect(s, cx - u, cy - u * 0.95f, u * 1.2f, u * 0.3f, c);
            else
                fi_rect(s, cx - u, cy - u * 0.95f + (float)i * u * 0.62f, w, u * 0.2f, c);
        }
        break;
    case FI_SHEET:
        for (int r = 0; r < 3; r++)
            for (int k = 0; k < 3; k++)
                fi_rect(s, cx - u + (float)k * u * 0.7f + (k ? 0.0f : 0.0f), cy - u * 0.9f + (float)r * u * 0.68f,
                        u * 0.62f, u * 0.5f, (r == 0) ? c : rgb_mix(bg, c, 150));
        break;
    case FI_SLIDES:
        fi_rrect(s, cx - u, cy - u * 0.9f, u * 2.0f, u * 1.4f, u * 0.2f, 0xF, c);
        fi_rect(s, cx - u * 0.15f, cy + u * 0.5f, u * 0.3f, u * 0.4f, c);
        fi_rect(s, cx - u * 0.6f, cy + u * 0.85f, u * 1.2f, u * 0.18f, c);
        fi_rect(s, cx - u * 0.65f, cy - u * 0.15f, u * 0.3f, u * 0.5f, bg);
        fi_rect(s, cx - u * 0.1f, cy - u * 0.5f, u * 0.3f, u * 0.85f, bg);
        fi_rect(s, cx + u * 0.45f, cy - u * 0.3f, u * 0.3f, u * 0.65f, bg);
        break;
    case FI_ARCHIVE:
        for (int i = 0; i < 5; i++) {
            fi_rect(s, cx - u * 0.18f - ((i & 1) ? u * 0.0f : u * 0.0f), cy - u * 0.95f + (float)i * u * 0.42f, u * 0.36f, u * 0.3f,
                    (i & 1) ? c : rgb_mix(bg, c, 190));
            if (i & 1)
                fi_rect(s, cx - u * 0.55f, cy - u * 0.95f + (float)i * u * 0.42f, u * 0.36f, u * 0.3f, c);
            else
                fi_rect(s, cx + u * 0.19f, cy - u * 0.95f + (float)i * u * 0.42f, u * 0.36f, u * 0.3f, c);
        }
        fi_rrect(s, cx - u * 0.45f, cy + u * 0.78f, u * 0.9f, u * 0.5f, u * 0.2f, 0xF, c);
        break;
    case FI_IMAGE: {
        fi_circle(s, cx + u * 0.5f, cy - u * 0.5f, u * 0.28f, c);
        float m[] = { cx - u * 1.05f, cy + u * 0.95f, cx - u * 0.35f, cy - u * 0.15f, cx + u * 0.05f, cy + u * 0.4f,
                      cx + u * 0.4f, cy + u * 0.0f, cx + u * 1.05f, cy + u * 0.95f };
        vec_fill_poly(s, m, 5, c);
        break;
    }
    case FI_AUDIO: {
        fi_circle(s, cx - u * 0.4f, cy + u * 0.6f, u * 0.4f, c);
        fi_rect(s, cx - u * 0.05f, cy - u * 0.9f, u * 0.2f, u * 1.55f, c);
        float f[] = { cx + u * 0.15f, cy - u * 0.9f, cx + u * 0.8f, cy - u * 0.45f, cx + u * 0.8f, cy - u * 0.1f,
                      cx + u * 0.15f, cy - u * 0.5f };
        vec_fill_poly(s, f, 4, c);
        break;
    }
    case FI_VIDEO: {
        fi_rrect(s, cx - u * 1.0f, cy - u * 0.8f, u * 2.0f, u * 1.6f, u * 0.3f, 0xF, c);
        float t[] = { cx - u * 0.3f, cy - u * 0.45f, cx + u * 0.5f, cy, cx - u * 0.3f, cy + u * 0.45f };
        vec_fill_poly(s, t, 3, bg);
        break;
    }
    case FI_CODE:
        fi_seg(s, cx - u * 0.35f, cy - u * 0.7f, cx - u * 1.0f, cy, u * 0.34f, c);
        fi_seg(s, cx - u * 1.0f, cy, cx - u * 0.35f, cy + u * 0.7f, u * 0.34f, c);
        fi_seg(s, cx + u * 0.35f, cy - u * 0.7f, cx + u * 1.0f, cy, u * 0.34f, c);
        fi_seg(s, cx + u * 1.0f, cy, cx + u * 0.35f, cy + u * 0.7f, u * 0.34f, c);
        fi_seg(s, cx + u * 0.18f, cy - u * 0.85f, cx - u * 0.18f, cy + u * 0.85f, u * 0.26f, c);
        break;
    case FI_EXEC:
        fi_rrect(s, cx - u * 1.0f, cy - u * 0.85f, u * 2.0f, u * 1.7f, u * 0.25f, 0xF, c);
        fi_seg(s, cx - u * 0.6f, cy - u * 0.4f, cx - u * 0.1f, cy, u * 0.26f, bg);
        fi_seg(s, cx - u * 0.1f, cy, cx - u * 0.6f, cy + u * 0.4f, u * 0.26f, bg);
        fi_rect(s, cx + u * 0.1f, cy + u * 0.3f, u * 0.6f, u * 0.2f, bg);
        break;
    case FI_DISK:
        fi_circle(s, cx, cy, u * 1.0f, c);
        fi_circle(s, cx, cy, u * 0.34f, bg);
        fi_circle(s, cx, cy, u * 0.14f, c);
        break;
    case FI_FONT:
        fi_seg(s, cx - u * 0.95f, cy + u * 0.9f, cx - u * 0.3f, cy - u * 0.9f, u * 0.3f, c);
        fi_seg(s, cx - u * 0.3f, cy - u * 0.9f, cx + u * 0.35f, cy + u * 0.9f, u * 0.3f, c);
        fi_rect(s, cx - u * 0.75f, cy + u * 0.2f, u * 1.0f, u * 0.2f, c);
        fi_rect(s, cx + u * 0.5f, cy - u * 0.1f, u * 0.5f, u * 0.2f, c);
        fi_rect(s, cx + u * 0.5f, cy + u * 0.7f, u * 0.5f, u * 0.2f, c);
        break;
    case FI_CONFIG:
        for (int i = 0; i < 3; i++) {
            float yy = cy - u * 0.75f + (float)i * u * 0.75f;
            fi_rect(s, cx - u, yy - u * 0.08f, u * 2.0f, u * 0.16f, rgb_mix(bg, c, 170));
            fi_circle(s, cx + ((i == 1) ? -u * 0.4f : (i == 0 ? u * 0.45f : u * 0.1f)), yy, u * 0.3f, c);
        }
        break;
    default: {   /* unknown: a plain sheet with a short line stack */
        fi_rect(s, cx - u * 0.8f, cy - u * 0.5f, u * 1.6f, u * 0.2f, rgb_mix(bg, c, 190));
        fi_rect(s, cx - u * 0.8f, cy + u * 0.0f, u * 1.6f, u * 0.2f, rgb_mix(bg, c, 190));
        fi_rect(s, cx - u * 0.8f, cy + u * 0.5f, u * 0.9f, u * 0.2f, rgb_mix(bg, c, 190));
        break;
    }
    }
}

/* size = square icon box. ext may be NULL. Chip only when the box is big enough. */
static inline void fi_draw(struct surface *s, int ix, int iy, int size, int cat, const char *ext)
{
    float S = (float)size, x = (float)ix, y = (float)iy;
    if (cat == FI_FOLDER) {
        fi_folder(s, x, y, S);
        return;
    }
    uint32_t col = fi_color(cat);
    const uint32_t page = 0xF3F4F7;
    float pw = S * 0.76f, ph = S * 0.94f;
    float px = x + (S - pw) / 2, py = y + (S - ph) / 2;
    float r = S * 0.09f, f = S * 0.26f;
    /* soft shadow */
    gfx_rrect(s, (int)(px + S * 0.02f), (int)(py + S * 0.04f), (int)pw, (int)ph, (int)r, 0x000000, 80);
    /* page with the folded corner cut out */
    float pts[VEC_POLY_MAX * 2];
    int n = 0;
    const int seg = 4;
    pts[2 * n] = px + r; pts[2 * n + 1] = py; n++;
    pts[2 * n] = px + pw - f; pts[2 * n + 1] = py; n++;
    pts[2 * n] = px + pw; pts[2 * n + 1] = py + f; n++;
    for (int k = 0; k <= seg; k++) {
        float a = 0.0f + 1.5707963f * (float)k / (float)seg;
        pts[2 * n] = px + pw - r + cosf(a) * r; pts[2 * n + 1] = py + ph - r + sinf(a) * r; n++;
    }
    for (int k = 0; k <= seg; k++) {
        float a = 1.5707963f + 1.5707963f * (float)k / (float)seg;
        pts[2 * n] = px + r + cosf(a) * r; pts[2 * n + 1] = py + ph - r + sinf(a) * r; n++;
    }
    for (int k = 0; k <= seg; k++) {
        float a = 3.14159265f + 1.5707963f * (float)k / (float)seg;
        pts[2 * n] = px + r + cosf(a) * r; pts[2 * n + 1] = py + r + sinf(a) * r; n++;
    }
    vec_fill_poly(s, pts, n, page);
    /* category tint on the page edge (thin top band) then the fold */
    float fold[] = { px + pw - f, py, px + pw, py + f, px + pw - f + 0.0f, py + f };
    vec_fill_poly(s, fold, 3, rgb_mix(col, 0xFFFFFF, 90));
    /* glyph */
    bool chip = size >= 36 && ext && ext[0] && cat != FI_EXEC && cat != FI_DISK && cat != FI_CONFIG;
    float gcy = py + ph * (chip ? 0.46f : 0.52f);
    float u = pw * (chip ? 0.25f : 0.28f);
    float gcx = px + pw * 0.5f;
    if (cat == FI_UNKNOWN)
        u = pw * 0.26f;
    fi_glyph(s, cat, gcx, gcy, u, col, page);
    if (chip) {
        char b[6];
        int i = 0;
        for (; ext[i] && i < 4; i++)
            b[i] = (ext[i] >= 'a' && ext[i] <= 'z') ? (char)(ext[i] - 32) : ext[i];
        b[i] = 0;
        int tw = text_width(&font_caps, b);
        int cw = tw + 8, ch = (int)(S * 0.28f);
        if (cw < (int)(S * 0.42f))
            cw = (int)(S * 0.42f);
        int cx0 = (int)(px + pw - (float)cw + S * 0.06f), cy0 = (int)(py + ph - (float)ch * 0.75f);
        fi_rrect(s, (float)cx0, (float)cy0, (float)cw, (float)ch, (float)ch * 0.3f, 0xF, col);
        text_draw_center(s, (struct rect){ cx0, cy0, cw, ch }, &font_caps, b, 0xFFFFFF);
    }
}

#endif
