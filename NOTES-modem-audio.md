# P1i microphone and earpiece: modem, DSP and VoIP audio

Status 2026-12-14. Purpose: establish how Linux can use the built-in microphone and
earpiece simultaneously for VoIP and calls, and identify what is still missing before an
implementation or an on-device experiment is justified.

Evidence labels used below:

- **Confirmed (binary/schematic)**: directly present in a source file, firmware binary,
  configuration resource or schematic. This does not by itself prove runtime behaviour.
- **Confirmed (trace/report)**: seen in a captured request/register trace or reported from a
  phone experiment. Trace reuse and other caveats are stated where relevant.
- **Hypothesis**: an interpretation or experiment that has not been validated.
- **Current investigation**: all new firmware/source analysis described here was read-only.
  No new on-device experiment was performed and no OPA audio request was sent.

## 1. Executive summary

- The built-in microphone and earpiece are connected to the N2000 analog baseband chip,
  identified in the schematic as an Ericsson AB2010/Vincenne2, not directly to the PNX4008
  codec. Linux therefore needs both modem-side routing and SoC-side audio configuration.
- The existing analogue microphone monitor route is

  ```text
  MIC1 -> HIFI_ALOOP -> LINEP/N -> PNX4008 AUDIO_IN1 -> DSP raw capture
  ```

  **Confirmed (trace/report):** Linux has recorded clean speech through this route, but only
  when Symbian had already established the modem loop before handover. This is a microphone
  monitoring path, not a bidirectional call implementation. No analogue SoC-to-earpiece
  connection is visible in the schematic.
- There are two digital serial paths in the design, and they must not be conflated:

  ```text
  PNX PCM1 <-> Marita/modem       (notably GSM downlink/uplink)
  PNX PCM2 <-> Vincenne/AB2010    (microphone/earpiece side)
  ```

  PCM1 and PCM2 share the PCM clock/frame-sync nets, but have separate data nets.
- The P1i acoustic Central Repository explicitly defines a handset **VoIP** combination using
  `handset_call.apf`, Vincenne microphone input (`ESourceMP_PCM2_Slot1`), uplink loopback,
  recording from that loopback, and 8 kHz uplink processing. This is strong configuration
  evidence for a bidirectional application-audio graph.
- `SemcVoIPAudioApi.dll` opens audio input and output stream objects in the same start
  sequence. **Confirmed (binary):** application-level full-duplex streaming is intended. The
  DLL does not import `OpaClient.dll`; it is not a direct recipe for issuing OPA channel calls.
- The leading handset-VoIP model is therefore

  ```text
  Linux playback -> ARM shared SRAM -> PNX DSP voice path
                 -> PNX PCM2 DLD -> Vincenne -> BEARP/BEARN earpiece

  microphone -> Vincenne -> PNX PCM2 ULD (MP_PCM2 slot 1)
             -> DSP uplink -> uplink loopback -> ARM recording
  ```

  **This diagram remains a hypothesis at the DSP-output/earpiece link.** The microphone SOURCE
  and loopback configuration are confirmed; `DACSelect=5`, the default downlink SOURCE when
  repository key `0x12` is omitted, and the exact physical output sink still need a runtime
  trace. It is not permission to write an invented FEV vector.
- The P1i `IAudioDevice` proxy now settles the old method ambiguity:

  - method 22 is the named-value operation, with two packed UTF-16 descriptors and a trailing
    `u32`;
  - method 35 is a separate operation taking exactly one `u8`; names seen after it in
    `opawatch` are stale buffer contents, not arguments;
  - `COpaCmd_SetupMpPcm` maps to method 34 (`u32 0, u8 mode`), not to a named PCM setting;
  - both uplink and downlink channel-open commands map to `IAudioChannel` method 19, with
    different direction bytes.
- Full-duplex Linux audio is **not yet demonstrated**. Missing are the active-route DSP trace,
  PCM format/slot timing, output-sink definition, ARM streaming ABI for the voice case, and a
  driver that preserves all voice state. The existing ALSA playback/capture exclusion is a
  software limitation, but simply deleting it would be unsafe.

## 2. Hardware evidence

Source: `~/projects/se/p1/P1_schematics/BCT1E0.pdf`, sheets P18_Audio_BB and P19_Audio_PDA.
The following are **confirmed (schematic)** net connections.

### 2.1 Analogue endpoints

| N2000 (AB2010/Vincenne2) pin/net | Connection |
|---|---|
| `MIC1P`, `MIC1N` | built-in microphone through R5026/C5017 |
| `BEARP`, `BEARN`, through `BEARP_INT`/`BEARN_INT`, L5000/L5001 | earpiece connector X5003/X5004 |
| `AUXI1P/N` | near `AFMS_V`; exact use remains a hypothesis |
| `AUXI2P/N` | near `INTMIC`; exact use remains a hypothesis |
| `AUXI3P/N` | `ATMSL_MICP`/`ATMSR_MICN` (`MICP_INT`/`MICN_INT`), accessory/Fast-Port microphone |
| `AUXO1`, `AUXO2` | not traced for this investigation |
| `LINEP`, `LINEN` | `LINE_P_L`/`LINE_N_R` -> PNX codec `AUDIO_IN1L/R`; FM outputs share these nets |

PNX4008 audio block (D2500 in the schematic): `AUDIO_OUT1L/R` feeds the rear-speaker
amplifier (`SPK_SHDN#` = GPO_15), `AUDIO_OUT2` feeds headphones, and `AUDIO_IN1` receives the
AB/FM analogue line. Headphones and USB share the Fast-Port and cannot be used together.

### 2.2 Digital PCM connections

| Function | PNX4008 connection | Other endpoint |
|---|---|---|
| `PCM1_D0` | `MPPCM1_DLD` | Marita/modem downlink data |
| `PCM1_D1` | `MPPCM1_ULD` | Marita/modem uplink data |
| `PCM2_D0` | `MPPCM2_ULD` | Vincenne/AB2010 `PCMO` (K2) |
| `PCM2_D1` | `MPPCM2_DLD` | Vincenne/AB2010 `PCMI` (J2) |
| `PCM1_SYNC`, PCM2 sync domain | `PCMSYN1` | N2000 `PCMSYNK` (K1) and modem |
| `PCM1_CLK`, PCM2 clock domain | `PCMCLK1` | N2000 `PCMCLK` (J1) and modem |

The schematic establishes connectivity, not the serial protocol or which end is clock master.
It also does not establish that a handset GSM call uses the PNX at all.

### 2.3 Architectural consequences

1. **Analogue monitor:** confirmed for microphone capture only.
2. **Marita PCM1:** directly configured for the farfield GSM call; useful as a comparison and
   possible source of a live duplex trace.
3. **Vincenne PCM2:** the leading candidate for application-audio-to-earpiece and microphone
   capture in handset VoIP, because the Central Repository names PCM2/Vincenne as the
   microphone source and there is no visible analogue SoC-to-earpiece route.

Do not use `PCM_LOOP` as shorthand for "enable VoIP". Its presence in an APF does not define a
session, a source, a sink, or the host transport.

## 3. What the P1i acoustic configuration actually says

The highest-value resource is:

- `~/projects/se/private/10202be9/1020867A.txt` (UTF-16LE Central Repository text,
  "Acoustic combination tables").

This is **confirmed (configuration)**, not a captured active state. A particular VoIP
application may select another accessory.

### 3.1 Relevant enums

The file defines handset virtual accessory `0xFDE9`, farfield `0xFDEA`, and routing mode
`0x08 = VoIP`. Source definitions include:

| Value | Name/comment |
|---:|---|
| 0 | `ESourceNone` |
| 1 | `ESourceDtmf` |
| 2 | `ESourceARM_PCM2` |
| 4 | `ESourceAdc` (FM/line/M2M microphone) |
| 5 | `ESourceMP_PCM1_Slot1` (Marita/GSM downlink) |
| 6 | `ESourceMP_PCM2_Slot1` (Vincenne microphone) |
| 7 | `ESourceMP_PCM2_Slot0` (Bluetooth microphone) |
| 8 | `ESourceUplinkLoopback` |
| 9 | `ESourceNoise` |
| 10 | `ESourceAMR_NB2` (video conference) |

Sink definitions include `0 = none`, `1 = AMR_NB`, `2 = MP_PCM1_Slot1` (Marita/GSM),
`3 = MP_PCM2_Slot0` (Bluetooth), and `4 = UplinkLoopback`.

These numeric configuration values are **not** proven APBP message-7 arguments or FEV bit
numbers. In particular, `suzifev.h` uses different slot labels; see section 9.

### 3.2 Handset GSM call

The handset `call` row has only the Marita/APF entries and volume/hardware controls:

```text
handset_call.apf
uplink trim GDVAR 1718
downlink trim GDVAR 1717
dynamic range 26
rear/headphone amplifiers off
```

It has no PNX primary downlink/uplink selection. This is consistent with a modem-internal GSM
mic/earpiece call. An ordinary handset call is therefore not a good first PCM-duplex adoption
case. If its DSP trace shows no PCM activity, that would not disprove a separate VoIP path.

### 3.3 Farfield GSM call

The farfield `call` row explicitly selects:

```text
Primary AAT:              farfield_call.aat
Primary DACSelect:        1
Primary downlink SOURCE:  5 = Marita MP_PCM1 slot 1
Uplink SOURCE:            6 = Vincenne MP_PCM2 slot 1
Uplink sink:              2 = Marita MP_PCM1 slot 1
Uplink rate/AAT:          8000 / u_farfield.aat
Marita APF:               farfield_call.apf
Rear amplifier:           on
```

This aligns with a full-duplex GSM speakerphone graph:

```text
Marita PCM1 RX -> PNX voice/primary speaker path -> rear speaker
Vincenne PCM2 microphone -> PNX uplink -> Marita PCM1 TX
```

It is configuration-supported evidence, not a trace of that graph running.

### 3.4 Handset play and VoIP

Handset `play` uses `handset_play.aat`, `DACSelect=5`, and `handset_play.apf`. Handset `VoIP`
uses the same output selection with call-rate processing:

```text
Primary AAT:             handset_call.aat
Primary DACSelect:       5
Primary downlink SOURCE: key omitted
Uplink SOURCE:           6 = Vincenne MP_PCM2 slot 1
Uplink sink:             4 = uplink loopback
Uplink rate/AAT:         8000 / u_handset.aat
Marita APF:              handset_call.apf
Uplink trim GDVAR:       1718
Downlink trim GDVAR:     1717
Recording SOURCE:        8 = uplink loopback
Dynamic range:           26
```

`handset_call.aat` and `u_handset.aat` are in
`~/projects/se/private/10200B19/AATFiles/`; both specify 8 kHz. The uplink file contains
full-duplex/echo-processing parameters. These are SoC DSP AAT resources, not modem IFS APF
contents.

Key interpretation gaps:

1. What output does `DACSelect=5` select? The schematic rules out treating it as a direct PNX
   analogue earpiece pin.
2. Is ordinary ARM host playback the default downlink SOURCE when key `0x12` is absent? This is
   plausible but unproven.
3. Which PCM slot and DSP output functions connect that downlink to Vincenne and then to
   `BEARP/N`?
4. Does the active application actually choose the handset accessory for a given VoIP call?

Handset play is a useful downlink isolation experiment, but its success would not establish the
8 kHz voice path or full-duplex operation.

### 3.5 APF filename discrepancy

- Central Repository: `handset_call.apf`.
- `M3SAudioDevMgr.dll`: `/ifs/settings/acoustic/handsetcall.apf`.
- M600 resources: `handset_call.apf`.

Whether these are aliases, firmware-version differences, or separate fallback paths is unknown.
Do not silently substitute one for the other in a Linux profile-load request.

## 4. Symbian software paths

### 4.1 Existing raw-record path

```text
mictest.exe (CMdaAudioInputStream, 8 kHz PCM16)
  -> MMF / M3S audio framework
  -> M3SAudioDevMgr.dll
  -> OpaClient.dll proxies
  -> CAIF channel 22 over UART3
  -> modem IAudioDevice -> Vincenne/AB2010
  (in parallel: dspcontrolldd.ldd / dspextension.dll configure the PNX DSP)
```

Strings in `M3SAudioDevMgr.dll` include:

```text
POWER_ON  HIFI_ALOOP  RXPGA1  TXPGA1
/ifs/settings/acoustic/handheld.apf
/ifs/settings/acoustic/handsetcall.apf
/ifs/settings/acoustic/bt_call.apf
/ifs/settings/acoustic/bt.apf
/ifs/settings/acoustic/phf.apf
/ifs/settings/acoustic/ohf.apf
```

`startuphandler.aps` also references `handheld.apf`. Treat role guesses based only on names
(`phf` = portable handsfree, `ohf` = other handsfree, `bt*` = Bluetooth) as hypotheses unless
the Central Repository confirms the combination.

It also exposes `COpaCmd_LoadApf`, `COpaCmd_WriteApfParameter`,
`COpaCmd_SetVincenneHifiAloop`, `COpaCmd_SetVincennePower`, `COpaCmd_SetupMpPcm`,
`COpaCmd_OpenUplinkAudioChannel`, `COpaCmd_OpenDownlinkAudioChannel`, call-volume, trim, and
uplink/downlink-mute classes.

### 4.2 VoIP application path

`/media/illantalex/WorkData/projects/p1/z_unpacked/SemcVoIPAudioApi.dll` imports
`MediaClientAudioInputStream`, `MediaClientAudioStream`, `ETel`/`ETELMM`, and the SEMC telephony
API. It does **not** import `OpaClient.dll`.

In `CSemcVoIPAudioWrapper` start/init (file offsets refer to that DLL):

- `0x000444`: construct the input stream, stored at wrapper `+0x4c`;
- `0x000486`: construct the output stream, stored at `+0x50`;
- `0x000524`: open/configure the input stream;
- `0x000528..0x000532`: invoke output open/start;
- stop at `0x0005c6` can delete the two objects independently.

**Confirmed (binary):** capture and playback are opened in the same start sequence. This is
strong application-level full-duplex evidence. The media API and physical route are separate
layers: the M3S policy selects the accessory and acoustic profile. It is not evidence for a
special userspace-to-modem OPA tunnel.

## 5. OPA trace limitations and interface IDs

Traces:

- `~/projects/se/rom_dump/mic/opa_watch_mictest.txt`
- `~/projects/se/rom_dump/mic/opa_watch_recorder.txt`

`opawatch` prints a fixed 64 bytes after the method field, irrespective of the real argument
length. Request PDUs also remain in freed/reused heap and CAIF buffers
(`linux_handover/src/regprobe_app.cpp`). Therefore:

1. bytes after the computed method payload are residue, not additional arguments;
2. a header and a payload found in a reused buffer need not belong to the same operation;
3. `base` entries have no reliable temporal order; `F` marks a CAIF transmit buffer;
4. method 21's final fields are outside the captured window;
5. method 35 followed by `POWER_ON`/`HIFI_ALOOP` is not a combined method.

| IID | Interface |
|---|---|
| `7e23dfe6-7b7c-4610-bc46-9c3f1aaa5c3d` | `IAudioDevice` |
| `b509b5f7-e2f9-44a5-973b-2edb78f5bbb3` | `IAudioDeviceManager` |
| `70aad5d5-eadb-4cfe-bead-167a17f85d95` | `IAudioChannel` |
| `308edc8d-0dbc-444e-9d14-06fb963b7090` | `ICBAudioChannel` |
| `e37e7127-a299-4624-8b75-be3c8b25dd6c` | `ICBAudioDevice` |
| `0b1eb81c-997f-4c1a-bf51-1cfc17932923` | `IAudioPlayer` |

All method signatures in section 6 were established from the **P1i** binaries, not inferred
from M600 method numbers.

## 6. Confirmed P1i OPA method signatures

OPA packs arguments without alignment padding: `u32` = 4 bytes, `u16` = 2, `u8` = 1.

### 6.1 `IAudioDevice` method 21: acoustic-profile request

P1i `CIAudioDeviceE` vtable is at VA `0xF80EEB68`; method-21 slot is `0xF80A051F`, with the
method ID loaded at `0xF80A0552`. The proxy serializes:

```text
u32 interface/virtual-getter-derived value from argument 1
u16 argument 2
u32 argument 3
u32 path_character_count
u16 path[path_character_count]     // terminating NUL appended/count included
u8 argument 5
u32 argument 6
```

The observed request starts:

```text
18 a1 13 28  00 00  00 00 00 00  24 00 00 00  2f 00 69 00 ...
```

`0x24 = 36`, matching `/ifs/settings/acoustic/handheld.apf` including NUL. The other possible
filenames have different lengths. The complete observed request would be about **91 argument
bytes**, so the 64-byte watch missed the final `u8 + u32` and part of the path.

`COpaCmd_LoadApf` supports the profile-load interpretation. Do not replay this request yet:
its first value is object/interface-derived, the last five bytes are unseen, and Symbian's
profile/load ordering is not captured.

### 6.2 `IAudioDevice` method 22: named value

Method-22 slot is `0xF80A069D`; method ID is loaded at `0xF80A06D0`. The proxy layout is:

```text
u32 name_count
u16 name[name_count]
u32 value_count
u16 value[value_count]
u32 trailing_argument
```

The second descriptor writer is reached through `0xF809CDF8`; no extra NUL is forced after the
value. Observed setting requests have one value element and trailing word `1`.

| Request | Value | Argument bytes |
|---|---:|---:|
| `POWER_ON` | 0 or 1 | 32 |
| `HIFI_ALOOP` | 1 | 36 |
| `RXPGA1` | 4 or 7 in method-shaped trace data | 28 |
| `TXPGA1` | 0 in method-shaped trace data | 28 |

For example, this is the complete observed `HIFI_ALOOP=1` argument area:

```text
0b 00 00 00
48 00 49 00 46 00 49 00 5f 00 41 00 4c 00 4f 00 4f 00 50 00 00 00
01 00 00 00  01 00  01 00 00 00
```

`RXPGA1 = 7` appears in a valid method-22 layout in a CAIF-marked buffer
(`opa_watch_recorder.txt:134`), which strongly confirms that the second descriptor carries the
setting value. The recorded POWER_ON 0/1 requests are also valid method-22 layouts.

Caveats:

- `TXPGA1=0` occurs under a captured method-5 header and `RXPGA1=4` under method 15
  (`opa_watch_recorder.txt:131,133`). Their payload shape is useful, but those method IDs are
  not reliable because the buffers were reused.
- The meaning of the trailing `u32 = 1` is unknown.
- No valid range is established for `POWER_ON`, `TXPGA1`, or `RXPGA1` beyond the public APF
  labels and observed values.
- `rootfs/root/opa.sh` only takes scalar arguments, but they are enough: `u32:` for the counts
  and the trailing word and one `u16:` per character give the exact layout (verbose; a wrapper
  that spells the strings out is easier to check).

### 6.3 `IAudioDevice` method 34: `COpaCmd_SetupMpPcm`

Direct binary chain:

- `M3SAudioDevMgr.dll` dispatch at file offset `0x00d14c`, request wrapper at `0x00d78e`,
  operation at `0x00f6d4`, virtual call at `0x00f6f8`;
- `OpaClient.dll` secondary implementation at file offset `0x008ed0` (primary equivalent
  `0x008e2a`), with method ID `0x22` loaded at `0x008e9c`;
- serializers at `0x008e74`/`0x008e76` (four-byte) and `0x008eac`/`0x008eae` (one-byte).

Payload:

```text
u32 0
u8 mode
```

Total: **5 bytes**. The constructor initializes the mode field to zero; configuration can later
change it. The M3S wrapper sign-extends its low byte before the call, but the wire value is one
byte. The semantic name, valid values, and relationship to rate/framing/clocking are unknown.

### 6.4 `IAudioDevice` method 35: one byte, not a named setting

Method-35 slot is `0xF80A0BA9`, method ID is loaded at `0xF80A0BDA`, and at `0xF80A0BE4` the
proxy enters the one-byte scalar writer.

```text
u8 value                 // values 0 and 1 observed
```

Total: **1 byte**. The operation's semantic name remains unknown. Any setting name following it
in an `opawatch` dump is residue. This resolves the old "22 or 35?" question: they are distinct
operations, not proxy-side/stub-side encodings of the same named setting.

### 6.5 `IAudioChannel` method 19: open uplink/downlink

Both `COpaCmd_OpenUplinkAudioChannel` and `COpaCmd_OpenDownlinkAudioChannel` resolve to method
`0x13`, not to separate method numbers.

`OpaClient.dll` secondary implementation is file offset `0x0087f8`; primary equivalent is
`0x008710`. The M3S downlink main routine is at `0x00ea28` and uplink at `0x00ec70`.

Nine fields are serialized:

```text
u32 interface/helper-derived value
u16 0
u32 0
u8 direction_constant_1
u8 direction_constant_2
u8 operation_byte_6        // constructed default 0
u32 operation_word_7       // constructed default 1
u32 operation_word_8       // constructed default 4
u8 operation_byte_9        // constructed default 0
```

Total: **22 bytes**.

| Direction | Argument 4 | Argument 5 |
|---|---:|---:|
| Downlink | `0xff` | `0xfe` |
| Uplink | `0xfd` | `0xff` |

