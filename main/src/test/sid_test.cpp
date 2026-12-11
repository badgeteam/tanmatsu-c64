// What a program reads back from the SID: OSC3, ENV3 and the bus value.
//
// SidReadback skips the cycles in which the chip only counts. The fuzz test
// here checks that skipping against clocking every cycle, reSIDfp's way, over
// random writes at random times, and every piece of state has to agree. That
// says nothing about whether both are right, so the rest checks values the
// chip is known to give.
//
//     make -C main/src/test sid

#include <stdio.h>

#include <random>

#include "sid/SidReadback.hpp"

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
static uint8_t randomControl(std::mt19937& rng)
{
    static const uint8_t bits[] = {0x01, 0x02, 0x04, 0x08};
    uint8_t              v      = static_cast<uint8_t>((rng() % 16) << 4);
    for (uint8_t b : bits) {
        if (rng() % 3 == 0) {
            v |= b;
        }
    }
    return v;
}

// With idle set, the control registers are written only at the start, and
// the gaps are long: what fades or resets after a long time gets its turn.
static void fuzz(bool mos6581, uint32_t seed, bool idle = false)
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
            val = randomControl(rng);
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

int main()
{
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
    if (failures) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("sid_test: all passed\n");
    return 0;
}
