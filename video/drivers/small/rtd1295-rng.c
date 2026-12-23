// SPDX-License-Identifier: GPL-2.0-only
/*
 * Hardware random number generator of the Realtek RTD1295. The registers and their values come from Realtek's GPL driver,
 * drivers/char/hw_random/rtd1295-rng.c:  Copyright (c) 2015-2016 Realtek, author Cheng Y. Huang
 */
#include <linux/delay.h>
#include <linux/hw_random.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/of.h>

#define RNG_BASE	0x9801aa00
#define RNG_ANA		0x14
#define RNG_CALI_CHK	0x18
#define RNG_LOCK_CHK	0x24
#define RNG_READY	0x2c
#define RNG_RESULT	0x38

static void __iomem *base;

static int rtd1295_rng_read(struct hwrng *rng, void *buf, size_t max, bool wait)
{
	u32 v, *p = buf;
	size_t n = 0;

	for (; n + 4 <= max; n += 4) {
		if (readl_poll_timeout(base + RNG_READY, v, v & 1, 5, wait ? 2000 : 0))
			break;
		*p++ = readl(base + RNG_RESULT);
	}
	return n;
}

static int rtd1295_rng_setup(struct hwrng *rng)
{
	writel(0xd8000220, base + RNG_CALI_CHK);
	writel(0xd8000220, base + RNG_LOCK_CHK);
	writel(0x00008891, base + RNG_ANA);
	usleep_range(1000, 1500);
	return 0;
}

/* Realtek documents nothing about the source, so the kernel is told to count only a quarter of the bits as random */
static struct hwrng rng = { .name = "rtd1295", .init = rtd1295_rng_setup, .read = rtd1295_rng_read, .quality = 256 };

static int __init rtd1295_rng_init(void)
{
	int ret;

	if (!of_machine_is_compatible("realtek,rtd1295"))
		return -ENODEV;
	base = ioremap(RNG_BASE, 0x48);
	if (!base)
		return -ENOMEM;
	ret = hwrng_register(&rng);
	if (ret)
		iounmap(base);
	return ret;
}

static void __exit rtd1295_rng_exit(void)
{
	hwrng_unregister(&rng);
	iounmap(base);
}
module_init(rtd1295_rng_init);
module_exit(rtd1295_rng_exit);
MODULE_DESCRIPTION("Realtek RTD1295 hardware random number generator");
MODULE_LICENSE("GPL");
