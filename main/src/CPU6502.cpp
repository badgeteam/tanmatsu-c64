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
#include "CPU6502.hpp"

void CPU6502::modeZeropage() {
    zl = getMem(pc++);
    z  = zl;
}

void CPU6502::modeZeropageX() {
    zl  = getMem(pc++);
    zl += x;
    z   = zl;
}

void CPU6502::modeZeropageY() {
    zl  = getMem(pc++);
    zl += y;
    z   = zl;
}

void CPU6502::modeAbsolute() {
    zl = getMem(pc++);
    zh = getMem(pc++);
    z  = (zl + (zh << 8));
}

void CPU6502::modeAbsoluteX() {
    zl           = getMem(pc++);
    zh           = getMem(pc++);
    uint16_t sum = (uint16_t)zl + x;
    pagecrossed  = sum >> 8;
    z            = sum + (zh << 8);
    uint16_t first = (zh << 8) | (sum & 0xff);
    if (((first & dummyReadMask) == dummyReadMatch) && (pagecrossed || !pageCrossDelaysRead(curopcode))) {
        dummyRead(first, 3);
    }
}

void CPU6502::modeAbsoluteY() {
    zl           = getMem(pc++);
    zh           = getMem(pc++);
    uint16_t sum = (uint16_t)zl + y;
    pagecrossed  = sum >> 8;
    z            = sum + (zh << 8);
    uint16_t first = (zh << 8) | (sum & 0xff);
    if (((first & dummyReadMask) == dummyReadMatch) && (pagecrossed || !pageCrossDelaysRead(curopcode))) {
        dummyRead(first, 3);
    }
}

void CPU6502::modeIndirectX() {
    uint8_t ql  = getMem(pc++);
    ql         += x;
    zl          = getMem(ql++);
    zh          = getMem(ql);
    z           = (zl + (zh << 8));
}

void CPU6502::modeIndirectY() {
    // The pointer lives in page zero and stays there: a pointer at $ff takes
    // its high byte from $00, not from $0100. Making q a uint16_t let it walk
    // out of the page.
    uint8_t  q   = getMem(pc++);
    zl           = getMem(q++);
    zh           = getMem(q);
    uint16_t sum = (uint16_t)zl + y;
    pagecrossed  = sum >> 8;
    z            = sum + (zh << 8);
    uint16_t first = (zh << 8) | (sum & 0xff);
    if (((first & dummyReadMask) == dummyReadMatch) && (pagecrossed || !pageCrossDelaysRead(curopcode))) {
        dummyRead(first, 4);
    }
}

void CPU6502::setNZ(uint8_t r) {
    zflag = !r;
    nflag = r & 0x80;
}

void CPU6502::atestandsetNZ() {
    setNZ(a);
}

void CPU6502::xtestandsetNZ() {
    setNZ(x);
}

void CPU6502::ytestandsetNZ() {
    setNZ(y);
}

void CPU6502::adcbase(uint8_t r) {
    if (!dflag) {
        uint16_t a1 = a + r;
        if (cflag) {
            a1++;
        }
        uint8_t a2 = a1;
        vflag      = (a ^ a2) & (r ^ a2) & 0x80;
        cflag      = a1 >> 8;
        zflag      = !a2;
        nflag      = a2 & 0x80;
        a          = a2;
    } else {
        uint16_t a2 = a + r;
        uint8_t  al = (a & 0x0F) + (r & 0x0F);
        if (cflag) {
            al++;
            a2++;
        }
        zflag = !(a2 & 0xff);
        if (al >= 0x0A) {
            al = ((al + 0x06) & 0x0F) + 0x10;
        }
        uint16_t a1 = (a & 0xF0) + (r & 0xF0) + al;
        vflag       = (a ^ a1) & (r ^ a1) & 0x80;
        nflag       = a1 & 0x80;
        cflag       = (a1 >= 0xA0);
        if (a1 >= 0xA0) {
            a1 += 0x60;
        }
        a = a1;
    }
}

void CPU6502::sbcbase(uint8_t r1) {
    if (!dflag) {
        adcbase(~r1);
    } else {
        uint8_t  r  = ~r1;
        uint16_t a2 = a + r;
        uint8_t  al = (a & 0x0F) + (r & 0x0F);
        if (cflag) {
            al++;
            a2++;
        }
        zflag = !(a2 & 0xff);
        if (al < 0x10) {
            al = ((al + 0x0a) & 0x0F);
        }
        uint16_t a1 = (a & 0xF0) + (r & 0xF0) + al;
        vflag       = (a ^ a1) & (r ^ a1) & 0x80;
        nflag       = a1 & 0x80;
        cflag       = a1 >> 8;
        if (a1 < 0x100) {
            a1 += 0xA0;
        }
        a = a1;
    }
}

void CPU6502::incbase() {
    uint8_t r = getMem(z);
    rmwDummyWrite(z, r);
    r++;
    setMem(z, r);
    setNZ(r);
}

void CPU6502::decbase() {
    uint8_t r = getMem(z);
    rmwDummyWrite(z, r);
    r--;
    setMem(z, r);
    setNZ(r);
}

void CPU6502::cmpbase(uint8_t r1, uint8_t r2) {
    int16_t r = r1 - r2;
    cflag     = true;
    if (r < 0) {
        r     += 0x100;
        cflag  = false;
    }
    setNZ(r);
}

uint8_t CPU6502::aslbase0(uint8_t r) {
    uint16_t r1 = r << 1;
    cflag       = false;
    if (r1 & 0x100) {
        cflag  = true;
        r1    &= 0xFF;
    }
    setNZ(r1);
    return r1;
}

void CPU6502::aslbase() {
    uint8_t r = getMem(z);
    rmwDummyWrite(z, r);
    r         = aslbase0(r);
    setMem(z, r);
}

uint8_t CPU6502::lsrbase0(uint8_t r) {
    cflag   = r & 0x01;
    r     >>= 1;
    setNZ(r);
    return r;
}

void CPU6502::lsrbase() {
    uint8_t r = getMem(z);
    rmwDummyWrite(z, r);
    r         = lsrbase0(r);
    setMem(z, r);
}

uint8_t CPU6502::rolbase0(uint8_t r) {
    uint16_t r1 = r << 1;
    if (cflag) {
        r1 |= 1;
    }
    cflag = false;
    if (r1 & 0x100) {
        cflag  = true;
        r1    &= 0xFF;
    }
    setNZ(r1);
    return r1;
}

void CPU6502::rolbase() {
    uint8_t r = getMem(z);
    rmwDummyWrite(z, r);
    r         = rolbase0(r);
    setMem(z, r);
}

uint8_t CPU6502::rorbase0(uint8_t r) {
    uint16_t r1 = r;
    if (cflag) {
        r1 |= 0x100;
    }
    cflag   = r1 & 0x01;
    r1    >>= 1;
    setNZ(r1);
    return r1;
}

void CPU6502::rorbase() {
    uint8_t r = getMem(z);
    rmwDummyWrite(z, r);
    r         = rorbase0(r);
    setMem(z, r);
}

void CPU6502::bitBase() {
    uint8_t r  = getMem(z);
    nflag      = r & 128;
    vflag      = r & 64;
    r         &= a;
    zflag      = r == 0;
}

void CPU6502::srfromflags() {
    sr = 32;
    if (cflag) sr |= 1;
    if (zflag) sr |= 2;
    if (iflag) sr |= 4;
    if (dflag) sr |= 8;
    if (bflag) sr |= 16;
    if (vflag) sr |= 64;
    if (nflag) sr |= 128;
}

