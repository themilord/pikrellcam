/*
 * mvtest - checks the H.264 inline motion vectors of the patched bcm2835-codec
 * driver on a Pi (kernel/0001-bcm2835-codec-h264-inline-motion-vectors.patch).
 *
 * No camera is needed: the frames are made here. A fixed noise texture is the
 * background; a 64 x 64 square with another texture moves over it by a known
 * step per frame. They are encoded through /dev/video11 twice:
 *
 *   1. control off - the CAPTURE stream must hold H.264 only (what every other
 *      application of the encoder gets, unchanged by the patch);
 *   2. control on  - every frame but the key frames must also give one vector
 *      buffer of the size the header says, right after its H.264 and with its
 *      timestamp, and the macroblocks inside the square must show the motion
 *      (measured on the Zero W: exactly (-4, -2) for a move of (+4, +2): pixels,
 *      pointing back) while the background shows none.
 *
 *   3. close while encoding, 20 times - streaming with vectors on, the device
 *      closed after a few frames without stream off (as when pikrellcam exits):
 *      the driver must get every buffer back from the VPU first. Before the fix
 *      in the patch it went on early and the kernel warned (videobuf2-core.c
 *      __vb2_queue_cancel, op_buffer_cb) and oopsed. Run as root (sudo), mvtest
 *      reads the kernel log and fails on WARNING / Oops / flush timeouts.
 *
 * It prints what it measured (vector sign and units, buffer order) because the
 * firmware's conventions are only known from raspivid / picamera documentation.
 *
 * Usage: mvtest [-d /dev/video11] [-w 640] [-h 480] [-n 30] [-o prefix]
 *   -o writes <prefix>-off.h264, <prefix>-on.h264 and <prefix>-on.mv (raw
 *      vector buffers one after the other) for a look with ffprobe.
 *
 * Exit: 0 pass, 1 fail, 77 no bcm2835-codec encoder here (skipped),
 *       2 encoder without the patch (control missing).
 * A run that stops getting buffers fails after a poll time limit; alarm()
 * ends a run that hangs in an ioctl.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <linux/videodev2.h>

#include "bcm2835-codec-mv.h"

#define N_OUT_BUFS	4
#define N_CAP_BUFS	12		/* two per frame with vectors on */
#define SQUARE		64
#define STEP_X		4
#define STEP_Y		2
#define POLL_MS		3000

typedef struct
{
	void	*mem;
	size_t	length;
} Mapping;

typedef struct
{
	int		h264_buffers;
	int		h264_bytes;
	int		h264_with_timecode;		/* must stay 0 */
	int		keyframes;
	int		mv_buffers;
	int		mv_bad_size;
	int		mv_before_h264;			/* order seen for the same timestamp */
	int		mv_after_h264;
	int		p_frames_checked;
	int		p_frames_moving;		/* square shows the motion */
	int		p_frames_quiet_bg;		/* background is still */
	double	sum_in_x, sum_in_y;		/* mean vector inside the square */
	int		n_in;
} Result;

static const char	*device = "/dev/video11";
static unsigned		width = 640, height = 480;
static int			n_frames = 30;
static const char	*out_prefix;
static int			verbose;
static int			stop_after;
static int			close_rounds = 20, close_after = 3;		/* > 0: close after so many H.264 buffers, no stream off */

static int
xioctl(int fd, unsigned long req, void *arg)
{
	int r;

	do
		r = ioctl(fd, req, arg);
	while (r < 0 && errno == EINTR);
	return r;
}

/* Deterministic noise so that both runs see the same frames. */
static uint8_t
noise(uint32_t x, uint32_t y, uint32_t seed)
{
	uint32_t h = x * 374761393u + y * 668265263u + seed * 2246822519u;

	h = (h ^ (h >> 13)) * 1274126177u;
	return (uint8_t) (h >> 24);
}

static void
square_pos(int frame, int *sx, int *sy)
{
	*sx = 96 + frame * STEP_X;
	*sy = 96 + frame * STEP_Y;
}

