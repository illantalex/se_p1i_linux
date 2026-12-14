# PNX4008 audio DSP firmware and `dsptool` gap analysis

Scope: the Sony Ericsson P1i's NXP **PNX4008** audio DSP, its Teak firmware, and
`dsptool.c` in this repository. This is a reverse-engineering note, not an official
protocol specification.

The immediate purpose is to explain why raw APBP access and the presence of firmware
functions do **not** mean that every audio mode can be started successfully. The most
important result is that failures fall into several different classes:

* actual `dsptool` defects (ignored errors, false success, buffer overruns and event loss);
* incomplete host initialization (clocks, slot types/paths, FEV transitions and control
  blocks);
* dependencies on state or calibration left by Symbian;
* external routing dependencies, notably the modem's microphone loop;
* modes whose firmware protocol is still unknown.

Do not turn the FEV capability table or a status-0 reply into a claim that a mode works.

## 1. Evidence and terminology

Three confidence levels are used below.

* **Confirmed**: directly present in a firmware image or in current source code. Static
  analysis establishes the behavior described, but not necessarily the result on hardware.
* **Reported**: stated by an experiment script, captured log or Git commit. These results
  have not been independently repeated while writing this note.
* **Hypothesis**: the best explanation currently available, but still requiring an
  on-device test.

Firmware PC addresses below are **16-bit word addresses**, not byte addresses. Shared-buffer
addresses and offsets are byte addresses unless explicitly called words.

The analysis baseline is `p1i_kernel/dsptool.c` as present in this checkout, together with
patches through `72b5c30` (microphone capture). Some unrelated driver work in the checkout
may be newer. In particular, standby/resume behavior should always be tied to the exact
kernel being tested rather than extrapolated from an older experiment.

## 2. Firmware inventory

The copies under `dsp_fw/`, `p1i_kernel/firmware/p1i-dsp/` and the extracted
`private/102030fe/` and `private/10200B19/` trees were compared and are byte-identical.

| File | Bytes | 16-bit words | SHA-256 |
|---|---:|---:|---|
| `DspStartupCode.bin` | 59,950 (`0xea2e`) | 29,975 (`0x7517`) | `511e4e3b847fcd36dc96a16453def316b7df87d65453b628b27a570a3ffe7cf3` |
| `DspStartupData.bin` | 90,040 (`0x15fb8`) | 45,020 (`0xafdc`) | `50f3e0ea505cd43b7d0c2e9f375a6db10d2ce5f24731487666a7a074bcf92873` |
| `DspCodecModule.bin` | 316,608 (`0x4d4c0`) | 158,304 (`0x26a60`) | `eb63e77d3edd20920592d7469125c199915ad3d86b080336359c9f06a692d3e1` |
| `DspSrcFilterCoefs.bin` | 51,458 (`0xc902`) | 25,729 (`0x6481`) | `e83cd6ec4c9ebcafad5b1192e9ed756db76489045e418b72280c76815d58a0c9` |

Their roles are different:

* Startup code and data are downloaded to DSP program/data memory through APBP.
* The codec module is a large collection of downloadable routines and data in SDRAM. It is
  not an alternative flat image that can simply be disassembled at one fixed PC bias.
* The SRC filter coefficients are data read by the DSP from SDRAM.
* The shared stream/parameter buffer is normally at physical `0x08000000` (internal SRAM),
  not in either SDRAM module reservation.

Two module layouts occur in this tree. They must not be mixed accidentally.

| Layout | Codec address | SRC address | Total reservation |
|---|---|---|---|
| Symbian-compatible, used by the current DTS/driver | `0x81050000` | `0x8109e000` | `0x5b000` |
| Older `dsptool` experiments | `0x81100000` | `0x8114e000` | `0x60000` |

In both layouts SRC begins at codec base plus `0x4e000`. The last SRC byte at base plus
`0x5a902` fits both reservations. `dsptool load` does not select a layout for the caller;
its address argument and `dsptool modules` must agree.

## 3. APBP messages and status handling

`dsptool msg TYPE P0 P1 [SUB]` writes:

```text
CMD1 = P0
CMD2 = P1
CMD0 = TYPE[7:0] | SUB[3:0] << 12
```

