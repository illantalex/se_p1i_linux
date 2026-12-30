/* SPDX-License-Identifier: MIT */
/* p1i-gles: EGL platform layer for the host (software backend, memory buffers). */
#include <stdlib.h>
#include <string.h>
#include "egl_plat.h"
#include <p1imem.h>

static int mbx(void) { return getenv("P1I_HOST_MBX") != NULL; }

int egl_plat_open(struct egl_display_plat *p)
{
	const char *w = getenv("P1I_EGL_WIDTH"), *h = getenv("P1I_EGL_HEIGHT");

	const char *r = getenv("P1I_GLES_ROTATE");

	p->fd = -1;
	p->rotate = r ? atoi(r) & 3 : 0;
	p->screen_w = w ? (uint32_t)atoi(w) : 320;
	p->screen_h = h ? (uint32_t)atoi(h) : 480;
	p->screen_stride = (p->screen_w * 4 + 63) & ~63u;
	return 0;
}

void egl_plat_close(struct egl_display_plat *p) { (void)p; }

struct backend *egl_plat_backend(struct egl_display_plat *p)
{
	(void)p;
	if (mbx())	/* the words, checked and drawn by host/p1imem_host.c */
		return be_p1i_create(1000);
	return be_sw_create();
}

int egl_plat_target_alloc(struct egl_display_plat *p, struct be_target *t, uint32_t w, uint32_t h)
{
	(void)p;
	memset(t, 0, sizeof(*t));
	t->width = w;
	t->height = h;
	t->stride = (w * 4 + 63) & ~63u;
	if (mbx()) {
		struct p1i_buf b;

		if (p1i_alloc(1000, t->stride * h, 0, &b))
			return -1;
		t->cpu = b.cpu; t->gpu = b.gpu; t->handle = b.handle;
		return 0;
	}
	t->cpu = calloc(1, (size_t)t->stride * h);
	return t->cpu ? 0 : -1;
}

int egl_plat_rt_alloc(struct egl_display_plat *p, struct be_target *t, uint32_t w, uint32_t h)
{
	return egl_plat_target_alloc(p, t, w, h);
}

void egl_plat_target_free(struct egl_display_plat *p, struct be_target *t)
{
	(void)p;
	if (t->handle) {
		struct p1i_buf b = { .cpu = t->cpu, .handle = t->handle };

		p1i_free(1000, &b);
	} else {
		free(t->cpu);
	}
	t->cpu = NULL;
}

int egl_plat_depth_alloc(struct egl_display_plat *p, struct be_target *t)
{
	uint32_t size = depth_buffer_size(t->width, t->height);

	(void)p;
	if (size < t->width * t->height * 4)
		size = t->width * t->height * 4;
	t->depth_cpu = calloc(1, size);
	t->depth_gpu = 0xc00000;
	t->depth_size = size;
	return t->depth_cpu ? 0 : -1;
}

void egl_plat_depth_free(struct egl_display_plat *p, struct be_target *t)
{
	(void)p;
	free(t->depth_cpu);
	t->depth_cpu = NULL;
	t->depth_gpu = 0;
}

int egl_plat_stencil_alloc(struct egl_display_plat *p, struct be_target *t)
{
	(void)p;
	t->stencil_cpu = mbx() ? NULL : calloc(1, (size_t)t->width * t->height);
	return t->stencil_cpu || mbx() ? 0 : -1;
}

void egl_plat_stencil_free(struct egl_display_plat *p, struct be_target *t)
{
	(void)p;
	free(t->stencil_cpu);
	t->stencil_cpu = NULL;
}

const struct present_ops *egl_plat_present(struct egl_display_plat *p, uint32_t flags)
{
	(void)p; (void)flags;
	return &present_mem_ops;
}
