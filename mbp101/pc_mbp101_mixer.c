/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * pc-mbp101-mixer: Self-contained ALSA control unmuter for MacBookPro10,1
 * (Cirrus Logic CS4206, HDA:10134206,106b2800) and generic HD-Audio cards.
 *
 * Uses Linux's <sound/asound.h> ioctls directly without linking libtinyalsa.so
 * so a static binary inside addons/00-mbp101.img keeps working across any
 * official upstream Android OTA update.
 *
 * Critically unmutes and raises "Front Speaker" and "Surround Speaker" (used
 * by CS4206 on MacBookPro10,1 for the stereo speakers and bass transducers),
 * which stock pc-mixer omitted.
 */

#include <errno.h>
#include <fcntl.h>
#include <sound/asound.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static const char *const PLAYBACK_CONTROLS[] = {
	"Master",
	"Speaker",
	"Front Speaker",
	"Surround Speaker",
	"Bass Speaker",
	"Headphone",
	"PCM",
	"Front",
	"Line Out",
};

static const char *const CAPTURE_PREFIXES[] = {
	"",
	"Mic ",
	"Internal Mic ",
	"Headset Mic ",
};

static int set_ctl_by_name(int fd, const char *name, int use_max)
{
	struct snd_ctl_elem_info info;
	struct snd_ctl_elem_value val;

	memset(&info, 0, sizeof(info));
	info.id.iface = SNDRV_CTL_ELEM_IFACE_MIXER;
	snprintf((char *)info.id.name, sizeof(info.id.name), "%s", name);
	if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, &info) < 0)
		return -1;

	memset(&val, 0, sizeof(val));
	val.id = info.id;
	if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_READ, &val) < 0)
		return -1;

	long target = 1;
	if (info.type == SNDRV_CTL_ELEM_TYPE_BOOLEAN) {
		target = 1;
	} else if (info.type == SNDRV_CTL_ELEM_TYPE_INTEGER) {
		target = use_max ? info.value.integer.max : 1;
	} else {
		return 0;
	}

	unsigned int count = info.count;
	if (count > 128)
		count = 128;
	for (unsigned int i = 0; i < count; i++)
		val.value.integer.value[i] = target;

	if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_WRITE, &val) < 0)
		return -1;

	printf("%s = %ld\n", name, target);
	return 0;
}

int main(int argc, char **argv)
{
	unsigned int card = argc > 1 ? (unsigned int)atoi(argv[1]) : 0;
	const char *dev_root = getenv("MBP_SND_DEV_DIR");
	char path[128], ctl_name[64];

	if (!dev_root || !*dev_root)
		dev_root = "/dev/snd";
	snprintf(path, sizeof(path), "%s/controlC%u", dev_root, card);

	int fd = open(path, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "pc-mbp101-mixer: cannot open %s: %s\n", path, strerror(errno));
		return 1;
	}

	for (size_t i = 0; i < sizeof(PLAYBACK_CONTROLS) / sizeof(PLAYBACK_CONTROLS[0]); i++) {
		snprintf(ctl_name, sizeof(ctl_name), "%s Playback Switch", PLAYBACK_CONTROLS[i]);
		(void)set_ctl_by_name(fd, ctl_name, 0);
		snprintf(ctl_name, sizeof(ctl_name), "%s Playback Volume", PLAYBACK_CONTROLS[i]);
		(void)set_ctl_by_name(fd, ctl_name, 1);
	}

	for (size_t i = 0; i < sizeof(CAPTURE_PREFIXES) / sizeof(CAPTURE_PREFIXES[0]); i++) {
		snprintf(ctl_name, sizeof(ctl_name), "%sCapture Switch", CAPTURE_PREFIXES[i]);
		(void)set_ctl_by_name(fd, ctl_name, 0);
		snprintf(ctl_name, sizeof(ctl_name), "%sCapture Volume", CAPTURE_PREFIXES[i]);
		(void)set_ctl_by_name(fd, ctl_name, 1);
	}
	(void)set_ctl_by_name(fd, "Dmic0 Capture Switch", 0);

	close(fd);
	return 0;
}
