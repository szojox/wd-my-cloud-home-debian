// SPDX-License-Identifier: GPL-2.0
/*
 * Realtek RTD1295 VE3: a Hantro G2 (0x6732) behind a Realtek wrapper.
 * Power and wrapper sequence as in Realtek's ve3.c, register model as on the i.MX8MQ G2,
 * except that this core wants the address of the frame data itself instead of an offset, and
 * that it times out on HEVC and on 10-bit VP9 (tested), so only 8-bit VP9 is offered.
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/mfd/syscon.h>
#include <linux/of.h>
#include <linux/regmap.h>
#include <linux/reset.h>
#include "hantro.h"
#include "hantro_g2_regs.h"

#define CRT_ISO			0x400
#define CRT_ISO_VE3		BIT(6)
#define CRT_VE3_SRAM_PWR	0x3f0	/* 0xf00 on, 0xf01 off */
#define CRT_VE3_SRAM_ACK	0x3f4
#define CRT_PLL_VE1_CTL1	0x114
#define CRT_PLL_VE1_CTL2	0x118
#define VE3_CTRL		0x3f00
#define VE3_CTI			0x3f04

static const struct hantro_fmt imx8m_vpu_g2_postproc_fmts[] = {
	{
		.fourcc = V4L2_PIX_FMT_NV12,
		.codec_mode = HANTRO_MODE_NONE,
		.match_depth = true,
		.postprocessed = true,
		.frmsize = {
			.min_width = FMT_MIN_WIDTH,
			.max_width = FMT_UHD_WIDTH,
			.step_width = MB_DIM,
			.min_height = FMT_MIN_HEIGHT,
			.max_height = FMT_UHD_HEIGHT,
			.step_height = MB_DIM,
		},
	},
};

static const struct hantro_fmt imx8m_vpu_g2_dec_fmts[] = {
	{
		.fourcc = V4L2_PIX_FMT_NV12_4L4,
		.codec_mode = HANTRO_MODE_NONE,
		.match_depth = true,
		.frmsize = {
			.min_width = FMT_MIN_WIDTH,
			.max_width = FMT_UHD_WIDTH,
			.step_width = 8,
			.min_height = FMT_MIN_HEIGHT,
			.max_height = FMT_UHD_HEIGHT,
			.step_height = 32,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_VP9_FRAME,
		.codec_mode = HANTRO_MODE_VP9_DEC,
		.max_depth = 2,
		.frmsize = {
			.min_width = FMT_MIN_WIDTH,
			.max_width = FMT_UHD_WIDTH,
			.step_width = TILE_MB_DIM,
			.min_height = FMT_MIN_HEIGHT,
			.max_height = FMT_UHD_HEIGHT,
			.step_height = TILE_MB_DIM,
		},
	},
};


static int rtd1295_vpu_init(struct hantro_dev *vpu)
{
	struct device_node *np = of_find_node_by_path("/soc@0/bus@98000000/syscon@0");
	struct regmap *crt = np ? syscon_node_to_regmap(np) : ERR_PTR(-ENODEV);
	void __iomem *base = vpu->reg_bases[0];
	u32 v = 0;
	int i, ret;

	of_node_put(np);
	if (IS_ERR(crt))
		return PTR_ERR(crt);
	vpu->sb2_sync = devm_ioremap(vpu->dev, 0x9801a020, 4);
	if (!vpu->sb2_sync)
		return -ENOMEM;

	regmap_read(crt, CRT_VE3_SRAM_PWR, &v);
	for (i = 0; v != 0xf00 && i < 3; i++) {
		regmap_write(crt, CRT_VE3_SRAM_ACK, 4);
		regmap_write(crt, CRT_VE3_SRAM_PWR, 0xf00);
		ret = regmap_read_poll_timeout(crt, CRT_VE3_SRAM_ACK, v, v == 4, 10, 10000);
		regmap_write(crt, CRT_VE3_SRAM_ACK, 4);
		if (!ret)
			break;
		regmap_write(crt, CRT_VE3_SRAM_PWR, 0xf01);
		regmap_read_poll_timeout(crt, CRT_VE3_SRAM_ACK, v, v == 4, 10, 10000);
		v = 0xf01;
	}
	if (i == 3) {
		dev_err(vpu->dev, "SRAM power-on not acked\n");
		return -EIO;
	}
	/* the VE3 mux selects PLL_VE1, which the bootloader leaves powered down; 594 MHz */
	regmap_read(crt, CRT_PLL_VE1_CTL2, &v);
	if (v != 0x3) {
		regmap_write(crt, CRT_PLL_VE1_CTL1, 0x10c146);
		regmap_write(crt, CRT_PLL_VE1_CTL2, 0x7);
		udelay(100);
		regmap_write(crt, CRT_PLL_VE1_CTL2, 0x3);
		udelay(200);
	}
	/* registers are only touched with the clock running and the reset released */
	ret = clk_prepare_enable(vpu->clocks[0].clk);
	if (ret)
		return ret;
	reset_control_assert(vpu->resets);
	udelay(10);
	reset_control_deassert(vpu->resets);
	regmap_update_bits(crt, CRT_ISO, CRT_ISO_VE3, 0);
	udelay(10);

	v = readl(base + VE3_CTRL);
	writel((v & ~0x7) | 0x2 | 0x10, base + VE3_CTRL);	/* ack divider 16, axi2cti on */
	v = readl(base + VE3_CTI);
	writel((v & ~0x3f) | 0x1a, base + VE3_CTI);		/* command depth */
	usleep_range(1000, 2000);
	v = readl(base);
	dev_info(vpu->dev, "Hantro G2, id %08x\n", v);
	/* the clock stays on: hantro gates it per job, this is the driver's own reference */
	if (v >> 16 != 0x6732) {
		clk_disable_unprepare(vpu->clocks[0].clk);
		return -ENODEV;
	}
	return 0;
}

static const struct hantro_codec_ops rtd1295_codec_ops[] = {
	[HANTRO_MODE_VP9_DEC] = {
		.run = hantro_g2_vp9_dec_run,
		.reset = hantro_g2_reset,
		.done = hantro_g2_vp9_dec_done,
		.init = hantro_vp9_dec_init,
		.exit = hantro_vp9_dec_exit,
	},
};

static const struct hantro_irq rtd1295_irqs[] = { { "g2", hantro_g2_irq } };
static const char * const rtd1295_clk_names[] = { "g2" };

const struct hantro_variant rtd1295_vpu_g2_variant = {
	.dec_offset = 0x0,
	.dec_fmts = imx8m_vpu_g2_dec_fmts,
	.num_dec_fmts = ARRAY_SIZE(imx8m_vpu_g2_dec_fmts),
	.postproc_fmts = imx8m_vpu_g2_postproc_fmts,
	.num_postproc_fmts = ARRAY_SIZE(imx8m_vpu_g2_postproc_fmts),
	.postproc_ops = &hantro_g2_postproc_ops,
	.double_buffer = 1,
	.codec = HANTRO_VP9_DECODER,
	.codec_ops = rtd1295_codec_ops,
	.init = rtd1295_vpu_init,
	.irqs = rtd1295_irqs,
	.num_irqs = ARRAY_SIZE(rtd1295_irqs),
	.clk_names = rtd1295_clk_names,
	.num_clocks = ARRAY_SIZE(rtd1295_clk_names),
};
