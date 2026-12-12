#include "ws2812.h"

#include <esp32-hal-rmt.h>

rmt_obj_t* rmt_send = NULL;
rmt_data_t led_data[24]; // 24 bits for 1 LED
int pin = -1;
int maxBrightness = 255;

void ws2812_setPin(int _pin) {
  pin = _pin;
  rmt_send = rmtInit(pin, RMT_TX_MODE, RMT_MEM_64);
  rmtSetTick(rmt_send, 100); // 1 tick = 100ns
}

void ws2812_setBrightness(int _maxBrightness) {
  maxBrightness = _maxBrightness;
}

void encodeByte(uint8_t val, int& index) {
  for (int bit = 7; bit >= 0; bit--) {
    if (val & (1 << bit)) {
      led_data[index].level0 = 1;
      led_data[index].duration0 = 8; // 800ns HIGH
      led_data[index].level1 = 0;
      led_data[index].duration1 = 5; // 500ns LOW
    } else {
      led_data[index].level0 = 1;
      led_data[index].duration0 = 4; // 400ns HIGH
      led_data[index].level1 = 0;
      led_data[index].duration1 = 8; // 800ns LOW
    }
    index++;
  }
}

void ws2812_setColor(uint8_t r, uint8_t g, uint8_t b) {

  // ensure pin was set in ws2812_setup 
  if (pin < 0)
    return;

  uint8_t scaledR = (r * maxBrightness) / 255;
  uint8_t scaledG = (g * maxBrightness) / 255;
  uint8_t scaledB = (b * maxBrightness) / 255;    

  int idx = 0;
  encodeByte(scaledG, idx); // Green first
  encodeByte(scaledR, idx); // Red second
  encodeByte(scaledB, idx); // Blue third

  rmtWriteBlocking(rmt_send, led_data, 24);
  delayMicroseconds(60); // Latch signal
}