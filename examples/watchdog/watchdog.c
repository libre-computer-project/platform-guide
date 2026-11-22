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
 * So "pet" only runs on a watchdog it can hand back stopped: one that is not
 * running already and is not "nowayout", with a timeout of 3 s or more; it ends
 * with the magic close ('V') on every way out, Ctrl-C included, and puts the
 * timeout back as it found it.
 *
 * Build: cc -O2 -Wall -o watchdog watchdog.c
 */
#include <dirent.h>
#include <fcntl.h>
#include <linux/watchdog.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

static volatile sig_atomic_t stop;
static void on_signal(int sig) { (void)sig; stop = 1; }

/* The device's sysfs attribute, first line, into buf ("" if absent). Found
 * by the device number, so any name for the node works. */
static void sysfs(const char *dev, const char *file, char *buf, size_t n)
{
	char p[256];
	struct stat st;
	buf[0] = 0;
	if (stat(dev, &st) < 0 || !S_ISCHR(st.st_mode))
		return;
	snprintf(p, sizeof(p), "/sys/dev/char/%u:%u/%s", major(st.st_rdev), minor(st.st_rdev), file);
	FILE *f = fopen(p, "r");
	if (f) {
		if (fgets(buf, n, f))
			buf[strcspn(buf, "\n")] = 0;
		fclose(f);
	}
}

static int pet(const char *dev, int secs, int want_timeout)
{
	char state[32], nowayout[8];
	sysfs(dev, "state", state, sizeof(state));
	sysfs(dev, "nowayout", nowayout, sizeof(nowayout));
	if (!state[0] || !nowayout[0]) {  /* e.g. the legacy /dev/watchdog node */
		fprintf(stderr, "%s: cannot read its state; use the /dev/watchdogN node\n", dev);
		return 1;
	}
	if (secs < 0 || (want_timeout && want_timeout < 3)) {
		fprintf(stderr, "seconds must be >= 0 and the timeout >= 3 s (it is petted once a second)\n");
		return 2;
	}
	if (!strcmp(state, "active")) {
		fprintf(stderr, "%s is already running (a service or the bootloader started it): not taking it over\n", dev);
		return 1;
	}
	if (!strcmp(nowayout, "1")) {
		fprintf(stderr, "%s is nowayout: once started it cannot be stopped, so it is left alone\n", dev);
		return 1;
	}
	struct sigaction sa = { .sa_handler = on_signal };
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);

	int fd = open(dev, O_WRONLY | O_CLOEXEC);  /* the timer starts here */
	if (fd < 0) {
		perror(dev);
		return 1;
	}
	/* (A driver without WDIOF_MAGICCLOSE stops on any close; the 'V' is harmless there.) */
	struct watchdog_info info;
	memset(&info, 0, sizeof(info));
	ioctl(fd, WDIOC_GETSUPPORT, &info);
	int old = 0, timeout = 0;
	ioctl(fd, WDIOC_GETTIMEOUT, &old);
	if (want_timeout > 0 && ioctl(fd, WDIOC_SETTIMEOUT, &want_timeout) < 0)
		perror("WDIOC_SETTIMEOUT");
	ioctl(fd, WDIOC_GETTIMEOUT, &timeout);
	if (timeout > 0 && timeout < 3) {  /* too short to pet once a second: stop at once */
		fprintf(stderr, "timeout %d s is too short to pet safely\n", timeout);
		secs = 0;
	}
	printf("%s (%s) started, timeout %d s; petting every second for %d s\n", dev, info.identity, timeout, secs);
	for (int i = 0; i < secs && !stop; i++) {
		ioctl(fd, WDIOC_KEEPALIVE, 0);
		sleep(1);
	}
	if (old > 0 && old != timeout)
		ioctl(fd, WDIOC_SETTIMEOUT, &old);  /* the timeout as we found it */
	if (write(fd, "V", 1) != 1)              /* the magic close: stop the timer */
		perror("magic close");
	close(fd);
	sysfs(dev, "state", state, sizeof(state));
	printf("%s%s\n", stop ? "interrupted; " : "", !strcmp(state, "inactive") ? "stopped" :
	       "WARNING: the watchdog is still running and will reset the board unless something pets it");
	return strcmp(state, "inactive") != 0;
}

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
	if (argc >= 3 && !strcmp(argv[1], "pet"))
		return pet(argv[2], argc > 3 ? atoi(argv[3]) : 10, argc > 4 ? atoi(argv[4]) : 0);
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