void CPU6502::flagsfromsr() {
    cflag = sr & 1;
    zflag = sr & 2;
    iflag = sr & 4;
    dflag = sr & 8;
    bflag = sr & 16;
    vflag = sr & 64;
    nflag = sr & 128;
}

void CPU6502::pushtostack(uint8_t r) {
    uint16_t z1 = sp + 0x100;
    setMem(z1, r);
    sp--;
}

uint8_t CPU6502::pullfromstack() {
    sp++;
    uint16_t z1 = sp + 0x100;
    return getMem(z1);
}

void CPU6502::cmd6502halt() {
    cpuhalted = true;
}

void CPU6502::cmd6502brk() {
    pc++;
    // An NMI that comes while BRK pushes takes over its vector; the pushed
    // status still has B set.
    uint16_t vector = nmiHijacks() ? 0xfffa : 0xfffe;
    setPCToIntVec(getMem(vector) + (getMem(vector + 1) << 8), true);
}

void CPU6502::cmd6502oraIndirectX() {
    modeIndirectX();
    uint8_t r  = getMem(z);
    a         |= r;
    atestandsetNZ();
    numofcycles += 6;
}

void CPU6502::cmd6502oraZeropage() {
    modeZeropage();
    uint8_t r  = getMem(z);
    a         |= r;
    atestandsetNZ();
    numofcycles += 3;
}

void CPU6502::cmd6502aslZeropage() {
    modeZeropage();
    aslbase();
    numofcycles += 5;
}

void CPU6502::php() {
    srfromflags();
    pushtostack(sr);
}

void CPU6502::cmd6502php() {
    bflag = true;
    php();
    // php() itself is shared with setPCToIntVec, which charges its own 7.
    numofcycles += 3;
}

void CPU6502::cmd6502oraImmediate() {
    uint8_t r  = getMem(pc++);
    a         |= r;
    atestandsetNZ();
    numofcycles += 2;
}

void CPU6502::cmd6502aslA() {
    a            = aslbase0(a);
    numofcycles += 2;
}

void CPU6502::cmd6502oraAbsolute() {
    modeAbsolute();
    uint8_t r  = getMem(z);
    a         |= r;
    atestandsetNZ();
    numofcycles += 4;
}

void CPU6502::cmd6502aslAbsolute() {
    modeAbsolute();
    aslbase();
    numofcycles += 6;
}

void CPU6502::cmd6502bpl() {
    int8_t r = getMem(pc++);
    if (!nflag) {
        // pc already points at the next instruction, which is the base the
        // chip compares the target against: 3 cycles inside the page, 4 out.
        // The offset is at most 128 either way, so the two high bytes are
        // either equal or one apart, and adding or subtracting one always
        // flips bit 0. Testing that bit is therefore exact, and it keeps the
        // whole thing arithmetic instead of a second conditional jump.
        uint16_t target  = pc + r;
        numofcycles     += 1 + (((pc ^ target) >> 8) & 1);
        pc               = target;
    }
    numofcycles += 2;
}

void CPU6502::cmd6502oraIndirectY() {
    modeIndirectY();
    uint8_t r  = getMem(z);
    a         |= r;
    atestandsetNZ();
    numofcycles += 5 + pagecrossed;
}

void CPU6502::cmd6502oraZeropageX() {
    modeZeropageX();
    uint8_t r  = getMem(z);
    a         |= r;
    atestandsetNZ();
    numofcycles += 4;
}

void CPU6502::cmd6502aslZeropageX() {
    modeZeropageX();
    aslbase();
    numofcycles += 6;
}

void CPU6502::cmd6502clc() {
    cflag        = false;
    numofcycles += 2;
}

void CPU6502::cmd6502oraAbsoluteY() {
    modeAbsoluteY();
    uint8_t r  = getMem(z);
    a         |= r;
    atestandsetNZ();
    numofcycles += 4 + pagecrossed;
}

void CPU6502::cmd6502oraAbsoluteX() {
    modeAbsoluteX();
    uint8_t r  = getMem(z);
    a         |= r;
    atestandsetNZ();
    numofcycles += 4 + pagecrossed;
}

void CPU6502::cmd6502aslAbsoluteX() {
    modeAbsoluteX();
    aslbase();
    numofcycles += 7;
}

void CPU6502::cmd6502jsr() {
    uint8_t ql  = getMem(pc++);
    // push actual address to 6502 stack
    uint8_t pcl = pc & 0xFF;
    uint8_t pch = (pc >> 8);
    pushtostack(pch);
    pushtostack(pcl);
    // set destination address
    uint8_t  qh  = getMem(pc);
    uint16_t q   = (ql + (qh << 8));
    pc           = q;
    numofcycles += 6;
}

void CPU6502::cmd6502andIndirectX() {
    modeIndirectX();
    uint8_t r  = getMem(z);
    a         &= r;
    atestandsetNZ();
    numofcycles += 6;
}

void CPU6502::cmd6502bitZeropage() {
    modeZeropage();
    bitBase();
    numofcycles += 3;
}

void CPU6502::cmd6502andZeropage() {
    modeZeropage();
    uint8_t r  = getMem(z);
    a         &= r;
    atestandsetNZ();
    numofcycles += 3;
}

void CPU6502::cmd6502rolZeropage() {
    modeZeropage();
    rolbase();
    numofcycles += 5;
}

void CPU6502::plp() {
    sr = pullfromstack();
    flagsfromsr();
}

void CPU6502::cmd6502plp() {
    plp();
    numofcycles += 4;
}

void CPU6502::cmd6502andImmediate() {
    uint8_t r  = getMem(pc++);
    a         &= r;
    atestandsetNZ();
    numofcycles += 2;
}

void CPU6502::cmd6502ancImmediate() {
    uint8_t r  = getMem(pc++);
    a         &= r;
    atestandsetNZ();
    cflag        = nflag;
    numofcycles += 2;
}

void CPU6502::cmd6502rolA() {
    a            = rolbase0(a);
    numofcycles += 2;
}

void CPU6502::cmd6502bitAbsolute() {
    modeAbsolute();
    bitBase();
    numofcycles += 4;
}

void CPU6502::cmd6502andAbsolute() {
    modeAbsolute();
    uint8_t r  = getMem(z);
    a         &= r;
    atestandsetNZ();
    numofcycles += 4;
}

void CPU6502::cmd6502rolAbsolute() {
    modeAbsolute();
    rolbase();
    numofcycles += 6;
}

void CPU6502::cmd6502bmi() {
    int8_t r = getMem(pc++);
    if (nflag) {
        // pc already points at the next instruction, which is the base the
        // chip compares the target against: 3 cycles inside the page, 4 out.
        // The offset is at most 128 either way, so the two high bytes are
        // either equal or one apart, and adding or subtracting one always
        // flips bit 0. Testing that bit is therefore exact, and it keeps the
        // whole thing arithmetic instead of a second conditional jump.
        uint16_t target  = pc + r;
        numofcycles     += 1 + (((pc ^ target) >> 8) & 1);
        pc               = target;
    }
    numofcycles += 2;
}

void CPU6502::cmd6502andIndirectY() {
    modeIndirectY();
    uint8_t r  = getMem(z);
    a         &= r;
    atestandsetNZ();
    numofcycles += 5 + pagecrossed;
}

void CPU6502::cmd6502andZeropageX() {
    modeZeropageX();
    uint8_t r  = getMem(z);
    a         &= r;
    atestandsetNZ();
    numofcycles += 4;
}

void CPU6502::cmd6502rolZeropageX() {
    modeZeropageX();
    rolbase();
    numofcycles += 6;
}

