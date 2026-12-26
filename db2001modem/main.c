// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * db2001modem -- the one program that talks to the phone's DB2001 modem while Linux runs.
 *
 * Everything that needs the modem goes through it, one request at a time: battery, power key,
 * LEDs and vibrator (phone.c), earpiece and microphone (audio.c).
 *
 *   db2001modem -d [-r off|on]     the service, in the background; -r: switch the radio at start.
 *                                Returns once it runs. A supervisor starts it again if it dies
 *   db2001modem -f [-r off|on]     in the foreground, without the supervisor, messages on stderr (-v: every frame)
 *   db2001modem stop               end it (for p1imodem, uartspy)
 *   db2001modem COMMAND...         ask the running service; exit status 0 if the modem did it:
 *       status                   battery, radio, earpiece, microphone, whether the modem answers
 *       radio on|off
 *       earpiece on [PROFILE]|off, microphone on|off, call OBJECT METHOD [ARG...]: audio.c
 *       monitor                  every frame in both directions, until Ctrl-C
 *
 * The commands go as one line through the abstract Unix socket "db2001modem" (no file: /run is
 * mounted after our start; only root's are answered). The answer is any number of lines with a
 * leading space, then "ok..." or "error...".
 */

#define _GNU_SOURCE	/* struct ucred */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "modem.h"

#define SOCKET		"db2001modem"
#define MAX_CLIENTS	8
#define ALREADY		3	/* exit status: another one runs, or the line is taken */

static struct client {
	int fd;			/* 0: free, -1: gone, but its radio request is not answered yet */
	int asked, monitor;
	char line[600];
	int len;
} clients[MAX_CLIENTS];

/* The client whose radio request the modem has not answered yet */
static struct client *radio_client;

static int verbose;
static volatile sig_atomic_t quit;

double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

const char *path(const char *p)
{
#ifdef SIM
	static char buf[4][300];
	static int i;

	i = (i + 1) % 4;
	snprintf(buf[i], sizeof(buf[i]), "%s%s", getenv("SIM_ROOT"), p);
	return buf[i];
#else
	return p;
#endif
}

/* The kernel log: shown on every console (the display and UART6) */
void kmsg(const char *fmt, ...)
{
	char buf[300];
	va_list ap;
	int fd, n;

	n = snprintf(buf, sizeof(buf), "<4>db2001modem: ");
	va_start(ap, fmt);
	vsnprintf(buf + n, sizeof(buf) - n - 1, fmt, ap);
	va_end(ap);
	strcat(buf, "\n");
	fd = open(path("/dev/kmsg"), O_WRONLY | O_APPEND | O_CLOEXEC);
	if (fd >= 0) {
		/* nothing to do if it fails: there is nowhere else to report */
		(void)!write(fd, buf, strlen(buf));
		close(fd);
	}
	if (verbose)
		fputs(buf + 3, stderr);
}

/* ---- clients of the service ---- */

static void client_close(struct client *c)
{
	audio_client_gone(c);
	close(c->fd);
	memset(c, 0, sizeof(*c));
	if (c == radio_client)
		c->fd = -1;
}

static void client_put(struct client *c, const char *first, const char *fmt, va_list ap)
{
	char buf[1200];
	int n = snprintf(buf, sizeof(buf), "%s", first);

	if (c->fd < 0)
		return;
	n += vsnprintf(buf + n, sizeof(buf) - n - 1, fmt, ap);
	if (n > (int)sizeof(buf) - 2)
		n = sizeof(buf) - 2;
	buf[n++] = '\n';
	/* a client that does not read must not hold the service up: it loses lines */
	(void)!send(c->fd, buf, n, MSG_DONTWAIT | MSG_NOSIGNAL);
}

void client_say(struct client *c, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	client_put(c, " ", fmt, ap);
	va_end(ap);
}

/* The last line. The client is gone then, or closes; its slot is freed when it does */
void client_end(struct client *c, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	client_put(c, "", fmt, ap);
	va_end(ap);
	if (c->fd > 0)
		shutdown(c->fd, SHUT_WR);
	if (c == radio_client) {
		radio_client = NULL;
		if (c->fd < 0)
			c->fd = 0;
	}
}

void monitor(const char *what, const uint8_t *p, int n)
{
	char hex[3 * 300 + 1] = "";
	int i, l = 0, wanted = verbose > 1;

	for (i = 0; i < MAX_CLIENTS; i++)
		wanted |= clients[i].fd > 0 && clients[i].monitor;
	if (!wanted)
		return;
	for (i = 1; i < n && i <= 300; i++)
		l += sprintf(hex + l, " %02x", p[i]);
	for (i = 0; i < MAX_CLIENTS; i++)
		if (clients[i].fd > 0 && clients[i].monitor)
			client_say(&clients[i], "%.3f %s ch%d:%s", now(), what, p[0], hex);
	if (verbose > 1)
		fprintf(stderr, "%.3f %s ch%d:%s\n", now(), what, p[0], hex);
}

static void client_command(struct client *c)
{
	char *argv[40], *s;
	int argc = 0;

	c->asked = 1;
	for (s = strtok(c->line, " \t"); s && argc < 40; s = strtok(NULL, " \t"))
		argv[argc++] = s;
	if (!argc) {
		client_end(c, "error no command");
	} else if (!strcmp(argv[0], "status")) {
		phone_status(c);
	} else if (!strcmp(argv[0], "monitor")) {
		c->monitor = 1;
	} else if (!strcmp(argv[0], "stop")) {
		quit = 1;	/* answered by closing the connection, once the line is free */
	} else if (!strcmp(argv[0], "radio") && argc == 2 &&
		   (!strcmp(argv[1], "on") || !strcmp(argv[1], "off"))) {
		if (radio_client) {
			client_end(c, "error busy with another request");
			return;
		}
		radio_client = c;
		phone_radio(!strcmp(argv[1], "on"), c);
	} else if (!strcmp(argv[0], "earpiece") || !strcmp(argv[0], "microphone") ||
		   !strcmp(argv[0], "call")) {
		audio_command(c, argc, argv);
	} else {
		client_end(c, "error unknown command: %s", argv[0]);
	}
}

static void client_read(struct client *c)
{
	char *nl;
	int n = read(c->fd, c->line + c->len, sizeof(c->line) - 1 - c->len);

	if (n < 0 && (errno == EAGAIN || errno == EINTR))
		return;
	if (n <= 0) {
		client_close(c);
		return;
	}
	if (c->asked)
		return;
	c->len += n;
	c->line[c->len] = 0;
	nl = strchr(c->line, '\n');
	if (nl) {
		*nl = 0;
		client_command(c);
	} else if (c->len == sizeof(c->line) - 1) {
		c->asked = 1;
		client_end(c, "error the command is too long");
	}
}

static socklen_t address(struct sockaddr_un *a)
{
	const char *name = SOCKET;

#ifdef SIM
	name = getenv("SIM_SOCKET");
#endif
	memset(a, 0, sizeof(*a));
	a->sun_family = AF_UNIX;
	return offsetof(struct sockaddr_un, sun_path) + 1 +
	       snprintf(a->sun_path + 1, sizeof(a->sun_path) - 1, "%s", name);
}

static void client_accept(int listener)
{
	struct ucred cred = { .uid = -1 };
	socklen_t len = sizeof(cred);
	int i, fd = accept4(listener, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);

	if (fd < 0)
		return;
	getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len);
	for (i = 0; i < MAX_CLIENTS && clients[i].fd; i++)
		;
	if (cred.uid != geteuid() || i == MAX_CLIENTS) {
		const char *s = i == MAX_CLIENTS ? "error too many clients\n" : "error only for root\n";

		(void)!send(fd, s, strlen(s), MSG_DONTWAIT | MSG_NOSIGNAL);
		close(fd);
		return;
	}
	clients[i].fd = fd;
}

