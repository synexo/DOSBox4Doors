/*
 *  telnetcodec.h - DOSBox4Doors: telnet option negotiation and decoding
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
 *  The one telnet implementation, used by the server's login/menu child,
 *  the node's caller link and the sysop console. Plain C++.
 */
#ifndef DOSBOX4DOORS_TELNETCODEC_H
#define DOSBOX4DOORS_TELNETCODEC_H

#include <stdint.h>
#include <string>

namespace d4d {

class TelnetCodec {
public:
	TelnetCodec();
	/* Opening negotiation: WILL ECHO, WILL SGA, DO SGA, WILL/DO BINARY,
	   DO NAWS, DO TTYPE, DONT LINEMODE. */
	std::string Start();
	/* Options were negotiated by an earlier process on the same socket. */
	void AssumeNegotiated(const std::string& ttype, int cols, int rows);
	/* Decode received bytes: data bytes go to data, protocol replies to
	   reply (to be sent as is). CR NUL and CR LF become CR. */
	void Decode(const uint8_t* p, size_t n, std::string& data, std::string& reply);
	/* Double 0xFF bytes for sending. */
	static void Escape(const char* p, size_t n, std::string& out);

	std::string ttype;      /* terminal type reported, upper case as sent */
	int cols, rows;         /* NAWS, 0 if unknown */
	bool ttypeDone;         /* a TTYPE answer (or refusal) arrived */
	bool nawsDone;
	bool spoke;             /* the peer sent any telnet command */

private:
	enum { S_DATA, S_IAC, S_OPT, S_SB, S_SB_IAC };
	int st, verb;
	bool afterCR;
	std::string sb;
	bool us[256], him[256], askUs[256], askHim[256], refused[256];
	void Command(uint8_t verb, uint8_t opt, std::string& reply);
	void Sub(std::string& reply);
};

} /* namespace d4d */

#endif
