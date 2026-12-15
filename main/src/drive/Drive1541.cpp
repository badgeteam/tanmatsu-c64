/*
 The serial port behaviour in VIA 1, in particular the gate that pulls DATA
 low when the attention acknowledge does not match the state of ATN, follows
 Frodo's CPU1541.cpp.

 Frodo (C) 1994-1997, 2002 Christian Bauer, GPL version 2 or later.
*/
#include "Drive1541.hpp"
#include <cstring>

// VIA 1 port B, the serial bus. The bus drivers invert, so a line held low
// reads back as a one here, and writing a one pulls a line low.
static const uint8_t VIA1_DATA_IN  = 0x01;
static const uint8_t VIA1_DATA_OUT = 0x02;
static const uint8_t VIA1_CLK_IN   = 0x04;
static const uint8_t VIA1_CLK_OUT  = 0x08;
static const uint8_t VIA1_ATNA     = 0x10;
static const uint8_t VIA1_ATN_IN   = 0x80;

// VIA 2 port B, the disk hardware.
static const uint8_t VIA2_STEP_MASK = 0x03;
static const uint8_t VIA2_MOTOR     = 0x04;
static const uint8_t VIA2_LED       = 0x08;
static const uint8_t VIA2_SYNC      = 0x80;

Drive1541::Drive1541()
{
    memset(ram, 0, sizeof(ram));
}

void Drive1541::setRom(uint8_t* romImage)
{
    rom       = romImage;
    romLoaded = (romImage != nullptr);
}

void Drive1541::reset()
{
    memset(ram, 0, sizeof(ram));
    via1.reset();
    via2.reset();
    // reset() flushes anything pending before parking the head.
    controller.reset();
    lastStepperPhase = 0;
    byteReadyCycles  = 0;
    headReadThisByte = false;
    headByte         = 0;
    motorOn          = false;  // via2.reset() cleared port B
    cpuhalted        = false;
    spinState        = SPIN_NONE;
    spinCooldown     = 0;
    clk              = 0;
    opStart          = 0;
    viaClk           = 0;
    dueClk           = 0;
    updateFlagClk();

    if (lines != nullptr) {
        lines->driveClk  = false;
        lines->driveData = false;
    }

    if (romLoaded) {
        // The reset vector lives at the very top of the ROM.
        pc = static_cast<uint16_t>(rom[ROM_SIZE - 4] | (rom[ROM_SIZE - 3] << 8));
    }
    sp    = 0xFF;
    iflag = true;
}

// Works out what the drive is pulling low, and pushes it onto the shared bus.
void Drive1541::updateIecOutputs()
{
    if (lines == nullptr) return;

    // A pin left as an input floats high, as a one would, and the inverting
    // driver after it pulls the line low: a drive with DDRB clear holds
    // DATA and CLK down. VICE, src/drive/iec/via1d1541.c, which the VIA
    // calls with PRB | ~DDRB; VICE testprogs drive/viavarious via10-14.
    uint8_t out = static_cast<uint8_t>(via1.prb | ~via1.ddrb);

    bool clkOut  = (out & VIA1_CLK_OUT) != 0;
    bool dataOut = (out & VIA1_DATA_OUT) != 0;
    bool atna    = (out & VIA1_ATNA) != 0;

    // The attention acknowledge gate: DATA is pulled low whenever the
    // acknowledge does not agree with the state of ATN. That is what holds
    // DATA down until the drive has noticed an ATN it was sent.
    lines->driveClk  = clkOut;
    lines->driveData = dataOut || (atna != lines->atnLow());

    // ATN also runs to VIA 1's CA1 pin. The gate above answers the bus on its
    // own, but it is this interrupt that gets the DOS out of its idle loop to
    // find out what it was called for.
    via1.setCa1(lines->atnLow());
}

