// What a program reads back from the SID: OSC3, ENV3 and the bus value.
//
// SidReadback skips the cycles in which the chip only counts. The fuzz test
// here checks that skipping against clocking every cycle, reSIDfp's way, over
// random writes at random times, and every piece of state has to agree. That
// says nothing about whether both are right, so the rest checks values the
// chip is known to give. The filter tests check the sound itself: a low-pass
// keeps a tone below its cutoff and drops one above, a high-pass the other
// way round.
//
//     make -C main/src/test sid

#include <stdio.h>

#include <math.h>

#include <random>

#include "sid/SidReadback.hpp"
#include "sid/sid.hpp"

static int failures = 0;

static void check(const char* what, unsigned got, unsigned want)
{
    if (got != want) {
        printf("FAIL %s: got %u ($%02x), want %u ($%02x)\n", what, got, got, want, want);
        failures++;
    }
}

// Control register values worth trying: every waveform, combined with noise
// too, with the test, ring and sync bits and the gate.
// With noisy set, half of them are noise combined with another waveform.
static uint8_t randomControl(std::mt19937& rng, bool noisy = false)
{
    static const uint8_t bits[] = {0x01, 0x02, 0x04, 0x08};
    uint8_t v = static_cast<uint8_t>(((noisy && rng() % 2) ? 9 + rng() % 7 : rng() % 16) << 4);
    for (uint8_t b : bits) {
        if (rng() % 3 == 0) {
            v |= b;
        }
    }
    return v;
}

// With idle set, the control registers are written only at the start, and
// the gaps are long: what fades or resets after a long time gets its turn.
// With noisy set, the combined noise waveforms come up more often, and lock
// the noise register at zero now and then.
static void fuzz(bool mos6581, uint32_t seed, bool idle = false, bool noisy = false)
{
    std::mt19937 rng(seed);
    SidReadback  fast;
    SidReadback  slow;
    fast.setModel(mos6581);
    slow.setModel(mos6581);
    fast.reset();
    slow.reset();
    char what[96];
    int steps = idle ? 300 : 2000;
    for (int i = 0; i < steps; i++) {
        // Mostly short gaps, the way a player writes; now and then a long one.
        uint32_t gap;
        switch (idle && i >= 12 ? 0 : rng() % 64) {
            case 0:
                gap = rng() % 200000;
                break;
            case 1:
            case 2:
                gap = rng() % 4000;
                break;
            default:
                gap = rng() % 40;
        }
        fast.runTo(fast.now + gap);
        slow.stepCycles(gap);

        uint8_t reg = static_cast<uint8_t>(rng() % 0x20);
        uint8_t val = static_cast<uint8_t>(rng());
        if (reg % 7 == 4 && reg < 0x15) {
            if (idle && i >= 12) {
                reg = 0x19;
            }
            val = randomControl(rng, noisy);
        } else if (reg % 7 == 1 && reg < 0x15 && rng() % 2) {
            // High frequencies too, where the noise shifts every 16 cycles.
            val |= 0xc0;
        } else if (reg % 7 <= 1 && reg < 0x15 && rng() % 2) {
            // A power of two lands the accumulator exactly on bit 19.
            val = (rng() % 2) ? 0 : static_cast<uint8_t>(1u << (rng() % 8));
        }
        if (rng() % 4 == 0) {
            snprintf(what, sizeof(what), "%s seed %u step %d: read $%02x", mos6581 ? "6581" : "8580", seed, i, reg);
            check(what, fast.read(reg, 0xff, 0xff), slow.read(reg, 0xff, 0xff));
        } else {
            fast.write(reg, val);
            slow.write(reg, val);
        }
        if (!fast.sameState(slow)) {
            printf("FAIL %s seed %u: the shortcuts part from clocking every cycle at step %d (reg $%02x, gap %u)\n",
                   mos6581 ? "6581" : "8580", seed, i, reg, gap);
            failures++;
            return;
        }
    }
}

