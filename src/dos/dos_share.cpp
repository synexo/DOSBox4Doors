/*
 *  dos_share.cpp - SHARE (file sharing and record locking) for DOSBox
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
 *  Replaces SHARE.EXE / FAKESHAR.COM:
 *   - INT 2Fh AX=1000h reports SHARE as installed (AL=FFh).
 *   - INT 21h AH=5Ch locks and unlocks byte ranges.
 *   - Sharing modes of INT 21h 3Dh/6Ch opens (deny all/write/read/none)
 *     are enforced; reads and writes that touch a region locked through
 *     another handle fail with error 21h (lock violation).
 *
 *  All state lives in host locks, so several DOSBox processes (one per BBS
 *  node) working on the same files see each other. Linux open file
 *  description (OFD) locks are used: they belong to one open() of a file,
 *  which matches DOS (a lock belongs to a handle, not to the process), and
 *  unlike classic POSIX locks they are not dropped when some other
 *  descriptor for the same file is closed.
 *
 *  Each DOS open of a local file gets its own host descriptor ("lock fd").
 *    - 5Ch locks: F_WRLCK on the same byte range (F_RDLCK if the host file
 *      can only be opened read-only).
 *    - Sharing modes: read locks on four marker bytes far beyond any DOS
 *      file offset: "open for read", "open for write", "denies read",
 *      "denies write". An open checks the markers held by others (F_GETLK)
 *      after setting its own, and backs off and retries on conflict, so two
 *      racing opens can never both succeed with incompatible modes.
 *  Files are unbuffered in the C library while SHARE is on, so data written
 *  by one node is visible to the others immediately.
 *
 *  See README.md ("SHARE and file locking") for details and limitations.
 */
#include "dosbox.h"
#include "setup.h"
#include "regs.h"
#include "callback.h"
#include "dos_inc.h"
#include "dos_system.h"
#include "dos_share.h"

#include <map>
#include <vector>
#include <utility>

#if defined(__linux__)
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <sys/types.h>
#endif

#if defined(__linux__) && defined(F_OFD_SETLK)
#define SHARE_HOSTLOCKS 1
#else
#define SHARE_HOSTLOCKS 0
#endif

namespace {

bool enabled = false;
Bit16u pending_error = 0;

void Fail(Bit16u code) {
	pending_error = code;
	DOS_SetError(code);
}

bool Multiplex(void) {
	if (reg_ax == 0x1000) {            // SHARE installation check
		reg_al = 0xFF;
		return true;
	}
	return false;
}

#if SHARE_HOSTLOCKS

// DOS offsets and lengths are 32 bit, so a lock never goes past 2^33.
const off_t MARK_BASE = (sizeof(off_t) >= 8) ? ((off_t)1 << 33) : (off_t)0x7FFFFFF0;
enum { MARK_READ = 0, MARK_WRITE = 1, MARK_DENYREAD = 2, MARK_DENYWRITE = 3 };

struct Region { Bit64u off, len; };

struct ShareFile {
	int fd;
	bool writable;                     // lock fd opened read/write
	std::vector<Region> locks;         // our 5Ch locks, for DOS unlock rules
};

std::map<DOS_File*, ShareFile> files;

bool Lock(int fd, short type, off_t start, off_t len, bool wait = false) {
	struct flock fl;
	memset(&fl, 0, sizeof(fl));
	fl.l_type = type;
	fl.l_whence = SEEK_SET;
	fl.l_start = start;
	fl.l_len = len;
	return fcntl(fd, wait ? F_OFD_SETLKW : F_OFD_SETLK, &fl) == 0;
}

// Does any other open file description hold a lock that conflicts with a
// lock of this type on the range?
bool Conflict(int fd, short type, off_t start, off_t len) {
	struct flock fl;
	memset(&fl, 0, sizeof(fl));
	fl.l_type = type;
	fl.l_whence = SEEK_SET;
	fl.l_start = start;
	fl.l_len = len;
	if (fcntl(fd, F_OFD_GETLK, &fl) != 0) return false;
	return fl.l_type != F_UNLCK;
}

bool MarkHeld(int fd, int mark) {
	return Conflict(fd, F_WRLCK, MARK_BASE + mark, 1);
}

int OpenLockFd(const char* path, bool* writable) {
	int fd = open(path, O_RDWR | O_CLOEXEC);
	*writable = fd >= 0;
	if (fd < 0) fd = open(path, O_RDONLY | O_CLOEXEC);
	return fd;
}

void BackOff(int attempt) {
	usleep(200 + (rand() % 800) * (attempt + 1));
}

#endif // SHARE_HOSTLOCKS

} // namespace

