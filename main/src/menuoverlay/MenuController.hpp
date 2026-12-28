#pragma once

#include <string>
#include <vector>
#include "MenuTypes.hpp"
#include "menuoverlay/MenuDataStore.hpp"
#include "pax_types.h"

class C64Emu;

class MenuController {
   private:
    C64Emu* c64emu;

    MenuBaseClass* rootMenu;
    MenuBaseClass* currentMenu;
    MenuBaseClass* previousMenu = nullptr;  // the one on screen

    int prevJoystick;

    // Something was put in since the last render().
    bool dirty = false;

    // What the rows on screen show, so render() draws only what changes: see
    // listChange(). Empty when nothing of it can stay.
    std::vector<std::string> shownRows;
    size_t                   shownFirst = 0;

    MenuBaseClass*       menusList;
    const MenuDataStore* menuDataStore = MenuDataStore::getInstance();

    bool visible = false;

    static void drawMenu();
    pax_buf_t*  fb;

    void drawRow(size_t row, const MenuItem* item, bool selected);
    void scrollRows(int count, size_t rows);

   public:
    MenuController();

    C64Emu* getC64Emu() const
    {
        return c64emu;
    }

    void init(C64Emu* c64emu);
    // What a key does to the menu. It shows at the next poll(), so that keys
    // that came while the last screen was drawn need one drawing, not one
    // each. `held` is for the repeats of a key that is held down.
    void handleInput(menu_overlay_input_type_t type, bool held = false);
    // A letter or digit: to the next item whose name starts with it.
    void jumpTo(char letter);

    // Render the current menu to the framebuffer and update the display
    void render();
    void drawChrome(int currentJoystick);
    void drawScrollbar(size_t first, size_t rows, size_t total, size_t visible);
    // Called regularly; renders when there was input, or when the menu on
    // screen says it has gone stale.
    void poll();

    void show();
    void hide();
    void toggle();
    bool getVisible() const;

    void setCurrentMenu(MenuBaseClass* menu);
    void gotoRootMenu()
    {
        setCurrentMenu(rootMenu);
    }

    void draw();

    // Add any additional methods you might need
};