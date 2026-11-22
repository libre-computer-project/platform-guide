// SPDX-License-Identifier: MIT
/*
 * convert: scale (and rotate) an image on a V4L2 memory-to-memory 2D engine
 * -- the Amlogic 2D engine, or any M2M converter that takes 32-bit RGB --
 * and check the result. The source is four coloured quadrants drawn here,
 * so the program knows where each colour must land and needs no files.
 *
 *   convert [WxH-in] [WxH-out] [rotate 0|90|180|270] [/dev/videoN] [out.ppm]
 *
 * e.g. convert 640x480 1280x720 90
 *
 * Build: cc -O2 -Wall -o convert convert.c
 */
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#define FMT V4L2_PIX_FMT_XBGR32  /* bytes B, G, R, X: what most 2D engines take */

static int xioctl(int fd, unsigned long req, void *arg)
{
	int r;
	do
		r = ioctl(fd, req, arg);
	while (r < 0 && errno == EINTR);
	return r;
}

static void die(const char *what)
{
	fprintf(stderr, "%s: %s\n", what, strerror(errno));
	exit(1);
}

static int has_fmt(int fd, enum v4l2_buf_type type)
{
	struct v4l2_fmtdesc d = { .type = type };
	for (d.index = 0; xioctl(fd, VIDIOC_ENUM_FMT, &d) == 0; d.index++)
		if (d.pixelformat == FMT)
			return 1;
	return 0;
}

/* A memory-to-memory device that takes and gives 32-bit RGB. */
static int find_engine(char *path, size_t n)
{
	glob_t g;
	int fd = -1;
	if (glob("/dev/video*", 0, NULL, &g) != 0)
		return -1;
	for (size_t i = 0; i < g.gl_pathc && fd < 0; i++) {
		int f = open(g.gl_pathv[i], O_RDWR | O_CLOEXEC);
		struct v4l2_capability c;
		if (f >= 0 && xioctl(f, VIDIOC_QUERYCAP, &c) == 0 && (c.device_caps & V4L2_CAP_VIDEO_M2M_MPLANE) &&
		    has_fmt(f, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE) && has_fmt(f, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE)) {
			snprintf(path, n, "%s", g.gl_pathv[i]);
			fd = f;
		} else if (f >= 0)
			close(f);
	}
	globfree(&g);
	return fd;
}

static void *one_buffer(int fd, enum v4l2_buf_type type, size_t *len)
{
	struct v4l2_requestbuffers rb = { .count = 1, .type = type, .memory = V4L2_MEMORY_MMAP };
	if (xioctl(fd, VIDIOC_REQBUFS, &rb) < 0)
		die("REQBUFS");
	struct v4l2_plane pl;
	struct v4l2_buffer vb = { .type = type, .memory = V4L2_MEMORY_MMAP, .index = 0, .m.planes = &pl, .length = 1 };
	if (xioctl(fd, VIDIOC_QUERYBUF, &vb) < 0)
		die("QUERYBUF");
	void *p = mmap(NULL, pl.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, pl.m.mem_offset);
	if (p == MAP_FAILED)
		die("mmap");
	*len = pl.length;
	return p;
}

static const uint8_t COLOR[4][3] = { { 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 }, { 255, 255, 255 } };
static const char *NAME[4] = { "red", "green", "blue", "white" };

/* How many quadrants are not where a clockwise turn by `r` degrees puts
 * them; with `print`, one line per quadrant. */
static int check(const uint8_t *dst, unsigned int ow, unsigned int oh, unsigned int os, int r, int print)
{
	int bad = 0;
	for (int q = 0; q < 4; q++) {
		double sx = (q & 1) ? 0.75 : 0.25, sy = (q & 2) ? 0.75 : 0.25, dx = sx, dy = sy;
		switch (r) {
		case 90: dx = 1 - sy, dy = sx; break;
		case 180: dx = 1 - sx, dy = 1 - sy; break;
		case 270: dx = sy, dy = 1 - sx; break;
		}
		const uint8_t *px = dst + (size_t)(dy * oh) * os + (size_t)(dx * ow) * 4;
		int ok = abs(px[2] - COLOR[q][0]) < 16 && abs(px[1] - COLOR[q][1]) < 16 && abs(px[0] - COLOR[q][2]) < 16;
		bad += !ok;
		if (print)
			printf("  %-5s quadrant at (%3.0f%%, %3.0f%%): RGB %3u,%3u,%3u %s\n", NAME[q], dx * 100, dy * 100,
			       px[2], px[1], px[0], ok ? "ok" : "WRONG");
	}
	return bad;
}

