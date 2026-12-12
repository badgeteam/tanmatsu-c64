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
#include "CIA.hpp"

#include <cstring>
#include <initializer_list>

// A PAL C64 counts 985248 cycles a second, and the mains ticks 50 times in
// it. Spreading the remainder over the second keeps the TOD exact.
static const uint32_t CYCLES_PER_SECOND = 985248;
static const uint8_t  MAINS_HZ          = 50;

void CIA::todCheckAlarm() {
    if (memcmp(todAlarm, ciaReg + 0x08, sizeof(todAlarm)) == 0) {
        icr |= 0x04;
        quietUntil = clk;
    }
}

// One tick of the mains, at cycle todNext. The ring counter divides it by 5
// or 6, as CRA bit 7 says 50 or 60 Hz; it reaches its match one tick before
// the tenths step, and while the clock is stopped it stands still.
void CIA::todPowerTick() {
    todPowerCount++;
    if (todPowerCount == MAINS_HZ) {
        todPowerCount   = 0;
        todSecondStart += CYCLES_PER_SECOND;
    }
    todNext = todSecondStart + ((todPowerCount + 1) * CYCLES_PER_SECOND) / MAINS_HZ;

    if (todStopped) {
        return;
    }
    if (todTickCounter != ((ciaReg[0x0e] & 0x80) ? 4 : 5)) {
        todTickCounter++;
        if (todTickCounter > 5) {
            todTickCounter = 0;
        }
        return;
    }
    todTickCounter = 0;

    // Each digit is a counter of its own, four bits wide, or three for the
    // tens of seconds and minutes; the hours go 12, 1 .. 11 and flip AM/PM
    // on the way to 12.
    uint8_t ts = ciaReg[0x08] & 0x0f;
    uint8_t sl = ciaReg[0x09] & 0x0f;
    uint8_t sh = (ciaReg[0x09] >> 4) & 0x07;
    uint8_t ml = ciaReg[0x0a] & 0x0f;
    uint8_t mh = (ciaReg[0x0a] >> 4) & 0x07;
    uint8_t hl = ciaReg[0x0b] & 0x0f;
    uint8_t hh = (ciaReg[0x0b] >> 4) & 0x01;
    uint8_t pm = ciaReg[0x0b] & 0x80;
    ts = (ts + 1) & 0x0f;
    if (ts == 10) {
        ts = 0;
        sl = (sl + 1) & 0x0f;
        if (sl == 10) {
            sl = 0;
            sh = (sh + 1) & 0x07;
            if (sh == 6) {
                sh = 0;
                ml = (ml + 1) & 0x0f;
                if (ml == 10) {
                    ml = 0;
                    mh = (mh + 1) & 0x07;
                    if (mh == 6) {
                        mh = 0;
                        if (((hh == 1) && (hl == 2)) || ((hh == 0) && (hl == 9))) {
                            hl = hh;
                            hh ^= 1;
                        } else {
                            hl = (hl + 1) & 0x0f;
                            if ((hh == 1) && (hl == 2)) {
                                pm ^= 0x80;
                            }
                        }
                    }
                }
            }
        }
    }
    ciaReg[0x08] = ts;
    ciaReg[0x09] = sl | (sh << 4);
    ciaReg[0x0a] = ml | (mh << 4);
    ciaReg[0x0b] = hl | (hh << 4) | pm;
    todCheckAlarm();
}

// One cycle of a timer, as Frodo's MOS6526::emulate_timer(). The delay lines
// are shifted by tick() and only their low three bits are ever looked at.
void CIA::emulateTimer(Timer& t, uint8_t& cr, bool input) {
    if (input && (cr & 1)) {
        t.countDelay |= 1;
    }
    if (cr & 8) {
        t.oneshotDelay |= 1;
    }
    if (t.countDelay & 4) {
        --t.counter;
    }
    t.output = false;
    if ((t.counter == 0) && (t.countDelay & 2)) {
        t.output   = true;
        t.pbToggle = !t.pbToggle;
        if ((t.oneshotDelay & 3) != 0) {
            cr &= ~1;
            t.countDelay &= ~1;
        }
        t.loadDelay |= 4;
    }
    if (t.loadDelay & 4) {
        t.counter = t.latch;
        t.countDelay &= ~2;
    }
}

