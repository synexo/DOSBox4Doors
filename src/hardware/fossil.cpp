/*
 *  fossil.cpp - built-in FOSSIL driver (FSC-0015, revision 5) for DOSBox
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
 *  Replaces a FOSSIL TSR (BNU, X00, ...) for BBS doors. INT 14h is taken
 *  over for the configured COM ports; calls for other ports are chained to
 *  the original (BIOS) INT 14h handler.
 *
 *  Data path: the FOSSIL keeps its own receive/transmit ring buffers and
 *  moves bytes to and from the emulated 16550 of the selected COM port
 *  through its register interface (CSerial::Read_RHR/Write_THR/...). So any
 *  [serial] backend works (nullmodem with inhsocket, modem, directserial).
 *  The UART runs with interrupts off and FIFO on; a PIC event "pumps" the
 *  FIFO into the ring buffers, which is what a real interrupt-driven FOSSIL
 *  does. While a port is in FOSSIL use its byte time is divided by
 *  [fossil] speedup, so throughput is not limited to 115200 bps.
 *
 *  See README.md ("FOSSIL driver") for the function list and design notes.
 */
#include "dosbox.h"
#include "setup.h"
#include "callback.h"
#include "mem.h"
#include "regs.h"
#include "pic.h"
#include "timer.h"
#include "serialport.h"
#include "dos_inc.h"
#include "../ints/int10.h"

#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <string>
#include <vector>

namespace {

const Bit8u  FOSSIL_MAX_FUNCTION = 0x1B;   // highest function (excl. 7Eh+)
const Bit8u  FOSSIL_SPEC_REV     = 5;      // FSC-0015 revision
const Bit8u  FOSSIL_DRIVER_REV   = 1;      // our own revision (fn 1Bh)
const char   FOSSIL_ID[]         = "DOSBox built-in FOSSIL";
const Bit8u  DEFAULT_BAUDCODE    = 0x23;   // 38400 8N1 (fn 00h encoding)
const Bitu   UART_FIFO           = 16;     // 16550 FIFO depth
const Bitu   TICK_SLOTS          = 4;      // fn 16h table size

// INT 14h entry stub, written into a callback slot (32 bytes):
//   +0  EB 07           jmp short +9
//   +2  90 90 90 90
//   +6  54 19           FOSSIL signature 1954h
//   +8  1B              highest function number
//   +9  FB              sti
//   +10 FE 38 nn nn     callback -> FOSSIL_Int14()
//   +14 2E F6 06 xx xx 01  test byte cs:[stub+31],1   (chain flag)
//   +20 75 01           jnz +1
//   +22 CF              iret
//   +23 EA oo oo ss ss  jmp far <previous INT 14h>
//   +31 flag byte (1 = pass this call to the previous handler)
const Bitu STUB_CHAIN_FLAG = 31;

// INT 1Ch stub (fn 16h timer tick chain):
//   +0  FE 38 nn nn     callback -> FOSSIL_Int1C()
//   +4  EA oo oo ss ss  jmp far <previous INT 1Ch>

class Ring {
public:
	void Resize(Bitu n) { buf.assign(n, 0); head = count = 0; }
	void Clear() { head = count = 0; }
	Bitu Size() const { return count; }
	Bitu Capacity() const { return buf.size(); }
	Bitu Free() const { return buf.size() - count; }
	bool Empty() const { return count == 0; }
	bool Full() const { return count == buf.size(); }
	bool Push(Bit8u b) {
		if (Full()) return false;
		buf[(head + count) % buf.size()] = b;
		count++;
		return true;
	}
	Bit8u Peek() const { return buf[head]; }
	Bit8u Pop() {
		Bit8u b = buf[head];
		head = (head + 1) % buf.size();
		count--;
		return b;
	}
private:
	std::vector<Bit8u> buf;
	Bitu head = 0, count = 0;
};

struct FossilPort {
	CSerial* sp = 0;          // serial object this state belongs to
	bool active = false;      // initialized (fn 04h or implicit)
	bool pumping = false;     // pump event queued
	Ring rx, tx;
	bool overrun = false;
	Bit8u flow = 0;           // fn 0Fh bits: 1 XON/XOFF tx, 2 RTS/CTS, 8 XON/XOFF rx
	bool remote_xoff = false; // remote sent XOFF (tx held)
	bool sent_xoff = false;   // we sent XOFF (rx flow control)
	bool rts_low = false;     // RTS dropped (rx flow control)
	Bit8u pending_ctl = 0;    // XON/XOFF to send before data
	bool tx_disabled = false; // fn 10h bit 1
	bool ctlck_check = false; // fn 10h bit 0
	bool ctlck_seen = false;
	bool watchdog = false;    // fn 14h
	bool last_cd = false;
	Bit8u baudcode = DEFAULT_BAUDCODE;
	Bit8u lcr = 0x03;         // 8N1
	Bit8u mcr = 0x03;         // DTR + RTS, OUT2 off (no IRQ)
	bool brk = false;
};

struct FossilConfig {
	bool port_enabled[4] = {false, false, false, false};
	Bitu rxsize = 4096, txsize = 4096;
	Bitu speedup = 8;
	bool lockbaud = true;
	bool watchdog = true;
};

class Fossil;
Fossil* fossil = 0;

// ------------------------------------------------------------------------

class Fossil {
public:
	explicit Fossil(const FossilConfig& c);
	~Fossil();

