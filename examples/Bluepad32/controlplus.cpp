#include "controlplus.h"

#include <Preferences.h>
#include <atomic>
#include "ws2812.h"

Lpf2Hub hub;

// max motor speed and power during calibration
int calibration_speed = 25;
int calibration_power = 50;

// values used after calibration is complete
int steer_speed = 100;
int steer_power = 100;

// max steer range = 85% of travel between mechanical stops
float steer_range = 0.85;

std::atomic<float> input_steer{0};
std::atomic<float> input_speed{0};
std::atomic<bool>  input_brake{false};
std::atomic<int>   trimOffset{0};

bool canConnect = false;
unsigned long buttonTimePressed = 0;

// motor ports
byte portA = (byte)ControlPlusHubPort::A;
byte portB = (byte)ControlPlusHubPort::B;
byte virtualPortAB = 0;

// steering port
byte portD = (byte)ControlPlusHubPort::D;


volatile int currentAngle = 0;
volatile int maxTurn = 0;
volatile int centerPos = 0;
volatile int lastSentAngle = 999999;
volatile int lastSentSpeed = 999999;
volatile bool steeringError = false;

Preferences prefs;

void controlplus_update(float speed, float steer, bool brake) {
    input_speed.store(speed);
    input_steer.store(steer);
    input_brake.store(brake);
}

void controlplus_trimSteering(int delta) {
    int newTrim = trimOffset.load() + delta;
    trimOffset.store(newTrim);
}

void controlplus_setup() {

    controlplus_calibrateSteering();

    // comment virtual port creation if only one motor is used
    hub.activateVirtualPort(portA, portB);
    virtualPortAB = controlplus_waitForVirtualPort(portA, portB, 1000);

    // indicate error status if calibration or virtual port creation were not successful
    if ( (maxTurn == 0) || (virtualPortAB == 0) ) {
        ws2812_setColor(255, 0, 0);
        hub.setLedRGBColor(255, 0, 0);
    } else {
        ws2812_setColor(0, 0, 255);
        hub.setLedRGBColor(0, 0, 255);
    }

}

void controlplus_loop() {

    // the real limit is the hub's ability to process commands on time
    // Technic hub can process only ~20 bytes of data per 15ms transmission interval
    // each motor command has 8 or 9 bytes size, so do not send more than 2 commands on every update

    // to control all 4 motors independently:
    // - either use virtual ports 
    // - or increade BLE interval from 6..12 to 24..40 
    // (which will result in 30ms transmission interval so hub executes all commands before next update)
    
    // input values are normalized from -1.0 to 1.0
    // hub port output range is -100..100

    float speed = input_speed.load() * 100.0;
    float steer = input_steer.load() * ((float) maxTurn);
    //bool brake = input_brake.load();

    // drive output - only if virtual port was created
    if (virtualPortAB > 0) {
        
        //if (brake)
        //    hub.setTachoMotorSpeed(virtualPortAB, 0, 100, BrakingStyle::BRAKE);
        //else
        //    hub.setBasicMotorSpeedForVirtualPort(virtualPortAB, speed, speed); // change to -speed if one of the motors needs CCW rotation

        int targetSpeed = speed;

        // Only transmit when targetSpeed was changed
        if (abs(targetSpeed - lastSentSpeed) >= 1) {
            hub.setBasicMotorSpeedForVirtualPort(virtualPortAB, targetSpeed, targetSpeed); // change to -speed if one of the motors needs CCW rotation
            lastSentSpeed = targetSpeed;
            //log_d("Set SPEED = %d", targetSpeed);
        }        
    }

    // steering output - only if calibration was successful
    if (maxTurn > 0) {
        int targetAngle = steer + trimOffset.load() + centerPos;

        // Clamp target within safe mechanical bounds [-maxTurn .. +maxTurn]
        if (targetAngle > maxTurn + centerPos) targetAngle = maxTurn + centerPos;
        if (targetAngle < -maxTurn + centerPos) targetAngle = -maxTurn + centerPos;

        // Only transmit when targetAngle was changed
        if (abs(targetAngle - lastSentAngle) >= 1) {
            hub.setAbsoluteMotorPosition(portD, steer_speed, targetAngle, steer_power, BrakingStyle::HOLD, 0);
            lastSentAngle = targetAngle;
            //log_d("Set POS = %d", targetAngle);
        }
    } else {
        // gear protection if the motor missed set POS and continues spinning
        if (steeringError) {
            hub.setBasicMotorSpeed(portD, 0);
            steeringError = false; // reset error state
        }
    }
}

