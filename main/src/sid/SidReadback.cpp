// The SID's OSC3, ENV3 and data bus, cycle exact. See SidReadback.hpp.
//
// Ported from reSIDfp (libresidfp, as shipped with VICE):
//
//   Copyright 2011-2022 Leandro Nini <drfiemost@users.sourceforge.net>
//   Copyright 2018 VICE Project
//   Copyright 2007-2010 Antti Lankila
//   Copyright 2004,2010 Dag Lem <resid@nimrod.no>
//
// reSIDfp is GPL v2 or later.
#include "SidReadback.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace {

// How long a value written to the chip stays on its data bus.
constexpr int32_t BUS_TTL_6581 = 0x01d00;
constexpr int32_t BUS_TTL_8580 = 0xa2000;

// Cycles until the output of waveform 0 starts to fade, and between the bits
// fading after that (warm 6581R3 and 8580R5, measured on OSC3).
constexpr uint32_t FLOATING_OUTPUT_TTL_6581  = 54000;
constexpr uint32_t FLOATING_OUTPUT_FADE_6581 = 1400;
constexpr uint32_t FLOATING_OUTPUT_TTL_8580  = 800000;
constexpr uint32_t FLOATING_OUTPUT_FADE_8580 = 50000;

// Cycles until the test bit starts to fill the noise register with ones, and
// between the bits after that.
constexpr uint32_t SHIFT_REGISTER_RESET_6581 = 50000;
constexpr uint32_t SHIFT_REGISTER_FADE_6581  = 15000;
constexpr uint32_t SHIFT_REGISTER_RESET_8580 = 986000;
constexpr uint32_t SHIFT_REGISTER_FADE_8580  = 314300;

// reSIDfp keeps the noise register mirrored: its bit 22 is the chip's bit 0.
constexpr uint32_t SHIFT_MASK = ~((1u << 2) |   // bit 20
                                  (1u << 4) |   // bit 18
                                  (1u << 8) |   // bit 14
                                  (1u << 11) |  // bit 11
                                  (1u << 13) |  // bit  9
                                  (1u << 17) |  // bit  5
                                  (1u << 20) |  // bit  2
                                  (1u << 22));  // bit  0

// The comparison values of the envelope's rate LFSR (kevtris.org).
constexpr uint16_t ADSR_TABLE[16] = {0x007f, 0x3000, 0x1e00, 0x0660, 0x0182, 0x5573, 0x000e, 0x3805,
                                     0x2424, 0x2220, 0x090c, 0x0ecd, 0x010e, 0x23f7, 0x5237, 0x64a8};

constexpr uint16_t LFSR_PERIOD = 32767;

// How many steps the rate LFSR takes from 0x7fff to each comparison value.
struct LfsrDistances {
    uint16_t steps[16];
    LfsrDistances()
    {
        uint16_t lfsr = 0x7fff;
        for (uint16_t pos = 0; pos < LFSR_PERIOD; pos++) {
            for (int i = 0; i < 16; i++) {
                if (lfsr == ADSR_TABLE[i]) {
                    steps[i] = pos;
                }
            }
            uint16_t feedback = ((lfsr << 14) ^ (lfsr << 13)) & 0x4000;
            lfsr              = (lfsr >> 1) | feedback;
        }
    }
};
const LfsrDistances lfsrDist;

// The combined waveforms, from reSIDfp's model of how the selected outputs
// pull each other down (WaveformCalculator.cpp, the average chips: a 6581R3
// sampled by Trurl and an 8580R5 sampled by reFX-Mike).
struct CombinedWaveformConfig {
    bool  linear;  // linear or exponential distance
    bool  quadratic;
    float threshold;
    float topbit;
    float pulsestrength;
    float distance1;
    float distance2;
};

const CombinedWaveformConfig CONFIG_AVERAGE[2][5] = {
    {
        // 6581: TS, PT, PS, PTS, NP
        {false, false, 0.79111582f, 1.06053483f, 0.f, 1.97922957f, 2.67848182f},
        {true, false, 0.941692829f, 1.f, 1.80072665f, 0.033124879f, 0.232303441f},
        {true, false, 1.09394681f, 1.42332006f, 3.44251633f, 0.0797301158f, 0.102444135f},
        {true, false, 1.53609717f, 0.0391017497f, 1.67601228f, 1.44580793f, 1.42448807f},
        {false, false, 0.96f, 1.f, 2.5f, 1.1f, 1.2f},
    },
    {
        // 8580: TS, PT, PS, PTS, NP
        {false, false, 0.853578329f, 1.09615636f, 0.f, 1.8819375f, 6.80794907f},
        {false, false, 0.929835618f, 1.f, 1.12836814f, 1.10453653f, 1.48065746f},
        {false, true, 0.911938608f, 0.996440411f, 1.2278074f, 0.000117214302f, 0.18948476f},
        {false, false, 0.938004673f, 1.04827631f, 1.21178246f, 0.915959001f, 1.42698038f},
        {false, false, 0.95f, 1.f, 1.15f, 1.f, 1.45f},
    },
};

