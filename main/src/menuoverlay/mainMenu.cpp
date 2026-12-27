#include "MainMenu.hpp"
#include "Config.hpp"
#include "C64Emu.hpp"
#include "C64Mouse.hpp"
#include "LoadMenu.hpp"
#include "MenuDataStore.hpp"
#include "UsbLoadMenu.hpp"
#include "esp_log.h"
#include "nvs.h"
#include "menuoverlay/MenuController.hpp"
#include "menuoverlay/MenuDataStore.hpp"
#include "menuoverlay/MenuTypes.hpp"

extern "C" {
#include "bsp/audio.h"
#include "sid/sid.hpp"
#include "bsp/device.h"
}

// Data store key holding the joystick port, 1 or 2
static const char* JOYSTICK_PORT_VALUE_NAME = "kb_joystick_port";

// Most games use port 2
static const int JOYSTICK_PORT_DEFAULT = 2;

static const char* const SID_MODEL_VALUE_NAME = "sid_model";

// The SID model is kept in NVS so the choice survives a reboot. Nothing else
// in the menu is remembered yet; this namespace is where more would go.
static const char* const SETTINGS_NVS_NAMESPACE = "c64";

static int loadSidModel()
{
    nvs_handle_t handle;
    int32_t      model = DEFAULT_SIDMODEL;
    if (nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
        nvs_get_i32(handle, SID_MODEL_VALUE_NAME, &model);
        nvs_close(handle);
    }
    return model == SIDMODEL_6581 ? SIDMODEL_6581 : SIDMODEL_8580;
}

