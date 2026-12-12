#pragma once
/*
 Copyright (C) 2026 Konsool 64 contributors

 The bank switching of each cartridge type follows VICE, src/c64/cart/
 (c64-generic.c, ocean.c, magicdesk.c, easyflash.c, funplay.c, gs.c,
 dinamic.c, simonsbasic.c), written by Marco van den Heuvel, Groepaz and the
 VICE team. VICE is distributed under the GNU General Public License,
 version 2 or later.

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

#include <cstddef>
#include <cstdint>
#include <string>

class CrtImage;

// A cartridge in the expansion port: its ROM, the EXROM and GAME lines it
// drives, and the registers it has in I/O 1 ($de00-$deff) and I/O 2
// ($df00-$dfff).
//
// What the lines do to the memory map is the PLA's business, and CPUC64 does
// that. This class only says which 8K bank answers for ROML and ROMH, and
// which lines are pulled low. Anything that changes either sets `changed`,
// and the CPU rebuilds its page table before the next access.
//
// ROM only: the flash of an EasyFlash cannot be written, and a freezer's
// button is not there.
class Cartridge {
   public:
    Cartridge()
    {
    }
    ~Cartridge();
    Cartridge(const Cartridge&)            = delete;
    Cartridge& operator=(const Cartridge&) = delete;

    // Whether a hardware type from a .crt header can be emulated.
    static bool        supported(uint16_t type);
    static const char* typeName(uint16_t type);

    // Takes the ROM out of an opened image. False, with nothing loaded, for a
    // type that is not supported or chips that do not fit it.
    bool load(const CrtImage& image);
    void unload();
    bool loaded() const
    {
        return rom != nullptr;
    }

    uint16_t type() const
    {
        return hwType;
    }
    const std::string& name() const
    {
        return cartName;
    }

    // The state the cartridge comes up in at power on or reset: bank 0, and
    // the lines its type starts with.
    void reset();

    // The lines, true when the cartridge pulls them low. EXROM alone is an
    // 8K cartridge at $8000, both are 16K at $8000-$bfff, GAME alone is
    // Ultimax.
    bool exrom() const
    {
        return exromLow;
    }
    bool game() const
    {
        return gameLow;
    }

    // The 8K banks now selected for ROML ($8000) and ROMH ($a000, or $e000
    // in Ultimax mode). Never null while loaded.
    uint8_t* roml() const
    {
        return romlNow;
    }
    uint8_t* romh() const
    {
        return romhNow;
    }

    // An access to I/O 1 or I/O 2. A read returns false when the cartridge
    // does not drive the bus, and the C64 then reads what the VIC left
    // there. Some types switch banks on a read, so it is not side effect
    // free.
    bool ioRead(uint16_t addr, uint8_t* value);
    void ioWrite(uint16_t addr, uint8_t value);

    // Set when the lines or a bank changed. The CPU clears it once it has
    // remapped.
    bool changed = false;

   private:
    // The expansion port modes, in VICE's numbering (c64cartsystem.h).
    enum Mode : uint8_t {
        MODE_8K      = 0,
        MODE_16K     = 1,
        MODE_OFF     = 2,
        MODE_ULTIMAX = 3
    };

    uint16_t    hwType = 0;
    std::string cartName;

    // All banks in one block: the ROML banks, then the ROMH banks, then one
    // bank of $ff that stands in for any bank the image did not have.
    uint8_t* rom       = nullptr;
    unsigned romlBanks = 0;
    unsigned romhBanks = 0;
    uint8_t* romlNow   = nullptr;
    uint8_t* romhNow   = nullptr;

    bool exromLow   = false;
    bool gameLow    = false;
    // What the header said, for a plain cartridge
    bool startExrom = false;
    bool startGame  = false;

    // Ocean's and Magic Desk's bank register keeps only this many bits.
    uint8_t bankMask   = 0x3f;
    // Ocean: a 512K cartridge is 8K, smaller ones 16K
    Mode    oceanMode  = MODE_16K;
    // EasyFlash's 256 bytes of RAM at $df00
    uint8_t efRam[256] = {};

    uint8_t* romlBank(unsigned bank) const;
    uint8_t* romhBank(unsigned bank) const;
    void     setBanks(unsigned roml, unsigned romh);
    void     setMode(Mode mode);
    bool     place(const CrtImage& image);
};
