/*
 *  doorutil.cpp - DOSBox4Doors: string, CP437, file and log helpers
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
 */
#include "doorserver.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <ctype.h>
#include <limits.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <arpa/inet.h>

namespace d4d {

/* -------------------------------------------------------------- strings -- */

std::string Trim(const std::string& s) {
	size_t a = 0, b = s.size();
	while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) a++;
	while (b > a && (s[b-1] == ' ' || s[b-1] == '\t' || s[b-1] == '\r' || s[b-1] == '\n')) b--;
	return s.substr(a, b - a);
}

std::string Lower(std::string s) {
	for (size_t i = 0; i < s.size(); i++) if (s[i] >= 'A' && s[i] <= 'Z') s[i] += 32;
	return s;
}

std::string Upper(std::string s) {
	for (size_t i = 0; i < s.size(); i++) if (s[i] >= 'a' && s[i] <= 'z') s[i] -= 32;
	return s;
}

bool IEquals(const std::string& a, const std::string& b) { return Lower(a) == Lower(b); }
bool StartsWith(const std::string& s, const std::string& p) { return s.compare(0, p.size(), p) == 0; }
bool IStartsWith(const std::string& s, const std::string& p) { return StartsWith(Lower(s), Lower(p)); }

std::vector<std::string> SplitList(const std::string& s, char sep) {
	std::vector<std::string> out;
	std::string cur;
	for (size_t i = 0; i <= s.size(); i++) {
		if (i == s.size() || s[i] == sep) {
			std::string t = Trim(cur);
			if (!t.empty()) out.push_back(t);
			cur.clear();
		} else cur += s[i];
	}
	return out;
}

bool ParseBool(const std::string& s, bool& out) {
	std::string l = Lower(Trim(s));
	if (l == "yes" || l == "true" || l == "on" || l == "1") { out = true; return true; }
	if (l == "no" || l == "false" || l == "off" || l == "0") { out = false; return true; }
	return false;
}

bool ParseInt(const std::string& s, long& out) {
	std::string t = Trim(s);
	if (t.empty()) return false;
	char* end = 0;
	errno = 0;
	long v = strtol(t.c_str(), &end, 10);
	if (errno || *end) return false;
	out = v;
	return true;
}

std::string Format(const char* fmt, ...) {
	char buf[4096];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	return buf;
}

std::string ToStr(long v) { return Format("%ld", v); }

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

uint16_t Cp437ToUnicode(uint8_t c) {
	if (c < 0x20) return cp437_lo[c];
	if (c < 0x7F) return c;
	if (c == 0x7F) return 0x2302;
	return cp437_hi[c - 0x80];
}

void AppendUtf8(std::string& s, uint32_t u) {
	if (u < 0x80) {
		s += (char)u;
	} else if (u < 0x800) {
		s += (char)(0xC0 | (u >> 6));
		s += (char)(0x80 | (u & 0x3F));
	} else if (u < 0x10000) {
		s += (char)(0xE0 | (u >> 12));
		s += (char)(0x80 | ((u >> 6) & 0x3F));
		s += (char)(0x80 | (u & 0x3F));
	} else {
		s += (char)(0xF0 | (u >> 18));
		s += (char)(0x80 | ((u >> 12) & 0x3F));
		s += (char)(0x80 | ((u >> 6) & 0x3F));
		s += (char)(0x80 | (u & 0x3F));
	}
}

std::string Cp437ToUtf8(const std::string& s) {
	std::string out;
	for (size_t i = 0; i < s.size(); i++) {
		uint8_t c = (uint8_t)s[i];
		if (c < 0x80) out += (char)c;
		else AppendUtf8(out, Cp437ToUnicode(c));
	}
	return out;
}

int UnicodeToCp437(uint32_t u) {
	if (u >= 0x20 && u < 0x7F) return (int)u;
	if (u < 0x20) return (int)u;
	for (int i = 0; i < 128; i++) if (cp437_hi[i] == u) return 0x80 + i;
	for (int i = 1; i < 32; i++) if (cp437_lo[i] == u) return i;
	if (u == 0x2302) return 0x7F;
	return -1;
}

