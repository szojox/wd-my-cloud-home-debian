// SPDX-License-Identifier: GPL-2.0
/*
 * Chips&Media WAVE410v2 HEVC decoder of the Realtek RTD1295 (VE2): V4L2 stateful memory-to-memory decoder.
 *
 * The register protocol was worked out from recordings of the vendor's library at work and from that library.
 * One command is run at a time; every OUTPUT buffer has to hold one access unit (or the parameter sets alone).
 * The core decodes into compressed frames of its own and writes the linear picture straight into the CAPTURE buffer.
 */
#include <linux/bitfield.h>
#include <linux/clk.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/firmware.h>
#include <linux/gfp.h>
#include <linux/idr.h>
#include <linux/ktime.h>
#include <linux/mm.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/reset.h>
#include <linux/vmalloc.h>
#include <linux/workqueue.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-device.h>
#include <media/v4l2-event.h>
#include <media/v4l2-ioctl.h>
#include <media/v4l2-mem2mem.h>
#include <media/videobuf2-dma-contig.h>
#include <media/videobuf2-vmalloc.h>

static int debug;
module_param(debug, int, 0644);
MODULE_PARM_DESC(debug, "1: print the result of every command");
static bool out8;
module_param(out8, bool, 0644);
MODULE_PARM_DESC(out8, "10-bit streams come out as 8-bit NV12 unless the program asks for P010");
MODULE_PARM_DESC(sram, "use the core's internal memory for line buffers");

/* clock and power domain registers of the SoC */
#define CRT_PLL_VE2_CTL2	0x1d4
#define CRT_SRAM_PWR		0x3d0
#define CRT_SRAM_ACK		0x3d4
#define CRT_ISO			0x400
#define CRT_ISO_VE2		BIT(4)
#define SB2_SYNC		0x9801a020

#define R_PC			0x000
#define R_FIO_CTRL		0x020
#define R_FIO_DATA		0x024
#define R_REASON_CLR		0x034
#define R_HOST_INT		0x038
#define R_INT_CLR		0x03c
#define R_INT_STS		0x044
#define R_INT_EN		0x048
#define R_REASON		0x04c
#define R_RESET_REQ		0x050
#define R_RESET_STS		0x054
#define R_REMAP_CTRL		0x060
#define R_REMAP_VADDR		0x064
#define R_REMAP_PADDR		0x068
#define R_CORE_START		0x06c
#define R_BUSY			0x070
#define R_CMD			0x100
#define R_CORE			0x104
#define R_INST			0x108
#define R_OPTION		0x10c
#define R_SUCCESS		0x110
#define R_FAIL			0x114
#define R_WORK_BASE		0x138
#define R_WORK_SIZE		0x13c
#define R_WORK_PARAM		0x140
#define R_TEMP_BASE		0x144
#define R_TEMP_SIZE		0x148
#define R_TEMP_PARAM		0x14c
/* INIT */
#define R_CODE_BASE		0x118
#define R_CODE_SIZE		0x11c
#define R_CODE_PARAM		0x120
#define R_HW_OPTION		0x124
#define R_TIMEOUT_CNT		0x134
/* DEC_PIC_HDR, DEC_PIC */
#define R_BS_START		0x120
#define R_BS_SIZE		0x124
#define R_BS_PARAM		0x128
#define R_BS_OPTION		0x12c
#define R_BS_RD			0x130
#define R_BS_WR			0x134
#define R_SEC_AXI_ADDR		0x150
#define R_SEC_AXI_SIZE		0x154
#define R_SEC_AXI_USE		0x158
#define R_USER_BASE		0x168
#define R_USER_SIZE		0x16c
#define R_USER_PARAM		0x170
#define R_USER_OPTION		0x174
#define R_DISP_FLAG		0x190
/* SET_FRAMEBUF */
#define R_FB_COMMON		0x120
#define R_FB_PICSIZE		0x124
#define R_FB_NUM		0x128
#define R_FB_SCALESIZE		0x12c
#define R_FB_ADDR(i)		(0x160 + (i) * 16)
#define R_FB_MVCOL(i)		(0x1e0 + (i) * 4)
/* results */
#define R_SEQ_CROP_TB		0x1b4
#define R_SEQ_CROP_LR		0x1b8
#define R_SEQ_SIZE		0x1bc
#define R_SEQ_MIN_FB		0x1c0
#define R_SEQ_FORMAT		0x1a0
#define R_SEQ_DELAY		0x188
#define R_SEQ_CHANGED		0x1c4
#define R_DEC_INDEX		0x1e0
#define R_DISP_INDEX		0x1e4
#define R_PIC_TYPE		0x1e8
#define R_POC			0x1ec
#define R_ERR			0x1f4
#define R_PRODUCT		0x1044
#define R_WRAP_CTRL		0x3e00
#define WRAP_CTI_EN		BIT(1)		/* off: the registers cannot be read */
#define R_WRAP_CTI		0x3e04
#define WRAP_CMD_DEPTH		GENMASK(29, 24)

#define CMD_INIT		0x0001
#define CMD_DEC_PIC_HDR		0x0002
#define CMD_FINI		0x0004
#define CMD_DEC_PIC		0x0008
#define CMD_SET_FB		0x0010
#define CMD_FLUSH		0x0020
#define CMD_CREATE		0x4000

#define W4_FW			"wave410-rtd1295.bin"
#define W4_CODE_SIZE		SZ_1M
#define W4_TEMP_SIZE		SZ_1M
#define W4_WORK_SIZE		(3 * SZ_1M)
#define W4_LOW_START		SZ_16M
#define W4_MAX_INST		4
#define W4_MAX_FB		31
#define W4_MAX_CAP		31
#define W4_MIN_DIM		64
#define W4_MAX_W		4096
#define W4_MAX_H		2304

struct w4_buf {
	void *cpu;
	dma_addr_t dma;
	size_t size;
	struct page *low;
};

struct w4_dev {
	const struct firmware *fw;
	struct device *dev;
	struct v4l2_device v4l2_dev;
	struct video_device vdev;
	struct v4l2_m2m_dev *m2m;
	struct workqueue_struct *wq;
	void __iomem *regs, *sb2;
	struct regmap *crt;
	struct clk *clk;
	struct reset_control *rst;
	struct mutex lock;	/* vb2 queues and ioctls */
	struct mutex hw;	/* one command sequence at a time */
	struct completion done;
	u32 reason;
	struct w4_buf code, temp;
	struct ida ida;
	unsigned int generation;	/* counts firmware starts: instances of an earlier one are gone */
	bool up;
};

enum w4_state { ST_IDLE, ST_HEADER, ST_WAIT_CAPTURE, ST_RUN, ST_ERROR };

struct w4_ctx {
	struct v4l2_fh fh;
	struct w4_dev *d;
	struct v4l2_ctrl_handler hdl;
	struct v4l2_ctrl *min_bufs;
	struct work_struct work;
	enum w4_state state;
	int inst;
	unsigned int generation;
	struct w4_buf mem, bs;
	u32 rd, wr;
	/* formats */
	u32 src_size, src_w, src_h;
	u32 cap_fourcc, width, height;
	struct v4l2_rect crop;
	enum v4l2_colorspace colorspace;
	enum v4l2_xfer_func xfer_func;
	enum v4l2_ycbcr_encoding ycbcr_enc;
	enum v4l2_quantization quantization;
	/* sequence */
	u32 min_fb, depth;
	/* frames */
	struct w4_buf fbc[W4_MAX_FB], aux;
	unsigned int num_fbc;
	struct vb2_v4l2_buffer *cap[W4_MAX_CAP + 1];	/* CAPTURE buffers queued by the user, by index */
	unsigned int num_cap;
	u64 ts[64];
	unsigned int num_ts;
	u32 seq[6];			/* what the core said about the (next) sequence */
	bool colors_known;		/* the user described the colours of the stream */
	bool changing;			/* a new sequence was found, the pictures of the old one still come out */
	u32 next_rd, next_wr;
	u64 last_ts;
	struct vb2_v4l2_buffer *held;	/* the OUTPUT buffer with the header, returned once CAPTURE runs */
	u32 waiting;			/* CAPTURE buffers that hold a picture whose turn has not come */
	unsigned int in_core;		/* pictures given to the core and not shown yet */
	bool leftover;			/* the ring still holds a picture that came with the header */
	bool fb_set, cap_on, out_on;
	bool draining, drained;
	u32 sequence_cap, sequence_out;
};

#define fh_to_w4(f) container_of(file_to_v4l2_fh(f), struct w4_ctx, fh)

static u32 rd(struct w4_dev *d, u32 r) { return readl(d->regs + r); }
static void wr(struct w4_dev *d, u32 r, u32 v) { writel(v, d->regs + r); }