/* ---- the service ---- */

static void on_signal(int sig)
{
	(void)sig;
	quit = 1;
}

static void to_null(void)
{
	int fd = open("/dev/null", O_RDWR);

	if (fd < 0)
		return;
	dup2(fd, 0);
	dup2(fd, 1);
	dup2(fd, 2);
	if (fd > 2)
		close(fd);
}

static int earliest(int a, int b)
{
	return a < 0 ? b : b < 0 || a < b ? a : b;
}

/* ready_fd: gets a byte once the service runs, -1: in the foreground */
static int serve(int set_radio, int ready_fd)
{
	struct sigaction sa = { .sa_handler = on_signal };	/* no SA_RESTART: end the poll */
	struct pollfd pfd[1 + MAX_CLIENTS + 1 + PHONE_FDS];
	struct sockaddr_un a;
	double quit_at = 0;
	int listener, i, n, ms;

	listener = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (listener < 0 || bind(listener, (struct sockaddr *)&a, address(&a)) ||
	    listen(listener, MAX_CLIENTS)) {
		if (errno == EADDRINUSE)
			fprintf(stderr, "db2001modem is already running\n");
		else
			perror("socket");
		return ALREADY;
	}
	if (line_open())
		return ALREADY;
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);
	phone_open();
	if (set_radio >= 0)
		phone_radio(set_radio, NULL);
	if (ready_fd >= 0) {
		to_null();
		(void)!write(ready_fd, "", 1);
		close(ready_fd);
	}

	for (;;) {
		line_run();
		if (!quit)
			phone_run();
		opa_run();
		if (quit) {
			/* not in the middle of a call or a sound setup */
			if (!quit_at)
				quit_at = now() + 10;
			if ((opa_idle() && !audio_busy()) || now() >= quit_at)
				break;
		}

		pfd[0] = (struct pollfd){ .fd = quit ? -1 : listener, .events = POLLIN };
		for (i = 0; i < MAX_CLIENTS; i++)
			pfd[1 + i] = (struct pollfd){ .fd = clients[i].fd > 0 ? clients[i].fd : -1,
						      .events = POLLIN };
		n = 1 + MAX_CLIENTS;
		n += line_poll(pfd + n);
		if (!quit)
			n += phone_poll(pfd + n);
		ms = earliest(line_timeout(), opa_timeout());
		ms = earliest(ms, quit ? 100 : phone_timeout());
		if (poll(pfd, n, ms) < 0) {
			if (errno == EINTR)
				continue;
			kmsg("poll: %s", strerror(errno));
			break;
		}
		/* the clients first: a new one takes a slot whose pfd is from before it */
		for (i = 0; i < MAX_CLIENTS; i++)
			if (pfd[1 + i].revents)
				client_read(&clients[i]);
		if (pfd[0].revents)
			client_accept(listener);
	}
	line_close();
	return quit ? 0 : 1;
}

