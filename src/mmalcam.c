/* PiKrellCam
|
|  Copyright (C) 2015-2020 Bill Wilson    billw@gkrellm.net
|
|  PiKrellCam is free software: you can redistribute it and/or modify it
|  under the terms of the GNU General Public License as published by
|  the Free Software Foundation, either version 3 of the License, or
|  (at your option) any later version.
|
|  PiKrellCam is distributed in the hope that it will be useful, but WITHOUT
|  ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
|  or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public
|  License for more details.
|
|  You should have received a copy of the GNU General Public License
|  along with this program. If not, see http://www.gnu.org/licenses/
|
|  This file is part of PiKrellCam.
*/

/* The camera, the encoders and the frame paths on libcamera and V4L2 (this
|  file kept its MMAL name so that its history stays in one place).
|
|  libcamera frame (camera_libcamera.cpp) --> camera_frame_handler():
|    main  --(annotate drawn in)--> H.264 encoder /dev/video11 (h264_v4l2.c, dmabuf)
|              --> video_h264_data(): circular buffer, recording (as the MMAL
|                  video_h264_encoder_callback did)
|              --> video_motion_vectors(): motion_frame_process() (the
|                  callback's CODECSIDEINFO branch; patched bcm2835-codec)
|          --> on a still request: copy --> still thread: JPEG --> still file
|    lores --> preview copy, display_draw() --> mjpeg thread: JPEG --> mjpeg.jpg
|
|  The firmware did the annotate text, the preview resize and both JPEG
|  encodes on the GPU; here the ISP does the resize (lores stream), the GPU's
|  image encoder the JPEGs (/dev/video31, jpeg_v4l2.c; libjpeg-turbo in
|  jpeg_enc.c when there is none), the CPU the text (annotate.c).
*/

#include "pikrellcam.h"
#include "camera.h"
#include "h264_v4l2.h"
#include "h264_nal.h"
#include "jpeg_enc.h"
#include "jpeg_v4l2.h"
#include "annotate.h"

CameraObject	camera;				/* name: the sensor */
CameraObject	still_jpeg_encoder;	/* file: the still being written */

VideoCircularBuffer video_circular_buffer;

extern char*	mjpeg_server_queue_get(void);
extern void	mjpeg_server_queue_put(char *data, int len);

static boolean      motion_frame_event;

#define	N_CAMERA_BUFFERS	6

static pthread_mutex_t	mjpeg_encoder_frame_count_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned int		mjpeg_encoder_send_frame,
						mjpeg_encoder_recv_frame,
						mjpeg_preview_save_frame;

static pthread_t	video_write_thread_ref;
static int			thread_ret = 1;

static void		camera_destroy_at_exit(void);

static CamConfig	cam_config;
static boolean		camera_running,
					exit_handler_set;


/* ------------------------------------------------------------------------ */
/* Annotate text (drawn by annotate.c, was MMAL_PARAMETER_ANNOTATE)          */

static pthread_mutex_t	annotate_lock = PTHREAD_MUTEX_INITIALIZER;
static char				annotate_text[256];
static AnnotateStyle	annotate_style;
static boolean			annotate_on,
						annotate_frame_number;

static void
annotate_text_update(time_t t_annotate)
	{
	SList           *list;
	AnnotateString  *annotate;
	char            buf[sizeof(annotate_text)];
	char            *s;
	static boolean	motion_info_logged;

	pthread_mutex_lock(&annotate_lock);
	annotate_on = pikrellcam.annotate_enable;
	pthread_mutex_unlock(&annotate_lock);
	if (!pikrellcam.annotate_enable)
		return;
	buf[0] = '\0';
	strftime(buf, sizeof(buf), pikrellcam.annotate_format_string,
						localtime(&t_annotate));

	for (list = pikrellcam.annotate_list; list; list = list->next)
		{
		annotate = (AnnotateString *) list->data;
		if (annotate->prepend)
			asprintf(&s, "%s %s", annotate->string, buf);
		else
			asprintf(&s, "%s %s", buf, annotate->string);
		snprintf(buf, sizeof(buf), "%s", s);
		free(s);
		}
	if (pikrellcam.annotate_show_motion && !motion_info_logged)
		{
		/* The firmware's motion info in the text has no libcamera counterpart */
		log_printf("annotate_show_motion: not available with libcamera\n");
		motion_info_logged = TRUE;
		}

	pthread_mutex_lock(&annotate_lock);
	snprintf(annotate_text, sizeof(annotate_text), "%s", buf);
	annotate_frame_number = pikrellcam.annotate_show_frame;
	annotate_style.text_height = pikrellcam.annotate_text_size;
	annotate_style.text_y = (uint8_t) pikrellcam.annotate_text_brightness;
	if (annotate_style_background(&annotate_style,
				pikrellcam.annotate_text_background_color) < 0)
		annotate_style.background = 0;
	pthread_mutex_unlock(&annotate_lock);
	}

/* The annotate text and style for a frame; FALSE when there is none. */
static boolean
annotate_get(CamFrame *frame, char *text, size_t text_size, AnnotateStyle *style)
	{
	pthread_mutex_lock(&annotate_lock);
	if (!annotate_on || !annotate_text[0])
		{
		pthread_mutex_unlock(&annotate_lock);
		return FALSE;
		}
	if (annotate_frame_number)
		snprintf(text, text_size, "%s %u", annotate_text, frame->sequence);
	else
		snprintf(text, text_size, "%s", annotate_text);
	*style = annotate_style;
	pthread_mutex_unlock(&annotate_lock);
	return TRUE;
	}