/* the SoC's bus bridge may hold CPU writes back; they must be in memory before the core starts */
static void w4_sync(struct w4_dev *d)
{
	dsb(st);
	writel_relaxed(0x1234, d->sb2);
	dsb(st);
}

/* pages that are free or can be moved; the exact answer comes from alloc_contig_range, which is slow to say no */
static bool w4_can_take(struct page *p)
{
	if (PageReserved(p) || PageSlab(p))
		return false;
	p = compound_head(p);
	return !page_ref_count(p) || PageLRU(p);
}

/* ordinary memory first, so that the CMA area is left for the pictures; it can be too fragmented, see w4_alloc() */
static int w4_alloc_low(struct w4_dev *d, struct w4_buf *b, size_t size)
{
	unsigned long n = PAGE_ALIGN(size) >> PAGE_SHIFT, step = SZ_1M >> PAGE_SHIFT, pfn, i;
	struct page **pages;

	if (si_mem_available() < (long)(n + (SZ_128M >> PAGE_SHIFT)))
		return -ENOMEM;
	pages = kvmalloc_array(n, sizeof(*pages), GFP_KERNEL);
	if (!pages)
		return -ENOMEM;
	for (pfn = ALIGN_DOWN((SZ_1G >> PAGE_SHIFT) - n, step); pfn > W4_LOW_START >> PAGE_SHIFT; pfn -= step) {
		for (i = 0; i < n && pfn_valid(pfn + i) && w4_can_take(pfn_to_page(pfn + i)); i++)
			;
		if (i == n && !alloc_contig_range_noprof(pfn, pfn + n, ACR_FLAGS_NONE, GFP_KERNEL | __GFP_NOWARN))
			break;
	}
	if (pfn <= W4_LOW_START >> PAGE_SHIFT) {
		kvfree(pages);
		return -ENOMEM;
	}
	for (i = 0; i < n; i++)
		pages[i] = pfn_to_page(pfn + i);
	b->size = n << PAGE_SHIFT;
	b->low = pages[0];
	b->dma = dma_map_page(d->dev, pages[0], 0, b->size, DMA_BIDIRECTIONAL);	/* cleans the CPU caches */
	b->cpu = dma_mapping_error(d->dev, b->dma) ? NULL :
		 vmap(pages, n, VM_MAP, pgprot_writecombine(PAGE_KERNEL));
	kvfree(pages);
	if (!b->cpu) {
		free_contig_range(pfn, n);
		b->low = NULL;
		return -ENOMEM;
	}
	memset(b->cpu, 0, b->size);
	return 0;
}

static int w4_alloc(struct w4_dev *d, struct w4_buf *b, size_t size)
{
	if (size >= SZ_1M && !w4_alloc_low(d, b, size))
		return 0;
	b->size = PAGE_ALIGN(size);
	b->low = NULL;
	b->cpu = dma_alloc_coherent(d->dev, b->size, &b->dma, GFP_KERNEL);
	return b->cpu ? 0 : -ENOMEM;
}

static void w4_free(struct w4_dev *d, struct w4_buf *b)
{
	if (b->cpu && b->low) {
		vunmap(b->cpu);
		dma_unmap_page(d->dev, b->dma, b->size, DMA_BIDIRECTIONAL);
		free_contig_range(page_to_pfn(b->low), (b->size) >> PAGE_SHIFT);
		b->low = NULL;
	} else if (b->cpu) {
		dma_free_coherent(d->dev, b->size, b->cpu, b->dma);
	}
	b->cpu = NULL;
}

/* ---- hardware ---- */

static void w4_fio_write(struct w4_dev *d, u32 a, u32 v)
{
	wr(d, R_FIO_DATA, v);
	wr(d, R_FIO_CTRL, a | BIT(16));
}

static u32 w4_fio_read(struct w4_dev *d, u32 a)
{
	u32 v;

	wr(d, R_FIO_CTRL, a);
	readl_poll_timeout(d->regs + R_FIO_CTRL, v, v & BIT(31), 1, 1000);
	return rd(d, R_FIO_DATA);
}

static int w4_wait_idle(struct w4_dev *d)
{
	u32 v;

	return readl_poll_timeout(d->regs + R_BUSY, v, !v, 20, 1000000);
}

static void w4_issue(struct w4_dev *d, int inst, u32 cmd)
{
	wr(d, R_BUSY, 1);
	wr(d, R_SUCCESS, 0);
	wr(d, R_CORE, 0);
	wr(d, R_INST, inst);
	reinit_completion(&d->done);
	d->reason = 0;
	w4_sync(d);
	wr(d, R_CMD, cmd);
	wr(d, R_HOST_INT, 1);
}

/* short commands: no interrupt, the busy flag tells */
static int w4_exec(struct w4_dev *d, int inst, u32 cmd)
{
	w4_issue(d, inst, cmd);
	if (w4_wait_idle(d)) {
		dev_err(d->dev, "command %#x timed out\n", cmd);
		return -ETIMEDOUT;
	}
	if (rd(d, R_SUCCESS) != 1) {
		dev_err(d->dev, "command %#x refused, reason %#x\n", cmd, rd(d, R_FAIL));
		return -EIO;
	}
	return 0;
}

static int w4_hw_reset(struct w4_dev *d)
{
	u32 v;
	int i, ret;

	wr(d, R_BUSY, 0);
	w4_fio_write(d, 0x88f0, 0x100);		/* stop new bus requests, wait for the running ones */
	for (i = 0; i < 1000 && w4_fio_read(d, 0x88f4) != 0x738; i++)
		udelay(10);
	if (i == 1000)
		dev_warn(d->dev, "bus not idle before reset\n");
	wr(d, R_RESET_REQ, 0xfffffff);
	ret = readl_poll_timeout(d->regs + R_RESET_STS, v, !v, 10, 100000);
	wr(d, R_RESET_REQ, 0);
	w4_fio_write(d, 0x88f0, 0);
	return ret;
}

static void w4_bridge(struct w4_dev *d)
{
	wr(d, R_WRAP_CTRL, rd(d, R_WRAP_CTRL) | WRAP_CTI_EN);
	wr(d, R_WRAP_CTI, (rd(d, R_WRAP_CTI) & ~WRAP_CMD_DEPTH) | FIELD_PREP(WRAP_CMD_DEPTH, 0x1a));
}

static int w4_core_reset(struct w4_dev *d)
{
	u32 v;
	int ret;

	wr(d, R_PC, 0);
	wr(d, R_RESET_REQ, 0x7ffffff);
	ret = readl_poll_timeout(d->regs + R_RESET_STS, v, !v, 10, 100000);
	wr(d, R_RESET_REQ, 0);
	return ret;
}

static void w4_map_code(struct w4_dev *d)
{
	wr(d, R_REMAP_CTRL, 0x800f0900);
	wr(d, R_REMAP_VADDR, 0);
	wr(d, R_REMAP_PADDR, d->code.dma);
}

/* the file holds 128-bit big-endian words */
static void w4_load(struct w4_dev *d)
{
	u8 *c = d->code.cpu;
	size_t i;

	memset(c, 0, W4_CODE_SIZE);
	for (i = 0; i < d->fw->size; i++)
		c[i ^ 15] = d->fw->data[i];
}

/*
 * The memory side of the bus bridge keeps its own counters, which no reset of the core clears. A reset in the middle
 * of a write, or a needless write to the SRAM power register, leaves a stray beat there: from then on the data of
 * every write is 16 bytes late and the firmware dies with an exception; only a reboot helps. So check it before the
 * firmware starts, with a few stores done by the core's own processor (EISC AE32000).
 */
#define PRG_START	0xc40		/* where the firmware's reset vector leads */

static int prg_op(u8 *c, int o, u32 op)
{
	c[o ^ 15] = op;
	c[(o + 1) ^ 15] = op >> 8;
	return o + 2;
}

static int prg_ldi(u8 *c, int o, int reg, u32 v)
{
	o = prg_op(c, o, 0x4000 | (v >> 18 & 0x3fff));
	o = prg_op(c, o, 0x4000 | (v >> 4 & 0x3fff));
	return prg_op(c, o, 0xa000 | reg << 8 | (v & 15));
}

static int w4_check_bus(struct w4_dev *d)
{
	u8 *c = d->code.cpu;
	int i, ret, o = PRG_START;

	for (i = 0; i < 16; i++) {
		o = prg_ldi(c, o, 8, 0xa50000 | i);
		o = prg_ldi(c, o, 9, 0x20000 + i * 64);
		o = prg_op(c, o, 0x1809);		/* st r8, [r9] */
	}
	prg_op(c, o, 0xdeff);				/* jump to itself */
	ret = w4_core_reset(d);
	if (ret)
		return ret;
	w4_map_code(d);
	w4_sync(d);
	wr(d, R_CORE_START, 1);
	usleep_range(1000, 2000);
	for (i = 0; i < 16; i++)
		if (swab32(READ_ONCE(*(u32 *)(c + 0x20000 + i * 64 + 12))) != (0xa50000 | i)) {
			dev_err(d->dev, "the bus bridge is out of step, the decoder needs a reboot\n");
			return -EIO;
		}
	return 0;
}

