/* PiKrellCam - H.264 Annex B helpers (see h264_nal.h)
|
|  This file is part of PiKrellCam (GPL-3.0-or-later).
*/
#include "h264_nal.h"

/* Offset of the next start code (00 00 01, or 00 00 00 01 counted from its
|  first zero) at or after pos, or len. *code_len gets 3 or 4. */
static int
next_start_code(const uint8_t *d, int len, int pos, int *code_len)
	{
	int i;

	for (i = pos; i + 2 < len; ++i)
		{
		if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1)
			{
			if (i > pos && d[i - 1] == 0)
				{
				*code_len = 4;
				return i - 1;
				}
			*code_len = 3;
			return i;
			}
		}
	*code_len = 0;
	return len;
	}

int
h264_header_length(const uint8_t *data, int len)
	{
	int pos, code_len, type, next, next_len;

	if (!data || len <= 0)
		return 0;
	pos = next_start_code(data, len, 0, &code_len);
	if (pos != 0)
		return 0;		/* not Annex B at the start */

	while (pos < len)
		{
		if (pos + code_len >= len)
			return pos;		/* start code without a NAL unit */
		type = data[pos + code_len] & 0x1f;
		if (type != H264_NAL_SPS && type != H264_NAL_PPS)
			return pos;
		next = next_start_code(data, len, pos + code_len, &next_len);
		pos = next;
		code_len = next_len;
		}
	return len;
	}
