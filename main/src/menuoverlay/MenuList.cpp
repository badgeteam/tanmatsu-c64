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
#include "MenuList.hpp"
#include <algorithm>
#include <utility>

void MenuList::setItems(std::vector<bool> selectable, size_t rowsOnScreen)
{
    can   = std::move(selectable);
    rows  = std::max<size_t>(rowsOnScreen, 1);
    first = std::min(first, lastFirst());
    if ((chosen >= can.size()) || !can[chosen]) {
        size_t next = (chosen < can.size()) ? after(chosen) : NONE;
        size_t prev = before(std::min(chosen, can.size()));
        chosen      = (next != NONE) ? next : (prev != NONE) ? prev : 0;
        showChoice();
    }
}

void MenuList::reset()
{
    first  = 0;
    chosen = 0;
    if (!can.empty() && !can[0]) {
        size_t next = after(0);
        chosen      = (next != NONE) ? next : 0;
    }
}

void MenuList::select(size_t index)
{
    if (index < can.size()) {
        chosen = index;
        showChoice();
    }
}

size_t MenuList::lastFirst() const
{
    return (can.size() > rows) ? can.size() - rows : 0;
}

size_t MenuList::after(size_t index) const
{
    for (size_t i = index + 1; i < can.size(); i++) {
        if (can[i]) return i;
    }
    return NONE;
}

size_t MenuList::before(size_t index) const
{
    for (size_t i = index; i-- > 0;) {
        if (can[i]) return i;
    }
    return NONE;
}

bool MenuList::choiceOnScreen() const
{
    return (chosen >= first) && (chosen < first + rows);
}

void MenuList::showChoice()
{
    const size_t context = std::min<size_t>((rows >= 16) ? 3 : 2, (rows - 1) / 2);
    if (chosen < first + context) {
        first = (chosen > context) ? chosen - context : 0;
    } else if (chosen + context >= first + rows) {
        first = chosen + context + 1 - rows;
    }
    first = std::min(first, lastFirst());
}

void MenuList::down(bool held)
{
    size_t next = after(chosen);
    if ((next != NONE) && (next <= first + rows) && (chosen < first + rows)) {
        select(next);
    } else if (first < lastFirst()) {
        first++;
    } else if ((next == NONE) && !held) {
        reset();
    }
}

void MenuList::up(bool held)
{
    size_t prev = before(chosen);
    if ((prev != NONE) && (prev + 1 >= first) && (chosen >= first)) {
        select(prev);
    } else if (first > 0) {
        first--;
    } else if ((prev == NONE) && !held && !can.empty()) {
        first       = lastFirst();
        size_t last = before(can.size());
        if (last != NONE) {
            chosen = last;
        }
    }
}

void MenuList::page(bool forward)
{
    const size_t step = (rows > 1) ? rows - 1 : 1;
    size_t       aim;
    if (forward) {
        first = std::min(first + step, lastFirst());
        aim   = std::min(chosen + step, can.empty() ? 0 : can.size() - 1);
    } else {
        first = (first > step) ? first - step : 0;
        aim   = (chosen > step) ? chosen - step : 0;
    }
    // The nearest row that can be chosen, first the way it goes, then back,
    // but only among those on screen now.
    size_t next = ((aim < can.size()) && can[aim]) ? aim : NONE;
    if (next == NONE) {
        size_t there = forward ? after(aim) : before(aim);
        size_t back  = forward ? before(aim) : after(aim);
        for (size_t i : {there, back}) {
            if ((next == NONE) && (i != NONE) && (i >= first) && (i < first + rows)) next = i;
        }
    }
    if ((next != NONE) && (forward ? (next >= chosen) : (next <= chosen))) {
        select(next);
    }
}

void MenuList::pageUp()
{
    page(false);
}

void MenuList::pageDown()
{
    page(true);
}

ListChange listChange(const std::vector<std::string>& shown, size_t shownFirst, const std::vector<std::string>& wanted,
                      size_t first)
{
    ListChange change;
    const int  rows = static_cast<int>(wanted.size());
    const int  move = static_cast<int>(first) - static_cast<int>(shownFirst);
    if ((shown.size() == wanted.size()) && (move > -rows) && (move < rows)) {
        change.scroll = move;
    }
    for (int row = 0; row < rows; row++) {
        const int from = row + change.scroll;
        if ((shown.size() != wanted.size()) || (from < 0) || (from >= rows) ||
            (shown[static_cast<size_t>(from)] != wanted[static_cast<size_t>(row)])) {
            change.draw.push_back(static_cast<size_t>(row));
        }
    }
    return change;
}

void KeyRepeat::press(int direction, uint32_t nowMs)
{
    which = direction;
    since = nowMs;
    next  = nowMs + DELAY_MS;
}

bool KeyRepeat::due(bool held, uint32_t nowMs)
{
    if (!held) {
        which = 0;
    }
    if ((which == 0) || (static_cast<int32_t>(nowMs - next) < 0)) {
        return false;
    }
    const uint32_t step = (nowMs - since >= FAST_AFTER_MS) ? FAST_STEP_MS : STEP_MS;
    next += step;
    if (static_cast<int32_t>(nowMs - next) >= 0) {
        next = nowMs + 1;
    }
    return true;
}
