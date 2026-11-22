// SPDX-License-Identifier: MIT
/*
 * encode: hardware video encode through a V4L2 stateful (memory-to-memory)
 * encoder. Raw NV12 frames in, an H.264 or HEVC elementary stream out, with
 * the drain handshake the kernel's encoder interface defines
 * (Documentation/userspace-api/media/v4l/dev-encoder.rst).
 *
 *   encode <h264|hevc> <in.nv12> <width> <height> <out> [fps] [bitrate] [/dev/videoN]
 *
 * e.g. make a test input with
 *   ffmpeg -f lavfi -i testsrc2=size=1280x720:rate=30 -frames 60 -pix_fmt nv12 -f rawvideo in.nv12
 * and check the result with `ffprobe -count_frames out.h264`.
 *
 * Without a device argument it finds the encoder that produces the format.
 *
 * Build: cc -O2 -Wall -o encode encode.c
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

#define NBUF 4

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

/* An encoder: a CAPTURE_MPLANE queue that lists `fourcc` as a coded format. */
static int find_encoder(uint32_t fourcc, char *path, size_t n)
{
	glob_t g;
	int fd = -1;
	if (glob("/dev/video*", 0, NULL, &g) != 0)
		return -1;
	for (size_t i = 0; i < g.gl_pathc && fd < 0; i++) {
		int f = open(g.gl_pathv[i], O_RDWR | O_NONBLOCK | O_CLOEXEC);
		if (f < 0)
			continue;
		struct v4l2_fmtdesc d = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE };
		for (d.index = 0; xioctl(f, VIDIOC_ENUM_FMT, &d) == 0; d.index++)
			if (d.pixelformat == fourcc && (d.flags & V4L2_FMT_FLAG_COMPRESSED)) {
				snprintf(path, n, "%s", g.gl_pathv[i]);
				fd = f;
				break;
			}
		if (fd < 0)
			close(f);
	}
	globfree(&g);
	return fd;
}

struct buf {
	void *addr[VIDEO_MAX_PLANES];
	size_t len[VIDEO_MAX_PLANES];
};

static unsigned int setup_queue(int fd, enum v4l2_buf_type type, struct buf *b, unsigned int planes)
{
	struct v4l2_requestbuffers rb = { .count = NBUF, .type = type, .memory = V4L2_MEMORY_MMAP };
	if (xioctl(fd, VIDIOC_REQBUFS, &rb) < 0)
		die("REQBUFS");
	if (rb.count > NBUF) {  /* a driver may hand back more buffers than asked for */
		fprintf(stderr, "the encoder allocated %u buffers; this program holds %d\n", rb.count, NBUF);
		exit(1);
	}
	for (unsigned int i = 0; i < rb.count; i++) {
		struct v4l2_plane pl[VIDEO_MAX_PLANES];
		struct v4l2_buffer vb = { .type = type, .memory = V4L2_MEMORY_MMAP, .index = i,
					  .m.planes = pl, .length = planes };
		if (xioctl(fd, VIDIOC_QUERYBUF, &vb) < 0)
			die("QUERYBUF");
		for (unsigned int p = 0; p < planes; p++) {
			b[i].len[p] = pl[p].length;
			b[i].addr[p] = mmap(NULL, pl[p].length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, pl[p].m.mem_offset);
			if (b[i].addr[p] == MAP_FAILED)
				die("mmap");
		}
	}
	return rb.count;
}

/* One NV12 frame from the file into a raw buffer, honouring the driver's
 * stride and plane layout. 0 at the end of the file. */
static int read_frame(FILE *in, struct buf *b, const struct v4l2_format *f, unsigned int w, unsigned int h)
{
	unsigned int stride = f->fmt.pix_mp.plane_fmt[0].bytesperline;
	uint8_t *y = b->addr[0];
	uint8_t *uv = f->fmt.pix_mp.num_planes > 1 ? b->addr[1] : y + (size_t)stride * f->fmt.pix_mp.height;
	unsigned int uv_stride = f->fmt.pix_mp.num_planes > 1 ? f->fmt.pix_mp.plane_fmt[1].bytesperline : stride;
	for (unsigned int r = 0; r < h; r++)
		if (fread(y + (size_t)r * stride, 1, w, in) != w)
			return 0;
	for (unsigned int r = 0; r < h / 2; r++)
		if (fread(uv + (size_t)r * uv_stride, 1, w, in) != w)
			return 0;
	return 1;
}