std::string Utf8ToCp437(const std::string& s) {
	std::string out;
	size_t i = 0;
	while (i < s.size()) {
		uint8_t c = (uint8_t)s[i];
		uint32_t u; int n;
		if (c < 0x80) { u = c; n = 1; }
		else if ((c & 0xE0) == 0xC0) { u = c & 0x1F; n = 2; }
		else if ((c & 0xF0) == 0xE0) { u = c & 0x0F; n = 3; }
		else if ((c & 0xF8) == 0xF0) { u = c & 0x07; n = 4; }
		else { out += '?'; i++; continue; }
		if (i + n > s.size()) { out += '?'; break; }
		bool bad = false;
		for (int k = 1; k < n; k++) {
			uint8_t cc = (uint8_t)s[i + k];
			if ((cc & 0xC0) != 0x80) { bad = true; break; }
			u = (u << 6) | (cc & 0x3F);
		}
		if (bad) { out += '?'; i++; continue; }
		i += n;
		int m = UnicodeToCp437(u);
		out += (char)(m < 0 ? '?' : m);
	}
	return out;
}

bool ValidDoorName(const std::string& n) {
	if (n.empty() || n.size() > 8) return false;
	for (size_t i = 0; i < n.size(); i++) {
		char c = n[i];
		if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
		      c == '_' || c == '-')) return false;
	}
	return true;
}

static bool DosNameChar(char c) {
	if ((unsigned char)c < 0x21 || (unsigned char)c > 0x7E) return false;
	return strchr("\"*+,./:;<=>?[\\]|", c) == 0;
}

bool Valid83(const std::string& name) {
	size_t dot = name.find('.');
	std::string base = name.substr(0, dot);
	std::string ext = dot == std::string::npos ? "" : name.substr(dot + 1);
	if (base.empty() || base.size() > 8 || ext.size() > 3) return false;
	if (dot != std::string::npos && ext.empty()) return false;
	for (size_t i = 0; i < base.size(); i++) if (!DosNameChar(base[i])) return false;
	for (size_t i = 0; i < ext.size(); i++) if (!DosNameChar(ext[i])) return false;
	return true;
}

/* ---------------------------------------------------------------- files -- */

std::string JoinPath(const std::string& a, const std::string& b) {
	if (a.empty()) return b;
	if (!b.empty() && b[0] == '/') return b;
	if (a[a.size() - 1] == '/') return a + b;
	return a + "/" + b;
}

std::string AbsPath(const std::string& p) {
	char buf[PATH_MAX];
	if (realpath(p.c_str(), buf)) return buf;
	if (!p.empty() && p[0] == '/') return p;
	if (getcwd(buf, sizeof(buf))) return JoinPath(buf, p);
	return p;
}

bool IsDir(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode); }
bool IsFile(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode); }
bool Exists(const std::string& p) { struct stat st; return lstat(p.c_str(), &st) == 0; }

bool MakeDirs(const std::string& p) {
	if (p.empty()) return false;
	if (IsDir(p)) return true;
	size_t slash = p.find_last_of('/');
	if (slash != std::string::npos && slash > 0) MakeDirs(p.substr(0, slash));
	return mkdir(p.c_str(), 0755) == 0 || errno == EEXIST;
}

bool RemoveTree(const std::string& p) {
	struct stat st;
	if (lstat(p.c_str(), &st) != 0) return errno == ENOENT;
	if (S_ISDIR(st.st_mode)) {
		/* never follows links: lstat sees a link as a link, unlinked below */
		EmptyDir(p);
		return rmdir(p.c_str()) == 0;
	}
	return unlink(p.c_str()) == 0;
}

bool EmptyDir(const std::string& p) {
	DIR* d = opendir(p.c_str());
	if (!d) return false;
	std::vector<std::string> names;
	struct dirent* e;
	while ((e = readdir(d)) != 0) {
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
		names.push_back(e->d_name);
	}
	closedir(d);
	bool ok = true;
	for (size_t i = 0; i < names.size(); i++) ok &= RemoveTree(JoinPath(p, names[i]));
	return ok;
}

