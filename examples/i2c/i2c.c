// SPDX-License-Identifier: MIT
/*
 * i2c: scan an I2C bus, or read and write a device register, through the
 * i2c-dev character device (<linux/i2c-dev.h>, <linux/i2c.h>). No library.
 *
 *   i2c scan  /dev/i2c-N                       list responding addresses
 *   i2c read  /dev/i2c-N <addr> <reg>          read one byte register
 *   i2c write /dev/i2c-N <addr> <reg> <value>  write one byte register
 *
 * Build: cc -O2 -Wall -o i2c i2c.c
 * The 40-pin header's I2C pins and their bus: https://gpio.hardware.libre.computer/
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static int smbus(int fd, char rw, unsigned char cmd, int size, union i2c_smbus_data *data)
{
	struct i2c_smbus_ioctl_data args = { .read_write = rw, .command = cmd, .size = size, .data = data };
	return ioctl(fd, I2C_SMBUS, &args);
}

int main(int argc, char **argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: i2c scan dev | read dev addr reg | write dev addr reg value\n");
		return 2;
	}
	int fd = open(argv[2], O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		perror(argv[2]);
		return 1;
	}
	unsigned long funcs = 0;
	if (ioctl(fd, I2C_FUNCS, &funcs) < 0) {
		perror("I2C_FUNCS");
		return 1;
	}

	if (!strcmp(argv[1], "scan")) {
		/* A read-byte probe of 0x08-0x77, the usual choice. Probing can
		 * disturb some devices (a read or a quick-write alike), so scan a bus
		 * whose devices you know; some write-only devices answer neither. */
		if (!(funcs & I2C_FUNC_SMBUS_READ_BYTE)) {
			fprintf(stderr, "%s cannot do an SMBus read-byte\n", argv[2]);
			return 1;
		}
		int found = 0;
		printf("%s:", argv[2]);
		for (int addr = 0x08; addr <= 0x77; addr++) {
			union i2c_smbus_data d;
			if (ioctl(fd, I2C_SLAVE, addr) < 0) {
				if (errno == EBUSY) {  /* claimed by a kernel driver */
					printf(" %02x(driver)", addr);
					found++;
				}
				continue;
			}
			if (smbus(fd, I2C_SMBUS_READ, 0, I2C_SMBUS_BYTE, &d) == 0) {
				printf(" %02x", addr);
				found++;
			}
		}
		printf("\n%d device(s)\n", found);
		return 0;
	}
	if (argc < 5) {
		fprintf(stderr, "%s needs an address and a register\n", argv[1]);
		return 2;
	}
	long addr = strtol(argv[3], NULL, 0);
	unsigned long reg_l = strtoul(argv[4], NULL, 0);
	if (addr < 0x03 || addr > 0x77 || reg_l > 0xff) {  /* 7-bit addresses, 8-bit registers */
		fprintf(stderr, "address must be 0x03-0x77 and register 0x00-0xff\n");
		return 2;
	}
	unsigned char reg = reg_l;
	if (ioctl(fd, I2C_SLAVE, addr) < 0) {
		fprintf(stderr, "address 0x%02lx: %s\n", addr, strerror(errno));
		return 1;
	}
	union i2c_smbus_data d;
	if (!strcmp(argv[1], "read")) {
		if (smbus(fd, I2C_SMBUS_READ, reg, I2C_SMBUS_BYTE_DATA, &d) < 0) {
			fprintf(stderr, "read 0x%02lx reg 0x%02x: %s\n", addr, reg, strerror(errno));
			return 1;
		}
		printf("0x%02lx reg 0x%02x = 0x%02x\n", addr, reg, d.byte);
		return 0;
	}
	if (!strcmp(argv[1], "write") && argc >= 6) {
		unsigned long v = strtoul(argv[5], NULL, 0);
		if (v > 0xff) {
			fprintf(stderr, "value must be 0x00-0xff\n");
			return 2;
		}
		d.byte = v;
		if (smbus(fd, I2C_SMBUS_WRITE, reg, I2C_SMBUS_BYTE_DATA, &d) < 0) {
			fprintf(stderr, "write 0x%02lx reg 0x%02x: %s\n", addr, reg, strerror(errno));
			return 1;
		}
		printf("0x%02lx reg 0x%02x <- 0x%02x\n", addr, reg, d.byte);
		return 0;
	}
	fprintf(stderr, "unknown command %s\n", argv[1]);
	return 2;
}
