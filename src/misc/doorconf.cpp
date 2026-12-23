/*
 *  doorconf.cpp - DOSBox4Doors: config parser, door definitions, `check`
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
 *  Our own parser, not DOSBox's (see MULTIUSERDOSBOX.md §2): '#' or ';' at
 *  the start of a line is a comment, no inline comments, names are
 *  case-insensitive, and an unknown section or key is an error with file
 *  and line number.
 */
#include "doorserver.h"
#include "textreplace.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <algorithm>
#include <regex>
#include <set>

namespace d4d {

/* ----------------------------------------------------------- INI parser -- */

bool ParseIni(const std::string& path, const std::string& text, IniFile& out,
              std::vector<std::string>& errors,
              bool (*rawSection)(const std::string& name),
              const std::string& topName) {
	out.path = path;
	out.sections.clear();
	size_t nerr = errors.size();
	if (!topName.empty()) {
		IniSection s;
		s.name = topName; s.line = 0; s.raw = rawSection && rawSection(topName);
		out.sections.push_back(s);
	}
	/* strip a UTF-8 BOM */
	size_t pos = (text.compare(0, 3, "\xEF\xBB\xBF") == 0) ? 3 : 0;
	int lineno = 0;
	while (pos <= text.size()) {
		size_t nl = text.find('\n', pos);
		std::string line = text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
		pos = (nl == std::string::npos) ? text.size() + 1 : nl + 1;
		lineno++;
		if (!line.empty() && line[line.size() - 1] == '\r') line.erase(line.size() - 1);
		std::string t = Trim(line);
		if (t.empty() || t[0] == '#' || t[0] == ';') continue;
		if (t[0] == '[') {
			if (t[t.size() - 1] != ']') {
				errors.push_back(Format("%s:%d: section header without ']'", path.c_str(), lineno));
				continue;
			}
			IniSection s;
			std::string nm = Trim(t.substr(1, t.size() - 2));
			/* lower-case the section word, keep the argument's case */
			size_t sp = nm.find_first_of(" \t");
			if (sp == std::string::npos) nm = Lower(nm);
			else nm = Lower(nm.substr(0, sp)) + " " + Trim(nm.substr(sp));
			s.name = nm; s.line = lineno;
			s.raw = rawSection && rawSection(Lower(nm.substr(0, nm.find(' '))));
			out.sections.push_back(s);
			continue;
		}
		if (out.sections.empty()) {
			errors.push_back(Format("%s:%d: setting before the first [section]", path.c_str(), lineno));
			continue;
		}
		IniSection& s = out.sections.back();
		if (s.raw) { s.lines.push_back(std::make_pair(lineno, t)); continue; }
		size_t eq = t.find('=');
		if (eq == std::string::npos) {
			errors.push_back(Format("%s:%d: expected key=value", path.c_str(), lineno));
			continue;
		}
		IniEntry e;
		e.key = Lower(Trim(t.substr(0, eq)));
		e.value = Trim(t.substr(eq + 1));
		e.line = lineno;
		if (e.key.empty()) {
			errors.push_back(Format("%s:%d: empty key", path.c_str(), lineno));
			continue;
		}
		s.entries.push_back(e);
	}
	return errors.size() == nerr;
}

static std::string Where(const std::string& file, int line) { return Format("%s:%d", file.c_str(), line); }

/* --------------------------------------------------------- DOSBox names -- */

static const char* const kDosboxSections[] = {
	"sdl", "dosbox", "render", "cpu", "mixer", "midi", "sblaster", "gus",
	"speaker", "joystick", "serial", "dos", "ipx", "telnetconsole", "fossil", 0
};

bool KnownDosboxSection(const std::string& sec) {
	for (int i = 0; kDosboxSections[i]; i++) if (IEquals(sec, kDosboxSections[i])) return true;
	return false;
}

bool KnownDosboxProperty(const std::string& sec, const std::string& prop) {
	(void)sec;
	if (prop.empty()) return false;
	for (size_t i = 0; i < prop.size(); i++) {
		char c = prop[i];
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
			return false;
	}
	return true;
}

/* ---------------------------------------------------------- server config -- */

DoorCfg::DoorCfg()
	: console(false), nodes(1), dropfiles("all"), cycles("3000"),
	  timelimit(-1), idletimeout(-1), terminal("auto"), graphics("placeholder"),
	  menu(true), replace(true), ipx(false), hasBatch(false), hasAcl(false), ok(true) {}

ServerCfg::ServerCfg()
	: maxnodes(32), consolebase(2400), timelimit(60), idletimeout(10), hangupgrace(30),
	  keepdrop(false), allowroot(false), lockdown(true), ipxbase(0) {
	telnet.enabled = false;
	telnet.address = "127.0.0.1";
	telnet.port = 2300;
	telnet.login = "ask";
	telnet.door = "menu";
	telnet.maxperip = 3;
	telnet.ratelimit = 10;
	telnet.terminal = "auto";
	bbs["name"] = "DOSBox4Doors BBS";
	bbs["sysop"] = "Sysop";
	bbs["location"] = "Somewhere";
	bbs["security"] = "50";
	bbs["phone"] = "000-000-0000";
	bbs["birthdate"] = "01/01/80";
}

void SetRoot(ServerCfg& cfg, const std::string& root) {
	std::string r = root;
	if (r.empty()) { const char* e = getenv("DOSBOX4DOORS"); if (e && *e) r = e; }
	if (r.empty()) r = ".";
	cfg.root = AbsPath(r);
	cfg.cfgdir = JoinPath(cfg.root, "config");
	cfg.doorsdir = JoinPath(cfg.root, "doors");
	cfg.logdir = JoinPath(cfg.root, "log");
	cfg.rundir = JoinPath(cfg.root, "run");
	cfg.datadir = JoinPath(cfg.root, "data");
	cfg.file = JoinPath(cfg.cfgdir, "server.cfg");
}

static bool ServerRaw(const std::string& n) { return n == "replace"; }
static bool DoorRaw(const std::string& n) { return n == "batch" || n == "replace" || n == "dropfile"; }

static bool GetInt(const IniEntry& e, const std::string& file, long lo, long hi, int& out,
                   std::vector<std::string>& errs) {
	long v;
	if (!ParseInt(e.value, v) || v < lo || v > hi) {
		errs.push_back(Format("%s: %s must be a number from %ld to %ld", Where(file, e.line).c_str(),
		                      e.key.c_str(), lo, hi));
		return false;
	}
	out = (int)v;
	return true;
}

static bool GetBool(const IniEntry& e, const std::string& file, bool& out,
                    std::vector<std::string>& errs) {
	if (!ParseBool(e.value, out)) {
		errs.push_back(Format("%s: %s must be yes or no", Where(file, e.line).c_str(), e.key.c_str()));
		return false;
	}
	return true;
}

static void Unknown(const IniEntry& e, const IniSection& s, const std::string& file,
                    std::vector<std::string>& errs) {
	errs.push_back(Format("%s: unknown key '%s' in [%s]", Where(file, e.line).c_str(),
	                      e.key.c_str(), s.name.c_str()));
}

static bool ParseAclEntry(const IniEntry& e, const std::string& file, AclProfile& p,
                          std::vector<std::string>& errs) {
	std::string v = Lower(e.value);
	int acc;
	if (v == "none") acc = ACC_NONE;
	else if (v == "read") acc = ACC_READ;
	else if (v == "write") acc = ACC_WRITE;
	else {
		errs.push_back(Format("%s: access must be none, read or write", Where(file, e.line).c_str()));
		return false;
	}
	if (e.key == "default") { p.def = acc; return true; }
	std::string path = Upper(e.key);
	for (size_t i = 0; i < path.size(); i++) if (path[i] == '/') path[i] = '\\';
	if (path.size() < 2 || path[1] != ':' || path[0] < 'A' || path[0] > 'Z') {
		errs.push_back(Format("%s: ACL path must be a DOS path like C:\\DOORS, got '%s'",
		                      Where(file, e.line).c_str(), e.key.c_str()));
		return false;
	}
	if (path.size() == 2) path += "\\";
	while (path.size() > 3 && path[path.size() - 1] == '\\') path.erase(path.size() - 1);
	if (path.find("..") != std::string::npos) {
		errs.push_back(Format("%s: '..' not allowed in an ACL path", Where(file, e.line).c_str()));
		return false;
	}
	AclRule r; r.path = path; r.access = acc;
	p.rules.push_back(r);
	return true;
}

static bool ParseFieldKey(const std::string& key, FieldMap*& fm, std::string& kind, RloginCfg& r) {
	static const char* names[3] = { "clientuser", "serveruser", "terminal" };
	FieldMap* maps[3] = { &r.client, &r.server, &r.term };
	for (int i = 0; i < 3; i++) {
		std::string n = names[i];
		if (key == n) { fm = maps[i]; kind = "tmpl"; return true; }
		if (key == n + "_regex") { fm = maps[i]; kind = "regex"; return true; }
		if (key == n + "_groups") { fm = maps[i]; kind = "groups"; return true; }
	}
	return false;
}

static void ApplyRlogin(const IniSection& s, const std::string& file, RloginCfg& r,
                        std::vector<std::string>& errs) {
	for (size_t i = 0; i < s.entries.size(); i++) {
		const IniEntry& e = s.entries[i];
		FieldMap* fm; std::string kind;
		if (e.key == "enabled") GetBool(e, file, r.enabled, errs);
		else if (e.key == "address") r.address = e.value;
		else if (e.key == "port") GetInt(e, file, 1, 65535, r.port, errs);
		else if (e.key == "allow") {
			std::string err;
			r.allowText = e.value;
			if (!ParseCidrList(e.value, r.allow, err))
				errs.push_back(Format("%s: allow: %s", Where(file, e.line).c_str(), err.c_str()));
		}
		else if (ParseFieldKey(e.key, fm, kind, r)) {
			if (kind == "tmpl") fm->tmpl = e.value;
			else if (kind == "regex") {
				fm->regex = e.value;
				try { std::regex re(e.value); }
				catch (const std::regex_error&) {
					errs.push_back(Format("%s: %s is not a valid regular expression",
					                      Where(file, e.line).c_str(), e.key.c_str()));
				}
			} else {
				fm->groups.clear();
				std::vector<std::string> g = SplitList(Lower(e.value));
				for (size_t k = 0; k < g.size(); k++) {
					if (g[k] == "game") g[k] = "door";
					if (g[k] != "user" && g[k] != "door" && g[k] != "node" && g[k] != "ignore")
						errs.push_back(Format("%s: group names are user, door, node or ignore",
						                      Where(file, e.line).c_str()));
					fm->groups.push_back(g[k]);
				}
			}
		}
		else if (e.key == "nodemode") {
			std::string v = Lower(e.value);
			if (v != "given" && v != "assign" && v != "auto")
				errs.push_back(Format("%s: nodemode must be given, assign or auto", Where(file, e.line).c_str()));
			r.nodemode = v;
		}
		else if (e.key == "handshaketimeout") GetInt(e, file, 1, 600, r.handshaketimeout, errs);
		else if (e.key == "door") r.door = Upper(e.value);
		else if (e.key == "profile") {
			std::string v = Lower(e.value);
			if (v != "auto" && v != "ansi" && v != "utf8")
				errs.push_back(Format("%s: profile must be auto, ansi or utf8", Where(file, e.line).c_str()));
			r.terminal = v;
		}
		else Unknown(e, s, file, errs);
	}
}

bool LoadServerCfg(ServerCfg& cfg) {
	cfg.errors.clear(); cfg.warnings.clear();
	RloginCfg base;
	base.enabled = true; base.address = "127.0.0.1"; base.port = 5130;
	base.nodemode = "auto"; base.handshaketimeout = 10; base.terminal = "auto";
	cfg.rlogins.clear();

	std::string text;
	if (!ReadFile(cfg.file, text)) {
		cfg.errors.push_back(cfg.file + ": cannot read (run 'dosbox4doors init' first)");
		return false;
	}
	IniFile ini;
	ParseIni(cfg.file, text, ini, cfg.errors, ServerRaw, "");

	/* [rlogin] first, so named sections inherit from it */
	for (size_t i = 0; i < ini.sections.size(); i++)
		if (ini.sections[i].name == "rlogin") ApplyRlogin(ini.sections[i], cfg.file, base, cfg.errors);

	bool baseSeen = false;
	for (size_t i = 0; i < ini.sections.size(); i++) {
		const IniSection& s = ini.sections[i];
		if (s.name == "server") {
			for (size_t k = 0; k < s.entries.size(); k++) {
				const IniEntry& e = s.entries[k];
				if (e.key == "maxnodes") GetInt(e, cfg.file, 1, 999, cfg.maxnodes, cfg.errors);
				else if (e.key == "consolebase") GetInt(e, cfg.file, 0, 65000, cfg.consolebase, cfg.errors);
				else if (e.key == "timelimit") GetInt(e, cfg.file, 1, 1440, cfg.timelimit, cfg.errors);
				else if (e.key == "idletimeout") GetInt(e, cfg.file, 0, 1440, cfg.idletimeout, cfg.errors);
				else if (e.key == "hangupgrace") GetInt(e, cfg.file, 0, 3600, cfg.hangupgrace, cfg.errors);
				else if (e.key == "keepdrop") GetBool(e, cfg.file, cfg.keepdrop, cfg.errors);
				else if (e.key == "allowroot") GetBool(e, cfg.file, cfg.allowroot, cfg.errors);
				else if (e.key == "lockdown") GetBool(e, cfg.file, cfg.lockdown, cfg.errors);
				else if (e.key == "user") cfg.user = e.value;
				else if (e.key == "ipxbase") GetInt(e, cfg.file, 0, 65000, cfg.ipxbase, cfg.errors);
				else if (e.key == "nodedir") cfg.rundir = e.value[0] == '/' ? e.value : JoinPath(cfg.root, e.value);
				else if (e.key == "logdir") cfg.logdir = e.value[0] == '/' ? e.value : JoinPath(cfg.root, e.value);
				else if (e.key == "acl") cfg.acllayers = SplitList(e.value);
				else Unknown(e, s, cfg.file, cfg.errors);
			}
		} else if (s.name == "rlogin") {
			baseSeen = true;
		} else if (StartsWith(s.name, "rlogin.")) {
			RloginCfg r = base;
			r.name = Upper(s.name.substr(7));
			if (!ValidDoorName(r.name))
				cfg.errors.push_back(Format("%s: listener name must be 1-8 of A-Z 0-9 _ -",
				                            Where(cfg.file, s.line).c_str()));
			ApplyRlogin(s, cfg.file, r, cfg.errors);
			cfg.rlogins.push_back(r);
		} else if (s.name == "telnet") {
			TelnetCfg& t = cfg.telnet;
			for (size_t k = 0; k < s.entries.size(); k++) {
				const IniEntry& e = s.entries[k];
				if (e.key == "enabled") GetBool(e, cfg.file, t.enabled, cfg.errors);
				else if (e.key == "address") t.address = e.value;
				else if (e.key == "port") GetInt(e, cfg.file, 1, 65535, t.port, cfg.errors);
				else if (e.key == "allow") {
					std::string err;
					if (!ParseCidrList(e.value, t.allow, err))
						cfg.errors.push_back(Format("%s: allow: %s", Where(cfg.file, e.line).c_str(), err.c_str()));
				}
				else if (e.key == "login") {
					t.login = Lower(e.value);
					if (t.login != "ask" && t.login != "guest")
						cfg.errors.push_back(Format("%s: login must be ask or guest", Where(cfg.file, e.line).c_str()));
				}
				else if (e.key == "door") t.door = Lower(e.value) == "menu" ? "menu" : Upper(e.value);
				else if (e.key == "maxperip") GetInt(e, cfg.file, 1, 1000, t.maxperip, cfg.errors);
				else if (e.key == "ratelimit") GetInt(e, cfg.file, 1, 100000, t.ratelimit, cfg.errors);
				else if (e.key == "terminal") {
					t.terminal = Lower(e.value);
					if (t.terminal != "auto" && t.terminal != "ansi" && t.terminal != "utf8")
						cfg.errors.push_back(Format("%s: terminal must be auto, ansi or utf8", Where(cfg.file, e.line).c_str()));
				}
				else Unknown(e, s, cfg.file, cfg.errors);
			}
		} else if (s.name == "bbs") {
			static const char* keys[] = { "name", "sysop", "location", "security", "phone",
			                              "birthdate", "lastname", 0 };
			for (size_t k = 0; k < s.entries.size(); k++) {
				const IniEntry& e = s.entries[k];
				bool known = false;
				for (int j = 0; keys[j]; j++) if (e.key == keys[j]) known = true;
				if (!known) Unknown(e, s, cfg.file, cfg.errors);
				else cfg.bbs[e.key] = e.value;
			}
		} else if (s.name == "replace") {
			for (size_t k = 0; k < s.lines.size(); k++) {
				ReplaceRuleText r; r.file = cfg.file; r.line = s.lines[k].first; r.text = s.lines[k].second;
				cfg.rules.push_back(r);
			}
		} else if (StartsWith(s.name, "acl.")) {
			std::string pn = Lower(s.name.substr(4));
			AclProfile& p = cfg.aclprofiles[pn];
			for (size_t k = 0; k < s.entries.size(); k++) ParseAclEntry(s.entries[k], cfg.file, p, cfg.errors);
		} else if (s.name.empty()) {
			/* settings before any section: reported by the parser */
		} else {
			cfg.errors.push_back(Format("%s: unknown section [%s]", Where(cfg.file, s.line).c_str(), s.name.c_str()));
		}
	}
	if (baseSeen || cfg.rlogins.empty()) cfg.rlogins.insert(cfg.rlogins.begin(), base);

	/* rule syntax */
	RuleSet rs;
	for (size_t i = 0; i < cfg.rules.size(); i++) {
		std::string err;
		if (!rs.Add(cfg.rules[i].text, Where(cfg.rules[i].file, cfg.rules[i].line), err))
			cfg.errors.push_back(Where(cfg.rules[i].file, cfg.rules[i].line) + ": " + err);
	}
	/* acl layers refer to known profiles */
	for (size_t i = 0; i < cfg.acllayers.size(); i++) {
		std::string l = cfg.acllayers[i];
		size_t eq = l.find('=');
		std::string prof = Lower(eq == std::string::npos ? l : l.substr(eq + 1));
		if (IEquals(l, "door:%door%")) continue;
		if (eq == std::string::npos && l.find(':') != std::string::npos) {
			cfg.errors.push_back(cfg.file + ": acl layer '" + l + "' needs =PROFILE");
			continue;
		}
		if (!cfg.aclprofiles.count(prof))
			cfg.errors.push_back(cfg.file + ": acl layer '" + l + "' names unknown profile [acl." + prof + "]");
	}
	/* listener ports */
	std::set<int> ports;
	for (size_t i = 0; i < cfg.rlogins.size(); i++) {
		if (!cfg.rlogins[i].enabled) continue;
		if (!ports.insert(cfg.rlogins[i].port).second)
			cfg.errors.push_back(Format("%s: two listeners use port %d", cfg.file.c_str(), cfg.rlogins[i].port));
	}
	if (cfg.telnet.enabled && !ports.insert(cfg.telnet.port).second)
		cfg.errors.push_back(Format("%s: two listeners use port %d", cfg.file.c_str(), cfg.telnet.port));
	return cfg.errors.empty();
}

/* ------------------------------------------------------------ door config -- */

static void CheckDosPathWord(const std::string& w, const std::string& where, const char* key,
                             std::vector<std::string>& errs, bool wild) {
	if (w.find('/') != std::string::npos || w.find(':') != std::string::npos ||
	    w.find("..") != std::string::npos || (!w.empty() && w[0] == '\\')) {
		errs.push_back(where + ": " + key + " entries are relative to the door's directory: '" + w + "'");
		return;
	}
	std::vector<std::string> parts;
	std::string cur;
	for (size_t i = 0; i <= w.size(); i++) {
		if (i == w.size() || w[i] == '\\') { parts.push_back(cur); cur.clear(); }
		else cur += w[i];
	}
	for (size_t i = 0; i < parts.size(); i++) {
		std::string p = parts[i];
		std::string t = p;
		if (wild) { for (size_t k = 0; k < t.size(); k++) if (t[k] == '*' || t[k] == '?') t[k] = 'A'; }
		if (!Valid83(t)) { errs.push_back(where + ": not an 8.3 name in " + key + ": '" + w + "'"); return; }
	}
}

bool LoadDoorCfg(const ServerCfg& srv, const std::string& file, DoorCfg& d) {
	d = DoorCfg();
	d.file = file;
	std::string base = file.substr(file.find_last_of('/') + 1);
	std::string stem = base.substr(0, base.find('.'));
	d.name = Upper(stem);
	d.dir = Lower(stem);
	d.title = d.name;
	if (!ValidDoorName(stem) || !IEquals(base.substr(base.find('.') == std::string::npos ? base.size() : base.find('.')), ".cfg"))
		d.errors.push_back(file + ": door config names are 1-8 characters A-Z 0-9 _ - plus .cfg");

	std::string text;
	if (!ReadFile(file, text)) { d.errors.push_back(file + ": cannot read"); d.ok = false; return false; }
	IniFile ini;
	ParseIni(file, text, ini, d.errors, DoorRaw, "door");
	bool dirSet = false, titleSet = false, runSet = false;

	for (size_t i = 0; i < ini.sections.size(); i++) {
		const IniSection& s = ini.sections[i];
		if (s.name == "door") {
			for (size_t k = 0; k < s.entries.size(); k++) {
				const IniEntry& e = s.entries[k];
				std::string w = Where(file, e.line);
				if (e.key == "dir") { d.dir = e.value; dirSet = true; }
				else if (e.key == "run") { d.run = e.value; runSet = true; }
				else if (e.key == "setup") d.setup = e.value;
				else if (e.key == "title") { d.title = e.value; titleSet = true; }
				else if (e.key == "alias") {
					std::vector<std::string> a = SplitList(e.value);
					for (size_t j = 0; j < a.size(); j++) {
						if (!ValidDoorName(a[j])) d.errors.push_back(w + ": alias '" + a[j] + "' is not 1-8 of A-Z 0-9 _ -");
						d.aliases.push_back(Upper(a[j]));
					}
				}
				else if (e.key == "io") {
					std::string v = Lower(e.value);
					if (v == "console") d.console = true;
					else if (v == "fossil") d.console = false;
					else d.errors.push_back(w + ": io must be fossil or console");
				}
				else if (e.key == "nodes") GetInt(e, file, 1, 255, d.nodes, d.errors);
				else if (e.key == "copydrop") {
					std::vector<std::string> a = SplitList(e.value);
					for (size_t j = 0; j < a.size(); j++) {
						CheckDosPathWord(a[j], w, "copydrop", d.errors, false);
						d.copydrop.push_back(Upper(a[j]));
					}
				}
				else if (e.key == "dropfiles") {
					std::string err;
					if (!ValidDropSpec(e.value, err)) d.errors.push_back(w + ": dropfiles: " + err);
					d.dropfiles = e.value;
				}
				else if (e.key == "delete") {
					std::vector<std::string> a = SplitList(e.value);
					for (size_t j = 0; j < a.size(); j++) {
						CheckDosPathWord(a[j], w, "delete", d.errors, true);
						d.del.push_back(Upper(a[j]));
					}
				}
				else if (e.key == "link") {
					std::vector<std::string> a = SplitList(e.value);
					for (size_t j = 0; j < a.size(); j++) {
						if (a[j].find('/') != std::string::npos || a[j].find("..") != std::string::npos ||
						    !Valid83(a[j]) || a[j].find('.') != std::string::npos)
							d.errors.push_back(w + ": link names a directory under doors/ (8 characters): '" + a[j] + "'");
						d.links.push_back(a[j]);
					}
				}
				else if (e.key == "mount") {
					std::string v = e.value;
					MountCfg m;
					size_t sp = v.find_first_of(" \t");
					std::string drv = Upper(Trim(v.substr(0, sp)));
					if (drv.size() == 2 && drv[1] == ':') drv = drv.substr(0, 1);
					if (sp == std::string::npos || drv.size() != 1 || drv[0] < 'D' || drv[0] > 'Y') {
						d.errors.push_back(w + ": mount needs a drive letter D-Y and a host path, e.g. 'D /srv/cd/game'");
						continue;
					}
					m.drive = drv[0];
					m.host = Trim(v.substr(sp));
					if (m.host.size() >= 2 && m.host[0] == '"' && m.host[m.host.size() - 1] == '"')
						m.host = m.host.substr(1, m.host.size() - 2);
					if (m.host.empty() || m.host[0] != '/') d.errors.push_back(w + ": mount host path must be absolute");
					else if (m.host.find('"') != std::string::npos) d.errors.push_back(w + ": mount path must not contain quotes");
					for (size_t j = 0; j < d.mounts.size(); j++)
						if (d.mounts[j].drive == m.drive) d.errors.push_back(w + ": drive " + drv + " mounted twice");
					d.mounts.push_back(m);
				}
				else if (e.key == "cycles") {
					std::string v = Lower(e.value);
					long n;
					if (v == "max" || v == "auto" || StartsWith(v, "max ") || StartsWith(v, "auto "))
						d.errors.push_back(w + ": cycles=" + v + " must not be used in nodes; use a number, e.g. 20000 for protected-mode programs");
					else if (StartsWith(v, "fixed ") && ParseInt(v.substr(6), n) && n > 0) d.cycles = ToStr(n);
					else if (ParseInt(v, n) && n >= 100 && n <= 1000000) d.cycles = ToStr(n);
					else d.errors.push_back(w + ": cycles must be a number from 100 to 1000000");
				}
				else if (e.key == "timelimit") GetInt(e, file, 1, 1440, d.timelimit, d.errors);
				else if (e.key == "idletimeout") GetInt(e, file, 0, 1440, d.idletimeout, d.errors);
				else if (e.key == "terminal") {
					d.terminal = Lower(e.value);
					if (d.terminal != "auto" && d.terminal != "ansi" && d.terminal != "utf8")
						d.errors.push_back(w + ": terminal must be auto, ansi or utf8");
				}
				else if (e.key == "graphics") {
					d.graphics = Lower(e.value);
					if (d.graphics != "placeholder" && d.graphics != "end")
						d.errors.push_back(w + ": graphics must be placeholder or end");
				}
				else if (e.key == "menu") GetBool(e, file, d.menu, d.errors);
				else if (e.key == "replace") GetBool(e, file, d.replace, d.errors);
				else if (e.key == "ipx") GetBool(e, file, d.ipx, d.errors);
				else Unknown(e, s, file, d.errors);
			}
		} else if (s.name == "batch") {
			d.hasBatch = true;
			for (size_t k = 0; k < s.lines.size(); k++) d.batch.push_back(s.lines[k].second);
		} else if (s.name == "replace") {
			for (size_t k = 0; k < s.lines.size(); k++) {
				ReplaceRuleText r; r.file = file; r.line = s.lines[k].first; r.text = s.lines[k].second;
				d.rules.push_back(r);
			}
		} else if (s.name == "dosbox") {
			for (size_t k = 0; k < s.entries.size(); k++) {
				const IniEntry& e = s.entries[k];
				size_t dot = e.key.find('.');
				std::string sec = dot == std::string::npos ? "" : e.key.substr(0, dot);
				std::string prop = dot == std::string::npos ? "" : e.key.substr(dot + 1);
				if (sec.empty() || prop.empty())
					d.errors.push_back(Where(file, e.line) + ": [dosbox] lines are section.property=value");
				else if (sec == "autoexec")
					d.errors.push_back(Where(file, e.line) + ": [dosbox] can't change autoexec; use run= or [batch]");
				else if (!KnownDosboxSection(sec) || !KnownDosboxProperty(sec, prop))
					d.errors.push_back(Where(file, e.line) + ": unknown DOSBox section '" + sec + "'");
				else if (e.value.find('\n') != std::string::npos)
					d.errors.push_back(Where(file, e.line) + ": bad value");
				else d.dosbox.push_back(std::make_pair(e.key, e.value));
			}
		} else if (s.name == "acl") {
			d.hasAcl = true;
			for (size_t k = 0; k < s.entries.size(); k++) ParseAclEntry(s.entries[k], file, d.acl, d.errors);
		} else if (s.name == "bbs") {
			static const char* keys[] = { "name", "sysop", "location", "security", "phone",
			                              "birthdate", "lastname", 0 };
			for (size_t k = 0; k < s.entries.size(); k++) {
				const IniEntry& e = s.entries[k];
				bool known = false;
				for (int j = 0; keys[j]; j++) if (e.key == keys[j]) known = true;
				if (!known) Unknown(e, s, file, d.errors);
				else d.bbs[e.key] = e.value;
			}
		} else if (StartsWith(s.name, "dropfile ")) {
			CustomDrop c;
			c.name = Upper(Trim(s.name.substr(9)));
			if (!Valid83(c.name)) d.errors.push_back(Where(file, s.line) + ": drop file name must be 8.3");
			for (size_t k = 0; k < s.lines.size(); k++) c.lines.push_back(s.lines[k].second);
			d.customdrops.push_back(c);
		} else {
			d.errors.push_back(Format("%s: unknown section [%s]", Where(file, s.line).c_str(), s.name.c_str()));
		}
	}
	(void)titleSet;
	if (!runSet && !d.hasBatch) d.errors.push_back(file + ": run= is required (or a [batch] section)");
	if (d.run.find('\n') != std::string::npos) d.errors.push_back(file + ": bad run=");

	/* the directory */
	if (d.dir.find('/') != std::string::npos || d.dir.find("..") != std::string::npos || d.dir.empty()) {
		d.errors.push_back(file + ": dir= names a directory under doors/, not a path");
	} else {
		std::string found;
		if (FindNoCase(srv.doorsdir, d.dir, found) && IsDir(JoinPath(srv.doorsdir, found))) d.dir = found;
		else d.errors.push_back(Format("%s: directory doors/%s not found%s", file.c_str(), d.dir.c_str(),
		                               dirSet ? "" : " (set dir= if it has another name)"));
		if (!Valid83(Upper(d.dir)) || d.dir.find('.') != std::string::npos)
			d.errors.push_back(file + ": door directory name must be 1-8 characters without a dot: '" + d.dir + "'");
	}
	for (size_t i = 0; i < d.links.size(); i++) {
		std::string found;
		if (FindNoCase(srv.doorsdir, d.links[i], found) && IsDir(JoinPath(srv.doorsdir, found))) d.links[i] = found;
		else d.errors.push_back(file + ": link: directory doors/" + d.links[i] + " not found");
	}
	for (size_t i = 0; i < d.mounts.size(); i++)
		if (!d.mounts[i].host.empty() && d.mounts[i].host[0] == '/' && !IsDir(d.mounts[i].host))
			d.errors.push_back(file + ": mount: host directory " + d.mounts[i].host + " not found");

	if (!d.copydrop.empty() && d.nodes > 1)
		d.errors.push_back(file + ": copydrop with nodes above 1 would let callers overwrite each other's drop file; "
		                   "use C:\\BBS\\ in the door's setup, or a COPY line into NODE%NODE% in [batch]");

	CheckBatchLines(d, d.errors);

	/* replacement rules */
	RuleSet rs;
	for (size_t i = 0; i < d.rules.size(); i++) {
		std::string err;
		if (!rs.Add(d.rules[i].text, Where(d.rules[i].file, d.rules[i].line), err))
			d.errors.push_back(Where(d.rules[i].file, d.rules[i].line) + ": " + err);
	}
	d.ok = d.errors.empty();
	return d.ok;
}

void CheckBatchLines(const DoorCfg& d, std::vector<std::string>& errs) {
	std::vector<std::string> lines = d.batch;
	if (!d.run.empty()) lines.push_back(d.run);
	for (size_t i = 0; i < lines.size(); i++) {
		std::string u = Upper(Trim(lines[i]));
		if (!u.empty() && u[0] == '@') u = Trim(u.substr(1));
		std::string first = u.substr(0, u.find_first_of(" \t/"));
		size_t bs = first.find_last_of('\\');
		if (bs != std::string::npos) first = first.substr(bs + 1);
		std::string stem = first.substr(0, first.find('.'));
		if (stem == "BNU" || stem == "X00" || stem == "SHARE" || stem == "FAKESHAR" ||
		    (stem == "LH" && (u.find("BNU") != std::string::npos || u.find("X00") != std::string::npos)))
			errs.push_back(d.file + ": [batch]/run: '" + lines[i] + "' is not needed: FOSSIL and SHARE are built in");
		if (first == "FOR")
			errs.push_back(d.file + ": [batch]: DOSBox's shell has no FOR: '" + lines[i] + "'");
		if (first == "IF" && (u.find('(') != std::string::npos))
			errs.push_back(d.file + ": [batch]: DOSBox's shell has no IF ( ... ) blocks; the lines inside always run. "
			               "Use delete= for clean-up: '" + lines[i] + "'");
		if (u == ")" || u == "(")
			errs.push_back(d.file + ": [batch]: block parentheses are not supported");
	}
}

/* Find the program a command line starts in the door's directory. */
static bool FindProgram(const std::string& doordir, const std::string& cmdline, std::string& prog) {
	std::string c = Trim(cmdline);
	if (!c.empty() && c[0] == '@') c = Trim(c.substr(1));
	std::string first = c.substr(0, c.find_first_of(" \t/"));
	prog = first;
	if (first.empty()) return false;
	if (first.find('%') != std::string::npos) return true;    /* can't know */
	std::string u = Upper(first);
	static const char* internal[] = { "CALL", "CD", "ECHO", "SET", "COPY", "DEL", "IF", "GOTO",
	                                  "REM", "CLS", "PAUSE", "TYPE", "DIR", "CHDIR", "MD", "MKDIR",
	                                  "REN", "ERASE", "PATH", "SHIFT", "C:", "D:", "EXIT", 0 };
	for (int i = 0; internal[i]; i++) if (u == internal[i]) return true;
	if (u.find('\\') != std::string::npos) return true;       /* a DOS path: can't check */
	std::string dir = doordir, found;
	bool hasExt = u.find('.') != std::string::npos;
	if (hasExt) return FindNoCase(dir, u, found);
	static const char* exts[] = { ".COM", ".EXE", ".BAT", 0 };
	for (int i = 0; exts[i]; i++) if (FindNoCase(dir, u + exts[i], found)) return true;
	return false;
}

static const char* const kDropNames[] = {
	"DOOR.SYS", "DORINFO1.DEF", "DOORFILE.SR", "CHAIN.TXT", "DOOR32.SYS", "CALLINFO.BBS",
	"SFDOORS.DAT", "TRIBBS.SYS", "EXITINFO.BBS", "PCBOARD.SYS", 0
};

static void ScanDoorDir(const std::string& path, const std::string& rel, int depth,
                        std::vector<std::string>& warns, const DoorCfg& d) {
	std::vector<std::string> names = ListDir(path);
	std::map<std::string, std::string> seen;
	for (size_t i = 0; i < names.size(); i++) {
		const std::string& n = names[i];
		std::string full = JoinPath(path, n);
		std::string u = Upper(n);
		std::string shown = rel.empty() ? n : rel + "/" + n;
		if (seen.count(u))
			warns.push_back(d.name + ": names differ only in case: " + seen[u] + " and " + shown);
		seen[u] = shown;
		if (!Valid83(u))
			warns.push_back(d.name + ": not an 8.3 name: " + shown + " (short names can differ between nodes)");
		if (depth == 0) {
			for (int k = 0; kDropNames[k]; k++)
				if (u == kDropNames[k] ||
				    (StartsWith(u, "DORINFO") && u.size() == 12 && u.substr(8) == ".DEF" && !strcmp(kDropNames[k], "DORINFO1.DEF"))) {
					warns.push_back(d.name + ": the archive ships an old drop file " + shown +
					                " that the door might read instead of the current one" +
					                (d.copydrop.empty() ? "" : " (fine if it is replaced by copydrop)"));
					break;
				}
		}
		if (IsDir(full) && depth < 8) {
			struct stat st;
			if (lstat(full.c_str(), &st) == 0 && !S_ISLNK(st.st_mode))
				ScanDoorDir(full, shown, depth + 1, warns, d);
		}
	}
}

std::vector<DoorCfg> LoadAllDoors(const ServerCfg& srv) {
	std::vector<DoorCfg> doors;
	std::string dir = JoinPath(srv.cfgdir, "doors");
	std::vector<std::string> names = ListDir(dir);
	std::sort(names.begin(), names.end());
	for (size_t i = 0; i < names.size(); i++) {
		if (Lower(names[i]).size() < 5 || Lower(names[i]).substr(names[i].size() - 4) != ".cfg") continue;
		DoorCfg d;
		LoadDoorCfg(srv, JoinPath(dir, names[i]), d);
		doors.push_back(d);
	}
	/* names and aliases must be unique, case-insensitively */
	std::map<std::string, std::string> owner;
	for (size_t i = 0; i < doors.size(); i++) {
		std::vector<std::string> all = doors[i].aliases;
		all.insert(all.begin(), doors[i].name);
		for (size_t k = 0; k < all.size(); k++) {
			if (owner.count(all[k]) && owner[all[k]] != doors[i].name) {
				doors[i].errors.push_back(doors[i].file + ": name or alias " + all[k] + " is also used by " + owner[all[k]]);
				doors[i].ok = false;
			} else owner[all[k]] = doors[i].name;
		}
	}
	return doors;
}

const DoorCfg* FindDoor(const std::vector<DoorCfg>& doors, const std::string& name) {
	std::string u = Upper(Trim(name));
	for (size_t i = 0; i < doors.size(); i++) {
		if (doors[i].name == u) return &doors[i];
		for (size_t k = 0; k < doors[i].aliases.size(); k++) if (doors[i].aliases[k] == u) return &doors[i];
	}
	return 0;
}

int CheckAll(const ServerCfg& srv, const std::string& only, bool verbose) {
	int errors = 0, warnings = 0;
	ServerCfg cfg = srv;
	bool sok = LoadServerCfg(cfg);
	if (only.empty()) {
		for (size_t i = 0; i < cfg.errors.size(); i++) printf("error: %s\n", cfg.errors[i].c_str());
		errors += (int)cfg.errors.size();
		if (sok && verbose) printf("server.cfg: ok\n");
		/* config/dosbox.cfg */
		std::string dbc = JoinPath(cfg.cfgdir, "dosbox.cfg"), text;
		if (ReadFile(dbc, text)) {
			IniFile ini; std::vector<std::string> errs;
			ParseIni(dbc, text, ini, errs, 0, "");
			for (size_t i = 0; i < ini.sections.size(); i++) {
				const std::string& n = ini.sections[i].name;
				if (n == "autoexec")
					errs.push_back(Format("%s:%d: dosbox.cfg must not contain [autoexec] (DOSBox appends it to every node's)",
					                      dbc.c_str(), ini.sections[i].line));
				else if (!KnownDosboxSection(n))
					errs.push_back(Format("%s:%d: unknown DOSBox section [%s]", dbc.c_str(), ini.sections[i].line, n.c_str()));
			}
			for (size_t i = 0; i < errs.size(); i++) printf("error: %s\n", errs[i].c_str());
			errors += (int)errs.size();
		}
		/* listener mapping */
		for (size_t i = 0; i < cfg.rlogins.size(); i++) {
			const RloginCfg& r = cfg.rlogins[i];
			if (!r.enabled) continue;
			bool user = r.client.Has("user") || r.server.Has("user") || r.term.Has("user");
			bool door = !r.door.empty() || r.client.Has("door") || r.server.Has("door") || r.term.Has("door");
			if (!user || !door) {
				printf("warning: rlogin%s%s: %%user%% and %%door%% are not mapped, so this listener won't open. "
				       "Run 'dosbox4doors sniff' to see what your BBS sends.\n",
				       r.name.empty() ? "" : ".", r.name.c_str());
				warnings++;
			}
		}
	}
	std::vector<DoorCfg> doors = LoadAllDoors(cfg);
	bool any = false;
	for (size_t i = 0; i < doors.size(); i++) {
		DoorCfg& d = doors[i];
		if (!only.empty() && !IEquals(only, d.name)) continue;
		any = true;
		std::vector<std::string> warns;
		std::string ddir = JoinPath(cfg.doorsdir, d.dir);
		if (IsDir(ddir)) {
			std::string prog;
			if (!d.run.empty() && !FindProgram(ddir, d.run, prog))
				d.errors.push_back(d.file + ": run: program '" + prog + "' not found in doors/" + d.dir);
			if (!d.setup.empty() && !FindProgram(ddir, d.setup, prog))
				d.errors.push_back(d.file + ": setup: program '" + prog + "' not found in doors/" + d.dir);
			ScanDoorDir(ddir, "", 0, warns, d);
		}
		for (size_t k = 0; k < d.errors.size(); k++) printf("error: %s\n", d.errors[k].c_str());
		for (size_t k = 0; k < warns.size(); k++) printf("warning: %s\n", warns[k].c_str());
		errors += (int)d.errors.size();
		warnings += (int)warns.size();
		if (d.errors.empty())
			printf("%-8s ok  (%s, %s, %d node%s) %s\n", d.name.c_str(), d.title.c_str(),
			       d.console ? "console" : "fossil", d.nodes, d.nodes == 1 ? "" : "s",
			       warns.empty() ? "" : "with warnings");
	}
	if (!only.empty() && !any) { printf("error: no door named %s in config/doors\n", only.c_str()); errors++; }
	if (only.empty()) {
		std::vector<std::string> dirs = ListDir(cfg.doorsdir);
		std::sort(dirs.begin(), dirs.end());
		for (size_t i = 0; i < dirs.size(); i++) {
			if (!IsDir(JoinPath(cfg.doorsdir, dirs[i]))) continue;
			bool used = false;
			for (size_t k = 0; k < doors.size(); k++) {
				if (IEquals(doors[k].dir, dirs[i])) used = true;
				for (size_t j = 0; j < doors[k].links.size(); j++) if (IEquals(doors[k].links[j], dirs[i])) used = true;
			}
			if (!used) {
				printf("warning: doors/%s has no config, so callers can't use it ('dosbox4doors new %s' writes one)\n",
				       dirs[i].c_str(), dirs[i].c_str());
				warnings++;
			}
		}
	}
	printf("%d error%s, %d warning%s\n", errors, errors == 1 ? "" : "s", warnings, warnings == 1 ? "" : "s");
	return errors;
}

/* ----------------------------------------------------------------- ACL -- */

static void MergeLayer(AclProfile& into, const AclProfile& layer) {
	if (layer.def != ACC_UNSET) into.def = layer.def;
	for (size_t i = 0; i < layer.rules.size(); i++) {
		const std::string& p = layer.rules[i].path;
		std::vector<AclRule> keep;
		for (size_t k = 0; k < into.rules.size(); k++) {
			const std::string& q = into.rules[k].path;
			bool below = q == p || (StartsWith(q, p) && (p[p.size() - 1] == '\\' || q[p.size()] == '\\'));
			if (!below) keep.push_back(into.rules[k]);
		}
		keep.push_back(layer.rules[i]);
		into.rules = keep;
	}
}

AclProfile BuildAcl(const ServerCfg& srv, const DoorCfg& d, const std::string& listener,
                    bool console, const std::string& user, bool& any) {
	AclProfile res;
	any = false;
	std::vector<std::string> layers = srv.acllayers;
	if (layers.empty()) layers.push_back("door:%door%");
	for (size_t i = 0; i < layers.size(); i++) {
		std::string l = layers[i];
		if (IEquals(l, "door:%door%")) {
			if (d.hasAcl) { MergeLayer(res, d.acl); any = true; }
			continue;
		}
		size_t eq = l.find('=');
		std::string cond = eq == std::string::npos ? "" : Lower(Trim(l.substr(0, eq)));
		std::string prof = Lower(Trim(eq == std::string::npos ? l : l.substr(eq + 1)));
		bool apply = cond.empty();
		if (StartsWith(cond, "door:")) apply = IEquals(cond.substr(5), d.name);
		else if (StartsWith(cond, "listener:")) apply = IEquals(cond.substr(9), listener);
		else if (StartsWith(cond, "io:")) apply = IEquals(cond.substr(3), console ? "console" : "fossil");
		else if (StartsWith(cond, "user:")) apply = IEquals(cond.substr(5), user);
		std::map<std::string, AclProfile>::const_iterator it = srv.aclprofiles.find(prof);
		if (apply && it != srv.aclprofiles.end()) { MergeLayer(res, it->second); any = true; }
	}
	return res;
}

/* ------------------------------------------------------------ identity -- */

bool FieldMap::Has(const std::string& token) const {
	if (!regex.empty()) {
		for (size_t i = 0; i < groups.size(); i++) if (groups[i] == token) return true;
		return false;
	}
	std::string t = Lower(tmpl);
	if (token == "door" && t.find("%game%") != std::string::npos) return true;
	return t.find("%" + token + "%") != std::string::npos;
}

static std::string RegexEscape(char c) {
	if (strchr("\\^$.|?*+()[]{}", c)) return std::string("\\") + c;
	return std::string(1, c);
}

/* Template -> regex; names receives the token order. */
static std::string TemplateRegex(const std::string& tmpl, std::vector<std::string>& names) {
	std::string re = "^";
	std::string l = Lower(tmpl);
	size_t i = 0;
	while (i < tmpl.size()) {
		if (tmpl[i] == '%') {
			size_t e = l.find('%', i + 1);
			if (e != std::string::npos) {
				std::string tok = l.substr(i + 1, e - i - 1);
				if (tok == "user" || tok == "door" || tok == "game" || tok == "node" || tok == "ignore") {
					if (tok == "game") tok = "door";
					names.push_back(tok);
					re += tok == "node" ? "\\s*([0-9]+)\\s*" : "(.*?)";
					i = e + 1;
					continue;
				}
			}
		}
		re += RegexEscape(tmpl[i]);
		i++;
	}
	return re + "$";
}

static bool MatchField(const std::string& value, const FieldMap& fm, const char* fname,
                       Identity& id, std::string& err) {
	if (fm.Empty()) return true;
	std::vector<std::string> names;
	std::string re;
	if (!fm.regex.empty()) { re = fm.regex; names = fm.groups; }
	else re = TemplateRegex(fm.tmpl, names);
	std::smatch m;
	try {
		std::regex rx(re);
		if (!std::regex_match(value, m, rx)) {
			err = std::string(fname) + " field doesn't match its template";
			return false;
		}
	} catch (const std::regex_error&) {
		err = std::string(fname) + ": bad pattern";
		return false;
	}
	for (size_t i = 0; i < names.size() && i + 1 < m.size(); i++) {
		std::string v = Trim(m[i + 1].str());
		if (names[i] == "user") id.user = v;
		else if (names[i] == "door") id.door = v;
		else if (names[i] == "node") id.node = v;
	}
	return true;
}

bool ParseIdentity(const std::string fields[3], const RloginCfg& cfg, Identity& id, std::string& err) {
	id = Identity();
	std::string term = fields[2];
	size_t sl = term.find_last_of('/');
	if (sl != std::string::npos) {
		std::string sp = term.substr(sl + 1);
		long v;
		if (sp.empty() || ParseInt(sp, v)) term = term.substr(0, sl);
	}
	if (!MatchField(fields[0], cfg.client, "client-user", id, err)) return false;
	if (!MatchField(fields[1], cfg.server, "server-user", id, err)) return false;
	if (!MatchField(term, cfg.term, "terminal", id, err)) return false;
	if (!cfg.door.empty()) id.door = cfg.door;
	if (cfg.nodemode == "assign") id.node.clear();
	if (Trim(id.user).empty()) { err = "no user name"; return false; }
	if (Trim(id.door).empty()) { err = "no door name"; return false; }
	if (cfg.nodemode == "given" && id.node.empty()) { err = "no node number (nodemode=given)"; return false; }
	return true;
}

std::string SanitizeUser(const std::string& raw) {
	/* valid UTF-8 with non-ASCII bytes -> convert; otherwise the bytes are CP437 */
	bool utf8 = false, bad = false;
	for (size_t i = 0; i < raw.size() && !bad; i++) {
		uint8_t c = (uint8_t)raw[i];
		if (c < 0x80) continue;
		int n = (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : -1;
		if (n < 0) { bad = true; break; }
		for (int k = 1; k <= n; k++)
			if (i + k >= raw.size() || ((uint8_t)raw[i + k] & 0xC0) != 0x80) bad = true;
		utf8 = true;
		i += n;
	}
	std::string s = (utf8 && !bad) ? Utf8ToCp437(raw) : raw;
	std::string out;
	bool space = false;
	for (size_t i = 0; i < s.size(); i++) {
		uint8_t c = (uint8_t)s[i];
		if (c < 0x20 || c == 0x7F || c == 0xFF) c = ' ';
		if (strchr("%\"<>|&", c) && c) continue;
		if (c == ' ' || c == '\t') { space = true; continue; }
		if (space && !out.empty()) out += ' ';
		space = false;
		out += (char)c;
	}
	if (out.size() > 35) out = Trim(out.substr(0, 35));
	return out;
}

int UserNumber(const ServerCfg& srv, const std::string& user) {
	MakeDirs(srv.datadir);
	std::string path = JoinPath(srv.datadir, "USERS.LST");
	int fd = open(path.c_str(), O_RDWR | O_CREAT, 0644);
	if (fd < 0) return 1;
	flock(fd, LOCK_EX);
	std::string text;
	char buf[4096];
	ssize_t n;
	while ((n = read(fd, buf, sizeof(buf))) > 0) text.append(buf, (size_t)n);
	int num = 0, found = 0;
	size_t pos = 0;
	while (pos < text.size()) {
		size_t nl = text.find('\n', pos);
		std::string l = Trim(text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos));
		pos = nl == std::string::npos ? text.size() : nl + 1;
		if (l.empty()) continue;
		num++;
		if (IEquals(l, user)) { found = num; break; }
	}
	if (!found) {
		std::string add = user + "\r\n";
		if (!text.empty() && text[text.size() - 1] != '\n') add = "\r\n" + add;
		if (write(fd, add.data(), add.size()) == (ssize_t)add.size()) found = num + 1;
		else found = 1;
	}
	flock(fd, LOCK_UN);
	close(fd);
	return found;
}

/* ------------------------------------------------------------- templates -- */

std::string DefaultServerCfgText() {
	return
"# DOSBox4Doors server configuration.\n"
"# '#' or ';' at the start of a line is a comment. Unknown keys are errors.\n"
"# 'dosbox4doors check' validates this file and every door config.\n"
"\n"
"[server]\n"
"# Callers at once, all doors together.\n"
"maxnodes=32\n"
"# Sysop view of node N on 127.0.0.1:(consolebase+N); 0 turns it off.\n"
"consolebase=2400\n"
"# Minutes per session, and minutes without input (0 = no idle limit).\n"
"timelimit=60\n"
"idletimeout=10\n"
"# Seconds a door gets to save and quit after the caller hangs up.\n"
"hangupgrace=30\n"
"# Keep the last session's drop files in run/ for debugging.\n"
"keepdrop=no\n"
"# When started as root, bind the ports and then run as this user.\n"
"#user=doors\n"
"# Nodes never run as root unless this is yes (for containers).\n"
"allowroot=no\n"
"# IPX for doors with ipx=yes: UDP relay ports from this number (0 = off).\n"
"ipxbase=0\n"
"# Access control layers, e.g.:  acl=base, door:%door%, listener:telnet=guest\n"
"#acl=\n"
"\n"
"[rlogin]\n"
"enabled=yes\n"
"address=127.0.0.1\n"
"port=5130\n"
"# For a BBS on another host: address=0.0.0.0 and allow=192.0.2.10, 10.0.0.0/8\n"
"allow=\n"
"# What your BBS sends in the three rlogin fields. Run 'dosbox4doors sniff'\n"
"# and type the matching templates here: %user%, %door%, %node%, %ignore%.\n"
"# Until %user% and %door% are mapped the rlogin listener doesn't open.\n"
"# Examples: examples/rlogin.txt\n"
"clientuser=\n"
"serveruser=\n"
"terminal=\n"
"nodemode=auto\n"
"handshaketimeout=10\n"
"\n"
"[telnet]\n"
"# Multi-session telnet listener with a login prompt and a door menu.\n"
"enabled=no\n"
"address=127.0.0.1\n"
"port=2300\n"
"allow=\n"
"login=ask\n"
"door=menu\n"
"\n"
"[bbs]\n"
"# Values written to the drop files.\n"
"name=My BBS\n"
"sysop=Sysop\n"
"location=Somewhere\n"
"security=50\n"
"\n"
"[replace]\n"
"# Text replacement for every door, e.g.:\n"
"# \"Your SysOp is: *\" = \"Your SysOp is: %sysop%\"\n";
}

std::string NewDoorCfgText(const ServerCfg& srv, const std::string& name, const std::string& dir) {
	std::string ddir = JoinPath(srv.doorsdir, dir);
	std::vector<std::string> files = ListDir(ddir), progs;
	std::sort(files.begin(), files.end());
	for (size_t i = 0; i < files.size(); i++) {
		std::string u = Upper(files[i]);
		if (u.size() > 4) {
			std::string e = u.substr(u.size() - 4);
			if (e == ".EXE" || e == ".COM" || e == ".BAT") progs.push_back(u);
		}
	}
	std::string t;
	t += "# Door " + Upper(name) + ", directory doors/" + dir + " (C:\\DOORS\\" + Upper(dir) + ")\n";
	t += "# The node sees drop files for this caller in C:\\BBS\\ (all common formats).\n";
	t += "# Variables in run= and [batch]: %NODE% %DOOR% %BBS% %DROP% %COMPORT% %USERNAME%\n\n";
	if (!IEquals(name, dir)) t += "dir=" + dir + "\n";
	t += "title=" + Upper(name) + "\n";
	t += "# Programs found in the directory:";
	if (progs.empty()) t += " (none)";
	for (size_t i = 0; i < progs.size(); i++) t += (i ? ", " : " ") + progs[i];
	t += "\n";
	std::string guess = progs.empty() ? "START" : progs[0].substr(0, progs[0].size() - 4);
	for (size_t i = 0; i < progs.size(); i++)
		if (progs[i].find("SETUP") == std::string::npos && progs[i].find("CONFIG") == std::string::npos &&
		    progs[i].find("INSTALL") == std::string::npos && progs[i].find("MAINT") == std::string::npos) {
			guess = progs[i].substr(0, progs[i].size() - 4); break;
		}
	t += "run=" + guess + "\n";
	for (size_t i = 0; i < progs.size(); i++)
		if (progs[i].find("SETUP") != std::string::npos || progs[i].find("CONFIG") != std::string::npos ||
		    progs[i].find("INSTALL") != std::string::npos) {
			t += "setup=" + progs[i].substr(0, progs[i].size() - 4) + "\n"; break;
		}
	t += "# Callers allowed at once (1 = single-node door).\n";
	t += "nodes=1\n";
	t += "# io=console for programs without comm support.\n";
	t += "#io=fossil\n";
	t += "# For doors that only read their drop file from their own directory:\n";
	t += "#copydrop=DOOR.SYS\n";
	t += "# Files to delete before start when nobody else is in this door:\n";
	t += "#delete=INUSE.FLG\n";
	t += "# Every text drop file is written; binary ones only on request:\n";
	t += "#dropfiles=all PCBOARD.SYS EXITINFO.BBS\n";
	t += "#cycles=3000\n";
	return t;
}

} /* namespace d4d */
