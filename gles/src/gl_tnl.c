/* SPDX-License-Identifier: MIT */
/*
 * p1i-gles: transform, lighting, clipping and culling for a CPU without floating point.
 *
 * The MBX Lite of the PNX4008 has no vertex processor, and the ARM926 no FPU: with the compiler's
 * float routines a vertex costs some thousand cycles. Here everything per vertex is done with
 * 32 x 32 = 64 bit integer multiplications. The numbers of a draw call get one scale each: the
 * positions one power of two that makes the largest just fit, the matrix another. The matrix has
 * the window transform in it, so that a division by w gives pixels. Floats are only put together
 * from their bits at the end, as the core wants them.
 *
 * Clip coordinates here: x, y in pixels times w, n = (z + w) / 2, w. In front of the near plane
 * n >= 0, before the far plane n <= w, and n / w is the depth from 0 to 1.
 *
 * gl_vgp.c decides which draws come here; the others take the float path of gl_draw.c.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "gl_context.h"

#define EXTRA	256		/* vertices made by clipping, until the list is drawn */
#define LIST	(3 * 512)	/* indices, until the list is drawn */
#define MAXPOLY	12

/* where a vertex is; the first five planes in the order of dist() */
#define OC_N	(1u << 0)	/* before the near plane */
#define OC_F	(1u << 1)	/* behind the far plane */
#define OC_X0	(1u << 2)
#define OC_X1	(1u << 3)
#define OC_Y0	(1u << 4)
#define OC_Y1	(1u << 5)
#define OC_GX0	(1u << 6)	/* also outside of the margin around the target */
#define OC_GX1	(1u << 7)
#define OC_GY0	(1u << 8)
#define OC_GY1	(1u << 9)
#define OC_PLANES 0x3fu

struct aux {
	int64_t x, y, n, w;
	int32_t sx, sy;		/* window position, 1/4096 pixels (inside the margin) */
	uint32_t oc;
};

struct cvert {
	int64_t x, y, n, w;
	uint32_t abgr;
	float u, v, u1, v1;
};

struct tnl {
	struct be_vertex *v;
	struct aux *a;
	int32_t (*pos)[3];
	uint16_t *sel;
	int cap, extra, nlist;
	uint16_t list[LIST];
	/* the last matrix */
	float mvp[16], vp[6];
	float row[4][4];
	/* few corners of a large array */
	uint32_t *seen;			/* by index: draw << 16 | place */
	uint16_t draw, idx[LIST];
	int have_row;
	/* the last reciprocal */
	uint32_t wn, r;
};

static uint32_t rtab[128];	/* 2^63 / w for the middle of w's 128 intervals */
static uint16_t stab[64];	/* 1 / sqrt((i + 1/2) / 64) in 1/2^13, i of 16 .. 63 */

static inline uint32_t fbits(float f)
{
	uint32_t u;

	memcpy(&u, &f, 4);
	return u;
}

static inline float ffrom(uint32_t u)
{
	float f;

	memcpy(&f, &u, 4);
	return f;
}

static inline int clz64(uint64_t v)
{
	uint32_t hi = (uint32_t)(v >> 32);

	return hi ? __builtin_clz(hi) : 32 + __builtin_clz((uint32_t)v);	/* v is not 0 */
}

/* 2^63 / w, w >= 2^31 */
static inline uint32_t recip(uint32_t w)
{
	uint32_t r;
	int32_t e;

	if (w == 0x80000000u)
		return 0xffffffffu;
	r = rtab[w >> 24 & 127];
	e = (int32_t)(0x80000000u - (uint32_t)((uint64_t)w * r >> 32));
	r += (uint32_t)(((int64_t)(int32_t)(r >> 1) * e) >> 30);
	e = (int32_t)(0x80000000u - (uint32_t)((uint64_t)w * r >> 32));
	r += (uint32_t)(((int64_t)(int32_t)(r >> 1) * e) >> 30);
	return r;
}

/* the float p * 2^e, 2^31 <= p */
static inline uint32_t mkfloat(uint32_t p, int e)
{
	e += 127 + 31;
	if (e <= 0)
		return 0;
	if (e > 127 + 40)	/* far outside of everything */
		e = 127 + 40;
	return ((uint32_t)(e - 1) << 23) + (p >> 8) + (p >> 7 & 1);
}

/* n / w as a float, r and lz of w; n not negative */
static inline uint32_t divide(uint64_t n, uint32_t r, int lz)	/* lz + k: times 2^k */
{
	uint32_t p;
	int ln, e;

	if (!n)
		return 0;
	ln = clz64(n);
	p = (uint32_t)((uint64_t)(uint32_t)(n << ln >> 32) * r >> 32);
	e = lz - ln - 31;
	if (!(p >> 31)) {
		p <<= 1;
		e--;
	}
	return mkfloat(p, e);
}

/* f * 2^s as an integer, which has to fit */
static inline int32_t fix32(uint32_t f, int s)
{
	int sh = 31 + 127 - (int)(f >> 23 & 255) - s;
	uint32_t m = f << 8 | 0x80000000u;

	if (sh > 31 || !(f >> 23 & 255))
		return 0;
	m >>= sh;
	return f >> 31 ? -(int32_t)m : (int32_t)m;
}

