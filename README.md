# DOSBox Telnet Console (BBS door fork)

A small set of extensions to **DOSBox 0.74-3** for running BBS doors on Linux:

- **Telnet console:** serves the emulated machine's text-mode screen and
  keyboard over a local TCP (telnet) connection (sysop view).
- **Built-in FOSSIL driver:** INT 14h FOSSIL (FSC-0015 rev 5) on top of the
  emulated COM ports, replacing BNU/X00. See [FOSSIL driver](#fossil-driver).
- **Built-in SHARE:** sharing modes and INT 21h 5Ch record locking backed by
  host locks, so several DOSBox processes (one per node) can share door data
  files. Replaces SHARE.EXE/FAKESHAR.COM. See
  [SHARE and file locking](#share-and-file-locking).

The rest of this section is about the telnet console.

Connect from any terminal and you are "at the console" of the DOS machine:
the prompt, full-screen programs (EDIT, Norton Commander, BBS sysop screens,
etc.), colors, and CP437 box-drawing characters all work. Keystrokes are
delivered as real scancodes, so even programs that read the keyboard hardware
directly see them.

Unlike `CTTY COM1` over a serial nullmodem, this does not depend on programs
using DOS/BIOS console I/O. It reads video memory directly, so anything drawn
in text mode is visible.

---

## Features

- Text modes 0–3 and 7, any row/column count the BIOS reports (80×25, 80×43,
  80×50, 40-column, etc.)
- CP437 → UTF-8 translation (box drawing, accented letters, symbols)
- 16 colors via ANSI; bit 7 as blink or bright background (configurable)
- Cursor position and visibility tracking
- Keyboard: letters, digits, symbols, Enter/Tab/Backspace/Esc, arrows,
  Home/End/PgUp/PgDn/Ins/Del, F1–F12, Ctrl/Alt/Shift combinations
- Listens on **127.0.0.1 only**; plain POSIX sockets (no SDL_net dependency)
- Runs headless with SDL's dummy video driver
- Independent of DOSBox's built-in serial/modem networking (both can run at
  once on different ports)
- FOSSIL driver and SHARE (separate features, each off by default)

---

## Quick start

### Build

```sh
sudo apt install build-essential autoconf automake libsdl1.2-dev libpng-dev \
                 libsdl-net1.2-dev
./autogen.sh        # required: this repo does not ship generated autotools files
./configure
make -j$(nproc)
```

The binary is `src/dosbox`.

`libsdl-net1.2-dev` is needed for the `nullmodem` and `modem` serial types
(configure silently leaves them out without it, and then `serial1=nullmodem
...` fails with "Invalid type"). The FOSSIL is only useful with them. `nasm`
is only needed to rebuild the DOS test programs.

If you are starting from a pristine upstream tarball instead of this repo,
apply `patches/dosbox-0.74-3-telnetconsole.patch` with `patch -p1` first.

### Configure

Add to your DOSBox config file:

```ini
[telnetconsole]
enabled=true
port=2323
brightbg=true
```

| Option     | Default | Meaning |
|------------|---------|---------|
| `enabled`  | `false` | Start the telnet console listener. |
| `port`     | `2323`  | TCP port on 127.0.0.1. Must differ from any `[serial]` nullmodem port. |
| `brightbg` | `false` | Treat attribute bit 7 as bright background (what most TUI apps expect) instead of blink. |

FOSSIL and SHARE are configured separately (both default to off):

```ini
[serial]
serial1=nullmodem inhsocket:1   # caller socket passed with -socket N

[fossil]
enabled=true

[dos]
share=true
```

`test/bbs-node.conf` is a complete per-node example. The options are listed
under [FOSSIL driver](#fossil-driver) and
[SHARE and file locking](#share-and-file-locking).

### Run headless

```sh
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
  nohup ./src/dosbox -conf my.conf > dosbox.log 2>&1 &
```

Consider `priority=normal,normal` in `[sdl]` so DOSBox never pauses when it
has no visible window.

### Connect

Any of these work:

```sh
telnet localhost 2323                 # Ctrl-] then "quit" to detach
telnet -e '^\' localhost 2323         # keep Ctrl-] for DOS; Ctrl-\ to detach
socat -,raw,echo=0,escape=0x1d TCP:127.0.0.1:2323   # Ctrl-] detaches
tools/dos                             # wrapper around socat, see below
```

Detaching leaves DOSBox running. Reconnect any time and the full screen is
redrawn. **A new connection replaces the existing one** (see Design
decisions).

Your terminal must be UTF-8 and at least as large as the DOS screen. Do *not*
wrap the connection in `luit` or `iconv`; the module already sends UTF-8.

### The `tools/dos` helper

```sh
sudo cp tools/dos /usr/local/bin/
dos                                   # attach to port 2323
DOS_PORT=2424 dos                     # other port
DOSBOX_CONF=~/my.conf DOSBOX_BIN=~/dosbox-telnetconsole/src/dosbox dos
                                      # start DOSBox headless first if not running
```

---

## How it works

The whole feature is one self-contained module,
`src/hardware/telnetconsole.cpp`, plus three small hooks into upstream files.

```
DOSBox emulation thread (single-threaded)

PIT timer, every 1 ms
  └─► TELNETCON_TickHandler() → TelnetConsole::Tick()
        ├─ accept()        new client                   (every 32 ticks)
        ├─ KEYBOARD_AddKey one queued key event         (every 3 ticks)
        ├─ recv()          → telnet state machine
        │                  → ESC-sequence parser
        │                  → key-event queue            (every tick)
        ├─ Render()        BIOS data area + video RAM
        │                  → diff vs shadow → ANSI + UTF-8 (every 33 ticks)
        └─ Flush()         send() buffered output       (every tick)
```

Everything runs inside DOSBox's own timer tick on the emulation thread, so
there is **no threading and no locking**. All sockets are non-blocking.

### Lifecycle

1. `TELNETCON_Init(Section*)` is registered as the init function of the
   `[telnetconsole]` config section (in `src/dosbox.cpp`).
2. If `enabled=true`, it creates a `TelnetConsole` object, which binds a
   listening socket on `127.0.0.1:<port>`, and registers
   `TELNETCON_TickHandler` with `TIMER_AddTickHandler()`.
3. A destroy function (`TELNETCON_Shutdown`) is registered with
   `Section::AddDestroyFunction()`. It unregisters the tick handler and closes
   the sockets. Because the section is registered as changeable, a config
   reload re-runs init cleanly.

### The tick (`TelnetConsole::Tick`)

Called once per emulated millisecond:

| Frequency | Action |
|-----------|--------|
| every 32 ticks | `accept()` a pending connection (non-blocking) |
| every 3 ticks  | pop one key event from the queue → `KEYBOARD_AddKey()` |
| every tick     | expire a lone ESC after ~30 ticks (→ Esc key) |
| every tick     | `recv()` and parse input (if connected) |
| every 33 ticks | `Render()` (~30 fps) |
| every tick     | `Flush()` pending output |

### Screen output (`Render`)

Text-mode state comes from the **BIOS Data Area** (segment 0x40), which every
DOS-era program and the emulated BIOS keep up to date:

| BDA offset | Size | Meaning | Use |
|------------|------|---------|-----|
| `0x49` | byte | current video mode | 0–3 = color text, 7 = mono text, else graphics |
| `0x4A` | word | columns | clamped to 40..132, else 80 |
| `0x84` | byte | rows − 1 (EGA/VGA) | clamped to 25..60, else 25 |
| `0x4E` | word | offset of active page in video RAM | added to base |
| `0x50 + 2·page` | 2 bytes | cursor column, row for that page | cursor position |
| `0x61` | byte | cursor start scan line; bit 5 = hidden | cursor visibility |
| `0x62` | byte | active display page | index for cursor position |

Video RAM base is physical `0xB8000` (color) or `0xB0000` (mode 7). Each cell
is a 16-bit word: low byte = CP437 character, high byte = attribute. It is read
with `mem_readw(PhysPt)`, which goes through DOSBox's VGA memory handlers and
returns what a real program would see.

Rendering is a **diff against a shadow buffer**:

- The shadow is a `std::vector<uint16_t>` of `cols × rows` cells.
- Only cells that changed are sent. Cursor-position escapes (`ESC[r;cH`) are
  emitted only when the next changed cell is not adjacent to the previous one.
- Attribute escapes are emitted only when the attribute changes.
- A mode or geometry change triggers a full redraw plus an xterm resize
  request (`ESC[8;rows;cols t`), which terminals that don't support it ignore.
- A new connection or an output overflow sets `force`, which clears the
  screen and redraws everything.
- In graphics modes, one placeholder line is shown until text mode returns.

**Attribute mapping.** DOS color order (black, blue, green, cyan, red, magenta,
brown, grey) differs from ANSI (black, red, green, yellow, blue, magenta, cyan,
white), so a lookup table `{0,4,2,6,1,5,3,7}` converts between them.
Foreground intensity (bit 3) maps to the ANSI bright range 90–97. Bit 7 maps
to either blink (`5`) or bright background 100–107, depending on `brightbg`.

**Character mapping.** `CP437ToUnicode()` covers all 256 code points:
0x00–0x1F are the CP437 graphic glyphs (☺ ☻ ♥ … ▲ ▼), with 0x00 shown as
space since empty video memory is full of NULs. 0x20–0x7E are ASCII, 0x7F is
⌂, and 0x80–0xFF use the standard CP437 table. The result is encoded as UTF-8
by `AppendUTF8()`, which never needs more than 3 bytes since all glyphs are in
the BMP.

**Output buffering.** Output accumulates in a `std::string` and `Flush()` sends
as much as the socket accepts. If more than 1 MiB is pending (a stalled
client), the buffer is discarded and a full redraw is forced, so memory
cannot grow unbounded and the screen can never end up desynchronized.

### Telnet protocol

On connect the server sends `IAC WILL ECHO`, `IAC WILL SGA`, `IAC DO SGA`,
`IAC DONT LINEMODE`. That switches standard telnet clients into
character-at-a-time mode with local echo off. The server does not otherwise
track option state; it simply ignores what the client answers.

Incoming bytes go through a small state machine (`TelnetByte`):

- `IAC IAC` → literal 0xFF
- `IAC WILL/WONT/DO/DONT <opt>` → consumed
- `IAC SB … IAC SE` → consumed
- other `IAC x` → consumed
- `CR NUL` / `CR LF` (telnet's Enter) → one Enter

Clients that don't speak telnet, such as `socat` and `nc`, work too. The
negotiation bytes are just briefly visible, and a raw terminal sends plain
bytes.

### Keyboard input

1. **Escape-sequence parser** (`InputByte`, `HandleSeq`):
   - `ESC [` … final byte (CSI) and `ESC O x` (SS3) sequences are collected,
     then decoded: arrows `A B C D`, `H`/`F` Home/End, `P Q R S` F1–F4, `Z`
     Shift-Tab, and `N~` codes for Ins/Del/Home/End/PgUp/PgDn/F1–F12.
   - xterm modifier parameter (`ESC[1;5A` = Ctrl-Up): `mod − 1` is a bitmask
     with 1 = Shift, 2 = Alt, 4 = Ctrl, which is the same bitmask used
     internally.
   - `ESC x` (x not `[`/`O`) = Alt+x, which is how terminals send Meta.
   - A lone ESC with no follow-up for ~30 ms = the Esc key.
2. **Character → scancode** (`TypeChar`): letters and digits via tables;
   uppercase adds Shift; `0x01–0x1A` = Ctrl+letter; 8/127 = Backspace;
   CR/LF = Enter; a symbol table maps US-layout punctuation to key + Shift.
   Non-ASCII input is ignored.
3. **Key-event queue** (`Tap`, `Q`): each keystroke becomes modifier-downs,
   key down, key up, modifier-ups. Events are fed to `KEYBOARD_AddKey()` one
   every 3 ms, because the emulated 8042 keyboard controller has a small
   buffer that drops events if flooded (for example, on a large paste).

Because input goes through the emulated keyboard controller, the path is
identical to a real key press: IRQ 1 → INT 9 → BIOS buffer → INT 16h / DOS.
Programs that hook INT 9 or read port 60h work.

### Networking

- Plain POSIX sockets (`socket/bind/listen/accept/recv/send`), all
  non-blocking, `TCP_NODELAY` on the client, `MSG_NOSIGNAL` on send.
- Bound to `INADDR_LOOPBACK`. SDL_net 1.2 cannot bind a server socket to a
  specific address, which is why it is not used.
- One client at a time; newest connection wins.

---

## FOSSIL driver

`src/hardware/fossil.cpp`. Enable with `[fossil] enabled=true`. No TSR is
needed; doors see a FOSSIL as soon as DOS starts.

### Options

| Option     | Default | Meaning |
|------------|---------|---------|
| `enabled`  | `false` | Install the FOSSIL on INT 14h. |
| `ports`    | `all`   | COM ports served, e.g. `1` or `1,2`. Other ports keep the plain BIOS INT 14h behaviour (calls are chained to it). |
| `rxbuffer` | `4096`  | Receive buffer per port (256–32768 bytes). |
| `txbuffer` | `4096`  | Transmit buffer per port (256–32768 bytes). |
| `speedup`  | `8`     | While a port is in FOSSIL use, the emulated UART runs this many times faster than 115200 bps. `1` = real UART timing. |
| `lockbaud` | `true`  | Keep the UART at its fastest divisor and ignore baud changes from function 00h (data bits, parity and stop bits are still applied). Turn off only for `directserial` to a real modem that needs a specific rate. |
| `watchdog` | `true`  | Honour function 14h: exit DOSBox when carrier drops while a door has the watchdog on. |

### Using it from a BBS

The BBS passes the caller's connected TCP socket to DOSBox:

```sh
dosbox -conf node1.conf -socket <fd>      # serial1=nullmodem inhsocket:1
```

Carrier detect (DCD) is on while the socket is connected and drops when the
caller hangs up, so doors notice the hangup (function 03h, AL bit 7). A door
that turns on the watchdog makes DOSBox exit on hangup, which returns control
to the BBS. Function 17h (reboot) also exits DOSBox.

Any `[serial]` backend works (`nullmodem` server or client mode,
`inhsocket`, `modem`, `directserial`), because the FOSSIL talks to the
emulated UART rather than to a socket.

### How it works

- **Installation.** `FOSSIL_Init` runs after `[serial]` (and after the BIOS
  has set up INT 14h). It points INT 14h at a 32-byte stub in a callback
  slot. The stub carries the FOSSIL signature (`1954h` at offset 6, highest
  function `1Bh` at offset 8), runs the C++ handler through a callback, and
  then either `IRET`s or jumps to the previous (BIOS) INT 14h handler when
  the handler set the stub's chain flag. Calls for ports that are not FOSSIL
  ports are chained this way, so the BIOS still serves them.
- **Buffers and the UART.** Each FOSSIL port has its own receive and
  transmit ring buffers. On init the UART is programmed with interrupts off,
  FIFO on, DTR and RTS raised and OUT2 off (no IRQ). A PIC event "pumps" the
  port: it drains the receive FIFO (`Read_LSR`/`Read_RHR`) into the receive
  buffer and, whenever the transmit FIFO is empty, refills it with up to 16
  bytes (`Write_THR`). That is what an interrupt-driven FOSSIL does on real
  hardware. Every FOSSIL call on the port also pumps, so doors that poll see
  data at once.
- **Speed.** `CSerial` got one new member, `speedup`, which divides the
  byte time computed in `changeLineProperties()`. The FOSSIL sets it while
  a port is initialized and restores it to 1 after function 05h once pending
  output has drained. The pump interval follows the byte time (12 byte
  times, 0.02–1 ms). With `speedup=8` a 256 KB transfer runs at about
  90 KiB/s (about 11 KiB/s with `speedup=1`, i.e. 115200 bps).
- **Waiting functions** (01h when the buffer is full, 02h, 08h, 0Eh) loop on
  `CALLBACK_Idle()`, so the emulator, timers and the pump keep running.
  01h and 08h stop waiting when carrier is lost; 02h waits like the spec says.
- **Flow control** (0Fh): XON/XOFF on transmit (XON/XOFF bytes from the
  remote are consumed), RTS/CTS (transmit waits for CTS; RTS drops at 3/4
  receive buffer and rises at 1/4), XON/XOFF on receive (XOFF/XON sent at the
  same marks, ahead of queued data).
- **^C/^K checking** (10h bit 0): ^C and ^K from the port are not stored but
  set a flag that the next 10h call returns. 10h bit 1 holds the transmitter.
- **Keyboard** (0Dh/0Eh) reads the BIOS keyboard buffer in the BIOS data
  area. If function 04h was called with `BX=4F50h`, the byte at `ES:CX` is
  incremented when 0Eh returns a ^C.
- **Screen** (11h/12h/15h) uses the INT 10h helpers; 13h writes through DOS
  standard output, so DOSBox's ANSI handling applies.
- **Timer tick chain** (16h): up to 4 far routines, called from an INT 1Ch
  hook (`CALLBACK_RunRealFar`) on every timer tick. The hook is installed at
  startup and always chains to the previous INT 1Ch handler.
- **Serial reconfiguration.** `[serial]` can be changed at runtime, which
  replaces the `CSerial` objects. The FOSSIL never caches them beyond a
  check: every call compares `serialports[n]` with the object its state
  belongs to and resets the state if it changed.

### Function list

| AH | Function | Notes |
|----|----------|-------|
| 00h | Set baud rate | Records the rate (reported by 1Bh); sets data bits, parity, stop bits. The divisor is only applied with `lockbaud=false`. |
| 01h | Transmit with wait | |
| 02h | Receive with wait | |
| 03h | Status | AH: RDA, OVRN, THRE, TSRE. AL: bit 3 always set, CTS, DSR, RI, DCD. |
| 04h | Initialize | Returns `1954h`, BL=`1Bh`, BH=5. Resets buffers and flow control, raises DTR, keeps the baud rate. Optional ^C flag (`BX=4F50h`, `ES:CX`). |
| 05h | Deinitialize | DTR unchanged; pending output is still sent. |
| 06h | DTR on/off | |
| 07h | Timer tick parameters | INT 1Ch, 18 ticks/s, 55 ms. |
| 08h | Flush output | Waits until everything, including the UART FIFO, is sent. |
| 09h / 0Ah | Purge output / input | |
| 0Bh | Transmit, no wait | AX=1 accepted, 0 buffer full. |
| 0Ch | Peek | AX=FFFFh if empty. |
| 0Dh / 0Eh | Keyboard read, no wait / wait | |
| 0Fh | Flow control | Bits 0, 1, 3 (high nibble ignored). |
| 10h | ^C/^K checking, transmitter on/off | |
| 11h / 12h | Set / get cursor | |
| 13h / 15h | Write character (DOS with ANSI / BIOS) | |
| 14h | Watchdog | See `[fossil] watchdog`. |
| 16h | Timer tick chain | 4 slots. |
| 17h | Reboot | Exits DOSBox. |
| 18h / 19h | Block read / write | No wait; AX = bytes moved. |
| 1Ah | Break on/off | |
| 1Bh | Driver info | 19-byte structure; ident `DOSBox built-in FOSSIL`, buffer sizes and free space, screen size, baud code. |
| 7Eh / 7Fh | External application hooks | Not supported (returns `1954h`, BH=0). |

Port `00FFh` is the spec's dummy port: 04h and 1Bh answer, everything else
does nothing.

## SHARE and file locking

`src/dos/dos_share.cpp`. Enable with `[dos] share=true`.

### What it does

- **SHARE check:** INT 2Fh `AX=1000h` returns `AL=FFh`, so FAKESHAR.COM is
  not needed.
- **Record locking:** INT 21h `AH=5Ch` locks (`AL=0`) and unlocks (`AL=1`)
  byte ranges (`BX` handle, `CX:DX` offset, `SI:DI` length). DOS rules:
  a lock that overlaps any existing lock fails, and an unlock must match a
  locked range exactly; both fail with error 21h. A length of 0 does nothing.
- **Lock enforcement:** a read or write through a handle that touches a
  range locked through another handle (in this DOSBox or another one) fails
  with error 21h (lock violation).
- **Sharing modes** of opens (3Dh, 6Ch, FCB opens) are enforced:

  | Mode (bits 4–6) | Meaning |
  |---|---|
  | 0 | Compatibility: treated as deny none (see below) |
  | 1 | Deny read/write |
  | 2 | Deny write |
  | 3 | Deny read |
  | 4 | Deny none |
  | 5–7 | Invalid: error 0Ch |

  An open fails with error 20h (sharing violation) if it wants access that
  an existing open denies, or denies access that an existing open has.
  This applies to handles in the same DOSBox too, as with real SHARE.
- **Create, delete and rename:** creating (truncating) a file that another
  handle has open with deny read or deny write fails with 20h (and 6Ch no
  longer falls through to "create" when the open failed for this reason).
  Deleting or renaming a file that is open anywhere fails with 05h
  (access denied).
- **No stale data between nodes:** C library buffering is turned off for
  files opened while SHARE is on, so every DOS read and write goes straight
  to the host file.

### Why compatibility mode is deny none

With real SHARE, a compatibility-mode open by one process blocks every open
by another process. Most door software opens files without sharing flags
(plain C `fopen`), so with one DOSBox per node that rule would make the
second node fail on every shared file. Compatibility mode is therefore
treated as deny none; software that needs exclusive access asks for a deny
mode, and that is enforced.

### How it works

All state is in host locks, so nothing has to be shared between DOSBox
processes except the files themselves:

- Each DOS open of a file on a local (mounted directory) drive gets its own
  host descriptor, the "lock fd" (opened read/write if possible, otherwise
  read-only). Linux **open file description (OFD) locks** (`F_OFD_SETLK`)
  are used on it. OFD locks belong to one `open()`, which matches DOS, where
  a lock belongs to a handle. Classic POSIX locks would belong to the whole
  process and would be dropped when any descriptor for the file is closed.
  Duplicated DOS handles share one `DOS_File`, so they share the lock fd.
- **5Ch locks** are `F_WRLCK` on the same range (`F_RDLCK` if the host file
  can only be opened read-only; such locks don't block readers).
- **Sharing modes** use read locks on four marker bytes at offset 2^33,
  beyond any range a DOS lock can reach: "open for read", "open for write",
  "denies read", "denies write". An open first sets its own markers, then
  asks `F_OFD_GETLK` whether other opens hold markers that conflict. On
  conflict it removes its markers, waits a random 0.2–1 ms and tries again,
  up to 4 times. Because each side checks after setting its own markers, two
  racing opens can at worst both fail once; they can never both succeed with
  incompatible modes.
- **Read/write checks** use `F_OFD_GETLK` on the range about to be read or
  written.
- Closing the last reference to a `DOS_File` closes the lock fd, which
  releases all of its locks and markers at once. If DOSBox is killed, the
  kernel releases them too.

Files on virtual drives (Z:, CD-ROM images) are not tracked; 5Ch on them
succeeds. On systems without OFD locks, SHARE reports itself as installed
and all locks succeed, but nothing is enforced.

## Upstream integration points (the entire diff outside the module)

| File | Change |
|------|--------|
| `src/hardware/telnetconsole.cpp` | **new**, the whole feature |
| `src/hardware/Makefile.am` | `telnetconsole.cpp` appended to `libhardware_a_SOURCES` |
| `src/dosbox.cpp` | prototype `void TELNETCON_Init(Section*);` next to `SERIAL_Init` |
| `src/dosbox.cpp` | `[telnetconsole]` section + 3 properties, registered right after the `[serial]` section in `DOSBOX_SetupConfigSections()` |
| `src/hardware/fossil.cpp` | **new**, the FOSSIL driver |
| `src/hardware/Makefile.am` | `fossil.cpp` appended to `libhardware_a_SOURCES` |
| `src/dosbox.cpp` | prototype `FOSSIL_Init`; `[fossil]` section + 7 properties after `[telnetconsole]` |
| `include/serialport.h` | `CSerial::speedup` member |
| `src/hardware/serialport/serialport.cpp` | `speedup=1` in the constructor; `changeLineProperties()` divides `bytetime` by it |
| `src/dos/dos_share.cpp`, `include/dos_share.h` | **new**, SHARE |
| `src/dos/Makefile.am` | `dos_share.cpp` added to `libdos_a_SOURCES` |
| `src/dosbox.cpp` | prototype `SHARE_Init`; `share` property and `SHARE_Init` init function in the `[dos]` section |
| `src/dos/dos.cpp` | INT 21h `5Ch` calls `SHARE_LockRegion()` |
| `src/dos/drive_local.cpp` | `SHARE_OnOpen` in `FileOpen`/`FileCreate`, `SHARE_CheckCreate` before truncating, `SHARE_CheckDelete` in `FileUnlink`/`Rename`, `SHARE_CheckIO` in `localFile::Read`/`Write`, `SHARE_OnClose` in `localFile::Close` |
| `src/dos/dos_files.cpp` | `SHARE_TakeError()` in the failure paths of open, create, delete and rename so the SHARE error code isn't overwritten; 6Ch doesn't create after a sharing violation |

`git diff upstream-0.74-3` shows exactly this, plus the upstream bug fixes
below.

### Upstream bug fixes

Found while testing the FOSSIL with a socket passed from a "BBS":

| File | Fix |
|------|-----|
| `src/hardware/serialport/nullmodem.cpp` | `inhsocket:1` never received anything: the receive state machine was left in `N_RX_DISC`. Now set to `N_RX_IDLE`. |
| `src/hardware/serialport/nullmodem.cpp` | Carrier detect now follows the connection: raised when a client connects (server and client mode), dropped on disconnect. Before, DCD stayed on after a hangup with `inhsocket`, and was never on in server mode. |
| `src/hardware/serialport/misc_util.cpp` | `~TCPClientSocket` now sends what is still in the `txdelay` send buffer. Before, a door's last output (up to 12 ms worth) was lost when DOSBox exited right after it. |

---

## DOSBox internals the module depends on

This is the full list of what a port must find equivalents for.

| API (0.74-3) | Header | Used for | Porting notes |
|---|---|---|---|
| `real_readb(seg, off)`, `real_readw(seg, off)` | `mem.h` | BIOS Data Area reads | Near-universal in forks; may be renamed or namespaced |
| `mem_readw(PhysPt)` | `mem.h` | video RAM reads | Must go through the VGA handlers, not raw host memory |
| `KEYBOARD_AddKey(KBD_KEYS, bool)` | `keyboard.h` | key injection | Check the function name and the `KBD_*` enum names |
| `KBD_KEYS` enum values | `keyboard.h` | scancode identity | Names used: `KBD_a..z`, `KBD_0..9`, `KBD_f1..f12`, `KBD_esc`, `KBD_tab`, `KBD_backspace`, `KBD_enter`, `KBD_space`, `KBD_leftshift`, `KBD_leftctrl`, `KBD_leftalt`, `KBD_minus`, `KBD_equals`, `KBD_leftbracket`, `KBD_rightbracket`, `KBD_backslash`, `KBD_semicolon`, `KBD_quote`, `KBD_comma`, `KBD_period`, `KBD_slash`, `KBD_grave`, `KBD_insert`, `KBD_delete`, `KBD_home`, `KBD_end`, `KBD_pageup`, `KBD_pagedown`, `KBD_up`, `KBD_down`, `KBD_left`, `KBD_right` |
| `TIMER_AddTickHandler` / `TIMER_DelTickHandler` | `timer.h` | 1 ms heartbeat | Any per-ms or per-frame callback works; adjust the tick constants |
| `Section`, `Section_prop`, `Get_bool`, `Get_int`, `AddDestroyFunction` | `setup.h` | config and lifecycle | Most likely to differ between forks |
| `control->AddSection_prop`, `Add_bool`, `Add_int`, `Set_help`, `Property::Changeable::WhenIdle` | `setup.h` | config registration in `dosbox.cpp` | Same |
| `LOG_MSG` | `logging.h` via `dosbox.h` | log output | Any logger |
| `PhysPt` | `mem.h` | address type | `uint32_t` works |

Everything else (sockets, telnet, CP437 table, ANSI output, escape parser,
key tables) is plain C++ with no DOSBox dependencies and ports verbatim.

---

## Porting guide

> These notes describe each fork's general architecture. Both forks change
> often: **always verify names against the current source before porting.**

### General procedure

1. Read the fork's `mem.h`, `keyboard.h`, `timer.h` and `setup.h` (or their
   equivalents). Map each row of the table above.
2. Copy `telnetconsole.cpp` into the fork's hardware (or misc) source
   directory and fix includes and API names. Keep the portable parts
   unchanged.
3. Register the config section where the fork registers `[serial]`, and add
   the file to the build system.
4. Build, run headless, and run the verification checklist below.
5. Keep upstream edits to minimal hooks; record them in that fork's README
   table.

### dosbox-staging

- **Build system:** Meson. Add the file to the relevant `meson.build` source
  list instead of `Makefile.am`.
- **Language and style:** modern C++ (C++17/20), with its own style and lint
  rules. The code compiles as-is but should be modernized (`std::array`,
  `constexpr` tables, `std::optional`, fixed-width types) to be
  upstream-acceptable.
- **Config:** still the Section/Property system, but registration helpers,
  property constructors and help-text APIs have been refactored. Rewrite the
  `dosbox.cpp` hook to match how the `[serial]` section is declared in the
  current tree. It may have moved out of `dosbox.cpp` into the subsystem's own
  file.
- **Keyboard:** the keyboard/8042 subsystem was reworked. Find the function
  the SDL input path uses to inject a key (search for callers from the
  mapper) and use that. Verify `KBD_*` names. The 3 ms pacing may be
  unnecessary if the new controller queues more deeply, but keep it unless
  proven otherwise.
- **Timer:** confirm the tick-handler API still exists. Otherwise use
  whatever per-ms callback or PIC event mechanism the fork uses.
- **Upstream potential:** staging has an active review process. A clean,
  platform-guarded (POSIX-only, or ported to its networking abstraction)
  version could be proposed upstream.

### DOSBox-X

- **Build system:** autotools, like 0.74 (also Visual Studio projects for
  Windows). The same `Makefile.am` hook applies. Guard the module with
  `#if !defined(WIN32)`, or port the sockets to Winsock, so Windows builds
  don't break.
- **Core APIs:** `real_readb`, `mem_readw`, `KEYBOARD_AddKey` and the timer
  tick exist in similar form. This is probably the smaller port.
- **Config:** `dosbox.cpp` is very large. Register next to the serial
  section, following local conventions for help text and options.
- **PC-98 mode:** text VRAM is at segment `A000` with a different layout
  (separate character and attribute planes, JIS/Shift-JIS double-byte
  characters) and a different BIOS work area. Detect PC-98 (the fork exposes
  a global/flag for it) and either show a placeholder or write a separate
  renderer. Do **not** read B800 in PC-98 mode.
- **Other machine types and modes:** DOSBox-X emulates more adapters and
  VESA text modes (for example, 132-column). The BDA-based geometry logic
  handles most of them. Widen the mode check (`mode <= 3 || mode == 7`) if a
  VESA text mode is reported with a high mode number.
- **Existing features:** DOSBox-X has extensive serial/modem/networking
  options. Keep the default port from colliding with them.

### FOSSIL and SHARE in other forks

- **FOSSIL** depends on `CSerial` (`serialports[]`, `Read_LSR`,
  `Read_RHR`, `Write_THR`, `Write_LCR`, `Write_IER`, `Write_FCR`,
  `Write_MCR`, `getCD/getCTS/getDSR/getRI`, `bytetime`,
  `changeLineProperties`), `CALLBACK_HandlerObject::Allocate`,
  `CALLBACK_Idle`, `CALLBACK_RunRealFar`, `PIC_AddEvent`,
  `TIMER_AddTickHandler` and the INT 10h helpers. DOSBox-X keeps the 0.74
  serial code, so the port is mostly mechanical; staging's serial code has
  been reworked, so check the register interface first. Both still need the
  `speedup` hook and should be checked for the three nullmodem bugs above.
- **SHARE:** DOSBox-X already has its own file locking (INT 21h 5Ch and
  sharing modes, single process). For multi-node use, replace its lock
  backend with the OFD scheme here rather than adding a second layer.
  Staging has added locking too (PR #3687); check what it enforces across
  processes before porting.

### Verification checklist (any port)

1. Build succeeds with no new warnings in the module.
2. Headless start logs `TELNETCON: listening on 127.0.0.1:2323`.
3. Connecting shows the startup banner with correct box-drawing characters
   and colors.
4. Typing `dir` + Enter lists files. Arrow keys recall commands (after
   `DOSKEY` if the shell needs it).
5. A full-screen app (such as `EDIT`) renders, and arrows, F-keys and
   Alt-menu navigation work.
6. `MODE CON LINES=50` (or an equivalent) triggers a full redraw at the new
   size.
7. Switching to a graphics mode shows the placeholder, and returning to text
   redraws.
8. Disconnecting and reconnecting shows the current screen, and DOSBox keeps
   running.
9. A second connection replaces the first.
10. Pasting a long line types correctly (pacing works).

The scripted test in `CLAUDE.md` covers items 2–4 without a terminal.

---

## Design decisions

- **Screen scraping over console redirection:** it works for every text-mode
  program, not just DOS-I/O ones.
- **Scancode injection over BIOS-buffer stuffing:** it works for programs that
  hook INT 9 or read port 60h.
- **Loopback only:** remote access should go through SSH, which avoids
  building authentication into an emulator. Use SSH port forwarding if needed.
- **Newest connection wins:** a dead session (dropped SSH) can never lock you
  out. The alternative is a reject-when-busy mode, sketched in `CLAUDE.md`.
- **Single-threaded, tick-driven:** no locks, and all access to emulator state
  happens on the thread that owns it.
- **Key pacing (3 ms):** avoids 8042 buffer overflow on paste.
- **~30 fps render:** responsive, with negligible CPU cost (2000 word reads
  plus a diff per frame).

## Tests

Build first, then (all headless):

| Command | What it checks |
|---|---|
| `python3 test/fossil_test.py` | FTEST.COM through an inherited socket: signature, init, status/DCD, chaining of a non-FOSSIL port to the BIOS, driver info, echo via 01h/02h, peek, block read/write, flush |
| `python3 test/fossil_test.py blast` | 256 KB through 19h; prints throughput (`SPEEDUP=1 ...` to compare) |
| `python3 test/fossil_test.py watchdog` | hangup with 14h on exits DOSBox |
| `python3 test/share_test.py` | two DOSBox processes: 18 sharing-mode, lock, delete, create and 6Ch checks |
| `python3 test/share_test.py count` | two DOSBox processes each increment a counter 500 times under a 5Ch lock; result must be 1000 (without the locks it ends up around 500–700) |

The DOS test programs are in `test/dos/` (NASM sources and the assembled
.COM files; `nasm -f bin -o FTEST.COM ftest.asm`).

## Known limitations

- Linux (POSIX) only.
- Text modes only. Graphics modes show a placeholder.
- A US keyboard layout is assumed for symbol mapping.
- DOS Caps Lock inverts the case of typed letters.
- Mode 7 (MDA) attributes are approximated with color mapping.
- No mouse support.
- Keys terminals can't express (lone Alt, SysRq, Ctrl-Break) are unavailable.
- FOSSIL: functions 7Eh/7Fh (external applications) are not supported. A
  door that programs the UART directly while the FOSSIL has the port
  initialized will interfere with the FOSSIL's buffering (the same is true
  with BNU/X00).
- FOSSIL: `speedup` also speeds up the port for anything else using it
  while the FOSSIL has it initialized.
- SHARE: compatibility-mode opens are treated as deny none (see above).
  6Ch "replace" re-creates the file in compatibility mode, not in the
  sharing mode that was asked for.
- SHARE: only files on mounted host directories are tracked, and only on
  Linux (OFD locks). All nodes must see the same files through a local
  filesystem, or a network filesystem that supports OFD/POSIX locks.

---

## Repository layout

```
.                               upstream DOSBox 0.74-3 (minus generated autotools files)
src/hardware/telnetconsole.cpp  the telnet console
src/hardware/fossil.cpp         the FOSSIL driver
src/dos/dos_share.cpp           SHARE (include/dos_share.h)
patches/                        standalone patch against the pristine 0.74-3 tarball
test/test.conf                  minimal config for headless testing
test/bbs-node.conf              example config for one BBS door node
test/fossil_test.py             FOSSIL tests (inherited socket)
test/share_test.py              SHARE tests (two DOSBox processes)
test/dos/                       DOS test programs (NASM sources + .COM)
tools/dos                       attach helper (socat wrapper)
README.md                       this file
CLAUDE.md                       context for AI-assisted development sessions
```

Tag `upstream-0.74-3` marks the unmodified upstream import.
`git diff upstream-0.74-3` shows every change this project makes.

To regenerate the standalone patch after changes (excluding project-only
files):

```sh
git add -N src include      # so new files show up in the diff
git diff upstream-0.74-3 -- src/ include/ > patches/dosbox-0.74-3-telnetconsole.patch
```

## License

DOSBox is licensed under the GNU GPL, version 2 or (at your option) any later
version; see `COPYING`. The telnet console module is released under the same
terms. See the headers of `src/hardware/telnetconsole.cpp`,
`src/hardware/fossil.cpp` and `src/dos/dos_share.cpp`.
