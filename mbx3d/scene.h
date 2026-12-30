/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Textures and depth for mbx3d: a picture, a tilted picture, two triangles that pass through each
 * other, and a cube with a picture on its sides. The CPU turns the corners and divides by w, the
 * core has no vertex processor.
 */
#define TEX_LOG	7
#define TEX_N	(1 << TEX_LOG)		/* 128 x 128 texels, ARGB */

struct vertex { float x, y, z, iw; u32 colour; float u, v; };
struct scene { int n; struct vertex v[36]; int textured, smooth_tex; };

static struct shot { struct scene s; u32 pic[W * H]; } shots[4];
static int nshots;
static u32 texels[TEX_N * TEX_N];

/* the core's order of texels: the bits of y and x in turns, y first */
static u32 texel_index(u32 x, u32 y)
{
	u32 i, n = 0;

	for (i = 0; i < TEX_LOG; i++)
		n |= (y >> i & 1) << (2 * i) | (x >> i & 1) << (2 * i + 1);
	return n;
}

/* every texel has a colour of its own; or a piece of the shell's screen, 240 x 240 made smaller */
static void make_texture(int from_screen)
{
	u32 x, y, n;

	for (y = 0; y < TEX_N; y++)
		for (x = 0; x < TEX_N; x++) {
			u32 c = 0xff000000 | x << 17 | y << 9 | ((x / 16 + y / 16) & 1 ? 0xc0 : 0x20);

			if (from_screen) {
				u32 x0 = x * W / TEX_N, y0 = y * W / TEX_N, p[4];

				p[0] = before[y0 * STRIDE / 4 + x0];
				p[1] = before[y0 * STRIDE / 4 + x0 + 1];
				p[2] = before[(y0 + 1) * STRIDE / 4 + x0];
				p[3] = before[(y0 + 1) * STRIDE / 4 + x0 + 1];
				for (c = 0xff000000, n = 0; n < 24; n += 8)
					c |= ((p[0] >> n & 255) + (p[1] >> n & 255) + (p[2] >> n & 255) +
					      (p[3] >> n & 255)) / 4 << n;
				if (x < 3 || y < 3 || x >= TEX_N - 3 || y >= TEX_N - 3)
					c = 0xffff8000;
			}
			texels[y * TEX_N + x] = c;
			at(A_TEX)[texel_index(x, y)] = c;
		}
	(void)at(A_TEX)[0];
}

/* the words of a scene: all its triangles in one list */
static void put_scene(const struct scene *s)
{
	int i;

	put(0x10000043 | (s->textured ? 4 : 0));
	put(0x22600600 | (s->textured ? 0x20000 : 0));	/* nearer or equal; depth is written */
	put(0xe0000000);
	if (s->textured) {
		put(2u << 30 | 2 << 28 | (TEX_LOG - 3) << 24 | (TEX_LOG - 3) << 20 | 0x18000);
		put((s->smooth_tex ? 0x80000000 : 0) | 9 << 25 | area[A_TEX].va >> 7);
		put(0x86086610);			/* texel x colour */
	}
	put(0);
	put(0x70000000);
	for (i = 0; i < s->n; i++) {
		const struct vertex *v = &s->v[i];

		put(fbits(v->x));
		put(fbits(v->y));
		put(fbits(v->z));
		put(fbits(v->iw));
		put(v->colour);
		if (s->textured) {
			put(fbits(v->u));
			put(fbits(v->v));
		}
	}
	end_wr(1);
}

#define EYE	5.0f			/* from the eye to the middle of the cube */
#define NEAR	3.0f
#define FAR	7.0f
#define FOCUS	290.0f			/* pixels */

