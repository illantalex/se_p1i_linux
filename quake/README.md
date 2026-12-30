# Quake on the P1i

[TyrQuake](https://disenchant.net/tyrquake) with its OpenGL renderer on `../gles` (OpenGL ES 1.1 for the PowerVR MBX Lite),
built for the processor's floating point unit. It needs kernel #277 or later (`CONFIG_VFP`, `/dev/dri/renderD128`) and root.

    ./fetch.sh                  # TyrQuake's source, one fixed version, with tyrquake.patch
    docker run --rm -v "$(cd .. && pwd):/src" -w /src/quake -u "$(id -u):$(id -g)" -e HOME=/tmp p1i-build make
                                # build/quake.stripped, for the phone's Debian
    make host                   # for the PC: build/host/quake, software renderer or simulated core

On the PC there is no window; pictures go into files (`P1I_EGL_DUMP`, see `../gles/README.md`):

    P1I_HOST_MBX=1 P1I_EGL_WIDTH=240 P1I_EGL_HEIGHT=320 P1I_EGL_DUMP=/tmp/q P1I_EGL_DUMP_EVERY=10 \
        build/host/quake -basedir DIR -mem 24 -pcm none -noinput -noconinput +map e1m1

## On the phone

| File | Place |
|---|---|
| `build/quake.stripped` | `/usr/local/bin/quake` |
| `quake-p1i` | `/usr/local/bin/quake-p1i` |
| `config/*.cfg` | `/media/card/games/quake/id1/` |
| `pak0.pak` of the shareware episode or the full game (`pak1.pak`) | the same |

The game's data is not part of this repository. id Software's free shareware episode is `quake106.zip` (its licence is in there).

`quake-p1i` plays with the phone lying on its side, `quake-p1i standing` upright. It stops fbshell and p1ikbd while the game
runs.

| | lying (keypad on the right) | standing |
|---|---|---|
| forward, back | 6 (JK), 4 (DF) | 2 (TZ), 8 (VB) |
| turn left, right | 2 (TZ), 8 (VB) | 4 (DF), 6 (JK) |
| step left, right | 3 (UI), 9 (NM) | 1 (ER), 3 (UI) |
| look up, down | 1 (ER), 7 (XC) | 9 (NM), 7 (XC) |
| fire | camera key, tap on the screen, jog dial press | the same, 5 (GH) |
| jump | 5 (GH), space | space |
| look around | finger on the screen | the same |
| change weapon | jog dial | the same |
| menu | Back | the same |
| leave the game | power key | the same |

`quake-p1i` starts without sound. `QUAKE_PCM=default quake-p1i` switches it on, at the phone's volume and on its output, so set both
before; other ALSA names, such as `btheadphones`, are not tried yet. It plays at 11025 Hz, the rate of nearly all of the game's sounds.

Quake keeps its settings and saved games in `~/.tyrquake/id1/`.

The first demo runs at 17.8 frames/s (`+timedemo demo1`, lying, without sound); the processor is the limit, not the graphics core.

## What is the P1i's own

- `compat/GL/gl.h`, `src/gl_compat.c`: desktop OpenGL calls on OpenGL ES. Text and status bar are collected and drawn together.
- `src/warp_p1i.c`: the waves of water and lava, calculated by the processor (TyrQuake draws and copies them, which would mean
  two scenes per frame here).
- `src/vid_p1i.c`, `in_p1i.c`, `snd_alsa.c`: display, keys and touchscreen, sound.
- `tyrquake.patch`: two faults of TyrQuake itself (a write behind an array when sky is drawn, a crash with `-nosound`).

GPL-2.0-or-later, like Quake.