static void
annotate_frame(CamFrame *frame)
	{
	char			text[sizeof(annotate_text) + 16];
	AnnotateStyle	style;

	if (!annotate_get(frame, text, sizeof(text), &style))
		return;
	cam_sync(&frame->main, 1, 1);
	annotate_draw(&frame->main.img, text, &style);
	cam_sync(&frame->main, 0, 1);
	}

  /* The firmware drew the annotate text into every camera output, so the web
  |  page's live view had it too: draw it on the preview copy as well, at the
  |  same size relative to the picture.
  */
static void
annotate_preview(CamFrame *frame, I420Image *preview)
	{
	char			text[sizeof(annotate_text) + 16];
	AnnotateStyle	style;
	int				th;

	if (!annotate_get(frame, text, sizeof(text), &style))
		return;
	th = style.text_height > 0 ? style.text_height : 32;
	style.text_height = th * preview->width / frame->main.img.width;
	if (style.text_height < 8)
		style.text_height = 8;
	annotate_draw(preview, text, &style);
	}


/* ------------------------------------------------------------------------ */
/* Copies of frames for the threads that encode JPEG                        */

typedef struct
	{
	uint8_t		*data;
	I420Image	img;
	}
	FrameCopy;

/* A compact I420 copy (stride = width rounded up to 16, which the JPEG
|  encoder reads). Returns 0, or -1 when out of memory. */
static int
frame_copy(FrameCopy *copy, CamPlanes *src)
	{
	int		w = src->img.width, h = src->img.height;
	int		sy = (w + 15) & ~15, suv = sy / 2, row;
	size_t	size = (size_t) sy * h + (size_t) suv * ((h + 1) / 2) * 2;

	if (!copy->data || copy->img.width != w || copy->img.height != h)
		{
		free(copy->data);
		copy->data = malloc(size);
		if (!copy->data)
			return -1;
		}
	copy->img.width = w;
	copy->img.height = h;
	copy->img.stride_y = sy;
	copy->img.stride_uv = suv;
	copy->img.y = copy->data;
	copy->img.u = copy->data + (size_t) sy * h;
	copy->img.v = copy->img.u + (size_t) suv * ((h + 1) / 2);

	cam_sync(src, 1, 0);
	for (row = 0; row < h; ++row)
		memcpy(copy->img.y + (size_t) row * sy, src->img.y + (size_t) row * src->img.stride_y, w);
	for (row = 0; row < (h + 1) / 2; ++row)
		{
		memcpy(copy->img.u + (size_t) row * suv, src->img.u + (size_t) row * src->img.stride_uv, w / 2);
		memcpy(copy->img.v + (size_t) row * suv, src->img.v + (size_t) row * src->img.stride_uv, w / 2);
		}
	cam_sync(src, 0, 0);
	return 0;
	}


  /* Save /run/pikrellcam/mjpeg.jpg into a preview jpeg for later conversion
  |  to a thumb and use in a preview_save command.  Make thumb.th.jpg name.
  */
void
make_preview_pathname(char *media_pathname)
	{
	char	*base, *s, buf[BUFSIZ];

	base = fname_base(media_pathname);
	if (   (s = strstr(base, ".mp4")) != NULL
	    || (s = strstr(base, ".h264")) != NULL
	    || (s = strstr(base, ".jpg")) != NULL
	   )
		{
		*s = '\0';
		snprintf(buf, sizeof(buf), "%s/%s.jpg", pikrellcam.tmpfs_dir, base);
		dup_string(&pikrellcam.preview_pathname, buf);
		*s = '.';
		}
	else
		dup_string(&pikrellcam.preview_pathname, NULL);
	}

static void
preview_save(void)
	{
	FILE	*f_src, *f_dst;
	char	buf[BUFSIZ];
	int		n;

	if (!pikrellcam.preview_pathname)
		return;

	log_printf("  preview save: copy %s -> %s\n",
			pikrellcam.mjpeg_filename, pikrellcam.preview_pathname);

	if ((f_src = fopen(pikrellcam.mjpeg_filename, "r")) != NULL)
		{
		if ((f_dst = fopen(pikrellcam.preview_pathname, "w")) != NULL)
			{
			while ((n = fread(buf, 1, sizeof(buf), f_src)) > 0)
				{
				if (fwrite(buf, 1, n, f_dst) != n)
					break;
				}
			fclose(f_dst);
			}
		fclose(f_src);
		}
	}



/* ------------------------------------------------------------------------ */
/* JPEG: the GPU's image encoder (jpeg_v4l2.c, as MMAL's image_encode was),  */
/* libjpeg-turbo (jpeg_enc.c) when there is none or it went wrong            */

static volatile boolean	jpeg_hw_failed;		/* libjpeg until the camera restarts */

  /* Encodes img with *hw, opened for the size of img when needed and then
  |  kept for the next frame (keep) or closed. mmal_quality: the firmware Q
  |  of the config (mjpeg_quality, still_quality).
  |  On the Pi Zero W the GPU took 6 ms for the 800x601 preview and 20 ms for
  |  a 1640x1232 still, libjpeg-turbo 60 and 250 ms of CPU (2026-11-30).
  */
