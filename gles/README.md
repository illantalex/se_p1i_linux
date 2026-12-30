# p1i-gles

OpenGL ES 1.1 (common profile, float and fixed) and EGL 1.4 for the PowerVR MBX Lite graphics core of the Sony Ericsson P1i
(PNX4008) under Linux. Made from [n72-gles](https://github.com/n72-linux/n72-gles), the library for the iPod touch 2G.

It needs the kernel driver `pnx4008_mbx` (kernel #276 or later, `/dev/dri/renderD128`); see `../NOTES-powervr-mbx.md`.

## Build

    make                                    # ARM: build/libp1igles.so.1, .a, demos and tests in build/bin
    make host                               # PC: software renderer, or the simulated core with P1I_HOST_MBX=1
    make test                               # PC: unit tests and picture comparison
    make install DESTDIR=... PREFIX=...     # libEGL.so.1 and libGLESv1_CM.so.1 are links to the one library

With kernel #277 or later, `OPT="-O2 -mfloat-abi=softfp -mfpu=vfp"` uses the floating point unit where there is floating point.
For a library that fits Debian on the phone, build in the image `p1i-build` (same glibc).

## What is different from the iPod's

- **No vertex processor.** Corners are transformed, lit and clipped by the processor, in integers (`src/gl_tnl.c`), which is
  faster here than floating point, even with the processor's VFP. Fog, specular and point lights, a user clip plane, lines and
  points take the slower path in floating point.
- The core does the perspective, for textures and colours.
- **There is no depth buffer in memory**; the core keeps the depth while it draws a scene. When a program reads pixels in the
  middle of a frame, the library draws the frame's beginning once more with what follows, if it began with a clear of colour
  and depth. Otherwise the depth is lost there.
- Triangles that share an edge go to the core as strips, which saves most of the words.
- A texture that is changed while a frame uses it gets new memory; nothing waits.

## Windows

`eglCreateWindowSurface` takes a `struct p1i_native_window` (`include/p1iegl.h`) with a width and height, or zeros for the whole
display. A window that is wider than 240 is drawn lying, which costs nothing. The library copies each finished frame to the
framebuffer. Nobody arbitrates the display: stop what else draws there.

| Variable | |
|---|---|
| `P1I_GLES_ROTATE=1` or `3` | whole-display windows are 320 x 240, turned one way or the other |
| `P1I_GLES_TNL=0` | transform in floating point only (to compare) |

## Not there

- Stencil, multisampling.
- `glColorMask` for single colours: this core writes all or none. Red, green and blue off together works.
- The slope factor of `glPolygonOffset` is only a small step in its direction.
- Textures up to 1024 x 1024 (tried up to 256 x 256); targets up to 512 x 256 or 480 x 256.
- Two passes over the same triangles match in depth only if both take the same path (integer or floating point).

## Tests

`tests/unit.c`: the API. `tests/scenes.c`: 43 pictures, compared by `tests/compare.py` between the float path, the integer path,
the simulated core (`host/p1imem_host.c`, which draws from the words alone and stops at any word it does not know) and the
phone. `tests/speed.c`: times.
