/* PiKrellCam - camera settings mapped to libcamera control values
|  (see camcontrols.h)
|
|  This file is part of PiKrellCam (GPL-3.0-or-later).
*/
#include <stdio.h>
#include <string.h>

#include "camcontrols.h"

static int
clamp_int(int v, int lo, int hi)
	{
	return v < lo ? lo : (v > hi ? hi : v);
	}

static float
clamp_float(float v, float lo, float hi)
	{
	return v < lo ? lo : (v > hi ? hi : v);
	}

float
cc_brightness(int value)
	{
	return (clamp_int(value, 0, 100) - 50) / 50.0f;
	}

static float
unit_around_one(int value)
	{
	return 1.0f + clamp_int(value, -100, 100) / 100.0f;
	}

float
cc_contrast(int value)
	{
	return unit_around_one(value);
	}

float
cc_saturation(int value)
	{
	return unit_around_one(value);
	}

float
cc_sharpness(int value)
	{
	return unit_around_one(value);
	}

float
cc_exposure_value(int value)
	{
	return clamp_int(value, -25, 25) / 6.0f;
	}

float
cc_analogue_gain(int iso)
	{
	if (iso <= 0)
		return 0.0f;
	/* ISO 100 is unity gain on the Pi cameras (as raspistill / rpicam-still) */
	return clamp_float(iso / 100.0f, 1.0f, 16.0f);
	}

typedef struct
	{
	const char	*name;
	int			mode;
	int			on;
	}
	NameMode;

/* The MMAL exposure modes were scene presets of the firmware. libcamera has
|  three exposure profiles (normal, short, long) in the Pi's tuning files;
|  the presets go to the profile that is closest to what they did. */
static const NameMode exposure_modes[] =
	{
	{ "auto",         CC_EXPOSURE_NORMAL, 1 },
	{ "night",        CC_EXPOSURE_LONG,   1 },
	{ "nightpreview", CC_EXPOSURE_LONG,   1 },
	{ "backlight",    CC_EXPOSURE_NORMAL, 1 },
	{ "spotlight",    CC_EXPOSURE_NORMAL, 1 },
	{ "sports",       CC_EXPOSURE_SHORT,  1 },
	{ "snow",         CC_EXPOSURE_NORMAL, 1 },
	{ "beach",        CC_EXPOSURE_NORMAL, 1 },
	{ "verylong",     CC_EXPOSURE_LONG,   1 },
	{ "fixedfps",     CC_EXPOSURE_NORMAL, 1 },
	{ "antishake",    CC_EXPOSURE_SHORT,  1 },
	{ "fireworks",    CC_EXPOSURE_LONG,   1 },
	{ "off",          CC_EXPOSURE_NORMAL, 0 },
	};

/* "flourescent" is how pikrellcam has always spelled it (config files and
|  the web page use it); "fluorescent" is accepted too. */
static const NameMode awb_modes[] =
	{
	{ "auto",         CC_AWB_AUTO,         1 },
	{ "sunlight",     CC_AWB_DAYLIGHT,     1 },
	{ "cloudy",       CC_AWB_CLOUDY,       1 },
	{ "shade",        CC_AWB_CLOUDY,       1 },
	{ "tungsten",     CC_AWB_TUNGSTEN,     1 },
	{ "flourescent",  CC_AWB_FLUORESCENT,  1 },
	{ "fluorescent",  CC_AWB_FLUORESCENT,  1 },
	{ "incandescent", CC_AWB_INCANDESCENT, 1 },
	{ "flash",        CC_AWB_DAYLIGHT,     1 },
	{ "horizon",      CC_AWB_INCANDESCENT, 1 },
	{ "greyworld",    CC_AWB_AUTO,         1 },
	{ "off",          CC_AWB_AUTO,         0 },
	};

static const NameMode *
find_name(const NameMode *table, int n, const char *name)
	{
	int i;

	if (!name)
		return NULL;
	for (i = 0; i < n; ++i)
		if (!strcmp(table[i].name, name))
			return &table[i];
	return NULL;
	}

