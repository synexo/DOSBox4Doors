/*
 *  textreplace.cpp - DOSBox4Doors: text replacement (branding) engine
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
 *  Rule language and behaviour: MULTIUSERDOSBOX.md §6 / README "Text
 *  replacement". Two engines share the rules and the matcher:
 *
 *   - StreamReplacer works on the byte stream a fossil-mode door sends.
 *     Output is held only while it could still be the start of a match;
 *     colour sequences inside text are skipped, ESC[nC counts as n spaces,
 *     any other control or cursor movement ends a match.
 *   - ReplaceCells works on the copied text screen of a console-mode node.
 */
#include "textreplace.h"
#include "doorserver.h"

#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>

namespace d4d {

static const size_t kMaxSpan = 160;      /* visible characters per match */

/* ------------------------------------------------------------- parsing -- */

/* Read a quoted string starting at s[i] == '"'. Produces CP437 bytes; for
   patterns, unescaped * and ? become wildcards (marked in wild[]). */
static bool ReadQuoted(const std::string& s, size_t& i, std::string& out,
                       std::vector<int>& kind, std::string& err) {
	if (i >= s.size() || s[i] != '"') { err = "expected a quoted string"; return false; }
	i++;
	std::string utf;                 /* pending UTF-8 run, converted at the end of each run */
	std::vector<int> ukind;
	out.clear(); kind.clear();
	struct Flush {
		static void Do(std::string& utf, std::string& out, std::vector<int>& kind) {
			std::string c = Utf8ToCp437(utf);
			for (size_t k = 0; k < c.size(); k++) { out += c[k]; kind.push_back(0); }
			utf.clear();
		}
	};
	while (i < s.size()) {
		char c = s[i];
		if (c == '"') { Flush::Do(utf, out, kind); i++; return true; }
		if (c == '\\') {
			if (i + 1 >= s.size()) { err = "backslash at end of string"; return false; }
			char e = s[i + 1];
			if (e == '"' || e == '\\') { utf += e; i += 2; continue; }
			if (e == '*' || e == '?') { Flush::Do(utf, out, kind); out += e; kind.push_back(0); i += 2; continue; }
			if (e == 'x' || e == 'X') {
				if (i + 3 >= s.size() || !isxdigit((unsigned char)s[i + 2]) || !isxdigit((unsigned char)s[i + 3])) {
					err = "\\x needs two hex digits"; return false;
				}
				Flush::Do(utf, out, kind);
				out += (char)strtol(s.substr(i + 2, 2).c_str(), 0, 16);
				kind.push_back(0);
				i += 4;
				continue;
			}
			err = std::string("unknown escape \\") + e;
			return false;
		}
		if (c == '*' || c == '?') {
			Flush::Do(utf, out, kind);
			out += c;
			kind.push_back(c == '*' ? 2 : 1);
			i++;
			continue;
		}
		utf += c;
		i++;
	}
	err = "missing closing quote";
	return false;
}

static const char* const kVarNames[] = { "bbs", "sysop", "user", "node", "door", "title", 0 };

bool RuleSet::Add(const std::string& line, const std::string& where, std::string& err) {
	RRule r;
	r.nocase = false; r.width = RW_DEFAULT; r.stars = 0; r.matches = 0; r.cuts = 0;
	r.where = where; r.text = line;
	size_t i = 0;
	std::string s = Trim(line);
	std::string pat, rep;
	std::vector<int> pk, rk;
	if (!ReadQuoted(s, i, pat, pk, err)) { err = "pattern: " + err; return false; }
	while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) i++;
	if (i >= s.size() || s[i] != '=') { err = "expected = between the two quoted strings"; return false; }
	i++;
	while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) i++;
	if (!ReadQuoted(s, i, rep, rk, err)) { err = "replacement: " + err; return false; }
	std::vector<std::string> opts = SplitList(s.substr(i), ' ');
	for (size_t k = 0; k < opts.size(); k++) {
		std::string o = Lower(opts[k]);
		if (o == "nocase") r.nocase = true;
		else if (o == "fit") r.width = RW_FIT;
		else if (o == "free") r.width = RW_FREE;
		else { err = "unknown option '" + opts[k] + "' (nocase, fit, free)"; return false; }
	}
	if (pat.empty()) { err = "empty pattern"; return false; }
	size_t lits = 0;
	for (size_t k = 0; k < pat.size(); k++) {
		RPatItem it; it.kind = pk[k]; it.ch = (uint8_t)pat[k];
		if (it.kind == 2) {
			r.stars++;
			if (!r.pat.empty() && r.pat.back().kind == 2) continue;   /* ** = * */
		} else lits++;
		r.pat.push_back(it);
	}
	if (lits == 0) { err = "pattern needs at least one character besides wildcards"; return false; }
	if (lits > kMaxSpan) { err = "pattern longer than 160 characters"; return false; }

	/* replacement: {n}, %var%, |NN, || */
	std::string lit;
	for (size_t k = 0; k < rep.size(); k++) {
		char c = rep[k];
		if (c == '{') {
			size_t e = rep.find('}', k);
			long n;
			if (e != std::string::npos && ParseInt(rep.substr(k + 1, e - k - 1), n)) {
				if (n < 1 || n > r.stars) { err = Format("{%ld} but the pattern has %d *", n, r.stars); return false; }
				if (!lit.empty()) { RRepItem li; li.kind = 0; li.text = lit; li.arg = 0; r.rep.push_back(li); lit.clear(); }
				RRepItem ci; ci.kind = 1; ci.arg = (int)n; r.rep.push_back(ci);
				k = e;
				continue;
			}
		}
		if (c == '%') {
			size_t e = rep.find('%', k + 1);
			if (e != std::string::npos) {
				std::string name = Lower(rep.substr(k + 1, e - k - 1));
				bool known = false;
				for (int j = 0; kVarNames[j]; j++) if (name == kVarNames[j]) known = true;
				if (known) {
					std::map<std::string, std::string>::const_iterator it = vars.find(name);
					lit += it == vars.end() ? "" : it->second;
					k = e;
					continue;
				}
			}
		}
		if (c == '|' && k + 1 < rep.size()) {
			if (rep[k + 1] == '|') { lit += '|'; k++; continue; }
			if (k + 2 < rep.size() && isdigit((unsigned char)rep[k + 1]) && isdigit((unsigned char)rep[k + 2])) {
				int n = (rep[k + 1] - '0') * 10 + (rep[k + 2] - '0');
				if (n > 23) { err = Format("|%02d: colour codes are |00 to |23", n); return false; }
				if (!lit.empty()) { RRepItem li; li.kind = 0; li.text = lit; li.arg = 0; r.rep.push_back(li); lit.clear(); }
				RRepItem ci; ci.kind = 2; ci.arg = n; r.rep.push_back(ci);
				k += 2;
				continue;
			}
		}
		lit += c;
	}
	if (!lit.empty()) { RRepItem li; li.kind = 0; li.text = lit; li.arg = 0; r.rep.push_back(li); }
	rules.push_back(r);
	return true;
}

