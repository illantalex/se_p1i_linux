/*
 * btbgb.c -- start the P1i's Bluetooth chip (a Philips BGB204 on UART7) as hci0
 *
 * Usage: btbgb [-o] [-x COMMAND] [SPEED]
 *   Resets the chip (if need be by BT_RST#, GPO_08), puts the HCI line discipline (H4) on
 *   /dev/ttyTX0 and stays until it is killed, which takes hci0 away again and switches the
 *   chip off. The chip starts at 115200 and is told to change to SPEED, 460800 by default:
 *   at 921600 lpc32xx_hs loses received bytes now and then without patch 0126.
 *   While it stays it watches for a lost chip and starts it again, as a new hci0. It also
 *   prints each connection and why it ended.
 *   -x: run COMMAND with sh in the background each time hci0 is there.
 *   -o: only switch the chip off and exit.
 *   If PATCH_FILE exists, the chip's firmware patch is loaded from it. That is Symbian's own
 *   PatchFile_2LLP_1_3_PatchId03.fdw (Z:\private\101F7989\HCI), for the BGB204 S02 only.
 *
 * Unlike btattach it asks the kernel to look at the chip's manufacturer, which it needs for
 * this chip's quirk (hci_ldisc.c, manufacturer 37).
 *
 * The chip can restart by itself ("hardware error 0x20"). It is then back at 115200 baud and
 * without its patch, so the kernel's own attempt to reset it cannot reach it.
 *
 * Fresh from its reset, or held in it, the chip keeps the Wi-Fi chip from sending: that one then
 * finds networks but joins none. So the chip is told to share the air, and "off" is a chip that
 * runs and shares it, as under Symbian. A warm restart does not change the chip's state.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <net/if.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <termios.h>
#include <time.h>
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

/* From the kernel's hci_sock.h, so that libbluetooth is not needed */
#define BTPROTO_HCI		1
#define SOL_HCI			0
#define HCI_FILTER		2
#define HCIGETDEVINFO		_IOR('H', 211, int)
#define HCI_EVENT_PKT		4
#define EVT_CONN_COMPLETE	0x03
#define EVT_DISCONN_COMPLETE	0x05
#define EVT_HARDWARE_ERROR	0x10

struct sockaddr_hci {
	unsigned short family, dev, channel;
};

struct hci_filter {
	uint32_t type_mask, event_mask[2];
	uint16_t opcode;
};

struct hci_dev_info {
	uint16_t dev_id;
	char name[8];
	uint8_t bdaddr[6];
	uint32_t flags;
	uint8_t type, features[8];
	uint32_t pkt_type, link_policy, link_mode;
	uint16_t acl_mtu, acl_pkts, sco_mtu, sco_pkts;
	struct {
		uint32_t err_rx, err_tx, cmd_tx, evt_rx, acl_tx, acl_rx, sco_tx, sco_rx;
		uint32_t byte_rx, byte_tx;
	} stat;
};

#define WATCH_S		2	/* look at the counters this often */
#define SILENT_S	4	/* silent for so long after something was sent: ask, or give up */
#define START_TRIES	5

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

/* Take the Wi-Fi interface down, or up again if it was up before */
static void wifi(int up)
{
	static int was_up;
	struct ifreq ifr = { .ifr_name = "wlan0" };
	int sock = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);

	if (sock < 0)
		return;
	if (ioctl(sock, SIOCGIFFLAGS, &ifr) == 0) {
		if (!up && (ifr.ifr_flags & IFF_UP)) {
			was_up = 1;
			ifr.ifr_flags &= ~IFF_UP;
			ioctl(sock, SIOCSIFFLAGS, &ifr);
		} else if (up && was_up) {
			was_up = 0;
			ifr.ifr_flags |= IFF_UP;
			ioctl(sock, SIOCSIFFLAGS, &ifr);
			printf("Wi-Fi restarted\n");
		}
	}
	close(sock);
}

/*
 * Bring the chip to 115200 baud, just reset. With PULSE, or if it does not answer there, by its
 * reset line. It then blocks Wi-Fi until chip_share(), which can hang that chip: so wlan0 goes
 * down before, and the caller brings it up again.
 */
static int chip_reset(int fd, volatile uint32_t *gpio, int pulse)
{
	if (set_speed(fd, B115200) < 0) {
		perror("tcsetattr");
		return -1;
	}
	tcflush(fd, TCIOFLUSH);
	if (!pulse && hci_cmd(fd, 0x0c03, -1, 0) == 0)
		return 0;

	wifi(0);
	gpio[P3_OUTP_CLR] = BT_RST;
	usleep(50000);
	gpio[P3_OUTP_SET] = BT_RST;
	usleep(700000);
	tcflush(fd, TCIOFLUSH);
	return hci_cmd(fd, 0x0c03, -1, 0) ? -1 : 0;
}

/*
 * Share the air with the Wi-Fi chip, as Symbian does whenever the chip runs. The chip refuses
 * this (0x0c) once there is a connection. 0xfc4e goes with it, its meaning is unknown.
 */
