// SPDX-License-Identifier: GPL-2.0-only
/*
 * Analogue inputs of the Realtek RTD1295: two slow converters with two inputs each. Not loaded by default.
 * Boards use them for buttons on a resistor ladder. Values: /sys/bus/iio/devices/iio:deviceN/in_voltage[0-3]_raw,
 * 6 bits for inputs 0 and 1, 7 bits for 2 and 3. The reference voltage is not documented, so there is no scale.
 * Registers come from Realtek's GPL driver, drivers/iio/adc/rtk_lsadc.c, (C) 2017 Realtek.
 */
#include <linux/iio/iio.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include "rtd1295-block.h"

#define ADC_BASE	0x98012800
#define ADC_PAD(n)	((n) / 2 * 0x100 + (n) % 2 * 4)	/* control and value of an input */
#define  PAD_ON		BIT(31)
#define  PAD_THRESHOLD	(32 << 16)
#define ADC_CTRL(k)	((k) * 0x100 + 0x20)
#define  CTRL_ON	(BIT(31) | BIT(23) | BIT(0))	/* wait time, debounce, converter */
#define ADC_ANALOG(k)	((k) * 0x100 + 0x28)
#define ADC_POWER	0x80			/* clock of each converter */
#define ADC_CLK		0x98000450

struct rtd_adc { void __iomem *r; };

static int rtd_adc_read(struct iio_dev *iio, struct iio_chan_spec const *c, int *val, int *val2, long what)
{
	struct rtd_adc *a = iio_priv(iio);

	if (what != IIO_CHAN_INFO_RAW)
		return -EINVAL;
	*val = readl(a->r + ADC_PAD(c->channel)) & (c->channel < 2 ? 0x3f : 0x7f);
	return IIO_VAL_INT;
}

static const struct iio_info info = { .read_raw = rtd_adc_read };
#define INPUT_CHANNEL(n) { .type = IIO_VOLTAGE, .indexed = 1, .channel = n, .info_mask_separate = BIT(IIO_CHAN_INFO_RAW) }
static const struct iio_chan_spec channels[] = { INPUT_CHANNEL(0), INPUT_CHANNEL(1), INPUT_CHANNEL(2), INPUT_CHANNEL(3) };

static void rtd_adc_off(void *data)
{
	struct rtd_adc *a = data;
	int i;

	for (i = 0; i < 4; i++)
		writel(0, a->r + ADC_PAD(i));
	for (i = 0; i < 2; i++) {
		writel(readl(a->r + ADC_CTRL(i)) & ~1, a->r + ADC_CTRL(i));
		writel(0, a->r + ADC_ANALOG(i));
	}
}

static int rtd_adc_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct iio_dev *iio = devm_iio_device_alloc(dev, sizeof(struct rtd_adc));
	struct rtd_adc *a;
	int i, ret;

	if (!iio)
		return -ENOMEM;
	a = iio_priv(iio);
	ret = rtd_set_bits(ADC_CLK, BIT(2));
	if (ret)
		return ret;
	a->r = devm_ioremap(dev, ADC_BASE, 0x200);
	if (!a->r)
		return -ENOMEM;
	writel(readl(a->r + ADC_POWER) | 3, a->r + ADC_POWER);
	for (i = 0; i < 4; i++)
		writel(PAD_ON | PAD_THRESHOLD, a->r + ADC_PAD(i));
	for (i = 0; i < 2; i++) {
		writel(1, a->r + ADC_ANALOG(i));
		writel(readl(a->r + ADC_CTRL(i)) | CTRL_ON, a->r + ADC_CTRL(i));	/* the rest is its clock */
	}
	ret = devm_add_action_or_reset(dev, rtd_adc_off, a);
	if (ret)
		return ret;
	iio->name = "rtd1295-adc";
	iio->info = &info;
	iio->modes = INDIO_DIRECT_MODE;
	iio->channels = channels;
	iio->num_channels = ARRAY_SIZE(channels);
	return devm_iio_device_register(dev, iio);
}

static struct platform_driver drv = { .driver.name = "rtd1295-adc" };
static struct platform_device *pdev;

static int __init rtd_adc_init(void)
{
	if (!of_machine_is_compatible("realtek,rtd1295"))
		return -ENODEV;
	pdev = platform_create_bundle(&drv, rtd_adc_probe, NULL, 0, NULL, 0);
	return PTR_ERR_OR_ZERO(pdev);
}

static void __exit rtd_adc_exit(void)
{
	platform_device_unregister(pdev);
	platform_driver_unregister(&drv);
}
module_init(rtd_adc_init);
module_exit(rtd_adc_exit);
MODULE_DESCRIPTION("Realtek RTD1295 analogue inputs");
MODULE_LICENSE("GPL");
