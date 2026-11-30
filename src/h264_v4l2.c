/* PiKrellCam - H.264 encoder through V4L2 (see h264_v4l2.h)
|
|  This file is part of PiKrellCam (GPL-3.0-or-later).
*/
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <linux/videodev2.h>

#include "h264_v4l2.h"
#include "bcm2835-codec-mv.h"

extern void log_printf(char *fmt, ...);
#define LOG(...) log_printf((char *) __VA_ARGS__)

#define MAX_SLOTS		16
#define N_CAPTURE		12		/* two per frame with vectors */
#define CAPTURE_SIZE	(768 << 10)

typedef struct
	{
	void	*mem;
	size_t	length;
	}
	Mapping;

static struct
	{
	int				fd;
	int				n_slots;
	int				vectors;
	volatile int	running;
	pthread_t		thread;
	pthread_mutex_t	lock;
	void			*slot_token[MAX_SLOTS];		/* NULL: free */
	unsigned		slot_size[MAX_SLOTS];		/* dmabuf size of the slot's frames */
	Mapping			capture[N_CAPTURE];
	H264DataHandler		on_data;
	H264VectorHandler	on_vectors;
	H264InputDone		on_done;
	}
	enc = { .fd = -1, .lock = PTHREAD_MUTEX_INITIALIZER };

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
set_ctrl(unsigned id, int value, const char *name)
	{
	struct v4l2_control ctrl = { .id = id, .value = value };

	if (xioctl(enc.fd, VIDIOC_S_CTRL, &ctrl) < 0)
		{
		LOG("h264 encoder: %s = %d: %s\n", name, value, strerror(errno));
		return -1;
		}
	return 0;
	}

static uint64_t
buf_us(const struct v4l2_buffer *b)
	{
	return (uint64_t) b->timestamp.tv_sec * 1000000 + b->timestamp.tv_usec;
	}

static void
queue_capture(int index)
	{
	struct v4l2_buffer buf;
	struct v4l2_plane plane;

	memset(&buf, 0, sizeof(buf));
	memset(&plane, 0, sizeof(plane));
	buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	buf.memory = V4L2_MEMORY_MMAP;
	buf.index = index;
	buf.length = 1;
	buf.m.planes = &plane;
	if (xioctl(enc.fd, VIDIOC_QBUF, &buf) < 0)
		LOG("h264 encoder: queue capture %d: %s\n", index, strerror(errno));
	}

static void
dequeue_output(void)
	{
	struct v4l2_buffer buf;
	struct v4l2_plane plane;
	void *token;

	memset(&buf, 0, sizeof(buf));
	memset(&plane, 0, sizeof(plane));
	buf.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	buf.memory = V4L2_MEMORY_DMABUF;
	buf.length = 1;
	buf.m.planes = &plane;
	if (xioctl(enc.fd, VIDIOC_DQBUF, &buf) < 0)
		return;
	pthread_mutex_lock(&enc.lock);
	token = buf.index < MAX_SLOTS ? enc.slot_token[buf.index] : NULL;
	if (buf.index < MAX_SLOTS)
		enc.slot_token[buf.index] = NULL;
	pthread_mutex_unlock(&enc.lock);
	if (token && enc.on_done)
		enc.on_done(token);
	}

static void
dequeue_capture(void)
	{
	struct v4l2_buffer buf;
	struct v4l2_plane plane;
	const uint8_t *data;

	memset(&buf, 0, sizeof(buf));
	memset(&plane, 0, sizeof(plane));
	buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	buf.memory = V4L2_MEMORY_MMAP;
	buf.length = 1;
	buf.m.planes = &plane;
	if (xioctl(enc.fd, VIDIOC_DQBUF, &buf) < 0)
		return;
	data = (const uint8_t *) enc.capture[buf.index].mem + plane.data_offset;

	if (plane.bytesused > plane.data_offset && !(buf.flags & V4L2_BUF_FLAG_ERROR))
		{
		int len = (int) (plane.bytesused - plane.data_offset);

		if (bcm2835_codec_is_mv_buffer(&buf))
			{
			if (enc.on_vectors)
				enc.on_vectors(data, len, buf_us(&buf));
			}
		else if (enc.on_data)
			enc.on_data(data, len, (buf.flags & V4L2_BUF_FLAG_KEYFRAME) != 0, buf_us(&buf));
		}
	queue_capture(buf.index);
	}