static int w4_boot(struct w4_dev *d)
{
	int i, ret;
	u32 v;

	w4_bridge(d);
	v = rd(d, R_PRODUCT);
	if (v != 0x4102) {
		dev_err(d->dev, "product code %#x, expected 0x4102\n", v);
		return -ENODEV;
	}
	ret = w4_hw_reset(d);
	if (ret)
		return ret;
	w4_load(d);		/* the check needs its vectors */
	ret = w4_check_bus(d) ?: w4_hw_reset(d);
	if (ret)
		return ret;
	w4_load(d);
	ret = w4_core_reset(d);
	if (ret)
		return ret;
	for (i = 0x100; i < 0x200; i += 4)
		wr(d, i, 0);
	w4_map_code(d);
	wr(d, R_CODE_BASE, d->code.dma);
	wr(d, R_CODE_SIZE, W4_CODE_SIZE);
	wr(d, R_CODE_PARAM, 0xf);
	wr(d, R_TIMEOUT_CNT, 0x1ffff);
	wr(d, R_HW_OPTION, 0);
	wr(d, R_INT_EN, 0x860a);
	wr(d, R_BUSY, 1);
	wr(d, R_SUCCESS, 0);
	wr(d, R_CORE, 0);
	wr(d, R_INST, 0);
	w4_sync(d);
	wr(d, R_CMD, CMD_INIT);
	wr(d, R_HOST_INT, 1);
	wr(d, R_CORE_START, 1);
	if (w4_wait_idle(d)) {
		dev_err(d->dev, "firmware did not start (pc %#x)\n", rd(d, 4));
		return -ETIMEDOUT;
	}
	if (rd(d, R_SUCCESS) != 1) {
		dev_err(d->dev, "firmware start failed, reason %#x\n", rd(d, R_FAIL));
		return -EIO;
	}
	d->generation++;
	return 0;
}

static irqreturn_t w4_irq(int irq, void *p)
{
	struct w4_dev *d = p;
	u32 r;

	if (!rd(d, R_INT_STS))
		return IRQ_NONE;
	r = rd(d, R_REASON);
	wr(d, R_REASON_CLR, r);
	wr(d, R_INT_CLR, 1);
	d->reason |= r;
	complete(&d->done);
	return IRQ_HANDLED;
}

/* long commands end with an interrupt whose reason is the command's bit */
static int w4_run(struct w4_dev *d, int inst, u32 cmd)
{
	unsigned long end = jiffies + msecs_to_jiffies(2000);

	w4_issue(d, inst, cmd);
	while (!(d->reason & cmd)) {
		if (time_after(jiffies, end) ||
		    !wait_for_completion_timeout(&d->done, end - jiffies)) {
			dev_err(d->dev, "command %#x timed out (reason %#x, busy %u, pc %#x), restarting the core\n",
				cmd, d->reason, rd(d, R_BUSY), rd(d, 4));
			w4_boot(d);
			return -ETIMEDOUT;
		}
	}
	w4_wait_idle(d);
	return rd(d, R_SUCCESS) == 1 ? 0 : -EIO;
}

/* ---- one stream ---- */

static bool w4_alive(struct w4_ctx *c)
{
	return c->inst >= 0 && c->generation == c->d->generation;
}

static void w4_set_work(struct w4_ctx *c)
{
	wr(c->d, R_WORK_BASE, c->mem.dma);
	wr(c->d, R_WORK_SIZE, W4_WORK_SIZE);
	wr(c->d, R_WORK_PARAM, 0);
	wr(c->d, R_TEMP_BASE, c->d->temp.dma);
	wr(c->d, R_TEMP_SIZE, W4_TEMP_SIZE);
	wr(c->d, R_TEMP_PARAM, 0);
}

static void w4_set_stream(struct w4_ctx *c, u32 cmd, bool eos)
{
	struct w4_dev *d = c->d;
	u32 w = ALIGN(c->width, 64);
	bool s = cmd == CMD_DEC_PIC;

	wr(d, R_BS_START, c->bs.dma);
	wr(d, R_BS_SIZE, c->bs.size);
	wr(d, R_BS_PARAM, 0xf);
	wr(d, R_BS_OPTION, eos ? 3 : 1);	/* the data up to the write pointer is a complete picture */
	wr(d, R_BS_RD, c->rd);
	wr(d, R_BS_WR, c->wr);
	wr(d, R_SEC_AXI_ADDR, 0);
	/* bit stream, intra prediction, loop filter and MV line buffers; the sizes the vendor uses for 1080p and 4K */
	wr(d, R_SEC_AXI_SIZE, s ? 0x4000 + 7 * w + (w <= 1920 ? 8 * w : 21 * w / 2) : 0);
	wr(d, R_SEC_AXI_USE, s ? 0x8221 : 0);
	w4_set_work(c);
	wr(d, R_USER_BASE, 0);
	wr(d, R_USER_SIZE, 0);
	wr(d, R_USER_PARAM, 0xf);
	wr(d, R_USER_OPTION, 0);
}

static u32 w4_used(struct w4_ctx *c)
{
	return c->wr >= c->rd ? c->wr - c->rd : c->wr + c->bs.size - c->rd;
}

static int w4_feed(struct w4_ctx *c, const void *p, u32 n)
{
	u32 o = c->wr - c->bs.dma, a = min_t(u32, n, c->bs.size - o);

	if (n + 16 > c->bs.size - w4_used(c))
		return -ENOSPC;
	memcpy(c->bs.cpu + o, p, a);
	memcpy(c->bs.cpu, p + a, n - a);
	c->wr = c->bs.dma + (o + n) % c->bs.size;
	return 0;
}

static int w4_open_inst(struct w4_ctx *c)
{
	struct w4_dev *d = c->d;
	int ret;

	if (w4_alive(c))
		return 0;
	memset(c->mem.cpu, 0, c->mem.size);
	if (c->inst < 0) {
		ret = ida_alloc_max(&d->ida, W4_MAX_INST - 1, GFP_KERNEL);
		if (ret < 0)
			return -EBUSY;
		c->inst = ret;
	}
	wr(d, R_WORK_BASE, c->mem.dma);
	wr(d, R_WORK_SIZE, W4_WORK_SIZE);
	wr(d, R_WORK_PARAM, 0);
	ret = w4_exec(d, c->inst, CMD_CREATE);
	if (ret) {
		ida_free(&d->ida, c->inst);
		c->inst = -1;
		return ret;
	}
	c->generation = d->generation;
	c->rd = c->wr = c->bs.dma;
	c->leftover = false;
	c->fb_set = false;
	c->num_ts = 0;
	c->in_core = 0, c->waiting = 0;
	return 0;
}

static void w4_close_inst(struct w4_ctx *c)
{
	if (w4_alive(c)) {
		wr(c->d, R_WORK_BASE, c->mem.dma);
		wr(c->d, R_WORK_SIZE, W4_WORK_SIZE);
		wr(c->d, R_WORK_PARAM, 0);
		w4_exec(c->d, c->inst, CMD_FINI);
	}
	if (c->inst >= 0)
		ida_free(&c->d->ida, c->inst);
	c->inst = -1;
}

/* forget everything that is in the core: pictures, references and the rest of the stream buffer */
static void w4_flush(struct w4_ctx *c)
{
	if (w4_alive(c) && c->state != ST_HEADER && c->fb_set) {
		wr(c->d, R_OPTION, 0);
		w4_set_work(c);
		w4_exec(c->d, c->inst, CMD_FLUSH);
	}
	c->rd = c->wr = c->bs.dma;
	c->changing = false;
	c->leftover = false;
	c->num_ts = 0;
	c->in_core = 0, c->waiting = 0;
}

static u32 w4_stride(struct w4_ctx *c)
{
	return ALIGN(c->cap_fourcc == V4L2_PIX_FMT_P010 ? c->width * 2 : c->width, 32);
}

static u32 w4_sizeimage(struct w4_ctx *c)
{
	return w4_stride(c) * c->height * 3 / 2;
}

static void w4_note_sequence(struct w4_ctx *c)
{
	static const u16 regs[] = { R_SEQ_SIZE, R_SEQ_CROP_LR, R_SEQ_CROP_TB, R_SEQ_FORMAT, R_SEQ_MIN_FB, R_SEQ_DELAY };
	int i;

	for (i = 0; i < ARRAY_SIZE(regs); i++)
		c->seq[i] = rd(c->d, regs[i]);
}