void CPU6502::cmd6502sec() {
    cflag        = true;
    numofcycles += 2;
}

void CPU6502::cmd6502andAbsoluteY() {
    modeAbsoluteY();
    uint8_t r  = getMem(z);
    a         &= r;
    atestandsetNZ();
    numofcycles += 4 + pagecrossed;
}

void CPU6502::cmd6502andAbsoluteX() {
    modeAbsoluteX();
    uint8_t r  = getMem(z);
    a         &= r;
    atestandsetNZ();
    numofcycles += 4 + pagecrossed;
}

void CPU6502::cmd6502rolAbsoluteX() {
    modeAbsoluteX();
    rolbase();
    numofcycles += 7;
}

void CPU6502::cmd6502rti() {
    // get status register from stack
    plp();
    // get return address from stack
    uint8_t pcl  = pullfromstack();
    uint8_t pch  = pullfromstack();
    pc           = (pcl + (pch << 8));
    numofcycles += 6;
}

void CPU6502::cmd6502eorIndirectX() {
    modeIndirectX();
    uint8_t r  = getMem(z);
    a         ^= r;
    atestandsetNZ();
    numofcycles += 6;
}

void CPU6502::cmd6502eorZeropage() {
    modeZeropage();
    uint8_t r  = getMem(z);
    a         ^= r;
    atestandsetNZ();
    numofcycles += 3;
}

void CPU6502::cmd6502lsrZeropage() {
    modeZeropage();
    lsrbase();
    numofcycles += 5;
}

void CPU6502::cmd6502pha() {
    pushtostack(a);
    numofcycles += 3;
}

void CPU6502::cmd6502eorImmediate() {
    uint8_t r  = getMem(pc++);
    a         ^= r;
    atestandsetNZ();
    numofcycles += 2;
}

void CPU6502::cmd6502lsrA() {
    a            = lsrbase0(a);
    numofcycles += 2;
}

void CPU6502::cmd6502jmpAbsolute() {
    modeAbsolute();
    pc           = z;
    numofcycles += 3;
}

void CPU6502::cmd6502eorAbsolute() {
    modeAbsolute();
    uint8_t r  = getMem(z);
    a         ^= r;
    atestandsetNZ();
    numofcycles += 4;
}

void CPU6502::cmd6502lsrAbsolute() {
    modeAbsolute();
    lsrbase();
    numofcycles += 6;
}

void CPU6502::cmd6502bvc() {
    int8_t r = getMem(pc++);
    if (!vflag) {
        // pc already points at the next instruction, which is the base the
        // chip compares the target against: 3 cycles inside the page, 4 out.
        // The offset is at most 128 either way, so the two high bytes are
        // either equal or one apart, and adding or subtracting one always
        // flips bit 0. Testing that bit is therefore exact, and it keeps the
        // whole thing arithmetic instead of a second conditional jump.
        uint16_t target  = pc + r;
        numofcycles     += 1 + (((pc ^ target) >> 8) & 1);
        pc               = target;
    }
    numofcycles += 2;
}

void CPU6502::cmd6502eorIndirectY() {
    modeIndirectY();
    uint8_t r  = getMem(z);
    a         ^= r;
    atestandsetNZ();
    numofcycles += 5 + pagecrossed;
}

void CPU6502::cmd6502eorZeropageX() {
    modeZeropageX();
    uint8_t r  = getMem(z);
    a         ^= r;
    atestandsetNZ();
    numofcycles += 4;
}

void CPU6502::cmd6502lsrZeropageX() {
    modeZeropageX();
    lsrbase();
    numofcycles += 6;
}

void CPU6502::cmd6502cli() {
    iflag        = false;
    numofcycles += 2;
}

void CPU6502::cmd6502eorAbsoluteY() {
    modeAbsoluteY();
    uint8_t r  = getMem(z);
    a         ^= r;
    atestandsetNZ();
    numofcycles += 4 + pagecrossed;
}

void CPU6502::cmd6502eorAbsoluteX() {
    modeAbsoluteX();
    uint8_t r  = getMem(z);
    a         ^= r;
    atestandsetNZ();
    numofcycles += 4 + pagecrossed;
}

void CPU6502::cmd6502lsrAbsoluteX() {
    modeAbsoluteX();
    lsrbase();
    numofcycles += 7;
}

void CPU6502::cmd6502rts() {
    uint8_t pcl  = pullfromstack();
    uint8_t pch  = pullfromstack();
    pc           = (pcl + 1 + (pch << 8));
    numofcycles += 6;
}

void CPU6502::cmd6502adcIndirectX() {
    modeIndirectX();
    uint8_t r = getMem(z);
    adcbase(r);
    numofcycles += 6;
}

void CPU6502::cmd6502adcZeropage() {
    modeZeropage();
    uint8_t r = getMem(z);
    adcbase(r);
    numofcycles += 3;
}

void CPU6502::cmd6502rorZeropage() {
    modeZeropage();
    rorbase();
    numofcycles += 5;
}

void CPU6502::cmd6502pla() {
    a = pullfromstack();
    atestandsetNZ();
    numofcycles += 4;
}

void CPU6502::cmd6502adcImmediate() {
    uint8_t r = getMem(pc++);
    adcbase(r);
    numofcycles += 2;
}

void CPU6502::cmd6502rorA() {
    a            = rorbase0(a);
    numofcycles += 2;
}

void CPU6502::cmd6502jmpIndirect() {
    modeAbsolute();
    uint8_t r1 = getMem(z);
    zl++;
    z            = (zl + (zh << 8));
    uint8_t r2   = getMem(z);
    pc           = (r1 + (r2 << 8));
    numofcycles += 5;
}

void CPU6502::cmd6502adcAbsolute() {
    modeAbsolute();
    uint8_t r = getMem(z);
    adcbase(r);
    numofcycles += 4;
}

void CPU6502::cmd6502rorAbsolute() {
    modeAbsolute();
    rorbase();
    numofcycles += 6;
}

void CPU6502::cmd6502bvs() {
    int8_t r = getMem(pc++);
    if (vflag) {
        // pc already points at the next instruction, which is the base the
        // chip compares the target against: 3 cycles inside the page, 4 out.
        // The offset is at most 128 either way, so the two high bytes are
        // either equal or one apart, and adding or subtracting one always
        // flips bit 0. Testing that bit is therefore exact, and it keeps the
        // whole thing arithmetic instead of a second conditional jump.
        uint16_t target  = pc + r;
        numofcycles     += 1 + (((pc ^ target) >> 8) & 1);
        pc               = target;
    }
    numofcycles += 2;
}

void CPU6502::cmd6502adcIndirectY() {
    modeIndirectY();
    uint8_t r = getMem(z);
    adcbase(r);
    numofcycles += 5 + pagecrossed;
}

void CPU6502::cmd6502adcZeropageX() {
    modeZeropageX();
    uint8_t r = getMem(z);
    adcbase(r);
    numofcycles += 4;
}

void CPU6502::cmd6502rorZeropageX() {
    modeZeropageX();
    rorbase();
    numofcycles += 6;
}

void CPU6502::cmd6502sei() {
    iflag        = true;
    numofcycles += 2;
}

void CPU6502::cmd6502adcAbsoluteY() {
    modeAbsoluteY();
    uint8_t r = getMem(z);
    adcbase(r);
    numofcycles += 4 + pagecrossed;
}

void CPU6502::cmd6502adcAbsoluteX() {
    modeAbsoluteX();
    uint8_t r = getMem(z);
    adcbase(r);
    numofcycles += 4 + pagecrossed;
}

