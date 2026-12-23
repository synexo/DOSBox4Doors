/*
 *  callerlink.cpp - DOSBox4Doors: the caller link inside a node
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
 *  fossil:  door -> FOSSIL/UART -> doorlink -> replace (stream) --+
 *  console: video RAM -> telnet console renderer -----------------+
 *                                                                 v
 *                         charset -> telnet escaping -> send queue -> socket
 *  input:   socket -> telnet decoding -> doorlink, or key injection
 *
 *  Runs in DOSBox's 1 ms timer tick on the emulation thread, like the
 *  telnet console and the FOSSIL pump. All sockets are non-blocking.
 */
#include "dosbox.h"
#include "setup.h"
#include "control.h"
#include "timer.h"
#include "mem.h"

#include "callerlink.h"
#include "telnetcodec.h"
#include "textreplace.h"
#include "doorserver.h"
#include "dos_acl.h"

#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <sys/time.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>

static long MonoMs() {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static const size_t kTxLimit = 64 * 1024;   /* held-back THRE above this */

class CallerLink {
public:
	CallerLink(Section_prop* s, int fd);
	~CallerLink();
	void Tick();
	void End(const std::string& why);
	void Shutdown();

	int fd;
	bool telnet, console, connected, decided, utf8, ending, redraw;
	d4d::TelnetCodec codec;
	std::string termSetting, termHint, graphics;
	int cols, rows;
	std::string sendq, raw, rxq, conIn;
	size_t rxpos;
	d4d::RuleSet rules;
	d4d::StreamReplacer* rep;
	FILE* capture;
	long startMs, lastInMs, lastTxMs, hangupMs, noticeUntil;
	int grace, idleMin, limitMin;
	bool warnedTime, warnedIdle, endedByLimit;
	unsigned long cellCuts;

	void Recv();
	void Flush(long waitMs);
	void Decide();
	void Pipe(bool release);
	void Notice(const std::string& msg);
	void Hangup(const char* why);
	void LastScreen();
};

static CallerLink* g_link = 0;

CallerLink::CallerLink(Section_prop* s, int f)
	: fd(f), telnet(false), console(false), connected(true), decided(false), utf8(false),
	  ending(false), redraw(false), cols(0), rows(0), rxpos(0), rep(0), capture(0),
	  startMs(MonoMs()), lastInMs(MonoMs()), lastTxMs(0), hangupMs(0), noticeUntil(0),
	  grace(30), idleMin(0), limitMin(0), warnedTime(false), warnedIdle(false),
	  endedByLimit(false), cellCuts(0) {
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	fcntl(fd, F_SETFD, FD_CLOEXEC);
	int one = 1;
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
	console = std::string(s->Get_string("io")) == "console";
	telnet = std::string(s->Get_string("protocol")) == "telnet";
	termSetting = s->Get_string("terminal");
	termHint = s->Get_string("termhint");
	graphics = s->Get_string("graphics");
	grace = s->Get_int("hangupgrace");
	idleMin = s->Get_int("idletimeout");
	limitMin = s->Get_int("timelimit");
	cols = s->Get_int("cols");
	rows = s->Get_int("rows");
	if (telnet) {
		if (s->Get_bool("negotiated")) codec.AssumeNegotiated(termHint, cols, rows);
		else sendq += codec.Start();
	}
	std::string rf = s->Get_string("replace");
	if (!rf.empty()) {
		std::string data, err;
		if (d4d::ReadFile(rf, data)) {
			rules.Load(data, err);
			if (!err.empty()) LOG_MSG("DOORNODE: replacement rules: %s", err.c_str());
			LOG_MSG("DOORNODE: %u replacement rule%s", (unsigned)rules.rules.size(), rules.rules.size() == 1 ? "" : "s");
		}
	}
	rep = new d4d::StreamReplacer(&rules);
	std::string cap = s->Get_string("capture");
	if (!cap.empty()) {
		capture = fopen(cap.c_str(), "wb");
		if (!capture) LOG_MSG("DOORNODE: cannot write capture %s", cap.c_str());
	}
	if (!telnet || s->Get_bool("negotiated")) Decide();
	LOG_MSG("DOORNODE: caller link on fd %d, %s, %s mode", fd, telnet ? "telnet" : "raw",
	        console ? "console" : "fossil");
}

CallerLink::~CallerLink() {
	delete rep;
	if (capture) fclose(capture);
	if (fd >= 0) close(fd);
}

void CallerLink::Decide() {
	if (decided) return;
	std::string hint = telnet ? codec.ttype : termHint;
	std::string p;
	if (termSetting == "utf8" || termSetting == "ansi") p = termSetting;
	else {
		std::string h = d4d::Lower(hint);
		bool u = d4d::StartsWith(h, "xterm") || d4d::StartsWith(h, "linux") || d4d::StartsWith(h, "screen") ||
		         d4d::StartsWith(h, "tmux") || h.find("utf") != std::string::npos || d4d::StartsWith(h, "rxvt") ||
		         d4d::StartsWith(h, "alacritty") || d4d::StartsWith(h, "kitty") || d4d::StartsWith(h, "foot") ||
		         d4d::StartsWith(h, "gnome") || d4d::StartsWith(h, "konsole") || h == "vt220";
		p = u ? "utf8" : "ansi";
	}
	utf8 = p == "utf8";
	if (telnet) { cols = codec.cols; rows = codec.rows; }
	decided = true;
	LOG_MSG("DOORNODE: terminal \"%s\" -> %s profile%s", hint.c_str(), p.c_str(),
	        cols ? d4d::Format(", %dx%d", cols, rows).c_str() : "");
}

void CallerLink::Hangup(const char* why) {
	if (!connected) return;
	connected = false;
	hangupMs = MonoMs();
	LOG_MSG("DOORNODE: %s", why);
	shutdown(fd, SHUT_RDWR);
}

void CallerLink::Recv() {
	if (!connected) return;
	uint8_t buf[4096];
	for (int round = 0; round < 4; round++) {
		ssize_t n = recv(fd, buf, sizeof(buf), 0);
		if (n == 0) { Hangup("caller hung up"); return; }
		if (n < 0) {
			if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return;
			Hangup("connection lost"); return;
		}
		std::string data, reply;
		if (telnet) {
			codec.Decode(buf, (size_t)n, data, reply);
			sendq += reply;
			if (codec.nawsDone && codec.cols) { cols = codec.cols; rows = codec.rows; }
		} else data.assign((const char*)buf, (size_t)n);
		if (!data.empty()) {
			lastInMs = MonoMs();
			warnedIdle = false;
			if (console) conIn += data; else rxq += data;
		}
		if ((size_t)n < sizeof(buf)) return;
	}
}

void CallerLink::Flush(long waitMs) {
	long end = MonoMs() + waitMs;
	while (!sendq.empty() && fd >= 0) {
		ssize_t n = send(fd, sendq.data(), sendq.size(), MSG_NOSIGNAL);
		if (n > 0) { sendq.erase(0, (size_t)n); continue; }
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
			long left = end - MonoMs();
			if (left <= 0) return;
			struct pollfd p; p.fd = fd; p.events = POLLOUT;
			poll(&p, 1, (int)left);
			continue;
		}
		sendq.clear();
		Hangup("connection lost while sending");
		return;
	}
}

