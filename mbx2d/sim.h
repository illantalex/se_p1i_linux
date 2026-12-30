/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * A simulated chip for trying mbx2d's checks on the PC: registers, MMU, 2D fill and copy, and the
 * display's dirty bits. It only knows the commands mbx2d sends and aborts at anything else.
 *
 * FAULT=n breaks it on purpose; each but 7 must end in "NOT RIGHT" or "STOP":
 *   1 the MMU never says it is on     2 the command is ignored     3 one line too many
 *   4 a wrong address                 5 the end is not reported    6 the display is off
 *   7 the display does not notice the chip (as on the phone: reported, the picture is right)
 *   8 copies ignore their direction
 */
static u32 sim_reg[0x4000 / 4], sim_clk, sim_tlb[8192];
static u32 sim_q[64];
static int sim_qn;
static u32 sim_fb[STRIDE * H / 4], *fbmem = sim_fb;
static u32 sim_dirty;
static int sim_dirty_reads;		/* the bits go away after some looks */

static int fault(void)
{
	char *e = getenv("FAULT");

	return e ? atoi(e) : 0;
}

static void sim_stop(const char *what, u32 v)
{
	printf("SIMULATION: %s %08x\n", what, v);
	abort();
}

static u32 dum_rd(u32 r)
{
	u32 d = sim_dirty;

	if (r != DUM_DIRTY)
		return 0;
	if (sim_dirty_reads && !--sim_dirty_reads)
		sim_dirty = 0;
	return d;
}

static u32 dumch_rd(u32 r)
{
	(void)r;
	return fault() == 6 ? 0xa006 : 0xa026;
}

static void sim_mark(u32 channel)
{
	sim_dirty |= 1u << channel;
	sim_dirty_reads = 5;
}

static void dumch_wr(u32 r, u32 v)
{
	if (v)
		sim_mark(r >> 8);
}

static u32 *sim_phys(u32 pa)
{
	int i;

	if (screen && pa >= FB_PHYS && pa < FB_PHYS + sizeof(sim_fb)) {
		if (fault() != 7)
			sim_mark((pa - FB_PHYS) / (10 * STRIDE));
		return sim_fb + (pa - FB_PHYS) / 4;
	}
	for (i = 0; i < NPG; i++)
		if (phys[i] == (pa & ~(PG - 1)))
			return (u32 *)(uintptr_t)mem + (i * PG + (pa & (PG - 1))) / 4;
	sim_stop("access outside of our pages", pa);
	return NULL;
}

static u32 *sim_virt(u32 va)
{
	return sim_phys(sim_tlb[va / PG] * PG + va % PG);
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
		v &= 1;
		if (v && fault() != 1)
			v |= 0x10000;
	}
	sim_reg[r / 4] = v;
}

static void sim_run(void)
{
	u32 dstride = 0, dst = 0, sstride = 0, src = 0, off = 0, blit, colour = 0;
	int i = 0, x, y, x0, y0, w, h, key = 0;

	for (;;) {
		u32 b = sim_q[i++];

		if (b >> 28 == 0xa) {
			dstride = b & 0x7fff;
			dst = sim_q[i++];
		} else if (b >> 28 == 9) {
			sstride = b & 0x7fff;
			src = sim_q[i++];
		} else if (b >> 28 == 3) {
			off = b;
		} else if (b == 0x20000001) {
			key = 1;
			i += 2;
		} else if (b >> 28 == 8) {
			blit = b;
			break;
		} else if (b != 0x60800200) {
			sim_stop("unknown command", b);
		}
	}
	if (!(blit & 0x10000))
		colour = sim_q[i++];
	x0 = sim_q[i] >> 16;
	y0 = sim_q[i] & 0xffff;
	w = (sim_q[i + 1] >> 16) - x0;
	h = (sim_q[i + 1] & 0xffff) - y0;
	if (!!(blit & 0x80000) != key)
		sim_stop("colour key bit and block differ", blit);

	if (fault() == 2)
		return;
	if (fault() == 3)
		h++;
	if (fault() == 4)
		dst += 0x200000;
	if (fault() == 8)
		blit &= ~0x1800000;
	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++) {
			int xx = blit & 0x800000 ? w - 1 - x : x;
			int yy = blit & 0x1000000 ? h - 1 - y : y;
			u32 *p = sim_virt(dst + (y0 + yy) * dstride + (x0 + xx) * 4);

			if ((blit & 0xffff) == 0xf0f0)
				*p = colour;
			else if ((blit & 0xffff) == 0xcccc)
				*p = *sim_virt(src + ((off & 0x3fff) + yy) * sstride +
					       ((off >> 14 & 0x3fff) + xx) * 4);
			else
				sim_stop("unknown operation", blit);
		}
	if (fault() != 5)
		sim_reg[STATUS / 4] |= ST_2D_DONE;
}

static void fifo_wr(u32 off, u32 v)
{
	if (v == 0xf0000000 && !off) {
		sim_run();
		sim_qn = 0;
	} else {
		sim_q[sim_qn++] = v;
	}
}

static u32 clk_rd(void) { return sim_clk; }
static void clk_wr(u32 v) { sim_clk = v; }

static void map_all(void)
{
	int i;

	mem = aligned_alloc(PG, NPG * PG);
	for (i = 0; i < NPG; i++)	/* scattered, as on the phone */
		phys[i] = 0x82000000u + (i * 37 % NPG) * PG;
}
