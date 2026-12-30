/* SPDX-License-Identifier: MIT */
/*
 * The kernel driver and the core for the PC: buffers in memory, and scenes drawn from their words
 * alone. It is strict: any word that be_p1i.c has no reason to send stops the program.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <pthread.h>
#include <p1imem.h>

uint32_t host_scenes, host_words, host_lists, host_strips, host_fans, host_tris, host_bufs, host_syncs;
float host_guard = 0.f;		/* corners may be this far outside of the target */

static struct { uint8_t *mem; uint32_t gpu, size; int cached; } bo[4096];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;	/* the kernel's */
static uint32_t next_gpu = 0x100000, seq;


#define STOP(...) do { fprintf(stderr, "SIMULATED CORE: " __VA_ARGS__); fputc('\n', stderr); abort(); } while (0)

int p1i_open(void) { return 1000; }

static int alloc_locked(int fd, uint32_t size, int cached, struct p1i_buf *b)
{
	unsigned i;

	size = (size + 4095) & ~4095u;
	if (size > 16u << 20) {
		errno = EINVAL;
		return -1;
	}
	for (i = 1; i < 4096 && bo[i].mem; i++)
		;
	if (i == 4096)
		STOP("too many buffers");
	bo[i].mem = calloc(1, size);
	bo[i].size = size;
	bo[i].cached = cached;
	if (next_gpu + size > 0x1f00000)
		next_gpu = 0x100000;
	for (unsigned k = 1; k < 4096; k++)	/* first fit from there on */
		if (bo[k].mem && k != i && next_gpu < bo[k].gpu + bo[k].size && next_gpu + size > bo[k].gpu) {
			next_gpu = bo[k].gpu + bo[k].size;
			k = 0;
			if (next_gpu + size > 0x2000000) {
				free(bo[i].mem);
				bo[i].mem = NULL;
				next_gpu = 0x100000;
				errno = ENOSPC;
				return -1;
			}
		}
	bo[i].gpu = next_gpu;
	next_gpu += size;
	*b = (struct p1i_buf){ .cpu = bo[i].mem, .gpu = bo[i].gpu, .handle = i, .size = size, .cached = cached };
	host_bufs++;
	return 0;
}

static void free_locked(int fd, struct p1i_buf *b)
{
	if (!b->cpu)
		return;
	if (!b->handle || b->handle >= 4096 || bo[b->handle].mem != b->cpu)
		STOP("free of an unknown buffer %u", b->handle);
	memset(b->cpu, 0xdd, bo[b->handle].size);
	free(b->cpu);
	bo[b->handle].mem = NULL;
	host_bufs--;
	memset(b, 0, sizeof(*b));
}

void p1i_sync(int fd, const struct p1i_buf *b, uint32_t op)
{
	if (!b->cached)
		return;
	if (!b->handle || !bo[b->handle].mem || b->size > bo[b->handle].size)
		STOP("sync of an unknown buffer");
	host_syncs++;
}

static uint8_t *at(uint32_t gpu, uint32_t n)
{
	unsigned i;

	for (i = 1; i < 4096; i++)
		if (bo[i].mem && gpu >= bo[i].gpu && gpu + n <= bo[i].gpu + bo[i].size)
			return bo[i].mem + (gpu - bo[i].gpu);
	STOP("nothing at %08x (%u bytes)", gpu, n);
}

struct corner { float x, y, z, q; uint32_t c; float t[2][2]; };
struct state { uint32_t isp, tsp, tex[2][3]; int ntex; };

static float *zbuf;
static struct mbx_ta_frame *fr;
static uint8_t *dst;
static struct state st;
static uint32_t hdr;

static int spread(int v) { int r = 0, i; for (i = 0; i < 11; i++) r |= ((unsigned)v >> i & 1) << (2 * i); return r; }

