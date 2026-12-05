// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * bgwtool -- talk to the Philips BGW200 WLAN module of the Sony Ericsson P1i over SPI1, from
 * user space through /dev/mem (WLAN bring-up: boot, Init, scan, connect experiments).
 *
 * Wiring (schematic BCT1E2): SPI1_CLK, SPI1_DATIO -> MOSI, SPI1_DATIN <- MISO, WLAN_CS# =
 * GPO_02 (active low), WLAN_IRQ = GPI_04, power WLAN_POW = STMPE801 line 3 (switched with
 * gpioset; "bgwtool on" does it).
 *
 * SPI1 as Symbian's spiextension.dll sets it up: SPI_CTRL (0x400040C4) bit 0 clock, bit 1 pins
 * as SPI; SPI_GLOBAL enable with a block reset pulse; SPI_CON unidirectional (bit 23), mode 3,
 * FIFO threshold (bit 14), 8-bit frames, master, RATE; bit 15 = transmit. SPI_FRM = number of
 * frames, SPI_STAT bit 0 = FIFO empty, bit 2 = FIFO full, SPI_DAT 16-bit.
 *
 * The module's host registers (WifiPhilipsSa2443Spi.pdd): read = send [reg << 2, 0], then
 * receive 2 bytes, big-endian; write = send [0x80 | reg << 2, value & 0xff]; register 3 (the
 * length of the next bulk transfer) takes a 16-bit value in 2 more bytes, and the module then
 * takes that many bytes as data (reading register 3 shifts the stream: never done). The
 * module does not resynchronise on WLAN_CS#, so every byte must be accounted for; after a
 * clean power-up register 0 reads 0x00f0 and register 0x11 0x0024.
 *
 * Booting (both image files start with their length as a 32-bit word, not sent):
 *   1. boot.bin: register 3 = length, the data, register 0x0d = 4 -> register 0x11 = 0x26;
 *   2. firmware.bin: blocks of up to 0x8000 bytes (register 3, data), register 0x17 counts the
 *      blocks received -> register 0x11 = 0x42; register 5 = 1 -> register 15 nonzero when
 *      the firmware runs (Symbian waits for register 0x11 to read the same twice, not a value).
 *   3. RunFirmware (register 1 = 0xf0, register 5 = 1; event 5 = ready), then Init (MAC).
 *
 * After that the firmware takes messages with a 13-byte header (see msg_header()) and answers
 * them; Init, MIB reads and writes, scan, connect, data frames and keys are implemented here.
 * WPA2-PSK runs on the host ("wpa"), as Symbian's SecEngine does it; tested against hostapd.
 * The WLAN module is 802.11b only: access points without b rates are invisible to it.
 *
 *   bgwtool on | off                   power (STMPE line 3) on or off
 *   bgwtool rreg REG                   read a host register
 *   bgwtool wreg REG VALUE             write a host register
 *   bgwtool regs [N]                   read registers 0..N-1 (default 32)
 *   bgwtool wait REG VALUE [MS]        poll a register until it reads VALUE
 *   bgwtool bulk FILE                  download 1 data (boot.bin)
 *   bgwtool fw FILE                    download 2 data (firmware.bin), in blocks
 *   bgwtool run [MS]                   RunFirmware, then poll
 *   bgwtool init [MAC [MS]]            the Init message
 *   bgwtool getmib ID | mibs FROM TO   read MIBs
 *   bgwtool scan [MODE [MIN MAX [TYPE [SSID]]]]   scan (mode 1 active), decoded list
 *   bgwtool connect BSSID CH SSID [rsn|none] [MS] join and associate
 *   bgwtool wpa BSSID CH SSID [SECONDS] connect + WPA2-PSK handshake (passphrase in BGW_PSK),
 *                                      install the keys, list the frames received
 *   bgwtool poll [MS] | send HEX...    handle interrupts / send a raw message
 *   bgwtool raw N [BYTE...]            send BYTEs, then receive N (debugging)
 *   bgwtool selftest                   crypto known-answer tests (no hardware needed)
 * Environment: BGW_RATE (SPI RATE, default 0x7f), BGW_MODE (SPI mode, default 3), BGW_CS
 * (hold WLAN_CS# at 0 or 1), BGW_KEEPCS, BGW_DEBUG, BGW_QUIET (no message dumps), BGW_TXSTAT,
 * BGW_FRAMEDUMP; experiments: BGW_INIT_SET / BGW_MSG_SET="OFFSET=VALUE,..." (byte overrides),
 * BGW_PRE_MIBS="ID=VALUE[:LEN],..." (MIBs set before "wpa" connects).
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define SPI1_PHYS	0x20088000
#define SYSCON_PHYS	0x40004000
#define GPIO_PHYS	0x40028000

#define SPI_GLOBAL	0x00
#define SPI_CON		0x04
#define SPI_FRM		0x08
#define SPI_IER		0x0C
#define SPI_STAT	0x10
#define SPI_DAT		0x14
#define SPI_CTRL	0xC4	/* in SYSCON */
#define P3_INP_STATE	0x00	/* in the GPIO block */
#define P3_OUTP_SET	0x04
#define P3_OUTP_CLR	0x08

#define CON_UNIDIR	(1u << 23)
#define CON_MODE3	(3u << 16)
#define CON_TX		(1u << 15)
#define CON_THR		(1u << 14)
#define CON_SHIFT_OFF	(1u << 13)	/* receive: don't shift data out */
#define CON_8BIT	(7u << 9)
#define CON_MASTER	(1u << 7)
#define STAT_BE		(1u << 0)
#define STAT_BF		(1u << 2)
#define STAT_EOT	(1u << 7)
#define STAT_INTCLR	(1u << 8)
#define IER_EOT		(1u << 1)	/* as Symbian sets it; the interrupt itself stays masked */
#define CS		(1u << 2)	/* GPO_02 */
#define IRQ		(1u << 4)	/* GPI_04 */

static volatile uint8_t *spi, *syscon, *gpio;
static unsigned int rate = 0x7f;

static uint32_t rd(volatile uint8_t *b, unsigned int o) { return *(volatile uint32_t *)(b + o); }
static void wr(volatile uint8_t *b, unsigned int o, uint32_t v) { *(volatile uint32_t *)(b + o) = v; }

static volatile uint8_t *map(int fd, off_t phys)
{
	void *p = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, phys);

	if (p == MAP_FAILED) {
		perror("mmap");
		exit(1);
	}
	return p;
}

/*
 * The module counts every SPI1_CLK edge, also with WLAN_CS# high, and does not resynchronise
 * on chip select: switching the pins between SPI and GPIO (SPI_CTRL bit 1) adds a clock edge
 * and shifts everything after it by one bit, until the module is powered off. So the pins stay
 * SPI pins once set up, and the block is only reset the first time.
 */
static void spi_on(void)
{
	if ((rd(syscon, SPI_CTRL) & 3) != 3) {
		wr(syscon, SPI_CTRL, 3);
		*(volatile uint8_t *)(spi + SPI_GLOBAL) = 1;
		*(volatile uint8_t *)(spi + SPI_GLOBAL) = 3;
		*(volatile uint8_t *)(spi + SPI_GLOBAL) = 1;
	}
	wr(spi, SPI_CON, CON_UNIDIR | (getenv("BGW_MODE") ? (unsigned int)atoi(getenv("BGW_MODE")) << 16 : CON_MODE3) | CON_THR | CON_8BIT | CON_MASTER | (rate & 0x7f));
}

