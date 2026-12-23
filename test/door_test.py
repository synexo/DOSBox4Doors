#!/usr/bin/env python3
"""Phases 1-2: door definitions, check, the private C: tree, RUN.BAT,
drop files (golden files), the NODEn views, and cleanup after kill -9.

  python3 test/door_test.py
"""
import os, struct, re, signal, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from d4dlib import Root, Conn, Checks, wait_for, ROOT

GOLDEN = os.path.join(ROOT, "test", "golden")


def normalize(text):
    # dates, times and seconds-since-midnight change from run to run
    text = re.sub(r"\d\d/\d\d/\d\d \d\d:\d\d", "{DATETIME}", text)
    text = re.sub(r"\d\d:\d\d \d\d/\d\d/\d\d", "{TIMEDATE}", text)
    text = re.sub(r"(?m)^(?!12/31/99|01/01/80)\d\d/\d\d/\d\d\r$", "{DATE}\r", text)
    text = re.sub(r"(?m)^\d\d:\d\d\r$", "{TIME}\r", text)
    return text


def main():
    t = Checks("door_test")
    r = Root(rlogin="clientuser=%user%\nserveruser=%door%", bbs="location=Testville\nphone=555-0100")
    ok = False
    try:
        # the smallest working form: two lines
        r.door("dt", "run=DOORTEST /M\nnodes=3\n", ["DOORTEST.COM"])
        r.door("bn", "run=DOORTEST /M\nnodes=2\ndropfiles=all PCBOARD.SYS EXITINFO.BBS\n", ["DOORTEST.COM"])
        out = r.run("check").stdout.decode()
        t("DT" in out and "0 errors" in out, "check: a two-line door config is ok", out)

        # check finds problems, with file and line
        r.door("bad", "title=Bad\nrun=NOPE\nnodes=2\ncopydrop=DOOR.SYS\ncolour=red\n[batch]\nBNU /L0\nIF EXIST X ( DEL X )\nFOR %%A IN (*.*) DO DEL %%A\n",
               ["DOORTEST.COM"])
        open(r.path("doors/bad/DOOR.SYS"), "w").write("old\r\n")
        os.makedirs(r.path("doors/nocfg"))
        out = r.run("check").stdout.decode()
        t(re.search(r"bad\.cfg:5: unknown key 'colour'", out) is not None, "check: unknown key with file:line", out)
        t("copydrop with nodes above 1" in out, "check: copydrop with nodes=2 is an error")
        t("FOSSIL and SHARE are built in" in out, "check: BNU in [batch] is reported")
        t("no IF ( ... ) blocks" in out, "check: IF ( ) block is rejected")
        t("no FOR" in out, "check: FOR is rejected")
        t("old drop file DOOR.SYS" in out, "check: old drop file shipped in the archive")
        t("doors/nocfg has no config" in out, "check: directory without config is listed")
        rc = r.run("check").returncode
        t(rc == 1, "check exits 1 on errors")
        os.unlink(r.path("config/doors/bad.cfg"))

        # `test`: play the door in this terminal (here: a pipe)
        res = r.run("test", "dt", "-user", "Ann Smith", input=b"abq", timeout=60)
        o = res.stdout.decode("utf-8", "replace")
        t("DOOR M node=1 user=Ann Smith" in o, "test: the door runs from a two-line config and reads C:\\BBS\\DOOR.SYS", o[-300:])
        t("READY> AB" in o and "BYE" in o, "test: input reaches the door, output reaches the terminal")

        # a caller through the server: private and NODEn views
        r.serve()
        a = Conn.rlogin(r.rport, "Jane Doe", "dt")
        t(a.wait("READY> "), "rlogin caller gets the door")
        b = Conn.rlogin(r.rport, "Bob Builder", "dt")
        t(b.wait("READY> "), "second caller gets the door")
        t(b"node=2 user=Bob Builder" in b.buf, "second caller is door node 2", b.buf[:80])
        n1 = r.path("run/node1/c")
        t(os.path.islink(n1 + "/DOORS/DT"), "C:\\DOORS\\DT links to doors/dt")
        t(sorted(os.listdir(n1 + "/DOORS")) == ["DT"], "only this door is visible in C:\\DOORS")
        t(os.path.islink(n1 + "/BBS/NODE1") and os.path.islink(n1 + "/BBS/NODE3"), "C:\\BBS\\NODE1..3 are links")
        own = open(n1 + "/BBS/DOOR.SYS").read()
        t("Jane Doe" in own, "C:\\BBS\\DOOR.SYS is this caller's")
        t("Bob Builder" in open(n1 + "/BBS/NODE2/DOOR.SYS").read(), "C:\\BBS\\NODE2 shows the other node's drop files")
        t(open(r.path("run/node2/c/BBS/NODE1/DOOR.SYS")).read() == own, "node 2 sees node 1 through NODE1")
        names = os.listdir(n1 + "/BBS")
        t(all(n == n.upper() for n in names), "drop file names are upper case", names)
        t(not any(os.path.islink(os.path.join(r.path("run/drop/dt/1"), f)) for f in os.listdir(r.path("run/drop/dt/1"))),
          "NODEn directories contain files only, no links")
        bat = open(n1 + "/BBS/RUN.BAT", newline="").read()
        t("SET NODE=1\r\n" in bat and "SET BBS=C:\\BBS\r\n" in bat and "CALL DOORTEST /M\r\n" in bat,
          "RUN.BAT sets the variables and CALLs run=")

        # golden drop files (dates and times normalized)
        os.makedirs(GOLDEN, exist_ok=True)
        update = os.environ.get("UPDATE_GOLDEN") == "1"
        for f in ["DOOR.SYS", "DORINFO1.DEF", "DOORFILE.SR", "CHAIN.TXT", "DOOR32.SYS", "CALLINFO.BBS",
                  "SFDOORS.DAT", "TRIBBS.SYS"]:
            got = normalize(open(n1 + "/BBS/" + f, newline="").read())
            # seconds since midnight at logon
            lines = got.split("\r\n")
            for i in {"CHAIN.TXT": [23], "SFDOORS.DAT": [7, 14]}.get(f, []):
                if i < len(lines) and lines[i].isdigit():
                    lines[i] = "{SECONDS}"
            got = "\r\n".join(lines)
            gp = os.path.join(GOLDEN, f)
            if update or not os.path.exists(gp):
                open(gp, "w", newline="").write(got)
            want = open(gp, newline="").read()
            t(got == want, f"golden {f}", f"diff against {gp}")
        t(open(r.path("run/node2/c/BBS/DORINFO2.DEF")).read().startswith("TEST BBS"), "DORINFO2.DEF on door node 2")
        t(not os.path.exists(n1 + "/BBS/DORINFO2.DEF"), "no DORINFO2.DEF on door node 1")
        t(open(n1 + "/BBS/DOOR.SYS", newline="").read().count("\r\n") == 52, "DOOR.SYS has 52 lines")

        # cleanup after kill -9 of a node
        pid = int(re.search(r"pid=(\d+)", r.read("run/node1/session")).group(1))
        os.kill(pid, signal.SIGKILL)
        gone = wait_for(lambda: not os.path.exists(r.path("run/node1")), 10)
        t(gone, "run/node1 removed after kill -9 of the node")
        t(os.listdir(r.path("run/drop/dt/1")) == [], "door node 1 drop files emptied (others won't think the caller is on)")
        t(os.path.exists(r.path("run/node2/c/BBS/DOOR.SYS")), "the other node is untouched")
        b.send("q")
        t(b.wait("BYE"), "other caller still plays")
        t(wait_for(lambda: not os.path.exists(r.path("run/node2")), 10), "normal end cleans up too")

        # the drop file values follow the caller
        c = Conn.rlogin(r.rport, "Carl\x01 <Evil> %PATH% | Name", "dt")
        t(c.wait("READY> "), "a caller with odd characters gets in")
        t(b"user=Carl Evil PATH Name" in c.buf, "user name sanitised (controls, % < > | removed)", c.buf[:60])
        c.send("q"); c.wait("BYE")
        wait_for(lambda: not r.nodes_running(), 10)

        # binary drop files, on request
        t(not os.path.exists(r.path("run/drop/dt/1/PCBOARD.SYS")), "binary formats only when asked for")
        bx = Conn.rlogin(r.rport, "Jo Binary", "bn")
        by = Conn.rlogin(r.rport, "Second User", "bn")
        t(bx.wait("READY> ") and by.wait("READY> "), "door with binary drop files starts")
        own = os.path.join(r.path("run/node1/c/BBS"))
        nd = 1 if b"Jo Binary" in open(own + "/DOOR.SYS", "rb").read() else 2
        pcb = open(own + "/PCBOARD.SYS", "rb").read()
        t(len(pcb) == 144, "PCBOARD.SYS is 144 bytes", len(pcb))
        t(pcb[25:40] == b"JO".ljust(15) and pcb[84:109] == b"JO BINARY".ljust(25), "PCBOARD.SYS names", pcb[25:110])
        t(pcb[111] == nd and pcb[125:126] == b"1" and pcb[11:12] == b"Y", "PCBOARD.SYS node (binary), COM port (digit), graphics")
        tl = struct.unpack("<h", pcb[61:63])[0]
        t(tl == 60 and struct.unpack("<h", pcb[109:111])[0] == 60, "PCBOARD.SYS time allowed and left", tl)
        ex = open(own + "/EXITINFO.BBS", "rb").read()
        t(len(ex) == 702, "EXITINFO.BBS is 702 bytes", len(ex))
        t(struct.unpack("<H", ex[0:2])[0] == 38400, "EXITINFO.BBS baud rate")
        ui = 2 + 168 + 71
        t(ex[ui] == 9 and ex[ui + 1:ui + 10] == b"Jo Binary", "EXITINFO.BBS user name (Pascal string)", ex[ui:ui + 12])
        t(struct.unpack("<h", ex[435:437])[0] == 60, "EXITINFO.BBS time limit")
        t(ex[701] == 1 and ex[ui + 119] & 0x08, "EXITINFO.BBS ANSI flags")
        t(b"Second User" in open(own + "/NODE%d/EXITINFO.BBS" % (3 - nd), "rb").read(), "NODEn view has the other caller's EXITINFO.BBS")
        bx.send("q"); bx.wait("BYE"); by.send("q"); by.wait("BYE")
        ok = True
    finally:
        ok = t.done() and ok
        r.cleanup(ok)
    return ok


if __name__ == "__main__":
    sys.exit(0 if main() else 1)