static uint32_t texel(const uint32_t *t, int x, int y, int level)
{
	int lw = (int)(t[0] >> 24 & 15) + 3, lh = (int)(t[0] >> 20 & 15) + 3, w, h, k, n;
	uint32_t base = (t[1] & 0x3ffff) << 7, fmt = t[0] & 0x3c000, v;
	const uint8_t *p;

	for (; level > 0; level--) {		/* the next smaller picture lies behind */
		base += (uint32_t)(1 << (lw + lh)) * (fmt == 0x18000 ? 4 : fmt == 0x14000 ? 1 : 2);
		lw -= lw > 0;
		lh -= lh > 0;
	}
	w = 1 << lw;
	h = 1 << lh;

	x = t[0] >> 30 ? x < 0 ? 0 : x >= w ? w - 1 : x : x & (w - 1);
	y = (t[0] >> 28 & 3) ? y < 0 ? 0 : y >= h ? h - 1 : y : y & (h - 1);
	if (t[1] & 0x1fc0000) {		/* linear: the stride is in the address word's upper bits */
		uint32_t stride = (t[1] >> 14 & 0x7f0) | (t[0] & 1 ? 8 : 0);

		if (fmt != 0x18000) STOP("linear texture of format %x", fmt);
		return *(const uint32_t *)at(base + (uint32_t)(y * (int)stride + x) * 4, 4);
	}
	k = lw < lh ? lw : lh;
	n = spread(y & ((1 << k) - 1)) | spread(x & ((1 << k) - 1)) << 1;
	n |= (lw > lh ? x >> k : y >> k) << (2 * k);
	switch (fmt) {
	case 0x18000: return *(const uint32_t *)at(base + (uint32_t)n * 4, 4);
	case 0x04000: v = *(const uint16_t *)at(base + (uint32_t)n * 2, 2);
		return 0xff000000 | (v >> 11) * 255 / 31 << 16 | (v >> 5 & 63) * 255 / 63 << 8 | (v & 31) * 255 / 31;
	case 0x08000: v = *(const uint16_t *)at(base + (uint32_t)n * 2, 2);
		return (v >> 12) * 17 << 24 | (v >> 8 & 15) * 17 << 16 | (v >> 4 & 15) * 17 << 8 | (v & 15) * 17;
	case 0x00000: v = *(const uint16_t *)at(base + (uint32_t)n * 2, 2);
		return (v >> 15) * 255 << 24 | (v >> 10 & 31) * 255 / 31 << 16 | (v >> 5 & 31) * 255 / 31 << 8 | (v & 31) * 255 / 31;
	case 0x14000: v = *at(base + (uint32_t)n, 1); return v * 0x01010101u;
	case 0x10000: p = at(base + (uint32_t)n * 2, 2); return (uint32_t)p[1] << 24 | p[0] * 0x010101u;
	}
	STOP("texture format %x", fmt);
}

static uint32_t mix(uint32_t a, uint32_t b, int f)
{
	uint32_t r = 0, i;

	for (i = 0; i < 32; i += 8)
		r |= (((a >> i & 255) * (uint32_t)(256 - f) + (b >> i & 255) * (uint32_t)f) >> 8) << i;
	return r;
}

static uint32_t sample_level(const uint32_t *t, float u, float v, int level)
{
	int w = (8 << (t[0] >> 24 & 15)) >> level, h = (8 << (t[0] >> 20 & 15)) >> level;
	float x = u * (float)(w ? w : 1), y = v * (float)(h ? h : 1);
	int ix, iy, fx, fy;

	if (!(t[1] >> 31))
		return texel(t, (int)floorf(x), (int)floorf(y), level);
	x -= .5f; y -= .5f;
	ix = (int)floorf(x); iy = (int)floorf(y);
	fx = (int)((x - (float)ix) * 256.f); fy = (int)((y - (float)iy) * 256.f);
	return mix(mix(texel(t, ix, iy, level), texel(t, ix + 1, iy, level), fx),
		   mix(texel(t, ix, iy + 1, level), texel(t, ix + 1, iy + 1, level), fx), fy);
}

/* lod: log2 of texels per pixel */
static uint32_t sample(const uint32_t *t, float u, float v, float lod)
{
	int most = (int)(t[0] >> 9 & 15), l;

	if (!(t[1] & 0x60000000) || !most || t[1] & 0x1fc0000)
		return sample_level(t, u, v, 0);
	lod = lod < 0.f ? 0.f : lod > (float)most ? (float)most : lod;
	if (!(t[1] & 0x40000000))
		return sample_level(t, u, v, (int)(lod + .5f));
	l = (int)lod;
	return mix(sample_level(t, u, v, l), sample_level(t, u, v, l < most ? l + 1 : l), (int)((lod - (float)l) * 256.f));
}

