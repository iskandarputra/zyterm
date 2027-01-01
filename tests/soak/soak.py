#!/usr/bin/env python3
"""Endurance test: a background session, a fast device, and everything that goes wrong.

    make soak SOAK_SECONDS=60

Three sessions run at the same time: on a pseudo terminal, on one with --threaded, and on
tcp://. The device sends numbered lines as fast as zyterm takes them. Meanwhile, at random:
the device is unplugged, windows attach, detach, are killed, resized, scrolled, or stop
reading, and lines are typed. The log, which is rotated all the time, must hold exactly
what was sent.

It fails on a lost or changed byte, a typed line that doesn't arrive, memory that grows, a
leaked file descriptor or thread, or a session that hangs or ends. Linux only (/proc).
"""
import argparse, collections, errno, fcntl, multiprocessing, os, pty, random, re, select
import shutil, signal, socket, struct, subprocess, sys, tempfile, termios, time, tty

HERE = os.path.dirname(os.path.abspath(__file__))
STAMP = re.compile(rb"^\[\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d{3}\] ", re.M)
TAIL = re.compile(rb"\n\[[-0-9 :.]*\]?\Z|\A\[[-0-9 :.]*\]?\Z")  # a time stamp cut off
LOG_KB = 8192
AHEAD = 2 << 20  # bytes sent but not yet seen in the log
HANG = 30        # seconds without progress


class Failed(Exception):
    pass


class Pty:
    """A serial port: a link to a pseudo terminal, which is gone while unplugged."""

    def __init__(self, folder):
        self.path = self.url = folder + "/port"
        self.fd = self.slave = None

    def plug(self):
        self.fd, self.slave = pty.openpty()
        tty.setraw(self.slave)
        os.set_blocking(self.fd, False)
        os.symlink(os.ttyname(self.slave), self.path)

    def ready(self):
        return True

    def unplug(self, hard):
        os.unlink(self.path)
        os.close(self.fd)
        os.close(self.slave)
        self.fd = None


class Tcp:
    """A serial server."""

    def __init__(self, folder):
        self.listen = socket.create_server(("127.0.0.1", 0))
        self.listen.setblocking(False)
        self.url = "tcp://127.0.0.1:%d" % self.listen.getsockname()[1]
        self.fd = self.conn = None

    def plug(self):
        pass

    def ready(self):
        if self.conn:
            return True
        try:
            self.conn, _ = self.listen.accept()
        except BlockingIOError:
            return False
        self.conn.setblocking(False)
        self.fd = self.conn.fileno()
        return True

    def unplug(self, hard):
        if hard:  # reset instead of a proper end
            self.conn.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
        self.conn.close()
        self.fd = self.conn = None


def torn(sent, got, tty):
    """Is @p got what an unplugged cable leaves of @p sent: its beginning?

    On a terminal the kernel can also lose a piece shortly before the end: a hangup empties
    its buffer of 4095 bytes, and what was still behind it can arrive afterwards. A plain
    read() loop sees the same, so one such gap is allowed there."""
    if sent.startswith(got):
        return True
    a = next(i for i in range(len(got)) if sent[i:i + 1] != got[i:i + 1])
    end = got[a:]
    return tty and len(end) <= 65536 and end in sent[a:a + len(end) + 65536]


