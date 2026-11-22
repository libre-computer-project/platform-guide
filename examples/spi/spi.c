// SPDX-License-Identifier: MIT
/*
 * spi: one full-duplex transfer through spidev (<linux/spi/spidev.h>).
 * With MOSI wired to MISO it is a loopback test: what comes back is what
 * went out.
 *
 *   spi /dev/spidevB.C [speed_hz] [bytes...]
 *
 * Build: cc -O2 -Wall -o spi spi.c
 * spidev appears once a device-tree overlay enables the header's SPI bus
 * (libretech-wiring-tool); the pins are on https://gpio.hardware.libre.computer/
 */
#include <fcntl.h>
#include <linux/spi/spidev.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: spi /dev/spidevB.C [speed_hz] [byte...]\n");
		return 2;
	}
	int fd = open(argv[1], O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		perror(argv[1]);
		return 1;
	}
	uint32_t speed = argc > 2 ? strtoul(argv[2], NULL, 0) : 1000000;
	uint8_t mode = SPI_MODE_0, bits = 8;
	if (ioctl(fd, SPI_IOC_WR_MODE, &mode) < 0 || ioctl(fd, SPI_IOC_WR_BITS_PER_WORD, &bits) < 0 ||
	    ioctl(fd, SPI_IOC_WR_MAX_SPEED_HZ, &speed) < 0) {
		perror("spidev setup");
		return 1;
	}
	uint8_t tx[64] = { 0xde, 0xad, 0xbe, 0xef }, rx[64];
	size_t n = 4;
	if (argc > 3) {
		n = 0;
		for (int i = 3; i < argc && n < sizeof(tx); i++)
			tx[n++] = strtoul(argv[i], NULL, 0);
	}
	memset(rx, 0, sizeof(rx));
	struct spi_ioc_transfer xfer = {
		.tx_buf = (unsigned long)tx, .rx_buf = (unsigned long)rx,
		.len = n, .speed_hz = speed, .bits_per_word = bits,
	};
	if (ioctl(fd, SPI_IOC_MESSAGE(1), &xfer) < 0) {
		perror("SPI_IOC_MESSAGE");
		return 1;
	}
	printf("%s at %u Hz\n  tx:", argv[1], speed);
	for (size_t i = 0; i < n; i++)
		printf(" %02x", tx[i]);
	printf("\n  rx:");
	for (size_t i = 0; i < n; i++)
		printf(" %02x", rx[i]);
	printf("\n%s\n", memcmp(tx, rx, n) ? "rx differs from tx (no loopback wire?)" : "loopback: rx == tx");
	close(fd);
	return 0;
}