/* (A * B) op (C * D), for the colours in the upper half of the word and for the alpha in the lower one */
static uint32_t combine(uint32_t w, uint32_t prim, uint32_t prev, uint32_t tex, uint32_t env, int dot3)
{
	const uint32_t in[4] = { prim, prev, tex, env };
	uint32_t out = 0;
	int ch;

	int dot = 0;

	for (ch = 0; ch < 4; ch++) {
		int s = ch < 3 ? ch * 8 : 24, a, b, c, d, r, op, inv, alpha = ch == 3;
		uint32_t A = alpha ? w >> 13 & 3 : w >> 30, B = alpha ? w >> 11 & 3 : w >> 27 & 7;
		uint32_t C = alpha ? w >> 9 & 3 : w >> 25 & 3, D = alpha ? w >> 7 & 3 : w >> 22 & 7;

		inv = (int)(alpha ? w >> 3 & 15 : w >> 18 & 15);
		op = (int)(alpha ? w & 7 : w >> 15 & 7);
		/* A: 0 constant, 1 before, 2 texture, 3 one (alpha: 0 corner); C: 0 corner, 1 before, 2 texture, 3 one */
		a = A == 3 ? 255 : (int)((A == 0 && !alpha ? env : in[A]) >> s & 255);
		b = (int)(in[B & 3] >> (B & 4 ? 24 : s) & 255);
		c = C == 3 ? 255 : (int)(in[C] >> s & 255);
		d = (int)(in[D & 3] >> (D & 4 ? 24 : s) & 255);
		if (inv & 8) a = 255 - a;
		if (inv & 4) b = 255 - b;
		if (inv & 2) c = 255 - c;
		if (inv & 1) d = 255 - d;
		if (ch < 3)
			dot += (a - 128) * (b - 128);
		r = (a * b + 127) / 255;
		d = (c * d + 127) / 255;
		if (op == 3) r = 255 - r - d;		/* measured on the P1i */
		else r += d;
		if (op & 4) r -= 128;
		if (op != 3) r *= 1 << (op & 3);
		out |= (uint32_t)(r < 0 ? 0 : r > 255 ? 255 : r) << s;
	}
	if (dot3) {
		dot = (int)((float)(dot * 4) / 255.f + .5f);
		dot = dot < 0 ? 0 : dot > 255 ? 255 : dot;
		out = (out & 0xff000000u) | (uint32_t)dot * 0x10101u;
		if ((w >> 22 & 7) == 1)		/* DOT3_RGBA */
			out = (uint32_t)dot * 0x1010101u;
	}
	return out;
}

static int passes(uint32_t func, float a, float b)
{
	switch (func & 7) {
	case 0: return 0; case 1: return a < b; case 2: return a == b; case 3: return a <= b;
	case 4: return a > b; case 5: return a != b; case 6: return a >= b; default: return 1;
	}
}

static int factor(int code, int src_side, int ch, uint32_t s, uint32_t d)
{
	int sa = (int)(s >> 24), da = (int)(d >> 24), o = (int)((src_side ? d : s) >> (8 * ch) & 255);

	switch (code) {
	case 0: return 0; case 1: return 255; case 2: return o; case 3: return 255 - o;
	case 4: return sa; case 5: return 255 - sa; case 6: return da; default: return 255 - da;
	}
}