static inline int64_t fix64(uint32_t f, int s)
{
	int sh = 63 + 127 - (int)(f >> 23 & 255) - s;
	uint64_t m = (uint64_t)(f << 8 | 0x80000000u) << 32;

	if (sh > 63 || !(f >> 23 & 255))
		return 0;
	m >>= sh;
	return f >> 31 ? -(int64_t)m : (int64_t)m;
}

static void tables(void)
{
	static int done;
	int i;

	if (done)
		return;
	for (i = 0; i < 128; i++)
		rtab[i] = (uint32_t)((1ull << 63) / ((((uint64_t)i + 128) << 24) + (1u << 23)));
	for (i = 16; i < 64; i++)
		stab[i] = (uint16_t)(65536.f / sqrtf((float)i + .5f));
	done = 1;
}

/* ------------------------------------------------------------ the arrays */

static struct tnl *tnl_get(struct gl_context *c, int n)
{
	struct tnl *t = c->tnl;

	if (!t) {
		t = c->tnl = calloc(1, sizeof(*t));
		if (!t)
			return NULL;
		tables();
	}
	if (n > t->cap) {
		int cap = t->cap ? t->cap : 256;

		while (cap < n)
			cap *= 2;
		if (cap > 65536 - EXTRA)
			cap = 65536 - EXTRA;
		if (cap < n)
			return NULL;
		free(t->v); free(t->a); free(t->pos); free(t->sel);
		t->v = malloc((size_t)(cap + EXTRA) * sizeof(*t->v));
		t->a = malloc((size_t)(cap + EXTRA) * sizeof(*t->a));
		t->pos = malloc((size_t)cap * sizeof(*t->pos));
		t->sel = malloc((size_t)cap * sizeof(*t->sel));
		t->cap = cap;
		if (!t->v || !t->a || !t->pos || !t->sel) {
			t->cap = 0;
			return NULL;
		}
	}
	return t;
}

void gl_tnl_destroy(struct gl_context *c)
{
	struct tnl *t = c->tnl;

	if (!t)
		return;
	free(t->v); free(t->a); free(t->pos); free(t->sel); free(t->seen);
	free(t);
	c->tnl = NULL;
}

#define ELEM(at, i) ((at)->ptr + (size_t)(sel ? sel[i] : lo + (i)) * (size_t)(at)->stride)

/* The positions as integers; returns their scale (value * 2^scale), or -1000 */
static int fetch_pos(struct tnl *t, const struct be_tl_attr *at, const uint16_t *sel, int lo, int n)
{
	int32_t (*o)[3] = t->pos;
	const uint8_t *p = ELEM(at, 0);
	int i, stride = at->stride;
#define NEXT(i) (p = sel ? ELEM(at, (i) + 1 < n ? (i) + 1 : i) : p + stride)

	switch (at->type) {
	case 2: case 3: {
		int three = at->type == 3, s;
		uint32_t max = 0;

		for (i = 0; i < n; i++) {
			const uint32_t *f = (const uint32_t *)p;
			uint32_t a = f[0] << 1, b = f[1] << 1;

			o[i][0] = (int32_t)f[0];
			o[i][1] = (int32_t)f[1];
			if (a > max) max = a;
			if (b > max) max = b;
			if (three) {
				a = f[2] << 1;
				o[i][2] = (int32_t)f[2];
				if (a > max) max = a;
			} else {
				o[i][2] = 0;
			}
			NEXT(i);
		}
		if (max >> 24 >= 127 + 60)	/* infinite, not a number, or as good as that */
			return -1000;
		s = 28 - ((int)(max >> 24) - 127);
		if (s > 60)
			s = 60;
		for (i = 0; i < n; i++) {
			o[i][0] = fix32((uint32_t)o[i][0], s);
			o[i][1] = fix32((uint32_t)o[i][1], s);
			if (three)
				o[i][2] = fix32((uint32_t)o[i][2], s);
		}
		return s;
	}
	case 10: case 11:
		for (i = 0; i < n; i++) {
			const int32_t *f = (const int32_t *)p;

			o[i][0] = f[0] >> 2;
			o[i][1] = f[1] >> 2;
			o[i][2] = at->type == 11 ? f[2] >> 2 : 0;
			NEXT(i);
		}
		return 14;
	case 7: case 8:
		if (at->bytes > 6)
			return -1000;
		for (i = 0; i < n; i++) {
			const int16_t *f = (const int16_t *)p;

			o[i][0] = f[0] * (1 << 13);
			o[i][1] = f[1] * (1 << 13);
			o[i][2] = at->type == 8 ? f[2] * (1 << 13) : 0;
			NEXT(i);
		}
		return 13;
	default:
		return -1000;
	}
}

static inline uint32_t unit_u8(uint32_t f)	/* float 0..1 to 0..255 */
{
	int e = (int)(f >> 23 & 255);

	if (f >> 31 || e < 127 - 9)
		return 0;
	if (e >= 127)
		return 255;
	return (uint32_t)(((uint64_t)((f & 0x7fffff) | 0x800000) * 255u + (1ull << (149 - e))) >> (150 - e));
}

