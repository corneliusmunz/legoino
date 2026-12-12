/*

BTstack example

This sketch demonstrates using Bluepad32 on a ESP32 board to control LEGO hub and motors with a Bluetooth gamepad
The ESP32 works like the Powered UP app, reading the inputs from the controller and sending commands to the LEGO hub

ESP32 board needs to support Bluetooth Classic which is used by gamepads like PlayStation DS4/DS5 and Xbox
(ESP-WROOM-32 or M5Stack Atom Lite)

To upload this sketch, install Bluepad32 in Arduino IDE
https://retro.moe/bluepad32/plat_arduino/

legoino + BTstack + Bluepad32 implementation limits the way how the gamepad and the hub are connected with ESP32

1. First, power the ESP32 and connect a gamepad
2. Then power on the LEGO hub
3. Next, click PS / XBox button on the gamepad so the ESP32 starts searching for the hub
4. Once connected, steering calibration is started
5. Use sticks to control motors attached to the hub: 
   - left stick for driving (combined ports A + B)
   - right for steering (port D)
6. Use Dpad left/right to trim steering
    - trim settings are saved to flash storage
7. Press and hold the hub's button for 1 second to disconnect from ESP32

This example assumes the hub is a CONTROL+ Technic Hub (88012) and the attached motors are Technic Large Motors (88013)
All other types of hubs / motors / sensors from legoino library can be also used. 
See the other examples to understand how to use them in your sketch

Make sure the hub's firmware is updated to the latest version using official Powered UP app

*/

#include <Bluepad32.h>

#include "gamepad.h"
// edit gamepad.cpp to change controls

#include "controlplus.h"
// edit controlplus.cpp to change hub/motor configuration

#include "ws2812.h"

void setup() {
  Serial.begin(115200);

  // uncomment & edit pin number if the board has an RGB LED (WS2812)
  // ws2812_setPin(27);
  // ws2812_setBrightness(20);
  
  gamepad_init();
  controlplus_init();  
}

void loop() {

  gamepad_update();
  vTaskDelay(1);
}
