// SPDX-License-Identifier: GPL-2.0-only
/*
 * Scaler of the Realtek RTD1295 "streaming engine" (SE), a 2D engine fed by a command queue, as a V4L2
 * memory-to-memory device. It scales every plane with an 8-tap horizontal and a 4-tap vertical polyphase filter.
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/reset.h>
#include <linux/workqueue.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-device.h>
#include <media/v4l2-event.h>
#include <media/v4l2-ioctl.h>
#include <media/v4l2-mem2mem.h>
#include <media/videobuf2-dma-contig.h>

#include "rtd1295-se-coef.h"

static int debug;
module_param(debug, int, 0644);
static int phase = -1;
module_param(phase, int, 0644);
MODULE_PARM_DESC(phase, "first sample position in 1/16 of a source pixel (-1: centred)");

/* queue 0 only */
#define SE_BASE		0x000
#define SE_LIMIT	0x00c
#define SE_RPTR		0x018
#define SE_WPTR		0x024
#define SE_FORMAT	0x040
#define SE_ADDR(ch)	(0x094 + (ch) * 4)
#define SE_PITCH(ch)	(0x0a4 + (ch) * 4)
#define SE_CLIP_X(ch)	(0x128 + (ch) * 4)
#define SE_CLIP_Y(ch)	(0x138 + (ch) * 4)
#define SE_FILTER	0x1dc
#define SE_FILTER_8H_4V	(BIT(2) | 2 << 3)
#define SE_HSTEP	0x1e8	/* source pixels per output pixel, 4.14; the first position in 1/16 at bit 18 */
#define SE_VSTEP	0x1f4
#define SE_HCOEF(i)	((i) < 32 ? 0x200 + (i) * 4 : 0x558 + ((i) - 32) * 4)
#define SE_VCOEF(i)	((i) < 16 ? 0x280 + (i) * 4 : 0x5d8 + ((i) - 16) * 4)
#define SE_CTRL		0x458	/* CTRL, INTS, INTE: bit 0 is the value written to the other bits that are 1 */
#define  SE_CTRL_GO	(BIT(1) | BIT(2) | BIT(0))
#define  SE_CTRL_STOP	BIT(1)
#define SE_IDLE		0x464
#define SE_INTS		0x474
#define SE_INTE		0x480
#define  SE_INT_ERROR	BIT(2)
#define  SE_INT_EMPTY	BIT(3)
#define  SE_INT_FORMAT	BIT(16)
#define SE_GATE		0x80c

#define SE_OP_REG	1
#define SE_OP_STRETCH	6
#define SE_OP_NOP	15
#define SE_CMD_WORDS	8

#define SE_FMT_RGB565	4
#define SE_FMT_ARGB	7
#define SE_FMT_Y	8
#define SE_FMT_CBCR	9

#define SE_MIN		16
#define SE_MAX		4096

struct se_plane { u8 bytes, hdiv, vdiv, se; };	/* bytes per sample; hdiv relates to samples of that size */

struct se_format {
	u32 fourcc;
	u8 group;		/* the engine scales within a group */
	u8 num, align;		/* line length alignment, so that every plane's is a multiple of 16 */
	struct se_plane p[3];
};

