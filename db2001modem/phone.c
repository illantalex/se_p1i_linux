// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * What the modem does for the rest of the phone:
 *
 * Battery: the modem sends the level (the percentage Symbian shows) when it changes, and is
 * asked for the whole record (IBatteryDevice method 7) once a minute. Both go to
 * /run/p1i-battery, and through /dev/user-battery to the kernel, which shows them as
 * /sys/class/power_supply/battery. 20% and 10%: a warning in the kernel log; <= 1% for 60 s: poweroff.
 * The modem says at once when a charger comes (type 6) or goes (7) and when it starts and stops
 * charging (8); it also pauses by itself near 80%. If the charger goes soon after the start of
 * charging, only type 7 comes. 3 s after any of them the record is asked for, which has the same.
 *
 * Power key: a notification with method 3, 0 = pressed, 3 = released, then the key code 0x65
 * (its object number varies). Passed on as KEY_POWER of the input device "P1i power key". Held
 * for 3 s: reboot, which ends in Symbian. A short press switches the display, unless fbshell
 * runs (/run/fbshell.pid) and does it itself.
 *
 * Accessory: a notification with method 3 and one byte, the reading of the socket's
 * identification pin (its object number may vary), when something is plugged in or out:
 * accessory=none, headset or other in the status. Unknown at the start, and from when USB or a
 * charger is plugged in: the modem does not report the headset that came out before.
 *
 * Indicator LED and vibrator: LED class devices through uleds, red:indicator, green:indicator
 * and vibrator, brightness 0 or 1. At most one call per LED every 0.5 s. The vibrator repeats
 * its pattern until it is stopped, and never less than 2 s after the start: a stop sooner
 * crashed the modem.
 */

#include <errno.h>
#include <fcntl.h>
#include <linux/uinput.h>
#include <linux/uleds.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include "modem.h"

#define STATUS_FILE	"/run/p1i-battery"
#define MODEM_OVERRUNS	"/sys/class/misc/db2001-modem/overruns"
#define USER_BATTERY	"/dev/user-battery"
#define BL_POWER	"/sys/class/backlight/backlight/bl_power"

#define OBJ_BATTERY	0x04	/* notifications: object numbers; 0x21 repeats 0x04 */
#define OBJ_BATTERY2	0x21
#define OBJ_SIGNAL	0x20	/* and 0x08 repeats this one */
#define OBJ_SIGNAL2	0x08
#define TYPE_LEVEL	3
#define TYPE_PLUGGED	6	/* the kind of charger: CHARGER_... */
#define TYPE_UNPLUGGED	7	/* the same */
#define TYPE_NOT_CHARGING 8	/* 0: charging */
#define CHARGER_WALL	1
#define CHARGER_USB	2
#define KEY_METHOD	3
#define ACCESSORY_METHOD 3
#define ACCESSORY_ARGS	5	/* u8 reading, u32 0 */
#define ID_PHF_1	0x16	/* to 0x22: Symbian's headset PHF_1; 0x33 to 0x3f: PHF_2 */
#define ID_PHF_2	0x33
#define ID_SPAN		0x0c
#define ID_NONE		0xf9	/* and more */
#define KEY_EVENT_DOWN	0
#define KEY_EVENT_UP	3
#define KEYCODE_POWER	0x65
#define POWER_HOLD_S	3
#define NTYPES		16

#define IID_BATTERY	"f7abbe03"
#define IID_LED		"99eb8af7"
#define IID_VIBRATOR	"06007ab5"
#define BATTERY_RECORD	7
#define RECORD_LEN	63
#define RECORD_STATE	0	/* u32 2: charging; 7, 8: not */
#define RECORD_KIND	8	/* u32 CHARGER_..., the last one when there is none */
#define RECORD_CHARGER	16	/* u32 mV */
#define CHARGER_MV	3000
#define CHARGER_FALL_S	30	/* it takes some seconds to fall when the charger goes */
#define RECORD_CURRENT	24
#define STATE_CHARGING	2
#define LED_OFF		4	/* u8 LED */
#define LED_BLINK	5	/* u8 LED, u32 period ms, u16 on ms (on = period: steady) */
#define VIB_STOP	5
#define VIB_START	6	/* u32 ms, u8 1; other values than 1000 and 1 are untested or bad */
#define LED_PERIOD_MS	1000
#define VIB_MS		1000

#define RECORD_S	60
#define RECORD_SOON_S	3	/* after a charger came or went */
#define STATUS_S	60
#define BATTERY_OLD_S	600	/* nothing heard of it for so long: not known any more */
#define EMPTY_LEVEL	1
#define EMPTY_S		60

