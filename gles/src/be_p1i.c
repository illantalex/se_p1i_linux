/* SPDX-License-Identifier: MIT */
/*
 * p1i-gles: the MBX Lite of the PNX4008 through the kernel driver pnx4008-mbx.
 *
 * Collects the words of a scene and hands them over when the frame ends. The words are those of
 * n72-gles (be_mbx.c: state, textures, blending, combine) with these differences of the P1i's core,
 * which has no vertex processor:
 *   - a corner is x, y, z, 1/w, colour (ARGB)[, u, v[, u, v]]; nothing before it, no format words
 *   - lists, strips and fans end with a write to a second port: packets of the driver, see
 *     pnx4008_mbx_drm.h
 *   - the depth is kept only while a scene is drawn. A frame is one scene; if the program makes
 *     it two (glReadPixels, a texture changed in the middle), the second begins without depth.
 *
 *   state   0x10000040 | present bits: 0 ISP, 1 TSP, 2 texture 0 (3 words), 3 texture 1; then 0
 *   ISP     31:29 source blend, 28:26 destination blend, 25 blend unit, 22 colours blended between
 *           the corners, 21 set, 19:17 texture passes, 16 two textures, 14:13 01 translucent,
 *           10 alpha test, 11:9 depth function, 8 no colour, 7 no depth write
 *   TSP     31:29 alpha function, 28:21 alpha reference, 20:0 colour of the texture environment
 *   header  4 strip, 5 fan, 7 list in 31:28
 */
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gl_context.h"
#include <p1imem.h>
#include "pixfmt.h"

#define FIRST_WORDS	8192
#define MAX_WORDS	131072		/* the driver's limit */
#define PACKET_WORDS	0xff00		/* a packet holds 0xffff */

#define HDR_STRIP	0x40000000u
#define HDR_FAN		0x50000000u
#define HDR_LIST	0x70000000u
#define HDR_OFFSET	0x00020000u	/* a depth offset in the low 17 bits */
#define TSP_PLAIN	0xe0000000u
#define ISP_CLEAR_COLOR	0x22200e80u	/* always, no depth write */
#define ISP_CLEAR_DEPTH	0x22200f00u	/* no colour */
#define ISP_CLEAR_BOTH	0x22200e00u
#define FMT_ARGB8888	0x60000u	/* 2D */

struct p1i_backend {
	struct backend b;
	int fd;
	uint32_t *words, n, cap;
	uint32_t head;			/* the open packet's first word, + 1 */
	uint32_t list_from;		/* the open list: its first word, 0: none */
	int drew;			/* something is in the scene */
	int depth_ok;			/* the scene's depth has been cleared */
	int cleared;			/* the scene begins with a clear of all colours */
	int dirty;			/* textures were written: clean the cache before the next frame */
	int error_said;
	struct be_state cur;
	uint32_t isp, tsp, tex[6], hdr;
	int ntex;
	uint32_t sent[8];		/* the state the core has */
	int have_state;
	struct p1i_buf any;	/* a cached buffer to name when the cache is cleaned */
	struct zombie { struct p1i_buf b; uint32_t frame; } *zombies;	/* freed textures a scene still reads */
	int nzombies, zombie_cap;
};

/* texture combine words [unit][class][env] */
static const uint32_t combine_tab[2][5][5] = {
	{
		{ 0xc6084610, 0xc6087610, 0xc6084610, 0xc6087610, 0xc6084610 },	/* A8 */
		{ 0x86086610, 0xd6086610, 0x84e06610, 0xd6086610, 0xc6806610 },	/* L8 */
		{ 0x86084610, 0xd6086610, 0x84e04610, 0xd6087610, 0xc6804610 },	/* LA88 */
		{ 0x86086610, 0xd6086610, 0x84e06610, 0xd6086610, 0xc6806610 },	/* RGB */
		{ 0x86084610, 0xb1846610, 0x84e04610, 0xd6087610, 0xc6804610 },	/* RGBA */
	},
	{
		{ 0xce084e10, 0xce087610, 0xce084e10, 0xce087610, 0xce084e10 },	/* A8 */
		{ 0x8e086e10, 0xd6086e10, 0x8ce06e10, 0xd6086e10, 0xce806e10 },	/* L8 */
		{ 0x8e084e10, 0xd6086e10, 0x8ce04e10, 0xd6087610, 0xce804e10 },	/* LA88 */
		{ 0x8e086e10, 0xd6086e10, 0x8ce06e10, 0xd6086e10, 0xce806e10 },	/* RGB */
		{ 0x8e084e10, 0xb3846e10, 0x8ce04e10, 0xd6087610, 0xce804e10 },	/* RGBA */
	},
};

static const uint32_t texfmt_bits[] = {
	[BE_TEX_ARGB8888] = 0x18000, [BE_TEX_RGB565] = 0x04000, [BE_TEX_ARGB4444] = 0x08000,
	[BE_TEX_ARGB1555] = 0x00000, [BE_TEX_A8] = 0x14000, [BE_TEX_L8] = 0x14000, [BE_TEX_LA88] = 0x10000,
	[BE_TEX_PVRTC2] = 0x20000, [BE_TEX_PVRTC4] = 0x38000,
};


/* ----------------------------------------------------------- the words */

static int reserve(struct p1i_backend *m, uint32_t n)
{
	uint32_t cap = m->cap ? m->cap : FIRST_WORDS;
	uint32_t *p;

	n += m->n + 8;
	if (n <= m->cap)
		return 0;
	while (cap < n)
		cap *= 2;
	if (cap > MAX_WORDS)
		return -1;
	p = realloc(m->words, (size_t)cap * 4);
	if (!p)
		return -1;
	m->words = p;
	m->cap = cap;
	return 0;
}