A reply has the type in `REP0[7:0]` and a four-bit status in `REP0[11:8]`.

**Confirmed tool defect:** `msg()` in `dsptool.c:234-265` returns success whenever the type
matches. It prints the status but does not reject nonzero status. Consequently both of these
can be shell-level successes despite being failures at the DSP:

```text
msg 38 ... -> ok, status 3
msg 6 ...  -> ok, status 5
```

`play()` likewise prints `stalled (3 s without a request)` but returns 0 at
`dsptool.c:572-579`. Experiment results therefore have to be judged from reply status,
stream progress and audible/captured data, not from process exit status.

For reference, the Linux ALSA driver does the correct check in
`linux/sound/arm/pnx4008-dsp.c:329-332`: both a type mismatch and `(r0 & 0x0f00)` are errors.

## 4. Initial firmware message registry

`DspStartupData.bin` has three-word entries beginning at word `0x451`:

```text
initial handler PC, message ID, initial argument (zero in this image)
```

The following is the complete non-null run ending in message 127. Observed purposes in the
last column are inferred from later experiments; they are not firmware symbol names.

| ID (decimal / hex) | Initial PC | Current interpretation or experimental use |
|---|---:|---|
| 1 / `0x01` | `0x26b1` | Initialization/reset-related message in reconstructed sequences |
| 2 / `0x02` | `0x26bd` | State/control message |
| 3 / `0x03` | `0x3596` | Standby/resume; initially just the common acknowledgment path |
| 4 / `0x04` | `0x26d5` | Control/debug message |
| 5 / `0x05` | `0x3596` | Initially just the common acknowledgment path |
| 6 / `0x06` | `0x2712` | Function Enable Vector, six halfwords at shared `+0x810` |
| 7 / `0x07` | `0x27a4` | Stream/source slot types |
| 8 / `0x08` | `0x280a` | Slot-to-path assignment |
| 11 / `0x0b` | `0x284b` | Physical shared-buffer address |
| 12 / `0x0c` | `0x2987` | Codec-module and SRC addresses via block at `+0x800` |
| 16 / `0x10` | `0x2998` | Parameter/filter block A (`+0x85c` in current setup) |
| 17 / `0x11` | `0x2a83` | Parameter/filter block B (`+0x99c` in current setup) |
| 18 / `0x12` | `0x2b02` | FM/line-in parameter table (`+0xadc` in experiments) |
| 31 / `0x1f` | `0x2b81` | Gain blocks |
| 13 / `0x0d` | `0x2c25` | Output/control block |
| 14 / `0x0e` | `0x2ca9` | State/control message |
| 44 / `0x2c` | `0x2cb8` | Control message |
| 45 / `0x2d` | `0x3596` | Initially just the common acknowledgment path |
| 46 / `0x2e` | `0x3596` | Initially just the common acknowledgment path; later used for stream rate/format |
| 47 / `0x2f` | `0x2cd8` | Stream/control configuration |
| 48 / `0x30` | `0x2d40` | Stream/control configuration |
| 49 / `0x31` | `0x2dd9` | SRC filter-table selection |
| 50 / `0x32` | `0x2e76` | Stream/control configuration |
| 52 / `0x34` | `0x2ebf` | 16-halfword block at `+0xba4` |
| 53 / `0x35` | `0x2f13` | Parameter/control configuration |
| 60 / `0x3c` | `0x2f89` | State/control message |
| 63 / `0x3f` | `0x2de4` | State/control message |
| 70 / `0x46` | `0x2fc9` | Output type/start-stop configuration |
| 72 / `0x48` | `0x3009` | Parameter/control configuration |
| 79 / `0x4f` | `0x3058` | Parameter/control configuration |
| 80 / `0x50` | `0x30be` | Start internal codec line-in path |
| 81 / `0x51` | `0x3106` | Stream/control configuration |
| 82 / `0x52` | `0x3149` | Stream/control configuration |
| 84 / `0x54` | `0x31dd` | Stream/control configuration |
| 117 / `0x75` | `0x322d` | Stream/control configuration |
| 83 / `0x53` | `0x3298` | Raw DSP-to-ARM capture, used for microphone samples |
| 85 / `0x55` | `0x3526` | Stream/control configuration |
| 127 / `0x7f` | `0x2cc9` | State/control message |

