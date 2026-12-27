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
#ifndef CPUC64_H
#define CPUC64_H

#include <stdint.h>
#include "C64Mouse.hpp"
#include "Cartridge.hpp"
#include "CIA.hpp"
#include "CPU6502.hpp"
#include "Datasette.hpp"
#include "drive/Drive1541.hpp"
#include "drive/IecBus.hpp"
#include "drive/IecLines.hpp"
#include "Joystick.hpp"
#include "VIC.hpp"
#include <atomic>
#include <cstdint>
#include <mutex>
#include "freertos/idf_additions.h"
#include "menuoverlay/MenuDataStore.hpp"
#include "sid/SidReadback.hpp"

class C64Emu;

class CPUC64 : public CPU6502 {
private:
  uint16_t iecTrapAddr[8] = {};
  uint8_t iecTrapSavedByte[8] = {};
  bool iecTrapsActive = false;
  int  driveCycleDebt = 0;
  // The part of driveCycleDebt added since the loop in executeUntilCycle()
  // last came round, which the drive is not due yet: the time of the
  // instruction just run, and of any interrupt it took. The rest may be owed
  // only because the drive was left in a spin (Drive1541::spinning()), and is
  // paid wherever the drive is looked at.
  int  driveUndue = 0;
  // The drive runs on its own 1 MHz clock, a little faster than a PAL C64's.
  // What is left over, in C64 clock units, of the drive cycles owed beyond
  // one per C64 cycle (see emulateDriveCycles()).
  static constexpr uint32_t DRIVE_CLOCK_HZ = 1000000;
  static constexpr uint32_t C64_CLOCK_HZ   = 985248;
  uint32_t driveClockRest = 0;
  // Runs the drive until it has caught up with everything it is due.
  void payDriveDue() { driveCycleDebt = drive.catchUp(driveCycleDebt - driveUndue) + driveUndue; }
  // Set while an instruction runs whose wait for the VIC is already in
  // numofcycles, so its writes do not count the wait a second time.
  bool stallTaken = false;
  // The positions, as numofcycles counts them, at which the VIC holds BA low
  // and so stops the CPU on its next read: bad line and sprite fetches for
  // this line, followed by the start of the next one so a stall can run on
  // over the line boundary. See buildBaMask().
  // Bit p & 31 of baWord[p >> 5] is position p. Bits past BA_POSITIONS are
  // always clear.
  static const uint8_t BA_POSITIONS = 80;
  uint32_t baWord[3] = {};
  inline bool baLowBit(uint8_t p) const __attribute__((always_inline)) {
      return (baWord[p >> 5] >> (p & 31)) & 1;
  }
  // BA is known high at every position from baClearLo up to, not including,
  // baClearHi, which is the first low one from baClearLo on (or
  // BA_POSITIONS). Most instructions fall inside that stretch, and are
  // answered from it with two compares. Anything that sets a bit in
  // baWord[] empties it.
  mutable uint8_t baClearLo = 0;
  mutable uint8_t baClearHi = 0;
  // True when BA is high at every position from `from` up to, not including,
  // `to`; false, which only sends the caller the slow way, when it is not or
  // when the window reaches past BA_POSITIONS.
  inline bool baClear(unsigned from, unsigned to) const __attribute__((always_inline)) {
      if ((from >= baClearLo) && (to <= baClearHi)) {
          return true;
      }
      return baClearFrom(from, to);
  }
  bool    baClearFrom(unsigned from, unsigned to) const;
  // The first position from p on where BA is low, or where it is high, below
  // BA_POSITIONS; BA_POSITIONS if there is none. p is below BA_POSITIONS.
  uint8_t baNextLow(uint8_t p) const;
  uint8_t baNextHigh(uint8_t p) const;
  // False when nothing in baWord[] is set, which is most lines: then no
  // instruction can stall and stalledEnd() need not look.
  bool    baAny = false;
  void    buildBaMask();
  // Marks where the sprites fetched at the end of the line hold BA, from the
  // VIC's state as it is now.
  void    markSpriteTail();
  // The next line is a bad line, so BA stays low past the end of baWord[].
  bool    tailBad = false;
  // With tailBad, where the sprites the next line fetches at its end hold BA
  // on from the bad line's: bit k is that line's position 54 + k. Worked out
  // only when a stall gets that far, which is rare.
  mutable uint32_t nextTailBa      = 0;
  mutable bool     nextTailBaStale = true;
  void             predictNextTail() const;
  void    setBadLineBa(uint8_t from, bool on);
  void    markBa(int first, int last);
  inline void markBaBits(const uint32_t bits[3]) __attribute__((always_inline)) {
      baAny     = true;
      baClearHi = 0;
      baWord[0] |= bits[0];
      baWord[1] |= bits[1];
      baWord[2] |= bits[2];
  }
  // Whether BA is low at position p, which may be past the end of the line.
  // Past baWord[] it is low only if the next line is a bad line: to that
  // line's cycle 54, and then wherever its sprites hold it, as they can on
  // into the line after (irqdma's tests, sprites 0, 2 and 5).
  inline bool baLowAt(uint8_t p) const __attribute__((always_inline)) {
      if (p < BA_POSITIONS) {
          return baLowBit(p);
      }
      if (!tailBad) {
          return false;
      }
      if (p < 63 + 54) {
          return true;
      }
      if (nextTailBaStale) {
          predictNextTail();
      }
      uint8_t k = p - (63 + 54);
      return (k < 32) && ((nextTailBa >> k) & 1);
  }
  uint8_t stalledEnd(uint8_t start, uint8_t length, uint8_t writes) const;
// Where an instruction starting at `start` ends once the VIC has had its
  // cycles. JSR and BRK read again after their pushes, so their reads and writes
  // are taken in two parts, as interruptSequence() does for an interrupt.
  inline uint8_t instrEnd(uint8_t start, uint8_t opcode, uint8_t length) const {
      if (opcode == 0x20) {
          // JSR: three reads, two pushes, then the high byte of the target.
          return stalledEnd(stalledEnd(start, 5, 2), 1, 0);
      }
      if (opcode == 0x00) {
          // BRK: two reads, three pushes, the two reads of the vector.
          return stalledEnd(stalledEnd(start, 5, 3), 2, 0);
      }
      return stalledEnd(start, length, trailingWritesOf(opcode));
  }
  // Where the last instruction or interrupt sequence was held by BA, as
  // clock cycles, for cyclesSeen(). stalledEnd() fills it in while
  // recordStalls is set.
  static const uint8_t MAX_STALLS = 8;
  mutable bool     recordStalls = false;
  mutable uint8_t  stallCount   = 0;
  mutable uint32_t stallFrom[MAX_STALLS] = {};
  mutable uint32_t stallTo[MAX_STALLS]   = {};
  // SEI's own stalls, from stallNoCountFrom on, add nothing to the delay of
  // an IRQ. An NMI's delay counts them as any other.
  bool     stallNoCount     = false;
  uint32_t stallNoCountFrom = 0;
  uint32_t cyclesSeen(uint32_t rise, uint32_t now, bool nmi = false) const;
  bool    dmaOnLastRead() const override;
  bool    nmiHijacks() override;
  // numofcycles when the instruction now running began, before any wait for BA.
  uint8_t instrStart = 0;
  void    syncDrive(uint8_t offset);
  bool handleIecTrap(uint16_t addr);
  void onAtnChanged();
  C64Emu *c64emu;
  uint8_t *ram;
  uint8_t *basicrom;
  uint8_t *kernalrom;
  uint8_t *charrom;
  Joystick joystick;
  // A USB mouse as a 1351 or a KoalaPad, off unless the menu turns it on
  C64Mouse mouse;
  MenuDataStore* menuDataStore = MenuDataStore::getInstance();

