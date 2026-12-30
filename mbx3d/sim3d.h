/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * A simulated chip for trying mbx3d on the PC: it checks the order of the steps and draws the
 * triangles in the most simple way. FAULT=n breaks it:
 *   1 no scene memory   2 the scene never ends   3 the render never ends   4 the triangle is missing
 *   5 shifted by 3 pixels   6 a stray write   7 error in the words   8 draws right of the picture
 *   9 scene memory not given back (turn)   10 the triangle stands still (turn)
 *   11 the display controller stays busy (screen)   12 the display goes off (screen)
 */
static u32 sim_reg[0x4000 / 4], sim_clk, sim_tlb[8192], sim_q[256];
static u32 sim_dirty, sim_frames, sim_marks;
static u32 sim_fb[STRIDE * H / 4], *fbmem = sim_fb;
static int sim_n, sim_stage;		/* 1 scene memory, 2 scene open, 3 feeding, 4 tiles done, 5, 6 contexts */
static struct { float v[3][2]; u32 c[3]; int smooth; } sim_t[8];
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

static void sim_render(void)
{
	int k, x, y, n, c;

	if (sim_reg[0x65c / 4] != picture_va() || sim_reg[0x660 / 4] != STRIDE / 4 || sim_reg[0x650 / 4] != 6)
		sim_stop("target", sim_reg[0x65c / 4]);
	for (k = 0; k < sim_nt; k++) {
		float (*v)[2] = sim_t[k].v;
		float a = (v[1][0] - v[0][0]) * (v[2][1] - v[0][1]) - (v[2][0] - v[0][0]) * (v[1][1] - v[0][1]);

		if (k == 1 && fault() == 4)
			continue;
		for (y = 0; y < H; y++)
			for (x = 0; x < W + (fault() == 8) * 4; x++) {
				float px = x + .5f - (k == 1 && fault() == 5 ? 3 : 0), py = y + .5f, b[3];
				u32 out = 0xff000000;

				for (n = 0; n < 3; n++) {
					float *p = v[(n + 1) % 3], *q = v[(n + 2) % 3];
					b[n] = ((q[0] - p[0]) * (py - p[1]) - (q[1] - p[1]) * (px - p[0])) / a;
				}
				if (b[0] < 0 || b[1] < 0 || b[2] < 0)
					continue;
				for (c = 0; c < 24; c += 8)
					out |= (u32)(sim_t[k].smooth ? b[0] * (sim_t[k].c[0] >> c & 255) +
						b[1] * (sim_t[k].c[1] >> c & 255) + b[2] * (sim_t[k].c[2] >> c & 255) :
						(float)(sim_t[k].c[0] >> c & 255)) << c;
				*sim_virt(picture_va() + y * STRIDE + x * 4) = out;
			}
	}
	sim_nt = 0;
	sim_stage = 1;
	sim_frames++;
	if (fault() == 6)
		*sim_virt(0x01234560) = 1;
	if (fault() != 3)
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
	int i = 1, k;

	if (v != 1 || sim_q[0] >> 28 != 1)
		sim_stop("state block", sim_q[0]);
	sim_t[sim_nt].smooth = sim_q[i++] >> 22 & 1;
	i++;
	i += (sim_q[0] >> 4 & 1) + (sim_q[0] >> 6 & 1);
	if (sim_q[i++] != 0x70000000 || sim_n != i + 15)
		sim_stop("triangle header or number of words", sim_n);
	for (k = 0; k < 3; k++, i += 5) {
		if (fault() != 10 || sim_frames < 5 || !sim_nt)
			memcpy(sim_t[sim_nt].v[k], &sim_q[i], 8);
		sim_t[sim_nt].c[k] = sim_q[i + 4];
	}
	sim_nt++;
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
		phys[i] = 0x82000000u + (i * 37 % NPG) * PG;
}