// The bits of sdrDelay. Each group of four is a countdown to an event, which
// happens when it reaches ...0, or the CNT output of the last four cycles.
enum : uint32_t {
    SDR_TOGGLE_CNT2 = 0x0001,  // toggle CNT
    SDR_TOGGLE_CNT1 = 0x0002,
    SDR_TOGGLE_CNT0 = 0x0004,
    SDR_TOGGLE_CNT_1 = 0x0008,
    SDR_NOGGLE_CNT1 = 0x0020,  // a timer A underflow too close to toggle CNT
    SDR_NOGGLE_CNT0 = 0x0040,
    SDR_NOGGLE_CNT2 = 0x0010,
    SDR_SET_IRQ3    = 0x0100,  // set the SDR flag in ICR
    SDR_SET_IRQ2    = 0x0200,
    SDR_SET_IRQ0    = 0x0800,
    SDR_CNT0        = 0x1000,
    SDR_CNT1        = 0x2000,
    SDR_CNT2        = 0x4000,
    SDR_CNT3        = 0x8000,
    SDR_SET3        = 0x00010000,  // load the shifter from SDR
    SDR_SET1        = 0x00040000,
    SDR_SET0        = 0x00080000,
    SDR_LEFTMOST    = 0x00100000,
    SDR_CLEAR       = SDR_NOGGLE_CNT2 | SDR_SET_IRQ3 | SDR_CNT0 | SDR_SET3 | SDR_LEFTMOST,
    SDR_ALL_CNT     = SDR_CNT0 | SDR_CNT1 | SDR_CNT2 | SDR_CNT3,
};

// One cycle of the serial port, as VICE's ciacore_intsdr(), after timer A.
void CIA::sdrTick() {
    uint32_t feed = 0;
    if (sdrDelay & SDR_SET0) {
        if (srBits == 0) {
            srBits  = 16;
            shifter = sdr << 1;
        } else if (srBits == 1) {
            shifter |= sdr;
            srBits = 17;
        } else {
            sdrValid = true;
        }
    }
    if (sdrDelay & SDR_TOGGLE_CNT0) {
        if (srBits && (--srBits & 1)) {
            cntOut = false;
            if (srBits == 1) {
                feed |= SDR_SET_IRQ2;
                if (sdrValid) {
                    shifter |= sdr;
                    sdrValid = false;
                    srBits   = 17;
                }
            }
        } else {
            shifter <<= 1;
            cntOut = true;
        }
    }
    if (sdrDelay & SDR_SET_IRQ0) {
        icr |= 0x08;
    }
    sdrDelay = ((sdrDelay | feed) << 1) & ~SDR_CLEAR;
    if (cntOut) {
        sdrDelay |= SDR_CNT0;
    }
}

// Nothing is under way, and the CNT history has settled. Every bit outside
// the CNT history is an event under way, or cleared by the shift.
bool CIA::sdrQuiet() const {
    return (sdrDelay == 0) || (sdrDelay == SDR_ALL_CNT);
}

