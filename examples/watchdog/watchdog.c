// SPDX-License-Identifier: MIT
/*
 * watchdog: report each hardware watchdog (sysfs, read-only), or pet one
 * for a while and then stop it cleanly (<linux/watchdog.h>).
 *
 *   watchdog                        list watchdogs: identity, timeout, state
 *   watchdog pet /dev/watchdogN [seconds] [timeout_s]
 *
 * Opening /dev/watchdogN starts the timer: if the program stopped petting
 * it without the magic close, the board would reset after the timeout.
 * "pet" always ends with the magic close ('V'), which stops the timer
 * unless the kernel was built with CONFIG_WATCHDOG_NOWAYOUT.
 *
 * Build: cc -O2 -Wall -o watchdog watchdog.c
 */
#include <dirent.h>
#include <fcntl.h>
#include <linux/watchdog.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static void field(const char *dir, const char *name)
{
	char p[300], buf[128];
	snprintf(p, sizeof(p), "%s/%s", dir, name);
	FILE *f = fopen(p, "r");
	if (!f)
		return;
	if (fgets(buf, sizeof(buf), f)) {
		buf[strcspn(buf, "\n")] = 0;
		printf("  %-12s %s\n", name, buf);
	}
	fclose(f);
}

int main(int argc, char **argv)
{
	if (argc >= 3 && !strcmp(argv[1], "pet")) {
		int secs = argc > 3 ? atoi(argv[3]) : 10;
		int fd = open(argv[2], O_WRONLY | O_CLOEXEC);
		if (fd < 0) {
			perror(argv[2]);
			return 1;
		}
		if (argc > 4) {
			int t = atoi(argv[4]);
			if (ioctl(fd, WDIOC_SETTIMEOUT, &t) < 0)
				perror("WDIOC_SETTIMEOUT");
		}
		int timeout = 0;
		ioctl(fd, WDIOC_GETTIMEOUT, &timeout);
		printf("%s started, timeout %d s; petting every second for %d s\n", argv[2], timeout, secs);
		for (int i = 0; i < secs; i++) {
			ioctl(fd, WDIOC_KEEPALIVE, 0);
			sleep(1);
		}
		if (write(fd, "V", 1) != 1)  /* the magic close: stop the timer */
			perror("magic close");
		close(fd);
		printf("stopped\n");
		return 0;
	}
	DIR *d = opendir("/sys/class/watchdog");
	struct dirent *e;
	int n = 0;
	if (!d) {
		perror("/sys/class/watchdog");
		return 1;
	}
	while ((e = readdir(d))) {
		if (strncmp(e->d_name, "watchdog", 8))
			continue;
		char dir[300];
		snprintf(dir, sizeof(dir), "/sys/class/watchdog/%s", e->d_name);
		printf("/dev/%s\n", e->d_name);
		field(dir, "identity");
		field(dir, "timeout");
		field(dir, "min_timeout");
		field(dir, "max_timeout");
		field(dir, "state");
		field(dir, "nowayout");
		n++;
	}
	closedir(d);
	if (!n)
		fprintf(stderr, "no watchdogs\n");
	return n ? 0 : 1;
}
