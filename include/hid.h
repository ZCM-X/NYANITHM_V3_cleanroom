#ifndef NYAN_HID_H
#define NYAN_HID_H

#include <stdbool.h>
#include <stdint.h>

/* HID 实例号: 与 USB 描述符里 HID 接口出现顺序一致 */
#define HID_INSTANCE_KBD    0
#define HID_INSTANCE_LAMP   1
#define HID_INSTANCE_MOUSE  2

void hid_kbd_begin(void);
void hid_kbd_add(uint8_t usage);
void hid_kbd_flush(void);

bool hid_mouse_ready(void);
bool hid_mouse_send(uint8_t buttons, uint16_t x, uint16_t y);

#endif