Completion/status arguments are not serialized. The response reader is initialized for two
32-bit fields. The public names/meanings of the direction bytes and most other fields are not
known, and the first argument depends on object/helper context. Consequently this is not yet a
standalone request template for `opa.sh`.

The two open operations have independent operation/state objects and set their respective
channel-state word on asynchronous completion. No application-side mutual-exclusion lock or
required downlink-before-uplink ordering was found. **Medium-confidence inference:** concurrent
channel lifetime is intended. **Not proven:** the modem accepts both opens concurrently; no
successful method-19 open pair is present in the current traces.

## 7. M600 modem/APF evidence and its limits

Primary M600 files:

- `/media/illantalex/WorkData/projects/p1/m600fw/CCPU_Signaling_SW_R9F011_prgCXC162037_R6A15_RED49.babe`
- `/media/illantalex/WorkData/projects/p1/m600fw/BT_SW_R3A_RED49.babe`

The P1i raw IIDs are also present in the M600 image (`IAudioChannel` at `0x5a0154`,
`IAudioDevice` at `0x5a017c`, `IAudioDeviceManager` at `0x5a01b8`). A different GUID beside a
`CStub_*` name is therefore not, on its own, evidence of an incompatible interface revision;
it may be a class/type ID. Nevertheless, P1i proxy analysis is authoritative for P1i requests.

The compact six-entry block beside `CStub_IAudioDevice_const.c` is **not** a usable OPA method
vtable. Other interfaces have the same six-entry shape and addresses point into shared
marshalling functions. Earlier tentative method mappings from that block and from the
`CAudioDevice_imp.c` lifecycle table should not be used.

### 7.1 Settings represented in firmware

The M600 CCPU string inventory includes `HIFI_ALOOP`, `POWER_ON`, `TXPGA1/2`, `RXPGA1/2`,
`MIC1_TXGAIN`, `AUXI1/2/3_TXGAIN`, `BEARP/N_GAIN`, `BEARP/N_INSEL`, `BEARP/N_RXSEL`, line/AUX
routing, `PCMJITTER`, `PCM_LSBVALID`, `PCMO_TRISTATE`, `PCM_SWAP`, `PCM_LOOP`, and `PCMDELAY`.
It also contains echo/noise-reduction and filter-data names and the source identifiers
`apf.c`, `ac_apfmngr.c`, `ac_vincenne2.c`, `CAudioDevice_imp.c`, `CAudioChannel_imp.c`, and
`r_auc_audioctl.c`.

`bps` registration strings define `MPPCM0` and `MPPCM1` driver instances. This demonstrates a
rich modem audio graph, not a public Linux VoIP abstraction.

### 7.2 APF bodies really are embedded in `BT_SW_R3A_RED49.babe`

The image contains a `DL_FS4.00` filesystem, filename records (including `handheld.apf`,
`handset_call.apf`, `handset_play.apf`, `phf_*_call.apf`, Bluetooth profiles, and others), and
actual APF bodies. Complete records observed have:

```text
41 50 46 00  01 03  0d be
"APF\0"      version payload size
Total record size = 8 + 0x0dbe = 0x0dc6 bytes
```

Examples of APF headers are at `0x828`, `0x10830`, `0x11630`, `0x12630`, `0x31040`, etc. The
`DL_FS4.00` block-chain-to-filename mapping has not been decoded, so a body must not be assigned
to `handset_call.apf` merely because it follows a filename table. The last signature at
`0x80060` is truncated by the end of the image and was excluded from field cross-checks.

### 7.3 Candidate APF field layout

A public SE APF template lists 17 initial feature bytes, filter data, 48-byte DRC blocks, 32
bytes of enhanced-echo data, 12 bytes of noise-reduction data, and 53 one-byte analogue/routing
fields. Applied to every complete APF record in this image, it gives plausible bounded values
(e.g. gains, `PCMDELAY=16`, receive selectors); one body has `HIFI_ALOOP=1`.

The candidate routing-field base is APF-relative `0x0aed`:

| Field | APF-relative offset |
|---|---:|
| `HIFI_ALOOP` | `0x0af2` |
| `MIC1_TXGAIN` | `0x0afa` |
| `PCMJITTER` | `0x0b03` |
| `PCM_LSBVALID` | `0x0b04` |
| `PCMO_TRISTATE` | `0x0b05` |
| `PCM_SWAP` | `0x0b06` |
| `PCM_LOOP` | `0x0b07` |
| `PCMDELAY` | `0x0b08` |
| `BEARP_RXSEL` | `0x0b0d` |
| `BEARN_RXSEL` | `0x0b0e` |
| `BEARP_INSEL` | `0x0b0f` |
| `BEARN_INSEL` | `0x0b10` |
| `BEARP_GAIN` | `0x0b1d` |
| `BEARN_GAIN` | `0x0b1e` |
| `POWER_ON` | `0x0b21` |

The 53 fields end at `0x0b22`; remaining record data was not decoded. This layout is
**well-supported by the external template and cross-record sanity checks**, but is not yet an
independently disassembled CCPU parser specification or a P1i APF ABI. Gain and route values are
M600 calibration examples and must not be copied into a P1i configuration. Numeric meanings of
`BEARP_*` selectors and PCM flags remain unknown.

No standalone extracted `.apf` files were found under the inspected P1 project roots.

## 8. Linux OPA/CAIF transport and safety

Existing working transport:

- CAIF over UART3 (`0x40080000`, 115200 8N1), using the modem state left by Symbian.
  A break on TX may put the modem to sleep; clearing it wakes the modem (CTS = GPI_05).
- Frame = little-endian `u16` length, payload, PPP FCS-16. OPA is on CAIF channel 22 (`0x16`),
  followed by segment flag and PSM PDU, split into at most 256-byte segments.
- Invoke words: `8, session, request id, stub address, 0, method`, followed by packed arguments.
- Reply: `9, status, request id, length, results`; status 0 = done, 4 = unknown session,
  2 = not a stub. Notifications use `[12][object id][length][method][arguments]`.
- Session/stub are captured from the current Symbian BServer into `D:\other\opa.txt` before
  handover. A stale stub from another boot is unsafe.
- Working examples: `IBatteryDevice`, `IVibratorDevice`, `ILedControlDevice`, and
  `IUsbChargingControl`; see `rootfs/root/opa.sh`, `p1ibat.c`, and `p1imodem.c`.

**Danger:** OPA invocation has no independent argument-length field. The modem consumes what
the method expects; malformed requests have previously hung it. Do not send guessed mode bytes,
borrow stale object-derived words, treat residue as arguments, or reuse stubs from another boot.
No new audio OPA call was made during this investigation.

Method 22 is now a fully understood wire layout and permits an exact descriptor implementation,
but this does not establish safe ordering (`LoadApf` versus `POWER_ON` versus `HIFI_ALOOP`) or
the trailing word's semantics. Method 19 still lacks its object context and lifecycle; method
34 lacks mode semantics; method 35 lacks even an operation name.

The M600 PSM type-8 handler at `0x20303bb6` was used for transport analysis. P1i's own modem
packages remain encrypted (`CrYpTv12`).

## 9. PNX4008/DSP transport: capability versus recipe

See `NOTES-dsp.md`, `linux/sound/arm/pnx4008-dsp.c`, and
`~/projects/se/private/102030fe/suzifev.h` for the underlying maps.

### 9.1 Existing raw-capture baseline

**Confirmed (trace/report), previously obtained:**

- message 31 with input-gain block at shared `+0x83c`:
  `0, 0x5f1, 0x3fff4000, 0x7fff`;
- message 8 `(0, 2)`;
- codec writes `0x400e8048..5c` = `3, 1, 0x80, 0x1c0000, 0x1000, 0`, and
  `0x400e807c = 0x0b0f0600`;
- message 83 `(0x2e00, 0x100)`;
- FEV `0020 0800 6400 0000 0000 0000`;
- samples at shared `+0x2e00`, 40-sample halves, 8 kHz mono, DSP->ARM semaphore 6
  (about 200 notifications/s in the working inherited state);
- `arecord -D hw:0,0 -f S16_LE -r 8000 -c 1` works after a `micstream.txt` handover with
  Symbian's capture and modem loop still active.

Without Symbian's loop the input is silent (reported RMS about 1). On an inherited FM-state DSP,
capture delivered only about 36 halves/s; after Linux standby/resume it did not start.

**Tested, not the cause (2026-12-13):** message 7 `0x0408` (slot 2 = line in) sent by hand
before the capture start did not make the capture start on a resumed DSP, and the driver's PCM
source setup (`pnx4008_dsp_set_source`) already sends it on every wake-up. The capture-start
problem after standby remains open; it is independent of the modem `HIFI_ALOOP` dependency.

### 9.2 FEV combinations that exist

FEV definitions include:

- H0 `0x0020`: `ARM_PCM1_uplink`;
- H1 `0x0100`: `ARM_PCM1` playback;
- H1 `0x0200`: `ARM_PCM2` playback;
- H1 `0x1000`: `MP_PCM1_Downlink`;
- H1 `0x2000`/`0x4000`: named `MP_PCM2_Slot0`/`Slot2` in `suzifev.h`;
- H1 `0x8000`: `MP_PCM_uplink`.

Rows 186-189 explicitly combine Vincenne-to-Marita uplink with `MPPCM1_Rx` voice playback. For
example, the primary-path row is:

```text
0000 B000 0280 4F88 13CC 01E0
```

This supports a simultaneous PCM1 RX/Vincenne/PCM1 TX architecture. It does not prove that the
source is the built-in microphone in a handset route, that primary speaker means earpiece, or
that Linux supplies/consumes samples through shared SRAM.

The Central Repository separately says `MP_PCM2_Slot1` for Vincenne. Do not equate its slot
number with the FEV bit label or with message-7 arguments without a trace.

No table row was found for the complete handset-VoIP combination of host playback, Vincenne
microphone input, and ARM uplink capture. **Do not OR standalone rows together.** Honour the
complete six-word vector and `fev_ignore_bits`, `fev_dsp_modifiable_bits`, and
`fev_host_exclusive_bits`; other fields change as well.

### 9.3 ARM streaming and DSP-internal bridges

Known ARM streaming is through directly mapped shared SRAM and APBP semaphores. Ordinary ARM
playback uses shared `+0x1000` and semaphore 2; raw analogue capture uses `+0x2e00` and
semaphore 6, so those two buffers do not themselves collide.

The inspected PNX4008-specific code provides no documented ARM-visible PCM1/PCM2 FIFO, direct
PCM DMA binding, or Linux driver for direct PCM streaming. APBP registers are at `0x400c0000`,
generic audio/clock control at `0x400e8000`; no separate PCM register specification was found.
**Unknown:** whether silicon permits direct ARM PCM streaming. **Confirmed:** only the
DSP-mediated route is implemented and understood in current Linux.

Some FEV rows describe a hostless `MP_PCM2 -> uplink -> MP_PCM1 TX` path. FM operation is an
implemented analogue example of configuring a DSP path and then requiring no ARM sample feed.
Such a DSP-internal bridge must not be confused with VoIP, where Linux needs to inject and
consume samples. The voice ARM buffer/semaphore ABI, if any, remains unknown.

## 10. Current ALSA/tool limitations relevant to voice

Source: `linux/sound/arm/pnx4008-dsp.c` in the inspected tree.

1. **Explicit exclusion:** playback rejects open while `capture_live` is set (about lines
   498-510); capture rejects open during playback (about lines 1258-1269). This is a current
   software constraint, not proof of half-duplex hardware.
2. **Whole-state rewrites:** normal PCM source setup replaces FEV H1; raw capture replaces the
   complete FEV with `0020 0800 6400 0000 0000 0000`. Route helpers also clear H0/H4/H5 and
   transition H2/H3. These operations can destroy an adopted PCM/voice mode even when buffers
   are distinct.
3. **Slot uncertainty:** normal playback sends slot type/path messages and capture sends other
   slot-path values. Their exact interaction with an active PCM1/PCM2 voice topology is unknown.
4. **Semaphores:** the polling loop acknowledges every pending SEM bit, then handles only the
   known playback/capture cases. An unknown voice semaphore could be discarded.
5. **Standby/probe:** standby clears outputs/FEV/clocks; wake-up installs ordinary PCM setup.
   Probe can clear area-0 playback halves, classify the inherited state, and run idle setup.
   The present driver is therefore unsafe for passive adoption of an unknown active voice mode.
6. **Capture close:** Linux-started capture sets `capture_live` after setup and the first
   semaphore 6; probe can inherit it. Capture close clears `dsp->capture` and removes QoS but
   does not clear `capture_live`, `cap_running`, semaphore 6, or capture FEV and sends no
   capture-stop message. `cap_running` is cleared by trigger STOP/PAUSE/SUSPEND. There is no
   runtime `capture_live` reset, and it continues to inhibit standby after close.
7. **Tool ownership:** current `dsptool.c` has improved reply-status checking, stalled-playback
   failure, bounds checks, read-only semaphore watching by default, and narrower semaphore/PMASK
   preservation than the baseline described in the first `NOTES-dsp.md` draft. It still has no
   locking/coordination with ALSA and its FEV command can write arbitrary vectors. Only one DSP
   owner should be active, and status 0 must never be treated as audible proof.
8. **Current driver changes:** resume-first work in `pnx4008-dsp.c` must not be described as a
   validated voice or cold-start solution.

## 11. Answered questions versus remaining gaps

| Topic | Established | Still missing |
|---|---|---|
| Named setting API | Method 22 and exact packed layout/lengths | trailing-word meaning, ordering, gain ranges, dynamic replies |
| Method 35 | Separate one-byte method; following names are residue | operation name and semantics |
| Profile loading | Method 21 structure and path interpretation | last five captured bytes, object-derived first argument, full ordering |
| MP-PCM setup | Method 34, `u32 0 + u8 mode` | valid modes and actual clock/rate/frame/slot meaning |
| Channel open | Method 19 and direction-specific argument layout | first helper value, replies/notifications, concurrency on server, close sequence |
| Analogue mic | Symbian-inherited HIFI_ALOOP route works | clean Linux initialization and capture start after cold/standby states |
| Handset VoIP mic | Central Repository selects Vincenne PCM2 slot 1, uplink loopback, recording source 8 | runtime messages/FEV, buffer/semaphore ABI, actual active route |
| Earpiece downlink | Handset play/VoIP use `DACSelect=5`; no analogue SoC route is visible | DAC enum, default source, physical PCM output and Vincenne `BEARP` selection |
| Full-duplex streams | VoIP wrapper opens input and output together | proof of continuous valid samples at mic and earpiece on Linux |
| APF | M600 bodies and coherent candidate layout; route fields identified | body-to-name mapping, parser confirmation, P1i contents and selector semantics |
| PCM hardware | PCM1/Marita and PCM2/Vincenne wiring, shared clock/sync | master, rate, width, alignment, edges, slot timing, direct-ARM capability |

## 12. Validation plan

### 12.1 Evidence to collect before writing experimental voice state

1. Extend or supplement `opawatch` so the full method-21 request (at least 91 argument bytes)
   and complete method-19 replies/notifications are captured. Do not infer missing bytes from
   buffer residue.
2. Trace handset **play** through start, active output, route change, and stop. Capture APBP
   messages/replies, all six FEV words, slot state, PMASK/SEM/PSEM, clock/audio registers, and
   relevant shared memory. This isolates the earpiece downlink better than a GSM call.
3. Trace handset **VoIP** with the input/output streams active simultaneously. Confirm the
   selected accessory and record setup, steady duplex, each direction's mute/restart if
   available, and teardown.
4. Trace a farfield GSM call as the PCM1 positive control. Compare it with a handset GSM call;
   do not require the latter to involve PNX if the configuration says it is modem-internal.
5. Existing regprobe triggers are separate: `opawatch.txt` captures OPA for 90 s and wins over
   `dsptrace.txt`; `dsptrace.txt` captures DSP state for 180 s. Use separate runs or enhance the
   instrumentation if synchronized captures are needed.

### 12.2 Independent analogue microphone A/B test

Keep this experiment separate from PCM voice adoption:

1. Start from a documented retained Symbian profile or first recover the complete profile-load
   sequence; do not use a truncated method-21 request.
2. Implement method 22 descriptor encoding exactly, with current-session stub validation and
   reply logging. Do not invoke method 35 for `HIFI_ALOOP`.
3. Establish `POWER_ON`/`HIFI_ALOOP` ordering from a fresh ordered trace where possible.
4. With the modem route set, verify sample cadence and speech content of the DSP capture, not
   merely a status-0 reply (message 7 `0x0408` was already ruled out, see 9.1).
5. Restore through a controlled documented path. A semaphore or nonempty buffer alone is not
   success.

### 12.3 Adopt and validate the digital directions

1. Keep the current ALSA driver unbound for initial passive adoption so probe cannot clear or
   reclassify the state. Disable standby and all competing `aplay`/`arecord`/`dsptool` owners.
2. Initially observe without acknowledging unknown SEM bits, changing PMASK, resetting modules,
   loading firmware, or restoring stale descriptor ranges.
3. **Downlink first:** adopt/restart the observed handset-play state with uplink silent. Verify a
   known pattern at the ARM/DSP boundary and audible output at the earpiece. Then establish the
   8 kHz call downlink separately.
4. **Uplink second:** retain the known downlink baseline and enable the observed Vincenne PCM2 /
   uplink-loopback state. Verify meaningful recorded speech and stream cadence.
5. **Combined:** use only the observed combined VoIP transition. Prove downlink continues when
   uplink starts/stops, uplink continues when downlink is muted/restarted, and both carry valid
   content for a sustained interval.
6. Progress from adopted active state -> observed stop/restart -> retained Symbian idle ->
   Linux-restarted DSP -> standby/resume -> cold boot. Cold-start calibration and module loading
   are separate requirements; `dspcold.sh` is not a validated voice baseline.
7. Prefer controlled full DSP/phone restart after a failed experiment over blind restoration of
   stale live state.

### 12.4 End-to-end success matrix

| Capability | Minimum acceptance evidence | What does not count |
|---|---|---|
| Analogue mic | sustained 8 kHz capture with intelligible new speech after Linux setup | semaphore 6, nonzero noise, status 0 |
| Earpiece downlink | known playback content heard at `BEARP/N`, with the expected route | ordinary rear-speaker playback or request success alone |
| VoIP uplink | Vincenne-sourced speech recorded through the observed loopback path | inherited `HIFI_ALOOP` samples mislabeled as PCM2 |
| Full duplex | simultaneous valid playback and capture, each surviving the other's start/mute/stop transitions | two sequential one-direction tests or presence of two FEV bits |
| Lifecycle | repeated open/close, no stale `capture_live`, no unknown SEM loss, no route corruption | one successful inherited session |
| Resume/cold start | route and calibration restored, sustained duplex after the transition | successful ordinary PCM playback resume |

## 12.5 Test 2026-12-14: method 22 alone from Linux

