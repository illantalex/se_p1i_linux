#!/usr/bin/env python3
"""Make the settings file for the P1i's video-call camera out of a copy of the phone's own ROM.

  p1i-camera-settings.py ROM.bin ov6680.bin

ROM.bin is the ROM image as it lies in memory from 0xf8000000 on. The register values for the
OmniVision OV6680 are in Symbian's camera driver (DCam1.pdd) and belong to Sony Ericsson, so they are
not in this repository, and the result must not be published. On the phone the file goes to
/lib/firmware/p1i-camera/ov6680.bin; init copies it there from the card's other/firmware/p1i-camera/.

Format: "P1iCAM1\\0", then sections: type (0 basic, 1 picture size, 2 frame rate), number of
pairs, width and height (16 bits, little endian), pairs of register and value.
"""
import re
import struct
import sys

# In the driver the tables follow each other, 20 bytes an entry: the chip's address 0xc0, register,
# value, 17 zeros. After them comes the list of the picture sizes.
TABLES = ((0, 145, 0, 0), (1, 14, 128, 96), (1, 15, 176, 144), (None, 17, 0, 0), (2, 17, 0, 0))
STRIDE = 20
SIZES = struct.pack('<8I', 0x8000, 176, 144, 0, 0x8000, 128, 96, 1)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    rom = open(sys.argv[1], 'rb').read()
    count = sum(t[1] for t in TABLES)
    found = [m.start() for m in re.finditer(re.escape(SIZES), rom)]
    found = [f - count * STRIDE for f in found if f >= count * STRIDE]
    found = [f for f in found if all(rom[f + i * STRIDE] == 0xc0 and
                                     not any(rom[f + i * STRIDE + 3:f + (i + 1) * STRIDE])
                                     for i in range(count))]
    if len(found) != 1:
        sys.exit('camera tables found %d times instead of once: another firmware version, or not '
                 'a ROM image' % len(found))
    pos = found[0]
    out = b'P1iCAM1\0'
    for kind, n, width, height in TABLES:
        if kind is not None:
            out += struct.pack('<BBHH', kind, n, width, height)
            for i in range(n):
                out += rom[pos + i * STRIDE + 1:pos + i * STRIDE + 3]
        pos += n * STRIDE
    with open(sys.argv[2], 'wb') as f:
        f.write(out)
    print('%s: %d bytes, tables found at ROM offset 0x%x' % (sys.argv[2], len(out), found[0]))


if __name__ == '__main__':
    main()