// The serial port switching direction, as VICE's strange_extra_sdr_flags()
// and what follows it in the write of CRA. See VICE bug 1219.
void CIA::sdrModeChange(uint8_t cra) {
    if (((srBits > 1) && (srBits < 15)) || ((srBits == 15) && !(sdrDelay & SDR_CNT2))) {
        sdrDelay |= SDR_SET_IRQ2;
    }
    if (!(cra & 0x40)) {
        // From output to input.
        const uint32_t wanted = SDR_CNT1 | SDR_CNT2;
        bool force = (sdrDelay & wanted) != wanted;
        if (!force && (srBits != 2) && !(sdrDelay & (SDR_TOGGLE_CNT1 | 0x0001)) &&
            (sdrDelay & SDR_TOGGLE_CNT0)) {
            force = true;
        }
        sdrForceFinish = force;
    } else {
        // From input to output.
        if (!cntOut && (srBits != 0)) {
            shifter <<= 1;
        }
        if (sdrForceFinish) {
            sdrDelay |= SDR_SET_IRQ2;
            sdrForceFinish = false;
        }
    }
    srBits   = 0;
    sdrValid = false;
    sdrDelay &= ~0xffu;  // every TOGGLE and NOGGLE
    cntOut = true;
}

void CIA::raise() {
    if (!irqLine) {
        irqLine = true;
        edge    = true;
        riseAt  = clk;
    }
}

// One cycle of the whole chip, as Frodo's MOS6526::EmulateCycle().
void CIA::tick() {
    if (!ta.idle) {
        ta.countDelay   = (ta.countDelay << 1) & 7;
        ta.loadDelay    = (ta.loadDelay << 1) & 7;
        ta.oneshotDelay = (ta.oneshotDelay << 1) & 7;
        emulateTimer(ta, ciaReg[0x0e], (ciaReg[0x0e] & 0x20) == 0);
        if (ta.output) {
            icr |= 0x01;
            // In output mode each underflow toggles CNT, half a bit, a little
            // later. This is a stage earlier than VICE, which feeds
            // TOGGLE_CNT1: its timer A alarm seems to run a cycle after this
            // tick sees the underflow, and the cia-sdr-icr samplings come out
            // right only so.
            if ((ciaReg[0x0e] & 0x40) && (srBits || sdrValid)) {
                sdrDelay |= (sdrDelay & (SDR_TOGGLE_CNT1 | SDR_NOGGLE_CNT1)) ? SDR_NOGGLE_CNT2
                                                                             : SDR_TOGGLE_CNT2;
            }
            if (ciaReg[0x0f] & 0x40) {
                tb.idle = false;
            }
        }
        if ((ta.countDelay | ta.loadDelay) == 0) {
            ta.idle = true;
        }
    }

    if (!sdrQuiet()) {
        sdrTick();
    }

    bool tbBug = triggerTbBug;
    triggerTbBug = false;

    if (!tb.idle) {
        tb.countDelay   = (tb.countDelay << 1) & 7;
        tb.loadDelay    = (tb.loadDelay << 1) & 7;
        tb.oneshotDelay = (tb.oneshotDelay << 1) & 7;
        bool input;
        switch (ciaReg[0x0f] & 0x60) {
            case 0x00: input = true; break;        // Phi2
            case 0x20: input = false; break;       // CNT, nothing connected
            default: input = ta.output; break;     // timer A underflows
        }
        emulateTimer(tb, ciaReg[0x0f], input);
        if (tb.output) {
            icr |= 0x02;
            // Timer B takes the interrupt back if ICR was read in the cycle
            // before: a bug of the chip.
            if (clearIrDelay & 1) {
                triggerTbBug = true;
            }
        }
        if ((tb.countDelay | tb.loadDelay) == 0) {
            tb.idle = true;
        }
    }

    if (icr & intMask) {
        setIrDelay |= 1;
        irqDelay |= 1;
    }
    if (clearIrDelay & 2) {
        if (tbBug) {
            icr &= ~2;
        }
        icr &= 0x7f;
    }
    if (setIrDelay & 2) {
        icr |= 0x80;
    }
    if (irqDelay & 2) {
        raise();
    }
    setIrDelay   = (setIrDelay << 1) & 7;
    clearIrDelay = (clearIrDelay << 1) & 7;
    irqDelay     = (irqDelay << 1) & 7;
    clk++;
}