Setup: phone in Linux (#192) after a handover without FM or `micstream`; DSP Audio Source FM
(line in -> DSP -> rear speaker), tuner off, volume 40. The path was checked first: the tuner
switched on gave audible hiss. Requests built with `rootfs/root/opa-setting.sh` (method-22
layout of 6.2, byte-identical to the trace's `HIFI_ALOOP=1`), one object at a time
(`opa.txt` lists four `IAudioDevice` objects: `807d4154`, `807dd2dc`, `807ef3cc`,
`807f786c`, each with its own session and stub).

- `HIFI_ALOOP=1` on each of the four: reply `9`, status 0, result 0 every time. Nothing
  audible from the microphone.
- `POWER_ON=1` then `HIFI_ALOOP=1` on each of the four: all status 0, nothing audible.
- A faint hiss at volume 40 stayed the same with the loop set or cleared: line-in noise, not
  the loop.
- Restored: `HIFI_ALOOP=0` and `POWER_ON=0` on all four (status 0). `POWER_ON=0` on
  `807d4154` was followed after about 2 s by a modem notification `[12][object 4][12][method
  8]...`, the only unsolicited message in the test.
- The modem stayed healthy throughout.

Conclusion: method 22 is accepted on every object but has no audible effect on its own. The
setting probably needs the session context Symbian builds around it: the profile load
(method 21, not replayable until its last bytes are captured), the one-byte method 35, PCM
setup (method 34) or an open audio channel (`IAudioChannel` method 19). Next evidence needed:
an ordered, complete trace of Symbian's raw recording (12.1 item 1), with the request
header's session/stub so the object is known.

## 12.6 Trace 2026-12-14 (`rom_dump/mic/opa_watch_mictest3.txt`) and the codec input

regprobe's watch now logs 128 argument bytes and each request's session and stub. `mictest`
again ran during the watch's first pass, so its requests are "base" (order unknown), but
complete:

- **Method 21** (object session `6a501dc0`): `a1 18a11328, u16 0, u32 0, count 36,
  "/ifs/settings/acoustic/handheld.apf\0", u8 0, u32 0x2710`. The same request id
  (`6a502568`) as in the first trace from another boot: a load at Symbian start-up, not one
  done for the recording. `handheld.apf` is loaded when Linux takes over.
- **Method 22** on object session `6a5071c0`, stub `28148ae8`: `POWER_ON = 0`, trailing 1 (the
  state after the recording; the `HIFI_ALOOP` request used the same heap cell and request id).
  In the previous boot's `opa.txt` the object with the matching session was the second one.
- **Method 35** `u8 0` on a third object (session `6a502ca8`); method 36 on the settings object.

The 12.5 test listened through the wrong codec input: Audio Source FM sets `0x400e807c` to
`0x010f0100` (the FM tuner), while Symbian's capture uses `0x0b0f0600` (the modem's line). So
12.5 says nothing about whether method 22 worked. Next: repeat it with the codec input at
`0x0b0f0600` after selecting FM.

## 12.7 Test 2026-12-14: the microphone loop set from Linux works

Handover without FM or `micstream` (DSP restarted by Linux at probe). `opa.txt`'s second
`IAudioDevice` object (`807ebedc`, session `6a5071c0`, stub `28148ae8`) is the one in the
trace. Steps:

1. Tuner off; Audio Source FM (line in -> DSP -> rear speaker), route Speaker, volume 40.
2. Codec input `0x400e807c` from FM's `0x010f0100` to the modem line's `0x0b0f0600`.
3. `opa-setting.sh POWER_ON 1`, then `opa-setting.sh HIFI_ALOOP 1` on that object: status 0.

Result: **the voice from the built-in microphone is heard from the speaker.** Linux switched
the modem's microphone loop itself, without Symbian or `micstream.txt`. So 12.5 failed only
because of the codec input, and two method-22 requests on the right object are all it takes.

The sound is distorted ("robotic"). Not the cause: acoustic feedback (same at volume 12),
codec register `0x54` (`0x1c0a0a` in the FM path, `0x1c0000` in Symbian's capture: no change),
line-in acquisition at 8 kHz (message 80 `(0, 1)`: no change). Open: the FM monitor path
(message 80 line in, stereo, 48 kHz) versus the modem's differential line on `LINE_P_L` /
`LINE_N_R`, or the modem's gains (`TXPGA1`/`RXPGA1`, not set here). A recording (DSP raw
capture, message 83, which gave clean speech after `micstream`) would show which; it does not
start on a DSP Linux restarted or resumed yet (9.1).

Through the headphones (route Headphones, volume 20, USB unplugged) the voice sounds the
same, robotic: neither the output nor acoustic feedback is the cause; the distortion is in the
signal the modem delivers or in how the codec samples it. One hypothesis links it to 9.1: on
Symbian's FM-state DSP the raw capture delivered about 36 halves/s (about 1440 samples/s)
instead of 200, as if the codec sampled the modem's line much too slowly outside Symbian's
recording set-up; a monitor at that rate sounds robotic. The audio block's `0x28`/`0x40` are
wrapping buffer positions, not sample counters, so they do not tell the rate. A raw capture
with the loop set from Linux (FM handover, where the capture runs) would show both the rate
and the waveform.

Restored afterwards: `HIFI_ALOOP 0`, `POWER_ON 0` (status 0), Audio Source PCM, codec input
`0x010f0100`.

## 12.8 Test 2026-12-14: recording the loop on Symbian's FM-state DSP

FM handover (radio playing, `nostream.txt`), IAudioDevice object with Symbian's session
(`6a5071c0`; second in `opa.txt` again, stub differs per boot). Script (scratchpad
`looprec.sh`): Symbian's raw capture start (message 83, codec input `0x0b0f0600`), 3 s with
the loop off, `POWER_ON 1` + `HIFI_ALOOP 1` (status 0), 8 s while speaking.

- The capture ran at 33-36 halves/s, rms 1 in both parts; the samples are almost all 0
  (range -10..+6). In this state message 83's capture does not sample the codec input at
  all: it cannot record the loop, and the 36 halves/s seen before (9.1) is not a slow sample
  clock but a capture that is not fed.
- Silent meanwhile: the capture's FEV replaces the route's, so nothing reaches an output.
- Afterwards, the driver's FM monitor path (PCM -> FM, Speaker, volume 12, codec input
  `0x0b0f0600`, loop on): a faint constant distorted sound that does not follow the voice,
  unlike 12.7. The capture started before (message 83, slot path `(0, 2)`) was probably
  still holding the input; the FEV restore does not stop it.

So the robotic voice of 12.7 can only be recorded from outside for now (another device at the
speaker), on a handover where Linux restarts the DSP and no capture is started first.

## 12.9 Tests 2026-12-14: what the loop needs, and why it sounds robotic

**It needs Symbian's recording set-up from earlier in the same modem session.** Two more
handovers without FM (DSP restarted by Linux), the same monitor path and requests:

- Without anything before the handover: no microphone, on any of the four objects (all
  `POWER_ON 1` + `HIFI_ALOOP 1`, status 0). `POWER_ON 0` on the second object again
  triggered the modem notification `[12][object 4][12][method 8]`.
- With `mictest.exe` run in Symbian before the handover: the voice is back (robotic), on the
  second object (session `6a5071c8` that boot; the first success, 12.7, also followed a
  `mictest` run, during the regprobe trace).

So Symbian's raw recording leaves set-up in the modem that `POWER_ON`/`HIFI_ALOOP` rely on;
at its end Symbian only switches `POWER_ON` off. Candidates: method 34 (`SetupMpPcm`), method
35, `TXPGA1`/`RXPGA1`, `IAudioChannel` method 19 opens, a profile load. These are the
requests Linux still has to learn, and what to look for in the modem firmware.

(See 12.47: the 8 kHz stage below is most likely the codec's line input, clocked at 8 kHz by the value
`0x0b0f0600` of `0x400e807c`, not the modem.)

**The robotic sound is an 8 kHz signal without reconstruction filtering.** A recording of the
speaker made with another device (`rom_dump/mic/rec/`, 5.8 s silent, 17.7 s talking; decoded
`rec1.wav`, `rec2.wav`):

- The voice's pitch varies naturally (84-123 Hz): not a fixed chop.
- The 0-4 kHz spectrum is mirrored around 8 kHz and 16 kHz (shape correlation 0.74 with
  `8 kHz + f`, 0.68 with `16 kHz - f`, control 0.27), with a notch at 3.9-4.1 kHz and
  substantial energy at 4-8 kHz: images of 8 kHz sampling.
- The FM radio sounds clean through the same DSP path, so the 8 kHz stage is most likely the
  modem's loop itself (the analog chip's voice-band converter). The faint distorted sound
  with no voice is that converter's noise.
- For 8 kHz recording and calls this does not matter: the DSP's 8 kHz capture removes the
  images (the `micstream` recordings through this loop sounded clean).

The silent recording's 10 ms envelope period is room-level (rms 0.0002), probably mains hum.

## 12.10 Trace 2026-12-14 22:05: the recording's requests in order

regprobe with a 180 s watch (linux_handover `ab77c4e`), `mictest.exe` started about 75 s in:
its requests are timed (`rom_dump/mic/opa_watch_mictest4.txt`). Settings object: session
`6a5071c0`, stub `281ae6f8` (the second `IAudioDevice` in `opa.txt`). All requests reuse one
heap cell (request id `6a5076f0`) and a watch round takes 119 ms, so requests sent in quick
succession overwrite each other (`POWER_ON = 1` was lost that way).

| ms | Request |
|---:|---|
| 17615 | method 21 on the settings object: `a1 0x281398e8, u16 0, u32 0, count 43, "/ifs/settings/acoustic/farfield_hq_rec.apf\0", u8 0, u32 0` |
| 17615 | method 22 `TXPGA1 = 4` |
| 17872 | method 22 `HIFI_ALOOP = 1`; method 35 `u8 0` on the third object (session `6a502ca8`) |
| 28094 | method 22 `HIFI_ALOOP = 0`, then `POWER_ON = 0` |

So the recording loads its own acoustic profile, `farfield_hq_rec.apf`, and leaves it loaded:
the set-up that 12.9's `POWER_ON`/`HIFI_ALOOP` relied on. The start-up load
(`handheld.apf`, object 1, `a1 0x2813a118`, `u32 0x2710`) had the same request id and `a1` in
two boots: these `a1` values are modem-side objects created early at boot, at fixed
addresses (inference; `0x281398e8` lies below `0x2813a118`, so it probably exists without a
recording too).

## 12.11 Test 2026-12-14 22:20: the microphone loop from Linux alone

Cold reboot, handover without FM, `micstream` or any recording (DSP restarted by Linux).
Settings object: the second `IAudioDevice` in `opa.txt` (`807dd2e4`, session `6a5071c8`).
Monitor path as in 12.7 (Audio Source FM, Speaker, volume 40, codec input `0x0b0f0600`).

1. Control: `POWER_ON 1`, `HIFI_ALOOP 1` (status 0): silent.
2. `HIFI_ALOOP 0`, `POWER_ON 0`, then in Symbian's order:
   `opa-profile.sh 0x281398e8 /ifs/settings/acoustic/farfield_hq_rec.apf` (method 21,
   byte-identical to the trace's 105 bytes; status 0, reply after 170 ms),
   `POWER_ON 1`, `TXPGA1 4`, `HIFI_ALOOP 1` (all status 0).

Result: **the microphone is heard**, robotic as in 12.9 (8 kHz imaging, harmless for an 8 kHz
recording). The modem stayed healthy. So the `a1` value `0x281398e8` from another boot's
trace is valid after a cold boot too: a fixed modem-side object, as inferred in 12.10.

**Do not reuse this `a1`:** it differs between boots and another boot's value hung the modem
(12.17). `mic-loop.sh on` sends this sequence with the boot's own value (12.24).

Linux's sequence for the microphone loop (on the settings object, `OBJ=<opa.txt address>`):

```text
opa-profile.sh 0x281398e8 /ifs/settings/acoustic/farfield_hq_rec.apf
opa-setting.sh POWER_ON 1
opa-setting.sh TXPGA1 4
opa-setting.sh HIFI_ALOOP 1
# off: opa-setting.sh HIFI_ALOOP 0; opa-setting.sh POWER_ON 0 (the profile stays loaded)
```

plus the codec input `0x400e807c = 0x0b0f0600` on the SoC side. Still missing for recording
from Linux: a DSP raw capture that starts on a DSP Linux restarted or resumed (9.1).

## 12.12 Test 2026-12-14 22:30: DSP capture with the modem loop set from Linux

Same boot as 12.11 (Linux-restarted DSP, `farfield_hq_rec.apf` loaded), modem loop on
(`POWER_ON 1`, `TXPGA1 4`, `HIFI_ALOOP 1`):

- `arecord -D hw:0,0 -f S16_LE -r 8000 -c 1`: the capture now **starts** on a DSP Linux
  restarted (before, without the modem set up, the open failed: no semaphore 6 within 100 ms).
  But semaphore 6 comes only about 35 times a second (not 200) and every sample is 0; the
  buffer at `+0x2e00` stays 0. The same as on Symbian's FM-state DSP (12.8).
- Not changed by: message 80 `(0, 1)` (line in at 8 kHz); method 35 `u8 1` on the third or on
  the settings object (the voice-recorder trace has 35 going 0 -> 1 -> 0 and method 34 mode 0).
- The audio block `0x400e8000-0x5c`, the PLLs/clocks (`0x60-0x6c`) and the codec input
  (`0x7c`) match Symbian's state during its capture, except `0x3c` (the speaker route's
  output mute) and `0x54` (`0x1c0a0a`; its low bytes come back after writing `0x1c0000`).

So semaphore 6's pace and data need something neither side has yet: a DSP-internal state from
Symbian (its DSP is never reset), or a modem PCM mode (method 34, values unknown) that clocks
the input. Next test to tell them apart: a `micstream` handover (Symbian's capture running at
200 per second with speech), then switch the modem loop off from Linux (`HIFI_ALOOP 0`,
`POWER_ON 0`): if the pace drops to about 35 per second, it comes from the modem side; if it
stays at 200 with silence, the missing piece is inside the DSP.

## 12.13 Test 2026-12-15: the capture's pace comes from the modem

`micstream.txt` handover (Symbian's capture running, `PMASK bfbc`), then from Linux on the
settings object, 3 s of `miccap` per step (scratchpad `loopoff.sh`):

| Step | Halves per second |
|---|---|
| as Symbian left it | 201, 200, 200 |
| `HIFI_ALOOP 0` | 199, 200, 200 |
| `POWER_ON 0` too | 196, 177, 59 |
| `POWER_ON 1`, `TXPGA1 4`, `HIFI_ALOOP 1` again | 199, 200, 66 |

So semaphore 6's 200 per second depends on the analog chip's `POWER_ON` (the modem side
clocks the capture input). `POWER_ON` alone is not enough: on Linux's own DSP (12.12) it ran
at 35 per second with `POWER_ON 1`; Symbian's input stream sets up something more, most
likely the uplink audio channel (`IAudioChannel` method 19).

Unlike on 2026-12-13, every sample was 0 here, in all four steps: the DSP writes zeros into
`+0x2e00` at full pace (nothing in the shared buffer changed within a second), with the codec
input, FEV and mixer as in Symbian's capture. A `mictest` run in Symbian right after
(`rom_dump/mic/mic5.raw`) has speech, so the modem was not changed by the experiments. Open;
one difference: the 2026-12-13 reads came right after the handover, this one about 90 s
later (does the modem end Symbian's recording session once Symbian stops talking to it?).

## 12.14 Trace 2026-12-18: no audio channel; the recording's modem requests are complete

regprobe's watch now also logs requests to objects made during it, and lists such objects at
its end (linux_handover `daff43d`). `mictest` under the 180 s watch
(`rom_dump/mic/opa_watch_mictest5.txt`): no unknown requests and no new objects (174 proxies
before and after); BServer has no `IAudioChannel` object at all (`IAudioDeviceManager` x4,
`IAudioPlayer` x1). So the recording opens no audio channel; its modem requests, all on the
settings object, are:

- start: method 21 `farfield_hq_rec.apf` (`a1 0x28139a38` this boot, `0x281398e8` in 12.10:
  not fixed, and 12.11 worked with the other value, so the modem does not depend on it),
  `RXPGA1 = 3` (12.10 had `TXPGA1 = 4` at this point; both are probably set), `POWER_ON = 1`
  (overwritten in the trace), `HIFI_ALOOP = 1`; method 35 `u8 0` on the third object;
- end: `HIFI_ALOOP = 0`, `POWER_ON = 0`.

Requests with request id 0 (methods 109, 32, 36, 30, 5) are other structures in reused
memory. With the modem side replicated (12.11/12.12, `RXPGA1` aside), the remaining
difference for the capture's pace is on the DSP side: Linux's capture failed on DSPs the
driver had restarted at probe (Symbian had left them in standby); the restart loses
Symbian's boot-time DSP set-up. Next test: a normal handover (DSP adopted, only resumed after
standby by patch 0092), modem set up from Linux, then `arecord`.

## 12.15 Test 2026-12-18: the capture on Symbian's adopted DSP

Normal handover (`nostream`/`micstream` renamed `.off`): the driver adopted Symbian's audio
stream, so the DSP was never reset; after its standby the capture open woke it with the
resume (patch 0092, no warning). Modem set up from Linux on the settings object
(`farfield_hq_rec.apf`, `POWER_ON 1`, `TXPGA1 4`, `RXPGA1 3`, `HIFI_ALOOP 1`, all status 0).

- `arecord`: "the DSP does not capture" (no semaphore 6 within 100 ms), three times: right
  after the wake-up, again with the DSP awake, and after Audio Source FM -> PCM (line in
  started).

So the restart is not what stops the capture: on this never-reset DSP it does not start at
all, while on the restarted DSP of 12.12 it ran at 35 per second. What 12.12 and the
2026-12-14 boot (capture started once, zeros) had in common is still open. Open questions
for the DSP: what Symbian's capture needs that a fresh capture start by Linux lacks; whether
a repeated message 83 (capture already started once) fails differently.

## 12.16 DSP trace 2026-12-21: Symbian's recording sends one more message, 1 (0, 0)

regprobe's DSP trace now polls the host port in regprobe.ldd (1 ms bursts, every change with
its time) and walks `dspextension`'s message queue (linux_handover `8064073`; the semaphore
values fixed in `819953c`). `mictest` under it (`rom_dump/mic/dsptrace_host_mictest6.txt`):

| ms | message |
|---:|---|
| 6741 | 3 (2), resume |
| 7225 | 31 (7, 0x83c); PMASK bfbc |
| 7236 | 8 (0, 2) |
| 7238 | 83 (0x2e00, 0x100) |
| 7240 | 6 (FEV) |
| 9742 | **1 (0, 0)** |
| 17276-17473 | 70 (0, 1), 6, 3 (1) |

No message was seen waiting in the queue (each one sent at once and answered within 1 ms),
and none between these. So Symbian's raw recording is exactly our capture start plus message
1 (0, 0), about 2.5 s after the FEV (also in both older traces: 11723 ms and 8933 ms). Linux
never sends message 1 (initialization/reset-related in the firmware's registry). The capture
semaphores cannot be seen from outside (with PMASK bfbc Symbian's interrupt clears them within
microseconds). Next test: Linux's capture start, then message 1 (0, 0), on a DSP where the
capture starts (12.12: restarted at probe), with the modem set up from Linux.

## 12.17 Test 2026-12-21: message 1 is a query; a replayed profile load hung the modem

Handover with `nostream.txt` (DSP restarted at probe), scratchpad `msg1test.sh`:

- DSP message 1 `(0, 0)` replies `REP0 0001 REP1 9015 REP2 0838`: it returns data (a version
  or status), so it is a query Symbian makes during a recording, not a capture start. Our
  capture start gave no semaphore 6 at all, before or after it.
- **The modem hung.** Method 21 with `a1 0x28139a38` (from another boot's trace,
  `farfield_hq_rec.apf`) was answered, `POWER_ON 1` after an unusual 1.4 s, and from then on
  nothing: no reply to `TXPGA1`, `RXPGA1`, `HIFI_ALOOP`, to the battery record
  (`IBatteryDevice` 7) or to CAIF control's enumerate (`00 03 01`). Neither `0x28139a38` nor
  `0x281398e8` is a stub in this boot's `opa.txt`, but both lie among the modem's stub
  objects: `a1` is most likely a modem-side object made at run time, at an address that
  differs between boots. 12.11 working with another boot's value was luck. **Do not replay
  `a1` from another boot**; the profile load needs this boot's value (from a trace in the
  same modem session, or found in the modem's data).

## 12.18 Comparison 2026-12-21: our capture start leaves the DSP's stream status on playback

Snapshots (scratchpad `snap.sh`: host port, audio block, the shared buffer twice 1 s apart,
`miccap`) of Linux's capture start on a DSP the driver restarted (no modem requests) and of
Symbian's running capture after a `micstream` handover (89 s after boot):

- Symbian's capture: 200 halves/s but rms 0 again; nothing in the whole shared buffer changes
  within a second, in either state (the DSP writes zeros at `+0x2e00`).
- Audio block: only `0x3c` (speaker route mute) and `0x54` (low bytes) differ, as in 12.12.
- **The DSP's status block at `+0x440`** (halfwords): ours `0001 0000 0000 0064 0000 0001 ...`
  followed by values of the PCM playback stream the driver sets up at boot (`005c 0060 1cc0
  0e60 0e60`); Symbian's `0100 0000 0000 008a 0000 ...` with those zero and a second block at
  `+0x480`: `0001 0000 0000 008a 0000 2b20 0000 008a 0000 2b20`. Symbian's trace shows `+0x440`
  going from `0001` to `0100` when its capture starts; ours stays `0001`.

Hypothesis: halfword 0 marks the active stream (bit 0 playback in area 0, bit 8 the capture in
area 4), and the DSP does not activate the capture while our PCM playback stream is active.
Test (scratchpad `cap2.sh`): stop the PCM stream (message 70 `(0, 1)`, empty FEV) before the
capture start.

## 12.19 Test 2026-12-24: PCM stream stopped, semaphores acknowledged (inconclusive)

**Correction:** the modem's `POWER_ON` was off in this test (and in 12.18's snapshot of our
capture start), and the capture's pace depends on it (12.13). So it does not show that neither
blocks the capture; 12.20 rules both out with the modem on.

Handover with `nostream.txt` (DSP restarted at probe), scratchpad `cap2.sh`/`cap3.sh`; status
word `+0x440` halfword 0 and `+0x446` read after each step:

- after the driver's wake-up: `0001`, `0009`; SEM `0006` (semaphores 1, 2 pending);
- our capture start: unchanged, no semaphore 6;
- PCM stream stopped (message 70 `(0, 1)`, empty FEV), capture start again: unchanged;
- pending semaphores acknowledged (PCLEAR, SEM `0000`), capture start: unchanged.

So `+0x440`'s `0001` is not cleared by stopping the outputs. Left as a difference: every DSP on
which our capture failed had first received the driver's set-up (boot-time PCM stream:
message 52, slot types and paths, rates; route messages 16, 17, 70, gains), Symbian's had not.
A test needs the capture start on an adopted DSP before the driver's first standby, i.e. a
kernel that holds off the standby or that set-up (boot-time module parameter).