static inline uint32_t fbits(float v)
{
	uint32_t u;

	memcpy(&u, &v, 4);
	return u;
}

/* place for n words of the open packet; reserve() came before */
static inline uint32_t *room(struct p1i_backend *m, uint32_t n)
{
	uint32_t *w;

	if (!m->head || m->n - m->head + n > PACKET_WORDS) {
		if (m->head)
			m->words[m->head - 1] = m->n - m->head;
		m->words[m->n++] = 0;
		m->head = m->n;
	}
	w = m->words + m->n;
	m->n += n;
	return w;
}

static void put(struct p1i_backend *m, uint32_t v) { *room(m, 1) = v; }

/* the open strip, fan or list is complete */
static void end_list(struct p1i_backend *m)
{
	if (!m->list_from)
		return;
	m->words[m->head - 1] = (m->n - m->head) | MBX_TA_PACKET_END;
	m->head = 0;
	m->list_from = 0;
}

static void scene_new(struct p1i_backend *m)
{
	m->n = 0;
	m->head = 0;
	m->list_from = 0;
	m->drew = 0;
	m->depth_ok = 0;
	m->cleared = 0;
	m->have_state = 0;
	m->b.state_epoch++;
}

static inline uint32_t argb(uint32_t abgr)
{
	uint32_t x = (abgr ^ abgr >> 16) & 0xff;

	return abgr ^ (x | x << 16);
}

static inline uint32_t *corner(uint32_t *w, const struct be_vertex *v, int ntex)
{
	const uint32_t *f = (const uint32_t *)v;

	_Static_assert(offsetof(struct be_vertex, abgr) == 12 && offsetof(struct be_vertex, u) == 16 &&
		       offsetof(struct be_vertex, q) == 32, "be_vertex");
	w[0] = f[0];
	w[1] = f[1];
	w[2] = f[2];
	w[3] = f[8];
	w[4] = argb(f[3]);
	if (!ntex)
		return w + 5;
	w[5] = f[4];
	w[6] = f[5];
	if (ntex == 1)
		return w + 7;
	w[7] = f[6];
	w[8] = f[7];
	return w + 9;
}

static void send_state(struct p1i_backend *m)
{
	uint32_t s[8] = { m->isp, m->tsp, m->tex[0], m->tex[1], m->tex[2], m->tex[3], m->tex[4], m->tex[5] };
	int i;

	if (m->have_state && !memcmp(s, m->sent, sizeof(s)))
		return;
	end_list(m);
	put(m, 0x10000043u | (m->ntex >= 1 ? 4u : 0) | (m->ntex >= 2 ? 8u : 0));
	put(m, m->isp);
	put(m, m->tsp);
	for (i = 0; i < 3 * m->ntex; i++)
		put(m, m->tex[i]);
	put(m, 0);
	memcpy(m->sent, s, sizeof(s));
	m->have_state = 1;
}

/* a triangle or strip that no state of the program is for */
static void own_shape(struct p1i_backend *m, uint32_t isp, uint32_t hdr, const float (*at)[2], int n, float z,
		      uint32_t color)
{
	uint32_t *w;
	int i;

	end_list(m);
	put(m, 0x10000043u);
	put(m, isp);
	put(m, TSP_PLAIN);
	put(m, 0);
	put(m, hdr);
	m->list_from = m->n;
	for (i = 0; i < n; i++) {
		w = room(m, 5);
		w[0] = fbits(at[i][0]);
		w[1] = fbits(at[i][1]);
		w[2] = fbits(z);
		w[3] = 0x3f800000;
		w[4] = color;
	}
	end_list(m);
	m->have_state = 0;
	m->b.state_epoch++;
}

static void whole(struct p1i_backend *m, uint32_t isp, float z, uint32_t color)
{
	float w = 2.f * (float)m->b.target->width, h = 2.f * (float)m->b.target->height;
	const float at[3][2] = { { 0, 0 }, { w, 0 }, { 0, h } };

	own_shape(m, isp, HDR_LIST, at, 3, z, color);
}

/* before anything with depth: the core does not begin with a depth of its own */
static void need_depth(struct p1i_backend *m)
{
	if (m->depth_ok || !(m->cur.flags & (BE_DEPTH_TEST | BE_DEPTH_WRITE)))
		return;
	m->depth_ok = 1;
	whole(m, ISP_CLEAR_DEPTH, 1.f, 0);
}

/* ----------------------------------------------------------- textures */

/*
 * One render runs at a time; the kernel lets the next job wait. Only the CPU has to wait here,
 * before it writes or frees what the render still reads.
 */
static pthread_mutex_t job_lock = PTHREAD_MUTEX_INITIALIZER;
static int job_fd = -1;
static uint32_t job_seq;		/* rendering, 0: none */
static uint32_t job_frame;		/* its backend.frame_id */

static void job_wait_locked(void)
{
	if (job_seq && p1i_wait(job_fd, job_seq))
		fprintf(stderr, "p1i-gles: a render failed: %s\n", strerror(errno));
	job_seq = 0;
}

static void job_wait(void)
{
	pthread_mutex_lock(&job_lock);
	job_wait_locked();
	pthread_mutex_unlock(&job_lock);
}

static uint32_t next_frame_id(void)
{
	static uint32_t ctr;
	uint32_t id = __atomic_add_fetch(&ctr, 1u, __ATOMIC_RELAXED);

	return id ? id : __atomic_add_fetch(&ctr, 1u, __ATOMIC_RELAXED);
}

static int p1i_level_stride(const struct gl_texture *t, int level)
{
	int w = t->sw >> level;

	return w < 16 ? 16 : w;
}

