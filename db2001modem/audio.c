// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Sound through the modem's analogue part, as Symbian sets it up (NOTES-modem-audio.md 12.10,
 * 12.24, 12.30): sequences of OPA calls, each made once the one before was answered.
 *
 *   earpiece on [PROFILE]                       the profile, both mutes off, the link to the
 *                                               DSP, POWER_ON, method 35; off: the way back.
 *                                               handset_call (default), farfield_call (a call
 *                                               on the loudspeaker), phf_1_vid (on a wired
 *                                               headset), bt_hbh_6xx_call (Bluetooth
 *                                               headphones) or handset_play. All of it for a
 *                                               change of profile too: loading one silences
 *                                               microphone and earpiece until then
 *   microphone on|off                           the modem's microphone to the SoC's line in
 *   call OBJECT METHOD [ARG...]                 any one call (experiments; a wrong one can
 *                                               hang the modem). OBJECT: name, IID or address in
 *                                               opa.txt. ARG: u32:N u16:N u8:N str:TEXT
 *
 * The ALSA route is the caller's: "Playback Route" Earpiece, Speakerphone or Headset after
 * "on", back before "off".
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "modem.h"

#define PROFILE_DIR	"/ifs/settings/acoustic/"

/* IAudioDevice */
#define LOAD_PROFILE	21	/* u32 callback, u16 0, u32 0, str file, u8 0, u32 0 */
#define NAMED_SETTING	22	/* str name, u32 1, u16 value, u32 1 */
#define UPLINK_MUTE	27	/* u8 */
#define DOWNLINK_MUTE	28	/* u8 */
#define SETUP_MP_PCM	34	/* u32 0, u8 on */
#define METHOD_35	35	/* u8 on: Symbian does it for a call */

enum { EARPIECE, MICROPHONE };
static const char *state[2] = { "unknown", "unknown" };	/* a restart does not know */

static struct step {
	const struct opa_object *o;
	uint32_t method;
	struct opa_args a;
	char what[40];
} steps[8];
static int nsteps, next_step;
static struct client *client;
static int which, target;	/* what the steps are for: state[which] and on/off, -1: neither */

int audio_busy(void)
{
	return nsteps != 0;
}

const char *audio_state(void)
{
	static char s[80];

	snprintf(s, sizeof(s), "earpiece=%s\nmicrophone=%s\n", state[EARPIECE], state[MICROPHONE]);
	return s;
}

void audio_client_gone(struct client *c)
{
	if (client == c)
		client = NULL;	/* the steps go on: half a setup is worse */
}

static struct step *add(const struct opa_object *o, uint32_t method, const char *what)
{
	struct step *s = &steps[nsteps++];

	memset(s, 0, sizeof(*s));
	s->o = o;
	s->method = method;
	snprintf(s->what, sizeof(s->what), "%s", what);
	return s;
}

static void add_profile(const struct opa_object *loader, uint32_t callback, const char *name)
{
	struct step *s = add(loader, LOAD_PROFILE, name);
	char file[80];

	snprintf(file, sizeof(file), PROFILE_DIR "%s.apf", name);
	arg_int(&s->a, callback, 4);
	arg_int(&s->a, 0, 2);
	arg_int(&s->a, 0, 4);
	arg_str(&s->a, file);
	arg_int(&s->a, 0, 1);
	arg_int(&s->a, 0, 4);
}

static void add_setting(const struct opa_object *loader, const char *name, int value)
{
	struct step *s = add(loader, NAMED_SETTING, name);

	arg_str(&s->a, name);
	arg_int(&s->a, 1, 4);
	arg_int(&s->a, value, 2);
	arg_int(&s->a, 1, 4);
}

static void add_u8(const struct opa_object *o, uint32_t method, int v, const char *what)
{
	arg_int(&add(o, method, what)->a, v, 1);
}

static void run_step(void);