// The stepper turns through four phases; which way it went tells the head
// whether to move in or out.
void Drive1541::updateStepper(uint8_t portB)
{
    // The stepper only turns while the motor is running, and its position is
    // the head's own position rather than a phase remembered from the last
    // write: on real hardware the two cannot disagree, because the head sits
    // wherever the energised coil holds it. VICE works it out the same way
    // (src/drive/iecieee/via2d.c, store_prb):
    //
    //     old  = (current_half_track - 2) & 3
    //     step = (new - old) & 3, where 3 means -1
    //
    // So track 1 is always phase 0 and track 18 always phase 2, whatever the
    // DOS did before. Fast loaders rely on that: Bitfire writes the phase it
    // works out from the track it believes it is on, rather than stepping
    // from the phase it finds in the port. Energising the coil two places
    // round is ambiguous -- the head is pulled equally both ways -- so it
    // stays where it is.
    //
    // `portB` is what the pins carry, not the output register: a pin the
    // DDR leaves as an input floats high. Right after a reset the DOS writes
    // port B before it sets the DDR, so for a moment the motor line and both
    // phase lines are high. That pulls the head from 18 to 18.5, and the DOS
    // turning the motor on with phase 0 pulls it on to 19; the DOS finds the
    // head there on its first job and steps back to 18. VICE does the same,
    // and notes the step at power on is seen on real drives as well.
    if ((portB & VIA2_MOTOR) == 0) return;

    int newPos = portB & VIA2_STEP_MASK;
    int oldPos = static_cast<int>(controller.currentHalfTrack() - 2) & VIA2_STEP_MASK;
    int step   = (newPos - oldPos) & VIA2_STEP_MASK;
    if (step == 3) step = -1;

    if (step == 1) {
        controller.moveHeadIn();
    } else if (step == -1) {
        controller.moveHeadOut();
    }
}

uint8_t Drive1541::readVia1(uint8_t reg)
{
    // Read as inputs, the three output pins float high.
    uint8_t input = VIA1_DATA_OUT | VIA1_CLK_OUT | VIA1_ATNA;
    if (lines != nullptr) {
        if (lines->dataLow()) input |= VIA1_DATA_IN;
        if (lines->clkLow()) input |= VIA1_CLK_IN;
        if (lines->atnLow()) input |= VIA1_ATN_IN;
    }
    // Port B bits 5 and 6 are the device address jumpers; both low is
    // device 8. Port B is also the serial bus, which the drive polls far
    // more than anything else, so it skips the register switch.
    if ((reg & 0x0f) == Via6522::REG_PRB) {
        if (via1.acr & 0x80) syncTimers();  // PB7 is timer 1's
        return via1.readPrb(input);
    }
    // The flags only change at a line end, where countTimers() watches them;
    // anything else read might move between two trips round a spin.
    if ((spinState != SPIN_NONE) && ((reg & 0x0f) != Via6522::REG_IFR)) spinImpure();
    if (isTimerReg(reg)) syncTimers();
    return via1.read(reg, 0xff, input);
}

uint8_t Drive1541::readVia2(uint8_t reg)
{
    // Only the flags stay put between two line ends; the head and the sync
    // line move with the disk.
    if ((spinState != SPIN_NONE) && ((reg & 0x0f) != Via6522::REG_IFR)) spinImpure();
    switch (reg & 0x0f) {
        case Via6522::REG_PRA:
        case Via6522::REG_PRA_NH:
            // Port A is the head. The byte sits there until the next one
            // arrives, so reading the port again inside the same byte time
            // hands back the same byte rather than pulling the next one off
            // the track. Letting every read take a byte lets the head outrun
            // the disk: the DOS polls this port while it hunts for a sync
            // mark, far faster than bytes actually arrive, and the head then
            // races past every other sector.
            if (!headReadThisByte) {
                headReadThisByte = true;
                headByte         = controller.readGcrByte();
            }
            return headByte;

        case Via6522::REG_PRB: {
            // Sync is active low, and the write protect sense sits alongside.
            // The output pins, stepper, motor, LED and density, read as ones
            // when left as inputs. VICE, src/drive/iecieee/via2d.c.
            uint8_t input = static_cast<uint8_t>(controller.writeProtectBit() | 0x6f);
            if (!controller.syncFound()) input |= VIA2_SYNC;
            if (via2.acr & 0x80) syncTimers();  // PB7 is timer 1's
            return via2.read(reg, 0xff, input);
        }

        default:
            if (isTimerReg(reg)) syncTimers();
            return via2.read(reg, 0xff, 0xff);
    }
}

