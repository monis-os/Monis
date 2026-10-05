/* Monis "Rail" design language tokens: the single source of truth for the
 * colours, radii, type sizes and shadow parameters the compositor
 * (kernel/gui/gui.c) and libgui draw with. See docs/design/rail.md.
 * 0x00RRGGBB unless noted. Dark theme is the only look for now. */
#ifndef MONIS_THEME_H
#define MONIS_THEME_H

/* ---- surfaces (bg.base / surface.rail / surface.window / surface.raised /
 * surface.overlay) ---- */
#define THEME_BG_BASE        0x0E0F11   /* wallpaper base, lock screen */
#define THEME_SURFACE_RAIL   0x16171A   /* the rail, sheets attached to it */
#define THEME_SURFACE_WINDOW 0x1B1C20   /* window body + top region: one surface */
#define THEME_SURFACE_RAISED 0x23252A   /* controls, fields, list hover, command bar results */
#define THEME_SURFACE_OVERLAY 0x1F2024  /* command bar, toasts, popovers */
#define THEME_SURFACE_OVERLAY_A 245     /* @ 96% */

/* ---- lines / text ---- */
#define THEME_LINE           0x2A2C32   /* 1px separators / window outline */
#define THEME_TEXT_HI        0xECEDEF   /* focused titles, headings */
#define THEME_TEXT           0xC9CBD0   /* body */
#define THEME_TEXT_DIM       0x8C8F97   /* secondary, unfocused titles, idle glyphs */
#define THEME_TEXT_FAINT     0x5C5F67   /* hints, placeholders, window dots */

/* ---- accent: the one brand colour ---- */
#define THEME_ACCENT         0xF5A524
#define THEME_ACCENT_HOVER   0xFFB84D
#define THEME_ACCENT_PRESSED 0xD98B10
#define THEME_ACCENT_INK     0x1A1204   /* text on accent */
#define THEME_ACCENT_SOFT_A  36         /* accent @ ~14%, selection bg / focus halos */

#define THEME_DANGER         0xF2706B
#define THEME_OK             0x4ADE80
#define THEME_INFO           0x60A5FA

/* ---- per-app accent: the 3px top edge of that app's windows + toast edge ---- */
#define ACCENT_TERMINAL      0xA3E635
#define ACCENT_BROWSER       0x60A5FA
#define ACCENT_FILES         0xF5A524
#define ACCENT_NOTES         0xF472F6
#define ACCENT_NOTES_PINK    0xF472B6
#define ACCENT_CALC          0xA78BFA
#define ACCENT_MONITOR       0x34D399
#define ACCENT_SETTINGS      0x94A3B8
#define ACCENT_SNAKE         0xFB923C
#define ACCENT_INFO          0xF5A524
#define ACCENT_GAMES_MINES   0xF2706B
#define ACCENT_GAMES_CARDS   0x4ADE80
#define ACCENT_GAMES_2048    0xF5A524

/* ---- radii ---- */
#define THEME_RADIUS_WINDOW  12
#define THEME_RADIUS_CMDBAR  12
#define THEME_RADIUS_CONTROL 8
#define THEME_RADIUS_ROW     8
#define THEME_RADIUS_PILL    999

/* legacy short names still used by a few call sites migrating over */
#define THEME_RADIUS_PANEL   THEME_RADIUS_CMDBAR
#define THEME_RADIUS_DOCK    THEME_RADIUS_CONTROL

/* ---- elevation (shadows): focused / unfocused window, popovers ---- */
#define THEME_SHADOW_SIZE_FOCUS  32
#define THEME_SHADOW_ALPHA_FOCUS 115   /* ~45% black */
#define THEME_SHADOW_SIZE_BLUR   20
#define THEME_SHADOW_ALPHA_BLUR  64    /* ~25% black */
#define THEME_SHADOW_SIZE_POPOVER 28
#define THEME_SHADOW_ALPHA_POPOVER 102 /* ~40% black */
#define THEME_SHADOW_YOFF        6
#define THEME_SHADOW_SIZE        THEME_SHADOW_SIZE_BLUR   /* legacy alias */

/* ---- spacing (4px unit) ---- */
#define THEME_SPACE_1  4
#define THEME_SPACE_2  8
#define THEME_SPACE_3  12
#define THEME_SPACE_4  16
#define THEME_SPACE_6  24

/* ---- type sizes (Inter unless noted; JetBrains Mono for rail time/numbers,
 * terminal, code) ---- */
#define THEME_TYPE_CAPS      11   /* window titles / section labels, tracking +1.5 */
#define THEME_TYPE_BODY      13
#define THEME_TYPE_EMPHASIS  15
#define THEME_TYPE_SECTION   20
#define THEME_TYPE_DISPLAY   28
#define THEME_TYPE_CLOCK     72   /* lock clock, Inter Light */

/* ---- the rail ---- */
#define THEME_RAIL_W         56    /* >= 900px screen height */
#define THEME_RAIL_W_SMALL   52    /* below 900px */
#define THEME_RAIL_MARK      28    /* Monis mark size at the top of the rail */
#define THEME_RAIL_ICON      40    /* pinned app glyph button size */
#define THEME_RAIL_ICON_R    8
#define THEME_RAIL_GAP       4
#define THEME_RAIL_RUN_W     3
#define THEME_RAIL_RUN_H     18

/* ---- command bar ---- */
#define THEME_CMDBAR_W       600
#define THEME_CMDBAR_H       48
#define THEME_CMDBAR_TOP_PCT 18    /* centred horizontally, 18% from the top */
#define THEME_CMDBAR_ROW_H   40
#define THEME_CMDBAR_MAX_ROWS 8

/* ---- windows ---- */
#define THEME_WIN_TOP_H      34    /* the drag handle / title region, part of the surface */
#define THEME_WIN_ACCENT_EDGE 3    /* app-accent top edge */
#define THEME_WIN_DOT        8     /* the three idle dots */
#define THEME_WIN_BTN        24    /* glyph button size on hover of the top region */

#endif
