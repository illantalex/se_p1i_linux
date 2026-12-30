/* SPDX-License-Identifier: MIT */
/*
 * p1i-gles: windows on the P1i's display. A frame is drawn into a buffer of ours; when it is done,
 * the 2D engine copies it into the framebuffer (2 ms) and the lines are marked, because the display
 * controller does not notice the core's writes. The transfer to the panel (up to 20 ms) then runs
 * while the next frame is made; the next copy waits for its end, so a picture is never torn.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <p1imem.h>
#include "present.h"

struct fb_priv {
	struct p1i_buf buf;
	struct p1i_fb fb;
};

static int fb_init(struct present *p)
{
	struct fb_priv *f = calloc(1, sizeof(*f));

	if (!f)
		return -1;
	p->stride = (p->width * 4 + 63) & ~63u;
	if (p1i_fb(p->fd, &f->fb) || p1i_alloc(p->fd, p->stride * p->height, 0, &f->buf)) {
		free(f);
		return -1;
	}
	memset(f->buf.cpu, 0, p->stride * p->height);
	p->priv = f;
	p->nbuf = 1;
	p->buf[0].cpu = f->buf.cpu;
	p->buf[0].gpu = f->buf.gpu;
	p->buf[0].handle = f->buf.handle;
	p->buf[0].width = p->width;
	p->buf[0].height = p->height;
	p->buf[0].stride = p->stride;
	return 0;
}

static int fb_acquire(struct present *p) { (void)p; return 0; }

static int fb_present(struct present *p, int idx, int interval)
{
	struct fb_priv *f = p->priv;
	const uint32_t words[16] = {
		0xa0060000 | f->fb.stride, f->fb.gpu, 0x94060000 | p->stride, p->buf[idx].gpu,
		0x30000000, 0x60800200, 0x8000cccc, 0xffffffff,
		0, p->width << 16 | p->height,
		0x70000000, 0x70000000, 0x70000000, 0x70000000, 0x70000000, 0x70000000,
	};

	(void)interval;
	if (p1i_fb_flush(p->fd, 0, 0, MBX_FB_WAIT_BEFORE) && errno == ENXIO) {
		usleep(50000);		/* the display is off: no hurry */
		return 0;
	}
	if (p1i_2d(p->fd, words, 16))
		return -1;
	p1i_fb_flush(p->fd, 0, p->height, 0);
	return 0;
}

static void fb_finish(struct present *p) { p1i_fb_flush(p->fd, 0, 0, MBX_FB_WAIT_BEFORE); }

static void fb_destroy(struct present *p)
{
	struct fb_priv *f = p->priv;

	p1i_free(p->fd, &f->buf);
	free(f);
	p->priv = NULL;
}

const struct present_ops present_fb_ops = {
	.name = "framebuffer",
	.init = fb_init,
	.acquire = fb_acquire,
	.present = fb_present,
	.finish = fb_finish,
	.destroy = fb_destroy,
};