static uint32_t tex_index(const struct gl_texture *t, int level, int x, int y)
{
	if (t->twiddled) {
		int lw = t->lw - level, lh = t->lh - level;

		return pixfmt_twiddle(x, y, lw < 0 ? 0 : lw, lh < 0 ? 0 : lh);
	}
	return (uint32_t)y * (uint32_t)p1i_level_stride(t, level) + (uint32_t)x;
}

/* Free what no scene reads any more: nothing renders, and the open frame is not that of the texture */
static void bury(struct p1i_backend *m, int all)
{
	int i, k = 0;

	for (i = 0; i < m->nzombies; i++) {
		if (all || !m->b.frame_open || m->zombies[i].frame != m->b.frame_id)
			p1i_free(m->fd, &m->zombies[i].b);
		else
			m->zombies[k++] = m->zombies[i];
	}
	m->nzombies = k;
}

/* 1: kept until later */
static int keep(struct p1i_backend *m, const struct p1i_buf *buf, uint32_t frame)
{
	if (m->nzombies == m->zombie_cap) {
		int cap = m->zombie_cap ? 2 * m->zombie_cap : 32;
		void *p = realloc(m->zombies, (size_t)cap * sizeof(*m->zombies));

		if (!p)
			return 0;
		m->zombies = p;
		m->zombie_cap = cap;
	}
	m->zombies[m->nzombies].b = *buf;
	m->zombies[m->nzombies++].frame = frame;
	return 1;
}

static int in_use(struct p1i_backend *m, const struct gl_texture *t)
{
	return (m->b.frame_open && t->used_frame == m->b.frame_id) || (job_seq && t->used_frame == job_frame);
}

static int tex_alloc(struct backend *b, struct gl_texture *t)
{
	struct p1i_backend *m = (struct p1i_backend *)b;
	int pvrtc = pixfmt_is_pvrtc(t->fmt), twiddled = pvrtc || !t->rt, i, ww, hh;
	uint32_t off = 0, bpp = pixfmt_bpp(t->fmt);
	struct p1i_buf buf;

	if (t->levels > 1 && !twiddled)
		t->levels = 1;
	for (i = 0, ww = t->sw, hh = t->sh; i < t->levels; i++) {
		t->level_off[i] = off;
		off += pvrtc ? pvrtc_level_bytes(t->fmt, ww, hh) :
		       (uint32_t)(twiddled ? ww * hh : (ww < 16 ? 16 : ww) * hh) * bpp;
		ww = ww > 1 ? ww / 2 : 1;
		hh = hh > 1 ? hh / 2 : 1;
	}
	t->store_size = off;
	if (p1i_alloc(m->fd, off, !t->rt, &buf)) {	/* the core draws into rt ones: uncached */
		if (!m->nzombies)
			return -1;
		job_wait();
		bury(m, 0);
		if (p1i_alloc(m->fd, off, !t->rt, &buf))
			return -1;
	}
	t->store = buf.cpu;
	t->gpu = buf.gpu;
	t->handle = buf.handle;
	t->twiddled = twiddled;
	return 0;
}

static void tex_sync(struct backend *b, struct gl_texture *t)
{
	(void)b;
	pthread_mutex_lock(&job_lock);
	if (job_seq && (t->rt || t->used_frame == job_frame))
		job_wait_locked();
	pthread_mutex_unlock(&job_lock);
}

static void tex_free(struct backend *b, struct gl_texture *t)
{
	struct p1i_backend *m = (struct p1i_backend *)b;
	struct p1i_buf buf = { .cpu = t->store, .gpu = t->gpu, .handle = t->handle, .size = t->store_size };

	t->store = NULL;
	if (in_use(m, t)) {
		if (keep(m, &buf, t->used_frame))
			return;
		if (b->frame_open && t->used_frame == b->frame_id)
			b->ops->flush(b);
		job_wait();
	}
	if (t->rt)
		tex_sync(b, t);
	p1i_free(m->fd, &buf);
}

static int tex_rename(struct backend *b, struct gl_texture *t)
{
	struct p1i_backend *m = (struct p1i_backend *)b;
	struct p1i_buf old = { .cpu = t->store, .gpu = t->gpu, .handle = t->handle, .size = t->store_size }, buf;

	if (!in_use(m, t))
		return 1;
	if (p1i_alloc(m->fd, t->store_size, 1, &buf))
		return -1;
	if (!keep(m, &old, t->used_frame)) {
		p1i_free(m->fd, &buf);
		return -1;
	}
	memcpy(buf.cpu, old.cpu, t->store_size);
	t->store = buf.cpu;
	t->gpu = buf.gpu;
	t->handle = buf.handle;
	t->used_frame = 0;
	t->dirty = 1;
	return 0;
}

/* The driver cleans the whole cache whatever the buffer: once before the next frame is enough */
static void tex_dirty(struct backend *b, struct gl_texture *t)
{
	struct p1i_backend *m = (struct p1i_backend *)b;

	if (t->rt)
		return;
	m->dirty = 1;
}

static void clean(struct p1i_backend *m)
{
	if (m->dirty)
		p1i_sync(m->fd, &m->any, MBX_SYNC_CLEAN);
	m->dirty = 0;
}

static void target_cpu_read(struct backend *b, struct be_target *t)
{
	struct p1i_backend *m = (struct p1i_backend *)b;
	struct p1i_buf buf = { .handle = t->handle, .size = t->stride * t->height, .cached = 1 };

	job_wait();
	if (t->cached)
		p1i_sync(m->fd, &buf, MBX_SYNC_FLUSH);
}

