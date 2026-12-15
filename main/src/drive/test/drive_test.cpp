/*
 Host side tests for the 1541's VIAs, the bus lines and the disk controller.

     make -C main/src/drive/test drive

 Covers the VIA registers and timers, the wired-and behaviour of the serial
 lines, the attention acknowledge gate and the head stepping, and boots the
 drive CPU itself against a small hand assembled ROM so the real DOS ROM,
 which cannot be shipped, is not needed.
*/

#include <cstdio>
#include <cstring>
#include <vector>
#include "../D64Disk.hpp"
#include "../DiskController.hpp"
#include "../Drive1541.hpp"
#include "../IecLines.hpp"
#include "../Via6522.hpp"

static int failures = 0;
static int checks   = 0;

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

class MemDisk : public DiskImage {
   public:
    std::vector<uint8_t> bytes;
    unsigned int         trackCount = 35;
    bool                 readOnly   = true;

    MemDisk()
    {
        size_t blocks = 0;
        for (unsigned int t = 1; t <= trackCount; t++) blocks += sectorsPerTrack(t);
        bytes.assign(blocks * CBM_SECTOR_SIZE, 0);
        for (unsigned int t = 1; t <= trackCount; t++) {
            for (unsigned int s = 0; s < sectorsPerTrack(t); s++) {
                size_t off = offset(t, s);
                for (unsigned int i = 0; i < CBM_SECTOR_SIZE; i++) {
                    bytes[off + i] = static_cast<uint8_t>((t * 5 + s * 3 + i) & 0xff);
                }
            }
        }
        // A plausible disk id in the BAM, which ends up in every sector header.
        size_t bam        = offset(18, 0);
        bytes[bam + 0xA2] = 'I';
        bytes[bam + 0xA3] = 'D';
    }

    size_t offset(unsigned int track, unsigned int sector) const
    {
        size_t off = 0;
        for (unsigned int t = 1; t < track; t++) off += sectorsPerTrack(t) * CBM_SECTOR_SIZE;
        return off + sector * CBM_SECTOR_SIZE;
    }
    bool readSector(unsigned int track, unsigned int sector, uint8_t* buf) override
    {
        if (track < 1 || track > trackCount || sector >= sectorsPerTrack(track)) return false;
        memcpy(buf, &bytes[offset(track, sector)], CBM_SECTOR_SIZE);
        return true;
    }
    bool writeSector(unsigned int track, unsigned int sector, const uint8_t* buf) override
    {
        if (readOnly) return false;
        if (track < 1 || track > trackCount || sector >= sectorsPerTrack(track)) return false;
        memcpy(&bytes[offset(track, sector)], buf, CBM_SECTOR_SIZE);
        return true;
    }
    bool writable() const override
    {
        return !readOnly;
    }
    unsigned int tracks() const override
    {
        return trackCount;
    }
    unsigned int sectorsPerTrack(unsigned int track) const override
    {
        return D64Disk::sectorsOnTrack(track);
    }
};

/* ------------------------------------------------------------------ VIA -- */

static void testViaPorts()
{
    printf("VIA: output bits read back, input bits read the pins\n");
    Via6522 via;
    via.reset();

    via.write(Via6522::REG_DDRB, 0x0f);  // low nibble out, high nibble in
    via.write(Via6522::REG_PRB, 0xaa);

    uint8_t got = via.read(Via6522::REG_PRB, 0xff, 0x50);
    CHECK((got & 0x0f) == 0x0a, "output bits read back as $%02x", got & 0x0f);
    CHECK((got & 0xf0) == 0x50, "input bits read as $%02x, expected $50", got & 0xf0);

    CHECK(via.read(Via6522::REG_DDRB, 0, 0) == 0x0f, "DDRB did not read back");
}

static void testViaTimer1()
{
    printf("VIA: timer 1 flags on underflow, reloads only when free running\n");
    Via6522 via;
    via.reset();

    // One shot: writing the high byte loads the counter and clears the flag.
    via.write(Via6522::REG_ACR, 0x00);
    via.write(Via6522::REG_T1CL, 100);
    via.write(Via6522::REG_T1CH, 0);
    CHECK((via.ifr & Via6522::IRQ_T1) == 0, "flag set straight after loading");

    via.countTimers(50);
    CHECK((via.ifr & Via6522::IRQ_T1) == 0, "flag set before the timer ran out");
    via.countTimers(60);
    CHECK((via.ifr & Via6522::IRQ_T1) != 0, "flag missing after the timer ran out");

    // Reading the low byte clears it.
    via.read(Via6522::REG_T1CL, 0, 0);
    CHECK((via.ifr & Via6522::IRQ_T1) == 0, "reading T1CL did not clear the flag");

    // Free running: it reloads and keeps flagging.
    via.reset();
    via.write(Via6522::REG_ACR, 0x40);
    via.write(Via6522::REG_T1CL, 10);
    via.write(Via6522::REG_T1CH, 0);
    via.countTimers(20);
    CHECK((via.ifr & Via6522::IRQ_T1) != 0, "free running timer did not flag");
    via.read(Via6522::REG_T1CL, 0, 0);
    via.countTimers(20);
    CHECK((via.ifr & Via6522::IRQ_T1) != 0, "free running timer did not flag again");
}

static void testViaTimer1OneShotFiresOnce()
{
    printf("VIA: a one shot timer 1 flags once, not every time it wraps\n");
    Via6522 via;
    via.reset();

    via.write(Via6522::REG_ACR, 0x00);  // one shot
    via.write(Via6522::REG_T1CL, 10);
    via.write(Via6522::REG_T1CH, 0);

    via.countTimers(20);
    CHECK((via.ifr & Via6522::IRQ_T1) != 0, "the timer did not flag when it ran out");

    via.read(Via6522::REG_T1CL, 0, 0);  // acknowledge
    CHECK((via.ifr & Via6522::IRQ_T1) == 0, "the flag did not clear");

    // The counter keeps running and wraps all the way round. On real hardware
    // that does not raise the flag again until the timer is reloaded, and an
    // extra interrupt here would look like a phantom one to the drive.
    for (int i = 0; i < 300; i++) {
        via.countTimers(255);
    }
    CHECK((via.ifr & Via6522::IRQ_T1) == 0, "the one shot timer flagged again after wrapping");

    // Reloading arms it once more.
    via.write(Via6522::REG_T1CH, 0);
    via.countTimers(20);
    CHECK((via.ifr & Via6522::IRQ_T1) != 0, "reloading did not re-arm the timer");
}

