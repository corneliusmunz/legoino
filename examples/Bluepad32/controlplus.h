#pragma once

// include legoino header after Bluepad32 so library detection can find BTstack
#include <Bluepad32.h>
#include <Lpf2Hub.h> 

void controlplus_init();
void controlplus_update(float speed, float steer, bool brake);
void controlplus_trimSteering(int delta);

void controlplus_connect();
void controlplus_task(void *ctx);

void controlplus_motorCallback(void *pHub, byte portNumber, DeviceType deviceType, uint8_t *pData);
void controlplus_hubPropertyChangeCallback(void *pHub, HubPropertyReference hubProperty, uint8_t *pData);

void controlplus_waitMotorStop();
int controlplus_detectSteeringRange(int speed);
void controlplus_calibrateSteering();
byte controlplus_waitForVirtualPort(byte port1, byte port2, int timeoutMillis);