/*
 *  doorsession.h - DOSBox4Doors: one caller's session (node preparation)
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
#ifndef DOSBOX4DOORS_DOORSESSION_H
#define DOSBOX4DOORS_DOORSESSION_H

#include "doorserver.h"

namespace d4d {

enum SessionKind { SK_CALLER, SK_SETUP, SK_TEST };

struct SessionReq {
	const DoorCfg* door;
	std::string user;            /* sanitized */
	int wantNode;                /* door node asked for, 0 = any */
	std::string listener;        /* rlogin, rlogin.NAME, telnet, local */
	std::string protocol;        /* raw | telnet */
	std::string termSetting;     /* listener's terminal= */
	std::string termHint;        /* rlogin terminal / telnet TTYPE */
	bool negotiated;             /* telnet options already negotiated */
	int cols, rows;
	std::string peer;
	int fd;                      /* caller socket */
	SessionKind kind;
	bool force, keep;
	std::string capture;
	SessionReq() : door(0), wantNode(0), protocol("raw"), negotiated(false), cols(0), rows(0),
	               fd(-1), kind(SK_CALLER), force(false), keep(false) {}
};

struct Session {
	int node, doornode;
	int nodeLock, doorLock;
	std::string dir;             /* run/nodeN */
	std::string overlay;
	Session() : node(0), doornode(0), nodeLock(-1), doorLock(-1) {}
};

struct SessionInfo {             /* run/nodeN/session */
	int node, doornode;
	long pid;
	std::string door, dir, user, listener, peer, kind;
	long start;
	std::vector<std::string> copied;
	SessionInfo() : node(0), doornode(0), pid(0), start(0) {}
};

/* Choose nodes, take the locks, build run/nodeN and everything in it.
   On failure, msg is the one line to show the caller. */
bool PrepareSession(const ServerCfg& srv, SessionReq& req, Session& s, std::string& msg);
/* Replace this process with the node (never returns on success). */
void ExecNode(const ServerCfg& srv, const SessionReq& req, const Session& s);
/* After a node has ended: empty its drop files, delete copied files and
   run/nodeN. Safe to call at any time: does nothing while the node runs. */
bool CleanupSession(const ServerCfg& srv, int node, bool haveNodeLock);
/* Every session whose node has ended. */
void SweepSessions(const ServerCfg& srv);
bool ReadSessionInfo(const ServerCfg& srv, int node, SessionInfo& si);
std::vector<SessionInfo> ActiveSessions(const ServerCfg& srv);
/* Locks: returns the fd, or -1 if held elsewhere. */
int TryLock(const std::string& path);
bool LockHeld(const std::string& path);
std::string NodeLockPath(const ServerCfg& srv, int node);
std::string DoorLockPath(const ServerCfg& srv, const std::string& dir, int doornode);
/* run/default.cfg, the built-in DOSBox defaults for every node. */
bool WriteDefaultCfg(const ServerCfg& srv);
std::string SelfExe();
/* Terminal profile for the given settings and hint: "utf8" or "ansi". */
std::string ChooseProfile(const std::string& doorSetting, const std::string& listenerSetting,
                          const std::string& hint);
void WriteStatus(const ServerCfg& srv);

} /* namespace d4d */

#endif
