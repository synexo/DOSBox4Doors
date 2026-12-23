#!/usr/bin/env python3
"""Phase 6 and IPX: several nodes on one door.

- directory cache: a file another node created is seen by FindFirst and
  IF EXIST (and the problem without SHARE, as a control)
- SHARE through the linked C: trees (test/share_test.py's checks, each node
  reaching the files through its own links), and 2 x 500 locked increments
- IPX: two nodes of an ipx=yes door see each other through the server relay

  python3 test/multi_test.py
"""
import os, shutil, struct, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from d4dlib import Root, Conn, Checks, wait_for, free_port, DOSDIR

CACHE_BATCH = r"""[batch]
IF "%USERNAME%"=="B" GOTO B
ECHO x > C:\DOORS\{D}\X.TMP
ECHO A-DONE
GOTO END
:B
DIR C:\DOORS\{D}\*.TMP
ECHO B-WAIT
PAUSE
IF EXIST C:\DOORS\{D}\X.TMP ECHO B-SEES-X
IF EXIST C:\DOORS\{D}\Y.TMP ECHO B-SEES-Y
TYPE C:\DOORS\{D}\Y.TMP
ECHO B-END
PAUSE
:END
"""


def main():
    t = Checks("multi_test")
    ipxbase = free_port()
    r = Root(rlogin="clientuser=%user%\nserveruser=%door%", server=f"ipxbase={ipxbase}\nlockdown=no")
    ok = False
    try:
        r.door("shr", "io=console\nnodes=2\n" + CACHE_BATCH.replace("{D}", "SHR"), [])
        r.door("noshr", "io=console\nnodes=2\n" + CACHE_BATCH.replace("{D}", "NOSHR") + "[dosbox]\ndos.share=false\n", [])
        r.door("stest", "io=console\nnodes=2\n[batch]\nIF \"%USERNAME%\"==\"C\" GOTO C\nIF \"%USERNAME%\"==\"N\" GOTO N\n"
               "STEST H\nIF ERRORLEVEL 1 ECHO FAIL>NODEA.RES\nIF NOT ERRORLEVEL 1 ECHO PASS>NODEA.RES\nGOTO END\n"
               ":C\nSTEST C\nIF ERRORLEVEL 1 ECHO FAIL>NODEB.RES\nIF NOT ERRORLEVEL 1 ECHO PASS>NODEB.RES\nGOTO END\n"
               ":N\nSTEST N\nIF ERRORLEVEL 1 ECHO FAIL>N%NODE%.RES\nIF NOT ERRORLEVEL 1 ECHO PASS>N%NODE%.RES\n:END\n",
               ["STEST.COM"])
        r.door("ipx", "io=console\nnodes=2\nipx=yes\n[batch]\nIF \"%USERNAME%\"==\"P\" GOTO P\nECHO A-READY\nPAUSE\nGOTO END\n"
               ":P\nIPXNET PING\nECHO P-DONE\nPAUSE\n:END\n", [])
        r.serve()

        # ---- directory cache
        for door, share in (("SHR", True), ("NOSHR", False)):
            b = Conn.rlogin(r.rport, "B", door.lower(), term="xterm")
            t(b.wait_text("B-WAIT", 20), f"{door}: node B listed the directory first")
            a = Conn.rlogin(r.rport, "A", door.lower(), term="xterm")
            t(a.wait_closed(20) and "A-DONE" in a.utf8(), f"{door}: node A created X.TMP and left")
            open(r.path(f"doors/{door.lower()}/y.tmp"), "w").write("HOST-WROTE-Y\r\n")
            time.sleep(0.1)
            b.send("\r")
            b.wait_text("B-END", 10)
            o = b.utf8()
            if share:
                t("B-SEES-X" in o, "a file created by another node is seen by IF EXIST (no RESCAN)", o[-300:])
                t("B-SEES-Y" in o, "a lower-case file created on the host is seen too")
                t("HOST-WROTE-Y" in o, "...and can be opened by name")
            else:
                t("B-SEES-X" not in o, "control: without SHARE (no cache check) the new file stays invisible")
            b.send("\r")
            b.wait_closed(10)
            wait_for(lambda: not r.nodes_running(), 10)

        # ---- SHARE through each node's own linked tree
        shutil.copy(os.path.join(DOSDIR, "STEST.COM"), r.path("doors/stest"))
        with open(r.path("doors/stest/TEST.DAT"), "wb") as f:
            f.write(bytes(range(256)) * 4)
        open(r.path("doors/stest/OTHER.DAT"), "wb").write(b"other")
        a = Conn.rlogin(r.rport, "H", "stest")
        t(wait_for(lambda: os.path.exists(r.path("doors/stest/A.RDY")), 30), "SHARE: node A holds its files")
        b = Conn.rlogin(r.rport, "C", "stest")
        a.wait_closed(60); b.wait_closed(60)
        wait_for(lambda: not r.nodes_running(), 20)
        res = {n: open(r.path(f"doors/stest/{n}.RES")).read().strip() if os.path.exists(r.path(f"doors/stest/{n}.RES")) else "missing"
               for n in ("NODEA", "NODEB")}
        p = r.path("doors/stest/B.OUT")
        out = open(p).read() if os.path.exists(p) else ""
        t(res["NODEA"] == "PASS" and res["NODEB"] == "PASS" and out.count(" ok") == 18 and "FAIL" not in out,
          "SHARE: all 18 sharing-mode, lock, delete and create checks pass through linked trees", f"{res} {out[-200:]}")
        with open(r.path("doors/stest/COUNT.DAT"), "wb") as f:
            f.write(b"\0" * 4)
        a = Conn.rlogin(r.rport, "N", "stest")
        b = Conn.rlogin(r.rport, "N", "stest")
        a.wait_closed(120); b.wait_closed(120)
        wait_for(lambda: not r.nodes_running(), 20)
        v = struct.unpack("<I", open(r.path("doors/stest/COUNT.DAT"), "rb").read(4))[0]
        t(v == 1000, "SHARE: 2 nodes x 500 locked increments = 1000", v)

        # ---- IPX through the relay
        a = Conn.rlogin(r.rport, "A", "ipx", term="xterm")
        t(a.wait_text("A-READY", 20), "IPX: node A connected to the relay")
        p = Conn.rlogin(r.rport, "P", "ipx", term="xterm")
        t(p.wait_text("P-DONE", 30), "IPX: node B pinged")
        o = p.utf8()
        t("esponse from" in o, "IPX: node B gets an answer from node A", o[-400:])
        t("ipx relay for IPX" in r.serverlog() and "node connected" in r.serverlog(), "IPX: relay logged both nodes")
        a.send("\r"); p.send("\r")
        a.wait_closed(10); p.wait_closed(10)
        ok = True
    finally:
        ok = t.done() and ok
        r.cleanup(ok)
    return ok


if __name__ == "__main__":
    sys.exit(0 if main() else 1)
