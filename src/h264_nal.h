/* PiKrellCam - H.264 Annex B helpers
|
|  The MMAL encoder delivered the SPS and PPS in buffers of their own (flagged
|  CONFIG); pikrellcam keeps them and writes them at the start of every video
|  file. The V4L2 encoder (bcm2835-codec) puts them in front of the first key
|  frame instead (V4L2_MPEG_VIDEO_HEADER_MODE_JOINED_WITH_1ST_FRAME), so the
|  first buffer is split here.
|
|  This file is part of PiKrellCam (GPL-3.0-or-later).
*/
#ifndef H264_NAL_H
#define H264_NAL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bytes pikrellcam keeps for the SPS + PPS (VideoCircularBuffer). MMAL's fitted
|  in 29; the V4L2 encoder's SPS carries timing info: 47 bytes at 640x480. */
#define H264_MAX_HEADER_SIZE	128

#define H264_NAL_SPS	7
#define H264_NAL_PPS	8

/* Number of bytes at the start of an Annex B buffer that are SPS and PPS NAL
|  units (with their start codes): the header. 0 when the buffer does not start
|  with one, len when it holds nothing else. */
int		h264_header_length(const uint8_t *data, int len);

#ifdef __cplusplus
}
#endif

#endif
