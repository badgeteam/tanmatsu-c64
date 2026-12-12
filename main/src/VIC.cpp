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
#include <algorithm>
#include <cstdint>
#include <cstring>
#include "DisplayDriver.hpp"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "sid/sid.hpp"

// A sprite's own DMA halts it for HALT_PIXELS pixels, of which it shows the
// pixel it held for the first HALT_SHOWN: see spriteHaltPixel().
static const int16_t HALT_PIXELS        = 12;
static const int16_t HALT_SHOWN         = 7;
// X $164, where the VIC takes the sprite display bits: see displayNext().
static const int16_t DISPLAY_CHECK_BEAM = 456;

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
    frame  = nullptr;
    bitmap = nullptr;
}

void VIC::drawByteStdData(uint8_t data, uint32_t& idx, uint16_t& xp, uint16_t col, uint16_t bgcol, uint8_t dx)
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

void VIC::drawByteMCData(uint8_t data, uint32_t& idx, uint16_t& xp, uint16_t* tftColArr, bool* collArr, uint8_t dx)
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
    // An odd XSCROLL cuts the last pair in half: its first pixel still shows.
    if ((8 - dx) & 1) {
        uint8_t bitpair      = (data >> bitshift) & 0x03;
        bitmap[idx++]        = tftColArr[bitpair];
        spritedatacoll[xp++] = collArr[bitpair];
    }
}

// The fine scroll: the first dx pixels of the line are background. The
// drawers that call this start their foreground mask index (xp) at dx too, so
// that sprite priority and $d01f see the graphics where they are drawn.
void VIC::shiftDx(uint8_t dx, uint16_t bgcol, uint32_t& idx)
{
    for (uint8_t i = 0; i < dx; i++) {
        bitmap[idx++] = bgcol;
    }
}

void VIC::sideBorder(bool csel17, bool csel18, bool csel56, bool csel57)
{
    hBorderLeft  = false;
    hBorderWhole = false;
    sideLeft     = hBorderFF;
    if (!verticalBorder) {
        if (csel17) {
            hBorderFF = false;
        } else if (!csel18) {
            hBorderLeft = hBorderFF;
            hBorderFF   = false;
        } else {
            // 38 columns in cycle 17 and 40 in 18: neither edge clears it,
            // and the border stays on for the whole line.
            hBorderLeft  = hBorderFF;
            hBorderWhole = hBorderFF;
        }
    }
    hBorderRight = !csel56;
    if (!csel56 || csel57) {
        hBorderFF = true;
    }
    sideRight = hBorderFF;
}

// With 38 columns the border reaches X $1f on the left and starts at X $14f
// on the right: the window's first seven pixels and its last nine.
void VIC::drawOnly38ColsFrame(uint32_t tmpidx)
{
    uint16_t x    = tmpidx % ROW;
    bool     left = x < 160;
    if (left ? hBorderLeft : hBorderRight) {
        uint16_t framecol = tftColorFromC64ColorArr[vicreg[0x20] & 15];
        uint8_t  n        = left ? 7 : 9;
        if (!left) {
            tmpidx--;
            x--;
        }
        for (uint8_t xp = 0; xp < n; xp++) {
            bitmap[tmpidx++] = borderVaries ? borderPix[WIN_X + x + xp] : framecol;
        }
    }
}

// The border at each end of a 38 column line, given the window's row: the
// first seven pixels and the last nine.
void VIC::edges38(uint16_t* row)
{
    uint16_t framecol = tftColorFromC64ColorArr[vicreg[0x20] & 15];
    if (hBorderLeft) {
        for (uint8_t i = 0; i < 7; i++) {
            row[i] = borderVaries ? borderPix[WIN_X + i] : framecol;
        }
    }
    if (hBorderRight) {
        for (uint16_t i = 311; i < 320; i++) {
            row[i] = borderVaries ? borderPix[WIN_X + i] : framecol;
        }
    }
}

void VIC::drawStdCharModeInt(uint8_t* screenMap, uint16_t bgcol, uint8_t row, uint8_t dx, uint16_t& xp, uint16_t idxmap,
                             uint32_t& idx)
{
    uint16_t col      = tftColorFromC64ColorArr[colorLine[idxmap] & 15];
    uint8_t  ch       = screenMap[idxmap];
    uint16_t idxch    = ch << 3;
    uint8_t  chardata = charset[idxch + row];
    drawByteStdData(chardata, idx, xp, col, bgcol, dx);
}