bool SHARE_Enabled(void) { return enabled; }

void SHARE_SetError(Bit16u code) {
	pending_error = code;
	DOS_SetError(code);
}

bool SHARE_TakeError(void) {
	if (!pending_error) return false;
	DOS_SetError(pending_error);
	pending_error = 0;
	return true;
}

#if SHARE_HOSTLOCKS

bool SHARE_OnOpen(DOS_File* file, const char* hostpath, FILE* hand, Bit32u flags) {
	pending_error = 0;
	if (!enabled) return true;
	Bit32u access = flags & 0x07;
	Bit32u share = (flags >> 4) & 0x07;
	if (share > 4) { Fail(DOSERR_ACCESS_CODE_INVALID); return false; }

	bool want_r = access != OPEN_WRITE;
	bool want_w = access != OPEN_READ;
	bool deny_r = share == 1 || share == 3;           // deny all, deny read
	bool deny_w = share == 1 || share == 2;           // deny all, deny write
	// share == 0 (compatibility) is treated as deny none; see README.

	bool writable;
	int fd = OpenLockFd(hostpath, &writable);
	if (fd < 0) {
		LOG_MSG("SHARE: cannot track %s (%s), opened without sharing checks",
		        hostpath, strerror(errno));
		return true;
	}
	for (int attempt = 0; attempt < 4; attempt++) {
		bool ok = true;
		if (want_r) ok &= Lock(fd, F_RDLCK, MARK_BASE + MARK_READ, 1);
		if (want_w) ok &= Lock(fd, F_RDLCK, MARK_BASE + MARK_WRITE, 1);
		if (deny_r) ok &= Lock(fd, F_RDLCK, MARK_BASE + MARK_DENYREAD, 1);
		if (deny_w) ok &= Lock(fd, F_RDLCK, MARK_BASE + MARK_DENYWRITE, 1);
		bool conflict = !ok ||
			(want_r && MarkHeld(fd, MARK_DENYREAD)) ||
			(want_w && MarkHeld(fd, MARK_DENYWRITE)) ||
			(deny_r && MarkHeld(fd, MARK_READ)) ||
			(deny_w && MarkHeld(fd, MARK_WRITE));
		if (!conflict) {
			ShareFile sf;
			sf.fd = fd;
			sf.writable = writable;
			files[file] = sf;
			// no C library buffering: other nodes must see our writes at once
			if (hand) setvbuf(hand, NULL, _IONBF, 0);
			return true;
		}
		Lock(fd, F_UNLCK, MARK_BASE, 4);
		BackOff(attempt);
	}
	close(fd);
	Fail(DOSERR_SHARING_VIOLATION);
	return false;
}

bool SHARE_CheckCreate(const char* hostpath) {
	pending_error = 0;
	if (!enabled) return true;
	bool writable;
	int fd = OpenLockFd(hostpath, &writable);
	if (fd < 0) return true;                          // new file
	// create = open for read/write in compatibility mode, then truncate
	bool conflict = MarkHeld(fd, MARK_DENYREAD) || MarkHeld(fd, MARK_DENYWRITE);
	close(fd);
	if (conflict) Fail(DOSERR_SHARING_VIOLATION);
	return !conflict;
}

bool SHARE_CheckDelete(const char* hostpath) {
	pending_error = 0;
	if (!enabled) return true;
	bool writable;
	int fd = OpenLockFd(hostpath, &writable);
	if (fd < 0) return true;
	// any open handle (in any DOSBox, including our own) blocks delete/rename
	bool open_elsewhere = Conflict(fd, F_WRLCK, MARK_BASE, 4);
	close(fd);
	if (open_elsewhere) Fail(DOSERR_ACCESS_DENIED);
	return !open_elsewhere;
}