static int cs_level = -1;	/* debug: BGW_CS=0/1 holds WLAN_CS# at that level */

static void cs(int on)
{
	if (cs_level >= 0)
		on = !cs_level;
	wr(gpio, on ? P3_OUTP_CLR : P3_OUTP_SET, CS);
}

static int wait_stat(uint32_t mask, int set)
{
	int n;

	for (n = 0; n < 1000000; n++)
		if (!!(rd(spi, SPI_STAT) & mask) == set)
			return 0;
	fprintf(stderr, "SPI timeout waiting for STAT %x %s (STAT %08x CON %08x FRM %08x)\n", mask,
		set ? "set" : "clear", rd(spi, SPI_STAT), rd(spi, SPI_CON), rd(spi, SPI_FRM));
	return -1;
}

static void stat_clear(void)
{
	*(volatile uint16_t *)(spi + SPI_STAT) |= STAT_INTCLR;
}

/*
 * One transfer per chip select cycle, as spiextension.dll does: status cleared, direction set
 * (receive with shifting out off), WLAN_CS# low, frame count, data (a receive is started by a
 * dummy read of SPI_DAT), end of transfer (STAT bit 7), WLAN_CS# high, status cleared.
 */
static int keep_cs;

static void spi_tx(const uint8_t *b, int n)
{
	int i;

	stat_clear();
	wr(spi, SPI_CON, (rd(spi, SPI_CON) | CON_TX) & ~CON_SHIFT_OFF);
	wr(spi, SPI_IER, IER_EOT);
	cs(1);
	*(volatile uint16_t *)(spi + SPI_FRM) = n;
	for (i = 0; i < n; i++) {
		wait_stat(STAT_BF, 0);
		*(volatile uint16_t *)(spi + SPI_DAT) = b[i];
	}
	wait_stat(STAT_EOT, 1);
	if (!keep_cs)
		cs(0);
	stat_clear();
}

static void spi_rx(uint8_t *b, int n)
{
	int i;

	stat_clear();
	wr(spi, SPI_CON, (rd(spi, SPI_CON) & ~CON_TX) | CON_SHIFT_OFF);
	wr(spi, SPI_IER, IER_EOT);
	cs(1);
	*(volatile uint16_t *)(spi + SPI_FRM) = n;
	(void)*(volatile uint16_t *)(spi + SPI_DAT);
	for (i = 0; i < n; i++) {
		if (wait_stat(STAT_BE, 0))
			break;
		b[i] = *(volatile uint16_t *)(spi + SPI_DAT);
	}
	wait_stat(STAT_EOT, 1);
	cs(0);
	stat_clear();
}

static unsigned int rreg(unsigned int reg)
{
	uint8_t c[2] = { (reg << 2) & 0xfc, 0 }, v[2] = { 0, 0 };

	spi_tx(c, 2);
	spi_rx(v, 2);
	if (getenv("BGW_DEBUG"))
		fprintf(stderr, "rreg %02x: %02x %02x\n", reg, v[0], v[1]);
	return v[0] << 8 | v[1];
}

static void wreg(unsigned int reg, unsigned int val)
{
	uint8_t c[4] = { 0x80 | ((reg << 2) & 0x7c), reg == 3 ? 0 : val & 0xff,
			 val >> 8, val & 0xff };

	spi_tx(c, 2);
	if (reg == 3)
		spi_tx(c + 2, 2);
}

static long ms_now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void hexdump(const char *what, const uint8_t *b, int n)
{
	int i;

	int last = n;

	while (last > 0 && !b[last - 1])
		last--;
	printf("%s (%d bytes, zeros from %d):", what, n, last);
	for (i = 0; i < last; i++)
		printf("%s%02x", i % 16 ? " " : "\n  ", b[i]);
	printf("\n");
}

/* a message to the firmware: register 3 = length, then the bytes */
static void send_msg(const uint8_t *b, int n)
{
	int i;

	wreg(3, n);
	for (i = 0; i < n; i += 64)
		spi_tx(b + i, n - i < 64 ? n - i : 64);
}

/* the 13-byte header: class, 10 zero bytes, subcommand, 5 (WifiPhilipsSa2443Spi f84278c4) */
static int msg_header(uint8_t *b, int cls, int sub, int last)
{
	memset(b, 0, 13);
	b[0] = cls;
	b[11] = sub;
	b[12] = last;
	return 13;
}

/*
 * One pass of the PDD's interrupt handler (f842bcf0): register 1 = cause; bit 0 = event code
 * in register 15 (codes 5, 9 and 17 acknowledged as the PDD does), bit 1 = transmit done
 * (register 16), bit 3 = register 18, bit 2 = a message: register 4 = its length, then the
 * bytes are clocked in (first byte = type: 12 data frame, 17/18 command answers).
 */
static uint8_t msg[8192];
static unsigned int msg_len, tx_count, last_state;

static int poll_once(void)
{
	unsigned int cause = rreg(1) & 0x0f, v;	/* bits 4-7: the enables written by "run" */
	uint8_t *buf = msg;

	if (!cause)
		return 0;
	printf("%ld ms: cause 0x%x IRQ %d\n", ms_now() % 100000, cause, !!(rd(gpio, P3_INP_STATE) & IRQ));
	if (cause & 1) {
		v = rreg(15) & 0xff;
		printf("  event %u\n", v);
		if (v == 5)
			wreg(0x0d, 0xaa);
		else if (v == 9)
			wreg(5, 4);
		else if (v == 17)
			wreg(5, 1);
	}
	if (cause & 2) {
		v = rreg(16);
		tx_count++;
		if (!getenv("BGW_QUIET") || getenv("BGW_TXSTAT"))
			printf("  transmit done, reg 16 = 0x%04x\n", v);
	}
	if (cause & 8) {
		last_state = rreg(18);
		printf("  reg 18 = 0x%04x\n", last_state);
	}
	if (cause & 4) {
		v = rreg(4);
		if (v > sizeof(msg))
			printf("  message of %u bytes: too long\n", v);
		else if (v) {
			spi_rx(buf, 1);
			if (v > 1)
				spi_rx(buf + 1, v - 1);
			msg_len = v;
			if (!getenv("BGW_QUIET"))
				hexdump("  message", buf, v);
		}
	}
	return 1;
}

/* poll for MS milliseconds, or until a message of type UNTIL (if >= 0) came */
static int poll_until(int ms, int until)
{
	long end = ms_now() + ms;

	msg_len = 0;
	while (ms_now() < end) {
		if (!poll_once())
			usleep(1000);
		else if (until >= 0 && msg_len && msg[0] == until)
			return 0;
	}
	return -1;
}

static void poll_for(int ms)
{
	poll_until(ms, -1);
}

static int parse_mac(const char *s, uint8_t *m)
{
	return sscanf(s, "%hhx:%hhx:%hhx:%hhx:%hhx:%hhx", &m[0], &m[1], &m[2], &m[3], &m[4],
		      &m[5]) != 6;
}

