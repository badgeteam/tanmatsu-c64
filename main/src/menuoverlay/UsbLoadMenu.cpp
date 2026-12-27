#include "UsbLoadMenu.hpp"
#include <dirent.h>
#include <cstdio>
#include <string>
#include "C64Emu.hpp"
#include "ExternalCmds.hpp"
#include "SDCard.hpp"
#include "esp_log.h"
#include "freertos/idf_additions.h"
#include "images/CbmImage.hpp"
#include "menuoverlay/ImageMenu.hpp"
#include "menuoverlay/MenuController.hpp"
#include "menuoverlay/MenuTypes.hpp"
#include "portmacro.h"
#include "usb_msc.h"

static const char* TAG = "UsbLoadMenu";

#define USB_PRG_PATH "/usb"

static std::string usbPath(const std::string& filename)
{
    return std::string(USB_PRG_PATH "/") + filename;
}

UsbLoadMenu::UsbLoadMenu(std::string title, MenuBaseClass* previousMenu, MenuController* menuController)
    : MenuBaseClass(title, previousMenu, menuController)
{
    c64emu = menuController->getC64Emu();
}

UsbLoadMenu::~UsbLoadMenu()
{
    delete imageMenu;
}

void UsbLoadMenu::displayMenu()
{
    items.clear();

    if (!mounted) {
        MenuItem item = MenuItem();
        item.id       = 0;
        item.title    = "(No USB disk mounted)";
        item.type     = MenuItemType::SPACER;
        items.push_back(item);
        return;
    }

    if (entries.empty()) {
        MenuItem item = MenuItem();
        item.id       = 0;
        item.title    = "(no files found)";
        item.type     = MenuItemType::SPACER;
        items.push_back(item);
        return;
    }

    // Every file goes in the list; the menu overlay scrolls it. Paging was
    // only ever there because the overlay drew every item it was given.
    uint16_t id_count = 0;
    for (size_t i = 0; i < entries.size(); i++) {
        const std::string filename = entries[i];

        MenuItem item = MenuItem();
        item.id       = id_count++;
        item.title    = filename;
        item.type     = MenuItemType::ACTION;
        item.action   = [this, filename](MenuItem* menuItem) {
            (void)menuItem;
            this->openFile(filename);
        };
        items.push_back(item);
    }
}

void UsbLoadMenu::refreshEntries()
{
    // Held across the walk so the drive cannot be unmounted halfway through.
    usb_msc_lock();
    seenGeneration = usb_msc_generation();
    mounted        = usb_msc_mounted();
    if (mounted) {
        entries = SDCard::listLoadableFiles(USB_PRG_PATH);
    } else {
        entries.clear();
    }
    usb_msc_unlock();
}

void UsbLoadMenu::openFile(const std::string& filename)
{
    // The listing may belong to a drive that has since gone. Reread it rather
    // than reset the C64 for a file that is not there.
    if (isStale()) {
        ESP_LOGW(TAG, "USB drive changed, not loading %s", filename.c_str());
        return;
    }
    switch (imageFormatFromName(filename)) {
        case ImageFormat::PRG:
            loadPrg(filename);
            break;
        case ImageFormat::T64:
        case ImageFormat::D64:
            openImage(filename);
            break;
        case ImageFormat::TAP:
            loadTap(filename);
            break;
        case ImageFormat::CRT:
            attachCartridge(filename);
            break;
        default:
            ESP_LOGE(TAG, "cannot load %s", filename.c_str());
            break;
    }
}

void UsbLoadMenu::loadPrg(const std::string& filename)
{
    ExternalCmds* ext = &c64emu->externalCmds;

    // Reset first so the program lands in a clean machine, then let the
    // kernal finish starting up before dropping it into RAM.
    ext->reset();
    ext->waitForReady(8000);
    ext->loadPrgFromPath(usbPath(filename).c_str());
    vTaskDelay(1000 / portTICK_PERIOD_MS);
    menuController->hide();
}

// A tape is played rather than picked apart: it goes in the datasette with
// PLAY down and the kernal LOADs whatever is on it, turbo loaders included.
void UsbLoadMenu::loadTap(const std::string& filename)
{
    ExternalCmds* ext = &c64emu->externalCmds;

    ext->reset();
    ext->waitForReady(8000);
    if (!ext->insertTapeFromPath(usbPath(filename).c_str())) {
        ESP_LOGE(TAG, "could not put %s in the datasette", filename.c_str());
    }
    menuController->hide();
}

// A cartridge goes in the port and the C64 starts from it, so there is
// nothing to wait for and nothing to type.
void UsbLoadMenu::attachCartridge(const std::string& filename)
{
    if (c64emu->externalCmds.attachCartridgeFromPath(usbPath(filename).c_str())) {
        if (c64emu->externalCmds.freezerAttached()) {
            // Its button is in the main menu, so that is what opens next.
            menuController->gotoRootMenu();
        }
        menuController->hide();
    }
}

void UsbLoadMenu::openImage(const std::string& filename)
{
    if (imageMenu == nullptr) {
        imageMenu = new ImageMenu(filename, this, menuController);
        imageMenu->init();
    }

    if (!imageMenu->openImage(usbPath(filename))) {
        ESP_LOGE(TAG, "no loadable programs in %s", filename.c_str());
        // openImage() still leaves a readable placeholder in the submenu, so
        // show it rather than silently ignoring the selection.
    }
    menuController->setCurrentMenu(imageMenu);
}

// Entering the menu starts again at the first page and rereads the directory,
// so a disk plugged in while the menu was closed shows up.
void UsbLoadMenu::navigateBegin()
{
    needsRefresh = true;
    MenuBaseClass::navigateBegin();
}

// The drive was mounted or unmounted since the listing was read.
bool UsbLoadMenu::isStale()
{
    return usb_msc_generation() != seenGeneration;
}

void UsbLoadMenu::update()
{
    if (needsRefresh || isStale()) {
        // A drive that came or went while the menu was up replaces every row,
        // and the old selection may point past the end of the new list.
        if (!needsRefresh) {
            MenuBaseClass::navigateBegin();
            menuController->redrawAll();
        }
        needsRefresh = false;
        refreshEntries();
        displayMenu();
    }
}

bool UsbLoadMenu::init()
{
    ESP_LOGI(TAG, "initializing usb load menu");
    needsRefresh = true;
    displayMenu();
    return true;
}
