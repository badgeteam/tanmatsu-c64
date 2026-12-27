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
#include "CPUC64.hpp"
#include <esp_log.h>
#include <cstdint>
#include <cstring>
#if defined(HOST_BUILD)
#include "HostC64Emu.hpp"
#else
#include "C64Emu.hpp"
#endif
#include "JoystickInitializationException.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/idf_additions.h"
#include "portmacro.h"


static const char* TAG = "CPUC64";

extern unsigned char* kernal_rom;
extern unsigned char* basic_rom;

// read dc00 / dc01:
// from
// https://retrocomputing.stackexchange.com/questions/6421/reading-both-keyboard-and-joystick-with-non-kernal-code-on-c64
// There may be multiple connections to ground, making this a "wired-OR" system:
// any one of these connections, if made to ground, will force the line low
// regardless of how any other connection is set. In other words, it's not
// possible for the line to be high if anything on that line wants to bring it
// low.
// => use "(cia1.ciareg[0x00] | ~ddra) & input;" instead of "(cia1.ciareg[0x00]
// & ddra) | (input & ~ddra);"

// The bits of a VIC register that are not connected to anything, which read
// back as ones whatever was written.
static inline uint8_t unusedVicBits(uint8_t vicidx) {
    switch (vicidx) {
        case 0x16: return 0xc0;
        case 0x18: return 0x01;
        case 0x19: return 0x70;
        case 0x1a: return 0xf0;
        default:   break;
    }
    if (vicidx >= 0x2f) return 0xff;
    if (vicidx >= 0x20) return 0xf0;
    return 0x00;
}

// Everything getMem() does not find in readPage[].
uint8_t CPUC64::getMemSlow(uint16_t addr) {
    if ((!bankARAM) && ((addr >= 0xa000) && (addr <= 0xbfff))) {
        //    basic rom
        return basic_rom[addr - 0xa000];
    } else if ((!bankERAM) && (addr >= 0xe000)) {
        // kernal rom
        return kernal_rom[addr - 0xe000];
    } else if (bankDIO && (addr >= 0xd000) && (addr <= 0xdfff)) {
        // ** VIC **
        if (addr <= 0xd3ff) {
            uint8_t vicidx = (addr - 0xd000) % 0x40;
            if ((vicidx == 0x1e) || (vicidx == 0x1f)) {
                vic->collisionsWatched = true;
            }
            if (vicidx == 0x1e) {
                // The sprites collide pixel by pixel as the beam goes: a read
                // during the line sees the collisions the beam has passed.
                // The read in cycle c sees up to where an X written then
                // would take effect: 8 * c - 4, VICE's
                // sprite-sprite-collision-cycle.
                int     rc = numofcycles + 3;  // an absolute read's last cycle
                int16_t to = (rc >= 63) ? 0x7fff : (int16_t)(8 * rc - 4);
                collisionIrqMoved();
                return vic->readSpriteSpriteCollisions(to);
            } else if (vicidx == 0x19) {
                uint8_t pos = static_cast<uint8_t>(ioCycle(addr, false) - lineStart);
                nextLineRasterIrq(pos);
                collisionIrqTo(pos);
                return vic->vicreg[0x19] | unusedVicBits(0x19);
            } else if (vicidx == 0x1f) {
                // As $d01e above.
                int     rc = numofcycles + 3;
                int16_t to = (rc >= 63) ? 0x7fff : (int16_t)(8 * rc - 4);
                return vic->readSpriteDataCollisions(to);
            } else if ((vicidx == 0x11) || (vicidx == 0x12)) {
                // The raster counter as of the cycle the read lands on. An
                // absolute read takes the bus on its fourth cycle, and an
                // instruction that runs past the end of the line reads the next
                // line's number. A stable raster routine relies on exactly
                // that: LDA $D012 / CMP / BEQ *+2 soaks up one cycle of jitter.
                // Line 0 starts a cycle late: its first cycle still reads
                // 311 (VICE, vicii_cycle_start_of_frame() in cycle 2).
                uint16_t line = vic->rasterline;
                if (numofcycles + 3 >= 63) {
                    if (line < 311) {
                        line++;
                    } else if (numofcycles + 3 > 63) {
                        line = 0;
                    }
                }
                if (vicidx == 0x12) {
                    return line & 0xff;
                }
                uint8_t raster8 = (line >= 256) ? 0x80 : 0;
                return (vic->vicreg[0x11] & 0x7f) | raster8;
            } else {
                // Bits the VIC does not have read back as ones, and so do
                // the registers past $d02e. It shows in the carry: EoD's
                // plasma does ASL $D016 and then ADC without a CLC, so its
                // phase steps by two a frame, not three, only if bit 7 of
                // $d016 reads as 1. Christian Bauer's VIC article, 3.2.
                return vic->vicreg[vicidx] | unusedVicBits(vicidx);
            }
        }
        // ** SID **
        // Its 32 registers repeat through $d400-$d7ff. OSC3 and ENV3 are
        // voice 3 as it is on this cycle, and the registers that cannot be
        // read give the last value written to the chip.
        else if (addr <= 0xd7ff) {
            uint8_t sididx = addr & 0x1f;
            uint8_t potX   = 0xff;
            uint8_t potY   = 0xff;
            if ((sididx == 0x19 || sididx == 0x1a) && mouse.getMode() != C64Mouse::OFF) {
                // POTX / POTY. CIA 1 port A bits 6 and 7 pick the control port
                uint8_t lines = cia1.ciaReg[0x00] | ~cia1.ciaReg[0x02];
                potX          = mouse.potX(lines);
                potY          = mouse.potY(lines);
            }
            sidReadback.runTo(ioCycle(addr, false));
            return sidReadback.read(sididx, potX, potY);
        }
        // ** Colorram **
        else if (addr <= 0xdbff) {
            // Four bits wide: the top four are whatever the VIC left on
            // the bus (VICE's colorram_read).
            uint8_t pos = ioCycle(addr, false) - lineStart;
            return (vic->colormap[addr - 0xd800] & 0x0f) | (vic->phi1Byte((pos % 63) + 1) & 0xf0);
        }
        // ** CIA 1 **
        else if (addr <= 0xdcff) {
            uint8_t ciaidx = (addr - 0xdc00) % 0x10;
            if (ciaidx >= 0x01) {
                cia1.runTo(ioCycle(addr, false) + 1);
            }
            if (ciaidx == 0x00) {
                // port 2
                uint8_t ddra = cia1.ciaReg[0x02];
                // check for keyboard input first, a pressed key wins over the joystick
                // The keyboard sees what the port drives: a bit set as an
                // input floats high.
                uint8_t input = c64emu->konsoolkb.getdc01(cia1.ciaReg[0x01] | ~cia1.ciaReg[0x03], true);
                if (input == 0xff) {
                    // no key pressed -> return the value of whatever drives port 2
                    input = (joystickmode == 2) ? joystick.getValue() : getVirtJoyValue(true);
                }
                return (cia1.ciaReg[0x00] | ~ddra) & input;
            } else if (ciaidx == 0x01) {
                // port 1
                uint8_t ddrb  = cia1.ciaReg[0x03];
                uint8_t lines = cia1.ciaReg[0x00] | ~cia1.ciaReg[0x02];
                if (joystickmode == 2) {
                    // special case: handle fire2 button -> space key
                    if ((lines == 0x7f) && joystick.getFire2()) {
                        return 0xef;
                    }
                }
                // check for keyboard input first, a pressed key wins over the joystick
                uint8_t input = c64emu->konsoolkb.getdc01(lines, false);
                if (input == 0xff) {
                    // no key pressed -> return the value of whatever drives port 1
                    input = (joystickmode == 1) ? joystick.getValue() : getVirtJoyValue(false);
                }
                return cia1.timerOnPB((cia1.ciaReg[0x01] | ~ddrb) & input);
            }
            return cia1.getCommonCIAReg(ciaidx);
        }
        // ** CIA 2 **
        else if (addr <= 0xddff) {
            uint8_t ciaidx = (addr - 0xdd00) % 0x10;
            if (ciaidx == 0x00) {
                // The read is on the instruction's last cycle.
                syncDrive(baseCycles(curopcode) - 1);
                uint8_t ddra  = cia2.ciaReg[0x02];
                // Bits 0 to 5 read back the port; bits 6 and 7 are the serial
                // bus, and are set when the line is released. Following
                // Frodo's MOS6526_2::ReadRegister.
                uint8_t value = static_cast<uint8_t>((cia2.ciaReg[0x00] | ~ddra) & 0x3f);
                if (!iecLines.clkLow()) value |= 0x40;
                if (!iecLines.dataLow()) value |= 0x80;
                return value;
            }
            cia2.runTo(ioCycle(addr, false) + 1);
            if (ciaidx == 0x01) {
                uint8_t ddrb = cia2.ciaReg[0x03];
                return cia2.timerOnPB(cia2.ciaReg[0x01] | ~ddrb);
            }
            return cia2.getCommonCIAReg(ciaidx);
        }
        // ** I/O 1 and 2 **
        // Nothing answers there without a cartridge, so the read gets what
        // the VIC fetched in the first half of the cycle (VICE's
        // vicii_read_phi1(); phi1timing and openio's gauntlet). Most
        // cartridges leave it that way too, but a read can switch a bank.
        else {
            if (cart != nullptr) {
                uint8_t value  = 0;
                uint8_t driven = cart->ioRead(addr, &value);
                if (cart->changed) {
                    cartridgeChanged();
                }
                if (driven == 0xff) {
                    return value;
                }
                if (driven != 0) {
                    uint8_t pos = ioCycle(addr, false) - lineStart;
                    return (value & driven) | (vic->phi1Byte((pos % 63) + 1) & ~driven);
                }
            }
            uint8_t pos = ioCycle(addr, false) - lineStart;
            return vic->phi1Byte((pos % 63) + 1);
        }
    } else if ((!bankDRAM) && (addr >= 0xd000) && (addr <= 0xdfff)) {
        // dxxx character rom
        return charrom[addr - 0xd000];
    } else if (addr == 0x0001) {
        return readPort();
    } else if (addr == 0x0000) {
        return portDir;
    } else if (ultimax) {
        // What Ultimax leaves unconnected, $1000-$7fff and $a000-$cfff:
        // the bus keeps what the VIC fetched (VICE's ultimax_1000_7fff_read).
        uint8_t pos = ioCycle(addr, false) - lineStart;
        return vic->phi1Byte((pos % 63) + 1);
    }
    // ram
    return ram[addr];
}

// The 6510's I/O port, after VICE (src/c64/c64pla.c and c64mem.c). $00 sets
// which of the six lines drive, $01 what they drive. A line set as an input
// reads its pull-up: bits 0-2 (the banking) and 4 (cassette sense) have one,
// bit 3 floats and reads what it last drove, and bit 5 (the cassette motor)
// is pulled low. Bits 6 and 7 are not connected on a C64 at all: as inputs
// they read what they last drove, which leaks away after some 350,000 cycles,
// like a capacitor. The banking takes the lines as they are, pull-ups
// included, so with the direction at zero the machine sees $x7.
static const uint8_t  PORT_PULLUP  = 0x17;
static const uint32_t PORT_FALLOFF = 350000;

