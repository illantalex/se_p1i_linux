// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * The line to the DB2001 modem: CAIF frames over UART3 through /dev/p1i-modem.
 *
 * Frame: length (16-bit LE, payload + 2) | payload | FCS-16 (PPP) of the payload.
 *
 * The line rests with a break on our side. The modem shows with CTS (GPI_05, low = awake)
 * whether it listens. As Symbian's driver does it (bridgedrv.ldd; NOTES-modem-audio.md 12.38):
 *
 *   to send       wait until the modem sleeps (CTS high), break off, wait until it is awake
 *                 (CTS low), the frame, break on as soon as its last bit is out
 *   after that    nothing more until CTS is high again. Sent faster than that, the modem falls
 *                 asleep in the middle of the next frame: LINK_ERR, and it takes in nothing
 *                 any more until Symbian has started it again
 *   CTS low while the line rests: the modem has something to send and waits for a short
 *                 wake-up (break off for 20 ms). Replies come without one: none in the first
 *                 second after a frame
 *
 * Frames also stay GAP_S apart. The driver puts the break on when the device is closed, so
 * that a program that dies leaves the line at rest.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include "modem.h"

#define GAP_S		0.3	/* between the end of a frame and the next */
#define QUIET_S		1.0	/* after a frame: no wake-up, the reply comes by itself */
#define NUDGE_S		0.02	/* the short wake-up */
#define NUDGE_GAP_S	0.5
#define RX_QUIET_S	0.1	/* a frame's bytes follow each other without gaps */
#define WAKE_S		3	/* for the modem to wake up */
#define SLEEP_S		5	/* for it to go to sleep */

static enum { REST, NUDGE, WAKING } state;
static int fd = -1, cts_fd = -1;
static double since;		/* state entered */
static double sent, nudged, asked;
static uint8_t tx[PAYLOAD_MAX + 4];
static int tx_len;		/* 0: nothing to send */

static void at_rest(void);

#ifndef SIM

#define MODEM_DEV	"/dev/p1i-modem"
#define CTS_POLL_MS	1000	/* without the input device */
#define CTS_INPUT_NAME	"P1i modem CTS"
#define GPIO_PHYS	0x40028000
#define GPI_05_CTS	(1 << 5)

static volatile uint32_t *gpio;

static int cts_low(void)
{
	return !(gpio[0] & GPI_05_CTS);
}

static void set_break(int on)
{
	ioctl(fd, on ? TIOCSBRK : TIOCCBRK);
}

/* CTS's falling edges as an input device, found by name (event numbers vary) */
static void open_cts(void)
{
	DIR *d = opendir("/dev/input");
	struct dirent *de;

	while (d && cts_fd < 0 && (de = readdir(d))) {
		char p[300], name[64] = "";
		int f;

		if (strncmp(de->d_name, "event", 5))
			continue;
		snprintf(p, sizeof(p), "/dev/input/%s", de->d_name);
		f = open(p, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (f < 0)
			continue;
		if (ioctl(f, EVIOCGNAME(sizeof(name)), name) >= 0 && !strcmp(name, CTS_INPUT_NAME))
			cts_fd = f;
		else
			close(f);
	}
	if (d)
		closedir(d);
	if (cts_fd < 0)
		kmsg("no \"" CTS_INPUT_NAME "\" input device: checking CTS once a second");
}

int line_open(void)
{
	int mem = open("/dev/mem", O_RDONLY | O_SYNC | O_CLOEXEC);

	if (mem < 0) {
		perror("/dev/mem");
		return -1;
	}
	gpio = mmap(NULL, 0x1000, PROT_READ, MAP_SHARED, mem, GPIO_PHYS);
	close(mem);
	if (gpio == MAP_FAILED) {
		perror("mmap");
		return -1;
	}
	fd = open(MODEM_DEV, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		perror(MODEM_DEV);
		return -1;
	}
	at_rest();
	open_cts();
	return 0;
}

#else	/* a simulated modem (sim.c): break and CTS in a shared file, the bytes in a socket */

#include <sys/socket.h>
#include <sys/un.h>

#define CTS_POLL_MS	5

static volatile uint32_t *wire;	/* [0] break on, [1] CTS low */

static int cts_low(void)
{
	return wire[1];
}

static void set_break(int on)
{
	wire[0] = on;
}

int line_open(void)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	int f = open(path("/wire"), O_RDWR | O_CLOEXEC);

	if (f < 0 || (wire = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0)) == MAP_FAILED) {
		perror("wire");
		return -1;
	}
	close(f);
	fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	snprintf(a.sun_path, sizeof(a.sun_path), "%s", path("/wire.sock"));
	if (connect(fd, (struct sockaddr *)&a, sizeof(a))) {
		perror(a.sun_path);
		return -1;
	}
	fcntl(fd, F_SETFL, O_NONBLOCK);
	at_rest();
	return 0;
}

#endif

/* The start: as if a frame had just been sent, for the program before us may have done so */
static void at_rest(void)
{
	set_break(1);
	sent = now();
}

