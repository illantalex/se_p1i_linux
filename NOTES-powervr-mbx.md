# The PowerVR MBX Lite graphics core of the P1i

Work of 2026-12-30 with kernel #271, all from user space through `/dev/mem`; there is no kernel driver yet. The 2D part
fills and copies correctly under Linux. The 3D part has not been tried.

## 1. The core

| What | Where |
|---|---|
| Registers | physical 0x30000000, 0x4000 bytes |
| 2D queue | +0xa00000, a write window of 64 KB |
| 3D input | +0x800000 (not tried) |
| Clock | 0x40004094: 1 on, 0 off. Off when Linux starts. Nothing may touch the core while it is off. |

- 0xF00 = 0x01020002: MBX Lite, with a memory unit (bit 1), **without the vertex processor** (bit 0). For 3D the CPU has to
  transform the vertices, and no microcode is involved.
- 0xF10 = 0x01010200: version 1.2.0.
- The interrupt line is not known yet; the tests poll.

| Register | |
|---|---|
| 0x080 | reset: 0x111 all parts, then 0 |
| 0x108 | configuration, 0 for 2D |
| 0x12C | status: bit 10 2D done, bits 16 to 23 words waiting in the 2D queue |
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
rectangle of 120 lines, the transfer took about 20 ms, and the rectangle was on the panel. By that one measurement a whole
screen would take about 50 ms, so the panel rather than the drawing limits animation.

## 6. The test program

`mbx2d/mbx2d.c`, started with `mbx2d/mbx2d.sh`, which unmounts the card, switches swap off and makes the root read-only first.
With `-DSIM` it runs on the PC against a simulated chip, with faults to try the checks. `screen` draws into the visible
framebuffer, the other modes only into the program's own memory. Do not run it when something else uses the core.

The results above come from the program before two changes made while it was added here: `screen` takes its reference picture
later, because the shell had redrawn in between, and the simulation moved to its own file. That version has only run on the PC.

## 7. Sources

- The way Symbian's own driver and 2D library use the registers; nothing of them is included here.
- <https://github.com/n72-linux/linux> (branch `n72`, `drivers/gpu/drm/mbx`) and <https://github.com/n72-linux/n72-gles>: a
  driver and OpenGL ES 1.1 for the MBX Lite of the iPod touch 2G. That core has the vertex processor.
- The kernel half of the Nokia N800/N810 driver (GPL, 2010), with register names, at Software Heritage: origin
  `https://gitorious.org/mbx-n8x0/mbx-n8x0-modules.git`.

Open: the interrupt line, a kernel driver, and 3D, whose input format without the vertex processor has to be learned first.
