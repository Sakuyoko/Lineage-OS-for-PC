/*
 * vulkan.pc.so: the Vulkan HAL the loader finds through ro.hardware=pc. It asks the render nodes which
 * DRM kernel driver runs the GPU (every app may open /dev/dri/renderD*) and forwards to the matching
 * Mesa driver; with none, open() fails and apps fall back to OpenGL ES.
 */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <hardware/hardware.h>
#include <hardware/hwvulkan.h>
#include <log/log.h>
#include <xf86drm.h>

#include "driver_map.h"

#ifdef __LP64__
#define HW_DIR "/vendor/lib64/hw/"
#else
#define HW_DIR "/vendor/lib/hw/"
#endif

static const hwvulkan_module_t *real_module;

static int open_driver(const hw_module_t *module, const char *id, hw_device_t **device)
{
	(void)module;
	if (!real_module)
		return -ENODEV;
	return real_module->common.methods->open(&real_module->common, id, device);
}

static hw_module_methods_t dispatch_methods = { .open = open_driver };

__attribute__((visibility("default"))) hwvulkan_module_t HAL_MODULE_INFO_SYM = {
	.common = {
		.tag = HARDWARE_MODULE_TAG,
		.module_api_version = HWVULKAN_MODULE_API_VERSION_0_1,
		.hal_api_version = HARDWARE_HAL_API_VERSION,
		.id = HWVULKAN_HARDWARE_MODULE_ID,
		.name = "PC Vulkan dispatcher",
		.author = "LineageOS for PCs",
		.methods = &dispatch_methods,
	},
};

static uint16_t read_render_pci_device(int minor)
{
	char sysfs_path[80], buf[32];
	snprintf(sysfs_path, sizeof sysfs_path, "/sys/class/drm/renderD%d/device/device", minor);
	int fd = open(sysfs_path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return 0;
	ssize_t n = read(fd, buf, sizeof buf - 1);
	close(fd);
	if (n <= 0)
		return 0;
	buf[n] = '\0';
	unsigned long id = strtoul(buf, NULL, 0);
	return (uint16_t)(id & 0xffffu);
}

static const char *find_driver(void)
{
	for (int minor = 128; minor < 136; minor++) {
		char node[32];
		snprintf(node, sizeof node, "/dev/dri/renderD%d", minor);
		int fd = open(node, O_RDWR | O_CLOEXEC);
		if (fd < 0)
			continue;
		drmVersionPtr version = drmGetVersion(fd);
		uint16_t pci_dev = read_render_pci_device(minor);
		const char *lib = version ? vulkan_driver_for_pci(version->name, pci_dev) : NULL;
		drmFreeVersion(version);
		close(fd);
		if (lib)
			return lib;
	}
	return NULL;
}

__attribute__((constructor)) static void load_driver(void)
{
	const char *lib = find_driver();
	if (!lib) {
		ALOGW("no GPU with a Vulkan driver");
		return;
	}
	char path[64];
	snprintf(path, sizeof path, HW_DIR "%s", lib);
	void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
	real_module = handle ? dlsym(handle, HAL_MODULE_INFO_SYM_AS_STR) : NULL;
	if (!real_module)
		ALOGE("cannot load %s: %s", path, dlerror());
}