float distanceWeight(const CombinedWaveformConfig& cfg, float distance, int i)
{
    if (cfg.linear) {
        return 1.f / (1.f + i * distance);
    }
    if (cfg.quadratic) {
        return 1.f / (1.f + (i * i) * distance);
    }
    return std::pow(distance, -i);
}

// weightSum[sb] is the sum of the weights of every bit but sb, which does not
// depend on the wave, so it is summed once per table rather than per entry.
int16_t calculatePulldown(const float* distancetable, const float* weightSum, float topbit, float pulsestrength,
                          float threshold, unsigned int wave)
{
    float bit[12];
    for (unsigned int i = 0; i < 12; i++) {
        bit[i] = (wave & (1u << i)) != 0 ? 1.f : 0.f;
    }
    bit[11] *= topbit;

    // A bit that is set adds (1 - 1) * weight = +0, which leaves the sum as
    // it was (the sum starts at +0 and is never -0), so it is skipped. Bit 11
    // is scaled by topbit and is always counted. Only the set bits use their
    // pulldown, because a clear bit's value is 0 and every threshold is above.
    int16_t value = 0;
    for (int sb = 0; sb < 12; sb++) {
        if (!(bit[sb] > 0.f)) {
            continue;
        }
        float avg = 0.f;
        for (int cb = 0; cb < 12; cb++) {
            if (cb == sb || (cb != 11 && (wave & (1u << cb)) != 0)) {
                continue;
            }
            const float weight = distancetable[sb - cb + 12];
            avg += (1.f - bit[cb]) * weight;
        }
        avg -= pulsestrength;
        const float pulldown = avg / weightSum[sb];
        const float bitValue = 1.f - pulldown;
        if (bitValue > threshold) {
            value |= 1u << sb;
        }
    }
    return value;
}

// Built for a model when it is set, or failing that the first time a program
// combines waveforms on it. Building one takes long enough to cost frames if
// it happens mid-demo. At 40K each they come from the heap, which on the badge
// puts them in PSRAM.
int16_t (*pulldownTables[2])[4096] = {nullptr, nullptr};

const int16_t (*pulldownTable(bool mos6581))[4096]
{
    int model = mos6581 ? 0 : 1;
    if (pulldownTables[model] == nullptr) {
        // Filled before it is published: the menu sets the model from another
        // task while the emulation may be reading the table.
        int16_t(*table)[4096] = new int16_t[5][4096];
        for (int wav = 0; wav < 5; wav++) {
            const CombinedWaveformConfig& cfg = CONFIG_AVERAGE[model][wav];
            float                         distancetable[12 * 2 + 1];
            distancetable[12] = 1.f;
            for (int i = 12; i > 0; i--) {
                distancetable[12 - i] = distanceWeight(cfg, cfg.distance1, i);
                distancetable[12 + i] = distanceWeight(cfg, cfg.distance2, i);
            }
            float weightSum[12];
            for (int sb = 0; sb < 12; sb++) {
                float n = 0.f;
                for (int cb = 0; cb < 12; cb++) {
                    if (cb == sb) {
                        continue;
                    }
                    n += distancetable[sb - cb + 12];
                }
                weightSum[sb] = n;
            }
            for (unsigned int idx = 0; idx < 4096; idx++) {
                table[wav][idx] =
                    calculatePulldown(distancetable, weightSum, cfg.topbit, cfg.pulsestrength, cfg.threshold, idx);
            }
        }
        pulldownTables[model] = table;
    }
    return pulldownTables[model];
}

bool doWriteback(uint8_t waveform_old, uint8_t waveform_new, bool is6581)
{
    // No writeback without combined waveforms.
    if (waveform_old <= 8) {
        return false;
    }
    if (waveform_new < 8) {
        return false;
    }
    if ((waveform_new == 8) && (waveform_old != 0xf)) {
        return false;
    }
    if (is6581 && ((((waveform_old & 0x3) == 0x1) && ((waveform_new & 0x3) == 0x2)) ||
                   (((waveform_old & 0x3) == 0x2) && ((waveform_new & 0x3) == 0x1)))) {
        return false;
    }
    if (waveform_old == 0xc) {
        // Samplings of two 8580s (SID/wb_testsuite) show noise and pulse
        // writing back in full when switching to all four waveforms. To noise
        // with triangle they write back only some bits, which is not modelled.
        return !is6581 && waveform_new == 0xf;
    }
    if (waveform_new == 0xc) {
        return false;
    }
    return true;
}