void CPU6502::cmd6502rorAbsoluteX() {
    modeAbsoluteX();
    rorbase();
    numofcycles += 7;
}

void CPU6502::cmd6502staIndirectX() {
    modeIndirectX();
    setMem(z, a);
    numofcycles += 6;
}

void CPU6502::cmd6502styZeropage() {
    modeZeropage();
    setMem(z, y);
    numofcycles += 3;
}

void CPU6502::cmd6502staZeropage() {
    modeZeropage();
    setMem(z, a);
    numofcycles += 3;
}

void CPU6502::cmd6502stxZeropage() {
    modeZeropage();
    setMem(z, x);
    numofcycles += 3;
}

void CPU6502::cmd6502dey() {
    y--;
    setNZ(y);
    numofcycles += 2;
}

void CPU6502::cmd6502txa() {
    a = x;
    atestandsetNZ();
    numofcycles += 2;
}

void CPU6502::cmd6502styAbsolute() {
    modeAbsolute();
    setMem(z, y);
    numofcycles += 4;
}

void CPU6502::cmd6502staAbsolute() {
    modeAbsolute();
    setMem(z, a);
    numofcycles += 4;
}

void CPU6502::cmd6502stxAbsolute() {
    modeAbsolute();
    setMem(z, x);
    numofcycles += 4;
}

void CPU6502::cmd6502bcc() {
    int8_t r = getMem(pc++);
    if (!cflag) {
        // pc already points at the next instruction, which is the base the
        // chip compares the target against: 3 cycles inside the page, 4 out.
        // The offset is at most 128 either way, so the two high bytes are
        // either equal or one apart, and adding or subtracting one always
        // flips bit 0. Testing that bit is therefore exact, and it keeps the
        // whole thing arithmetic instead of a second conditional jump.
        uint16_t target  = pc + r;
        numofcycles     += 1 + (((pc ^ target) >> 8) & 1);
        pc               = target;
    }
    numofcycles += 2;
}

void CPU6502::cmd6502staIndirectY() {
    modeIndirectY();
    setMem(z, a);
    numofcycles += 6;
}

void CPU6502::cmd6502styZeropageX() {
    modeZeropageX();
    setMem(z, y);
    numofcycles += 4;
}

void CPU6502::cmd6502staZeropageX() {
    modeZeropageX();
    setMem(z, a);
    numofcycles += 4;
}

void CPU6502::cmd6502stxZeropageY() {
    modeZeropageY();
    setMem(z, x);
    numofcycles += 4;
}

void CPU6502::cmd6502tya() {
    a = y;
    atestandsetNZ();
    numofcycles += 2;
}

void CPU6502::cmd6502staAbsoluteY() {
    modeAbsoluteY();
    setMem(z, a);
    numofcycles += 5;
}

void CPU6502::cmd6502txs() {
    sp           = x;
    numofcycles += 2;
}

void CPU6502::cmd6502staAbsoluteX() {
    modeAbsoluteX();
    setMem(z, a);
    numofcycles += 5;
}

void CPU6502::cmd6502ldyImmediate() {
    y = getMem(pc++);
    ytestandsetNZ();
    numofcycles += 2;
}

void CPU6502::cmd6502ldaIndirectX() {
    modeIndirectX();
    a = getMem(z);
    atestandsetNZ();
    numofcycles += 6;
}

void CPU6502::cmd6502laxIndirectX() {
    modeIndirectX();
    a = getMem(z);
    x = a;
    atestandsetNZ();
    numofcycles += 6;
}

void CPU6502::cmd6502ldxImmediate() {
    x = getMem(pc++);
    xtestandsetNZ();
    numofcycles += 2;
}

void CPU6502::cmd6502ldyZeropage() {
    modeZeropage();
    y = getMem(z);
    ytestandsetNZ();
    numofcycles += 3;
}

void CPU6502::cmd6502ldaZeropage() {
    modeZeropage();
    a = getMem(z);
    atestandsetNZ();
    numofcycles += 3;
}

void CPU6502::cmd6502laxZeropage() {
    modeZeropage();
    a = getMem(z);
    x = a;
    atestandsetNZ();
    numofcycles += 3;
}

// LXA ($ab) and ANE ($8b) mix A with the bus, and what A contributes
// depends on the chip. These are the constants VICE uses for the C64's 6510
// (src/6510core.c, LXA_MAGIC and ANE_MAGIC), which Lorenz's tests and Wizball
// both pass with.
static const uint8_t LXA_MAGIC = 0xee;
static const uint8_t ANE_MAGIC = 0xef;

void CPU6502::cmd6502lxaImmediate() {
    a = (a | LXA_MAGIC) & getMem(pc++);
    x = a;
    atestandsetNZ();
    numofcycles += 2;
}

void CPU6502::cmd6502ldxZeropage() {
    modeZeropage();
    x = getMem(z);
    xtestandsetNZ();
    numofcycles += 3;
}

void CPU6502::cmd6502tay() {
    y = a;
    ytestandsetNZ();
    numofcycles += 2;
}

void CPU6502::cmd6502ldaImmediate() {
    a = getMem(pc++);
    atestandsetNZ();
    numofcycles += 2;
}

void CPU6502::cmd6502tax() {
    x = a;
    xtestandsetNZ();
    numofcycles += 2;
}

void CPU6502::cmd6502ldyAbsolute() {
    modeAbsolute();
    y = getMem(z);
    ytestandsetNZ();
    numofcycles += 4;
}

void CPU6502::cmd6502ldaAbsolute() {
    modeAbsolute();
    a = getMem(z);
    atestandsetNZ();
    numofcycles += 4;
}

void CPU6502::cmd6502laxAbsolute() {
    modeAbsolute();
    a = getMem(z);
    x = a;
    atestandsetNZ();
    numofcycles += 4;
}

void CPU6502::cmd6502ldxAbsolute() {
    modeAbsolute();
    x = getMem(z);
    xtestandsetNZ();
    numofcycles += 4;
}

void CPU6502::cmd6502bcs() {
    int8_t r = getMem(pc++);
    if (cflag) {
        // pc already points at the next instruction, which is the base the
        // chip compares the target against: 3 cycles inside the page, 4 out.
        // The offset is at most 128 either way, so the two high bytes are
        // either equal or one apart, and adding or subtracting one always
        // flips bit 0. Testing that bit is therefore exact, and it keeps the
        // whole thing arithmetic instead of a second conditional jump.
        uint16_t target  = pc + r;
        numofcycles     += 1 + (((pc ^ target) >> 8) & 1);
        pc               = target;
    }
    numofcycles += 2;
}

void CPU6502::cmd6502ldaIndirectY() {
    modeIndirectY();
    a = getMem(z);
    atestandsetNZ();
    numofcycles += 5 + pagecrossed;
}

void CPU6502::cmd6502laxIndirectY() {
    modeIndirectY();
    a = getMem(z);
    x = a;
    atestandsetNZ();
    numofcycles += 5 + pagecrossed;
}

void CPU6502::cmd6502ldyZeropageX() {
    modeZeropageX();
    y = getMem(z);
    ytestandsetNZ();
    numofcycles += 4;
}

void CPU6502::cmd6502ldaZeropageX() {
    modeZeropageX();
    a = getMem(z);
    atestandsetNZ();
    numofcycles += 4;
}

void CPU6502::cmd6502laxZeropageY() {
    modeZeropageY();
    a = getMem(z);
    x = a;
    atestandsetNZ();
    numofcycles += 4;
}

void CPU6502::cmd6502ldxZeropageY() {
    modeZeropageY();
    x = getMem(z);
    xtestandsetNZ();
    numofcycles += 4;
}

