// SPDX-License-Identifier: MIT
/*
 * kms: light up a display with DRM/KMS and nothing else -- find a connected
 * connector, draw colour bars into a dumb buffer, show them for a few
 * seconds, then restore what was on screen. Raw ioctls (<drm/drm.h>,
 * <drm/drm_mode.h>); no libdrm.
 *
 *   kms [/dev/dri/cardN] [seconds]
 *
 * Needs DRM master: run it from a text console or over SSH with no desktop
 * on that card.
 *
 * Build: cc -O2 -Wall -o kms kms.c   (Debian: the headers are in libdrm-dev)
 */
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
/* The DRM uAPI headers: in the kernel headers on some distributions,
   only in libdrm's headers (libdrm-dev) on others, Debian among them. */
#if __has_include(<drm/drm_mode.h>)
#include <drm/drm.h>
#include <drm/drm_mode.h>
#else
#include <libdrm/drm.h>
#include <libdrm/drm_mode.h>
#endif

static int xioctl(int fd, unsigned long req, void *arg)
{
	int r;
	do
		r = ioctl(fd, req, arg);
	while (r < 0 && (errno == EINTR || errno == EAGAIN));
	return r;
}

/* Does a connector other than `mine` drive this CRTC (through its encoder)? */
static int crtc_used_elsewhere(int fd, const uint32_t *conn_ids, uint32_t n, uint32_t mine, uint32_t crtc)
{
	for (uint32_t i = 0; i < n; i++) {
		if (conn_ids[i] == mine)
			continue;
		struct drm_mode_get_connector c;
		memset(&c, 0, sizeof(c));
		c.connector_id = conn_ids[i];
		if (xioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) < 0 || !c.encoder_id)
			continue;
		struct drm_mode_get_encoder e;
		memset(&e, 0, sizeof(e));
		e.encoder_id = c.encoder_id;
		if (xioctl(fd, DRM_IOCTL_MODE_GETENCODER, &e) == 0 && e.crtc_id == crtc)
			return 1;
	}
	return 0;
}

/* The card that has connectors (a display controller, not a GPU-only node). */
static int open_card(const char *want)
{
	if (want)
		return open(want, O_RDWR | O_CLOEXEC);
	glob_t g;
	int fd = -1;
	if (glob("/dev/dri/card*", 0, NULL, &g) != 0)
		return -1;
	for (size_t i = 0; i < g.gl_pathc && fd < 0; i++) {
		int f = open(g.gl_pathv[i], O_RDWR | O_CLOEXEC);
		struct drm_mode_card_res res;
		memset(&res, 0, sizeof(res));
		if (f >= 0 && xioctl(f, DRM_IOCTL_MODE_GETRESOURCES, &res) == 0 && res.count_connectors > 0) {
			printf("using %s\n", g.gl_pathv[i]);
			fd = f;
		} else if (f >= 0)
			close(f);
	}
	globfree(&g);
	return fd;
}

