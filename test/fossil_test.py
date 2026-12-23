#!/usr/bin/env python3
"""Headless FOSSIL test: DOSBox gets a connected TCP socket the way a BBS
passes one (serial1=nullmodem inhsocket:1, -socket N), runs a door-like
test program and this script plays the caller.

  python3 test/fossil_test.py            # functional test (FTEST.COM)
  python3 test/fossil_test.py blast      # throughput test (FBLAST.COM)
  python3 test/fossil_test.py watchdog   # hangup with fn 14h on -> exit
Env: DOSBOX (binary, default ./src/dosbox), SPEEDUP (default 8)
"""
import os, socket, subprocess, sys, tempfile, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DOSBOX = os.environ.get("DOSBOX", os.path.join(ROOT, "src", "dosbox"))
DOSDIR = os.path.join(ROOT, "test", "dos")
mode = sys.argv[1] if len(sys.argv) > 1 else "func"
prog = {"blast": "FBLAST.COM", "watchdog": "FWATCH.COM"}.get(mode, "FTEST.COM")
speedup = os.environ.get("SPEEDUP", "8")

OUTDIR = tempfile.mkdtemp()
lst = socket.socket(); lst.bind(("127.0.0.1", 0)); lst.listen(1)
caller = socket.create_connection(lst.getsockname())
door_side, _ = lst.accept()

conf = tempfile.NamedTemporaryFile("w", suffix=".conf", delete=False)
conf.write(f"""[sdl]
priority=normal,normal
[cpu]
cycles=max
[serial]
serial1=nullmodem inhsocket:1
serial2=dummy
[fossil]
enabled=true
ports=1
speedup={speedup}
[autoexec]
mount c "{DOSDIR}"
mount d "{OUTDIR}"
c:
{prog}
if not errorlevel 1 echo PASS>D:\\RESULT.TXT
exit
""")
conf.close()
env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy")
log = open(os.path.join(tempfile.gettempdir(), "fossil_test.log"), "w")
dosbox = subprocess.Popen([DOSBOX, "-conf", conf.name, "-socket", str(door_side.fileno())],
                          pass_fds=[door_side.fileno()], env=env, stdout=log, stderr=log)
door_side.close()
caller.settimeout(0.2)

def read_until(token, timeout):
    data = b""; end = time.time() + timeout
    while time.time() < end and token not in data:
        try:
            chunk = caller.recv(65536)
            if not chunk: break
            data += chunk
        except socket.timeout:
            pass
    return data

ok = False
try:
    if mode == "watchdog":
        hello = read_until(b"WATCHING\r\n", 15)
        caller.close()                       # hang up
        t0 = time.time()
        try:
            dosbox.wait(timeout=20)
        except subprocess.TimeoutExpired:
            pass
        ok = hello.endswith(b"WATCHING\r\n") and dosbox.poll() is not None
        print(f"hangup -> dosbox exited: {dosbox.poll() is not None} "
              f"after {time.time()-t0:.2f}s")
        print("PASS" if ok else "FAIL")
        sys.exit(0 if ok else 1)
    if mode == "blast":
        time.sleep(2)
        caller.sendall(b"G")
        t0 = time.time()
        data = read_until(b"END\r\n", 120)
        dt = time.time() - t0
        n = len(data) - 5
        ok = data.endswith(b"END\r\n") and n == 256 * 1024 and \
             all(data[i] == 65 + (i % 256) % 26 for i in range(0, n, 997))
        print(f"received {n} bytes in {dt:.2f}s = {n/dt/1024:.1f} KiB/s "
              f"(speedup={speedup}) {'OK' if ok else 'BAD DATA'}")
    else:
        hello = read_until(b"\r\n", 15)
        print("door says:", hello)
        msg = b"hello, fossil! 0123456789" * 8
        caller.sendall(msg)
        echo = read_until(msg.upper(), 10)
        print("echo ok:", msg.upper() in echo, len(echo), echo[:80])
        caller.sendall(b"Q")
        time.sleep(0.5)
        caller.sendall(b"ABCDE")
        bye = read_until(b"BYE\r\n", 10)
        print("bye:", bye)
        ok = hello.startswith(b"READY DOSBox built-in FOSSIL") and \
             msg.upper() in echo and bye.endswith(b"BYE\r\n")
    rc = dosbox.wait(timeout=30)
    res = os.path.join(OUTDIR, "RESULT.TXT")
    dos_ok = os.path.exists(res) and open(res).read().startswith("PASS")
    print("dosbox exit code:", rc, "- DOS program errorlevel 0:", dos_ok)
    ok = ok and dos_ok
finally:
    if dosbox.poll() is None:
        dosbox.kill()
    log.close()
    os.unlink(conf.name)
print("PASS" if ok else "FAIL")
sys.exit(0 if ok else 1)
