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
#include "VIC.hpp"
#include <cstdint>
#include <cstring>
#include "DisplayDriver.hpp"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "sid/sid.hpp"

static const uint16_t* tftColorFromC64ColorArr;

// Which multicolour bit pairs count as foreground, for sprite priority and for
// sprite-to-background collision. In the multicolour modes 00 and 01 both
// belong to the background; only 10 and 11 are foreground. Frodo builds the
// same mask by keeping the high bit of each pair and spreading it across the
// two pixels: "(data & 0xaa) | (data & 0xaa) >> 1" (src/VIC.cpp, el_mc_text
// and el_mc_bitmap). Calling 01 foreground hides sprites behind what should be
// background, and only in multicolour areas -- hires tests the bit itself and
// was never wrong.
static bool collArr[4] = {false, false, true, true};

VIC::VIC()
{
    bitmap = nullptr;
}

void VIC::drawByteStdData(uint8_t data, uint16_t& idx, uint16_t& xp, uint16_t col, uint16_t bgcol, uint8_t dx)
{
    uint8_t bitval = 128;
    for (uint8_t i = 0; i < 8 - dx; i++) {
        if (data & bitval) {
            bitmap[idx++]        = col;
            spritedatacoll[xp++] = true;
        } else {
            bitmap[idx++] = bgcol;
            xp++;
        }
        bitval >>= 1;
    }
}

void VIC::drawByteMCData(uint8_t data, uint16_t& idx, uint16_t& xp, uint16_t* tftColArr, bool* collArr, uint8_t dx)
{
    uint8_t bitshift = 6;
    for (uint8_t i = 0; i < (8 - dx) >> 1; i++) {
        uint8_t  bitpair      = (data >> bitshift) & 0x03;
        uint16_t tftcolor     = tftColArr[bitpair];
        bitmap[idx++]         = tftcolor;
        bitmap[idx++]         = tftcolor;
        spritedatacoll[xp++]  = collArr[bitpair];
        spritedatacoll[xp++]  = collArr[bitpair];
        bitshift             -= 2;
    }
}

void VIC::drawblankline(uint8_t line)
{
    uint16_t framecol = tftColorFromC64ColorArr[vicreg[0x20] & 15];
    uint16_t idx      = line * 320;
    for (uint16_t i = 0; i < 320; i++) {
        bitmap[idx++] = framecol;
    }
}

// RSEL=0 closes the display window four lines at each end. YSCROLL used to be
// applied here as well, as a translation of the whole finished picture, which
// is what made FLD slide the screen instead of stretching it; it now reaches
// the renderer through RC and VC instead and nothing is shifted.
void VIC::shiftDy(uint8_t line)
{
    bool only24rows = !(vicreg[0x11] & 8);
    if (only24rows) {
        if ((line <= 3) || (line >= 196)) {
            drawblankline(line);
        }
    }
}

void VIC::shiftDx(uint8_t dx, uint16_t bgcol, uint16_t& idx)
{
    for (uint8_t i = 0; i < dx; i++) {
        bitmap[idx++] = bgcol;
    }
}

void VIC::drawOnly38ColsFrame(uint16_t tmpidx)
{
    bool only38cols = !(vicreg[0x16] & 8);
    if (only38cols) {
        uint16_t framecol = tftColorFromC64ColorArr[vicreg[0x20] & 15];
        for (uint8_t xp = 0; xp < 8; xp++) {
            bitmap[tmpidx++] = framecol;
        }
    }
}

void VIC::drawStdCharModeInt(uint8_t* screenMap, uint16_t bgcol, uint8_t row, uint8_t dx, uint16_t& xp, uint16_t idxmap,
                             uint16_t& idx)
{
    uint16_t col      = tftColorFromC64ColorArr[colormap[idxmap] & 15];
    uint8_t  ch       = screenMap[idxmap];
    uint16_t idxch    = ch << 3;
    uint8_t  chardata = charset[idxch + row];
    drawByteStdData(chardata, idx, xp, col, bgcol, dx);
}

void VIC::drawStdCharMode(uint8_t* screenMap, uint8_t bgColor, uint8_t line, uint8_t dx, uint16_t vcline,
                          uint8_t rcline)
{
    uint16_t bgcol = tftColorFromC64ColorArr[bgColor & 15];
    shiftDy(line);
    uint16_t lowval     = 0;
    uint16_t highval    = 200 * 320;
    bool     only24rows = !(vicreg[0x11] & 8);
    if (only24rows) {
        lowval  = 4 * 320;
        highval = 196 * 320;
    }
    int32_t idx2 = line * 320;
    if ((idx2 >= lowval) && (idx2 < highval)) {
        uint16_t idx = (uint16_t)idx2;
        shiftDx(dx, bgcol, idx);
        uint8_t  row    = rcline;
        uint16_t idxmap = vcline;
        uint16_t xp     = 0;
        drawStdCharModeInt(screenMap, bgcol, row, 0, xp, idxmap++, idx);
        drawOnly38ColsFrame(idx - 8 - dx);
        for (uint8_t x = 1; x < 39; x++) {
            drawStdCharModeInt(screenMap, bgcol, row, 0, xp, idxmap++, idx);
        }
        drawStdCharModeInt(screenMap, bgcol, row, dx, xp, idxmap, idx);
        drawOnly38ColsFrame(idx - 8);
    }
}

void VIC::drawMCCharModeInt(uint8_t* screenMap, uint16_t bgcol, uint16_t* tftColArr, uint8_t row, uint8_t dx,
                            uint16_t& xp, uint16_t idxmap, uint16_t& idx)
{
    uint8_t  colc64   = colormap[idxmap] & 15;
    uint8_t  ch       = screenMap[idxmap];
    uint16_t idxch    = ch << 3;
    uint8_t  chardata = charset[idxch + row];
    if (colc64 & 8) {
        tftColArr[3] = tftColorFromC64ColorArr[colc64 & 7];
        drawByteMCData(chardata, idx, xp, tftColArr, collArr, dx);
    } else {
        drawByteStdData(chardata, idx, xp, tftColorFromC64ColorArr[colc64], bgcol, dx);
    }
}