/* YUV420 (I420) frame: texture background, a moving textured square. The
 * texture is smoothed a little (2x2 blocks) so that the encoder finds matches. */
static void
make_frame(uint8_t *buf, int frame, unsigned stride)
{
	int sx, sy;
	unsigned x, y;
	uint8_t *u = buf + stride * height;
	uint8_t *v = u + (stride / 2) * (height / 2);

	square_pos(frame, &sx, &sy);
	for (y = 0; y < height; ++y)
		for (x = 0; x < stride; ++x)
		{
			int in = (int) x >= sx && (int) x < sx + SQUARE
					&& (int) y >= sy && (int) y < sy + SQUARE;
			buf[y * stride + x] = in
				? 40 + noise((x - sx) / 2, (y - sy) / 2, 7) / 2
				: 100 + noise(x / 2, y / 2, 3) / 4;
		}
	memset(u, 128, (stride / 2) * (height / 2));
	memset(v, 128, (stride / 2) * (height / 2));
}

/* Vectors of one frame against the square's position in it. */
static void
check_vectors(Result *r, const Bcm2835CodecMv *mv, int frame)
{
	unsigned cols = bcm2835_codec_mv_columns(width), rows = bcm2835_codec_mv_rows(height);
	unsigned mx, my;
	int sx, sy, n_in = 0, n_bg = 0, n_bg_moving = 0, nonzero = 0;
	double in_x = 0, in_y = 0;

	square_pos(frame, &sx, &sy);
	for (my = 0; my < rows; ++my)
		for (mx = 0; mx + 1 < cols; ++mx)
		{
			const Bcm2835CodecMv *m = &mv[my * cols + mx];
			int x0 = mx * 16, y0 = my * 16;
			int inside = x0 >= sx && x0 + 16 <= sx + SQUARE
					&& y0 >= sy && y0 + 16 <= sy + SQUARE;
			int near = x0 + 16 > sx - 32 && x0 < sx + SQUARE + 32
					&& y0 + 16 > sy - 32 && y0 < sy + SQUARE + 32;

			if (m->x || m->y)
				++nonzero;
			if (inside)
			{
				in_x += m->x;
				in_y += m->y;
				++n_in;
			}
			else if (!near)
			{
				++n_bg;
				if (m->x * m->x + m->y * m->y > 1)
					++n_bg_moving;
			}
		}
	if (!nonzero || n_in == 0)
		return;		/* key frame (no vectors) or square off the picture */

	++r->p_frames_checked;
	in_x /= n_in;
	in_y /= n_in;
	r->sum_in_x += in_x;
	r->sum_in_y += in_y;
	++r->n_in;
	if (in_x * in_x + in_y * in_y >= 2.0)
		++r->p_frames_moving;
	if (n_bg && n_bg_moving * 20 < n_bg)		/* under 5 % of the background */
		++r->p_frames_quiet_bg;
}

