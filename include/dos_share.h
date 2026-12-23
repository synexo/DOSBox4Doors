/*
 *  dos_share.h - SHARE (file sharing and record locking) for DOSBox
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
#ifndef DOSBOX_DOS_SHARE_H
#define DOSBOX_DOS_SHARE_H

#include <stdio.h>
#include "dosbox.h"

class DOS_File;
class Section;

#define DOSERR_SHARING_VIOLATION 0x20
#define DOSERR_LOCK_VIOLATION    0x21

void SHARE_Init(Section* sec);
bool SHARE_Enabled(void);

/* localDrive hooks. hostpath is the host file name. */
bool SHARE_OnOpen(DOS_File* file, const char* hostpath, FILE* hand, Bit32u flags);
bool SHARE_CheckCreate(const char* hostpath);   /* before truncating a file  */
bool SHARE_CheckDelete(const char* hostpath);   /* before unlink/rename      */
void SHARE_OnClose(DOS_File* file);             /* last reference closed     */
bool SHARE_CheckIO(DOS_File* file, Bit32u pos, Bit32u len, bool write);

/* INT 21h AH=5Ch: AL=0 lock, AL=1 unlock. Sets DOS error on failure. */
bool SHARE_LockRegion(Bit16u entry, Bit32u offset, Bit32u length, Bit8u al);

/* If a SHARE check made the last open/create/delete/rename fail, set that
 * DOS error again (the generic failure path would overwrite it) and
 * return true. */
bool SHARE_TakeError(void);
/* Record a DOS error for SHARE_TakeError (used by the directory ACL). */
void SHARE_SetError(Bit16u code);

#endif