  uint8_t sidreg[0x100];

  // Limit frame rate to ~50Hz
  SemaphoreHandle_t frameRateMutex;

  bool bankARAM;
  bool bankDRAM;
  bool bankERAM;
  bool bankDIO;
  // Where a read from each page goes when it is plain memory: RAM, or the
  // BASIC, KERNAL or character ROM the port has banked in. nullptr where
  // getMemSlow() has to look, which is the I/O at $d000-$dfff while it is
  // visible. Bytes 0 and 1 are the port, and are never read from here.
  const uint8_t* readPage[256] = {};
  // Whether a write to the page goes straight to RAM: every page but visible
  // I/O, bytes 0 and 1 again excepted.
  bool writeRamPage[256] = {};
  // The banking readPage and writeRamPage were built for, 0xff for none yet:
  // the port's three banking bits, and a cartridge's lines as cartLines has
  // them. VICE numbers the PLA's 32 configurations the same way.
  uint8_t mapConfig = 0xff;
  // What each banked region of readPage holds, one of the MAP_ values below:
  // $8000 (mapL), $a000, $d000, $e000, and the parts an Ultimax cartridge
  // leaves unconnected, $1000-$7fff and $c000-$cfff (mapU).
  uint8_t mapL = 0xff;
  uint8_t mapA = 0xff;
  uint8_t mapD = 0xff;
  uint8_t mapE = 0xff;
  uint8_t mapU = 0xff;
  void remapMemory(bool full);
  uint8_t getMemSlow(uint16_t addr);
  // The cartridge in the expansion port, or nullptr. cartLines is its EXROM
  // line pulled low as bit 3 and GAME as bit 4, and ultimax is GAME alone.
  Cartridge* cart      = nullptr;
  uint8_t    cartLines = 0;
  bool       ultimax   = false;
  // Takes the cartridge's lines and banks into the page table.
  void cartridgeChanged();
  // The 6510's port; see readPort().
  uint8_t  portDir       = 0;
  uint8_t  portData      = 0;
  uint8_t  portOut       = 0;
  uint8_t  portHeld      = 0;
  bool     portFading[2] = {false, false};
  uint32_t portFadeAt[2] = {0, 0};
  void     chargePortBit(uint8_t bit, uint8_t level);
  void     updatePort();
  uint8_t  readPort();
  // The datasette's motor follows bit 5 of the port; see tapeMotor().
  void     tapeMotor();
  // What tapeRequest() asked for, taken by run() between rasterlines.
  std::atomic<uint8_t> tapeCmd{0};
  const TapImage*      tapeCmdImage = nullptr;
  void     takeTapeRequest();
  // After typeThenRun(): 1 while the command typed has not yet left READY,
  // 2 while it runs, 0 once RUN has been typed.
  volatile uint8_t runWhenReady = 0;
  void     watchForReady();

