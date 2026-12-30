# The PowerVR MBX Lite graphics core of the P1i

Work of 2026-12-30. With kernel #271, from user space through `/dev/mem`, the 2D part fills and copies correctly under
Linux, and the 3D part shows a turning cube with textures on the display at 59 frames/s. The same works
through a kernel driver (section 8), tested with kernel #276.

## 1. The core

| What | Where |
|---|---|
| Registers | physical 0x30000000, 0x4000 bytes |
| 2D queue | +0xa00000, a write window of 64 KB |
| 3D input | +0x800000, every word to this one address |
| End of a strip or list | +0xc00000: write 1 |
| Clock | 0x40004094: 1 on, 0 off. Off when Linux starts. Nothing may touch the core while it is off. |

- 0xF00 = 0x01020002: MBX Lite, with a memory unit (bit 1), **without the vertex processor** (bit 0). For 3D the CPU has to
  transform the vertices, and no microcode is involved.
- 0xF10 = 0x01010200: version 1.2.0.
- Interrupt: line 14 of the main interrupt controller, **active low** (an old PNX4008 header says high). Measured: the input
  goes to 0 when a render ends with 0x130 = 0x867C, and back to 1 when the events are cleared.

| Register | |
|---|---|
| 0x080 | reset: 0x111 all parts, then 0 |
| 0x108 | configuration, 0 for 2D |
| 0x12C | status: bit 10 2D done, bits 16 to 23 words waiting in the queue; for 3D see section 7 |
| 0x130, 0x134 | interrupt enable, clear |
| 0x1000 + 4 i | page directory, 8 entries of 4 MB |
| 0x1020 | memory unit: bit 0 on, bit 8 load a page; reads bit 16 is on, bit 24 busy |
| 0x1024, 0x1028 | page to load: number for the chip, physical number |

## 2. Memory unit

A directory entry is the physical address of a page table, a page table holds 1024 physical page addresses, no flag bits.
That gives the chip 32 MB of its own addresses, and pages may lie anywhere in memory.

- After the first clock-on the memory unit was still **on, from Symbian** (0x1020 = 0x10001), and the core's reset does not
  switch it off. Load an own directory before any command.
- After a change each page is loaded once: number to 0x1024, physical number to 0x1028, bit 8 of 0x1020, wait until bit 24
  is clear.
- The tests lead every address outside of their buffers to a guard page and check that too. It was never touched.

## 3. 2D commands

32-bit words, written to rising offsets of the window, then 0xf0000000 to its offset 0. The queue holds 123 words. The top
four bits say what a word is:

| Words | |
|---|---|
| 0xa0060000 + bytes per line, address | target, 32 bits per pixel (8888) |
| 0x94060000 + bytes per line, address | source |
| 0x30000000 + (x << 14) + y | first pixel in the source |
| 0x60800200 | scale 1:1 |
| 0x20000001, 0, 0 | colour key that always passes, for overlapping copies |
| 0x8000f0f0, colour | fill |
| 0x8000cccc, 0xffffffff | copy |
| (x << 16) + y, twice | target rectangle, the second corner exclusive |
| 0x70000000, six times | padding |

- Order as in the table; a fill has no source words.
- Overlapping copies, as Symbian does them: in the copy word bit 23 goes from right to left, bit 24 from bottom to top. Then
  the colour key block is sent and bit 19 is set. The corners stay the same.
- The `PSB_2D_*` names in the kernel's `drivers/gpu/drm/gma500/psb_reg.h` fit most fields; the coordinates there are packed
  differently.
- Other pixel formats have not been tried.

## 4. Speed

Whole screen, 240 x 320 at 32 bits, every pixel checked afterwards:

| | Chip | CPU |
|---|---|---|
| Fill | 1.2 ms | 1.5 ms (memset, cached) |
| Copy | 2.0 ms | 4.1 ms (memcpy, cached), 4.9 ms (to uncached memory, as the framebuffer is) |

Scrolling 310 lines up 1.9 ms, down 2.9 ms; 233 columns to the right 2.7 ms. Small jobs take about 0.3 ms.

## 5. The display

The chip can draw straight into the framebuffer at 0x81000000. But the display controller, which sends lines to the panel by
itself when the CPU writes them, **does not notice the chip's writes**: its dirty bits (0x400BC020, one per 10 lines) stayed 0,
while a write by the CPU set its bit within 0.1 ms.

