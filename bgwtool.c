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
 *
 *   bgwtool on | off                   power (STMPE line 3) on or off
 *   bgwtool rreg REG                   read a host register
 *   bgwtool wreg REG VALUE             write a host register
 *   bgwtool regs [N]                   read registers 0..N-1 (default 32)
 *   bgwtool wait REG VALUE [MS]        poll a register until it reads VALUE
 *   bgwtool bulk FILE                  download 1 data (boot.bin)
 *   bgwtool fw FILE                    download 2 data (firmware.bin), in blocks
 *   bgwtool raw N [BYTE...]            send BYTEs, then receive N (debugging)
 * Environment: BGW_RATE (SPI RATE, default 0x7f), BGW_MODE (SPI mode, default 3), BGW_CS
 * (hold WLAN_CS# at 0 or 1), BGW_KEEPCS, BGW_DEBUG.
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
static unsigned int msg_len;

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
	if (cause & 2)
		printf("  transmit done, reg 16 = 0x%04x\n", rreg(16));
	if (cause & 8)
		printf("  reg 18 = 0x%04x\n", rreg(18));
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
		/*
		 * DPddInitConnectCmd (f84284d0 / f84287bc): header (0, 1, 5), 127 bytes: [17] 1,
		 * [19] [21] channel, [23] 1, [25] 50, [27] 300, [29] beacon interval, [31] 20 (all
		 * 16-bit), [33] SSID length, [34] SSID, [66] BSSID, [72] authentication (0 open),
		 * [73] 1, [77] BSS type (0), [79] channel, [93] 1, [94] the RSN/WPA element for the
		 * association request (44 bytes max), [138] its length (16-bit).
		 * connect BSSID CHANNEL SSID [rsn|none]   (default rsn = WPA2-PSK CCMP)
		 */
		static const uint8_t rsn[] = { 0x30, 0x14, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac,
					       4, 1, 0, 0, 0x0f, 0xac, 2, 0, 0 };
		uint8_t b[140], bssid[6];
		unsigned int ch = strtoul(argv[3], NULL, 0);
		int n = msg_header(b, 0, 1, 5), len = strlen(argv[4]);
		int ie = argc > 5 && !strcmp(argv[5], "none") ? 0 : sizeof(rsn);

		if (sscanf(argv[2], "%hhx:%hhx:%hhx:%hhx:%hhx:%hhx", &bssid[0], &bssid[1], &bssid[2],
			   &bssid[3], &bssid[4], &bssid[5]) != 6 || len > 32) {
			fprintf(stderr, "bad BSSID or SSID\n");
			return 1;
		}
		memset(b + n, 0, sizeof(b) - n);
		b[17] = 1;
		b[19] = b[21] = b[79] = ch;
		b[23] = 1;
		b[25] = 50;
		b[27] = 300 & 0xff;
		b[28] = 300 >> 8;
		b[29] = 100;
		b[31] = 20;
		b[33] = len;
		memcpy(b + 34, argv[4], len);
		memcpy(b + 66, bssid, 6);
		b[73] = 1;
		b[93] = 1;
		memcpy(b + 94, rsn, ie);
		b[138] = ie;
		if (getenv("BGW_MSG_SET")) {
			char *e = strdup(getenv("BGW_MSG_SET")), *t;

			for (t = strtok(e, ","); t; t = strtok(NULL, ",")) {
				unsigned int o = strtoul(t, &t, 0);

				if (*t == '=' && o < sizeof(b))
					b[o] = strtoul(t + 1, NULL, 0);
			}
			free(e);
		}
		send_msg(b, sizeof(b));
		poll_for(argc > 6 ? atoi(argv[6]) : 8000);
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