static const struct se_format se_formats[] = {
	{ V4L2_PIX_FMT_NV12, 0, 2, 16, { { 1, 1, 1, SE_FMT_Y }, { 1, 1, 2, SE_FMT_CBCR } } },
	{ V4L2_PIX_FMT_NV16, 0, 2, 16, { { 1, 1, 1, SE_FMT_Y }, { 1, 1, 1, SE_FMT_CBCR } } },
	{ V4L2_PIX_FMT_NV21, 1, 2, 16, { { 1, 1, 1, SE_FMT_Y }, { 1, 1, 2, SE_FMT_CBCR } } },
	{ V4L2_PIX_FMT_NV61, 1, 2, 16, { { 1, 1, 1, SE_FMT_Y }, { 1, 1, 1, SE_FMT_CBCR } } },
	{ V4L2_PIX_FMT_YUV420, 2, 3, 32, { { 1, 1, 1, SE_FMT_Y }, { 1, 2, 2, SE_FMT_Y }, { 1, 2, 2, SE_FMT_Y } } },
	{ V4L2_PIX_FMT_YUV422P, 2, 3, 32, { { 1, 1, 1, SE_FMT_Y }, { 1, 2, 1, SE_FMT_Y }, { 1, 2, 1, SE_FMT_Y } } },
	{ V4L2_PIX_FMT_YVU420, 3, 3, 32, { { 1, 1, 1, SE_FMT_Y }, { 1, 2, 2, SE_FMT_Y }, { 1, 2, 2, SE_FMT_Y } } },
	{ V4L2_PIX_FMT_GREY, 4, 1, 16, { { 1, 1, 1, SE_FMT_Y } } },
	{ V4L2_PIX_FMT_RGB565, 5, 1, 16, { { 2, 1, 1, SE_FMT_RGB565 } } },
	{ V4L2_PIX_FMT_XBGR32, 6, 1, 16, { { 4, 1, 1, SE_FMT_ARGB } } },
	{ V4L2_PIX_FMT_ABGR32, 7, 1, 16, { { 4, 1, 1, SE_FMT_ARGB } } },
	{ V4L2_PIX_FMT_RGBX32, 8, 1, 16, { { 4, 1, 1, SE_FMT_ARGB } } },
	{ V4L2_PIX_FMT_RGBA32, 9, 1, 16, { { 4, 1, 1, SE_FMT_ARGB } } },
};

struct se_queue {
	const struct se_format *f;
	struct v4l2_pix_format pix;
	struct v4l2_rect rect;		/* crop of the source, compose of the result */
	u32 sequence;
};

struct se_dev {
	struct device *dev;
	void __iomem *base, *sync;
	struct clk *clk;
	struct reset_control *rst;
	struct v4l2_device v4l2;
	struct video_device vdev;
	struct v4l2_m2m_dev *m2m;
	struct mutex lock;
	struct workqueue_struct *wq;
	struct completion done;
	u32 status;
	u32 *ring;
	dma_addr_t ring_dma;
	unsigned int pos;
	int hrow, vrow;		/* filter tables loaded */
};

struct se_ctx {
	struct v4l2_fh fh;
	struct se_dev *d;
	struct se_queue out, cap;
	struct work_struct work;
};

static inline struct se_ctx *to_ctx(struct file *f) { return container_of(file_to_v4l2_fh(f), struct se_ctx, fh); }
static void wr(struct se_dev *d, u32 reg, u32 v) { writel(v, d->base + reg); }
static u32 rd(struct se_dev *d, u32 reg) { return readl(d->base + reg); }

/* ---- the engine ---- */

static void se_cmd(struct se_dev *d, u32 a, u32 b, u32 c, u32 e)
{
	u32 *p = d->ring + d->pos;
	int i;

	p[0] = a, p[1] = b, p[2] = c, p[3] = e;
	for (i = 4; i < SE_CMD_WORDS; i++)
		p[i] = SE_OP_NOP;
	d->pos += SE_CMD_WORDS;
}

static void se_set(struct se_dev *d, u32 reg, u32 v) { se_cmd(d, SE_OP_REG | reg << 4, v, SE_OP_NOP, SE_OP_NOP); }

static void se_filter(struct se_dev *d, u32 hstep, u32 vstep)
{
	int h = 0, v = 0, i;

	while (h < ARRAY_SIZE(se_ratio) - 1 && hstep > se_ratio[h] + 64)
		h++;
	while (v < ARRAY_SIZE(se_ratio) - 1 && vstep > se_ratio[v] + 64)
		v++;
	for (i = 0; h != d->hrow && i < 64; i++)
		wr(d, SE_HCOEF(i), se_hcoef[h][i] & 0x3fff);
	for (i = 0; v != d->vrow && i < 32; i++)
		wr(d, SE_VCOEF(i), se_vcoef[v][i] & 0x3fff);
	d->hrow = h;
	d->vrow = v;
}

static u32 se_step(u32 src, u32 dst)
{
	u32 step = DIV_ROUND_CLOSEST(src << 14, dst), first = 0;

	/* the middle of the first output pixel; a position before the first source pixel is not possible */
	if (phase >= 0)
		first = min(phase, 15);
	else if (step > 1 << 14)
		first = min_t(u32, (step - (1 << 14) + (1 << 10)) >> 11, 15);
	return first << 18 | step;
}