void CPU6502::cmd6502clv() {
    vflag        = false;
    numofcycles += 2;
}

void CPU6502::cmd6502ldaAbsoluteY() {
    modeAbsoluteY();
    a = getMem(z);
    atestandsetNZ();
    numofcycles += 4 + pagecrossed;
}

void CPU6502::cmd6502laxAbsoluteY() {
    modeAbsoluteY();
    a = getMem(z);
    x = a;
    atestandsetNZ();
    numofcycles += 4 + pagecrossed;
}

void CPU6502::cmd6502tsx() {
    x = sp;
    xtestandsetNZ();
    numofcycles += 2;
}

void CPU6502::cmd6502ldyAbsoluteX() {
    modeAbsoluteX();
    y = getMem(z);
    ytestandsetNZ();
    numofcycles += 4 + pagecrossed;
}

void CPU6502::cmd6502ldaAbsoluteX() {
    modeAbsoluteX();
    a = getMem(z);
    atestandsetNZ();
    numofcycles += 4 + pagecrossed;
}

void CPU6502::cmd6502ldxAbsoluteY() {
    modeAbsoluteY();
    x = getMem(z);
    xtestandsetNZ();
    numofcycles += 4 + pagecrossed;
}

void CPU6502::cmd6502cpyImmediate() {
    uint8_t r = getMem(pc++);
    cmpbase(y, r);
    numofcycles += 2;
}

void CPU6502::cmd6502cmpIndirectX() {
    modeIndirectX();
    uint8_t r = getMem(z);
    cmpbase(a, r);
    numofcycles += 6;
}

void CPU6502::cmd6502cpyZeropage() {
    modeZeropage();
    uint8_t r = getMem(z);
    cmpbase(y, r);
    numofcycles += 3;
}

void CPU6502::cmd6502cmpZeropage() {
    modeZeropage();
    uint8_t r = getMem(z);
    cmpbase(a, r);
    numofcycles += 3;
}

void CPU6502::cmd6502decZeropage() {
    modeZeropage();
    decbase();
    numofcycles += 5;
}

void CPU6502::cmd6502iny() {
    y++;
    setNZ(y);
    numofcycles += 2;
}

void CPU6502::cmd6502cmpImmediate() {
    uint8_t r = getMem(pc++);
    cmpbase(a, r);
    numofcycles += 2;
}

void CPU6502::cmd6502dex() {
    x--;
    setNZ(x);
    numofcycles += 2;
}

void CPU6502::cmd6502cpyAbsolute() {
    modeAbsolute();
    uint8_t r = getMem(z);
    cmpbase(y, r);
    numofcycles += 4;
}

void CPU6502::cmd6502cmpAbsolute() {
    modeAbsolute();
    uint8_t r = getMem(z);
    cmpbase(a, r);
    numofcycles += 4;
}

void CPU6502::cmd6502decAbsolute() {
    modeAbsolute();
    decbase();
    numofcycles += 6;
}

void CPU6502::cmd6502bne() {
    int8_t r = getMem(pc++);
    if (!zflag) {
        // pc already points at the next instruction, which is the base the
        // chip compares the target against: 3 cycles inside the page, 4 out.
        // The offset is at most 128 either way, so the two high bytes are
        // either equal or one apart, and adding or subtracting one always
        // flips bit 0. Testing that bit is therefore exact, and it keeps the
        // whole thing arithmetic instead of a second conditional jump.
        uint16_t target  = pc + r;
        numofcycles     += 1 + (((pc ^ target) >> 8) & 1);
        pc               = target;
    }
    numofcycles += 2;
}

void CPU6502::cmd6502cmpIndirectY() {
    modeIndirectY();
    uint8_t r = getMem(z);
    cmpbase(a, r);
    numofcycles += 5 + pagecrossed;
}

void CPU6502::cmd6502cmpZeropageX() {
    modeZeropageX();
    uint8_t r = getMem(z);
    cmpbase(a, r);
    numofcycles += 4;
}

void CPU6502::cmd6502decZeropageX() {
    modeZeropageX();
    decbase();
    numofcycles += 6;
}

void CPU6502::cmd6502cld() {
    dflag        = false;
    numofcycles += 2;
}

void CPU6502::cmd6502cmpAbsoluteY() {
    modeAbsoluteY();
    uint8_t r = getMem(z);
    cmpbase(a, r);
    numofcycles += 4 + pagecrossed;
}

void CPU6502::cmd6502cmpAbsoluteX() {
    modeAbsoluteX();
    uint8_t r = getMem(z);
    cmpbase(a, r);
    numofcycles += 4 + pagecrossed;
}

void CPU6502::cmd6502decAbsoluteX() {
    modeAbsoluteX();
    decbase();
    numofcycles += 7;
}

void CPU6502::cmd6502cpxImmediate() {
    uint8_t r = getMem(pc++);
    cmpbase(x, r);
    numofcycles += 2;
}

void CPU6502::cmd6502sbcIndirectX() {
    modeIndirectX();
    uint8_t r = getMem(z);
    sbcbase(r);
    numofcycles += 6;
}

void CPU6502::cmd6502cpxZeropage() {
    modeZeropage();
    uint8_t r = getMem(z);
    cmpbase(x, r);
    numofcycles += 3;
}

void CPU6502::cmd6502sbcZeropage() {
    modeZeropage();
    uint8_t r = getMem(z);
    sbcbase(r);
    numofcycles += 3;
}

void CPU6502::cmd6502incZeropage() {
    modeZeropage();
    incbase();
    numofcycles += 5;
}

void CPU6502::cmd6502inx() {
    x++;
    setNZ(x);
    numofcycles += 2;
}

void CPU6502::cmd6502sbcImmediate() {
    uint8_t r = getMem(pc++);
    sbcbase(r);
    numofcycles += 2;
}

void CPU6502::cmd6502nop() {
    numofcycles += 2;
}

void CPU6502::cmd6502cpxAbsolute() {
    modeAbsolute();
    uint8_t r = getMem(z);
    cmpbase(x, r);
    numofcycles += 4;
}

void CPU6502::cmd6502sbcAbsolute() {
    modeAbsolute();
    uint8_t r = getMem(z);
    sbcbase(r);
    numofcycles += 4;
}

void CPU6502::cmd6502incAbsolute() {
    modeAbsolute();
    incbase();
    numofcycles += 6;
}

void CPU6502::cmd6502beq() {
    int8_t r = getMem(pc++);
    if (zflag) {
        // pc already points at the next instruction, which is the base the
        // chip compares the target against: 3 cycles inside the page, 4 out.
        // The offset is at most 128 either way, so the two high bytes are
        // either equal or one apart, and adding or subtracting one always
        // flips bit 0. Testing that bit is therefore exact, and it keeps the
        // whole thing arithmetic instead of a second conditional jump.
        uint16_t target  = pc + r;
        numofcycles     += 1 + (((pc ^ target) >> 8) & 1);
        pc               = target;
    }
    numofcycles += 2;
}

void CPU6502::cmd6502sbcIndirectY() {
    modeIndirectY();
    uint8_t r = getMem(z);
    sbcbase(r);
    numofcycles += 5 + pagecrossed;
}

void CPU6502::cmd6502sbcZeropageX() {
    modeZeropageX();
    uint8_t r = getMem(z);
    sbcbase(r);
    numofcycles += 4;
}

void CPU6502::cmd6502incZeropageX() {
    modeZeropageX();
    incbase();
    numofcycles += 6;
}

void CPU6502::cmd6502sed() {
    dflag        = true;
    numofcycles += 2;
}

