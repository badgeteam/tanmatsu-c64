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

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// The choice in a menu's list, and the part of the list that is on screen.
// Nothing here draws or reads a key, so the host tests can run all of it.
//
// The choice skips the rows that cannot be chosen: separators, and the art in
// a disk's directory. Where such rows fill more than the screen, Up and Down
// scroll through them and leave the choice where it is, so it can be off
// screen for a while.
class MenuList {
   public:
    // What is in the list, and how many rows fit. The choice and the window
    // stay where they are, as far as the new list has them.
    void setItems(std::vector<bool> selectable, size_t rowsOnScreen);
    // The first row that can be chosen, with the top of the list on screen.
    void reset();
    // Chooses a row and brings it on screen.
    void select(size_t index);
    // Scrolls no more than it takes to have the choice on screen, with some
    // rows of context before the edge.
    void showChoice();
    bool choiceOnScreen() const;

    // One row. From the ends it goes round, but not for a key that is held
    // down: that stops there.
    void up(bool held);
    void down(bool held);
    // One screen, less a row to keep one's place.
    void pageUp();
    void pageDown();

    size_t choice() const
    {
        return chosen;
    }
    size_t firstRow() const
    {
        return first;
    }

   private:
    std::vector<bool> can;
    size_t            rows   = 1;
    size_t            chosen = 0;
    size_t            first  = 0;

    static const size_t NONE = SIZE_MAX;

    size_t lastFirst() const;
    size_t after(size_t index) const;
    size_t before(size_t index) const;
    void   page(bool forward);
};

// What has to be drawn to turn one screen of rows into another. A row is any
// string that differs where the row looks different.
struct ListChange {
    // The rows on screen move up by this many, or down when it is negative,
    // before the others are drawn over them.
    int                 scroll = 0;
    std::vector<size_t> draw;
};
ListChange listChange(const std::vector<std::string>& shown, size_t shownFirst, const std::vector<std::string>& wanted,
                      size_t first);

// The repeat of a direction that is held down, by the clock: the keyboard and
// the gamepads send no repeats. A step that comes late is not made up for, so
// however slow the drawing is, letting go leaves nothing to come.
class KeyRepeat {
   public:
    // Held this long before the first repeat, then at one pace, and from
    // FAST_AFTER_MS on at a faster one.
    static const uint32_t DELAY_MS      = 350;
    static const uint32_t STEP_MS       = 90;
    static const uint32_t FAST_AFTER_MS = 1200;
    static const uint32_t FAST_STEP_MS  = 35;

    // A direction went down; the caller makes that step itself.
    void press(int direction, uint32_t nowMs);
    // Whether it is time for another step of the direction pressed last, with
    // `held` telling whether that is still down.
    bool due(bool held, uint32_t nowMs);
    int  direction() const
    {
        return which;
    }
    void stop()
    {
        which = 0;
    }

   private:
    int      which = 0;  // 0 for none
    uint32_t since = 0;
    uint32_t next  = 0;
};
