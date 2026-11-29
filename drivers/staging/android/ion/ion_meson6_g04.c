/*
 * Standard ION system heap for the Meson6 G04.
 *
 * This file is licensed under the GNU General Public License version 2.
 */

#include <linux/err.h>
#include <linux/init.h>
#include <linux/of.h>
#include <linux/printk.h>

#include "ion.h"
#include "ion_priv.h"

static int __init ion_meson6_g04_init(void)
{
	struct ion_platform_heap data = {
		.id = ION_HEAP_TYPE_SYSTEM,
		.type = ION_HEAP_TYPE_SYSTEM,
		.name = "system",
	};
	struct ion_device *device;
	struct ion_heap *heap;

	if (!of_machine_is_compatible("ddev-io,meson6-g04"))
		return 0;

	heap = ion_heap_create(&data);
	if (IS_ERR(heap))
		return PTR_ERR(heap);

	device = ion_device_create(NULL);
	if (IS_ERR(device)) {
		ion_heap_destroy(heap);
		return PTR_ERR(device);
	}

	ion_device_add_heap(device, heap);
	pr_info("meson6-g04: registered ION system heap\n");
	return 0;
}
device_initcall(ion_meson6_g04_init);