void Drive1541::writeVia1(uint8_t reg, uint8_t value)
{
    bool timer = isTimerReg(reg);
    if (timer) syncTimers();
    via1.write(reg, value);
    if (timer) updateFlagClk();
    uint8_t r = reg & 0x0f;
    if (r == Via6522::REG_PRB || r == Via6522::REG_DDRB) {
        updateIecOutputs();
    }
}

void Drive1541::writeVia2(uint8_t reg, uint8_t value)
{
    uint8_t r = reg & 0x0f;

    // Port A is the head. With the port driving, writing it puts a byte onto
    // the track; the drive only ever drives the whole port, since the head
    // reads or writes a byte at a time and nothing else is wired to it.
    if ((r == Via6522::REG_PRA || r == Via6522::REG_PRA_NH) && via2.ddra == 0xff) {
        controller.writeGcrByte(value);
    }

    bool timer = isTimerReg(reg);
    if (timer) syncTimers();
    via2.write(reg, value);
    if (timer) updateFlagClk();

    if (r == Via6522::REG_PRB || r == Via6522::REG_DDRB) {
        updateStepper(static_cast<uint8_t>(via2.prb | ~via2.ddrb));

        // The motor stopping is the drive saying it has finished with this
        // track, so anything written gets pushed out rather than waiting for
        // the head to step.
        motorOn = (via2.prb & via2.ddrb & VIA2_MOTOR) != 0;
        if (!motorOn) {
            controller.flush();
        }
    }
}

// The 1541 decodes A15 and the bottom 13 address lines only. The ROM fills
// $8000-$FFFF, 16K twice. Below that each 8K holds the 2K of RAM at $0000,
// VIA 1 at $1800 and VIA 2 at $1C00, and nothing at $0800-$17FF. VICE,
// src/drive/iec/memiec.c; VICE testprogs drive/openbus checks it.
uint8_t Drive1541::getMem(uint16_t addr)
{
    if (addr >= 0x8000) {
        return (rom != nullptr) ? rom[addr & 0x3fff] : 0;
    }
    uint16_t at = addr & 0x1fff;
    if (at < 0x0800) {
        return ram[at];
    }
    if (at >= 0x1c00) {
        return readVia2(static_cast<uint8_t>(at & 0x0f));
    }
    if (at >= 0x1800) {
        return readVia1(static_cast<uint8_t>(at & 0x0f));
    }
    // A read of nothing gets what was last on the bus: the high byte of the
    // operand, read the cycle before; or, for an indexed read that crossed a
    // page, the byte its dummy read one page lower fetched.
    uint8_t col     = curopcode & 0x1f;
    bool    indexed = (col == 0x11) || (col == 0x13) || (col == 0x19) || (col == 0x1b) || (col >= 0x1c);
    if (indexed && pagecrossed) {
        uint16_t first = static_cast<uint16_t>(at - 0x100);
        if (first < 0x0800) return ram[first];
    }
    return operandHigh();
}

void Drive1541::setMem(uint16_t addr, uint8_t val)
{
    uint16_t at = addr & 0x1fff;
    bool     inRam = (addr < 0x8000) && (at < 0x0800);
    // A spin may store, as long as what it stores is there already.
    if ((spinState != SPIN_NONE) && (!inRam || (ram[at] != val))) spinImpure();
    if (addr >= 0x8000) return;  // ROM
    if (inRam) {
        ram[at] = val;
        return;
    }
    if (at >= 0x1c00) {
        writeVia2(static_cast<uint8_t>(at & 0x0f), val);
        return;
    }
    if (at >= 0x1800) {
        writeVia1(static_cast<uint8_t>(at & 0x0f), val);
        return;
    }
    // Nothing else takes a write.
}

