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
#include <cstdint>
#include "Config.hpp"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "hal/color_types.h"
#include "hal/ppa_types.h"
#include "pax_types.h"
extern "C" {
#include <stddef.h>
#include "bsp/display.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_types.h"
#include "freertos/idf_additions.h"
}
#ifdef USE_GFXP4
#include "GfxP4.hpp"
#include "HardwareInitializationException.h"
// #include <FreeRTOS.h>
#include <driver/gpio.h>
#include <soc/gpio_struct.h>
#include "hal/lcd_types.h"

// #include <task.h>
#include "bsp/display.h"
#include "driver/ppa.h"
#include "pax_fonts.h"
#include "pax_gfx.h"
#include "pax_text.h"

static const char* TAG = "GfxP4";

// Counts the panel's refreshes, so drawBitmap() can tell when the DMA has
// moved off the buffer it last switched away from.
static volatile uint32_t  panelRefreshes = 0;
static SemaphoreHandle_t  refreshSemaphore = NULL;

IRAM_ATTR static bool onPanelRefreshDone(esp_lcd_panel_handle_t panel, esp_lcd_dpi_panel_event_data_t* edata,
                                         void* user_ctx)
{
    (void)panel;
    (void)edata;
    (void)user_ctx;
    panelRefreshes = panelRefreshes + 1;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(refreshSemaphore, &woken);
    return woken == pdTRUE;
}

void GfxP4::blit(void)
{
    esp_lcd_panel_draw_bitmap(this->display_lcd_panel, 0, 0, this->display_h_res, this->display_v_res,
                              pax_buf_get_pixels(&this->fb));
}

void GfxP4::writeCmd(uint8_t cmd)
{
    // Write a command to the display
}

void GfxP4::writeData(uint8_t data)
{
    // Write a byte of data to the display
}

