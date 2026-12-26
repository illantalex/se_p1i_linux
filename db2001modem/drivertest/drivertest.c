// SPDX-License-Identifier: GPL-2.0-or-later
/* Tests of /dev/db2001-modem against simmodem.ko; runs in the virtual machine (vmtest.sh) */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define DEV	"/dev/db2001-modem"
#define PARAM	"/sys/module/simmodem/parameters/"

static int failed;

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void check(const char *what, int ok, double number)
{
	printf("  %s %s (%.3f)\n", ok ? "ok  " : "FAIL", what, number);
	failed += !ok;
}

static void set(const char *name, const char *value)
{
	char p[100];
	int fd;

	snprintf(p, sizeof(p), PARAM "%s", name);
	fd = open(p, O_WRONLY);
	if (fd < 0 || write(fd, value, strlen(value)) < 0)
		perror(p);
	close(fd);
}

static int get(const char *name)
{
	char p[100], b[20] = "";
	int fd;

	snprintf(p, sizeof(p), PARAM "%s", name);
	fd = open(p, O_RDONLY);
	if (read(fd, b, sizeof(b) - 1) < 0)
		perror(p);
	close(fd);
	return atoi(b);
}

static uint16_t fcs16(const uint8_t *p, int n)
{
	uint16_t f = 0xffff;
	int i;

	while (n--)
		for (f ^= *p++, i = 0; i < 8; i++)
			f = f & 1 ? (f >> 1) ^ 0x8408 : f >> 1;
	return f;
}

/* An OPA request with that much payload (26 or more) */
static int request(uint8_t *f, uint32_t id, int n)
{
	memset(f, 0, n + 4);
	f[0] = n + 2;
	f[1] = (n + 2) >> 8;
	f[2] = 22;
	f[4] = 8;
	memcpy(f + 12, &id, 4);
	f[24] = 27;
	f[n + 2] = fcs16(f + 2, n);
	f[n + 3] = fcs16(f + 2, n) >> 8;
	return n + 4;
}

/* Bytes read within that time, at most until "want" are there */
static int receive(int fd, uint8_t *b, int want, double seconds)
{
	double end = now() + seconds;
	int got = 0, n;

	while (got < want && now() < end) {
		struct pollfd p = { .fd = fd, .events = POLLIN };

		if (poll(&p, 1, (end - now()) * 1000 + 1) <= 0)
			break;
		n = read(fd, b + got, want - got);
		if (n > 0)
			got += n;
	}
	return got;
}

#define REPLY	26		/* bytes of a reply to request() */
#define NOTIFY	"16000c000000040000000900000003000000" "2d00000000"
#define NOTIFY_LEN 27

static void test_basic(void)
{
	uint8_t f[300], b[300];
	int fd = open(DEV, O_RDWR), n, i, frames = get("frames");
	double t;

	n = request(f, 1, 27);
	f[5]++;
	check("wrong checksum: EINVAL", write(fd, f, n) == -1 && errno == EINVAL, errno);
	f[5]--;
	check("half a frame: EINVAL", write(fd, f, n - 1) == -1 && errno == EINVAL, errno);
	check("two frames: EINVAL", write(fd, f, n + 5) == -1 && errno == EINVAL, errno);
	check("too long: EINVAL", write(fd, f, 300) == -1 && errno == EINVAL, errno);
	check("nothing: EINVAL", write(fd, f, 0) == -1 && errno == EINVAL, errno);
	check("nothing was sent", get("frames") == frames, get("frames"));
	check("a second user: EBUSY", open(DEV, O_RDWR) == -1 && errno == EBUSY, errno);
	t = now();
	for (i = 0; i < 10; i++) {
		n = request(f, 100 + i, i % 2 ? 252 : 27);
		if (write(fd, f, n) != n)
			break;
		if (receive(fd, b, REPLY, 1) != REPLY || memcmp(b + 12, f + 12, 4))
			break;
	}
	t = now() - t;
	check("ten frames, each answered", i == 10, i);
	check("in 3 to 4 s", t > 2.7 && t < 4, t);
	usleep(1200 * 1000);
	check("then STOP mode is allowed", get("qos") == 0, get("qos"));
	close(fd);
	check("rules kept", get("violations") == 0, get("violations"));
}

static void test_nonblock(void)
{
	uint8_t f[300], b[300];
	int fd = open(DEV, O_RDWR | O_NONBLOCK), n, r;
	struct pollfd p = { .fd = fd, .events = POLLOUT };
	double t = now();

	n = request(f, 1, 200);
	r = write(fd, f, n);
	check("write returns at once", r == n && now() - t < 0.05, now() - t);
	check("the next one: EAGAIN", write(fd, f, n) == -1 && errno == EAGAIN, errno);
	check("poll says not yet", poll(&p, 1, 0) == 0, p.revents);
	r = poll(&p, 1, 2000);
	check("poll says when it is out", r == 1 && p.revents == POLLOUT, now() - t);
	check("the answer", receive(fd, b, REPLY, 1) == REPLY, 0);
	set("delay_ms", "900");
	n = request(f, 2, 27);
	r = write(fd, f, n);
	check("an answer after 0.9 s is not lost", receive(fd, b, REPLY, 2) == REPLY && !get("lost"), get("lost"));
	set("delay_ms", "12");
	close(fd);
}

