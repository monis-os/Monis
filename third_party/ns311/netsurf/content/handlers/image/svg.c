/*
 * Copyright 2007-2008 James Bursa <bursa@users.sourceforge.net>
 *
 * This file is part of NetSurf, http://www.netsurf-browser.org/
 *
 * NetSurf is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; version 2 of the License.
 *
 * NetSurf is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

/**
 * \file
 * implementation of content for image/svg using libsvgtiny.
 */

#include <assert.h>
#include <limits.h>
#include <string.h>
#include <stdlib.h>

#include <svgtiny.h>

#include "utils/messages.h"
#include "utils/utils.h"
#include "utils/nsurl.h"
#include "netsurf/plotters.h"
#include "netsurf/content.h"
#include "content/content_protected.h"
#include "content/content_factory.h"

#include "image/svg.h"

#include <ctype.h>
#include <stdio.h>

typedef struct svg_content {
	struct content base;

	struct svgtiny_diagram *diagram;

	int current_width;
	int current_height;
} svg_content;



static nserror svg_create_svg_data(svg_content *c)
{
	c->diagram = svgtiny_create();
	if (c->diagram == NULL)
		goto no_memory;

	c->current_width = INT_MAX;
	c->current_height = INT_MAX;

	return NSERROR_OK;

no_memory:
	content_broadcast_error(&c->base, NSERROR_NOMEM, NULL);
	return NSERROR_NOMEM;
}


/**
 * Create a CONTENT_SVG.
 */

static nserror svg_create(const content_handler *handler,
		lwc_string *imime_type, const struct http_parameter *params,
		struct llcache_handle *llcache, const char *fallback_charset,
		bool quirks, struct content **c)
{
	svg_content *svg;
	nserror error;

	svg = calloc(1, sizeof(svg_content));
	if (svg == NULL)
		return NSERROR_NOMEM;

	error = content__init(&svg->base, handler, imime_type, params,
			llcache, fallback_charset, quirks);
	if (error != NSERROR_OK) {
		free(svg);
		return error;
	}

	error = svg_create_svg_data(svg);
	if (error != NSERROR_OK) {
		free(svg);
		return error;
	}

	*c = (struct content *) svg;

	return NSERROR_OK;
}



/* Monis: a light scan of the root <svg ...> element's own attribute text,
 * without going through libsvgtiny/libdom. Finds the first "<svg" tag start
 * and returns a pointer to its ">" (or NULL if not found within the data). */
static const char *svg_find_root(const uint8_t *data, size_t size)
{
	for (size_t i = 0; i + 4 <= size; i++) {
		if (data[i] == '<' && data[i + 1] == 's' && data[i + 2] == 'v' &&
				data[i + 3] == 'g' &&
				(i + 4 == size || isspace(data[i + 4]) ||
				 data[i + 4] == '>' || data[i + 4] == '/')) {
			/* scan forward to the closing '>' of this tag, skipping quoted
			 * attribute values so a '>' inside one isn't mistaken for it */
			size_t j = i + 4;
			char q = 0;
			for (; j < size; j++) {
				if (q) {
					if ((char)data[j] == q)
						q = 0;
				} else if (data[j] == '"' || data[j] == '\'') {
					q = (char)data[j];
				} else if (data[j] == '>') {
					return (const char *)data + i;
				}
			}
			return NULL;
		}
	}
	return NULL;
}

/* Monis: pulls attribute "name" out of the root <svg> tag text (as returned
 * by svg_find_root), copying its value into out. Returns false if absent. */
static bool svg_root_attr(const char *tag, const char *name, char *out, size_t outsz)
{
	size_t namelen = strlen(name);
	for (const char *p = tag; *p && *p != '>'; p++) {
		bool boundary = p == tag || (!isalnum((unsigned char)p[-1]) &&
				p[-1] != '-' && p[-1] != '_');
		if (boundary && strncmp(p, name, namelen) == 0 &&
				!isalnum((unsigned char)p[namelen]) && p[namelen] != '-') {
			const char *a = p + namelen;
			while (isspace((unsigned char)*a))
				a++;
			if (*a != '=')
				continue;
			a++;
			while (isspace((unsigned char)*a))
				a++;
			char q = 0;
			if (*a == '"' || *a == '\'') {
				q = *a;
				a++;
			}
			size_t n = 0;
			while (*a && *a != '>' && (q ? *a != q : !isspace((unsigned char)*a)) &&
					n + 1 < outsz) {
				out[n++] = *a++;
			}
			out[n] = 0;
			return n > 0;
		}
	}
	return false;
}

/**
 * Convert a CONTENT_SVG for display.
 */

