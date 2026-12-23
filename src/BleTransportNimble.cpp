/*
 * BleTransportNimble.cpp - NimBLE-Arduino transport for the LEGO BLE backend.
 *
 * Mirrors BleTransportBtstack so that Lpf2Hub stays transport-agnostic.
 */

#include "BleTransportNimble.h"

#if defined(ESP32) && defined(LEGOINO_BLE_NIMBLE)

#include "Lpf2Hub.h"

#include <functional>

// ---- state helpers moved out of the header -------------------------------
bool BleTransportNimble::isConnected()  { return _hub != nullptr && _hub->_isConnected; }
bool BleTransportNimble::isConnecting() { return _hub != nullptr && _hub->_isConnecting; }
bool BleTransportNimble::isScanning()   { return _pScan != nullptr && _pScan->isScanning(); }

// The scan object and the BLE client are NimBLE singletons shared by all hubs;
// only the NimBLEAddress objects allocated by this transport belong to it (they
// were leaked before). The client is intentionally left untouched, it is
// released on disconnect and reused by the next connect().
BleTransportNimble::~BleTransportNimble()
{
    delete _pServerAddress;
    _pServerAddress = nullptr;
    delete _requestedBleAddress;
    _requestedBleAddress = nullptr;
}

void BleTransportNimble::begin(Lpf2Hub *hub, const std::string &requestedAddress, uint32_t scanDurationSec)
{
    _hub = hub;
    _scanDuration = scanDurationSec;

    // NimBLE-Arduino 2.x requires the address type explicitly (1.x defaulted
    // to BLE_ADDR_PUBLIC); keep the previous public-address behaviour.
    _requestedBleAddress = requestedAddress.empty() ? nullptr : new NimBLEAddress(requestedAddress, BLE_ADDR_PUBLIC);

    if (_hub)
    {
        _hub->_isConnected = false;
        _hub->_isConnecting = false;
        _hub->_hubType = HubType::UNKNOWNHUB;
    }

    NimBLEDevice::init("");
    _pScan = NimBLEDevice::getScan();
    _pScan->setScanCallbacks(new BleTransportNimbleScanCallbacks(this), false);
    _pScan->setActiveScan(true);
    // NimBLE-Arduino 2.x expects the scan duration in milliseconds. A duration
    // of 0 still means "scan until stopped".
    _pScan->start(_scanDuration * 1000, false, true);
}

void BleTransportNimbleScanCallbacks::onScanEnd(const NimBLEScanResults &scanResults, int reason)
{
    (void)reason;
    log_d("Number of devices: %d", scanResults.getCount());
    for (int i = 0; i < scanResults.getCount(); i++)
    {
        const NimBLEAdvertisedDevice *device = scanResults.getDevice(i);
        if (device != nullptr)
        {
            log_d("device[%d]: %s", i, device->toString().c_str());
        }
    }
}

void BleTransportNimble::handleScanResult(const NimBLEAdvertisedDevice *advertisedDevice)
{
    log_d("advertised device: %s", advertisedDevice->toString().c_str());

    if (advertisedDevice->haveServiceUUID() &&
        advertisedDevice->getServiceUUID().equals(_bleUuid) &&
        (_requestedBleAddress == nullptr || advertisedDevice->getAddress().equals(*_requestedBleAddress)))
    {
        advertisedDevice->getScan()->stop();
        _pServerAddress = new NimBLEAddress(advertisedDevice->getAddress());

        if (_hub)
        {
            _hub->_hubName = advertisedDevice->getName();

            if (advertisedDevice->haveManufacturerData())
            {
                // Keep the returned std::string in scope: getManufacturerData()
                // returns by value, so calling .data() on the temporary would
                // leave a dangling pointer.
                std::string manufacturerData = advertisedDevice->getManufacturerData();
                if (manufacturerData.length() >= 4)
                {
                    uint8_t hubType = static_cast<uint8_t>(manufacturerData[3]);
                    log_d("manufacturer data hub type: %x", hubType);
                    switch (hubType)
                    {
                    case DUPLO_TRAIN_HUB_ID:   _hub->_hubType = HubType::DUPLO_TRAIN_HUB;   break;
                    case BOOST_MOVE_HUB_ID:    _hub->_hubType = HubType::BOOST_MOVE_HUB;    break;
                    case POWERED_UP_HUB_ID:    _hub->_hubType = HubType::POWERED_UP_HUB;    break;
                    case POWERED_UP_REMOTE_ID: _hub->_hubType = HubType::POWERED_UP_REMOTE; break;
                    case CONTROL_PLUS_HUB_ID:  _hub->_hubType = HubType::CONTROL_PLUS_HUB;  break;
                    case MARIO_HUB_ID:         _hub->_hubType = HubType::MARIO_HUB;         break;
                    default:                   _hub->_hubType = HubType::UNKNOWNHUB;        break;
                    }
                }
            }
            _hub->_isConnecting = true;
        }
    }
}

