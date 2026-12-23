/*
 * BleTransportNimble.h - NimBLE-Arduino transport for the LEGO BLE backend.
 *
 * Guarded by LEGOINO_BLE_NIMBLE so it can be included unconditionally by
 * Lpf2Hub.cpp; the whole backend compiles to nothing when BTstack is selected.
 *
 * This backend targets the NimBLE-Arduino 2.6 API.
 * The 1.x API is not supported anymore: scan callbacks were renamed to
 * NimBLEScanCallbacks, NimBLEScan::start() lost its completion callback and
 * now takes milliseconds, and NimBLEClientCallbacks::onDisconnect() reports a
 * disconnect reason.
 */

#ifndef BleTransportNimble_h
#define BleTransportNimble_h

#include "BleDetect.h"

#if defined(ESP32) && defined(LEGOINO_BLE_NIMBLE)

#include "BleTransport.h"

#include <NimBLEDevice.h>

// Fail early with a readable message instead of a wall of type errors when a
// pre-2.x NimBLE-Arduino is installed. NIMBLE_CPP_VERSION only exists from 2.4
// on, so anything older is rejected as well.
#if !defined(NIMBLE_CPP_VERSION) || NIMBLE_CPP_VERSION < 0x020500
#error "Legoino's NimBLE backend requires NimBLE-Arduino 2.6.0 or newer"
#endif

#include "Lpf2HubConst.h"

class Lpf2Hub;
class BleTransportNimble;

class BleTransportNimbleClientCallbacks : public NimBLEClientCallbacks
{
public:
    explicit BleTransportNimbleClientCallbacks(BleTransportNimble *transport) : _transport(transport) {}

    void onConnect(NimBLEClient *pClient) override { (void)pClient; }
    void onDisconnect(NimBLEClient *pClient, int reason) override;

private:
    BleTransportNimble *_transport;
};

class BleTransportNimbleScanCallbacks : public NimBLEScanCallbacks
{
public:
    explicit BleTransportNimbleScanCallbacks(BleTransportNimble *transport) : _transport(transport) {}

    void onResult(const NimBLEAdvertisedDevice *advertisedDevice) override;
    void onScanEnd(const NimBLEScanResults &scanResults, int reason) override;

private:
    BleTransportNimble *_transport;
};

// NimBLE-Arduino BLE transport (central role) for the LEGO Wireless Protocol.
// Mirrors BleTransportBtstack so that Lpf2Hub stays transport-agnostic.
class BleTransportNimble : public BleTransport
{
public:
    void begin(Lpf2Hub *hub, const std::string &requestedAddress, uint32_t scanDurationSec) override;
    bool connect() override;
    bool isConnected() override;
    bool isConnecting() override;
    bool isScanning() override;
    void writeCharacteristic(const uint8_t *data, uint16_t length) override;
    void disconnect() override;
    void requestConnectionParameterUpdate(int minInterval, int maxInterval) override;
    int getMTU() override;
    int getConnectionInterval() override;
    LegoHubAddress getHubAddress() override;

    ~BleTransportNimble() override;

    void handleScanResult(const NimBLEAdvertisedDevice *advertisedDevice);
    void handleClientDisconnect();

private:
    void onNotify(NimBLERemoteCharacteristic *pChr, uint8_t *pData, size_t length, bool isNotify);

    Lpf2Hub *_hub = nullptr;
    NimBLEScan *_pScan = nullptr;
    NimBLEClient *_pClient = nullptr;
    NimBLERemoteCharacteristic *_pRemoteCharacteristic = nullptr;

    NimBLEUUID _bleUuid = NimBLEUUID(LPF2_UUID);
    NimBLEUUID _characteristicUuid = NimBLEUUID(LPF2_CHARACHTERISTIC);
    NimBLEAddress *_pServerAddress = nullptr;
    NimBLEAddress *_requestedBleAddress = nullptr;

    uint32_t _scanDuration = 10;

    // Pending connection parameters (applied before connect() or via live
    // update if already connected).
    uint16_t _connParamUpdateMinInterval = 0;
    uint16_t _connParamUpdateMaxInterval = 0;
};

#endif // ESP32 && LEGOINO_BLE_NIMBLE

#endif // BleTransportNimble_h