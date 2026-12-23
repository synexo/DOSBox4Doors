/*
 *  doorserver.cpp - DOSBox4Doors: server mode and sysop commands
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
 *  Process layout (MULTIUSERDOSBOX.md §2): the server listens and accepts
 *  in a poll() loop and never starts SDL or emulation. Each connection is
 *  handled in a forked child (handshake, login, menu), which prepares a
 *  node and execs this same binary as a plain DOSBox. One process per node.
 */
#include "doorserver.h"
#include "doorsession.h"
#include "telnetcodec.h"
#include "textreplace.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <signal.h>
#include <poll.h>
#include <pwd.h>
#include <grp.h>
#include <termios.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/ioctl.h>
#include <ctype.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <algorithm>
#include <set>

namespace d4d {

/* ------------------------------------------------------------- helpers -- */

static long NowMs() {
	struct timeval tv;
	gettimeofday(&tv, 0);
	return tv.tv_sec * 1000L + tv.tv_usec / 1000;
}

static bool SendAll(int fd, const std::string& s) {
	size_t off = 0;
	while (off < s.size()) {
		ssize_t n = send(fd, s.data() + off, s.size() - off, MSG_NOSIGNAL);
		if (n > 0) { off += (size_t)n; continue; }
		if (n < 0 && errno == EINTR) continue;
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
			struct pollfd p; p.fd = fd; p.events = POLLOUT;
			if (poll(&p, 1, 2000) <= 0) return false;
			continue;
		}
		return false;
	}
	return true;
}

/* Send a one-line message, wait briefly so it is seen, then close. */
static void Reject(int fd, const std::string& msg) {
	SendAll(fd, "\r\n" + msg + "\r\n");
	shutdown(fd, SHUT_WR);
	struct pollfd p; p.fd = fd; p.events = POLLIN;
	long end = NowMs() + 1500;
	char buf[256];
	while (NowMs() < end && poll(&p, 1, 200) >= 0) {
		if (p.revents & POLLIN) { if (recv(fd, buf, sizeof(buf), 0) <= 0) break; }
	}
	close(fd);
}

static int Listen(const std::string& addr, int port, std::string& err) {
	struct sockaddr_in a;
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_port = htons((uint16_t)port);
	if (inet_pton(AF_INET, addr.c_str(), &a.sin_addr) != 1) { err = "bad address " + addr; return -1; }
	int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0) { err = strerror(errno); return -1; }
	int one = 1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	if (bind(fd, (struct sockaddr*)&a, sizeof(a)) < 0 || listen(fd, 32) < 0) {
		err = Format("%s:%d: %s", addr.c_str(), port, strerror(errno));
		close(fd);
		return -1;
	}
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	return fd;
}

static std::string PeerString(uint32_t a) {
	struct in_addr ia; ia.s_addr = htonl(a);
	char buf[32];
	inet_ntop(AF_INET, &ia, buf, sizeof(buf));
	return buf;
}

/* raw terminal for setup/test/attach */
static struct termios g_saved;
static bool g_rawTty = false;
static void TtyRestore() { if (g_rawTty) { tcsetattr(0, TCSANOW, &g_saved); g_rawTty = false; } }
static void TtyRaw() {
	if (!isatty(0)) return;
	if (tcgetattr(0, &g_saved) != 0) return;
	struct termios t = g_saved;
	cfmakeraw(&t);
	tcsetattr(0, TCSANOW, &t);
	g_rawTty = true;
	atexit(TtyRestore);
}

/* Copy between the terminal and fd until either side ends.
   Ctrl-] (0x1D) detaches. Returns when done. */
static void Pump(int fd, bool readOnly, pid_t child) {
	TtyRaw();
	char buf[8192];
	for (;;) {
		struct pollfd p[2];
		p[0].fd = fd; p[0].events = POLLIN; p[0].revents = 0;
		p[1].fd = 0; p[1].events = POLLIN; p[1].revents = 0;
		int r = poll(p, 2, 500);
		if (r < 0 && errno != EINTR) break;
		if (child > 0) {
			int st;
			if (waitpid(child, &st, WNOHANG) == child) {
				/* drain what is left */
				for (;;) {
					ssize_t n = recv(fd, buf, sizeof(buf), MSG_DONTWAIT);
					if (n <= 0) break;
					if (write(1, buf, (size_t)n) < 0) break;
				}
				break;
			}
		}
		if (r <= 0) continue;
		if (p[0].revents & (POLLIN | POLLHUP | POLLERR)) {
			ssize_t n = recv(fd, buf, sizeof(buf), 0);
			if (n <= 0) break;
			if (write(1, buf, (size_t)n) < 0) break;
		}
		if (p[1].revents & (POLLIN | POLLHUP)) {
			ssize_t n = read(0, buf, sizeof(buf));
			if (n <= 0) { if (child <= 0) break; else continue; }
			bool detach = false;
			for (ssize_t i = 0; i < n; i++) if (buf[i] == 0x1D) { n = i; detach = true; break; }
			if (!readOnly && n > 0) SendAll(fd, std::string(buf, (size_t)n));
			if (detach) break;
		}
	}
	TtyRestore();
}

/* --------------------------------------------------------------- args -- */

struct Args {
	std::string cmd;
	std::vector<std::string> pos;
	std::map<std::string, std::string> opt;
	std::set<std::string> flags;
	bool Has(const std::string& f) const { return flags.count(f) > 0; }
	std::string Get(const std::string& k, const std::string& def = "") const {
		std::map<std::string, std::string>::const_iterator it = opt.find(k);
		return it == opt.end() ? def : it->second;
	}
};

static const char* const kWithValue[] = { "-root", "-node", "-user", "-capture", "-dir", "-port", "-address", "-o", 0 };

static void ParseArgs(int argc, char* argv[], int first, Args& a) {
	for (int i = first; i < argc; i++) {
		std::string s = argv[i];
		bool val = false;
		for (int k = 0; kWithValue[k]; k++) if (s == kWithValue[k]) val = true;
		if (val && i + 1 < argc) { a.opt[s] = argv[++i]; continue; }
		if (s.size() > 1 && s[0] == '-') { a.flags.insert(s); continue; }
		a.pos.push_back(s);
	}
}

static int Usage() {
	printf(
"DOSBox4Doors - DOS door game server built on DOSBox 0.74-3\n"
"\n"
"usage: dosbox4doors COMMAND [options]      (or: dosbox -doors COMMAND ...)\n"
"\n"
"  init                 create config/, doors/, log/, run/ and a commented server.cfg\n"
"  serve                run the server in the foreground\n"
"  sniff [-port N]      show what a BBS sends in the rlogin handshake\n"
"  new NAME [-dir D]    write config/doors/NAME.cfg for doors/NAME\n"
"  setup NAME [-force]  open the door's DOS machine in this terminal (runs setup=)\n"
"  test NAME [-node N] [-user \"A B\"] [-capture F] [-keep]\n"
"                       play the door in this terminal as a caller would\n"
"  check [NAME]         validate the configuration\n"
"  who                  list active nodes\n"
"  attach N [-ro]       see and control node N (Ctrl-] detaches)\n"
"  kick N               end the session on node N\n"
"  replace NAME FILE [-o OUT]\n"
"                       try the replacement rules on a capture\n"
"\n"
"Options for every command: -root DIR (default $DOSBOX4DOORS, else the current\n"
"directory). Anything else on the command line runs plain DOSBox.\n");
	return 1;
}

