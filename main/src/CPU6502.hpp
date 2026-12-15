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
#ifndef CPU6502_H
#define CPU6502_H

#include <atomic>
#include <cstdint>

class CPU6502 {
private:
  uint8_t zl;
  uint8_t zh;
  uint16_t z;

  inline void modeZeropage() __attribute__((always_inline));
  inline void modeZeropageX() __attribute__((always_inline));
  inline void modeZeropageY() __attribute__((always_inline));
  inline void modeAbsolute() __attribute__((always_inline));
  inline void modeAbsoluteX() __attribute__((always_inline));
  inline void modeAbsoluteY() __attribute__((always_inline));
  inline void modeIndirectX() __attribute__((always_inline));
  inline void modeIndirectY() __attribute__((always_inline));
  inline void setNZ(uint8_t r) __attribute__((always_inline));
  inline void atestandsetNZ() __attribute__((always_inline));
  inline void xtestandsetNZ() __attribute__((always_inline));
  inline void ytestandsetNZ() __attribute__((always_inline));
  inline void adcbase(uint8_t r) __attribute__((always_inline));
  inline void sbcbase(uint8_t r) __attribute__((always_inline));
  inline void incbase() __attribute__((always_inline));
  inline void decbase() __attribute__((always_inline));
  inline void cmpbase(uint8_t r1, uint8_t r2) __attribute__((always_inline));
  inline uint8_t aslbase0(uint8_t r) __attribute__((always_inline));
  inline void aslbase() __attribute__((always_inline));
  inline uint8_t lsrbase0(uint8_t r) __attribute__((always_inline));
  inline void lsrbase() __attribute__((always_inline));
  inline uint8_t rolbase0(uint8_t r) __attribute__((always_inline));
  inline void rolbase() __attribute__((always_inline));
  inline uint8_t rorbase0(uint8_t r) __attribute__((always_inline));
  inline void rorbase() __attribute__((always_inline));
  inline void bitBase() __attribute__((always_inline));
  inline void srfromflags();
  inline void flagsfromsr();
  inline void pushtostack(uint8_t r);
  inline uint8_t pullfromstack();
  inline void cmd6502brk() __attribute__((always_inline));
  inline void cmd6502oraIndirectX() __attribute__((always_inline));
  inline void cmd6502oraZeropage() __attribute__((always_inline));
  inline void cmd6502aslZeropage() __attribute__((always_inline));
  inline void php();
  inline void cmd6502php() __attribute__((always_inline));
  inline void cmd6502oraImmediate() __attribute__((always_inline));
  inline void cmd6502aslA() __attribute__((always_inline));
  inline void cmd6502oraAbsolute() __attribute__((always_inline));
  inline void cmd6502aslAbsolute() __attribute__((always_inline));
  inline void cmd6502shell() __attribute__((always_inline));
  inline void cmd6502bpl() __attribute__((always_inline));
  inline void cmd6502oraIndirectY() __attribute__((always_inline));
  inline void cmd6502oraZeropageX() __attribute__((always_inline));
  inline void cmd6502aslZeropageX() __attribute__((always_inline));
  inline void cmd6502clc() __attribute__((always_inline));
  inline void cmd6502oraAbsoluteY() __attribute__((always_inline));
  inline void cmd6502oraAbsoluteX() __attribute__((always_inline));
  inline void cmd6502aslAbsoluteX() __attribute__((always_inline));
  inline void cmd6502jsr() __attribute__((always_inline));
  inline void cmd6502andIndirectX() __attribute__((always_inline));
  inline void cmd6502bitZeropage() __attribute__((always_inline));
  inline void cmd6502andZeropage() __attribute__((always_inline));
  inline void cmd6502rolZeropage() __attribute__((always_inline));
  inline void plp();
  inline void cmd6502plp() __attribute__((always_inline));
  inline void cmd6502andImmediate() __attribute__((always_inline));
  inline void cmd6502rolA() __attribute__((always_inline));
  inline void cmd6502bitAbsolute() __attribute__((always_inline));
  inline void cmd6502andAbsolute() __attribute__((always_inline));
  inline void cmd6502rolAbsolute() __attribute__((always_inline));
  inline void cmd6502bmi() __attribute__((always_inline));
  inline void cmd6502andIndirectY() __attribute__((always_inline));
  inline void cmd6502andZeropageX() __attribute__((always_inline));
  inline void cmd6502rolZeropageX() __attribute__((always_inline));
  inline void cmd6502sec() __attribute__((always_inline));
  inline void cmd6502andAbsoluteY() __attribute__((always_inline));
  inline void cmd6502andAbsoluteX() __attribute__((always_inline));
  inline void cmd6502rolAbsoluteX() __attribute__((always_inline));
  inline void cmd6502rti() __attribute__((always_inline));
  inline void cmd6502eorIndirectX() __attribute__((always_inline));
  inline void cmd6502eorZeropage() __attribute__((always_inline));
  inline void cmd6502lsrZeropage() __attribute__((always_inline));
  inline void cmd6502pha() __attribute__((always_inline));
  inline void cmd6502eorImmediate() __attribute__((always_inline));
  inline void cmd6502lsrA() __attribute__((always_inline));
  inline void cmd6502jmpAbsolute() __attribute__((always_inline));
  inline void cmd6502eorAbsolute() __attribute__((always_inline));
  inline void cmd6502lsrAbsolute() __attribute__((always_inline));
  inline void cmd6502bvc() __attribute__((always_inline));
  inline void cmd6502eorIndirectY() __attribute__((always_inline));
  inline void cmd6502eorZeropageX() __attribute__((always_inline));
  inline void cmd6502lsrZeropageX() __attribute__((always_inline));
  inline void cmd6502cli() __attribute__((always_inline));
  inline void cmd6502eorAbsoluteY() __attribute__((always_inline));
  inline void cmd6502eorAbsoluteX() __attribute__((always_inline));
  inline void cmd6502lsrAbsoluteX() __attribute__((always_inline));
  inline void cmd6502rts() __attribute__((always_inline));
  inline void cmd6502adcIndirectX() __attribute__((always_inline));
  inline void cmd6502adcZeropage() __attribute__((always_inline));
  inline void cmd6502rorZeropage() __attribute__((always_inline));
  inline void cmd6502pla() __attribute__((always_inline));
  inline void cmd6502adcImmediate() __attribute__((always_inline));
  inline void cmd6502rorA() __attribute__((always_inline));
  inline void cmd6502jmpIndirect() __attribute__((always_inline));
  inline void cmd6502adcAbsolute() __attribute__((always_inline));
  inline void cmd6502rorAbsolute() __attribute__((always_inline));
  inline void cmd6502bvs() __attribute__((always_inline));
  inline void cmd6502adcIndirectY() __attribute__((always_inline));
  inline void cmd6502adcZeropageX() __attribute__((always_inline));
  inline void cmd6502rorZeropageX() __attribute__((always_inline));
  inline void cmd6502sei() __attribute__((always_inline));
  inline void cmd6502adcAbsoluteY() __attribute__((always_inline));
  inline void cmd6502adcAbsoluteX() __attribute__((always_inline));
  inline void cmd6502rorAbsoluteX() __attribute__((always_inline));
  inline void cmd6502staIndirectX() __attribute__((always_inline));
  inline void cmd6502styZeropage() __attribute__((always_inline));
  inline void cmd6502staZeropage() __attribute__((always_inline));
  inline void cmd6502stxZeropage() __attribute__((always_inline));
  inline void cmd6502dey() __attribute__((always_inline));
  inline void cmd6502txa() __attribute__((always_inline));
  inline void cmd6502styAbsolute() __attribute__((always_inline));
  inline void cmd6502staAbsolute() __attribute__((always_inline));
  inline void cmd6502stxAbsolute() __attribute__((always_inline));
  inline void cmd6502bcc() __attribute__((always_inline));
  inline void cmd6502staIndirectY() __attribute__((always_inline));
  inline void cmd6502styZeropageX() __attribute__((always_inline));
  inline void cmd6502staZeropageX() __attribute__((always_inline));
  inline void cmd6502stxZeropageY() __attribute__((always_inline));
  inline void cmd6502tya() __attribute__((always_inline));
  inline void cmd6502staAbsoluteY() __attribute__((always_inline));
  inline void cmd6502txs() __attribute__((always_inline));
  inline void cmd6502staAbsoluteX() __attribute__((always_inline));
  inline void cmd6502ldyImmediate() __attribute__((always_inline));
  inline void cmd6502ldaIndirectX() __attribute__((always_inline));
  inline void cmd6502ldxImmediate() __attribute__((always_inline));
  inline void cmd6502ldyZeropage() __attribute__((always_inline));
  inline void cmd6502ldaZeropage() __attribute__((always_inline));
  inline void cmd6502ldxZeropage() __attribute__((always_inline));
  inline void cmd6502tay() __attribute__((always_inline));
  inline void cmd6502ldaImmediate() __attribute__((always_inline));
  inline void cmd6502tax() __attribute__((always_inline));
  inline void cmd6502ldyAbsolute() __attribute__((always_inline));
  inline void cmd6502ldaAbsolute() __attribute__((always_inline));
  inline void cmd6502ldxAbsolute() __attribute__((always_inline));
  inline void cmd6502bcs() __attribute__((always_inline));
  inline void cmd6502ldaIndirectY() __attribute__((always_inline));
  inline void cmd6502ldyZeropageX() __attribute__((always_inline));
  inline void cmd6502ldaZeropageX() __attribute__((always_inline));
  inline void cmd6502ldxZeropageY() __attribute__((always_inline));
  inline void cmd6502clv() __attribute__((always_inline));
  inline void cmd6502ldaAbsoluteY() __attribute__((always_inline));
  inline void cmd6502tsx() __attribute__((always_inline));
  inline void cmd6502ldyAbsoluteX() __attribute__((always_inline));
  inline void cmd6502ldaAbsoluteX() __attribute__((always_inline));
  inline void cmd6502ldxAbsoluteY() __attribute__((always_inline));
  inline void cmd6502cpyImmediate() __attribute__((always_inline));
  inline void cmd6502cmpIndirectX() __attribute__((always_inline));
  inline void cmd6502cpyZeropage() __attribute__((always_inline));
  inline void cmd6502cmpZeropage() __attribute__((always_inline));
  inline void cmd6502decZeropage() __attribute__((always_inline));
  inline void cmd6502iny() __attribute__((always_inline));
  inline void cmd6502cmpImmediate() __attribute__((always_inline));
  inline void cmd6502dex() __attribute__((always_inline));
  inline void cmd6502cpyAbsolute() __attribute__((always_inline));
  inline void cmd6502cmpAbsolute() __attribute__((always_inline));
  inline void cmd6502decAbsolute() __attribute__((always_inline));
  inline void cmd6502bne() __attribute__((always_inline));
  inline void cmd6502cmpIndirectY() __attribute__((always_inline));
  inline void cmd6502cmpZeropageX() __attribute__((always_inline));
  inline void cmd6502decZeropageX() __attribute__((always_inline));
  inline void cmd6502cld() __attribute__((always_inline));
  inline void cmd6502cmpAbsoluteY() __attribute__((always_inline));
  inline void cmd6502cmpAbsoluteX() __attribute__((always_inline));
  inline void cmd6502decAbsoluteX() __attribute__((always_inline));
  inline void cmd6502cpxImmediate() __attribute__((always_inline));
  inline void cmd6502sbcIndirectX() __attribute__((always_inline));
  inline void cmd6502cpxZeropage() __attribute__((always_inline));
  inline void cmd6502sbcZeropage() __attribute__((always_inline));
  inline void cmd6502incZeropage() __attribute__((always_inline));
  inline void cmd6502inx() __attribute__((always_inline));
  inline void cmd6502sbcImmediate() __attribute__((always_inline));
  inline void cmd6502nop() __attribute__((always_inline));
  inline void cmd6502cpxAbsolute() __attribute__((always_inline));
  inline void cmd6502sbcAbsolute() __attribute__((always_inline));
  inline void cmd6502incAbsolute() __attribute__((always_inline));
  inline void cmd6502beq() __attribute__((always_inline));
  inline void cmd6502sbcIndirectY() __attribute__((always_inline));
  inline void cmd6502sbcZeropageX() __attribute__((always_inline));
  inline void cmd6502incZeropageX() __attribute__((always_inline));
  inline void cmd6502sed() __attribute__((always_inline));
  inline void cmd6502sbcAbsoluteY() __attribute__((always_inline));
  inline void cmd6502sbcAbsoluteX() __attribute__((always_inline));
  inline void cmd6502incAbsoluteX() __attribute__((always_inline));
  inline void cmd6502nopImmediate() __attribute__((always_inline));
  inline void cmd6502nopZeropage() __attribute__((always_inline));
  inline void cmd6502nopZeropageX() __attribute__((always_inline));
  inline void cmd6502laxIndirectX() __attribute__((always_inline));
  inline void cmd6502laxZeropage() __attribute__((always_inline));
  inline void cmd6502laxAbsolute() __attribute__((always_inline));
  inline void cmd6502laxIndirectY() __attribute__((always_inline));
  inline void cmd6502laxZeropageY() __attribute__((always_inline));
  inline void cmd6502laxAbsoluteY() __attribute__((always_inline));
  inline void cmd6502lxaImmediate() __attribute__((always_inline));
  inline void cmd6502alrImmediate() __attribute__((always_inline));
  inline void cmd6502ancImmediate() __attribute__((always_inline));
  inline void cmd6502saxZeropage() __attribute__((always_inline));
  inline void cmd6502saxZeropageY() __attribute__((always_inline));
  inline void cmd6502saxAbsolute() __attribute__((always_inline));
  inline void cmd6502saxIndirectX() __attribute__((always_inline));
  inline uint8_t isbincbase();
  inline void cmd6502isbZeropage() __attribute__((always_inline));
  inline void cmd6502isbZeropageX() __attribute__((always_inline));
  inline void cmd6502isbIndirectX() __attribute__((always_inline));
  inline void cmd6502isbIndirectY() __attribute__((always_inline));
  inline void cmd6502isbAbsolute() __attribute__((always_inline));
  inline void cmd6502isbAbsoluteX() __attribute__((always_inline));
  inline void cmd6502isbAbsoluteY() __attribute__((always_inline));
  inline void cmd6502skwAbsolute() __attribute__((always_inline));
  inline void cmd6502skwAbsoluteX() __attribute__((always_inline));
  inline void cmd6502shaIndirectY() __attribute__((always_inline));
  void shStore(uint8_t index, uint8_t reg);
  inline void cmd6502shaAbsoluteY() __attribute__((always_inline));
  inline void cmd6502shxAbsoluteY() __attribute__((always_inline));
  inline void cmd6502rraZeropage() __attribute__((always_inline));
  inline void cmd6502rraZeropageX() __attribute__((always_inline));
  inline void cmd6502rraIndirectX() __attribute__((always_inline));
  inline void cmd6502rraIndirectY() __attribute__((always_inline));
  inline void cmd6502rraAbsolute() __attribute__((always_inline));
  inline void cmd6502rraAbsoluteX() __attribute__((always_inline));
  inline void cmd6502rraAbsoluteY() __attribute__((always_inline));
  inline void cmd6502asoZeropage() __attribute__((always_inline));
  inline void cmd6502asoZeropageX() __attribute__((always_inline));
  inline void cmd6502asoIndirectX() __attribute__((always_inline));
  inline void cmd6502asoIndirectY() __attribute__((always_inline));
  inline void cmd6502asoAbsolute() __attribute__((always_inline));
  inline void cmd6502asoAbsoluteX() __attribute__((always_inline));
  inline void cmd6502asoAbsoluteY() __attribute__((always_inline));
  inline void cmd6502sreZeropage() __attribute__((always_inline));
  inline void cmd6502sreZeropageX() __attribute__((always_inline));
  inline void cmd6502sreIndirectX() __attribute__((always_inline));
  inline void cmd6502sreIndirectY() __attribute__((always_inline));
  inline void cmd6502sreAbsolute() __attribute__((always_inline));
  inline void cmd6502sreAbsoluteX() __attribute__((always_inline));
  inline void cmd6502sreAbsoluteY() __attribute__((always_inline));
  inline void cmd6502dcpZeropage() __attribute__((always_inline));
  inline void cmd6502dcpZeropageX() __attribute__((always_inline));
  inline void cmd6502dcpIndirectX() __attribute__((always_inline));
  inline void cmd6502dcpIndirectY() __attribute__((always_inline));
  inline void cmd6502dcpAbsolute() __attribute__((always_inline));
  inline void cmd6502dcpAbsoluteX() __attribute__((always_inline));
  inline void cmd6502dcpAbsoluteY() __attribute__((always_inline));
  inline void cmd6502xaaImmediate() __attribute__((always_inline));
  inline void cmd6502sbxImmediate() __attribute__((always_inline));
  inline void cmd6502lasAbsolute() __attribute__((always_inline));
  inline void cmd6502rlaZeropage() __attribute__((always_inline));
  inline void cmd6502rlaZeropageX() __attribute__((always_inline));
  inline void cmd6502rlaIndirectX() __attribute__((always_inline));
  inline void cmd6502rlaIndirectY() __attribute__((always_inline));
  inline void cmd6502rlaAbsolute() __attribute__((always_inline));
  inline void cmd6502rlaAbsoluteX() __attribute__((always_inline));
  inline void cmd6502rlaAbsoluteY() __attribute__((always_inline));
  inline void cmd6502tas() __attribute__((always_inline));
  inline void cmd6502arr() __attribute__((always_inline));
  inline void cmd6502shy() __attribute__((always_inline));