// What the counters show cycle by cycle, as VICE has it (src/core/viacore.c)
// and VICE testprogs drive/viavarious check: a load is seen from the next
// cycle; timer 1 goes on through 0 to $FFFF and then reloads from the latch,
// in one shot mode too; timer 2 stands still while ACR bit 5 has it counting
// PB6 pulses, and starting it again takes a cycle.
static void testViaTimerCounts()
{
    printf("VIA: the timers count the way the chip does, cycle by cycle\n");
    Via6522 via;
    via.reset();
    // The counters as the registers show them; reading T1CL or T2CL would
    // clear the flags this also checks.
    auto t1 = [&]() { return static_cast<int>(via.t1c & 0xffff); };
    auto t2 = [&]() { return static_cast<int>(via.t2c & 0xffff); };

    via.write(Via6522::REG_ACR, 0x00);  // one shot
    via.write(Via6522::REG_T1CL, 2);
    via.write(Via6522::REG_T1CH, 0);
    const int want[] = {2, 1, 0, 0xffff, 2, 1, 0, 0xffff, 2};
    for (int i = 0; i < 9; i++) {
        via.countTimers(1);
        CHECK(t1() == want[i], "timer 1, cycle %d after the load, showed $%04x, not $%04x", i + 1, t1(), want[i]);
    }
    CHECK((via.ifr & Via6522::IRQ_T1) != 0, "timer 1 did not flag on reaching $ffff");

    // Acknowledged, then switched to free running: it stays quiet until a
    // write to the high byte arms it again.
    via.read(Via6522::REG_T1CL, 0, 0);
    via.write(Via6522::REG_ACR, 0x40);
    via.countTimers(20);
    CHECK((via.ifr & Via6522::IRQ_T1) == 0, "free running mode re-armed a one shot timer that had fired");
    via.write(Via6522::REG_T1CH, 0);
    via.countTimers(4);
    CHECK((via.ifr & Via6522::IRQ_T1) != 0, "a load did not arm timer 1");

    // PB7 as timer 1's output: a load takes it low, handing it to the timer
    // takes it high, and each time the timer fires it turns over.
    via.write(Via6522::REG_ACR, 0x00);
    via.write(Via6522::REG_T1CL, 10);
    via.write(Via6522::REG_T1CH, 0);
    via.write(Via6522::REG_ACR, 0x80);  // one shot, PB7 out
    CHECK((via.readPrb(0x00) & 0x80) != 0, "PB7 not high once timer 1 had it");
    via.countTimers(13);
    CHECK((via.readPrb(0x00) & 0x80) == 0, "PB7 did not turn over when timer 1 fired");
    via.countTimers(40);
    CHECK((via.readPrb(0x00) & 0x80) == 0, "PB7 turned over again in one shot mode");

    // Timer 2, counting pulses: loaded but standing.
    via.write(Via6522::REG_ACR, 0x20);
    via.write(Via6522::REG_T2CL, 0x34);
    via.write(Via6522::REG_T2CH, 0x12);
    via.countTimers(100);
    CHECK(t2() == 0x1234, "timer 2 counted while counting pulses: $%04x", t2());
    // Started: it shows the same value for one more cycle, then counts.
    via.write(Via6522::REG_ACR, 0x00);
    via.countTimers(1);
    CHECK(t2() == 0x1234, "timer 2 counted in the cycle it was started: $%04x", t2());
    via.countTimers(1);
    CHECK(t2() == 0x1233, "timer 2 did not count once started: $%04x", t2());
    // Stopped: it counts once more, then stands.
    via.write(Via6522::REG_ACR, 0x20);
    via.countTimers(10);
    CHECK(t2() == 0x1232, "timer 2 did not stop a cycle after: $%04x", t2());

    // In timer mode it flags once, on reaching $FFFF, and not on wrapping.
    via.write(Via6522::REG_ACR, 0x00);
    via.write(Via6522::REG_T2CL, 3);
    via.write(Via6522::REG_T2CH, 0);
    via.countTimers(4);
    CHECK((via.ifr & Via6522::IRQ_T2) == 0, "timer 2 flagged at 0");
    via.countTimers(1);
    CHECK((via.ifr & Via6522::IRQ_T2) != 0, "timer 2 did not flag at $ffff");
    via.read(Via6522::REG_T2CL, 0, 0);
    via.countTimers(70000);
    CHECK((via.ifr & Via6522::IRQ_T2) == 0, "timer 2 flagged again on wrapping");
}

static void testViaInterruptGating()
{
    printf("VIA: an interrupt only asserts once it is enabled\n");
    Via6522 via;
    via.reset();

    via.write(Via6522::REG_ACR, 0x00);
    via.write(Via6522::REG_T1CL, 5);
    via.write(Via6522::REG_T1CH, 0);
    via.countTimers(10);

    CHECK((via.ifr & Via6522::IRQ_T1) != 0, "flag missing");
    CHECK(!via.irqAsserted(), "interrupt asserted while disabled");

    via.write(Via6522::REG_IER, 0x80 | Via6522::IRQ_T1);  // set enable
    CHECK(via.irqAsserted(), "interrupt not asserted once enabled");
    CHECK((via.read(Via6522::REG_IFR, 0, 0) & Via6522::IRQ_ANY) != 0, "IFR bit 7 not set");

    via.write(Via6522::REG_IFR, Via6522::IRQ_T1);  // writing a one clears
    CHECK(!via.irqAsserted(), "interrupt still asserted after clearing the flag");

    via.write(Via6522::REG_IER, Via6522::IRQ_T1);  // bit 7 clear disables
    CHECK((via.ier & Via6522::IRQ_T1) == 0, "IER bit did not clear");
}

/* ---------------------------------------------------------------- lines -- */

static void testLinesAreWiredAnd()
{
    printf("Lines: any participant pulling low wins\n");
    IecLines lines;
    lines.reset();

    CHECK(!lines.clkLow() && !lines.dataLow() && !lines.atnLow(), "lines not released after reset");

    lines.c64Clk = true;
    CHECK(lines.clkLow(), "the C64 could not pull CLK low");
    lines.c64Clk   = false;
    lines.driveClk = true;
    CHECK(lines.clkLow(), "the drive could not pull CLK low");

    // Both pulling, then one releasing, still leaves the line low.
    lines.c64Clk = true;
    CHECK(lines.clkLow(), "both pulling should be low");
    lines.c64Clk = false;
    CHECK(lines.clkLow(), "line went high while the drive was still pulling");
    lines.driveClk = false;
    CHECK(!lines.clkLow(), "line stayed low with nobody pulling");

    // ATN is driven by the C64 alone.
    lines.c64Atn = true;
    CHECK(lines.atnLow(), "ATN did not follow the C64");
}

/* -------------------------------------------------- the acknowledge gate -- */

// Pokes VIA 1 through the drive's own memory map, which is how the ROM does it.
static void setVia1PortB(Drive1541& drive, uint8_t ddrb, uint8_t prb)
{
    drive.setMem(0x1802, ddrb);  // DDRB
    drive.setMem(0x1800, prb);   // PRB
}

