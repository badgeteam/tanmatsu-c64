#pragma once
#include "Theme.hpp"

#include <cstdint>
#include <string>
#include <vector>
#include "MenuDataStore.hpp"
#include "MenuList.hpp"
#include "MenuTypes.hpp"
#include "menuoverlay/MenuController.hpp"

class MenuBaseClass {
   private:
    MenuBaseClass*       parentMenu;
    MenuDataStore* const menuDataStore = MenuDataStore::getInstance();
    // The choice, and which part of the items is on screen. A menu may hold
    // far more of them than fit.
    MenuList             list;

    // Tells the list what `items` holds now: the menus change it as they like.
    void syncList();

   protected:
    std::string           title;
    MenuController*       menuController;
    std::vector<MenuItem> items;

    // For a menu that builds its items anew and wants the choice to stay on
    // the same one: what row() gave before, handed to chooseRow() after. An
    // item that has gone puts the choice at the top.
    std::string row();
    void        chooseRow(const std::string& row);

   public:
    MenuBaseClass(std::string title, MenuBaseClass* previousMenu = nullptr, MenuController* menuController = nullptr);

    // Use for menu list to find menus by name
    MenuBaseClass* next = nullptr;

    virtual ~MenuBaseClass();

    // Override to implement specific menu behavior
    virtual bool init();

    virtual void update();

    // True when what is on screen no longer matches what update() would show,
    // for a menu whose contents change without any key being pressed.
    virtual bool isStale()
    {
        return false;
    }

    std::string getTitle() const;

    // Menu structure
    MenuBaseClass*        getParentMenu() const;
    const std::vector<MenuItem>& getItems() const;

    // How tall a row is on this screen. A settings list is short and can
    // afford to breathe; a directory of a hundred entries cannot.
    virtual int rowHeight() const;
    size_t      rowsOnScreen() const;

    // Where the choice is and what is on screen, for the items as they are now.
    const MenuList& getList();

    // Called as the menu is entered.
    virtual void navigateBegin();
    // One step, by a key, or by one that is held down.
    void         navigate(menu_overlay_input_type_t direction, bool held);
    // To the next item whose name starts with this letter or digit.
    void         navigateTo(char letter);
    // Brings a choice that was scrolled off the screen back; false if it was
    // there already.
    bool         showChoice();

    // Activate a menu item
    void activateItem(uint16_t id);
};