static int
encode(int vectors_on, Result *r)
{
	struct v4l2_capability cap;
	struct v4l2_format fmt;
	struct v4l2_requestbuffers req;
	struct v4l2_control ctrl;
	struct v4l2_buffer buf;
	struct v4l2_plane plane;
	Mapping out_map[N_OUT_BUFS] = { { 0 } }, cap_map[N_CAP_BUFS] = { { 0 } };
	int out_free[N_OUT_BUFS];
	int fd, i, frame = 0, type, result = 1;
	unsigned stride;
	uint64_t last_h264_ts = UINT64_MAX, last_mv_ts = UINT64_MAX;
	FILE *f_h264 = NULL, *f_mv = NULL;
	char name[512];

	memset(r, 0, sizeof(*r));
	alarm(60);

	if ((fd = open(device, O_RDWR)) < 0)
	{
		fprintf(stderr, "mvtest: %s: %s\n", device, strerror(errno));
		return 77;
	}
	memset(&cap, 0, sizeof(cap));
	if (xioctl(fd, VIDIOC_QUERYCAP, &cap) < 0
	    || strncmp((char *) cap.card, "bcm2835-codec", 13) != 0)
	{
		fprintf(stderr, "mvtest: %s is not the bcm2835-codec encoder (%s)\n",
				device, cap.card);
		close(fd);
		return 77;
	}

	/* The control before the formats: the driver keeps the value and sets it
	|  on the firmware component when the buffers are set up. */
	memset(&ctrl, 0, sizeof(ctrl));
	ctrl.id = V4L2_CID_CODEC_BCM2835_H264_INLINE_VECTORS;
	ctrl.value = vectors_on;
	if (xioctl(fd, VIDIOC_S_CTRL, &ctrl) < 0)
	{
		fprintf(stderr, "mvtest: no inline motion vector control (%s): "
				"the encoder driver is not the patched one\n", strerror(errno));
		close(fd);
		return 2;
	}

	memset(&fmt, 0, sizeof(fmt));
	fmt.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	fmt.fmt.pix_mp.width = width;
	fmt.fmt.pix_mp.height = height;
	fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_YUV420;
	fmt.fmt.pix_mp.field = V4L2_FIELD_ANY;
	fmt.fmt.pix_mp.colorspace = V4L2_COLORSPACE_REC709;
	fmt.fmt.pix_mp.num_planes = 1;
	fmt.fmt.pix_mp.plane_fmt[0].bytesperline = width;
	if (xioctl(fd, VIDIOC_S_FMT, &fmt) < 0)
	{
		perror("mvtest: S_FMT output");
		goto done;
	}
	stride = fmt.fmt.pix_mp.plane_fmt[0].bytesperline;

	memset(&fmt, 0, sizeof(fmt));
	fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	fmt.fmt.pix_mp.width = width;
	fmt.fmt.pix_mp.height = height;
	fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_H264;
	fmt.fmt.pix_mp.field = V4L2_FIELD_ANY;
	fmt.fmt.pix_mp.num_planes = 1;
	fmt.fmt.pix_mp.plane_fmt[0].sizeimage = 512 << 10;
	if (xioctl(fd, VIDIOC_S_FMT, &fmt) < 0)
	{
		perror("mvtest: S_FMT capture");
		goto done;
	}

	for (type = 0; type < 2; ++type)
	{
		int n = type ? N_CAP_BUFS : N_OUT_BUFS;
		Mapping *map = type ? cap_map : out_map;

		memset(&req, 0, sizeof(req));
		req.count = n;
		req.type = type ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE : V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
		req.memory = V4L2_MEMORY_MMAP;
		if (xioctl(fd, VIDIOC_REQBUFS, &req) < 0 || (int) req.count < n)
		{
			fprintf(stderr, "mvtest: REQBUFS %d: %s (got %u)\n", type,
					strerror(errno), req.count);
			goto done;
		}
		for (i = 0; i < n; ++i)
		{
			memset(&buf, 0, sizeof(buf));
			memset(&plane, 0, sizeof(plane));
			buf.type = req.type;
			buf.memory = V4L2_MEMORY_MMAP;
			buf.index = i;
			buf.length = 1;
			buf.m.planes = &plane;
			if (xioctl(fd, VIDIOC_QUERYBUF, &buf) < 0)
			{
				perror("mvtest: QUERYBUF");
				goto done;
			}
			map[i].length = plane.length;
			map[i].mem = mmap(NULL, plane.length, PROT_READ | PROT_WRITE,
					MAP_SHARED, fd, plane.m.mem_offset);
			if (map[i].mem == MAP_FAILED)
			{
				perror("mvtest: mmap");
				goto done;
			}
			if (type)
			{
				if (xioctl(fd, VIDIOC_QBUF, &buf) < 0)
				{
					perror("mvtest: QBUF capture");
					goto done;
				}
			}
			else
				out_free[i] = 1;
		}
	}

	type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	if (xioctl(fd, VIDIOC_STREAMON, &type) < 0)
	{
		perror("mvtest: STREAMON output");
		goto done;
	}
	type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	if (xioctl(fd, VIDIOC_STREAMON, &type) < 0)
	{
		perror("mvtest: STREAMON capture");
		goto done;
	}

	if (out_prefix)
	{
		snprintf(name, sizeof(name), "%s-%s.h264", out_prefix, vectors_on ? "on" : "off");
		f_h264 = fopen(name, "wb");
		if (vectors_on)
		{
			snprintf(name, sizeof(name), "%s-on.mv", out_prefix);
			f_mv = fopen(name, "wb");
		}
	}

	/* Feed all frames, collect until the last frame's data (and vectors) came. */
	for (;;)
	{
		struct pollfd pfd = { fd, POLLIN | POLLOUT, 0 };
		int done_h264 = r->h264_buffers >= (stop_after > 0 ? stop_after : n_frames);
		int done_mv = !vectors_on || r->mv_buffers >= n_frames;

		for (i = 0; i < N_OUT_BUFS && frame < n_frames; ++i)
		{
			if (!out_free[i])
				continue;
			make_frame(out_map[i].mem, frame, stride);
			memset(&buf, 0, sizeof(buf));
			memset(&plane, 0, sizeof(plane));
			buf.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
			buf.memory = V4L2_MEMORY_MMAP;
			buf.index = i;
			buf.length = 1;
			buf.m.planes = &plane;
			plane.bytesused = stride * height * 3 / 2;
			plane.length = out_map[i].length;
			/* frame number in the timestamp: frame * 33333 us */
			buf.timestamp.tv_sec = (frame * 33333) / 1000000;
			buf.timestamp.tv_usec = (frame * 33333) % 1000000;
			buf.field = V4L2_FIELD_NONE;
			if (xioctl(fd, VIDIOC_QBUF, &buf) < 0)
			{
				perror("mvtest: QBUF output");
				goto done;
			}
			out_free[i] = 0;
			++frame;
		}
		if (done_h264 && (done_mv || stop_after > 0))
			break;

		if (poll(&pfd, 1, POLL_MS) <= 0)
		{
			if (done_h264)
				break;	/* all frames encoded; fewer vector buffers is reported below */
			fprintf(stderr, "mvtest: no buffer for %d ms (frames sent %d, h264 %d, mv %d)\n",
					POLL_MS, frame, r->h264_buffers, r->mv_buffers);
			goto done;
		}
		if (pfd.revents & POLLERR)
		{
			fprintf(stderr, "mvtest: POLLERR\n");
			goto done;
		}
		if (pfd.revents & POLLOUT)
		{
			memset(&buf, 0, sizeof(buf));
			memset(&plane, 0, sizeof(plane));
			buf.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
			buf.memory = V4L2_MEMORY_MMAP;
			buf.length = 1;
			buf.m.planes = &plane;
			if (xioctl(fd, VIDIOC_DQBUF, &buf) == 0)
				out_free[buf.index] = 1;
		}
		if (pfd.revents & POLLIN)
		{
			uint64_t ts;
			int fno;

			memset(&buf, 0, sizeof(buf));
			memset(&plane, 0, sizeof(plane));
			buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
			buf.memory = V4L2_MEMORY_MMAP;
			buf.length = 1;
			buf.m.planes = &plane;
			if (xioctl(fd, VIDIOC_DQBUF, &buf) < 0)
				continue;
			ts = (uint64_t) buf.timestamp.tv_sec * 1000000 + buf.timestamp.tv_usec;
			fno = (int) ((ts + 16666) / 33333);
			if (verbose && vectors_on)
				printf("  %s buffer %2d: %6u bytes, ts %8llu us, flags %05x\n",
						bcm2835_codec_is_mv_buffer(&buf) ? "mv  " : "h264",
						bcm2835_codec_is_mv_buffer(&buf) ? r->mv_buffers : r->h264_buffers,
						plane.bytesused, (unsigned long long) ts, buf.flags);

			if (bcm2835_codec_is_mv_buffer(&buf))
			{
				++r->mv_buffers;
				if (plane.bytesused != bcm2835_codec_mv_size(width, height))
				{
					if (r->mv_bad_size++ == 0)
						fprintf(stderr, "mvtest: vector buffer %u bytes, expected %zu\n",
								plane.bytesused, bcm2835_codec_mv_size(width, height));
				}
				else
					check_vectors(r, cap_map[buf.index].mem, fno);
				if (ts == last_h264_ts)
					++r->mv_after_h264;
				last_mv_ts = ts;
				if (f_mv)
					fwrite(cap_map[buf.index].mem, 1, plane.bytesused, f_mv);
			}
			else if (plane.bytesused > 0)
			{
				++r->h264_buffers;
				r->h264_bytes += plane.bytesused;
				if (buf.flags & V4L2_BUF_FLAG_TIMECODE)
					++r->h264_with_timecode;
				if (buf.flags & V4L2_BUF_FLAG_KEYFRAME)
					++r->keyframes;
				if (ts == last_mv_ts)
					++r->mv_before_h264;
				last_h264_ts = ts;
				if (f_h264)
					fwrite(cap_map[buf.index].mem, 1, plane.bytesused, f_h264);
			}
			if (xioctl(fd, VIDIOC_QBUF, &buf) < 0)
			{
				perror("mvtest: QBUF capture again");
				goto done;
			}
		}
	}
	result = 0;

	if (stop_after > 0)
		{
		/* Like a program that exits while encoding: close and unmap with
		|  buffers still queued, the release does the stream off. */
		close(fd);
		for (i = 0; i < N_OUT_BUFS; ++i)
			if (out_map[i].mem && out_map[i].mem != MAP_FAILED)
				munmap(out_map[i].mem, out_map[i].length);
		for (i = 0; i < N_CAP_BUFS; ++i)
			if (cap_map[i].mem && cap_map[i].mem != MAP_FAILED)
				munmap(cap_map[i].mem, cap_map[i].length);
		alarm(0);
		return 0;
		}

done:
	type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	xioctl(fd, VIDIOC_STREAMOFF, &type);
	type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	xioctl(fd, VIDIOC_STREAMOFF, &type);
	if (f_h264)
		fclose(f_h264);
	if (f_mv)
		fclose(f_mv);
	close(fd);
	alarm(0);
	return result;
}

