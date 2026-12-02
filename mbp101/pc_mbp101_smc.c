/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * pc-mbp101-smc: Apple SMC helper for Intel MacBooks (MacBookPro10,1).
 *
 * Reads and sets the persistent battery charge ceiling keys BCLM and BFCL
 * (20..100%) on Apple SMC ports 0x300..0x304 when the running kernel does
 * not expose /sys/class/power_supply/BAT0/charge_control_end_threshold
 * (for example, after an official upstream kernel OTA update), and converts
 * applesmc's ambient light reading into lux.
 *
 * Built with zero C++/VNDK shared-library dependencies so a static build
 * inside addons/00-mbp101.img remains ABI-stable across Android updates.
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/io.h>
#include <unistd.h>

#define APPLESMC_DATA_PORT 0x300
#define APPLESMC_CMD_PORT  0x304
#define APPLESMC_NR_PORTS  32

#define SMC_STATUS_AWAITING_DATA 0x01
#define SMC_STATUS_IB_CLOSED     0x02
#define SMC_STATUS_BUSY          0x04

#define APPLESMC_MIN_WAIT_US 8
#define APPLESMC_READ_CMD    0x10
#define APPLESMC_WRITE_CMD   0x11

static int read_line_trimmed(const char *path, char *buf, size_t cap)
{
	FILE *fp;
	size_t n;

	if (cap == 0)
		return -EINVAL;
	fp = fopen(path, "r");
	if (!fp)
		return -errno;
	if (!fgets(buf, (int)cap, fp)) {
		int err = ferror(fp) ? -errno : -ENODATA;
		fclose(fp);
		return err;
	}
	fclose(fp);
	n = strcspn(buf, "\r\n");
	buf[n] = '\0';
	return 0;
}

static int verify_apple_macbook(void)
{
	const char *dmi_dir = getenv("MBP_DMI_DIR");
	char path[256], vendor[128], product[128];
	int ret;

	if (!dmi_dir || !*dmi_dir)
		dmi_dir = "/sys/class/dmi/id";

	snprintf(path, sizeof(path), "%s/sys_vendor", dmi_dir);
	ret = read_line_trimmed(path, vendor, sizeof(vendor));
	if (ret)
		return ret;

	snprintf(path, sizeof(path), "%s/product_name", dmi_dir);
	ret = read_line_trimmed(path, product, sizeof(product));
	if (ret)
		return ret;

	if (strcmp(vendor, "Apple Inc.") != 0 || strncmp(product, "MacBook", 7) != 0) {
		fprintf(stderr, "pc-mbp101-smc: unsupported DMI hardware (%s / %s)\n",
			vendor, product);
		return -ENODEV;
	}
	return 0;
}

/* Optional file-backed mock SMC for non-root unit tests. */
static const char *mock_smc_path(void)
{
	const char *p = getenv("MBP_MOCK_SMC_FILE");
	return (p && *p) ? p : NULL;
}

static int mock_read_limits(uint8_t *bclm, uint8_t *bfcl)
{
	char line[128];
	unsigned int a = 100, b = 100;
	const char *path = mock_smc_path();

	if (read_line_trimmed(path, line, sizeof(line)) == 0) {
		if (sscanf(line, "BCLM=%u BFCL=%u", &a, &b) != 2) {
			a = 100;
			b = 100;
		}
	}
	*bclm = (uint8_t)a;
	*bfcl = (uint8_t)b;
	return 0;
}

static int mock_write_limits(uint8_t val)
{
	const char *path = mock_smc_path();
	FILE *fp = fopen(path, "w");
	if (!fp)
		return -errno;
	fprintf(fp, "BCLM=%u BFCL=%u\n", val, val);
	fclose(fp);
	return 0;
}

static int wait_status(uint8_t val, uint8_t mask)
{
	int us = APPLESMC_MIN_WAIT_US;

	for (int i = 0; i < 24; i++) {
		if ((inb(APPLESMC_CMD_PORT) & mask) == val)
			return 0;
		usleep((useconds_t)us);
		if (i > 9)
			us <<= 1;
	}
	return -EIO;
}

static int send_byte(uint8_t byte, uint16_t port)
{
	int ret = wait_status(0, SMC_STATUS_IB_CLOSED);
	if (ret)
		return ret;
	ret = wait_status(SMC_STATUS_BUSY, SMC_STATUS_BUSY);
	if (ret)
		return ret;
	outb(byte, port);
	return 0;
}

static int send_command(uint8_t cmd)
{
	int ret = wait_status(0, SMC_STATUS_IB_CLOSED);
	if (ret)
		return ret;
	outb(cmd, APPLESMC_CMD_PORT);
	return 0;
}

static int smc_sane(void)
{
	int ret = wait_status(0, SMC_STATUS_BUSY);
	if (!ret)
		return 0;
	ret = send_command(APPLESMC_READ_CMD);
	if (ret)
		return ret;
	return wait_status(0, SMC_STATUS_BUSY);
}

static int send_key(const char *key)
{
	for (int i = 0; i < 4; i++) {
		int ret = send_byte((uint8_t)key[i], APPLESMC_DATA_PORT);
		if (ret)
			return ret;
	}
	return 0;
}

