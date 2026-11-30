/* PiKrellCam - JPEG from I420 frames (see jpeg_enc.h)
|
|  This file is part of PiKrellCam (GPL-3.0-or-later).
*/
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <jpeglib.h>

#include "jpeg_enc.h"

typedef struct
	{
	struct jpeg_error_mgr	pub;
	jmp_buf					jump;
	}
	ErrorMgr;

static void
error_exit(j_common_ptr cinfo)
	{
	longjmp(((ErrorMgr *) cinfo->err)->jump, 1);
	}

int
jpeg_encode_i420(const I420Image *img, int quality, unsigned char **out, unsigned long *out_len)
	{
	struct jpeg_compress_struct	cinfo;
	ErrorMgr					err;
	JSAMPROW					y_rows[16], u_rows[8], v_rows[8];
	JSAMPARRAY					planes[3] = { y_rows, u_rows, v_rows };
	unsigned char *volatile		buf = NULL;
	unsigned long				len = 0;
	int							row, i;

	*out = NULL;
	*out_len = 0;
	if (!img || img->width <= 0 || img->height <= 0)
		return -1;

	cinfo.err = jpeg_std_error(&err.pub);
	err.pub.error_exit = error_exit;
	if (setjmp(err.jump))
		{
		jpeg_destroy_compress(&cinfo);
		free(buf);
		return -1;
		}
	jpeg_create_compress(&cinfo);
	jpeg_mem_dest(&cinfo, (unsigned char **) &buf, &len);

	cinfo.image_width = img->width;
	cinfo.image_height = img->height;
	cinfo.input_components = 3;
	cinfo.in_color_space = JCS_YCbCr;
	jpeg_set_defaults(&cinfo);
	jpeg_set_quality(&cinfo, quality < 1 ? 1 : (quality > 100 ? 100 : quality), TRUE);
	cinfo.raw_data_in = TRUE;
	cinfo.dct_method = JDCT_IFAST;
	cinfo.comp_info[0].h_samp_factor = 2;
	cinfo.comp_info[0].v_samp_factor = 2;
	cinfo.comp_info[1].h_samp_factor = 1;
	cinfo.comp_info[1].v_samp_factor = 1;
	cinfo.comp_info[2].h_samp_factor = 1;
	cinfo.comp_info[2].v_samp_factor = 1;
	jpeg_start_compress(&cinfo, TRUE);

	for (row = 0; row < img->height; row += 16)
		{
		for (i = 0; i < 16; ++i)
			{
			int y = row + i < img->height ? row + i : img->height - 1;

			y_rows[i] = img->y + (size_t) y * img->stride_y;
			}
		for (i = 0; i < 8; ++i)
			{
			int y = row / 2 + i < (img->height + 1) / 2 ? row / 2 + i : (img->height + 1) / 2 - 1;

			u_rows[i] = img->u + (size_t) y * img->stride_uv;
			v_rows[i] = img->v + (size_t) y * img->stride_uv;
			}
		jpeg_write_raw_data(&cinfo, planes, 16);
		}
	jpeg_finish_compress(&cinfo);
	jpeg_destroy_compress(&cinfo);
	*out = buf;
	*out_len = len;
	return 0;
	}
