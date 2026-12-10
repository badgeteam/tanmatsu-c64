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
#include "C64Mouse.hpp"

#include <math.h>

// Joystick line bits, active low on the port (VICE's JOYPORT_*)
static const uint8_t JOY_UP    = 0x01;
static const uint8_t JOY_LEFT  = 0x04;
static const uint8_t JOY_RIGHT = 0x08;
static const uint8_t JOY_FIRE  = 0x10;

// The 1351 driver reads the pots as a delta mod 128 (mod 64 once the noise
// bit is dropped), so a bigger step between two reads comes out as a move the
// wrong way. VICE caps the step at this (mouse.c, MOUSE_MAX_DIFF).
static const float MAX_DIFF = 63.0f;

// The KoalaPad follows the host position halved, or it moves too fast
// (mouse_paddle.c, PADDLE_DIV).
static const int PADDLE_DIV = 2;

void C64Mouse::setMode(int newMode, int newPort)
{
    if (newPort != 1 && newPort != 2) {
        newPort = 1;
    }
    if (newMode != mode) {
        moveX = moveY = 0.0f;
        pos1351X = pos1351Y = 0;
        rawX = rawY = 0;
        oldX = oldY = 0;
        padX = padY = 128;
    }
    mode = newMode;
    port = newPort;
}

void C64Mouse::addMotion(int dx, int dy)
{
    if (mode == OFF) {
        return;
    }
    // VICE's mouse_move(): a host mouse grows y downwards, the C64 upwards
    moveX += (float)dx;
    moveY -= (float)dy;
}

void C64Mouse::setButtons(uint8_t b)
{
    buttons = b;
}

void C64Mouse::frame()
{
    if (mode == OFF) {
        return;
    }
    if (mode == MOUSE_1351) {
        // VICE mouse_move_apply_limit(): cap the larger axis at MAX_DIFF and
        // scale the other one with it, so the direction is kept. What is
        // over the cap is dropped, as in VICE.
        if (fabsf(moveX) >= fabsf(moveY)) {
            if (moveX > MAX_DIFF) {
                moveY *= MAX_DIFF / moveX;
                moveX = MAX_DIFF;
            } else if (moveX < -MAX_DIFF) {
                moveY *= -MAX_DIFF / moveX;
                moveX = -MAX_DIFF;
            }
        } else {
            if (moveY > MAX_DIFF) {
                moveX *= MAX_DIFF / moveY;
                moveY = MAX_DIFF;
            } else if (moveY < -MAX_DIFF) {
                moveX *= -MAX_DIFF / moveY;
                moveY = -MAX_DIFF;
            }
        }
        // VICE mouse_poll(): the whole part moves, the fraction waits
        int16_t dx = (int16_t)moveX;
        int16_t dy = (int16_t)moveY;
        pos1351X   = (int16_t)(pos1351X + dx);
        pos1351Y   = (int16_t)(pos1351Y + dy);
        moveX -= dx;
        moveY -= dy;
    } else {
        // VICE mouse_paddle_update(): the pot follows the halved absolute
        // position and stops at either end, so moving back responds at once
        int16_t dx = (int16_t)moveX;
        int16_t dy = (int16_t)moveY;
        moveX -= dx;
        moveY -= dy;
        rawX += dx;
        rawY += dy;
        int16_t newX = (int16_t)(rawX / PADDLE_DIV);
        int16_t newY = (int16_t)(rawY / PADDLE_DIV);
        int     x    = padX + newX - oldX;
        int     y    = padY + newY - oldY;
        oldX         = newX;
        oldY         = newY;
        padX         = (uint8_t)(x > 255 ? 255 : (x < 0 ? 0 : x));
        padY         = (uint8_t)(y > 255 ? 255 : (y < 0 ? 0 : y));
    }
}

bool C64Mouse::selected(uint8_t cia1PortA) const
{
    // VICE c64cia1.c store_ciapa(): set_joyport_pot_mask((b >> 6) & 3).
    // Mask bit 0 is port 1, bit 1 port 2; with both set the two ports' pots
    // are in parallel, and an open pot on the other port leaves this one's
    // value as it is (joyport.c, calc_parallel_paddle_value).
    uint8_t mask = (uint8_t)((cia1PortA >> 6) & 3);
    return (mask & (port == 1 ? 1 : 2)) != 0;
}

uint8_t C64Mouse::potX(uint8_t cia1PortA) const
{
    if (mode == OFF || !selected(cia1PortA)) {
        return 0xff;
    }
    if (mode == MOUSE_1351) {
        // mouse_1351.c mouse_get_1351_x()
        return (uint8_t)((pos1351X & 0x7f) + 0x40);
    }
    // mouse_paddle.c joyport_koalapad_pot_x(): 255 - (0xff - pot_val.x)
    return padX;
}

uint8_t C64Mouse::potY(uint8_t cia1PortA) const
{
    if (mode == OFF || !selected(cia1PortA)) {
        return 0xff;
    }
    if (mode == MOUSE_1351) {
        // mouse_1351.c mouse_get_1351_y()
        return (uint8_t)((pos1351Y & 0x7f) + 0x40);
    }
    // mouse_paddle.c mouse_get_paddle_y(): 0xff - pot_val.y. pot_val.y
    // follows the C64's upward y, so the pad's y grows downwards.
    return (uint8_t)(0xff - padY);
}

uint8_t C64Mouse::joyBits(int onPort) const
{
    if (mode == OFF || onPort != port) {
        return 0xff;
    }
    uint8_t pulled = 0;
    if (mode == MOUSE_1351) {
        // mouse_1351.c: left button is fire, right button is up
        if (buttons & C64MOUSE_BUTTON_LEFT) pulled |= JOY_FIRE;
        if (buttons & C64MOUSE_BUTTON_RIGHT) pulled |= JOY_UP;
    } else {
        // mouse_paddle.c paddles_button_left/right(): the KoalaPad's two
        // buttons are the joystick's left and right lines
        if (buttons & C64MOUSE_BUTTON_LEFT) pulled |= JOY_LEFT;
        if (buttons & C64MOUSE_BUTTON_RIGHT) pulled |= JOY_RIGHT;
    }
    return (uint8_t)~pulled;
}