static bool svg_convert(struct content *c)
{
	svg_content *svg = (svg_content *) c;
	const uint8_t *source_data;
	size_t source_size;

	/* Monis: give the SVG a real intrinsic size as soon as it is parsed,
	 * instead of leaving c->width/c->height at 0 until the containing
	 * HTML box happens to call svg_reformat() with the box's laid-out
	 * size. box_construct/layout use content_get_width()/get_height()
	 * (i.e. c->width/c->height) to compute an <img>'s box size *before*
	 * that later reformat ever runs -- e.g. when only "width" is given
	 * and the height must be derived from the aspect ratio, or when
	 * neither is given. Left at 0 (as upstream leaves them until the
	 * first real reformat), the box collapses to zero area and is never
	 * drawn at all. Parse once here with the CSS default replaced-element
	 * viewport (300x150) so svgtiny_parse's viewBox-derived / percentage
	 * dimensions come out sane; a later svg_reformat() with the box's
	 * real size still re-parses and corrects it. */
	source_data = content__get_source_data(c, &source_size);
	svgtiny_parse(svg->diagram,
		      (const char *)source_data,
		      source_size,
		      nsurl_access(content_get_url(c)),
		      300, 150);
	svg->current_width = 300;
	svg->current_height = 150;
	c->width = svg->diagram->width;
	c->height = svg->diagram->height;

	/* Monis: svgtiny_parse() falls back to the 300x150 default viewport
	 * when the root <svg> has neither a width nor a height attribute,
	 * discarding any aspect ratio implied by its viewBox. Recover that
	 * aspect ratio with a light scan of the root element's own attribute
	 * text so an <img> without explicit dimensions isn't squeezed into
	 * the default viewport's 2:1 ratio. */
	const char *root = svg_find_root(source_data, source_size);
	if (root) {
		char wbuf[32], hbuf[32], vbuf[128];
		bool has_w = svg_root_attr(root, "width", wbuf, sizeof wbuf);
		bool has_h = svg_root_attr(root, "height", hbuf, sizeof hbuf);
		if (!has_w && !has_h && svg_root_attr(root, "viewBox", vbuf, sizeof vbuf)) {
			float minx, miny, vw, vh;
			if (sscanf(vbuf, "%f %f %f %f", &minx, &miny, &vw, &vh) == 4 &&
					vw > 0 && vh > 0) {
				c->width = 300;
				c->height = (int)(300.0f * vh / vw + 0.5f);
			}
		}
	}

	/*c->title = malloc(100);
	if (c->title)
		snprintf(c->title, 100, messages_get("svgTitle"),
				width, height, c->source_size);*/
	//c->size += ?;
	content_set_ready(c);
	content_set_done(c);
	/* Done: update status bar */
	content_set_status(c, "");

	return true;
}

/**
 * Reformat a CONTENT_SVG.
 */

static void svg_reformat(struct content *c, int width, int height)
{
	svg_content *svg = (svg_content *) c;
	const uint8_t *source_data;
	size_t source_size;

	assert(svg->diagram);

	/* Monis: a request to reformat to 0x0 carries no useful information
	 * (it happens when the caller -- html_object.c's CONTENT_MSG_READY
	 * handler -- hasn't finished computing the containing box's size
	 * yet) and would otherwise clobber the sane intrinsic size svg_convert()
	 * already established. Ignore it rather than re-parsing to nothing. */
	if (width <= 0 && height <= 0)
		return;

	/* Avoid reformats to same width/height as we already reformatted to */
	if (width != svg->current_width || height != svg->current_height) {
		source_data = content__get_source_data(c, &source_size);

		svgtiny_parse(svg->diagram,
			      (const char *)source_data,
			      source_size,
			      nsurl_access(content_get_url(c)),
			      width,
			      height);

		svg->current_width = width;
		svg->current_height = height;
	}

	c->width = svg->diagram->width;
	c->height = svg->diagram->height;
}


/**
 * Redraw a CONTENT_SVG.
 */

