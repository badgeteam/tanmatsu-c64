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

// The datasette: where its edges land on CIA 1's FLAG input, to the cycle,
// how the motor and PLAY gate the tape, what the 6510's port sees of it, and
// last a whole kernal LOAD of a tape made here.
//
// The first parts need no ROMs. The LOAD needs the C64's kernal and BASIC,
// read from a VICE install as the host build reads them; without them it is
// skipped, as it is in CI.

#include <unistd.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "CIA.hpp"
#include "CPUC64.hpp"
#include "Datasette.hpp"
#include "HostC64Emu.hpp"
#include "VIC.hpp"
#include "images/TapImage.hpp"
#include "sid/sid.hpp"

uint32_t hostRandomState = 0x12345678u;

static unsigned char kernal[8192];
static unsigned char basic[8192];
static unsigned char charset[4096];
unsigned char*       kernal_rom  = kernal;
unsigned char*       basic_rom   = basic;
unsigned char*       charset_rom = charset;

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

// A version 1 .tap of `data`.
static TapImage makeTap(const std::vector<uint8_t>& data)
{
    std::vector<uint8_t> v(TapImage::HEADER_SIZE, 0);
    memcpy(v.data(), "C64-TAPE-RAW", 12);
    v[12] = 1;
    for (int i = 0; i < 4; i++) {
        v[16 + i] = static_cast<uint8_t>(data.size() >> (8 * i));
    }
    v.insert(v.end(), data.begin(), data.end());
    TapImage tap;
    tap.load(v.data(), v.size());
    return tap;
}

// A CIA 1 with a datasette on its FLAG input, its clock taken up at `start`.
struct Deck {
    CIA       cia{true};
    Datasette ds;
    Deck(uint32_t start)
    {
        ds.attach(&cia);
        cia.flagSource = &ds;
        cia.runTo(start);
    }
    // Whether FLAG has been seen by cycle `at`, everything before it counted;
    // reading ICR clears it, as a program's read would.
    bool flaggedBy(uint32_t at)
    {
        cia.runTo(at);
        return (cia.getCommonCIAReg(0x0d) & 0x10) != 0;
    }
};

// Each edge is in ICR on its cycle and not the one before.
static void testEdgesOnTheirCycle()
{
    printf("edges land on their cycle\n");
    TapImage tap = makeTap({0x10, 0x20, 0x30});
    Deck     d(1000);
    d.ds.insert(&tap);
    d.ds.setMotor(true);
    d.ds.play();
    CHECK(d.ds.senseDown(), "PLAY does not close the sense switch");
    // The first edge once the motor is up to speed, then one per pulse.
    uint32_t edge[4] = {1000 + Datasette::MOTOR_DELAY, 0, 0, 0};
    edge[1]          = edge[0] + 0x10 * 8;
    edge[2]          = edge[1] + 0x20 * 8;
    edge[3]          = edge[2] + 0x30 * 8;
    for (int i = 0; i < 4; i++) {
        CHECK(!d.flaggedBy(edge[i]), "edge %d seen a cycle early", i);
        CHECK(d.flaggedBy(edge[i] + 1), "edge %d not seen on cycle %u", i, edge[i]);
    }
    // The end of the tape lets PLAY up.
    CHECK(!d.flaggedBy(edge[3] + 100000), "an edge after the end of the tape");
    CHECK(!d.ds.playing() && !d.ds.senseDown(), "PLAY still down at the end of the tape");
}

// FLAG enabled in the mask raises the IRQ a cycle after the edge, as a timer
// underflow does.
static void testFlagInterrupt()
{
    printf("FLAG raises the interrupt\n");
    TapImage tap = makeTap({0x40, 0x40});
    Deck     d(5000);
    d.cia.setCommonCIAReg(0x0d, 0x90);
    d.ds.insert(&tap);
    d.ds.setMotor(true);
    d.ds.play();
    uint32_t edge = 5000 + Datasette::MOTOR_DELAY;
    d.cia.runTo(edge);
    CHECK(!d.cia.irqLine, "the line is up before the edge");
    d.cia.runTo(edge + 3);
    CHECK(d.cia.irqLine && (d.cia.riseAt == edge + 1), "line %d, up at %u for an edge at %u", d.cia.irqLine,
          d.cia.riseAt, edge);
    CHECK(d.cia.getCommonCIAReg(0x0d) == 0x90, "ICR does not read IR and FLAG");
    CHECK(!d.cia.irqLine, "reading ICR did not let the line go");
}