std::string RuleSet::Serialize() const {
	std::string s;
	for (std::map<std::string, std::string>::const_iterator it = vars.begin(); it != vars.end(); ++it) {
		std::string v = it->second;
		for (size_t k = 0; k < v.size(); k++) if (v[k] == '\n' || v[k] == '\r') v[k] = ' ';
		s += "set " + it->first + " " + v + "\n";
	}
	for (size_t i = 0; i < rules.size(); i++) {
		std::string w = rules[i].where;
		for (size_t k = 0; k < w.size(); k++) if (w[k] == '\t' || w[k] == '\n') w[k] = ' ';
		s += "rule " + w + "\t" + rules[i].text + "\n";
	}
	return s;
}

bool RuleSet::Load(const std::string& data, std::string& err) {
	rules.clear();
	size_t pos = 0;
	std::vector<std::pair<std::string, std::string> > pend;
	while (pos < data.size()) {
		size_t nl = data.find('\n', pos);
		std::string l = data.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
		pos = nl == std::string::npos ? data.size() : nl + 1;
		if (StartsWith(l, "set ")) {
			size_t sp = l.find(' ', 4);
			std::string k = l.substr(4, sp == std::string::npos ? std::string::npos : sp - 4);
			vars[k] = sp == std::string::npos ? "" : l.substr(sp + 1);
		} else if (StartsWith(l, "rule ")) {
			size_t tab = l.find('\t');
			if (tab == std::string::npos) continue;
			pend.push_back(std::make_pair(l.substr(5, tab - 5), l.substr(tab + 1)));
		}
	}
	for (size_t i = 0; i < pend.size(); i++) {
		std::string e;
		if (!Add(pend[i].second, pend[i].first, e)) err += pend[i].first + ": " + e + "\n";
	}
	return err.empty();
}