static int chip_share(int fd)
{
	return hci_cmd(fd, 0xfc4a, 0x01, 0) || hci_cmd(fd, 0xfc4e, 0x0f, 0);
}

/* What Symbian sends when Bluetooth is switched off. SPEED is the chip's, if known */
static int chip_off(int fd, volatile uint32_t *gpio, const struct speed *speed)
{
	int ret;

	if (speed && set_speed(fd, speed->code) == 0) {
		tcflush(fd, TCIOFLUSH);
		hci_cmd(fd, 0xfc09, 0x02, B115200);
	}
	ret = chip_reset(fd, gpio, 0) < 0 || chip_share(fd) ||
	      hci_cmd(fd, 0x0c1a, 0x00, 0);	/* Write_Scan_Enable: none */
	if (ret)
		fprintf(stderr, "the chip is not switched off properly, Wi-Fi may not connect\n");
	wifi(1);
	return ret ? -1 : 0;
}

/* Bring the chip to SPEED, patch it and make it hciN; N, or -1 */
static int chip_setup(int fd, const struct speed *speed)
{
	int ret, dev, patched, disc = N_HCI;

	if (chip_share(fd))
		fprintf(stderr, "the chip does not share the air, Wi-Fi will not work\n");
	if (speed->code != B115200) {
		ret = hci_cmd(fd, 0xfc09, speed->param, speed->code);
		if (ret) {
			fprintf(stderr, "the chip refuses %d baud (%d)\n", speed->baud, ret);
			return -1;
		}
	}
	patched = load_patch(fd);
	if (patched < 0) {
		fprintf(stderr, "the chip refuses the patch " PATCH_FILE "\n");
		return -1;
	}
	ret = hci_cmd(fd, 0x0c03, -1, 0);	/* Reset */
	if (ret) {
		fprintf(stderr, "no answer at %d baud (%d)\n", speed->baud, ret);
		return -1;
	}

	/*
	 * Connect call links to the chip's PCM lines, which the DSP and the modem use too. Only
	 * before the first link since the chip's reset: after one it has stopped the lines' clock,
	 * for calls at the ear as well, until the next reset by BT_RST#.
	 */
	if (hci_cmd(fd, 0xfc07, 0x01, 0))
		fprintf(stderr, "the chip refuses its PCM lines, calls will be silent\n");

	if (ioctl(fd, TIOCSETD, &disc) < 0 ||
	    ioctl(fd, HCIUARTSETFLAGS, 1 << HCI_UART_VND_DETECT) < 0 ||
	    ioctl(fd, HCIUARTSETPROTO, HCI_UART_H4) < 0) {
		perror("HCI line discipline");
		return -1;
	}
	dev = ioctl(fd, HCIUARTGETDEVICE, NULL);
	printf("hci%d at %d baud%s\n", dev, speed->baud, patched ? ", patched" : "");
	return dev;
}

static void run(const char *command)
{
	sigset_t none;

	if (fork())
		return;
	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, NULL);
	signal(SIGCHLD, SIG_DFL);
	setsid();
	execl("/bin/sh", "sh", "-c", command, (char *)NULL);
	_exit(127);
}

static time_t now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec;
}

/*
 * Print a connection's start or end with the time; the reasons are those of the HCI errors.
 * "By the other side" is also what comes when bluetoothd disconnects: it closes the channels
 * first, and the headphones then end the connection.
 */
static void print_link(const unsigned char *ev, int len)
{
	const char *why = "";
	time_t t = time(NULL);
	char when[20];

	if (len < 7 || ev[3])
		return;
	strftime(when, sizeof(when), "%F %T", localtime(&t));
	if (ev[1] == EVT_CONN_COMPLETE) {
		printf("%s connected\n", when);
		return;
	}
	if (ev[6] == 0x08)
		why = ", the other side is no longer heard";
	else if (ev[6] >= 0x13 && ev[6] <= 0x15)
		why = ", by the other side";
	else if (ev[6] == 0x16)
		why = ", by the phone";
	printf("%s disconnected: reason 0x%02x%s\n", when, ev[6], why);
}

/*
 * Wait until a signal comes (0) or the chip of hciDEV is lost (1). Lost is a Hardware_Error
 * event, or a chip that is sent something and stays silent. Silence alone can be a peer out
 * of reach, whose packets are not acknowledged, so the chip is asked for its version first.
 * It is asked whenever silence follows traffic, once: what a lost chip was sent last may
 * already be in the counters when its last event is, and the kernel then sends no more.
 * While hciDEV is down only the kernel's attempts to open it send anything.
 */
