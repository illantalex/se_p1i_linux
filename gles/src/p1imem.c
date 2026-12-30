/* SPDX-License-Identifier: MIT */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <p1imem.h>

int p1i_open(void)
{
	int i, fd, err = ENOENT;

	for (i = 128; i < 136; i++) {
		char path[32], name[16] = "";
		struct drm_version v = { .name = name, .name_len = sizeof(name) - 1 };

		snprintf(path, sizeof(path), "/dev/dri/renderD%d", i);
		fd = open(path, O_RDWR | O_CLOEXEC);
		if (fd < 0) {
			if (errno != ENOENT)
				err = errno;
			continue;
		}
		if (!ioctl(fd, DRM_IOCTL_VERSION, &v) && !strcmp(name, "pnx4008-mbx"))
			return fd;
		close(fd);
		err = ENODEV;
	}
	fprintf(stderr, "p1i-gles: no graphics driver (/dev/dri/renderD128, pnx4008-mbx): %s\n", strerror(err));
	errno = err;
	return -1;
}

int p1i_alloc(int fd, uint32_t size, int cached, struct p1i_buf *b)
{
	struct drm_pnx4008_mbx_gem_create c = { .size = size, .flags = cached ? PNX4008_MBX_BO_CACHED : 0 };
	struct drm_pnx4008_mbx_gem_info in = { 0 };
	struct drm_gem_close cl = { 0 };
	void *p = MAP_FAILED;

	memset(b, 0, sizeof(*b));
	if (ioctl(fd, DRM_IOCTL_PNX4008_MBX_GEM_CREATE, &c))
		return -1;
	in.handle = cl.handle = c.handle;
	if (!ioctl(fd, DRM_IOCTL_PNX4008_MBX_GEM_INFO, &in))
		p = mmap(NULL, in.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)in.mmap_offset);
	if (p == MAP_FAILED) {
		ioctl(fd, DRM_IOCTL_GEM_CLOSE, &cl);
		return -1;
	}
	b->gpu = c.gpu_addr;
	b->handle = c.handle;
	b->cpu = p;
	b->size = (uint32_t)in.size;
	b->cached = cached;
	return 0;
}

void p1i_free(int fd, struct p1i_buf *b)
{
	struct drm_gem_close cl = { .handle = b->handle };

	if (!b->cpu)
		return;
	munmap(b->cpu, (b->size + 4095) & ~4095u);
	ioctl(fd, DRM_IOCTL_GEM_CLOSE, &cl);
	memset(b, 0, sizeof(*b));
}

void p1i_sync(int fd, const struct p1i_buf *b, uint32_t op)
{
	struct drm_pnx4008_mbx_gem_sync g = { .handle = b->handle, .op = op, .size = b->size };

	if (b->cached && ioctl(fd, DRM_IOCTL_PNX4008_MBX_GEM_SYNC, &g))
		fprintf(stderr, "p1i-gles: GEM_SYNC: %s\n", strerror(errno));
}

int p1i_frame(int fd, struct mbx_ta_frame *f)
{
	return ioctl(fd, DRM_IOCTL_PNX4008_MBX_TA_FRAME, f);
}

int p1i_2d(int fd, const uint32_t *words, uint32_t count)
{
	struct drm_pnx4008_mbx_submit s = { .words = (uintptr_t)words, .count = count };

	return ioctl(fd, DRM_IOCTL_PNX4008_MBX_SUBMIT, &s);
}

int p1i_wait(int fd, uint32_t seq)
{
	struct mbx_wait w = { .wait_seq = seq };
	int ret;

	do
		ret = ioctl(fd, DRM_IOCTL_PNX4008_MBX_WAIT, &w);
	while (ret && errno == EINTR);
	return ret;
}

static int param(int fd, uint32_t which, uint32_t *v)
{
	struct drm_pnx4008_mbx_get_param p = { .param = which };

	if (ioctl(fd, DRM_IOCTL_PNX4008_MBX_GET_PARAM, &p))
		return -1;
	*v = (uint32_t)p.value;
	return 0;
}

int p1i_fb(int fd, struct p1i_fb *fb)
{
	return param(fd, PNX4008_MBX_PARAM_FB_GPU_ADDR, &fb->gpu) || param(fd, PNX4008_MBX_PARAM_FB_WIDTH, &fb->width) ||
	       param(fd, PNX4008_MBX_PARAM_FB_HEIGHT, &fb->height) || param(fd, PNX4008_MBX_PARAM_FB_STRIDE, &fb->stride)
	       ? -1 : 0;
}

int p1i_fb_flush(int fd, uint32_t y, uint32_t height, uint32_t flags)
{
	struct drm_pnx4008_mbx_fb_flush f = { .y = y, .height = height, .flags = flags };
	int ret;

	do
		ret = ioctl(fd, DRM_IOCTL_PNX4008_MBX_FB_FLUSH, &f);
	while (ret && errno == EINTR);
	return ret;
}
