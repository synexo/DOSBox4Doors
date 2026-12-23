/*
 *  textreplace.h - DOSBox4Doors: text replacement (branding) engine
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
 *  Plain C++, no DOSBox dependencies: used by the node (caller link and
 *  console renderer) and by the `replace` sysop command.
 */
#ifndef DOSBOX4DOORS_TEXTREPLACE_H
#define DOSBOX4DOORS_TEXTREPLACE_H

#include <stdint.h>
#include <string>
#include <vector>
#include <map>

namespace d4d {

enum { RW_DEFAULT = 0, RW_FIT = 1, RW_FREE = 2 };

struct RPatItem { int kind; uint8_t ch; };     /* kind: 0 char, 1 '?', 2 '*' */
struct RRepItem { int kind; std::string text; int arg; };
	/* kind: 0 literal (CP437), 1 capture {arg}, 2 color |arg */

struct RRule {
	std::vector<RPatItem> pat;
	std::vector<RRepItem> rep;
	bool nocase;
	int width;
	int stars;
	std::string where;      /* "file:line" */
	std::string text;       /* rule as written (UTF-8) */
	unsigned long matches;
	unsigned long cuts;
};

class RuleSet {
public:
	/* Values for %bbs% %sysop% %user% %node% %door% %title% (CP437). */
	std::map<std::string, std::string> vars;
	std::vector<RRule> rules;

	/* Parse one rule line ("pattern" = "replacement" [options]). Rules are
	   tried in the order added. Returns false with err on a syntax error. */
	bool Add(const std::string& line, const std::string& where, std::string& err);
	bool Empty() const { return rules.empty(); }

	/* Node rule file: "set NAME value" and "rule WHERE TEXT" lines. */
	std::string Serialize() const;
	bool Load(const std::string& data, std::string& err);
	std::string Report(bool unusedOnly) const;   /* counts per rule */
};

/* Fossil mode: replacement in the byte stream sent to the caller. */
class StreamReplacer {
public:
	explicit StreamReplacer(RuleSet* rs);
	/* Feed door output; whatever can no longer start a match is appended to
	   out at once. */
	void Feed(const uint8_t* data, size_t n, std::string& out);
	/* No output for a while (30 ms): release everything held. */
	void Release(std::string& out);
	bool Holding() const { return !hold.empty() || !esc.empty(); }
	bool Active() const { return rs && !rs->Empty() && !disabled; }
	bool InZmodem() const { return zmodem; }
	void EndZmodem() { zmodem = false; zfin = 0; ztail.clear(); }
	bool disabled;          /* replace=no */

private:
	struct Item {
		std::string pre;    /* invisible bytes (SGR) before this character */
		uint8_t ch;
		int cuf;            /* >0: part of ESC[nC run, id of the run */
	};
	RuleSet* rs;
	std::vector<Item> hold;
	std::string esc;        /* incomplete escape sequence */
	std::string pending;    /* invisible bytes not yet attached to a char */
	std::map<int, std::string> cufraw;   /* run id -> original sequence */
	std::map<int, int> cuflen;
	int cufid;
	int col;                /* output column (0-based), -1 unknown */
	int eat;                /* spaces still to drop after a longer replacement */
	bool clip;              /* drop visible text past column 80 */
	/* colour state of the program's output (for restoring after |NN) */
	int fg, bg; bool bold, blink;
	/* Zmodem pass-through */
	bool zmodem;
	std::string ztail;
	unsigned zfin;

	void Byte(uint8_t b, std::string& out);
	void Visible(uint8_t c, std::string& out);
	void Boundary(const std::string& raw, std::string& out);
	void Process(bool final, std::string& out);
	void EmitItems(size_t from, size_t to, std::string& out);
	void EmitChar(uint8_t c, std::string& out);
	void EmitRaw(const std::string& s, std::string& out);
	void TrackSgr(const std::string& seq);
	void TrackCursor(const std::string& seq);
	std::string ColorSeq() const;
	void Commit(size_t start, size_t end, RRule& r,
	            const std::vector<std::pair<size_t, size_t> >& caps, std::string& out);
	void CheckZmodem(uint8_t b);
};

/* Console mode: replacement on screen cells (char | attr << 8).
   Returns the number of cuts. cells is cols*rows words, changed in place. */
int ReplaceCells(RuleSet& rs, uint16_t* cells, int cols, int rows);

/* Run the rules over a capture file (raw door output). */
std::string ReplaceStream(RuleSet& rs, const std::string& data);

/* Match one rule at pos in vis[0..n). Exposed for tests.
   Returns 1 match, 0 no match, 2 need more input. */
int MatchRule(const RRule& r, const uint8_t* vis, size_t n, size_t pos, bool final,
              size_t& end, std::vector<std::pair<size_t, size_t> >& caps);

} /* namespace d4d */

#endif