static bool LoadOrComplain(ServerCfg& cfg) {
	if (!LoadServerCfg(cfg)) {
		for (size_t i = 0; i < cfg.errors.size(); i++) fprintf(stderr, "error: %s\n", cfg.errors[i].c_str());
		return false;
	}
	return true;
}

static bool RootRefused(const ServerCfg& cfg) {
	if (geteuid() != 0 || cfg.allowroot) return false;
	fprintf(stderr, "Refusing to run DOS nodes as root. Run as an ordinary user, set user= in [server]\n"
	                "(serve binds its ports, then switches to that user), or allowroot=yes for a container.\n");
	return true;
}

/* -------------------------------------------------------------- init/new -- */

static int CmdInit(ServerCfg& cfg) {
	const char* dirs[] = { "config", "config/doors", "doors", "log", "run", "data", 0 };
	for (int i = 0; dirs[i]; i++) MakeDirs(JoinPath(cfg.root, dirs[i]));
	if (!IsFile(cfg.file)) {
		WriteFile(cfg.file, DefaultServerCfgText());
		printf("wrote %s\n", cfg.file.c_str());
	} else printf("%s exists, not changed\n", cfg.file.c_str());
	printf("\nNext:\n"
	       "  1. unzip a door into %s/NAME/\n"
	       "  2. dosbox4doors new NAME       (writes config/doors/NAME.cfg)\n"
	       "  3. dosbox4doors setup NAME     (runs the door's own setup program)\n"
	       "  4. dosbox4doors test NAME      (play it in this terminal)\n"
	       "  5. dosbox4doors sniff, map the rlogin fields in server.cfg, then dosbox4doors serve\n",
	       cfg.doorsdir.c_str());
	return 0;
}

static int CmdNew(ServerCfg& cfg, const Args& a) {
	if (a.pos.empty()) return Usage();
	std::string name = a.pos[0];
	if (!ValidDoorName(name)) { fprintf(stderr, "door names are 1-8 characters A-Z 0-9 _ -\n"); return 1; }
	std::string dir = a.Get("-dir", name), found;
	if (!FindNoCase(cfg.doorsdir, dir, found) || !IsDir(JoinPath(cfg.doorsdir, found))) {
		fprintf(stderr, "doors/%s not found: unzip the door there first (or use -dir)\n", dir.c_str());
		return 1;
	}
	MakeDirs(JoinPath(cfg.cfgdir, "doors"));
	std::string path = JoinPath(JoinPath(cfg.cfgdir, "doors"), Lower(name) + ".cfg");
	if (Exists(path) && !a.Has("-force")) { fprintf(stderr, "%s exists (use -force to overwrite)\n", path.c_str()); return 1; }
	WriteFile(path, NewDoorCfgText(cfg, name, found));
	printf("wrote %s\n", path.c_str());
	printf("check run=, then: dosbox4doors setup %s, dosbox4doors test %s\n", Lower(name).c_str(), Lower(name).c_str());
	return 0;
}

/* -------------------------------------------------------------- rlogin -- */

/* Read the rlogin handshake: \0client-user\0server-user\0term/speed\0.
   Lenient: a missing leading NUL is accepted, and the third field is taken
   as complete after ~500 ms without data. */
static bool ReadHandshake(int fd, int timeoutSec, std::string f[3], std::string& err) {
	std::string buf;
	long deadline = NowMs() + timeoutSec * 1000L;
	long lastData = 0;
	for (;;) {
		/* parse what we have */
		std::string b = buf;
		if (!b.empty() && b[0] == 0) b.erase(0, 1);
		std::vector<std::string> parts;
		size_t pos = 0;
		int nuls = 0;
		while (pos <= b.size()) {
			size_t z = b.find('\0', pos);
			if (z == std::string::npos) { parts.push_back(b.substr(pos)); break; }
			parts.push_back(b.substr(pos, z - pos));
			nuls++;
			pos = z + 1;
		}
		if (nuls >= 3) { for (int i = 0; i < 3; i++) f[i] = parts[i]; return true; }
		if (nuls == 2 && lastData && NowMs() - lastData >= 500) {
			f[0] = parts[0]; f[1] = parts[1]; f[2] = parts.size() > 2 ? parts[2] : "";
			return true;
		}
		long now = NowMs();
		if (now >= deadline) { err = "handshake timeout"; return false; }
		if (buf.size() > 1024) { err = "handshake too long"; return false; }
		struct pollfd p; p.fd = fd; p.events = POLLIN;
		long wait = deadline - now;
		if (nuls == 2) wait = std::min(wait, 500 - (now - lastData) + 5);
		int r = poll(&p, 1, (int)std::max(1L, wait));
		if (r < 0 && errno == EINTR) continue;
		if (r <= 0) continue;
		char c[256];
		ssize_t n = recv(fd, c, sizeof(c), 0);
		if (n <= 0) { err = "connection closed during handshake"; return false; }
		buf.append(c, (size_t)n);
		lastData = NowMs();
	}
}

static std::string Printable(const std::string& s) {
	std::string o;
	for (size_t i = 0; i < s.size(); i++) {
		unsigned char c = (unsigned char)s[i];
		if (c >= 0x20 && c < 0x7F && c != '"') o += (char)c;
		else o += Format("\\x%02X", c);
	}
	return o;
}

static void RloginChild(ServerCfg& cfg, const RloginCfg& lc, int fd, const std::string& peer) {
	std::string f[3], err;
	std::string lname = lc.name.empty() ? "rlogin" : "rlogin." + Lower(lc.name);
	if (!ReadHandshake(fd, lc.handshaketimeout, f, err)) {
		Log("%s: %s from %s", lname.c_str(), err.c_str(), peer.c_str());
		close(fd);
		_exit(0);
	}
	SendAll(fd, std::string(1, '\0'));
	bool clientLoggable = lc.client.Has("user");
	Identity id;
	if (!ParseIdentity(f, lc, id, err)) {
		/* the client-user field may hold a password: never logged unless mapped to %user% */
		Log("%s: rejected %s: %s (client-user %s, server-user \"%s\", terminal \"%s\")", lname.c_str(), peer.c_str(),
		    err.c_str(), clientLoggable ? ("\"" + Printable(f[0]) + "\"").c_str() : "not logged",
		    Printable(f[1]).c_str(), Printable(f[2]).c_str());
		Reject(fd, "Sorry, the door server didn't understand the request.");
		_exit(0);
	}
	std::vector<DoorCfg> doors = LoadAllDoors(cfg);
	const DoorCfg* d = FindDoor(doors, id.door);
	if (!d || !d->ok) {
		Log("%s: rejected %s: %s door '%s'", lname.c_str(), peer.c_str(), d ? "disabled" : "unknown", Printable(id.door).c_str());
		Reject(fd, "Sorry, that door is not available.");
		_exit(0);
	}
	SessionReq req;
	req.door = d;
	req.user = SanitizeUser(id.user);
	if (req.user.empty()) { Log("%s: rejected %s: empty user name", lname.c_str(), peer.c_str()); Reject(fd, "No user name."); _exit(0); }
	if (!id.node.empty() && lc.nodemode != "assign") {
		long n;
		if (!ParseInt(id.node, n) || n < 1) { Log("%s: rejected %s: bad node '%s'", lname.c_str(), peer.c_str(), Printable(id.node).c_str()); Reject(fd, "Bad node number."); _exit(0); }
		req.wantNode = (int)n;
	}
	req.listener = lname;
	req.protocol = "raw";
	req.termSetting = lc.terminal;
	std::string term = f[2];
	size_t sl = term.find('/');
	req.termHint = term.substr(0, sl);
	req.peer = peer;
	req.fd = fd;
	Session s;
	std::string msg;
	if (!PrepareSession(cfg, req, s, msg)) {
		Log("%s: rejected %s for %s: %s", lname.c_str(), req.user.c_str(), d->name.c_str(), msg.c_str());
		Reject(fd, msg);
		_exit(0);
	}
	ExecNode(cfg, req, s);
	_exit(127);
}

