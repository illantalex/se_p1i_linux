/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * TyrQuake's keys and touchscreen on the P1i, from /dev/input (evdev).
 *
 * The keypad, the jog dial and the touchscreen are taken for the game alone (EVIOCGRAB), so that a
 * shell in the background does not see the keys. The power key ends the game, and so does SIGTERM,
 * which quake-p1i sends.
 * Moving a finger on the touchscreen looks around, like a mouse; in the menus the keys do.
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <linux/input.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "client.h"
#include "console.h"
#include "cvar.h"
#include "input.h"
#include "keys.h"
#include "quakedef.h"
#include "sys.h"
#include "view.h"

#include "p1i.h"

cvar_t _windowed_mouse = { "_windowed_mouse", "0", CVAR_CONFIG };
static cvar_t m_filter = { "m_filter", "0", CVAR_CONFIG };
static cvar_t touch_look = { "touch_look", "1", CVAR_CONFIG };
static cvar_t touch_tap = { "touch_tap", "1", CVAR_CONFIG };	/* a short touch is MOUSE1 */

#define MAXDEV 8
static int devs[MAXDEV];
static int ndevs;
static volatile sig_atomic_t ended;

static void
IN_Ended(int sig)
{
    ended = 1;
}

static float look_x, look_y;
static struct {
    int x, y;			/* last raw position */
    int down;			/* finger on the screen */
    int fresh;			/* no position since it came down */
    int moved;
    int min_x, max_x, min_y, max_y;
    int nx, ny;			/* position of the report being read */
    double since;
    double tap_until;		/* MOUSE1 is pressed until then */
} touch;

static const struct { int code; knum_t key; } keytab[] = {
    { KEY_ENTER, K_ENTER }, { KEY_BACK, K_ESCAPE }, { KEY_ESC, K_ESCAPE }, { KEY_BACKSPACE, K_BACKSPACE },
    { KEY_SPACE, K_SPACE }, { KEY_LEFT, K_LEFTARROW }, { KEY_RIGHT, K_RIGHTARROW }, { KEY_UP, K_UPARROW },
    { KEY_DOWN, K_DOWNARROW }, { KEY_LEFTSHIFT, K_LSHIFT }, { KEY_LEFTALT, K_LALT }, { KEY_DOT, K_PERIOD },
    { KEY_COMMA, K_COMMA }, { KEY_EMAIL, K_TAB }, { KEY_CAMERA, K_LCTRL }, { KEY_CAMERA_FOCUS, K_RCTRL },
    { KEY_TAB, K_TAB }, { KEY_MINUS, K_MINUS }, { KEY_SLASH, K_SLASH },
    { KEY_1, K_1 }, { KEY_2, K_2 }, { KEY_3, K_3 }, { KEY_4, K_4 }, { KEY_5, K_5 }, { KEY_6, K_6 }, { KEY_7, K_7 },
    { KEY_8, K_8 }, { KEY_9, K_9 }, { KEY_0, K_0 },
    { KEY_A, K_a }, { KEY_B, K_b }, { KEY_C, K_c }, { KEY_D, K_d }, { KEY_E, K_e }, { KEY_F, K_f }, { KEY_G, K_g },
    { KEY_H, K_h }, { KEY_I, K_i }, { KEY_J, K_j }, { KEY_K, K_k }, { KEY_L, K_l }, { KEY_M, K_m }, { KEY_N, K_n },
    { KEY_O, K_o }, { KEY_P, K_p }, { KEY_Q, K_q }, { KEY_R, K_r }, { KEY_S, K_s }, { KEY_T, K_t }, { KEY_U, K_u },
    { KEY_V, K_v }, { KEY_W, K_w }, { KEY_X, K_x }, { KEY_Y, K_y }, { KEY_Z, K_z },
};

static void
IN_Key(int code, int value)
{
    unsigned i;

    if (code == KEY_POWER) {
	if (value == 1)
	    Sys_Quit();
	return;
    }
    if (value == 2 && key_dest == key_game)
	return;			/* repeats only help in the console and the menus */
    for (i = 0; i < sizeof(keytab) / sizeof(keytab[0]); i++) {
	if (keytab[i].code == code) {
	    Key_Event(keytab[i].key, value != 0);
	    return;
	}
    }
}

