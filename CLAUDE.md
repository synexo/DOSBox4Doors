# Project context

**DOSBox4Doors**: a DOS door game server for Linux, built as a fork of
**DOSBox 0.74-3** (GPLv2+). Public, general-purpose project: nothing in code,
defaults, examples or tests may assume a particular BBS package, site, door
collection or layout. Tests use only programs written for this project
(`test/dos/`), never third-party doors.

One binary: called as `dosbox4doors COMMAND` (or `dosbox -doors COMMAND`) it
is the server and sysop tools (`init serve sniff new setup test check who
attach kick replace`); otherwise it is plain DOSBox. The server forks and
execs one DOSBox process per caller (a node). Foundations, also usable alone:

- **Telnet console:** the emulated text-mode screen over TCP/Unix socket
  (CP437 → UTF-8 or raw CP437), keyboard as real scancodes. Sysop client
  (newest wins) plus, in console-mode doors, the caller via the caller link.
- **FOSSIL driver** (`[fossil]`): INT 14h FSC-0015 rev 5 on the emulated COM
  ports; replaces BNU/X00.
- **SHARE** (`[dos] share=true`): sharing modes and 5Ch locks backed by Linux
  OFD locks, so nodes can share files.

Linux/POSIX only. Sysop docs and architecture: `README.md`. The design plan
this was built from is the user's `MULTIUSERDOSBOX.md` (not in the repo).

## Where our changes are

- `git diff upstream-0.74-3` shows **everything** we changed. Start here.
  A fresh clone may lack the tag: `git tag upstream-0.74-3 $(git log
  --format=%H --grep='^Import upstream DOSBox 0.74-3' | tail -1)`.
- Door server (no DOSBox APIs): `src/misc/doorserver.cpp` (entry hook,
  commands, listeners, rlogin/telnet children, IPX relay), `doorconf.cpp`
  (configs, `check`, field mapping, ACL layers, user numbers), `doornode.cpp`
  (sessions, locks, C: tree, RUN.BAT, overlay, cleanup, status),
  `dropfiles.cpp`, `textreplace.cpp`, `telnetcodec.cpp`, `doorutil.cpp`;
  headers `include/doorserver.h`, `doorsession.h`, `textreplace.h`,
  `telnetcodec.h`.
- Node side: `src/misc/callerlink.cpp` + `include/callerlink.h` (`[doornode]`
  section: caller I/O, telnet, profiles, stream replacement, limits, last
  screen), `src/hardware/serialport/doorlink.{h,cpp}` (serial type below the
  UART), `src/dos/drive_cache_sync.cpp`, `src/dos/dos_acl.cpp` +
  `include/dos_acl.h`, `src/hardware/telnetconsole.cpp`,
  `src/hardware/fossil.cpp`, `src/dos/dos_share.cpp` + `include/dos_share.h`.