static inline uint32_t col_at(const struct be_tl_attr *at, const uint8_t *p)
{
	const uint32_t *w = (const uint32_t *)p;
	uint32_t r = 0;
	int i;

	switch (at->type) {
	case 5:
		return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
	case 4:
		for (i = 0; i < 4; i++)
			r |= unit_u8(w[i]) << (8 * i);
		return r;
	default:
		for (i = 0; i < 4; i++) {
			int32_t v = (int32_t)w[i];

			v = v < 0 ? 0 : v > 65536 ? 65536 : v;
			r |= (uint32_t)((v * 255 + 32768) >> 16) << (8 * i);
		}
		return r;
	}
}

static void fetch_col(struct tnl *t, const struct be_tl *tl, const uint16_t *sel, int lo, int n)
{
	const struct be_tl_attr *at = &tl->col;
	struct be_vertex *v = t->v;
	int i;

	if (!at->ptr) {
		uint32_t k = pack_abgr(tl->color[0], tl->color[1], tl->color[2], tl->color[3]);

		for (i = 0; i < n; i++)
			v[i].abgr = k;
	} else if (at->type == 5 && !(((uintptr_t)at->ptr | (uintptr_t)at->stride) & 3)) {
		for (i = 0; i < n; i++)
			v[i].abgr = *(const uint32_t *)ELEM(at, i);
	} else {
		for (i = 0; i < n; i++)
			v[i].abgr = col_at(at, ELEM(at, i));
	}
}

static inline float tex_num(const struct be_tl_attr *at, const uint8_t *p, int k)
{
	if (at->type <= 4)
		return ffrom(((const uint32_t *)p)[k]);
	if (at->type >= 9)
		return X_TO_F(((const int32_t *)p)[k]);
	return (float)((const int16_t *)p)[k];
}

static int tex_comps(const struct be_tl_attr *at)
{
	return at->type <= 4 ? at->type : at->type >= 9 ? at->type - 8 : at->bytes / 2;
}

static int fetch_tex(struct tnl *t, const struct be_tl_attr *at, const float *row, int plain,
		     const uint16_t *sel, int lo, int n, int unit)
{
	float *out = unit ? &t->v[0].u1 : &t->v[0].u;
	int step = sizeof(t->v[0]) / 4, i, nc = tex_comps(at);

	if (nc < 2 || nc > 3)
		return -1;
	if (at->stride == 0 || !(plain && at->type <= 3)) {
		int diag = !plain && row[1] == 0.f && row[2] == 0.f && row[4] == 0.f && row[6] == 0.f;
		int shift = !plain && (row[3] != 0.f || row[7] != 0.f);
		float u = 0.f, v = 0.f;

		for (i = 0; i < n; i++, out += step) {
			if (at->stride || !i) {
				const uint8_t *p = ELEM(at, i);
				float a = tex_num(at, p, 0), b = tex_num(at, p, 1);

				if (plain) {
					u = a; v = b;
				} else if (diag) {
					u = a * row[0]; v = b * row[5];
					if (shift) {
						u += row[3]; v += row[7];
					}
				} else {
					float r = nc == 3 ? tex_num(at, p, 2) : 0.f;

					u = row[0] * a + row[1] * b + row[2] * r + row[3];
					v = row[4] * a + row[5] * b + row[6] * r + row[7];
				}
			}
			out[0] = u; out[1] = v;
		}
		return 0;
	}
	for (i = 0; i < n; i++, out += step) {
		const uint32_t *p = (const uint32_t *)ELEM(at, i);

		((uint32_t *)out)[0] = p[0];
		((uint32_t *)out)[1] = p[1];
	}
	return 0;
}

/* ------------------------------------------------------------- lighting */

#define ONE 65536

static inline int32_t q16(float f, float lim) { return (int32_t)(clampf(f, -lim, lim) * 65536.f); }

/* 1 / sqrt(l), l in 1/2^32, the result in 1/2^16 */
static inline uint32_t rsqrt(uint64_t l)
{
	int s = clz64(l) & ~1, k;
	uint32_t m = (uint32_t)(l << s >> 32);		/* M = m / 2^32 from 1/4 to 1; l / 2^32 = M * 2^(32 - s) */
	uint64_t r = (uint64_t)stab[m >> 26] << 16;	/* 1 / sqrt(M), in 1/2^29 */

	for (k = 0; k < 2; k++) {
		uint32_t rr = (uint32_t)(r * r >> 32);			/* in 1/2^26 */
		uint32_t e = (uint32_t)((uint64_t)rr * m >> 32);	/* M r^2, about 2^26 */

		r = r * (3u * (1u << 26) - e) >> 27;
	}
	s = 29 - s / 2;
	return (uint32_t)(s >= 0 ? r >> s : r << -s);
}