static void
IN_TouchReport(void)
{
    int dx = touch.nx - touch.x, dy = touch.ny - touch.y;
    float w = touch.max_x - touch.min_x, h = touch.max_y - touch.min_y, sx, sy;

    touch.x = touch.nx;
    touch.y = touch.ny;
    if (!touch.down)
	return;
    if (touch.fresh) {
	touch.fresh = 0;
	return;
    }
    /* in pixels of the standing display */
    sx = dx * 240.0f / (w > 0 ? w : 240.0f);
    sy = dy * 320.0f / (h > 0 ? h : 320.0f);
    /* a resistive touchscreen: a jump is a new touch or a bad reading */
    if (sx > 60 || sx < -60 || sy > 60 || sy < -60)
	return;
    touch.moved += (int)(sx * sx + sy * sy);
    if (p1i_rotate == 1) {
	look_x += sy;
	look_y -= sx;
    } else if (p1i_rotate == 3) {
	look_x -= sy;
	look_y += sx;
    } else {
	look_x += sx;
	look_y += sy;
    }
}

static void
IN_TouchKey(int down)
{
    double now = Sys_DoubleTime();

    if (down) {
	touch.fresh = 1;
	touch.moved = 0;
	touch.since = now;
    } else if (touch_tap.value && now - touch.since < 0.25 && touch.moved < 60 && key_dest == key_game && !touch.tap_until) {
	Key_Event(K_MOUSE1, true);
	touch.tap_until = now + 0.15;
    }
    touch.down = down;
}

void
IN_P1i_Events(void)
{
    struct input_event ev[32];
    int i, k, n;

    if (ended)
	Sys_Quit();
    if (touch.tap_until && Sys_DoubleTime() >= touch.tap_until) {
	touch.tap_until = 0;
	Key_Event(K_MOUSE1, false);
    }
    for (i = 0; i < ndevs; i++) {
	while ((n = read(devs[i], ev, sizeof(ev))) > 0) {
	    n /= sizeof(ev[0]);
	    for (k = 0; k < n; k++) {
		if (ev[k].type == EV_KEY && ev[k].code == BTN_TOUCH)
		    IN_TouchKey(ev[k].value);
		else if (ev[k].type == EV_KEY)
		    IN_Key(ev[k].code, ev[k].value);
		else if (ev[k].type == EV_ABS && ev[k].code == ABS_X)
		    touch.nx = ev[k].value;
		else if (ev[k].type == EV_ABS && ev[k].code == ABS_Y)
		    touch.ny = ev[k].value;
		else if (ev[k].type == EV_SYN && ev[k].code == SYN_REPORT)
		    IN_TouchReport();
	    }
	}
    }
}

void
IN_Init(void)
{
    struct input_absinfo a;
    char path[32];
    int i, fd;

    signal(SIGTERM, IN_Ended);
    if (COM_CheckParm("-noinput"))
	return;
    for (i = 0; i < MAXDEV; i++) {
	snprintf(path, sizeof(path), "/dev/input/event%d", i);
	fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
	    continue;
	if (ioctl(fd, EVIOCGRAB, 1) < 0)
	    Con_Printf("%s: %s, its keys also go elsewhere\n", path, strerror(errno));
	if (!ioctl(fd, EVIOCGABS(ABS_X), &a) && a.maximum > a.minimum) {
	    touch.min_x = a.minimum;
	    touch.max_x = a.maximum;
	    if (!ioctl(fd, EVIOCGABS(ABS_Y), &a)) {
		touch.min_y = a.minimum;
		touch.max_y = a.maximum;
	    }
	}
	devs[ndevs++] = fd;
    }
    Con_Printf("%d input devices\n", ndevs);
}

void
IN_Shutdown(void)
{
    while (ndevs > 0)
	close(devs[--ndevs]);
}

void
IN_Move(usercmd_t *cmd)
{
    float x = look_x * sensitivity.value, y = look_y * sensitivity.value;

    look_x = look_y = 0;
    if (!touch_look.value || key_dest != key_game || (!x && !y))
	return;
    if ((in_strafe.state & 1))
	cmd->sidemove += m_side.value * x;
    else
	cl.viewangles[YAW] -= m_yaw.value * x;
    V_StopPitchDrift();
    cl.viewangles[PITCH] += m_pitch.value * y;
    if (cl.viewangles[PITCH] > cl_maxpitch.value)
	cl.viewangles[PITCH] = cl_maxpitch.value;
    if (cl.viewangles[PITCH] < cl_minpitch.value)
	cl.viewangles[PITCH] = cl_minpitch.value;
}

void IN_Commands(void) {}
void IN_Accumulate(void) {}
void IN_ModeChanged(void) {}
void IN_ClearStates(void) {}
void IN_AddCommands(void) {}

void
IN_RegisterVariables(void)
{
    Cvar_RegisterVariable(&_windowed_mouse);
    Cvar_RegisterVariable(&m_filter);
    Cvar_RegisterVariable(&touch_look);
    Cvar_RegisterVariable(&touch_tap);
}
