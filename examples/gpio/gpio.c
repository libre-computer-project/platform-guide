// SPDX-License-Identifier: MIT
/*
 * gpio: list, read, drive and blink GPIO lines through the Linux GPIO
 * character device (uAPI v2, <linux/gpio.h>). No library needed.
 *
 *   gpio list  [/dev/gpiochipN]            every line: offset, name, direction, consumer
 *   gpio get   /dev/gpiochipN <offset>     read one line, leaving its direction alone
 *   gpio set   /dev/gpiochipN <offset> <0|1> [seconds]   drive it, then hand it back as an input
 *   gpio blink /dev/gpiochipN <offset> [count]           toggle it twice a second
 *
 * Requesting a line -- even to read it -- switches its pin to GPIO, taking it
 * from whatever else used it (Ethernet, SD, a UART): "used by" in the list
 * shows GPIO consumers only, not a pin's other functions. Use get, set and
 * blink on 40-pin header pins you have wired, never on arbitrary lines.
 *
 * Build: cc -O2 -Wall -o gpio gpio.c
 * The line offset of a 40-pin header pin is on https://gpio.hardware.libre.computer/
 */
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <linux/gpio.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static int list_chip(const char *path)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		perror(path);
		return 1;
	}
	struct gpiochip_info chip;
	memset(&chip, 0, sizeof(chip));
	if (ioctl(fd, GPIO_GET_CHIPINFO_IOCTL, &chip) < 0) {
		perror("GPIO_GET_CHIPINFO_IOCTL");
		close(fd);
		return 1;
	}
	printf("%s: %s (%s), %u lines\n", path, chip.name, chip.label, chip.lines);
	for (unsigned int i = 0; i < chip.lines; i++) {
		struct gpio_v2_line_info info;
		memset(&info, 0, sizeof(info));
		info.offset = i;
		if (ioctl(fd, GPIO_V2_GET_LINEINFO_IOCTL, &info) < 0)
			continue;
		printf("  %3u  %-24s %-6s%s%s%s%s\n", i, info.name[0] ? info.name : "-",
		       (info.flags & GPIO_V2_LINE_FLAG_OUTPUT) ? "output" : "input",
		       (info.flags & GPIO_V2_LINE_FLAG_ACTIVE_LOW) ? " active-low" : "",
		       (info.flags & GPIO_V2_LINE_FLAG_BIAS_PULL_UP) ? " pull-up" :
		       (info.flags & GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN) ? " pull-down" : "",
		       (info.flags & GPIO_V2_LINE_FLAG_USED) ? "  used by " : "",
		       (info.flags & GPIO_V2_LINE_FLAG_USED) ? info.consumer : "");
	}
	close(fd);
	return 0;
}

static volatile sig_atomic_t stop;
static void on_signal(int sig) { (void)sig; stop = 1; }

/* Hand a line back as an input: the kernel does not change a line's
 * direction or level when it is released, so a line left driven would stay
 * driven after the program exits. */
static void release_as_input(int line)
{
	struct gpio_v2_line_config cfg;
	memset(&cfg, 0, sizeof(cfg));
	cfg.flags = GPIO_V2_LINE_FLAG_INPUT;
	if (ioctl(line, GPIO_V2_LINE_SET_CONFIG_IOCTL, &cfg) < 0)
		perror("GPIO_V2_LINE_SET_CONFIG_IOCTL");
	close(line);
}

/* Request one line; returns the line fd or -1. output: 1 drive it, 0 as it
 * is (reading a line does not change its direction or level). */
static int request_line(const char *path, unsigned int offset, int output, int value)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		perror(path);
		return -1;
	}
	struct gpio_v2_line_request req;
	memset(&req, 0, sizeof(req));
	req.offsets[0] = offset;
	req.num_lines = 1;
	snprintf(req.consumer, sizeof(req.consumer), "platform-guide");
	req.config.flags = output ? GPIO_V2_LINE_FLAG_OUTPUT : 0;  /* 0: as-is */
	if (output) {
		/* the initial value, so the line never glitches to the other level */
		req.config.num_attrs = 1;
		req.config.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
		req.config.attrs[0].attr.values = value ? 1 : 0;
		req.config.attrs[0].mask = 1;
	}
	if (ioctl(fd, GPIO_V2_GET_LINE_IOCTL, &req) < 0) {
		fprintf(stderr, "GPIO_V2_GET_LINE_IOCTL line %u: %s\n", offset, strerror(errno));
		close(fd);
		return -1;
	}
	close(fd); /* the line fd stays valid on its own */
	return req.fd;
}

static int set_value(int line, int value)
{
	struct gpio_v2_line_values v = { .bits = value ? 1 : 0, .mask = 1 };
	return ioctl(line, GPIO_V2_LINE_SET_VALUES_IOCTL, &v);
}

int main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: gpio list [chip] | get chip line | set chip line 0|1 [s] | blink chip line [n]\n");
		return 2;
	}
	if (!strcmp(argv[1], "list")) {
		if (argc > 2)
			return list_chip(argv[2]);
		glob_t g;
		int rc = 0;
		if (glob("/dev/gpiochip*", 0, NULL, &g) != 0) {
			fprintf(stderr, "no /dev/gpiochip*\n");
			return 1;
		}
		for (size_t i = 0; i < g.gl_pathc; i++)
			rc |= list_chip(g.gl_pathv[i]);
		globfree(&g);
		return rc;
	}
	if (argc < 4) {
		fprintf(stderr, "%s needs a chip and a line offset\n", argv[1]);
		return 2;
	}
	unsigned int offset = strtoul(argv[3], NULL, 0);
	struct sigaction sa = { .sa_handler = on_signal };  /* Ctrl-C still releases the line */
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);

	if (!strcmp(argv[1], "get")) {
		int line = request_line(argv[2], offset, 0, 0);
		if (line < 0)
			return 1;
		struct gpio_v2_line_values v = { .mask = 1 };
		if (ioctl(line, GPIO_V2_LINE_GET_VALUES_IOCTL, &v) < 0) {
			perror("GPIO_V2_LINE_GET_VALUES_IOCTL");
			return 1;
		}
		printf("%s line %u = %u\n", argv[2], offset, (unsigned int)(v.bits & 1));
		close(line);
		return 0;
	}
	if (!strcmp(argv[1], "set") && argc >= 5) {
		int value = atoi(argv[4]);
		int line = request_line(argv[2], offset, 1, value);
		if (line < 0)
			return 1;
		printf("%s line %u driven %d\n", argv[2], offset, value ? 1 : 0);
		int secs = argc > 5 ? atoi(argv[5]) : 1;
		sleep(secs > 0 ? secs : 0);  /* a signal ends the sleep early */
		release_as_input(line);
		printf("released as an input\n");
		return 0;
	}
	if (!strcmp(argv[1], "blink")) {
		int count = argc > 4 ? atoi(argv[4]) : 10, i;
		int line = request_line(argv[2], offset, 1, 0);
		if (line < 0)
			return 1;
		for (i = 0; i < count * 2 && !stop; i++) {
			if (set_value(line, i & 1 ? 0 : 1) < 0) {
				perror("GPIO_V2_LINE_SET_VALUES_IOCTL");
				break;
			}
			usleep(250000);
		}
		printf("%s line %u toggled %d times, released as an input\n", argv[2], offset, i / 2);
		release_as_input(line);
		return 0;
	}
	if (!strcmp(argv[1], "set"))
		fprintf(stderr, "usage: gpio set /dev/gpiochipN <offset> <0|1> [seconds]\n");
	else
		fprintf(stderr, "unknown command %s\n", argv[1]);
	return 2;
}