std::string RuleSet::Report(bool unusedOnly) const {
	std::string s;
	for (size_t i = 0; i < rules.size(); i++) {
		const RRule& r = rules[i];
		if (unusedOnly && r.matches) continue;
		s += Format("%6lu match%s %5lu cut%s  %s  %s\n", r.matches, r.matches == 1 ? "  " : "es",
		            r.cuts, r.cuts == 1 ? " " : "s", r.where.c_str(), r.text.c_str());
	}
	return s;
}

/* ------------------------------------------------------------- matcher -- */

static inline uint8_t Fold(uint8_t c) { return (c >= 'A' && c <= 'Z') ? (uint8_t)(c + 32) : c; }

static int Rec(const RRule& r, size_t i, const uint8_t* vis, size_t n, size_t j, size_t start,
               bool final, size_t& end, std::vector<std::pair<size_t, size_t> >& caps) {
	if (j - start > kMaxSpan) return 0;
	if (i == r.pat.size()) { end = j; return 1; }
	const RPatItem& it = r.pat[i];
	if (it.kind == 2) {
		if (i + 1 == r.pat.size()) {
			/* trailing *: to the end of the text on this line, which is the
			   line end or the first gap of two or more spaces (the next
			   column or a box border stays untouched) */
			size_t k = j;
			while (k < n && !(vis[k] == ' ' && k + 1 < n && vis[k + 1] == ' ')) k++;
			if (k >= n && !final) return 2;
			if (k - start > kMaxSpan) return 0;
			caps.push_back(std::make_pair(j, k));
			end = k;
			return 1;
		}
		for (size_t k = j;; k++) {
			caps.push_back(std::make_pair(j, k));
			int rc = Rec(r, i + 1, vis, n, k, start, final, end, caps);
			if (rc == 1) return 1;
			caps.pop_back();
			if (rc == 2) return 2;
			if (k >= n) return final ? 0 : 2;
			if (k - start > kMaxSpan) return 0;
		}
	}
	if (j >= n) return final ? 0 : 2;
	if (it.kind == 0) {
		uint8_t a = it.ch, b = vis[j];
		if (r.nocase ? (Fold(a) != Fold(b)) : (a != b)) return 0;
	}
	return Rec(r, i + 1, vis, n, j + 1, start, final, end, caps);
}

int MatchRule(const RRule& r, const uint8_t* vis, size_t n, size_t pos, bool final,
              size_t& end, std::vector<std::pair<size_t, size_t> >& caps) {
	caps.clear();
	return Rec(r, 0, vis, n, pos, pos, final, end, caps);
}

/* ---------------------------------------------------------- stream mode -- */

