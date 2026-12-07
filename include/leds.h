#ifndef NYAN_LEDS_H
#define NYAN_LEDS_H

#include <stdbool.h>
#include <stdint.h>

void leds_init(void);
void leds_set(unsigned index, uint8_t r, uint8_t g, uint8_t b);
void leds_fill(uint8_t r, uint8_t g, uint8_t b);
void leds_status(uint8_t r, uint8_t g, uint8_t b);
void leds_flush(void);

#endif
