#include <stdbool.h>
#include "utils/errors.h"
/* gui_layout_table: measure/position/split text using scalable TrueType
 * fonts (user/libgui/ttf.c) instead of the desktop's pre-rendered bitmap
 * fonts -- this is what fixed sizes above 15px mapping to bold heading
 * faces (Wikipedia body text rendering bold).
 *
 * Face selection: 10 DejaVu files installed at /usr/share/fonts/ give us
 * Sans/Serif/Mono x {regular, bold, italic, bold-italic} (Mono has no
 * italic/bold-italic face; italic mono falls back to regular/bold mono).
 * fstyle->families (a NULL-terminated lwc_string* array) is scanned first:
 * a name containing serif/times/georgia/garamond/cambria/palatino selects
 * Serif; mono/courier/consolas/menlo selects Mono; anything else, and the
 * generic PLOT_FONT_FAMILY_* when families is NULL/empty, selects Sans
 * (PLOT_FONT_FAMILY_SERIF/MONOSPACE still steer the generic fallback).
 * weight >= 600 is bold; FONTF_ITALIC/FONTF_OBLIQUE is italic.
 *
 * px = size(pt, PLOT_STYLE_SCALE fixed point) * 96/72, rounded, minimum 6.
 */
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <ttf.h>
#include "netsurf/plot_style.h"
#include "monis_shim.h"
#include "netsurf/layout.h"
#include "libwapcaplet/libwapcaplet.h"

#define FONT_DIR "/usr/share/fonts/"

enum face_family { FAM_SANS, FAM_SERIF, FAM_MONO };
enum face_style { STY_REGULAR, STY_BOLD, STY_ITALIC, STY_BOLD_ITALIC };

static const char *face_path(enum face_family fam, enum face_style sty)
{
    switch (fam) {
    case FAM_SERIF:
        switch (sty) {
        case STY_BOLD:        return FONT_DIR "DejaVuSerif-Bold.ttf";
        case STY_ITALIC:      return FONT_DIR "DejaVuSerif-Italic.ttf";
        case STY_BOLD_ITALIC: return FONT_DIR "DejaVuSerif-BoldItalic.ttf";
        default:              return FONT_DIR "DejaVuSerif.ttf";
        }
    case FAM_MONO:
        /* no italic/bold-italic mono face shipped; fold into bold/regular */
        return (sty == STY_BOLD || sty == STY_BOLD_ITALIC)
            ? FONT_DIR "DejaVuSansMono-Bold.ttf"
            : FONT_DIR "DejaVuSansMono.ttf";
    case FAM_SANS:
    default:
        switch (sty) {
        case STY_BOLD:        return FONT_DIR "DejaVuSans-Bold.ttf";
        case STY_ITALIC:      return FONT_DIR "DejaVuSans-Oblique.ttf";
        case STY_BOLD_ITALIC: return FONT_DIR "DejaVuSans-BoldOblique.ttf";
        default:              return FONT_DIR "DejaVuSans.ttf";
        }
    }
}

/* One face pointer per (family, style); opened lazily, cached forever by
 * ttf_open() itself, so this cache just avoids re-deriving the path. */
static struct ttf_face *g_faces[3][4];

static struct ttf_face *pick_face(enum face_family fam, enum face_style sty)
{
    if (!g_faces[fam][sty])
        g_faces[fam][sty] = ttf_open(face_path(fam, sty));
    return g_faces[fam][sty];
}

static bool name_matches(const char *name, size_t len, const char *const *list)
{
    for (int i = 0; list[i]; i++) {
        size_t n = strlen(list[i]);
        if (len < n)
            continue;
        for (size_t off = 0; off + n <= len; off++) {
            if (strncasecmp(name + off, list[i], n) == 0)
                return true;
        }
    }
    return false;
}

static enum face_family pick_family(const plot_font_style_t *fstyle)
{
    static const char *serif_names[] = { "serif", "times", "georgia", "garamond", "cambria", "palatino", NULL };
    static const char *mono_names[]  = { "mono", "courier", "consolas", "menlo", NULL };

