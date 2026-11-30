/* PiKrellCam - JPEG through V4L2 (bcm2835-codec image encoder, /dev/video31)
|
|  The VideoCore's JPEG encoder, as the MMAL image_encode component was: the
|  preview (mjpeg.jpg) and stills are encoded on the GPU instead of the CPU.
|  jpeg_enc.c (libjpeg-turbo) stays as the fallback when there is no encoder.
|
|  One encoder is for one frame size. jpeg_hw_encode() is synchronous: it
|  copies the frame into the encoder's input buffer (the driver's layout:
|  rows padded to 32 bytes, height to 16 lines), waits for the JPEG and
|  returns it in a malloc'ed buffer, like jpeg_encode_i420().
|
|  This file is part of PiKrellCam (GPL-3.0-or-later).
*/
#ifndef JPEG_V4L2_H
#define JPEG_V4L2_H

#include <stdint.h>

#include "annotate.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct JpegHw JpegHw;

/* Opens the encoder (device NULL: /dev/video31) for width x height frames.
|  NULL when there is none or it refuses the size (logged). */
JpegHw	*jpeg_hw_open(const char *device, int width, int height);

/* img must be the size given to jpeg_hw_open(); quality 1..100 on the
|  libjpeg scale (the driver turns on IJG scaling). Returns 0, or -1 (logged:
|  close the encoder then, it may be stuck). */
int		jpeg_hw_encode(JpegHw *hw, const I420Image *img, int quality,
				unsigned char **out, unsigned long *out_len);

void	jpeg_hw_close(JpegHw *hw);

int		jpeg_hw_width(const JpegHw *hw);
int		jpeg_hw_height(const JpegHw *hw);

/* The input layout of the bcm2835-codec image encoder for a YUV420 frame:
|  one buffer, Y with stride bpl and buf_height rows (height rounded up to
|  16), then U and V with stride bpl / 2 and buf_height / 2 rows each.
|  Copies img into dst and fills the padding by repeating the last column
|  and row (the encoder reads whole 16 x 16 blocks at the edges). */
void	jpeg_hw_pack_i420(const I420Image *img, uint8_t *dst, int bpl, int buf_height);

/* pikrellcam's mjpeg_quality / still_quality are the firmware's Q factor
|  (the MMAL encoder without IJG scaling: "set lower than in other jpeg
|  programs"). This gives the libjpeg quality with about the same
|  quantization, for both encoders. */
int		jpeg_quality_from_mmal(int mmal_q);

#ifdef __cplusplus
}
#endif

#endif
