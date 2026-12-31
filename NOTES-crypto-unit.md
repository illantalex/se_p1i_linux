# The PNX4008's crypto unit

The PNX4008 has a security unit from Discretix. Under Linux its random number generator and its AES part
have drivers, `pnx4008-rng` and `pnx4008-aes`; `p1icrypt/` tests both. The addresses and registers below were
read from Symbian's driver and library; what is marked *tested* was tried on the P1i.

## Blocks

| Address | Block | State |
|---|---|---|
| `0x400D0000` | public key: calculations with numbers of 512 bits | read, not tried |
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

After loading a key *for decryption* wait for the ready bit before the first block: the unit works out the last round's
key first. Without that wait the first block comes out wrong and all others right.

Whole buffers of 4 KB, with four registers moved by one `stm`/`ldm` (`p1icrypt modes`), in MB/s:

| | unit | libcrypto |
|---|---|---|
| CTR, 128 / 256 bits | 15.2 / 13.3 | 2.8 / 2.0 |
| XTS encrypt, 128 / 256 bits | 13.0 / 9.4 | 2.7 / 1.9 |
| XTS decrypt, 128 / 256 bits | 12.0 / 10.9 | - |

Single runs of 0.7 s; they vary by about 10 %. 3000 key changes per key size were right in both directions.

Who could use it: nothing in this kernel calls AES today; the Wi-Fi module encrypts by itself. SSH and HTTPS would gain
little, as GCM's checksum stays in software and ChaCha20 is faster there.

### Driver

`drivers/crypto/pnx4008-aes.c` gives the kernel `ecb(aes)`, `cbc(aes)` and `ctr(aes)` with all three key sizes. Programs
reach them through AF_ALG sockets; `p1icrypt/algtest.c` shows how and measures the speed. The unit holds one key, so
the driver loads the key again for every piece of data (up to a page) and holds a lock for that piece.

The kernel tests the three modes against published values when the driver starts; `/proc/crypto` shows the result as
`selftest`. In QEMU, with a simulated unit behind the driver, these tests and the kernel's extra random ones pass,
two programs at once get right results, and a unit that never becomes ready gives an error.

On the phone (kernel #280) the kernel's tests and `algtest` are right, also two at once and after a night with 847456
times in STOP mode. Speed with 256-bit keys, much the same for all three modes:

| Bytes a request | MB/s |
|---|---|
| 16 | 0.05 |
| 256 | 0.8 |
| 1024 | 2.5 |
| 4096 | 4.5 |
| 16384 and more | 5 to 6 |

A request costs about 0.3 ms by itself, so below about 1 KB software (2.0 MB/s for CTR) is the better choice.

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

## Public key block

Read from Symbian's library, not tried. It calculates with numbers of 512 bits; the library puts RSA and
Diffie-Hellman with longer numbers together from such pieces. There is no command for elliptic curves.

| Offset | Register |
|---|---|
| `0x080`, `0x0C0`, `0x100` | operands, 16 words each |
| `0x140`-`0x158` | the bits above the 512 of each number |
| `0x180` | result, 16 words |
| `0x1C0` | write: command (such as `0x02183E00`, `0x0250BE00`, `0x06090201`); read: bit 31 = ready |
| `0x1C4` | a length for command `0x06090201` |

It would not make an SSH login faster. Of the 3.0 s that a login over USB takes, the key calculations are about 40 ms;
the rest is mostly the start of the server's programs. Software, libcrypto on the phone:

| | ms |
|---|---|
| X25519: new key, shared secret | 5, 11 |
| Ed25519: sign, verify | 10, 14 |
| P-256: sign, verify | 8, 18 |
| RSA 2048: sign, verify | 324, 9 |
| loading libcrypto | 124 |
| starting `sshd-session` | 430 |

Only RSA signatures are slow, and nothing on the phone needs them.