void CPU6502::cmd6502sbcAbsoluteY() {
    modeAbsoluteY();
    uint8_t r = getMem(z);
    sbcbase(r);
    numofcycles += 4 + pagecrossed;
}

void CPU6502::cmd6502sbcAbsoluteX() {
    modeAbsoluteX();
    uint8_t r = getMem(z);
    sbcbase(r);
    numofcycles += 4 + pagecrossed;
}

void CPU6502::cmd6502incAbsoluteX() {
    modeAbsoluteX();
    incbase();
    numofcycles += 7;
}

void CPU6502::cmd6502nopImmediate() {
    // The operand is read, and the read can have an effect of its own.
    (void)getMem(pc++);
    numofcycles += 2;
}

void CPU6502::cmd6502nopZeropage() {
    modeZeropage();
    numofcycles += 3;
}

void CPU6502::cmd6502nopZeropageX() {
    modeZeropageX();
    numofcycles += 4;
}

void CPU6502::cmd6502nop1a() {
    numofcycles += 2;
}

void CPU6502::cmd6502nop3a() {
    numofcycles += 2;
}

void CPU6502::cmd6502nop5a() {
    numofcycles += 2;
}

void CPU6502::cmd6502nop7a() {
    numofcycles += 2;
}

void CPU6502::cmd6502nopda() {
    numofcycles += 2;
}

void CPU6502::cmd6502nopfa() {
    numofcycles += 2;
}

void CPU6502::cmd6502alrImmediate() {
    uint8_t r    = getMem(pc++);
    a           &= r;
    a            = lsrbase0(a);
    numofcycles += 2;
}

void CPU6502::cmd6502saxZeropage() {
    modeZeropage();
    setMem(z, a & x);
    numofcycles += 3;
}

void CPU6502::cmd6502saxZeropageY() {
    modeZeropageY();
    setMem(z, a & x);
    numofcycles += 4;
}

void CPU6502::cmd6502saxAbsolute() {
    modeAbsolute();
    setMem(z, a & x);
    numofcycles += 4;
}

void CPU6502::cmd6502saxIndirectX() {
    modeIndirectX();
    setMem(z, a & x);
    numofcycles += 6;
}

uint8_t CPU6502::isbincbase() {
    uint8_t r = getMem(z);
    rmwDummyWrite(z, r);
    r++;
    setMem(z, r);
    return r;
}

void CPU6502::cmd6502isbZeropage() {
    modeZeropage();
    uint8_t r = isbincbase();
    sbcbase(r);
    numofcycles += 5;
}

void CPU6502::cmd6502isbZeropageX() {
    modeZeropageX();
    uint8_t r = isbincbase();
    sbcbase(r);
    numofcycles += 6;
}

void CPU6502::cmd6502isbIndirectX() {
    modeIndirectX();
    uint8_t r = isbincbase();
    sbcbase(r);
    numofcycles += 8;
}

void CPU6502::cmd6502isbIndirectY() {
    modeIndirectY();
    uint8_t r = isbincbase();
    sbcbase(r);
    numofcycles += 8;
}

void CPU6502::cmd6502isbAbsolute() {
    modeAbsolute();
    uint8_t r = isbincbase();
    sbcbase(r);
    numofcycles += 6;
}

void CPU6502::cmd6502isbAbsoluteX() {
    modeAbsoluteX();
    uint8_t r = isbincbase();
    sbcbase(r);
    numofcycles += 7;
}

void CPU6502::cmd6502isbAbsoluteY() {
    modeAbsoluteY();
    uint8_t r = isbincbase();
    sbcbase(r);
    numofcycles += 7;
}

void CPU6502::cmd6502skwAbsolute() {
    modeAbsolute();
    numofcycles += 4;
}

void CPU6502::cmd6502skwAbsoluteX() {
    modeAbsoluteX();
    numofcycles += 4 + pagecrossed;
}

// SHA, SHX, SHY and TAS store a register ANDed with the high byte of the
// base address plus one. When the index carries into the high byte, the
// chip does not get to add the carry: the ANDed value goes out as the high
// byte instead. And when the VIC stops the CPU on the read just before the
// write, the AND drops out of the stored value, though not out of that high
// byte. VICE, src/6510dtvcore.c, SET_ABS_SH_I, which x64sc runs. Lorenz's
// sha/shx/shy/shs tests and all his trap tests failed on the first two.
void CPU6502::shStore(uint8_t index, uint8_t reg) {
    uint8_t  anded = reg & (zh + 1);
    uint8_t  value = dmaOnLastRead() ? reg : anded;
    uint16_t addr  = (zl | (zh << 8)) + index;
    if ((zl + index) > 0xff) {
        addr = (addr & 0xff) | (anded << 8);
    }
    setMem(addr, value);
}

// $93 is SHA (zp),Y. It took the zero page,Y mode, and never read the pointer.
void CPU6502::cmd6502shaIndirectY() {
    uint8_t q = getMem(pc++);
    zl        = getMem(q++);
    zh        = getMem(q);
    shStore(y, a & x);
    numofcycles += 6;
}

void CPU6502::cmd6502shaAbsoluteY() {
    zl = getMem(pc++);
    zh = getMem(pc++);
    shStore(y, a & x);
    numofcycles += 5;
}

void CPU6502::cmd6502shxAbsoluteY() {
    zl = getMem(pc++);
    zh = getMem(pc++);
    shStore(y, x);
    numofcycles += 5;
}

void CPU6502::cmd6502rraZeropage() {
    modeZeropage();
    rorbase();
    uint8_t r = getMem(z);
    adcbase(r);
    numofcycles += 5;
}

void CPU6502::cmd6502rraZeropageX() {
    modeZeropageX();
    rorbase();
    uint8_t r = getMem(z);
    adcbase(r);
    numofcycles += 6;
}

void CPU6502::cmd6502rraIndirectX() {
    modeIndirectX();
    rorbase();
    uint8_t r = getMem(z);
    adcbase(r);
    numofcycles += 8;
}

void CPU6502::cmd6502rraIndirectY() {
    modeIndirectY();
    rorbase();
    uint8_t r = getMem(z);
    adcbase(r);
    numofcycles += 8;
}

void CPU6502::cmd6502rraAbsolute() {
    modeAbsolute();
    rorbase();
    uint8_t r = getMem(z);
    adcbase(r);
    numofcycles += 6;
}

void CPU6502::cmd6502rraAbsoluteX() {
    modeAbsoluteX();
    rorbase();
    uint8_t r = getMem(z);
    adcbase(r);
    numofcycles += 7;
}

void CPU6502::cmd6502rraAbsoluteY() {
    modeAbsoluteY();
    rorbase();
    uint8_t r = getMem(z);
    adcbase(r);
    numofcycles += 7;
}

void CPU6502::cmd6502asoZeropage() {
    modeZeropage();
    aslbase();
    uint8_t r  = getMem(z);
    a         |= r;
    atestandsetNZ();
    numofcycles += 5;
}

void CPU6502::cmd6502asoZeropageX() {
    modeZeropageX();
    aslbase();
    uint8_t r  = getMem(z);
    a         |= r;
    atestandsetNZ();
    numofcycles += 6;
}

void CPU6502::cmd6502asoIndirectX() {
    modeIndirectX();
    aslbase();
    uint8_t r  = getMem(z);
    a         |= r;
    atestandsetNZ();
    numofcycles += 8;
}

void CPU6502::cmd6502asoIndirectY() {
    modeIndirectY();
    aslbase();
    uint8_t r  = getMem(z);
    a         |= r;
    atestandsetNZ();
    numofcycles += 8;
}

