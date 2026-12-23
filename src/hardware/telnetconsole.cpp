/*
 *  telnetconsole.cpp - serve the DOSBox text-mode screen over telnet (Linux)
 *
 *  Copyright (C) 2026  The DOSBox4Doors contributors
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  Screen: scrapes B800:0000 (or B000:0000 in mode 7), diffs against a shadow
 *          buffer and sends ANSI + UTF-8 (CP437 translated).
 *  Input:  telnet bytes / ANSI escape sequences -> real scancodes via
 *          KEYBOARD_AddKey, so programs reading port 60h/INT 9 work too.
 *
 *  Clients: one sysop viewer at a time on the loopback port or a Unix
 *  socket (newest connection wins), plus, in console I/O mode, the caller
 *  through the caller link. Each client has its own shadow buffer and
 *  terminal profile: "utf8" (xterm, SSH) or "ansi" (CP437, BBS callers).
 *
 *  See README.md ("How it works" / "Porting") for architecture notes.
 */
#include "dosbox.h"
#include "setup.h"
#include "mem.h"
#include "timer.h"
#include "keyboard.h"
#include "callerlink.h"
#include "telnetcodec.h"
#include "doorserver.h"

#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <string>
#include <vector>
#include <deque>
#include <utility>

#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <sys/un.h>
#include <sys/stat.h>

/* ------------------------------------------------------------- Keyboard -- */

enum { M_SHIFT = 1, M_ALT = 2, M_CTRL = 4 };

static const KBD_KEYS kLetters[26] = {
	KBD_a,KBD_b,KBD_c,KBD_d,KBD_e,KBD_f,KBD_g,KBD_h,KBD_i,KBD_j,KBD_k,KBD_l,KBD_m,
	KBD_n,KBD_o,KBD_p,KBD_q,KBD_r,KBD_s,KBD_t,KBD_u,KBD_v,KBD_w,KBD_x,KBD_y,KBD_z
};
static const KBD_KEYS kDigits[10] = {
	KBD_0,KBD_1,KBD_2,KBD_3,KBD_4,KBD_5,KBD_6,KBD_7,KBD_8,KBD_9
};

struct SymKey { char c; KBD_KEYS k; int mods; };
static const SymKey kSymbols[] = {
	{' ',KBD_space,0},
	{'-',KBD_minus,0},        {'_',KBD_minus,M_SHIFT},
	{'=',KBD_equals,0},       {'+',KBD_equals,M_SHIFT},
	{'[',KBD_leftbracket,0},  {'{',KBD_leftbracket,M_SHIFT},
	{']',KBD_rightbracket,0}, {'}',KBD_rightbracket,M_SHIFT},
	{'\\',KBD_backslash,0},   {'|',KBD_backslash,M_SHIFT},
	{';',KBD_semicolon,0},    {':',KBD_semicolon,M_SHIFT},
	{'\'',KBD_quote,0},       {'"',KBD_quote,M_SHIFT},
	{',',KBD_comma,0},        {'<',KBD_comma,M_SHIFT},
	{'.',KBD_period,0},       {'>',KBD_period,M_SHIFT},
	{'/',KBD_slash,0},        {'?',KBD_slash,M_SHIFT},
	{'`',KBD_grave,0},        {'~',KBD_grave,M_SHIFT},
	{'!',KBD_1,M_SHIFT}, {'@',KBD_2,M_SHIFT}, {'#',KBD_3,M_SHIFT},
	{'$',KBD_4,M_SHIFT}, {'%',KBD_5,M_SHIFT}, {'^',KBD_6,M_SHIFT},
	{'&',KBD_7,M_SHIFT}, {'*',KBD_8,M_SHIFT}, {'(',KBD_9,M_SHIFT},
	{')',KBD_0,M_SHIFT}
};


/* ------------------------------------------------------------- Profiles -- */

/* "ansi" profile: CP437 glyphs that would act as controls on a BBS caller's
   terminal are replaced by a similar character. */