/* --------------------------------------------------------------- telnet -- */

class TelnetLine {
public:
	TelnetLine(int f) : fd(f), escState(0) {}
	int fd;
	TelnetCodec codec;
	std::string pending;
	int escState;
	bool Read(long waitMs) {
		struct pollfd p; p.fd = fd; p.events = POLLIN;
		int r = poll(&p, 1, (int)waitMs);
		if (r <= 0) return r == 0;
		uint8_t buf[512];
		ssize_t n = recv(fd, buf, sizeof(buf), 0);
		if (n <= 0) return false;
		std::string data, reply;
		codec.Decode(buf, (size_t)n, data, reply);
		if (!reply.empty()) SendAll(fd, reply);
		pending += data;
		return true;
	}
	bool Send(const std::string& s) { std::string o; TelnetCodec::Escape(s.data(), s.size(), o); return SendAll(fd, o); }
	/* line input with echo; false on hangup/timeout */
	bool GetLine(std::string& out, size_t maxlen, long timeoutMs, bool digitsOnly = false) {
		out.clear();
		long end = NowMs() + timeoutMs;
		for (;;) {
			while (!pending.empty()) {
				unsigned char c = (unsigned char)pending[0];
				pending.erase(0, 1);
				if (escState == 1) { escState = (c == '[' || c == 'O') ? 2 : 0; continue; }
				if (escState == 2) { if (c >= 0x40 && c <= 0x7E) escState = 0; continue; }
				if (c == 27) { escState = 1; continue; }
				if (c == '\r' || c == '\n') { Send("\r\n"); return true; }
				if (c == 8 || c == 127) { if (!out.empty()) { out.erase(out.size() - 1); Send("\b \b"); } continue; }
				if (c < 0x20) continue;
				if (digitsOnly && !(c >= '0' && c <= '9') && c != 'q' && c != 'Q') continue;
				if (out.size() >= maxlen) continue;
				out += (char)c;
				Send(std::string(1, (char)c));
			}
			long left = end - NowMs();
			if (left <= 0) return false;
			if (!Read(std::min(left, 1000L))) return false;
		}
	}
};

static volatile sig_atomic_t g_childTerm = 0;
static void OnChildTerm(int) { g_childTerm = 1; }

static std::string GuestName(const ServerCfg& cfg) {
	std::vector<SessionInfo> act = ActiveSessions(cfg);
	for (int i = 1; i < 1000; i++) {
		std::string n = i == 1 ? "GUEST" : Format("GUEST%d", i);
		bool used = false;
		for (size_t k = 0; k < act.size(); k++) if (IEquals(act[k].user, n)) used = true;
		if (!used) return n;
	}
	return "GUEST";
}

static void TelnetChild(ServerCfg& cfg, int fd, const std::string& peer) {
	signal(SIGTERM, OnChildTerm);
	signal(SIGINT, SIG_IGN);
	signal(SIGHUP, SIG_IGN);
	TelnetLine tl(fd);
	SendAll(fd, tl.codec.Start());
	/* give the client a moment to answer TTYPE / NAWS */
	long end = NowMs() + 1500;
	while (NowMs() < end && !(tl.codec.ttypeDone && tl.codec.nawsDone)) {
		if (!tl.Read(100)) { close(fd); _exit(0); }
		if (!tl.codec.spoke && NowMs() > end - 1000) break;   /* not a telnet client */
	}
	tl.pending.clear();
	std::string profile = ChooseProfile("auto", cfg.telnet.terminal, tl.codec.ttype);
	bool utf8 = profile == "utf8";
	std::string bbsname = cfg.bbs["name"];
	tl.Send("\r\n" + (utf8 ? bbsname : Utf8ToCp437(bbsname)) + " - door server\r\n\r\n");

	std::string user;
	if (cfg.telnet.login == "guest") user = GuestName(cfg);
	else {
		for (int tries = 0; tries < 3 && user.empty(); tries++) {
			tl.Send("Your name: ");
			std::string line;
			if (!tl.GetLine(line, 35, 60000)) { close(fd); _exit(0); }
			user = SanitizeUser(line);
			if (Upper(user) == "SYSOP") { tl.Send("That name is reserved.\r\n"); user.clear(); }
		}
		if (user.empty()) { Reject(fd, "Goodbye."); _exit(0); }
	}
	Log("telnet: %s logged in as %s", peer.c_str(), user.c_str());

	for (;;) {
		if (g_childTerm) break;
		std::vector<DoorCfg> doors = LoadAllDoors(cfg);
		const DoorCfg* pick = 0;
		if (cfg.telnet.door != "menu") {
			pick = FindDoor(doors, cfg.telnet.door);
			if (!pick || !pick->ok) { Reject(fd, "Sorry, the door is not available."); _exit(0); }
		} else {
			std::vector<const DoorCfg*> menu;
			for (size_t i = 0; i < doors.size(); i++) if (doors[i].ok && doors[i].menu) menu.push_back(&doors[i]);
			tl.Send("\r\nDoors:\r\n\r\n");
			for (size_t i = 0; i < menu.size(); i++)
				tl.Send(Format("  %2d  ", (int)i + 1) + (utf8 ? menu[i]->title : Utf8ToCp437(menu[i]->title)) + "\r\n");
			if (menu.empty()) tl.Send("  (none)\r\n");
			tl.Send("\r\n   Q  Quit\r\n\r\nYour choice: ");
			std::string line;
			if (!tl.GetLine(line, 3, 300000, true)) break;
			if (Upper(Trim(line)) == "Q") break;
			long n;
			if (!ParseInt(line, n) || n < 1 || n > (long)menu.size()) continue;
			pick = menu[n - 1];
		}
		/* run the door in a node; this process keeps the socket and waits */
		SessionReq req;
		req.door = pick;
		req.user = user;
		req.listener = "telnet";
		req.protocol = "telnet";
		req.termSetting = cfg.telnet.terminal;
		req.termHint = tl.codec.ttype;
		req.negotiated = true;
		req.cols = tl.codec.cols;
		req.rows = tl.codec.rows;
		req.peer = peer;
		req.fd = fd;
		pid_t pid = fork();
		if (pid == 0) {
			signal(SIGTERM, SIG_DFL);
			Session s;
			std::string msg;
			if (!PrepareSession(cfg, req, s, msg)) {
				Log("telnet: %s can't enter %s: %s", user.c_str(), pick->name.c_str(), msg.c_str());
				tl.Send("\r\n" + msg + "\r\n");
				_exit(3);
			}
			ExecNode(cfg, req, s);
			_exit(127);
		}
		if (pid < 0) break;
		int st = 0;
		for (;;) {
			pid_t r = waitpid(pid, &st, 0);
			if (r == pid) break;
			if (r < 0 && errno == EINTR) {
				if (g_childTerm) { kill(pid, SIGTERM); }
				continue;
			}
			break;
		}
		/* the node is gone: clean up its session */
		SweepSessions(cfg);
		if (g_childTerm) break;
		/* still connected? */
		char c;
		ssize_t n = recv(fd, &c, 1, MSG_PEEK | MSG_DONTWAIT);
		if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) { close(fd); _exit(0); }
		tl.pending.clear();
		/* discard anything typed during the door's last moments */
		while (tl.Read(50) && !tl.pending.empty()) tl.pending.clear();
		tl.Send("\x1b[0m\r\n");
		if (cfg.telnet.door != "menu") break;
	}
	Reject(fd, "Goodbye.");
	_exit(0);
}