StreamReplacer::StreamReplacer(RuleSet* r)
	: disabled(false), rs(r), cufid(0), col(0), eat(0), clip(false),
	  fg(7), bg(0), bold(false), blink(false), zmodem(false), zfin(0) {}

void StreamReplacer::Feed(const uint8_t* data, size_t n, std::string& out) {
	if (!Active()) { out.append((const char*)data, n); return; }
	for (size_t i = 0; i < n; i++) Byte(data[i], out);
}

void StreamReplacer::Release(std::string& out) {
	if (!Active()) return;
	Process(true, out);
	EmitItems(0, hold.size(), out);
	hold.clear();
	EmitRaw(pending, out);
	pending.clear();
}

void StreamReplacer::CheckZmodem(uint8_t b) {
	ztail += (char)b;
	if (ztail.size() > 8) ztail.erase(0, ztail.size() - 8);
	if (!zmodem) {
		if (ztail.size() >= 4 && ztail.compare(ztail.size() - 4, 4, "**\x18" "B") == 0) zmodem = true;
		return;
	}
	if (ztail.size() >= 4 && ztail.compare(ztail.size() - 4, 4, "\x18" "B08") == 0) zfin = 1;
	if (zfin && ztail.size() >= 2 && ztail.compare(ztail.size() - 2, 2, "OO") == 0) {
		zmodem = false; zfin = 0; ztail.clear();
	}
}

void StreamReplacer::Byte(uint8_t b, std::string& out) {
	bool wasZ = zmodem;
	CheckZmodem(b);
	if (zmodem || wasZ) {
		if (!wasZ) {   /* header just recognised: everything held goes out first */
			Process(true, out);
			EmitItems(0, hold.size(), out);
			hold.clear();
			EmitRaw(pending, out); pending.clear();
			out += esc; esc.clear();
		}
		out += (char)b;
		return;
	}
	if (!esc.empty()) {
		esc += (char)b;
		if (esc.size() == 2) {
			if (b == '[') return;
			std::string s = esc; esc.clear();
			Boundary(s, out);
			return;
		}
		if (b >= 0x40 && b <= 0x7E) {
			std::string s = esc; esc.clear();
			if (b == 'm') { pending += s; return; }
			if (b == 'C') {
				std::string p = s.substr(2, s.size() - 3);
				long nsp = 1;
				if (!p.empty() && !ParseInt(p, nsp)) { TrackCursor(s); Boundary(s, out); return; }
				if (nsp < 1) nsp = 1;
				if (nsp > 255) { TrackCursor(s); Boundary(s, out); return; }
				if (eat > 0) {
					long drop = nsp < eat ? nsp : eat;
					eat -= (int)drop;
					nsp -= drop;
					if (nsp == 0) return;
					s = Format("\x1b[%ldC", nsp);
				}
				int id = ++cufid;
				cufraw[id] = s; cuflen[id] = (int)nsp;
				for (long k = 0; k < nsp; k++) {
					Item it; it.ch = ' '; it.cuf = id;
					if (k == 0) { it.pre = pending; pending.clear(); }
					hold.push_back(it);
				}
				Process(false, out);
				return;
			}
			TrackCursor(s);
			Boundary(s, out);
			return;
		}
		if (esc.size() > 32) { std::string s = esc; esc.clear(); Boundary(s, out); }
		return;
	}
	if (b == 27) { esc = "\x1b"; return; }
	if (b >= 0x20 && b != 0x7F) { Visible(b, out); return; }
	/* control character: ends any match */
	std::string s(1, (char)b);
	Boundary(s, out);
	if (b == '\r') col = 0;
	else if (b == 8 && col > 0) col--;
	else if (b == 9 && col >= 0) col = (col / 8 + 1) * 8;
	else if (b == 12) col = 0;
}

void StreamReplacer::Visible(uint8_t c, std::string& out) {
	if (eat > 0) {
		if (c == ' ') { eat--; return; }
		eat = 0;
	}
	Item it; it.pre = pending; pending.clear(); it.ch = c; it.cuf = 0;
	hold.push_back(it);
	Process(false, out);
}