static int light(struct tnl *t, const struct be_tl *tl, const uint16_t *sel, int lo, int n)
{
	const struct be_tl_attr *at = &tl->nrm;
	int32_t m[12], dir[GLES_MAX_LIGHTS][3], dif[GLES_MAX_LIGHTS][3], base[4], emi[3];
	uint32_t last[3] = { 0, 0, 0 };
	int32_t lit[GLES_MAX_LIGHTS];
	int i, j, k, cm = (tl->flags & BE_TL_COLOR_MATERIAL) != 0, fresh = 1;
	float big = 0.f, mul = 1.f;

	if (tl->flags & BE_TL_SPECULAR)
		return -1;
	for (i = 0; i < 12; i++)
		if ((i & 3) != 3 && fabsf(tl->nmat[i]) > big)
			big = fabsf(tl->nmat[i]);
	if (tl->flags & BE_TL_NORMALIZE) {
		if (!(big > 0.f))
			return -1;
		mul = 1.f / big;	/* the length does not matter */
	} else if (at->type == 8) {
		mul = 32768.f;		/* the shorts are read as 1/2^15 */
	} else if (big > 100.f) {
		return -1;
	}
	for (i = 0; i < 12; i++)
		m[i] = q16(tl->nmat[i] * mul, 1000.f);
	if (at->type == 8)		/* the bias is for the short itself */
		m[3] = q16(tl->nmat[3] * mul / 32768.f, 1000.f), m[7] = q16(tl->nmat[7] * mul / 32768.f, 1000.f),
		m[11] = q16(tl->nmat[11] * mul / 32768.f, 1000.f);
	for (j = 0; j < tl->nlights; j++)
		for (k = 0; k < 3; k++) {
			dir[j][k] = q16(tl->light[j].dir[k], 2.f);
			dif[j][k] = q16(tl->light[j].diffuse[k], 100.f);
		}
	for (k = 0; k < 4; k++)
		base[k] = q16(tl->base[k], 100.f);
	for (k = 0; k < 3; k++)
		emi[k] = q16(tl->emission[k], 100.f);

	for (i = 0; i < n; i++) {
		const uint32_t *p = (const uint32_t *)ELEM(at, i);
		uint32_t three[3], w2, in = t->v[i].abgr, out;
		int32_t sum[3];

		if (at->type == 8) {		/* three shorts need not begin at a whole word */
			const int16_t *s = (const int16_t *)p;

			three[0] = (uint32_t)(uint16_t)s[0] | (uint32_t)(uint16_t)s[1] << 16;
			three[1] = (uint32_t)(uint16_t)s[2];
			three[2] = 0;
			p = three;
		}
		w2 = p[2];
		if (fresh || p[0] != last[0] || p[1] != last[1] || w2 != last[2]) {
			int32_t a[3], e[3];

			if (at->type == 8) {
				const int16_t *s = (const int16_t *)p;

				a[0] = s[0] * 2; a[1] = s[1] * 2; a[2] = s[2] * 2;
			} else if (at->type == 11) {
				a[0] = (int32_t)p[0]; a[1] = (int32_t)p[1]; a[2] = (int32_t)p[2];
			} else {
				for (k = 0; k < 3; k++)
					a[k] = (p[k] >> 23 & 255) > 127 + 12 ? 0 : fix32(p[k], 16);
			}
			for (k = 0; k < 3; k++)
				e[k] = (int32_t)(((int64_t)m[k * 4] * a[0] + (int64_t)m[k * 4 + 1] * a[1] +
						  (int64_t)m[k * 4 + 2] * a[2]) >> 16) + m[k * 4 + 3];
			if (tl->flags & BE_TL_NORMALIZE) {
				uint64_t l = (uint64_t)((int64_t)e[0] * e[0]) + (uint64_t)((int64_t)e[1] * e[1]) +
					     (uint64_t)((int64_t)e[2] * e[2]);

				if (l) {
					uint32_t r = rsqrt(l);

					for (k = 0; k < 3; k++)
						e[k] = (int32_t)((int64_t)e[k] * r >> 16);
				}
			}
			for (j = 0; j < tl->nlights; j++) {
				int64_t d = ((int64_t)e[0] * dir[j][0] + (int64_t)e[1] * dir[j][1] +
					     (int64_t)e[2] * dir[j][2]) >> 16;

				lit[j] = d < 0 ? 0 : d > 100 * ONE ? 100 * ONE : (int32_t)d;
			}
			last[0] = p[0]; last[1] = p[1]; last[2] = w2;
			fresh = 0;
		}
		for (k = 0; k < 3; k++) {
			int64_t s = base[k];

			for (j = 0; j < tl->nlights; j++)
				s += (int64_t)lit[j] * dif[j][k] >> 16;
			if (s > 200 * ONE)
				s = 200 * ONE;
			sum[k] = (int32_t)s;
			if (cm)
				sum[k] = (int32_t)((int64_t)sum[k] * (int32_t)((in >> (8 * k) & 255) * 257) >> 16) + emi[k];
		}
		out = 0;
		for (k = 0; k < 3; k++) {
			int32_t v = sum[k] < 0 ? 0 : sum[k] > ONE ? ONE : sum[k];

			out |= (uint32_t)((v * 255 + 32768) >> 16) << (8 * k);
		}
		if (cm) {
			out |= in & 0xff000000u;
		} else {
			int32_t v = base[3] < 0 ? 0 : base[3] > ONE ? ONE : base[3];

			out |= (uint32_t)((v * 255 + 32768) >> 16) << 24;
		}
		t->v[i].abgr = out;
	}
	return 0;
}