static void test_notification(void)
{
	uint8_t f[300], b[300];
	int fd = open(DEV, O_RDWR | O_NONBLOCK), n, i, wakes, got;
	double t;

	usleep(1300 * 1000);
	wakes = get("wakes");
	set("notify", NOTIFY);
	t = now();
	got = receive(fd, b, NOTIFY_LEN, 2);
	check("a notification while at rest", got == NOTIFY_LEN && now() - t < 0.2, now() - t);
	usleep(1000 * 1000);
	check("with one wake-up", get("wakes") == wakes + 1, get("wakes") - wakes);
	/* notifications and frames at the same time */
	for (i = got = 0; i < 6; i++) {
		set("notify", NOTIFY);
		usleep((i * 37 % 60) * 1000);
		n = request(f, i, 27);
		while (write(fd, f, n) != n && errno == EAGAIN)
			usleep(5000);
		got += receive(fd, b, REPLY + NOTIFY_LEN, 2.5);
	}
	check("frames and notifications crossing: all there", got == 6 * (REPLY + NOTIFY_LEN), got);
	check("nothing lost, rules kept", !get("lost") && !get("violations"), get("violations"));
	close(fd);
}

static void test_errors(void)
{
	uint8_t f[300], b[300];
	int fd = open(DEV, O_RDWR), n = request(f, 1, 27), r, frames = get("frames");
	struct pollfd p = { .events = POLLOUT };
	double t = now();

	set("deaf", "1");
	r = write(fd, f, n);
	check("does not wake up: ETIMEDOUT after 3 s", r == -1 && errno == ETIMEDOUT && now() - t < 3.6, now() - t);
	close(fd);
	p.fd = fd = open(DEV, O_RDWR | O_NONBLOCK);
	t = now();
	r = write(fd, f, n);
	poll(&p, 1, 5000);
	check("O_NONBLOCK: POLLERR", r == n && p.revents & POLLERR, now() - t);
	check("read says why", read(fd, b, 10) == -1 && errno == ETIMEDOUT, errno);
	check("once", read(fd, b, 10) == -1 && errno == EAGAIN, errno);
	set("deaf", "0");
	check("nothing was sent", get("frames") == frames, get("frames") - frames);
	r = write(fd, f, n);
	check("works again", r == n && receive(fd, b, REPLY, 2) == REPLY, r);
	close(fd);

	fd = open(DEV, O_RDWR);
	set("stuck", "1");
	r = write(fd, f, n);
	t = now();
	r = write(fd, f, n);
	check("does not go to sleep: EBUSY after 5 s", r == -1 && errno == EBUSY && now() - t < 5.6, now() - t);
	set("stuck", "0");
	usleep(50 * 1000);
	set("violations", "0");		/* the wake-ups while it was stuck */
	close(fd);
}

static void test_close(void)
{
	uint8_t f[300], b[300];
	int fd, i, n = request(f, 1, 252), st;
	double t, worst = 0;
	pid_t pid;

	for (i = 0; i < 12; i++) {
		fd = open(DEV, O_RDWR | O_NONBLOCK);
		if (write(fd, f, n) != n)
			check("write", 0, errno);
		usleep(i * 30 * 1000);		/* before, in the middle of and after the frame */
		t = now();
		close(fd);
		if (now() - t > worst)
			worst = now() - t;
	}
	check("closed at any moment: quickly", worst < 0.4, worst);
	for (i = 0; i < 6; i++) {
		pid = fork();
		if (!pid) {
			fd = open(DEV, O_RDWR);
			for (;;)
				if (write(fd, f, n) < 0)
					_exit(1);
		}
		usleep((330 + i * 11) * 1000);
		kill(pid, SIGKILL);
		waitpid(pid, &st, 0);
	}
	fd = open(DEV, O_RDWR);
	n = request(f, 77, 27);
	check("after killed programs it still answers", write(fd, f, n) == n &&
	      receive(fd, b, 300, 0.5) >= REPLY, get("frames"));
	close(fd);
	check("rules kept", get("violations") == 0, get("violations"));
}

static int drain(int fd)
{
	uint8_t b[300];
	int n, all = 0;

	while ((n = receive(fd, b, sizeof(b), 1.8)))
		all += n;
	return all;
}

/* Everything at once for a while, with the processor busy */
static void test_random(double seconds)
{
	uint8_t f[300], b[300];
	int fd = -1, sent = 0, notes = 0, bytes = 0, n, i, hogs[3];
	double end = now() + seconds;

	for (i = 0; i < 3; i++)
		if (!(hogs[i] = fork()))
			for (;;)
				;
	srand(1);
	while (now() < end) {
		if (fd < 0)
			fd = open(DEV, O_RDWR | (rand() % 2 ? O_NONBLOCK : 0));
		if (rand() % 3 == 0) {
			set("notify", NOTIFY);
			notes++;
		}
		n = request(f, sent, 26 + rand() % 227);
		if (write(fd, f, n) == n)
			sent++;
		usleep(rand() % 100 * 1000);
		bytes += receive(fd, b, sizeof(b), 0.05);
		if (rand() % 20 == 0) {
			bytes += drain(fd);	/* what is still to come */
			close(fd);
			fd = -1;
		}
	}
	if (fd >= 0) {
		bytes += drain(fd);
		close(fd);
	}
	for (i = 0; i < 3; i++) {
		kill(hogs[i], SIGKILL);
		waitpid(hogs[i], NULL, 0);
	}
	printf("       %d frames, %d notifications\n", sent, notes);
	check("under load: every byte there", bytes == sent * REPLY + notes * NOTIFY_LEN,
	      bytes - sent * REPLY - notes * NOTIFY_LEN);
	check("nothing lost, rules kept", !get("lost") && !get("violations"), get("violations"));
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	if (argc > 1 && !strcmp(argv[1], "random")) {
		test_random(40);
	} else {
		puts("basic"), test_basic();
		puts("nonblock"), test_nonblock();
		puts("notification"), test_notification();
		puts("errors"), test_errors();
		puts("close"), test_close();
	}
	printf(failed ? "%d FAILED\n" : "all ok\n", failed);
	return failed != 0;
}
