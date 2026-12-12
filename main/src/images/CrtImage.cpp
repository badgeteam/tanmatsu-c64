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
#include "CrtImage.hpp"
#include <fcntl.h>
#include <unistd.h>
#include <cstring>

static const char   CRT_MAGIC[]     = "C64 CARTRIDGE   ";
static const size_t CRT_HDR_SIZE    = 0x40;
static const size_t CRT_HDR_LENGTH  = 0x10;
static const size_t CRT_HDR_VERSION = 0x14;
static const size_t CRT_HDR_TYPE    = 0x16;
static const size_t CRT_HDR_EXROM   = 0x18;
static const size_t CRT_HDR_GAME    = 0x19;
static const size_t CRT_HDR_NAME    = 0x20;
static const size_t CRT_NAME_LEN    = 0x20;

static const size_t CHIP_HDR_SIZE = 0x10;

// More chips than this is not a cartridge but a broken file: the largest
// supported, a 1MB EasyFlash, has 128.
static const size_t MAX_CHIPS = 512;

static uint16_t be16(const uint8_t* p)
{
    return static_cast<uint16_t>((p[0] << 8) | p[1]);
}

static uint32_t be32(const uint8_t* p)
{
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

// read() can come back short on a slow card, so always loop.
static bool readFully(int fd, void* buf, size_t len)
{
    uint8_t* p = static_cast<uint8_t*>(buf);
    while (len > 0) {
        ssize_t got = read(fd, p, len);
        if (got <= 0) return false;
        p   += got;
        len -= static_cast<size_t>(got);
    }
    return true;
}

CrtImage::~CrtImage()
{
    close();
}

void CrtImage::close()
{
    if (fd >= 0) {
        ::close(fd);
        fd = -1;
    }
    chipList.clear();
    cartName.clear();
    type     = 0;
    ver      = 0;
    exromLow = false;
    gameLow  = false;
}

bool CrtImage::open(const char* path)
{
    close();

    fd = ::open(path, O_RDONLY);
    if (fd < 0) return false;

    off_t fileSize = lseek(fd, 0, SEEK_END);
    if ((fileSize < static_cast<off_t>(CRT_HDR_SIZE)) || (lseek(fd, 0, SEEK_SET) != 0)) {
        close();
        return false;
    }

    uint8_t hdr[CRT_HDR_SIZE];
    if (!readFully(fd, hdr, sizeof(hdr)) || (memcmp(hdr, CRT_MAGIC, 16) != 0)) {
        close();
        return false;
    }

    // Some old tools wrote $20 here although the header is $40 long; the
    // chips still start at $40 in those files.
    uint32_t hdrLen = be32(hdr + CRT_HDR_LENGTH);
    if (hdrLen < CRT_HDR_SIZE) {
        hdrLen = CRT_HDR_SIZE;
    }
    ver            = be16(hdr + CRT_HDR_VERSION);
    type           = be16(hdr + CRT_HDR_TYPE);
    exromLow       = (hdr[CRT_HDR_EXROM] == 0);
    gameLow        = (hdr[CRT_HDR_GAME] == 0);
    size_t nameLen = 0;
    while ((nameLen < CRT_NAME_LEN) && (hdr[CRT_HDR_NAME + nameLen] != 0)) {
        nameLen++;
    }
    cartName.assign(reinterpret_cast<const char*>(hdr + CRT_HDR_NAME), nameLen);

    // The chips follow one another to the end of the file. Anything that is
    // not a CHIP header ends the list, as it does in VICE.
    off_t pos = hdrLen;
    while (pos + static_cast<off_t>(CHIP_HDR_SIZE) <= fileSize) {
        uint8_t chip[CHIP_HDR_SIZE];
        if ((lseek(fd, pos, SEEK_SET) != pos) || !readFully(fd, chip, sizeof(chip))) {
            close();
            return false;
        }
        if (memcmp(chip, "CHIP", 4) != 0) {
            break;
        }
        uint32_t packet = be32(chip + 4);
        CrtChip  c;
        c.type     = be16(chip + 8);
        c.bank     = be16(chip + 10);
        c.loadAddr = be16(chip + 12);
        c.size     = be16(chip + 14);
        c.offset   = static_cast<uint32_t>(pos) + CHIP_HDR_SIZE;
        if ((packet < CHIP_HDR_SIZE) || (c.size > packet - CHIP_HDR_SIZE) ||
            (static_cast<uint32_t>(c.loadAddr) + c.size > 0x10000) ||
            (static_cast<off_t>(c.offset) + c.size > fileSize) || (chipList.size() >= MAX_CHIPS)) {
            close();
            return false;
        }
        chipList.push_back(c);
        pos += packet;
    }

    if (chipList.empty()) {
        close();
        return false;
    }
    return true;
}

bool CrtImage::readChip(size_t index, uint8_t* dest) const
{
    if ((fd < 0) || (index >= chipList.size())) return false;
    const CrtChip& c = chipList[index];
    if (lseek(fd, c.offset, SEEK_SET) != static_cast<off_t>(c.offset)) return false;
    return readFully(fd, dest, c.size);
}
