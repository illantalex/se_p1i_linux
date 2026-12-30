/* SPDX-License-Identifier: GPL-2.0 */
/*
 * First test of the PNX4008's crypto unit (Discretix) from user space: AES single blocks against
 * FIPS-197, speed, random bytes. The unit has no memory access of its own; everything goes through
 * its registers. Without an option it only reads the clock register.
 *
 *   arm-linux-gnueabi-gcc -O2 -Wall -static -o p1icrypt p1icrypt.c
 *   gcc -DSIM -O1 -g -fsanitize=address,undefined -o sim p1icrypt.c -lcrypto	(PC, simulated unit)
 *   p1icrypt aes | speed | modes | rng | dump FILE BYTES SPACING
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define CLK	0x40004000u	/* +0xf8 bit 0: the unit's clock */
#define MISC	0x400d2000u	/* +0x3d0: bit 5 set = AES held; +0x3d4, +0x340: random numbers */
#define AES	0x400d5000u

enum { P_CLK, P_MISC, P_AES, NPAGES };

#ifdef SIM
#include "sim.h"
#else
static const uint32_t phys[NPAGES] = { CLK, MISC, AES };
static volatile uint8_t *page[NPAGES];
static inline uint32_t rd(int p, unsigned o) { return *(volatile uint32_t *)(page[p] + o); }
static inline void wr(int p, unsigned o, uint32_t v) { *(volatile uint32_t *)(page[p] + o) = v; }
static inline uint8_t rdb(int p, unsigned o) { return page[p][o]; }
static void map(void)
{
	int fd = open("/dev/mem", O_RDWR | O_SYNC), i;

	for (i = 0; i < NPAGES; i++) {
		page[i] = fd < 0 ? MAP_FAILED : mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, phys[i]);
		if (page[i] == MAP_FAILED) { perror("/dev/mem"); exit(1); }
	}
}
#endif

static uint32_t old_clk, old_run;
static int on;