static uint8_t AnsiGlyph(uint8_t c) {
	switch (c) {
	case 0x00: return ' ';
	case 0x05: return '*';
	case 0x07: return 0xF9;   /* bullet -> small dot */
	case 0x08: return 0xDB;
	case 0x09: return 'o';
	case 0x0A: return 0xDB;
	case 0x0B: return 'o';
	case 0x0C: return '+';
	case 0x0D: return 'd';
	case 0x0E: return 'd';
	case 0x0F: return '*';
	case 0x18: return '^';
	case 0x1A: return '>';
	case 0x1B: return '<';
	case 0x7F: return '^';
	}
	return c;
}

/* -------------------------------------------------------------- Console -- */

struct TcClient {
	int fd;                 /* sysop socket, or -1 for the caller link */
	bool link;
	bool utf8;
	d4d::TelnetCodec codec;
	std::string out;
	std::vector<uint16_t> shadow;
	int sh_mode, sh_cols, sh_rows;
	int last_attr, cur_r, cur_c, cur_vis;
	bool force;
	std::string esc;
	unsigned esc_age;
	unsigned gfx_frames;
	bool size_checked;
	unsigned hold;          /* frames to wait before drawing (size warning) */
	TcClient(int f, bool l) : fd(f), link(l), utf8(true), sh_mode(-1), sh_cols(0), sh_rows(0),
		last_attr(-1), cur_r(-1), cur_c(-1), cur_vis(-1), force(true), esc_age(0),
		gfx_frames(0), size_checked(false), hold(0) {}
};

class TelnetConsole {
public:
	TelnetConsole(int port, const std::string& sockpath, bool brightbg);
	~TelnetConsole();
	void Tick();
	void FinalFrame();

private:
	int listen_fd, unix_fd;
	std::string sockpath;
	bool brightbg;
	TcClient* sysop;
	TcClient* caller;
	unsigned ticks;
	bool final_;
	std::deque<std::pair<KBD_KEYS,bool> > keyq;
	unsigned key_wait;

	void Accept(int lfd);
	void Drop(TcClient*& c);
	void Flush(TcClient* c);
	void ReadSysop();
	void InputByte(TcClient* c, uint8_t b);
	void HandleSeq(TcClient* c);
	void TypeChar(uint8_t c, int mods);
	void Q(KBD_KEYS k, bool down) { keyq.push_back(std::make_pair(k, down)); }
	void Tap(KBD_KEYS k, int mods);
	void Render();
	void RenderClient(TcClient* c, int mode, bool text, int cols, int rows,
	                  const std::vector<uint16_t>& cells, int cr, int cc, int vis);
	void SetAttr(TcClient* c, uint8_t a);
};

TelnetConsole::TelnetConsole(int port, const std::string& sp, bool bbg)
	: listen_fd(-1), unix_fd(-1), sockpath(sp), brightbg(bbg), sysop(0), caller(0),
	  ticks(0), final_(false), key_wait(0) {
	if (port > 0) {
		listen_fd = socket(AF_INET, SOCK_STREAM, 0);
		if (listen_fd < 0) { LOG_MSG("TELNETCON: socket() failed"); }
		else {
			int one = 1;
			setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
			struct sockaddr_in a;
			memset(&a, 0, sizeof(a));
			a.sin_family = AF_INET;
			a.sin_port = htons((uint16_t)port);
			a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);   /* localhost only */
			if (bind(listen_fd, (struct sockaddr*)&a, sizeof(a)) < 0 || listen(listen_fd, 1) < 0) {
				LOG_MSG("TELNETCON: cannot listen on 127.0.0.1:%d (%s)", port, strerror(errno));
				close(listen_fd); listen_fd = -1;
			} else {
				fcntl(listen_fd, F_SETFL, fcntl(listen_fd, F_GETFL) | O_NONBLOCK);
				fcntl(listen_fd, F_SETFD, FD_CLOEXEC);
				LOG_MSG("TELNETCON: listening on 127.0.0.1:%d", port);
			}
		}
	}
	if (!sockpath.empty()) {
		unix_fd = socket(AF_UNIX, SOCK_STREAM, 0);
		struct sockaddr_un un;
		memset(&un, 0, sizeof(un));
		un.sun_family = AF_UNIX;
		strncpy(un.sun_path, sockpath.c_str(), sizeof(un.sun_path) - 1);
		unlink(sockpath.c_str());
		mode_t old = umask(0177);    /* mode 0600: this user only */
		if (unix_fd < 0 || bind(unix_fd, (struct sockaddr*)&un, sizeof(un)) < 0 || listen(unix_fd, 1) < 0) {
			LOG_MSG("TELNETCON: cannot listen on %s (%s)", sockpath.c_str(), strerror(errno));
			if (unix_fd >= 0) close(unix_fd);
			unix_fd = -1;
		} else {
			fcntl(unix_fd, F_SETFL, fcntl(unix_fd, F_GETFL) | O_NONBLOCK);
			fcntl(unix_fd, F_SETFD, FD_CLOEXEC);
			LOG_MSG("TELNETCON: listening on %s", sockpath.c_str());
		}
		umask(old);
	}
	if (CALLERLINK_Console()) {
		caller = new TcClient(-1, true);
		LOG_MSG("TELNETCON: the caller is a console client");
	}
}