static int watch(int dev, const sigset_t *mask)
{
	static const unsigned char ask[4] = { 0x01, 0x01, 0x10, 0x00 };
	struct sockaddr_hci addr = { .family = AF_BLUETOOTH, .dev = dev };
	struct hci_filter filter = {
		.type_mask = 1 << HCI_EVENT_PKT,
		.event_mask = { 1 << EVT_CONN_COMPLETE | 1 << EVT_DISCONN_COMPLETE |
				1 << EVT_HARDWARE_ERROR },
	};
	struct hci_dev_info di = { .dev_id = dev };
	uint32_t evt = 0, sent = 0, up = 0;
	time_t since = 0;
	int asked = 0, traffic = 0, ret = -1;
	int sock = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);

	if (sock < 0 || setsockopt(sock, SOL_HCI, HCI_FILTER, &filter, sizeof(filter)) < 0 ||
	    bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		perror("HCI socket, a lost chip will not be noticed");
		while (!stop)
			sigsuspend(mask);
		ret = 0;
	}

	while (ret < 0) {
		struct pollfd p = { .fd = sock, .events = POLLIN };
		struct timespec wait = { .tv_sec = WATCH_S };
		unsigned char ev[260];
		int n = ppoll(&p, 1, &wait, mask);

		if (stop) {
			ret = 0;
		} else if (n > 0) {
			n = read(sock, ev, sizeof(ev));
			if (n >= 4 && ev[1] != EVT_HARDWARE_ERROR) {
				print_link(ev, n);
				continue;
			}
			if (n >= 4)
				printf("lost: hardware error 0x%02x\n", ev[3]);
			else
				printf("lost: hci%d is gone\n", dev);
			ret = 1;
		} else if (n == 0 && ioctl(sock, HCIGETDEVINFO, &di) == 0) {
			uint32_t tx = di.stat.cmd_tx + di.stat.acl_tx + di.stat.sco_tx;

			if (di.stat.evt_rx != evt || (di.flags & 1) != up) {
				/* Nothing but the answer to the question is no traffic */
				traffic = up && (di.flags & 1) && !(asked && tx == sent + 1);
				evt = di.stat.evt_rx;
				up = di.flags & 1;
				sent = tx;
				since = 0;
				asked = 0;
			} else if (!traffic && tx == sent) {
				continue;
			} else if (!since) {
				since = now();
			} else if (now() - since >= SILENT_S) {
				if (asked || !up) {
					printf("lost: no answer\n");
					ret = 1;
				} else if (write(sock, ask, sizeof(ask)) < 0) {
					perror("asking the chip");
				}
				sent = tx;
				asked = 1;
				traffic = 1;
				since = now();
			}
		}
	}
	if (sock >= 0)
		close(sock);
	return ret;
}

int main(int argc, char **argv)
{
	struct sigaction sa = { .sa_handler = on_signal };
	int mem, fd, opt, dev, tries = 0, pulse = 0, disc = N_TTY, only_off = 0;
	const struct speed *speed = speeds;
	const char *command = NULL;
	volatile uint32_t *gpio;
	sigset_t set, old;
	size_t i;

	while ((opt = getopt(argc, argv, "ox:")) != -1) {
		if (opt == 'o')
			only_off = 1;
		else if (opt == 'x')
			command = optarg;
		else
			goto usage;
	}
	if (optind < argc) {
		for (i = 0; i < sizeof(speeds) / sizeof(*speeds); i++)
			if (speeds[i].baud == atoi(argv[optind]))
				break;
		if (i == sizeof(speeds) / sizeof(*speeds))
			goto usage;
		speed = &speeds[i];
	}

	mem = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
	if (mem < 0) {
		perror("/dev/mem");
		return 1;
	}
	gpio = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, mem, GPIO_PHYS);
	if (gpio == MAP_FAILED) {
		perror("mmap");
		return 1;
	}

	fd = open(TTY, O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (fd < 0) {
		perror(TTY);
		return 1;
	}
	/* Root may open it all the same: a second btbgb would reset the first one's chip */
	if (flock(fd, LOCK_EX | LOCK_NB) < 0) {
		fprintf(stderr, "btbgb is running already\n");
		return 1;
	}
	if (ioctl(fd, TIOCEXCL) < 0) {
		perror("TIOCEXCL");
		return 1;
	}
	if (only_off)
		return chip_off(fd, gpio, NULL) < 0;

	/* Signals only while waiting in watch(), so that none is missed */
	sigemptyset(&set);
	sigaddset(&set, SIGINT);
	sigaddset(&set, SIGTERM);
	sigaddset(&set, SIGHUP);
	sigprocmask(SIG_BLOCK, &set, &old);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	signal(SIGCHLD, SIG_IGN);
	setvbuf(stdout, NULL, _IOLBF, 0);

	do {
		dev = chip_reset(fd, gpio, pulse) < 0 ? -1 : chip_setup(fd, speed);
		wifi(1);
		pulse = 1;	/* from now on only a lost or refusing chip comes here again */
		if (dev >= 0) {
			tries = 0;
			if (command)
				run(command);
			if (!watch(dev, &old))
				stop = 1;
		} else if (++tries == START_TRIES) {
			stop = 1;
		} else {
			sleep(1);
		}
		ioctl(fd, TIOCSETD, &disc);
		sigpending(&set);
		if (sigismember(&set, SIGINT) || sigismember(&set, SIGTERM) ||
		    sigismember(&set, SIGHUP))
			stop = 1;
	} while (!stop);

	return chip_off(fd, gpio, dev < 0 ? NULL : speed) < 0 || dev < 0;

usage:
	fprintf(stderr, "usage: btbgb [-o] [-x COMMAND] [115200|230400|460800|921600]\n");
	return 1;
}
