/*
 * p1iusb.c -- switch the P1i's Fast-Port between USB device and host, and run an LTE modem's network
 *
 * Usage: p1iusb [-n]
 *   Stays until it is killed. -n: only print what it sees and would do.
 *
 * Device mode is the Ethernet gadget (the network to a PC), host mode is for a self-powered device such as
 * an LTE modem. Every 2 s it looks at the USB transceiver (register 8: bits 0-1 VBUS / session valid, bit 2
 * D+ high):
 *   device, no VBUS, the device controller not in a VBUS session (its charge line GPO_13 low: in device
 *     mode the transceiver's VBUS bits are not reliable) and D+ pulled up (twice in a row) -> host:
 *     lpc32xx_udc unbound, usb-ohci bound to the host node (driver_override: the node matches no driver);
 *   host, VBUS (a PC) -> device at once; host with nothing attached for 30 s -> device.
 * After a switch the mode is held for 10 s. Switches are logged in /run/p1i-usbmode.log.
 * Device is the default: with the host bound, the SoC's STOP mode is kept off.
 *
 * With a modem's interface there (usb0 from rndis_host or cdc_ether, e.g. a SIMCom A7672E) it runs udhcpc on
 * it, and starts over when the modem is replugged. With pnx4008-p1i-host.dtb, which has no device side, or an
 * older device tree without the host node it does only that.
 *
 * It was two shell scripts before. They started 2.4 programs a second, which cost 2.3 mA of 19.5 mA with the
 * display off. This one starts none while nothing changes.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <net/if.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PLATFORM	"/sys/bus/platform"
#define UDC		"31020000.usbd"
#define HCD		"31020000.ohci"
#define LOG		"/run/p1i-usbmode.log"
#define NETIF		"usb0"
#define NETDEV		"/sys/class/net/" NETIF
#define BUSYBOX		"/usr/local/bin/busybox"

#define ISP_BUS		"/dev/i2c-2"	/* the USB transceiver */
#define ISP_ADDR	0x2c
#define ISP_INT_SRC	8
#define ISP_VBUS	3		/* VBUS valid, session valid */
#define ISP_DP_HIGH	4

#define GPIO_BASE	0x40028000
#define P3_OUTP_STATE	0x0c
#define GPO_13		(1u << 13)	/* set by lpc32xx_udc in a VBUS session */

#define TICK_S		2
#define UP_TICKS	2
#define IDLE_TICKS	15
#define HOLD_TICKS	5
#define DHCP_PAUSE	3		/* ticks before udhcpc is started again */

enum action { STAY, TO_HOST, TO_DEVICE_VBUS, TO_DEVICE_IDLE };

struct state {
	int up, idle, hold;
};

/* One look at the port. attached: a device on the host's root hub. */
static enum action decide(struct state *s, int host, int isp, int session, int attached)
{
	enum action a = STAY;

	if (host) {
		if (isp & ISP_VBUS)
			a = TO_DEVICE_VBUS;
		else if (attached)
			s->idle = 0;
		else if (++s->idle >= IDLE_TICKS)
			a = TO_DEVICE_IDLE;
	} else if (!(isp & ISP_VBUS) && !session && (isp & ISP_DP_HIGH)) {
		if (++s->up >= UP_TICKS)
			a = TO_HOST;
	} else {
		s->up = 0;
	}

	if (a != STAY) {
		s->up = s->idle = 0;
		s->hold = HOLD_TICKS;
	}
	return a;
}

#ifndef P1IUSB_TEST
static volatile sig_atomic_t quit;

static void on_signal(int sig)
{
	(void)sig;
	quit = 1;
}

static void __attribute__((format(printf, 1, 2))) note(const char *fmt, ...)
{
	struct timespec t;
	va_list ap;
	FILE *f = fopen(LOG, "ae");

	if (!f)
		return;
	clock_gettime(CLOCK_BOOTTIME, &t);
	fprintf(f, "%ld.%02ld ", (long)t.tv_sec, t.tv_nsec / 10000000);
	va_start(ap, fmt);
	vfprintf(f, fmt, ap);
	va_end(ap);
	fputc('\n', f);
	fclose(f);
}