void SHARE_OnClose(DOS_File* file) {
	std::map<DOS_File*, ShareFile>::iterator it = files.find(file);
	if (it == files.end()) return;
	close(it->second.fd);                              // drops all its locks
	files.erase(it);
}

bool SHARE_CheckIO(DOS_File* file, Bit32u pos, Bit32u len, bool write) {
	if (!enabled || len == 0) return true;
	std::map<DOS_File*, ShareFile>::iterator it = files.find(file);
	if (it == files.end()) return true;
	if (!Conflict(it->second.fd, write ? F_WRLCK : F_RDLCK, (off_t)pos, (off_t)len))
		return true;
	DOS_SetError(DOSERR_LOCK_VIOLATION);
	return false;
}

bool SHARE_LockRegion(Bit16u entry, Bit32u offset, Bit32u length, Bit8u al) {
	if (!enabled) {                                    // upstream behaviour
		DOS_SetError(DOSERR_FUNCTION_NUMBER_INVALID);
		return false;
	}
	if (al > 1) { DOS_SetError(DOSERR_FUNCTION_NUMBER_INVALID); return false; }
	Bit8u handle = RealHandle(entry);
	if (handle >= DOS_FILES || !Files[handle] || !Files[handle]->IsOpen()) {
		DOS_SetError(DOSERR_INVALID_HANDLE);
		return false;
	}
	std::map<DOS_File*, ShareFile>::iterator it = files.find(Files[handle]);
	if (it == files.end()) return true;                // device/virtual drive
	ShareFile& sf = it->second;
	if (length == 0) return true;
	Bit64u off = offset, len = length;

	if (al == 0) {                                     // lock
		for (size_t i = 0; i < sf.locks.size(); i++) {
			const Region& r = sf.locks[i];
			if (off < r.off + r.len && r.off < off + len) {
				DOS_SetError(DOSERR_LOCK_VIOLATION);   // overlaps our own lock
				return false;
			}
		}
		short type = sf.writable ? F_WRLCK : F_RDLCK;
		if (!Lock(sf.fd, type, (off_t)off, (off_t)len)) {
			DOS_SetError(DOSERR_LOCK_VIOLATION);
			return false;
		}
		Region r = {off, len};
		sf.locks.push_back(r);
		return true;
	}
	for (size_t i = 0; i < sf.locks.size(); i++) {     // unlock: exact match
		if (sf.locks[i].off == off && sf.locks[i].len == len) {
			Lock(sf.fd, F_UNLCK, (off_t)off, (off_t)len);
			sf.locks.erase(sf.locks.begin() + i);
			return true;
		}
	}
	DOS_SetError(DOSERR_LOCK_VIOLATION);
	return false;
}

#else // no OFD locks on this platform: report SHARE but don't enforce

bool SHARE_OnOpen(DOS_File*, const char*, FILE*, Bit32u) { pending_error = 0; return true; }
bool SHARE_CheckCreate(const char*) { pending_error = 0; return true; }
bool SHARE_CheckDelete(const char*) { pending_error = 0; return true; }
void SHARE_OnClose(DOS_File*) {}
bool SHARE_CheckIO(DOS_File*, Bit32u, Bit32u, bool) { return true; }
bool SHARE_LockRegion(Bit16u, Bit32u, Bit32u, Bit8u al) {
	if (!enabled || al > 1) { DOS_SetError(DOSERR_FUNCTION_NUMBER_INVALID); return false; }
	return true;
}

#endif

void SHARE_Init(Section* sec) {
	Section_prop* section = static_cast<Section_prop*>(sec);
	enabled = section->Get_bool("share");
	if (!enabled) return;
	DOS_AddMultiplexHandler(&Multiplex);
#if SHARE_HOSTLOCKS
	LOG_MSG("SHARE: file sharing and locking enabled (host OFD locks)");
#else
	LOG_MSG("SHARE: no host lock support on this platform; locks always succeed");
#endif
}