/* fossil mode: door bytes -> replacement -> charset -> telnet -> queue */
void CallerLink::Pipe(bool release) {
	if (!decided) return;
	std::string out;
	if (!raw.empty()) {
		if (capture) fwrite(raw.data(), 1, raw.size(), capture);
		rep->Feed((const uint8_t*)raw.data(), raw.size(), out);
		raw.clear();
	}
	if (release && rep->Holding()) rep->Release(out);
	if (out.empty()) return;
	std::string conv;
	if (utf8) conv = d4d::Cp437ToUtf8(out); else conv.swap(out);
	if (!connected) return;
	if (telnet) d4d::TelnetCodec::Escape(conv.data(), conv.size(), sendq);
	else sendq += conv;
}

void CallerLink::Notice(const std::string& msg) {
	if (!console || !connected) return;
	std::string m = utf8 ? msg : d4d::Utf8ToCp437(msg);
	int r = rows > 0 ? rows : 25;
	std::string s = d4d::Format("\x1b[%d;1H\x1b[0;1;37;41m", r > 25 ? 25 : r) + " " + m + " \x1b[0m\x07";
	if (telnet) d4d::TelnetCodec::Escape(s.data(), s.size(), sendq); else sendq += s;
	noticeUntil = MonoMs() + 4000;
}

