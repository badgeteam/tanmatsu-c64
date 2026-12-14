// What a program can read back from the SID: the oscillator and the envelope
// of voice 3 ($D41B and $D41C), and from every other register the last value
// written to the chip, slowly fading. The sound comes from sid.cpp, at the
// sample rate; this is the digital side of the chip, exact to the cycle.
//
// Ported from reSIDfp (libresidfp, as shipped with VICE), its clockSilent()
// path, which clocks only what OSC3 and ENV3 depend on:
//
//   Copyright 2011-2022 Leandro Nini <drfiemost@users.sourceforge.net>
//   Copyright 2018 VICE Project
//   Copyright 2007-2010 Antti Lankila
//   Copyright 2004,2010 Dag Lem <resid@nimrod.no>
//
// reSIDfp is GPL v2 or later.
//
// reSIDfp clocks every cycle. Here the oscillators and the envelope skip the
// stretches where they only count, by arithmetic, so the model can be kept up
// to date on the badge for nearly nothing. stepCycles() is reSIDfp's way, one
// cycle at a time, kept so the tests can check the shortcuts against it.
#pragma once

#include <cstdint>

class SidReadback {
   public:
    SidReadback();

    void setModel(bool mos6581);
    // The chip's reset line. The oscillators and the envelope counter keep
    // their values, as on the chip.
    void reset();

    // Clocks the chip up to the given C64 cycle.
    void runTo(uint32_t cycle);
    void write(uint8_t reg, uint8_t value);
    uint8_t read(uint8_t reg, uint8_t potX, uint8_t potY);

    // The same as runTo(now + cycles), one cycle at a time, with no shortcuts.
    void stepCycles(uint32_t cycles);

    uint8_t osc3() const { return static_cast<uint8_t>(voice[2].osc3 >> 4); }
    uint8_t env3() const { return env.env3; }
    uint8_t busValue() const { return bus; }
    // Whether two models are in the same state, everything included.
    bool sameState(const SidReadback& other) const;

    uint32_t now = 0;
    // How many cycles were clocked one at a time, for the tests: a shortcut
    // that stops applying shows up here and nowhere else.
    uint32_t cyclesStepped = 0;

   private:
    struct Wave {
        uint32_t accumulator          = 0x555555;  // the even bits are high on power up
        uint32_t freq                 = 0;
        uint32_t pw                   = 0;
        uint32_t shift_register       = 0;
        uint32_t shift_latch          = 0;
        int      shift_pipeline       = 0;
        uint32_t ring_msb_mask        = 0;
        uint32_t no_noise             = 0;
        uint32_t noise_output         = 0;
        uint32_t no_noise_or_noise    = 0;
        uint32_t no_pulse             = 0;
        uint32_t pulse_output         = 0;
        uint32_t waveform_output      = 0;
        uint32_t tri_saw_pipeline     = 0x555;
        uint32_t osc3                 = 0;
        uint32_t shift_register_reset = 0;
        uint32_t floating_output_ttl  = 0;
        uint8_t  waveform             = 0;
        bool     test                 = false;
        bool     sync                 = false;
        bool     test_or_reset        = false;
        bool     msb_rising           = false;
        bool     msb_pulldown         = false;
        // Which of the five pulldown tables, or -1 for none.
        int8_t   pulldown             = -1;

        bool operator==(const Wave&) const = default;
    };

    enum class EnvState : uint8_t { ATTACK, DECAY_SUSTAIN, RELEASE };

    // reSIDfp's envelope rate counter is a 15 bit LFSR that starts at 0x7fff
    // and runs until it equals the rate's comparison value. Its value is kept
    // here as how many steps it has taken since 0x7fff, so a stretch of
    // counting is an addition.
    struct Envelope {
        uint16_t lfsrPos                        = 0;
        uint8_t  rate                           = 0;  // index into the rate table
        unsigned exponential_counter            = 0;
        unsigned exponential_counter_period     = 1;
        unsigned new_exponential_counter_period = 0;
        unsigned state_pipeline                 = 0;
        unsigned envelope_pipeline              = 0;
        unsigned exponential_pipeline           = 0;
        EnvState state                          = EnvState::RELEASE;
        EnvState next_state                     = EnvState::RELEASE;
        bool     counter_enabled                = true;
        bool     gate                           = false;
        bool     resetLfsr                      = false;
        uint8_t  envelope_counter               = 0xaa;  // the odd bits are high on power up
        uint8_t  attack                         = 0;
        uint8_t  decay                          = 0;
        uint8_t  sustain                        = 0;
        uint8_t  release                        = 0;
        uint8_t  env3                           = 0;

        bool operator==(const Envelope&) const = default;
    };

    Wave     voice[3];
    Envelope env;
    bool     is6581      = false;
    uint32_t nextVoiceSync = 0;
    uint8_t  bus           = 0;
    int32_t  busTtl        = 0;
    int32_t  modelTtl      = 0;

    // The waveform generators.
    uint32_t waveTable(const Wave& w, uint32_t ix) const;
    void     waveClock(Wave& w);
    void     waveOutput(Wave& w, const Wave& prev) const;
    void     waveSynchronize(const Wave& w, Wave& next, const Wave& prev);
    void     waveWriteControl(Wave& w, uint8_t control);
    void     waveReset(Wave& w);
    void     shiftPhase2(Wave& w, uint8_t waveform_old, uint8_t waveform_new);
    void     writeShiftRegister(Wave& w) const;
    void     setWaveSelection(Wave& w);
    static void setNoiseOutput(Wave& w);
    static void lfsrShift(Wave& w);
    void     voiceSync(bool sync);
    void     wavesStep();
    uint32_t wavesQuietFor() const;
    bool     heldSteady(const Wave& w, const Wave& prev) const;
    void     wavesSkip(uint32_t cycles);
    void     wavesAdvance(uint32_t cycles);

    // The envelope generator of voice 3.
    void envClock();
    void envStateChange();
    void envSetExponentialCounter();
    void envWriteControl(uint8_t control);
    void envWriteAttackDecay(uint8_t value);
    void envWriteSustainRelease(uint8_t value);
    void envReset();
    void envAdvance(uint32_t cycles);
};
