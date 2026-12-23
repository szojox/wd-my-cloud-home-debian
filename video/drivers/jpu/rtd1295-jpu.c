// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * JPEG codec of the Realtek RTD1295, a Chips&Media JPU with its own registers, as two V4L2 memory-to-memory devices:
 * an encoder and a decoder that take turns on the same hardware.
 *
 * The unit is the one that sits inside CODA960, so the order of the register writes and the layout of the tables follow
 * the mainline driver, drivers/media/platform/chips-media/coda/coda-jpeg.c:
 *   Copyright (C) 2014 Philipp Zabel, Pengutronix
 * The clock, reset and bus register follow Realtek's GPL kernel (drivers/soc/realtek/rtd129x/rtk_ve/jdi/jpu.c).
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/reset.h>
#include <linux/unaligned.h>
#include <linux/workqueue.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-device.h>
#include <media/v4l2-event.h>
#include <media/v4l2-ioctl.h>
#include <media/v4l2-jpeg.h>
#include <media/v4l2-mem2mem.h>
#include <media/videobuf2-dma-contig.h>

#define JPU_START	0x000
#define  JPU_START_GO	BIT(0)
#define  JPU_START_INIT	BIT(1)
#define JPU_STATUS	0x004	/* write back to clear */
#define  JPU_DONE	BIT(0)
#define  JPU_ERROR	BIT(1)
#define  JPU_BBC	BIT(2)	/* the bitstream buffer ran out */
#define  JPU_OVERFLOW	BIT(3)
#define JPU_ERRMB	0x008
#define JPU_CTRL	0x010
#define  JPU_CTRL_HUFF	BIT(6)
#define  JPU_CTRL_TCDIR	BIT(4)
#define  JPU_CTRL_ENC	BIT(3)
#define JPU_SIZE	0x014
#define JPU_MCU		0x018
#define JPU_ROT		0x01c
#define JPU_SCL		0x020
#define JPU_IF		0x024
#define JPU_CLP		0x028
#define JPU_OP		0x02c
#define JPU_DPB		0x030	/* bit 1: chroma interleaved, bit 0: V first */
#define JPU_DPB_Y	0x034
#define JPU_DPB_CB	0x038
#define JPU_DPB_CR	0x03c
#define JPU_STRIDE_Y	0x064
#define JPU_STRIDE_C	0x068
#define JPU_HUFF_CTRL	0x080
#define JPU_HUFF_ADDR	0x084
#define JPU_HUFF_DATA	0x088
#define JPU_QMAT_CTRL	0x090
#define JPU_QMAT_DATA	0x098
#define JPU_RST_INTVAL	0x0b0
#define JPU_RST_INDEX	0x0b4
#define JPU_RST_COUNT	0x0b8
#define JPU_INT_MASK	0x0c0
#define JPU_DPCM_Y	0x0f0
#define JPU_DPCM_CB	0x0f4
#define JPU_DPCM_CR	0x0f8
#define JPU_GBU_CTRL	0x100
#define JPU_GBU_BT	0x110
#define JPU_GBU_WD	0x114
#define JPU_GBU_TT	0x118
#define JPU_GBU_BBSR	0x140
#define JPU_GBU_BBER	0x144
#define JPU_GBU_BBIR	0x148
#define JPU_GBU_BBHR	0x14c
#define JPU_GBU_RPTR	0x160
#define JPU_BBC_END	0x208
#define JPU_BBC_WR	0x20c
#define JPU_BBC_RD	0x210
#define JPU_BBC_EXT	0x214
#define JPU_BBC_INT	0x218
#define JPU_BBC_CNT	0x21c
#define JPU_BBC_CMD	0x220
#define JPU_BBC_BUSY	0x224
#define JPU_BBC_CTRL	0x228
#define JPU_BBC_POS	0x22c
#define JPU_BBC_BAS	0x230
#define JPU_BBC_STRM	0x234
#define JPU_BBC_FLUSH	0x238
#define JPU_DBUS	0xf00	/* Realtek's bus wrapper: bit 0 on, bit 1 idle gating */

#define JPU_MIN		16
#define JPU_MAX		8192
#define JPU_MARGIN	1024	/* the decoder reads up to three 256-byte pages past the end */

enum { DC0, DC1, AC0, AC1 };	/* order of v4l2_jpeg_header.huffman_tables */

struct jpu_format {
	u32 fourcc;
	u8 code;		/* what the unit calls it: 4:2:0, 4:2:2, 4:4:0, 4:4:4, 4:0:0 */
	u8 w_align, h_align;	/* MCU */
	u8 cw, ch;		/* chroma: divisors; 0: none */
	bool interleaved;
	u8 sub[3];		/* sampling factors in the JPEG header */
	u8 req;			/* bus requests */
	u32 mcu;
};
#define MCU(n, comps, a, b, c) ((n) << 16 | (comps) << 12 | (a) << 8 | (b) << 4 | (c))
static const struct jpu_format jpu_formats[] = {
	{ V4L2_PIX_FMT_NV12, 0, 16, 16, 2, 2, true, { 0x22, 0x11, 0x11 }, 2, MCU(6, 3, 10, 5, 5) },
	{ V4L2_PIX_FMT_YUV420, 0, 16, 16, 2, 2, false, { 0x22, 0x11, 0x11 }, 2, MCU(6, 3, 10, 5, 5) },
	{ V4L2_PIX_FMT_NV16, 1, 16, 8, 2, 1, true, { 0x21, 0x11, 0x11 }, 3, MCU(4, 3, 9, 5, 5) },
	{ V4L2_PIX_FMT_YUV422P, 1, 16, 8, 2, 1, false, { 0x21, 0x11, 0x11 }, 3, MCU(4, 3, 9, 5, 5) },
	{ V4L2_PIX_FMT_NV24, 3, 8, 8, 1, 1, true, { 0x11, 0x11, 0x11 }, 4, MCU(3, 3, 5, 5, 5) },
	{ V4L2_PIX_FMT_GREY, 4, 8, 8, 0, 0, false, { 0x11 }, 4, MCU(1, 1, 5, 0, 0) },
};

struct jpu_dev {
	struct device *dev;
	void __iomem *base, *sync;
	struct clk *clk;
	struct reset_control *rst;
	struct v4l2_device v4l2;
	struct video_device vdev[2];	/* encoder, decoder */
	struct v4l2_m2m_dev *m2m;
	struct mutex lock;
	spinlock_t irqlock;
	struct delayed_work watchdog;
	struct jpu_ctx *run;		/* whose picture is in the unit */
};

struct jpu_head {	/* what a JPEG's header says, kept with its buffer */
	bool ok;
	u8 quant[3][64];
	u8 huff[4][16 + 256];
	u8 dc[3], ac[3];
	u16 restart;
	u32 ecs;
};

