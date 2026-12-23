#!/usr/bin/env python3
"""Phase 3: server, rlogin listener, field mappings, nodes and locks.

  python3 test/server_test.py
"""
import os, re, signal, socket, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from d4dlib import Root, Conn, Checks, wait_for, free_port


def main():
    t = Checks("server_test")
    ok = False
    roots = []
    try:
        # ---- no mapping: the rlogin listener refuses to open, and says why
        r0 = Root(rlogin="")
        roots.append(r0)
        r0.door("dt", "run=DOORTEST /M\n", ["DOORTEST.COM"])
        p = r0.serve(wait=False)
        p.wait(10)
        log = r0.serverlog()
        t(p.returncode != 0 and "not mapped" in log and "no listener is open" in log,
          "no field mapping: rlogin listener not opened, reason logged", log[-300:])

        # ---- the usual layout, plus a second listener with another layout
        second = free_port()
        third = free_port()
        fourth = free_port()
        r = Root(rlogin=f"clientuser=%user%\nserveruser=%door%\n\n[rlogin.bbs2]\nport={second}\n"
                        "clientuser=\nserveruser=%user% %node% %door%\nnodemode=given\n\n[rlogin.bbs3]\n"
                        f"port={third}\nclientuser=%ignore%\nserveruser=%user%\nterminal=xtrn=%door%\n\n"
                        f"[rlogin.rx]\nport={fourth}\nclientuser=\n"
                        "serveruser_regex=^([^;]+);([0-9]+);(\\w+)$\nserveruser_groups=user,node,door\n")
        roots.append(r)
        r.door("dt", "title=Multi Test\nrun=DOORTEST /M\nnodes=3\n", ["DOORTEST.COM"])
        r.door("one", "title=Single Test\nrun=DOORTEST /M\nnodes=1\n", ["DOORTEST.COM"], dirname="one")
        r.serve()
        t("rlogin listening" in r.serverlog() and "rlogin.bbs2 listening" in r.serverlog(), "two listeners open")

        # 3 concurrent clients get 3 nodes
        cs = [Conn.rlogin(r.rport, f"Caller {i}", "dt") for i in range(3)]
        t(all(c.wait("READY> ") for c in cs), "3 concurrent callers all reach the door")
        nodes = sorted(re.search(rb"node=(\d)", c.buf).group(1) for c in cs)
        t(nodes == [b"1", b"2", b"3"], "they get door nodes 1, 2, 3", nodes)
        t(len(r.nodes_running()) == 3, "three node processes")
        # door full
        c4 = Conn.rlogin(r.rport, "Caller 4", "dt")
        t(c4.wait("in use, please try again later") and c4.wait_closed(5), "a 4th caller is told the door is in use")
        for c in cs:
            c.send("q")
        t(all(c.wait("BYE") for c in cs), "the three callers leave")
        t(wait_for(lambda: not r.nodes_running(), 10), "their nodes exit")
        # single-node door refuses the second caller
        s1 = Conn.rlogin(r.rport, "Solo", "one")
        t(s1.wait("READY> "), "single-node door: first caller in")
        s2 = Conn.rlogin(r.rport, "Second", "ONE")
        t(s2.wait("Single Test is in use") and s2.wait_closed(5), "single-node door refuses the second caller")
        s1.send("q"); s1.wait("BYE")

        # door name case-insensitive, unknown door, malformed input
        u = Conn.rlogin(r.rport, "X", "nosuch")
        t(u.wait("not available") and u.wait_closed(5), "unknown door rejected with a message")
        t("unknown door 'nosuch'" in r.serverlog(), "the offending door name is logged")
        m = Conn.rlogin(r.rport, "", "", raw=b"\0\0dt\0ansi\0")
        t(m.wait("didn't understand") or m.wait_closed(5), "empty user rejected")

        # missing leading NUL accepted
        n = Conn.rlogin(r.rport, "", "", raw=b"NoLead\0dt\0ansi/9600\0")
        t(n.wait("READY> ") and b"user=NoLead" in n.buf, "missing leading NUL is accepted")
        n.send("q"); n.wait("BYE")
        # missing trailing NUL: third field taken after ~500 ms
        tt = Conn.rlogin(r.rport, "", "", raw=b"\0NoTrail\0dt\0ansi/38400")
        t0 = time.time()
        t(tt.wait("READY> ") and b"user=NoTrail" in tt.buf, "missing trailing NUL: third field taken after a pause")
        tt.send("q"); tt.wait("BYE")
        # handshake timeout (10 s default; set short below)
        # password in client-user never logged unless mapped to %user%
        pw = Conn.rlogin(second, "s3cretpass", "Jane 2 dt")
        t(pw.wait("READY> ") and b"node=2 user=Jane" in pw.buf, "listener bbs2: user, node, door in one field (nodemode=given)")
        pw.send("q"); pw.wait("BYE")
        bad = Conn.rlogin(second, "hunter2pw", "garbage")
        bad.wait_closed(5)
        x = Conn.rlogin(third, "topsecretpw", "Kim", term="xtrn=dt/38400")
        t(x.wait("READY> ") and b"user=Kim" in x.buf, "listener bbs3: door in the terminal field")
        x.send("q"); x.wait("BYE")
        rx = Conn.rlogin(fourth, "", "Lee Ray;3;dt")
        t(rx.wait("READY> ") and b"node=3 user=Lee Ray" in rx.buf, "listener rx: regular expression with numbered groups")
        rx.send("q"); rx.wait("BYE")
        time.sleep(0.5)
        logs = r.serverlog() + "".join(r.nodelog(i) for i in range(1, 6))
        for f in os.listdir(r.path("run")):
            pass
        t("s3cretpass" not in logs and "hunter2pw" not in logs and "topsecretpw" not in logs,
          "the client-user field is never logged when it isn't %user%")
        t("rejected" in r.serverlog() and "client-user not logged" in r.serverlog(), "a rejected handshake logs the other fields")

        # given node out of range / busy
        g = Conn.rlogin(second, "x", "Lee 9 dt")
        t(g.wait("nodes 1 to 3") and g.wait_closed(5), "a given node out of range is rejected")
        hold = Conn.rlogin(r.rport, "Holder", "dt")
        hold.wait("READY> ")
        g2 = Conn.rlogin(second, "x", "Lee 1 dt")
        t(g2.wait("Node 1 of Multi Test is in use"), "a given busy node is rejected")
        hold.send("q"); hold.wait("BYE")
        wait_for(lambda: not r.nodes_running(), 10)

        # allow list: loopback only by default (can't test another host here); bad allow is a config error
        # kill the server: all children exit
        a = Conn.rlogin(r.rport, "Stay", "dt")
        b = Conn.rlogin(r.rport, "Stay2", "dt")
        a.wait("READY> "); b.wait("READY> ")
        t(len(r.nodes_running()) == 2, "two nodes running before the stop")
        r.stop()
        t(wait_for(lambda: not r.nodes_running(), 10), "clean server stop ends all nodes")
        t(a.wait_closed(5) and b.wait_closed(5), "callers are disconnected")
        t(wait_for(lambda: not any(x.startswith("node") for x in os.listdir(r.path("run"))), 5), "sessions cleaned up")

        # server crash: nodes keep running and are adopted by the next server
        r.serve()
        a = Conn.rlogin(r.rport, "Survivor", "dt")
        t(a.wait("READY> "), "caller in before the crash")
        r.proc.send_signal(signal.SIGKILL)
        r.proc.wait()
        time.sleep(0.5)
        t(len(r.nodes_running()) == 1, "after a server crash the node keeps running")
        a.send("x")
        t(a.wait("X"), "and the caller keeps playing")
        r.serve()
        t("adopted node 1" in r.serverlog(), "the restarted server adopts the running node")
        b = Conn.rlogin(r.rport, "New", "dt")
        t(b.wait("READY> ") and b"node=2" in b.buf, "a new caller doesn't get the adopted node")
        a.send("q"); a.wait("BYE")
        t(wait_for(lambda: not os.path.exists(r.path("run/node1")), 10), "adopted node cleaned up when it ends")
        b.send("q"); b.wait("BYE")

        # status registry
        c = Conn.rlogin(r.rport, "Status Check", "dt")
        c.wait("READY> ")
        t(wait_for(lambda: "Status Check" in r.read("run/status"), 8), "run/status lists the active node")
        c.send("q"); c.wait("BYE")
        r.stop()

        # handshake timeout
        r2 = Root(rlogin="clientuser=%user%\nserveruser=%door%\nhandshaketimeout=1")
        roots.append(r2)
        r2.door("dt", "run=DOORTEST /M\n", ["DOORTEST.COM"])
        r2.serve()
        h = Conn(r2.rport)
        h.send(b"\0half")
        t0 = time.time()
        t(h.wait_closed(5) and time.time() - t0 < 3, "handshake timeout closes the connection")
        t("handshake timeout" in r2.serverlog(), "timeout is logged")
        r2.stop()
        ok = True
    finally:
        ok = t.done() and ok
        for x in roots:
            x.cleanup(ok)
    return ok


if __name__ == "__main__":
    sys.exit(0 if main() else 1)
