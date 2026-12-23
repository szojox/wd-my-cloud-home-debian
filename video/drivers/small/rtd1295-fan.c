// SPDX-License-Identifier: GPL-2.0-only
/*
 * Fan speed sensor of the Realtek RTD1295 (fan1_input in hwmon). Not loaded by default: My Cloud Home has no fan.
 * Registers come from Realtek's GPL driver, drivers/soc/realtek/rtd129x/rtd129x_fan.c, (C) 2017 Realtek.
 * The sensor counts on pad GPIO 9. The driver gives that pad to the sensor only when you say so: modprobe rtd1295-fan pin=1
 */
#include <linux/hwmon.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include "rtd1295-block.h"

#define FAN_BASE	0x9801bc00
#define FAN_CTRL	0x00
#define  FAN_EN		(BIT(0) | BIT(1))	/* counter, interrupt */
#define FAN_PERIOD	0x08	/* measuring time in cycles of 90 kHz */
#define FAN_COUNT	0x10
#define MUXPAD4		0x9801a910
#define PERIOD		90000	/* 1 s */

static bool pin;
module_param(pin, bool, 0444);
MODULE_PARM_DESC(pin, "give pad GPIO 9 to the fan sensor");

struct rtd_fan {
	void __iomem *r;
	struct clk *clk;
	unsigned int count;
};

static irqreturn_t rtd_fan_irq(int irq, void *data)
{
	struct rtd_fan *f = data;

	WRITE_ONCE(f->count, readl(f->r + FAN_COUNT));
	return IRQ_HANDLED;
}

static umode_t rtd_fan_visible(const void *data, enum hwmon_sensor_types type, u32 attr, int ch) { return 0444; }

static int rtd_fan_read(struct device *dev, enum hwmon_sensor_types type, u32 attr, int ch, long *val)
{
	struct rtd_fan *f = dev_get_drvdata(dev);

	*val = READ_ONCE(f->count) * 30L;	/* two pulses per turn, counted for 1 s */
	return 0;
}

static const struct hwmon_ops ops = { .is_visible = rtd_fan_visible, .read = rtd_fan_read };
static const struct hwmon_channel_info *const info[] = { HWMON_CHANNEL_INFO(fan, HWMON_F_INPUT), NULL };
static const struct hwmon_chip_info chip = { .ops = &ops, .info = info };

static void rtd_fan_off(void *data)
{
	struct rtd_fan *f = data;

	writel(0, f->r + FAN_CTRL);
	clk_disable_unprepare(f->clk);
	clk_put(f->clk);
}

static int rtd_fan_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct rtd_fan *f = devm_kzalloc(dev, sizeof(*f), GFP_KERNEL);
	void __iomem *mux;
	int irq, ret;

	if (!f)
		return -ENOMEM;
	f->r = devm_ioremap(dev, FAN_BASE, 0x14);
	if (!f->r)
		return -ENOMEM;
	f->clk = rtd_clock(32 + 29);
	if (IS_ERR(f->clk))
		return dev_err_probe(dev, PTR_ERR(f->clk), "no clock (is rtd1295-ve loaded?)\n");
	ret = clk_prepare_enable(f->clk);
	if (ret) {
		clk_put(f->clk);
		return ret;
	}
	ret = rtd_set_bits(CRT_RST4, BIT(11));
	if (!ret)
		writel(0, f->r + FAN_CTRL);
	ret = ret ?: devm_add_action_or_reset(dev, rtd_fan_off, f);
	if (ret)
		return ret;
	irq = rtd_irq(0, 29);
	if (!irq)
		return dev_err_probe(dev, -ENXIO, "no interrupt\n");
	ret = devm_request_irq(dev, irq, rtd_fan_irq, 0, "rtd1295-fan", f);
	if (ret)
		return ret;
	if (pin) {
		mux = ioremap(MUXPAD4, 4);
		if (!mux)
			return -ENOMEM;
		writel((readl(mux) & ~GENMASK(23, 22)) | BIT(23), mux);
		iounmap(mux);
	}
	writel(PERIOD, f->r + FAN_PERIOD);
	writel(FAN_EN, f->r + FAN_CTRL);
	return PTR_ERR_OR_ZERO(devm_hwmon_device_register_with_info(dev, "rtd1295_fan", f, &chip, NULL));
}

static struct platform_driver drv = { .driver.name = "rtd1295-fan" };
static struct platform_device *pdev;

static int __init rtd_fan_init(void)
{
	if (!of_machine_is_compatible("realtek,rtd1295"))
		return -ENODEV;
	pdev = platform_create_bundle(&drv, rtd_fan_probe, NULL, 0, NULL, 0);
	return PTR_ERR_OR_ZERO(pdev);
}

static void __exit rtd_fan_exit(void)
{
	platform_device_unregister(pdev);
	platform_driver_unregister(&drv);
}
module_init(rtd_fan_init);
module_exit(rtd_fan_exit);
MODULE_DESCRIPTION("Realtek RTD1295 fan speed sensor");
MODULE_LICENSE("GPL");
MODULE_SOFTDEP("pre: rtd1295-ve");
