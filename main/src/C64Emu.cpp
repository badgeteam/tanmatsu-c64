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
#include "C64Emu.hpp"
#include <driver/gpio.h>
#include <string.h>
#include <cstdint>
// #include "Config.hpp"
#include "ExternalCmds.hpp"
// #include "HardwareInitializationException.h"
#include "VIC.hpp"
// #include "driver/timer_types_legacy.h"
// #include "esp_check.h"
#include "esp_err.h"
// #include "esp_log_level.h"
// #include "esp_rom_gpio.h"
#include "esp_timer.h"
#include "freertos/idf_additions.h"
// #include "hal/gpio_types.h"
#include "portmacro.h"
#include "sid/sid.hpp"
extern "C" {
// #include <esp_adc/adc_cali.h>
// #include <esp_adc/adc_cali_scheme.h>
// #include <esp_adc/adc_oneshot.h>
#include <esp_log.h>
// #include <inttypes.h>
}

static const char* TAG = "C64Emu";

SemaphoreHandle_t C64Emu::lcdRefreshSem;

C64Emu* C64Emu::instance = nullptr;

extern unsigned char* charset_rom;

void IRAM_ATTR C64Emu::interruptProfilingBatteryCheckFunc()
{
    // Retrieve the battery voltage
    batteryVoltage = 0;

    // Frames per second: always when the emulation falls behind, since that
    // is what starves the SID and makes it crackle; every second with perf.
    if ((vic.cntRefreshs != 0) && (perf || (vic.cntRefreshs < 49))) {
        ESP_LOGI(TAG, "fps: %d batv: %d", vic.cntRefreshs, (int)batteryVoltage);
    }
    vic.cntRefreshs            = 0;
    // number of cycles per second
    cpu.numofcyclespersecond   = 0;
    numofburnedcyclespersecond = 0;
}

void C64Emu::handleKeyboardFunc()
{
    // Every eighth call, each 10 ms or more, since a key reaches the C64 for
    // one such round only. The menu has no use for that, and feels it.
    checkForKeyboardCnt++;
    if ((checkForKeyboardCnt >= 8) || menuController.getVisible()) {
        konsoolkb.handleKeyPress();
        checkForKeyboardCnt = 0;
    }
}

void C64Emu::cpuCode(void* parameter)
{
    ESP_LOGI(TAG, "cpuTask running on core %d", xPortGetCoreID());

    // init LCD driver
    vic.initLCDController();

    // The CIAs' time of day clocks count emulated cycles (CIA::todPowerTick),
    // so no timer drives them from here.
    cpu.run();
    // cpu runs forever -> no vTaskDelete(NULL);
}

void C64Emu::powerOff()
{
#ifdef BOARD_T_HMI
    gpio_config_t io_conf;
    io_conf.intr_type    = GPIO_INTR_DISABLE;
    io_conf.mode         = GPIO_MODE_OUTPUT;
    io_conf.pin_bit_mask = (1ULL << Config::PWR_ON);
    io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io_conf.pull_up_en   = GPIO_PULLUP_DISABLE;
    gpio_config(&io_conf);
    gpio_set_level((gpio_num_t)Config::PWR_ON, 0);
#endif
}

void C64Emu::setup()
{
    instance = this;
    ESP_LOGI(TAG, "Initializing C64 emulator");

    // allocate ram
    ram = new uint8_t[1 << 16];

    // Init I2S
    ESP_ERROR_CHECK(i2s.init());

    // init VIC
    vic.init(ram, charset_rom, &sid);

    // init ble keyboard
    konsoolkb.init(this);

    // init CPU
    cpu.init(ram, charset_rom, &vic, this);

    // init SID
    sid.init(cpu.getSidRegs(), [](int16_t* buf, size_t num) { instance->i2s.write(buf, num); }, 8580);

    // init Menu system
    menuController.init(this);

    // init ExternalCmds (must be initialized after cpu!)
    ESP_LOGI(TAG, "Initializing ExternalCmds");
    externalCmds.init(ram, this);

    // start cpu task
    xTaskCreatePinnedToCore(cpuCodeWrapper,  // Function to implement the task
                            "CPU",           // Name of the task
                            10000,           // Stack size in words
                            NULL,            // Task input parameter
                            19,              // Priority of the task
                            &cpuTask,        // Task handle
                            1);              // Core where the task should run

    // Interrupt handler for keyboard IO (keyboard)
    xTaskCreatePinnedToCore(handleKeyboardFuncWrapper,  // Keyboard task
                            "keyboardHandler",          //
                            4096,                       //
                            NULL,                       //
                            0,                          //
                            &interruptTask,             //
                            0);

    // Check FPS
    const esp_timer_create_args_t profiling_timer_args = {.callback        = &interruptProfilingBatteryCheckFuncWrapper,
                                                          .arg             = NULL,
                                                          .dispatch_method = ESP_TIMER_TASK,
                                                          .name            = "profiling_timer",
                                                          .skip_unhandled_events = true};
    esp_timer_create(&profiling_timer_args, &profiling_timer);
    esp_timer_start_periodic(profiling_timer, 1000000);  // in microseconds
}

void C64Emu::loop()
{
    vic.refresh(true);
}
