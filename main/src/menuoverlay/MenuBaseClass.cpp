
#include "MenuBaseClass.hpp"
#include <cctype>
#include <utility>
#include "esp_log.h"
#include "menuoverlay/MenuController.hpp"
#include "menuoverlay/MenuDataStore.hpp"
#include "menuoverlay/MenuTypes.hpp"

const static char* TAG = "MenuBaseClass";

MenuBaseClass::MenuBaseClass(std::string title, MenuBaseClass* previousMenu, MenuController* menuController)
{
    this->title          = title;
    this->parentMenu     = previousMenu;
    this->menuController = menuController;
}

MenuBaseClass::~MenuBaseClass() = default;

bool MenuBaseClass::init()
{
    // Implement logic to initialize the menu items
    return true;
};

void MenuBaseClass::update() {
    // Implement logic to update the menu items based on user input
};

std::string MenuBaseClass::getTitle() const
{
    return title;
};

MenuBaseClass* MenuBaseClass::getParentMenu() const
{
    return parentMenu;
};

const std::vector<MenuItem>& MenuBaseClass::getItems() const
{
    return items;
};

size_t MenuBaseClass::rowsOnScreen() const
{
    return static_cast<size_t>(Theme::CONTENT_H / rowHeight());
}

void MenuBaseClass::syncList()
{
    std::vector<bool> selectable;
    selectable.reserve(items.size());
    for (const MenuItem& item : items) {
        selectable.push_back(item.type != MenuItemType::SPACER);
    }
    list.setItems(std::move(selectable), rowsOnScreen());
}

const MenuList& MenuBaseClass::getList()
{
    syncList();
    return list;
}

void MenuBaseClass::navigateBegin()
{
    syncList();
    list.reset();
}

void MenuBaseClass::navigate(menu_overlay_input_type_t direction, bool held)
{
    syncList();
    switch (direction) {
        case MENU_OVERLAY_INPUT_TYPE_UP:
            list.up(held);
            break;
        case MENU_OVERLAY_INPUT_TYPE_DOWN:
            list.down(held);
            break;
        case MENU_OVERLAY_INPUT_TYPE_LEFT:
            list.pageUp();
            break;
        case MENU_OVERLAY_INPUT_TYPE_RIGHT:
            list.pageDown();
            break;
        default:
            break;
    }
}

// The first letter or digit of an item's name, in lower case, or 0. A disk's
// names often start with a space or a dash that is not on this keyboard.
static char initial(const MenuItem& item)
{
    const bool petscii = !item.petscii.empty();
    for (char c : petscii ? item.petscii : item.title) {
        uint8_t code = static_cast<uint8_t>(c);
        if (petscii && (code >= 0xc1) && (code <= 0xda)) {
            code &= 0x7f;  // a shifted letter
        }
        if ((code < 0x80) && isalnum(code)) {
            return static_cast<char>(tolower(code));
        }
    }
    return 0;
}

void MenuBaseClass::navigateTo(char letter)
{
    syncList();
    for (size_t i = 1; i <= items.size(); i++) {
        size_t index = (list.choice() + i) % items.size();
        if ((items[index].type != MenuItemType::SPACER) && (initial(items[index]) == tolower(letter))) {
            list.select(index);
            return;
        }
    }
}

bool MenuBaseClass::showChoice()
{
    syncList();
    if (list.choiceOnScreen()) {
        return false;
    }
    list.showChoice();
    return true;
}

static std::string rowOf(const MenuItem& item)
{
    return item.petscii + '\n' + item.title;
}

std::string MenuBaseClass::row()
{
    syncList();
    return (list.choice() < items.size()) ? rowOf(items[list.choice()]) : "";
}

void MenuBaseClass::chooseRow(const std::string& row)
{
    syncList();
    // From where it was on, since a disk's directory can have the same row
    // twice.
    for (size_t i = 0; i < items.size(); i++) {
        size_t index = (list.choice() + i) % items.size();
        if ((items[index].type != MenuItemType::SPACER) && (rowOf(items[index]) == row)) {
            if (i != 0) {
                list.select(index);
            }
            return;
        }
    }
    list.reset();
}

void MenuBaseClass::activateItem(uint16_t id)
{
    // Implement logic to activate the selected menu item
    if (id >= items.size()) {
        ESP_LOGI(TAG, "Invalid menu item ID: %d", id);
        return;
    }
    MenuItem* item = &items[id];
    if (item->disabled) {
        return;
    }
    switch (item->type) {
        case MenuItemType::ACTION:
            // Perform action
            item->action(item);
            break;
        case MenuItemType::SUBMENU:
            // Open submenu
            ESP_LOGD(TAG, "Opening submenu: %s", item->title.c_str());
            menuController->setCurrentMenu(item->submenu);
            break;
        case MenuItemType::TOGGLE: {
            // Toggle state
            bool checked = menuDataStore->getBool(item->value_name, false);
            menuDataStore->set(item->value_name, !checked);
            checked = menuDataStore->getBool(item->value_name, false);

            ESP_LOGD(TAG, "Toggling toggle item: %s : %s", item->value_name.c_str(), checked ? "on" : "off");
            if (item->action != nullptr) {
                item->action(item);
            }
            break;
        }
        // Add other types as needed
        default:
            break;
    }
}

int MenuBaseClass::rowHeight() const
{
    return Theme::ROW_H;
}
