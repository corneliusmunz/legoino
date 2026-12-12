#pragma once

#define CONTROLLER_STICK_DEADZONE_LOW 50
#define CONTROLLER_STICK_DEADZONE_HIGH 500

#define CONTROLLER_TRIGGER_DEADZONE_LOW 5
#define CONTROLLER_TRIGGER_DEADZONE_HIGH 1000

#define gamepad_wasClicked(btn) gamepad_wasClickedImpl(__LINE__,(btn))

void gamepad_update();
void gamepad_init();

float gamepad_normalizeStickInput(int input);
float gamepad_normalizeTriggerInput(int input);
bool gamepad_wasClickedImpl(int index, bool newValue);