void CPUC64::chargePortBit(uint8_t bit, uint8_t level) {
    uint8_t i       = (bit == 0x40) ? 0 : 1;
    portHeld        = (portHeld & ~bit) | (level & bit);
    portFadeAt[i]   = lineStart + numofcycles + PORT_FALLOFF;
    portFading[i]   = true;
}

void CPUC64::updatePort() {
    portOut = (portOut & ~portDir) | (portData & portDir);
    decodeRegister1((portData | ~portDir) & 7);
    if (datasette.playing()) {
        tapeMotor();
    }
}

// Bit 5 drives the motor through a transistor: it runs unless the bit is an
// output driving high (VICE's c64pla_config_changed()). The edges before the
// write go by the motor as it was, so CIA 1 is brought up to the write first.
void CPUC64::tapeMotor() {
    cia1.runTo(ioCycle(1, true));
    datasette.setMotor(!(portDir & portData & 0x20));
}

uint8_t CPUC64::readPort() {
    uint8_t r = (portData | ~portDir) & (portOut | PORT_PULLUP);
    if (!(portDir & 0x20)) {
        r &= ~0x20;
    }
    // The cassette sense switch, closed while PLAY is down.
    if (datasette.senseDown() && !(portDir & 0x10)) {
        r &= ~0x10;
    }
    uint32_t now = lineStart + numofcycles;
    for (uint8_t i = 0; i < 2; i++) {
        uint8_t bit = i ? 0x80 : 0x40;
        if (portFading[i] && (static_cast<int32_t>(now - portFadeAt[i]) > 0)) {
            portFading[i]  = false;
            portHeld      &= ~bit;
        }
        if (!(portDir & bit)) {
            r = (r & ~bit) | (portHeld & bit);
        }
    }
    return r;
}

void CPUC64::decodeRegister1(uint8_t val) {
    uint8_t config = (val & 7) | cartLines;
    if (config != mapConfig) {
        bool full = (mapConfig == 0xff);
        mapConfig = config;
        remapMemory(full);
    }
}

// What a region of readPage can hold.
enum : uint8_t {
    MAP_RAM = 0,
    MAP_BASIC,
    MAP_KERNAL,
    MAP_CHAR,
    MAP_IO,
    MAP_ROML,
    MAP_ROMH,
    MAP_OPEN,  // nothing answers: Ultimax leaves it unconnected
};

// Only $8000-$bfff, $d000-$dfff and $e000-$ffff ever change with the port, and
// $1000-$7fff and $c000-$cfff with a cartridge, so after the first build only
// the regions whose banking changed are rewritten. A decruncher can flip $01
// hundreds of times a frame.
//
// Which region shows what follows the PLA, as VICE tabulates it in
// src/c64/c64meminit.c (Copyright VICE team, GPL v2 or later). With no
// cartridge it is the familiar table of the port's LORAM, HIRAM and CHAREN.
// EXROM alone puts ROML at $8000 where BASIC is banked in. EXROM and GAME put
// ROMH at $a000 wherever the KERNAL is, and ROML at $8000 where BASIC was;
// with HIRAM off they also hide the character ROM. GAME alone is Ultimax,
// whatever the port says: ROML at $8000, ROMH at $e000, the I/O at $d000, RAM
// only below $1000, and nothing at all elsewhere.
void CPUC64::remapMemory(bool full) {
    if (full) {
        for (unsigned page = 0; page < 0x100; page++) {
            readPage[page]     = ram + (page << 8);
            writeRamPage[page] = true;
        }
        mapL = mapA = mapD = mapE = mapU = 0xff;
    }
    bool loram  = mapConfig & 1;
    bool hiram  = mapConfig & 2;
    bool charen = mapConfig & 4;
    bool exrom  = mapConfig & 0x08;
    bool game   = mapConfig & 0x10;
    uint8_t l, a, d, e, u;
    if (game && !exrom) {
        l = MAP_ROML;
        a = MAP_OPEN;
        d = MAP_IO;
        e = MAP_ROMH;
        u = MAP_OPEN;
    } else {
        l = (exrom && loram && hiram) ? MAP_ROML : MAP_RAM;
        if (exrom && game) {
            a = hiram ? MAP_ROMH : MAP_RAM;
        } else {
            a = (loram && hiram) ? MAP_BASIC : MAP_RAM;
        }
        if (!loram && !hiram) {
            d = MAP_RAM;
        } else if (charen) {
            d = MAP_IO;
        } else {
            d = (exrom && game && !hiram) ? MAP_RAM : MAP_CHAR;
        }
        e = hiram ? MAP_KERNAL : MAP_RAM;
        u = MAP_RAM;
    }
    ultimax  = (u == MAP_OPEN);
    bankARAM = (a != MAP_BASIC);
    bankDRAM = (d != MAP_CHAR);
    bankERAM = (e != MAP_KERNAL);
    bankDIO  = (d == MAP_IO);

    if (u != mapU) {
        mapU = u;
        for (unsigned page = 0x10; page < 0xd0; page++) {
            if ((page >= 0x80) && (page < 0xc0)) {
                continue;
            }
            readPage[page]     = (u == MAP_OPEN) ? nullptr : ram + (page << 8);
            writeRamPage[page] = (u != MAP_OPEN);
        }
    }
    if (l != mapL) {
        mapL = l;
        // Under ROML a write still goes to RAM, except in Ultimax mode, where
        // it goes to the cartridge.
        const uint8_t* base = (l == MAP_ROML) ? cart->roml() : ram + 0x8000;
        for (unsigned i = 0; i < 0x20; i++) {
            readPage[0x80 + i]     = base + (i << 8);
            writeRamPage[0x80 + i] = !ultimax;
        }
    }
    if (a != mapA) {
        mapA                = a;
        const uint8_t* base = ram + 0xa000;
        if (a == MAP_BASIC) {
            base = basic_rom;
        } else if (a == MAP_ROMH) {
            base = cart->romh();
        } else if (a == MAP_OPEN) {
            base = nullptr;
        }
        for (unsigned i = 0; i < 0x20; i++) {
            readPage[0xa0 + i]     = (base != nullptr) ? base + (i << 8) : nullptr;
            writeRamPage[0xa0 + i] = (a != MAP_OPEN);
        }
    }
    if (e != mapE) {
        mapE                = e;
        const uint8_t* base = ram + 0xe000;
        if (e == MAP_KERNAL) {
            base = kernal_rom;
        } else if (e == MAP_ROMH) {
            base = cart->romh();
        }
        for (unsigned i = 0; i < 0x20; i++) {
            readPage[0xe0 + i]     = base + (i << 8);
            writeRamPage[0xe0 + i] = (e != MAP_ROMH);
        }
    }
    if (d != mapD) {
        mapD = d;
        for (unsigned i = 0; i < 0x10; i++) {
            const uint8_t* p = nullptr;
            if (d == MAP_RAM) {
                p = ram + 0xd000 + (i << 8);
            } else if (d == MAP_CHAR) {
                p = charrom + (i << 8);
            }
            readPage[0xd0 + i]     = p;
            writeRamPage[0xd0 + i] = (d != MAP_IO);
        }
    }
}

void CPUC64::cartridgeChanged() {
    bool wasUltimax = ultimax;
    bool moved      = true;
    cartLines       = 0;
    if (cart != nullptr) {
        moved           = cart->bankMoved;
        cart->changed   = false;
        cart->bankMoved = false;
        cartLines       = (cart->exrom() ? 0x08 : 0) | (cart->game() ? 0x10 : 0);
    }
    // A bank can move under an unchanged configuration, and ROML takes writes
    // only outside Ultimax mode, so then the regions that show cartridge ROM
    // are rebuilt. When only the lines moved, remapMemory() sees for itself
    // what is different: the KCS Power Cartridge moves them every few
    // instructions.
    if (moved || (wasUltimax != (cartLines == 0x10))) {
        mapL = mapA = mapE = 0xff;
    }
    uint8_t config = ((portData | ~portDir) & 7) | cartLines;
    bool    full   = (mapConfig == 0xff);
    mapConfig      = config;
    remapMemory(full);
    // Ultimax changes what the VIC sees, and its ROMH bank may have moved.
    vic->setUltimaxRom(ultimax ? cart->romh() + 0x1000 : nullptr);
    if (ultimax || wasUltimax) {
        adaptVICBaseAddrs(true);
    }
}

void CPUC64::attachCartridge(Cartridge* cartridge) {
    cart = cartridge;
    if (cart != nullptr) {
        cart->reset();
        cart->bankMoved = true;
    }
    cartridgeChanged();
}

void CPUC64::adaptVICBaseAddrs(bool fromcia) {
    uint8_t  val        = vic->vicreg[0x18];
    uint16_t val1       = (val & 0xf0) << 6;
    uint16_t vicmem     = vic->vicmem;
    // screenmem is used for text mode and bitmap mode
    vic->screenmemstart = vicmem + val1;
    bool bmm            = vic->vicreg[0x11] & 32;
    if ((bmm) || fromcia) {
        if ((val & 8) == 0) {
            vic->bitmapstart = vicmem;
        } else {
            vic->bitmapstart = vicmem + 0x2000;
        }
    }
    uint16_t charmemstart;
    if ((!bmm) || fromcia) {
        // charactermem
        val1         = (val & 0x0e) << 10;
        charmemstart = vicmem + val1;
        if (vic->ultimaxRom != nullptr) {
            // The VIC sees no character ROM in Ultimax mode, and ROMH's upper
            // half at $3000-$3fff of its bank (VICE, vicii.c).
            if ((charmemstart & 0x3fff) >= 0x3000) {
                vic->charset = vic->ultimaxRom + (charmemstart & 0x0fff);
            } else {
                vic->charset = ram + charmemstart;
            }
        } else if ((charmemstart == 0x1800) || (charmemstart == 0x9800)) {
            vic->charset = vic->chrom + 0x0800;
        } else if ((charmemstart == 0x1000) || (charmemstart == 0x9000)) {
            vic->charset = vic->chrom;
        } else {
            vic->charset = ram + charmemstart;
        }
    }
}