void VIC::drawMCCharMode(uint8_t* screenMap, uint8_t bgColor, uint8_t color1, uint8_t color2, uint8_t line,
                         uint8_t dx, uint16_t vcline, uint8_t rcline)
{
    uint16_t bgcol = tftColorFromC64ColorArr[bgColor & 15];
    shiftDy(line);
    uint16_t lowval     = 0;
    uint16_t highval    = 200 * 320;
    bool     only24rows = !(vicreg[0x11] & 8);
    if (only24rows) {
        lowval  = 4 * 320;
        highval = 196 * 320;
    }
    int32_t idx2 = line * 320;
    if ((idx2 >= lowval) && (idx2 < highval)) {
        uint16_t idx = (uint16_t)idx2;
        shiftDx(dx, bgcol, idx);
        uint16_t tftColArr[4];
        tftColArr[0]    = bgcol;
        tftColArr[1]    = tftColorFromC64ColorArr[color1 & 15];
        tftColArr[2]    = tftColorFromC64ColorArr[color2 & 15];
        uint8_t  row    = rcline;
        uint16_t idxmap = vcline;
        uint16_t xp     = 0;
        drawMCCharModeInt(screenMap, bgcol, tftColArr, row, 0, xp, idxmap++, idx);
        drawOnly38ColsFrame(idx - 8 - dx);
        for (uint8_t x = 1; x < 39; x++) {
            drawMCCharModeInt(screenMap, bgcol, tftColArr, row, 0, xp, idxmap++, idx);
        }
        drawMCCharModeInt(screenMap, bgcol, tftColArr, row, dx, xp, idxmap, idx);
        drawOnly38ColsFrame(idx - 8);
    }
}

void VIC::drawExtBGColCharModeInt(uint8_t* screenMap, uint8_t* bgColArr, uint8_t row, uint8_t dx, uint16_t& xp,
                                  uint16_t idxmap, uint16_t& idx)
{
    uint16_t col      = tftColorFromC64ColorArr[colormap[idxmap] & 15];
    uint8_t  ch       = screenMap[idxmap];
    uint8_t  ch6bits  = ch & 0x3f;
    uint16_t bgcol    = tftColorFromC64ColorArr[bgColArr[ch >> 6] & 15];
    uint16_t idxch    = ch6bits << 3;
    uint8_t  chardata = charset[idxch + row];
    drawByteStdData(chardata, idx, xp, col, bgcol, dx);
}

void VIC::drawExtBGColCharMode(uint8_t* screenMap, uint8_t* bgColArr, uint8_t line, uint8_t dx, uint16_t vcline,
                               uint8_t rcline)
{
    uint8_t bgcol0 = tftColorFromC64ColorArr[bgColArr[0]];
    shiftDy(line);
    uint16_t lowval     = 0;
    uint16_t highval    = 200 * 320;
    bool     only24rows = !(vicreg[0x11] & 8);
    if (only24rows) {
        lowval  = 4 * 320;
        highval = 196 * 320;
    }
    int32_t idx2 = line * 320;
    if ((idx2 >= lowval) && (idx2 < highval)) {
        uint16_t idx = (uint16_t)idx2;
        shiftDx(dx, bgcol0, idx);
        uint8_t  row    = rcline;
        uint16_t idxmap = vcline;
        uint16_t xp     = 0;
        drawExtBGColCharModeInt(screenMap, bgColArr, row, 0, xp, idxmap++, idx);
        drawOnly38ColsFrame(idx - 8 - dx);
        for (uint8_t x = 1; x < 39; x++) {
            drawExtBGColCharModeInt(screenMap, bgColArr, row, 0, xp, idxmap++, idx);
        }
        drawExtBGColCharModeInt(screenMap, bgColArr, row, dx, xp, idxmap, idx);
        drawOnly38ColsFrame(idx - 8);
    }
}

void VIC::drawMCBitmapModeInt(uint8_t* multicolorBitmap, uint8_t* colorMap1, uint16_t* tftColArr, uint16_t cidx,
                              uint16_t mcidx, uint8_t row, uint8_t dx, uint16_t& xp, uint16_t& idx)
{
    uint8_t color1 = colorMap1[cidx];
    uint8_t color2 = colormap[cidx];
    tftColArr[1]   = tftColorFromC64ColorArr[(color1 >> 4) & 0x0f];
    tftColArr[2]   = tftColorFromC64ColorArr[color1 & 0x0f];
    tftColArr[3]   = tftColorFromC64ColorArr[color2 & 0x0f];
    uint8_t data   = multicolorBitmap[mcidx + row];
    drawByteMCData(data, idx, xp, tftColArr, collArr, dx);
}

void VIC::drawMCBitmapMode(uint8_t* multicolorBitmap, uint8_t* colorMap1, uint8_t backgroundColor, uint8_t line,
                           uint8_t dx, uint16_t vcline, uint8_t rcline)
{
    uint16_t tftColArr[4];
    tftColArr[0] = tftColorFromC64ColorArr[backgroundColor & 0x0f];
    shiftDy(line);
    uint16_t lowval     = 0;
    uint16_t highval    = 200 * 320;
    bool     only24rows = !(vicreg[0x11] & 8);
    if (only24rows) {
        lowval  = 4 * 320;
        highval = 196 * 320;
    }
    int32_t idx2 = line * 320;
    if ((idx2 >= lowval) && (idx2 < highval)) {
        uint16_t idx = (uint16_t)idx2;
        shiftDx(dx, tftColArr[0], idx);
        uint8_t  row   = rcline;
        uint16_t cidx  = vcline;
        uint16_t mcidx = vcline << 3;
        uint16_t xp    = 0;
        drawMCBitmapModeInt(multicolorBitmap, colorMap1, tftColArr, cidx++, mcidx, row, 0, xp, idx);
        mcidx += 8;
        drawOnly38ColsFrame(idx - 8 - dx);
        for (uint8_t x = 1; x < 39; x++) {
            drawMCBitmapModeInt(multicolorBitmap, colorMap1, tftColArr, cidx++, mcidx, row, 0, xp, idx);
            mcidx += 8;
        }
        drawMCBitmapModeInt(multicolorBitmap, colorMap1, tftColArr, cidx, mcidx, row, dx, xp, idx);
        drawOnly38ColsFrame(idx - 8);
    }
}

