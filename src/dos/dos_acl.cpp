/*
 *  dos_acl.cpp - DOSBox4Doors: per-session directory access control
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
 *  MULTIUSERDOSBOX.md §10.1. The server decides, the node only enforces:
 *  the session's merged rules arrive as a file with
 *     default N
 *     rule N C:\PATH          (0 none, 1 read, 2 write; longest prefix wins)
 *     root /host/dir          (directories linked for this session)
 *  A path is first matched as the DOS path DOSBox resolved, then the host
 *  file's realpath() must lie inside one of the roots, which refuses '..'
 *  and symbolic-link escapes. "none" behaves as not existing.
 */
#include "dosbox.h"
#include "dos_inc.h"
#include "dos_system.h"
#include "dos_share.h"
#include "dos_acl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <sys/stat.h>
#include <string>
#include <vector>
#include <map>

namespace {
struct Rule { std::string path; int access; };
bool active = false;
int def_access = ACL_WRITE;
std::vector<Rule> rules;
std::vector<std::string> roots;

std::string Upper(const std::string& s) {
	std::string o = s;
	for (size_t i = 0; i < o.size(); i++) if (o[i] >= 'a' && o[i] <= 'z') o[i] -= 32;
	return o;
}

bool Under(const std::string& p, const std::string& root) {
	if (p == root) return true;
	if (p.compare(0, root.size(), root) != 0) return false;
	return root[root.size() - 1] == '/' || p[root.size()] == '/';
}

/* realpath of an existing file, or of its parent plus the name */
std::string Real(const char* host) {
	char buf[PATH_MAX];
	if (realpath(host, buf)) return buf;
	std::string h = host;
	while (h.size() > 1 && h[h.size() - 1] == '/') h.erase(h.size() - 1);
	size_t sl = h.find_last_of('/');
	if (sl == std::string::npos) return "";
	std::string parent = sl == 0 ? "/" : h.substr(0, sl);
	std::string name = h.substr(sl + 1);
	if (name == ".." || name == ".") return "";
	if (!realpath(parent.c_str(), buf)) return "";
	std::string r = buf;
	if (r[r.size() - 1] != '/') r += '/';
	return r + name;
}
}

void ACL_Load(const char* file) {
	active = false;
	rules.clear();
	roots.clear();
	if (!file || !*file) return;
	FILE* f = fopen(file, "r");
	if (!f) { LOG_MSG("ACL: cannot read %s: every access refused", file); active = true; def_access = ACL_NONE; return; }
	char line[1024];
	while (fgets(line, sizeof(line), f)) {
		std::string l = line;
		while (!l.empty() && (l[l.size() - 1] == '\n' || l[l.size() - 1] == '\r')) l.erase(l.size() - 1);
		if (l.compare(0, 8, "default ") == 0) def_access = atoi(l.c_str() + 8);
		else if (l.compare(0, 5, "rule ") == 0 && l.size() > 7) {
			Rule r;
			r.access = l[5] - '0';
			r.path = Upper(l.substr(7));
			rules.push_back(r);
		} else if (l.compare(0, 5, "root ") == 0) roots.push_back(l.substr(5));
	}
	fclose(f);
	active = true;
	LOG_MSG("ACL: %u rule%s, default %s", (unsigned)rules.size(), rules.size() == 1 ? "" : "s",
	        def_access == ACL_NONE ? "none" : def_access == ACL_READ ? "read" : "write");
}

bool ACL_Active(void) { return active; }

int ACL_Check(DOS_Drive* drive, const char* dosname, const char* hostpath) {
	if (!active) return ACL_WRITE;
	char letter = '?';
	for (int i = 0; i < DOS_DRIVES; i++) if (Drives[i] == drive) { letter = (char)('A' + i); break; }
	std::string path = std::string(1, letter) + ":\\" + Upper(dosname ? dosname : "");
	while (path.size() > 3 && path[path.size() - 1] == '\\') path.erase(path.size() - 1);
	/* realpath containment first: anything outside the linked tree is "none" */
	if (hostpath) {
		std::string real = Real(hostpath);
		bool inside = false;
		for (size_t i = 0; i < roots.size() && !inside; i++) inside = Under(real, roots[i]);
		if (real.empty() || !inside) return ACL_NONE;
	}
	int best = -1;
	size_t bestLen = 0;
	for (size_t i = 0; i < rules.size(); i++) {
		const std::string& rp = rules[i].path;
		bool match = path == rp ||
		             (path.compare(0, rp.size(), rp) == 0 &&
		              (rp[rp.size() - 1] == '\\' || path[rp.size()] == '\\'));
		if (match && rp.size() >= bestLen) { best = rules[i].access; bestLen = rp.size(); }
	}
	int acc = best >= 0 ? best : def_access;
	/* a directory on the way to a granted path can be listed and entered
	   (its other entries stay hidden by their own rules) */
	if (acc == ACL_NONE && hostpath) {
		struct stat st;
		if (stat(hostpath, &st) == 0 && S_ISDIR(st.st_mode)) {
			std::string pre = path;
			if (pre[pre.size() - 1] != '\\') pre += '\\';
			for (size_t i = 0; i < rules.size(); i++)
				if (rules[i].access > ACL_NONE && rules[i].path.size() > pre.size() &&
				    rules[i].path.compare(0, pre.size(), pre) == 0) return ACL_READ;
		}
	}
	return acc;
}

bool ACL_Allow(DOS_Drive* drive, const char* dosname, const char* hostpath, int need, bool keepError) {
	if (!active) return true;
	int a = ACL_Check(drive, dosname, hostpath);
	if (a >= need) return true;
	Bit16u err = a == ACL_NONE ? DOSERR_FILE_NOT_FOUND : DOSERR_ACCESS_DENIED;
	if (keepError) SHARE_SetError(err);
	else DOS_SetError(err);
	return false;
}

namespace { std::map<std::pair<DOS_Drive*, unsigned>, std::string> searches; }

void ACL_RememberSearch(DOS_Drive* drive, unsigned id, const char* dosdir) {
	if (!active) return;
	searches[std::make_pair(drive, id)] = dosdir ? dosdir : "";
}

bool ACL_HideEntry(DOS_Drive* drive, unsigned id, const char* entry, const char* hostpath) {
	if (!active) return false;
	if (!strcmp(entry, ".") || !strcmp(entry, "..")) return false;
	std::string d = searches[std::make_pair(drive, id)];
	if (!d.empty() && d[d.size() - 1] != '\\') d += '\\';
	return ACL_Check(drive, (d + entry).c_str(), hostpath) == ACL_NONE;
}
