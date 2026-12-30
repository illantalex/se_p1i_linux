# Memory Stick speed and USB stalls on the P1i

Work of 2026-12-30, kernels #261 to #271, patches 0131 to 0134.

## 1. The card controller

Sony's Memory Stick host core at 0x20080000 (registers in `pnx4008_ms.c`), interrupt MIC 12, level, active low.

- Data come in pieces of 512 bytes, one command (TPC) each. On the wire a piece takes about 26 us at 34.7 MHz and 4 bits.
- SYSTEM bit 13 (0x2000) enables the controller's interrupt. Without it the line never moves, which first looked like
  wrong polarity. SYSTEM bit 11 clears it. There is one interrupt per piece.
- STATUS.RDY can still be the previous command's right after a new one is written.
- MSINT (the card's INT) shows up in 4-bit mode, but the card itself sometimes pauses for 1 to 2 s, and then it may not
  come. So: wait 5 ms, then ask with GET_INT.

## 2. The DMA controller

An ARM PL080 at 0x31000000, clock enable 0x400040e8 bit 0. For the card, as Symbian uses it: channel 6, request line 4, 32-bit,
burst 1 at the card and 64 at memory, the DMA controller controls the flow, DATA at 0x20080004, started before COMMAND is
written. The driver programs the channel itself: with 512 bytes per transfer dmaengine would cost about what DMA saves.
The device tree's bus needs 0x31000000 in its `ranges`.

## 3. What reading costs

| Way | 512 bytes | Speed (raw, 8 to 24 MB) | CPU |
|---|---|---|---|
| before (#259) | 153 us | 2.6 to 3.4 MB/s | 100 % |
| tight status reads first | about 107 us | 3.4 to 4.5 MB/s | 100 % |
| DMA, sleeping until the interrupt | | 4.4 to 4.9 MB/s | about 70 % |
| **DMA, tight status reads (#271)** | | **7.0 to 7.8 MB/s** | 100 % |

- The kernel's poll helpers read the 32 kHz timer for their timeout, a slow register, at each of the 64 FIFO fills of a piece.
  That was the largest part of the 153 us.
- Per MB the last way needs about 60 % less CPU time than before. Sleeping does not pay, the card is almost always ready at once.
- Data checked: a whole 2 GB card, in 53 parts, equal with and without DMA.
- `pnx4008_ms.dma`: 1 = reads (default), 2 = writes, 3 = both. Writes through the FIFO with #271: 30 MB read back equal.
- Writes by DMA work, but the card is the limit, so they stay off by default. Direct writes to a file on the 4 GB card:

  | Block | FIFO | DMA |
  |---|---|---|
  | 16 KB | 1.9 MB/s | 2.2 MB/s |
  | 64 KB | 2.6 MB/s | 2.7 MB/s |
  | 256 KB, 1 MB | 2.8 MB/s | 2.8 MB/s |

  CPU busy at 1 MB blocks: about 64 % with the FIFO, 50 % with DMA. Checked by reading back without DMA, from 4 KB up to 8 MB
  at a time, 21 of 33 MB written, with the parts of the file around it unchanged and no errors.

A bug in the kernel's `mspro_block.c` found on the way (patch 0132): after each finished request the host sent the last
command again, and the card refused it, up to three times.

## 4. The USB stalls

Copying from the phone to the PC stopped after 4 to 53 MB until the cable was replugged. `/sys/kernel/debug/lpc32xx_udc` then:

    epint 0x0/0x3 dmareq 0x30c30e8 dmaen 0x400 dmaint 0x2/0x5
    eot 0x0 nddr 0x20 syserr 0x0
    ep2-bulk ... pending 1 ... req len 0/1514 ... status 0x0

A packet is queued and untouched (status 0), the endpoint's DMA is off (bit 5 of dmaen), and the controller wants a new descriptor
(nddr). So the controller turned DMA off, as after every descriptor, only after the driver had started the next one.

Checked on the running phone first: writing 0x20 to 0x310202b0 (clear nddr) and 0x31020288 (DMA on) from a script made it
go on each time, 48 times in 1.9 GB. The driver does the same now (patch 0131), counted as `restarts`:

| Kernel | Copy | Restarts | Pause each |
|---|---|---|---|
| #270, look every 100 ms | 210 MB, 1.06 MB/s | 59 | 0.13 s |
| #271, look every 20 ms | 210 MB, 1.09 MB/s | 32 | 0.05 s |

Not known: why it happens every 4 to 7 MB in the driver's count, but the script found it only every 40 MB.

## 5. Moving to a bigger card

A Sony Ericsson phone in mass storage mode works as a card reader for the PC, with raw access to the whole card. It also
offers its own memory as a second drive, so check the size, and it reports one sector more than can be read.

- Copy the old card with `/` mounted read-only, the FAT partition unmounted and swap off.
- FAT16 can grow without moving a file: keep the cluster size (32 KB, so at most 2 GB), enlarge both FATs, and adjust the
  reserved sectors so that the clusters stay aligned. ext4: `resize2fs` on the image.
- Tried with a 4 GB card: 2.1 GB FAT16 at sector 387 with the boot flag, 1.95 GB ext4 behind it. Symbian shows the files, Linux starts.
