/*
 Copyright (C) 2024 retroelec <retroelec42@gmail.com>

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
#include "menuoverlay/MenuTypes.hpp"
extern "C" {
#include <esp_log.h>
#include <esp_timer.h>
#include "bsp/audio.h"
#include "bsp/device.h"
#include "bsp/input.h"
#include "hid_gamepad_c64.h"
#include "hid_mouse.h"
}
#include <cstdint>
#include <cstring>
#include "C64Emu.hpp"
#include "ExternalCmds.hpp"
#include "Joystick.hpp"
#include "KonsoolKB.hpp"
#include "kbmatrix.hpp"

static const char* TAG = "KonsoolKB";

static bool fn_pressed = false;
static bool keys_pressed[128];

KonsoolKB::KonsoolKB()
{
    buffer = nullptr;
}

QueueHandle_t input_event_queue = NULL;

void KonsoolKB::init(C64Emu* c64emu)
{
    if (buffer != nullptr) {
        // init method must be called only once
        return;
    }

    this->c64emu         = c64emu;
    this->menuController = &c64emu->menuController;

    ESP_ERROR_CHECK(bsp_input_get_queue(&input_event_queue));

    // init buffer
    buffer = new uint8_t[256];
    for (int i = 0; i < 8; i++) {
        keyarr[i]     = 0xff;
        rev_keyarr[i] = 0xff;
    }

    // init div
    virtjoystickvalue = 0xff;
    detectreleasekey  = false;
}

void KonsoolKB::handleKeyPress()
{
    bsp_input_event_t event;
    uint8_t           key_code;

    // Reset C64 key matrix
    for (int i = 0; i < 8; i++) {
        keyarr[i]     = 0xff;
        rev_keyarr[i] = 0xff;
    }

    if (this->display == nullptr) {
        this->display = c64emu->cpu.vic->getDriver();
    }
    // Sync menu state with menu draw routine
    display->enableMenuOverlay(menuController->getVisible());

    while (xQueueReceive(input_event_queue, &event, pdMS_TO_TICKS(1))) {
        switch (event.type) {
            case INPUT_EVENT_TYPE_SCANCODE: {
                // use Keycodes to keep track of pressed keys
                key_code = event.args_scancode.scancode;
                // Without the prefix these are B and C
                const unsigned pressed_key = event.args_scancode.scancode & ~0x80u;
                if (pressed_key == BSP_INPUT_SCANCODE_ESCAPED_VOLUME_UP ||
                    pressed_key == BSP_INPUT_SCANCODE_ESCAPED_VOLUME_DOWN) {
                    continue;  // Ignore keys
                }
                keys_pressed[key_code & 0x7f] = (key_code & 0x80) ? false : true;
                if (key_code == BSP_INPUT_SCANCODE_F6) {
                    menuController->toggle();
                }
                if ((key_code & 0x7f) == BSP_INPUT_SCANCODE_FN) {
                    fn_pressed = (key_code & 0x80) ? false : true;
                    printf("FN changed: %u\r\n", fn_pressed);
                }
                if (key_code == BSP_INPUT_SCANCODE_F5) {  // Switch between joystick port 1 & 2
                    if (fn_pressed) {
                        uint8_t brightness = 0;
                        bsp_input_get_backlight_brightness(&brightness);
                        bsp_input_set_backlight_brightness(brightness > 0 ? 0 : 100);
                    } else {
                        int cur_port = menuDataStore->getInt("kb_joystick_port", 1);
                        menuDataStore->set("kb_joystick_port", cur_port == 1 ? 2 : 1);
                        // TODO: Remove me later
                        cur_port = menuDataStore->getInt("kb_joystick_port", 1);
                        ESP_LOGI(TAG, "Switched to joystick port %d", cur_port);
                        menuController->handleInput(MENU_OVERLAY_INPUT_TYPE_NONE);
                    }
                }
                // Fn+F1 loads and starts the first program on the disk in
                // drive 8. F1 alone stays the C64's F1.
                if ((key_code == BSP_INPUT_SCANCODE_F1) && fn_pressed && !menuController->getVisible()) {
                    keys_pressed[BSP_INPUT_SCANCODE_F1] = false;
                    c64emu->cpu.typeText("LOAD\"*\",8,1\rRUN\r");
                }
                // Fn+F2 is the button of a freezer cartridge. Without one, F2
                // stays the C64's F3.
                if ((key_code == BSP_INPUT_SCANCODE_F2) && fn_pressed && !menuController->getVisible() &&
                    c64emu->externalCmds.pressFreeze()) {
                    keys_pressed[BSP_INPUT_SCANCODE_F2] = false;
                }
                if (key_code == BSP_INPUT_SCANCODE_TAB) {
                    c64emu->cpu.restorenmi = true;
                }
                // Handle C64 keyboard matrix based on pressed keys
                if (menuController->getVisible()) {
                    // Only as it goes down: repeatInMenu() does the rest.
                    if (!(key_code & 0x80)) {
                        handleMenuKey(key_code);
                    }
                } else if (menuDataStore->getBool("kb_joystick_emu")) {
                    // TODO: Handle joystick input
                    virtjoystickvalue = 0xff;
                    // Allow UP, DOWN, LEFT, RIGHT, space for fire button
                    if (keys_pressed[BSP_INPUT_SCANCODE_KP8]) {  // UP key code
                        virtjoystickvalue = ~(1 << Joystick::C64JOYUP);
                    }
                    if (keys_pressed[BSP_INPUT_SCANCODE_KP2]) {  // DOWN key code
                        virtjoystickvalue &= ~(1 << Joystick::C64JOYDOWN);
                    }
                    if (keys_pressed[BSP_INPUT_SCANCODE_KP4]) {  // LEFT key code
                        virtjoystickvalue &= ~(1 << Joystick::C64JOYLEFT);
                    }
                    if (keys_pressed[BSP_INPUT_SCANCODE_KP6]) {  // RIGHT key code
                        virtjoystickvalue &= ~(1 << Joystick::C64JOYRIGHT);
                    }
                    if (keys_pressed[BSP_INPUT_SCANCODE_LEFTSHIFT]) {
                        virtjoystickvalue &= ~(1 << Joystick::C64JOYFIRE);
                    }
                    // extra keys to make playing platform games easier
                    // Right shift is up + right
                    if (keys_pressed[BSP_INPUT_SCANCODE_RIGHTSHIFT]) {
                        virtjoystickvalue &= ~(1 << Joystick::C64JOYUP);
                        virtjoystickvalue &= ~(1 << Joystick::C64JOYRIGHT);
                    }
                    // The '/' key is up + left
                    if (keys_pressed[BSP_INPUT_SCANCODE_SLASH]) {
                        virtjoystickvalue &= ~(1 << Joystick::C64JOYUP);
                        virtjoystickvalue &= ~(1 << Joystick::C64JOYLEFT);
                    }
                }

                if (!menuController->getVisible() && virtjoystickvalue == 0xff) {
                    bool physical_left  = keys_pressed[BSP_INPUT_SCANCODE_LEFTSHIFT];
                    bool physical_right = keys_pressed[BSP_INPUT_SCANCODE_RIGHTSHIFT];
                    bool shift_pressed  = physical_left || physical_right;

                    bool virtual_shift   = false;
                    bool virtual_deshift = false;

                    for (int i = 0; i < 128; i++) {
                        if (!keys_pressed[i]) {
                            continue;
                        }
                        KbMatrixEntry ent = shift_pressed ? kb_matrix_shift[i] : kb_matrix[i];
                        if (ent.row < 0) {
                            continue;  // scancode has no C64 matrix mapping
                        }
                        keyarr[ent.row]     &= ~(1 << ent.col);
                        rev_keyarr[ent.col] &= ~(1 << ent.row);
                        if (ent.shift & 0x01) virtual_shift = true;    // VIRTUAL_SHIFT
                        if (ent.shift & 0x10) virtual_deshift = true;  // DESHIFT_SHIFT
                    }
                    if (virtual_deshift) {
                        virtual_shift = false;
                    }

                    bool lshift_bit =
                        (physical_left && !virtual_deshift) || (virtual_shift && !VSHIFT_IS_RSHIFT && !physical_right);
                    bool rshift_bit =
                        (physical_right && !virtual_deshift) || (virtual_shift && VSHIFT_IS_RSHIFT && !physical_left);
                    if (lshift_bit) {
                        keyarr[LSHIFT_ROW]     &= ~(1 << LSHIFT_COL);
                        rev_keyarr[LSHIFT_COL] &= ~(1 << LSHIFT_ROW);
                    } else {
                        keyarr[LSHIFT_ROW]     |= (1 << LSHIFT_COL);
                        rev_keyarr[LSHIFT_COL] |= (1 << LSHIFT_ROW);
                    }
                    if (rshift_bit) {
                        keyarr[RSHIFT_ROW]     &= ~(1 << RSHIFT_COL);
                        rev_keyarr[RSHIFT_COL] &= ~(1 << RSHIFT_ROW);
                    } else {
                        keyarr[RSHIFT_ROW]     |= (1 << RSHIFT_COL);
                        rev_keyarr[RSHIFT_COL] |= (1 << RSHIFT_ROW);
                    }
                }
                break;
            }
            case INPUT_EVENT_TYPE_NAVIGATION: {
                break;
            }
            case INPUT_EVENT_TYPE_ACTION: {
                if (event.args_action.type == BSP_INPUT_ACTION_TYPE_POWER_BUTTON && event.args_action.state) {
                    handlePowerButton();
                }
                break;
            }
            default:
                break;
        }
    }

    handleGamepadMenuInput();
    repeatInMenu();

    // Shows what all of that did to the menu. A USB drive can also come or go
    // while its listing is on screen.
    menuController->poll();
}

// The letter or digit on a key, or 0.
static char keyLetter(uint8_t key)
{
    static const struct {
        uint8_t     from;
        const char* keys;
    } keyRows[] = {{BSP_INPUT_SCANCODE_1, "1234567890"},
                   {BSP_INPUT_SCANCODE_Q, "qwertyuiop"},
                   {BSP_INPUT_SCANCODE_A, "asdfghjkl"},
                   {BSP_INPUT_SCANCODE_Z, "zxcvbnm"}};
    for (const auto& keyRow : keyRows) {
        if ((key >= keyRow.from) && (key < keyRow.from + strlen(keyRow.keys))) {
            return keyRow.keys[key - keyRow.from];
        }
    }
    return 0;
}

// A key that goes down while the menu is on screen.
void KonsoolKB::handleMenuKey(uint8_t key)
{
    switch (key) {
        case BSP_INPUT_SCANCODE_KP8:  // the arrow keys, without their prefix
            moveInMenu(MENU_OVERLAY_INPUT_TYPE_UP);
            break;
        case BSP_INPUT_SCANCODE_KP2:
            moveInMenu(MENU_OVERLAY_INPUT_TYPE_DOWN);
            break;
        case BSP_INPUT_SCANCODE_KP4:
            moveInMenu(MENU_OVERLAY_INPUT_TYPE_LEFT);
            break;
        case BSP_INPUT_SCANCODE_KP6:
            moveInMenu(MENU_OVERLAY_INPUT_TYPE_RIGHT);
            break;
        case BSP_INPUT_SCANCODE_ESC:
            menuRepeat.stop();
            menuController->handleInput(MENU_OVERLAY_INPUT_TYPE_LAST);
            break;
        case BSP_INPUT_SCANCODE_ENTER:
            menuRepeat.stop();
            menuController->handleInput(MENU_OVERLAY_INPUT_TYPE_SELECT);
            // Where that closed the menu, the C64 must not see the key: RETURN
            // in a freezer's menu picks its first line.
            if (!menuController->getVisible()) {
                keys_pressed[BSP_INPUT_SCANCODE_ENTER] = false;
            }
            break;
        default:
            if (char letter = keyLetter(key)) {
                menuRepeat.stop();
                menuController->jumpTo(letter);
            }
            break;
    }
}

void KonsoolKB::moveInMenu(menu_overlay_input_type_t direction)
{
    menuRepeat.press(direction, static_cast<uint32_t>(esp_timer_get_time() / 1000));
    menuController->handleInput(direction);
}

bool KonsoolKB::menuDirectionHeld(int direction) const
{
    const uint8_t joy = hid_gamepad_get_c64_joy();  // a line is low when pressed
    switch (direction) {
        case MENU_OVERLAY_INPUT_TYPE_UP:
            return keys_pressed[BSP_INPUT_SCANCODE_KP8] || !(joy & HID_GAMEPAD_C64_UP);
        case MENU_OVERLAY_INPUT_TYPE_DOWN:
            return keys_pressed[BSP_INPUT_SCANCODE_KP2] || !(joy & HID_GAMEPAD_C64_DOWN);
        case MENU_OVERLAY_INPUT_TYPE_LEFT:
            return keys_pressed[BSP_INPUT_SCANCODE_KP4] || !(joy & HID_GAMEPAD_C64_LEFT);
        case MENU_OVERLAY_INPUT_TYPE_RIGHT:
            return keys_pressed[BSP_INPUT_SCANCODE_KP6] || !(joy & HID_GAMEPAD_C64_RIGHT);
        default:
            return false;
    }
}

// Goes on in the direction that is held down. All events are in by now, so a
// key that was let go makes no more steps.
void KonsoolKB::repeatInMenu()
{
    const int  direction = menuRepeat.direction();
    const bool held      = menuController->getVisible() && menuDirectionHeld(direction);
    if (menuRepeat.due(held, static_cast<uint32_t>(esp_timer_get_time() / 1000))) {
        menuController->handleInput(static_cast<menu_overlay_input_type_t>(direction), true);
    }
}

// The power button opens the menu, as on the Amiga port. Pressed while the
// menu is open, or twice within POWER_TWICE_US, it goes back to the launcher.
void KonsoolKB::handlePowerButton()
{
    static const int64_t POWER_TWICE_US = 1500000;
    static int64_t       lastPress      = 0;

    int64_t now   = esp_timer_get_time();
    bool    twice = (lastPress != 0) && (now - lastPress < POWER_TWICE_US);
    lastPress     = now;
    if (menuController->getVisible() || twice) {
        ESP_LOGI(TAG, "Power button: back to the launcher");
        bsp_device_restart_to_launcher();
        return;
    }
    menuController->show();
}

void KonsoolKB::handleGamepadMenuInput()
{
    // Gamepads report their state continuously, so only newly pressed directions count
    static uint8_t prev_joy = HID_GAMEPAD_C64_IDLE;

    uint8_t joy     = hid_gamepad_get_c64_joy();
    uint8_t pressed = (uint8_t)(prev_joy & ~joy);
    prev_joy        = joy;

    if (!menuController->getVisible()) {
        return;
    }

    if (pressed & HID_GAMEPAD_C64_UP) {
        moveInMenu(MENU_OVERLAY_INPUT_TYPE_UP);
    } else if (pressed & HID_GAMEPAD_C64_DOWN) {
        moveInMenu(MENU_OVERLAY_INPUT_TYPE_DOWN);
    } else if (pressed & HID_GAMEPAD_C64_LEFT) {
        moveInMenu(MENU_OVERLAY_INPUT_TYPE_LEFT);
    } else if (pressed & HID_GAMEPAD_C64_RIGHT) {
        moveInMenu(MENU_OVERLAY_INPUT_TYPE_RIGHT);
    } else if (pressed & HID_GAMEPAD_C64_FIRE) {
        menuRepeat.stop();
        menuController->handleInput(MENU_OVERLAY_INPUT_TYPE_SELECT);
    }
}

uint8_t KonsoolKB::getdc01(uint8_t querydc00, bool xchgports)
{
    const uint8_t* arr    = xchgports ? rev_keyarr : keyarr;
    uint8_t        result = 0xff;
    for (int row = 0; row < 8; row++) {
        if (!(querydc00 & (1 << row))) {
            result &= arr[row];
        }
    }
    return result;
}

uint8_t KonsoolKB::getKBJoyValue()
{
    return virtjoystickvalue;
}

uint8_t KonsoolKB::getGamepadJoyValue()
{
    return hid_gamepad_get_c64_joy();
}

bool KonsoolKB::takeMouse(int* dx, int* dy, uint8_t* buttons)
{
    return hid_mouse_take(dx, dy, buttons);
}

void KonsoolKB::setKbcodes(uint8_t colmask, uint8_t rowmask)
{
    (void)rowmask;
    for (int row = 0; row < 8; row++) {
        keyarr[row] &= colmask;
    }
    for (int col = 0; col < 8; col++) {
        if (!(colmask & (1 << col))) {
            rev_keyarr[col] = 0x00;
        }
    }
}