So the lines have to be marked by hand: 1 to 0x400B8010 + 0x100 for each 10 lines. That set exactly the 12 bits of a
rectangle of 120 lines, and the rectangle was on the panel. In the 3D test 220 lines took 12.5 to 13 ms from the marks until
0x400BC020 was 0 and bit 30 of 0x400BC008 clear, so a whole screen takes a little under 20 ms. That, and not the drawing,
limits animation.

## 6. The test program

`mbx2d/mbx2d.c`, started with `mbx2d/mbx2d.sh`, which unmounts the card, switches swap off and makes the root read-only first.
With `-DSIM` it runs on the PC against a simulated chip, with faults to try the checks. `screen` draws into the visible
framebuffer, the other modes only into the program's own memory. Do not run it when something else uses the core.

The results above come from the program before two changes made while it was added here: `screen` takes its reference picture
later, because the shell had redrawn in between, and the simulation moved to its own file. That version has only run on the PC.

## 7. 3D

The core works in two steps. It first sorts the triangles of a frame into tiles of 8 x 16 pixels, in memory of its own (the
"scene memory"), and then draws tile by tile. Because there is no vertex processor, the corners go in as finished screen
coordinates.

Status bits (0x12C, cleared through 0x134): 2, 3 and 6 rendered; 4 sorted into tiles; 5 scene memory full; 6 scene memory
ready; 8 context step done; 9 error in the words.

### Memory

| Area | Size in the test | |
|---|---|---|
| Scene memory | 1 MB | the first page holds the background object, the rest belongs to the core |
| Control | 16 KB | the core's list of scene memory pages, it fills this itself |
| Tile table | 8 bytes per tile, 600 tiles | 0x22000000, 0 for an empty tile |
| Tail | 16 KB | zeros |
| Two context areas | 0x208 bytes, aligned to 16 KB | zeros |

The background object is what the core draws where nothing covers a pixel: 0xe0000000, 0xa8818000, 0x0e000000 + (pixels per
line / 16 << 18) + (picture address >> 7), 0xd6887610, 0x22220e80; floats 2 x width in word 7 and 2 x height in word 10, 1.0
in words 11 to 16, and words 7 and 10 divided by 2048 in words 0x15 and 0x19.

### Steps of a frame

1. Once: 0x824 control area, 0x828 first and 0x82C last page number, 0x838 = 1, 0x83C scene memory, 0x6D8 = 0x09000000, wait
   for bit 6.
2. 0x840 tail, 0x844 tile table, 0x84C width << 16, 0x850 height << 16, 0x854 and 0x858 0.00001 as float, 0x85C the number
   of tiles, 0x864 and 0x820 the context areas, 0x810 = 1, 0x81C = 1, wait for bit 8. Then 0x800 = 1.
3. The words of the triangles, then 0xf0000000, wait for bit 4.
4. 0x818 = 1, wait for bit 8; 0x814 = 1, wait for bit 8.
5. The render registers (`frame()` in the test program has the list), 0x680 = 1, wait for bits 2, 3 and 6.

### The words of a triangle

| Word | |
|---|---|
| 0x10000043 | state follows; 0x10000053 with a region clip word more |
| 0x22200e80 | one colour, no depth; + 0x400000 blends the colours of the corners |
| 0xe0000000 | no texture |
| 0 | region clip, only after 0x10000053 |
| 0 | |
| 0x70000000 | separate triangles |
| x, y, z, 1/w, colour | per corner, four floats and ARGB |

After the last corner comes a 1 to +0xc00000. The background is a triangle larger than the screen, (0, 0), (2 width, 0),
(0, 2 height), as the first object.

### Results on the phone

240 x 320 at 32 bits, every pixel compared, except those within one pixel of an edge:

| Frame | Pixels right | Render |
|---|---|---|
| Background only | 76800 of 76800 | 2.7 ms |
| Triangle of one colour | 57225 of 57225 background, 17839 of 17839 triangle | 2.8 ms |
| Red, green and blue corner | the same, colours within 1 of 255 | 4.2 ms |

