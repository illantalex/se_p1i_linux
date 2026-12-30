// SPDX-License-Identifier: GPL-2.0-only
/*
 * mbx2d -- drawing tests of the 2D part of the PowerVR MBX Lite of the PNX4008 (Sony Ericsson P1i).
 *
 * The chip's 2D part fills a rectangle in a buffer of this program (240x320, 32 bpp), and the
 * CPU compares every word. The chip's memory unit (MMU) maps only that buffer; every other
 * address the chip can form leads to one guard page of this program, which is checked too.
 *
 *   mbx2d mmu     reset the core and switch its MMU on and off, draw nothing
 *   mbx2d rect    the same, and one rectangle
 *   mbx2d full    the same, and a fill of the whole screen size, with the times
 *
 *   mbx2d screen  one rectangle into the visible framebuffer, lines 100..219, and does the
 *                   display controller (DUM) notice it? One dirty bit stands for 10 lines.
 *
 *   mbx2d copy    copies inside two buffers of this program: plain, whole screen, and the
 *                   overlapping ones (scroll up, scroll down, shift to the right)
 *
 * The clock (0x40004094) is switched on here and off again on every way out. Run with swap off.
 * mbx2d.sh does that, and unmounts the card. Findings: NOTES-powervr-mbx.md.
 *
 *   arm-linux-gnueabi-gcc -static -O2 -Wall -D_FILE_OFFSET_BITS=64 -o mbx2d mbx2d.c
 *   gcc -DSIM -g -Wall -fsanitize=address,undefined -o mbx2d-sim mbx2d.c
 *
 * The second one runs on the PC against a simulated chip (sim.h).
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

typedef uint32_t u32;

#define PG		4096u
#define CORE_PHYS	0x30000000u
#define CLK_PHYS	0x40004000u
#define CLK_REG		0x94
#define FIFO_OFF	0xa00000u
#define FB_PHYS		0x81000000u
#define DUM_PHYS	0x400bc000u	/* main registers */
#define DUMCH_PHYS	0x400b8000u	/* 32 channels, 0x100 apart, 10 lines each */
#define DUM_STAT	0x08
#define DUM_DIRTY	0x20
#define DUM_XFER	0x28
#define CH_CONF(i)	((i) * 0x100 + 0x08)
#define CH_CTRL(i)	((i) * 0x100 + 0x10)

#define SOFT_RESET	0x080
#define CONFIG		0x108
#define STATUS		0x12c
#define ST_2D_DONE	(1u << 10)
#define IRQ_ENABLE	0x130
#define IRQ_CLEAR	0x134
#define CORE_ID		0xf00
#define MMU_DIR(i)	(0x1000 + (i) * 4)
#define MMU_CTRL	0x1020
#define MMU_VPAGE	0x1024
#define MMU_PPAGE	0x1028

#define W	240
#define H	320
#define STRIDE	1024			/* bytes, as the P1i's framebuffer */
#define BUFPG	(STRIDE * H / PG)	/* 80 */
#define GPU_BUF	0x00500000u		/* where the chip sees the buffer: directory entry 1 */
#define P_BUF	0			/* page numbers in our memory */
#define P_SRC	(BUFPG)		/* a second buffer, to copy from */
#define GPU_SRC	(GPU_BUF + 0x100000)
#define P_PT	(2 * BUFPG)			/* the page table with the buffer */
#define P_GPT	(2 * BUFPG + 1)		/* the page table of the seven other entries */
#define P_GUARD	(2 * BUFPG + 2)
#define NPG	((int)BUFPG * 2 + 3)

static volatile u32 *mem;		/* the pages, uncached */
static u32 phys[NPG];
static int clk_is_on;
static int screen;			/* the chip's buffer is the framebuffer */
static volatile u32 *target;		/* what the chip draws into, seen by the processor */
static u32 early;			/* dirty bits seen while the chip was drawing */
static u32 before[STRIDE * H / 4];	/* and what was in it */

#define BUF	(mem)
#define SRC	(mem + P_SRC * PG / 4)
#define PT	(mem + P_PT * PG / 4)
#define GPT	(mem + P_GPT * PG / 4)
#define GUARD	(mem + P_GUARD * PG / 4)

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

