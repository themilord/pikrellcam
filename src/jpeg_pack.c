/* PiKrellCam - pure parts of the hardware JPEG encoder (see jpeg_v4l2.h):
|  the encoder's input layout and the quality scale. No hardware here: they
|  can be unit tested on any machine.
|
|  This file is part of PiKrellCam (GPL-3.0-or-later).
*/
#include <string.h>

#include "jpeg_v4l2.h"

void
jpeg_hw_pack_i420(const I420Image *img, uint8_t *dst, int bpl, int buf_height)
	{
	int		w = img->width, h = img->height;
	int		cw = (w + 1) / 2, ch = (h + 1) / 2;
	int		cbpl = bpl / 2, cbh = buf_height / 2;
	uint8_t	*u = dst + (size_t) bpl * buf_height;
	uint8_t	*v = u + (size_t) cbpl * cbh;
	int		row;

	for (row = 0; row < buf_height; ++row)
		{
		uint8_t *d = dst + (size_t) row * bpl;

		if (row < h)
			{
			memcpy(d, img->y + (size_t) row * img->stride_y, w);
			memset(d + w, d[w - 1], bpl - w);
			}
		else
			memcpy(d, dst + (size_t) (h - 1) * bpl, bpl);
		}
	for (row = 0; row < cbh; ++row)
		{
		uint8_t *du = u + (size_t) row * cbpl, *dv = v + (size_t) row * cbpl;

		if (row < ch)
			{
			memcpy(du, img->u + (size_t) row * img->stride_uv, cw);
			memcpy(dv, img->v + (size_t) row * img->stride_uv, cw);
			memset(du + cw, du[cw - 1], cbpl - cw);
			memset(dv + cw, dv[cw - 1], cbpl - cw);
			}
		else
			{
			memcpy(du, u + (size_t) (ch - 1) * cbpl, cbpl);
			memcpy(dv, v + (size_t) (ch - 1) * cbpl, cbpl);
			}
		}
	}

/* Measured on the Pi Zero W (2026-11-30, bcm2835-codec built with IJG scaling
|  off, tools/mvtest/jpegtest -Q): the firmware scales the standard tables of
|  the JPEG spec by (7 / Q)^2 - Q 7 gives them unchanged, the same as libjpeg's
|  quality 50. libjpeg scales by 50 / quality below 50 and by (100 - quality)
|  / 50 above. Rounded down, this gives the libjpeg quality whose tables match
|  best (Q 8 -> 61, 13 -> 85, 14 -> 87, 20 -> 93), at most 1 off.
|  Before, the Q went to libjpeg unchanged: the preview at mjpeg_quality 8 was
|  libjpeg quality 8 (blocky, 10 KB for 800x592), stills at 14 hardly better.
*/
int
jpeg_quality_from_mmal(int mmal_q)
	{
	double	scale, q;

	if (mmal_q < 1)
		mmal_q = 1;
	if (mmal_q > 100)
		mmal_q = 100;
	scale = 49.0 / ((double) mmal_q * mmal_q);
	q = scale >= 1.0 ? 50.0 / scale : 50.0 * (2.0 - scale);
	q = (int) (q + 1e-6);
	return q < 1 ? 1 : (q > 100 ? 100 : (int) q);
	}