struct jpu_buffer {
	struct v4l2_m2m_buffer b;
	struct jpu_head *head;
};

struct jpu_ctx {
	struct v4l2_fh fh;
	struct jpu_dev *d;
	bool enc;
	bool announced;			/* decoder: the program was told the size of the first picture */
	const struct jpu_format *f;	/* the picture side */
	struct v4l2_pix_format out, cap;
	u32 seq_out, seq_cap;
	struct v4l2_ctrl_handler ctrls;
	int quality, restart;
	u32 header;			/* encoder: bytes before the entropy coded data */
};

static struct jpu_ctx *to_ctx(struct file *f)
{
	return container_of(file_to_v4l2_fh(f), struct jpu_ctx, fh);
}

static struct jpu_buffer *to_buf(struct vb2_buffer *vb)
{
	return container_of(to_vb2_v4l2_buffer(vb), struct jpu_buffer, b.vb);
}

static void wr(struct jpu_dev *d, u32 reg, u32 v)
{
	writel_relaxed(v, d->base + reg);
}

static u32 rd(struct jpu_dev *d, u32 reg)
{
	return readl_relaxed(d->base + reg);
}

/* ---- tables ---- */

static void jpu_quant(u8 *q, const u8 *ref, int quality)
{
	int i, scale = quality < 50 ? 5000 / quality : 200 - 2 * quality;

	for (i = 0; i < 64; i++)	/* the reference tables are in raster order, files and the unit want zigzag */
		q[i] = clamp(DIV_ROUND_CLOSEST(ref[v4l2_jpeg_zigzag_scan_index[i]] * scale, 100), 1, 255);
}

static void jpu_enc_quant(struct jpu_dev *d, const u8 *q, u32 where)
{
	int i;

	wr(d, JPU_QMAT_CTRL, where | 3);
	for (i = 0; i < 64; i++)
		wr(d, JPU_QMAT_DATA, 0x80000 / q[i]);
	wr(d, JPU_QMAT_CTRL, where);
}

/* symbol -> length and code, for one table of the reference set */
static void jpu_enc_huff(struct jpu_dev *d, const u8 *t, int entries)
{
	u32 lut[256] = {}, code = 0;
	int len, n, k = 16;

	for (len = 1; len <= 16; len++, code <<= 1)
		for (n = t[len - 1]; n; n--)
			lut[t[k++]] = (len - 1) << 16 | code++;
	for (n = 0; n < entries; n++)
		wr(d, JPU_HUFF_DATA, lut[n]);
}

static void jpu_dec_huff(struct jpu_dev *d, const struct jpu_head *h)
{
	static const u32 what[] = { 0, 0x440, 0x880 };	/* smallest code, largest code, place of the first symbol */
	int pass, t, len, i;

	for (pass = 0; pass < 3; pass++) {
		wr(d, JPU_HUFF_CTRL, pass << 10 | 3);
		wr(d, JPU_HUFF_ADDR, what[pass]);
		for (t = 0; t < 4; t++) {
			u32 code = 0;
			int first = 0;

			for (len = 0; len < 16; len++, code <<= 1) {
				int n = h->huff[t][len];

				wr(d, JPU_HUFF_DATA, !n ? ~0 : !pass ? code : pass == 1 ? code + n - 1 : first);
				first += n;
				code += n;
			}
		}
	}
	wr(d, JPU_HUFF_CTRL, 0xc03);
	for (t = 0; t < 4; t++) {
		int n = 0;

		for (i = 0; i < 16; i++)
			n += h->huff[t][i];
		for (i = 0; i < (t < AC0 ? 12 : 162); i++)
			wr(d, JPU_HUFF_DATA, i < n ? (s8)h->huff[t][16 + i] : ~0);
	}
	wr(d, JPU_HUFF_CTRL, 0);
}

/* ---- JPEG headers ---- */

static u8 *put_table(u8 *p, u16 marker, u8 id, const u8 *t, int len)
{
	put_unaligned_be16(marker, p);
	put_unaligned_be16(3 + len, p + 2);
	p[4] = id;
	memcpy(p + 5, t, len);
	return p + 5 + len;
}

/*
 * At most 700 bytes. The unit writes the scan header itself. Its output has to start at a multiple of 8, so a comment
 * fills the gap.
 */
static u32 jpu_write_header(struct jpu_ctx *c, u8 *buf, const u8 *lq, const u8 *cq)
{
	int i, n = c->f->cw ? 3 : 1, pad;
	u8 *p = buf;

	put_unaligned_be16(0xffd8, p);
	p += 2;
	if (c->restart) {
		put_unaligned_be32(0xffdd0004, p);
		put_unaligned_be16(c->restart, p + 4);
		p += 6;
	}
	p = put_table(p, 0xffdb, 0, lq, 64);
	p = put_table(p, 0xffc4, 0x00, v4l2_jpeg_ref_table_luma_dc_ht, V4L2_JPEG_REF_HT_DC_LEN);
	p = put_table(p, 0xffc4, 0x10, v4l2_jpeg_ref_table_luma_ac_ht, V4L2_JPEG_REF_HT_AC_LEN);
	if (n > 1) {
		p = put_table(p, 0xffdb, 1, cq, 64);
		p = put_table(p, 0xffc4, 0x01, v4l2_jpeg_ref_table_chroma_dc_ht, V4L2_JPEG_REF_HT_DC_LEN);
		p = put_table(p, 0xffc4, 0x11, v4l2_jpeg_ref_table_chroma_ac_ht, V4L2_JPEG_REF_HT_AC_LEN);
	}
	pad = -(p - buf + 10 + 3 * n) & 7;	/* the frame header that follows */
	if (pad) {
		pad += pad < 4 ? 8 : 0;
		put_unaligned_be16(0xfffe, p);
		put_unaligned_be16(pad - 2, p + 2);
		memset(p + 4, ' ', pad - 4);
		p += pad;
	}
	put_unaligned_be16(0xffc0, p);
	put_unaligned_be16(8 + 3 * n, p + 2);
	p[4] = 8;
	put_unaligned_be16(c->out.height, p + 5);
	put_unaligned_be16(c->out.width, p + 7);
	p[9] = n;
	p += 10;
	for (i = 0; i < n; i++) {
		*p++ = i + 1;
		*p++ = c->f->sub[i];
		*p++ = !!i;
	}
	return p - buf;
}

static const struct jpu_format *jpu_find(u32 fourcc, int code)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(jpu_formats); i++)
		if (jpu_formats[i].fourcc == fourcc && (code < 0 || jpu_formats[i].code == code))
			return &jpu_formats[i];
	for (i = 0; code >= 0 && i < ARRAY_SIZE(jpu_formats); i++)
		if (jpu_formats[i].code == code)
			return &jpu_formats[i];
	return NULL;
}

