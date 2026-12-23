/*
 *  doorlink.h - DOSBox4Doors: serial port connected to the caller link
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
#ifndef DOSBOX4DOORS_DOORLINK_H
#define DOSBOX4DOORS_DOORLINK_H

#include "dosbox.h"
#include "serialport.h"

class CDoorLink : public CSerial {
public:
	CDoorLink(Bitu id, CommandLine* cmd);
	~CDoorLink();
	void updatePortConfig(Bit16u divider, Bit8u lcr);
	void updateMSR();
	void transmitByte(Bit8u val, bool first);
	void setBreak(bool value);
	void setRTSDTR(bool rts, bool dtr);
	void setRTS(bool val);
	void setDTR(bool val);
	void handleUpperEvent(Bit16u type);
private:
	bool rx_busy;
	Bit8u pending;
	bool has_pending;
};

#endif