static void testAtnAcknowledgeGate()
{
    printf("Drive: DATA is held low until the drive acknowledges ATN\n");
    IecLines  lines;
    Drive1541 drive;
    lines.reset();
    drive.setLines(&lines);

    // Bits 1, 3 and 4 are the outputs the drive drives: DATA, CLK and ATNA.
    const uint8_t DDRB = 0x1a;

    // Nothing asserted anywhere: the bus is free.
    setVia1PortB(drive, DDRB, 0x00);
    CHECK(!lines.dataLow(), "DATA low with nothing going on");

    // The C64 asserts ATN. With the acknowledge still low, the gate pulls
    // DATA down, which is how a drive says "I am here".
    lines.c64Atn = true;
    drive.refreshIecOutputs();
    CHECK(lines.dataLow(), "DATA not pulled low when ATN was asserted");

    // The drive acknowledges by raising ATNA, releasing DATA again.
    setVia1PortB(drive, DDRB, 0x10);
    CHECK(!lines.dataLow(), "DATA still low after the drive acknowledged");

    // With ATN gone but the acknowledge left set, the gate pulls DATA low
    // again; the two have to agree.
    lines.c64Atn = false;
    drive.refreshIecOutputs();
    CHECK(lines.dataLow(), "the gate did not react to ATN being released");

    setVia1PortB(drive, DDRB, 0x00);
    CHECK(!lines.dataLow(), "DATA not released once both agreed");

    // The drive can also pull DATA low on its own, whatever ATN is doing.
    setVia1PortB(drive, DDRB, 0x02);
    CHECK(lines.dataLow(), "the drive could not pull DATA low itself");
    setVia1PortB(drive, DDRB, 0x08);
    CHECK(lines.clkLow(), "the drive could not pull CLK low");
    CHECK(!lines.dataLow(), "DATA low when only CLK was asserted");
}

static void testDriveReadsBusState()
{
    printf("Drive: port B reports the bus, low lines reading as ones\n");
    IecLines  lines;
    Drive1541 drive;
    lines.reset();
    drive.setLines(&lines);

    // The drive's own outputs released, the rest of port B inputs.
    setVia1PortB(drive, 0x1a, 0x00);

    uint8_t idle = drive.getMem(0x1800);
    CHECK((idle & 0x01) == 0, "DATA read as low on an idle bus");
    CHECK((idle & 0x04) == 0, "CLK read as low on an idle bus");
    CHECK((idle & 0x80) == 0, "ATN read as low on an idle bus");

    lines.c64Data = true;
    lines.c64Clk  = true;
    lines.c64Atn  = true;
    uint8_t busy  = drive.getMem(0x1800);
    CHECK((busy & 0x01) != 0, "DATA low did not read as a one");
    CHECK((busy & 0x04) != 0, "CLK low did not read as a one");
    CHECK((busy & 0x80) != 0, "ATN low did not read as a one");

    // Left as inputs, the output pins float high and read as ones, and the
    // inverting drivers behind them pull DATA and CLK low: a drive whose
    // DDRB is clear, as after a reset, holds the bus.
    lines.c64Data = false;
    lines.c64Clk  = false;
    lines.c64Atn  = false;
    drive.setMem(0x1802, 0x00);
    uint8_t loose = drive.getMem(0x1800);
    CHECK((loose & 0x1a) == 0x1a, "output pins read as inputs gave $%02x", loose & 0x1a);
    CHECK(lines.dataLow() && lines.clkLow(), "a drive with DDRB clear left DATA or CLK released");
}

/* ------------------------------------------------------------ head/disk -- */

static void testHeadStepping()
{
    printf("Controller: the stepper walks the head a half track at a time\n");
    MemDisk        disk;
    DiskController controller;
    controller.setDisk(&disk);

    CHECK(controller.currentTrack() == 18, "head did not start on track 18");

    unsigned int start = controller.currentHalfTrack();
    controller.moveHeadIn();
    controller.moveHeadIn();
    CHECK(controller.currentHalfTrack() == start + 2, "two half steps did not move two");
    CHECK(controller.currentTrack() == 19, "two half steps did not reach the next track");

    controller.moveHeadOut();
    controller.moveHeadOut();
    CHECK(controller.currentTrack() == 18, "stepping back did not return to track 18");

    // The head cannot walk off the inside edge.
    for (int i = 0; i < 200; i++) controller.moveHeadOut();
    CHECK(controller.currentTrack() >= 1, "head walked past track 1");

    for (int i = 0; i < 400; i++) controller.moveHeadIn();
    CHECK(controller.currentTrack() <= 42, "head walked past the last track");
}

static void testControllerReadsTrack()
{
    printf("Controller: the head reads back the GCR of the track it is on\n");
    MemDisk        disk;
    DiskController controller;
    controller.setDisk(&disk);

    // Track 18 sector 0 should be recoverable from the byte stream the head
    // hands over, which is what the drive's own read routines do.
    std::vector<uint8_t> seen;
    for (unsigned int i = 0; i < controller.trackLength(); i++) {
        seen.push_back(controller.readGcrByte());
    }

    uint8_t back[CBM_SECTOR_SIZE];
    CHECK(gcrDecodeSector(seen.data(), back), "the first sector under the head did not decode");

    uint8_t expect[CBM_SECTOR_SIZE];
    disk.readSector(18, 0, expect);
    CHECK(memcmp(back, expect, CBM_SECTOR_SIZE) == 0, "the head returned the wrong sector");

    // The track wraps rather than running off the end.
    uint8_t first = controller.readGcrByte();
    CHECK(first == seen[0], "the track did not wrap round");

    // Sync marks are found where the encoder put them.
    DiskController fresh;
    fresh.setDisk(&disk);
    CHECK(fresh.syncFound(), "no sync at the start of a track");

    // With no disk the head finds gap, not stale data.
    DiskController empty;
    CHECK(!empty.hasDisk(), "an empty controller claims to have a disk");
    CHECK(empty.readGcrByte() == GCR_GAP_BYTE, "an empty drive returned something other than gap");
    CHECK(!empty.syncFound(), "an empty drive found a sync mark");
}

static void testResetKeepsTheDisk()
{
    printf("Controller: a reset parks the head without losing the disk\n");
    MemDisk        disk;
    DiskController controller;
    controller.setDisk(&disk);

    // Move away from where a reset should leave the head.
    for (int i = 0; i < 6; i++) controller.moveHeadIn();
    CHECK(controller.currentTrack() != 18, "the head did not move");

    controller.reset();
    CHECK(controller.currentTrack() == 18, "a reset did not park the head on track 18");

    // The disk is still in the drive, so there must be a track under the head
    // rather than gap. Getting this wrong looks exactly like an unformatted
    // disk and would leave the drive hunting forever.
    CHECK(controller.syncFound(), "no sync under the head after a reset");
    uint8_t first = controller.readGcrByte();
    CHECK(first == 0xff, "the head read $%02x after a reset, expected a sync byte", first);
}

static void testWriteProtectSense()
{
    printf("Controller: write protect reflects whether the image can be written\n");
    MemDisk        disk;
    DiskController controller;

    disk.readOnly = true;
    controller.setDisk(&disk);
    CHECK(controller.writeProtectBit() == 0x00, "a read only image did not report protected");

    disk.readOnly = false;
    controller.setDisk(&disk);
    CHECK(controller.writeProtectBit() == 0x10, "a writable image reported protected");

    DiskController empty;
    CHECK(empty.writeProtectBit() == 0x00, "an empty drive did not report protected");
}

