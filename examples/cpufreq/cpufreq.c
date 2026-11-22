// SPDX-License-Identifier: MIT
/*
 * cpufreq: each CPU frequency domain (policy): its cores, governor, current
 * and allowed frequencies, and the operating points it can run at.
 *
 *   cpufreq
 *
 * Build: cc -O2 -Wall -o cpufreq cpufreq.c
 * Changing the governor or limits (writing scaling_governor,
 * scaling_max_freq) needs root; reading does not.
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void show(const char *dir, const char *file, const char *label)
{
	char p[512], buf[1024];
	snprintf(p, sizeof(p), "%s/%s", dir, file);
	FILE *f = fopen(p, "r");
	if (!f)
		return;
	if (fgets(buf, sizeof(buf), f)) {
		buf[strcspn(buf, "\n")] = 0;
		printf("  %-22s %s\n", label, buf);
	}
	fclose(f);
}

int main(void)
{
	const char *base = "/sys/devices/system/cpu/cpufreq";
	DIR *d = opendir(base);
	struct dirent *e;
	int n = 0;
	if (!d) {
		perror(base);
		return 1;
	}
	while ((e = readdir(d))) {
		if (strncmp(e->d_name, "policy", 6))
			continue;
		char dir[300];
		snprintf(dir, sizeof(dir), "%s/%s", base, e->d_name);
		printf("%s\n", e->d_name);
		show(dir, "related_cpus", "cores");
		show(dir, "scaling_driver", "driver");
		show(dir, "scaling_governor", "governor");
		show(dir, "scaling_cur_freq", "current (kHz)");
		show(dir, "scaling_min_freq", "min allowed (kHz)");
		show(dir, "scaling_max_freq", "max allowed (kHz)");
		show(dir, "scaling_available_frequencies", "operating points (kHz)");
		show(dir, "scaling_available_governors", "governors");
		n++;
	}
	closedir(d);
	if (!n)
		fprintf(stderr, "no cpufreq policies (is cpufreq enabled for this SoC?)\n");
	return n ? 0 : 1;
}
