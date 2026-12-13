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
#include "Datasette.hpp"

// The timing here follows VICE's src/datasette/datasette.c; see
// Datasette.hpp.

void Datasette::insert(const TapImage* image)
{
    stop();
    this->image  = image;
    pos          = 0;
    gapLeft      = 0;
}

void Datasette::eject()
{
    stop();
    image = nullptr;
}

void Datasette::play()
{
    if ((image == nullptr) || playDown) {
        return;
    }
    playDown = true;
    if (motorRunning) {
        start();
    }
}

void Datasette::stop()
{
    playDown = false;
    if (cia != nullptr) {
        cia->flagArmed = false;
    }
    // Nothing will come round to stop the motor now, so stop it here.
    if (stopPending) {
        stopPending  = false;
        motorRunning = false;
    }
}

void Datasette::rewind()
{
    stop();
    pos     = 0;
    gapLeft = 0;
}

// The first edge comes once the motor is up to speed (VICE's
// datasette_start_motor()). A motor still running on from a stop is already
// there, and keeps the edge it has.
void Datasette::start()
{
    if (!cia->flagArmed) {
        cia->armFlag(cia->clk + MOTOR_DELAY);
    }
}

void Datasette::followMotor(bool on)
{
    motorLine    = on;
    motorRunning = on;
    stopPending  = false;
}

void Datasette::setMotor(bool on)
{
    if (on == motorLine) {
        return;
    }
    motorLine = on;
    if (on) {
        stopPending = false;
        if (!motorRunning) {
            motorRunning = true;
            if (playDown) {
                start();
            }
        }
    } else if (motorRunning && !stopPending) {
        if (cia->flagArmed) {
            // It runs on, and the edges with it, until the next one after
            // MOTOR_DELAY (VICE's motor_stop_clk).
            stopPending = true;
            stopAt      = cia->clk + MOTOR_DELAY;
        } else {
            motorRunning = false;
        }
    }
}

// VICE's datasette_read_bit(): the edge, then the gap to the next one.
bool Datasette::flagTime(uint32_t& at)
{
    if (stopPending && (static_cast<int32_t>(at - stopAt) >= 0)) {
        stopPending  = false;
        motorRunning = false;
    }
    if (!motorRunning || !playDown || (image == nullptr)) {
        return false;
    }
    uint32_t gap = gapLeft;
    gapLeft      = 0;
    if (gap == 0) {
        cia->flagEdge();
        gap = image->pulseAt(pos, &pos);
        if (gap == 0) {
            // The end of the tape lets PLAY up.
            stop();
            return false;
        }
    }
    if (gap > MAX_GAP) {
        gapLeft = gap - MAX_GAP;
        gap     = MAX_GAP;
    }
    at += gap;
    return true;
}