/* ------------------------------------------------------------- IPX relay -- */

/* Speaks the protocol of DOSBox's own IPX server (ipxserver.cpp) on UDP:
   30-byte IPX header; a packet to socket 2 with destination host 0 is a
   registration, answered with an ack that tells the client its address.
   One relay per door, so different doors don't see each other's traffic. */
struct IpxRelay {
	std::string door;
	int fd, port;
	std::vector<struct sockaddr_in> clients;
};

static uint16_t Rd16(const uint8_t* p) { return (uint16_t)((p[0] << 8) | p[1]); }

static void IpxHandle(IpxRelay& r) {
	uint8_t buf[2048];
	struct sockaddr_in from;
	socklen_t fl = sizeof(from);
	ssize_t n = recvfrom(r.fd, buf, sizeof(buf), 0, (struct sockaddr*)&from, &fl);
	if (n < 30) return;
	/* header: 0 checksum, 2 length, 4 transControl, 5 type,
	   6 dest net(4) host(4) port(2) socket(2), 18 src net(4) host(4) port(2) socket(2) */
	const uint8_t* dhost = buf + 10;
	uint16_t dsock = Rd16(buf + 16);
	bool regist = dsock == 2 && !dhost[0] && !dhost[1] && !dhost[2] && !dhost[3];
	if (regist) {
		bool known = false;
		for (size_t i = 0; i < r.clients.size(); i++)
			if (r.clients[i].sin_addr.s_addr == from.sin_addr.s_addr && r.clients[i].sin_port == from.sin_port) known = true;
		if (!known) { r.clients.push_back(from); Log("ipx %s: node connected from port %d", r.door.c_str(), ntohs(from.sin_port)); }
		uint8_t ack[30];
		memset(ack, 0, sizeof(ack));
		ack[0] = 0xFF; ack[1] = 0xFF;
		ack[2] = 0; ack[3] = 30;
		memcpy(ack + 10, &from.sin_addr.s_addr, 4);
		memcpy(ack + 14, &from.sin_port, 2);
		ack[16] = 0; ack[17] = 2;
		ack[21] = 1;                       /* src network 1 */
		struct sockaddr_in me;
		socklen_t ml = sizeof(me);
		getsockname(r.fd, (struct sockaddr*)&me, &ml);
		memcpy(ack + 22, &me.sin_addr.s_addr, 4);
		memcpy(ack + 26, &me.sin_port, 2);
		ack[28] = 0; ack[29] = 2;
		sendto(r.fd, ack, sizeof(ack), 0, (struct sockaddr*)&from, sizeof(from));
		return;
	}
	uint32_t dh; uint16_t dp;
	memcpy(&dh, buf + 10, 4); memcpy(&dp, buf + 14, 2);
	uint32_t sh; uint16_t sp;
	memcpy(&sh, buf + 22, 4); memcpy(&sp, buf + 26, 2);
	for (size_t i = 0; i < r.clients.size(); i++) {
		const struct sockaddr_in& c = r.clients[i];
		bool isSrc = c.sin_addr.s_addr == sh && c.sin_port == sp;
		if (dh == 0xFFFFFFFFu) { if (!isSrc) sendto(r.fd, buf, (size_t)n, 0, (const struct sockaddr*)&c, sizeof(c)); }
		else if (c.sin_addr.s_addr == dh && c.sin_port == dp) sendto(r.fd, buf, (size_t)n, 0, (const struct sockaddr*)&c, sizeof(c));
	}
}

/* --------------------------------------------------------------- serve -- */

static volatile sig_atomic_t g_stop = 0, g_reload = 0;
static int g_sigpipe[2] = { -1, -1 };
static void OnSignal(int sig) {
	if (sig == SIGTERM || sig == SIGINT) g_stop = 1;
	else if (sig == SIGHUP) g_reload = 1;
	int e = errno;
	if (g_sigpipe[1] >= 0) { char c = 1; if (write(g_sigpipe[1], &c, 1) < 0) {} }
	errno = e;
}

struct Child { pid_t pid; std::string listener; uint32_t ip; long start; };

struct Lsn { int fd; int kind; size_t idx; };   /* kind 0 rlogin, 1 telnet */

static bool DropPrivileges(const ServerCfg& cfg) {
	if (geteuid() != 0) return true;
	if (cfg.user.empty()) return cfg.allowroot;
	struct passwd* pw = getpwnam(cfg.user.c_str());
	if (!pw) { Log("user=%s: no such user", cfg.user.c_str()); return false; }
	/* our directories must stay usable by that user */
	const std::string dirs[] = { cfg.rundir, cfg.logdir, cfg.datadir };
	for (int i = 0; i < 3; i++) { MakeDirs(dirs[i]); if (chown(dirs[i].c_str(), pw->pw_uid, pw->pw_gid) != 0) {} }
	if (initgroups(pw->pw_name, pw->pw_gid) != 0 || setgid(pw->pw_gid) != 0 || setuid(pw->pw_uid) != 0) {
		Log("cannot switch to user %s: %s", cfg.user.c_str(), strerror(errno));
		return false;
	}
	Log("running as user %s", cfg.user.c_str());
	return true;
}