void controlplus_task(void *ctx) {

    while (1) {

        vTaskDelay(10);

        //wait until connection is allowed
        if (!canConnect)
            continue;

        if (!hub.isConnected() && !hub.isConnecting()) 
        {
            ws2812_setColor(255, 255, 255);
            hub.init(); 
        }

        // connect flow. Search for BLE services and try to connect if the uuid of the hub is found
        if (hub.isConnecting()) {

            // request 7.5 .. 15 ms interval for BLE connection
            // the goal is to get minimum command latency (params are in BLE units = 1.25ms)
            hub.connectHub(6, 12);
            if (hub.isConnected()) {
                Serial.println("Connected to HUB");
                Serial.printf("Actual BLE connection parameters: MTU=%d bytes, interval=%d ms\n", 
                                        hub.getBleMTU(), 
                                        hub.getBleConnectionIntervalMillis());

                hub.setLedRGBColor(0, 0, 255);
                ws2812_setColor(0, 0, 255);

            } else {
                Serial.println("Failed to connect to HUB");
            }
        }


        buttonTimePressed = 0;

        hub.activateHubPropertyUpdate(HubPropertyReference::BUTTON, controlplus_hubPropertyChangeCallback);

        controlplus_setup();

        // wait before first commands
        delay(150);

        // send motor commands with 0x10 flag (no feedback to save hub's limited transmission bandwith)
        hub.setRequestCommandFeedback(false);

        // send commands using double interval that was negotiated with the hub during connect
        int updateInterval = hub.getBleConnectionIntervalMillis();

        // even if BLE layer negotiates 15ms interval, the hub is capable to process commands only every 30ms
        if (updateInterval < 30)
            updateInterval = 30;

        const TickType_t xPeriod = pdMS_TO_TICKS(updateInterval);
        TickType_t xLastWakeTime = xTaskGetTickCount();

        // while connected, send commands to hub
        while (hub.isConnected()) {      

            vTaskDelayUntil( &xLastWakeTime, xPeriod );

            controlplus_loop();

            if (buttonTimePressed > 0) {
                if (millis() - buttonTimePressed > 1000) {
                    Serial.println("Disconnecting HUB");
                    hub.disconnectHub();
                }
            }
        }        

        // save trim settings to flash
        prefs.putInt("trimOffset", trimOffset.load());

        Serial.println("ControlPlus hub is disconnected");
        canConnect = false;// next hub search is started intentionally

        ws2812_setColor(0, 0, 255);

        // uncomment so gamepad is disconnected after hub connection is closed
        // (useful when ESP32 is powered from the hub, so this implements a graceful poweroff)

        //gamepad->disconnect();
        //gamepad = nullptr;
        //ws2812_setColor(0, 255, 0);
    }
} 

void controlplus_connect() {

    if (canConnect == false) {            
            Serial.println("Starting HUB search"); 

            canConnect = true;
        }
}

void controlplus_init() {
    xTaskCreate( controlplus_task, "controlplus_task", 8*1024, NULL, 0, NULL);

    prefs.begin("controlplus", false);
    trimOffset.store(prefs.getInt("trimOffset", 0));
}

void controlplus_motorCallback(void *pHub, byte portNumber, DeviceType deviceType, uint8_t *pData) {
  if (portNumber == portD) {
    Lpf2Hub *hubInstance = (Lpf2Hub *)pHub;
    int angle = hubInstance->parseTachoMotor(pData);

    if (abs(angle - centerPos) > 720) {
         Serial.println("Motor overspin detected");
         steeringError = true; // disable steering
         maxTurn = 0;
    }

    currentAngle = angle;
  }
}

