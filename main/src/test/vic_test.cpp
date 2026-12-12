/*
 Copyright (C) 2025 Konsool 64 contributors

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

// What the VIC actually puts on the screen.
//
// Everything else that checks the VIC compares one build against another and
// can only say "this changed". That catches a regression and says nothing
// about whether either picture was right, which is how a wrong charset can
// survive every gate. These tests set the machine up by hand and assert the
// pixels from the chip's own rules instead.
//
// They assert structure, not colour: which pixels carry the foreground value
// and which the background. That is independent of the palette, so a change to
// the colour table cannot make a correct renderer look broken.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "HeadlessDisplay.hpp"
#include "VIC.hpp"
#include "sid/sid.hpp"

// The character ROM is not in the repo any more, and these tests only compare
// the VIC's pixels against the glyphs they were given, so any varied data does.
// Filled in by fillCharset() before the first Machine is built.
unsigned char charset_rom[4096];

static void fillCharset()
{
    for (size_t i = 0; i < sizeof(charset_rom); i++) {
        charset_rom[i] = static_cast<unsigned char>((i * 37 + (i >> 3) * 11) ^ 0x5a);
    }
    // Space is blank, as in the real ROM. testEveryColumnIsFetched() reads the
    // background from it.
    memset(charset_rom + 0x20 * 8, 0, 8);
}

static int checks   = 0;
static int failures = 0;

#define CHECK(cond, ...)                     \
    do {                                     \
        checks++;                            \
        if (!(cond)) {                       \
            failures++;                      \
            printf("  FAIL: ");              \
            printf(__VA_ARGS__);             \
            printf("\n");                    \
        }                                    \
    } while (0)

static uint8_t ram[65536];
static uint8_t sidregs[32];

// drawRasterline writes screen row (rasterline - 0x33), so this is the raster
// line that lands on row 0 of the picture: the first line of the 25 row
// display window.
static const int FIRST_LINE = 0x33;

struct Machine {
    VIC vic;
    SID sid;

    Machine()
    {
        memset(ram, 0, sizeof(ram));
        memset(sidregs, 0, sizeof(sidregs));
        // A no-op sink rather than nullptr: raster_line() calls the callback
        // without checking it.
        sid.init(sidregs, [](int16_t*, size_t) {}, 8580);
        vic.init(ram, charset_rom, &sid);
        vic.initVarsAndRegs();

        // Standard text mode, screen at $0400, charset from the character ROM,
        // 25 rows and 40 columns, display enabled, YSCROLL at its default 3.
        vic.vicreg[0x11]    = 0x1b;
        vic.vicreg[0x16]    = 0x08;
        vic.vicreg[0x18]    = 0x15;
        vic.vicreg[0x20]    = 0x0e;
        vic.vicreg[0x21]    = 0x06;
        vic.vicmem          = 0x0000;
        vic.screenmemstart  = 0x0400;
        vic.charset         = charset_rom;
        vic.screenblank     = false;
    }

    // Draws a whole frame, raster line 0 to 311, the way the emulation does.
    // It has to be the whole frame: the VIC carries VC, VCBASE and RC across
    // lines, and they are only set up from the top, so starting part way down
    // the screen leaves the counters in a state the hardware never reaches.
    // perLine is called before each line with the raster number, which is how
    // a test reprograms a register mid-screen.
    void drawFrame(void (*perLine)(VIC&, int) = nullptr)
    {
        // nextRasterline() starts each line: it is where line $30 samples DEN
        // for bad lines and where VCBASE is cleared at the top.
        vic.rasterline = 311;
        for (int r = 0; r < 312; r++) {
            vic.nextRasterline();
            if (perLine) perLine(vic, r);
            vic.drawRasterline();
        }
        // Hand the finished frame to the display, once, as the emulation does.
        vic.refresh(true);
    }

    // Read the picture the way the panel would: through the display driver,
    // after refresh() has handed the frame over. That exercises the real
    // output path rather than reaching into the VIC's own buffer.
    uint16_t px(int row, int col)
    {
        HeadlessDisplay* d = static_cast<HeadlessDisplay*>(vic.getDriver());
        return d->screen[(row + VIC::WIN_Y) * VIC::FRAME_W + VIC::WIN_X + col];
    }
};

// The eight pixels of one character cell on one row, as a bit pattern: a set
// bit means that pixel is not the background.
static uint8_t cellBits(Machine& m, int screenRow, int cell, uint16_t bg)
{
    uint8_t bits = 0;
    for (int i = 0; i < 8; i++) {
        if (m.px(screenRow, cell * 8 + i) != bg) bits |= (0x80 >> i);
    }
    return bits;
}

static void testStandardTextMode()
{
    printf("VIC: a character comes out as the bits in the character ROM\n");
    Machine m;

    // "A" is screen code 1, and light blue on whatever the background is.
    for (int i = 0; i < 40; i++) {
        ram[0x0400 + i]        = 0x01;
        m.vic.colormap[i]      = 0x0e;
    }
    m.drawFrame();

    // Row 0 of "A" is blank in the ROM, so its leftmost pixel is the
    // background colour: read it from there rather than assuming a palette.
    uint16_t bg = m.px(0, 0);

    bool anySet = false;
    for (int row = 0; row < 8; row++) {
        uint8_t want = charset_rom[0x01 * 8 + row];
        uint8_t got  = cellBits(m, row, 0, bg);
        if (want) anySet = true;
        CHECK(got == want, "row %d of 'A' drew %02x, the character ROM says %02x", row, got, want);
    }
    CHECK(anySet, "the glyph tested was blank on every row, the test proves nothing");
}

static void testEveryColumnIsFetched()
{
    printf("VIC: all forty columns come from consecutive screen memory\n");
    Machine m;

    // A different character in each cell, so a column drawn from the wrong
    // address shows up immediately.
    for (int i = 0; i < 40; i++) {
        ram[0x0400 + i]   = static_cast<uint8_t>(i + 1);
        m.vic.colormap[i] = 0x0e;
    }
    m.drawFrame();

    // Row 4 of the ROM's glyphs is where most characters have something.
    const int row = 4;
    // Take the background from a cell whose glyph row is empty, if there is
    // one; otherwise compare relative patterns only.
    uint16_t background = 0;
    bool     haveBg     = false;
    for (int c = 0; c < 40 && !haveBg; c++) {
        if (charset_rom[(c + 1) * 8 + row] == 0x00) {
            background = m.px(row, c * 8);
            haveBg     = true;
        }
    }
    CHECK(haveBg, "no empty glyph row to read the background from");
    if (!haveBg) return;

    int wrong = 0;
    for (int c = 0; c < 40; c++) {
        uint8_t want = charset_rom[(c + 1) * 8 + row];
        uint8_t got  = cellBits(m, row, c, background);
        if (got != want) wrong++;
    }
    CHECK(wrong == 0, "%d of 40 columns did not match the character ROM", wrong);
}

// The point of the badline model. With YSCROLL left alone the display advances
// a character row every eight lines; when a demo moves YSCROLL so the badline
// never comes, the VIC stops fetching and the row must not advance.
static void testRowAdvancesEveryEightLines()
{
    printf("VIC: the character row advances once every eight raster lines\n");
    Machine m;

    // Row 0 all "A", row 1 all "B", so which row is being drawn is readable
    // from the pixels.
    for (int i = 0; i < 40; i++) {
        ram[0x0400 + i]      = 0x01;  // A
        ram[0x0400 + 40 + i] = 0x02;  // B
        m.vic.colormap[i]      = 0x0e;
        m.vic.colormap[40 + i] = 0x0e;
    }
    m.drawFrame();

    uint16_t bg = m.px(0, 0);
    // Line 8 is the first line of the second character row, so it must show
    // row 0 of "B", not row 0 of "A" again.
    uint8_t want = charset_rom[0x02 * 8 + 0];
    uint8_t got  = cellBits(m, 8, 0, bg);
    CHECK(got == want, "line 8 drew %02x, expected row 0 of 'B' which is %02x", got, want);

    // And line 7 is still the last line of the first row.
    want = charset_rom[0x01 * 8 + 7];
    got  = cellBits(m, 7, 0, bg);
    CHECK(got == want, "line 7 drew %02x, expected row 7 of 'A' which is %02x", got, want);
}


// FLD: a demo moves YSCROLL every raster line so the bad line never fires. The
// VIC then stops fetching, RC freezes, VCBASE stops advancing and the display
// stretches. Before there were counters to freeze, YSCROLL only shifted the
// finished picture, so the row went on advancing regardless -- which is the
// whole reason this model exists.
static void testBadLineSuppressionStopsTheRow()
{
    printf("VIC: suppressing bad lines stops the character row advancing\n");
    Machine m;

    for (int i = 0; i < 40; i++) {
        ram[0x0400 + i]        = 0x01;  // A
        ram[0x0400 + 40 + i]   = 0x02;  // B
        m.vic.colormap[i]      = 0x0e;
        m.vic.colormap[40 + i] = 0x0e;
    }

    // Let the first character row start normally, then keep YSCROLL away from
    // the line the VIC actually compares against so no bad line can match
    // again: on every line from the second row on, YSCROLL is one more than
    // the raster line's low three bits.
    m.drawFrame([](VIC& v, int raster) {
        if (raster >= 0x3a) {
            v.vicreg[0x11] = static_cast<uint8_t>(0x18 | ((raster + 1) & 7));
        }
    });

    uint16_t bg   = m.px(0, 0);
    uint8_t  bRow = charset_rom[0x02 * 8 + 0];
    uint8_t  got  = cellBits(m, 8, 0, bg);

    CHECK(got != bRow, "line 8 drew row 0 of 'B' (%02x) even though no bad line fired, so the row advanced anyway",
          bRow);

    // And the first row, drawn before the suppression starts, must be intact:
    // this must not be a test that passes because the whole screen broke.
    uint8_t want = charset_rom[0x01 * 8 + 1];
    uint8_t r1   = cellBits(m, 1, 0, bg);
    CHECK(r1 == want, "row 1 of 'A' drew %02x before any suppression, expected %02x", r1, want);
}


// Sprites are positioned against the raster line and nothing else. YSCROLL
// scrolls the character display; there is no path from $d011 to the sprite
// sequencer. This one is here because there was such a path: the sprite Y
// comparison, the row of sprite data fetched and the row it was drawn on all
// took "rasterline + (vicreg[0x11] & 7) - 3", so every sprite moved when a
// demo scrolled the text. The default $d011 of $1b makes that term zero, which
// is why only demos ever noticed.
static void testSpritesIgnoreYScroll()
{
    printf("VIC: a sprite sits on the same lines whatever YSCROLL says\n");

    // Which screen rows a solid sprite covers, with YSCROLL set to yscroll.
    auto rowsCovered = [](int yscroll) {
        Machine m;
        // Solid 24x21 sprite: three bytes per row, all ones.
        for (int i = 0; i < 63; i++) ram[0x0800 + i] = 0xff;
        ram[0x0400 + 1016] = 0x20;  // sprite 0 data at $20 * 64 = $0800
        m.vic.vicreg[0x15] = 0x01;  // sprite 0 on
        m.vic.vicreg[0x00] = 0x40;  // x, minus the 24 pixel border offset
        m.vic.vicreg[0x01] = 0x60;  // y
        m.vic.vicreg[0x27] = 0x01;  // white
        m.vic.vicreg[0x11] = static_cast<uint8_t>(0x18 | (yscroll & 7));
        m.vic.vicreg[0x21] = 0x06;  // blue paper, and every cell is black ink,
        for (int i = 0; i < 1000; i++) m.vic.colormap[i] = 0x00;  // so only the
        m.drawFrame();                                            // sprite is white

        // Find the sprite by its own colour, not by "differs from the
        // background": changing YSCROLL changes how the characters are drawn
        // too, so anything looser measures the text rather than the sprite.
        const uint16_t white = HeadlessDisplay::colors[1];
        std::string    rows;
        for (int r = 0; r < 200; r++) {
            bool any = false;
            for (int c = 0; c < 320 && !any; c++) {
                if (m.px(r, c) == white) any = true;
            }
            rows += any ? '1' : '0';
        }
        return rows;
    };

    std::string at3 = rowsCovered(3);   // the default
    std::string at7 = rowsCovered(7);
    std::string at0 = rowsCovered(0);

    CHECK(at3.find('1') != std::string::npos, "the sprite did not appear at all, the test proves nothing");
    CHECK(at3 == at7, "moving YSCROLL from 3 to 7 moved the sprite");
    CHECK(at3 == at0, "moving YSCROLL from 3 to 0 moved the sprite");
}

// In the multicolour modes the bit pairs 00 and 01 are both background, and
// only 10 and 11 are foreground. That decides sprite priority and
// sprite-to-background collision. Calling 01 foreground hid sprites behind
// what should have been backdrop, and only in multicolour, which is why hires
// looked fine while multicolour did not.
static void testMulticolourZeroOneIsBackground()
{
    printf("VIC: bit pair 01 is background in multicolour, so a sprite shows through it\n");

    // Fill the screen with a character whose every bit pair is 01, put a solid
    // sprite over it with background priority, and see whether the sprite is
    // drawn. 01 is background, so it must be.
    Machine m;
    for (int i = 0; i < 8; i++) ram[0x0800 + i] = 0x55;  // 01 01 01 01
    for (int i = 0; i < 1000; i++) {
        ram[0x0400 + i]   = 0x00;   // character 0, whose glyph is the $55 above
        m.vic.colormap[i] = 0x0f;   // bit 3 set: this cell is multicolour
    }
    for (int i = 0; i < 63; i++) ram[0x0a00 + i] = 0xff;
    ram[0x0400 + 1016] = 0x28;      // sprite data at $28 * 64 = $0a00

    m.vic.vicreg[0x11] = 0x1b;
    m.vic.vicreg[0x16] = 0x18;      // multicolour text
    m.vic.vicreg[0x18] = 0x12;      // screen $0400, charset $0800
    m.vic.charset      = ram + 0x0800;
    m.vic.vicreg[0x22] = 0x02;
    m.vic.vicreg[0x23] = 0x03;
    m.vic.vicreg[0x15] = 0x01;      // sprite 0 on
    m.vic.vicreg[0x1b] = 0x01;      // sprite 0 BEHIND the foreground
    m.vic.vicreg[0x00] = 0x50;
    m.vic.vicreg[0x01] = 0x60;
    m.vic.vicreg[0x27] = 0x01;      // white
    m.drawFrame();

    // The sprite's colour must appear somewhere in the band it covers. If 01
    // counted as foreground the sprite would be hidden behind it everywhere.
    const uint16_t white = HeadlessDisplay::colors[1];
    int hits = 0;
    for (int r = 0; r < 200; r++)
        for (int c = 0; c < 320; c++)
            if (m.px(r, c) == white) hits++;
    CHECK(hits > 0, "a sprite with background priority was hidden by bit pair 01, which is not foreground");
}


// The foreground that hides a sprite with background priority, and that
// $d01f collides with, is where the graphics are drawn, XSCROLL included. The
// fast path shifted the pixels by XSCROLL but not that mask, so a sprite
// behind the text showed through the left XSCROLL pixels of every glyph and
// hid behind backdrop instead. The Lab's end logo has XSCROLL 7 and five
// sprites behind it, and came out torn.
static void testForegroundFollowsXScroll()
{
    printf("VIC: the foreground a sprite hides behind moves with XSCROLL\n");

    for (int dx = 0; dx < 8; dx++) {
        Machine m;
        // Every cell is character 0, whose glyph is its leftmost pixel only,
        // in black ink on blue.
        for (int i = 0; i < 8; i++) ram[0x0800 + i] = 0x80;
        for (int i = 0; i < 1000; i++) {
            ram[0x0400 + i]   = 0x00;
            m.vic.colormap[i] = 0x00;
        }
        for (int i = 0; i < 63; i++) ram[0x0a00 + i] = 0xff;
        ram[0x0400 + 1016] = 0x28;  // sprite data at $28 * 64 = $0a00

        m.vic.vicreg[0x16] = static_cast<uint8_t>(0x08 | dx);
        m.vic.vicreg[0x18] = 0x12;  // screen $0400, charset $0800
        m.vic.charset      = ram + 0x0800;
        m.vic.vicreg[0x15] = 0x01;  // sprite 0 on,
        m.vic.vicreg[0x1b] = 0x01;  // behind the foreground
        m.vic.vicreg[0x00] = 0x50;  // screen columns 56..79
        m.vic.vicreg[0x01] = 0x60;  // screen rows 45..65
        m.vic.vicreg[0x27] = 0x01;  // white
        m.drawFrame();

        // Under the sprite, the ink pixel of each cell, now at column 8n+dx,
        // stays black, and every other pixel is the white sprite.
        const uint16_t white = HeadlessDisplay::colors[1];
        const uint16_t black = HeadlessDisplay::colors[0];
        int            wrong = 0;
        for (int c = 56; c < 80; c++) {
            uint16_t want = ((c % 8) == dx) ? black : white;
            if (m.px(50, c) != want) wrong++;
        }
        CHECK(wrong == 0, "XSCROLL %d: %d of the 24 pixels under the sprite wrong", dx, wrong);
    }
}

// Multicolour text takes its four colours from four different places, and
// getting one of them from the wrong register is invisible until a demo uses
// it: 00 is the background, 01 is $d022, 10 is $d023 and 11 is the low three
// bits of colour RAM. Each pair is two pixels wide.
static void testMulticolourTextColours()
{
    printf("VIC: multicolour text takes 01 from $d022, 10 from $d023, 11 from colour RAM\n");
    Machine m;

    // One glyph byte covering all four pairs, in order: 00 01 10 11.
    for (int i = 0; i < 8; i++) ram[0x0800 + i] = 0x1b;
    for (int i = 0; i < 1000; i++) {
        ram[0x0400 + i]   = 0x00;
        m.vic.colormap[i] = 0x0f;  // bit 3 makes the cell multicolour, 7 is the colour
    }
    m.vic.charset      = ram + 0x0800;
    m.vic.vicreg[0x16] = 0x18;  // multicolour, 40 columns
    m.vic.vicreg[0x21] = 0x00;  // 00 -> black
    m.vic.vicreg[0x22] = 0x02;  // 01 -> red
    m.vic.vicreg[0x23] = 0x03;  // 10 -> cyan
    m.drawFrame();

    const uint16_t* pal  = HeadlessDisplay::colors;
    const uint16_t  want[4] = {pal[0], pal[2], pal[3], pal[7]};
    const char*     from[4] = {"$d021", "$d022", "$d023", "colour RAM"};

    for (int pair = 0; pair < 4; pair++) {
        // Two pixels per pair, so pair p covers columns 2p and 2p+1.
        for (int half = 0; half < 2; half++) {
            uint16_t got = m.px(0, pair * 2 + half);
            CHECK(got == want[pair], "multicolour pair %d pixel %d came out %04x, expected %04x from %s", pair, half,
                  got, want[pair], from[pair]);
        }
    }
}

// ECM and MCM set together is one of the VIC's invalid modes. The chip outputs
// black. Drawing nothing instead left whatever the previous frame had put in
// that row of the buffer, so an invalid mode showed a stale picture.
static void testInvalidModeIsBlack()
{
    printf("VIC: the invalid ECM+MCM mode outputs black, not the last frame\n");
    Machine m;

    // Draw a normal screenful first, so there is something to leave behind.
    // The VIC draws into three buffers in turn and none is cleared, so draw
    // it into every one of them: a buffer still zeroed from calloc is black
    // already, and drawing nothing into it would pass.
    for (int i = 0; i < 1000; i++) {
        ram[0x0400 + i]   = 0x01;
        m.vic.colormap[i] = 0x0e;
    }
    for (int f = 0; f < 3; f++) {
        m.drawFrame();
    }
    bool drewSomething = false;
    for (int c = 0; c < 320 && !drewSomething; c++)
        if (m.px(4, c) != m.px(4, 0)) drewSomething = true;
    CHECK(drewSomething, "the first frame drew nothing, so the test cannot show the second one replaced it");

    // Now the invalid combination: ECM in $d011 and MCM in $d016.
    m.vic.vicreg[0x11] = 0x5b;
    m.vic.vicreg[0x16] = 0x18;
    m.drawFrame();

    const uint16_t black = HeadlessDisplay::colors[0];
    int wrong = 0;
    for (int c = 0; c < 320; c++)
        if (m.px(4, c) != black) wrong++;
    CHECK(wrong == 0, "%d of 320 pixels on an invalid-mode line were not black", wrong);
}


// Hires bitmap takes both its colours from the video matrix byte and none from
// colour RAM: a set bit is the high nibble, a clear bit the low one. That is
// the one mode where colour RAM is not read at all.
static void testHiresBitmapColours()
{
    printf("VIC: hires bitmap takes both colours from the video matrix byte\n");
    Machine m;

    m.vic.vicreg[0x11] = 0x3b;      // bitmap mode, display on, 25 rows
    m.vic.vicreg[0x16] = 0x08;      // hires, 40 columns
    m.vic.bitmapstart  = 0x2000;
    m.vic.screenmemstart = 0x0400;

    ram[0x2000] = 0xaa;             // 1010 1010, alternating
    for (int i = 0; i < 1000; i++) {
        ram[0x0400 + i]   = 0x71;   // 7 where set, 1 where clear
        m.vic.colormap[i] = 0x0c;   // must be ignored entirely
    }
    m.drawFrame();

    const uint16_t* pal = HeadlessDisplay::colors;
    for (int x = 0; x < 8; x++) {
        bool     set  = (0xaa >> (7 - x)) & 1;
        uint16_t want = set ? pal[7] : pal[1];
        uint16_t got  = m.px(0, x);
        CHECK(got == want, "hires bitmap pixel %d came out %04x, expected %04x from the %s nibble", x, got, want,
              set ? "high" : "low");
    }
}

// Multicolour bitmap uses all three sources: 00 is $d021, 01 the high nibble of
// the video matrix byte, 10 the low nibble, and 11 colour RAM.
static void testMulticolourBitmapColours()
{
    printf("VIC: multicolour bitmap takes 01 and 10 from the matrix nibbles, 11 from colour RAM\n");
    Machine m;

    m.vic.vicreg[0x11] = 0x3b;      // bitmap mode
    m.vic.vicreg[0x16] = 0x18;      // multicolour, 40 columns
    m.vic.vicreg[0x21] = 0x00;      // 00 -> black
    m.vic.bitmapstart  = 0x2000;
    m.vic.screenmemstart = 0x0400;

    ram[0x2000] = 0x1b;             // 00 01 10 11
    for (int i = 0; i < 1000; i++) {
        ram[0x0400 + i]   = 0x21;   // 01 -> 2, 10 -> 1
        m.vic.colormap[i] = 0x05;   // 11 -> 5
    }
    m.drawFrame();

    const uint16_t* pal     = HeadlessDisplay::colors;
    const uint16_t  want[4] = {pal[0], pal[2], pal[1], pal[5]};
    const char*     from[4] = {"$d021", "the high nibble", "the low nibble", "colour RAM"};

    for (int pair = 0; pair < 4; pair++) {
        for (int half = 0; half < 2; half++) {
            uint16_t got = m.px(0, pair * 2 + half);
            CHECK(got == want[pair], "mc bitmap pair %d pixel %d came out %04x, expected %04x from %s", pair, half,
                  got, want[pair], from[pair]);
        }
    }
}


// A multicolour sprite draws in pairs, two pixels wide: 00 is transparent, 01
// is $d025, 10 is the sprite's own colour, and 11 is $d026. Edge of Disgrace
// leans on these, and none of it was covered.
static void testMulticolourSpriteColours()
{
    printf("VIC: a multicolour sprite takes 01 from $d025, 10 from its own colour, 11 from $d026\n");
    Machine m;

    // A blank screen in a known background, so "transparent" is checkable.
    for (int i = 0; i < 1000; i++) {
        ram[0x0400 + i]   = 0x20;  // space
        m.vic.colormap[i] = 0x00;
    }
    for (int r = 0; r < 21; r++) ram[0x0800 + r * 3] = 0x1b;  // 00 01 10 11
    ram[0x0400 + 1016] = 0x20;                                // sprite 0 data at $0800

    m.vic.vicreg[0x21] = 0x06;  // background blue
    m.vic.vicreg[0x15] = 0x01;  // sprite 0 on
    m.vic.vicreg[0x1c] = 0x01;  // sprite 0 multicolour
    m.vic.vicreg[0x00] = 0x40;  // x = 64 - 24 = 40
    m.vic.vicreg[0x01] = 0x60;  // y = 96, so screen rows 46..66
    m.vic.vicreg[0x25] = 0x02;  // 01
    m.vic.vicreg[0x26] = 0x03;  // 11
    m.vic.vicreg[0x27] = 0x01;  // 10, the sprite's own colour
    m.drawFrame();

    const uint16_t* pal     = HeadlessDisplay::colors;
    const uint16_t  want[4] = {pal[6], pal[2], pal[1], pal[3]};
    const char*     from[4] = {"the background, being transparent", "$d025", "the sprite's own colour", "$d026"};

    const int row = 50;  // inside 46..66
    for (int pair = 0; pair < 4; pair++) {
        for (int half = 0; half < 2; half++) {
            uint16_t got = m.px(row, 40 + pair * 2 + half);
            CHECK(got == want[pair], "mc sprite pair %d pixel %d came out %04x, expected %04x from %s", pair, half,
                  got, want[pair], from[pair]);
        }
    }
}

// Y expansion doubles a sprite's height, 21 lines becoming 42, with each row of
// data drawn twice.
static void testSpriteYExpansion()
{
    printf("VIC: Y expansion makes a sprite twice as tall\n");

    auto height = [](bool expanded) {
        Machine m;
        for (int i = 0; i < 63; i++) ram[0x0800 + i] = 0xff;
        ram[0x0400 + 1016] = 0x20;
        for (int i = 0; i < 1000; i++) m.vic.colormap[i] = 0x00;
        m.vic.vicreg[0x21] = 0x06;
        m.vic.vicreg[0x15] = 0x01;
        m.vic.vicreg[0x17] = expanded ? 0x01 : 0x00;  // Y expand sprite 0
        m.vic.vicreg[0x00] = 0x40;
        m.vic.vicreg[0x01] = 0x60;
        m.vic.vicreg[0x27] = 0x01;  // white
        m.drawFrame();

        const uint16_t white = HeadlessDisplay::colors[1];
        int rows = 0;
        for (int r = 0; r < 200; r++) {
            for (int c = 0; c < 320; c++) {
                if (m.px(r, c) == white) { rows++; break; }
            }
        }
        return rows;
    };

    int plain    = height(false);
    int expanded = height(true);
    CHECK(plain == 21, "an unexpanded sprite covered %d lines, expected 21", plain);
    CHECK(expanded == 42, "a Y expanded sprite covered %d lines, expected 42", expanded);
}

// A $d017 write late in a line lands in the next one, and is carried into
// it. The sequence from sequencer-bug: on a Y expanded sprite, $d017 cleared
// in the sprite's first line lands in cycle 15 of the second, cleared again
// to land in cycle 16 of the third (the crunch), and set later in it. The
// crunch moves MCBASE from 3 to 7, the sprite never reaches 63 the way it
// should, and it runs on to cover 82 lines rather than 42.
static void testSpriteCrunchCarriedIntoNextLine()
{
    printf("VIC: a $d017 write landing in the next line crunches the sprite there\n");
    Machine m;
    for (int i = 0; i < 64; i++) ram[0x0800 + i] = 0xff;
    ram[0x0400 + 1016] = 0x20;
    for (int i = 0; i < 1000; i++) m.vic.colormap[i] = 0x00;
    m.vic.vicreg[0x21] = 0x06;
    m.vic.vicreg[0x15] = 0x01;
    m.vic.vicreg[0x17] = 0x01;
    m.vic.vicreg[0x00] = 0x40;
    m.vic.vicreg[0x01] = 0x60;
    m.vic.vicreg[0x27] = 0x01;
    m.drawFrame([](VIC& v, int raster) {
        if (raster == 0x60) {
            v.vicreg[0x17] = 0x00;
            v.recordSpriteYExpand(78, 0x00);
        } else if (raster == 0x61) {
            v.vicreg[0x17] = 0x01;
            v.recordSpriteYExpand(29, 0x01);
            v.vicreg[0x17] = 0x00;
            v.recordSpriteYExpand(79, 0x00);
        } else if (raster == 0x62) {
            v.vicreg[0x17] = 0x01;
            v.recordSpriteYExpand(37, 0x01);
        }
    });
    const uint16_t white = HeadlessDisplay::colors[1];
    int rows = 0;
    for (int r = 0; r < 200; r++) {
        for (int c = 0; c < 320; c++) {
            if (m.px(r, c) == white) { rows++; break; }
        }
    }
    CHECK(rows == 82, "the crunched sprite covered %d lines, expected 82", rows);
}

// A raster split part way along a line. CPUC64 records each display write
// with the cycle the VIC first sees it on, and a line written after cycle 11 is
// replayed a cycle at a time. A background colour recorded for cycle 37 shows
// from the second pixel of column 19.
static void testMidLineColourSplit()
{
    printf("VIC: a background colour written mid-line changes the line from the second pixel of its cycle\n");
    Machine m;
    for (int i = 0; i < 1000; i++) {
        ram[0x0400 + i] = 0x20;  // spaces: every pixel is background
        m.vic.colormap[i] = 0x0e;
    }
    m.drawFrame([](VIC& v, int raster) {
        if (raster == FIRST_LINE + 2) {
            v.vicreg[0x21] = 0x02;
            v.recordWrite(37, 0x21, 0x02, 0);
        } else if (raster == FIRST_LINE + 3) {
            v.vicreg[0x21] = 0x06;
        }
    });
    // Recorded for cycle 37, the cycle after the write itself, it lands in
    // the eight pixels of column 19. The first of them was settled a cycle
    // before: the 6569 keeps the old colour there, the 8565 shows grey.
    uint16_t before = m.px(1, 0);
    uint16_t after  = m.px(2, 39 * 8);
    uint16_t grey   = m.px(1, 0) == m.px(2, 19 * 8) ? 0 : m.px(2, 19 * 8);
    CHECK(after != before, "the new colour did not reach the end of the line");
    CHECK(m.px(2, 19 * 8 - 1) == before, "column 18 changed colour before the write reached it");
    CHECK(m.px(2, 19 * 8 + 1) == after, "the second pixel of column 19 kept the old colour");
    CHECK(m.vic.newVic ? (m.px(2, 19 * 8) != before && m.px(2, 19 * 8) != after && grey != 0)
                       : (m.px(2, 19 * 8) == before),
          "the first pixel of column 19 was neither the old colour on a 6569 nor grey on an 8565");
    CHECK(m.px(3, 20 * 8) == before, "the line after the split did not take the colour written back");
}

// A background colour written before cycle 18 or after cycle 57 gives the
// window one colour all the way across, so the line is drawn whole, not
// cycle by cycle: raster bars that set the next line's colour at the end of
// each line (both Giana Sisters crack intros) were spending a third of a
// drawn frame on that, enough to drop the badge below 50 frames a second.
// The picture has to be what the cycle path draws.
static bool lineWentCycleWay;

static void testColourOutsideTheWindowKeepsTheFastPath(uint8_t cycle, bool expectCycles)
{
    printf("VIC: a background colour written in cycle %u %s\n", cycle,
           expectCycles ? "splits the window, drawn cycle by cycle" : "leaves the window one colour, drawn whole");
    Machine m;
    for (int i = 0; i < 1000; i++) {
        ram[0x0400 + i]   = 0x20;  // spaces: every pixel is background
        m.vic.colormap[i] = 0x0e;
    }
    static uint8_t at;
    at               = cycle;
    lineWentCycleWay = false;
    m.drawFrame([](VIC& v, int raster) {
        if (raster == FIRST_LINE + 2) {
            v.vicreg[0x21] = 0x02;
            v.recordWrite(at, 0x21, 0x02, 0);
            lineWentCycleWay = v.windowEvent;
        } else if (raster == FIRST_LINE + 3) {
            v.vicreg[0x21] = 0x06;
            v.recordWrite(5, 0x21, 0x06, 0);
        }
    });
    uint16_t before = m.px(1, 0);
    uint16_t after  = m.px(2, 39 * 8 + 7);
    CHECK(lineWentCycleWay == expectCycles, "the line went the %s way", lineWentCycleWay ? "cycle" : "fast");
    CHECK(m.px(3, 0) == before && m.px(3, 319) == before, "the line after did not take back the old colour");
    if (cycle >= 58) {
        // Only past the window's right edge, under the border.
        int changed = 0;
        for (int x = 0; x < 320; x++) changed += (m.px(2, x) != before);
        CHECK(changed == 0, "%d pixels of the window took a colour written after it", changed);
        CHECK(m.px(4, 0) == before, "the colour written back was lost");
    } else if (cycle <= 17) {
        int changed = 0;
        for (int x = 0; x < 320; x++) changed += (m.px(2, x) != m.px(2, 0));
        CHECK(m.px(2, 0) != before, "the colour written before the window did not reach its first pixel");
        CHECK(changed == 0, "%d pixels of the window were not the colour written before it", changed);
    } else {
        int g = cycle - 18;
        if (g > 0) {
            CHECK(m.px(2, g * 8 - 1) == before, "the colour reached column %d before its cycle", g - 1);
        }
        CHECK(m.px(2, g * 8) != after, "the first pixel of column %d took the colour, a cycle early", g);
        CHECK(m.px(2, g * 8 + 1) == after && after != before, "column %d did not take the colour", g);
    }
}

// Multicolour bitmap with XSCROLL 3: the last column starts at 315 and the
// window ends at 319, half way through its third pair. That pixel was left
// as it was, showing whatever the frame held before (VICE's colorsplit).
static void testOddXScrollLastMulticolourPixel()
{
    printf("VIC: an odd XSCROLL still draws the last pixel of a multicolour line\n");
    Machine m;
    m.vic.vicreg[0x11] = 0x3b;
    m.vic.vicreg[0x16] = 0x1b;
    m.vic.vicreg[0x18] = 0x18;
    m.vic.bitmapstart  = 0x2000;
    for (int i = 0; i < 1000; i++) {
        ram[0x0400 + i] = 0x27;  // 01 is red, 10 yellow
    }
    for (int i = 0; i < 8000; i++) {
        ram[0x2000 + i] = 0x55;  // 01 01 01 01
    }
    m.drawFrame();
    CHECK(m.px(0, 319) == m.px(0, 315), "pixel 319 is %04x, the rest of the column %04x", m.px(0, 319),
          m.px(0, 315));
}

// The bitmap address is VC times eight plus RC, thirteen bits, so VC past
// 1023 wraps to the start of the bitmap. A line crunch every few lines takes
// VC that far (VICE's colorfetchbug bitmap.prg); the fast path read on past
// the bitmap's eight kilobytes instead.
static void testBitmapWrapsAtVc1024()
{
    printf("VIC: the bitmap address wraps when VC passes 1023\n");
    Machine m;
    m.vic.vicreg[0x11] = 0x3b;
    m.vic.vicreg[0x18] = 0x18;
    m.vic.bitmapstart  = 0x2000;
    for (int i = 0; i < 1000; i++) {
        ram[0x0400 + i] = 0x10;  // set bits white, clear ones black
    }
    for (int i = 0; i < 8; i++) {
        ram[0x2000 + i] = 0xff;  // only the first cell has pixels
    }
    m.drawFrame([](VIC& v, int raster) {
        if (raster == 0x33) {
            v.vcbase = 1016;  // columns 8 on are VC 1024 on: cell 0 again
        }
    });
    CHECK(m.px(0, 64) != m.px(0, 0), "column 8, at VC 1024, did not show the bitmap's first cell");
}

// With 24 rows the window's first four and last four lines are normally
// under the border, and the fast path did not draw them at all. Opened from
// $f8 on (25 rows at $f7, 24 from $f8), the last ones showed what the frame
// held before.
static void testOpenBorderDrawsLast24RowLines()
{
    printf("VIC: the last lines of a 24 row window are drawn when the border is open\n");
    Machine m;
    for (int i = 0; i < 1000; i++) {
        ram[0x0400 + i] = 0x20;
    }
    m.drawFrame([](VIC& v, int raster) {
        if (raster == 0xf7) {
            v.vicreg[0x11] = 0x1b;
        } else if (raster == 0xf8) {
            v.vicreg[0x11] = 0x13;
        }
    });
    uint16_t bg = m.px(100, 100);
    CHECK(m.px(0xf9 - 0x33, 100) == bg, "line $f9 was not drawn: %04x, want the background %04x",
          m.px(0xf9 - 0x33, 100), bg);
}

// The border colour written mid-line, in the upper border. It changes on the
// same pixel as the background would: column 12 for cycle 30. It used to be
// one colour per line, the value at the end of the line. On the 8565 any
// write, even of the colour already there, shows a grey dot: rasterirq_hold
// writes $d020 with black on black every line and shows a grey stripe.
static void testMidLineBorderSplit()
{
    printf("VIC: a border colour written mid-line changes the line from the second pixel of its cycle\n");
    // Rows of the picture count from line $33: line $22 is row -17, in the
    // upper border.
    const int B = 0x22 - FIRST_LINE;
    for (int vic8565 = 0; vic8565 < 2; vic8565++) {
        Machine m;
        m.vic.newVic = vic8565;
        m.drawFrame([](VIC& v, int raster) {
            if (raster == 0x22) {
                v.vicreg[0x20] = 0x02;
                v.recordWrite(30, 0x20, 0x02, 0);
            } else if (raster == 0x23) {
                v.vicreg[0x20] = 0x0e;
                v.recordWrite(30, 0x20, 0x0e, 0);
            } else if (raster == 0x24) {
                v.recordWrite(30, 0x20, 0x0e, 0);
            }
        });
        uint16_t before = m.px(B - 1, 0);
        uint16_t after  = m.px(B, 300);
        CHECK(after != before, "the new border colour did not reach the end of the line");
        CHECK(m.px(B, 95) == before, "the border changed colour before the write reached it");
        CHECK(m.px(B, 97) == after, "the second pixel of column 12 kept the old border colour");
        CHECK(m.px(B, -30) == before, "the left border took the colour written later in the line");
        CHECK(m.px(B + 1, 95) == after, "the next line did not start in the colour written");
        if (vic8565) {
            CHECK((m.px(B, 96) != before) && (m.px(B, 96) != after), "the 8565 showed no grey dot");
            CHECK(m.px(B + 2, 96) == m.px(B, 96), "rewriting the same colour showed no grey dot on the 8565");
        } else {
            CHECK(m.px(B, 96) == before, "the 6569 did not keep the old colour in the first pixel");
            CHECK(m.px(B + 2, 96) == before, "rewriting the same colour changed a pixel on the 6569");
        }
    }
}

// DMA delay: a bad line started part way through a line. The VIC drops BA, and
// for the three cycles before it has the bus it reads $ff instead of the screen
// matrix (Frodo's aec_delay, src/VIC_SC.cpp). Inside a character row the fetch
// otherwise matches what was there, so the visible result is three columns of
// character $ff. Started in cycle 20, those are columns 5, 6 and 7: the column
// drawn in cycle n+1 is the one fetched in cycle n, and the first $ff lands in
// the line buffer one past the column being fetched.
static void testMidLineBadLineReadsFF()
{
    printf("VIC: a bad line started in cycle 20 shows three columns of $ff\n");
    Machine m;
    for (int i = 0; i < 1000; i++) {
        ram[0x0400 + i] = 0x01;  // A
        m.vic.colormap[i] = 0x0e;
    }
    // Raster FIRST_LINE+3 is row 3 of the first character row. Make it a bad
    // line from cycle 20 by moving YSCROLL onto it.
    m.drawFrame([](VIC& v, int raster) {
        if (raster == FIRST_LINE + 3) {
            uint8_t d011 = static_cast<uint8_t>(0x18 | (raster & 7));
            v.vicreg[0x11] = d011;
            v.recordWrite(20, 0x11, d011, 0x0e);
        } else if (raster == FIRST_LINE + 4) {
            v.vicreg[0x11] = 0x1b;
        }
    });
    uint16_t bg = m.px(0, 0);
    uint8_t  a  = charset_rom[0x01 * 8 + 3];
    uint8_t  ff = charset_rom[0xff * 8 + 3];
    CHECK(a != ff, "the test needs row 3 of 'A' and of $ff to differ");
    for (int col = 0; col < 40; col++) {
        uint8_t want = (col >= 5 && col <= 7) ? ff : a;
        uint8_t got  = cellBits(m, 3, col, bg);
        CHECK(got == want, "column %d drew %02x, expected %02x", col, got, want);
    }
}

// The lower border, by when RSEL is cleared. The VIC compares the raster line
// with the last line of the window in every cycle, and the left border check
// in cycle 17 or 18 decides whether the line shows the display (VICE,
// src/viciisc/vicii-cycle.c). Line $f7 is the last line of a 24 row window,
// $fb the line after a 25 row one.
static int lowerBorderCase;

static void lowerBorderFrame(Machine& m, int which)
{
    for (int i = 0; i < 1000; i++) {
        ram[0x0400 + i] = 0x20;  // spaces: the display is all background
        m.vic.colormap[i] = 0x0e;
    }
    lowerBorderCase = which;
    m.drawFrame([](VIC& v, int raster) {
        if ((lowerBorderCase == 0) && (raster == 0xf6)) {
            // Already 24 rows when line $f7 begins. No event: the next line
            // starts from it.
            v.vicreg[0x11] = 0x13;
        } else if ((lowerBorderCase == 1) && (raster == 0xf7)) {
            v.vicreg[0x11] = 0x13;
            v.recordWrite(40, 0x11, 0x13, 0);
        } else if ((lowerBorderCase == 2) && (raster == 0xf9)) {
            v.vicreg[0x11] = 0x13;
            v.recordWrite(42, 0x11, 0x13, 0);
        }
    });
}

static void testLowerBorderClosesOnLineF7()
{
    printf("VIC: 24 rows from the start of line $f7 closes the border on that line\n");
    Machine m;
    lowerBorderFrame(m, 0);
    uint16_t border = m.px(100, -8);
    CHECK(m.px(195, 160) != border, "line $f6 was border");
    CHECK(m.px(196, 160) == border, "line $f7 was not border");
}

static void testLowerBorderLateRselWaitsALine()
{
    printf("VIC: 24 rows written in cycle 40 of line $f7 closes the border from $f8\n");
    Machine m;
    lowerBorderFrame(m, 1);
    uint16_t border = m.px(100, -8);
    CHECK(m.px(196, 160) != border, "line $f7 was border, after its left border check had passed");
    CHECK(m.px(197, 160) == border, "line $f8 was not border");
}

static void testLowerBorderOpensAfterF7()
{
    printf("VIC: 24 rows written after line $f7 leaves the lower border open\n");
    Machine m;
    lowerBorderFrame(m, 2);
    uint16_t border = m.px(100, -8);
    CHECK(m.px(199, 160) != border, "line $fa, the last of the window, was border");
    CHECK(m.px(200, 160) != border, "line $fb was border, though the border was opened");
}

// The side border opened on every line from $f0 on: 40 columns in cycle 56,
// 38 in cycle 57, so the right edge never sets the main border flip-flop.
// The lower border only stops the left edge from clearing it, so the lines
// below the window stay open, showing the background (VICE).
static void testSideBorderKeepsLowerBorderOpen()
{
    printf("VIC: a side border kept open from inside the window keeps the lower border open\n");
    Machine m;
    for (int i = 0; i < 1000; i++) {
        ram[0x0400 + i] = 0x20;
        m.vic.colormap[i] = 0x0e;
    }
    m.drawFrame([](VIC& v, int raster) {
        if ((raster >= 0xf0) && (raster < 0x110)) {
            v.vicreg[0x16] = 0x08;
            v.recordWrite(1, 0x16, 0x08, 0);
            v.vicreg[0x16] = 0x00;
            v.recordWrite(57, 0x16, 0x00, 0);
        }
    });
    uint16_t border = m.px(100, -8);
    uint16_t bg     = m.px(100, 160);
    CHECK(m.px(0xfc - FIRST_LINE, 160) == bg, "line $fc, under the lower border, was not open");
    CHECK(m.px(0xfc - FIRST_LINE, 330) == bg, "line $fc's right border was not open");
    CHECK(m.px(0xe0 - FIRST_LINE, 330) == border, "line $e0's right border was open before the trick");

    Machine plain;
    plain.drawFrame();
    CHECK(plain.px(0xfc - FIRST_LINE, 160) == border, "line $fc was open without the trick");
}

// With 38 columns the border ends at X $1f on the left and starts at X $14f
// on the right: seven pixels of the window on one side, nine on the other
// (VICE's hvborder1).
static void testThirtyEightColumnEdges()
{
    printf("VIC: 38 columns cover seven pixels on the left and nine on the right\n");
    Machine m;
    for (int i = 0; i < 1000; i++) {
        ram[0x0400 + i] = 0x20;
    }
    m.vic.vicreg[0x16] = 0x00;
    m.drawFrame();
    int      row    = 100;
    uint16_t border = m.px(row, -8);
    uint16_t bg     = m.px(row, 160);
    CHECK(m.px(row, 6) == border, "pixel 6 is not border");
    CHECK(m.px(row, 7) == bg, "pixel 7 is not the window");
    CHECK(m.px(row, 310) == bg, "pixel 310 is not the window");
    CHECK(m.px(row, 311) == border, "pixel 311 is not border");
}

// An opened right border shows the background as it is in each cycle, not
// as the line leaves it, grey dot included (VICE's vicii_reg_timing). And
// with XSCROLL the last column's first pixels go on past the window's
// right edge into it.
static void testOpenRightBorderPerCycle()
{
    printf("VIC: an opened right border shows the background cycle by cycle, and the last column\n");
    Machine m;
    for (int i = 0; i < 1000; i++) {
        ram[0x0400 + i]   = 0x20;
        m.vic.colormap[i] = 0x01;
    }
    ram[0x0400 + 9 * 40 + 39] = 0xa0;  // all pixels set, in column 39 of row 9
    m.drawFrame([](VIC& v, int raster) {
        if ((raster >= 0x7b) && (raster <= 0x82)) {  // character row 9
            v.vicreg[0x16] = 0x0b;
            v.recordWrite(1, 0x16, 0x0b, 0);
            v.vicreg[0x16] = 0x03;
            v.recordWrite(57, 0x16, 0x03, 0);  // the right edge never closes
            v.vicreg[0x21] = 0x06;
            v.recordWrite(1, 0x21, 0x06, 0);
            v.vicreg[0x21] = 0x02;
            v.recordWrite(60, 0x21, 0x02, 0);  // window pixels 336 on
        } else {
            v.vicreg[0x16] = 0x08;
            v.vicreg[0x21] = 0x06;
        }
    });
    int      row    = 0x7c - FIRST_LINE;
    uint16_t was    = m.px(0x60 - FIRST_LINE, 160);
    uint16_t ink    = m.px(row, 316);
    uint16_t grey   = m.px(row, 336);
    uint16_t now    = m.px(row, 337);
    CHECK(ink != was, "column 39 shows no ink");
    CHECK(m.px(row, 322) == ink, "pixel 322, pushed out of the window by XSCROLL 3, is not the ink");
    CHECK(m.px(row, 323) == was, "pixel 323 is not the background as it was");
    CHECK(m.px(row, 335) == was, "pixel 335, before the write, is not the old background");
    CHECK((grey != was) && (grey != now), "pixel 336, where the write lands, is not grey");
    CHECK((now != was) && (m.px(row, 350) == now), "the background written in cycle 60 did not show");
}

// MCM switched on mid-line reaches the colour lookup at pixel 4 of a cycle's
// eight and the pixel decoding at pixel 7 (VICE, draw_graphics8()). Between
// the two, a set pixel of a multicolour character is looked up as a
// multicolour pair 10: $d023, VICE's "$d023 glitch". Written for cycle 30, it
// shows in window pixels 96 to 103: four hires, four $d023, then multicolour.
static void testMulticolourSwitchedOnMidCycle()
{
    printf("VIC: MCM switched on mid-line shows four pixels of $d023 before multicolour\n");
    Machine m;
    for (int i = 0; i < 1000; i++) {
        ram[0x0400 + i]   = 0x01;
        m.vic.colormap[i] = 0x0e;  // multicolour, ink 6 in multicolour
    }
    for (int i = 0; i < 8; i++) {
        ram[0x2008 + i] = 0xff;  // character 1 at $2000: every pixel set
    }
    m.vic.vicreg[0x18] = 0x18;
    m.vic.vicreg[0x20] = 0x02;
    m.vic.vicreg[0x23] = 0x02;  // as the border, to recognise it by
    m.drawFrame([](VIC& v, int raster) {
        if (raster == 0x88) {
            v.vicreg[0x16] = 0x18;
            v.recordWrite(30, 0x16, 0x18, 0);
        } else {
            v.vicreg[0x16] = 0x08;
        }
    });
    int      row   = 0x88 - FIRST_LINE;
    uint16_t hires = m.px(row - 1, 100);
    uint16_t d023  = m.px(row, -8);
    CHECK(m.px(row, 99) == hires, "pixel 99, before pixel 4 of the cycle, is not hires");
    CHECK(m.px(row, 100) == d023, "pixel 100 is not $d023");
    CHECK(m.px(row, 103) == d023, "pixel 103 is not $d023");
    uint16_t multi = m.px(row, 104);
    CHECK((multi != hires) && (multi != d023), "pixel 104 is not multicolour");
    CHECK(m.px(row, 200) == multi, "the line after the switch is not multicolour");
}

// The graphics sequencer has short cuts for lines whose mode and XSCROLL
// hold still, and for lines whose mode changes only late, as when a side
// border is opened with an MCM write in cycle 57. Each has to give the
// pixels and the collision foreground of the plain loop, a pixel at a time,
// for every XSCROLL, every cycle the mode can first change in, either chip,
// and any mix of modes.
static void testSequencerShortCutsMatchThePixelLoop()
{
    printf("VIC: the sequencer's short cuts draw what the pixel loop draws\n");
    Machine  m;
    uint32_t seed = 12345;
    auto     rnd  = [&seed]() {
        seed = seed * 1103515245u + 12345u;
        return static_cast<uint8_t>(seed >> 16);
    };
    uint8_t gfx[40], chr[40], col[40], xs[40], modeAt[44];
    uint8_t srcFast[41 * 8], srcSlow[41 * 8];
    bool    fgFast[41 * 8], fgSlow[41 * 8];
    int     runs = 0, wrong = 0;
    for (int newVic = 0; newVic < 2; newVic++) {
        m.vic.newVic = newVic;
        for (uint8_t fine = 0; fine < 8; fine++) {
            for (uint8_t from = 2; from <= 44; from++) {
                for (int trial = 0; trial < 24; trial++) {
                    for (int g = 0; g < 40; g++) {
                        gfx[g] = rnd();
                        chr[g] = rnd();
                        col[g] = rnd() & 15;
                        xs[g]  = fine;
                    }
                    // Mostly the XSCROLL of the whole line; sometimes one
                    // column differs, which the short cuts have to place
                    // column by column.
                    if (trial == 23) {
                        xs[rnd() % 40] = rnd() & 7;
                    }
                    uint8_t mode = rnd() & 7;
                    for (int i = 0; i < 44; i++) {
                        modeAt[i] = (i < from) ? mode : (rnd() & 7);
                    }
                    if (from < 44) {
                        modeAt[from] = (mode + 1 + rnd() % 7) & 7;  // it does differ there
                    }
                    // The caller's end is 320 + XSCROLL; a shorter one now
                    // and then checks that nothing is drawn past it.
                    uint16_t end = (trial == 22) ? 1 + rnd() % 328 : 320 + fine;
                    memset(srcFast, 0x55, sizeof(srcFast));
                    memset(srcSlow, 0x55, sizeof(srcSlow));
                    m.vic.sequencerPerPixel = false;
                    m.vic.runPixelSequencer(srcFast, fgFast, end, gfx, chr, col, xs, modeAt, false);
                    m.vic.sequencerPerPixel = true;
                    m.vic.runPixelSequencer(srcSlow, fgSlow, end, gfx, chr, col, xs, modeAt, false);
                    runs++;
                    if (memcmp(srcFast, srcSlow, sizeof(srcFast)) || memcmp(fgFast, fgSlow, sizeof(fgFast))) {
                        if (wrong++ < 5) {
                            printf("    differs: %s, XSCROLL %u, mode from %u, end %u\n", newVic ? "8565" : "6569",
                                   fine, from, end);
                        }
                    }
                }
            }
        }
    }
    m.vic.sequencerPerPixel = false;
    m.vic.newVic            = true;
    CHECK(wrong == 0, "%d of %d lines differ from the pixel loop", wrong, runs);
}

// pixelSequencer() decodes a line whose mode does not change a column at a
// time, also when XSCROLL differs from column to column (a $d016 write in
// every line, as in Edge of Disgrace): a column latched early cuts the one
// before short, and one latched late leaves a gap of shifted out zeroes. A
// mode that changes only late in the line leaves the columns before it to
// that same path, and Edge of Disgrace has both at once: an MCM write in
// cycle 57 and an XSCROLL that changes at column 2. All of it has to give
// exactly what the pixel at a time loop gives, for every mode, both VIC
// models, and wherever the line ends.
static void testSequencerWithVaryingXscrollMatchesThePixelLoop()
{
    printf("VIC: the sequencer's short cuts draw what the pixel loop draws, whatever XSCROLL does\n");
    Machine  m;
    uint32_t seed = 12345;
    auto     rnd  = [&seed]() {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        return seed;
    };
    uint8_t gfx[40], chr[40], col[40], xs[40], modeAt[44];
    uint8_t srcFast[41 * 8], srcSlow[41 * 8];
    bool    fgFast[41 * 8], fgSlow[41 * 8];
    int     wrong = 0;
    const int trials = 60000;
    for (int trial = 0; trial < trials; trial++) {
        for (int g = 0; g < 40; g++) {
            gfx[g] = rnd();
            chr[g] = rnd();
            col[g] = rnd() & 15;
        }
        // Random per column, one change at column 2 (Edge of Disgrace), or
        // the same throughout.
        uint8_t shape = trial % 3;
        uint8_t x0 = rnd() & 7, x1 = rnd() & 7;
        for (int g = 0; g < 40; g++) {
            xs[g] = (shape == 0) ? (rnd() & 7) : (shape == 1) ? ((g < 2) ? x0 : x1) : x0;
        }
        // The mode holds for the whole line, or changes first in cycle 57 (an
        // MCM write opening the side border), in cycle 58, or anywhere.
        // Mode, VIC model and kind are separate bits of trial, so that every
        // combination of them comes up, each with every XSCROLL shape.
        uint8_t mode  = trial & 7;
        uint8_t kind  = (trial >> 4) & 3;
        uint8_t from  = (kind == 0) ? 44 : (kind == 1) ? 42 : (kind == 2) ? 43 : 2 + rnd() % 42;
        for (int i = 0; i < 44; i++) {
            modeAt[i] = (i < from) ? mode : (rnd() & 7);
        }
        if (from < 44) {
            modeAt[from] = (kind == 1) ? (mode ^ 1) : ((mode + 1 + rnd() % 7) & 7);  // it does differ there
        }
        modeAt[0] = rnd() & 7;  // cycle 15, which the sequencer never takes
        m.vic.newVic = (trial >> 3) & 1;
        uint16_t end = (trial % 5 == 4) ? (rnd() % 329) : (320 + xs[39]);

        memset(srcFast, 0x55, sizeof(srcFast));
        memset(srcSlow, 0x55, sizeof(srcSlow));
        m.vic.sequencerPerPixel = false;
        m.vic.runPixelSequencer(srcFast, fgFast, end, gfx, chr, col, xs, modeAt, false);
        m.vic.sequencerPerPixel = true;
        m.vic.runPixelSequencer(srcSlow, fgSlow, end, gfx, chr, col, xs, modeAt, false);
        for (int x = 0; x < 41 * 8; x++) {
            if ((srcFast[x] != srcSlow[x]) || (fgFast[x] != fgSlow[x])) {
                if (wrong++ < 5) {
                    printf("    trial %d, mode %d from %d, %s, end %d: pixel %d is %02x/%d, per pixel %02x/%d\n",
                           trial, mode, from, m.vic.newVic ? "8565" : "6569", end, x, srcFast[x], fgFast[x],
                           srcSlow[x], fgSlow[x]);
                }
                break;
            }
        }
    }
    m.vic.sequencerPerPixel = false;
    m.vic.newVic            = true;
    CHECK(wrong == 0, "%d of %d lines differ from the pixel loop", wrong, trials);
}

// In a hires bitmap an opened side border takes its colour from the last
// character byte the VIC read, which it keeps past the window, not black
// (VICE's border-bm-idle). Here every byte is $57: a clear bitmap pixel is 7.
static void testOpenBorderInBitmapKeepsCharacter()
{
    printf("VIC: an opened border in a hires bitmap shows the last character's low nibble\n");
    Machine m;
    for (int i = 0; i < 1000; i++) {
        ram[0x0400 + i] = 0x57;
    }
    memset(ram + 0x2000, 0, 8000);
    m.vic.bitmapstart  = 0x2000;
    m.vic.vicreg[0x18] = 0x18;
    m.drawFrame([](VIC& v, int raster) {
        v.vicreg[0x11] = 0x3b;
        if ((raster >= 0x80) && (raster <= 0x88)) {
            v.vicreg[0x16] = 0x08;
            v.recordWrite(1, 0x16, 0x08, 0);
            v.vicreg[0x16] = 0x00;
            v.recordWrite(57, 0x16, 0x00, 0);  // the right edge never closes
        } else {
            v.vicreg[0x16] = 0x08;
        }
    });
    int      row  = 0x84 - FIRST_LINE;
    uint16_t clear = m.px(row, 100);
    CHECK(m.px(row, 330) == clear, "the opened right border is not the bitmap's clear colour");
    CHECK(m.px(row + 1, -20) == clear, "the next line's opened left border is not the bitmap's clear colour");
}

// Two sprites on top of each other, sprite 0 and 1 at the same place.
static void overlappingSprites(Machine& m, uint8_t y)
{
    for (int i = 0; i < 63; i++) ram[0x0800 + i] = 0xff;
    ram[0x0400 + 1016] = 0x20;
    ram[0x0400 + 1017] = 0x20;
    m.vic.vicreg[0x15] = 0x03;
    m.vic.vicreg[0x00] = 0x60;
    m.vic.vicreg[0x02] = 0x60;
    m.vic.vicreg[0x01] = y;
    m.vic.vicreg[0x03] = y;
    m.vic.vicreg[0x1e] = 0;
}

// The sprite with the lowest number that has a pixel decides it. Sprite 0
// behind the foreground over sprite 1 in front: the foreground shows, sprite
// 1 does not (VICE's spritepriorities).
static void testLowestSpriteDecidesPriority()
{
    printf("VIC: a lower sprite behind the foreground hides a higher one in front\n");
    Machine m;
    for (int i = 0; i < 1000; i++) {
        ram[0x0400 + i]   = 0x01;
        m.vic.colormap[i] = 0x05;
    }
    for (int i = 0; i < 8; i++) {
        ram[0x2008 + i] = 0xff;  // character 1 at $2000: all foreground
    }
    m.vic.vicreg[0x18] = 0x18;
    overlappingSprites(m, 0x80);
    m.vic.vicreg[0x27] = 0x02;
    m.vic.vicreg[0x28] = 0x07;
    m.vic.vicreg[0x1b] = 0x01;  // sprite 0 behind, sprite 1 in front
    m.drawFrame();
    int      row = 0x88 - FIRST_LINE;
    uint16_t fg  = m.px(row - 0x10, 80);  // above the sprites
    CHECK(m.px(row, 80) == fg, "sprite 1 showed through sprite 0 behind the foreground");
}

// The DMA check runs in cycle 55 and again in 56, and either starts the DMA.
// INC $D015 from $07 to $08 enables sprites 0 to 2 for cycle 55 and takes
// them away for 56: their DMA still starts (VICE's spriteenable1).
static uint8_t dmaSeen;
static void testSpriteDmaCheckedInCycle55()
{
    printf("VIC: a sprite enabled only for cycle 55's DMA check still starts its DMA\n");
    Machine m;
    overlappingSprites(m, 0x80);
    m.vic.vicreg[0x15] = 0x00;
    dmaSeen            = 0;
    m.drawFrame([](VIC& v, int raster) {
        if (raster == 0x80) {
            v.noteSpriteDmaWrite(55);
            v.vicreg[0x15] = 0x01;
            v.noteSpriteDmaWrite(56);
            v.vicreg[0x15] = 0x00;
        } else if (raster == 0x81) {
            dmaSeen = v.spriteFetchHead();
        }
    });
    CHECK(dmaSeen & 1, "sprite 0's DMA did not start");
}

// Enabled only for cycle 56's check, sprite 0's DMA starts too, but BA goes
// low only two cycles before its first data fetch in cycle 58, while the CPU
// still has the bus, and the VIC reads $ff for the first byte (VICE's
// spriteenable2).
static void testSpriteZeroStartedLateReadsFF()
{
    printf("VIC: sprite 0 started by cycle 56's check alone reads $ff for its first byte\n");
    Machine m;
    for (int i = 0; i < 1000; i++) {
        ram[0x0400 + i] = 0x20;
    }
    overlappingSprites(m, 0x80);
    memset(ram + 0x0800, 0, 63);  // an empty sprite
    m.vic.vicreg[0x15] = 0x00;
    m.vic.vicreg[0x00] = 80;  // window pixels 56 on
    m.drawFrame([](VIC& v, int raster) {
        if (raster == 0x80) {
            v.noteSpriteDmaWrite(56);
            v.vicreg[0x15] = 0x01;
        }
    });
    int      row = 0x81 - FIRST_LINE;
    uint16_t bg  = m.px(row, 200);
    CHECK(m.px(row, 56) != bg, "the first eight pixels are not $ff");
    CHECK(m.px(row, 63) != bg, "pixel 7 is not set");
    CHECK(m.px(row, 64) == bg, "pixel 8, from memory, is set");
    CHECK(m.px(row + 1, 56) == bg, "the second line also starts with $ff");
}

// A read of $d01e during a line takes the collisions the beam has passed
// and leaves the rest of the line's to come. It clears the register only
// after the VIC has drawn the next cycle, so a collision within twelve pixels
// of the read is lost (VICE's spritevssprite and
// sprite-sprite-collision-cycle). Sprites 0 and 1 overlap by one pixel, at
// beam position 219, and the read is in their last line.
static int16_t collisionReadAt;
static uint8_t collisionRead;
static void testCollisionReadMidLine(int16_t to, uint8_t left)
{
    printf("VIC: $d01e read mid-line up to beam %d leaves $%02x\n", to, left);
    Machine m;
    overlappingSprites(m, 0x80);
    m.vic.vicreg[0x02] = 0x60 + 23;
    collisionReadAt    = to;
    collisionRead      = 0;
    m.drawFrame([](VIC& v, int raster) {
        if (raster == 0x95) {
            collisionRead = v.readSpriteSpriteCollisions(collisionReadAt);
        }
    });
    CHECK(collisionRead == 0x03, "the read gave $%02x, expected the lines before", collisionRead);
    CHECK(m.vic.vicreg[0x1e] == left, "$d01e is $%02x after the frame, expected $%02x", m.vic.vicreg[0x1e], left);
}

// Collisions the read takes still raise the interrupt: they happened before
// it. Here the read takes all there are, at the end of the first line.
static void testCollisionReadRaisesInterrupt()
{
    printf("VIC: collisions a mid-line $d01e read takes raise the interrupt\n");
    Machine m;
    overlappingSprites(m, 0x80);
    m.vic.vicreg[0x1a] = 0x04;
    m.drawFrame([](VIC& v, int raster) {
        if (raster == 0x81) {
            v.vicreg[0x19] = 0;
            collisionRead  = v.readSpriteSpriteCollisions(0x7fff);
        } else if (raster > 0x81) {
            v.vicreg[0x02] = 0xc0;  // sprite 1 away from sprite 0
        }
    });
    CHECK(collisionRead == 0x03, "the read gave $%02x, expected sprites 0 and 1", collisionRead);
    CHECK((m.vic.vicreg[0x19] & 0x84) == 0x84, "$d019 is $%02x, expected the interrupt", m.vic.vicreg[0x19]);
}

// The interrupt comes when $d01e goes from empty to not, as on the chip
// (VICE, vicii-cycle.c): a program that acknowledges it in $d019 without
// reading $d01e is not interrupted again by the sprites still colliding.
static void testCollisionInterruptOnlyFromEmpty()
{
    printf("VIC: a collision raises the interrupt only when $d01e was empty\n");
    Machine m;
    overlappingSprites(m, 0x80);
    m.vic.vicreg[0x1a] = 0x04;
    m.drawFrame([](VIC& v, int raster) {
        if (raster == 0x82) {
            v.vicreg[0x19] = 0;
        }
    });
    CHECK(m.vic.vicreg[0x1e] == 0x03, "$d01e is $%02x, expected sprites 0 and 1", m.vic.vicreg[0x1e]);
    CHECK((m.vic.vicreg[0x19] & 0x04) == 0, "$d019 is $%02x: the sprites raised it again", m.vic.vicreg[0x19]);
}

// Where in the line the first collision is, for the CPU to raise the
// interrupt there: the overlap at beam 219, and none once a read of $d01e
// has taken it.
static int16_t firstBeam;
static int16_t firstBeamAfterRead;
static void testFirstCollisionBeam()
{
    printf("VIC: the first sprite-sprite collision of the line is found by beam position\n");
    Machine m;
    overlappingSprites(m, 0x80);
    m.vic.vicreg[0x02] = 0x60 + 23;
    firstBeam          = 0;
    firstBeamAfterRead = 0;
    m.drawFrame([](VIC& v, int raster) {
        if (raster == 0x95) {
            firstBeam = v.firstSpriteSpriteBeam();
            v.readSpriteSpriteCollisions(300);
            firstBeamAfterRead = v.firstSpriteSpriteBeam();
        }
    });
    CHECK(firstBeam == 219, "the first collision is at beam %d, want 219", firstBeam);
    CHECK(firstBeamAfterRead == 0x7fff, "after the read, a collision at beam %d is left", firstBeamAfterRead);
}

// A read of $d01f during a line takes the sprite-background collisions the
// beam has passed, as one of $d01e does: the graphics are worked out ahead of
// the line for it. Sprite 0 has pixels in its fifth row only, line $85, at
// beam positions 196 to 219, over characters that are solid.
static int16_t dataReadAt;
static uint8_t dataRead;
static void testDataCollisionReadMidLine(int16_t to, uint8_t got, uint8_t left)
{
    printf("VIC: $d01f read mid-line up to beam %d gives $%02x, leaves $%02x\n", to, got, left);
    Machine m;
    uint8_t keep[8];
    memcpy(keep, charset_rom + 8, sizeof(keep));
    memset(charset_rom + 8, 0xff, 8);
    memset(ram + 0x0400, 0x01, 1000);
    memset(ram + 0x0800, 0, 63);
    memset(ram + 0x0800 + 3 * 4, 0xff, 3);
    ram[0x0400 + 1016] = 0x20;
    m.vic.vicreg[0x15] = 0x01;
    m.vic.vicreg[0x00] = 0x60;
    m.vic.vicreg[0x01] = 0x80;
    m.vic.vicreg[0x1f] = 0;
    dataReadAt         = to;
    dataRead           = 0xee;
    m.drawFrame([](VIC& v, int raster) {
        if (raster == 0x85) {
            dataRead = v.readSpriteDataCollisions(dataReadAt);
        }
    });
    memcpy(charset_rom + 8, keep, sizeof(keep));
    CHECK(dataRead == got, "the read gave $%02x, expected $%02x", dataRead, got);
    CHECK(m.vic.vicreg[0x1f] == left, "$d01f is $%02x after the frame, expected $%02x", m.vic.vicreg[0x1f], left);
}

// What the VIC leaves on the bus in each cycle's first half, set up the way
// VICE's phi1timing sets up memory: the sprite pointers hold their own
// number, $3f00-$3ffe $55, $3fff $ff and $39ff $aa. With DEN clear and ECM
// set, every line is idle, and the graphics cycles read $39ff.
static void testPhi1Fetches()
{
    printf("VIC: the phi1 fetch of each cycle\n");
    Machine m;
    for (uint8_t i = 0; i < 8; i++) {
        ram[0x07f8 + i] = i;
    }
    memset(&ram[0x3f00], 0x55, 0xff);
    ram[0x3fff]          = 0xff;
    ram[0x39ff]          = 0xaa;
    m.vic.vicreg[0x11]   = 0x4b;
    m.vic.vicreg[0x18]   = 0x14;
    m.vic.rasterline     = 4;
    m.vic.displaystate   = false;
    const char* want = "3i4i5i6i7irrrrrggggggggggggggggggggggggggggggggggggggggii0i1i2i";
    char        got[64];
    for (uint8_t c = 1; c <= 63; c++) {
        uint8_t b = m.vic.phi1Byte(c);
        got[c - 1] = (b == 0xaa) ? 'g' : (b == 0x55) ? 'r' : (b == 0xff) ? 'i' : (b < 8) ? '0' + b : '?';
    }
    got[63] = 0;
    CHECK(strcmp(got, want) == 0, "phi1 fetches\n    got  %s\n    want %s", got, want);
    // The refresh counter starts at $ff in line 0 and counts down by one
    // for each of the five refreshes in a line.
    memset(&ram[0x3f00], 0, 0x100);
    ram[0x3f00 | (uint8_t)(0xff - 5 * 4 - 2)] = 0x42;
    CHECK(m.vic.phi1Byte(13) == 0x42, "line 4, cycle 13 refreshes $3f%02x", (uint8_t)(0xff - 5 * 4 - 2));
}

// DMA delay the second way: YSCROLL 0 and DEN clear as line $30 begins, and
// DEN set part way through it. The bad line starts in the cycle the write
// lands in, not at the start of the line, and the VIC fetches only the
// columns after it: 35 for cycle 20 (dmadelay's test3).
static uint16_t vcAfter30;
static void testDenSetMidLine30DelaysDma()
{
    printf("VIC: DEN set part way through line $30 starts the bad line there\n");
    Machine m;
    vcAfter30 = 0;
    m.drawFrame([](VIC& v, int raster) {
        if (raster == 0x2f) {
            v.vicreg[0x11] = 0x08;
            v.latchd011    = 0x08;
        } else if (raster == 0x30) {
            v.recordWrite(20, 0x11, 0x18, 0);
            v.vicreg[0x11]    = 0x18;
            v.latchd011       = 0x18;
            v.badlinesenabled = true;
        } else if (raster == 0x31) {
            vcAfter30 = v.vc;
        }
    });
    CHECK(vcAfter30 == 35, "line $30 fetched %d columns, want 35", vcAfter30);
}

// Sprite 0 with one pixel set in every row, its second, at X, and sprite 1
// with its first set at X + 1: the two pixels meet at X + 1, wherever in the
// line that is. $d01e as the frame leaves it.
static uint8_t collideAtX(uint16_t x)
{
    Machine m;
    memset(ram + 0x0800, 0, 128);
    for (int r = 0; r < 21; r++) {
        ram[0x0800 + 3 * r] = 0x40;
        ram[0x0840 + 3 * r] = 0x80;
    }
    ram[0x0400 + 1016] = 0x20;
    ram[0x0400 + 1017] = 0x21;
    m.vic.vicreg[0x15] = 0x03;
    m.vic.vicreg[0x00] = x & 0xff;
    m.vic.vicreg[0x02] = (x + 1) & 0xff;
    m.vic.vicreg[0x10] = ((x & 0x100) ? 1 : 0) | (((x + 1) & 0x100) ? 2 : 0);
    m.vic.vicreg[0x01] = 0x80;
    m.vic.vicreg[0x03] = 0x80;
    m.vic.vicreg[0x1e] = 0;
    m.drawFrame();
    return m.vic.vicreg[0x1e];
}

// The sprites collide all along the line, outside what is drawn too, but a
// sprite's own DMA halts its shift register and then ends it, and it does not
// start while halted. Sprite 0 is halted from X $163 to $16e, sprite 1 from
// $173 to $17e (VICE's spritegap2, the real chips' log, which gives sprite
// 1's X). At X $193 sprite 0 runs on into the next line, where sprite 1
// starts.
static void testSpritesCollideAllAlongTheLine()
{
    printf("VIC: sprites collide along the whole line, but not in their DMA halt\n");
    static const struct {
        uint16_t x;
        bool     hit;
    } cases[] = {{0x001, true},  {0x161, true},  {0x162, false}, {0x16e, false}, {0x16f, true},
                 {0x171, true},  {0x172, false}, {0x17d, false}, {0x17e, true},  {0x190, true},
                 {0x193, true},  {0x194, true},  {0x1c0, true},  {0x1f6, true}};
    for (const auto& c : cases) {
        uint8_t got = collideAtX(c.x);
        CHECK((got == 0x03) == c.hit, "X $%03x: $d01e is $%02x, expected %s", c.x, got, c.hit ? "$03" : "$00");
    }
}

// Sprite 0 solid at X $150 runs into its own DMA halt at X $163: it holds
// the pixel it had for seven pixels, to $169, and ends. Sprite 1 has only
// its first pixel set.
static uint8_t collideWithHeldPixel(uint16_t x1)
{
    Machine m;
    memset(ram + 0x0800, 0xff, 63);
    memset(ram + 0x0840, 0, 64);
    for (int r = 0; r < 21; r++) {
        ram[0x0840 + 3 * r] = 0x80;
    }
    ram[0x0400 + 1016] = 0x20;
    ram[0x0400 + 1017] = 0x21;
    m.vic.vicreg[0x15] = 0x03;
    m.vic.vicreg[0x00] = 0x50;
    m.vic.vicreg[0x02] = x1 & 0xff;
    m.vic.vicreg[0x10] = 0x03;
    m.vic.vicreg[0x01] = 0x80;
    m.vic.vicreg[0x03] = 0x80;
    m.vic.vicreg[0x1e] = 0;
    m.drawFrame();
    return m.vic.vicreg[0x1e];
}

static void testSpriteHeldByItsDma()
{
    printf("VIC: a sprite halted by its own DMA holds its pixel for seven pixels\n");
    CHECK(collideWithHeldPixel(0x169) == 0x03, "sprite 0 did not hold its pixel to X $169");
    CHECK(collideWithHeldPixel(0x16a) == 0x00, "sprite 0 still showed at X $16a");
}

// Sprites a and b, both at X x, with only their first pixel of one row set,
// row 20 unless said otherwise: they collide only if they show that row in
// the same line. $d01e as the frame leaves it.
static uint8_t collideLastRow(uint8_t a, uint8_t b, uint16_t x, int row = 20)
{
    Machine m;
    memset(ram + 0x0800, 0, 64);
    ram[0x0800 + 3 * row] = 0x80;
    for (uint8_t nr : {a, b}) {
        ram[0x0400 + 1016 + nr]     = 0x20;
        m.vic.vicreg[nr * 2]        = x & 0xff;
        m.vic.vicreg[nr * 2 + 1]    = 0x80;
        m.vic.vicreg[0x10]         |= (x & 0x100) ? (1 << nr) : 0;
    }
    m.vic.vicreg[0x15] = (1 << a) | (1 << b);
    m.vic.vicreg[0x1e] = 0;
    m.drawFrame();
    return m.vic.vicreg[0x1e];
}

// Sprites 4 to 7 fetch at the start of the line, sprite 4 from X $1a3.
// Started before that, it shows the row it fetched in the line before, so a
// line after sprite 0 does (VICE's spritegap3, the real chips' log). Its
// display is off by the line after row 20, so that row never shows.
static void testSpriteBeforeItsFetchShowsTheRowBefore()
{
    printf("VIC: sprite 4 started before its fetch shows the row before\n");
    CHECK(collideLastRow(0, 4, 0x194) == 0x00, "sprites 0 and 4 at X $194 showed row 20 in the same line");
    CHECK(collideLastRow(0, 4, 0x1b0) == 0x11, "sprites 0 and 4 at X $1b0 did not collide");
    CHECK(collideLastRow(4, 5, 0x194, 19) == 0x30, "sprites 4 and 5 at X $194 did not collide in row 19");
}

// The VIC takes the sprite display bits at X $164. In the line where a
// sprite's DMA has ended, one started from there on is not shown: row 20 of
// sprites at X $170 never shows, though at X $150 it does (VICE's
// spritegap3, the real chips' log).
static void testSpriteDisplayEndsAtX164()
{
    printf("VIC: a sprite in its last line is not shown from X $164 on\n");
    CHECK(collideLastRow(1, 2, 0x150) == 0x06, "sprites 1 and 2 at X $150 did not collide");
    CHECK(collideLastRow(1, 2, 0x170) == 0x00, "sprites 1 and 2 at X $170 showed row 20");
}

static void testSpritesCollideUnderTheBorder()
{
    printf("VIC: sprites under the lower border still collide with each other\n");
    Machine m;
    overlappingSprites(m, 0xfc);  // shown from line $fd, below the window
    m.drawFrame();
    CHECK((m.vic.vicreg[0x1e] & 0x03) == 0x03, "$d01e is %02x, expected sprites 0 and 1", m.vic.vicreg[0x1e]);
}

// Off the picture they collide as well, but that is only looked for once
// the program looks at collisions. The VIC compares Y with the low 8 bits of
// the line, so a sprite at $10 shows from line $11 and again from $111; with
// only its first 13 rows set, both are wholly off the picture.
static void testSpritesCollideOffThePicture()
{
    printf("VIC: sprites off the picture collide, once collisions are watched\n");
    Machine m;
    overlappingSprites(m, 0x10);
    memset(ram + 0x0800 + 13 * 3, 0, 63 - 13 * 3);
    m.vic.collisionsWatched = false;
    m.drawFrame();
    CHECK(m.vic.vicreg[0x1e] == 0, "unwatched, $d01e is %02x, expected none", m.vic.vicreg[0x1e]);
    m.vic.collisionsWatched = true;
    m.drawFrame();
    CHECK((m.vic.vicreg[0x1e] & 0x03) == 0x03, "watched, $d01e is %02x, expected sprites 0 and 1", m.vic.vicreg[0x1e]);
}

// The same for a sprite over the graphics, $d01f. A skipped frame finds it
// against the graphics the fast path gives, without drawing the line.
static void testSpriteHitsGraphicsInASkippedFrame()
{
    printf("VIC: a sprite collides with the graphics in a frame that is not drawn\n");
    Machine m;
    for (int i = 0; i < 63; i++) ram[0x0800 + i] = 0xff;
    ram[0x0400 + 1016] = 0x20;
    for (int i = 0; i < 1000; i++) ram[0x0400 + i] = 0x01;
    uint8_t saved[8];
    memcpy(saved, charset_rom + 8, 8);
    memset(charset_rom + 8, 0xff, 8);
    m.vic.vicreg[0x15] = 0x01;
    m.vic.vicreg[0x00] = 0x60;
    m.vic.vicreg[0x01] = 0x80;
    m.vic.vicreg[0x1f]      = 0;
    m.vic.skipDraw          = true;
    m.vic.collisionsWatched = true;
    m.drawFrame();
    memcpy(charset_rom + 8, saved, 8);
    CHECK((m.vic.vicreg[0x1f] & 0x01) == 0x01, "$d01f is %02x, expected sprite 0", m.vic.vicreg[0x1f]);
}

// Finding those collisions must not touch the picture. The framebuffer still
// holds the last frame drawn, and the badge's display shows it whenever it
// gets to it: a skipped frame that drew its sprite lines without the sprites
// made Giana and every enemy blink whenever the emulation fell behind.
static void testSkippedFrameLeavesTheSpritesShown()
{
    printf("VIC: a skipped frame that finds collisions leaves the last frame's sprites on show\n");
    Machine m;
    for (int i = 0; i < 63; i++) ram[0x0800 + i] = 0xff;
    ram[0x0400 + 1016] = 0x20;
    for (int i = 0; i < 1000; i++) {
        ram[0x0400 + i]   = 0x01;
        m.vic.colormap[i] = 0x00;
    }
    uint8_t saved[8];
    memcpy(saved, charset_rom + 8, 8);
    memset(charset_rom + 8, 0xff, 8);
    m.vic.vicreg[0x15]      = 0x01;
    m.vic.vicreg[0x00]      = 0x60;
    m.vic.vicreg[0x01]      = 0x80;
    m.vic.vicreg[0x27]      = 0x01;
    m.vic.collisionsWatched = true;
    m.drawFrame();
    // The sprite is at X $60, Y $80: window column 72, row $80 - $33.
    int row = 0x80 - FIRST_LINE;
    CHECK(m.px(row + 4, 76) != m.px(row + 4, 200), "the drawn frame shows no sprite, so the test shows nothing");
    HeadlessDisplay* d     = static_cast<HeadlessDisplay*>(m.vic.getDriver());
    static uint16_t  shown[HeadlessDisplay::W * HeadlessDisplay::H];
    memcpy(shown, d->screen, sizeof(shown));
    m.vic.vicreg[0x1f] = 0;
    m.vic.skipDraw     = true;
    m.drawFrame();
    memcpy(charset_rom + 8, saved, 8);
    CHECK((m.vic.vicreg[0x1f] & 0x01) == 0x01, "$d01f is %02x, expected sprite 0", m.vic.vicreg[0x1f]);
    int changed = 0;
    for (int i = 0; i < HeadlessDisplay::W * HeadlessDisplay::H; i++) changed += (d->screen[i] != shown[i]);
    CHECK(changed == 0, "the skipped frame changed %d pixels of the frame on show", changed);
}

static void testSpritesCollideInASkippedFrame()
{
    printf("VIC: sprites collide in a frame that is not drawn\n");
    Machine m;
    overlappingSprites(m, 0x80);
    m.vic.skipDraw          = true;
    m.vic.collisionsWatched = true;
    m.drawFrame();
    CHECK((m.vic.vicreg[0x1e] & 0x03) == 0x03, "$d01e is %02x, expected sprites 0 and 1", m.vic.vicreg[0x1e]);
}

// A sprite X written while the beam is near the sprite: the VIC compares X
// with the beam at every pixel, and the write lands half way through the
// cycle before the one it is recorded for. Recorded for cycle 26, it lands at
// X 96: a sprite at 95 has started already, one at 96 has not and starts at
// its new X (VICE's spritex testsuite, tests 2 to 13).
static void testSpriteXWrittenMidLine()
{
    printf("VIC: a sprite X written mid-line takes effect from the pixel the write lands on\n");
    Machine m;
    overlappingSprites(m, 0x80);
    m.vic.vicreg[0x15] = 0x01;
    m.vic.vicreg[0x00] = 95;
    m.vic.vicreg[0x27] = 0x02;
    m.drawFrame([](VIC& v, int raster) {
        if (raster == 0x88) {
            v.recordSpriteReg(26, 0x00, 96);  // 95 to 96: already started at 95
            v.vicreg[0x00] = 96;
        } else if (raster == 0x89) {
            v.recordSpriteReg(26, 0x00, 97);  // 96 to 97: starts at 97
            v.vicreg[0x00] = 97;
        }
    });
    uint16_t bg = m.px(0x88 - 0x33, 200);
    // Window x is sprite X minus 24.
    CHECK(m.px(0x88 - 0x33, 71) != bg, "the sprite moved from 95 did not start at 95");
    CHECK(m.px(0x88 - 0x33, 95) == bg, "the sprite moved from 95 reached past 95 + 23");
    CHECK(m.px(0x89 - 0x33, 72) == bg, "the sprite moved from 96 still started at 96");
    CHECK(m.px(0x89 - 0x33, 73) != bg, "the sprite moved from 96 did not start at 97");
}

// A sprite colour written while the sprite is drawn changes it from the
// second pixel of that cycle's eight, as with the background; the first is
// light grey on the 8565 and keeps the old colour on the 6569 (VICE's
// spritesplit ss-hires-color). Cycle 26 is window pixels 64 to 71.
static void testSpriteColourWrittenMidSprite(bool vic8565)
{
    printf("VIC: a sprite colour written mid-sprite, %s\n", vic8565 ? "8565" : "6569");
    Machine m;
    m.vic.newVic = vic8565;
    for (int i = 0; i < 1000; i++) {
        ram[0x0400 + i] = 0x20;
    }
    overlappingSprites(m, 0x80);
    m.vic.vicreg[0x15] = 0x01;
    m.vic.vicreg[0x00] = 80;  // window pixels 56 to 79
    m.vic.vicreg[0x27] = 0x02;
    m.drawFrame([](VIC& v, int raster) {
        if (raster == 0x88) {
            v.recordSpriteReg(26, 0x27, 0x05);
            v.vicreg[0x27] = 0x05;
        } else if (raster == 0x89) {
            v.vicreg[0x27] = 0x02;
        } else if (raster == 0x8a) {
            v.vicreg[0x27] = 0x05;  // only to read the colour from
        }
    });
    int      row  = 0x88 - 0x33;
    uint16_t was  = m.px(row + 1, 70);
    uint16_t now  = m.px(row + 2, 70);
    uint16_t at64 = m.px(row, 64);
    CHECK(m.px(row, 63) == was, "pixel 63, before the write, changed colour");
    if (vic8565) {
        CHECK((at64 != was) && (at64 != now), "pixel 64, the first of the cycle, is not grey");
    } else {
        CHECK(at64 == was, "pixel 64, the first of the cycle, did not keep the old colour");
    }
    CHECK(m.px(row, 65) == now, "pixel 65 is not the new colour");
    CHECK(m.px(row, 79) == now, "pixel 79 is not the new colour");
}

// $d01d set while an unexpanded sprite is drawn: from that pixel on, the
// expansion flip-flop shifts the data out every other pixel, so the rest of
// the sprite comes out twice as wide (VICE's spritesplit ss-unexp-exp).
// Written for cycle 26 it is read at pixel 14 of a sprite at X 80.
static void testSpriteExpandedMidSprite()
{
    printf("VIC: a sprite expanded mid-sprite stretches from that pixel on\n");
    Machine m;
    for (int i = 0; i < 1000; i++) {
        ram[0x0400 + i] = 0x20;
    }
    overlappingSprites(m, 0x80);
    m.vic.vicreg[0x15] = 0x01;
    m.vic.vicreg[0x00] = 80;  // window pixels 56 on
    m.drawFrame([](VIC& v, int raster) {
        if (raster == 0x88) {
            v.recordSpriteReg(26, 0x1d, 0x01);
            v.vicreg[0x1d] = 0x01;
        } else if (raster == 0x89) {
            v.vicreg[0x1d] = 0x00;
        }
    });
    int      row = 0x88 - 0x33;
    uint16_t bg  = m.px(row, 200);
    // Fourteen pixels as they were, and the last ten bits twice each.
    CHECK(m.px(row, 56 + 33) != bg, "the sprite ended before pixel 33");
    CHECK(m.px(row, 56 + 34) == bg, "the sprite reached past pixel 33");
}

// Sprite 0 is fetched in cycles 58 and 59. Moved, after it has been shown,
// to where the beam gets after that fetch, it shows a second time in the same
// line with the data just fetched: the nine sprite trick of Krestage 3. X 367
// is the first pixel that works (VICE's spritex testsuite, tests 14 to 17).
static void testSpriteShownTwice(uint16_t moveTo, bool twice)
{
    printf("VIC: sprite 0 moved to X %d after it was shown %s again\n", moveTo, twice ? "shows" : "does not show");
    Machine m;
    overlappingSprites(m, 0x80);
    m.vic.vicreg[0x10] = 0x03;
    m.vic.vicreg[0x00] = 0x00;  // 256
    m.vic.vicreg[0x02] = 367 - 256;
    static uint8_t to;
    to = moveTo - 256;
    m.drawFrame([](VIC& v, int raster) {
        if (raster == 0x88) {
            v.recordSpriteReg(50, 0x00, to);
            v.vicreg[0x00] = to;
        } else if (raster == 0x89) {
            v.vicreg[0x00] = 0x00;
        }
    });
    CHECK(((m.vic.vicreg[0x1e] & 0x03) == 0x03) == twice, "$d01e is %02x", m.vic.vicreg[0x1e]);
}

// The light pen: CIA 1 PB4 going low latches the beam into $d013 and $d014,
// once a frame. The values follow the 8565 dump of the testprogs'
// split-tests/lightpen, which this emulation matches.
static void testLightPenLatches()
{
    printf("VIC: the light pen latches X and Y once a frame\n");
    Machine m;
    m.vic.vicreg[0x1a] = 0x08;  // light pen interrupt enabled
    // Cycle 20 is X $30 to the eight pixels: $18, plus one for the 8565.
    m.vic.lightPenLine(true, 0x40, 20);
    CHECK(m.vic.vicreg[0x13] == 0x19, "$d013 is %02x, expected 19", m.vic.vicreg[0x13]);
    CHECK(m.vic.vicreg[0x14] == 0x40, "$d014 is %02x, expected 40", m.vic.vicreg[0x14]);
    CHECK((m.vic.vicreg[0x19] & 0x88) == 0x88, "$d019 is %02x, expected the light pen interrupt", m.vic.vicreg[0x19]);
    m.vic.lightPenLine(false, 0x41, 10);
    m.vic.lightPenLine(true, 0x42, 30);
    CHECK(m.vic.vicreg[0x14] == 0x40, "a second edge in the frame latched line %02x", m.vic.vicreg[0x14]);
}

static void testLightPenLastLine()
{
    printf("VIC: the light pen does not latch on line 311, and latches again at a new frame\n");
    Machine m;
    m.vic.rasterline = 311;
    m.vic.lightPenLine(true, 311, 5);
    CHECK((m.vic.vicreg[0x19] & 0x08) == 0, "line 311 cycle 5 raised $d019 to %02x", m.vic.vicreg[0x19]);
    // Still held low when the next frame begins: it latches with X $d1.
    m.vic.nextRasterline();
    m.vic.nextRasterline();
    CHECK(m.vic.vicreg[0x13] == 0xd1, "$d013 is %02x after the frame began, expected d1", m.vic.vicreg[0x13]);
    CHECK(m.vic.vicreg[0x14] == 0x00, "$d014 is %02x after the frame began, expected 00", m.vic.vicreg[0x14]);
}

int main()
{
    fillCharset();

    printf("VIC rendering\n\n");
    testStandardTextMode();
    testEveryColumnIsFetched();
    testRowAdvancesEveryEightLines();
    testBadLineSuppressionStopsTheRow();
    testSpritesIgnoreYScroll();
    testMulticolourZeroOneIsBackground();
    testForegroundFollowsXScroll();
    testMulticolourTextColours();
    testInvalidModeIsBlack();
    testHiresBitmapColours();
    testMulticolourBitmapColours();
    testMulticolourSpriteColours();
    testSpriteYExpansion();
    testMidLineColourSplit();
    testColourOutsideTheWindowKeepsTheFastPath(59, false);
    testColourOutsideTheWindowKeepsTheFastPath(58, false);
    testColourOutsideTheWindowKeepsTheFastPath(57, true);
    testColourOutsideTheWindowKeepsTheFastPath(18, true);
    testColourOutsideTheWindowKeepsTheFastPath(17, false);
    testColourOutsideTheWindowKeepsTheFastPath(12, false);
    testMidLineBadLineReadsFF();
    testLowerBorderClosesOnLineF7();
    testLowerBorderLateRselWaitsALine();
    testLowerBorderOpensAfterF7();
    testSideBorderKeepsLowerBorderOpen();
    testMidLineBorderSplit();
    testOddXScrollLastMulticolourPixel();
    testBitmapWrapsAtVc1024();
    testOpenBorderDrawsLast24RowLines();
    testSpritesCollideUnderTheBorder();
    testSpritesCollideOffThePicture();
    testSpriteXWrittenMidLine();
    testSpriteShownTwice(367, true);
    testSpriteShownTwice(366, false);
    testThirtyEightColumnEdges();
    testMulticolourSwitchedOnMidCycle();
    testSequencerShortCutsMatchThePixelLoop();
    testSequencerWithVaryingXscrollMatchesThePixelLoop();
    testOpenBorderInBitmapKeepsCharacter();
    testLowestSpriteDecidesPriority();
    testCollisionReadMidLine(200, 0x03);  // the overlap is still to come
    testCollisionReadMidLine(210, 0x00);  // within the twelve pixels lost
    testCollisionReadMidLine(300, 0x00);  // the read took it
    testCollisionReadMidLine(0x7fff, 0x00);  // read at the end of the line
    testCollisionReadRaisesInterrupt();
    testCollisionInterruptOnlyFromEmpty();
    testDenSetMidLine30DelaysDma();
    testPhi1Fetches();
    testSpriteCrunchCarriedIntoNextLine();
    testDataCollisionReadMidLine(150, 0x00, 0x01);  // the sprite is still to come
    testDataCollisionReadMidLine(300, 0x01, 0x00);  // the read took it
    testFirstCollisionBeam();
    testSpritesCollideAllAlongTheLine();
    testSpriteHeldByItsDma();
    testSpriteBeforeItsFetchShowsTheRowBefore();
    testSpriteDisplayEndsAtX164();
    testSpriteDmaCheckedInCycle55();
    testSpriteZeroStartedLateReadsFF();
    testOpenRightBorderPerCycle();
    testSpriteColourWrittenMidSprite(true);
    testSpriteColourWrittenMidSprite(false);
    testSpriteExpandedMidSprite();
    testSpritesCollideInASkippedFrame();
    testSpriteHitsGraphicsInASkippedFrame();
    testSkippedFrameLeavesTheSpritesShown();
    testLightPenLatches();
    testLightPenLastLine();
    printf("\n%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
