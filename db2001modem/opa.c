// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * OPA (EMP's "Open Platform API"): calls on the DB2001 modem's objects, the way Symbian's
 * BServer makes them, on the sessions it opened before the handover.
 *
 * Channel 22: 0x16, segment flag 0, then 32-bit LE words.
 *   call          8, session, request id, stub, 0, method, arguments (packed)
 *   reply         9, status (0 = done), request id, length, result
 *   notification  12, object, length, method, arguments: one-way, from the modem
 * Channel 0 (CAIF control): RADIO_SET 08 <0|1>, answered with 28 or 38 (38: was in that state).
 *
 * The objects' addresses are from the scan linuxhandover makes right before the handover:
 * other/opa.txt on the card, "<phys> <IID> <session> <stub> [name]". The modem dereferences
 * them, and one from another Symbian boot hangs it: such a file is never used.
 *
 * One request at a time, the next only after the answer. Without an answer three times in a
 * row, or after a LINK_ERR, the modem is left alone and tried again every few minutes.
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "modem.h"

#define CH_CONTROL	0
#define CH_OPA		22
#define CTRL_LINK_ERR	0x02
#define CTRL_RADIO_SET	0x08
#define CTRL_RSP	0x20

#define OPA_FILE	"/media/card/other/opa.txt"
#define APF_FILE	"/media/card/other/opa_apf.txt"
/* opa.txt's time once it was found good: after a kexec (same modem session) it still is */
#define OPA_OK_FILE	"/media/card/other/opa.ok"
#define OPA_MAX_AGE_S	1800	/* the scan before our boot; older: another Symbian boot's */
#define LOAD_RETRY_S	10	/* the card is mounted late */

#define IID_AUDIO_DEVICE	"7e23dfe6"
#define AUDIO_MANAGER_SESSION	0x6a502ca8	/* in every trace and dump so far */

#define REPLY_S		4
#define MAX_UNANSWERED	3
#define RETRY_S		300

static struct opa_object objects[200];
static int nobjects;
static int load_state;		/* 0: no opa.txt yet, 1: loaded, -1: not usable */
static double load_at;
static time_t scan_time;

static struct request {
	uint8_t payload[PAYLOAD_MAX];
	int n;
	opa_done done;
	void *ctx;
} queue[16];
static int head, count;
static enum { FREE, SENDING, WAITING } busy;	/* queue[head] */
static double waiting_since;
static uint32_t request_id;
static int unanswered;
static const char *trouble;
static double trouble_since;

uint32_t le32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = v;
	p[1] = v >> 8;
	p[2] = v >> 16;
	p[3] = v >> 24;
}

/* ---- the objects ---- */

static void load(void)
{
	struct timespec up;
	struct stat st;
	char line[200];
	time_t boot;
	FILE *f;

	if (stat(path(OPA_FILE), &st) < 0)
		return;
	clock_gettime(CLOCK_BOOTTIME, &up);
	boot = time(NULL) - up.tv_sec;
#ifdef SIM
	if (getenv("SIM_BOOT"))
		boot = atol(getenv("SIM_BOOT"));
#endif
	if (st.st_mtime < boot - OPA_MAX_AGE_S || st.st_mtime > boot + 60) {
		long taken = 0;

		f = fopen(path(OPA_OK_FILE), "r");
		if (f) {
			if (fscanf(f, "%ld", &taken) != 1)
				taken = 0;
			fclose(f);
		}
		if (taken != (long)st.st_mtime) {
			kmsg(OPA_FILE " is not from the Symbian boot before this handover (%ld s"
			     " before it): the modem is not asked", (long)(boot - st.st_mtime));
			load_state = -1;
			return;
		}
	} else {
		f = fopen(path(OPA_OK_FILE), "w");
		if (f) {
			fprintf(f, "%ld\n", (long)st.st_mtime);
			fclose(f);
		}
	}
	f = fopen(path(OPA_FILE), "r");
	if (!f)
		return;
	nobjects = 0;
	while (nobjects < (int)(sizeof(objects) / sizeof(objects[0])) && fgets(line, sizeof(line), f)) {
		struct opa_object *o = &objects[nobjects];

		memset(o, 0, sizeof(*o));
		if (sscanf(line, "%x %39s %x %x %39s", &o->phys, o->iid, &o->session, &o->stub,
			   o->name) >= 4 && o->stub)
			nobjects++;
	}
	fclose(f);
	if (!nobjects)
		return;
	scan_time = st.st_mtime;
	load_state = 1;
	kmsg("%d modem objects from " OPA_FILE, nobjects);
}

int opa_ready(void)
{
	return load_state == 1;
}

