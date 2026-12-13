#pragma once
#include <stdint.h>
void oled_init(void);
void oled_clear(void);
void oled_text(uint8_t x, uint8_t y, const char *s);
void oled_text2x(uint8_t x, uint8_t y, const char *s); //2x size: y must be a multiple of 8, uses two pages
void oled_flush(void);
