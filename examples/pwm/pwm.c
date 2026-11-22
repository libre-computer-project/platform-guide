// SPDX-License-Identifier: MIT
/*
 * pwm: drive a PWM output through the sysfs interface (/sys/class/pwm).
 *
 *   pwm list
 *   pwm set <chip> <channel> <period_ns> <duty_ns> [seconds]
 *
 * "set" then disables the channel and unexports it, or, for a channel that
 * was already exported, puts its settings back; Ctrl-C does the same.
 *
 * e.g. pwm set 0 0 1000000 250000 5   -> 1 kHz at 25 % for five seconds
 *
 * Build: cc -O2 -Wall -o pwm pwm.c
 */
#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static volatile sig_atomic_t stop;
static void on_signal(int sig) { (void)sig; stop = 1; }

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
	char base[128], p[192], f_period[224], f_duty[224], f_enable[224];
	snprintf(base, sizeof(base), "/sys/class/pwm/pwmchip%s", argv[2]);
	snprintf(p, sizeof(p), "%s/pwm%s", base, argv[3]);
	snprintf(f_period, sizeof(f_period), "%s/period", p);
	snprintf(f_duty, sizeof(f_duty), "%s/duty_cycle", p);
	snprintf(f_enable, sizeof(f_enable), "%s/enable", p);
	struct stat st;
	int exported = 0;
	long old_period = -1, old_duty = -1, old_enable = -1;
	if (stat(p, &st) != 0) {  /* export the channel the first time */
		char e[160];
		snprintf(e, sizeof(e), "%s/export", base);
		if (put(e, argv[3]))
			return 1;  /* EBUSY: a kernel driver uses this channel */
		exported = 1;
		usleep(100000);  /* udev sets the new files' permissions */
	} else {  /* already exported by someone: put it back as found */
		old_period = get(f_period), old_duty = get(f_duty), old_enable = get(f_enable);
	}
	struct sigaction sa = { .sa_handler = on_signal };  /* Ctrl-C still cleans up */
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);

	/* duty_cycle may never exceed period: zero it, set the period, then the duty */
	int ok = !put(f_duty, "0") && !put(f_period, argv[4]) && !put(f_duty, argv[5]) && !put(f_enable, "1");
	if (ok) {
		long period = get(f_period), duty = get(f_duty);
		printf("pwmchip%s/pwm%s: period %ld ns, duty %ld ns (%.1f %%), enabled\n", argv[2], argv[3],
		       period, duty, period > 0 ? 100.0 * duty / period : 0.0);
		int secs = argc > 6 ? atoi(argv[6]) : 1;
		sleep(secs > 0 ? secs : 0);  /* a signal ends the sleep early */
	}
	put(f_enable, "0");
	if (exported) {
		char u[160];
		snprintf(u, sizeof(u), "%s/unexport", base);
		put(u, argv[3]);
		printf("disabled and unexported\n");
	} else if (old_period >= 0 && old_duty >= 0 && old_enable >= 0) {
		char v[32];
		put(f_duty, "0");  /* duty first to 0, as above, so the old period always fits */
		snprintf(v, sizeof(v), "%ld", old_period);
		put(f_period, v);
		snprintf(v, sizeof(v), "%ld", old_duty);
		put(f_duty, v);
		snprintf(v, sizeof(v), "%ld", old_enable);
		put(f_enable, v);
		printf("restored to period %ld ns, duty %ld ns, enable %ld\n", old_period, old_duty, old_enable);
	}
	return ok ? 0 : 1;
}
