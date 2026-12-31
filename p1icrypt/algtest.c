/* SPDX-License-Identifier: GPL-2.0 */
/*
 * AES through the kernel (AF_ALG socket), as any program can use it: published examples, then the speed for
 * several sizes. algtest [DRIVER-SUFFIX], such as "pnx4008" for ecb-aes-pnx4008; without it the kernel chooses.
 *
 *   arm-linux-gnueabi-gcc -O2 -Wall -static -o algtest algtest.c
 */
#include <errno.h>
#include <linux/if_alg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#ifndef SOL_ALG
#define SOL_ALG 279
#endif

static double now(clockid_t c) { struct timespec t; clock_gettime(c, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static int op_open(const char *mode, const char *drv, const uint8_t *key, int klen)
{
	struct sockaddr_alg sa = { .salg_family = AF_ALG, .salg_type = "skcipher" };
	int s = socket(AF_ALG, SOCK_SEQPACKET, 0), o;

	snprintf((char *)sa.salg_name, sizeof(sa.salg_name), drv ? "%s-aes-%s" : "%s(aes)", mode, drv);
	if (s < 0 || bind(s, (struct sockaddr *)&sa, sizeof(sa)) || setsockopt(s, SOL_ALG, ALG_SET_KEY, key, klen) ||
	    (o = accept(s, NULL, 0)) < 0) {
		printf("%s: %s\n", sa.salg_name, strerror(errno));
		return -1;
	}
	close(s);
	return o;
}

static int run(int o, int dec, const uint8_t *iv, const void *in, void *out, int n)
{
	char c[CMSG_SPACE(4) + CMSG_SPACE(4 + 16)] = { 0 };
	struct iovec v = { (void *)in, n };
	struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = c, .msg_controllen = iv ? sizeof(c) : CMSG_SPACE(4) };
	struct cmsghdr *h = CMSG_FIRSTHDR(&m);
	int got = 0, r;

	h->cmsg_level = SOL_ALG; h->cmsg_type = ALG_SET_OP; h->cmsg_len = CMSG_LEN(4);
	*(uint32_t *)CMSG_DATA(h) = dec ? ALG_OP_DECRYPT : ALG_OP_ENCRYPT;
	if (iv) {
		struct af_alg_iv *a;

		h = CMSG_NXTHDR(&m, h);
		h->cmsg_level = SOL_ALG; h->cmsg_type = ALG_SET_IV; h->cmsg_len = CMSG_LEN(4 + 16);
		a = (void *)CMSG_DATA(h); a->ivlen = 16; memcpy(a->iv, iv, 16);
	}
	if (sendmsg(o, &m, 0) != n) return -1;
	for (; got < n; got += r)
		if ((r = read(o, (char *)out + got, n - got)) <= 0) return -1;
	return 0;
}

int main(int c, char **v)
{
	/* NIST SP 800-38A: the same key and text for all; first and last 4 bytes of each result */
	static const uint8_t key[16] = { 0x2b,0x7e,0x15,0x16,0x28,0xae,0xd2,0xa6,0xab,0xf7,0x15,0x88,0x09,0xcf,0x4f,0x3c };
	static const uint8_t txt[64] = {
		0x6b,0xc1,0xbe,0xe2,0x2e,0x40,0x9f,0x96,0xe9,0x3d,0x7e,0x11,0x73,0x93,0x17,0x2a,0xae,0x2d,0x8a,0x57,0x1e,0x03,0xac,0x9c,0x9e,0xb7,0x6f,0xac,0x45,0xaf,0x8e,0x51,
		0x30,0xc8,0x1c,0x46,0xa3,0x5c,0xe4,0x11,0xe5,0xfb,0xc1,0x19,0x1a,0x0a,0x52,0xef,0xf6,0x9f,0x24,0x45,0xdf,0x4f,0x9b,0x17,0xad,0x2b,0x41,0x7b,0xe6,0x6c,0x37,0x10 };
	static const struct { const char *mode; uint8_t iv[16], first[4], last[4]; } t[3] = {
		{ "ecb", { 0 }, { 0x3a,0xd7,0x7b,0xb4 }, { 0x04,0x72,0x5d,0xd4 } },
		{ "cbc", { 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15 }, { 0x76,0x49,0xab,0xac }, { 0x75,0x86,0xe1,0xa7 } },
		{ "ctr", { 0xf0,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9,0xfa,0xfb,0xfc,0xfd,0xfe,0xff }, { 0x87,0x4d,0x61,0x91 }, { 0xf3,0x00,0x9c,0xee } } };
	static const int size[] = { 16, 256, 1024, 4096, 16384, 65536 };
	static uint8_t a[65536], b[65536], z[65536], k32[32] = { 1, 2, 3 };
	const char *drv = c > 1 ? v[1] : NULL;
	int i, j, d, o, bad = 0;

	for (i = 0; i < (int)sizeof(a); i++) a[i] = i * 31 >> 3;
	for (i = 0; i < 3; i++) {
		const uint8_t *iv = i ? t[i].iv : NULL;
		int ok;

		if ((o = op_open(t[i].mode, drv, key, 16)) < 0) return 1;
		ok = !run(o, 0, iv, txt, b, 64) && !memcmp(b, t[i].first, 4) && !memcmp(b + 60, t[i].last, 4);
		ok = ok && !run(o, 1, iv, b, z, 64) && !memcmp(z, txt, 64);
		close(o);
		if ((o = op_open(t[i].mode, drv, k32, 32)) < 0) return 1;
		for (j = 0; j < 40 && ok; j++) {	/* there and back with odd sizes and places */
			int n = i == 2 ? 1 + j * 997 % 20000 : 16 * (1 + j * 61 % 1250);

			ok = !run(o, 0, iv, a + j, b + 3 * j, n) && !run(o, 1, iv, b + 3 * j, z, n) && !memcmp(z, a + j, n);
		}
		printf("%s: %s\n", t[i].mode, ok ? "right" : "WRONG"); bad += !ok;
		for (d = 0; d < (i == 1 ? 2 : 1) && ok; d++) {
			printf("  256 bits %s, MB/s:", d ? "decrypt" : "encrypt");
			for (j = 0; j < 6; j++) {
				double t0 = now(CLOCK_MONOTONIC), e; int n = 0;

				do { if (run(o, d, iv, a, b, size[j])) return 1; n++; } while ((e = now(CLOCK_MONOTONIC) - t0) < 0.3);
				printf("  %d: %.2f", size[j], (double)n * size[j] / e / 1e6);
			}
			printf("\n");
		}
		close(o);
	}
	return bad;
}
