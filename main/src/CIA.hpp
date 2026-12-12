/*
 Copyright (C) 2024 retroelec <retroelec42@gmail.com>

 This program is free software; you can redistribute it and/or modify it
 under the terms of the GNU General Public License as published by the
 Free Software Foundation; either version 3 of the License, or (at your
 option) any later version.

 This program is distributed in the hope that it will be useful, but
 WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License
 for more details.

 For the complete text of the GNU General Public License see
 http://www.gnu.org/licenses/.
*/
#ifndef CIA_H
#define CIA_H

#include <cstdint>

// Something on the FLAG input that pulls it low at times it knows ahead: the
// datasette's read line, on CIA 1. The CIA calls flagTime() when its clock
// reaches the time it was armed for, and the source calls CIA::flagEdge()
// from there for a falling edge. It returns whether to be called again, with
// `at` moved on to the next time.
class CiaFlagSource {
public:
  virtual bool flagTime(uint32_t& at) = 0;
};

// The timers and the interrupt logic are cycle exact, after Frodo's single
// cycle 6526 (src/CIA_SC.cpp, Frodo Copyright (C) Christian Bauer, GPL v2 or
// later). Frodo calls its EmulateCycle() for every cycle; here the CIA is
// brought up to date only when something needs it, a register access or the
// CPU asking about the interrupt line, and the stretches in which a timer
// just counts down are skipped in one step. Demos depend on this: a stable
// NMI that jumps through the timer registers ($fffa pointing at $dd04) takes
// the timer's value on one exact cycle as its target.

class CIA {
public:
  // Ports and data direction at 0 to 3, the TOD at 8 to 11, the control
  // registers at $0e and $0f. The timers, the SDR and the interrupt
  // registers are kept below.
  uint8_t ciaReg[0x10];

  struct Timer {
    uint16_t counter;
    uint16_t latch;
    bool     pbToggle;
    bool     idle;
    bool     output;
    uint8_t  countDelay;    // delay line for the count input
    uint8_t  loadDelay;     // delay line for a load
    uint8_t  oneshotDelay;  // delay line for one-shot mode
  };
  Timer ta, tb;

  // The serial port, after VICE (src/core/ciacore.c, by Andre Fachat,
  // Ettore Perazzoli, Andreas Boose, Alexander Bluhm and Olaf Seibert, GPL v2
  // or later). sdrDelay is its delay line: events scheduled a few cycles on,
  // and a history of the CNT output, shifted left once a cycle while
  // anything in it moves. srBits counts the half bits still to shift out.
  uint8_t  sdr;
  uint8_t  srBits;
  uint16_t shifter;
  bool     sdrValid;        // a byte is waiting in SDR behind the shifter
  bool     sdrForceFinish;
  bool     cntOut;
  uint32_t sdrDelay;
  uint8_t icr;      // what $0d reads
  uint8_t intMask;  // what $0d was written
  uint8_t setIrDelay;
  uint8_t clearIrDelay;
  uint8_t irqDelay;
  bool    triggerTbBug;

  // The cycle the next tick is for: every cycle before it has been counted.
  uint32_t clk;
  // Up to here the timers only count down, or reload without effect, so
  // nothing can change the interrupt line and catching up can wait.
  uint32_t quietUntil;
  bool     resync;
  // Worked out with quietUntil: the timer runs on through underflows that
  // change nothing but itself, so a skip may cross them.
  bool     taFree;
  bool     tbFree;
  // Timer A held where it stands, a latch of 0 reloading every cycle: a skip
  // only turns its toggle over, every cycle if taFlips.
  bool     taHeld;
  bool     taFlips;

  // The interrupt output: IRQ for CIA 1, NMI for CIA 2. riseAt is the cycle
  // it went active, and edge stays set until the CPU takes an NMI from it.
  bool     irqLine;
  bool     edge;
  uint32_t riseAt;
  // When a read of ICR last let the line go. The CPU polls the line a cycle
  // before an instruction's last, so LDA $DC0D can still be interrupted by
  // the very interrupt its read acknowledges, and the handler reads 0.
  uint32_t fallAt;
  bool     fell;  // set with fallAt, cleared by the CPU once past its poll

  // The time of day clock, after VICE (src/core/ciacore.c). It counts the
  // mains, 50 Hz, divided down to tenths of a second; the time itself is in
  // ciaReg[8..11]. Reading the hours freezes what reads return until the
  // tenths are read, writing the hours stops the clock until the tenths are
  // written, and with CRB bit 7 set the writes go to the alarm instead.
  uint8_t  todAlarm[4];
  uint8_t  todLatch[4];
  bool     todLatched;
  bool     todStopped;
  uint8_t  todTickCounter;   // the 50/60 Hz ring divider, 0..5
  uint32_t todNext;          // the cycle of the next mains tick
  uint32_t todSecondStart;
  uint8_t  todPowerCount;    // mains ticks so far this second

  // The FLAG input. While flagArmed, quietUntil never passes flagAt, so
  // runTo() stops on that very cycle and asks flagSource what happens there.
  // Nothing is armed without a tape, and then none of this costs a thing.
  CiaFlagSource* flagSource = nullptr;
  bool           flagArmed  = false;
  uint32_t       flagAt     = 0;
  // Wakes flagSource at `at`, which is not before clk.
  void armFlag(uint32_t at) {
    flagArmed = true;
    flagAt    = at;
    if (static_cast<int32_t>(quietUntil - at) > 0) {
      quietUntil = at;
    }
  }
  // A falling edge on FLAG, on cycle clk: ICR bit 4, and an interrupt if it
  // is enabled, as a timer underflow on that cycle would raise one.
  void flagEdge() {
    icr |= 0x10;
    quietUntil = clk;
  }

  CIA(bool isCIA1);
  void init(bool isCIA1);

  // Count every cycle before `now`.
  void runTo(uint32_t now);
  // The same, but only where the interrupt line could have changed.
  inline void catchUp(uint32_t now) {
    if (static_cast<int32_t>(now - quietUntil) > 0) {
      runTo(now);
    }
  }
  // Whether the line was active by cycle `cycle`.
  inline bool activeBy(uint32_t cycle) const {
    return irqLine && (static_cast<int32_t>(cycle - riseAt) >= 0);
  }
  // Port B with the timer outputs on PB6 and PB7, if they are switched there.
  uint8_t timerOnPB(uint8_t val) const;

  // Both expect runTo() to have counted every cycle up to and including the
  // one the access falls on.
  uint8_t getCommonCIAReg(uint8_t ciaidx);
  void setCommonCIAReg(uint8_t ciaidx, uint8_t val);

private:
  void tick();
  void emulateTimer(Timer& t, uint8_t& cr, bool input);
  void setQuietUntil();
  bool held(const Timer& t, uint8_t cr, bool input, bool& flips);
  void skip(uint32_t cycles);
  void raise();
  void sdrTick();
  void sdrModeChange(uint8_t cra);
  bool sdrQuiet() const;
  void todPowerTick();
  void todCheckAlarm();
};
#endif // CIA_H