  // undocumented implied nop commands are defined virtual so them may be used
  // for logging, profiling etc.
  virtual void cmd6502nop1a();
  virtual void cmd6502nop3a();
  virtual void cmd6502nop5a();
  virtual void cmd6502nop7a();
  virtual void cmd6502nopda();
  virtual void cmd6502nopfa();

  virtual void cmd6502halt();


protected:
  // The high byte of the last operand address read, which is what a read
  // of nothing finds still on the bus.
  uint8_t operandHigh() const { return zh; }
  // 1 when the last indexed address mode carried the index into the high
  // byte. Read instructions in those modes spend an extra cycle when it does,
  // because the chip has to redo the read with the corrected high byte.
  uint8_t pagecrossed = 0;
  const char *cmdName[256] = {
      // 0x00
      "brk", "oraIndirectX", "hlt", "asoIndirectX", "nopZeropage",
      "oraZeropage", "aslZeropage", "asoZeropage", "php", "oraImmediate",
      "aslA", "ancImmediate", "skwAbsolute", "oraAbsolute", "aslAbsolute",
      "asoAbsolute",
      // 0x10
      "bpl", "oraIndirectY", "hlt", "asoIndirectY", "nopZeropageX",
      "oraZeropageX", "aslZeropageX", "asoZeropageX", "clc", "oraAbsoluteY",
      "nop1a", "asoAbsoluteY", "skwAbsoluteX", "oraAbsoluteX", "aslAbsoluteX",
      "asoAbsoluteX",
      // 0x20
      "jsr", "andIndirectX", "hlt", "rlaIndirectX", "bitZeropage",
      "andZeropage", "rolZeropage", "rlaZeropage", "plp", "andImmediate",
      "rolA", "ancImmediate", "bitAbsolute", "andAbsolute", "rolAbsolute",
      "rlaAbsolute",
      // 0x30
      "bmi", "andIndirectY", "hlt", "rlaIndirectY", "nopZeropageX",
      "andZeropageX", "rolZeropageX", "rlaZeropageX", "sec", "andAbsoluteY",
      "nop3a", "rlaAbsoluteY", "skwAbsoluteX", "andAbsoluteX", "rolAbsoluteX",
      "rlaAbsoluteX",
      // 0x40
      "rti", "eorIndirectX", "hlt", "sreIndirectX", "nopZeropage",
      "eorZeropage", "lsrZeropage", "sreZeropage", "pha", "eorImmediate",
      "lsrA", "alrImmediate", "jmpAbsolute", "eorAbsolute", "lsrAbsolute",
      "sreAbsolute",
      // 0x50
      "bvc", "eorIndirectY", "hlt", "sreIndirectY", "nopZeropageX",
      "eorZeropageX", "lsrZeropageX", "sreZeropageX", "cli", "eorAbsoluteY",
      "nop5a", "sreAbsoluteY", "skwAbsoluteX", "eorAbsoluteX", "lsrAbsoluteX",
      "sreAbsoluteX",
      // 0x60
      "rts", "adcIndirectX", "hlt", "rraIndirectX", "nopZeropage",
      "adcZeropage", "rorZeropage", "rraZeropage", "pla", "adcImmediate",
      "rorA", "arr", "jmpIndirect", "adcAbsolute", "rorAbsolute", "rraAbsolute",
      // 0x70
      "bvs", "adcIndirectY", "hlt", "rraIndirectY", "nopZeropageX",
      "adcZeropageX", "rorZeropageX", "rraZeropageX", "sei", "adcAbsoluteY",
      "nop7a", "rraAbsoluteY", "skwAbsoluteX", "adcAbsoluteX", "rorAbsoluteX",
      "rraAbsoluteX",
      // 0x80
      "nopImmediate", "staIndirectX", "nopImmediate", "saxIndirectX",
      "styZeropage", "staZeropage", "stxZeropage", "saxZeropage", "dey",
      "nopImmediate", "txa", "xaaImmediate", "styAbsolute", "staAbsolute",
      "stxAbsolute", "saxAbsolute",
      // 0x90
      "bcc", "staIndirectY", "hlt", "shaIndirectY", "styZeropageX",
      "staZeropageX", "stxZeropageY", "saxZeropageY", "tya", "staAbsoluteY",
      "txs", "tas", "shy", "staAbsoluteX", "shxAbsoluteY", "shaAbsoluteY",
      // 0xa0
      "ldyImmediate", "ldaIndirectX", "ldxImmediate", "laxIndirectX",
      "ldyZeropage", "ldaZeropage", "ldxZeropage", "laxZeropage", "tay",
      "ldaImmediate", "tax", "lxaImmediate", "ldyAbsolute", "ldaAbsolute",
      "ldxAbsolute", "laxAbsolute",
      // 0xb0
      "bcs", "ldaIndirectY", "hlt", "laxIndirectY", "ldyZeropageX",
      "ldaZeropageX", "ldxZeropageY", "laxZeropageY", "clv", "ldaAbsoluteY",
      "tsx", "lasAbsolute", "ldyAbsoluteX", "ldaAbsoluteX", "ldxAbsoluteY",
      "laxAbsoluteY",
      // 0xc0
      "cpyImmediate", "cmpIndirectX", "nopImmediate", "dcpIndirectX",
      "cpyZeropage", "cmpZeropage", "decZeropage", "dcpZeropage", "iny",
      "cmpImmediate", "dex", "sbxImmediate", "cpyAbsolute", "cmpAbsolute",
      "decAbsolute", "dcpAbsolute",
      // 0xd0
      "bne", "cmpIndirectY", "hlt", "dcpIndirectY", "nopZeropageX",
      "cmpZeropageX", "decZeropageX", "dcpZeropageX", "cld", "cmpAbsoluteY",
      "nopda", "dcpAbsoluteY", "skwAbsoluteX", "cmpAbsoluteX", "decAbsoluteX",
      "dcpAbsoluteX",
      // 0xe0
      "cpxImmediate", "sbcIndirectX", "nopImmediate", "isbIndirectX",
      "cpxZeropage", "sbcZeropage", "incZeropage", "isbZeropage", "inx",
      "sbcImmediate", "nop", "sbcImmediate", "cpxAbsolute", "sbcAbsolute",
      "incAbsolute", "isbAbsolute",
      // 0xf0
      "beq", "sbcIndirectY", "hlt", "isbIndirectY", "nopZeropageX",
      "sbcZeropageX", "incZeropageX", "isbZeropageX", "sed", "sbcAbsoluteY",
      "nopfa", "isbAbsoluteY", "skwAbsoluteX", "sbcAbsoluteX", "incAbsoluteX",
      "isbAbsoluteX"};

