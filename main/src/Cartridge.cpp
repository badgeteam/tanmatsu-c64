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
#include "Cartridge.hpp"
#include <cstdlib>
#include <cstring>
#include "esp_heap_caps.h"
#include "images/CrtImage.hpp"

static const unsigned BANK_SIZE = 0x2000;

Cartridge::~Cartridge()
{
    unload();
}

bool Cartridge::supported(uint16_t type)
{
    switch (type) {
        case CrtImage::TYPE_NORMAL:
        case CrtImage::TYPE_KCS_POWER:
        case CrtImage::TYPE_SIMONS_BASIC:
        case CrtImage::TYPE_OCEAN:
        case CrtImage::TYPE_FUNPLAY:
        case CrtImage::TYPE_SYSTEM3:
        case CrtImage::TYPE_DINAMIC:
        case CrtImage::TYPE_MAGIC_DESK:
        case CrtImage::TYPE_EASYFLASH:
            return true;
        default:
            return false;
    }
}

const char* Cartridge::typeName(uint16_t type)
{
    switch (type) {
        case CrtImage::TYPE_NORMAL:
            return "Normal cartridge";
        case CrtImage::TYPE_KCS_POWER:
            return "KCS Power Cartridge";
        case CrtImage::TYPE_SIMONS_BASIC:
            return "Simons' BASIC";
        case CrtImage::TYPE_OCEAN:
            return "Ocean";
        case CrtImage::TYPE_FUNPLAY:
            return "Fun Play / Power Play";
        case CrtImage::TYPE_SYSTEM3:
            return "C64 Game System / System 3";
        case CrtImage::TYPE_DINAMIC:
            return "Dinamic";
        case CrtImage::TYPE_MAGIC_DESK:
            return "Magic Desk";
        case CrtImage::TYPE_EASYFLASH:
            return "EasyFlash";
        default:
            return "unsupported type";
    }
}

void Cartridge::unload()
{
    if (rom != nullptr) {
        heap_caps_free(rom);
    }
    rom       = nullptr;
    romlBanks = 0;
    romhBanks = 0;
    romlNow   = nullptr;
    romhNow   = nullptr;
    exromLow  = false;
    gameLow   = false;
    hwType    = 0;
    cartName.clear();
}

bool Cartridge::load(const CrtImage& image)
{
    unload();
    if (!supported(image.hardwareType())) {
        return false;
    }
    hwType     = image.hardwareType();
    startExrom = image.exromActive();
    startGame  = image.gameActive();
    if (!place(image)) {
        unload();
        return false;
    }
    cartName = image.name();
    memset(ram, 0, sizeof(ram));
    if (hwType == CrtImage::TYPE_KCS_POWER) {
        // Static RAM at power on, in VICE's pattern for it: $ff $00 $00 $ff.
        for (unsigned i = 0; i < sizeof(ram); i++) {
            ram[i] = ((i + 1) & 2) ? 0x00 : 0xff;
        }
    }
    reset();
    return true;
}

// Fun Play numbers its banks in the .crt the way they are written to $de00,
// bits 5-3 and 0 (VICE's funplay.c).
static unsigned funplayBank(unsigned value)
{
    return ((value >> 3) & 7) | ((value & 1) << 3);
}