static const struct {
	const char *name;
	int offset, size;
} fields[] = {
	{ "battery_mv", 12, 4 },
	{ "battery_current", 24, 4 },	/* 0.1 mA, a slow average; < 0: discharging */
	{ "battery_43", 28, 4 },
	{ "battery_29", 32, 4 },
	{ "battery_mah", 36, 4 },
	{ "battery_percent", 40, 1 },
};

static struct {
	const char *name, *iid;
	int led;
	double min_gap;
	int fd, want, sent;
	double sent_at;
} leds[PHONE_FDS] = {
	{ .name = "red:indicator", .iid = IID_LED, .led = 1, .min_gap = 0.5 },
	{ .name = "green:indicator", .iid = IID_LED, .led = 2, .min_gap = 0.5 },
	{ .name = "vibrator", .iid = IID_VIBRATOR, .min_gap = 2.0 },
};

static const int warn_levels[2] = { 20, 10 };
static int level = -1, last_level = -2, radio = -1;
static long values[2][NTYPES];		/* [0] battery, [1] signal */
static int seen[2][NTYPES];
static uint8_t record[RECORD_LEN];
static int record_valid, record_refused;
static double record_at, status_at, empty_since, power_down_at;
static unsigned int warned;
static int uinput_fd = -1;
static int battery_fd = -1;
static double heard_at;			/* of the battery's level */
static int charger = -1, charging = -1;	/* 0: none, or its kind; 0 or 1 */
static double notified_at, recorded_at;	/* of the charger, the last record */
static double record_soon;		/* 0, or when to ask in between */
static int accessory = -1;	/* the identification pin's reading */

static const char *accessory_name(void)
{
	if (accessory < 0)
		return "unknown";
	if (accessory >= ID_NONE)
		return "none";
	if ((accessory >= ID_PHF_1 && accessory <= ID_PHF_1 + ID_SPAN) ||
	    (accessory >= ID_PHF_2 && accessory <= ID_PHF_2 + ID_SPAN))
		return "headset";
	return "other";
}

static const char *charger_name(void)
{
	switch (charger) {
	case -1:
		return "unknown";
	case 0:
		return "none";
	case CHARGER_WALL:
		return "wall";
	case CHARGER_USB:
		return "usb";
	default:
		return "other";
	}
}

static void print_status(FILE *f)
{
	static const char *const name[2] = { "battery", "msg20" };
	unsigned long overruns = 0;
	FILE *o;
	int m, t;

	if (level < 0)
		fprintf(f, "level=unknown\n");
	else
		fprintf(f, "level=%d\n", level);
	fprintf(f, "radio=%s\n", radio < 0 ? "unknown" : radio ? "on" : "off");
	for (m = 0; m < 2; m++)
		for (t = 0; t < NTYPES; t++)
			if (seen[m][t])
				fprintf(f, "%s_type%d=0x%lx\n", name[m], t,
					(unsigned long)(uint32_t)values[m][t]);
	for (t = 0; record_valid && t < (int)(sizeof(fields) / sizeof(fields[0])); t++)
		fprintf(f, "%s=%ld\n", fields[t].name, fields[t].size == 1 ?
			(long)record[fields[t].offset] : (long)(int32_t)le32(record + fields[t].offset));
	o = fopen(path(MODEM_OVERRUNS), "r");
	if (o) {
		if (fscanf(o, "%lu", &overruns) != 1)
			overruns = 0;
		fclose(o);
	}
	fprintf(f, "accessory=%s\n", accessory_name());
	if (accessory >= 0)
		fprintf(f, "accessory_id=0x%02x\n", accessory);
	fprintf(f, "overruns=%lu\n", overruns);
	fprintf(f, "charger=%s\n", charger_name());
	fprintf(f, "modem=%s\n", opa_trouble() ? opa_trouble() : "ok");
}

static int32_t record_field(int offset)
{
	return (int32_t)le32(record + offset);
}

/* As the kernel's names for it */
static const char *battery_status(void)
{
	if (charging > 0)
		return "Charging";
	if (charger < 0)
		return "Unknown";
	if (!charger)
		return "Discharging";
	return level >= 100 ? "Full" : "Not charging";
}