void line_close(void)
{
	if (fd < 0)
		return;
	set_break(1);
	close(fd);
	fd = -1;
}

static uint16_t fcs16(const uint8_t *p, int n)
{
	uint16_t fcs = 0xffff;
	int i;

	while (n--) {
		fcs ^= *p++;
		for (i = 0; i < 8; i++)
			fcs = fcs & 1 ? (fcs >> 1) ^ 0x8408 : fcs >> 1;
	}
	return fcs;
}

/*
 * Received bytes -> frames, finding the next start after bad lengths and checksums. quiet:
 * nothing came for a while, so a frame that is not complete never will be
 */
static uint8_t rx[600];
static int rx_len;
static double rx_at;

static void parse(int quiet)
{
	int n;

	while (rx_len >= 2 || (quiet && rx_len)) {
		n = rx[0] | rx[1] << 8;
		if (rx_len >= 2 && n >= 4 && n <= (int)sizeof(rx) - 2) {
			if (rx_len < n + 2) {
				if (!quiet)
					return;
			} else if (fcs16(rx + 2, n - 2) == (rx[n] | rx[n + 1] << 8)) {
				monitor("rx", rx + 2, n - 2);
				line_received(rx + 2, n - 2);
				rx_len -= n + 2;
				memmove(rx, rx + n + 2, rx_len);
				continue;
			}
		}
		rx_len--;
		memmove(rx, rx + 1, rx_len);
	}
}

void line_send(const uint8_t *payload, int n)
{
	uint16_t fcs = fcs16(payload, n);

	tx[0] = n + 2;
	tx[1] = (n + 2) >> 8;
	memcpy(tx + 2, payload, n);
	tx[n + 2] = fcs;
	tx[n + 3] = fcs >> 8;
	tx_len = n + 4;
	asked = now();
}

static void finished(const char *error)
{
	tx_len = 0;
	line_done(error);
}

void line_run(void)
{
	uint8_t buf[256];
	ssize_t n, i;
	double t;
	int low;

	while ((n = read(fd, buf, sizeof(buf))) > 0) {
		rx_at = now();
		for (i = 0; i < n; i++) {
			rx[rx_len++] = buf[i];
			parse(0);
		}
	}
	if (rx_len && now() - rx_at >= RX_QUIET_S)
		parse(1);
	if (cts_fd >= 0)	/* only the wake-up matters: the level is read below */
		while (read(cts_fd, buf, sizeof(buf)) > 0)
			;

	t = now();
	low = cts_low();
	switch (state) {
	case REST:
		if (tx_len && t - sent >= GAP_S && !low) {
			set_break(0);
			state = WAKING;
			since = t;
		} else if (low && t - sent >= QUIET_S && t - nudged >= NUDGE_GAP_S) {
			set_break(0);
			state = NUDGE;
			since = nudged = t;
		} else if (tx_len && t - asked >= SLEEP_S) {
			finished("the modem does not go to sleep (CTS stays low): nothing sent");
		}
		break;
	case NUDGE:
		if (t - since >= NUDGE_S) {
			set_break(1);
			state = REST;
		}
		break;
	case WAKING:
		if (low) {
			/* returns once the last stop bit is out: the break would cut it off */
			n = write(fd, tx, tx_len);
#ifdef SIM
			usleep(tx_len * 87);	/* 115200 baud */
#endif
			set_break(1);
			monitor("tx", tx + 2, tx_len - 4);
			sent = now();
			state = REST;
			finished(n == tx_len ? NULL : "write to the modem failed");
		} else if (t - since >= WAKE_S) {
			set_break(1);
			state = REST;
			sent = now();
			finished("the modem does not wake up (no CTS): nothing sent");
		}
		break;
	}
}

static int ms_until(double t)
{
	double left = t - now();

	return left > 0 ? (int)(left * 1000) + 1 : 0;
}

static int state_timeout(void)
{
	double t;

	if (state == NUDGE)
		return ms_until(since + NUDGE_S);
	if (state == WAKING)
		return 1;
	if (tx_len)		/* the gap, then looking for CTS high */
		return ms_until(sent + GAP_S) ? : 1;
	if (cts_low()) {
		t = sent + QUIET_S > nudged + NUDGE_GAP_S ? sent + QUIET_S : nudged + NUDGE_GAP_S;
		return ms_until(t);
	}
	return cts_fd >= 0 ? -1 : CTS_POLL_MS;
}

int line_timeout(void)
{
	int ms = state_timeout(), rx_ms;

	if (rx_len) {
		rx_ms = ms_until(rx_at + RX_QUIET_S);
		if (ms < 0 || rx_ms < ms)
			ms = rx_ms;
	}
	return ms;
}

int line_poll(struct pollfd *pfd)
{
	pfd[0] = (struct pollfd){ .fd = fd, .events = POLLIN };
	pfd[1] = (struct pollfd){ .fd = cts_fd, .events = POLLIN };
	return 2;
}