static void pixel(int x, int y, float z, uint32_t prim, float uv[2][2], const float lod[2])
{
	uint32_t *px = (uint32_t *)(dst + (uint32_t)y * fr->stride) + x, col = prim, isp = st.isp;
	uint32_t env = (st.tsp >> 15 & 63) * 255 / 63 << 24 | (st.tsp >> 10 & 31) * 255 / 31 << 16 |
		       (st.tsp >> 5 & 31) * 255 / 31 << 8 | (st.tsp & 31) * 255 / 31;
	float *zp = zbuf + y * (int)fr->width + x;
	int i;

	for (i = 0; i < st.ntex; i++)
		col = combine(st.tex[i][2], prim, col, sample(st.tex[i], uv[i][0], uv[i][1], lod[i]), env,
			      (int)(st.tex[i][0] >> 13 & 1));
	if ((isp & 0x6000) == 0x4000 && !passes(st.tsp >> 29, (float)(col >> 24), (float)(st.tsp >> 21 & 255)))
		return;
	if (!passes(isp >> 9, z, *zp))
		return;
	if (!(isp & 0x80))
		*zp = z;
	if (isp & 0x100)
		return;
	if (isp & 0x02000000) {
		uint32_t d = *px, r = 0;

		for (i = 0; i < 4; i++) {
			int fs = isp & 0x20 && i < 3 ? (col >> 24 < 255 - (d >> 24) ? (int)(col >> 24) : 255 - (int)(d >> 24)) :
				 isp & 0x20 ? 255 : factor((int)(isp >> 29), 1, i, col, d);
			int v = ((int)(col >> (8 * i) & 255) * fs +
				 (int)(d >> (8 * i) & 255) * factor((int)(isp >> 26 & 7), 0, i, col, d) + 127) / 255;

			r |= (uint32_t)(v > 255 ? 255 : v) << (8 * i);
		}
		col = r;
	} else if (isp & 0x40000000) {
		uint32_t d = *px, op = isp >> 26 & 15, r = 0;	/* bits: s and d, s and not d, not s and d, neither */

		if (op & 1) r |= col & d;
		if (op & 2) r |= col & ~d;
		if (op & 4) r |= ~col & d;
		if (op & 8) r |= ~col & ~d;
		col = r;
	} else {
		STOP("ISP word %08x: neither blending nor a logic operation", isp);
	}
	*px = col;
}

static float edge(const struct corner *a, const struct corner *b, float x, float y)
{
	return (b->x - a->x) * (y - a->y) - (b->y - a->y) * (x - a->x);
}

static int top_left(const struct corner *a, const struct corner *b)
{
	return b->y < a->y || (b->y == a->y && b->x > a->x);
}

static float lod_at(const struct corner *const v[3], int k, float area, float x, float y)
{
	float at[3][2], w = (float)(8 << (st.tex[k][0] >> 24 & 15)), h = (float)(8 << (st.tex[k][0] >> 20 & 15)), dx, dy;
	int p, i;

	for (p = 0; p < 3; p++) {
		float px = x + (p == 1), py = y + (p == 2), q = 0, s = 0, t = 0;

		for (i = 0; i < 3; i++) {
			float e = edge(v[(i + 1) % 3], v[(i + 2) % 3], px, py) / area * v[i]->q;

			q += e; s += e * v[i]->t[k][0]; t += e * v[i]->t[k][1];
		}
		at[p][0] = s / q * w;
		at[p][1] = t / q * h;
	}
	dx = hypotf(at[1][0] - at[0][0], at[1][1] - at[0][1]);
	dy = hypotf(at[2][0] - at[0][0], at[2][1] - at[0][1]);
	return log2f(dx > dy ? dx : dy);
}