/* overrides for experiments: BGW_MSG_SET="OFFSET=VALUE,..." */
static void msg_set(uint8_t *b, unsigned int n)
{
	char *e, *t;

	if (!getenv("BGW_MSG_SET"))
		return;
	e = strdup(getenv("BGW_MSG_SET"));
	for (t = strtok(e, ","); t; t = strtok(NULL, ",")) {
		unsigned int o = strtoul(t, &t, 0);

		if (*t == '=' && o < n)
			b[o] = strtoul(t + 1, NULL, 0);
	}
	free(e);
}

/* the RSN element for WPA2-PSK with CCMP, sent in the association request and in message 2 */
static const uint8_t rsn_ie[] = { 0x30, 0x14, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0,
				  0, 0x0f, 0xac, 2, 0, 0 };

/*
 * DPddInitConnectCmd (f84284d0 / f84287bc): header (0, 1, 5), 127 bytes: [17] 1, [19] [21]
 * channel, [23] 1, [25] 50 (join timeout in beacon intervals), [27] 300, [29] beacon interval,
 * [31] 20 (all 16-bit), [33] SSID length, [34] SSID, [66] BSSID, [72] authentication (0 open),
 * [73] 1, [75] security (0 none, 5 WPA2; with 0 the firmware rejects an access point with
 * the privacy bit: "AP privacy capability mismatch"), [77] BSS type (0), [79] channel, [93] 1,
 * [94] the RSN/WPA element for the association request (44 bytes max), [138] its length.
 * The join states show in register 18: 0x20 .. 0x24 waiting for a beacon, 0x26 joined,
 * 0x01 associated, 0x07 failed.
 */
static int build_connect(uint8_t *b, const uint8_t *bssid, unsigned int ch, const char *ssid,
			 int rsn)
{
	int n = msg_header(b, 0, 1, 5), len = strlen(ssid);

	memset(b + n, 0, 140 - n);
	b[17] = 1;
	b[19] = b[21] = b[79] = ch;
	b[23] = 1;
	b[25] = 50;
	b[27] = 300 & 0xff;
	b[28] = 300 >> 8;
	b[29] = 100;
	b[31] = 20;
	b[33] = len;
	memcpy(b + 34, ssid, len);
	memcpy(b + 66, bssid, 6);
	b[73] = 1;
	b[93] = 1;
	if (rsn) {
		b[75] = 5;
		memcpy(b + 94, rsn_ie, sizeof(rsn_ie));
		b[138] = sizeof(rsn_ie);
	}
	msg_set(b, 140);
	return 140;
}

/*
 * The scan answer (type 17): [13] status, [14] number of records, then 182-byte records from
 * 15; offsets from the BSSID (record + 4), as the PDD parses them (f8427b5c): SSID length 7,
 * SSID 8, RSSI 41 (32-bit), beacon interval 47, channel 52, capabilities 61, rates element 63,
 * vendor elements 73 / 82 / 108 (WPA), RSN element 138.
 */
static void print_scan(const uint8_t *m, unsigned int n)
{
	int i;

	if (n < 15 || m[13]) {
		printf("scan failed (status %d)\n", n >= 14 ? m[13] : -1);
		return;
	}
	printf("%d networks\n", m[14]);
	for (i = 0; i < m[14] && 15 + 182 * (i + 1) <= (int)n; i++) {
		const uint8_t *b = m + 15 + 182 * i + 4;
		int rssi = (int32_t)(b[41] | b[42] << 8 | b[43] << 16 | (uint32_t)b[44] << 24);
		unsigned int cap = b[61] | b[62] << 8;
		const char *sec = b[138] == 0x30 ? "WPA2" : b[108] == 0xdd && b[109] ? "WPA" :
				  cap & 0x10 ? "WEP" : "open";

		printf("%02x:%02x:%02x:%02x:%02x:%02x  ch %2d  %4d dBm  %-4s  cap %04x  %.*s\n",
		       b[0], b[1], b[2], b[3], b[4], b[5], b[52], rssi, sec, cap,
		       b[7] > 32 ? 32 : b[7], (const char *)b + 8);
	}
}

/*
 * WPA2-PSK on the host, as Symbian's SecEngine.ESY does it: SHA-1, HMAC-SHA1, PBKDF2 (the PSK
 * from passphrase and SSID), the 802.11 PRF (the PTK), AES-128 decryption for the key unwrap
 * of the group key (RFC 3394). Small and slow; it only runs once per connection.
 */
struct sha1 {
	uint32_t h[5];
	uint64_t n;
	uint8_t b[64];
};

static uint32_t rol(uint32_t x, int n)
{
	return x << n | x >> (32 - n);
}

static void sha1_block(uint32_t *h, const uint8_t *p)
{
	uint32_t w[80], a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], t;
	int i;

	for (i = 0; i < 16; i++)
		w[i] = (uint32_t)p[4 * i] << 24 | p[4 * i + 1] << 16 | p[4 * i + 2] << 8 | p[4 * i + 3];
	for (; i < 80; i++)
		w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
	for (i = 0; i < 80; i++) {
		if (i < 20)
			t = ((b & c) | (~b & d)) + 0x5a827999;
		else if (i < 40)
			t = (b ^ c ^ d) + 0x6ed9eba1;
		else if (i < 60)
			t = ((b & c) | (b & d) | (c & d)) + 0x8f1bbcdc;
		else
			t = (b ^ c ^ d) + 0xca62c1d6;
		t += rol(a, 5) + e + w[i];
		e = d;
		d = c;
		c = rol(b, 30);
		b = a;
		a = t;
	}
	h[0] += a;
	h[1] += b;
	h[2] += c;
	h[3] += d;
	h[4] += e;
}

static void sha1_init(struct sha1 *s)
{
	static const uint32_t h0[5] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0 };

	memcpy(s->h, h0, sizeof(h0));
	s->n = 0;
}

static void sha1_update(struct sha1 *s, const uint8_t *p, size_t n)
{
	while (n--) {
		s->b[s->n++ % 64] = *p++;
		if (!(s->n % 64))
			sha1_block(s->h, s->b);
	}
}

static void sha1_final(struct sha1 *s, uint8_t *out)
{
	uint64_t bits = s->n * 8;
	uint8_t c = 0x80, l[8];
	int i;

	sha1_update(s, &c, 1);
	c = 0;
	while (s->n % 64 != 56)
		sha1_update(s, &c, 1);
	for (i = 0; i < 8; i++)
		l[i] = bits >> (56 - 8 * i);
	sha1_update(s, l, 8);
	for (i = 0; i < 20; i++)
		out[i] = s->h[i / 4] >> (24 - 8 * (i % 4));
}

/* HMAC-SHA1 over up to 4 concatenated parts; key at most 64 bytes */
static void hmac_sha1(const uint8_t *key, size_t kl, const uint8_t *p1, size_t l1,
		      const uint8_t *p2, size_t l2, const uint8_t *p3, size_t l3, uint8_t *out)
{
	uint8_t k[64] = { 0 }, ih[20];
	struct sha1 s;
	int i;

	memcpy(k, key, kl);
	for (i = 0; i < 64; i++)
		k[i] ^= 0x36;
	sha1_init(&s);
	sha1_update(&s, k, 64);
	sha1_update(&s, p1, l1);
	sha1_update(&s, p2, l2);
	sha1_update(&s, p3, l3);
	sha1_final(&s, ih);
	for (i = 0; i < 64; i++)
		k[i] ^= 0x36 ^ 0x5c;
	sha1_init(&s);
	sha1_update(&s, k, 64);
	sha1_update(&s, ih, 20);
	sha1_final(&s, out);
}