Before the render each frame took about 0.6 ms: 42 words in 0.5 ms (the test asks for the queue's level before every word) and
0.06 ms until the tiles were sorted. The guard page was untouched.

Many frames in a row (`turn`, 300 frames in the program's own memory, every 30th picture checked, all right): 4.0 ms per frame,
2.8 ms of it the render. The core gives the scene memory back by itself after each render; it went through all 256 pages and
used them again. Only the tile table, the tail and the context areas are set back for each frame.

On the display (`screen`, straight into the framebuffer, each frame started when the transfer of the one before had ended): 2270
frames in 40 s, 57 frames/s. The last picture was right except for 8 x 8 pixels in the bottom left corner: the cursor of the
kernel's text console, which blinks under the shell. `mbx3d.sh` now stops the cursor during a run; after that all pixels were
right.

### Textures and depth

A textured triangle has the state word 0x10000047 and one pass more in the second word (+ 0x20000). Three texture words follow
0xe0000000:

| Word | for 128 x 128 ARGB, clamped |
|---|---|
| 0xa0000000 + (log2 width - 3 << 24) + (log2 height - 3 << 20) + 0x18000 | size, format; 2 in the top two pairs of bits clamps |
| 0x12000000 + (address >> 7) | + 0x80000000 smooths between texels |
| 0x86086610 | texel times colour of the corner |

- Per corner: x, y, z, 1/w, colour, u, v, with u and v from 0 to 1. **The core does the perspective by itself** from 1/w; u and v
  must not be multiplied by it.
- Order of the texels in memory: the bits of y and x in turns, the lowest bit of y first.
- Depth: 0x600 in the second word draws what is nearer or equal, and the depth is written unless bit 7 is set. The background
  must write 1.0 (0x22200e00). **No depth buffer in memory is needed**, the core keeps the depth while it draws a tile.

On the phone, with the corners worked out again on the PC (`check3d.py`), pixels at edges not judged:

| Picture | Right |
|---|---|
| Square with a texture | all |
| Side of a cube, tilted | background all; texel exact 99.86 %, otherwise the one beside it |
| Two triangles through each other | all |
| Turning cube, 4 of 300 frames | background all; texel exact 99.74 to 100 %, otherwise the one beside it |

A cube frame takes 4.3 ms, 3.2 ms of it the render. The 282 words go in 0.35 ms, because the test now asks for the queue's level
only once for about 100 words. On the display, with smoothed textures (not checked pixel by pixel): 59 frames/s.

### The test program

`mbx3d/mbx3d.c`, started with `mbx3d/mbx3d.sh start|clear|flat|tri|turn|screen|tex|persp|cross|cube|spin`, with the same
protection as the 2D test. Only `screen` and `spin` draw into the visible framebuffer, for 40 s or until the display goes off,
and put the old picture back. `sim3d.h`
is the simulated chip for the PC.

Not tried: blending, other texture formats, mipmaps, large scenes.

## 8. The kernel driver

`drivers/gpu/drm/pnx4008/pnx4008_mbx.c`, a DRM driver with a render node (`/dev/dri/renderD128`, name `pnx4008-mbx`), after the
one of n72-linux. Programs create buffers, send 2D words or whole 3D scenes and wait for them; the calls are described in
`include/uapi/drm/pnx4008_mbx_drm.h`. The display stays with the simple framebuffer.

- The words of a scene come in packets, because every list has to be ended at the second port.
- The clock runs only while there is work and half a second after it; meanwhile the bus is kept at full speed. After switching
  it on, the driver sets everything up again.
- Scene memory (1 MB) exists only while a program has the device open. A scene that does not fit is started again with 2 MB,
  after that the program gets an error.
- Addresses that are not mapped lead to a guard page.
- If an interrupt does not come, the driver looks at the status by itself every 20 ms and says so in the log.
- One call marks lines for the display and waits for the transfer; with the display off it returns an error.
- `/sys/kernel/debug/pnx4008-mbx/stats` counts interrupts, frames, errors and the time for a start.
- DRM and the driver make the image 112 KB larger (255 KB more code in memory, 15 KB of it the driver).

`mbx3d.c` compiled with `-DDRM` draws the same pictures through the driver and has further tests: `info`, `fill`, `mix`, `big`,
`toobig`, `errors`.

### After a failure

**The core's reset does not empty the queue.** When the scene memory is full, up to 100 words are left there. After a reset a
part of them drains into the core, which takes them for garbage (status bit 9), and it then accepts the following scenes and
reports them as rendered without drawing anything. So after every failure the driver resets until the queue stays empty and no
error comes, four times in a row; that took 7 resets on the phone. It also looks at the error bits before it believes "done".

### Results on the phone (2026-12-30)

- Every job ended with its interrupt, none by the driver looking for itself. The triangle is byte for byte the picture of the
  program without the driver; the cube and the tilted square pass `check3d.py`.
- Triangle frame 3.5 ms (300 in a row), cube 4.2 to 4.3 ms, turning cube on the display 58 frames/s. Starting the core takes 7 ms.
- 200 rounds of 2D and 3D in turns with buffers that come and go: no wrong pixel among those looked at.
- 1 MB of scene memory holds about 390 triangles that cover the whole picture. 400 of them made the driver take 2 MB, 800 gave
  the program an error, and the pictures after that were right.

Before that the driver ran in an ARM926 kernel under QEMU with the kernel's lock and memory checks on, against a simulated chip,
with a missing or stuck interrupt, a render that never ends, two programs at once and a killed one. Those faults have not been
provoked on the phone.

## 9. The OpenGL ES library

`gles/` is OpenGL ES 1.1 and EGL for this driver, made from n72-gles; what is different is in `gles/README.md`. What the core
showed while it was tried (2026-12-30, kernel #276, 43 pictures compared with the PC's):

- **Right on the core**: strips, fans, all blending factors, alpha test, all depth functions, ARGB 8888/4444/1555, RGB 565, L 8,
  A 8, LA 88, two textures at once, mipmaps (nearest, linear and between two levels), depth offset. PVRTC, dual-texture DOT3 and
  logic operations are written but were not tried on it.
- **Colours are in perspective** too, like textures.
- A depth offset of 1 is about 2^-17 of the depth range.
- Combine operation 3 is not a subtraction but 1 - (x + y).
- A blend of source ZERO, destination ONE must still be marked as translucent (0x2000), or the core draws the colour.
- Bits 5 to 8 of the first texture word, the colour mask of n72-gles, change nothing on this core.

| 240 x 320, into memory | a second |
|---|---|
| 2048 triangles, textured | 75 to 77 |
| 2048 triangles, one light | 71 to 76 |
| 500 triangles, textured | 190 to 205 |
| 200 draws of 10 textured triangles | 42 to 43 |
| 10 times the whole picture, textured, opaque | 143 to 146 |
| 10 times the whole picture opaque and 10 times blended | 19 |
| a new 256 x 224 texture and the whole picture | 95 to 98 |

So opaque layers are almost free, because only the front one is drawn, and a blended one over the whole picture takes 4.6 ms.
Before triangles went as strips, half of the time was their words' way into the core. The gears demo (2400 corners, lit) makes
39 frames/s on the display, standing or lying; the picture is right.

### The floating point unit

The ARM926 has a VFP9-S. Old kernels' PNX4008 clock code has a clock `vfp9_ck` for it (0x40040000 bit 4), which is on when Linux
starts. With CONFIG_VFP=y (kernel #277): `VFP support v0.3: implementor 41 architecture 1 part 10 variant 9 rev 1`.

540000 calculations with any bit patterns gave the same bits as in software, and eight programs at once did not disturb each
other. Not tried: whether the registers outlast sleep.

| | software | VFP | |
|---|---|---|---|
| float multiply and add | 519 ns | 73 ns | 7 x |
| double multiply and add | 1094 ns | 79 ns | 14 x |
| float division and add | 355 ns | 101 ns | 3.5 x |
| float square root and add | 1914 ns | 103 ns | 19 x |
| a corner by a matrix, with 1/w | 6982 ns | 717 ns | 10 x |

Debian armel does not use it by itself. Programs built with `-mfloat-abi=softfp -mfpu=vfp` do, and work with Debian's
libraries. The library here gains only 0 to 8 % (`make OPT="-O2 -mfloat-abi=softfp -mfpu=vfp"`), because its usual way is in
integers; that is still about twice as fast as its floating point way with the VFP, which fog, point lights and shine take.

### Quake

`quake/` is TyrQuake on this library, built for the floating point unit. The first demo runs at 17.8 frames/s at 320x240
(`timedemo demo1`, 969 frames, without sound). The processor is busy about 90 % of the time, so the core is not the limit:

| Work | Share of the processor time |
|---|---|
| moving and clipping corners in the library | 32 % |
| calls to the kernel driver | 13 % |
| copying and clearing memory | 10 % |
| storing changed textures (light, water) | 5 % |
| the rest, mostly the game | 40 % |

## 10. Sources

- The way Symbian's own driver, 2D and OpenGL ES libraries use the registers; nothing of them is included here.
- <https://github.com/n72-linux/linux> (branch `n72`, `drivers/gpu/drm/mbx`) and <https://github.com/n72-linux/n72-gles>: a
  driver and OpenGL ES 1.1 for the MBX Lite of the iPod touch 2G. That core has the vertex processor.
- The kernel half of the Nokia N800/N810 driver (GPL, 2010), with register names, at Software Heritage: origin
  `https://gitorious.org/mbx-n8x0/mbx-n8x0-modules.git`.

Open: PVRTC and logic operations on the core; faster corners in the library; Quake's sound.
