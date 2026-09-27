/* monis/gfx.h and the NetSurf core headers both define a struct named
 * "rect" with incompatible layouts (Monis: x,y,w,h; NetSurf: x0,y0,x1,y1).
 * Files that need both (plot.c, window.c) include this instead of
 * <monis/gfx.h> directly: it renames Monis's struct tag to "monis_rect"
 * for the duration of the include only (a plain token substitution --
 * gfx.h's own helper names like rect_intersect/rect_contains are distinct
 * whole tokens and are not touched), so "struct rect" keeps meaning
 * NetSurf's rect everywhere in these files, and Monis's is spelled
 * "struct monis_rect". */
#ifndef NSBROWSER_MONIS_SHIM_H
#define NSBROWSER_MONIS_SHIM_H

#define rect monis_rect
#include <monis/gfx.h>
#undef rect

#endif
