#pragma once

#include <Arduino.h>

void ws2812_setPin(int _pin);
void ws2812_setBrightness(int _maxBrightness);
void ws2812_setColor(uint8_t r, uint8_t g, uint8_t b);