static void off(void)
{
	if (on == 2) wr(P_MISC, 0x3d0, old_run);
	if (on) wr(P_CLK, 0xf8, old_clk);
	if (on) printf("restored: clock %08x\n", rd(P_CLK, 0xf8));
	on = 0;
}
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static int ready(void)
{
	int i;

	for (i = 0; i < 100000; i++) if (rd(P_AES, 0x7e4) & 1) return i;
	printf("AES does not become ready, status %08x\n", rd(P_AES, 0x7e4));
	exit(2);
}
static uint32_t be(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint32_t le(const uint8_t *p) { return (uint32_t)p[3] << 24 | p[2] << 16 | p[1] << 8 | p[0]; }

/* order: bit 0 key bytes little-endian, bit 1 key words reversed; bit 2, 3 the same for the data */
static void setkey(const uint8_t *k, int len, int dec, int order)
{
	int i, n = len / 4;

	ready();
	wr(P_AES, 0x7e0, dec | (n / 2 - 2) << 1);
	ready();
	for (i = 0; i < n; i++) {
		const uint8_t *w = k + 4 * (order & 2 ? n - 1 - i : i);
		wr(P_AES, 0x710 + 4 * i, order & 1 ? le(w) : be(w));
	}
	ready();	/* for decryption the unit works out the last round's key first */
}
static int block(const uint8_t *in, uint32_t *out, int order)
{
	int i, n;

	ready();
	for (i = 0; i < 4; i++) {
		const uint8_t *w = in + 4 * (order & 8 ? 3 - i : i);
		wr(P_AES, 0x700 + 4 * i, order & 4 ? le(w) : be(w));
	}
	n = ready();
	for (i = 0; i < 4; i++) out[i] = rd(P_AES, 0x730 + 4 * i);
	return n;
}
static int same(const uint32_t *o, const uint8_t *want, int order)
{
	int i;

	for (i = 0; i < 4; i++) {
		const uint8_t *w = want + 4 * (order & 8 ? 3 - i : i);
		if (o[i] != (order & 4 ? le(w) : be(w))) return 0;
	}
	return 1;
}

#include "modes.h"

int main(int c, char **v)
{
	static const uint8_t pt[16] = { 0,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff };
	static const uint8_t ct[3][16] = {
		{ 0x69,0xc4,0xe0,0xd8,0x6a,0x7b,0x04,0x30,0xd8,0xcd,0xb7,0x80,0x70,0xb4,0xc5,0x5a },
		{ 0xdd,0xa9,0x7c,0xa4,0x86,0x4c,0xdf,0xe0,0x6e,0xaf,0x70,0xa0,0xec,0x0d,0x71,0x91 },
		{ 0x8e,0xa2,0xb7,0xca,0x51,0x67,0x45,0xbf,0xea,0xfc,0x49,0x90,0x4b,0x49,0x60,0x89 } };
	uint8_t key[32];
	uint32_t o[4];
	int i, k, d, order, best[2] = { -1, -1 }, bad = 0;

	setvbuf(stdout, NULL, _IOLBF, 0);
	for (i = 0; i < 32; i++) key[i] = i;
	map();
	atexit(off);
	old_clk = rd(P_CLK, 0xf8);
	printf("clock register %08x\n", old_clk);
	if (c < 2) { printf("only looked; use: p1icrypt aes|speed|modes|rng|dump FILE BYTES SPACING\n"); return 0; }
	on = 1; wr(P_CLK, 0xf8, old_clk | 1); usleep(1000);
	old_run = rd(P_MISC, 0x3d0);
	printf("clock on: %08x, hold register %08x\n", rd(P_CLK, 0xf8), old_run);
	on = 2;
	if (!strcmp(v[1], "dump") && c == 5) {		/* dump FILE BYTES SPACING */
		int n = atoi(v[3]), sp = atoi(v[4]); uint8_t *b = malloc(n); FILE *f = fopen(v[2], "wb");

		wr(P_MISC, 0x3d4, 1); wr(P_MISC, 0x3d4, 1);
		for (i = 0; i < 100000 && !(rd(P_MISC, 0x3d4) & 4); i++);
		if (i == 100000) return 2;
		double t = now();
		for (i = 0; i < n; i++) { for (k = 0; k < sp; k++) rd(P_MISC, 0x3d4); b[i] = rdb(P_MISC, 0x340); }
		t = now() - t;
		wr(P_MISC, 0x3d4, rd(P_MISC, 0x3d4) & ~3);
		fwrite(b, 1, n, f); fclose(f); free(b);
		printf("%d bytes, %d reads between: %.2f MB/s\n", n, sp, n / t / 1e6);
		return 0;
	}
	if (!strcmp(v[1], "rng")) {
		uint8_t b[256]; int ones = 0, eq = 0;

		wr(P_MISC, 0x3d4, 1); wr(P_MISC, 0x3d4, 1);
		for (i = 0; i < 100000 && !(rd(P_MISC, 0x3d4) & 4); i++);
		printf("random numbers: ready after %d reads, status %08x\n", i, rd(P_MISC, 0x3d4));
		if (i == 100000) return 2;
		double t = now();
		for (i = 0; i < 256; i++) { for (k = 0; k < 4; k++) rd(P_MISC, 0x3d4); b[i] = rdb(P_MISC, 0x340); }
		t = now() - t;
		wr(P_MISC, 0x3d4, rd(P_MISC, 0x3d4) & ~3);
		for (i = 0; i < 256; i++) { ones += __builtin_popcount(b[i]); eq += i && b[i] == b[i - 1]; }
		printf("256 bytes in %.0f us, %d of 2048 bits set, %d bytes equal to the one before\n", t * 1e6, ones, eq);
		for (i = 0; i < 32; i++) printf("%02x%s", b[i], i == 31 ? "\n" : " ");
		return 0;
	}
	wr(P_MISC, 0x3d0, old_run & ~0x20u);
	printf("AES released: %08x, status %08x\n", rd(P_MISC, 0x3d0), rd(P_AES, 0x7e4));
	if (!strcmp(v[1], "modes")) return modes();
	for (d = 0; d < 2; d++) {
		for (order = 0; order < 16; order++) {
			setkey(key, 16, d, order);
			block(d ? ct[0] : pt, o, order);
			if (same(o, d ? pt : ct[0], order)) { printf("%s: right with order %d\n", d ? "decrypt" : "encrypt", order); if (best[d] < 0) best[d] = order; }
		}
		if (best[d] < 0) printf("%s: no order gives the right answer; last %08x %08x %08x %08x\n", d ? "decrypt" : "encrypt", o[0], o[1], o[2], o[3]);
	}
	if (best[0] < 0) return 3;
	for (d = 0; d < 2; d++) for (k = 0; k < 3 && best[d] >= 0; k++) {
		setkey(key, 16 + 8 * k, d, best[d]);
		i = block(d ? ct[k] : pt, o, best[d]);
		int ok = same(o, d ? pt : ct[k], best[d]);
		bad += !ok;
		printf("AES-%d %s: %s, %d waiting reads\n", 128 + 64 * k, d ? "decrypt" : "encrypt", ok ? "right" : "WRONG", i);
	}
	if (!strcmp(v[1], "speed")) for (k = 0; k < 3; k += 2) {
		int n = 65536, w; double t;		/* 1 MB */

		setkey(key, 16 + 8 * k, 0, best[0]);
		for (i = 0; i < 4; i++) o[i] = be(pt + 4 * i);
		t = now();
		for (i = 0; i < n; i++) {
			wr(P_AES, 0x700, o[0]); wr(P_AES, 0x704, o[1]); wr(P_AES, 0x708, o[2]); wr(P_AES, 0x70c, o[3]);
			for (w = 0; !(rd(P_AES, 0x7e4) & 1); w++) if (w > 100000) { printf("stuck at block %d\n", i); return 2; }
			o[0] = rd(P_AES, 0x730); o[1] = rd(P_AES, 0x734); o[2] = rd(P_AES, 0x738); o[3] = rd(P_AES, 0x73c);
		}
		t = now() - t;
		printf("AES-%d: %.2f MB/s, %.2f us for a block; chained result %08x %08x %08x %08x\n", 128 + 64 * k, n * 16 / t / 1e6, t / n * 1e6, o[0], o[1], o[2], o[3]);
	}
	return bad ? 3 : 0;
}