int main(int argc, char **argv)
{
	const char *card = argc > 1 && argv[1][0] == '/' ? argv[1] : NULL;
	int secs = atoi(argc > 2 ? argv[2] : (argc > 1 && !card ? argv[1] : "3"));
	if (secs < 0 || secs > 600) {
		fprintf(stderr, "seconds: 0 to 600\n");
		return 2;
	}
	int fd = open_card(card);
	if (fd < 0) {
		fprintf(stderr, "no DRM card with connectors\n");
		return 1;
	}

	/* Resources: the ids of every connector and CRTC on the card. */
	struct drm_mode_card_res res;
	memset(&res, 0, sizeof(res));
	if (xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) {
		perror("GETRESOURCES");
		return 1;
	}
	/* sized from the first call; the second may report more (a hotplug), so
	   only what was allocated is read */
	uint32_t n_conn = res.count_connectors, n_crtc = res.count_crtcs;
	uint32_t *conn_ids = calloc(n_conn ? n_conn : 1, 4), *crtc_ids = calloc(n_crtc ? n_crtc : 1, 4);
	uint32_t n_enc = res.count_encoders;
	uint32_t *enc_ids0 = calloc(n_enc ? n_enc : 1, 4);
	res.connector_id_ptr = (uintptr_t)conn_ids;
	res.crtc_id_ptr = (uintptr_t)crtc_ids;
	res.encoder_id_ptr = (uintptr_t)enc_ids0;
	res.count_fbs = 0;
	if (xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) {
		perror("GETRESOURCES");
		return 1;
	}
	if (res.count_connectors > n_conn)
		res.count_connectors = n_conn;
	if (res.count_crtcs > n_crtc)
		res.count_crtcs = n_crtc;

	/* The first connected connector, and its preferred (first) mode. With
	   none connected, one whose state is unknown but has modes: composite
	   video cannot detect a monitor, so it reports "unknown". */
	struct drm_mode_get_connector conn;
	struct drm_mode_modeinfo mode;
	uint32_t conn_id = 0, enc_id = 0;
	for (uint32_t pass = 0; pass < 2 && !conn_id; pass++)
	for (uint32_t i = 0; i < res.count_connectors && !conn_id; i++) {
		memset(&conn, 0, sizeof(conn));
		conn.connector_id = conn_ids[i];
		/* connection: 1 connected, 2 disconnected, 3 unknown */
		if (xioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) < 0 || conn.connection != (pass ? 3u : 1u) ||
		    !conn.count_modes)
			continue;
		struct drm_mode_modeinfo *modes = calloc(conn.count_modes, sizeof(*modes));
		uint32_t *encs = calloc(conn.count_encoders ? conn.count_encoders : 1, 4);
		conn.modes_ptr = (uintptr_t)modes;
		conn.encoders_ptr = (uintptr_t)encs;
		conn.count_props = 0;
		if (xioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) == 0 && conn.count_modes) {
			conn_id = conn.connector_id;
			mode = modes[0];
			enc_id = conn.encoder_id ? conn.encoder_id : encs[0];
		}
		free(modes);
		free(encs);
	}
	if (!conn_id) {
		fprintf(stderr, "no connected display\n");
		return 1;
	}

	/* A CRTC this connector's encoder can drive. */
	struct drm_mode_get_encoder enc;
	memset(&enc, 0, sizeof(enc));
	enc.encoder_id = enc_id;
	if (xioctl(fd, DRM_IOCTL_MODE_GETENCODER, &enc) < 0) {
		perror("GETENCODER");
		return 1;
	}
	/* The CRTC already driving this connector, else one it can use. Either
	   way it must drive no other connector (a cloned output would be cut
	   off): the restore below can only put back what this connector had. */
	int attached = conn.encoder_id && enc.crtc_id;  /* this connector is on enc.crtc_id */
	uint32_t crtc_id = 0;
	if (attached && !crtc_used_elsewhere(fd, conn_ids, res.count_connectors, conn_id, enc.crtc_id))
		crtc_id = enc.crtc_id;
	for (uint32_t i = 0; !attached && !crtc_id && i < res.count_crtcs; i++)
		if ((enc.possible_crtcs & (1u << i)) && !crtc_used_elsewhere(fd, conn_ids, res.count_connectors,
									      conn_id, crtc_ids[i]))
			crtc_id = crtc_ids[i];
	if (!crtc_id) {
		fprintf(stderr, "no CRTC for this connector that no other output uses\n");
		return 1;
	}
	printf("connector %u (%s), %s %ux%u@%u, crtc %u\n", conn_id,
	       conn.connection == 1 ? "connected" : "state unknown", mode.name, mode.hdisplay, mode.vdisplay,
	       mode.vrefresh, crtc_id);

	/* A dumb buffer: CPU-writable memory the display can scan out. */
	struct drm_mode_create_dumb db = { .width = mode.hdisplay, .height = mode.vdisplay, .bpp = 32 };
	if (xioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &db) < 0) {
		perror("CREATE_DUMB");
		return 1;
	}
	struct drm_mode_map_dumb map = { .handle = db.handle };
	if (xioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &map) < 0) {
		perror("MAP_DUMB");
		return 1;
	}
	uint8_t *px = mmap(NULL, db.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, map.offset);
	if (px == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	static const uint32_t bars[8] = { 0xffffff, 0xffff00, 0x00ffff, 0x00ff00,
					  0xff00ff, 0xff0000, 0x0000ff, 0x000000 };
	for (uint32_t y = 0; y < db.height; y++) {
		uint32_t *row = (uint32_t *)(px + y * db.pitch);
		for (uint32_t x = 0; x < db.width; x++)
			row[x] = bars[x * 8 / db.width];  /* XRGB8888 */
	}

	struct drm_mode_fb_cmd fb = { .width = db.width, .height = db.height, .pitch = db.pitch,
				      .bpp = 32, .depth = 24, .handle = db.handle };
	if (xioctl(fd, DRM_IOCTL_MODE_ADDFB, &fb) < 0) {
		perror("ADDFB");
		return 1;
	}

	/* Keep what was on screen, show the bars, put it back. */
	struct drm_mode_crtc saved = { .crtc_id = crtc_id };
	xioctl(fd, DRM_IOCTL_MODE_GETCRTC, &saved);
	struct drm_mode_crtc set = { .crtc_id = crtc_id, .fb_id = fb.fb_id, .set_connectors_ptr = (uintptr_t)&conn_id,
				     .count_connectors = 1, .mode = mode, .mode_valid = 1 };
	if (xioctl(fd, DRM_IOCTL_MODE_SETCRTC, &set) < 0) {
		perror("SETCRTC (is a desktop holding DRM master?)");
		return 1;
	}
	printf("colour bars on screen for %d s\n", secs);
	sleep(secs);
	/* Put back what this connector showed; if it showed nothing, removing
	   our framebuffer turns the CRTC off again. */
	int rc = 0;
	if (attached && saved.mode_valid) {
		saved.set_connectors_ptr = (uintptr_t)&conn_id;
		saved.count_connectors = 1;
		if (xioctl(fd, DRM_IOCTL_MODE_SETCRTC, &saved) < 0) {
			perror("SETCRTC (restore)");
			rc = 1;
		}
	}
	xioctl(fd, DRM_IOCTL_MODE_RMFB, &fb.fb_id);
	munmap(px, db.size);
	struct drm_mode_destroy_dumb dd = { .handle = db.handle };
	xioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
	if (!rc)
		printf(attached && saved.mode_valid ? "restored\n" : "output turned off again\n");
	close(fd);
	return rc;
}