void GfxP4::init()
{
    // Enable backlight
    esp_err_t res = bsp_display_get_panel(&display_lcd_panel);
    ESP_ERROR_CHECK(res);                             // Check that the display handle has been initialized
    bsp_display_get_panel_io(&display_lcd_panel_io);  // Do not check result of panel IO handle: not all types of
                                                      // display expose a panel IO handle
    res = bsp_display_get_parameters(&display_h_res, &display_v_res, &display_color_format, NULL);
    ESP_ERROR_CHECK(res);  // Check that the display parameters have been initialized

    // Setup variables
    border_width  = (display_v_res - vic_h_width) / 2;
    border_height = (display_h_res - vic_v_height) / 2;

    // Draw straight into the panel's own framebuffers when there are two or
    // three, which saves copying 768K into one of them every frame: that copy
    // is what held the display to every other 60 Hz refresh. Not
    // bsp_display_get_framebuffer_n(), which passes its index as the number
    // of buffers (badge-bsp 2.0.3).
    void* fb0 = NULL;
    void* fb1 = NULL;
    void* fb2 = NULL;
    if ((esp_lcd_dpi_panel_get_frame_buffer(display_lcd_panel, 3, &fb0, &fb1, &fb2) == ESP_OK) && (fb2 != NULL) &&
        (fb2 != fb1) && (fb1 != fb0)) {
        num_panel_fbs = 3;
    } else {
        fb2 = NULL;
        if ((esp_lcd_dpi_panel_get_frame_buffer(display_lcd_panel, 2, &fb0, &fb1) == ESP_OK) && (fb1 != NULL) &&
            (fb1 != fb0)) {
            num_panel_fbs = 2;
        }
    }
    if (num_panel_fbs > 0) {
        panel_fbs[0] = (uint16_t*)fb0;
        panel_fbs[1] = (uint16_t*)fb1;
        panel_fbs[2] = (uint16_t*)fb2;
        back_fb      = 1;
        raw_fb       = panel_fbs[back_fb];
        // This replaces the BSP's callback, which only bsp_display_blit()
        // waits for, with a timeout; the emulator draws with draw_bitmap().
        refreshSemaphore = xSemaphoreCreateBinary();
        esp_lcd_dpi_panel_event_callbacks_t callbacks = {};
        callbacks.on_refresh_done = onPanelRefreshDone;
        if ((refreshSemaphore == NULL) ||
            (esp_lcd_dpi_panel_register_event_callbacks(display_lcd_panel, &callbacks, NULL) != ESP_OK)) {
            ESP_LOGW(TAG, "No refresh callback, so a frame may tear");
            refreshSemaphore = NULL;
        }
        ESP_LOGI(TAG, "Drawing into the panel's %u framebuffers", num_panel_fbs);
    } else {
        raw_fb = (uint16_t*)heap_caps_calloc(display_h_res * display_v_res, sizeof(uint16_t),
                                             MALLOC_CAP_DMA | MALLOC_CAP_SPIRAM);
        ESP_LOGW(TAG, "No second panel framebuffer, so every frame is copied");
    }

    ESP_LOGI(TAG, "Register PPA client for SRM operation");
    ppa_srm_config = {
        .oper_type             = PPA_OPERATION_SRM,
        .max_pending_trans_num = 1,
        .data_burst_length     = PPA_DATA_BURST_LENGTH_128,
    };
    ESP_ERROR_CHECK(ppa_register_client(&ppa_srm_config, &ppa_srm_handle));
    ppa_fill_config = {
        .oper_type             = PPA_OPERATION_FILL,
        .max_pending_trans_num = 1,
        .data_burst_length     = PPA_DATA_BURST_LENGTH_128,
    };
    ESP_ERROR_CHECK(ppa_register_client(&ppa_fill_config, &ppa_fill_handle));

    // Setup rotation and scale configuration
    // Initialize input configuration
    GfxP4::active_config.in.pic_w          = vic_w;
    GfxP4::active_config.in.pic_h          = vic_h;
    GfxP4::active_config.in.block_w        = vic_w;
    GfxP4::active_config.in.block_h        = vic_h;
    GfxP4::active_config.in.block_offset_x = 0;
    GfxP4::active_config.in.block_offset_y = 0;
    GfxP4::active_config.in.srm_cm         = PPA_SRM_COLOR_MODE_RGB565;

    // Initialize output configuration
    GfxP4::active_config.out.buffer         = raw_fb;
    GfxP4::active_config.out.buffer_size    = display_h_res * display_v_res * 2;
    GfxP4::active_config.out.pic_w          = display_h_res;
    GfxP4::active_config.out.pic_h          = display_v_res;
    GfxP4::active_config.out.block_offset_x = border_height;  // x_offset;
    GfxP4::active_config.out.block_offset_y = border_width;   // y_offset;
    GfxP4::active_config.out.srm_cm         = PPA_SRM_COLOR_MODE_RGB565;

    // Initialize other configuration parameters
    GfxP4::active_config.rotation_angle = PPA_SRM_ROTATION_ANGLE_270;
    GfxP4::active_config.scale_x        = 2.0;
    GfxP4::active_config.scale_y        = 2.0;
    GfxP4::active_config.rgb_swap       = 0;
    GfxP4::active_config.byte_swap      = 0;
    GfxP4::active_config.mode           = PPA_TRANS_MODE_BLOCKING;

    // Fill config for the border
    GfxP4::fill_config.out.buffer         = raw_fb;
    GfxP4::fill_config.out.buffer_size    = display_h_res * display_v_res * sizeof(uint16_t);
    GfxP4::fill_config.out.pic_w          = display_h_res;
    GfxP4::fill_config.out.pic_h          = display_v_res;
    GfxP4::fill_config.out.block_offset_x = 0;
    GfxP4::fill_config.out.block_offset_y = 0;
    GfxP4::fill_config.out.fill_cm        = PPA_FILL_COLOR_MODE_RGB565;  // Color mode matches buffer
    GfxP4::fill_config.fill_block_w       = 0;
    GfxP4::fill_config.fill_block_h       = 0;
    GfxP4::fill_config.fill_argb_color    = {
        .val = 0,  // Only lower 16 bits used for RGB565
    };
    GfxP4::fill_config.mode      = PPA_TRANS_MODE_BLOCKING;
    GfxP4::fill_config.user_data = NULL;
}

void GfxP4::copyinit(uint16_t x0, uint16_t y0, uint16_t w, uint16_t h)
{
    // Start copy on display?? not sure
    // uint16_t x1 = x0 + w - 1;
    // uint16_t y1 = y0 + h - 1;
}

void GfxP4::copycopy(uint16_t data, uint32_t clearMask)
{
    // Copy data on display ?? not sure
}

void GfxP4::copyend()
{
    // End copy on display?? not sure
}

void GfxP4::copyColor(uint16_t x0, uint16_t y0, uint16_t w, uint16_t h, uint16_t data)
{
    uint32_t argb = rgb565ToRgb8888(data);

    // Make sure the x and y coordinates are switched to rotate the display
    // the raw_fb has the same dimensions as the display
    // start drawing at x0, y0 and make it w wide and h tall
    fill_config.out.block_offset_x = y0;
    fill_config.out.block_offset_y = x0;
    fill_config.fill_block_w       = h;
    fill_config.fill_block_h       = w;
    fill_config.fill_argb_color    = {.val = argb};
    ppa_do_fill(ppa_fill_handle, &fill_config);
}

uint32_t GfxP4::rgb565ToRgb8888(uint16_t rgb565)
{

    uint8_t r5 = (rgb565 >> 11) & 0x1F;
    uint8_t g6 = (rgb565 >> 5) & 0x3F;
    uint8_t b5 = rgb565 & 0x1F;

    uint8_t r8 = (r5 << 3) | (r5 >> 2);
    uint8_t g8 = (g6 << 2) | (g6 >> 4);
    uint8_t b8 = (b5 << 3) | (b5 >> 2);

    return (0xFF << 24) | (r8 << 16) | (g8 << 8) | b8;  // ARGB8888
}

