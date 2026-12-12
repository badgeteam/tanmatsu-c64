#pragma once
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
#include <atomic>
#include <cstdint>
#include <cstring>
#include "ConfigDisplay.h"
#include "esp_attr.h"
#include "sid/sid.hpp"

class VIC {
   private:
    uint8_t*      ram;
    SID*          sid;
   public:
    // The picture handed to the display: 400 by 240, raster lines 31 to 270
    // and 40 pixels either side of the 320 by 200 display window, which is
    // what fills an 800 by 480 panel at twice the size. The border and
    // anything shown in it once it is opened are drawn here as well.
    static const uint16_t FRAME_W    = 400;
    static const uint16_t FRAME_H    = 240;
    static const uint16_t WIN_X      = 40;
    static const uint16_t WIN_Y      = 20;
    static const uint16_t ROW        = FRAME_W;
    static const uint16_t FIRST_LINE = 0x33 - WIN_Y;

   private:
    // The picture is drawn into one of three buffers and shown from another,
    // so the display never copies a frame the emulation is still drawing.
    // The display runs on the other core, released by the same timer tick as
    // the emulation; copying the one buffer both used tore the picture
    // whenever the emulation drew the top of the next frame during the copy,
    // or had not finished this one. The third buffer holds the newest
    // finished frame, so neither side ever waits for the other: the
    // emulation swaps it with the one it has just finished, the display with
    // the one it has just shown.
    uint16_t*             frames[3]  = {};
    uint8_t               backFrame  = 0;  // being drawn: the emulation's
    uint8_t               shownFrame = 1;  // being copied: the display's
    // The newest finished frame, with FRESH_FRAME set until the display has
    // taken it.
    static const uint32_t FRESH_FRAME = 4;
    std::atomic<uint32_t> readyFrame{2};
    void                  publishFrame();
    // The buffer being drawn, frames[backFrame].
    uint16_t* frame;
    // The display window inside frame: row y, column x is bitmap[y * ROW + x].
    uint16_t* bitmap;
    // Indexed by the pixel's X in the window, -40 to 359.
    // The sprites collide with each other all along the line, not only in
    // the part of it drawn, so by beam position. A sprite that runs on past
    // the end of the line meets those that start the next one: what it left
    // past 504 is carried into the next line (VICE's spritegap).
    uint8_t   spritespritecoll[504 + 48];
    uint8_t   spriteCollCarry[48];
    bool      spriteCollDrawn = false;
    bool      spritedatacollBuf[FRAME_W];
    // Where a skipped frame draws a line's graphics, only to find the
    // sprite-data collisions against them. Not the framebuffer: that still
    // holds the last frame drawn, sprites and all, and is on show.
    uint16_t  collideRow[FRAME_W];
    bool*     spritedatacoll   = spritedatacollBuf + WIN_X;
    void      drawIdleRow(uint16_t* row);
    uint8_t       startbyte;
    ConfigDisplay configDisplay;

