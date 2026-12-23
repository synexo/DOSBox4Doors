# DOSBox4Doors

**A DOS door game server for Linux, built on DOSBox 0.74-3.**

The sysop:

1. unzips a door archive into `doors/NAME/`,
2. runs the door's own setup program: `dosbox4doors setup NAME`,
3. writes `config/doors/NAME.cfg`, often one or two lines
   (`dosbox4doors new NAME` writes a commented one for you).

DOSBox4Doors does the rest: it listens for callers (rlogin from a BBS, and a
multi-session telnet listener), starts one emulated DOS machine (a **node**)
per caller, writes every common drop file, provides FOSSIL and SHARE, handles
file locking between nodes, translates the terminal, replaces text
(branding), enforces time limits, and cleans up after hangups and crashes.
Programs without comm support run as doors too (console I/O mode).

Everything works from an ordinary SSH terminal: `setup`, `test` and `attach`
open the DOS screen right there. There is no VNC and no X server.

It is a fork of DOSBox 0.74-3 (GPLv2+). One binary does everything: called as
`dosbox4doors` (or `dosbox -doors COMMAND`) it is the server and the sysop
tools; called any other way it is plain DOSBox with three additions that also
work on their own:

- **Telnet console:** the emulated text-mode screen and keyboard over a local
  TCP or Unix socket (CP437 → UTF-8 or ANSI, real scancodes).