#ifndef SIM
static volatile u32 *core, *fifo, *clk, *fbmem, *dum, *dumch;
static u32 rd(u32 r) { return core[r / 4]; }
static void wr(u32 r, u32 v) { core[r / 4] = v; }
static void fifo_wr(u32 off, u32 v) { fifo[off / 4] = v; }
static u32 clk_rd(void) { return clk[CLK_REG / 4]; }
static void clk_wr(u32 v) { clk[CLK_REG / 4] = v; }
static u32 dum_rd(u32 r) { return dum[r / 4]; }
static u32 dumch_rd(u32 r) { return dumch[r / 4]; }
static void dumch_wr(u32 r, u32 v) { dumch[r / 4] = v; }
#else
#include "sim.h"
#endif

/* also from the signal handler: register writes only */
static void chip_off(void)
{
	if (!clk_is_on)
		return;
	wr(IRQ_ENABLE, 0);
	wr(SOFT_RESET, 0x111);
	usleep(500);
	wr(MMU_CTRL, 0);
	wr(SOFT_RESET, 0);
	usleep(500);
	clk_wr(0);
	clk_is_on = 0;
}

static void on_signal(int s) { chip_off(); _exit(128 + s); }

static void die(const char *what)
{
	printf("STOP: %s\n", what);
	chip_off();
	exit(1);
}