void CPUC64::applyCia2PortA() {
    uint8_t val  = cia2.ciaReg[0x00];
    uint8_t ddra = cia2.ciaReg[0x02];

    // Bits 0 and 1 pick the VIC bank, and they follow the port pins rather
    // than the latch: a bit left as an input floats high and reads as one
    // whatever was written to it. A fast loader bit-bangs this register
    // thousands of times a second and does not preserve those bits, precisely
    // because it has left them as inputs. Spindle sets the data direction to
    // $3c, so on real hardware the bank never moves; taking it from the
    // written value alone put the VIC on a different 16K on every handshake,
    // and it drew its bitmap, screen and charset out of whatever was there.
    uint8_t bank = static_cast<uint8_t>(val | ~ddra) & 3;
    switch (bank) {
        case 0:
            vic->vicmem = 0xc000;
            break;
        case 1:
            vic->vicmem = 0x8000;
            break;
        case 2:
            vic->vicmem = 0x4000;
            break;
        case 3:
            vic->vicmem = 0x0000;
            break;
    }
    adaptVICBaseAddrs(true);
    uint8_t pos = stallTaken ? (numofcycles + writeCycleOffset())
                             : (stalledEnd(numofcycles, writeCycleOffset() + 1, trailingWrites()) - 1);
    vic->recordWrite(pos + 2, 0x40, vic->vicmem >> 8, 0);

    // The same register drives the serial bus, through inverting buffers. A
    // line is released only by driving its bit with a zero: a one pulls the
    // line low, and so does leaving the bit as an input, because the pin then
    // floats high through its pull up and the inverter turns that into a
    // pulled down line. Frodo builds the same value as "~pra & ddra", a set
    // bit meaning the line is high (src/CIA.cpp, write_pa).
    uint8_t released = static_cast<uint8_t>(~val & ddra);
    bool    atnWas   = iecLines.atnLow();
    bool    clkWas   = iecLines.c64Clk;
    bool    dataWas  = iecLines.c64Data;
    iecLines.c64Atn  = (released & 0x08) == 0;
    iecLines.c64Clk  = (released & 0x10) == 0;
    iecLines.c64Data = (released & 0x20) == 0;
    // A drive polling the bus reads something else from now on.
    if ((iecLines.c64Clk != clkWas) || (iecLines.c64Data != dataWas) || (iecLines.atnLow() != atnWas)) {
        drive.spinBreak();
    }
    if (iecLines.atnLow() != atnWas) {
        onAtnChanged();
    }
}

// The cycle of the line (VIC numbering, 1..63, more for a write the VIC held
// up past the end of the line) from which the VIC sees the write the current
// instruction makes. The instruction is still running, so any wait for BA
// before its write is not in numofcycles yet.
uint8_t CPUC64::vicWriteCycle() const {
    // The write lands on cycle pos+1 of the line, and the VIC acts on it from
    // the cycle after.
    uint8_t pos = stallTaken ? (numofcycles + writeCycleOffset())
                             : (stalledEnd(numofcycles, writeCycleOffset() + 1, trailingWrites()) - 1);
    return pos + 2;
}

// The raster line a write in cycle `eff` lands in: past cycle 63, the next.
uint16_t CPUC64::vicWriteLine(uint8_t eff) const {
    uint16_t line = vic->rasterline;
    if (eff > 63) {
        line = (line >= 311) ? 0 : line + 1;
    }
    return line;
}

// The VIC compares the raster with $d012 in every cycle, and raises the
// interrupt when the two come to match (VICE, src/viciisc/vicii-cycle.c). A
// $d011 or $d012 write that makes them match in the line it lands in fires it
// there and then. Edge of Disgrace's NMI sets $d012 to the line it is already
// on; compared only at the start of each line, that interrupt was lost, and
// every other frame of the effect with it.
//
// It fires on the change from no match to a match, judged against the cycle
// before. A write that lands in the first cycle of the next line, before the
// VIC has got there, decides that cycle here, and the VIC skips its own check
// at the start of the line. Writing $d012 the new line's number exactly then,
// while the old line matched, keeps the match without a gap, and nothing
// fires: VICE's rasterirq_hold holds the interrupt off line after line so.
void CPUC64::rasterCompareOnWrite(uint8_t eff, uint16_t line, uint8_t old11, uint8_t old12) {
    bool now = vic->rasterCompareMatches(line);
    if (eff <= 63) {
        if (now && !vic->rasterCompareMatchesWith(line, old11, old12)) {
            vic->raiseRasterIrq();
        }
        return;
    }
    bool prev  = vic->rasterCompareMatchesWith(vic->rasterline, old11, old12);
    bool first = (eff == 64) ? now : vic->rasterCompareMatchesWith(line, old11, old12);
    if ((first && !prev) || (now && !first)) {
        vic->raiseRasterIrq();
    }
    vic->compareDone = true;
}

// A read-modify-write first writes back the value it read. To $d012 that is
// the raster line itself, so INC $D012, the usual way to set up the second
// interrupt of a stable raster, fires the compare for the current line in
// that first write when the INC runs into the next line. Edge of Disgrace's
// floor part depends on it: its first IRQ is late in one frame, the INC lands
// in the next line, and without this the NOP slide runs out and the guard
// INC $D020 turns the border green.
// Only the CIA registers that change when read: the ICR, which a read
// acknowledges, and the time of day, which reading the hours latches and
// reading the tenths lets go. Bounty Bob acknowledges CIA 1 with STA $DC0D,X
// holding 0, which changes no mask bit: the read before the store does it.
void CPUC64::dummyRead(uint16_t addr, uint8_t offset) {
    if (!bankDIO || (addr < 0xdc00) || (addr > 0xddff)) {
        return;
    }
    uint8_t ciaidx = addr & 0x0f;
    if ((ciaidx != 0x0d) && (ciaidx != 0x08) && (ciaidx != 0x0b)) {
        return;
    }
    CIA& cia = (addr < 0xdd00) ? cia1 : cia2;
    cia.runTo(lineStart + numofcycles + offset + 1);
    cia.getCommonCIAReg(ciaidx);
}

void CPUC64::rmwDummyWrite(uint16_t addr, uint8_t val) {
    if (bankDIO && (addr >= 0xdc00) && (addr <= 0xddff) && ((addr & 0x0f) >= 0x04)) {
        // The CIA takes the first write too, a cycle before the second: INC
        // $DD0D writes back the flags it read, and with bit 7 set that turns
        // mask bits on. The ports are left out, where a value written back
        // unchanged does nothing.
        CIA& cia = (addr < 0xdd00) ? cia1 : cia2;
        cia.runTo(ioCycle(addr, true));
        cia.setCommonCIAReg(addr & 0x0f, val);
        return;
    }
    if (!bankDIO || (addr < 0xd000) || (addr > 0xd3ff)) {
        return;
    }
    uint8_t vicidx = (addr - 0xd000) % 0x40;
    if (vicidx == 0x19) {
        // INC $D019 and LSR $D019 acknowledge with this first write: it
        // writes back the flags as read, so it clears every one that was
        // set. The second write is usually zero in those bits.
        ackVicIrq(val, vicWriteCycle() - 3);
        return;
    }
    if ((vicidx >= 0x20) && (vicidx <= 0x24)) {
        // The colour stays, but on the 8565 the write shows the grey dot:
        // INC $D020 makes two, a group apart (VICE's screenpos).
        vic->recordWrite(vicWriteCycle() - 1, vicidx, val, 0);
        return;
    }
    if ((vicidx != 0x11) && (vicidx != 0x12)) {
        return;
    }
    // One cycle before the instruction's own write.
    uint8_t  eff   = vicWriteCycle() - 1;
    uint16_t line  = vicWriteLine(eff);
    uint8_t  old11 = vic->latchd011;
    uint8_t  old12 = vic->latchd012;
    if (vicidx == 0x11) {
        vic->latchd011 = val;
    } else {
        vic->latchd012 = val;
    }
    rasterCompareOnWrite(eff, line, old11, old12);
}

// A write to $d019: a one acknowledges that interrupt, a zero leaves it be,
// and bit 7 stays set while an enabled one is still pending. (An attempt at
// this once broke Bubble Bobble, but it stored the value written rather than
// what was left, and RMW instructions did not pass on their first write.)
//
// The write lands in position `pos` of the line. One that lets the line go
// after the CPU has seen it does not take the interrupt back: the CPU polled
// the line in the cycle before (irq-ack-vicii, from VICE's testprogs).
void CPUC64::ackVicIrq(uint8_t val, uint8_t pos) {
    nextLineRasterIrq(pos);
    collisionIrqTo(pos);
    bool    was  = vicIrqLine();
    uint8_t left = vic->vicreg[0x19] & 0x0f & ~val;
    if (left & vic->vicreg[0x1a] & 0x0f) {
        left |= 0x80;
    }
    vic->vicreg[0x19] = left;
    if (was && vicIrqWas && !vicIrqLine()) {
        vicFell   = true;
        vicFellAt = lineStart + pos;
    }
}

// The VIC raises the raster interrupt as the next line begins, in what is
// position 63 here. A $d019 access by an instruction that runs past the end
// of the line sees it already: the read finds the flag set, and the write
// acknowledges it. The VIC then skips its own check at the start of the line.
void CPUC64::nextLineRasterIrq(uint8_t pos) {
    if ((pos < 63) || vic->compareDone) {
        return;
    }
    uint16_t next = (vic->rasterline >= 311) ? 0 : vic->rasterline + 1;
    bool     was  = vicIrqLine();
    if (vic->rasterCompareMatches(next)) {
        vic->raiseRasterIrq();
    }
    vic->compareDone = true;
    if (!was && vicIrqLine()) {
        vicIrqAt  = lineStart + 63;
        vicIrqWas = true;
    }
}

// The VIC raises the sprite-sprite collision interrupt as the beam meets the
// collision, not at the end of the line, and only if $d01e was empty. A read
// of $d01e in position p has the collisions before beam 8 * p - 4, so the
// first one there is in the register from that position on.
// (irq-ack-vicii, from VICE's testprogs.)
void CPUC64::collisionIrq(uint8_t at) {
    if (collPos == 0) {
        collPos = 0xff;
        if (!(vic->vicreg[0x1a] & 4) || (vic->vicreg[0x1e] != 0)) {
            return;
        }
        int16_t beam = vic->firstSpriteSpriteBeam();
        if (beam != 0x7fff) {
            collPos = static_cast<uint8_t>((beam + 4) / 8 + 1);
        }
    }
    if (at < collPos) {
        return;
    }
    uint8_t pos = collPos;
    collPos     = 0xff;
    bool    was = vicIrqLine();
    uint8_t got = vic->probeSpriteSprite(8 * pos - 4);
    if ((got != 0) && (vic->vicreg[0x1e] == 0)) {
        vic->vicreg[0x1e] = got;
        vic->vicreg[0x19] |= 0x84;
    }
    if (!was && vicIrqLine()) {
        vicIrqAt  = lineStart + pos;
        vicIrqWas = true;
    }
}

