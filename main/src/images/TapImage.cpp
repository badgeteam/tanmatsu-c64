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
#include "TapImage.hpp"
#include <fcntl.h>
#include <unistd.h>
#include <cstring>

static const char   TAP_MAGIC[]    = "C64-TAPE-RAW";
static const size_t TAP_MAGIC_LEN  = 12;
static const size_t TAP_VERSION    = 12;
static const size_t TAP_SYSTEM     = 13;
static const size_t TAP_DATA_SIZE  = 16;
static const uint8_t TAP_SYSTEM_C64 = 0;

// read() can come back short on a slow card, so always loop.
static bool readFully(int fd, uint8_t* buf, size_t len)
{
    while (len > 0) {
        ssize_t got = read(fd, buf, len);
        if (got <= 0) {
            return false;
        }
        buf += got;
        len -= static_cast<size_t>(got);
    }
    return true;
}

// The header is checked by load() on its own, and the pulses are then read
// straight into place: a .tap can be a few megabytes, and holding it twice
// over while it is copied is a waste of the badge's memory.
bool TapImage::open(const char* path)
{
    close();
    int fd = ::open(path, O_RDONLY);
    if (fd < 0) {
        return false;
    }
    uint8_t header[HEADER_SIZE];
    off_t   fileSize = lseek(fd, 0, SEEK_END);
    bool    ok       = (fileSize >= static_cast<off_t>(HEADER_SIZE)) && (lseek(fd, 0, SEEK_SET) == 0) &&
                readFully(fd, header, HEADER_SIZE) && load(header, HEADER_SIZE);
    if (ok) {
        size_t stated = statedSize;
        size_t avail  = static_cast<size_t>(fileSize) - HEADER_SIZE;
        if ((stated == 0) || (stated > avail)) {
            stated = avail;
        }
        pulses.resize(stated);
        ok = readFully(fd, pulses.data(), stated);
    }
    ::close(fd);
    if (!ok) {
        close();
    }
    return ok;
}

bool TapImage::load(const uint8_t* data, size_t len)
{
    close();
    if ((len < HEADER_SIZE) || (memcmp(data, TAP_MAGIC, TAP_MAGIC_LEN) != 0)) {
        return false;
    }
    uint8_t version = data[TAP_VERSION];
    if ((version > 1) || (data[TAP_SYSTEM] != TAP_SYSTEM_C64)) {
        return false;
    }
    // The header's length is not always right: trust it only as far as the
    // file goes.
    statedSize = static_cast<size_t>(data[TAP_DATA_SIZE]) | (static_cast<size_t>(data[TAP_DATA_SIZE + 1]) << 8) |
                 (static_cast<size_t>(data[TAP_DATA_SIZE + 2]) << 16) |
                 (static_cast<size_t>(data[TAP_DATA_SIZE + 3]) << 24);
    size_t stated = statedSize;
    size_t avail  = len - HEADER_SIZE;
    if ((stated == 0) || (stated > avail)) {
        stated = avail;
    }
    pulses.assign(data + HEADER_SIZE, data + HEADER_SIZE + stated);
    tapVersion = version;
    opened     = true;
    return true;
}

void TapImage::close()
{
    pulses.clear();
    pulses.shrink_to_fit();
    tapVersion = 0;
    statedSize = 0;
    opened     = false;
}

uint32_t TapImage::pulseAt(size_t pos, size_t* next) const
{
    if (pos >= pulses.size()) {
        *next = pos;
        return 0;
    }
    uint8_t v = pulses[pos];
    if (v != 0) {
        *next = pos + 1;
        return static_cast<uint32_t>(v) * 8;
    }
    if (tapVersion == 0) {
        *next = pos + 1;
        return ZERO_GAP;
    }
    if (pos + 3 >= pulses.size()) {
        *next = pulses.size();
        return 0;
    }
    uint32_t cycles = static_cast<uint32_t>(pulses[pos + 1]) | (static_cast<uint32_t>(pulses[pos + 2]) << 8) |
                      (static_cast<uint32_t>(pulses[pos + 3]) << 16);
    *next = pos + 4;
    return (cycles != 0) ? cycles : ZERO_GAP;
}