void VIC::drawStdBitmapModeInt(uint8_t* hiresBitmap, uint8_t* colorMap, uint16_t hiidx, uint16_t& colidx, uint8_t row,
                               uint8_t dx, uint16_t& xp, uint16_t& idx)
{
    uint8_t  color   = colorMap[colidx++];
    uint8_t  colorfg = (color & 0xf0) >> 4;
    uint8_t  colorbg = color & 0x0f;
    uint16_t col     = tftColorFromC64ColorArr[colorfg];
    uint16_t bgcol   = tftColorFromC64ColorArr[colorbg];
    uint8_t  data    = hiresBitmap[hiidx + row];
    drawByteStdData(data, idx, xp, col, bgcol, dx);
}

void VIC::drawStdBitmapMode(uint8_t* hiresBitmap, uint8_t* colorMap, uint8_t line, uint8_t dx, uint16_t vcline,
                            uint8_t rcline)
{
    // TODO: background color is specific for each "tile"
    shiftDy(line);
    uint16_t lowval     = 0;
    uint16_t highval    = 200 * 320;
    bool     only24rows = !(vicreg[0x11] & 8);
    if (only24rows) {
        lowval  = 4 * 320;
        highval = 196 * 320;
    }
    int32_t idx2 = line * 320;
    if ((idx2 >= lowval) && (idx2 < highval)) {
        uint16_t idx = (uint16_t)idx2;
        shiftDx(dx, 0, idx);
        uint8_t  row    = rcline;
        uint16_t colidx = vcline;
        uint16_t hiidx  = vcline << 3;
        uint16_t xp     = 0;
        drawStdBitmapModeInt(hiresBitmap, colorMap, hiidx, colidx, row, 0, xp, idx);
        hiidx += 8;
        drawOnly38ColsFrame(idx - 8 - dx);
        for (uint8_t x = 1; x < 39; x++) {
            drawStdBitmapModeInt(hiresBitmap, colorMap, hiidx, colidx, row, 0, xp, idx);
            hiidx += 8;
        }
        drawStdBitmapModeInt(hiresBitmap, colorMap, hiidx, colidx, row, dx, xp, idx);
        drawOnly38ColsFrame(idx - 8);
    }
}

void VIC::drawBlackLine(uint8_t line)
{
    uint16_t idx      = static_cast<uint16_t>(line) * 320;
    uint16_t blackcol = tftColorFromC64ColorArr[0];
    for (uint16_t i = 0; i < 320; i++) {
        bitmap[idx++] = blackcol;
    }
}

// The idle state. When the row counter has run out and no bad line has come
// along to restart the display, the VIC keeps on fetching, but always from the
// same place: $3fff of the current bank, or $39ff when ECM is set. There is no
// screen matrix and no colour RAM behind it, so the same byte is drawn in all
// forty columns, in black on the background colour. Frodo does exactly this in
// el_std_idle and el_mc_idle (src/VIC.cpp); its idle switch sends standard
// bitmap mode and the invalid modes to a black line instead, and so does this.
//
// This is what an FLD demo is really asking for. Freezing RC and VCBASE
// stretches the last row that was fetched down the screen and then, once the
// row counter has wrapped, leaves the idle picture behind it.
void VIC::drawIdleMode(uint8_t bgColor, uint8_t line, uint8_t dx, bool ecm, bool bmm, bool mcm)
{
    bool stdidle = (!bmm) && !(ecm && mcm);
    bool mcidle  = bmm && mcm && (!ecm);
    if ((!stdidle) && (!mcidle)) {
        drawBlackLine(line);
        return;
    }
    uint16_t bgcol = tftColorFromC64ColorArr[bgColor & 15];
    shiftDy(line);
    uint16_t lowval     = 0;
    uint16_t highval    = 200 * 320;
    bool     only24rows = !(vicreg[0x11] & 8);
    if (only24rows) {
        lowval  = 4 * 320;
        highval = 196 * 320;
    }
    int32_t idx2 = line * 320;
    if ((idx2 < lowval) || (idx2 >= highval)) {
        return;
    }
    uint16_t idx = (uint16_t)idx2;
    shiftDx(dx, bgcol, idx);
    uint16_t xp = 0;
    if (stdidle) {
        uint8_t  data = ram[vicmem + (ecm ? 0x39ff : 0x3fff)];
        uint16_t col  = tftColorFromC64ColorArr[0];
        drawByteStdData(data, idx, xp, col, bgcol, 0);
        drawOnly38ColsFrame(idx - 8 - dx);
        for (uint8_t x = 1; x < 39; x++) {
            drawByteStdData(data, idx, xp, col, bgcol, 0);
        }
        drawByteStdData(data, idx, xp, col, bgcol, dx);
    } else {
        uint8_t  data = ram[vicmem + 0x3fff];
        uint16_t tftColArr[4];
        tftColArr[0] = bgcol;
        tftColArr[1] = tftColorFromC64ColorArr[0];
        tftColArr[2] = tftColArr[1];
        tftColArr[3] = tftColArr[1];
        drawByteMCData(data, idx, xp, tftColArr, collArr, 0);
        drawOnly38ColsFrame(idx - 8 - dx);
        for (uint8_t x = 1; x < 39; x++) {
            drawByteMCData(data, idx, xp, tftColArr, collArr, 0);
        }
        drawByteMCData(data, idx, xp, tftColArr, collArr, dx);
    }
    drawOnly38ColsFrame(idx - 8);
}

