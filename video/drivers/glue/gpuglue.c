// SPDX-License-Identifier: GPL-2.0
/*
 * Mali-T820 of the Realtek RTD1295 for the panfrost driver: starts the GPU's PLL, wakes its memory and adds the device
 * node next to the ones rtd1295-ve brought in. The clock gate and the reset are left to panfrost.
 *
 * The PLL and memory sequence follows Realtek's GPL kernel (clk-pll.h, pwrctrl-pd-sram.c, mali_kbase_config_kylin.c).
 * The supply (gpudvs, 1.0 V) is always on on this board.
 */
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/slab.h>

#define CRT_BASE	0x98000000
#define PLL_GPU_POW	0x1c4
#define SRAM_GPU_PWR4	0x3a4
#define SRAM_GPU_INT	0x3ac
#define PLL_GPU_SSC	0x5a0
#define PLL_GPU_NF	0x5a4
#define PLL_GPU_RDY	0x5bc

extern const u8 gpu_dtbo[], gpu_dtbo_end[];
static int ovcs_id;
static void __iomem *crt;
static unsigned int mhz = 460;
module_param(mhz, uint, 0444);
MODULE_PARM_DESC(mhz, "GPU clock in MHz: 300 to 520 in steps of 20 (default 460, as the boot loader sets it)");

/* rate = 27 MHz * (n + 3 + f / 2048), the formula behind the vendor's table */
static u32 pll_nf(unsigned int m)
{
	u32 x = m * 2048 / 27 - 3 * 2048;

	return (x >> 11) << 11 | (x & 0x7ff);
}

static int gpu_power_on(void)
{
	u32 v;
	int ret;

	writel((readl(crt + PLL_GPU_SSC) & ~7) | 4, crt + PLL_GPU_SSC);
	writel(pll_nf(mhz), crt + PLL_GPU_NF);
	writel(7, crt + PLL_GPU_POW);
	writel((readl(crt + PLL_GPU_SSC) & ~7) | 5, crt + PLL_GPU_SSC);
	usleep_range(800, 1000);
	ret = readl_poll_timeout(crt + PLL_GPU_RDY, v, v & BIT(20), 10, 20000);
	if (ret) {
		pr_err("rtd1295-gpu: the PLL does not lock (%#x)\n", v);
		return ret;
	}
	writel(3, crt + PLL_GPU_POW);
	udelay(200);

	/* on means bit 0 clear; the block raises bit 2 only when something changed */
	writel(0x300, crt + SRAM_GPU_PWR4);
	readl_poll_timeout(crt + SRAM_GPU_INT, v, v == 4, 1, 500);
	writel(4, crt + SRAM_GPU_INT);
	return 0;
}

static void gpu_power_off(void)
{
	writel(4, crt + PLL_GPU_POW);
}

static int __init rtd1295_gpu_init(void)
{
	size_t len = gpu_dtbo_end - gpu_dtbo, i;
	u32 ph = 0, clk = 0, hit = 0;
	struct device_node *n;
	u8 *b;
	int ret;

	if (!of_machine_is_compatible("realtek,rtd1295"))
		return -ENODEV;
	if (mhz < 300 || mhz > 520 || mhz % 20)
		return -EINVAL;
	n = of_find_node_by_path("/soc@0/bus@98000000/syscon@0/reset-controller@0");
	if (n)
		of_property_read_u32(n, "phandle", &ph);
	of_node_put(n);
	n = of_find_node_by_path("/soc@0/bus@98000000/clock-controller@c");
	if (n)
		clk = n->phandle;
	of_node_put(n);
	if (ph != 0x14 || !clk) {
		pr_err("rtd1295-gpu: reset %#x or clock %#x node not as expected (is rtd1295-ve loaded?)\n", ph, clk);
		return -ENODEV;
	}
	b = kmemdup(gpu_dtbo, len, GFP_KERNEL);
	if (!b)
		return -ENOMEM;
	for (i = 0; i + 4 <= len; i += 4)
		if (*(__be32 *)(b + i) == cpu_to_be32(0xdeadbe01)) {
			*(__be32 *)(b + i) = cpu_to_be32(clk);
			hit++;
		}
	ret = -EINVAL;
	if (hit != 1)
		goto free;
	ret = -ENOMEM;
	crt = ioremap(CRT_BASE, 0x1000);
	if (!crt)
		goto free;
	ret = gpu_power_on();
	if (ret)
		goto off;
	ret = of_overlay_fdt_apply(b, len, &ovcs_id, NULL);
	if (!ret) {
		pr_info("rtd1295-gpu: Mali clock %u MHz\n", mhz);
		goto free;
	}
	pr_err("rtd1295-gpu: overlay: %d\n", ret);
	of_overlay_remove(&ovcs_id);
off:
	gpu_power_off();
	iounmap(crt);
free:
	kfree(b);
	return ret;
}

static void __exit rtd1295_gpu_exit(void)
{
	of_overlay_remove(&ovcs_id);
	gpu_power_off();
	iounmap(crt);
}
module_init(rtd1295_gpu_init);
module_exit(rtd1295_gpu_exit);
MODULE_DESCRIPTION("RTD1295 Mali-T820 device node, PLL and memory power for WD My Cloud Home");
MODULE_LICENSE("GPL");