/* returns the unit's number of the colour format */
static int jpu_read_header(struct jpu_ctx *c, struct vb2_buffer *vb, struct jpu_head *h, u32 *width, u32 *height)
{
	struct v4l2_jpeg_scan_header scan = {};
	struct v4l2_jpeg_reference q[4] = {}, t[4] = {};
	struct v4l2_jpeg_header j = { .scan = &scan, .quantization_tables = q, .huffman_tables = t };
	static const struct v4l2_jpeg_reference ref[4] = {	/* films from cameras leave the tables out */
		{ (u8 *)v4l2_jpeg_ref_table_luma_dc_ht, V4L2_JPEG_REF_HT_DC_LEN },
		{ (u8 *)v4l2_jpeg_ref_table_chroma_dc_ht, V4L2_JPEG_REF_HT_DC_LEN },
		{ (u8 *)v4l2_jpeg_ref_table_luma_ac_ht, V4L2_JPEG_REF_HT_AC_LEN },
		{ (u8 *)v4l2_jpeg_ref_table_chroma_ac_ht, V4L2_JPEG_REF_HT_AC_LEN },
	};
	void *buf = vb2_plane_vaddr(vb, 0);
	int i, k, n, ret;

	if (!buf)
		return -EINVAL;
	ret = v4l2_jpeg_parse_header(buf, vb2_get_plane_payload(vb, 0), &j);
	if (ret < 0)
		return ret;
	n = j.frame.num_components;
	if (j.frame.precision != 8 || (n != 1 && n != 3) || scan.num_components != n || j.ecs_offset >= vb2_get_plane_payload(vb, 0))
		return -EINVAL;
	if (j.frame.width < JPU_MIN || j.frame.height < JPU_MIN || j.frame.width > JPU_MAX || j.frame.height > JPU_MAX)
		return -ERANGE;
	*width = j.frame.width;
	*height = j.frame.height;
	for (i = 0; i < 4; i++) {
		const struct v4l2_jpeg_reference *r = t[i].start ? &t[i] : &ref[i];
		int sum = 0, max = i < AC0 ? 12 : 162;

		if (r->length < 17)
			return -EINVAL;
		for (k = 0; k < 16; k++)
			sum += r->start[k];
		if (sum > max || r->length < 16 + sum)
			return -EINVAL;
		memset(h->huff[i], 0, sizeof(h->huff[i]));
		memcpy(h->huff[i], r->start, 16 + sum);
	}
	for (i = 0; i < n; i++) {
		int qs = j.frame.component[i].quantization_table_selector;

		if (qs > 3 || !q[qs].start || q[qs].length != 64)
			return -EINVAL;
		memcpy(h->quant[i], q[qs].start, 64);
		for (k = 0; k < n; k++)
			if (scan.component[k].component_selector == j.frame.component[i].component_identifier)
				break;
		if (k != i || scan.component[k].dc_entropy_coding_table_selector > 1 ||
		    scan.component[k].ac_entropy_coding_table_selector > 1)
			return -EINVAL;
		h->dc[i] = scan.component[k].dc_entropy_coding_table_selector;
		h->ac[i] = scan.component[k].ac_entropy_coding_table_selector;
	}
	for (; i < 3; i++) {
		memcpy(h->quant[i], h->quant[0], 64);
		h->dc[i] = h->dc[0];
		h->ac[i] = h->ac[0];
	}
	h->restart = j.restart_interval;
	h->ecs = j.ecs_offset;
	if (n == 1)
		return 4;
	switch (j.frame.subsampling) {
	case V4L2_JPEG_CHROMA_SUBSAMPLING_420:
		return 0;
	case V4L2_JPEG_CHROMA_SUBSAMPLING_422:
		return 1;
	case V4L2_JPEG_CHROMA_SUBSAMPLING_444:
		return 3;
	default:
		return -EINVAL;
	}
}

/* ---- the unit ---- */

static void jpu_reset(struct jpu_dev *d)
{
	reset_control_assert(d->rst);
	udelay(2);
	reset_control_deassert(d->rst);
	udelay(2);
	wr(d, JPU_DBUS, (rd(d, JPU_DBUS) | BIT(0)) & ~BIT(1));
}

static void jpu_set_picture(struct jpu_ctx *c, const struct v4l2_pix_format *p, dma_addr_t a)
{
	const struct jpu_format *f = c->f;
	u32 h = ALIGN(p->height, f->h_align), cs = 0, y = p->bytesperline * h;
	struct jpu_dev *d = c->d;

	if (f->cw)
		cs = f->interleaved ? p->bytesperline / f->cw * 2 : p->bytesperline / f->cw;
	wr(d, JPU_SIZE, ALIGN(p->width, f->w_align) << 16 | h);
	wr(d, JPU_MCU, f->mcu);
	wr(d, JPU_OP, f->req);
	wr(d, JPU_DPB, f->interleaved ? 2 : 0);
	wr(d, JPU_DPB_Y, a);
	wr(d, JPU_DPB_CB, a + y);
	wr(d, JPU_DPB_CR, f->interleaved ? a + y : a + y + cs * (h / (f->ch ?: 1)));
	wr(d, JPU_STRIDE_Y, p->bytesperline);
	wr(d, JPU_STRIDE_C, cs);
	wr(d, JPU_ROT, 0);
	wr(d, JPU_SCL, 0);
	wr(d, JPU_CLP, 0);
	wr(d, JPU_INT_MASK, 0);
}