void CPUC64::setMem(uint16_t addr, uint8_t val) {
    if (writeRamPage[addr >> 8] && (addr > 1)) {
        ram[addr] = val;
        return;
    }
    if (bankDIO && (addr >= 0xd000) && (addr <= 0xdfff)) {
        // ** VIC **
        if (addr <= 0xd3ff) {
            uint8_t vicidx = (addr - 0xd000) % 0x40;
            // The write lands on cycle pos+1 of the line (VIC numbering), and
            // the VIC acts on it from the cycle after. The instruction is still
            // running, so any wait for BA before its write is not in
            // numofcycles yet.
            uint8_t  eff       = vicWriteCycle();
            uint16_t wline     = vicWriteLine(eff);
            uint8_t  old11     = vic->latchd011;
            uint8_t  old12     = vic->latchd012;
            if (vicidx == 0x11) {
                bool wasBad = vic->badLineCondition();
                // only bit 7 of latch register d011 is used
                vic->latchd011      = val;
                vic->vicreg[vicidx] = val & 0x7f;
                // The VIC samples DEN in every cycle from cycle 1 of line $30
                // to cycle 1 of line $31, and once it has seen it set, bad
                // lines can happen for the rest of the frame (VICE,
                // vicii-cycle.c). A write from line $2f that lands after
                // cycle 1 of $30 leaves the old DEN there for a cycle; one in
                // line $30 that lands after cycle 1 of $31 is too late
                // (dentest's den01-49 and den10-48).
                if ((vic->rasterline == 0x30) && (val & 0x10) && (eff <= 64)) {
                    vic->badlinesenabled = true;
                }
                if ((vic->rasterline == 0x2f) && (eff > 64) && (old11 & 0x10)) {
                    vic->denBeforeWrite = true;
                }
                adaptVICBaseAddrs(false);
                bool isBad = vic->badLineCondition();
                if (eff <= 12) {
                    // In time for the VIC's decision in cycle 12.
                    setBadLineBa(11, isBad);
                } else if (isBad && !wasBad && (eff <= 54)) {
                    // A bad line started part way through: DMA delay.
                    setBadLineBa(eff - 1, true);
                }
                // And the next line's, which an instruction can run into.
                markSpriteTail();
                // The colour nibble of the next opcode is what the VIC reads
                // in the three cycles before it has the bus to itself.
                vic->recordWrite(eff, 0x11, val & 0x7f, ram[pc]);
            } else if (vicidx == 0x12) {
                vic->latchd012 = val;
            } else if (vicidx == 0x16) {
                vic->vicreg[vicidx] = val;
                adaptVICBaseAddrs(false);
                vic->recordWrite(eff, 0x16, val, 0);
            } else if (vicidx == 0x18) {
                vic->vicreg[vicidx] = val;
                adaptVICBaseAddrs(false);
                vic->recordWrite(eff, 0x18, val, 0);
            } else if (vicidx == 0x17) {
                vic->vicreg[vicidx] = val;
                vic->recordSpriteYExpand(eff, val);
            } else if ((vicidx >= 0x20) && (vicidx <= 0x24)) {
                vic->vicreg[vicidx] = val;
                vic->recordWrite(eff, vicidx, val, 0);
            } else if (vicidx == 0x19) {
                ackVicIrq(val, eff - 2);
            } else if ((vicidx == 0x1e) || (vicidx == 0x1f)) {
                vic->vicreg[vicidx] = 0;
            } else if (vicidx == 0x1a) {
                if (val & 0x06) {
                    vic->collisionsWatched = true;
                }
                // Bit 7 of $d019 follows whether an enabled interrupt is
                // pending.
                vic->vicreg[0x1a] = val;
                collisionIrqMoved();
                if (vic->vicreg[0x19] & val & 0x0f) {
                    vic->vicreg[0x19] |= 0x80;
                } else {
                    vic->vicreg[0x19] &= 0x7f;
                }
            } else if ((vicidx == 0x13) || (vicidx == 0x14)) {
                // The light pen latch cannot be written.
            } else {
                if ((vicidx <= 0x10) || ((vicidx >= 0x1b) && (vicidx <= 0x1d)) ||
                    ((vicidx >= 0x25) && (vicidx <= 0x2e))) {
                    vic->recordSpriteReg(eff, vicidx, val);
                }
                collisionIrqMoved();
                bool dmaReg = ((vicidx < 0x10) && (vicidx & 1)) || (vicidx == 0x15);
                if (dmaReg) {
                    vic->noteSpriteDmaWrite(eff);
                }
                vic->vicreg[vicidx] = val;
                if (dmaReg && (eff <= 56)) {
                    // In time for this line's DMA check: the fetches at its
                    // end change.
                    markSpriteTail();
                } else if (dmaReg) {
                    // Still in time for the next line's.
                    nextTailBaStale = true;
                }
            }
            if ((vicidx == 0x11) || (vicidx == 0x12)) {
                rasterCompareOnWrite(eff, wline, old11, old12);
            }
        }
        // ** SID **
        else if (addr <= 0xd7ff) {
            uint8_t sididx = addr & 0x1f;

            sidreg[sididx] = val;
            sidReadback.runTo(ioCycle(addr, true));
            sidReadback.write(sididx, val);
        }
        // ** Colorram **
        else if (addr <= 0xdbff) {
            vic->colormap[addr - 0xd800] = val;
        }
        // ** CIA 1 **
        else if (addr <= 0xdcff) {
            uint8_t ciaidx = (addr - 0xdc00) % 0x10;
            if ((ciaidx == 0x00) || (ciaidx == 0x01)) {
                // The port register takes the whole byte, whatever the data
                // direction: a bit made an output later drives what was
                // written before (lplatency relies on it).
                cia1.ciaReg[ciaidx] = val;
            } else {
                cia1.runTo(ioCycle(addr, true) + 1);
                cia1.setCommonCIAReg(ciaidx, val);
            }
            if ((ciaidx == 0x01) || (ciaidx == 0x03)) {
                // PB4 is the light pen line. A bit set as an input floats
                // high.
                uint8_t eff = vicWriteCycle();
                bool    low = !((cia1.ciaReg[0x01] | ~cia1.ciaReg[0x03]) & 0x10);
                vic->lightPenLine(low, vicWriteLine(eff), (eff > 63) ? eff - 63 : eff);
            }
        }
        // ** CIA 2 **
        else if (addr <= 0xddff) {
            uint8_t ciaidx = (addr - 0xdd00) % 0x10;
            if ((ciaidx == 0x00) || (ciaidx == 0x02)) {
                syncDrive(writeCycleOffset() + 1);
            }
            if (ciaidx == 0x00) {
                cia2.ciaReg[ciaidx] = val;
                applyCia2PortA();
            } else if (ciaidx == 0x02) {
                // The data direction decides which of the port's bits actually
                // drive the serial bus, and which of the VIC bank bits float
                // high, so both have to be recomputed when it changes and not
                // only when the port itself is written. A loader that turns ATN
                // into an output while the latch bit is already set asserts ATN
                // by writing here alone, and without this the drive never sees
                // the edge it is waiting for.
                cia2.setCommonCIAReg(ciaidx, val);
                applyCia2PortA();
            } else {
                cia2.runTo(ioCycle(addr, true) + 1);
                cia2.setCommonCIAReg(ciaidx, val);
            }
        }
        // ** I/O 1 and 2: a cartridge's registers **
        else if (cart != nullptr) {
            cart->ioWrite(addr, val);
            if (cart->changed) {
                cartridgeChanged();
            }
        }
    }
    // ** the 6510's own port: $00 the direction, $01 the data **
    else if (addr == 0x0000) {
        // A bit 6 or 7 turned from output to input keeps the level it drove.
        for (uint8_t bit = 0x40; bit != 0; bit <<= 1) {
            if ((portDir & bit) && ((portDir ^ val) & bit)) {
                chargePortBit(bit, portData);
            }
        }
        portDir = val;
        writePortRam(addr);
        updatePort();
    } else if (addr == 0x0001) {
        for (uint8_t bit = 0x40; bit != 0; bit <<= 1) {
            if (portDir & bit) {
                chargePortBit(bit, val);
            }
        }
        portData = val;
        writePortRam(addr);
        updatePort();
    }
    // ** ram **
    // In Ultimax mode only what has no RAM behind it gets here: the
    // cartridge's ROM and the unconnected areas, where a write goes nowhere.
    else if (!ultimax) {
        ram[addr] = val;
    }
}

// A write to $00 or $01 goes to the port, but the RAM under it is still
// written: with whatever the VIC left on the bus in that cycle's first half,
// since the 6510 does not drive its value onto it. Only the VIC sees that RAM.
// VICE: zero_store() in c64mem.c, with vicii_read_phi1(). The testprogs'
// general/ram0001 checks it through sprite collisions.
void CPUC64::writePortRam(uint16_t addr) {
    uint8_t pos = ioCycle(addr, true) - lineStart;
    ram[addr]   = vic->phi1Byte((pos % 63) + 1);
}

uint8_t *CPUC64::getSidRegs() {
    return sidreg;
}

// Kernal jump table entries for the serial routines. Each holds a JMP to the
// real routine, so the address to trap is read from the ROM rather than being
// hardcoded to a particular Kernal revision.
struct IecTrapVector {
    uint16_t    jumpTableAddr;
    const char* name;
};

static const IecTrapVector kIecTrapVectors[CPUC64::IEC_TRAP_COUNT] = {
    {0xFFB1, "LISTEN"},  // IEC_TRAP_LISTEN
    {0xFFB4, "TALK"},    // IEC_TRAP_TALK
    {0xFF93, "SECOND"},  // IEC_TRAP_SECOND
    {0xFF96, "TKSA"},    // IEC_TRAP_TKSA
    {0xFFA8, "CIOUT"},   // IEC_TRAP_CIOUT
    {0xFFA5, "ACPTR"},   // IEC_TRAP_ACPTR
    {0xFFAB, "UNTLK"},   // IEC_TRAP_UNTLK
    {0xFFAE, "UNLSN"},   // IEC_TRAP_UNLSN
};

// Kernal status byte, and the values the serial routines report through it.
// Taken from Frodo's IEC.h, which is the reference for what these routines
// hand back: a write with nobody listening reports $03 rather than just the
// write timeout bit, and a read past the end reports $02 on its own.
//
// Frodo (C) 1994-1997, 2002 Christian Bauer, GPL version 2 or later.
static const uint16_t KERNAL_STATUS       = 0x90;
static const uint8_t  STATUS_READ_TIMEOUT = 0x02;  // Frodo ST_READ_TIMEOUT
static const uint8_t  STATUS_TIMEOUT      = 0x03;  // Frodo ST_TIMEOUT
static const uint8_t  STATUS_EOI          = 0x40;  // Frodo ST_EOF
static const uint8_t  STATUS_NOT_PRESENT  = 0x80;  // Frodo ST_NOTPRESENT

static const uint8_t OPCODE_JAM = 0x02;
static const uint8_t OPCODE_JMP = 0x4C;
static const uint8_t OPCODE_RTS = 0x60;