static int
jpeg_encode(JpegHw **hw, boolean keep, const I420Image *img, int mmal_quality,
			const char *what, unsigned char **out, unsigned long *len)
	{
	int	quality = jpeg_quality_from_mmal(mmal_quality);
	int	r = -1;

	if (*hw && (jpeg_hw_width(*hw) != img->width || jpeg_hw_height(*hw) != img->height))
		{
		jpeg_hw_close(*hw);
		*hw = NULL;
		}
	if (!*hw && !jpeg_hw_failed)
		{
		if ((*hw = jpeg_hw_open(NULL, img->width, img->height)) == NULL)
			{
			jpeg_hw_failed = TRUE;
			log_printf("%s: no hardware JPEG encoder -> libjpeg (more CPU)\n", what);
			}
		else if (keep)
			log_printf("%s: hardware JPEG encoder %dx%d, quality %d (libjpeg scale)\n",
					what, img->width, img->height, quality);
		}
	if (*hw)
		{
		r = jpeg_hw_encode(*hw, img, quality, out, len);
		if (r < 0)
			{
			log_printf("%s: hardware JPEG encode failed -> libjpeg\n", what);
			jpeg_hw_failed = TRUE;
			jpeg_hw_close(*hw);
			*hw = NULL;
			}
		}
	if (r < 0)
		r = jpeg_encode_i420(img, quality, out, len);
	if (!keep && *hw)
		{
		jpeg_hw_close(*hw);
		*hw = NULL;
		}
	return r;
	}


/* ------------------------------------------------------------------------ */
/* mjpeg preview (was the mjpeg_encoder component and mjpeg_callback)        */

static pthread_t		mjpeg_thread;
static pthread_mutex_t	mjpeg_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t	mjpeg_cond = PTHREAD_COND_INITIALIZER;
static FrameCopy		preview_copy;
static boolean			preview_busy,		/* the thread has preview_copy */
						mjpeg_thread_started;

/* One encoded preview frame: write mjpeg.jpg (via .part and rename, for the
|  web page), feed the mjpeg tcp server, save a preview when asked.
|  Was mjpeg_callback() at FRAME_END, with the whole JPEG in one piece. */
static void
mjpeg_frame_done(unsigned char *jpeg, unsigned long len)
	{
	static struct timeval	timer;
	static char				*fname_part;
	int						utime;
	boolean					do_preview_save;
	FILE					*file;
	char					*tcp_buf;

	if (!fname_part)
		asprintf(&fname_part, "%s.part", pikrellcam.mjpeg_filename);

	if ((tcp_buf = mjpeg_server_queue_get()) != NULL)
		{
		memcpy(tcp_buf, jpeg, len);
		mjpeg_server_queue_put(tcp_buf, len);
		}

	pthread_mutex_lock(&mjpeg_encoder_frame_count_lock);
	++mjpeg_encoder_recv_frame;
	if (mjpeg_encoder_recv_frame > mjpeg_encoder_send_frame)
		mjpeg_encoder_recv_frame = mjpeg_encoder_send_frame; /* should not happen */
	do_preview_save = (mjpeg_preview_save_frame > 0
		    && mjpeg_encoder_recv_frame >= mjpeg_preview_save_frame);
	if (do_preview_save)
		mjpeg_preview_save_frame = 0;
	pthread_mutex_unlock(&mjpeg_encoder_frame_count_lock);

	if (pikrellcam.debug_fps && (utime = micro_elapsed_time(&timer)) > 0)
		printf("mjpeg_encoder fps %d\n", 1000000 / utime);

	if ((file = fopen(fname_part, "w")) == NULL)
		{
		log_printf("mjpeg: could not open %s file. %m", fname_part);
		return;
		}
	if (fwrite(jpeg, 1, len, file) != len)
		{
		log_printf("mjpeg: %s file write error.  %m\n", fname_part);
		exit(1);
		}
	fclose(file);
	rename(fname_part, pikrellcam.mjpeg_filename);

	if (do_preview_save)
		{
		preview_save();
		if (pikrellcam.do_thumb_convert)
			thumb_convert();
		pikrellcam.do_thumb_convert = FALSE;

		if (pikrellcam.do_motion_still)
			{
			event_add("event_motion_still_capture", pikrellcam.t_now,
					0, event_motion_still_capture, NULL);
			pikrellcam.do_motion_still = FALSE;
			}
		}
	}

static void *
mjpeg_thread_func(void *arg)
	{
	unsigned char	*jpeg;
	unsigned long	len;
	JpegHw			*hw = NULL;		/* kept: one preview size until a restart */

	(void) arg;
	pthread_mutex_lock(&mjpeg_lock);
	for (;;)
		{
		while (!preview_busy)
			pthread_cond_wait(&mjpeg_cond, &mjpeg_lock);
		pthread_mutex_unlock(&mjpeg_lock);

		if (jpeg_encode(&hw, TRUE, &preview_copy.img, pikrellcam.mjpeg_quality,
					"mjpeg", &jpeg, &len) == 0)
			{
			mjpeg_frame_done(jpeg, len);
			free(jpeg);
			}
		else
			log_printf("mjpeg: JPEG encode failed\n");

		pthread_mutex_lock(&mjpeg_lock);
		preview_busy = FALSE;
		}
	return NULL;
	}

  /* A lores frame for the preview: draw the OSD on a copy and hand it to the
  |  mjpeg thread. Was I420_video_callback(); "stalled" is now: the thread is
  |  still encoding the frame before.
  */