- Upstream hooks (keep minimal; full table in README "Upstream integration
  points"):
  - `src/gui/sdlmain.cpp`: `DOORSERVER_Main()` at the top of `main()`
  - `src/Makefile.am` (dosbox4doors link), `src/misc/Makefile.am`,
    `src/dos/Makefile.am`, `src/hardware/Makefile.am`,
    `src/hardware/serialport/Makefile.am`: new files
  - `src/dosbox.cpp`: prototypes; `[doornode]` before `[serial]`; `doorlink`
    serial type; `[telnetconsole]` (with `socket`) and `[fossil]` after
    `[serial]`; `share` + `SHARE_Init` in `[dos]`
  - `serialport.cpp`: `CDoorLink`, `CSerial::speedup` (+ `serialport.h`)
  - `include/dos_system.h`, `drive_cache.cpp`: `SyncDir` calls
  - `drive_local.cpp`: SHARE and ACL hooks; `dos.cpp` (5Ch), `dos_files.cpp`
    (error paths)
  - `programs.cpp` (CONFIG refuses changes in secure mode), `ipx.cpp`
    (IPXNET refused in secure mode)
  - Upstream bug fixes in `nullmodem.cpp` (inhsocket rx state, DCD) and
    `misc_util.cpp` (flush on socket close)
- The rest of the tree is upstream DOSBox. Don't read or modify it unless a
  task needs it.

## Rules

- New features go in new files. Upstream files get only minimal hooks.
- Never put third-party door files, names, paths or configs in the repo,
  commits, tests or docs. Keep local door trees out (see `.gitignore`).
- After changing any `Makefile.am` or `configure.ac`, run `./autogen.sh`.
- Generated autotools files are not committed (see `.gitignore`), so a fresh
  clone always needs `./autogen.sh`.
- After changing `src/` or `include/`, regenerate the standalone patch:
  `git add -N src include && git diff upstream-0.74-3 -- src/ include/ > patches/dosbox-0.74-3-dosbox4doors.patch`
- Update README.md (docs, integration table) and this file (decisions, TODO)
  with every behavior change.

## Build

    ./autogen.sh && ./configure && make -j$(nproc)

Dependencies: build-essential autoconf automake libsdl1.2-dev libpng-dev
libsdl-net1.2-dev (without it there is no nullmodem, so no FOSSIL testing).
nasm only for rebuilding `test/dos/*.COM`.

## Test (headless, scripted)

    SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy ./src/dosbox -conf test/test.conf &
    sleep 3
    python3 - <<'PY'
    import socket, time, re
    s = socket.create_connection(("127.0.0.1", 2323)); s.settimeout(0.3)
    def rd(t):
        d = b""; end = time.time() + t
        while time.time() < end:
            try: d += s.recv(65536)
            except socket.timeout: pass
        return d
    rd(2); s.sendall(b"dir\r\0"); out = rd(2)
    print(re.sub(rb"\x1b\[[0-9;?]*[A-Za-z]", b" ", out).decode("utf-8", "replace"))
    PY
    kill %1

Expect a Z:\ directory listing. For interactive testing use
`socat -,raw,echo=0,escape=0x1d TCP:127.0.0.1:2323` (Ctrl-] detaches).

Everything (about ten minutes; each test prints PASS/FAIL, see README
"Tests"): `sh test/run_all.sh` (`SLOW=0` skips the 1-minute idle test).
Door server tests use `test/d4dlib.py` (temporary roots, free ports,
`Conn.rlogin`, `Checks`): `door_test` `server_test` `link_test`
`console_test` `multi_test` `acl_test` `admin_test`. Golden drop files in
`test/golden/` (dates, times and seconds normalized; `UPDATE_GOLDEN=1`
rewrites them).

FOSSIL and SHARE alone:

    python3 test/fossil_test.py            # functional, via inherited socket
    python3 test/fossil_test.py blast      # throughput
    python3 test/fossil_test.py watchdog   # hangup -> exit
    python3 test/share_test.py             # two DOSBox processes, 18 checks
    python3 test/share_test.py count       # 2 x 500 locked increments = 1000

## Design decisions (don't "fix" these without discussion)

Door server:

- One process per node: fork + exec of the same binary. Node (run/lock/node.N)
  and door-node (run/lock/DIR.N) `flock` locks are taken before exec and
  inherited, so they live exactly as long as the node. A crashed server's
  nodes keep running; the restarted server adopts them (session file + held
  lock) and cleans up the rest.
- The server never starts SDL or emulation; `DOORSERVER_Main` runs before
  SDL in `main()`.
- Node config = `run/default.cfg` + optional `config/dosbox.cfg` +
  `run/nodeN/node.cfg` (`[doornode]`, serial1=doorlink in fossil mode,
  `[autoexec]` mount C:, `config -securemode`, `CALL C:\BBS\RUN.BAT`).
- Private C: of symlinks: `C:\DOORS\DIR` -> doors/dir (and `link=`),
  `C:\BBS\NODEn` -> run/drop/DIR/n. All drop formats written always.
- rlogin: no layout is a default; the listener stays closed until %user%
  and %door% are mapped. The client-user field is never logged unless
  mapped to %user%. Never send the 0x80 window-size request.
- `[rlogin]` uses `profile=` for the terminal profile because `terminal=` is
  the handshake field template; doors and `[telnet]` use `terminal=`.
