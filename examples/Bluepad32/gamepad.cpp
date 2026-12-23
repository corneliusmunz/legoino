#include "gamepad.h"
#include <Bluepad32.h>
#include <map>
#include "controlplus.h"
#include "ws2812.h"

ControllerPtr gamepad = nullptr;

void gamepad_process(ControllerPtr gamepad) {

    /*
        PS4/XBox mode - Left Stick + Right Trigger
    */
    float speed = gamepad_normalizeTriggerInput(gamepad->throttle());

    if (gamepad->y())
        speed = -speed;

    float steer = gamepad_normalizeStickInput(gamepad->axisX());
    bool brake = gamepad->brake() > 0;

    /*
        Toy car mode - Left Stick + Right Stick
    */

    static bool simpleMode = true;

    if (gamepad_wasClicked(gamepad->l1() && gamepad->r1())) {
        simpleMode = !simpleMode;
        Serial.println("Input mode changed");
    }

    if (simpleMode) {
        speed = -gamepad_normalizeStickInput(gamepad->axisY());
        steer = gamepad_normalizeStickInput(gamepad->axisRX());
    }

    // Thread-safe input update
    controlplus_update(speed, steer, brake);

    // PS / XBox button click - start connection to HUB
    if (gamepad_wasClicked(gamepad->miscSystem())) {     
        controlplus_connect();
    }

    // adjust trim
    if (gamepad_wasClicked(gamepad->dpad() & 0x08)) {
        controlplus_trimSteering(-1);
    }
    if (gamepad_wasClicked(gamepad->dpad() & 0x04)) {
        controlplus_trimSteering(1);
    }
}

void onConnectedController(ControllerPtr ctl) {
    bool foundEmptySlot = false;
    if (gamepad == nullptr) {
        Serial.printf("CALLBACK: Controller is connected\n");
        ControllerProperties properties = ctl->getProperties();
        Serial.printf("Controller model: %s, VID=0x%04x, PID=0x%04x\n", ctl->getModelName().c_str(), properties.vendor_id,
                        properties.product_id);
        gamepad = ctl;
        foundEmptySlot = true;
        BP32.enableNewBluetoothConnections(false);
        ws2812_setColor(0, 0, 255);
    }
    if (!foundEmptySlot) {
        Serial.println("CALLBACK: Controller connected, but could not found empty slot");
    }
}

void onDisconnectedController(ControllerPtr ctl) {
    bool foundController = false;

    if (gamepad == ctl) {
        Serial.printf("CALLBACK: Controller disconnected\n");
        gamepad = nullptr;
        foundController = true;
        BP32.enableNewBluetoothConnections(true);
    }

    if (!foundController) {
        Serial.println("CALLBACK: Controller disconnected, but not found in myControllers");
    }

    controlplus_update(0, 0, false);
    ws2812_setColor(0, 255, 0);
}

void gamepad_init() {

    Serial.printf("Firmware: %s\n", BP32.firmwareVersion());
    const uint8_t* addr = BP32.localBdAddress();
    Serial.printf("BD Addr: %2X:%2X:%2X:%2X:%2X:%2X\n", addr[0], addr[1], addr[2], addr[3], addr[4], addr[5]);

    BP32.setup(&onConnectedController, &onDisconnectedController);
    //BP32.forgetBluetoothKeys();
    BP32.enableVirtualDevice(false);

    Serial.println("Bluepad32 setup finished");

    ws2812_setColor(0, 255, 0);
}

void gamepad_update() {

    // get updates from controller
    bool dataUpdated = BP32.update();
    if (dataUpdated)
    {
        if ((gamepad != nullptr) && gamepad->isConnected() && gamepad->hasData())
        {
            if (gamepad->isGamepad())
            {
                gamepad_process(gamepad);
            }
            else
            {
                Serial.println("Unsupported controller, disconnecting");
                gamepad->disconnect();
                gamepad = nullptr;
            }
        }
    }
}

float gamepad_normalizeStickInput(int input) {

    if (abs(input) < CONTROLLER_STICK_DEADZONE_LOW)
        return 0;

    float sign = input > 0 ? 1.0 : -1.0;
    if (abs(input) > CONTROLLER_STICK_DEADZONE_HIGH)
        return sign;

    return ((float)input) / 512.0;
}

float gamepad_normalizeTriggerInput(int input) {

    if (input < CONTROLLER_TRIGGER_DEADZONE_LOW)
        return 0;

    if (input > CONTROLLER_TRIGGER_DEADZONE_HIGH)
        return 1;

    return ((float)input) / 1024.0 ;
}

bool gamepad_wasClickedImpl(int index, bool newValue) {

    static std::map<int, bool> currentClickValues;
    
    if (currentClickValues.count(index) == 0)
      currentClickValues[index] = false;

    bool click = false;
    if (newValue) {
      click = !(currentClickValues[index]);
    }
    currentClickValues[index] = newValue;
    return click;
}