static void w4_read_sequence(struct w4_ctx *c)
{
	struct w4_dev *d = c->d;
	u32 size = c->seq[0], lr = c->seq[1], tb = c->seq[2], f = c->seq[3];

	c->width = size >> 16;
	c->height = size & 0xffff;
	c->crop.left = lr >> 16;
	c->crop.top = tb >> 16;
	c->crop.width = c->width - (lr >> 16) - (lr & 0xffff);
	c->crop.height = c->height - (tb >> 16) - (tb & 0xffff);
	c->min_fb = c->seq[4];
	c->depth = max(f & 0xf, (f >> 4) & 0xf);
	if (debug)
		dev_info(d->dev, "sequence %ux%u, crop %ux%u, %u bit, chroma %u, min frames %u, delay %u\n", c->width,
			 c->height, c->crop.width, c->crop.height, c->depth, (f >> 8) & 0xf, c->min_fb,
			 c->seq[5]);
}

static void w4_free_frames(struct w4_ctx *c)
{
	int i;

	for (i = 0; i < W4_MAX_FB; i++)
		w4_free(c->d, &c->fbc[i]);
	w4_free(c->d, &c->aux);
	c->num_fbc = 0;
}

static int w4_set_fb(struct w4_ctx *c, bool linear, unsigned int n, u32 stride, u32 luma, u32 mv, u32 ty, u32 tc)
{
	struct w4_dev *d = c->d;
	unsigned int i, j;
	int ret;

	wr(d, R_FB_PICSIZE, c->width << 16 | c->height);
	wr(d, R_FB_SCALESIZE, c->width << 16 | c->height);
	/* linear: interleaved chroma, 16-bit samples with the value in the top bits for P010 */
	wr(d, R_FB_COMMON, BIT(29) | BIT(23) | stride |
	   (linear ? BIT(28) | BIT(16) | (c->cap_fourcc == V4L2_PIX_FMT_P010 ? BIT(20) : 0) : 0));
	for (i = 0; i < n; i += 8) {
		wr(d, R_OPTION, 60 << 20 | (i ? 0 : 8) | (i + 8 >= n ? 0x10 : 0));
		wr(d, R_FB_NUM, i << 8 | (min(i + 8, n) - 1));
		for (j = i; j < min(i + 8, n); j++) {
			dma_addr_t a = linear ? vb2_dma_contig_plane_dma_addr(
							vb2_get_buffer(v4l2_m2m_get_dst_vq(c->fh.m2m_ctx), j), 0)
					      : c->fbc[j].dma;

			wr(d, R_FB_ADDR(j - i), a);
			wr(d, R_FB_ADDR(j - i) + 4, a + luma);
			wr(d, R_FB_ADDR(j - i) + 8, linear ? 0 : c->aux.dma + ALIGN(n * mv, 4096) + j * ty);
			wr(d, R_FB_ADDR(j - i) + 12, linear ? 0 : c->aux.dma + ALIGN(n * mv, 4096) + ALIGN(n * ty, 4096) + j * tc);
			wr(d, R_FB_MVCOL(j - i), linear ? 0 : c->aux.dma + j * mv);
		}
		w4_set_work(c);
		ret = w4_exec(d, c->inst, CMD_SET_FB);
		if (ret)
			return ret;
	}
	return 0;
}

static int w4_setup_frames(struct w4_ctx *c)
{
	struct w4_dev *d = c->d;
	u32 w = c->width, h = c->height, h16 = DIV_ROUND_UP(h, 16);
	u32 stride = c->depth > 8 ? ALIGN(ALIGN(w, 16) * 5, 32) / 4 : w;
	u32 mv = ALIGN(DIV_ROUND_UP(w, 64) * DIV_ROUND_UP(h, 64) * 256 + 64, 16);
	u32 ty = DIV_ROUND_UP(w, 256) * h16 * 128, tc = DIV_ROUND_UP(w / 2, 256) * h16 * 128;
	unsigned int i, n = min_t(u32, c->min_fb + 1, W4_MAX_FB);
	int ret;

	stride = ALIGN(stride, 32);
	w4_free_frames(c);
	ret = w4_alloc(d, &c->aux, n * (mv + ty + tc) + 3 * 4096);
	for (i = 0; !ret && i < n; i++)
		ret = w4_alloc(d, &c->fbc[i], stride * h * 3 / 2);
	if (ret) {
		dev_err(d->dev, "no memory for %u reference frames of %u KiB\n", n, stride * h * 3 / 2 / 1024);
		w4_free_frames(c);
		return ret;
	}
	c->num_fbc = n;
	ret = w4_set_fb(c, true, c->num_cap, w4_stride(c), w4_stride(c) * h, 0, 0, 0);
	if (!ret)
		ret = w4_set_fb(c, false, n, stride, stride * h, mv, ty, tc);
	c->fb_set = !ret;
	return ret;
}

/* pictures come out in display order: the oldest time stamp belongs to the first one */
static u64 w4_pop_ts(struct w4_ctx *c)
{
	unsigned int i, m = 0;
	u64 t;

	if (!c->num_ts)
		return 0;
	for (i = 1; i < c->num_ts; i++)
		if (c->ts[i] < c->ts[m])
			m = i;
	t = c->ts[m];
	c->ts[m] = c->ts[--c->num_ts];
	return t;
}

static void w4_push_ts(struct w4_ctx *c, u64 t)
{
	if (c->num_ts == ARRAY_SIZE(c->ts))
		w4_pop_ts(c);
	c->ts[c->num_ts++] = t;
}

static void w4_cap_done(struct w4_ctx *c, unsigned int i, u64 ts, u32 used, enum vb2_buffer_state st, u32 flags)
{
	struct vb2_v4l2_buffer *b = c->cap[i];

	c->cap[i] = NULL;
	c->waiting &= ~BIT(i);
	v4l2_m2m_dst_buf_remove_by_buf(c->fh.m2m_ctx, b);
	b->vb2_buf.timestamp = ts;
	b->field = V4L2_FIELD_NONE;
	b->sequence = c->sequence_cap++;
	b->flags = (b->flags & ~(V4L2_BUF_FLAG_LAST | V4L2_BUF_FLAG_TIMESTAMP_MASK)) | flags |
		   V4L2_BUF_FLAG_TIMESTAMP_COPY;
	vb2_set_plane_payload(&b->vb2_buf, 0, used);
	v4l2_m2m_buf_done(b, st);
}

/* an empty buffer marked LAST ends the current sequence (end of stream or change of size) */
static void w4_send_last(struct w4_ctx *c)
{
	unsigned int i;

	for (i = 0; i < c->num_cap; i++)
		if (c->cap[i]) {
			w4_cap_done(c, i, 0, 0, VB2_BUF_STATE_DONE, V4L2_BUF_FLAG_LAST);
			break;
		}
	if (i == c->num_cap)
		v4l2_m2m_get_dst_vq(c->fh.m2m_ctx)->last_buffer_dequeued = true;
}

static void w4_event_resolution(struct w4_ctx *c)
{
	static const struct v4l2_event ev = {
		.type = V4L2_EVENT_SOURCE_CHANGE,
		.u.src_change.changes = V4L2_EVENT_SRC_CH_RESOLUTION,
	};

	v4l2_event_queue_fh(&c->fh, &ev);
}

static void w4_sequence_known(struct w4_ctx *c)
{
	u32 ow = c->width, oh = c->height, of = c->cap_fourcc;

	w4_note_sequence(c);
	w4_read_sequence(c);
	if (c->depth > 8 && c->cap_fourcc != V4L2_PIX_FMT_P010 && !c->cap_on && !out8)
		c->cap_fourcc = V4L2_PIX_FMT_P010;
	else if (c->depth == 8)
		c->cap_fourcc = V4L2_PIX_FMT_NV12;
	__v4l2_ctrl_s_ctrl(c->min_bufs, min_t(u32, c->min_fb, W4_MAX_CAP - 2));
	if (c->cap_on && ow == c->width && oh == c->height && of == c->cap_fourcc && c->num_cap >= 4) {
		c->state = ST_RUN;	/* the user guessed right, nothing to change */
		return;
	}
	c->state = ST_WAIT_CAPTURE;
	w4_event_resolution(c);
}

static void w4_release_held(struct w4_ctx *c, enum vb2_buffer_state st)
{
	if (c->held)
		v4l2_m2m_buf_done(c->held, st);
	c->held = NULL;
}

static void w4_fail(struct w4_ctx *c, const char *why)
{
	dev_err(c->d->dev, "stream stopped: %s\n", why);
	c->state = ST_ERROR;
	vb2_queue_error(v4l2_m2m_get_src_vq(c->fh.m2m_ctx));
	vb2_queue_error(v4l2_m2m_get_dst_vq(c->fh.m2m_ctx));
}