int
cc_exposure_mode(const char *name, CcExposure *out)
	{
	const NameMode *m = find_name(exposure_modes,
				sizeof(exposure_modes) / sizeof(exposure_modes[0]), name);

	if (!m)
		return -1;
	out->exposure_mode = m->mode;
	out->auto_exposure = m->on;
	return 0;
	}

int
cc_metering_mode(const char *name)
	{
	if (!name)
		return -1;
	if (!strcmp(name, "average"))
		return CC_METERING_CENTRE_WEIGHTED;
	if (!strcmp(name, "spot"))
		return CC_METERING_SPOT;
	if (!strcmp(name, "backlit"))
		return CC_METERING_MATRIX;
	if (!strcmp(name, "matrix"))
		return CC_METERING_MATRIX;
	return -1;
	}

int
cc_awb_mode(const char *name, CcAwb *out)
	{
	const NameMode *m = find_name(awb_modes,
				sizeof(awb_modes) / sizeof(awb_modes[0]), name);

	if (!m)
		return -1;
	out->awb_mode = m->mode;
	out->auto_awb = m->on;
	return 0;
	}

int
cc_crop(const char *setting, CcCrop *out)
	{
	int		x, y, w, h;
	char	extra;

	if (!setting || sscanf(setting, "%d %d %d %d %c", &x, &y, &w, &h, &extra) != 4)
		return -1;
	x = clamp_int(x, 0, 65536);
	y = clamp_int(y, 0, 65536);
	w = clamp_int(w, 0, 65536 - x);
	h = clamp_int(h, 0, 65536 - y);
	if (w == 0 || h == 0)
		return -1;
	out->x = x / 65536.0f;
	out->y = y / 65536.0f;
	out->width = w / 65536.0f;
	out->height = h / 65536.0f;
	return 0;
	}

int
cc_image_effect(const char *name)
	{
	static const char *mmal_effects[] =
		{
		"negative", "solarize", "sketch", "denoise", "emboss", "oilpaint",
		"hatch", "gpen", "pastel", "watercolor", "film", "blur", "saturation",
		"colorswap", "washedout", "posterise", "cartoon"
		};
	unsigned i;

	if (!name)
		return -1;
	if (!strcmp(name, "none"))
		return 0;
	for (i = 0; i < sizeof(mmal_effects) / sizeof(mmal_effects[0]); ++i)
		if (!strcmp(name, mmal_effects[i]))
			return 1;
	return -1;
	}

/* The aspect ratios count as the same within 3 % (1640x1232 and 1296x972). */
static int
same_aspect(int w1, int h1, int w2, int h2)
	{
	double a = (double) w1 / h1, b = (double) w2 / h2;

	return a / b < 1.03 && b / a < 1.03;
	}

int
cc_choose_sensor_mode(const CcSensorMode *modes, int n, int width, int height, int fps)
	{
	int i, best = -1;

	if (!modes || n <= 0 || width <= 0 || height <= 0)
		return -1;
	for (i = 0; i < n; ++i)
		{
		const CcSensorMode *m = &modes[i], *b;
		int aspect_m, aspect_b, covers_m, covers_b;
		long area_m, area_b;

		if (m->width <= 0 || m->height <= 0 || m->max_fps < fps * 0.98f)
			continue;
		if (best < 0)
			{
			best = i;
			continue;
			}
		b = &modes[best];
		aspect_m = same_aspect(m->width, m->height, width, height);
		aspect_b = same_aspect(b->width, b->height, width, height);
		if (aspect_m != aspect_b)
			{
			if (aspect_m)
				best = i;
			continue;
			}
		covers_m = m->width >= width && m->height >= height;
		covers_b = b->width >= width && b->height >= height;
		if (covers_m != covers_b)
			{
			if (covers_m)
				best = i;
			continue;
			}
		/* both cover the picture: the smaller is enough (less to read out);
		|  neither does: the bigger has more detail */
		area_m = (long) m->width * m->height;
		area_b = (long) b->width * b->height;
		if (area_m != area_b)
			{
			if (covers_m ? area_m < area_b : area_m > area_b)
				best = i;
			continue;
			}
		if (m->bit_depth > b->bit_depth)
			best = i;
		}
	return best;
	}
