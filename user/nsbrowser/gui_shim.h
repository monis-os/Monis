/* Like monis_shim.h, but for window.c which also needs libgui's <gui.h>
 * (win_present_rect, ui_hover, ui_button, ... all take Monis's struct rect
 * too). Wrapping the whole <gui.h> include (which itself pulls in
 * monis/gfx.h) under the rename keeps every Monis-side "struct rect" in
 * both headers consistently renamed to "struct monis_rect", while
 * "struct rect" stays free for NetSurf's incompatible x0/y0/x1/y1 rect
 * throughout window.c. */
#ifndef NSBROWSER_GUI_SHIM_H
#define NSBROWSER_GUI_SHIM_H

#define rect monis_rect
#include <gui.h>
#undef rect

#endif