// A timer read or written part way through a line sees the cycles the drive
// has run so far in it, not the count at the line's start; and a write there
// does not have the whole line counted off the value it loads at the end of
// it. VICE testprogs drive/viavarious read the timers in tight loops.
void Drive1541::syncTimersTo(uint32_t t)
{
    int32_t behind = static_cast<int32_t>(t - viaClk);
    if (behind <= 0) return;
    viaClk = t;
    via1.countTimers(static_cast<unsigned int>(behind));
    via2.countTimers(static_cast<unsigned int>(behind));
    updateFlagClk();
}

void Drive1541::countTimers(unsigned int cycles)
{
    uint8_t ifr1 = via1.ifr;
    uint8_t ifr2 = via2.ifr;
    // Up to where the drive has run, which may be an instruction short of or
    // past the line end; its next access, or the next line end, counts the
    // rest. Only a drive with nothing to run follows the line.
    dueClk += cycles;
    syncTimersTo((romLoaded && !cpuhalted) ? clk : dueClk);
    // A spin reads the flags, and may be waiting for this very one.
    if ((via1.ifr != ifr1) || (via2.ifr != ifr2)) spinBreak();
}

void Drive1541::refreshIecOutputs()
{
    updateIecOutputs();
}

unsigned int Drive1541::stepInstruction()
{
    if (!romLoaded) return 1;

    // Sampled before the interrupt check, not after: taking an interrupt costs
    // seven cycles of its own and the head has to turn for those too.
    uint8_t before = numofcycles;

    // A timer raising its flag now, not at the line end.
    if (static_cast<int32_t>(clk - flagClk) >= 0) {
        uint8_t ifr1 = via1.ifr;
        uint8_t ifr2 = via2.ifr;
        syncTimersTo(clk);
        if ((via1.ifr != ifr1) || (via2.ifr != ifr2)) spinBreak();
    }

    // An interrupt from either VIA wakes the drive.
    if (!iflag && (via1.irqAsserted() || via2.irqAsserted())) {
        spinImpure();
        setPCToIntVec(static_cast<uint16_t>(fetchOpcode(0xfffe) | (fetchOpcode(0xffff) << 8)), false);
    }

    uint16_t at = pc;
    opStart     = clk + static_cast<uint8_t>(numofcycles - before);
    uint8_t  op = fetchOpcode(pc++);
    execute(op);
    if (spinState == SPIN_PROBE) {
        // What the instruction made of V by itself, before a byte from the
        // head can set it. A probe never has more than SPIN_MAX - 1 steps here.
        spinPoints[spinSteps].op     = op;
        spinPoints[spinSteps].vAfter = vflag;
    }
    uint8_t used = static_cast<uint8_t>(numofcycles - before);
    if (used == 0) used = 1;
    clk += used;

    countByteReady(used);

    if (spinState != SPIN_NONE) {
        spinTrack(used);
    } else if (static_cast<uint16_t>(at - pc) <= 32) {
        // A jump a short way back, or onto itself: perhaps a spin.
        if (spinCooldown == 0) {
            spinBegin();
        } else {
            spinCooldown--;
        }
    }
    return used;
}

void Drive1541::spinBegin()
{
    spinState  = SPIN_PROBE;
    spinTop    = pc;
    spinHigh   = pc;
    spinSteps  = 0;
    spinCycles = 0;
    spinIfr1   = via1.ifr;
    spinIfr2   = via2.ifr;
    spinSave(spinPoints[0]);
    spinPoints[0].at = 0;
}