uint32_t noiseWriteback(uint32_t waveform_output)
{
    return ((waveform_output & (1u << 11)) >> 9) |  // bit 11 -> bit 20
           ((waveform_output & (1u << 10)) >> 6) |  // bit 10 -> bit 18
           ((waveform_output & (1u << 9)) >> 1) |   // bit  9 -> bit 14
           ((waveform_output & (1u << 8)) << 3) |   // bit  8 -> bit 11
           ((waveform_output & (1u << 7)) << 6) |   // bit  7 -> bit  9
           ((waveform_output & (1u << 6)) << 11) |  // bit  6 -> bit  5
           ((waveform_output & (1u << 5)) << 15) |  // bit  5 -> bit  2
           ((waveform_output & (1u << 4)) << 18);   // bit  4 -> bit  0
}

// Cycles until bit 19 of the accumulator next goes from 0 to 1, which clocks
// the noise register. The frequency is below 2^19, so no rise is skipped.
uint32_t cyclesToBit19Rise(uint32_t acc, uint32_t freq)
{
    uint32_t block  = acc & ~0xfffffu;
    uint32_t target = ((acc & 0xfffff) < 0x80000) ? block + 0x80000 : block + 0x180000;
    return (target - acc + freq - 1) / freq;
}

}  // namespace

SidReadback::SidReadback()
{
    // An 8580 until told otherwise, without building its table: the emulator
    // sets the model it wants before it runs, and that builds the one needed.
    is6581   = false;
    modelTtl = BUS_TTL_8580;
    reset();
}

void SidReadback::setModel(bool mos6581)
{
    // Build the model's combined waveform table now, at startup or from the
    // menu, rather than in the middle of the frame that first needs it. It is
    // built before the model changes, so that the emulation, which the menu
    // does not stop, does not find the new model without its table and build
    // a second one.
    pulldownTable(mos6581);
    is6581   = mos6581;
    modelTtl = mos6581 ? BUS_TTL_6581 : BUS_TTL_8580;
}

void SidReadback::reset()
{
    for (Wave& w : voice) {
        waveReset(w);
    }
    envReset();
    bus    = 0;
    busTtl = 0;
    voiceSync(false);
}

bool SidReadback::sameState(const SidReadback& o) const
{
    return now == o.now && voice[0] == o.voice[0] && voice[1] == o.voice[1] && voice[2] == o.voice[2] &&
           env == o.env && nextVoiceSync == o.nextVoiceSync && bus == o.bus && busTtl == o.busTtl;
}

// ---------------------------------------------------------------------------
// Registers.

uint8_t SidReadback::read(uint8_t reg, uint8_t potX, uint8_t potY)
{
    switch (reg & 0x1f) {
        case 0x19:
            bus    = potX;
            busTtl = modelTtl;
            break;
        case 0x1a:
            bus    = potY;
            busTtl = modelTtl;
            break;
        case 0x1b:
            bus    = osc3();
            busTtl = modelTtl;
            break;
        case 0x1c:
            bus    = env3();
            busTtl = modelTtl;
            break;
        default:
            // Reading a register that is not there makes the bus discharge
            // faster.
            busTtl /= 2;
            break;
    }
    return bus;
}

void SidReadback::write(uint8_t reg, uint8_t value)
{
    reg &= 0x1f;
    bus    = value;
    busTtl = modelTtl;
    if (reg < 0x15) {
        Wave& w = voice[reg / 7];
        bool  v3 = (reg / 7) == 2;
        switch (reg % 7) {
            case 0:
                w.freq = (w.freq & 0xff00) | value;
                break;
            case 1:
                w.freq = (value << 8) | (w.freq & 0xff);
                break;
            case 2:
                w.pw = (w.pw & 0xf00) | value;
                break;
            case 3:
                w.pw = ((value << 8) & 0xf00) | (w.pw & 0xff);
                break;
            case 4:
                waveWriteControl(w, value);
                if (v3) {
                    envWriteControl(value);
                }
                break;
            case 5:
                if (v3) {
                    envWriteAttackDecay(value);
                }
                break;
            case 6:
                if (v3) {
                    envWriteSustainRelease(value);
                }
                break;
        }
    }
    voiceSync(false);
}

// ---------------------------------------------------------------------------
// Time.

void SidReadback::runTo(uint32_t cycle)
{
    uint32_t cycles = cycle - now;
    // A cycle already passed: nothing to do.
    if (cycles == 0 || cycles > 0x80000000u) {
        return;
    }
    now = cycle;
    if (busTtl != 0) {
        if (cycles >= static_cast<uint32_t>(busTtl)) {
            bus    = 0;
            busTtl = 0;
        } else {
            busTtl -= static_cast<int32_t>(cycles);
        }
    }
    wavesAdvance(cycles);
    envAdvance(cycles);
}

void SidReadback::stepCycles(uint32_t cycles)
{
    for (uint32_t i = 0; i < cycles; i++) {
        now++;
        if (busTtl != 0 && --busTtl == 0) {
            bus = 0;
        }
        wavesStep();
        envClock();
    }
}