TelnetConsole::~TelnetConsole() {
	if (sysop) { if (sysop->fd >= 0) close(sysop->fd); delete sysop; }
	delete caller;
	if (listen_fd >= 0) close(listen_fd);
	if (unix_fd >= 0) { close(unix_fd); unlink(sockpath.c_str()); }
}

void TelnetConsole::Accept(int lfd) {
	if (lfd < 0) return;
	int fd = accept(lfd, 0, 0);
	if (fd < 0) return;
	Drop(sysop);                                   /* newest connection wins */
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	fcntl(fd, F_SETFD, FD_CLOEXEC);
	int one = 1;
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
	sysop = new TcClient(fd, false);
	/* character-at-a-time mode, no local echo (the one telnet implementation) */
	sysop->out = sysop->codec.Start();
	LOG_MSG("TELNETCON: client connected");
}

void TelnetConsole::Drop(TcClient*& c) {
	if (!c) return;
	if (c->fd >= 0) close(c->fd);
	delete c;
	c = 0;
	LOG_MSG("TELNETCON: client disconnected");
}

void TelnetConsole::Flush(TcClient* c) {
	if (!c) return;
	if (c->link) {
		if (!c->out.empty()) { CALLERLINK_ConsoleSend(c->out); c->out.clear(); }
		if (CALLERLINK_ConsolePending() > (1u << 20)) c->force = true;
		return;
	}
	while (!c->out.empty() && c->fd >= 0) {
		ssize_t n = send(c->fd, c->out.data(), c->out.size(), MSG_NOSIGNAL);
		if (n > 0) { c->out.erase(0, (size_t)n); continue; }
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
		Drop(sysop); return;
	}
	if (c->out.size() > (1u << 20)) {   /* client not keeping up: resync */
		c->out.clear(); c->force = true;
	}
}

/* ---------------------------------------------------------------- Input -- */

void TelnetConsole::ReadSysop() {
	if (!sysop) return;
	uint8_t buf[512];
	ssize_t n = recv(sysop->fd, buf, sizeof(buf), 0);
	if (n == 0) { Drop(sysop); return; }
	if (n < 0) {
		if (errno != EAGAIN && errno != EWOULDBLOCK) Drop(sysop);
		return;
	}
	std::string data, reply;
	sysop->codec.Decode(buf, (size_t)n, data, reply);
	sysop->out += reply;
	for (size_t i = 0; i < data.size(); i++) InputByte(sysop, (uint8_t)data[i]);
}

void TelnetConsole::InputByte(TcClient* c, uint8_t b) {
	if (c->esc.empty()) {
		if (b == 27) { c->esc = "\x1b"; c->esc_age = 0; }
		else TypeChar(b, 0);
		return;
	}
	c->esc += (char)b;
	c->esc_age = 0;
	if (c->esc.size() == 2) {
		if (b == '[' || b == 'O') return;              /* CSI / SS3 */
		c->esc.clear();
		if (b == 27) { Tap(KBD_esc, 0); c->esc = "\x1b"; }
		else TypeChar(b, M_ALT);                       /* ESC x = Alt+x */
		return;
	}
	if (b >= 0x40 && b <= 0x7E) { HandleSeq(c); c->esc.clear(); }
	else if (c->esc.size() > 16) c->esc.clear();
}

