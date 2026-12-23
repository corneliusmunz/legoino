// ----------------------------------------------------------------------------
// BleDetect.h - Compile-time host stack detection.
//
// Pick the BLE backend depending on which Bluetooth library is present in the
// sketch workspace. The BTstack backend is keyed off <btstack.h>, which is
// shipped both by the "ESP32 + Bluepad32" board package and by a standalone
// BTstack host; <Bluepad32.h> only flags the Bluepad32 variant whose host is
// already running (so the stack must not be re-initialized):
//   <btstack.h>      -> LEGOINO_BLE_BTSTACK (BTstack / Bluepad32)
//   <NimBLEDevice.h> -> LEGOINO_BLE_NIMBLE  (NimBLE-Arduino)
// ----------------------------------------------------------------------------
#if defined(__has_include)
    #if __has_include(<btstack.h>)
        #define LEGOINO_BLE_BTSTACK 1
        #if __has_include(<Bluepad32.h>)
            #define LEGOINO_BLE_BLUEPAD32 1
        #endif
    #elif __has_include(<Bluepad32.h>)
        #define LEGOINO_BLE_BTSTACK 1
        #define LEGOINO_BLE_BLUEPAD32 1
    #elif __has_include(<NimBLEDevice.h>)
        #define LEGOINO_BLE_NIMBLE 1
        #define LEGOINO_ENABLE_HUB_EMULATION
    #else
        #warning No supported Bluetooth libraries found
    #endif
#endif

#if !defined(LEGOINO_BLE_BTSTACK) && !defined(LEGOINO_BLE_NIMBLE)
    #warning No supported Bluetooth libraries found
#endif