  bool cflag;
  bool zflag;
  bool dflag;
  bool bflag;
  bool vflag;
  bool nflag;
  // interrupt flag
  bool iflag;

  uint8_t a;
  uint8_t x;
  uint8_t y;
  uint8_t sp;
  uint8_t sr;
  uint16_t pc;

  void execute(uint8_t idx);
  void setPCToIntVec(uint16_t intvect, bool intfrombrk);

  // The opcode being executed, kept so a memory write can tell which cycle of
  // its instruction it falls on (see writeCycleOffset()).
  uint8_t curopcode = 0;

  // How many cycles into the current instruction its final write lands. The
  // cycle count is added only once an instruction has finished, so a write
  // sees numofcycles still at the instruction's first cycle; adding this gives
  // the cycle the chip really drives the bus on. A store writes on its last
  // cycle, and so does a read-modify-write, whose earlier dummy write puts the
  // old value back. Codebase64, base:6510_instruction_timing.
  uint8_t writeCycleOffset() const;

  // How many of the current instruction's last cycles are writes: one for a
  // store or a push, two for a read-modify-write. RDY only holds the 6510 on
  // a read, so a bus the VIC takes during these is not noticed until the next
  // instruction's opcode fetch.
  uint8_t trailingWrites() const { return trailingWritesOf(curopcode); }
  static uint8_t trailingWritesOf(uint8_t opcode);

