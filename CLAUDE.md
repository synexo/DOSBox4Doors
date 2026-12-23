# Project context

Fork of **DOSBox 0.74-3** (GPLv2+) for running BBS doors on Linux:

- **Telnet console:** the emulated text-mode screen is served over TCP on
  127.0.0.1 (CP437 → UTF-8, ANSI colors), and keyboard input is injected as
  real scancodes.
- **FOSSIL driver** (`[fossil]`): INT 14h FSC-0015 rev 5 on top of the
  emulated COM ports; replaces BNU/X00.
- **SHARE** (`[dos] share=true`): sharing modes and INT 21h 5Ch locks backed
  by Linux OFD locks, so several DOSBox processes (BBS nodes) can share
  files; replaces SHARE.EXE/FAKESHAR.COM.

Linux/POSIX only. Full architecture and porting notes: `README.md` ("How it
works", "FOSSIL driver", "SHARE and file locking", "Porting guide").

## Where our changes are

- `git diff upstream-0.74-3` shows **everything** we changed. Start here.
- Feature code: `src/hardware/telnetconsole.cpp`, `src/hardware/fossil.cpp`,
  `src/dos/dos_share.cpp` + `include/dos_share.h`
- Upstream hooks (keep minimal; full table in README "Upstream integration
  points"):
  - `src/hardware/Makefile.am`, `src/dos/Makefile.am`: new files
  - `src/dosbox.cpp`: prototypes; `[telnetconsole]` and `[fossil]` sections
    after `[serial]`; `share` property + `SHARE_Init` in `[dos]`
  - `include/serialport.h`, `serialport.cpp`: `CSerial::speedup`
  - `src/dos/dos.cpp` (5Ch), `dos_files.cpp` (error paths),
    `drive_local.cpp` (open/create/unlink/rename/read/write/close)
  - Upstream bug fixes in `nullmodem.cpp` (inhsocket rx state, DCD) and
    `misc_util.cpp` (flush on socket close)
- The rest of the tree is upstream DOSBox. Don't read or modify it unless a
  task needs it.

## Rules

- New features go in new files. Upstream files get only minimal hooks.
- After changing any `Makefile.am` or `configure.ac`, run `./autogen.sh`.
- Generated autotools files are not committed (see `.gitignore`), so a fresh
  clone always needs `./autogen.sh`.
- After changing `src/` or `include/`, regenerate the standalone patch:
  `git add -N src include && git diff upstream-0.74-3 -- src/ include/ > patches/dosbox-0.74-3-telnetconsole.patch`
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

FOSSIL and SHARE (each prints PASS/FAIL; see README "Tests"):

    python3 test/fossil_test.py            # functional, via inherited socket
    python3 test/fossil_test.py blast      # throughput
    python3 test/fossil_test.py watchdog   # hangup -> exit
    python3 test/share_test.py             # two DOSBox processes, 18 checks
    python3 test/share_test.py count       # 2 x 500 locked increments = 1000

## Design decisions (don't "fix" these without discussion)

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