/* The first one with that name, IID (or its beginning) or address in opa.txt */
const struct opa_object *opa_object(const char *s)
{
	size_t n = strlen(s);
	char phys[12];
	int i;

	for (i = 0; i < nobjects && n >= 8; i++) {
		snprintf(phys, sizeof(phys), "%x", objects[i].phys);
		if (!strcmp(s, objects[i].name) || !strcmp(s, phys) || !strncmp(objects[i].iid, s, n))
			return &objects[i];
	}
	return NULL;
}

/*
 * For sound: the audio server's profile loader with its callback, and the audio manager's
 * IAudioDevice. From opa_apf.txt, "<phys> <session> <stub> <callback> <last method>", of the
 * same scan: the loader is the one line whose last method was 22 (startuphandler's has 21).
 * A wrong callback hangs the modem: anything unclear is an error. Returns NULL if all is well.
 */
const char *opa_audio(const struct opa_object **loader, uint32_t *callback,
		      const struct opa_object **device)
{
	uint32_t apf[16], phys, session, stub, cb;
	int napf = 0, fits = 0, devices = 0, method, i, j;
	struct stat st;
	char line[200];
	FILE *f;

	if (!opa_ready())
		return "the modem's objects are not known (no usable opa.txt)";
	f = fopen(path(APF_FILE), "r");
	if (!f || fstat(fileno(f), &st)) {
		if (f)
			fclose(f);
		return "no other/opa_apf.txt: needs a linuxhandover that writes it";
	}
	*loader = *device = NULL;
	while (fgets(line, sizeof(line), f)) {
		if (line[0] == '#' ||
		    sscanf(line, "%x %x %x %x %d", &phys, &session, &stub, &cb, &method) != 5)
			continue;
		if (napf < 16)
			apf[napf++] = phys;
		if (method != 22)
			continue;
		fits++;
		*callback = cb;
		for (i = 0; i < nobjects; i++)
			if (objects[i].phys == phys && objects[i].session == session &&
			    objects[i].stub == stub &&
			    !strncmp(objects[i].iid, IID_AUDIO_DEVICE, 8))
				*loader = &objects[i];
	}
	fclose(f);
	if (st.st_mtime < scan_time - 2 || st.st_mtime > scan_time + 60)
		return "opa_apf.txt and opa.txt are not from the same scan";
	if (fits != 1)
		return "not exactly one profile loader in opa_apf.txt";
	if (!*loader)
		return "opa_apf.txt's profile loader is not in opa.txt";
	if (*callback >> 24 != 0x28)
		return "the profile loader's callback is not a modem address";
	for (i = 0; i < nobjects; i++) {
		if (strncmp(objects[i].iid, IID_AUDIO_DEVICE, 8) ||
		    objects[i].session != AUDIO_MANAGER_SESSION)
			continue;
		for (j = 0; j < napf && apf[j] != objects[i].phys; j++)
			;
		if (j < napf)
			return "the audio manager's device is listed as a profile loader";
		devices++;
		*device = &objects[i];
	}
	return devices == 1 ? NULL : "not exactly one device of the audio manager in opa.txt";
}

/* ---- arguments ---- */

void arg_int(struct opa_args *a, uint32_t v, int bytes)
{
	if (a->n + bytes > OPA_ARGS_MAX) {
		a->bad = 1;
		return;
	}
	for (; bytes > 0; bytes--, v >>= 8)
		a->b[a->n++] = v;
}

/* u32 length in characters with the NUL, then UTF-16 with the NUL */
void arg_str(struct opa_args *a, const char *s)
{
	arg_int(a, strlen(s) + 1, 4);
	do {
		if ((unsigned char)*s > 0x7e)
			a->bad = 1;
		arg_int(a, (unsigned char)*s, 2);
	} while (*s++);
}

int arg_text(struct opa_args *a, const char *text)
{
	const char *v = strchr(text, ':');
	unsigned long long n;
	char *end;
	int bytes;

	if (!v)
		return -1;
	v++;
	if (!strncmp(text, "str:", 4)) {
		arg_str(a, v);
		return a->bad ? -1 : 0;
	}
	bytes = !strncmp(text, "u32:", 4) ? 4 : !strncmp(text, "u16:", 4) ? 2 :
		!strncmp(text, "u8:", 3) ? 1 : 0;
	if (!bytes || !isdigit((unsigned char)*v))
		return -1;
	n = strtoull(v, &end, 0);
	if (*end || n >> (8 * bytes))
		return -1;
	arg_int(a, n, bytes);
	return a->bad ? -1 : 0;
}

/* ---- the queue ---- */

const char *opa_trouble(void)
{
	return trouble && now() - trouble_since < RETRY_S ? trouble : NULL;
}

int opa_idle(void)
{
	return !count;
}