static void saveSidModel(int model)
{
    nvs_handle_t handle;
    esp_err_t    err = nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_i32(handle, SID_MODEL_VALUE_NAME, model);
        if (err == ESP_OK) {
            err = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    if (err != ESP_OK) {
        ESP_LOGW("MainMenu", "Could not store the SID model: %s", esp_err_to_name(err));
    }
}

static const char* const DIGI_BOOST_VALUE_NAME = "digi_boost";

static std::string digiBoostTitle(bool on)
{
    return on ? "Digi boost (8580): on" : "Digi boost (8580): off";
}

static std::string sidModelTitle(int model)
{
    return model == SIDMODEL_6581 ? "SID chip: 6581 (original)" : "SID chip: 8580 (later)";
}

static std::string joystickPortTitle(int port)
{
    return "Joystick port: " + std::to_string(port);
}

// Data store keys for the mouse: what it pretends to be, and its control port
static const char* const MOUSE_MODE_VALUE_NAME = "mouse_mode";
static const char* const MOUSE_PORT_VALUE_NAME = "mouse_port";

// The 1351 and the KoalaPad were both usually plugged into port 1
static const int MOUSE_PORT_DEFAULT = 1;

static std::string mouseModeTitle(int mode)
{
    switch (mode) {
        case C64Mouse::MOUSE_1351:
            return "USB mouse: 1351 mouse";
        case C64Mouse::KOALAPAD:
            return "USB mouse: KoalaPad";
        default:
            return "USB mouse: off";
    }
}

static std::string mousePortTitle(int port)
{
    return "Mouse port: " + std::to_string(port);
}

// Not a data store key: the row's title follows whether a cartridge is in.
static const char* const CARTRIDGE_VALUE_NAME = "cartridge";

static std::string cartridgeTitle(bool attached)
{
    return attached ? "Remove cartridge and reset" : "Cartridge: none";
}

// Nor is this: the freezer cartridge's button, a row that is there only while
// such a cartridge is.
static const char* const FREEZE_VALUE_NAME = "freeze";

// Not data store keys either: the datasette's state, and its rewind button.
static const char* const TAPE_VALUE_NAME   = "tape";
static const char* const REWIND_VALUE_NAME = "tape_rewind";

static std::string tapeTitle(bool inserted, bool playing, unsigned percent)
{
    if (!inserted) {
        return "Tape: none";
    }
    return std::string(playing ? "Tape: PLAY " : "Tape: STOP ") + std::to_string(percent) + "%";
}

MainMenu::MainMenu(std::string title, MenuBaseClass* previousMenu, MenuController* menuController)
    : MenuBaseClass(title, previousMenu, menuController)
{
    // Nothing else to do here
    c64emu = menuController->getC64Emu();
}

MainMenu::~MainMenu() {};

void MainMenu::updateFreezeItem()
{
    bool shown  = !items.empty() && (items.front().value_name == FREEZE_VALUE_NAME);
    bool wanted = c64emu->externalCmds.freezerAttached();
    if (shown == wanted) {
        return;
    }
    if (wanted) {
        MenuItem freeze_item;
        freeze_item.id         = 0;
        freeze_item.title      = "Freeze (button on the cartridge)";
        freeze_item.type       = MenuItemType::ACTION;
        freeze_item.value_name = FREEZE_VALUE_NAME;
        freeze_item.action     = [this](MenuItem* item) {
            (void)item;
            if (this->c64emu->externalCmds.pressFreeze()) {
                this->menuController->hide();
            }
        };
        items.insert(items.begin(), freeze_item);
    } else {
        items.erase(items.begin());
    }
    // Every row moved. The selection goes to the top, so with a freezer in
    // the port the power button and ENTER press its button.
    navigateBegin();
    menuController->redrawAll();
}

void MainMenu::update()
{
    updateFreezeItem();
    // The port can also be switched with F5, so keep the title in sync with the data store
    for (auto& item : items) {
        if (item.value_name == JOYSTICK_PORT_VALUE_NAME) {
            item.title = joystickPortTitle(menuDataStore->getInt(JOYSTICK_PORT_VALUE_NAME, JOYSTICK_PORT_DEFAULT));
        } else if (item.value_name == SID_MODEL_VALUE_NAME) {
            item.title = sidModelTitle(menuDataStore->getInt(SID_MODEL_VALUE_NAME, DEFAULT_SIDMODEL));
        } else if (item.value_name == DIGI_BOOST_VALUE_NAME) {
            item.title = digiBoostTitle(menuDataStore->getBool(DIGI_BOOST_VALUE_NAME, true));
        } else if (item.value_name == MOUSE_MODE_VALUE_NAME) {
            item.title = mouseModeTitle(menuDataStore->getInt(MOUSE_MODE_VALUE_NAME, C64Mouse::OFF));
        } else if (item.value_name == MOUSE_PORT_VALUE_NAME) {
            item.title = mousePortTitle(menuDataStore->getInt(MOUSE_PORT_VALUE_NAME, MOUSE_PORT_DEFAULT));
        } else if (item.value_name == CARTRIDGE_VALUE_NAME) {
            item.title = cartridgeTitle(c64emu->externalCmds.cartridgeAttached());
        } else if (item.value_name == TAPE_VALUE_NAME) {
            ExternalCmds& ext = c64emu->externalCmds;
            item.title        = tapeTitle(ext.tapeInserted(), ext.tapePlaying(), ext.tapePercent());
        }
    }
}

void MainMenu::resetC64(MenuItem* item)
{
    ExternalCmds* ext = &c64emu->externalCmds;

    ext->reset();
}

void MainMenu::exitToLauncher(MenuItem* item)
{
    bsp_device_restart_to_launcher();
}

bool MainMenu::init()
{
    int id_count = 1;
    loadMenu     = new LoadMenu("Load file from SD card (c64prg folder)", this, menuController);
    loadMenu->init();
    usbLoadMenu = new UsbLoadMenu("Load file from USB disk (disk root)", this, menuController);
    usbLoadMenu->init();

    MenuDataStore* menuDataStore = MenuDataStore::getInstance();

    // Setup the menu entries
    MenuItem* load_prg = new MenuItem();
    load_prg->id       = id_count++;
    load_prg->title    = "Load file from SD card (c64prg folder)";
    load_prg->type     = MenuItemType::SUBMENU;
    load_prg->submenu  = loadMenu;
    items.push_back(*load_prg);

    MenuItem* usb_load_prg = new MenuItem();
    usb_load_prg->id       = id_count++;
    usb_load_prg->title    = "Load file from USB disk (disk root)";
    usb_load_prg->type     = MenuItemType::SUBMENU;
    usb_load_prg->submenu  = usbLoadMenu;
    items.push_back(*usb_load_prg);

    // Joystick port used by the keyboard joystick emulation, and by a USB gamepad
    // unless two player mode puts the gamepad on the other port
    MenuItem* joystick_port   = new MenuItem();
    joystick_port->id         = id_count++;
    joystick_port->type       = MenuItemType::ACTION;
    joystick_port->value_name = JOYSTICK_PORT_VALUE_NAME;
    joystick_port->title      = joystickPortTitle(JOYSTICK_PORT_DEFAULT);
    menuDataStore->set(JOYSTICK_PORT_VALUE_NAME, JOYSTICK_PORT_DEFAULT);
    joystick_port->action = [](MenuItem* item) {
        MenuDataStore* menuDataStore = MenuDataStore::getInstance();
        int            port = menuDataStore->getInt(JOYSTICK_PORT_VALUE_NAME, JOYSTICK_PORT_DEFAULT) == 1 ? 2 : 1;
        menuDataStore->set(JOYSTICK_PORT_VALUE_NAME, port);
        ESP_LOGI("MainMenu", "Switched to joystick port %d", port);
    };
    items.push_back(*joystick_port);

    // True drive emulation. Needs the 1541 ROM on the card, so the toggle
    // reports back if it could not be turned on.
    MenuItem* true_drive   = new MenuItem();
    true_drive->id         = id_count++;
    true_drive->title      = "1541 emulation: ";
    true_drive->type       = MenuItemType::TOGGLE;
    true_drive->value_name = "true_drive_ena";
    menuDataStore->set("true_drive_ena", false);
    true_drive->action     = [this, menuDataStore](MenuItem* item) {
        (void)item;
        bool wanted = menuDataStore->getBool("true_drive_ena", false);
        bool got    = this->c64emu->externalCmds.setTrueDriveEmulation(wanted);
        if (wanted && !got) {
            ESP_LOGE("MainMenu", "no " DRIVE_ROM_FILENAME " on the card");
            menuDataStore->set("true_drive_ena", false);
        }
    };
    items.push_back(*true_drive);

    // Separator
    MenuItem* sep1 = new MenuItem();
    sep1->id       = id_count++;
    sep1->type     = MenuItemType::SPACER;
    items.push_back(*sep1);

    // Add menu items here
    MenuItem* joystick_emu   = new MenuItem();
    joystick_emu->id         = id_count++;
    joystick_emu->title      = "Joystick emulation: ";
    joystick_emu->type       = MenuItemType::TOGGLE;
    joystick_emu->value_name = "kb_joystick_emu";
    menuDataStore->set("kb_joystick_emu", false);
    items.push_back(*joystick_emu);

    // Two players: the keyboard joystick stays on the port above and a USB gamepad
    // takes the other one, so two people can play at the same time
    MenuItem* two_player   = new MenuItem();
    two_player->id         = id_count++;
    two_player->title      = "Two players (gamepad on other port): ";
    two_player->type       = MenuItemType::TOGGLE;
    two_player->value_name = "two_player";
    menuDataStore->set("two_player", false);
    items.push_back(*two_player);

    // A USB mouse, seen by the C64 as a 1351 mouse (GEOS and other mouse
    // programs) or as a KoalaPad (KoalaPaint). Off by default, since either
    // one takes over two joystick lines on its port.
    MenuItem* mouse_mode   = new MenuItem();
    mouse_mode->id         = id_count++;
    mouse_mode->type       = MenuItemType::ACTION;
    mouse_mode->value_name = MOUSE_MODE_VALUE_NAME;
    mouse_mode->title      = mouseModeTitle(C64Mouse::OFF);
    menuDataStore->set(MOUSE_MODE_VALUE_NAME, (int)C64Mouse::OFF);
    mouse_mode->action = [](MenuItem* item) {
        (void)item;
        MenuDataStore* menuDataStore = MenuDataStore::getInstance();
        int            mode          = (menuDataStore->getInt(MOUSE_MODE_VALUE_NAME, C64Mouse::OFF) + 1) % 3;
        menuDataStore->set(MOUSE_MODE_VALUE_NAME, mode);
    };
    items.push_back(*mouse_mode);

    MenuItem* mouse_port   = new MenuItem();
    mouse_port->id         = id_count++;
    mouse_port->type       = MenuItemType::ACTION;
    mouse_port->value_name = MOUSE_PORT_VALUE_NAME;
    mouse_port->title      = mousePortTitle(MOUSE_PORT_DEFAULT);
    menuDataStore->set(MOUSE_PORT_VALUE_NAME, MOUSE_PORT_DEFAULT);
    mouse_port->action = [](MenuItem* item) {
        (void)item;
        MenuDataStore* menuDataStore = MenuDataStore::getInstance();
        int port = menuDataStore->getInt(MOUSE_PORT_VALUE_NAME, MOUSE_PORT_DEFAULT) == 1 ? 2 : 1;
        menuDataStore->set(MOUSE_PORT_VALUE_NAME, port);
    };
    items.push_back(*mouse_port);

    // Speaker audio enable/disable
    MenuItem* speaker_emu   = new MenuItem();
    speaker_emu->id         = id_count++;
    speaker_emu->title      = "Speaker audio: ";
    speaker_emu->type       = MenuItemType::TOGGLE;
    speaker_emu->value_name = "speaker_ena";
    menuDataStore->set("speaker_ena", true);
    speaker_emu->action = [](MenuItem* item) {
        MenuDataStore* menuDataStore = MenuDataStore::getInstance();
        bool           enabled       = menuDataStore->getBool("speaker_ena", true);
        ESP_LOGI("APM", "Toggling speaker audio: %s", enabled ? "enabled" : "disabled");
        bsp_audio_set_amplifier(enabled);
    };
    items.push_back(*speaker_emu);

    // Which SID the C64 has. Tunes are written for one or the other, and the
    // filters differ enough to hear. Takes effect at once, no reset needed.
    MenuItem* sid_model   = new MenuItem();
    sid_model->id         = id_count++;
    sid_model->type       = MenuItemType::ACTION;
    sid_model->value_name = SID_MODEL_VALUE_NAME;
    // The menu is built before the CPU task starts, so the stored model can be
    // applied here, to the audio and to the OSC3/ENV3 readback alike.
    int stored_model      = loadSidModel();
    sid_model->title      = sidModelTitle(stored_model);
    menuDataStore->set(SID_MODEL_VALUE_NAME, stored_model);
    c64emu->setSidModel(stored_model);
    sid_model->action = [this](MenuItem* item) {
        (void)item;
        MenuDataStore* menuDataStore = MenuDataStore::getInstance();
        int model = menuDataStore->getInt(SID_MODEL_VALUE_NAME, DEFAULT_SIDMODEL) == SIDMODEL_8580 ? SIDMODEL_6581
                                                                                                   : SIDMODEL_8580;
        menuDataStore->set(SID_MODEL_VALUE_NAME, model);
        c64emu->setSidModel(model);
        saveSidModel(model);
    };
    items.push_back(*sid_model);

    // Sampled speech and drums written to the volume register need the voice DC
    // that only the 6581 really has. Off makes an 8580 as quiet as a real one.
    MenuItem* digi_boost   = new MenuItem();
    digi_boost->id         = id_count++;
    digi_boost->type       = MenuItemType::ACTION;
    digi_boost->value_name = DIGI_BOOST_VALUE_NAME;
    digi_boost->title      = digiBoostTitle(true);
    menuDataStore->set(DIGI_BOOST_VALUE_NAME, true);
    digi_boost->action = [this](MenuItem* item) {
        (void)item;
        MenuDataStore* menuDataStore = MenuDataStore::getInstance();
        bool           on            = !menuDataStore->getBool(DIGI_BOOST_VALUE_NAME, true);
        menuDataStore->set(DIGI_BOOST_VALUE_NAME, on);
        c64emu->setSidDigiBoost(on);
    };
    items.push_back(*digi_boost);

    // Add menu items here
    MenuItem* reset_item = new MenuItem();
    reset_item->id       = id_count++;
    reset_item->title    = "Reset C64";
    reset_item->type     = MenuItemType::ACTION;
    reset_item->action   = [this](MenuItem* item) { this->resetC64(item); };
    items.push_back(*reset_item);

    // A cartridge stays in through a reset, as on the real machine. This
    // takes it out, and the C64 starts again without it.
    MenuItem* cartridge_item   = new MenuItem();
    cartridge_item->id         = id_count++;
    cartridge_item->type       = MenuItemType::ACTION;
    cartridge_item->value_name = CARTRIDGE_VALUE_NAME;
    cartridge_item->title      = cartridgeTitle(false);
    cartridge_item->action     = [this](MenuItem* item) {
        (void)item;
        if (this->c64emu->externalCmds.cartridgeAttached()) {
            this->c64emu->externalCmds.detachCartridge();
        }
    };
    items.push_back(*cartridge_item);

    // The datasette's buttons: this row shows where the tape is and toggles
    // PLAY and STOP, the next rewinds it for a tape that asks to be rewound.
    MenuItem* tape_item   = new MenuItem();
    tape_item->id         = id_count++;
    tape_item->type       = MenuItemType::ACTION;
    tape_item->value_name = TAPE_VALUE_NAME;
    tape_item->title      = tapeTitle(false, false, 0);
    tape_item->action     = [this](MenuItem* item) {
        (void)item;
        ExternalCmds& ext = this->c64emu->externalCmds;
        if (!ext.tapeInserted()) {
            return;
        }
        if (ext.tapePlaying()) {
            ext.tapeStop();
        } else {
            ext.tapePlay();
        }
    };
    items.push_back(*tape_item);

    MenuItem* rewind_item   = new MenuItem();
    rewind_item->id         = id_count++;
    rewind_item->type       = MenuItemType::ACTION;
    rewind_item->value_name = REWIND_VALUE_NAME;
    rewind_item->title      = "Rewind tape";
    rewind_item->action     = [this](MenuItem* item) {
        (void)item;
        if (this->c64emu->externalCmds.tapeInserted()) {
            this->c64emu->externalCmds.tapeRewind();
        }
    };
    items.push_back(*rewind_item);

    MenuItem* launcher_item = new MenuItem();
    launcher_item->id       = id_count++;
    launcher_item->title    = "Exit and return to launcher";
    launcher_item->type     = MenuItemType::ACTION;
    launcher_item->action   = [this](MenuItem* item) { this->exitToLauncher(item); };
    items.push_back(*launcher_item);

    /*MenuItem* perf_mon   = new MenuItem();
    perf_mon->id         = id_count++;
    perf_mon->title      = "Performance Monitor: ";
    perf_mon->type       = MenuItemType::TOGGLE;
    perf_mon->value_name = "perf_mon_ena";
    menuDataStore->set("perf_mon_ena", false);
    perf_mon->action = [this, menuDataStore](MenuItem* item) {
        bool enabled       = menuDataStore->getBool("perf_mon_ena", true);
        // Set the performance monitor enabled/disabled in C64Emu
        this->c64emu->perf = enabled;
    };
    items.push_back(*perf_mon);*/

    return true;
}