/* PSK = PBKDF2-HMAC-SHA1(passphrase, SSID, 4096, 32) */
static void wpa_psk(const char *pass, const char *ssid, uint8_t *pmk)
{
	int blk, it, i;

	for (blk = 1; blk <= 2; blk++) {
		uint8_t cnt[4] = { 0, 0, 0, blk }, u[20], t[20];

		hmac_sha1((const uint8_t *)pass, strlen(pass), (const uint8_t *)ssid, strlen(ssid),
			  cnt, 4, NULL, 0, u);
		memcpy(t, u, 20);
		for (it = 1; it < 4096; it++) {
			hmac_sha1((const uint8_t *)pass, strlen(pass), u, 20, NULL, 0, NULL, 0, u);
			for (i = 0; i < 20; i++)
				t[i] ^= u[i];
		}
		memcpy(pmk + 20 * (blk - 1), t, blk == 1 ? 20 : 12);
	}
}

/* the 802.11 PRF: HMAC-SHA1(key, label || 0 || data || i), i = 0, 1, ... */
static void wpa_prf(const uint8_t *key, size_t kl, const char *label, const uint8_t *data,
		    size_t dl, uint8_t *out, size_t n)
{
	uint8_t lab[64], h[20], i;
	size_t ll = strlen(label) + 1, done;

	memcpy(lab, label, ll);		/* with its terminating 0 */
	for (i = 0, done = 0; done < n; i++, done += 20) {
		hmac_sha1(key, kl, lab, ll, data, dl, &i, 1, h);
		memcpy(out + done, h, n - done < 20 ? n - done : 20);
	}
}

/* AES-128, decryption only */
static uint8_t aes_sbox[256], aes_inv[256];

static uint8_t gmul(uint8_t a, uint8_t b)
{
	uint8_t p = 0;

	while (b) {
		if (b & 1)
			p ^= a;
		a = a << 1 ^ (a & 0x80 ? 0x1b : 0);
		b >>= 1;
	}
	return p;
}

static void aes_tables(void)
{
	int i;

	for (i = 0; i < 256; i++) {
		uint8_t inv = 0, s;
		int j;

		for (j = 1; j < 256 && i; j++)
			if (gmul(i, j) == 1) {
				inv = j;
				break;
			}
		s = inv ^ (uint8_t)(inv << 1 | inv >> 7) ^ (uint8_t)(inv << 2 | inv >> 6) ^
		    (uint8_t)(inv << 3 | inv >> 5) ^ (uint8_t)(inv << 4 | inv >> 4) ^ 0x63;
		aes_sbox[i] = s;
		aes_inv[s] = i;
	}
}

static void aes_expand(const uint8_t *key, uint8_t *rk)
{
	uint8_t rcon = 1;
	int i;

	memcpy(rk, key, 16);
	for (i = 16; i < 176; i += 4) {
		uint8_t t[4];

		memcpy(t, rk + i - 4, 4);
		if (!(i % 16)) {
			uint8_t x = t[0];

			t[0] = aes_sbox[t[1]] ^ rcon;
			t[1] = aes_sbox[t[2]];
			t[2] = aes_sbox[t[3]];
			t[3] = aes_sbox[x];
			rcon = gmul(rcon, 2);
		}
		rk[i] = rk[i - 16] ^ t[0];
		rk[i + 1] = rk[i - 15] ^ t[1];
		rk[i + 2] = rk[i - 14] ^ t[2];
		rk[i + 3] = rk[i - 13] ^ t[3];
	}
}

static void aes_decrypt(const uint8_t *rk, uint8_t *b)
{
	uint8_t t[16];
	int r, i, c;

	for (i = 0; i < 16; i++)
		b[i] ^= rk[160 + i];
	for (r = 9; r >= 0; r--) {
		for (i = 0; i < 16; i++)	/* inverse shift rows and S-box; b[row + 4 * column] */
			t[i] = aes_inv[b[i % 4 + 4 * ((i / 4 + 4 - i % 4) % 4)]];
		for (i = 0; i < 16; i++)
			b[i] = t[i] ^ rk[16 * r + i];
		if (!r)
			break;
		for (c = 0; c < 4; c++) {
			uint8_t *s = b + 4 * c, a0 = s[0], a1 = s[1], a2 = s[2], a3 = s[3];

			s[0] = gmul(a0, 14) ^ gmul(a1, 11) ^ gmul(a2, 13) ^ gmul(a3, 9);
			s[1] = gmul(a0, 9) ^ gmul(a1, 14) ^ gmul(a2, 11) ^ gmul(a3, 13);
			s[2] = gmul(a0, 13) ^ gmul(a1, 9) ^ gmul(a2, 14) ^ gmul(a3, 11);
			s[3] = gmul(a0, 11) ^ gmul(a1, 13) ^ gmul(a2, 9) ^ gmul(a3, 14);
		}
	}
}

/* RFC 3394 key unwrap: N 64-bit blocks from N + 1; 0 when the integrity check passes */
static int aes_unwrap(const uint8_t *kek, const uint8_t *in, int n, uint8_t *out)
{
	uint8_t rk[176], a[8], b[16];
	int i, j, k;

	if (!aes_sbox[0])
		aes_tables();
	aes_expand(kek, rk);
	memcpy(a, in, 8);
	memcpy(out, in + 8, 8 * n);
	for (j = 5; j >= 0; j--)
		for (i = n; i >= 1; i--) {
			uint64_t t = (uint64_t)n * j + i;

			for (k = 0; k < 8; k++)
				a[k] ^= t >> (56 - 8 * k);
			memcpy(b, a, 8);
			memcpy(b + 8, out + 8 * (i - 1), 8);
			aes_decrypt(rk, b);
			memcpy(a, b, 8);
			memcpy(out + 8 * (i - 1), b + 8, 8);
		}
	for (k = 0; k < 8; k++)
		if (a[k] != 0xa6)
			return -1;
	return 0;
}

static int hex_eq(const uint8_t *b, size_t n, const char *hex)
{
	char s[3];
	size_t i;

	for (i = 0; i < n; i++) {
		snprintf(s, sizeof(s), "%02x", b[i]);
		if (strncmp(s, hex + 2 * i, 2))
			return 0;
	}
	return 1;
}

