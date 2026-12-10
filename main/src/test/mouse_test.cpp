// What the C64 reads from a host mouse made to look like a 1351 or a
// KoalaPad: the pot values on $d419/$d41a, which control port they come from,
// and the joystick lines the buttons pull low. The expected values follow
// VICE (src/joyport/mouse_1351.c, mouse_paddle.c, mouse.c, joyport.c).
//
//     make -C main/src/test mouse

#include <stdio.h>

#include "C64Mouse.hpp"

static int failures = 0;

static void check(const char* what, unsigned got, unsigned want)
{
    if (got != want) {
        printf("FAIL %s: got $%02x, want $%02x\n", what, got, want);
        failures++;
    }
}

// CIA 1 port A with bit 6 set selects port 1's pots, bit 7 port 2's
static const uint8_t SELECT_PORT1 = 0x40;
static const uint8_t SELECT_PORT2 = 0x80;
static const uint8_t SELECT_BOTH  = 0xc0;
static const uint8_t SELECT_NONE  = 0x00;

static void test_off()
{
    C64Mouse m;
    m.addMotion(10, 10);
    m.setButtons(C64MOUSE_BUTTON_LEFT | C64MOUSE_BUTTON_RIGHT);
    m.frame();
    check("off: potx", m.potX(SELECT_BOTH), 0xff);
    check("off: poty", m.potY(SELECT_BOTH), 0xff);
    check("off: port 1 lines", m.joyBits(1), 0xff);
    check("off: port 2 lines", m.joyBits(2), 0xff);
}

static void test_1351_position()
{
    C64Mouse m;
    m.setMode(C64Mouse::MOUSE_1351, 1);
    // At rest: (0 & 0x7f) + 0x40
    check("1351 rest potx", m.potX(SELECT_PORT1), 0x40);
    check("1351 rest poty", m.potY(SELECT_PORT1), 0x40);

    // Right 5 and down 3: x grows, and y shrinks because the C64 counts up
    m.addMotion(5, 3);
    m.frame();
    check("1351 potx after +5", m.potX(SELECT_PORT1), 0x45);
    check("1351 poty after down 3", m.potY(SELECT_PORT1), (uint8_t)(((-3) & 0x7f) + 0x40));

    // The counter wraps mod 128 with the offset added after
    m.setMode(C64Mouse::OFF, 1);
    m.setMode(C64Mouse::MOUSE_1351, 1);
    for (int i = 0; i < 3; i++) {
        m.addMotion(50, 0);
        m.frame();
    }
    check("1351 potx wraps", m.potX(SELECT_PORT1), (uint8_t)((150 & 0x7f) + 0x40));
}

static void test_1351_limit()
{
    // A step of more than 63 between two reads would alias, so VICE caps it
    // and drops the rest, scaling the other axis to keep the direction
    C64Mouse m;
    m.setMode(C64Mouse::MOUSE_1351, 1);
    m.addMotion(126, -63);  // y up 63, the C64 sees +63
    m.frame();
    check("1351 limited x", m.potX(SELECT_PORT1), (uint8_t)((63 & 0x7f) + 0x40));
    check("1351 scaled y", m.potY(SELECT_PORT1), (uint8_t)((31 & 0x7f) + 0x40));
    // What was over the cap is gone, not carried into the next frame
    m.frame();
    check("1351 excess dropped x", m.potX(SELECT_PORT1), (uint8_t)((63 & 0x7f) + 0x40));
}

static void test_1351_buttons()
{
    C64Mouse m;
    m.setMode(C64Mouse::MOUSE_1351, 2);
    m.setButtons(C64MOUSE_BUTTON_LEFT);
    check("1351 left is fire", m.joyBits(2), 0xef);
    m.setButtons(C64MOUSE_BUTTON_RIGHT);
    check("1351 right is up", m.joyBits(2), 0xfe);
    m.setButtons(C64MOUSE_BUTTON_LEFT | C64MOUSE_BUTTON_RIGHT);
    check("1351 both", m.joyBits(2), 0xee);
    check("1351 other port untouched", m.joyBits(1), 0xff);
}

static void test_pot_select()
{
    C64Mouse m;
    m.setMode(C64Mouse::MOUSE_1351, 2);
    m.addMotion(7, 0);
    m.frame();
    check("port 2 mouse, port 1 selected", m.potX(SELECT_PORT1), 0xff);
    check("port 2 mouse, port 2 selected", m.potX(SELECT_PORT2), 0x47);
    check("port 2 mouse, both selected", m.potX(SELECT_BOTH), 0x47);
    check("port 2 mouse, none selected", m.potX(SELECT_NONE), 0xff);
    // The kernal leaves $dc00 at $7f, which selects port 1
    m.setMode(C64Mouse::MOUSE_1351, 1);
    check("kernal $7f selects port 1", m.potX(0x7f), 0x47);
}

static void test_koalapad()
{
    C64Mouse m;
    m.setMode(C64Mouse::KOALAPAD, 1);
    check("koala centre x", m.potX(SELECT_PORT1), 128);
    check("koala centre y", m.potY(SELECT_PORT1), 0xff - 128);

    // Half speed: 20 counts right is 10 on the pad; down grows the pad's y
    m.addMotion(20, 20);
    m.frame();
    check("koala x after +20", m.potX(SELECT_PORT1), 138);
    check("koala y after down 20", m.potY(SELECT_PORT1), 0xff - 118);

    // It stops at the edge, and moving back responds at once
    m.addMotion(1000, 0);
    m.frame();
    check("koala x at the right edge", m.potX(SELECT_PORT1), 255);
    m.addMotion(-20, 0);
    m.frame();
    check("koala x back from the edge", m.potX(SELECT_PORT1), 245);

    m.setButtons(C64MOUSE_BUTTON_LEFT);
    check("koala left button is joystick left", m.joyBits(1), 0xfb);
    m.setButtons(C64MOUSE_BUTTON_RIGHT);
    check("koala right button is joystick right", m.joyBits(1), 0xf7);
}

static void test_mode_change_resets()
{
    C64Mouse m;
    m.setMode(C64Mouse::KOALAPAD, 1);
    m.addMotion(100, 0);
    m.frame();
    m.setMode(C64Mouse::MOUSE_1351, 1);
    m.setMode(C64Mouse::KOALAPAD, 1);
    check("koala recentred after a mode change", m.potX(SELECT_PORT1), 128);
    // Calling setMode with the same mode every frame changes nothing
    m.addMotion(10, 0);
    m.frame();
    m.setMode(C64Mouse::KOALAPAD, 1);
    check("same mode keeps the position", m.potX(SELECT_PORT1), 133);
}

int main()
{
    test_off();
    test_1351_position();
    test_1351_limit();
    test_1351_buttons();
    test_pot_select();
    test_koalapad();
    test_mode_change_resets();
    if (failures) {
        printf("mouse_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("mouse_test: all passed\n");
    return 0;
}
