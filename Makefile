# Build every example. Native on a board:   make
# Cross from an x86 machine:                make CROSS=aarch64-linux-gnu-
#   (cross builds skip gpu/gles2 unless the target's EGL/GLES libraries are
#    installed for the cross compiler: make CROSS=... gl)
# One example:                              make examples/gpio/gpio
CROSS  ?=
CC     := $(CROSS)gcc
CFLAGS ?= -O2
# kept even when CFLAGS comes from the environment
WARN   := -Wall -Wextra -Werror

# The examples that need nothing but libc and the kernel's uAPI headers
PLAIN := gpio/gpio i2c/i2c spi/spi uart/uart pwm/pwm adc/adc thermal/thermal \
         cpufreq/cpufreq watchdog/watchdog display/kms video/decode video/encode \
         2d/convert
# The ones that link a library
GL    := gpu/gles2

BINS    := $(addprefix examples/,$(PLAIN))
GLBINS  := $(addprefix examples/,$(GL))

all: $(BINS) $(if $(CROSS),,$(GLBINS))
gl: $(GLBINS)

examples/gpu/gles2: examples/gpu/gles2.c
	$(CC) $(CFLAGS) $(WARN) -o $@ $< -lEGL -lGLESv2

examples/%: examples/%.c
	$(CC) $(CFLAGS) $(WARN) -o $@ $<

clean:
	rm -f $(BINS) $(GLBINS)

.PHONY: all gl clean