class Soak:
    def __init__(self, name, zyterm, seconds, seed, growth):
        self.growth = growth
        self.name, self.zyterm, self.seconds = name, zyterm, seconds
        self.rng = random.Random(seed)
        base = "/dev/shm" if os.access("/dev/shm", os.W_OK) else None  # spare the disk
        self.dir = tempfile.mkdtemp(prefix="zyterm_soak_", dir=base)
        self.env = dict(os.environ, TERM="xterm-256color", HOME=self.dir, TZ="UTC")
        for v in ("RUNTIME_DIR", "CONFIG_HOME", "STATE_HOME"):
            self.env["XDG_" + v] = self.dir
        self.dev = (Tcp if name == "tcp" else Pty)(self.dir)
        self.log = None
        self.want = collections.deque()  # sent, not yet seen in the log
        self.want_n = self.seen = self.lines = self.lost = 0
        self.out = b""                   # not yet accepted by the device's port
        self.raw = self.before = b""
        self.rest = b""                  # log text not yet compared
        self.heard = b""                 # from zyterm
        self.typed = []
        self.plugs = self.typed_n = self.attached_n = 0
        self.live = False
        self.view = None
        self.mute_until = 0
        self.moved = time.monotonic()
        self.pid = None
        self.base = None

    # ── the session ──────────────────────────────────────────────────────
    def start(self):
        cmd = [self.zyterm, "--detach", "soak", "--headless", "-l", self.dir + "/log",
               "--log-max-kb", str(LOG_KB), "--on-connect", "send:HELLO\\r"]
        if self.name == "threaded":
            cmd.append("--threaded")
        self.dev.plug()
        subprocess.run(cmd + [self.dev.url], env=self.env, check=True, timeout=20,
                       stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL)
        for p in os.listdir("/proc"):
            try:
                if p.isdigit() and self.dir.encode() in open(f"/proc/{p}/cmdline", "rb").read():
                    self.pid = int(p)
            except OSError:
                pass
        if not self.pid:
            raise Failed("the session did not start")

    def usage(self):
        try:
            st = open(f"/proc/{self.pid}/status").read()
            num = lambda k: int(re.search(k + r":\s+(\d+)", st).group(1))
            return num("RssAnon"), len(os.listdir(f"/proc/{self.pid}/fd")), num("Threads")
        except (OSError, AttributeError):
            raise Failed("the session ended by itself")

    # ── the device ───────────────────────────────────────────────────────
    def more(self):
        n, k, parts = self.lines, self.rng.randint(1, 400), []
        for i in range(n, n + k):
            parts.append(b"%d %s\r\n" % (i, b"abcdefghijklmnopqrstuvwxyz"[i % 26:] * (i % 7)))
        self.lines += k
        return b"".join(parts)

    def device(self, readable, writable):
        if readable:
            try:
                got = os.read(self.dev.fd, 65536)
            except OSError as e:
                if e.errno not in (errno.EAGAIN, errno.EIO):
                    raise
                got = b""
            self.heard += got
            while b"\r" in self.heard:
                line, self.heard = self.heard.split(b"\r", 1)
                if line == b"HELLO" and not self.live:
                    self.live = True
                    self.plugs += 1
                    self.out = b"#plug %d\r\n" % self.plugs
                elif self.typed and line == self.typed[0]:
                    self.typed.pop(0)
                else:
                    raise Failed(f"the device received {line!r}, not {self.typed[:1]}")
                self.moved = time.monotonic()
        if writable and self.live:
            if not self.out and self.want_n < AHEAD:
                self.out = self.more()
            try:
                n = os.write(self.dev.fd, self.out) if self.out else 0
            except BlockingIOError:
                n = 0
            if n:
                self.want.append(self.out[:n])
                self.want_n += n
                self.out = self.out[n:]

    # ── the log ──────────────────────────────────────────────────────────
    def read_log(self):
        """What is new in the log, across rotations, without the time stamps."""
        path, got = self.dir + "/log", []
        while True:
            if not self.log:
                try:
                    self.log = open(path, "rb")
                except FileNotFoundError:
                    break
            b = self.log.read(1 << 20)
            if b:
                got.append(b)
                if len(got) > 3:
                    break
                continue
            try:
                new = os.stat(path).st_ino != os.fstat(self.log.fileno()).st_ino
            except FileNotFoundError:
                break
            if not new:
                break
            b = self.log.read()  # written between the two calls above
            if b:
                got.append(b)
            self.log.close()
            self.log = None
        if not got:
            return False
        self.raw += b"".join(got)
        m = TAIL.search(self.raw[-40:]) if len(self.raw) else None
        cut = len(self.raw) - (len(m.group()) if m else 0)
        text, self.raw = self.raw[:cut], self.raw[cut:]
        if text:  # ^ would match at its start, which can be the middle of a line
            self.rest += STAMP.sub(b"", self.before + text)[len(self.before):]
            self.before = b"" if text.endswith(b"\n") else b"x"
        return True

    def compare(self):
        self.read_log()  # and what unplug() may have left
        while self.rest and self.want:
            w = self.want[0]
            n = min(len(w), len(self.rest))
            if w[:n] != self.rest[:n]:
                i = next(i for i in range(n) if w[i] != self.rest[i])
                raise Failed("the log differs after %d bytes:\n  sent   %r\n  logged %r" % (
                    self.seen + i, w[max(0, i - 40):i + 60], self.rest[max(0, i - 40):i + 60]))
            self.rest = self.rest[n:]
            self.seen += n
            self.want_n -= n
            self.moved = time.monotonic()
            if n == len(w):
                self.want.popleft()
            else:
                self.want[0] = w[n:]
        if self.rest:
            raise Failed(f"the log has more than was sent: {self.rest[:100]!r}")

    # ── windows ──────────────────────────────────────────────────────────
    def attach(self):
        pid, fd = pty.fork()
        if pid == 0:
            os.execve(self.zyterm, [self.zyterm, "--attach", "soak", "--take"], self.env)
        self.view = (pid, fd)
        self.attached_n += 1
        self.resize()
        os.set_blocking(fd, False)
        self.view_since = self.view_read = time.monotonic()
        self.view_end = b""

    def resize(self):
        fcntl.ioctl(self.view[1], termios.TIOCSWINSZ, struct.pack(
            "HHHH", self.rng.randint(1, 80), self.rng.randint(1, 250), 0, 0))

    def window(self, readable):
        if not readable:
            return
        try:
            b = os.read(self.view[1], 1 << 16)
        except BlockingIOError:
            return
        except OSError:
            b = b""
        if not b:
            raise Failed("the window closed by itself %.1f s after it opened, %.1f s after its "
                         "last output: %r" % (time.monotonic() - self.view_since,
                                              time.monotonic() - self.view_read, self.view_end))
        self.view_end, self.view_read = (self.view_end + b)[-300:], time.monotonic()

    def leave(self, how):
        pid, fd = self.view
        self.mute_until = 0
        if how == "kill":
            os.kill(pid, signal.SIGKILL)
        elif how == "close":
            os.close(fd)
            fd = None
        else:
            os.write(fd, b"\x01" + (b"q" if how == "quit" else b"d"))
        end = time.monotonic() + HANG
        while os.waitpid(pid, os.WNOHANG)[0] == 0:
            if time.monotonic() > end:
                raise Failed(f"the window doesn't end ({how})")
            try:
                if fd is not None and select.select([fd], [], [], 0.01)[0]:
                    os.read(fd, 1 << 16)
                elif fd is None:
                    time.sleep(0.01)
            except OSError:
                time.sleep(0.01)
        if fd is not None:
            os.close(fd)
        self.view = None

    # ── running ──────────────────────────────────────────────────────────
    def step(self, feed=True):
        """Move data for a moment."""
        r, w = [], []
        if not self.dev.ready():
            time.sleep(0.005)
        if self.dev.fd is not None:
            r.append(self.dev.fd)
            if self.live and (self.out or (feed and self.want_n < AHEAD)):
                w.append(self.dev.fd)
        if self.view and time.monotonic() > self.mute_until:
            r.append(self.view[1])
        r, w, _ = select.select(r, w, [], 0.01)
        if self.dev.fd is not None:
            if not feed and not self.out:
                w = []
            self.device(self.dev.fd in r, self.dev.fd in w)
        if self.view:
            self.window(self.view[1] in r)
        self.compare()
        if time.monotonic() - self.moved > HANG:
            raise Failed(f"nothing moves: {self.want_n} bytes missing in the log, "
                         f"{len(self.typed)} typed lines, connected: {self.live}")

    def settle(self):
        """Until all that was sent is in the log, and all that was typed has arrived."""
        self.mute_until = 0
        self.moved = time.monotonic()
        while not self.live or self.out or self.want or self.typed:
            self.step(feed=False)

    def unplug(self):
        hard = self.rng.random() < 0.5
        if not hard:
            self.settle()
        elif self.typed or not self.live:
            return
        self.dev.unplug(hard)
        self.live, self.out, self.heard = False, b"", b""
        if hard:
            # What was on its way may be lost, see torn(). Then comes the next "#plug".
            before = b"".join(self.want)
            self.want.clear()
            self.want_n = 0
            time.sleep(self.rng.random() / 5)
            self.dev.plug()
            self.moved = time.monotonic()
            mark = b"#plug %d\r\n" % (self.plugs + 1)
            while mark not in self.rest:
                # Only move data: compare() would not know what to expect.
                if self.dev.ready() and self.dev.fd is not None:
                    r, w, _ = select.select([self.dev.fd], [self.dev.fd] if self.out else [],
                                            [], 0.01)
                    self.device(bool(r), bool(w))
                if self.view and select.select([self.view[1]], [], [], 0.001)[0]:
                    self.window(True)
                self.read_log()
                if time.monotonic() - self.moved > HANG:
                    raise Failed("does not connect again: log goes on with %r" % self.rest[-80:])
            i = self.rest.index(mark)
            if not torn(before, self.rest[:i], self.name != "tcp"):
                raise Failed(f"changed while unplugging: {self.rest[:i][-80:]!r}")
            self.seen += i
            self.lost += len(before) - i
            self.rest = self.rest[i:]
        else:
            time.sleep(self.rng.random() / 5)
            self.dev.plug()
            self.moved = time.monotonic()

    def act(self):
        what = self.rng.choice(["unplug", "window", "window", "type", "type", "resize",
                                "scroll", "stall"])
        if what == "unplug":
            self.unplug()
        elif what == "window":
            if not self.view:
                self.attach()
            elif not self.typed and time.monotonic() - self.view_since > 0.5:
                self.leave(self.rng.choice(["detach", "detach", "kill", "close"]))
        elif not self.view or time.monotonic() - self.view_since < 0.5:
            pass
        elif what == "type" and self.live:
            self.typed_n += 1
            line = b"typed %d" % self.typed_n
            self.typed.append(line)
            os.write(self.view[1], line + b"\r")
        elif what == "resize":
            self.resize()
        elif what == "scroll":
            os.write(self.view[1], self.rng.choice([b"\x1b[5~", b"\x1b[6~", b"\x1b[5~" * 9]))
        elif what == "stall" and self.view_read > self.mute_until:
            # Never two in a row: a window that takes nothing for 2 s is let go, on purpose.
            self.mute_until = time.monotonic() + self.rng.random() * 1.5

    def measure(self, warm):
        """Always in the same state: connected, nothing on its way, no window."""
        self.settle()
        if self.view:
            self.leave("detach")
        time.sleep(0.1)
        now = self.usage()
        if not warm:
            return now
        if not self.base:
            self.base = now
        for what, a, b, more in zip(("KiB memory", "file descriptors", "threads"), self.base,
                                    now, (self.growth, 0, 0)):
            if b > a + more:
                raise Failed(f"{what}: {a} after warming up, now {b}")
        return now

    def run(self):
        began = time.monotonic()
        end = began + self.seconds
        every = max(3, min(60, self.seconds / 12))
        look = began + every
        act = began + 1
        now = None
        self.start()
        while time.monotonic() < end:
            self.step()
            t = time.monotonic()
            if t > act:
                self.act()
                act = time.monotonic() + self.rng.random() * 0.8
            if t > look:
                # The scrollback and the history must be full before memory counts.
                now = self.measure(t - began > self.seconds / 3 and self.lines > 20000)
                look = time.monotonic() + every
                if self.seconds > 600:
                    print(f"{self.name}: {int(t - began)} s, {self.summary(now)}", flush=True)
        now = self.measure(True)
        text = self.summary(now)
        self.attach()
        t = time.monotonic() + 1
        while time.monotonic() < t:
            self.step(feed=False)
        self.leave("quit")
        for _ in range(100):
            if not os.path.exists(f"/proc/{self.pid}"):
                break
            time.sleep(0.05)
        else:
            raise Failed("the session doesn't end")
        return text

    def summary(self, now):
        return (f"{self.lines} lines, {self.seen >> 20} MiB, {self.plugs} connections, "
                f"{self.attached_n} windows, {self.typed_n} typed lines, memory "
                f"{self.base[0] if self.base else '?'} -> {now[0]} KiB, {now[1]} descriptors; "
                f"{self.lost} bytes lost in cables pulled while sending")

    def clean(self, keep):
        if self.view:
            try:
                os.kill(self.view[0], signal.SIGKILL)
                os.waitpid(self.view[0], 0)
            except (ProcessLookupError, ChildProcessError):
                pass
        if self.pid and os.path.exists(f"/proc/{self.pid}"):
            os.kill(self.pid, signal.SIGKILL)
        if keep:
            print(f"{self.name}: files kept in {self.dir}", file=sys.stderr)
        else:
            shutil.rmtree(self.dir, ignore_errors=True)


