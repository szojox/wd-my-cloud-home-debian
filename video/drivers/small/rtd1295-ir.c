// SPDX-License-Identifier: GPL-2.0-only
/*
 * Infrared receiver of the Realtek RTD1295. Not loaded by default.
 * The block samples the input every 50 us and the kernel's decoders (NEC, RC-5, RC-6, Sony...) do the rest.
 * Registers come from Realtek's GPL driver, drivers/soc/realtek/rtd129x/irda/venus_ir.c, (C) 2017 Realtek.
 *
 * The driver does not switch the pad of the chip to the infrared function, because on a board without a receiver that pin may
 * serve something else. My Cloud Home has no receiver.
 */
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <media/rc-core.h>
#include "rtd1295-block.h"

#define IR_BASE		0x98007400
#define IR_SF		0x08	/* sampling period in cycles of 27 MHz, minus 1 */
#define IR_CR		0x10
#define  CR_RESET	BIT(31)
#define  CR_RAW		0x7300	/* raw mode, interrupt on */
#define IR_SR		0x18
#define  SR_RAW		(BIT(2) | BIT(3))	/* data in the FIFO, FIFO overflow */
#define IR_RAW_CTRL	0x1c
#define  RAW_CTRL(stop)	(0x03000048 | (stop) << 8)	/* interrupt every 8 words, sampling ends at sample "stop" */
#define IR_RAW_FF	0x20	/* 32 samples, the oldest in bit 31, 0 = light */
#define IR_RAW_TIME	0x24	/* number of the current sample */
#define IR_RAW_WL	0x28	/* words in the FIFO */
#define IR_RAW_DEB	0x2c
#define TICK_US		50
#define STOP_MAX	0xffff

struct rtd_ir {
	void __iomem *r;
	struct rc_dev *rc;
	unsigned int idle;	/* samples without light in a row */
	bool stopping;
};

static irqreturn_t rtd_ir_irq(int irq, void *data)
{
	struct rtd_ir *ir = data;
	struct ir_raw_event ev = {};
	u32 v = readl(ir->r + IR_SR);
	int i, n, max = 64;

	if (!(v & SR_RAW))
		return IRQ_NONE;
	writel(v & ~0xf, ir->r + IR_SR);
	if (v & BIT(3))
		ir_raw_event_overflow(ir->rc);
	while (max-- && readl(ir->r + IR_RAW_WL)) {
		v = ~readl(ir->r + IR_RAW_FF);	/* now 1 = light */
		for (i = 32; i; i -= n) {
			ev.pulse = v >> 31;
			n = min(i, 32 - fls(ev.pulse ? ~v : v));	/* equal samples in a row */
			ev.duration = n * TICK_US;
			ir_raw_event_store_with_filter(ir->rc, &ev);
			ir->idle = ev.pulse ? 0 : ir->idle + n;
			v = n < 32 ? v << n : 0;
		}
	}
	if (!ir->idle && ir->stopping) {
		writel(RAW_CTRL(STOP_MAX), ir->r + IR_RAW_CTRL);
		ir->stopping = false;
	} else if (ir->idle * TICK_US > ir->rc->timeout && !ir->stopping) {
		/* the remote went silent: let the block stop, it starts again by itself with the next light */
		writel(RAW_CTRL(min_t(u32, readl(ir->r + IR_RAW_TIME) + 0xc8, STOP_MAX)), ir->r + IR_RAW_CTRL);
		ir->stopping = true;
	}
	ir_raw_event_handle(ir->rc);
	return IRQ_HANDLED;
}

static int rtd_ir_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct rtd_ir *ir = devm_kzalloc(dev, sizeof(*ir), GFP_KERNEL);
	struct rc_dev *rc;
	int irq, ret;

	if (!ir)
		return -ENOMEM;
	ret = rtd_set_bits(ISO_CLK, BIT(7)) ?: rtd_set_bits(ISO_RST, BIT(1));
	if (ret)
		return ret;
	ir->r = devm_ioremap(dev, IR_BASE, 0x70);
	rc = devm_rc_allocate_device(dev, RC_DRIVER_IR_RAW);
	if (!ir->r || !rc)
		return -ENOMEM;
	irq = rtd_irq(1, 5);
	if (!irq)
		return dev_err_probe(dev, -ENXIO, "no interrupt\n");
	ir->rc = rc;
	rc->priv = ir;
	rc->device_name = "RTD1295 infrared receiver";
	rc->input_phys = "rtd1295-ir/input0";
	rc->input_id.bustype = BUS_HOST;
	rc->driver_name = "rtd1295-ir";
	rc->map_name = RC_MAP_EMPTY;
	rc->allowed_protocols = RC_PROTO_BIT_ALL_IR_DECODER;
	rc->rx_resolution = TICK_US;
	rc->min_timeout = 10000;
	rc->timeout = IR_DEFAULT_TIMEOUT;
	rc->max_timeout = 1000000;
	platform_set_drvdata(pdev, ir);

	writel(CR_RESET, ir->r + IR_CR);
	writel(TICK_US * 27 - 1, ir->r + IR_SF);
	writel(TICK_US * 27 / 2, ir->r + IR_RAW_DEB);
	writel(RAW_CTRL(STOP_MAX), ir->r + IR_RAW_CTRL);
	ret = devm_rc_register_device(dev, rc);
	if (!ret)
		ret = devm_request_irq(dev, irq, rtd_ir_irq, IRQF_SHARED, "rtd1295-ir", ir);
	if (!ret)
		writel(CR_RAW, ir->r + IR_CR);
	return ret;
}

static void rtd_ir_remove(struct platform_device *pdev)
{
	struct rtd_ir *ir = platform_get_drvdata(pdev);

	writel(CR_RESET, ir->r + IR_CR);
}

static struct platform_driver drv = { .probe = rtd_ir_probe, .remove = rtd_ir_remove, .driver.name = "rtd1295-ir" };
static struct platform_device *pdev;

static int __init rtd_ir_init(void)
{
	if (!of_machine_is_compatible("realtek,rtd1295"))
		return -ENODEV;
	pdev = platform_create_bundle(&drv, rtd_ir_probe, NULL, 0, NULL, 0);
	return PTR_ERR_OR_ZERO(pdev);
}

static void __exit rtd_ir_exit(void)
{
	platform_device_unregister(pdev);
	platform_driver_unregister(&drv);
}
module_init(rtd_ir_init);
module_exit(rtd_ir_exit);
MODULE_DESCRIPTION("Realtek RTD1295 infrared receiver");
MODULE_LICENSE("GPL");