int main(int argc, char **argv)
{
	unsigned int iw = 640, ih = 480, ow = 1280, oh = 720;
	int rot = 0, sizes = 0;
	const char *dev = NULL, *ppm = NULL;
	for (int a = 1; a < argc; a++) {
		unsigned int w, h;
		if (!strncmp(argv[a], "/dev/", 5))
			dev = argv[a];
		else if (strstr(argv[a], ".ppm"))
			ppm = argv[a];
		else if (sscanf(argv[a], "%ux%u", &w, &h) == 2 && w && h) {
			if (sizes++ == 0)
				iw = w, ih = h;
			else
				ow = w, oh = h;
		} else
			rot = atoi(argv[a]);
	}
	if (rot % 90 || rot < 0 || rot >= 360) {
		fprintf(stderr, "rotation: 0, 90, 180 or 270\n");
		return 2;
	}
	char path[64] = "";
	int fd = dev ? open(dev, O_RDWR | O_CLOEXEC) : find_engine(path, sizeof(path));
	if (dev)
		snprintf(path, sizeof(path), "%s", dev);
	if (fd < 0) {
		fprintf(stderr, "no 2D engine taking 32-bit RGB\n");
		return 1;
	}
	struct v4l2_capability cap;
	if (xioctl(fd, VIDIOC_QUERYCAP, &cap) < 0) {
		fprintf(stderr, "%s is not a V4L2 device\n", path);
		return 1;
	}
	printf("%s: %s (%s)\n", path, cap.card, cap.driver);

	/* The rotation first: a driver may reset the formats when it changes,
	   so the formats are set after it and read back. */
	if (rot) {
		struct v4l2_control c = { .id = V4L2_CID_ROTATE, .value = rot };
		if (xioctl(fd, VIDIOC_S_CTRL, &c) < 0)
			die("V4L2_CID_ROTATE");
	}
	struct v4l2_format of = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE }, cf = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE };
	of.fmt.pix_mp.pixelformat = cf.fmt.pix_mp.pixelformat = FMT;
	of.fmt.pix_mp.width = iw, of.fmt.pix_mp.height = ih;
	cf.fmt.pix_mp.width = ow, cf.fmt.pix_mp.height = oh;
	of.fmt.pix_mp.num_planes = cf.fmt.pix_mp.num_planes = 1;
	if (xioctl(fd, VIDIOC_S_FMT, &of) < 0 || xioctl(fd, VIDIOC_S_FMT, &cf) < 0)
		die("S_FMT");
	if (xioctl(fd, VIDIOC_G_FMT, &of) < 0 || xioctl(fd, VIDIOC_G_FMT, &cf) < 0)
		die("G_FMT");
	iw = of.fmt.pix_mp.width, ih = of.fmt.pix_mp.height;
	ow = cf.fmt.pix_mp.width, oh = cf.fmt.pix_mp.height;
	unsigned int is = of.fmt.pix_mp.plane_fmt[0].bytesperline, os = cf.fmt.pix_mp.plane_fmt[0].bytesperline;

	size_t ilen, olen;
	uint8_t *src = one_buffer(fd, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, &ilen);
	uint8_t *dst = one_buffer(fd, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, &olen);
	for (unsigned int y = 0; y < ih; y++)  /* quadrants: red | green / blue | white */
		for (unsigned int x = 0; x < iw; x++) {
			const uint8_t *c = COLOR[(y >= ih / 2) * 2 + (x >= iw / 2)];
			uint8_t *p = src + (size_t)y * is + x * 4;
			p[0] = c[2], p[1] = c[1], p[2] = c[0], p[3] = 0xff;
		}
	memset(dst, 0, olen);

	struct v4l2_plane ip = { .bytesused = of.fmt.pix_mp.plane_fmt[0].sizeimage }, op = { 0 };
	struct v4l2_buffer ib = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, .memory = V4L2_MEMORY_MMAP, .m.planes = &ip, .length = 1 };
	struct v4l2_buffer ob = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, .memory = V4L2_MEMORY_MMAP, .m.planes = &op, .length = 1 };
	if (xioctl(fd, VIDIOC_QBUF, &ib) < 0 || xioctl(fd, VIDIOC_QBUF, &ob) < 0)
		die("QBUF");
	int ot = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, ct = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	if (xioctl(fd, VIDIOC_STREAMON, &ot) < 0 || xioctl(fd, VIDIOC_STREAMON, &ct) < 0)
		die("STREAMON");
	struct pollfd p = { .fd = fd, .events = POLLIN };
	if (poll(&p, 1, 2000) <= 0) {
		fprintf(stderr, "no result within 2 s\n");
		return 1;
	}
	if (xioctl(fd, VIDIOC_DQBUF, &ob) < 0)
		die("DQBUF capture");
	xioctl(fd, VIDIOC_DQBUF, &ib);
	printf("%ux%u -> %ux%u, rotated %d\n", iw, ih, ow, oh, rot);

	/* Where each source quadrant must land. V4L2 does not say which way
	   V4L2_CID_ROTATE turns, and drivers differ, so a quarter turn is checked
	   both ways and the direction the engine took is reported. */
	int cw_bad = check(dst, ow, oh, os, rot, 0);
	int ccw_bad = rot % 180 ? check(dst, ow, oh, os, (360 - rot) % 360, 0) : cw_bad;
	int use = (ccw_bad < cw_bad) ? (360 - rot) % 360 : rot;  /* counter-clockwise by rot = clockwise by 360 - rot */
	int bad = check(dst, ow, oh, os, use, 1);
	if (rot % 180 && !bad)
		printf("  the engine turned %s\n", use == rot ? "clockwise" : "counter-clockwise");
	if (ppm) {
		FILE *f = fopen(ppm, "wb");
		if (f) {
			fprintf(f, "P6\n%u %u\n255\n", ow, oh);
			for (unsigned int y = 0; y < oh; y++)
				for (unsigned int x = 0; x < ow; x++) {
					const uint8_t *q = dst + (size_t)y * os + x * 4;
					uint8_t rgb[3] = { q[2], q[1], q[0] };
					fwrite(rgb, 1, 3, f);
				}
			fclose(f);
			printf("wrote %s\n", ppm);
		}
	}
	xioctl(fd, VIDIOC_STREAMOFF, &ct);
	xioctl(fd, VIDIOC_STREAMOFF, &ot);
	close(fd);
	return bad ? 1 : 0;
}