    inline void drawByteStdData(uint8_t data, uint32_t& idx, uint16_t& xp, uint16_t col, uint16_t bgcol, uint8_t dx)
        __attribute__((always_inline));
    inline void drawByteMCData(uint8_t data, uint32_t& idx, uint16_t& xp, uint16_t* tftColArr, bool* collArr,
                               uint8_t dx) __attribute__((always_inline));
    inline void shiftDx(uint8_t dx, uint16_t bgcol, uint32_t& idx) __attribute__((always_inline));
    inline void drawOnly38ColsFrame(uint32_t tmpidx) __attribute__((always_inline));
    inline void drawStdCharModeInt(uint8_t* screenMap, uint16_t bgcol, uint8_t row, uint8_t dx, uint16_t& xp,
                                   uint16_t idxmap, uint32_t& idx) __attribute__((always_inline));
    // The character modes, and the colours of the bitmap modes, come from
    // the 40 c-accesses of the last bad line, as the VIC buffers them, not
    // from the screen RAM as it is now: the CPU can change that, or $d018
    // can point elsewhere, before the next bad line.
    void        drawStdCharMode(uint8_t* screenMap, uint8_t bgColor, uint8_t line, uint8_t dx, uint8_t rcline);
    inline void drawExtBGColCharModeInt(uint8_t* screenMap, uint8_t* bgColArr, uint8_t row, uint8_t dx, uint16_t& xp,
                                        uint16_t idxmap, uint32_t& idx) __attribute__((always_inline));
    void        drawExtBGColCharMode(uint8_t* screenMap, uint8_t* bgColArr, uint8_t line, uint8_t dx, uint8_t rcline);
    inline void drawMCCharModeInt(uint8_t* screenMap, uint16_t bgcol, uint16_t* tftColArr, uint8_t row, uint8_t dx,
                                  uint16_t& xp, uint16_t idxmap, uint32_t& idx) __attribute__((always_inline));
    void        drawMCCharMode(uint8_t* screenMap, uint8_t bgColor1, uint8_t bgColor2, uint8_t bgColor3, uint8_t line,
                               uint8_t dx, uint8_t rcline);
    inline void drawMCBitmapModeInt(uint8_t* multicolorBitmap, uint8_t* colorMap1, uint16_t* tftColArr, uint16_t cidx,
                                    uint16_t mcidx, uint8_t row, uint8_t dx, uint16_t& xp, uint32_t& idx)
        __attribute__((always_inline));
    void        drawMCBitmapMode(uint8_t* multicolorBitmap, uint8_t* colorMap1, uint8_t backgroundColor, uint8_t line,
                                 uint8_t dx, uint16_t vcline, uint8_t rcline);
    inline void drawStdBitmapModeInt(uint8_t* hiresBitmap, uint8_t* colorMap, uint16_t hiidx, uint16_t& colidx,
                                     uint8_t row, uint8_t dx, uint16_t& xp, uint32_t& idx)
        __attribute__((always_inline));
    void        drawStdBitmapMode(uint8_t* hiresBitmap, uint8_t* colorMap, uint8_t line, uint8_t dx, uint16_t vcline,
                                  uint8_t rcline);
    void        drawIdleMode(uint8_t bgColor, uint8_t line, uint8_t dx, bool ecm, bool bmm, bool mcm);
    void        drawBlackLine(uint8_t line);
    void drawSpriteLine(uint8_t bitnr, int16_t xpos, uint16_t* row, const uint8_t* data, bool multicolour, bool wide,
                        bool behind, uint8_t color, uint8_t color01, uint8_t color11, int16_t at, int16_t halt);
    template <bool ROW, bool BEHIND>
    void drawSpriteRuns(uint8_t bitnr, int16_t xpos, uint16_t* row, uint32_t bits, bool multicolour, bool wide,
                        const uint16_t* colors, int16_t at, int16_t halt);

    // row is the line's display window origin, so the border is at -40.
    void    drawSprites(uint16_t* row);
    void    advanceSprites();

    // Each sprite as the VIC tracks it, one bit per sprite in the masks:
    // whether it is fetching data (DMA) and showing it, the flip-flop that
    // decides whether MCBASE moves on in cycle 16, and the data counters.
    // Writing $d017 part way through a line is what stretches or crunches a
    // sprite, so its writes are kept with their cycle like the others.
    // Frodo, src/VIC_SC.cpp; Christian Bauer's VIC article, section 3.8.1.
    uint8_t spDma = 0, spDisp = 0, spAdv = 0;
    uint8_t mcbase[8] = {}, mc[8] = {};
    uint8_t spData[8][3] = {};
    // spData as it was in the line before: sprites 3 to 7 fetch at the start
    // of the line, so up to their fetch they still show this.
    uint8_t spDataBefore[8][3] = {};
    struct SpriteEvent {
        uint8_t cycle;
        uint8_t val;
    };
    static const uint8_t MAXSPEVENTS = 16;
    SpriteEvent spEvents[MAXSPEVENTS];
    uint8_t     numSpEvents = 0;
    uint8_t     startd017   = 0;
    // $d017 as cycle 63 left it, for a write carried into the next line.
    uint8_t     d017AtEnd   = 0;
    uint8_t     dmaCheckY[8]   = {};
    uint8_t     dmaCheckEnable = 0;
    bool        dmaCheckKept   = false;
    // The same as cycle 55 saw them.
    uint8_t     dmaCheckY55[8]   = {};
    uint8_t     dmaCheckEnable55 = 0;
    bool        dmaCheckKept55   = false;
    uint8_t     dmaStartMask(uint8_t y, uint8_t& lateOnly) const;
    // dmaStartMask() for this line, and spriteFetchTail(), worked out once
    // and kept until something they depend on changes: the next line, a
    // write to a Y register or $d015 (noteSpriteDmaWrite()), and for the
    // second the sequencer moving on (advanceSprites()). Several callers ask
    // for them in every line.
    uint8_t         dmaStarts(uint8_t& lateOnly) const;
    mutable uint8_t dmaStart       = 0;
    mutable uint8_t dmaLate        = 0;
    mutable bool    dmaStartValid  = false;
    mutable uint8_t fetchTail      = 0;
    mutable bool    fetchTailValid = false;
    uint8_t     lateStart = 0;  // sprites whose DMA only cycle 56 started

