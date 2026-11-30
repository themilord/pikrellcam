/* PiKrellCam - annotation text drawn into the video frames (see annotate.h)
|
|  This file is part of PiKrellCam (GPL-3.0-or-later).
*/
#include <stdlib.h>
#include <string.h>

#include "annotate.h"
#include "glcd-fonts.h"

#define DEFAULT_TEXT_HEIGHT	32
#define PAD_X				4		/* box margin around the text, in text pixels */
#define PAD_Y				2

static const GlcdFont *font = &font_12x24;

static int
text_height(const AnnotateStyle *style)
	{
	return style->text_height > 0 ? style->text_height : DEFAULT_TEXT_HEIGHT;
	}

/* Width of one character cell at this text height. */
static int
cell_width(int th)
	{
	int w = (font->char_width * th + font->char_height / 2) / font->char_height;

	return w > 0 ? w : 1;
	}

int
annotate_style_background(AnnotateStyle *style, const char *color)
	{
	const char		*s = color;
	char			*end;
	unsigned long	rgb;
	int				r, g, b, y, u, v;

	style->background = 0;
	if (!s || !strcmp(s, "none"))
		return 0;
	if (*s == '#')
		++s;
	rgb = strtoul(s, &end, 16);
	if (end == s || *end != '\0' || end - s != 6)
		return -1;
	r = (rgb >> 16) & 0xff;
	g = (rgb >> 8) & 0xff;
	b = rgb & 0xff;

	/* BT.601 full range, as mmalcam.c did for the firmware */
	y = (int) (r * 0.299 + g * 0.587 + b * 0.114 + 0.5);
	u = (int) (r * -0.168736 + g * -0.331264 + b * 0.500 + 128.5);
	v = (int) (r * 0.500 + g * -0.418688 + b * -0.081312 + 128.5);
	style->bg_y = (uint8_t) (y < 0 ? 0 : y > 255 ? 255 : y);
	style->bg_u = (uint8_t) (u < 0 ? 0 : u > 255 ? 255 : u);
	style->bg_v = (uint8_t) (v < 0 ? 0 : v > 255 ? 255 : v);
	style->background = 1;
	return 0;
	}

void
annotate_box_size(const char *text, const AnnotateStyle *style, int *width, int *height)
	{
	int th = text_height(style);
	int n = text ? (int) strlen(text) : 0;
	int pad_x = PAD_X * th / font->char_height, pad_y = PAD_Y * th / font->char_height;

	*width = n ? n * cell_width(th) + 2 * pad_x : 0;
	*height = n ? th + 2 * pad_y : 0;
	}

/* Is pixel (sx, sy) of the unscaled glyph c set? */
static int
glyph_bit(unsigned char c, int sx, int sy)
	{
	int bytes_per_row = 1 + (font->char_width - 1) / 8;
	const unsigned char *row;

	if (c < font->first_char || c >= font->first_char + font->n_chars)
		c = '?';
	row = font->bitmap + ((c - font->first_char) * font->char_height + sy) * bytes_per_row;
	return (row[sx / 8] >> (7 - sx % 8)) & 1;
	}

static void
fill_box(I420Image *img, const AnnotateStyle *st, int x0, int y0, int x1, int y1)
	{
	int x, y;

	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > img->width) x1 = img->width;
	if (y1 > img->height) y1 = img->height;
	if (x0 >= x1 || y0 >= y1)
		return;
	for (y = y0; y < y1; ++y)
		memset(img->y + (size_t) y * img->stride_y + x0, st->bg_y, x1 - x0);
	/* chroma: every 2x2 block that the box touches */
	for (y = y0 / 2; y < (y1 + 1) / 2; ++y)
		for (x = x0 / 2; x < (x1 + 1) / 2; ++x)
			{
			img->u[(size_t) y * img->stride_uv + x] = st->bg_u;
			img->v[(size_t) y * img->stride_uv + x] = st->bg_v;
			}
	}

void
annotate_draw(I420Image *img, const char *text, const AnnotateStyle *style)
	{
	int th = text_height(style), cw = cell_width(th);
	int box_w, box_h, box_x, box_y, text_x, text_y, n, i, ox, oy, x, y;

	if (!img || !text || !*text)
		return;
	annotate_box_size(text, style, &box_w, &box_h);
	box_x = (img->width - box_w) / 2;
	box_y = 0;
	text_x = box_x + (box_w - (int) strlen(text) * cw) / 2;
	text_y = box_y + (box_h - th) / 2;

	if (style->background)
		fill_box(img, style, box_x, box_y, box_x + box_w, box_y + box_h);

	n = (int) strlen(text);
	for (oy = 0; oy < th; ++oy)
		{
		int sy = oy * font->char_height / th;

		y = text_y + oy;
		if (y < 0 || y >= img->height)
			continue;
		for (i = 0; i < n; ++i)
			for (ox = 0; ox < cw; ++ox)
				{
				x = text_x + i * cw + ox;
				if (x < 0 || x >= img->width)
					continue;
				if (glyph_bit((unsigned char) text[i], ox * font->char_width / cw, sy))
					img->y[(size_t) y * img->stride_y + x] = style->text_y;
				}
		}
	}
