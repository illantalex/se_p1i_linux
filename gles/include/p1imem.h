/* SPDX-License-Identifier: MIT */
/* p1i-gles: buffers and jobs of the kernel driver "pnx4008-mbx" (/dev/dri/renderD*). */
#ifndef P1IMEM_H
#define P1IMEM_H

#include <stdint.h>
#ifndef __user
#define __user
#endif
#include <drm/pnx4008_mbx_drm.h>

struct p1i_buf {
	void *cpu;
	uint32_t gpu, handle, size;
	int cached;
};

struct p1i_fb {
	uint32_t gpu, width, height, stride;
};

int p1i_open(void);					/* the render node, or -1 */
int p1i_alloc(int fd, uint32_t size, int cached, struct p1i_buf *b);
void p1i_free(int fd, struct p1i_buf *b);
void p1i_sync(int fd, const struct p1i_buf *b, uint32_t op);	/* MBX_SYNC_*, all of it; nothing if not cached */
int p1i_frame(int fd, struct mbx_ta_frame *f);
int p1i_2d(int fd, const uint32_t *words, uint32_t count);
int p1i_wait(int fd, uint32_t seq);
int p1i_fb(int fd, struct p1i_fb *fb);
int p1i_fb_flush(int fd, uint32_t y, uint32_t height, uint32_t flags);

#endif
