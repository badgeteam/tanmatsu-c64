#pragma once
/*
 Copyright (C) 2026 Konsool 64 contributors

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
#include <vector>

// One CHIP packet of a .crt: a piece of ROM and where it goes.
struct CrtChip {
    uint16_t type;      // 0 ROM, 1 RAM, 2 flash
    uint16_t bank;      // bank number, as the cartridge type counts them
    uint16_t loadAddr;  // $8000, $a000 or $e000 (or $f000 for a 4K Ultimax)
    uint16_t size;      // bytes of data, usually $2000 or $4000
    uint32_t offset;    // where the data starts in the file
};

// Reader for .crt cartridge images, the format VICE and CCS64 share.
//
// A .crt is a header followed by CHIP packets. All numbers in it are big
// endian, unlike everything else on a C64:
//
//   header  $00  "C64 CARTRIDGE   " (16 bytes)
//           $10  header length, normally $40
//           $14  version (1.00, 1.01, 2.00 ...)
//           $16  hardware type, VICE's numbering (0 normal, 5 Ocean, 32 EasyFlash)
//           $18  EXROM line, 0 = pulled low (active)
//           $19  GAME line, 0 = pulled low (active)
//           $20  name, 32 bytes, zero padded
//   chip    $00  "CHIP"
//           $04  packet length, header included
//           $08  chip type, $0a bank, $0c load address, $0e data size
//           $10  data
//
// The chip headers are read at open() and the data is only read when asked
// for, so a 1MB EasyFlash image does not have to fit in memory twice.
// Checks follow VICE's crt.c: a chip must not claim more data than its packet
// holds or reach past $ffff.
class CrtImage {
   public:
    // The hardware types the cartridge code knows (VICE's cartridge.h).
    static const uint16_t TYPE_NORMAL       = 0;
    static const uint16_t TYPE_KCS_POWER    = 2;
    static const uint16_t TYPE_SIMONS_BASIC = 4;
    static const uint16_t TYPE_OCEAN        = 5;
    static const uint16_t TYPE_FUNPLAY      = 7;
    static const uint16_t TYPE_SYSTEM3      = 15;
    static const uint16_t TYPE_DINAMIC      = 17;
    static const uint16_t TYPE_MAGIC_DESK   = 19;
    static const uint16_t TYPE_EASYFLASH    = 32;

    CrtImage()
    {
    }
    ~CrtImage();
    CrtImage(const CrtImage&)            = delete;
    CrtImage& operator=(const CrtImage&) = delete;

    // Reads the header and every chip header. False if the file is not a C64
    // cartridge image or is cut short.
    bool open(const char* path);
    void close();

    uint16_t hardwareType() const
    {
        return type;
    }
    uint16_t version() const
    {
        return ver;
    }
    // The lines as the header gives them: true when the cartridge pulls the
    // line low, which is what makes the C64 map it in.
    bool exromActive() const
    {
        return exromLow;
    }
    bool gameActive() const
    {
        return gameLow;
    }
    const std::string& name() const
    {
        return cartName;
    }

    const std::vector<CrtChip>& chips() const
    {
        return chipList;
    }

    // Copies chip `index`'s data, chips()[index].size bytes, to `dest`.
    bool readChip(size_t index, uint8_t* dest) const;

   private:
    int                  fd       = -1;
    uint16_t             type     = 0;
    uint16_t             ver      = 0;
    bool                 exromLow = false;
    bool                 gameLow  = false;
    std::string          cartName;
    std::vector<CrtChip> chipList;
};