/* ------------------------------------------------------------ transform */

struct env {
	struct gl_context *c;
	struct tnl *t;
	const struct be_tl *tl;
	int scale;			/* of n and w: value * 2^scale */
	int finer;			/* x and y have 2^finer less */
	uint32_t x0, x1, y0, y1;	/* the rectangle as floats */
	uint32_t gx0, gx1, gy0, gy1;	/* with the margin */
	uint32_t clip;			/* these bits need clipping */
	int depth_range;
	int tex, tex1, ntri;
};

/* distance to a plane, the same scale for all of them */
static inline int64_t dist(const struct env *e, int plane, int64_t x, int64_t y, int64_t n, int64_t w)
{
	const int *r = e->tl->rect;

	x >>= 12; y >>= 12; n >>= 12; w >>= 12;
	if (plane > 1)
		w >>= e->finer;
	switch (plane) {
	case 0: return n;
	case 1: return w - n;
	case 2: return x - r[0] * w;
	case 3: return r[2] * w - x;
	case 4: return y - r[1] * w;
	default: return r[3] * w - y;
	}
}

/* clip coordinates to the window; w > 0, n >= 0 */
static inline void project(struct env *e, int64_t x, int64_t y, int64_t n, int64_t w, struct be_vertex *o,
			   struct aux *a)
{
	struct tnl *t = e->t;
	int lz = clz64((uint64_t)w), lf = lz + e->finer;
	uint32_t wn = (uint32_t)((uint64_t)w << lz >> 32), r, xb, yb, zb, oc = 0;

	if (wn != t->wn) {
		t->wn = wn;
		t->r = recip(wn);
	}
	r = t->r;
	xb = x < 0 ? divide(0 - (uint64_t)x, r, lf) | 0x80000000u : divide((uint64_t)x, r, lf);
	yb = y < 0 ? divide(0 - (uint64_t)y, r, lf) | 0x80000000u : divide((uint64_t)y, r, lf);
	zb = divide((uint64_t)n, r, lz);
	if (zb > 0x3f800000u) {
		if (zb > 0x3f800008u)	/* not only rounding */
			oc |= OC_F;
		zb = 0x3f800000u;
	}
	if (e->depth_range) {
		float z = e->c->depth_near + (e->c->depth_far - e->c->depth_near) * ffrom(zb);

		zb = fbits(z < 0.f ? 0.f : z > 1.f ? 1.f : z);
	}
	o->x = ffrom(xb);
	o->y = ffrom(yb);
	o->z = ffrom(zb);
	o->q = ffrom(mkfloat(r, e->scale - 95 + lz));
	if (!a)
		return;
	if ((int32_t)xb < (int32_t)e->x0) {
		oc |= OC_X0;
		if (xb > e->gx0) oc |= OC_GX0;		/* negative: unsigned, larger is further out */
	} else if ((int32_t)xb > (int32_t)e->x1) {
		oc |= OC_X1;
		if (xb > e->gx1) oc |= OC_GX1;
	}
	if ((int32_t)yb < (int32_t)e->y0) {
		oc |= OC_Y0;
		if (yb > e->gy0) oc |= OC_GY0;
	} else if ((int32_t)yb > (int32_t)e->y1) {
		oc |= OC_Y1;
		if (yb > e->gy1) oc |= OC_GY1;
	}
	a->oc = oc;
	/* for the facing: only wanted where it is not clipped, there it fits */
	a->sx = (xb >> 23 & 255) > 127 + 17 ? 0 : fix32(xb, 12);
	a->sy = (yb >> 23 & 255) > 127 + 17 ? 0 : fix32(yb, 12);
}