void TelnetConsole::HandleSeq(TcClient* cl) {
	const std::string& esc = cl->esc;
	char f = esc[esc.size() - 1];
	std::string p = esc.substr(2, esc.size() - 3);
	int p1 = 1, mod = 1;
	if (!p.empty()) sscanf(p.c_str(), "%d;%d", &p1, &mod);
	int mods = (mod > 1) ? ((mod - 1) & 7) : 0;   /* xterm: 1=shift 2=alt 4=ctrl */

	KBD_KEYS k = KBD_NONE;
	switch (f) {
	case 'A': k = KBD_up; break;
	case 'B': k = KBD_down; break;
	case 'C': k = KBD_right; break;
	case 'D': k = KBD_left; break;
	case 'H': k = KBD_home; break;
	case 'F': k = KBD_end; break;
	case 'P': k = KBD_f1; break;
	case 'Q': k = KBD_f2; break;
	case 'R': k = KBD_f3; break;
	case 'S': k = KBD_f4; break;
	case 'Z': k = KBD_tab; mods |= M_SHIFT; break;
	case '~':
		switch (p1) {
		case 1: case 7: k = KBD_home; break;
		case 2:  k = KBD_insert; break;
		case 3:  k = KBD_delete; break;
		case 4: case 8: k = KBD_end; break;
		case 5:  k = KBD_pageup; break;
		case 6:  k = KBD_pagedown; break;
		case 11: k = KBD_f1; break;
		case 12: k = KBD_f2; break;
		case 13: k = KBD_f3; break;
		case 14: k = KBD_f4; break;
		case 15: k = KBD_f5; break;
		case 17: k = KBD_f6; break;
		case 18: k = KBD_f7; break;
		case 19: k = KBD_f8; break;
		case 20: k = KBD_f9; break;
		case 21: k = KBD_f10; break;
		case 23: k = KBD_f11; break;
		case 24: k = KBD_f12; break;
		}
		break;
	}
	if (k != KBD_NONE) Tap(k, mods);
}

void TelnetConsole::TypeChar(uint8_t c, int mods) {
	if (c >= 'a' && c <= 'z') { Tap(kLetters[c - 'a'], mods); return; }
	if (c >= 'A' && c <= 'Z') { Tap(kLetters[c - 'A'], mods | M_SHIFT); return; }
	if (c >= '0' && c <= '9') { Tap(kDigits[c - '0'], mods); return; }
	switch (c) {
	case 13: case 10: Tap(KBD_enter, mods); return;
	case 9:           Tap(KBD_tab, mods); return;
	case 8: case 127: Tap(KBD_backspace, mods); return;
	case 27:          Tap(KBD_esc, mods); return;
	}
	if (c >= 1 && c <= 26) { Tap(kLetters[c - 1], mods | M_CTRL); return; }
	for (size_t i = 0; i < sizeof(kSymbols) / sizeof(kSymbols[0]); i++) {
		if (kSymbols[i].c == (char)c) { Tap(kSymbols[i].k, mods | kSymbols[i].mods); return; }
	}
	/* anything else (non-ASCII from the terminal) is ignored */
}

void TelnetConsole::Tap(KBD_KEYS k, int mods) {
	if (mods & M_CTRL)  Q(KBD_leftctrl, true);
	if (mods & M_ALT)   Q(KBD_leftalt, true);
	if (mods & M_SHIFT) Q(KBD_leftshift, true);
	Q(k, true);
	Q(k, false);
	if (mods & M_SHIFT) Q(KBD_leftshift, false);
	if (mods & M_ALT)   Q(KBD_leftalt, false);
	if (mods & M_CTRL)  Q(KBD_leftctrl, false);
}

/* --------------------------------------------------------------- Screen -- */