static int CmdServe(ServerCfg& cfg) {
	if (!LoadOrComplain(cfg)) return 1;
	if (geteuid() == 0 && cfg.user.empty() && !cfg.allowroot) { RootRefused(cfg); return 1; }
	MakeDirs(cfg.logdir);
	MakeDirs(cfg.rundir);
	LogOpen(JoinPath(cfg.logdir, "server.log"));
	Log("DOSBox4Doors server starting, root %s", cfg.root.c_str());

	/* check at start: a broken door is disabled and logged, others work */
	std::vector<DoorCfg> doors = LoadAllDoors(cfg);
	int okDoors = 0;
	for (size_t i = 0; i < doors.size(); i++) {
		if (doors[i].ok) { okDoors++; continue; }
		for (size_t k = 0; k < doors[i].errors.size(); k++) Log("door %s disabled: %s", doors[i].name.c_str(), doors[i].errors[k].c_str());
	}
	Log("%d door%s ready", okDoors, okDoors == 1 ? "" : "s");
	{
		std::string dbc = JoinPath(cfg.cfgdir, "dosbox.cfg"), t;
		if (ReadFile(dbc, t)) {
			IniFile ini; std::vector<std::string> errs;
			ParseIni(dbc, t, ini, errs, 0, "");
			for (size_t i = 0; i < ini.sections.size(); i++) {
				if (ini.sections[i].name == "autoexec") {
					Log("config/dosbox.cfg must not contain [autoexec]: DOSBox appends it to every node's. Not starting.");
					return 1;
				}
				if (!KnownDosboxSection(ini.sections[i].name)) {
					Log("config/dosbox.cfg:%d: unknown DOSBox section [%s]. Not starting.", ini.sections[i].line, ini.sections[i].name.c_str());
					return 1;
				}
			}
		}
	}

	/* listeners */
	std::vector<Lsn> lsn;
	for (size_t i = 0; i < cfg.rlogins.size(); i++) {
		const RloginCfg& r = cfg.rlogins[i];
		std::string nm = r.name.empty() ? "rlogin" : "rlogin." + Lower(r.name);
		if (!r.enabled) continue;
		bool user = r.client.Has("user") || r.server.Has("user") || r.term.Has("user");
		bool door = !r.door.empty() || r.client.Has("door") || r.server.Has("door") || r.term.Has("door");
		if (!user || !door) {
			Log("%s listener not opened: the rlogin fields are not mapped (%s%s%s missing). There is no default "
			    "layout: run 'dosbox4doors sniff', then set clientuser=, serveruser= and terminal= in [%s].",
			    nm.c_str(), user ? "" : "%user%", (!user && !door) ? " and " : "", door ? "" : "%door%", nm.c_str());
			continue;
		}
		std::string err;
		int fd = Listen(r.address, r.port, err);
		if (fd < 0) { Log("%s: cannot listen: %s", nm.c_str(), err.c_str()); return 1; }
		Lsn l; l.fd = fd; l.kind = 0; l.idx = i;
		lsn.push_back(l);
		Log("%s listening on %s:%d%s", nm.c_str(), r.address.c_str(), r.port,
		    r.allow.empty() ? " (loopback callers only: set allow= for other hosts)" : "");
	}
	if (cfg.telnet.enabled) {
		std::string err;
		int fd = Listen(cfg.telnet.address, cfg.telnet.port, err);
		if (fd < 0) { Log("telnet: cannot listen: %s", err.c_str()); return 1; }
		Lsn l; l.fd = fd; l.kind = 1; l.idx = 0;
		lsn.push_back(l);
		Log("telnet listening on %s:%d", cfg.telnet.address.c_str(), cfg.telnet.port);
	}
	if (lsn.empty()) { Log("no listener is open; nothing to do"); return 1; }

	/* IPX relays */
	std::vector<IpxRelay> ipx;
	if (cfg.ipxbase > 0) {
		int idx = 0;
		for (size_t i = 0; i < doors.size(); i++) {
			if (!doors[i].ipx || !doors[i].ok) continue;
			IpxRelay r;
			r.door = doors[i].name;
			r.port = cfg.ipxbase + idx++;
			r.fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
			struct sockaddr_in a;
			memset(&a, 0, sizeof(a));
			a.sin_family = AF_INET; a.sin_port = htons((uint16_t)r.port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
			if (r.fd < 0 || bind(r.fd, (struct sockaddr*)&a, sizeof(a)) != 0) {
				Log("ipx %s: cannot bind 127.0.0.1:%d: %s", r.door.c_str(), r.port, strerror(errno));
				if (r.fd >= 0) close(r.fd);
				continue;
			}
			ipx.push_back(r);
			Log("ipx relay for %s on 127.0.0.1:%d", r.door.c_str(), r.port);
		}
	}

	if (!DropPrivileges(cfg)) return 1;
	WriteDefaultCfg(cfg);

	/* after a crash: nodes still holding their lock are adopted, the rest cleaned */
	std::vector<SessionInfo> adopted = ActiveSessions(cfg);
	for (size_t i = 0; i < adopted.size(); i++)
		Log("adopted node %d (pid %ld, %s in %s)", adopted[i].node, adopted[i].pid, adopted[i].user.c_str(), adopted[i].door.c_str());
	SweepSessions(cfg);
	WriteStatus(cfg);

	if (pipe(g_sigpipe) == 0) {
		fcntl(g_sigpipe[0], F_SETFL, O_NONBLOCK); fcntl(g_sigpipe[1], F_SETFL, O_NONBLOCK);
		fcntl(g_sigpipe[0], F_SETFD, FD_CLOEXEC); fcntl(g_sigpipe[1], F_SETFD, FD_CLOEXEC);
	}
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = OnSignal;
	sigaction(SIGTERM, &sa, 0);
	sigaction(SIGINT, &sa, 0);
	sigaction(SIGHUP, &sa, 0);
	sigaction(SIGCHLD, &sa, 0);
	signal(SIGPIPE, SIG_IGN);

	std::vector<Child> children;
	std::map<uint32_t, std::vector<long> > accepts;   /* telnet rate limit */
	long lastSweep = NowMs();

	while (!g_stop) {
		std::vector<struct pollfd> pf;
		for (size_t i = 0; i < lsn.size(); i++) { struct pollfd p; p.fd = lsn[i].fd; p.events = POLLIN; p.revents = 0; pf.push_back(p); }
		for (size_t i = 0; i < ipx.size(); i++) { struct pollfd p; p.fd = ipx[i].fd; p.events = POLLIN; p.revents = 0; pf.push_back(p); }
		struct pollfd sp; sp.fd = g_sigpipe[0]; sp.events = POLLIN; sp.revents = 0; pf.push_back(sp);
		int r = poll(&pf[0], pf.size(), 1000);
		if (r < 0 && errno != EINTR) { Log("poll: %s", strerror(errno)); break; }
		if (pf.back().revents & POLLIN) { char b[64]; while (read(g_sigpipe[0], b, sizeof(b)) > 0) {} }

		/* reap */
		bool reaped = false;
		for (;;) {
			int st;
			pid_t pid = waitpid(-1, &st, WNOHANG);
			if (pid <= 0) break;
			reaped = true;
			for (size_t i = 0; i < children.size(); i++) {
				if (children[i].pid != pid) continue;
				if (WIFSIGNALED(st)) Log("pid %d (%s) ended by signal %d", (int)pid, children[i].listener.c_str(), WTERMSIG(st));
				children.erase(children.begin() + i);
				break;
			}
		}
		if (reaped || NowMs() - lastSweep > 5000) {
			SweepSessions(cfg);
			WriteStatus(cfg);
			lastSweep = NowMs();
		}
		if (g_reload) {
			g_reload = 0;
			ServerCfg n;
			SetRoot(n, cfg.root);
			if (LoadServerCfg(n)) {
				/* listeners stay as they are; settings for new sessions change */
				n.rlogins = cfg.rlogins;
				n.telnet.enabled = cfg.telnet.enabled; n.telnet.address = cfg.telnet.address; n.telnet.port = cfg.telnet.port;
				cfg = n;
				Log("configuration reloaded for new sessions");
			} else {
				for (size_t i = 0; i < n.errors.size(); i++) Log("reload: %s", n.errors[i].c_str());
				Log("reload failed; keeping the old configuration");
			}
		}
		if (r <= 0) continue;

		for (size_t i = 0; i < ipx.size(); i++)
			if (pf[lsn.size() + i].revents & POLLIN) IpxHandle(ipx[i]);

		for (size_t i = 0; i < lsn.size(); i++) {
			if (!(pf[i].revents & POLLIN)) continue;
			struct sockaddr_in a;
			socklen_t al = sizeof(a);
			int fd = accept4(lsn[i].fd, (struct sockaddr*)&a, &al, SOCK_CLOEXEC);
			if (fd < 0) continue;
			uint32_t ip = ntohl(a.sin_addr.s_addr);
			std::string peer = PeerString(ip);
			int one = 1;
			setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
			setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
			std::string lname;
			if (lsn[i].kind == 0) {
				const RloginCfg& rc = cfg.rlogins[lsn[i].idx];
				lname = rc.name.empty() ? "rlogin" : "rlogin." + Lower(rc.name);
				if (!CidrAllows(rc.allow, ip)) {
					Log("%s: refused %s (not in allow=)", lname.c_str(), peer.c_str());
					close(fd);
					continue;
				}
			} else {
				lname = "telnet";
				if (!CidrAllows(cfg.telnet.allow, ip)) {
					Log("telnet: refused %s (not in allow=)", peer.c_str());
					close(fd);
					continue;
				}
				int same = 0;
				for (size_t k = 0; k < children.size(); k++) if (children[k].ip == ip && children[k].listener == "telnet") same++;
				std::vector<long>& v = accepts[ip];
				long now = NowMs();
				while (!v.empty() && now - v.front() > 60000) v.erase(v.begin());
				if (same >= cfg.telnet.maxperip || (int)v.size() >= cfg.telnet.ratelimit) {
					Log("telnet: refused %s (per-address limit)", peer.c_str());
					SendAll(fd, "Too many connections from your address, please try again later.\r\n");
					close(fd);
					continue;
				}
				v.push_back(now);
			}
			if ((int)children.size() >= cfg.maxnodes + 8) {
				Log("%s: refused %s (server full)", lname.c_str(), peer.c_str());
				SendAll(fd, std::string(lsn[i].kind == 0 ? "\0" : "", lsn[i].kind == 0 ? 1 : 0) + "\r\nAll nodes are busy, please try again later.\r\n");
				close(fd);
				continue;
			}
			pid_t pid = fork();
			if (pid == 0) {
				/* child: drop the listeners, plain signals */
				for (size_t k = 0; k < lsn.size(); k++) close(lsn[k].fd);
				for (size_t k = 0; k < ipx.size(); k++) close(ipx[k].fd);
				close(g_sigpipe[0]); close(g_sigpipe[1]);
				g_sigpipe[0] = g_sigpipe[1] = -1;
				signal(SIGCHLD, SIG_DFL);
				signal(SIGTERM, SIG_DFL);
				signal(SIGINT, SIG_DFL);
				signal(SIGHUP, SIG_DFL);
				SetLogQuiet(true);
				fcntl(fd, F_SETFD, 0);
				if (lsn[i].kind == 0) RloginChild(cfg, cfg.rlogins[lsn[i].idx], fd, peer);
				else TelnetChild(cfg, fd, peer);
				_exit(0);
			}
			close(fd);
			if (pid > 0) {
				Child c; c.pid = pid; c.listener = lname; c.ip = ip; c.start = (long)time(0);
				children.push_back(c);
			}
		}
	}

	/* clean stop: end all nodes */
	Log("stopping: ending %d session%s", (int)children.size(), children.size() == 1 ? "" : "s");
	std::vector<SessionInfo> act = ActiveSessions(cfg);
	for (size_t i = 0; i < children.size(); i++) kill(children[i].pid, SIGTERM);
	for (size_t i = 0; i < act.size(); i++) if (act[i].pid > 1) kill((pid_t)act[i].pid, SIGTERM);
	long end = NowMs() + 5000;
	while (NowMs() < end) {
		while (waitpid(-1, 0, WNOHANG) > 0) {}
		if (ActiveSessions(cfg).empty()) {
			bool alive = false;
			for (size_t i = 0; i < children.size(); i++) if (kill(children[i].pid, 0) == 0) alive = true;
			if (!alive) break;
		}
		usleep(50000);
	}
	act = ActiveSessions(cfg);
	for (size_t i = 0; i < act.size(); i++) if (act[i].pid > 1) kill((pid_t)act[i].pid, SIGKILL);
	for (size_t i = 0; i < children.size(); i++) kill(children[i].pid, SIGKILL);
	while (waitpid(-1, 0, WNOHANG) > 0) {}
	usleep(100000);
	while (waitpid(-1, 0, WNOHANG) > 0) {}
	SweepSessions(cfg);
	WriteStatus(cfg);
	Log("stopped");
	return 0;
}

/* --------------------------------------------------------------- sniff -- */

static int CmdSniff(ServerCfg& cfg, const Args& a) {
	ServerCfg c = cfg;
	LoadServerCfg(c);
	int port = 5130;
	if (!c.rlogins.empty()) port = c.rlogins[0].port;
	std::string addr = c.rlogins.empty() ? "127.0.0.1" : c.rlogins[0].address;
	long v;
	if (ParseInt(a.Get("-port"), v)) port = (int)v;
	addr = a.Get("-address", addr);
	std::string err;
	int lfd = Listen(addr, port, err);
	if (lfd < 0) { fprintf(stderr, "cannot listen: %s\n", err.c_str()); return 1; }
	fcntl(lfd, F_SETFL, fcntl(lfd, F_GETFL) & ~O_NONBLOCK);
	printf("Waiting for one rlogin connection on %s:%d (Ctrl-C to stop)...\n", addr.c_str(), port);
	fflush(stdout);
	struct sockaddr_in sa;
	socklen_t sl = sizeof(sa);
	int fd = accept(lfd, (struct sockaddr*)&sa, &sl);
	close(lfd);
	if (fd < 0) return 1;
	std::string f[3];
	if (!ReadHandshake(fd, 15, f, err)) { printf("%s\n", err.c_str()); close(fd); return 1; }
	SendAll(fd, std::string(1, '\0'));
	SendAll(fd, "\r\nDOSBox4Doors sniff: handshake received, see the sysop's terminal.\r\n");
	close(fd);
	std::vector<DoorCfg> doors = LoadAllDoors(c);
	const char* names[3] = { "client-user", "server-user", "terminal   " };
	printf("from %s\n", PeerString(ntohl(sa.sin_addr.s_addr)).c_str());
	for (int i = 0; i < 3; i++) {
		std::string note;
		/* a field (or a word in it) naming a door */
		std::string val = f[i];
		std::string w;
		for (size_t k = 0; k <= val.size(); k++) {
			char ch = k < val.size() ? val[k] : ' ';
			if (isalnum((unsigned char)ch) || ch == '_' || ch == '-') w += ch;
			else {
				if (!w.empty()) {
					const DoorCfg* d = FindDoor(doors, w);
					if (d && note.empty()) note = "  matches config/doors/" + Lower(d->name) + ".cfg";
				}
				w.clear();
			}
		}
		printf("%s  \"%s\"%s\n", names[i], Printable(f[i]).c_str(), note.c_str());
	}
	printf("\nType templates for these fields in [rlogin] of config/server.cfg, e.g.\n"
	       "  clientuser=%%user%%\n  serveruser=%%door%%\n"
	       "Tokens: %%user%% %%door%% %%node%% %%ignore%%; literal text between them must match.\n"
	       "examples/rlogin.txt has layouts other sysops have used.\n");
	return 0;
}

/* ---------------------------------------------------------- setup/test -- */

static int RunLocal(ServerCfg& cfg, const Args& a, SessionKind kind) {
	if (a.pos.empty()) return Usage();
	if (!LoadOrComplain(cfg)) return 1;
	if (RootRefused(cfg)) return 1;
	std::vector<DoorCfg> doors = LoadAllDoors(cfg);
	const DoorCfg* d = FindDoor(doors, a.pos[0]);
	if (!d) { fprintf(stderr, "no door named %s in config/doors\n", a.pos[0].c_str()); return 1; }
	if (!d->ok) {
		for (size_t i = 0; i < d->errors.size(); i++) fprintf(stderr, "error: %s\n", d->errors[i].c_str());
		if (kind != SK_SETUP || !IsDir(JoinPath(cfg.doorsdir, d->dir))) return 1;
		fprintf(stderr, "(setup continues so you can fix the door)\n");
	}
	MakeDirs(cfg.logdir);
	LogOpen(JoinPath(cfg.logdir, "server.log"));
	SetLogQuiet(true);
	WriteDefaultCfg(cfg);
	SweepSessions(cfg);
	int sv[2];
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) { perror("socketpair"); return 1; }
	SessionReq req;
	req.door = d;
	req.user = SanitizeUser(a.Get("-user", kind == SK_SETUP ? "Sysop" : "Test User"));
	long n;
	if (ParseInt(a.Get("-node"), n)) req.wantNode = (int)n;
	req.listener = "local";
	req.protocol = "raw";
	req.termSetting = "utf8";
	const char* term = getenv("TERM");
	req.termHint = term ? term : "xterm";
	struct winsize ws;
	if (ioctl(0, TIOCGWINSZ, &ws) == 0) { req.cols = ws.ws_col; req.rows = ws.ws_row; }
	req.fd = sv[1];
	req.kind = kind;
	req.force = a.Has("-force");
	req.keep = a.Has("-keep");
	req.capture = a.Get("-capture");
	pid_t pid = fork();
	if (pid == 0) {
		close(sv[0]);
		Session s;
		std::string msg;
		if (!PrepareSession(cfg, req, s, msg)) { fprintf(stderr, "%s\n", msg.c_str()); _exit(3); }
		ExecNode(cfg, req, s);
		_exit(127);
	}
	close(sv[1]);
	if (pid < 0) { perror("fork"); return 1; }
	fprintf(stderr, "Starting %s %s... (Ctrl-] %s)\r\n", kind == SK_SETUP ? "setup for" : "test of", d->name.c_str(),
	        kind == SK_SETUP ? "ends the session" : "hangs up");
	Pump(sv[0], false, pid);
	shutdown(sv[0], SHUT_RDWR);
	close(sv[0]);
	int st = 0;
	waitpid(pid, &st, 0);
	usleep(100000);
	SweepSessions(cfg);
	int rc = WIFEXITED(st) ? WEXITSTATUS(st) : 1;
	if (rc == 3) return 1;
	fprintf(stderr, "\r\nSession ended. The node's log and last screen: log/ (see 'ls %s')\r\n", cfg.logdir.c_str());
	return 0;
}

