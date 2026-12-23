#!/usr/bin/env python3
"""Phase 4: caller link and text replacement; acceptance doors (multi-node
FOSSIL door, single-node door with copydrop and a stale lock file, a door
that drives the UART directly).

  python3 test/link_test.py          (SLOW=0 skips the 1-minute idle test)
"""
import os, random, socket, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from d4dlib import Root, Conn, Checks, wait_for

IAC, DONT, DO, WONT, WILL, SB, SE = 255, 254, 253, 252, 251, 250, 240


def replace(r, rules_cfg, data, *extra):
    r.write("config/doors/rep.cfg", "run=DOORTEST /M\n[replace]\n" + rules_cfg)
    r.write("cap.bin", data, "wb")
    res = r.run("replace", "rep", r.path("cap.bin"), "-o", r.path("out.bin"), *extra)
    out = open(r.path("out.bin"), "rb").read() if os.path.exists(r.path("out.bin")) else b""
    return res, out


def main():
    t = Checks("link_test")
    slow = os.environ.get("SLOW", "1") != "0"
    r = Root(rlogin="clientuser=%user%\nserveruser=%door%\nterminal=%ignore%",
             telnet=True, server="hangupgrace=3", bbs="sysop=Ms. Very Longname")
    ok = False
    try:
        os.makedirs(r.path("doors/rep"))
        # ---------------------------------------------- replacement engine
        rules = ('"Your SysOp is: *" = "Your SysOp is: %sysop%"\n'
                 '"Welcome to * BBS, *!" = "Welcome to %bbs%, {2}!"\n'
                 '"press any key" = "Hit a key" nocase\n'
                 '"Visit *.com" = "|11Visit example.org|07" free\n'
                 '"WIDE" = "WIDER TEXT"\n'
                 '"SHORTWORD" = "SW"\n'
                 '"FITME" = "FITTED-TEXT" fit\n'
                 '"FREEW" = "F" free\n')
        cap = (b"Welcome to \x1b[1;33mFoo\x1b[0m BBS, Jane!\r\n"
               b"Your SysOp is: Bob        |\r\n"
               b"PRESS ANY KEY\r\n"
               b"Please Visit foo.com now\r\n"
               b"WIDE      |\x1b[2CWIDE|\r\n"
               b"SHORTWORD|\r\n"
               b"FITME|\r\n"
               b"a FREEW b\r\n"
               b"\x1b[1;5HWIDE\x1b[0m\r\n")
        res, out = replace(r, rules, cap, "-split")
        o = res.stdout.decode()
        t(res.returncode == 0 and "split check: 0 of" in o, "a match split at every byte position gives the same result", o[-200:])
        t(b"Welcome to Test BBS, Jane!\x1b[1;33m\x1b[0m\r\n" in out, "colours inside a match are applied after the replacement")
        t(b"Your SysOp is: Ms. Very Longname|\r\n" in out, "trailing * stops at the column gap; longer text uses up the following spaces")
        t(b"Hit a key    \r\n" in out, "nocase match; shorter text padded to the old width")
        t(b"\x1b[1;36mVisit example.org\x1b[22;37m\x1b[0;37;40m now" in out, "|NN colours, then the program's colour is restored (free)")
        t(b"WIDER TEXT|\x1b[2CWIDE" in out or b"WIDER TEXT|" in out, "longer text keeps the next column in place")
        t(b"SW       |\r\n" in out, "shorter: padded with spaces")
        t(b"FITTE|\r\n" in out, "fit: exactly the old width, cut")
        t(b"a F b\r\n" in out, "free: neither padded nor cut")
        t("never" not in o, "report lists every rule")
        random.seed(437)
        blob = bytes(random.getrandbits(8) for _ in range(65536))
        res, out = replace(r, rules, blob)
        t(out == blob, "binary data that matches no rule passes unchanged")
        z = b"Your SysOp is: Bob\r\n**\x18B00000000000000\r\x8a\x11Your SysOp is: Bob\x18B0800000000022d\r\nOO" + b"Your SysOp is: Bob\r\n"
        res, out = replace(r, rules, z)
        t(out.count(b"Ms. Very Longname") == 2 and b"\x11Your SysOp is: Bob" in out,
          "replacement stops during a Zmodem transfer and resumes after it")

        # ------------------------------------------------ through a node
        r.door("dt", "title=Multi\nrun=DOORTEST /M\nnodes=3\n[replace]\n\"Your SysOp is: *\" = \"Your SysOp is: %sysop%\"\n"
               "\"READY> X\" = \"never shown\"\n", ["DOORTEST.COM"])
        r.door("uart", "run=DOORTEST /U\n[replace]\n\"Your SysOp is: *\" = \"Sysop: %sysop% on node %node%\"\n", ["DOORTEST.COM"])
        r.door("single", "title=Single\nrun=DOORTEST /S\ncopydrop=DOORFILE.SR\ndelete=INUSE.FLG\n", ["DOORTEST.COM"])
        r.door("idle", "run=DOORTEST /M\nidletimeout=1\n", ["DOORTEST.COM"])
        r.serve()
        c = Conn.rlogin(r.rport, "Jane Doe", "dt")
        t(c.wait("Your SysOp is: Ms. Very Longname\r\n"), "door output is rewritten for the caller")
        t0 = time.time()
        got = c.wait("READY> ", 2)
        t(got and time.time() - t0 < 0.15, "a held prompt (start of a match) appears within ~100 ms",
          f"{time.time() - t0:.3f}s")
        c.take()
        t0 = time.time()
        c.send("x")
        t(c.wait("X", 1) and time.time() - t0 < 0.15, "typed keys echo at once", f"{time.time() - t0:.3f}s")
        c.send("q"); c.wait("BYE")

        # UART-driving door: same caller link, replacement too
        u = Conn.rlogin(r.rport, "Uma", "uart")
        t(u.wait("READY> ") and b"DOOR U node=1 user=Uma" in u.buf, "a door that drives the UART directly works")
        t(b"Sysop: Ms. Very Longname on node 1" in u.buf, "replacement also works below the UART")
        u.send("hey"); t(u.wait("HEY"), "UART door gets input")
        u.send("q"); t(u.wait("BYE"), "UART door ends")

        # profiles in fossil mode: CP437 stays CP437 for ansi, UTF-8 for xterm
        a = Conn.rlogin(r.rport, "J\u00f6rg", "dt", term="ansi/38400")
        a.wait("READY> ")
        t(b"user=J\x94rg" in a.buf, "ansi caller gets the door's CP437 bytes")
        a.send("q"); a.wait("BYE")
        x = Conn.rlogin(r.rport, "J\u00f6rg", "dt", term="xterm-256color/38400")
        x.wait("READY> ")
        t("user=J\u00f6rg".encode() in x.buf, "xterm caller gets UTF-8")
        x.send("q"); x.wait("BYE")

        # single-node door: copydrop and a stale lock file
        open(r.path("doors/single/INUSE.FLG"), "w").write("stale")
        s = Conn.rlogin(r.rport, "Sam Single", "single")
        t(s.wait("READY> "), "single-node door starts")
        t(b"DOOR S node=1 user=Sam Single lock=CLEAN" in s.buf, "copydrop: DOORFILE.SR read from the door's directory; delete= removed the stale lock", s.buf[:80])
        t(os.path.exists(r.path("doors/single/DOORFILE.SR")), "DOORFILE.SR copied into the door directory")
        s2 = Conn.rlogin(r.rport, "Second", "single")
        t(s2.wait("in use") and s2.wait_closed(5), "second caller refused")
        t(os.path.exists(r.path("doors/single/INUSE.FLG")), "the door's own lock file exists while it runs (not deleted for the second caller)")
        s.send("q"); s.wait("BYE")
        t(wait_for(lambda: not os.path.exists(r.path("doors/single/DOORFILE.SR")), 8), "copied drop file deleted at session end")

        # hangup: a door that checks carrier exits at once
        h = Conn.rlogin(r.rport, "Hang Up", "dt")
        h.wait("READY> ")
        n = len(r.nodes_running())
        h.close()
        t0 = time.time()
        t(wait_for(lambda: len(r.nodes_running()) < n, 5) and time.time() - t0 < 2.5, "door that checks carrier: node ends at once after hangup")
        # a door that ignores carrier: ended after hangupgrace (3 s here)
        h = Conn.rlogin(r.rport, "Hang Up 2", "single")
        h.wait("READY> ")
        h.close()
        t0 = time.time()
        time.sleep(1.5)
        t(len(r.nodes_running()) == 1, "door that ignores carrier still has its grace time")
        t(wait_for(lambda: not r.nodes_running(), 8) and time.time() - t0 < 6, "...and the node exits after hangupgrace",
          f"{time.time() - t0:.1f}s")
        t("still running 3 s after the hangup" in r.nodelog(1), "logged in the node log")
        t("----- last screen -----" in r.nodelog(1), "the last screen is written to the node log")

        # telnet caller on a fossil door: negotiation, FF escaping, subnegotiation
        r.stop()
        cfg = r.read("config/server.cfg").replace("[telnet]\n", "[telnet]\ndoor=DT\nlogin=guest\n")
        r.write("config/server.cfg", cfg)
        r.serve()
        tc = Conn(r.tport)
        tc.pump(0.5)
        neg = tc.buf
        t(bytes([IAC, WILL, 1]) in neg and bytes([IAC, WILL, 3]) in neg and bytes([IAC, DO, 31]) in neg
          and bytes([IAC, DO, 24]) in neg and bytes([IAC, WILL, 0]) in neg and bytes([IAC, DONT, 34]) in neg,
          "telnet: WILL ECHO, WILL SGA, DO NAWS, DO TTYPE, WILL BINARY, DONT LINEMODE sent")
        tc.send(bytes([IAC, DO, 1, IAC, DO, 3, IAC, WILL, 3, IAC, WILL, 31, IAC, WILL, 24]))
        tc.wait(bytes([IAC, SB, 24, 1, IAC, SE]), 3)
        t(bytes([IAC, SB, 24, 1, IAC, SE]) in tc.buf, "telnet: asks for the terminal type when the client agrees")
        tc.send(bytes([IAC, SB, 31, 0, 80, 0, 25, IAC, SE, IAC, SB, 24, 0]) + b"ANSI" + bytes([IAC, SE]))
        t(tc.wait("READY> ", 15), "telnet caller reaches the door")
        before = tc.buf.count(bytes([IAC]))
        t(b"user=GUEST" in tc.buf, "login=guest names the caller GUEST")
        tc.take()
        tc.send(bytes([IAC, SB, 31, 0, 100, 0, 40, IAC, SE]) + b"ab" + bytes([IAC, IAC]) + b"\r\0")
        tc.wait(b"\r", 3)
        tc.pump(0.5)
        t(tc.buf.startswith(b"AB" + bytes([IAC, IAC])), "window size subnegotiation doesn't leak; FF is doubled both ways", tc.buf[:20])
        t(tc.buf.count(b"\r") == 1 and b"\0" not in tc.buf, "CR NUL from the caller arrives as one CR")
        tc.send(bytes([IAC, DO, 1]))   # already enabled: must not answer (no loops)
        tc.take(); tc.pump(0.5)
        t(bytes([IAC, WILL, 1]) not in tc.buf, "no reply to a request for an option already on (no negotiation loops)")
        tc.send("q")
        t(tc.wait("BYE") and tc.wait_closed(8), "telnet caller ends; door=NAME closes after the door")

        if slow:
            r.stop()
            r.serve()
            i = Conn.rlogin(r.rport, "Idle One", "idle")
            i.wait("READY> ")
            t0 = time.time()
            t(i.wait_closed(75) and 55 < time.time() - t0 < 75, "idletimeout=1: idle caller is disconnected after a minute",
              f"{time.time() - t0:.0f}s")
        ok = True
    finally:
        ok = t.done() and ok
        r.cleanup(ok)
    return ok


if __name__ == "__main__":
    sys.exit(0 if main() else 1)