### This is not the complete runtime interface

The initial table has no entries for decimal messages **32, 34 or 38**, used by early MP3
and PCM-start experiments. That absence alone does not prove those IDs unsupported.

There are two reasons to be cautious:

* Startup handlers call into routines supplied by `DspCodecModule.bin`.
* Message 46 initially points to `0x3596`, a routine that only performs the common reply,
  yet later working setups use message 46 for PCM stream/rate configuration.

Thus runtime replacement, registration or a different runtime dispatch path has to be
considered. A scan of only `DspStartupData.bin` cannot establish the final capabilities of a
running DSP. The correct wording is **“not present in the initial registry”**, not
**“unsupported by the firmware”**.

## 5. Shared memory and semaphores

`dsptool` defines a `0x6000`-byte shared region and these stream-area locations
(`dsptool.c:50-52`, `90-93`). PSEM is ARM-to-DSP; SEM/PCLEAR is DSP-to-ARM.

| Area | Shared offset | ARM→DSP bit | DSP→ARM bit |
|---:|---:|---:|---:|
| 0 | `0x1000` | 2 | 2 |
| 1 | `0x1e00` | 3 | 3 |
| 2 | `0x2600` | 4 | 4 |
| 3 | `0x0000` | 0 | 0 |
| 4 | `0x2e00` | 6 | 6 |
| 5 | `0x3c40` | 7 | 7 |
| 6 | `0x4440` | 8 | 8 |
| 7 | `0x4c40` | 9 | 13 |

Important parameter/state locations include:

| Offset | Use |
|---:|---|
| `0x400`, `0x440`, `0x4c0`, `0x500` | DSP state/status and parameter areas; do not blindly restore them |
| `0x800` | Module block: `1, 1, codec_hi, codec_lo, src_hi, src_lo` |
| `0x810` | Six FEV halfwords |
| `0x81c`, `0x820`, etc. | Gain/output parameter blocks, depending on route |
| `0x83c` | Capture/input gain block in the microphone trace |
| `0x85c` | Filter block A used with message 16 |
| `0x99c` | Filter block B used with message 17 |
| `0xadc` | FM table used with message 18 |
| `0xba4` | 16-halfword block used with message 52 |
| `0x1000` | Area-0 PCM stream |
| `0x2e00` | Two 40-sample microphone capture halves in current observations |
| `0x440` | Stream descriptor/status; restoring a stale one is not initialization |

The offsets do not provide a universal validated allocation size for every area. They do,
however, provide locations that must not be overwritten accidentally:

* Area 0 reaches area 1 after `0xe00` bytes.
* Area 1 reaches area 2 after `0x800` bytes.
* Area 2 reaches area 4 after `0x800` bytes (area 3 is out of address order).
* Area 4 reaches area 5 after `0xe40` bytes.
* Area 5 reaches area 6 after `0x800` bytes, and area 6 reaches area 7 after another
  `0x800` bytes.

**Confirmed tool defect:** `play()` permits `half * slots` up to `0x1000`
(`dsptool.c:532`), with no area-specific span check. `tone()` and `fill()` have no such
check either. In particular, four 1008-byte slots total 4032 bytes (`0xfc0`), which crosses
area 0's `0xe00` boundary by 448 bytes. The comment advertising that slot combination is
not proof that it is safe. Until the stream ABI is established independently, restrict the
copy to the known stream allocation, not just `SHARED_SIZE`.

## 6. FEV capabilities versus working modes

`private/102030fe/suzifev.h` is a 2005 generated use-case table. It is invaluable for naming
capabilities and identifying bit assignments, but it is not proof that the P1i firmware has
a host-side recipe for every combination.

The six halfwords are written at shared `+0x810` in the order used by `dsptool fev`.
Optional `swap` must not be treated as a universal endian fix; an early log shows normal
order returning status 0 and pair-swapped order returning status 5.

Examples of source bits in halfword 1 include:

| H1 bit/value | Source |
|---:|---|
| `0x0001` | MP3 decode |
| `0x0002` | AMR-NB decode |
| `0x0004` | AMR-WB decode |
| `0x0008` | G.723.1 decode |
| `0x0010` | AAC decode |
| `0x0080` | Second AMR-NB decoder |
| `0x0100` | ARM PCM1 |
| `0x0200` | ARM PCM2 |
| `0x0400` | I2C ADC |
| `0x0800` | Suzi/codec ADC line input |
| `0x1000`, `0x2000`, `0x4000`, `0x8000` | Modem PCM downlink/uplink paths |

Halfword 0 includes uplink/recording functions such as AMR (`0x0001`), AAC (`0x0002`),
AMR recording (`0x0004`) and ARM PCM1 uplink (`0x0020`). The remaining halfwords select
voice/music paths, mixers, filters, limiters, tone generators, output routing and module
power state. Consult the header rather than treating those words as opaque route constants.

The header also has `fev_ignore_bits`, `fev_dsp_modifiable_bits` and
`fev_host_exclusive_bits`. `dsptool fev` ignores these masks and writes arbitrary values.
That is dangerous: generated power-off bits can disable SIO, APBP or AHB functionality
required to continue communicating with the DSP. One experiment specifically had to avoid
power-management bits present in a generated vector.

Two additional constraints are important:

* Message 70 and the required FEV transition start output tasks. A clear-to-set transition
  of H2 bit 7 (`0x0080`) was needed in the cold-output experiments.
* Enabling source bits without their corresponding slot/source setup can stall a stream.
  The current driver has a specific comment about PCM plus line-in (`0x0900`) waiting for a
  codec input when message 80 has not established it, versus PCM alone (`0x0100`).

No `dsptool` command currently validates these relationships.

## 7. PCM playback: known setup and remaining gaps

The current driver exposes signed 16-bit stereo PCM and these DSP rate indices
(`ratetest.sh` and `linux/sound/arm/pnx4008-dsp.c:202-210`):

| Index | Input sample rate | Message-49 SRC block |
|---:|---:|---:|
| 0 | 8000 Hz | `0x108` |
| 1 | 11025 Hz | `0x118` |
| 2 | 12000 Hz | `0x128` |
| 3 | 16000 Hz | `0x138` |
| 4 | 22050 Hz | `0x148` |
| 5 | 24000 Hz | `0x158` |
| 6 | 32000 Hz | `0x168` |
| 7 | 44100 Hz | `0x178` |
| 8 | 48000 Hz | `0x188` |

A playback setup involves more than filling area 0:

* slot type(s) with message 7 (PCM-only examples use `0x0008`);
* slot path with message 8 (slot 1 on the music path);
* stream format/rate with message 46 and matching SRC selection with message 49;
* output type with message 70 and a valid FEV transition;
* route-specific gain/filter blocks, including messages 16, 17, 31 and 52 as required;
* clocks, DAC/amplifier routing and semaphore mask;
* valid PCM data and the expected buffer/semaphore cadence.

The current ALSA transport uses two 1008-byte halves at shared `+0x1000`, semaphore 2.
Older experiments used 1792- or 2016-byte requests and later experimented with four
1008-byte slots. Those sizes are not interchangeable protocol constants. They must be
confirmed from the actual running stream and constrained to the real allocation.

`dsptool play` does not perform the setup above. It merely copies raw bytes, does not parse
WAV, and does not verify sample rate/channels/format. Its stdin example is valid only when
an external decoder produces the exact raw PCM expected by the configured DSP stream.

`dsptool tone` always synthesizes a sine as if the output were 48 kHz, and its pacing report
uses that same assumption. It cannot validate another rate without an explicit accounting
for message 46/49 and the configured stream.

## 8. Line-in/FM and raw microphone capture are different modes

### FM/line-in playback

The working FM recipe routes codec line input internally through the DSP to an output; it
does not deliver an ALSA capture stream to ARM. Reported requirements include:

* slot 2 configured as line input with message 7 `0x0408` (slot 1 PCM, slot 2 line-in);
* codec input selection through audio register `0x400e807c`;
* optional/restored FM block with message 18;
* message 46/49 setup used by that particular experiment;
* message 80 `8, 1` to start 48 kHz internal line-in acquisition;
* slot 2 on the music path with message 8;
* line-in FEV H1 `0x0800` and valid output/filter configuration;
* sufficient bus speed.