static int copy_to_tex(struct backend *b, const struct be_target *src, int sx, int sy, int w, int h,
		       struct gl_texture *t)
{
	struct p1i_backend *m = (struct p1i_backend *)b;
	uint32_t stride = (uint32_t)p1i_level_stride(t, 0) * 4;
	const uint32_t words[16] = {
		0xa0000000 | FMT_ARGB8888 | stride, t->gpu,
		0x94000000 | FMT_ARGB8888 | src->stride, src->gpu,
		0x30000000 | (uint32_t)sx << 14 | (uint32_t)sy, 0x60800200, 0x8000cccc, 0xffffffff,
		0, (uint32_t)w << 16 | (uint32_t)h,
		0x70000000, 0x70000000, 0x70000000, 0x70000000, 0x70000000, 0x70000000,
	};

	if (!t->rt || !t->gpu || !src->gpu || stride > 0x7fff || src->stride > 0x7fff)
		return -1;
	job_wait();
	return p1i_2d(m->fd, words, 16) ? -1 : 0;
}

/*
 * Build a hardware TSP combine word (word 3 of a texture unit state) for GL_COMBINE.
 * Hardware computes (A * B) <op> (C * D) separately for Color [31:15] and Alpha [14:0].
 */
static inline uint32_t comb_a_rgb(uint32_t src)
{
	return src == 3 ? 0u : src;	/* CONST->0, PREV->1, TEX->2 */
}

static uint32_t combine_word(int unit, const struct be_tex_combine *cb, int *use_env, int *is_dot3)
{
	uint32_t s[3], o[3], cw = 0, aw = 0;
	uint32_t a = 3, b = 0, c = 3, d = 0, inv = 0, op = cb->rgb_scale;
	int k, nargs = cb->rgb_op == 0 ? 1 : cb->rgb_op == 4 ? 3 : 2;

	for (k = 0; k < 3; k++) {
		s[k] = (!unit && cb->src_rgb[k] == 1) ? 0u : cb->src_rgb[k];
		o[k] = cb->op_rgb[k];
		if (k < nargs && s[k] == 3)
			*use_env = 1;
	}
	switch (cb->rgb_op) {
	case 0:	/* REPLACE */
		a = 3; b = (o[0] >= 2 ? 4u : 0u) | s[0]; c = 3; d = 0;
		inv = (uint32_t)((o[0] & 1u) << 2) | 2u;	/* invB=inv0, invC=1 */
		break;
	case 1:	/* MODULATE */
	case 6:	/* DOT3_RGB */
	case 7: {	/* DOT3_RGBA */
		int ca0 = (s[0] != 0 && o[0] < 2), ca1 = (s[1] != 0 && o[1] < 2);
		uint32_t u0 = s[0], op0 = o[0], u1 = s[1], op1 = o[1];

		if (!ca0 && ca1) {
			u0 = s[1]; op0 = o[1];
			u1 = s[0]; op1 = o[0];
			ca0 = 1;
		}
		if (ca0) {
			a = comb_a_rgb(u0);
			b = (op1 >= 2 ? 4u : 0u) | u1;
			c = 3;
			d = cb->rgb_op == 6 ? 3u : cb->rgb_op == 7 ? 1u : 0u;
			inv = (uint32_t)((op0 & 1u) << 3) | (uint32_t)((op1 & 1u) << 2) | 2u;
		} else {
			/* primary RGB * something (including primary * primary) */
			if (u0 != 0 && u1 == 0 && op1 < 2) {
				uint32_t ts = u0, to = op0; u0 = u1; op0 = op1; u1 = ts; op1 = to;
			}
			a = 3; b = 0; c = u0;
			d = (op1 >= 2 ? 4u : 0u) | u1;
			inv = 8u | (uint32_t)((op0 & 1u) << 1) | (op1 & 1u);	/* invA=1 -> 0 + C*D */
			if (cb->rgb_op >= 6) {
				/* DOT3 with PRIM as arg0: swap into TEX slot not needed, A=3,invA=1 */
				op = cb->rgb_scale;
			}
		}
		if (cb->rgb_op >= 6)
			*is_dot3 = 1;
		break;
	}
	case 2:	/* ADD */
	case 3:	/* ADD_SIGNED */
	case 5:	/* SUBTRACT */
		a = 3; b = (o[0] >= 2 ? 4u : 0u) | s[0];
		c = 3; d = (o[1] >= 2 ? 4u : 0u) | s[1];
		inv = (uint32_t)((o[0] & 1u) << 2) | (o[1] & 1u);
		if (cb->rgb_op == 3) {
			op = 4u | cb->rgb_scale;
		} else if (cb->rgb_op == 5) {	/* the core has 1 - (x + y): x is 1 - arg 0 */
			op = 3u;
			inv ^= 4u;
		}
		break;
	case 4: {	/* INTERPOLATE: s0*s2 + s1*(1-s2) */
		uint32_t ca0 = (s[0] != 0 && o[0] < 2), cc1 = (s[1] != 3 && o[1] < 2);
		uint32_t ca1 = (s[1] != 0 && o[1] < 2), cc0 = (s[0] != 3 && o[0] < 2);
		uint32_t b2 = (o[2] >= 2 ? 4u : 0u) | s[2], i2 = o[2] & 1u;

		if (ca0 && cc1) {
			a = comb_a_rgb(s[0]); b = b2; c = s[1]; d = b2;
			inv = (uint32_t)((o[0] & 1u) << 3) | (i2 << 2) | (uint32_t)((o[1] & 1u) << 1) | (i2 ^ 1u);
		} else if (ca1 && cc0) {
			a = comb_a_rgb(s[1]); b = b2; c = s[0]; d = b2;
			inv = (uint32_t)((o[1] & 1u) << 3) | ((i2 ^ 1u) << 2) | (uint32_t)((o[0] & 1u) << 1) | i2;
		} else {
			/* fallback modulate */
			a = 2; b = 0; c = 3; d = 0; inv = 2; op = 0;
		}
		break;
	}
	}
	cw = a << 30 | b << 27 | c << 25 | d << 22 | inv << 18 | (op & 7u) << 15;
	if (cb->rgb_op == 7)
		return cw | 0x0610u | (cb->rgb_scale & 3u);

	nargs = cb->alpha_op == 0 ? 1 : cb->alpha_op == 4 ? 3 : 2;
	for (k = 0; k < 3; k++) {
		s[k] = (!unit && cb->src_alpha[k] == 1) ? 0u : cb->src_alpha[k];
		o[k] = cb->op_alpha[k];
		if (k < nargs && s[k] == 3)
			*use_env = 1;
	}
	a = 3; b = 0; c = 3; d = 0; inv = 0; op = cb->alpha_scale;
	switch (cb->alpha_op) {
	case 0:	/* REPLACE */
		a = 3; b = s[0]; c = 3; d = 0;
		inv = (uint32_t)((o[0] & 1u) << 2) | 2u;
		break;
	case 1:	/* MODULATE */
		if (s[0] != 3) {
			a = s[0]; b = s[1]; c = 3; d = 0;
			inv = (uint32_t)((o[0] & 1u) << 3) | (uint32_t)((o[1] & 1u) << 2) | 2u;
		} else if (s[1] != 3) {
			a = s[1]; b = s[0]; c = 3; d = 0;
			inv = (uint32_t)((o[1] & 1u) << 3) | (uint32_t)((o[0] & 1u) << 2) | 2u;
		} else {
			a = 3; b = 3; c = 3; d = 0;
			inv = (uint32_t)((o[0] & 1u) << 2) | 2u;
		}
		break;
	case 2:	/* ADD */
	case 3:	/* ADD_SIGNED */
	case 5:	/* SUBTRACT */
		a = 3; b = s[0]; c = 3; d = s[1];
		inv = (uint32_t)((o[0] & 1u) << 2) | (o[1] & 1u);
		if (cb->alpha_op == 3) {
			op = 4u | cb->alpha_scale;
		} else if (cb->alpha_op == 5) {
			op = 3u;
			inv ^= 4u;
		}
		break;
	case 4: {	/* INTERPOLATE */
		uint32_t u0 = s[0], u1 = s[1], u2 = s[2], i0 = o[0] & 1u, i1 = o[1] & 1u, i2 = o[2] & 1u;

		if (u0 != 3 && u1 != 3) {
			a = u0; b = u2; c = u1; d = u2;
			inv = (i0 << 3) | (i2 << 2) | (i1 << 1) | (i2 ^ 1u);
		} else {
			a = 2; b = 0; c = 3; d = 0; inv = 2; op = 0;
		}
		break;
	}
	}
	aw = a << 13 | b << 11 | c << 9 | d << 7 | inv << 3 | (op & 7u);
	return cw | aw;
}