static void *
encoder_thread(void *arg)
	{
	(void) arg;
	while (enc.running)
		{
		struct pollfd pfd = { enc.fd, POLLIN | POLLOUT, 0 };
		int r = poll(&pfd, 1, 200);

		if (r < 0 && errno != EINTR)
			{
			LOG("h264 encoder: poll: %s\n", strerror(errno));
			break;
			}
		if (r <= 0)
			continue;
		if (pfd.revents & POLLERR)
			{
			/* nothing queued on a queue yet (POLLERR until then); wait a little */
			usleep(5000);
			continue;
			}
		if (pfd.revents & POLLOUT)
			dequeue_output();
		if (pfd.revents & POLLIN)
			dequeue_capture();
		}
	return NULL;
	}

static int
h264_level(int width, int height, int fps)
	{
	long mbps = (long) ((width + 15) / 16) * ((height + 15) / 16) * fps;

	if (mbps <= 108000)
		return V4L2_MPEG_VIDEO_H264_LEVEL_3_1;
	if (mbps <= 245760)
		return V4L2_MPEG_VIDEO_H264_LEVEL_4_0;
	return V4L2_MPEG_VIDEO_H264_LEVEL_4_2;
	}

int
h264_start(const H264Config *c, H264DataHandler data, H264VectorHandler vectors,
			H264InputDone done)
	{
	const char *dev = c->device ? c->device : "/dev/video11";
	struct v4l2_format fmt;
	struct v4l2_requestbuffers req;
	struct v4l2_streamparm parm;
	int i, type;

	if (c->n_slots < 1 || c->n_slots > MAX_SLOTS)
		{
		LOG("h264 encoder: %d input slots (1 .. %d)\n", c->n_slots, MAX_SLOTS);
		return -1;
		}
	if ((enc.fd = open(dev, O_RDWR | O_NONBLOCK)) < 0)
		{
		LOG("h264 encoder: %s: %s\n", dev, strerror(errno));
		return -1;
		}
	enc.n_slots = c->n_slots;
	enc.on_data = data;
	enc.on_vectors = vectors;
	enc.on_done = done;
	memset(enc.slot_token, 0, sizeof(enc.slot_token));
	memset(enc.slot_size, 0, sizeof(enc.slot_size));
	memset(enc.capture, 0, sizeof(enc.capture));

	/* Motion vectors first: a driver without the patch refuses the control, and
	|  pikrellcam then runs without motion detection. */
	enc.vectors = 0;
	if (c->inline_vectors)
		{
		struct v4l2_control ctrl = { .id = V4L2_CID_CODEC_BCM2835_H264_INLINE_VECTORS, .value = 1 };

		if (xioctl(enc.fd, VIDIOC_S_CTRL, &ctrl) == 0)
			enc.vectors = 1;
		else
			LOG("h264 encoder: no motion vectors (%s): the bcm2835-codec module is"
				" not the patched one (kernel/install.sh). Motion detection is off.\n",
				strerror(errno));
		}
	set_ctrl(V4L2_CID_MPEG_VIDEO_BITRATE, c->bitrate, "bitrate");
	set_ctrl(V4L2_CID_MPEG_VIDEO_H264_PROFILE, V4L2_MPEG_VIDEO_H264_PROFILE_HIGH, "profile");
	set_ctrl(V4L2_CID_MPEG_VIDEO_H264_LEVEL, h264_level(c->width, c->height, c->fps), "level");

	memset(&fmt, 0, sizeof(fmt));
	fmt.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	fmt.fmt.pix_mp.width = c->width;
	fmt.fmt.pix_mp.height = c->height;
	fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_YUV420;
	fmt.fmt.pix_mp.field = V4L2_FIELD_ANY;
	fmt.fmt.pix_mp.colorspace = c->width >= 1280 ? V4L2_COLORSPACE_REC709 : V4L2_COLORSPACE_SMPTE170M;
	fmt.fmt.pix_mp.num_planes = 1;
	fmt.fmt.pix_mp.plane_fmt[0].bytesperline = c->stride;
	if (xioctl(enc.fd, VIDIOC_S_FMT, &fmt) < 0)
		{
		LOG("h264 encoder: input format %dx%d stride %d: %s\n",
				c->width, c->height, c->stride, strerror(errno));
		goto fail;
		}
	if ((int) fmt.fmt.pix_mp.plane_fmt[0].bytesperline != c->stride)
		LOG("h264 encoder: wants stride %u, camera gives %d\n",
				fmt.fmt.pix_mp.plane_fmt[0].bytesperline, c->stride);

	memset(&fmt, 0, sizeof(fmt));
	fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	fmt.fmt.pix_mp.width = c->width;
	fmt.fmt.pix_mp.height = c->height;
	fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_H264;
	fmt.fmt.pix_mp.field = V4L2_FIELD_ANY;
	fmt.fmt.pix_mp.num_planes = 1;
	fmt.fmt.pix_mp.plane_fmt[0].sizeimage = CAPTURE_SIZE;
	if (xioctl(enc.fd, VIDIOC_S_FMT, &fmt) < 0)
		{
		LOG("h264 encoder: H.264 format: %s\n", strerror(errno));
		goto fail;
		}

	memset(&parm, 0, sizeof(parm));
	parm.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	parm.parm.output.timeperframe.numerator = 1;
	parm.parm.output.timeperframe.denominator = c->fps > 0 ? c->fps : 30;
	xioctl(enc.fd, VIDIOC_S_PARM, &parm);

	memset(&req, 0, sizeof(req));
	req.count = c->n_slots;
	req.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	req.memory = V4L2_MEMORY_DMABUF;
	if (xioctl(enc.fd, VIDIOC_REQBUFS, &req) < 0 || (int) req.count < c->n_slots)
		{
		LOG("h264 encoder: %d input buffers: %s\n", c->n_slots, strerror(errno));
		goto fail;
		}

	memset(&req, 0, sizeof(req));
	req.count = N_CAPTURE;
	req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	req.memory = V4L2_MEMORY_MMAP;
	if (xioctl(enc.fd, VIDIOC_REQBUFS, &req) < 0 || req.count < N_CAPTURE)
		{
		LOG("h264 encoder: %d output buffers: %s\n", N_CAPTURE, strerror(errno));
		goto fail;
		}
	for (i = 0; i < N_CAPTURE; ++i)
		{
		struct v4l2_buffer buf;
		struct v4l2_plane plane;

		memset(&buf, 0, sizeof(buf));
		memset(&plane, 0, sizeof(plane));
		buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
		buf.memory = V4L2_MEMORY_MMAP;
		buf.index = i;
		buf.length = 1;
		buf.m.planes = &plane;
		if (xioctl(enc.fd, VIDIOC_QUERYBUF, &buf) < 0)
			{
			LOG("h264 encoder: query buffer %d: %s\n", i, strerror(errno));
			goto fail;
			}
		enc.capture[i].length = plane.length;
		enc.capture[i].mem = mmap(NULL, plane.length, PROT_READ | PROT_WRITE, MAP_SHARED,
					enc.fd, plane.m.mem_offset);
		if (enc.capture[i].mem == MAP_FAILED)
			{
			enc.capture[i].mem = NULL;
			LOG("h264 encoder: map buffer %d: %s\n", i, strerror(errno));
			goto fail;
			}
		queue_capture(i);
		}

	type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	if (xioctl(enc.fd, VIDIOC_STREAMON, &type) < 0)
		{
		LOG("h264 encoder: stream on (input): %s\n", strerror(errno));
		goto fail;
		}
	type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	if (xioctl(enc.fd, VIDIOC_STREAMON, &type) < 0)
		{
		LOG("h264 encoder: stream on (output): %s\n", strerror(errno));
		goto fail;
		}

	enc.running = 1;
	if (pthread_create(&enc.thread, NULL, encoder_thread, NULL) != 0)
		{
		enc.running = 0;
		LOG("h264 encoder: no thread\n");
		goto fail;
		}
	LOG("h264 encoder: %s %dx%d %d fps %d bit/s, motion vectors %s\n", dev,
			c->width, c->height, c->fps, c->bitrate, enc.vectors ? "on" : "off");
	return 0;

fail:
	h264_stop();
	return -1;
	}