static void triangle(const struct corner *a, const struct corner *b, const struct corner *c)
{
	const struct corner *v[3] = { a, b, c };
	float area = edge(a, b, c->x, c->y);
	int x, y, x0, x1, y0, y1, i, k, w = (int)fr->width, h = (int)fr->height, smooth = st.isp >> 22 & 1;
	int off = hdr & 0x20000 ? (hdr & 0x10000 ? -(int)(hdr & 0xffff) : (int)(hdr & 0xffff)) : 0;

	host_tris++;
	for (i = 0; i < 3; i++)
		if (!(v[i]->x >= -host_guard - .01f && v[i]->x <= 2.f * (float)w && v[i]->y >= -host_guard - .01f && v[i]->y <= 2.f * (float)h &&
		      v[i]->z >= 0.f && v[i]->z <= 1.f && v[i]->q > 0.f))
			STOP("corner %g %g %g %g", v[i]->x, v[i]->y, v[i]->z, v[i]->q);
	if (area == 0.f)
		return;
	if (area < 0.f) {
		v[1] = c; v[2] = b;
		area = -area;
	}
#define MINMAX(m) fmin(a->m, fmin(b->m, c->m)), M = fmax(a->m, fmax(b->m, c->m))
	{ double m = MINMAX(x); x0 = m < 0 ? 0 : (int)m; x1 = M > w ? w : (int)ceil(M); }
	{ double m = MINMAX(y); y0 = m < 0 ? 0 : (int)m; y1 = M > h ? h : (int)ceil(M); }
	for (y = y0; y < y1; y++)
		for (x = x0; x < x1; x++) {
			float px = (float)x + .5f, py = (float)y + .5f, e[3], q, z, uv[2][2] = { { 0 } }, lod[2];
			uint32_t col = 0;
			int in = 1;

			for (i = 0; i < 3 && in; i++) {
				const struct corner *s = v[(i + 1) % 3], *t = v[(i + 2) % 3];

				e[i] = edge(s, t, px, py);
				in = e[i] > 0.f || (e[i] == 0.f && top_left(s, t));
				e[i] /= area;
			}
			if (!in)
				continue;
			z = e[0] * v[0]->z + e[1] * v[1]->z + e[2] * v[2]->z + (float)off / 131072.f;
			q = e[0] * v[0]->q + e[1] * v[1]->q + e[2] * v[2]->q;
			for (k = 0; k < st.ntex; k++) {
				lod[k] = 0;
				if (st.tex[k][1] & 0x60000000)
					lod[k] = lod_at(v, k, area, px, py);
				for (i = 0; i < 2; i++)
					uv[k][i] = (e[0] * v[0]->q * v[0]->t[k][i] + e[1] * v[1]->q * v[1]->t[k][i] +
						    e[2] * v[2]->q * v[2]->t[k][i]) / q;
			}
			for (i = 0; i < 32; i += 8)
				col |= (uint32_t)(smooth ? (e[0] * v[0]->q * (float)(v[0]->c >> i & 255) +
						  e[1] * v[1]->q * (float)(v[1]->c >> i & 255) +
						  e[2] * v[2]->q * (float)(v[2]->c >> i & 255)) / q + .5f : (float)(c->c >> i & 255)) << i;
			pixel(x, y, z, col, uv, lod);
		}
}

/* the words up to an end mark */
static void list(const uint32_t *w, uint32_t n)
{
	uint32_t i = 0, k, size, cnt, kind;
	struct corner *c;

	if (n && w[0] >> 28 == 1) {
		uint32_t bits = w[i++];

		if ((bits & ~0xcu) != 0x10000043u || (bits & 0xc) == 8)
			STOP("state word %08x", bits);
		st.isp = w[i++];
		st.tsp = w[i++];
		st.ntex = (bits & 4 ? 1 : 0) + (bits & 8 ? 1 : 0);
		for (k = 0; k < (uint32_t)st.ntex; k++, i += 3) {
			memcpy(st.tex[k], w + i, 12);
			if ((st.tex[k][0] >> 24 & 15) > 7 || (st.tex[k][0] >> 20 & 15) > 7)
				STOP("texture size %08x", st.tex[k][0]);
		}
		if (w[i++])
			STOP("word after the state");
		k = st.isp >> 17 & 7;
		if (!(st.isp & 0x200000) || k < (uint32_t)st.ntex || k > 4 || !!k != !!st.ntex || (st.isp >> 16 & 1) != (st.ntex == 2))
			STOP("ISP word %08x with %d textures", st.isp, st.ntex);
	} else if (!st.isp) {
		STOP("a list without a state");
	}
	hdr = w[i++];
	kind = hdr >> 28;
	if ((kind != 4 && kind != 5 && kind != 7) || (hdr & 0x0ffc0000))
		STOP("header %08x", hdr);
	size = st.ntex == 2 ? 9 : st.ntex ? 7 : 5;
	if (i > n || (n - i) % size)
		STOP("%u words for corners of %u", n - i, size);
	cnt = (n - i) / size;
	if (cnt < 3 || (kind == 7 && cnt % 3))
		STOP("%u corners in kind %u", cnt, kind);
	c = malloc(cnt * sizeof(*c));
	for (k = 0; k < cnt; k++, i += size) {
		memcpy(&c[k], w + i, 20);
		memset(c[k].t, 0, sizeof(c[k].t));
		memcpy(c[k].t, w + i + 5, (size - 5) * 4);
	}
	if (kind == 7) {
		host_lists++;
		for (k = 0; k < cnt; k += 3) triangle(&c[k], &c[k + 1], &c[k + 2]);
	} else if (kind == 5) {
		host_fans++;
		for (k = 1; k + 1 < cnt; k++) triangle(&c[0], &c[k], &c[k + 1]);
	} else {
		host_strips++;
		for (k = 0; k + 2 < cnt; k++) triangle(&c[k + (k & 1)], &c[k + 1 - (k & 1)], &c[k + 2]);
	}
	free(c);
}