    // Writes made this line to the registers that place, size and colour a
    // sprite, with the cycle each takes effect from, and those registers as
    // they were before the first of them. A sprite is drawn with the values
    // it had when the beam reached its X, not those left at the end of the
    // line: a demo moves a sprite on once it has been shown.
    struct SpriteRegWrite {
        uint8_t cycle;
        uint8_t reg;
        uint8_t val;
    };
    static const uint8_t MAXSPREGWRITES = 32;
    SpriteRegWrite       spRegWrites[MAXSPREGWRITES];
    uint8_t              numSpRegWrites = 0;
    uint8_t              startSpRegs[0x2f];
    static int16_t       writeBeam(uint8_t cycle);
    int16_t              spriteTrigger(uint8_t nr, int16_t from);
    void                 drawSpriteAt(uint8_t nr, int16_t at, uint16_t* row, const uint8_t* data);
    static int16_t       spriteHaltPixel(uint8_t nr, int16_t at);
    uint8_t              displayNext() const;
    static bool          spriteHalted(uint8_t nr, int16_t at);
    int16_t              firstTrigger(uint8_t nr, int16_t from);
    void                 drawSpriteSplit(uint8_t nr, int16_t at, uint16_t* row, const uint8_t* data);
    // A sprite colour register as it shows in the eight pixels of one cycle:
    // the screen colour of the first of them and of the other seven.
    struct SpriteColour {
        uint8_t  cyc   = 0xff;
        uint16_t first = 0;
        uint16_t rest  = 0;
    };
    void                 spriteColourAt(uint8_t reg, uint8_t cyc, SpriteColour& cache) const;
    void                 drawLateSprites();
    void                 raiseCollisions();
    // Sprite collisions count into the registers by where in the line they
    // happen, so that a read of $d01e during the line takes the ones before
    // it and leaves the rest, by beam position.
    uint8_t*             ssOut      = &vicreg[0x1e];
    int16_t              ssFrom     = 0;
    int16_t              ssTo       = 0x7fff;
    int16_t              ssReadBeam = 0;
    bool                 probing    = false;
    // The first beam position a collision was found at, for
    // firstSpriteSpriteBeam().
    int16_t              ssFirst    = 0x7fff;
    // The collision registers as the line's sprites began to be drawn. The
    // interrupt is raised only when one of them goes from empty to not (VICE,
    // vicii-cycle.c).
    uint8_t              ssBefore   = 0;
    uint8_t              sdBefore   = 0;
    void                 collideSS(uint8_t bits, int16_t b)
    {
        if ((b >= ssFrom) && (b < ssTo)) {
            *ssOut |= bits;
            if (b < ssFirst) {
                ssFirst = b;
            }
        }
    }
    // The same for the sprite-background collisions and $d01f.
    uint8_t*             sdOut      = &vicreg[0x1f];
    int16_t              sdFrom     = 0;
    int16_t              sdTo       = 0x7fff;
    int16_t              sdReadBeam = 0;
    void                 collideSD(uint8_t bits, int16_t b)
    {
        if ((b >= sdFrom) && (b < sdTo)) {
            *sdOut |= bits;
        }
    }
    void                 drawGraphics(uint8_t dline, uint8_t d011);
    struct LateSprite {
        uint8_t nr;
        int16_t at;
    };
    LateSprite           lateSprites[16];
    uint8_t              numLateSprites = 0;
    uint16_t*            lateRow        = nullptr;

