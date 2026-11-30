/* PiKrellCam - JPEG through V4L2 (see jpeg_v4l2.h)
|
|  This file is part of PiKrellCam (GPL-3.0-or-later).
*/
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <linux/videodev2.h>

#include "jpeg_v4l2.h"

extern void log_printf(char *fmt, ...);
#define LOG(...) log_printf((char *) __VA_ARGS__)

#define ENCODE_TIMEOUT_MS	2000

typedef struct
	{
	void	*mem;
	size_t	length;
	}
	Mapping;

struct JpegHw
	{
	int		fd;
	int		width, height;
	int		bpl, buf_height;	/* input layout the driver chose */
	unsigned	in_size;
	int		quality;			/* set on the encoder, 0: not yet */
	int		streaming;
	Mapping	in, out;
	};

static int
xioctl(int fd, unsigned long request, void *arg)
	{
	int r;

	do
		r = ioctl(fd, request, arg);
	while (r < 0 && errno == EINTR);
	return r;
	}

static int
setup_buffer(JpegHw *hw, int type, Mapping *map)
	{
	struct v4l2_requestbuffers	req;
	struct v4l2_buffer			buf;
	struct v4l2_plane			plane;

	memset(&req, 0, sizeof(req));
	req.count = 1;
	req.type = type;
	req.memory = V4L2_MEMORY_MMAP;
	if (xioctl(hw->fd, VIDIOC_REQBUFS, &req) < 0 || req.count < 1)
		return -1;
	memset(&buf, 0, sizeof(buf));
	memset(&plane, 0, sizeof(plane));
	buf.type = type;
	buf.memory = V4L2_MEMORY_MMAP;
	buf.index = 0;
	buf.length = 1;
	buf.m.planes = &plane;
	if (xioctl(hw->fd, VIDIOC_QUERYBUF, &buf) < 0)
		return -1;
	map->mem = mmap(NULL, plane.length, PROT_READ | PROT_WRITE, MAP_SHARED,
				hw->fd, plane.m.mem_offset);
	if (map->mem == MAP_FAILED)
		{
		map->mem = NULL;
		return -1;
		}
	map->length = plane.length;
	return 0;
	}

JpegHw *
jpeg_hw_open(const char *device, int width, int height)
	{
	const char			*dev = device ? device : "/dev/video31";
	struct v4l2_format	fmt;
	JpegHw				*hw;
	int					type;

	if (width < 32 || height < 32)
		return NULL;
	if (!(hw = calloc(1, sizeof(*hw))))
		return NULL;
	hw->width = width;
	hw->height = height;
	if ((hw->fd = open(dev, O_RDWR | O_NONBLOCK)) < 0)
		{
		LOG("jpeg encoder: %s: %s\n", dev, strerror(errno));
		free(hw);
		return NULL;
		}

	memset(&fmt, 0, sizeof(fmt));
	fmt.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	fmt.fmt.pix_mp.width = width;
	fmt.fmt.pix_mp.height = height;
	fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_YUV420;
	fmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
	fmt.fmt.pix_mp.colorspace = V4L2_COLORSPACE_JPEG;
	fmt.fmt.pix_mp.num_planes = 1;
	if (xioctl(hw->fd, VIDIOC_S_FMT, &fmt) < 0
	    || fmt.fmt.pix_mp.pixelformat != V4L2_PIX_FMT_YUV420
	    || (int) fmt.fmt.pix_mp.width != width
	    || (int) fmt.fmt.pix_mp.height < height)
		{
		LOG("jpeg encoder: input format %dx%d: %s\n", width, height, strerror(errno));
		goto fail;
		}
	hw->bpl = fmt.fmt.pix_mp.plane_fmt[0].bytesperline;
	hw->buf_height = fmt.fmt.pix_mp.height;
	hw->in_size = fmt.fmt.pix_mp.plane_fmt[0].sizeimage;
	if (hw->bpl < width || hw->in_size < (unsigned) hw->bpl * hw->buf_height * 3 / 2)
		{
		LOG("jpeg encoder: unexpected input layout %d x %d, %u bytes\n",
				hw->bpl, hw->buf_height, hw->in_size);
		goto fail;
		}

	memset(&fmt, 0, sizeof(fmt));
	fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	fmt.fmt.pix_mp.width = width;
	fmt.fmt.pix_mp.height = height;
	fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_JPEG;
	fmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
	fmt.fmt.pix_mp.num_planes = 1;
	if (xioctl(hw->fd, VIDIOC_S_FMT, &fmt) < 0
	    || fmt.fmt.pix_mp.pixelformat != V4L2_PIX_FMT_JPEG)
		{
		LOG("jpeg encoder: JPEG format: %s\n", strerror(errno));
		goto fail;
		}

	if (setup_buffer(hw, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, &hw->in) < 0
	    || hw->in.length < (size_t) hw->bpl * hw->buf_height * 3 / 2
	    || setup_buffer(hw, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, &hw->out) < 0)
		{
		LOG("jpeg encoder: buffers: %s\n", strerror(errno));
		goto fail;
		}

	type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	if (xioctl(hw->fd, VIDIOC_STREAMON, &type) < 0)
		goto fail_stream;
	hw->streaming = 1;
	type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	if (xioctl(hw->fd, VIDIOC_STREAMON, &type) < 0)
		goto fail_stream;
	return hw;

fail_stream:
	LOG("jpeg encoder: stream on: %s\n", strerror(errno));
fail:
	jpeg_hw_close(hw);
	return NULL;
	}