bool BleTransportNimble::connect()
{
    if (_pServerAddress == nullptr)
    {
        return false;
    }

    NimBLEAddress address = *_pServerAddress;
    NimBLEClient *pClient = nullptr;

    log_d("number of ble clients: %d", (int)NimBLEDevice::getCreatedClientCount());

    if (NimBLEDevice::getCreatedClientCount())
    {
        pClient = NimBLEDevice::getClientByPeerAddress(address);
        if (pClient)
        {
            // Apply user's requested connection parameters before connecting.
            // setConnectionParams() stages values for the next connect() call.
            if (_connParamUpdateMinInterval > 0 && _connParamUpdateMaxInterval > 0)
            {
                log_i("applying connection parameters before connect: interval [%d, %d] * 1.25 ms",
                      _connParamUpdateMinInterval, _connParamUpdateMaxInterval);
                pClient->setConnectionParams(
                    _connParamUpdateMinInterval, _connParamUpdateMaxInterval, 0, 100);
            }

            if (!pClient->connect(address, false))
            {
                log_e("reconnect failed");
                return false;
            }
            log_d("reconnect client");
        }
        else
        {
            pClient = NimBLEDevice::getDisconnectedClient();
        }
    }

    if (!pClient)
    {
        // NimBLE-Arduino 2.x returns nullptr once the maximum number of clients
        // (NIMBLE_MAX_CONNECTIONS) has been reached.
        pClient = NimBLEDevice::createClient();
        if (pClient == nullptr)
        {
            log_w("max clients reached - no more connections available: %d", (int)NimBLEDevice::getCreatedClientCount());
            return false;
        }
    }

    if (!pClient->isConnected())
    {
        // Apply user's requested connection parameters before connecting.
        // setConnectionParams() stages values for the next connect() call.
        if (_connParamUpdateMinInterval > 0 && _connParamUpdateMaxInterval > 0)
        {
            log_i("applying connection parameters before connect: interval [%d, %d] * 1.25 ms",
                  _connParamUpdateMinInterval, _connParamUpdateMaxInterval);
            pClient->setConnectionParams(
                _connParamUpdateMinInterval, _connParamUpdateMaxInterval, 0, 100);
        }

        if (!pClient->connect(address))
        {
            log_e("failed to connect");
            return false;
        }
    }

    log_d("connected to: %s, RSSI: %d", pClient->getPeerAddress().toString().c_str(), pClient->getRssi());

    NimBLERemoteService *pRemoteService = pClient->getService(_bleUuid);
    if (pRemoteService == nullptr)
    {
        log_e("failed to get ble service");
        return false;
    }

    _pRemoteCharacteristic = pRemoteService->getCharacteristic(_characteristicUuid);
    if (_pRemoteCharacteristic == nullptr)
    {
        log_e("failed to get ble characteristic");
        return false;
    }

    if (_pRemoteCharacteristic->canNotify())
    {
        _pRemoteCharacteristic->subscribe(
            true,
            std::bind(&BleTransportNimble::onNotify, this,
                      std::placeholders::_1, std::placeholders::_2,
                      std::placeholders::_3, std::placeholders::_4),
            true);
    }

    pClient->setClientCallbacks(new BleTransportNimbleClientCallbacks(this));
    _pClient = pClient;

    if (_hub)
    {
        _hub->_isConnected = true;
        _hub->_isConnecting = false;
    }
    return true;
}