static int frame_locked(int fd, struct mbx_ta_frame *f)
{
	const uint32_t *w = (const uint32_t *)(uintptr_t)f->words;
	uint32_t i, n, *one = malloc(f->count * 4 + 4), k = 0;

	if ((f->flags & ~MBX_TA_ASYNC) || (f->dst_gpu & 127) || (f->stride & 63) || f->stride < f->width * 4 || !f->width ||
	    !f->height || !f->count || f->count > 131072)
		STOP("frame %ux%u stride %u at %08x, %u words", f->width, f->height, f->stride, f->dst_gpu, f->count);
	if (f->width > 512 || f->height > 512) {	/* as the driver: the tables of the tiles */
		free(one);
		errno = EINVAL;
		return -1;
	}
	fr = f;
	dst = at(f->dst_gpu, f->stride * f->height);
	zbuf = malloc(f->width * f->height * 4);
	for (i = 0; i < f->width * f->height; i++)
		zbuf[i] = NAN;		/* nobody may count on it before it is cleared */
	memset(&st, 0, sizeof(st));
	for (i = 0; i < f->count; i += n + 1) {
		n = w[i] & 0xffff;
		if (!w[i] || (w[i] & ~(MBX_TA_PACKET_END | 0xffffu)) || n > f->count - i - 1)
			STOP("packet word %08x at %u of %u", w[i], i, f->count);
		memcpy(one + k, w + i + 1, n * 4);
		k += n;
		if (w[i] & MBX_TA_PACKET_END) {
			list(one, k);
			k = 0;
		}
	}
	if (k && one[0] >> 28 != 1)
		STOP("%u words after the last list", k);
	free(one);
	free(zbuf);
	host_scenes++;
	host_words += f->count;
	f->stage = 0;
	if (!++seq) ++seq;
	if (f->flags & MBX_TA_ASYNC)
		f->seq = seq;
	return 0;
}

static int blit_locked(int fd, const uint32_t *w, uint32_t n)
{
	uint32_t x, y, sx = w[4] >> 14 & 0x3fff, sy = w[4] & 0x3fff, cw = w[9] >> 16, ch = w[9] & 0xffff;

	if (n != 16 || w[0] >> 16 != 0xa006 || w[2] >> 16 != 0x9406 || w[4] >> 28 != 3 || w[8])
		STOP("2D words");
	for (y = 0; y < ch; y++)
		for (x = 0; x < cw; x++)
			*(uint32_t *)at(w[1] + y * (w[0] & 0x7fff) + x * 4, 4) =
				*(uint32_t *)at(w[3] + (y + sy) * (w[2] & 0x7fff) + (x + sx) * 4, 4);
	return 0;
}

int p1i_wait(int fd, uint32_t s) { if ((int32_t)(s - seq) > 0) STOP("wait for %u, last %u", s, seq); return 0; }
int p1i_fb(int fd, struct p1i_fb *fb) { errno = ENODEV; return -1; }
int p1i_fb_flush(int fd, uint32_t y, uint32_t h, uint32_t flags) { return 0; }

int p1i_alloc(int fd, uint32_t size, int cached, struct p1i_buf *b)
{
	int r;

	pthread_mutex_lock(&lock);
	r = alloc_locked(fd, size, cached, b);
	pthread_mutex_unlock(&lock);
	return r;
}

void p1i_free(int fd, struct p1i_buf *b)
{
	pthread_mutex_lock(&lock);
	free_locked(fd, b);
	pthread_mutex_unlock(&lock);
}

int p1i_frame(int fd, struct mbx_ta_frame *f)
{
	int r;

	pthread_mutex_lock(&lock);
	r = frame_locked(fd, f);
	pthread_mutex_unlock(&lock);
	return r;
}

int p1i_2d(int fd, const uint32_t *w, uint32_t n)
{
	int r;

	pthread_mutex_lock(&lock);
	r = blit_locked(fd, w, n);
	pthread_mutex_unlock(&lock);
	return r;
}