// The tape moves only while the motor runs and PLAY is down, and the motor
// runs on for MOTOR_DELAY after it is told to stop.
static void testMotorAndPlay()
{
    printf("motor and PLAY gate the tape\n");
    std::vector<uint8_t> data(2000, 0x20);  // 256 cycles a pulse
    TapImage             tap = makeTap(data);

    // PLAY with the motor off: nothing moves.
    Deck d(0);
    d.ds.insert(&tap);
    d.ds.play();
    CHECK(!d.flaggedBy(200000) && (d.ds.position() == 0), "the tape moved with the motor off");

    // The motor on: edges from MOTOR_DELAY on.
    d.ds.setMotor(true);
    uint32_t first = 200000 + Datasette::MOTOR_DELAY;
    CHECK(!d.flaggedBy(first), "an edge before the motor was up to speed");
    CHECK(d.flaggedBy(first + 1), "no edge once the motor was up to speed");

    // The motor off at `stop`: the edges go on, and the first at or past
    // stop + MOTOR_DELAY does not come.
    uint32_t stop = first + 10 * 256 + 5;
    d.cia.runTo(stop);
    d.ds.setMotor(false);
    uint32_t last = first + 10 * 256;
    while (last + 256 < stop + Datasette::MOTOR_DELAY) {
        last += 256;
    }
    CHECK(d.flaggedBy(last + 1), "the edges stopped with the motor line");
    size_t where = d.ds.position();
    CHECK(!d.flaggedBy(last + 100000), "an edge after the motor stopped");
    CHECK(d.ds.position() == where, "the tape moved after the motor stopped");
    CHECK(d.ds.playing(), "stopping the motor let PLAY up");

    // On again: the tape goes on from where it was, MOTOR_DELAY later.
    uint32_t again = last + 100000;
    d.ds.setMotor(true);
    CHECK(!d.flaggedBy(again + Datasette::MOTOR_DELAY), "an edge before the motor was up to speed again");
    CHECK(d.flaggedBy(again + Datasette::MOTOR_DELAY + 1), "no edge after the motor came back");
    CHECK(d.flaggedBy(again + Datasette::MOTOR_DELAY + 256 + 1), "the next edge is not a pulse later");

    // STOP: nothing more, wherever the motor is.
    d.ds.stop();
    CHECK(!d.flaggedBy(again + 400000), "an edge after STOP");
}

// REWIND puts STOP up and goes back to the start: PLAY then gives the first
// pulse again, a motor delay later, as a multi-load tape needs.
static void testRewind()
{
    printf("rewind goes back to the start with STOP up\n");
    std::vector<uint8_t> data(2000, 0x20);  // 256 cycles a pulse
    TapImage             tap = makeTap(data);
    Deck                 d(0);
    d.ds.insert(&tap);
    d.ds.setMotor(true);
    d.ds.play();
    d.cia.runTo(Datasette::MOTOR_DELAY + 100 * 256);
    CHECK(d.ds.position() > 50, "the tape did not move before the rewind");
    CHECK(d.ds.length() == 2000, "the length reads %u, want 2000", static_cast<unsigned>(d.ds.length()));

    d.ds.rewind();
    uint32_t at = d.cia.clk;
    CHECK(!d.ds.playing() && (d.ds.position() == 0), "rewind left PLAY down or the tape where it was");
    d.flaggedBy(at + 1);  // whatever was in ICR from before
    CHECK(!d.flaggedBy(at + 400000), "an edge after the rewind with STOP up");

    // PLAY again, the motor still on: the tape starts over.
    at = d.cia.clk;
    d.ds.play();
    CHECK(!d.flaggedBy(at + Datasette::MOTOR_DELAY), "an edge before the motor delay after PLAY");
    CHECK(d.flaggedBy(at + Datasette::MOTOR_DELAY + 1), "no edge after PLAY following a rewind");
    CHECK(d.ds.position() == 1, "the first edge after the rewind came from position %u, want 0",
          static_cast<unsigned>(d.ds.position()) - 1);
}

// A version 1 gap longer than MAX_GAP is waited out in pieces, with no edge
// between them.
static void testLongGap()
{
    printf("a long gap is one gap\n");
    TapImage tap = makeTap({0x00, 0x90, 0xd0, 0x03, 0x30});  // 250000 cycles, then 384
    Deck     d(0);
    d.ds.insert(&tap);
    d.ds.setMotor(true);
    d.ds.play();
    uint32_t first = Datasette::MOTOR_DELAY;
    CHECK(d.flaggedBy(first + 1), "no first edge");
    CHECK(!d.flaggedBy(first + 250000), "an edge inside the long gap");
    CHECK(d.flaggedBy(first + 250000 + 1), "the long gap is not 250000 cycles");
    CHECK(!d.flaggedBy(first + 250000 + 384), "the pulse after the gap is short");
    CHECK(d.flaggedBy(first + 250000 + 384 + 1), "no edge after the pulse after the gap");
}

