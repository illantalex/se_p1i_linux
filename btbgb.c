/*
 * btbgb.c -- start the P1i's Bluetooth chip (a Philips BGB204 on UART7) as hci0
 *
 * Usage: btbgb [-r] [SPEED]
 *   Pulses the chip's reset (BT_RST#, GPO_08), puts the HCI line discipline (H4) on
 *   /dev/ttyTX0 and stays until it is killed, which takes hci0 away again and leaves the chip
 *   in reset. The chip starts at 115200 and is told to change to SPEED, 460800 by default:
 *   at 921600 lpc32xx_hs loses received bytes now and then without patch 0126.
 *   -r: only hold the chip in reset (its lowest consumption) and exit.
 *   If PATCH_FILE exists, the chip's firmware patch is loaded from it. That is Symbian's own
 *   PatchFile_2LLP_1_3_PatchId03.fdw (Z:\private\101F7989\HCI), for the BGB204 S02 only.
 *
 * Unlike btattach it asks the kernel to look at the chip's manufacturer, which it needs for
 * this chip's quirk (hci_ldisc.c, manufacturer 37).
 */
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <termios.h>
#include <unistd.h>

#define TTY		"/dev/ttyTX0"
#define PATCH_FILE	"/lib/firmware/bgb204_s02.fdw"
#define PATCH_BLOCK	254
#define GPIO_PHYS	0x40028000
#define P3_OUTP_SET	(0x04 / 4)
#define P3_OUTP_CLR	(0x08 / 4)
#define BT_RST		(1u << 8)

#define N_HCI			15
#define HCIUARTSETPROTO		_IOW('U', 200, int)
#define HCIUARTGETDEVICE	_IOR('U', 202, int)
#define HCIUARTSETFLAGS		_IOW('U', 203, int)
#define HCI_UART_H4		0
#define HCI_UART_VND_DETECT	5

static volatile sig_atomic_t stop;

static void on_signal(int sig)
{
	(void)sig;
	stop = 1;
}

/* The speeds: baud, termios, and the parameter of the Ericsson core's Set_Uart_Baud_Rate */
static const struct speed {
	int baud;
	speed_t code;
	unsigned char param;
} speeds[] = {
	{ 460800, B460800, 0x00 },	/* the default */
	{ 921600, B921600, 0x20 },
	{ 230400, B230400, 0x01 },
	{ 115200, B115200, 0x02 },
};

static int set_speed(int fd, speed_t code)
{
	struct termios t;

	if (tcgetattr(fd, &t) < 0)
		return -1;
	cfmakeraw(&t);
	t.c_cflag |= CLOCAL | CREAD | CRTSCTS;
	cfsetspeed(&t, code);
	return tcsetattr(fd, TCSADRAIN, &t);
}

/* Read LEN bytes; 0, or -1 if they do not come within a second each */
static int read_all(int fd, unsigned char *buf, size_t len)
{
	while (len) {
		struct pollfd p = { .fd = fd, .events = POLLIN };
		ssize_t n;

		if (poll(&p, 1, 1000) <= 0)
			return -1;
		n = read(fd, buf, len);
		if (n <= 0)
			return -1;
		buf += n;
		len -= n;
	}
	return 0;
}

/*
 * Load the firmware patch: blocks of a number and up to 254 bytes, the last one numbered 0xff.
 * The chip answers with a status and the block's number. The patch lasts until the chip's
 * reset line is pulled, HCI_Reset does not remove it. 1 if loaded, 0 without a file, or -1.
 */
static int load_patch(int fd)
{
	unsigned char data[8192], cmd[5 + PATCH_BLOCK], ev[8];
	int file = open(PATCH_FILE, O_RDONLY);
	ssize_t size, pos = 0;
	int block = 0;

	if (file < 0)
		return 0;
	size = read(file, data, sizeof(data));
	close(file);
	if (size <= 0 || size == sizeof(data))
		return -1;

	while (pos < size) {
		int len = size - pos > PATCH_BLOCK ? PATCH_BLOCK : size - pos;

		cmd[0] = 0x01;
		cmd[1] = 0x14;
		cmd[2] = 0xfd;
		cmd[3] = len + 1;
		cmd[4] = pos + len == size ? 0xff : block++;
		memcpy(cmd + 5, data + pos, len);
		if (write(fd, cmd, 5 + len) != 5 + len || read_all(fd, ev, sizeof(ev)) < 0)
			return -1;
		if (ev[4] != cmd[1] || ev[5] != cmd[2] || ev[6] || ev[7] != cmd[4])
			return -1;
		pos += len;
	}
	return 1;
}

