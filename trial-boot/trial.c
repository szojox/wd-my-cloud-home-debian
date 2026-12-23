// SPDX-License-Identifier: GPL-2.0
/*
 * Trial boot helper: lets a spin-table arm64 kernel kexec into another one.
 * Adds cpu_die to the spin-table cpu ops: a CPU taken down is parked at EL2, MMU off, in a loop in reserved memory
 * that polls the release address exactly like the boot loader did. Last reboot notifier starts the RTD1295 watchdog.
 */
#include <linux/module.h>
#include <linux/kprobes.h>
#include <linux/reboot.h>
#include <linux/vmalloc.h>
#include <linux/uaccess.h>
#include <linux/io.h>
#include <asm/cpu_ops.h>
#include <asm/cacheflush.h>
#include <asm/virt.h>

static ulong ops, park, release, wdt; static uint wdts = 100;
module_param(ops, ulong, 0444); module_param(park, ulong, 0444); module_param(release, ulong, 0444); module_param(wdt, ulong, 0444); module_param(wdts, uint, 0444);

static ulong scan, scanend; module_param(scan, ulong, 0444); module_param(scanend, ulong, 0444);
static struct cpu_operations my_ops;
static void __iomem *w;

extern const u32 loop_start[], loop_end[], loop_rel[];
asm(".pushsection .rodata\n .balign 8\n .global loop_start, loop_end, loop_rel\n"
    "loop_start: msr daifset, #0xf\n ldr x2, 9f\n"
    "1: wfe\n ldr w1, [x2]\n cbz w1, 1b\n dsb sy\n ic iallu\n dsb sy\n isb\n"
    " mov x0, xzr\n mov x2, xzr\n mov x3, xzr\n br x1\n .balign 8\n"
    "loop_rel: 9: .quad 0\nloop_end:\n .popsection\n");

static int my_disable(unsigned int cpu) { return 0; }
static void my_die(unsigned int cpu)
{
	register ulong x0 asm("x0") = HVC_SOFT_RESTART, x1 asm("x1") = park, x2 asm("x2") = 0, x3 asm("x3") = 0, x4 asm("x4") = 0;

	asm volatile("dsb sy\n isb\n hvc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4) : : "memory");
}

static int last(struct notifier_block *nb, unsigned long a, void *d)
{
	if (w && a == SYS_RESTART && d && !strcmp(d, "kexec reboot")) {
		writel(wdts * 27000000u, w + 0xc);
		writel(1, w + 0x4);
		writel((readl(w) & ~0xffu) | 0xff, w);
	}
	return NOTIFY_DONE;
}
static struct notifier_block nb = { .notifier_call = last, .priority = INT_MIN };

static void flush_poc(ulong a, ulong e)
{
	for (a &= ~63ul; a < e; a += 64) asm volatile("dc civac, %0" : : "r"(a) : "memory");
	dsb(sy);
}

static void *alias(phys_addr_t pa, pgprot_t p)
{
	struct page *pg = pfn_to_page(PHYS_PFN(pa));
	void *v = vmap(&pg, 1, VM_MAP, p);

	return v ? v + offset_in_page(pa) : NULL;
}

static int __init trial_init(void)
{
	const struct cpu_operations *o, **tab = (void *)ops; char name[12] = ""; ulong n = (ulong)loop_end - (ulong)loop_start, i; void *v; void __iomem *r;

	if (scan) { /* only report which reserved pages are not empty */
		ulong a, s = 0;

		for (a = scan; a <= scanend; a += PAGE_SIZE) {
			bool u = a < scanend && (!PageReserved(pfn_to_page(PHYS_PFN(a))) || memchr_inv(phys_to_virt(a), 0, PAGE_SIZE));

			if (u && !s) { s = a; pr_info("trial: used %lx: %*ph\n", a, 32, phys_to_virt(a)); }
			if (!u && s) { pr_info("trial: used %lx-%lx\n", s, a); s = 0; }
		}
		return -EAGAIN;
	}
	if (!ops || !park || !release || copy_from_kernel_nofault(&o, &tab[1], 8) || copy_from_kernel_nofault(&my_ops, o, sizeof(my_ops)) ||
	    copy_from_kernel_nofault(name, my_ops.name, sizeof(name) - 1) || strcmp(name, "spin-table")) {
		pr_err("trial: cpu_ops not found (%s)\n", name); return -EINVAL;
	}
	/* parking page: reserved memory, must be unused */
	if (!PageReserved(pfn_to_page(PHYS_PFN(park)))) { pr_err("trial: park page not reserved\n"); return -EINVAL; }
	v = phys_to_virt(park);
	if (memchr_inv(v, 0, PAGE_SIZE)) { pr_err("trial: park page not empty\n"); return -EBUSY; }
	memcpy(v, loop_start, n);
	*(u64 *)(v + ((ulong)loop_rel - (ulong)loop_start)) = release;
	flush_poc((ulong)v, (ulong)v + PAGE_SIZE);
	/* release cell back to "wait" */
	if (pfn_is_map_memory(PHYS_PFN(release))) {
		v = phys_to_virt(release); pr_info("trial: release cell was %llx\n", *(u64 *)v); *(u64 *)v = 0; flush_poc((ulong)v, (ulong)v + 8);
	} else {
		r = ioremap(release, 4); if (!r) return -ENOMEM;
		i = readl(r); writel(0, r); pr_info("trial: release register was %lx, now %x\n", i, readl(r)); iounmap(r);
	}
	if (wdt) { w = ioremap(wdt, 16); if (!w) return -ENOMEM; pr_info("trial: wdt %x %x %x %x\n", readl(w), readl(w + 4), readl(w + 8), readl(w + 12)); }
	my_ops.cpu_disable = my_disable; my_ops.cpu_die = my_die; my_ops.cpu_kill = NULL;
	for (i = 0; i < num_possible_cpus(); i++) {
		const struct cpu_operations **a = alias(__pa_symbol(&tab[i]), PAGE_KERNEL);

		if (!a) return -ENOMEM;
		if (tab[i]) WRITE_ONCE(*a, &my_ops);
		vunmap((void *)((ulong)a & PAGE_MASK));
	}
	register_reboot_notifier(&nb);
	pr_info("trial: ready, loop %lu B at %lx\n", n, park);
	return 0;
}
module_init(trial_init);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("spin-table kexec trial helper");