`fm-listen.sh` specifically records that message 80 could return status 0 yet start nothing
when message 7 and the codec input selection were missing.

### Microphone DSP-to-ARM capture

Message 83 is a separate interface. In the captured Symbian trace it is used with shared
area `0x2e00` and format `0x100` (8 kHz mono in this case). The resulting transport uses two
40-sample 16-bit halves, one every about 5 ms, with semaphore 6. The FEV observed/used is:

```text
0020 0800 6400 0000 0000 0000
```

The initial gain block in `rom_dump/mic/dsptrace_mictest.log` includes, as 32-bit shared
writes:

```text
shared+0x83c = 0x00000000
shared+0x840 = 0x000005f1
shared+0x844 = 0x3fff4000
shared+0x848 = 0x00007fff
```

The ALSA setup also programs audio registers `0x48`, `0x4c`, `0x50`, `0x54`, `0x58`,
`0x5c` and codec input `0x7c = 0x0b0f0600`. These are physical-route values, not parameters
to copy blindly to unrelated inputs.

### Highest-priority capture hypothesis: missing message 7

**Confirmed source fact:** `pnx4008_dsp_capture_start()` in
`linux/sound/arm/pnx4008-dsp.c:1213-1239` sends messages 31, 8 and 83, but never sends
message 7. After PCM setup, that leaves the line-in slot type unset or stale. The same
source file defines `MSG_SLOT_TYPE` and only calls it in PCM/FM source setup at lines
635/644, not in the microphone start path.

**Hypothesis:** inserting message 7 `0x0408` before message 8/83 is required on a DSP that
was restarted from a PCM playback state. This is the first change to test for
“message accepted but no semaphore-6 data”.

This is not contradicted by short Symbian traces that lack message 7: those traces begin
with slot configuration already established by earlier activity. They prove persistence of
state, not that slot configuration is unnecessary.

There is also an independent analog dependency: Linux has not implemented control of the
modem's `HIFI_ALOOP`. A message-7 fix could restore semaphores while samples remain silent
because the microphone is not routed to the codec input. Test transport and analog content
separately.

## 9. Boot, restart and retained-state dependencies

`dsptool boot CODE DATA SHARED` only:

1. clears the shared region;
2. powers/holds the DSP through DSPCLKCTRL operations already known to the tool;
3. downloads startup code/data, skipping data-MMIO words `0x8000..0x87ff`;
4. clears retained PMU shutdown words `0x8086` and `0x809a`;
5. releases reset;
6. sends message 11 with the shared physical address.

It does **not** configure DSPPLLCTRL/AUDIOPLLCTRL from scratch, load the SDRAM modules, send
message 12, select a stream, load calibration blocks, or start an output. `dspcold.sh` shows
how much additional orchestration was being investigated; it is not a universal successful
cold-boot recipe.

`dsptool restart` is intentionally different. It reuses program/data already inside the DSP,
clears PMU shutdown bits and sends message 11. Reported clean PCM output relies on retained
Symbian filter/parameter state and additional messages 12/16/17. It does not verify that
valid startup images or a useful prior mode are present.

**Confirmed ordering defect in `boot`:** the shared buffer is zeroed before `power_up()`
holds the DSP in reset (`dsptool.c:274-315`). If a stream is active, the running DSP can see
partially cleared state. Reset/ownership has to come before destructive shared-state
initialization.

The opposite problem occurs after restart: stale slot types, paths, FEV bits, stream state
and calibration are retained. This is useful for adoption but means restart is not a clean
baseline for proving a new mode.

## 10. Calibration and parameter blocks are a separate input

The four firmware files do not supply every value needed by every use case. The current
experiments rely on shared-buffer snapshots and Symbian's per-use-case `.aat` files for
filters, output limits, gains and related audio chains.

`dsptool restore SHARED FILE OFF LEN` can copy the same offsets from a full shared snapshot.
It cannot:

* parse `.aat` files;
* validate an accessory/use-case match;
* distinguish host-owned parameter blocks from live DSP-owned state;
* derive parameters for MP3/AAC/AMR, recording or voice modes;
* verify that a snapshot came from the same firmware and hardware route.

Experiment 16 already found that restoring everything, including `0x400..0x7ff`, can import
stale stream state. Restrict restoration to the required host parameter ranges and document
the exact source snapshot for every experiment.

