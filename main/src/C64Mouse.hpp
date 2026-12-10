/*
 A host mouse seen by the C64 as a Commodore 1351 or as a KoalaPad.

 What the C64 reads follows VICE (src/joyport/mouse.c, mouse_1351.c and
 mouse_paddle.c, and src/joyport/joyport.c for the pot port select):

   Written by
    Marco van den Heuvel <blackystardust68@yahoo.com>
    Andreas Boose <viceteam@t-online.de>
   This file is part of VICE, the Versatile Commodore Emulator.

 VICE is under the GNU General Public License, version 2 or (at your option)
 any later version. This file is under version 3 or later, like the rest of
 this project.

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
#ifndef C64MOUSE_H
#define C64MOUSE_H

#include <stdint.h>

// Button bits of what the host mouse reports, as in a HID boot report
static const uint8_t C64MOUSE_BUTTON_LEFT  = 0x01;
static const uint8_t C64MOUSE_BUTTON_RIGHT = 0x02;

class C64Mouse {
   public:
    enum Mode { OFF = 0, MOUSE_1351 = 1, KOALAPAD = 2 };

    // Mode, and the control port (1 or 2) the device is plugged into.
    // Changing the mode clears pending motion and the 1351 counters, and
    // recentres the KoalaPad.
    void setMode(int mode, int port);
    int  getMode() const { return mode; }
    int  getPort() const { return port; }

    // Host motion since the last call: x grows to the right, y grows
    // downwards, as a USB mouse reports it. Buttons are C64MOUSE_BUTTON_*.
    void addMotion(int dx, int dy);
    void setButtons(uint8_t buttons);

    // Once per emulated frame. Moves the position the C64 sees.
    void frame();

    // What the SID reads on $d419 / $d41a. `cia1PortA` is CIA 1 port A as
    // the lines see it, (PRA | ~DDRA): bits 6 and 7 pick which control
    // port's pots reach the SID. 0xff when the device is not selected, which
    // is what an open pot reads.
    uint8_t potX(uint8_t cia1PortA) const;
    uint8_t potY(uint8_t cia1PortA) const;

    // Joystick lines the buttons pull low on control port `port`, active
    // low: 0xff when nothing is pressed or the device is on the other port.
    uint8_t joyBits(int port) const;

   private:
    bool selected(uint8_t cia1PortA) const;

    int     mode    = OFF;
    int     port    = 1;
    uint8_t buttons = 0;

    // Motion not yet handed to the C64. The 1351 sees y growing upwards.
    float moveX = 0.0f;
    float moveY = 0.0f;

    // 1351: the counters behind the pots, kept mod 128 when read
    int16_t pos1351X = 0;
    int16_t pos1351Y = 0;

    // KoalaPad: absolute host position, halved, and the pots it drives
    int32_t rawX   = 0;
    int32_t rawY   = 0;
    int16_t oldX   = 0;
    int16_t oldY   = 0;
    uint8_t padX   = 128;
    uint8_t padY   = 128;
};

#endif