static void
preview_frame(CamFrame *frame)
	{
	boolean	busy;

	pthread_mutex_lock(&mjpeg_lock);
	busy = preview_busy;
	pthread_mutex_unlock(&mjpeg_lock);

	if (!busy && frame_copy(&preview_copy, &frame->lores) == 0)
		{
		annotate_preview(frame, &preview_copy.img);
		display_draw(preview_copy.img.y);

		pthread_mutex_lock(&mjpeg_encoder_frame_count_lock);
		++mjpeg_encoder_send_frame;
		if (pikrellcam.do_preview_save)
			mjpeg_preview_save_frame = mjpeg_encoder_send_frame;
		pthread_mutex_unlock(&mjpeg_encoder_frame_count_lock);

		pikrellcam.do_preview_save = FALSE;
		if (pikrellcam.mjpeg_stall_count > 0)
			--pikrellcam.mjpeg_stall_count;

		pthread_mutex_lock(&mjpeg_lock);
		preview_busy = TRUE;
		pthread_cond_signal(&mjpeg_cond);
		pthread_mutex_unlock(&mjpeg_lock);
		}
	else
		{
		++pikrellcam.mjpeg_stall_count;
		if (pikrellcam.do_preview_save)
			log_printf("%s: encoder is stalled -> preview save delayed\n",
					fname_base(pikrellcam.video_pathname));
		if (pikrellcam.debug)
			printf("mjpeg encoder stalled (%d) -> skipping preview frame.\n",
				   pikrellcam.mjpeg_stall_count);
		}
	}


/* ------------------------------------------------------------------------ */
/* Stills and timelapse (was the camera capture port, still_jpeg_encoder and  */
/* still_jpeg_callback). The still is the next video frame, at video size.    */

static volatile boolean	still_frame_wanted;
static FrameCopy		still_copy;

  /* The still file is written: the events that still_jpeg_callback() ran at
  |  FRAME_END.
  */
static void
still_jpeg_done(int bytes_written)
	{
	fclose(still_jpeg_encoder.file);

	if (pikrellcam.motion_still_capture_event)
		motion_events_write(&motion_frame, MOTION_EVENTS_STILL, 0);

	if (pikrellcam.still_capture_event)
		{
		event_add("still capture command", pikrellcam.t_now, 0,
				event_still_capture_cmd,
				pikrellcam.on_still_capture_cmd);
		if (pikrellcam.check_media_diskfree)
			event_add("still diskfree percent", pikrellcam.t_now, 0,
					event_still_diskfree_percent, PIKRELLCAM_STILL_SUBDIR);
		}
	else if (pikrellcam.timelapse_capture_event)
		{
		if (bytes_written > 0)
			time_lapse.sequence += 1;
		else if (pikrellcam.timelapse_jpeg_last)
			{
			unlink(pikrellcam.timelapse_jpeg_last);
			dup_string(&pikrellcam.timelapse_jpeg_last, "failed");
			}
		if (pikrellcam.check_media_diskfree)
			event_add("still diskfree percent", pikrellcam.t_now, 0,
					event_still_diskfree_percent,
					PIKRELLCAM_TIMELAPSE_SUBDIR);
		}

	pikrellcam.motion_still_capture_event = FALSE;
	pikrellcam.still_capture_event = FALSE;
	pikrellcam.timelapse_capture_event = FALSE;
	pikrellcam.state_modified = TRUE;
	still_jpeg_encoder.file = NULL;
	}

static void *
still_thread_func(void *arg)
	{
	unsigned char	*jpeg;
	unsigned long	len;
	int				bytes_written = 0;
	JpegHw			*hw = NULL;		/* only for this still: frees the GPU memory */

	(void) arg;
	if (jpeg_encode(&hw, FALSE, &still_copy.img, pikrellcam.camera_adjust.still_quality,
				"still", &jpeg, &len) == 0)
		{
		bytes_written = (int) fwrite(jpeg, 1, len, still_jpeg_encoder.file);
		free(jpeg);
		if (bytes_written != (int) len)
			{
			log_printf("still: file write error.  %m\n");
			exit(1);
			}
		}
	else
		log_printf("still: JPEG encode failed\n");
	still_jpeg_done(bytes_written);
	return NULL;
	}

static void
still_frame(CamFrame *frame)
	{
	pthread_t	thread;

	still_frame_wanted = FALSE;
	if (!still_jpeg_encoder.file)
		return;
	if (frame_copy(&still_copy, &frame->main) < 0
	    || pthread_create(&thread, NULL, still_thread_func, NULL) != 0)
		{
		log_printf("still: no memory or thread\n");
		still_jpeg_done(0);
		return;
		}
	pthread_detach(thread);
	}

  /* still_capture() and timelapse_capture() opened still_jpeg_encoder.file:
  |  the next frame goes into it.
  */
boolean
still_frame_capture(void)
	{
	if (!camera_running)
		return FALSE;
	still_frame_wanted = TRUE;
	return TRUE;
	}


/* ------------------------------------------------------------------------ */
/* Frames from the camera                                                    */

static void
camera_frame_handler(CamFrame *frame)
	{
	static int	preview_count;
	boolean		do_preview;

	annotate_frame(frame);

	if (still_frame_wanted)
		still_frame(frame);

	/* The preview frames are the ones the motion vectors were just processed
	|  for (motion_frame_event, set in video_motion_vectors()), so that the OSD
	|  draws them on the right frame. Without vectors: every mjpeg_divider-th.
	*/
	if (h264_vectors_active())
		{
		do_preview = motion_frame_event;
		motion_frame_event = FALSE;
		}
	else
		{
		do_preview = (++preview_count >= pikrellcam.mjpeg_divider);
		if (do_preview)
			preview_count = 0;
		}
	if (do_preview)
		preview_frame(frame);

	if (h264_encode(frame->index, frame->main.fd, frame->main.offset,
				frame->main.length, frame->timestamp_us, frame) < 0)
		cam_release(frame);
	}

static void
h264_input_done(void *token)
	{
	cam_release((CamFrame *) token);
	}


/* ------------------------------------------------------------------------ */
/* H.264 data and motion vectors (was video_h264_encoder_callback)            */