static void w4_eos(struct w4_ctx *c)
{
	static const struct v4l2_event ev = { .type = V4L2_EVENT_EOS };

	c->draining = false;
	c->drained = true;
	w4_send_last(c);
	v4l2_event_queue_fh(&c->fh, &ev);
}

/* the old sequence is out: let the user set up CAPTURE for the new one, whose first picture is in the ring buffer */
static void w4_change_sequence(struct w4_ctx *c)
{
	u32 rd = c->next_rd, wr = c->next_wr;

	w4_flush(c);
	c->rd = rd;
	c->wr = wr;
	w4_push_ts(c, c->last_ts);
	c->in_core = 1;
	c->leftover = true;
	w4_read_sequence(c);
	c->cap_fourcc = c->depth > 8 && !out8 ? V4L2_PIX_FMT_P010 : V4L2_PIX_FMT_NV12;
	__v4l2_ctrl_s_ctrl(c->min_bufs, min_t(u32, c->min_fb, W4_MAX_CAP - 2));
	c->fb_set = false;
	c->state = ST_WAIT_CAPTURE;
	w4_event_resolution(c);
	w4_send_last(c);
}

static void w4_decode(struct w4_ctx *c, bool eos)
{
	struct w4_dev *d = c->d;
	u32 busy = GENMASK(c->num_cap - 1, 0), taken, i;
	int ret, disp;

	for (i = 0; i < c->num_cap; i++)
		if (c->cap[i])
			busy &= ~BIT(i);
	taken = busy;			/* by the user: whatever comes back meanwhile is free */
	busy |= c->waiting;
	w4_set_stream(c, CMD_DEC_PIC, eos);
	wr(d, R_DISP_FLAG, busy);
	wr(d, 0x15c, 0);
	wr(d, 0x160, 0);
	wr(d, 0x164, 0xc);
	wr(d, 0x178, 0);
	wr(d, 0x17c, 1);
	wr(d, 0x18c, 7);
	wr(d, 0x194, 0xf0020);
	wr(d, 0x188, 0);
	wr(d, R_OPTION, 0);
	ret = w4_run(d, c->inst, CMD_DEC_PIC);
	if (ret == -ETIMEDOUT) {
		w4_fail(c, "a picture timed out");
		return;
	}
	disp = (s16)(rd(d, R_DISP_INDEX) >> 16);
	if (debug)
		dev_info(d->dev, "pic%s: ok %d fail %x err %x dec %08x disp %08x type %08x poc %d chg %x size %08x rd %x->%x wr %x flags %x->%x in %u\n",
			 eos ? " eos" : "", !ret, rd(d, R_FAIL), rd(d, R_ERR), rd(d, R_DEC_INDEX), rd(d, R_DISP_INDEX),
			 rd(d, R_PIC_TYPE), (int)rd(d, R_POC), rd(d, R_SEQ_CHANGED), rd(d, R_SEQ_SIZE),
			 c->rd - (u32)c->bs.dma, rd(d, R_BS_RD) - (u32)c->bs.dma, c->wr - (u32)c->bs.dma, busy,
			 rd(d, R_DISP_FLAG), c->in_core);
	c->waiting = rd(d, R_DISP_FLAG) & ~taken;
	c->rd = rd(d, R_BS_RD);
	if (c->rd < c->bs.dma || c->rd >= c->bs.dma + c->bs.size)
		c->rd = c->wr;
	if (disp >= 0 && disp < c->num_cap && c->cap[disp]) {
		if (c->in_core)
			c->in_core--;
		w4_cap_done(c, disp, w4_pop_ts(c), w4_sizeimage(c), VB2_BUF_STATE_DONE, 0);
	} else if (disp >= 0) {
		dev_warn(d->dev, "picture in buffer %d, which is not queued\n", disp);
	}
	if (rd(d, R_SEQ_CHANGED) && !ret && !c->changing) {
		w4_note_sequence(c);
		c->changing = true;
		c->next_rd = c->rd;
		c->next_wr = c->wr;
		c->wr = c->rd;		/* no input until the old pictures are out */
		return;
	}
	if (eos && disp == -1) {
		if (c->changing)
			w4_change_sequence(c);
		else
			w4_eos(c);
	}
}

static void w4_work(struct work_struct *work)
{
	struct w4_ctx *c = container_of(work, struct w4_ctx, work);
	struct w4_dev *d = c->d;
	struct vb2_v4l2_buffer *src;
	bool eos = false;
	int ret = 0;

	mutex_lock(&d->hw);
	if (c->generation != d->generation) {	/* the core was restarted because of another stream */
		w4_fail(c, "the core was restarted");
		goto out;
	}
	if (c->changing) {
		w4_decode(c, true);
		goto out;
	}
	src = v4l2_m2m_next_src_buf(c->fh.m2m_ctx);
	if (c->leftover && c->state == ST_RUN) {
		c->leftover = false;
	} else if (src) {
		u32 n = vb2_get_plane_payload(&src->vb2_buf, 0);

		if (c->state == ST_HEADER)
			c->rd = c->wr = c->bs.dma;
		ret = n ? w4_feed(c, vb2_plane_vaddr(&src->vb2_buf, 0), n) : 0;
		if (!ret && n) {
			c->last_ts = src->vb2_buf.timestamp;
			w4_push_ts(c, c->last_ts);
			c->in_core++;
		}
		src->sequence = c->sequence_out++;
		v4l2_m2m_src_buf_remove(c->fh.m2m_ctx);
		if (c->state == ST_HEADER && !ret && n)
			c->held = src;	/* with both queues empty and no event yet, poll() would report an error */
		else
			v4l2_m2m_buf_done(src, ret ? VB2_BUF_STATE_ERROR : VB2_BUF_STATE_DONE);
		if (ret || !n)
			goto out;
	} else {
		eos = true;
	}
	if (c->state == ST_HEADER) {
		if (eos) {	/* a stream without any picture */
			w4_eos(c);
			goto out;
		}
		w4_set_stream(c, CMD_DEC_PIC_HDR, false);
		wr(d, R_DISP_FLAG, 0);
		wr(d, 0x188, 0);
		wr(d, R_OPTION, 1);
		ret = w4_run(d, c->inst, CMD_DEC_PIC_HDR);
		if (ret == -ETIMEDOUT) {
			w4_fail(c, "the header timed out");
		} else if (ret) {	/* no sequence header yet: wait for the next buffer */
			if (debug)
				dev_info(d->dev, "no header, fail %x err %x\n", rd(d, R_FAIL), rd(d, R_ERR));
			c->num_ts = 0;
			c->in_core = 0, c->waiting = 0;
		} else {
			c->rd = rd(d, R_BS_RD);
			c->leftover = true;
			w4_sequence_known(c);
		}
		if (c->state != ST_WAIT_CAPTURE)
			w4_release_held(c, VB2_BUF_STATE_DONE);
		goto out;
	}
	if (!c->fb_set) {
		ret = w4_setup_frames(c);
		if (ret) {
			w4_fail(c, "no memory for the frames");
			goto out;
		}
	}
	w4_decode(c, eos);
out:
	mutex_unlock(&d->hw);
	v4l2_m2m_job_finish(d->m2m, c->fh.m2m_ctx);
}

static void w4_device_run(void *p)
{
	struct w4_ctx *c = p;

	queue_work(c->d->wq, &c->work);
}

static int w4_job_ready(void *p)
{
	struct w4_ctx *c = p;
	unsigned int src = v4l2_m2m_num_src_bufs_ready(c->fh.m2m_ctx), dst = v4l2_m2m_num_dst_bufs_ready(c->fh.m2m_ctx);

	if (!c->out_on || c->drained)
		return 0;
	if (c->state == ST_HEADER)
		return src > 0 || c->draining;
	if (c->state != ST_RUN || !c->cap_on)
		return 0;
	if (c->changing)
		return dst > 0;
	if (!src && !c->leftover)
		return c->draining && dst > 0;
	/* the core needs a free buffer besides those that hold pictures waiting for their turn */
	return dst > hweight32(READ_ONCE(c->waiting));
}

static const struct v4l2_m2m_ops w4_m2m_ops = {
	.device_run = w4_device_run,
	.job_ready = w4_job_ready,
};

/* ---- vb2 ---- */

static int w4_queue_setup(struct vb2_queue *q, unsigned int *nbuf, unsigned int *nplanes, unsigned int sizes[],
			  struct device *alloc_devs[])
{
	struct w4_ctx *c = vb2_get_drv_priv(q);
	u32 size = V4L2_TYPE_IS_OUTPUT(q->type) ? c->src_size : w4_sizeimage(c);