static void se_reset(struct se_dev *d)
{
	reset_control_assert(d->rst);
	udelay(10);
	reset_control_deassert(d->rst);
	udelay(10);
	wr(d, SE_CTRL, SE_CTRL_STOP);
	wr(d, SE_INTE, ~1);
	wr(d, SE_INTS, ~1);
	wr(d, SE_GATE, rd(d, SE_GATE) & ~GENMASK(31, 27));
	wr(d, SE_CLIP_X(0), 0);
	wr(d, SE_CLIP_X(1), 0);
	d->hrow = d->vrow = -1;
}

static irqreturn_t se_irq(int irq, void *p)
{
	struct se_dev *d = p;
	u32 s = rd(d, SE_INTS) & ~1;

	if (!s)
		return IRQ_NONE;
	wr(d, SE_INTE, ~1);
	wr(d, SE_INTS, ~1);
	d->status = s;
	complete(&d->done);
	return IRQ_HANDLED;
}

static int se_run(struct se_dev *d)
{
	wr(d, SE_CTRL, SE_CTRL_STOP);
	wr(d, SE_INTS, ~1);
	wr(d, SE_BASE, d->ring_dma);
	wr(d, SE_LIMIT, d->ring_dma + PAGE_SIZE);
	wr(d, SE_RPTR, d->ring_dma);
	wr(d, SE_WPTR, d->ring_dma + d->pos * 4);
	reinit_completion(&d->done);
	d->status = 0;
	/* the bus bridge holds writes to memory back until told to flush them */
	dsb(st);
	writel_relaxed(0x1234, d->sync);
	dsb(st);
	wr(d, SE_INTE, SE_INT_ERROR | SE_INT_EMPTY | SE_INT_FORMAT | 1);
	wr(d, SE_CTRL, SE_CTRL_GO);
	if (!wait_for_completion_timeout(&d->done, msecs_to_jiffies(500)) || d->status & (SE_INT_ERROR | SE_INT_FORMAT)) {
		dev_err(d->dev, "failed: status %#x ints %#x idle %u read %#x write %#x\n", d->status, rd(d, SE_INTS),
			rd(d, SE_IDLE), rd(d, SE_RPTR), rd(d, SE_WPTR));
		se_reset(d);
		return -EIO;
	}
	while (!(rd(d, SE_IDLE) & 1))
		cpu_relax();
	wr(d, SE_CTRL, SE_CTRL_STOP);
	return 0;
}

static u32 se_plane_offset(const struct se_queue *q, int n)
{
	u32 o = 0;
	int i;

	for (i = 0; i < n; i++)
		o += q->pix.bytesperline / q->f->p[i].hdiv * DIV_ROUND_UP(q->pix.height, q->f->p[i].vdiv);
	return o;
}

static int se_scale(struct se_ctx *c, dma_addr_t src, dma_addr_t dst)
{
	struct se_dev *d = c->d;
	const struct se_queue *a = &c->out, *b = &c->cap;
	int i;

	d->pos = 0;
	se_filter(d, (a->rect.width << 14) / b->rect.width, (a->rect.height << 14) / b->rect.height);
	se_set(d, SE_FILTER, SE_FILTER_8H_4V);
	for (i = 0; i < b->f->num; i++) {
		const struct se_plane *p = &a->f->p[i], *q = &b->f->p[i];
		u32 sw = a->rect.width / p->hdiv, sh = a->rect.height / p->vdiv;
		u32 dw = b->rect.width / q->hdiv, dh = b->rect.height / q->vdiv;

		se_set(d, SE_FORMAT, BIT(4) | p->se | BIT(16) | BIT(18) | BIT(20) | BIT(21) | BIT(22));	/* little endian, rounding */
		se_set(d, SE_ADDR(0), src + se_plane_offset(a, i));
		se_set(d, SE_PITCH(0), a->pix.bytesperline / p->hdiv);
		se_set(d, SE_ADDR(1), dst + se_plane_offset(b, i));
		se_set(d, SE_PITCH(1), b->pix.bytesperline / q->hdiv);
		se_set(d, SE_HSTEP, se_step(sw, dw));
		se_set(d, SE_VSTEP, se_step(sh, dh));
		se_cmd(d, SE_OP_STRETCH | b->rect.left / q->hdiv << 4 | b->rect.top / q->vdiv << 16 | (sw != dw) << 29 | (sh != dh) << 30,
		       (dw & 0xfff) | (dh & 0xfff) << 12 | BIT(29) | 1 << 30,
		       a->rect.left / p->hdiv | a->rect.top / p->vdiv << 12,
		       sw | (sh & 0xfff) << 13 | 1 << 25);
	}
	return se_run(d);
}

