#!/usr/bin/env python3
"""Phases 7-8: multi-session telnet listener (name prompt, menu, back to
the menu after a door), sniff, who, kick, attach (sysop spectator sees the
original screen), and attach through a Unix socket with consolebase=0.

  python3 test/admin_test.py
"""
import os, re, signal, socket, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from d4dlib import Root, Conn, Checks, wait_for, free_port, DOSBOX

IAC, WILL, DO = 255, 251, 253


def attach(r, node, seconds=2.5, keys=b"", ro=True):
    env = dict(os.environ, DOSBOX4DOORS=r.dir)
    p = subprocess.Popen([DOSBOX, "-doors", "attach", str(node)] + (["-ro"] if ro else []), env=env,
                         stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    time.sleep(0.8)
    if keys:
        p.stdin.write(keys); p.stdin.flush()
    time.sleep(seconds)
    p.send_signal(signal.SIGTERM)
    out, err = p.communicate(timeout=5)
    return out, err


def main():
    t = Checks("admin_test")
    r = Root(rlogin="clientuser=%user%\nserveruser=%door%", telnet=True, bbs="sysop=Ms. Very Longname")
    ok = False
    try:
        r.door("dt", "title=Door Test\nrun=DOORTEST /M\nnodes=4\n", ["DOORTEST.COM"])
        r.door("con", "title=Console Test\nio=console\nrun=CONTEST\n[replace]\n"
               "\"Your SysOp is: *\" = \"Your SysOp is: %sysop%\"\n", ["CONTEST.COM"])
        r.door("hidden", "title=Not In Menu\nrun=DOORTEST /M\nmenu=no\n", ["DOORTEST.COM"])
        r.serve()

        # ---- telnet: name prompt, menu, door, back to the menu
        c = Conn(r.tport)
        c.send(bytes([IAC, WILL, 24, IAC, WILL, 31, IAC, DO, 1, IAC, DO, 3]))
        c.pump(0.3)
        c.send(bytes([255, 250, 24, 0]) + b"XTERM" + bytes([255, 240]) + bytes([255, 250, 31, 0, 80, 0, 25, 255, 240]))
        t(c.wait("Your name: "), "telnet: asks for a name")
        c.send("Tina Telnet\r\n")
        t(c.wait("Your choice: "), "telnet: shows the menu")
        menu = c.buf.decode("utf-8", "replace")
        t("1  Console Test" in menu and "2  Door Test" in menu, "menu lists the doors", menu[-200:])
        t("Not In Menu" not in menu, "menu=no doors are left out")
        c.take()
        c.send("2\r\n")
        t(c.wait("READY> "), "telnet: the chosen door runs")
        t(b"user=Tina Telnet" in c.buf, "the name typed is the caller's name")
        # who
        w = r.run("who").stdout.decode("utf-8", "replace")
        t("Tina Telnet" in w and "DT" in w and "telnet" in w, "who lists the telnet caller", w)
        c.send("q")
        t(c.wait("BYE"), "door ends")
        c.take()
        t(c.wait("Your choice: ", 15), "after the door the caller is back at the menu")
        c.send("1\r\n")
        t(c.wait_text("Press keys", 20), "a console door from the menu (telnet + console mode)")
        t("\u2554" in c.buf.decode("utf-8", "replace"), "XTERM terminal type -> UTF-8 profile")
        c.take()
        c.send("q")
        t(c.wait("Your choice: ", 15), "back at the menu again")
        c.send("q\r\n")
        t(c.wait("Goodbye") and c.wait_closed(5), "Q at the menu says goodbye")

        # ---- attach: the sysop sees the original screen, replacement only for the caller
        k = Conn.rlogin(r.rport, "Kim", "con", term="xterm")
        k.wait_text("Press keys")
        node = int(re.search(r"node=(\d+)", r.read(f"run/node1/session") if os.path.exists(r.path("run/node1/session")) else "node=1").group(1))
        out, err = attach(r, 1)
        o = out.decode("utf-8", "replace")
        t("Your SysOp is: Bob" in o, "attach: the sysop sees the original screen", o[-200:])
        t("Longname" in k.utf8(), "...while the caller sees the replaced text")
        out, err = attach(r, 1, keys=b"s", ro=False)
        t(k.wait_text("KEY=s", 5), "attach without -ro: the sysop's keys reach the program")
        out, err = attach(r, 1, keys=b"r", ro=True)
        time.sleep(0.5)
        t("KEY=r" not in k.utf8(), "attach -ro: keys are not sent")
        # kick
        res = r.run("kick", "1")
        t(res.returncode == 0 and k.wait_closed(8), "kick ends the session", res.stdout)
        t(wait_for(lambda: not r.nodes_running(), 8), "kicked node is gone")
        w = r.run("who").stdout.decode()
        t("No active nodes" in w, "who: nothing left")
        r.stop()

        # ---- consolebase=0: attach through a Unix socket in run/nodeN (mode 0600)
        cfg = re.sub(r"consolebase=\d+", "consolebase=0", r.read("config/server.cfg"))
        r.write("config/server.cfg", cfg)
        r.serve()
        k = Conn.rlogin(r.rport, "Kim", "con", term="xterm")
        k.wait_text("Press keys")
        sock = r.path("run/node1/CONSOLE")
        t(os.path.exists(sock) and (os.stat(sock).st_mode & 0o777) == 0o600, "consolebase=0: console is a Unix socket with mode 0600")
        out, err = attach(r, 1)
        t("Your SysOp is: Bob" in out.decode("utf-8", "replace"), "attach works through the Unix socket")
        k.send("q"); k.wait_closed(10)
        r.stop()

        # ---- sniff
        port = free_port()
        env = dict(os.environ, DOSBOX4DOORS=r.dir)
        p = subprocess.Popen([DOSBOX, "-doors", "sniff", "-port", str(port)], env=env, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT)
        time.sleep(0.5)
        s = Conn.rlogin(port, "Jane Doe", "DT", term="ansi/38400")
        s.wait_closed(5)
        out = p.communicate(timeout=10)[0].decode()
        t('client-user  "Jane Doe"' in out and 'server-user  "DT"  matches config/doors/dt.cfg' in out
          and 'terminal     "ansi/38400"' in out, "sniff shows the three fields and the matching door", out)
        ok = True
    finally:
        ok = t.done() and ok
        r.cleanup(ok)
    return ok


if __name__ == "__main__":
    sys.exit(0 if main() else 1)