// Called after every instruction while a probe or a spin is under way. The
// accesses themselves are checked as they are made, in getMem() and setMem().
void Drive1541::spinTrack(unsigned int used)
{
    if (spinState == SPIN_VALID) {
        // It only leaves the loop if something it reads changed, and that
        // should have ended the spin already; this is the backstop.
        if ((pc < spinTop) || (pc > spinHigh)) spinState = SPIN_NONE;
        return;
    }

    spinCycles += used;
    spinSteps++;
    if (pc != spinTop) {
        // Each instruction once only, so where the drive is says where in
        // the trip it is.
        bool seen = (spinSteps >= SPIN_MAX) || (pc < spinTop) || (spinCycles > 64);
        for (unsigned int i = 1; !seen && (i < spinSteps); i++) {
            seen = (spinPoints[i].pc == pc);
        }
        if (seen) {
            spinImpure();
            return;
        }
        if (pc > spinHigh) spinHigh = pc;
        spinSave(spinPoints[spinSteps]);
        spinPoints[spinSteps].at = static_cast<uint8_t>(spinCycles);
        return;
    }

    // Back at the top after one trip. It goes round the same way again only
    // if it starts from the same state. The head's byte clock, which runs for
    // every cycle skipped, reaches the overflow flag only with the motor
    // turning and the SO gate open; then V is left out of the comparison,
    // and the trip must neither read V nor leave it to chance.
    bool soOpen   = motorOn && ((via2.pcr & 0x0e) == 0x0e);
    spinFlagMask  = soOpen ? 0xbf : 0xff;
    bool same     = spinSame(spinPoints[0]) && (via1.ifr == spinIfr1) && (via2.ifr == spinIfr2);
    bool irqDue   = !iflag && (via1.irqAsserted() || via2.irqAsserted());
    if (same && !irqDue && (!soOpen || spinVSafe()) && (spinCycles <= 64)) {
        spinState = SPIN_VALID;
    } else {
        spinImpure();
    }
}

// Whether a trip with the SO gate open can be skipped: nothing in it reads V,
// and V is set at least once by an instruction that ignores the old value,
// so what V holds anywhere in the trip can be worked out.
bool Drive1541::spinVSafe() const
{
    bool sets = false;
    for (unsigned int i = 0; i < spinSteps; i++) {
        uint8_t op = spinPoints[i].op;
        if (spinSetsV(op)) {
            sets = true;
        } else if (spinTouchesV(op)) {
            return false;
        }
    }
    return sets;
}