static void se_work(struct work_struct *w)
{
	struct se_ctx *c = container_of(w, struct se_ctx, work);
	struct vb2_v4l2_buffer *src = v4l2_m2m_src_buf_remove(c->fh.m2m_ctx), *dst = v4l2_m2m_dst_buf_remove(c->fh.m2m_ctx);
	ktime_t t = ktime_get();
	int ret = se_scale(c, vb2_dma_contig_plane_dma_addr(&src->vb2_buf, 0), vb2_dma_contig_plane_dma_addr(&dst->vb2_buf, 0));

	if (debug)
		dev_info(c->d->dev, "%dx%d -> %dx%d: %d, %lld us\n", c->out.rect.width, c->out.rect.height, c->cap.rect.width,
			 c->cap.rect.height, ret, ktime_us_delta(ktime_get(), t));
	v4l2_m2m_buf_copy_metadata(src, dst, true);
	src->sequence = c->out.sequence++;
	dst->sequence = c->cap.sequence++;
	vb2_set_plane_payload(&dst->vb2_buf, 0, c->cap.pix.sizeimage);
	v4l2_m2m_buf_done(src, ret ? VB2_BUF_STATE_ERROR : VB2_BUF_STATE_DONE);
	v4l2_m2m_buf_done(dst, ret ? VB2_BUF_STATE_ERROR : VB2_BUF_STATE_DONE);
	v4l2_m2m_job_finish(c->d->m2m, c->fh.m2m_ctx);
}

static void se_device_run(void *p)
{
	struct se_ctx *c = p;

	queue_work(c->d->wq, &c->work);
}

static const struct v4l2_m2m_ops se_m2m_ops = { .device_run = se_device_run };

/* ---- buffers ---- */

static struct se_queue *se_q(struct se_ctx *c, u32 type) { return V4L2_TYPE_IS_OUTPUT(type) ? &c->out : &c->cap; }

static int se_queue_setup(struct vb2_queue *q, unsigned int *n, unsigned int *planes, unsigned int sizes[], struct device *dv[])
{
	struct se_queue *s = se_q(vb2_get_drv_priv(q), q->type);

	if (*planes)
		return sizes[0] < s->pix.sizeimage ? -EINVAL : 0;
	*planes = 1;
	sizes[0] = s->pix.sizeimage;
	return 0;
}

static int se_buf_prepare(struct vb2_buffer *vb)
{
	struct se_queue *s = se_q(vb2_get_drv_priv(vb->vb2_queue), vb->type);

	to_vb2_v4l2_buffer(vb)->field = V4L2_FIELD_NONE;
	if (vb2_plane_size(vb, 0) < s->pix.sizeimage)
		return -EINVAL;
	if (vb2_dma_contig_plane_dma_addr(vb, 0) & 15)
		return -EINVAL;
	if (!V4L2_TYPE_IS_OUTPUT(vb->type))
		vb2_set_plane_payload(vb, 0, s->pix.sizeimage);
	return 0;
}

static void se_buf_queue(struct vb2_buffer *vb)
{
	struct se_ctx *c = vb2_get_drv_priv(vb->vb2_queue);

	v4l2_m2m_buf_queue(c->fh.m2m_ctx, to_vb2_v4l2_buffer(vb));
}

static struct vb2_v4l2_buffer *se_take(struct se_ctx *c, struct vb2_queue *q)
{
	return V4L2_TYPE_IS_OUTPUT(q->type) ? v4l2_m2m_src_buf_remove(c->fh.m2m_ctx) : v4l2_m2m_dst_buf_remove(c->fh.m2m_ctx);
}