static void testHeadWritesReachTheImage()
{
    printf("Controller: bytes written by the head land in the image\n");
    MemDisk disk;
    disk.readOnly = false;

    DiskController controller;
    controller.setDisk(&disk);

    // Build the sector the drive would lay down: same header, new data.
    uint8_t replacement[CBM_SECTOR_SIZE];
    for (unsigned int i = 0; i < CBM_SECTOR_SIZE; i++) {
        replacement[i] = static_cast<uint8_t>(0xa0 + (i & 0x0f));
    }
    uint8_t encoded[GCR_SECTOR_SIZE_MAX];
    gcrEncodeSector(replacement, 18, 0, 'I', 'D', encoded);

    // The head starts at the beginning of the track, so writing the encoded
    // sector straight through lands it on sector 0.
    for (unsigned int i = 0; i < gcrSectorSizeForTrack(18); i++) {
        controller.writeGcrByte(encoded[i]);
    }

    // Nothing reaches the image until the head is done with the track.
    uint8_t before[CBM_SECTOR_SIZE];
    disk.readSector(18, 0, before);
    CHECK(memcmp(before, replacement, CBM_SECTOR_SIZE) != 0, "the image changed before any flush");

    controller.flush();

    uint8_t after[CBM_SECTOR_SIZE];
    CHECK(disk.readSector(18, 0, after), "could not read the sector back");
    CHECK(memcmp(after, replacement, CBM_SECTOR_SIZE) == 0, "the written sector did not reach the image");

    // Other sectors on the track are left alone.
    uint8_t neighbour[CBM_SECTOR_SIZE];
    disk.readSector(18, 1, neighbour);
    bool untouched = false;
    for (unsigned int i = 0; i < CBM_SECTOR_SIZE; i++) {
        if (neighbour[i] != replacement[i]) {
            untouched = true;
            break;
        }
    }
    CHECK(untouched, "writing one sector changed its neighbour");
}

static void testHeadWriteStepsFlush()
{
    printf("Controller: stepping away writes the track back on the way out\n");
    MemDisk disk;
    disk.readOnly = false;

    DiskController controller;
    controller.setDisk(&disk);

    uint8_t replacement[CBM_SECTOR_SIZE];
    memset(replacement, 0x5c, sizeof(replacement));
    uint8_t encoded[GCR_SECTOR_SIZE_MAX];
    gcrEncodeSector(replacement, 18, 0, 'I', 'D', encoded);
    for (unsigned int i = 0; i < gcrSectorSizeForTrack(18); i++) {
        controller.writeGcrByte(encoded[i]);
    }

    // Two half steps take the head to the next track, and the changes have to
    // go with it rather than being dropped.
    controller.moveHeadIn();
    controller.moveHeadIn();

    uint8_t after[CBM_SECTOR_SIZE];
    disk.readSector(18, 0, after);
    CHECK(memcmp(after, replacement, CBM_SECTOR_SIZE) == 0, "stepping away lost the written data");
}

static void testWriteRefusedOnReadOnlyImage()
{
    printf("Controller: a read only image is never written to\n");
    MemDisk disk;
    disk.readOnly = true;

    DiskController controller;
    controller.setDisk(&disk);

    uint8_t original[CBM_SECTOR_SIZE];
    disk.readSector(18, 0, original);

    uint8_t replacement[CBM_SECTOR_SIZE];
    memset(replacement, 0x77, sizeof(replacement));
    uint8_t encoded[GCR_SECTOR_SIZE_MAX];
    gcrEncodeSector(replacement, 18, 0, 'I', 'D', encoded);
    for (unsigned int i = 0; i < gcrSectorSizeForTrack(18); i++) {
        controller.writeGcrByte(encoded[i]);
    }
    controller.flush();

    uint8_t after[CBM_SECTOR_SIZE];
    disk.readSector(18, 0, after);
    CHECK(memcmp(after, original, CBM_SECTOR_SIZE) == 0, "a read only image was written to");
}

static void testGarbledTrackIsNotWrittenBack()
{
    printf("Controller: a garbled track does not scribble over the image\n");
    MemDisk disk;
    disk.readOnly = false;

    DiskController controller;
    controller.setDisk(&disk);

    uint8_t original[CBM_SECTOR_SIZE];
    disk.readSector(18, 0, original);

    // Write noise over the start of the track, wrecking the header and the
    // data block. Nothing recognisable is there, so nothing should be written
    // back rather than a wrong guess landing on a real sector.
    for (unsigned int i = 0; i < gcrSectorSizeForTrack(18); i++) {
        controller.writeGcrByte(static_cast<uint8_t>(0x33));
    }
    controller.flush();

    uint8_t after[CBM_SECTOR_SIZE];
    disk.readSector(18, 0, after);
    CHECK(memcmp(after, original, CBM_SECTOR_SIZE) == 0, "a garbled track overwrote a real sector");
}

static void testSpeedZones()
{
    printf("Controller: speed zone follows the track number\n");
    MemDisk        disk;
    DiskController controller;
    controller.setDisk(&disk);

    struct {
        unsigned int track;
        uint8_t      zone;
    } expected[] = {{1, 3}, {17, 3}, {18, 2}, {24, 2}, {25, 1}, {30, 1}, {31, 0}, {35, 0}};

    for (unsigned int i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
        // Walk the head to the wanted track.
        while (controller.currentTrack() > expected[i].track) controller.moveHeadOut();
        while (controller.currentTrack() < expected[i].track) controller.moveHeadIn();
        CHECK(controller.speedZone() == expected[i].zone, "track %u gave zone %u, expected %u", expected[i].track,
              controller.speedZone(), expected[i].zone);
    }
}

static void testStepperPhaseIsAbsolute()
{
    printf("Drive: each stepper phase holds the head on fixed half tracks, as on hardware\n");
    MemDisk   disk;
    Drive1541 drive;
    IecLines  lines;
    drive.setLines(&lines);
    drive.setDisk(&disk);
    drive.reset();
    CHECK(drive.disk().currentHalfTrack() == 36, "head did not start on track 18");

    // The DOS writes port B before it sets the DDR. The pins it leaves as
    // inputs float high, so the motor line and both phase lines are up, and
    // the head is pulled from 18 to 18.5. VICE does the same.
    drive.setMem(0x1c00, 0x00);
    CHECK(drive.disk().currentHalfTrack() == 37, "floating phase lines did not pull the head to 18.5");
    // With the DDR set the motor is off, and the stepper with it.
    drive.setMem(0x1c02, 0x6f);
    CHECK(drive.disk().currentHalfTrack() == 37, "the head moved with the motor off");
    // The motor on with phase 0 pulls the head to the next phase 0 position.
    drive.setMem(0x1c00, 0x04);
    CHECK(drive.disk().currentHalfTrack() == 38, "phase 0 did not hold the head on track 19");

    // Stepping out from there, the DOS reaches track 18 on phase 2.
    drive.setMem(0x1c00, 0x07);
    drive.setMem(0x1c00, 0x06);
    CHECK(drive.disk().currentHalfTrack() == 36, "two steps out did not reach track 18");

    // A loader that writes the phase it works out from the track, as
    // Bitfire does, must find the head where it thinks it is: phase 2 on
    // track 18 moves nothing, and two steps out from it reach track 17.
    drive.setMem(0x1c00, 0x06);
    CHECK(drive.disk().currentHalfTrack() == 36, "rewriting the phase the head is on moved it");
    drive.setMem(0x1c00, 0x05);
    drive.setMem(0x1c00, 0x04);
    CHECK(drive.disk().currentHalfTrack() == 34, "stepping out from phase 2 did not reach track 17");
}