void TelnetConsole::SetAttr(TcClient* c, uint8_t a) {
	if (a == c->last_attr) return;
	c->last_attr = a;
	static const int map[8] = {0,4,2,6,1,5,3,7};   /* DOS -> ANSI colour order */
	char b[40];
	if (c->utf8) {
		int fg = map[a & 7] + ((a & 8) ? 90 : 30);
		int bg = map[(a >> 4) & 7];
		if ((a & 0x80) && brightbg)  snprintf(b, sizeof(b), "\x1b[0;%d;%dm", fg, bg + 100);
		else if (a & 0x80)           snprintf(b, sizeof(b), "\x1b[0;5;%d;%dm", fg, bg + 40);
		else                         snprintf(b, sizeof(b), "\x1b[0;%d;%dm", fg, bg + 40);
	} else {
		/* plain ANSI: bold for bright foreground; bright background is blink,
		   or the dim colour when bit 7 means bright background */
		int fg = map[a & 7] + 30;
		int bg = map[(a >> 4) & 7] + 40;
		bool blink = (a & 0x80) && !brightbg;
		snprintf(b, sizeof(b), "\x1b[0;%s%s%d;%dm", (a & 8) ? "1;" : "", blink ? "5;" : "", fg, bg);
	}
	c->out += b;
}

void TelnetConsole::RenderClient(TcClient* c, int mode, bool text, int cols, int rows,
                                 const std::vector<uint16_t>& cells, int cr, int cc, int vis) {
	char b[96];
	if (c->link && !CALLERLINK_TermReady()) return;
	if (c->link) {
		c->utf8 = CALLERLINK_Utf8();
		if (CALLERLINK_TakeRedraw()) c->force = true;
	}
	if (!text) {
		if (c->link && !final_ && CALLERLINK_Graphics() == "end" && ++c->gfx_frames >= 30)
			CALLERLINK_End("This program switched to a graphics mode, which can't be shown here.");
		if (mode != c->sh_mode) {
			c->sh_mode = mode;
			snprintf(b, sizeof(b), "\x1b[0m\x1b[2J\x1b[H[graphics mode %02Xh - not shown]", mode);
			c->out += b;
			c->last_attr = -1;
		}
		return;
	}
	c->gfx_frames = 0;
	if (c->link && !c->size_checked) {
		c->size_checked = true;
		int tc = CALLERLINK_TermCols(), tr = CALLERLINK_TermRows();
		if (tc > 0 && tr > 0 && (tc < cols || tr < rows)) {
			LOG_MSG("TELNETCON: caller's terminal is %dx%d, the screen is %dx%d", tc, tr, cols, rows);
			snprintf(b, sizeof(b), "\x1b[0m\x1b[2J\x1b[HYour terminal is %dx%d; this program uses %dx%d.\r\n",
			         tc, tr, cols, rows);
			c->out += b;
			c->hold = 60;       /* about 2 seconds */
		}
	}
	if (c->hold) { c->hold--; if (c->hold) return; c->force = true; }

	if (mode != c->sh_mode || cols != c->sh_cols || rows != c->sh_rows) {
		c->sh_mode = mode; c->sh_cols = cols; c->sh_rows = rows;
		c->shadow.assign((size_t)(cols * rows), 0);
		if (c->utf8) {
			snprintf(b, sizeof(b), "\x1b[8;%d;%dt", rows, cols);   /* xterm resize */
			c->out += b;
		}
		c->force = true;
	}
	bool force = c->force;
	if (force) {
		c->out += "\x1b[0m\x1b[2J";
		c->last_attr = -1; c->cur_r = -1; c->cur_vis = -1;
	}
	int lr = -1, lc = -1;
	bool drew = false;
	for (int r = 0; r < rows; r++) {
		for (int col = 0; col < cols; col++) {
			int i = r * cols + col;
			uint16_t cell = cells[i];
			if (!force && c->shadow[i] == cell) continue;
			c->shadow[i] = cell;
			/* ansi: writing the last cell would scroll the caller's screen */
			if (!c->utf8 && r == rows - 1 && col == cols - 1) continue;
			if (r != lr || col != lc) {
				snprintf(b, sizeof(b), "\x1b[%d;%dH", r + 1, col + 1);
				c->out += b;
			}
			SetAttr(c, (uint8_t)(cell >> 8));
			uint8_t ch = (uint8_t)(cell & 0xFF);
			if (c->utf8) d4d::AppendUtf8(c->out, d4d::Cp437ToUnicode(ch));
			else c->out += (char)AnsiGlyph(ch);
			lr = r; lc = col + 1;
			drew = true;
		}
	}
	c->force = false;
	if (c->utf8 && vis != c->cur_vis) {
		c->out += vis ? "\x1b[?25h" : "\x1b[?25l";
		c->cur_vis = vis;
	}
	if (drew || cr != c->cur_r || cc != c->cur_c) {
		snprintf(b, sizeof(b), "\x1b[%d;%dH", cr + 1, cc + 1);
		c->out += b;
		c->cur_r = cr; c->cur_c = cc;
	}
}