static int
queue(JpegHw *hw, int type, unsigned bytesused)
	{
	struct v4l2_buffer	buf;
	struct v4l2_plane	plane;

	memset(&buf, 0, sizeof(buf));
	memset(&plane, 0, sizeof(plane));
	buf.type = type;
	buf.memory = V4L2_MEMORY_MMAP;
	buf.index = 0;
	buf.field = V4L2_FIELD_NONE;
	buf.length = 1;
	buf.m.planes = &plane;
	plane.bytesused = bytesused;
	return xioctl(hw->fd, VIDIOC_QBUF, &buf);
	}

/* Dequeues the buffer of type; 1 when there was one, 0 not yet, -1 error. */
static int
dequeue(JpegHw *hw, int type, unsigned *bytesused, unsigned *offset, unsigned *flags)
	{
	struct v4l2_buffer	buf;
	struct v4l2_plane	plane;

	memset(&buf, 0, sizeof(buf));
	memset(&plane, 0, sizeof(plane));
	buf.type = type;
	buf.memory = V4L2_MEMORY_MMAP;
	buf.length = 1;
	buf.m.planes = &plane;
	if (xioctl(hw->fd, VIDIOC_DQBUF, &buf) < 0)
		return errno == EAGAIN ? 0 : -1;
	if (bytesused)
		*bytesused = plane.bytesused;
	if (offset)
		*offset = plane.data_offset;
	if (flags)
		*flags = buf.flags;
	return 1;
	}

static int
ms_since(const struct timespec *t0)
	{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int) ((t.tv_sec - t0->tv_sec) * 1000 + (t.tv_nsec - t0->tv_nsec) / 1000000);
	}

int
jpeg_hw_encode(JpegHw *hw, const I420Image *img, int quality,
				unsigned char **out, unsigned long *out_len)
	{
	struct timespec	t0;
	unsigned		used = 0, offset = 0, flags = 0;
	int				have_in = 0, have_out = 0, r;

	*out = NULL;
	*out_len = 0;
	if (!hw || !img || img->width != hw->width || img->height != hw->height)
		return -1;

	quality = quality < 1 ? 1 : (quality > 100 ? 100 : quality);
	if (quality != hw->quality)
		{
		struct v4l2_control ctrl = { .id = V4L2_CID_JPEG_COMPRESSION_QUALITY, .value = quality };

		if (xioctl(hw->fd, VIDIOC_S_CTRL, &ctrl) < 0)
			LOG("jpeg encoder: quality %d: %s\n", quality, strerror(errno));
		else
			hw->quality = quality;
		}

	jpeg_hw_pack_i420(img, hw->in.mem, hw->bpl, hw->buf_height);
	if (queue(hw, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, 0) < 0
	    || queue(hw, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, hw->in_size) < 0)
		{
		LOG("jpeg encoder: queue: %s\n", strerror(errno));
		return -1;
		}

	clock_gettime(CLOCK_MONOTONIC, &t0);
	while (!have_in || !have_out)
		{
		struct pollfd	pfd = { hw->fd, POLLIN | POLLOUT, 0 };
		int				left = ENCODE_TIMEOUT_MS - ms_since(&t0);

		if (left <= 0)
			{
			LOG("jpeg encoder: no JPEG after %d ms\n", ENCODE_TIMEOUT_MS);
			return -1;
			}
		r = poll(&pfd, 1, left);
		if (r < 0 && errno != EINTR)
			{
			LOG("jpeg encoder: poll: %s\n", strerror(errno));
			return -1;
			}
		if (r <= 0)
			continue;
		if (!have_in && (pfd.revents & POLLOUT))
			{
			if ((r = dequeue(hw, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, NULL, NULL, NULL)) < 0)
				goto dq_error;
			have_in = r;
			}
		if (!have_out && (pfd.revents & POLLIN))
			{
			if ((r = dequeue(hw, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, &used, &offset, &flags)) < 0)
				goto dq_error;
			have_out = r;
			}
		if (pfd.revents & POLLERR)
			{
			LOG("jpeg encoder: device error\n");
			return -1;
			}
		}

	if ((flags & V4L2_BUF_FLAG_ERROR) || used <= offset || used > hw->out.length)
		{
		LOG("jpeg encoder: bad JPEG buffer (%u bytes, flags 0x%x)\n", used, flags);
		return -1;
		}
	if (!(*out = malloc(used - offset)))
		return -1;
	memcpy(*out, (uint8_t *) hw->out.mem + offset, used - offset);
	*out_len = used - offset;
	return 0;

dq_error:
	LOG("jpeg encoder: dequeue: %s\n", strerror(errno));
	return -1;
	}

void
jpeg_hw_close(JpegHw *hw)
	{
	struct v4l2_requestbuffers	req;
	int							type;

	if (!hw)
		return;
	if (hw->fd >= 0)
		{
		if (hw->streaming)
			{
			type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
			xioctl(hw->fd, VIDIOC_STREAMOFF, &type);
			type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
			xioctl(hw->fd, VIDIOC_STREAMOFF, &type);
			}
		if (hw->in.mem)
			munmap(hw->in.mem, hw->in.length);
		if (hw->out.mem)
			munmap(hw->out.mem, hw->out.length);
		memset(&req, 0, sizeof(req));
		req.memory = V4L2_MEMORY_MMAP;
		req.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
		xioctl(hw->fd, VIDIOC_REQBUFS, &req);
		req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
		xioctl(hw->fd, VIDIOC_REQBUFS, &req);
		close(hw->fd);
		}
	free(hw);
	}

int
jpeg_hw_width(const JpegHw *hw)
	{
	return hw ? hw->width : 0;
	}

int
jpeg_hw_height(const JpegHw *hw)
	{
	return hw ? hw->height : 0;
	}