static int transform(struct env *e, int ps, int n, uint32_t *all_and, uint32_t *all_or)
{
	struct tnl *t = e->t;
	const struct be_tl *tl = e->tl;
	int32_t m[4][3];
	int64_t off[4];
	int i, j, fm[2], affine;
	uint32_t oc_and = ~0u, oc_or = 0;

	if (!t->have_row || memcmp(t->mvp, tl->mvp, sizeof(t->mvp)) || memcmp(t->vp, tl->vp, sizeof(t->vp))) {
		const float *q = tl->mvp;

		memcpy(t->mvp, tl->mvp, sizeof(t->mvp));
		memcpy(t->vp, tl->vp, sizeof(t->vp));
		for (i = 0; i < 4; i++) {
			float w = q[i * 4 + 3];

			t->row[0][i] = tl->vp[1] * q[i * 4] + tl->vp[0] * w;
			t->row[1][i] = tl->vp[3] * q[i * 4 + 1] + tl->vp[2] * w;
			t->row[2][i] = (q[i * 4 + 2] + w) * .5f;
			t->row[3][i] = w;
		}
		t->have_row = 1;
	}
	/* one scale for x and y, one for n and w, which are much smaller */
	for (i = 0; i < 2; i++) {
		int ec = -126, et = -126;

		for (j = 0; j < 8; j++) {
			int x = (int)(fbits(t->row[i * 2 + (j >> 2)][j & 3]) >> 23 & 255) - 127;

			if ((j & 3) == 3)
				et = x > et ? x : et;
			else
				ec = x > ec ? x : ec;
		}
		if (ec > 60 || et > 60)
			return -1;
		/* coefficient and position below 2^29, the constant below 2^60: the sum below 2^62 */
		fm[i] = 28 - ec < 59 - ps - et ? 28 - ec : 59 - ps - et;
		if (fm[i] > 90)
			fm[i] = 90;
	}
	if (fm[1] < fm[0])
		fm[0] = fm[1];
	if (fm[1] > fm[0] + 20)
		fm[1] = fm[0] + 20;
	e->scale = fm[1] + ps;
	e->finer = fm[1] - fm[0];
	for (i = 0; i < 4; i++) {
		for (j = 0; j < 3; j++)
			m[i][j] = fix32(fbits(t->row[i][j]), fm[i >> 1]);
		off[i] = fix64(fbits(t->row[i][3]), fm[i >> 1] + ps);
	}
	affine = !m[3][0] && !m[3][1] && !m[3][2];
	t->wn = 0;

	for (i = 0; i < n; i++) {
		const int32_t *p = t->pos[i];
		struct aux *a = &t->a[i];

		a->x = (int64_t)m[0][0] * p[0] + (int64_t)m[0][1] * p[1] + (int64_t)m[0][2] * p[2] + off[0];
		a->y = (int64_t)m[1][0] * p[0] + (int64_t)m[1][1] * p[1] + (int64_t)m[1][2] * p[2] + off[1];
		a->n = (int64_t)m[2][0] * p[0] + (int64_t)m[2][1] * p[1] + (int64_t)m[2][2] * p[2] + off[2];
		a->w = affine ? off[3] :
		       (int64_t)m[3][0] * p[0] + (int64_t)m[3][1] * p[1] + (int64_t)m[3][2] * p[2] + off[3];
		if (affine && a->n < 0 && a->n > -(a->w >> 20))
			a->n = 0;	/* z = near in a flat picture: rounding */
		if (a->n >= 0 && a->w > 0) {
			project(e, a->x, a->y, a->n, a->w, &t->v[i], a);
		} else {
			uint32_t oc = OC_N;
			int k;

			for (k = 1; k < 6; k++)
				if (dist(e, k, a->x, a->y, a->n, a->w) < 0)
					oc |= 1u << k;
			a->oc = oc;
			a->sx = a->sy = 0;
		}
		oc_and &= a->oc;
		oc_or |= a->oc;
	}
	*all_and = oc_and;
	*all_or = oc_or;
	return 0;
}

/* ------------------------------------------------------------ triangles */

static void run(struct env *e, GLenum mode, const uint16_t *idx, int n)
{
	struct gl_context *c = e->c;
	const struct be_vertex *v = e->t->v;
	int i;

	if (n < 3)
		return;
	if (c->be->ops->draw_run) {
		c->be->ops->draw_run(c->be, mode, v, idx, n);
		return;
	}
#define V(k) (v[idx ? idx[k] : (k)])
	for (i = 0; i + 2 < n; i += mode == GL_TRIANGLES ? 3 : 1) {
		struct be_vertex o[3];
		int odd = mode == GL_TRIANGLE_STRIP && (i & 1);

		o[0] = mode == GL_TRIANGLE_FAN ? V(0) : V(i + odd);
		o[1] = V(i + 1 - odd);
		o[2] = V(i + 2);
		c->be->ops->draw(c->be, BE_TRIANGLES, o, 3, 0.f);
	}
#undef V
}

static void flush_list(struct env *e)
{
	run(e, GL_TRIANGLES, e->t->list, e->t->nlist);
	e->t->nlist = 0;
	e->t->extra = 0;
}

/*
 * 1: this side is not wanted. area in 1/4096^2 pixels, with y downwards; the flags' names are for a
 * y that goes up, so clockwise is negative here
 */
static inline int culled(const struct env *e, int64_t area)
{
	uint32_t f = e->tl->flags;

	/* what is hardly there may have the wrong sign after rounding: leave it to the core */
	return ((f & BE_TL_CULL_CW) && area < -65536) || ((f & BE_TL_CULL_CCW) && area > 65536);
}

static inline int64_t area_of(const struct aux *a, const struct aux *b, const struct aux *c)
{
	return (int64_t)(b->sx - a->sx) * (c->sy - a->sy) - (int64_t)(c->sx - a->sx) * (b->sy - a->sy);
}

static inline int64_t part64(int64_t d, uint32_t f)	/* d * f / 2^32 */
{
	uint64_t m = d < 0 ? 0 - (uint64_t)d : (uint64_t)d;

	m = (m >> 32) * f + ((uint64_t)(uint32_t)m * f >> 32);
	return d < 0 ? -(int64_t)m : (int64_t)m;
}

static uint32_t mix_abgr(uint32_t a, uint32_t b, uint32_t f)
{
	uint32_t r = 0, i, k = f >> 16;

	for (i = 0; i < 32; i += 8) {
		int32_t x = (int32_t)(a >> i & 255), y = (int32_t)(b >> i & 255);

		r |= (uint32_t)(x + (((y - x) * (int32_t)k + 32768) >> 16)) << i;
	}
	return r;
}

