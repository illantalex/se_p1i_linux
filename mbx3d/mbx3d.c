// SPDX-License-Identifier: GPL-2.0-only
/*
 * mbx3d -- first test of the 3D part of the PowerVR MBX Lite of the PNX4008 (Sony Ericsson P1i).
 *
 * The chip draws into a buffer of this program (240x320, 32 bpp) and the CPU checks the picture.
 * The chip's memory unit (MMU) maps only this program's pages; every other address the chip can
 * form leads to one guard page, which is checked too. This core has no vertex processor: the
 * corners go in as finished screen coordinates.
 *
 *   mbx3d start   hand the core its scene memory, draw nothing
 *   mbx3d clear   one frame with only the background, a triangle larger than the screen
 *   mbx3d flat    background and a triangle of one colour
 *   mbx3d tri     background and a triangle with a red, a green and a blue corner
 *
 * -o FILE writes the picture (240 x 320 words). The clock is switched on here and off again on
 * every way out. Run with swap off and the card unmounted (mbx3d.sh does that).
 * Findings: NOTES-powervr-mbx.md.
 *
 *   arm-linux-gnueabi-gcc -static -O2 -Wall -D_FILE_OFFSET_BITS=64 -o mbx3d mbx3d.c -lm
 *   gcc -DSIM -g -Wall -fsanitize=address,undefined -o mbx3d-sim mbx3d.c -lm
 */
#include <fcntl.h>
#include <math.h>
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
#define TA_DATA		0x800000u	/* words of the scene */
#define TA_END		0xc00000u	/* 1: end of a strip or list */

#define SOFT_RESET	0x080
#define CONFIG		0x108
#define STATUS		0x12c
#define ST_RENDERED	0x4c		/* render, ISP, scene memory given back */
#define ST_TA_DONE	0x10
#define ST_TA_FULL	0x20		/* scene memory full */
#define ST_PB_READY	0x40
#define ST_CONTEXT	0x100
#define ST_TA_ERROR	0x200
#define IRQ_ENABLE	0x130
#define IRQ_CLEAR	0x134
#define CORE_ID		0xf00
#define MMU_DIR(i)	(0x1000 + (i) * 4)
#define MMU_CTRL	0x1020
#define MMU_VPAGE	0x1024
#define MMU_PPAGE	0x1028

#define W	240
#define H	320
#define STRIDE	1024
#define COLS	(W / 8)			/* tiles of 8 x 16 pixels */
#define ROWS	(H / 16)

/* the areas: where the chip sees them (all in directory entry 1) and their pages */
enum { A_PIC, A_PB, A_CTRL, A_TILES0, A_TILES1, A_TAIL, A_CTX, A_CTX2, NAREA };
static const struct area { const char *name; u32 va, pages; } area[NAREA] = {
	[A_PIC]    = { "picture",	0x00500000, STRIDE * H / PG },
	[A_PB]     = { "scene memory",	0x00600000, 256 },
	[A_CTRL]   = { "control",	0x00704000, 4 },	/* 16 KB */
	[A_TILES0] = { "tile table 0",	0x00710000, 2 },
	[A_TILES1] = { "tile table 1",	0x00714000, 2 },
	[A_TAIL]   = { "tail",		0x00720000, 4 },
	[A_CTX]    = { "context",	0x00740000, 1 },	/* 0x208 bytes, aligned to 16 KB */
	[A_CTX2]   = { "context 2",	0x00748000, 1 },
};
#define DATAPG	(STRIDE * H / PG + 256 + 4 + 2 + 2 + 4 + 1 + 1)
#define P_PT	(DATAPG)
#define P_GPT	(DATAPG + 1)
#define P_GUARD	(DATAPG + 2)
#define NPG	((int)DATAPG + 3)

static volatile u32 *mem;
static u32 phys[NPG];
static int clk_is_on;
#define PAGE_OF(p)	(mem + (p) * PG / 4)
#define PT		PAGE_OF(P_PT)
#define GPT		PAGE_OF(P_GPT)
#define GUARD		PAGE_OF(P_GUARD)

static u32 first_page(int a)
{
	u32 p = 0;

	while (a--)
		p += area[a].pages;
	return p;
}
static volatile u32 *at(int a) { return PAGE_OF(first_page(a)); }

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

static u32 fbits(float f) { u32 u; memcpy(&u, &f, 4); return u; }

