/*
 *  doorlink.cpp - DOSBox4Doors: serial port connected to the caller link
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
 *  serial1=doorlink: a CSerial whose other end is the node's caller link
 *  (callerlink.cpp). Because it sits below the UART, text replacement and
 *  telnet handling also work for doors that program the UART directly and
 *  never call the FOSSIL. If the caller link's send queue is full, the
 *  transmitter is held back (THRE stays clear) instead of blocking the
 *  emulator. Carrier detect follows the caller's connection.
 */
#include "dosbox.h"
#include "setup.h"
#include "serialport.h"
#include "doorlink.h"
#include "callerlink.h"

CDoorLink::CDoorLink(Bitu id, CommandLine* cmd) : CSerial(id, cmd),
	rx_busy(false), pending(0), has_pending(false) {
	CSerial::Init_Registers();
	setRI(false);
	setDSR(true);
	setCTS(true);
	setCD(CALLERLINK_Connected());
	if (!CALLERLINK_Active())
		LOG_MSG("Serial%d: doorlink without a caller link ([doornode] and -socket): no data will flow", (int)(id + 1));
	setEvent(SERIAL_POLLING_EVENT, 1.0f);
	InstallationSuccessful = true;
}

CDoorLink::~CDoorLink() {
	removeEvent(SERIAL_POLLING_EVENT);
	removeEvent(SERIAL_RX_EVENT);
	removeEvent(SERIAL_TX_EVENT);
	removeEvent(SERIAL_THR_EVENT);
}

void CDoorLink::updateMSR() {
	bool cd = CALLERLINK_Connected();
	if (cd != getCD()) setCD(cd);
}

void CDoorLink::handleUpperEvent(Bit16u type) {
	switch (type) {
	case SERIAL_POLLING_EVENT:
		setEvent(SERIAL_POLLING_EVENT, 1.0f);
		updateMSR();
		if (!rx_busy) {
			if (!has_pending) {
				int b = CALLERLINK_RxByte();
				if (b >= 0) { pending = (Bit8u)b; has_pending = true; }
			}
			if (has_pending && CanReceiveByte()) {
				receiveByte(pending);
				has_pending = false;
				rx_busy = true;
				setEvent(SERIAL_RX_EVENT, bytetime);
			}
		}
		break;
	case SERIAL_RX_EVENT:
		rx_busy = false;
		if (!has_pending) {
			int b = CALLERLINK_RxByte();
			if (b >= 0) { pending = (Bit8u)b; has_pending = true; }
		}
		if (has_pending) {
			if (CanReceiveByte()) {
				receiveByte(pending);
				has_pending = false;
			}
			rx_busy = true;
			setEvent(SERIAL_RX_EVENT, bytetime);
		}
		break;
	case SERIAL_THR_EVENT:
		ByteTransmitting();
		setEvent(SERIAL_TX_EVENT, bytetime);
		break;
	case SERIAL_TX_EVENT:
		if (CALLERLINK_TxFull()) {      /* caller not keeping up: hold back */
			setEvent(SERIAL_TX_EVENT, 1.0f);
			break;
		}
		ByteTransmitted();
		break;
	}
}

void CDoorLink::transmitByte(Bit8u val, bool first) {
	CALLERLINK_TxByte(val);
	if (first) setEvent(SERIAL_THR_EVENT, bytetime / 10);
	else setEvent(SERIAL_TX_EVENT, bytetime);
}

void CDoorLink::updatePortConfig(Bit16u, Bit8u) {}
void CDoorLink::setBreak(bool) {}
void CDoorLink::setRTSDTR(bool rts, bool dtr) { setRTS(rts); setDTR(dtr); }
void CDoorLink::setRTS(bool) {}
void CDoorLink::setDTR(bool) {}