/* ------------------------------------------------------ who/attach/kick -- */

static int CmdWho(ServerCfg& cfg) {
	LoadServerCfg(cfg);
	std::vector<SessionInfo> s = ActiveSessions(cfg);
	if (s.empty()) { printf("No active nodes.\n"); return 0; }
	printf("%-5s %-8s %-5s %-24s %-14s %-15s %s\n", "NODE", "DOOR", "DNODE", "USER", "VIA", "FROM", "SINCE");
	for (size_t i = 0; i < s.size(); i++) {
		time_t t = s[i].start;
		struct tm tm;
		localtime_r(&t, &tm);
		char ts[32];
		strftime(ts, sizeof(ts), "%H:%M:%S", &tm);
		printf("%-5d %-8s %-5d %-24s %-14s %-15s %s%s\n", s[i].node, s[i].door.c_str(), s[i].doornode,
		       Cp437ToUtf8(s[i].user).c_str(), s[i].listener.c_str(), s[i].peer.empty() ? "-" : s[i].peer.c_str(), ts,
		       s[i].kind == "caller" ? "" : (" (" + s[i].kind + ")").c_str());
	}
	return 0;
}

static int CmdAttach(ServerCfg& cfg, const Args& a) {
	LoadServerCfg(cfg);
	long n;
	if (a.pos.empty() || !ParseInt(a.pos[0], n)) return Usage();
	SessionInfo si;
	if (!ReadSessionInfo(cfg, (int)n, si) || !LockHeld(NodeLockPath(cfg, (int)n))) {
		fprintf(stderr, "node %ld is not active\n", n);
		return 1;
	}
	int fd = -1;
	std::string sock = JoinPath(cfg.rundir, Format("node%ld/CONSOLE", n));
	if (Exists(sock)) {
		fd = socket(AF_UNIX, SOCK_STREAM, 0);
		struct sockaddr_un un;
		memset(&un, 0, sizeof(un));
		un.sun_family = AF_UNIX;
		strncpy(un.sun_path, sock.c_str(), sizeof(un.sun_path) - 1);
		if (connect(fd, (struct sockaddr*)&un, sizeof(un)) != 0) { close(fd); fd = -1; }
	}
	if (fd < 0 && cfg.consolebase > 0) {
		fd = socket(AF_INET, SOCK_STREAM, 0);
		struct sockaddr_in in;
		memset(&in, 0, sizeof(in));
		in.sin_family = AF_INET;
		in.sin_port = htons((uint16_t)(cfg.consolebase + n));
		in.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		if (connect(fd, (struct sockaddr*)&in, sizeof(in)) != 0) { close(fd); fd = -1; }
	}
	if (fd < 0) { fprintf(stderr, "can't reach the console of node %ld\n", n); return 1; }
	fprintf(stderr, "Attached to node %ld (%s in %s)%s. Ctrl-] detaches.\r\n", n, Cp437ToUtf8(si.user).c_str(),
	        si.door.c_str(), a.Has("-ro") ? ", read-only" : "");
	Pump(fd, a.Has("-ro"), 0);
	close(fd);
	fprintf(stderr, "\r\nDetached.\r\n");
	return 0;
}

