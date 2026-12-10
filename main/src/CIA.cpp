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

#include <initializer_list>

void CIA::checkAlarm() {
    if (isAlarm.load(std::memory_order_acquire)) {
        isAlarm.store(false, std::memory_order_release);
        icr |= 0x04;
        if (intMask & 0x04) {
            quietUntil = clk;
        }
    }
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
            if (ciaReg[0x0e] & 0x40) {
                if (sdrShiftCounter > 0) {
                    --sdrShiftCounter;
                    if (sdrShiftCounter == 0) {
                        icr |= 0x08;
                    }
                }
            }
            if (ciaReg[0x0f] & 0x40) {
                tb.idle = false;
            }
        }
        if ((ta.countDelay | ta.loadDelay) == 0) {
            ta.idle = true;
        }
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

void CIA::setQuietUntil() {
    uint32_t cycles = 0x40000000;
    bool     quiet  = !triggerTbBug && (clearIrDelay == 0);
    // tick() sets bit 0 of these and then shifts, so a source that stays
    // pending leaves them at 6.
    if (icr & intMask) {
        quiet = quiet && (setIrDelay == 6) && (irqDelay == 6) && (icr & 0x80);
    } else {
        quiet = quiet && (setIrDelay == 0) && (irqDelay == 0);
    }
    quiet = quiet && steady(ta, ciaReg[0x0e], (ciaReg[0x0e] & 0x20) == 0, cycles);
    // Timer B counting timer A is woken by it, so it is quiet when idle.
    quiet = quiet && steady(tb, ciaReg[0x0f], (ciaReg[0x0f] & 0x60) == 0, cycles);
    quietUntil = quiet ? clk + cycles : clk;
}

void CIA::runTo(uint32_t now) {
    if (resync) {
        resync = false;
        clk    = now;
    }
    while (static_cast<int32_t>(now - clk) > 0) {
        setQuietUntil();
        uint32_t skip = quietUntil - clk;
        if (skip > 0) {
            if (skip > now - clk) {
                skip = now - clk;
            }
            // Only counting down: the delay lines stay full, nothing fires.
            if (!ta.idle) {
                ta.counter -= skip;
            }
            if (!tb.idle) {
                tb.counter -= skip;
            }
            clk += skip;
        } else {
            tick();
        }
    }
    setQuietUntil();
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
    sdrShiftCounter = 0;
    icr             = 0;
    intMask         = 0;
    setIrDelay      = 0;
    clearIrDelay    = 0;
    irqDelay        = 0;
    triggerTbBug    = false;
    irqLine         = false;
    edge            = false;
    riseAt          = 0;
    clk             = 0;
    quietUntil      = 0;
    // The CPU's clock is wherever it is; take it up from there.
    resync          = true;

    isTODRunning.store(false, std::memory_order_release);
    isTODFreezed = false;
    isAlarm.store(false, std::memory_order_release);
    latchRunDC08.store(0, std::memory_order_release);
    latchRunDC09.store(0, std::memory_order_release);
    latchRunDC0A.store(0, std::memory_order_release);
    latchRunDC0B.store(0, std::memory_order_release);
    latchAlarmDC08.store(0, std::memory_order_release);
    latchAlarmDC09.store(0, std::memory_order_release);
    latchAlarmDC0A.store(0, std::memory_order_release);
    latchAlarmDC0B.store(0, std::memory_order_release);

    if (isCIA1) {
        ciaReg[0] = 127;
        ciaReg[1] = 255;
        ciaReg[2] = 255;
    } else {
        ciaReg[0] = 151;
        ciaReg[1] = 255;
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
    } else if (ciaIdx == 0x08) {
        uint8_t val;
        if (isTODFreezed) {
            val = ciaReg[ciaIdx];
        } else {
            val = latchRunDC08.load(std::memory_order_acquire);
        }
        isTODFreezed = false;
        return val;
    } else if (ciaIdx == 0x09) {
        if (isTODFreezed) {
            return ciaReg[ciaIdx];
        } else {
            return latchRunDC09.load(std::memory_order_acquire);
        }
    } else if (ciaIdx == 0x0a) {
        if (isTODFreezed) {
            return ciaReg[ciaIdx];
        } else {
            return latchRunDC0A.load(std::memory_order_acquire);
        }
    } else if (ciaIdx == 0x0b) {
        isTODFreezed = true;
        ciaReg[0x08] = latchRunDC08.load(std::memory_order_acquire);
        ciaReg[0x09] = latchRunDC09.load(std::memory_order_acquire);
        ciaReg[0x0a] = latchRunDC0A.load(std::memory_order_acquire);
        ciaReg[0x0b] = latchRunDC0B.load(std::memory_order_acquire);
        return ciaReg[ciaIdx];
    } else if (ciaIdx == 0x0c) {
        return sdr;
    } else if (ciaIdx == 0x0d) {
        // The flags clear now, the IR bit a cycle later, and the line at once.
        uint8_t val = icr;
        icr &= 0x80;
        clearIrDelay |= 1;
        irqDelay &= ~2;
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
    } else if (ciaIdx == 0x08) {
        if (ciaReg[0x0f] & 128) {
            latchAlarmDC08.store(val, std::memory_order_release);
        } else {
            ciaReg[0x08] = val;
            latchRunDC08.store(val, std::memory_order_release);
            latchRunDC09.store(ciaReg[0x09], std::memory_order_release);
            latchRunDC0A.store(ciaReg[0x0a], std::memory_order_release);
            latchRunDC0B.store(ciaReg[0x0b], std::memory_order_release);
        }
        isTODRunning.store(true, std::memory_order_release);
    } else if (ciaIdx == 0x09) {
        if (ciaReg[0x0f] & 128) {
            latchAlarmDC09.store(val, std::memory_order_release);
        } else {
            ciaReg[0x09] = val;
        }
    } else if (ciaIdx == 0x0a) {
        if (ciaReg[0x0f] & 128) {
            latchAlarmDC0A.store(val, std::memory_order_release);
        } else {
            ciaReg[0x0a] = val;
        }
    } else if (ciaIdx == 0x0b) {
        isTODRunning.store(false, std::memory_order_release);
        if (ciaReg[0x0f] & 128) {
            latchAlarmDC0B.store(val, std::memory_order_release);
        } else {
            ciaReg[0x0b] = val;
        }
    } else if (ciaIdx == 0x0c) {
        sdr = val;
        if ((ciaReg[0x0e] & 0x40) && (sdrShiftCounter == 0)) {
            sdrShiftCounter = 15;
        }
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
        if (!(ciaReg[ciaIdx] & 1) && (val & 1)) {
            t.pbToggle = true;  // starting a timer resets its PB toggle
        }
        if (val & 0x10) {
            val &= ~0x10;
            t.loadDelay |= 1;  // force load, two cycles on
        }
        ciaReg[ciaIdx] = val;
        if ((ciaIdx == 0x0e) && !(val & 0x40)) {
            sdrShiftCounter = 0;
        }
        t.idle = false;
    } else {
        ciaReg[ciaIdx] = val;
    }
}