// Noise combined with another waveform writes the output back into the noise
// register, which pulls its bits down until the register is all zeros. There
// it stays: the feedback of zero is zero. The shortcuts count such a voice as
// quiet, so check them against clocking every cycle, and check the register
// really did lock: switched to plain noise, OSC3 then never moves.
static void testNoiseLockup(bool mos6581, uint8_t control)
{
    SidReadback fast;
    SidReadback slow;
    fast.setModel(mos6581);
    slow.setModel(mos6581);
    fast.reset();
    slow.reset();
    char what[80];
    snprintf(what, sizeof(what), "%s noise lock-up with $%02x", mos6581 ? "6581" : "8580", control);
    printf("SID: %s\n", what);
    for (SidReadback* s : {&fast, &slow}) {
        s->write(0x0e, 0x00);
        s->write(0x0f, 0x40);  // the noise shifts every 32 cycles
        s->write(0x10, 0x00);
        s->write(0x11, 0x08);
        s->write(0x12, 0x81);
    }
    fast.runTo(fast.now + 3000);
    slow.stepCycles(3000);
    for (SidReadback* s : {&fast, &slow}) {
        s->write(0x12, control);
    }
    std::mt19937 rng(control);
    for (int i = 0; i < 400; i++) {
        uint32_t gap = 1 + rng() % 4000;
        fast.runTo(fast.now + gap);
        slow.stepCycles(gap);
        if (!fast.sameState(slow)) {
            printf("FAIL %s: the shortcuts part from clocking every cycle after %u cycles\n", what, slow.now);
            failures++;
            return;
        }
    }
    // Plain noise writes nothing back, so it shows the register as it is.
    fast.write(0x12, 0x80);
    for (int i = 0; i < 64; i++) {
        fast.runTo(fast.now + 1000);
        if (fast.osc3() != 0) {
            printf("FAIL %s: the noise register never locked at zero\n", what);
            failures++;
            return;
        }
    }
}

// A voice held by the test bit with noise combined with another waveform:
// its output settles after a cycle or two and then nothing moves but the count
// to the noise register's refill. The shortcuts must treat that as quiet, as
// Next Round 3 needs (voice 3 held at $a8 for most of a scene), and must still
// agree with clocking every cycle, through the refill and after the test bit
// is let go. With ring modulation the voice is not held, and is checked too.
static void testHeldByTestBit(bool mos6581, uint8_t control)
{
    SidReadback fast;
    SidReadback slow;
    fast.setModel(mos6581);
    slow.setModel(mos6581);
    fast.reset();
    slow.reset();
    char what[80];
    snprintf(what, sizeof(what), "%s voice 3 held by the test bit at $%02x", mos6581 ? "6581" : "8580", control);
    printf("SID: %s\n", what);
    for (SidReadback* s : {&fast, &slow}) {
        s->write(0x07, 0x00);  // voice 2, the ring source, running
        s->write(0x08, 0x31);
        s->write(0x0b, 0x21);
        s->write(0x0e, 0x00);
        s->write(0x0f, 0x40);
        s->write(0x10, 0x00);
        s->write(0x11, 0x08);
        s->write(0x12, 0x81);
    }
    fast.runTo(fast.now + 3000);
    slow.stepCycles(3000);
    for (SidReadback* s : {&fast, &slow}) {
        s->write(0x12, control);
    }
    uint32_t     before = fast.cyclesStepped;
    std::mt19937 rng(control);
    for (int i = 0; i < 300; i++) {
        uint32_t gap = 1 + rng() % 20000;
        fast.runTo(fast.now + gap);
        slow.stepCycles(gap);
        if (!fast.sameState(slow)) {
            printf("FAIL %s: the shortcuts part from clocking every cycle after %u cycles\n", what, slow.now);
            failures++;
            return;
        }
    }
    bool ringed = (control & 0x24) == 0x04;
    if (!ringed) {
        uint32_t stepped = fast.cyclesStepped - before;
        check(what, stepped < 20000 ? 1 : 0, 1);
        if (stepped >= 20000) {
            printf("  %u of %u cycles clocked one at a time\n", stepped, slow.now - 3000);
        }
    }
    // Let go of the test bit: the voice runs again from what it held.
    for (SidReadback* s : {&fast, &slow}) {
        s->write(0x12, control & ~0x08);
    }
    for (int i = 0; i < 100; i++) {
        uint32_t gap = 1 + rng() % 400;
        fast.runTo(fast.now + gap);
        slow.stepCycles(gap);
        if (!fast.sameState(slow)) {
            printf("FAIL %s: the shortcuts part after the test bit is let go, at %u cycles\n", what, slow.now);
            failures++;
            return;
        }
    }
}