// Whether a timer will do nothing but count down for a while, and if so for
// how many cycles before it reaches 1.
static bool steady(const CIA::Timer& t, uint8_t cr, bool input, uint32_t& cycles) {
    if (t.idle) {
        return true;
    }
    if (!input || !(cr & 1) || (t.countDelay != 7) || (t.loadDelay != 0) ||
        (t.oneshotDelay != ((cr & 8) ? 7 : 0)) || (t.counter < 2)) {
        return false;
    }
    if (static_cast<uint32_t>(t.counter - 1) < cycles) {
        cycles = t.counter - 1;
    }
    return true;
}

// Whether a timer counts on and reloads itself with nothing else to show for
// it: continuous, on Phi2, with a latch of 2 or more. Its underflows then
// come every latch + 1 cycles, and skip() counts across them.
static bool freeRunning(const CIA::Timer& t, uint8_t cr, bool input) {
    return input && ((cr & 9) == 1) && (t.countDelay == 7) && (t.loadDelay == 0) &&
           (t.oneshotDelay == 0) && (t.counter >= 1) && (t.latch >= 2);
}

// A free running timer `cycles` on, as that many ticks would leave it.
// Returns false if it lands on an underflow or the cycle after, where its
// delay lines are not those of a timer counting down.
static bool advanceFree(CIA::Timer& t, uint32_t cycles) {
    if (cycles < t.counter) {
        t.counter -= cycles;
        return true;
    }
    // Underflows at 0, latch + 1, 2 * (latch + 1) ... cycles past the first.
    cycles -= t.counter;
    uint32_t period = t.latch + 1;
    uint32_t after  = cycles % period;
    if (((cycles / period) & 1) == 0) {
        t.pbToggle = !t.pbToggle;
    }
    t.counter      = t.latch;
    t.oneshotDelay = 0;
    if (after == 0) {
        // The underflow itself: the reload is under way.
        t.output     = true;
        t.countDelay = 5;
        t.loadDelay  = 4;
        return false;
    }
    t.output    = false;
    t.loadDelay = 0;
    if (after == 1) {
        // The reload takes the count input for a cycle.
        t.countDelay = 3;
        return false;
    }
    t.countDelay = 7;
    t.counter    = t.latch + 1 - after;
    return true;
}

// Whether a timer is held where it stands: one tick leaves it as it was,
// but for the PB6/PB7 toggle, which `flips` says whether that tick turned
// over. A latch of 0 does this, reloading on every cycle.
bool CIA::held(const Timer& t, uint8_t cr, bool input, bool& flips) {
    Timer   n  = t;
    uint8_t nc = cr;
    n.countDelay   = (n.countDelay << 1) & 7;
    n.loadDelay    = (n.loadDelay << 1) & 7;
    n.oneshotDelay = (n.oneshotDelay << 1) & 7;
    emulateTimer(n, nc, input);
    flips = n.pbToggle != t.pbToggle;
    return (nc == cr) && (n.counter == t.counter) && (n.output == t.output) &&
           (n.countDelay == t.countDelay) && (n.loadDelay == t.loadDelay) &&
           (n.oneshotDelay == t.oneshotDelay) && ((n.countDelay | n.loadDelay) != 0);
}