int
h264_vectors_active(void)
	{
	return enc.vectors;
	}

int
h264_encode(int slot, int fd, unsigned offset, unsigned length, uint64_t pts_us, void *token)
	{
	struct v4l2_buffer buf;
	struct v4l2_plane plane;

	if (!enc.running || slot < 0 || slot >= enc.n_slots)
		return -1;
	pthread_mutex_lock(&enc.lock);
	if (enc.slot_token[slot])
		{
		pthread_mutex_unlock(&enc.lock);
		return -1;
		}
	enc.slot_token[slot] = token;
	pthread_mutex_unlock(&enc.lock);

	/* The plane length of an imported buffer is the dmabuf's size. V4L2 checks
	|  bytesused <= length before anything else: length 0 (as "use the dmabuf
	|  size") made every frame fail with EINVAL on the Zero (2026-11-29). */
	if (enc.slot_size[slot] == 0)
		{
		off_t size = lseek(fd, 0, SEEK_END);

		enc.slot_size[slot] = size > 0 ? (unsigned) size : offset + length;
		}

	memset(&buf, 0, sizeof(buf));
	memset(&plane, 0, sizeof(plane));
	buf.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	buf.memory = V4L2_MEMORY_DMABUF;
	buf.index = slot;
	buf.field = V4L2_FIELD_NONE;
	buf.length = 1;
	buf.m.planes = &plane;
	buf.timestamp.tv_sec = pts_us / 1000000;
	buf.timestamp.tv_usec = pts_us % 1000000;
	plane.m.fd = fd;
	plane.data_offset = offset;
	plane.bytesused = offset + length;
	plane.length = enc.slot_size[slot];	/* may be more than the frame: the
										|  encoder may want rows rounded up */
	if (xioctl(enc.fd, VIDIOC_QBUF, &buf) < 0)
		{
		LOG("h264 encoder: queue frame (slot %d): %s\n", slot, strerror(errno));
		pthread_mutex_lock(&enc.lock);
		enc.slot_token[slot] = NULL;
		pthread_mutex_unlock(&enc.lock);
		return -1;
		}
	return 0;
	}

