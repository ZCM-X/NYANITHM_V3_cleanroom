#include "hid.h"

#include <string.h>

#include "tusb.h"

static uint8_t kbd_report[15];
static uint8_t kbd_last[15];

void hid_kbd_begin(void)
{
    memset(kbd_report, 0, sizeof(kbd_report));
}

void hid_kbd_add(uint8_t usage)
{
    if (usage < 0x04u || usage > 0x65u) {
        return;
    }
    uint16_t bit = (uint16_t)(usage - 0x04u);
    kbd_report[2u + bit / 8u] |= (uint8_t)(1u << (bit % 8u));
}

void hid_kbd_flush(void)
{
    if (memcmp(kbd_report, kbd_last, sizeof(kbd_report)) == 0) {
        return;
    }
    if (!tud_hid_n_ready(HID_INSTANCE_KBD)) {
        return;
    }
    if (tud_hid_n_report(HID_INSTANCE_KBD, 0, kbd_report, sizeof(kbd_report))) {
        memcpy(kbd_last, kbd_report, sizeof(kbd_report));
    }
}

bool hid_mouse_ready(void)
{
    return tud_hid_n_ready(HID_INSTANCE_MOUSE);
}

bool hid_mouse_send(uint8_t buttons, uint16_t x, uint16_t y)
{
    uint8_t report[5] = {
        buttons,
        (uint8_t)(x & 0xFFu), (uint8_t)(x >> 8),
        (uint8_t)(y & 0xFFu), (uint8_t)(y >> 8),
    };
    return tud_hid_n_report(HID_INSTANCE_MOUSE, 0, report, sizeof(report));
}