/* known answers: IEEE 802.11i PSK, RFC 2202 HMAC-SHA1, FIPS-197 / RFC 3394 AES */
static int selftest(void)
{
	static const uint8_t wrapped[24] = { 0x1f, 0xa6, 0x8b, 0x0a, 0x81, 0x12, 0xb4, 0x47,
					     0xae, 0xf3, 0x4b, 0xd8, 0xfb, 0x5a, 0x7b, 0x82,
					     0x9d, 0x3e, 0x86, 0x23, 0x71, 0xd2, 0xcf, 0xe5 };
	uint8_t kek[16], out[32], h[20], ptk[48];
	int i, bad = 0;

	hmac_sha1((const uint8_t *)"Jefe", 4, (const uint8_t *)"what do ya want for nothing?", 28,
		  NULL, 0, NULL, 0, h);
	bad |= !hex_eq(h, 20, "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79");
	printf("HMAC-SHA1 %s\n", bad ? "BAD" : "ok");
	for (i = 0; i < 16; i++)
		kek[i] = i;
	i = aes_unwrap(kek, wrapped, 2, out);
	bad |= i || !hex_eq(out, 16, "00112233445566778899aabbccddeeff");
	printf("AES key unwrap %s\n", bad ? "BAD" : "ok");
	wpa_psk("password", "IEEE", out);
	bad |= !hex_eq(out, 32, "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e");
	printf("PBKDF2 PSK %s\n", bad ? "BAD" : "ok");
	wpa_prf(out, 32, "Pairwise key expansion", (const uint8_t *)"0123456789", 10, ptk, 48);
	bad |= !hex_eq(ptk, 48, "6bd560dcf08b1e46a2de5748f15af3f511a1877e93f80ee79017d9794b508b25"
				"cf93dbd365ddf484b62cf49a9e72fb25");
	printf("PRF %s\n", bad ? "BAD" : "ok");
	return bad;
}

/*
 * Data frames. Received (message type 12): a 14-byte header, then an 802.3 frame (destination,
 * source, 16-bit big-endian length) with LLC/SNAP. Sent (WifiPhilipsSa2443Spi f84273f8): an
 * 8-byte header ([0] 5, [1] 32-bit word with the priority class in bits 28-31, [6] 16-bit
 * frame length minus 14), then the same 802.3 frame.
 */
static void send_frame(const uint8_t *da, const uint8_t *sa, uint16_t type, const uint8_t *p,
		       int n)
{
	static const uint8_t llc[6] = { 0xaa, 0xaa, 3, 0, 0, 0 };
	uint8_t b[1600];

	memset(b, 0, 8);
	b[0] = 5;
	b[6] = (8 + n) & 0xff;
	b[7] = (8 + n) >> 8;
	memcpy(b + 8, da, 6);
	memcpy(b + 14, sa, 6);
	b[20] = (8 + n) >> 8;
	b[21] = (8 + n) & 0xff;
	memcpy(b + 22, llc, 6);
	b[28] = type >> 8;
	b[29] = type & 0xff;
	memcpy(b + 30, p, n);
	send_msg(b, 30 + n);
}

/*
 * SetKeys (DPddSetKeysCmd f8429890): header (20, 15, 0), 4 slots of 60 bytes, one used per
 * message; from the slot start: [13] key, [45] key length (32-bit), [49] 1 = group key,
 * [50] 1 = pairwise key, [55] address, [61] receive sequence counter (8 bytes), [69] cipher
 * suite (32-bit, 802.11 suite type, 4 = CCMP). The slot is the key index - 1 for a group key
 * (index 1 -> slot 0), slot 0 for the pairwise key. Verified against hostapd: unicast and
 * broadcast frames arrive decrypted.
 */
static void set_key(int slot, int pairwise, const uint8_t *key, const uint8_t *addr,
		    const uint8_t *rsc)
{
	uint8_t b[253], *e = b + 60 * slot;
	int n = msg_header(b, 20, 15, 0);

	memset(b + n, 0, sizeof(b) - n);
	memcpy(e + 13, key, 16);
	e[45] = 16;
	e[49] = !pairwise;
	e[50] = pairwise;
	memcpy(e + 55, addr, 6);
	if (rsc)
		memcpy(e + 61, rsc, 8);
	e[69] = 4;	/* CCMP */
	msg_set(b, sizeof(b));
	send_msg(b, sizeof(b));
}

/* SetMib (DPddSetMibCmd f84296b0): header (23, 0, 5), [13] MIB id (16-bit), [15] value */
static int set_mib(unsigned int id, uint32_t val, int len)
{
	uint8_t b[19];
	int n = msg_header(b, 23, 0, 5), i;

	b[n++] = id;
	b[n++] = id >> 8;
	for (i = 0; i < len; i++)
		b[n++] = val >> (8 * i);
	send_msg(b, n);
	if (poll_until(1000, 18))
		return -1;
	return msg[13];
}

/* BGW_PRE_MIBS="ID=VALUE[:LEN],...": MIBs set before the connect (experiments) */
static void pre_mibs(void)
{
	char *e, *t;

	if (!getenv("BGW_PRE_MIBS"))
		return;
	e = strdup(getenv("BGW_PRE_MIBS"));
	for (t = strtok(e, ","); t; t = strtok(NULL, ",")) {
		unsigned int id = strtoul(t, &t, 0), v = 0, len = 1;

		if (*t == '=')
			v = strtoul(t + 1, &t, 0);
		if (*t == ':')
			len = strtoul(t + 1, NULL, 0);
		printf("SetMib %u = %u (%u bytes): status %d\n", id, v, len, set_mib(id, v, len));
	}
	free(e);
}

/* an EAPOL-Key frame (802.11 RSN descriptor), MIC over the whole frame with the MIC zero */
static int eapol_key(uint8_t *e, uint8_t ver, unsigned int info, const uint8_t *replay,
		     const uint8_t *nonce, const uint8_t *data, int dl, const uint8_t *kck)
{
	int len = 95 + dl;
	uint8_t mic[20];

	memset(e, 0, 4 + len);
	e[0] = ver;
	e[1] = 3;
	e[2] = len >> 8;
	e[3] = len & 0xff;
	e[4] = 2;
	e[5] = info >> 8;
	e[6] = info & 0xff;
	memcpy(e + 9, replay, 8);
	if (nonce)
		memcpy(e + 17, nonce, 32);
	e[97] = dl >> 8;
	e[98] = dl & 0xff;
	memcpy(e + 99, data, dl);
	hmac_sha1(kck, 16, e, 4 + len, NULL, 0, NULL, 0, mic);
	memcpy(e + 81, mic, 16);
	return 4 + len;
}

static int mac_cmp(const uint8_t *a, const uint8_t *b, int n)
{
	return memcmp(a, b, n);
}

/* the Internet checksum (RFC 1071) */
static uint16_t ip_sum(const uint8_t *p, int n)
{
	uint32_t sum = 0;
	int i;

	for (i = 0; i + 1 < n; i += 2)
		sum += p[i] << 8 | p[i + 1];
	if (n & 1)
		sum += p[n - 1] << 8;
	while (sum >> 16)
		sum = (sum & 0xffff) + (sum >> 16);
	return ~sum;
}

/*
 * A minimal IPv4 responder to test the data path (BGW_IP=a.b.c.d): answers ARP requests and
 * ICMP echo requests for that address. f = the received 802.3 frame (destination, source,
 * length, LLC/SNAP), p = its payload after the SNAP type, n = payload length.
 */
