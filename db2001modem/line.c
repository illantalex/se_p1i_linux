// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * The line to the DB2001 modem: CAIF frames through /dev/db2001-modem.
 *
 * Frame: length (16-bit LE, payload + 2) | payload | FCS-16 (PPP) of the payload.
 *
 * The driver (drivers/misc/db2001-modem.c in the kernel) takes one whole frame per write and
 * keeps the modem's rules: waking it up, the pauses between frames, and the wake-up when the
 * modem has something to send. Here: O_NONBLOCK, so a write returns at once, EPOLLOUT says that
 * the frame is out, and a read fails with the reason if it was not sent.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "modem.h"

#define MODEM_DEV	"/dev/db2001-modem"
#define RX_QUIET_S	0.1	/* a frame's bytes follow each other without gaps */
#define RETRY_MS	10	/* the driver still has the frame before */

static int fd = -1;
static uint8_t tx[PAYLOAD_MAX + 4];
static int tx_len;		/* 0: nothing to send */
static int written;		/* the driver has it */

#ifndef SIM

int line_open(void)
{
	fd = open(MODEM_DEV, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		perror(MODEM_DEV);
		return -1;
	}
	return 0;
}

#else	/* test.py: a socket instead of the driver */

#include <sys/socket.h>
#include <sys/un.h>

int line_open(void)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };

	fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	snprintf(a.sun_path, sizeof(a.sun_path), "%s", path("/wire.sock"));
	if (connect(fd, (struct sockaddr *)&a, sizeof(a))) {
		perror(a.sun_path);
		return -1;
	}
	fcntl(fd, F_SETFL, O_NONBLOCK);
	return 0;
}

#endif

void line_close(void)
{
	if (fd >= 0)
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

static void finished(int error)
{
	static char other[80];

	if (!error)
		monitor("tx", tx + 2, tx_len - 4);
	tx_len = written = 0;
	if (error)
		snprintf(other, sizeof(other), "frame not sent: %s", strerror(error));
	line_done(!error ? NULL :
		  error == EBUSY ? "the modem does not go to sleep (CTS stays low): nothing sent" :
		  error == ETIMEDOUT ? "the modem does not wake up (no CTS): nothing sent" : other);
}

static void write_frame(void)
{
	ssize_t n;

	if (!tx_len || written)
		return;
	n = write(fd, tx, tx_len);
	if (n == tx_len)
		written = 1;
	else if (n >= 0 || errno != EAGAIN)
		finished(n < 0 ? errno : EIO);
}

static void check_sent(void)
{
	struct pollfd p = { .fd = fd, .events = POLLOUT };

	/* with POLLERR a read tells why not */
	if (written && poll(&p, 1, 0) > 0 && !(p.revents & POLLERR) && (p.revents & POLLOUT))
		finished(0);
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
	written = 0;
	write_frame();
}

void line_run(void)
{
	uint8_t buf[256];
	ssize_t n, i;

	while ((n = read(fd, buf, sizeof(buf))) > 0 ||
	       (n < 0 && errno != EAGAIN && errno != EINTR && written)) {
		if (n < 0) {
			finished(errno);
			continue;
		}
		/* the answer comes after the frame is out, but both may be new to us */
		check_sent();
		rx_at = now();
		for (i = 0; i < n; i++) {
			rx[rx_len++] = buf[i];
			parse(0);
		}
	}
	check_sent();
	if (rx_len && now() - rx_at >= RX_QUIET_S)
		parse(1);
	write_frame();
}

int line_timeout(void)
{
	double left;

	if (tx_len && !written)
		return RETRY_MS;
	if (!rx_len)
		return -1;
	left = rx_at + RX_QUIET_S - now();
	return left > 0 ? (int)(left * 1000) + 1 : 0;
}

int line_poll(struct pollfd *pfd)
{
	pfd[0] = (struct pollfd){ .fd = fd, .events = POLLIN | (written ? POLLOUT : 0) };
	return 1;
}
