// SPDX-License-Identifier: MIT
/*
 * decode: hardware video decode through a V4L2 stateful (memory-to-memory)
 * decoder -- the interface of the Amlogic video decoder. Compressed stream in,
 * NV12 frames out, with the source-change and end-of-stream handshakes the
 * kernel's decoder interface defines
 * (Documentation/userspace-api/media/v4l/dev-decoder.rst).
 *
 *   decode <h264|hevc|vp9|mpeg2|mpeg4|mjpeg> <in> <out.yuv> [WxH] [/dev/videoN]
 *
 *   in: H.264 / HEVC / MPEG-2 / MPEG-4 Part 2 as an elementary stream, cut
 *       at picture starts; VP9 as IVF and MJPEG as concatenated JPEGs. Every
 *       format goes one picture per buffer.
 *   WxH: the stream's size, for a format the decoder does not size itself
 *       (it lists the format without V4L2_FMT_FLAG_DYN_RESOLUTION); the
 *       program says when it needs it.
 *   out: every decoded frame cropped to the visible picture, NV12 (or
 *       I420 where the decoder only offers planar output, as for MJPEG) --
 *       the same layout as `ffmpeg -i in -f rawvideo -pix_fmt nv12 out`
 *       (for MJPEG `-pix_fmt yuvj420p`: JPEG is full range, and yuv420p
 *       would rescale it), so the two can be compared directly.
 *
 * Without a device argument it finds the decoder that accepts the format.
 * (A decoder listing a format as parsed slices -- "H.264 Parsed Slice Data"
 * -- is stateless: drive it with GStreamer's v4l2sl* elements instead; see
 * this example's README.)
 *
 * Build: cc -O2 -Wall -o decode decode.c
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
#include <sys/stat.h>
#include <unistd.h>

#define NOUT 4
#define CHUNK (256 * 1024)
#define MAXCAP 32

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

/* A decoder (OUTPUT_MPLANE queue) that lists `fourcc` as a coded format. */
static int find_decoder(uint32_t fourcc, char *path, size_t n)
{
	glob_t g;
	int fd = -1;
	if (glob("/dev/video*", 0, NULL, &g) != 0)
		return -1;
	for (size_t i = 0; i < g.gl_pathc && fd < 0; i++) {
		int f = open(g.gl_pathv[i], O_RDWR | O_NONBLOCK | O_CLOEXEC);
		if (f < 0)
			continue;
		struct v4l2_fmtdesc d = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE };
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

static void map_bufs(int fd, enum v4l2_buf_type type, struct buf *b, unsigned int count, unsigned int planes)
{
	for (unsigned int i = 0; i < count; i++) {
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
}

enum framing { PICTURES, IVF, JPEGS };

/*
 * Elementary streams are cut into whole pictures, one per buffer: this
 * decoder needs a buffer to hold exactly one coded picture (with any
 * parameter sets or headers in front of it). A picture starts at its first
 * slice; headers seen after a picture's slices belong to the next one.
 */
enum codec { C_H264, C_HEVC, C_MPEG2, C_MPEG4, C_OTHER };
static enum codec es_codec;
static uint8_t *es_buf;
static size_t es_len, es_pos;

/* What the unit starting at p (just after its 00 00 01) is: 2 starts a
 * picture, 1 is a header that goes in front of a picture, 0 is part of the
 * current picture. */
static int unit_kind(const uint8_t *p, size_t left)
{
	if (left < 3)
		return 0;
	switch (es_codec) {
	case C_H264: {
		int t = p[0] & 0x1f;
		if (t == 1 || t == 5)               /* slice: first_mb_in_slice == 0 starts a picture */
			return (p[1] & 0x80) ? 2 : 0;
		return (t == 6 || t == 7 || t == 8 || t == 9) ? 1 : 0;  /* SEI, SPS, PPS, AUD */
	}
	case C_HEVC: {
		int t = (p[0] >> 1) & 0x3f;
		if (t < 32)                         /* VCL: first_slice_segment_in_pic_flag */
			return (p[2] & 0x80) ? 2 : 0;
		return (t >= 32 && t <= 35) || t == 39 ? 1 : 0;  /* VPS SPS PPS AUD prefix-SEI */
	}
	case C_MPEG2:
		if (p[0] == 0x00)                   /* picture start code */
			return 2;
		return (p[0] == 0xb3 || p[0] == 0xb8) ? 1 : 0;  /* sequence header, GOP */
	case C_MPEG4:
		if (p[0] == 0xb6)                   /* VOP */
			return 2;
		return (p[0] == 0xb0 || p[0] == 0xb5 || p[0] <= 0x2f || p[0] == 0xb3) ? 1 : 0;  /* VOS, VO, VOL, GOV */
	default:
		return 0;
	}
}

static size_t next_start(size_t from)
{
	for (size_t i = from; i + 3 <= es_len; i++)
		if (es_buf[i] == 0 && es_buf[i + 1] == 0 && es_buf[i + 2] == 1)
			return i;
	return es_len;
}

/* The next picture with its headers: [es_pos, end). */
static size_t next_picture(uint8_t *dst, size_t cap)
{
	if (es_pos >= es_len)
		return 0;
	size_t start = es_pos, i = next_start(es_pos);
	int seen_pic = 0;
	while (i < es_len) {
		int k = unit_kind(es_buf + i + 3, es_len - i - 3);
		if (seen_pic && k != 0)             /* a header or a new picture: this one ends */
			break;
		if (k == 2)
			seen_pic = 1;
		i = next_start(i + 3);
	}
	size_t n = i - start;
	if (n > cap) {
		fprintf(stderr, "a %zu-byte picture exceeds the %zu-byte buffer\n", n, cap);
		exit(1);
	}
	memcpy(dst, es_buf + start, n);
	es_pos = i;
	return n;
}

static void put_byte(uint8_t *dst, size_t *n, size_t cap, int c)
{
	if (*n >= cap) {
		fprintf(stderr, "a JPEG larger than the %zu-byte buffer\n", cap);
		exit(1);
	}
	dst[(*n)++] = c;
}

/* One JPEG, from its start-of-image marker to its end-of-image marker,
 * walking the marker segments by their lengths (so an EXIF thumbnail, a JPEG
 * inside an APPn segment, cannot end the frame early). */
static size_t next_jpeg(FILE *in, uint8_t *dst, size_t cap)
{
	int c, prev = -1;
	size_t n = 0;
	while ((c = getc(in)) != EOF) {  /* find FF D8 */
		if (prev == 0xff && c == 0xd8)
			break;
		prev = c;
	}
	if (c == EOF)
		return 0;
	put_byte(dst, &n, cap, 0xff);
	put_byte(dst, &n, cap, 0xd8);
	int m = -1;  /* a marker already read (after scan data), else -1 */
	for (;;) {
		if (m < 0) {
			if ((c = getc(in)) != 0xff)  /* each segment starts FF xx */
				return 0;
			while ((m = getc(in)) == 0xff)  /* fill bytes */
				;
			if (m == EOF)
				return 0;
			put_byte(dst, &n, cap, 0xff);
		}
		put_byte(dst, &n, cap, m);
		if (m == 0xd9)  /* end of image */
			return n;
		int hi = getc(in), lo = getc(in);
		if (lo == EOF)
			return 0;
		put_byte(dst, &n, cap, hi);
		put_byte(dst, &n, cap, lo);
		for (int len = (hi << 8 | lo) - 2; len > 0; len--)  /* the segment, by its length */
			put_byte(dst, &n, cap, getc(in));
		int was_scan = m == 0xda;
		m = -1;
		if (!was_scan)
			continue;
		/* after start-of-scan, entropy-coded data up to the next marker that
		   is neither a stuffed FF 00 nor a restart (FF D0-D7); that marker's
		   FF is already copied, and it is handled on the next turn */
		prev = -1;
		while ((c = getc(in)) != EOF) {
			if (prev == 0xff && c == 0xff)  /* fill bytes before a marker */
				continue;
			if (prev == 0xff && c != 0x00 && (c < 0xd0 || c > 0xd7)) {
				m = c;
				break;
			}
			put_byte(dst, &n, cap, c);
			prev = c;
		}
		if (c == EOF)
			return 0;
	}
}

/* The next piece of input: one picture of an elementary stream, one IVF
 * frame or one JPEG.
 * Returns the byte count, 0 at the end. */
static size_t next_input(FILE *in, enum framing fr, uint8_t *dst, size_t cap)
{
	if (fr == PICTURES)
		return next_picture(dst, cap);
	if (fr == JPEGS)
		return next_jpeg(in, dst, cap);
	for (;;) {
		uint8_t hdr[12];
		if (fread(hdr, 1, 12, in) != 12)
			return 0;
		uint32_t size = hdr[0] | hdr[1] << 8 | hdr[2] << 16 | (uint32_t)hdr[3] << 24;
		if (size > cap) {
			fprintf(stderr, "IVF frame of %u bytes exceeds the %zu-byte buffer\n", size, cap);
			exit(1);
		}
		if (!size)  /* an empty (dropped) frame: nothing to decode, read on */
			continue;
		return fread(dst, 1, size, in);
	}
}

int main(int argc, char **argv)
{
	if (argc < 4) {
		fprintf(stderr, "usage: decode h264|hevc|vp9|mpeg2|mpeg4|mjpeg in out.yuv [WxH] [/dev/videoN]\n");
		return 2;
	}
	uint32_t fourcc;
	enum framing fr = PICTURES;
	unsigned int size_w = 0, size_h = 0;
	const char *dev = NULL;
	for (int a = 4; a < argc; a++) {
		if (argv[a][0] == '/')
			dev = argv[a];
		else if (sscanf(argv[a], "%ux%u", &size_w, &size_h) != 2) {
			fprintf(stderr, "bad argument %s\n", argv[a]);
			return 2;
		}
	}
	es_codec = C_OTHER;
	if (!strcmp(argv[1], "h264"))
		fourcc = V4L2_PIX_FMT_H264, es_codec = C_H264;
	else if (!strcmp(argv[1], "mpeg2"))
		fourcc = V4L2_PIX_FMT_MPEG2, es_codec = C_MPEG2;
	else if (!strcmp(argv[1], "hevc"))
		fourcc = V4L2_PIX_FMT_HEVC, es_codec = C_HEVC;
	else if (!strcmp(argv[1], "vp9"))
		fourcc = V4L2_PIX_FMT_VP9, fr = IVF;
	else if (!strcmp(argv[1], "mpeg4"))
		fourcc = V4L2_PIX_FMT_MPEG4, es_codec = C_MPEG4;
	else if (!strcmp(argv[1], "mjpeg"))
		fourcc = V4L2_PIX_FMT_MJPEG, fr = JPEGS;
	else {
		fprintf(stderr, "unknown codec %s\n", argv[1]);
		return 2;
	}
	FILE *in = fopen(argv[2], "rb"), *out = fopen(argv[3], "wb");
	if (!in || !out)
		die(!in ? argv[2] : argv[3]);
	struct stat st;
	if (fstat(fileno(in), &st) < 0 || !S_ISREG(st.st_mode)) {  /* it is read whole, or seeked */
		fprintf(stderr, "%s: the input must be a regular file, not a pipe\n", argv[2]);
		return 2;
	}
	if (fr == IVF) {  /* the IVF file header: "DKIF", then its length at bytes 6-7 */
		uint8_t h[8];
		if (fread(h, 1, 8, in) != 8 || memcmp(h, "DKIF", 4)) {
			fprintf(stderr, "%s is not an IVF file\n", argv[2]);
			return 1;
		}
		fseek(in, h[6] | h[7] << 8, SEEK_SET);
	}
	if (fr == PICTURES) {  /* an elementary stream: read it whole, to cut at picture starts */
		fseek(in, 0, SEEK_END);
		long sz = ftell(in);
		rewind(in);
		es_buf = malloc(sz > 0 ? sz : 1);
		if (!es_buf || fread(es_buf, 1, sz, in) != (size_t)sz)
			die("reading the stream");
		es_len = sz;
	}

	char path[64] = "";
	int fd;
	if (dev) {
		snprintf(path, sizeof(path), "%s", dev);
		fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	} else
		fd = find_decoder(fourcc, path, sizeof(path));
	if (fd < 0) {
		fprintf(stderr, "no decoder for %s\n", argv[1]);
		return 1;
	}
	struct v4l2_capability cap;
	if (xioctl(fd, VIDIOC_QUERYCAP, &cap) < 0) {
		fprintf(stderr, "%s is not a V4L2 device\n", path);
		return 1;
	}
	printf("%s: %s (%s)\n", path, cap.card, cap.driver);

	/* Does the decoder find the stream's size itself for this format? */
	int dyn = 0;
	struct v4l2_fmtdesc fd_desc = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE };
	for (fd_desc.index = 0; xioctl(fd, VIDIOC_ENUM_FMT, &fd_desc) == 0; fd_desc.index++)
		if (fd_desc.pixelformat == fourcc)
			dyn = !!(fd_desc.flags & V4L2_FMT_FLAG_DYN_RESOLUTION);
	if (!dyn && !size_w) {
		fprintf(stderr, "this decoder needs the stream's size for %s: add WIDTHxHEIGHT\n", argv[1]);
		return 2;
	}

	/* OUTPUT queue: the compressed stream. */
	struct v4l2_format of = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE };
	of.fmt.pix_mp.pixelformat = fourcc;
	/* the size given, else a hint: the stream's own size comes back in the source change */
	of.fmt.pix_mp.width = size_w ? size_w : 1920;
	of.fmt.pix_mp.height = size_h ? size_h : 1080;
	of.fmt.pix_mp.num_planes = 1;
	of.fmt.pix_mp.plane_fmt[0].sizeimage = CHUNK;
	if (xioctl(fd, VIDIOC_S_FMT, &of) < 0)
		die("S_FMT output");
	if (of.fmt.pix_mp.pixelformat != fourcc) {  /* S_FMT substitutes a format it has */
		fprintf(stderr, "%s does not decode %s\n", path, argv[1]);
		return 1;
	}
	size_t in_cap = of.fmt.pix_mp.plane_fmt[0].sizeimage;

	struct v4l2_event_subscription sub = { .type = V4L2_EVENT_SOURCE_CHANGE };
	if (xioctl(fd, VIDIOC_SUBSCRIBE_EVENT, &sub) < 0)
		die("SUBSCRIBE source change");
	sub.type = V4L2_EVENT_EOS;
	xioctl(fd, VIDIOC_SUBSCRIBE_EVENT, &sub);  /* optional; the LAST flag is what ends the stream */

	struct v4l2_requestbuffers rb = { .count = NOUT, .type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE,
					  .memory = V4L2_MEMORY_MMAP };
	if (xioctl(fd, VIDIOC_REQBUFS, &rb) < 0)
		die("REQBUFS output");
	unsigned int nout = rb.count;
	struct buf obuf[NOUT * 2];
	if (nout > NOUT * 2) {  /* a driver may hand back more buffers than asked for */
		fprintf(stderr, "the decoder allocated %u stream buffers; this program holds %d\n", nout, NOUT * 2);
		return 1;
	}
	map_bufs(fd, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, obuf, nout, 1);
	int otype = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	if (xioctl(fd, VIDIOC_STREAMON, &otype) < 0)
		die("STREAMON output");

	/* Fill every OUTPUT buffer, then keep refilling as the decoder returns them. */
	/* A format the decoder sizes itself (DYN_RESOLUTION) announces its size in
	   a source-change event; for the others the size given is the size, and
	   the frame queue is set up at once. */
	int in_eof = 0, stop_sent = 0, cap_on = 0, done = 0, frames = 0, errors = 0, planar = 0;
	int need_capture = !dyn;
	unsigned int queued_out = 0, ncap = 0, cap_planes = 1, width = 0, height = 0;
	struct v4l2_format cf = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE };
	struct v4l2_rect crop = { 0 };
	struct buf cbuf[MAXCAP];

	for (unsigned int i = 0; i < nout && !in_eof; i++) {
		size_t len = next_input(in, fr, obuf[i].addr[0], in_cap);
		if (!len) {
			in_eof = 1;
			break;
		}
		struct v4l2_plane pl = { .bytesused = len };
		struct v4l2_buffer vb = { .type = otype, .memory = V4L2_MEMORY_MMAP, .index = i,
					  .m.planes = &pl, .length = 1 };
		if (xioctl(fd, VIDIOC_QBUF, &vb) < 0)
			die("QBUF output");
		queued_out++;
	}

	int err_waits = 0;
	while (!done) {
		struct pollfd p = { .fd = fd, .events = POLLIN | POLLOUT | POLLPRI };
		int setup_now = need_capture && !cap_on;  /* don't wait before the frame queue exists */
		int r = poll(&p, 1, setup_now ? 0 : 5000);
		if (r == 0 && !setup_now) {
			if (!cap_on)  /* never told the stream's format */
				fprintf(stderr, "the decoder found no %s stream in %s\n", argv[1], argv[2]);
			else
				fprintf(stderr, "decoder timed out after %d frames\n", frames);
			return 1;
		}
		if (r < 0)
			die("poll");
		if (p.revents & POLLPRI) {  /* an event: the stream's format is known */
			struct v4l2_event ev;
			while (xioctl(fd, VIDIOC_DQEVENT, &ev) == 0) {
				if (ev.type != V4L2_EVENT_SOURCE_CHANGE ||
				    !(ev.u.src_change.changes & V4L2_EVENT_SRC_CH_RESOLUTION))
					continue;
				if (cap_on) {  /* a resolution change mid-stream: the simple path */
					fprintf(stderr, "resolution change mid-stream is not handled here\n");
					return 1;
				}
				need_capture = 1;
			}
		}
		/* The input is all sent and every stream buffer is back, so poll
		   reports POLLERR at once and keeps doing so; the source-change event
		   may still be on its way. Wait for it, a tenth of a second at a time,
		   for up to 5 s before deciding the decoder found no stream. */
		if ((p.revents & POLLERR) && !cap_on && !need_capture && in_eof && !queued_out) {
			if (++err_waits > 50) {
				fprintf(stderr, "the decoder found no %s stream in %s\n", argv[1], argv[2]);
				return 1;
			}
			usleep(100000);
			continue;
		}
		if (need_capture && !cap_on) {  /* set up the decoded-frame (CAPTURE) queue */
			{
				int ctype = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
				if (xioctl(fd, VIDIOC_G_FMT, &cf) < 0)
					die("G_FMT capture");
				/* the first output format we can write: NV12 (two planes or one),
				   else planar 4:2:0 */
				static const uint32_t want[] = { V4L2_PIX_FMT_NV12M, V4L2_PIX_FMT_NV12,
								 V4L2_PIX_FMT_YUV420M, V4L2_PIX_FMT_YUV420 };
				int picked = 0;
				for (unsigned int w = 0; w < 4 && !picked; w++) {
					struct v4l2_fmtdesc d = { .type = ctype };
					for (d.index = 0; xioctl(fd, VIDIOC_ENUM_FMT, &d) == 0; d.index++)
						if (d.pixelformat == want[w]) {
							cf.fmt.pix_mp.pixelformat = want[w];
							if (xioctl(fd, VIDIOC_S_FMT, &cf) < 0)
								die("S_FMT capture");
							picked = 1;
							break;
						}
				}
				if (!picked) {
					fprintf(stderr, "the decoder offers no NV12 or YUV 4:2:0 output\n");
					return 1;
				}
				planar = cf.fmt.pix_mp.pixelformat == V4L2_PIX_FMT_YUV420M ||
					 cf.fmt.pix_mp.pixelformat == V4L2_PIX_FMT_YUV420;
				struct v4l2_selection sel = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .target = V4L2_SEL_TGT_COMPOSE };
				if (xioctl(fd, VIDIOC_G_SELECTION, &sel) == 0)
					crop = sel.r;
				else
					crop = (struct v4l2_rect){ 0, 0, cf.fmt.pix_mp.width, cf.fmt.pix_mp.height };
				width = cf.fmt.pix_mp.width;
				height = cf.fmt.pix_mp.height;
				cap_planes = cf.fmt.pix_mp.num_planes;
				struct v4l2_control mb = { .id = V4L2_CID_MIN_BUFFERS_FOR_CAPTURE };
				xioctl(fd, VIDIOC_G_CTRL, &mb);
				struct v4l2_requestbuffers crb = { .count = mb.value + 2 > 4 ? mb.value + 2 : 4,
								   .type = ctype, .memory = V4L2_MEMORY_MMAP };
				if (crb.count > MAXCAP)
					crb.count = MAXCAP;
				if (xioctl(fd, VIDIOC_REQBUFS, &crb) < 0)
					die("REQBUFS capture");
				ncap = crb.count;
				if (ncap > MAXCAP) {
					fprintf(stderr, "the decoder allocated %u frame buffers; this program holds %d\n", ncap, MAXCAP);
					return 1;
				}
				map_bufs(fd, ctype, cbuf, ncap, cap_planes);
				for (unsigned int i = 0; i < ncap; i++) {
					struct v4l2_plane pl[VIDEO_MAX_PLANES];
					memset(pl, 0, sizeof(pl));
					struct v4l2_buffer vb = { .type = ctype, .memory = V4L2_MEMORY_MMAP, .index = i,
								  .m.planes = pl, .length = cap_planes };
					if (xioctl(fd, VIDIOC_QBUF, &vb) < 0)
						die("QBUF capture");
				}
				if (xioctl(fd, VIDIOC_STREAMON, &ctype) < 0)
					die("STREAMON capture");
				cap_on = 1;
				err_waits = 0;  /* a fresh 5 s for errors once frames flow */
				printf("stream: %ux%u (visible %ux%u), %c%c%c%c, %u plane(s), %u capture buffers\n",
				       width, height, crop.width, crop.height, cf.fmt.pix_mp.pixelformat & 0xff,
				       (cf.fmt.pix_mp.pixelformat >> 8) & 0xff, (cf.fmt.pix_mp.pixelformat >> 16) & 0xff,
				       cf.fmt.pix_mp.pixelformat >> 24, cap_planes, ncap);
			}
		}

		if (p.revents & POLLOUT) {  /* an OUTPUT buffer came back: refill it */
			struct v4l2_plane pl;
			struct v4l2_buffer vb = { .type = otype, .memory = V4L2_MEMORY_MMAP, .m.planes = &pl, .length = 1 };
			while (xioctl(fd, VIDIOC_DQBUF, &vb) == 0) {
				queued_out--;
				size_t len = in_eof ? 0 : next_input(in, fr, obuf[vb.index].addr[0], in_cap);
				if (!len) {
					in_eof = 1;
					continue;
				}
				pl.bytesused = len;
				pl.data_offset = 0;
				if (xioctl(fd, VIDIOC_QBUF, &vb) < 0)
					die("QBUF output");
				queued_out++;
			}
		}
		if (in_eof && !stop_sent && cap_on) {  /* all input queued: drain */
			struct v4l2_decoder_cmd cmd = { .cmd = V4L2_DEC_CMD_STOP };
			if (xioctl(fd, VIDIOC_DECODER_CMD, &cmd) < 0)
				die("DECODER_CMD stop");
			stop_sent = 1;
		}

		if (cap_on && (p.revents & POLLIN)) {  /* decoded frames */
			struct v4l2_plane pl[VIDEO_MAX_PLANES];
			struct v4l2_buffer vb = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, .memory = V4L2_MEMORY_MMAP,
						  .m.planes = pl, .length = cap_planes };
			while (xioctl(fd, VIDIOC_DQBUF, &vb) == 0) {
				if (vb.flags & V4L2_BUF_FLAG_ERROR) {  /* the decoder could not produce it */
					errors++;
				} else if (pl[0].bytesused) {
					/* Y rows, then the chroma at half height -- interleaved CbCr
					   (NV12) or Cb then Cr (I420) -- in one plane or several,
					   written cropped to the visible size (an odd size rounds the
					   chroma up, as FFmpeg does) */
					unsigned int stride = cf.fmt.pix_mp.plane_fmt[0].bytesperline;
					unsigned int ch = (crop.height + 1) / 2, cw = (crop.width + 1) / 2;
					uint8_t *y = cbuf[vb.index].addr[0];
					for (unsigned int row = 0; row < crop.height; row++)
						fwrite(y + (size_t)(crop.top + row) * stride + crop.left, 1, crop.width, out);
					if (!planar) {
						uint8_t *uv = cap_planes > 1 ? cbuf[vb.index].addr[1] : y + (size_t)stride * height;
						unsigned int uvs = cap_planes > 1 ? cf.fmt.pix_mp.plane_fmt[1].bytesperline : stride;
						for (unsigned int row = 0; row < ch; row++)
							fwrite(uv + (size_t)(crop.top / 2 + row) * uvs + crop.left, 1, cw * 2, out);
					} else {
						unsigned int cs = cap_planes > 1 ? cf.fmt.pix_mp.plane_fmt[1].bytesperline : stride / 2;
						uint8_t *u = cap_planes > 1 ? cbuf[vb.index].addr[1] : y + (size_t)stride * height;
						uint8_t *v = cap_planes > 2 ? cbuf[vb.index].addr[2] : u + (size_t)cs * height / 2;
						for (int c = 0; c < 2; c++)
							for (unsigned int row = 0; row < ch; row++)
								fwrite((c ? v : u) + (size_t)(crop.top / 2 + row) * cs + crop.left / 2, 1,
								       cw, out);
					}
					frames++;
				}
				if (vb.flags & V4L2_BUF_FLAG_LAST) {
					done = 1;
					break;
				}
				if (xioctl(fd, VIDIOC_QBUF, &vb) < 0)
					die("QBUF capture");
			}
			if (done)  /* left on the LAST buffer: errno is stale */
				;
			else if (errno == EPIPE)  /* drained: nothing more will come */
				done = 1;
			else if (errno != EAGAIN) {  /* EIO: the decoder hit a fatal error */
				perror("DQBUF capture");
				return 1;
			}
		}
		/* POLLERR with nothing to dequeue once frames flow: the queue is in
		   error (or stopped) and poll will keep returning at once -- give it
		   the same 5 s as a silent decoder, then stop. */
		if (cap_on && !done && (p.revents & POLLERR) && !(p.revents & (POLLIN | POLLPRI))) {
			if (++err_waits > 50) {
				fprintf(stderr, "decoder reported an error after %d frames\n", frames);
				return 1;
			}
			usleep(100000);
		}
	}
	printf("decoded %d frame(s) to %s (%s)%s\n", frames, argv[3], planar ? "I420" : "NV12",
	       errors ? ", some frames flagged as errors and skipped" : "");
	int t = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	xioctl(fd, VIDIOC_STREAMOFF, &t);
	xioctl(fd, VIDIOC_STREAMOFF, &otype);
	fclose(out);
	fclose(in);
	close(fd);
	return frames ? 0 : 1;
}
