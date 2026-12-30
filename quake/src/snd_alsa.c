/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * TyrQuake's sound on the P1i: ALSA, from a thread of its own.
 *
 * libasound is opened at run time, so neither its headers are needed to build nor the library to play
 * without sound. -pcm NAME or $QUAKE_PCM takes another device than "default" (btheadphones, plughw:0,0),
 * "none" plays without sound (TyrQuake's own -nosound crashes in S_ClearOverflow() when a level starts).
 */
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "console.h"
#include "quakedef.h"
#include "sound.h"
#include "sys.h"

typedef struct snd_pcm snd_pcm_t;
enum { PCM_PLAYBACK = 0, PCM_S16_LE = 2, PCM_RW_INTERLEAVED = 3 };

static int (*pcm_open)(snd_pcm_t **pcm, const char *name, int stream, int mode);
static int (*pcm_set_params)(snd_pcm_t *pcm, int format, int access, unsigned channels, unsigned rate, int resample,
			     unsigned latency_us);
static long (*pcm_writei)(snd_pcm_t *pcm, const void *buffer, unsigned long frames);
static int (*pcm_recover)(snd_pcm_t *pcm, int err, int silent);
static int (*pcm_drop)(snd_pcm_t *pcm);
static int (*pcm_close)(snd_pcm_t *pcm);
static const char *(*pcm_strerror)(int err);

#define FRAMES 512		/* in one write: 23 ms at 22050 Hz */

static dma_t the_shm;
static snd_pcm_t *pcm;
static pthread_t thread;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static volatile int running;
static int read_index;		/* samples */

static void *
SND_Thread(void *unused)
{
    int16_t out[FRAMES * 2];
    const int count = FRAMES * the_shm.channels;
    int i, errors = 0;
    long n;

    while (running) {
	pthread_mutex_lock(&lock);
	if (snd_blocked) {
	    memset(out, 0, sizeof(out));
	} else {
	    const int16_t *in = (const int16_t *)the_shm.buffer;

	    for (i = 0; i < count; i++)
		out[i] = in[(read_index + i) & (the_shm.samples - 1)];
	    read_index = (read_index + count) & (the_shm.samples - 1);
	}
	pthread_mutex_unlock(&lock);
	n = pcm_writei(pcm, out, FRAMES);
	if (n >= 0) {
	    errors = 0;
	} else if (pcm_recover(pcm, (int)n, 1) < 0 || ++errors > 20) {
	    break;		/* the device is gone: the game goes on without sound */
	}
    }
    running = 0;
    return NULL;
}

static qboolean
SND_Load(void)
{
    static const struct { void *fn; const char *name; } syms[] = {
	{ &pcm_open, "snd_pcm_open" }, { &pcm_set_params, "snd_pcm_set_params" }, { &pcm_writei, "snd_pcm_writei" },
	{ &pcm_recover, "snd_pcm_recover" }, { &pcm_drop, "snd_pcm_drop" }, { &pcm_close, "snd_pcm_close" },
	{ &pcm_strerror, "snd_strerror" },
    };
    void *lib = dlopen("libasound.so.2", RTLD_NOW);
    unsigned i;

    if (!lib) {
	Con_Printf("No sound: %s\n", dlerror());
	return false;
    }
    for (i = 0; i < sizeof(syms) / sizeof(syms[0]); i++) {
	void *p = dlsym(lib, syms[i].name);

	if (!p) {
	    Con_Printf("No sound: %s is missing\n", syms[i].name);
	    return false;
	}
	memcpy(syms[i].fn, &p, sizeof(p));
    }
    return true;
}

qboolean
SNDDMA_Init(void)
{
    const char *name = getenv("QUAKE_PCM");
    int i, err;

    /* also without sound: S_InitRamp() reads the rate */
    shm = &the_shm;
    memset(shm, 0, sizeof(*shm));
    shm->speed = 22050;
    i = COM_CheckParm("-sndspeed");
    if (i && i < com_argc - 1)
	shm->speed = atoi(com_argv[i + 1]);
    shm->channels = COM_CheckParm("-sndmono") ? 1 : 2;
    shm->samplebits = 16;
    shm->submission_chunk = 1;
    shm->samples = 1 << Q_log2(shm->speed * shm->channels / 2);

    i = COM_CheckParm("-pcm");
    if (i && i < com_argc - 1)
	name = com_argv[i + 1];
    if (!name || !*name)
	name = "default";
    if (!strcmp(name, "none") || !SND_Load())
	return false;

    err = pcm_open(&pcm, name, PCM_PLAYBACK, 0);
    if (err < 0) {
	Con_Printf("No sound: %s: %s\n", name, pcm_strerror(err));
	return false;
    }
    err = pcm_set_params(pcm, PCM_S16_LE, PCM_RW_INTERLEAVED, shm->channels, shm->speed, 1, 100000);
    if (err < 0) {
	Con_Printf("No sound: %s: %s\n", name, pcm_strerror(err));
	pcm_close(pcm);
	return false;
    }
    shm->buffer = Hunk_AllocName(shm->samples * 2, "shm->buffer");
    memset(shm->buffer, 0, shm->samples * 2);
    read_index = 0;
    snd_blocked = 0;
    running = 1;
    if (pthread_create(&thread, NULL, SND_Thread, NULL)) {
	running = 0;
	pcm_close(pcm);
	return false;
    }
    Con_Printf("Sound: %s, %d Hz\n", name, shm->speed);
    return true;
}

int
SNDDMA_GetDMAPos(void)
{
    pthread_mutex_lock(&lock);
    shm->samplepos = read_index;
    pthread_mutex_unlock(&lock);
    return shm->samplepos;
}

void
SNDDMA_Shutdown(void)
{
    if (!pcm)
	return;
    running = 0;
    pthread_join(thread, NULL);
    pcm_drop(pcm);
    pcm_close(pcm);
    pcm = NULL;
}

void SNDDMA_Submit(void) {}

int
SNDDMA_LockBuffer(void)
{
    pthread_mutex_lock(&lock);
    return 0;
}

void SNDDMA_UnlockBuffer(void) { pthread_mutex_unlock(&lock); }
void S_BlockSound(void) { snd_blocked++; }
void S_UnblockSound(void) { snd_blocked--; }
