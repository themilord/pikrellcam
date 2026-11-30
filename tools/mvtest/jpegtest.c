/* jpegtest - board test of pikrellcam's hardware JPEG encoder
|  (src/jpeg_v4l2.c on the bcm2835-codec image encoder, /dev/video31).
|
|  Encodes generated I420 frames (a different smooth pattern in each of Y, U
|  and V) at the preview and at the still size, decodes them with libjpeg and
|  compares: picture size, mean error per plane (a wrong stride, plane offset
|  or U/V order shows as a big error), and the last rows and columns (the
|  padding up to the encoder's 16 line blocks). Both sizes are open at the
|  same time, as in pikrellcam (preview thread + still thread). Prints the
|  time per encode next to libjpeg-turbo's (jpeg_enc.c) on the same frame.
|
|  Usage (on the Pi): ./jpegtest [-q quality] [-n encodes] [-o dir]
|    -q  libjpeg scale quality (default 85)
|    -o  write the JPEGs there (preview.jpg, still.jpg, *-sw.jpg)
|    -Q  q1,q2,...: only encode the still size at these qualities into -o
|        (q<N>.jpg), for comparing quantization tables
|  Run with sudo to also check the kernel log.
|  Exit 0: PASS.
*/
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <jpeglib.h>

#include "jpeg_v4l2.h"
#include "jpeg_enc.h"

void
log_printf(char *fmt, ...)
	{
	va_list ap;

	va_start(ap, fmt);
	printf("  log: ");
	vprintf(fmt, ap);
	va_end(ap);
	}

typedef struct
	{
	uint8_t		*data;
	I420Image	img;
	}
	Frame;

static int
tri(int v, int period, int lo, int hi)
	{
	int p = ((v % period) + period) % period;
	int t = p < period / 2 ? p : period - p;

	return lo + (hi - lo) * t * 2 / period;
	}

/* Camera-like stride (rounded up to 64, more than the encoder's 32). */
static void
frame_make(Frame *f, int w, int h)
	{
	int sy = (w + 63) & ~63, suv = sy / 2, x, y;

	f->data = malloc((size_t) sy * h + (size_t) suv * ((h + 1) / 2) * 2);
	f->img.width = w;
	f->img.height = h;
	f->img.stride_y = sy;
	f->img.stride_uv = suv;
	f->img.y = f->data;
	f->img.u = f->data + (size_t) sy * h;
	f->img.v = f->img.u + (size_t) suv * ((h + 1) / 2);
	for (y = 0; y < h; ++y)
		for (x = 0; x < w; ++x)
			f->img.y[(size_t) y * sy + x] = (tri(x, 96, 30, 130) + tri(y, 72, 0, 90));
	for (y = 0; y < (h + 1) / 2; ++y)
		for (x = 0; x < (w + 1) / 2; ++x)
			{
			f->img.u[(size_t) y * suv + x] = tri(x + y, 80, 70, 190);
			f->img.v[(size_t) y * suv + x] = tri(x - 2 * y, 110, 60, 200);
			}
	}

typedef struct
	{
	int		width, height;
	double	err[3];			/* mean absolute error Y, U, V */
	double	edge_err;		/* Y in the last 8 rows and columns */
	}
	Check;