This missing calibration lifecycle is a major reason that a “fresh boot” can acknowledge
messages yet remain silent or fail to create stream state.

## 11. Semaphore and driver interference

`dsptool` bypasses all ALSA locking and cached state. Do not run it against a mode owned by
the ALSA driver except in a deliberately controlled experiment.

Specific confirmed hazards are:

* `sem()` acknowledges every DSP-to-ARM semaphore it observes (`dsptool.c:384-395`).
* `tone()` and `play()` acknowledge all other semaphore bits too (`dsptool.c:488-500` and
  `556-568`). They can discard capture completion, codec events or another stream's data
  request.
* `tone()` and `play()` force `PMASK` to `0xffff` on exit instead of restoring its previous
  value (`dsptool.c:479`, `538`, `578`). `sem()` also leaves it at `0xffff`.
* `rep()` drains pending replies and can consume asynchronous notifications that a caller
  did not expect.
* There is no ownership protocol with `miccap` or the ALSA driver. Two readers should never
  acknowledge/copy the same semaphore and halves.

The semaphore watcher is therefore not a read-only diagnostic. Running it during capture
can itself cause data loss or a false “no data” result.

## 12. Compressed codecs, recording, voice and multi-stream modes

### MP3

A real MP3 was streamed through `dsptool play`, but the run still stalled after two halves,
as recorded by commit `0a945954`. This ruled out “the input was only a synthetic sine” as
the explanation. It did not establish working on-DSP decode or isolate the complete cause.

The old message-32 framing candidates and `DspCodecModule.bin` are useful evidence, but
there is no verified standalone sequence covering:

* source/slot selection and message ordering;
* runtime module initialization;
* MP3 frame boundaries and buffer cadence;
* output path and calibration;
* end-of-file and decoder-state handling.

The working alternative is software decoding on ARM followed by the verified raw PCM path.

### AAC, AMR-NB/WB, G.723.1 and encoded recording

The FEV table advertises these features. There are no corresponding validated start/adopt
recipes or captured streams in this repository. Do not mark them supported merely because
FEV bits can be written or a module exists.

### Voice, PCM2, mixing and full duplex

Voice/telephony routing, ARM PCM2, modem PCM paths, encoded recording and simultaneous
music/voice mixes are similarly unverified. They need full-duplex semaphore ownership and
slot/path management, not just new arguments to `play`.

The current ALSA driver deliberately rejects simultaneous playback and microphone capture.
`dsptool` has no arbitration of its own and can interfere with either direction. A future
full-duplex implementation needs a single owner for messages, PSEM/SEM acknowledgements
and shared-buffer positions.

### Other output and effects modes

Speaker/headphone filters are currently hardcoded from known Symbian configurations. There
is no validated general equalizer, loudness, stereo-expansion, earpiece/voice, key-click,
DTMF, sine/notification or arbitrary accessory implementation. `.aat` files provide useful
names and values but still require mapping into the correct message and FEV sequence.

## 13. Consolidated gap list

