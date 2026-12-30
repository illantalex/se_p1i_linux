/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * A simulated chip for trying mbx3d on the PC: it checks the order of the steps and draws the
 * triangles in the most simple way. FAULT=n breaks it:
 *   1 no scene memory   2 the scene never ends   3 the render never ends   4 the triangle is missing
 *   5 shifted by 3 pixels   6 a stray write   7 error in the words   8 draws right of the picture
 *   9 scene memory not given back (turn)   10 the triangle stands still (turn)
 *   13 no depth test   14 no perspective in the texture   15 x and y of the texture changed
 *   11 the display controller stays busy (screen)   12 the display goes off (screen)
 */
static u32 sim_reg[0x4000 / 4], sim_clk, sim_tlb[8192], sim_q[512];
static u32 sim_dirty, sim_frames, sim_marks;
static u32 sim_fb[STRIDE * H / 4], *fbmem = sim_fb;
static int sim_n, sim_stage;		/* 1 scene memory, 2 scene open, 3 feeding, 4 tiles done, 5, 6 contexts */
static struct { float v[3][7]; u32 c[3], isp, tex[3]; int textured; } sim_t[64];
static float sim_z[W * H];
static int sim_nt;

static int fault(void) { char *e = getenv("FAULT"); return e ? atoi(e) : 0; }
static void sim_stop(const char *what, u32 v) { printf("SIMULATION: %s %08x\n", what, v); abort(); }

static u32 *sim_virt(u32 va)
{
	u32 pa = sim_tlb[va / PG] * PG;
	int i;

	if (screen && pa >= FB_PHYS && pa < FB_PHYS + sizeof(sim_fb)) {
		if (sim_dirty)
			sim_stop("drawing during a transfer to the display", va);
		return sim_fb + (pa - FB_PHYS + va % PG) / 4;
	}
	for (i = 0; i < NPG; i++)
		if (phys[i] == pa)
			return (u32 *)(uintptr_t)mem + (i * PG + va % PG) / 4;
	sim_stop("access outside of our pages", va);
	return NULL;
}

static void sim_need(int stage, u32 r)
{
	if (sim_stage != stage)
		sim_stop("wrong order at register", r);
}

/* the colour of a texel; the core's own order: a quarter of the picture after the other */
static u32 sim_texel(const u32 *t, float u, float v)
{
	int size = 1 << ((t[0] >> 24 & 15) + 3), x = floorf(u * size), y = floorf(v * size), n = 0, h;

	if (t[0] >> 28 != 10 || (t[0] >> 20 & 15) != (t[0] >> 24 & 15) || (t[0] & 0x3c000) != 0x18000)
		sim_stop("texture word", t[0]);
	if (t[2] != 0x86086610 || (t[1] >> 25 & 15) != 9)
		sim_stop("texture word", t[1]);
	x = x < 0 ? 0 : x >= size ? size - 1 : x;
	y = y < 0 ? 0 : y >= size ? size - 1 : y;
	for (h = size / 2; h; h /= 2)
		n = n * 4 + (x & h ? 2 : 0) + (y & h ? 1 : 0);
	return *sim_virt((t[1] << 7 & 0x1ffff80) + n * 4);
}

static void sim_render(void)
{
	int k, x, y, n, c, x0, x1, y0, y1, flaw = fault(), right = W + (flaw == 8) * 4;

	if (sim_reg[0x65c / 4] != picture_va() || sim_reg[0x660 / 4] != STRIDE / 4 || sim_reg[0x650 / 4] != 6)
		sim_stop("target", sim_reg[0x65c / 4]);
	for (k = 0; k < sim_nt; k++) {
		float (*v)[7] = sim_t[k].v;
		float a = (v[1][0] - v[0][0]) * (v[2][1] - v[0][1]) - (v[2][0] - v[0][0]) * (v[1][1] - v[0][1]);
		int func = sim_t[k].isp >> 9 & 7, smooth = sim_t[k].isp >> 22 & 1;

		if (k == 1 && flaw == 4)
			continue;
		if (func != 7 && func != 3)
			sim_stop("depth test", sim_t[k].isp);
		if (sim_t[k].textured != (int)(sim_t[k].isp >> 17 & 7))
			sim_stop("texture passes", sim_t[k].isp);
		x0 = floorf(fminf(v[0][0], fminf(v[1][0], v[2][0])));
		x1 = ceilf(fmaxf(v[0][0], fmaxf(v[1][0], v[2][0]))) + 4;
		y0 = floorf(fminf(v[0][1], fminf(v[1][1], v[2][1])));
		y1 = ceilf(fmaxf(v[0][1], fmaxf(v[1][1], v[2][1])));
		for (y = y0 < 0 ? 0 : y0; y < (y1 < H ? y1 : H); y++)
			for (x = x0 < 0 ? 0 : x0; x < (x1 < right ? x1 : right); x++) {
				float px = x + .5f - (k == 1 && flaw == 5 ? 3 : 0), py = y + .5f, b[3], z = 0;
				u32 out = 0xff000000, t = 0xffffffff;

				for (n = 0; n < 3; n++) {
					float *p = v[(n + 1) % 3], *q = v[(n + 2) % 3];
					b[n] = ((q[0] - p[0]) * (py - p[1]) - (q[1] - p[1]) * (px - p[0])) / a;
					z += b[n] * v[n][2];
				}
				if (b[0] < 0 || b[1] < 0 || b[2] < 0)
					continue;
				if (x < W && func == 3 && z > sim_z[y * W + x] && flaw != 13)
					continue;
				if (x < W && !(sim_t[k].isp & 0x80))
					sim_z[y * W + x] = z;
				if (sim_t[k].textured) {
					float w = 0, tu = 0, tv = 0;

					for (n = 0; n < 3; n++) {
						float iw = flaw == 14 ? 1 : v[n][3];

						w += b[n] * iw;
						tu += b[n] * iw * v[n][5];
						tv += b[n] * iw * v[n][6];
					}
					t = flaw == 15 ? sim_texel(sim_t[k].tex, tv / w, tu / w) :
							    sim_texel(sim_t[k].tex, tu / w, tv / w);
				}
				for (c = 0; c < 24; c += 8) {
					float f = smooth ? b[0] * (sim_t[k].c[0] >> c & 255) +
						b[1] * (sim_t[k].c[1] >> c & 255) + b[2] * (sim_t[k].c[2] >> c & 255) :
						(float)(sim_t[k].c[0] >> c & 255);
					if (sim_t[k].textured)
						f = f * (t >> c & 255) / 255;
					out |= (u32)f << c;
				}
				*sim_virt(picture_va() + y * STRIDE + x * 4) = out;
			}
	}
	sim_nt = 0;
	sim_stage = 1;
	sim_frames++;
	if (flaw == 6)
		*sim_virt(0x01234560) = 1;
	if (flaw != 3)
		sim_reg[STATUS / 4] |= ST_RENDERED;
}