void CPU6502::cmd6502asoAbsolute() {
    modeAbsolute();
    aslbase();
    uint8_t r  = getMem(z);
    a         |= r;
    atestandsetNZ();
    numofcycles += 6;
}

void CPU6502::cmd6502asoAbsoluteX() {
    modeAbsoluteX();
    aslbase();
    uint8_t r  = getMem(z);
    a         |= r;
    atestandsetNZ();
    numofcycles += 7;
}

void CPU6502::cmd6502asoAbsoluteY() {
    modeAbsoluteY();
    aslbase();
    uint8_t r  = getMem(z);
    a         |= r;
    atestandsetNZ();
    numofcycles += 7;
}

void CPU6502::cmd6502sreZeropage() {
    modeZeropage();
    lsrbase();
    uint8_t r  = getMem(z);
    a         ^= r;
    atestandsetNZ();
    numofcycles += 5;
}

void CPU6502::cmd6502sreZeropageX() {
    modeZeropageX();
    lsrbase();
    uint8_t r  = getMem(z);
    a         ^= r;
    atestandsetNZ();
    numofcycles += 6;
}

void CPU6502::cmd6502sreIndirectX() {
    modeIndirectX();
    lsrbase();
    uint8_t r  = getMem(z);
    a         ^= r;
    atestandsetNZ();
    numofcycles += 8;
}

void CPU6502::cmd6502sreIndirectY() {
    modeIndirectY();
    lsrbase();
    uint8_t r  = getMem(z);
    a         ^= r;
    atestandsetNZ();
    numofcycles += 8;
}

void CPU6502::cmd6502sreAbsolute() {
    modeAbsolute();
    lsrbase();
    uint8_t r  = getMem(z);
    a         ^= r;
    atestandsetNZ();
    numofcycles += 6;
}

void CPU6502::cmd6502sreAbsoluteX() {
    modeAbsoluteX();
    lsrbase();
    uint8_t r  = getMem(z);
    a         ^= r;
    atestandsetNZ();
    numofcycles += 7;
}

void CPU6502::cmd6502sreAbsoluteY() {
    modeAbsoluteY();
    lsrbase();
    uint8_t r  = getMem(z);
    a         ^= r;
    atestandsetNZ();
    numofcycles += 7;
}

void CPU6502::cmd6502dcpZeropage() {
    modeZeropage();
    decbase();
    uint8_t r = getMem(z);
    cmpbase(a, r);
    numofcycles += 5;
}

void CPU6502::cmd6502dcpZeropageX() {
    modeZeropageX();
    decbase();
    uint8_t r = getMem(z);
    cmpbase(a, r);
    numofcycles += 6;
}

void CPU6502::cmd6502dcpIndirectX() {
    modeIndirectX();
    decbase();
    uint8_t r = getMem(z);
    cmpbase(a, r);
    numofcycles += 8;
}

void CPU6502::cmd6502dcpIndirectY() {
    modeIndirectY();
    decbase();
    uint8_t r = getMem(z);
    cmpbase(a, r);
    numofcycles += 8;
}

void CPU6502::cmd6502dcpAbsolute() {
    modeAbsolute();
    decbase();
    uint8_t r = getMem(z);
    cmpbase(a, r);
    numofcycles += 6;
}

void CPU6502::cmd6502dcpAbsoluteX() {
    modeAbsoluteX();
    decbase();
    uint8_t r = getMem(z);
    cmpbase(a, r);
    numofcycles += 7;
}

void CPU6502::cmd6502dcpAbsoluteY() {
    modeAbsoluteY();
    decbase();
    uint8_t r = getMem(z);
    cmpbase(a, r);
    numofcycles += 7;
}

void CPU6502::cmd6502xaaImmediate() {
    uint8_t r = getMem(pc++);
    a         = (a | ANE_MAGIC) & x & r;
    atestandsetNZ();
    numofcycles += 2;
}

void CPU6502::cmd6502sbxImmediate() {
    // SBX, also called AXS: X = (A & X) - immediate. The subtraction ignores
    // the carry and borrows the way a compare does, so the carry comes out set
    // when (A & X) was the larger. Taking the AND after the subtraction only
    // agrees with that by coincidence: A=$a0 X=$a0 #$e0 has to leave $c0 in X
    // and left $80 instead.
    uint8_t r = getMem(pc++);
    uint8_t t = static_cast<uint8_t>(a & x);
    cmpbase(t, r);
    x = static_cast<uint8_t>(t - r);
    numofcycles += 2;
}

void CPU6502::cmd6502lasAbsolute() {
    x = sp;
    a = x;
    modeAbsoluteY();
    uint8_t r  = getMem(z);
    a         &= r;
    x          = a;
    sp         = x;
    atestandsetNZ();
    numofcycles += 4 + pagecrossed;
}

void CPU6502::cmd6502rlaZeropage() {
    modeZeropage();
    rolbase();
    uint8_t r  = getMem(z);
    a         &= r;
    atestandsetNZ();
    numofcycles += 5;
}

void CPU6502::cmd6502rlaZeropageX() {
    modeZeropageX();
    rolbase();
    uint8_t r  = getMem(z);
    a         &= r;
    atestandsetNZ();
    numofcycles += 6;
}

void CPU6502::cmd6502rlaIndirectX() {
    modeIndirectX();
    rolbase();
    uint8_t r  = getMem(z);
    a         &= r;
    atestandsetNZ();
    numofcycles += 8;
}

void CPU6502::cmd6502rlaIndirectY() {
    modeIndirectY();
    rolbase();
    uint8_t r  = getMem(z);
    a         &= r;
    atestandsetNZ();
    numofcycles += 8;
}

void CPU6502::cmd6502rlaAbsolute() {
    modeAbsolute();
    rolbase();
    uint8_t r  = getMem(z);
    a         &= r;
    atestandsetNZ();
    numofcycles += 6;
}

void CPU6502::cmd6502rlaAbsoluteX() {
    modeAbsoluteX();
    rolbase();
    uint8_t r  = getMem(z);
    a         &= r;
    atestandsetNZ();
    numofcycles += 7;
}

void CPU6502::cmd6502rlaAbsoluteY() {
    modeAbsoluteY();
    rolbase();
    uint8_t r  = getMem(z);
    a         &= r;
    atestandsetNZ();
    numofcycles += 7;
}

void CPU6502::cmd6502tas() {
    zl = getMem(pc++);
    zh = getMem(pc++);
    shStore(y, a & x);
    sp           = a & x;
    numofcycles += 5;
}

// ARR is AND then ROR, with the flags of neither. In decimal mode it also
// applies a BCD fix-up to each nibble, and the carry comes from the high one.
// VICE, src/6510core.c, ARR.
void CPU6502::cmd6502arr() {
    uint8_t  t  = a & getMem(pc++);
    uint8_t  r  = (t >> 1) | (cflag ? 0x80 : 0);
    if (dflag) {
        nflag = cflag;
        zflag = (r == 0);
        vflag = ((r ^ t) & 0x40) != 0;
        if (((t & 0x0f) + (t & 0x01)) > 0x05) {
            r = (r & 0xf0) | ((r + 0x06) & 0x0f);
        }
        if (((t & 0xf0) + (t & 0x10)) > 0x50) {
            r     = (r & 0x0f) | ((r + 0x60) & 0xf0);
            cflag = true;
        } else {
            cflag = false;
        }
    } else {
        setNZ(r);
        cflag = (r & 0x40) != 0;
        vflag = ((r & 0x40) ^ ((r & 0x20) << 1)) != 0;
    }
    a            = r;
    numofcycles += 2;
}

