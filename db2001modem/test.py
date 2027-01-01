#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""db2001modem on a PC against a simulated modem. Nothing here touches a phone.

  test.py OPA_TXT OPA_APF_TXT [REAL_LOG] [-k WORD]

OPA_TXT, OPA_APF_TXT: the files linuxhandover writes (they stay out of the repository).
REAL_LOG: "p1imodem calls" output of a real earpiece on, "=====", off: the frames must match.

The line's rules are the driver's: drivertest/ tests those, and this service on top of the real
driver, in a virtual machine.
"""
import os, re, shutil, signal, socket, struct, subprocess, sys, tempfile, threading, time

here = os.path.dirname(os.path.abspath(__file__))
args = sys.argv[1:]
only = args.pop(args.index("-k") + 1) if "-k" in args else ""
args = [os.path.abspath(a) for a in args if a != "-k"]
OPA, APF, REAL = (args + [None])[:3]
BIN = os.path.join(tempfile.mkdtemp(prefix="db2001modem"), "db2001modem")
subprocess.check_call("gcc -DSIM -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror "
                      "-o %s %s/*.c" % (BIN, here), shell=True)


def fcs(b):
    f = 0xffff
    for c in b:
        f ^= c
        for _ in range(8):
            f = (f >> 1) ^ 0x8408 if f & 1 else f >> 1
    return f


def frame(p):
    return struct.pack("<H", len(p) + 2) + p + struct.pack("<H", fcs(p))


def notification(obj, method, *vals):
    a = b"".join(struct.pack("<I", v) for v in vals)
    return b"\x16\0" + struct.pack("<IIII", 12, obj, len(a) + 4, method) + a



def accessory(obj, reading):
    return b"\x16\0" + struct.pack("<IIII", 12, obj, 9, 3) + bytes([reading, 0, 0, 0, 0])


class Modem(threading.Thread):
    """the driver and the modem behind it: whole frames in, answers out"""

    def __init__(self, root):
        super().__init__(daemon=True)
        self.l = socket.socket(socket.AF_UNIX)
        cwd = os.getcwd(); os.chdir(root); self.l.bind("wire.sock"); os.chdir(cwd)
        self.l.listen(1)
        self.l.settimeout(0)
        self.frames, self.broken, self.to_send = [], [], []
        self.lose = 0           # requests to leave without an answer
        self.status = 0         # of the replies
        self.delay = 0.012      # reply after the frame
        self.linkerr = False    # answer with that, and with nothing any more
        self.record = bytearray(63)
        self.record[40] = 80
        self.end = False

    def out(self, p):
        try:
            self.c.send(p if isinstance(p, bytearray) else frame(p))
        except OSError:
            pass

    def answer(self, p):
        if p[0] == 0:
            return b"\0\x28" + p[2:3]
        (kind, ses, rid, stub, zero, method) = struct.unpack("<6I", p[2:26])
        res = b"\0" * 4
        if method == 34:
            res = b"\0" * 8
        if method == 7:
            res = b"\0" * 4 + bytes(self.record)
        if self.status:
            res = b""
        return b"\x16\0" + struct.pack("<IIII", 9, self.status, rid, len(res)) + res

    def frame_in(self, p):
        self.frames.append((time.monotonic(), p))
        if self.linkerr:
            self.out(b"\0\2\0\0")
            self.lose = 999
        elif self.lose:
            self.lose -= 1
        else:
            self.replies.append((time.monotonic() + self.delay, self.answer(p)))

    def run(self):
        self.c, self.replies, buf = None, [], b""
        while not self.end:
            time.sleep(0.001)
            if self.c is None:
                try:
                    self.c = self.l.accept()[0]
                    self.c.setblocking(False)
                    buf = b""
                except OSError:
                    continue
            try:
                data = self.c.recv(4096)
                if not data:
                    self.c.close()
                    self.c = None
                    continue
                buf += data
            except BlockingIOError:
                pass
            except OSError:
                self.c.close()
                self.c = None
                continue
            # as the driver paces them
            if len(buf) >= 2 and time.monotonic() - (self.frames or [(0,)])[-1][0] >= 0.3:
                n = 2 + struct.unpack("<H", buf[:2])[0]
                p = buf[2:n - 2]
                if frame(p) != buf[:n]:
                    self.broken.append("bad checksum")
                buf = buf[n:]
                self.frame_in(p)
            while self.to_send:
                self.out(self.to_send.pop(0))
            while self.replies and time.monotonic() >= self.replies[0][0]:
                self.out(self.replies.pop(0)[1])


class Phone:
    """a directory that stands for the phone, the modem, and the service"""

    def __init__(self, fresh=True):
        self.root = tempfile.mkdtemp(prefix="p1i")
        for d in "dev run sbin media/card/other sys/class/backlight/backlight sys/class/misc/db2001-modem".split():
            os.makedirs(self.root + "/" + d)
        for f in ("dev/kmsg", "dev/uinput", "dev/user-battery"):
            open(self.root + "/" + f, "w").close()
        for n in ("red:indicator", "green:indicator", "vibrator"):
            os.mkfifo(self.root + "/led-" + n)
        self.write("sys/class/backlight/backlight/bl_power", "0\n")
        self.write("sys/class/misc/db2001-modem/overruns", "3\n")
        for c in ("reboot", "poweroff"):
            self.write("sbin/" + c, "#!/bin/sh\necho %s >> sbin/ran\n" % c)
            os.chmod(self.root + "/sbin/" + c, 0o755)
        other = self.root + "/media/card/other/"
        shutil.copy(OPA, other + "opa.txt")
        shutil.copy(APF, other + "opa_apf.txt")
        t = time.time() - 1000
        os.utime(other + "opa.txt", (t, t))
        os.utime(other + "opa_apf.txt", (t + 20, t + 20))
        self.env = dict(os.environ, SIM_ROOT=".", SIM_SOCKET="t" + os.path.basename(self.root),
                        SIM_BOOT=str(int(t + (100 if fresh else 90000))))
        self.modem = Modem(self.root)
        self.modem.start()

    def write(self, name, s):
        with open(self.root + "/" + name, "w") as f:
            f.write(s)

    def read(self, name):
        with open(self.root + "/" + name) as f:
            return f.read()

    def popen(self, *a, **k):
        return subprocess.Popen([BIN, *a], cwd=self.root, env=self.env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, **k)

    def ask(self, *a):
        p = self.popen(*a)
        o, e = p.communicate(timeout=30)
        return p.returncode, o + e

    def start(self, *a, settle=True):
        r = subprocess.run([BIN, "-d", *a], cwd=self.root, env=self.env, timeout=10,
                           stderr=open(self.root + "/err", "w")).returncode
        if settle:
            time.sleep(2.2)     # radio, battery record, both LEDs off
        return r

    def worker(self):
        out = subprocess.run(["pgrep", "-f", "^" + BIN + " -d"], capture_output=True, text=True).stdout
        pids = [int(p) for p in out.split() if os.path.realpath("/proc/%s/cwd" % p) == os.path.realpath(self.root)]
        return max(pids) if pids else 0

    def stop(self):
        r = self.ask("stop")
        time.sleep(0.1)
        self.modem.end = True
        self.modem.join()
        left = self.worker()
        if left:
            os.kill(left, signal.SIGKILL)
        shutil.rmtree(self.root)
        return r[0] == 0 and not left

    def sent(self, since=0):
        return [p for _, p in self.modem.frames[since:]]


failed = 0


def check(what, ok, more=""):
    global failed
    failed += not ok
    print("  %s %s%s" % ("ok  " if ok else "FAIL", what, "" if ok else ": %s" % (more,)))


def methods(frames):
    return [struct.unpack("<I", p[22:26])[0] if p[0] == 22 else "radio%d" % p[2] for p in frames]


def masked(p):
    return p[:10] + b"\0\0\0\0" + p[14:]


def test_start_and_status():
    p = Phone()
    p.modem.record[12:16] = struct.pack("<I", 3812)
    p.modem.record[24:28] = struct.pack("<i", -120)
    p.modem.record[40] = 57
    check("start", p.start("-r", "off") == 0)
    m = methods(p.sent())
    check("radio, battery record, both LEDs off", sorted(map(str, m)) == ["4", "4", "7", "radio0"], m)
    s = p.read("run/p1i-battery")
    check("status file", "level=57\nradio=off\n" in s and "battery_mv=3812\nbattery_current=-120\n" in s
          and "overruns=3\n" in s, s)
    r = p.ask("status")
    check("status command", r[0] == 0 and "level=57" in r[1] and "modem=ok" in r[1], r)
    p.modem.to_send += [notification(4, 3, 45), notification(0x21, 3, 45)]
    time.sleep(0.8)
    check("level notification", p.read("run/p1i-battery").startswith("level=45\n"))
    check("accessory not known at first", "accessory=unknown\n" in p.read("run/p1i-battery"))
    for reading, name in ((0x1d, "headset"), (0xfe, "none"), (0x36, "headset"), (0x60, "other"), (0xff, "none")):
        p.modem.to_send += [accessory(0x2e, reading), accessory(4, 45)]
        time.sleep(0.5)
        s = p.read("run/p1i-battery")
        check("accessory 0x%02x: %s" % (reading, name), "accessory=%s\naccessory_id=0x%02x\n" % (name, reading) in s, s)
    p.modem.to_send += [accessory(0x2e, 0x1d), notification(4, 8, 1, 0)]
    time.sleep(0.5)
    check("headset, no charger", "accessory=headset\n" in p.read("run/p1i-battery"))
    p.modem.to_send += [notification(4, 8, 0, 0)]
    time.sleep(0.5)
    check("USB plugged in: not known any more", "accessory=unknown\n" in p.read("run/p1i-battery"))
    check("a second service refuses", p.start(settle=False) == 1 and "already" in p.read("err"), p.read("err"))
    check("radio on", p.ask("radio", "on") == (0, "radio on\n"))
    check("nothing broken", not p.modem.broken, p.modem.broken)
    check("stop", p.stop())


def test_kernel_battery():
    p = Phone()
    p.modem.record[12:16] = struct.pack("<I", 3812)
    p.modem.record[24:28] = struct.pack("<i", -120)
    p.modem.record[36:40] = struct.pack("<I", 640)
    p.modem.record[40] = 57
    p.start("-r", "off")

    def state(s, kind, mv, current=-120):
        p.modem.record[0:4] = struct.pack("<I", s)
        p.modem.record[8:12] = struct.pack("<I", kind)
        p.modem.record[16:20] = struct.pack("<I", mv)
        p.modem.record[24:28] = struct.pack("<i", current)

    def asked():
        return methods(p.sent(n)).count(7)

    def told():
        return p.read("dev/user-battery")[len(before):]

    def tell(*x):
        nonlocal before, n
        before = p.read("dev/user-battery")
        n = len(p.sent())
        p.modem.to_send += [notification(4, *i) for i in x]
        time.sleep(0.4 + 0.4 * len(x))

    def last(status, charger):
        return told().split("status=")[-1].startswith(status + "\n") and \
            "\ncharger=%s\n" % charger in p.read("run/p1i-battery")
    before = ""
    n = 0
    time.sleep(0.3)
    check("nothing known at first", told().startswith("\n"), told())
    check("record", told().endswith("status=Discharging\ncapacity=57\nvoltage_now=3812000\ncharge_now=640000\ncurrent_now=-12000\n"), told())
    # as the modem sends it: USB in
    state(2, 2, 5000)
    tell((6, 2, 0))
    check("plugged in, does not charge yet", last("Not charging", "usb"), told())
    tell((8, 0, 0), (3, 58))
    check("charging, the record is older", asked() == 0 and last("Charging", "usb") and "capacity=58" in told()
          and "voltage" in told() and told().endswith("charge_now=640000\n"), told())
    time.sleep(3)
    check("asked again soon, once", asked() == 1 and last("Charging", "usb"), asked())
    check("the average is still the old one", told().endswith("charge_now=640000\n"), told())
    state(7, 2, 5000)
    tell((8, 1, 0))
    check("the modem pauses", last("Not charging", "usb"), told())
    time.sleep(3)
    check("still after the record", asked() == 1 and last("Not charging", "usb")
          and told().endswith("current_now=-12000\n"), told())
    state(2, 2, 5000, 2000)
    tell((8, 0, 0))
    # out soon after the start of charging: no type 8, and the voltage falls slowly
    state(7, 2, 1000, 2000)
    tell((7, 2, 0), (3, 58))
    check("unplugged, type 7 only", last("Discharging", "none"), told())
    time.sleep(3)
    check("still after the record", asked() == 1 and last("Discharging", "none")
          and told().endswith("charge_now=640000\n"), told())
    # a wall charger; out with both
    state(2, 1, 4375, 2000)
    tell((6, 1, 0), (8, 0, 0))
    check("wall charger", last("Charging", "wall"), told())
    time.sleep(3)
    check("still after the record", asked() == 1 and last("Charging", "wall") and told().endswith("current_now=200000\n"), told())
    state(7, 1, 4025)
    tell((8, 1, 0), (7, 1, 0))
    check("unplugged", last("Discharging", "none"), told())
    time.sleep(3)
    check("the voltage falls slowly", asked() == 1 and last("Discharging", "none"), told())
    check("status file as before", "level=58\n" in p.read("run/p1i-battery"))
    check("stop", p.stop())
    # an older kernel
    p = Phone()
    os.unlink(p.root + "/dev/user-battery")
    p.start("-r", "off")
    check("without the kernel's battery", p.ask("status")[0] == 0 and not os.path.exists(p.root + "/dev/user-battery"))
    check("stop", p.stop())


def test_earpiece():
    p = Phone()
    p.start()
    n = len(p.modem.frames)
    t = time.monotonic()
    r = p.ask("earpiece", "on")
    took = time.monotonic() - t
    on = p.sent(n)
    r2 = p.ask("earpiece", "off")
    off = p.sent(n + len(on))
    check("on", r[0] == 0, r)
    check("off", r2[0] == 0, r2)
    check("methods", methods(on) == [21, 27, 28, 34, 22, 35] and methods(off) == [35, 22, 34], (methods(on), methods(off)))
    print("       on took %.1f s" % took)
    if REAL:
        real = [[bytes.fromhex("16" + x) for x in re.findall(r"tx ch22:([ 0-9a-f]+)", part)]
                for part in open(REAL).read().split("=====")]
        check("on: the bytes of the real log", [masked(x) for x in on] == [masked(x) for x in real[0]])
        check("off: the bytes of the real log", [masked(x) for x in off] == [masked(x) for x in real[1]])
    ids = [x[10:14] for x in on + off]
    check("request ids differ", len(set(ids)) == len(ids))
    r = p.ask("microphone", "on")
    check("microphone on", r[0] == 0, r)
    check("state", "earpiece=off\n" in p.ask("status")[1] and "microphone=on\n" in p.ask("status")[1])
    check("nothing broken", not p.modem.broken, p.modem.broken)
    p.stop()


def test_speakerphone():
    p = Phone()
    p.start()
    n = len(p.modem.frames)
    r = p.ask("earpiece", "on", "farfield_call")
    first = p.sent(n)
    r2 = p.ask("earpiece", "on", "handset_call")
    second = p.sent(n + len(first))
    r4 = p.ask("earpiece", "on", "phf_1_vid")
    third = p.sent(n + len(first) + len(second))
    r6 = p.ask("earpiece", "on", "bt_hbh_6xx_call")
    fourth = p.sent(n + len(first) + len(second) + len(third))
    r5 = p.ask("earpiece", "on", "phf_9")
    r3 = p.ask("earpiece", "off")
    check("answers", r[0] == r2[0] == r3[0] == 0, (r, r2, r3))
    check("from off: all of it", methods(first) == [21, 27, 28, 34, 22, 35], methods(first))
    check("the profile's file", "/farfield_call.apf".encode("utf-16le") in first[0]
          and "/handset_call.apf".encode("utf-16le") in second[0])
    check("another profile: all of it too", methods(second) == [21, 27, 28, 34, 22, 35], methods(second))
    check("the headset's profile", r4[0] == 0 and "/phf_1_vid.apf".encode("utf-16le") in third[0]
          and methods(third) == [21, 27, 28, 34, 22, 35], (r4, methods(third)))
    check("the Bluetooth profile", r6[0] == 0 and "/bt_hbh_6xx_call.apf".encode("utf-16le") in fourth[0]
          and methods(fourth) == [21, 27, 28, 34, 22, 35], (r6, methods(fourth)))
    check("an unknown profile is refused", r5[0] != 0 and "profile" in "".join(map(str, r5)), r5)
    check("state", "earpiece=off\n" in p.ask("status")[1])
    check("nothing broken", not p.modem.broken, p.modem.broken)
    check("stop", p.stop())


def test_everything_at_once():
    p = Phone()
    p.start()
    n = len(p.modem.frames)
    ear = p.popen("earpiece", "on")
    time.sleep(0.4)
    for name in ("red:indicator", "vibrator"):
        with open(p.root + "/led-" + name, "wb") as f:
            f.write(struct.pack("<i", 1))
    p.modem.to_send += [notification(9, 3, 0, 0x65), notification(4, 3, 44)]
    second = p.ask("earpiece", "off")
    radio = p.ask("radio", "off")
    p.modem.to_send += [notification(9, 3, 3, 0x65)]
    ear.wait(20)
    time.sleep(1.5)
    m = methods(p.sent(n))
    check("a second sound command is refused", second[0] == 1 and "busy" in second[1], second)
    check("radio meanwhile", radio == (0, "radio off\n"), radio)
    check("setup complete and in order", [x for x in m if x in (21, 27, 28, 34, 22, 35)] == [21, 27, 28, 34, 22, 35], m)
    check("LED and vibrator after it", m[-2:] in ([5, 6], [6, 5]) and 35 in m[:-2], m)
    check("power key reported", os.path.getsize(p.root + "/dev/uinput") == 4 * 24, os.path.getsize(p.root + "/dev/uinput"))
    check("short press: display off", p.read("sys/class/backlight/backlight/bl_power") == "4\n")
    check("level", "level=44\n" in p.ask("status")[1])
    check("nothing broken", not p.modem.broken, p.modem.broken)
    p.stop()


def test_client_goes_away():
    p = Phone()
    p.start()
    n = len(p.modem.frames)
    c = p.popen("earpiece", "on")
    time.sleep(0.5)
    c.kill(); c.communicate()
    c = p.popen("radio", "on")
    time.sleep(0.02)
    c.kill(); c.communicate()
    time.sleep(3)
    m = [x for x in methods(p.sent(n)) if x != "radio1"]
    check("the setup is finished anyway", m == [21, 27, 28, 34, 22, 35], m)
    check("state", "earpiece=on\n" in p.ask("status")[1])
    check("the radio can be asked again", p.ask("radio", "off")[0] == 0)
    for _ in range(20):     # no slot may be lost
        p.ask("status")
    check("clients are still served", p.ask("status")[0] == 0)
    p.stop()


def test_lost_and_refused():
    p = Phone()
    p.start()
    n = len(p.modem.frames)
    p.modem.lose = 1
    r = p.ask("earpiece", "on")
    check("no reply: error, and no further step", r[0] == 1 and "no reply" in r[1] and len(p.sent(n)) == 1, (r, methods(p.sent(n))))
    p.modem.status = 0x80004005
    r = p.ask("call", "7e23dfe6", "27", "u8:0")
    check("refused", r[0] == 1 and "refused it (status 0x80004005)" in r[1], r)
    p.modem.status = 0
    r = p.ask("call", "7e23dfe6", "27", "u8:0")
    check("works again", r == (0, "call: done, 00 00 00 00\n"), r)
    for bad in (["call", "7e23dfe6", "x"], ["call", "00000000", "1"], ["call", "7e23dfe6", "1", "u8:256"],
                ["call"], ["earpiece"], ["earpiece", "on", "loud"], ["radio", "maybe"], ["nonsense"], ["call", "7e23dfe6", "1", "str:" + "x" * 550]):
        n = len(p.modem.frames)
        r = p.ask(*bad)
        check("refuses %s" % " ".join(bad)[:40], r[0] == 1 and "error" in r[1] and len(p.modem.frames) == n, r)
    p.modem.lose = 99
    for _ in range(3):
        p.ask("call", "7e23dfe6", "27", "u8:0")
    n = len(p.modem.frames)
    t = time.monotonic()
    r = p.ask("earpiece", "on")
    check("three unanswered: not asked any more", r[0] == 1 and "does not answer" in r[1] and time.monotonic() - t < 1 and len(p.modem.frames) == n, r)
    check("said in the status", "modem=the modem does not answer" in p.read("run/p1i-battery") or
          "modem=the modem does not answer" in p.ask("status")[1])
    check("nothing broken", not p.modem.broken, p.modem.broken)
    p.stop()


def test_late_reply():
    p = Phone()
    p.start()
    p.modem.delay = 4.3     # after the time-out, during the next request
    a = p.ask("call", "7e23dfe6", "27", "u8:0")
    p.modem.delay = 0.012
    p.modem.status = 5
    b = p.ask("call", "7e23dfe6", "28", "u8:0")
    check("a late reply is not taken for the next request's", a[0] == 1 and "no reply" in a[1] and "status 0x5" in b[1], (a, b))
    p.stop()


def test_link_error():
    p = Phone()
    p.start()
    p.modem.linkerr = True
    r = p.ask("earpiece", "on")
    n = len(p.modem.frames)
    r2 = p.ask("radio", "on")
    time.sleep(1)
    check("LINK_ERR: stops", r[0] == 1 and r2[0] == 1 and "LINK_ERR" in r2[1] and len(p.modem.frames) == n, (r, r2))
    check("in the kernel log", "LINK_ERR" in p.read("dev/kmsg"))
    p.stop()


def test_old_scan():
    p = Phone(fresh=False)
    p.start("-r", "off")
    r = p.ask("earpiece", "on")
    check("another boot's opa.txt: no OPA call", r[0] == 1 and methods(p.sent()) == ["radio0"], (r, methods(p.sent())))
    p.stop()
    p = Phone()
    os.utime(p.root + "/media/card/other/opa_apf.txt")
    p.start()
    n = len(p.modem.frames)
    r = p.ask("earpiece", "on")
    check("opa_apf.txt of another scan", r[0] == 1 and "same scan" in r[1] and len(p.modem.frames) == n, r)
    p.stop()


def test_boot():
    p = Phone()             # started by the initramfs: the card is mounted later, /run too
    os.rename(p.root + "/media/card/other", p.root + "/later")
    shutil.rmtree(p.root + "/run")
    p.start("-r", "off")
    check("before the card is there: only the radio", methods(p.sent()) == ["radio0"], methods(p.sent()))
    r = p.ask("earpiece", "on")
    check("earpiece: said why not", r[0] == 1 and "not known" in r[1], r)
    os.rename(p.root + "/later", p.root + "/media/card/other")
    os.mkdir(p.root + "/run")
    time.sleep(12)
    m = sorted(map(str, methods(p.sent(1))))
    check("then battery record and LEDs", m == ["4", "4", "7"], m)
    check("status file", "level=80\nradio=off\n" in p.read("run/p1i-battery"))
    check("earpiece", p.ask("earpiece", "on")[0] == 0)
    check("nothing broken", not p.modem.broken, p.modem.broken)
    p.stop()


def test_noise():
    p = Phone()
    p.start()
    p.modem.to_send += [bytearray(frame(notification(4, 3, 33))[:12]), bytearray(b"\x09\x02\xff"), notification(4, 3, 32)]
    time.sleep(1)
    check("cut-off frame and noise before a frame", "level=32\n" in p.ask("status")[1], p.ask("status"))
    p.modem.to_send += [bytearray(b"\x40\x02")]
    time.sleep(1)
    r = p.ask("call", "7e23dfe6", "27", "u8:0")
    check("a reply after noise", r[0] == 0, r)
    p.stop()


def test_restart():
    p = Phone()
    p.start()
    w = p.worker()
    os.kill(w, signal.SIGKILL)
    time.sleep(0.2)
    check("not running for the moment", p.ask("status")[0] == 2)
    time.sleep(7.5)
    check("started again", p.worker() not in (0, w) and p.ask("earpiece", "on")[0] == 0)
    check("said so", "starting it again" in p.read("dev/kmsg"))
    check("stop ends the supervisor too", p.stop())


def test_stop_in_the_middle():
    p = Phone()
    p.start()
    n = len(p.modem.frames)
    c = p.popen("earpiece", "on")
    time.sleep(0.5)
    os.kill(p.worker(), signal.SIGTERM)
    o, e = c.communicate(timeout=10)
    check("SIGTERM waits for the setup's end", c.returncode == 0 and len(p.sent(n)) == 6, (e, methods(p.sent(n))))
    time.sleep(0.2)
    check("then it is gone", p.worker() == 0)
    p.stop()


def test_terminal_closes():
    import pty
    p = Phone()
    good = 0
    for _ in range(10):
        pid, fd = pty.fork()
        if not pid:
            os.chdir(p.root)
            os.execvpe(BIN, [BIN, "-d"], p.env)
        os.waitpid(pid, 0)
        os.close(fd)
        time.sleep(0.15)
        good += p.ask("status")[0] == 0
        p.ask("stop")
        time.sleep(0.1)
        p.modem.frames.clear()
    check("survives the terminal closing, 10 of 10", good == 10, good)
    check("nothing broken", not p.modem.broken, p.modem.broken)
    p.stop()


def test_power_and_battery():
    p = Phone()
    p.start()
    p.write("run/fbshell.pid", "%d\n" % os.getpid())
    p.modem.to_send += [notification(9, 3, 0, 0x65)]
    time.sleep(0.8)
    p.modem.to_send += [notification(9, 3, 3, 0x65)]
    time.sleep(0.8)
    check("short press: left to fbshell", p.read("sys/class/backlight/backlight/bl_power") == "0\n" and not os.path.exists(p.root + "/sbin/ran"))
    p.modem.to_send += [notification(4, 3, 9)]
    time.sleep(0.8)
    check("low battery warning", "battery low: 9%" in p.read("dev/kmsg"))
    p.modem.to_send += [notification(9, 3, 0, 0x65)]
    time.sleep(4)
    check("held: reboot", os.path.exists(p.root + "/sbin/ran") and p.read("sbin/ran") == "reboot\n")
    p.stop()


# Every test has its own phone, modem and service, so they run side by side, each in its own
# process (the simulated modem must keep its time), on at most half of the processors
tests = [(k[5:], v) for k, v in list(globals().items()) if k.startswith("test_") and only in k]
running, results = {}, []
for name, f in tests:
    while len(running) >= max(1, os.cpu_count() // 2):
        pid, st = os.wait()
        results.append((running.pop(pid), st))
    out = os.path.join(os.path.dirname(BIN), name)
    sys.stdout.flush()
    pid = os.fork()
    if not pid:
        fd = os.open(out, os.O_WRONLY | os.O_CREAT)
        os.dup2(fd, 1); os.dup2(fd, 2)
        print(name)
        try:
            f()
        except BaseException:
            import traceback
            traceback.print_exc(file=sys.stdout)
            failed += 1
        sys.stdout.flush()
        os._exit(failed != 0)
    running[pid] = name
while running:
    pid, st = os.wait()
    results.append((running.pop(pid), st))
for name, f in tests:
    print(open(os.path.join(os.path.dirname(BIN), name)).read(), end="")
bad = [n for n, st in results if st]
shutil.rmtree(os.path.dirname(BIN))
print("failed: " + ", ".join(bad) if bad else "all passed")
sys.exit(len(bad) != 0)