void CIA::setQuietUntil() {
    uint32_t cycles = 0x40000000;
    bool     quiet  = !triggerTbBug && (clearIrDelay == 0) && sdrQuiet();
    // tick() sets bit 0 of these and then shifts, so a source that stays
    // pending leaves them at 6.
    if (icr & intMask) {
        quiet = quiet && (setIrDelay == 6) && (irqDelay == 6) && (icr & 0x80);
    } else {
        quiet = quiet && (setIrDelay == 0) && (irqDelay == 0);
    }
    // A timer's underflow changes nothing else when its ICR bit is already
    // set, so the line stays as the delay lines above have it. Timer A's
    // also feeds timer B if B counts it, and the serial port if it is
    // shifting out.
    uint8_t cra = ciaReg[0x0e];
    uint8_t crb = ciaReg[0x0f];
    taFree = quiet && !ta.idle && (icr & 0x01) && !(crb & 0x40) &&
             !((cra & 0x40) && (srBits || sdrValid)) && freeRunning(ta, cra, (cra & 0x20) == 0);
    tbFree = quiet && !tb.idle && (icr & 0x02) && freeRunning(tb, crb, (crb & 0x60) == 0);
    taHeld = quiet && !taFree && !ta.idle && (icr & 0x01) && !(crb & 0x40) &&
             !((cra & 0x40) && (srBits || sdrValid)) && held(ta, cra, (cra & 0x20) == 0, taFlips);
    quiet = quiet && (taFree || taHeld || steady(ta, cra, (cra & 0x20) == 0, cycles));
    // Timer B counting timer A is woken by it, so it is quiet when idle.
    quiet = quiet && (tbFree || steady(tb, crb, (crb & 0x60) == 0, cycles));
    quietUntil = quiet ? clk + cycles : clk;
    // Stop at the next mains tick, which may set the alarm.
    if (static_cast<int32_t>(quietUntil - todNext) > 0) {
        quietUntil = todNext;
    }
    // And at the next thing on FLAG.
    if (flagArmed && (static_cast<int32_t>(quietUntil - flagAt) > 0)) {
        quietUntil = flagAt;
    }
}

// Count `cycles` on in which only the timers move.
void CIA::skip(uint32_t cycles) {
    bool settled = true;
    if (!ta.idle) {
        if (taFree) {
            settled = advanceFree(ta, cycles);
        } else if (taHeld) {
            if (taFlips && (cycles & 1)) {
                ta.pbToggle = !ta.pbToggle;
            }
        } else {
            ta.counter -= cycles;
        }
    }
    if (!tb.idle) {
        if (tbFree) {
            settled = advanceFree(tb, cycles) && settled;
        } else {
            tb.counter -= cycles;
        }
    }
    clk += cycles;
    if (!settled) {
        // Mid reload: tick through it.
        quietUntil = clk;
    }
}

// quietUntil is a cycle, not a count: a skip moves clk and the counters
// together, so it stays right until something changes the state. tick(), a
// mains tick and every register access that matters leave it at or behind
// clk, and only then is it worked out again.
void CIA::runTo(uint32_t now) {
    if (resync) {
        resync         = false;
        clk            = now;
        quietUntil     = now;
        todSecondStart = now;
        todPowerCount  = 0;
        todNext        = now + CYCLES_PER_SECOND / MAINS_HZ;
    } else if (static_cast<int32_t>(now - quietUntil) <= 0) {
        // Quiet all the way: the skip the loop below would make.
        if (static_cast<int32_t>(now - clk) > 0) {
            skip(now - clk);
        }
        return;
    }
    while (static_cast<int32_t>(now - clk) > 0) {
        if (clk == todNext) {
            todPowerTick();
        }
        if (flagArmed && (clk == flagAt)) {
            // Before this cycle's tick, which then sees the flag as it
            // would a timer's underflow.
            flagArmed  = flagSource->flagTime(flagAt);
            quietUntil = clk;
        }
        if (static_cast<int32_t>(quietUntil - clk) <= 0) {
            setQuietUntil();
        }
        uint32_t cycles = quietUntil - clk;
        if (cycles > 0) {
            if (cycles > now - clk) {
                cycles = now - clk;
            }
            // Only the timers move: nothing else fires.
            skip(cycles);
        } else {
            tick();
        }
    }
    if (static_cast<int32_t>(quietUntil - clk) <= 0) {
        setQuietUntil();
    }
}

