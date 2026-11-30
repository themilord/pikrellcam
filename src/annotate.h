/* PiKrellCam - annotation text drawn into the video frames
|
|  The firmware camera drew pikrellcam's annotate text (date, time, the
|  annotate_string additions) into every video frame itself
|  (MMAL_PARAMETER_ANNOTATE): text_size pixels high, in annotate_text_brightness,
|  on an optional background colour, centred at the top. With libcamera nothing
|  does that, so it is drawn here into the I420 frame before it goes to the H.264
|  encoder, with the 12x24 font of libkrellm/glcd scaled to the text size.
|
|  Pure functions on memory: they can be unit tested on any machine.
|
|  This file is part of PiKrellCam (GPL-3.0-or-later).
*/
#ifndef ANNOTATE_H
#define ANNOTATE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct
	{
	uint8_t	*y, *u, *v;
	int		stride_y, stride_uv;	/* bytes per row of the Y and of the U/V planes */
	int		width, height;			/* luma pixels */
	}
	I420Image;

typedef struct
	{
	int		text_height;		/* pixels (MMAL text_size); 0: firmware default 32 */
	uint8_t	text_y;				/* annotate_text_brightness */
	int		background;			/* draw the box behind the text */
	uint8_t	bg_y, bg_u, bg_v;
	}
	AnnotateStyle;

/* Fills the background part of *style from a "#rrggbb" / "rrggbb" colour, or
|  turns the background off for "none". Returns 0, or -1 when the colour cannot
|  be read (background off). */
int		annotate_style_background(AnnotateStyle *style, const char *color);

/* Width and height in pixels the text takes with this style (the box). */
void	annotate_box_size(const char *text, const AnnotateStyle *style,
				int *width, int *height);

/* Draws the text centred at the top of the image, clipped to it. */
void	annotate_draw(I420Image *img, const char *text, const AnnotateStyle *style);

#ifdef __cplusplus
}
#endif

#endif