static void cross(const struct env *e, struct cvert *o, const struct cvert *a, const struct cvert *b,
		  int64_t da, int64_t db)
{
	/* da and db have different signs; the point at da / (da - db) */
	uint64_t num = da < 0 ? 0 - (uint64_t)da : (uint64_t)da, den = num + (db < 0 ? 0 - (uint64_t)db : (uint64_t)db);
	int s = clz64(den);
	uint32_t d = (uint32_t)(den << s >> 32), f = (uint32_t)(num << s >> 32);
	uint64_t q = (uint64_t)f * recip(d) >> 31;

	f = q > 0xffffffffu ? 0xffffffffu : (uint32_t)q;
	o->x = a->x + part64(b->x - a->x, f);
	o->y = a->y + part64(b->y - a->y, f);
	o->n = a->n + part64(b->n - a->n, f);
	o->w = a->w + part64(b->w - a->w, f);
	o->abgr = a->abgr == b->abgr ? a->abgr : mix_abgr(a->abgr, b->abgr, f);
	if (e->tex) {
		float t = ffrom(f ? mkfloat(f << __builtin_clz(f), -32 - __builtin_clz(f)) : 0);

		o->u = a->u + (b->u - a->u) * t;
		o->v = a->v + (b->v - a->v) * t;
		if (e->tex1) {
			o->u1 = a->u1 + (b->u1 - a->u1) * t;
			o->v1 = a->v1 + (b->v1 - a->v1) * t;
		}
	}
}

static void clip(struct env *e, const int k[3], uint32_t mask)
{
	struct cvert poly[2][MAXPOLY], *p = poly[0], *q = poly[1];
	struct tnl *t = e->t;
	struct aux ax[MAXPOLY];
	int n = 3, i, pl, first;
	int64_t area = 0;

	for (i = 0; i < 3; i++) {
		const struct be_vertex *v = &t->v[k[i]];
		const struct aux *a = &t->a[k[i]];

		p[i].x = a->x; p[i].y = a->y; p[i].n = a->n; p[i].w = a->w;
		p[i].abgr = v->abgr;
		p[i].u = v->u; p[i].v = v->v; p[i].u1 = v->u1; p[i].v1 = v->v1;
	}
	if (mask & (OC_GX0 | OC_GX1 | OC_GY0 | OC_GY1 | OC_N))
		mask |= OC_PLANES;
	for (pl = 0; pl < 6; pl++) {
		int m = 0;
		const struct cvert *a;
		struct cvert *o;
		int64_t da, db;

		if (!(mask & (1u << pl)))
			continue;
		a = &p[n - 1];
		da = dist(e, pl, a->x, a->y, a->n, a->w);
		for (i = 0; i < n; i++, da = db) {
			const struct cvert *b = &p[i];

			if (i)
				a = &p[i - 1];
			db = dist(e, pl, b->x, b->y, b->n, b->w);
			if ((da < 0) != (db < 0) && m < MAXPOLY)
				cross(e, &q[m++], a, b, da, db);
			if (db >= 0 && m < MAXPOLY)
				q[m++] = *b;
		}
		o = p; p = q; q = o;
		n = m;
		if (n < 3)
			return;
	}
	if (t->extra + n > EXTRA || t->nlist + 3 * n > LIST)
		flush_list(e);
	first = t->cap + t->extra;
	for (i = 0; i < n; i++) {
		struct be_vertex *o = &t->v[first + i];

		if (p[i].w <= 0)
			return;
		if (p[i].n < 0)
			p[i].n = 0;
		project(e, p[i].x, p[i].y, p[i].n, p[i].w, o, &ax[i]);
		o->abgr = p[i].abgr;
		o->u = p[i].u; o->v = p[i].v; o->u1 = p[i].u1; o->v1 = p[i].v1;
	}
	for (i = 1; i + 1 < n; i++)
		area += area_of(&ax[0], &ax[i], &ax[i + 1]);
	if (culled(e, area))
		return;
	for (i = 1; i + 1 < n; i++) {
		t->list[t->nlist++] = (uint16_t)first;
		t->list[t->nlist++] = (uint16_t)(first + i);
		t->list[t->nlist++] = (uint16_t)(first + i + 1);
	}
	t->extra += n;
}

static inline void triangle(struct env *e, int i0, int i1, int i2)
{
	struct tnl *t = e->t;
	const struct aux *a = &t->a[i0], *b = &t->a[i1], *c = &t->a[i2];
	uint32_t any = a->oc | b->oc | c->oc;

	if (any) {
		if (a->oc & b->oc & c->oc & OC_PLANES)
			return;
		if (any & e->clip) {
			const int k[3] = { i0, i1, i2 };

			clip(e, k, any);
			return;
		}
	}
	if (culled(e, area_of(a, b, c)))
		return;
	if (t->nlist + 3 > LIST)
		flush_list(e);
	t->list[t->nlist++] = (uint16_t)i0;
	t->list[t->nlist++] = (uint16_t)i1;
	t->list[t->nlist++] = (uint16_t)i2;
}