void
h264_request_keyframe(void)
	{
	if (enc.running)
		set_ctrl(V4L2_CID_MPEG_VIDEO_FORCE_KEY_FRAME, 1, "force key frame");
	}

void
h264_stop(void)
	{
	struct v4l2_requestbuffers req;
	void *tokens[MAX_SLOTS];
	int i, type;

	if (enc.fd < 0)
		return;
	if (enc.running)
		{
		enc.running = 0;
		pthread_join(enc.thread, NULL);
		}
	type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	xioctl(enc.fd, VIDIOC_STREAMOFF, &type);
	type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	xioctl(enc.fd, VIDIOC_STREAMOFF, &type);

	/* stream off returned every queued input buffer: give the frames back */
	pthread_mutex_lock(&enc.lock);
	memcpy(tokens, enc.slot_token, sizeof(tokens));
	memset(enc.slot_token, 0, sizeof(enc.slot_token));
	pthread_mutex_unlock(&enc.lock);
	for (i = 0; i < MAX_SLOTS; ++i)
		if (tokens[i] && enc.on_done)
			enc.on_done(tokens[i]);

	for (i = 0; i < N_CAPTURE; ++i)
		if (enc.capture[i].mem)
			munmap(enc.capture[i].mem, enc.capture[i].length);
	memset(enc.capture, 0, sizeof(enc.capture));
	memset(&req, 0, sizeof(req));
	req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	req.memory = V4L2_MEMORY_MMAP;
	xioctl(enc.fd, VIDIOC_REQBUFS, &req);
	memset(&req, 0, sizeof(req));
	req.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	req.memory = V4L2_MEMORY_DMABUF;
	xioctl(enc.fd, VIDIOC_REQBUFS, &req);
	close(enc.fd);
	enc.fd = -1;
	enc.vectors = 0;
	}