  std::mutex pcMutex;


  inline void adaptVICBaseAddrs(bool fromcia) __attribute__((always_inline));
  void applyCia2PortA();
  inline void decodeRegister1(uint8_t val) __attribute__((always_inline));
  // The cycle a CIA access falls on. lineStart counts every cycle of the
  // lines before this one, so lineStart + numofcycles is the C64's clock;
  // it wraps after an hour or so, which every comparison of it allows for.
  uint32_t lineStart = 0;
  uint16_t instrPC   = 0;
  uint32_t ioCycle(uint16_t addr, bool write) const;
  // Stores the VIC's bus byte in the RAM under the port, at $00 or $01.
  void writePortRam(uint16_t addr);
  // Takes an NMI or IRQ that was raised two cycles before now, as the 6510
  // does. True if one was taken.
  bool takeInterruptSlow();
  // takeInterrupt() does nothing more than clear branchHold and iHeld, and
  // follow the VIC's line in vicIrqWas, when nothing can be pending, which is
  // nearly every instruction: no sequence just ended, no NMI edge and CIA 2
  // quiet, the VIC's line not just risen or let go and not up unmasked, and
  // the IRQ masked or CIA 1 quiet with its line down. Its catchUp() calls are
  // no-ops then, since neither CIA can change before its quietUntil.
  inline bool takeInterrupt() __attribute__((always_inline)) {
      if (entered | vicFell) {
          return takeInterruptSlow();
      }
      bool     masked = iHeld ? iPolled : iflag;
      uint32_t poll   = lineStart + numofcycles - 1;
      if (!deactivateCIA2 &&
          (cia2.edge || (static_cast<int32_t>(poll - cia2.quietUntil) > 0))) {
          return takeInterruptSlow();
      }
      bool vicLine = vicIrqLine();
      if (vicLine && (!vicIrqWas || !masked)) {
          return takeInterruptSlow();
      }
      if (!masked &&
          (cia1.irqLine || cia1.fell || (static_cast<int32_t>(poll - cia1.quietUntil) > 0))) {
          return takeInterruptSlow();
      }
      vicIrqWas  = vicLine;
      branchHold = false;
      iHeld      = false;
      return false;
  }
  bool cia1LineAtPoll(uint32_t now, uint32_t lag);
  void interruptSequence(bool nmi);
  // The last instruction was a taken branch inside its page, which delays an
  // interrupt that came in its last cycle.
  bool branchHold = false;
  // The I flag the last instruction polled the lines with, if iHeld.
  bool iPolled = false;
  bool iHeld   = false;
  // An interrupt sequence (or BRK) just ended.
  bool entered = false;
  // The VIC's interrupt output: a source flagged in $d019 and enabled in
  // $d01a. vicIrqAt is when it went up.
  bool vicIrqLine() const { return (vic->vicreg[0x19] & vic->vicreg[0x1a] & 0x0f) != 0; }
  bool     vicIrqWas = false;
  uint32_t vicIrqAt  = 0;
  // A write to $d019 let the line go at vicFellAt. The CPU still takes an
  // interrupt it had seen, if the instruction ends within three cycles of
  // that (VICE's IK_IRQPEND and irq_pending_clk).
  bool     vicFell   = false;
  uint32_t vicFellAt = 0;
  void     nextLineRasterIrq(uint8_t pos);
  // The position in the line where the VIC raises the sprite-sprite
  // collision interrupt, 0xff for none, and 0 to work it out again. Anything
  // that can move it sets 0: a new line, a sprite register, a read of $d01e
  // or a write to $d01a.
  uint8_t  collPos = 0;
  void     collisionIrq(uint8_t pos) __attribute__((noinline, cold));
  inline void collisionIrqTo(uint8_t pos) __attribute__((always_inline)) {
      if (__builtin_expect(pos >= collPos, 0)) {
          collisionIrq(pos);
      }
  }
  // Only when the interrupt is enabled is there anything to work out.
  inline void collisionIrqMoved() __attribute__((always_inline)) {
      collPos = (vic->vicreg[0x1a] & 4) ? 0 : 0xff;
  }
  inline void logDebugInfo() __attribute__((always_inline));
  inline uint8_t getVirtJoyValue(bool port2) __attribute__((always_inline));

public:
  VIC *vic;
  CIA cia1;
  CIA cia2;
  // What the CPU reads back from the SID. The sound is the SID class's.
  SidReadback sidReadback;