// ---------------------------------------------------------------------------
// The waveform generators.

uint32_t SidReadback::waveTable(const Wave& w, uint32_t ix) const
{
    switch (w.waveform & 0x3) {
        case 0:
            return 0xfff;
        case 1:
            return (((ix & 0x800) == 0) ? ix : (ix ^ 0xfff)) << 1;
        case 2:
            return ix;
        default:
            return ix & (ix << 1);
    }
}

void SidReadback::setNoiseOutput(Wave& w)
{
    uint32_t sr       = w.shift_register;
    w.noise_output    = ((sr & (1u << 2)) << 9) |    // bit 20 -> bit 11
                     ((sr & (1u << 4)) << 6) |    // bit 18 -> bit 10
                     ((sr & (1u << 8)) << 1) |    // bit 14 -> bit  9
                     ((sr & (1u << 11)) >> 3) |   // bit 11 -> bit  8
                     ((sr & (1u << 13)) >> 6) |   // bit  9 -> bit  7
                     ((sr & (1u << 17)) >> 11) |  // bit  5 -> bit  6
                     ((sr & (1u << 20)) >> 15) |  // bit  2 -> bit  5
                     ((sr & (1u << 22)) >> 18);   // bit  0 -> bit  4
    w.no_noise_or_noise = w.no_noise | w.noise_output;
}

// Shift phase 2 with nothing written back and the test bit low: a plain step.
void SidReadback::lfsrShift(Wave& w)
{
    const uint32_t bit22 = w.shift_latch << 22;
    const uint32_t bit0  = (bit22 ^ (w.shift_latch << 17)) & (1u << 22);
    w.shift_register     = (w.shift_latch >> 1) | bit0;
    setNoiseOutput(w);
}

void SidReadback::shiftPhase2(Wave& w, uint8_t waveform_old, uint8_t waveform_new)
{
    if (doWriteback(waveform_old, waveform_new, is6581)) {
        // Noise combined with another waveform drives the register's bits.
        w.shift_latch = (w.shift_register & SHIFT_MASK) | noiseWriteback(w.waveform_output);
    }
    // bit0 = (bit22 | test | reset) ^ bit17
    const uint32_t bit22 = ((w.test_or_reset ? 1u : 0u) | w.shift_latch) << 22;
    const uint32_t bit0  = (bit22 ^ (w.shift_latch << 17)) & (1u << 22);
    w.shift_register     = (w.shift_latch >> 1) | bit0;
    setNoiseOutput(w);
}

void SidReadback::writeShiftRegister(Wave& w) const
{
    if (w.waveform > 0x8) {
        if (w.shift_pipeline != 1 && !w.test) {
            // The output pulls the register's bits down.
            w.shift_register &= SHIFT_MASK | noiseWriteback(w.waveform_output);
            w.noise_output &= w.waveform_output;
        } else {
            // Shift phase 1: the output drives the bits.
            w.noise_output = w.waveform_output;
        }
        w.no_noise_or_noise = w.no_noise | w.noise_output;
    }
}

void SidReadback::waveClock(Wave& w)
{
    if (w.test) {
        if (w.shift_register_reset != 0 && --w.shift_register_reset == 0) {
            // The bits fill up with ones, one at a time.
            w.shift_register |= w.shift_register >> 1;
            w.shift_register |= 0x400000;
            if (w.shift_register != 0x7fffff) {
                w.shift_register_reset = is6581 ? SHIFT_REGISTER_FADE_6581 : SHIFT_REGISTER_FADE_8580;
            }
            w.shift_latch = w.shift_register;
            setNoiseOutput(w);
        }
        // The test bit is latched for shift phase 2, and holds pulse high.
        w.test_or_reset = true;
        w.pulse_output  = 0xfff;
    } else {
        const uint32_t accumulator_old = w.accumulator;
        w.accumulator                  = (w.accumulator + w.freq) & 0xffffff;
        const uint32_t bits_set        = ~accumulator_old & w.accumulator;
        w.msb_rising                   = (bits_set & 0x800000) != 0;

        // Bit 19 rising shifts the noise register, two cycles later.
        if ((bits_set & 0x080000) != 0) {
            w.shift_pipeline = 2;
        } else if (w.shift_pipeline != 0) {
            switch (--w.shift_pipeline) {
                case 0:
                    shiftPhase2(w, w.waveform, w.waveform);
                    break;
                case 1:
                    w.test_or_reset = false;
                    w.shift_latch   = w.shift_register;
                    break;
            }
        }
    }
}