void VIC::drawSpriteDataSC(uint8_t bitnr, int16_t xpos, uint8_t ypos, uint8_t* data, uint8_t color)
{
    uint16_t tftcolor = tftColorFromC64ColorArr[color];
    uint16_t idx      = xpos + ypos * 320;
    for (uint8_t x = 0; x < 3; x++) {
        uint8_t d      = *data++;
        uint8_t bitval = 128;
        for (uint8_t i = 0; i < 8; i++) {
            if (xpos < 0) {
                idx++;
                xpos++;
                continue;
            } else if (xpos >= 320) {
                return;
            }
            if (d & bitval) {
                uint8_t bgspriteprio = vicreg[0x1b] & bitnr;
                if (spritedatacoll[xpos]) {
                    // sprite - data collision
                    vicreg[0x1f] |= bitnr;
                }
                if (bgspriteprio && spritedatacoll[xpos]) {
                    // background prio
                    idx++;
                } else {
                    bitmap[idx++] = tftcolor;
                }
                uint8_t sprcoll = spritespritecoll[xpos];
                if (sprcoll != 0) {
                    // sprite - sprite collision
                    vicreg[0x1e] |= sprcoll | bitnr;
                }
                spritespritecoll[xpos++] = sprcoll | bitnr;
            } else {
                idx++;
                xpos++;
            }
            bitval >>= 1;
        }
    }
}

void VIC::drawSpriteDataSCDS(uint8_t bitnr, int16_t xpos, uint8_t ypos, uint8_t* data, uint8_t color)
{
    uint16_t tftcolor = tftColorFromC64ColorArr[color];
    uint16_t idx      = xpos + ypos * 320;
    for (uint8_t x = 0; x < 3; x++) {
        uint8_t d      = *data++;
        uint8_t bitval = 128;
        for (uint8_t i = 0; i < 8; i++) {
            if (xpos < 0) {
                idx  += 2;
                xpos += 2;
                continue;
            } else if (xpos >= 320) {
                return;
            }
            if (d & bitval) {
                uint8_t bgspriteprio = vicreg[0x1b] & bitnr;
                if (spritedatacoll[xpos] || spritedatacoll[xpos + 1]) {
                    // sprite - data collision
                    vicreg[0x1f] |= bitnr;
                }
                if (bgspriteprio && spritedatacoll[xpos]) {
                    // background prio
                    idx++;
                } else {
                    bitmap[idx++] = tftcolor;
                }
                if (bgspriteprio && spritedatacoll[xpos + 1]) {
                    // background prio
                    idx++;
                } else {
                    bitmap[idx++] = tftcolor;
                }
                uint8_t sprcoll = spritespritecoll[xpos];
                if (sprcoll != 0) {
                    // sprite - sprite collision
                    vicreg[0x1e] |= sprcoll | bitnr;
                }
                spritespritecoll[xpos++] = sprcoll | bitnr;
            } else {
                idx  += 2;
                xpos += 2;
            }
            bitval >>= 1;
        }
    }
}

void VIC::drawSpriteDataMC2Bits(uint8_t idxc, uint16_t& idx, int16_t& xpos, uint8_t bitnr, uint16_t* tftcolor)
{
    if (xpos < 0) {
        idx  += 2;
        xpos += 2;
        return;
    } else if (xpos >= 320) {
        return;
    }
    if (idxc) {
        uint8_t bgspriteprio = vicreg[0x1b] & bitnr;
        if (spritedatacoll[xpos] || spritedatacoll[xpos + 1]) {
            // sprite - data collision
            vicreg[0x1f] |= bitnr;
        }
        if (bgspriteprio && spritedatacoll[xpos]) {
            // background prio
            idx++;
        } else {
            bitmap[idx++] = tftcolor[idxc];
        }
        if (bgspriteprio && spritedatacoll[xpos + 1]) {
            // background prio
            idx++;
        } else {
            bitmap[idx++] = tftcolor[idxc];
        }
        uint8_t bitnrcollxpos0 = spritespritecoll[xpos];
        uint8_t bitnrcollxpos1 = spritespritecoll[xpos + 1];
        if (bitnrcollxpos0 != 0) {
            // sprite - sprite collision
            vicreg[0x1e] |= bitnrcollxpos0 | bitnr;
        }
        if (bitnrcollxpos1 != 0) {
            // sprite - sprite collision
            vicreg[0x1e] |= bitnrcollxpos1 | bitnr;
        }
        spritespritecoll[xpos++] = bitnrcollxpos0 | bitnr;
        spritespritecoll[xpos++] = bitnrcollxpos1 | bitnr;
    } else {
        idx  += 2;
        xpos += 2;
    }
}

void VIC::drawSpriteDataMC(uint8_t bitnr, int16_t xpos, uint8_t ypos, uint8_t* data, uint8_t color10, uint8_t color01,
                           uint8_t color11)
{
    uint16_t tftcolor[4] = {0, tftColorFromC64ColorArr[color01], tftColorFromC64ColorArr[color10],
                            tftColorFromC64ColorArr[color11]};
    uint16_t idx         = xpos + ypos * 320;
    for (uint8_t x = 0; x < 3; x++) {
        uint8_t d    = *data++;
        uint8_t idxc = (d & 192) >> 6;
        drawSpriteDataMC2Bits(idxc, idx, xpos, bitnr, tftcolor);
        idxc = (d & 48) >> 4;
        drawSpriteDataMC2Bits(idxc, idx, xpos, bitnr, tftcolor);
        idxc = (d & 12) >> 2;
        drawSpriteDataMC2Bits(idxc, idx, xpos, bitnr, tftcolor);
        idxc = (d & 3);
        drawSpriteDataMC2Bits(idxc, idx, xpos, bitnr, tftcolor);
    }
}

