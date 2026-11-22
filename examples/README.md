# Examples

One program per subsystem. Each takes its device as an argument (or finds it),
prints what it did, and exits non-zero when the device is missing or an
operation fails (an I2C scan that finds no device is a result, and exits 0).
Build them all with `make` at the top of the repository. Results below were
measured with the Libre Computer 6.18 kernel on Solitude (AML-S905D3-CC) and
Sweet Potato (AML-S905X-CC-V2).

## GPIO -- [gpio/gpio.c](gpio/gpio.c)

```sh
./gpio list                          # every chip and line, and who holds it
./gpio get /dev/gpiochip0 <line>     # read a line
./gpio set /dev/gpiochip0 <line> 1 5 # drive it high for five seconds
./gpio blink /dev/gpiochip0 <line> 10
```

The GPIO character device, uAPI v2 (`GPIO_V2_GET_LINE_IOCTL`). `get` reads a
line as it is, without changing its direction; `set` and `blink` hand the line
back as an input when they finish or are interrupted, since the kernel leaves
a released line as it was. Requesting a line, even to read it, switches its
pin to GPIO and takes it from whatever else used it (Ethernet, SD, a UART), so
use `get`, `set` and `blink` only on header pins you have wired -- the GPIO
page gives each header pin's chip and line. Solitude: `gpiochip0`
(85 lines, the main banks) and `gpiochip1` (15 lines, the always-on bank).

## I2C -- [i2c/i2c.c](i2c/i2c.c)

```sh
./i2c scan /dev/i2c-0
./i2c read  /dev/i2c-0 0x50 0x00
./i2c write /dev/i2c-0 0x50 0x10 0xab
```

SMBus transfers through `i2c-dev`. An address a kernel driver holds is listed
as `(driver)`. Solitude: `/dev/i2c-0` is the 40-pin header's bus.

## SPI -- [spi/spi.c](spi/spi.c)

```sh
./spi /dev/spidev0.0 1000000            # four bytes, 1 MHz
./spi /dev/spidev0.0 1000000 0x9f 0 0 0 # e.g. a flash chip's JEDEC ID
```

One full-duplex `SPI_IOC_MESSAGE` in SPI mode 0, the speed and word size set
for that transfer only; the device's mode is put back afterwards. With MOSI
wired to MISO it reports a loopback. `spidev` appears once a device-tree
overlay enables the header's SPI bus.

## UART -- [uart/uart.c](uart/uart.c)

```sh
./uart /dev/ttyAML1 115200 "hello"
```

Raw 8N1 at the given baud, a line out, a second of listening; the port's
settings are put back on exit. Not for the serial console a login runs on.
Wire the header's TX to RX for a loopback through the port itself. Amlogic
ports are `/dev/ttyAMLn`; Allwinner and Rockchip ports are `/dev/ttySn`.

## PWM -- [pwm/pwm.c](pwm/pwm.c)

```sh
./pwm list
./pwm set 0 0 1000000 250000 5   # chip 0, channel 0: 1 kHz at 25 % for 5 s
```

The sysfs PWM interface: export, period, duty cycle, enable; on exit (Ctrl-C
included) it disables and unexports the channel, or puts back the settings of
a channel that was already exported. A channel a kernel driver uses cannot be
exported. Solitude:
`pwmchip0` channel 0 ran at 1 kHz, 25 %.

## ADC -- [adc/adc.c](adc/adc.c)

```sh
./adc        # every IIO device
./adc 0      # iio:device0
```

Every voltage channel, raw and in millivolts: (raw + offset) × scale, the
IIO convention. Solitude: `meson-g12a-saradc`; Sweet Potato:
`meson-gxl-saradc`; each 13 channels plus their averaged (`_mean`) readings.

## Thermal -- [thermal/thermal.c](thermal/thermal.c)

```sh
./thermal 10    # every zone, then once a second for 10 s
```

Each zone's temperature and its trip points. Solitude: `cpu-thermal` (passive
at 85 and 95 °C, critical at 110 °C) and `ddr-thermal`; Sweet Potato:
`soc-thermal` (passive at 80 °C, critical at 105 °C).

## CPU frequency -- [cpufreq/cpufreq.c](cpufreq/cpufreq.c)

```sh
./cpufreq
```

Each frequency domain's cores, driver, governor, limits and operating points.
Sweet Potato: one domain for all four cores, `scmi`, `schedutil`, seven
operating points from 24 MHz to 1.416 GHz.

## Watchdog -- [watchdog/watchdog.c](watchdog/watchdog.c)

```sh
./watchdog                            # list, read-only
./watchdog pet /dev/watchdog0 10      # pet for 10 s, then stop it
```