static int se_start(struct vb2_queue *q, unsigned int count)
{
	struct se_ctx *c = vb2_get_drv_priv(q);
	const struct v4l2_rect *a = &c->out.rect, *b = &c->cap.rect;
	struct vb2_v4l2_buffer *v;

	se_q(c, q->type)->sequence = 0;
	/* a step below 16 source pixels, and formats the engine keeps apart */
	if (c->out.f->group == c->cap.f->group && a->width < b->width * 16 && a->height < b->height * 16)
		return 0;
	while ((v = se_take(c, q)))
		v4l2_m2m_buf_done(v, VB2_BUF_STATE_QUEUED);
	return -EINVAL;
}

static void se_stop(struct vb2_queue *q)
{
	struct vb2_v4l2_buffer *v;

	while ((v = se_take(vb2_get_drv_priv(q), q)))
		v4l2_m2m_buf_done(v, VB2_BUF_STATE_ERROR);
}

static const struct vb2_ops se_vb2_ops = {
	.queue_setup = se_queue_setup,
	.buf_prepare = se_buf_prepare,
	.buf_queue = se_buf_queue,
	.start_streaming = se_start,
	.stop_streaming = se_stop,
};

static int se_queue_init(void *priv, struct vb2_queue *src, struct vb2_queue *dst)
{
	struct se_ctx *c = priv;
	struct vb2_queue *q[] = { src, dst };
	int i, ret = 0;

	for (i = 0; !ret && i < 2; i++) {
		q[i]->type = i ? V4L2_BUF_TYPE_VIDEO_CAPTURE : V4L2_BUF_TYPE_VIDEO_OUTPUT;
		q[i]->io_modes = VB2_MMAP | VB2_DMABUF;
		q[i]->drv_priv = c;
		q[i]->buf_struct_size = sizeof(struct v4l2_m2m_buffer);
		q[i]->ops = &se_vb2_ops;
		q[i]->mem_ops = &vb2_dma_contig_memops;
		q[i]->timestamp_flags = V4L2_BUF_FLAG_TIMESTAMP_COPY;
		q[i]->lock = &c->d->lock;
		q[i]->dev = c->d->dev;
		ret = vb2_queue_init(q[i]);
	}
	return ret;
}

/* ---- ioctls ---- */

static const struct se_format *se_find(u32 fourcc)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(se_formats); i++)
		if (se_formats[i].fourcc == fourcc)
			return &se_formats[i];
	return NULL;
}

static int se_querycap(struct file *f, void *p, struct v4l2_capability *cap)
{
	strscpy(cap->driver, "rtd1295-se", sizeof(cap->driver));
	strscpy(cap->card, "RTD1295 2D scaler", sizeof(cap->card));
	return 0;
}

static int se_enum(struct file *f, void *p, struct v4l2_fmtdesc *d)
{
	struct se_ctx *c = to_ctx(f);
	unsigned int i, n = 0;

	for (i = 0; i < ARRAY_SIZE(se_formats); i++) {
		if (!V4L2_TYPE_IS_OUTPUT(d->type) && se_formats[i].group != c->out.f->group)
			continue;	/* what the present source can be turned into */
		if (n++ == d->index) {
			d->pixelformat = se_formats[i].fourcc;
			return 0;
		}
	}
	return -EINVAL;
}

static const struct se_format *se_try(struct se_ctx *c, struct v4l2_format *v)
{
	struct v4l2_pix_format *p = &v->fmt.pix;
	const struct se_format *f = se_find(p->pixelformat);
	struct se_queue q = {};

	if (!V4L2_TYPE_IS_OUTPUT(v->type) && (!f || f->group != c->out.f->group))
		f = c->out.f;
	if (!f)
		f = &se_formats[0];
	p->pixelformat = f->fourcc;
	p->width = ALIGN(clamp_t(u32, p->width, SE_MIN, SE_MAX), 2);
	p->height = ALIGN(clamp_t(u32, p->height, SE_MIN, SE_MAX), 2);
	p->bytesperline = ALIGN(clamp_t(u32, p->bytesperline, p->width * f->p[0].bytes, 32768), f->align);
	p->field = V4L2_FIELD_NONE;
	if (V4L2_TYPE_IS_OUTPUT(v->type)) {
		if (p->colorspace == V4L2_COLORSPACE_DEFAULT)
			p->colorspace = f->group < 5 ? V4L2_COLORSPACE_REC709 : V4L2_COLORSPACE_SRGB;
	} else {
		p->colorspace = c->out.pix.colorspace;
		p->xfer_func = c->out.pix.xfer_func;
		p->ycbcr_enc = c->out.pix.ycbcr_enc;
		p->quantization = c->out.pix.quantization;
	}
	q.f = f;
	q.pix = *p;
	p->sizeimage = se_plane_offset(&q, f->num);
	return f;
}

