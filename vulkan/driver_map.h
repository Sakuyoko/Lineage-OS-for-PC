/* DRM kernel driver (+ PCI device ID for pre-Skylake Intel Gen 7/7.5/8) -> Mesa Vulkan driver. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static const struct {
	const char *kernel;
	const char *vulkan;
} VULKAN_DRIVERS[] = {
	{ "amdgpu", "vulkan.radeon.so" },
	{ "i915", "vulkan.intel.so" },
	{ "xe", "vulkan.intel.so" },
	{ "virtio_gpu", "vulkan.virtio.so" },
};

/*
 * Intel Gen 7 (Ivy Bridge / Bay Trail), Gen 7.5 (Haswell) and Gen 8 (Broadwell / Cherryview)
 * were split out of Mesa's ANV (vulkan.intel.so, Skylake+) into HasVK (vulkan.intel_hasvk.so).
 * Includes MacBookPro10,1's Intel HD Graphics 4000 (0x0166).
 */
static inline int is_intel_hasvk_device(uint16_t pci_device)
{
	/* Ivy Bridge (0x0152..0x017a) */
	if ((pci_device & 0xfff0) == 0x0150 || (pci_device & 0xfff0) == 0x0160 ||
	    pci_device == 0x0172 || pci_device == 0x0176)
		return 1;
	/* Bay Trail (0x0f30..0x0f33, 0x0155, 0x0157) */
	if ((pci_device >= 0x0f30 && pci_device <= 0x0f33) ||
	    pci_device == 0x0155 || pci_device == 0x0157)
		return 1;
	/* Haswell (0x0402..0x042e, 0x0a02..0x0a2e, 0x0c02..0x0c2e, 0x0d02..0x0d2e) */
	if ((pci_device & 0xffc0) == 0x0400 || (pci_device & 0xffc0) == 0x0a00 ||
	    (pci_device & 0xffc0) == 0x0c00 || (pci_device & 0xffc0) == 0x0d00)
		return 1;
	/* Broadwell (0x1602..0x163e) & Cherryview / Braswell (0x22b0..0x22b3) */
	if ((pci_device & 0xffc0) == 0x1600 || (pci_device >= 0x22b0 && pci_device <= 0x22b3))
		return 1;
	return 0;
}

static inline const char *vulkan_driver_for_pci(const char *kernel_driver, uint16_t pci_device)
{
	if (!strcmp(kernel_driver, "i915") && pci_device != 0 && is_intel_hasvk_device(pci_device))
		return "vulkan.intel_hasvk.so";
	for (size_t i = 0; i < sizeof VULKAN_DRIVERS / sizeof *VULKAN_DRIVERS; i++)
		if (!strcmp(kernel_driver, VULKAN_DRIVERS[i].kernel))
			return VULKAN_DRIVERS[i].vulkan;
	return NULL;
}

static inline const char *vulkan_driver_for(const char *kernel_driver)
{
	return vulkan_driver_for_pci(kernel_driver, 0);
}
