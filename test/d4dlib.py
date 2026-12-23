"""Helpers for the DOSBox4Doors tests: a throw-away server root, the test
programs in test/dos/, a server process and rlogin / telnet callers.

Everything runs headless. Tests use only programs written for this project
(test/dos/*.asm), never third-party doors.
"""
import os, re, shutil, signal, socket, subprocess, sys, tempfile, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DOSBOX = os.environ.get("DOSBOX", os.path.join(ROOT, "src", "dosbox"))
DOSDIR = os.path.join(ROOT, "test", "dos")

_ports = [int(os.environ.get("D4D_PORTBASE", "0")) or (20000 + (os.getpid() * 37) % 30000)]


def free_port():
    while True:
        _ports[0] += 1
        p = _ports[0]
        s = socket.socket()
        try:
            s.bind(("127.0.0.1", p))
            s.close()
            return p
        except OSError:
            s.close()


def strip_ansi(b):
    if isinstance(b, bytes):
        b = b.decode("cp437", "replace")
    return re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", " ", b)


class Root:
    """A server root in a temporary directory."""

    def __init__(self, rlogin="", telnet=False, server="", bbs="", replace="", keep=False):
        self.dir = tempfile.mkdtemp(prefix="d4dtest")
        self.keep = keep
        self.rport = free_port()
        self.tport = free_port()
        self.cbase = free_port() + 100
        self.proc = None
        r = self.run("init")
        assert r.returncode == 0, r.stdout
        allowroot = "allowroot=yes\n" if os.geteuid() == 0 else ""
        cfg = f"""[server]
maxnodes=16
consolebase={self.cbase}
timelimit=60
idletimeout=10
hangupgrace=30
{allowroot}{server}
[rlogin]
enabled=yes
address=127.0.0.1
port={self.rport}
{rlogin if rlogin is not None else ''}
[telnet]
enabled={'yes' if telnet else 'no'}
address=127.0.0.1
port={self.tport}
[bbs]
name=Test BBS
sysop=Test Sysop
{bbs}
[replace]
{replace}
"""
        self.write("config/server.cfg", cfg)

    def path(self, rel):
        return os.path.join(self.dir, rel)

    def write(self, rel, text, mode="w"):
        p = self.path(rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, mode) as f:
            f.write(text)
        return p

    def read(self, rel, mode="r"):
        with open(self.path(rel), mode, **({} if "b" in mode else {"errors": "replace"})) as f:
            return f.read()

    def door(self, name, cfg, progs=(), dirname=None):
        d = self.path("doors/" + (dirname or name))
        os.makedirs(d, exist_ok=True)
        for p in progs:
            shutil.copy(os.path.join(DOSDIR, p), d)
        self.write(f"config/doors/{name}.cfg", cfg)
        return d

    def run(self, *args, input=None, timeout=60):
        env = dict(os.environ, DOSBOX4DOORS=self.dir)
        return subprocess.run([DOSBOX, "-doors", *args], input=input, env=env, timeout=timeout,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT)

    def serve(self, wait=True):
        env = dict(os.environ, DOSBOX4DOORS=self.dir)
        start = len(self.serverlog())
        self.log = open(self.path("serve.out"), "a")
        self.proc = subprocess.Popen([DOSBOX, "-doors", "serve"], env=env, stdout=self.log,
                                     stderr=subprocess.STDOUT)
        if wait:
            end = time.time() + 10
            while time.time() < end:
                if "listening" in self.serverlog()[start:] or self.proc.poll() is not None:
                    break
                time.sleep(0.05)
        return self.proc

    def serverlog(self):
        try:
            return self.read("log/server.log")
        except FileNotFoundError:
            return ""

    def nodelog(self, n):
        try:
            return self.read(f"log/node{n}.log", "rb").decode("utf-8", "replace")
        except FileNotFoundError:
            return ""

    def stop(self):
        if self.proc and self.proc.poll() is None:
            self.proc.send_signal(signal.SIGTERM)
            try:
                self.proc.wait(15)
            except subprocess.TimeoutExpired:
                self.proc.kill()
        self.proc = None

    def nodes_running(self):
        out = subprocess.run(["pgrep", "-f", self.dir + "/run/default.cfg"], stdout=subprocess.PIPE)
        return [int(x) for x in out.stdout.split()]

    def cleanup(self, ok):
        self.stop()
        for pid in self.nodes_running():
            try:
                os.kill(pid, signal.SIGKILL)
            except OSError:
                pass
        if ok and not self.keep:
            shutil.rmtree(self.dir, ignore_errors=True)
        else:
            print("root kept:", self.dir)


class Conn:
    """A caller: rlogin (raw) or telnet."""

    def __init__(self, port, timeout=5):
        self.s = socket.create_connection(("127.0.0.1", port), timeout=timeout)
        self.s.settimeout(0.05)
        self.buf = b""
        self.closed = False

    @classmethod
    def rlogin(cls, port, client, server, term="ansi/38400", raw=None):
        c = cls(port)
        c.send(raw if raw is not None else b"\0" + client.encode() + b"\0" + server.encode() + b"\0" + term.encode() + b"\0")
        return c

    def send(self, data):
        if isinstance(data, str):
            data = data.encode()
        self.s.sendall(data)

    def pump(self, t):
        end = time.time() + t
        while time.time() < end:
            try:
                c = self.s.recv(65536)
                if not c:
                    self.closed = True
                    return
                self.buf += c
            except socket.timeout:
                pass
            except OSError:
                self.closed = True
                return

    def wait(self, token, timeout=15):
        if isinstance(token, str):
            token = token.encode()
        end = time.time() + timeout
        while time.time() < end and token not in self.buf and not self.closed:
            self.pump(0.05)
        return token in self.buf

    def wait_text(self, text, timeout=15):
        """For console mode: look for text in the output with ANSI removed."""
        end = time.time() + timeout
        while time.time() < end:
            if text in strip_ansi(self.buf) or text in self.utf8():
                return True
            if self.closed:
                break
            self.pump(0.05)
        return text in strip_ansi(self.buf) or text in self.utf8()

    def utf8(self):
        return re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", " ", self.buf.decode("utf-8", "replace"))

    def wait_closed(self, timeout=15):
        end = time.time() + timeout
        while time.time() < end and not self.closed:
            self.pump(0.05)
        return self.closed

    def take(self):
        b, self.buf = self.buf, b""
        return b

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass


class Checks:
    def __init__(self, name):
        self.name = name
        self.n = 0
        self.failed = 0

    def __call__(self, cond, what, detail=""):
        self.n += 1
        if not cond:
            self.failed += 1
        print(f"  {'ok  ' if cond else 'FAIL'} {what}" + (f"  [{detail}]" if (detail and not cond) else ""))
        sys.stdout.flush()
        return cond

    def done(self):
        ok = self.failed == 0
        print(f"{self.name}: {self.n - self.failed}/{self.n} checks passed")
        print("PASS" if ok else "FAIL")
        return ok


def wait_for(pred, timeout=10, step=0.05):
    end = time.time() + timeout
    while time.time() < end:
        v = pred()
        if v:
            return v
        time.sleep(step)
    return pred()