#ifndef SIM
static volatile u32 *core, *ta_data, *ta_end, *clk;
static u32 rd(u32 r) { return core[r / 4]; }
static void wr(u32 r, u32 v) { core[r / 4] = v; }
static void data_wr(u32 v) { *ta_data = v; }
static void end_wr(u32 v) { *ta_end = v; }
static u32 clk_rd(void) { return clk[CLK_REG / 4]; }
static void clk_wr(u32 v) { clk[CLK_REG / 4] = v; }
#else
#include "sim3d.h"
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

static void show_regs(void)
{
	static const u32 r[] = { 0x080, 0x108, 0x12c, 0x608, 0x60c, 0x610, 0x6ec, 0x800, 0x804,
				 0x80c, 0x810, 0x814, 0x818, 0x81c, 0x820, 0x824, 0x828, 0x82c,
				 0x830, 0x834, 0x838, 0x83c, 0x840, 0x844, 0x85c, 0x864, 0x1020 };
	unsigned i;

	for (i = 0; i < sizeof(r) / sizeof(r[0]); i++)
		printf("%s%03x=%08x", i % 7 ? " " : "\n  ", r[i], rd(r[i]));
	printf("\n");
}

static void die(const char *what)
{
	printf("STOP: %s\n", what);
	if (clk_is_on)
		show_regs();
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
		/* RAM of Linux, not the framebuffer */
		if (phys[i] < 0x80008000u || phys[i] >= 0x87b00000u ||
		    (phys[i] >= 0x81000000u && phys[i] < 0x810ab000u) ||
		    (phys[i] >= 0x81100000u && phys[i] < 0x81160000u))
			die("pagemap: address outside of Linux' memory");
		if (mmap(un + i * PG, PG, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED,
			 fd, (off_t)phys[i]) == MAP_FAILED)
			die("mmap of a page");
	}
	mem = (volatile u32 *)un;
	for (i = 0; i < (int)(NPG * PG / 4); i++)
		if (mem[i] != 0x5a5a5a5a)
			die("the uncached view differs from the pages");
	core = mmap(NULL, 0x4000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, CORE_PHYS);
	ta_data = mmap(NULL, PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, CORE_PHYS + TA_DATA);
	ta_end = mmap(NULL, PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, CORE_PHYS + TA_END);
	clk = mmap(NULL, PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, CLK_PHYS);
	if (core == MAP_FAILED || ta_data == MAP_FAILED || ta_end == MAP_FAILED || clk == MAP_FAILED)
		die("mmap of the registers");
}
#endif

static u32 pattern(u32 i) { return 0x00a50000u ^ (i * 0x01000193u); }

static void fill_words(int a, u32 v)
{
	volatile u32 *p = at(a);
	u32 i;

	for (i = 0; i < area[a].pages * PG / 4; i++)
		p[i] = v;
}

static void prepare(void)
{
	volatile u32 *pic = at(A_PIC), *pb = at(A_PB);
	u32 i, a, stride_px = STRIDE / 4;

	for (a = 0; a < NAREA; a++)
		fill_words(a, 0);
	for (i = 0; i < STRIDE * H / 4; i++)
		pic[i] = pattern(i);
	for (i = 0; i < PG / 4; i++)
		GUARD[i] = ~pattern(i);

	/* the background object: the picture as it was, for pixels nothing covers */
	pb[0] = 0xe0000000;
	pb[1] = 0xa8800000 | 0x18000 | (stride_px & 8 ? 1 : 0);
	pb[2] = 0x0e000000 | (stride_px >> 4) << 18 | area[A_PIC].va >> 7;
	pb[3] = 0xd6887610;
	pb[4] = 0x22220e80;
	pb[7] = fbits(2 * W);
	pb[10] = fbits(2 * H);
	for (i = 11; i <= 16; i++)
		pb[i] = fbits(1);
	pb[0x15] = fbits(2 * W / 2048.f);
	pb[0x19] = fbits(2 * H / 2048.f);

	for (i = 0; i < COLS * ROWS; i++)	/* empty tiles */
		at(A_TILES0)[i * 2] = at(A_TILES1)[i * 2] = 0x22000000;
	for (i = 0; i < PG / 4; i++)
		if (GUARD[i] != ~pattern(i))
			die("guard page does not hold the pattern");
}

