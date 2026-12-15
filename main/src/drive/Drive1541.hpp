#pragma once
/*
 Copyright (C) 2025 Konsool 64 contributors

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

#include <cstdint>
#include "CPU6502.hpp"
#include "DiskController.hpp"
#include "DiskImage.hpp"
#include "IecLines.hpp"
#include "Via6522.hpp"

// A real 1541: its own 6502, 2K of RAM, the DOS ROM, and the two VIAs.
//
// This is what makes fast loaders work. They never call the Kernal's serial
// routines; they bit-bang the bus and upload their own code into the drive,
// so the only way to run them is to actually have a drive to upload into.
//
// The ROM is not shipped. It is a 16K copyrighted binary, so it is read off
// the SD card at start up and the drive stays disabled when it is missing.
class Drive1541 : public CPU6502 {
   public:
    static const unsigned int RAM_SIZE = 0x0800;  // 2K, mirrored up to $17FF
    static const unsigned int ROM_SIZE = 0x4000;  // 16K at $C000

   private:
    uint8_t  ram[RAM_SIZE];
    uint8_t* rom = nullptr;  // not owned; lives as long as the drive does

    Via6522   via1;  // serial bus
    Via6522   via2;  // disk hardware
    IecLines* lines = nullptr;

    DiskController controller;

    // Stepper phase last seen on VIA 2 port B, to tell which way the head
    // moved when it changes.
    uint8_t lastStepperPhase = 0;

    // Cycles counted towards the next BYTE READY pulse from the head.
    unsigned int byteReadyCycles = 0;
    // Whether the DOS took the last byte off the head. Reading port A moves
    // the head on by itself, so the byte clock only turns the disk when the
    // byte went unread.
    bool         headReadThisByte = false;
    // Whether VIA 2 has the spindle motor running: port B bit 2, as an
    // output. Kept here rather than worked out from the port after every
    // instruction; writeVia2() and reset() are the only places it changes.
    bool         motorOn          = false;
    // The byte last taken off the head. It stays on port A until the next
    // BYTE READY, so reading twice inside one byte time reads it twice.
    uint8_t      headByte         = 0;

    bool romLoaded = false;

    // An idle drive spends nearly all its time in a loop of a few
    // instructions that only polls: "BIT $1800 / BPL" waiting for ATN, or the
    // DOS's loop that checks the bus and the job timer. Each time round reads
    // the same values and writes nothing new, so it does exactly the same
    // thing until something outside the drive changes, and the time it owes
    // can be paid by moving the clock on by whole trips round it rather than
    // by running them.
    //
    // A taken jump a short way back starts a probe of one trip round from its
    // target. The loop counts as a spin when that trip came back to the
    // target with the same registers and flags, read nothing but RAM, ROM and
    // the three VIA registers that do not change between rasterlines ($1800,
    // $180D, $1C0D), and wrote nothing that was not already there. It stays
    // one until the drive leaves it or does anything else, the C64 moves a
    // bus line (spinBreak()), or the VIA timers raise a flag at a line end.
    //
    // The probe keeps the registers as they were before each instruction of
    // the trip, and how far into the trip that was, so the drive can be put
    // straight onto the instruction it would have reached, part way round
    // as well as after whole trips.
    //
    // With the motor turning and the SO gate open, a byte passing under the
    // head sets the overflow flag from outside the instruction stream, so V
    // is not the same from one trip to the next. Such a loop is still a spin
    // if nothing in it reads V and something in it sets V without looking at
    // the old one (BIT or CLV): V then leaves the comparisons, and the skip
    // works it out from the last of those writers and the bytes after it.
    enum : uint8_t { SPIN_NONE, SPIN_PROBE, SPIN_VALID };
    static const unsigned int SPIN_MAX = 16;  // instructions in a trip
    struct SpinPoint {
        uint16_t pc;
        uint8_t  a, x, y, sp, sr, flags;
        uint8_t  at;      // cycles from the top of the trip
        uint8_t  op;      // the opcode run there
        bool     vAfter;  // V straight after it, before any byte came round
    };
    uint8_t   spinState    = SPIN_NONE;
    uint8_t   spinSteps    = 0;  // instructions in the trip
    uint8_t   spinCooldown = 0;  // jumps back to let pass after a failed probe
    uint8_t   spinFlagMask = 0xff;  // the flags a trip must bring back; V is left out with the gate open
    uint16_t  spinTop      = 0;  // where the trip starts and ends
    uint16_t  spinHigh     = 0;  // the last instruction in it
    unsigned int spinCycles = 0;  // the probe's trip so far, then its length
    uint8_t   spinIfr1 = 0, spinIfr2 = 0;
    SpinPoint spinPoints[SPIN_MAX];

    uint8_t spinFlagBits() const
    {
        return static_cast<uint8_t>(cflag | (zflag << 1) | (iflag << 2) | (dflag << 3) | (bflag << 4) |
                                    (vflag << 6) | (nflag << 7));
    }
    // BIT and CLV set V whatever it was before.
    static bool spinSetsV(uint8_t op)
    {
        return (op == 0x24) || (op == 0x2c) || (op == 0xb8);
    }
    // Everything else that reads V or sets it: BRK, PHP, PLP, RTI, BVC, BVS,
    // and the ADC, SBC, RRA, ISB and ARR columns.
    static bool spinTouchesV(uint8_t op)
    {
        if ((op & 0x61) == 0x61) return true;
        return (op == 0x00) || (op == 0x08) || (op == 0x28) || (op == 0x40) || (op == 0x50) || (op == 0x70);
    }
    bool spinVSafe() const;
    void spinSave(SpinPoint& point) const
    {
        point.pc    = pc;
        point.a     = a;
        point.x     = x;
        point.y     = y;
        point.sp    = sp;
        point.sr    = sr;
        point.flags = spinFlagBits();
    }
    bool spinSame(const SpinPoint& point) const
    {
        return (pc == point.pc) && (a == point.a) && (x == point.x) && (y == point.y) && (sp == point.sp) &&
               (sr == point.sr) && (((spinFlagBits() ^ point.flags) & spinFlagMask) == 0);
    }
    // A probe that has failed, or a spin that something has disturbed.
    void spinImpure()
    {
        if (spinState == SPIN_PROBE) spinCooldown = 32;
        spinState = SPIN_NONE;
    }
    void spinBegin();
    void spinTrack(unsigned int used);
    int  spinSkip(int owed);

    void updateIecOutputs();
    void updateStepper(uint8_t portB);
    // Runs the head's byte clock and pulses BYTE READY when a byte is due.
    // It runs after every drive instruction and a byte is due only every
    // 26 to 32 cycles, so the common case is kept inline here.
    void countByteReady(unsigned int cycles)
    {
        // The swap runs on wall clock, not on the head, so it keeps going
        // whether or not there is a disk to turn.
        controller.countChange(cycles);

        // Nothing turns under the head unless there is a disk and the motor
        // is on.
        if (!motorOn || !controller.hasDisk()) return;

        byteReadyCycles += cycles;
        if (byteReadyCycles >= controller.cyclesPerByte()) byteReady();
    }
    // The bytes that came round in countByteReady().
    void byteReady();

    // The opcode at `addr`. The drive runs from ROM or RAM nearly all the
    // time, so those two are read here directly, without the virtual call.
    uint8_t fetchOpcode(uint16_t addr)
    {
        if (addr >= 0xc000) return rom[addr - 0xc000];  // romLoaded, so rom is set
        if (addr < 0x1800) return ram[addr & (RAM_SIZE - 1)];
        return Drive1541::getMem(addr);
    }

    uint8_t readVia1(uint8_t reg);
    // The drive's own clock, in cycles it has run: `clk` up to the end of the
    // last instruction, `opStart` where the one running began. The timers
    // have been counted up to `viaClk`, and are due up to `dueClk` by the
    // last line end. Wrapping does no harm, only differences are used.
    uint32_t clk = 0, opStart = 0, viaClk = 0, dueClk = 0;
    // The drive cycle at which a timer next raises a flag. Each instruction
    // brings the timers up to date once it is reached, so an interrupt comes
    // on time and not at the next line end.
    uint32_t flagClk = 0;
    // Brings both VIAs' timers up to drive cycle `t`, if they are behind it.
    void syncTimersTo(uint32_t t);
    void updateFlagClk()
    {
        uint32_t next = via1.cyclesToFlag();
        uint32_t two  = via2.cyclesToFlag();
        if (two < next) next = two;
        flagClk = viaClk + ((next > 0x40000000u) ? 0x40000000u : next);
    }
    // Before a timer register is read or written: up to the cycle of the
    // access, the last of the instruction's.
    void syncTimers()
    {
        syncTimersTo(opStart + baseCycles(curopcode) - 1);
    }
    // The timer registers; the ACR, which starts and stops timer 2 and sets
    // how timer 1 runs; and the flags the timers raise.
    static bool isTimerReg(uint8_t reg)
    {
        reg &= 0x0f;
        return ((reg >= Via6522::REG_T1CL) && (reg <= Via6522::REG_T2CH)) || (reg == Via6522::REG_ACR) ||
               (reg == Via6522::REG_IFR);
    }
    uint8_t readVia2(uint8_t reg);
    void    writeVia1(uint8_t reg, uint8_t value);
    void    writeVia2(uint8_t reg, uint8_t value);

   public:
    Drive1541();
    ~Drive1541()
    {
    }

    // True when the drive has a ROM and can actually run.
    bool ready() const
    {
        return romLoaded;
    }

    // Points the drive at a ROM image already in memory. The buffer must
    // outlive the drive and be ROM_SIZE bytes.
    void setRom(uint8_t* romImage);

    void setLines(IecLines* busLines)
    {
        lines = busLines;
    }
    // Puts a different disk in with the drive still running, so a loader that
    // has uploaded its own code into the drive survives it.
    void swapDisk(DiskImage* image)
    {
        spinBreak();
        controller.swapDisk(image);
    }

    void setDisk(DiskImage* image)
    {
        spinBreak();
        controller.setDisk(image);
    }
    DiskController& disk()
    {
        return controller;
    }

    void reset();

    // Runs timers even while the drive is parked, so a pending interrupt
    // still arrives on time. Called at each line end with the cycles the
    // drive was due in it; what an access in the line counted already
    // (syncTimers()) is not counted again.
    void countTimers(unsigned int cycles);

    // Executes instructions until `cycles` is used up. Returns the number of
    // cycles actually consumed, which can overshoot by an instruction.
    unsigned int emulateCycles(unsigned int cycles);

    // Which track the head is over, for tests and probes.
    unsigned int trackForProbe() const
    {
        return controller.currentTrack();
    }

    unsigned int headPosForProbe() const
    {
        return controller.headPosition();
    }

    // Executes exactly one instruction and returns the cycles it took, so the
    // caller can interleave it against the C64.
    unsigned int stepInstruction();

    // Whether the drive is in a spin (see spinState), and so would only go
    // round it if it were run now. The time it owes can then be left to pile
    // up until something looks at the drive.
    bool spinning() const
    {
        return spinState == SPIN_VALID;
    }

    // Something outside the drive changed what a spin reads.
    void spinBreak()
    {
        spinState = SPIN_NONE;
    }

    // Runs instructions while `debt` is above zero and returns what is left,
    // zero or below: the same instructions, ending in the same place, as
    // calling stepInstruction() until then. A spin is not run but counted.
    int catchUp(int debt)
    {
        while (debt > 0) {
            if (spinState == SPIN_VALID) {
                debt = spinSkip(debt);
                if (debt <= 0) break;
            }
            debt -= static_cast<int>(stepInstruction());
        }
        return debt;
    }

    // What stepInstruction() will take next, short of a page crossing or a
    // taken branch: enough to tell whether the instruction ends by a given
    // cycle, and with it the write a store makes on its last one.
    unsigned int nextLength()
    {
        if (!romLoaded) return 1;
        if (!iflag && (via1.irqAsserted() || via2.irqAsserted())) return 7 + 2;
        return baseCycles(fetchOpcode(pc));
    }

    // Recomputes what the drive is pulling low. Needed when ATN moves, since
    // the acknowledge gate depends on it without the drive CPU running.
    void refreshIecOutputs();

    // CPU6502 hooks.
    void    run() override;
    uint8_t getMem(uint16_t addr) override;
    void    setMem(uint16_t addr, uint8_t val) override;
};
