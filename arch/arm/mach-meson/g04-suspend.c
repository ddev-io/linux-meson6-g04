/* SPDX-License-Identifier: GPL-2.0-only */
/* Meson6 G04 APPF suspend ABI from the Amlogic board kernel. */
#include <linux/bitops.h>
#include <linux/cpu_pm.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/memblock.h>
#include <linux/moduleparam.h>
#include <linux/of_fdt.h>
#include <linux/sizes.h>
#include <linux/suspend.h>
#include <asm/cacheflush.h>
#include <asm/mach/map.h>

#define G04_APPF_BASE		0x9ff00000
#define G04_APPF_ENTRY_OFFSET	0x4400
#define G04_RTC_STATUS		0xda004344
#define G04_AO_WAKE_REASON	0xc8100008
#define G04_RTC_POWER_RELEASED	BIT(2)
#define G04_RTC_ALARM_PENDING	BIT(12)
#define G04_RTC_PENDING_MASK	GENMASK(15, 12)
#define G04_WAKE_ALARM		0x12345678

#define APPF_INITIALIZE		0
#define APPF_POWER_DOWN_CPU	1
#define APPF_SAVE_PMU		BIT(0)
#define APPF_SAVE_VFP		BIT(2)
#define APPF_SAVE_L2		BIT(4)

static int (*g04_appf_call)(unsigned int id, unsigned int cpu_state,
			   unsigned int cluster_state, unsigned int flags);
static void __iomem *g04_rtc_status;
static void __iomem *g04_wake_reason;
static bool appf_initialized;
static bool allow_mem;

/* Enable physical suspend explicitly for the first hardware tests. */
module_param_named(enable, allow_mem, bool, 0644);

void __init meson6_g04_map_suspend_firmware(void)
{
	struct memblock_region *region;
	struct map_desc appf_map = {
		.virtual = (unsigned long)phys_to_virt(G04_APPF_BASE),
		.pfn = __phys_to_pfn(G04_APPF_BASE),
		.length = SZ_1M,
		.type = MT_MEMORY_RWX_NONCACHED,
	};

	/* ARM calls map_io before the device tree has been unflattened. */
	if (!of_flat_dt_is_compatible(of_get_flat_dt_root(), "ddev-io,meson6-g04"))
		return;
	for_each_memblock(memory, region) {
		if (region->base < G04_APPF_BASE + SZ_1M &&
		    region->base + region->size > G04_APPF_BASE) {
			pr_warn("meson6-g04: APPF window overlaps Linux RAM\n");
			return;
		}
	}
	iotable_init(&appf_map, 1);
	g04_appf_call = (void *)(appf_map.virtual + G04_APPF_ENTRY_OFFSET);
}

static int g04_suspend_begin(suspend_state_t state)
{
	if (!READ_ONCE(allow_mem))
		return -EAGAIN;
	if (!(readl(g04_rtc_status) & G04_RTC_POWER_RELEASED))
		return -EBUSY;
	return 0;
}

static int g04_suspend_enter(suspend_state_t state)
{
	u32 rtc;
	int ret;

	if (!appf_initialized) {
		flush_cache_all();
		ret = g04_appf_call(APPF_INITIALIZE, 0, 0, 0);
		if (ret)
			return -EIO;
		appf_initialized = true;
	}

	ret = cpu_pm_enter();
	if (ret)
		return ret;
	ret = cpu_cluster_pm_enter();
	if (ret) {
		cpu_pm_exit();
		return ret;
	}

	writel(0, g04_wake_reason);
	flush_cache_all();
	ret = g04_appf_call(APPF_POWER_DOWN_CPU, 0, 0,
			    APPF_SAVE_PMU | APPF_SAVE_VFP | APPF_SAVE_L2);
	cpu_cluster_pm_exit();
	cpu_pm_exit();

	rtc = readl(g04_rtc_status);
	if (rtc & G04_RTC_ALARM_PENDING)
		writel(G04_WAKE_ALARM, g04_wake_reason);
	writel(rtc | G04_RTC_PENDING_MASK, g04_rtc_status);
	pr_info("meson6-g04: APPF returned %d, wake reason %08x\n",
		ret, readl(g04_wake_reason));
	return ret ? -EIO : 0;
}

static const struct platform_suspend_ops g04_suspend_ops = {
	.valid = suspend_valid_only_mem,
	.begin = g04_suspend_begin,
	.enter = g04_suspend_enter,
};

static int __init meson6_g04_suspend_init(void)
{
	/* First four ARM instructions from the APPF entry in G04 U-Boot. */
	static const u32 entry[] = { 0xe92d5ff0, 0xe14f4000, 0xe52d4004, 0xf1020001 };
	const u32 *firmware = (const u32 *)g04_appf_call;
	unsigned int i;

	if (!g04_appf_call)
		return 0;
	for (i = 0; i < ARRAY_SIZE(entry); i++) {
		if (READ_ONCE(firmware[i]) != entry[i]) {
			pr_warn("meson6-g04: APPF signature mismatch, suspend unavailable\n");
			return -ENODEV;
		}
	}

	g04_rtc_status = ioremap(G04_RTC_STATUS, 4);
	if (!g04_rtc_status)
		return -ENOMEM;
	g04_wake_reason = ioremap(G04_AO_WAKE_REASON, 4);
	if (!g04_wake_reason) {
		iounmap(g04_rtc_status);
		return -ENOMEM;
	}
	suspend_set_ops(&g04_suspend_ops);
	pr_info("meson6-g04: registered APPF suspend (enabled=%d)\n", allow_mem);
	return 0;
}
late_initcall(meson6_g04_suspend_init);