void StreamReplacer::Boundary(const std::string& raw, std::string& out) {
	Process(true, out);
	EmitItems(0, hold.size(), out);
	hold.clear();
	EmitRaw(pending, out);
	pending.clear();
	out += raw;
	eat = 0;
	clip = false;
}

void StreamReplacer::Process(bool final, std::string& out) {
	std::vector<uint8_t> vis;
	std::vector<std::pair<size_t, size_t> > caps;
	for (;;) {
		size_t n = hold.size();
		if (n == 0) return;
		vis.resize(n);
		for (size_t k = 0; k < n; k++) vis[k] = hold[k].ch;
		bool committed = false;
		for (size_t p = 0; p < n && !committed; p++) {
			for (size_t ri = 0; ri < rs->rules.size(); ri++) {
				size_t end;
				int rc = MatchRule(rs->rules[ri], &vis[0], n, p, final, end, caps);
				if (rc == 0) continue;
				if (rc == 2) {          /* p could still start a match: keep it */
					EmitItems(0, p, out);
					hold.erase(hold.begin(), hold.begin() + p);
					return;
				}
				if (end == p) continue;  /* never replace nothing */
				EmitItems(0, p, out);
				Commit(p, end, rs->rules[ri], caps, out);
				hold.erase(hold.begin(), hold.begin() + end);
				/* spaces already held after the match are used up first */
				while (eat > 0 && !hold.empty()) {
					if (hold[0].ch != ' ') { eat = 0; break; }
					std::string pre = hold[0].pre;
					hold.erase(hold.begin());
					if (!hold.empty()) hold[0].pre = pre + hold[0].pre; else pending = pre + pending;
					eat--;
				}
				committed = true;
				break;
			}
		}
		if (!committed) {
			EmitItems(0, n, out);
			hold.clear();
			return;
		}
	}
}

void StreamReplacer::EmitRaw(const std::string& s, std::string& out) {
	if (s.empty()) return;
	/* s is a run of SGR sequences */
	size_t i = 0;
	while (i < s.size()) {
		size_t e = s.find('m', i);
		if (e == std::string::npos) { out += s.substr(i); break; }
		std::string seq = s.substr(i, e - i + 1);
		TrackSgr(seq);
		out += seq;
		i = e + 1;
	}
}

void StreamReplacer::EmitChar(uint8_t c, std::string& out) {
	if (clip && col >= 80) return;
	out += (char)c;
	if (col >= 0) col++;
}

void StreamReplacer::EmitItems(size_t from, size_t to, std::string& out) {
	size_t i = from;
	while (i < to) {
		const Item& it = hold[i];
		EmitRaw(it.pre, out);
		if (!it.cuf) { EmitChar(it.ch, out); i++; continue; }
		size_t k = i + 1;
		while (k < to && hold[k].cuf == it.cuf && hold[k].pre.empty()) k++;
		int run = (int)(k - i);
		if (run == cuflen[it.cuf] && (i == 0 || hold[i - 1].cuf != it.cuf)) out += cufraw[it.cuf];
		else out += Format("\x1b[%dC", run);
		if (col >= 0) col += run;
		i = k;
	}
}

void StreamReplacer::TrackSgr(const std::string& seq) {
	std::string p = seq.size() >= 3 ? seq.substr(2, seq.size() - 3) : "";
	std::vector<int> v;
	std::string cur;
	for (size_t i = 0; i <= p.size(); i++) {
		if (i == p.size() || p[i] == ';') { v.push_back(cur.empty() ? 0 : atoi(cur.c_str())); cur.clear(); }
		else cur += p[i];
	}
	for (size_t i = 0; i < v.size(); i++) {
		int a = v[i];
		if (a == 0) { fg = 7; bg = 0; bold = false; blink = false; }
		else if (a == 1) bold = true;
		else if (a == 22) bold = false;
		else if (a == 5 || a == 6) blink = true;
		else if (a == 25) blink = false;
		else if (a >= 30 && a <= 37) fg = a - 30;
		else if (a == 39) fg = 7;
		else if (a >= 40 && a <= 47) bg = a - 40;
		else if (a == 49) bg = 0;
		else if (a >= 90 && a <= 97) { fg = a - 90; bold = true; }
		else if (a >= 100 && a <= 107) { bg = a - 100; blink = true; }
	}
}