def one(name, zyterm, seconds, seed, growth):
    s = Soak(name, zyterm, seconds, seed, growth)
    bad = True
    try:
        print(f"ok    {name}: {s.run()}", flush=True)
        bad = False
    except Failed as e:
        print(f"FAIL  {name} (seed {seed}), {s.lines} lines: {e}", flush=True)
    finally:
        s.clean(bad)
    sys.exit(bad)


def main():
    a = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    a.add_argument("--seconds", type=int, default=60)
    a.add_argument("--seed", type=int, default=random.randrange(1 << 30))
    a.add_argument("--only", choices=["tty", "threaded", "tcp"], action="append")
    a.add_argument("--growth", type=int, default=1024,
                   help="KiB of memory allowed after warming up (more for ASan builds)")
    a.add_argument("--zyterm", default=os.path.join(HERE, "../../zyterm"))
    a = a.parse_args()
    line = b"".join(b"%d," % i for i in range(40000))  # does torn() see what it should?
    n = len(line)
    assert torn(line, line[:n // 2], False) and torn(line, b"", True)
    assert torn(line, line[:n - 9000] + line[n - 4905:n - 700], True)
    assert not torn(line, line[:n - 9000] + line[n - 4905:n - 700], False)
    assert not torn(line, line[:n - 9000] + b"x" + line[n - 8999:], True)
    assert not torn(line, line[:9000] + line[13095:], True)
    assert not torn(line, line + b"x", True)
    if not sys.platform.startswith("linux"):
        sys.exit("the endurance test needs Linux")
    os.nice(5)
    print(f"{a.seconds} s, seed {a.seed}", flush=True)
    jobs = [multiprocessing.Process(target=one, args=(n, os.path.abspath(a.zyterm), a.seconds,
                                                      a.seed, a.growth))
            for n in a.only or ["tty", "threaded", "tcp"]]
    for j in jobs:
        j.start()
    for j in jobs:
        j.join()
    sys.exit(any(j.exitcode for j in jobs))


if __name__ == "__main__":
    main()
