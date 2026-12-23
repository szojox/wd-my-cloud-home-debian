// SPDX-License-Identifier: GPL-2.0
/* adds the JPEG codec node next to the ones rtd1295-ve brought in */
#include <linux/module.h>
#include <linux/of.h>
#include <linux/slab.h>
extern const u8 jpu_dtbo[], jpu_dtbo_end[];
static int ovcs_id;
static int __init rtd1295_jpu_init(void)
{
	struct device_node *n = of_find_node_by_path("/soc@0/bus@98000000/syscon@0/reset-controller@4");
	size_t len = jpu_dtbo_end - jpu_dtbo, i;
	u32 ph = 0, clk = 0, hit = 0;
	u8 *b;
	int ret;

	if (n)
		of_property_read_u32(n, "phandle", &ph);
	of_node_put(n);
	n = of_find_node_by_path("/soc@0/bus@98000000/clock-controller@c");
	if (n)
		clk = n->phandle;
	of_node_put(n);
	if (!ph || !clk) {
		pr_err("rtd1295-jpu-dt: reset %#x or clock %#x node is missing (is rtd1295-ve loaded?)\n", ph, clk);
		return -ENODEV;
	}
	b = kmemdup(jpu_dtbo, len, GFP_KERNEL);
	if (!b)
		return -ENOMEM;
	for (i = 0; i + 4 <= len; i += 4)
		if (*(__be32 *)(b + i) == cpu_to_be32(0xdeadbe01)) {
			*(__be32 *)(b + i) = cpu_to_be32(clk);
			hit++;
		} else if (*(__be32 *)(b + i) == cpu_to_be32(0xdeadbe02)) {
			*(__be32 *)(b + i) = cpu_to_be32(ph);
			hit++;
		}
	ret = hit == 2 ? of_overlay_fdt_apply(b, len, &ovcs_id, NULL) : -EINVAL;
	if (ret) {
		pr_err("rtd1295-jpu-dt: overlay: %d\n", ret);
		if (hit == 2)
			of_overlay_remove(&ovcs_id);
	}
	kfree(b);
	return ret;
}
static void __exit rtd1295_jpu_exit(void) { of_overlay_remove(&ovcs_id); }
module_init(rtd1295_jpu_init);
module_exit(rtd1295_jpu_exit);
MODULE_DESCRIPTION("RTD1295 JPEG codec device node for WD My Cloud Home");
MODULE_LICENSE("GPL");