## 12.20 Test 2026-12-24: Symbian's exact sequence on its untouched DSP does not capture

Test kernel #193 (`hands_off`, `rom_dump/mic/hands_off.patch`, not committed): a DSP Symbian
left in standby is not restarted and gets no set-up (no PCM stream, route, gain); the first
capture open sends only 3 (2), 31, 8, 83, 6. `mictest` run in the same Symbian session (profile
loaded), then from Linux `POWER_ON 1`, `TXPGA1 4`, `RXPGA1 3`, `HIFI_ALOOP 1`, all answered.

- No semaphore 6. So neither the restart nor any set-up of our driver is the cause.
- **Correction (12.21): `+0x446` is no test for a running capture; it stood still while real
  sound came in.** What was read here: `+0x446` is the DSP's count of captured halves: 2011
  (`07db`) left by `mictest` (10 s at 200 per second); in Symbian's traces it restarts at 1
  about 5 ms after the FEV. Here it stays at 2011 after every start. `+0x440 = 0100` was
  already there in standby: a leftover, not a sign of a running capture (12.18's hypothesis is
  wrong).
- 12.18's `micstream` snapshot had the count standing at 138 (about 0.7 s): that capture had
  stopped although semaphore 6 kept its pace, hence the zeros of 12.13 and 12.18.
- The converter runs: the audio block's buffer positions `0x28`/`0x40` keep moving. The audio
  registers all equal Symbian's. The DSP does not take the data.
- Not the cause: the 13 MHz idle bus (CPU latency request held); the order of the resume
  (`wake.c`: 3 (2) before or after the clocks, after a standby with Symbian's steps, codec
  registers zeroed, audio PLL on after message 31). With 3 (2) first the DSP does not answer
  it but answers message 31.

