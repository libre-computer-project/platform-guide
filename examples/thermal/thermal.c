// SPDX-License-Identifier: MIT
/*
 * thermal: every thermal zone's sensor and temperature, and its trip points
 * (the temperatures at which the kernel throttles or shuts down).
 *
 *   thermal [seconds]     print once, or once a second for N seconds
 *
 * Build: cc -O2 -Wall -o thermal thermal.c
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int read_line(const char *path, char *buf, size_t n)
{
	FILE *f = fopen(path, "r");
	if (!f)
		return -1;
	int ok = fgets(buf, n, f) != NULL;
	fclose(f);
	if (ok)
		buf[strcspn(buf, "\n")] = 0;
	return ok ? 0 : -1;
}

/* Print every zone; returns how many were read. */
static int zones(int trips)
{
	DIR *d = opendir("/sys/class/thermal");
	struct dirent *e;
	int n = 0;
	if (!d) {
		perror("/sys/class/thermal");
		return 0;
	}
	while ((e = readdir(d))) {
		if (strncmp(e->d_name, "thermal_zone", 12))
			continue;
		char p[300], type[64] = "?", temp[32] = "";
		snprintf(p, sizeof(p), "/sys/class/thermal/%s/type", e->d_name);
		read_line(p, type, sizeof(type));
		snprintf(p, sizeof(p), "/sys/class/thermal/%s/temp", e->d_name);
		if (read_line(p, temp, sizeof(temp)))
			continue;
		printf("%-14s %-14s %6.1f C", e->d_name, type, atol(temp) / 1000.0);
		for (int i = 0; trips && i < 16; i++) {
			char tt[32], tv[32];
			snprintf(p, sizeof(p), "/sys/class/thermal/%s/trip_point_%d_type", e->d_name, i);
			if (read_line(p, tt, sizeof(tt)))
				break;
			snprintf(p, sizeof(p), "/sys/class/thermal/%s/trip_point_%d_temp", e->d_name, i);
			if (read_line(p, tv, sizeof(tv)))
				break;
			printf("  %s@%.0f", tt, atol(tv) / 1000.0);
		}
		printf("\n");
		n++;
	}
	closedir(d);
	return n;
}

int main(int argc, char **argv)
{
	int secs = argc > 1 ? atoi(argv[1]) : 0;
	if (!zones(1)) {
		fprintf(stderr, "no thermal zones\n");
		return 1;
	}
	for (int i = 0; i < secs; i++) {
		sleep(1);
		zones(0);
	}
	return 0;
}