#ifndef SIM
static void map_all(void)
{
	int fd, pm, i;
	uint8_t *cached;
	char *un;

	if (geteuid())
		die("run as root");
	fd = open("/dev/mem", O_RDWR | O_SYNC);
	pm = open("/proc/self/pagemap", O_RDONLY);
	if (fd < 0 || pm < 0)
		die("/dev/mem or pagemap");
	/* ordinary pages, locked; anywhere in memory, the chip's MMU puts them in a row */
	cached = mmap(NULL, NPG * PG, PROT_READ | PROT_WRITE,
		      MAP_PRIVATE | MAP_ANONYMOUS | MAP_LOCKED | MAP_POPULATE, -1, 0);
	if (cached == MAP_FAILED || mlock(cached, NPG * PG))
		die("no locked memory");
	memset(cached, 0x5a, NPG * PG);
	/* write the data cache back; from here on only the uncached mapping is used */
	if (syscall(0x0f0002 /* __ARM_NR_cacheflush */, cached, cached + NPG * PG, 0))
		die("cacheflush");
	un = mmap(NULL, NPG * PG, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (un == MAP_FAILED)
		die("mmap");
	for (i = 0; i < NPG; i++) {
		uint64_t e;

		if (pread(pm, &e, 8, (off_t)((uintptr_t)cached / PG + i) * 8) != 8 ||
		    !(e >> 63) || (e >> 62 & 1))
			die("pagemap: page not present");
		phys[i] = (u32)((e & ((1ull << 55) - 1)) * PG);
		/* RAM of Linux, neither the framebuffer nor the kernel */
		if (phys[i] < 0x80008000u || phys[i] >= 0x87b00000u ||
		    (phys[i] >= 0x81000000u && phys[i] < 0x810ab000u) ||
		    (phys[i] >= 0x81100000u && phys[i] < 0x81160000u))
			die("pagemap: address outside of Linux' memory");
		if (mmap(un + i * PG, PG, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED,
			 fd, (off_t)phys[i]) == MAP_FAILED)
			die("mmap of a page");
	}
	mem = (volatile u32 *)un;
	/* are these really the same pages? */
	for (i = 0; i < (int)(NPG * PG / 4); i++)
		if (mem[i] != 0x5a5a5a5a)
			die("the uncached view differs from the pages");
	core = mmap(NULL, 0x4000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, CORE_PHYS);
	fifo = mmap(NULL, 0x10000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, CORE_PHYS + FIFO_OFF);
	clk = mmap(NULL, PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, CLK_PHYS);
	fbmem = mmap(NULL, BUFPG * PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, FB_PHYS);
	dum = mmap(NULL, PG, PROT_READ, MAP_SHARED, fd, DUM_PHYS);
	dumch = mmap(NULL, 2 * PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, DUMCH_PHYS);
	if (fbmem == MAP_FAILED || dum == MAP_FAILED || dumch == MAP_FAILED)
		die("mmap of the display");
	if (core == MAP_FAILED || fifo == MAP_FAILED || clk == MAP_FAILED)
		die("mmap of the registers");
}

#endif

static u32 target_phys(u32 page) { return screen ? FB_PHYS + page * PG : phys[P_BUF + page]; }

static u32 pattern(u32 i) { return 0x00a50000u ^ (i * 0x01000193u); }

static void core_start(void)
{
	u32 v, i;

	clk_wr(1);
	clk_is_on = 1;
	usleep(1000);
	v = rd(CORE_ID);
	printf("core id %08x\n", v);
	if (v != 0x01020002)
		die("not the core we know");
	wr(SOFT_RESET, 0x111);
	usleep(500);
	wr(IRQ_ENABLE, 0);
	wr(SOFT_RESET, 0);
	usleep(500);
	wr(CONFIG, 0);
	wr(IRQ_CLEAR, 0xffff);
	v = rd(STATUS);
	printf("after the reset: reset %08x status %08x mmu %08x\n", rd(SOFT_RESET), v, rd(MMU_CTRL));
	if (v & 0xff0000)
		die("the 2D queue is not empty after the reset");

	for (i = 0; i < 1024; i++) {
		PT[i] = phys[P_GUARD];
		GPT[i] = phys[P_GUARD];
	}
	for (i = 0; i < BUFPG; i++)
		PT[(GPU_BUF / PG) % 1024 + i] = target_phys(i);
	for (i = 0; i < BUFPG; i++)
		PT[(GPU_SRC / PG) % 1024 + i] = phys[P_SRC + i];
	for (i = 0; i < 1024; i++)	/* (reading back also empties the write buffer) */
		if (GPT[i] != phys[P_GUARD])
			die("page table");
	for (i = 0; i < BUFPG; i++)
		if (PT[(GPU_BUF / PG) % 1024 + i] != target_phys(i))
			die("page table");

	for (i = 0; i < 8; i++) {
		u32 want = phys[i == GPU_BUF >> 22 ? P_PT : P_GPT];

		wr(MMU_DIR(i), want);
		v = rd(MMU_DIR(i));
		if (v != want) {
			printf("directory %u: wrote %08x, reads %08x\n", i, want, v);
			die("the MMU's directory does not hold its value");
		}
	}
	wr(MMU_CTRL, 1);
	for (i = 0; i < 1000 && !(rd(MMU_CTRL) & 0x10000); i++)
		usleep(10);
	v = rd(MMU_CTRL);
	printf("mmu on: %08x\n", v);
	if (!(v & 0x10000))
		die("the MMU does not say that it is on; nothing drawn");
	/* load every page the chip can address, so nothing old is left in its buffer */
	for (i = 0; i < 8192; i++) {
		u32 pa = i >> 10 == GPU_BUF >> 22 ? PT[i & 1023] : phys[P_GUARD], n = 0;

		wr(MMU_VPAGE, i);
		wr(MMU_PPAGE, pa / PG);
		wr(MMU_CTRL, rd(MMU_CTRL) | 0x100);
		while (rd(MMU_CTRL) & 0x1000000)
			if (++n > 100000)
				die("the MMU stays busy; nothing drawn");
	}
	printf("mmu loaded: %08x status %08x\n", rd(MMU_CTRL), rd(STATUS));
}

static void prepare(void)
{
	u32 i;

	target = screen ? fbmem : BUF;
	for (i = 0; i < STRIDE * H / 4; i++) {
		if (!screen)
			BUF[i] = pattern(i);
		before[i] = screen ? fbmem[i] : pattern(i);
	}
	for (i = 0; i < PG / 4; i++)
		GUARD[i] = ~pattern(i);
	for (i = 0; i < STRIDE * H / 4; i++)
		if (!screen && BUF[i] != pattern(i))
			die("buffer does not hold the pattern");
	for (i = 0; i < PG / 4; i++)
		if (GUARD[i] != ~pattern(i))
			die("guard page does not hold the pattern");
}

/*
 * Watch the DUM's dirty bits for @ms: all bits seen, when the first came and the last went.
 * The clock is not read in every round, the bits may be up for microseconds only.
 */
static u32 dum_watch(const char *what, unsigned ms, double t0)
{
	u32 seen = 0, busy = 0, d, n = 0;
	double first = -1, last = -1, t = t0;

	while (t - t0 < ms * 1000.0) {
		d = dum_rd(DUM_DIRTY);
		busy |= dum_rd(DUM_STAT) & 0x40000000;
		seen |= d;
		t = now();
		if (d) {
			if (first < 0)
				first = t - t0;
			last = t - t0;
		}
		n++;
	}
	printf("%s: dirty bits %08x, first after %.0f us, last after %.0f us, transfer %s (%u looks)\n",
	       what, seen, first, last, busy ? "seen" : "not seen", n);
	return seen;
}

#define RY0	100			/* channels 10..21 */
#define RY1	220
#define RCH	0x003ffc00u

static int send(const u32 *w, unsigned n, double *us);

/* returns 0 when the chip reported the end */
static int fill(u32 x0, u32 y0, u32 x1, u32 y1, u32 colour, double *us)
{
	u32 w[] = {
		0xa0000000 | 0x60000 | STRIDE,	/* destination: ARGB8888 */
		GPU_BUF,
		0x60800200,			/* scale 1:1 */
		0x8000f0f0, colour,		/* blit: fill colour */
		x0 << 16 | y0, x1 << 16 | y1,	/* the end is exclusive */
		0x70000000, 0x70000000, 0x70000000, 0x70000000, 0x70000000, 0x70000000,
	};
	return send(w, sizeof(w) / sizeof(w[0]), us);
}

/*
 * Copy w x h pixels from sx,sy of @src to dx,dy of the buffer. @order: bit 0 right to left, bit 1
 * bottom to top, for overlapping areas; Symbian then adds a colour key that always passes.
 */
static int copy(u32 src, u32 sx, u32 sy, u32 dx, u32 dy, u32 w, u32 h, u32 order, double *us)
{
	u32 c[24], n = 0;

	c[n++] = 0xa0000000 | 0x60000 | STRIDE;
	c[n++] = GPU_BUF;
	c[n++] = 0x94000000 | 0x60000 | STRIDE;
	c[n++] = src;
	c[n++] = 0x30000000 | sx << 14 | sy;
	c[n++] = 0x60800200;
	if (order) {
		c[n++] = 0x20000001;
		c[n++] = 0;
		c[n++] = 0;
	}
	c[n++] = 0x80000000 | order << 23 | (order ? 0x80000 : 0) | 0xcccc;
	c[n++] = 0xffffffff;
	c[n++] = dx << 16 | dy;
	c[n++] = (dx + w) << 16 | (dy + h);
	while (n < 19)
		c[n++] = 0x70000000;
	return send(c, n, us);
}

static int send(const u32 *w, unsigned n, double *us)
{
	unsigned i;
	static u32 off;
	double t0;
	u32 st;

	wr(IRQ_CLEAR, 0xffff);
	st = rd(STATUS);
	if (st & (0xff0000 | ST_2D_DONE)) {
		printf("status before: %08x\n", st);
		die("2D part not idle before the command");
	}
	t0 = now();
	for (i = 0; i < n; i++) {	/* below 20 words, the queue holds 123 */
		fifo_wr(off, w[i]);
		off = (off + 4) & 0xffff;
	}
	fifo_wr(0, 0xf0000000);
	while (!((st = rd(STATUS)) & ST_2D_DONE) && now() - t0 < 500000)
		if (screen)
			early |= dum_rd(DUM_DIRTY);
	*us = now() - t0;
	printf("status %08x after %.0f us: %s\n", st, *us, st & ST_2D_DONE ? "2D done" : "NO END REPORTED");
	return !(st & ST_2D_DONE);
}

static int fill_screen(void)
{
	u32 colour = 0xffff8000, seen, i;	/* orange */
	double us, t0;
	int bad;

	for (i = 0; i < 32; i++)
		if ((dumch_rd(CH_CONF(i)) & 0xffff) != 0xa026) {
			printf("display channel %u: %08x\n", i, dumch_rd(CH_CONF(i)));
			die("the display does not refresh itself (is it off?); nothing drawn");
		}
	dum_watch("before", 300, now());
	/* the shell may have drawn since prepare() */
	for (i = 0; i < STRIDE * H / 4; i++)
		before[i] = fbmem[i];
	t0 = now();
	bad = fill(40, RY0, 200, RY1, colour, &us);
	seen = dum_watch("chip's rectangle, lines 100..219", 500, t0);
	printf("while it was drawing: dirty bits %08x\n", early);
	seen |= early;
	/* the same look at a write by the processor: one word, unchanged, line 255 (channel 25) */
	t0 = now();
	fbmem[255 * STRIDE / 4] = fbmem[255 * STRIDE / 4];
	i = dum_watch("processor's write, line 255", 300, t0);
	printf("the display controller %s the chip's writes; the processor's: %s\n",
	       (seen & RCH) == RCH ? "NOTICES" : seen & RCH ? "notices A PART OF" : "does NOT notice",
	       i & 1u << 25 ? "noticed" : "NOT noticed");
	if ((seen & RCH) != RCH) {
		for (i = RY0 / 10; i < RY1 / 10; i++)
			dumch_wr(CH_CTRL(i), 1);
		dum_watch("refresh asked for by hand", 300, now());
	}
	return bad;
}

static int check(u32 x0, u32 y0, u32 x1, u32 y1, u32 colour)
{
	u32 i, x, y, in_ok = 0, in_old = 0, in_other = 0, out_bad = 0, guard_bad = 0, shown = 0;
	u32 bx0 = ~0u, by0 = ~0u, bx1 = 0, by1 = 0;

	for (i = 0; i < STRIDE * H / 4; i++) {
		u32 v = target[i], p = before[i];

		x = i % (STRIDE / 4), y = i / (STRIDE / 4);
		if (v != p) {
			if (x < bx0) bx0 = x;
			if (y < by0) by0 = y;
			if (x > bx1) bx1 = x;
			if (y > by1) by1 = y;
		}
		if (x >= x0 && x < x1 && y >= y0 && y < y1) {
			if (v == colour) { in_ok++; continue; }
			if (v == p) in_old++; else in_other++;
		} else {
			if (v == p) continue;
			out_bad++;
		}
		if (shown++ < 8)
			printf("  x %u y %u: %08x (was %08x)\n", x, y, v, p);
	}
	for (i = 0; i < PG / 4; i++)
		if (GUARD[i] != ~pattern(i)) {
			if (!guard_bad)
				printf("  guard page, word %u: %08x\n", i, GUARD[i]);
			guard_bad++;
		}
	if (by0 != ~0u)
		printf("changed area: x %u..%u, y %u..%u\n", bx0, bx1, by0, by1);
	else
		printf("nothing in the buffer changed\n");
	printf("inside: %u of %u right, %u untouched, %u other; outside: %u changed; guard page: %u changed\n",
	       in_ok, (x1 - x0) * (y1 - y0), in_old, in_other, out_bad, guard_bad);
	return in_ok != (x1 - x0) * (y1 - y0) || out_bad || guard_bad;
}

/* what the buffer must hold: the copy done by the processor on a copy of the picture */
static int copy_case(const char *name, int other, u32 sx, u32 sy, u32 dx, u32 dy, u32 w, u32 h,
		     u32 order, double *us)
{
	static u32 want[STRIDE * H / 4];
	u32 i, x, y, wrong = 0, old = 0, outside = 0, src_bad = 0, guard = 0;
	int noend;

	for (i = 0; i < STRIDE * H / 4; i++) {
		BUF[i] = want[i] = pattern(i);
		SRC[i] = ~pattern(i * 3);
	}
	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++) {
			i = (sy + y) * STRIDE / 4 + sx + x;
			want[(dy + y) * STRIDE / 4 + dx + x] = other ? ~pattern(i * 3) : pattern(i);
		}
	(void)SRC[STRIDE * H / 4 - 1];
	printf("-- %s\n", name);
	noend = copy(other ? GPU_SRC : GPU_BUF, sx, sy, dx, dy, w, h, order, us);
	for (i = 0; i < STRIDE * H / 4; i++) {
		u32 v = BUF[i];

		x = i % (STRIDE / 4), y = i / (STRIDE / 4);
		if (SRC[i] != ~pattern(i * 3))
			src_bad++;
		if (v == want[i])
			continue;
		if (x < dx || x >= dx + w || y < dy || y >= dy + h)
			outside++;
		else if (v == pattern(i))
			old++;
		if (wrong++ < 4)
			printf("  x %u y %u: %08x, should be %08x (was %08x)\n", x, y, v, want[i], pattern(i));
	}
	for (i = 0; i < PG / 4; i++)
		guard += GUARD[i] != ~pattern(i);
	printf("%u pixels to copy: %u wrong (%u of them untouched, %u outside); source buffer: %u changed; guard: %u\n",
	       w * h, wrong, old, outside, src_bad, guard);
	if (noend || guard)
		die("no end reported or a stray write; no further copies");
	return wrong || src_bad;
}