bool CPUC64::installIecTraps() {
    if (iecTrapsActive) return true;

    // Resolve every routine first, so a Kernal that does not look the way we
    // expect leaves the ROM untouched rather than half patched.
    uint16_t resolved[IEC_TRAP_COUNT];
    for (int i = 0; i < IEC_TRAP_COUNT; i++) {
        uint16_t entry = kIecTrapVectors[i].jumpTableAddr;
        uint16_t off   = entry - 0xE000;
        if (kernal_rom[off] != OPCODE_JMP) {
            ESP_LOGE(TAG, "kernal jump table entry for %s is not a JMP", kIecTrapVectors[i].name);
            return false;
        }
        resolved[i] = static_cast<uint16_t>(kernal_rom[off + 1] | (kernal_rom[off + 2] << 8));
        if (resolved[i] < 0xE000) {
            ESP_LOGE(TAG, "%s points outside the kernal at $%04x", kIecTrapVectors[i].name, resolved[i]);
            return false;
        }
    }

    for (int i = 0; i < IEC_TRAP_COUNT; i++) {
        iecTrapAddr[i]      = resolved[i];
        uint16_t off        = resolved[i] - 0xE000;
        iecTrapSavedByte[i] = kernal_rom[off];
        kernal_rom[off]     = OPCODE_JAM;
        ESP_LOGI(TAG, "trapped %s at $%04x", kIecTrapVectors[i].name, resolved[i]);
    }
    iecTrapsActive = true;
    return true;
}

void CPUC64::removeIecTraps() {
    if (!iecTrapsActive) return;
    for (int i = 0; i < IEC_TRAP_COUNT; i++) {
        kernal_rom[iecTrapAddr[i] - 0xE000] = iecTrapSavedByte[i];
    }
    iecTrapsActive = false;
}

// Services one trapped Kernal call. Returns false when the address is not one
// of ours, which means a real JAM.
bool CPUC64::handleIecTrap(uint16_t addr) {
    if (!iecTrapsActive) return false;

    int which = -1;
    for (int i = 0; i < IEC_TRAP_COUNT; i++) {
        if (iecTrapAddr[i] == addr) {
            which = i;
            break;
        }
    }
    if (which < 0) return false;

    switch (which) {
        case IEC_TRAP_LISTEN:
            if (!iecbus.listen(a)) ram[KERNAL_STATUS] |= STATUS_NOT_PRESENT;
            break;
        case IEC_TRAP_TALK:
            if (!iecbus.talk(a)) ram[KERNAL_STATUS] |= STATUS_NOT_PRESENT;
            break;
        case IEC_TRAP_SECOND:
            if (!iecbus.second(a)) ram[KERNAL_STATUS] |= STATUS_NOT_PRESENT;
            break;
        case IEC_TRAP_TKSA:
            if (!iecbus.tksa(a)) ram[KERNAL_STATUS] |= STATUS_NOT_PRESENT;
            break;
        case IEC_TRAP_CIOUT:
            if (!iecbus.ciout(a)) ram[KERNAL_STATUS] |= STATUS_TIMEOUT;
            break;
        case IEC_TRAP_ACPTR: {
            uint8_t value = 0;
            bool    eoi   = false;
            if (iecbus.acptr(&value, &eoi)) {
                a = value;
                if (eoi) ram[KERNAL_STATUS] |= STATUS_EOI;
            } else {
                a                   = 0;
                ram[KERNAL_STATUS] |= STATUS_READ_TIMEOUT;
            }
            // ACPTR leaves the byte in the accumulator, so mirror what a load
            // would have done to the flags.
            zflag = (a == 0);
            nflag = (a & 0x80) != 0;
            break;
        }
        case IEC_TRAP_UNTLK:
            iecbus.untalk();
            break;
        case IEC_TRAP_UNLSN:
            iecbus.unlisten();
            break;
        default:
            return false;
    }
    return true;
}

// ATN going low is the drive's cue to look at the bus, so it has to be woken
// even if it had parked itself.
bool CPUC64::enableTrueDrive(uint8_t* romImage, DiskImage* image) {
    if (romImage == nullptr) return false;

    // The traps and the real drive cannot both answer device 8.
    removeIecTraps();

    drive.setLines(&iecLines);
    drive.setRom(romImage);
    drive.setDisk(image);
    if (!drive.ready()) return false;

    iecLines.reset();
    drive.reset();
    driveCycleDebt   = 0;
    driveUndue       = 0;
    driveClockRest   = 0;
    trueDriveEnabled = true;
    ESP_LOGI(TAG, "true drive emulation on");
    return true;
}

void CPUC64::disableTrueDrive() {
    if (!trueDriveEnabled) return;
    trueDriveEnabled = false;
    drive.setDisk(nullptr);
    iecLines.reset();
    driveCycleDebt = 0;
    driveUndue     = 0;
    ESP_LOGI(TAG, "true drive emulation off");
}

void CPUC64::onAtnChanged() {
    if (!trueDriveEnabled) return;
    // The acknowledge gate depends on ATN, so the drive's outputs change the
    // moment ATN does, without the drive CPU running.
    drive.refreshIecOutputs();
}

// Runs the C64 up to `untilCycles` of this rasterline, giving the drive its
// turn along the way.
//
// The 1541 runs at very nearly the same speed as the C64, so it earns a cycle
// for every cycle the C64 spends, and the 1.5% its clock is faster by at the
// end of each line (emulateDriveCycles()). Following Frodo, the two are
// alternated an instruction at a time rather than a cycle at a time:
// whichever has fallen behind runs next. That is close enough for loaders
// that hand bytes back and forth over the bus, and far cheaper than stepping
// both cycle by cycle.
void CPUC64::executeUntilCycle(uint8_t untilCycles) {
    bool withDrive = trueDriveEnabled && drive.ready();

    while (numofcycles < untilCycles) {
        if (cpuhalted || jammed) {
            break;
        }

        if (withDrive) {
            // Everything owed so far is due now. A drive in a spin would only
            // go round it, so its time is left to pile up and paid in one go
            // where the drive is next looked at: the stall below, syncDrive()
            // or the end of the line. That runs the same drive instructions,
            // since the drive is always run until it has caught up with
            // everything due, whether that is done in one go or in pieces.
            driveUndue = 0;
            if ((driveCycleDebt > 0) && !drive.spinning()) {
                driveCycleDebt = drive.catchUp(driveCycleDebt);
            }
        }

        // The CIAs raise their interrupts on any cycle, and the 6510 takes
        // one between instructions if it came at least two cycles before.
        uint8_t beforeInterrupt = numofcycles;
        if (takeInterrupt()) {
            if (withDrive) {
                // The drive owes itself the interrupt sequence too.
                int owed        = static_cast<int>(static_cast<uint8_t>(numofcycles - beforeInterrupt));
                driveCycleDebt += owed;
                driveUndue     += owed;
            }
            continue;
        }

        logDebugInfo();
        instrPC        = pc;
        uint8_t opcode = getMem(pc++);

        // Whether the VIC will stop this instruction. It stops on a read, so
        // the reads after it, a fast loader's LDA $DD00 among them, see the
        // bus as it is once the VIC lets go. Spend the stall first, and let
        // the drive run through it, so that is what they see; counted after
        // the instruction instead, they would read the bus up to eight cycles
        // early and a timed loader takes the wrong bits.
        instrStart     = numofcycles;
        uint8_t length = baseCycles(opcode);
        uint8_t stall  = 0;
        stallCount     = 0;
        stallNoCount   = false;
        // Nothing to work out when BA is high over the whole instruction,
        // writes and the second part of JSR and BRK included: every read is
        // in that window, so instrEnd() could only say start + length.
        if (baAny && !baClear(numofcycles, numofcycles + length)) {
            recordStalls = true;
            stall        = instrEnd(numofcycles, opcode, length) - numofcycles - length;
            recordStalls = false;
        }
        if (stall != 0) {
            numofcycles += stall;
            if (withDrive) {
                driveCycleDebt += stall;
                payDriveDue();
            }
        }
        uint8_t before = numofcycles;
        bool    iBefore = iflag;
        stallTaken     = (stall != 0);
        execute(opcode);
        stallTaken = false;
        uint8_t spent = numofcycles - before;
        if ((spent != length) && baAny) {
            // A page crossing or a taken branch adds cycles, which can run
            // into a fetch too, whether or not the first ones were held.
            stallCount = 0;
            if (baClear(instrStart, instrStart + spent)) {
                numofcycles = instrStart + spent;
            } else {
                recordStalls = true;
                numofcycles  = stalledEnd(instrStart, spent, trailingWrites());
                recordStalls = false;
            }
        }
        // A taken branch that stays in its page does not look at the
        // interrupt lines in its third cycle, so one that came only then
        // waits for the end of the next instruction.
        branchHold = (spent == 3) && ((opcode & 0x1f) == 0x10);
        // CLI, SEI and PLP change the I flag in their last cycle, after the
        // lines were polled, so whether an interrupt comes right after them
        // goes by the flag as it was before.
        // (takeInterrupt() goes by iflag unless iHeld says otherwise. The
        // first test is cheap and lets most opcodes past.)
        if (((opcode & 0x0f) == 0x08) && ((opcode == 0x58) || (opcode == 0x78) || (opcode == 0x28))) {
            iPolled = iBefore;
            iHeld   = true;
            // A stall after the opcode fetch of CLI or SEI is a case of its
            // own (VICE, maincpu_steal_cycles()). The held cycle is repeated,
            // and by then CLI has cleared I, so the IRQ is not held back
            // after it; in SEI the stall does not count towards the delay.
            // irqdma's test 6b and 7b, measured on a real C64, agree with
            // both.
            uint32_t fetched = lineStart + instrStart + 1;
            bool     inside  = false;
            for (uint8_t i = 0; i < stallCount; i++) {
                inside = inside || (static_cast<int32_t>(stallFrom[i] - fetched) >= 0);
            }
            if ((opcode == 0x58) && inside) {
                iPolled = iflag;
            }
            stallNoCount     = (opcode == 0x78) && inside;
            stallNoCountFrom = fetched;
        }
        // BRK is an interrupt sequence too, and does not poll at its end.
        entered = (opcode == 0x00);

        if (withDrive) {
            // The drive owes itself whatever the C64 just spent.
            int owed        = static_cast<int>(static_cast<uint8_t>(numofcycles - before));
            driveCycleDebt += owed;
            driveUndue     += owed;
        }
    }
}

// Lets the drive run up to `offset` cycles into the instruction the C64 is
// executing, so a bus access sees the drive as it is on that very cycle. The
// two otherwise take turns a whole instruction at a time, and a fast loader
// that reads the bus on a fixed beat then reads it a few cycles early or late:
// enough, once sprites take cycles from the C64, to pick up the wrong bits.
void CPUC64::syncDrive(uint8_t offset) {
    if (!trueDriveEnabled || !drive.ready()) return;
    // Only the drive instructions that are over before the access: one still
    // running then has not made its write yet, since a store writes on its
    // last cycle. First whatever a spin left owing, which was all due by the
    // start of this instruction.
    payDriveDue();
    while (driveCycleDebt + offset >= static_cast<int>(drive.nextLength())) {
        driveCycleDebt -= static_cast<int>(drive.stepInstruction());
    }
}