static int jpu_run_encode(struct jpu_ctx *c, struct vb2_buffer *src, struct vb2_buffer *dst)
{
	dma_addr_t a = vb2_dma_contig_plane_dma_addr(dst, 0), start;
	u32 size = round_down(vb2_plane_size(dst, 0), 256);
	void *head = vb2_plane_vaddr(dst, 0);
	struct jpu_dev *d = c->d;
	u8 q[2][64];

	if (!head || size < 4096)
		return -EINVAL;
	jpu_quant(q[0], v4l2_jpeg_ref_table_luma_qt, c->quality);
	jpu_quant(q[1], v4l2_jpeg_ref_table_chroma_qt, c->quality);
	c->header = jpu_write_header(c, head, q[0], q[1]);
	start = a + c->header;

	wr(d, JPU_BBC_BAS, start);
	wr(d, JPU_BBC_END, a + size);
	wr(d, JPU_BBC_WR, start);
	wr(d, JPU_BBC_RD, start);
	wr(d, JPU_BBC_POS, 0);
	wr(d, JPU_BBC_CNT, 64);
	wr(d, JPU_BBC_EXT, start);
	wr(d, JPU_BBC_INT, 0);
	wr(d, JPU_GBU_BT, 0);
	wr(d, JPU_GBU_WD, 0);
	wr(d, JPU_GBU_BBSR, 0);
	wr(d, JPU_BBC_STRM, BIT(31) | (size - c->header) / 256);
	wr(d, JPU_GBU_CTRL, 0);
	wr(d, JPU_GBU_RPTR, 0);
	wr(d, JPU_GBU_BBER, 127);
	wr(d, JPU_GBU_BBIR, 64);
	wr(d, JPU_GBU_BBHR, 64);
	wr(d, JPU_CTRL, JPU_CTRL_TCDIR | JPU_CTRL_ENC);
	wr(d, JPU_RST_INTVAL, c->restart);
	wr(d, JPU_BBC_CTRL, 1);

	wr(d, JPU_HUFF_CTRL, 3);
	jpu_enc_huff(d, v4l2_jpeg_ref_table_luma_ac_ht, 256);
	jpu_enc_huff(d, v4l2_jpeg_ref_table_chroma_ac_ht, 256);
	jpu_enc_huff(d, v4l2_jpeg_ref_table_luma_dc_ht, 16);
	jpu_enc_huff(d, v4l2_jpeg_ref_table_chroma_dc_ht, 16);
	wr(d, JPU_HUFF_CTRL, 0);
	jpu_enc_quant(d, q[0], 0x00);
	jpu_enc_quant(d, q[1], 0x40);
	jpu_enc_quant(d, q[1], 0x80);

	jpu_set_picture(c, &c->out, vb2_dma_contig_plane_dma_addr(src, 0));
	return 0;
}

static int jpu_load_page(struct jpu_dev *d, dma_addr_t a, int page)
{
	u32 v;

	wr(d, JPU_BBC_POS, page);
	wr(d, JPU_BBC_EXT, a + page * 256);
	wr(d, JPU_BBC_INT, (page & 1) << 6);
	wr(d, JPU_BBC_CNT, 64);
	wr(d, JPU_BBC_CMD, 0);
	return readl_poll_timeout_atomic(d->base + JPU_BBC_BUSY, v, v != 1, 1, 10000);
}

static int jpu_run_decode(struct jpu_ctx *c, struct vb2_buffer *src, struct vb2_buffer *dst)
{
	const struct jpu_head *h = to_buf(src)->head;
	dma_addr_t a = vb2_dma_contig_plane_dma_addr(src, 0);
	u32 end = a + vb2_get_plane_payload(src, 0), page, word, bit;
	struct jpu_dev *d = c->d;
	int i, k;

	if (!h->ok)
		return -EINVAL;
	wr(d, JPU_CTRL, h->ac[0] << 12 | h->ac[1] << 11 | h->ac[2] << 10 | h->dc[0] << 9 | h->dc[1] << 8 | h->dc[2] << 7 | JPU_CTRL_HUFF);
	wr(d, JPU_RST_INTVAL, h->restart);
	jpu_dec_huff(d, h);
	for (i = 0; i < 3; i++) {
		wr(d, JPU_QMAT_CTRL, i << 6 | 3);
		for (k = 0; k < 64; k++)
			wr(d, JPU_QMAT_DATA, h->quant[i][k]);
		wr(d, JPU_QMAT_CTRL, 0);
	}

	page = h->ecs / 256;
	word = h->ecs % 256 / 4 + (page & 1) * 64;
	bit = h->ecs % 4 * 8 + (word & 1) * 32;
	wr(d, JPU_BBC_WR, end);
	wr(d, JPU_BBC_BAS, a);
	wr(d, JPU_BBC_END, end + JPU_MARGIN);
	wr(d, JPU_BBC_STRM, BIT(31) | (DIV_ROUND_UP(vb2_get_plane_payload(src, 0), 256) + 3));
	if (jpu_load_page(d, a, page) || jpu_load_page(d, a, page + 1))
		return -ETIMEDOUT;
	wr(d, JPU_BBC_POS, page + 2);
	wr(d, JPU_BBC_CTRL, 1);
	wr(d, JPU_GBU_TT, 0);
	wr(d, JPU_GBU_WD, word & ~1);
	wr(d, JPU_GBU_BBSR, 0);
	wr(d, JPU_GBU_BBER, 127);
	wr(d, JPU_GBU_BBIR, page & 1 ? 0 : 64);
	wr(d, JPU_GBU_BBHR, page & 1 ? 0 : 64);
	wr(d, JPU_GBU_CTRL, 4);
	wr(d, JPU_GBU_RPTR, bit);
	wr(d, JPU_GBU_CTRL, 3);
	wr(d, JPU_RST_INDEX, 0);
	wr(d, JPU_RST_COUNT, 0);
	wr(d, JPU_DPCM_Y, 0);
	wr(d, JPU_DPCM_CB, 0);
	wr(d, JPU_DPCM_CR, 0);

	jpu_set_picture(c, &c->cap, vb2_dma_contig_plane_dma_addr(dst, 0));
	return 0;
}

/* the caller made sure nobody else finishes this picture */
static void jpu_finish(struct jpu_ctx *c, bool ok, u32 bytes)
{
	struct vb2_v4l2_buffer *src, *dst;

	src = v4l2_m2m_src_buf_remove(c->fh.m2m_ctx);
	dst = v4l2_m2m_dst_buf_remove(c->fh.m2m_ctx);
	v4l2_m2m_buf_copy_metadata(src, dst, true);
	src->sequence = c->seq_out++;
	dst->sequence = c->seq_cap++;
	dst->flags &= ~(V4L2_BUF_FLAG_PFRAME | V4L2_BUF_FLAG_BFRAME);
	dst->flags |= V4L2_BUF_FLAG_KEYFRAME;
	vb2_set_plane_payload(&dst->vb2_buf, 0, ok ? bytes : 0);
	if (v4l2_m2m_is_last_draining_src_buf(c->fh.m2m_ctx, src)) {
		static const struct v4l2_event eos = { .type = V4L2_EVENT_EOS };

		dst->flags |= V4L2_BUF_FLAG_LAST;
		v4l2_m2m_mark_stopped(c->fh.m2m_ctx);
		v4l2_event_queue_fh(&c->fh, &eos);
	}
	v4l2_m2m_buf_done(src, ok ? VB2_BUF_STATE_DONE : VB2_BUF_STATE_ERROR);
	v4l2_m2m_buf_done(dst, ok ? VB2_BUF_STATE_DONE : VB2_BUF_STATE_ERROR);
	v4l2_m2m_job_finish(c->d->m2m, c->fh.m2m_ctx);
}

static struct jpu_ctx *jpu_take(struct jpu_dev *d)
{
	struct jpu_ctx *c;
	unsigned long fl;

