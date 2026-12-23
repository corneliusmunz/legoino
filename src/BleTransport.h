/*
 * BleTransport.h - transport abstraction for the LEGO BLE backend.
 *
 * The decoder/encoder of the LEGO Wireless Protocol lives in Lpf2Hub and is
 * byte-array based. This interface isolates the host Bluetooth stack so that
 * Lpf2Hub never talks to BTstack/NimBLE directly. The concrete transports live
 * in BleTransportBtstack.{h,cpp} (BTstack / Bluepad32) and
 * BleTransportNimble.{h,cpp} (NimBLE-Arduino).
 */

#ifndef BleTransport_h
#define BleTransport_h

#include <stdint.h>
#include <string>

#include "BleDetect.h"

// Hub address type returned by getHubAddress(). It remains backend-specific so
// the public API stays backward compatible:
//   NimBLE  -> NimBLEAddress (as in previous Legoino releases)
//   BTstack -> std::string   ("aa:bb:cc:dd:ee:ff")
#if defined(LEGOINO_BLE_NIMBLE)
#include <NimBLEDevice.h>
typedef NimBLEAddress LegoHubAddress;
#else
typedef std::string LegoHubAddress;
#endif

class Lpf2Hub;

// Transport-agnostic BLE backend used by Lpf2Hub.
class BleTransport
{
public:
    virtual ~BleTransport() {}

    // Set up the BLE stack and start scanning for a hub. requestedAddress is
    // a "aa:bb:cc:dd:ee:ff" string or empty to accept the first matching hub.
    virtual void begin(Lpf2Hub *hub, const std::string &requestedAddress, uint32_t scanDurationSec) = 0;

    // Connect to a hub discovered during scanning (async initiation).
    virtual bool connect() = 0;

    virtual bool isConnected() = 0;
    virtual bool isConnecting() = 0;
    virtual bool isScanning() = 0;

    // Queue a write-without-response to the LPF2 characteristic. The data is
    // copied immediately; the caller may release its buffer on return.
    virtual void writeCharacteristic(const uint8_t *data, uint16_t length) = 0;

    // Gracefully disconnect the underlying BLE connection. After this call
    // the transport is in an idle state; connect() can be called again.
    virtual void disconnect() = 0;

    // Request a BLE connection parameter update.
    // minInterval / maxInterval are in units of 1.25 ms (BLE spec units).
    // Latency and supervision timeout are left at platform defaults.
    virtual void requestConnectionParameterUpdate(int minInterval, int maxInterval) = 0;

    // Return the ATT MTU currently negotiated on this connection (or 23 if
    // not connected / not yet negotiated).
    virtual int getMTU() = 0;

    // Return the currently negotiated BLE connection interval in units of
    // 1.25 ms (or 0 when not connected).
    virtual int getConnectionInterval() = 0;

    // Currently connected hub address (see LegoHubAddress above).
    virtual LegoHubAddress getHubAddress() = 0;
};

#endif // BleTransport_h