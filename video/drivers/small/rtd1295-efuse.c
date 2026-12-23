// SPDX-License-Identifier: GPL-2.0-only
/*
 * The fuses of the Realtek RTD1295 (chip number, calibration values), read only, for root:
 *   /sys/bus/nvmem/devices/rtd1295-efuse0/nvmem      the 16 bytes at 0x200 are the chip number (zeros on some units)
 * The address and the map come from Realtek's GPL driver, drivers/soc/realtek/rtd129x/rtd129x_efuse.c:
 *   Copyright (C) 2016 Realtek Semiconductor Corporation, author Cheng-Yu Lee
 * There is no code that writes: a fuse cannot be changed back.
 */
#include <linux/io.h>
#include <linux/module.h>
#include <linux/nvmem-provider.h>
#include <linux/of.h>
#include <linux/platform_device.h>

static void __iomem *base;
static struct platform_device *pdev;
static struct nvmem_device *nvmem;

static int efuse_read(void *priv, unsigned int off, void *val, size_t bytes)
{
	u32 *p = val;

	for (; bytes >= 4; bytes -= 4, off += 4)
		*p++ = readl(base + off);
	return 0;
}

static int __init rtd1295_efuse_init(void)
{
	struct nvmem_config c = { .name = "rtd1295-efuse", .size = 0x400, .word_size = 4, .stride = 4, .read_only = true,
				  .root_only = true, .reg_read = efuse_read };
	int ret = -ENOMEM;

	if (!of_machine_is_compatible("realtek,rtd1295"))
		return -ENODEV;
	base = ioremap(0x98017000, 0x400);
	if (!base)
		return ret;
	pdev = platform_device_register_simple("rtd1295-efuse", PLATFORM_DEVID_NONE, NULL, 0);
	ret = PTR_ERR_OR_ZERO(pdev);
	if (ret)
		goto map;
	c.dev = &pdev->dev;
	nvmem = nvmem_register(&c);
	ret = PTR_ERR_OR_ZERO(nvmem);
	if (!ret)
		return 0;
	platform_device_unregister(pdev);
map:
	iounmap(base);
	return ret;
}

static void __exit rtd1295_efuse_exit(void)
{
	nvmem_unregister(nvmem);
	platform_device_unregister(pdev);
	iounmap(base);
}
module_init(rtd1295_efuse_init);
module_exit(rtd1295_efuse_exit);
MODULE_DESCRIPTION("Realtek RTD1295 fuses, read only");
MODULE_LICENSE("GPL");