  CPUC64() : cia1(true), cia2(false) {}

  // public only for logging / debugging
  uint8_t getA();
  uint8_t getX();
  uint8_t getY();
  uint8_t getSP();
  uint8_t getSR();
  uint16_t getPC();
  // The C64's clock: every cycle so far.
  uint32_t clock() const { return lineStart + numofcycles; }
  // Whether $d000-$dfff shows the I/O chips, for the host build's debug cartridge.
  bool ioVisible() const { return bankDIO; }

  // Puts a cartridge in the expansion port, or takes it out with nullptr.
  // Only while the CPU is halted; the caller resets the C64 afterwards, as
  // plugging one in needs. The cartridge must outlive its time in the port.
  void attachCartridge(Cartridge* cartridge);
  Cartridge* cartridge() const { return cart; }
  // Presses the freeze button of the cartridge in the port. From any task;
  // the emulation takes it at its next rasterline. False, and nothing
  // happens, when there is no cartridge with a button.
  bool pressFreeze();
  // Set by pressFreeze(); run() calls takeFreeze() for it between rasterlines.
  std::atomic<bool> freezePressed{false};
  void takeFreeze() __attribute__((noinline, cold));

  uint32_t numofcyclespersecond;
  std::atomic<uint16_t> adjustcycles;
  std::atomic<uint16_t> measuredcycles;

  // set by class ExternalCmds
  uint8_t joystickmode;
  // C64 port (1 or 2, 0 for none) the emulated keyboard joystick is on, and the
  // port a USB gamepad is on. The two are equal unless two player mode is on.
  // Both are refreshed once per frame by updateJoystickPorts().
  uint8_t kbjoystickmode;
  uint8_t padjoystickmode;
  bool deactivateCIA2;
  bool debug;
  uint16_t debugstartaddr;
  bool debuggingstarted;
  uint64_t presleeptime;

  bool restorenmi;

  // final, so the calls from CPUC64's own code are direct and the fast path
  // inlines into them.
  uint8_t getMem(uint16_t addr) final {
      if (addr > 1) {
          const uint8_t* page = readPage[addr >> 8];
          if (page != nullptr) {
              return page[addr & 0xff];
          }
      }
      return getMemSlow(addr);
  }
  void setMem(uint16_t addr, uint8_t val) override;
  void rmwDummyWrite(uint16_t addr, uint8_t val) override;
  void dummyRead(uint16_t addr, uint8_t offset) override;
  void ackVicIrq(uint8_t val, uint8_t pos);
  uint8_t  vicWriteCycle() const;
  uint16_t vicWriteLine(uint8_t eff) const;
  void     rasterCompareOnWrite(uint8_t eff, uint16_t line, uint8_t old11, uint8_t old12);
  SemaphoreHandle_t getFrameRateMutex() { return frameRateMutex; }