void TelnetConsole::Render() {
	uint8_t mode = real_readb(0x40, 0x49);
	bool text = (mode <= 3 || mode == 7);
	int cols = 80, rows = 25, cr = 0, cc = 0, vis = 1;
	std::vector<uint16_t> cells;
	if (text) {
		cols = real_readw(0x40, 0x4A);
		rows = real_readb(0x40, 0x84) + 1;
		if (cols < 40 || cols > 132) cols = 80;
		if (rows < 25 || rows > 60)  rows = 25;
		PhysPt base = (mode == 7 ? 0xB0000 : 0xB8000) + real_readw(0x40, 0x4E);
		cells.resize((size_t)(cols * rows));
		for (int i = 0; i < cols * rows; i++) cells[i] = mem_readw(base + i * 2);
		uint8_t page = real_readb(0x40, 0x62);
		cc = real_readb(0x40, 0x50 + page * 2);
		cr = real_readb(0x40, 0x51 + page * 2);
		vis = (real_readb(0x40, 0x61) & 0x20) ? 0 : 1;
	}
	/* the sysop always sees the original screen */
	if (sysop) RenderClient(sysop, mode, text, cols, rows, cells, cr, cc, vis);
	if (caller) {
		if (text) {
			std::vector<uint16_t> view = cells;
			CALLERLINK_ReplaceCells(&view[0], cols, rows);
			RenderClient(caller, mode, text, cols, rows, view, cr, cc, vis);
		} else RenderClient(caller, mode, text, cols, rows, cells, cr, cc, vis);
	}
}

/* ----------------------------------------------------------------- Tick -- */

void TelnetConsole::Tick() {
	++ticks;
	if ((ticks & 31) == 0) { Accept(listen_fd); Accept(unix_fd); }

	/* feed queued key events slowly so the 8042 buffer never overflows */
	if (!keyq.empty() && ++key_wait >= 3) {
		key_wait = 0;
		KEYBOARD_AddKey(keyq.front().first, keyq.front().second);
		keyq.pop_front();
	}
	/* a lone ESC with nothing following within ~30ms is the Esc key */
	TcClient* cl[2] = { sysop, caller };
	for (int i = 0; i < 2; i++) {
		TcClient* c = cl[i];
		if (c && !c->esc.empty() && ++c->esc_age > 30) {
			if (c->esc.size() == 1) Tap(KBD_esc, 0);
			c->esc.clear();
		}
	}
	if (sysop) ReadSysop();
	if (caller) {
		std::string in;
		if (CALLERLINK_ConsoleRecv(in))
			for (size_t i = 0; i < in.size(); i++) InputByte(caller, (uint8_t)in[i]);
	}
	if (!sysop && !caller) return;
	if (ticks % 33 == 0) Render();   /* ~30 fps */
	Flush(sysop);
	Flush(caller);
}

/* The node is exiting: the caller gets the last screen (a program that
   prints and exits at once would otherwise show nothing). */
void TelnetConsole::FinalFrame() {
	if (!caller) return;
	final_ = true;
	Render();
	Flush(caller);
}

/* ------------------------------------------------------ DOSBox plumbing -- */

static TelnetConsole* g_console = 0;

static void TELNETCON_TickHandler(void) {
	if (g_console) g_console->Tick();
}

static void TELNETCON_Shutdown(Section* /*sec*/) {
	if (g_console) {
		TIMER_DelTickHandler(&TELNETCON_TickHandler);
		g_console->FinalFrame();
		delete g_console;
		g_console = 0;
	}
}

void TELNETCON_Init(Section* sec) {
	Section_prop* s = static_cast<Section_prop*>(sec);
	TELNETCON_Shutdown(sec);
	if (s->Get_bool("enabled")) {
		g_console = new TelnetConsole(s->Get_int("port"), s->Get_string("socket"), s->Get_bool("brightbg"));
		TIMER_AddTickHandler(&TELNETCON_TickHandler);
	}
	sec->AddDestroyFunction(&TELNETCON_Shutdown, true);
}