void BleTransportNimble::writeCharacteristic(const uint8_t *data, uint16_t length)
{
    if (_pRemoteCharacteristic == nullptr)
    {
        log_e("remote characteristic not available");
        return;
    }
    _pRemoteCharacteristic->writeValue(data, length, false);
}

void BleTransportNimble::disconnect()
{
    if (_pClient == nullptr || !_pClient->isConnected())
    {
        return;
    }
    // NimBLEClient::disconnect() terminates the underlying BLE connection.
    // The onDisconnect callback (BleTransportNimbleClientCallbacks) will fire
    // and update _hub->_isConnected / _hub->_isConnecting.
    _pClient->disconnect();
    log_d("disconnect requested");
}

void BleTransportNimble::requestConnectionParameterUpdate(int minInterval, int maxInterval)
{
    // Always store the parameters — they will be applied at connection time
    // (setConnectionParams before connect) or via a live update if the hub
    // is already connected.
    _connParamUpdateMinInterval = (uint16_t)minInterval;
    _connParamUpdateMaxInterval = (uint16_t)maxInterval;

    if (_pClient != nullptr && _pClient->isConnected())
    {
        log_i("requesting connection parameter update: interval [%d, %d] * 1.25 ms",
              minInterval, maxInterval);
        // updateConnParams() sends an actual LL connection parameter update to the
        // currently-connected hub (setConnectionParams() would only stage values for
        // the *next* connection without affecting the live one). The request is
        // asynchronous: the hub may accept or reject it, and NimBLE-Arduino does not
        // expose a completion callback for a central-initiated update, so the final
        // negotiated values cannot be logged here. After the negotiation settles,
        // getConnInfo()/getConnectionInterval() report the new interval.
        if (!_pClient->updateConnParams(
                _connParamUpdateMinInterval, _connParamUpdateMaxInterval,
                0,     // latency  - no slave latency
                100))  // timeout  - 100 x 10 ms = 1 s
        {
            log_w("connection parameter update request failed");
            return;
        }

        // These are the current (pre-update) values; the negotiated result is
        // observable later via getConnectionInterval().
        NimBLEConnInfo connInfo = _pClient->getConnInfo();
        uint16_t actualInterval = connInfo.getConnInterval();
        uint16_t mtu = _pClient->getMTU();
        log_i("current (pre-update) connection interval: %u * 1.25 ms, MTU: %u",
              actualInterval, mtu);
    }
}

int BleTransportNimble::getMTU()
{
    if (_pClient == nullptr || !_pClient->isConnected()) return 23;
    return (int)_pClient->getMTU();
}

int BleTransportNimble::getConnectionInterval()
{
    if (_pClient == nullptr || !_pClient->isConnected()) return 0;
    return (int)_pClient->getConnInfo().getConnInterval();
}

LegoHubAddress BleTransportNimble::getHubAddress()
{
    if (_pServerAddress == nullptr)
    {
        return NimBLEAddress();
    }
    return *_pServerAddress;
}

void BleTransportNimble::handleClientDisconnect()
{
    if (_hub)
    {
        _hub->_isConnected = false;
        _hub->_isConnecting = false;
    }
    log_d("disconnected client");
}

void BleTransportNimble::onNotify(NimBLERemoteCharacteristic *pChr, uint8_t *pData, size_t length, bool isNotify)
{
    (void)pChr;
    (void)isNotify;
    if (_hub && pData && length >= 3)
    {
        _hub->handleNotification(pData, (uint16_t)length);
    }
}

void BleTransportNimbleClientCallbacks::onDisconnect(NimBLEClient *pClient, int reason)
{
    (void)pClient;
    (void)reason;
    _transport->handleClientDisconnect();
}

void BleTransportNimbleScanCallbacks::onResult(const NimBLEAdvertisedDevice *advertisedDevice)
{
    _transport->handleScanResult(advertisedDevice);
}

#endif // ESP32 && LEGOINO_BLE_NIMBLE
