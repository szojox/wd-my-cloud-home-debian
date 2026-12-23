// SPDX-License-Identifier: GPL-2.0
/*
 * RTD1295: the SB2 bus bridge may still hold CPU writes to memory when a register write has already reached a device.
 * A device started that way can read stale commands: the SATA controller then transfers the wrong sector or uses the
 * wrong buffer. The vendor kernel flushes the bridge in every wmb() (CONFIG_RTK_RBUS_BARRIER); this kernel does not,
 * so flush it right before each SATA command is issued.
 */
#include <linux/io.h>
#include <linux/kprobes.h>
#include <linux/module.h>
#include <linux/of.h>

static bool on = true;
module_param(on, bool, 0644);
MODULE_PARM_DESC(on, "flush the bus bridge before every SATA command");
static unsigned long commands;
module_param(commands, ulong, 0444);
MODULE_PARM_DESC(commands, "SATA commands seen");

static void __iomem *sb2;

static int __kprobes before_issue(struct kprobe *p, struct pt_regs *regs)
{
	commands++;
	if (on) {
		dsb(st);
		writel_relaxed(0x1234, sb2);
		dsb(st);
	}
	return 0;
}

static struct kprobe issue = { .symbol_name = "ahci_qc_issue", .pre_handler = before_issue };

static int __init sync_init(void)
{
	int ret;

	if (!of_machine_is_compatible("realtek,rtd1295"))
		return -ENODEV;
	sb2 = ioremap(0x9801a020, 4);
	if (!sb2)
		return -ENOMEM;
	ret = register_kprobe(&issue);
	if (ret)
		iounmap(sb2);
	else
		pr_info("rtd1295-bus-sync: SATA commands wait for the bus bridge\n");
	return ret;
}

static void __exit sync_exit(void)
{
	unregister_kprobe(&issue);
	iounmap(sb2);
}

module_init(sync_init);
module_exit(sync_exit);
MODULE_DESCRIPTION("RTD1295 bus bridge flush for SATA");
MODULE_LICENSE("GPL");