/* Decodes to YCbCr (no colour conversion) and compares with the frame. */
static int
check_jpeg(const unsigned char *jpeg, unsigned long len, const Frame *f, Check *c)
	{
	struct jpeg_decompress_struct	d;
	struct jpeg_error_mgr			jerr;
	unsigned char					*row;
	double							sum[3] = { 0, 0, 0 }, edge = 0;
	long							n_edge = 0;
	int								w = f->img.width, h = f->img.height, x, y;

	memset(c, 0, sizeof(*c));
	d.err = jpeg_std_error(&jerr);
	jpeg_create_decompress(&d);
	jpeg_mem_src(&d, (unsigned char *) jpeg, len);
	if (jpeg_read_header(&d, TRUE) != JPEG_HEADER_OK)
		{
		jpeg_destroy_decompress(&d);
		return -1;
		}
	d.out_color_space = JCS_YCbCr;
	jpeg_start_decompress(&d);
	c->width = d.output_width;
	c->height = d.output_height;
	if (c->width != w || c->height != h || d.output_components != 3)
		{
		jpeg_abort_decompress(&d);
		jpeg_destroy_decompress(&d);
		return 0;
		}
	row = malloc((size_t) w * 3);
	for (y = 0; y < h; ++y)
		{
		jpeg_read_scanlines(&d, &row, 1);
		for (x = 0; x < w; ++x)
			{
			int ey = abs(row[x * 3] - f->img.y[(size_t) y * f->img.stride_y + x]);

			sum[0] += ey;
			sum[1] += abs(row[x * 3 + 1] - f->img.u[(size_t) (y / 2) * f->img.stride_uv + x / 2]);
			sum[2] += abs(row[x * 3 + 2] - f->img.v[(size_t) (y / 2) * f->img.stride_uv + x / 2]);
			if (x >= w - 8 || y >= h - 8)
				{
				edge += ey;
				++n_edge;
				}
			}
		}
	free(row);
	jpeg_finish_decompress(&d);
	jpeg_destroy_decompress(&d);
	for (x = 0; x < 3; ++x)
		c->err[x] = sum[x] / ((double) w * h);
	c->edge_err = edge / n_edge;
	return 0;
	}

static double
now_ms(void)
	{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
	}

static void
write_file(const char *dir, const char *name, const unsigned char *data, unsigned long len)
	{
	char	path[512];
	FILE	*f;

	if (!dir)
		return;
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	if ((f = fopen(path, "wb")) != NULL)
		{
		fwrite(data, 1, len, f);
		fclose(f);
		}
	}

static int
kmsg_open(void)
	{
	int fd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK);

	if (fd >= 0)
		lseek(fd, 0, SEEK_END);
	return fd;
	}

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
		    || strstr(rec, "Timeout") || strstr(rec, "BUG:") || strstr(rec, "bcm2835-codec"))
			{
			char *msg = strchr(rec, ';');

			if (bad++ < 5)
				printf("  kernel: %s", msg ? msg + 1 : rec);
			}
		}
	return bad;
	}

/* Encodes f n times on hw (and once in software), checks the last. */
static int
run_size(const char *name, JpegHw *hw, const Frame *f, int quality, int n, const char *dir)
	{
	unsigned char	*jpeg = NULL, *sw = NULL;
	unsigned long	len = 0, sw_len = 0;
	double			t0, hw_ms, sw_ms, limit = quality >= 80 ? 3.0 : 8.0;
	char			fname[64];
	Check			c, cs;
	int				i, fail = 0;

	t0 = now_ms();
	for (i = 0; i < n; ++i)
		{
		free(jpeg);
		if (jpeg_hw_encode(hw, &f->img, quality, &jpeg, &len) < 0)
			{
			printf("FAIL: %s: hardware encode %d failed\n", name, i + 1);
			return 1;
			}
		}
	hw_ms = (now_ms() - t0) / n;
	t0 = now_ms();
	jpeg_encode_i420(&f->img, quality, &sw, &sw_len);
	sw_ms = now_ms() - t0;

	snprintf(fname, sizeof(fname), "%s.jpg", name);
	write_file(dir, fname, jpeg, len);
	snprintf(fname, sizeof(fname), "%s-sw.jpg", name);
	write_file(dir, fname, sw, sw_len);

	if (check_jpeg(jpeg, len, f, &c) < 0)
		{
		printf("FAIL: %s: the hardware JPEG does not decode\n", name);
		fail = 1;
		}
	else
		{
		check_jpeg(sw, sw_len, f, &cs);
		printf("%s %dx%d q%d: hardware %.1f ms %lu bytes, error Y %.2f U %.2f V %.2f edges %.2f\n",
				name, c.width, c.height, quality, hw_ms, len, c.err[0], c.err[1], c.err[2], c.edge_err);
		printf("%*s  libjpeg  %.1f ms %lu bytes, error Y %.2f U %.2f V %.2f edges %.2f\n",
				(int) strlen(name), "", sw_ms, sw_len, cs.err[0], cs.err[1], cs.err[2], cs.edge_err);
		if (c.width != f->img.width || c.height != f->img.height)
			{
			printf("FAIL: %s: JPEG is %dx%d, frame %dx%d\n", name, c.width, c.height,
					f->img.width, f->img.height);
			fail = 1;
			}
		else
			for (i = 0; i < 3; ++i)
				if (c.err[i] > limit || (i == 0 && c.edge_err > 2 * limit))
					{
					printf("FAIL: %s: error too big (limit %.1f, edges %.1f)\n", name, limit, 2 * limit);
					fail = 1;
					break;
					}
		}
	free(jpeg);
	free(sw);
	return fail;
	}

