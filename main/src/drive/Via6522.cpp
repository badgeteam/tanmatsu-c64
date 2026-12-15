#include "Via6522.hpp"

void Via6522::reset()
{
    pra     = 0;
    ddra    = 0;
    prb     = 0;
    ddrb    = 0;
    t1c     = 0;
    t1l     = 0;
    t2c     = 0;
    t2ll    = 0;
    sr      = 0;
    acr     = 0;
    pcr     = 0;
    ifr     = 0;
    ier     = 0;
    t1Fired = false;
    t2Fired = false;
    t1Pb7   = 0x80;
    ca1     = false;
}

void Via6522::setCa1(bool level)
{
    if (level == ca1) return;
    ca1 = level;

    // Only the edge the PCR asks for latches an interrupt.
    bool wantRising = (pcr & 0x01) != 0;
    if (level == wantRising) {
        ifr |= IRQ_CA1;
        updateIrqFlag();
    }
}

void Via6522::countTimers(unsigned int cycles)
{
    // Timer 1 reloads from the latch after it has shown $FFFF, in one shot
    // mode as well as free running: a full turn is the latch plus 2 cycles.
    // The flag goes up as it reaches $FFFF; in one shot mode only the first
    // time after a load. VICE, src/core/viacore.c, viacore_t1(); Copyright
    // (C) the VICE team, GPL v2 or later.
    if (static_cast<int64_t>(t1c) - static_cast<int64_t>(cycles) >= 0) {
        t1c -= static_cast<int32_t>(cycles);
    } else {
        // Cycles from showing $FFFF; 0 is $FFFF itself, 1 the latch.
        uint32_t past   = cycles - static_cast<uint32_t>(t1c + 1);
        uint32_t period = static_cast<uint32_t>(t1l) + 2;
        // How often it reaches $FFFF in these cycles.
        uint32_t wraps = ((t1c >= 0) ? 1 : 0) + past / period;
        t1c            = (past == 0) ? -1 : static_cast<int32_t>(t1l) - static_cast<int32_t>((past - 1) % period);
        // A load arms it; one shot mode disarms it as it fires, and setting
        // free running mode afterwards does not arm it again. VICE's t1zero.
        // Each time it fires, PB7 turns over.
        if ((wraps != 0) && !t1Fired) {
            if ((acr & 0x40) == 0) {
                t1Fired  = true;
                t1Pb7   ^= 0x80;
            } else if (wraps & 1) {
                t1Pb7 ^= 0x80;
            }
            ifr |= IRQ_T1;
        }
    }
    // Timer 2 counts down without reloading, and only flags the first time
    // it reaches $FFFF after a load. With ACR bit 5 set it counts pulses on
    // PB6 instead, which nothing in the 1541 drives, so it stands still.
    if ((acr & 0x20) == 0) {
        if ((t2c < cycles) && !t2Fired) {
            t2Fired  = true;
            ifr     |= IRQ_T2;
        }
        t2c = (t2c - cycles) & 0xffff;
    }
    updateIrqFlag();
}

uint8_t Via6522::read(uint8_t reg, uint8_t portAInput, uint8_t portBInput)
{
    switch (reg & 0x0f) {
        case REG_PRB:
            return readPrb(portBInput);

        case REG_PRA:
            ifr = static_cast<uint8_t>(ifr & ~IRQ_CA1);
            updateIrqFlag();
            return static_cast<uint8_t>((pra & ddra) | (portAInput & ~ddra));

        case REG_PRA_NH:
            return static_cast<uint8_t>((pra & ddra) | (portAInput & ~ddra));

        case REG_DDRB:
            return ddrb;
        case REG_DDRA:
            return ddra;

        case REG_T1CL:
            // Reading the low byte clears the timer 1 flag.
            ifr = static_cast<uint8_t>(ifr & ~IRQ_T1);
            updateIrqFlag();
            return static_cast<uint8_t>(t1c & 0xff);
        case REG_T1CH:
            return static_cast<uint8_t>((t1c >> 8) & 0xff);
        case REG_T1LL:
            return static_cast<uint8_t>(t1l & 0xff);
        case REG_T1LH:
            return static_cast<uint8_t>(t1l >> 8);

        case REG_T2CL:
            ifr = static_cast<uint8_t>(ifr & ~IRQ_T2);
            updateIrqFlag();
            return static_cast<uint8_t>(t2c & 0xff);
        case REG_T2CH:
            return static_cast<uint8_t>((t2c >> 8) & 0xff);

        case REG_SR:
            return sr;
        case REG_ACR:
            return acr;
        case REG_PCR:
            return pcr;
        case REG_IFR:
            return ifr;
        case REG_IER:
            return static_cast<uint8_t>(ier | 0x80);
        default:
            return 0;
    }
}

void Via6522::write(uint8_t reg, uint8_t value)
{
    switch (reg & 0x0f) {
        case REG_PRB:
            prb = value;
            ifr = static_cast<uint8_t>(ifr & ~IRQ_CB1);
            updateIrqFlag();
            break;

        case REG_PRA:
        case REG_PRA_NH:
            pra = value;
            ifr = static_cast<uint8_t>(ifr & ~IRQ_CA1);
            updateIrqFlag();
            break;

        case REG_DDRB:
            ddrb = value;
            break;
        case REG_DDRA:
            ddra = value;
            break;

        case REG_T1CL:
        case REG_T1LL:
            t1l = static_cast<uint16_t>((t1l & 0xff00) | value);
            break;

        case REG_T1CH:
            // Writing the high byte loads the counter from the latch and
            // clears the pending interrupt.
            t1l     = static_cast<uint16_t>((t1l & 0x00ff) | (value << 8));
            t1c     = static_cast<int32_t>(t1l) + 1;
            t1Fired = false;
            t1Pb7   = 0;
            ifr     = static_cast<uint8_t>(ifr & ~IRQ_T1);
            updateIrqFlag();
            break;

        case REG_T1LH:
            t1l = static_cast<uint16_t>((t1l & 0x00ff) | (value << 8));
            ifr = static_cast<uint8_t>(ifr & ~IRQ_T1);
            updateIrqFlag();
            break;

        case REG_T2CL:
            t2ll = value;
            break;

        case REG_T2CH:
            // In pulse counting mode the counter is loaded but stands.
            t2c     = static_cast<uint32_t>((value << 8) | t2ll) + (((acr & 0x20) == 0) ? 1 : 0);
            t2Fired = false;
            ifr     = static_cast<uint8_t>(ifr & ~IRQ_T2);
            updateIrqFlag();
            break;

        case REG_SR:
            sr = value;
            break;
        case REG_ACR:
            // Handing PB7 to timer 1 starts it high.
            if ((value & ~acr) & 0x80) t1Pb7 = 0x80;
            // Starting or stopping timer 2 takes a cycle: started, it shows
            // its value once more; stopped, it counts once more.
            if ((acr ^ value) & 0x20) {
                uint32_t now = t2c & 0xffff;
                t2c          = (value & 0x20) ? ((now - 1) & 0xffff) : (now + 1);
            }
            acr = value;
            break;
        case REG_PCR:
            pcr = value;
            break;

        case REG_IFR:
            // Writing a one clears that flag.
            ifr = static_cast<uint8_t>(ifr & ~(value & 0x7f));
            updateIrqFlag();
            break;

        case REG_IER:
            if (value & 0x80) {
                ier = static_cast<uint8_t>(ier | (value & 0x7f));
            } else {
                ier = static_cast<uint8_t>(ier & ~(value & 0x7f));
            }
            updateIrqFlag();
            break;

        default:
            break;
    }
}