static int se_g_fmt(struct file *f, void *p, struct v4l2_format *v)
{
	v->fmt.pix = se_q(to_ctx(f), v->type)->pix;
	return 0;
}

static int se_try_fmt(struct file *f, void *p, struct v4l2_format *v)
{
	se_try(to_ctx(f), v);
	return 0;
}

static void se_apply(struct se_queue *q, const struct se_format *f, const struct v4l2_pix_format *p)
{
	q->f = f;
	q->pix = *p;
	q->rect = (struct v4l2_rect){ .width = p->width, .height = p->height };
}

static int se_s_fmt(struct file *f, void *p, struct v4l2_format *v)
{
	struct se_ctx *c = to_ctx(f);

	if (vb2_is_busy(v4l2_m2m_get_vq(c->fh.m2m_ctx, v->type)))
		return -EBUSY;
	se_apply(se_q(c, v->type), se_try(c, v), &v->fmt.pix);
	if (V4L2_TYPE_IS_OUTPUT(v->type) && !vb2_is_busy(v4l2_m2m_get_dst_vq(c->fh.m2m_ctx))) {
		struct v4l2_format w = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .fmt.pix = c->cap.pix };
		struct v4l2_rect r = c->cap.rect;

		if (c->cap.f->group != c->out.f->group) {
			w.fmt.pix.pixelformat = c->out.f->fourcc;
			w.fmt.pix.bytesperline = 0;
		}
		se_apply(&c->cap, se_try(c, &w), &w.fmt.pix);
		c->cap.rect = r;
	}
	return 0;
}

static int se_g_selection(struct file *f, void *p, struct v4l2_selection *s)
{
	bool out = V4L2_TYPE_IS_OUTPUT(s->type);
	struct se_queue *q = se_q(to_ctx(f), s->type);

	if (!out && s->type != V4L2_BUF_TYPE_VIDEO_CAPTURE)
		return -EINVAL;
	if (s->target == (out ? V4L2_SEL_TGT_CROP : V4L2_SEL_TGT_COMPOSE))
		s->r = q->rect;
	else if (s->target == (out ? V4L2_SEL_TGT_CROP_DEFAULT : V4L2_SEL_TGT_COMPOSE_DEFAULT) ||
		 s->target == (out ? V4L2_SEL_TGT_CROP_BOUNDS : V4L2_SEL_TGT_COMPOSE_BOUNDS))
		s->r = (struct v4l2_rect){ .width = q->pix.width, .height = q->pix.height };
	else
		return -EINVAL;
	return 0;
}

static int se_s_selection(struct file *f, void *p, struct v4l2_selection *s)
{
	struct se_ctx *c = to_ctx(f);
	struct se_queue *q = se_q(c, s->type);
	struct v4l2_rect r = s->r;

	if (s->type != V4L2_BUF_TYPE_VIDEO_OUTPUT && s->type != V4L2_BUF_TYPE_VIDEO_CAPTURE)
		return -EINVAL;
	if (s->target != (V4L2_TYPE_IS_OUTPUT(s->type) ? V4L2_SEL_TGT_CROP : V4L2_SEL_TGT_COMPOSE))
		return -EINVAL;
	if (vb2_is_streaming(v4l2_m2m_get_vq(c->fh.m2m_ctx, s->type)))
		return -EBUSY;
	r.left = clamp_t(int, r.left, 0, q->pix.width - SE_MIN) & ~1;
	r.top = clamp_t(int, r.top, 0, q->pix.height - SE_MIN) & ~1;
	r.width = clamp_t(u32, r.width, SE_MIN, q->pix.width - r.left) & ~1;
	r.height = clamp_t(u32, r.height, SE_MIN, q->pix.height - r.top) & ~1;
	s->r = q->rect = r;
	return 0;
}