// The cycles between envelope steps for each rate, as reSID measured them on
// a chip (its rate_counter_period table plus the cycle the counter takes to
// reset). Counted here from ENV3 during an attack.
static void testAttackRates()
{
    static const uint32_t period[16] = {9,   32,  63,   95,   149,  220,  267,   313,
                                        392, 977, 1954, 3126, 3907, 11720, 19532, 31251};
    for (int rate = 0; rate < 16; rate++) {
        SidReadback sid;
        sid.write(0x13, static_cast<uint8_t>(rate << 4));
        sid.write(0x14, 0xf0);
        sid.write(0x12, 0x01);
        // Time the third step from the gate: the first ones come early.
        uint32_t t       = 0;
        uint32_t from    = 0;
        int      steps   = 0;
        uint8_t  at      = 0xaa;  // the counter's value at power up
        sid.stepCycles(1);
        while (steps < 4 && t < 200000) {
            sid.stepCycles(1);
            t++;
            if (sid.env3() != at) {
                at = sid.env3();
                steps++;
                if (steps == 3) {
                    from = t;
                }
            }
        }
        char what[48];
        snprintf(what, sizeof(what), "attack rate %d: cycles per step", rate);
        check(what, t - from, period[rate]);
    }
}

// A sawtooth's OSC3 is the top of the accumulator, and on the 8580 a cycle
// late. With FREQ $1000 the top 12 bits count once a cycle from the release of
// the test bit, so OSC3 counts once every 16 cycles. (In the 8580's first
// cycle OSC3 still holds what the pipeline held before.)
static void testSawtooth(bool mos6581)
{
    SidReadback sid;
    sid.setModel(mos6581);
    sid.reset();
    sid.write(0x0e, 0x00);
    sid.write(0x0f, 0x10);
    sid.write(0x12, 0x28);  // sawtooth, test bit
    sid.write(0x12, 0x20);
    uint32_t late = mos6581 ? 0 : 1;
    char     what[48];
    for (uint32_t cycles : {2u, 16u, 17u, 100u, 4095u}) {
        SidReadback s = sid;
        s.runTo(s.now + cycles);
        snprintf(what, sizeof(what), "%s sawtooth after %u cycles", mos6581 ? "6581" : "8580", cycles);
        check(what, s.osc3(), ((cycles - late) >> 4) & 0xff);
    }
}

// Every register but the four readable ones reads back the last value written
// to any register, until it fades. Reading such a register halves the time
// left.
static void testBusValue()
{
    SidReadback sid;
    sid.write(0x05, 0x5a);
    check("bus value after a write", sid.read(0x00, 0xff, 0xff), 0x5a);
    check("bus value from a mirror", sid.read(0x3f, 0xff, 0xff), 0x5a);
    check("potx", sid.read(0x19, 0x12, 0x34), 0x12);
    check("bus value after reading potx", sid.read(0x1d, 0xff, 0xff), 0x12);

    sid.write(0x05, 0xa5);
    sid.runTo(sid.now + 0xa2000 - 1);
    check("8580 bus value just before it fades", sid.busValue(), 0xa5);
    sid.runTo(sid.now + 1);
    check("8580 bus value faded", sid.read(0x1f, 0xff, 0xff), 0x00);

    sid.setModel(true);
    sid.write(0x05, 0x77);
    sid.runTo(sid.now + 0x1d00);
    check("6581 bus value fades sooner", sid.read(0x1e, 0xff, 0xff), 0x00);
}

