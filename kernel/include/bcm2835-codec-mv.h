/*
 * bcm2835-codec-mv.h - user space side of the inline motion vector control of
 * the patched bcm2835-codec driver (../0002-bcm2835-codec-h264-inline-motion-vectors.patch).
 *
 * The H.264 encoder (/dev/video11, V4L2 M2M, multi-planar API) gets one more
 * control. When it is on, every encoded frame but a key frame gives one more
 * CAPTURE buffer right after its H.264 data: the motion vectors of the frame,
 * one entry per 16x16 macroblock plus one extra column per row, with the
 * frame's timestamp. x / y are in pixels and point to where the block was in
 * the frame before (a move of +4, +2 gives -4, -2).
 * Vector buffers carry V4L2_BUF_FLAG_TIMECODE and "MVEC" in timecode.userbits;
 * H.264 buffers never have V4L2_BUF_FLAG_TIMECODE. Each frame needs two
 * CAPTURE buffers, so queue enough of them.
 *
 * The definitions must match the patch: the control id is driver private
 * (V4L2_CTRL_CLASS_CODEC | 0x1300, a range no other driver uses).
 */
#ifndef BCM2835_CODEC_MV_H
#define BCM2835_CODEC_MV_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <linux/videodev2.h>

#define V4L2_CID_CODEC_BCM2835_BASE		(V4L2_CTRL_CLASS_CODEC | 0x1300)
#define V4L2_CID_CODEC_BCM2835_H264_INLINE_VECTORS (V4L2_CID_CODEC_BCM2835_BASE + 0)

/* One macroblock, as the VideoCore encoder writes it (same as raspivid's
 * inline vectors and pikrellcam's MotionVector). */
typedef struct
{
	int8_t   x;		/* horizontal motion */
	int8_t   y;		/* vertical motion */
	uint16_t sad;	/* sum of absolute differences of the match */
} Bcm2835CodecMv;

/* Macroblock columns in a vector buffer (one more than the picture has). */
static inline unsigned bcm2835_codec_mv_columns(unsigned width)
{
	return (width + 15) / 16 + 1;
}

static inline unsigned bcm2835_codec_mv_rows(unsigned height)
{
	return (height + 15) / 16;
}

static inline size_t bcm2835_codec_mv_size(unsigned width, unsigned height)
{
	return (size_t) bcm2835_codec_mv_columns(width) * bcm2835_codec_mv_rows(height)
			* sizeof(Bcm2835CodecMv);
}

/* Is this dequeued CAPTURE buffer a vector buffer (not H.264 data)? */
static inline int bcm2835_codec_is_mv_buffer(const struct v4l2_buffer *buf)
{
	return (buf->flags & V4L2_BUF_FLAG_TIMECODE)
			&& memcmp(buf->timecode.userbits, "MVEC", 4) == 0;
}

#endif
