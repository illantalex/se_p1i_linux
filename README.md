# Linux for the Sony Ericsson P1i

Kernel patches, configuration, device tree and initramfs for running mainline **Linux 6.1** on
the **Sony Ericsson P1i** (UIQ 3 smartphone, NXP PNX4008, ARM926EJ-S at 208 MHz, 128 MB RAM).

Linux is started from a running Symbian by
[se_p1i_linux_handover](https://github.com/illantalex/se_p1i_linux_handover): a Symbian app
and kernel driver hand the machine to a bare-metal stub, which jumps to the kernel built
here. No reflashing; `reboot` returns to Symbian.

## What works

| | |
|---|---|
| Display | framebuffer console (240x320, 30x20 text), Symbian's display setup kept (`simple-framebuffer`) |
| Keypad | full QWERTZ keyboard, side keys, camera key, jog dial (Up/Down/Enter); shell on `tty1` typed through `p1ikbd` (below) |
| Backlights | display (PWM, 8 levels) and keypad; camera-flash LED as a torch (STCF03, 8 levels up to 114 mA, the most Symbian uses for a steady light) |
| Core | interrupts (MIC/SIC1/SIC2), tickless MSTIM clocksource/clockevent, watchdog reboot |
| Buses | I2C1/I2C2, SoC GPIO, STMPE801 GPIO expander |
| Sound | ALSA playback, 8-48 kHz stereo, through the audio DSP on a stream Symbian started (headphones; see the handover's README) |
| FM radio | Si4703 tuner (`/dev/radio0`, `fm.sh`), its audio through the DSP to speaker or headphones, switchable with ALSA playback (below) |
| Cameras | the main 3 megapixel camera (`/dev/video1`): viewfinder up to 320x240, autofocus, JPEG photos up to 2048x1536, flash; the small video-call camera (`/dev/video0`): 176x144 and 128x96 at 12 frames a second (below) |
| Touchscreen | `lpc32xx_ts` (`/dev/input/event1`) |
| RTC | the SoC RTC Symbian keeps running (UTC), set from NTP |
| Memory Stick | Memory Stick Micro slot read/write (`/dev/mspblk0p1`, FAT), 4-bit mode: reads 7.8 MB/s by DMA, writes ~2 MB/s (NOTES-memory-stick-usb.md) |
| Debian | trixie armel (sysvinit) from the Memory Stick's Linux partition, root shells on the display and serial console; ~12 MB RAM used at idle |
| USB | device mode on the Fast-Port connector: Ethernet gadget (CDC ECM, 12 Mbit/s), phone 192.168.7.2; `pc-usbnet.sh` on the PC shares its internet connection |
| USB host | OHCI (full speed) on the Fast-Port, switched to and from device mode by what is plugged in (`p1iusb`, below); tested: SIMCom A7672E LTE modem (RNDIS + AT ports), 6.7 Mbit/s download |
| Battery | `/sys/class/power_supply/battery`: level, state, voltage, current, charge. Only the modem can measure it, so `db2001modem` passes its values to the kernel (driver `user_battery`, `/dev/user-battery`). Near 80% the modem pauses charging by itself for a while: the state is then "Not charging". `db2001modem status` also tells USB from a wall charger (`charger=`) |
| Serial | 8250 console on UART6 (optional, needs soldering), UART5 |
| Wi-Fi | Philips BGW200 (802.11b only): `wlan0`, scan, open and WPA2-PSK (CCMP) networks through `wpa_supplicant`; ~450 KB/s each way, ping ~4 ms; polling (below) |
| Bluetooth | Philips BGB204 (Bluetooth 1.2) as `hci0`, started by hand with `p1i-bt start`: music to Bluetooth headphones (A2DP) with BlueZ and bluez-alsa, also through the DSP with its equalizer (`p1i-bt music`, 12.68); experimental; calls with sound both ways through the DSP, `call.sh -B` (NOTES-modem-audio.md 12.64 to 12.66); Wi-Fi works at the same time |

Not yet: calls and data over the phone's own mobile network (of the GSM baseband only the battery, power
key, LED and sound services are used), changing the processor's speed, and Linux's suspend.
Deep sleep while the display is off works (`pnx4008-idle`, see "Hardware notes"), and so does 3D graphics (`gles/`).
The kernel does not initialise the display controller or the panel itself, so it relies on starting from Symbian.

## Repository layout

| Path | What |
|---|---|
| `patches/` | The kernel changes, 154 patches on Linux 6.1.2 (drivers, Kconfig, device tree) |
| `NOTES-memory-stick-usb.md` | Card reading by DMA, the USB stalls, moving to a bigger card: findings and measurements |
| `NOTES-powervr-mbx.md` | The PowerVR MBX Lite graphics core: the kernel driver, registers, 2D commands, 3D frames, speed, how it works with the display |
| `NOTES-crypto-unit.md` | The crypto unit: registers, AES, the random number generator and its driver |
| `p1i.config` | Kernel config fragment, applied with `KCONFIG_ALLCONFIG` on top of `allnoconfig` |
| `dts/pnx4008-p1i.dts` | Board device tree (the copy to edit; `build.sh` syncs it into `linux/`) |
| `dts/pnx4008-p1i-host.dts` | The same with the Fast-Port as USB host only (no switching) |
| `busybox.config` | BusyBox 1.37.0: static, armel glibc |
| `rootfs/` | `inittab` (shells on `ttyS0` and `tty1`), `rcS`, `root/regdump.sh` |
| `initramfs.list` | Initramfs entries that need root to create (`/dev/console`) |
| `gpiod-multi.c`, `memdump.c`, `evdump.c`, `p1ikbd.c`, `p1iusb.c`, `dsptool.c`, `miccap.c` | One static multi-call binary: libgpiod tools, a `/dev/mem` dumper, an input-event viewer, the keypad daemon, the Fast-Port USB switch with the LTE modem's network, audio DSP experiments, raw microphone capture |
| `btbgb.c` | Starts the Bluetooth chip (Philips BGB204 on UART7) as `hci0`: reset, baud rate, firmware patch, line discipline, restart when the chip is lost; built on its own. Experimental, see NOTES-modem-audio.md 12.57 to 12.63 |
| `btsco.c` | Opens a call link to Bluetooth headphones and holds it, for `p1i-bt call`; built on its own, goes to `/usr/local/sbin` |
| `bgwtool.c` | WLAN (Philips BGW200 on SPI1) from user space, the reference for the kernel driver: firmware boot, Init, scan, connect, WPA2; built on its own, used by `rootfs/root/wlanboot.sh`; not usable while the `bgw200` driver has the module |
| `p1icrypt/` | Test of the crypto unit from user space: AES, speed, random numbers; with a simulated unit for the PC; `algtest` uses the AES driver; built on its own, see NOTES-crypto-unit.md |
| `mbx2d/` | Tests of the graphics core's 2D part (fill and copy) from user space, with a simulated chip for the PC; built on its own, see NOTES-powervr-mbx.md |
| `mbx3d/` | The same for the 3D part: triangles and a cube with textures, also on the display; with `-DDRM` through the kernel driver, with tests of the driver |
| `gles/` | OpenGL ES 1.1 and EGL on the kernel driver, with tests on the PC and demos |
| `quake/` | Quake (TyrQuake) on `gles/` and the floating point unit; the game's data is not included |
| `p1i-camera-settings.py` | Makes the small camera's settings file out of a copy of the phone's own ROM (see "Cameras") |
| `initramfs-init.sh` | `/init`: switches to a Linux root on the Memory Stick (partition 2) if there is one, else runs the BusyBox system |
| `mkdebian.sh` | Builds a minimal Debian armel root (sysvinit) as a tarball, on the PC |
| `docker-build.sh`, `docker/` | The same builds in a container: only Docker needed on the PC |
| `debian-overlay/` | Files `mkdebian.sh` adds to Debian: the boot hook for `p1iusb`, `p1i-bt` (Bluetooth headphones), `asound.conf` (ALSA's rate converter, the device for Bluetooth headphones) |
| `capture.sh` | Runs a command on the phone's serial shell and saves the output on the PC |
| `pc-usbnet.sh` | On the PC: addresses and NAT for the phone's USB network |
| `sendfile.sh` | Copies a file from the PC to the phone over the serial shell (base64, md5-checked) |
| `build.sh` | Builds everything into `build/zImage-p1i` |

Kernel patches, in short:

- new drivers: PNX4008 MSTIM timer, PNX4008 Memory Stick host, PNX4008 USB clocks, ST STCF03 flash LED, jog dial,
  Philips BGW200 WLAN module (cfg80211);
- `lpc32xx` irqchip, GPIO, PWM, key scanner, `i2c-pnx` and the PNX4008 watchdog enabled for
  ARMv5 multiplatform (the PNX4008 shares these blocks with the LPC32xx, but
  `ARCH_LPC32XX` itself does not boot here);
- fixes: `pwm-lpc32xx` NULL dereference at probe, `stmpe-i2c` without an interrupt, an
  interrupt storm from a stuck receive timeout on the 8250 UART (stalled the boot until a
  character arrived on the serial line);
- `arch/arm/boot/dts/pnx4008-p1i.dts`.

## Typing on the keypad

`p1ikbd` (started by `rcS`) turns the keypad into console input the way Symbian does:

| Key | Gives |
|---|---|
| Shift, Alt | apply to the next key; twice = Caps / Alt lock; a third press unlocks |
| Alt + key | the symbol or red digit printed on the key (`@ / : ? ( ) ' + - ! * #`, `1`-`9`, Space = `0`) |
| `.` | tapped again within a second, cycles through `` , ? ! _ \ \| ~ ` ^ & % $ " ; = < > [ ] { } # * @ / : ' ( ) + - `` |
| Back | Ctrl-C; Shift + Back = Ctrl-D |
| Shift, then Alt | Ctrl for the next key (e.g. Ctrl-Z) |
| `@` side key | Tab |
| arrows, jog dial | cursor keys; jog press = Enter |
| camera key | half pressed F11, fully pressed F12 (used by fbshell's camera app) |
| held key | repeats after 0.5 s, 30 per second (not Shift, Alt or the `.` multi-tap) |

While [fbshell](https://github.com/illantalex/fbshell) runs, which it sees by the file `/run/fbshell-keys`,
also these:

| Key | Gives |
|---|---|
| Alt + jog dial | louder, quieter (Alt + Up / Down): with Alt held, or pressed once before and then as long as the dial keeps turning |
| Shift, then Space | the next language |
| held letter | in languages with more letters than keys: F13 every 0.7 s, for another letter |

It grabs the input devices, so stop it (`killall p1ikbd`) before using `evdump`.

## Building

### With Docker

Only Docker is needed on the PC; `docker-build.sh` builds the image from `docker/Dockerfile`
(Debian trixie with both ARM toolchains, the kernel build tools, mmdebstrap and qemu) and
runs the native scripts below inside it, on this checkout:

```sh
./docker-build.sh                    # build/zImage-p1i: kernel, initramfs, tools
./docker-build.sh debian             # debian-armel-trixie.tar.gz (see "Debian on the Memory Stick")
./docker-build.sh payload ../linux_handover   # p1i_linux.bin in the handover project
./docker-build.sh shell              # a shell in the build environment
```

The Debian root runs in a privileged container: mmdebstrap runs the armel packages' scripts
under qemu, through the host kernel's `binfmt_misc`. If the host has no qemu-arm handler,
`docker/binfmt.sh` registers the image's (until the host reboots). With
`SSH_PUBKEY=~/.ssh/id_ed25519.pub ./docker-build.sh debian` that key logs in as root over SSH.

What the build cannot provide, because it is not ours to distribute:

- the audio DSP images and the WLAN firmware: the handover app copies them from the
  phone's ROM to the card (`D:\other\firmware\`) at every handover, and Linux's init puts
  them into `/lib/firmware` (see below);
- the settings of the small camera: `p1i-camera-settings.py` makes them from a copy of the
  phone's own ROM (see "Cameras");
- the handover's Symbian app (`linuxhandover.sisx`): it needs the UIQ 3.1 SDK, the CSL ARM
  toolchain and ActivePerl from a Windows install (see the handover project's README). The
  bare-metal payload it loads, `p1i_linux.bin`, is built here (`payload` above).

### Native

Needs `arm-none-eabi-gcc` (kernel), `arm-linux-gnueabi-gcc` (armel glibc, for BusyBox and
libgpiod), and the usual kernel build tools.

```sh
./build.sh
```

The first run downloads Linux 6.1.2, BusyBox 1.37.0 and libgpiod 2.2.5 (checksums verified),
unpacks the kernel into `linux/` as a git repository and applies `patches/` on a branch
`p1i`. The result is `build/zImage-p1i`: the zImage with the device tree appended and the
initramfs built in.

Proprietary firmware is not part of this repository. The handover app copies it from
Symbian's ROM to the card's `other/firmware/` (only files that are missing or changed): the
audio DSP images from `Z:\private\10200B19\` to `p1i-dsp/`, the WLAN firmware from
`Z:\resource\`. At boot, `/init` copies that directory into `/lib/firmware`, both in the
initramfs and on the Debian root. The DSP driver is built in and reads its two modules
before the card is mounted, so it only sees them in the initramfs itself: if a local
`firmware/` directory exists, `build.sh` builds it in as `/lib/firmware` (only needed after
a kexec from a kernel without the DSP memory reservation; otherwise Symbian's copy in RAM is
used).

To boot it, copy `build/zImage-p1i` into the handover project's `baremetal/`, run
`./build-linux.sh payload` there (or `./docker-build.sh payload HANDOVER_DIR`), and copy the
resulting `p1i_linux.bin` to `D:\other\p1i_linux.bin` on the phone (see the handover README).

When changing the kernel, commit in `linux/` and refresh the series:

```sh
rm patches/*.patch && git -C linux format-patch -o ../patches v6.1.2..p1i
```

## Cameras

Both cameras share one driver, `pnx4008-camera`, and one connection to the processor, so only
one of them can stream at a time; the other then reports "Device or resource busy".

### Main camera

`/dev/video1`, 3 megapixels with autofocus, behind an image processor of its own (Motion
MV9319), which also makes the JPEG files. It needs no settings file. A full-size photo:

    v4l2-ctl -d /dev/video1 --set-fmt-video=width=2048,height=1536,pixelformat=JPEG \
        --stream-mmap=1 --stream-count=1 --stream-to=photo.jpg

That takes about 5 seconds from power-off: the driver waits for the automatic exposure and
focuses before it takes the photo. Out of a running viewfinder that is already in focus it
is 1 to 2 seconds.

| Format | Sizes |
|---|---|
| JPEG | 2048x1536, 1600x1200, 1280x960, 1152x864, 1024x768, 800x600, 640x480 |
| NV12, 14 to 17 frames a second (measured indoors) | 320x240, 176x144, 144x176, 160x120, 128x96, 96x128 |

Controls: `brightness`, `contrast`, `white_balance_auto_preset` (1 automatic, 2 tungsten,
3 fluorescent, 6 daylight, 8 cloudy), `zoom_absolute` (0 to 21, less for large photos, none
at 2048x1536), `compression_quality`, `auto_focus_start` and `auto_focus_status`. The camera
stays on for up to 5 seconds between two streams while a program keeps it open, so that a
viewfinder can turn into a photo.

The flash is off unless a program asks for it:

    v4l2-ctl -d /dev/video1 -c led_mode=1        # 0: off again

It then lights for the first photo of a stream, from one frame before the photo to its end
(0.2 s in good light, 0.8 s in poor light), and the setting stays until it is changed.
`intensity_flash_mode` is the current in mA (97 to 471), `strobe_timeout` the longest time in
microseconds (up to 1 s, kept by the LED's driver chip by itself), and `faults` says why a
flash was cut short or left out, for example because the LED is too hot. The camera measures
the light before the flash, so very near objects can come out too bright. The kernel does not
know the battery's level: a program should not use the flash when it is low.

### Small camera

The video-call camera, an OmniVision OV6680, is `/dev/video0`: NV12, 176x144 or 128x96, 12
frames a second. It has power only while a program is streaming.

Its register values are Sony Ericsson's and not in this repository. Make them once from a
copy of your own phone's ROM (as it lies in memory from 0xf8000000 on) and put them on the
card, from where `/init` copies them to `/lib/firmware` at every start:

    ./p1i-camera-settings.py rom.bin ov6680.bin
    # to the card as other/firmware/p1i-camera/ov6680.bin; do not publish it

Without that file the small camera stays off and the kernel log says what is missing. A picture,
after 30 frames for the automatic exposure:

    v4l2-ctl -d /dev/video0 --set-fmt-video=width=176,height=144,pixelformat=NV12 \
        --stream-mmap --stream-skip=30 --stream-count=1 --stream-to=picture.nv12

The control `test_pattern` lays colour bars over the picture; it does not replace it.

## FM radio

The headset cable is the antenna and shares the Fast-Port with USB: use the serial console,
Wi-Fi or the phone's own UI ([fbshell](https://github.com/illantalex/fbshell)'s FM radio).
The Si4703 is tuned through `/dev/radio0` (`/root/fm.sh on 99.3`, `seek`, `tune MHz`,
`info`, `off`); its audio goes through the codec's line input and the audio DSP.

The ALSA control `Audio Source` switches the DSP's music path between ALSA playback (`PCM`)
and the radio (`FM`), after any handover: the driver sets up line in as Symbian's FM radio
does (slot 2 as line in, the codec input register, capture at 48 kHz) and wakes the DSP from
standby first; it stays awake while `FM` is selected.

    /root/fm.sh on 99.3
    amixer -c 0 cset name='Audio Source' FM
    amixer -c 0 cset name='Playback Route' Headphones     # or Speaker
    amixer -c 0 cset name='Audio Source' PCM              # before playing music again

Playback is refused while `FM` is selected.

The earpiece hangs on the modem's chip, so the modem is set up along with the route (nothing may be
playing or recording meanwhile; needs `other/opa_apf.txt` from this start's handover):

    /root/mic/ear-path.sh on
    aplay -D plughw:0,0 speech.wav                        # 8 kHz mono, converted by plughw
    mpg123 -m -r 8000 -e s16 -o alsa -a plughw:0,0 song.mp3
    /root/mic/ear-path.sh speaker                         # the loudspeaker, as in a hands-free call
    /root/mic/ear-path.sh headset                         # a wired headset and its microphone
    /root/mic/ear-path.sh bluetooth                       # Bluetooth headphones with a call link open
    /root/mic/ear-path.sh off                             # back to the route before

The modem's side of it is done by `db2001modem`, the service that owns the line to the modem (battery, power
key, LEDs, radio, earpiece). It starts at boot; `db2001modem status` shows what it knows, and
`db2001modem/test.py` tests it on the PC against a simulated modem. The kernel driver under it
(`/dev/db2001-modem`) sends whole frames and keeps the modem's wake-up rules;
`db2001modem/drivertest/vmtest.sh` tests both in virtual machines.

The earpiece is loud since patch 0101: start at `Playback Volume` 2 before holding it to the ear.

The microphone works there too, also while playing (mono, 8 kHz only; with the
other routes also 16, 24 and 48 kHz):

    arecord -D hw:0,0 -f S16_LE -r 8000 -c 1 -d 10 me.wav

The FM radio is refused while `Earpiece`, `Speakerphone` or `Headset` is selected.
While it plays (`Audio Source` `FM`), the capture device records it instead of the
microphone, 48 kHz stereo only (`-r 48000 -c 2`).

Two sounds can play at once, such as a tone during music: a second player gets the
DSP's second input by itself, and during a call the driver mixes the two. Not together
with the radio or a recording outside a call ("busy").
`debian-overlay/etc/asound.conf` selects a fast rate converter for it.

`Equalizer` has Symbian's eleven settings, from `Normal` to `Mega Bass`; the DSP does the
filtering:

    amixer -c0 cset name='Equalizer' 'Mega Bass'

A test call between the phone and the PC over USB (`p1icall.c`; not encrypted):

    ./p1icall-pc -a pulse 192.168.7.2                     # on the PC, with headphones
    /root/mic/call.sh 192.168.7.1                         # on the phone, at volume 8; Ctrl-C ends it
    /root/mic/call.sh -B 192.168.7.1                      # the same on Bluetooth headphones ("p1i-bt start" first)

## Wi-Fi

The WLAN module is a Philips BGW200 on SPI1, driven by `bgw200` (cfg80211, the module does
its own MAC). Its firmware, `PhgSA2443_boot.bin` and `PhgSA2443_firmware.bin` from Symbian's
`Z:\resource`, reaches `/lib/firmware` through the card (see "Building"). The
module gets power and its firmware when `wlan0` goes up (about 1 s) and is off while it is
down. WPA2-PSK runs in `wpa_supplicant` (`apt install wpasupplicant iw`):

    ip link set wlan0 up
    wpa_supplicant -B -i wlan0 -c /etc/wpa_supplicant/wlan0.conf
    ip addr add 192.168.50.2/24 dev wlan0      # or a DHCP client

Power save is on by default: while associated, the module dozes 200 ms after the last frame
(the access point keeps frames for it until the next beacon) and is woken before anything is
sent, which adds up to a beacon interval to the first ping. In standby with the display off
the phone then draws about 31 mA, against 160 mA with `iw dev wlan0 set power_save off`
and 23 mA with `wlan0` down. The driver's `ps_timeout_ms` parameter sets the delay.

When the access point goes away without a word, the module reports state `0x07` after about 3 s
and `wpa_supplicant` looks for it again (since kernel #247; before, the phone stayed "connected"
and the module at full power, about 200 mA). Five refused power save requests in a row count as
a lost connection too.

Now and then the module hangs: it does not wake up from power save any more (and the access point
still shows the phone as connected), or it answers no commands after a join that got stuck. Since
kernel #305 the driver notices that after three wake-ups or two commands, takes the module's power
away and loads its firmware again; `wpa_supplicant` joins again and the phone is back after about
8 s ("starting the module again" in the kernel log). Before, it took `wlan0` down and up by hand.
If one second without power is not enough, the next try gives it 30 s: a module that loses its
power while it dozes keeps part of its state for about 10 s. To test it:
`echo 3 > /sys/module/bgw200/parameters/fail_wakes`, with some traffic.

The module is 802.11b only, so access points that offer only g/n rates stay invisible. Only
CCMP is supported (no TKIP, WEP or WPA3). The driver polls the module from a kernel thread
(1 ms while there is traffic, 20 ms when idle, about 0.4% CPU); `bgw200.debug=1` logs the
module's states and messages.

## USB host: LTE modem

The USB block runs either as device (the USB network to the PC) or as host; both drivers
are in the kernel, only one is bound. The phone starts as device, and `p1iusb`
(started from `/etc/boot.d/usb`) watches the USB transceiver every 2 s:

- device -> host when nothing supplies VBUS (neither VBUS valid nor session valid, and the
  device controller is not charging from a VBUS session) but D+ is pulled up: a
  self-powered device was plugged in;
- host -> device as soon as VBUS appears (a PC), or after 30 s with nothing attached;
- after a switch the mode is held for 10 s; the gadget's `usb0` gets its address and route
  again when device mode comes back. Switches are logged in `/run/p1i-usbmode.log`.

Without a cable the USB PLL and the 13 MHz main oscillator are off, and run only for a moment
while the transceiver is read; that saves about 1.1 mA (16.6 mA with the display and the
modem's radio off). Any access to the USB block without its clock hangs the bus.

Device is the default because the host keeps STOP mode off. It needs a kernel whose device
tree has the host node (older kernels: the hook does nothing). For host mode from the
start, `DTB=pnx4008-p1i-host ./kexec-deploy.sh` boots the host-only variant.

The Fast-Port does not supply VBUS, so the device needs its own power. Tested with a
SIMCom A7672E board on an 18650 cell, cabled with the SE USB cable and a micro-USB OTG
adapter: the modem only enables its USB with VBUS present (3.0 V or more), so its micro-USB
VBUS is fed from the cell through 1 kOhm, and the phone's VBUS contact is insulated. It shows
up as `usb0` (RNDIS) and `ttyUSB0`-`ttyUSB3` (AT commands on `ttyUSB1`). `p1iusb`
also waits for the modem's interface and runs `udhcpc`
on it (the modem hands out 192.168.0.100, gateway 192.168.0.1; DNS stays as in
`/etc/resolv.conf`), again after a replug; the clock is set by NTP over it.

Measured: 6.7 Mbit/s down and 4.5 up over plain HTTP (busybox's TLS manages about 1 Mbit/s),
ping 25-170 ms. The host keeps the SoC out of STOP mode (STOP kills it), so with the display
off the phone draws about 35 mA instead of 19 mA. With VBUS from its own cell, the modem
does not recover from a pulled cable or a host restart by itself: switch it off and on
(`p1iusb` goes back to device mode after 30 s and to host again once it attaches).

## Debian on the Memory Stick

The card can hold a Linux root on a second partition next to Symbian's FAT16. Symbian only
accepts a partition table whose first entry has the boot flag and keeps working with a second
partition behind it, but its "format memory card" rewrites the whole card (deleting the Linux
partition). Partitioning is done from Linux on the phone, since over USB Symbian only exports
the FAT partition.

1. On the PC: `./docker-build.sh debian` (or natively `sudo ./mkdebian.sh`, which needs
   `mmdebstrap` and qemu ARM emulation) and copy the resulting `debian-armel-trixie.tar.gz`
   to the card. It has SSH (root by key: `SSH_PUBKEY`), kexec-tools, the audio and Wi-Fi
   tools, a 128 MB swap file, and the files from `debian-overlay/` (USB device/host switch,
   LTE modem network). The phone's own tools come from the initramfs, which copies them to
   `/usr/local/bin` at every boot.
2. On the phone, with the Linux partition at `/dev/mspblk0p2`:
   `mount /dev/mspblk0p2 /newroot && mkdir -p /tmp/card && mount /dev/mspblk0p1 /tmp/card &&
   tar -xzf /tmp/card/debian-armel-trixie.tar.gz -C /newroot && sync`
3. Reboot: `/init` finds `/sbin/init` on partition 2 and switches to Debian, with root shells
   on the display and the serial console. An empty file `other/noroot` on the card keeps the
   BusyBox system instead.

## Hardware notes

The device tree is commented with what was verified on the phone and how: interrupt lines,
clocks, GPIO assignments (from the service schematics), I2C devices, key matrix, display
memory layout. A few things that matter when porting further:

- Interrupt lines differ from the LPC32xx: UART5 = MIC 9, UART6 = MIC 10, I2C1/I2C2 =
  SIC1 19/18, MSTIM = MIC 27, key scanner = SIC1 22, GPIO_00 = SIC2 0.
- There is no clock driver: all clocks are fixed-rate (HCLK 104 MHz, peripheral clock 13
  MHz, 32.768 kHz). The handover stub turns on the UART and I2C clocks.
- glibc 2.43 armel uses the 32-bit time syscalls, so `CONFIG_COMPAT_32BIT_TIME` must stay on
  (without it `sleep` returns at once and BusyBox init spins).
- The display controller (DUM) refreshes the panel from Symbian's framebuffer at
  `0x81000000` by itself whenever it is written, so a reserved region plus
  `simple-framebuffer` is enough.
- STOP mode (`pnx4008-idle`, only with the display off) stops UART3's clock, and the modem's
  frames were lost then. So `db2001-modem` keeps idle out of STOP around its own frames, and
  `pnx4008-idle` stays out of it while the UART receives (the modem also sends unasked; its
  first start bit ends STOP). Before that, the power key was no longer reported after a few
  minutes on battery; now it still works after 6.5 hours. The keypad wakes the phone too, which
  [fbshell](https://github.com/illantalex/fbshell) uses: any key brings the display back on
  its lock screen.
- The earpiece and the built-in microphone hang on the modem's analog chip (N2000), not on
  the SoC's codec. For a capture Symbian has the modem loop the microphone to its line
  output (`HIFI_ALOOP`), which feeds the codec's line input (as the FM radio does); the DSP
  then writes 8 kHz samples to its shared buffer at 0x2E00, two halves of 40 samples, with
  semaphore 6 for each. Linux cannot set that up itself yet: after a handover with
  linuxhandover's `micstream.txt` the capture keeps running, the DSP driver leaves it alone,
  and both `miccap` and the ALSA capture device record it
  (`arecord -D hw:0,0 -f S16_LE -r 8000 -c 1`; playback is refused meanwhile).
- After 10 s of silence the DSP driver puts the DSP into standby as Symbian does (PLLs off,
  so the SoC can use STOP mode) and resumes it on the next open without a reset, so the DSP
  keeps what Symbian set up at boot: PLL and clocks on in `dspextension`'s order first, then
  the resume message 3 (2). Sent before the clocks, as Symbian's `dspcontrolldd` does, or
  with DSP semaphores left pending in standby, it went unanswered. A full restart on the
  firmware in the DSP stays the fallback (`snd_pnx4008_dsp.wake_resume=0` forces it).

## Licence

GPL-2.0, see [LICENSE](LICENSE). The patches apply to the Linux kernel; BusyBox and libgpiod
are downloaded and built under their own licences.