- **Built-in FOSSIL driver:** INT 14h FSC-0015 rev 5 on the emulated COM
  ports, replacing BNU/X00. See [FOSSIL driver](#fossil-driver).
- **Built-in SHARE:** sharing modes and INT 21h 5Ch record locks backed by
  host locks, so several nodes can share door data files. See
  [SHARE and file locking](#share-and-file-locking).

Nothing in the code, defaults, examples or tests assumes a particular BBS
package, site, door collection or directory layout.

---

## Contents

- [Quick start](#quick-start)
- [Directory layout](#directory-layout)
- [Server configuration](#server-configuration-configservercfg)
- [Door configuration](#door-configuration-configdoorsnamecfg)
- [What a node sees](#what-a-node-sees)
- [Drop files](#drop-files)
- [Text replacement](#text-replacement)
- [Directory access control](#directory-access-control)
- [Sysop tools](#sysop-tools)
- [Nodes, limits and hangups](#nodes-limits-and-hangups)
- [Several nodes, shared files and IPX](#several-nodes-shared-files-and-ipx)
- [How the server works](#how-the-server-works)
- [Telnet console](#telnet-console-plain-dosbox-use), [FOSSIL driver](#fossil-driver),
  [SHARE and file locking](#share-and-file-locking)
- [Upstream integration points](#upstream-integration-points)
- [Tests](#tests), [Known limitations](#known-limitations), [License](#license)

---

## Quick start

### Build

```sh
sudo apt install build-essential autoconf automake libsdl1.2-dev libpng-dev \
                 libsdl-net1.2-dev
./autogen.sh        # required: this repo does not ship generated autotools files
./configure
make -j$(nproc)
sudo make install   # optional: installs dosbox and the dosbox4doors link
```

The build leaves `src/dosbox` and a `src/dosbox4doors` link to it.
`libsdl-net1.2-dev` is needed for DOSBox's `nullmodem` and `modem` serial
types (configure silently leaves them out without it); the door server itself
doesn't need them. `nasm` is only needed to rebuild the DOS test programs.

If you are starting from a pristine upstream tarball instead of this repo,
apply `patches/dosbox-0.74-3-dosbox4doors.patch` with `patch -p1`, then run
`./autogen.sh`.

### First door

```sh
mkdir ~/doorserver && cd ~/doorserver
dosbox4doors init                    # config/, doors/, log/, run/, data/ and server.cfg
mkdir doors/mydoor && (cd doors/mydoor && unzip ~/mydoor.zip)
dosbox4doors new mydoor              # writes config/doors/mydoor.cfg; edit run=
dosbox4doors setup mydoor            # the door's own setup program, in this terminal
dosbox4doors test mydoor             # play it as a caller would
dosbox4doors check                   # validate everything
```

Commands work on the current directory, or on `-root DIR`, or on
`$DOSBOX4DOORS`. In the door's own setup program, the drop file directory is
`C:\BBS\` and the door's directory is `C:\DOORS\MYDOOR\`.

A typical door config:

```ini
run=MYDOOR.EXE /N%NODE%
nodes=4
```

### Connect a BBS (rlogin)

There is no standard for what a BBS sends in the rlogin handshake, so you
state it once:

```sh
dosbox4doors sniff                   # then start the door from your BBS once
```

```
client-user  "Jane Doe"
server-user  "MYDOOR"         matches config/doors/mydoor.cfg
terminal     "ansi/38400"
```

and type the matching templates into `config/server.cfg`:

```ini
[rlogin]
port=5130
clientuser=%user%
serveruser=%door%
```

Then run the server (foreground, for systemd or a terminal multiplexer):

```sh
dosbox4doors serve
```

Point the BBS's rlogin door entry at `127.0.0.1:5130`. More field layouts are
in [`examples/rlogin.txt`](examples/rlogin.txt). For a BBS on another host,
set `address=0.0.0.0` **and** `allow=` with its address.

### Callers without a BBS (telnet)

```ini
[telnet]
enabled=yes
port=2300
login=ask        ; or guest
door=menu        ; or one door's name
```

Callers type a name (not authenticated) and pick a door from a numbered menu
of the doors with `menu=yes`. After the door ends they return to the menu.
There is never a DOS shell unless you define one as a console-mode door.

### A systemd unit

```ini
[Unit]
Description=DOSBox4Doors door server
After=network.target

[Service]
User=doors
WorkingDirectory=/srv/doors
ExecStart=/usr/local/bin/dosbox4doors serve
KillMode=control-group
Restart=on-failure

[Install]
WantedBy=multi-user.target
```

Stopping the server (SIGTERM, Ctrl-C) ends every node. If the server dies
anyway, its nodes keep their callers; a restarted server adopts the nodes
still running and cleans up after the ones that ended. SIGHUP rereads the
configuration for new sessions (listeners stay as they are).

---

## Directory layout

```
config/server.cfg        listeners, limits, [bbs] values, global [replace], ACL profiles
config/doors/NAME.cfg    one file per door (its name is the door's name)
config/dosbox.cfg        optional extra DOSBox settings for every node
doors/NAME/              the door's own files, shared by all of its nodes
data/USERS.LST           stable user numbers, one name per line
log/server.log           connections, rejections, session ends
log/nodeN.log            one per node: DOSBox output and the door's last screen
run/                     the server's working files (rebuilt at start)
  default.cfg            base DOSBox config for nodes (written by the server)
  nodeN/                 a node's private C: tree, node.cfg overlay, session file
  drop/DIR/N/            the shared C:\BBS\NODEn view for a door's nodes
  lock/                  node and door-node locks
  status                 who is on which node (read by `who`)
```

Names of doors and their directories are DOS names: 1–8 characters of
`A-Z 0-9 _ -`. Config files are UTF-8; text that reaches DOS is converted to
CP437.

---

## Server configuration (`config/server.cfg`)

`dosbox4doors init` writes a commented file. `#` or `;` starts a comment.
Unknown keys and sections are errors (`check` and `serve` report them with
file and line).

### `[server]`

| Key | Default | Meaning |
|---|---|---|
| `maxnodes` | 32 | Callers at once, all doors together. Node numbers are 1..maxnodes. |
| `consolebase` | 2400 | Sysop view of node N on `127.0.0.1:(consolebase+N)`. `0`: no TCP port; `attach` then uses a Unix socket in the node's directory (mode 0600). |
| `timelimit` | 60 | Minutes per session (also the time left in drop files). |
| `idletimeout` | 10 | Minutes without caller input before the session ends; `0` = no limit. |
| `hangupgrace` | 30 | Seconds a door gets to save and quit after the caller hangs up. |
| `keepdrop` | no | Keep the last session's drop files in `run/` for debugging. |
| `lockdown` | yes | Callers' nodes run `config -securemode`: no `MOUNT`, `IMGMOUNT`, `BOOT`, `CONFIG -set`/`-writeconf`, `IPXNET`. `setup` and `test` are never locked down. |
| `user` | | When started as root: bind the ports, then run as this user. |
| `allowroot` | no | Nodes refuse to run as root unless this is yes (for containers). |
| `ipxbase` | 0 | UDP port of the first IPX relay (one per door with `ipx=yes`); 0 = off. |
| `acl` | | Access control layers, see [Directory access control](#directory-access-control). |
| `nodedir`, `logdir` | `run`, `log` | Other places for `run/` and `log/` (relative to the root, or absolute). |

### `[rlogin]` and `[rlogin.NAME]`

| Key | Default | Meaning |
|---|---|---|
| `enabled` | yes | The listener opens only when `%user%` and `%door%` are mapped (or `door=` is set). |
| `address` | 127.0.0.1 | Listen address. |
| `port` | 5130 | |
| `allow` | | IPs or CIDR ranges, comma-separated. Empty means loopback only, whatever `address` says. |
| `clientuser`, `serveruser`, `terminal` | | What each handshake field contains: a template of `%user%`, `%door%` (alias `%game%`), `%node%`, `%ignore%` and literal separators. Empty = ignore the field. A `/speed` suffix on the terminal field is removed first. |
| `clientuser_regex` + `clientuser_groups` | | Regular expression alternative for odd formats, e.g. `serveruser_regex=^([^;]+);([0-9]+);(\w+)$` with `serveruser_groups=user,node,door`. Same for `serveruser_` and `terminal_`. |
| `nodemode` | auto | `given` (the BBS must send a node), `assign` (the server picks), `auto` (use the BBS's node if mapped, else assign). A node from the BBS is used as the door node; if it is above the door's `nodes` or in use, the caller gets a message and is disconnected. |
| `door` | | Fixed door for a BBS that can only send a user. |
| `profile` | auto | `auto`, `ansi` or `utf8`; see [terminal profiles](#terminal-profiles). |
| `handshaketimeout` | 10 | Seconds to wait for the handshake. |

Each `[rlogin.NAME]` section opens another port with its own mapping and
`allow` list; keys it doesn't give are taken from `[rlogin]`. Use this when
several BBSs (or BBS menus) send different layouts.

The client-user field is never logged or stored unless its template contains
`%user%`, because some packages send a password there. Rejected callers (bad
handshake, unknown door, door full, address not allowed) get a one-line
message; the reason goes to `log/server.log`.

### `[telnet]`

| Key | Default | Meaning |
|---|---|---|
| `enabled` | no | |
| `address`, `port`, `allow` | 127.0.0.1, 2300, | As for rlogin. |
| `login` | ask | `ask` prompts for a name; `guest` uses GUEST, GUEST2, … |
| `door` | menu | `menu` shows the doors with `menu=yes`; a door name runs that door only. |
| `maxperip` | 3 | Sessions at once from one address. |
| `ratelimit` | 10 | New connections per minute from one address. |
| `terminal` | auto | Terminal profile. |

The telnet listener negotiates binary mode, echo, suppress-go-ahead, NAWS
(window size) and terminal type, and escapes `FF` both ways.

### `[bbs]`

Values for drop files: `name`, `sysop`, `location`, `security`, `phone`,
`birthdate`, `lastname`. A door's own `[bbs]` section overrides them.

### `[replace]`

Text replacement rules for every door; see [Text replacement](#text-replacement).

### `[acl.NAME]`

Access control profiles; see [Directory access control](#directory-access-control).

### `config/dosbox.cfg`

Optional ordinary DOSBox settings for every node (e.g. `[cpu] core=normal`).
It is loaded after the server's defaults and before each node's own overlay.
It must not contain `[autoexec]` (DOSBox would append it to every node's);
`check` says so. Leave `[serial]`, `[fossil]`, `[telnetconsole]` and
`[doornode]` to the server.

---

## Door configuration (`config/doors/NAME.cfg`)

The file name is the door's name. The directory is `doors/name/` (lower case)
unless `dir=` says otherwise; the node sees it as `C:\DOORS\NAME\`.

```ini
run=GAME.EXE /N%NODE%
nodes=4
```

| Key | Default | Meaning |
|---|---|---|
| `run` | | Command to start the door, run from its directory. Required unless there is a `[batch]` section. |
| `[batch]` | | Several DOS lines instead of `run=` (a maintenance step, a `CD`, a `PAUSE` while debugging). |
| `setup` | | Command that `dosbox4doors setup` runs; without it, `setup` gives a DOS prompt. |
| `title` | name | Shown in the telnet menu and drop files. |
| `dir` | name | Directory under `doors/` if it has another name. |
| `alias` | | Other names the BBS may send for this door, comma-separated. |
| `io` | fossil | `fossil`: the door talks to COM1 (FOSSIL or the UART). `console`: the caller sees the screen and types on the keyboard, for programs without comm support. |
| `nodes` | 1 | Callers in this door at once. A full door refuses the next caller with a message. |
| `copydrop` | | Drop files to copy into the door's directory before start, for doors that only look there. Only with `nodes=1`: with more, callers would overwrite each other's copy (point such a door at `C:\BBS\` in its setup instead, or `COPY` into `%DROP%` in `[batch]`). |
| `delete` | | Files (wildcards allowed) to delete before start when nobody else is in this door, e.g. a stale "in use" flag. |
| `dropfiles` | all | Which drop files to write, e.g. `all -CHAIN.TXT`, `DOOR.SYS DORINFO1.DEF`, `all DOOR.SYS:31`, `all PCBOARD.SYS EXITINFO.BBS`. |
| `[dropfile NAME.EXT]` | | A drop file of your own layout, one line per line, with `%user%`, `%first%`, `%last%`, `%realname%`, `%usernum%`, `%node%`, `%com%`, `%baud%`, `%timeleft%`, `%timeleftsec%`, `%security%`, `%bbs%`, `%sysop%`, `%location%`, `%phone%`, `%birthdate%`, `%door%`, `%title%`, `%date%`, `%time%`, `%dropdir%`, `%ansi%`, `%rows%`, `%cols%`. A line of just `""` is an empty line. |
| `link` | | Other directories under `doors/` this door may see (a shared library, another door's data), as `C:\DOORS\OTHER\`. |
| `mount` | | Extra drive: `mount=D /srv/cd/game` (drives D–Y, absolute host path). |
| `cycles` | 3000 | Emulated speed. Protected-mode programs often need more, e.g. 20000. `max`/`auto` are refused: they would let one node take a whole CPU core. |
| `timelimit`, `idletimeout` | server's | Per-door limits in minutes. |
| `terminal` | auto | Terminal profile for this door. |
| `graphics` | placeholder | Console mode, when the program switches to graphics: `placeholder` shows a notice, `end` ends the session. |
| `menu` | yes | List the door in the telnet menu. |
| `replace` | yes | `no` turns text replacement off for this door. |
| `ipx` | no | Connect the node to an IPX relay shared by this door's nodes (needs `ipxbase`). |
| `[replace]` | | Rules for this door, tried before the server's. |
| `[acl]` | | This door's access rules (the `door:%door%` layer). |
| `[bbs]` | | Overrides of the server's `[bbs]` values. |
| `[dosbox]` | | DOSBox settings for this door as `section.property=value`, e.g. `cpu.core=dynamic`, `dos.ems=false`. |

Variables in `run=` and `[batch]`: `%NODE%` (door node), `%DOOR%`, `%BBS%`
(`C:\BBS`), `%DROP%` (`C:\BBS\NODEn`), `%COMPORT%` (1, or 0 in console
mode), `%USERNAME%`. They are DOS environment variables, so the door sees
them too.

### Terminal profiles

- `utf8`: CP437 is converted to UTF-8 (modern terminals and clients).
- `ansi`: raw CP437 bytes with ANSI colors (classic BBS terminals).
- `auto` (default): from the telnet terminal type, the rlogin terminal field,
  or `$TERM` for `setup` and `test`. Names like `xterm*`, `linux`, `screen`,
  `tmux`, `rxvt`, `kitty`, `alacritty`, `foot`, `konsole`, `vt220` or anything
  containing `utf` mean `utf8`; anything else (`ansi`, `ansi-bbs`, `pcansi`,
  `syncterm`, no hint at all) means `ansi`.

Set it with `terminal=` in a door config or `[telnet]`, and with `profile=`
in `[rlogin]` sections (where `terminal=` is the handshake field).

In fossil mode the door's own bytes go to the caller unchanged in the `ansi`
profile and are converted CP437 → UTF-8 in the `utf8` profile.

---

## What a node sees

```
C:\                    private to the node
C:\BBS\                drop files for this caller, RUN.BAT
C:\BBS\NODE1 .. NODEn  the drop files of each of this door's nodes (shared view)
C:\DOORS\NAME\         the door's directory (shared by all of its nodes)
C:\DOORS\OTHER\        only the directories named in link=
COM1                   the caller (fossil mode); FOSSIL on INT 14h
```

The node starts in `C:\DOORS\NAME`, runs `C:\BBS\RUN.BAT`, which sets the
variables above, copies `copydrop` files and calls `run=` (or the `[batch]`
lines), and exits when it returns. SHARE is on, so record locks and sharing
modes work between nodes. The caller's connection is the emulated COM1 at the
emulated level (the door may use the FOSSIL or program the 16550 itself);
the baud rate a door sets doesn't slow anything down.

Doors that insist on their drop file in their own directory: `copydrop=`.
Doors whose configuration stores a node directory path (`C:\BBS\NODE1`):
point them at `C:\BBS\NODEn` or `C:\BBS`. A few doors reject a drive letter
in a path argument; `\BBS\` works there.

---

## Drop files

Every common format is written for every session into `C:\BBS\` (and the
shared `C:\BBS\NODEn\` view), so a door finds what it expects without per-door
settings:

| File | Notes |
|---|---|
| `DOOR.SYS` | 52 lines (GAP). `dropfiles=all DOOR.SYS:31` writes the 31-line variant instead. |
| `DORINFO1.DEF`, `DORINFOn.DEF` | RBBS/QBBS; n = door node 2–9, A–Z. |
| `DOORFILE.SR` | Solar Realms. |
| `CHAIN.TXT` | WWIV. |
| `DOOR32.SYS` | Comm type 1 (serial), COM1 in the handle line (0 = local in console mode). |
| `CALLINFO.BBS` | Wildcat. |
| `SFDOORS.DAT` | Spitfire. |
| `TRIBBS.SYS` | TriBBS. |

Two binary formats are written only when a door asks for them, because
their layouts differ between BBS versions and some doors pick the first drop
file they find:

| File | Notes |
|---|---|
| `PCBOARD.SYS` | PCBoard 14/15 layout, 144 bytes (`dropfiles=all PCBOARD.SYS`). |
| `EXITINFO.BBS` | QuickBBS/RemoteAccess layout, 702 bytes, as other BBS software writes it. Doors that read it also read `DORINFO1.DEF`, which `all` includes (`dropfiles=all EXITINFO.BBS`). |

`USERS.SYS` (PCBoard's user record) isn't supported yet; a `[dropfile]`
section covers other text formats.

Values: the user name from the BBS (sanitized: control characters removed,
CP437, at most 35 characters); the first and last name are split at the first
space. The user number is stable per name, from `data/USERS.LST`. Time left is
the session limit; the node number is the door node; COM1 at 38400 baud; ANSI
graphics on; the BBS name, sysop, location and security from `[bbs]`.

Drop files are removed when the session ends, unless `keepdrop=yes`. The
`copydrop` copies are deleted from the door's directory too, so the next
caller never reads a stale one.

---

## Text replacement

Replaces text in what the door sends to the caller, without touching the
door. Rules in a door's `[replace]` section are tried before those in
`server.cfg`.

```ini
[replace]
"Your SysOp is: *"         = "Your SysOp is: %sysop%"
"Welcome to * BBS, *!"     = "Welcome to %bbs%, {2}!"
"press any key"            = "Hit a key"                        nocase
"Visit *.com"              = "|11Visit example.org|07"          free
```

- Both sides are quoted. Escapes: `\"`, `\\`, `\*`, `\?`, `\xNN`.
- `?` matches one character, `*` any run on the same line (as short as
  possible). A trailing `*` runs to the end of the line, or to the first gap
  of two or more spaces, so a box border or the next column survives.
- `{1}`, `{2}`, … insert what each `*` matched. `%bbs%`, `%sysop%`, `%user%`,
  `%node%`, `%door%`, `%title%` insert values.
- `|00`–`|23` set colors in the replacement (`||` is a bar). Otherwise new text
  takes the color of the first character it replaces; the door's color is
  restored after it.
- Width: longer text uses up the spaces after the match (so columns stay in
  place); shorter text is padded to the old width. `fit` forces the old width
  (cuts if needed), `free` does neither.
- `nocase` matches without regard to case.
- The leftmost match wins; at the same position, the first rule. Replaced
  text isn't scanned again.

**Fossil mode** works on the byte stream: matches split across writes, color
codes inside a match and `ESC[nC` used as spaces are handled, output is held
back only while it could still start a match and at most 30 ms, and
replacement pauses during Zmodem transfers. **Console mode** works on each
screen row; the sysop view always shows the original.

Finding rules:

```sh
dosbox4doors test mydoor -capture my.cap     # save what the door sends
dosbox4doors replace mydoor my.cap           # each rule and its matches, any cuts
dosbox4doors replace mydoor my.cap -o out.cap   # also write the result
```

Rules that never matched in a session are listed in the node log.

---

## Directory access control

By default a node sees only its private `C:`, the drop files and the door's
directory (plus `link=` and `mount=`), with write access everywhere it can
see. For more, name profiles and layer them:

```ini
[acl.base]
default=none
C:\BBS = write
C:\DOORS = read

[acl.guest]
C:\DOORS = read

[server]
acl=base, door:%door%, listener:telnet=guest
```

and in a door's config:

```ini
[acl]
C:\DOORS\MYDOOR = write
```

- Access is `none`, `read` or `write`; the longest matching path wins;
  `default=` covers paths no rule matches.
- Layers are applied in order. `door:%door%` is the door's own `[acl]`
  section. Conditional layers: `listener:NAME=PROFILE` (`telnet`, `rlogin`,
  or an `[rlogin.NAME]` name), `io:console=PROFILE`, `user:NAME=PROFILE`. A
  later layer replaces earlier rules at or below its paths.
- `none` behaves as "not there": not found, and hidden from `DIR`. A write to
  a `read` path fails with "access denied", as on a read-only network share.
  Directories on the way to a granted path stay visible so it can be reached.
- Paths are checked after DOSBox resolves them and again against the host
  `realpath()`, so `..` and links can't escape.

Without `acl=` nothing changes: the C: tree alone limits what a node sees.

---

## Sysop tools

| Command | Does |
|---|---|
| `init` | Create the directories and a commented `server.cfg`. |
| `serve` | Run the server in the foreground. Runs `check` first: a broken door is disabled and logged, the others work. SIGTERM or Ctrl-C ends all nodes; SIGHUP reloads the configuration for new sessions. |
| `sniff [-port N]` | Wait for one rlogin connection and show the three handshake fields, and which door config they match. |
| `new NAME [-dir D]` | Write a commented `config/doors/name.cfg`, listing the programs found in `doors/name/`. |
| `setup NAME [-force]` | Open the door's DOS machine in this terminal, in its directory, with sample drop files; runs `setup=` or gives a DOS prompt. Takes the same locks as callers, so it refuses while callers are in the door (unless `-force`). |
| `test NAME [-node N] [-user "A B"] [-capture F] [-keep]` | Play the door in this terminal exactly as a caller would (same I/O mode, drop files, replacement). `-keep` stays at the DOS prompt afterwards to read error messages. |
| `check [NAME]` | Validate configs without starting anything: missing directories, names that aren't 8.3, `run=` program not found, unknown keys, bad `copydrop`/`nodes`, `BNU`/`X00`/`SHARE`/`FAKESHAR` lines (built in, not needed), old drop files shipped in the door's directory. |
| `who` | List active nodes: node, door, door node, user, listener, time on. |
| `attach N [-ro]` | See and control node N's screen; `-ro` only watches. Ctrl-] detaches. |
| `kick N` | End the session on node N at once. |
| `replace NAME FILE [-o OUT]` | Try replacement rules on a capture. |

When a node exits, its last text screen is written to `log/nodeN.log`. Most
DOS failures ("Runtime error", "drop file not found") show up there.

---

## Nodes, limits and hangups

- **Node** N is the server-wide slot (1..`maxnodes`); the **door node** is
  the number within one door (1..`nodes`), which is what the drop files and
  `%NODE%` contain. Both are locked with `flock` locks that the node process
  holds for its whole life, so a crashed node frees its slots at once.
- A caller who hangs up gets the door a hangup signal (DCD drops in fossil
  mode); the door has `hangupgrace` seconds to save and quit, then the node
  ends. In console mode the session ends at once, and the time limit and
  idle timeout show a one-minute warning first (fossil doors draw their own
  screens, so there the server only hangs up).
- Each node runs at the door's `cycles`, never `max`, so one busy door can't
  starve the others.
- Nodes never run as root (unless `allowroot=yes`); started as root, the
  server binds its ports and changes to `user=`.
- The server logs every connection and session end to `log/server.log`.

---

## Several nodes, shared files and IPX

All nodes of a door share `doors/NAME/`. SHARE provides real sharing modes
and record locks across the node processes, and DOSBox's directory cache was
changed to notice files created, deleted or renamed by other nodes (it checks
the host directory's modification time). Doors that pass messages between
nodes through files work.

Doors with `ipx=yes` (IPX multiplayer games) get a UDP relay per door on
`127.0.0.1:(ipxbase + n)`; their nodes connect to it with `IPXNET` before the
door starts.

---

## How the server works

```
dosbox4doors serve                    (no SDL, no emulation)
  ├─ listeners: [rlogin], [rlogin.NAME]..., [telnet]
  ├─ per connection: fork → handshake child
  │     rlogin: read the 3 fields, map them → user, door, node
  │     telnet: negotiate, ask a name, menu; forks a node per door played
  │     take node + door-node locks, build run/nodeN/, write drop files
  │     exec dosbox -conf run/default.cfg [-conf config/dosbox.cfg]
  │                 -conf run/nodeN/node.cfg -socket FD
  └─ status registry, IPX relays, reaping, cleanup
```

- **One process per node.** DOSBox keeps the whole emulated machine in
  globals, so each caller gets its own `dosbox` process (fork, then exec of
  the same binary). A crash or hang affects one caller only.
- The node's overlay `node.cfg` holds a `[doornode]` section (caller fd, I/O
  mode, limits, terminal, rule file, ACL file), `[serial] serial1=doorlink`
  in fossil mode, and an `[autoexec]` that mounts C:, locks the DOS side down
  and calls `RUN.BAT`.
- **Caller link** (`src/misc/callerlink.cpp`): one path for all caller I/O in
  the node. Telnet decoding/encoding, terminal profile, stream text
  replacement, capture, hangup detection and time limits all live here. In
  fossil mode the `doorlink` serial type (`src/hardware/serialport/doorlink.cpp`)
  connects it below the emulated 16550, so the FOSSIL and doors that drive the
  UART directly both work. In console mode the telnet console renders the
  screen to the caller through the same link, and caller keys become
  scancodes.
- **Sysop view:** each node's telnet console accepts the sysop (newest
  connection wins) on `127.0.0.1:(consolebase+N)` or a Unix socket, next to
  the caller; `attach` connects to it.
- **Directory cache sync** (`src/dos/drive_cache_sync.cpp`): before DOSBox
  uses a cached directory listing it compares the host directory's mtime and
  rereads it if another process changed it.
- **ACL** (`src/dos/dos_acl.cpp`): checked from `drive_local.cpp` next to the
  SHARE hooks.
- **Lockdown:** `config -securemode` in the autoexec; `CONFIG` setting
  changes and `IPXNET` are refused in secure mode (upstream allowed
  `CONFIG -set` there, which could open host ports).

Source map:

| File | Contents |
|---|---|
| `src/misc/doorserver.cpp` | entry hook, commands, listeners, rlogin/telnet children, IPX relay |
| `src/misc/doorconf.cpp` | config parsing and `check`, rlogin field mapping, ACL layers, user numbers |
| `src/misc/doornode.cpp` | sessions: locks, C: tree, drop files, RUN.BAT, overlay, cleanup, status |
| `src/misc/dropfiles.cpp` | the drop file formats |
| `src/misc/textreplace.cpp` | rule parser, stream and cell replacement |
| `src/misc/telnetcodec.cpp` | telnet option negotiation and escaping |
| `src/misc/callerlink.cpp` | the node's caller link (`[doornode]` section) |
| `src/misc/doorutil.cpp` | strings, CP437, files, INI parser |
| `src/hardware/serialport/doorlink.cpp` | `doorlink` serial type |
| `src/dos/drive_cache_sync.cpp`, `src/dos/dos_acl.cpp` | directory cache sync, ACL |
| `include/doorserver.h`, `doorsession.h`, `textreplace.h`, `telnetcodec.h`, `callerlink.h`, `dos_acl.h` | their headers |

---

## Telnet console (plain DOSBox use)

The telnet console also works in plain DOSBox, without the door server. Add
to your DOSBox config file:

```ini
[telnetconsole]
enabled=true
port=2323
brightbg=true
```

| Option     | Default | Meaning |
|------------|---------|---------|
| `enabled`  | `false` | Start the telnet console listener. |
| `port`     | `2323`  | TCP port on 127.0.0.1 (0: none). Must differ from any `[serial]` nullmodem port. |
| `socket`   |         | Also (or instead) listen on this Unix socket path, mode 0600. |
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

`test/bbs-node.conf` is a complete per-node example for running plain DOSBox
from another BBS's door script. The options are listed under
[FOSSIL driver](#fossil-driver) and [SHARE and file locking](#share-and-file-locking).

Run headless:

```sh
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
  nohup ./src/dosbox -conf my.conf > dosbox.log 2>&1 &
```

Connect with any of:

```sh
telnet localhost 2323                 # Ctrl-] then "quit" to detach
socat -,raw,echo=0,escape=0x1d TCP:127.0.0.1:2323   # Ctrl-] detaches
tools/dos                             # wrapper around socat
```

Detaching leaves DOSBox running. Reconnect any time and the full screen is
redrawn. **A new connection replaces the existing one.** Your terminal must be
UTF-8 and at least as large as the DOS screen.

`tools/dos` usage: `dos` attaches to port 2323; `DOS_PORT=2424 dos` to
another; with `DOSBOX_CONF=~/my.conf DOSBOX_BIN=.../src/dosbox dos` it starts
DOSBox headless first if it isn't running.

Features: text modes 0–3 and 7 at any row/column count the BIOS reports;
CP437 → UTF-8; 16 colors; cursor tracking; letters, symbols, arrows, editing
keys, F1–F12 and Ctrl/Alt/Shift combinations delivered as scancodes, so
programs that read the keyboard hardware see them too.

---

## Telnet console internals

The telnet console is one module, `src/hardware/telnetconsole.cpp`, plus
small hooks into upstream files. In DOSBox4Doors it serves up to two clients
at once: the **sysop** (TCP and/or Unix socket, newest connection wins) and,
in console-mode doors, the **caller**, whose bytes go through the caller
link (`CALLERLINK_*`) instead of a socket of its own. Each client has its own
terminal profile (UTF-8 or raw CP437) and shadow buffer; the caller's view
gets cell text replacement, the sysop's never does. When DOSBox shuts down,
a final frame is sent so a program that prints and exits is still seen.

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
- One sysop client at a time; newest connection wins. The caller (console
  mode) is a second, separate client.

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

---

## Upstream integration points

New features live in new files. Upstream files get only small hooks; this is
the complete list. `git diff upstream-0.74-3` shows exactly this.

| File | Change |
|------|--------|
| `src/gui/sdlmain.cpp` | `DOORSERVER_Main()` called at the top of `main()`: returns early for `dosbox4doors COMMAND` / `dosbox -doors COMMAND`, before SDL starts |
| `src/Makefile.am` | `dosbox4doors` link to `dosbox` (build, install, uninstall) |
| `src/misc/Makefile.am` | `doorserver.cpp doorconf.cpp doornode.cpp dropfiles.cpp doorutil.cpp textreplace.cpp telnetcodec.cpp callerlink.cpp` |
| `src/dosbox.cpp` | prototype `CALLERLINK_Init`; `[doornode]` section (written by the server, read by the node) registered before `[serial]`; `doorlink` added to the serial types; `socket` property in `[telnetconsole]` |
| `src/hardware/serialport/doorlink.cpp`, `doorlink.h` | **new**, the `doorlink` serial type |
| `src/hardware/serialport/Makefile.am` | `doorlink.cpp doorlink.h` |
| `src/hardware/serialport/serialport.cpp` | creates `CDoorLink` for `serialN=doorlink` |
| `src/dos/drive_cache_sync.cpp` | **new**, directory cache sync between processes |
| `include/dos_system.h` | `DOS_Drive_Cache::SyncDir` and `ForgetSearches` private members |
| `src/dos/drive_cache.cpp` | `SyncDir()` calls in `FindDirInfo` (including the cached-directory shortcut) |
| `src/dos/dos_acl.cpp`, `include/dos_acl.h` | **new**, directory ACL |
| `src/dos/drive_local.cpp` | `ACL_Allow`/`ACL_Check` in `FileCreate`, `FileOpen`, `FileUnlink`, `FindFirst`, `FindNext` (`ACL_HideEntry`), `GetFileAttr`, `MakeDir`, `RemoveDir`, `TestDir`, `Rename`, `FileExists`, `FileStat` |
| `src/dos/Makefile.am` | `dos_share.cpp drive_cache_sync.cpp dos_acl.cpp` |
| `include/dos_share.h`, `src/dos/dos_share.cpp` | `SHARE_SetError()` (used by the ACL) |
| `src/misc/programs.cpp` | `CONFIG` refuses setting changes in secure mode |
| `src/hardware/ipx.cpp` | `IPXNET` refused in secure mode |
| `src/hardware/telnetconsole.cpp` | **new**, the telnet console (sysop and caller clients) |
| `src/hardware/Makefile.am` | `telnetconsole.cpp fossil.cpp` |
| `src/dosbox.cpp` | prototypes `TELNETCON_Init`, `FOSSIL_Init`, `SHARE_Init`; `[telnetconsole]` and `[fossil]` sections after `[serial]`; `share` property in `[dos]` |
| `src/hardware/fossil.cpp` | **new**, the FOSSIL driver |
| `include/serialport.h`, `src/hardware/serialport/serialport.cpp` | `CSerial::speedup` (FOSSIL); `changeLineProperties()` divides `bytetime` by it |
| `src/dos/dos_share.cpp`, `include/dos_share.h` | **new**, SHARE |
| `src/dos/dos.cpp` | INT 21h `5Ch` calls `SHARE_LockRegion()` |
| `src/dos/drive_local.cpp` | `SHARE_OnOpen` in `FileOpen`/`FileCreate`, `SHARE_CheckCreate` before truncating, `SHARE_CheckDelete` in `FileUnlink`/`Rename`, `SHARE_CheckIO` in `localFile::Read`/`Write`, `SHARE_OnClose` in `localFile::Close` |
| `src/dos/dos_files.cpp` | `SHARE_TakeError()` in the failure paths of open, create, delete and rename; 6Ch doesn't create after a sharing violation |
| `src/misc/*.cpp` (door*, dropfiles, textreplace, telnetcodec, callerlink), `include/doorserver.h`, `doorsession.h`, `textreplace.h`, `telnetcodec.h`, `callerlink.h` | **new**, the door server and the node's caller link |

### Upstream bug fixes

Found while testing the FOSSIL with a socket passed from a "BBS":

| File | Fix |
|------|-----|
| `src/hardware/serialport/nullmodem.cpp` | `inhsocket:1` never received anything: the receive state machine was left in `N_RX_DISC`. Now set to `N_RX_IDLE`. |
| `src/hardware/serialport/nullmodem.cpp` | Carrier detect now follows the connection: raised when a client connects (server and client mode), dropped on disconnect. Before, DCD stayed on after a hangup with `inhsocket`, and was never on in server mode. |
| `src/hardware/serialport/misc_util.cpp` | `~TCPClientSocket` now sends what is still in the `txdelay` send buffer. Before, a door's last output (up to 12 ms worth) was lost when DOSBox exited right after it. |

---


## DOSBox internals the console module depends on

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

The door server itself (`src/misc/door*.cpp`, `dropfiles.cpp`, `textreplace.cpp`, `telnetcodec.cpp`) uses no DOSBox APIs. The node side uses `CSerial` (doorlink), `localDrive`/`DOS_Drive_Cache` (ACL, cache sync), `Config::SecureMode` and the `[doornode]` section.

## Porting guide

This guide covers the telnet console, FOSSIL and SHARE. The door server is
plain C++ and moves as is; the node-side hooks are listed under
[Upstream integration points](#upstream-integration-points).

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

---

## Design decisions

DOSBox4Doors:

- **One process per node.** DOSBox 0.74 keeps the machine in globals; a
  process per caller also isolates crashes and lets the kernel schedule nodes.
  The server never starts SDL or emulation.
- **Fork + exec of the same binary**, with node and door-node `flock` locks
  taken before exec and inherited, so a lock lives exactly as long as its
  node, whatever kills it.
- **Every drop file, always, in one place** (`C:\BBS\`), instead of per-door
  drop file settings.
- **No guessing of rlogin layouts.** The sysop maps the fields once (`sniff`
  shows them); the listener stays closed until `%user%` and `%door%` are
  mapped.
- **The caller is COM1 below the UART** (`doorlink`), so the FOSSIL, doors that
  program the 16550 and every DOSBox serial feature see a real port.
- **Sysop simplicity over implementation effort**, e.g. `check` explains
  mistakes with file and line, a broken door doesn't stop the others,
  `setup`/`test`/`attach` work over SSH.
- **A trailing `*` in a replacement pattern stops at a gap of two spaces**, so
  "Your SysOp is: *" doesn't swallow the box border after the name.
- **Directories on the way to a granted ACL path are readable**, so a path
  like `C:\DOORS\MYDOOR = write` under `default=none` can be reached.
- **User numbers** are the line number of the name in `data/USERS.LST`
  (created on first call), so a door that keys on them sees the same caller
  as the same user.
- **DTR from the door is ignored** for the connection: hanging up is the
  server's job (some doors drop DTR at start).
- **Nodes never run as root** unless `allowroot=yes` (containers).

Telnet console:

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

Build first, then `sh test/run_all.sh` runs everything headless (about ten
minutes; `SLOW=0` skips the one-minute idle-timeout test). Each prints its
checks and PASS/FAIL.

| Command | What it checks |
|---|---|
| `python3 test/door_test.py` | door configs and `check`, the private C: tree, RUN.BAT, every drop file against `test/golden/`, the binary `PCBOARD.SYS` and `EXITINFO.BBS` layouts, the `NODEn` views, `copydrop`, `delete`, cleanup after `kill -9` of a node |
| `python3 test/server_test.py` | rlogin listener: no mapping → closed and logged, four listeners with different mappings (user/door, user+node+door in one field, door in the terminal field, a regular expression), three callers get three nodes, a full or single-node door refuses the next caller, unknown door, missing NULs, a given node out of range or busy, the client-user field never logged, handshake timeout, server stop ends all nodes, after a server crash the node keeps running and is adopted, `run/status` |
| `python3 test/link_test.py` | caller link and stream replacement: matches split at every byte, `nocase`, `fit`/`free`/default widths, colors, binary data untouched, a held prompt appears within 100 ms, Zmodem pass-through; acceptance doors: a multi-node FOSSIL door, a single-node door with `copydrop` and a stale lock file, a door that drives the UART directly; ansi/utf8 callers, hangup grace for a door that ignores carrier, last screen in the node log, telnet negotiation and `FF` escaping, idle timeout |
| `python3 test/console_test.py` | console I/O mode in both terminal profiles, a full-screen program, screen replacement, `graphics=end`, hangup, lockdown (`MOUNT`, `CONFIG -set`, `IPXNET` refused) |
| `python3 test/multi_test.py` | several nodes on one door: directory cache sync, SHARE through the linked C: trees, 2 × 500 locked increments, IPX between two nodes through the relay |
| `python3 test/acl_test.py` | read-only paths refuse create/write/delete/rename, `none` paths are invisible, `..` and link escapes, layers |
| `python3 test/admin_test.py` | telnet listener (name prompt, menu, back to the menu), `sniff`, `who`, `kick`, `attach` (TCP and Unix socket) |
| `python3 test/fossil_test.py` | FTEST.COM through an inherited socket: signature, init, status/DCD, chaining of a non-FOSSIL port to the BIOS, driver info, echo, peek, block read/write, flush |
| `python3 test/fossil_test.py blast` | 256 KB through 19h; prints throughput (`SPEEDUP=1 ...` to compare) |
| `python3 test/fossil_test.py watchdog` | hangup with 14h on exits DOSBox |
| `python3 test/share_test.py` | two DOSBox processes: 18 sharing-mode, lock, delete, create and 6Ch checks |
| `python3 test/share_test.py count` | two processes each increment a counter 500 times under a 5Ch lock; the result must be 1000 |

The tests use only small DOS programs written for this project, in
`test/dos/` (NASM sources and the assembled .COM files; rebuild with e.g.
`nasm -f bin -o DOORTEST.COM doortest.asm`): `DOORTEST` (a FOSSIL or UART
door), `CONTEST` (a full-screen console program), `GFXTEST`, `FTEST`,
`FBLAST`, `FWATCH`, `STEST`.

## Known limitations

- Linux (POSIX) only.
- `USERS.SYS` isn't written. `PCBOARD.SYS` and `EXITINFO.BBS` are written
  on request only.
- Text modes only in console mode and the sysop view; graphics shows a
  placeholder (or ends the session with `graphics=end`).
- Fossil-mode text replacement can't match text drawn with cursor
  positioning between its characters.
- A US keyboard layout is assumed for symbol mapping; DOS Caps Lock inverts
  the case of typed letters; no mouse.
- Telnet names aren't authenticated (there are no passwords or user file).
- The ACL is enforced inside the emulator, not by the host kernel.
- SIGHUP reloads settings for new sessions but doesn't open or close
  listeners.
- FOSSIL: functions 7Eh/7Fh aren't supported; `speedup` also affects anything
  else using the port while the FOSSIL has it initialized.
- SHARE: compatibility-mode opens are treated as deny none; 6Ch "replace"
  re-creates in compatibility mode; only mounted host directories are
  tracked, and only on Linux (OFD locks).

### Open items

- `USERS.SYS`; legacy node-status files written from the registry.
- Inter-node messaging devices or an INT 2Fh API; server notices to callers.
- A per-user file beyond `USERS.LST` (time used today, first/last call).
- Nightly maintenance (a daily command run while nobody is in a door); until
  then use cron with `dosbox4doors test NAME`.
- `replacemode=screen` for fossil doors, if a door needs it.
- Host-level enforcement (a uid per node, mount namespaces).
- Ready-made door configs and more rlogin layouts in `examples/`, contributed
  by users.

---

## Repository layout

```
.                               upstream DOSBox 0.74-3 (minus generated autotools files)
src/misc/door*.cpp ...          the door server (see "How the server works")
src/misc/callerlink.cpp         the node's caller link
src/hardware/telnetconsole.cpp  the telnet console (sysop view, console-mode caller)
src/hardware/fossil.cpp         the FOSSIL driver
src/hardware/serialport/doorlink.cpp  the doorlink serial type
src/dos/dos_share.cpp           SHARE (include/dos_share.h)
src/dos/dos_acl.cpp             directory ACL
src/dos/drive_cache_sync.cpp    directory cache sync between nodes
patches/                        standalone patch against the pristine 0.74-3 tarball
examples/rlogin.txt             rlogin field layouts
test/                           tests (see Tests), DOS test programs in test/dos/
tools/dos                       attach helper for plain DOSBox (socat wrapper)
README.md                       this file
CLAUDE.md                       context for AI-assisted development sessions
```

Tag `upstream-0.74-3` marks the unmodified upstream import.
A fresh clone may not have the tag; create it from the import commit:

```sh
git tag upstream-0.74-3 $(git log --format=%H --grep='^Import upstream DOSBox 0.74-3' | tail -1)
```

`git diff upstream-0.74-3` shows every change this project makes.

To regenerate the standalone patch after changes:

```sh
git add -N src include      # so new files show up in the diff
git diff upstream-0.74-3 -- src/ include/ > patches/dosbox-0.74-3-dosbox4doors.patch
```

## License

DOSBox is licensed under the GNU GPL, version 2 or (at your option) any later
version; see `COPYING`. DOSBox4Doors is released under the same terms; every
new source file carries the GPL notice. The telnet console, FOSSIL and SHARE
modules come from the DOSBox telnet console fork and are under the same
license.