int
main(int argc, char **argv)
	{
	const char	*dir = NULL, *sweep = NULL;
	int			quality = 85, n = 20, opt, fail = 0, kfd, bad, i;
	Frame		preview, still;
	JpegHw		*hw_p, *hw_s;

	while ((opt = getopt(argc, argv, "q:n:o:Q:")) != -1)
		switch (opt)
			{
			case 'q': quality = atoi(optarg); break;
			case 'n': n = atoi(optarg) > 0 ? atoi(optarg) : 1; break;
			case 'o': dir = optarg; break;
			case 'Q': sweep = optarg; break;
			default:
				fprintf(stderr, "usage: %s [-q quality] [-n encodes] [-o dir] [-Q q1,q2,..]\n", argv[0]);
				return 2;
			}
	kfd = kmsg_open();
	/* pikrellcam's sizes on the Zero: 800 preview (height not a multiple of
	|  16 after the aspect), 1640x1232 video / still */
	frame_make(&preview, 800, 601);
	frame_make(&still, 1640, 1232);

	if (sweep)
		{
		char *list = strdup(sweep), *s, *save = NULL;

		if (!dir || !(hw_s = jpeg_hw_open(NULL, 1640, 1232)))
			return 2;
		for (s = strtok_r(list, ",", &save); s; s = strtok_r(NULL, ",", &save))
			{
			unsigned char *jpeg;
			unsigned long len;
			char fname[32];

			if (jpeg_hw_encode(hw_s, &still.img, atoi(s), &jpeg, &len) < 0)
				return 1;
			snprintf(fname, sizeof(fname), "q%d.jpg", atoi(s));
			write_file(dir, fname, jpeg, len);
			printf("q%d: %lu bytes\n", atoi(s), len);
			free(jpeg);
			}
		jpeg_hw_close(hw_s);
		return 0;
		}

	hw_p = jpeg_hw_open(NULL, preview.img.width, preview.img.height);
	hw_s = jpeg_hw_open(NULL, still.img.width, still.img.height);
	if (!hw_p || !hw_s)
		{
		printf("FAIL: no hardware JPEG encoder (/dev/video31)\n");
		return 1;
		}
	fail |= run_size("preview", hw_p, &preview, quality, n, dir);
	fail |= run_size("still", hw_s, &still, quality, n > 5 ? 5 : n, dir);
	/* alternating, as when a still is taken while the preview runs */
	for (i = 0; i < 4 && !fail; ++i)
		{
		fail |= run_size("preview", hw_p, &preview, quality, 1, NULL) ;
		fail |= run_size("still", hw_s, &still, 30 + 20 * i, 1, NULL);
		}
	jpeg_hw_close(hw_s);
	jpeg_hw_close(hw_p);

	/* open and close as the still thread does for every still */
	for (i = 0; i < 10 && !fail; ++i)
		{
		unsigned char *jpeg;
		unsigned long len;

		if (!(hw_s = jpeg_hw_open(NULL, still.img.width, still.img.height))
		    || jpeg_hw_encode(hw_s, &still.img, quality, &jpeg, &len) < 0)
			{
			printf("FAIL: open / encode / close round %d\n", i + 1);
			fail = 1;
			}
		else
			free(jpeg);
		jpeg_hw_close(hw_s);
		}

	sleep(1);
	if (kfd < 0)
		printf("kernel log not readable (run with sudo to check it)\n");
	else if ((bad = kmsg_problems(kfd)) > 0)
		{
		printf("FAIL: %d kernel messages\n", bad);
		fail = 1;
		}
	else
		printf("kernel log clean\n");
	printf("%s\n", fail ? "FAIL" : "PASS");
	return fail;
	}