// Where an instruction of `length` cycles that starts at position `start`
// really ends. One that reads while BA is low stops on that cycle and goes on
// once the VIC lets go; the `writes` it ends with go ahead regardless. What is
// left may run into the next fetch, so look again from where it resumed.
// Walks the reads of the instruction now running the way stalledEnd() does,
// and reports whether the last of them, the one before the writes, is where
// the CPU waited for BA.
bool CPUC64::dmaOnLastRead() const {
    if (!baAny) {
        return false;
    }
    uint8_t length = baseCycles(curopcode);
    uint8_t writes = trailingWrites();
    uint8_t reads  = (writes < length) ? (length - writes) : 0;
    uint8_t p      = instrStart;
    for (uint8_t i = 0; i < reads; i++) {
        bool held = false;
        if (p < BA_POSITIONS) {
            uint8_t q = baNextHigh(p);
            held      = (q != p);
            p         = q;
        }
        if (i + 1 == reads) {
            return held;
        }
        p++;
    }
    return false;
}

uint8_t CPUC64::stalledEnd(uint8_t start, uint8_t length, uint8_t writes) const {
    if (!baAny) {
        return start + length;
    }
    for (uint8_t guard = 0; guard < 6; guard++) {
        uint8_t readEnd = start + length - ((writes < length) ? writes : length);
        uint8_t p       = start;
        if ((p < readEnd) && (p < BA_POSITIONS)) {
            if (baClear(p, readEnd)) {
                // No read waits, which is the usual case.
                break;
            }
            uint8_t low = baNextLow(p);
            p           = (low < readEnd) ? low : readEnd;
        }
        if ((p >= BA_POSITIONS) && tailBad) {
            while ((p < readEnd) && !baLowAt(p)) {
                p++;
            }
        }
        if ((p >= readEnd) || ((p >= BA_POSITIONS) && !tailBad)) {
            break;
        }
        uint8_t q = (p < BA_POSITIONS) ? baNextHigh(p) : p;
        if (q >= BA_POSITIONS) {
            while (baLowAt(q)) {
                q++;
            }
        }
        if (recordStalls && (stallCount < MAX_STALLS)) {
            stallFrom[stallCount] = lineStart + p;
            stallTo[stallCount]   = lineStart + q;
            stallCount++;
        }
        length -= p - start;
        start = q;
    }
    return start + length;
}

// The bits of baWord[] word `base` / 32 that stand for positions from `from`
// up to, not including, `to`.
static constexpr uint32_t baBits(int from, int to, int base) {
    from -= base;
    to   -= base;
    if (from < 0) {
        from = 0;
    }
    if (to > 32) {
        to = 32;
    }
    if (from >= to) {
        return 0;
    }
    uint32_t below = (to == 32) ? ~0u : ((1u << to) - 1);
    return below & (~0u << from);
}

// markBa()'s bits for cycles first to last of the line, counted from 1, in
// each of the three words of baWord[].
struct BaSpan {
    uint32_t bits[3];
};
static constexpr BaSpan baSpan(int first, int last) {
    return {{baBits(first - 1, (last > 80) ? 80 : last, 0), baBits(first - 1, (last > 80) ? 80 : last, 32),
             baBits(first - 1, (last > 80) ? 80 : last, 64)}};
}
// What buildBaMask() and markSpriteTail() mark for sprite nr, worked out once.
static constexpr BaSpan headBa(int nr) {
    return (nr < 3) ? BaSpan{} : baSpan((1 + 2 * (nr - 3) - 3 < 1) ? 1 : 1 + 2 * (nr - 3) - 3, 1 + 2 * (nr - 3) + 1);
}
static constexpr BaSpan tailBa(int nr) {
    return (nr < 3) ? baSpan(55 + 2 * nr, 59 + 2 * nr) : baSpan(63 + 1 + 2 * (nr - 3) - 3, 63 + 1 + 2 * (nr - 3) + 1);
}
static constexpr BaSpan HEAD_BA[8]    = {headBa(0), headBa(1), headBa(2), headBa(3),
                                         headBa(4), headBa(5), headBa(6), headBa(7)};
static constexpr BaSpan TAIL_BA[8]    = {tailBa(0), tailBa(1), tailBa(2), tailBa(3),
                                         tailBa(4), tailBa(5), tailBa(6), tailBa(7)};
static constexpr BaSpan TAIL_BA_LATE0 = baSpan(56, 59);

// Where the VIC holds BA low in this line, so the CPU stops on its next read.
// Positions count from 0 for the VIC's cycle 1, as numofcycles does.
//
// A bad line drops BA in cycle 12 and keeps it low to the end of cycle 54.
// Each sprite drops it three cycles before its pointer fetch and lets go after
// the two cycles of data that follow, so a sprite on its own takes five cycles
// and the next one along only two more. PAL pointer fetches are in cycle 58,
// 60 and 62 for sprites 0 to 2, and 1, 3, 5, 7 and 9 of the next line for 3 to
// 7, which is why sprite 3 already takes the bus at the end of this one.
// Frodo, src/VIC_SC.cpp, and Christian Bauer's VIC article, section 3.6.3.
void CPUC64::buildBaMask() {
    baWord[0] = 0;
    baWord[1] = 0;
    baWord[2] = 0;
    baAny     = false;
    baClearHi = 0;
    setBadLineBa(11, vic->badLineCondition());

    // Sprites 3 to 7 take the bus at the start of the line. The cycles before
    // 1 were marked by the previous line, as its tail.
    uint8_t now = vic->spriteFetchHead();
    for (uint8_t nr = 3; nr < 8; nr++) {
        if (now & (1 << nr)) {
            markBaBits(HEAD_BA[nr].bits);
        }
    }
    markSpriteTail();
}

void CPUC64::markSpriteTail() {
    // Nothing else holds BA from cycle 55 on: the bad line ends at 54.
    baWord[1] &= (1u << (54 - 32)) - 1;
    baWord[2] = 0;
    baClearHi = 0;
    // An instruction or interrupt that runs on past the end of the line can
    // reach cycle 12 of the next, and if that is a bad line it waits there.
    tailBad = vic->nextLineBad();
    if (tailBad) {
        nextTailBaStale = true;
        markBa(63 + 12, BA_POSITIONS);
    }
    uint8_t next = vic->spriteFetchTail();
    for (uint8_t nr = 0; nr < 8; nr++) {
        if (next & (1 << nr)) {
            if (nr < 3) {
                // Started by cycle 56's check alone, BA goes low from there.
                bool late = (nr == 0) && vic->spriteZeroLateStart();
                markBaBits(late ? TAIL_BA_LATE0.bits : TAIL_BA[nr].bits);
            } else {
                markBaBits(TAIL_BA[nr].bits);
            }
        }
    }
}

// As markSpriteTail() marks the sprites, five cycles each from the next
// line's cycle 55 + 2 * nr.
void CPUC64::predictNextTail() const {
    uint8_t next = vic->spriteFetchTailNext();
    nextTailBa   = 0;
    for (uint8_t nr = 0; nr < 8; nr++) {
        if (next & (1 << nr)) {
            nextTailBa |= 0x1fu << (2 * nr);
        }
    }
    nextTailBaStale = false;
}

// Marks cycles first to last of the line, counted from 1, as BA low.
void CPUC64::markBa(int first, int last) {
    static_assert(BA_POSITIONS == 80, "baSpan() stops at 80");
    baAny     = true;
    baClearHi = 0;
    if (last > BA_POSITIONS) {
        last = BA_POSITIONS;
    }
    baWord[0] |= baBits(first - 1, last, 0);
    baWord[1] |= baBits(first - 1, last, 32);
    baWord[2] |= baBits(first - 1, last, 64);
}

void CPUC64::setBadLineBa(uint8_t from, bool on) {
    baAny     = baAny || on;
    baClearHi = 0;
    uint32_t low0 = baBits(from, 54, 0);
    uint32_t low1 = baBits(from, 54, 32);
    if (on) {
        baWord[0] |= low0;
        baWord[1] |= low1;
    } else {
        baWord[0] &= ~low0;
        baWord[1] &= ~low1;
    }
}

bool CPUC64::baClearFrom(unsigned from, unsigned to) const {
    if (from >= BA_POSITIONS) {
        return false;
    }
    baClearLo = from;
    baClearHi = baNextLow(from);
    return to <= baClearHi;
}

uint8_t CPUC64::baNextLow(uint8_t p) const {
    uint8_t  w    = p >> 5;
    uint32_t bits = baWord[w] & (~0u << (p & 31));
    while (bits == 0) {
        if (++w == 3) {
            return BA_POSITIONS;
        }
        bits = baWord[w];
    }
    uint8_t q = (w << 5) + __builtin_ctz(bits);
    return (q < BA_POSITIONS) ? q : BA_POSITIONS;
}

uint8_t CPUC64::baNextHigh(uint8_t p) const {
    // The bits past BA_POSITIONS are clear, so this stops at BA_POSITIONS.
    uint8_t  w    = p >> 5;
    uint32_t bits = ~baWord[w] & (~0u << (p & 31));
    while (bits == 0) {
        w++;
        bits = ~baWord[w];
    }
    uint8_t q = (w << 5) + __builtin_ctz(bits);
    return (q < BA_POSITIONS) ? q : BA_POSITIONS;
}

void CPUC64::emulateDriveCycles(unsigned int c64Cycles) {
    if (!trueDriveEnabled || !drive.ready()) return;

    // The drive's clock is 1 MHz and a PAL C64's 985248 Hz, so the drive is
    // owed 1.5% more cycles than the C64 spent: very nearly one more a line,
    // 294 a frame. With one per C64 cycle, every revolution of the disk took
    // 3 ms too long, and a fast loader's block came round 1% later than in
    // VICE, which runs the drive on its own clock. (Frodo, which this follows
    // otherwise, gives it one cycle per C64 cycle.)
    driveClockRest += c64Cycles * (DRIVE_CLOCK_HZ - C64_CLOCK_HZ);
    unsigned int extra = driveClockRest / C64_CLOCK_HZ;
    driveClockRest -= extra * C64_CLOCK_HZ;
    driveCycleDebt += static_cast<int>(extra);

    // What a spin left owing, short of the instruction that ended the line,
    // which the drive is not due until the next one, as it would not be
    // without the spin either. The extra cycles are due now.
    payDriveDue();

    // Timers keep running even while the drive is parked, so an interrupt it
    // is waiting on still arrives.
    drive.countTimers(c64Cycles + extra);
}

void CPUC64::cmd6502halt() {
    // The JAM opcode has already been fetched, so the trapped routine starts
    // one byte back.
    if (handleIecTrap(pc - 1)) {
        execute(OPCODE_RTS);
        return;
    }
    jammed = true;
    ESP_LOGE(TAG, "illegal code, cpu halted, pc = %x", pc - 1);
}