| Gap | Evidence | Consequence | Confidence |
|---|---|---|---|
| Nonzero message status ignored | `dsptool.c:252-264` | Rejected setup appears successful | Confirmed |
| `play` stall returns 0 | `dsptool.c:572-579` | Automated tests report broken streams as passes | Confirmed |
| Initial registry treated as full runtime interface | Dynamic codec routines and initial message-46 stub | Invalid support/unsupported conclusions | Confirmed limitation of current analysis/tooling |
| `boot` is not a cold-start mode initializer | `dsptool.c:267-322` | Messages can work while no stream/output starts | Confirmed |
| Shared region cleared before reset | `dsptool.c:274-315` | Running DSP can consume partially cleared state | Confirmed |
| `restart` retains unvalidated state | `dsptool.c:324-344` | Results depend on the previous Symbian/Linux mode | Confirmed |
| No calibration/`.aat` generation or validation | Snapshot-based `restore` and external `.aat` files | Silent/failing fresh setups and wrong-route parameters | Confirmed |
| FEV masks and source relationships unchecked | Raw six-halfword `fev` writer plus FEV header | Shutdown, conflicting or stalled configurations | Confirmed |
| Capture setup omits message 7 | Current capture path versus line-in slot setup | Plausible no-semaphore failure after PCM restart | Strong hypothesis |
| Modem `HIFI_ALOOP` not configured | Current driver comments and routing architecture | Analog silence even if DSP-to-ARM transport works | Confirmed missing implementation; on-device effect remains testable |
| Unrelated semaphores acknowledged | `sem`, `tone`, `play` loops | Lost capture/stream events and false diagnostics | Confirmed |
| `PMASK` not restored | Exit paths in `sem`, `tone`, `play` | Interrupt/notification behavior changed for the next client | Confirmed |
| No per-area bounds | `play` `0x1000` guard versus nearer area offsets | Corruption of adjacent streams/parameters | Confirmed |
| No area/semaphore argument validation | Unchecked `area_off[area]` and shifts | Invalid memory accesses/corruption | Confirmed |
| Raw `play` has no format/rate model | Byte copier at `dsptool.c:510-579` | Valid messages fed with invalid content/cadence | Confirmed |
| `tone` assumes 48 kHz | Sine generator and pacing calculation | Wrong pitch/timing expectations at other rates | Confirmed |
| No ownership with ALSA/`miccap`/other processes | `/dev/mem` direct access throughout tool | Race, duplicate acknowledgements and cached-state divergence | Confirmed |
| Standalone MP3 still stalls | Commit `0a945954` and experiments 10–18 | No working on-DSP MP3 demonstration | Reported |
| AAC/AMR/voice/encoded/mixed modes unverified | FEV definitions but no validated host recipes | Unsupported by current tooling, not necessarily by firmware | Confirmed tooling gap; firmware capability unresolved |

## 14. Recommended validation order

### A. Make diagnostics trustworthy first

Before testing a new codec:

1. Record full `REP0`, not just the text `ok`.
2. Treat every nonzero status as a failed setup.
3. Check that stream requests continue beyond the initial prefill.
4. Distinguish process timeout/stall from a completed stream.
5. Do not use `sem`, `tone` or `play` concurrently with the capture/client being evaluated.
6. Validate area and slot bounds before changing content.

These checks can expose transport failures without claiming firmware codec failure.

### B. Run the microphone A/B test

Use the same known restarted state and, as far as practical, the same prior slot/FEV state.
Do not involve the semaphore watcher while capture is being checked.

* Control: current sequence (no message 7) with full reply/status and semaphore-6 result.
* Test: identical sequence except message 7 `0x0408` immediately before message 8/83.
* First success criterion: semaphore 6 arrives at approximately 5 ms intervals and halves
  change at `shared+0x2e00`.
* Second criterion: captured PCM contains microphone audio rather than only silence/noise.

Interpretation:

* Semaphores restored: pursue `HIFI_ALOOP`/analog gain if content is silent.
* No semaphores: continue investigating slot type/path, input clock/control blocks and
  retained state; do not blame the microphone or WAV handling.
* Status nonzero: fix that message before examining stream timing.

### C. Use adopt-before-cold-start for compressed modes

For each compressed format:

1. Start it on Symbian and adopt the running stream. This validates buffer ownership and
   content independently of initialization.
2. Record complete message IDs, replies, codec/shared state and request cadence.
3. Recreate the setup on an idle DSP, then on a restarted DSP.
4. Compare initial and runtime message registries rather than assuming they are identical.
5. Test valid input, invalid input, short files and end-of-file draining.

Do this independently for MP3, AAC, AMR-NB/WB and recording. An MP3 recipe must not be
reused for another codec by only changing one FEV bit.

### D. Report mode results by matrix, not by generic “supported”

For each mode record:

```text
Firmware hash / kernel commit / dsptool source
Prior DSP state (Symbian-running, idle, standby-restart, attempted cold boot)
Slot types and paths
Message sequence and full reply statuses
Calibration/FM/filter blocks and their source
FEV before and after transitions
Codec/input registers and analog route
Area, half/slot sizes and expected semaphore cadence
Observed requests, captured counters and data changes
Audible/captured result and final process status
```

A mode is only “working” for a specified initialization path after its stream continues and
valid data is observed. All other results should remain “transport verified”, “accepted but
silent”, “not tested” or “failing”, as appropriate.