  // What an opcode takes without a page crossing or a taken branch, which
  // is enough to tell before running it whether it will meet the VIC.
  static uint8_t baseCycles(uint8_t opcode);
  // Whether the opcode is a read whose index carrying into the high byte
  // costs a cycle (pagecrossed), the read itself coming in that cycle.
  static bool pageCrossDelaysRead(uint8_t opcode);

public:
  // number of cycles since last adjustment
  uint8_t numofcycles;

  // stop cpu
  std::atomic<bool> cpuhalted;

  // pure virtual methods
  virtual void run() = 0;
  virtual uint8_t getMem(uint16_t addr) = 0;
  virtual void setMem(uint16_t addr, uint8_t val) = 0;
  // A read-modify-write instruction writes twice: the value it read, and in
  // the next cycle the result. Only the last goes through setMem(); this is
  // told of the first, for the chips that react to it.
  virtual void rmwDummyWrite(uint16_t /*addr*/, uint8_t /*val*/) {}
  // An indexed access reads the address before its high byte is fixed, in
  // cycle `offset` of the instruction: a read only when the index carries,
  // a store or a read-modify-write always. The value is thrown away, but a
  // chip whose registers react to being read still sees it.
  virtual void dummyRead(uint16_t /*addr*/, uint8_t /*offset*/) {}
  // Only addresses with (addr & dummyReadMask) == dummyReadMatch get as far
  // as dummyRead(), which spares the call for the indexed stores that make
  // up much of any demo. Nothing matches until a subclass says.
  uint16_t dummyReadMask  = 0;
  uint16_t dummyReadMatch = 1;
  // Whether the VIC stopped the CPU on the last read of the instruction now
  // running, the one before its write. SHA, SHX, SHY and TAS store something
  // else when it did.
  virtual bool dmaOnLastRead() const { return false; }
  // Whether an NMI has come in time to take over the vector of a BRK or an
  // IRQ whose entry starts on the current cycle. That happens when it came
  // by the cycle the status is pushed; the NMI is then used up.
  virtual bool nmiHijacks() { return false; }
};

#endif // CPU6502_H