// The 1541 decodes only A15 and the bottom 13 address lines: below $8000
// each 8K holds the RAM, VIA 1 and VIA 2, and $0800-$17FF holds nothing.
// VICE, src/drive/iec/memiec.c; VICE testprogs drive/openbus.
static void testDriveMemoryMap()
{
    printf("Drive: RAM and VIAs repeat every 8K, $0800-$17FF is empty\n");
    Drive1541 drive;
    IecLines  lines;
    drive.setLines(&lines);

    drive.setMem(0x0000, 0x42);
    CHECK(drive.getMem(0x0000) == 0x42, "RAM did not hold a byte");
    CHECK(drive.getMem(0x2000) == 0x42, "RAM did not appear again at $2000");
    CHECK(drive.getMem(0x6000) == 0x42, "RAM did not appear again at $6000");
    drive.setMem(0x47ff, 0x99);
    CHECK(drive.getMem(0x07ff) == 0x99, "a write to $47ff did not reach the top of RAM");

    // Nothing at $0800-$17FF: a write there changes no RAM.
    drive.setMem(0x0800, 0x11);
    drive.setMem(0x1000, 0x22);
    CHECK(drive.getMem(0x0000) == 0x42, "a write to $0800 or $1000 reached the RAM");

    // VIA 1 answers across its whole quarter, VIA 2 across the next, and
    // both again in every 8K.
    drive.setMem(0x1803, 0x5a);  // DDRA
    CHECK(drive.getMem(0x1903) == 0x5a, "VIA 1 did not mirror at $1903");
    CHECK(drive.getMem(0x3803) == 0x5a, "VIA 1 did not appear again at $3803");
    drive.setMem(0x5c03, 0x3c);
    CHECK(drive.getMem(0x1c03) == 0x3c, "a write to $5c03 did not reach VIA 2");
    CHECK(drive.getMem(0x1d03) == 0x3c, "VIA 2 did not mirror at $1d03");

    // With no ROM the drive reports itself unusable rather than running wild.
    CHECK(!drive.ready(), "a drive with no ROM claimed to be ready");
    CHECK(drive.getMem(0xc000) == 0, "unmapped ROM space returned something");
}

/* ------------------------------------------------- running the drive CPU -- */

// The real DOS ROM is copyrighted and not shipped, so the drive CPU could not
// be run at all in the tests. It does not need the real one: a handful of
// hand assembled instructions in a ROM image is enough to drive the whole
// stack, the reset vector, the memory map, both VIAs, the bus lines and the
// head.
//
// The program below waits for ATN, acknowledges it, reads four bytes off the
// head into zero page, then parks itself:
//
//      C000  78         sei
//      C001  a2 ff      ldx #$ff
//      C003  9a         txs
//      C004  a9 1a      lda #$1a       ; DATA, CLK and ATNA are outputs
//      C006  8d 02 18   sta $1802      ; VIA 1 DDRB
//      C009  a9 00      lda #$00
//      C00b  8d 00 18   sta $1800      ; release everything
//      C00e  ad 00 18   lda $1800      ; wait_atn: read port B
//      C011  29 80      and #$80       ; ATN reads as a one when low
//      C013  f0 f9      beq wait_atn
//      C015  a9 10      lda #$10       ; acknowledge by raising ATNA
//      C017  8d 00 18   sta $1800
//      C01a  a2 00      ldx #$00
//      C01c  ad 01 1c   lda $1c01      ; read_loop: VIA 2 port A is the head
//      C01f  9d 00 00   sta $0000,x
//      C022  e8         inx
//      C023  e0 04      cpx #$04
//      C025  d0 f5      bne read_loop
//      C027  a9 42      lda #$42       ; leave a marker so the test can tell
//      C029  8d 10 00   sta $0010
//      C02c  4c 2c c0   done: jmp done
static void buildTestRom(uint8_t* rom)
{
    memset(rom, 0xff, Drive1541::ROM_SIZE);

    static const uint8_t program[] = {
        0x78,              // sei
        0xa2, 0xff,        // ldx #$ff
        0x9a,              // txs
        0xa9, 0x1a,        // lda #$1a
        0x8d, 0x02, 0x18,  // sta $1802
        0xa9, 0x00,        // lda #$00
        0x8d, 0x00, 0x18,  // sta $1800
        0xad, 0x00, 0x18,  // lda $1800
        0x29, 0x80,        // and #$80
        0xf0, 0xf9,        // beq -7
        0xa9, 0x10,        // lda #$10
        0x8d, 0x00, 0x18,  // sta $1800
        0xa2, 0x00,        // ldx #$00
        0xad, 0x01, 0x1c,  // lda $1c01
        0x9d, 0x00, 0x00,  // sta $0000,x
        0xe8,              // inx
        0xe0, 0x04,        // cpx #$04
        0xd0, 0xf5,        // bne -11
        0xa9, 0x42,        // lda #$42
        0x8d, 0x10, 0x00,  // sta $0010
        0x4c, 0x2c, 0xc0,  // jmp $c02c
    };
    memcpy(rom, program, sizeof(program));

    // Reset vector at $fffc, which is the top of the ROM.
    rom[Drive1541::ROM_SIZE - 4] = 0x00;
    rom[Drive1541::ROM_SIZE - 3] = 0xc0;
}

