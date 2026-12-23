/*
 *  drive_cache_sync.cpp - DOSBox4Doors: directory cache coherence between nodes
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
 *  DOSBox caches directory listings per process. A file another node
 *  created was invisible to FindFirst and IF EXIST, and could only be opened
 *  if its host name was upper case (MULTIUSERDOSBOX.md §11). While SHARE is
 *  on, every lookup through a cached directory compares the directory's
 *  mtime with the one seen when it was cached and drops the listing if it
 *  changed. A directory changed within the last 20 ms is always re-read,
 *  because mtime is not finer than a kernel tick.
 */
#include "dosbox.h"
#include "dos_system.h"
#include "dos_share.h"

#include <sys/stat.h>
#include <time.h>
#include <string>
#include <map>

namespace {
struct Stamp { long sec, nsec; };
std::map<std::string, Stamp> g_seen;

std::string Key(const char* p) {
	std::string k = p;
	while (k.size() > 1 && k[k.size() - 1] == '/') k.erase(k.size() - 1);
	return k;
}
}

void DOS_Drive_Cache::ForgetSearches(CFileInfo* dir) {
	for (Bitu i = 0; i < MAX_OPENDIRS; i++)
		if (dirSearch[i] == dir) { dirSearch[i] = 0; free[i] = true; }
	for (size_t k = 0; k < dir->fileList.size(); k++)
		if (dir->fileList[k]) ForgetSearches(dir->fileList[k]);
}

bool DOS_Drive_Cache::SyncDir(CFileInfo* dir, const char* hostpath) {
	if (!dir || !hostpath || !*hostpath || !SHARE_Enabled()) return false;
	if (!IsCachedIn(dir)) return false;
	struct stat st;
	if (stat(hostpath, &st) != 0) return false;
	struct timespec now;
	clock_gettime(CLOCK_REALTIME, &now);
	long age_ms = (long)(now.tv_sec - st.st_mtim.tv_sec) * 1000L +
	              (now.tv_nsec - st.st_mtim.tv_nsec) / 1000000L;
	std::string key = Key(hostpath);
	std::map<std::string, Stamp>::iterator it = g_seen.find(key);
	bool same = it != g_seen.end() && it->second.sec == (long)st.st_mtim.tv_sec &&
	            it->second.nsec == st.st_mtim.tv_nsec;
	if (same && age_ms >= 20) return false;
	Stamp s; s.sec = (long)st.st_mtim.tv_sec; s.nsec = st.st_mtim.tv_nsec;
	g_seen[key] = s;
	/* drop the listing; the caller reads the directory again */
	for (size_t i = 0; i < dir->fileList.size(); i++) {
		if (!dir->fileList[i]) continue;
		ForgetSearches(dir->fileList[i]);
		delete dir->fileList[i];
	}
	dir->fileList.clear();
	dir->longNameList.clear();
	save_dir = 0;
	return true;
}