// Checks every chip against what the type can hold, sizes the banks, and
// copies the ROM in.
bool Cartridge::place(const CrtImage& image)
{
    unsigned lastBank = 0;
    uint32_t total    = 0;
    for (const CrtChip& c : image.chips()) {
        unsigned bank = c.bank;
        bool     ok   = false;
        bool     low  = (c.loadAddr == 0x8000);
        bool     at8k = (c.size <= BANK_SIZE);
        switch (hwType) {
            case CrtImage::TYPE_NORMAL:
                bank = 0;
                ok   = (low && (c.size <= 2 * BANK_SIZE)) || ((c.loadAddr == 0xa000) && at8k) || (c.loadAddr >= 0xe000);
                break;
            case CrtImage::TYPE_KCS_POWER:
            case CrtImage::TYPE_SIMONS_BASIC:
                bank = 0;
                ok   = (low || (c.loadAddr == 0xa000)) && at8k;
                break;
            case CrtImage::TYPE_OCEAN:
                ok = (bank <= 63) && (low || (c.loadAddr == 0xa000)) && at8k;
                break;
            case CrtImage::TYPE_FUNPLAY:
                bank = funplayBank(c.bank);
                ok   = low && at8k;
                break;
            case CrtImage::TYPE_SYSTEM3:
                ok = (bank <= 63) && low && at8k;
                break;
            case CrtImage::TYPE_DINAMIC:
                ok = (bank <= 15) && low && at8k;
                break;
            case CrtImage::TYPE_MAGIC_DESK:
                ok = (bank <= 127) && (low || (c.loadAddr == 0xa000)) && at8k;
                break;
            case CrtImage::TYPE_EASYFLASH:
                ok = (bank <= 63) && ((at8k && (low || (c.loadAddr == 0xa000) || (c.loadAddr == 0xe000))) ||
                                      (low && (c.size <= 2 * BANK_SIZE)));
                break;
        }
        if (!ok) {
            return false;
        }
        if (bank > lastBank) {
            lastBank = bank;
        }
        total += c.size;
    }

    romlBanks = lastBank + 1;
    switch (hwType) {
        case CrtImage::TYPE_NORMAL:
        case CrtImage::TYPE_KCS_POWER:
        case CrtImage::TYPE_SIMONS_BASIC:
            romhBanks = 1;
            break;
        case CrtImage::TYPE_EASYFLASH:
            romhBanks = romlBanks;
            break;
        default:
            // Ocean shows the ROML bank at $a000 too; the rest are 8K.
            romhBanks = 0;
            break;
    }

    size_t bytes = (romlBanks + romhBanks + 1) * BANK_SIZE;
    rom          = static_cast<uint8_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM));
    uint8_t* tmp = static_cast<uint8_t*>(malloc(2 * BANK_SIZE));
    if ((rom == nullptr) || (tmp == nullptr)) {
        free(tmp);
        return false;
    }
    // An empty EPROM socket, or erased flash, reads $ff.
    memset(rom, 0xff, bytes);

    const std::vector<CrtChip>& chips = image.chips();
    for (size_t i = 0; i < chips.size(); i++) {
        const CrtChip& c = chips[i];
        if (!image.readChip(i, tmp)) {
            free(tmp);
            return false;
        }
        unsigned bank   = (hwType == CrtImage::TYPE_FUNPLAY) ? funplayBank(c.bank) : c.bank;
        size_t   lowLen = (c.size < BANK_SIZE) ? c.size : BANK_SIZE;
        switch (hwType) {
            case CrtImage::TYPE_NORMAL:
            case CrtImage::TYPE_KCS_POWER:
            case CrtImage::TYPE_SIMONS_BASIC:
            case CrtImage::TYPE_EASYFLASH:
                if (hwType != CrtImage::TYPE_EASYFLASH) {
                    bank = 0;
                }
                if (c.loadAddr == 0x8000) {
                    // A 16K chip is ROML and ROMH in one.
                    memcpy(romlBank(bank), tmp, lowLen);
                    if (c.size > BANK_SIZE) {
                        memcpy(romhBank(bank), tmp + BANK_SIZE, c.size - BANK_SIZE);
                    }
                } else if (c.loadAddr == 0xa000) {
                    memcpy(romhBank(bank), tmp, lowLen);
                } else {
                    // Ultimax, $e000 or above. A 4K ROM at $f000, as the MAX
                    // Machine's games have, is not decoded by A12 and shows
                    // at $e000 as well.
                    unsigned off = c.loadAddr - 0xe000;
                    memcpy(romhBank(bank) + off, tmp, c.size);
                    if ((off == 0x1000) && (c.size <= 0x1000)) {
                        memcpy(romhBank(bank), tmp, c.size);
                    }
                }
                break;
            default:
                // The banked types keep every bank in ROML, whatever load
                // address the chip gives.
                memcpy(romlBank(bank), tmp, lowLen);
                break;
        }
    }
    free(tmp);

    if (hwType == CrtImage::TYPE_OCEAN) {
        // As VICE: the register keeps as many bits as the ROM needs, and a
        // 512K cartridge (Terminator 2) is 8K, the rest 16K.
        bankMask  = static_cast<uint8_t>((total >> 13) - 1);
        oceanMode = (total == 0x80000) ? MODE_8K : MODE_16K;
    } else if (hwType == CrtImage::TYPE_MAGIC_DESK) {
        bankMask = 0x03;
        while (bankMask < lastBank) {
            bankMask = static_cast<uint8_t>((bankMask << 1) | 1);
        }
    }
    return true;
}