  uint8_t *getSidRegs();

  void cmd6502halt() override;
  // A JAM opcode stops the CPU until a reset, and nothing else: the VIC, the
  // CIAs and the drive run on, and frames keep coming. cpuhalted is a
  // different thing, the pause the menu takes to change memory under the
  // CPU, which stops the whole machine.
  bool jammed = false;
  // Host build only: leave this many frames undrawn in every this many
  // plus one, the way the badge does when it falls behind (--skip).
  uint8_t hostSkip = 0;
  void run() override;

  // Serial bus, and the Kernal routines we stand in for.
  //
  // There is no IEC hardware in this emulator, so instead the Kernal's own
  // serial routines are replaced: each one gets a JAM opcode patched over its
  // first byte, and cmd6502halt() picks the call up from there. The addresses
  // come from the Kernal jump table rather than being hardcoded.
  IecBus iecbus;

  // The real drive, and the bus lines it shares with CIA 2. When the drive is
  // not running these lines simply stay released, which is what an empty bus
  // looks like.
  IecLines  iecLines;
  Drive1541 drive;
  bool      trueDriveEnabled = false;

  // Steps the drive alongside the C64 for one rasterline's worth of cycles.
  void emulateDriveCycles(unsigned int c64Cycles);
  void executeUntilCycle(uint8_t untilCycles);
  enum IecTrap {
    IEC_TRAP_LISTEN = 0,
    IEC_TRAP_TALK,
    IEC_TRAP_SECOND,
    IEC_TRAP_TKSA,
    IEC_TRAP_CIOUT,
    IEC_TRAP_ACPTR,
    IEC_TRAP_UNTLK,
    IEC_TRAP_UNLSN,
    IEC_TRAP_COUNT
  };
  // Turns the real drive on. `romImage` must be Drive1541::ROM_SIZE bytes and
  // outlive the CPU. Returns false when there is no usable ROM.
  bool enableTrueDrive(uint8_t* romImage, DiskImage* image);
  void disableTrueDrive();
  bool trueDriveActive() const { return trueDriveEnabled && drive.ready(); }

  bool installIecTraps();
  void removeIecTraps();
  bool iecTrapsInstalled() const { return iecTrapsActive; }

  void initMemAndRegs();
  void init(uint8_t *ram, uint8_t *charrom, VIC *vic, C64Emu *c64emu);
  void setPC(uint16_t pc);
  void exeSubroutine(uint16_t addr, uint8_t rega, uint8_t regx, uint8_t regy);
  void setKeycodes(uint8_t keycode1, uint8_t keycode2);
  void updateJoystickPorts();

  // Text for the kernal to find in its keyboard buffer, as if typed: PETSCII,
  // so capitals and \r for RETURN. Set from the keyboard task, taken a few
  // characters a frame by feedKeyboard() on the emulation's.
  const char* volatile typeAhead = nullptr;
  void typeText(const char* text) { typeAhead = text; }
  void feedKeyboard();
  // The same, and RUN once the command has run and BASIC is back at READY:
  // LOAD from tape, which may take minutes. A loader that never returns to
  // READY never gets the RUN, and does not need it.
  void typeThenRun(const char* text) {
      runWhenReady = 0;
      typeAhead    = text;
      runWhenReady = 1;
  }

  // The datasette, on CIA 1's FLAG input and the port's bits 4 and 5. The
  // emulation's own task may use it directly; any other asks through
  // tapeRequest(), which run() takes up between rasterlines, and waits for
  // tapeRequestTaken() before asking again. An image given with
  // TAPE_INSERT_PLAY has to stay alive until a TAPE_EJECT has been taken.
  Datasette datasette;
  enum TapeCmd : uint8_t { TAPE_NONE = 0, TAPE_INSERT_PLAY, TAPE_PLAY, TAPE_STOP, TAPE_EJECT, TAPE_REWIND };
  void tapeRequest(TapeCmd cmd, const TapImage* image = nullptr) {
      tapeCmdImage = image;
      tapeCmd.store(cmd, std::memory_order_release);
  }
  bool tapeRequestTaken() const { return tapeCmd.load(std::memory_order_acquire) == TAPE_NONE; }

  // Joystick lines held by a script rather than a hand, active low like
  // the rest: autorun's joy2. Read on port 2 alongside the gamepad.
  volatile uint8_t scriptJoy2 = 0xff;
};

#endif // CPUC64_H