void
video_circular_buffer_init()
	{
	VideoCircularBuffer *vcb = &video_circular_buffer;
	int					i, seconds, size;

	/* When waiting for motion, we need at least pre_capture in the circular
	|  buffer, and after motion recording starts, we need the event_gap time
	|  in the buffer.  So make sure either will fit.
	*/
	seconds = MAX(pikrellcam.motion_times.event_gap,
							pikrellcam.motion_times.pre_capture) + 5;
	vcb->seconds = seconds;

	size = pikrellcam.camera_adjust.video_bitrate * seconds / 8;
	if (size != vcb->size)
		{
		if (vcb->data)
			free(vcb->data);
		vcb->data = (int8_t *) malloc(size);
		log_printf("video circular buffer - %.2f MB (%d seconds, %.1f Mbits/sec)\n",
				(float) size / 1000000.0, seconds,
				(double)pikrellcam.camera_adjust.video_bitrate / 1000000.0);
		}
	vcb->size = size;
	vcb->head = vcb->tail = 0;

	if (!vcb->data)
		{
		log_printf("Aborting because video circular buffer malloc() failed.\n");
		exit(1);
		}

	vcb->cur_frame_index = -1;
	vcb->pre_frame_index = 0;
	vcb->in_keyframe = FALSE;
	for (i = 0; i < KEYFRAME_SIZE; ++i)
		{
		vcb->key_frame[i].position = 0;
		vcb->key_frame[i].audio_position = 0;
		vcb->key_frame[i].t_frame = 0;
		vcb->key_frame[i].frame_count = 0;
		}
	}

  /* Write circular buffer data from the tail to head and upate the tail.
  |  Use thread so writes will be outside of h264 callback.
  */
static void *
video_write_thread(void *ptr)
	{
	VideoCircularBuffer	*vcb = &video_circular_buffer;
	int		head, tail;

	while (1)
		{
		pthread_mutex_lock(&vcb->mutex);
		head = vcb->head;
		tail = vcb->tail;
		if (   vcb->file
		    && (   (vcb->state & VCB_STATE_MOTION_RECORD)
		        || (vcb->state & VCB_STATE_LOOP_RECORD)
		        || (vcb->state & VCB_STATE_MANUAL_RECORD)
		       )
		    && tail != head
			&& !vcb->record_hold
		   )
			vcb->file_writing = TRUE;
		else
			{
			vcb->file_writing = FALSE;
			pthread_mutex_unlock(&vcb->mutex);
			usleep(2000000 / pikrellcam.camera_adjust.video_fps);
			continue;
			}
		pthread_mutex_unlock(&vcb->mutex);

		if (tail < head)
			{
			fwrite(vcb->data + tail, head - tail, 1, vcb->file);
			pikrellcam.video_size += head - tail;
			}
		else
			{
			fwrite(vcb->data + tail, vcb->size - tail, 1, vcb->file);
			fwrite(vcb->data, head, 1, vcb->file);
			pikrellcam.video_size += head + vcb->size - tail;
			}
		vcb->tail = head;
		vcb->file_writing = FALSE;
		}
	return NULL;
	}

void
start_video_thread(void)
	{
	thread_ret = pthread_create(&video_write_thread_ref, NULL,
					video_write_thread, NULL);
	}

static boolean
h264_header_save(const uint8_t *data, int len)
	{
	VideoCircularBuffer *vcb = &video_circular_buffer;

	if (vcb->h264_header_position + len > H264_MAX_HEADER_SIZE)
		{
		log_printf("h264 header bytes error (%d bytes).\n", len);
		return FALSE;
		}
	else
		{
		/* Save header bytes to write to .mp4 video files
		*/
		memcpy(vcb->h264_header + vcb->h264_header_position, data, len);
		vcb->h264_header_position += len;
		}
	return TRUE;
	}

static int	vectors_fps_count;

static void
video_motion_vectors(const uint8_t *data, int len, uint64_t pts)
	{
	VideoCircularBuffer *vcb = &video_circular_buffer;
	int					n;

	(void) pts;
	pthread_mutex_lock(&vcb->mutex);
	if (vcb->state == VCB_STATE_RESTARTING)
		vectors_fps_count = 0;
	else if (++vectors_fps_count >= pikrellcam.mjpeg_divider)
		{
		motion_frame_event = TRUE;		/* synchronize with the preview frame */
		vectors_fps_count = 0;
		/* motion_frame is one macroblock row taller than the encoder's
		|  vectors when the height is a multiple of 16 */
		n = len < motion_frame.vectors_size ? len : motion_frame.vectors_size;
		memcpy(motion_frame.vectors, data, n);
		if (n < motion_frame.vectors_size)
			memset((char *) motion_frame.vectors + n, 0, motion_frame.vectors_size - n);
		motion_frame_process(vcb, &motion_frame);
		}
	pthread_mutex_unlock(&vcb->mutex);
	}