	spin_lock_irqsave(&d->irqlock, fl);
	c = d->run;
	d->run = NULL;
	spin_unlock_irqrestore(&d->irqlock, fl);
	return c;
}

static irqreturn_t jpu_irq(int irq, void *p)
{
	struct jpu_dev *d = p;
	u32 s = rd(d, JPU_STATUS), bytes;
	struct jpu_ctx *c;

	if (!s)
		return IRQ_NONE;
	wr(d, JPU_STATUS, s);
	c = jpu_take(d);
	if (!c)
		return IRQ_HANDLED;
	cancel_delayed_work(&d->watchdog);
	if (c->enc) {
		bytes = rd(d, JPU_BBC_WR) - vb2_dma_contig_plane_dma_addr(&v4l2_m2m_next_dst_buf(c->fh.m2m_ctx)->vb2_buf, 0);
		if (bytes > c->cap.sizeimage)
			s |= JPU_OVERFLOW;
	} else {
		bytes = c->cap.sizeimage;
	}
	wr(d, JPU_BBC_FLUSH, 0);
	writel_relaxed(0x1234, d->sync);
	if (s != JPU_DONE)
		dev_warn_ratelimited(d->dev, "%s: status %#x at MCU %#x\n", c->enc ? "encoder" : "decoder", s, rd(d, JPU_ERRMB));
	jpu_finish(c, s == JPU_DONE, bytes);
	return IRQ_HANDLED;
}

static void jpu_watchdog(struct work_struct *w)
{
	struct jpu_dev *d = container_of(w, struct jpu_dev, watchdog.work);
	struct jpu_ctx *c = jpu_take(d);

	if (!c)
		return;
	dev_err(d->dev, "%s: no answer, status %#x, at %#x of %#x\n", c->enc ? "encoder" : "decoder", rd(d, JPU_STATUS),
		rd(d, JPU_BBC_WR), rd(d, JPU_BBC_END));
	jpu_reset(d);
	jpu_finish(c, false, 0);
}

static void jpu_device_run(void *priv)
{
	struct jpu_ctx *c = priv;
	struct jpu_dev *d = c->d;
	struct vb2_buffer *src = &v4l2_m2m_next_src_buf(c->fh.m2m_ctx)->vb2_buf, *dst = &v4l2_m2m_next_dst_buf(c->fh.m2m_ctx)->vb2_buf;
	unsigned long fl;

	jpu_reset(d);
	wr(d, JPU_START, JPU_START_INIT);
	if (c->enc ? jpu_run_encode(c, src, dst) : jpu_run_decode(c, src, dst)) {
		jpu_finish(c, false, 0);
		return;
	}
	spin_lock_irqsave(&d->irqlock, fl);
	d->run = c;
	spin_unlock_irqrestore(&d->irqlock, fl);
	schedule_delayed_work(&d->watchdog, msecs_to_jiffies(2000));
	writel_relaxed(0x1234, d->sync);
	writel(JPU_START_GO, d->base + JPU_START);
}

static const struct v4l2_m2m_ops jpu_m2m_ops = { .device_run = jpu_device_run };

/* ---- formats ---- */

static bool is_jpeg(struct jpu_ctx *c, u32 type)
{
	return V4L2_TYPE_IS_OUTPUT(type) != c->enc;
}

static struct v4l2_pix_format *jpu_pix(struct jpu_ctx *c, u32 type)
{
	return V4L2_TYPE_IS_OUTPUT(type) ? &c->out : &c->cap;
}

static const struct jpu_format *jpu_try(struct jpu_ctx *c, u32 type, struct v4l2_pix_format *p)
{
	const struct jpu_format *f = c->f;
	u32 y;

	if (!V4L2_TYPE_IS_OUTPUT(type)) {	/* the capture side has the size and the colours of the source */
		p->width = c->out.width;
		p->height = c->out.height;
		p->colorspace = c->out.colorspace;
		p->ycbcr_enc = c->out.ycbcr_enc;
		p->quantization = c->out.quantization;
		p->xfer_func = c->out.xfer_func;
	} else {
		p->width = clamp_t(u32, p->width, JPU_MIN, JPU_MAX);
		p->height = clamp_t(u32, p->height, JPU_MIN, JPU_MAX);
		if (p->colorspace == V4L2_COLORSPACE_DEFAULT)
			p->colorspace = V4L2_COLORSPACE_JPEG;
	}
	p->field = V4L2_FIELD_NONE;
	if (is_jpeg(c, type)) {
		p->pixelformat = p->pixelformat == V4L2_PIX_FMT_MJPEG ? V4L2_PIX_FMT_MJPEG : V4L2_PIX_FMT_JPEG;
		p->bytesperline = 0;
		p->sizeimage = PAGE_ALIGN(clamp_t(u32, p->sizeimage ?: p->width * p->height, 32768, 200 << 20));
		return f;
	}
	f = jpu_find(p->pixelformat, c->enc ? -1 : c->f->code) ?: &jpu_formats[0];
	p->pixelformat = f->fourcc;
	p->bytesperline = ALIGN(clamp_t(u32, p->bytesperline, p->width, 16384), 16);
	y = p->bytesperline * ALIGN(p->height, f->h_align);
	p->sizeimage = y + (f->cw ? 2 * (y / f->cw / f->ch) : 0);
	return f;
}

static int jpu_querycap(struct file *f, void *p, struct v4l2_capability *cap)
{
	strscpy(cap->driver, "rtd1295-jpu", sizeof(cap->driver));
	strscpy(cap->card, to_ctx(f)->enc ? "RTD1295 JPEG encoder" : "RTD1295 JPEG decoder", sizeof(cap->card));
	return 0;
}

static int jpu_enum(struct file *file, void *p, struct v4l2_fmtdesc *d)
{
	struct jpu_ctx *c = to_ctx(file);
	int i, n = 0;

	if (is_jpeg(c, d->type)) {
		if (d->index > 1)
			return -EINVAL;
		d->pixelformat = d->index ? V4L2_PIX_FMT_MJPEG : V4L2_PIX_FMT_JPEG;
		return 0;
	}
	for (i = 0; i < ARRAY_SIZE(jpu_formats); i++)
		if ((c->enc || jpu_formats[i].code == c->f->code) && n++ == d->index) {
			d->pixelformat = jpu_formats[i].fourcc;
			return 0;
		}
	return -EINVAL;
}

static int jpu_g_fmt(struct file *f, void *p, struct v4l2_format *v)
{
	v->fmt.pix = *jpu_pix(to_ctx(f), v->type);
	return 0;
}

static int jpu_try_fmt(struct file *f, void *p, struct v4l2_format *v)
{
	jpu_try(to_ctx(f), v->type, &v->fmt.pix);
	return 0;
}