void StreamReplacer::TrackCursor(const std::string& seq) {
	if (seq.size() < 3 || seq[1] != '[') { col = -1; return; }
	char f = seq[seq.size() - 1];
	std::string p = seq.substr(2, seq.size() - 3);
	int a = 0, b = 0;
	sscanf(p.c_str(), "%d;%d", &a, &b);
	switch (f) {
	case 'H': case 'f': col = (b > 0 ? b : 1) - 1; break;
	case 'G': col = (a > 0 ? a : 1) - 1; break;
	case 'D': if (col >= 0) { col -= a > 0 ? a : 1; if (col < 0) col = 0; } break;
	case 'J': if (a == 2) col = 0; break;
	case 'A': case 'B': case 'K': break;
	default: col = -1; break;
	}
}

std::string StreamReplacer::ColorSeq() const {
	return Format("\x1b[0;%s%s3%d;4%dm", bold ? "1;" : "", blink ? "5;" : "", fg, bg);
}

static const int kDosToAnsi[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };

void StreamReplacer::Commit(size_t start, size_t end, RRule& r,
                            const std::vector<std::pair<size_t, size_t> >& caps, std::string& out) {
	/* hold[start..end) is the match; items before start were emitted */
	std::string text;          /* bytes with pipe colour sequences */
	size_t vlen = 0;
	bool colored = false;
	std::vector<std::pair<size_t, std::string> > segs;  /* visible text with colour inserts */
	for (size_t k = 0; k < r.rep.size(); k++) {
		const RRepItem& ri = r.rep[k];
		if (ri.kind == 0) segs.push_back(std::make_pair((size_t)0, ri.text));
		else if (ri.kind == 1) {
			const std::pair<size_t, size_t>& c = caps[ri.arg - 1];
			std::string s;
			for (size_t j = c.first; j < c.second; j++) s += (char)hold[j].ch;
			segs.push_back(std::make_pair((size_t)0, s));
		} else {
			std::string seq;
			if (ri.arg < 16) seq = Format("\x1b[%d;3%dm", ri.arg >= 8 ? 1 : 22, kDosToAnsi[ri.arg & 7]);
			else seq = Format("\x1b[4%dm", kDosToAnsi[(ri.arg - 16) & 7]);
			segs.push_back(std::make_pair((size_t)1, seq));
			colored = true;
		}
	}
	for (size_t k = 0; k < segs.size(); k++) if (!segs[k].first) vlen += segs[k].second.size();
	size_t oldw = end - start;
	size_t limit = vlen;
	if (r.width == RW_FIT && vlen > oldw) { limit = oldw; r.cuts++; }

	EmitRaw(hold[start].pre, out);
	size_t written = 0;
	for (size_t k = 0; k < segs.size(); k++) {
		if (segs[k].first) { out += segs[k].second; continue; }
		for (size_t j = 0; j < segs[k].second.size() && written < limit; j++, written++)
			EmitChar((uint8_t)segs[k].second[j], out);
	}
	if (colored) out += ColorSeq();
	if (r.width != RW_FREE && written < oldw)
		for (size_t j = written; j < oldw; j++) EmitChar(' ', out);
	for (size_t j = start + 1; j < end; j++) EmitRaw(hold[j].pre, out);
	if (r.width == RW_DEFAULT && vlen > oldw) { eat = (int)(vlen - oldw); clip = true; }
	r.matches++;
}

