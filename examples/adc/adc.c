// SPDX-License-Identifier: MIT
/*
 * adc: read every voltage channel of an Industrial I/O (IIO) ADC through
 * sysfs, raw and scaled to millivolts.
 *
 *   adc            every IIO device
 *   adc <N>        /sys/bus/iio/devices/iio:deviceN only
 *
 * Build: cc -O2 -Wall -o adc adc.c
 * On the SoCs here the ADC is the SoC's SAR ADC; which channels reach the
 * header (if any) is on https://gpio.hardware.libre.computer/
 */
#define _GNU_SOURCE  /* versionsort */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int read_str(const char *path, char *buf, size_t n)
{
	FILE *f = fopen(path, "r");
	if (!f)
		return -1;
	int ok = fgets(buf, n, f) != NULL;
	fclose(f);
	if (!ok)
		return -1;
	buf[strcspn(buf, "\n")] = 0;
	return 0;
}

static void device(const char *dir)
{
	char path[512], name[64] = "?", scale_s[64];
	snprintf(path, sizeof(path), "%s/name", dir);
	read_str(path, name, sizeof(name));
	/* a device-wide scale and offset apply to every channel without its own */
	double common = 0, common_off = 0;
	snprintf(path, sizeof(path), "%s/in_voltage_scale", dir);
	if (read_str(path, scale_s, sizeof(scale_s)) == 0)
		common = atof(scale_s);
	snprintf(path, sizeof(path), "%s/in_voltage_offset", dir);
	if (read_str(path, scale_s, sizeof(scale_s)) == 0)
		common_off = atof(scale_s);
	printf("%s (%s)\n", strrchr(dir, '/') + 1, name);

	struct dirent **ents;
	int n = scandir(dir, &ents, NULL, versionsort);  /* in_voltage2 before in_voltage10 */
	for (int i = 0; i < n; i++) {
		const char *fn = ents[i]->d_name;
		size_t len = strlen(fn);
		if (strncmp(fn, "in_voltage", 10) || len < 5 || strcmp(fn + len - 4, "_raw"))
			continue;
		char ch[64], raw_s[64];
		snprintf(ch, sizeof(ch), "%.*s", (int)(len - 4), fn);  /* in_voltageN */
		snprintf(path, sizeof(path), "%s/%s", dir, fn);
		if (read_str(path, raw_s, sizeof(raw_s)))
			continue;
		double scale = common, off = common_off;
		snprintf(path, sizeof(path), "%s/%s_scale", dir, ch);
		if (read_str(path, scale_s, sizeof(scale_s)) == 0)
			scale = atof(scale_s);
		snprintf(path, sizeof(path), "%s/%s_offset", dir, ch);
		if (read_str(path, scale_s, sizeof(scale_s)) == 0)
			off = atof(scale_s);
		if (scale > 0)  /* the IIO ABI: millivolts = (raw + offset) * scale */
			printf("  %-18s raw %6s  = %8.1f mV\n", ch, raw_s, (atof(raw_s) + off) * scale);
		else
			printf("  %-18s raw %6s\n", ch, raw_s);
	}
	for (int i = 0; i < n; i++)
		free(ents[i]);
	if (n >= 0)
		free(ents);
}

int main(int argc, char **argv)
{
	char dir[300];
	if (argc > 1) {
		snprintf(dir, sizeof(dir), "/sys/bus/iio/devices/iio:device%s", argv[1]);
		struct stat st;
		if (stat(dir, &st) < 0) {
			perror(dir);
			return 1;
		}
		device(dir);
		return 0;
	}
	DIR *d = opendir("/sys/bus/iio/devices");
	struct dirent *e;
	int n = 0;
	if (!d) {
		perror("/sys/bus/iio/devices");
		return 1;
	}
	while ((e = readdir(d))) {
		if (strncmp(e->d_name, "iio:device", 10))
			continue;
		snprintf(dir, sizeof(dir), "/sys/bus/iio/devices/%s", e->d_name);
		device(dir);
		n++;
	}
	closedir(d);
	if (!n)
		fprintf(stderr, "no IIO devices\n");
	return n ? 0 : 1;
}