uint8_t CIA::timerOnPB(uint8_t val) const {
    uint8_t cra = ciaReg[0x0e];
    uint8_t crb = ciaReg[0x0f];
    if (cra & 0x02) {
        val = ((cra & 0x04) ? ta.pbToggle : ta.output) ? (val | 0x40) : (val & 0xbf);
    }
    if (crb & 0x02) {
        val = ((crb & 0x04) ? tb.pbToggle : tb.output) ? (val | 0x80) : (val & 0x7f);
    }
    return val;
}

void CIA::init(bool isCIA1) {
    for (uint8_t i = 0; i < 0x10; i++) {
        ciaReg[i] = 0;
    }

    for (Timer* t : {&ta, &tb}) {
        t->counter      = 0xffff;
        t->latch        = 0xffff;
        t->pbToggle     = false;
        t->idle         = true;
        t->output       = false;
        t->countDelay   = 0;
        t->loadDelay    = 0;
        t->oneshotDelay = 0;
    }
    sdr             = 0;
    srBits          = 0;
    shifter         = 0;
    sdrValid        = false;
    sdrForceFinish  = false;
    cntOut          = true;
    sdrDelay        = SDR_ALL_CNT;
    icr             = 0;
    intMask         = 0;
    setIrDelay      = 0;
    clearIrDelay    = 0;
    irqDelay        = 0;
    triggerTbBug    = false;
    irqLine         = false;
    edge            = false;
    riseAt          = 0;
    fallAt          = 0;
    fell            = false;
    clk             = 0;
    quietUntil      = 0;
    taFree          = false;
    tbFree          = false;
    taHeld          = false;
    taFlips         = false;
    // Whatever drives FLAG arms it again once the clock is taken up.
    flagArmed       = false;
    // The CPU's clock is wherever it is; take it up from there.
    resync          = true;

    // Stopped at 1:00:00.0 AM, as VICE starts it.
    memset(todAlarm, 0, sizeof(todAlarm));
    ciaReg[0x0b]   = 0x01;
    memcpy(todLatch, ciaReg + 0x08, sizeof(todLatch));
    todLatched     = false;
    todStopped     = true;
    todTickCounter = 0;
    todSecondStart = 0;
    todPowerCount  = 0;
    todNext        = CYCLES_PER_SECOND / MAINS_HZ;

    // Port A and its direction as the kernal sets them up. Port B is left as
    // the reset leaves it, 0: the kernal never writes it, and a program that
    // makes it an output sees that (VICE's autostart/defaults test).
    if (isCIA1) {
        ciaReg[0] = 127;
        ciaReg[2] = 255;
    } else {
        ciaReg[0] = 151;
        ciaReg[2] = 63;
    }
}

CIA::CIA(bool isCIA1) {
    init(isCIA1);
}

uint8_t CIA::getCommonCIAReg(uint8_t ciaIdx) {
    if (ciaIdx == 0x04) {
        return ta.counter & 0xff;
    } else if (ciaIdx == 0x05) {
        return ta.counter >> 8;
    } else if (ciaIdx == 0x06) {
        return tb.counter & 0xff;
    } else if (ciaIdx == 0x07) {
        return tb.counter >> 8;
    } else if ((ciaIdx >= 0x08) && (ciaIdx <= 0x0b)) {
        // Reading the hours latches the time, reading the tenths lets go; the
        // clock itself runs on underneath.
        if (!todLatched) {
            memcpy(todLatch, ciaReg + 0x08, sizeof(todLatch));
        }
        if (ciaIdx == 0x08) {
            todLatched = false;
        } else if (ciaIdx == 0x0b) {
            todLatched = true;
        }
        return todLatch[ciaIdx - 0x08];
    } else if (ciaIdx == 0x0c) {
        return sdr;
    } else if (ciaIdx == 0x0d) {
        // The flags clear now, the IR bit a cycle later, and the line at once.
        uint8_t val = icr;
        icr &= 0x80;
        clearIrDelay |= 1;
        irqDelay &= ~2;
        if (irqLine) {
            fallAt = clk;
            fell   = true;
        }
        irqLine    = false;
        quietUntil = clk;
        return val;
    } else {
        return ciaReg[ciaIdx];
    }
}

