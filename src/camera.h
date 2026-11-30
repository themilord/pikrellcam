/* PiKrellCam - camera backend (libcamera, camera_libcamera.cpp)
|
|  Replaces the MMAL camera component. Two YUV420 streams come from the camera:
|  "main" at the video size, for the H.264 encoder, stills and the annotation;
|  "lores" at the mjpeg size, for the preview the OSD is drawn on. The Pi's ISP
|  makes both from the sensor in one pass (what the MMAL camera's video port and
|  the preview port + resizer did).
|
|  Each frame goes to the handler in libcamera's thread. The handler gives it
|  back with cam_release() when nothing reads its buffers any more (the H.264
|  encoder reads main from the dmabuf without a copy, so usually that is when
|  the encoder returns it).
|
|  This file is part of PiKrellCam (GPL-3.0-or-later).
*/
#ifndef CAMERA_H
#define CAMERA_H

#include <stddef.h>
#include <stdint.h>

#include "annotate.h"
#include "camcontrols.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct
	{
	I420Image	img;		/* the planes, mapped */
	int			fd;			/* dmabuf with all three planes */
	unsigned	offset;		/* offset of the Y plane in it */
	unsigned	length;		/* bytes of the frame in it from offset (Y + U + V) */
	}
	CamPlanes;

typedef struct
	{
	CamPlanes	main, lores;
	uint64_t	timestamp_us;	/* sensor timestamp (CLOCK_BOOTTIME, see cam_clock_us) */
	unsigned	sequence;
	int			index;			/* buffer index, 0 .. n_buffers - 1, stable per buffer */
	void		*priv;
	}
	CamFrame;

typedef void (*CamFrameHandler)(CamFrame *frame);

typedef struct
	{
	int		video_width, video_height, fps;
	int		lores_width, lores_height;
	int		hflip, vflip;		/* rotation 180 is both */
	int		n_buffers;
	/* set by cam_start(): what the camera really gives */
	int		main_stride, lores_stride;
	}
	CamConfig;

typedef enum
	{
	CAM_BRIGHTNESS,			/* float, cc_brightness() */
	CAM_CONTRAST,			/* float */
	CAM_SATURATION,			/* float */
	CAM_SHARPNESS,			/* float */
	CAM_EXPOSURE_VALUE,		/* float, stops */
	CAM_ANALOGUE_GAIN,		/* float, 0: automatic */
	CAM_EXPOSURE_TIME,		/* int, microseconds, 0: automatic */
	CAM_AE_ENABLE,			/* int, 0 / 1 */
	CAM_AE_EXPOSURE_MODE,	/* int, CcExposureMode */
	CAM_AE_METERING_MODE,	/* int, CcMeteringMode */
	CAM_AWB_ENABLE,			/* int, 0 / 1 */
	CAM_AWB_MODE			/* int, CcAwbMode */
	}
	CamControl;

/* Finds the camera. Returns 0, or -1 when there is none. model gets the
|  sensor name ("imx219", "ov5647", ...), max_* the full sensor size. */
int		cam_init(char *model, size_t model_len, int *max_width, int *max_height);

/* Configures both streams, allocates the buffers and starts the camera.
|  Returns 0 or -1 (logged). */
int		cam_start(CamConfig *config, CamFrameHandler handler);

/* Stops the camera and frees the buffers. Frames not released are dropped:
|  stop whoever still reads them (the H.264 encoder) first. */
void	cam_stop(void);

void	cam_release(CamFrame *frame);

/* Cache maintenance around CPU access to a dmabuf the GPU / ISP also uses:
|  cam_sync(p, 1, write) before, cam_sync(p, 0, write) after. */
void	cam_sync(CamPlanes *planes, int begin, int write);

/* Controls go with the next request (and are kept for a restart). */
void	cam_set_float(CamControl id, float value);
void	cam_set_int(CamControl id, int value);
void	cam_set_crop(const CcCrop *crop);

/* The clock of the frame timestamps, in microseconds. */
uint64_t	cam_clock_us(void);

#ifdef __cplusplus
}
#endif

#endif