static int CmdKick(ServerCfg& cfg, const Args& a) {
	LoadServerCfg(cfg);
	long n;
	if (a.pos.empty() || !ParseInt(a.pos[0], n)) return Usage();
	SessionInfo si;
	if (!ReadSessionInfo(cfg, (int)n, si) || !LockHeld(NodeLockPath(cfg, (int)n))) {
		fprintf(stderr, "node %ld is not active\n", n);
		return 1;
	}
	if (si.pid <= 1 || kill((pid_t)si.pid, SIGTERM) != 0) { fprintf(stderr, "cannot signal pid %ld\n", si.pid); return 1; }
	long end = NowMs() + 5000;
	while (NowMs() < end && LockHeld(NodeLockPath(cfg, (int)n))) usleep(50000);
	if (LockHeld(NodeLockPath(cfg, (int)n))) { kill((pid_t)si.pid, SIGKILL); usleep(200000); }
	CleanupSession(cfg, (int)n, false);
	printf("node %ld ended\n", n);
	return 0;
}

/* ------------------------------------------------------------- replace -- */

static int CmdReplace(ServerCfg& cfg, const Args& a) {
	if (a.pos.size() < 2) return Usage();
	if (!LoadOrComplain(cfg)) return 1;
	std::vector<DoorCfg> doors = LoadAllDoors(cfg);
	const DoorCfg* d = FindDoor(doors, a.pos[0]);
	if (!d) { fprintf(stderr, "no door named %s\n", a.pos[0].c_str()); return 1; }
	std::string data;
	if (!ReadFile(a.pos[1], data)) { fprintf(stderr, "cannot read %s\n", a.pos[1].c_str()); return 1; }
	RuleSet rs;
	rs.vars["bbs"] = Utf8ToCp437(cfg.bbs["name"]);
	rs.vars["sysop"] = Utf8ToCp437(cfg.bbs["sysop"]);
	rs.vars["user"] = "Test User";
	rs.vars["node"] = "1";
	rs.vars["door"] = d->name;
	rs.vars["title"] = Utf8ToCp437(d->title);
	std::string err;
	int bad = 0;
	for (size_t i = 0; i < d->rules.size(); i++)
		if (!rs.Add(d->rules[i].text, Format("%s:%d", d->rules[i].file.c_str(), d->rules[i].line), err)) bad++;
	for (size_t i = 0; i < cfg.rules.size(); i++)
		if (!rs.Add(cfg.rules[i].text, Format("%s:%d", cfg.rules[i].file.c_str(), cfg.rules[i].line), err)) bad++;
	if (rs.Empty()) { printf("No replacement rules for %s.\n", d->name.c_str()); return 0; }
	std::string out = ReplaceStream(rs, data);
	if (a.Has("-split")) {
		/* the result must not depend on how the data is split into writes */
		int bad = 0;
		for (size_t cut = 0; cut <= data.size(); cut++) {
			StreamReplacer sr(&rs);
			std::string o;
			sr.Feed((const uint8_t*)data.data(), cut, o);
			sr.Feed((const uint8_t*)data.data() + cut, data.size() - cut, o);
			sr.Release(o);
			if (o != out) bad++;
		}
		StreamReplacer sr(&rs);
		std::string o;
		for (size_t i = 0; i < data.size(); i++) sr.Feed((const uint8_t*)data.data() + i, 1, o);
		sr.Release(o);
		if (o != out) bad++;
		printf("split check: %d of %lu splits differ\n", bad, (unsigned long)data.size() + 2);
		for (size_t i = 0; i < rs.rules.size(); i++) rs.rules[i].matches = 0;
		out = ReplaceStream(rs, data);
		if (bad) return 1;
	}
	printf("%s", rs.Report(false).c_str());
	printf("%lu bytes in, %lu bytes out\n", (unsigned long)data.size(), (unsigned long)out.size());
	if (!a.Get("-o").empty()) {
		if (!WriteFile(a.Get("-o"), out)) { fprintf(stderr, "cannot write %s\n", a.Get("-o").c_str()); return 1; }
		printf("wrote %s\n", a.Get("-o").c_str());
	}
	return bad ? 1 : 0;
}

} /* namespace d4d */