static void in_trouble(const char *why)
{
	if (!trouble)
		kmsg("%s: asking it again in %d s", why, RETRY_S);
	trouble = why;
	trouble_since = now();
}

/* queue[head] is done; its callback may queue the next */
static void finish(const char *error, const uint8_t *result, int n)
{
	struct request r = queue[head];

	head = (head + 1) % 16;
	count--;
	busy = FREE;
	if (r.done)
		r.done(r.ctx, error, result, n);
}

static struct request *enqueue(opa_done done, void *ctx)
{
	struct request *r;
	const char *why = opa_trouble();

	if (!why && count == 16)
		why = "too many requests are waiting";
	if (why) {
		if (done)
			done(ctx, why, NULL, 0);
		return NULL;
	}
	r = &queue[(head + count++) % 16];
	r->done = done;
	r->ctx = ctx;
	return r;
}

void opa_call(const struct opa_object *o, uint32_t method, const struct opa_args *a,
	      opa_done done, void *ctx)
{
	struct request *r = enqueue(done, ctx);

	if (!r)
		return;
	memset(r->payload, 0, 26);
	r->payload[0] = CH_OPA;
	put32(r->payload + 2, 8);
	put32(r->payload + 6, o->session);
	put32(r->payload + 14, o->stub);
	put32(r->payload + 22, method);
	r->n = 26;
	if (a) {
		memcpy(r->payload + 26, a->b, a->n);
		r->n += a->n;
	}
}

void opa_radio(int on, opa_done done, void *ctx)
{
	struct request *r = enqueue(done, ctx);

	if (!r)
		return;
	r->payload[0] = CH_CONTROL;
	r->payload[1] = CTRL_RADIO_SET;
	r->payload[2] = on;
	r->n = 3;
}

void line_done(const char *error)
{
	if (busy != SENDING)
		return;
	if (error) {
		in_trouble(error);
		finish(error, NULL, 0);
		return;
	}
	busy = WAITING;
	waiting_since = now();
}

void opa_run(void)
{
	if (!load_state && now() >= load_at) {
		load_at = now() + LOAD_RETRY_S;
		load();
	}
	if (busy == WAITING && now() - waiting_since >= REPLY_S) {
		if (++unanswered >= MAX_UNANSWERED)
			in_trouble("the modem does not answer");
		finish("no reply from the modem", NULL, 0);
	}
	/* what was queued before the trouble came */
	while (busy == FREE && count && opa_trouble())
		finish(opa_trouble(), NULL, 0);
	if (busy == FREE && count) {
		struct request *r = &queue[head];

		if (r->payload[0] == CH_OPA) {
			/* its own block per process: a late reply to the run before is never ours */
			if (!request_id)
				request_id = 0x5b000001 | (getpid() & 0xfff) << 12;
			put32(r->payload + 10, request_id++);
		}
		busy = SENDING;
		line_send(r->payload, r->n);
	}
}

int opa_timeout(void)
{
	double at = -1, left;

	if (busy == WAITING)
		at = waiting_since + REPLY_S;
	else if (busy == FREE && count)
		return 0;
	else if (!load_state)
		at = load_at;
	if (at < 0)
		return -1;
	left = at - now();
	return left > 0 ? (int)(left * 1000) + 1 : 0;
}

void line_received(const uint8_t *p, int n)
{
	static char refused[60];
	const uint8_t *r = queue[head].payload;
	uint32_t len;

	if (n >= 2 && p[0] == CH_CONTROL) {
		if (p[1] == CTRL_LINK_ERR) {
			in_trouble("the modem reports a line error (LINK_ERR)");
		} else if (n >= 3 && (p[1] & 0x0f) == CTRL_RADIO_SET && (p[1] & CTRL_RSP) &&
			   busy == WAITING && r[0] == CH_CONTROL) {
			unanswered = 0;
			trouble = NULL;
			finish(NULL, p + 2, 1);
		}
		return;
	}
	if (n < 18 || p[0] != CH_OPA || p[1])
		return;
	if (le32(p + 2) == 12) {
		phone_notification(le32(p + 6), le32(p + 14), p + 18, n - 18);
		return;
	}
	if (le32(p + 2) != 9 || busy != WAITING || r[0] != CH_OPA || memcmp(p + 10, r + 10, 4))
		return;
	unanswered = 0;
	if (trouble)
		kmsg("the modem answers again");
	trouble = NULL;
	if (le32(p + 6)) {
		snprintf(refused, sizeof(refused), "the modem refused it (status 0x%x)", le32(p + 6));
		finish(refused, NULL, 0);
		return;
	}
	len = le32(p + 14);
	if (len > (uint32_t)n - 18)
		len = n - 18;
	finish(NULL, p + 18, len);
}