void CPU6502::cmd6502shy() {
    zl = getMem(pc++);
    zh = getMem(pc++);
    shStore(x, y);
    numofcycles += 5;
}

void CPU6502::execute(uint8_t idx) {
    curopcode = idx;
    (this->*cmdarr6502[idx])();
}

uint8_t CPU6502::writeCycleOffset() const {
    // Instruction length minus one, for every opcode that writes memory. The
    // writes are fixed length: an indexed store always takes its extra cycle.
    static const uint8_t offset[256] = {
        //    0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f
        /*0*/ 3, 3, 3, 7, 3, 3, 4, 4, 3, 3, 3, 3, 3, 3, 5, 5,
        /*1*/ 3, 3, 3, 7, 3, 3, 5, 5, 3, 3, 3, 6, 3, 3, 6, 6,
        /*2*/ 3, 3, 3, 7, 3, 3, 4, 4, 3, 3, 3, 3, 3, 3, 5, 5,
        /*3*/ 3, 3, 3, 7, 3, 3, 5, 5, 3, 3, 3, 6, 3, 3, 6, 6,
        /*4*/ 3, 3, 3, 7, 3, 3, 4, 4, 3, 3, 3, 3, 3, 3, 5, 5,
        /*5*/ 3, 3, 3, 7, 3, 3, 5, 5, 3, 3, 3, 6, 3, 3, 6, 6,
        /*6*/ 3, 3, 3, 7, 3, 3, 4, 4, 3, 3, 3, 3, 3, 3, 5, 5,
        /*7*/ 3, 3, 3, 7, 3, 3, 5, 5, 3, 3, 3, 6, 3, 3, 6, 6,
        /*8*/ 3, 5, 3, 5, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3, 3,
        /*9*/ 3, 5, 3, 5, 3, 3, 3, 3, 3, 4, 3, 4, 4, 4, 4, 4,
        /*a*/ 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
        /*b*/ 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
        /*c*/ 3, 3, 3, 7, 3, 3, 4, 4, 3, 3, 3, 3, 3, 3, 5, 5,
        /*d*/ 3, 3, 3, 7, 3, 3, 5, 5, 3, 3, 3, 6, 3, 3, 6, 6,
        /*e*/ 3, 3, 3, 7, 3, 3, 4, 4, 3, 3, 3, 3, 3, 3, 5, 5,
        /*f*/ 3, 3, 3, 7, 3, 3, 5, 5, 3, 3, 3, 6, 3, 3, 6, 6,
    };
    return offset[curopcode];
}

uint8_t CPU6502::baseCycles(uint8_t opcode) {
    // The JAMs are given 2; they never finish anyway.
    static const uint8_t cycles[256] = {
        //    0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f
        /*0*/ 7, 6, 2, 8, 3, 3, 5, 5, 3, 2, 2, 2, 4, 4, 6, 6,
        /*1*/ 2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
        /*2*/ 6, 6, 2, 8, 3, 3, 5, 5, 4, 2, 2, 2, 4, 4, 6, 6,
        /*3*/ 2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
        /*4*/ 6, 6, 2, 8, 3, 3, 5, 5, 3, 2, 2, 2, 3, 4, 6, 6,
        /*5*/ 2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
        /*6*/ 6, 6, 2, 8, 3, 3, 5, 5, 4, 2, 2, 2, 5, 4, 6, 6,
        /*7*/ 2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
        /*8*/ 2, 6, 2, 6, 3, 3, 3, 3, 2, 2, 2, 2, 4, 4, 4, 4,
        /*9*/ 2, 6, 2, 6, 4, 4, 4, 4, 2, 5, 2, 5, 5, 5, 5, 5,
        /*a*/ 2, 6, 2, 6, 3, 3, 3, 3, 2, 2, 2, 2, 4, 4, 4, 4,
        /*b*/ 2, 5, 2, 5, 4, 4, 4, 4, 2, 4, 2, 4, 4, 4, 4, 4,
        /*c*/ 2, 6, 2, 8, 3, 3, 5, 5, 2, 2, 2, 2, 4, 4, 6, 6,
        /*d*/ 2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
        /*e*/ 2, 6, 2, 8, 3, 3, 5, 5, 2, 2, 2, 2, 4, 4, 6, 6,
        /*f*/ 2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
    };
    return cycles[opcode];
}

bool CPU6502::pageCrossDelaysRead(uint8_t opcode) {
    switch (opcode) {
        // ORA AND EOR ADC LDA CMP SBC: abs,X; abs,Y; (zp),Y
        case 0x1d: case 0x19: case 0x11:
        case 0x3d: case 0x39: case 0x31:
        case 0x5d: case 0x59: case 0x51:
        case 0x7d: case 0x79: case 0x71:
        case 0xbd: case 0xb9: case 0xb1:
        case 0xdd: case 0xd9: case 0xd1:
        case 0xfd: case 0xf9: case 0xf1:
        // LDX abs,Y; LDY abs,X; LAX abs,Y; LAX (zp),Y; LAS abs,Y
        case 0xbe: case 0xbc: case 0xbf: case 0xb3: case 0xbb:
        // NOP abs,X
        case 0x1c: case 0x3c: case 0x5c: case 0x7c: case 0xdc: case 0xfc:
            return true;
        default:
            return false;
    }
}

static uint8_t computeTrailingWrites(uint8_t curopcode) {
    uint8_t row = curopcode >> 4;
    uint8_t col = curopcode & 0x0f;
    if ((curopcode == 0x08) || (curopcode == 0x48)) {
        return 1;  // PHP, PHA
    }
    if ((row == 0x8) || (row == 0x9)) {
        // STA, STX, STY, SAX, SHA, SHX, SHY, TAS. Not the immediate NOPs, the
        // transfers, ANE, BCC or the JAM.
        static const uint16_t stores8 = 0xf0fa;  // columns 1 3 4 5 6 7 c d e f
        static const uint16_t stores9 = 0xfafa;  // and 9 b in row 9
        return (((row == 0x8) ? stores8 : stores9) >> col) & 1;
    }
    if ((row <= 0x7) || (row >= 0xc)) {
        // ASL ROL LSR ROR DEC INC in columns 6 and e, their undocumented
        // twins in 3, 7 and f, and in b on the odd rows (abs,Y).
        if ((col == 0x3) || (col == 0x6) || (col == 0x7) || (col == 0xe) || (col == 0xf) ||
            ((col == 0xb) && (row & 1))) {
            return 2;
        }
    }
    return 0;
}

// Asked for every instruction, so worked out once.
static const struct TrailingWrites {
    uint8_t n[256];
    TrailingWrites() {
        for (int op = 0; op < 256; op++) {
            n[op] = computeTrailingWrites(static_cast<uint8_t>(op));
        }
    }
} trailingWritesTable;

uint8_t CPU6502::trailingWritesOf(uint8_t opcode) {
    return trailingWritesTable.n[opcode];
}

void CPU6502::setPCToIntVec(uint16_t intvect, bool intfrombrk) {
    // push actual address to 6502 stack
    uint8_t pcl = pc & 0xFF;
    uint8_t pch = (pc >> 8);
    pushtostack(pch);
    pushtostack(pcl);
    // push state to 6502 stack
    bflag = intfrombrk;
    php();
    // The decimal flag stays as it was: the NMOS 6502 does not clear it on an
    // interrupt, only the CMOS 65C02 does. Lorenz's brkn checks it.
    // set interrupt disable flag
    iflag = true;
    // set pc
    pc    = intvect;
    // Pushing the return address and the status and fetching the vector takes
    // seven cycles, whether the entry came from BRK or from a hardware line.
    numofcycles += 7;
}
