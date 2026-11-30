/* PiKrellCam - H.264 encoder through V4L2 (bcm2835-codec, /dev/video11)
|
|  Replaces the MMAL video_encode component. Frames go in as the camera's
|  dmabufs (no copy); H.264 comes out one frame per buffer. With the patched
|  bcm2835-codec module (../kernel) each frame also gives its motion vectors,
|  the same macroblock array the MMAL encoder gave with inline vectors on.
|
|  A thread of its own dequeues, calls the handlers and gives the input frames
|  back.
|
|  This file is part of PiKrellCam (GPL-3.0-or-later).
*/
#ifndef H264_V4L2_H
#define H264_V4L2_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct
	{
	const char	*device;		/* NULL: /dev/video11 */
	int			width, height, stride, fps;
	int			bitrate;		/* bits per second */
	int			n_slots;		/* input buffers = camera buffers */
	int			inline_vectors;	/* ask for motion vectors */
	}
	H264Config;

/* One encoded frame (the first also carries SPS / PPS in front). */
typedef void (*H264DataHandler)(const uint8_t *data, int len, int keyframe, uint64_t pts_us);

/* The motion vectors of one frame: ((width + 15) / 16 + 1) * ((height + 15) / 16)
|  entries of { int8 x, int8 y, uint16 sad }. */
typedef void (*H264VectorHandler)(const uint8_t *data, int len, uint64_t pts_us);

/* The encoder is done with the input frame given to h264_encode(). */
typedef void (*H264InputDone)(void *token);

/* Opens and starts the encoder. Returns 0 or -1 (logged). */
int		h264_start(const H264Config *config, H264DataHandler data,
				H264VectorHandler vectors, H264InputDone done);

/* 1 when the motion vector control was accepted (patched driver), else 0. */
int		h264_vectors_active(void);

/* Queues a frame: the dmabuf fd with the YUV420 frame of length bytes at offset.
|  slot: 0 .. n_slots - 1, the same for the same buffer every time.
|  Returns 0, or -1 when the encoder is not running or the slot is busy (then
|  the token is not kept: give the frame back yourself). */
int		h264_encode(int slot, int fd, unsigned offset, unsigned length,
				uint64_t pts_us, void *token);

void	h264_request_keyframe(void);

/* Stops the thread and the encoder; every queued token comes back through
|  the done handler first. */
void	h264_stop(void);

#ifdef __cplusplus
}
#endif

#endif
