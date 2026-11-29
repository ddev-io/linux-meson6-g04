/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Meson6 G04 secondary CPU boot, using the SRAM mailbox and wakeup
 * sequence from the Amlogic 3.0.101 board kernel.
 */
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/smp.h>
#include <asm/barrier.h>
#include <asm/cacheflush.h>
#include <asm/smp_plat.h>
#include <asm/smp_scu.h>

#define G04_SCU_PHYS		0xc4300000
#define G04_CPU_MAILBOX_PHYS	0xd901ff80
#define G04_CPU_CONTROL		0
#define G04_CPU1_BOOT_ADDR	4

static void __iomem *g04_cpu_mailbox;

static void __init g04_smp_prepare_cpus(unsigned int max_cpus)
{
	void __iomem *scu;

	scu = ioremap(G04_SCU_PHYS, 0x100);
	if (!scu) {
		pr_err("meson6-g04: cannot map SCU\n");
		return;
	}

	scu_enable(scu);
	iounmap(scu);

	g04_cpu_mailbox = ioremap(G04_CPU_MAILBOX_PHYS, 8);
	if (!g04_cpu_mailbox)
		pr_err("meson6-g04: cannot map CPU1 boot mailbox\n");
}

static int g04_boot_secondary(unsigned int cpu, struct task_struct *idle)
{
	if (!g04_cpu_mailbox)
		return -ENODEV;
	if (cpu_logical_map(cpu) != 0x201)
		return -EINVAL;

	/* ARM's __cpu_up publishes the bootstrap state before calling us. */
	writel(virt_to_phys(secondary_startup),
	       g04_cpu_mailbox + G04_CPU1_BOOT_ADDR);
	writel(BIT(0) | BIT(1), g04_cpu_mailbox + G04_CPU_CONTROL);
	dsb(sy);
	sev();
	arch_send_wakeup_ipi_mask(cpumask_of(cpu));
	return 0;
}

#ifdef CONFIG_HOTPLUG_CPU
static int g04_cpu_disable(unsigned int cpu)
{
	return cpu == 1 && g04_cpu_mailbox ? 0 : -EPERM;
}

static void g04_cpu_die(unsigned int cpu)
{
	/* The vendor hotplug path parks CPU1 until CPU0 sets the mailbox. */
	writel(0, g04_cpu_mailbox + G04_CPU_CONTROL);
	flush_cache_all();
	dsb(sy);
	while ((readl(g04_cpu_mailbox + G04_CPU_CONTROL) & 3) != 3)
		asm volatile("wfi" : : : "memory");
}

static int g04_cpu_kill(unsigned int cpu)
{
	unsigned int retry;

	/* Wait for CPU1 to publish the parked state before APPF powers down. */
	for (retry = 0; retry < 1000; retry++) {
		if (!(readl(g04_cpu_mailbox + G04_CPU_CONTROL) & BIT(1)))
			return 1;
		udelay(10);
	}
	return 0;
}
#endif

static struct smp_operations g04_smp_ops __initdata = {
	.smp_prepare_cpus = g04_smp_prepare_cpus,
	.smp_boot_secondary = g04_boot_secondary,
#ifdef CONFIG_HOTPLUG_CPU
	.cpu_disable = g04_cpu_disable,
	.cpu_die = g04_cpu_die,
	.cpu_kill = g04_cpu_kill,
#endif
};
CPU_METHOD_OF_DECLARE(meson6_g04, "ddev-io,meson6-g04-smp", &g04_smp_ops);