static void step_done(void *ctx, const char *error, const uint8_t *result, int n)
{
	struct client *c = client;
	char hex[200] = "";
	int i, l = 0;

	(void)ctx;
	if (error) {
		if (target >= 0)
			state[which] = "unknown";
		kmsg("%s: %s", steps[next_step].what, error);
		nsteps = 0;
		client = NULL;
		if (c)
			client_end(c, "error %s: %s", steps[next_step].what, error);
		return;
	}
	for (i = 0; i < n && l < (int)sizeof(hex) - 4; i++)
		l += snprintf(hex + l, sizeof(hex) - l, " %02x", result[i]);
	if (c)
		client_say(c, "%s: done%s%s", steps[next_step].what, target < 0 ? "," : "",
			   target < 0 ? hex : "");
	if (++next_step < nsteps) {
		run_step();
		return;
	}
	if (target >= 0)
		state[which] = target ? "on" : "off";
	nsteps = 0;
	client = NULL;
	if (c)
		client_end(c, "ok");
}

static void run_step(void)
{
	struct step *s = &steps[next_step];

	opa_call(s->o, s->method, &s->a, step_done, NULL);
}

void audio_command(struct client *c, int argc, char **argv)
{
	static const char *const profiles[] = {
		"handset_call", "farfield_call", "phf_1_vid", "bt_hbh_6xx_call",
		"handset_play", NULL
	};
	const struct opa_object *loader, *device;
	const char *error, *profile = profiles[0];
	uint32_t callback;
	int on, i;

	if (nsteps) {
		client_end(c, "error busy with another request");
		return;
	}
	next_step = 0;
	if (!strcmp(argv[0], "call")) {
		const struct opa_object *o = argc >= 3 ? opa_object(argv[1]) : NULL;
		struct step *s;
		char *end;

		if (argc < 3 || !o) {
			client_end(c, argc < 3 ? "error usage: call OBJECT METHOD [ARG...]" :
				   "error %s is not in opa.txt", argc < 3 ? "" : argv[1]);
			return;
		}
		s = add(o, strtoul(argv[2], &end, 0), "call");
		for (i = 3; i < argc && !*end; i++)
			if (arg_text(&s->a, argv[i]))
				break;
		if (*end || i < argc) {
			nsteps = 0;
			client_end(c, "error not a number or argument: %s", *end ? argv[2] : argv[i]);
			return;
		}
		target = -1;
		goto run;
	}
	which = strcmp(argv[0], "earpiece") ? MICROPHONE : EARPIECE;
	on = argc >= 2 && !strcmp(argv[1], "on");
	if (argc < 2 || (!on && strcmp(argv[1], "off")) || argc > (which == EARPIECE && on ? 3 : 2)) {
		client_end(c, "error usage: %s", which == EARPIECE ?
			   "earpiece on [handset_call|farfield_call|phf_1_vid|bt_hbh_6xx_call|"
			   "handset_play] | off" :
			   "microphone on|off");
		return;
	}
	if (argc == 3)
		profile = argv[2];
	for (i = 0; profiles[i] && strcmp(profile, profiles[i]); i++)
		;
	if (!profiles[i]) {
		client_end(c, "error profile: handset_call, farfield_call, phf_1_vid, "
			   "bt_hbh_6xx_call or handset_play");
		return;
	}
	error = opa_audio(&loader, &callback, &device);
	if (error) {
		client_end(c, "error %s", error);
		return;
	}
	target = on;
	if (which == EARPIECE && on) {
		struct step *s;

		add_profile(loader, callback, profile);
		add_u8(device, UPLINK_MUTE, 0, "uplink mute off");
		add_u8(device, DOWNLINK_MUTE, 0, "downlink mute off");
		s = add(device, SETUP_MP_PCM, "link to the DSP on");
		arg_int(&s->a, 0, 4);
		arg_int(&s->a, 1, 1);
		add_setting(loader, "POWER_ON", 1);
		add_u8(device, METHOD_35, 1, "method 35 on");
	} else if (which == EARPIECE) {
		struct step *s;

		add_u8(device, METHOD_35, 0, "method 35 off");
		add_setting(loader, "POWER_ON", 0);
		s = add(device, SETUP_MP_PCM, "link to the DSP off");
		arg_int(&s->a, 0, 4);
		arg_int(&s->a, 0, 1);
	} else if (on) {
		add_profile(loader, callback, "farfield_hq_rec");
		add_setting(loader, "POWER_ON", 1);
		add_setting(loader, "TXPGA1", 4);
		add_setting(loader, "RXPGA1", 3);
		add_setting(loader, "HIFI_ALOOP", 1);
	} else {
		add_setting(loader, "HIFI_ALOOP", 0);
		add_setting(loader, "POWER_ON", 0);
	}
run:
	client = c;
	run_step();
}