// The timers count on as they would with no tape: waking the CIA for FLAG
// must not change what the quiet skip leaves.
static void testTimersUndisturbed()
{
    printf("timers count the same with a tape playing\n");
    std::vector<uint8_t> data(3000, 0x2f);
    TapImage             tap = makeTap(data);
    Deck                 with(0);
    Deck                 without(0);
    for (Deck* d : {&with, &without}) {
        d->cia.setCommonCIAReg(0x04, 0x37);
        d->cia.setCommonCIAReg(0x05, 0x01);
        d->cia.setCommonCIAReg(0x0e, 0x11);  // continuous, load, start
        d->cia.setCommonCIAReg(0x06, 0x00);
        d->cia.setCommonCIAReg(0x07, 0x40);
        d->cia.setCommonCIAReg(0x0f, 0x11);
    }
    with.ds.insert(&tap);
    with.ds.setMotor(true);
    with.ds.play();
    for (uint32_t t = 1000; t < 900000; t += 7919) {
        with.cia.runTo(t);
        without.cia.runTo(t);
        CHECK((with.cia.ta.counter == without.cia.ta.counter) && (with.cia.tb.counter == without.cia.tb.counter),
              "at %u timer A %u/%u, B %u/%u", t, with.cia.ta.counter, without.cia.ta.counter, with.cia.tb.counter,
              without.cia.tb.counter);
        // Only FLAG may differ.
        uint8_t a = with.cia.getCommonCIAReg(0x0d) & ~0x10;
        uint8_t b = without.cia.getCommonCIAReg(0x0d);
        CHECK(a == b, "at %u ICR %02x, without a tape %02x", t, a, b);
    }
}

/* ------------------------------------------------- the whole machine -- */

static uint8_t ram[65536];
static CPUC64  cpu;
static VIC     vic;
static SID     sid;
static C64Emu  emu;

// What the 6510's port shows of the datasette: the sense switch on bit 4,
// the motor following bit 5.
static void testCpuPort()
{
    printf("the 6510 port sees the datasette\n");
    TapImage tap = makeTap(std::vector<uint8_t>(100, 0x30));
    cpu.setMem(0x0000, 0x2f);
    cpu.setMem(0x0001, 0x37);
    CHECK((cpu.getMem(0x0001) & 0x10) != 0, "sense down with no tape");
    cpu.datasette.insert(&tap);
    cpu.datasette.followMotor(false);
    cpu.datasette.play();
    CHECK((cpu.getMem(0x0001) & 0x10) == 0, "sense up with PLAY down");
    // Bit 4 made an output reads what it drives.
    cpu.setMem(0x0000, 0x3f);
    CHECK((cpu.getMem(0x0001) & 0x10) != 0, "sense pulls down an output");
    cpu.setMem(0x0000, 0x2f);

    // $01 = $07, the kernal's motor on: the tape starts MOTOR_DELAY later.
    uint32_t on = cpu.cia1.clk;
    cpu.setMem(0x0001, 0x07);
    size_t before = cpu.datasette.position();
    CHECK(cpu.datasette.motorOn(), "writing bit 5 low did not start the motor");
    cpu.cia1.runTo(on + Datasette::MOTOR_DELAY + 1000);
    CHECK(cpu.datasette.position() > before, "the tape did not move with the motor on");
    // And $37 stops it, MOTOR_DELAY later.
    cpu.setMem(0x0001, 0x37);
    CHECK(cpu.datasette.motorOn(), "the motor stopped without running on");
    cpu.cia1.runTo(cpu.cia1.clk + Datasette::MOTOR_DELAY + 1000);
    CHECK(!cpu.datasette.motorOn(), "writing bit 5 high did not stop the motor");

    cpu.datasette.stop();
    CHECK((cpu.getMem(0x0001) & 0x10) != 0, "sense down after STOP");
    cpu.datasette.eject();
    cpu.setMem(0x0001, 0x37);
    CHECK(!cpu.cia1.flagArmed, "FLAG still armed with no tape");
}

// The kernal's ROM loader, as SAVE writes for it: a leader of short pulses,
// the countdown, the bytes with their parity, the checksum, and each block
// twice. The same encoder as the harness's mktap.py, which VICE loads.
static void tapeBits(std::vector<uint8_t>& out, int b)
{
    static const uint8_t S = 0x30, M = 0x42;
    out.push_back(b ? M : S);
    out.push_back(b ? S : M);
}

static void tapeByte(std::vector<uint8_t>& out, uint8_t v)
{
    out.push_back(0x56);
    out.push_back(0x42);
    int ones = 0;
    for (int i = 0; i < 8; i++) {
        int b = (v >> i) & 1;
        ones += b;
        tapeBits(out, b);
    }
    tapeBits(out, 1 ^ (ones & 1));
}