- Caller link sits below the UART (`doorlink`): FOSSIL and direct-UART doors
  both work. DTR from the door is ignored (hangup is the server's job).
  Console mode: hangup ends the node at once; fossil mode: `hangupgrace`.
- Text replacement: trailing `*` stops at a gap of two spaces (keeps box
  borders); hold back at most 30 ms; pause during Zmodem.
- ACL: longest prefix wins, later layers replace earlier rules at or below
  their paths, ancestors of a granted path are readable, `none` = not found
  and hidden. Checked against DOSBox's path and the host realpath().
- Directory cache: `SyncDir` compares the host directory mtime before using
  a cached listing (other nodes change files).
- Lockdown: `CONFIG` setting changes and `IPXNET` refused in secure mode
  (upstream allowed `CONFIG -set`, which can open host ports).
- User numbers: line number in `data/USERS.LST` (created on demand, flock).
- Binary drop files (PCBOARD.SYS 144 bytes, PCBoard 14/15; EXITINFO.BBS
  702 bytes, QuickBBS 2.75 + RA extension as Synchronet writes it) are
  opt-in via `dropfiles=`: layouts vary by version and auto-detecting doors
  might pick them over DOOR.SYS. PCBOARD.SYS: node binary, COM port ASCII.
- When a design choice trades sysop simplicity against effort, choose sysop
  simplicity.

Telnet console:

- Screen scraping of B800/B000 plus the BIOS Data Area, not CTTY/serial.
- Scancode injection via `KEYBOARD_AddKey`, not BIOS keyboard-buffer stuffing.
- Plain POSIX sockets, bound to `INADDR_LOOPBACK`. SDL_net 1.2 can't bind a
  server to a specific address.
- **Newest connection wins.** A dead session can't lock you out.
  Reject-when-busy alternative, in `Accept()`: if `client_fd >= 0`, send a
  "busy" message to the new fd and close it instead of closing the old one.
- Everything runs in the 1 ms tick on the emulation thread. No threads.
- Key events are paced 1 per 3 ticks to avoid 8042 buffer overflow on paste.
- Render runs at ~30 fps (every 33 ticks), diffing against a shadow buffer.
- Output over 1 MiB pending → drop and force a full redraw.
- A lone ESC resolves to the Esc key after ~30 ticks.

FOSSIL:

- Talks to the emulated 16550 through `CSerial`'s register interface, not to
  sockets, so every `[serial]` backend works. UART: IRQs off, FIFO on,
  pumped by a PIC event every 12 byte times (0.02–1 ms).
- `CSerial::speedup` divides the byte time while the FOSSIL has a port
  initialized (default 8, ~90 KiB/s). Restored to 1 after 05h + drain.
- INT 14h stub in a callback slot: signature at +6, chain flag at +31;
  non-FOSSIL ports are chained to the previous (BIOS) handler.
- Never cache `serialports[n]`: `[serial]` is changeable at runtime.
- Watchdog (14h) and reboot (17h) exit DOSBox (`throw 1`, like the
  killswitch): for a BBS node, exiting is the "reboot".

SHARE:

- One host "lock fd" per `DOS_File` (per DOS open), OFD locks on it.
- Sharing modes = read locks on 4 marker bytes at 2^33; set own markers
  first, then check others, back off and retry on conflict (race-safe).
- Compatibility mode = deny none (else one node blocks all others).
- stdio buffering off while SHARE is on (cross-process coherence).
- Delete/rename of a file open anywhere fails (05h), as with real SHARE.

## Known limitations / TODO

- Door server open items: USERS.SYS, node-status files, inter-node messaging devices / INT 2Fh API,
  server notices, per-user file, nightly maintenance, `replacemode=screen`,
  host-level ACL enforcement, SIGHUP doesn't change listeners, telnet
  passwords, contributed door configs and rlogin layouts in `examples/`.

- Text modes 0–3 and 7 only; graphics shows a placeholder.
- US layout symbol mapping; DOS Caps Lock inverts case.
- Mode 7 attributes are approximated; no mouse.
- Possible features: multiple simultaneous viewers, reject-when-busy config
  option, TCP keepalive, ports to dosbox-staging / DOSBox-X (see README).
- FOSSIL: 7Eh/7Fh not supported; `speedup` affects any other user of the
  port while the FOSSIL has it initialized.
- SHARE: 6Ch "replace" re-creates in compatibility mode; only local
  (mounted) drives are tracked; no OFD locks outside Linux (then SHARE only
  reports itself installed).
