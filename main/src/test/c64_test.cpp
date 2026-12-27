/*
 Copyright (C) 2026 Konsool 64 contributors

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

// The C64 side of the VIC's registers: what a read returns, and when a write
// raises the raster interrupt. These live in CPUC64, between the CPU and the
// VIC, so neither cpu_test nor vic_test sees them.
//
// Each of them was found by Edge of Disgrace, and each shows only as a broken
// demo part, so the screenshot gate is all that guarded them before. The
// machine here has no ROMs and runs no frame: a test puts the raster on a
// line, puts the CPU at a cycle of it, runs one or two instructions and reads
// the VIC's state back.

#include <cstdint>
#include <initializer_list>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "CPUC64.hpp"
#include "Cartridge.hpp"
#include "images/CrtImage.hpp"
#include "HostC64Emu.hpp"
#include "VIC.hpp"
#include "sid/sid.hpp"

uint32_t hostRandomState = 0x12345678u;

// CPUC64 reads the reset vector from the kernal at init, and nothing here runs
// ROM code, so zeros do.
static unsigned char kernal[8192];
static unsigned char basic[8192];
static unsigned char charset[4096];
unsigned char*       kernal_rom  = kernal;
unsigned char*       basic_rom   = basic;
unsigned char*       charset_rom = charset;

static uint8_t ram[65536];
static CPUC64  cpu;
static VIC     vic;
static SID     sid;
static C64Emu  emu;

static int checks   = 0;
static int failures = 0;

#define CHECK(cond, ...)                                  \
    do {                                                  \
        checks++;                                         \
        if (!(cond)) {                                    \
            failures++;                                   \
            printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
            printf(__VA_ARGS__);                          \
            printf("\n");                                 \
        }                                                 \
    } while (0)

static const uint16_t PROG = 0x1000;

// The raster on `line`, the compare latched on `latch`, no bad lines and no
// sprites, so the CPU is never stopped, and no interrupt flagged.
static void setLine(uint16_t line, uint16_t latch)
{
    vic.rasterline    = line;
    vic.latchd012     = latch & 0xff;
    vic.latchd011     = (latch >= 256) ? 0x8b : 0x0b;
    vic.vicreg[0x11]  = vic.latchd011;
    vic.vicreg[0x15]  = 0;
    vic.vicreg[0x19]  = 0;
    vic.vicreg[0x1a]  = 0x01;
}

// Runs the code at PROG from `cycle` of the line (0 for the VIC's cycle 1)
// until `count` instructions are done. The I flag is set, so the interrupt is
// only flagged in $d019, never taken.
static void runFrom(uint8_t cycle, int count)
{
    cpu.setPC(PROG);
    cpu.numofcycles = cycle;
    for (int i = 0; i < count; i++) {
        cpu.executeUntilCycle(cpu.numofcycles + 1);
    }
}

static bool rasterFlagged()
{
    return (vic.vicreg[0x19] & 0x01) != 0;
}

// Bits the VIC does not have read back as ones. EoD does ASL $D016 and then
// ADC without a CLC, so its plasma's phase depends on bit 7 of $d016 reading
// as 1, and with it whether its interrupt overruns and its loader hangs.
static void testUnusedBitsReadAsOne()
{
    printf("unused VIC bits read back as 1\n");
    static const struct {
        uint8_t reg;
        uint8_t ones;
    } regs[] = {
        {0x16, 0xc0}, {0x18, 0x01}, {0x19, 0x70}, {0x1a, 0xf0}, {0x20, 0xf0},
        {0x21, 0xf0}, {0x27, 0xf0}, {0x2e, 0xf0}, {0x2f, 0xff}, {0x3f, 0xff},
    };
    for (const auto& r : regs) {
        vic.vicreg[r.reg] = 0;
        uint8_t got       = cpu.getMem(0xd000 + r.reg);
        CHECK(got == r.ones, "$d0%02x holding 0 reads $%02x, want $%02x", r.reg, got, r.ones);
    }
    // The bits it does have still read back as written.
    vic.vicreg[0x16] = 0x1f;
    CHECK(cpu.getMem(0xd016) == 0xdf, "$d016 holding $1f reads $%02x, want $df", cpu.getMem(0xd016));
    vic.vicreg[0x16] = 0x08;
}

// The VIC compares the raster with $d012 in every cycle, so a write that makes
// the two match raises the interrupt there and then. EoD's IGN transition sets
// $d012 to the line it is on from an NMI, and lost every other frame without
// this.
static void testCompareOnWrite()
{
    printf("a $d012 write that makes the compare match raises the interrupt\n");
    // LDA #$40 / STA $D012
    const uint8_t prog[] = {0xa9, 0x40, 0x8d, 0x12, 0xd0};

    memcpy(ram + PROG, prog, sizeof(prog));
    setLine(0x40, 0x00);
    runFrom(10, 2);
    CHECK(rasterFlagged(), "writing $40 to $d012 in line $40 did not flag the interrupt");

    // The line after: no match yet, so nothing until the VIC gets there.
    ram[PROG + 1] = 0x41;
    setLine(0x40, 0x00);
    runFrom(10, 2);
    CHECK(!rasterFlagged(), "writing $41 to $d012 in line $40 flagged the interrupt");

    // Already matching: it fires on the change to a match, not on every write.
    ram[PROG + 1] = 0x40;
    setLine(0x40, 0x40);
    runFrom(10, 2);
    CHECK(!rasterFlagged(), "rewriting a $d012 that already matched flagged the interrupt again");

    // Bit 8 of the compare is in $d011.
    // In line $12c, comparing with $2c, a write that sets it makes a match.
    setLine(0x12c, 0x2c);
    // LDA #$8b / STA $D011
    const uint8_t prog11[] = {0xa9, 0x8b, 0x8d, 0x11, 0xd0};
    memcpy(ram + PROG, prog11, sizeof(prog11));
    runFrom(10, 2);
    CHECK(rasterFlagged(), "setting bit 8 of the compare in line $12c did not flag the interrupt");
}

// INC $D012 is how a stable raster arms its second interrupt. It reads the
// raster line and writes it straight back before writing the result, and that
// first write is a write like any other. When the INC runs into the next line
// it reads that line, so the first write matches and the interrupt comes in
// the line it is meant to. EoD's floor part left its border green without it.
static void testRmwFirstWrite()
{
    printf("INC $D012 into the next line flags it with its first write\n");
    // INC $D012
    const uint8_t prog[] = {0xee, 0x12, 0xd0};
    memcpy(ram + PROG, prog, sizeof(prog));

    // From cycle 61 the read lands in cycle 64, the next line's first: it
    // reads $8e, writes $8e back (a match) and then $8f.
    setLine(0x8d, 0x8d);
    vic.vicreg[0x19] = 0;
    runFrom(60, 1);
    CHECK(rasterFlagged(), "INC $D012 run from line $8d into $8e did not flag line $8e");
    CHECK(vic.latchd012 == 0x8f, "INC $D012 left $d012 at $%02x, want $8f", vic.latchd012);

    // Inside one line it writes back the line it is in, which already matched
    // in the usual case, the IRQ having come for this very line. Nothing new.
    setLine(0x8d, 0x8d);
    runFrom(10, 1);
    CHECK(!rasterFlagged(), "INC $D012 inside the line that already matched flagged it again");
    CHECK(vic.latchd012 == 0x8e, "INC $D012 left $d012 at $%02x, want $8e", vic.latchd012);
}

// The compare fires on the change from no match to a match, judged cycle by
// cycle. Writing $d012 the number of the next line exactly in that line's
// first cycle, while the old value matched the line before, leaves no cycle
// without a match, and nothing fires. VICE's rasterirq_hold holds the
// interrupt off line after line so. A cycle later it fires.
static void testCompareHold()
{
    printf("writing the new line into $d012 in its first cycle holds the interrupt off\n");
    // LDA #$41 / STA $D012: run from cycle 57 (VIC cycle 58), the STA writes
    // in cycle 63 and the VIC sees it from the next line's first.
    const uint8_t prog[] = {0xa9, 0x41, 0x8d, 0x12, 0xd0};
    memcpy(ram + PROG, prog, sizeof(prog));
    // The write decides line $41's first cycle; the VIC's own check at the
    // start of the line must not fire it after all.
    setLine(0x40, 0x40);
    vic.compareDone = false;
    runFrom(57, 2);
    vic.nextRasterline();
    CHECK(vic.rasterline == 0x41, "the VIC went to line $%x, want $41", vic.rasterline);
    CHECK(!rasterFlagged(), "$d012 written $41 in line $41's first cycle, after $40 matched, flagged it");

    setLine(0x40, 0x40);
    vic.compareDone = false;
    runFrom(58, 2);
    CHECK(rasterFlagged(), "$d012 written $41 in line $41's second cycle did not flag it");
    vic.compareDone = false;
}

// A write to $d019 acknowledges the interrupts whose bits are one and leaves
// the others. It used to clear all of them. INC $D019 and LSR $D019, the
// usual acknowledge, do it with their first write, which writes back the
// flags as read: the second write has bit 0 clear after LSR.
static void testAckD019()
{
    printf("$d019 acknowledges only the bits written as one\n");
    // LDA #$01 / STA $D019
    const uint8_t prog[] = {0xa9, 0x01, 0x8d, 0x19, 0xd0};
    memcpy(ram + PROG, prog, sizeof(prog));
    setLine(0x40, 0x00);
    vic.vicreg[0x1a] = 0x05;
    vic.vicreg[0x19] = 0x85;  // raster and sprite-sprite
    runFrom(10, 2);
    CHECK(vic.vicreg[0x19] == 0x84, "after writing 1, $d019 holds $%02x, want $84", vic.vicreg[0x19]);

    ram[PROG + 1] = 0x00;
    vic.vicreg[0x19] = 0x81;
    runFrom(10, 2);
    CHECK(vic.vicreg[0x19] == 0x81, "writing 0 changed $d019 to $%02x", vic.vicreg[0x19]);

    // LSR $D019 reads $f1, writes it back, then writes $78.
    const uint8_t lsr[] = {0x4e, 0x19, 0xd0};
    memcpy(ram + PROG, lsr, sizeof(lsr));
    vic.vicreg[0x19] = 0x81;
    runFrom(10, 1);
    CHECK(vic.vicreg[0x19] == 0x00, "LSR $D019 left $d019 at $%02x, want $00", vic.vicreg[0x19]);
}

// A JAM stops the CPU and nothing else. It used to set cpuhalted, the pause
// the menu takes, which stops the whole machine: the frame never ended, the
// screen froze, and the host build hung until killed.
static void testJamStopsOnlyTheCpu()
{
    printf("a JAM stops the CPU until a reset, and the machine runs on\n");
    // NOP / JAM / NOP
    const uint8_t prog[] = {0xea, 0x02, 0xea};
    memcpy(ram + PROG, prog, sizeof(prog));
    setLine(0x40, 0x00);
    cpu.setPC(PROG);
    cpu.numofcycles = 0;
    cpu.executeUntilCycle(63);
    CHECK(cpu.jammed, "the JAM did not stop the CPU");
    CHECK(!cpu.cpuhalted, "the JAM paused the whole machine");
    CHECK(cpu.getPC() == PROG + 2, "the CPU went on past the JAM to $%04x", cpu.getPC());
    CHECK(cpu.numofcycles < 63, "the jammed CPU still spent the line");
    cpu.setPC(PROG);
    CHECK(!cpu.jammed, "setting the PC did not clear the JAM");
}

// The 6510's own port, $00 and $01. The old code had no direction register:
// $00 was RAM and $01 read back what was written. So the kernal's $e7 read
// back with the cassette sense, bit 4, low, as though PLAY were held down.
static void testCpuPort()
{
    printf("the 6510 port: direction, pull-ups, and bits that hold a charge\n");
    cpu.setMem(0x0000, 0x2f);
    cpu.setMem(0x0001, 0xe7);
    CHECK(cpu.getMem(0x0000) == 0x2f, "$00 reads $%02x, want $2f", cpu.getMem(0x0000));
    // Bit 4 is an input with a pull-up, bit 5 an output driven high, bits 6
    // and 7 inputs that were never driven.
    CHECK(cpu.getMem(0x0001) == 0x37, "$01 after the kernal's $e7 reads $%02x, want $37", cpu.getMem(0x0001));

    // As an input, bit 5, the cassette motor, is pulled low.
    cpu.setMem(0x0000, 0x0f);
    CHECK((cpu.getMem(0x0001) & 0x30) == 0x10, "$01 with bits 4 and 5 input reads $%02x", cpu.getMem(0x0001));

    // The banking takes the lines, pull-ups included: $34 is all RAM, but with
    // bits 0 to 2 made inputs they read 1, and I/O is back.
    cpu.setMem(0x0000, 0x2f);
    cpu.setMem(0x0001, 0x34);
    CHECK(!cpu.ioVisible(), "$01=$34 left I/O visible");
    cpu.setMem(0x0000, 0x28);
    CHECK(cpu.ioVisible(), "bits 0-2 made inputs did not bring the pull-ups' I/O back");

    // Bits 6 and 7 driven high, then made inputs, still read high for a while.
    cpu.setMem(0x0000, 0xef);
    cpu.setMem(0x0001, 0xf7);
    cpu.setMem(0x0000, 0x2f);
    CHECK((cpu.getMem(0x0001) & 0xc0) == 0xc0, "bits 6 and 7 lost their charge at once: $%02x",
          cpu.getMem(0x0001));

    // Back to the kernal's setting, for the tests after this one.
    cpu.setMem(0x0000, 0x2f);
    cpu.setMem(0x0001, 0x37);
}

// A write to $00 or $01 still writes the RAM under the port, but with the
// byte the VIC left on the bus, not the value: in the idle part of a line
// that is its fetch from $3fff. general/ram0001 in the testprogs checks this.
static void testPortWritesBusToRam()
{
    printf("a write to the 6510 port puts the VIC's bus byte in the RAM under it\n");
    bool display = vic.displaystate;
    setLine(0, 0x100);
    vic.displaystate = false;
    ram[0x3fff]      = 0x5a;
    ram[0x0000]      = 0x00;
    ram[0x0001]      = 0x00;
    // LDA #$2f / STA $00 / LDA #$37 / STA $01
    const uint8_t prog[] = {0xa9, 0x2f, 0x85, 0x00, 0xa9, 0x37, 0x85, 0x01};
    memcpy(&ram[PROG], prog, sizeof(prog));
    runFrom(20, 4);
    CHECK(ram[0x0000] == 0x5a, "RAM at $00 holds $%02x, want the bus byte $5a", ram[0x0000]);
    CHECK(ram[0x0001] == 0x5a, "RAM at $01 holds $%02x, want the bus byte $5a", ram[0x0001]);
    CHECK(cpu.getMem(0x0000) == 0x2f, "$00 reads $%02x, want the port's $2f", cpu.getMem(0x0000));
    CHECK((cpu.getMem(0x0001) & 0x3f) == 0x37, "$01 reads $%02x, want the port's $37", cpu.getMem(0x0001));
    vic.displaystate = display;
}

// The time of day clock counts the mains, in emulated cycles. It used to be
// ticked by a timer on the badge's other core, and on the host not at all.
static void testTimeOfDay()
{
    printf("the CIA's time of day clock counts the mains, 50 Hz\n");
    CIA      c(true);
    uint32_t now = 1000;
    c.runTo(now);
    c.ciaReg[0x0e] = 0x80;  // 50 Hz
    // 11:59:59.8 PM, hours first (which stops it), tenths last (which starts it).
    c.setCommonCIAReg(0x0b, 0x91);
    c.setCommonCIAReg(0x0a, 0x59);
    c.setCommonCIAReg(0x09, 0x59);
    c.setCommonCIAReg(0x08, 0x08);
    // An alarm at 12:00:00.0 AM.
    c.ciaReg[0x0f] = 0x80;
    c.setCommonCIAReg(0x0b, 0x12);
    c.setCommonCIAReg(0x0a, 0x00);
    c.setCommonCIAReg(0x09, 0x00);
    c.setCommonCIAReg(0x08, 0x00);
    c.ciaReg[0x0f] = 0x00;

    // A tenth of a second is five mains ticks; a little over a second later
    // the clock has gone round midnight. (The fiftieth tick falls exactly a
    // second on, and runTo() counts the cycles before `now`.)
    now += 985248 + 100;
    c.runTo(now);
    uint8_t h = c.getCommonCIAReg(0x0b);
    uint8_t m = c.getCommonCIAReg(0x0a);
    uint8_t s = c.getCommonCIAReg(0x09);
    uint8_t t = c.getCommonCIAReg(0x08);
    CHECK((h == 0x12) && (m == 0x00) && (s == 0x00) && (t == 0x08),
          "a second after 11:59:59.8 PM the clock reads %02x:%02x:%02x.%x, want 12:00:00.8 AM", h, m, s, t);
    CHECK(c.getCommonCIAReg(0x0d) & 0x04, "the alarm at midnight did not set ICR bit 2");

    // Reading the hours freezes what is read until the tenths are read.
    c.getCommonCIAReg(0x0b);
    now += 985248 / 2;
    c.runTo(now);
    CHECK(c.getCommonCIAReg(0x08) == 0x08, "the tenths moved while the hours held them");
    CHECK(c.getCommonCIAReg(0x08) == 0x03, "after the hold the tenths read $%02x, want 3",
          c.getCommonCIAReg(0x08));
}

// The serial port in output mode shifts a bit out every two timer A
// underflows and flags the byte in ICR bit 3 after the sixteenth. A byte
// written while one is going out waits in SDR and follows it with no gap.
// The cycles are the ones VICE's CIA/shiftregister/cia-sdr-icr tests pass
// with, which were checked on real chips.
static void testShiftRegister()
{
    printf("the CIA's serial port shifts a byte out in sixteen underflows\n");
    for (uint16_t latch : {3, 7, 0x7f}) {
        CIA      c(true);
        uint32_t now = 1000;
        c.runTo(now);
        c.setCommonCIAReg(0x04, latch & 0xff);
        c.setCommonCIAReg(0x05, latch >> 8);
        c.setCommonCIAReg(0x0e, 0x51);  // start, force load, output
        uint32_t start = now;
        // One STY later, as cia-sdr-icr does, which puts the load right
        // next to the first underflow with a latch of 3.
        now += 4;
        c.runTo(now);
        c.setCommonCIAReg(0x0c, 0x55);
        now += 4;  // a second STA
        c.runTo(now);
        c.setCommonCIAReg(0x0c, 0xaa);

        uint32_t flagged[2] = {0, 0};
        int      flags      = 0;
        while ((flags < 2) && (now - start < 40000)) {
            c.runTo(++now);
            if (c.getCommonCIAReg(0x0d) & 0x08) {
                flagged[flags++] = now - start;
            }
        }
        uint32_t period = latch + 1;
        CHECK(flagged[0] == 15 * period + 6, "latch %u: the first byte was flagged after %u cycles, want %u",
              latch, flagged[0], 15 * period + 6);
        CHECK(flagged[1] == flagged[0] + 16 * period,
              "latch %u: the second byte was flagged %u cycles after the first, want %u", latch,
              flagged[1] - flagged[0], 16 * period);
    }

    // In input mode nothing drives CNT on a C64, so nothing comes in.
    CIA      c(true);
    uint32_t now = 1000;
    c.runTo(now);
    c.setCommonCIAReg(0x04, 3);
    c.setCommonCIAReg(0x05, 0);
    c.setCommonCIAReg(0x0e, 0x11);
    c.setCommonCIAReg(0x0c, 0x55);
    bool any = false;
    for (int i = 0; i < 200; i++) {
        c.runTo(++now);
        any = any || (c.getCommonCIAReg(0x0d) & 0x08);
    }
    CHECK(!any, "the serial port flagged a byte in input mode");
}

// A timer with a latch of 0 underflows every cycle, so its PB6 toggle flips
// every cycle. Mojo leaves CIA 1 timer A running so, with the interrupt
// already pending, and the skip has to count across it as a tick would.
static void testTimerLatchZero()
{
    printf("a CIA timer with a latch of 0 toggles PB6 every cycle\n");
    for (uint32_t step : {1u, 2u, 3u, 7u, 64u, 1001u, 20000u}) {
        CIA      c(true);
        uint32_t now = 1000;
        c.runTo(now);
        c.setCommonCIAReg(0x04, 0);
        c.setCommonCIAReg(0x05, 0);
        c.setCommonCIAReg(0x0d, 0x81);  // timer A interrupts
        c.setCommonCIAReg(0x0e, 0x17);  // start, force load, PB6 toggles
        now += 20;
        c.runTo(now);
        uint8_t  first = c.timerOnPB(0) & 0x40;
        uint32_t from  = now;
        bool     ok    = true;
        for (int i = 0; ok && (i < 40); i++) {
            now += step;
            c.runTo(now);
            uint8_t want = ((now - from) & 1) ? (first ^ 0x40) : first;
            ok = ((c.timerOnPB(0) & 0x40) == want) && c.activeBy(now);
        }
        CHECK(ok, "steps of %u: PB6 or the interrupt line went wrong at cycle %u", step, now - from);
        CHECK(c.getCommonCIAReg(0x04) == 0, "steps of %u: the timer reads $%02x, want 0", step,
              c.getCommonCIAReg(0x04));
    }
}

// An indexed read whose index carries into the high byte spends a cycle
// fixing the address, and reads in the cycle after. SID/env_test reads ENV3
// with LDA $D41C-255,Y to wait one cycle more, and was a cycle out.
static void testIndexedReadCrossingPage()
{
    printf("an indexed read that crosses a page reads a cycle later\n");
    cpu.setMem(0x0001, 0x37);
    // Timer A counting down from $ffff, a step a cycle.
    cpu.setMem(0xdc04, 0xff);
    cpu.setMem(0xdc05, 0xff);
    cpu.setMem(0xdc0e, 0x11);
    setLine(0x10, 0x00);
    // LDX #$05; LDA $DC04; LDY $DBFF,X (crosses into $dc); LDY $DC00,X (does not)
    const uint8_t prog[] = {0xa2, 0x05, 0xad, 0x04, 0xdc, 0xbc, 0xff, 0xdb};
    memcpy(ram + PROG, prog, sizeof(prog));
    runFrom(10, 3);
    uint8_t apart = static_cast<uint8_t>(cpu.getA() - cpu.getY());
    CHECK(apart == 5, "LDA $DC04 then LDY $DBFF,X read the timer %u cycles apart, want 5", apart);

    const uint8_t same[] = {0xa2, 0x04, 0xad, 0x04, 0xdc, 0xbc, 0x00, 0xdc};
    memcpy(ram + PROG, same, sizeof(same));
    runFrom(30, 3);  // later in the line: the CIA's clock only goes forward
    apart = static_cast<uint8_t>(cpu.getA() - cpu.getY());
    CHECK(apart == 4, "LDA $DC04 then LDY $DC00,X read the timer %u cycles apart, want 4", apart);
    cpu.setMem(0xdc0e, 0x00);
}

// Runs `prog` from PROG with ROM and I/O banked in, the IRQ vector pointing
// at $2000 and the NMI vector at $3000. Both handlers store S in $10 and $11
// and jam. Returns the clock at the start.
static uint32_t startInterruptProg(const uint8_t* prog, size_t len)
{
    cpu.setMem(0x0000, 0x2f);
    cpu.setMem(0x0001, 0x37);
    kernal[0x1ffa] = 0x00;
    kernal[0x1ffb] = 0x30;
    kernal[0x1ffe] = 0x00;
    kernal[0x1fff] = 0x20;
    const uint8_t irq[] = {0xba, 0x86, 0x10, 0x02};  // TSX / STX $10 / JAM
    const uint8_t nmi[] = {0xba, 0x86, 0x11, 0x02};  // TSX / STX $11 / JAM
    memcpy(ram + 0x2000, irq, sizeof(irq));
    memcpy(ram + 0x3000, nmi, sizeof(nmi));
    memcpy(ram + PROG, prog, len);
    ram[0x10] = 0;
    ram[0x11] = 0;
    setLine(0x40, 0x00);
    cpu.setPC(PROG);
    cpu.numofcycles = 0;
    return cpu.clock();
}

// The return address an interrupt pushed, from the S its handler saved.
static uint16_t pushedPC(uint8_t s)
{
    return ram[0x0100 + static_cast<uint8_t>(s + 2)] | (ram[0x0100 + static_cast<uint8_t>(s + 3)] << 8);
}

static void raiseIrq(CIA& c, uint32_t at)
{
    c.irqLine = true;
    c.edge    = true;
    c.riseAt  = at;
}

static void dropIrq(CIA& c)
{
    c.irqLine = false;
    c.edge    = false;
}

static void testBranchHoldsInterrupt()
{
    printf("a taken branch inside its page holds an IRQ that came in its last cycles\n");
    // LDA #1 / CLI / BPL +0 / NOP / NOP / JAM. The branch runs in cycles 4 to 6.
    const uint8_t prog[] = {0xa9, 0x01, 0x58, 0x10, 0x00, 0xea, 0xea, 0x02};
    for (int at = 4; at <= 5; at++) {
        uint32_t base = startInterruptProg(prog, sizeof(prog));
        raiseIrq(cpu.cia1, base + at);
        cpu.executeUntilCycle(40);
        dropIrq(cpu.cia1);
        uint16_t want = (at == 4) ? PROG + 5 : PROG + 6;
        CHECK(ram[0x10] != 0, "an IRQ from cycle %d was not taken", at);
        CHECK(pushedPC(ram[0x10]) == want, "an IRQ from cycle %d came back to $%04x, want $%04x", at,
              pushedPC(ram[0x10]), want);
    }
}

// The CPU polls in the second to last cycle of LDA $DC0D and reads in the
// last: an interrupt up by the poll is taken even though the read lets the
// line go, and the handler finds ICR empty. VICE's cia-timer-oldcias.
static void testReadAcknowledgeAfterPoll()
{
    printf("LDA $DC0D is interrupted by the interrupt it acknowledges\n");
    // CLI / NOP / LDA $DC0D / NOP / JAM. The LDA polls in cycle 6, reads in 7.
    const uint8_t prog[] = {0x58, 0xea, 0xad, 0x0d, 0xdc, 0xea, 0x02};
    for (int at = 5; at <= 7; at++) {
        cpu.cia1.init(true);
        uint32_t base = startInterruptProg(prog, sizeof(prog));
        cpu.cia1.runTo(base);
        cpu.cia1.icr     = 0x81;
        cpu.cia1.intMask = 0x01;
        raiseIrq(cpu.cia1, base + at);
        cpu.executeUntilCycle(40);
        bool taken = ram[0x10] != 0;
        CHECK(cpu.getA() == 0x81, "LDA $DC0D read $%02x, want $81", cpu.getA());
        if (at <= 6) {
            CHECK(taken && (pushedPC(ram[0x10]) == PROG + 5),
                  "an IRQ up by the poll in cycle %d was not taken after the LDA", at);
        } else {
            CHECK(!taken, "an IRQ up only in the cycle of the read was taken");
        }
        dropIrq(cpu.cia1);
    }
    cpu.cia1.init(true);
}

// An indexed store reads its address before it writes, and a read with a
// page crossing reads the address before the carry: Bounty Bob acknowledges
// CIA 1 with STA $DC0D,X holding 0, so only the read does it.
static void testDummyReadAcknowledges()
{
    printf("the dummy read of an indexed access acknowledges ICR\n");
    // SEI / LDX #0 / LDA #0 / STA $DC0D,X / JAM
    const uint8_t sta[] = {0x78, 0xa2, 0x00, 0xa9, 0x00, 0x9d, 0x0d, 0xdc, 0x02};
    // SEI / LDX #$10 / LDA $DCFD,X (reads $dc0d, then $dd0d) / JAM
    const uint8_t lda[] = {0x78, 0xa2, 0x10, 0xbd, 0xfd, 0xdc, 0x02};
    struct {
        const uint8_t* prog;
        size_t         len;
        const char*    what;
    } cases[] = {
        {sta, sizeof(sta), "STA $DC0D,X"},
        {lda, sizeof(lda), "LDA $DCFD,X crossing into $dd0d"},
    };
    for (const auto& c : cases) {
        cpu.cia1.init(true);
        cpu.cia2.init(false);
        uint32_t base = startInterruptProg(c.prog, c.len);
        cpu.cia1.runTo(base);
        cpu.cia2.runTo(base);
        cpu.cia1.icr     = 0x01;
        cpu.cia1.intMask = 0x00;
        cpu.executeUntilCycle(30);
        CHECK(!(cpu.cia1.icr & 0x01), "%s left CIA 1's flags", c.what);
        CHECK(cpu.cia1.intMask == 0, "%s changed CIA 1's mask to $%02x", c.what, cpu.cia1.intMask);
    }

    // INC $DC0D writes back what it read before the result: $81, with bit 7
    // set, turns on mask bit 0, and then $82 bit 1.
    const uint8_t inc[] = {0x78, 0xee, 0x0d, 0xdc, 0x02};  // SEI / INC $DC0D / JAM
    cpu.cia1.init(true);
    uint32_t base = startInterruptProg(inc, sizeof(inc));
    cpu.cia1.runTo(base);
    cpu.cia1.icr     = 0x81;
    cpu.cia1.intMask = 0x00;
    cpu.executeUntilCycle(30);
    CHECK(cpu.cia1.intMask == 0x03, "INC $DC0D reading $81 left the mask at $%02x, want $03", cpu.cia1.intMask);
    cpu.cia1.init(true);
    cpu.cia2.init(false);
}

static void testSeiAfterPoll()
{
    printf("CLI and SEI change I after the poll\n");
    // SEI / CLI / SEI / NOP / JAM. An IRQ waiting at the end of CLI is still
    // masked; one waiting at the end of the second SEI is not yet.
    const uint8_t prog[] = {0x78, 0x58, 0x78, 0xea, 0x02};
    uint32_t base = startInterruptProg(prog, sizeof(prog));
    raiseIrq(cpu.cia1, base + 2);
    cpu.executeUntilCycle(40);
    dropIrq(cpu.cia1);
    CHECK(ram[0x10] != 0, "the IRQ was not taken after SEI");
    CHECK(pushedPC(ram[0x10]) == PROG + 3, "the IRQ came back to $%04x, want $%04x after SEI",
          pushedPC(ram[0x10]), PROG + 3);
    uint8_t p = ram[0x0100 + static_cast<uint8_t>(ram[0x10] + 1)];
    CHECK(p & 0x04, "the status pushed after SEI does not have I set");
}

static void testNmiTakesOverBrk()
{
    printf("an NMI during BRK takes its vector, or waits for one instruction\n");
    // BRK / padding / JAM. The status is pushed in cycle 4, the vector chosen
    // after it.
    const uint8_t prog[] = {0x00, 0xea, 0x02};
    uint32_t base = startInterruptProg(prog, sizeof(prog));
    raiseIrq(cpu.cia2, base + 3);
    cpu.executeUntilCycle(40);
    dropIrq(cpu.cia2);
    CHECK(ram[0x11] != 0, "an NMI by BRK's cycle 3 did not take over its vector");
    if (ram[0x11] != 0) {
        CHECK(pushedPC(ram[0x11]) == PROG + 2, "the NMI pushed $%04x, want BRK's $%04x",
              pushedPC(ram[0x11]), PROG + 2);
        uint8_t p = ram[0x0100 + static_cast<uint8_t>(ram[0x11] + 1)];
        CHECK(p & 0x10, "the status BRK pushed lost its B flag");
    }

    base = startInterruptProg(prog, sizeof(prog));
    raiseIrq(cpu.cia2, base + 5);
    cpu.executeUntilCycle(40);
    dropIrq(cpu.cia2);
    CHECK(ram[0x11] != 0, "an NMI in BRK's cycle 5 was lost");
    CHECK(pushedPC(ram[0x11]) == 0x2001, "an NMI in BRK's cycle 5 came back to $%04x, want $2001: "
          "the handler's first instruction runs first", pushedPC(ram[0x11]));
}

static void testInterruptWaitsForNextBadLine()
{
    printf("an IRQ sequence that runs into the next line's bad line waits there\n");
    // CLI / LDA #$1b / STA $d011 makes line $4b a bad line, and NOPs run to
    // the end of line $4a. The IRQ is taken at position 70: two reads, three
    // pushes, and its vector read at 75, past the bad line's start at 74, so
    // it waits until that line's cycle 55, position 63 + 54.
    uint8_t prog[80];
    memset(prog, 0xea, sizeof(prog));
    prog[0] = 0x58;
    prog[1] = 0xa9;
    prog[2] = 0x1b;
    prog[3] = 0x8d;
    prog[4] = 0x11;
    prog[5] = 0xd0;
    // Taken at 74 instead, the sequence's first read already waits: it runs
    // from 117 and ends at 124.
    const struct {
        int     rise;
        uint8_t until;
        uint8_t want;
    } cases[] = {{68, 120, 121}, {72, 125, 126}};
    for (const auto& c : cases) {
        uint32_t base = startInterruptProg(prog, sizeof(prog));
        vic.rasterline      = 0x4a;
        vic.badlinesenabled = true;
        raiseIrq(cpu.cia1, base + c.rise);
        cpu.executeUntilCycle(c.until);
        dropIrq(cpu.cia1);
        vic.badlinesenabled = false;
        CHECK(cpu.getPC() == 0x2001, "an IRQ from %d: the PC is $%04x, want the handler's $2001", c.rise,
              cpu.getPC());
        // TSX takes two cycles after the sequence.
        CHECK(cpu.numofcycles == c.want, "an IRQ from %d: the handler's TSX ended at %d, want %d", c.rise,
              cpu.numofcycles, c.want);
    }
}

static void testInterruptWaitsForNextLinesSprites()
{
    printf("an IRQ sequence held by the next line's bad line waits on through its sprites\n");
    // As above, with sprites whose Y is $4b: their DMA starts in that line's
    // cycle 55, and BA goes from the bad line's straight to theirs. Sprite 0
    // holds it to cycle 59 (position 63 + 58); with 1 and 3 as well it is
    // held on into cycle 2 of line $4c (63 + 64). irqdma's tests, measured
    // on a real C64, see the same.
    uint8_t prog[80];
    memset(prog, 0xea, sizeof(prog));
    prog[0] = 0x58;
    prog[1] = 0xa9;
    prog[2] = 0x1b;
    prog[3] = 0x8d;
    prog[4] = 0x11;
    prog[5] = 0xd0;
    const struct {
        uint8_t sprites;
        int     rise;
        uint8_t until;
        uint8_t want;
    } cases[] = {{0x01, 68, 125, 126}, {0x01, 72, 130, 131}, {0x0b, 72, 136, 137}};
    for (const auto& c : cases) {
        uint32_t base = startInterruptProg(prog, sizeof(prog));
        vic.rasterline      = 0x4a;
        vic.badlinesenabled = true;
        vic.vicreg[0x15]    = c.sprites;
        for (uint8_t nr = 0; nr < 8; nr++) {
            vic.vicreg[0x01 + 2 * nr] = 0x4b;
        }
        raiseIrq(cpu.cia1, base + c.rise);
        cpu.executeUntilCycle(c.until);
        dropIrq(cpu.cia1);
        vic.badlinesenabled = false;
        vic.vicreg[0x15]    = 0;
        CHECK(cpu.getPC() == 0x2001, "sprites $%02x, an IRQ from %d: the PC is $%04x, want the handler's $2001",
              c.sprites, c.rise, cpu.getPC());
        CHECK(cpu.numofcycles == c.want, "sprites $%02x, an IRQ from %d: the handler's TSX ended at %d, want %d",
              c.sprites, c.rise, cpu.numofcycles, c.want);
    }
}

// Line $4b made a bad line by the program's own STA $d011, in time for
// cycle 12, so BA is low from position 11 to 53.
static uint32_t startOnBadLine(const uint8_t* prog, size_t len, uint8_t start)
{
    uint32_t base = startInterruptProg(prog, len);
    vic.rasterline      = 0x4b;
    vic.badlinesenabled = true;
    cpu.numofcycles     = start;
    return base;
}

static void stepInstructions(int count)
{
    for (int i = 0; i < count; i++) {
        cpu.executeUntilCycle(cpu.numofcycles + 1);
    }
}

static void testJsrPushesThroughBa()
{
    printf("JSR pushes while BA is low and waits only for its last read\n");
    // LDA #$1b / STA $d011 / NOP / JSR $2000. JSR reads in 8 to 10, pushes in
    // 11 and 12 although BA is low, and its last read waits until 54.
    const uint8_t prog[] = {0xa9, 0x1b, 0x8d, 0x11, 0xd0, 0xea, 0x20, 0x00, 0x20};
    startOnBadLine(prog, sizeof(prog), 0);
    stepInstructions(4);
    vic.badlinesenabled = false;
    CHECK(cpu.getPC() == 0x2000, "JSR did not arrive, the PC is $%04x", cpu.getPC());
    CHECK(cpu.numofcycles == 55, "JSR ended at %d, want 55", cpu.numofcycles);
}

static void testStallCountsOnce()
{
    printf("a stall counts as one cycle of an interrupt's delay\n");
    // CLI / LDA #$1b / STA $d011 / BNE +0 / NOP / NOP / JAM, from position 1.
    // The branch's third cycle, at 11, waits until 54. An IRQ from 30 has
    // then had one cycle and the stall, two, and a branch that stayed in its
    // page wants three: it waits for the NOP.
    const uint8_t prog[] = {0x58, 0xa9, 0x1b, 0x8d, 0x11, 0xd0, 0xd0, 0x00, 0xea, 0xea, 0x02};
    // Without an interrupt: the branch's third cycle, the one a taken branch
    // adds, waits for the bad line too.
    startOnBadLine(prog, sizeof(prog), 1);
    stepInstructions(4);
    CHECK(cpu.numofcycles == 55, "the taken branch ended at %d, want 55", cpu.numofcycles);
    uint32_t base = startOnBadLine(prog, sizeof(prog), 1);
    raiseIrq(cpu.cia1, base + 30);
    cpu.executeUntilCycle(100);
    dropIrq(cpu.cia1);
    vic.badlinesenabled = false;
    CHECK(ram[0x10] != 0, "the IRQ was not taken");
    CHECK(pushedPC(ram[0x10]) == PROG + 9, "the IRQ came back to $%04x, want $%04x after the NOP",
          pushedPC(ram[0x10]), PROG + 9);
}

static void testStalledCliLetsIrqIn()
{
    printf("a CLI held by BA after its fetch lets an IRQ in at once\n");
    // SEI / LDA #$1b / STA $d011 / NOP / CLI / NOP / NOP / JAM. CLI is fetched
    // at 10, its second cycle waits until 54, and when it is repeated I is
    // already clear: the IRQ from 40 comes right after it.
    const uint8_t prog[] = {0x78, 0xa9, 0x1b, 0x8d, 0x11, 0xd0, 0xea, 0x58, 0xea, 0xea, 0x02};
    uint32_t base = startOnBadLine(prog, sizeof(prog), 0);
    raiseIrq(cpu.cia1, base + 40);
    cpu.executeUntilCycle(100);
    dropIrq(cpu.cia1);
    vic.badlinesenabled = false;
    CHECK(ram[0x10] != 0, "the IRQ was not taken");
    CHECK(pushedPC(ram[0x10]) == PROG + 8, "the IRQ came back to $%04x, want $%04x right after CLI",
          pushedPC(ram[0x10]), PROG + 8);
}

static void testStalledSeiDelaysOnlyIrq()
{
    printf("a SEI held by BA after its fetch holds back an IRQ, not an NMI\n");
    // CLI / LDA #$1b / STA $d011 / NOP / SEI / NOP / NOP / JAM. SEI is fetched
    // at 10 and its second cycle waits until 54. For the IRQ that stall does
    // not count, so one from 40 has had one cycle by the poll and is then
    // masked; an NMI from 40 counts it, and comes right after SEI. irqdma's
    // nmitest6, measured on a real C64, sees the same.
    const uint8_t prog[] = {0x58, 0xa9, 0x1b, 0x8d, 0x11, 0xd0, 0xea, 0x78, 0xea, 0xea, 0x02};
    uint32_t base = startOnBadLine(prog, sizeof(prog), 0);
    raiseIrq(cpu.cia1, base + 40);
    cpu.executeUntilCycle(100);
    dropIrq(cpu.cia1);
    vic.badlinesenabled = false;
    CHECK(ram[0x10] == 0, "the IRQ was taken after SEI, back to $%04x", pushedPC(ram[0x10]));

    base = startOnBadLine(prog, sizeof(prog), 0);
    raiseIrq(cpu.cia2, base + 40);
    cpu.executeUntilCycle(100);
    dropIrq(cpu.cia2);
    vic.badlinesenabled = false;
    CHECK(ram[0x11] != 0, "the NMI was not taken");
    CHECK(pushedPC(ram[0x11]) == PROG + 8, "the NMI came back to $%04x, want $%04x right after SEI",
          pushedPC(ram[0x11]), PROG + 8);
}

static void testAckAtNextLinesRasterIrq()
{
    printf("an acknowledge past the end of the line meets the next line's raster IRQ\n");
    // CLI / LDA #$01 / 28 NOPs / STA $d019 / NOP / NOP / JAM, with $d012 at
    // the next line. The VIC raises the interrupt in position 63. A write
    // then clears it before the CPU has seen it, and it is lost; a write a
    // cycle later comes after the poll, and the CPU takes the interrupt all
    // the same. irq-ack-vicii, from VICE's testprogs, sees the same on a real
    // C64.
    // It runs before the tests that leave bad lines in the BA mask.
    uint8_t prog[40];
    memset(prog, 0xea, sizeof(prog));
    prog[0]  = 0x58;
    prog[1]  = 0xa9;
    prog[2]  = 0x01;
    prog[31] = 0x8d;
    prog[32] = 0x19;
    prog[33] = 0xd0;
    prog[36] = 0x02;
    const struct {
        uint8_t start;
        bool    taken;
    } cases[] = {{0, false}, {1, true}};
    for (const auto& c : cases) {
        startInterruptProg(prog, sizeof(prog));
        setLine(0x40, 0x41);
        vic.compareDone = false;
        cpu.numofcycles = c.start;
        cpu.executeUntilCycle(90);
        uint8_t write = c.start + 63;
        CHECK((ram[0x10] != 0) == c.taken, "a write in position %d: the IRQ was %s", write,
              c.taken ? "lost" : "taken");
        if (c.taken && (ram[0x10] != 0)) {
            CHECK(pushedPC(ram[0x10]) == PROG + 34, "a write in position %d: the IRQ came back to $%04x, want $%04x",
                  write, pushedPC(ram[0x10]), PROG + 34);
        }
        CHECK((vic.vicreg[0x19] & 0x01) == 0, "a write in position %d left $d019 at $%02x", write, vic.vicreg[0x19]);
        CHECK(vic.compareDone, "a write in position %d: the VIC will raise the interrupt again", write);
    }

    // LDA $d019 reading in position 63 finds the flag set.
    const uint8_t lda[] = {0xad, 0x19, 0xd0, 0x85, 0x12, 0x02};
    startInterruptProg(lda, sizeof(lda));
    setLine(0x40, 0x41);
    vic.compareDone = false;
    cpu.numofcycles = 60;
    cpu.executeUntilCycle(70);
    CHECK(ram[0x12] == 0xf1, "LDA $d019 in position 63 read $%02x, want $f1", ram[0x12]);
    vic.compareDone = false;
}

static void testDenSampledInLine30()
{
    printf("DEN counts from cycle 1 of line $30 to cycle 1 of line $31\n");
    // LDA #v / STA $d011 / JAM, the write in position start + 5, which the
    // VIC acts on in cycle start + 7: 64 is cycle 1 of the next line.
    const struct {
        uint16_t line;
        uint8_t  before;
        uint8_t  val;
        uint8_t  start;
        bool     want;
    } cases[] = {
        {0x2f, 0x1b, 0x0b, 57, false},  // cleared in time for cycle 1 of $30
        {0x2f, 0x1b, 0x0b, 58, true},   // a cycle later: $30 saw it set first
        {0x30, 0x0b, 0x1b, 57, true},   // set by cycle 1 of $31
        {0x30, 0x0b, 0x1b, 58, false},  // a cycle too late
    };
    for (const auto& c : cases) {
        uint8_t prog[] = {0xa9, c.val, 0x8d, 0x11, 0xd0, 0x02};
        startInterruptProg(prog, sizeof(prog));
        setLine(c.line, 0x00);
        vic.vicreg[0x11]    = c.before;
        vic.latchd011       = c.before;
        vic.badlinesenabled = (c.line == 0x30) ? ((c.before & 0x10) != 0) : false;
        cpu.numofcycles     = c.start;
        cpu.executeUntilCycle(70);
        if (c.line == 0x2f) {
            vic.nextRasterline();
        }
        CHECK(vic.badlinesenabled == c.want, "line $%02x, DEN $%02x to $%02x acted on in cycle %d: bad lines %s",
              c.line, c.before, c.val, c.start + 7, c.want ? "off" : "on");
    }
    vic.badlinesenabled = false;
    vic.vicreg[0x11]    = 0x0b;
    vic.latchd011       = 0x0b;
}

// Straight after init(), before anything has run: VICE's power-on pattern,
// four bytes $00 and four $ff from two bytes in, inverted in every other
// 16K. Bytes 0 and 1 are the processor port, and $8004 the kernal's check
// for a cartridge, which init() writes, so they are left out.
static void testPowerOnRamPattern()
{
    printf("RAM comes up in VICE's pattern\n");
    const struct {
        uint16_t addr;
        uint8_t  want;
    } cases[] = {
        {0x0002, 0xff}, {0x0005, 0xff}, {0x0006, 0x00}, {0x0009, 0x00}, {0x000a, 0xff},
        {0x3ffe, 0x00}, {0x3fff, 0x00}, {0x4000, 0xff}, {0x4002, 0x00}, {0x8002, 0xff},
        {0xc002, 0x00}, {0xfffe, 0xff},
    };
    for (const auto& c : cases) {
        CHECK(ram[c.addr] == c.want, "$%04x is $%02x after power on, want $%02x", c.addr, ram[c.addr], c.want);
    }
}

// A reset clears every CIA register, and the kernal never writes port B, so
// a program that makes it an output reads 0 there.
static void testCiaPortBResetsToZero()
{
    printf("CIA port B comes out of reset as 0\n");
    CHECK(cpu.cia1.ciaReg[0x01] == 0x00, "CIA 1 port B is $%02x after reset", cpu.cia1.ciaReg[0x01]);
    CHECK(cpu.cia2.ciaReg[0x01] == 0x00, "CIA 2 port B is $%02x after reset", cpu.cia2.ciaReg[0x01]);
}

// The port register takes the whole byte written, inputs too: made an
// output afterwards, a bit drives what was written while it was an input.
static void testCiaPortKeepsInputBitsWritten()
{
    printf("CIA port register keeps bits written while they are inputs\n");
    cpu.setMem(0xdc03, 0x00);
    cpu.setMem(0xdc01, 0xff);
    cpu.setMem(0xdc03, 0xff);
    CHECK(cpu.cia1.ciaReg[0x01] == 0xff, "port B is $%02x after $ff written as inputs", cpu.cia1.ciaReg[0x01]);
    cpu.setMem(0xdc03, 0x00);
    cpu.setMem(0xdc01, 0x00);
}

// A skipped frame looks for collisions only once the program has shown it
// cares: read $d01e or $d01f, or enabled a collision interrupt.
static void testCollisionsWatched()
{
    printf("Reading a collision register or enabling its interrupt marks collisions as watched\n");
    for (uint16_t a : {0xd01e, 0xd01f}) {
        vic.collisionsWatched = false;
        cpu.getMem(a);
        CHECK(vic.collisionsWatched, "a read of $%04x leaves collisions unwatched", a);
    }
    vic.collisionsWatched = false;
    cpu.setMem(0xd01a, 0x01);
    CHECK(!vic.collisionsWatched, "the raster interrupt alone marks collisions as watched");
    cpu.setMem(0xd01a, 0x04);
    CHECK(vic.collisionsWatched, "enabling the sprite-sprite interrupt leaves collisions unwatched");
    cpu.setMem(0xd01a, 0x00);
}

// ---------------------------------------------------------------- cartridges

// A .crt with one chip per entry, written where CrtImage can read it. Each
// chip is filled with `fill`, its first byte is its bank, and an Ultimax
// ROMH ends in a reset vector of $e123.
struct TestChip {
    uint16_t bank;
    uint16_t load;
    uint16_t size;
    uint8_t  fill;
};

static std::string writeCrt(const char* name, uint16_t type, bool exrom, bool game,
                            std::initializer_list<TestChip> chips)
{
    std::vector<uint8_t> v(0x40, 0);
    memcpy(v.data(), "C64 CARTRIDGE   ", 16);
    v[0x13] = 0x40;
    v[0x14] = 0x01;
    v[0x16] = static_cast<uint8_t>(type >> 8);
    v[0x17] = static_cast<uint8_t>(type);
    v[0x18] = exrom ? 0 : 1;
    v[0x19] = game ? 0 : 1;
    for (const TestChip& c : chips) {
        size_t at = v.size();
        v.resize(at + 0x10 + c.size, c.fill);
        memcpy(v.data() + at, "CHIP", 4);
        uint32_t len = 0x10 + c.size;
        v[at + 4]    = static_cast<uint8_t>(len >> 24);
        v[at + 5]    = static_cast<uint8_t>(len >> 16);
        v[at + 6]    = static_cast<uint8_t>(len >> 8);
        v[at + 7]    = static_cast<uint8_t>(len);
        v[at + 10]   = static_cast<uint8_t>(c.bank >> 8);
        v[at + 11]   = static_cast<uint8_t>(c.bank);
        v[at + 12]   = static_cast<uint8_t>(c.load >> 8);
        v[at + 13]   = static_cast<uint8_t>(c.load);
        v[at + 14]   = static_cast<uint8_t>(c.size >> 8);
        v[at + 15]   = static_cast<uint8_t>(c.size);
        v[at + 0x10] = static_cast<uint8_t>(c.bank);
        if (c.load + c.size == 0x10000) {
            v[at + 0x10 + c.size - 4] = 0x23;
            v[at + 0x10 + c.size - 3] = 0xe1;
        }
    }
    std::string path = std::string("/tmp/konsool-c64test-") + name + ".crt";
    FILE*       f    = fopen(path.c_str(), "wb");
    if (f != nullptr) {
        fwrite(v.data(), 1, v.size(), f);
        fclose(f);
    }
    return path;
}

static bool attach(Cartridge& cart, const std::string& path)
{
    CrtImage image;
    if (!image.open(path.c_str()) || !cart.load(image)) {
        return false;
    }
    cpu.attachCartridge(&cart);
    return true;
}

// What the PLA puts at $8000, $a000, $d000 and $e000 for each of its 32
// configurations, from the table in VICE's src/c64/c64meminit.c: the port's
// three bits, then EXROM low as 8 and GAME low as 16. R RAM, B BASIC, C
// character ROM, I I/O, K KERNAL, L ROML, H ROMH, - nothing.
static const char* const PLA[32] = {
    "RRRR", "RRCR", "RRCK", "RBCK", "RRRR", "RRIR", "RRIK", "RBIK",  // no cartridge
    "RRRR", "RRCR", "RRCK", "LBCK", "RRRR", "RRIR", "RRIK", "LBIK",  // 8K
    "L-IH", "L-IH", "L-IH", "L-IH", "L-IH", "L-IH", "L-IH", "L-IH",  // Ultimax
    "RRRR", "RRRR", "RHCK", "LHCK", "RRRR", "RRIR", "RHIK", "LHIK",  // 16K
};

static void checkRegion(uint8_t config, int region, uint16_t addr)
{
    char    want = PLA[config][region];
    uint8_t got  = cpu.getMem(addr);
    switch (want) {
        case 'R':
            CHECK(got == 0x5a, "config %u: $%04x reads $%02x, want RAM", config, addr, got);
            break;
        case 'B':
            CHECK(got == 0xba, "config %u: $%04x reads $%02x, want BASIC", config, addr, got);
            break;
        case 'K':
            CHECK(got == 0xea, "config %u: $%04x reads $%02x, want KERNAL", config, addr, got);
            break;
        case 'C':
            CHECK(got == 0xca, "config %u: $%04x reads $%02x, want the character ROM", config, addr, got);
            break;
        case 'L':
            CHECK(got == 0x11, "config %u: $%04x reads $%02x, want ROML", config, addr, got);
            break;
        case 'H':
            CHECK(got == 0x22, "config %u: $%04x reads $%02x, want ROMH", config, addr, got);
            break;
        case 'I':
            CHECK(cpu.ioVisible(), "config %u: no I/O at $d000", config);
            break;
        case '-': {
            // Nothing there: a write must not reach the RAM underneath.
            cpu.setMem(addr, 0x77);
            CHECK(ram[addr] == 0x5a, "config %u: a write to $%04x reached RAM", config, addr);
            break;
        }
    }
    if (want != 'I') {
        CHECK(!cpu.ioVisible() || (region != 2), "config %u: I/O visible at $d000", config);
    }
}

static void testPla()
{
    printf("the PLA: the port and a cartridge's EXROM and GAME\n");
    // Telling marks in the ROMs and in RAM
    memset(basic, 0xba, sizeof(basic));
    memset(kernal, 0xea, sizeof(kernal));
    memset(charset, 0xca, sizeof(charset));
    for (uint16_t a : {0x1000, 0x8000, 0xa000, 0xc000, 0xd000, 0xe000}) {
        ram[a]     = 0x5a;
        ram[a + 1] = 0x5a;
    }
    // Banks numbered 0, so the first byte of each chip is 0: look one in.
    std::string normal8  = writeCrt("8k", CrtImage::TYPE_NORMAL, true, false, {{0, 0x8000, 0x2000, 0x11}});
    std::string normal16 = writeCrt("16k", CrtImage::TYPE_NORMAL, true, true, {{0, 0x8000, 0x4000, 0x11}});
    std::string ultimax  = writeCrt("max", CrtImage::TYPE_NORMAL, false, true,
                                    {{0, 0x8000, 0x2000, 0x11}, {0, 0xe000, 0x2000, 0x22}});
    Cartridge cart;
    for (int mode = 0; mode < 4; mode++) {
        uint8_t lines = 0;
        if (mode == 1) {
            CHECK(attach(cart, normal8), "8K cartridge not attached");
            lines = 0x08;
        } else if (mode == 2) {
            CHECK(attach(cart, ultimax), "Ultimax cartridge not attached");
            lines = 0x10;
        } else if (mode == 3) {
            CHECK(attach(cart, normal16), "16K cartridge not attached");
            lines = 0x18;
            // A 16K chip fills ROMH from its second half.
            cart.romh()[1] = 0x22;
        } else {
            cpu.attachCartridge(nullptr);
        }
        for (uint8_t port = 0; port < 8; port++) {
            cpu.setMem(0x0000, 0x2f);
            cpu.setMem(0x0001, port | 0x30);
            uint8_t config = port | lines;
            checkRegion(config, 0, 0x8001);
            checkRegion(config, 1, 0xa001);
            checkRegion(config, 2, 0xd000);
            checkRegion(config, 3, 0xe001);
        }
    }

    // In 8K mode a write under ROML goes to RAM; in Ultimax it does not, and
    // nothing at all answers at $1000-$7fff and $c000-$cfff.
    CHECK(attach(cart, normal8), "8K cartridge not attached");
    cpu.setMem(0x0001, 0x37);
    cpu.setMem(0x8001, 0x99);
    CHECK(ram[0x8001] == 0x99, "a write under ROML did not reach RAM");
    CHECK(cpu.getMem(0x8001) == 0x11, "ROML did not stay in front of RAM");
    ram[0x8001] = 0x5a;
    CHECK(attach(cart, ultimax), "Ultimax cartridge not attached");
    cpu.setMem(0x8001, 0x99);
    CHECK(ram[0x8001] == 0x5a, "an Ultimax write to ROML reached RAM");
    cpu.setMem(0x1000, 0x99);
    cpu.setMem(0xc000, 0x99);
    CHECK((ram[0x1000] == 0x5a) && (ram[0xc000] == 0x5a), "an Ultimax write to an unconnected area reached RAM");
    cpu.setMem(0x0800, 0x99);
    CHECK(ram[0x0800] == 0x99, "an Ultimax write below $1000 did not reach RAM");

    // The reset vector comes from ROMH, and the VIC sees ROMH's upper half
    // at $3000-$3fff of its bank and no character ROM.
    cpu.initMemAndRegs();
    CHECK(cpu.getPC() == 0xe123, "Ultimax reset went to $%04x, want $e123", cpu.getPC());
    CHECK(vic.ultimaxRom == cart.romh() + 0x1000, "the VIC does not see ROMH");
    CHECK(vic.phi1Byte(57) == cart.romh()[0x1fff], "the VIC's idle fetch did not come from ROMH");

    // Taken out, the machine is as it was.
    cpu.attachCartridge(nullptr);
    cpu.initMemAndRegs();
    CHECK(vic.ultimaxRom == nullptr, "the VIC still sees a cartridge");
    CHECK(cpu.getMem(0x8000) == ram[0x8000], "ROML still mapped after the cartridge came out");
    CHECK(cpu.getMem(0xe000) == 0xea, "the KERNAL is not back");

    memset(basic, 0, sizeof(basic));
    memset(kernal, 0, sizeof(kernal));
    memset(charset, 0, sizeof(charset));
    cpu.setMem(0x0000, 0x2f);
    cpu.setMem(0x0001, 0x37);
}

// The drive's clock is 1 MHz and a PAL C64's 985248 Hz, so in one PAL frame,
// 312 lines of 63 cycles, the drive runs 19950 cycles, not 19656. It was given
// one cycle for each of the C64's, so every revolution of the disk took 3 ms
// too long: a fast loader's blocks came 1% further apart than in VICE, and a
// load of a few seconds finished frames late. Both the drive's CPU and its
// timers have to get the cycles.
static void testDriveClock()
{
    printf("the drive runs on its own 1 MHz clock\n");
    // C000  a9 ff     lda #$ff
    // C002  8d 04 18  sta $1804   ; VIA 1 timer 1 latch
    // C005  8d 05 18  sta $1805   ; and the counter, from $ffff
    // C008  e6 00     inc $00     ; 5   a 16 bit count of the loop
    // C00A  d0 fc     bne $c008   ; 3   8 cycles a pass, 15 when it carries
    // C00C  e6 01     inc $01
    // C00E  4c 08 c0  jmp $c008
    static uint8_t rom[16384];
    memset(rom, 0xea, sizeof(rom));
    const uint8_t code[] = {0xa9, 0xff, 0x8d, 0x04, 0x18, 0x8d, 0x05, 0x18, 0xe6, 0x00,
                            0xd0, 0xfc, 0xe6, 0x01, 0x4c, 0x08, 0xc0};
    memcpy(rom, code, sizeof(code));
    rom[0x3ffc] = 0x00;  // reset vector $c000
    rom[0x3ffd] = 0xc0;
    CHECK(cpu.enableTrueDrive(rom, nullptr), "the drive would not start");

    // The C64 goes round JMP PROG while the drive counts, a frame's lines.
    ram[PROG]     = 0x4c;
    ram[PROG + 1] = PROG & 0xff;
    ram[PROG + 2] = PROG >> 8;
    setLine(0x10, 0x100);
    cpu.setPC(PROG);
    cpu.numofcycles = 0;
    for (int line = 0; line < 312; line++) {
        cpu.executeUntilCycle(63);
        cpu.emulateDriveCycles(63);
        cpu.numofcycles = (cpu.numofcycles > 63) ? cpu.numofcycles - 63 : 0;
    }

    // The loop's count back to cycles: 8 a pass, 7 more each time it carries.
    unsigned passes = cpu.drive.getMem(0x00) | (cpu.drive.getMem(0x01) << 8);
    unsigned ran    = 8 + passes * 8 + (passes / 256) * 7;
    CHECK((ran > 19950 - 24) && (ran < 19950 + 16), "the drive ran %u cycles in a frame, not 19950", ran);
    // Timer 1 started from $ffff when the store loaded it, 8 cycles in, and
    // counts the drive's cycles from there.
    unsigned left    = cpu.drive.getMem(0x1804) | (cpu.drive.getMem(0x1805) << 8);
    unsigned counted = 0xffff - left;
    CHECK((counted > 19942 - 8) && (counted < 19942 + 8), "the drive's timer counted %u cycles in a frame, not 19942",
          counted);
    cpu.disableTrueDrive();
}

// The drive sees a write to $dd00 only from the cycle after it: the lines
// take time to change, so a drive read in the same cycle still gets the old
// level. VICE's drive/selftest depends on it: the drive polls ATN in a 7
// cycle loop and then sends four bit pairs 8 cycles apart, timed from the
// read that saw ATN, while the C64 reads them 8 cycles apart, timed from its
// write. A read that saw the write in its own cycle sent every pair a cycle
// early; with the drive's extra cycle at a line end on top, the C64 read the
// next pair. This is that exchange, with the C64 starting at each of 69
// cycles: every cycle of the drive's loop, at every place in the line.
static void testDriveSeesWriteAfterItsCycle()
{
    printf("the drive sees a $dd00 write from the cycle after it\n");
    // C000  lda #$1a / sta $1802    ; DATA, CLK and ATNA out
    // C005  lda #$00 / sta $1800    ; all released
    // C00A  lda #$02                ; the first pair
    // C00C  bit $1800 / bpl $c00c   ; 7 a pass, until ATN
    // C011  sta $1800 / lda #$08 / nop / sta $1800 / lda #$0a / nop
    //       sta $1800 / lda #$00 / nop / sta $1800 / jmp *
    static uint8_t rom[16384];
    memset(rom, 0xea, sizeof(rom));
    const uint8_t code[] = {0xa9, 0x1a, 0x8d, 0x02, 0x18, 0xa9, 0x00, 0x8d, 0x00, 0x18, 0xa9, 0x02,
                            0x2c, 0x00, 0x18, 0x10, 0xfb, 0x8d, 0x00, 0x18, 0xa9, 0x08, 0xea, 0x8d,
                            0x00, 0x18, 0xa9, 0x0a, 0xea, 0x8d, 0x00, 0x18, 0xa9, 0x00, 0xea, 0x8d,
                            0x00, 0x18, 0x4c, 0x26, 0xc0};
    memcpy(rom, code, sizeof(code));
    rom[0x3ffc] = 0x00;
    rom[0x3ffd] = 0xc0;
    int bad = 0;
    for (int delay = 2; delay <= 70; delay++) {
        // SEI / LDA #$3f / STA $DD02 / LDA #$03 / STA $DD00 / LDX #12 / DEX / BNE
        std::vector<uint8_t> c64 = {0x78, 0xa9, 0x3f, 0x8d, 0x02, 0xdd, 0xa9, 0x03,
                                    0x8d, 0x00, 0xdd, 0xa2, 0x0c, 0xca, 0xd0, 0xfd};
        int d = delay;
        if (d & 1) {
            c64.insert(c64.end(), {0x24, 0xea});  // BIT $EA, 3 cycles
            d -= 3;
        }
        for (; d > 0; d -= 2) c64.push_back(0xea);
        // LDA #$0b / STA $DD00 (ATN) / NOP / LDA #$03 / STA $DD00 / NOP, then
        // four times LDA $DD00 / STA $11xx, and JAM.
        c64.insert(c64.end(), {0xa9, 0x0b, 0x8d, 0x00, 0xdd, 0xea, 0xa9, 0x03, 0x8d, 0x00, 0xdd, 0xea});
        for (uint8_t i = 0; i < 4; i++) {
            c64.insert(c64.end(), {0xad, 0x00, 0xdd, 0x8d, i, 0x11});
        }
        c64.push_back(0x02);
        memcpy(ram + PROG, c64.data(), c64.size());
        memset(ram + 0x1100, 0, 4);
        CHECK(cpu.enableTrueDrive(rom, nullptr), "the drive would not start");
        setLine(0x10, 0x100);
        cpu.numofcycles = 0;
        for (int line = 0; line < 4; line++) {
            // A line with no bad line and no sprites: BA stays high, which
            // the write to $d011 makes sure of, whatever the tests before
            // left marked.
            cpu.setMem(0xd011, 0x0b);
            if (line == 0) cpu.setPC(PROG);
            cpu.executeUntilCycle(63);
            cpu.emulateDriveCycles(63);
            cpu.numofcycles = (cpu.numofcycles > 63) ? cpu.numofcycles - 63 : 0;
        }
        cpu.disableTrueDrive();
        const uint8_t want[4] = {0x40, 0x80, 0x00, 0xc0};
        for (int i = 0; i < 4; i++) {
            if ((ram[0x1100 + i] & 0xc0) != want[i]) {
                bad++;
                printf("  start %d: pair %d read $%02x, want $%02x\n", delay, i, ram[0x1100 + i] & 0xc0, want[i]);
                break;
            }
        }
    }
    CHECK(bad == 0, "%d of 69 exchanges went wrong", bad);
}

static void testBankSwitching()
{
    printf("cartridge banks switched through I/O 1\n");
    Cartridge   cart;
    std::string md = writeCrt("md", CrtImage::TYPE_MAGIC_DESK, true, false,
                              {{0, 0x8000, 0x2000, 0}, {1, 0x8000, 0x2000, 0}, {2, 0x8000, 0x2000, 0},
                               {3, 0x8000, 0x2000, 0}});
    CHECK(attach(cart, md), "Magic Desk not attached");
    cpu.setMem(0x0000, 0x2f);
    cpu.setMem(0x0001, 0x37);
    for (uint8_t b = 0; b < 4; b++) {
        cpu.setMem(0xde00, b);
        CHECK(cpu.getMem(0x8000) == b, "Magic Desk bank %u reads $%02x", b, cpu.getMem(0x8000));
    }
    ram[0x8000] = 0x5a;
    cpu.setMem(0xde00, 0x80);
    CHECK(cpu.getMem(0x8000) == 0x5a, "Magic Desk bit 7 did not take the cartridge off the bus");
    // With the I/O banked out a write to $de00 is RAM, and switches nothing.
    cpu.setMem(0x0001, 0x34);
    cpu.setMem(0xde00, 0x02);
    cpu.setMem(0x0001, 0x37);
    CHECK(cpu.getMem(0x8000) == 0x5a, "a write to RAM at $de00 switched the bank");
    // A reset puts it back in bank 0.
    cpu.setMem(0xde00, 0x03);
    cpu.initMemAndRegs();
    CHECK(cpu.getMem(0x8000) == 0, "reset left Magic Desk in bank %u", cpu.getMem(0x8000));

    std::string din = writeCrt("din", CrtImage::TYPE_DINAMIC, true, false,
                               {{0, 0x8000, 0x2000, 0}, {1, 0x8000, 0x2000, 0}, {2, 0x8000, 0x2000, 0},
                                {3, 0x8000, 0x2000, 0}});
    CHECK(attach(cart, din), "Dinamic not attached");
    cpu.getMem(0xde03);
    CHECK(cpu.getMem(0x8000) == 3, "a read of $de03 did not select Dinamic bank 3");

    std::string ef = writeCrt("ef", CrtImage::TYPE_EASYFLASH, false, true,
                              {{0, 0x8000, 0x2000, 0}, {0, 0xa000, 0x2000, 0x40}, {1, 0x8000, 0x2000, 0},
                               {1, 0xa000, 0x2000, 0x41}});
    CHECK(attach(cart, ef), "EasyFlash not attached");
    CHECK(cpu.getMem(0xe001) == 0x40, "EasyFlash did not start in Ultimax with ROMH bank 0");
    cpu.setMem(0xde00, 1);
    cpu.setMem(0xde02, 7);
    CHECK((cpu.getMem(0x8000) == 1) && (cpu.getMem(0xa001) == 0x41), "EasyFlash 16K bank 1 not mapped");
    cpu.setMem(0xdf42, 0x99);
    CHECK(cpu.getMem(0xdf42) == 0x99, "EasyFlash RAM at $df00 did not keep its byte");

    cpu.attachCartridge(nullptr);
    cpu.initMemAndRegs();
}

// ---------------------------------------------------- the KCS Power Cartridge

// A made-up ROM of the cartridge's shape, not its code: every byte tells its
// page, the I/O page's bytes their offset, and the vectors at the end of ROMH
// point at $e123. ROML's fill is $11 and ROMH's $22 as the PLA test has them.
static bool attachKcs(Cartridge& cart)
{
    std::string path = writeCrt("kcs", CrtImage::TYPE_KCS_POWER, true, true,
                                {{0, 0x8000, 0x2000, 0x11}, {0, 0xa000, 0x2000, 0x22}});
    if (!attach(cart, path)) {
        return false;
    }
    for (unsigned i = 0; i < 0x100; i++) {
        cart.roml()[0x1e00 + i] = static_cast<uint8_t>(i);
    }
    // NMI, reset and IRQ in Ultimax mode
    const uint8_t vectors[6] = {0x00, 0xf0, 0x23, 0xe1, 0x00, 0xf1};
    memcpy(cart.romh() + 0x1ffa, vectors, sizeof(vectors));
    return true;
}

// 8, 6, 0 or U for 8K, 16K, off and Ultimax, by what the CPU reads.
static char kcsMode()
{
    bool l = cpu.getMem(0x8000 + 1) == 0x11;
    bool u = cpu.getMem(0xe000 + 1) == 0x22;
    bool h = cpu.getMem(0xa000 + 1) == 0x22;
    return u ? 'U' : (h && l) ? '6' : l ? '8' : '0';
}

static void testKcsModes()
{
    printf("KCS Power Cartridge: the mode from the access, its RAM, and $df80\n");
    memset(basic, 0xba, sizeof(basic));
    memset(kernal, 0xea, sizeof(kernal));
    Cartridge cart;
    CHECK(attachKcs(cart), "KCS not attached");
    cpu.initMemAndRegs();
    memset(ram + 0x8000, 0x5a, 0x8000);
    CHECK(cart.hasFreezer(), "KCS has no button");
    CHECK(kcsMode() == '6', "KCS starts in mode %c, want 16K", kcsMode());

    // Each access sets its own mode, from any other, and $df80 shows GAME and
    // EXROM as they were before it.
    struct {
        char     mode;
        bool     write;
        uint16_t addr;
        uint8_t  lines;
    } const ways[4] = {{'8', false, 0xde00, 0x80}, {'0', false, 0xde02, 0xc0}, {'6', true, 0xde80, 0x00}, {'U', true, 0xdefe, 0x40}};
    for (const auto& from : ways) {
        for (const auto& to : ways) {
            from.write ? cpu.setMem(from.addr, 0xff) : (void)cpu.getMem(from.addr);
            if (to.write) {
                cpu.setMem(to.addr, 0x00);
            } else {
                uint8_t got = cpu.getMem(to.addr);
                CHECK(got == (to.addr & 0xff), "$%04x reads $%02x, want ROML's page $9e", to.addr, got);
            }
            CHECK(kcsMode() == to.mode, "from %c the access for %c gives %c", from.mode, to.mode, kcsMode());
            uint8_t lines = cpu.getMem(0xdf80) & 0xc0;
            CHECK(lines == from.lines, "%c to %c: $df80 shows $%02x, want $%02x", from.mode, to.mode, lines, from.lines);
            // A write under ROM reaches RAM, except in Ultimax mode.
            ram[0x8003] = 0x5a;
            cpu.setMem(0x8003, 0x77);
            CHECK(ram[0x8003] == (to.mode == 'U' ? 0x5a : 0x77), "%c to %c: write to $8003 left $%02x", from.mode,
                  to.mode, ram[0x8003]);
        }
    }

    // 128 bytes, and nothing to write above them
    for (unsigned i = 0; i < 0x80; i++) {
        cpu.setMem(0xdf00 + i, static_cast<uint8_t>(i ^ 0xa5));
    }
    cpu.setMem(0xdf80, 0x00);
    for (unsigned i = 0; i < 0x80; i++) {
        CHECK(cpu.getMem(0xdf00 + i) == (i ^ 0xa5), "RAM at $%04x lost its byte", 0xdf00 + i);
    }
    // A reset sets 16K again and leaves the RAM.
    cpu.getMem(0xde02);
    cpu.initMemAndRegs();
    CHECK(kcsMode() == '6', "after a reset the mode is %c", kcsMode());
    CHECK((cpu.getMem(0xdf80) & 0xc0) == 0, "after a reset $df80 shows $%02x", cpu.getMem(0xdf80));
    CHECK(cpu.getMem(0xdf10) == (0x10 ^ 0xa5), "a reset cleared the cartridge's RAM");
    cpu.attachCartridge(nullptr);
    cpu.initMemAndRegs();
}

static void testKcsFreeze()
{
    printf("KCS Power Cartridge: the button\n");
    memset(kernal, 0xea, sizeof(kernal));
    CHECK(!cpu.pressFreeze(), "a freeze button without a cartridge");
    Cartridge cart;
    CHECK(attachKcs(cart), "KCS not attached");
    cpu.initMemAndRegs();
    cpu.cia1.init(true);
    cpu.cia2.init(false);
    vic.vicreg[0x1a] = 0;
    // A program with the cartridge off, in RAM that Ultimax mode has not. Its
    // NOP also ends whatever interrupt sequence the last test left.
    cpu.getMem(0xde02);
    ram[0x4320] = 0xea;
    cpu.setPC(0x4320);
    vic.badlinesenabled = false;
    cpu.numofcycles     = 0;
    cpu.executeUntilCycle(1);
    CHECK((cpu.getPC() == 0x4321) && (cpu.numofcycles == 2), "the NOP ended at $%04x, cycle %d", cpu.getPC(),
          cpu.numofcycles);

    CHECK(cpu.pressFreeze(), "the button was not taken");
    CHECK(kcsMode() == '0', "the map changed before the interrupt");
    // CIA 2 has the line: no edge, so nothing yet.
    cpu.cia2.irqLine = true;
    cpu.takeFreeze();
    CHECK((cpu.getPC() == 0x4321) && (kcsMode() == '0'), "frozen while CIA 2 held the NMI line");
    cpu.cia2.irqLine = false;

    uint8_t sp = cpu.getSP();
    cpu.takeFreeze();
    CHECK(cpu.getPC() == 0xf000, "the button went to $%04x, want ROMH's NMI vector $f000", cpu.getPC());
    CHECK(kcsMode() == 'U', "frozen in mode %c, want Ultimax", kcsMode());
    CHECK(cpu.numofcycles == 9, "the sequence ended at cycle %d, want 9", cpu.numofcycles);
    CHECK((cpu.getSP() == static_cast<uint8_t>(sp - 3)) && (ram[0x100 + sp] == 0x43) && (ram[0x0ff + sp] == 0x21),
          "the return address is $%02x%02x", ram[0x100 + sp], ram[0x0ff + sp]);
    CHECK((cpu.getMem(0xdf80) & 0xc0) == 0xc0, "$df80 shows $%02x, want the cartridge off as before",
          cpu.getMem(0xdf80) & 0xc0);
    CHECK(vic.ultimaxRom == cart.romh() + 0x1000, "the VIC does not see the freezer's sprites");
    CHECK(!cpu.freezePressed.load(), "the button is still down");
    // Again at once: the handler's first instruction comes before it.
    cpu.pressFreeze();
    cpu.takeFreeze();
    CHECK((cpu.getSP() == static_cast<uint8_t>(sp - 3)) && cpu.freezePressed.load(),
          "frozen again before the handler's first instruction");

    // A reset lets the button up; so does taking the cartridge out.
    cpu.pressFreeze();
    cpu.initMemAndRegs();
    CHECK(!cpu.freezePressed.load(), "a reset left the button down");
    CHECK(kcsMode() == '6', "a reset in the freezer left mode %c", kcsMode());
    cpu.pressFreeze();
    cpu.attachCartridge(nullptr);
    cpu.takeFreeze();
    CHECK(!cpu.freezePressed.load() && (vic.ultimaxRom == nullptr), "the button outlived the cartridge");

    // Another cartridge after it has no button and its own map.
    std::string normal8 = writeCrt("8k", CrtImage::TYPE_NORMAL, true, false, {{0, 0x8000, 0x2000, 0x33}});
    CHECK(attach(cart, normal8), "8K cartridge not attached");
    CHECK(!cpu.pressFreeze(), "a plain cartridge has a freeze button");
    CHECK(cpu.getMem(0x8001) == 0x33, "8K cartridge after the KCS reads $%02x", cpu.getMem(0x8001));
    cpu.attachCartridge(nullptr);
    cpu.initMemAndRegs();
}

int main()
{
    printf("the C64's view of the VIC registers\n\n");

    vic.init(ram, charset_rom, &sid);
    cpu.init(ram, charset_rom, &vic, &emu);
    sid.init(cpu.getSidRegs(), [](int16_t*, size_t) {}, 8580);

    testPowerOnRamPattern();
    testCiaPortBResetsToZero();
    testCiaPortKeepsInputBitsWritten();
    testCollisionsWatched();
    testUnusedBitsReadAsOne();
    testCompareOnWrite();
    testRmwFirstWrite();
    testAckD019();
    testCompareHold();
    testJamStopsOnlyTheCpu();
    testCpuPort();
    testTimeOfDay();
    testShiftRegister();
    testTimerLatchZero();
    testIndexedReadCrossingPage();
    testPortWritesBusToRam();
    testBranchHoldsInterrupt();
    testSeiAfterPoll();
    testReadAcknowledgeAfterPoll();
    testDummyReadAcknowledges();
    testNmiTakesOverBrk();
    testAckAtNextLinesRasterIrq();
    testDenSampledInLine30();
    testInterruptWaitsForNextBadLine();
    testInterruptWaitsForNextLinesSprites();
    testJsrPushesThroughBa();
    testStallCountsOnce();
    testStalledCliLetsIrqIn();
    testStalledSeiDelaysOnlyIrq();
    testPla();
    testBankSwitching();
    testKcsModes();
    testKcsFreeze();
    testDriveClock();
    testDriveSeesWriteAfterItsCycle();

    printf("\n%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
