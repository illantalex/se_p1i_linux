/*
 * Whole buffers through the AES part, the way disk encryption (XTS) and others (CTR, CBC) use it.
 * Everything is measured on 4 KB pieces in normal memory.
 */
#ifdef SIM
static void in4(const uint32_t *w) { int i; for (i = 0; i < 4; i++) wr(P_AES, 0x700 + 4 * i, w[i]); }
static void out4(uint32_t *w) { int i; for (i = 0; i < 4; i++) w[i] = rd(P_AES, 0x730 + 4 * i); }
#else	/* four registers in one instruction */
static inline void in4(const uint32_t *w)
{
	register uint32_t a asm("r4") = w[0], b asm("r5") = w[1], c asm("r6") = w[2], d asm("r7") = w[3];
	asm volatile("stmia %0, {%1, %2, %3, %4}" :: "r"(page[P_AES] + 0x700), "r"(a), "r"(b), "r"(c), "r"(d) : "memory");
}
static inline void out4(uint32_t *w)
{
	register uint32_t a asm("r4"), b asm("r5"), c asm("r6"), d asm("r7");
	asm volatile("ldmia %4, {%0, %1, %2, %3}" : "=r"(a), "=r"(b), "=r"(c), "=r"(d) : "r"(page[P_AES] + 0x730) : "memory");
	w[0] = a; w[1] = b; w[2] = c; w[3] = d;
}
#endif
static inline void done(void) { while (!(rd(P_AES, 0x7e4) & 1)) ; }
static inline uint32_t sw(uint32_t x)		/* ARMv5 has no instruction for it */
{
	uint32_t t = x ^ (x >> 16 | x << 16);

	return (x >> 8 | x << 24) ^ ((t & ~0x00ff0000u) >> 8);
}

/* the words are little-endian in memory, big-endian for the unit; dec: words in reverse order */
static void ecb(const uint32_t *s, uint32_t *d, int n, int dec)
{
	uint32_t w[4]; int f = dec ? 3 : 0;

	for (; n; n--, s += 4, d += 4) {
		w[0 ^ f] = sw(s[0]); w[1 ^ f] = sw(s[1]); w[2 ^ f] = sw(s[2]); w[3 ^ f] = sw(s[3]);
		in4(w); done(); out4(w);
		d[0] = sw(w[0 ^ f]); d[1] = sw(w[1 ^ f]); d[2] = sw(w[2 ^ f]); d[3] = sw(w[3 ^ f]);
	}
}
/* t: the encrypted sector number, as it lies in memory */
static void xts(const uint32_t *s, uint32_t *d, int n, int dec, const uint32_t *tw)
{
	uint32_t t0 = tw[0], t1 = tw[1], t2 = tw[2], t3 = tw[3], w[4], c; int f = dec ? 3 : 0;

	for (; n; n--, s += 4, d += 4) {
		w[0 ^ f] = sw(s[0] ^ t0); w[1 ^ f] = sw(s[1] ^ t1); w[2 ^ f] = sw(s[2] ^ t2); w[3 ^ f] = sw(s[3] ^ t3);
		in4(w); done(); out4(w);
		d[0] = sw(w[0 ^ f]) ^ t0; d[1] = sw(w[1 ^ f]) ^ t1; d[2] = sw(w[2 ^ f]) ^ t2; d[3] = sw(w[3 ^ f]) ^ t3;
		c = (int32_t)t3 >> 31 & 0x87;
		t3 = t3 << 1 | t2 >> 31; t2 = t2 << 1 | t1 >> 31; t1 = t1 << 1 | t0 >> 31; t0 = t0 << 1 ^ c;
	}
}
static void ctr(const uint32_t *s, uint32_t *d, int n, uint32_t *iv)
{
	uint32_t w[4];

	for (; n; n--, s += 4, d += 4) {
		in4(iv); if (!++iv[3] && !++iv[2] && !++iv[1]) iv[0]++;
		done(); out4(w);
		d[0] = s[0] ^ sw(w[0]); d[1] = s[1] ^ sw(w[1]); d[2] = s[2] ^ sw(w[2]); d[3] = s[3] ^ sw(w[3]);
	}
}

static uint32_t sum(const void *p, int n) { const uint8_t *b = p; uint32_t h = 2166136261u; while (n--) h = (h ^ *b++) * 16777619u; return h; }

static int modes(void)
{
	static uint32_t a[1024], b[1024], z[1024], iv[4], tw[4];
	uint8_t key[64]; double t; int i, k, n = 256, r;
#define RUN(name, x) do { r = 0; t = now(); do { for (i = 0; i < 16; i++) { x; } r += 16; } while (now() - t < 0.7); \
	t = now() - t; printf("  %-14s %6.2f MB/s  %08x\n", name, r * 4096 / t / 1e6, sum(b, 4096)); } while (0)

	for (i = 0; i < 1024; i++) a[i] = i * 2654435761u;
	for (i = 0; i < 64; i++) key[i] = i * 7 + 1;
	for (k = 16; k <= 32; k += 16) {
		printf("AES-%d, 4 KB pieces, checksum of the last\n", k * 8);
		setkey(key, k, 0, 0); RUN("ecb encrypt", ecb(a, b, n, 0));
		RUN("ctr", (iv[0] = 1, iv[1] = 2, iv[2] = 3, iv[3] = 0xfffffff0u, ctr(a, b, n, iv)));
#ifdef SIM
		check(EVP_CIPHER_fetch(NULL, k == 16 ? "AES-128-CTR" : "AES-256-CTR", NULL), key, NULL, (uint8_t[16]){ 0,0,0,1,0,0,0,2,0,0,0,3,255,255,255,240 }, a, b);
#endif
		/* one sector as the kernel does it: number with the second key, then the data with the first */
		RUN("xts encrypt", ({ uint32_t s[4] = { i + 1 }; setkey(key + k, k, 0, 0); ecb(s, tw, 1, 0); setkey(key, k, 0, 0); xts(a, b, n, 0, tw); }));
#ifdef SIM
		check(EVP_CIPHER_fetch(NULL, k == 16 ? "AES-128-XTS" : "AES-256-XTS", NULL), key, key + k, (uint8_t[16]){ 16 }, a, b);
#endif
		memcpy(z, b, 4096);
		RUN("xts decrypt", ({ uint32_t s[4] = { 16 }; setkey(key + k, k, 0, 0); ecb(s, tw, 1, 0); setkey(key, k, 1, 8); xts(z, b, n, 1, tw); }));
		printf("  back to the original: %s\n", memcmp(a, b, 4096) ? "NO" : "yes");
	}
	for (k = 16; k <= 32; k += 8) {		/* many key changes, each followed by data at once */
		int bad = 0;

		for (i = 0; i < 3000; i++) {
			key[0] = i; key[k - 1] = i >> 8;
			setkey(key, k, 0, 0); ecb(a + i % 1000, z, 4, 0);
			setkey(key, k, 1, 8); ecb(z, b, 4, 1);
			bad += !!memcmp(a + i % 1000, b, 64);
		}
		printf("AES-%d, 3000 keys, there and back: %d wrong\n", k * 8, bad);
	}
	return 0;
}