/* Restarts the service when it dies. The first one's start is the caller's result */
static int start(int set_radio)
{
	int ready[2], first = 1, status;
	struct timespec wait = { .tv_sec = 5 };
	pid_t pid;
	char c;

	if (pipe(ready)) {
		perror("pipe");
		return 1;
	}
	pid = fork();
	if (pid < 0) {
		perror("fork");
		return 1;
	}
	if (pid) {
		/* until the service runs or has failed: it has its own session by then, so a
		 * terminal that closes right after this (ssh -t) does not take it along */
		close(ready[1]);
		return read(ready[0], &c, 1) == 1 ? 0 : 1;
	}
	close(ready[0]);
	setsid();
#ifndef SIM
	(void)!chdir("/");
#endif
	signal(SIGHUP, SIG_IGN);
	signal(SIGTERM, SIG_IGN);	/* the service gets one too, and ends when it is done */
	signal(SIGINT, SIG_IGN);
	for (;;) {
		pid = fork();
		if (!pid) {
			prctl(PR_SET_PDEATHSIG, SIGTERM);
			signal(SIGTERM, SIG_DFL);
			exit(serve(first ? set_radio : -1, first ? ready[1] : -1));
		}
		if (first) {
			close(ready[1]);
			to_null();
		}
		if (pid > 0) {
			while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
				;
			if (WIFEXITED(status) && (!WEXITSTATUS(status) ||
						  (first && WEXITSTATUS(status) == ALREADY)))
				return WEXITSTATUS(status);
			if (!WIFEXITED(status) || WEXITSTATUS(status) != ALREADY)
				kmsg("the service ended (status 0x%x): starting it again", status);
		}
		first = 0;
		nanosleep(&wait, NULL);
	}
}

/* ---- the client ---- */

static int ask(int argc, char **argv)
{
	struct sockaddr_un a;
	int i, fd = socket(AF_UNIX, SOCK_STREAM, 0), result = 1, answered = 0;
	char line[1300];
	FILE *f;

	if (fd < 0 || connect(fd, (struct sockaddr *)&a, address(&a))) {
		fprintf(stderr, "db2001modem is not running\n");
		return 2;
	}
	f = fdopen(fd, "r+");
	if (!f)
		return 1;
	for (i = 0; i < argc; i++)
		fprintf(f, "%s%s", i ? " " : "", argv[i]);
	fputc('\n', f);
	fflush(f);
	while (fgets(line, sizeof(line), f)) {
		if (line[0] == ' ') {
			fputs(line + 1, stdout);
			fflush(stdout);
			continue;
		}
		answered = 1;
		result = strncmp(line, "ok", 2) != 0;
		if (result)
			fprintf(stderr, "db2001modem: %s", line);
		else if (line[2] == ' ')
			fputs(line + 3, stdout);
	}
	if (!answered && !strcmp(argv[0], "stop")) {
		/* until its address is free, so that it can be started again at once */
		fclose(f);
		for (i = 0; i < 200; i++) {
			fd = socket(AF_UNIX, SOCK_STREAM, 0);
			result = connect(fd, (struct sockaddr *)&a, address(&a));
			close(fd);
			if (result)
				return 0;
			usleep(10000);
		}
		fprintf(stderr, "db2001modem does not end\n");
		return 1;
	}
	if (!answered)
		fprintf(stderr, "db2001modem ended without an answer\n");
	return result;
}

int main(int argc, char **argv)
{
	int mode = 0, set_radio = -1, c;

	if (argc > 1 && argv[1][0] != '-')
		return ask(argc - 1, argv + 1);
	while ((c = getopt(argc, argv, "dfvr:")) != -1) {
		if (c == 'd' || c == 'f') {
			mode = c;
		} else if (c == 'v') {
			verbose = 2;
		} else if (c == 'r' && (!strcmp(optarg, "off") || !strcmp(optarg, "on"))) {
			set_radio = !strcmp(optarg, "on");
		} else {
			mode = 0;
			break;
		}
	}
	if (!mode || optind != argc) {
		fprintf(stderr, "usage: db2001modem -d|-f [-v] [-r off|on]\n"
			"       db2001modem status | monitor | stop | radio on|off\n"
			"       db2001modem earpiece on [handset_call|farfield_call|handset_play] | off\n"
			"       db2001modem microphone on|off\n"
			"       db2001modem call OBJECT METHOD [u32:N|u16:N|u8:N|str:TEXT...]\n");
		return 1;
	}
	if (mode == 'd')
		return start(set_radio);
	if (!verbose)
		verbose = 1;
	return serve(set_radio, -1);
}