static void jpu_refresh_capture(struct jpu_ctx *c)
{
	const struct jpu_format *f;

	c->cap.bytesperline = 0;
	c->cap.sizeimage = 0;
	f = jpu_try(c, V4L2_BUF_TYPE_VIDEO_CAPTURE, &c->cap);
	if (!c->enc)
		c->f = f;
}

static int jpu_s_fmt(struct file *file, void *p, struct v4l2_format *v)
{
	struct jpu_ctx *c = to_ctx(file);
	const struct jpu_format *f;

	if (vb2_is_busy(v4l2_m2m_get_vq(c->fh.m2m_ctx, v->type)))
		return -EBUSY;
	f = jpu_try(c, v->type, &v->fmt.pix);
	if (!is_jpeg(c, v->type))
		c->f = f;
	*jpu_pix(c, v->type) = v->fmt.pix;
	if (V4L2_TYPE_IS_OUTPUT(v->type) && !vb2_is_busy(v4l2_m2m_get_dst_vq(c->fh.m2m_ctx)))
		jpu_refresh_capture(c);
	return 0;
}

static int jpu_g_selection(struct file *file, void *p, struct v4l2_selection *s)
{
	struct jpu_ctx *c = to_ctx(file);

	if (s->type != (c->enc ? V4L2_BUF_TYPE_VIDEO_OUTPUT : V4L2_BUF_TYPE_VIDEO_CAPTURE))
		return -EINVAL;
	switch (s->target) {
	case V4L2_SEL_TGT_CROP:
	case V4L2_SEL_TGT_CROP_DEFAULT:
	case V4L2_SEL_TGT_CROP_BOUNDS:
	case V4L2_SEL_TGT_COMPOSE:
	case V4L2_SEL_TGT_COMPOSE_DEFAULT:
	case V4L2_SEL_TGT_COMPOSE_BOUNDS:
		s->r = (struct v4l2_rect){ .width = c->out.width, .height = c->out.height };
		return 0;
	}
	return -EINVAL;
}

static int jpu_enum_framesizes(struct file *f, void *p, struct v4l2_frmsizeenum *e)
{
	if (e->index || (e->pixel_format != V4L2_PIX_FMT_JPEG && e->pixel_format != V4L2_PIX_FMT_MJPEG && !jpu_find(e->pixel_format, -1)))
		return -EINVAL;
	e->type = V4L2_FRMSIZE_TYPE_CONTINUOUS;
	e->stepwise = (struct v4l2_frmsize_stepwise){ JPU_MIN, JPU_MAX, 1, JPU_MIN, JPU_MAX, 1 };
	return 0;
}

static int jpu_subscribe(struct v4l2_fh *fh, const struct v4l2_event_subscription *s)
{
	if (s->type == V4L2_EVENT_EOS)
		return v4l2_event_subscribe(fh, s, 2, NULL);
	if (s->type == V4L2_EVENT_SOURCE_CHANGE)
		return v4l2_src_change_event_subscribe(fh, s);
	return v4l2_ctrl_subscribe_event(fh, s);
}

static const struct v4l2_ioctl_ops jpu_ioctls = {
	.vidioc_querycap = jpu_querycap,
	.vidioc_enum_fmt_vid_out = jpu_enum,
	.vidioc_enum_fmt_vid_cap = jpu_enum,
	.vidioc_g_fmt_vid_out = jpu_g_fmt,
	.vidioc_g_fmt_vid_cap = jpu_g_fmt,
	.vidioc_try_fmt_vid_out = jpu_try_fmt,
	.vidioc_try_fmt_vid_cap = jpu_try_fmt,
	.vidioc_s_fmt_vid_out = jpu_s_fmt,
	.vidioc_s_fmt_vid_cap = jpu_s_fmt,
	.vidioc_g_selection = jpu_g_selection,
	.vidioc_enum_framesizes = jpu_enum_framesizes,
	.vidioc_reqbufs = v4l2_m2m_ioctl_reqbufs,
	.vidioc_querybuf = v4l2_m2m_ioctl_querybuf,
	.vidioc_qbuf = v4l2_m2m_ioctl_qbuf,
	.vidioc_dqbuf = v4l2_m2m_ioctl_dqbuf,
	.vidioc_prepare_buf = v4l2_m2m_ioctl_prepare_buf,
	.vidioc_create_bufs = v4l2_m2m_ioctl_create_bufs,
	.vidioc_expbuf = v4l2_m2m_ioctl_expbuf,
	.vidioc_streamon = v4l2_m2m_ioctl_streamon,
	.vidioc_streamoff = v4l2_m2m_ioctl_streamoff,
	.vidioc_encoder_cmd = v4l2_m2m_ioctl_encoder_cmd,
	.vidioc_try_encoder_cmd = v4l2_m2m_ioctl_try_encoder_cmd,
	.vidioc_decoder_cmd = v4l2_m2m_ioctl_decoder_cmd,
	.vidioc_try_decoder_cmd = v4l2_m2m_ioctl_try_decoder_cmd,
	.vidioc_subscribe_event = jpu_subscribe,
	.vidioc_unsubscribe_event = v4l2_event_unsubscribe,
};

/* ---- queues ---- */

static int jpu_queue_setup(struct vb2_queue *q, unsigned int *n, unsigned int *planes, unsigned int sizes[], struct device *alloc[])
{
	struct jpu_ctx *c = vb2_get_drv_priv(q);
	u32 size = jpu_pix(c, q->type)->sizeimage;

	if (!c->enc && V4L2_TYPE_IS_OUTPUT(q->type))
		size += JPU_MARGIN;
	if (*planes)
		return *planes != 1 || sizes[0] < size ? -EINVAL : 0;
	*planes = 1;
	sizes[0] = size;
	return 0;
}

static int jpu_buf_init(struct vb2_buffer *vb)
{
	struct jpu_ctx *c = vb2_get_drv_priv(vb->vb2_queue);

	if (c->enc || !V4L2_TYPE_IS_OUTPUT(vb->type))
		return 0;
	to_buf(vb)->head = kzalloc(sizeof(struct jpu_head), GFP_KERNEL);
	return to_buf(vb)->head ? 0 : -ENOMEM;
}

static void jpu_buf_cleanup(struct vb2_buffer *vb)
{
	struct jpu_ctx *c = vb2_get_drv_priv(vb->vb2_queue);

	if (!c->enc && V4L2_TYPE_IS_OUTPUT(vb->type))
		kfree(to_buf(vb)->head);
}

static int jpu_buf_out_validate(struct vb2_buffer *vb)
{
	to_vb2_v4l2_buffer(vb)->field = V4L2_FIELD_NONE;
	return 0;
}