void VIC::drawSpriteDataMCDS(uint8_t bitnr, int16_t xpos, uint8_t ypos, uint8_t* data, uint8_t color10, uint8_t color01,
                             uint8_t color11)
{
    uint16_t tftcolor[4] = {0, tftColorFromC64ColorArr[color01], tftColorFromC64ColorArr[color10],
                            tftColorFromC64ColorArr[color11]};
    uint16_t idx         = xpos + ypos * 320;
    for (uint8_t x = 0; x < 3; x++) {
        uint8_t d    = *data++;
        uint8_t idxc = (d & 192) >> 6;
        drawSpriteDataMC2Bits(idxc, idx, xpos, bitnr, tftcolor);
        xpos -= 2;
        drawSpriteDataMC2Bits(idxc, idx, xpos, bitnr, tftcolor);
        idxc = (d & 48) >> 4;
        drawSpriteDataMC2Bits(idxc, idx, xpos, bitnr, tftcolor);
        xpos -= 2;
        drawSpriteDataMC2Bits(idxc, idx, xpos, bitnr, tftcolor);
        idxc = (d & 12) >> 2;
        drawSpriteDataMC2Bits(idxc, idx, xpos, bitnr, tftcolor);
        xpos -= 2;
        drawSpriteDataMC2Bits(idxc, idx, xpos, bitnr, tftcolor);
        idxc = (d & 3);
        drawSpriteDataMC2Bits(idxc, idx, xpos, bitnr, tftcolor);
        xpos -= 2;
        drawSpriteDataMC2Bits(idxc, idx, xpos, bitnr, tftcolor);
    }
}

// The sprites the VIC fetches data for in a raster line, one bit per sprite.
// Where in the line each fetch falls, and so which cycles it takes from the
// CPU, is worked out by CPUC64::buildBaMask().
uint8_t VIC::spriteDmaSet(uint16_t line) const
{
    // No sprite DMA when display is disabled
    if (!(vicreg[0x11] & 16)) {
        return 0;
    }
    uint8_t spritesdoubley = vicreg[0x17];
    uint8_t spritesenabled = vicreg[0x15];
    uint8_t set            = 0;
    // Sprites are positioned against the raster line itself. YSCROLL scrolls the
    // character display and nothing else, so it must not enter this comparison.
    // Only 8 bit for line comparison, so sprites repeat if placed in extremes of the screen
    uint8_t l = line;
    for (uint8_t nr = 0; nr < 8; nr++) {
        uint8_t  bit      = 1 << nr;
        uint16_t y        = vicreg[0x01 + nr * 2];
        uint8_t  facysize = (spritesdoubley & bit) ? 2 : 1;
        if ((spritesenabled & bit) && (l >= y) && (l < (y + 21 * facysize))) {
            set |= bit;
        }
    }
    return set;
}

void VIC::drawSprites(uint8_t line)
{
    uint8_t spritesenabled = vicreg[0x15];
    uint8_t spritesdoubley = vicreg[0x17];
    uint8_t spritesdoublex = vicreg[0x1d];
    uint8_t multicolorreg  = vicreg[0x1c];
    uint8_t color01        = vicreg[0x25] & 0x0f;
    uint8_t color11        = vicreg[0x26] & 0x0f;
    memset(spritespritecoll, 0, sizeof(spritespritecoll));
    uint8_t bitval = 128;
    for (int8_t nr = 7; nr >= 0; nr--) {
        if (spritesenabled & bitval) {
            uint8_t  facysize = (spritesdoubley & bitval) ? 2 : 1;
            uint16_t y        = vicreg[0x01 + nr * 2];
            if ((line >= y) && (line < (y + 21 * facysize))) {
                int16_t x = vicreg[0x00 + nr * 2] - 24;
                if (vicreg[0x10] & bitval) {
                    x += 256;
                }
                // The sprite line fetched on raster `line` is shown on the
                // next one, and the first display line, 0x33, is row 0 of the
                // framebuffer.
                uint8_t  ypos     = line - 0x32;
                uint16_t dataaddr = ram[screenmemstart + 1016 + nr] * 64;
                uint8_t* data     = ram + vicmem + dataaddr + ((line - y) / facysize) * 3;
                uint8_t  col      = vicreg[0x27 + nr] & 0x0f;
                if (multicolorreg & bitval) {
                    if (spritesdoublex & bitval) {
                        drawSpriteDataMCDS(bitval, x, ypos, data, col, color01, color11);
                    } else {
                        drawSpriteDataMC(bitval, x, ypos, data, col, color01, color11);
                    }
                } else {
                    if (spritesdoublex & bitval) {
                        drawSpriteDataSCDS(bitval, x, ypos, data, col);
                    } else {
                        drawSpriteDataSC(bitval, x, ypos, data, col);
                    }
                }
            }
        }
        bitval >>= 1;
    }
    if (vicreg[0x1f] != 0) {
        if (vicreg[0x1a] & 2) {
            vicreg[0x19] |= 0x82;
        } else {
            vicreg[0x19] |= 0x02;
        }
    }
    if (vicreg[0x1e] != 0) {
        if (vicreg[0x1a] & 4) {
            vicreg[0x19] |= 0x84;
        } else {
            vicreg[0x19] |= 0x04;
        }
    }
}

void VIC::initVarsAndRegs()
{
    for (uint8_t i = 0; i < 0x40; i++) {
        vicreg[i] = 0;
    }
    vicreg[0x11] = 0x1b;
    vicreg[0x16] = 0xc8;
    vicreg[0x18] = 0x15;
    vicreg[0x19] = 0x71;
    vicreg[0x1a] = 0xf0;

    cntRefreshs     = 0;
    vc              = 0;
    vcbase          = 0;
    rc              = 0;
    displaystate    = false;
    badlinesenabled = false;
    syncd020        = 255;
    vicmem          = 0;
    bitmapstart     = 0x2000;
    screenmemstart  = 1024;
    rasterline      = 0;
    charset         = chrom;

    numEvents      = 0;
    lateEvent      = false;
    verticalBorder = true;
    memset(matrixLine, 0, sizeof(matrixLine));
    memset(colorLine, 0, sizeof(colorLine));
}

void VIC::initLCDController()
{
    configDisplay.displayDriver->init();
}