static void put(const char *path, const char *text)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC);

	if (fd < 0 || write(fd, text, strlen(text)) < 0)
		note("%s: %s", path, strerror(errno));
	if (fd >= 0)
		close(fd);
}

static pid_t start(char *const argv[])
{
	pid_t parent = getpid(), pid = fork();

	if (pid)
		return pid;
	prctl(PR_SET_PDEATHSIG, SIGTERM);
	prctl(PR_SET_TIMERSLACK, 50000UL);	/* inherited: back to the usual value */
	if (getppid() != parent)
		_exit(1);
	execvp(argv[0], argv);
	_exit(127);
}

static void run(char *const argv[])
{
	int status;
	pid_t pid = start(argv);

	if (pid < 0)
		return;
	while (waitpid(pid, &status, 0) < 0)
		if (errno != EINTR)
			return;
	if (status)
		note("%s %s %s: status 0x%x", argv[0], argv[1], argv[2], status);
}

static void to_host(void)
{
	note("to host");
	put(PLATFORM "/drivers/lpc32xx_udc/unbind", UDC);
	put(PLATFORM "/devices/" HCD "/driver_override", "usb-ohci");
	put(PLATFORM "/drivers/usb-ohci/bind", HCD);
}

static void to_device(const char *why)
{
	int i;

	note("to device (%s)", why);
	put(PLATFORM "/drivers/usb-ohci/unbind", HCD);
	put(PLATFORM "/drivers/lpc32xx_udc/bind", UDC);
	/* a new gadget usb0: address and route as /etc/p1i-usbnet.sh gives them at boot */
	for (i = 0; i < 10 && access(NETDEV, F_OK) && !quit; i++)
		sleep(1);
	run((char *[]){ "ip", "link", "set", NETIF, "up", NULL });
	run((char *[]){ "ip", "addr", "add", "192.168.7.2/24", "dev", NETIF, NULL });
	run((char *[]){ "ip", "route", "replace", "default", "via", "192.168.7.1", NULL });
}

/* The transceiver's register 8, 0 if it does not answer */
static int isp_read(void)
{
	static int fd = -1;
	union i2c_smbus_data data;
	struct i2c_smbus_ioctl_data args = {
		.read_write = I2C_SMBUS_READ, .command = ISP_INT_SRC, .size = I2C_SMBUS_BYTE_DATA, .data = &data,
	};

	if (fd < 0) {
		fd = open(ISP_BUS, O_RDWR | O_CLOEXEC);
		if (fd < 0)
			return 0;
		if (ioctl(fd, I2C_SLAVE_FORCE, ISP_ADDR) < 0) {	/* a kernel driver has the address too */
			close(fd);
			fd = -1;
			return 0;
		}
	}
	return ioctl(fd, I2C_SMBUS, &args) < 0 ? 0 : data.byte;
}

static int vbus_session(const volatile uint32_t *gpio)
{
	return !!(gpio[P3_OUTP_STATE / 4] & GPO_13);
}

/* usb0 is a modem's interface, not the gadget's */
static int modem_there(void)
{
	char link[256];
	ssize_t n = readlink(NETDEV "/device/driver", link, sizeof(link) - 1);
	const char *name;

	if (n < 0)
		return 0;
	link[n] = 0;
	name = strrchr(link, '/');
	name = name ? name + 1 : link;
	return !strcmp(name, "rndis_host") || !strcmp(name, "cdc_ether");
}

static pid_t dhcp;

static void dhcp_stop(void)
{
	if (dhcp <= 0)
		return;
	kill(dhcp, SIGTERM);
	while (waitpid(dhcp, NULL, 0) < 0 && errno == EINTR)
		;
	dhcp = 0;
}