// Voice 3 as a triangle at `hz` (or another wave), full sustain, through the
// filter or not. Returns the RMS of the output once the envelope has settled.
static double filteredRms(int model, double hz, bool filtered, uint8_t mode, uint16_t fc, uint8_t wave = 0x11)
{
    static uint8_t regs[0x20];
    for (auto& r : regs) {
        r = 0;
    }
    SID* sid = new SID();  // fresh, so no filter state carries over
    sid->init(regs, nullptr, model);
    uint16_t freq = (uint16_t)(hz / 0.0587 + 0.5);  // PAL: 985248 / 2^24 Hz per step
    regs[0x0e]    = freq & 0xff;
    regs[0x0f]    = freq >> 8;
    regs[0x13]    = 0x00;
    regs[0x14]    = 0xf0;
    regs[0x15]    = fc & 7;
    regs[0x16]    = fc >> 3;
    regs[0x17]    = filtered ? 0x04 : 0x00;
    regs[0x18]    = mode | 0x0f;
    regs[0x12]    = wave;
    double sum = 0;
    int    n   = 0;
    for (int i = 0; i < 22050 / 2; i++) {
        int v = sid->cycle(0, 0);
        if (i >= 22050 / 5) {
            sum += (double)v * v;
            n++;
        }
    }
    delete sid;
    return sqrt(sum / n);
}

static void checkRatio(const char* what, double ratio, double lo, double hi)
{
    if ((ratio < lo) || (ratio > hi)) {
        printf("FAIL %s: filtered/unfiltered is %.3f, want %.2f to %.2f\n", what, ratio, lo, hi);
        failures++;
    }
}

// The bass of Giana Sisters is a voice through the low-pass with its cutoff
// swept from 0 to 1920. The low-pass passed less the higher the cutoff, so it
// all but vanished.
static void testFilter(int model)
{
    printf("SID %d: the filter passes and cuts the right tones\n", model);
    double bass = filteredRms(model, 110, false, 0x10, 0);
    double high = filteredRms(model, 3500, false, 0x10, 0);
    char   what[96];
    for (uint16_t fc : {960, 1440, 1920}) {
        snprintf(what, sizeof(what), "%d low-pass at FC %d, 110 Hz", model, fc);
        checkRatio(what, filteredRms(model, 110, true, 0x10, fc) / bass, 0.8, 1.25);
        snprintf(what, sizeof(what), "%d high-pass at FC %d, 110 Hz", model, fc);
        checkRatio(what, filteredRms(model, 110, true, 0x40, fc) / bass, 0, 0.2);
    }
    // Low enough that the 8580 is at a few hundred Hz and the 6581 at its
    // floor of about 200 Hz.
    snprintf(what, sizeof(what), "%d low-pass at FC 64, 3.5 kHz", model);
    checkRatio(what, filteredRms(model, 3500, true, 0x10, 64) / high, 0, 0.2);
}

// The 6581's cutoff goes on climbing to some 17 kHz at the top of the
// register (reSID, in VICE), past what 22050 Hz can show. The filter loop
// gave out at 3.8 kHz there and rang towards half the sample rate, so the
// high-pass of a 110 Hz sawtooth at FC 2047 was only 8 dB down (reSID: 32),
// and the low-pass at FC 1024 already cut a 3.5 kHz tone.
static void testFilter6581Top()
{
    printf("SID 6581: the cutoff keeps climbing at the top of the register\n");
    double saw = filteredRms(SIDMODEL_6581, 110, false, 0x40, 0, 0x21);
    checkRatio("6581 high-pass at FC 2047, 110 Hz sawtooth",
               filteredRms(SIDMODEL_6581, 110, true, 0x40, 2047, 0x21) / saw, 0, 0.1);
    double high = filteredRms(SIDMODEL_6581, 3500, false, 0x10, 0);
    checkRatio("6581 low-pass at FC 1024, 3.5 kHz",
               filteredRms(SIDMODEL_6581, 3500, true, 0x10, 1024) / high, 0.85, 1.15);
    // reSID has this 19 dB down, 13 below its pass band.
    checkRatio("6581 high-pass at FC 1024, 3.5 kHz",
               filteredRms(SIDMODEL_6581, 3500, true, 0x40, 1024) / high, 0, 0.3);
}