static int se_enum_framesizes(struct file *f, void *p, struct v4l2_frmsizeenum *e)
{
	if (e->index || !se_find(e->pixel_format))
		return -EINVAL;
	e->type = V4L2_FRMSIZE_TYPE_STEPWISE;
	e->stepwise = (struct v4l2_frmsize_stepwise){ SE_MIN, SE_MAX, 2, SE_MIN, SE_MAX, 2 };
	return 0;
}

static const struct v4l2_ioctl_ops se_ioctls = {
	.vidioc_querycap = se_querycap,
	.vidioc_enum_fmt_vid_out = se_enum,
	.vidioc_enum_fmt_vid_cap = se_enum,
	.vidioc_g_fmt_vid_out = se_g_fmt,
	.vidioc_g_fmt_vid_cap = se_g_fmt,
	.vidioc_try_fmt_vid_out = se_try_fmt,
	.vidioc_try_fmt_vid_cap = se_try_fmt,
	.vidioc_s_fmt_vid_out = se_s_fmt,
	.vidioc_s_fmt_vid_cap = se_s_fmt,
	.vidioc_g_selection = se_g_selection,
	.vidioc_s_selection = se_s_selection,
	.vidioc_enum_framesizes = se_enum_framesizes,
	.vidioc_reqbufs = v4l2_m2m_ioctl_reqbufs,
	.vidioc_querybuf = v4l2_m2m_ioctl_querybuf,
	.vidioc_qbuf = v4l2_m2m_ioctl_qbuf,
	.vidioc_dqbuf = v4l2_m2m_ioctl_dqbuf,
	.vidioc_prepare_buf = v4l2_m2m_ioctl_prepare_buf,
	.vidioc_create_bufs = v4l2_m2m_ioctl_create_bufs,
	.vidioc_expbuf = v4l2_m2m_ioctl_expbuf,
	.vidioc_streamon = v4l2_m2m_ioctl_streamon,
	.vidioc_streamoff = v4l2_m2m_ioctl_streamoff,
};

static int se_open(struct file *f)
{
	struct se_dev *d = video_drvdata(f);
	struct se_ctx *c = kzalloc(sizeof(*c), GFP_KERNEL);
	struct v4l2_format v = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT };
	int ret;

	if (!c)
		return -ENOMEM;
	c->d = d;
	INIT_WORK(&c->work, se_work);
	v.fmt.pix.width = 1280;
	v.fmt.pix.height = 720;
	c->out.f = &se_formats[0];
	se_apply(&c->out, se_try(c, &v), &v.fmt.pix);
	se_apply(&c->cap, c->out.f, &v.fmt.pix);
	v4l2_fh_init(&c->fh, &d->vdev);
	c->fh.m2m_ctx = v4l2_m2m_ctx_init(d->m2m, c, se_queue_init);
	if (IS_ERR(c->fh.m2m_ctx)) {
		ret = PTR_ERR(c->fh.m2m_ctx);
		v4l2_fh_exit(&c->fh);
		kfree(c);
		return ret;
	}
	v4l2_fh_add(&c->fh, f);
	return 0;
}

static int se_release(struct file *f)
{
	struct se_ctx *c = to_ctx(f);
	struct se_dev *d = c->d;

	mutex_lock(&d->lock);
	v4l2_m2m_ctx_release(c->fh.m2m_ctx);
	mutex_unlock(&d->lock);
	v4l2_fh_del(&c->fh, f);
	v4l2_fh_exit(&c->fh);
	kfree(c);
	return 0;
}

static const struct v4l2_file_operations se_fops = {
	.owner = THIS_MODULE,
	.open = se_open,
	.release = se_release,
	.poll = v4l2_m2m_fop_poll,
	.unlocked_ioctl = video_ioctl2,
	.mmap = v4l2_m2m_fop_mmap,
};