/* ---------------------------------------------------------- entry hook -- */

static const char* const kCommands[] = {
	"init", "serve", "sniff", "new", "setup", "test", "check", "who", "attach", "kick", "replace", "help", 0
};

bool DOORSERVER_Main(int argc, char* argv[], int* rc) {
	using namespace d4d;
	if (argc < 1) return false;
	std::string prog = argv[0];
	size_t sl = prog.find_last_of('/');
	if (sl != std::string::npos) prog = prog.substr(sl + 1);
	int first = 0;
	if (argc >= 2 && std::string(argv[1]) == "-doors") first = 2;
	else if (prog == "dosbox4doors") {
		if (argc < 2) { *rc = Usage(); return true; }
		first = 1;
	} else return false;
	if (first >= argc) { *rc = Usage(); return true; }
	std::string cmd = argv[first];
	bool known = false;
	for (int i = 0; kCommands[i]; i++) if (cmd == kCommands[i]) known = true;
	if (!known) {
		if (first == 2 || cmd[0] != '-') { fprintf(stderr, "unknown command '%s'\n", cmd.c_str()); *rc = Usage(); return true; }
		return false;   /* dosbox4doors -conf ...: plain DOSBox */
	}
	Args a;
	a.cmd = cmd;
	ParseArgs(argc, argv, first + 1, a);
	ServerCfg cfg;
	SetRoot(cfg, a.Get("-root"));
	if (cmd == "help") *rc = Usage();
	else if (cmd == "init") *rc = CmdInit(cfg);
	else if (cmd == "new") *rc = CmdNew(cfg, a);
	else if (cmd == "check") {
		int errs = CheckAll(cfg, a.pos.empty() ? "" : a.pos[0], true);
		*rc = errs ? 1 : 0;
	}
	else if (cmd == "serve") *rc = CmdServe(cfg);
	else if (cmd == "sniff") *rc = CmdSniff(cfg, a);
	else if (cmd == "setup") *rc = RunLocal(cfg, a, SK_SETUP);
	else if (cmd == "test") *rc = RunLocal(cfg, a, SK_TEST);
	else if (cmd == "who") *rc = CmdWho(cfg);
	else if (cmd == "attach") *rc = CmdAttach(cfg, a);
	else if (cmd == "kick") *rc = CmdKick(cfg, a);
	else if (cmd == "replace") *rc = CmdReplace(cfg, a);
	return true;
}
