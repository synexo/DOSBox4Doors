#!/usr/bin/env python3
"""Phase 9: directory access control.

A read-only path refuses create/write/unlink/rename; a none path is
invisible to DIR and open; '..' and symlink escapes are refused; layers
(base, door, listener) combine as documented.

  python3 test/acl_test.py
"""
import os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from d4dlib import Root, Conn, Checks, wait_for

BATCH = r"""[batch]
ECHO X > C:\DOORS\RO\NEW.TXT
IF EXIST C:\DOORS\RO\NEW.TXT ECHO RO-CREATED
TYPE C:\DOORS\RO\READ.ME
DEL C:\DOORS\RO\READ.ME
IF EXIST C:\DOORS\RO\READ.ME ECHO RO-STILL-THERE
REN C:\DOORS\RO\READ.ME MOVED.ME
IF EXIST C:\DOORS\RO\READ.ME ECHO RO-NOT-RENAMED
MD C:\DOORS\RO\SUB
IF EXIST C:\DOORS\RO\SUB\NUL ECHO RO-MKDIR
ECHO Y > C:\DOORS\ACL\OK.TXT
IF EXIST C:\DOORS\ACL\OK.TXT ECHO RW-OK
ECHO -DIR-
DIR C:\DOORS
ECHO -HID-
TYPE C:\DOORS\HID\SECRET.TXT
IF EXIST C:\DOORS\HID\SECRET.TXT ECHO HID-VISIBLE
CD C:\DOORS\HID
ECHO -ESC-
TYPE C:\DOORS\ACL\ESC\SECRET.TXT
IF EXIST C:\DOORS\ACL\ESC\SECRET.TXT ECHO ESC-VISIBLE
TYPE C:\DOORS\..\..\SESSION
ECHO ACL-END
"""


def main():
    t = Checks("acl_test")
    r = Root(rlogin="clientuser=%user%\nserveruser=%door%", telnet=True,
             server="acl=base, door:%door%, listener:telnet=guest\n\n[acl.base]\ndefault=none\nC:\\BBS = write\n\n"
                    "[acl.guest]\nC:\\DOORS = read\n")
    ok = False
    try:
        r.door("acl", "io=console\nlink=ro, hid\n" + BATCH + "[acl]\nC:\\DOORS\\ACL = write\nC:\\DOORS\\RO = read\n", [])
        os.makedirs(r.path("doors/ro")); os.makedirs(r.path("doors/hid")); os.makedirs(r.path("outside"))
        open(r.path("doors/ro/READ.ME"), "w").write("RO-CONTENT\r\n")
        open(r.path("doors/hid/SECRET.TXT"), "w").write("HID-CONTENT\r\n")
        open(r.path("outside/SECRET.TXT"), "w").write("ESCAPED-CONTENT\r\n")
        os.symlink(r.path("outside"), r.path("doors/acl/esc"))
        r.write("config/server.cfg", r.read("config/server.cfg").replace("[telnet]\n", "[telnet]\nlogin=guest\ndoor=ACL\n"))
        out = r.run("check").stdout.decode()
        t("0 errors" in out, "ACL config is valid", out[-300:])
        r.serve()

        c = Conn.rlogin(r.rport, "Ann", "acl", term="xterm")
        t(c.wait_closed(30), "ACL door ran")
        o = c.utf8()
        t("ACL-END" in o, "batch ran to the end", o[-500:])
        t("RO-CREATED" not in o and not os.path.exists(r.path("doors/ro/NEW.TXT")), "read: create refused")
        t("RO-CONTENT" in o, "read: files can be read")
        t("RO-STILL-THERE" in o and os.path.exists(r.path("doors/ro/READ.ME")), "read: delete refused")
        t("RO-NOT-RENAMED" in o and not os.path.exists(r.path("doors/ro/MOVED.ME")), "read: rename refused")
        t(not os.path.exists(r.path("doors/ro/SUB")), "read: mkdir refused")
        t("RW-OK" in o and os.path.exists(r.path("doors/acl/OK.TXT")), "write: the door's own directory is writable")
        d = o[o.find("-DIR-"):o.find("-HID-")]
        t("ACL" in d and "RO" in d and "HID" not in d, "none: hidden from DIR", d)
        h = o[o.find("-HID-"):o.find("-ESC-")]
        t("HID-CONTENT" not in h and "HID-VISIBLE" not in h, "none: can't be opened, IF EXIST says no")
        e = o[o.find("-ESC-"):]
        t("ESCAPED-CONTENT" not in e and "ESC-VISIBLE" not in e, "symlink escape out of the linked tree refused")
        t("pid=" not in e, "'..' can't climb out of C:")
        acl = r.read("log/node1.log")
        t("ACL: " in acl, "node logs its ACL")

        # layers: a telnet guest gets C:\DOORS = read, which overrides the door's write
        wait_for(lambda: not r.nodes_running(), 10)
        os.unlink(r.path("doors/acl/OK.TXT"))
        tc = Conn(r.tport)
        tc.pump(1.6)
        t(tc.wait_closed(30), "telnet guest ran the ACL door")
        o = tc.utf8()
        t("RW-OK" not in o and not os.path.exists(r.path("doors/acl/OK.TXT")),
          "listener layer: telnet guests get read-only doors (later layer overrides)", o[-300:])
        t("RO-CONTENT" in o, "listener layer: reading still works")
        ok = True
    finally:
        ok = t.done() and ok
        r.cleanup(ok)
    return ok


if __name__ == "__main__":
    sys.exit(0 if main() else 1)