void VIC::init(uint8_t* ram, uint8_t* charrom, SID* sid)
{
    if (bitmap != nullptr) {
        // init method must be called only once
        return;
    }
    this->ram   = ram;
    this->chrom = charrom;
    this->sid   = sid;

    // allocate bitmap memory to be transfered to LCD
    bitmap       = (uint16_t*)heap_caps_calloc(320 * (200 + 8), sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_SPIRAM);
    // field is 200 Active + (50 - 16) + (276 - 250) = 260
    // Starts at line 16 ends at 276
    bordercolors = (uint16_t*)heap_caps_calloc(260, sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_SPIRAM);

    // div init
    colormap                = new uint8_t[1024]();
    tftColorFromC64ColorArr = configDisplay.displayDriver->getC64Colors();
    initVarsAndRegs();
}

void VIC::refresh(bool refreshframecolor)
{
    configDisplay.displayDriver->drawBitmap(bitmap);
    configDisplay.displayDriver->drawFrame(bordercolors);
    cntRefreshs++;
}

uint8_t VIC::nextRasterline()
{
    rasterline++;
    if (rasterline > 311) {
        rasterline = 0;
        // Implements screen wide blanking via DEN
        if (vicreg[0x11] & 0x10) {
            screenblank = false;
        } else {
            screenblank = true;
        }
    }
    if (rasterline == 0) {
        vcbase = 0;
    }
    if (rasterline == 0x30) {
        // DEN is sampled in line $30, and that alone decides whether bad lines
        // can happen for the rest of the frame. setMem() also turns them on
        // when DEN is set by a write later in this same line, as Frodo does.
        badlinesenabled = vicreg[0x11] & 0x10;
    }
    uint8_t raster8 = (rasterline >= 256) ? 0x80 : 0;
    uint8_t raster7 = (rasterline & 0xff);
    vicreg[0x12]    = raster7;
    if ((latchd012 == raster7) && ((latchd011 & 0x80) == raster8)) {
        if (vicreg[0x1a] & 1) {
            vicreg[0x19] |= 0x81;
        } else {
            vicreg[0x19] |= 0x01;
        }
    }
    // The registers as the line begins, so drawRasterline() can replay the
    // writes made during it in order.
    numEvents   = 0;
    lateEvent   = false;
    startd011   = vicreg[0x11];
    startd016   = vicreg[0x16];
    startd018   = vicreg[0x18];
    startbg[0]  = vicreg[0x21];
    startbg[1]  = vicreg[0x22];
    startbg[2]  = vicreg[0x23];
    startbg[3]  = vicreg[0x24];
    startvicmem = vicmem;
    // The CPU decides on its own when the bad line takes the bus; see
    // CPUC64::run().
    return 0;
}

bool VIC::badLineCondition() const
{
    // Frodo's FIRST_DMA_LINE and LAST_DMA_LINE (src/VIC_SC.cpp).
    return (rasterline >= 0x30) && (rasterline <= 0xf7) && ((rasterline & 7) == (vicreg[0x11] & 7)) &&
           badlinesenabled;
}

void VIC::recordWrite(uint8_t cycle, uint8_t reg, uint8_t val, uint8_t bus)
{
    // A write that leaves the register as it was changes nothing on screen,
    // and recording it would send the line down the slow path for nothing.
    // The colour registers keep only their low nibble.
    uint8_t mask = ((reg >= 0x21) && (reg <= 0x24)) ? 0x0f : 0xff;
    uint8_t last;
    int8_t  i = numEvents - 1;
    while ((i >= 0) && (events[i].reg != reg)) {
        i--;
    }
    if (i >= 0) {
        last = events[i].val;
    } else if (reg == 0x11) {
        last = startd011;
    } else if (reg == 0x16) {
        last = startd016;
    } else if (reg == 0x18) {
        last = startd018;
    } else if (reg == 0x40) {
        last = startvicmem >> 8;
    } else {
        last = startbg[reg - 0x21];
    }
    if (((last ^ val) & mask) == 0) {
        return;
    }
    if (numEvents >= MAXEVENTS) {
        // Sixty-odd display writes in one line is more than a 63 cycle line
        // can hold; keep the last slot for the newest.
        numEvents = MAXEVENTS - 1;
    }
    events[numEvents++] = {cycle, reg, val, bus};
    if (cycle >= 12) {
        lateEvent = true;
    }
}