static void testDriveCpuRuns()
{
    printf("Drive: the CPU boots, answers ATN and reads the head\n");

    static uint8_t rom[Drive1541::ROM_SIZE];
    buildTestRom(rom);

    MemDisk   disk;
    IecLines  lines;
    Drive1541 drive;

    lines.reset();
    drive.setLines(&lines);
    drive.setRom(rom);
    drive.setDisk(&disk);
    CHECK(drive.ready(), "the drive did not accept the ROM");

    drive.reset();

    // It should be spinning on the ATN check, not off in the weeds.
    drive.emulateCycles(200);
    CHECK(drive.getMem(0x0010) != 0x42, "the program finished before ATN was ever asserted");

    // Once the drive has set its direction register, releasing everything
    // leaves the bus alone.
    CHECK(!lines.dataLow(), "the drive held DATA low while idle");
    CHECK(!lines.clkLow(), "the drive held CLK low while idle");

    // The C64 asserts ATN. The acknowledge gate should pull DATA low straight
    // away, before the drive has even noticed.
    lines.c64Atn = true;
    drive.refreshIecOutputs();
    CHECK(lines.dataLow(), "DATA was not pulled low when ATN went active");

    // Now let it run: it should see ATN, acknowledge, and read the head.
    for (int i = 0; i < 100 && drive.getMem(0x0010) != 0x42; i++) {
        drive.emulateCycles(100);
    }
    CHECK(drive.getMem(0x0010) == 0x42, "the drive program never reached its marker");

    // Acknowledging released DATA again, which is how a drive reports itself
    // present and ready.
    CHECK(!lines.dataLow(), "DATA stayed low after the drive acknowledged");

    // The four bytes it read are the start of track 18, which begins with the
    // sync mark the encoder wrote.
    for (int i = 0; i < 4; i++) {
        uint8_t got = drive.getMem(static_cast<uint16_t>(i));
        CHECK(got == 0xff, "byte %d off the head was $%02x, expected a sync byte", i, got);
    }
}

// A second test ROM, this one putting the head into write mode and laying two
// bytes down:
//
//      C000  78         sei
//      C001  a2 ff      ldx #$ff
//      C003  9a         txs
//      C004  a9 ff      lda #$ff
//      C006  8d 03 1c   sta $1c03      ; VIA 2 DDRA, port A drives, so writing
//      C009  a9 ab      lda #$ab
//      C00b  8d 01 1c   sta $1c01      ; onto the track
//      C00e  a9 cd      lda #$cd
//      C010  8d 01 1c   sta $1c01
//      C013  a9 42      lda #$42
//      C015  8d 10 00   sta $0010      ; marker
//      C018  4c 18 c0   done: jmp done
static void buildWriteRom(uint8_t* rom)
{
    memset(rom, 0xff, Drive1541::ROM_SIZE);

    static const uint8_t program[] = {
        0x78,              // sei
        0xa2, 0xff,        // ldx #$ff
        0x9a,              // txs
        0xa9, 0xff,        // lda #$ff
        0x8d, 0x03, 0x1c,  // sta $1c03
        0xa9, 0xab,        // lda #$ab
        0x8d, 0x01, 0x1c,  // sta $1c01
        0xa9, 0xcd,        // lda #$cd
        0x8d, 0x01, 0x1c,  // sta $1c01
        0xa9, 0x42,        // lda #$42
        0x8d, 0x10, 0x00,  // sta $0010
        0x4c, 0x18, 0xc0,  // jmp $c018
    };
    memcpy(rom, program, sizeof(program));
    rom[Drive1541::ROM_SIZE - 4] = 0x00;
    rom[Drive1541::ROM_SIZE - 3] = 0xc0;
}

static void testDriveCpuWritesTheHead()
{
    printf("Drive: the CPU can put the head into write mode and lay bytes down\n");

    static uint8_t rom[Drive1541::ROM_SIZE];
    buildWriteRom(rom);

    MemDisk disk;
    disk.readOnly = false;

    IecLines  lines;
    Drive1541 drive;
    lines.reset();
    drive.setLines(&lines);
    drive.setRom(rom);
    drive.setDisk(&disk);
    drive.reset();

    for (int i = 0; i < 50 && drive.getMem(0x0010) != 0x42; i++) {
        drive.emulateCycles(50);
    }
    CHECK(drive.getMem(0x0010) == 0x42, "the write program never finished");

    // The head is now two bytes along. Reading the rest of the way round
    // brings it back to where the writes landed.
    DiskController& controller = drive.disk();
    for (unsigned int i = 0; i < controller.trackLength() - 2; i++) {
        controller.readGcrByte();
    }
    uint8_t first  = controller.readGcrByte();
    uint8_t second = controller.readGcrByte();
    CHECK(first == 0xab, "the first byte written was read back as $%02x", first);
    CHECK(second == 0xcd, "the second byte written was read back as $%02x", second);
}

static void testDriveCpuCycleAccounting()
{
    printf("Drive: instructions report the cycles they spent\n");

    static uint8_t rom[Drive1541::ROM_SIZE];
    buildTestRom(rom);

    IecLines  lines;
    Drive1541 drive;
    lines.reset();
    drive.setLines(&lines);
    drive.setRom(rom);
    drive.reset();

    // Every instruction has to claim at least one cycle, or the interleaving
    // against the C64 would spin without making progress.
    for (int i = 0; i < 20; i++) {
        unsigned int used = drive.stepInstruction();
        CHECK(used >= 1, "an instruction claimed %u cycles", used);
        CHECK(used <= 8, "an instruction claimed %u cycles, which is too many", used);
    }

    // Asking for a budget consumes roughly that much, give or take the
    // instruction it was in the middle of.
    unsigned int spent = drive.emulateCycles(100);
    CHECK(spent >= 100 && spent < 110, "a budget of 100 cycles spent %u", spent);
}

static void testLargeCycleBudget()
{
    printf("Drive: a cycle budget larger than a byte does not wrap\n");

    static uint8_t rom[Drive1541::ROM_SIZE];
    buildTestRom(rom);

    IecLines  lines;
    Drive1541 drive;
    lines.reset();
    drive.setLines(&lines);
    drive.setRom(rom);
    drive.reset();

    // The CPU's own cycle counter is a byte. Counting a budget in it would
    // wrap and spin forever the moment a caller asked for more than 255.
    unsigned int spent = drive.emulateCycles(5000);
    CHECK(spent >= 5000 && spent < 5010, "a budget of 5000 cycles spent %u", spent);
}

static void testDriveWithoutRom()
{
    printf("Drive: with no ROM it stays inert rather than running wild\n");

    IecLines  lines;
    Drive1541 drive;
    lines.reset();
    drive.setLines(&lines);
    drive.reset();

    CHECK(!drive.ready(), "a drive with no ROM claimed to be ready");
    // Asking it to run must not execute anything or touch the bus.
    unsigned int spent = drive.emulateCycles(50);
    CHECK(spent == 50, "a drive with no ROM did not just consume the budget");
    CHECK(!lines.dataLow() && !lines.clkLow(), "a drive with no ROM drove the bus");
}