void CallerLink::End(const std::string& why) {
	if (ending) return;
	ending = true;
	LOG_MSG("DOORNODE: ending the session: %s", why.c_str());
	Pipe(true);
	if (console && connected && !endedByLimit) {
		std::string m = "\r\n\x1b[0m" + why + "\r\n";
		if (telnet) d4d::TelnetCodec::Escape(m.data(), m.size(), sendq); else sendq += m;
	}
	Flush(2000);
	throw 1;    /* same clean exit as the killswitch */
}

void CallerLink::Tick() {
	long now = MonoMs();
	Recv();
	if (!decided && telnet && (codec.ttypeDone || now - startMs > 1500)) Decide();
	if (!console) Pipe(!raw.empty() ? false : (now - lastTxMs >= 30));
	if (rep->InZmodem() && now - lastTxMs > 10000) rep->EndZmodem();
	if (noticeUntil && now > noticeUntil) { noticeUntil = 0; redraw = true; }
	Flush(0);

	/* limits */
	if (connected && limitMin > 0) {
		long left = startMs + limitMin * 60000L - now;
		if (left <= 60000 && !warnedTime && console && limitMin > 1) {
			warnedTime = true;
			Notice("1 minute left in this session.");
		}
		if (left <= 0) {
			LOG_MSG("DOORNODE: time limit of %d minutes reached", limitMin);
			endedByLimit = true;
			if (console) { Notice("Your time is up. Goodbye."); Flush(1000); End("time limit reached"); }
			Hangup("time limit reached: treated as a hangup");
		}
	}
	if (connected && idleMin > 0) {
		long idle = now - lastInMs;
		if (idle >= (idleMin * 60000L) - 60000 && !warnedIdle && console && idleMin > 1) {
			warnedIdle = true;
			Notice("No input for a while: press a key or the session ends in 1 minute.");
		}
		if (idle >= idleMin * 60000L) {
			LOG_MSG("DOORNODE: no input for %d minutes", idleMin);
			endedByLimit = true;
			if (console) { Notice("No input. Goodbye."); Flush(1000); End("idle timeout"); }
			Hangup("idle timeout: treated as a hangup");
		}
	}
	/* hangup: console ends at once, fossil after the grace time */
	if (!connected) {
		if (console) End("caller hung up");
		else if (now - hangupMs >= grace * 1000L) End(d4d::Format("door still running %d s after the hangup", grace));
	}
}

void CallerLink::LastScreen() {
	uint8_t mode = real_readb(0x40, 0x49);
	if (!(mode <= 3 || mode == 7)) { LOG_MSG("DOORNODE: last screen: graphics mode %02Xh", mode); return; }
	int c = real_readw(0x40, 0x4A);
	int r = real_readb(0x40, 0x84) + 1;
	if (c < 40 || c > 132) c = 80;
	if (r < 25 || r > 60) r = 25;
	PhysPt base = (mode == 7 ? 0xB0000 : 0xB8000) + real_readw(0x40, 0x4E);
	std::string s = "----- last screen -----\n";
	int lastNonEmpty = -1;
	std::vector<std::string> lines;
	for (int y = 0; y < r; y++) {
		std::string l;
		for (int x = 0; x < c; x++) {
			uint8_t ch = (uint8_t)mem_readw(base + (y * c + x) * 2);
			l += (char)(ch ? ch : ' ');
		}
		size_t e = l.find_last_not_of(' ');
		l = e == std::string::npos ? "" : l.substr(0, e + 1);
		if (!l.empty()) lastNonEmpty = y;
		lines.push_back(d4d::Cp437ToUtf8(l));
	}
	for (int y = 0; y <= lastNonEmpty; y++) s += lines[y] + "\n";
	s += "-----------------------";
	printf("%s\n", s.c_str());
}

