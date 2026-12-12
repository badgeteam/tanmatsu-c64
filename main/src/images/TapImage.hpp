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
#include <vector>

// Reader for .tap raw tape images.
//
// A .tap is the signal off a cassette, not the files on it: after a 20 byte
// header ("C64-TAPE-RAW", the version, the machine, the video standard, and
// the length of the data), each byte is the time from one falling edge of
// the read line to the next, in units of 8 C64 cycles. A zero byte is a
// pulse too long for one byte. In version 0 it stands for a long gap of no
// stated length; in version 1 the next three bytes give its length in
// cycles, little endian. The handling of both follows VICE
// (src/datasette/datasette.c, fetch_gap(), by Andreas Boose, Andreas
// Matthies and Marco van den Heuvel, GPL v2 or later): a version 0 zero is
// 2500 cycles, as mtap writes them, and so is a version 1 zero with a length
// of 0.
//
// The whole image is held in memory, since a loader reads it a byte every
// few hundred cycles and a .tap is rarely more than a megabyte.
class TapImage {
   public:
    static const size_t   HEADER_SIZE = 20;
    // What VICE's DatasetteZeroGapDelay defaults to.
    static const uint32_t ZERO_GAP    = 2500;

    bool open(const char* path);
    // The same from a buffer, for the tests. Returns false if it is not a
    // C64 .tap of version 0 or 1.
    bool load(const uint8_t* data, size_t len);
    void close();

    bool    isOpen() const { return opened; }
    uint8_t version() const { return tapVersion; }
    // The pulse data, after the header.
    size_t  size() const { return pulses.size(); }

    // The pulse at `pos`, in C64 cycles, and the position after it. Returns
    // 0 at the end of the tape, including a version 1 gap cut short by it.
    uint32_t pulseAt(size_t pos, size_t* next) const;

   private:
    std::vector<uint8_t> pulses;
    uint8_t              tapVersion = 0;
    // The data length the header gives, which may be wrong.
    size_t               statedSize = 0;
    bool                 opened     = false;
};