    // The cycle exact path for a line on which the display registers were
    // written while the VIC was fetching. See drawRasterline().
    void        drawLineByCycles(bool visible, uint16_t* row);
    void        edges38(uint16_t* row);
    void        drawZeroRow(uint16_t* row);
    void        fillOpenSide(uint16_t* full, uint16_t from, uint16_t n, uint8_t vbuf);
    // The last character byte the VIC read inside the window, as of the end
    // of this line and of the one before: what the side borders see.
    uint8_t     vbufNow    = 0;
    // The window's row before the sprites, while drawSprites() needs it.
    uint16_t        gfxRowBuf[FRAME_W];
    const uint16_t* gfxRow = nullptr;
    uint8_t     vbufBefore = 0;
    void        pixelSequencer(uint8_t* src, uint16_t end, const uint8_t* gfx, const uint8_t* chr, const uint8_t* col,
                               const uint8_t* xs, const uint8_t* modeAt, bool modeFixed);
    uint8_t     overflow = 0;  // pixels of the last column past the window
    void        borderFromEvents();
    void        paintBorder(uint16_t* full, uint16_t from, uint16_t n, uint16_t border);
    inline uint8_t vicRead(uint16_t bank, uint16_t addr) __attribute__((always_inline));
    // The 4K of ROM the VIC sees instead of RAM, and where: an address
    // (bank included) with (address & romMask) == romMatch reads
    // romBase[address & $fff]. That is the character ROM at $1000 and $9000,
    // or with an Ultimax cartridge ROMH at $3000 of every bank. One compare,
    // as the character ROM alone took.
    const uint8_t* romBase  = nullptr;
    uint16_t       romMask  = 0x7000;
    uint16_t       romMatch = 0x1000;
    static const uint8_t SRC_COLOUR = 0x10;
    void        fetchMatrixLine();
    bool        lpLow  = false;  // the light pen line is held low
    bool        lpDone = false;  // it has latched this frame
    bool        lpFrameStarted = false;  // a write past line 311 began the frame
    bool        lpFramePending = false;  // line 0 has begun, cycle 3 not yet
    void        lightPenFrameStart();
    void        lightPenTrigger(uint16_t line, uint8_t cycle, bool retrigger);
    bool        verticalBorder = true;  // this line, as the left border check saw it
    bool        vBorderFF      = true;  // the flip-flop, carried to the next line
    bool        verticalBorderFor(uint16_t line);

    // The main border flip-flop. The right edge sets it, in cycle 56 for 38
    // columns or 57 for 40, and the left edge of the next line clears it, in
    // cycle 18 or 17, unless the vertical border is on. Switching to 38
    // columns in between the two right edges means neither sets it: the side
    // border is open. hBorderLeft and hBorderRight are what this line shows of
    // it inside the 320 pixels. Frodo, src/VIC_SC.cpp, cycles 17, 18, 56, 57.
    bool hBorderFF    = true;
    bool hBorderLeft  = false;
    bool hBorderRight = false;
    // Whether the side border is drawn left of the window, as the flip-flop
    // stood when the line began, and right of it, as the line left it.
    bool hBorderWhole = false;
    bool sideLeft  = true;
    bool sideRight = true;
    void sideBorder(bool csel17, bool csel18, bool csel56, bool csel57);

    // The 40 screen codes and colours fetched on the last bad line, the VIC's
    // own line buffer. A line that is not a bad line draws from it, and so do
    // the columns of a DMA delayed line that come before the fetch begins.
    uint8_t matrixLine[41];
    uint8_t colorLine[41];