std::string ReplaceStream(RuleSet& rs, const std::string& data) {
	StreamReplacer sr(&rs);
	std::string out;
	sr.Feed((const uint8_t*)data.data(), data.size(), out);
	sr.Release(out);
	return out;
}

/* ----------------------------------------------------------- cell mode -- */

static inline bool Blank(uint16_t c) { uint8_t ch = (uint8_t)c; return ch == ' ' || ch == 0; }

int ReplaceCells(RuleSet& rs, uint16_t* cells, int cols, int rows) {
	if (rs.Empty()) return 0;
	int cuts = 0;
	std::vector<uint8_t> vis(cols);
	std::vector<std::pair<size_t, size_t> > caps;
	for (int row = 0; row < rows; row++) {
		uint16_t* line = cells + row * cols;
		size_t p = 0;
		while (p < (size_t)cols) {
			/* the line ends at its last non-blank cell (trailing * stops there) */
			size_t n = cols;
			while (n > 0 && Blank(line[n - 1])) n--;
			if (p >= n) break;
			for (size_t k = 0; k < n; k++) { uint8_t ch = (uint8_t)line[k]; vis[k] = ch ? ch : ' '; }
			bool hit = false;
			size_t end = 0;
			RRule* rule = 0;
			for (size_t ri = 0; ri < rs.rules.size(); ri++) {
				if (MatchRule(rs.rules[ri], &vis[0], n, p, true, end, caps) == 1 && end > p) {
					rule = &rs.rules[ri]; hit = true; break;
				}
			}
			if (!hit) { p++; continue; }
			/* build the new cells */
			uint8_t attr = (uint8_t)(line[p] >> 8);
			std::vector<uint16_t> nc;
			for (size_t k = 0; k < rule->rep.size(); k++) {
				const RRepItem& ri = rule->rep[k];
				if (ri.kind == 0)
					for (size_t j = 0; j < ri.text.size(); j++) nc.push_back((uint16_t)((uint8_t)ri.text[j] | (attr << 8)));
				else if (ri.kind == 1) {
					const std::pair<size_t, size_t>& c = caps[ri.arg - 1];
					for (size_t j = c.first; j < c.second; j++) nc.push_back(line[j]);
				} else {
					if (ri.arg < 16) attr = (uint8_t)((attr & 0xF0) | ri.arg);
					else attr = (uint8_t)((attr & 0x8F) | ((ri.arg - 16) << 4));
				}
			}
			size_t oldw = end - p, neww = nc.size();
			uint16_t padattr = (uint16_t)(line[p] & 0xFF00);
			if (neww > oldw) {
				size_t blanks = 0;
				while (end + blanks < (size_t)cols && Blank(line[end + blanks])) blanks++;
				size_t room = oldw + blanks;
				if (rule->width == RW_FIT) room = oldw;
				if (neww > room) { nc.resize(room); neww = room; cuts++; rule->cuts++; }
				for (size_t j = 0; j < neww; j++) line[p + j] = nc[j];
			} else if (neww < oldw && rule->width == RW_FREE) {
				for (size_t j = 0; j < neww; j++) line[p + j] = nc[j];
				size_t shift = oldw - neww;
				for (size_t j = end; j < (size_t)cols; j++) line[j - shift] = line[j];
				for (size_t j = cols - shift; j < (size_t)cols; j++) line[j] = (uint16_t)(' ' | (line[cols - 1] & 0xFF00));
			} else {
				for (size_t j = 0; j < neww; j++) line[p + j] = nc[j];
				for (size_t j = neww; j < oldw; j++) line[p + j] = (uint16_t)(' ' | padattr);
				neww = oldw;
			}
			rule->matches++;
			p += neww > 0 ? neww : 1;
		}
	}
	return cuts;
}

} /* namespace d4d */