// The VIC draws the border into its own frame now, pixel by pixel, so there
// is nothing left to draw around it.
void IRAM_ATTR GfxP4::drawFrame(uint16_t* frameColors)
{
    (void)frameColors;
}

void GfxP4::drawMenuOverlay()
{
    active_config.in.buffer                 = (uint16_t*)fb.buf_16bpp;
    active_config.out.buffer                = raw_fb;
    GfxP4::active_config.in.pic_w           = 800;
    GfxP4::active_config.in.pic_h           = 480;
    GfxP4::active_config.in.block_w         = 800;
    GfxP4::active_config.in.block_h         = 480;
    GfxP4::active_config.in.block_offset_x  = 0;
    GfxP4::active_config.in.block_offset_y  = 0;
    GfxP4::active_config.out.block_offset_x = 0;
    GfxP4::active_config.out.block_offset_y = 0;
    GfxP4::active_config.scale_x            = 1.0;
    GfxP4::active_config.scale_y            = 1.0;
    GfxP4::active_config.rotation_angle     = PPA_SRM_ROTATION_ANGLE_270;

    lockMenuFb();
    ESP_ERROR_CHECK(ppa_do_scale_rotate_mirror(ppa_srm_handle, &active_config));
    unlockMenuFb();
}

// Waits until the DMA is off the buffer about to be drawn into. That one
// stopped being named when the buffer after it was switched to, and the DMA
// leaves it at the end of the refresh in progress then. The refresh-done
// event can come just after the DMA has already restarted on the old buffer,
// so two refreshes are waited for, not one. Usually they have gone by
// already: the switch was a C64 frame ago, 20 ms, and a refresh is 16.7.
void GfxP4::waitForSwitch()
{
    if ((refreshSemaphore == NULL) || (num_panel_fbs == 0)) {
        return;
    }
    uint32_t next = shown_at[(back_fb + 1) % num_panel_fbs];
    for (int tries = 0; (tries < 4) && ((uint32_t)(panelRefreshes - next) < 2); tries++) {
        xSemaphoreTake(refreshSemaphore, pdMS_TO_TICKS(20));
    }
}

void GfxP4::drawBitmap(uint16_t* bitmap)
{
    waitForSwitch();
    // Overlay the menu if enabled
    if (menu_overlay_enabled) {
        // Draw menu
        drawMenuOverlay();
    } else {
        // Set bitmap to configuration.
        active_config.in.buffer = bitmap;

        // Use PPA to rotate and scale the bitmap to the display.
        GfxP4::active_config.in.pic_w          = vic_w;
        GfxP4::active_config.in.pic_h          = vic_h;
        GfxP4::active_config.in.block_w        = vic_w;
        GfxP4::active_config.in.block_h        = vic_h;
        GfxP4::active_config.in.block_offset_x = 0;
        GfxP4::active_config.in.block_offset_y = 0;

        // Initialize output configuration
        GfxP4::active_config.out.buffer         = raw_fb;
        GfxP4::active_config.out.buffer_size    = display_h_res * display_v_res * 2;
        GfxP4::active_config.out.pic_w          = display_h_res;
        GfxP4::active_config.out.pic_h          = display_v_res;
        GfxP4::active_config.out.block_offset_x = border_height;  // x_offset;
        GfxP4::active_config.out.block_offset_y = border_width;   // y_offset;

        // Initialize other configuration parameters
        GfxP4::active_config.rotation_angle = PPA_SRM_ROTATION_ANGLE_270;
        GfxP4::active_config.scale_x        = 2.0;
        GfxP4::active_config.scale_y        = 2.0;
        ESP_ERROR_CHECK(ppa_do_scale_rotate_mirror(ppa_srm_handle, &active_config));
    }

    // Send the frame to the display over MIPI DSI.
    ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(display_lcd_panel, 0, 0, display_h_res, display_v_res, raw_fb));
    if (num_panel_fbs > 0) {
        shown_at[back_fb]      = panelRefreshes;
        back_fb                = (back_fb + 1) % num_panel_fbs;
        raw_fb                 = panel_fbs[back_fb];
        fill_config.out.buffer = raw_fb;
    }
}

void GfxP4::enableMenuOverlay(bool enable)
{
    menu_overlay_enabled = enable;
}

pax_buf_t* GfxP4::getMenuFb()
{
    return &fb;
}

void GfxP4::lockMenuFb()
{
    xSemaphoreTake(menuFbMutex, portMAX_DELAY);
}

void GfxP4::unlockMenuFb()
{
    xSemaphoreGive(menuFbMutex);
}

const uint16_t* GfxP4::getC64Colors() const
{
    return c64Colors;
}
#endif