static u32 wait_for(const char *what, u32 all, unsigned ms)
{
	double t0 = now();
	u32 st;

	for (;;) {
		st = rd(STATUS);
		if ((st & all) == all)
			break;
		if (st & (ST_TA_FULL | ST_TA_ERROR)) {
			printf("%s: status %08x\n", what, st);
			die(st & ST_TA_ERROR ? "the core reports an error in the words" : "scene memory full");
		}
		if (now() - t0 > ms * 1000.0) {
			printf("%s: status %08x\n", what, st);
			die("no answer");
		}
	}
	printf("%s: status %08x after %.0f us\n", what, st, now() - t0);
	wr(IRQ_CLEAR, all);
	return st;
}

static void core_start(void)
{
	u32 v, i, a;

	clk_wr(1);
	clk_is_on = 1;
	usleep(1000);
	v = rd(CORE_ID);
	if (v != 0x01020002)
		die("not the core we know");
	wr(SOFT_RESET, 0x111);
	usleep(500);
	wr(IRQ_ENABLE, 0);
	wr(MMU_CTRL, 0);
	wr(SOFT_RESET, 0);
	usleep(500);
	wr(CONFIG, 0);
	wr(IRQ_CLEAR, 0xffff);
	v = rd(STATUS);
	printf("core id %08x, status %08x, mmu %08x\n", rd(CORE_ID), v, rd(MMU_CTRL));
	if (v & 0xff0000)
		die("the queue is not empty after the reset");

	for (i = 0; i < 1024; i++)
		PT[i] = GPT[i] = phys[P_GUARD];
	for (a = 0; a < NAREA; a++)
		for (i = 0; i < area[a].pages; i++)
			PT[area[a].va / PG % 1024 + i] = phys[first_page(a) + i];
	for (i = 0; i < 1024; i++)	/* (reading back also empties the write buffer) */
		if (GPT[i] != phys[P_GUARD])
			die("page table");
	for (i = 0; i < 8; i++) {
		u32 want = phys[i == 1 ? P_PT : P_GPT];

		wr(MMU_DIR(i), want);
		if (rd(MMU_DIR(i)) != want)
			die("the MMU's directory does not hold its value");
	}
	wr(MMU_CTRL, 1);
	for (i = 0; i < 1000 && !(rd(MMU_CTRL) & 0x10000); i++)
		usleep(10);
	if (!(rd(MMU_CTRL) & 0x10000))
		die("the MMU does not say that it is on; nothing drawn");
	for (i = 0; i < 8192; i++) {
		u32 pa = i >> 10 == 1 ? PT[i & 1023] : phys[P_GUARD], n = 0;

		wr(MMU_VPAGE, i);
		wr(MMU_PPAGE, pa / PG);
		wr(MMU_CTRL, rd(MMU_CTRL) | 0x100);
		while (rd(MMU_CTRL) & 0x1000000)
			if (++n > 100000)
				die("the MMU stays busy; nothing drawn");
	}
	printf("mmu loaded: %08x\n", rd(MMU_CTRL));

	/* the scene memory: its first page holds the background object, the rest is the core's */
	wr(0x85c, 0x80);
	v = area[A_PB].va / PG + 1;
	wr(0x824, area[A_CTRL].va);
	wr(0x828, v);
	wr(0x82c, v + area[A_PB].pages - 2);
	wr(0x838, 1);
	wr(0x83c, area[A_PB].va);
	wr(0x6d8, 0x09000000);
	wait_for("scene memory", ST_PB_READY, 500);
}

/* ----------------------------------------------------------------- a frame */

struct corner { float x, y; u32 colour; };

static u32 words_sent;

static void put(u32 v)
{
	double t0 = now();

	while ((rd(STATUS) >> 16 & 0xff) > 100)
		if (now() - t0 > 200000)
			die("the queue does not empty");
	data_wr(v);
	words_sent++;
}

static void triangle(const struct corner *c, u32 isp, int first)
{
	int i;

	put(first ? 0x10000053 : 0x10000043);
	put(isp);
	put(0xe0000000);
	if (first)
		put(0);		/* no region clip */
	put(0);
	put(0x70000000);	/* triangles */
	for (i = 0; i < 3; i++) {
		put(fbits(c[i].x));
		put(fbits(c[i].y));
		put(fbits(1));
		put(fbits(1));
		put(c[i].colour);
	}
	end_wr(1);
}