void CIA::setCommonCIAReg(uint8_t ciaIdx, uint8_t val) {
    // Whatever is written, the timers may stop being steady.
    quietUntil = clk;
    if ((ciaIdx >= 0x04) && (ciaIdx <= 0x07)) {
        Timer& t  = (ciaIdx < 0x06) ? ta : tb;
        uint8_t cr = ciaReg[(ciaIdx < 0x06) ? 0x0e : 0x0f];
        if (ciaIdx & 1) {
            t.latch = (t.latch & 0xff) | (val << 8);
            if (!(cr & 1)) {
                // A stopped timer loads the latch, two cycles on.
                t.loadDelay |= 1;
                t.idle = false;
            }
        } else {
            t.latch = (t.latch & 0xff00) | val;
        }
        if (t.loadDelay & 4) {
            t.counter = t.latch;  // cut through while a load is under way
        }
    } else if ((ciaIdx >= 0x08) && (ciaIdx <= 0x0b)) {
        // The unused bits read back as 0. Writing 12 to the hours flips AM/PM,
        // but only for the time, not for the alarm.
        static const uint8_t mask[4] = {0x0f, 0x7f, 0x7f, 0x9f};
        val &= mask[ciaIdx - 0x08];
        bool alarm = ciaReg[0x0f] & 0x80;
        if ((ciaIdx == 0x0b) && ((val & 0x1f) == 0x12) && !alarm) {
            val ^= 0x80;
        }
        bool changed;
        if (alarm) {
            changed                   = todAlarm[ciaIdx - 0x08] != val;
            todAlarm[ciaIdx - 0x08]   = val;
        } else {
            // Writing the hours stops the clock, and writing the tenths starts
            // it again, with the divider from the beginning.
            if ((ciaIdx == 0x08) && todStopped) {
                todTickCounter = 0;
                todStopped     = false;
            }
            if (ciaIdx == 0x0b) {
                todStopped = true;
            }
            changed        = ciaReg[ciaIdx] != val;
            ciaReg[ciaIdx] = val;
        }
        if (changed) {
            todCheckAlarm();
        }
    } else if (ciaIdx == 0x0c) {
        // In output mode the byte reaches the shifter in the next cycle.
        // VICE feeds SET1, but its step for the write's own cycle comes
        // after the write, where this one's has already been counted.
        if (ciaReg[0x0e] & 0x40) {
            sdrDelay |= SDR_SET0;
        }
        sdr = val;
    } else if (ciaIdx == 0x0d) {
        // Sets or clears mask bits. The pending flags and the line stay as
        // they are until $0d is read, except that clearing the mask right
        // after such a read cancels the interrupt about to be raised.
        if (val & 0x80) {
            intMask |= val & 0x1f;
        } else {
            intMask &= ~val;
        }
        if ((icr & intMask) == 0) {
            if (clearIrDelay & 4) {
                setIrDelay &= ~2;
                irqDelay &= ~2;
            }
        }
    } else if ((ciaIdx == 0x0e) || (ciaIdx == 0x0f)) {
        Timer& t = (ciaIdx == 0x0e) ? ta : tb;
        if ((ciaIdx == 0x0e) && ((val ^ ciaReg[0x0e]) & 0x40)) {
            sdrModeChange(val);
        }
        if (!(ciaReg[ciaIdx] & 1) && (val & 1)) {
            t.pbToggle = true;  // starting a timer resets its PB toggle
        }
        if (val & 0x10) {
            val &= ~0x10;
            t.loadDelay |= 1;  // force load, two cycles on
        }
        ciaReg[ciaIdx] = val;
        t.idle = false;
    } else {
        ciaReg[ciaIdx] = val;
    }
}
