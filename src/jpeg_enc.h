/* PiKrellCam - JPEG from I420 frames (libjpeg-turbo)
|
|  The fallback of jpeg_v4l2.c (the GPU's encoder, as MMAL's image_encode was)
|  for the mjpeg preview (mjpeg.jpg, the web page's live view) and for stills
|  and timelapse pictures, when there is no /dev/video31. The I420 planes go
|  in as raw YCbCr data (no colour conversion). The quality is on the libjpeg
|  scale: jpeg_quality_from_mmal() converts the config's firmware Q.
|
|  This file is part of PiKrellCam (GPL-3.0-or-later).
*/
#ifndef JPEG_ENC_H
#define JPEG_ENC_H

#include "annotate.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Encodes img (quality 1..100) into a malloc'ed buffer. Returns 0, or -1.
|  Reads whole 16 x 16 blocks: rows up to the next multiple of 16 pixels in
|  width (the stride must cover it), rows past the height repeat the last. */
int		jpeg_encode_i420(const I420Image *img, int quality,
				unsigned char **out, unsigned long *out_len);

#ifdef __cplusplus
}
#endif

#endif
