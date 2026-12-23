/*
 *  dropfiles.cpp - DOSBox4Doors: BBS drop files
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
 *  Every common format is written, every session (MULTIUSERDOSBOX.md §5).
 *  Layouts follow the published formats; the field-by-field reference used
 *  was Synchronet's xtrn_sec.cpp (what BBSs write) and OpenDoors' ODInEx1.c
 *  (what doors read). This is independent code written from the layouts.
 *  All files are text with CR LF line ends and upper-case names.
 */
#include "doorserver.h"

#include <time.h>
#include <string.h>
#include <set>
#include <algorithm>

namespace d4d {

DropInfo::DropInfo()
	: usernum(1), node(1), comport(1), baud(38400), timelimit(60), rows(24), cols(80),
	  ansi(true), dropdir("C:\\BBS\\") {}

namespace {

struct Fmt { const char* name; };
const char* const kAll[] = {
	"DOOR.SYS", "DORINFO1.DEF", "DORINFOX.DEF", "DOORFILE.SR", "CHAIN.TXT", "DOOR32.SYS",
	"CALLINFO.BBS", "SFDOORS.DAT", "TRIBBS.SYS", 0
};
const char* const kOptional[] = { "DOOR.SYS:31", "PCBOARD.SYS", "EXITINFO.BBS", 0 };
const char* const kLater[] = { "USERS.SYS", 0 };

bool IsIn(const char* const* list, const std::string& n) {
	for (int i = 0; list[i]; i++) if (n == list[i]) return true;
	return false;
}

/* "all", "all +X", "-X", explicit names */
bool ResolveSpec(const std::string& spec, std::set<std::string>& out, std::string& err) {
	std::string s = spec;
	for (size_t i = 0; i < s.size(); i++) if (s[i] == ',') s[i] = ' ';
	std::vector<std::string> toks = SplitList(s, ' ');
	if (toks.empty()) toks.push_back("all");
	for (size_t i = 0; i < toks.size(); i++) {
		std::string t = Upper(toks[i]);
		bool add = true;
		if (t[0] == '+') t = t.substr(1);
		else if (t[0] == '-') { add = false; t = t.substr(1); }
		if (t == "DORINFO%NODE%.DEF" || (StartsWith(t, "DORINFO") && t != "DORINFO1.DEF" && t.size() == 12)) t = "DORINFOX.DEF";
		if (t == "ALL") {
			for (int k = 0; kAll[k]; k++) { if (add) out.insert(kAll[k]); else out.erase(kAll[k]); }
			continue;
		}
		if (IsIn(kLater, t)) {
			err = t + " (binary format) is not supported yet";
			return false;
		}
		if (!IsIn(kAll, t) && !IsIn(kOptional, t)) {
			err = "unknown drop file format '" + toks[i] + "' (use a [dropfile NAME.EXT] section for others)";
			return false;
		}
		if (t == "DOOR.SYS:31") { if (add) { out.erase("DOOR.SYS"); out.insert(t); } else out.erase(t); continue; }
		if (t == "DOOR.SYS" && add) out.erase("DOOR.SYS:31");
		if (add) out.insert(t); else out.erase(t);
	}
	return true;
}

std::string Val(const DropInfo& in, const char* key, const char* def = "") {
	std::map<std::string, std::string>::const_iterator it = in.bbs.find(key);
	if (it == in.bbs.end() || it->second.empty()) return def;
	return it->second;
}

struct Lines {
	std::string s;
	void Add(const std::string& v) { s += v; s += "\r\n"; }
	void Add(long v) { s += ToStr(v); s += "\r\n"; }
};

void SplitName(const std::string& n, std::string& first, std::string& last) {
	size_t sp = n.find(' ');
	if (sp == std::string::npos) { first = n; last.clear(); }
	else { first = n.substr(0, sp); last = Trim(n.substr(sp + 1)); }
}

struct Ctx {
	const DropInfo& in;
	struct tm now;
	long secsMidnight;
	std::string date, hhmm;
	std::string bbsName, sysop, location, phone, birth, security;
	Ctx(const DropInfo& i) : in(i) {
		time_t t = time(0);
		localtime_r(&t, &now);
		secsMidnight = now.tm_hour * 3600 + now.tm_min * 60 + now.tm_sec;
		date = Format("%02d/%02d/%02d", now.tm_mon + 1, now.tm_mday, now.tm_year % 100);
		hhmm = Format("%02d:%02d", now.tm_hour, now.tm_min);
		bbsName = Utf8ToCp437(Val(in, "name", "BBS"));
		sysop = Utf8ToCp437(Val(in, "sysop", "Sysop"));
		location = Utf8ToCp437(Val(in, "location", ""));
		phone = Utf8ToCp437(Val(in, "phone", "000-000-0000"));
		birth = Utf8ToCp437(Val(in, "birthdate", "01/01/80"));
		security = Val(in, "security", "50");
	}
};

std::string DoorSys(const Ctx& c, bool full) {
	const DropInfo& in = c.in;
	Lines l;
	long secs = in.timelimit * 60L;
	if (secs > 32767) secs = 32767;
	l.Add(Format("COM%d:", in.comport));          /* 1 */
	l.Add(in.baud);                               /* 2 */
	l.Add(8);                                     /* 3 data bits */
	l.Add(in.node);                               /* 4 */
	l.Add(in.baud);                               /* 5 DTE */
	l.Add("Y"); l.Add("Y"); l.Add("Y"); l.Add("Y");   /* 6-9 */
	l.Add(in.user);                               /* 10 */
	l.Add(c.location);                            /* 11 */
	l.Add(c.phone); l.Add(c.phone);               /* 12-13 */
	l.Add("PASSWORD");                            /* 14 */
	l.Add(c.security);                            /* 15 */
	l.Add(1);                                     /* 16 total logons */
	l.Add(c.date);                                /* 17 last on */
	l.Add(secs);                                  /* 18 */
	l.Add(in.timelimit);                          /* 19 */
	l.Add(in.ansi ? "GR" : "NG");                 /* 20 */
	l.Add(in.rows);                               /* 21 */
	l.Add("N");                                   /* 22 expert */
	l.Add("1,2,3,4,5,6,7");                       /* 23 conferences */
	l.Add(1);                                     /* 24 conference */
	l.Add("12/31/99");                            /* 25 expiration */
	l.Add(in.usernum);                            /* 26 */
	l.Add("Z");                                   /* 27 protocol */
	l.Add(0); l.Add(0);                           /* 28-29 uploads/downloads */
	l.Add(0); l.Add(9999);                        /* 30-31 kb today / max */
	if (!full) return l.s;
	l.Add(c.birth);                               /* 32 */
	l.Add(in.dropdir); l.Add(in.dropdir);         /* 33-34 */
	l.Add(c.sysop);                               /* 35 */
	l.Add(in.user);                               /* 36 alias */
	l.Add("00:00");                               /* 37 event time */
	l.Add("Y");                                   /* 38 error correcting */
	l.Add("N");                                   /* 39 ANSI but NG */
	l.Add("Y");                                   /* 40 record locking */
	l.Add(7);                                     /* 41 default colour */
	l.Add(0);                                     /* 42 time credits */
	l.Add(c.date);                                /* 43 new-scan date */
	l.Add(c.hhmm); l.Add(c.hhmm);                 /* 44-45 */
	l.Add(9999);                                  /* 46 */
	l.Add(0); l.Add(0); l.Add(0);                 /* 47-49 */
	l.Add("None");                                /* 50 comment */
	l.Add(0); l.Add(0);                           /* 51-52 */
	return l.s;
}

std::string Dorinfo(const Ctx& c) {
	const DropInfo& in = c.in;
	std::string sf, sl, uf, ul;
	SplitName(c.sysop, sf, sl);
	SplitName(in.user, uf, ul);
	if (ul.empty()) ul = Utf8ToCp437(Val(in, "lastname", ""));
	Lines l;
	l.Add(Upper(c.bbsName));
	l.Add(Upper(sf)); l.Add(Upper(sl));
	l.Add(Format("COM%d", in.comport));
	l.Add(Format("%ld BAUD,N,8,1", in.baud));
	l.Add(0);
	l.Add(Upper(uf)); l.Add(Upper(ul));
	l.Add(Upper(c.location));
	l.Add(in.ansi ? 1 : 0);
	l.Add(c.security);
	l.Add(in.timelimit);
	l.Add(-1);                                    /* FOSSIL in use */
	return l.s;
}

std::string DoorfileSr(const Ctx& c) {
	const DropInfo& in = c.in;
	Lines l;
	l.Add(in.user);
	l.Add(in.ansi ? 1 : 0);
	l.Add(1);                                     /* IBM graphics */
	l.Add(in.rows);
	l.Add(in.baud);
	l.Add(in.comport);
	l.Add(in.timelimit);
	l.Add(in.realname.empty() ? in.user : in.realname);
	return l.s;
}

std::string ChainTxt(const Ctx& c) {
	const DropInfo& in = c.in;
	Lines l;
	l.Add(in.usernum);
	l.Add(Upper(in.user));
	l.Add(Upper(in.realname.empty() ? in.user : in.realname));
	l.Add("");
	l.Add(21);
	l.Add("M");
	l.Add(0);
	l.Add(c.date);
	l.Add(in.cols);
	l.Add(in.rows);
	l.Add(c.security);
	l.Add(0); l.Add(0);
	l.Add(in.ansi ? 1 : 0);
	l.Add(in.comport ? 1 : 0);
	l.Add(in.timelimit * 60L > 32767 ? 32767 : in.timelimit * 60L);
	l.Add(in.dropdir); l.Add(in.dropdir);
	l.Add("NODE.LOG");
	l.Add(in.baud);
	l.Add(in.comport);
	l.Add(c.bbsName);
	l.Add(c.sysop);
	l.Add(c.secsMidnight);
	l.Add(0);
	l.Add(0); l.Add(0); l.Add(0); l.Add(0);
	l.Add("8N1");
	return l.s;
}

std::string Door32(const Ctx& c) {
	const DropInfo& in = c.in;
	Lines l;
	l.Add(in.comport ? 1 : 0);                    /* 1 serial, 0 local */
	l.Add(in.comport);                            /* COM port in the handle line */
	l.Add(in.baud);
	l.Add("DOSBox4Doors");
	l.Add(in.usernum);
	l.Add(in.realname.empty() ? in.user : in.realname);
	l.Add(in.user);
	l.Add(c.security);
	l.Add(in.timelimit);
	l.Add(in.ansi ? 1 : 0);
	l.Add(in.node);
	return l.s;
}

std::string Callinfo(const Ctx& c) {
	const DropInfo& in = c.in;
	Lines l;
	int rate = in.comport == 0 ? 5 : in.baud == 38400 ? 6 : in.baud == 19200 ? 4 : in.baud == 9600 ? 3 : 7;
	l.Add(in.user);
	l.Add(rate);
	l.Add(c.location);
	l.Add(c.security);
	l.Add(in.timelimit);
	l.Add(in.ansi ? "COLOR" : "MONO");
	l.Add("PASSWORD");
	l.Add(in.usernum);
	l.Add(in.timelimit * 60L > 32767 ? 32767 : in.timelimit * 60L);
	l.Add(c.hhmm);
	l.Add(c.hhmm + " " + c.date);
	l.Add("");
	l.Add(0); l.Add(9999); l.Add(0); l.Add(99999);
	l.Add(c.phone);
	l.Add(c.date + " " + c.hhmm);
	l.Add("NOVICE");
	l.Add("All");
	l.Add(c.date);
	l.Add(1);
	l.Add(in.rows);
	l.Add(0); l.Add(0); l.Add(0);
	l.Add(8);
	l.Add(in.comport ? "REMOTE" : "LOCAL");
	l.Add(Format("COM%d", in.comport));
	l.Add(c.birth);
	l.Add(in.baud);
	l.Add("FALSE");
	l.Add("Normal Connection");
	l.Add(c.date + " " + c.hhmm);
	l.Add(in.node);
	l.Add(0);
	return l.s;
}

std::string Sfdoors(const Ctx& c) {
	const DropInfo& in = c.in;
	std::string f, la;
	SplitName(in.user, f, la);
	Lines l;
	l.Add(in.usernum);
	l.Add(in.user);
	l.Add("PASSWORD");
	l.Add(f);
	l.Add(in.baud);
	l.Add(in.comport);
	l.Add(in.timelimit);
	l.Add(c.secsMidnight);
	l.Add(in.dropdir);
	l.Add(in.ansi ? "TRUE" : "FALSE");
	l.Add(c.security);
	l.Add(0); l.Add(0);
	l.Add(in.timelimit);
	l.Add(c.secsMidnight);
	l.Add(0);
	l.Add("FALSE"); l.Add("FALSE"); l.Add("FALSE");
	l.Add(in.baud);
	l.Add("FALSE");
	l.Add(0); l.Add(0);
	l.Add(in.node);
	l.Add(9999); l.Add(0); l.Add(999999); l.Add(0); l.Add(0); l.Add(0);
	l.Add(c.phone);
	l.Add(c.location);
	return l.s;
}

std::string Tribbs(const Ctx& c) {
	const DropInfo& in = c.in;
	Lines l;
	l.Add(in.usernum);
	l.Add(in.user);
	l.Add("PASSWORD");
	l.Add(c.security);
	l.Add("N");
	l.Add(in.ansi ? "Y" : "N");
	l.Add(in.timelimit);
	l.Add(c.phone);
	l.Add(c.location);
	l.Add(c.birth);
	l.Add(in.node);
	l.Add(in.comport);
	l.Add(in.comport ? in.baud : 0);
	l.Add(in.baud);
	l.Add("Y");
	l.Add("Y");
	l.Add(c.bbsName);
	l.Add(c.sysop);
	l.Add(in.user);
	return l.s;
}

/* ---- binary formats ----------------------------------------------------- */

struct Bin {
	std::string s;
	void Raw(const std::string& v, size_t n, char pad = ' ') {
		std::string x = v.substr(0, std::min(v.size(), n));
		x.resize(n, pad);
		s += x;
	}
	void Zero(size_t n) { s.append(n, '\0'); }
	void B(int v) { s += (char)(v & 0xFF); }
	void W(long v) { B((int)(v & 0xFF)); B((int)((v >> 8) & 0xFF)); }
	void L(long v) { W(v & 0xFFFF); W((v >> 16) & 0xFFFF); }
	/* Pascal string[n]: length byte, n characters (unused ones zero) */
	void P(const std::string& v, size_t n) {
		std::string x = v.substr(0, std::min(v.size(), n));
		B((int)x.size());
		Raw(x, n, '\0');
	}
};

long Clamp16(long v) { return v < 0 ? 0 : v > 32767 ? 32767 : v; }

/* PCBOARD.SYS, PCBoard 14.x/15.x layout (144 bytes, no high conferences).
   Integers little-endian, node number binary, COM port an ASCII digit. */
std::string PcboardSys(const Ctx& c) {
	const DropInfo& in = c.in;
	std::string first, last;
	SplitName(in.user, first, last);
	long tl = Clamp16(in.timelimit);
	long mins = c.now.tm_hour * 60 + c.now.tm_min;
	std::string speed = in.comport ? ToStr(in.baud > 99999 ? 38400 : in.baud) : "Local";
	Bin b;
	b.Raw(" 0", 2); b.Raw(" 0", 2); b.Raw(" 0", 2); b.Raw(" 0", 2);   /* display printer bell alarm */
	b.Raw(" ", 1);                                  /* sysop flag */
	b.Raw("-1", 2);                                 /* error corrected */
	b.Raw(in.ansi ? "Y" : "N", 1);                  /* graphics */
	b.Raw("U", 1);                                  /* node chat */
	b.Raw(ToStr(in.baud > 99999 ? 38400 : in.baud), 5);  /* DTE speed */
	b.Raw(speed, 5);                                /* connect speed */
	b.W(in.usernum);                                /* user record */
	b.Raw(Upper(first), 15);
	b.Raw("", 12);                                  /* password */
	b.W(mins);                                      /* logon, minutes since midnight */
	b.W(0);                                         /* used today */
	b.Raw(c.hhmm, 5);
	b.W(tl);                                        /* time allowed */
	b.W(9999);                                      /* download K */
	b.B(0);                                         /* conference */
	b.Zero(5); b.Zero(5);                           /* joined, scanned */
	b.W(0); b.W(0);                                 /* conf add time, credit */
	b.Raw("", 4);                                   /* language */
	b.Raw(Upper(in.user), 25);
	b.W(tl);                                        /* minutes remaining */
	b.B(in.node);
	b.Raw("00:00", 5);                              /* event time */
	b.Raw(" 0", 2); b.Raw(" 0", 2);                 /* event active, slide */
	b.Zero(4);                                      /* memorized message */
	b.B('0' + (in.comport > 8 ? 0 : in.comport));   /* COM port */
	b.Raw(" ", 1);
	b.B(0);                                         /* 127: flags */
	b.B(in.ansi ? 1 : 0);                           /* 128: use ANSI */
	b.Raw(c.date.substr(0, 2) + "-" + c.date.substr(3, 2) + "-" + c.date.substr(6, 2), 8);  /* last event date */
	b.W(0);                                         /* last event minute */
	b.B(0); b.B(0); b.B(0);                         /* exited to DOS, event upcoming, stop uploads */
	b.W(0);                                         /* conference (16 bit) */
	return b.s;
}

/* EXITINFO.BBS, QuickBBS 2.75 layout with the RemoteAccess-era extension
   up to ANSI_Capable (702 bytes), as other BBS software writes it. Pascal
   strings, little-endian integers. */
std::string ExitInfo(const Ctx& c) {
	const DropInfo& in = c.in;
	std::string date = c.date.substr(0, 2) + "-" + c.date.substr(3, 2) + "-" + c.date.substr(6, 2);
	long sec = 50;
	ParseInt(c.security, sec);
	Bin b;
	b.W(in.comport ? (in.baud > 65535 ? 38400 : in.baud) : 0);   /* BaudRate */
	/* SysInfo */
	b.L(1); b.P("", 35); b.P("", 35); b.Zero(92);
	/* TimeLogInfo */
	b.P(date, 8); b.Zero(48); b.Zero(14);
	/* UserInfo */
	b.P(in.user, 35);
	b.P(c.location, 25);
	b.B(0); b.B(0);                                 /* reserved, language */
	b.L(0);                                         /* password CRC */
	b.W(0); b.W(0);                                 /* password change, expiry */
	b.L(0);                                         /* high message read */
	b.B(0); b.B(0);                                 /* Attrib2, extra */
	b.P(c.phone, 12); b.P(c.phone, 12);
	b.P(c.hhmm, 5); b.P(date, 8);                   /* last call */
	b.B(in.ansi ? 0x0E : 0x06);                     /* clear screen, more, ANSI */
	b.L(0);                                         /* flags */
	b.W(0); b.W(0); b.W(0); b.W(0);                 /* credit pending posted obsolete */
	b.W(Clamp16(sec));
	b.W(1);                                         /* times called */
	b.W(0); b.W(0); b.W(0); b.W(0); b.W(0);         /* ups downs upK downK todayK */
	b.W(0);                                         /* elapsed */
	b.W(in.rows);                                   /* screen length */
	b.W(0); b.W(0);                                 /* combined, alias */
	b.L(0);                                         /* birthday */
	/* rest of EXITINFO */
	b.Zero(19);                                     /* EventInfo */
	b.B(0); b.B(0);                                 /* netmail, echomail entered */
	b.P(c.hhmm, 5); b.P(date, 8);                   /* login time and date */
	b.W(Clamp16(in.timelimit));
	b.L(c.secsMidnight);                            /* LoginSec */
	b.L(0);                                         /* credit */
	b.W(in.usernum > 0 ? in.usernum - 1 : 0);       /* record number */
	b.W(0); b.W(0);                                 /* read thru, page times */
	b.W(9999);                                      /* download limit */
	b.B(0); b.B(0);                                 /* want chat, gosub level */
	for (int i = 0; i < 20; i++) b.P("", 8);        /* gosub data */
	b.P("", 8);                                     /* menu */
	b.B(1); b.B(1); b.B(in.ansi ? 1 : 0); b.B(0);   /* clear screen, more, graphics, extern edit */
	b.W(in.rows);
	b.B(0);                                         /* MNP connect */
	b.P("", 48);                                    /* chat reason */
	b.B(0);                                         /* extern logoff */
	b.B(in.ansi ? 1 : 0);                           /* ANSI capable */
	return b.s;
}

std::string Custom(const Ctx& c, const CustomDrop& cd) {
	const DropInfo& in = c.in;
	std::string first, last;
	SplitName(in.user, first, last);
	std::map<std::string, std::string> v;
	v["user"] = in.user; v["first"] = first; v["last"] = last;
	v["realname"] = in.realname.empty() ? in.user : in.realname;
	v["usernum"] = ToStr(in.usernum);
	v["node"] = ToStr(in.node); v["com"] = ToStr(in.comport); v["baud"] = ToStr(in.baud);
	v["timeleft"] = ToStr(in.timelimit); v["timeleftsec"] = ToStr(in.timelimit * 60L);
	v["security"] = c.security; v["bbs"] = c.bbsName; v["sysop"] = c.sysop;
	v["location"] = c.location; v["phone"] = c.phone; v["birthdate"] = c.birth;
	v["door"] = in.door; v["title"] = Utf8ToCp437(in.title);
	v["date"] = c.date; v["time"] = c.hhmm; v["dropdir"] = in.dropdir;
	v["ansi"] = in.ansi ? "1" : "0"; v["rows"] = ToStr(in.rows); v["cols"] = ToStr(in.cols);
	Lines l;
	for (size_t i = 0; i < cd.lines.size(); i++) {
		std::string src = Utf8ToCp437(cd.lines[i]), out;
		for (size_t k = 0; k < src.size(); k++) {
			if (src[k] == '%') {
				size_t e = src.find('%', k + 1);
				if (e != std::string::npos) {
					std::string key = Lower(src.substr(k + 1, e - k - 1));
					if (key.empty()) { out += '%'; k = e; continue; }
					if (v.count(key)) { out += v[key]; k = e; continue; }
				}
			}
			out += src[k];
		}
		/* a line that is just "" stays empty */
		if (out == "\"\"") out.clear();
		l.Add(out);
	}
	return l.s;
}

} /* namespace */

bool ValidDropSpec(const std::string& spec, std::string& err) {
	std::set<std::string> s;
	return ResolveSpec(spec, s, err);
}

bool WriteDropFiles(const std::string& dir, const DropInfo& info, const DoorCfg& d,
                    std::vector<std::string>& written, std::string& err) {
	std::set<std::string> fmts;
	if (!ResolveSpec(d.dropfiles, fmts, err)) return false;
	Ctx c(info);
	std::vector<std::pair<std::string, std::string> > files;
	for (std::set<std::string>::iterator it = fmts.begin(); it != fmts.end(); ++it) {
		const std::string& f = *it;
		if (f == "DOOR.SYS") files.push_back(std::make_pair(f, DoorSys(c, true)));
		else if (f == "DOOR.SYS:31") files.push_back(std::make_pair(std::string("DOOR.SYS"), DoorSys(c, false)));
		else if (f == "DORINFO1.DEF") files.push_back(std::make_pair(f, Dorinfo(c)));
		else if (f == "DORINFOX.DEF") {
			if (info.node > 1 && info.node <= 35) {
				char x = info.node <= 9 ? (char)('0' + info.node) : (char)('A' + info.node - 10);
				files.push_back(std::make_pair(std::string("DORINFO") + x + ".DEF", Dorinfo(c)));
			}
		}
		else if (f == "DOORFILE.SR") files.push_back(std::make_pair(f, DoorfileSr(c)));
		else if (f == "CHAIN.TXT") files.push_back(std::make_pair(f, ChainTxt(c)));
		else if (f == "DOOR32.SYS") files.push_back(std::make_pair(f, Door32(c)));
		else if (f == "CALLINFO.BBS") files.push_back(std::make_pair(f, Callinfo(c)));
		else if (f == "PCBOARD.SYS") files.push_back(std::make_pair(f, PcboardSys(c)));
		else if (f == "EXITINFO.BBS") files.push_back(std::make_pair(f, ExitInfo(c)));
		else if (f == "SFDOORS.DAT") files.push_back(std::make_pair(f, Sfdoors(c)));
		else if (f == "TRIBBS.SYS") files.push_back(std::make_pair(f, Tribbs(c)));
	}
	for (size_t i = 0; i < d.customdrops.size(); i++)
		files.push_back(std::make_pair(d.customdrops[i].name, Custom(c, d.customdrops[i])));
	written.clear();
	for (size_t i = 0; i < files.size(); i++) {
		std::string p = JoinPath(dir, files[i].first);
		if (!WriteFile(p, files[i].second)) { err = "cannot write " + p; return false; }
		written.push_back(files[i].first);
	}
	return true;
}

} /* namespace d4d */