static void answer_frame(const uint8_t *me, const uint8_t *f, uint16_t type, const uint8_t *p,
			 int n)
{
	unsigned int a, b, c, d;
	uint8_t ip[4], r[1500];
	uint16_t sum;

	if (!getenv("BGW_IP") || sscanf(getenv("BGW_IP"), "%u.%u.%u.%u", &a, &b, &c, &d) != 4)
		return;
	ip[0] = a;
	ip[1] = b;
	ip[2] = c;
	ip[3] = d;
	if (type == 0x0806 && n >= 28 && p[7] == 1 && !memcmp(p + 24, ip, 4)) {	/* ARP request */
		memcpy(r, p, 8);
		r[7] = 2;
		memcpy(r + 8, me, 6);
		memcpy(r + 14, ip, 4);
		memcpy(r + 18, p + 8, 10);	/* their address pair */
		send_frame(p + 8, me, 0x0806, r, 28);
		printf("  ARP reply sent\n");
	} else if (type == 0x0800 && n >= 28 && (p[0] >> 4) == 4 && p[9] == 1 &&
		   !memcmp(p + 16, ip, 4)) {
		int hl = (p[0] & 15) * 4, tl = p[2] << 8 | p[3];

		if (tl > n || tl > (int)sizeof(r) || hl < 20 || p[hl] != 8)
			return;
		memcpy(r, p, tl);
		memcpy(r + 12, p + 16, 4);	/* swap the addresses */
		memcpy(r + 16, p + 12, 4);
		r[8] = 64;
		r[10] = r[11] = 0;
		sum = ip_sum(r, hl);
		r[10] = sum >> 8;
		r[11] = sum & 0xff;
		r[hl] = 0;			/* echo reply */
		r[hl + 2] = r[hl + 3] = 0;
		sum = ip_sum(r + hl, tl - hl);
		r[hl + 2] = sum >> 8;
		r[hl + 3] = sum & 0xff;
		send_frame(f + 6, me, 0x0800, r, tl);
		printf("  ICMP echo reply sent\n");
	}
}

/*
 * wpa BSSID CHANNEL SSID [SECONDS]: connect and run the WPA2-PSK 4-way handshake on the host,
 * install the keys, then list the data frames received. Passphrase in BGW_PSK.
 */
static int wpa(const uint8_t *ap, unsigned int ch, const char *ssid, int secs)
{
	uint8_t pmk[32], ptk[48], me[6], snonce[32], anonce[32], b[512], e[512], tmp[512];
	uint8_t data[76], gtk[32], gtk_rsc[8];
	int have_ptk = 0, done = 0, n, fd, gtk_idx = -1, gtk_len = 0, i;
	long end, t0 = ms_now();
	unsigned int tx0;

	if (!getenv("BGW_PSK")) {
		fprintf(stderr, "BGW_PSK (the passphrase) not set\n");
		return 1;
	}
	wpa_psk(getenv("BGW_PSK"), ssid, pmk);
	printf("PSK computed in %ld ms\n", ms_now() - t0);
	fd = open("/dev/urandom", O_RDONLY);
	if (fd < 0 || read(fd, snonce, 32) != 32) {
		perror("/dev/urandom");
		return 1;
	}
	close(fd);
	n = msg_header(b, 23, 1, 5);	/* our address: MIB 46 */
	b[n++] = 46;
	b[n++] = 0;
	send_msg(b, n);
	if (poll_until(1000, 18) || msg_len < 22) {
		fprintf(stderr, "no MAC address from MIB 46\n");
		return 1;
	}
	memcpy(me, msg + 16, 6);
	printf("station %02x:%02x:%02x:%02x:%02x:%02x\n", me[0], me[1], me[2], me[3], me[4], me[5]);

	pre_mibs();
	send_msg(b, build_connect(b, ap, ch, ssid, 1));
	end = ms_now() + secs * 1000;
	while (ms_now() < end) {
		const uint8_t *f = msg + 14, *k;
		unsigned int info, dl;

		msg_len = 0;
		if (!poll_once()) {
			usleep(1000);
			continue;
		}
		if (!have_ptk && last_state == 7) {
			printf("join failed\n");
			return 2;
		}
		if (!msg_len)
			continue;
		if (msg[0] != 12 || msg_len < 36) {
			hexdump("other message", msg, msg_len);
			continue;
		}
		if (msg[28] != 0xaa || msg[34] != 0x88 || msg[35] != 0x8e) {
			printf("%ld ms: frame %02x:%02x:%02x:%02x:%02x:%02x -> %02x:%02x:%02x:%02x:%02x:%02x"
			       " type %02x%02x, %u bytes\n", ms_now() - t0, f[6], f[7], f[8], f[9], f[10],
			       f[11], f[0], f[1], f[2], f[3], f[4], f[5], msg[34], msg[35], msg_len - 14);
			if (getenv("BGW_FRAMEDUMP"))
				hexdump("  frame", msg, msg_len);
			if (done && msg[28] == 0xaa && msg_len >= 36) {
				int pl = (msg[26] << 8 | msg[27]) - 8;

				if (pl > (int)msg_len - 36)
					pl = msg_len - 36;
				answer_frame(me, f, msg[34] << 8 | msg[35], msg + 36, pl);
			}
			continue;
		}
		k = msg + 36;
		if (msg_len < 36 + 99 || k[1] != 3 || k[4] != 2) {
			printf("EAPOL frame, not an RSN key frame\n");
			continue;
		}
		info = k[5] << 8 | k[6];
		dl = k[97] << 8 | k[98];
		printf("%ld ms: EAPOL-Key info %04x, key data %u bytes\n", ms_now() - t0, info, dl);
		if ((info & 0x01c8) == 0x0088) {		/* message 1: pairwise, ACK, no MIC */
			memcpy(anonce, k + 17, 32);
			i = mac_cmp(ap, me, 6) < 0;
			memcpy(data, i ? ap : me, 6);
			memcpy(data + 6, i ? me : ap, 6);
			i = mac_cmp(anonce, snonce, 32) < 0;
			memcpy(data + 12, i ? anonce : snonce, 32);
			memcpy(data + 44, i ? snonce : anonce, 32);
			wpa_prf(pmk, 32, "Pairwise key expansion", data, 76, ptk, 48);
			have_ptk = 1;
			n = eapol_key(e, k[0], (info & 7) | 0x0108, k + 9, snonce, rsn_ie,
				      sizeof(rsn_ie), ptk);
			send_frame(ap, me, 0x888e, e, n);
			printf("  message 2 sent\n");
		} else if ((info & 0x01c8) == 0x01c8 && have_ptk) {	/* message 3 */
			uint8_t mic[20];
			int len = 4 + (k[2] << 8 | k[3]);

			memcpy(tmp, k, len);
			memset(tmp + 81, 0, 16);
			hmac_sha1(ptk, 16, tmp, len, NULL, 0, NULL, 0, mic);
			if (memcmp(mic, k + 81, 16)) {
				printf("  message 3 MIC wrong (passphrase?)\n");
				continue;
			}
			if (!(info & 0x1000) || dl > sizeof(tmp))
				memcpy(tmp, k + 99, dl > sizeof(tmp) ? 0 : dl);
			else if (dl < 16 || dl % 8 || aes_unwrap(ptk + 16, k + 99, dl / 8 - 1, tmp)) {
				printf("  message 3 key data does not unwrap\n");
				continue;
			} else
				dl -= 8;
			/* elements and KDEs; 0xdd 0x00 starts the padding */
			for (i = 0; i + 1 < (int)dl && !(tmp[i] == 0xdd && !tmp[i + 1]);
			     i += 2 + tmp[i + 1])
				if (tmp[i] == 0xdd && tmp[i + 1] >= 6 && !memcmp(tmp + i + 2,
				    "\x00\x0f\xac\x01", 4)) {
					gtk_idx = tmp[i + 6] & 3;
					gtk_len = tmp[i + 1] - 6;
					memcpy(gtk, tmp + i + 8, gtk_len > 32 ? 32 : gtk_len);
				}
			memcpy(gtk_rsc, k + 65, 8);
			printf("  message 3 ok, group key index %d, %d bytes\n", gtk_idx, gtk_len);
			n = eapol_key(e, k[0], (info & 7) | 0x0308, k + 9, NULL, NULL, 0, ptk);
			tx0 = tx_count;
			send_frame(ap, me, 0x888e, e, n);
			for (i = 0; i < 200 && tx_count == tx0; i++)
				if (!poll_once())
					usleep(1000);
			printf("  message 4 sent\n");
			set_key(0, 1, ptk + 32, ap, NULL);
			if (poll_until(1000, 17))
				printf("  no answer to SetKeys (pairwise)\n");
			else
				hexdump("  SetKeys pairwise answer", msg, msg_len);
			if (gtk_idx >= 0 && gtk_len == 16) {
				static const uint8_t bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

				set_key(gtk_idx ? gtk_idx - 1 : 0, 0, gtk, bcast, gtk_rsc);
				if (poll_until(1000, 17))
					printf("  no answer to SetKeys (group)\n");
				else
					hexdump("  SetKeys group answer", msg, msg_len);
			}
			done = 1;
			printf("%ld ms: handshake done, listening\n", ms_now() - t0);
		}
	}
	return !done;
}

