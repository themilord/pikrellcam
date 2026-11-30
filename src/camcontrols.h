/* PiKrellCam - camera settings mapped to libcamera control values
|
|  The camera settings in pikrellcam.conf, the web page and the OSD keep the
|  MMAL ranges and names they had with the firmware camera stack (brightness
|  0..100, contrast -100..100, exposure_mode "night", white_balance "cloudy"...).
|  These pure functions turn them into the values of the libcamera controls the
|  camera backend sets. No libcamera here, so they can be unit tested on any
|  machine.
|
|  The enums carry libcamera's numeric control values (libcamera/control_ids.h,
|  0.8): camera_libcamera.cpp passes them on unchanged.
|
|  This file is part of PiKrellCam (GPL-3.0-or-later).
*/
#ifndef CAMCONTROLS_H
#define CAMCONTROLS_H

#ifdef __cplusplus
extern "C" {
#endif

/* controls::AeExposureModeEnum */
typedef enum
	{
	CC_EXPOSURE_NORMAL = 0,
	CC_EXPOSURE_SHORT  = 1,
	CC_EXPOSURE_LONG   = 2,
	CC_EXPOSURE_CUSTOM = 3
	}
	CcExposureMode;

/* controls::AeMeteringModeEnum */
typedef enum
	{
	CC_METERING_CENTRE_WEIGHTED = 0,
	CC_METERING_SPOT            = 1,
	CC_METERING_MATRIX          = 2,
	CC_METERING_CUSTOM          = 3
	}
	CcMeteringMode;

/* controls::AwbModeEnum */
typedef enum
	{
	CC_AWB_AUTO         = 0,
	CC_AWB_INCANDESCENT = 1,
	CC_AWB_TUNGSTEN     = 2,
	CC_AWB_FLUORESCENT  = 3,
	CC_AWB_INDOOR       = 4,
	CC_AWB_DAYLIGHT     = 5,
	CC_AWB_CLOUDY       = 6,
	CC_AWB_CUSTOM       = 7
	}
	CcAwbMode;

typedef struct
	{
	int		exposure_mode;		/* CcExposureMode */
	int		auto_exposure;		/* 0: "off", keep the last exposure */
	}
	CcExposure;

typedef struct
	{
	int		awb_mode;			/* CcAwbMode */
	int		auto_awb;			/* 0: "off", keep the last colour gains */
	}
	CcAwb;

typedef struct
	{
	float	x, y, width, height;	/* fractions of the sensor's crop maximum */
	}
	CcCrop;

/* brightness 0..100 (50 normal) -> controls::Brightness -1..1 (0 normal) */
float	cc_brightness(int value);

/* contrast, saturation, sharpness -100..100 (0 normal) -> controls::Contrast,
|  Saturation, Sharpness, where 1.0 is normal: 0..2 */
float	cc_contrast(int value);
float	cc_saturation(int value);
float	cc_sharpness(int value);

/* exposure_compensation -25..25 in 1/6 stops -> controls::ExposureValue (stops) */
float	cc_exposure_value(int value);

/* iso (0 auto) -> controls::AnalogueGain (0: automatic gain) */
float	cc_analogue_gain(int iso);

/* exposure_mode name -> AeExposureMode + auto. Returns 0, or -1 for an
|  unknown name (*out unchanged). */
int		cc_exposure_mode(const char *name, CcExposure *out);

/* metering_mode name -> CcMeteringMode, or -1 */
int		cc_metering_mode(const char *name);

/* white_balance name -> AwbMode + auto. 0 or -1 as cc_exposure_mode(). */
int		cc_awb_mode(const char *name, CcAwb *out);

/* crop "x y width height" in MMAL's 0..65536 units -> fractions, clamped to
|  the picture. Returns 0, or -1 when the text is not four numbers or the area
|  is empty. */
int		cc_crop(const char *setting, CcCrop *out);

/* image_effect name: only "none" is possible with libcamera. Returns 0 for
|  "none", 1 for a known MMAL effect that is not available, -1 unknown. */
int		cc_image_effect(const char *name);

/* A readout mode of the sensor, as libcamera lists it (raw stream sizes), with
|  the highest frame rate it can run at. */
typedef struct
	{
	int		width, height;
	int		bit_depth;
	float	max_fps;
	}
	CcSensorMode;

/* The sensor mode for a video of width x height at fps: of the modes fast
|  enough, the one with the picture's aspect ratio (no crop of the field of view
|  beyond what the picture needs), then one at least as big as the picture (no
|  upscaling): of those the smallest, else the biggest; then the most bits. The firmware camera chose
|  like this by frame rate; libcamera alone goes by size only and takes e.g. the
|  15 fps full mode of an OV5647 for 1640x1232. Returns the index, or -1 when no
|  mode is fast enough (then libcamera chooses). */
int		cc_choose_sensor_mode(const CcSensorMode *modes, int n,
				int width, int height, int fps);

#ifdef __cplusplus
}
#endif

#endif