	if (*nplanes)
		return sizes[0] < size ? -EINVAL : 0;
	*nplanes = 1;
	sizes[0] = size;
	if (!V4L2_TYPE_IS_OUTPUT(q->type))
		*nbuf = clamp_t(unsigned int, *nbuf, max_t(u32, c->min_fb, 4), W4_MAX_CAP);
	return 0;
}

static int w4_buf_prepare(struct vb2_buffer *vb)
{
	struct w4_ctx *c = vb2_get_drv_priv(vb->vb2_queue);

	to_vb2_v4l2_buffer(vb)->field = V4L2_FIELD_NONE;
	if (!V4L2_TYPE_IS_OUTPUT(vb->type)) {
		if (vb2_plane_size(vb, 0) < w4_sizeimage(c))
			return -EINVAL;
		vb2_set_plane_payload(vb, 0, w4_sizeimage(c));
	}
	return 0;
}

static void w4_buf_queue(struct vb2_buffer *vb)
{
	struct w4_ctx *c = vb2_get_drv_priv(vb->vb2_queue);
	struct vb2_v4l2_buffer *b = to_vb2_v4l2_buffer(vb);

	v4l2_m2m_buf_queue(c->fh.m2m_ctx, b);
	if (!V4L2_TYPE_IS_OUTPUT(vb->type) && vb->index <= W4_MAX_CAP)
		c->cap[vb->index] = b;
}

static int w4_start(struct vb2_queue *q, unsigned int count)
{
	struct w4_ctx *c = vb2_get_drv_priv(q);
	struct w4_dev *d = c->d;
	int ret = 0;

	mutex_lock(&d->hw);
	if (V4L2_TYPE_IS_OUTPUT(q->type)) {
		if (!c->bs.cpu)
			ret = w4_alloc(d, &c->bs, max_t(u32, 2 * c->src_size, SZ_1M));
		if (!ret && !w4_alive(c)) {
			ret = w4_open_inst(c);
			if (!ret)
				c->state = ST_HEADER;
		}
		if (!ret) {
			c->out_on = true;
			c->drained = false;
			c->draining = false;
			c->sequence_out = 0;
		}
	} else {
		unsigned int n = vb2_get_num_buffers(q);

		if (c->num_cap != n)
			c->fb_set = false;
		c->num_cap = min_t(unsigned int, n, W4_MAX_CAP);
		c->cap_on = true;
		c->drained = false;
		c->sequence_cap = 0;
		if (c->state == ST_WAIT_CAPTURE) {
			c->state = ST_RUN;
			c->fb_set = false;
		}
		w4_release_held(c, VB2_BUF_STATE_DONE);
	}
	mutex_unlock(&d->hw);
	if (ret) {
		struct vb2_v4l2_buffer *b;

		while ((b = v4l2_m2m_src_buf_remove(c->fh.m2m_ctx)))
			v4l2_m2m_buf_done(b, VB2_BUF_STATE_QUEUED);
	}
	return ret;
}

static void w4_stop(struct vb2_queue *q)
{
	struct w4_ctx *c = vb2_get_drv_priv(q);
	struct vb2_v4l2_buffer *b;

	mutex_lock(&c->d->hw);
	/* CAPTURE is restarted for a new sequence whose first picture already waits in the ring buffer: keep it */
	if (V4L2_TYPE_IS_OUTPUT(q->type) || c->state != ST_WAIT_CAPTURE)
		w4_flush(c);
	if (V4L2_TYPE_IS_OUTPUT(q->type)) {
		c->out_on = false;
		c->draining = false;
		w4_release_held(c, VB2_BUF_STATE_ERROR);
		while ((b = v4l2_m2m_src_buf_remove(c->fh.m2m_ctx)))
			v4l2_m2m_buf_done(b, VB2_BUF_STATE_ERROR);
	} else {
		c->cap_on = false;
		memset(c->cap, 0, sizeof(c->cap));
		while ((b = v4l2_m2m_dst_buf_remove(c->fh.m2m_ctx)))
			v4l2_m2m_buf_done(b, VB2_BUF_STATE_ERROR);
	}
	mutex_unlock(&c->d->hw);
}

static const struct vb2_ops w4_vb2_ops = {
	.queue_setup = w4_queue_setup,
	.buf_prepare = w4_buf_prepare,
	.buf_queue = w4_buf_queue,
	.start_streaming = w4_start,
	.stop_streaming = w4_stop,
};

static int w4_queue_init(void *priv, struct vb2_queue *src, struct vb2_queue *dst)
{
	struct w4_ctx *c = priv;
	int ret;

	src->type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
	src->io_modes = VB2_MMAP | VB2_USERPTR | VB2_DMABUF;
	src->mem_ops = &vb2_vmalloc_memops;	/* copied into the core's ring buffer */
	dst->type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
	dst->io_modes = VB2_MMAP | VB2_DMABUF;
	dst->mem_ops = &vb2_dma_contig_memops;
	src->drv_priv = dst->drv_priv = c;
	src->buf_struct_size = dst->buf_struct_size = sizeof(struct v4l2_m2m_buffer);
	src->ops = dst->ops = &w4_vb2_ops;
	src->timestamp_flags = dst->timestamp_flags = V4L2_BUF_FLAG_TIMESTAMP_COPY;
	src->lock = dst->lock = &c->d->lock;
	src->dev = dst->dev = c->d->dev;
	ret = vb2_queue_init(src);
	return ret ?: vb2_queue_init(dst);
}

/* ---- ioctls ---- */

static int w4_querycap(struct file *f, void *p, struct v4l2_capability *cap)
{
	strscpy(cap->driver, "wave410", sizeof(cap->driver));
	strscpy(cap->card, "WAVE410 HEVC decoder", sizeof(cap->card));
	return 0;
}

static int w4_enum_out(struct file *f, void *p, struct v4l2_fmtdesc *d)
{
	if (d->index)
		return -EINVAL;
	d->pixelformat = V4L2_PIX_FMT_HEVC;
	d->flags = V4L2_FMT_FLAG_COMPRESSED | V4L2_FMT_FLAG_DYN_RESOLUTION;
	return 0;
}

static int w4_enum_cap(struct file *f, void *p, struct v4l2_fmtdesc *d)
{
	struct w4_ctx *c = fh_to_w4(f);
	bool ten = c->depth != 8;	/* before the header is read both are possible */

	if (d->index > ten)
		return -EINVAL;
	d->pixelformat = (c->depth > 8 ? !d->index : d->index) ? V4L2_PIX_FMT_P010 : V4L2_PIX_FMT_NV12;
	return 0;
}

static void w4_colors(struct w4_ctx *c, struct v4l2_pix_format *p)
{
	p->field = V4L2_FIELD_NONE;
	p->colorspace = c->colorspace;
	p->xfer_func = c->xfer_func;
	p->ycbcr_enc = c->ycbcr_enc;
	p->quantization = c->quantization;
}

static int w4_g_out(struct file *f, void *p, struct v4l2_format *fmt)
{
	struct w4_ctx *c = fh_to_w4(f);

	fmt->fmt.pix.pixelformat = V4L2_PIX_FMT_HEVC;
	fmt->fmt.pix.width = c->src_w;
	fmt->fmt.pix.height = c->src_h;
	fmt->fmt.pix.bytesperline = 0;
	fmt->fmt.pix.sizeimage = c->src_size;
	w4_colors(c, &fmt->fmt.pix);
	return 0;
}

static int w4_try_out(struct file *f, void *p, struct v4l2_format *fmt)
{
	struct v4l2_pix_format *x = &fmt->fmt.pix;

	x->pixelformat = V4L2_PIX_FMT_HEVC;
	x->width = clamp_t(u32, x->width, W4_MIN_DIM, W4_MAX_W);
	x->height = clamp_t(u32, x->height, W4_MIN_DIM, W4_MAX_H);
	x->bytesperline = 0;
	x->sizeimage = clamp_t(u32, x->sizeimage, clamp_t(u32, x->width * x->height * 3 / 4, SZ_512K, SZ_4M), SZ_4M);
	x->field = V4L2_FIELD_NONE;
	return 0;
}

static int w4_s_out(struct file *f, void *p, struct v4l2_format *fmt)
{
	struct w4_ctx *c = fh_to_w4(f);
	struct v4l2_pix_format *x = &fmt->fmt.pix;

	if (vb2_is_busy(v4l2_m2m_get_src_vq(c->fh.m2m_ctx)))
		return -EBUSY;
	w4_try_out(f, p, fmt);
	c->src_w = x->width;
	c->src_h = x->height;
	if (c->src_size != x->sizeimage) {
		c->src_size = x->sizeimage;
		if (c->bs.cpu && !w4_alive(c))
			w4_free(c->d, &c->bs);
	}
	c->colorspace = x->colorspace;
	c->colors_known = x->colorspace != V4L2_COLORSPACE_DEFAULT;
	c->xfer_func = x->xfer_func;
	c->ycbcr_enc = x->ycbcr_enc;
	c->quantization = x->quantization;
	if (c->state == ST_IDLE || c->state == ST_HEADER) {	/* a guess until the header is read */
		c->width = ALIGN(x->width, 8);
		c->height = ALIGN(x->height, 8);
		c->crop = (struct v4l2_rect){ 0, 0, x->width, x->height };
	}
	return 0;
}