/* the engine sits in the display domain, which the bootloader leaves in reset; the reset node has no phandle to name it by */
static int se_display_on(void)
{
	struct device_node *n = of_find_node_by_path("/soc@0/bus@98000000/syscon@0");
	struct regmap *crt = n ? syscon_node_to_regmap(n) : ERR_PTR(-ENODEV);

	of_node_put(n);
	return IS_ERR(crt) ? PTR_ERR(crt) : regmap_set_bits(crt, 0x50, BIT(15));
}

static int se_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct se_dev *d = devm_kzalloc(dev, sizeof(*d), GFP_KERNEL);
	int ret, irq;

	if (!d)
		return -ENOMEM;
	d->dev = dev;
	platform_set_drvdata(pdev, d);
	mutex_init(&d->lock);
	init_completion(&d->done);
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
	ret = se_display_on();
	if (ret)
		return dev_err_probe(dev, ret, "display domain\n");
	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(31));
	if (ret)
		return ret;
	vb2_dma_contig_set_max_seg_size(dev, DMA_BIT_MASK(31));
	d->ring = dmam_alloc_coherent(dev, PAGE_SIZE, &d->ring_dma, GFP_KERNEL);
	if (!d->ring)
		return -ENOMEM;
	se_reset(d);
	if (rd(d, SE_IDLE) != 1) {	/* 0xdeadbeef: the bus does not reach the block */
		ret = -ENODEV;
		dev_err(dev, "no answer: idle %#x\n", rd(d, SE_IDLE));
		goto err_reset;
	}
	irq = platform_get_irq(pdev, 0);
	ret = irq < 0 ? irq : devm_request_irq(dev, irq, se_irq, 0, "rtd1295-se", d);
	if (ret)
		goto err_reset;
	ret = -ENOMEM;
	d->wq = alloc_ordered_workqueue("rtd1295-se", WQ_MEM_RECLAIM);
	if (!d->wq)
		goto err_reset;
	ret = v4l2_device_register(dev, &d->v4l2);
	if (ret)
		goto err_wq;
	d->m2m = v4l2_m2m_init(&se_m2m_ops);
	if (IS_ERR(d->m2m)) {
		ret = PTR_ERR(d->m2m);
		goto err_v4l2;
	}
	strscpy(d->vdev.name, "rtd1295-scaler", sizeof(d->vdev.name));
	d->vdev.fops = &se_fops;
	d->vdev.ioctl_ops = &se_ioctls;
	d->vdev.release = video_device_release_empty;
	d->vdev.lock = &d->lock;
	d->vdev.vfl_dir = VFL_DIR_M2M;
	d->vdev.v4l2_dev = &d->v4l2;
	d->vdev.device_caps = V4L2_CAP_VIDEO_M2M | V4L2_CAP_STREAMING;
	video_set_drvdata(&d->vdev, d);
	ret = video_register_device(&d->vdev, VFL_TYPE_VIDEO, -1);
	if (ret)
		goto err_m2m;
	dev_info(dev, "2D scaler on %s\n", video_device_node_name(&d->vdev));
	return 0;

err_m2m:
	v4l2_m2m_release(d->m2m);
err_v4l2:
	v4l2_device_unregister(&d->v4l2);
err_wq:
	destroy_workqueue(d->wq);
err_reset:
	reset_control_assert(d->rst);
	return ret;
}

static void se_remove(struct platform_device *pdev)
{
	struct se_dev *d = platform_get_drvdata(pdev);

	video_unregister_device(&d->vdev);
	v4l2_m2m_release(d->m2m);
	v4l2_device_unregister(&d->v4l2);
	destroy_workqueue(d->wq);
	wr(d, SE_INTE, ~1);
	wr(d, SE_CTRL, SE_CTRL_STOP);
	reset_control_assert(d->rst);
}

static const struct of_device_id se_of_match[] = { { .compatible = "realtek,rtd1295-se" }, { } };
MODULE_DEVICE_TABLE(of, se_of_match);

static struct platform_driver se_driver = {
	.probe = se_probe,
	.remove = se_remove,
	.driver = { .name = "rtd1295-se", .of_match_table = se_of_match },
};
module_platform_driver(se_driver);
MODULE_DESCRIPTION("Realtek RTD1295 2D scaler");
MODULE_LICENSE("GPL");
