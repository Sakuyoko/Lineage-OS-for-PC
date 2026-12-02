/* Host test entry for the kernel driver (+ optional PCI ID) -> Vulkan driver table of vulkan_pc.c. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "driver_map.h"

int main(int argc, char **argv)
{
	const char *lib = NULL;
	if (argc == 2) {
		lib = vulkan_driver_for(argv[1]);
	} else if (argc == 3) {
		uint16_t pci = (uint16_t)strtoul(argv[2], NULL, 0);
		lib = vulkan_driver_for_pci(argv[1], pci);
	}
	puts(lib ? lib : "");
	return 0;
}
