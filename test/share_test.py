#!/usr/bin/env python3
"""Headless SHARE test with two DOSBox processes on one shared directory.

  python3 test/share_test.py          # sharing modes / locks (STEST H + STEST C)
  python3 test/share_test.py count    # 2 nodes x 500 locked increments = 1000
Env: DOSBOX (binary, default ./src/dosbox)
"""
import os, shutil, struct, subprocess, sys, tempfile, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DOSBOX = os.environ.get("DOSBOX", os.path.join(ROOT, "src", "dosbox"))
mode = sys.argv[1] if len(sys.argv) > 1 else "modes"

work = tempfile.mkdtemp(prefix="sharetest")
shutil.copy(os.path.join(ROOT, "test", "dos", "STEST.COM"), work)
env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy")
procs = []

def node(name, arg):
    conf = os.path.join(work, f"{name}.conf")
    with open(conf, "w") as f:
        f.write(f"""[sdl]
priority=normal,normal
[cpu]
cycles=max
[dos]
share=true
[autoexec]
mount c "{work}"
c:
STEST {arg}
if errorlevel 1 echo FAIL>{name}.RES
if not errorlevel 1 echo PASS>{name}.RES
exit
""")
    log = open(os.path.join(work, f"{name}.log"), "w")
    p = subprocess.Popen([DOSBOX, "-conf", conf], env=env, stdout=log, stderr=log)
    procs.append(p)
    return p

def wait_for(path, timeout):
    end = time.time() + timeout
    while time.time() < end:
        if os.path.exists(path): return True
        time.sleep(0.05)
    return False

def result(name):
    path = os.path.join(work, f"{name}.RES")
    return os.path.exists(path) and open(path).read().startswith("PASS")

ok = False
try:
    if mode == "count":
        with open(os.path.join(work, "COUNT.DAT"), "wb") as f:
            f.write(b"\0" * 4)
        a, b = node("NODE1", "N"), node("NODE2", "N")
        a.wait(120); b.wait(120)
        value = struct.unpack("<I", open(os.path.join(work, "COUNT.DAT"), "rb").read(4))[0]
        print("COUNT.DAT =", value, "(expected 1000)")
        ok = value == 1000 and result("NODE1") and result("NODE2")
    else:
        with open(os.path.join(work, "TEST.DAT"), "wb") as f:
            f.write(bytes(range(256)) * 4)
        open(os.path.join(work, "OTHER.DAT"), "wb").write(b"other")
        a = node("NODEA", "H")
        if not wait_for(os.path.join(work, "A.RDY"), 30):
            print("node A did not get ready")
        else:
            b = node("NODEB", "C")
            b.wait(60); a.wait(30)
            out = open(os.path.join(work, "B.OUT")).read()
            print(out, end="")
            ok = result("NODEA") and result("NODEB") and "FAIL" not in out \
                 and out.count(" ok") == 18
            print("node A:", "PASS" if result("NODEA") else "FAIL",
                  "| node B:", "PASS" if result("NODEB") else "FAIL")
finally:
    for p in procs:
        if p.poll() is None: p.kill()
    if ok: shutil.rmtree(work)
    else: print("work dir kept:", work)
print("PASS" if ok else "FAIL")
sys.exit(0 if ok else 1)