   public:
    // Writes to the registers that shape the display, with the cycle of the
    // raster line (1..63, as Frodo counts) from which the VIC sees each one.
    // Reg 0x40 stands for the bank, from CIA 2; its values are vicmem >> 8.
    struct LineEvent {
        uint8_t cycle;
        uint8_t reg;
        uint8_t val;
        uint8_t bus;  // colour nibble on the bus, for a DMA delayed fetch
    };
    static const uint8_t MAXEVENTS = 64;
    LineEvent            events[MAXEVENTS];
    uint8_t              numEvents;
    bool                 lateEvent;  // a write at cycle 12 or later
    // A late write that changes the window part way across: anything but a
    // background colour written outside cycles 18 to 57. Only such a line
    // needs drawing cycle by cycle.
    bool                 windowEvent;
    static bool          changesWindow(uint8_t cycle, uint8_t reg);
    void                 windowColours(uint8_t* bg) const;
    bool                 windowFastPathOk() const;
    // For writes carried over from the line before: each one's register value
    // before it.
    uint8_t              carriedFrom[MAXEVENTS];
    uint8_t              carryLateEvents();
    void                 setStartValue(uint8_t reg, uint8_t val);
    // Register values as the line began, for replaying the events in order.
    uint8_t              startd011, startd016, startd018;
    uint8_t              startbg[4];
    uint8_t              startborder = 0;
    // The border colour across this line's row, when $d020 was written in it.
    bool                 borderVaries = false;
    bool                 borderEvent  = false;
    uint16_t             borderPix[FRAME_W];
    uint16_t             startvicmem;
    void                 recordWrite(uint8_t cycle, uint8_t reg, uint8_t val, uint8_t bus);
    // The bad line condition for the current raster line and register state,
    // as Frodo's is_bad_line (src/VIC_SC.cpp).
    bool badLineCondition() const;
    // What the VIC reads in the first half of cycle 1 to 63 of the current
    // line, as it is left on the data bus: VICE's vicii_read_phi1(). The I/O
    // areas with nothing in them read it, and so does the top half of the
    // colour RAM.
    uint8_t phi1Byte(uint8_t cycle);
    bool nextLineBad() const;
    bool rasterCompareMatches(uint16_t line) const;
    bool rasterCompareMatchesWith(uint16_t line, uint8_t d011, uint8_t d012) const;
    // A write already decided the compare for the first cycle of the next line.
    bool compareDone = false;
    void raiseRasterIrq();
    void lightPenLine(bool low, uint16_t line, uint8_t cycle);

    // profiling info
    uint8_t cntRefreshs;
    // The same, never reset: the display side's own count.
    uint32_t refreshes = 0;
    // Frames the emulation has drawn and left undrawn, from its side.
    std::atomic<uint32_t> framesDrawn{0};
    std::atomic<uint32_t> framesSkipped{0};
    // The finished frame on show. Display side only: refresh() swaps it.
    const uint16_t* shownPicture() const { return frames[shownFrame]; }
    // Set for a frame the emulation has no time to draw: the VIC still
    // fetches and counts as ever, but no pixel is written.
    bool    skipDraw = false;
    // The program has read $d01e or $d01f, or enabled a collision interrupt.
    // Until it has, nothing can see a collision, and a frame that is not
    // drawn need not look for them.
    bool    collisionsWatched = false;
    uint8_t skipRun  = 0;  // frames skipped in a row

    uint8_t* colormap;
    uint8_t* charset;
    uint8_t* chrom;
    // With an Ultimax cartridge, the 4K the VIC sees at $3000-$3fff of every
    // bank: the upper half of ROMH. It then sees no character ROM either.
    // nullptr otherwise. Set with setUltimaxRom().
    uint8_t* ultimaxRom = nullptr;
    void     setUltimaxRom(uint8_t* rom);

    uint8_t   vicreg[0x40];
    // The 8565 of a C64C rather than the 6569: a colour register written
    // mid-line shows a light grey pixel. The machine is a C64C, with an 8580
    // SID, so this is the default.
    bool      newVic = true;
    uint8_t   latchd011;
    uint8_t   latchd012;
    uint16_t  vicmem;
    uint16_t  bitmapstart;
    uint16_t  screenmemstart;
    uint16_t  rasterline;
    // The VIC's own fetch counters, named the way Frodo names them (src/VIC.h:
    // vc, vc_base, rc, display_state). VC is the index into the screen matrix
    // and colour RAM, VCBASE the value it is reloaded from at the start of
    // every raster line, RC the row within the character. They are the only
    // thing YSCROLL is allowed to move: a bad line resets RC and pulls the VIC
    // out of the idle state, and a demo that keeps the bad line from firing
    // freezes both, which is what stretches the last row down the screen.
    uint16_t  vc;
    uint16_t  vcbase;
    uint8_t   rc;
    bool      displaystate;
    bool      badlinesenabled;
    // DEN was set in cycle 1 of line $30, though a write since has
    // changed it: see CPUC64::setMem().
    bool      denBeforeWrite = false;
    // badlinesenabled as the line began. In line $30 a write that sets DEN
    // turns bad lines on from its own cycle: drawLineByCycles().
    bool      badlinesAtStart = false;
    uint8_t   syncd020;
    bool      screenblank;
    uint16_t* bordercolors;