static void tex_words(const struct gl_texture *t, int unit, uint8_t mode,
		      const struct be_tex_combine *cb, uint32_t *w, int *passes, int *use_env)
{
	uint32_t w1, w2, min_bits = 0, d_adjust;
	int lw = t->lw, lh = t->lh;	/* storage is at least 8x8: the front end replicates smaller images */
	int stride = (!t->twiddled && t->linear_stride) ? t->linear_stride : p1i_level_stride(t, 0);
	int mip_ok = t->levels > 1 && t->twiddled &&
		     (t->mip_mask & ((1u << t->levels) - 1u)) == ((1u << t->levels) - 1u);
	int max_level = 0, is_dot3 = 0;

	w1 = (t->wrap_s == GL_CLAMP_TO_EDGE ? 2u << 30 : 0) | (t->wrap_t == GL_CLAMP_TO_EDGE ? 2u << 28 : 0);
	w1 |= (uint32_t)(lw - 3) << 24 | (uint32_t)(lh - 3) << 20 | texfmt_bits[t->fmt];
	if (!t->twiddled && (stride & 8))
		w1 |= 1;
	/* filters: bit 31 bilinear, 30 trilinear (2 passes), 29 mipmap */
	*passes = 1;
	if (mip_ok) {
		switch (t->min_filter) {
		case GL_NEAREST_MIPMAP_NEAREST: min_bits = 0x20000000; max_level = t->levels - 1; break;
		case GL_LINEAR_MIPMAP_NEAREST: min_bits = 0xa0000000; max_level = t->levels - 1; break;
		case GL_NEAREST_MIPMAP_LINEAR: min_bits = 0x40000000; max_level = t->levels - 1; *passes = 2; break;
		case GL_LINEAR_MIPMAP_LINEAR: min_bits = 0xc0000000; max_level = t->levels - 1; *passes = 2; break;
		case GL_LINEAR: min_bits = 0x80000000; break;
		default: break;
		}
	} else if (t->min_filter == GL_LINEAR || t->min_filter == GL_LINEAR_MIPMAP_NEAREST ||
		   t->min_filter == GL_LINEAR_MIPMAP_LINEAR) {
		min_bits = 0x80000000;
	}
	if (max_level > 0)
		w1 |= (uint32_t)(max_level & 15) << 9;
	if (t->mag_filter == GL_LINEAR)
		min_bits |= 0x80000000;
	/* D_ADJUST (LOD bias): 9 for twiddled (7 for trilinear), 7 for linear */
	d_adjust = (!t->twiddled || (min_bits & 0x40000000u)) ? 7u : 9u;
	w2 = min_bits | d_adjust << 25 | (t->gpu >> 7);
	if (!t->twiddled)
		w2 |= ((uint32_t)stride & 0x7f0) << 14;
	if (mode == 5) {
		w[2] = combine_word(unit, cb, use_env, &is_dot3);
		if (is_dot3)
			w1 |= 0x2000u;
	} else {
		if (mode == 2)
			*use_env = 1;
		w[2] = combine_tab[unit][t->texclass][mode];
	}
	w[0] = w1;
	w[1] = w2;
}