void controlplus_hubPropertyChangeCallback(void *pHub, HubPropertyReference hubProperty, uint8_t *pData) {
  Lpf2Hub *hub = (Lpf2Hub *)pHub;

  if (hubProperty == HubPropertyReference::BUTTON) {
    // Returns 1 when pressed, 0 when released
    byte buttonState = (byte)hub->parseHubButton(pData);
    
    if (buttonState == 1) {
      buttonTimePressed = millis();
    } else {
      buttonTimePressed = 0;
    }
  }
}

void controlplus_waitMotorStop() {

    int lastAngle = currentAngle;
    int initialAngle = currentAngle;
    unsigned long timeout = millis();
    while (millis() - timeout < 3000) {
        delay(150);
        if (abs(currentAngle - lastAngle) < 2) {
            break;
        }
        // safety check - if the motor misses mechanical stop, stop it immediately
        if (abs(currentAngle - initialAngle) > 360) {
            Serial.println("Motor overspin detected, cancel wait");
            break;
        }        
        lastAngle = currentAngle;
    }
}

int controlplus_detectSteeringRange(int speed) {

  hub.setTachoMotorSpeed(portD, speed, calibration_power, BrakingStyle::FLOAT);
  delay(300); 
  controlplus_waitMotorStop();  

  // Explicitly pass maxPower=0 and BrakingStyle::FLOAT so the hub releases the stall
  hub.setTachoMotorSpeed(portD, 0, 0, BrakingStyle::FLOAT);
  delay(300);
  return currentAngle;
}

void controlplus_calibrateSteering() {
  Serial.println("Starting steering calibration...");

  // Wait for Port D motor discovery
  int timeout = 0;
  bool motorFound = false;
  while (timeout < 1500) {

    if (hub.getDeviceTypeForPortNumber(portD) == (byte)DeviceType::TECHNIC_LARGE_LINEAR_MOTOR) {
        motorFound = true;
        break;
    }

    delay(100);
    timeout += 100;
  }

  if (!motorFound) {
    Serial.println("ERROR: Steering motor on Port D not found");
    maxTurn = 0;
    return;
  }

  // Enable Mode 2 (POS) notifications for calibration
  hub.activatePortDevice(portD, controlplus_motorCallback);
  delay(300);
  centerPos = currentAngle;

  // Sweep left and right limits
  int leftLimit = controlplus_detectSteeringRange(-calibration_speed);
  Serial.printf("Left done: %d\n", leftLimit);
  delay(300);

  int rightLimit = controlplus_detectSteeringRange(calibration_speed);
  Serial.printf("Right done: %d\n", rightLimit);  
  delay(300);

  int totalTravel = abs(rightLimit - leftLimit);
  centerPos = (leftLimit + rightLimit) / 2;  

  if ( (totalTravel < 20) || (totalTravel > 180) ){
    Serial.printf("ERROR: Steering range invalid (%d deg)\n", totalTravel);
    hub.deactivatePortDevice(portD);
    maxTurn = 0;
    return;
  }


  hub.setAbsoluteMotorPosition(portD, calibration_speed, centerPos, calibration_power, BrakingStyle::HOLD);
  controlplus_waitMotorStop();  


  maxTurn = (int)((totalTravel / 2) * steer_range);

  lastSentAngle = 999999;
  lastSentSpeed = 999999;
  steeringError = false;

  Serial.printf("Calibration OK: range=[%d..%d], travel=%d, maxTurn=+/-%d\n",
                leftLimit, rightLimit, totalTravel, maxTurn);

  // Update port notifications so mode 2 (POS) remains active, but no updates are sent thru BLE to meet hub's buffer limits
  // (actually delta is set to 360 degrees, which is far above steering angles)
  hub.deactivatePortDevice(portD);
  delay(150);
  hub.activatePortDevice(portD, controlplus_motorCallback, 2, 360);
  delay(150);
}


byte controlplus_waitForVirtualPort(byte port1, byte port2, int timeoutMillis) {

    int timeout = 0;
    byte virtualPort = 0;

    while (timeout < timeoutMillis) {
        
        virtualPort = hub.getVirtualPortNumberForPorts(port1, port2);
        
        if (virtualPort > 0)
            break;

        delay(100);   
        timeout += 100;     
    }
    
    if (virtualPort == 0) {
        Serial.println("Failed to get virtual port");
    }

    return virtualPort;
}