static u32 rd(u32 r)
{
	if (!sim_clk)
		sim_stop("read without the clock", r);
	return r == CORE_ID ? 0x01020002 : sim_reg[r / 4];
}

static void wr(u32 r, u32 v)
{
	if (!sim_clk)
		sim_stop("write without the clock", r);
	if (r == IRQ_CLEAR) {
		sim_reg[STATUS / 4] &= ~v;
		return;
	}
	if (r == MMU_CTRL) {
		if (v & 0x100)
			sim_tlb[sim_reg[MMU_VPAGE / 4]] = sim_reg[MMU_PPAGE / 4];
		v = v & 1 ? 0x10001 : 0;
	}
	sim_reg[r / 4] = v;
	if (r == 0x838) {
		if (sim_reg[0x828 / 4] != 0x601 || sim_reg[0x82c / 4] != 0x6ff)
			sim_stop("scene memory pages", sim_reg[0x82c / 4]);
		sim_stage = 1;
		if (fault() != 1)
			sim_reg[STATUS / 4] |= ST_PB_READY;
	} else if (r == 0x81c) {
		sim_need(1, r);
		sim_stage = 2;
		sim_reg[STATUS / 4] |= ST_CONTEXT;
	} else if (r == 0x800) {
		sim_need(2, r);
		sim_stage = 3;
	} else if (r == 0x818 || r == 0x814) {
		sim_need(r == 0x818 ? 4 : 5, r);
		sim_stage++;
		sim_reg[STATUS / 4] |= ST_CONTEXT;
	} else if (r == 0x680) {
		sim_need(6, r);
		sim_render();
	}
}

static void data_wr(u32 v)
{
	sim_need(3, TA_DATA);
	if (v == 0xf0000000 && !sim_n) {
		sim_stage = 4;
		if (fault() == 7)
			sim_reg[STATUS / 4] |= ST_TA_ERROR;
		else if (fault() == 9 && sim_frames > 24)
			sim_reg[STATUS / 4] |= ST_TA_FULL;
		else if (fault() != 2)
			sim_reg[STATUS / 4] |= ST_TA_DONE;
		return;
	}
	sim_q[sim_n++] = v;
}

static void end_wr(u32 v)
{
	u32 isp = sim_q[1], tex[3] = { 0 };
	int i = 3, k, size, textured = sim_q[0] >> 2 & 1;

	if (v != 1 || sim_q[0] >> 28 != 1 || sim_q[2] != 0xe0000000)
		sim_stop("state block", sim_q[0]);
	if (textured) {
		memcpy(tex, &sim_q[i], sizeof(tex));
		i += 3;
	}
	i += (sim_q[0] >> 4 & 1) + (sim_q[0] >> 6 & 1);
	size = textured ? 7 : 5;
	if (sim_q[i++] != 0x70000000 || (sim_n - i) % (3 * size))
		sim_stop("triangle header or number of words", sim_n);
	while (i < sim_n) {
		sim_t[sim_nt].isp = isp;
		sim_t[sim_nt].textured = textured;
		memcpy(sim_t[sim_nt].tex, tex, sizeof(tex));
		for (k = 0; k < 3; k++, i += size) {
			if (fault() != 10 || sim_frames < 5 || !sim_nt)
				memcpy(sim_t[sim_nt].v[k], &sim_q[i], size * 4);
			sim_t[sim_nt].c[k] = sim_q[i + 4];
		}
		sim_nt++;
	}
	sim_n = 0;
}

static u32 dum_rd(u32 r)
{
	u32 d = sim_dirty;

	if (r != DUM_DIRTY)
		return 0;
	if (fault() != 11)
		sim_dirty = 0;
	return d;
}
static u32 dumch_rd(u32 r) { (void)r; return 0xa026; }
static void dumch_wr(u32 r, u32 v) { sim_dirty |= v << (r >> 8); sim_marks++; }
static int display_on(void) { return fault() != 12 || sim_frames < 10; }

static u32 clk_rd(void) { return sim_clk; }
static void clk_wr(u32 v) { sim_clk = v; }

static void map_all(void)
{
	int i;

	mem = aligned_alloc(PG, NPG * PG);
	for (i = 0; i < (int)(STRIDE * H / 4); i++)
		sim_fb[i] = i * 77;
	for (i = 0; i < NPG; i++)
		phys[i] = 0x82000000u + (NPG - 1 - i) * PG;
}
