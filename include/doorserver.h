/*
 *  doorserver.h - DOSBox4Doors: door server (server mode, sysop tools)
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
 *  Everything declared here is plain C++/POSIX and never touches DOSBox
 *  emulation state: the server runs before SDL or any DOSBox subsystem is
 *  initialised (see DOORSERVER_Main, called at the top of main()).
 */
#ifndef DOSBOX4DOORS_DOORSERVER_H
#define DOSBOX4DOORS_DOORSERVER_H

#include <stdint.h>
#include <string>
#include <vector>
#include <map>

/* Entry hook, called first thing in main(). Returns true when the command
   line selected a DOSBox4Doors subcommand; *rc is then the exit code. */
bool DOORSERVER_Main(int argc, char* argv[], int* rc);

namespace d4d {

/* ------------------------------------------------------------ utilities -- */

std::string Trim(const std::string& s);
std::string Lower(std::string s);
std::string Upper(std::string s);
bool IEquals(const std::string& a, const std::string& b);
bool StartsWith(const std::string& s, const std::string& p);
bool IStartsWith(const std::string& s, const std::string& p);
std::vector<std::string> SplitList(const std::string& s, char sep = ',');
bool ParseBool(const std::string& s, bool& out);
bool ParseInt(const std::string& s, long& out);
std::string Format(const char* fmt, ...)
#ifdef __GNUC__
	__attribute__((format(printf, 1, 2)))
#endif
	;
std::string ToStr(long v);

uint16_t Cp437ToUnicode(uint8_t c);
void AppendUtf8(std::string& s, uint32_t u);
std::string Cp437ToUtf8(const std::string& s);
std::string Utf8ToCp437(const std::string& s);     /* unknown -> '?' */
int UnicodeToCp437(uint32_t u);                     /* -1 if none */

bool Valid83(const std::string& name);              /* NAME[.EXT], DOS chars */
bool ValidDoorName(const std::string& name);        /* 1-8 of A-Z 0-9 _ - */

std::string JoinPath(const std::string& a, const std::string& b);
std::string AbsPath(const std::string& p);          /* realpath, or cwd-joined */
bool IsDir(const std::string& p);
bool IsFile(const std::string& p);
bool Exists(const std::string& p);
bool MakeDirs(const std::string& p);
bool RemoveTree(const std::string& p);
bool EmptyDir(const std::string& p);                /* delete contents, keep dir */
bool ReadFile(const std::string& p, std::string& out);
bool WriteFile(const std::string& p, const std::string& data);
std::vector<std::string> ListDir(const std::string& p);   /* names, no . .. */
/* Find a file in dir, case-insensitively (DOS view of a host directory). */
bool FindNoCase(const std::string& dir, const std::string& name, std::string& found);
/* DOS wildcard match (* and ?) on names, case-insensitive. */
bool WildMatch(const std::string& pat, const std::string& name);

/* Logging: to the server log (if opened) and stderr. */
void LogOpen(const std::string& path);
void Log(const char* fmt, ...)
#ifdef __GNUC__
	__attribute__((format(printf, 1, 2)))
#endif
	;
void SetLogQuiet(bool quiet);   /* stderr echo off (server children) */

/* ----------------------------------------------------------- INI parser -- */

struct IniEntry { std::string key, value; int line; };
struct IniSection {
	std::string name;      /* lower case, e.g. "rlogin.bbs2", "door" */
	int line;
	bool raw;
	std::vector<IniEntry> entries;                     /* key=value sections */
	std::vector<std::pair<int, std::string> > lines;   /* raw sections */
};
struct IniFile {
	std::string path;
	std::vector<IniSection> sections;
};
/* rawSection(name) tells which sections keep their lines verbatim.
   topName is the name of the section before the first header ("" = none
   allowed). Errors are "file:line: message". */
bool ParseIni(const std::string& path, const std::string& text, IniFile& out,
              std::vector<std::string>& errors,
              bool (*rawSection)(const std::string& name),
              const std::string& topName);

/* --------------------------------------------------------------- config -- */

enum Access { ACC_NONE = 0, ACC_READ = 1, ACC_WRITE = 2, ACC_UNSET = -1 };
struct AclRule { std::string path; int access; };    /* path "C:\DOORS" */
struct AclProfile { int def; std::vector<AclRule> rules; AclProfile() : def(ACC_UNSET) {} };

struct Cidr { uint32_t addr, mask; };
bool ParseCidrList(const std::string& s, std::vector<Cidr>& out, std::string& err);
bool CidrAllows(const std::vector<Cidr>& list, uint32_t addr_hostorder);

struct FieldMap {
	std::string tmpl;                    /* template with %user% ... */
	std::string regex;                   /* alternative: regex + groups */
	std::vector<std::string> groups;
	bool Empty() const { return tmpl.empty() && regex.empty(); }
	bool Has(const std::string& token) const;   /* "user", "door", "node" */
};

struct RloginCfg {
	std::string name;                    /* "" for [rlogin], else NAME */
	bool enabled;
	std::string address;
	int port;
	std::vector<Cidr> allow;
	std::string allowText;
	FieldMap client, server, term;
	std::string nodemode;                /* given | assign | auto */
	int handshaketimeout;
	std::string door;                    /* fixed door, or "" */
	std::string terminal;                /* auto | ansi | utf8 */
};

struct TelnetCfg {
	bool enabled;
	std::string address;
	int port;
	std::vector<Cidr> allow;
	std::string login;                   /* ask | guest */
	std::string door;                    /* menu | NAME */
	int maxperip, ratelimit;             /* per IP: sessions, accepts/minute */
	std::string terminal;
};

struct ReplaceRuleText { std::string file; int line; std::string text; };

struct CustomDrop { std::string name; std::vector<std::string> lines; };

struct MountCfg { char drive; std::string host; };

struct DoorCfg {
	std::string name;        /* upper case, = config file name */
	std::string file;        /* config path */
	std::string dir;         /* directory name under doors/, as on disk */
	std::string run, setup, title;
	std::vector<std::string> aliases;
	bool console;
	int nodes;
	std::vector<std::string> copydrop;
	std::string dropfiles;
	std::vector<std::string> del;
	std::vector<std::string> links;
	std::vector<MountCfg> mounts;
	std::string cycles;
	int timelimit, idletimeout;          /* -1 = server's */
	std::string terminal, graphics;
	bool menu, replace, ipx;
	bool hasBatch;
	std::vector<std::string> batch;
	std::vector<ReplaceRuleText> rules;
	std::vector<std::pair<std::string, std::string> > dosbox;
	bool hasAcl;
	AclProfile acl;
	std::map<std::string, std::string> bbs;
	std::vector<CustomDrop> customdrops;
	/* validation */
	bool ok;
	std::vector<std::string> errors, warnings;
	DoorCfg();
};

struct ServerCfg {
	std::string root, cfgdir, doorsdir, logdir, rundir, datadir;
	std::string file;
	int maxnodes, consolebase, timelimit, idletimeout, hangupgrace;
	bool keepdrop, allowroot, lockdown;
	std::string user;
	int ipxbase;
	std::vector<std::string> acllayers;
	std::map<std::string, AclProfile> aclprofiles;
	std::map<std::string, std::string> bbs;
	std::vector<ReplaceRuleText> rules;
	std::vector<RloginCfg> rlogins;
	TelnetCfg telnet;
	std::vector<std::string> errors, warnings;
	ServerCfg();
};

/* Root directory: -root DIR, $DOSBOX4DOORS, else the current directory. */
void SetRoot(ServerCfg& cfg, const std::string& root);
bool LoadServerCfg(ServerCfg& cfg);                    /* errors in cfg.errors */
bool LoadDoorCfg(const ServerCfg& srv, const std::string& file, DoorCfg& d);
/* All door configs in config/doors, validated (d.ok). */
std::vector<DoorCfg> LoadAllDoors(const ServerCfg& srv);
const DoorCfg* FindDoor(const std::vector<DoorCfg>& doors, const std::string& name);
/* `check`: prints a report; returns number of errors. */
int CheckAll(const ServerCfg& srv, const std::string& only, bool verbose);
/* Validation of [batch] lines; appends errors. */
void CheckBatchLines(const DoorCfg& d, std::vector<std::string>& errs);
/* Known DOSBox config sections/properties for [dosbox] and dosbox.cfg. */
bool KnownDosboxSection(const std::string& sec);
bool KnownDosboxProperty(const std::string& sec, const std::string& prop);
/* The commented server.cfg written by `init`. */
std::string DefaultServerCfgText();
std::string NewDoorCfgText(const ServerCfg& srv, const std::string& name,
                           const std::string& dir);
/* Effective ACL for a session (layers merged). */
AclProfile BuildAcl(const ServerCfg& srv, const DoorCfg& d,
                    const std::string& listener, bool console,
                    const std::string& user, bool& any);

/* ------------------------------------------------------------- identity -- */

struct Identity { std::string user, door, node; };
/* rlogin fields -> user/door/node according to the listener mapping.
   Returns false with err set when the fields don't match. */
bool ParseIdentity(const std::string fields[3], const RloginCfg& cfg,
                   Identity& id, std::string& err);
std::string SanitizeUser(const std::string& raw);     /* §10, CP437, <=35 */

/* ----------------------------------------------------------- drop files -- */

struct DropInfo {
	std::string user;        /* sanitized, CP437 */
	std::string realname;
	int usernum;
	int node;                /* door node */
	int comport;             /* 1 fossil, 0 console */
	long baud;
	int timelimit;           /* minutes */
	int rows, cols;
	bool ansi;
	std::string door, title;
	std::map<std::string, std::string> bbs;   /* name sysop location ... */
	std::string dropdir;     /* DOS path of the files, e.g. C:\BBS\ */
	DropInfo();
};
/* Writes all requested formats into dir (uppercase names). Returns the
   list of file names written; err set on failure. */
bool WriteDropFiles(const std::string& dir, const DropInfo& info,
                    const DoorCfg& d, std::vector<std::string>& written,
                    std::string& err);
bool ValidDropSpec(const std::string& spec, std::string& err);

/* ----------------------------------------------------------- user list -- */
int UserNumber(const ServerCfg& srv, const std::string& user);   /* stable */

} /* namespace d4d */

#endif