uint8_t* Cartridge::romlBank(unsigned bank) const
{
    if (bank < romlBanks) {
        return rom + bank * BANK_SIZE;
    }
    return rom + (romlBanks + romhBanks) * BANK_SIZE;
}

uint8_t* Cartridge::romhBank(unsigned bank) const
{
    if (bank < romhBanks) {
        return rom + (romlBanks + bank) * BANK_SIZE;
    }
    return rom + (romlBanks + romhBanks) * BANK_SIZE;
}

void Cartridge::setBanks(unsigned roml, unsigned romh)
{
    uint8_t* l = romlBank(roml);
    // Ocean decodes ROMH from the same bank register and the same ROM
    // (VICE's ocean_romh_read()): a 256K cartridge reaches banks 16-31 at
    // $a000 by selecting them.
    uint8_t* h = (hwType == CrtImage::TYPE_OCEAN) ? l : romhBank(romh);
    if ((l != romlNow) || (h != romhNow)) {
        romlNow   = l;
        romhNow   = h;
        changed   = true;
        bankMoved = true;
    }
}

void Cartridge::setMode(Mode mode)
{
    bool exrom = (mode == MODE_8K) || (mode == MODE_16K);
    bool game  = (mode == MODE_16K) || (mode == MODE_ULTIMAX);
    if ((exrom != exromLow) || (game != gameLow)) {
        exromLow = exrom;
        gameLow  = game;
        changed  = true;
    }
}

void Cartridge::reset()
{
    if (!loaded()) {
        return;
    }
    romlNow = nullptr;  // so setBanks() always marks a change
    switch (hwType) {
        case CrtImage::TYPE_NORMAL:
            exromLow = startExrom;
            gameLow  = startGame;
            setBanks(0, 0);
            break;
        case CrtImage::TYPE_SIMONS_BASIC:
            setMode(MODE_16K);
            setBanks(0, 0);
            break;
        case CrtImage::TYPE_KCS_POWER:
            // The reset line clears the latch. The RAM keeps what it holds.
            setMode(MODE_16K);
            kcsBefore = 0;
            setBanks(0, 0);
            break;
        case CrtImage::TYPE_OCEAN:
            setMode(oceanMode);
            ioWrite(0xde00, 0);
            break;
        case CrtImage::TYPE_FUNPLAY:
        case CrtImage::TYPE_MAGIC_DESK:
            setMode(MODE_8K);
            ioWrite(0xde00, 0);
            break;
        case CrtImage::TYPE_SYSTEM3:
        case CrtImage::TYPE_DINAMIC:
            setMode(MODE_8K);
            setBanks(0, 0);
            break;
        case CrtImage::TYPE_EASYFLASH:
            // Starts in Ultimax with bank 0, so the CPU boots from ROMH
            setBanks(0, 0);
            ioWrite(0xde00, 0);
            ioWrite(0xde02, 0);
            break;
    }
    changed = true;
}

// The KCS Power Cartridge has no register but a latch, which takes a new mode
// from the access itself at every access to I/O 1: GAME from whether it is a
// write, EXROM from address bit 1. The latch keeps the mode it had before as
// well, and shows it in bits 7 and 6 of $df80 (see ioRead()).
void Cartridge::kcsSwitch(Mode mode)
{
    kcsBefore = static_cast<uint8_t>((gameLow ? 0 : 0x80) | (exromLow ? 0 : 0x40));
    setMode(mode);
}

void Cartridge::freeze()
{
    if (hwType == CrtImage::TYPE_KCS_POWER) {
        kcsSwitch(MODE_ULTIMAX);
    }
}

