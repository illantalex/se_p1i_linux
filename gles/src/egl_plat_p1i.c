/* SPDX-License-Identifier: MIT */
/* p1i-gles: what EGL needs from the P1i: the kernel driver's buffers and the display's size. */
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <p1imem.h>
#include "egl_plat.h"

int egl_plat_open(struct egl_display_plat *p)
{
	const char *r = getenv("P1I_GLES_ROTATE");
	struct p1i_fb fb;

	p->fd_external = egl_plat_user_fd >= 0;
	p->fd = p->fd_external ? egl_plat_user_fd : p1i_open();
	if (p->fd < 0)
		return -1;
	if (p1i_fb(p->fd, &fb)) {
		fb.width = 240; fb.height = 320; fb.stride = 1024;
	}
	p->screen_w = fb.width;
	p->screen_h = fb.height;
	p->screen_stride = fb.stride;
	p->rotate = r ? atoi(r) & 3 : 0;
	return 0;
}

void egl_plat_close(struct egl_display_plat *p)
{
	if (p->fd >= 0 && !p->fd_external)
		close(p->fd);
	p->fd = -1;
}

struct backend *egl_plat_backend(struct egl_display_plat *p) { return be_p1i_create(p->fd); }

static int target_alloc(struct egl_display_plat *p, struct be_target *t, uint32_t w, uint32_t h, int cached)
{
	struct p1i_buf b;

	memset(t, 0, sizeof(*t));
	t->width = w;
	t->height = h;
	t->stride = (w * 4 + 63) & ~63u;
	if (p1i_alloc(p->fd, t->stride * h, cached, &b))
		return -1;
	memset(b.cpu, 0, t->stride * h);
	p1i_sync(p->fd, &b, MBX_SYNC_FLUSH);
	t->cpu = b.cpu;
	t->gpu = b.gpu;
	t->handle = b.handle;
	t->cached = cached;
	return 0;
}

int egl_plat_target_alloc(struct egl_display_plat *p, struct be_target *t, uint32_t w, uint32_t h)
{
	return target_alloc(p, t, w, h, 0);
}

int egl_plat_rt_alloc(struct egl_display_plat *p, struct be_target *t, uint32_t w, uint32_t h)
{
	return target_alloc(p, t, w, h, 1) ? target_alloc(p, t, w, h, 0) : 0;
}

void egl_plat_target_free(struct egl_display_plat *p, struct be_target *t)
{
	struct p1i_buf b = { .cpu = t->cpu, .gpu = t->gpu, .handle = t->handle, .size = t->stride * t->height };

	p1i_free(p->fd, &b);
	t->cpu = NULL;
}

/* The core keeps the depth while it draws; there is no buffer. depth_cpu only says "has depth". */
static char no_buffer;

int egl_plat_depth_alloc(struct egl_display_plat *p, struct be_target *t)
{
	(void)p;
	t->depth_cpu = &no_buffer;
	return 0;
}

void egl_plat_depth_free(struct egl_display_plat *p, struct be_target *t)
{
	(void)p;
	t->depth_cpu = NULL;
}

int egl_plat_stencil_alloc(struct egl_display_plat *p, struct be_target *t)
{
	(void)p;
	t->stencil_cpu = NULL;
	return 0;
}

void egl_plat_stencil_free(struct egl_display_plat *p, struct be_target *t)
{
	(void)p;
	t->stencil_cpu = NULL;
}

const struct present_ops *egl_plat_present(struct egl_display_plat *p, uint32_t flags)
{
	(void)p; (void)flags;
	return &present_fb_ops;
}
