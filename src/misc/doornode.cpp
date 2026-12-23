/*
 *  doornode.cpp - DOSBox4Doors: preparing and cleaning up a node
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
 *  What a node sees (MULTIUSERDOSBOX.md §4):
 *
 *    C:\                 run/nodeN/c/            private
 *    C:\DOORS\<DIR>      -> doors/<dir>          shared by all nodes
 *    C:\DOORS\<LINK>     -> doors/<link>         only those named in link=
 *    C:\BBS\             private: drop files, RUN.BAT
 *    C:\BBS\NODE1..n     -> run/drop/<dir>/1..n  shared by nodes of this door
 *
 *  Locks (§7): flock on run/lock/node.N and run/lock/<dir>.N, taken here
 *  and inherited across exec, so they live exactly as long as the node.
 */
#include "doorsession.h"
#include "textreplace.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/resource.h>
#include <algorithm>

namespace d4d {

/* ---------------------------------------------------------------- locks -- */

std::string NodeLockPath(const ServerCfg& srv, int node) {
	return JoinPath(srv.rundir, Format("lock/node.%d", node));
}

std::string DoorLockPath(const ServerCfg& srv, const std::string& dir, int doornode) {
	return JoinPath(srv.rundir, Format("lock/%s.%d", Lower(dir).c_str(), doornode));
}

int TryLock(const std::string& path) {
	int fd = open(path.c_str(), O_RDWR | O_CREAT, 0644);       /* no O_CLOEXEC: inherited */
	if (fd < 0) return -1;
	if (flock(fd, LOCK_EX | LOCK_NB) != 0) { close(fd); return -1; }
	return fd;
}

bool LockHeld(const std::string& path) {
	if (!Exists(path)) return false;
	int fd = open(path.c_str(), O_RDWR | O_CLOEXEC);
	if (fd < 0) return false;
	bool held = flock(fd, LOCK_EX | LOCK_NB) != 0;
	close(fd);   /* releases our test lock */
	return held;
}

std::string SelfExe() {
	char buf[4096];
	ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
	if (n <= 0) return "dosbox";
	buf[n] = 0;
	return buf;
}

std::string ChooseProfile(const std::string& d, const std::string& l, const std::string& hint) {
	if (d == "ansi" || d == "utf8") return d;
	if (l == "ansi" || l == "utf8") return l;
	std::string h = Lower(hint);
	if (StartsWith(h, "xterm") || StartsWith(h, "linux") || StartsWith(h, "screen") ||
	    StartsWith(h, "tmux") || h.find("utf") != std::string::npos ||
	    StartsWith(h, "rxvt") || StartsWith(h, "alacritty") || StartsWith(h, "kitty") ||
	    StartsWith(h, "foot") || StartsWith(h, "gnome") || StartsWith(h, "konsole") || h == "vt220")
		return "utf8";
	return "ansi";
}

/* ------------------------------------------------------------ defaults -- */

bool WriteDefaultCfg(const ServerCfg& srv) {
	MakeDirs(srv.rundir);
	std::string t =
		"# Written by DOSBox4Doors at server start: built-in defaults for every node.\n"
		"# Don't edit; put extra settings in config/dosbox.cfg.\n"
		"[sdl]\nfullscreen=false\noutput=surface\npriority=normal,normal\nautolock=false\nwaitonerror=false\n"
		"[dosbox]\nmachine=svga_s3\nmemsize=16\n"
		"[render]\nframeskip=0\naspect=false\nscaler=none\n"
		"[cpu]\ncore=normal\ncputype=auto\ncycles=3000\n"
		"[mixer]\nnosound=true\n"
		"[midi]\nmpu401=none\nmididevice=none\n"
		"[sblaster]\nsbtype=none\n"
		"[gus]\ngus=false\n"
		"[speaker]\npcspeaker=false\ntandy=off\ndisney=false\n"
		"[joystick]\njoysticktype=none\n"
		"[serial]\nserial1=disabled\nserial2=disabled\nserial3=disabled\nserial4=disabled\n"
		"[dos]\nxms=true\nems=true\numb=true\nshare=true\n"
		"[ipx]\nipx=false\n"
		"[fossil]\nenabled=false\nrxbuffer=8192\ntxbuffer=8192\n";
	return WriteFile(JoinPath(srv.rundir, "default.cfg"), t);
}

/* ------------------------------------------------------- session files -- */

static std::string NodeDir(const ServerCfg& srv, int node) {
	return JoinPath(srv.rundir, Format("node%d", node));
}

static bool WriteSessionInfo(const std::string& path, const SessionInfo& si) {
	std::string t;
	t += Format("pid=%ld\nnode=%d\ndoornode=%d\nstart=%ld\n", si.pid, si.node, si.doornode, si.start);
	t += "door=" + si.door + "\ndir=" + si.dir + "\nuser=" + si.user + "\nlistener=" + si.listener +
	     "\npeer=" + si.peer + "\nkind=" + si.kind + "\n";
	for (size_t i = 0; i < si.copied.size(); i++) t += "copied=" + si.copied[i] + "\n";
	return WriteFile(path, t);
}

bool ReadSessionInfo(const ServerCfg& srv, int node, SessionInfo& si) {
	std::string t;
	if (!ReadFile(JoinPath(NodeDir(srv, node), "session"), t)) return false;
	si = SessionInfo();
	size_t pos = 0;
	while (pos < t.size()) {
		size_t nl = t.find('\n', pos);
		std::string l = t.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
		pos = nl == std::string::npos ? t.size() : nl + 1;
		size_t eq = l.find('=');
		if (eq == std::string::npos) continue;
		std::string k = l.substr(0, eq), v = l.substr(eq + 1);
		long n = 0;
		ParseInt(v, n);
		if (k == "pid") si.pid = n;
		else if (k == "node") si.node = (int)n;
		else if (k == "doornode") si.doornode = (int)n;
		else if (k == "start") si.start = n;
		else if (k == "door") si.door = v;
		else if (k == "dir") si.dir = v;
		else if (k == "user") si.user = v;
		else if (k == "listener") si.listener = v;
		else if (k == "peer") si.peer = v;
		else if (k == "kind") si.kind = v;
		else if (k == "copied") si.copied.push_back(v);
	}
	return si.node > 0;
}

static std::vector<int> SessionNodes(const ServerCfg& srv) {
	std::vector<int> nodes;
	std::vector<std::string> names = ListDir(srv.rundir);
	for (size_t i = 0; i < names.size(); i++) {
		long n;
		if (StartsWith(names[i], "node") && ParseInt(names[i].substr(4), n) && n > 0 &&
		    IsFile(JoinPath(JoinPath(srv.rundir, names[i]), "session")))
			nodes.push_back((int)n);
	}
	std::sort(nodes.begin(), nodes.end());
	return nodes;
}

std::vector<SessionInfo> ActiveSessions(const ServerCfg& srv) {
	std::vector<SessionInfo> out;
	std::vector<int> nodes = SessionNodes(srv);
	for (size_t i = 0; i < nodes.size(); i++) {
		SessionInfo si;
		if (ReadSessionInfo(srv, nodes[i], si) && LockHeld(NodeLockPath(srv, nodes[i]))) out.push_back(si);
	}
	return out;
}

void WriteStatus(const ServerCfg& srv) {
	std::vector<SessionInfo> s = ActiveSessions(srv);
	std::string t = "# node doornode door user listener peer start pid (written by the server)\n";
	for (size_t i = 0; i < s.size(); i++)
		t += Format("%d\t%d\t%s\t%s\t%s\t%s\t%ld\t%ld\n", s[i].node, s[i].doornode, s[i].door.c_str(),
		            s[i].user.c_str(), s[i].listener.c_str(), s[i].peer.c_str(), s[i].start, s[i].pid);
	WriteFile(JoinPath(srv.rundir, "status"), t);
}

/* -------------------------------------------------------------- cleanup -- */

static void DeleteCopied(const ServerCfg& srv, const SessionInfo& si) {
	std::string ddir = JoinPath(srv.doorsdir, si.dir);
	for (size_t i = 0; i < si.copied.size(); i++) {
		std::string found;
		if (FindNoCase(ddir, si.copied[i], found)) unlink(JoinPath(ddir, found).c_str());
	}
}

bool CleanupSession(const ServerCfg& srv, int node, bool haveNodeLock) {
	SessionInfo si;
	std::string nd = NodeDir(srv, node);
	if (!ReadSessionInfo(srv, node, si)) return false;
	int nl = -1;
	if (!haveNodeLock) {
		nl = TryLock(NodeLockPath(srv, node));
		if (nl < 0) return false;                /* the node still runs */
	}
	if (si.doornode > 0 && !si.dir.empty()) {
		int dl = TryLock(DoorLockPath(srv, si.dir, si.doornode));
		if (dl >= 0) {
			if (!srv.keepdrop) EmptyDir(JoinPath(srv.rundir, Format("drop/%s/%d", Lower(si.dir).c_str(), si.doornode)));
			DeleteCopied(srv, si);
			close(dl);
		}
	}
	if (srv.keepdrop) {
		rename(JoinPath(nd, "session").c_str(), JoinPath(nd, "session.old").c_str());
	} else {
		RemoveTree(nd);
	}
	Log("node %d: session ended (door %s, door node %d)", node, si.door.c_str(), si.doornode);
	if (nl >= 0) close(nl);
	return true;
}

void SweepSessions(const ServerCfg& srv) {
	std::vector<int> nodes = SessionNodes(srv);
	for (size_t i = 0; i < nodes.size(); i++) CleanupSession(srv, nodes[i], false);
}

/* ------------------------------------------------------------- prepare -- */

static void CloseLocks(Session& s) {
	if (s.nodeLock >= 0) close(s.nodeLock);
	if (s.doorLock >= 0) close(s.doorLock);
	s.nodeLock = s.doorLock = -1;
}

/* delete= entries: relative paths, wildcards in the last part */
static void DeleteFiles(const std::string& ddir, const std::vector<std::string>& pats) {
	for (size_t i = 0; i < pats.size(); i++) {
		std::string p = pats[i];
		std::string dir = ddir;
		size_t bs = p.find_last_of('\\');
		std::string name = p;
		bool ok = true;
		if (bs != std::string::npos) {
			std::string sub = p.substr(0, bs);
			name = p.substr(bs + 1);
			std::vector<std::string> parts = SplitList(sub, '\\');
			for (size_t k = 0; k < parts.size() && ok; k++) {
				std::string f;
				if (FindNoCase(dir, parts[k], f) && IsDir(JoinPath(dir, f))) dir = JoinPath(dir, f);
				else ok = false;
			}
		}
		if (!ok) continue;
		std::vector<std::string> files = ListDir(dir);
		for (size_t k = 0; k < files.size(); k++) {
			std::string full = JoinPath(dir, files[k]);
			if (WildMatch(name, files[k]) && IsFile(full)) {
				if (unlink(full.c_str()) == 0) Log("delete= removed %s", full.c_str());
			}
		}
	}
}

static std::string BatEscape(const std::string& s) {
	std::string o;
	for (size_t i = 0; i < s.size(); i++) {
		char c = s[i];
		if (c == '%' || c == '>' || c == '<' || c == '|' || c == '&' || c == '"' || (unsigned char)c < 0x20) continue;
		o += c;
	}
	return o;
}

static std::string SafeHint(const std::string& s) {
	std::string o;
	for (size_t i = 0; i < s.size() && o.size() < 40; i++) {
		char c = s[i];
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.')
			o += c;
	}
	return o;
}

bool PrepareSession(const ServerCfg& srv, SessionReq& req, Session& s, std::string& msg) {
	const DoorCfg& d = *req.door;
	MakeDirs(JoinPath(srv.rundir, "lock"));
	MakeDirs(JoinPath(srv.rundir, "drop"));
	MakeDirs(srv.logdir);

	/* serialise node assignment and delete= for this door directory */
	std::string startPath = JoinPath(srv.rundir, Format("lock/%s.start", Lower(d.dir).c_str()));
	int startFd = open(startPath.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
	if (startFd >= 0) flock(startFd, LOCK_EX);

	/* door node */
	s.doornode = 0;
	if (req.kind == SK_SETUP) {
		int busy = 0;
		for (int n = 1; n <= d.nodes; n++) if (LockHeld(DoorLockPath(srv, d.dir, n))) busy++;
		if (busy && !req.force) {
			msg = Format("%d caller%s in %s; setup refuses to run (use -force)", busy, busy == 1 ? " is" : "s are", d.name.c_str());
			if (startFd >= 0) close(startFd);
			return false;
		}
	}
	if (req.wantNode) {
		if (req.wantNode < 1 || req.wantNode > d.nodes) {
			msg = Format("%s has nodes 1 to %d, not %d.", d.title.c_str(), d.nodes, req.wantNode);
			if (startFd >= 0) close(startFd);
			return false;
		}
		s.doorLock = TryLock(DoorLockPath(srv, d.dir, req.wantNode));
		if (s.doorLock < 0) {
			msg = Format("Node %d of %s is in use, please try again later.", req.wantNode, d.title.c_str());
			if (startFd >= 0) close(startFd);
			return false;
		}
		s.doornode = req.wantNode;
	} else {
		for (int n = 1; n <= d.nodes && s.doornode == 0; n++) {
			s.doorLock = TryLock(DoorLockPath(srv, d.dir, n));
			if (s.doorLock >= 0) s.doornode = n;
		}
		if (s.doornode == 0) {
			if (req.kind == SK_SETUP && req.force) s.doornode = 1;
			else {
				msg = d.title + " is in use, please try again later.";
				if (startFd >= 0) close(startFd);
				return false;
			}
		}
	}
	/* server node: the same number if free, else the lowest free one */
	s.node = 0;
	if (s.doornode <= srv.maxnodes) {
		s.nodeLock = TryLock(NodeLockPath(srv, s.doornode));
		if (s.nodeLock >= 0) s.node = s.doornode;
	}
	for (int n = 1; n <= srv.maxnodes && s.node == 0; n++) {
		s.nodeLock = TryLock(NodeLockPath(srv, n));
		if (s.nodeLock >= 0) s.node = n;
	}
	if (s.node == 0) {
		msg = "All nodes are busy, please try again later.";
		CloseLocks(s);
		if (startFd >= 0) close(startFd);
		return false;
	}
	/* a previous session on this node that wasn't cleaned up yet */
	CleanupSession(srv, s.node, true);

	/* delete= only when nobody else is in this door */
	if (!d.del.empty()) {
		bool others = false;
		for (int n = 1; n <= d.nodes; n++)
			if (n != s.doornode && LockHeld(DoorLockPath(srv, d.dir, n))) others = true;
		if (!others) DeleteFiles(JoinPath(srv.doorsdir, d.dir), d.del);
	}
	if (startFd >= 0) close(startFd);

	/* the private C: tree */
	s.dir = NodeDir(srv, s.node);
	RemoveTree(s.dir);
	std::string c = JoinPath(s.dir, "c");
	std::string dosdir = Upper(d.dir);
	MakeDirs(JoinPath(c, "DOORS"));
	MakeDirs(JoinPath(c, "BBS"));
	std::vector<std::string> roots;   /* host directories this session may reach (ACL) */
	roots.push_back(AbsPath(c));
	std::string target = AbsPath(JoinPath(srv.doorsdir, d.dir));
	if (symlink(target.c_str(), JoinPath(JoinPath(c, "DOORS"), dosdir).c_str()) != 0) {
		msg = "Internal error preparing the node.";
		Log("node %d: symlink %s: %s", s.node, target.c_str(), strerror(errno));
		CloseLocks(s);
		return false;
	}
	roots.push_back(target);
	for (size_t i = 0; i < d.links.size(); i++) {
		std::string lt = AbsPath(JoinPath(srv.doorsdir, d.links[i]));
		if (IEquals(d.links[i], d.dir)) continue;
		symlink(lt.c_str(), JoinPath(JoinPath(c, "DOORS"), Upper(d.links[i])).c_str());
		roots.push_back(lt);
	}
	std::string dropBase = JoinPath(srv.rundir, Format("drop/%s", Lower(d.dir).c_str()));
	for (int n = 1; n <= d.nodes; n++) {
		std::string dn = JoinPath(dropBase, ToStr(n));
		MakeDirs(dn);
		std::string adn = AbsPath(dn);
		symlink(adn.c_str(), JoinPath(JoinPath(c, "BBS"), Format("NODE%d", n)).c_str());
		roots.push_back(adn);
	}
	std::string myDrop = JoinPath(dropBase, ToStr(s.doornode));
	EmptyDir(myDrop);

	/* drop files, in both places */
	DropInfo di;
	di.user = req.user;
	di.realname = req.user;
	di.usernum = UserNumber(srv, req.user);
	di.node = s.doornode;
	bool console = d.console || req.kind == SK_SETUP;
	di.comport = console ? 0 : 1;
	di.timelimit = d.timelimit > 0 ? d.timelimit : srv.timelimit;
	di.door = d.name;
	di.title = d.title;
	di.bbs = srv.bbs;
	for (std::map<std::string, std::string>::const_iterator it = d.bbs.begin(); it != d.bbs.end(); ++it)
		di.bbs[it->first] = it->second;
	std::vector<std::string> written;
	std::string err;
	if (!WriteDropFiles(JoinPath(c, "BBS"), di, d, written, err) ||
	    !WriteDropFiles(myDrop, di, d, written, err)) {
		msg = "Internal error preparing the node.";
		Log("node %d: drop files: %s", s.node, err.c_str());
		CloseLocks(s);
		return false;
	}

	/* RUN.BAT */
	std::string bat;
	bat += "@ECHO OFF\r\n";
	bat += Format("SET NODE=%d\r\n", s.doornode);
	bat += "SET DOOR=" + d.name + "\r\n";
	bat += "SET BBS=C:\\BBS\r\n";
	bat += Format("SET DROP=C:\\BBS\\NODE%d\r\n", s.doornode);
	bat += Format("SET COMPORT=%d\r\n", di.comport);
	bat += "SET USERNAME=" + BatEscape(req.user) + "\r\n";
	bat += "C:\r\n";
	bat += "CD \\DOORS\\" + dosdir + "\r\n";
	for (size_t i = 0; i < d.copydrop.size(); i++)
		bat += "COPY C:\\BBS\\" + d.copydrop[i] + " C:\\DOORS\\" + dosdir + " > NUL\r\n";
	if (d.hasBatch) {
		for (size_t i = 0; i < d.batch.size(); i++) bat += Utf8ToCp437(d.batch[i]) + "\r\n";
	} else {
		bat += "CALL " + Utf8ToCp437(d.run) + "\r\n";
	}
	WriteFile(JoinPath(JoinPath(c, "BBS"), "RUN.BAT"), bat);
	if (req.kind == SK_SETUP) {
		std::string sb = "@ECHO OFF\r\n";
		sb += Format("SET NODE=%d\r\nSET DOOR=%s\r\nSET BBS=C:\\BBS\r\nSET DROP=C:\\BBS\\NODE%d\r\nSET COMPORT=0\r\n",
		             s.doornode, d.name.c_str(), s.doornode);
		sb += "C:\r\nCD \\DOORS\\" + dosdir + "\r\n";
		if (!d.setup.empty()) sb += "CALL " + Utf8ToCp437(d.setup) + "\r\n";
		WriteFile(JoinPath(JoinPath(c, "BBS"), "SETUP.BAT"), sb);
	}

	/* replacement rules: the door's first, then the server's */
	std::string ruleFile;
	if (d.replace && (!d.rules.empty() || !srv.rules.empty()) && req.kind != SK_SETUP) {
		RuleSet rs;
		rs.vars["bbs"] = Utf8ToCp437(di.bbs["name"]);
		rs.vars["sysop"] = Utf8ToCp437(di.bbs["sysop"]);
		rs.vars["user"] = req.user;
		rs.vars["node"] = ToStr(s.doornode);
		rs.vars["door"] = d.name;
		rs.vars["title"] = Utf8ToCp437(d.title);
		for (size_t i = 0; i < d.rules.size(); i++)
			rs.Add(d.rules[i].text, Format("%s:%d", d.rules[i].file.c_str(), d.rules[i].line), err);
		for (size_t i = 0; i < srv.rules.size(); i++)
			rs.Add(srv.rules[i].text, Format("%s:%d", srv.rules[i].file.c_str(), srv.rules[i].line), err);
		ruleFile = AbsPath(s.dir) + "/REPLACE.RUL";
		WriteFile(ruleFile, rs.Serialize());
	}

	/* access control */
	std::string aclFile;
	bool anyAcl = false;
	AclProfile acl = BuildAcl(srv, d, req.listener, console, req.user, anyAcl);
	if (anyAcl && req.kind != SK_SETUP) {
		std::string t = Format("default %d\n", acl.def == ACC_UNSET ? ACC_WRITE : acl.def);
		for (size_t i = 0; i < acl.rules.size(); i++)
			t += Format("rule %d %s\n", acl.rules[i].access, acl.rules[i].path.c_str());
		for (size_t i = 0; i < d.mounts.size(); i++) roots.push_back(AbsPath(d.mounts[i].host));
		for (size_t i = 0; i < roots.size(); i++) t += "root " + roots[i] + "\n";
		aclFile = AbsPath(s.dir) + "/ACL.TXT";
		WriteFile(aclFile, t);
	}

	/* overlay */
	std::string o = "# Written by DOSBox4Doors for this session only.\n";
	o += Format("[cpu]\ncycles=%s\n", d.cycles.c_str());
	if (!console) o += "[serial]\nserial1=doorlink\n[fossil]\nenabled=true\nports=1\n";
	o += "[telnetconsole]\n";
	if (console || srv.consolebase > 0) o += "enabled=true\n";
	else o += "enabled=true\n";
	if (srv.consolebase > 0) o += Format("port=%d\n", srv.consolebase + s.node);
	else o += "port=0\nsocket=" + AbsPath(s.dir) + "/CONSOLE\n";
	o += "brightbg=true\n";
	bool ipx = d.ipx && srv.ipxbase > 0;
	if (ipx) o += "[ipx]\nipx=true\n";
	std::string profile = ChooseProfile(d.terminal, req.termSetting, req.termHint);
	o += "[doornode]\nenabled=true\n";
	o += std::string("io=") + (console ? "console" : "fossil") + "\n";
	o += "protocol=" + req.protocol + "\n";
	o += "terminal=" + (d.terminal == "auto" && req.termSetting != "auto" && !req.termSetting.empty() ? req.termSetting : d.terminal) + "\n";
	o += "termhint=" + SafeHint(req.termHint) + "\n";
	o += std::string("negotiated=") + (req.negotiated ? "true" : "false") + "\n";
	o += Format("cols=%d\nrows=%d\n", req.cols, req.rows);
	o += Format("hangupgrace=%d\n", srv.hangupgrace);
	int idle = d.idletimeout >= 0 ? d.idletimeout : srv.idletimeout;
	if (req.kind != SK_CALLER) idle = 0;
	o += Format("idletimeout=%d\n", idle);
	o += Format("timelimit=%d\n", req.kind == SK_CALLER ? di.timelimit : 0);
	o += "graphics=" + d.graphics + "\n";
	o += "replace=" + ruleFile + "\n";
	o += "capture=" + (req.capture.empty() ? std::string() : AbsPath(req.capture)) + "\n";
	o += "acl=" + aclFile + "\n";
	o += Format("node=%d\ndoornode=%d\n", s.node, s.doornode);
	o += "door=" + d.name + "\n";
	o += std::string("keep=") + (req.keep || req.kind == SK_SETUP ? "true" : "false") + "\n";
	for (size_t i = 0; i < d.dosbox.size(); i++) {
		std::string k = d.dosbox[i].first;
		size_t dot = k.find('.');
		o += "[" + k.substr(0, dot) + "]\n" + k.substr(dot + 1) + "=" + d.dosbox[i].second + "\n";
	}
	o += "[autoexec]\n@echo off\n";
	o += "mount c \"" + AbsPath(c) + "\" > NUL\n";
	for (size_t i = 0; i < d.mounts.size(); i++)
		o += Format("mount %c \"%s\" > NUL\n", d.mounts[i].drive, d.mounts[i].host.c_str());
	if (ipx) {
		/* each IPX door gets its own relay port, in config order */
		std::vector<DoorCfg> all = LoadAllDoors(srv);
		int idx = 0, port = 0;
		for (size_t i = 0; i < all.size(); i++) {
			if (!all[i].ipx || !all[i].ok) continue;
			if (all[i].name == d.name) port = srv.ipxbase + idx;
			idx++;
		}
		if (port) o += Format("ipxnet connect 127.0.0.1 %d > NUL\n", port);
	}
	bool lock = srv.lockdown && req.kind == SK_CALLER;
	if (lock) o += "config -securemode > NUL\n";
	o += "c:\n";
	if (console) o += "cls\n";
	if (req.kind == SK_SETUP) {
		o += "CALL C:\\BBS\\SETUP.BAT\n";
		if (d.setup.empty()) o += "echo Door directory C:\\DOORS\\" + dosdir + ". Type EXIT when done; C:\\BBS\\RUN starts the door.\n";
		else o += "exit\n";
	} else {
		o += "CALL C:\\BBS\\RUN.BAT\n";
		if (!req.keep) o += "exit\n";
		else o += "echo The door has ended. Type EXIT to leave.\n";
	}
	s.overlay = JoinPath(s.dir, "node.cfg");
	WriteFile(s.overlay, o);

	/* session file (pid is ours, and stays the node's across exec) */
	SessionInfo si;
	si.pid = getpid(); si.node = s.node; si.doornode = s.doornode; si.start = (long)time(0);
	si.door = d.name; si.dir = d.dir; si.user = req.user; si.listener = req.listener; si.peer = req.peer;
	si.kind = req.kind == SK_SETUP ? "setup" : req.kind == SK_TEST ? "test" : "caller";
	if (req.kind == SK_CALLER || req.kind == SK_TEST) si.copied = d.copydrop;
	WriteSessionInfo(JoinPath(s.dir, "session"), si);
	Log("node %d: %s in %s (door node %d) via %s%s%s", s.node, Cp437ToUtf8(req.user).c_str(), d.name.c_str(),
	    s.doornode, req.listener.c_str(), req.peer.empty() ? "" : " from ", req.peer.c_str());
	return true;
}

void ExecNode(const ServerCfg& srv, const SessionReq& req, const Session& s) {
	std::string logp = JoinPath(srv.logdir, Format("node%d.log", s.node));
	int logfd = open(logp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
	/* close everything but the caller socket, the locks and the log */
	struct rlimit rl;
	int maxfd = 1024;
	if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY && rl.rlim_cur < 65536) maxfd = (int)rl.rlim_cur;
	int sock = req.fd;
	if (sock <= 2) { int n = fcntl(sock, F_DUPFD, 3); sock = n; }
	if (logfd >= 0) { dup2(logfd, 1); dup2(logfd, 2); if (logfd > 2) close(logfd); }
	int nul = open("/dev/null", O_RDONLY);
	if (nul >= 0) { dup2(nul, 0); if (nul > 2) close(nul); }
	for (int fd = 3; fd < maxfd; fd++)
		if (fd != sock && fd != s.nodeLock && fd != s.doorLock) close(fd);
	int fl = fcntl(sock, F_GETFD);
	if (fl >= 0) fcntl(sock, F_SETFD, fl & ~FD_CLOEXEC);

	/* plain default signal handling for the node */
	for (int sig = 1; sig < 32; sig++) signal(sig, SIG_DFL);
	sigset_t none;
	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, 0);
	setenv("SDL_VIDEODRIVER", "dummy", 1);
	setenv("SDL_AUDIODRIVER", "dummy", 1);
	unsetenv("DISPLAY");

	std::string def = JoinPath(srv.rundir, "default.cfg");
	if (!IsFile(def)) WriteDefaultCfg(srv);
	std::string extra = JoinPath(srv.cfgdir, "dosbox.cfg");
	std::string fdstr = ToStr(sock);
	std::string exe = SelfExe();
	std::vector<const char*> av;
	av.push_back("dosbox");
	av.push_back("-conf"); av.push_back(def.c_str());
	if (IsFile(extra)) { av.push_back("-conf"); av.push_back(extra.c_str()); }
	av.push_back("-conf"); av.push_back(s.overlay.c_str());
	av.push_back("-socket"); av.push_back(fdstr.c_str());
	av.push_back(0);
	printf("DOSBox4Doors node %d: %s, door node %d, user %s\n", s.node, req.door->name.c_str(), s.doornode, req.user.c_str());
	fflush(stdout);
	execv(exe.c_str(), (char* const*)&av[0]);
	fprintf(stderr, "exec %s: %s\n", exe.c_str(), strerror(errno));
	_exit(127);
}

} /* namespace d4d */