static void
video_h264_data(const uint8_t *data, int len, int keyframe, uint64_t pts)
	{
	VideoCircularBuffer *vcb = &video_circular_buffer;
	AudioCircularBuffer	*acb = &audio_circular_buffer;
	MotionFrame		*mf = &motion_frame;
	KeyFrame		*kf;
	int				i, end_space, t_elapsed, audio_head, header_len;
	int				t_usec, dt_frame;
	boolean			force_stop, pending_loop_stop = FALSE;
	static int		pause_frame_count_adjust;
	static time_t	t_sec, t_prev;
	uint64_t		t64_now;
	static int		t_annotate, t_key_frame;
	static struct timeval	tv;
	static uint64_t	t0_stc, pts_prev, cur_pts;
	static boolean	prev_pause;

	/* SPS / PPS come in front of the first key frame: keep them as the header
	|  (MMAL sent them in a CONFIG buffer of their own).
	*/
	if (keyframe && vcb->h264_header_position == 0
	    && (header_len = h264_header_length(data, len)) > 0
	    && h264_header_save(data, header_len))
		{
		/* saved: the files get it from vcb->h264_header; else it stays in the stream */
		data += header_len;
		len -= header_len;
		}
	if (vcb->state == VCB_STATE_RESTARTING || len <= 0)
		return;

	vcb->t_cur = pikrellcam.t_now;
	audio_head = acb->head;

	if (pts > 0)
		{
		cur_pts = pts;
		if (pikrellcam.t_now > tv.tv_sec + 10)
			{	/* Rarely, but time skew can change if ntp updates. */
			gettimeofday(&tv, NULL);
			t0_stc = cam_clock_us();	/* the clock of the frame timestamps */
			t0_stc = (uint64_t) tv.tv_sec * 1000000LL + (uint64_t) tv.tv_usec - t0_stc;
			}

		/* Skew adjust to the system clock to get second transitions.
		|  Annotate times need to be set early to get displayed time synced
		|  with system time.  Needs >2 frames + offset to get it to work over
		|  range of fps values.
		|  Key frames can be delivered one frame after a request, so request
		|  within 1 1/2 frames before second time transitions.
		*/
		t64_now = t0_stc + pts;
		t_sec = (int) (t64_now / 1000000LL);
		t_usec = (int) (t64_now % 1000000LL);
		dt_frame = 1000000 / pikrellcam.camera_adjust.video_fps;

		if (   t_annotate < t_sec
		    && t_usec > 900000 - 5 * dt_frame / 2
		   )
			{
			t_annotate = t_sec;
			annotate_text_update(t_annotate + 1);
			}

		if (   vcb->state & VCB_STATE_LOOP_RECORD
		    && vcb->record_elapsed_time >= vcb->max_record_time - 8
		   )
			pending_loop_stop = TRUE;

		if (   (vcb->state == VCB_STATE_NONE || vcb->pause || pending_loop_stop)
		    && t_key_frame < t_sec
		    && t_usec > 1000000 - 3 * dt_frame / 2
		   )
			{
			t_key_frame = t_sec;
			h264_request_keyframe();
			}
//		if (   keyframe
//		         && vcb->t_cur < t_sec
//		        )
			vcb->t_cur = t_sec;
		}

	pthread_mutex_lock(&vcb->mutex);

		{
		if (  (keyframe)
		    && !vcb->in_keyframe
		   )
			{
			/* Keep key_frame[cur_frame_index] always pointing to the latest
			|  keyframe (this one) in the video buffer.  Then adjust the
			|  key_frame[pre_frame_index] to point to a keyframe
			|  in the video buffer that is pre_capture time behind.
			|  If paused, always keep tail pointing to the latest keyframe.
			*/
			vcb->in_keyframe = TRUE;
			vcb->cur_frame_index = (vcb->cur_frame_index + 1) % KEYFRAME_SIZE;
			kf = &vcb->key_frame[vcb->cur_frame_index];

			kf->position = vcb->head;
			kf->audio_position = audio_head;
			kf->frame_count = 0;
			pause_frame_count_adjust = 0;

			if (pikrellcam.audio_debug & 0x4)
				printf("  keyframe[%d] audio: %d\n",
						vcb->cur_frame_index, audio_head);

			if (vcb->pause && vcb->state == VCB_STATE_MANUAL_RECORD)
				{
				vcb->tail = vcb->head;
				audio_buffer_set_record_head_tail(acb, audio_head, audio_head);
				pts_prev = pts;
				}
			kf->t_frame = vcb->t_cur;
			kf->frame_pts = pts;
			while (vcb->t_cur - vcb->key_frame[vcb->pre_frame_index].t_frame
						 > pikrellcam.motion_times.pre_capture)
				{
				vcb->pre_frame_index = (vcb->pre_frame_index + 1) % KEYFRAME_SIZE;
				if (vcb->pre_frame_index == vcb->cur_frame_index)
					break;
				}
			}
		if (vcb->cur_frame_index < 0)
			{
			pthread_mutex_unlock(&vcb->mutex);
			return;
			}
		if (TRUE /* one frame per buffer */)
			{
			vcb->in_keyframe = FALSE;
			i = vcb->pre_frame_index; 
			while (1)
				{
				vcb->key_frame[i].frame_count += 1;
				if (i++ == vcb->cur_frame_index)
					break;
				i %= KEYFRAME_SIZE;
				}
			if (   (vcb->state & VCB_STATE_MOTION_RECORD)
			    || (vcb->state & VCB_STATE_LOOP_RECORD)
			    || vcb->state == VCB_STATE_MANUAL_RECORD
			   )
				{
				if (!vcb->pause)
					vcb->frame_count += 1;
				else
					pause_frame_count_adjust += 1;
				}
			}

		if (t_sec > t_prev)
			{
			if (!vcb->pause)
				vcb->record_elapsed_time += (int) (t_sec - t_prev);
			t_prev = t_sec;
			}

		if (vcb->state == VCB_STATE_MOTION_RECORD_START)
			{
			/* Write mp4 header and set tail to beginning of pre_capture
			|  video data, then write the entire pre_capture time data.
			|  The keyframe data we collected above keeps a pointer to
			|  video data close to the pre_capture time we want.
			*/
			fwrite(vcb->h264_header, 1, vcb->h264_header_position, vcb->file);
			pikrellcam.video_header_size = vcb->h264_header_position;
			pikrellcam.video_size = vcb->h264_header_position;

			kf = &vcb->key_frame[vcb->record_start_frame_index];
			vcb->tail = kf->position;
//			video_buffer_write(vcb);

			vcb->frame_count = kf->frame_count;
			vcb->video_frame_count = vcb->frame_count;
			vcb->state = VCB_STATE_MOTION_RECORD;

			if (pikrellcam.audio_debug & 0x4)
				printf("video pre-capture frames:%d\n", vcb->video_frame_count);
			vcb->last_pts = cur_pts;
			audio_buffer_set_record_head_tail(acb, audio_head, kf->audio_position);

			if (mf->fifo_trigger_time_limit > 0)
				{
				pikrellcam.motion_sync_time = vcb->t_cur
				                              + mf->fifo_trigger_time_limit;
				vcb->max_record_time = mf->fifo_trigger_time_limit;
				}
			else
				{
				pikrellcam.motion_sync_time = vcb->t_cur
				                      + pikrellcam.motion_times.post_capture;
				vcb->max_record_time = pikrellcam.motion_record_time_limit;
				}
			}

		if (   vcb->state == VCB_STATE_MANUAL_RECORD_START
		    || vcb->state == VCB_STATE_LOOP_RECORD_START
		   )
			{
			/* Write mp4 header and set tail to most recent keyframe.
			|  So manual records may have up to about a sec pre_capture.
			*/
			fwrite(vcb->h264_header, 1, vcb->h264_header_position, vcb->file);
			pikrellcam.video_header_size = vcb->h264_header_position;
			pikrellcam.video_size = vcb->h264_header_position;

			kf = &vcb->key_frame[vcb->record_start_frame_index];
			vcb->tail = kf->position;
//			video_buffer_write(vcb);
			vcb->frame_count = kf->frame_count;
			vcb->state = (vcb->state == VCB_STATE_LOOP_RECORD_START)
					? VCB_STATE_LOOP_RECORD : VCB_STATE_MANUAL_RECORD;

			if (pikrellcam.audio_debug & 0x4)
				printf("video pre-capture frames:%d\n", vcb->video_frame_count);
			vcb->last_pts = cur_pts;
			audio_buffer_set_record_head_tail(acb, audio_head, kf->audio_position);

			pts_prev = 0;
			}

		if (h264_conn_status == H264_TCP_SEND_HEADER) 
			tcp_send_h264_header(vcb->h264_header, vcb->h264_header_position);

		/* Save video data into the circular buffer.
		*/
		end_space = vcb->size - vcb->head;
		if (len <= end_space)
			{
			memcpy(vcb->data + vcb->head, data, len);
			if(h264_conn_status == H264_TCP_SEND_DATA) 
				tcp_send_h264_data("data 1",vcb->data + vcb->head, len);
			}
		else
			{
			memcpy(vcb->data + vcb->head, data, end_space);
			memcpy(vcb->data, data + end_space, len - end_space);
			if (h264_conn_status == H264_TCP_SEND_DATA) 
      			{
				tcp_send_h264_data("data 2",vcb->data + vcb->head, end_space);
				tcp_send_h264_data("data 3",vcb->data, len - end_space);
				}
			}
		vcb->head = (vcb->head + len) % vcb->size;

		/* And write video data to a video file according to record state.
		|  Record time limit (if any) does not include pre capture times or
		|  manual paused time which is accounted for in record_elapsed_time.
		*/
		force_stop = FALSE;
		if (vcb->max_record_time > 0)
			{
			t_elapsed = vcb->record_elapsed_time;
			if (vcb->state == VCB_STATE_MOTION_RECORD)
				t_elapsed -= (mf->fifo_trigger_pre_capture > 0) ?
							  mf->fifo_trigger_pre_capture
							: pikrellcam.motion_times.pre_capture;
			else if (vcb->state == VCB_STATE_MANUAL_RECORD)
				t_elapsed -= vcb->manual_pre_capture;

			if (t_elapsed >= vcb->max_record_time)
				{
				if (vcb->state & VCB_STATE_LOOP_RECORD)
					pikrellcam.loop_next_keyframe = vcb->cur_frame_index;
				force_stop = TRUE;
				}
			}
		if (vcb->state & VCB_STATE_LOOP_RECORD)
			{
			if (pts > 0)
				vcb->last_pts = pts;
			vcb->video_frame_count = vcb->frame_count;
			audio_buffer_set_record_head(acb, audio_head);
//			video_buffer_write(vcb);
			if (force_stop)
				video_record_stop(vcb);
			}
		else if (vcb->state == VCB_STATE_MANUAL_RECORD)
			{
			if (!vcb->pause)
				{
				if (pts > 0)
					{
					if (pts_prev > 0)
						vcb->last_pts += pts - pts_prev;
					else
						vcb->last_pts = pts;
					pts_prev = pts;
					}
				i = 0;
				if (prev_pause)
					{
					vcb->frame_count += pause_frame_count_adjust;
					i = audio_frames_offset_from_video(acb);

					if (pikrellcam.audio_debug & 0x4)
						printf("Pause stop  - frame_count_adjust:%d frame_count:%d i:%d time_usec:%d\n",
							pause_frame_count_adjust, vcb->frame_count, i,
							(int)(vcb->last_pts - pikrellcam.video_start_pts));

					pause_frame_count_adjust = 0;
					}
				vcb->video_frame_count = vcb->frame_count;
				if (i >= 0)		/* No adjust if sound leads video */
					audio_buffer_set_record_head(acb, audio_head);
				else
					audio_buffer_set_record_head_tail(acb, audio_head, i);
				vcb->record_hold = FALSE;
//				video_buffer_write(vcb);
				}
			else
				{
				vcb->record_hold = TRUE;
				if ((pikrellcam.audio_debug & 0x4) && !prev_pause)
					printf("Pause start - frame_count:%d pause_frame_count:%d time_usec:%d\n",
						vcb->frame_count, pause_frame_count_adjust,
						(int)(vcb->last_pts - pikrellcam.video_start_pts));
				}
			prev_pause = vcb->pause;
	
			if (force_stop)
				video_record_stop(vcb);
			}
		else if (vcb->state == VCB_STATE_MOTION_RECORD)
			{
			/* Always write until we reach motion_sync time (which is last
			|  motion detect time + post_capture time), then hold during
			|  event_gap time.  Motion events during event_gap time will bump
			|  motion_sync_time and event_gap expiration time higher thus
			|  triggering more writes up to the new sync_time.
			|  If there is not another motion event, event_gap time will be
			|  reached and we stop recording with the post_capture time
			|  already written.
			*/
			if (vcb->t_cur <= pikrellcam.motion_sync_time)
				{
				if (pts > 0)
					vcb->last_pts = pts;
				vcb->video_frame_count = vcb->frame_count;
				vcb->record_hold = FALSE;
//				video_buffer_write(vcb);
				audio_buffer_set_record_head(acb, audio_head);
				}
			else
				vcb->record_hold = TRUE;

			if (   force_stop
		        || (   mf->fifo_trigger_time_limit == 0
			        && vcb->t_cur >=   pikrellcam.motion_last_detect_time
			                         + pikrellcam.motion_times.event_gap
			       )
		       )
				{
				video_record_stop(vcb);
				}
			}
		}
	pthread_mutex_unlock(&vcb->mutex);
	}


