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

// Moving through the lists of the menu: where the choice and the window go,
// which rows have to be drawn for it, and the repeat of a key held down.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "menuoverlay/MenuBaseClass.hpp"
#include "menuoverlay/MenuController.hpp"
#include "menuoverlay/MenuList.hpp"

static int checks   = 0;
static int failures = 0;

#define CHECK(cond, ...)                                  \
    do {                                                  \
        checks++;                                         \
        if (!(cond)) {                                    \
            failures++;                                   \
            printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
            printf(__VA_ARGS__);                          \
            printf("\n");                                 \
        }                                                 \
    } while (0)

// The controller draws, and nothing here does.
void MenuController::setCurrentMenu(MenuBaseClass*)
{
}

static void checkAt(const MenuList& list, size_t choice, size_t first, const char* what)
{
    CHECK((list.choice() == choice) && (list.firstRow() == first), "%s: choice %zu, first %zu, want %zu, %zu", what,
          list.choice(), list.firstRow(), choice, first);
}

static void testFiles()
{
    printf("a list of files: context, pages, the ends\n");
    MenuList list;
    list.setItems(std::vector<bool>(94, true), 11);
    list.reset();
    checkAt(list, 0, 0, "start");
    for (int i = 0; i < 8; i++) list.down(false);
    checkAt(list, 8, 0, "two rows are left below it");
    list.down(false);
    checkAt(list, 9, 1, "one more");
    for (int i = 0; i < 6; i++) list.up(false);
    checkAt(list, 3, 1, "back up, two rows are left above it");
    list.up(false);
    checkAt(list, 2, 0, "one more up");

    list.pageDown();
    checkAt(list, 12, 10, "a page keeps the row on screen");
    list.pageDown();
    checkAt(list, 22, 20, "another");
    list.pageUp();
    checkAt(list, 12, 10, "and back");
    for (int i = 0; i < 20; i++) list.pageDown();
    checkAt(list, 93, 83, "pages stop at the end");
    list.down(true);
    checkAt(list, 93, 83, "a key that is held down stops at the end");
    list.down(false);
    checkAt(list, 0, 0, "a new press goes round");
    list.up(true);
    checkAt(list, 0, 0, "and stops at the top");
    list.up(false);
    checkAt(list, 93, 83, "round the other way");
    for (int i = 0; i < 20; i++) list.pageUp();
    checkAt(list, 0, 0, "pages stop at the top");

    list.select(50);
    checkAt(list, 50, 42, "a jump forward");
    list.select(20);
    checkAt(list, 20, 18, "a jump back");

    // Shorter now, as when files went: as near as it can be.
    list.setItems(std::vector<bool>(15, true), 11);
    checkAt(list, 14, 4, "a list that got shorter");
    list.setItems({}, 11);
    list.down(false);
    list.up(false);
    list.pageDown();
    list.pageUp();
    checkAt(list, 0, 0, "an empty list");
}

static void testArt()
{
    printf("a disk's directory: art cannot be chosen, but can be seen\n");
    // Mount, 3 rows of art, a file, 40 rows of art, a file, 30 rows of art
    std::vector<bool> rows(76, false);
    rows[0] = rows[4] = rows[45] = true;
    MenuList list;
    list.setItems(rows, 24);
    list.reset();
    list.down(false);
    checkAt(list, 4, 0, "over a little art at once");
    int steps = 0;
    while ((list.choice() == 4) && (steps < 100)) {
        size_t before = list.firstRow();
        list.down(true);
        steps++;
        CHECK((list.choice() != 4) || (list.firstRow() == before + 1), "step %d scrolls from %zu to %zu", steps, before,
              list.firstRow());
    }
    checkAt(list, 45, 25, "through much art row by row, to the next file");
    CHECK(list.choiceOnScreen(), "it is not on screen");
    for (int i = 0; i < 100; i++) list.down(true);
    checkAt(list, 45, 52, "the art after the last file");
    CHECK(!list.choiceOnScreen(), "row 45 of 52-75 is on screen");
    list.up(true);
    checkAt(list, 45, 51, "back through it");
    list.showChoice();
    checkAt(list, 45, 42, "shown again");
    for (int i = 0; i < 100; i++) list.up(true);
    checkAt(list, 0, 0, "back at the top");
    list.pageDown();
    checkAt(list, 45, 25, "a page down, to the file on it");

    // Nothing to choose at all
    list.setItems(std::vector<bool>(30, false), 24);
    list.reset();
    for (int i = 0; i < 10; i++) list.down(true);
    CHECK(list.firstRow() == 6, "art alone does not scroll: %zu", list.firstRow());
}