/* --------------------------------------------------------------- state */

static const uint8_t src_code[11] = { 0, 1, 0, 0, 4, 5, 6, 7, 2, 3, 0 };	/* be_state codes -> hardware */
static const uint8_t dst_code[11] = { 0, 1, 2, 3, 4, 5, 6, 7, 0, 0, 0 };

/*
 * This core has no mask for single colours (the texture word's bits 5 to 8, which are said to be one
 * in the iPhone's, change nothing): it writes all, or, when red, green and blue are off, none.
 */
static int no_rgb(uint8_t disabled) { return (disabled & 7) == 7; }

static void build_words(struct p1i_backend *m, const struct be_state *s, uint32_t *isp, uint32_t *tsp,
			uint32_t *tex /* [6] */, int *ntex, uint32_t *hdr)
{
	uint32_t w = 0x200000;
	int passes = 0, blend = (s->flags & BE_BLEND) != 0, use_env0 = 0, use_env1 = 0;

	*ntex = 0;
	if (s->flags & BE_SMOOTH)
		w |= 0x400000;
	if (s->flags & BE_LOGIC_OP) {
		uint32_t op = (uint32_t)(s->logic_op & 15u);

		w |= 0x40000000u | (op << 26);
		if (op == (uint32_t)(GL_NOOP - GL_CLEAR))
			w |= 0x100u;
		else if (op != (uint32_t)(GL_COPY - GL_CLEAR))
			w |= 0x2000u;
	} else if (blend) {
		uint32_t sc = src_code[s->blend_src], dc = dst_code[s->blend_dst];

		w |= 0x02000000 | sc << 29 | dc << 26;
		if (s->blend_src == 10)
			w |= 0x20;
		if (!(sc == 1 && dc == 0))
			w |= 0x2000;
	} else {
		w |= 0x22000000;
	}
	if (s->flags & BE_ALPHA_TEST) {
		w = (w & ~0x2000u) | 0x4000;
		*tsp = (uint32_t)s->alpha_func << 29 | (uint32_t)s->alpha_ref << 21;
	} else {
		*tsp = TSP_PLAIN;
	}
	if (s->flags & BE_TEXTURE) {
		int p0 = 1, p1 = 0;

		tex_words(s->tex, 0, s->tex_env, &s->combine[0], tex, &p0, &use_env0);
		*ntex = 1;
		passes = p0;
		if ((s->flags & BE_TEXTURE1) && s->tex1) {
			tex_words(s->tex1, 1, s->tex1_env, &s->combine[1], tex + 3, &p1, &use_env1);
			*ntex = 2;
			passes += p1;
			w |= 0x10000u;	/* dual-texture bit */
		}
		w |= (uint32_t)passes << 17;
		if (use_env0 || use_env1) {	/* BLEND / CONSTANT: A6 R5 G5 B5 in TSP low 21 bits */
			uint32_t e = use_env1 ? s->env_color1 : s->env_color;

			*tsp |= (e >> 26) << 15 | ((e & 0xff) >> 3) << 10 | ((e >> 8 & 0xff) >> 3) << 5 |
				((e >> 16 & 0xff) >> 3);
		}
	}
	w |= (uint32_t)s->depth_func << 9;
	if (!(s->flags & BE_DEPTH_WRITE))
		w |= 0x80;
	if (!(s->flags & BE_COLOR_WRITE) || no_rgb(s->color_disable))
		w |= 0x100;
	*isp = w;

	*hdr = HDR_LIST;
	if (s->flags & BE_POLY_OFFSET) {
		int u = s->poly_offset;

		*hdr |= HDR_OFFSET;
		*hdr |= u < 0 ? 0x10000 | (uint32_t)(-u & 0xffff) : (uint32_t)(u & 0xffff);
	}
}


static void be_state(struct backend *b, const struct be_state *s)
{
	struct p1i_backend *m = (struct p1i_backend *)b;
	uint32_t hdr;

	m->cur = *s;
	memset(m->tex, 0, sizeof(m->tex));
	build_words(m, s, &m->isp, &m->tsp, m->tex, &m->ntex, &hdr);
	if (hdr != m->hdr) {
		end_list(m);
		m->hdr = hdr;
	}
	if ((s->flags & BE_TEXTURE) && s->tex)
		s->tex->used_frame = b->frame_id;
	if ((s->flags & BE_TEXTURE1) && s->tex1)
		s->tex1->used_frame = b->frame_id;
}

/* ---------------------------------------------------------------- draw */

/* n words more; when the scene gets too long, what is there is drawn first */
static int make_room(struct p1i_backend *m, uint32_t n)
{
	if (reserve(m, n + 64) == 0)
		return 0;
	m->b.ops->flush(&m->b);
	scene_new(m);
	be_state(&m->b, &m->cur);
	return reserve(m, n + 64);
}