// One raster line, drawn once the CPU has run through it.
//
// The fetch counters follow Frodo's cycle exact VIC (src/VIC_SC.cpp,
// MOS6569::EmulateCycle): VC is loaded from VCBASE in cycle 14, a bad line
// resets RC and starts the display, each of the 40 graphics fetches in cycles
// 16..55 moves VC on while the display is on, and cycle 58 either closes the
// row (RC was 7: VCBASE takes VC and the VIC goes idle) or steps RC.
//
// Most lines are drawn whole, from the registers as they ended up, which is
// right whenever nothing that shapes the display was written after cycle 11.
// A line that was written to later than that -- a mid-line colour split, FLI,
// a bad line started part way through (DMA delay, VSP), a mode change -- is
// replayed cycle by cycle from the writes CPUC64 recorded, and drawn a
// column at a time.
void IRAM_ATTR VIC::drawRasterline()
{
    uint16_t line = rasterline;
    uint8_t  d011 = vicreg[0x11];
    bool     rsel = d011 & 8;
    // The upper and lower border, Frodo's ud_border flip-flop: it closes on
    // the line after the display window and opens on its first line, but
    // only with DEN set. Switching to 24 rows after line $f7 has gone by
    // means the closing line never comes, which is how a demo opens it.
    if (line == (rsel ? 0xfb : 0xf7)) {
        verticalBorder = true;
    } else if ((line == (rsel ? 0x33 : 0x37)) && (d011 & 0x10)) {
        verticalBorder = false;
    }
    // The framebuffer holds raster lines $33..$fa, the 25 row window.
    bool    inFrame = (line >= 0x33) && (line <= 0xfa);
    bool    visible = inFrame && !verticalBorder;
    uint8_t dline   = line - 0x33;

    if (lateEvent) {
        drawLineByCycles(visible, dline);
    } else {
        bool bad = badLineCondition();
        if (bad) {
            displaystate = true;
        }
        vc = vcbase;
        if (bad) {
            rc = 0;
            fetchMatrixLine();
        }
        if (visible) {
            memset(spritedatacoll, false, sizeof(spritedatacoll));
            uint8_t d016   = vicreg[0x16];
            uint8_t deltax = d016 & 7;
            bool    bmm    = d011 & 32;  // Bitmap mode
            bool    ecm    = d011 & 64;  // Extended color mode
            bool    mcm    = d016 & 16;  // Multicolor mode
            if (!displaystate) {
                // The VIC has fallen out of the display state and is fetching
                // from $3fff instead of the screen matrix. Drawing the idle
                // picture is what stretches an FLD screen.
                drawIdleMode(vicreg[0x21], dline, deltax, ecm, bmm, mcm);
            } else if (bmm) {
                if (ecm) {
                    drawBlackLine(dline);
                } else if (mcm) {
                    drawMCBitmapMode(ram + bitmapstart, ram + screenmemstart, vicreg[0x21], dline, deltax, vc, rc);
                } else {
                    drawStdBitmapMode(ram + bitmapstart, ram + screenmemstart, dline, deltax, vc, rc);
                }
            } else {
                if ((!ecm) && (!mcm)) {
                    drawStdCharMode(ram + screenmemstart, vicreg[0x21], dline, deltax, vc, rc);
                } else if ((!ecm) && mcm) {
                    drawMCCharMode(ram + screenmemstart, vicreg[0x21], vicreg[0x22], vicreg[0x23], dline, deltax, vc,
                                   rc);
                } else if (ecm && (!mcm)) {
                    uint8_t bgColArr[] = {vicreg[0x21], vicreg[0x22], vicreg[0x23], vicreg[0x24]};
                    drawExtBGColCharMode(ram + screenmemstart, bgColArr, dline, deltax, vc, rc);
                } else {
                    // ECM and MCM together is one of the VIC's invalid modes:
                    // the chip outputs black.
                    drawBlackLine(dline);
                }
            }
        }
        // Only a line the VIC really fetched moves the video counter on. VC is
        // ten bits wide on the chip.
        if (displaystate) {
            vc = (vc + 40) & 0x3ff;
        }
        // Cycle 58.
        if (rc == 7) {
            vcbase       = vc;
            displaystate = false;
        }
        if (bad || displaystate) {
            displaystate = true;
            rc           = (rc + 1) & 7;
        }
    }

    if (inFrame && !visible) {
        drawblankline(dline);
    }
    if (visible) {
        drawSprites(line - 1);
    }

    if ((line >= 16) && (line <= 276)) {
        uint16_t bline      = line - 16;
        bordercolors[bline] = tftColorFromC64ColorArr[vicreg[0x20] & 15];
    }

    // Update SID chip state
    sid->raster_line();
}

// A byte as the VIC sees it: 14 bits into the current bank, with the
// character ROM showing through at $1000-$1fff of banks 0 and 2.
uint8_t VIC::vicRead(uint16_t bank, uint16_t addr)
{
    uint16_t a = addr & 0x3fff;
    if (((bank & 0x4000) == 0) && ((a & 0x3000) == 0x1000)) {
        return chrom[a & 0x0fff];
    }
    return ram[bank + a];
}

// The c-accesses of a whole bad line, for the fast path: the 40 screen codes
// and colours from VC on.
void VIC::fetchMatrixLine()
{
    uint16_t matrix = (vicreg[0x18] & 0xf0) << 6;
    for (uint8_t i = 0; i < 40; i++) {
        uint16_t v    = (vc + i) & 0x3ff;
        matrixLine[i] = vicRead(vicmem, matrix | v);
        colorLine[i]  = colormap[v] & 0x0f;
    }
}

// Eight pixels of one column, in any of the eight display modes, the way
// Frodo's draw_graphics() reads them (src/VIC_SC.cpp). The invalid modes draw
// black but keep their foreground for sprite collisions.
void VIC::drawColumn(uint16_t* out, bool* coll, uint8_t mode, uint8_t gfx, uint8_t ch, uint8_t col, const uint8_t* bg)
{
    const uint16_t* c = tftColorFromC64ColorArr;
    uint16_t        black = c[0];
    bool            multi;
    uint16_t        pal[4];
    switch (mode) {
        case 0:  // standard text
            pal[0] = c[bg[0] & 15];
            pal[1] = c[col & 15];
            multi  = false;
            break;
        case 1:  // multicolour text
            multi = col & 8;
            pal[0] = c[bg[0] & 15];
            if (multi) {
                pal[1] = c[bg[1] & 15];
                pal[2] = c[bg[2] & 15];
                pal[3] = c[col & 7];
            } else {
                pal[1] = c[col & 7];
            }
            break;
        case 2:  // standard bitmap
            pal[0] = c[ch & 15];
            pal[1] = c[ch >> 4];
            multi  = false;
            break;
        case 3:  // multicolour bitmap
            pal[0] = c[bg[0] & 15];
            pal[1] = c[ch >> 4];
            pal[2] = c[ch & 15];
            pal[3] = c[col & 15];
            multi  = true;
            break;
        case 4:  // extended background colour text
            pal[0] = c[bg[ch >> 6] & 15];
            pal[1] = c[col & 15];
            multi  = false;
            break;
        case 5:  // invalid: ECM with multicolour text
            multi  = col & 8;
            pal[0] = pal[1] = pal[2] = pal[3] = black;
            break;
        case 6:  // invalid: ECM with bitmap
            multi  = false;
            pal[0] = pal[1] = black;
            break;
        default:  // invalid: ECM with multicolour bitmap
            multi  = true;
            pal[0] = pal[1] = pal[2] = pal[3] = black;
            break;
    }
    if (multi) {
        for (uint8_t i = 0; i < 4; i++) {
            uint8_t pair = (gfx >> (6 - 2 * i)) & 3;
            out[2 * i] = out[2 * i + 1] = pal[pair];
            coll[2 * i] = coll[2 * i + 1] = collArr[pair];
        }
    } else {
        for (uint8_t i = 0; i < 8; i++) {
            bool on = gfx & (0x80 >> i);
            out[i]  = on ? pal[1] : pal[0];
            coll[i] = on;
        }
    }
}