// A drive left in a spin is not run but has its time counted, in whole trips
// round the loop, and is caught up when something looks at it. That has to
// come to exactly what running it an instruction at a time does. The program
// below spins the way the DOS does while it waits for the C64: the motor
// turning with the SO gate shut, a timer running, and a store of what is
// already there inside the loop.
//
//      C000  78         sei
//      C001  a2 ff      ldx #$ff
//      C003  9a         txs
//      C004  a9 1a      lda #$1a
//      C006  8d 02 18   sta $1802      ; VIA 1 DDRB
//      C009  a9 00      lda #$00
//      C00b  8d 00 18   sta $1800      ; release the bus
//      C00e  a9 04      lda #$04
//      C010  8d 02 1c   sta $1c02      ; VIA 2 DDRB: the motor bit drives
//      C013  8d 00 1c   sta $1c00      ; motor on
//      C016  a9 40      lda #$40
//      C018  8d 0b 1c   sta $1c0b      ; timer 1 free running
//      C01b  a9 00      lda #$00
//      C01d  8d 04 1c   sta $1c04
//      C020  a9 03      lda #$03
//      C022  8d 05 1c   sta $1c05      ; every $0301 cycles
//      C025  a9 33      lda #$33
//      C027  85 70      sta $70
//      C029  a9 33      spin: lda #$33
//      C02b  85 70      sta $70        ; stores what is there already
//      C02d  2c 0d 1c   bit $1c0d      ; the timer flag
//      C030  ad 00 18   lda $1800
//      C033  29 80      and #$80       ; ATN
//      C035  f0 f2      beq spin
//      C037  08         php
//      C038  85 20      sta $20
//      C03a  86 21      stx $21
//      C03c  84 22      sty $22
//      C03e  ad 01 1c   lda $1c01      ; where the head has got to
//      C041  85 23      sta $23
//      C043  a9 42      lda #$42
//      C045  85 10      sta $10        ; marker
//      C047  4c 47 c0   done: jmp done
static void buildSpinRom(uint8_t* rom)
{
    memset(rom, 0xff, Drive1541::ROM_SIZE);

    static const uint8_t program[] = {
        0x78, 0xa2, 0xff, 0x9a, 0xa9, 0x1a, 0x8d, 0x02, 0x18, 0xa9, 0x00, 0x8d, 0x00, 0x18, 0xa9, 0x04,
        0x8d, 0x02, 0x1c, 0x8d, 0x00, 0x1c, 0xa9, 0x40, 0x8d, 0x0b, 0x1c, 0xa9, 0x00, 0x8d, 0x04, 0x1c,
        0xa9, 0x03, 0x8d, 0x05, 0x1c, 0xa9, 0x33, 0x85, 0x70, 0xa9, 0x33, 0x85, 0x70, 0x2c, 0x0d, 0x1c,
        0xad, 0x00, 0x18, 0x29, 0x80, 0xf0, 0xf2, 0x08, 0x85, 0x20, 0x86, 0x21, 0x84, 0x22, 0xad, 0x01,
        0x1c, 0x85, 0x23, 0xa9, 0x42, 0x85, 0x10, 0x4c, 0x47, 0xc0,
    };
    memcpy(rom, program, sizeof(program));
    rom[Drive1541::ROM_SIZE - 4] = 0x00;
    rom[Drive1541::ROM_SIZE - 3] = 0xc0;
}

// The drive with its program counter and registers in view.
class OpenDrive : public Drive1541 {
   public:
    uint16_t pcNow() const
    {
        return pc;
    }
    uint32_t regs() const
    {
        return static_cast<uint32_t>(a | (x << 8) | (y << 16) | (sp << 24));
    }
    uint8_t flags() const
    {
        return static_cast<uint8_t>(cflag | (zflag << 1) | (iflag << 2) | (vflag << 6) | (nflag << 7));
    }
};

// Runs `rom` on two drives, one stepped and one paid the way CPUC64 pays
// it, and checks they agree at every line end and in RAM at the end. With
// `wantSpin` the loop has to have been taken for a spin at some point, and
// without it never.
static void checkSpinMatchesStepping(uint8_t* rom, bool wantSpin)
{
    // One drive run the old way, an instruction at a time whenever it is
    // owed, and one run the way CPUC64 runs it now: left alone while it
    // spins, then caught up at the end of each line and before the C64
    // touches the bus.
    MemDisk   disk;
    IecLines  linesA, linesB;
    OpenDrive stepped, deferred;
    IecLines* lines[2]  = {&linesA, &linesB};
    OpenDrive* drives[2] = {&stepped, &deferred};
    for (int i = 0; i < 2; i++) {
        lines[i]->reset();
        drives[i]->setLines(lines[i]);
        drives[i]->setRom(rom);
        drives[i]->setDisk(&disk);
        drives[i]->reset();
    }

    int      debtA = 0, debtB = 0, undue = 0;
    uint32_t seed  = 12345;
    bool     spun = false, mismatch = false, vSet = false, vClear = false;
    auto     compare = [&](int line, const char* where) {
        if (mismatch) return;
        if ((stepped.pcNow() != deferred.pcNow()) || (stepped.regs() != deferred.regs()) ||
            (stepped.flags() != deferred.flags()) || (debtA != debtB) ||
            (stepped.headPosForProbe() != deferred.headPosForProbe()) ||
            (stepped.getMem(0x1c0d) != deferred.getMem(0x1c0d))) {
            mismatch = true;
            CHECK(false, "line %d, %s: pc $%04x/$%04x, regs %08x/%08x, flags %02x/%02x, debt %d/%d, head %u/%u", line,
                  where, stepped.pcNow(), deferred.pcNow(), stepped.regs(), deferred.regs(), stepped.flags(),
                  deferred.flags(), debtA, debtB, stepped.headPosForProbe(), deferred.headPosForProbe());
        }
    };
    for (int line = 0; line < 400 && !mismatch; line++) {
        // The C64 asserts ATN part way through, the way a write to $DD00
        // does: the drive is brought up to that cycle first.
        bool atnLine = (line == 300);
        for (int c = 0; c < 63;) {
            // A C64 instruction of 2 to 7 cycles. Before it, at the top of
            // CPUC64's loop, the drive is paid unless it is spinning.
            undue = 0;
            while (debtA > 0) debtA -= static_cast<int>(stepped.stepInstruction());
            if ((debtB > 0) && !deferred.spinning()) debtB = deferred.catchUp(debtB);
            spun = spun || deferred.spinning();

            seed            = seed * 1103515245u + 12345u;
            if (((seed >> 8) & 3) == 0) {
                // Now and then something looks at the drive mid-line, the
                // way the BA stall or a bus access does, and it is paid in
                // full there: a short payment, which can land before the
                // trip's next BIT as well as after it.
                debtB = deferred.catchUp(debtB);
                compare(line, "mid-line");
            }
            unsigned int len = 2 + ((seed >> 16) % 6);
            if (atnLine && (c >= 30)) {
                atnLine = false;
                // syncDrive(): first what is owed, then into the instruction.
                debtB = deferred.catchUp(debtB);
                for (int i = 0; i < 2; i++) {
                    int& debt = (i == 0) ? debtA : debtB;
                    while (debt + 3 >= static_cast<int>(drives[i]->nextLength())) {
                        debt -= static_cast<int>(drives[i]->stepInstruction());
                    }
                    lines[i]->c64Atn = true;
                    drives[i]->refreshIecOutputs();
                }
                deferred.spinBreak();
            }
            c     += len;
            debtA += len;
            debtB += len;
            undue += len;
        }
        // The end of the line: what was owed short of the last instruction,
        // then the timers.
        debtB = deferred.catchUp(debtB - undue) + undue;
        stepped.countTimers(63);
        deferred.countTimers(63);
        if (line < 300) {
            vSet   = vSet || ((stepped.flags() & 0x40) != 0);
            vClear = vClear || ((stepped.flags() & 0x40) == 0);
        }
        compare(line, "line end");
    }
    if (wantSpin) {
        CHECK(spun, "the loop was never taken for a spin");
    } else {
        CHECK(!spun, "a loop that reads V was taken for a spin");
    }
    if (rom[0x17] == 0xee) {
        // With the gate open the bytes from the head have to have reached V,
        // or the test says nothing about working it out.
        CHECK(vSet && vClear, "V never changed in the loop (set %d, clear %d)", vSet, vClear);
    }
    CHECK(stepped.getMem(0x0010) == 0x42, "the program never saw ATN");
    for (uint16_t addr = 0; addr < Drive1541::RAM_SIZE; addr++) {
        if (stepped.getMem(addr) != deferred.getMem(addr)) {
            CHECK(false, "drive RAM differs at $%04x", addr);
            break;
        }
    }
}

