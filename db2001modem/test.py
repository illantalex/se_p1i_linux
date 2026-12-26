#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""db2001modem on a PC against a simulated modem. Nothing here touches a phone.

  test.py OPA_TXT OPA_APF_TXT [REAL_LOG] [-k WORD]

OPA_TXT, OPA_APF_TXT: the files linuxhandover writes (they stay out of the repository).
REAL_LOG: "p1imodem calls" output of a real earpiece on, "=====", off: the frames must match.

The simulated modem checks the line's rules as the real one is known to need them, and
"hangs" for good when they are broken: a wake-up between a frame and CTS high again, frames
less than 0.3 s apart, bytes while it does not listen, the break before the last bit is out.
"""
import mmap, os, re, shutil, signal, socket, struct, subprocess, sys, tempfile, threading, time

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


class Modem(threading.Thread):
    def __init__(self, root):
        super().__init__(daemon=True)
        with open(root + "/wire", "wb") as f:
            f.write(b"\1" + b"\0" * 4095)
        self.f = open(root + "/wire", "r+b")
        self.m = mmap.mmap(self.f.fileno(), 4096)
        self.l = socket.socket(socket.AF_UNIX)
        cwd = os.getcwd(); os.chdir(root); self.l.bind("wire.sock"); os.chdir(cwd)
        self.l.listen(1)
        self.frames, self.broken, self.to_send, self.wakes = [], [], [], 0
        self.lose = 0           # requests to leave without an answer
        self.status = 0         # of the replies
        self.delay = 0.012      # reply after the frame
        self.deaf = self.stuck = self.hung = self.linkerr = False
        self.record = bytearray(63)
        self.record[40] = 80
        self.end = False

    def cts(self, low):
        self.m[4] = 1 if low else 0

    def violation(self, what):
        self.broken.append("%.3f %s" % (time.monotonic(), what))
        if not self.hung:
            self.out(b"\0\2\0\0")
        self.hung = True

    def out(self, p):
        if self.c:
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

    def run(self):
        self.c, buf = None, b""
        was_break, low_at, high_at, replies, last_end = True, 0, 0, [], -9
        awake, after_frame = False, False
        while not self.end:
            time.sleep(0.0002)
            t = time.monotonic()
            try:
                self.l.settimeout(0) if self.c is None else None
                if self.c is None:
                    self.c = self.l.accept()[0]
                    self.c.setblocking(False)
            except OSError:
                pass
            brk = bool(self.m[0])
            if was_break and not brk:                    # the break ended: woken up
                self.wakes += 1
                if after_frame:
                    self.violation("wake-up before CTS was high again")
                awake, low_at = True, t + 0.001
            if awake and low_at and t >= low_at and not self.deaf:
                self.cts(True); low_at = 0
                listening = True
                for p in self.to_send:
                    self.out(p)
                self.to_send = []
            data = b""
            if self.c:
                try:
                    data = self.c.recv(4096)
                    if not data:
                        self.c.close(); self.c = None
                except OSError:
                    pass
            if data:
                if not awake or low_at:
                    self.violation("bytes while it does not listen")
                if brk:
                    self.violation("the break cut the frame off")
                if t - last_end < 0.295:
                    self.violation("frames %.3f s apart" % (t - last_end))
                buf += data
                while len(buf) >= 2 and len(buf) >= 2 + struct.unpack("<H", buf[:2])[0]:
                    n = 2 + struct.unpack("<H", buf[:2])[0]
                    p, buf = buf[2:n - 2], buf[n:]
                    if frame(p)[2 + len(p):] != data[n - 2:n]:
                        self.violation("bad checksum")
                    self.frames.append((t, p))
                    after_frame = True
                    if self.linkerr:
                        self.violation("told to")
                    elif self.lose:
                        self.lose -= 1
                    elif not self.hung:
                        replies.append((t + self.delay, self.answer(p)))
            if brk and not was_break:                    # the break began: falls asleep
                last_end = t if after_frame else last_end
                high_at = t + (0.015 if after_frame else 0.003)
            if brk and high_at and t >= high_at and not self.stuck:
                self.cts(bool(self.to_send)); awake = after_frame = False; high_at = 0
            elif brk and not awake and not self.hung:
                self.cts(bool(self.to_send) or self.stuck)
            while replies and t >= replies[0][0]:
                self.out(replies.pop(0)[1])
            was_break = brk


class Phone:
    """a directory that stands for the phone, the modem, and the service"""

    def __init__(self, fresh=True):
        self.root = tempfile.mkdtemp(prefix="p1i")
        for d in "dev run sbin media/card/other sys/class/backlight/backlight sys/class/misc/p1i-modem".split():
            os.makedirs(self.root + "/" + d)
        for f in ("dev/kmsg", "dev/uinput"):
            open(self.root + "/" + f, "w").close()
        for n in ("red:indicator", "green:indicator", "vibrator"):
            os.mkfifo(self.root + "/led-" + n)
        self.write("sys/class/backlight/backlight/bl_power", "0\n")
        self.write("sys/class/misc/p1i-modem/overruns", "3\n")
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
    check("a second service refuses", p.start(settle=False) == 1 and "already" in p.read("err"), p.read("err"))
    check("radio on", p.ask("radio", "on") == (0, "radio on\n"))
    check("nothing broken", not p.modem.broken, p.modem.broken)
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


def test_cts():
    p = Phone()
    p.start()
    p.modem.deaf = True
    n = len(p.modem.frames)
    r = p.ask("call", "7e23dfe6", "27", "u8:0")
    check("modem that does not wake up", r[0] == 1 and "does not wake up" in r[1] and len(p.modem.frames) == n, r)
    p.stop()
    p = Phone()
    p.start()
    p.modem.stuck = True
    time.sleep(0.1)
    r = p.ask("call", "7e23dfe6", "27", "u8:0")
    check("modem that does not go to sleep", r[0] == 1 and "does not go to sleep" in r[1], r)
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
    check("the line rests", p.modem.m[0] == 1)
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