int gl_tnl_draw(struct gl_context *c, const struct be_tl *tl)
{
	struct env e = { .c = c, .tl = tl };
	const uint8_t *i8 = tl->idx8;
	const uint16_t *i16 = tl->idx16, *sel = NULL;
	int lo = tl->first, hi = tl->first + tl->count - 1, i, n, ps, count = tl->count;
	uint32_t all_and, all_or;
	float g;
	struct tnl *t;

	if (count < 3)
		return 0;
	if (i8 || i16) {
		lo = 65535;
		hi = 0;
		for (i = 0; i < count; i++) {
			int k = i8 ? i8[i] : i16[i];

			if (k < lo) lo = k;
			if (k > hi) hi = k;
		}
	}
	n = hi - lo + 1;
	t = tnl_get(c, (i8 || i16) && n > count ? count : n);
	if (!t)
		return -1;
	if ((i8 || i16) && n > count / 2 + 8 && count <= LIST) {
		/* few of many: only the corners that are wanted, each one once */
		if (!t->seen)
			t->seen = calloc(65536, sizeof(*t->seen));
		if (!t->seen)
			return -1;
		if (!++t->draw) {
			memset(t->seen, 0, 65536 * sizeof(*t->seen));
			t->draw = 1;
		}
		for (i = n = 0; i < count; i++) {
			int k = i8 ? i8[i] : i16[i];
			uint32_t s = t->seen[k];

			if (s >> 16 != t->draw) {
				t->sel[n] = (uint16_t)k;
				t->seen[k] = s = (uint32_t)t->draw << 16 | (uint32_t)n++;
			}
			t->idx[i] = (uint16_t)s;
		}
		sel = t->sel;
		i8 = NULL;
		i16 = t->idx;
		lo = 0;
	} else if (n > t->cap) {	/* many of still more */
		t = tnl_get(c, n);
		if (!t)
			return -1;
	}
	e.t = t;
	t->nlist = t->extra = 0;
	e.tex = (tl->flags & BE_TL_TEX) != 0;
	e.tex1 = (tl->flags & BE_TL_TEX1) != 0;
	e.x0 = fbits((float)tl->rect[0]); e.y0 = fbits((float)tl->rect[1]);
	e.x1 = fbits((float)tl->rect[2]); e.y1 = fbits((float)tl->rect[3]);
	g = tl->rect_full ? (float)c->guard_px : 0.f;
	e.gx0 = fbits(-g); e.gy0 = fbits(-g);
	e.gx1 = fbits((float)tl->rect[2] + g); e.gy1 = fbits((float)tl->rect[3] + g);
	e.clip = OC_N | OC_F | (g > 0.f ? OC_GX0 | OC_GX1 | OC_GY0 | OC_GY1 : OC_X0 | OC_X1 | OC_Y0 | OC_Y1);
	e.depth_range = c->depth_near != 0.f || c->depth_far != 1.f;

	ps = fetch_pos(t, &tl->pos, sel, lo, n);
	if (ps == -1000 || transform(&e, ps, n, &all_and, &all_or))
		return -1;
	if (all_and & OC_PLANES)
		return 0;
	fetch_col(t, tl, sel, lo, n);
	if ((tl->flags & BE_TL_LIT) && light(t, tl, sel, lo, n))
		return -1;
	if (e.tex && fetch_tex(t, &tl->tex, tl->tex_rows, tl->flags & BE_TL_TEX_PLAIN, sel, lo, n, 0))
		return -1;
	if (e.tex1 && fetch_tex(t, &tl->tex1, tl->tex1_rows, tl->flags & BE_TL_TEX1_PLAIN, sel, lo, n, 1))
		return -1;

#define K(i) (i8 ? i8[i] - lo : i16 ? i16[i] - lo : (i))
	if (tl->mode != GL_TRIANGLES && !(all_or & e.clip) && count <= LIST) {
		/* a strip or fan that is wanted as a whole goes to the core as one */
		int want = !(tl->flags & (BE_TL_CULL_CW | BE_TL_CULL_CCW));

		if (!want) {
			for (i = 0, want = 1; i + 2 < count && want; i++) {
				int odd = tl->mode == GL_TRIANGLE_STRIP && (i & 1);
				int a = tl->mode == GL_TRIANGLE_FAN ? K(0) : K(i + odd);

				want = !culled(&e, area_of(&t->a[a], &t->a[K(i + 1 - odd)], &t->a[K(i + 2)]));
			}
		}
		if (want) {
			if (i8 || i16)
				for (i = 0; i < count; i++)
					t->list[i] = (uint16_t)K(i);
			run(&e, tl->mode, i8 || i16 ? t->list : NULL, count);
			return 0;
		}
	}
	switch (tl->mode) {
	case GL_TRIANGLES:
		for (i = 0; i + 2 < count; i += 3)
			triangle(&e, K(i), K(i + 1), K(i + 2));
		break;
	case GL_TRIANGLE_STRIP:
		for (i = 0; i + 2 < count; i++)
			triangle(&e, K(i + (i & 1)), K(i + 1 - (i & 1)), K(i + 2));
		break;
	default:
		for (i = 1; i + 1 < count; i++)
			triangle(&e, K(0), K(i), K(i + 1));
		break;
	}
#undef K
	flush_list(&e);
	return 0;
}