void SidReadback::waveOutput(Wave& w, const Wave& prev) const
{
    if (w.waveform != 0) {
        const uint32_t ix   = (w.accumulator ^ (~prev.accumulator & w.ring_msb_mask)) >> 12;
        const uint32_t mask = (w.no_pulse | w.pulse_output) & w.no_noise_or_noise;
        w.waveform_output   = waveTable(w, ix) & mask;
        if (w.pulldown >= 0) {
            w.waveform_output = pulldownTable(is6581)[w.pulldown][w.waveform_output];
        }
        // Triangle and sawtooth come half a cycle late on the 8580, which
        // OSC3, latched in the first phase, sees as a cycle.
        if (!is6581 && (w.waveform & 3)) {
            w.osc3 = w.tri_saw_pipeline & mask;
            if (w.pulldown >= 0) {
                w.osc3 = pulldownTable(is6581)[w.pulldown][w.osc3];
            }
            w.tri_saw_pipeline = waveTable(w, ix);
        } else {
            w.osc3 = w.waveform_output;
        }
        // On the 6581 combined waveforms with sawtooth can pull the
        // accumulator's top bit down.
        if (w.msb_pulldown && (w.waveform_output & 0x800) == 0) {
            w.msb_rising = false;
            w.accumulator &= 0x7fffff;
        }
        writeShiftRegister(w);
    } else if (w.floating_output_ttl != 0 && --w.floating_output_ttl == 0) {
        // With no waveform selected the DAC input floats, and fades.
        w.waveform_output &= w.waveform_output >> 1;
        w.osc3 = w.waveform_output;
        if (w.waveform_output != 0) {
            w.floating_output_ttl = is6581 ? FLOATING_OUTPUT_FADE_6581 : FLOATING_OUTPUT_FADE_8580;
        }
    }
    // The pulse compare reaches the output a cycle later.
    w.pulse_output = ((w.accumulator >> 12) >= w.pw) ? 0xfff : 0x000;
}

// A sync source synced itself on the cycle its top bit rises does not sync
// its destination (verified on OSC3).
void SidReadback::waveSynchronize(const Wave& w, Wave& next, const Wave& prev)
{
    if (w.msb_rising && next.sync && !(w.sync && prev.msb_rising)) {
        next.accumulator = 0;
    }
}

void SidReadback::setWaveSelection(Wave& w)
{
    switch (w.waveform & 0x7) {
        case 3:
            w.pulldown = 0;
            break;
        case 4:
            w.pulldown = (w.waveform & 0x8) ? 4 : -1;
            break;
        case 5:
            w.pulldown = 1;
            break;
        case 6:
            w.pulldown = 2;
            break;
        case 7:
            w.pulldown = 3;
            break;
        default:
            w.pulldown = -1;
    }
}

void SidReadback::waveWriteControl(Wave& w, uint8_t control)
{
    const uint8_t waveform_prev = w.waveform;
    const bool    test_prev     = w.test;

    w.waveform = (control >> 4) & 0x0f;
    w.test     = (control & 0x08) != 0;
    w.sync     = (control & 0x02) != 0;

    // Ring modulation replaces the top bit when sawtooth is off.
    w.ring_msb_mask = ((~control >> 5) & (control >> 2) & 0x1) << 23;

    if (w.waveform != waveform_prev) {
        setWaveSelection(w);
        w.no_noise          = (w.waveform & 0x8) != 0 ? 0x000 : 0xfff;
        w.no_noise_or_noise = w.no_noise | w.noise_output;
        w.no_pulse          = (w.waveform & 0x4) != 0 ? 0x000 : 0xfff;
        if (w.waveform == 0) {
            // The DAC input floats from now on.
            w.floating_output_ttl = is6581 ? FLOATING_OUTPUT_TTL_6581 : FLOATING_OUTPUT_TTL_8580;
        }
        w.msb_pulldown = is6581 && (w.waveform & 2);
    }

    if (w.test != test_prev) {
        if (w.test) {
            w.accumulator          = 0;
            w.shift_pipeline       = 0;
            w.shift_latch          = w.shift_register;
            w.shift_register_reset = is6581 ? SHIFT_REGISTER_RESET_6581 : SHIFT_REGISTER_RESET_8580;
        } else {
            // Releasing the test bit completes the shift.
            shiftPhase2(w, waveform_prev, w.waveform);
        }
    }
}

void SidReadback::waveReset(Wave& w)
{
    // The accumulator keeps its value.
    w.freq                 = 0;
    w.pw                   = 0;
    w.msb_rising           = false;
    w.waveform             = 0;
    w.osc3                 = 0;
    w.test                 = false;
    w.sync                 = false;
    w.msb_pulldown         = false;
    w.pulldown             = -1;
    w.ring_msb_mask        = 0;
    w.no_noise             = 0xfff;
    w.no_pulse             = 0xfff;
    w.pulse_output         = 0xfff;
    w.shift_register_reset = 0;
    w.shift_register       = 0x7fffff;
    // Releasing reset clocks the register once, which clears the low bit.
    w.test_or_reset        = true;
    w.shift_latch          = w.shift_register;
    shiftPhase2(w, 0, 0);
    w.shift_pipeline      = 0;
    w.waveform_output     = 0;
    w.floating_output_ttl = 0;
}

