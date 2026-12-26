/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * db2001modem's parts. main.c: the command line, the supervisor, the socket. line.c: frames on
 * the serial line, with the modem's rules for waking it. opa.c: calls on the modem's objects,
 * one at a time. phone.c: battery, power key, LEDs, vibrator. audio.c: earpiece, microphone.
 */
#ifndef MODEM_H
#define MODEM_H

#include <poll.h>
#include <stdint.h>

/* main.c */
double now(void);
void kmsg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* For the tests on a PC (-DSIM): the path below $SIM_ROOT */
const char *path(const char *p);
void monitor(const char *what, const uint8_t *p, int n);	/* a frame, for "monitor" */
struct client;
void client_say(struct client *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void client_end(struct client *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* line.c */
#define PAYLOAD_MAX	252	/* the driver takes 256 bytes in one piece */
int line_open(void);
void line_close(void);
int line_poll(struct pollfd *pfd);	/* fills in up to 2, returns their number */
void line_run(void);
int line_timeout(void);			/* ms until line_run() has something to do, -1: nothing */
void line_send(const uint8_t *payload, int n);	/* only when the frame before is done */
/* called by line.c */
void line_received(const uint8_t *payload, int n);
void line_done(const char *error);	/* the frame is out (NULL) or was not sent */

/* opa.c */
#define OPA_ARGS_MAX	(PAYLOAD_MAX - 26)
struct opa_object {
	uint32_t phys, session, stub;
	char iid[40], name[40];
};
struct opa_args {
	uint8_t b[OPA_ARGS_MAX];
	int n, bad;
};
/* error: NULL if the modem did it, else why not. result: what follows the reply's length */
typedef void (*opa_done)(void *ctx, const char *error, const uint8_t *result, int n);

int opa_ready(void);		/* the objects are known */
int opa_idle(void);		/* nothing asked or waiting */
const char *opa_trouble(void);	/* NULL, or why the modem is not asked at the moment */
void opa_run(void);
int opa_timeout(void);
const struct opa_object *opa_object(const char *iid_or_name_or_phys);
const char *opa_audio(const struct opa_object **loader, uint32_t *callback,
		      const struct opa_object **device);
void opa_call(const struct opa_object *o, uint32_t method, const struct opa_args *a,
	      opa_done done, void *ctx);
void opa_radio(int on, opa_done done, void *ctx);
void arg_int(struct opa_args *a, uint32_t v, int bytes);
void arg_str(struct opa_args *a, const char *s);
int arg_text(struct opa_args *a, const char *text);	/* "u32:5", "u8:0x1", "str:abc" */
uint32_t le32(const uint8_t *p);
/* called by opa.c: the modem's one-way calls */
void phone_notification(uint32_t object, uint32_t method, const uint8_t *args, int n);

/* phone.c */
#define PHONE_FDS	3
void phone_open(void);
int phone_poll(struct pollfd *pfd);
void phone_run(void);
int phone_timeout(void);
void phone_radio(int on, struct client *c);
void phone_status(struct client *c);

/* audio.c */
int audio_busy(void);
void audio_command(struct client *c, int argc, char **argv);
void audio_client_gone(struct client *c);
const char *audio_state(void);

#endif