static int w4_g_cap(struct file *f, void *p, struct v4l2_format *fmt)
{
	struct w4_ctx *c = fh_to_w4(f);

	fmt->fmt.pix.pixelformat = c->cap_fourcc;
	fmt->fmt.pix.width = c->width;
	fmt->fmt.pix.height = c->height;
	fmt->fmt.pix.bytesperline = w4_stride(c);
	fmt->fmt.pix.sizeimage = w4_sizeimage(c);
	w4_colors(c, &fmt->fmt.pix);
	return 0;
}

/* the stream decides the size; only 8-bit output of a 10-bit stream is the user's choice */
static int w4_try_cap(struct file *f, void *p, struct v4l2_format *fmt)
{
	struct w4_ctx *c = fh_to_w4(f);
	struct v4l2_pix_format req = fmt->fmt.pix;
	u32 want = req.pixelformat, old = c->cap_fourcc;

	c->cap_fourcc = want == V4L2_PIX_FMT_P010 && c->depth != 8 ? V4L2_PIX_FMT_P010 : V4L2_PIX_FMT_NV12;
	w4_g_cap(f, p, fmt);
	c->cap_fourcc = old;
	if (!c->colors_known && req.colorspace) {	/* the source did not say, so the user's word is as good as any */
		fmt->fmt.pix.colorspace = req.colorspace;
		fmt->fmt.pix.xfer_func = req.xfer_func;
		fmt->fmt.pix.ycbcr_enc = req.ycbcr_enc;
		fmt->fmt.pix.quantization = req.quantization;
	}
	return 0;
}

static int w4_s_cap(struct file *f, void *p, struct v4l2_format *fmt)
{
	struct w4_ctx *c = fh_to_w4(f);

	w4_try_cap(f, p, fmt);
	if (fmt->fmt.pix.pixelformat != c->cap_fourcc) {
		if (vb2_is_busy(v4l2_m2m_get_dst_vq(c->fh.m2m_ctx)))
			return -EBUSY;
		c->cap_fourcc = fmt->fmt.pix.pixelformat;
	}
	c->colorspace = fmt->fmt.pix.colorspace;
	c->xfer_func = fmt->fmt.pix.xfer_func;
	c->ycbcr_enc = fmt->fmt.pix.ycbcr_enc;
	c->quantization = fmt->fmt.pix.quantization;
	return 0;
}

static int w4_g_selection(struct file *f, void *p, struct v4l2_selection *s)
{
	struct w4_ctx *c = fh_to_w4(f);

	if (s->type != V4L2_BUF_TYPE_VIDEO_CAPTURE)
		return -EINVAL;
	switch (s->target) {
	case V4L2_SEL_TGT_COMPOSE:
	case V4L2_SEL_TGT_COMPOSE_DEFAULT:
	case V4L2_SEL_TGT_CROP:
	case V4L2_SEL_TGT_CROP_DEFAULT:
		s->r = c->crop;
		return 0;
	case V4L2_SEL_TGT_COMPOSE_BOUNDS:
	case V4L2_SEL_TGT_COMPOSE_PADDED:
	case V4L2_SEL_TGT_CROP_BOUNDS:
		s->r = (struct v4l2_rect){ 0, 0, c->width, c->height };
		return 0;
	}
	return -EINVAL;
}

static int w4_enum_framesizes(struct file *f, void *p, struct v4l2_frmsizeenum *s)
{
	if (s->index || (s->pixel_format != V4L2_PIX_FMT_HEVC && s->pixel_format != V4L2_PIX_FMT_NV12 &&
			 s->pixel_format != V4L2_PIX_FMT_P010))
		return -EINVAL;
	s->type = V4L2_FRMSIZE_TYPE_CONTINUOUS;
	s->stepwise = (struct v4l2_frmsize_stepwise){ W4_MIN_DIM, W4_MAX_W, 1, W4_MIN_DIM, W4_MAX_H, 1 };
	return 0;
}

static int w4_subscribe(struct v4l2_fh *fh, const struct v4l2_event_subscription *s)
{
	if (s->type == V4L2_EVENT_EOS)
		return v4l2_event_subscribe(fh, s, 2, NULL);
	if (s->type == V4L2_EVENT_SOURCE_CHANGE)
		return v4l2_src_change_event_subscribe(fh, s);
	return v4l2_ctrl_subscribe_event(fh, s);
}

static int w4_decoder_cmd(struct file *f, void *p, struct v4l2_decoder_cmd *cmd)
{
	struct w4_ctx *c = fh_to_w4(f);
	int ret = v4l2_m2m_ioctl_try_decoder_cmd(f, p, cmd);

	if (ret)
		return ret;
	if (cmd->cmd == V4L2_DEC_CMD_STOP) {
		if (c->out_on && !c->drained) {
			c->draining = true;
			v4l2_m2m_try_schedule(c->fh.m2m_ctx);
		}
	} else {
		mutex_lock(&c->d->hw);
		if (c->drained)
			w4_flush(c);
		c->drained = false;
		c->draining = false;
		vb2_clear_last_buffer_dequeued(v4l2_m2m_get_dst_vq(c->fh.m2m_ctx));
		mutex_unlock(&c->d->hw);
		v4l2_m2m_try_schedule(c->fh.m2m_ctx);
	}
	return 0;
}

static const struct v4l2_ioctl_ops w4_ioctls = {
	.vidioc_querycap = w4_querycap,
	.vidioc_enum_fmt_vid_out = w4_enum_out,
	.vidioc_enum_fmt_vid_cap = w4_enum_cap,
	.vidioc_g_fmt_vid_out = w4_g_out,
	.vidioc_g_fmt_vid_cap = w4_g_cap,
	.vidioc_try_fmt_vid_out = w4_try_out,
	.vidioc_try_fmt_vid_cap = w4_try_cap,
	.vidioc_s_fmt_vid_out = w4_s_out,
	.vidioc_s_fmt_vid_cap = w4_s_cap,
	.vidioc_g_selection = w4_g_selection,
	.vidioc_enum_framesizes = w4_enum_framesizes,
	.vidioc_reqbufs = v4l2_m2m_ioctl_reqbufs,
	.vidioc_querybuf = v4l2_m2m_ioctl_querybuf,
	.vidioc_qbuf = v4l2_m2m_ioctl_qbuf,
	.vidioc_dqbuf = v4l2_m2m_ioctl_dqbuf,
	.vidioc_prepare_buf = v4l2_m2m_ioctl_prepare_buf,
	.vidioc_create_bufs = v4l2_m2m_ioctl_create_bufs,
	.vidioc_expbuf = v4l2_m2m_ioctl_expbuf,
	.vidioc_streamon = v4l2_m2m_ioctl_streamon,
	.vidioc_streamoff = v4l2_m2m_ioctl_streamoff,
	.vidioc_try_decoder_cmd = v4l2_m2m_ioctl_try_decoder_cmd,
	.vidioc_decoder_cmd = w4_decoder_cmd,
	.vidioc_subscribe_event = w4_subscribe,
	.vidioc_unsubscribe_event = v4l2_event_unsubscribe,
};

/* ---- open, close ---- */

static int w4_open(struct file *f)
{
	struct w4_dev *d = video_drvdata(f);
	struct w4_ctx *c = kzalloc(sizeof(*c), GFP_KERNEL);
	int ret;

	if (!c)
		return -ENOMEM;
	c->d = d;
	c->inst = -1;
	c->src_w = c->width = c->crop.width = 1280;
	c->src_h = c->height = c->crop.height = 720;
	c->src_size = SZ_1M;
	c->cap_fourcc = V4L2_PIX_FMT_NV12;
	c->colorspace = V4L2_COLORSPACE_REC709;
	c->depth = 0;
	c->min_fb = 6;
	INIT_WORK(&c->work, w4_work);
	v4l2_fh_init(&c->fh, &d->vdev);
	ret = w4_alloc(d, &c->mem, W4_WORK_SIZE);
	if (ret)
		goto err_fh;
	v4l2_ctrl_handler_init(&c->hdl, 1);
	c->min_bufs = v4l2_ctrl_new_std(&c->hdl, NULL, V4L2_CID_MIN_BUFFERS_FOR_CAPTURE, 1, 32, 1, 6);
	if (c->hdl.error) {
		ret = c->hdl.error;
		goto err_ctrl;
	}
	c->min_bufs->flags |= V4L2_CTRL_FLAG_READ_ONLY;
	c->fh.ctrl_handler = &c->hdl;
	c->fh.m2m_ctx = v4l2_m2m_ctx_init(d->m2m, c, w4_queue_init);
	if (IS_ERR(c->fh.m2m_ctx)) {
		ret = PTR_ERR(c->fh.m2m_ctx);
		goto err_ctrl;
	}
	/* job_ready decides, not the number of queued buffers */
	v4l2_m2m_set_src_buffered(c->fh.m2m_ctx, true);
	v4l2_m2m_set_dst_buffered(c->fh.m2m_ctx, true);
	c->fh.m2m_ctx->ignore_cap_streaming = true;	/* the header is read before CAPTURE exists */
	v4l2_fh_add(&c->fh, f);
	return 0;
err_ctrl:
	v4l2_ctrl_handler_free(&c->hdl);
	w4_free(d, &c->mem);
err_fh:
	v4l2_fh_exit(&c->fh);
	kfree(c);
	return ret;
}