    if (fstyle->families) {
        for (lwc_string * const *p = fstyle->families; *p; p++) {
            const char *data = lwc_string_data(*p);
            size_t len = lwc_string_length(*p);
            if (name_matches(data, len, serif_names))
                return FAM_SERIF;
            if (name_matches(data, len, mono_names))
                return FAM_MONO;
        }
    }
    if (fstyle->family == PLOT_FONT_FAMILY_SERIF)
        return FAM_SERIF;
    if (fstyle->family == PLOT_FONT_FAMILY_MONOSPACE)
        return FAM_MONO;
    return FAM_SANS;
}

static int css_px(const plot_font_style_t *fstyle)
{
    /* fstyle->size is pt in PLOT_STYLE_SCALE fixed point; px = pt*96/72,
     * rounded to the nearest integer. */
    int64_t num = (int64_t)fstyle->size * 96 + 36 * PLOT_STYLE_SCALE;
    int px = (int)(num / (72 * PLOT_STYLE_SCALE));
    if (px < 6)
        px = 6;
    return px;
}

/* Resolves an NetSurf font style to a cached, rasterized ttf_font. Used
 * by plot.c's text plotter as well as this file. */
struct ttf_font *ns_font_for(const plot_font_style_t *fstyle)
{
    enum face_family fam = pick_family(fstyle);
    bool bold = fstyle->weight >= 600;
    bool italic = (fstyle->flags & (FONTF_ITALIC | FONTF_OBLIQUE)) != 0;
    enum face_style sty = bold ? (italic ? STY_BOLD_ITALIC : STY_BOLD)
                                : (italic ? STY_ITALIC : STY_REGULAR);

    struct ttf_face *face = pick_face(fam, sty);
    if (!face && sty != STY_REGULAR)
        face = pick_face(fam, STY_REGULAR);
    if (!face && fam != FAM_SANS)
        face = pick_face(FAM_SANS, STY_REGULAR);
    if (!face)
        return NULL;

    return ttf_size(face, css_px(fstyle));
}

static nserror ns_font_width(const plot_font_style_t *fstyle,
                              const char *string, size_t length, int *width)
{
    struct ttf_font *f = ns_font_for(fstyle);
    *width = ttf_width(f, string, length);
    return NSERROR_OK;
}

/* offset nearest to x, matching NetSurf frontends' font_internal.c
 * position() semantics: whichever of the widths straddling x is closer. */
static nserror ns_font_position(const plot_font_style_t *fstyle,
                                 const char *string, size_t length,
                                 int x, size_t *char_offset, int *actual_x)
{
    struct ttf_font *f = ns_font_for(fstyle);
    size_t i = 0;
    int prev_x = 0;

    while (i < length) {
        uint32_t cp;
        int n = utf8_next(string + i, (int)(length - i), &cp);
        int w = ttf_width(f, string, i + (size_t)n);
        if (w > x) {
            if (x - prev_x <= w - x) {
                *char_offset = i;
                *actual_x = prev_x;
            } else {
                *char_offset = i + (size_t)n;
                *actual_x = w;
            }
            return NSERROR_OK;
        }
        prev_x = w;
        i += (size_t)n;
    }
    *char_offset = length;
    *actual_x = prev_x;
    return NSERROR_OK;
}

/* break at the last space before x, or the first space after it if
 * nothing fits, matching NetSurf frontends' font_internal.c split(). */
static nserror ns_font_split(const plot_font_style_t *fstyle,
                              const char *string, size_t length,
                              int x, size_t *char_offset, int *actual_x)
{
    struct ttf_font *f = ns_font_for(fstyle);
    size_t i = 0;
    size_t last_space_idx = 0;
    int last_space_x = 0;
    int w = 0;

    while (i < length) {
        uint32_t cp;
        int n = utf8_next(string + i, (int)(length - i), &cp);

        if (string[i] == ' ') {
            last_space_idx = i;
            last_space_x = w;
        }

        w = ttf_width(f, string, i + (size_t)n);

        if (w > x && last_space_idx != 0) {
            *actual_x = last_space_x;
            *char_offset = last_space_idx;
            return NSERROR_OK;
        }
        i += (size_t)n;
    }
    *char_offset = length;
    *actual_x = w;
    return NSERROR_OK;
}

struct gui_layout_table ns_layout_table = {
    .width = ns_font_width,
    .position = ns_font_position,
    .split = ns_font_split,
};
