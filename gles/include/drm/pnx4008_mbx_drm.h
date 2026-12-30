/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/*
 * PowerVR MBX Lite of the Philips/NXP PNX4008: the interface of /dev/dri/renderD*, driver name
 * "pnx4008-mbx".
 *
 * Buffers are GEM objects: create one, mmap() it at the offset from GEM_INFO, free it with
 * DRM_IOCTL_GEM_CLOSE. Command words name buffers by their address in the GPU; there is one address
 * space for all programs. Structures and numbers are those of the MBX driver of n72-linux
 * (https://github.com/n72-linux/linux, apple_mbx_drm.h) as far as they are the same thing here;
 * the words of a frame are not, see struct mbx_ta_frame.
 */
#ifndef _UAPI_PNX4008_MBX_DRM_H_
#define _UAPI_PNX4008_MBX_DRM_H_

#include <drm/drm.h>

#if defined(__cplusplus)
extern "C" {
#endif

#define DRM_PNX4008_MBX_GEM_CREATE	0x00
#define DRM_PNX4008_MBX_GEM_INFO	0x01
#define DRM_PNX4008_MBX_GEM_SYNC	0x02
#define DRM_PNX4008_MBX_SUBMIT		0x03
#define DRM_PNX4008_MBX_TA_FRAME	0x05
#define DRM_PNX4008_MBX_WAIT		0x06
#define DRM_PNX4008_MBX_GET_PARAM	0x07
#define DRM_PNX4008_MBX_FB_FLUSH	0x08

#define PNX4008_MBX_BO_CACHED	(1 << 0)	/* CPU mapping cached: GEM_SYNC around GPU use */

struct drm_pnx4008_mbx_gem_create {
	__u64 size;		/* in: bytes, rounded up to pages, at most 16 MiB */
	__u32 flags;		/* in: PNX4008_MBX_BO_* */
	__u32 handle;		/* out */
	__u32 gpu_addr;		/* out: the buffer's address in the GPU */
	__u32 pad;
};

struct drm_pnx4008_mbx_gem_info {
	__u32 handle;		/* in */
	__u32 gpu_addr;		/* out */
	__u64 mmap_offset;	/* out: for mmap() on the render node */
	__u64 size;		/* out: bytes */
};

#define MBX_SYNC_CLEAN		1	/* the GPU will read what the CPU wrote */
#define MBX_SYNC_FLUSH		2	/* the CPU will read what the GPU wrote: before the GPU writes */

struct drm_pnx4008_mbx_gem_sync {
	__u32 handle;
	__u32 op;		/* MBX_SYNC_* */
	__u32 offset;
	__u32 size;
};

/* 2D command words, without the end word; returns when they are done */
struct drm_pnx4008_mbx_submit {
	__u64 words;		/* user pointer to __u32 */
	__u32 count;
	__u32 timeout_ms;	/* 0: 500 ms */
	__u32 flags;		/* 0 */
	__u32 seq;		/* out: 0 */
};

/*
 * One 3D scene, drawn into a target of 32 bits per pixel over what is in it. The target is
 * mapped in the GPU, 128-byte aligned, its stride a multiple of 64 bytes, and not larger than about
 * 256 x 512 or 480 x 256 pixels (the tables of the tiles have to fit). The core keeps the depth by
 * itself while it draws; there is no depth buffer in memory.
 *
 * The words come in packets, as this core has a second port where every strip and list has to be
 * ended: a packet is one word with the number of words that follow (up to 0xffff), with
 * MBX_TA_PACKET_END if the strip or list ends after them, and then these words. The driver adds
 * the end of the scene.
 */
#define MBX_TA_PACKET_END	(1u << 31)
#define MBX_TA_ASYNC		(1 << 8)	/* return when the render has started; see WAIT */

/* mbx_ta_frame.stage: which wait failed */
#define MBX_TA_STAGE_DONE	0
#define MBX_TA_STAGE_TA_INIT	1
#define MBX_TA_STAGE_FEED	2
#define MBX_TA_STAGE_TA_DONE	3
#define MBX_TA_STAGE_RENDER_INIT1 4
#define MBX_TA_STAGE_RENDER_INIT2 5
#define MBX_TA_STAGE_RENDER	6

struct mbx_ta_frame {
	__u64 words;		/* user pointer to the packets */
	__u32 count;		/* words of all packets, with their first words */
	__u32 dst_gpu;
	__u32 width;		/* pixels */
	__u32 height;
	__u32 stride;		/* bytes */
	__u32 flags;		/* MBX_TA_* */
	__u32 timeout_ms;	/* for the render; 0: 500 ms */
	__u32 stage;		/* out: MBX_TA_STAGE_* */
	__u32 status;		/* out: the core's status when it failed */
	__u32 ta_us;		/* out: time for the words */
	union {
		__u32 render_us;	/* out */
		__u32 seq;		/* out, MBX_TA_ASYNC: number for WAIT, never 0 */
	};
	__u32 pad;		/* 0 */
};

struct mbx_wait {
	__u32 wait_seq;		/* in: 0 = only report */
	__u32 pad;		/* 0: a render has its own time limit */
	__u32 seq_submitted;	/* out */
	__u32 seq_done;		/* out */
};

#define PNX4008_MBX_PARAM_CORE_ID	1
#define PNX4008_MBX_PARAM_FB_GPU_ADDR	2	/* the display's framebuffer, mapped in the GPU */
#define PNX4008_MBX_PARAM_FB_WIDTH	3
#define PNX4008_MBX_PARAM_FB_HEIGHT	4
#define PNX4008_MBX_PARAM_FB_STRIDE	5	/* bytes */

struct drm_pnx4008_mbx_get_param {
	__u32 param;
	__u32 pad;
	__u64 value;		/* out */
};

/*
 * The display controller sends lines to the panel when the CPU writes them, but does not notice
 * the GPU's writes. This marks lines as changed. WAIT_BEFORE first waits until nothing is on its
 * way to the panel, WAIT_AFTER until the marked lines are there. No lines (height 0): only wait.
 * ENXIO: the display is off, nothing marked and nothing waited for.
 */
#define MBX_FB_WAIT_BEFORE	(1 << 0)
#define MBX_FB_WAIT_AFTER	(1 << 1)

struct drm_pnx4008_mbx_fb_flush {
	__u32 y;
	__u32 height;
	__u32 flags;
	__u32 pad;
};

#define DRM_IOCTL_PNX4008_MBX_GEM_CREATE \
	DRM_IOWR(DRM_COMMAND_BASE + DRM_PNX4008_MBX_GEM_CREATE, struct drm_pnx4008_mbx_gem_create)
#define DRM_IOCTL_PNX4008_MBX_GEM_INFO \
	DRM_IOWR(DRM_COMMAND_BASE + DRM_PNX4008_MBX_GEM_INFO, struct drm_pnx4008_mbx_gem_info)
#define DRM_IOCTL_PNX4008_MBX_GEM_SYNC \
	DRM_IOW(DRM_COMMAND_BASE + DRM_PNX4008_MBX_GEM_SYNC, struct drm_pnx4008_mbx_gem_sync)
#define DRM_IOCTL_PNX4008_MBX_SUBMIT \
	DRM_IOWR(DRM_COMMAND_BASE + DRM_PNX4008_MBX_SUBMIT, struct drm_pnx4008_mbx_submit)
#define DRM_IOCTL_PNX4008_MBX_TA_FRAME \
	DRM_IOWR(DRM_COMMAND_BASE + DRM_PNX4008_MBX_TA_FRAME, struct mbx_ta_frame)
#define DRM_IOCTL_PNX4008_MBX_WAIT \
	DRM_IOWR(DRM_COMMAND_BASE + DRM_PNX4008_MBX_WAIT, struct mbx_wait)
#define DRM_IOCTL_PNX4008_MBX_GET_PARAM \
	DRM_IOWR(DRM_COMMAND_BASE + DRM_PNX4008_MBX_GET_PARAM, struct drm_pnx4008_mbx_get_param)
#define DRM_IOCTL_PNX4008_MBX_FB_FLUSH \
	DRM_IOW(DRM_COMMAND_BASE + DRM_PNX4008_MBX_FB_FLUSH, struct drm_pnx4008_mbx_fb_flush)

#if defined(__cplusplus)
}
#endif

#endif
