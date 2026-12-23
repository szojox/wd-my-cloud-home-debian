/* SPDX-License-Identifier: GPL-2.0-only */
/* Clock, reset and interrupt of a small RTD1295 block, for drivers that have no node in the device tree */
#ifndef RTD1295_BLOCK_H
#define RTD1295_BLOCK_H
#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/of_irq.h>

#define CRT_RST1	0x98000000
#define CRT_RST4	0x98000050
#define ISO_RST		0x98007088
#define ISO_CLK		0x9800708c

/* sets the missing bits of a clock or reset register (1 = clock runs, 1 = out of reset); does not write when all are set */
static inline int __maybe_unused rtd_set_bits(phys_addr_t reg, u32 bits)
{
	void __iomem *p = ioremap(reg, 4);
	u32 v;

	if (!p)
		return -ENOMEM;
	v = readl(p);
	if ((v & bits) != bits)
		writel(v | bits, p);
	iounmap(p);
	return 0;
}

/* gate n of CLK_EN1/CLK_EN2: goes through the clock provider of rtd1295-ve, because the video drivers switch the same registers */
static inline struct clk * __maybe_unused rtd_clock(unsigned int n)
{
	struct of_phandle_args a = { .args_count = 1, .args = { n } };
	struct clk *c;

	a.np = of_find_node_by_path("/soc@0/bus@98000000/clock-controller@c");
	if (!a.np)
		return ERR_PTR(-ENODEV);
	c = of_clk_get_from_provider(&a);
	of_node_put(a.np);
	return c;
}

/* interrupt n of the GIC (bank < 0), or bit n of the Realtek multiplexer (bank 0 = MISC, 1 = ISO); 0 = none */
static inline unsigned int __maybe_unused rtd_irq(int bank, unsigned int n)
{
	struct of_phandle_args a = { .args_count = 3, .args = { 0, n, 4 } };
	unsigned int irq;

	if (bank < 0) {
		a.np = of_find_compatible_node(NULL, NULL, "arm,gic-400");
	} else {
		a.np = of_find_compatible_node(NULL, NULL, "Realtek,rtk-irq-mux");
		a.args_count = 2;
		a.args[0] = bank;
		a.args[1] = n;
	}
	if (!a.np)
		return 0;
	irq = irq_create_of_mapping(&a);
	of_node_put(a.np);
	return irq;
}
#endif