/* The kernel log from now on (root only), or -1. */
static int
kmsg_open(void)
	{
	int fd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK);

	if (fd >= 0)
		lseek(fd, 0, SEEK_END);
	return fd;
	}

/* Kernel messages since kmsg_open() that show the driver going wrong. */
static int
kmsg_problems(int fd)
	{
	char	rec[2048];
	ssize_t	n;
	int		bad = 0;

	while ((n = read(fd, rec, sizeof(rec) - 1)) > 0 || (n < 0 && errno == EPIPE))
		{
		if (n <= 0)
			continue;
		rec[n] = '\0';
		if (strstr(rec, "WARNING:") || strstr(rec, "Oops") || strstr(rec, "Unable to handle")
		    || strstr(rec, "Timeout waiting for buffers") || strstr(rec, "BUG:"))
			{
			char *msg = strchr(rec, ';');

			if (bad++ < 5)
				printf("  kernel: %s", msg ? msg + 1 : rec);
			}
		}
	return bad;
	}

int
main(int argc, char **argv)
{
	Result off, on;
	int opt, rc, fail = 0;

	while ((opt = getopt(argc, argv, "d:w:h:n:o:vc:s:")) != -1)
		switch (opt)
		{
		case 'd': device = optarg; break;
		case 'w': width = atoi(optarg); break;
		case 'h': height = atoi(optarg); break;
		case 'n': n_frames = atoi(optarg); break;
		case 'o': out_prefix = optarg; break;
		case 'v': verbose = 1; break;
		case 'c': close_rounds = atoi(optarg); break;
		case 's': close_after = atoi(optarg); break;
		default:
			fprintf(stderr, "usage: mvtest [-d dev] [-w width] [-h height] [-n frames] [-o prefix]\n");
			return 1;
		}
	if ((width & 15) || (height & 15) || width < 128 || height < 128)
	{
		fprintf(stderr, "mvtest: width and height: multiples of 16, at least 128\n");
		return 1;
	}
	/* The square must stay in the picture. */
	if (96 + n_frames * STEP_X + SQUARE > (int) width || 96 + n_frames * STEP_Y + SQUARE > (int) height)
		n_frames = ((int) width - 96 - SQUARE) / STEP_X;

	if ((rc = encode(0, &off)) != 0)
		return rc;
	printf("vectors off: %d h264 buffers (%d bytes, %d key), %d vector buffers, %d h264 with timecode\n",
			off.h264_buffers, off.h264_bytes, off.keyframes, off.mv_buffers, off.h264_with_timecode);
	if (off.mv_buffers || off.h264_with_timecode || off.h264_buffers < n_frames)
	{
		printf("FAIL: with the control off the stream must be H.264 only, one buffer per frame\n");
		fail = 1;
	}

	if ((rc = encode(1, &on)) != 0)
		return rc;
	printf("vectors on:  %d h264 buffers (%d bytes, %d key), %d vector buffers (%d of wrong size)\n",
			on.h264_buffers, on.h264_bytes, on.keyframes, on.mv_buffers, on.mv_bad_size);
	printf("             vector buffer before its h264: %d, after: %d\n",
			on.mv_before_h264, on.mv_after_h264);
	if (on.mv_after_h264 < on.mv_buffers)
		{
		printf("FAIL: every vector buffer must follow its frame's H.264 with the frame's timestamp\n");
		fail = 1;
		}
	if (on.n_in)
		printf("             square moves (+%d, +%d) px/frame; mean vector inside it (%.2f, %.2f)\n",
				STEP_X, STEP_Y, on.sum_in_x / on.n_in, on.sum_in_y / on.n_in);
	printf("             P frames checked %d: square moving in %d, background still in %d\n",
			on.p_frames_checked, on.p_frames_moving, on.p_frames_quiet_bg);

	/* key frames have no motion, and no vector buffer */
	if (on.mv_buffers < n_frames - on.keyframes || on.mv_bad_size || on.h264_with_timecode)
	{
		printf("FAIL: one vector buffer of %zu bytes per frame but key frames expected\n",
				bcm2835_codec_mv_size(width, height));
		fail = 1;
	}
	if (on.h264_buffers < n_frames)
	{
		printf("FAIL: h264 buffers missing with vectors on\n");
		fail = 1;
	}
	if (on.p_frames_checked < n_frames / 2
	    || on.p_frames_moving * 10 < on.p_frames_checked * 8
	    || on.p_frames_quiet_bg * 10 < on.p_frames_checked * 8)
	{
		printf("FAIL: vectors do not show the moving square (need 80 %% of the P frames)\n");
		fail = 1;
	}
	/* 3: close while encoding */
	{
	Result	cut;
	int		k, kfd = kmsg_open(), bad;

	stop_after = close_after > 0 ? close_after : 1;
	for (k = 0; k < close_rounds; ++k)
		if ((rc = encode(1, &cut)) != 0)
			{
			printf("FAIL: encoder for the close test (round %d)\n", k + 1);
			return rc;
			}
	stop_after = 0;
	sleep(1);
	if (kfd < 0)
		printf("close while encoding: %d rounds; kernel log not readable (run with sudo to check it)\n", close_rounds);
	else if ((bad = kmsg_problems(kfd)) > 0)
		{
		printf("FAIL: close while encoding: %d kernel warnings / errors\n", bad);
		fail = 1;
		}
	else
		printf("close while encoding: %d rounds (after %d frames), kernel log clean\n", close_rounds, close_after > 0 ? close_after : 1);
	if (kfd >= 0)
		close(kfd);
	}

	printf("%s\n", fail ? "FAIL" : "PASS");
	return fail;
}