static int copies(void)
{
	static u32 a[STRIDE * H / 4], b[STRIDE * H / 4];
	double us, full, t0, t1, t2, t3;
	int bad = 0;
	u32 i;

	bad |= copy_case("plain, 100x80 inside the buffer", 0, 10, 20, 120, 200, 100, 80, 0, &us);
	bad |= copy_case("whole screen from the second buffer", 1, 0, 0, 0, 0, W, H, 0, &full);
	bad |= copy_case("scroll up by 10 lines", 0, 0, 10, 0, 0, W, H - 10, 0, &us);
	bad |= copy_case("scroll down by 10 lines", 0, 0, 0, 0, 10, W, H - 10, 2, &us);
	bad |= copy_case("shift right by 7 pixels", 0, 0, 0, 7, 0, W - 7, H, 1, &us);

	/* the processor at its best: memcpy and memset in ordinary cached memory */
	memset(a, 1, sizeof(a));
	memset(b, 2, sizeof(b));
	t0 = now();
	for (i = 0; i < H; i++)
		memcpy(b + i * STRIDE / 4, a + i * STRIDE / 4, W * 4);
	t1 = now();
	for (i = 0; i < H; i++)
		memset(a + i * STRIDE / 4, 3, W * 4);
	t2 = now();
	/* and into uncached memory, as the framebuffer is */
	for (i = 0; i < H; i++)
		memcpy((void *)(uintptr_t)(BUF + i * STRIDE / 4), b + i * STRIDE / 4, W * 4);
	t3 = now();
	printf("whole screen: chip's copy %.0f us; processor: memcpy %.0f us, memset %.0f us, memcpy to uncached %.0f us (%x)\n",
	       full, t1 - t0, t2 - t1, t3 - t2, a[5] + b[5]);
	return bad;
}