static int smc_read_ui8(const char *key, uint8_t *value)
{
	int ret = smc_sane();
	if (ret)
		return ret;
	ret = send_command(APPLESMC_READ_CMD);
	if (ret)
		return ret;
	ret = send_key(key);
	if (ret)
		return ret;
	ret = send_byte(1, APPLESMC_DATA_PORT);
	if (ret)
		return ret;
	ret = wait_status(SMC_STATUS_AWAITING_DATA | SMC_STATUS_BUSY,
			  SMC_STATUS_AWAITING_DATA | SMC_STATUS_BUSY);
	if (ret)
		return ret;

	*value = inb(APPLESMC_DATA_PORT);
	for (int i = 0; i < 16; i++) {
		usleep(APPLESMC_MIN_WAIT_US);
		if (!(inb(APPLESMC_CMD_PORT) & SMC_STATUS_AWAITING_DATA))
			break;
		(void)inb(APPLESMC_DATA_PORT);
	}
	return wait_status(0, SMC_STATUS_BUSY);
}

static int smc_write_ui8(const char *key, uint8_t value)
{
	int ret = smc_sane();
	if (ret)
		return ret;
	ret = send_command(APPLESMC_WRITE_CMD);
	if (ret)
		return ret;
	ret = send_key(key);
	if (ret)
		return ret;
	ret = send_byte(1, APPLESMC_DATA_PORT);
	if (ret)
		return ret;
	ret = send_byte(value, APPLESMC_DATA_PORT);
	if (ret)
		return ret;
	return wait_status(0, SMC_STATUS_BUSY);
}

static int acquire_smc(void)
{
	int ret = verify_apple_macbook();
	if (ret)
		return ret;
	if (mock_smc_path())
		return 0;
	if (ioperm(APPLESMC_DATA_PORT, APPLESMC_NR_PORTS, 1) != 0) {
		int err = -errno;
		fprintf(stderr, "pc-mbp101-smc: ioperm failed: %s\n", strerror(errno));
		return err;
	}
	return 0;
}

static int cmd_read(void)
{
	uint8_t bclm = 0, bfcl = 0;
	int ret = acquire_smc();
	if (ret)
		return 1;
	if (mock_smc_path()) {
		if (mock_read_limits(&bclm, &bfcl) != 0)
			return 1;
	} else {
		if (smc_read_ui8("BCLM", &bclm) != 0)
			return 1;
		if (smc_read_ui8("BFCL", &bfcl) != 0)
			bfcl = bclm;
	}
	printf("BCLM=%u BFCL=%u\n", bclm, bfcl);
	return 0;
}

static int cmd_set(uint8_t pct)
{
	int ret = acquire_smc();
	if (ret)
		return 1;
	if (mock_smc_path()) {
		if (mock_write_limits(pct) != 0)
			return 1;
	} else {
		if (smc_write_ui8("BCLM", pct) != 0)
			return 1;
		/* BFCL is optional on some SMC revisions; ignore ENOENT/EIO if BCLM succeeded. */
		(void)smc_write_ui8("BFCL", pct);
	}
	return cmd_read();
}

static int cmd_light(const char *sysfs_light_path)
{
	char buf[64];
	int left = 0, right = 0;
	const char *path = sysfs_light_path ? sysfs_light_path : "/sys/devices/platform/applesmc.768/light";

	if (read_line_trimmed(path, buf, sizeof(buf)) != 0)
		return 1;
	if (sscanf(buf, "(%d,%d)", &left, &right) < 1)
		return 1;
	int raw = left > right ? left : right;
	if (raw < 0)
		raw = 0;
	/* Empirical Retina ALS scaling (~0..255 ticks -> ~0..1500 lux). */
	printf("%d\n", raw * 6);
	return 0;
}

static int parse_percent(const char *s)
{
	char *end = NULL;
	long v;

	errno = 0;
	v = strtol(s, &end, 10);
	if (errno || !end || *end != '\0')
		return -1;
	/* Android Settings sends 0 or 100 to disable limiting. */
	if (v == 0)
		return 100;
	if (v < 20 || v > 100)
		return -1;
	return (int)v;
}

int main(int argc, char **argv)
{
	if (argc == 2 && strcmp(argv[1], "read") == 0)
		return cmd_read();
	if (argc == 2 && strcmp(argv[1], "reset") == 0)
		return cmd_set(100);
	if (argc == 3 && strcmp(argv[1], "set") == 0) {
		int pct = parse_percent(argv[2]);
		if (pct < 0) {
			fprintf(stderr, "pc-mbp101-smc: expected percent 20..100 (or 0 to reset), got %s\n",
				argv[2]);
			return 2;
		}
		return cmd_set((uint8_t)pct);
	}
	if ((argc == 2 || argc == 3) && strcmp(argv[1], "light") == 0)
		return cmd_light(argc == 3 ? argv[2] : NULL);

	fprintf(stderr, "Usage: %s <read | set <20..100|0> | reset | light [PATH]>\n", argv[0]);
	return 2;
}
