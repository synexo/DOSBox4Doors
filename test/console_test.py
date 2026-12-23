#!/usr/bin/env python3
"""Phase 5: console I/O mode, terminal profiles, screen replacement,
graphics policy and lockdown (MOUNT, CONFIG -set, IPXNET refused).

  python3 test/console_test.py
"""
import os, socket, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from d4dlib import Root, Conn, Checks, wait_for, free_port, strip_ansi


def main():
    t = Checks("console_test")
    uport = free_port()
    r = Root(rlogin=f"clientuser=%user%\nserveruser=%door%\n[rlogin.u8]\nport={uport}\nprofile=utf8",
             bbs="sysop=Ms. Very Longname")
    ok = False
    try:
        r.door("dirdoor", "title=Dir\nio=console\nrun=DIR C:\\BBS\n", [])
        r.door("con", "title=Console Test\nio=console\nrun=CONTEST\n[replace]\n"
               "\"Your SysOp is: *\" = \"Your SysOp is: %sysop%\"\n", ["CONTEST.COM"])
        r.door("gfx", "io=console\nrun=GFXTEST\ngraphics=end\n", ["GFXTEST.COM"])
        port = free_port()
        r.door("lock", "io=console\n[batch]\nMOUNT E C:\\\nCONFIG -set \"serial serial2=nullmodem port:%d\"\n"
               "IPXNET STARTSERVER\nIMGMOUNT E X.IMG\nECHO DONE-LOCK\n[dosbox]\nipx.ipx=true\n" % port, [])
        r.serve()

        # rlogin + console mode runs dir, in both terminal profiles
        a = Conn.rlogin(r.rport, "Ann", "dirdoor", term="ansi/38400")
        t(a.wait_closed(20), "console door ends when the program ends")
        txt = strip_ansi(a.buf)
        t("RUN" in txt and "BAT" in txt and "DOOR" in txt, "ansi profile: dir output reaches the caller", txt[-300:])
        t(b"\x1b[8;25;80t" not in a.buf and b"\x1b[?25" not in a.buf, "ansi profile: no resize or cursor show/hide sequences")
        t(not any(0xE2 == b for b in a.buf), "ansi profile: no UTF-8")
        wait_for(lambda: not r.nodes_running(), 10)
        x = Conn.rlogin(r.rport, "Xena", "dirdoor", term="xterm-256color/38400")
        t(x.wait_closed(20), "utf8 profile: session ends")
        t("RUN" in x.utf8() and "BAT" in x.utf8(), "utf8 profile: dir output reaches the caller")
        t(b"\x1b[8;25;80t" in x.buf, "utf8 profile: xterm sequences sent")
        wait_for(lambda: not r.nodes_running(), 10)

        # full-screen program: box drawing, keys, screen replacement
        c = Conn.rlogin(r.rport, "Cid", "con", term="ansi/38400")
        t(c.wait_text("Press keys, Q quits"), "full-screen console program drawn for an ansi caller")
        t(b"\xc9\xcd\xcd" in c.buf, "ansi: box drawing as CP437 bytes")
        t("Your SysOp is: Ms. Very Longname" in strip_ansi(c.buf), "screen replacement in console mode")
        rows = [l for l in strip_ansi(c.buf).split("\x1b") if "Longname" in l]
        t(b"Longname" in c.buf and b"\xba" in c.buf.split(b"Longname", 1)[1][:80], "the box border after the replaced text stays")
        c.send("z")
        t(c.wait_text("KEY=z"), "keys reach a program that reads the keyboard")
        c.send(b"\x1b[A")
        c.send("q")
        t(c.wait_closed(15), "program exit ends the session")
        wait_for(lambda: not r.nodes_running(), 10)
        u = Conn.rlogin(r.rport, "Ugo", "con", term="xterm/38400")
        t(u.wait_text("Press keys"), "utf8 caller")
        t("\u2554\u2550\u2550" in u.buf.decode("utf-8", "replace"), "utf8: box drawing as UTF-8")
        # profile=utf8 on a listener wins over an ansi terminal field
        u.close()
        wait_for(lambda: not r.nodes_running(), 10)
        p8 = Conn.rlogin(uport, "Pia", "con", term="ansi/38400")
        t(p8.wait_text("Press keys") and "\u2554\u2550\u2550" in p8.buf.decode("utf-8", "replace"),
          "[rlogin.NAME] profile=utf8 overrides the terminal field")
        u = p8
        # hangup in console mode exits at once
        n = len(r.nodes_running())
        u.close()
        t0 = time.time()
        t(wait_for(lambda: len(r.nodes_running()) < n, 5) and time.time() - t0 < 2, "console mode: hangup ends the node at once")

        # graphics=end
        g = Conn.rlogin(r.rport, "Gina", "gfx")
        t(g.wait_text("graphics mode") and g.wait_closed(10), "graphics=end: the session ends with a message")

        # lockdown
        l = Conn.rlogin(r.rport, "Lou", "lock", term="xterm/38400")
        t(l.wait_closed(20), "lockdown door ran")
        o = l.utf8()
        t("DONE-LOCK" in o, "batch ran to the end", o[-400:])
        t(o.count("not permitted in secure mode") >= 2, "MOUNT and CONFIG -set refused in secure mode")
        t("IPXNET is not available in secure mode" in o, "IPXNET refused in secure mode")
        s = socket.socket()
        busy = s.connect_ex(("127.0.0.1", port)) == 0
        s.close()
        t(not busy, "CONFIG -set could not open a host port")
        ok = True
    finally:
        ok = t.done() and ok
        r.cleanup(ok)
    return ok


if __name__ == "__main__":
    sys.exit(0 if main() else 1)