// The slow path: the line replayed a cycle at a time, Frodo's EmulateCycle
// cut down to what decides the picture. The CPU side has already taken the
// bus away for the cycles the bad line needed.
void VIC::drawLineByCycles(bool visible, uint8_t dline)
{
    uint8_t  d011 = startd011;
    uint8_t  d016 = startd016;
    uint8_t  d018 = startd018;
    uint8_t  bg[4] = {startbg[0], startbg[1], startbg[2], startbg[3]};
    uint16_t bank  = startvicmem;
    uint8_t  bus   = 0x0f;
    uint8_t  ev    = 0;

    bool inDma = (rasterline >= 0x30) && (rasterline <= 0xf7);
    bool bad   = inDma && badlinesenabled && ((rasterline & 7) == (d011 & 7));
    bool baLow = false;
    uint8_t baSince = 0;
    uint8_t ml      = 0;

    uint8_t gfx[40], chr[40], col[40], mode[40], xs[40], bgs[40][4];

    for (uint8_t cyc = 1; cyc <= 63; cyc++) {
        while ((ev < numEvents) && (events[ev].cycle <= cyc)) {
            const LineEvent& e = events[ev++];
            switch (e.reg) {
                case 0x11:
                    d011 = e.val;
                    bus  = e.bus;
                    bad  = inDma && badlinesenabled && ((rasterline & 7) == (d011 & 7));
                    break;
                case 0x16:
                    d016 = e.val;
                    break;
                case 0x18:
                    d018 = e.val;
                    break;
                case 0x21:
                case 0x22:
                case 0x23:
                case 0x24:
                    bg[e.reg - 0x21] = e.val;
                    break;
                case 0x40:
                    bank = e.val << 8;
                    break;
            }
        }
        // g-access: the graphics fetch for column cyc-16. A bad line that
        // starts part way through the line puts the VIC in the display state
        // only after this cycle's fetch, so the first column it fetches is the
        // one in the cycle after the write. VICE counts 35 fetches for a write
        // in cycle 19.
        if ((cyc >= 16) && (cyc <= 55)) {
            uint8_t k = cyc - 16;
            if (displaystate) {
                uint16_t addr;
                if (d011 & 0x20) {
                    addr = ((d018 & 0x08) << 10) | ((vc & 0x3ff) << 3) | rc;
                } else {
                    addr = ((d018 & 0x0e) << 10) | (matrixLine[ml] << 3) | rc;
                }
                if (d011 & 0x40) {
                    addr &= 0xf9ff;
                }
                gfx[k] = vicRead(bank, addr);
                chr[k] = matrixLine[ml];
                col[k] = colorLine[ml];
                ml++;
                vc = (vc + 1) & 0x3ff;
            } else {
                gfx[k] = vicRead(bank, (d011 & 0x40) ? 0x39ff : 0x3fff);
                chr[k] = 0;
                col[k] = 0;
            }
        }
        if (bad) {
            displaystate = true;
        }
        // BA for the matrix fetches. The first three cycles after it drops,
        // the CPU still has the bus and the VIC reads $ff, with the colour
        // nibble of whatever the CPU is fetching.
        if (cyc == 14) {
            vc = vcbase;
            if (bad) {
                rc           = 0;
                displaystate = true;
                if (!baLow) {
                    baLow   = true;
                    baSince = cyc;
                }
            }
        } else if ((cyc >= 12) && (cyc <= 54)) {
            if (bad) {
                if (!baLow) {
                    baLow   = true;
                    baSince = cyc;
                }
            } else {
                baLow = false;
            }
        } else if (cyc == 11) {
            baLow = false;
        }
        if (cyc == 15) {
            ml = 0;
        }
        // c-access.
        if ((cyc >= 15) && (cyc <= 54) && baLow && (ml < 40)) {
            if (cyc - baSince < 3) {
                matrixLine[ml] = 0xff;
                colorLine[ml]  = bus & 0x0f;
            } else {
                uint16_t v     = vc & 0x3ff;
                matrixLine[ml] = vicRead(bank, ((d018 & 0xf0) << 6) | v);
                colorLine[ml]  = colormap[v] & 0x0f;
            }
        }
        // The column fetched in cycle n is drawn in cycle n+1, with the mode,
        // colours and fine scroll of that cycle.
        if ((cyc >= 17) && (cyc <= 56)) {
            uint8_t k = cyc - 17;
            mode[k]   = ((d011 & 0x60) | (d016 & 0x10)) >> 4;
            xs[k]     = d016 & 7;
            bgs[k][0] = bg[0];
            bgs[k][1] = bg[1];
            bgs[k][2] = bg[2];
            bgs[k][3] = bg[3];
        }
        if (cyc == 58) {
            if (rc == 7) {
                vcbase       = vc;
                displaystate = false;
            }
            if (bad || displaystate) {
                displaystate = true;
                rc           = (rc + 1) & 7;
            }
        }
    }

    if (!visible) {
        return;
    }
    memset(spritedatacoll, false, sizeof(spritedatacoll));
    uint16_t* row = bitmap + dline * 320;
    uint16_t  bg0 = tftColorFromC64ColorArr[bgs[0][0] & 15];
    for (uint16_t i = 0; i < 320; i++) {
        row[i] = bg0;
    }
    uint16_t px[8];
    bool     cl[8];
    for (uint8_t k = 0; k < 40; k++) {
        drawColumn(px, cl, mode[k], gfx[k], chr[k], col[k], bgs[k]);
        uint16_t x = k * 8 + xs[k];
        for (uint8_t i = 0; (i < 8) && (x + i < 320); i++) {
            row[x + i]            = px[i];
            spritedatacoll[x + i] = cl[i];
        }
    }
    shiftDy(dline);
    drawOnly38ColsFrame(dline * 320);
    drawOnly38ColsFrame(dline * 320 + 312);
}
