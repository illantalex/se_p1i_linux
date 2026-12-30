/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * mbx3d through the kernel's driver: buffers, frames and the display by the calls of
 * pnx4008_mbx_drm.h. No registers, no /dev/mem, no root needed. Besides the pictures of mbx3d.c:
 *
 *   mbx3d info    what the driver says about itself
 *   mbx3d fill    2D: a rectangle filled and copied, every pixel checked
 *   mbx3d mix     200 rounds of 2D and 3D in turns, with buffers that come and go
 *   mbx3d big     a scene that needs more scene memory than there is at first
 *   mbx3d toobig  one that never fits: an error, and the next picture has to be right again
 *   mbx3d errors  wrong calls, which have to be refused
 */
#define __user				/* the header is taken from the kernel tree as it is */
#include "../linux/include/uapi/drm/pnx4008_mbx_drm.h"
#include <errno.h>
#include <sys/ioctl.h>

static int drm = -1;
static u32 *fbmem;
static u32 drm_words[140000], drm_n, drm_head;	/* drm_head: first word of the open packet, + 1 */
static u32 screen_va;
static struct bo { u32 handle, va, size; u32 *map; } bos[NAREA];

static void die(const char *what);
static void put(u32 v);
static void end_wr(u32 v);
static int check(u32 back, const struct corner *t);

static volatile u32 *at(int a) { return bos[a].map; }
static u32 picture_va(void) { return screen ? screen_va : area[A_PIC].va; }
static u32 dumch_rd(u32 r) { (void)r; return 0xa026; }	/* the driver looks itself */
static void on_signal(int s) { _exit(128 + s); }

static int display_on(void)
{
	int fd = open("/sys/class/backlight/backlight/bl_power", O_RDONLY);
	char c = '?';

	if (fd < 0 || read(fd, &c, 1) != 1)
		c = '?';
	if (fd >= 0)
		close(fd);
	return c == '0';
}

static void die(const char *what)
{
	printf("STOP: %s (%s)\n", what, strerror(errno));
	exit(1);
}

static int bo_new(struct bo *b, u32 size, u32 flags)
{
	struct drm_pnx4008_mbx_gem_create c = { .size = size, .flags = flags };
	struct drm_pnx4008_mbx_gem_info in = { 0 };

	if (ioctl(drm, DRM_IOCTL_PNX4008_MBX_GEM_CREATE, &c))
		return -1;
	in.handle = b->handle = c.handle;
	if (ioctl(drm, DRM_IOCTL_PNX4008_MBX_GEM_INFO, &in) || in.gpu_addr != c.gpu_addr)
		die("GEM_INFO");
	b->va = c.gpu_addr;
	b->size = in.size;
	b->map = mmap(NULL, in.size, PROT_READ | PROT_WRITE, MAP_SHARED, drm, in.mmap_offset);
	if (b->map == MAP_FAILED)
		die("mmap of a buffer");
	return 0;
}

static void bo_free(struct bo *b)
{
	struct drm_gem_close c = { .handle = b->handle };

	if (munmap(b->map, b->size) || ioctl(drm, DRM_IOCTL_GEM_CLOSE, &c))
		die("GEM_CLOSE");
}

static void drm_open(void)
{
	char path[40], name[32] = "";
	struct drm_version v = { .name = name, .name_len = sizeof(name) - 1 };
	int i;

	for (i = 128; i < 136 && drm < 0; i++) {
		snprintf(path, sizeof(path), "/dev/dri/renderD%d", i);
		drm = open(path, O_RDWR | O_CLOEXEC);
		if (drm >= 0 && (ioctl(drm, DRM_IOCTL_VERSION, &v) || strcmp(name, "pnx4008-mbx"))) {
			close(drm);
			drm = -1;
		}
	}
	if (drm < 0)
		die("no render node of pnx4008-mbx");
}

static u32 param(u32 which)
{
	struct drm_pnx4008_mbx_get_param p = { .param = which };

	if (ioctl(drm, DRM_IOCTL_PNX4008_MBX_GET_PARAM, &p))
		die("GET_PARAM");
	return p.value;
}

