// SPDX-License-Identifier: MIT
/*
 * pwm: drive a PWM output through the sysfs interface (/sys/class/pwm).
 *
 *   pwm list
 *   pwm set <chip> <channel> <period_ns> <duty_ns> [seconds]   then disable
 *
 * e.g. pwm set 0 0 1000000 250000 5   -> 1 kHz at 25 % for five seconds
 *
 * Build: cc -O2 -Wall -o pwm pwm.c
 */
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int put(const char *path, const char *val)
{
	FILE *f = fopen(path, "w");
	if (!f) {
		fprintf(stderr, "%s: %s\n", path, strerror(errno));
		return -1;
	}
	int rc = fputs(val, f) < 0 ? -1 : 0;
	if (fclose(f) != 0)  /* the kernel's error arrives on the flush */
		rc = -1;
	if (rc)
		fprintf(stderr, "%s <- %s: %s\n", path, val, strerror(errno));
	return rc;
}

static long get(const char *path)
{
	FILE *f = fopen(path, "r");
	long v = -1;
	if (f) {
		if (fscanf(f, "%ld", &v) != 1)
			v = -1;
		fclose(f);
	}
	return v;
}

int main(int argc, char **argv)
{
	if (argc >= 2 && !strcmp(argv[1], "list")) {
		DIR *d = opendir("/sys/class/pwm");
		struct dirent *e;
		if (!d) {
			perror("/sys/class/pwm");
			return 1;
		}
		while ((e = readdir(d))) {
			if (strncmp(e->d_name, "pwmchip", 7))
				continue;
			char p[300];
			snprintf(p, sizeof(p), "/sys/class/pwm/%s/npwm", e->d_name);
			printf("%s: %ld channel(s)\n", e->d_name, get(p));
		}
		closedir(d);
		return 0;
	}
	if (argc < 6 || strcmp(argv[1], "set")) {
		fprintf(stderr, "usage: pwm list | pwm set chip channel period_ns duty_ns [seconds]\n");
		return 2;
	}
	char base[128], p[192];
	snprintf(base, sizeof(base), "/sys/class/pwm/pwmchip%s", argv[2]);
	snprintf(p, sizeof(p), "%s/pwm%s", base, argv[3]);
	struct stat st;
	if (stat(p, &st) != 0) {  /* export the channel the first time */
		char e[160];
		snprintf(e, sizeof(e), "%s/export", base);
		if (put(e, argv[3]))
			return 1;
		usleep(100000);  /* udev sets the new files' permissions */
	}
	char f[224];
	snprintf(f, sizeof(f), "%s/period", p);
	if (put(f, argv[4]))
		return 1;
	snprintf(f, sizeof(f), "%s/duty_cycle", p);
	if (put(f, argv[5]))
		return 1;
	snprintf(f, sizeof(f), "%s/enable", p);
	if (put(f, "1"))
		return 1;
	char rd[224];
	snprintf(rd, sizeof(rd), "%s/period", p);
	long period = get(rd);
	snprintf(rd, sizeof(rd), "%s/duty_cycle", p);
	long duty = get(rd);
	printf("pwmchip%s/pwm%s: period %ld ns, duty %ld ns (%.1f %%), enabled\n", argv[2], argv[3],
	       period, duty, period > 0 ? 100.0 * duty / period : 0.0);
	sleep(argc > 6 ? atoi(argv[6]) : 1);
	put(f, "0");
	printf("disabled\n");
	return 0;
}