// Pays `debt` cycles of a spin by putting the drive where running it would
// have left it: on the first instruction that starts once the debt is paid,
// with the registers it had there. Returns what is left, zero or below; or,
// if the drive is not as the probe saw it there, ends the spin and returns
// the debt unchanged.
int Drive1541::spinSkip(int owed)
{
    unsigned int from = 0;
    while ((from < spinSteps) && (spinPoints[from].pc != pc)) from++;
    if ((from == spinSteps) || !spinSame(spinPoints[from])) {
        spinState = SPIN_NONE;
        return owed;
    }

    // Not past a timer raising its flag: the trip may read it, or take the
    // interrupt. Short of it by the longest instruction, the rest is stepped.
    int room = static_cast<int32_t>(flagClk - clk) - 8;
    if (room <= 0) return owed;
    int debt  = (owed < room) ? owed : room;
    int extra = owed - debt;

    // Counted from the top of the trip, the drive stops at the first
    // instruction boundary at or past `target`.
    unsigned int target = spinPoints[from].at + static_cast<unsigned int>(debt);
    unsigned int trips  = (target - 1) / spinCycles;
    unsigned int within = target - trips * spinCycles;  // 1 to spinCycles
    unsigned int to     = 1;
    while ((to < spinSteps) && (spinPoints[to].at < within)) to++;
    unsigned int reach = (to < spinSteps) ? spinPoints[to].at : spinCycles;
    if (to == spinSteps) to = 0;
    unsigned int cycles = trips * spinCycles + reach - spinPoints[from].at;

    const SpinPoint& point = spinPoints[to];
    bool vBefore = vflag;
    pc = point.pc;
    a  = point.a;
    x  = point.x;
    y  = point.y;
    sp = point.sp;
    sr = point.sr;
    cflag = (point.flags & 0x01) != 0;
    zflag = (point.flags & 0x02) != 0;
    iflag = (point.flags & 0x04) != 0;
    dflag = (point.flags & 0x08) != 0;
    bflag = (point.flags & 0x10) != 0;
    vflag = (point.flags & 0x40) != 0;
    nflag = (point.flags & 0x80) != 0;

    // Only the difference is used, so wrapping does no harm.
    numofcycles = static_cast<uint8_t>(numofcycles + cycles);
    clk += cycles;
    if (spinFlagMask == 0xff) {
        countByteReady(cycles);
        return debt - static_cast<int>(cycles) + extra;
    }

    // The SO gate is open. V is what the last BIT or CLV before `to` left,
    // with any byte that came round after it; or, if that writer starts
    // before the skipped cycles, what V was here with the bytes since. The
    // byte clock is run up to the writer, V is set, and the rest is run, the
    // way stepping would: a byte inside the writer's own cycles lands after
    // it. The search ends, since spinVSafe() found a writer.
    unsigned int w = to;
    do {
        w = ((w == 0) ? spinSteps : w) - 1;
    } while (!spinSetsV(spinPoints[w].op));
    unsigned int wAt  = spinPoints[w].at;
    unsigned int back = (wAt < reach) ? reach - wAt : reach + spinCycles - wAt;  // the writer's start to the landing
    if (back <= cycles) {
        countByteReady(cycles - back);
        vflag = spinPoints[w].vAfter;
        countByteReady(back);
    } else {
        vflag = vBefore;
        countByteReady(cycles);
    }
    return debt - static_cast<int>(cycles) + extra;
}

// The head shifts a bit at a time and the controller pulses BYTE READY on
// every eighth one. That line is wired to the 6502's SO pin, which sets the
// overflow flag from outside the instruction stream, and it is the only way
// the DOS knows a byte has arrived: it waits with "BVC *", clears the flag
// with CLV and then reads the head. Without it the drive sits in that branch
// forever the first time it touches the disk, which is exactly what a LOAD
// does once the command has been sent.
void Drive1541::byteReady()
{
    // One byte is eight bit cells, and the bit rate is what the speed zone
    // selects: the outer tracks hold more, so their bytes come round sooner.
    unsigned int perByte = controller.cyclesPerByte();

    while (byteReadyCycles >= perByte) {
        byteReadyCycles -= perByte;
        // A byte the DOS never collected still passes under the head.
        if (!headReadThisByte) controller.rotate();
        headReadThisByte = false;

        // BYTE READY only reaches the SO pin while the DOS holds the gate
        // open. That gate is VIA 2's CA2, which the peripheral control
        // register drives high with bits 3 to 1 set; the DOS opens it around
        // the few instructions that take a byte off the head and shuts it
        // again straight after, because an overflow flag arriving unasked
        // ruins every other branch it makes. The gate stops the flag, not the
        // disk: the motor keeps turning either way, and stopping the rotation
        // with it means a sync mark never comes round and every read ends in
        // "no sync found".
        //
        // The hardware also holds the shift register while a sync mark is
        // passing, so no byte is ever handed over from inside one. That is
        // what makes the first byte after a sync the header mark the DOS
        // compares against.
        if ((via2.pcr & 0x0e) == 0x0e && !controller.syncFound()) vflag = true;
    }
}

unsigned int Drive1541::emulateCycles(unsigned int cycles)
{
    if (!romLoaded) return cycles;

    // numofcycles is only a byte, so the budget is counted separately: a
    // caller asking for more than 255 cycles would otherwise wrap and spin.
    unsigned int spent = 0;
    while (spent < cycles) {
        spent += stepInstruction();
    }
    return spent;
}

void Drive1541::run()
{
    // The drive is stepped from the C64's loop rather than running a loop of
    // its own, so there is nothing to do here.
}
