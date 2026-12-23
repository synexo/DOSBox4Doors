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
 *  See README.md ("How it works" / "Porting") for architecture notes.
 */
#include "dosbox.h"
#include "setup.h"
#include "mem.h"
#include "timer.h"
#include "keyboard.h"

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

/* ---------------------------------------------------------------- CP437 -- */

static const uint16_t cp437_lo[32] = {
	0x0020,0x263A,0x263B,0x2665,0x2666,0x2663,0x2660,0x2022,
	0x25D8,0x25CB,0x25D9,0x2642,0x2640,0x266A,0x266B,0x263C,
	0x25BA,0x25C4,0x2195,0x203C,0x00B6,0x00A7,0x25AC,0x21A8,
	0x2191,0x2193,0x2192,0x2190,0x221F,0x2194,0x25B2,0x25BC
};

static const uint16_t cp437_hi[128] = {
	0x00C7,0x00FC,0x00E9,0x00E2,0x00E4,0x00E0,0x00E5,0x00E7,
	0x00EA,0x00EB,0x00E8,0x00EF,0x00EE,0x00EC,0x00C4,0x00C5,
	0x00C9,0x00E6,0x00C6,0x00F4,0x00F6,0x00F2,0x00FB,0x00F9,
	0x00FF,0x00D6,0x00DC,0x00A2,0x00A3,0x00A5,0x20A7,0x0192,
	0x00E1,0x00ED,0x00F3,0x00FA,0x00F1,0x00D1,0x00AA,0x00BA,
	0x00BF,0x2310,0x00AC,0x00BD,0x00BC,0x00A1,0x00AB,0x00BB,
	0x2591,0x2592,0x2593,0x2502,0x2524,0x2561,0x2562,0x2556,
	0x2555,0x2563,0x2551,0x2557,0x255D,0x255C,0x255B,0x2510,
	0x2514,0x2534,0x252C,0x251C,0x2500,0x253C,0x255E,0x255F,
	0x255A,0x2554,0x2569,0x2566,0x2560,0x2550,0x256C,0x2567,
	0x2568,0x2564,0x2565,0x2559,0x2558,0x2552,0x2553,0x256B,
	0x256A,0x2518,0x250C,0x2588,0x2584,0x258C,0x2590,0x2580,
	0x03B1,0x00DF,0x0393,0x03C0,0x03A3,0x03C3,0x00B5,0x03C4,
	0x03A6,0x0398,0x03A9,0x03B4,0x221E,0x03C6,0x03B5,0x2229,
	0x2261,0x00B1,0x2265,0x2264,0x2320,0x2321,0x00F7,0x2248,
	0x00B0,0x2219,0x00B7,0x221A,0x207F,0x00B2,0x25A0,0x00A0
};

static uint16_t CP437ToUnicode(uint8_t c) {
	if (c < 0x20) return cp437_lo[c];
	if (c < 0x7F) return c;
	if (c == 0x7F) return 0x2302;
	return cp437_hi[c - 0x80];
}

static void AppendUTF8(std::string& s, uint16_t u) {
	if (u < 0x80) {
		s += (char)u;
	} else if (u < 0x800) {
		s += (char)(0xC0 | (u >> 6));
		s += (char)(0x80 | (u & 0x3F));
	} else {
		s += (char)(0xE0 | (u >> 12));
		s += (char)(0x80 | ((u >> 6) & 0x3F));
		s += (char)(0x80 | (u & 0x3F));
	}
}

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

/* -------------------------------------------------------------- Console -- */

class TelnetConsole {
public:
	TelnetConsole(int port, bool brightbg);
	~TelnetConsole();
	void Tick();

private:
	enum TState { TS_DATA, TS_IAC, TS_OPT, TS_SB, TS_SB_IAC };

	int listen_fd, client_fd;
	bool brightbg;
	std::string out;

	std::vector<uint16_t> shadow;
	int sh_mode, sh_cols, sh_rows;
	int last_attr, cur_r, cur_c, cur_vis;
	bool force;
	unsigned ticks;

	TState ts;
	bool after_cr;
	std::string esc;
	unsigned esc_age;
	std::deque<std::pair<KBD_KEYS,bool> > keyq;
	unsigned key_wait;

	void Accept();
	void Disconnect();
	void Flush();
	void ReadInput();
	void TelnetByte(uint8_t b);
	void InputByte(uint8_t b);
	void HandleSeq();
	void TypeChar(uint8_t c, int mods);
	void Q(KBD_KEYS k, bool down) { keyq.push_back(std::make_pair(k, down)); }
	void Tap(KBD_KEYS k, int mods);
	void Render();
	void SetAttr(uint8_t a);
};