/* add the sides @first..@last of a cube, turned by @a around y and then by @b around x */
static void cube(struct scene *s, float a, float b, int first, int last)
{
	static const signed char side[6][4][3] = {
		{ { -1, -1, -1 }, { 1, -1, -1 }, { 1, 1, -1 }, { -1, 1, -1 } },
		{ { 1, -1, 1 }, { -1, -1, 1 }, { -1, 1, 1 }, { 1, 1, 1 } },
		{ { 1, -1, -1 }, { 1, -1, 1 }, { 1, 1, 1 }, { 1, 1, -1 } },
		{ { -1, -1, 1 }, { -1, -1, -1 }, { -1, 1, -1 }, { -1, 1, 1 } },
		{ { -1, -1, 1 }, { 1, -1, 1 }, { 1, -1, -1 }, { -1, -1, -1 } },
		{ { -1, 1, -1 }, { 1, 1, -1 }, { 1, 1, 1 }, { -1, 1, 1 } },
	};
	static const unsigned char order[6] = { 0, 1, 2, 0, 2, 3 };
	float sa = sinf(a), ca = cosf(a), sb = sinf(b), cb = cosf(b);
	int f, i;

	for (f = first; f <= last; f++) {
		struct vertex v[4];
		float mid = 0, light;
		u32 c;

		for (i = 0; i < 4; i++) {
			float x = side[f][i][0], y = side[f][i][1], z = side[f][i][2];
			float x1 = x * ca + z * sa, z1 = z * ca - x * sa;
			float y2 = y * cb - z1 * sb, z2 = z1 * cb + y * sb;
			float iw = 1 / (z2 + EYE);

			mid += z2 / 4;
			v[i].x = 120 + x1 * FOCUS * iw;
			v[i].y = 160 + y2 * FOCUS * iw;
			v[i].z = (1 / NEAR - iw) / (1 / NEAR - 1 / FAR);
			v[i].iw = iw;
			v[i].u = i == 1 || i == 2;
			v[i].v = i >= 2;
		}
		light = 0.55f - 0.45f * mid;	/* a side that faces the eye is bright */
		c = (u32)(255 * (light < 0.2f ? 0.2f : light > 1 ? 1 : light));
		for (i = 0; i < 4; i++)
			v[i].colour = 0xff000000 | c * 0x10101;
		for (i = 0; i < 6; i++)
			s->v[s->n++] = v[order[i]];
	}
}

static void flat_square(struct scene *s)
{
	static const unsigned char order[6] = { 0, 1, 2, 0, 2, 3 };
	int i, k;

	for (i = 0; i < 6; i++) {
		k = order[i];
		s->v[s->n++] = (struct vertex){ 56 + TEX_N * (k == 1 || k == 2), 96 + TEX_N * (k >= 2),
						0.5f, 1, 0xffffffff, k == 1 || k == 2, k >= 2 };
	}
}

static void crossing(struct scene *s)
{
	static const struct vertex v[6] = {	/* the second is drawn later, but is partly behind */
		{ 30, 60, 0.2f, 1, 0xffff8000, 0, 0 }, { 210, 100, 0.8f, 1, 0xffff8000, 0, 0 },
		{ 60, 260, 0.3f, 1, 0xffff8000, 0, 0 },
		{ 200, 50, 0.2f, 1, 0xff00a0ff, 0, 0 }, { 190, 280, 0.4f, 1, 0xff00a0ff, 0, 0 },
		{ 20, 170, 0.9f, 1, 0xff00a0ff, 0, 0 } };

	memcpy(s->v, v, sizeof(v));
	s->n = 6;
}

static void shoot(const struct scene *s)
{
	struct shot *t = &shots[nshots++];
	int x, y;

	t->s = *s;
	for (y = 0; y < H; y++)
		for (x = 0; x < W; x++)
			t->pic[y * W + x] = picture()[y * STRIDE / 4 + x];
}

/* the pictures, their triangles and the texture, for check3d.py */
static void save_shots(const char *file)
{
	char name[256];
	FILE *f;
	int i, k;

	for (i = 0; i < nshots; i++) {
		snprintf(name, sizeof(name), "%s.%d.raw", file, i);
		if ((f = fopen(name, "wb"))) {
			fwrite(shots[i].pic, 4, W * H, f);
			fclose(f);
		}
		snprintf(name, sizeof(name), "%s.%d.tri", file, i);
		if ((f = fopen(name, "w"))) {
			for (k = 0; k < shots[i].s.n; k++) {
				const struct vertex *v = &shots[i].s.v[k];

				fprintf(f, "%.9g %.9g %.9g %.9g %u %.9g %.9g %d\n", v->x, v->y, v->z, v->iw,
					v->colour, v->u, v->v, shots[i].s.textured);
			}
			fclose(f);
		}
	}
	snprintf(name, sizeof(name), "%s.tex", file);
	if ((f = fopen(name, "wb"))) {
		fwrite(texels, 4, TEX_N * TEX_N, f);
		fclose(f);
	}
}
