#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// A USB mouse in boot protocol. The USB task adds up its motion here; the
// emulation takes it once a frame. The two run on different cores, so both
// sides go through a spinlock.

// Button bits, as in a HID boot report
#define HID_MOUSE_BUTTON_LEFT   (1 << 0)
#define HID_MOUSE_BUTTON_RIGHT  (1 << 1)
#define HID_MOUSE_BUTTON_MIDDLE (1 << 2)

// One boot protocol report: buttons, then x and y as signed bytes.
void hid_mouse_handle_boot_report(const uint8_t *data, int length);

// The mouse was unplugged: release its buttons and drop pending motion.
void hid_mouse_disconnect(void);

// Motion since the last call (x right, y down, in mouse counts) and the
// buttons held now. Clears the motion. False when no mouse is attached.
bool hid_mouse_take(int *dx, int *dy, uint8_t *buttons);

#ifdef __cplusplus
}
#endif