/* ------------------------------------------------------------------------ */
/* Start and stop (were camera_create / camera_object_destroy and the        */
/* component connections in camera_start)                                    */

boolean
camera_create(void)
	{
	char		model[64];
	H264Config	h264;

	if (cam_init(model, sizeof(model), &pikrellcam.camera_width_max,
				&pikrellcam.camera_height_max) < 0)
		return FALSE;
	dup_string(&camera.name, model);
	log_printf("camera info: %s  max width: %d  max height: %d\n",
				camera.name,
				pikrellcam.camera_width_max, pikrellcam.camera_height_max);

	video_circular_buffer.h264_header_position = 0;
	jpeg_hw_failed = FALSE;		/* try the GPU's JPEG encoder again */

	memset(&cam_config, 0, sizeof(cam_config));
	cam_config.video_width = pikrellcam.camera_config.video_width;
	cam_config.video_height = pikrellcam.camera_config.video_height;
	cam_config.fps = pikrellcam.camera_adjust.video_fps;
	cam_config.lores_width = pikrellcam.mjpeg_width;
	cam_config.lores_height = pikrellcam.mjpeg_height;
	camera_flips(&cam_config.hflip, &cam_config.vflip);
	cam_config.n_buffers = N_CAMERA_BUFFERS;

	if (cam_start(&cam_config, camera_frame_handler) < 0)
		return FALSE;
	if (   cam_config.video_width != pikrellcam.camera_config.video_width
	    || cam_config.video_height != pikrellcam.camera_config.video_height
	    || cam_config.lores_width != pikrellcam.mjpeg_width
	    || cam_config.lores_height != pikrellcam.mjpeg_height)
		{
		/* motion_frame, the OSD and the mp4 sizes are made for the asked sizes */
		log_printf("camera gives %dx%d / %dx%d instead of %dx%d / %dx%d\n",
				cam_config.video_width, cam_config.video_height,
				cam_config.lores_width, cam_config.lores_height,
				pikrellcam.camera_config.video_width, pikrellcam.camera_config.video_height,
				pikrellcam.mjpeg_width, pikrellcam.mjpeg_height);
		cam_stop();
		return FALSE;
		}

	if (!mjpeg_thread_started)
		{
		if (pthread_create(&mjpeg_thread, NULL, mjpeg_thread_func, NULL) != 0)
			{
			log_printf("mjpeg thread create failed\n");
			cam_stop();
			return FALSE;
			}
		mjpeg_thread_started = TRUE;
		}

	memset(&h264, 0, sizeof(h264));
	h264.width = cam_config.video_width;
	h264.height = cam_config.video_height;
	h264.stride = cam_config.main_stride;
	h264.fps = pikrellcam.camera_adjust.video_fps;
	h264.bitrate = pikrellcam.camera_adjust.video_bitrate;
	h264.n_slots = cam_config.n_buffers;
	h264.inline_vectors = TRUE;
	if (h264_start(&h264, video_h264_data, video_motion_vectors, h264_input_done) < 0)
		{
		cam_stop();
		return FALSE;
		}
	camera_running = TRUE;
	if (!exit_handler_set)
		{
		atexit(camera_destroy_at_exit);
		exit_handler_set = TRUE;
		}
	return TRUE;
	}

  /* Any exit() once the camera runs: stop encoder and camera before the C++
  |  static destructors (registered before main, so they run after this) tear
  |  down libcamera's camera manager; with the camera streaming that hung.
  */
static void
camera_destroy_at_exit(void)
	{
	camera_destroy();
	}

void
camera_destroy(void)
	{
	camera_running = FALSE;
	still_frame_wanted = FALSE;
	h264_stop();		/* gives every frame it holds back first */
	cam_stop();
	}