int main(int argc, char **argv)
{
	const char *mode = argc == 2 ? argv[1] : "";
	int bad = 0, full = !strcmp(mode, "full");
	double us, t0;
	u32 i;

	screen = !strcmp(mode, "screen");
	setvbuf(stdout, NULL, _IONBF, 0);
	if (strcmp(mode, "mmu") && strcmp(mode, "rect") && !full && !screen && strcmp(mode, "copy")) {
		fprintf(stderr, "usage: mbx2d mmu|rect|full|copy|screen\n");
		return 2;
	}
	map_all();
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGHUP, on_signal);
	signal(SIGSEGV, on_signal);
	signal(SIGBUS, on_signal);
	signal(SIGPIPE, on_signal);
	printf("clock before: %08x\n", clk_rd());
	if (clk_rd())
		die("the clock is already on: somebody else uses the chip");
	prepare();
	core_start();
	if (!strcmp(mode, "rect")) {
		bad |= fill(37, 50, 181, 211, 0xff3366cc, &us);
		bad |= check(37, 50, 181, 211, 0xff3366cc);
	} else if (!strcmp(mode, "copy")) {
		bad |= copies();
	} else if (screen) {
		bad |= fill_screen();
		bad |= check(40, RY0, 200, RY1, 0xffff8000);
	} else if (full) {
		bad |= fill(0, 0, W, H, 0xff20c040, &us);
		bad |= check(0, 0, W, H, 0xff20c040);
		t0 = now();
		for (i = 0; i < H; i++) {
			volatile u32 *l = BUF + i * STRIDE / 4;
			int x;

			for (x = 0; x < W; x++)
				l[x] = 0;
		}
		printf("chip: %.0f us, processor (uncached, word by word): %.0f us\n", us, now() - t0);
	} else {
		usleep(100000);
		bad |= check(0, 0, 0, 0, 0);
	}
	chip_off();
	printf("clock after: %08x\n%s\n", clk_rd(), bad ? "RESULT: NOT RIGHT" : "RESULT: OK");
	return bad;
}
