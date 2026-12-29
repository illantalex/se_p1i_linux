// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * miccap: raw capture from the P1i's audio DSP, for working out the microphone path. Once
 * the DSP captures into the shared buffer (message 83: area, format; FEV source line in),
 * it raises its semaphore 6 for every half it has filled. This waits for it, acknowledges
 * it, copies the half and writes the samples (16-bit, as the DSP leaves them) to stdout;
 * the level of each second goes to stderr.
 *
 *   miccap SECONDS [AREA [BYTES [PSEM [ALL [SEM]]]]] > mic.raw
 *
 * Defaults: area 0x2e00, 0xa0 bytes = two halves of 40 samples (5 ms at 8 kHz), as Symbian's
 * capture runs. PSEM 1 also sets PSEM bit 6 after each half (the playback stream's "half
 * free" signal, in case capture wants it too). ALL 1 writes the whole area at every signal
 * instead of the half the DSP has just filled (for working out which one that is). SEM: the
 * semaphore, 6; 7 with area 0x3c40 and 0x780 bytes is the processed music (message 117).
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define APBP_PHYS	0x400c0000
#define SHARED_PHYS	0x08000000
#define SHARED_SIZE	0x6000
#define APBP_PSEM	0x10
#define APBP_PCLEAR	0x18
#define APBP_SEM	0x1c

/* The level's square root without libm (the multi-call binary does not link it) */
static double root(double x)
{
	double r = x > 1 ? x / 2 : 1;
	int i;

	for (i = 0; i < 40 && x > 0; i++)
		r = (r + x / r) / 2;
	return x > 0 ? r : 0;
}

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
	unsigned int area = 0x2e00, bytes = 0xa0, half, which = 0, n = 0, timeouts = 0;
	int psem = 0, all = 0, sem = 1 << 6, fd;
	double end, wait_until, sum = 0, second;
	volatile uint16_t *apbp, *shared;
	int16_t buf[2048];
	int peak = 0;
	long count = 0;

	if (argc < 2) {
		fprintf(stderr, "usage: miccap SECONDS [AREA [BYTES [PSEM [ALL [SEM]]]]] > mic.raw\n");
		return 1;
	}
	if (argc > 2)
		area = strtoul(argv[2], NULL, 0);
	if (argc > 3)
		bytes = strtoul(argv[3], NULL, 0);
	if (argc > 4)
		psem = atoi(argv[4]);
	if (argc > 5)
		all = atoi(argv[5]);
	if (argc > 6)
		sem = 1 << atoi(argv[6]);
	half = bytes / 2;
	if (area + bytes > SHARED_SIZE || half > sizeof(buf) || half & 1) {
		fprintf(stderr, "miccap: bad area\n");
		return 1;
	}
	fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) {
		perror("/dev/mem");
		return 1;
	}
	apbp = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, APBP_PHYS);
	shared = mmap(NULL, SHARED_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, SHARED_PHYS);
	if (apbp == MAP_FAILED || shared == MAP_FAILED) {
		perror("mmap");
		return 1;
	}

	end = now() + atof(argv[1]);
	second = now() + 1;
	apbp[APBP_PCLEAR / 2] = sem;
	while (now() < end) {
		unsigned int i;

		for (wait_until = now() + 0.1; !(apbp[APBP_SEM / 2] & sem); ) {
			if (now() > wait_until)
				break;
			usleep(300);
		}
		if (!(apbp[APBP_SEM / 2] & sem)) {
			timeouts++;
			continue;
		}
		apbp[APBP_PCLEAR / 2] = sem;
		for (i = 0; i < half / 2; i++) {
			buf[i] = shared[(area + which * half) / 2 + i];
			sum += (double)buf[i] * buf[i];
			if (abs(buf[i]) > peak)
				peak = abs(buf[i]);
			count++;
		}
		if (psem)
			apbp[APBP_PSEM / 2] |= sem;
		if (all) {
			int16_t whole[2048];

			for (i = 0; i < bytes / 2 && i < 2048; i++)
				whole[i] = shared[area / 2 + i];
			fwrite(whole, 1, bytes, stdout);
		} else {
			fwrite(buf, 1, half, stdout);
		}
		which ^= 1;
		n++;
		if (now() >= second) {
			fprintf(stderr, "%u halves, rms %.0f, peak %d, %u timeouts\n", n,
				count ? root(sum / count) : 0, peak, timeouts);
			sum = 0;
			count = 0;
			peak = 0;
			n = 0;
			timeouts = 0;
			second += 1;
		}
	}
	return 0;
}