	Bitu Int14();
	Bitu Int1C();
	void Pump(Bitu idx);
	void Tick();

private:
	FossilConfig cfg;
	FossilPort ports[4];
	CALLBACK_HandlerObject cb14, cb1c, cbid;
	RealPt stub14 = 0, stub1c = 0, idstr = 0;
	RealPt old14 = 0, old1c = 0;
	RealPt ctlc_flag = 0;         // fn 04h, BX=4F50h: ES:CX
	RealPt tick_fn[TICK_SLOTS];

	FossilPort* GetPort(Bit16u dx);
	void ResetPort(FossilPort& p, CSerial* sp);
	void Activate(FossilPort& p, bool reset);
	void Release(FossilPort& p);
	void ProgramLine(FossilPort& p);
	void ResetUART(FossilPort& p);
	void Schedule(FossilPort& p, bool busy);
	void DoPump(FossilPort& p);
	Bit16u Status(FossilPort& p);
	bool Carrier(FossilPort& p) { return p.sp->getCD(); }
	void SetMCR(FossilPort& p) { p.sp->Write_MCR(p.mcr); }
	Bitu Index(FossilPort& p) { return (Bitu)(&p - ports); }
	void Chain() { phys_writeb(Real2Phys(stub14) + STUB_CHAIN_FLAG, 1); }
	Bit16u KeyPeek(bool& avail);
	Bit16u KeyGet();
	void FillInfo(FossilPort* p);
};

void FOSSIL_PumpEvent(Bitu val) { if (fossil) fossil->Pump(val); }
void FOSSIL_TickHandler(void) { if (fossil) fossil->Tick(); }
Bitu FOSSIL_Int14Handler(void) { return fossil ? fossil->Int14() : CBRET_NONE; }
Bitu FOSSIL_Int1CHandler(void) { return fossil ? fossil->Int1C() : CBRET_NONE; }

Fossil::Fossil(const FossilConfig& c) : cfg(c) {
	for (Bitu i = 0; i < TICK_SLOTS; i++) tick_fn[i] = 0;

	// INT 14h stub with the FOSSIL signature at offset 6
	cb14.Allocate(&FOSSIL_Int14Handler, "FOSSIL Int 14");
	stub14 = cb14.Get_RealPointer();
	PhysPt s = Real2Phys(stub14);
	old14 = RealGetVec(0x14);
	static const Bit8u head[] = {0xEB, 0x07, 0x90, 0x90, 0x90, 0x90, 0x54, 0x19,
	                             FOSSIL_MAX_FUNCTION, 0xFB, 0xFE, 0x38};
	for (Bitu i = 0; i < sizeof(head); i++) phys_writeb(s + i, head[i]);
	phys_writew(s + 12, cb14.Get_callback());
	phys_writeb(s + 14, 0x2E); phys_writeb(s + 15, 0xF6); phys_writeb(s + 16, 0x06);
	phys_writew(s + 17, (Bit16u)(RealOff(stub14) + STUB_CHAIN_FLAG));
	phys_writeb(s + 19, 0x01);
	phys_writeb(s + 20, 0x75); phys_writeb(s + 21, 0x01);
	phys_writeb(s + 22, 0xCF);
	phys_writeb(s + 23, 0xEA); phys_writed(s + 24, old14);
	for (Bitu i = 28; i < 31; i++) phys_writeb(s + i, 0x90);
	phys_writeb(s + STUB_CHAIN_FLAG, 0);
	RealSetVec(0x14, stub14);

	// INT 1Ch stub for the fn 16h timer tick chain (always chains on)
	cb1c.Allocate(&FOSSIL_Int1CHandler, "FOSSIL Int 1C");
	stub1c = cb1c.Get_RealPointer();
	s = Real2Phys(stub1c);
	old1c = RealGetVec(0x1C);
	phys_writeb(s + 0, 0xFE); phys_writeb(s + 1, 0x38);
	phys_writew(s + 2, cb1c.Get_callback());
	phys_writeb(s + 4, 0xEA); phys_writed(s + 5, old1c);
	RealSetVec(0x1C, stub1c);

	// ID string for fn 1Bh, stored in a third (never executed) slot
	cbid.Allocate(0, "FOSSIL ID");
	idstr = cbid.Get_RealPointer();
	s = Real2Phys(idstr);
	for (Bitu i = 0; i < sizeof(FOSSIL_ID); i++) phys_writeb(s + i, (Bit8u)FOSSIL_ID[i]);

	TIMER_AddTickHandler(&FOSSIL_TickHandler);

	std::string list;
	for (Bitu i = 0; i < 4; i++) {
		if (!cfg.port_enabled[i]) continue;
		if (!list.empty()) list += ",";
		list += serial_comname[i];
	}
	LOG_MSG("FOSSIL: installed on INT 14h for %s (rx %u, tx %u bytes, speedup x%u%s)",
	        list.empty() ? "no ports" : list.c_str(), (unsigned)cfg.rxsize,
	        (unsigned)cfg.txsize, (unsigned)cfg.speedup,
	        cfg.lockbaud ? ", locked baud" : "");
}

Fossil::~Fossil() {
	TIMER_DelTickHandler(&FOSSIL_TickHandler);
	PIC_RemoveEvents(&FOSSIL_PumpEvent);
	for (Bitu i = 0; i < 4; i++) {
		FossilPort& p = ports[i];
		if (p.sp && serialports[i] == p.sp && p.sp->speedup != 1) {
			p.sp->speedup = 1;
			p.sp->changeLineProperties();
		}
	}
	// Restore vectors only if nobody hooked on top of us
	if (RealGetVec(0x14) == stub14) RealSetVec(0x14, old14);
	if (RealGetVec(0x1C) == stub1c) RealSetVec(0x1C, old1c);
}

// ---------------------------------------------------------------- ports --

FossilPort* Fossil::GetPort(Bit16u dx) {
	if (dx > 3 || !cfg.port_enabled[dx]) return 0;
	CSerial* sp = serialports[dx];
	if (!sp) return 0;
	FossilPort& p = ports[dx];
	// [serial] may have been reconfigured and the object replaced
	if (p.sp != sp) ResetPort(p, sp);
	return &p;
}

void Fossil::ResetPort(FossilPort& p, CSerial* sp) {
	PIC_RemoveSpecificEvents(&FOSSIL_PumpEvent, Index(p));
	bool wd = p.watchdog;
	p = FossilPort();
	p.sp = sp;
	p.rx.Resize(cfg.rxsize);
	p.tx.Resize(cfg.txsize);
	p.watchdog = wd;
	p.last_cd = sp->getCD();
}

void Fossil::ProgramLine(FossilPort& p) {
	static const Bit16u divisors[8] = {
		6, 3,          // 000 19200, 001 38400
		384, 192,      // 010 300,   011 600
		96, 48,        // 100 1200,  101 2400
		24, 12         // 110 4800,  111 9600
	};
	Bit16u div = cfg.lockbaud ? 1 : divisors[p.baudcode >> 5];
	Bit8u c = p.baudcode;
	Bit8u lcr = c & 0x07;                   // word length + stop bits
	switch ((c >> 3) & 3) {
	case 1: lcr |= 0x08; break;             // odd
	case 3: lcr |= 0x18; break;             // even
	default: break;                         // none
	}
	if (p.brk) lcr |= 0x40;
	p.lcr = lcr;
	p.sp->Write_LCR(0x80);                  // DLAB on
	p.sp->Write_THR((Bit8u)(div & 0xff));
	p.sp->Write_IER((Bit8u)(div >> 8));
	p.sp->Write_LCR(lcr);                   // DLAB off
}

void Fossil::ResetUART(FossilPort& p) {
	p.sp->Write_IER(0);                     // polled: no UART interrupts
	p.sp->Write_FCR(0x07);                  // FIFO on, clear rx and tx
	p.sp->Write_FCR(0x01);
	SetMCR(p);
	while (p.sp->Read_LSR() & 0x01) p.sp->Read_RHR();
}

void Fossil::Activate(FossilPort& p, bool reset) {
	if (p.active && !reset) return;
	if (reset || !p.active) {
		p.rx.Clear(); p.tx.Clear();
		p.overrun = false;
		p.flow = 0;
		p.remote_xoff = p.sent_xoff = p.rts_low = false;
		p.pending_ctl = 0;
		p.tx_disabled = false;
		p.ctlck_check = p.ctlck_seen = false;
		p.brk = false;
	}
	p.active = true;
	p.mcr = 0x03;                           // raise DTR (and RTS)
	p.sp->speedup = cfg.speedup;
	ProgramLine(p);
	ResetUART(p);
	p.last_cd = Carrier(p);
	Schedule(p, true);
}

void Fossil::Release(FossilPort& p) {
	// Deinit: stop servicing once pending output has drained. DTR unchanged.
	p.active = false;
	Schedule(p, true);
}

void Fossil::Schedule(FossilPort& p, bool busy) {
	if (p.pumping) return;
	float iv = 1.0f;
	if (busy) {
		// refill the 16-byte FIFO a little before it runs dry
		iv = p.sp->bytetime * (float)(UART_FIFO - 4);
		if (iv < 0.02f) iv = 0.02f;
		if (iv > 1.0f) iv = 1.0f;
	}
	PIC_AddEvent(&FOSSIL_PumpEvent, iv, Index(p));
	p.pumping = true;
}

void Fossil::Pump(Bitu idx) {
	if (idx > 3) return;
	FossilPort& p = ports[idx];
	p.pumping = false;
	if (!p.sp || serialports[idx] != p.sp) return;
	DoPump(p);
	bool busy = !p.tx.Empty() || !(p.sp->Read_LSR() & 0x40);
	if (p.active || busy) {
		Schedule(p, busy || p.pending_ctl);
	} else if (p.sp->speedup != 1) {
		p.sp->speedup = 1;                  // fully released
		p.sp->changeLineProperties();
	}
}

void Fossil::DoPump(FossilPort& p) {
	CSerial* sp = p.sp;
	// receive: UART FIFO -> rx ring
	for (Bitu guard = 0; guard < 64 && (sp->Read_LSR() & 0x01); guard++) {
		Bit8u b = (Bit8u)sp->Read_RHR();
		if ((p.flow & 0x01) && (b == 0x13 || b == 0x11)) {
			p.remote_xoff = (b == 0x13);
			continue;
		}
		if (p.ctlck_check && (b == 0x03 || b == 0x0B)) {
			p.ctlck_seen = true;
			continue;
		}
		if (!p.rx.Push(b)) p.overrun = true;
	}
	// receive flow control
	Bitu hi = p.rx.Capacity() * 3 / 4, lo = p.rx.Capacity() / 4;
	if (p.flow & 0x02) {
		if (!p.rts_low && p.rx.Size() >= hi) { p.rts_low = true; p.mcr &= ~0x02; SetMCR(p); }
		else if (p.rts_low && p.rx.Size() <= lo) { p.rts_low = false; p.mcr |= 0x02; SetMCR(p); }
	}
	if (p.flow & 0x08) {
		if (!p.sent_xoff && p.rx.Size() >= hi) { p.sent_xoff = true; p.pending_ctl = 0x13; }
		else if (p.sent_xoff && p.rx.Size() <= lo) { p.sent_xoff = false; p.pending_ctl = 0x11; }
	}
	// transmit: tx ring -> UART FIFO (only when the FIFO is empty, so we
	// can always write a full FIFO's worth without overflowing it)
	if (!(sp->Read_LSR() & 0x20) || p.brk) return;
	Bitu room = UART_FIFO;
	if (p.pending_ctl) { sp->Write_THR(p.pending_ctl); p.pending_ctl = 0; room--; }
	bool may = !p.tx_disabled && !p.remote_xoff && (!(p.flow & 0x02) || sp->getCTS());
	while (may && room && !p.tx.Empty()) { sp->Write_THR(p.tx.Pop()); room--; }
}

Bit16u Fossil::Status(FossilPort& p) {
	Bit8u ah = 0, al = 0x08;                // AL bit 3 is always set
	if (!p.rx.Empty()) ah |= 0x01;          // RDA
	if (p.overrun) { ah |= 0x02; p.overrun = false; }
	if (!p.tx.Full()) ah |= 0x20;           // THRE: room in output buffer
	if (p.tx.Empty() && !p.pending_ctl && (p.sp->Read_LSR() & 0x40))
		ah |= 0x40;                         // TSRE: output completely sent
	if (p.sp->getCTS()) al |= 0x10;
	if (p.sp->getDSR()) al |= 0x20;
	if (p.sp->getRI())  al |= 0x40;
	if (Carrier(p))     al |= 0x80;         // DCD
	return (Bit16u)((ah << 8) | al);
}

void Fossil::Tick() {
	for (Bitu i = 0; i < 4; i++) {
		FossilPort& p = ports[i];
		if (!p.sp || serialports[i] != p.sp) continue;
		bool cd = p.sp->getCD();
		if (p.watchdog && cfg.watchdog && p.last_cd && !cd) {
			LOG_MSG("FOSSIL: carrier lost on %s with watchdog enabled, exiting",
			        serial_comname[i]);
			p.last_cd = cd;
			throw 1;                        // same clean exit as the killswitch
		}
		p.last_cd = cd;
	}
}

// ------------------------------------------------------------- keyboard --

Bit16u Fossil::KeyPeek(bool& avail) {
	Bit16u head = real_readw(0x40, 0x1A), tail = real_readw(0x40, 0x1C);
	avail = head != tail;
	return avail ? real_readw(0x40, head) : 0xFFFF;
}

Bit16u Fossil::KeyGet() {
	bool avail;
	Bit16u key;
	for (;;) {
		key = KeyPeek(avail);
		if (avail) break;
		CALLBACK_Idle();
	}
	Bit16u head = real_readw(0x40, 0x1A) + 2;
	if (head >= real_readw(0x40, 0x82)) head = real_readw(0x40, 0x80);
	real_writew(0x40, 0x1A, head);
	if ((key & 0xff) == 0x03 && ctlc_flag) {
		PhysPt f = Real2Phys(ctlc_flag);
		mem_writeb(f, mem_readb(f) + 1);
	}
	return key;
}

// ---------------------------------------------------------- driver info --

void Fossil::FillInfo(FossilPort* p) {
	Bit8u info[19];
	Bit16u cols = real_readw(0x40, 0x4A);
	Bit8u rows = real_readb(0x40, 0x84) + 1;
	if (rows < 2) rows = 25;
	Bit16u ib = 0, ifree = 0, ob = 0, ofree = 0;
	Bit8u baud = DEFAULT_BAUDCODE;
	if (p) {
		ib = (Bit16u)p->rx.Capacity(); ifree = (Bit16u)p->rx.Free();
		ob = (Bit16u)p->tx.Capacity(); ofree = (Bit16u)p->tx.Free();
		baud = p->baudcode;
	}
	info[0] = sizeof(info); info[1] = 0;
	info[2] = FOSSIL_SPEC_REV;
	info[3] = FOSSIL_DRIVER_REV;
	info[4] = (Bit8u)(RealOff(idstr) & 0xff); info[5] = (Bit8u)(RealOff(idstr) >> 8);
	info[6] = (Bit8u)(RealSeg(idstr) & 0xff); info[7] = (Bit8u)(RealSeg(idstr) >> 8);
	info[8]  = (Bit8u)(ib & 0xff);    info[9]  = (Bit8u)(ib >> 8);
	info[10] = (Bit8u)(ifree & 0xff); info[11] = (Bit8u)(ifree >> 8);
	info[12] = (Bit8u)(ob & 0xff);    info[13] = (Bit8u)(ob >> 8);
	info[14] = (Bit8u)(ofree & 0xff); info[15] = (Bit8u)(ofree >> 8);
	info[16] = (Bit8u)cols;
	info[17] = rows;
	info[18] = baud;
	Bitu n = reg_cx < sizeof(info) ? reg_cx : sizeof(info);
	for (Bitu i = 0; i < n; i++)
		mem_writeb(PhysMake(SegValue(es), (Bit16u)(reg_di + i)), info[i]);
	reg_ax = (Bit16u)n;
}

// ------------------------------------------------------------- dispatch --

Bitu Fossil::Int14() {
	phys_writeb(Real2Phys(stub14) + STUB_CHAIN_FLAG, 0);
	const Bit8u fn = reg_ah;

	// Functions that do not use a port
	switch (fn) {
	case 0x07:                              // timer tick parameters
		reg_al = 0x1C; reg_ah = 18; reg_dx = 55;
		return CBRET_NONE;
	case 0x0D: {                            // keyboard read, no wait
		bool avail;
		reg_ax = KeyPeek(avail);
		return CBRET_NONE;
	}
	case 0x0E:                              // keyboard read, wait
		reg_ax = KeyGet();
		return CBRET_NONE;
	case 0x11: {                            // set cursor position
		INT10_SetCursorPos(reg_dh, reg_dl, real_readb(0x40, 0x62));
		return CBRET_NONE;
	}
	case 0x12: {                            // get cursor position
		Bit8u page = real_readb(0x40, 0x62);
		reg_dl = real_readb(0x40, 0x50 + page * 2);
		reg_dh = real_readb(0x40, 0x50 + page * 2 + 1);
		return CBRET_NONE;
	}
	case 0x13: {                            // write char via DOS (ANSI)
		Bit8u c = reg_al;
		Bit16u n = 1;
		Bit16u save_ax = reg_ax;
		DOS_WriteFile(STDOUT, &c, &n);
		reg_ax = save_ax;
		return CBRET_NONE;
	}
	case 0x15:                              // write char via BIOS
		INT10_TeletypeOutput(reg_al, 7);
		return CBRET_NONE;
	case 0x16: {                            // timer tick chain add/remove
		RealPt fp = RealMake(SegValue(es), reg_dx);
		reg_ax = 0xFFFF;
		for (Bitu i = 0; i < TICK_SLOTS; i++) {
			if (reg_al == 1 && tick_fn[i] == 0) { tick_fn[i] = fp; reg_ax = 0; break; }
			if (reg_al == 0 && tick_fn[i] == fp) { tick_fn[i] = 0; reg_ax = 0; break; }
		}
		return CBRET_NONE;
	}
	case 0x17:                              // reboot -> end the session
		LOG_MSG("FOSSIL: reboot requested (fn 17h), exiting");
		throw 1;
	case 0x7E: case 0x7F:                   // external applications: not supported
		reg_bl = reg_al; reg_bh = 0; reg_ax = 0x1954;
		return CBRET_NONE;
	default:
		break;
	}

	// Dummy port 00FFh: succeed without doing anything
	if (reg_dx == 0x00FF) {
		if (fn == 0x04) { reg_ax = 0x1954; reg_bl = FOSSIL_MAX_FUNCTION; reg_bh = FOSSIL_SPEC_REV; }
		else if (fn == 0x1B) FillInfo(0);
		return CBRET_NONE;
	}

	FossilPort* pp = GetPort(reg_dx);
	if (!pp) { Chain(); return CBRET_NONE; }    // not ours: BIOS handles it
	FossilPort& p = *pp;
	const Bitu idx = Index(p);

	switch (fn) {
	case 0x00:                              // set baud rate / line settings
		p.baudcode = reg_al;
		if (p.active) ProgramLine(p);
		reg_ax = Status(p);
		break;
	case 0x01:                              // transmit with wait
		Activate(p, false);
		while (p.tx.Full()) {
			DoPump(p);
			if (!p.tx.Full() || !Carrier(p)) break;
			CALLBACK_Idle();
			if (serialports[idx] != p.sp) return CBRET_NONE;
		}
		p.tx.Push(reg_al);
		DoPump(p);
		reg_ax = Status(p);
		break;
	case 0x02:                              // receive with wait
		Activate(p, false);
		DoPump(p);
		while (p.rx.Empty()) {
			CALLBACK_Idle();
			if (serialports[idx] != p.sp) { reg_ax = 0; return CBRET_NONE; }
			DoPump(p);
		}
		reg_ah = 0;
		reg_al = p.rx.Pop();
		break;
	case 0x03:                              // status
		if (p.active) DoPump(p);
		reg_ax = Status(p);
		break;
	case 0x04:                              // initialize
		Activate(p, true);
		if (reg_bx == 0x4F50) ctlc_flag = RealMake(SegValue(es), reg_cx);
		reg_ax = 0x1954;
		reg_bl = FOSSIL_MAX_FUNCTION;
		reg_bh = FOSSIL_SPEC_REV;
		break;
	case 0x05:                              // deinitialize
		p.brk = false;
		if (p.active) { p.sp->Write_LCR(p.lcr & ~0x40); Release(p); }
		break;
	case 0x06:                              // raise/lower DTR
		if (reg_al) p.mcr |= 0x01; else p.mcr &= ~0x01;
		SetMCR(p);
		break;
	case 0x08:                              // flush (wait until sent)
		if (!p.active) break;
		for (;;) {
			DoPump(p);
			if (p.tx.Empty() && !p.pending_ctl && (p.sp->Read_LSR() & 0x40)) break;
			if (!Carrier(p)) break;
			CALLBACK_Idle();
			if (serialports[idx] != p.sp) return CBRET_NONE;
		}
		break;
	case 0x09:                              // purge output
		p.tx.Clear();
		if (p.active) p.sp->Write_FCR(0x05);
		break;
	case 0x0A:                              // purge input
		p.rx.Clear();
		p.overrun = false;
		if (p.active) {
			p.sp->Write_FCR(0x03);
			if (p.sent_xoff) { p.sent_xoff = false; p.pending_ctl = 0x11; }
			if (p.rts_low) { p.rts_low = false; p.mcr |= 0x02; SetMCR(p); }
		}
		break;
	case 0x0B:                              // transmit, no wait
		Activate(p, false);
		DoPump(p);
		reg_ax = p.tx.Push(reg_al) ? 1 : 0;
		DoPump(p);
		break;
	case 0x0C:                              // peek
		if (p.active) DoPump(p);
		reg_ax = p.rx.Empty() ? 0xFFFF : p.rx.Peek();
		break;
	case 0x0F:                              // flow control
		p.flow = reg_al & 0x0B;
		if (!(p.flow & 0x01)) p.remote_xoff = false;
		if (!(p.flow & 0x02) && p.rts_low) { p.rts_low = false; p.mcr |= 0x02; SetMCR(p); }
		if (!(p.flow & 0x08) && p.sent_xoff) { p.sent_xoff = false; p.pending_ctl = 0x11; }
		break;
	case 0x10:                              // ^C/^K checking, transmitter on/off
		p.ctlck_check = (reg_al & 0x01) != 0;
		p.tx_disabled = (reg_al & 0x02) != 0;
		reg_ax = p.ctlck_seen ? 1 : 0;
		p.ctlck_seen = false;
		break;
	case 0x14:                              // watchdog
		p.watchdog = reg_al != 0;
		p.last_cd = Carrier(p);
		break;
	case 0x18: {                            // block read
		if (p.active) DoPump(p);
		Bitu n = 0;
		while (n < reg_cx && !p.rx.Empty()) {
			mem_writeb(PhysMake(SegValue(es), (Bit16u)(reg_di + n)), p.rx.Pop());
			n++;
		}
		if (p.active) DoPump(p);
		reg_ax = (Bit16u)n;
		break;
	}
	case 0x19: {                            // block write
		Activate(p, false);
		DoPump(p);
		Bitu n = 0;
		while (n < reg_cx && !p.tx.Full()) {
			p.tx.Push(mem_readb(PhysMake(SegValue(es), (Bit16u)(reg_di + n))));
			n++;
		}
		DoPump(p);
		reg_ax = (Bit16u)n;
		break;
	}
	case 0x1A:                              // break on/off
		p.brk = reg_al != 0;
		p.remote_xoff = false;
		p.sp->Write_LCR(p.brk ? (p.lcr | 0x40) : (p.lcr & ~0x40));
		p.lcr = p.brk ? (p.lcr | 0x40) : (p.lcr & ~0x40);
		break;
	case 0x1B:                              // driver information
		FillInfo(&p);
		break;
	default:                                // unknown: registers unchanged
		break;
	}
	return CBRET_NONE;
}

Bitu Fossil::Int1C() {
	for (Bitu i = 0; i < TICK_SLOTS; i++) {
		if (!tick_fn[i]) continue;
		CALLBACK_RunRealFar(RealSeg(tick_fn[i]), RealOff(tick_fn[i]));
	}
	return CBRET_NONE;
}

bool ParsePorts(const char* s, bool out[4]) {
	std::string v(s);
	for (size_t i = 0; i < v.size(); i++) v[i] = (char)tolower((unsigned char)v[i]);
	for (Bitu i = 0; i < 4; i++) out[i] = false;
	if (v.empty() || v == "all") {
		for (Bitu i = 0; i < 4; i++) out[i] = true;
		return true;
	}
	bool any = false;
	for (size_t i = 0; i < v.size(); i++) {
		char c = v[i];
		if (c >= '1' && c <= '4') { out[c - '1'] = true; any = true; }
	}
	return any;
}

void FOSSIL_Shutdown(Section* /*sec*/) {
	delete fossil;
	fossil = 0;
}

} // namespace

void FOSSIL_Init(Section* sec) {
	Section_prop* section = static_cast<Section_prop*>(sec);
	if (!section->Get_bool("enabled")) return;

	FossilConfig c;
	if (!ParsePorts(section->Get_string("ports"), c.port_enabled)) {
		LOG_MSG("FOSSIL: invalid ports= value '%s', using all",
		        section->Get_string("ports"));
		ParsePorts("all", c.port_enabled);
	}
	c.rxsize   = (Bitu)section->Get_int("rxbuffer");
	c.txsize   = (Bitu)section->Get_int("txbuffer");
	c.speedup  = (Bitu)section->Get_int("speedup");
	c.lockbaud = section->Get_bool("lockbaud");
	c.watchdog = section->Get_bool("watchdog");
	if (c.speedup < 1) c.speedup = 1;

	fossil = new Fossil(c);
	sec->AddDestroyFunction(&FOSSIL_Shutdown, false);
}