static void frame(u32 back, const struct corner *tri, u32 isp)
{
	const struct corner bg[3] = { { 0, 0, back }, { 2 * W, 0, back }, { 0, 2 * H, back } };
	u32 cfg = ((COLS - 1) << 19 & 0x7f00000) | (ROWS - 1) << 10 | 0xe1, i;
	double t0;

	/* sort into tiles */
	wr(IRQ_CLEAR, 0xffff);
	wr(0x840, area[A_TAIL].va);
	wr(0x844, area[A_TILES1].va);
	wr(0x84c, W << 16);
	wr(0x850, H << 16);
	wr(0x854, 0x3727c5ac);		/* 0.00001 */
	wr(0x858, 0x3727c5ac);
	wr(0x85c, cfg);
	wr(0x864, area[A_CTX].va);
	wr(0x820, area[A_CTX2].va);
	wr(0x810, 1);
	wr(0x81c, 1);
	wait_for("new scene", ST_CONTEXT, 500);
	fill_words(A_TAIL, 0);
	fill_words(A_CTX, 0);
	fill_words(A_CTX2, 0);
	(void)at(A_CTX2)[0];
	t0 = now();
	wr(0x800, 1);
	triangle(bg, 0x22200e80, 1);
	if (tri)
		triangle(tri, isp, 0);
	put(0xf0000000);
	printf("%u words sent in %.0f us\n", words_sent, now() - t0);
	wait_for("tiles", ST_TA_DONE, 500);
	for (i = 0; i < 4; i++)
		printf("  tile %u: %08x %08x\n", i * 199, at(A_TILES1)[i * 398], at(A_TILES1)[i * 398 + 1]);

	/* render */
	wr(0x818, 1);
	wait_for("context saved", ST_CONTEXT, 500);
	wr(0x814, 1);
	wait_for("context loaded", ST_CONTEXT, 500);
	wr(0x85c, cfg);
	wr(0x6ec, 1);
	wr(0x608, area[A_TILES1].va);
	wr(0x610, 0x30000);		/* no depth buffer */
	wr(0x614, 0x1e3ce508);
	wr(0x618, 0x1e3ce508);
	wr(0x61c, 0x20007);
	wr(0x63c, 0);
	wr(0x644, 0);
	wr(0x648, 1);
	wr(0x64c, 0);
	wr(0x650, 6);			/* 8888 */
	wr(0x654, (W - 1) << 16);
	wr(0x658, (H - 1) << 16);
	wr(0x65c, area[A_PIC].va);
	wr(0x660, STRIDE / 4);
	wr(0x674, 0);
	wr(0x6d0, 1);
	wr(0x6dc, fbits(1) | 1);
	wr(0x860, (COLS - 1) | (ROWS - 1) << 16);
	wr(0x60c, area[A_PB].va);
	wr(0x680, 1);
	wait_for("RENDER", ST_RENDERED, 1000);
}

/* ----------------------------------------------------------------- the checks */

static int guard_check(void)
{
	u32 i, bad = 0;

	for (i = 0; i < PG / 4; i++)
		if (GUARD[i] != ~pattern(i) && !bad++)
			printf("  guard page, word %u: %08x\n", i, GUARD[i]);
	for (i = 0; i < 1024; i++)
		if (GPT[i] != phys[P_GUARD])
			bad++;
	printf("guard page: %u words changed\n", bad);
	return bad != 0;
}

static int channel(u32 c, int n) { return c >> (n * 8) & 255; }

