/* Monis desktop theme tokens: one place for the colours, radii and shadow
 * parameters the compositor (kernel/gui/gui.c) draws with. Dark theme is
 * the default and only look for now. 0x00RRGGBB unless noted. */
#ifndef MONIS_THEME_H
#define MONIS_THEME_H

/* ---- accent (modern blue) ---- */
#define THEME_ACCENT         0x3B82F6   /* default */
#define THEME_ACCENT_HOVER   0x60A5FA   /* lighter, for hover states */
#define THEME_ACCENT_PRESSED 0x2563EB   /* darker, for pressed states */

/* ---- surfaces ---- */
#define THEME_BG_TITLE_FOCUS 0x2B2E36   /* focused window titlebar */
#define THEME_BG_TITLE_BLUR  0x222429   /* unfocused window titlebar */
#define THEME_BG_PANEL       0x1E2027   /* start menu / popovers */
#define THEME_BG_TERM        0x16181D   /* terminal background */
#define THEME_BG_DOCK        0x14151A   /* dock tint colour, blended over blur */
#define THEME_DOCK_TINT_A    178        /* ~70% opacity tint over the blurred wallpaper */

/* ---- edges / borders ---- */
#define THEME_EDGE_FOCUS     0x4A505E
#define THEME_EDGE_BLUR      0x30333B
#define THEME_EDGE_PANEL     0x3A3F4B

/* ---- text ---- */
#define THEME_TEXT           0xEEF1F6
#define THEME_TEXT_DIM       0x98A1B0

/* ---- state colours ---- */
#define THEME_HOVER          0x363943
#define THEME_CLOSE_HOT      0xE5484D

/* ---- radii ---- */
#define THEME_RADIUS_WINDOW  10
#define THEME_RADIUS_CONTROL 6
#define THEME_RADIUS_PANEL   14

/* ---- shadows ---- */
#define THEME_SHADOW_SIZE    14
#define THEME_SHADOW_ALPHA   95

/* ---- dock geometry ---- */
#define THEME_DOCK_H         56    /* floating dock bar height */
#define THEME_DOCK_MARGIN    8     /* gap above the bottom edge, and side gap */
#define THEME_DOCK_ICON      40    /* app icon size inside the dock */

#endif
