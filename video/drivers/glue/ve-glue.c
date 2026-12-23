// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Realtek RTD129x CRT and ISO clock gates
 *
 * The clock-enable registers of the CRT block, CLK_EN1 (0x0c) and CLK_EN2
 * (0x10), and of the ISO block (0x8c), as plain gates. A node covers one or
 * more consecutive 32-bit registers; clock specifier n is bit n % 32 of
 * register n / 32. For the CRT node that is how Realtek's BSP numbers them
 * too (include/dt-bindings/clock/rtk,clock-rtd129x.h): bit n of CLK_EN1 for
 * n < 32, bit n - 32 of CLK_EN2 above.
 *
 * Mainline has no clock driver for this SoC at all, so without this the
 * USB controllers stay gated whenever the bootloader did not open them: the
 * BSP u-boot only does that on `usb start`, and on an SD boot dwc3 reads
 * garbage from GSNPSID ("this is not a DesignWare USB3 DRD Core").
 *
 * There are no rates and no parents here -- only the gates. Every gate is
 * CLK_IGNORE_UNUSED: the bootloader leaves several open (UART, SD, ETN...)
 * whose drivers do not ask for a clock, and clk_disable_unused() must not
 * shut them.
 */

#include <linux/clk-provider.h>
#include <linux/io.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/spinlock.h>

struct rtd129x_crt_clk {
	void __iomem *base;
	spinlock_t lock;
	unsigned int num;
	struct clk_hw **hws;
};

static struct clk_hw *rtd129x_crt_clk_get(struct of_phandle_args *spec,
					  void *data)
{
	struct rtd129x_crt_clk *crt = data;
	unsigned int idx = spec->args[0];

	if (idx >= crt->num)
		return ERR_PTR(-EINVAL);

	return crt->hws[idx];
}

static int rtd129x_crt_clk_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct rtd129x_crt_clk *crt;
	struct resource *res;
	unsigned int i;

	crt = devm_kzalloc(dev, sizeof(*crt), GFP_KERNEL);
	if (!crt)
		return -ENOMEM;

	crt->base = devm_platform_get_and_ioremap_resource(pdev, 0, &res);
	if (IS_ERR(crt->base))
		return PTR_ERR(crt->base);

	crt->num = resource_size(res) / 4 * 32;
	crt->hws = devm_kcalloc(dev, crt->num, sizeof(*crt->hws), GFP_KERNEL);
	if (!crt->hws)
		return -ENOMEM;

	spin_lock_init(&crt->lock);

	for (i = 0; i < crt->num; i++) {
		/* e.g. 9800000c.clock-controller:4 */
		const char *name = devm_kasprintf(dev, GFP_KERNEL, "%s:%u",
						  dev_name(dev), i);
		if (!name)
			return -ENOMEM;

		crt->hws[i] = devm_clk_hw_register_gate(dev, name, NULL,
							CLK_IGNORE_UNUSED,
							crt->base + (i / 32) * 4,
							i % 32, 0, &crt->lock);
		if (IS_ERR(crt->hws[i]))
			return PTR_ERR(crt->hws[i]);
	}

	return devm_of_clk_add_hw_provider(dev, rtd129x_crt_clk_get, crt);
}

static const struct of_device_id rtd129x_crt_clk_match[] = {
	{ .compatible = "realtek,rtd1295-crt-clk" },
	{ .compatible = "realtek,rtd1295-iso-clk" },
	{ }
};

static struct platform_driver rtd129x_crt_clk_driver = {
	.probe = rtd129x_crt_clk_probe,
	.driver = {
		.name = "rtd129x-crt-clk",
		.of_match_table = rtd129x_crt_clk_match,
	},
};

extern const u8 ve_dtbo[], ve_dtbo_end[];
static int ovcs_id;

static int __init rtd1295_ve_init(void)
{
	struct device_node *rst;
	u32 ph = 0;
	int ret;

	if (!of_machine_is_compatible("realtek,rtd1295"))
		return -ENODEV;
	/* the overlay names the reset controller by number: refuse if this tree differs */
	rst = of_find_node_by_path("/soc@0/bus@98000000/syscon@0/reset-controller@0");
	if (rst)
		of_property_read_u32(rst, "phandle", &ph);
	of_node_put(rst);
	if (ph != 0x14) {
		pr_err("rtd1295-ve: reset-controller@0 has phandle %#x, expected 0x14\n", ph);
		return -ENODEV;
	}
	ret = platform_driver_register(&rtd129x_crt_clk_driver);
	if (ret)
		return ret;
	ret = of_overlay_fdt_apply(ve_dtbo, ve_dtbo_end - ve_dtbo, &ovcs_id, NULL);
	if (ret) {
		pr_err("rtd1295-ve: overlay: %d\n", ret);
		of_overlay_remove(&ovcs_id);
		platform_driver_unregister(&rtd129x_crt_clk_driver);
	}
	return ret;
}

static void __exit rtd1295_ve_exit(void)
{
	of_overlay_remove(&ovcs_id);
	platform_driver_unregister(&rtd129x_crt_clk_driver);
}
module_init(rtd1295_ve_init);
module_exit(rtd1295_ve_exit);
MODULE_DESCRIPTION("RTD1295 VE1 (CODA980) device node and clock gate for WD My Cloud Home");
MODULE_LICENSE("GPL");