static void tapeBlock(std::vector<uint8_t>& out, const std::vector<uint8_t>& data, int leader)
{
    uint8_t chk = 0;
    for (uint8_t v : data) {
        chk ^= v;
    }
    out.insert(out.end(), leader, 0x30);
    for (int copy = 0; copy < 2; copy++) {
        uint8_t start = copy ? 0x09 : 0x89;
        for (int c = 0; c < 9; c++) {
            tapeByte(out, static_cast<uint8_t>(start - c));
        }
        for (uint8_t v : data) {
            tapeByte(out, v);
        }
        tapeByte(out, chk);
        out.push_back(0x56);
        out.push_back(0x30);
        out.insert(out.end(), copy ? 0x4e : 0x4f, 0x30);
    }
}

// A BASIC program at $0801 on a ROM loader tape, header type 1.
static std::vector<uint8_t> romLoaderTape(const std::vector<uint8_t>& body)
{
    uint16_t             start = 0x0801;
    uint16_t             end   = start + body.size();
    std::vector<uint8_t> hdr   = {1, static_cast<uint8_t>(start), static_cast<uint8_t>(start >> 8),
                                  static_cast<uint8_t>(end), static_cast<uint8_t>(end >> 8)};
    const char*          name  = "KONSOOL";
    for (int i = 0; i < 16; i++) {
        hdr.push_back(name[i] && (i < 7) ? name[i] : ' ');
    }
    hdr.resize(192, ' ');
    std::vector<uint8_t> pulses;
    tapeBlock(pulses, hdr, 0x6a00);
    tapeBlock(pulses, body, 0x1a00);
    return pulses;
}

static bool readRom(const std::string& path, unsigned char* buf, size_t size)
{
    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) {
        return false;
    }
    size_t got = fread(buf, 1, size, f);
    fclose(f);
    return got == size;
}

// LOAD and RUN through the stock kernal, typed the way the menu types them.
static void testKernalLoad(bool haveRoms)
{
    printf("the kernal LOADs and RUNs a tape\n");
    if (!haveRoms) {
        printf("  SKIP: no kernal in /usr/share/vice/C64\n");
        return;
    }
    // 10 POKE820,42:POKE53280,5
    std::vector<uint8_t> line = {0x97};
    for (char c : std::string("820,42:")) line.push_back(static_cast<uint8_t>(c));
    line.push_back(0x97);
    for (char c : std::string("53280,5")) line.push_back(static_cast<uint8_t>(c));
    uint16_t             next = 0x0801 + 4 + line.size() + 1;
    std::vector<uint8_t> body = {static_cast<uint8_t>(next), static_cast<uint8_t>(next >> 8), 10, 0};
    body.insert(body.end(), line.begin(), line.end());
    body.push_back(0);
    body.push_back(0);
    body.push_back(0);

    static TapImage tap;
    tap = makeTap(romLoaderTape(body));
    CHECK(tap.isOpen(), "the tape made here does not parse");

    std::thread th([] { cpu.run(); });
    bool        ran = false;
    for (long frame = 0; frame < 4000; frame++) {
        hostWaitUntilParked(cpu.getFrameRateMutex());
        if (frame == 150) {
            cpu.tapeRequest(CPUC64::TAPE_INSERT_PLAY, &tap);
            cpu.typeThenRun("LOAD\r");
        }
        if ((frame > 150) && (ram[820] == 42)) {
            ran = true;
            break;
        }
        xSemaphoreGive(cpu.getFrameRateMutex());
    }
    CHECK(memcmp(ram + 0x0801, body.data(), body.size()) == 0, "the program did not arrive at $0801");
    CHECK(ram[0x90] == 0, "the kernal's status is $%02x", ram[0x90]);
    CHECK(ran, "the program was not RUN");
    th.detach();
}

int main()
{
    testEdgesOnTheirCycle();
    testFlagInterrupt();
    testMotorAndPlay();
    testLongGap();
    testRewind();
    testTimersUndisturbed();

    const std::string dir      = "/usr/share/vice/C64";
    bool              haveRoms = readRom(dir + "/kernal-901227-03.bin", kernal, sizeof(kernal)) &&
                    readRom(dir + "/basic-901226-01.bin", basic, sizeof(basic)) &&
                    readRom(dir + "/chargen-901225-01.bin", charset, sizeof(charset));
    memset(ram, 0, sizeof(ram));
    vic.init(ram, charset_rom, &sid);
    cpu.init(ram, charset_rom, &vic, &emu);
    sid.init(cpu.getSidRegs(), [](int16_t*, size_t) {}, 8580);
    testCpuPort();
    testKernalLoad(haveRoms);

    printf("\n%d checks, %d failures\n", checks, failures);
    fflush(nullptr);
    // The emulation's thread never returns.
    _exit(failures == 0 ? 0 : 1);
}