static void testSpinPaidInOneGo()
{
    printf("Drive: a spin paid in one go ends where stepping it does\n");

    static uint8_t rom[Drive1541::ROM_SIZE];
    buildSpinRom(rom);
    checkSpinMatchesStepping(rom, true);
}

// The same with the motor turning and the SO gate open, the way Sparkle and
// Edge of Disgrace's loader wait: a byte passing under the head sets V on its
// own, so V at the landing has to be worked out from the last BIT or CLV and
// the bytes after it. The C64 instructions of random length land the drive
// before, inside and after the BIT. The loop at C02E is run four ways: as
// below; with the first two NOPs a CLV and a NOP, so there are two writers;
// with them a BIT $70, a writer that sets V, since $70 holds $73; and with
// them a BVC *+2, which reads V and must keep the loop from ever counting as
// a spin.
//
//      C000  78         sei
//      C001  a2 ff      ldx #$ff
//      C003  9a         txs
//      C004  a9 1a      lda #$1a
//      C006  8d 02 18   sta $1802      ; VIA 1 DDRB
//      C009  a9 00      lda #$00
//      C00b  8d 00 18   sta $1800      ; release the bus
//      C00e  a9 04      lda #$04
//      C010  8d 02 1c   sta $1c02      ; VIA 2 DDRB: the motor bit drives
//      C013  8d 00 1c   sta $1c00      ; motor on
//      C016  a9 ee      lda #$ee
//      C018  8d 0c 1c   sta $1c0c      ; PCR: the SO gate open
//      C01b  a9 40      lda #$40
//      C01d  8d 0b 1c   sta $1c0b      ; timer 1 free running
//      C020  a9 00      lda #$00
//      C022  8d 04 1c   sta $1c04
//      C025  a9 03      lda #$03
//      C027  8d 05 1c   sta $1c05      ; every $0301 cycles
//      C02a  a9 73      lda #$73
//      C02c  85 70      sta $70
//      C02e  a9 73      spin: lda #$73
//      C030  85 70      sta $70
//      C032  ea         nop            ; or clv, or bit $70, or bvc *+2
//      C033  ea         nop
//      C034  2c 00 18   bit $1800      ; V from the bus port, which is clear
//      C037  ea         nop
//      C038  ea         nop
//      C039  ad 00 18   lda $1800
//      C03c  29 80      and #$80       ; ATN
//      C03e  f0 ee      beq spin
//      C040  08         php
//      C041  85 20      sta $20
//      C043  86 21      stx $21
//      C045  84 22      sty $22
//      C047  ad 01 1c   lda $1c01      ; where the head has got to
//      C04a  85 23      sta $23
//      C04c  a9 42      lda #$42
//      C04e  85 10      sta $10        ; marker
//      C050  4c 50 c0   done: jmp done
static void testSpinWithGateOpen()
{
    printf("Drive: a spin with the SO gate open ends where stepping it does\n");

    static const uint8_t program[] = {
        0x78, 0xa2, 0xff, 0x9a, 0xa9, 0x1a, 0x8d, 0x02, 0x18, 0xa9, 0x00, 0x8d, 0x00, 0x18, 0xa9, 0x04,
        0x8d, 0x02, 0x1c, 0x8d, 0x00, 0x1c, 0xa9, 0xee, 0x8d, 0x0c, 0x1c, 0xa9, 0x40, 0x8d, 0x0b, 0x1c,
        0xa9, 0x00, 0x8d, 0x04, 0x1c, 0xa9, 0x03, 0x8d, 0x05, 0x1c, 0xa9, 0x73, 0x85, 0x70, 0xa9, 0x73,
        0x85, 0x70, 0xea, 0xea, 0x2c, 0x00, 0x18, 0xea, 0xea, 0xad, 0x00, 0x18, 0x29, 0x80, 0xf0, 0xee,
        0x08, 0x85, 0x20, 0x86, 0x21, 0x84, 0x22, 0xad, 0x01, 0x1c, 0x85, 0x23, 0xa9, 0x42, 0x85, 0x10,
        0x4c, 0x50, 0xc0,
    };
    static const uint8_t variants[4][2] = {{0xea, 0xea}, {0xb8, 0xea}, {0x24, 0x70}, {0x50, 0x00}};

    static uint8_t rom[Drive1541::ROM_SIZE];
    for (int v = 0; v < 4; v++) {
        memset(rom, 0xff, sizeof(rom));
        memcpy(rom, program, sizeof(program));
        rom[0x32]                    = variants[v][0];
        rom[0x33]                    = variants[v][1];
        rom[Drive1541::ROM_SIZE - 4] = 0x00;
        rom[Drive1541::ROM_SIZE - 3] = 0xc0;
        checkSpinMatchesStepping(rom, v != 3);
    }
}

int main()
{
    testViaPorts();
    testViaTimer1();
    testViaTimer1OneShotFiresOnce();
    testViaTimerCounts();
    testViaInterruptGating();
    testLinesAreWiredAnd();
    testAtnAcknowledgeGate();
    testDriveReadsBusState();
    testHeadStepping();
    testControllerReadsTrack();
    testResetKeepsTheDisk();
    testWriteProtectSense();
    testHeadWritesReachTheImage();
    testHeadWriteStepsFlush();
    testWriteRefusedOnReadOnlyImage();
    testGarbledTrackIsNotWrittenBack();
    testSpeedZones();
    testDriveMemoryMap();
    testStepperPhaseIsAbsolute();
    testDriveCpuRuns();
    testDriveCpuWritesTheHead();
    testDriveCpuCycleAccounting();
    testLargeCycleBudget();
    testDriveWithoutRom();
    testSpinPaidInOneGo();
    testSpinWithGateOpen();

    printf("\n%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