Opening the device starts the timer. `pet` runs only on a watchdog it can hand
back stopped: not already running, and not `nowayout` (a watchdog that cannot
be stopped once started). It ends with the magic close on every way out,
Ctrl-C included, restores the timeout, and reports whether the watchdog really
stopped. If a service already holds the watchdog (systemd does on most
images), `pet` says so and leaves it alone. Sweet Potato: `watchdog1`
(`Meson GXBB Watchdog`) petted for 4 s with a 10 s timeout, then stopped with
its 5 s timeout restored, and stopped the same way on Ctrl-C.

## Display -- [display/kms.c](display/kms.c)

```sh
./kms 5     # colour bars for five seconds, then what was there before
```

DRM/KMS with raw ioctls: a connected connector (or one that cannot detect a
monitor, such as composite video), its first mode, a dumb buffer, then the
previous mode restored. It needs DRM master, so run it with no desktop on the
card. Solitude: colour bars on the composite output, 720×576 interlaced.

## 3D GPU -- [gpu/gles2.c](gpu/gles2.c)

```sh
./gles2 out.ppm
```

EGL on Mesa's surfaceless platform and an OpenGL ES 2.0 triangle in an
offscreen framebuffer, read back and checked. No display needed. Solitude
(`Mali-G31 MC1`, Panfrost) and Sweet Potato (`Mali450`, Lima): the triangle
covering 32 % of the frame as drawn.

## 2D scale and rotate -- [2d/convert.c](2d/convert.c)

```sh
./convert 640x480 1280x720        # scale
./convert 640x480 1280x720 90     # scale and rotate
```

A V4L2 memory-to-memory converter: four coloured quadrants drawn in memory
go in, the scaled (and rotated) image comes out, and each quadrant is checked
where it must land. V4L2 does not fix the direction of `V4L2_CID_ROTATE`, so
a quarter turn is checked both ways and the direction reported. Solitude: the
2D engine (`meson-ge2d`) scaled 640×480 to 1280×720 at 0, 90, 180 and 270
degrees, every quadrant in place; its quarter turns are counter-clockwise.

## Video decode -- [video/decode.c](video/decode.c)

```sh
./decode h264  in.h264  out.yuv
./decode hevc  in.hevc  out.yuv
./decode vp9   in.ivf   out.yuv
./decode mpeg2 in.m2v   out.yuv 1280x720
./decode mpeg4 in.m4v   out.yuv 1280x720
./decode mjpeg in.mjpeg out.yuv 1280x720
```

The V4L2 stateful decoder interface: the stream is cut into whole pictures,
one per buffer; the decoder's size arrives in a source-change event (H.264,
HEVC, VP9) or is given on the command line (MPEG-2, MPEG-4, MJPEG); the end of
the stream is drained with `V4L2_DEC_CMD_STOP`. The output is every frame,
cropped to the picture: NV12, or I420 for MJPEG. 30-frame clips at 320×240
and 1280×720, compared with FFmpeg's decode of the same file (the lower of the
two sizes):

| Codec | Solitude (S905D3) | Sweet Potato (S905X) |
|---|---|---|
| H.264 | 30 / 30, identical | 30 / 30, identical |
| VP9 | 30 / 30, identical | 30 / 30, identical |
| HEVC | 30 / 30, luma identical | 30 / 30, luma identical |
| MPEG-2 | 30 / 30, Y-PSNR 64.2 dB | 30 / 30, Y-PSNR 64.2 dB |
| MPEG-4 Part 2 | 30 / 30, Y-PSNR 66.5 dB | 30 / 30, Y-PSNR 66.5 dB |
| MJPEG | 30 / 30, Y-PSNR 69.4 dB | 30 / 30, Y-PSNR 69.4 dB |

(MPEG-2, MPEG-4 and JPEG let decoders differ in the last bit of the inverse
transform, so their output is compared by PSNR.)

## Video encode -- [video/encode.c](video/encode.c)

```sh
ffmpeg -f lavfi -i testsrc2=size=1280x720:rate=30 -frames 30 -pix_fmt nv12 -f rawvideo in.nv12
./encode h264 in.nv12 1280 720 out.h264 30 4000000
./encode hevc in.nv12 1280 720 out.hevc 30 4000000
```

The V4L2 stateful encoder interface: the coded format first, then the raw
format the encoder lists (NV12 in one plane or two), frames in, the stream out,
drained with `V4L2_ENC_CMD_STOP`. 1280×720, 30 frames, 4 Mbit/s, each 30
frames out and decoded back by FFmpeg: Solitude, H.264 on the Amlogic encoder
at 40 dB and HEVC on the Wave420L encoder at 52 dB luma against the input;
Sweet Potato, H.264 at 40.2 dB.