// Voice 1 alone: RMS of the output from sample `from` to `to` after the gate
// goes on.
static double voiceRms(int model, uint8_t ctrl, uint8_t ad, uint8_t sr, uint16_t freq, int from, int to)
{
    static uint8_t regs[0x20];
    for (auto& r : regs) {
        r = 0;
    }
    SID* sid = new SID();
    sid->init(regs, nullptr, model);
    regs[0x00] = freq & 0xff;
    regs[0x01] = freq >> 8;
    regs[0x03] = 0x08;  // pulse width $800
    regs[0x05] = ad;
    regs[0x06] = sr;
    regs[0x18] = 0x0f;
    regs[0x04] = ctrl;
    double sum = 0;
    for (int i = 0; i < to; i++) {
        int v = sid->cycle(0, 0);
        if (i >= from) {
            sum += (double)v * v;
        }
    }
    delete sid;
    return sqrt(sum / (to - from));
}

// Rate 1 is 32 cycles, less than one sample at 22050 Hz (44.68). Taken once
// a sample, the counter ran past it to the 15 bit wrap, and an attack of 1
// took 6.7 seconds instead of 8 ms.
static void testFastAttack()
{
    printf("SID: an attack of 1 is up in about 8 ms\n");
    double early  = voiceRms(SIDMODEL_8580, 0x41, 0x10, 0xf0, 0x1000, 22050 * 20 / 1000, 22050 * 40 / 1000);
    double steady = voiceRms(SIDMODEL_8580, 0x41, 0x10, 0xf0, 0x1000, 22050 / 4, 22050 / 2);
    checkRatio("attack 1, level 20 to 40 ms after the gate", early / steady, 0.8, 1.25);
}

// The combined-waveform tables hold the 12 bit wave times 12, a quarter
// below every other wave. On the 8580 that put pulse+saw at -7 dB against a
// plain pulse, where reSID has -3.5.
static void testCombinedWaveLevel()
{
    printf("SID 8580: pulse+saw is about as loud as reSID makes it\n");
    double pulse = voiceRms(SIDMODEL_8580, 0x41, 0x00, 0xf0, 0x1800, 22050 / 4, 22050 / 2);
    double ps    = voiceRms(SIDMODEL_8580, 0x61, 0x00, 0xf0, 0x1800, 22050 / 4, 22050 / 2);
    double db    = 20 * log10(ps / pulse);
    if ((db < -5.5) || (db > -2.0)) {
        printf("FAIL pulse+saw is %.1f dB against a plain pulse, want -5.5 to -2 (reSID -3.5)\n", db);
        failures++;
    }
}

int main()
{
    testFilter(SIDMODEL_8580);
    testFilter(SIDMODEL_6581);
    testFilter6581Top();
    testFastAttack();
    testCombinedWaveLevel();
    testAttackRates();
    testSawtooth(false);
    testSawtooth(true);
    testBusValue();
    for (uint32_t seed = 1; seed <= 20; seed++) {
        fuzz(seed % 2 == 0, seed);
    }
    for (uint32_t seed = 1; seed <= 12; seed++) {
        fuzz(seed % 2 == 0, seed, true);
    }
    for (uint32_t seed = 1; seed <= 12; seed++) {
        fuzz(seed % 2 == 0, seed, false, true);
        fuzz(seed % 2 == 0, seed, true, true);
    }
    for (bool mos6581 : {false, true}) {
        for (uint8_t control : {0x91, 0xc1, 0xd1, 0xf1}) {
            testNoiseLockup(mos6581, control);
        }
    }
    for (bool mos6581 : {false, true}) {
        for (uint8_t control : {0xa8, 0x98, 0xc8, 0xd8, 0xe8, 0xf8, 0x9c, 0xaa}) {
            testHeldByTestBit(mos6581, control);
        }
    }
    if (failures) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("sid_test: all passed\n");
    return 0;
}