static void battery_to_kernel(void)
{
	char buf[200] = "\n";	/* nothing is known */
	const char *status;
	int current, n = 1;

	if (battery_fd < 0)
		return;
	if (level >= 0 && heard_at && now() - heard_at < BATTERY_OLD_S) {
		status = battery_status();
		n = snprintf(buf, sizeof(buf), "status=%s\ncapacity=%d\n", status, level);
		if (record_valid && now() - recorded_at < BATTERY_OLD_S) {
			n += snprintf(buf + n, sizeof(buf) - n, "voltage_now=%d\ncharge_now=%d\n",
				      record_field(12) * 1000, record_field(36) * 1000);
			/* an average: not the one from before the charger came or went */
			current = record_field(RECORD_CURRENT);
			if (strcmp(status, current > 0 ? "Discharging" : "Charging"))
				n += snprintf(buf + n, sizeof(buf) - n, "current_now=%d\n", current * 100);
		}
	}
	/* if it fails, the battery is only missing for whoever asks the kernel */
	(void)!write(battery_fd, buf, n);
}

static void write_status(void)
{
	char tmp[200];
	FILE *f;

	battery_to_kernel();
	snprintf(tmp, sizeof(tmp), "%s.tmp", path(STATUS_FILE));
	f = fopen(tmp, "w");
	if (!f)
		return;
	print_status(f);
	if (fclose(f) == 0)
		rename(tmp, path(STATUS_FILE));
}

void phone_status(struct client *c)
{
	char buf[1500] = "", *p, *e;
	FILE *f = fmemopen(buf, sizeof(buf) - 1, "w");

	if (f) {
		print_status(f);
		fputs(audio_state(), f);
		fclose(f);
	}
	for (p = buf; (e = strchr(p, '\n')); p = e + 1)
		client_say(c, "%.*s", (int)(e - p), p);
	client_end(c, "ok");
}

/* ---- the power key ---- */