static int w4_release(struct file *f)
{
	struct w4_dev *d = video_drvdata(f);
	struct w4_ctx *c = fh_to_w4(f);

	mutex_lock(&d->lock);
	v4l2_m2m_ctx_release(c->fh.m2m_ctx);
	mutex_unlock(&d->lock);
	cancel_work_sync(&c->work);
	mutex_lock(&d->hw);
	w4_close_inst(c);
	mutex_unlock(&d->hw);
	w4_free_frames(c);
	w4_free(d, &c->bs);
	w4_free(d, &c->mem);
	v4l2_ctrl_handler_free(&c->hdl);
	v4l2_fh_del(&c->fh, f);
	v4l2_fh_exit(&c->fh);
	kfree(c);
	return 0;
}

static const struct v4l2_file_operations w4_fops = {
	.owner = THIS_MODULE,
	.open = w4_open,
	.release = w4_release,
	.poll = v4l2_m2m_fop_poll,
	.unlocked_ioctl = video_ioctl2,
	.mmap = v4l2_m2m_fop_mmap,
};

/* ---- probe ---- */

static int w4_power_on(struct w4_dev *d)
{
	u32 v = 0;
	int ret;

	/*
	 * 0 after a reboot: the SRAM is on already. Writing the "on" value then disturbs the bus bridge
	 * (see w4_check_bus), so only bring it up when it was really switched off.
	 */
	regmap_read(d->crt, CRT_SRAM_PWR, &v);
	if (v & 1) {
		reset_control_assert(d->rst);
		regmap_write(d->crt, CRT_SRAM_ACK, 4);
		regmap_write(d->crt, CRT_SRAM_PWR, 0xf00);
		ret = regmap_read_poll_timeout(d->crt, CRT_SRAM_ACK, v, v == 4, 10, 10000);
		regmap_write(d->crt, CRT_SRAM_ACK, 4);
		if (ret)
			return ret;
	}
	/* the core's mux selects PLL_VE2, which the bootloader leaves powered down (675 MHz already set) */
	regmap_read(d->crt, CRT_PLL_VE2_CTL2, &v);
	if (v != 3) {
		regmap_write(d->crt, CRT_PLL_VE2_CTL2, 7);
		udelay(100);
		regmap_write(d->crt, CRT_PLL_VE2_CTL2, 3);
		udelay(500);
	}
	reset_control_assert(d->rst);
	regmap_update_bits(d->crt, CRT_ISO, CRT_ISO_VE2, 0);
	ret = clk_prepare_enable(d->clk);
	if (ret)
		return ret;
	usleep_range(1000, 2000);
	reset_control_deassert(d->rst);
	usleep_range(1000, 2000);
	return 0;
}

static void w4_dev_free(struct w4_dev *d)
{
	w4_free(d, &d->code);
	w4_free(d, &d->temp);
	release_firmware(d->fw);
}

static int w4_probe(struct platform_device *pdev)
{
	struct device_node *np = of_find_node_by_path("/soc@0/bus@98000000/syscon@0");
	struct device *dev = &pdev->dev;
	struct w4_dev *d;
	int irq, ret;

	d = devm_kzalloc(dev, sizeof(*d), GFP_KERNEL);
	if (!d)
		return -ENOMEM;
	d->dev = dev;
	mutex_init(&d->lock);
	mutex_init(&d->hw);
	init_completion(&d->done);
	ida_init(&d->ida);
	d->crt = np ? syscon_node_to_regmap(np) : ERR_PTR(-ENODEV);
	of_node_put(np);
	if (IS_ERR(d->crt))
		return PTR_ERR(d->crt);
	d->regs = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(d->regs))
		return PTR_ERR(d->regs);
	d->sb2 = devm_ioremap(dev, SB2_SYNC, 4);
	d->clk = devm_clk_get(dev, NULL);
	d->rst = devm_reset_control_get_exclusive(dev, NULL);
	if (!d->sb2 || IS_ERR(d->clk) || IS_ERR(d->rst))
		return dev_err_probe(dev, -ENODEV, "clock or reset missing\n");
	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (ret)
		return ret;
	vb2_dma_contig_set_max_seg_size(dev, DMA_BIT_MASK(32));

	ret = request_firmware(&d->fw, W4_FW, dev);
	if (ret)
		return dev_err_probe(dev, ret, "firmware %s\n", W4_FW);
	if (d->fw->size > W4_CODE_SIZE)
		ret = -EINVAL;
	ret = ret ?: w4_alloc(d, &d->code, W4_CODE_SIZE);
	ret = ret ?: w4_alloc(d, &d->temp, W4_TEMP_SIZE);
	if (ret)
		goto err_mem;

	ret = w4_power_on(d);
	if (ret) {
		dev_err(dev, "power-on failed: %d\n", ret);
		goto err_mem;
	}
	ret = w4_boot(d);
	if (ret)
		goto err_clk;
	irq = platform_get_irq(pdev, 0);
	ret = irq < 0 ? irq : devm_request_irq(dev, irq, w4_irq, 0, "wave410", d);
	if (ret)
		goto err_clk;

	d->wq = alloc_ordered_workqueue("wave410", WQ_MEM_RECLAIM);
	if (!d->wq) {
		ret = -ENOMEM;
		goto err_clk;
	}
	ret = v4l2_device_register(dev, &d->v4l2_dev);
	if (ret)
		goto err_wq;
	d->m2m = v4l2_m2m_init(&w4_m2m_ops);
	if (IS_ERR(d->m2m)) {
		ret = PTR_ERR(d->m2m);
		goto err_v4l2;
	}
	strscpy(d->vdev.name, "wave410-hevc-decoder", sizeof(d->vdev.name));
	d->vdev.fops = &w4_fops;
	d->vdev.ioctl_ops = &w4_ioctls;
	d->vdev.release = video_device_release_empty;
	d->vdev.lock = &d->lock;
	d->vdev.v4l2_dev = &d->v4l2_dev;
	d->vdev.vfl_dir = VFL_DIR_M2M;
	d->vdev.device_caps = V4L2_CAP_VIDEO_M2M | V4L2_CAP_STREAMING;
	video_set_drvdata(&d->vdev, d);
	platform_set_drvdata(pdev, d);
	ret = video_register_device(&d->vdev, VFL_TYPE_VIDEO, -1);
	if (ret)
		goto err_m2m;
	dev_info(dev, "WAVE410 HEVC decoder on %s\n", video_device_node_name(&d->vdev));
	return 0;
err_m2m:
	v4l2_m2m_release(d->m2m);
err_v4l2:
	v4l2_device_unregister(&d->v4l2_dev);
err_wq:
	destroy_workqueue(d->wq);
err_clk:
	clk_disable_unprepare(d->clk);
err_mem:
	w4_dev_free(d);
	return ret;
}

static void w4_remove(struct platform_device *pdev)
{
	struct w4_dev *d = platform_get_drvdata(pdev);

	video_unregister_device(&d->vdev);
	v4l2_m2m_release(d->m2m);
	v4l2_device_unregister(&d->v4l2_dev);
	destroy_workqueue(d->wq);
	w4_hw_reset(d);
	disable_irq(platform_get_irq(pdev, 0));
	clk_disable_unprepare(d->clk);
	w4_dev_free(d);
}

static const struct of_device_id w4_match[] = {
	{ .compatible = "realtek,rtd1295-wave410" },
	{ }
};
MODULE_DEVICE_TABLE(of, w4_match);

static struct platform_driver w4_driver = {
	.probe = w4_probe,
	.remove = w4_remove,
	.driver = { .name = "wave410", .of_match_table = w4_match },
};
module_platform_driver(w4_driver);
MODULE_DESCRIPTION("WAVE410 HEVC decoder of the RTD1295");
MODULE_FIRMWARE(W4_FW);
MODULE_LICENSE("GPL");