// EasyFlash's $de02 picks the mode from its low three bits: GAME, EXROM and
// whether the GAME bit is used or left to the boot jumper. VICE's
// easyflash_memconfig[], with the jumper off.
static const uint8_t EASYFLASH_MODES[8] = {3, 3, 1, 1, 2, 3, 0, 1};

void Cartridge::ioWrite(uint16_t addr, uint8_t value)
{
    bool io1 = (addr < 0xdf00);
    switch (hwType) {
        case CrtImage::TYPE_OCEAN:
            if (io1) {
                setBanks(value & bankMask & 0x3f, 0);
            }
            break;
        case CrtImage::TYPE_MAGIC_DESK:
            if (io1) {
                // Bit 7 takes the cartridge off the bus.
                setBanks(value & bankMask, 0);
                setMode((value & 0x80) ? MODE_OFF : MODE_8K);
            }
            break;
        case CrtImage::TYPE_FUNPLAY:
            if (io1) {
                setBanks(funplayBank(value), 0);
                if ((value & 0xc6) == 0x00) {
                    setMode(MODE_8K);
                } else if ((value & 0xc6) == 0x86) {
                    setMode(MODE_OFF);
                }
            }
            break;
        case CrtImage::TYPE_SYSTEM3:
            // Any access to I/O 1 latches the bank from the address.
            if (io1) {
                setBanks(addr & 0x3f, 0);
            }
            break;
        case CrtImage::TYPE_SIMONS_BASIC:
            // A write maps the second half of the ROM in at $a000.
            if (io1) {
                setMode(MODE_16K);
            }
            break;
        case CrtImage::TYPE_EASYFLASH:
            if (io1) {
                if (addr & 2) {
                    setMode(static_cast<Mode>(EASYFLASH_MODES[value & 7]));
                } else {
                    unsigned bank = value & 0x3f;
                    setBanks(bank, bank);
                }
            } else {
                ram[addr & 0xff] = value;
            }
            break;
        case CrtImage::TYPE_KCS_POWER:
            if (io1) {
                kcsSwitch((addr & 2) ? MODE_ULTIMAX : MODE_16K);
            } else if (!(addr & 0x80)) {
                ram[addr & 0x7f] = value;
            }
            break;
        default:
            break;
    }
}

uint8_t Cartridge::ioRead(uint16_t addr, uint8_t* value)
{
    bool io1 = (addr < 0xdf00);
    switch (hwType) {
        case CrtImage::TYPE_SYSTEM3:
            if (io1) {
                setBanks(addr & 0x3f, 0);
            }
            return 0;
        case CrtImage::TYPE_DINAMIC:
            // A read of $de00-$de0f selects that bank.
            if (io1 && ((addr & 0xff) < 0x10)) {
                setBanks(addr & 0x0f, 0);
            }
            return 0;
        case CrtImage::TYPE_SIMONS_BASIC:
            // A read takes the $a000 half away again, leaving BASIC there.
            if (io1) {
                setMode(MODE_8K);
            }
            return 0;
        case CrtImage::TYPE_EASYFLASH:
            if (!io1) {
                *value = ram[addr & 0xff];
                return 0xff;
            }
            return 0;
        case CrtImage::TYPE_KCS_POWER:
            if (io1) {
                // The last page but one of ROML shows here in every mode, and
                // the cartridge runs code in it to get in and out of the map.
                kcsSwitch((addr & 2) ? MODE_OFF : MODE_8K);
                *value = romlNow[0x1e00 | (addr & 0xff)];
                return 0xff;
            }
            if (addr & 0x80) {
                // GAME in bit 7 and EXROM in bit 6, as they were before the
                // last switch: after the button, what CONTINUE has to put
                // back. VICE's kcs.c shows the mode as it is now, with the
                // bits the other way round. That is always Ultimax in the
                // freezer, which CONTINUE takes for 8K, so a program that ran
                // with the cartridge switched off gets ROM at $8000 instead
                // of its RAM. The freezer's own code settles it: it answers
                // %00 with STA $de00, %01 with STA $de02, %10 with BIT $de00
                // and %11 with a jump to $ded6, which is GAME and EXROM of
                // the mode each one sets.
                *value = kcsBefore;
                return 0xc0;
            }
            *value = ram[addr & 0x7f];
            return 0xff;
        default:
            return 0;
    }
}