int main(int argc, char **argv)
{
	int fd;

	if (argc < 2) {
		fprintf(stderr, "usage: bgwtool on|off | rreg REG | wreg REG VAL | regs [N] | "
				"wait REG VAL [MS]\n");
		return 1;
	}
	if (!strcmp(argv[1], "on") || !strcmp(argv[1], "off")) {
		/* gpioset -z keeps the line while it runs; a second call replaces it */
		int on = !strcmp(argv[1], "on");

		if (system("killall gpioset 2>/dev/null") < 0)
			return 1;
		return system(on ? "gpioset -z -c gpiochip0 3=1" : "gpioset -z -c gpiochip0 3=0") ? 1 : 0;
	}
	if (!strcmp(argv[1], "selftest"))
		return selftest();
	keep_cs = !!getenv("BGW_KEEPCS");
	if (getenv("BGW_CS"))
		cs_level = atoi(getenv("BGW_CS"));
	if (getenv("BGW_RATE"))
		rate = strtoul(getenv("BGW_RATE"), NULL, 0);
	fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) {
		perror("/dev/mem");
		return 1;
	}
	spi = map(fd, SPI1_PHYS);
	syscon = map(fd, SYSCON_PHYS);
	gpio = map(fd, GPIO_PHYS);
	spi_on();

	if (!strcmp(argv[1], "rreg") && argc == 3) {
		printf("reg 0x%02lx = 0x%04x\n", strtoul(argv[2], NULL, 0),
		       rreg(strtoul(argv[2], NULL, 0)));
	} else if (!strcmp(argv[1], "raw") && argc >= 3) {
		/* send the given bytes, then receive N, all in one WLAN_CS# cycle */
		int n = strtol(argv[2], NULL, 0), i, m = argc - 3;
		uint8_t t[64], r[64] = { 0 };

		for (i = 0; i < m && i < 64; i++)
			t[i] = strtoul(argv[3 + i], NULL, 0);
		keep_cs = 1;
		if (m)
			spi_tx(t, m);
		spi_rx(r, n > 64 ? 64 : n);
		for (i = 0; i < n && i < 64; i++)
			printf("%02x%s", r[i], i % 16 == 15 ? "\n" : " ");
		printf("\n");
	} else if ((!strcmp(argv[1], "bulk") || !strcmp(argv[1], "fw")) && argc == 3) {
		/*
		 * register 3 = length, then the data (the module counts the bytes itself). "fw"
		 * (download 2, the firmware): blocks of up to 0x8000 bytes, after each one register
		 * 0x17 counts the blocks received.
		 */
		FILE *f = fopen(argv[2], "rb");
		static uint8_t buf[0x20000];
		int n, i, blk = !strcmp(argv[1], "fw") ? 0x8000 : 0x10000;

		if (!f) {
			perror(argv[2]);
			return 1;
		}
		/* the image files start with their length (little-endian 32-bit), not sent */
		n = fread(buf, 1, sizeof(buf), f);
		fclose(f);
		if (n < 4 || buf[0] + (buf[1] << 8) + (buf[2] << 16) + (buf[3] << 24) != n - 4) {
			fprintf(stderr, "%s: no length header, or larger than %zu bytes\n", argv[2],
				sizeof(buf) - 4);
			return 1;
		}
		n -= 4;
		for (i = 0; i < n; i += blk) {
			int len = n - i < blk ? n - i : blk, j;
			long end = ms_now() + 2000;

			wreg(3, len);
			for (j = 0; j < len; j += 64)
				spi_tx(buf + 4 + i + j, len - j < 64 ? len - j : 64);
			if (blk != 0x8000)
				continue;
			while (rreg(0x17) != (unsigned int)(i / blk + 1) && ms_now() < end)
				usleep(100);
			printf("block %d: reg 0x17 = 0x%04x\n", i / blk + 1, rreg(0x17));
		}
		printf("%d bytes sent\n", n);
	} else if (!strcmp(argv[1], "run")) {
		/* RunFirmware (f842ca04): register 1 = 0xf0, register 5 = 1 */
		wreg(1, 0xf0);
		wreg(5, 1);
		poll_for(argc > 2 ? atoi(argv[2]) : 500);
	} else if (!strcmp(argv[1], "poll")) {
		poll_for(argc > 2 ? atoi(argv[2]) : 1000);
	} else if (!strcmp(argv[1], "send") && argc >= 3) {
		uint8_t b[1024];
		int n;

		for (n = 0; n < argc - 2 && n < (int)sizeof(b); n++)
			b[n] = strtoul(argv[2 + n], NULL, 16);
		send_msg(b, n);
		poll_for(1000);
	} else if (!strcmp(argv[1], "getmib") && argc >= 3) {
		/* DPddGetMibCmd: header (23, 1, 5), MIB id 16-bit little-endian */
		uint8_t b[15];
		unsigned int id = strtoul(argv[2], NULL, 0);
		int n = msg_header(b, 23, 1, 5);

		b[n++] = id;
		b[n++] = id >> 8;
		send_msg(b, n);
		poll_for(1000);
	} else if (!strcmp(argv[1], "init")) {
		/*
		 * DPddInitCmd (f842826c): header (0, 0, 5) and 349 bytes, constants as Symbian
		 * sends them; MAC address at 77 (argument, default locally administered).
		 */
		static const uint8_t rates[8] = { 0x82, 0x84, 0x8b, 0x96 };
		static const uint8_t t35[12] = { 0, 0, 0xc5, 0x4d, 5, 1, 0xc4, 0x4d };
		static const uint8_t t47[12] = { 0xa6, 0, 0, 0, 0x69 };
		static const uint8_t t59[12] = { 0x56, 0x5a, 0x9a, 2, 0x56, 0x5a, 0x9a, 2 };
		static const uint8_t t106[48] = {
			0, 3, 0, 0x20, 0, 8, 0, 0x78, 0, 0, 0, 0, 0, 3, 0, 0x24,
			0, 0x0c, 0, 0xc8, 0, 0, 0, 0, 0, 3, 0, 0x28, 0, 9, 0, 0xb0,
			0, 0, 0, 0, 0, 2, 0x80, 8, 0, 0, 0, 0, 0xff, 0xff, 0xff, 0xef };
		uint8_t b[362], mac[6] = { 0x02, 0x50, 0x31, 0, 0, 0x10 };
		int n = msg_header(b, 0, 0, 5);

		if (argc > 2 && sscanf(argv[2], "%hhx:%hhx:%hhx:%hhx:%hhx:%hhx", &mac[0], &mac[1],
				       &mac[2], &mac[3], &mac[4], &mac[5]) != 6) {
			fprintf(stderr, "bad MAC address\n");
			return 1;
		}
		memset(b + n, 0, sizeof(b) - n);
		b[13] = 0x2b;		/* 0x0000092b */
		b[14] = 0x09;
		memcpy(b + 21, rates, 8);
		memcpy(b + 35, t35, 12);
		memcpy(b + 47, t47, 12);
		memcpy(b + 59, t59, 12);
		b[71] = 16;		/* regulatory domain (wlansc.ini RegulatoryDomain= 16) */
		memcpy(b + 77, mac, 6);
		b[83] = 0xa0;
		b[84] = 1;
		b[85] = 1;
		b[87] = 5;
		b[89] = 15;
		b[97] = 1;
		b[98] = 1;
		b[99] = 0x30;
		memcpy(b + 106, t106, 48);
		if (getenv("BGW_INIT_SET")) {
			/* experiments: BGW_INIT_SET="OFFSET=VALUE,..." overrides single bytes */
			char *e = strdup(getenv("BGW_INIT_SET")), *t;

			for (t = strtok(e, ","); t; t = strtok(NULL, ",")) {
				unsigned int o = strtoul(t, &t, 0);

				if (*t == '=' && o < sizeof(b))
					b[o] = strtoul(t + 1, NULL, 0);
			}
			free(e);
		}
		send_msg(b, sizeof(b));
		poll_for(argc > 3 ? atoi(argv[3]) : 2000);
	} else if (!strcmp(argv[1], "scan")) {
		/*
		 * DPddScanCmd (f84279b4): header (20, 1, 0), [13] type, [14] BSSID, [20] SSID
		 * element (0, length, 32 bytes), [54] mode (Symbian 1 -> 0, 2 -> 1), [55] 1 (16-bit),
		 * [57] up to 14 channel numbers (16-bit), [85] and [87] the channel times (16-bit).
		 * scan [MODE [MIN MAX [TYPE [SSID]]]]
		 */
		uint8_t b[89];
		int n = msg_header(b, 20, 1, 0), ch;
		const char *ssid = argc > 6 ? argv[6] : "";
		unsigned int tmin = argc > 4 ? strtoul(argv[3], NULL, 0) : 20;
		unsigned int tmax = argc > 4 ? strtoul(argv[4], NULL, 0) : 100;

		memset(b + n, 0, sizeof(b) - n);
		b[13] = argc > 5 ? strtoul(argv[5], NULL, 0) : 0;
		memset(b + 14, 0xff, 6);
		b[21] = strlen(ssid) > 32 ? 32 : strlen(ssid);
		memcpy(b + 22, ssid, b[21]);
		b[54] = argc > 2 ? strtoul(argv[2], NULL, 0) : 0;
		b[55] = 1;
		for (ch = 1; ch <= 13; ch++)
			b[57 + 2 * (ch - 1)] = ch;
		b[85] = tmin;
		b[86] = tmin >> 8;
		b[87] = tmax;
		b[88] = tmax >> 8;
		send_msg(b, sizeof(b));
		if (poll_until(20000, 17))
			printf("no scan answer\n");
		else
			print_scan(msg, msg_len);
	} else if (!strcmp(argv[1], "connect") && argc >= 5) {
		/* connect BSSID CHANNEL SSID [rsn|none] [MS]   (default rsn = WPA2-PSK CCMP) */
		uint8_t b[140], bssid[6];

		if (parse_mac(argv[2], bssid) || strlen(argv[4]) > 32) {
			fprintf(stderr, "bad BSSID or SSID\n");
			return 1;
		}
		send_msg(b, build_connect(b, bssid, strtoul(argv[3], NULL, 0), argv[4],
					  !(argc > 5 && !strcmp(argv[5], "none"))));
		poll_for(argc > 6 ? atoi(argv[6]) : 8000);
	} else if (!strcmp(argv[1], "wpa") && argc >= 5) {
		uint8_t bssid[6];

		if (parse_mac(argv[2], bssid) || strlen(argv[4]) > 32) {
			fprintf(stderr, "bad BSSID or SSID\n");
			return 1;
		}
		setenv("BGW_QUIET", "1", 1);
		return wpa(bssid, strtoul(argv[3], NULL, 0), argv[4], argc > 5 ? atoi(argv[5]) : 30);
	} else if (!strcmp(argv[1], "mibs") && argc >= 4) {
		/* read MIBs FROM..TO: "id status value" per line (answer type 18, 24 bytes) */
		unsigned int id, to = strtoul(argv[3], NULL, 0);

		setenv("BGW_QUIET", "1", 1);
		for (id = strtoul(argv[2], NULL, 0); id <= to; id++) {
			uint8_t b[15];
			int n = msg_header(b, 23, 1, 5);

			b[n++] = id;
			b[n++] = id >> 8;
			send_msg(b, n);
			if (poll_until(1000, 18) || msg_len < 20)
				printf("mib %3u: no answer\n", id);
			else
				printf("mib %3u: status %u id %u value 0x%08x  [%02x %02x %02x %02x]\n", id,
				       msg[13], msg[14] | msg[15] << 8,
				       msg[16] | msg[17] << 8 | msg[18] << 16 | (uint32_t)msg[19] << 24,
				       msg[20], msg[21], msg[22], msg[23]);
		}
	} else if (!strcmp(argv[1], "wreg") && argc == 4) {
		wreg(strtoul(argv[2], NULL, 0), strtoul(argv[3], NULL, 0));
	} else if (!strcmp(argv[1], "regs")) {
		unsigned int n = argc > 2 ? strtoul(argv[2], NULL, 0) : 32, i;

		for (i = 0; i < n; i++)
			if (i == 3)	/* the bulk data port: a read shifts the stream */
				printf(" 03:----");
			else
				printf("%s%02x:%04x", i % 8 ? " " : i ? "\n" : "", i, rreg(i));
		printf("\nWLAN_IRQ %d\n", !!(rd(gpio, P3_INP_STATE) & IRQ));
	} else if (!strcmp(argv[1], "wait") && argc >= 4) {
		unsigned int reg = strtoul(argv[2], NULL, 0), want = strtoul(argv[3], NULL, 0), v;
		long end = ms_now() + (argc > 4 ? atol(argv[4]) : 2000), t0 = ms_now();

		do {
			v = rreg(reg);
			if (v == want)
				break;
			usleep(1000);
		} while (ms_now() < end);
		printf("reg 0x%02x = 0x%04x after %ld ms (%s)\n", reg, v, ms_now() - t0,
		       v == want ? "ok" : "timeout");
	} else {
		fprintf(stderr, "bad arguments\n");
		return 1;
	}
	return 0;
}