TelnetConsole::TelnetConsole(int port, bool bbg)
	: listen_fd(-1), client_fd(-1), brightbg(bbg),
	  sh_mode(-1), sh_cols(0), sh_rows(0),
	  last_attr(-1), cur_r(-1), cur_c(-1), cur_vis(-1),
	  force(true), ticks(0), ts(TS_DATA), after_cr(false),
	  esc_age(0), key_wait(0) {
	listen_fd = socket(AF_INET, SOCK_STREAM, 0);
	if (listen_fd < 0) { LOG_MSG("TELNETCON: socket() failed"); return; }
	int one = 1;
	setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

	struct sockaddr_in a;
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_port = htons((uint16_t)port);
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);   /* localhost only */

	if (bind(listen_fd, (struct sockaddr*)&a, sizeof(a)) < 0 ||
	    listen(listen_fd, 1) < 0) {
		LOG_MSG("TELNETCON: cannot listen on 127.0.0.1:%d (%s)", port, strerror(errno));
		close(listen_fd); listen_fd = -1; return;
	}
	fcntl(listen_fd, F_SETFL, fcntl(listen_fd, F_GETFL) | O_NONBLOCK);
	LOG_MSG("TELNETCON: listening on 127.0.0.1:%d", port);
}

TelnetConsole::~TelnetConsole() {
	if (client_fd >= 0) close(client_fd);
	if (listen_fd >= 0) close(listen_fd);
}

void TelnetConsole::Accept() {
	if (listen_fd < 0) return;
	int fd = accept(listen_fd, 0, 0);
	if (fd < 0) return;
	if (client_fd >= 0) close(client_fd);   /* newest connection wins */
	client_fd = fd;
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	int one = 1;
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

	/* IAC WILL ECHO, IAC WILL SGA, IAC DO SGA, IAC DONT LINEMODE
	   -> puts the client in character-at-a-time mode */
	static const unsigned char neg[] = {
		255,251,1, 255,251,3, 255,253,3, 255,254,34
	};
	out.assign((const char*)neg, sizeof(neg));

	ts = TS_DATA; after_cr = false; esc.clear();
	sh_mode = -1; force = true;
	LOG_MSG("TELNETCON: client connected");
}

void TelnetConsole::Disconnect() {
	if (client_fd >= 0) close(client_fd);
	client_fd = -1;
	out.clear();
	LOG_MSG("TELNETCON: client disconnected");
}

void TelnetConsole::Flush() {
	while (!out.empty() && client_fd >= 0) {
		ssize_t n = send(client_fd, out.data(), out.size(), MSG_NOSIGNAL);
		if (n > 0) { out.erase(0, (size_t)n); continue; }
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
		Disconnect(); return;
	}
	if (out.size() > (1u << 20)) {   /* client not keeping up: resync */
		out.clear(); force = true;
	}
}

/* ---------------------------------------------------------------- Input -- */

void TelnetConsole::ReadInput() {
	uint8_t buf[512];
	ssize_t n = recv(client_fd, buf, sizeof(buf), 0);
	if (n == 0) { Disconnect(); return; }
	if (n < 0) {
		if (errno != EAGAIN && errno != EWOULDBLOCK) Disconnect();
		return;
	}
	for (ssize_t i = 0; i < n; i++) TelnetByte(buf[i]);
}

void TelnetConsole::TelnetByte(uint8_t b) {
	switch (ts) {
	case TS_DATA:
		if (b == 255) { ts = TS_IAC; return; }
		if (after_cr && (b == 0 || b == 10)) { after_cr = false; return; }
		after_cr = (b == 13);
		InputByte(b);
		return;
	case TS_IAC:
		if (b == 255)                { ts = TS_DATA; InputByte(255); }
		else if (b >= 251 && b <= 254) ts = TS_OPT;   /* WILL/WONT/DO/DONT x */
		else if (b == 250)             ts = TS_SB;
		else                           ts = TS_DATA;
		return;
	case TS_OPT:    ts = TS_DATA; return;
	case TS_SB:     if (b == 255) ts = TS_SB_IAC; return;
	case TS_SB_IAC: ts = (b == 240) ? TS_DATA : TS_SB; return;
	}
}

void TelnetConsole::InputByte(uint8_t b) {
	if (esc.empty()) {
		if (b == 27) { esc = "\x1b"; esc_age = 0; }
		else TypeChar(b, 0);
		return;
	}
	esc += (char)b;
	esc_age = 0;
	if (esc.size() == 2) {
		if (b == '[' || b == 'O') return;              /* CSI / SS3 */
		esc.clear();
		if (b == 27) { Tap(KBD_esc, 0); esc = "\x1b"; }
		else TypeChar(b, M_ALT);                       /* ESC x = Alt+x */
		return;
	}
	if (b >= 0x40 && b <= 0x7E) { HandleSeq(); esc.clear(); }
	else if (esc.size() > 16) esc.clear();
}