static bool
svg_redraw_internal(struct content *c,
		    int x,
		    int y,
		    int width,
		    int height,
		    const struct rect *clip,
		    const struct redraw_context *ctx,
		    float scale,
		    colour background_colour)
{
	svg_content *svg = (svg_content *) c;
	float transform[6];
	struct svgtiny_diagram *diagram = svg->diagram;
	int px, py;
	unsigned int i;
	plot_font_style_t fstyle = *plot_style_font;
	plot_style_t pstyle;
	nserror res;

	assert(diagram);

	/* Monis: c->width/c->height reflect whatever size the diagram was
	 * last parsed at, which may still be svg_convert()'s provisional
	 * 300x150 default (or, transiently, stale) rather than the actual
	 * on-screen box size we're asked to draw at here. Re-reformat to the
	 * real redraw size first (svg_reformat() no-ops if it's unchanged),
	 * so the transform below is always built from the right dimensions
	 * and never divides by zero. */
	if (width > 0 && height > 0)
		svg_reformat(c, width, height);

	if (c->width <= 0 || c->height <= 0)
		return true;

	transform[0] = (float) width / (float) c->width;
	transform[1] = 0;
	transform[2] = 0;
	transform[3] = (float) height / (float) c->height;
	transform[4] = x;
	transform[5] = y;

#define BGR(c) ((c) == svgtiny_TRANSPARENT ? NS_TRANSPARENT :		\
		((svgtiny_RED((c))) |					\
		 (svgtiny_GREEN((c)) << 8) |				\
		 (svgtiny_BLUE((c)) << 16)))

	for (i = 0; i != diagram->shape_count; i++) {
		if (diagram->shape[i].path) {
			/* Monis: fill/stroke type were left uninitialised; our plotter checks them */
			pstyle.stroke_type = (diagram->shape[i].stroke ==
					svgtiny_TRANSPARENT) ?
					PLOT_OP_TYPE_NONE : PLOT_OP_TYPE_SOLID;
			pstyle.stroke_width = plot_style_int_to_fixed(
					diagram->shape[i].stroke_width);
			pstyle.stroke_colour = BGR(diagram->shape[i].stroke);
			pstyle.fill_type = (diagram->shape[i].fill ==
					svgtiny_TRANSPARENT) ?
					PLOT_OP_TYPE_NONE : PLOT_OP_TYPE_SOLID;
			pstyle.fill_colour = BGR(diagram->shape[i].fill);
			res = ctx->plot->path(ctx,
					&pstyle,
					diagram->shape[i].path,
					diagram->shape[i].path_length,
					transform);
			if (res != NSERROR_OK) {
				return false;
			}

		} else if (diagram->shape[i].text) {
			px = transform[0] * diagram->shape[i].text_x +
				transform[2] * diagram->shape[i].text_y +
				transform[4];
			py = transform[1] * diagram->shape[i].text_x +
				transform[3] * diagram->shape[i].text_y +
				transform[5];

			fstyle.background = 0xffffff;
			fstyle.foreground = 0x000000;
			fstyle.size = (8 * PLOT_STYLE_SCALE) * scale;

			res = ctx->plot->text(ctx,
					      &fstyle,
					      px, py,
					      diagram->shape[i].text,
					      strlen(diagram->shape[i].text));
			if (res != NSERROR_OK) {
				return false;
			}
		}
	}

#undef BGR

	return true;
}


/**
 * Redraw a CONTENT_SVG.
 */

static bool svg_redraw(struct content *c, struct content_redraw_data *data,
		const struct rect *clip, const struct redraw_context *ctx)
{
	int x = data->x;
	int y = data->y;

	if ((data->width <= 0) && (data->height <= 0)) {
		/* No point trying to plot SVG if it does not occupy a valid
		 * area */
		return true;
	}

	if ((data->repeat_x == false) && (data->repeat_y == false)) {
		/* Simple case: SVG is not tiled */
		return svg_redraw_internal(c, x, y,
				data->width, data->height,
				clip, ctx, data->scale,
				data->background_colour);
	} else {
		/* Tiled redraw required.  SVG repeats to extents of clip
		 * rectangle, in x, y or both directions */
		int x0, y0, x1, y1;

		/* Find the redraw boundaries to loop within */
		x0 = x;
		if (data->repeat_x) {
			for (; x0 > clip->x0; x0 -= data->width);
			x1 = clip->x1;
		} else {
			x1 = x + 1;
		}
		y0 = y;
		if (data->repeat_y) {
			for (; y0 > clip->y0; y0 -= data->height);
			y1 = clip->y1;
		} else {
			y1 = y + 1;
		}

		/* Repeatedly plot the SVG across the area */
		for (y = y0; y < y1; y += data->height) {
			for (x = x0; x < x1; x += data->width) {
				if (!svg_redraw_internal(c, x, y,
						data->width, data->height,
						clip, ctx, data->scale,
						data->background_colour)) {
					return false;
				}
			}
		}
	}

	return true;
}


/**
 * Destroy a CONTENT_SVG and free all resources it owns.
 */

static void svg_destroy(struct content *c)
{
	svg_content *svg = (svg_content *) c;

	if (svg->diagram != NULL)
		svgtiny_free(svg->diagram);
}


static nserror svg_clone(const struct content *old, struct content **newc)
{
	svg_content *svg;
	nserror error;

	svg = calloc(1, sizeof(svg_content));
	if (svg == NULL)
		return NSERROR_NOMEM;

	error = content__clone(old, &svg->base);
	if (error != NSERROR_OK) {
		content_destroy(&svg->base);
		return error;
	}

	/* Simply replay create/convert */
	error = svg_create_svg_data(svg);
	if (error != NSERROR_OK) {
		content_destroy(&svg->base);
		return error;
	}

	if (old->status == CONTENT_STATUS_READY ||
			old->status == CONTENT_STATUS_DONE) {
		if (svg_convert(&svg->base) == false) {
			content_destroy(&svg->base);
			return NSERROR_CLONE_FAILED;
		}
	}

	*newc = (struct content *) svg;

	return NSERROR_OK;
}

static content_type svg_content_type(void)
{
	return CONTENT_IMAGE;
}

static const content_handler svg_content_handler = {
	.create = svg_create,
	.data_complete = svg_convert,
	.reformat = svg_reformat,
	.destroy = svg_destroy,
	.redraw = svg_redraw,
	.clone = svg_clone,
	.type = svg_content_type,
	.no_share = true
};

static const char *svg_types[] = {
	"image/svg",
	"image/svg+xml"
};


CONTENT_FACTORY_REGISTER_TYPES(svg, svg_types, svg_content_handler);