/* n corners, as a list, a strip or a fan; room for them is there */
static void corners(struct p1i_backend *m, GLenum mode, const struct be_vertex *v, const uint16_t *idx, int n)
{
	int ntex = m->ntex, size = ntex == 2 ? 9 : ntex ? 7 : 5, i, k;

	if (mode != GL_TRIANGLES)
		end_list(m);
	if (!m->list_from) {
		/* the header's low bits are the depth offset */
		put(m, (mode == GL_TRIANGLES ? HDR_LIST : mode == GL_TRIANGLE_FAN ? HDR_FAN : HDR_STRIP) | (m->hdr & 0x3ffff));
		m->list_from = m->n;
	}
	for (i = 0; i < n; i += k) {	/* whole corners into packets */
		uint32_t *w;
		int j;

		k = n - i < 1024 ? n - i : 1024;
		w = room(m, (uint32_t)(k * size));
		if (idx)
			for (j = i; j < i + k; j++)
				w = corner(w, &v[idx[j]], ntex);
		else
			for (j = i; j < i + k; j++)
				w = corner(w, &v[j], ntex);
	}
	if (mode != GL_TRIANGLES)
		end_list(m);
}

/* the corner of triangle t that is neither a nor b, which both have to be corners of it; or -1 */
static inline int other(const uint16_t *t, int a, int b)
{
	if (t[0] == a) return t[1] == b ? t[2] : t[2] == b ? t[1] : -1;
	if (t[1] == a) return t[0] == b ? t[2] : t[2] == b ? t[0] : -1;
	if (t[2] == a) return t[0] == b ? t[1] : t[1] == b ? t[0] : -1;
	return -1;
}

/*
 * Half of a frame's time is the words' way into the core, and a triangle that has two corners of the
 * one before can do with one instead of three. (The front end has taken the back faces out already
 * and flat shading does not come here, so the order of the corners is of no matter.)
 */
static void list_as_strips(struct p1i_backend *m, const struct be_vertex *v, const uint16_t *idx, int n)
{
	uint16_t s[256];
	int i, k, from = 0;

	for (i = 0; i + 5 < n; ) {
		const uint16_t *t = idx + i, *u = t + 3;
		int x = -1, p = 0, q = 0;

		/* the edge t and u have in common */
		if ((x = other(u, t[1], t[2])) >= 0) { s[0] = t[0]; p = t[1]; q = t[2]; }
		else if ((x = other(u, t[0], t[2])) >= 0) { s[0] = t[1]; p = t[0]; q = t[2]; }
		else if ((x = other(u, t[0], t[1])) >= 0) { s[0] = t[2]; p = t[0]; q = t[1]; }
		if (x < 0) {
			i += 3;
			continue;
		}
		/* the one of the two that goes on into the third triangle comes second */
		if (i + 8 < n && other(u + 3, q, x) < 0) {
			int y = p;

			p = q;
			q = y;
		}
		s[1] = (uint16_t)p; s[2] = (uint16_t)q; s[3] = (uint16_t)x;
		k = 4;
		for (u += 3; u + 2 < idx + n && k < 256; u += 3) {
			x = other(u, s[k - 2], s[k - 1]);
			if (x < 0)
				break;
			s[k++] = (uint16_t)x;
		}
		if (i > from)
			corners(m, GL_TRIANGLES, v, idx + from, i - from);
		corners(m, GL_TRIANGLE_STRIP, v, s, k);
		from = i += 3 * (k - 2);
	}
	if (n > from)
		corners(m, GL_TRIANGLES, v, idx + from, n - from);
}

static void draw_run(struct backend *b, GLenum mode, const struct be_vertex *v, const uint16_t *idx, int n)
{
	struct p1i_backend *m = (struct p1i_backend *)b;
	int size = m->ntex == 2 ? 9 : m->ntex ? 7 : 5;

	if (!b->frame_open || n < 3 || make_room(m, (uint32_t)(n * size + n)))
		return;
	need_depth(m);
	send_state(m);
	if (mode == GL_TRIANGLES && idx && (m->cur.flags & BE_SMOOTH))
		list_as_strips(m, v, idx, n);
	else
		corners(m, mode, v, idx, n);
	m->drew = 1;
	b->stat_tris += (uint32_t)(mode == GL_TRIANGLES ? n / 3 : n - 2);
}

static void draw(struct backend *b, enum be_prim prim, const struct be_vertex *v, int n, float size)
{
	(void)size;
	if (prim == BE_TRIANGLES)	/* the front end makes lines and points into triangles */
		draw_run(b, GL_TRIANGLES, v, NULL, n - n % 3);
}

static void draw_quad(struct backend *b, const struct be_vertex q[4], int exact_nearest)
{
	struct p1i_backend *m = (struct p1i_backend *)b;
	uint32_t was = m->tex[1];

	if (exact_nearest && m->ntex)	/* texel on pixel: nothing to smooth */
		m->tex[1] &= ~0x80000000u;
	draw_run(b, GL_TRIANGLE_STRIP, q, NULL, 4);
	m->tex[1] = was;
}