    VIC();
    // The sprites whose data the VIC fetches at the start of this line (3 to
    // 7, set up in cycle 58 of the line before) and at its end (0 to 2 now,
    // 3 to 7 for the next line). The second is a prediction made as the line
    // starts, from the state the sprites are in then.
    uint8_t spriteFetchHead() const { return spDma; }
    // Reads $d01e during the line: what the line has collided before beam
    // position `to`, and the register, which the read clears.
    uint8_t readSpriteSpriteCollisions(int16_t to);
    // Reads $d01f during the line, the same way.
    uint8_t readSpriteDataCollisions(int16_t to);
    // The sprite-sprite collisions of this line from the last read of $d01e
    // up to beam position `to`, found without drawing.
    uint8_t probeSpriteSprite(int16_t to);
    // The beam position of the first sprite-sprite collision in the line
    // after the last read of $d01e, or 0x7fff if there is none.
    int16_t firstSpriteSpriteBeam();
    // Whether only cycle 56's check starts sprite 0's DMA in this line.
    bool    spriteZeroLateStart() const
    {
        uint8_t late;
        dmaStarts(late);
        return !(spDma & 1) && (late & 1);
    }
    uint8_t spriteFetchTail() const;
    // The same for the end of the next line, predicted from the state the
    // sprites are in now and the registers as they stand.
    uint8_t spriteFetchTailNext() const;
    // Cycles 55 and 56 compare each sprite's Y with the line to start its
    // DMA, and either can start it. A multiplexer moves the sprites while the
    // line runs, so a write before then counts, and one after must not: call
    // this before storing a Y register or $d015 written at `cycle`, and the
    // values each comparison saw are kept.
    void    noteSpriteDmaWrite(uint8_t cycle)
    {
        // The register is about to change.
        dmaStartValid  = false;
        fetchTailValid = false;
        if ((cycle > 55) && !dmaCheckKept55) {
            for (uint8_t i = 0; i < 8; i++) {
                dmaCheckY55[i] = vicreg[0x01 + i * 2];
            }
            dmaCheckEnable55 = vicreg[0x15];
            dmaCheckKept55   = true;
        }
        if ((cycle > 56) && !dmaCheckKept) {
            for (uint8_t i = 0; i < 8; i++) {
                dmaCheckY[i] = vicreg[0x01 + i * 2];
            }
            dmaCheckEnable = vicreg[0x15];
            dmaCheckKept   = true;
        }
    }
    void    recordSpriteYExpand(uint8_t cycle, uint8_t val);
    // Call before storing val, so the value it replaces can be kept.
    void    recordSpriteReg(uint8_t cycle, uint8_t reg, uint8_t val);
    void           initVarsAndRegs();
    void           initLCDController();
    void           init(uint8_t* ram, uint8_t* charrom, SID* sid);
    void           refresh(bool refreshframecolor);
    uint8_t        nextRasterline();
    void           drawRasterline();
    DisplayDriver* getDriver()
    {
        return configDisplay.displayDriver;
    }
#ifdef HOST_BUILD
    // For vic_test: the graphics sequencer on its own, and with
    // sequencerPerPixel set, without its short cuts, for its answer to be
    // compared against.
    bool sequencerPerPixel = false;
    void runPixelSequencer(uint8_t* src, bool* fg, uint16_t end, const uint8_t* gfx, const uint8_t* chr,
                           const uint8_t* col, const uint8_t* xs, const uint8_t* modeAt, bool modeFixed)
    {
        memset(spritedatacoll, 0, 41 * 8);
        pixelSequencer(src, end, gfx, chr, col, xs, modeAt, modeFixed);
        memcpy(fg, spritedatacoll, 41 * 8);
    }
#endif
};
