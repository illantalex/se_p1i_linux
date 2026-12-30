# The PNX4008's crypto unit

The PNX4008 has a security unit from Discretix. Under Linux its random number generator has a driver,
`pnx4008-rng`; its AES part works from user space with `p1icrypt/`. The addresses and registers below were
read from Symbian's driver and library; what is marked *tested* was tried on the P1i.

## Blocks

| Address | Block | State |
|---|---|---|
| `0x400D0000` | public key | not read yet |
| `0x400D1000` | DES: data `0x200`, `0x204`, keys from `0x208`, mode `0x220`, result `0x238`, `0x23C`, status `0x2C0` | not tried |
| `0x400D2000` | shared part: block control and random numbers | *tested* |
| `0x400D3000` | hash | not read yet |
| `0x400D5000` | AES | *tested* |

- Clock: bit 0 of `0x400040F8`. It is already on after Symbian (`0xCB`); the other bits belong to something else.
- Block control at shared part + `0x3D0`: a *cleared* bit lets a block run: 0 public key, 1 DES, 2 hash, 5 AES
  (`0x3F` = all held).
- Interrupts, not used yet: line 2 (crypto), line 3 (random numbers), from an old header for this chip.
- No block that was tried has memory access of its own: the processor carries all data.

## AES

Single blocks; CBC, CTR and so on are up to the software.

| Offset | Register |
|---|---|
| `0x7E4` | bit 0 = ready |
| `0x7E0` | bit 0 = decrypt; bits 1-2 = key of 128, 192, 256 bits |
| `0x710`-`0x72C` | key |
| `0x700`-`0x70C` | block in; the last word starts the calculation |
| `0x730`-`0x73C` | block out |

Words are big-endian. For decryption the four words of a block go in and come out in reverse order.

On the phone (kernel #277) the FIPS-197 examples come out right for all three key sizes in both directions,
and 65536 blocks, each made from the one before, match a reference. Speed, 16 KB pieces in software:

| | MB/s |
|---|---|
| the unit, from user space through `/dev/mem` | 10 to 13 |
| libcrypto aes-128-ecb | 3.1 |
| libcrypto aes-128-gcm | 1.7 |
| libcrypto chacha20-poly1305 | 6.6 |

## Random numbers

Shared part + `0x3D4`: bits 0-1 run, bit 2 ready; a byte is read from + `0x340`. Symbian writes 1 twice, waits for
bit 2, reads the control register four times before each byte, and clears bits 0-1 at the end.

It is raw noise. Three samples of 1 MB (0, 4 and 32 control reads before each byte):

- 48.6 % of the bits are set; the most frequent byte, `0x80`, comes 3.4 times as often as it should.
- 7.87 bits of entropy in a byte, 6.2 if one bets on the most frequent byte.
- Knowing the byte before, 6.1 bits remain with four or more control reads, 4.6 without: the pause matters.
- No repeating sequence found. 2.3 MB/s with four control reads.

So the bytes must not be used as they are. `drivers/char/hw_random/pnx4008-rng.c` gives them to the kernel's random
number generator, claims 4 bits a byte, leaves out the first 16 after switching on, and refuses data when 9 equal
bytes follow each other. `/dev/hwrng` shows the raw bytes; programs should use `/dev/urandom` as always.

With the driver (kernel #279) the kernel's generator is ready 1.7 s after the start instead of 13 s. `/dev/hwrng`
gives 1.2 MB/s, 512 KB read through it look like the samples above, and `/dev/urandom` shows none of the unevenness.