static void power_key_open(void)
{
	struct uinput_setup us;

	uinput_fd = open(path("/dev/uinput"), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (uinput_fd < 0)
		return;
#ifndef SIM
	memset(&us, 0, sizeof(us));
	us.id.bustype = BUS_HOST;
	strcpy(us.name, "P1i power key");
	if (ioctl(uinput_fd, UI_SET_EVBIT, EV_KEY) < 0 ||
	    ioctl(uinput_fd, UI_SET_KEYBIT, KEY_POWER) < 0 ||
	    ioctl(uinput_fd, UI_DEV_SETUP, &us) < 0 || ioctl(uinput_fd, UI_DEV_CREATE) < 0) {
		close(uinput_fd);
		uinput_fd = -1;
	}
#else
	(void)us;
#endif
}

static void power_key_report(int down)
{
	struct input_event ev[2];

	if (uinput_fd < 0)
		return;
	memset(ev, 0, sizeof(ev));
	ev[0].type = EV_KEY;
	ev[0].code = KEY_POWER;
	ev[0].value = down;
	ev[1].type = EV_SYN;
	ev[1].code = SYN_REPORT;
	/* nothing to do if it fails: the key is only lost for whoever reads the device */
	(void)!write(uinput_fd, ev, sizeof(ev));
}

static int display_owned(void)
{
	FILE *f = fopen(path("/run/fbshell.pid"), "r");
	int pid = 0;

	if (!f)
		return 0;
	if (fscanf(f, "%d", &pid) != 1)
		pid = 0;
	fclose(f);
	return pid > 0 && (kill(pid, 0) == 0 || errno == EPERM);
}

static void display_toggle(void)
{
	char buf[8] = "";
	FILE *f = fopen(path(BL_POWER), "r");

	if (!f)
		return;
	if (!fgets(buf, sizeof(buf), f))
		buf[0] = 0;
	fclose(f);
	f = fopen(path(BL_POWER), "w");
	if (!f)
		return;
	fputs(atoi(buf) ? "0\n" : "4\n", f);
	fclose(f);
}

static void power_key(int down)
{
	if (down && !power_down_at) {
		power_down_at = now();
		power_key_report(1);
	} else if (!down && power_down_at) {
		int is_short = now() - power_down_at < POWER_HOLD_S;

		power_down_at = 0;
		power_key_report(0);
		if (is_short && !display_owned())
			display_toggle();
	}
}

void phone_notification(uint32_t object, uint32_t method, const uint8_t *args, int n)
{
	uint32_t value = n >= 4 ? le32(args) : 0;
	int m;

	if (object == OBJ_BATTERY || object == OBJ_BATTERY2) {
		m = 0;
	} else if (method == KEY_METHOD && n >= 8 && (le32(args + 4) & 0xffff) == KEYCODE_POWER &&
		   (value == KEY_EVENT_DOWN || value == KEY_EVENT_UP)) {
		power_key(value == KEY_EVENT_DOWN);
		return;
	} else if (object == OBJ_SIGNAL || object == OBJ_SIGNAL2) {
		m = 1;
	} else if (method == ACCESSORY_METHOD && n == ACCESSORY_ARGS) {
		accessory = args[0];
		write_status();
		return;
	} else {
		return;
	}
	if (method < NTYPES) {
		values[m][method] = (int32_t)value;
		seen[m][method] = 1;
	}
	if (m == 0 && (method == TYPE_PLUGGED || method == TYPE_UNPLUGGED || method == TYPE_NOT_CHARGING)) {
		if (method == TYPE_NOT_CHARGING) {
			charging = !value;
			if (charging)
				accessory = -1;
			if (charging && charger <= 0)
				charger = CHARGER_USB;	/* the record corrects it */
		} else {
			charger = method == TYPE_PLUGGED ? (int)value : 0;
			charging = 0;
		}
		notified_at = now();
		record_soon = now() + RECORD_SOON_S;
	}
	if (m == 0 && method == TYPE_LEVEL && value <= 100) {
		level = value;
		heard_at = now();
	}
	write_status();
}

/* ---- battery ---- */

static void record_done(void *ctx, const char *error, const uint8_t *r, int n)
{
	(void)ctx;
	if (error) {
		if (!strncmp(error, "the modem refused", 17)) {
			record_refused = 1;
			kmsg("battery record: %s; not asking again", error);
		}
		return;
	}
	if (n < 4 + RECORD_LEN || le32(r)) {
		record_refused = 1;
		kmsg("battery record: not the expected answer (%d bytes); not asking again", n);
		return;
	}
	memcpy(record, r + 4, RECORD_LEN);
	record_valid = 1;
	recorded_at = now();
	/* right after a notification it may not know of it yet */
	if (!notified_at || recorded_at >= notified_at + 1) {
		charging = record_field(RECORD_STATE) == STATE_CHARGING;
		if (!charging && record_field(RECORD_CHARGER) < CHARGER_MV)
			charger = 0;
		else if (charging || charger || recorded_at >= notified_at + CHARGER_FALL_S)
			charger = record_field(RECORD_KIND);
	}
	/* until the modem's own notification comes, its percentage is the level */
	if (!seen[0][TYPE_LEVEL] && record[40] <= 100)
		level = record[40];
	if (record[40] <= 100)
		heard_at = recorded_at;
	write_status();
}

/* Runs the program below /sbin; returns only if that fails */
static void run_sbin(const char *name)
{
	char p[40];

	snprintf(p, sizeof(p), "/sbin/%s", name);
	line_close();
	execl(path(p), name, (char *)NULL);
	kmsg("%s failed", name);
	exit(1);		/* the supervisor starts us again */
}

static void check_level(void)
{
	unsigned int i;

	if (level != last_level) {
		last_level = level;
		for (i = 0; i < 2; i++) {
			if (level >= 0 && level <= warn_levels[i] && !(warned & 1 << i)) {
				kmsg("battery low: %d%%", level);
				warned |= 1 << i;
			} else if (level >= warn_levels[i] + 5) {
				warned &= ~(1 << i);	/* charged again: warn again next time */
			}
		}
		if (level >= 0 && level <= EMPTY_LEVEL) {
			if (!empty_since) {
				empty_since = now();
				kmsg("battery empty (%d%%): powering off in %d s", level, EMPTY_S);
			}
		} else if (empty_since) {
			empty_since = 0;
			kmsg("battery at %d%% again: power off cancelled", level);
		}
	}
	if (empty_since && now() - empty_since >= EMPTY_S) {
		kmsg("battery empty: powering off");
		run_sbin("poweroff");
	}
}

/* ---- radio, LEDs, vibrator ---- */

static void radio_done(void *ctx, const char *error, const uint8_t *result, int n)
{
	struct client *c = ctx;

	if (error || n < 1) {
		kmsg("radio: %s", error ? error : "no state in the answer");
		if (c)
			client_end(c, "error %s", error ? error : "no state in the answer");
		return;
	}
	radio = result[0] ? 1 : 0;
	kmsg("radio %s", radio ? "on" : "off (flight mode)");
	write_status();
	if (c)
		client_end(c, "ok radio %s", radio ? "on" : "off");
}

void phone_radio(int on, struct client *c)
{
	opa_radio(on, radio_done, c);
}

static void leds_open(void)
{
	struct uleds_user_dev dev;
	unsigned int i;

	for (i = 0; i < PHONE_FDS; i++) {
#ifndef SIM
		leds[i].fd = open("/dev/uleds", O_RDWR | O_NONBLOCK | O_CLOEXEC);
#else
		char p[60];

		snprintf(p, sizeof(p), "/led-%s", leds[i].name);
		leds[i].fd = open(path(p), O_RDWR | O_NONBLOCK | O_CLOEXEC);
#endif
		if (leds[i].fd < 0)
			continue;
		/*
		 * The LED may still be lit from Symbian: unknown, so the first call switches it
		 * off. Not the vibrator: a stop without a start is an untested call.
		 */
		if (leds[i].led)
			leds[i].sent = -1;
		memset(&dev, 0, sizeof(dev));
		strncpy(dev.name, leds[i].name, sizeof(dev.name) - 1);
		dev.max_brightness = 1;
#ifndef SIM
		if (write(leds[i].fd, &dev, sizeof(dev)) != sizeof(dev)) {
			close(leds[i].fd);
			leds[i].fd = -1;
		}
#endif
	}
}

static int led_due(int i)
{
	return leds[i].fd >= 0 && leds[i].want != leds[i].sent && opa_ready() &&
	       !opa_trouble() && opa_object(leds[i].iid);
}

static void led_call(int i)
{
	const struct opa_object *o = opa_object(leds[i].iid);
	struct opa_args a = { .n = 0 };
	int on = leds[i].want;

	if (!leds[i].led) {
		if (on) {
			arg_int(&a, VIB_MS, 4);
			arg_int(&a, 1, 1);
		}
		opa_call(o, on ? VIB_START : VIB_STOP, &a, NULL, NULL);
	} else {
		arg_int(&a, leds[i].led, 1);
		if (on) {
			arg_int(&a, LED_PERIOD_MS, 4);
			arg_int(&a, LED_PERIOD_MS, 2);
		}
		opa_call(o, on ? LED_BLINK : LED_OFF, &a, NULL, NULL);
	}
	leds[i].sent = on;
	leds[i].sent_at = now();
}

/* ---- */

void phone_open(void)
{
	power_key_open();
	leds_open();
	battery_fd = open(path(USER_BATTERY), O_WRONLY | O_CLOEXEC);	/* not in older kernels */
	write_status();
}

int phone_poll(struct pollfd *pfd)
{
	int i;

	for (i = 0; i < PHONE_FDS; i++)
		pfd[i] = (struct pollfd){ .fd = leds[i].fd, .events = POLLIN };
	return PHONE_FDS;
}

static int record_due(void)
{
	return !record_at || now() - record_at >= RECORD_S || (record_soon && now() >= record_soon);
}

void phone_run(void)
{
	int i, v;

	for (i = 0; i < PHONE_FDS; i++)
		while (leds[i].fd >= 0 && read(leds[i].fd, &v, sizeof(v)) == sizeof(v))
			leds[i].want = v > 0;
	/* nothing between the steps of a sound setup */
	if (opa_idle() && !audio_busy()) {
		for (i = 0; i < PHONE_FDS; i++)
			if (led_due(i) && now() - leds[i].sent_at >= leds[i].min_gap) {
				led_call(i);
				break;
			}
		if (i == PHONE_FDS && opa_ready() && !record_refused && !opa_trouble() &&
		    opa_object(IID_BATTERY) && record_due()) {
			record_at = now();
			record_soon = 0;
			opa_call(opa_object(IID_BATTERY), BATTERY_RECORD, NULL, record_done, NULL);
		}
	}
	check_level();
	if (power_down_at && now() - power_down_at >= POWER_HOLD_S) {
		kmsg("power key held for %d s: rebooting", POWER_HOLD_S);
		run_sbin("reboot");
	}
	/* now and then in any case: /run may be mounted after our start */
	if (now() - status_at >= STATUS_S) {
		status_at = now();
		write_status();
	}
}

int phone_timeout(void)
{
	double at = status_at + STATUS_S, t;
	int i;

	if (power_down_at && power_down_at + POWER_HOLD_S < at)
		at = power_down_at + POWER_HOLD_S;
	if (empty_since && empty_since + EMPTY_S < at)
		at = empty_since + EMPTY_S;
	if (opa_idle() && !audio_busy()) {
		for (i = 0; i < PHONE_FDS; i++)
			if (led_due(i) && leds[i].sent_at + leds[i].min_gap < at)
				at = leds[i].sent_at + leds[i].min_gap;
		if (opa_ready() && !record_refused && !opa_trouble()) {
			if (record_at + RECORD_S < at)
				at = record_at + RECORD_S;
			if (record_soon && record_soon < at)
				at = record_soon;
		}
	}
	t = at - now();
	return t > 0 ? (int)(t * 1000) + 1 : 0;
}
