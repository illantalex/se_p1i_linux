// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * p1icall -- a test call between the P1i and a PC: microphone, Opus, UDP, loudspeaker or
 * earpiece, both ways at once. For trying out the phone's audio path (NOTES-modem-audio.md 12.41),
 * not for real calls: NOTHING IS ENCRYPTED, so only over USB or a network of one's own.
 *
 *   p1icall [options] PEER_ADDRESS
 *     -a alsa          the phone's sound card, 8 kHz mono (route Earpiece: see call.sh)
 *     -a pulse         the PC's microphone and loudspeaker (parec and pacat); with headphones,
 *                      or the phone hears itself
 *     -a file:NAME     send this raw file (s16le, 8 kHz, mono) over and over, no sound
 *     -a null          send silence, no sound (default)
 *     -w NAME          write what would be heard to a raw file
 *     -p PORT          UDP port on both sides (default 7078)
 *     -d SECONDS       stop after this time (default: Ctrl-C)
 *     -b BITRATE -c COMPLEXITY    encoder (default 12000, 5)
 *     -j FRAMES        frames of 20 ms kept waiting against jitter (default 2)
 *     -g on|off        the microphone's voice brought to an even level, without the rumble below
 *                      250 Hz (default: on with pulse; a PC's microphone was 15 dB too quiet)
 *     -L PERCENT       throw away received packets, to try out losses
 *     -q               no line of numbers every 5 s
 *
 * Packets come from PEER_ADDRESS only. One packet per 20 ms: "P1", sequence number (16 bits),
 * the sender's clock and the peer's clock as last seen (32 bits, ms, for the round trip), the
 * Opus frame; all big endian.
 *
 * libopus is linked as the shared library both sides have (Debian: libopus0), without its
 * header:
 *   gcc -O2 -Wall -o p1icall-pc p1icall.c -l:libopus.so.0 -lm
 *   arm-linux-gnueabi-gcc -O2 -Wall -s -o p1icall p1icall.c -L<dir with the phone's copy> \
 *           -l:libopus.so.0 -Wl,--allow-shlib-undefined -lm
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <sound/asound.h>

#define RATE		8000
#define FRAME		160	/* 20 ms, one packet */
#define BLOCK		40	/* 5 ms, one half of the DSP's buffer */
#define PLAY_BUFFER	240	/* 30 ms: 20 ms, enough without the codec (12.39), dropped out */
#define HEADER		12
#define PACKET_MAX	400
#define SLOTS		64	/* packets waiting, a power of 2 */
#define CONCEAL_MAX	5	/* frames made up in a row before giving up */
#define BACKLOG_TIME	10	/* frames (200 ms) with a backlog before it is dropped at once */
#define BACKLOG_MAX	4	/* frames more than wanted that are left to the slow way */

/* From opus.h and opus_defines.h */
typedef struct OpusEncoder OpusEncoder;
typedef struct OpusDecoder OpusDecoder;
OpusEncoder *opus_encoder_create(int32_t rate, int channels, int application, int *error);
int32_t opus_encode(OpusEncoder *e, const int16_t *pcm, int frame, unsigned char *data, int32_t max);
int opus_encoder_ctl(OpusEncoder *e, int request, ...);
OpusDecoder *opus_decoder_create(int32_t rate, int channels, int *error);
int opus_decode(OpusDecoder *d, const unsigned char *data, int32_t len, int16_t *pcm, int frame,
		int fec);
#define OPUS_APPLICATION_VOIP	2048
#define OPUS_SET_BITRATE	4002
#define OPUS_SET_COMPLEXITY	4010

static volatile sig_atomic_t quit;

static double now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static uint32_t now_ms(void)
{
	return (uint32_t)(uint64_t)(now() * 1000);
}

static double cpu(void)
{
	struct timespec t;

	clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static void die(const char *what)
{
	perror(what);
	exit(1);
}

/* ---- sound: read_block() waits for the next block, write_block() queues one ---- */

static enum { A_NULL, A_FILE, A_ALSA, A_PULSE } audio = A_NULL;
static FILE *send_file;
static int cap_fd = -1, play_fd = -1;
static pid_t children[2];
static unsigned int xruns;

static struct snd_interval *interval(struct snd_pcm_hw_params *p, int n)
{
	return &p->intervals[n - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
}

static void set_interval(struct snd_pcm_hw_params *p, int n, unsigned int v)
{
	interval(p, n)->min = interval(p, n)->max = v;
	interval(p, n)->integer = 1;
}

static void set_mask(struct snd_pcm_hw_params *p, int n, unsigned int bit)
{
	struct snd_mask *m = &p->masks[n - SNDRV_PCM_HW_PARAM_FIRST_MASK];

	memset(m, 0, sizeof(*m));
	m->bits[bit / 32] = 1u << (bit % 32);
}

/* The kernel's interface directly: no alsa-lib needed for the build */
static int alsa_open(const char *name, unsigned int buffer)
{
	struct snd_pcm_hw_params hw;
	struct snd_pcm_sw_params sw;
	int fd = open(name, O_RDWR), i;

	if (fd < 0)
		die(name);
	memset(&hw, 0, sizeof(hw));
	memset(hw.masks, 0xff, sizeof(hw.masks));
	for (i = SNDRV_PCM_HW_PARAM_FIRST_INTERVAL; i <= SNDRV_PCM_HW_PARAM_LAST_INTERVAL; i++)
		interval(&hw, i)->max = ~0u;
	hw.rmask = hw.info = ~0u;
	set_mask(&hw, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
	set_mask(&hw, SNDRV_PCM_HW_PARAM_FORMAT, SNDRV_PCM_FORMAT_S16_LE);
	set_interval(&hw, SNDRV_PCM_HW_PARAM_CHANNELS, 1);
	set_interval(&hw, SNDRV_PCM_HW_PARAM_RATE, RATE);
	set_interval(&hw, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, BLOCK);
	set_interval(&hw, SNDRV_PCM_HW_PARAM_BUFFER_SIZE, buffer);
	if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hw))
		die("sound card: 8 kHz mono refused (is the route Earpiece?)");
	memset(&sw, 0, sizeof(sw));
	sw.period_step = 1;
	sw.avail_min = BLOCK;
	sw.start_threshold = 1u << 30;	/* started by hand */
	sw.stop_threshold = buffer;
	for (sw.boundary = buffer; sw.boundary * 2 <= 0x7fffffffu - buffer; )
		sw.boundary *= 2;
	if (ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sw))
		die("sound card: sw_params");
	return fd;
}

static void alsa_start(void)
{
	static int16_t zeros[PLAY_BUFFER];
	struct snd_xferi x = { .buf = zeros, .frames = PLAY_BUFFER };

	ioctl(play_fd, SNDRV_PCM_IOCTL_DROP);
	ioctl(cap_fd, SNDRV_PCM_IOCTL_DROP);
	if (ioctl(play_fd, SNDRV_PCM_IOCTL_PREPARE) || ioctl(cap_fd, SNDRV_PCM_IOCTL_PREPARE) ||
	    ioctl(play_fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x) ||
	    ioctl(play_fd, SNDRV_PCM_IOCTL_START) || ioctl(cap_fd, SNDRV_PCM_IOCTL_START))
		die("sound card: start");
}

/* One of the pulse tools with its raw end on a pipe */
static int child(const char *tool, int reads, pid_t *pid)
{
	int p[2];

	if (pipe(p))
		die("pipe");
	*pid = fork();
	if (*pid < 0)
		die("fork");
	if (!*pid) {
		dup2(p[reads ? 1 : 0], reads ? 1 : 0);
		close(p[0]);
		close(p[1]);
		signal(SIGINT, SIG_IGN);	/* the parent ends it */
		execlp(tool, tool, "--raw", "--rate=8000", "--channels=1", "--format=s16le",
		       "--latency-msec=20", "--client-name=p1icall", (char *)NULL);
		die(tool);
	}
	close(p[reads ? 1 : 0]);
	fcntl(p[reads ? 0 : 1], F_SETFD, FD_CLOEXEC);
	return p[reads ? 0 : 1];
}

static void audio_open(void)
{
	static int16_t zeros[2 * FRAME];

	switch (audio) {
	case A_ALSA:
		play_fd = alsa_open("/dev/snd/pcmC0D0p", PLAY_BUFFER);
		cap_fd = alsa_open("/dev/snd/pcmC0D0c", 4 * PLAY_BUFFER);
		alsa_start();
		break;
	case A_PULSE:
		play_fd = child("pacat", 0, &children[0]);
		cap_fd = child("parec", 1, &children[1]);
		if (write(play_fd, zeros, sizeof(zeros)) < 0)
			die("pacat");
		break;
	default:
		break;
	}
}

static void audio_close(void)
{
	int i;

	for (i = 0; i < 2; i++)
		if (children[i] > 0) {
			kill(children[i], SIGTERM);
			waitpid(children[i], NULL, 0);
		}
}

static int read_block(int16_t *b)
{
	static double next;
	size_t got = 0;
	ssize_t n;

	if (audio == A_ALSA) {
		struct snd_xferi x = { .buf = b, .frames = BLOCK };

		if (!ioctl(cap_fd, SNDRV_PCM_IOCTL_READI_FRAMES, &x))
			return 0;
		if (errno == EINTR)
			return -1;
		xruns++;
		alsa_start();
		memset(b, 0, BLOCK * 2);
		return 0;
	}
	if (audio == A_PULSE) {
		while (got < BLOCK * 2) {
			n = read(cap_fd, (char *)b + got, BLOCK * 2 - got);
			if (n < 0 && errno == EINTR && !quit)
				continue;
			if (n <= 0)
				return -1;
			got += n;
		}
		return 0;
	}
	/* no sound: the clock sets the pace */
	if (!next)
		next = now();
	next += (double)BLOCK / RATE;
	if (next > now())
		usleep((next - now()) * 1e6);
	memset(b, 0, BLOCK * 2);
	if (send_file && fread(b, 2, BLOCK, send_file) < BLOCK)
		rewind(send_file);
	return 0;
}

static void write_block(int16_t *b)
{
	if (audio == A_ALSA) {
		struct snd_xferi x = { .buf = b, .frames = BLOCK };

		if (ioctl(play_fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x) && errno != EINTR) {
			xruns++;
			alsa_start();
		}
	} else if (audio == A_PULSE) {
		if (write(play_fd, b, BLOCK * 2) < 0 && errno != EINTR) {
			perror("pacat");
			quit = 1;
		}
	}
}

/* ---- the microphone's level (floating point: too slow for the phone's CPU, not needed there) ---- */

#define LEVEL_WANTED	4500.0	/* rms of loud speech; with 2000 a call was too quiet */
#define GAIN_MAX	24.0
#define PEAK_SOFT	10000.0	/* above it peaks grow 4 times slower: 32767 only from 101000 */

static double mic_gain = 1;

static void even_level(int16_t *b)
{
	/* two Butterworth high-passes of second order at 250 Hz */
	static double x1[2], x2[2], y1[2], y2[2], noise = 50, level, peak_now;
	const double w = tan(M_PI * 250 / RATE), k = 1 / (1 + M_SQRT2 * w + w * w);
	const double a1 = 2 * (w * w - 1) * k, a2 = (1 - M_SQRT2 * w + w * w) * k;
	double v[FRAME], rms = 0, want, old = mic_gain;
	int i, j;

	for (i = 0; i < FRAME; i++) {
		double x = b[i], y;

		for (j = 0; j < 2; j++) {
			y = k * (x - 2 * x1[j] + x2[j]) - a1 * y1[j] - a2 * y2[j];
			x2[j] = x1[j];
			x1[j] = x;
			y2[j] = y1[j];
			y1[j] = y;
			x = y;
		}
		v[i] = x;
		rms += x * x;
	}
	rms = sqrt(rms / FRAME);
	/* the noise: down at once, up slowly (doubles in about 7 s); speech: well above it */
	noise = fmax(fmin(rms, noise * 1.002), 5);
	if (rms > 4 * noise && rms > 40) {
		level = level ? level + (rms - level) * (rms > level ? 0.2 : 0.02) : rms;
		want = fmin(fmax(LEVEL_WANTED / level, 1), GAIN_MAX);
		mic_gain += (want - mic_gain) * (want < mic_gain ? 0.3 : 0.05);
	}
	for (i = 0; i < FRAME; i++) {
		/* the change spread over the frame; peaks (falling by half in 14 ms) held down apart
		   from it, so that a click does not make the speech after it quiet */
		double y = v[i] * (old + (mic_gain - old) * i / FRAME);

		peak_now = fmax(fabs(y), peak_now * 0.994);
		if (peak_now > PEAK_SOFT)
			y *= (PEAK_SOFT + (peak_now - PEAK_SOFT) / 4) / peak_now;
		b[i] = lrint(fmax(fmin(y, 32767), -32768));
	}
}

/* ---- received packets, until their turn comes ---- */

static struct slot {
	int len;		/* 0: empty */
	uint16_t seq;
	unsigned char data[PACKET_MAX];
} slots[SLOTS];
static int playing;		/* 0: collecting packets until there are "target" */
static uint16_t next_seq, newest;
static int have_any, target = 2;
static unsigned int received, lost, concealed, late, skipped, restarts, unsent;

static void slots_clear(void)
{
	int i;

	for (i = 0; i < SLOTS; i++)
		slots[i].len = 0;
	have_any = playing = 0;
}

static int depth(void)
{
	return have_any ? (int16_t)(newest - next_seq) + 1 : 0;
}

/*
 * What the peer sent and did not arrive (yet), from the sequence numbers alone: next_frame()
 * starts afresh after a gap and cannot tell how long it was
 */
static void count_lost(uint16_t seq)
{
	static uint16_t highest;
	static unsigned int sent, came;
	int ahead = (int16_t)(seq - highest);

	if (!came || ahead < -SLOTS)
		ahead = 1;		/* the first, or the peer was started again */
	if (ahead > 0) {
		sent += ahead;
		highest = seq;
	}
	came++;
	lost = sent > came ? sent - came : 0;
}

static void store(uint16_t seq, const unsigned char *data, int len)
{
	int ahead = (int16_t)(seq - next_seq);
	struct slot *s = &slots[seq % SLOTS];

	count_lost(seq);

	/* far off: a long gap in the network, or the peer was started again */
	if (have_any && (ahead >= SLOTS || ahead < -SLOTS)) {
		slots_clear();
		restarts++;
	}
	if (!have_any) {
		have_any = 1;
		next_seq = newest = seq;
	} else if (ahead < 0) {
		if (playing) {
			late++;
			return;
		}
		next_seq = seq;		/* out of order, before the start */
	}
	if ((int16_t)(seq - newest) > 0)
		newest = seq;
	s->seq = seq;
	s->len = len;
	memcpy(s->data, data, len);
}

static struct slot *slot_next(void)
{
	struct slot *s = &slots[next_seq % SLOTS];

	return s->len && s->seq == next_seq ? s : NULL;
}

/* The next 20 ms to play */
static void next_frame(OpusDecoder *dec, int16_t *out)
{
	static int made_up, least = SLOTS, count, least_now = SLOTS, count_now;
	struct slot *s;

	memset(out, 0, FRAME * 2);
	if (!playing) {
		if (depth() < target)
			return;
		playing = 1;
		made_up = count = count_now = 0;
		least = least_now = SLOTS;
	}
	/*
	 * The network stood still and then brought everything at once: go on with the newest,
	 * or the whole delay stays in the call. The last frame dropped is decoded, for the
	 * decoder's state.
	 */
	if (depth() < least_now)
		least_now = depth();
	if (++count_now >= BACKLOG_TIME) {
		int n = least_now > target + BACKLOG_MAX ? least_now - target : 0;

		skipped += n;
		for (; n > 0; n--) {
			s = slot_next();
			if (s && n == 1)
				opus_decode(dec, s->data, s->len, out, FRAME, 0);
			slots[next_seq++ % SLOTS].len = 0;
		}
		least_now = SLOTS;
		count_now = 0;
	}
	/* The two sound clocks differ: with more waiting than needed for 1 s, skip a frame */
	if (depth() < least)
		least = depth();
	if (++count >= 50) {
		if (least > target) {
			s = slot_next();
			if (s) {
				opus_decode(dec, s->data, s->len, out, FRAME, 0);
				s->len = 0;
			}
			next_seq++;
			skipped++;
		}
		least = SLOTS;
		count = 0;
	}
	s = slot_next();
	if (s) {
		if (opus_decode(dec, s->data, s->len, out, FRAME, 0) != FRAME)
			memset(out, 0, FRAME * 2);
		s->len = 0;
		next_seq++;
		made_up = 0;
		return;
	}
	/* Missing: made up by the decoder. Later ones here: it is lost; else it may still come */
	if (depth() > 0)
		next_seq++;
	if (++made_up > CONCEAL_MAX) {
		slots_clear();
		return;
	}
	concealed++;
	if (opus_decode(dec, NULL, 0, out, FRAME, 0) != FRAME)
		memset(out, 0, FRAME * 2);
}

/* ---- */

static void put16(unsigned char *p, uint16_t v) { p[0] = v >> 8; p[1] = v; }
static void put32(unsigned char *p, uint32_t v) { put16(p, v >> 16); put16(p + 2, v); }
static uint16_t get16(const unsigned char *p) { return p[0] << 8 | p[1]; }
static uint32_t get32(const unsigned char *p) { return (uint32_t)get16(p) << 16 | get16(p + 2); }

static void on_signal(int sig)
{
	(void)sig;
	quit = 1;
}

static int peak(const int16_t *b, int n, int old)
{
	for (; n--; b++)
		if (abs(*b) > old)
			old = abs(*b);
	return old;
}

int main(int argc, char **argv)
{
	int port = 7078, bitrate = 12000, complexity = 5, drop = 0, quiet = 0, opt, err, sock, n;
	int even = -1, mic_peak = 0, far_peak = 0, round_trip = -1, fill = 0, used = FRAME;
	double seconds = 0, start, shown, cpu_shown = 0, t;
	uint32_t peer_clock = 0, peer_seen = 0;
	int16_t mic[FRAME], far[FRAME];
	unsigned char packet[HEADER + PACKET_MAX];
	uint16_t seq = 0;
	struct sockaddr_in addr = { .sin_family = AF_INET };
	struct sigaction sa = { .sa_handler = on_signal };
	FILE *heard = NULL;
	OpusEncoder *enc;
	OpusDecoder *dec;

	while ((opt = getopt(argc, argv, "a:w:p:d:b:c:j:g:L:q")) != -1) {
		switch (opt) {
		case 'a':
			if (!strcmp(optarg, "alsa")) {
				audio = A_ALSA;
			} else if (!strcmp(optarg, "pulse")) {
				audio = A_PULSE;
			} else if (!strncmp(optarg, "file:", 5)) {
				audio = A_FILE;
				send_file = fopen(optarg + 5, "rb");
				if (!send_file)
					die(optarg + 5);
			} else if (!strcmp(optarg, "null")) {
				audio = A_NULL;
			} else {
				optind = argc;
			}
			break;
		case 'w':
			heard = fopen(optarg, "wb");
			if (!heard)
				die(optarg);
			break;
		case 'p': port = atoi(optarg); break;
		case 'd': seconds = atof(optarg); break;
		case 'b': bitrate = atoi(optarg); break;
		case 'c': complexity = atoi(optarg); break;
		case 'j': target = atoi(optarg); break;
		case 'g': even = !strcmp(optarg, "on"); break;
		case 'L': drop = atoi(optarg); break;
		case 'q': quiet = 1; break;
		default: optind = argc; break;
		}
	}
	if (optind != argc - 1 || inet_pton(AF_INET, argv[optind], &addr.sin_addr) != 1 ||
	    target < 1 || target > SLOTS / 4) {
		fprintf(stderr, "usage: %s [-a alsa|pulse|file:NAME|null] [-w NAME] [-p PORT] [-d SECONDS]\n"
			"       [-b BITRATE] [-c COMPLEXITY] [-j FRAMES] [-g on|off] [-L PERCENT] [-q] PEER_ADDRESS\n",
			argv[0]);
		return 1;
	}

	/* Connected: the kernel passes on packets from the peer only */
	sock = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (sock < 0)
		die("socket");
	{
		struct sockaddr_in any = { .sin_family = AF_INET, .sin_port = htons(port) };

		/* both ends on one machine (127.0.0.x): each on its own address */
		if ((ntohl(addr.sin_addr.s_addr) >> 24) == 127)
			any.sin_addr.s_addr = htonl(ntohl(addr.sin_addr.s_addr) == 0x7f000001 ?
						    0x7f000002 : 0x7f000001);
		if (bind(sock, (struct sockaddr *)&any, sizeof(any)))
			die("bind");
	}
	/*
	 * Few packets may wait for the network (the kernel takes its minimum, about 6 of them):
	 * with its default a Wi-Fi that stands still sends the voice of seconds ago first
	 */
	err = 1;
	setsockopt(sock, SOL_SOCKET, SO_SNDBUF, &err, sizeof(err));
	addr.sin_port = htons(port);
	if (connect(sock, (struct sockaddr *)&addr, sizeof(addr)))
		die("connect");

	enc = opus_encoder_create(RATE, 1, OPUS_APPLICATION_VOIP, &err);
	dec = opus_decoder_create(RATE, 1, &err);
	if (!enc || !dec) {
		fprintf(stderr, "Opus: error %d\n", err);
		return 1;
	}
	opus_encoder_ctl(enc, OPUS_SET_BITRATE, (int32_t)bitrate);
	opus_encoder_ctl(enc, OPUS_SET_COMPLEXITY, (int32_t)complexity);

	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);
	if (even < 0)
		even = audio == A_PULSE;
	audio_open();
	start = shown = now();

	while (!quit && (!seconds || now() - start < seconds)) {
		if (read_block(mic + fill)) {
			if (quit)
				break;
			fprintf(stderr, "no more sound from the microphone\n");
			break;
		}
		mic_peak = peak(mic + fill, BLOCK, mic_peak);
		fill += BLOCK;

		while ((n = recv(sock, packet, sizeof(packet), 0)) > 0 || (n < 0 && errno == ECONNREFUSED)) {
			if (n <= HEADER || packet[0] != 'P' || packet[1] != '1')
				continue;
			if (drop && rand() % 100 < drop)
				continue;
			received++;
			peer_clock = get32(packet + 4);
			peer_seen = now_ms();
			if (get32(packet + 8))
				round_trip = (int32_t)(peer_seen - get32(packet + 8));
			store(get16(packet + 2), packet + HEADER, n - HEADER);
		}

		/* playing first: it is the one that must not come late */
		if (used == FRAME) {
			next_frame(dec, far);
			far_peak = peak(far, FRAME, far_peak);
			if (heard)
				fwrite(far, 2, FRAME, heard);
			used = 0;
		}
		write_block(far + used);
		used += BLOCK;

		if (fill == FRAME) {
			if (even)
				even_level(mic);
			n = opus_encode(enc, mic, FRAME, packet + HEADER, PACKET_MAX);
			if (n > 0) {
				packet[0] = 'P';
				packet[1] = '1';
				put16(packet + 2, seq);
				put32(packet + 4, now_ms());
				/* the peer's clock now: its last value plus the time since */
				put32(packet + 8, peer_seen ? peer_clock + (now_ms() - peer_seen) : 0);
				/* no peer (yet): not an error */
				if (send(sock, packet, HEADER + n, 0) < 0) {
					if (errno == EAGAIN)
						unsent++;
					else if (errno != ECONNREFUSED)
						perror("send");
				}
			}
			seq++;
			fill = 0;
		}

		t = now();
		if (!quiet && t - shown >= 5) {
			char gain[32] = "";

			if (even)
				snprintf(gain, sizeof(gain), ", microphone x%.1f", mic_gain);
			fprintf(stderr, "%4.0f s: sent %u (%u dropped), received %u, lost %u, late %u, made up %u, skipped %u, "
				"waiting %d, round trip %d ms, dropouts %u, CPU %.0f%%, peaks: own %d, other %d%s",
				t - start, seq, unsent, received, lost, late, concealed, skipped, depth(),
				round_trip, xruns, 100 * (cpu() - cpu_shown) / (t - shown), mic_peak, far_peak, gain);
			if (restarts)
				fprintf(stderr, ", long gaps %u", restarts);
			fputc('\n', stderr);
			shown = t;
			cpu_shown = cpu();
			mic_peak = far_peak = 0;
		}
	}
	audio_close();
	if (heard)
		fclose(heard);
	fprintf(stderr, "end after %.0f s: sent %u (%u dropped), received %u, lost %u, late %u, made up %u, skipped %u, dropouts %u\n",
		now() - start, seq, unsent, received, lost, late, concealed, skipped, xruns);
	return 0;
}