static void modem_tick(void)
{
	static unsigned int ifindex;
	static int pause;

	if (dhcp > 0 && waitpid(dhcp, NULL, WNOHANG) == dhcp) {
		dhcp = 0;
		pause = DHCP_PAUSE;
	}
	if (!modem_there()) {
		dhcp_stop();
		pause = 0;
		return;
	}
	if (dhcp > 0 && if_nametoindex(NETIF) != ifindex)
		dhcp_stop();	/* replugged between two looks */
	if (dhcp > 0 || (pause && pause--))
		return;
	run((char *[]){ "ip", "link", "set", NETIF, "up", NULL });
	ifindex = if_nametoindex(NETIF);
	/* without -n: keeps asking (3 tries, 5 s pause) until the modem has a connection */
	dhcp = start((char *[]){ BUSYBOX, "udhcpc", "-f", "-i", NETIF, "-s", "/usr/local/share/p1i/udhcpc-lte",
				 "-A", "5", NULL });
	if (dhcp < 0)
		dhcp = 0;
}

/* Both sides of the port in the device tree, and not started as host only */
static int can_switch(void)
{
	char model[128] = "";
	FILE *f = fopen("/proc/device-tree/model", "re");

	if (f) {
		if (fread(model, 1, sizeof(model) - 1, f) == 0)
			model[0] = 0;
		fclose(f);
	}
	return !strstr(model, "USB host") && !access(PLATFORM "/devices/" UDC, F_OK) &&
	       !access(PLATFORM "/devices/" HCD, F_OK);
}

static int host_bound(void)
{
	return !access(PLATFORM "/drivers/usb-ohci/" HCD, F_OK);
}

int main(int argc, char **argv)
{
	static const char * const names[] = { "stay", "to host", "to device (VBUS)", "to device (nothing attached)" };
	struct sigaction sa = { .sa_handler = on_signal };
	const volatile uint32_t *gpio = NULL;
	struct state s = { 0 };
	int dry = argc > 1 && !strcmp(argv[1], "-n");
	int sw, fd, null;

	if (argc > 1 + dry) {
		fprintf(stderr, "usage: p1iusb [-n]\n");
		return 2;
	}
	sw = can_switch();
	if (sw) {
		fd = open("/dev/mem", O_RDONLY | O_SYNC | O_CLOEXEC);
		if (fd >= 0) {
			gpio = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, GPIO_BASE);
			close(fd);
		}
		if (fd < 0 || gpio == MAP_FAILED) {
			perror("p1iusb: /dev/mem");
			return 1;
		}
	}
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	if (!dry) {
		null = open("/dev/null", O_RDWR);
		dup2(null, 0);
		dup2(null, 1);
		dup2(null, 2);
		if (null > 2)
			close(null);
	}
	/* the kernel may move our wake-up to one that comes anyway */
	prctl(PR_SET_TIMERSLACK, 500000000UL);

	while (!quit) {
		enum action a = STAY;

		sleep(TICK_S);
		if (quit)
			break;
		if (sw && s.hold) {
			s.hold--;
		} else if (sw) {
			int host = host_bound(), session = vbus_session(gpio), isp = isp_read();
			int attached = host && !access("/sys/bus/usb/devices/1-1", F_OK);

			a = decide(&s, host, isp, session, attached);
			if (dry)
				printf("%s, transceiver 0x%02x, VBUS session %d, attached %d: %s\n",
				       host ? "host" : "device", isp, session, attached, names[a]);
		}
		if (dry) {
			if (modem_there())
				printf("modem interface " NETIF "\n");
			fflush(stdout);
			continue;
		}
		if (a == TO_HOST) {
			to_host();
		} else if (a != STAY) {
			dhcp_stop();	/* before the gadget brings its own usb0 */
			to_device(a == TO_DEVICE_VBUS ? "VBUS" : "nothing attached");
		}
		modem_tick();
	}
	dhcp_stop();
	return 0;
}
#endif