static int jpu_buf_prepare(struct vb2_buffer *vb)
{
	struct jpu_ctx *c = vb2_get_drv_priv(vb->vb2_queue);
	u32 need = jpu_pix(c, vb->type)->sizeimage;

	if (!is_jpeg(c, vb->type)) {
		if (vb2_plane_size(vb, 0) < need)
			return -EINVAL;
		if (V4L2_TYPE_IS_OUTPUT(vb->type) && vb2_get_plane_payload(vb, 0) < need)
			vb2_set_plane_payload(vb, 0, need);
	} else if (V4L2_TYPE_IS_OUTPUT(vb->type) && vb2_get_plane_payload(vb, 0) + JPU_MARGIN > vb2_plane_size(vb, 0)) {
		return -EINVAL;
	}
	return 0;
}

static void jpu_buf_queue(struct vb2_buffer *vb)
{
	struct jpu_ctx *c = vb2_get_drv_priv(vb->vb2_queue);
	static const struct v4l2_event change = {
		.type = V4L2_EVENT_SOURCE_CHANGE, .u.src_change.changes = V4L2_EVENT_SRC_CH_RESOLUTION };
	struct vb2_queue *dst = v4l2_m2m_get_dst_vq(c->fh.m2m_ctx);

	if (!V4L2_TYPE_IS_OUTPUT(vb->type) && vb2_is_streaming(vb->vb2_queue) && v4l2_m2m_dst_buf_is_last(c->fh.m2m_ctx)) {
		vb2_set_plane_payload(vb, 0, 0);
		to_vb2_v4l2_buffer(vb)->sequence = c->seq_cap++;
		v4l2_m2m_last_buffer_done(c->fh.m2m_ctx, to_vb2_v4l2_buffer(vb));
		return;
	}
	if (!c->enc && V4L2_TYPE_IS_OUTPUT(vb->type)) {
		struct jpu_head *h = to_buf(vb)->head;
		u32 w = 0, ht = 0;
		int code = jpu_read_header(c, vb, h, &w, &ht);

		h->ok = code >= 0;
		if (h->ok && (code != c->f->code || w != c->out.width || ht != c->out.height)) {
			h->ok = !vb2_is_busy(dst);	/* a picture that does not fit the buffers in use is an error */
			if (h->ok) {
				c->out.width = w;
				c->out.height = ht;
				c->f = jpu_find(c->f->fourcc, code);
				c->cap.pixelformat = c->f->fourcc;
				jpu_refresh_capture(c);
				c->announced = false;
			}
		}
		if (h->ok && !c->announced) {
			c->announced = true;
			v4l2_event_queue_fh(&c->fh, &change);
		}
		if (!h->ok)
			dev_warn_ratelimited(c->d->dev, "decoder: this JPEG cannot be decoded (%d: %ux%u)\n", code, w, ht);
	}
	v4l2_m2m_buf_queue(c->fh.m2m_ctx, to_vb2_v4l2_buffer(vb));
}

static struct vb2_v4l2_buffer *jpu_remove_buf(struct jpu_ctx *c, struct vb2_queue *q)
{
	return V4L2_TYPE_IS_OUTPUT(q->type) ? v4l2_m2m_src_buf_remove(c->fh.m2m_ctx) : v4l2_m2m_dst_buf_remove(c->fh.m2m_ctx);
}

static int jpu_start(struct vb2_queue *q, unsigned int count)
{
	struct jpu_ctx *c = vb2_get_drv_priv(q);

	*(V4L2_TYPE_IS_OUTPUT(q->type) ? &c->seq_out : &c->seq_cap) = 0;
	v4l2_m2m_update_start_streaming_state(c->fh.m2m_ctx, q);
	return 0;
}

static void jpu_stop(struct vb2_queue *q)
{
	struct jpu_ctx *c = vb2_get_drv_priv(q);
	struct vb2_v4l2_buffer *v;

	v4l2_m2m_update_stop_streaming_state(c->fh.m2m_ctx, q);
	if (V4L2_TYPE_IS_OUTPUT(q->type))
		c->announced = false;
	while ((v = jpu_remove_buf(c, q)))
		v4l2_m2m_buf_done(v, VB2_BUF_STATE_ERROR);
}

static const struct vb2_ops jpu_vb2_ops = {
	.queue_setup = jpu_queue_setup,
	.buf_init = jpu_buf_init,
	.buf_cleanup = jpu_buf_cleanup,
	.buf_out_validate = jpu_buf_out_validate,
	.buf_prepare = jpu_buf_prepare,
	.buf_queue = jpu_buf_queue,
	.start_streaming = jpu_start,
	.stop_streaming = jpu_stop,
};

static int jpu_queue_init(void *priv, struct vb2_queue *src, struct vb2_queue *dst)
{
	struct jpu_ctx *c = priv;
	struct vb2_queue *q[] = { src, dst };
	int i, ret = 0;

	for (i = 0; !ret && i < 2; i++) {
		q[i]->type = i ? V4L2_BUF_TYPE_VIDEO_CAPTURE : V4L2_BUF_TYPE_VIDEO_OUTPUT;
		q[i]->io_modes = VB2_MMAP | VB2_DMABUF;
		q[i]->drv_priv = c;
		q[i]->buf_struct_size = sizeof(struct jpu_buffer);
		q[i]->ops = &jpu_vb2_ops;
		q[i]->mem_ops = &vb2_dma_contig_memops;
		q[i]->timestamp_flags = V4L2_BUF_FLAG_TIMESTAMP_COPY;
		q[i]->lock = &c->d->lock;
		q[i]->dev = c->d->dev;
		ret = vb2_queue_init(q[i]);
	}
	return ret;
}

/* ---- files ---- */

static int jpu_s_ctrl(struct v4l2_ctrl *k)
{
	struct jpu_ctx *c = container_of(k->handler, struct jpu_ctx, ctrls);

	if (k->id == V4L2_CID_JPEG_COMPRESSION_QUALITY)
		c->quality = k->val;
	else if (k->id == V4L2_CID_JPEG_RESTART_INTERVAL)
		c->restart = k->val;
	return 0;
}

static const struct v4l2_ctrl_ops jpu_ctrl_ops = { .s_ctrl = jpu_s_ctrl };

