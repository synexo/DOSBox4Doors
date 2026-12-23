/*
 *  telnetcodec.cpp - DOSBox4Doors: telnet option negotiation and decoding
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
 *  Option state is tracked per side (ours and the peer's), and a request
 *  we sent ourselves is never answered again, so negotiation can't loop
 *  (the idea of RFC 1143, simplified to what a server needs).
 */
#include "telnetcodec.h"

#include <string.h>

namespace d4d {

enum {
	IAC = 255, DONT = 254, DO = 253, WONT = 252, WILL = 251, SB = 250, SE = 240,
	O_BINARY = 0, O_ECHO = 1, O_SGA = 3, O_TTYPE = 24, O_NAWS = 31, O_LINEMODE = 34
};

static bool WeSupport(int opt) { return opt == O_ECHO || opt == O_SGA || opt == O_BINARY; }
static bool HeSupports(int opt) { return opt == O_SGA || opt == O_BINARY || opt == O_NAWS || opt == O_TTYPE; }

TelnetCodec::TelnetCodec()
	: cols(0), rows(0), ttypeDone(false), nawsDone(false), spoke(false),
	  st(S_DATA), verb(0), afterCR(false) {
	memset(us, 0, sizeof(us)); memset(him, 0, sizeof(him));
	memset(askUs, 0, sizeof(askUs)); memset(askHim, 0, sizeof(askHim));
	memset(refused, 0, sizeof(refused));
}

static void Put(std::string& s, int a, int b) { s += (char)IAC; s += (char)a; s += (char)b; }

std::string TelnetCodec::Start() {
	std::string s;
	Put(s, WILL, O_ECHO);   askUs[O_ECHO] = true;
	Put(s, WILL, O_SGA);    askUs[O_SGA] = true;
	Put(s, DO, O_SGA);      askHim[O_SGA] = true;
	Put(s, WILL, O_BINARY); askUs[O_BINARY] = true;
	Put(s, DO, O_BINARY);   askHim[O_BINARY] = true;
	Put(s, DO, O_NAWS);     askHim[O_NAWS] = true;
	Put(s, DO, O_TTYPE);    askHim[O_TTYPE] = true;
	Put(s, DONT, O_LINEMODE);
	return s;
}

void TelnetCodec::AssumeNegotiated(const std::string& tt, int c, int r) {
	us[O_ECHO] = us[O_SGA] = us[O_BINARY] = true;
	him[O_SGA] = him[O_BINARY] = true;
	ttype = tt; cols = c; rows = r;
	ttypeDone = true; nawsDone = c > 0;
	/* we asked for these; a late answer must not be answered again */
	if (!tt.empty()) him[O_TTYPE] = true; else askHim[O_TTYPE] = true;
	if (c > 0) him[O_NAWS] = true; else askHim[O_NAWS] = true;
	spoke = true;
}

void TelnetCodec::Escape(const char* p, size_t n, std::string& out) {
	for (size_t i = 0; i < n; i++) {
		out += p[i];
		if ((uint8_t)p[i] == IAC) out += (char)IAC;
	}
}

void TelnetCodec::Command(uint8_t v, uint8_t opt, std::string& reply) {
	spoke = true;
	switch (v) {
	case DO:
		if (WeSupport(opt)) {
			if (!us[opt]) { us[opt] = true; if (!askUs[opt]) Put(reply, WILL, opt); }
			askUs[opt] = false;
		} else if (!refused[opt]) { refused[opt] = true; Put(reply, WONT, opt); }
		break;
	case DONT:
		if (us[opt]) { us[opt] = false; if (!askUs[opt]) Put(reply, WONT, opt); }
		askUs[opt] = false;
		break;
	case WILL:
		if (HeSupports(opt)) {
			if (!him[opt]) { him[opt] = true; if (!askHim[opt]) Put(reply, DO, opt); }
			askHim[opt] = false;
			if (opt == O_TTYPE && !ttypeDone) {
				reply += (char)IAC; reply += (char)SB; reply += (char)O_TTYPE; reply += (char)1;
				reply += (char)IAC; reply += (char)SE;
			}
		} else if (!refused[opt]) { refused[opt] = true; Put(reply, DONT, opt); }
		break;
	case WONT:
		if (him[opt] || askHim[opt]) {
			bool asked = askHim[opt];
			him[opt] = false; askHim[opt] = false;
			if (!asked) Put(reply, DONT, opt);
		}
		if (opt == O_TTYPE) ttypeDone = true;
		if (opt == O_NAWS) nawsDone = true;
		break;
	}
}

void TelnetCodec::Sub(std::string& reply) {
	(void)reply;
	if (sb.empty()) return;
	uint8_t opt = (uint8_t)sb[0];
	if (opt == O_NAWS && sb.size() >= 5) {
		cols = ((uint8_t)sb[1] << 8) | (uint8_t)sb[2];
		rows = ((uint8_t)sb[3] << 8) | (uint8_t)sb[4];
		nawsDone = true;
	} else if (opt == O_TTYPE && sb.size() >= 2 && sb[1] == 0) {
		if (!ttypeDone) {
			ttype = sb.substr(2);
			for (size_t i = 0; i < ttype.size(); i++)
				if ((uint8_t)ttype[i] < 0x20 || (uint8_t)ttype[i] > 0x7E) ttype[i] = '?';
			if (ttype.size() > 40) ttype.resize(40);
		}
		ttypeDone = true;
	}
}

void TelnetCodec::Decode(const uint8_t* p, size_t n, std::string& data, std::string& reply) {
	for (size_t i = 0; i < n; i++) {
		uint8_t b = p[i];
		switch (st) {
		case S_DATA:
			if (b == IAC) { st = S_IAC; break; }
			if (afterCR && (b == 0 || b == 10)) { afterCR = false; break; }
			afterCR = (b == 13);
			data += (char)b;
			break;
		case S_IAC:
			if (b == IAC) { st = S_DATA; afterCR = false; data += (char)IAC; }
			else if (b >= WILL && b <= DONT) { verb = b; st = S_OPT; }
			else if (b == SB) { sb.clear(); st = S_SB; spoke = true; }
			else { st = S_DATA; spoke = true; }
			break;
		case S_OPT:
			Command((uint8_t)verb, b, reply);
			st = S_DATA;
			break;
		case S_SB:
			if (b == IAC) st = S_SB_IAC;
			else if (sb.size() < 256) sb += (char)b;
			break;
		case S_SB_IAC:
			if (b == SE) { Sub(reply); st = S_DATA; }
			else { if (b == IAC && sb.size() < 256) sb += (char)IAC; st = S_SB; }
			break;
		}
	}
}

} /* namespace d4d */