/*
void CPUC64::cmd6502nop1a() {
  ESP_LOGI(TAG, "nop: %d", micros());
  numofcycles += 2;
}
*/

uint8_t CPUC64::getA() {
    return a;
}

uint8_t CPUC64::getX() {
    return x;
}

uint8_t CPUC64::getY() {
    return y;
}

uint8_t CPUC64::getSP() {
    return sp;
}

uint8_t CPUC64::getSR() {
    return sr;
}

uint16_t CPUC64::getPC() {
    return pc;
}

uint32_t CPUC64::ioCycle(uint16_t addr, bool write) const {
    uint8_t offset;
    if (write) {
        offset = writeCycleOffset();
    } else if (static_cast<uint16_t>(addr + 1) == pc) {
        // The opcode or an operand, fetched from I/O: code running in the
        // timer registers. These come in order from the instruction's first
        // cycle. curopcode is not this instruction's yet for the opcode, so
        // the address is what tells.
        offset = static_cast<uint8_t>(addr - instrPC);
    } else {
        // A data read is the last cycle, or for a read-modify-write the one
        // before its two writes. An indexed read whose index carried into
        // the high byte reads a cycle later, after the cycle spent fixing it.
        offset = baseCycles(curopcode) - 1 - trailingWrites();
        if (pageCrossDelaysRead(curopcode)) {
            offset += pagecrossed;
        }
    }
    return lineStart + numofcycles + offset;
}

// The seven cycles of an interrupt sequence are two reads, three pushes and
// the two reads of the vector, and the VIC stops it on a read as it would an
// instruction. The vector is chosen after the pushes, so an NMI can still take
// over an IRQ then, as it can a BRK.
void CPUC64::interruptSequence(bool nmi) {
    stallCount     = 0;
    stallNoCount   = false;
    recordStalls   = true;
    uint8_t pushed = stalledEnd(numofcycles, 5, 3);
    numofcycles    = pushed - 5;
    uint16_t vector = (nmi || nmiHijacks()) ? 0xfffa : 0xfffe;
    setPCToIntVec(getMem(vector) + (getMem(vector + 1) << 8), false);
    numofcycles  = stalledEnd(pushed, 2, 0);
    recordStalls = false;
}

bool CPUC64::nmiHijacks() {
    if (deactivateCIA2) {
        return false;
    }
    // As VICE (6510core.c, BRK and DO_INTERRUPT): the vector is chosen after
    // the status is pushed in cycle 5, and an NMI is seen there if it came
    // two cycles before.
    uint32_t start = lineStart + numofcycles;
    cia2.catchUp(start + 4);
    if (cia2.edge && (static_cast<int32_t>(start + 3 - cia2.riseAt) >= 0)) {
        cia2.edge = false;
        return true;
    }
    return false;
}

bool CPUC64::pressFreeze() {
    if ((cart == nullptr) || !cart->hasFreezer()) {
        return false;
    }
    freezePressed.store(true, std::memory_order_release);
    return true;
}

// The freeze button, between two instructions at the start of a line. The
// button pulls the NMI line low, and the cartridge changes the memory map only
// once the CPU has answered: in the interrupt sequence, after its three
// pushes, which nothing but an interrupt does three of in a row (the 1541
// Ultimate's freezer.vhd and Sidekick64's kernel_kcs.cpp wait for the same).
// So no instruction of the program runs with the freezer's memory map, and the
// CPU gets the vector from the cartridge. The pushes go to the stack, which is
// RAM in either map, so changing it just before the sequence is the same.
//
// The NMI line is shared: while CIA 2 holds it low there is no edge, and the
// button waits, as RESTORE does.
void CPUC64::takeFreeze() {
    if ((cart == nullptr) || !cart->hasFreezer() || jammed) {
        freezePressed.store(false, std::memory_order_relaxed);
        return;
    }
    // Right after an interrupt sequence, the handler's first instruction runs
    // before another can be taken.
    if (cia2.irqLine || entered) {
        return;
    }
    freezePressed.store(false, std::memory_order_relaxed);
    cia2.edge  = false;
    branchHold = false;
    iHeld      = false;
    cart->freeze();
    if (cart->changed) {
        cartridgeChanged();
    }
    interruptSequence(true);
    entered = true;
}

// How many cycles the CPU has had to notice a line that went active at
// `rise`, by `now`. VICE counts a stall as one cycle, however long it is, and
// only if no cycle was counted before it (maincpu_steal_cycles()); only the
// last instruction's stalls are kept, which is all that can matter for the
// two or three cycles that are asked for. SEI's exception to that is for
// the IRQ only (maincpu_steal_cycles() again); irqdma's nmitest6, measured on
// a real C64, agrees.
uint32_t CPUC64::cyclesSeen(uint32_t rise, uint32_t now, bool nmi) const {
    int32_t seen = static_cast<int32_t>(now - rise);
    if (seen <= 0) {
        return 0;
    }
    bool inStall = false;
    for (uint8_t i = 0; i < stallCount; i++) {
        int32_t from = static_cast<int32_t>(stallFrom[i] - rise);
        int32_t to   = static_cast<int32_t>(stallTo[i] - rise);
        bool counts = nmi || !stallNoCount || (static_cast<int32_t>(stallFrom[i] - stallNoCountFrom) < 0);
        if ((from <= 0) && (to > 0) && counts) {
            inStall = true;
        }
        if (from < 0) {
            from = 0;
        }
        if (to > seen) {
            to = seen;
        }
        if (to > from) {
            seen -= to - from;
        }
    }
    return static_cast<uint32_t>(seen) + (inStall ? 1 : 0);
}

// Whether CIA 1's line was up at the poll, `lag` cycles before `now`.
bool CPUC64::cia1LineAtPoll(uint32_t now, uint32_t lag) {
    bool line = cia1.irqLine;
    if (cia1.fell) {
        cia1.fell = false;
        line      = line || (cyclesSeen(cia1.fallAt, now) < lag);
    }
    return line && (cyclesSeen(cia1.riseAt, now) >= lag);
}

bool CPUC64::takeInterruptSlow() {
    uint32_t now = lineStart + numofcycles;
    // The CPU polls the lines in the second to last cycle of an instruction,
    // so they have to have gone active at least two cycles before its end;
    // three after a branch that held them (see executeUntilCycle).
    // An interrupt sequence does not poll the lines at its end: whatever
    // came during it waits for the first instruction of the handler.
    if (entered) {
        entered    = false;
        branchHold = false;
        iHeld      = false;
        vicFell    = false;
        return false;
    }
    uint32_t lag = branchHold ? 3 : 2;
    branchHold   = false;
    bool masked  = iHeld ? iPolled : iflag;
    iHeld        = false;
    if (!deactivateCIA2) {
        cia2.catchUp(now - 1);
        // NMI is an edge, latched inside the 6502: once the line has gone
        // low it comes, even if reading $dd0d lets the line go again before
        // the CPU gets to it (Lorenz's icr01).
        if (cia2.edge && (cyclesSeen(cia2.riseAt, now, true) >= lag)) {
            cia2.edge = false;
            interruptSequence(true);
            entered = true;
            return true;
        }
    }
    // The VIC's line is a level, like CIA 1's: an interrupt held off by the I
    // flag comes in as soon as RTI or CLI clears it, not a line later. A
    // change made by a write or a collision is seen here first.
    bool vicLine = vicIrqLine();
    if (vicLine && !vicIrqWas) {
        vicIrqAt = now;
    }
    vicIrqWas = vicLine;
    bool vicUp = vicLine;
    if (vicFell) {
        vicFell = false;
        vicUp   = vicUp || (static_cast<int32_t>(now - vicFellAt) < 3);
    }
    if (!masked) {
        if (vicUp && (cyclesSeen(vicIrqAt, now) >= lag)) {
            interruptSequence(false);
            entered = true;
            return true;
        }
        cia1.catchUp(now - 1);
        // A read of ICR in this instruction may have let it go after the
        // poll.
        if ((cia1.irqLine | cia1.fell) && cia1LineAtPoll(now, lag)) {
            interruptSequence(false);
            entered = true;
            return true;
        }
    }
    return false;
}

void CPUC64::logDebugInfo() {
    if (debug && (debuggingstarted || (debugstartaddr == 0) || (pc == debugstartaddr))) {
        debuggingstarted = true;
        // debug (use LOGE because LOGI doesn't work here...)
        ESP_LOGE(TAG, "pc: %2x, cmd: %s, a: %x, x: %x, y: %x, sp: %x, sr: %x", pc, cmdName[getMem(pc)], a, x, y, sp,
                 sr);
    }
}

void IRAM_ATTR CPUC64::run() {
    // pc *must* be set externally!
    cpuhalted             = false;
    debug                 = false;
    debugstartaddr        = 0;
    debuggingstarted      = false;
    numofcycles           = 0;
    while (true) {
        if (cpuhalted) {
            continue;
        }

        if (tapeCmd.load(std::memory_order_relaxed) != TAPE_NONE) {
            takeTapeRequest();
        }

        vic->nextRasterline();
        collisionIrqMoved();
        buildBaMask();

        // The raster interrupt goes up in cycle 1. takeInterrupt() lets it in
        // once it has been up two cycles, which may be an instruction into the
        // line; VICE has the same two cycle rule (interrupt_check_irq_delay).
        if (vicIrqLine() && !vicIrqWas) {
            vicIrqAt = lineStart;
        }
        vicIrqWas = vicIrqLine();

        // numofcycles is the position in the line, counted from 0 for the
        // VIC's cycle 1. It starts with what the last instruction of the
        // previous line ran over by and the seven cycles of any interrupt
        // entered since, the raster IRQ just above included. Where the VIC
        // holds the CPU in the line is in baWord[], which setMem() keeps up to
        // date when a write to $d011 starts or cancels a bad line.

        if (__builtin_expect(freezePressed.load(std::memory_order_relaxed), 0)) {
            takeFreeze();
        }

        // Stopping where the VIC raises a sprite-sprite collision interrupt,
        // if it is enabled and there is one in this line. A sprite register
        // written after that was worked out moves it, and the next stop
        // finds out; one written after the last stop raises it at the end of
        // the line.
        for (;;) {
            if (collPos == 0) {
                collisionIrq(numofcycles);
            }
            uint8_t to = collPos;
            if (to >= 63) {
                break;
            }
            executeUntilCycle(to);
            if (numofcycles < to) {
                break;
            }
            collisionIrq(numofcycles);
        }
        executeUntilCycle(63);

        // The CIAs count every cycle, the ones the VIC took from the CPU as
        // well; they are brought up to date when they are looked at.
        cia1.runTo(lineStart + 63);
        cia2.runTo(lineStart + 63);
        if (vic->rasterline == 311) {
            // Its clock is 32 bits too; a frame keeps it from falling behind.
            sidReadback.runTo(lineStart + 63);
        }

        // The drive's timers run on, whatever the C64 was doing.
        emulateDriveCycles(63);

        // Carry what the last instruction ran past the end of the line, and
        // charge everything from here on - the sprite collision IRQ and the
        // restore NMI below, and the raster IRQ at the top of the next line -
        // to the next one.
        numofcycles = (numofcycles > 63) ? numofcycles - 63 : 0;
        lineStart += 63;
        // draw rasterline
        vic->drawRasterline();
        // The NMI line is shared, and an edge on it is what counts.
        if (restorenmi && !cia2.irqLine && !jammed) {
            restorenmi = false;
            setPCToIntVec(getMem(0xfffa) + (getMem(0xfffb) << 8), false);
        }

        // throttle CPU at end of frame, and wait for the frame to be displayed
        if (vic->rasterline == 311) {
#ifndef HOST_BUILD
            // A frame that is already due before this one is finished means
            // the emulation is behind. Drawing is the dearest part of it, so
            // leave the next frame undrawn, though never more than three in a
            // row. The host build keeps every frame, for screenshots that
            // repeat.
            bool behind = uxSemaphoreGetCount(frameRateMutex) > 0;
            if (behind && (vic->skipRun < 3)) {
                vic->skipDraw = true;
                vic->skipRun++;
            } else {
                vic->skipDraw = false;
                vic->skipRun  = 0;
            }
#else
            if (hostSkip) {
                vic->skipDraw = (vic->skipRun++ % (hostSkip + 1)) != 0;
            }
#endif
            (vic->skipDraw ? vic->framesSkipped : vic->framesDrawn).fetch_add(1, std::memory_order_relaxed);
            xSemaphoreTake(frameRateMutex, 1000);
            // the menu can change the ports at any time, so pick the change up here
            // instead of hitting the data store on every single CIA 1 read
            updateJoystickPorts();
            feedKeyboard();
            if (runWhenReady != 0) {
                watchForReady();
            }
        }
    }
}