static void be_clear(struct backend *b, uint32_t mask, uint32_t abgr, float depth, int x, int y, int w, int h)
{
	struct p1i_backend *m = (struct p1i_backend *)b;
	struct be_target *t = b->target;
	int color = (mask & GL_COLOR_BUFFER_BIT) != 0, zb = (mask & GL_DEPTH_BUFFER_BIT) != 0;
	int full = x <= 0 && y <= 0 && x + w >= (int)t->width && y + h >= (int)t->height;
	uint32_t isp;

	if (color && (mask & BE_CLEAR_MASKED) && no_rgb((uint8_t)~b->clear_color_mask))
		color = 0;
	isp = color ? zb ? ISP_CLEAR_BOTH : ISP_CLEAR_COLOR : ISP_CLEAR_DEPTH;
	if (!b->frame_open || !(color || zb) || make_room(m, 128))
		return;
	if (color && zb && full) {
		scene_new(m);		/* nothing of what was there before can be seen */
		m->cleared = 1;
		m->depth_ok = 1;
		whole(m, isp, depth, argb(abgr));
		m->drew = 1;
		return;
	}
	if (zb && !full && !m->depth_ok) {
		m->depth_ok = 1;
		whole(m, ISP_CLEAR_DEPTH, 1.f, 0);
	}
	if (zb)
		m->depth_ok = 1;
	if (color && full && !m->n)
		m->cleared = 1;
	if (full) {
		float fw = 2.f * (float)t->width, fh = 2.f * (float)t->height;
		const float at[3][2] = { { 0, 0 }, { fw, 0 }, { 0, fh } };

		own_shape(m, isp, HDR_LIST, at, 3, zb ? depth : .5f, argb(abgr));
	} else {
		float x0 = (float)x, y0 = (float)y, x1 = (float)(x + w), y1 = (float)(y + h);
		const float at[4][2] = { { x0, y0 }, { x0, y1 }, { x1, y0 }, { x1, y1 } };

		own_shape(m, isp, HDR_STRIP, at, 4, zb ? depth : .5f, argb(abgr));
	}
	m->drew = 1;
}

/* -------------------------------------------------------------- frames */

static void begin(struct backend *b, struct be_target *t)
{
	struct p1i_backend *m = (struct p1i_backend *)b;

	b->target = t;
	b->frame_open = 1;
	m->hdr = HDR_LIST;
	scene_new(m);
}

static int flush(struct backend *b)
{
	struct p1i_backend *m = (struct p1i_backend *)b;
	struct be_target *t = b->target;
	struct mbx_ta_frame f = { 0 };
	int ret;

	if (!b->frame_open || !m->drew)
		return 0;
	end_list(m);
	if (m->head)		/* a state nothing followed */
		m->words[m->head - 1] = m->n - m->head;
	clean(m);
	f.words = (uintptr_t)m->words;
	f.count = m->n;
	f.dst_gpu = t->gpu;
	f.width = t->width;
	f.height = t->height;
	f.stride = t->stride;
	f.flags = t->sync ? 0 : MBX_TA_ASYNC;
	pthread_mutex_lock(&job_lock);
	do
		ret = p1i_frame(m->fd, &f);
	while (ret && errno == EINTR);
	if (!ret && (f.flags & MBX_TA_ASYNC)) {
		job_fd = m->fd;
		job_seq = f.seq;
		job_frame = b->frame_id;
	}
	pthread_mutex_unlock(&job_lock);
	if (!ret && m->nzombies)
		bury(m, 0);	/* the driver let the render before this one end first */
	b->stat_words += m->n;
	b->stat_ta_us += f.ta_us;
	if (ret) {
		if (m->error_said++ < 10)
			fprintf(stderr, "p1i-gles: a scene of %u words, %ux%u, was not drawn: %s (stage %u, status %08x)\n",
				m->n, f.width, f.height, strerror(errno), f.stage, f.status);
	} else {
		t->undefined = 0;
	}
	/*
	 * In the middle of a frame (glReadPixels, glFinish) the core forgets the depth. When the scene
	 * began with a clear of everything it can be drawn once more, together with what follows.
	 */
	if (!ret && m->cleared && m->depth_ok && m->n < MAX_WORDS / 4) {
		m->drew = 0;
		m->have_state = 0;
		m->head = 0;
		m->b.state_epoch++;
	} else {
		scene_new(m);
	}
	return ret;
}

static void be_sync(struct backend *b)
{
	(void)b;
	job_wait();
}

static void sync_scanout(struct backend *b, uint32_t gpu)
{
	(void)b; (void)gpu;
	job_wait();
}

static int finish(struct backend *b)
{
	int ret = flush(b);

	job_wait();
	return ret;
}

static void end(struct backend *b)
{
	flush(b);
	b->frame_open = 0;
	b->target = NULL;
	b->frame_id = next_frame_id();
}

static void destroy(struct backend *b)
{
	struct p1i_backend *m = (struct p1i_backend *)b;

	pthread_mutex_lock(&job_lock);
	if (job_fd == m->fd)
		job_wait_locked();
	pthread_mutex_unlock(&job_lock);
	bury(m, 1);
	free(m->zombies);
	p1i_free(m->fd, &m->any);
	free(m->words);
	free(m);
}

static const struct be_ops p1i_ops = {
	.name = "PowerVR MBX Lite (PNX4008)",
	.tex_alloc = tex_alloc,
	.tex_free = tex_free,
	.tex_dirty = tex_dirty,
	.tex_sync = tex_sync,
	.tex_rename = tex_rename,
	.tex_index = tex_index,
	.target_cpu_read = target_cpu_read,
	.sync = be_sync,
	.sync_scanout = sync_scanout,
	.copy_to_tex = copy_to_tex,
	.begin = begin,
	.clear = be_clear,
	.state = be_state,
	.draw = draw,
	.draw_run = draw_run,
	.draw_quad = draw_quad,
	.flush = flush,
	.finish = finish,
	.end = end,
	.destroy = destroy,
};

struct backend *be_p1i_create(int fd)
{
	struct p1i_backend *m = calloc(1, sizeof(*m));

	if (!m)
		return NULL;
	m->b.ops = &p1i_ops;
	m->b.frame_id = next_frame_id();
	m->fd = fd;
	m->hdr = HDR_LIST;
	if (p1i_alloc(fd, 4096, 1, &m->any)) {
		free(m);
		return NULL;
	}
	if (reserve(m, 64)) {
		p1i_free(fd, &m->any);
		free(m);
		return NULL;
	}
	return &m->b;
}