void SidReadback::voiceSync(bool sync)
{
    if (sync) {
        for (int i = 0; i < 3; i++) {
            waveSynchronize(voice[i], voice[(i + 1) % 3], voice[(i + 2) % 3]);
        }
    }
    // When the next sync source's top bit rises.
    nextVoiceSync = INT32_MAX;
    for (int i = 0; i < 3; i++) {
        const Wave& w = voice[i];
        if (w.test || w.freq == 0 || !voice[(i + 1) % 3].sync) {
            continue;
        }
        const uint32_t cycles = ((0x7fffff - w.accumulator) & 0xffffff) / w.freq + 1;
        nextVoiceSync         = std::min(nextVoiceSync, cycles);
    }
}

void SidReadback::wavesStep()
{
    cyclesStepped++;
    for (Wave& w : voice) {
        waveClock(w);
    }
    for (int i = 0; i < 3; i++) {
        waveOutput(voice[i], voice[(i + 2) % 3]);
    }
    if (--nextVoiceSync == 0) {
        voiceSync(true);
    }
}

// How many of the next cycles only count: no sync, no bits written back or
// pulled down, no fading. The noise register's shifts are counted too.
uint32_t SidReadback::wavesQuietFor() const
{
    uint32_t quiet = nextVoiceSync - 1;
    for (int i = 0; i < 3; i++) {
        const Wave& w = voice[i];
        if (w.msb_pulldown && w.waveform != 2 && !heldSteady(w, voice[(i + 2) % 3])) {
            return 0;
        }
        // Noise combined with another waveform writes back into the noise
        // register, except once it has locked at zero: then the output is
        // zero, so is what it writes back, and so is the feedback.
        if (w.waveform > 8 &&
            !(w.shift_register == 0 && w.noise_output == 0 && w.waveform_output == 0 && w.shift_pipeline == 0 &&
              !w.test) &&
            !heldSteady(w, voice[(i + 2) % 3])) {
            return 0;
        }
        if (w.test && w.shift_register_reset != 0) {
            quiet = std::min(quiet, w.shift_register_reset - 1);
        }
        if (w.waveform == 0 && w.floating_output_ttl != 0) {
            quiet = std::min(quiet, w.floating_output_ttl - 1);
        }
    }
    return quiet;
}

// A voice held by the test bit, its accumulator standing still: after a cycle
// or two its output, and what that writes into the noise register, stop
// changing. From then on clocking it changes nothing but the count to the
// register's refill, which wavesQuietFor() already stops at. Whether it has
// got there is checked the direct way, by clocking a copy once and comparing.
// Ring modulation brings in the previous voice's top bit, which does move, so
// a ringed voice never counts as held.
//
// Next Round 3 keeps voice 3 like this, noise and sawtooth under the test bit,
// for most of a scene. Clocking it every cycle took the badge from 50 to 23
// emulated fps there.
bool SidReadback::heldSteady(const Wave& w, const Wave& prev) const
{
    if (!w.test || w.ring_msb_mask != 0) {
        return false;
    }
    Wave next = w;
    // What waveClock() does under the test bit, short of the refill count.
    next.test_or_reset = true;
    next.pulse_output  = 0xfff;
    waveOutput(next, prev);
    return next == w;
}

// Runs quiet cycles by arithmetic, leaving everything a following wavesStep()
// reads as clocking each of them would.
void SidReadback::wavesSkip(uint32_t cycles)
{
    for (Wave& w : voice) {
        if (w.test) {
            if (w.shift_register_reset != 0) {
                w.shift_register_reset -= cycles;
            }
            w.test_or_reset = true;
            w.pulse_output  = 0xfff;
            continue;
        }
        uint32_t acc  = w.accumulator;
        uint32_t done = 0;
        // Two cycles after bit 19 rises the noise register has shifted; no
        // rise comes that soon after another, nor is anything written back.
        auto pipeline = [&]() {
            while (w.shift_pipeline != 0 && done < cycles) {
                done++;
                acc = (acc + w.freq) & 0xffffff;
                if (--w.shift_pipeline == 1) {
                    w.test_or_reset = false;
                    w.shift_latch   = w.shift_register;
                } else {
                    lfsrShift(w);
                }
            }
        };
        pipeline();
        while (w.freq != 0 && done < cycles) {
            uint32_t rise = cyclesToBit19Rise(acc, w.freq);
            if (rise > cycles - done) {
                break;
            }
            done += rise;
            acc              = (acc + rise * w.freq) & 0xffffff;
            w.shift_pipeline = 2;
            pipeline();
        }
        w.accumulator = (acc + static_cast<uint32_t>((static_cast<uint64_t>(cycles - done) * w.freq) & 0xffffff)) &
                        0xffffff;
    }
    // The outputs of the last of them.
    for (int i = 0; i < 3; i++) {
        Wave& w = voice[i];
        if (w.waveform == 0 && w.floating_output_ttl != 0) {
            w.floating_output_ttl -= cycles - 1;
        }
        waveOutput(w, voice[(i + 2) % 3]);
    }
    nextVoiceSync -= cycles;
}