void VIC::drawStdCharMode(uint8_t* screenMap, uint8_t bgColor, uint8_t line, uint8_t dx, uint8_t rcline)
{
    uint16_t bgcol = tftColorFromC64ColorArr[bgColor & 15];
    uint32_t lowval     = 0;
    uint32_t highval    = 200 * ROW;
    int32_t idx2 = line * ROW;
    if ((idx2 >= lowval) && (idx2 < highval)) {
        uint32_t idx = (uint32_t)idx2;
        shiftDx(dx, bgcol, idx);
        uint8_t  row    = rcline;
        uint16_t idxmap = 0;
        uint16_t xp     = dx;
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
                            uint16_t& xp, uint16_t idxmap, uint32_t& idx)
{
    uint8_t  colc64   = colorLine[idxmap] & 15;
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
                         uint8_t dx, uint8_t rcline)
{
    uint16_t bgcol = tftColorFromC64ColorArr[bgColor & 15];
    uint32_t lowval     = 0;
    uint32_t highval    = 200 * ROW;
    int32_t idx2 = line * ROW;
    if ((idx2 >= lowval) && (idx2 < highval)) {
        uint32_t idx = (uint32_t)idx2;
        shiftDx(dx, bgcol, idx);
        uint16_t tftColArr[4];
        tftColArr[0]    = bgcol;
        tftColArr[1]    = tftColorFromC64ColorArr[color1 & 15];
        tftColArr[2]    = tftColorFromC64ColorArr[color2 & 15];
        uint8_t  row    = rcline;
        uint16_t idxmap = 0;
        uint16_t xp     = dx;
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
                                  uint16_t idxmap, uint32_t& idx)
{
    uint16_t col      = tftColorFromC64ColorArr[colorLine[idxmap] & 15];
    uint8_t  ch       = screenMap[idxmap];
    uint8_t  ch6bits  = ch & 0x3f;
    uint16_t bgcol    = tftColorFromC64ColorArr[bgColArr[ch >> 6] & 15];
    uint16_t idxch    = ch6bits << 3;
    uint8_t  chardata = charset[idxch + row];
    drawByteStdData(chardata, idx, xp, col, bgcol, dx);
}

void VIC::drawExtBGColCharMode(uint8_t* screenMap, uint8_t* bgColArr, uint8_t line, uint8_t dx, uint8_t rcline)
{
    uint8_t bgcol0 = tftColorFromC64ColorArr[bgColArr[0]];
    uint32_t lowval     = 0;
    uint32_t highval    = 200 * ROW;
    int32_t idx2 = line * ROW;
    if ((idx2 >= lowval) && (idx2 < highval)) {
        uint32_t idx = (uint32_t)idx2;
        shiftDx(dx, bgcol0, idx);
        uint8_t  row    = rcline;
        uint16_t idxmap = 0;
        uint16_t xp     = dx;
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
                              uint16_t mcidx, uint8_t row, uint8_t dx, uint16_t& xp, uint32_t& idx)
{
    uint8_t color1 = colorMap1[cidx];
    uint8_t color2 = colorLine[cidx];
    tftColArr[1]   = tftColorFromC64ColorArr[(color1 >> 4) & 0x0f];
    tftColArr[2]   = tftColorFromC64ColorArr[color1 & 0x0f];
    tftColArr[3]   = tftColorFromC64ColorArr[color2 & 0x0f];
    // VC times eight plus RC, thirteen bits: VC past 1023 wraps to the start.
    uint8_t data   = multicolorBitmap[(mcidx + row) & 0x1fff];
    drawByteMCData(data, idx, xp, tftColArr, collArr, dx);
}

void VIC::drawMCBitmapMode(uint8_t* multicolorBitmap, uint8_t* colorMap1, uint8_t backgroundColor, uint8_t line,
                           uint8_t dx, uint16_t vcline, uint8_t rcline)
{
    uint16_t tftColArr[4];
    tftColArr[0] = tftColorFromC64ColorArr[backgroundColor & 0x0f];
    uint32_t lowval     = 0;
    uint32_t highval    = 200 * ROW;
    int32_t idx2 = line * ROW;
    if ((idx2 >= lowval) && (idx2 < highval)) {
        uint32_t idx = (uint32_t)idx2;
        shiftDx(dx, tftColArr[0], idx);
        uint8_t  row   = rcline;
        uint16_t cidx  = 0;
        uint16_t mcidx = vcline << 3;
        uint16_t xp    = dx;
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
                               uint8_t dx, uint16_t& xp, uint32_t& idx)
{
    uint8_t  color   = colorMap[colidx++];
    uint8_t  colorfg = (color & 0xf0) >> 4;
    uint8_t  colorbg = color & 0x0f;
    uint16_t col     = tftColorFromC64ColorArr[colorfg];
    uint16_t bgcol   = tftColorFromC64ColorArr[colorbg];
    // VC times eight plus RC, thirteen bits: VC past 1023 wraps to the start.
    uint8_t  data    = hiresBitmap[(hiidx + row) & 0x1fff];
    drawByteStdData(data, idx, xp, col, bgcol, dx);
}

void VIC::drawStdBitmapMode(uint8_t* hiresBitmap, uint8_t* colorMap, uint8_t line, uint8_t dx, uint16_t vcline,
                            uint8_t rcline)
{
    // TODO: background color is specific for each "tile"
    uint32_t lowval     = 0;
    uint32_t highval    = 200 * ROW;
    int32_t idx2 = line * ROW;
    if ((idx2 >= lowval) && (idx2 < highval)) {
        uint32_t idx = (uint32_t)idx2;
        shiftDx(dx, 0, idx);
        uint8_t  row    = rcline;
        uint16_t colidx = 0;
        uint16_t hiidx  = vcline << 3;
        uint16_t xp     = dx;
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
    uint32_t idx      = static_cast<uint32_t>(line) * ROW;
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
    uint32_t lowval     = 0;
    uint32_t highval    = 200 * ROW;
    int32_t idx2 = line * ROW;
    if ((idx2 < lowval) || (idx2 >= highval)) {
        return;
    }
    uint32_t idx = (uint32_t)idx2;
    shiftDx(dx, bgcol, idx);
    uint16_t xp = dx;
    if (stdidle) {
        uint8_t  data = vicRead(vicmem, ecm ? 0x39ff : 0x3fff);
        uint16_t col  = tftColorFromC64ColorArr[0];
        drawByteStdData(data, idx, xp, col, bgcol, 0);
        drawOnly38ColsFrame(idx - 8 - dx);
        for (uint8_t x = 1; x < 39; x++) {
            drawByteStdData(data, idx, xp, col, bgcol, 0);
        }
        drawByteStdData(data, idx, xp, col, bgcol, dx);
    } else {
        uint8_t  data = vicRead(vicmem, 0x3fff);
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

// One raster line of one sprite: 24 pixels, or 48 with X expansion, from the
// three bytes the sequencer fetched. In multicolour a pair of bits picks the
// colour: 01 is $d025, 10 the sprite's own, 11 $d026. Clipped to the frame;
// collisions are counted for every pixel drawn.
void VIC::drawSpriteLine(uint8_t bitnr, int16_t xpos, uint16_t* row, const uint8_t* data, bool multicolour,
                         bool wide, bool behind, uint8_t color, uint8_t color01, uint8_t color11, int16_t at, int16_t halt)
{
    uint32_t bits = (data[0] << 16) | (data[1] << 8) | data[2];
    if (bits == 0) {
        return;
    }
    uint16_t colors[4] = {0, tftColorFromC64ColorArr[color01], tftColorFromC64ColorArr[color],
                          tftColorFromC64ColorArr[color11]};
    if (row == nullptr) {
        drawSpriteRuns<false, false>(bitnr, xpos, row, bits, multicolour, wide, colors, at, halt);
    } else if (behind) {
        drawSpriteRuns<true, true>(bitnr, xpos, row, bits, multicolour, wide, colors, at, halt);
    } else {
        drawSpriteRuns<true, false>(bitnr, xpos, row, bits, multicolour, wide, colors, at, halt);
    }
}

// drawSpriteLine() for a sprite that is drawn (ROW) or only collides, in
// front of the graphics or BEHIND them. The pixels go by runs of one colour,
// left to right, and the transparent ones in between are skipped: they
// neither show nor collide.
template <bool ROW, bool BEHIND>
void VIC::drawSpriteRuns(uint8_t bitnr, int16_t xpos, uint16_t* row, uint32_t bits, bool multicolour, bool wide,
                         const uint16_t* colors, int16_t at, int16_t halt)
{
    int width = wide ? 48 : 24;
    // From pixel `halt` on, the sprite's own DMA holds the pixel before it
    // for a while, and then ends the sprite: spriteHaltPixel().
    int end = (halt < width) ? halt : width;
    // Pixels lo to hi - 1 are in the frame. Outside it the sprite collides
    // with the other sprites only.
    int lo = -(int)WIN_X - xpos;
    if (lo < 0) {
        lo = 0;
    }
    int             hi  = 320 + (int)WIN_X - xpos;
    uint8_t*        ss  = spritespritecoll + at;
    const bool*     sd  = spritedatacoll + xpos;
    uint16_t*       out = ROW ? row + xpos : nullptr;
    const uint16_t* gfx = (BEHIND && (gfxRow != nullptr)) ? gfxRow + xpos : nullptr;
    // Whether every pixel the sprite can reach counts its collisions. It
    // nearly always does: only a read of $d01e or $d01f during the line
    // leaves part of it out. Then a run's collisions can be gathered and
    // counted once, which comes to the same.
    int  reach = std::max(width, (int)halt + HALT_SHOWN);
    bool whole = (at >= sdFrom) && (at >= ssFrom) && (at + reach <= sdTo) && (at + reach <= ssTo);
    // Pixel p in the frame, with the graphics' foreground under it or not.
    auto plot = [&](int p, bool data, uint16_t col) __attribute__((always_inline)) {
        if (ROW) {
            if (!(BEHIND && data)) {
                out[p] = col;
            } else if (gfx != nullptr) {
                out[p] = gfx[p];  // in front of any higher sprite as well
            }
        }
    };
    // Pixels p0 to p1 - 1, all of colour col.
    auto span = [&](int p0, int p1, uint16_t col) __attribute__((always_inline)) {
        int f0 = std::min(std::max(p0, lo), p1);
        int f1 = std::max(std::min(p1, hi), f0);
        int p  = p0;
        for (; p < f0; p++) {
            uint8_t sprcoll = ss[p];
            if (sprcoll != 0) {
                collideSS(sprcoll | bitnr, at + p);  // sprite - sprite collision
            }
            ss[p] = sprcoll | bitnr;
        }
        if (whole) {
            uint8_t dataAny = 0;
            uint8_t sprAny  = 0;
            // Up to the first pixel another sprite has drawn on...
            for (; p < f1; p++) {
                uint8_t data    = sd[p];
                uint8_t sprcoll = ss[p];
                if (sprcoll != 0) {
                    break;
                }
                dataAny |= data;
                ss[p] = bitnr;
                plot(p, data, col);
            }
            int first = p;
            // ...and the rest.
            for (; p < f1; p++) {
                uint8_t data    = sd[p];
                uint8_t sprcoll = ss[p];
                dataAny |= data;
                sprAny |= sprcoll;
                ss[p] = sprcoll | bitnr;
                plot(p, data, col);
            }
            if (dataAny) {
                collideSD(bitnr, at + f0);  // sprite - data collision
            }
            if (sprAny) {
                collideSS(sprAny | bitnr, at + first);
            }
        } else {
            for (; p < f1; p++) {
                bool data = sd[p];
                if (data) {
                    collideSD(bitnr, at + p);
                }
                uint8_t sprcoll = ss[p];
                if (sprcoll != 0) {
                    collideSS(sprcoll | bitnr, at + p);
                }
                ss[p] = sprcoll | bitnr;
                plot(p, data, col);
            }
        }
        for (; p < p1; p++) {
            uint8_t sprcoll = ss[p];
            if (sprcoll != 0) {
                collideSS(sprcoll | bitnr, at + p);
            }
            ss[p] = sprcoll | bitnr;
        }
    };
    int shift = wide ? 1 : 0;
    // A multicolour sprite wholly in the frame and not cut short by its DMA,
    // the usual case, goes a pair of bits at a time instead: its runs are
    // short, and finding where each ends costs more than drawing it. In the
    // whole case collideSD() only gathers the bits and collideSS() the bits
    // and the first position, so they are counted once at the end. Hires
    // sprites keep the runs, which are long in them.
    if (multicolour && whole && (halt >= width) && (lo == 0) && (hi >= width)) {
        uint8_t  dataAny = 0;
        uint8_t  sprAny  = 0;
        int      first   = 0;
        int      n       = 2 << shift;  // screen pixels a pair covers
        uint32_t u       = bits << 8;
        for (int p = 0; u != 0;) {
            if ((u >> 24) == 0) {
                // Eight transparent pixels.
                u <<= 8;
                p += 4 * n;
                continue;
            }
            uint32_t c = u >> 30;
            u <<= 2;
            if (c == 0) {
                p += n;
                continue;
            }
            uint16_t col = colors[c];
            for (int q = p + n; p < q; p++) {
                uint8_t data    = sd[p];
                uint8_t sprcoll = ss[p];
                dataAny |= data;
                if ((sprcoll != 0) && (sprAny == 0)) {
                    first = p;
                }
                sprAny |= sprcoll;
                ss[p] = sprcoll | bitnr;
                plot(p, data, col);
            }
        }
        if (dataAny) {
            collideSD(bitnr, at);  // sprite - data collision
        }
        if (sprAny) {
            collideSS(sprAny | bitnr, at + first);
        }
        return;
    }
    // The sprite's pixels from the left, the first at bit 31, a bit or a pair
    // of bits at a time. Shifted along rather than counted with
    // __builtin_clz(), which the P4's core has no instruction for.
    uint32_t u    = bits << 8;
    int      s    = 0;  // the sprite pixel at bit 31
    int      step = multicolour ? 2 : 1;
    int      top  = 32 - step;
    int      up   = multicolour ? 0 : 1;  // a hires pixel is colour 2
    bool     tail = halt < width;
    // One run of a colour after the other, and then the pixel the DMA holds.
    for (;;) {
        uint32_t c = 0;
        while (u != 0) {
            if ((u >> 24) == 0) {
                // Eight transparent pixels.
                u <<= 8;
                s += 8;
                continue;
            }
            c = (u >> top) << up;
            if (c != 0) {
                break;
            }
            u <<= step;
            s += step;
        }
        int p0, p1;
        if ((c != 0) && ((s << shift) < end)) {
            int n = step;
            u <<= step;
            while ((u != 0) && (((u >> top) << up) == c)) {
                n += step;
                u <<= step;
            }
            p0 = s << shift;
            p1 = std::min((s + n) << shift, end);
            s += n;
        } else if (tail) {
            tail  = false;
            u     = 0;
            int q = (halt - 1) >> shift;
            c     = multicolour ? ((bits >> (22 - (q & ~1))) & 3) : (((bits >> (23 - q)) & 1) << 1);
            if (c == 0) {
                break;
            }
            p0 = halt;
            p1 = halt + HALT_SHOWN;
        } else {
            break;
        }
        span(p0, p1, colors[c]);
    }
}

uint8_t VIC::spriteFetchTail() const
{
    if (fetchTailValid) {
        return fetchTail;
    }
    uint8_t dma = spDma;
    uint8_t i = 0;
    for (uint8_t b = spDma & spAdv; b != 0; b >>= 1, i++) {
        // Cycle 16 ends the DMA of a sprite whose last row has gone by.
        if ((b & 1) && ((mc[i] & 0x3f) == 63)) {
            dma &= ~(1 << i);
        }
    }
    // Cycles 55 and 56 start one whose Y is this line.
    uint8_t late;
    fetchTail      = dma | dmaStarts(late);
    fetchTailValid = true;
    return fetchTail;
}

// The enabled sprites among `enable` whose Y, at y0[0], y0[stride] and so
// on, is y.
static inline uint8_t yMatches(uint8_t enable, const uint8_t* y0, uint8_t stride, uint8_t y)
{
    uint8_t mask = 0;
    uint8_t nr   = 0;
    for (uint8_t b = enable; b != 0; b >>= 1, nr++) {
        if ((b & 1) && (y0[nr * stride] == y)) {
            mask |= 1 << nr;
        }
    }
    return mask;
}

// The sprites whose DMA the check in cycle 55 or the one in 56 starts in
// line y, each with the registers it saw. Those only cycle 56's check starts
// go in lateOnly as well.
uint8_t VIC::dmaStartMask(uint8_t y, uint8_t& lateOnly) const
{
    if (!dmaCheckKept55) {
        // Nothing written since cycle 55: both checks see the registers.
        lateOnly = 0;
        return yMatches(vicreg[0x15], vicreg + 1, 2, y);
    }
    uint8_t at55 = yMatches(dmaCheckEnable55, dmaCheckY55, 1, y);
    uint8_t at56 = dmaCheckKept ? yMatches(dmaCheckEnable, dmaCheckY, 1, y)
                                : yMatches(vicreg[0x15], vicreg + 1, 2, y);
    lateOnly     = at56 & ~at55;
    return at55 | at56;
}

// dmaStartMask() for this line, kept until a write or the next line
// changes what it depends on.
uint8_t VIC::dmaStarts(uint8_t& lateOnly) const
{
    if (!dmaStartValid) {
        dmaStart      = dmaStartMask(rasterline & 0xff, dmaLate);
        dmaStartValid = true;
    }
    lateOnly = dmaLate;
    return dmaStart;
}

uint8_t VIC::spriteFetchTailNext() const
{
    uint8_t tail = spriteFetchTail();
    // Started in this line: the next one shows its first row.
    uint8_t next = tail & ~spDma;
    uint8_t i = 0;
    for (uint8_t b = tail & spDma; b != 0; b >>= 1, i++) {
        if (!(b & 1)) {
            continue;
        }
        uint8_t m = 1 << i;
        // As advanceSprites(): MCBASE moves on in cycle 16 if the flip-flop
        // is set, the flip-flop turns over in cycle 55 for a Y expanded
        // sprite, and the next line's cycle 16 ends the DMA at 63.
        uint8_t base = (spAdv & m) ? (mc[i] & 0x3f) : mcbase[i];
        bool    adv  = (vicreg[0x17] & m) ? !(spAdv & m) : ((spAdv & m) != 0);
        if (!(adv && (((base + 3) & 0x3f) == 63))) {
            next |= m;
        }
    }
    uint8_t y = (rasterline + 1) & 0xff;
    return next | yMatches(vicreg[0x15], vicreg + 1, 2, y);
}

void VIC::recordSpriteYExpand(uint8_t cycle, uint8_t val)
{
    if (numSpEvents >= MAXSPEVENTS) {
        numSpEvents = MAXSPEVENTS - 1;
    }
    spEvents[numSpEvents++] = {cycle, val};
}

// One raster line of the sprite sequencer, run once the line is over: the
// $d017 writes made during it in order, MCBASE in cycle 16, the DMA check and
// the flip-flop in cycles 55 and 56, MC and the display in cycle 58, and then
// the fetches of the data the next line shows.
void VIC::advanceSprites()
{
    memcpy(spDataBefore, spData, sizeof(spData));
    uint8_t mye = startd017;
    uint8_t ev  = 0;
    auto    applyUntil = [&](uint8_t cycle) {
        while ((ev < numSpEvents) && (spEvents[ev].cycle <= cycle)) {
            mye = spEvents[ev].val;
            for (uint8_t i = 0; i < 8; i++) {
                uint8_t m = 1 << i;
                if (!(mye & m) && !(spAdv & m)) {
                    spAdv |= m;
                    // Clearing the bit in the cycle before MCBASE is updated
                    // mixes MC and MCBASE: sprite crunch.
                    if (spEvents[ev].cycle - 1 == 15) {
                        mc[i] = (mcbase[i] & mc[i] & 0x2a) | ((mcbase[i] | mc[i]) & 0x15);
                    }
                }
            }
            ev++;
        }
    };

    applyUntil(16);
    uint8_t i = 0;
    for (uint8_t b = spAdv; b != 0; b >>= 1, i++) {
        if (b & 1) {
            mcbase[i] = mc[i] & 0x3f;
            if (mcbase[i] == 0x3f) {
                spDma &= ~(1 << i);
            }
        }
    }

    applyUntil(56);
    uint8_t me = vicreg[0x15];
    uint8_t y  = rasterline & 0xff;
    uint8_t late;
    // Those whose DMA starts, with MCBASE cleared and the flip-flop set.
    uint8_t starts = dmaStarts(late) & ~spDma;
    i = 0;
    for (uint8_t b = starts; b != 0; b >>= 1, i++) {
        if (b & 1) {
            mcbase[i] = 0;
        }
    }
    spDma |= starts;
    spAdv |= starts;
    lateStart = late & starts;
    spAdv ^= spDma & mye;

    applyUntil(63);
    // A write that lands after cycle 63 belongs to the next line, and is
    // carried into it at its start.
    d017AtEnd = mye;
    memcpy(mc, mcbase, sizeof(mc));
    spDisp &= spDma;
    const uint8_t* ptrs = ram + screenmemstart + 0x3f8;
    if (__builtin_expect(ultimaxRom != nullptr, 0) && ((screenmemstart & 0x3000) == 0x3000)) {
        ptrs = ultimaxRom + (screenmemstart & 0x0c00) + 0x3f8;
    }
    i = 0;
    for (uint8_t b = spDma; b != 0; b >>= 1, i++) {
        if (!(b & 1)) {
            continue;
        }
        uint8_t m = 1 << i;
        if ((me & m) && (vicreg[0x01 + i * 2] == y)) {
            spDisp |= m;
        }
        // The three bytes are in the same 64 byte block, so vicRead() for
        // the first says where all three are.
        uint16_t       ptr = ptrs[i] << 6;
        const uint8_t* blk = (((vicmem & 0x4000) == 0) && ((ptr & 0x3000) == 0x1000)) ? chrom + (ptr & 0x0fc0)
                                                                                      : ram + vicmem + ptr;
        if (__builtin_expect(ultimaxRom != nullptr, 0)) {
            blk = ((ptr & 0x3000) == 0x3000) ? ultimaxRom + (ptr & 0x0fc0) : ram + vicmem + ptr;
        }
        uint8_t        n   = mc[i];
        spData[i][0]       = blk[n];
        spData[i][1]       = blk[(n + 1) & 0x3f];
        spData[i][2]       = blk[(n + 2) & 0x3f];
        mc[i]              = (n + 3) & 0x3f;
    }
    // Started by cycle 56's check alone, sprite 0 pulls BA only two cycles
    // before its first data fetch in cycle 58, while the CPU still has the
    // bus: the VIC reads $ff (VICE's spriteenable2).
    if (lateStart & 1) {
        spData[0][0] = 0xff;
    }
    // The DMA and the counters have moved on.
    fetchTailValid = false;
}

void VIC::recordSpriteReg(uint8_t cycle, uint8_t reg, uint8_t val)
{
    // A colour written with the value it has still shows the 8565's grey dot.
    if ((vicreg[reg] == val) && !(newVic && (reg >= 0x25))) {
        return;
    }
    if (numSpRegWrites == 0) {
        memcpy(startSpRegs, vicreg, sizeof(startSpRegs));
    }
    if (numSpRegWrites >= MAXSPREGWRITES) {
        numSpRegWrites = MAXSPREGWRITES - 1;
    }
    spRegWrites[numSpRegWrites++] = {cycle, reg, val};
}

// Where the beam is, in pixels from the start of cycle 1 (X $194), when it
// reaches sprite X x. The line wraps at $1f8.
static inline int16_t xBeam(uint16_t x)
{
    return (x + 0x1f8 - 0x194) % 0x1f8;
}

// From where in the line the VIC compares a sprite X written to take effect
// in `cycle`: the CPU writes in the second half of the cycle before. VICE's
// spritex testsuite pins it to the pixel: a sprite at X 95 moved in its
// cycle shows at 95, one at 96 shows at its new X.
int16_t VIC::writeBeam(uint8_t cycle)
{
    return 8 * (cycle - 1) - 4;
}

// Where in the line sprite nr starts, from beam position `from` on, given
// the writes made to its X during the line, or -1 if it does not. The VIC compares X with the beam at every
// pixel, with whatever X holds then: moved ahead of the beam, the sprite
// starts at its new X; moved after the beam passed its old X, it started
// there already. $1f8 and up never match.
int16_t VIC::spriteTrigger(uint8_t nr, int16_t from)
{
    uint8_t        m    = 1 << nr;
    const uint8_t* regs = numSpRegWrites ? startSpRegs : vicreg;
    uint16_t       x    = regs[nr * 2] | ((regs[0x10] & m) ? 0x100 : 0);
    for (uint8_t i = 0; i <= numSpRegWrites; i++) {
        int16_t to = 0x1f8;
        if (i < numSpRegWrites) {
            const SpriteRegWrite& w = spRegWrites[i];
            if ((w.reg != nr * 2) && (w.reg != 0x10)) {
                continue;
            }
            to = writeBeam(w.cycle);
        }
        if (x < 0x1f8) {
            int16_t b = xBeam(x);
            if ((b >= from) && (b < to)) {
                return b;
            }
        }
        if (i < numSpRegWrites) {
            const SpriteRegWrite& w = spRegWrites[i];
            if (w.reg == 0x10) {
                x = (x & 0xff) | ((w.val & m) ? 0x100 : 0);
            } else {
                x = (x & 0x100) | w.val;
            }
            if (to > from) {
                from = to;
            }
            if (from >= 0x1f8) {
                break;
            }
        }
    }
    return -1;
}

// From where in the line sprite nr shows what its DMA fetched in this line,
// rather than in the line before: sprites 0 to 2 fetch in cycles 58 to 63,
// before the beam leaves the line, the others in the next line. VICE's
// spritex testsuite puts the first pixel sprite 0 can show again at X 367.
static int16_t freshBeam(uint8_t nr)
{
    return (nr < 3) ? 467 + 16 * nr : 0x1f8;
}

// From where in the line the VIC uses a priority, multicolour or expansion
// bit written to take effect in `cycle`. VICE reads them at pixel 6 of a
// cycle's eight, two before it latches a new X.
static int16_t attrBeam(uint8_t cycle)
{
    return 8 * cycle - 14;
}

// The colour register `reg` as it shows at window pixels 8g to 8g+7, which
// take the value of cycle cyc = 18 + g, as with the background. All but the
// first: written in that very cycle it keeps the old colour on the 6569 and
// is light grey on the 8565 (VICE, draw_colors_6569() and draw_colors_8565()).
// Worked out once per cycle into `cache`, as the screen colours of the first
// pixel and of the other seven.
void VIC::spriteColourAt(uint8_t reg, uint8_t cyc, SpriteColour& cache) const
{
    uint8_t val    = startSpRegs[reg];
    uint8_t before = val;
    bool    wrote  = false;
    for (uint8_t i = 0; i < numSpRegWrites; i++) {
        const SpriteRegWrite& w = spRegWrites[i];
        if ((w.reg != reg) || (w.cycle > cyc)) {
            continue;
        }
        if (w.cycle == cyc) {
            wrote = true;
        } else {
            before = w.val;
        }
        val = w.val;
    }
    cache.cyc   = cyc;
    cache.rest  = tftColorFromC64ColorArr[val & 0x0f];
    cache.first = wrote ? tftColorFromC64ColorArr[newVic ? 0x0f : (before & 0x0f)] : cache.rest;
}

// A sprite whose priority, multicolour, expansion or colour registers are
// written while it is being drawn, pixel by pixel the way VICE's
// draw_sprites() does it (vicii-draw-cycle.c): a shift register, moved on
// every pixel or every other one by the expansion flip-flop, and a
// multicolour flip-flop that latches a pair every other shift. Switching
// multicolour or expansion in the middle of a sprite shows in how those two
// flip-flops stand at that moment.
void VIC::drawSpriteSplit(uint8_t nr, int16_t at, uint16_t* row, const uint8_t* data)
{
    uint8_t m    = 1 << nr;
    uint8_t pri  = startSpRegs[0x1b];
    uint8_t mcb  = startSpRegs[0x1c];
    uint8_t exp  = startSpRegs[0x1d];
    uint8_t next = 0;
    // Writes that took effect before the sprite started leave nothing but
    // the bits: the trigger sets both flip-flops.
    for (; next < numSpRegWrites; next++) {
        const SpriteRegWrite& w = spRegWrites[next];
        if (attrBeam(w.cycle) > at) {
            break;
        }
        if (w.reg == 0x1b) {
            pri = w.val;
        } else if (w.reg == 0x1c) {
            mcb = w.val;
        } else if (w.reg == 0x1d) {
            exp = w.val;
        }
    }
    uint32_t sbuf    = (data[0] << 16) | (data[1] << 8) | data[2];
    uint8_t  pixel   = 0;
    bool     expFlop = true;
    bool     mcFlop  = true;
    int16_t  x0      = (at + 0x194) % 0x1f8 - 24;
    if (x0 > 400) {
        x0 -= 504;
    }
    int16_t halt = spriteHaltPixel(nr, at);
    // Where the next write takes effect, so that the pixels in between need
    // only the one compare.
    int16_t nextAt = (next < numSpRegWrites) ? attrBeam(spRegWrites[next].cycle) : INT16_MAX;
    // The three colours a pixel can take, each kept for the cycle it is in.
    SpriteColour colours[4];
    for (int16_t p = 0; ((sbuf != 0) || (pixel != 0)) && (p < halt + HALT_SHOWN); p++) {
        int16_t b = at + p;
        while (nextAt <= b) {
            const SpriteRegWrite& w = spRegWrites[next];
            if (w.reg == 0x1b) {
                pri = w.val;
            } else if (w.reg == 0x1d) {
                exp = w.val;
            } else if (w.reg == 0x1c) {
                bool toggled = (mcb ^ w.val) & m;
                if (toggled) {
                    if (!newVic) {
                        mcFlop = false;
                    } else if (!expFlop) {
                        mcFlop = !mcFlop;
                        if (!(w.val & m)) {
                            mcFlop = true;
                        }
                    }
                }
                mcb = w.val;
            }
            next++;
            nextAt = (next < numSpRegWrites) ? attrBeam(spRegWrites[next].cycle) : INT16_MAX;
        }
        if (p >= halt) {
            // Held by the sprite's own DMA: no shift, the same pixel.
        } else if (expFlop) {
            if (mcb & m) {
                if (mcFlop) {
                    pixel = (sbuf >> 22) & 3;
                }
                mcFlop = !mcFlop;
            } else if (mcFlop || !newVic) {
                pixel = ((sbuf >> 23) & 1) << 1;
            } else {
                mcFlop = true;
            }
            sbuf = (sbuf << 1) & 0xffffff;
        }
        if (p < halt) {
            expFlop = (exp & m) ? !expFlop : true;
        }
        int16_t x = x0 + p;
        if (pixel == 0) {
            continue;
        }
        bool inFrame = (x >= -(int16_t)WIN_X) && (x < 320 + (int16_t)WIN_X);
        if (inFrame && spritedatacoll[x]) {
            collideSD(m, b);
        }
        uint8_t sprcoll = spritespritecoll[b];
        if (sprcoll != 0) {
            collideSS(sprcoll | m, b);
        }
        spritespritecoll[b] = sprcoll | m;
        if ((row != nullptr) && inFrame) {
            if (!((pri & m) && spritedatacoll[x])) {
                static const uint8_t reg[4] = {0, 0x25, 0, 0x26};
                SpriteColour&        c      = colours[pixel];
                uint8_t              cyc    = (uint8_t)(18 + ((x + 64) >> 3) - 8);
                if (c.cyc != cyc) {
                    spriteColourAt((pixel == 2) ? 0x27 + nr : reg[pixel], cyc, c);
                }
                row[x] = ((x & 7) == 0) ? c.first : c.rest;
            } else if (gfxRow != nullptr) {
                row[x] = gfxRow[x];
            }
        }
    }
}

// One sprite, started at beam position `at` with the data `data`, with the
// registers as they were there.
void VIC::drawSpriteAt(uint8_t nr, int16_t at, uint16_t* row, const uint8_t* data)
{
    uint8_t        regs[sizeof(startSpRegs)];
    const uint8_t* r = vicreg;
    if (numSpRegWrites != 0) {
        for (uint8_t i = 0; i < numSpRegWrites; i++) {
            uint8_t reg = spRegWrites[i].reg;
            if (((reg >= 0x1b) && (reg <= 0x1d)) || (reg == 0x25) || (reg == 0x26) || (reg == 0x27 + nr)) {
                drawSpriteSplit(nr, at, row, data);
                return;
            }
        }
        memcpy(regs, startSpRegs, sizeof(regs));
        for (uint8_t i = 0; i < numSpRegWrites; i++) {
            if (writeBeam(spRegWrites[i].cycle) <= at) {
                regs[spRegWrites[i].reg] = spRegWrites[i].val;
            }
        }
        r = regs;
    }
    // A PAL line is 504 pixels, X 0 to $1f7: a sprite placed near its end
    // carries on at the left of the next pixel row, which is how one shows
    // in the left border.
    int16_t x = (at + 0x194) % 0x1f8 - 24;
    if (x > 400) {
        x -= 504;
    }
    uint8_t m = 1 << nr;
    drawSpriteLine(m, x, row, data, r[0x1c] & m, r[0x1d] & m, r[0x1b] & m, r[0x27 + nr] & 0x0f, r[0x25] & 0x0f,
                   r[0x26] & 0x0f, at, spriteHaltPixel(nr, at));
}

// Where in the line sprite nr's own DMA halts its shift register: from
// pixel 3 of its pointer fetch, X $163 for sprite 0 and 16 on for each of
// the others, to the end of its data fetch, HALT_PIXELS on. The pixel it
// held shows on for HALT_SHOWN pixels, and then the sprite ends. While it is
// halted it does not start. VICE, draw_sprites8() in vicii-draw-cycle.c, and
// the real chips in VICE's spritegap testprogs.
static int16_t haltBeam(uint8_t nr)
{
    return (455 + 16 * nr) % 504;
}

// The pixel of sprite nr, started at beam position `at`, at which its DMA
// halts it, the next one along: the line wraps into the next at 504.
int16_t VIC::spriteHaltPixel(uint8_t nr, int16_t at)
{
    int16_t hs = haltBeam(nr);
    return ((hs > at) ? hs : (hs + 504)) - at;
}

bool VIC::spriteHalted(uint8_t nr, int16_t at)
{
    // Sprite 3's runs on from the last pixel of the line into the next.
    int16_t hs = haltBeam(nr);
    return ((at >= hs) && (at < hs + HALT_PIXELS)) || (at < hs + HALT_PIXELS - 504);
}

// spriteTrigger(), but not where the sprite is halted: the X compare there
// does nothing, and only a later X can start it.
int16_t VIC::firstTrigger(uint8_t nr, int16_t from)
{
    int16_t at = spriteTrigger(nr, from);
    if ((at >= 0) && spriteHalted(nr, at)) {
        at = (numSpRegWrites != 0) ? spriteTrigger(nr, (haltBeam(nr) + HALT_PIXELS) % 504) : -1;
    }
    return at;
}

// Which sprites are shown from X $164 on, pixel 4 of cycle 58, where the
// VIC takes the display bits it has just updated: on for those whose DMA
// runs on or starts, off for one whose DMA ended in cycle 16 of this line
// (VICE, draw_sprites8(), and the real chips in VICE's spritegap3).
uint8_t VIC::displayNext() const
{
    uint8_t late;
    uint8_t starts = dmaStarts(late);
    return (spDisp & spriteFetchTail()) | starts;
}

void VIC::drawSprites(uint16_t* row)
{
    memcpy(spritespritecoll, spriteCollCarry, sizeof(spriteCollCarry));
    memset(spritespritecoll + sizeof(spriteCollCarry), 0, sizeof(spritespritecoll) - sizeof(spriteCollCarry));
    spriteCollDrawn = spriteCollDrawn || !probing;
    if (!probing) {
        ssBefore = vicreg[0x1e];
        sdBefore = vicreg[0x1f];
    }
    numLateSprites = 0;
    lateRow        = row;
    // Shown with last line's data, or, sprites 0 to 2 only, with this line's.
    uint8_t candidates = spDisp | (vicreg[0x15] & 0x07);
    // The sprite with the lowest number that has a pixel decides it: behind
    // the foreground, the foreground shows, even over a higher sprite in
    // front of it. Drawn from 7 down to 0, that needs the graphics as they
    // were before any sprite.
    gfxRow = nullptr;
    if ((row != nullptr) && (candidates & (vicreg[0x1b] | (numSpRegWrites ? startSpRegs[0x1b] : 0)))) {
        memcpy(gfxRowBuf, row - WIN_X, sizeof(gfxRowBuf));
        gfxRow = gfxRowBuf + WIN_X;
    }
    for (int8_t nr = 7; nr >= 0; nr--) {
        uint8_t m = 1 << nr;
        if (!(candidates & m)) {
            continue;
        }
        int16_t at;
        if (numSpRegWrites == 0) {
            uint16_t x = vicreg[nr * 2] | ((vicreg[0x10] & m) ? 0x100 : 0);
            at         = ((x < 0x1f8) && !spriteHalted(nr, xBeam(x))) ? xBeam(x) : -1;
        } else {
            at = firstTrigger(nr, 0);
        }
        if (at < 0) {
            continue;
        }
        if (at >= freshBeam(nr)) {
            // Shown with what the DMA is about to fetch: drawLateSprites().
            lateSprites[numLateSprites++] = {(uint8_t)nr, at};
            continue;
        }
        // What the sequencer fetched at the end of the line before. Sprites
        // 4 to 7 fetch at the start of this one, from beam 16 * nr - 49 on:
        // started before that, they show the row before (VICE's spritegap3).
        if (((at < DISPLAY_CHECK_BEAM) ? spDisp : displayNext()) & m) {
            drawSpriteAt(nr, at, row, ((nr >= 4) && (at < 16 * nr - 49)) ? spDataBefore[nr] : spData[nr]);
        }
        // Moved on after showing, it can start again once the fetch has
        // refilled it: the nine sprite trick of Krestage 3.
        if (numSpRegWrites != 0) {
            int16_t width = (startSpRegs[0x1d] & m) ? 48 : 24;
            int16_t again = firstTrigger(nr, std::max<int16_t>(at + width, freshBeam(nr)));
            if (again >= 0) {
                lateSprites[numLateSprites++] = {(uint8_t)nr, again};
            }
        }
    }
    raiseCollisions();
}

// The sprites the beam reached after their DMA in this line, drawn with the
// data it fetched, once advanceSprites() has fetched it.
void VIC::drawLateSprites()
{
    for (uint8_t i = 0; i < numLateSprites; i++) {
        uint8_t nr = lateSprites[i].nr;
        if (spDma & (1 << nr)) {
            drawSpriteAt(nr, lateSprites[i].at, lateRow, spData[nr]);
        }
    }
    if (numLateSprites != 0) {
        raiseCollisions();
    }
    numLateSprites = 0;
}

// A read of $d01e during the line, before it is drawn: the sprite-sprite
// collisions of this line from the last such read up to the beam position
// `to` are in the register already on the chip. Found by running the
// sprites over the line without drawing, as far as `to`. The rest of the
// line adds its own when it is drawn.
uint8_t VIC::readSpriteSpriteCollisions(int16_t to)
{
    uint8_t got = probeSpriteSprite(to);
    // They happened before the read, and raised the interrupt then if the
    // register was empty.
    if ((got != 0) && (vicreg[0x1e] == 0)) {
        vicreg[0x19] |= (vicreg[0x1a] & 4) ? 0x84 : 0x04;
    }
    // The read clears the register only after the VIC has drawn the next
    // cycle's pixels, so their collisions are lost: up to the end of that
    // cycle, twelve pixels on (VICE, clear_collisions in vicii-cycle.c). A
    // read at the end of the line has taken all of it.
    if (to > ssReadBeam) {
        ssReadBeam = (to >= 0x7fff - 12) ? 0x7fff : to + 12;
    }
    uint8_t val    = vicreg[0x1e] | got;
    vicreg[0x1e]   = 0;
    return val;
}

// A read of $d01f during the line, the same way as one of $d01e. The sprites
// collide with the line's graphics, which are drawn for that ahead of time,
// into the row the end of the line draws again. Only a line that is plainly
// in the window, with no bad line or mid-line write to redo it, is worked out
// so; on any other the read sees the lines before, and this one adds its
// collisions when it is drawn (sprite-gfx-collision-cycle, VICE's testprogs).
uint8_t VIC::readSpriteDataCollisions(int16_t to)
{
    uint16_t line = rasterline;
    bool     ahead = (spDisp | (vicreg[0x15] & 0x07)) && (to > sdReadBeam) && (line >= 0x33) && (line <= 0xfa) &&
                 !verticalBorderFor(line) && !lateEvent && !badLineCondition();
    uint8_t got = 0;
    if (ahead) {
        uint16_t keepVc = vc;
        vc              = vcbase;
        drawGraphics(line - 0x33, vicreg[0x11]);
        vc = keepVc;
        // The side borders hide no graphics, but there are none to hit there.
        memset(spritedatacollBuf, false, WIN_X);
        memset(spritedatacollBuf + WIN_X + 320, false, WIN_X);
        uint8_t  ssGot  = 0;
        uint8_t* outSS  = ssOut;
        uint8_t* outSD  = sdOut;
        int16_t  from   = sdFrom;
        int16_t  limit  = sdTo;
        ssOut           = &ssGot;
        sdOut           = &got;
        sdFrom          = sdReadBeam;
        sdTo            = to;
        probing         = true;
        drawSprites(nullptr);
        probing         = false;
        numLateSprites  = 0;
        ssOut           = outSS;
        sdOut           = outSD;
        sdFrom          = from;
        sdTo            = limit;
        if ((got != 0) && (vicreg[0x1f] == 0)) {
            vicreg[0x19] |= (vicreg[0x1a] & 2) ? 0x82 : 0x02;
        }
        sdReadBeam = (to >= 0x7fff - 12) ? 0x7fff : to + 12;
    }
    uint8_t val  = vicreg[0x1f] | got;
    vicreg[0x1f] = 0;
    return val;
}

int16_t VIC::firstSpriteSpriteBeam()
{
    ssFirst = 0x7fff;
    probeSpriteSprite(0x7fff);
    return ssFirst;
}

uint8_t VIC::probeSpriteSprite(int16_t to)
{
    uint8_t got = 0;
    if ((spDisp | (vicreg[0x15] & 0x07)) && (to > ssReadBeam)) {
        uint8_t* out   = ssOut;
        int16_t  from  = ssFrom;
        int16_t  limit = ssTo;
        ssOut          = &got;
        ssFrom         = ssReadBeam;
        ssTo           = to;
        memset(spritedatacollBuf, false, sizeof(spritedatacollBuf));
        probing = true;
        drawSprites(nullptr);
        probing        = false;
        numLateSprites = 0;
        ssOut          = out;
        ssFrom         = from;
        ssTo           = limit;
    }
    return got;
}

void VIC::raiseCollisions()
{
    if (probing) {
        return;
    }
    if ((vicreg[0x1f] != 0) && (sdBefore == 0)) {
        if (vicreg[0x1a] & 2) {
            vicreg[0x19] |= 0x82;
        } else {
            vicreg[0x19] |= 0x02;
        }
    }
    if ((vicreg[0x1e] != 0) && (ssBefore == 0)) {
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
    collisionsWatched = false;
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
    dmaStartValid   = false;
    fetchTailValid  = false;

    numEvents      = 0;
    lateEvent      = false;
    windowEvent    = false;
    borderEvent    = false;
    lpLow          = false;
    lpDone         = false;
    lpFrameStarted = false;
    compareDone    = false;
    lpFramePending = false;
    verticalBorder = true;
    vBorderFF      = true;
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
    for (uint16_t*& f : frames) {
        f = (uint16_t*)heap_caps_calloc(FRAME_W * FRAME_H, sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_SPIRAM);
    }
    frame  = frames[backFrame];
    bitmap = frame + WIN_Y * ROW + WIN_X;
    // field is 200 Active + (50 - 16) + (276 - 250) = 260
    // Starts at line 16 ends at 276
    bordercolors = (uint16_t*)heap_caps_calloc(260, sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_SPIRAM);

    // div init
    colormap                = new uint8_t[1024]();
    tftColorFromC64ColorArr = configDisplay.displayDriver->getC64Colors();
    initVarsAndRegs();
}

// The display side: show the newest frame the emulation has finished. A frame
// it skipped, or has not finished yet, was never handed over, so what shows
// then is the last one drawn in full. The PPA reads the buffer while the
// emulation draws into another one; it writes the cache back to PSRAM itself
// before it reads (ppa_srm.c), so nothing here has to.
void VIC::refresh(bool refreshframecolor)
{
    if (readyFrame.load(std::memory_order_acquire) & FRESH_FRAME) {
        shownFrame = readyFrame.exchange(shownFrame, std::memory_order_acq_rel) & 3;
    }
    configDisplay.displayDriver->drawBitmap(frames[shownFrame]);
    configDisplay.displayDriver->drawFrame(bordercolors);
    cntRefreshs++;
    refreshes++;
}

// The emulation side: the frame being drawn is finished. Hand it over in
// place of the one handed over before, if the display has not taken that, or
// else of the one the display has just let go of, and draw into that.
void IRAM_ATTR VIC::publishFrame()
{
    backFrame = readyFrame.exchange(backFrame | FRESH_FRAME, std::memory_order_acq_rel) & 3;
    frame     = frames[backFrame];
    bitmap    = frame + WIN_Y * ROW + WIN_X;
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
        // The light pen's frame starts in cycle 3: see lightPenLine().
        if (lpFrameStarted) {
            lpFrameStarted = false;
        } else {
            lpFramePending = true;
        }
    } else if (lpFramePending) {
        lpFramePending = false;
        lightPenFrameStart();
    }
    if (rasterline == 0x30) {
        // DEN is sampled in line $30, and that alone decides whether bad lines
        // can happen for the rest of the frame. setMem() also turns them on
        // when DEN is set by a write later in this same line.
        badlinesenabled = (vicreg[0x11] & 0x10) || denBeforeWrite;
        denBeforeWrite  = false;
    }
    badlinesAtStart = badlinesenabled;
    uint8_t raster7 = (rasterline & 0xff);
    vicreg[0x12]    = raster7;
    if (compareDone) {
        compareDone = false;
    } else if (rasterCompareMatches(rasterline)) {
        raiseRasterIrq();
    }
    // The registers as the line begins, so drawRasterline() can replay the
    // writes made during it in order.
    uint8_t carried = carryLateEvents();
    numEvents   = carried;
    lateEvent   = false;
    windowEvent = false;
    borderEvent = false;
    for (uint8_t i = 0; i < carried; i++) {
        if (events[i].reg == 0x20) {
            borderEvent = true;
        } else {
            // The fast path draws from the registers as they ended, so only a
            // background colour, which it can take from before the write,
            // may be carried into a line it draws.
            uint8_t reg = events[i].reg;
            bool    bg  = (reg >= 0x21) && (reg <= 0x24);
            lateEvent   = true;
            windowEvent = windowEvent || !bg || changesWindow(events[i].cycle, reg);
        }
    }
    startd011   = vicreg[0x11];
    startd016   = vicreg[0x16];
    startd018   = vicreg[0x18];
    startbg[0]  = vicreg[0x21];
    startbg[1]  = vicreg[0x22];
    startbg[2]  = vicreg[0x23];
    startbg[3]  = vicreg[0x24];
    startborder = vicreg[0x20];
    startvicmem = vicmem;
    // A carried write has already reached vicreg, but this line only sees it
    // from its cycle on, so it starts from the value before.
    for (uint8_t i = 0; i < carried; i++) {
        uint8_t reg = events[i].reg;
        bool    first = true;
        for (uint8_t j = 0; j < i; j++) {
            first = first && (events[j].reg != reg);
        }
        if (first) {
            setStartValue(reg, carriedFrom[i]);
        }
    }
    // A $d017 write the line before that lands in this one is kept, with its
    // cycle counted from this line's start: one in cycle 15 crunches the
    // sprite (sequencer-bug).
    uint8_t keep = 0;
    for (uint8_t k = 0; k < numSpEvents; k++) {
        if (spEvents[k].cycle > 63) {
            spEvents[keep++] = {static_cast<uint8_t>(spEvents[k].cycle - 63), spEvents[k].val};
        }
    }
    startd017      = keep ? d017AtEnd : vicreg[0x17];
    dmaCheckKept   = false;
    dmaCheckKept55 = false;
    dmaStartValid  = false;
    fetchTailValid = false;
    numSpEvents    = keep;
    numSpRegWrites = 0;
    ssReadBeam     = 0;  // no read of $d01e in this line yet
    sdReadBeam     = 0;  // nor of $d01f
    if (spriteCollDrawn) {
        memcpy(spriteCollCarry, spritespritecoll + 504, sizeof(spriteCollCarry));
    } else {
        memset(spriteCollCarry, 0, sizeof(spriteCollCarry));
    }
    spriteCollDrawn = false;
    // The CPU decides on its own when the bad line takes the bus; see
    // CPUC64::run().
    return 0;
}

// A write the CPU made past cycle 63 of the line that just ended: an
// instruction the VIC held up with sprite or bad line DMA until after the end
// of the line, so the write really lands in this one. The CPU books it to the
// line it started in, with a cycle above 63, and the line's own drawing never
// reaches it. Edge of Disgrace's hand part writes $d011 like that in cycle 11
// of every line, so the old YSCROLL still matches for the first ten cycles:
// long enough to put the VIC in the display state, too early to reset RC.
//
// Moves those to the front of events[] with their cycle in this line, keeps in
// carriedFrom[] the value each register had before, and returns how many.
uint8_t VIC::carryLateEvents()
{
    uint8_t d011 = startd011, d016 = startd016, d018 = startd018, bank = startvicmem >> 8;
    uint8_t bg[4] = {startbg[0], startbg[1], startbg[2], startbg[3]};
    uint8_t bd    = startborder;
    uint8_t n     = 0;
    for (uint8_t i = 0; i < numEvents; i++) {
        LineEvent e = events[i];
        uint8_t*  cur;
        switch (e.reg) {
            case 0x11:
                cur = &d011;
                break;
            case 0x16:
                cur = &d016;
                break;
            case 0x18:
                cur = &d018;
                break;
            case 0x40:
                cur = &bank;
                break;
            case 0x20:
                cur = &bd;
                break;
            default:
                cur = &bg[e.reg - 0x21];
                break;
        }
        if (e.cycle > 63) {
            carriedFrom[n] = *cur;
            e.cycle -= 63;
            events[n++] = e;
        }
        *cur = e.val;
    }
    return n;
}

void VIC::setStartValue(uint8_t reg, uint8_t val)
{
    switch (reg) {
        case 0x11:
            startd011 = val;
            break;
        case 0x16:
            startd016 = val;
            break;
        case 0x18:
            startd018 = val;
            break;
        case 0x40:
            startvicmem = val << 8;
            break;
        case 0x20:
            startborder = val;
            break;
        default:
            startbg[reg - 0x21] = val;
            break;
    }
}

bool VIC::rasterCompareMatches(uint16_t line) const
{
    return rasterCompareMatchesWith(line, latchd011, latchd012);
}

bool VIC::rasterCompareMatchesWith(uint16_t line, uint8_t d011, uint8_t d012) const
{
    uint8_t raster8 = (line >= 256) ? 0x80 : 0;
    return (d012 == (line & 0xff)) && ((d011 & 0x80) == raster8);
}

void VIC::raiseRasterIrq()
{
    if (vicreg[0x1a] & 1) {
        vicreg[0x19] |= 0x81;
    } else {
        vicreg[0x19] |= 0x01;
    }
}

// The light pen input, the LP pin: CIA 1 PB4, which is also the fire button
// of joystick port 1. A falling edge latches the beam position into $d013
// and $d014, once a frame (VICE, vicii-lightpen.c). `cycle` is the cycle of
// the VIC the change reaches, one after the write that made it.
void VIC::lightPenLine(bool low, uint16_t line, uint8_t cycle)
{
    // For the light pen the first two cycles of line 0 are still the last
    // line of the frame before, and the frame starts in the third. The
    // light pen dumps of the testprogs (split-tests/lightpen) show it. A
    // write at the very end of a frame can reach the VIC in the next one,
    // before the VIC itself is there.
    bool early = (line == 0) && (cycle < 3);
    if (!early) {
        if ((line == 0) && (rasterline == 311)) {
            if (!lpFrameStarted) {
                lpFrameStarted = true;
                lightPenFrameStart();
            }
        } else if (lpFramePending) {
            lpFramePending = false;
            lightPenFrameStart();
        }
    }
    if (low && !lpLow && !early) {
        lightPenTrigger(line, cycle, false);
    }
    lpLow = low;
}

// The light pen latches once a frame. Held low into a new frame it latches
// again at once.
void VIC::lightPenFrameStart()
{
    lpDone = false;
    if (lpLow) {
        lightPenTrigger(0, 3, true);
    }
}

void VIC::lightPenTrigger(uint16_t line, uint8_t cycle, bool retrigger)
{
    if (lpDone) {
        return;
    }
    lpDone = true;
    // Not on the last line of the frame, but for its first cycle (VICE,
    // vicii_trigger_light_pen_internal()).
    if ((line == 311) && (cycle > 1)) {
        return;
    }
    uint8_t x;
    if (retrigger) {
        x = 0xd1;
    } else {
        // X is the sprite coordinate of the cycle, to the eight pixels
        // ($190 for cycle 1, where the first pixel is $194), halved, plus a
        // pixel or two of latency that differs between the chips.
        uint16_t xpos = ((0x194 + 8 * (cycle - 1)) % 0x1f8) & ~7;
        x             = (xpos >> 1) + (newVic ? 1 : 2);
    }
    vicreg[0x13] = x;
    vicreg[0x14] = line & 0xff;
    if (vicreg[0x1a] & 8) {
        vicreg[0x19] |= 0x88;
    } else {
        vicreg[0x19] |= 0x08;
    }
}

bool VIC::badLineCondition() const
{
    // Frodo's FIRST_DMA_LINE and LAST_DMA_LINE (src/VIC_SC.cpp).
    return (rasterline >= 0x30) && (rasterline <= 0xf7) && ((rasterline & 7) == (vicreg[0x11] & 7)) &&
           badlinesenabled;
}

bool VIC::nextLineBad() const
{
    // As badLineCondition(), for the line after this one as $d011 stands now.
    // Line $30 decides from DEN whether there are bad lines this frame.
    uint16_t next = rasterline + 1;
    bool enabled = (next == 0x30) ? ((vicreg[0x11] & 0x10) != 0) : badlinesenabled;
    return (next >= 0x30) && (next <= 0xf7) && ((next & 7) == (vicreg[0x11] & 7)) && enabled;
}

void VIC::recordWrite(uint8_t cycle, uint8_t reg, uint8_t val, uint8_t bus)
{
    // A write that leaves the register as it was changes nothing on screen,
    // and recording it would send the line down the slow path for nothing.
    // The colour registers keep only their low nibble. On the 8565 a colour
    // write shows a grey dot even when the colour stays the same.
    bool    colour = (reg >= 0x20) && (reg <= 0x24);
    uint8_t mask   = colour ? 0x0f : 0xff;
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
    } else if (reg == 0x20) {
        last = startborder;
    } else {
        last = startbg[reg - 0x21];
    }
    if ((((last ^ val) & mask) == 0) && !(colour && newVic)) {
        return;
    }
    if (numEvents >= MAXEVENTS) {
        // Sixty-odd display writes in one line is more than a 63 cycle line
        // can hold; keep the last slot for the newest.
        numEvents = MAXEVENTS - 1;
    }
    events[numEvents++] = {cycle, reg, val, bus};
    if (reg == 0x20) {
        // The border alone needs no cycle path: borderFromEvents().
        borderEvent = true;
    } else if (cycle >= 12) {
        lateEvent   = true;
        windowEvent = windowEvent || changesWindow(cycle, reg);
    }
}

// Whether a write in this cycle changes the window part way across, so that
// the line has to be drawn cycle by cycle. The window's eight pixel groups
// take the background colours of cycles 18 to 57, the first pixel of each
// those of the cycle before (drawLineByCycles()), so a colour written up to
// cycle 17 holds across all of it and one written from cycle 58 on reaches
// only what XSCROLL pushes past the right edge -- which the border covers
// whenever the line is not drawn cycle by cycle, as CSEL then stays put and
// the right border closes. Either way the window has one colour throughout,
// and the fast path draws it. Raster bars that set a colour at the very end
// of each line, for the next, are made of these: the first intro of Giana
// Sisters writes $d023 in cycle 59 of every line.
bool VIC::changesWindow(uint8_t cycle, uint8_t reg)
{
    if ((reg >= 0x21) && (reg <= 0x24)) {
        return (cycle >= 18) && (cycle <= 57);
    }
    return cycle >= 12;
}

// Whether the fast path draws this line's window as the cycle path would.
// It draws the invalid modes plain black, leaving no foreground for sprite
// priority and collisions, and reads a bitmap straight from RAM, where in
// banks 0 and 2 the VIC sees the character ROM at $1000 to $1fff. A line in
// one of those that was sent the cycle way by a late colour write stays on
// it.
bool VIC::windowFastPathOk() const
{
    bool bmm = vicreg[0x11] & 0x20;
    bool ecm = vicreg[0x11] & 0x40;
    bool mcm = vicreg[0x16] & 0x10;
    if (ecm && (bmm || mcm)) {
        return false;
    }
    return !(bmm && ((bitmapstart & 0x7fff) == 0));
}

// The background colours the window shows when only changesWindow()'s
// exceptions were written late: those of cycles 18 to 57, before anything
// written from cycle 58 on. vicreg holds those later values already.
void VIC::windowColours(uint8_t* bg) const
{
    memcpy(bg, startbg, sizeof(startbg));
    for (uint8_t i = 0; i < numEvents; i++) {
        uint8_t reg = events[i].reg;
        if ((reg >= 0x21) && (reg <= 0x24) && (events[i].cycle <= 57)) {
            bg[reg - 0x21] = events[i].val;
        }
    }
}

// Pixels from..from+n-1 of a full row as border.
void VIC::paintBorder(uint16_t* full, uint16_t from, uint16_t n, uint16_t border)
{
    if (borderVaries) {
        memcpy(full + from, borderPix + from, n * sizeof(uint16_t));
    } else {
        std::fill_n(full + from, n, border);
    }
}

// The border colour across the row, for a line in which $d020 was written.
// Pixels 8g to 8g+7 from the window's left edge take the colour of cycle
// 18 + g, all but the first, as with the background in drawLineByCycles():
// the first keeps the old colour on the 6569 and is grey on the 8565.
void VIC::borderFromEvents()
{
    const uint16_t* c   = tftColorFromC64ColorArr;
    uint8_t         bd  = startborder;
    uint8_t         ev  = 0;
    uint16_t*       out = borderPix;
    for (uint8_t cyc = 18 - WIN_X / 8; cyc < 18 - WIN_X / 8 + FRAME_W / 8; cyc++) {
        uint8_t before = bd;
        bool    wrote  = false;
        while ((ev < numEvents) && (events[ev].cycle <= cyc)) {
            if (events[ev].reg == 0x20) {
                bd    = events[ev].val;
                wrote = events[ev].cycle == cyc;
            }
            ev++;
        }
        uint16_t col = c[bd & 15];
        out[0]       = wrote ? c[newVic ? 0x0f : (before & 15)] : col;
        for (uint8_t i = 1; i < 8; i++) {
            out[i] = col;
        }
        out += 8;
    }
}

// The graphics with no data, in an opened side border or in the window
// under an opened upper or lower border, full row pixels `from` to
// `from + n`: the background colour where the mode shows it, as it is in
// each cycle, or black in a mode that takes its colours from the data.
// Pixel f is in cycle 13 + f / 8, as with the border: borderFromEvents().
void VIC::fillOpenSide(uint16_t* full, uint16_t from, uint16_t n, uint8_t vbuf)
{
    bool ecm = vicreg[0x11] & 64;
    bool bmm = vicreg[0x11] & 32;
    bool mcm = vicreg[0x16] & 16;
    // The character byte is reloaded only inside the window, so out here it
    // is the last one the VIC read: VICE's vbuf_pipe0_reg. A hires bitmap
    // takes its background from that byte's low nibble, ECM its register
    // from the top two bits; the invalid modes are black.
    if (ecm && (bmm || mcm)) {
        std::fill_n(full + from, n, tftColorFromC64ColorArr[0]);
        return;
    }
    if (bmm && !mcm) {
        std::fill_n(full + from, n, tftColorFromC64ColorArr[vbuf & 15]);
        return;
    }
    uint8_t reg = ecm ? 0x21 + (vbuf >> 6) : 0x21;
    const uint16_t* c = tftColorFromC64ColorArr;
    for (uint16_t f = from; f < from + n; f = (f & ~7) + 8) {
        uint8_t cyc    = 18 - WIN_X / 8 + f / 8;
        uint8_t bg     = startbg[reg - 0x21];
        uint8_t before = bg;
        bool    wrote  = false;
        for (uint8_t i = 0; i < numEvents; i++) {
            if ((events[i].reg != reg) || (events[i].cycle > cyc)) {
                continue;
            }
            wrote  = events[i].cycle == cyc;
            before = wrote ? bg : events[i].val;
            bg     = events[i].val;
        }
        uint16_t col = c[bg & 15];
        uint8_t  len = std::min<uint16_t>(8 - (f & 7), from + n - f);
        std::fill_n(full + f, len, col);
        if (wrote && ((f & 7) == 0)) {
            full[f] = c[newVic ? 0x0f : (before & 15)];
        }
    }
}

void VIC::drawZeroRow(uint16_t* row)
{
    fillOpenSide(row - WIN_X, WIN_X, 320, vbufNow);
    memset(spritedatacoll, false, 320);
}

// The idle picture across the window, for a line outside it that an opened
// upper or lower border lets through. As drawIdleMode(), without XSCROLL.
void VIC::drawIdleRow(uint16_t* row)
{
    bool     ecm   = vicreg[0x11] & 64;
    bool     bmm   = vicreg[0x11] & 32;
    bool     mcm   = vicreg[0x16] & 16;
    uint16_t bg    = tftColorFromC64ColorArr[vicreg[0x21] & 15];
    uint16_t black = tftColorFromC64ColorArr[0];
    uint8_t  data  = vicRead(vicmem, ecm ? 0x39ff : 0x3fff);
    bool     std   = (!bmm) && !(ecm && mcm);
    bool     mc    = bmm && mcm && (!ecm);
    uint16_t px[8];
    bool     cl[8];
    for (uint8_t i = 0; i < 8; i++) {
        if (std) {
            cl[i] = (data >> (7 - i)) & 1;
            px[i] = cl[i] ? black : bg;
        } else if (mc) {
            uint8_t pair = (data >> (6 - (i & 6))) & 3;
            cl[i]        = pair >= 2;
            px[i]        = pair ? black : bg;
        } else {
            cl[i] = false;
            px[i] = black;
        }
    }
    for (uint16_t x = 0; x < 320; x++) {
        row[x]            = px[x & 7];
        spritedatacoll[x] = cl[x & 7];
    }
}

// The upper and lower border, VICE's vborder flip-flop
// (src/viciisc/vicii-cycle.c). Every cycle compares the line with the first
// and last line of the window for the RSEL of that cycle: the line after the
// window sets it, and the first line clears it if DEN is set. The value at
// the left border check, cycle 17 with 40 columns or 18 with 38, decides
// whether the line shows the display. A change to RSEL later in the line
// shows from the next line on. Switching to 24 rows after line $f7 has gone
// by means the closing line never comes, which is how a demo opens it.
bool VIC::verticalBorderFor(uint16_t line)
{
    if ((line != 0x33) && (line != 0x37) && (line != 0xf7) && (line != 0xfb)) {
        return vBorderFF;
    }
    uint8_t d011  = startd011;
    uint8_t d016  = startd016;
    uint8_t ev    = 0;
    bool    shown = vBorderFF;
    bool    first = vBorderFF;
    bool    left  = false;
    for (uint8_t cyc = 1; cyc <= 63; cyc++) {
        while ((ev < numEvents) && (events[ev].cycle <= cyc)) {
            if (events[ev].reg == 0x11) {
                d011 = events[ev].val;
            } else if (events[ev].reg == 0x16) {
                d016 = events[ev].val;
            }
            ev++;
        }
        bool rsel = d011 & 8;
        if ((line == (rsel ? 0x33 : 0x37)) && (d011 & 0x10)) {
            vBorderFF = false;
        }
        if (line == (rsel ? 0xfb : 0xf7)) {
            vBorderFF = true;
        }
        if (cyc == 1) {
            first = vBorderFF;
        }
        if (!left && (cyc == ((d016 & 8) ? 17 : 18))) {
            shown = vBorderFF;
            left  = true;
        }
    }
    // Neither cycle saw its CSEL: the main border is never cleared, and the
    // line is all border whatever this says.
    return left ? shown : first;
}

// One raster line, drawn once the CPU has run through it.
//
// The fetch counters follow Frodo's cycle exact VIC (src/VIC_SC.cpp,
// MOS6569::EmulateCycle): VC is loaded from VCBASE in cycle 14, a bad line
// resets RC and starts the display, each of the 40 graphics fetches in cycles
// 16..55 moves VC on while the display is on, and cycle 58 either closes the
// row (RC was 7: VCBASE takes VC and the VIC goes idle) or steps RC.
//
// The graphics of a line in the window, into its row, with the pixels
// sprites collide with marked in spritedatacoll[].
void VIC::drawGraphics(uint8_t dline, uint8_t d011)
{
    memset(spritedatacollBuf, false, sizeof(spritedatacollBuf));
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
            drawMCBitmapMode(ram + bitmapstart, matrixLine, vicreg[0x21], dline, deltax, vc, rc);
        } else {
            drawStdBitmapMode(ram + bitmapstart, matrixLine, dline, deltax, vc, rc);
        }
    } else {
        if ((!ecm) && (!mcm)) {
            drawStdCharMode(matrixLine, vicreg[0x21], dline, deltax, rc);
        } else if ((!ecm) && mcm) {
            drawMCCharMode(matrixLine, vicreg[0x21], vicreg[0x22], vicreg[0x23], dline, deltax, rc);
        } else if (ecm && (!mcm)) {
            uint8_t bgColArr[] = {vicreg[0x21], vicreg[0x22], vicreg[0x23], vicreg[0x24]};
            drawExtBGColCharMode(matrixLine, bgColArr, dline, deltax, rc);
        } else {
            // ECM and MCM together is one of the VIC's invalid modes:
            // the chip outputs black.
            drawBlackLine(dline);
        }
    }
}

// Most lines are drawn whole, from the registers as they ended up, which is
// right whenever nothing that shapes the display was written after cycle 11.
// A line that was written to later than that -- a mid-line colour split, FLI,
// a bad line started part way through (DMA delay, VSP), a mode change -- is
// replayed cycle by cycle from the writes CPUC64 recorded, and drawn a
// column at a time.
void IRAM_ATTR VIC::drawRasterline()
{
    // The sprite-sprite collisions a read of $d01e during the line has
    // given, or lost, are not the register's any more.
    ssFrom        = ssReadBeam;
    sdFrom        = sdReadBeam;
    uint16_t line = rasterline;
    uint8_t  d011 = vicreg[0x11];
    verticalBorder = verticalBorderFor(line);
    // A frame the emulation is too far behind to show is not drawn. A line
    // with a sprite on it still has its collisions found, if the program
    // looks at them, but only those: the fast path gives the graphics they
    // are found against, and nothing is coloured in. Drawing such a line in
    // full on every frame cost what skipping was meant to save (kloten has
    // sprites on most lines, and never reads a collision).
    bool skip        = skipDraw;
    bool collideOnly = skipDraw && spDisp && collisionsWatched;
    // The framebuffer holds raster lines $33..$fa, the 25 row window.
    bool    inFrame = (line >= 0x33) && (line <= 0xfa);
    bool    visible = inFrame && !verticalBorder && (!skip || collideOnly);
    uint8_t dline   = line - 0x33;

    // A frame nobody will see only needs the counters, and the fast path
    // keeps those well enough: VC and VCBASE start again at line 0, so a
    // mid-line effect it gets wrong goes no further than this frame.
    // The cycle path also draws a line outside the window when the upper
    // or lower border is open, so a colour split there shows.
    bool      onScreen  = (line >= FIRST_LINE) && (line < FIRST_LINE + FRAME_H);
    bool      cyclePath = windowEvent && !skip;
    // A late colour write that leaves the window one colour is drawn the fast
    // way only in a mode the fast path draws faithfully: windowFastPathOk().
    if (lateEvent && !skip && !windowFastPathOk()) {
        cyclePath = true;
    }
    // Outside the window with the border open, the fast path knows only the
    // idle picture: a line the VIC shows graphics on goes the cycle way.
    if (!inFrame && onScreen && !skip && !verticalBorder && (displaystate || badLineCondition())) {
        cyclePath = true;
    }
    uint16_t* winRow    = onScreen ? frame + (line - FIRST_LINE) * ROW + WIN_X : nullptr;
    borderVaries        = borderEvent && onScreen && !skip;
    if (borderVaries) {
        borderFromEvents();
    }
    overflow   = 0;
    vbufBefore = vbufNow;
    // Late colour writes that leave the window one colour: draw it in that
    // colour, and put back the registers as they ended for the next line.
    uint8_t endbg[4];
    bool    windowBg = !cyclePath && lateEvent;
    if (windowBg) {
        memcpy(endbg, &vicreg[0x21], sizeof(endbg));
        windowColours(&vicreg[0x21]);
    }
    if (cyclePath) {
        drawLineByCycles(onScreen && !verticalBorder, winRow);
    } else {
        bool csel = vicreg[0x16] & 8;
        sideBorder(csel, csel, csel, csel);
        bool bad = badLineCondition();
        if (bad) {
            displaystate = true;
        }
        vc = vcbase;
        if (bad) {
            rc = 0;
            fetchMatrixLine();
        }
        if (!verticalBorder) {
            vbufNow = displaystate ? matrixLine[39] : 0;
        }
        if (visible && skip) {
            // Only for the collisions. Drawn into the framebuffer, the line
            // would replace the last frame drawn with one without its
            // sprites, and the display shows the framebuffer whenever it gets
            // to it: Giana and every enemy blinked on and off whenever the
            // badge fell behind. The drawers write row dline of bitmap, so
            // row 0 of a bitmap that is the scratch row.
            uint16_t* shown = bitmap;
            bitmap          = collideRow + WIN_X;
            drawGraphics(0, d011);
            bitmap = shown;
        } else if (visible) {
            drawGraphics(dline, d011);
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

    if (onScreen && collideOnly) {
        // drawGraphics() has left the window's graphics in the buffer, and
        // cleared the rest. Under the upper and lower border there are none.
        if (!inFrame || verticalBorder) {
            memset(spritedatacollBuf, false, sizeof(spritedatacollBuf));
        }
        drawSprites(nullptr);
    }
    if (!onScreen && spDisp && collisionsWatched) {
        // Off the picture, but sprites collide there all the same, with
        // each other only: the graphics are cut off by the upper and lower
        // border (VICE, draw_graphics8()). Only looked for once the program
        // looks at collisions: The Lab never does, and keeps sprites on
        // these lines, where finding them cost it an eighth of its time.
        memset(spritedatacollBuf, false, sizeof(spritedatacollBuf));
        drawSprites(nullptr);
    }
    if (onScreen && !skip) {
        uint16_t* full   = frame + (line - FIRST_LINE) * ROW;
        uint16_t* row    = full + WIN_X;
        uint16_t  border = tftColorFromC64ColorArr[vicreg[0x20] & 15];
        // What shows is the main border flip-flop. The upper and lower
        // border only stop the left edge from clearing it, so a side border
        // kept open from inside the window keeps the line open below it.
        bool windowBorder = verticalBorder ? sideLeft : hBorderWhole;
        if (windowBorder) {
            paintBorder(full, 0, FRAME_W, border);
            // The border hides the sprites but not their collisions. Under
            // the upper and lower border there are no graphics to collide
            // with; under a side border that covers the line there are.
            if (spDisp) {
                if (verticalBorder) {
                    memset(spritedatacollBuf, false, sizeof(spritedatacollBuf));
                } else {
                    memset(spritedatacollBuf, false, WIN_X);
                    memset(spritedatacollBuf + WIN_X + 320, false, WIN_X);
                }
                drawSprites(nullptr);
            }
        } else {
            if (verticalBorder) {
                // Open only through the side border: the graphics data is
                // zero here (VICE, draw_graphics8()).
                drawZeroRow(row);
            } else if (!inFrame && !cyclePath) {
                // Past the window but with the upper or lower border opened,
                // the VIC shows its idle picture.
                drawIdleRow(row);
            }
            // An opened side border shows the graphics with no data, and the
            // sprites: the background, or black in a mode that takes its
            // colours from the data.
            memset(spritedatacollBuf, false, WIN_X);
            memset(spritedatacollBuf + WIN_X + 320 + overflow, false, WIN_X - overflow);
            if (!sideLeft) {
                fillOpenSide(full, 0, WIN_X, vbufBefore);
            }
            if (!sideRight) {
                fillOpenSide(full, WIN_X + 320 + overflow, WIN_X - overflow, vbufNow);
            }
            drawSprites(row);
            // The border is in front of the sprites. Collisions under it
            // still count.
            if (sideLeft) {
                paintBorder(full, 0, WIN_X, border);
            }
            if (sideRight) {
                paintBorder(full, WIN_X + 320, WIN_X, border);
            }
            edges38(row);
        }
    }
    if (windowBg) {
        memcpy(&vicreg[0x21], endbg, sizeof(endbg));
    }
    advanceSprites();
    drawLateSprites();

    // bordercolors holds 260 lines, 16 to 275.
    if ((line >= 16) && (line < 16 + 260)) {
        uint16_t bline      = line - 16;
        bordercolors[bline] = tftColorFromC64ColorArr[vicreg[0x20] & 15];
    }

    // The last line of the picture is in. Every line of a frame that is
    // drawn at all is drawn in full, so the buffer next drawn into needs no
    // clearing first.
    if ((line == FIRST_LINE + FRAME_H - 1) && !skip) {
        publishFrame();
    }

    // Update SID chip state
    sid->raster_line();
}

// A byte as the VIC sees it: 14 bits into the current bank, with the
// character ROM showing through at $1000-$1fff of banks 0 and 2.
uint8_t VIC::vicRead(uint16_t bank, uint16_t addr)
{
    uint16_t a = addr & 0x3fff;
    if (__builtin_expect(ultimaxRom != nullptr, 0)) {
        // Ultimax: ROMH at $3000-$3fff, RAM everywhere else (VICE's
        // fetch_phi1(), vicii-fetch.c).
        return ((a & 0x3000) == 0x3000) ? ultimaxRom[a & 0x0fff] : ram[bank + a];
    }
    if (((bank & 0x4000) == 0) && ((a & 0x3000) == 0x1000)) {
        return chrom[a & 0x0fff];
    }
    return ram[bank + a];
}

// The fetch in the first half of a cycle, worked out when it is asked for:
// - The sprite pointers in cycles 58, 60, 62, 1, 3, 5, 7 and 9, and in the
//   cycle after each the middle byte of the sprite's data if it is fetching,
//   an idle fetch if not.
// - The five refresh accesses in cycles 11 to 15, $3fxx with a counter that
//   starts at $ff in line 0 and counts down by one for each.
// - The graphics in cycles 16 to 55: from the matrix or the bitmap in the
//   display state, $3fff in the idle state ($39ff with ECM).
// - $3fff in every other cycle.
// Following VICE's vicii-fetch.c and vicii-cycle.c; phi1timing checks it.
uint8_t VIC::phi1Byte(uint8_t cycle)
{
    uint16_t matrix = (vicreg[0x18] & 0xf0) << 6;
    int8_t   sp     = -1;
    bool     ptr    = false;
    if (cycle >= 58) {
        sp  = (cycle - 58) >> 1;
        ptr = !(cycle & 1);
    } else if (cycle <= 10) {
        sp  = 3 + ((cycle - 1) >> 1);
        ptr = cycle & 1;
    }
    if (sp >= 0) {
        if (ptr) {
            return vicRead(vicmem, matrix | 0x3f8 | sp);
        }
        uint8_t m = 1 << sp;
        if (sp >= 3) {
            // Fetched at the end of the line before, as this one began.
            return (spDma & m) ? spData[sp][1] : vicRead(vicmem, 0x3fff);
        }
        if (spDma & m) {
            uint16_t p = vicRead(vicmem, matrix | 0x3f8 | sp) << 6;
            return vicRead(vicmem, p | ((mcbase[sp] + 1) & 0x3f));
        }
        return vicRead(vicmem, 0x3fff);
    }
    if (cycle <= 15) {
        uint8_t refresh = 0xff - 5 * rasterline - (cycle - 11);
        return vicRead(vicmem, 0x3f00 | refresh);
    }
    if (cycle >= 56) {
        return vicRead(vicmem, 0x3fff);
    }
    uint8_t d011 = vicreg[0x11];
    bool    bad  = badLineCondition();
    if (!displaystate && !(bad && (cycle > 14))) {
        return vicRead(vicmem, (d011 & 0x40) ? 0x39ff : 0x3fff);
    }
    uint8_t  col = cycle - 16;
    uint8_t  r   = bad ? 0 : rc;
    uint16_t v   = (vcbase + col) & 0x3ff;
    uint16_t addr;
    if (d011 & 0x20) {
        addr = ((vicreg[0x18] & 0x08) << 10) | (v << 3) | r;
    } else {
        uint8_t ch = bad ? vicRead(vicmem, matrix | v) : matrixLine[col];
        addr       = ((vicreg[0x18] & 0x0e) << 10) | (ch << 3) | r;
    }
    if (d011 & 0x40) {
        addr &= 0xf9ff;
    }
    return vicRead(vicmem, addr);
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

// For each graphics byte, its eight pixels as bytes of 0 or 1, the leftmost
// first in memory.
static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "hiresBytes is stored little endian");
static const struct HiresBytes {
    uint64_t v[256];
    constexpr HiresBytes() : v()
    {
        for (int g = 0; g < 256; g++) {
            for (int b = 0; b < 8; b++) {
                if (g & (0x80 >> b)) {
                    v[g] |= 1ull << (8 * b);
                }
            }
        }
    }
    uint64_t operator[](uint8_t g) const { return v[g]; }
} hiresBytes;

// The graphics sequencer a pixel at a time, as VICE's draw_graphics() runs it
// (vicii-draw-cycle.c): the column fetched for window pixels 8g on is latched
// in cycle 17 + g at the pixel XSCROLL says, and shifted out from there. The
// mode bits reach it through pipelines of their own. MCM reaches the colour
// lookup at pixel 4 of a cycle and the pixel decoding at pixel 7, which
// also restarts the multicolour flip-flop when MCM goes on. ECM and BMM
// change at the start of a cycle on the 8565. On the 6569 a bit going on
// does so at pixel 4 and one going off at pixel 6. Writes into src the
// colour source of each pixel up to `end`, and the foreground for sprite
// collisions.
void VIC::pixelSequencer(uint8_t* src, uint16_t end, const uint8_t* gfx, const uint8_t* chr, const uint8_t* col,
                         const uint8_t* xs, const uint8_t* modeAt, bool modeFixed)
{
    // Per mode (ECM, BMM, MCM) and pixel value: a background register 0 to
    // 3, or one of the following.
    enum : uint8_t { VBUF_L = 4, VBUF_H, CBUF, CBUF_MC, D02X_EXT, NONE };
    static const uint8_t colours[32] = {
        0,        0,        CBUF,     CBUF,     // text
        0,        1,        2,        CBUF_MC,  // multicolour text
        VBUF_L,   VBUF_L,   VBUF_H,   VBUF_H,   // bitmap
        0,        VBUF_H,   VBUF_L,   CBUF,     // multicolour bitmap
        D02X_EXT, D02X_EXT, CBUF,     CBUF,     // extended background colour
        NONE,     NONE,     NONE,     NONE,     NONE, NONE, NONE, NONE, NONE, NONE, NONE, NONE,
    };
    // What each of those comes to for the column in the buffers, worked out
    // once when the column is latched rather than once a pixel.
    uint8_t opt[NONE + 1] = {0, 1, 2, 3, 0, 0, 0, 0, 0, SRC_COLOUR};
    auto latchColours = [&opt](uint8_t vbuf, uint8_t cbuf) __attribute__((always_inline)) {
        opt[VBUF_L]   = SRC_COLOUR | (vbuf & 15);
        opt[VBUF_H]   = SRC_COLOUR | (vbuf >> 4);
        opt[CBUF]     = SRC_COLOUR | (cbuf & 15);
        opt[CBUF_MC]  = SRC_COLOUR | (cbuf & 7);
        opt[D02X_EXT] = vbuf >> 6;
    };
    latchColours(0, 0);
    // The sequencer a pixel at a time, from column g0 to the end. Column g
    // takes its ECM and BMM from modeAt[2 + g] and the MCM it switches to at
    // pixel 4 from modeAt[3 + g]. Started past column 0 it assumes the mode
    // of modeAt[1] has held until then, and the pixels of column g0 before
    // its latch are left wrong: the caller draws over them.
    auto perPixelFrom = [&](uint8_t g0) {
        auto mcmAt = [&](int cyc) -> uint8_t { return modeAt[std::min(std::max(cyc, 15), 58) - 15] & 1; };
        auto m11At = [&](int cyc) -> uint8_t { return modeAt[std::min(std::max(cyc, 15), 58) - 15] & 6; };
        uint8_t gbuf = 0, cbuf = 0, pix = 0;
        bool    mcFlop = true;
        // Matched to VICE's testprogs (modesplit, vicii_reg_timing, videomode):
        // the cycle 17 + g of our register record is the cycle whose ECM and BMM
        // window pixels 8g on show, and the MCM it takes at pixel 4 is that of
        // the cycle after.
        uint8_t vm16   = g0 ? (modeAt[1] & 1) : mcmAt(17);
        uint8_t vm16b  = vm16;
        uint8_t vm11   = g0 ? (modeAt[1] & 6) : m11At(16);
        for (uint8_t g = g0; g <= 40; g++) {
            uint8_t d     = 17 + g;
            uint8_t next  = m11At(d);
            uint8_t latch = (g < 40) ? xs[g] : xs[39];
            if (newVic) {
                vm11 = next;
            }
            for (uint8_t j = 0; j < 8; j++) {
                uint16_t x = g * 8 + j;
                if (x >= end) {
                    return;
                }
                if (j == latch) {
                    gbuf   = (g < 40) ? gfx[g] : 0;
                    if (g < 40) {
                        cbuf = col[g];
                        latchColours(chr[g], cbuf);
                    }
                    mcFlop = true;
                }
                if (j == 4) {
                    vm16 = mcmAt(d + 1);
                    if (!newVic) {
                        vm11 |= next;
                    }
                } else if ((j == 6) && !newVic) {
                    vm11 &= next;
                } else if (j == 7) {
                    if (vm16 && !vm16b) {
                        mcFlop = false;
                    }
                    vm16b = vm16;
                }
                bool multiOrBitmap = (vm11 & 2) || (cbuf & 8);
                if (vm16b) {
                    if (multiOrBitmap) {
                        if (mcFlop) {
                            pix = gbuf >> 6;
                        }
                    } else {
                        pix = (gbuf & 0x80) ? 3 : 0;
                    }
                } else {
                    pix = (gbuf & 0x80) ? (multiOrBitmap ? 2 : 3) : 0;
                }
                gbuf <<= 1;
                mcFlop = !mcFlop;
                src[x]            = opt[colours[((vm11 | vm16) << 2) | pix]];
                spritedatacoll[x] = pix & 2;
            }
        }
    };
#ifdef HOST_BUILD
    if (sequencerPerPixel) {
        perPixelFrom(0);
        return;
    }
#endif
    // Most lines that come here change only colours: the mode stays as it is
    // for the whole line. Then every column is decoded the same way, and the
    // loop above comes down to the one below, which gives the same pixels for
    // a fraction of the work. A raster bar on every line is what makes it
    // matter (kloten). modeFixed says the caller saw neither a mode nor an
    // XSCROLL change, and then there is no need to look.
    //
    // XSCROLL may still differ from column to column (a $d016 write in every
    // line, as in Edge of Disgrace). Column g is latched at pixel
    // 8g + xs[g] and shifted out from there until the next latch, so the
    // columns are drawn in order, each from its own latch: one latched
    // earlier than its predecessor's eight pixels end simply overwrites
    // them. One latched later leaves a gap, in which the previous column
    // has shifted out to zeroes; in multicolour the flip-flop, restarted at
    // the latch, comes round after eight pixels and takes those zeroes too.
    // So a gap is pixel value 0 in the previous column's colours, just as
    // the pixels before the first latch are value 0 in no column's.
    uint8_t modeFrom = 44;  // the first entry of modeAt[] after 1 that differs
    bool    xsSteady = true;
    if (!modeFixed) {
        for (uint8_t i = 2; i < 44; i++) {
            if (modeAt[i] != modeAt[1]) {
                modeFrom = i;
                break;
            }
        }
        // Only worth knowing when some columns are drawn the steady way:
        // otherwise the line goes to the pixel at a time loop whatever
        // XSCROLL does.
        for (uint8_t g = 1; (modeFrom >= 5) && xsSteady && (g < 40); g++) {
            xsSteady = (xs[g] == xs[0]);
        }
    }
    bool steady = (modeFrom == 44);
    // A mode that changes only late in the line, which is how a side border
    // is opened with an MCM write in cycle 57 (Edge of Disgrace does it on
    // every line of a part), leaves columns 0 to modeFrom - 4 in the steady
    // mode: nothing they show is read from modeAt[modeFrom] or later. So the
    // slow loop starts at column modeFrom - 4. Its latch there reloads
    // everything the pixels depend on, so from then on its pixels are right,
    // and the steady loop draws the columns before it, over the pixels of
    // that column it got wrong. That column is latched at 8(modeFrom - 4)
    // plus its own XSCROLL, so before 8(modeFrom - 3) whatever XSCROLL does.
    if ((modeFrom < 44) && (modeFrom >= 5)) {
        perPixelFrom(modeFrom - 4);
        latchColours(0, 0);
        end    = std::min<uint16_t>(end, 8 * (modeFrom - 3));
        steady = true;
    }
    if (steady) {
        uint8_t  vm11  = modeAt[1] & 6;
        uint8_t  vm16  = modeAt[1] & 1;
        uint8_t  base  = (vm11 | vm16) << 2;
        uint8_t  latch = xs[0];
        uint16_t last  = std::min<uint16_t>(end, 41 * 8);
        // Before the first column is latched the sequencer shifts out zeroes.
        uint8_t  c0    = opt[colours[base]];
        uint16_t x     = 0;
        for (; (x < latch) && (x < last); x++) {
            src[x]            = c0;
            spritedatacoll[x] = 0;
        }
        const uint8_t* sel  = colours + base;
        uint8_t        cbuf = 0;
        // With XSCROLL varying, a column that ended at `last` may still be cut
        // short by the next one, so it is the next latch that ends the line.
        for (uint8_t g = 0; (g <= 40) && ((x < last) || !xsSteady); g++) {
            if (!xsSteady && (g > 0)) {
                // opt still holds the previous column's colours.
                uint16_t at = std::min<uint16_t>(g * 8 + xs[(g < 40) ? g : 39], last);
                uint8_t  z  = opt[sel[0]];
                for (; x < at; x++) {
                    src[x]            = z;
                    spritedatacoll[x] = 0;
                }
                x = at;
                if (x >= last) {
                    break;
                }
            }
            uint8_t gb = 0;
            if (g < 40) {
                gb   = gfx[g];
                cbuf = col[g];
                latchColours(chr[g], cbuf);
            }
            bool    multiOrBitmap = (vm11 & 2) || (cbuf & 8);
            uint8_t c[4]          = {opt[sel[0]], opt[sel[1]], opt[sel[2]], opt[sel[3]]};
            uint8_t pix[8];
            if (!(vm16 && multiOrBitmap) && (last - x >= 8)) {
                // One bit a pixel: eight at once. Byte b of `bits` is 1 where
                // pixel b is set (memory order, little endian), and a set
                // pixel is always foreground for the collisions.
                uint8_t  on   = (vm16 || !multiOrBitmap) ? 3 : 2;
                uint64_t bits = hiresBytes[gb];
                uint64_t px   = (bits * (uint8_t)(c[on] ^ c[0])) ^ (0x0101010101010101ull * c[0]);
                memcpy(src + x, &px, 8);
                memcpy(spritedatacoll + x, &bits, 8);
                x += 8;
                continue;
            }
            if (last - x >= 8) {
                // Two bits a pixel pair: eight pixels from four pairs, a byte
                // at a time. Value 2 and 3 are foreground for the collisions.
                uint8_t* s = src + x;
                bool*    f = spritedatacoll + x;
                s[0] = s[1] = c[gb >> 6];
                s[2] = s[3] = c[(gb >> 4) & 3];
                s[4] = s[5] = c[(gb >> 2) & 3];
                s[6] = s[7] = c[gb & 3];
                f[0] = f[1] = (gb >> 7) & 1;
                f[2] = f[3] = (gb >> 5) & 1;
                f[4] = f[5] = (gb >> 3) & 1;
                f[6] = f[7] = (gb >> 1) & 1;
                x += 8;
                continue;
            }
            if (vm16 && multiOrBitmap) {
                for (uint8_t b = 0; b < 8; b += 2) {
                    pix[b] = pix[b + 1] = (gb >> (6 - b)) & 3;
                }
            } else {
                uint8_t on = (vm16 || !multiOrBitmap) ? 3 : 2;
                for (uint8_t b = 0; b < 8; b++) {
                    pix[b] = ((gb << b) & 0x80) ? on : 0;
                }
            }
            uint8_t n = (last - x >= 8) ? 8 : last - x;
            for (uint8_t b = 0; b < n; b++) {
                src[x + b]            = c[pix[b]];
                spritedatacoll[x + b] = pix[b] & 2;
            }
            x += n;
        }
        return;
    }
    perPixelFrom(0);
}

// The slow path: the line replayed a cycle at a time, Frodo's EmulateCycle
// cut down to what decides the picture. The CPU side has already taken the
// bus away for the cycles the bad line needed.
void VIC::drawLineByCycles(bool visible, uint16_t* row)
{
    uint8_t  d011 = startd011;
    uint8_t  d016 = startd016;
    uint8_t  d018 = startd018;
    uint8_t  bg[4] = {startbg[0], startbg[1], startbg[2], startbg[3]};
    uint16_t bank  = startvicmem;
    uint8_t  bus   = 0x0f;
    uint8_t  ev    = 0;

    bool inDma   = (rasterline >= 0x30) && (rasterline <= 0xf7);
    bool enabled = badlinesAtStart;
    bool bad     = inDma && enabled && ((rasterline & 7) == (d011 & 7));
    bool baLow = false;
    uint8_t baSince = 0;
    uint8_t ml      = 0;

    uint8_t gfx[40], chr[40], col[40], xs[40];
    // ECM, BMM and MCM as bits 2 to 0, in cycles 15 to 58.
    uint8_t modeAt[44];
    // The background registers in cycles 17 to 57. Pixels 8g to 8g+7 of the
    // window take them from bgAt[g + 1], all but the first: see below. The
    // last, cycle 58, is for what XSCROLL pushes past the window's right edge.
    uint8_t bgAt[42][4];
    bool    csel[4] = {};  // 40 columns in cycles 17, 18, 56 and 57
    // Which background registers were written to take effect in each cycle:
    // bits 1 to 4 for $d021-$d024.
    uint8_t wr[64] = {};
    bool    bgWritten = false;
    // ECM, BMM and MCM as bits 2 to 0, and XSCROLL, as they are now.
    uint8_t mode = ((d011 & 0x60) | (d016 & 0x10)) >> 4;
    uint8_t fine = d016 & 7;
    // Whether either changed in the cycles that record them, 17 to 58 for the
    // mode and 17 to 56 for XSCROLL. If not, they are the same for every
    // column. Opening the side border changes XSCROLL in cycle 57 (The Lab).
    bool    modeWritten = false;

    // The cycles 1 to 63 of the line, cut into the phases that do the same
    // things each cycle, so that no cycle tests for the ranges it is not in.
    // Within a cycle the order is the one the single loop had: the register
    // writes that land in it, the side border flip-flop, the g-access, the
    // display state, BA, the c-access, and then what the cycle hands on to
    // the pixels. Most cycles have no write, so the writes are
    // taken out of line, and nextEv is the cycle of the next, 0xff for none.
    uint8_t nextEv     = (numEvents > 0) ? events[0].cycle : 0xff;
    auto    takeEvents = [&](uint8_t cyc) __attribute__((noinline)) {
        while ((ev < numEvents) && (events[ev].cycle <= cyc)) {
            const LineEvent& e = events[ev++];
            switch (e.reg) {
                case 0x11:
                    modeWritten |= (cyc >= 17) && (cyc <= 58) && ((d011 ^ e.val) & 0x60);
                    d011 = e.val;
                    bus  = e.bus;
                    mode = ((d011 & 0x60) | (d016 & 0x10)) >> 4;
                    // DEN set in line $30 allows bad lines from here on: the
                    // second way to DMA delay (dmadelay's test3).
                    if ((rasterline == 0x30) && (d011 & 0x10)) {
                        enabled = true;
                    }
                    bad = inDma && enabled && ((rasterline & 7) == (d011 & 7));
                    break;
                case 0x16:
                    modeWritten |= (cyc >= 17) && (cyc <= 58) && ((d016 ^ e.val) & ((cyc <= 56) ? 0x17 : 0x10));
                    d016 = e.val;
                    mode = ((d011 & 0x60) | (d016 & 0x10)) >> 4;
                    fine = d016 & 7;
                    break;
                case 0x18:
                    d018 = e.val;
                    break;
                case 0x21:
                case 0x22:
                case 0x23:
                case 0x24:
                    bg[e.reg - 0x21] = e.val;
                    wr[cyc] |= 2 << (e.reg - 0x21);
                    bgWritten = true;
                    break;
                case 0x40:
                    bank = e.val << 8;
                    break;
            }
        }
        nextEv = (ev < numEvents) ? events[ev].cycle : 0xff;
    };
    auto applyEvents = [&](uint8_t cyc) __attribute__((always_inline)) {
        if (cyc >= nextEv) {
            takeEvents(cyc);
        }
    };
    // g-access: the graphics fetch for column k, in cycle 16 + k. A bad line
    // that starts part way through the line puts the VIC in the display state
    // only after this cycle's fetch, so the first column it fetches is the
    // one in the cycle after the write. VICE counts 35 fetches for a write
    // in cycle 19.
    auto gAccess = [&](uint8_t k) __attribute__((always_inline)) {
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
    };
    // BA for the matrix fetches, in cycles 12 to 54 but 14. The first three
    // cycles after it drops, the CPU still has the bus and the VIC reads $ff,
    // with the colour nibble of whatever the CPU is fetching.
    auto baCheck = [&](uint8_t cyc) __attribute__((always_inline)) {
        if (bad) {
            if (!baLow) {
                baLow   = true;
                baSince = cyc;
            }
        } else {
            baLow = false;
        }
    };
    // c-access, in cycles 15 to 54.
    auto cAccess = [&](uint8_t cyc) __attribute__((always_inline)) {
        if (baLow && (ml < 40)) {
            if (cyc - baSince < 3) {
                matrixLine[ml] = 0xff;
                colorLine[ml]  = bus & 0x0f;
            } else {
                uint16_t v     = vc & 0x3ff;
                matrixLine[ml] = vicRead(bank, ((d018 & 0xf0) << 6) | v);
                colorLine[ml]  = colormap[v] & 0x0f;
            }
        }
    };
    uint8_t cyc = 1;
    for (; cyc <= 10; cyc++) {
        applyEvents(cyc);
        if (bad) {
            displaystate = true;
        }
    }
    // Cycle 11.
    applyEvents(cyc);
    if (bad) {
        displaystate = true;
    }
    baLow = false;
    // Cycles 12 and 13.
    for (cyc = 12; cyc <= 13; cyc++) {
        applyEvents(cyc);
        if (bad) {
            displaystate = true;
        }
        baCheck(cyc);
    }
    // Cycle 14. BA stays as it was if this is not a bad line.
    applyEvents(cyc);
    vc = vcbase;
    if (bad) {
        displaystate = true;
        rc           = 0;
        if (!baLow) {
            baLow   = true;
            baSince = cyc;
        }
    }
    // Cycle 15.
    cyc = 15;
    applyEvents(cyc);
    if (bad) {
        displaystate = true;
    }
    baCheck(cyc);
    ml = 0;
    cAccess(cyc);
    modeAt[0] = mode;
    // Cycle 16.
    cyc = 16;
    applyEvents(cyc);
    gAccess(0);
    if (bad) {
        displaystate = true;
    }
    baCheck(cyc);
    cAccess(cyc);
    modeAt[1] = mode;
    // Cycles 17 to 54: all of it. The column fetched in cycle n is drawn in
    // cycle n+1, with the mode, colours and fine scroll of that cycle.
    for (cyc = 17; cyc <= 54; cyc++) {
        applyEvents(cyc);
        if (cyc <= 18) {
            csel[cyc - 17] = d016 & 8;
        }
        gAccess(cyc - 16);
        if (bad) {
            displaystate = true;
        }
        baCheck(cyc);
        cAccess(cyc);
        modeAt[cyc - 15] = mode;
        xs[cyc - 17]     = fine;
        memcpy(bgAt[cyc - 17], bg, sizeof(bg));
    }
    // Cycle 55: the last g-access, and BA left as it is.
    applyEvents(cyc);
    gAccess(39);
    if (bad) {
        displaystate = true;
    }
    modeAt[40] = mode;
    xs[38]     = fine;
    memcpy(bgAt[38], bg, sizeof(bg));
    // Cycles 56 and 57; the last fine scroll is that of 56.
    for (cyc = 56; cyc <= 57; cyc++) {
        applyEvents(cyc);
        csel[cyc - 54] = d016 & 8;
        if (bad) {
            displaystate = true;
        }
        modeAt[cyc - 15] = mode;
        if (cyc == 56) {
            xs[39] = fine;
        }
        memcpy(bgAt[cyc - 17], bg, sizeof(bg));
    }
    // Cycle 58.
    applyEvents(cyc);
    if (bad) {
        displaystate = true;
    }
    modeAt[43] = mode;
    memcpy(bgAt[41], bg, sizeof(bg));
    if (rc == 7) {
        vcbase       = vc;
        displaystate = false;
    }
    if (bad || displaystate) {
        displaystate = true;
        rc           = (rc + 1) & 7;
    }
    // Cycles 59 to 63.
    for (cyc = 59; cyc <= 63; cyc++) {
        applyEvents(cyc);
        if (bad) {
            displaystate = true;
        }
    }

    sideBorder(csel[0], csel[1], csel[2], csel[3]);
    if (!verticalBorder) {
        vbufNow = chr[39];
    }
    const uint16_t* c = tftColorFromC64ColorArr;
    if (!visible) {
        return;
    }
    memset(spritedatacollBuf, false, sizeof(spritedatacollBuf));
    // XSCROLL pushes the last column's first pixels past the window's right
    // edge, where an opened side border shows them.
    uint16_t end = 320 + xs[39];
    overflow     = xs[39];
    uint8_t src[328];
    memset(src, 0, sizeof(src));  // $d021 left of a scrolled first column
    pixelSequencer(src, end, gfx, chr, col, xs, modeAt, !modeWritten);
    // A pixel with a colour of its own (SRC_COLOUR) maps straight to the
    // palette; the others take background register 0 to 3 as it was in the
    // cycle the pixel is drawn in. One table for both, the background part
    // filled in again for each eight pixels.
    // Without a background write in the line, it is filled in only once.
    // Eight pixels at a time, unrolled, as most of a line is whole eights.
    uint16_t pal[32];
    memcpy(pal + SRC_COLOUR, c, 16 * sizeof(uint16_t));
    auto bgColours = [&](uint8_t g) __attribute__((always_inline)) {
        const uint8_t* now = bgAt[g];
        pal[0]             = c[now[0] & 15];
        pal[1]             = c[now[1] & 15];
        pal[2]             = c[now[2] & 15];
        pal[3]             = c[now[3] & 15];
    };
    auto eight = [&](uint16_t x) __attribute__((always_inline)) {
        const uint8_t* s = src + x;
        uint16_t*      r = row + x;
        r[0]             = pal[s[0]];
        r[1]             = pal[s[1]];
        r[2]             = pal[s[2]];
        r[3]             = pal[s[3]];
        r[4]             = pal[s[4]];
        r[5]             = pal[s[5]];
        r[6]             = pal[s[6]];
        r[7]             = pal[s[7]];
    };
    uint16_t whole = end & ~7;
    bgColours(1);
    for (uint16_t x = 0; x < whole; x += 8) {
        if (bgWritten) {
            bgColours((x >> 3) + 1);
        }
        eight(x);
    }
    if (bgWritten) {
        bgColours((whole >> 3) + 1);
    }
    for (uint16_t x = whole; x < end; x++) {
        row[x] = pal[src[x]];
    }
    // A colour register written in a cycle changes the picture from the
    // second pixel of that cycle's eight on; the first was settled a cycle
    // earlier. On the 6569 it keeps the old colour, on the 8565 it shows
    // light grey if it used the register just written (VICE,
    // vicii-draw-cycle.c, draw_colors_6569() and draw_colors_8565()).
    if (bgWritten) {
        for (uint16_t x = 0; x < end; x += 8) {
            uint8_t v = src[x];
            if (!(v & SRC_COLOUR) && (wr[(x >> 3) + 18] & (2 << v))) {
                row[x] = c[newVic ? 0x0f : (bgAt[x >> 3][v] & 15)];
            }
        }
    }
    edges38(row);
}
