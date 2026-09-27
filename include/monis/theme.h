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
#define THEME_BG_TITLE_FOCUS 0x1F2023   /* window chrome (titlebar): same for focused/unfocused */
#define THEME_BG_TITLE_BLUR  0x1F2023
#define THEME_BG_PANEL       0x1E2027   /* start menu / popovers */
#define THEME_BG_TERM        0x16181D   /* terminal background */
#define THEME_BG_DOCK        0x14151A   /* dock/tray tint colour, blended over blur */
#define THEME_DOCK_TINT_A    166        /* ~65% opacity tint over the blurred wallpaper */

/* ---- edges / borders ---- */
#define THEME_EDGE_FOCUS     0x4A505E
#define THEME_EDGE_BLUR      0x30333B
#define THEME_EDGE_PANEL     0x3A3F4B
#define THEME_EDGE_WINDOW    0xFFFFFF   /* 1px window border: white at ~8% */
#define THEME_EDGE_WINDOW_A  20

/* ---- text ---- */
#define THEME_TEXT           0xEEF1F6
#define THEME_TEXT_DIM       0x98A1B0
#define THEME_TITLE_TEXT_FOCUS 0xE8E8EC
#define THEME_TITLE_TEXT_BLUR  0x8A8A93

/* ---- state colours ---- */
#define THEME_HOVER          0x363943
#define THEME_HOVER_A        20         /* white @ ~8%, caption button hover (min/max) */
#define THEME_CLOSE_HOT      0xE81123

/* ---- radii ---- */
#define THEME_RADIUS_WINDOW  10
#define THEME_RADIUS_CONTROL 6
#define THEME_RADIUS_PANEL   14
#define THEME_RADIUS_DOCK    16

/* ---- shadows: cached 9-slice, focused windows cast a stronger shadow ---- */
#define THEME_SHADOW_SIZE        14
#define THEME_SHADOW_ALPHA       95
#define THEME_SHADOW_SIZE_FOCUS  24
#define THEME_SHADOW_SIZE_BLUR   16
#define THEME_SHADOW_ALPHA_FOCUS 102     /* ~40% black */
#define THEME_SHADOW_ALPHA_BLUR  60
#define THEME_SHADOW_YOFF        6

/* ---- dock / tray geometry ---- */
#define THEME_DOCK_H         60    /* floating dock/tray bar height */
#define THEME_DOCK_MARGIN    10    /* gap above the bottom edge */
#define THEME_DOCK_SIDE      10    /* side gap used by the tray */
#define THEME_DOCK_ICON      44    /* app icon size inside the dock */
#define THEME_DOCK_GAP       8     /* gap between dock icons */

#endif