// Whatever the keys are, drawing what listChange() says gives the screen that
// drawing everything gives, and a step costs three rows at most.
static void testDrawing()
{
    printf("what is drawn for a step\n");
    std::vector<bool>        rows;
    std::vector<std::string> names;
    uint32_t                 random = 1;
    auto                     next   = [&random] {
        random = random * 1103515245u + 12345u;
        return (random >> 16) & 0x7fff;
    };
    for (int i = 0; i < 100; i++) {
        rows.push_back(next() % 5 != 0);
        names.push_back(rows.back() ? "file " + std::to_string(i) : "----");
    }
    const size_t height = 11;
    MenuList     list;
    list.setItems(rows, height);
    list.reset();
    std::vector<std::string> screen, shown;
    size_t                   shownFirst = 0;
    int                      wrong = 0, dear = 0;
    for (int i = 0; i < 5000; i++) {
        const unsigned key  = next() % 12;
        const size_t   was  = list.firstRow();
        if (key < 5) list.down(key != 0);
        else if (key < 10) list.up(key != 5);
        else if (key == 10) list.pageDown();
        else list.pageUp();

        std::vector<std::string> wanted(height);
        for (size_t row = 0; row < height; row++) {
            wanted[row] = (list.firstRow() + row == list.choice() ? ">" : " ") + names[list.firstRow() + row];
        }
        ListChange change = listChange(shown, shownFirst, wanted, list.firstRow());
        screen.resize(height);
        std::vector<std::string> moved = screen;
        for (int row = 0; row < static_cast<int>(height); row++) {
            int source = row + change.scroll;
            if ((source >= 0) && (source < static_cast<int>(height))) {
                moved[static_cast<size_t>(row)] = screen[static_cast<size_t>(source)];
            }
        }
        for (size_t row : change.draw) moved[row] = wanted[row];
        screen = moved;
        if (screen != wanted) wrong++;
        const bool step = (key != 0) && (key != 5) && (key < 10) && (i > 0);
        const size_t far = (was > list.firstRow()) ? was - list.firstRow() : list.firstRow() - was;
        if (step && (change.draw.size() > far + 2)) dear++;
        shown      = wanted;
        shownFirst = list.firstRow();
    }
    CHECK(wrong == 0, "%d screens differ from a whole drawing", wrong);
    CHECK(dear == 0, "%d steps drew more than the two rows of the choice and the new ones", dear);

    ListChange same = listChange(shown, shownFirst, shown, shownFirst);
    CHECK(same.draw.empty() && (same.scroll == 0), "the same screen is drawn again");
    ListChange whole = listChange({}, 0, shown, shownFirst);
    CHECK((whole.draw.size() == height) && (whole.scroll == 0), "a new screen draws %zu rows", whole.draw.size());
}

static void testRepeat()
{
    printf("a key held down\n");
    KeyRepeat repeat;
    CHECK(!repeat.due(true, 5000), "a repeat of nothing");

    // Asked every 10 ms, from a clock that is about to go round
    const uint32_t start = UINT32_MAX - 700;
    repeat.press(2, start);
    std::vector<uint32_t> times;
    for (uint32_t t = 0; t < 3000; t += 10) {
        if (repeat.due(true, start + t)) times.push_back(t);
    }
    CHECK(!times.empty() && (times[0] == 350), "the first repeat is after %u ms", times.empty() ? 0 : times[0]);
    int slow = 0, fast = 0, uneven = 0;
    for (size_t i = 1; i < times.size(); i++) {
        const uint32_t gap = times[i] - times[i - 1];
        (times[i] <= 1200) ? slow++ : fast++;
        const uint32_t want = (times[i - 1] < 1200) ? KeyRepeat::STEP_MS : KeyRepeat::FAST_STEP_MS;
        if ((gap + 10 < want) || (gap > want + 10)) uneven++;
    }
    CHECK((slow == 9) && (fast >= 48) && (fast <= 53) && (uneven == 0), "%d slow, %d fast, %d uneven", slow, fast,
          uneven);

    // Let go: not one more, and it does not start again by itself.
    CHECK(!repeat.due(false, start + 3040), "a step after letting go");
    CHECK(!repeat.due(true, start + 4000), "it went on after letting go");

    // Slow drawing: no steps are saved up.
    repeat.press(1, 0);
    CHECK(repeat.due(true, 2000), "no step after two seconds");
    int more = 0;
    for (uint32_t t = 2001; t < 2036; t++) more += repeat.due(true, t);
    CHECK(more <= 2, "%d steps made up for", more);
}

class TestMenu : public MenuBaseClass {
   public:
    TestMenu() : MenuBaseClass("test")
    {
    }
    void add(const char* title, bool selectable = true, const char* petscii = "")
    {
        MenuItem item;
        item.title   = title;
        item.type    = selectable ? MenuItemType::ACTION : MenuItemType::SPACER;
        item.petscii = petscii;
        items.push_back(item);
    }
    // The menu builds its list anew, as when it is entered again.
    void rebuild(std::initializer_list<const char*> titles)
    {
        const std::string was = row();
        items.clear();
        for (const char* title : titles) add(title);
        chooseRow(was);
    }
    size_t choice()
    {
        return getList().choice();
    }
};

static void testNames()
{
    printf("a letter jumps to a name, and a list read again keeps the choice\n");
    TestMenu menu;
    menu.navigateTo('a');
    for (const char* title : {"1942.prg", "Aztec.prg", "batman.prg", "Boulder.prg", "bruce.prg"}) menu.add(title);
    menu.add("ballast", false);
    menu.add("  12", true, " - \xc2Z -");  // a shifted B, after what is no letter
    menu.navigateBegin();
    const size_t want[] = {2, 3, 4, 6, 2};
    for (size_t index : want) {
        menu.navigateTo('b');
        CHECK(menu.choice() == index, "B goes to %zu, want %zu", menu.choice(), index);
    }
    menu.navigateTo('A');
    CHECK(menu.choice() == 1, "A goes to %zu", menu.choice());
    menu.navigateTo('1');
    CHECK(menu.choice() == 0, "1 goes to %zu", menu.choice());
    menu.navigateTo('q');
    CHECK(menu.choice() == 0, "Q, which nothing starts with, goes to %zu", menu.choice());

    menu.navigateTo('a');
    menu.rebuild({"1942.prg", "a new one", "another", "Aztec.prg", "batman.prg"});
    CHECK(menu.choice() == 3, "read again, the choice is %zu, want Aztec at 3", menu.choice());
    menu.rebuild({"other", "card"});
    CHECK(menu.choice() == 0, "on another card the choice is %zu, want the top", menu.choice());
}

int main()
{
    testFiles();
    testArt();
    testDrawing();
    testRepeat();
    testNames();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