static int check(u32 back, const struct corner *t)
{
	volatile u32 *pic = at(A_PIC);
	u32 x, y, in = 0, in_ok = 0, out = 0, out_ok = 0, edge = 0, untouched = 0, pad = 0, shown = 0;
	int worst = 0, n;
	double area2 = 0;

	if (t)
		area2 = (double)(t[1].x - t[0].x) * (t[2].y - t[0].y) -
			(double)(t[2].x - t[0].x) * (t[1].y - t[0].y);
	for (y = 0; y < H; y++)
		for (x = 0; x < STRIDE / 4; x++) {
			u32 i = y * STRIDE / 4 + x, v = pic[i];
			double b[3], near = 1e9;
			int inside = t != NULL, k, err = 0;

			if (x >= W) {
				pad += v != pattern(i);
				continue;
			}
			untouched += v == pattern(i);
			for (k = 0; t && k < 3; k++) {
				const struct corner *p = &t[(k + 1) % 3], *q = &t[(k + 2) % 3];
				double e = (q->x - p->x) * (y + 0.5 - p->y) - (q->y - p->y) * (x + 0.5 - p->x);
				double d = fabs(e) / hypot(q->x - p->x, q->y - p->y);

				b[k] = e / area2;
				if (b[k] < 0)
					inside = 0;
				if (d < near)
					near = d;
			}
			if (t && near < 1.0) {	/* either side is right */
				edge++;
				continue;
			}
			if (!inside) {
				out++;
				if ((v & 0xffffff) == (back & 0xffffff))
					out_ok++;
				else if (shown++ < 6)
					printf("  x %u y %u: %08x, background %08x\n", x, y, v, back);
				continue;
			}
			in++;
			for (n = 0; n < 3; n++) {
				double want = b[0] * channel(t[0].colour, n) + b[1] * channel(t[1].colour, n) +
					      b[2] * channel(t[2].colour, n);
				int e = (int)lround(fabs(channel(v, n) - want));

				if (e > err)
					err = e;
			}
			if (err > worst)
				worst = err;
			if (err <= 6)
				in_ok++;
			else if (shown++ < 6)
				printf("  x %u y %u: %08x inside\n", x, y, v);
		}
	printf("background: %u of %u right; triangle: %u of %u right (largest difference %d of 255)\n",
	       out_ok, out, in_ok, in, worst);
	printf("%u pixels at an edge not judged; %u untouched; %u changed right of the picture\n",
	       edge, untouched, pad);
	return in_ok != in || out_ok != out || pad;
}

int main(int argc, char **argv)
{
	static const struct corner flat[3] = {
		{ 120, 40, 0xffff8000 }, { 210, 270, 0xffff8000 }, { 30, 220, 0xffff8000 } };
	static const struct corner rgb[3] = {
		{ 120, 40, 0xffff0000 }, { 210, 270, 0xff00ff00 }, { 30, 220, 0xff0000ff } };
	const struct corner *t = NULL;
	const char *mode = argc > 1 ? argv[1] : "", *file = argc == 4 && !strcmp(argv[2], "-o") ? argv[3] : NULL;
	const u32 back = 0xff102040;
	u32 isp = 0x22200e80, a, i;
	int bad = 0, y;

	setvbuf(stdout, NULL, _IONBF, 0);
	if ((strcmp(mode, "start") && strcmp(mode, "clear") && strcmp(mode, "flat") && strcmp(mode, "tri")) ||
	    (argc != 2 && !file)) {
		fprintf(stderr, "usage: mbx3d start|clear|flat|tri [-o FILE]\n");
		return 2;
	}
	map_all();
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGHUP, on_signal);
	signal(SIGSEGV, on_signal);
	signal(SIGBUS, on_signal);
	signal(SIGPIPE, on_signal);
	if (clk_rd())
		die("the clock is already on: somebody else uses the chip");
	prepare();
	core_start();
	if (strcmp(mode, "start")) {
		if (!strcmp(mode, "flat"))
			t = flat;
		if (!strcmp(mode, "tri")) {
			t = rgb;
			isp |= 0x400000;	/* colours change between the corners */
		}
		frame(back, t, isp);
		bad |= check(back, t);
	}
	bad |= guard_check();
	chip_off();
	for (a = A_PB; a < NAREA; a++) {
		u32 used = 0;

		for (i = 0; i < area[a].pages; i++) {
			volatile u32 *p = at(a) + i * PG / 4;
			u32 k, some = 0;

			for (k = 0; k < PG / 4; k++)
				some |= p[k];
			used += some != 0;
		}
		printf("%s%s: %u of %u pages in use", a == A_PB ? "" : "; ", area[a].name, used, area[a].pages);
	}
	printf("\n");
	if (file && strcmp(mode, "start")) {
		FILE *f = fopen(file, "wb");

		for (y = 0; f && y < H; y++) {
			u32 line[W];

			for (i = 0; i < W; i++)
				line[i] = at(A_PIC)[y * STRIDE / 4 + i];
			fwrite(line, 4, W, f);
		}
		if (f)
			fclose(f);
	}
	printf("clock after: %08x\n%s\n", clk_rd(), bad ? "RESULT: NOT RIGHT" : "RESULT: OK");
	return bad;
}