// Types into the kernal's keyboard buffer rather than the matrix: the buffer
// is what the matrix feeds anyway, and it needs no scancode table. $c6 is how
// many characters are waiting and $0277 the buffer, ten long; the rest waits
// until the kernal has taken those.
void CPUC64::feedKeyboard() {
    const char* text = typeAhead;
    if (text == nullptr) {
        return;
    }
    if (*text == 0) {
        typeAhead = nullptr;
        return;
    }
    if (ram[0x00c6] != 0) {
        return;
    }
    uint8_t n = 0;
    while ((n < 8) && (text[n] != 0)) {
        ram[0x0277 + n] = static_cast<uint8_t>(text[n]);
        n++;
    }
    ram[0x00c6] = n;
    typeAhead   = text + n;
}

// A tapeRequest() from another task, on the emulation's own between two
// rasterlines, with CIA 1 brought up to now first: PLAY pressed here starts
// the tape from this cycle.
void CPUC64::takeTapeRequest() {
    uint8_t cmd = tapeCmd.load(std::memory_order_acquire);
    cia1.runTo(clock());
    switch (cmd) {
        case TAPE_INSERT_PLAY:
            datasette.insert(tapeCmdImage);
            datasette.followMotor(!(portDir & portData & 0x20));
            datasette.play();
            break;
        case TAPE_PLAY:
            if (!datasette.playing()) {
                datasette.followMotor(!(portDir & portData & 0x20));
            }
            datasette.play();
            break;
        case TAPE_STOP:
            datasette.stop();
            break;
        case TAPE_EJECT:
            datasette.eject();
            break;
        case TAPE_REWIND:
            datasette.rewind();
            break;
        default:
            break;
    }
    tapeCmd.store(TAPE_NONE, std::memory_order_release);
}

// Once a frame after typeThenRun(): BASIC waits for a key in $E5CD-$E5D5, so
// the command has started once the PC is seen outside that loop with the
// text all taken, and has finished once it is back.
void CPUC64::watchForReady() {
    bool atReady = (pc >= 0xe5cd) && (pc <= 0xe5d5);
    if (runWhenReady == 1) {
        if ((typeAhead == nullptr) && (ram[0x00c6] == 0) && !atReady) {
            runWhenReady = 2;
        }
    } else if (atReady && (ram[0x00c6] == 0)) {
        runWhenReady = 0;
        typeText("RUN\r");
    }
}

void CPUC64::initMemAndRegs() {
    ESP_LOGI(TAG, "CPUC64::initMemAndRegs");
    // A reset lets PLAY up, as VICE's DatasetteResetWithCPU does.
    datasette.stop();
    runWhenReady  = 0;
    jammed        = false;
    portDir       = 0;
    portData      = 0;
    portOut       = 0;
    portHeld      = 0;
    portFading[0] = false;
    portFading[1] = false;
    // A cartridge comes out of reset with the C64, in its first bank.
    if (cart != nullptr) {
        cart->reset();
        cartridgeChanged();
    }
    setMem(0, 0x2f);
    setMem(1, 0x37);
    setMem(0x8004, 0);
    sp            = 0xFF;
    iflag         = true;
    dflag         = false;
    bflag         = false;
    restorenmi    = false;
    freezePressed.store(false, std::memory_order_relaxed);
    // Through the memory map rather than from the KERNAL, since an Ultimax
    // cartridge supplies its own vector.
    pc            = getMem(0xfffc) + (getMem(0xfffd) << 8);
}

void CPUC64::init(uint8_t* ram, uint8_t* charrom, VIC* vic, C64Emu* c64emu) {
    ESP_LOGI(TAG, "CPUC64::init");
    this->ram     = ram;
    this->charrom = charrom;
    mapConfig     = 0xff;  // readPage[] has to be built for this ram
    this->vic     = vic;
    this->c64emu  = c64emu;
    // The CIAs, $dc00-$ddff, are all dummyRead() acts on.
    dummyReadMask  = 0xfe00;
    dummyReadMatch = 0xdc00;
    measuredcycles.store(0, std::memory_order_release);
    adjustcycles.store(0, std::memory_order_release);
    joystickmode         = 0;
    kbjoystickmode       = 0;
    padjoystickmode      = 0;
    deactivateCIA2       = false;
    numofcycles          = 0;
    numofcyclespersecond = 0;
    try {
        joystick.init();
    } catch (const JoystickInitializationException& e) {
        ESP_LOGI(TAG, "error in init. of joystick: %s - continue anyway", e.what());
    }

    // Setup refresh rate semaphore
    frameRateMutex = xSemaphoreCreateBinary();

    // RAM is not zero at power on. Roughly half the cells come up set, in a
    // pattern that depends on the chips and the board, and some programs
    // depend on it without meaning to. VICE's default for the C64 (ram.c,
    // testprogs/C64/raminitpattern): four bytes $00 and four $ff, starting
    // two bytes in, inverted in $4000-$7fff and $c000-$ffff. VICE also flips
    // the odd random bit; this does not, so that runs repeat exactly.
    for (uint32_t a = 0; a < 0x10000; a++) {
        uint8_t v = (((a + 2) >> 2) & 1) ? 0xff : 0x00;
        ram[a]    = v ^ (((a >> 14) & 1) ? 0xff : 0x00);
    }

    // The datasette's read line is CIA 1's FLAG input.
    datasette.attach(&cia1);
    cia1.flagSource = &datasette;

    // Setup Memory for first boot
    initMemAndRegs();
}

uint8_t CPUC64::getVirtJoyValue(bool port2) {
    // Virtual joystick sources: the emulated keyboard joystick and a USB gamepad. In
    // two player mode they sit on different ports, otherwise both drive the same one.
    // All values are active low, so anding them wires the sources together.
    uint8_t port = port2 ? 2 : 1;
    uint8_t val  = 0xff;
    if (kbjoystickmode == port) {
        val &= c64emu->konsoolkb.getKBJoyValue();
    }
    if (padjoystickmode == port) {
        val &= c64emu->konsoolkb.getGamepadJoyValue();
    }
    // A mouse's buttons are joystick lines too
    val &= mouse.joyBits(port);
    // And whatever a script holds down (autorun's joy2), on port 2 only
    if (port2) {
        val &= scriptJoy2;
    }
    return val;
}

void CPUC64::updateJoystickPorts() {
    uint8_t port   = (uint8_t)menuDataStore->getInt("kb_joystick_port", 0);
    kbjoystickmode = port;
    // in two player mode the gamepad takes the other port, so the keyboard joystick
    // and the gamepad are two independent players
    padjoystickmode =
        (port != 0 && menuDataStore->getBool("two_player")) ? (uint8_t)(3 - port) : port;

    // The mouse moves once a frame, which is how often a 1351 driver reads it
    mouse.setMode(menuDataStore->getInt("mouse_mode", C64Mouse::OFF), menuDataStore->getInt("mouse_port", 1));
    int     dx = 0, dy = 0;
    uint8_t buttons = 0;
    c64emu->konsoolkb.takeMouse(&dx, &dy, &buttons);
    mouse.addMotion(dx, dy);
    mouse.setButtons(buttons);
    mouse.frame();
}

void CPUC64::setPC(uint16_t newPC) {
    std::lock_guard<std::mutex> lock(pcMutex);
    pc     = newPC;
    jammed = false;
}

void CPUC64::exeSubroutine(uint16_t addr, uint8_t rega, uint8_t regx, uint8_t regy) {
    bool     tcflag = cflag;
    bool     tzflag = zflag;
    bool     tdflag = dflag;
    bool     tbflag = bflag;
    bool     tvflag = vflag;
    bool     tnflag = nflag;
    bool     tiflag = iflag;
    uint8_t  ta     = a;
    uint8_t  tx     = x;
    uint8_t  ty     = y;
    uint8_t  tsp    = sp;
    uint8_t  tsr    = sr;
    uint16_t tpc    = pc;
    dflag           = false;
    bflag           = false;
    a               = rega;
    x               = regx;
    y               = regy;
    ram[0x033c]     = 0x20;  // jsr
    ram[0x033d]     = addr & 0xff;
    ram[0x033e]     = addr >> 8;
    pc              = 0x033c;
    while (true) {
        uint8_t nextopc = getMem(pc++);
        execute(nextopc);
        if ((sp == tsp) && (nextopc == 0x60)) {  // rts
            break;
        }
    }
    cflag = tcflag;
    zflag = tzflag;
    dflag = tdflag;
    bflag = tbflag;
    vflag = tvflag;
    nflag = tnflag;
    iflag = tiflag;
    a     = ta;
    x     = tx;
    y     = ty;
    sp    = tsp;
    sr    = tsr;
    pc    = tpc;
}

void CPUC64::setKeycodes(uint8_t keycode1, uint8_t keycode2) {
    c64emu->konsoolkb.setKbcodes(keycode1, keycode2);
}