void TelnetConsole::HandleSeq() {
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
	/* anything else (non-ASCII UTF-8 from the terminal) is ignored */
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

void TelnetConsole::SetAttr(uint8_t a) {
	if (a == last_attr) return;
	last_attr = a;
	static const int map[8] = {0,4,2,6,1,5,3,7};   /* DOS -> ANSI colour order */
	int fg = map[a & 7] + ((a & 8) ? 90 : 30);
	int bg = map[(a >> 4) & 7];
	char b[32];
	if ((a & 0x80) && brightbg)  snprintf(b, sizeof(b), "\x1b[0;%d;%dm", fg, bg + 100);
	else if (a & 0x80)           snprintf(b, sizeof(b), "\x1b[0;5;%d;%dm", fg, bg + 40);
	else                         snprintf(b, sizeof(b), "\x1b[0;%d;%dm", fg, bg + 40);
	out += b;
}

void TelnetConsole::Render() {
	char b[64];
	uint8_t mode = real_readb(0x40, 0x49);
	bool text = (mode <= 3 || mode == 7);

	if (!text) {
		if (mode != sh_mode) {
			sh_mode = mode;
			snprintf(b, sizeof(b), "\x1b[0m\x1b[2J\x1b[H[graphics mode %02Xh - not shown]", mode);
			out += b;
			last_attr = -1;
		}
		return;
	}

	int cols = real_readw(0x40, 0x4A);
	int rows = real_readb(0x40, 0x84) + 1;
	if (cols < 40 || cols > 132) cols = 80;
	if (rows < 25 || rows > 60)  rows = 25;

	if (mode != sh_mode || cols != sh_cols || rows != sh_rows) {
		sh_mode = mode; sh_cols = cols; sh_rows = rows;
		shadow.assign((size_t)(cols * rows), 0);
		snprintf(b, sizeof(b), "\x1b[8;%d;%dt", rows, cols);   /* xterm resize */
		out += b;
		force = true;
	}
	if (force) {
		out += "\x1b[0m\x1b[2J";
		last_attr = -1; cur_r = -1; cur_vis = -1;
	}

	PhysPt base = (mode == 7 ? 0xB0000 : 0xB8000) + real_readw(0x40, 0x4E);
	int lr = -1, lc = -1;
	bool drew = false;

	for (int r = 0; r < rows; r++) {
		for (int c = 0; c < cols; c++) {
			int i = r * cols + c;
			uint16_t cell = mem_readw(base + i * 2);
			if (!force && shadow[i] == cell) continue;
			if (r != lr || c != lc) {
				snprintf(b, sizeof(b), "\x1b[%d;%dH", r + 1, c + 1);
				out += b;
			}
			SetAttr((uint8_t)(cell >> 8));
			AppendUTF8(out, CP437ToUnicode((uint8_t)(cell & 0xFF)));
			shadow[i] = cell;
			lr = r; lc = c + 1;
			drew = true;
		}
	}
	force = false;

	uint8_t page = real_readb(0x40, 0x62);
	int cc = real_readb(0x40, 0x50 + page * 2);
	int cr = real_readb(0x40, 0x51 + page * 2);
	int vis = (real_readb(0x40, 0x61) & 0x20) ? 0 : 1;

	if (vis != cur_vis) {
		out += vis ? "\x1b[?25h" : "\x1b[?25l";
		cur_vis = vis;
	}
	if (drew || cr != cur_r || cc != cur_c) {
		snprintf(b, sizeof(b), "\x1b[%d;%dH", cr + 1, cc + 1);
		out += b;
		cur_r = cr; cur_c = cc;
	}
}

/* ----------------------------------------------------------------- Tick -- */

void TelnetConsole::Tick() {
	++ticks;
	if ((ticks & 31) == 0) Accept();

	/* feed queued key events slowly so the 8042 buffer never overflows */
	if (!keyq.empty() && ++key_wait >= 3) {
		key_wait = 0;
		KEYBOARD_AddKey(keyq.front().first, keyq.front().second);
		keyq.pop_front();
	}
	/* a lone ESC with nothing following within ~30ms is the Esc key */
	if (!esc.empty() && ++esc_age > 30) {
		if (esc.size() == 1) Tap(KBD_esc, 0);
		esc.clear();
	}

	if (client_fd < 0) return;
	ReadInput();
	if (client_fd < 0) return;
	if (ticks % 33 == 0) Render();   /* ~30 fps */
	Flush();
}

/* ------------------------------------------------------ DOSBox plumbing -- */

static TelnetConsole* g_console = 0;

static void TELNETCON_TickHandler(void) {
	if (g_console) g_console->Tick();
}

static void TELNETCON_Shutdown(Section* /*sec*/) {
	if (g_console) {
		TIMER_DelTickHandler(&TELNETCON_TickHandler);
		delete g_console;
		g_console = 0;
	}
}

void TELNETCON_Init(Section* sec) {
	Section_prop* s = static_cast<Section_prop*>(sec);
	TELNETCON_Shutdown(sec);
	if (s->Get_bool("enabled")) {
		g_console = new TelnetConsole(s->Get_int("port"), s->Get_bool("brightbg"));
		TIMER_AddTickHandler(&TELNETCON_TickHandler);
	}
	sec->AddDestroyFunction(&TELNETCON_Shutdown, true);
}