void SidReadback::wavesAdvance(uint32_t cycles)
{
    while (cycles != 0) {
        uint32_t quiet = std::min(wavesQuietFor(), cycles);
        if (quiet > 1) {
            wavesSkip(quiet - 1);
            wavesStep();
            cycles -= quiet;
        } else {
            wavesStep();
            cycles--;
        }
    }
}

// ---------------------------------------------------------------------------
// The envelope generator of voice 3.

void SidReadback::envClock()
{
    Envelope& e = env;
    // ENV3 is sampled in the first phase of the clock.
    e.env3      = e.envelope_counter;

    if (e.new_exponential_counter_period > 0) {
        e.exponential_counter_period     = e.new_exponential_counter_period;
        e.new_exponential_counter_period = 0;
    }

    if (e.state_pipeline) {
        envStateChange();
    }

    if (e.envelope_pipeline != 0 && --e.envelope_pipeline == 0) {
        if (e.counter_enabled) {
            if (e.state == EnvState::ATTACK) {
                if (++e.envelope_counter == 0xff) {
                    e.next_state     = EnvState::DECAY_SUSTAIN;
                    e.state_pipeline = 3;
                }
            } else if ((e.state == EnvState::DECAY_SUSTAIN) || (e.state == EnvState::RELEASE)) {
                if (--e.envelope_counter == 0x00) {
                    e.counter_enabled = false;
                }
            }
            envSetExponentialCounter();
        }
    } else if (e.exponential_pipeline != 0 && --e.exponential_pipeline == 0) {
        e.exponential_counter = 0;
        if (((e.state == EnvState::DECAY_SUSTAIN) && (e.envelope_counter != e.sustain)) ||
            (e.state == EnvState::RELEASE)) {
            // The counter can flip from 0x00 to 0xff by changing state to
            // attack and then release, and then counts down from there.
            e.envelope_pipeline = 1;
        }
    } else if (e.resetLfsr) {
        e.lfsrPos   = 0;
        e.resetLfsr = false;
        if (e.state == EnvState::ATTACK) {
            // The first step of an attack resets the exponential counter.
            e.exponential_counter = 0;
            e.envelope_pipeline   = 2;
        } else if (e.counter_enabled && (++e.exponential_counter == e.exponential_counter_period)) {
            e.exponential_pipeline = e.exponential_counter_period != 1 ? 2 : 1;
        }
    }

    // The ADSR delay bug: a comparison value below where the LFSR is lets it
    // run all the way round first.
    if (e.lfsrPos != lfsrDist.steps[e.rate]) {
        e.lfsrPos = (e.lfsrPos + 1 == LFSR_PERIOD) ? 0 : e.lfsrPos + 1;
    } else {
        e.resetLfsr = true;
    }
}

// What happens on the chip as the state changes, from die reverse engineering
// and transistor level emulation:
//
// Attack:   0 gate on; 1 the direction changes, and the decay rate is briefly
//           active; 2 the counter is inverted, the attack rate active and the
//           counter enabled; 3 it counts up from now on.
// Decay:    0 the counter is 0xff; 1 the direction changes, still attack;
//           2 the counter is inverted, decay is active; 3 it counts down.
// Release:  0 gate off; 1 release is active if coming from decay or sustain;
//           2 (from attack) the counter is inverted, release is active;
//           3 (from attack) it counts down.
void SidReadback::envStateChange()
{
    Envelope& e = env;
    e.state_pipeline--;
    switch (e.next_state) {
        case EnvState::ATTACK:
            if (e.state_pipeline == 1) {
                e.rate = e.decay;
            } else if (e.state_pipeline == 0) {
                e.state           = EnvState::ATTACK;
                e.rate            = e.attack;
                e.counter_enabled = true;
            }
            break;
        case EnvState::DECAY_SUSTAIN:
            if (e.state_pipeline == 0) {
                e.state = EnvState::DECAY_SUSTAIN;
                e.rate  = e.decay;
            }
            break;
        case EnvState::RELEASE:
            if (((e.state == EnvState::ATTACK) && (e.state_pipeline == 0)) ||
                ((e.state == EnvState::DECAY_SUSTAIN) && (e.state_pipeline == 1))) {
                e.state = EnvState::RELEASE;
                e.rate  = e.release;
            }
            break;
    }
}