static void map_all(void)
{
	int fd;

	drm_open();
	if (bo_new(&bos[A_PIC], STRIDE * H, 0) || bo_new(&bos[A_TEX], 0x10000, 0))
		die("GEM_CREATE");
	area[A_PIC].va = bos[A_PIC].va;
	area[A_TEX].va = bos[A_TEX].va;
	if (!screen)
		return;
	if (param(PNX4008_MBX_PARAM_FB_WIDTH) != W || param(PNX4008_MBX_PARAM_FB_HEIGHT) != H ||
	    param(PNX4008_MBX_PARAM_FB_STRIDE) != STRIDE)
		die("another framebuffer than expected");
	screen_va = param(PNX4008_MBX_PARAM_FB_GPU_ADDR);
	fd = open("/dev/fb0", O_RDWR);
	fbmem = mmap(NULL, STRIDE * H, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (fd < 0 || fbmem == MAP_FAILED)
		die("/dev/fb0");
}

static u32 pattern(u32 i);

static void prepare(void)
{
	u32 i;

	for (i = 0; i < STRIDE * H / 4; i++)
		at(A_PIC)[i] = pattern(i);
}

static void core_start(void) { }

/* words into packets: a head with their number, and with the end mark if the list ends */
static void put(u32 v)
{
	if (!drm_head) {
		if (drm_n + 1 >= sizeof(drm_words) / 4)
			die("too many words");
		drm_words[drm_n++] = 0;
		drm_head = drm_n;
	}
	if (drm_n >= sizeof(drm_words) / 4)
		die("too many words");
	drm_words[drm_n++] = v;
	drm_words[drm_head - 1]++;
}

static void end_wr(u32 v)
{
	(void)v;
	drm_words[drm_head - 1] |= MBX_TA_PACKET_END;
	drm_head = 0;
}

static int drm_send(u32 dst, u32 flags, struct mbx_ta_frame *f)
{
	*f = (struct mbx_ta_frame){ .words = (uintptr_t)drm_words, .count = drm_n, .dst_gpu = dst,
				    .width = W, .height = H, .stride = STRIDE, .flags = flags };
	return ioctl(drm, DRM_IOCTL_PNX4008_MBX_TA_FRAME, f);
}

struct scene;
static void put_scene(const struct scene *s);
static void triangle(const struct corner *c, u32 isp, int first);

static void put_background(u32 back, int depth)
{
	const struct corner bg[3] = { { 0, 0, back }, { 2 * W, 0, back }, { 0, 2 * H, back } };

	drm_n = drm_head = 0;
	triangle(bg, depth ? 0x22200e00 : 0x22200e80, 1);
}

static void frame(u32 back, const struct corner *tri, u32 isp, const struct scene *sc)
{
	struct mbx_ta_frame f;

	put_background(back, sc != NULL);
	if (tri)
		triangle(tri, isp, 0);
	if (sc)
		put_scene(sc);
	if (drm_send(picture_va(), 0, &f)) {
		printf("stage %u, status %08x\n", f.stage, f.status);
		die("TA_FRAME");
	}
	spent = f.render_us;
	if (!quiet)
		printf("%u words: sorted after %u us, rendered in %u us\n", drm_n, f.ta_us, f.render_us);
}

static int flush_fb(u32 y, u32 height, u32 flags)
{
	struct drm_pnx4008_mbx_fb_flush fl = { .y = y, .height = height, .flags = flags };

	return ioctl(drm, DRM_IOCTL_PNX4008_MBX_FB_FLUSH, &fl);
}

static void wait_display(void)
{
	if (flush_fb(0, 0, MBX_FB_WAIT_BEFORE) && errno != ENXIO)
		die("FB_FLUSH, waiting");
}

static void show_lines(u32 first, u32 last)
{
	if (flush_fb(first, last - first + 1, 0) && errno != ENXIO)
		die("FB_FLUSH");
}

static void drm_report(void)
{
	char line[128];
	FILE *f = fopen("/sys/kernel/debug/pnx4008-mbx/stats", "r");

	while (f && fgets(line, sizeof(line), f))
		printf("  %s", line);
	if (f)
		fclose(f);
}

/* ----------------------------------------------------------------- the modes of the driver test */

static int submit(const u32 *w, u32 n)
{
	struct drm_pnx4008_mbx_submit s = { .words = (uintptr_t)w, .count = n };

	return ioctl(drm, DRM_IOCTL_PNX4008_MBX_SUBMIT, &s);
}

static void fill_2d(u32 dst, u32 x0, u32 y0, u32 x1, u32 y1, u32 colour)
{
	const u32 w[] = { 0xa0060000 | STRIDE, dst, 0x60800200, 0x8000f0f0, colour, x0 << 16 | y0,
			  x1 << 16 | y1, 0x70000000, 0x70000000, 0x70000000, 0x70000000, 0x70000000,
			  0x70000000 };

	if (submit(w, sizeof(w) / 4))
		die("SUBMIT, fill");
}

static void copy_2d(u32 src, u32 dst, u32 x, u32 y, u32 w, u32 h)
{
	const u32 c[] = { 0xa0060000 | STRIDE, dst, 0x94060000 | STRIDE, src, 0x30000000 | x << 14 | y,
			  0x60800200, 0x8000cccc, 0xffffffff, x << 16 | y, (x + w) << 16 | (y + h),
			  0x70000000, 0x70000000, 0x70000000, 0x70000000, 0x70000000, 0x70000000 };

	if (submit(c, sizeof(c) / 4))
		die("SUBMIT, copy");
}

/* a rectangle in @b, everything around it still the pattern */
static int check_fill(const struct bo *b, u32 x0, u32 y0, u32 x1, u32 y1, u32 colour)
{
	u32 i, bad = 0;

	for (i = 0; i < STRIDE * H / 4; i++) {
		u32 x = i % (STRIDE / 4), y = i / (STRIDE / 4);
		u32 want = x >= x0 && x < x1 && y >= y0 && y < y1 ? colour : pattern(i);

		if (b->map[i] != want && !bad++)
			printf("  x %u y %u: %08x instead of %08x\n", x, y, b->map[i], want);
	}
	return bad;
}

static int mode_fill(void)
{
	struct bo second;
	double t0, t1, t2;
	u32 i, bad;

	if (bo_new(&second, STRIDE * H, PNX4008_MBX_BO_CACHED))
		die("GEM_CREATE");
	for (i = 0; i < STRIDE * H / 4; i++)
		second.map[i] = pattern(i);
	struct drm_pnx4008_mbx_gem_sync sy = { .handle = second.handle, .op = MBX_SYNC_FLUSH,
					       .size = second.size };
	if (ioctl(drm, DRM_IOCTL_PNX4008_MBX_GEM_SYNC, &sy))
		die("GEM_SYNC");
	t0 = now();
	fill_2d(area[A_PIC].va, 40, 60, 200, 220, 0xffff8000);
	t1 = now();
	copy_2d(area[A_PIC].va, second.va, 30, 50, 180, 180);
	t2 = now();
	printf("fill %.0f us (the core was off before), copy %.0f us\n", t1 - t0, t2 - t1);
	bad = check_fill(&bos[A_PIC], 40, 60, 200, 220, 0xffff8000);
	bad += check_fill(&second, 40, 60, 200, 220, 0xffff8000);
	printf("%u pixels wrong\n", bad);
	bo_free(&second);
	return bad != 0;
}

static const struct corner turned[3] = {
	{ 120, 40, 0xffff0000 }, { 210, 270, 0xff00ff00 }, { 30, 220, 0xff0000ff } };

/* 2D and 3D in turns, the 3D without waiting, into buffers that come and go */
static int mode_mix(void)
{
	struct mbx_ta_frame f;
	struct mbx_wait w;
	struct bo b[3];
	u32 n, i, bad = 0;
	double t0 = now();

	for (n = 0; n < 200; n++) {
		u32 colour = 0xff000000 | (n * 0x10305 & 0xffffff);

		for (i = 0; i < 3; i++)
			if (bo_new(&b[i], STRIDE * H + (n % 3) * PG, i == 2 ? PNX4008_MBX_BO_CACHED : 0))
				die("GEM_CREATE");
		put_background(colour, 0);
		if (drm_send(b[0].va, MBX_TA_ASYNC, &f) || !f.seq)
			die("TA_FRAME, not waiting");
		fill_2d(b[1].va, 0, 0, W, H, ~colour);		/* has to wait for the render */
		if (drm_send(b[0].va, MBX_TA_ASYNC, &f))
			die("TA_FRAME, not waiting");
		w = (struct mbx_wait){ .wait_seq = f.seq };
		if (n % 2 && (ioctl(drm, DRM_IOCTL_PNX4008_MBX_WAIT, &w) || w.seq_done != f.seq))
			die("WAIT");
		copy_2d(b[0].va, b[2].va, 0, 0, W, H);
		for (i = 0; i < W * H; i += 997) {
			u32 k = i / W * (STRIDE / 4) + i % W;

			bad += (b[0].map[k] ^ colour) & 0xffffff ? 1 : 0;
			bad += b[1].map[k] != ~colour;
			bad += (b[2].map[k] ^ colour) & 0xffffff ? 1 : 0;
		}
		if (n % 5 == 0) {	/* freed while the core draws into it */
			if (drm_send(b[0].va, MBX_TA_ASYNC, &f))
				die("TA_FRAME, not waiting");
		}
		for (i = 0; i < 3; i++)
			bo_free(&b[i]);
	}
	printf("200 rounds in %.0f ms, %u wrong pixels among those looked at\n", (now() - t0) / 1e3, bad);
	return bad != 0;
}

/* @n lists with one triangle over the whole picture each, the last one red */
static int layers(u32 n, struct mbx_ta_frame *f)
{
	u32 i;

	put_background(0xff102040, 0);
	for (i = 0; i < n; i++) {
		u32 c = i == n - 1 ? 0xffff0000 : 0xff000000 | i;
		const struct corner t[3] = { { 0, 0, c }, { 2 * W, 0, c }, { 0, 2 * H, c } };

		triangle(t, 0x22200e80, 0);
	}
	return drm_send(area[A_PIC].va, 0, f);
}

static int mode_big(int too_big)
{
	u32 i, n, bad = 0, last = 0, full = 0;
	struct mbx_ta_frame f;
	const u32 back = 0xff102040;

	for (n = 50; n <= 6400; n *= 2) {
		errno = 0;
		if (layers(n, &f)) {
			full = errno;
			printf("%u layers: %s, stage %u, status %08x\n", n, strerror(full), f.stage, f.status);
			bad += !too_big;
			break;
		}
		last = n;
		for (i = 0; i < STRIDE * H / 4; i++)
			bad += i % (STRIDE / 4) < W && (at(A_PIC)[i] & 0xffffff) != 0xff0000;
		printf("%u layers, %u words: sorted after %u us, render %u us, %u pixels wrong\n",
		       n, drm_n, f.ta_us, f.render_us, bad);
		if (bad || (!too_big && n >= 400))
			break;
	}
	if (too_big) {
		bad |= n > 6400 || full != ENOSPC || !last;
		prepare();
		frame(back, turned, 0x22600e80, NULL);
		bad |= check(back, turned);
	}
	drm_report();
	return bad != 0;
}

static int refused(const char *what, int ret, int want)
{
	int ok = ret == -1 && errno == want;

	printf("%-34s %s%s\n", what, ret ? strerror(errno) : "accepted", ok ? "" : "   WRONG");
	return !ok;
}

static int mode_errors(void)
{
	struct drm_pnx4008_mbx_gem_create c = { .size = 0 };
	struct mbx_ta_frame f, good;
	struct drm_pnx4008_mbx_gem_sync sy = { .handle = bos[A_PIC].handle, .op = 1, .offset = 4096,
					       .size = STRIDE * H };
	struct mbx_wait w = { .wait_seq = 0x40000000 };
	struct drm_pnx4008_mbx_get_param p = { .param = 99 };
	u32 word = 0;
	int bad = 0;

#define FRAME ioctl(drm, DRM_IOCTL_PNX4008_MBX_TA_FRAME, &f)
	bad |= refused("buffer of 0 bytes", ioctl(drm, DRM_IOCTL_PNX4008_MBX_GEM_CREATE, &c), EINVAL);
	c.size = 1ull << 32;
	bad |= refused("buffer of 4 GB", ioctl(drm, DRM_IOCTL_PNX4008_MBX_GEM_CREATE, &c), EINVAL);
	bad |= refused("sync past the end", ioctl(drm, DRM_IOCTL_PNX4008_MBX_GEM_SYNC, &sy), EINVAL);
	bad |= refused("wait for a frame to come", ioctl(drm, DRM_IOCTL_PNX4008_MBX_WAIT, &w), EINVAL);
	bad |= refused("unknown parameter", ioctl(drm, DRM_IOCTL_PNX4008_MBX_GET_PARAM, &p), EINVAL);
	bad |= refused("2D without words", submit(&word, 0), EINVAL);
	bad |= refused("2D words not readable", submit((u32 *)16, 8), EFAULT);
	bad |= refused("lines below the display", flush_fb(300, 21, 0), EINVAL);
	put_background(0xff000000, 0);
	drm_send(area[A_PIC].va, 0, &good);
	good.words = (uintptr_t)drm_words;
	good.flags = good.stage = 0;
	f = good; f.dst_gpu += 64;
	bad |= refused("target not aligned", FRAME, EINVAL);
	f = good; f.dst_gpu = 0x01f00000;
	bad |= refused("target not mapped", FRAME, EFAULT);
	f = good; f.stride = 512;
	bad |= refused("lines shorter than the picture", FRAME, EINVAL);
	f = good; f.width = f.height = 1024; f.stride = 4096;
	bad |= refused("target too large", FRAME, EINVAL);
	f = good; f.count--;
	bad |= refused("last packet cut off", FRAME, EINVAL);
	f = good; f.flags = 2;
	bad |= refused("unknown flag", FRAME, EINVAL);
	f = good; f.words = 16;
	bad |= refused("words not readable", FRAME, EFAULT);
	f = good;
	if (FRAME) {
		printf("the right frame: %s\n", strerror(errno));
		bad = 1;
	}
	if (flush_fb(0, H, MBX_FB_WAIT_BEFORE | MBX_FB_WAIT_AFTER) && errno != ENXIO) {
		printf("the display's lines: %s\n", strerror(errno));
		bad = 1;
	}
	return bad;
}

/* -1: not one of these */
static int drm_mode(const char *mode)
{
	int bad;

	if (strcmp(mode, "info") && strcmp(mode, "fill") && strcmp(mode, "mix") && strcmp(mode, "big") &&
	    strcmp(mode, "toobig") && strcmp(mode, "errors"))
		return -1;
	map_all();
	prepare();
	if (!strcmp(mode, "info")) {
		printf("core %08x, framebuffer at %08x, %u x %u, %u bytes per line\n",
		       param(PNX4008_MBX_PARAM_CORE_ID), param(PNX4008_MBX_PARAM_FB_GPU_ADDR),
		       param(PNX4008_MBX_PARAM_FB_WIDTH), param(PNX4008_MBX_PARAM_FB_HEIGHT),
		       param(PNX4008_MBX_PARAM_FB_STRIDE));
		drm_report();
		return 0;
	}
	bad = !strcmp(mode, "fill") ? mode_fill() : !strcmp(mode, "mix") ? mode_mix() :
	      !strcmp(mode, "errors") ? mode_errors() : mode_big(!strcmp(mode, "toobig"));
	if (strncmp(mode, "big", 3) && strcmp(mode, "toobig"))
		drm_report();
	printf("%s\n", bad ? "RESULT: NOT RIGHT" : "RESULT: OK");
	return bad;
}
