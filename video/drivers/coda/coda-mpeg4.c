// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Coda multi-standard codec IP - MPEG-4 helper functions
 *
 * Copyright (C) 2019 Pengutronix, Philipp Zabel
 */

#include <linux/kernel.h>
#include <linux/videodev2.h>

#include "coda.h"

int coda_mpeg4_profile(int profile_idc)
{
	switch (profile_idc) {
	case 0:
		return V4L2_MPEG_VIDEO_MPEG4_PROFILE_SIMPLE;
	case 15:
		return V4L2_MPEG_VIDEO_MPEG4_PROFILE_ADVANCED_SIMPLE;
	case 2:
		return V4L2_MPEG_VIDEO_MPEG4_PROFILE_CORE;
	case 1:
		return V4L2_MPEG_VIDEO_MPEG4_PROFILE_SIMPLE_SCALABLE;
	case 11:
		return V4L2_MPEG_VIDEO_MPEG4_PROFILE_ADVANCED_CODING_EFFICIENCY;
	default:
		return -EINVAL;
	}
}

int coda_mpeg4_level(int level_idc)
{
	switch (level_idc) {
	case 0:
		return V4L2_MPEG_VIDEO_MPEG4_LEVEL_0;
	case 1:
		return V4L2_MPEG_VIDEO_MPEG4_LEVEL_1;
	case 2:
		return V4L2_MPEG_VIDEO_MPEG4_LEVEL_2;
	case 3:
		return V4L2_MPEG_VIDEO_MPEG4_LEVEL_3;
	case 4:
		return V4L2_MPEG_VIDEO_MPEG4_LEVEL_4;
	case 5:
		return V4L2_MPEG_VIDEO_MPEG4_LEVEL_5;
	default:
		return -EINVAL;
	}
}

/*
 * Check if the buffer starts with the MPEG-4 visual object sequence and visual
 * object headers, for example:
 *
 *   00 00 01 b0 f1
 *   00 00 01 b5 a9 13 00 00 01 00 00 00 01 20 08
 *               d4 8d 88 00 f5 04 04 08 14 30 3f
 *
 * Returns the detected header size in bytes or 0.
 */
u32 coda_mpeg4_parse_headers(struct coda_ctx *ctx, u8 *buf, u32 size)
{
	static const u8 vos_start[4] = { 0x00, 0x00, 0x01, 0xb0 };
	static const union {
		u8 vo_start[4];
		u8 start_code_prefix[3];
	} u = { { 0x00, 0x00, 0x01, 0xb5 } };

	if (size < 30 ||
	    memcmp(buf, vos_start, 4) != 0 ||
	    memcmp(buf + 5, u.vo_start, 4) != 0)
		return 0;

	if (size == 30 ||
	    (size >= 33 && memcmp(buf + 30, u.start_code_prefix, 3) == 0))
		return 30;

	if (size == 31 ||
	    (size >= 34 && memcmp(buf + 31, u.start_code_prefix, 3) == 0))
		return 31;

	if (size == 32 ||
	    (size >= 35 && memcmp(buf + 32, u.start_code_prefix, 3) == 0))
		return 32;

	return 0;
}

static u32 vol_bits(const u8 *p, unsigned int *pos, int n)
{
	u32 v = 0;

	for (; n; n--, (*pos)++)
		v = v << 1 | (p[*pos / 8] >> (7 - *pos % 8) & 1);
	return v;
}

/*
 * The firmware of the RTD1295 leaves working data behind each header it writes, and says nowhere how long the header is.
 * So read the header: returns its length in bytes, or 0 when it has something the encoder is not known to use.
 */
int coda980_mpeg4_header_size(const u8 *p, int size)
{
	unsigned int pos, verid = 1, res, pad;

	if (size < 5 || p[0] || p[1] || p[2] != 1)
		return 0;
	if (p[3] == 0xb0)		/* visual object sequence: profile and level */
		return 5;
	if (p[3] == 0xb5) {		/* visual object: version (optional), type "video", no signal type, stuffing */
		if (p[4] == 0x09)
			return 5;
		return size > 5 && p[4] & 0x80 && p[5] == 0x13 ? 6 : 0;
	}
	if (p[3] > 0x1f || size < 32 || p[4] || p[5] || p[6] != 1 || p[7] >> 4 != 2)
		return 0;
	pos = 8 * 8;			/* video object layer, ISO/IEC 14496-2, 6.2.3 */
	vol_bits(p, &pos, 1 + 8);	/* random accessible, object type */
	if (vol_bits(p, &pos, 1)) {
		verid = vol_bits(p, &pos, 4);
		vol_bits(p, &pos, 3);
	}
	if (vol_bits(p, &pos, 4) == 15)	/* pixel aspect ratio */
		vol_bits(p, &pos, 16);
	if (vol_bits(p, &pos, 1) || vol_bits(p, &pos, 2) || !vol_bits(p, &pos, 1))
		return 0;		/* control parameters, shape other than rectangle, marker */
	res = vol_bits(p, &pos, 16);	/* clock ticks in a second */
	if (!res || !vol_bits(p, &pos, 1))
		return 0;
	if (vol_bits(p, &pos, 1))	/* fixed rate: ticks per picture */
		vol_bits(p, &pos, max(fls(res - 1), 1));
	if (!vol_bits(p, &pos, 1))
		return 0;
	vol_bits(p, &pos, 13);		/* width */
	if (!vol_bits(p, &pos, 1))
		return 0;
	vol_bits(p, &pos, 13);		/* height */
	if (!vol_bits(p, &pos, 1))
		return 0;
	vol_bits(p, &pos, 2);		/* interlaced, no overlapped motion compensation */
	if (vol_bits(p, &pos, verid == 1 ? 1 : 2) || vol_bits(p, &pos, 1))
		return 0;		/* sprites, samples other than 8 bits */
	if (vol_bits(p, &pos, 1) && vol_bits(p, &pos, 2))
		return 0;		/* own quantiser matrices */
	if (verid != 1)
		vol_bits(p, &pos, 1);	/* quarter pixels */
	if (!vol_bits(p, &pos, 1))	/* complexity estimation */
		return 0;
	vol_bits(p, &pos, 1);		/* no resync markers */
	if (vol_bits(p, &pos, 1))	/* data partitioning: reversible codes */
		vol_bits(p, &pos, 1);
	if (verid != 1 && vol_bits(p, &pos, 2))
		return 0;		/* newpred, reduced resolution */
	if (vol_bits(p, &pos, 1))	/* scalability */
		return 0;
	pad = 8 - pos % 8;		/* a zero, then ones up to a whole byte */
	if (vol_bits(p, &pos, pad) != (1u << (pad - 1)) - 1)
		return 0;
	return pos / 8 <= size ? pos / 8 : 0;
}
