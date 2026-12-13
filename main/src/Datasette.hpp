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
#include "CIA.hpp"
#include "images/TapImage.hpp"

// The C2N datasette, playing a .tap.
//
// It reaches the C64 three ways. Its read line goes to CIA 1's FLAG input,
// where each falling edge sets bit 4 of ICR. Its sense switch, closed while
// PLAY (or any key) is down, pulls bit 4 of the 6510's port low. And bit 5 of
// the port drives the motor through a transistor, so the motor runs while
// that bit is not driven high. The tape only moves while the motor runs and
// PLAY is down.
//
// How the motor and the pulses are timed follows VICE
// (src/datasette/datasette.c, datasette_read_bit(), datasette_set_motor() and
// datasette_start_motor(), by Andreas Boose, Andreas Matthies and Marco van
// den Heuvel, GPL v2 or later): the first edge comes MOTOR_DELAY cycles after
// the motor starts, the motor runs on for MOTOR_DELAY cycles after it is told
// to stop, a stop is noticed at the next edge, and a gap longer than MAX_GAP
// is waited out in pieces of at most that, the motor being looked at between
// them. VICE's wobble and azimuth error are left out, so a run is the same
// every time.
//
// Everything is timed on CIA 1's clock: the CIA wakes this up on the cycle of
// each edge (CiaFlagSource), so the edge lands in ICR on its exact cycle
// whenever the CIA is brought up to date, and the CPU's loop has nothing to
// look at. Without a tape nothing is ever armed.
class Datasette : public CiaFlagSource {
   public:
    static const uint32_t MOTOR_DELAY = 32000;
    static const uint32_t MAX_GAP     = 100000;

    void attach(CIA* cia) { this->cia = cia; }

    // Takes the image, which must stay alive until eject(); rewinds to the
    // start, and leaves the buttons up.
    void insert(const TapImage* image);
    void eject();
    bool inserted() const { return image != nullptr; }

    // The buttons. stop() is also what the end of the tape and a reset do.
    void play();
    void stop();
    bool playing() const { return playDown; }
    // Back to the start of the tape. STOP goes up first: a datasette cannot
    // rewind with PLAY down.
    void rewind();

    // The sense line: true while PLAY holds the switch closed.
    bool senseDown() const { return playDown; }

    // The port's motor line, as the C64 drives it at cia->clk. Only
    // followed while PLAY is down: nothing can move the tape otherwise.
    void setMotor(bool on);
    // Where the motor line is when PLAY goes down, the line not having been
    // followed since STOP: the motor is taken to be where the line says,
    // with no run on.
    void followMotor(bool on);
    bool motorOn() const { return motorRunning; }

    // Where the tape is, in bytes of pulse data, for the tests and the menu.
    size_t position() const { return pos; }
    size_t length() const { return (image != nullptr) ? image->size() : 0; }

    bool flagTime(uint32_t& at) override;

   private:
    CIA*            cia   = nullptr;
    const TapImage* image = nullptr;
    size_t          pos   = 0;
    bool            playDown = false;
    bool            motorLine = false;
    // The motor itself, which runs on for MOTOR_DELAY after the line goes.
    bool            motorRunning = false;
    bool            stopPending  = false;
    uint32_t        stopAt       = 0;
    // What is left of a gap longer than MAX_GAP.
    uint32_t        gapLeft      = 0;
    void            start();
};