int main(int argc, char **argv)
{
	if (argc < 6) {
		fprintf(stderr, "usage: encode h264|hevc in.nv12 width height out [fps] [bitrate] [/dev/videoN]\n");
		return 2;
	}
	if (strcmp(argv[1], "h264") && strcmp(argv[1], "hevc")) {
		fprintf(stderr, "codec must be h264 or hevc\n");
		return 2;
	}
	uint32_t fourcc = !strcmp(argv[1], "hevc") ? V4L2_PIX_FMT_HEVC : V4L2_PIX_FMT_H264;
	unsigned int w = atoi(argv[3]), h = atoi(argv[4]);
	unsigned int fps = argc > 6 ? atoi(argv[6]) : 30;
	int bitrate = argc > 7 ? atoi(argv[7]) : 4000000;
	if (!w || !h || w % 2 || h % 2 || !fps || bitrate <= 0) {
		fprintf(stderr, "width and height must be even and non-zero, fps and bitrate positive\n");
		return 2;
	}
	FILE *in = fopen(argv[2], "rb"), *out = fopen(argv[5], "wb");
	if (!in || !out)
		die(!in ? argv[2] : argv[5]);

	char path[64] = "";
	int fd;
	if (argc > 8) {
		snprintf(path, sizeof(path), "%s", argv[8]);
		fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	} else
		fd = find_encoder(fourcc, path, sizeof(path));
	if (fd < 0) {
		fprintf(stderr, "no encoder for %s\n", argv[1]);
		return 1;
	}
	struct v4l2_capability cap;
	if (xioctl(fd, VIDIOC_QUERYCAP, &cap) < 0) {
		fprintf(stderr, "%s is not a V4L2 device\n", path);
		return 1;
	}
	printf("%s: %s (%s)\n", path, cap.card, cap.driver);

	/* The coded format first (CAPTURE), then the raw format (OUTPUT). */
	struct v4l2_format cf = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE };
	cf.fmt.pix_mp.pixelformat = fourcc;
	cf.fmt.pix_mp.width = w;
	cf.fmt.pix_mp.height = h;
	cf.fmt.pix_mp.num_planes = 1;
	cf.fmt.pix_mp.plane_fmt[0].sizeimage = w * h * 3 / 2;
	if (xioctl(fd, VIDIOC_S_FMT, &cf) < 0)
		die("S_FMT capture");
	if (cf.fmt.pix_mp.pixelformat != fourcc) {  /* S_FMT substitutes a format it has */
		fprintf(stderr, "%s does not encode %s\n", path, argv[1]);
		return 1;
	}

	/* NV12 in one plane or two: whichever the encoder lists first */
	struct v4l2_format of = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE };
	struct v4l2_fmtdesc d = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE };
	uint32_t raw = 0;
	for (d.index = 0; xioctl(fd, VIDIOC_ENUM_FMT, &d) == 0; d.index++)
		if (d.pixelformat == V4L2_PIX_FMT_NV12M || d.pixelformat == V4L2_PIX_FMT_NV12) {
			raw = d.pixelformat;
			break;
		}
	if (!raw) {
		fprintf(stderr, "the encoder takes neither NV12 nor NV12M\n");
		return 1;
	}
	of.fmt.pix_mp.pixelformat = raw;
	of.fmt.pix_mp.width = w;
	of.fmt.pix_mp.height = h;
	if (xioctl(fd, VIDIOC_S_FMT, &of) < 0)
		die("S_FMT output");
	if (of.fmt.pix_mp.width < w || of.fmt.pix_mp.height < h || of.fmt.pix_mp.plane_fmt[0].bytesperline < w) {
		fprintf(stderr, "the encoder takes at most %ux%u, not %ux%u\n", of.fmt.pix_mp.width, of.fmt.pix_mp.height, w, h);
		return 1;
	}
	/* The picture is w x h even when the encoder pads the buffer (1080 lines
	   to 1088, say): the crop says which part is the picture. */
	struct v4l2_selection sel = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT, .target = V4L2_SEL_TGT_CROP,
				      .r = { 0, 0, w, h } };
	xioctl(fd, VIDIOC_S_SELECTION, &sel);  /* optional: an encoder that does not pad has none */
	printf("raw in: %c%c%c%c %ux%u, %u plane(s), stride %u\n", raw & 0xff, (raw >> 8) & 0xff, (raw >> 16) & 0xff,
	       raw >> 24, of.fmt.pix_mp.width, of.fmt.pix_mp.height, of.fmt.pix_mp.num_planes,
	       of.fmt.pix_mp.plane_fmt[0].bytesperline);

	struct v4l2_streamparm parm = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE };
	parm.parm.output.timeperframe = (struct v4l2_fract){ 1, fps };
	xioctl(fd, VIDIOC_S_PARM, &parm);  /* optional: not every encoder takes it */
	struct v4l2_control ctl = { .id = V4L2_CID_MPEG_VIDEO_BITRATE, .value = bitrate };
	xioctl(fd, VIDIOC_S_CTRL, &ctl);   /* optional likewise */

	struct buf ob[NBUF], cb[NBUF];
	unsigned int nout = setup_queue(fd, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, ob, of.fmt.pix_mp.num_planes);
	unsigned int ncap = setup_queue(fd, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, cb, 1);
	for (unsigned int i = 0; i < ncap; i++) {
		struct v4l2_plane pl = { 0 };
		struct v4l2_buffer vb = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, .memory = V4L2_MEMORY_MMAP,
					  .index = i, .m.planes = &pl, .length = 1 };
		if (xioctl(fd, VIDIOC_QBUF, &vb) < 0)
			die("QBUF capture");
	}
	int ot = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, ct = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	if (xioctl(fd, VIDIOC_STREAMON, &ot) < 0 || xioctl(fd, VIDIOC_STREAMON, &ct) < 0)
		die("STREAMON");

	unsigned int planes = of.fmt.pix_mp.num_planes;
	int eof = 0, stop_sent = 0, done = 0, sent = 0, packets = 0;
	size_t bytes = 0;
	/* prime every raw buffer */
	for (unsigned int i = 0; i < nout && !eof; i++) {
		if (!read_frame(in, &ob[i], &of, w, h)) {
			eof = 1;
			break;
		}
		struct v4l2_plane pl[VIDEO_MAX_PLANES];
		memset(pl, 0, sizeof(pl));
		for (unsigned int p = 0; p < planes; p++)
			pl[p].bytesused = of.fmt.pix_mp.plane_fmt[p].sizeimage;
		struct v4l2_buffer vb = { .type = ot, .memory = V4L2_MEMORY_MMAP, .index = i, .m.planes = pl, .length = planes };
		if (xioctl(fd, VIDIOC_QBUF, &vb) < 0)
			die("QBUF output");
		sent++;
	}
	while (!done) {
		if (eof && !stop_sent) {  /* every frame queued: drain */
			struct v4l2_encoder_cmd cmd = { .cmd = V4L2_ENC_CMD_STOP };
			if (xioctl(fd, VIDIOC_ENCODER_CMD, &cmd) < 0)
				die("ENCODER_CMD stop");
			stop_sent = 1;
		}
		struct pollfd p = { .fd = fd, .events = POLLIN | POLLOUT };
		int r = poll(&p, 1, 5000);
		if (r == 0) {
			fprintf(stderr, "encoder timed out after %d packets\n", packets);
			return 1;
		}
		if (r < 0)
			die("poll");
		if (p.revents & POLLOUT) {  /* a raw buffer came back: the next frame */
			struct v4l2_plane pl[VIDEO_MAX_PLANES];
			struct v4l2_buffer vb = { .type = ot, .memory = V4L2_MEMORY_MMAP, .m.planes = pl, .length = planes };
			while (xioctl(fd, VIDIOC_DQBUF, &vb) == 0) {
				if (eof || !read_frame(in, &ob[vb.index], &of, w, h)) {
					eof = 1;
					continue;
				}
				for (unsigned int q = 0; q < planes; q++)
					pl[q].bytesused = of.fmt.pix_mp.plane_fmt[q].sizeimage;
				if (xioctl(fd, VIDIOC_QBUF, &vb) < 0)
					die("QBUF output");
				sent++;
			}
		}
		if (p.revents & POLLIN) {  /* coded data */
			struct v4l2_plane pl;
			struct v4l2_buffer vb = { .type = ct, .memory = V4L2_MEMORY_MMAP, .m.planes = &pl, .length = 1 };
			while (xioctl(fd, VIDIOC_DQBUF, &vb) == 0) {
				if (pl.bytesused) {
					fwrite((uint8_t *)cb[vb.index].addr[0] + pl.data_offset, 1, pl.bytesused - pl.data_offset, out);
					bytes += pl.bytesused - pl.data_offset;
					packets++;
				}
				if (vb.flags & V4L2_BUF_FLAG_LAST) {
					done = 1;
					break;
				}
				pl.bytesused = 0;
				if (xioctl(fd, VIDIOC_QBUF, &vb) < 0)
					die("QBUF capture");
			}
			if (errno == EPIPE)
				done = 1;
		}
	}
	printf("encoded %d frame(s) into %d packet(s), %zu bytes, %s\n", sent, packets, bytes, argv[5]);
	xioctl(fd, VIDIOC_STREAMOFF, &ct);
	xioctl(fd, VIDIOC_STREAMOFF, &ot);
	fclose(out);
	fclose(in);
	close(fd);
	return packets ? 0 : 1;
}