/*
 * Send an HCI command with up to one parameter; its status from the reply, or -1. With CODE
 * the host changes its speed in between: the chip answers Set_Uart_Baud_Rate at the new one.
 */
static int hci_cmd(int fd, unsigned int op, int param, speed_t code)
{
	unsigned char cmd[5] = { 0x01, op & 0xff, op >> 8, param >= 0, param & 0xff };
	unsigned char ev[7];

	if (write(fd, cmd, param >= 0 ? 5 : 4) < 0)
		return -1;
	if (code) {
		tcdrain(fd);
		usleep(5000);
		if (set_speed(fd, code) < 0)
			return -1;
	}
	if (read_all(fd, ev, sizeof(ev)) < 0)
		return -1;
	if (ev[0] != 0x04 || ev[1] != 0x0e || ev[4] != cmd[1] || ev[5] != cmd[2])
		return -1;
	return ev[6];
}

int main(int argc, char **argv)
{
	struct sigaction sa = { .sa_handler = on_signal };
	int mem, fd, ret, patched, disc = N_HCI, only_reset = 0;
	const struct speed *speed = speeds;
	volatile uint32_t *gpio;
	sigset_t set, old;
	size_t i;

	if (argc > 1 && !strcmp(argv[1], "-r")) {
		only_reset = 1;
	} else if (argc > 1) {
		for (i = 0; i < sizeof(speeds) / sizeof(*speeds); i++)
			if (speeds[i].baud == atoi(argv[1]))
				break;
		if (i == sizeof(speeds) / sizeof(*speeds)) {
			fprintf(stderr, "usage: btbgb [-r] [115200|230400|460800|921600]\n");
			return 1;
		}
		speed = &speeds[i];
	}

	mem = open("/dev/mem", O_RDWR | O_SYNC);
	if (mem < 0) {
		perror("/dev/mem");
		return 1;
	}
	gpio = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, mem, GPIO_PHYS);
	if (gpio == MAP_FAILED) {
		perror("mmap");
		return 1;
	}

	fd = open(TTY, O_RDWR | O_NOCTTY);
	if (fd < 0) {
		perror(TTY);
		return 1;
	}
	if (ioctl(fd, TIOCEXCL) < 0) {
		perror("TIOCEXCL");
		return 1;
	}
	gpio[P3_OUTP_CLR] = BT_RST;
	if (only_reset)
		return 0;

	if (set_speed(fd, B115200) < 0) {
		perror("tcsetattr");
		return 1;
	}
	usleep(50000);
	gpio[P3_OUTP_SET] = BT_RST;
	usleep(700000);
	tcflush(fd, TCIOFLUSH);

	if (speed->code != B115200) {
		ret = hci_cmd(fd, 0xfc09, speed->param, speed->code);
		if (ret) {
			fprintf(stderr, "the chip refuses %d baud (%d)\n", speed->baud, ret);
			gpio[P3_OUTP_CLR] = BT_RST;
			return 1;
		}
	}
	patched = load_patch(fd);
	if (patched < 0) {
		fprintf(stderr, "the chip refuses the patch " PATCH_FILE "\n");
		gpio[P3_OUTP_CLR] = BT_RST;
		return 1;
	}
	ret = hci_cmd(fd, 0x0c03, -1, 0);	/* Reset */
	if (ret) {
		fprintf(stderr, "no answer at %d baud (%d)\n", speed->baud, ret);
		gpio[P3_OUTP_CLR] = BT_RST;
		return 1;
	}

	/* Signals only while waiting below, so that none is missed */
	sigemptyset(&set);
	sigaddset(&set, SIGINT);
	sigaddset(&set, SIGTERM);
	sigaddset(&set, SIGHUP);
	sigprocmask(SIG_BLOCK, &set, &old);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);

	if (ioctl(fd, TIOCSETD, &disc) < 0 ||
	    ioctl(fd, HCIUARTSETFLAGS, 1 << HCI_UART_VND_DETECT) < 0 ||
	    ioctl(fd, HCIUARTSETPROTO, HCI_UART_H4) < 0) {
		perror("HCI line discipline");
		gpio[P3_OUTP_CLR] = BT_RST;
		return 1;
	}
	printf("hci%d at %d baud%s\n", ioctl(fd, HCIUARTGETDEVICE, NULL), speed->baud,
	       patched ? ", patched" : "");
	fflush(stdout);

	while (!stop)
		sigsuspend(&old);

	disc = N_TTY;
	ioctl(fd, TIOCSETD, &disc);
	gpio[P3_OUTP_CLR] = BT_RST;
	return 0;
}
