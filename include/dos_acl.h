/*
 *  dos_acl.h - DOSBox4Doors: per-session directory access control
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
#ifndef DOSBOX4DOORS_DOS_ACL_H
#define DOSBOX4DOORS_DOS_ACL_H

class DOS_Drive;

enum { ACL_NONE = 0, ACL_READ = 1, ACL_WRITE = 2 };

/* Load the rules the server wrote for this session ([doornode] acl=). */
void ACL_Load(const char* file);
bool ACL_Active(void);
/* Access to dosname (path relative to the drive's root, as localDrive gets
   it) whose host file is hostpath. Without rules: ACL_WRITE. */
int ACL_Check(DOS_Drive* drive, const char* dosname, const char* hostpath);
/* localDrive helpers: true if allowed; otherwise the DOS error is set
   (not found for "none", access denied for a write to "read"). */
bool ACL_Allow(DOS_Drive* drive, const char* dosname, const char* hostpath, int need, bool keepError);

/* FindFirst/FindNext: hide "none" entries */
void ACL_RememberSearch(DOS_Drive* drive, unsigned id, const char* dosdir);
bool ACL_HideEntry(DOS_Drive* drive, unsigned id, const char* entry, const char* hostpath);

#endif