static int jpu_open(struct file *file)
{
	struct jpu_dev *d = video_drvdata(file);
	struct jpu_ctx *c = kzalloc(sizeof(*c), GFP_KERNEL);
	int ret;

	if (!c)
		return -ENOMEM;
	c->d = d;
	c->enc = video_devdata(file) == &d->vdev[0];
	c->f = &jpu_formats[0];
	c->out = (struct v4l2_pix_format){ .width = 1280, .height = 720, .pixelformat = V4L2_PIX_FMT_NV12 };
	jpu_try(c, V4L2_BUF_TYPE_VIDEO_OUTPUT, &c->out);
	c->cap.pixelformat = V4L2_PIX_FMT_NV12;
	jpu_refresh_capture(c);
	v4l2_fh_init(&c->fh, video_devdata(file));
	v4l2_ctrl_handler_init(&c->ctrls, 2);
	if (c->enc) {
		v4l2_ctrl_new_std(&c->ctrls, &jpu_ctrl_ops, V4L2_CID_JPEG_COMPRESSION_QUALITY, 5, 100, 1, 85);
		v4l2_ctrl_new_std(&c->ctrls, &jpu_ctrl_ops, V4L2_CID_JPEG_RESTART_INTERVAL, 0, 65535, 1, 0);
	}
	c->fh.ctrl_handler = &c->ctrls;
	ret = c->ctrls.error ?: v4l2_ctrl_handler_setup(&c->ctrls);
	if (!ret) {
		c->fh.m2m_ctx = v4l2_m2m_ctx_init(d->m2m, c, jpu_queue_init);
		ret = PTR_ERR_OR_ZERO(c->fh.m2m_ctx);
	}
	if (ret) {
		v4l2_ctrl_handler_free(&c->ctrls);
		v4l2_fh_exit(&c->fh);
		kfree(c);
		return ret;
	}
	v4l2_fh_add(&c->fh, file);
	return 0;
}

static int jpu_release(struct file *file)
{
	struct jpu_ctx *c = to_ctx(file);
	struct jpu_dev *d = c->d;

	mutex_lock(&d->lock);
	v4l2_m2m_ctx_release(c->fh.m2m_ctx);
	mutex_unlock(&d->lock);
	v4l2_ctrl_handler_free(&c->ctrls);
	v4l2_fh_del(&c->fh, file);
	v4l2_fh_exit(&c->fh);
	kfree(c);
	return 0;
}

static const struct v4l2_file_operations jpu_fops = {
	.owner = THIS_MODULE,
	.open = jpu_open,
	.release = jpu_release,
	.poll = v4l2_m2m_fop_poll,
	.unlocked_ioctl = video_ioctl2,
	.mmap = v4l2_m2m_fop_mmap,
};

static int jpu_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct jpu_dev *d = devm_kzalloc(dev, sizeof(*d), GFP_KERNEL);
	int ret, irq, i;

	if (!d)
		return -ENOMEM;
	d->dev = dev;
	platform_set_drvdata(pdev, d);
	mutex_init(&d->lock);
	spin_lock_init(&d->irqlock);
	INIT_DELAYED_WORK(&d->watchdog, jpu_watchdog);
	d->base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(d->base))
		return PTR_ERR(d->base);
	d->sync = devm_ioremap(dev, 0x9801a020, 4);
	if (!d->sync)
		return -ENOMEM;
	d->rst = devm_reset_control_get_exclusive(dev, NULL);
	if (IS_ERR(d->rst))
		return PTR_ERR(d->rst);
	d->clk = devm_clk_get_enabled(dev, NULL);
	if (IS_ERR(d->clk))
		return PTR_ERR(d->clk);
	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(31));
	if (ret)
		return ret;
	vb2_dma_contig_set_max_seg_size(dev, DMA_BIT_MASK(31));
	jpu_reset(d);
	wr(d, JPU_BBC_BAS, 0x12345678);
	if (rd(d, JPU_BBC_BAS) != 0x12345678) {	/* 0xdeadbeef: the bus does not reach the unit */
		dev_err(dev, "no answer: %#x\n", rd(d, JPU_BBC_BAS));
		ret = -ENODEV;
		goto err_reset;
	}
	irq = platform_get_irq(pdev, 0);
	ret = irq < 0 ? irq : devm_request_irq(dev, irq, jpu_irq, 0, "rtd1295-jpu", d);
	if (ret)
		goto err_reset;
	ret = v4l2_device_register(dev, &d->v4l2);
	if (ret)
		goto err_reset;
	d->m2m = v4l2_m2m_init(&jpu_m2m_ops);
	if (IS_ERR(d->m2m)) {
		ret = PTR_ERR(d->m2m);
		goto err_v4l2;
	}
	for (i = 0; i < 2; i++) {
		struct video_device *v = &d->vdev[i];

		strscpy(v->name, i ? "rtd1295-jpeg-decoder" : "rtd1295-jpeg-encoder", sizeof(v->name));
		v->fops = &jpu_fops;
		v->ioctl_ops = &jpu_ioctls;
		v->release = video_device_release_empty;
		v->lock = &d->lock;
		v->vfl_dir = VFL_DIR_M2M;
		v->v4l2_dev = &d->v4l2;
		v->device_caps = V4L2_CAP_VIDEO_M2M | V4L2_CAP_STREAMING;
		v4l2_disable_ioctl(v, i ? VIDIOC_ENCODER_CMD : VIDIOC_DECODER_CMD);
		v4l2_disable_ioctl(v, i ? VIDIOC_TRY_ENCODER_CMD : VIDIOC_TRY_DECODER_CMD);
		video_set_drvdata(v, d);
		ret = video_register_device(v, VFL_TYPE_VIDEO, -1);
		if (ret)
			goto err_video;
	}
	dev_info(dev, "JPEG encoder on %s, decoder on %s\n", video_device_node_name(&d->vdev[0]), video_device_node_name(&d->vdev[1]));
	return 0;

err_video:
	if (i)
		video_unregister_device(&d->vdev[0]);
	v4l2_m2m_release(d->m2m);
err_v4l2:
	v4l2_device_unregister(&d->v4l2);
err_reset:
	reset_control_assert(d->rst);
	return ret;
}

static void jpu_remove(struct platform_device *pdev)
{
	struct jpu_dev *d = platform_get_drvdata(pdev);

	video_unregister_device(&d->vdev[1]);
	video_unregister_device(&d->vdev[0]);
	v4l2_m2m_release(d->m2m);
	v4l2_device_unregister(&d->v4l2);
	cancel_delayed_work_sync(&d->watchdog);
	reset_control_assert(d->rst);
}

static const struct of_device_id jpu_of_match[] = { { .compatible = "realtek,rtd1295-jpu" }, { } };
MODULE_DEVICE_TABLE(of, jpu_of_match);

static struct platform_driver jpu_driver = {
	.probe = jpu_probe,
	.remove = jpu_remove,
	.driver = { .name = "rtd1295-jpu", .of_match_table = jpu_of_match },
};
module_platform_driver(jpu_driver);
MODULE_DESCRIPTION("Realtek RTD1295 JPEG encoder and decoder");
MODULE_LICENSE("GPL");