bool ReadFile(const std::string& p, std::string& out) {
	FILE* f = fopen(p.c_str(), "rb");
	if (!f) return false;
	out.clear();
	char buf[8192];
	size_t n;
	while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
	fclose(f);
	return true;
}

bool WriteFile(const std::string& p, const std::string& data) {
	std::string tmp = p + ".tmp";
	FILE* f = fopen(tmp.c_str(), "wb");
	if (!f) return false;
	bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
	ok = (fclose(f) == 0) && ok;
	if (!ok) { unlink(tmp.c_str()); return false; }
	return rename(tmp.c_str(), p.c_str()) == 0;
}

std::vector<std::string> ListDir(const std::string& p) {
	std::vector<std::string> out;
	DIR* d = opendir(p.c_str());
	if (!d) return out;
	struct dirent* e;
	while ((e = readdir(d)) != 0) {
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
		out.push_back(e->d_name);
	}
	closedir(d);
	return out;
}

bool FindNoCase(const std::string& dir, const std::string& name, std::string& found) {
	std::vector<std::string> l = ListDir(dir);
	for (size_t i = 0; i < l.size(); i++)
		if (IEquals(l[i], name)) { found = l[i]; return true; }
	return false;
}

static bool WildRec(const char* p, const char* n) {
	for (; *p; p++, n++) {
		if (*p == '*') {
			for (;; n++) {
				if (WildRec(p + 1, n)) return true;
				if (!*n) return false;
			}
		}
		if (!*n) return false;
		if (*p != '?' && toupper((unsigned char)*p) != toupper((unsigned char)*n)) return false;
	}
	return *n == 0;
}

bool WildMatch(const std::string& pat, const std::string& name) {
	/* DOS: "*.*" matches names without an extension too */
	if (pat == "*.*" || pat == "*") return true;
	return WildRec(pat.c_str(), name.c_str());
}

/* ------------------------------------------------------------------ log -- */

static FILE* g_log = 0;
static bool g_quiet = false;

void LogOpen(const std::string& path) {
	if (g_log) fclose(g_log);
	g_log = fopen(path.c_str(), "a");
	if (g_log) setvbuf(g_log, 0, _IOLBF, 0);
}

void SetLogQuiet(bool q) { g_quiet = q; }

void Log(const char* fmt, ...) {
	char msg[2048];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	struct timeval tv;
	gettimeofday(&tv, 0);
	struct tm tm;
	localtime_r(&tv.tv_sec, &tm);
	char ts[32];
	strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm);
	if (g_log) fprintf(g_log, "%s [%d] %s\n", ts, (int)getpid(), msg);
	if (!g_quiet) fprintf(stderr, "%s %s\n", ts, msg);
}

/* ----------------------------------------------------------------- CIDR -- */

bool ParseCidrList(const std::string& s, std::vector<Cidr>& out, std::string& err) {
	out.clear();
	std::vector<std::string> items = SplitList(s);
	for (size_t i = 0; i < items.size(); i++) {
		std::string ip = items[i];
		int bits = 32;
		size_t sl = ip.find('/');
		if (sl != std::string::npos) {
			long b;
			if (!ParseInt(ip.substr(sl + 1), b) || b < 0 || b > 32) {
				err = "bad prefix length in '" + items[i] + "'"; return false;
			}
			bits = (int)b;
			ip = ip.substr(0, sl);
		}
		struct in_addr a;
		if (inet_pton(AF_INET, ip.c_str(), &a) != 1) {
			err = "not an IPv4 address: '" + items[i] + "'"; return false;
		}
		Cidr c;
		c.mask = bits == 0 ? 0 : (0xFFFFFFFFu << (32 - bits));
		c.addr = ntohl(a.s_addr) & c.mask;
		out.push_back(c);
	}
	return true;
}

bool CidrAllows(const std::vector<Cidr>& list, uint32_t a) {
	if ((a >> 24) == 127) return true;          /* loopback always allowed */
	for (size_t i = 0; i < list.size(); i++)
		if ((a & list[i].mask) == list[i].addr) return true;
	return false;
}

} /* namespace d4d */