void SidReadback::envSetExponentialCounter()
{
    switch (env.envelope_counter) {
        case 0xff:
        case 0x00:
            env.new_exponential_counter_period = 1;
            break;
        case 0x5d:
            env.new_exponential_counter_period = 2;
            break;
        case 0x36:
            env.new_exponential_counter_period = 4;
            break;
        case 0x1a:
            env.new_exponential_counter_period = 8;
            break;
        case 0x0e:
            env.new_exponential_counter_period = 16;
            break;
        case 0x06:
            env.new_exponential_counter_period = 30;
            break;
    }
}

void SidReadback::envWriteControl(uint8_t control)
{
    Envelope&  e         = env;
    const bool gate_next = (control & 0x01) != 0;
    if (gate_next == e.gate) {
        return;
    }
    e.gate = gate_next;
    // The rate counter is never reset, so the envelope starts after a delay.
    if (gate_next) {
        e.next_state     = EnvState::ATTACK;
        e.state_pipeline = 2;
        if (e.resetLfsr || (e.exponential_pipeline == 2)) {
            e.envelope_pipeline = (e.exponential_counter_period == 1) || (e.exponential_pipeline == 2) ? 2 : 4;
        } else if (e.exponential_pipeline == 1) {
            e.state_pipeline = 3;
        }
    } else {
        e.next_state     = EnvState::RELEASE;
        e.state_pipeline = e.envelope_pipeline > 0 ? 3 : 2;
    }
}

void SidReadback::envWriteAttackDecay(uint8_t value)
{
    env.attack = (value >> 4) & 0x0f;
    env.decay  = value & 0x0f;
    if (env.state == EnvState::ATTACK) {
        env.rate = env.attack;
    } else if (env.state == EnvState::DECAY_SUSTAIN) {
        env.rate = env.decay;
    }
}

void SidReadback::envWriteSustainRelease(uint8_t value)
{
    // Both nibbles of the counter are compared with the sustain level.
    env.sustain = (value & 0xf0) | ((value >> 4) & 0x0f);
    env.release = value & 0x0f;
    if (env.state == EnvState::RELEASE) {
        env.rate = env.release;
    }
}

void SidReadback::envReset()
{
    Envelope& e = env;
    // The counter keeps its value.
    e.envelope_pipeline              = 0;
    e.state_pipeline                 = 0;
    e.attack                         = 0;
    e.decay                          = 0;
    e.sustain                        = 0;
    e.release                        = 0;
    e.gate                           = false;
    e.resetLfsr                      = true;
    e.exponential_counter            = 0;
    e.exponential_counter_period     = 1;
    e.new_exponential_counter_period = 0;
    e.state                          = EnvState::RELEASE;
    e.counter_enabled                = true;
    e.rate                           = e.release;
}

void SidReadback::envAdvance(uint32_t cycles)
{
    Envelope& e = env;
    while (cycles != 0) {
        if (!e.resetLfsr && e.state_pipeline == 0 && e.envelope_pipeline == 0 && e.exponential_pipeline == 0 &&
            e.new_exponential_counter_period == 0) {
            // Nothing happens but the LFSR stepping, until it matches.
            uint32_t match    = lfsrDist.steps[e.rate];
            uint32_t counting = (match + LFSR_PERIOD - e.lfsrPos) % LFSR_PERIOD;
            // Frozen at zero, or held at the sustain level, the counter does
            // not move however often the LFSR matches: each match only counts
            // the exponential counter round. Every match is followed by the
            // cycle that resets the LFSR, which then steps from 0 to 1, so
            // they come every match + 1 cycles. Run all but the last of them
            // by arithmetic, up to the end of the match cycle before it.
            bool steady = e.state != EnvState::ATTACK &&
                          (!e.counter_enabled ||
                           (e.state == EnvState::DECAY_SUSTAIN && e.envelope_counter == e.sustain));
            uint32_t first  = counting + 2;  // the first reset cycle
            uint32_t period = match + 1;
            if (steady && cycles >= first + period) {
                uint32_t resets = (cycles - first) / period;
                if (e.counter_enabled) {
                    if (e.exponential_counter < e.exponential_counter_period) {
                        e.exponential_counter = (e.exponential_counter + resets) % e.exponential_counter_period;
                    } else {
                        e.exponential_counter += resets;
                    }
                }
                e.lfsrPos   = static_cast<uint16_t>(match);
                e.resetLfsr = true;
                e.env3      = e.envelope_counter;
                cycles -= first + resets * period - 1;
                continue;
            }
            if (counting != 0) {
                uint32_t n = std::min(counting, cycles);
                e.lfsrPos  = static_cast<uint16_t>((e.lfsrPos + n) % LFSR_PERIOD);
                e.env3     = e.envelope_counter;
                cycles -= n;
                continue;
            }
        }
        envClock();
        cycles--;
    }
}
