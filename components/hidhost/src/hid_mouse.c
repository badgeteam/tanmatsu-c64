#include "hid_mouse.h"

#include "freertos/FreeRTOS.h"

static portMUX_TYPE mouse_lock = portMUX_INITIALIZER_UNLOCKED;
static int          mouse_dx;
static int          mouse_dy;
static uint8_t      mouse_buttons;
static bool         mouse_attached;

void hid_mouse_handle_boot_report(const uint8_t *data, int length)
{
    // A boot report is three bytes; some mice add a wheel byte after them
    if (length < 3) {
        return;
    }
    portENTER_CRITICAL(&mouse_lock);
    mouse_buttons = data[0] & 0x07;
    mouse_dx += (int8_t)data[1];
    mouse_dy += (int8_t)data[2];
    mouse_attached = true;
    portEXIT_CRITICAL(&mouse_lock);
}

void hid_mouse_disconnect(void)
{
    portENTER_CRITICAL(&mouse_lock);
    mouse_dx       = 0;
    mouse_dy       = 0;
    mouse_buttons  = 0;
    mouse_attached = false;
    portEXIT_CRITICAL(&mouse_lock);
}

bool hid_mouse_take(int *dx, int *dy, uint8_t *buttons)
{
    portENTER_CRITICAL(&mouse_lock);
    *dx      = mouse_dx;
    *dy      = mouse_dy;
    *buttons = mouse_buttons;
    mouse_dx = 0;
    mouse_dy = 0;
    bool attached = mouse_attached;
    portEXIT_CRITICAL(&mouse_lock);
    return attached;
}
