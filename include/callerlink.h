/*
 *  callerlink.h - DOSBox4Doors: the caller link inside a node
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
 *  One path for all caller I/O (MULTIUSERDOSBOX.md §3.3): the socket,
 *  telnet, terminal profile, character set, text replacement, the bounded
 *  send queue, hangup, idle and time limits. Configured by [doornode].
 */
#ifndef DOSBOX4DOORS_CALLERLINK_H
#define DOSBOX4DOORS_CALLERLINK_H

#include <stdint.h>
#include <string>

class Section;
void CALLERLINK_Init(Section* sec);

bool CALLERLINK_Active();           /* [doornode] enabled and a socket */
bool CALLERLINK_Connected();        /* the caller is still there (DCD) */
bool CALLERLINK_Console();          /* io=console */

/* fossil mode: bytes between the doorlink serial port and the caller */
bool CALLERLINK_TxFull();
void CALLERLINK_TxByte(uint8_t b);
int CALLERLINK_RxByte();            /* -1 if nothing */

/* console mode: the telnet console renders for this client */
bool CALLERLINK_TermReady();        /* terminal profile known */
bool CALLERLINK_Utf8();             /* else the "ansi" (CP437) profile */
int CALLERLINK_TermCols();          /* 0 if unknown */
int CALLERLINK_TermRows();
void CALLERLINK_ConsoleSend(const std::string& rendered);
size_t CALLERLINK_ConsolePending();
bool CALLERLINK_ConsoleRecv(std::string& in);
std::string CALLERLINK_Graphics();  /* placeholder | end */
void CALLERLINK_End(const std::string& why);   /* end the session now */
bool CALLERLINK_TakeRedraw();       /* a notice overwrote the screen */

/* replacement on screen cells (console mode), for the caller's view */
void CALLERLINK_ReplaceCells(uint16_t* cells, int cols, int rows);

#endif