Open: what else differs at the start. The one capture known to work in Linux is the
`micstream` handover of 2026-12-13 (rms 431 at 200 halves/s); the same handover was silent on
2026-12-15 and 2026-12-21 with a newer kernel (#192) and handover app. Repeating it with that
kernel (`p1i_linux_184.bin`) would show whether something changed since.

## 12.21 Test 2026-12-24: the microphone works; our volume message muted it

`micstream` + `nostream` handover with kernel #184 (Symbian's capture left running): zeros at
200 halves/s, as with #192. The last host message was 31 `(7, 0x81c)`, sent by our driver: the
boot scripts restore the mixer (`alsactl`), and every "Playback Volume" change sends that block.

- **Its fourth word (`+0x828`) is the input's gain**, as `+0x848` in the capture's own block
  (`0x83c`), and it was 0. Message 31 `(7, 0x83c)` (fourth word `7fff`) brought the sound back at
  once. Repeated: `0x81c` exact zeros, `0x83c` sound; one step of "Playback Volume" mutes again.
- With `+0x828 = 0x7fff` volume changes leave the microphone alone: 10 s of speech, rms up to
  1264, peak 9530, no clipping (`rom_dump/mic/mic_184_speech.wav`).
- So the zeros of 12.13 and 12.18 need no other explanation, neither the kernel version nor the
  handover app. (That the 2026-12-13 recording came before any volume change is likely, not
  verified.) Fixed in `pnx4008_dsp_set_gain`: the word is `7fff` while a capture is live.
  Checked with kernel #194 (patch 0093) after a new `micstream` handover: `arecord` records
  speech after the boot scripts' mixer restore, and again after two volume changes.
- `+0x446` stood at 336 throughout, so it does not show whether a capture runs. Semaphore 6
  together with samples that are not 0 does.

Then the capture was stopped and started from Linux on the same DSP, which had not slept:

- The capture's FEV sent again: still captures. An empty FEV stops semaphore 6. The FEV again,
  83 + FEV, or 31, 8, 83, FEV: no semaphore 6. **So standby is not what breaks our start.**
- Not the cause: the modem's `POWER_ON`/`HIFI_ALOOP` switched off and on, before or after the
  start; PSEM bit 6 (clock request held) before, during or after it; pending semaphores; other
  slot paths first (message 8 `(0, 0)`, `(0, 1)`, `(0, 3)`); the module images in SDRAM (equal
  to the firmware files, byte for byte).
- **The DSP itself writes the converter registers `0x400e8048`-`0x58`**: neither
  `dspcontrolldd` nor `dspextension`, the only Symbian drivers with the block's address, writes
  below `0x60`. In Symbian's traces they change to `3, 1, 0x80, 0x1c0000, 0x1000` in the sample
  that shows message 8 `(0, 2)`. Here the DSP answers message 8 with status 0 and leaves
  `0x48`-`0x50` at 0 and `0x58` at `0xf11`; only `0x54` followed the FEV. Our driver and test
  tools wrote these registers by hand, which hid the failure ("the audio registers all equal
  Symbian's", 12.20). Test for a start: `0x48` becomes 3 without the ARM writing it.
- A standby and resume in between (clocks first, `wake2.c`) changes nothing. After the resume
  with 3 (2) first the DSP no longer followed the FEV with `0x54` either, so the last tests
  (message 7 `(0x0408, 0)`, message 80 `(0, 1)` and `(8, 1)` before the start) are inconclusive.

Solved in 12.22.

## 12.22 Test 2026-12-24: the capture starts from Linux (messages 7, 80 and 18)

On the `micstream` DSP after a stop, registers never written by hand (`rom_dump/mic/re8.sh` to
`re10.sh`): **message 80 is what has the DSP set up the line input** (`0x400e8048` becomes 3).

| Start | Semaphore 6 | Samples |
|---|---|---|
| 31, 8, 83, FEV (Symbian's trace) | none | - |
| 80 `(0, 1)` first, without message 7 | none | - |
| 7 `(0x0408, 0)`, 80 `(8, 1)` first (rate index 8, as FM) | 35 per second | sound |
| **7 `(0x0408, 0)`, 80 `(0, 1)` first (index 0 = 8 kHz)** | **200 per second** | **sound** |
| the same after a standby and resume | 200 per second | sound |

So 12.8's and 12.12's 35 per second was the FM input's rate. Symbian sends neither message
during a recording; presumably its DSP has them from earlier (not traced).

A DSP that Linux **restarted** then ran at 200 per second with exact zeros: the restart loses
the line input's parameters, **message 18 `(0x38, 0xadc)`**. Sent before the start it gives
sound (sent during a capture it does nothing). The table stays in the shared buffer once
Symbian has recorded or played the radio.

Driver (kernel #196): start = outputs stopped, codec input, 7, 80, 31, 8, 83, FEV; message 18
in the restart; closing the capture stops it and puts the PCM stream and route back, so
playback works again and the DSP can go into standby. Playback and capture excluded each other
(`EBUSY`) until 12.23. Tested through kexec: a capture taken over from Symbian, restarted by Linux, after
playback, after standby, after Audio Source FM and back, and on a restarted DSP; speech recorded
with `arecord` on #196 is clear by ear. Still needed
from outside: the modem's loop (12.11), i.e. the profile from a recording in Symbian.

## 12.23 Test 2026-12-24: playback and capture at the same time

Symbian's `suzifev.h` has rows for it ("ARM_PCM1 playback ... + ARM_PCM1_Uplink recording").
The capture is added to the PCM stream and route instead of replacing them: 7 `(0x0408, 0)`,
80 `(0, 1)`, 31 with the volume's block (fourth word `7fff`), 8 `(0x0001, 2)` (slot 1 on the
music path, slot 2 on the recording path), 83, FEV `0020 0900`, the route's halfwords with
`0x6400` added to the first (speaker `64ce 8034`, headphones `6480 48b4`). End: the FEV without
`0x0020`, `0x0800` and `0x6400`, then 8 `(0x0201, 0)`.

- **Message 7 is needed before every start:** when the FEV drops line in, the DSP forgets slot
  2's type. Without it every second capture failed, and one started during playback stopped the
  playback too, until the next standby (`duptest7.sh` compares six ways to stop).
- Driver (kernel #199), tones from the speaker measured in the recording (`duptest5.sh`,
  `tones.py`): playback started during a capture, captures started and stopped during a
  playback, both after a standby, on a DSP Linux restarted. The tone keeps a steady level, and
  playback its speed.
- Route changes during both: on Headphones the tone is gone from the recording (rms 60), back
  on Speaker it returns (rms 1500 at volume 4). So the microphone hears it through the air: a
  loudspeaker call needs echo cancellation.
- 20 ms periods and 100 ms buffers in both directions: no dropouts in 8 s, about 10 % CPU. Some
  over- and underruns of 150 ms in the first two minutes after the boot.
- Not together with the FM radio, which needs line in.

## 12.24 Where the profile load's `a1` comes from (binaries and the October RAM dump)

Method 21's first field is the modem's address for the caller's `ICBAudioDevice` callback. The
proxy (`0xF80A051E` in `OpaClient.dll`) calls the third virtual method of its first argument
(`0xF80E7AE6` for `CICBAudioDevice`), which returns the object's word at `+0x64`.

- The caller is `CCcpuApfControl` in `ccpustorage.dll` (exports 4 = new, 5 = load a profile,
  3 = named setting), not `M3SAudioDevMgr.dll` itself. Its constructor makes the `IAudioDevice`
  (`+0x28`) and the callback (`+0x2c`) together; the profile load and the named settings
  (method 22) use this one device.
- `M3SAudioDevMgr.dll` makes one in its OPA control's constructor, so **the callback exists
  without a recording**, from the audio server's start on. `startuphandler.aps` has another
  one, for the `handheld.apf` load at boot (`a1 0x2813a118` in the traces).
- In the October dump (no recording running) both are there, and every link holds:

| | audio server | startuphandler |
|---|---|---|
| control object (vtable `0xF81386B0`) | `80daa958` | `8075df00` |
| its device's object in BServer (`+0x64`) = proxy `+0x24` | `6a50d298` | `6a504138` |
| line in `opa.txt` | `807dd2b4`, the second `IAudioDevice` | `807d4154`, the first |
| last method called (`+0x28`) | 22 (setting) | 21 (profile load) |
| callback (vtable `0xF80EF888`), `+0x64` | `2813eb38` | `281395f8` |

`linuxhandover` and `regprobe` now follow these links in the scan that writes `opa.txt` and
write `D:\other\opa_apf.txt`: `<opa.txt address> <session> <stub> <callback> <last method>`, only
for a loader that exactly one device and one callback fit. In Linux `opa-apf.sh` checks the
file against `opa.txt`, `opa-profile.sh auto PATH` uses it, and `mic-loop.sh on|off` sends the
whole recording set-up, stopping at the first request the modem does not answer with status 0.
With 12.10's values its method 21 is byte-identical to Symbian's (105 bytes).

The start-up load is the proof that the field is what is sent: in the October dump its request
(method 21, `handheld.apf`) is still in RAM with `281395f8`, the startuphandler callback's word.

First run, 2026-12-24 (`rom_dump/mic/opa_watch_mictest7.txt`, `opa_mictest7.txt`; the recording's
`a1` was `0x28139a38`, the start-up load's `0x2813a118` as in every trace): `opa_apf.txt` was
empty, because the scan met the proxies' copies in its own buffers, so each loader fitted twice.
A proxy lies at its own BServer address (`+0x24`) + `0x1c` (172 of 172 in the dump), which the
scan now checks. The real `opascan.cpp`, compiled on the PC with its heap visible to the scan,
reproduces the empty file before the change and finds both loaders after it.

The start-up loader's line is a live check: it must read `2813a118`.

The same handover (`micstream.txt`) also tested kernel #199 (patch 0095) taking over Symbian's
running capture: two recordings, a 700 Hz tone played during a third (found in it only while it
played), and a fourth, all without errors.

## 12.25 Test 2026-12-24: the microphone without a recording in Symbian

Fresh boot, handover without `micstream.txt`, no recording, regprobe or radio before it.
`opa_apf.txt` had `2813a118` for the start-up loader, as in every trace, and `28139a38` for the
audio server (`807dd2d4`, the second `IAudioDevice`). `mic-loop.sh on`: the profile load (reply
after 200 ms) and the four settings all status 0, and the modem still answers minutes later,
after `off` and `on` again too. No call of the callback was seen.

With the loop on, the background noise in the recording is 55-60 rms; with `mic-loop.sh off`
12. So **the modem's microphone path works from Linux alone**.

The driver was not ready for such a handover (kernel #199):

- **No audio at all:** the DSP restart failed at message 18 (reply `0312`). `0xadc` holds the line
  input's table only after a recording or the FM radio; else Symbian has another table there
  (`002c 2002 ...`), which passed the driver's test for a nonzero word.
- The table is the "uplink AAT" of Symbian's `.aat` files, word for word (56 halfwords, the last
  one `0x4012`). Halfword 2 is `AcousticAccessTypeGain` (512 = 1): 512 in `fmradio_hq_rec.aat`,
  **9105 (17.8) in `farfield_hq_rec_8000.aat`**; halfword 51 `ADCGain`: `0x0a0a` and 0. With the FM
  gains the microphone is about 8 times too quiet.
- The driver now writes the table itself, without the recording's filter, and sends message 18
  before each start of line in, with the gains for the microphone or the FM radio.
- `ADCGain` goes to the converter (`0x400e8054`, `001c0a0a`) only when line in starts from
  stopped. After Audio Source FM it still ran, so the first capture kept the radio's gain: a
  700 Hz tone at 600 instead of 1370, the noise doubled. The capture now stops line in first.

Kernel #202 (patch 0096; `rom_dump/mic/t202.sh`, `tn.py`): the tone from the speaker is 1370 to 1376 in the
recording on a fresh DSP, after FM, in a second capture and after FM and a standby. Speech
recorded with `arecord` is clear by ear (`mic_202_linux_only.wav`). The FM radio sounds
fine on #202 with the headphones and with the speaker.

## 12.26 The earpiece path in Symbian's binaries (2026-12-24)

`M3SAudioDevMgr.dll` has a class per DSP and modem command; its DSP commands are numbered
requests to `dspcontrolldd.ldd` (request switch at `0xf83740e0`), which builds the messages.

**DSP side.** `CDspCmd_SetDacControl` is request 13: the Central Repository's DACSelect and a
flag for the second output, made into message 70 at `0xf8373e10`:

| DACSelect | first halfword | output |
|---:|---:|---|
| 2 | `0x0201` | headphones (as in the traces and our driver) |
| 3 | `0x0200` | |
| 4 | `0x0500` | |
| 5 | **`0x1500`** | **handset** |
| 6 | `0x2500` | |

The second halfword is `0x0001`, or `0x0101` with the second output (the rear speaker). So the
earpiece is output type 5, slot 1: answers question 1 of 3.4 as far as the DSP goes. The FEV is
the primary path's, as for the headphones. That type 5 is the PCM2 link is inferred: Bluetooth
(slot 0 in the repository's enum) is the only other user.

**Modem side.** The audio manager's common set-up (`M3SAudioDevMgr.dll` `0x2a10`) is, in order:
profile load, trims, mutes, call volume, `SetupMpPcm`, `POWER_ON`, `HIFI_ALOOP`, then the
downlink and uplink channels. Each step asks the power manager first whether its state changes:

- `SetupMpPcm`, method 34: the `u8` is 1 = on, 0 = off (6.3's unknown mode). Needed when the
  route's field at `+0x278` is 2; `POWER_ON` too, or for a recording from line in.
- `HIFI_ALOOP` only for a recording from source 4, line in: as in the microphone traces, which
  also have no method 34.
- The channels (method 19) only for two ranges of client types; not needed for playback as such.
- Method 34 goes to the audio manager's own `IAudioDevice`, the one method 35 is seen on:
  session `6a502ca8` in all traces. Profiles and named settings go to the loader's (12.24).

**DSP half tested** (#202, `rom_dump/mic/ear1.sh`, nothing sent to the modem): during a tone on the
headphones route, message 6 with the outputs off, 70 `(0x1500, 1)` and 6 `(0x0080, 0x48b4)` are all
answered with status 0, and the playback stops at once (`aplay`'s file position stands still); back
on the speaker route it goes on at the normal pace. So type 5 has no clock of its own: it probably
waits for the modem's PCM clock.

**Modem half, first test:** `handset_play.apf`, method 34 `(0, 1)` and `POWER_ON 1` are answered
with status 0, and then the DSP's type 5 output runs at the normal pace (off again: method 34
`(0, 0)`, also status 0). So **method 34 starts the clock of that link**. But the user heard
nothing at the earpiece (700 Hz, Playback Volume 4).

What was left out: after each profile load Symbian also sends `SetApfUplinkMute` and
`SetApfDownlinkMute`, **methods 27 and 28**, one `u8` each (`OpaClient.dll` `0xf80a080f`,
`0xf80a0899`); the microphone traces have both with 0 = not muted, on session `6a502ca8`.
`SetCallVolume` belongs to the call manager, the trims do not apply to `handset_play`.
`rootfs/root/ear-path.sh on|off` sends the modem's side, now with the mutes off;
`rom_dump/mic/ear2.sh` is the listening test.

**Second test (`ear2.sh`):** with the mutes off, then with the FEV of `suzifev.h` (`0x4f94`), then
with `RXPGA1` 7: every request status 0, normal pace, and still nothing the user could make out
at volume 4.

**Third test (`ear3.sh`):** the same with Playback Volume 4, 12, 25 and 50: silent at all four, so
it is not the level; something in the set-up is missing or wrong, on either side of the link.

## 12.27 Trace 2026-12-24: the service menu's earpiece tune is the modem's own

`opawatch` while the service menu's hardware test played its tune, heard by the user
(`rom_dump/mic/opa_watch_eartune.txt`, condensed by `watchdec.py`; the menu entry plays the loud
speaker first, so the two may be mixed, but the profile is the handset's):

| step | request |
|---|---|
| profile | `IAudioDevice` 21 `/ifs/settings/acoustic/handset_call.apf` (loader's session `6a5071c0`) |
| downlink channel | `IAudioDevice` **19** (session `6a502ca8`), seen again every few tones |
| each tone | `IToneManager` (`f7bf6bba`) 8 start, 9 stop; frequency in the `u16` at byte 6 (300 to 1000 Hz) |
| end | method 35 `0`, `POWER_ON 0` |

- No method 34: the tones are made in the modem, and neither the DSP nor its PCM link takes part.
  So a DSP trace of this test would show nothing, and the trace does not say what Symbian's own
  sound needs on the earpiece.
- Method 19 on the wire, 22 bytes: `68791428 0000 00000000 ff fe 00 01000000 04000000 f4` (6.5's
  downlink constants; the last byte is `0xf4`, not 0). The first word comes from the same callback
  getter as method 21's `a1` (12.24), so it belongs to one boot: **do not replay it**.
- Linux's failed tests (12.26) opened no downlink channel and used `handset_play.apf`. Whether
  sound from the DSP needs the channel too is open.

## 12.28 Test 2026-12-24: the modem's tone in the earpiece, from Linux

`linuxhandover` now also writes `other/opa_chan.txt`: the audio manager's requesters for method 19
(`M3SAudioDevMgr.dll`, vtables at page offsets `0x69c` downlink, `0x608` uplink), each with this
boot's `ICBAudioChannel` callback (`+0x30`, its `+0x64`). On the October dump the rules give
exactly one of each, both on the device with session `6a502ca8`.

Method 19 needs one more message than the others:

| dir | channel | message |
|---|---|---|
| tx | 22 | 8, session, id, stub, 0, 19, the 22 bytes of 12.27 with this boot's callback |
| rx | 21 | **4**, session, the modem's id, 0, IID `70aad5d5...` (`IAudioChannel`), its stub |
| tx | 21 | **5**, 0, the modem's id, a handle of this side's choice (Symbian: the proxy's address) |
| rx | 22 | 9, 0, id, 8, 0, the handle |

Then `IToneManager` 8 `(u32 handle, u16 0, u16 Hz, u16 0)` starts a tone and 9 stops it. With
`handset_call.apf` and `POWER_ON 1` **the user heard the steady 500 Hz tone in the earpiece**.
`ear-path.sh on` opens the channel this way.

Closing (from `BServer.dll` `0xf8188050` and the October dump, tested): channel 21, type
**10** `(session, request id = session, handle, stub)`, 20 bytes; the modem answers with type 11
`(0, id, handle, stub, 0)`. `ear-path.sh close` does it. Type 15 closes a whole session: never for the audio manager's.

The DSP's sound is still missing. In the same test (`rom_dump/mic/ear5.sh`) its type 5 output had
no clock with the channel open; before, without a channel, it had the clock but was silent.
Method 34 and `POWER_ON` once more with the channel open (`ear6.sh`, all status 0): still no clock.
Then, in the same boot, the channel closed and `ear6.sh` again: 46494 frames/s with the link on, 0
after switching it off. So **the open downlink channel keeps the link's clock off**, and the
DSP's sound cannot go along with it: its silence has another cause.

## 12.29 A Symbian app for the earpiece: `eartest.exe` (2026-12-24)

`SemcVoIPAudioApi.dll` (4.2) has no route of its own: it opens a `CMdaAudioInputStream` and a
`CMdaAudioOutputStream` with `SetPriority(0xe2b, 0)`, the audio manager's client type for VoIP
(compared in `AudioResourceCtrl.dll`, `ZebraMMFDevSoundPlugin.dll` and `M3SAudioFramework.dll`).
The handset's VoIP row has DACSelect 5 and `handset_call.apf` (3.4).

**First run**, the same two streams opened directly: refused with -21 (`KErrAccessDenied`) and not
one audio request to the modem (`rom_dump/mic/eartest1.log`, `opa_watch_eartest1.txt`). The library
does more: it registers a VoIP call (`SemcEtel3rdPartyTelephonyApi.dll` 12, custom request
`0xf4290`) and then the application's `SecureId` with it (7, `0xf4294`). Presumably the audio
server checks for that.

So `eartest.exe` (`linux_handover`) now goes through the library, whose interface was read off the
binary. Export 1 is `NewL(input callback, output callback)`; the virtual functions after
`CBase`'s:

| offset | function |
|---|---|
| `0x0c` | version (1.1.16) |
| `0x10`, `0x14` | register the call, release it |
| `0x18` | start (input settings, output settings: rate, channels, FourCC) |
| `0x1c` | open the streams (returns both pointers); each time only after a start |
| `0x20` | close them (input, output) |
| `0x24`, `0x28` | resume, stop (input, output) |

It plays 500 Hz, then 900 Hz on and off, 5 s each. **Heard correctly in the earpiece** by the user.

## 12.30 Trace 2026-12-24: Symbian's own sound on the earpiece

`eartest.exe` through the library, once with `opawatch`, once with `dsptrace`
(`rom_dump/mic/opa_watch_eartest2.txt`, `dsptrace_host_eartest2.txt`,
`regprobe_dsptrace_eartest2.log`, `eartest2.log`). A reference for both sides.

**Modem.** The watch only sees the last request in each reused buffer, but the remains date the rest:
`handset_call.apf` loaded, method 34 `(0, 1)`, `POWER_ON 1`, **method 35 `u8 1`**, then mutes off
(28 `0`). At the end `POWER_ON 0` and 34 `(0, 0)`. No method 19: no channel, as 12.28 found.

**DSP** (message, p0, p1), in order; the FEV is written as six halfwords:

| message | meaning |
|---|---|
| 3 `(2, 0)`, probably (seen: 3 `(1, 0)` before and after) | wake |
| 85 `(1, 0)` | probably `CDspCmd_UplinkMute`: on |
| 8 `(0, 0x0302)` | slot 3 (and 2) for the uplink |
| 60 `(0x0300, 2)` | slot 3; probably `CDspCmd_SetDcAndS2M` (stereo to mono) |
| 6, FEV `0020 2000 0400 0000 0000 05b0` | ARM_PCM1 uplink from the modem's PCM2 |
| 31 `(7, 0x82c)` | gain block |
| 8 `(0x0100, 0)` | **slot 1 on path B, the voice stream** (music has it on path A: `0x0201`) |
| 60 `(0x0100, 2)`, 50 `(0x0100, 0)` | slot 1 |
| 31 `(7, 0x84c)`, 70 `(0x1500, 1)` | gain; output type 5 as in 12.26 |
| 6, FEV `0020 2100 0680 4988 0000 05f0` | ARM_PCM1 on the voice stream, primary path, with the uplink |
| 31 `(7, 0x82c)`, 85 `(0, 0)` | gain, uplink mute off |

The gain blocks lie 16 bytes apart, `0x81c` + `0x10` per slot: `0x82c` slot 1 (gain `0x1ca8` here),
`0x83c` slot 2 (line in), `0x84c` slot 3; the DSP keeps only the block sent last (12.37). The microphone comes in digitally on PCM2 (FEV halfword 1
bit `0x2000`), not over line in.

So Linux's silent attempts (12.26) differ in the profile, method 35, the music path instead of the
voice path, and messages 50 and 60. `rom_dump/mic/ear7.sh` adds them one after the other.

## 12.31 The earpiece plays from Linux (2026-12-24)

`rom_dump/mic/ear8.sh`: groups of three beeps heard. The modem as Symbian's (12.30, by
`rootfs/root/ear-path.sh on`, no channel), the DSP's voice stream, volume 22 % as Symbian's.
`ear7.sh` had failed for two reasons, both in what the DSP expects of the voice stream:

- **Message 7 `(0x0008, 0)` first.** After the driver's 7 `(0x0408, 0)` (line in on slot 2) the DSP
  refuses 8 `(0x0100, 0)` with status 4, whatever the FEV; after 7 `(0x0008, 0)` it accepts it.
- **8 kHz mono**, message 46 `(0x1000, 0x100)`. In stereo the DSP takes nothing. In mono it takes
  halves of 40 samples (80 bytes, 5 ms, as the raw capture's), at area + 0 and + 80: 200 a second,
  with and without the modem's clock. The driver's 1008-byte halves are wrong there; the test files
  were laid out around that (600 Hz repeats every 10 ms, so both halves stay the same).

The order that worked, with the stream running and the outputs off (FEV all zero): 7 `(8, 0)`,
46 `(0x1000, 0x100)`, 8 `(0x100, 0)`, gain block at `0x82c` = `1ca80000 000005f1 3fff4000 00000000`
(32-bit words), 60 `(0x100, 2)`, 50 `(0x100, 0)`, 70 `(0x1500, 1)`, FEV
`0 0100 0280 4988 0 0`, 31 `(7, 0x82c)`. Without the gain block, 60, 50 and 31 there was only a
pop; which of them matters was not tested apart.
Back to music: FEV zero, 60 `(0x100, 0)`, 7 `(0x408, 0)`, 46 `(0x1000, rate)`, 8 `(0x201, 0)`,
70 and the FEV of the route.

## 12.32 The driver's Earpiece route (kernel #203), and a modem hang (2026-12-24)

"Playback Route" has a third value, Earpiece: the driver does 12.31's sequence itself, the PCM
device is 8 kHz mono there (halves of 80 bytes; `plughw:0,0` converts), "Playback Volume" goes to
the voice block (`0x82c`). The route only changes from or to it while nothing is open; capture and
the FM radio are refused on it (both need line in and another modem profile).
`ear-path.sh on` / `off` sets the modem up and then the route, and back.

Tested through kexec without the modem: the route both ways, the refusals, playback on headphones
and speaker afterwards at 48 and 44.1 kHz. **In the same modem session the modem hung** in the
first `ear-path.sh on` after the kexec: the profile, 27 and 28 answered (28 after 0.65 s, usually
0.2 s), method 34 not, and nothing since, not even the LED count. The requests and their values were
the same as in the three runs earlier in this modem session. Cause unknown; candidates: the fourth
profile load in one modem session, the kexec in between, or the output to the link switched on and
off without the modem's clock just before (`voice2.sh` had done that without harm).

After a fresh Symbian boot and a plain handover to #203 all of it works with the modem
(`rom_dump/mic/ear9.sh`, `ear10.sh`): `ear-path.sh on` and `off` all status 0, 4 s of sound in 4.1 s,
the same after a standby, the route refused while playing, headphones and speaker normal afterwards.
**Beeps played with plain `aplay` heard in the earpiece** (volume 22, file peak 8000). About when the
modem is switched on there is one pop. Still open: the hang's cause, and the microphone at the
same time (digital over PCM2, 12.30).

## 12.33 The modem hangs during ear-path.sh on: probably frames sent before it is awake (2026-12-25)

A second hang, on the third `ear-path.sh on` after a plain handover, without a kexec (so 12.32's kexec
is not the cause, nor a fixed number of profile loads: it was the fourth the first time). Both logs
have the same sign: one request goes out after 0.62 to 0.65 s instead of 0.20 s, its reply is slow,
and the next one gets none.

`opa.sh` stopped p1ibat for each request, waited a fixed 0.5 s and started it again. After every start
p1ibat sends three frames of its own (battery record, both LEDs off) and only quits between them:
measured up to 0.63 s right after a start, more when the modem is slow to wake up (up to 0.5 s per
frame), as after a profile load. So p1ibat could still be sending when `p1imodem` started. Two frames
a few ms apart are known to hang the modem's frame handling (`p1ibat.c`, 2026-11-03). It fits, but is not
proven; the hang of 12.17 had the same sign (1.4 s) and may not have been the old `a1`'s fault. The rule
about `a1` stays.

Fix: `rootfs/root/modem-line.sh`: p1ibat stopped once around a whole sequence (`ear-path.sh`,
`mic-loop.sh`), going on only once it is gone, plus 0.5 s. To confirm: `ear-path.sh on` / `off` many times in
one modem session.

**That was not it, or not all:** in the next session the first `on` hung with p1ibat stopped
(`rom_dump/mic/earhang3.log`): profile sent at 0.624 s, answered after 1.3 s, then method 27 unanswered,
but `02 00 00` on channel 0 = CAIF control LINK_ERR: the modem complains about the link. Found with it hung:

- The modem still sends: a notification (object 4, method 8) comes after our frames. It
  answers no request and no CAIF enumerate, so it no longer takes in what we send. 80 more LED
  requests (2.7 KB) did not bring it back.
- Not STOP mode (`pnx4008_idle` stops = 0, USB in) and not a frozen program: `stall.c` found no gap over
  20 ms with card writes and p1ibat restarts. So the extra 0.42 s was either bytes from the modem without
  a pause, which `p1imodem` dropped silently, or something that only happens during the sequence.
- `p1imodem` sent 0.2 s after lifting the break without looking at CTS; p1ibat waits for it. A modem
  too busy to wake up in time would miss the start of a frame. Changed: it waits for CTS (up to 3 s,
  else sends nothing), and prints dropped bytes, line errors, freezes and late wake-ups.

**With that `p1imodem`, six rounds on / off in one session all passed** (`earcycle.sh 6`, 7.5 min, logs
`rom_dump/mic/cycles4/`), and the modem still answered. Before, 3 of 8 `on` hung it. Good evidence,
not proof.

The freeze monitor saw six gaps of 628 to 643 ms in that session (uptime 116 to 134 s and 498 s), at
real-time priority too, one inside a request, without harm there. The late sends of all three hangs
(0.621, 0.624, 0.649 s) fit one such gap right at the start of the 0.2 s wait. Not known: whether the phone
stands still or its clock jumps ahead. With a jump the 0.2 s were hardly any time, and the frame went out
before the modem was awake, which is what the CTS wait prevents. A standstill in the middle of a frame
is not prevented. Not the cause: uncached card reads (50 ms at most), an idle phone (no gap in 52 s).
To tell them apart: compare with another clock (the PC's over ssh; HSTIM is gated off) during `earcycle.sh`.

**Music in the earpiece** (user, the same day): clean with `mpg123` at 8 kHz mono. Dropouts came with
"underrun occurred" from the player while ssh logins kept the CPU busy (a login takes up to 10 s
then): the player starved, not the DSP. For calls, with small buffers, this will matter more.

## 12.34 Trace 2026-12-25: Symbian's microphone in a VoIP call

`eartest.exe` again (12.29), with a `regprobe` that also logs the message slots of `dspcontrolldd`
(`dsptrace_host.txt`, "message slots"): nothing sent in quick succession is lost any more.
Log: `rom_dump/mic/dsptrace_host_eartest3.txt`. The microphone's part, in order:

| Message | Meaning |
|---|---|
| 85 `(1,0)` | uplink muted |
| 7 `(0x0800,6)` | slot 2 = 8 (the uplink's loopback), slot 3 = 6 (the microphone on the link); a 0 leaves a slot as it is |
| 81 `(0x1001,0)` | start the link's input |
| 18 `(0x38,0xadc)` | the uplink's parameters (56 words), another table than line in's |
| 8 `(..,0x0302)` | slot 3 on the uplink path, its result (slot 2) on the recording path |
| 83 `(0x2e00,0x100)` | recording buffer, as for the analogue microphone; semaphore 6 |
| 60 `(0x0300,2)` | as for the voice stream, for slot 3 |
| FEV | `0020 2100 0680 4988 0 05f0` with playback |
| 85 `(0,0)` | not muted |

The source types are in `private/10202be9/1020867A.txt` (4 line in, 6 and 7 the link's slots 1 and 0,
8 the uplink's loopback). Message 81 needs a slot of type 6 or 7 and sets that slot's rate to 8 kHz;
message 8 refuses the recording path (status 4) while the slot has another rate. During a call Symbian
also locks the audio PLL to the modem's clock (`0x400e8068` to `70`). Linux leaves it free running, which
works; over long calls the two clocks may drift apart.

## 12.35 The DSP's firmware runs on the PC (2026-12-25)

The DSP core is a Teak. `teakra` (github.com/wwylele/teakra) disassembles `DspStartupCode.bin` and also runs
it: with the register block as plain memory it boots to its main loop. A small harness
(`rom_dump/dsp_emu/`) then calls the message handlers directly and prints the replies, so settings can be
tried there before the phone.

It was needed for a mistake of ours. All hand tests of the uplink ended with status 4 or 5 to message 6 and
a hung DSP, whatever the order of messages, slots or clocks. The emulated firmware accepted the same
settings. **`dsptool fev` read numbers without `0x` as decimal**: `2100` went out as `0x0834`, and with the
values really sent the emulator gave the phone's reply in all seven cases compared. `dsptool` now always
reads the six words as hex. Conclusions from those tests are void.

Do not read the DSP's memory through the host port (`PCFG` bit 4): it wedges the port, every later access
aborts (clearing and setting `DSPCLKCTRL` bits `0x1020` helps), and once the whole phone froze.

## 12.36 Microphone and earpiece together from Linux (kernel #213, 2026-12-25)

Capture on the driver's `Earpiece` route now does what 12.34 shows (patch 0099); the modem's side stays
`ear-path.sh on`, without `HIFI_ALOOP`. Before, messages 7 and 18 were missing. Tested with
`rom_dump/mic/uplink.sh`, no errors and no repeated data: recording alone, during playback, during a volume
change, after a standby. Then 20 s of the user talking, with quiet beeps (volume 4) in the earpiece in the
second half: the voice is fine (the user), the beeps hardly measurable, silence at an rms of 12 to 20
of 32768, 15 samples at the limit (`rom_dump/mic/rec213/earpiece_talk.wav`).

The 0.64 s gaps of 12.33 are explained: the Memory Stick driver asked a card that was finishing a write
for its state in a loop, without letting anything else run. It sleeps in between now (patch 0098), and the
gaps are gone.

Open then: echo cancellation with a loud earpiece (12.37); small buffers under CPU load.

## 12.37 Echo test, the earpiece's sound profile and its volume (kernels #215 and #216, 2026-12-25)

1000 Hz beeps in the earpiece, phone on a table, strength of the 1000 Hz in the recording.

**Profile.** For a call Symbian sends message 16 `(0x78, 0x85c)` with `handset_call.aat` (gain words 4 and 5
= 3231 / 512). The `Earpiece` route had kept the headphones' block (`phf_2_play.aat`, gain 272): 12 times
too quiet, and with other filters. The driver now sends Symbian's table for this route, from shared
`0x1400`, so the other routes' block stays as it is. The same volume number is therefore about 12 times
louder on the earpiece than in all tests before #215.

**Volume.** Message 31 copies its seven halfwords into one set of words in the DSP (`0x41e` to `0x424`).
There is no set per slot: the block sent last counts, wherever it lies. The driver sent Symbian's block
for the uplink (`0x84c`, gain `0x16c7`, about volume 18) at every start of the microphone, which replaced
the volume until its next change. #216 no longer sends it. The echo with the uplink's processing off:

| Volume | #215 | #216 |
|---|---|---|
| 2, set before the recording | 20 | 2 to 4 |
| 6, changed during the recording | 6 | 7 to 9 |
| 20, changed during the recording | 20 to 22 | 24 to 28 |
| 6, set before a second recording, beeps running | not tested | 8 to 10 |

The phone was not in exactly the same place in the two runs, so compare within a column.

**The uplink's processing**, sixth halfword of the FEV:

| Value | Effect |
|---|---|
| `0x05f0` | Symbian's, used by the driver: noise estimate, `AES` (echo), comfort noise, `NR`, limiter |
| `0x0010` | the microphone unprocessed; for measurements |
| `0` | the recording repeats one block for ever |

With `0x05f0` the beeps came back at 16 or less at volumes 2, 6 and 20 (#215), against 4000 to 6600 for the
user's voice. The noise it leaves is of the same size, so this shows only that the echo is small, not by how
much the processing lowers it. In #215 the volume 2 part ran at about volume 18.

**Speech while sound plays** (`rom_dump/mic/count.sh`, `rec213/count.wav`; the user counting aloud, phone on
a table, processing on):

| Part | Voice present (50 ms steps over 100) | Loudest tenth from | Longest gap |
|---|---|---|---|
| no beeps | 38% | 494 | 0.5 s |
| volume 6 | 24% | 346 | 0.8 s |
| volume 20, first 4 s | (the user paused) | | |
| volume 20, next 4 s | 18% | 162 | 1.2 s |

The voice gets through at both volumes, weaker than without beeps. How much of that is the processing cannot
be told from this run: the user counted fast, had reached 24 when volume 20 began, paused and then went on.
One run, with steady 1000 Hz beeps; not tested: speech from the other side, and the phone at the ear.

**With the phone at the ear** (`rom_dump/mic/speech.sh`, `rec213/speech_rec.wav`; a computer voice in the
earpiece, peak 14000): the user followed its prompts at volumes 2, 4 and 6. While it talked and the user
listened, the recording stayed at the noise floor (rms 13): no echo. The user's answers are clear.

The user also paused where both were to talk, so that part says nothing.

**Both sides at once** (`rom_dump/mic/near.sh`, `rec213/near_rec.wav`): the PC's loudspeaker played the same
12 s of speech four times, 20 to 30 cm from the phone on the table, processing on.

| Round | Earpiece | Speech in the recording, rms | Against round 1 |
|---|---|---|---|
| 1 | silent | 1053 | |
| 2 | other voice, volume 6 | 1072 | +0.2 dB |
| 3 | silent | 1010 | -0.4 dB |
| 4 | other voice, volume 2 | 1014 | -0.3 dB |

The processing does not lower the near voice while the other side talks, and in the speech's pauses the
other voice does not show up either (rms 11 to 14). Not tested: louder than volume 6, and at the ear, where
more of the earpiece's sound may reach the microphone.

## 12.38 The earpiece setup in 3.6 s, and how the modem's line has to be handled (2026-12-25)

`ear-path.sh on` took 36 s: `p1imodem raw` listened a fixed 4 s after each of the six requests, and the
shell needed 7 s to build them. Now `opa-frames.sh` builds all frames in one awk (the same bytes), and
`p1imodem calls` sends each as soon as the one before is answered: 3.6 s on, 2.6 s off.

**The first version hung the modem** at its third request (`02 00 00` on channel 0, then silence, as in 12.33).
What Symbian's driver for the line (`bridgedrv.ldd`) does, and `p1imodem` did not:

1. Break off, wait for CTS low (the modem is awake), send the frame.
2. Break on as soon as the last bit is out (`TEMT`).
3. The frame counts as sent only when **CTS is high again** (the modem is asleep). Until then nothing is
   sent and the modem is not woken up.

`p1imodem` never waited for CTS high, and its 20 ms wake-ups could come in between. CTS still low from the
frame before then looked like an awake modem. A frame sent while the modem goes to sleep loses bytes, and
after such a frame error it takes in nothing until Symbian is started again. This fits all hangs of 12.33
too, but is not proven.

With the rule kept (`linetest.sh`): ten requests and five on / off rounds without an error. CTS goes high
about 5 ms after a frame starts, 15 ms for the longest, and most replies come after 9 to 20 ms, without
a wake-up. The 65 ms and more in older logs were `p1imodem`'s own 50 ms with the break off.

`p1ibat` does not wait for CTS high either, it only leaves 0.3 s between frames; `p1imodem raw`, so also
`mic-loop.sh`, is unchanged.

## 12.39 Small buffers for calls (kernel #216, 2026-12-25)

Recording and playback at once on the `Earpiece` route, blocks of 5 ms (40 samples), silence played.
`rom_dump/mic/callbuf.c` works like a call: it reads a block, writes a block, and logs the driver's sample
counters. Load for 10 of the 20 s: a busy loop, steady card writes and an ssh login from the PC.

| Buffer | Dropouts | Longest time between two blocks |
|---|---|---|
| 20 ms | none in 4001 rounds | 9.7 ms before the load, 12.5 ms during it |
| 10 ms | 3 while recording, 1 at the start of the playback | 9.8 ms before the load, 9.0 ms during it |

- **20 ms is enough, at normal priority.** `aplay` with `arecord` had no dropout either at 20 to 160 ms, with
  the same load (3 s each) or an ssh login (14 s). At real-time priority single dropouts came in runs where
  the second program was started meanwhile; not looked into, as it is not needed.
- The driver loses nothing itself: with 20 ms its counters stay within 5 samples of the clock over the load
  (a lost 5 ms block would be 40), at 8000.0 samples a second in both directions.
- The dropouts with music (12.33) were the player's: it decoded on the same CPU and fed a pipe.

Not tested: a program that also encodes and decodes speech, and the network.

## 12.40 CPU time of the Opus codec (2026-12-25)

`rom_dump/mic/opusbench.c`: 8 s of synthetic speech encoded and decoded on the phone (ARM926, no audio
running), CPU time as a share of real time, 20 ms frames:

| Rate, bit rate | Complexity | Encode | Decode | Sum | Longest encode |
|---|---|---|---|---|---|
| 8 kHz, 12 kbit/s | 0 | 12.9% | 2.3% | 15.2% | 3.2 ms |
| 8 kHz, 12 kbit/s | 5 | 24.6% | 2.4% | 27.0% | 5.6 ms |
| 8 kHz, 12 kbit/s | 9 | 35.3% | 2.4% | 37.7% | 9.3 ms |
| 16 kHz, 20 kbit/s | 0 | 20.9% | 3.8% | 24.7% | 6.3 ms |
| 16 kHz, 20 kbit/s | 5 | 44.2% | 4.1% | 48.3% | 11.2 ms |
| 48 kHz, 24 kbit/s | 0 | 32.4% | 11.9% | 44.3% | 8.5 ms |

The earpiece and the microphone work at 8 kHz, so the first rows are the ones that count. Debian's `libopus`
(0.10.1, on the phone already) is as fast as a fixed-point build of 1.5.2 for the ARM926. Not measured:
encryption, the network and the audio at the same time.

## 12.41 A test call program: `p1icall` (2026-12-25)

`p1icall.c`, one source for the phone and the PC: recording, Opus (8 kHz, 12 kbit/s, 20 ms packets), UDP,
playback, both ways at once in one thread. On the phone it uses the sound card's kernel interface directly
(5 ms blocks, 30 ms playback buffer, see below) and Debian's `libopus`; on the PC `parec` and `pacat`. Packets are put
in order and kept for 2 frames against jitter; missing ones are made up by the decoder; when the two sound
clocks drift apart, a frame is skipped or made up. **Nothing is encrypted: over USB only.**
`rootfs/root/call.sh` sets up the earpiece, calls, and puts route and volume back, after Ctrl-C too.

Checked without sound, with speech files over USB (22 s): 1100 packets each way, none lost or late, round trip
4 to 8 ms, 34 to 36% CPU on the phone at complexity 5 with a card write meanwhile. The envelopes of what
each side would have heard match the source at 0.96 to 0.99. With 5% of the packets thrown away (PC to PC) 0.94.

**Calls with sound work** (three of 60 s, phone at the ear, headphones on the PC): no packet lost or late, round
trip 1 to 23 ms without the sound buffers, 30 to 34% CPU on the phone.

- The first call's voice from the laptop was poor in the earpiece. The cause was the laptop's own microphone:
  rms mostly 200 to 400 (the test voice of 12.37: about 1870), 85% of the energy of the quiet speech below 300 Hz,
  which the earpiece hardly plays. `p1icall` now cuts below 250 Hz on the PC's side and brings the voice to an even
  level (`-g`, on by default with `pulse`): a slow gain up to 24 times, and apart from it a fast limit on peaks, so
  that a click does not make the speech after it quiet. With a first, weaker version still too quiet at volume 4;
  with this one better at the same volume.
- Volume 4, 8 and 12 for 20 s each: 12 is still comfortable. `call.sh` takes 8 by default. The voice at 12 was
  quiet for most of the time, so loud speech there is hardly tested.
- Dropouts on the phone in 60 s: 5 with a 20 ms playback buffer (12.39 had none, without codec and network), 1 with
  30 ms in each of the two later calls. Not known: what causes the remaining one.

**Over Wi-Fi** (2026-12-26, a hostapd access point on a Raspberry Pi, the PC behind it): a call of 226 s between
two people at volume 8 worked, both could talk at the same time. With the phone in another room than the access
point, phone to PC lost 3% of the packets in the first 90 s, then until the end stretches with 7 to 43%, and round
trips of up to 8 s; the phone stayed associated. The other direction was not logged. The cause is probably the weak
signal (not checked); STOP mode is not it, as an open PCM device keeps it off. Next to the access point: nothing
lost to the PC, 1.5 to 2.6% to the phone, round trip 3 to 9 ms.

Two weaknesses of `p1icall` made such stalls worse, both fixed:

- After a stall everything arrives at once. The receiver kept up to 64 packets and skipped one a second, so about
  1 s of delay stayed. Now a backlog of more than 4 frames that lasts 200 ms is dropped at once.
- The sender's packets waited in the kernel's queue (1000 packets) and went out seconds late. Now the socket's send
  buffer is the smallest possible, about 6 packets; what does not fit is dropped and counted.

Checked on the PC with a simulated link (network namespaces, `tc` plug) that stands still for 1.5 s: the delay after
it is 0.85 s with the old version, falling by 0.02 s per second, and 0.05 s, as before the stall, with the new one.

## 12.42 One service for the modem: `db2001modem` (kernel #217, 2026-12-26)

`p1ibat` and the scripts took turns on UART3: each script stopped `p1ibat`, sent its own requests and started it again.
Now one program owns the line and does all OPA calls, `db2001modem/`; everything else asks it over a local socket:

    db2001modem status | radio on|off | earpiece on|off | microphone on|off | call OBJECT METHOD [ARG...] | monitor | stop

- `line.c`: the line's rules from 12.38, for every frame: CTS high before the break ends, CTS low before the first byte,
  the break as soon as the last bit is out, 0.3 s between frames, also after its own restart.
- `opa.c`: one request at a time, the next after the answer. After a LINK_ERR or three requests without an answer the
  modem is left alone for 5 minutes. Addresses only from this Symbian boot's `opa.txt` and `opa_apf.txt`.
- `phone.c`: battery, power key, LEDs, vibrator, radio, poweroff when empty, as `p1ibat` did (same `/run/p1i-battery`).
- `audio.c`: the earpiece (12.30) and the microphone loop (12.24). A sequence is finished even if its client dies.

`ear-path.sh` and `mic-loop.sh` are clients now. The downlink channel experiment (12.28, `CHAN=1` before) is in
`ear-chan.sh`, not run since it was moved. It, `opa.sh` and `p1imodem` need the line for themselves: `modem-line.sh` stops
the service around them.

`db2001modem/test.py` runs it on a PC against a simulated modem that hangs when a rule of 12.38 is broken. It knows only
the rules found so far.

On the phone (kernel #216, started by hand instead of `p1ibat`): earpiece on 1.6 s, off 0.7 s, each request answered; the
power key and a call over Wi-Fi worked. #217 starts it at boot: radio off after 17 s, the modem's objects 30 s later, once the
card was mounted. After 40 minutes with the display off on battery the phone woke up and the modem answered; the
battery had gone from 64 to 63 %; the same in a second test after several hours. The power key switches the display off; waking the phone with it after a long sleep was
not tried. Not tried there yet either: the microphone loop, the vibrator.

**Lost packets:** in that call 885 of the phone's first 5250 packets (17 %) did not reach the PC, in stretches of up to
two thirds, but `p1icall` said 486: it started afresh after more than 5 missing frames and forgot them. It counts by the
sequence numbers now. The longest round trip in the log was 0.41 s, so the delay fix (12.41) holds on Wi-Fi too.

## 12.43 The line's rules in the kernel driver (kernels #218 to #220, 2026-12-26)

The rules of 12.38 were kept by the service (`line.c` in 12.42), which had to be scheduled in time for them. They are in the
kernel driver now, `drivers/misc/db2001-modem.c` (before: `p1i-modem.c`, which only passed bytes on):

- One write to `/dev/db2001-modem` = one whole CAIF frame, length and checksum checked. The driver waits for 0.3 s since
  the last frame and CTS high, ends the break, waits for CTS low, sends, and sets the break with the last bit.
- `EBUSY`: the modem did not go to sleep within 5 s; `ETIMEDOUT`: it did not wake up within 3 s. Nothing was sent then.
- It answers the modem's wake-up (CTS low during the break) itself: break off for 20 ms, not within 1 s after a frame, at
  most every 0.5 s. CTS is an interrupt of the driver; the `gpio-keys` node for it is gone from the device tree.
- STOP mode stays off for 1 s after a frame (50 ms before), so that the answer is not lost.

`line.c` only reads, writes and splits frames now. `p1ibat.c` is removed. `p1imodem`, `opa.sh` and `ear-chan.sh` still go past the
driver, to the UART's registers: `modem-line.sh` stops the service around them.

**Tests on the PC:** `db2001modem/drivertest/vmtest.sh` runs the real driver and the service in virtual machines with a
simulated UART and modem: single cases, random frames and notifications under load, and the service on top. Five
deliberately broken versions of the driver were all caught. The simulated modem knows only the rules found so far.

**On the phone:** #218: 18 requests answered, the slowest after 0.11 s, 0.31 to 0.33 s between frames, no overrun, the
earpiece on and off twice, a call over Wi-Fi. #219 and #220 were started with kexec: the modem answers. After the one to
#220 `overruns` was 1 and stayed there; probably bytes that came in while neither kernel read the UART, not looked into.
**A long sleep on battery** (#224, 2026-12-26 to 27, 10 hours, display and Wi-Fi off): the phone woke up
fine, the link was still up (`modem=ok`) and no byte was lost (`overruns` as before). The battery went from
80 to 55 %, about 23 mA, as the README has it for this state.

**The earpiece in a music player:** choosing only the ALSA route `Earpiece`, without `db2001modem earpiece on`, leaves the
playback without a clock. mpg123 then stands still and ignores SIGTERM. fbshell no longer offers that route.

## 12.44 The speakerphone (kernel #224, 2026-12-26)

"Playback Route" has a fourth value, Speakerphone: a call on the rear speaker, with the voice stream,
the modem link and the digital microphone of the Earpiece route. Settings from Symbian's row for a
hands-free VoIP call (`private/10202be9/1020867A.txt`, `0xFDEA08xx`) and its binaries:

| | Earpiece | Speakerphone |
|---|---|---|
| modem profile | `handset_call.apf` | `farfield_call.apf` |
| message 16 | `handset_call.aat` | `farfield_call.aat` |
| message 18 | `u_handset.aat` | `u_farfield.aat` |
| message 50 | `0x0100` | **`0x0108`** |
| message 70 | `(0x1500, 1)` | `(0x0101, 1)`: DACSelect 1, `dspcontrolldd.ldd` `0xf8373e10` |
| FEV with the uplink | `0020 2100 0680 4988 0 05f0` | `0020 2100 0680 4b88 0 07f0` |

- **FEV:** `M3SAudioDevMgr.dll` (`0x804e`, `0x80c0`) compares every filter of an `.aat` file with a neutral
  one and enables only those that differ. This gives the traced `4988` and `05f0` for the handset.
- **Message 50 is the voice path's message 49:** slot in the high byte, input rate index, output rate index
  (handler `0x2ebf`). The link takes 8 kHz, the DAC 48 kHz. With the earpiece's `0x0100` everything is
  accepted, the pace is right and the speaker is silent.
- **A profile load silences microphone and earpiece** until the other steps follow, also when all was on:
  `db2001modem earpiece on PROFILE` always sends all six (2 s).
- The route may change between the two during a call.

Measured with 1000 Hz beeps (volume 4, peak 8000) at the phone's own microphone, processing off
(FEV halfword 5 = `0x0010`; `rom_dump/mic/spk`): 0.3 without message 50, 186 with it, 0.6 at volume 0; the
earpiece 3.9. Heard by the user. With the processing on, 42 were left after about 3 s of steady beeps.

A test call with the PC over USB (`call.sh -s`, 2026-12-26) was good; the user on the voice: "cut
correctly". Judged by ear, not measured.

## 12.45 The wired headset (kernel #226, 2026-12-27)

A fifth value of "Playback Route", Headset: the headphones with the headset's own microphone, which the
modem's analogue chip digitises (`AUXI3P/N`), otherwise as the other call routes. Symbian's row
`0x000108xx` (PHF_1, VoIP):

| | Headset |
|---|---|
| modem profile | `phf_1_vid.apf` (present on the P1i, though not in the M600's file list) |
| message 16 / 18 | `phf_1_vid.aat` / `u_phf_1.aat` |
| message 50 | `0x0108` |
| message 70 | `(0x0201, 1)`: DACSelect 2 |
| FEV with the uplink | `0020 2100 0680 4b88 0 07f0` (by the rule in 12.44) |
| amplifier | headphones |

`ear-path.sh headset`, `call.sh -H`. Symbian's other type, PHF_2, has its own files (`phf_2_vid.*`, 3 dB
less gain); the driver has only those of PHF_1.

**What is plugged in** the modem reports by itself, as Symbian subscribed before the handover
(`ICBSystemConnector`, from `AccessoryHandler.aps` and `OpaClient.dll`): a notification (object `0x2e`
here) with method 3 and the arguments u8 reading of the socket's identification pin, u32 0.

| Reading | `AccessoryHandler.aps` `0xf81a3962` |
|---|---|
| `00`-`06` | level 0 |
| `16`-`22` | 1: PHF_1 (the test headset: `1d`) |
| `33`-`3f` | 2: PHF_2 |
| `4f`-`5b`, `6b`-`77`, `88`-`94` | 3, 4, 5 |
| `f9`-`ff` | 9: nothing (seen: `fe`, `ff`) |

- With USB plugged in soon after the headset came out there was no report of that. The next plug-in after
  USB was then not reported either, probably because the reading had not changed. So the service's
  `accessory=` goes to `unknown` when USB or a charger comes (battery type 8 = 0).
- **The button** (`buttonhandler.aps`): method 4, u32 type 1, u32 state 0 pressed or 2 released. Symbian asks
  for it (`ISystemConnector` method 6) only once a headset is in, so none came. Not done.

Tested with `hstest.sh` (runs by itself, as the headset takes the USB socket): beeps at volume 2 and 4 in
both ears; the user's voice, played back, clear and loud enough, and from the headset's microphone (a
finger on it muffled it). Without a headset the microphone gives rms 15, with speech 375 to 1900.

A call over Wi-Fi on the same day was good, with the switch to the headset and back to the earpiece at
plug-in and plug-out. The first plug-in of that call was missed. The reading may still have been the
headset's from before USB, as above (the headset had not been plugged in and out since), or the report was
lost in STOP mode before the call (12.46). Asking the modem for the present reading may help
(`ISystemConnector` methods 3 and 5 are candidates, not tried).

With kernel #233 (12.46) the user reports that a call switched to the headset correctly, about 2 s after the
plug-in. `call.sh` looks at the reading once a second; the rest is probably the profile change.

## 12.46 The modem's own messages in STOP mode (kernel #233, 2026-12-27)

With the display off and on battery, about half of the headset's plug-ins and plug-outs were not reported.
The modem did send them: at each missing one the UART's interrupt count rose by 8 (by 1 for a good frame),
and no valid frame came out. The modem sends such messages without a CTS edge; the first start bit ends
STOP (START controller, `U3_RX`). Nothing is pending then until some bytes are in, so the next idle period
entered STOP again in the middle of the frame.

Symbian's `PowerControlExtension.dll` (`0xf840a7d4`) does not enter STOP while a UART's clock runs
(`UART_CLKMODE` `0x40054004`, bit 14: any of them). UART3 is in the automatic clock mode, its clock runs only
while it has something to do. `pnx4008-idle` now does the same with UART3's own bit (18; the console's UART
always runs), and stays out of STOP for 50 ms after `U3_RX` ended one. Counters: `wake_uart`, `stop_uart`,
`stop_hold`. `db2001_modem.debug=1` logs the received bytes with their line status.

On the phone, display off, on battery: 4 of 4 changes of the headset and 6 presses of the power key with their
releases arrived, no byte with a line error; 9 of about 830 STOPs were ended by the UART.

**RTS (GPO_17, low = ready)** was tried first and is not the way: with RTS high at rest, the power key was
reported once and then no more, and the phone rebooted into Symbian (the log is lost). What `bridgedrv.ldd`
does, from its code:

1. With the first bytes of a frame, RTS high. If the frame is not complete yet, low again.
2. The complete frame is handed on. With nothing to send, the break ends (`0xf8385118`).
3. CTS goes low: the break is set again. CTS goes high: RTS low.

So RTS is low at rest, as Linux has it, and each received frame is followed by a short wake-up of the modem.
`db2001-modem` does not do that wake-up, and the modem does not seem to miss it: after 6.5 hours (the user's
test, 2026-12-27) the power key still worked. So the old "the modem stops reporting the power key after a few
minutes" was most likely this loss in STOP mode too.

## 12.47 Recording at 16, 24 and 48 kHz (kernel #236, 2026-12-27)

**The built-in microphone delivers sound up to at least 12 kHz.** Recording was limited to 8 kHz only by
our settings. Three things have to agree:

- Message 83's format: rate index in the low byte (0, 3, 5, 8 = 8, 16, 24, 48 kHz; any other is refused
  with `0x0353`), high byte 1 = mono, 0 = stereo. The halves at `0x2e00` are 5 ms at every rate.
- Message 80 with the same rate index.
- **`0x400e807c`, the clock of the codec's line input: 48 kHz / n**, value
  `(2n - 1) << 24 | 0xf0000 | n << 8`, as Symbian's `dspextension.dll` computes it (n = 1 to 6). `0x0b0f0600` is n = 6,
  8 kHz; the FM radio's `0x010f0100` is n = 1, 48 kHz. The DSP does not write this register.

Kernel #235 had only the first two: the larger halves were filled with 8000 samples a second (4 s at
16, 24 and 48 kHz took 8, 12 and 24 s). With the register set by the driver (#236), 4 s take 4.2 s at every rate.

Test: noise bursts from the laptop's loudspeaker, recorded at 48 kHz mono (level per band, 16-bit units):

| Burst | Its band without sound | During the burst |
|---|---|---|
| 1-3 kHz | 35 | 1100 |
| 5-7 kHz | 18 | 1200 |
| 9-12 kHz | 19 | 1600 |

No burst shows up in another's band, so these are no images of a lower rate. The levels include the laptop's
loudspeaker and are no frequency response. This most likely explains 12.9: the monitor played a line
input clocked at 8 kHz on a 48 kHz path (not listened to again with the new value).

The call routes stay at 8 kHz: they record from the PCM link to the modem, not from the line input.

## 12.48 Recording the FM radio (kernel #237, 2026-12-27)

While `Audio Source` is FM, the ALSA capture device records the radio, 48 kHz stereo only, and the radio
plays on. Slot 2 (line in) is on the music path already; the recording needs three messages more:

- 8 `(0x0002, 2)`: slot 2 on the recording path as well. The DSP takes one slot on both.
- 83 `(0x2e00, 8)`: rate index 8, high byte 0 = stereo. A half is 5 ms, 240 frames of 4 bytes.
- The FEV with the capture's bits, source `0x0800` as before; and the gain block's fourth word, as for the microphone.

Stopping is the FEV without those bits and 8 `(0x0002, 0)`. The codec's input and its clock (12.47) stay the
radio's. The source cannot be changed during a capture.

Tests: 5 s of data in 5.2 s, no repeated or silent block in 1000 (noise, no antenna). With the headset as antenna
the user recorded 66 s of a station: clear, without dropouts; the difference of the channels is 6 to 14 dB below
their sum, so it is stereo. fbshell's radio app takes about 42% of the CPU while it records into Opus.

**Message 6 without a reply: cause found and fixed (kernel #239).** After two of the user's recordings the log had
`message 6: no reply (PSTS 0300)`, once with `standby failed (-110): DSP left running` (then there is no STOP mode
until the next standby), and once most likely as they started another recording, 8 s after the last: the radio app
showed that it cannot record. Not new: seen on 2026-12-13 and 2026-12-26 too, and never with USB connected.

The cause is the idle code's direct run (13 MHz bus): the driver asked for the full bus speed only while a PCM
device was open, not while it waited for the DSP. Test on battery, radio on,
1 s of recording, radio off in a loop, blocks of 20 s:

| Kernel | Direct run | Rounds | Failed commands |
|---|---|---|---|
| #237 | allowed | 44 | 57 |
| #237 | off (`pnx4008_idle` `enable` = N) | 42 | 0 |
| #238: full speed while waiting for a reply | allowed | 40 | 3, all "the DSP does not capture" |
| #239: also while the capture's open waits for the first half | allowed | 23 | 0 |

From standby #238 failed 3 of 5 microphone captures in the same way, #239 none of 7. Why the DSP does not get on
with the FEV then is not known.

## 12.49 Loudspeaker pops (kernel #239, 2026-12-27)

Each start and standby switches the amplifier; the user heard pops with the volume at 0. The driver switched the DAC
off before the amplifier, and in some cases on together with it. Now the DAC is on 10 ms before the amplifier and goes
off 5 ms after it. In 8 rounds of 2 s of silence and standby after 3 s (GPIO 14 and 15 seen switching each time in a
second run) the user heard quieter pops in the first rounds and none in the later ones.

Measured with the built-in microphone (silence played at volume 0, 20 ms peaks above 150 Hz, room about 170-180), the first
sound after standby, so that the amplifier really switches on:

| amplifier off for | wait DAC to amplifier | first sound | peak |
|---|---|---|---|
| about 75 s (#241) | 10 ms | 48 kHz | 865, 871 |
| about 75 s (#241) | 100 ms | 48 kHz | 929, 1055 (noisier room, about 390) |
| about 5 s (#241) | 10 ms | 48 kHz | 1058, 983 |
| about 5 s (#241) | 10 ms | 44.1 kHz | 1013, 974 |

So neither the time off, nor the wait (the pop only moves with it), nor the change from 44.1 to 48 kHz matters: it is the
amplifier's switch-on itself. The wait stays at 10 ms. Switching off was not measured. Beware: while a capture is open the
amplifier stays on after a sound, so only the first sound in a recording switches it.

The end of a capture switched the amplifier on although nothing played; since #245 it stays off until the next sound.

## 12.50 Playback around a microphone capture (kernel #241, 2026-12-27)

Starting or stopping the microphone's capture stops the PCM stream: the DSP signals semaphore 2 no more until messages 46
and 80 have set the stream's rate again, even to the same one. The driver only sent them for a new rate. On #240: a sound
playing while a capture opens or closes ended with an I/O error, and so did the next playback at the same rate, unless
the DSP had been in standby in between. A capture's length does not matter (62 s from standby: playback works), nor does
acknowledging semaphore 2 while only the capture runs. Now the driver sets the rate again after each start and stop
and primes a running stream anew: 18 opens and closes during playback at 48, 44.1 and 16 kHz, no error (silence only).

## 12.51 The DSP's interrupt instead of a 1 ms poll (kernel #245, 2026-12-27)

- **Line:** main interrupt controller 21, active high (`DSP_P_INT` in the old BSP's `irqs.h`). Symbian's `dspextension.dll`
  binds it (handler `0xf8371400`): PSTS bit 9 = a semaphore that PMASK does not mask, bit 10 = a reply in REP0 (PCFG bit 9
  switches that one on). It also binds SIC1's 21 (`DSP_M_INT`), whose handler does not touch the semaphores.
- **A reply has to be read in the handler.** #244 only switched PCFG bit 9 off there: at the first standby the line stuck,
  and the kernel switched it off after 100000 unhandled interrupts. #245 reads REP2, REP1 and REP0 and wakes the sender of
  the message, which waited in 1-2 ms steps before; the driver's setup at boot takes 26 ms instead of 48.
- **CPU:** a fixed job (`dd | md5sum`) takes 5.3-5.4 s with nothing playing. During playback at 48 kHz: 6.4-6.5 s with the
  poll (#241), 5.75-5.85 s with the interrupt, so playback costs about 8% of the CPU instead of 17%.
- **Tested** with silence: playback at 48, 44.1 and 16 kHz, captures opened and closed meanwhile, captures at 16 and 48 kHz,
  6 wake-ups from standby, the FM source with its capture, the route Speaker/Headphones. The user then tried #245 with real sound: it sounds right.
- Installed on the phone 2026-12-27 (patches 0114-0116). The kernel needs the device tree with this interrupt: with an
  older one the driver does not bind, so the two go together (backups `/boot/*.239`).

## 12.52 No pops at boot (kernel #247, 2026-12-28)

The user still heard 2 or 3 pops while Linux booted. From the code: the driver's probe set the route and with it the
amplifier on, the standby 10 s later off, `alsactl`'s restore of the route on again, the next standby off again. The
amplifier is an NCP2892B, whose pop suppression wants 1 uF at its bypass pin or a differential input (datasheet); the
P1i has 220 nF and a single-ended input, so software can only switch it less often.

Since #247 it comes on only for a playback stream, the voice stream or the FM source, not for a route change or a
wake-up alone (patch 0118). Both amplifier GPIOs are low after booting, and the user heard no pops. Music on the
loudspeaker and a test call worked. The old experiment `fm-listen.sh` goes past the driver and should now stay silent
(not tried); the driver's own FM source switches the amplifier on.

## 12.53 Two sounds at once (kernel #248, 2026-12-28)

The DSP has a second playback input: slot 2 of type 2 (`ARM_PCM2`), shared buffer `0x1e00`, semaphore 3 in both
directions, always 48 kHz stereo (960-byte halves). Found in the firmware, then tried in the emulator and on the phone
with `dsptool`. The order while music plays:

| Step | What | Values |
|---|---|---|
| 1 | message 7, slot types | `(0x0200, 0)` |
| 2 | message 47, buffer and format | `(0x1e00, 8)` |
| 3 | message 8, slot paths | `(0x0200, 0)` |
| 4 | message 50, rate | `(0x108 + 16 * index, 0)` |
| 5 | gain | message 31, block `0x81c`: lower halves music, upper halves second sound |
| 6 | FEV | source `0x0300`, route halfwords with `0x0200` and `0x0008` (speaker `02ce 803c`, headphones `0280 48bc`) |

- A 0 for slot 1 in messages 7 and 8 leaves the music alone; `0x0208` and `0x0201` stop it.
- FEV source `0x0100` switches the second input off, and the DSP then forgets slot 2's type: all steps again each time.
- Message 8 refuses format 7 and message 50 refuses 11025, 22050 and 44100 Hz (status 3). That leaves 8, 12, 16, 24,
  32 and 48 kHz.

The driver offers it as a second ALSA playback substream (patch 0119). A second player gets it from `hw:0,0` or the
default device without any configuration. Slot 2 is also the line input of the microphone and the FM radio, so the
second sound and a recording, the radio or a call exclude each other ("busy"; for calls see 12.55).

Measured on #248, with a 44.1 kHz stream beside it: beeps at 48, 24 and 8 kHz at the right pace, the first stream
stopped and started again at 48 kHz meanwhile, Headphones and back, a recording before and after. The CPU cost of a
fixed job rose from 4.58 s to 4.89 s with one silent stream and to 5.30 s with two.

The user heard the beeps (44.1, 48 and 8 kHz files) over the music app, and music together with a recorded file. The
FM radio and a loudspeaker call still work.

A 44.1 kHz sound on the second stream needs ALSA's rate converter. The standard one (speexrate_medium) is too slow for
the phone: 2 s of sound took 20 s, with underruns. With `linear` they take 2.2 s, so `debian-overlay/etc/asound.conf`
selects it.

`dsptool` said "no reply" on kernels since #245, because the driver's interrupt reads the reply first; it now takes
the switched-off reply interrupt as the answer.

## 12.54 The equalizer (kernel #251, 2026-12-28)

The DSP has an equalizer on the music path, "User EQU" in `suzifev.h` (FEV halfword 3, `0x0020`). The music routes'
FEVs (`0x8034`, `0x48b4`) always had it on, with a neutral setting. Message 52 sets it, `(16, 0x0ba4)`:

| Halfword | Meaning |
|---|---|
| 0 | gain, `0x2000` = none |
| 1 | shift |
| 2 to 5 | first filter: b1, b2, a1, a2 (`0x4000` = 1; b0 is 1) |
| 6 | shift |
| 7 to 10 | second filter |
| 11 | shift |
| 12 to 14 | 0 |
| 15 | `0x4034`, the message number, checked by the DSP |

The words are the third and fourth stage of a filter block like those of message 16 (names in the `.aat` files); the
firmware makes the first part neutral at start-up. It runs at 48 kHz on slot 1's stream, before the second sound is
mixed in, so that one is not filtered.

Symbian's eleven settings are a table in `M3SAudioPolicyMgr.dll`; the names and their order come from
`Dlg_Equalizer.dll` and `cppsystemsounds.RSC`: 0 Normal, 1 Classical, 2 Jazz, 3 Dance, 4 Party, 5 Pop, 6 Rock, 7 Spoken
word, 8 Loudness, 9 Mega Bass, 10 Treble boost. Gain against Normal in dB:

| | 60 Hz | 500 Hz | 2 kHz | 12 kHz |
|---|---|---|---|---|
| Mega Bass | +7.7 | -1.8 | -1.5 | +2.7 |
| Rock | -0.6 | -10.2 | -5.2 | +1.3 |
| Pop | -2.9 | +2.6 | -0.6 | -3.8 |

The firmware's filter code, run in the emulator, gives the calculated curves for all eleven within 0.3 dB. The user
tried all of them on the phone with headphones and the FM radio: fine, no clicks when switching.

The driver has it as the mixer control "Equalizer" (patch 0120). It is set again after standby and a route change; on
the voice routes it is only remembered. fbshell: Settings, Sound, Equalizer.

**Radio and player.** A player could open the PCM device while `Audio Source` was `FM` and was refused only at
`prepare`. If it kept the device open, the radio could not switch back to `PCM` at its end ("playback open"), and all
playback was refused from then on. Since #251 the open is refused (patch 0121).

## 12.55 A second sound during a call (kernel #252, 2026-12-28)

In a call all three DSP slots are in use: slot 1 the voice, slot 2 the uplink's loopback (type 8), slot 3 the
microphone. So the DSP has no input left for a tone, and the driver adds the two playback substreams itself (patch
0122): on the call routes both are 8 kHz mono and share slot 1, 40 samples at a time, limited to 16 bits. Either one
may start or end first. A second player needs `plughw:0,0` or the default device for other formats. A third sound is
"busy", and so is a second recording.

`ear-path.sh` waits up to 3 s for the route change, because it is refused while a sound plays: a message's tone would
otherwise have made a call fail to begin.

Two test calls over USB on the loudspeaker (34 s each): beeps at 8 kHz mono and 48 kHz stereo, five short starts, to
the earpiece and back during a beep, beeps over the beginning and the end of the call. The user heard the PC's low
tone and the beeps. `p1icall` counted its dropouts:

| `p1icall` | Dropouts | Blocks skipped |
|---|---|---|
| normal priority | 31 | 49 |
| real-time priority (`chrt -f 10`) | 1 | 3 |

- So `call.sh` now starts it with `chrt -f 10`. Its 30 ms in reserve are too little while another program starts.
- A player without microphone, codec or network, but with the same buffer and a similar CPU load, waited up to 33 ms
  beside starts of `aplay` on ALSA's null device, which makes no sound, and up to 23 ms beside real beeps. At
  real-time priority it was 6.6 ms. That points to the CPU, not to the mixing.
- The one dropout left came between 5 and 10 s, when the first beeps started. Not looked into.

Outside calls the second sound still runs through the DSP (12.53); its test passed again on #252, this time without
the recordings.

## 12.56 MP3 decoding in the DSP: runs, but sounds wrong (2026-12-28, stopped)

With `dsptool` on kernel #252 the DSP decodes MP3s of 48 and 44.1 kHz (128 kbit/s and variable) to the end in real
time: 1440 bytes about every 90 ms. By ear, on the loudspeaker, every run through the DSP was "unclean, a bit
robotic", and the same song through `mpg123` was good. The cause was not found, and the work was stopped there.
Nothing of it is in the driver; music stays with `mpg123`.

The sequence, with the ALSA device held open but idle at 48 kHz so that the amplifiers are on (messages as type
`(p0, p1)`):

1. FEV with source 0, route kept (`0 0 ce 8034 0 0` for the loudspeaker).
2. 7 `(4, 0)`: slot 1 is MP3, and the DSP loads its MP3 module. 32 `(0x2d0, 0x1000)`: 0x2d0 16-bit words per half, at
   shared `+0x1000`. 8 `(1, 0)`. 49 `(0x108 + 16 * rate index, 0)`: 0x188 for 48 kHz, 0x178 for 44.1 kHz.
3. Both 1440-byte halves filled with plain MP3 bytes (no ID3 tag), then PSEM 2.
4. Only now FEV source `0x0001`. The DSP raises semaphore 2 once it has copied a half; refill that half.

Back to ordinary sound: an FEV of six zeros (without it the firmware stays in its MP3 mode), then 16, 17, 31, 52,
46 `(0x1000, 8)`, 7 `(8, 0)`, 8, 49, 70 `(0, 0x101)` and the FEV of the route with source `0x0100`.

Why the earlier tries stalled after two halves: slot type 8 (PCM) instead of 4, the decoder started before its data
was there, halves of 720 bytes instead of 720 words, and since #245 the driver's interrupt taking semaphore 2 from
`dsptool play` (fixed: `play` now masks it; `PLAY_TIMES=1` prints the ms between requests).

Checked and not the cause:

| Suspect | Result |
|---|---|
| 5 ms output blocks late and repeated | the firmware's sign for it (semaphore bit 1) came 0 times in 4 s |
| lost or added time | none: four halves of a steady file take 360 ms, exactly 15 frames |
| the DSP's clock | the same register value as in Symbian |
| equalizer, volume | off; one output gain for both paths |
| the firmware and the sequence | in an emulator on the PC they decode the same file cleanly |

So something on the real chip differs from the emulation. A test that would show what is prepared but was not run:
three steady tones and a song, recorded with a microphone through `mpg123` and through the DSP, and compared with
the file. AAC and AMR were not tried.

Measured on the way: ordinary playback takes 1008 bytes (252 frames) per interrupt at every rate from 8 to 48 kHz,
so the driver's block size is right.

## 12.57 Bluetooth headphones: music plays (trial kernel #254, 2026-12-28)

Music plays in stereo from Linux on a pair of Bluetooth headphones (A2DP). The DSP has no part in it: `mpg123`
decodes, `bluealsa` encodes to SBC, both on the ARM. So the DSP's equalizer, its second input and the mixer's
Playback Volume do not apply. Kernel #254 is not installed; #252 still is.

**The chip.** A Philips BGB204 S02 (Bluetooth 1.2, manufacturer 37) on UART7, the high-speed UART at `0x4001C000`,
interrupt line 24, 13 MHz / 14 / (RATE + 1). Reset is GPO_08 (low), RTS to the chip GPO_22 (low = ready), CTS the
UART's own pin. After its reset it speaks HCI over H4 at 115200 baud; without the reset pulse it does not answer.
Its PCM lines for call audio go to the DSP's PCM2 port (it reports SCO MTU 0:0): 12.64.

**Vendor commands** (tried):

| Command | Effect |
|---|---|
| `0xFC0F` | firmware version as text |
| `0xFC09` | baud rate: 0x20 = 921600, 0x00 = 460800, 0x01 = 230400, 0x02 = 115200; answered at the new one |
| `0xFC07` | 0x01 = call links use the chip's PCM lines (12.64) |
| `0xFD14` | firmware patch: block number, up to 254 bytes; the last block is 0xFF. Survives HCI_Reset, not the reset pin; the HCI revision goes from 1f98 to 2a98 |
| `0xFC4A 01` | share the air with the Wi-Fi chip. Belongs before the first connection, see 12.61; sent during music with the Wi-Fi chip off, it stopped all Bluetooth traffic |

The patch is Symbian's `PatchFile_2LLP_1_3_PatchId03.fdw`; it is not in this repository. The `.ofs` settings files
next to it are for firmware 1.0 and 1.2, not for this chip's 1.3.

**Setup.** `btbgb` (reset, baud rate, patch, line discipline), Debian's `bluez` and `bluez-alsa-utils`. `bluez`
depends on udev, which would rename devices, so it was repacked without that. No secure simple pairing in Bluetooth
1.2: the headphones ask for a PIN (0000), so an agent has to be registered. `btmgmt pair -c 3 -t 0 ADDRESS` pairs
without BlueZ's discovery, which would ask every device around for its name.

    btbgb &                              # 460800 baud, loads /lib/firmware/bgb204_s02.fdw if it is there
    bluetoothctl power on
    bluealsa -p a2dp-source --sbc-quality=medium &
    bluetoothctl connect ADDRESS; hciconfig hci0 noscan
    mpg123 -f 583 -o alsa -a bluealsa:DEV=ADDRESS,PROFILE=a2dp SONG

**Loudness.** The headphones have a volume of their own, 0 to 127, and started at 127. The phone can set it (property
`Volume` of BlueZ's `MediaTransport1`). With it at 110, -45 dB in the samples was quiet, -35 dB (`mpg123 -f 583`)
comfortable, and -25 dB audible without wearing them. Start at -35 dB, never at full scale.

**Load**, at medium quality: 230 to 250 kbit/s on air, `bluealsa` 13 % and `mpg123` 26 % of the CPU, 45 % in all. That
was with a conversion from 48 to 44.1 kHz; without it the load was not measured.

**Gaps.** The first hours had gaps and crackling. Then five parts of 41 s and a run of 15 minutes had none, by ear.
The cause is not proven. What differed in the bad runs:

- `--a2dp-force-audio-cd`: 44.1 kHz for a 48 kHz song, so `mpg123` converted the rate;
- measurements running on the phone beside the music (`btmon`, `hcitool`);
- the chip's AFH channel assessment (`0x0C49 01`), switched on in some of them;
- lost bytes from the chip (below) earlier in the same session.

Not the cause, by listening or by test: distance, page scan, 921600 baud by itself, `mpg123` and the card, the
data rate, the radio (a PC read RSSI 0 and link quality 255), the way to the chip (900 KB without a wrong byte).
The time the chip takes to acknowledge packets (mean 8 ms, now and then 150 ms) says nothing about what is heard.

**Open.** (The overruns are solved, see 12.58.)
At 921600 baud the receive FIFO overruns now and then (once in 3700 blocks of 252 bytes, never in 1650 at
460800), and what follows is read as garbage. Twice the adapter was lost during music ("hardware error 0x20", then
the chip was back at 115200); both times at 921600, a connection is likely but not shown. `btbgb` does not
notice it. Also open: the phone's own address (now the chip's default), calls, sleep mode, the player.

## 12.58 Bluetooth: no more lost bytes at 921600 baud (trial kernel #255, 2026-12-28)

The receive overruns of 12.57 came from a missing pause signal. The UART's FIFO holds 64 bytes and interrupts at 32,
which leaves about 0.34 ms at 921600 baud. The UART can drop RTS by itself when the FIFO fills, on the same pin as
GPO_22: bit 18 of its control register (`HRTS_EN`) hands the pin over from the GPO, bits 20:19 set the level (8, 16,
32, 48 bytes), bit 21 inverts it (low = ready, as the chip wants). This is in the LPC32x0 manual, table 465. Symbian
left it on, with 32 bytes (register `0x0035E9D0`); Linux did not use it.

Test at 921600 baud: 248 bytes written to the chip and read back, with the receive interrupt held off for 5 ms at
every reply.

| Kernel, RTS by the UART | Rounds | Damaged | Most bytes in the FIFO |
|---|---|---|---|
| #254, off | 53 | 53 | 64 |
| #254, bits set by hand, 48 bytes | 517 | 0 | 49 |
| #254, bits set by hand, 32 bytes | 506 | 0 | 33 |
| #254, bits set by hand, 16 bytes | 470 | 0 | 17 |
| #255, set by the driver, 48 bytes | 682 | 0 | 49 |
| #255, interrupt not held off | 5925 | 0 | |

The chip stops within a byte. Patch 0126 switches it on together with CTS whenever the port has `CRTSCTS`, which
`btbgb` sets. A song of 186 s at 921600 baud then played clean, by ear, without an overrun or a hardware error.

Not shown: that the lost bytes caused the two lost adapters or the early gaps. `btbgb` still starts at 460800 baud
unless told otherwise. It recovers a lost adapter since 12.59.

## 12.59 Bluetooth: one start script, and a lost chip comes back (2026-12-28)

**`p1i-bt`** (`debian-overlay/usr/local/sbin/`): `start`, `connect`, `play FILE...`, `status`, `stop`. It starts
`bluetoothd`, `bluealsa` and `btbgb`, and connects the paired headphones, 10 to 15 s in all. It contacts paired
devices only. Nothing starts it at boot. Log: `/var/log/p1i-bt.log`. `play` sets the headphones to 44.1 or 48 kHz to
suit each song, so nothing is converted.

**Loudness** now sits in `bluealsa`, so it holds for every program, not just `mpg123`: its volume 11 of 127. Measured
with a tone of -35.0 dBFS, decoded again from the SBC packets sent: 127 leaves it at -35.0, 11 gives -70.8, 8 gives
-75.2 dBFS. So 11 is -35 to -36 dB (the tone is only 9 steps high there, so this is not exact). `bluealsa` keeps it for each
device. The headphones' own volume is lowered to 110 if it is above. If either cannot be read back, `play` refuses.

**A lost chip.** The chip restarts by itself, is back at 115200 baud without its patch, and the kernel's attempt to
reset it goes out at the old speed. `btbgb` now watches `hci0` and starts the chip again after

- a Hardware_Error event, or
- silence: something was sent and no event came for 4 s, nor an answer to Read_Local_Version after that. The question
  is asked once whenever traffic ends, since a dead chip's buffers fill before the next look at the counters.

It then runs the command given with `-x`, here `p1i-bt connect`. Tested on kernel #255:

| Fault | Noticed after | Headphones back after |
|---|---|---|
| Hardware_Error 0x20, put into the line discipline with `TIOCSTI` | 1 s | 13 s |
| chip reset with its reset line, during playback of silence | 12 s | 21 s |
| `bluetoothctl power off`, 13 s, `power on` | not taken for a loss | |

Not tested: a real fault of the chip, and headphones that go out of reach. The music does not go on by itself: the
player ends when its device disappears. `hciconfig hci0 noscan` of 12.57 is left out, since page scan made no
difference by ear and the headphones need it to connect by themselves.

## 12.60 Bluetooth off has to be told to the chip, or Wi-Fi stops working (2026-12-29)

After an evening with Bluetooth and a warm restart into #252, Wi-Fi found the access point (-21 dBm) and could not
join it: the BGW200 stayed at state 0x20, "no transmit done", then 0x07, and the access point saw nothing. Neither a
restart of the access point nor taking `wlan0` down and up helped, only a cold start through Symbian.

The two radio chips share the air. The BGB204 keeps the BGW200 from sending when it is fresh from its reset, and also
while it is held in reset, which is how `btbgb` used to leave it. When Symbian switches Bluetooth off, `erihci.dll`
sends `0xFC4A 01`, `0xFC4E 0F` (meaning unknown) and Write_Scan_Enable 0. Measured on #252, joining anew each time:

| Bluetooth chip | Joined |
|---|---|
| as Symbian left it | yes, after 3 s |
| reset pulse and HCI_Reset | no, 2 of 2 (16 s each) |
| held in reset | no, 1 of 1 |
| reset pulse, HCI_Reset and the three commands | yes, 3 of 3, after 3 to 5 s, once with the patch loaded |

`btbgb` now ends with this sequence instead of holding the chip in reset; `btbgb -o` does only that, and `p1i-bt stop`
calls it as well.

Without `0xFC4A 01` Wi-Fi is dead while Bluetooth is on: 0 of 5 pings, although `wpa_supplicant` still says COMPLETED.
Left up meanwhile, the BGW200 can hang ("module does not wake up") until `wlan0` goes down and up. The first version of
`p1i-bt` therefore took Wi-Fi down; 12.61 replaces that.

Open: the consumption of the chip in this state. Symbian's idle chip has its RTS high (GPI bit 22), ours low, so it may
sleep less deeply.

## 12.61 Bluetooth and Wi-Fi at the same time (2026-12-29)

Both work together. Symbian sends `0xFC4A 01` and `0xFC4E 0F` at the start of Bluetooth too (`erihci.dll`, function
`0xF82EC17A`). The chip takes them only while it has no connection, otherwise it answers 0x0C (command disallowed); the
setting survives HCI_Reset. So `btbgb` sends them before `hci0` exists, and `p1i-bt` leaves `wlan0` alone.

Only a reset pulse still blocks Wi-Fi, for about a second until the commands are in, and that can hang the BGW200. So
`btbgb` first tries HCI_Reset without a pulse, which is enough for a normal start and stop. If the pulse is needed (a lost
chip), it takes `wlan0` down before and up after, and `p1i-bt` has the DHCP client renew, which restores the routes.

Measured on #255, access point nearby, 5 pings per phase, DHCP client running:

| Phase | Pings answered |
|---|---|
| Wi-Fi alone | 5 of 5 |
| headphones connected | 5 of 5 |
| during 8 s of streaming (silence) | 5 of 5 |
| after an injected hardware error, headphones back after 25 s | 4 of 5 |
| after `p1i-bt stop` | 3 of 5 |

All three `wlan0` routes were there in each phase, and the BGW200 did not hang. In a run before with continuous pings about
10 were lost during the recovery, where `wlan0` goes down, and none at start and stop.

Music during a download: 12.62.

## 12.62 Music during a Wi-Fi download needs priority (2026-12-29)

A song of about 190 s with a download over Wi-Fi switched on and off: about 10 gaps by ear, the first near 40 s, where
the download began. The CPU was 50 % busy without the download and 84 to 92 % with it, at 170 to 330 KB/s. The test
script itself ran a burst of small programs every 15 s and wrote a line to the card, which fits the times of the gaps.

Measured with `btmon` (song muted with `mpg123 -f 1`, download running, disturbed every 3 s). The delay is that of
the chip's confirmation of each audio packet against the audio clock (RTP timestamps):

| Disturbance | Normal priority, max | `SCHED_FIFO` 10, max |
|---|---|---|
| no download, none | 85 ms | |
| none | 79 to 84 ms | 56 to 64 ms |
| a few small programs | 144 ms | 61 ms |
| the same and a line to the card | 162 ms | 63 ms |
| the same and `sync` | 223 ms | 63 ms |

So the shared radio is not the limit here (confirmation takes 23 to 34 ms in the median, 50 to 60 ms at 95 %, with or
without a download); the sound programs get the CPU too late. `p1i-bt` now starts bluealsa with `--io-rt-priority=10` and mpg123 with
`chrt -f 10`. The right column's last three rows are measured with that version.

The same song with this version, the download running throughout (about 165 KB/s) and the small programs with a line to
the card every 10 s: no gaps by ear. At most 64 ms late, apart from the very last packet at the song's end.

Other players have to ask for the priority themselves; fbshell's music player and tracker do.

BlueALSA is no sound card: a player reaches the headphones only by an ALSA device, and their volume by `bluealsa-cli`.
The device `bluealsa` changes the sample rate and the channels on the connection for a sound that has others (A2DP
Close, Set Configuration, Open). The JLab headphones reconnected at that, then only the left one played, or their music channel
was gone while the rest of the connection stayed, and "connect" then did nothing. So `asound.conf` has the device
`btheadphones`, fixed at 48 kHz and stereo, and `p1i-bt connect` starts over in that case. With the rate alone fixed, mono
MP3s still did it, and BlueALSA's volume was left at 16 on the left and 0 on the right; with both fixed, a recording of
mono, 8 kHz and 44.1 kHz files shows only Start and Suspend. Cost of converting 44.1 to 48 kHz, in
CPU: ALSA's `linear` 8 %, mpg123 `NtoM` 5 % (coarser), mpg123 `dirty` 29 %, ALSA `speexrate` 50 %; mpg123's default,
`fine`, is slower than real time, which may also explain gaps heard on 2026-12-28.

**Open: a loss of the headphones, seen once** (2026-12-29 ~13:48, by the user, between closing Music and playing in
Tracker; back by themselves about 28 s after Tracker was opened). It did not come back in a repeat of the same steps, and
the connection then held for over an hour, mostly idle. The reason is unknown: nothing recorded it. So `btbgb` now
prints each connection's start and end with the time and the HCI reason to `/var/log/p1i-bt.log` (the log before it is
kept as `.1`): 0x08 = the headphones are no longer heard, 0x13 = they ended it. 0x13 is also what a disconnection by
`bluetoothd` gives, since it closes the channels first and the headphones then hang up (tested).

### 12.63 Other headphones, and choosing between them

`p1i-bt search`, `pair`, `connect ADDRESS`, `forget` and `devices` do what 12.57 did by hand; fbshell's Settings has pages
for them. Tried with a second pair of headphones: found, paired with the PIN 0000 and connected in 22 s; changing from one
to the other takes about 15 s. With several paired, `connect` tries the ones used last first (`/var/lib/p1i-bt.last`).
Only one is connected at a time, since the ALSA device takes the one that connected last.

- **Search:** `hcitool inq`, 10 s, then a name request only to devices whose class says headset, hands-free, loudspeaker,
  headphones, portable, car or hi-fi audio. BlueZ's own discovery would ask every device nearby, TVs and phones too.
  During the search the headphones get about a third of the data (11 instead of 33 KB/s), so music breaks up.
- **Pairing:** the chip has no Secure Simple Pairing, so it is always a PIN: `bluetoothctl` as the agent answers it, and
  `btmgmt` pairs, since `bluetoothctl pair` knows only devices from BlueZ's own discovery.
- **Loudness:** the second pair does not offer its own volume (no AVRCP absolute volume), so it cannot be lowered to 110 of
  127 as the JLab's is. Only BlueALSA's level applies, 11 = -35 dB at the start.

## 12.64 Calls on Bluetooth headphones: the sound to them works (2026-12-29)

Sound that `aplay` plays goes through the DSP to Bluetooth headphones over a call link (SCO). Heard with the JLab GO
Sport+ on trial kernel #256. The headphones' microphone came with #257: 12.65.

    p1i-bt start
    bluealsa -B test -p hfp-ag -c -mSBC &         # and connect the hands-free profile (0000111e-...)
    ear-path.sh bluetooth                         # modem profile bt_hbh_6xx_call, route "Bluetooth"
    # open an SCO socket to the headphones and hold it
    aplay -D plughw:0,0 -r 8000 -c 1 ...

What it takes:

- **The output is message 70 = `0x0500`**, slot 0 of the PCM link on which the earpiece is slot 1 (`0x1500`). Symbian's
  own value for Bluetooth, `0x2500`, runs at full pace and is silent here. The rest is the earpiece's voice stream.
- **The modem's profile `bt_hbh_6xx_call`.** With `handset_call` the beeps came out of the phone.
- **Vendor command `0xFC07 01`**, which Symbian sends at the start of Bluetooth (`erihci.dll`). Without it the DSP plays at
  full pace, but nothing is heard. `btbgb` now sends it after its HCI_Reset; the resets that BlueZ adds do not undo it.
- **An open hands-free profile.** Without it the JLab ended the connection when the link opened.
- **A link without EDR packets.** The chip is Bluetooth 1.2, and Linux asked for EDR packets first, because the headphones
  know them: status 0x12, no second attempt. Patch 0127 skips that. The link opens in 0.1 s: eSCO EV3, 30 bytes per
  6 slots, when asked for by hand; an HV3 link opens too. Nothing of it passes the UART.

**The PCM clock can stop.** `0xFC07 01` sent after a call link had already been open since the chip's reset stopped the
clock of the shared lines, for the earpiece too: 0 or 1 DSP interrupts instead of about 190 a second, and `aplay` ends
with "Input/output error". HCI_Reset does not help, a pulse on BT_RST# does. That the earlier link is the cause is
inferred from all runs that fit (sent first: never; sent after a link: 2 of 2), not provoked on purpose. The chip does not
make the clock: the earpiece runs with the chip held in reset.

**A stream at full pace is no proof of sound.** Counting the interrupts (line `dsp` in `/proc/interrupts`) only shows that
the lines are clocked. Whether something reaches the headphones took an ear each time.

**The first seconds are lost.** With the first beep 3.5 s after the link opened, one group of beeps out of four was missing;
with 7.5 s all were there. A call should open the link while it still rings.

**Loudness so far:** the headphones' speaker gain (`+VGS`) 5 of 15, Playback Volume 20, beeps at 2600 and 5200 of 32767.
Quiet; to be raised in small steps.

The filter is neutral with Symbian's gain, 1619 / 512: the one in
`bt_hbh_6xx_vid.aat` is for one headset of Sony Ericsson's.

## 12.65 Calls on Bluetooth headphones: their microphone works too (2026-12-29)

With kernel #257 (patch 0129) a recording on the route "Bluetooth" has the voice from the headphones' microphone, while
sound plays to them: JLab GO Sport+, `+VGM` 15, Symbian's processing on, speech at 300 to 870 rms, 2 to 5 in a pause.

- **Message 7, slot 3 = type 6**, as for the phone's microphone, not 7 as in Symbian's tables. With 7 every sample is
  exactly 0, on slots 0 and 2, and for the phone's own microphone on slot 1 as well.
- Message 81 chooses the input: `0x0001` slot 0, the Bluetooth chip; `0x1001` slot 1, the phone's microphone. Slot 2 is
  empty. Its low half, `0x0001` or `0x0100` (Symbian uses both), makes no difference in the firmware.
- The DSP emulator shows types 6 and 7 as the same. It is **no proof for anything that touches the PCM input**.

**A test without headphones.** A PC with Bluetooth opens the call link to the phone, sends a tone and measures what comes
back. The PC has to be the caller, since it refuses calls from devices it does not know. With the processing off (FEV
halfword 5 = `0x0010`): 600 Hz from the PC arrived in the DSP at 4016 rms, 1000 Hz from the DSP at the PC.

**A silent recording needs a control.** Several runs blamed the chip because all slots were 0. The phone's own microphone,
recorded with the same hand-sent messages, was 0 as well: the messages were wrong, not the chip.

**Not the cause:** Symbian's other commands at the start of the chip, `0xFC29 04 00` and `0xFC2B 00 00 02` (accepted), and
the modem's `POWER_ON`. The microphone works without the two commands and with `POWER_ON 1`.

**Call sound over the UART instead** (SCO over HCI, without DSP and modem) did not work. The chip reports 0 buffers for
it. Vendor command `0xFC1D` takes only 0 or 1, probably a choice of the sound's path, but no sound packet came with either,
nor with `0xFC07 00` before it or Host_Buffer_Size sent. Sound packets sent to the chip make it fail within a second.

## 12.66 A call on Bluetooth headphones: `call.sh -B` (2026-12-29)

A call of 180 s between the P1i with the JLab GO Sport+ and a PC over USB: the voice from the headphones' microphone was
"clear enough" on the PC, the PC's voice clear in the headphones, no echo.

    p1i-bt start
    /root/mic/call.sh -B 192.168.7.1              # ends with Ctrl-C, or when the headphones are gone

- `p1i-bt call` starts a second `bluealsa` for the hands-free profile only, connects it, sets the gains (`+VGS` 5,
  `+VGM` 15) and holds the call link with `btsco` (`btsco.c`) until it is killed.
- `call.sh -B` sets the route, starts that, waits 6 s for the headphones to switch, and calls: about 13 s before the first
  sound. When the link is lost the call ends, as the driver refuses to change this route while something records.
- **Loudness:** Playback Volume 8 was a little too quiet, 11 is loud enough and clear; 11 is the default.
- No packet was lost either way (9000 to the PC), round trip up to 27 ms without the sound buffers, about 30% CPU on
  the phone.
- **8 dropouts** of the playback in the 180 s, spread over the call; the earpiece had about 1 a minute (12.41). Nobody
  noticed them. The cause is not known.

Not tried: other headphones, a call over Wi-Fi (the same 2.4 GHz band), changing to the earpiece during the call.

## 12.67 The DSP hands the processed music back (2026-12-29)

Music on Bluetooth headphones does not pass the DSP: the ARM encodes it. Symbian sent it through the DSP first and got it
back to encode (`suzifev.h`: "ARM_PCM1 playback on Music stream On primary speaker path+ARMPCM2_Uplink"). This works from
Linux, on kernel #257 beside the driver's own playback, with `dsptool` and `miccap`:

| Step | What | Values |
|---|---|---|
| 1 | message 117, buffer and format | `(0x3c40, 8)`: 48 kHz stereo; 0 is 8 kHz, anything else is refused (status 3) |
| 2 | FEV as playing, halfword 2 with `0x0020` | headphones: `0 0100 00a0 48b4 0 0` |
| 3 | read a half at each semaphore 7, then set PSEM 7 | halves of 960 bytes (5 ms) at shared `0x3c40` |

Taken off by the FEV without the bit. Message 117 has to be sent before each start.

The firmware copies what goes to the headphones' DAC, at the end of the chain, so the equalizer, the volume and the
conversion to 48 kHz are in it. A tone (1 kHz left, 2 kHz right, peak 8000) on the route "Headphones" with nothing
plugged in, 7 s each:

- 200 halves a second, none missing, silent or out of order, channels right, everything else 68 dB below the tone; a
  44.1 kHz file comes out at 48 kHz just as clean.
- Playback Volume 13 instead of 26 halves the level; "Mega Bass" changes it. At full volume the level would be about 5.6 dB
  below the file's (computed from volume 26).

Whether PSEM 7 is needed is not known. The driver's part and how it sounds: 12.68.

## 12.68 Music on Bluetooth headphones through the DSP, with its equalizer (2026-12-29)

    player -> hw:0,0 -> DSP (equalizer, filters, 48 kHz) -> hw:0,1 -> p1i-bt music -> btheadphones (SBC)

**Driver** (patch 0130, kernel #259): a second PCM device, "DSP Output", capture only, 48 kHz stereo, periods of whole
halves (5 ms).

- While it is open the route is "Headphones", as the copy is taken from that chain; a route set meanwhile is for
  afterwards. The phone's own amplifiers are off, and stay off after it closes until the running song ends: when the
  headphones are lost, nothing plays aloud.
- The volume is fixed at 78 of 100, whatever "Playback Volume" says: with "Mega Bass" (measured: +7 dB at 30 to 80 Hz, +5.6
  at 80 to 200, -2 in the middle, +2 at the top) the peaks of a loud song just fit. So it is quieter than the direct way.
- Refused (EBUSY) with a voice route, a microphone capture or the FM radio, and those while it is open.

Checked with tones: levels as computed, no phase jump at 44.1 and 48 kHz, also when opened during playback, after standby and
with the reader killed. 50 s of a song came out complete.

**`p1i-bt music`** passes it on. It says "playing" once the driver has the amplifiers off; a player must wait for that.

- The player on `hw:0,0` runs at normal priority. With real-time priority it fills the card's long buffer at the start and
  holds up what the kernel sends to the chip for 280 to 290 ms (2 of 2 starts; none without).
- `aplay` writes 2048 frames at a time: two full packets. With 75 ms periods there were about a fifth more packets, many of
  them part-filled.
- CPU: 51 % for the whole phone, direct 56 %.

fbshell's players use it when `/etc/fbshell/bluetooth.conf` has `card = /usr/local/sbin/p1i-bt music`; without the device
they play to the headphones directly.

**Gaps that were not from this.** In the first listening tests there were up to 10 gaps a minute, with the direct way too. A
`btmon` recording of one such minute: all 2904 packets complete, in order, the decoded sound without a jump against the song,
but about 11 times the headphones took nothing for 137 to 169 ms. Waits of 45 to 67 ms are normal and not heard. Later the
same evening there were none in 96 s, 170 s and 60 s with the same settings, and the user heard none. Cause not found; not
the DSP, the song, the clock (2 ppm), the phone's Wi-Fi chip, a Bluetooth search of the PC next to it, page scan, or
holding the phone. Holding the stream for 0.25 s at the start, for more reserve in the headphones, did not help.

Open: the first 5 ms of a second sound (12.53) come out of the DSP unattenuated, seen in these recordings; changing
the equalizer during playback makes a jump of about 3.5 times the level; the headphones once ended the connection by
themselves (reason 0x13) between two players and were back after a second.

## 13. File map

| Path | Relevance |
|---|---|
| `~/projects/se/rom_dump/mic/opa_watch_mictest.txt`, `opa_watch_recorder.txt` | OPA traces, including named settings and reused-buffer caveats |
| `~/projects/se/rom_dump/mic/dsptrace_*.log` | Existing raw-capture DSP traces |
| `~/projects/se/rom_dump/mic/opaiids.py`, `opaiids.txt` | IID-to-interface mapping from `OpaClient.dll` |
| `~/projects/se/rom_dump/mic/rec/` | External recordings of the loop monitor (12.9) |
| `~/projects/se/rom_dump/mic/mic.wav`, `mic_linux.wav` | Reported Symbian/Linux analogue microphone recordings |
| `~/projects/se/p1/z/Sys/Bin/OpaClient.dll` | Authoritative P1i OPA proxy signatures |
| `~/projects/se/p1/z/Sys/Bin/M3SAudioDevMgr.dll` | Audio command implementations and profile paths |
| `/media/illantalex/WorkData/projects/p1/z_unpacked/SemcVoIPAudioApi.dll` | Full-duplex application media-stream creation |
| `~/projects/se/private/10202be9/1020867A.txt` | Acoustic combinations, including handset VoIP and farfield GSM routes |
| `~/projects/se/private/10200B19/AATFiles/handset_call.aat`, `u_handset.aat` | 8 kHz primary/uplink configuration |
| `~/projects/se/private/102030fe/suzifev.h` | Generated DSP FEV capabilities and row qualification |
| `~/projects/se/p1/P1_schematics/BCT1E0.pdf` | Analogue endpoints and PCM1/PCM2 wiring |
| `/media/illantalex/WorkData/projects/p1/m600fw/` | Supporting M600 CCPU/APF evidence |
| `/media/illantalex/WorkData/projects/p1/linux_handover/` | regprobe, handover, mictest and trace tooling |
| `~/projects/se/p1/z/Sys/Bin/ccpustorage.dll` | `CCcpuApfControl`: profile loads and named settings (12.24) |
| `p1i_kernel/linux/drivers/misc/db2001-modem.c` | The modem line's driver (12.43) |
| `p1i_kernel/db2001modem/` | The modem service: all OPA calls from Linux (12.42) |
| `p1i_kernel/rootfs/root/opa.sh`, `p1imodem.c` | OPA/CAIF tools from before it, for experiments |
| `p1i_kernel/rootfs/root/mic-loop.sh`, `opa-apf.sh`, `opa-profile.sh` | Microphone loop from Linux with this boot's callback (12.24) |
| `p1i_kernel/linux/sound/arm/pnx4008-dsp.c` | Current ALSA/DSP ownership and capture/playback restrictions |
| `p1i_kernel/btsco.c` | Opens a call link to Bluetooth headphones and holds it, for `p1i-bt call` (12.66) |
| `p1i_kernel/btbgb.c` | Starts the Bluetooth chip as hci0 and starts it again when it is lost (12.57, 12.59, 12.61, 12.64) |
| `p1i_kernel/debian-overlay/usr/local/sbin/p1i-bt` | Bluetooth headphones: start, connect, play, stop (12.59), search, pair, forget (12.63), music through the DSP (12.68) |
| `p1i_kernel/dsptool.c`, `NOTES-dsp.md` | DSP tooling and shared-memory/message background |