void CallerLink::Shutdown() {
	try { if (!console) Pipe(true); } catch (...) {}
	Flush(2000);
	LastScreen();
	if (!rules.Empty()) {
		std::string unused = rules.Report(true);
		if (!unused.empty()) printf("Replacement rules that never matched in this session:\n%s", unused.c_str());
		if (cellCuts) printf("Replacement text cut on screen %lu time(s) (counted per frame)\n", cellCuts);
	}
	fflush(stdout);
}

/* ------------------------------------------------------------------ API -- */

bool CALLERLINK_Active() { return g_link != 0; }
bool CALLERLINK_Connected() { return g_link && g_link->connected; }
bool CALLERLINK_Console() { return g_link && g_link->console; }

bool CALLERLINK_TxFull() {
	return g_link && g_link->connected && (g_link->sendq.size() + g_link->raw.size() > kTxLimit || !g_link->decided);
}

void CALLERLINK_TxByte(uint8_t b) {
	if (!g_link) return;
	g_link->raw += (char)b;
	g_link->lastTxMs = MonoMs();
	if (g_link->raw.size() >= 512) g_link->Pipe(false);
}

int CALLERLINK_RxByte() {
	if (!g_link || g_link->rxpos >= g_link->rxq.size()) return -1;
	uint8_t b = (uint8_t)g_link->rxq[g_link->rxpos++];
	if (g_link->rxpos >= g_link->rxq.size()) { g_link->rxq.clear(); g_link->rxpos = 0; }
	return b;
}

bool CALLERLINK_TermReady() { return g_link && g_link->decided; }
bool CALLERLINK_Utf8() { return g_link && g_link->utf8; }
int CALLERLINK_TermCols() { return g_link ? g_link->cols : 0; }
int CALLERLINK_TermRows() { return g_link ? g_link->rows : 0; }

void CALLERLINK_ConsoleSend(const std::string& s) {
	if (!g_link || !g_link->connected || s.empty()) return;
	if (g_link->capture) fwrite(s.data(), 1, s.size(), g_link->capture);
	if (g_link->telnet) d4d::TelnetCodec::Escape(s.data(), s.size(), g_link->sendq);
	else g_link->sendq += s;
}

size_t CALLERLINK_ConsolePending() { return g_link ? g_link->sendq.size() : 0; }

bool CALLERLINK_ConsoleRecv(std::string& in) {
	if (!g_link || g_link->conIn.empty()) return false;
	in.swap(g_link->conIn);
	g_link->conIn.clear();
	return true;
}

std::string CALLERLINK_Graphics() { return g_link ? g_link->graphics : "placeholder"; }
void CALLERLINK_End(const std::string& why) { if (g_link) g_link->End(why); }
bool CALLERLINK_TakeRedraw() {
	if (!g_link || !g_link->redraw) return false;
	g_link->redraw = false;
	return true;
}

void CALLERLINK_ReplaceCells(uint16_t* cells, int cols, int rows) {
	if (!g_link || g_link->rules.Empty() || g_link->rep->disabled) return;
	g_link->cellCuts += (unsigned long)d4d::ReplaceCells(g_link->rules, cells, cols, rows);
}

/* ------------------------------------------------------ DOSBox plumbing -- */

static void CALLERLINK_TickHandler(void) {
	if (g_link) g_link->Tick();
}

static void CALLERLINK_Shutdown(Section* /*sec*/) {
	if (!g_link) return;
	TIMER_DelTickHandler(&CALLERLINK_TickHandler);
	g_link->Shutdown();
	delete g_link;
	g_link = 0;
}

void CALLERLINK_Init(Section* sec) {
	Section_prop* s = static_cast<Section_prop*>(sec);
	sec->AddDestroyFunction(&CALLERLINK_Shutdown, false);
	if (!s->Get_bool("enabled")) return;
	ACL_Load(s->Get_string("acl"));
	/* the node log is a file: keep it current (last screen, crashes) */
	setvbuf(stdout, 0, _IOLBF, 0);
	int fd = -1;
	if (!control->cmdline->FindInt("-socket", fd, false) || fd < 0) {
		LOG_MSG("DOORNODE: no -socket given: caller link off");
		return;
	}
	g_link = new CallerLink(s, fd);
	TIMER_AddTickHandler(&CALLERLINK_TickHandler);
}
