#ifndef NYAN_LAMP_H
#define NYAN_LAMP_H

#include <stdbool.h>
#include <stdint.h>

/* Windows 动态光(LampArray)最小实现: 只覆盖 31 颗主灯珠 */

bool lamp_is_active(void);
const uint8_t (*lamp_frame(void))[3];

uint16_t lamp_get_report(uint8_t report_id, uint8_t *buffer, uint16_t reqlen);
void lamp_set_report(uint8_t report_id, const uint8_t *buffer, uint16_t len);

#endif
