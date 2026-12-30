#include <openssl/aes.h>
#include <openssl/evp.h>
static uint32_t s_clk = 0x10, s_run = 0x3f, s_rng, a[0x800 / 4]; static int busy, rngw;
#define DIE(m) do { fprintf(stderr, "SIM: %s\n", m); _exit(9); } while (0)
static void map(void) {}
static uint32_t be_(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static void put(uint8_t *p, uint32_t w) { p[0] = w >> 24; p[1] = w >> 16; p[2] = w >> 8; p[3] = w; }
static uint32_t rd(int p, unsigned o) {
	if (p == P_CLK) { if (o != 0xf8) DIE("clock page"); return s_clk; }
	if (!(s_clk & 1)) DIE("unit read without clock");
	if (p == P_MISC) { if (o == 0x3d0) return s_run; if (o == 0x3d4) return s_rng | (++rngw > 20 ? 4 : 0); DIE("misc read"); }
	if (s_run & 0x20) return 0;
	if (o == 0x7e4) return busy ? (busy--, 0) : 1;
	if (busy) DIE("read while busy"); return a[o / 4]; }
static uint8_t rdb(int p, unsigned o) { if (p != P_MISC || o != 0x340) DIE("byte read"); return rand() >> 7; }
static void wr(int p, unsigned o, uint32_t v) {
	if (p == P_CLK) { if (o != 0xf8 || (v ^ s_clk) & ~1u) DIE("other clock bits"); s_clk = v; return; }
	if (!(s_clk & 1)) DIE("unit written without clock");
	if (p == P_MISC) { if (o == 0x3d0) { if ((v ^ s_run) & ~0x20u) DIE("other blocks"); s_run = v; } else if (o == 0x3d4) s_rng = v; else DIE("misc write"); return; }
	if (s_run & 0x20) DIE("AES written while held"); if (busy) DIE("written while busy");
	a[o / 4] = v; if (a[0x7e0 / 4] & 1 && o == 0x70c + 4 * (4 + (a[0x7e0 / 4] & 6))) busy = 5;
	if (o == 0x70c) { uint8_t k[32], i[16], r[16]; int n, bits = 128 + 32 * (a[0x7e0 / 4] & 6), dec = a[0x7e0 / 4] & 1; AES_KEY K;
		for (n = 0; n < 8; n++) put(k + 4 * n, a[0x710 / 4 + n]);
		for (n = 0; n < 4; n++) put(i + 4 * n, a[0x700 / 4 + (dec ? 3 - n : n)]);
		if (dec) { AES_set_decrypt_key(k, bits, &K); AES_decrypt(i, r, &K); } else { AES_set_encrypt_key(k, bits, &K); AES_encrypt(i, r, &K); }
		for (n = 0; n < 4; n++) a[0x730 / 4 + n] = be_(r + 4 * (dec ? 3 - n : n)); busy = 3; } }
/* the reference for whole buffers: libcrypto's own modes */
static void check(EVP_CIPHER *c, const uint8_t *k1, const uint8_t *k2, const uint8_t *iv, const void *in, const void *out) {
	uint8_t k[64], r[4096]; int l, n = EVP_CIPHER_get_key_length(c); EVP_CIPHER_CTX *x = EVP_CIPHER_CTX_new();
	memcpy(k, k1, k2 ? n / 2 : n); if (k2) memcpy(k + n / 2, k2, n / 2);
	EVP_EncryptInit_ex2(x, c, k, iv, NULL); EVP_EncryptUpdate(x, r, &l, in, 4096);
	printf("  libcrypto: %s\n", l == 4096 && !memcmp(r, out, 4096) ? "the same" : "DIFFERENT"); EVP_CIPHER_CTX_free(x); EVP_CIPHER_free(c); }
