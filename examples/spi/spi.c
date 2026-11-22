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
	uint8_t bits = 8;
	/* SPI mode 0: clear only the clock polarity and phase bits, keeping the
	   rest (a chip select that is active high, 3-wire, ...) as the device
	   tree set it; the old mode goes back on exit. The speed is per transfer,
	   so the device's own maximum is left alone. */
	uint32_t old_mode = 0, mode;
	if (ioctl(fd, SPI_IOC_RD_MODE32, &old_mode) < 0) {
		perror("SPI_IOC_RD_MODE32");
		return 1;
	}
	mode = old_mode & ~(SPI_CPOL | SPI_CPHA);
	if (ioctl(fd, SPI_IOC_WR_MODE32, &mode) < 0 || ioctl(fd, SPI_IOC_WR_BITS_PER_WORD, &bits) < 0) {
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
	int rc = ioctl(fd, SPI_IOC_MESSAGE(1), &xfer);
	ioctl(fd, SPI_IOC_WR_MODE32, &old_mode);  /* the device's mode as we found it */
	if (rc < 0) {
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
