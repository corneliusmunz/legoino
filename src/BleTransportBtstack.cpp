/*
 * BleTransportBtstack.cpp - BTstack/Bluepad32 transport for the LEGO BLE backend.
 *
 * The complete GAP/GATT state machine lives here so that Lpf2Hub only talks to
 * the transport-agnostic BleTransport interface. BTstack runs on its own
 * main thread (Bluepad32 drives it through BP32.update()); every BTstack API
 * call therefore has to be marshaled with
 * btstack_run_loop_execute_on_main_thread().
 */

#include "BleTransportBtstack.h"

#if defined(ESP32) && defined(LEGOINO_BLE_BTSTACK)

#include "Lpf2Hub.h"

#include <stdio.h>
#include <string.h>
#include "freertos/portmacro.h"

// ---- state helpers moved out of the header -------------------------------
bool BleTransportBtstack::isConnected()  { return _hub != nullptr && _hub->_isConnected; }
bool BleTransportBtstack::isConnecting() { return _hub != nullptr && _hub->_isConnecting; }
bool BleTransportBtstack::isScanning()   { return _state == STATE_SCANNING; }

// LEGO LPW service/characteristic UUIDs in the big-endian byte order BTstack
// uses internally:
//   00001623-1212-efde-1623-785feabcd123
//   00001624-1212-efde-1623-785feabcd123
static const uint8_t LPF2_SERVICE_UUID[16] = {0x00, 0x00, 0x16, 0x23, 0x12, 0x12, 0xEF, 0xDE, 0x16, 0x23, 0x78, 0x5F, 0xEA, 0xBC, 0xD1, 0x23};
static const uint8_t LPF2_CHARACTERISTIC_UUID[16] = {0x00, 0x00, 0x16, 0x24, 0x12, 0x12, 0xEF, 0xDE, 0x16, 0x23, 0x78, 0x5F, 0xEA, 0xBC, 0xD1, 0x23};
static const uint16_t LPF2_SERVICE_UUID16 = 0x1623;

// Bluetooth SIG company identifier: LEGO System A/S
#define LEGO_COMPANY_ID 0x0397

class BleTransportBtstack;

static void legoino_hci_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size);
static void legoino_gatt_client_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size);

// Multi-hub support: every live transport registers itself in begin() so that
// the broadcast GAP/GATT events can be routed to the instance they belong to.
// Advertising reports and connection completes are broadcast by BTstack and
// carry no transport id, so they have to be matched against all live instances
// (by state, by peer address or by connection handle).
//
// The registry is only touched for pointer copies under a critical section; the
// transports themselves are always called after the snapshot has been taken.
#ifndef LEGOINO_MAX_HUBS
#define LEGOINO_MAX_HUBS 9
#endif
static BleTransportBtstack *s_transports[LEGOINO_MAX_HUBS];
static portMUX_TYPE s_transportsMux = portMUX_INITIALIZER_UNLOCKED;

static bool registerTransport(BleTransportBtstack *transport)
{
    bool registered = false;
    portENTER_CRITICAL(&s_transportsMux);
    for (int i = 0; i < LEGOINO_MAX_HUBS; i++)
    {
        if (s_transports[i] == transport)
        {
            registered = true;
            break;
        }
    }
    if (!registered)
    {
        for (int i = 0; i < LEGOINO_MAX_HUBS; i++)
        {
            if (s_transports[i] == nullptr)
            {
                s_transports[i] = transport;
                registered = true;
                break;
            }
        }
    }
    portEXIT_CRITICAL(&s_transportsMux);
    return registered;
}

static void unregisterTransport(BleTransportBtstack *transport)
{
    portENTER_CRITICAL(&s_transportsMux);
    for (int i = 0; i < LEGOINO_MAX_HUBS; i++)
    {
        if (s_transports[i] == transport)
        {
            s_transports[i] = nullptr;
            break;
        }
    }
    portEXIT_CRITICAL(&s_transportsMux);
}

// Copies the currently registered transports into out (max LEGOINO_MAX_HUBS
// entries) and returns the number of entries.
static int snapshotTransports(BleTransportBtstack **out)
{
    int count = 0;
    portENTER_CRITICAL(&s_transportsMux);
    for (int i = 0; i < LEGOINO_MAX_HUBS; i++)
    {
        if (s_transports[i] != nullptr)
        {
            out[count++] = s_transports[i];
        }
    }
    portEXIT_CRITICAL(&s_transportsMux);
    return count;
}

static btstack_packet_callback_registration_t s_hciEventCallbackRegistration;
static btstack_packet_callback_registration_t s_smEventCallbackRegistration;
static bool s_stackInitialized = false;

static BleTransportBtstack *findHubByConnectionHandle(hci_con_handle_t handle)
{
    BleTransportBtstack *transports[LEGOINO_MAX_HUBS];
    int count = snapshotTransports(transports);
    for (int i = 0; i < count; i++)
    {
        if (transports[i]->connectionHandle() == handle)
        {
            return transports[i];
        }
    }
    return nullptr;
}

// A transport is interested in advertising reports while it scans and after it
// found its hub but before the connection is established (the scan response
// which carries the hub name arrives after the advertisement).
static bool isAdvertisingTarget(BleTransportBtstack *transport)
{
    return transport->state() == BleTransportBtstack::STATE_SCANNING ||
           transport->state() == BleTransportBtstack::STATE_HUB_FOUND;
}

// ---- BTstack packet handlers ------------------------------------------------

static void dispatchAdvertisingReport(uint8_t *packet)
{
    BleTransportBtstack *transports[LEGOINO_MAX_HUBS];
    int count = snapshotTransports(transports);
    for (int i = 0; i < count; i++)
    {
        if (isAdvertisingTarget(transports[i]))
        {
            transports[i]->handleAdvertisingReport(packet);
        }
    }
}

static void dispatchConnectionComplete(uint8_t *packet)
{
    bd_addr_t peerAddress;
    gap_subevent_le_connection_complete_get_peer_address(packet, peerAddress);

    BleTransportBtstack *transports[LEGOINO_MAX_HUBS];
    int count = snapshotTransports(transports);
    for (int i = 0; i < count; i++)
    {
        if (transports[i]->state() == BleTransportBtstack::STATE_W4_CONNECTION &&
            memcmp(transports[i]->peerAddress(), peerAddress, 6) == 0)
        {
            transports[i]->handleConnectionComplete(packet);
            return;
        }
    }
    // Not one of our hubs (e.g. a Bluepad32 gamepad connected over LE).
    log_d("connection complete for unknown peer %02x:%02x:%02x:%02x:%02x:%02x",
          peerAddress[5], peerAddress[4], peerAddress[3],
          peerAddress[2], peerAddress[1], peerAddress[0]);
}

static void legoino_hci_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size)
{
    (void)channel;
    (void)size;
    if (packet_type != HCI_EVENT_PACKET) return;

    uint8_t event = hci_event_packet_get_type(packet);

    // Security Manager: accept just-works pairing requests.
    if (event == SM_EVENT_JUST_WORKS_REQUEST)
    {
        sm_just_works_confirm(sm_event_just_works_request_get_handle(packet));
        return;
    }

    switch (event)
    {
    case GAP_EVENT_ADVERTISING_REPORT:
        dispatchAdvertisingReport(packet);
        break;
    case HCI_EVENT_META_GAP:
    {
        uint8_t subevent = hci_event_gap_meta_get_subevent_code(packet);
        if (subevent == GAP_SUBEVENT_LE_CONNECTION_COMPLETE)
        {
            dispatchConnectionComplete(packet);
        }
        break;
    }
    case HCI_EVENT_DISCONNECTION_COMPLETE:
    {
        hci_con_handle_t handle = hci_event_disconnection_complete_get_connection_handle(packet);
        BleTransportBtstack *hub = findHubByConnectionHandle(handle);
        if (hub) hub->handleDisconnection(packet);
        break;
    }
    default:
        break;
    }
}

static void legoino_gatt_client_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size)
{
    (void)channel;
    (void)size;
    if (packet_type != HCI_EVENT_PACKET) return;

    uint8_t event = hci_event_packet_get_type(packet);
    hci_con_handle_t handle = HCI_CON_HANDLE_INVALID;

    switch (event)
    {
    case GATT_EVENT_SERVICE_QUERY_RESULT:
        handle = gatt_event_service_query_result_get_handle(packet);
        break;
    case GATT_EVENT_CHARACTERISTIC_QUERY_RESULT:
        handle = gatt_event_characteristic_query_result_get_handle(packet);
        break;
    case GATT_EVENT_QUERY_COMPLETE:
        handle = gatt_event_query_complete_get_handle(packet);
        break;
    case GATT_EVENT_NOTIFICATION:
        handle = gatt_event_notification_get_handle(packet);
        break;
    default:
        break;
    }

    BleTransportBtstack *hub = findHubByConnectionHandle(handle);
    if (hub) hub->handleGattClientPacket(packet);
}

// ---- BleTransportBtstack implementation ----------------------------------

bool BleTransportBtstack::parseRequestedAddress(const std::string &str, bd_addr_t out)
{
    // bd_addr_t is little endian (out[0] is the least significant byte) while
    // the user facing format is "aa:bb:cc:dd:ee:ff". sscanf_bd_addr() converts
    // between the two; a plain sscanf() would store the address reversed and the
    // address filter would never match.
    if (!sscanf_bd_addr(str.c_str(), out))
    {
        log_e("invalid hub address \"%s\" (expected aa:bb:cc:dd:ee:ff)", str.c_str());
        return false;
    }
    return true;
}

void BleTransportBtstack::begin(Lpf2Hub *hub, const std::string &requestedAddress, uint32_t scanDurationSec)
{
    _hub = hub;
    _scanDurationSec = scanDurationSec;
    _hasRequestedAddress = !requestedAddress.empty() && parseRequestedAddress(requestedAddress, _requestedAddress);
    for (int i = 0; i < LEGOINO_BTSTACK_WRITE_SLOTS; i++) _pendingWrites[i].transport = this;

    // Advertising reports and connection completes are broadcast by BTstack and
    // carry no transport id, so the transport has to be reachable from the
    // packet handlers from the very beginning of the scan - not only once a
    // connection exists.
    if (!registerTransport(this))
    {
        log_e("no free hub slot - no more connections available (LEGOINO_MAX_HUBS=%d)", LEGOINO_MAX_HUBS);
        return;
    }

    // Set state synchronously so isConnecting() reports true right away.
    // The actual scan start (gap_start_scan) is queued on the BTstack main
    // thread and fires when the run loop is pumped; we block below until the
    // scan completes, mirroring NimBLE's blocking _pScan->start().
    _state = STATE_SCANNING;
    if (_hub)
    {
        _hub->_isConnected = false;
        _hub->_isConnecting = true;
        _hub->_hubType = HubType::UNKNOWNHUB;
    }

    if (!_beginQueued)
    {
        _beginQueued = true;
        _beginCallbackRegistration.context = this;
        _beginCallbackRegistration.callback = &BleTransportBtstack::beginOnMainThread;
        btstack_run_loop_execute_on_main_thread(&_beginCallbackRegistration);
    }

    // On NimBLE, _pScan->start() blocks until the scan completes. Mirror that
    // here so isConnecting() reflects the real scan outcome right after
    // init() returns. The BTstack run loop is pumped by the sketch on another
    // task (BP32.update() in loop()) while we wait here.
    int scanTimeout = _scanDurationSec * 1000;
    int elapsed = 0;
    while (_state == STATE_SCANNING && elapsed < scanTimeout)
    {
        elapsed += 100;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

void BleTransportBtstack::beginOnMainThread(void *context)
{
    ((BleTransportBtstack *)context)->doBeginOnMainThread();
}

void BleTransportBtstack::doBeginOnMainThread()
{
    _beginQueued = false;

    if (_connectionHandle != HCI_CON_HANDLE_INVALID)
    {
        gatt_client_stop_listening_for_characteristic_value_updates(&_notificationListener);
        gap_disconnect(_connectionHandle);
        _connectionHandle = HCI_CON_HANDLE_INVALID;
    }

    if (!s_stackInitialized)
    {
        // Register event handlers once per process. Under Bluepad32 the stack
        // is already initialized and powered on, so only our handlers are added.
        s_hciEventCallbackRegistration.callback = &legoino_hci_packet_handler;
        hci_add_event_handler(&s_hciEventCallbackRegistration);

        s_smEventCallbackRegistration.callback = &legoino_hci_packet_handler;
        sm_add_event_handler(&s_smEventCallbackRegistration);

#if !defined(LEGOINO_BLE_BLUEPAD32)
        l2cap_init();
        sm_init();
        sm_set_io_capabilities(IO_CAPABILITY_NO_INPUT_NO_OUTPUT);
        gatt_client_init();
        hci_power_control(HCI_POWER_ON);
#endif
        s_stackInitialized = true;
    }

    _state = STATE_SCANNING;
    _haveService = false;
    _haveCharacteristic = false;
    if (_hub)
    {
        _hub->_isConnected = false;
        // The scan is now in progress, so report "connecting" immediately.
        // On NimBLE, begin() blocks until the scan completes, so the sketch
        // sees isConnecting() == true right after init(). Mirror that here so
        // the same sketch code works on both backends.
        _hub->_isConnecting = true;
        _hub->_hubType = HubType::UNKNOWNHUB;
    }

    // Active scan so scan responses (local name) are also received.
    gap_set_scan_parameters(1, 0x0030, 0x0030);
    gap_start_scan();
    log_d("LE scan started");

    btstack_run_loop_remove_timer(&_scanTimer);
    btstack_run_loop_set_timer_context(&_scanTimer, this);
    btstack_run_loop_set_timer_handler(&_scanTimer, &BleTransportBtstack::scanTimeout);
    btstack_run_loop_set_timer(&_scanTimer, _scanDurationSec * 1000);
    btstack_run_loop_add_timer(&_scanTimer);
}

void BleTransportBtstack::scanTimeout(btstack_timer_source_t *ts)
{
    ((BleTransportBtstack *)btstack_run_loop_get_timer_context(ts))->doScanTimeout();
}

void BleTransportBtstack::doScanTimeout()
{
    if (_state == STATE_SCANNING)
    {
        stopScanIfNobodyElseScans();
        _state = STATE_IDLE;
        // Scan completed without finding a hub — the connection attempt failed.
        if (_hub) _hub->_isConnecting = false;
        log_d("scan timeout, no hub found");
    }
    else if (_state == STATE_HUB_FOUND)
    {
        // The hub is known but its scan response (local name) did not arrive
        // within the scan duration. Nothing else is expected from the scan.
        stopScanIfNobodyElseScans();
        btstack_run_loop_remove_timer(&_scanTimer);
    }
}

void BleTransportBtstack::settleTimerCallback(btstack_timer_source_t *ts)
{
    ((BleTransportBtstack *)btstack_run_loop_get_timer_context(ts))->doSettleTimer();
}

void BleTransportBtstack::doSettleTimer()
{
    if (_state != STATE_W4_CONNECTION_SETTLE) return;

    _state = STATE_READY;
    if (_hub)
    {
        _hub->_isConnected = true;
        _hub->_isConnecting = false;
    }

    // The ATT MTU is only valid after the first GATT query has completed
    // (auto-negotiated before service discovery), and the connection
    // interval has been settled by the controller at this point.
    uint16_t mtu = 0;
    gatt_client_get_mtu(_connectionHandle, &mtu);
    // gap_le_connection_interval() returns the negotiated interval in
    // units of 1.25 ms; convert it to milliseconds for the log.
    uint16_t connInterval = gap_le_connection_interval(_connectionHandle);
    uint16_t connIntervalMs = (uint16_t)(((uint32_t)connInterval * 5u) / 4u);
    uint16_t connIntervalMsFraction = (uint16_t)((((uint32_t)connInterval * 5u) % 4u) * 25u);
    log_i("LEGO hub ready (handle 0x%04x): ATT MTU=%u, conn interval=%u.%02u ms",
          _connectionHandle, mtu, connIntervalMs, connIntervalMsFraction);
}

// gap_start_scan()/gap_stop_scan() control the one and only LE scanner of the
// controller. Only stop scanning when no other transport is still looking for
// a hub, otherwise the scan of a second hub would be cancelled.
void BleTransportBtstack::stopScanIfNobodyElseScans()
{
    BleTransportBtstack *transports[LEGOINO_MAX_HUBS];
    int count = snapshotTransports(transports);
    for (int i = 0; i < count; i++)
    {
        if (transports[i] != this && transports[i]->state() == STATE_SCANNING)
        {
            return;
        }
    }
    log_d("stopping LE scan");
    gap_stop_scan();
}

bool BleTransportBtstack::connect() {
    return connect(5000); // backward compatibility with NimBLE stack, connect() was a blocking call
}

bool BleTransportBtstack::connect(int timeoutMillis)
{
    if (_state == STATE_READY ||
        _state == STATE_W4_CONNECTION ||
        _state == STATE_W4_SERVICE_RESULT ||
        _state == STATE_W4_CHARACTERISTIC_RESULT ||
        _state == STATE_W4_ENABLE_NOTIFICATIONS ||
        _state == STATE_W4_CONNECTION_SETTLE)
    {
        return true;
    }
    // On both backends begin() now blocks inside the scan, so by the time
    // connect() is called the hub has normally already been found. The scan
    // phase block below is only a safety net for the rare case where begin()'s
    // local timeout expires a moment before the BTstack scan timer fires and
    // the state is still STATE_SCANNING. The scan phase timeout is the scan
    // duration itself; `timeoutMillis` applies only to the BLE connection
    // establishment that follows.
    if (_state == STATE_SCANNING)
    {
        int scanTimeout = _scanDurationSec * 1000;
        int elapsed = 0;
        while (_state == STATE_SCANNING && elapsed < scanTimeout)
        {
            elapsed += 100;
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        if (_state != STATE_HUB_FOUND) return false;
    }

    if (_state != STATE_HUB_FOUND) return false;
    if (_connectQueued) return true;

    _connectQueued = true;
    _connectCallbackRegistration.context = this;
    _connectCallbackRegistration.callback = &BleTransportBtstack::connectOnMainThread;
    btstack_run_loop_execute_on_main_thread(&_connectCallbackRegistration);

    if (timeoutMillis > 0) {

        int timeout = 0;

        while (!isConnected() && timeout < timeoutMillis) {
            timeout += 100;
            vTaskDelay(pdMS_TO_TICKS(100));
        }

        return isConnected();
    }

    return true;
}

void BleTransportBtstack::connectOnMainThread(void *context)
{
    BleTransportBtstack *hub = (BleTransportBtstack *)context;
    hub->_connectQueued = false;
    if (hub->_state != STATE_HUB_FOUND) return;

    hub->_state = STATE_W4_CONNECTION;
    btstack_run_loop_remove_timer(&hub->_scanTimer);
    hub->stopScanIfNobodyElseScans();

    // Apply the user's requested connection interval BEFORE gap_connect() so
    // the LE_CREATE_CONNECTION command carries the desired parameters.
    // This is the pre-connection approach: the ESP32 central pushes the
    // interval during establishment, unlike the post-connection L2CAP
    // connection-parameter-update-request which LEGO hubs typically ignore.
    if (hub->_connParamUpdateMinInterval > 0 && hub->_connParamUpdateMaxInterval > 0)
    {
        log_i("applying connection parameters before connect: interval [%d, %d] * 1.25 ms",
              hub->_connParamUpdateMinInterval, hub->_connParamUpdateMaxInterval);
        // The first two arguments (conn_scan_interval / conn_scan_window) are
        // the scan used during connection initiation, not the LE scan for
        // discovery. Use BTstack defaults: 60 ms / 30 ms (0.625 ms units).
        // The last two arguments (min/max_ce_length) use BTstack defaults
        // of 10 ms / 30 ms (0.625 ms units).
        gap_set_connection_parameters(
            0x0060,  // conn_scan_interval    60 ms  (in 0.625 ms)
            0x0030,  // conn_scan_window      30 ms  (in 0.625 ms)
            hub->_connParamUpdateMinInterval,  // conn_interval_min (1.25 ms)
            hub->_connParamUpdateMaxInterval,  // conn_interval_max (1.25 ms)
            0,       // latency              0     (no slave latency)
            100,     // supervision_timeout  1000 ms (in 10 ms)
            0x0010,  // min_ce_length        10 ms  (in 0.625 ms)
            0x0030); // max_ce_length        30 ms  (in 0.625 ms)
    }

    gap_connect(hub->_peerAddress, hub->_peerAddressType);
}

void BleTransportBtstack::handleAdvertisingReport(uint8_t *packet)
{
    bd_addr_t address;
    bd_addr_type_t addressType = (bd_addr_type_t)gap_event_advertising_report_get_address_type(packet);
    gap_event_advertising_report_get_address(packet, address);

    uint8_t dataLength = gap_event_advertising_report_get_data_length(packet);
    const uint8_t *data = gap_event_advertising_report_get_data(packet);

    bool uuidMatched = false;
    uint8_t hubTypeId = 0;
    bool haveManufacturerData = false;
    char localName[32] = {0};
    // Bitmask of AD types seen (for diagnostic logging).
    uint32_t adTypeMask = 0;

    ad_context_t context;
    ad_iterator_init(&context, dataLength, data);
    while (ad_iterator_has_more(&context))
    {
        uint8_t type = ad_iterator_get_data_type(&context);
        uint8_t len = ad_iterator_get_data_len(&context);
        const uint8_t *value = ad_iterator_get_data(&context);
        if (type < 32) adTypeMask |= (1UL << type);

        switch (type)
        {
        case 0x02:  // incomplete list of 16-bit service UUIDs
        case 0x03:  // complete list of 16-bit service UUIDs
            for (uint8_t i = 0; (i + 2) <= len; i += 2)
            {
                // 16-bit UUIDs are stored little-endian in AD data.
                if (value[i] == (LPF2_SERVICE_UUID16 & 0xFF) &&
                    value[i + 1] == ((LPF2_SERVICE_UUID16 >> 8) & 0xFF))
                    uuidMatched = true;
            }
            break;
        case 0x06:  // incomplete list of 128-bit service UUIDs
        case 0x07:  // complete list of 128-bit service UUIDs
            for (uint8_t i = 0; (i + 16) <= len; i += 16)
            {
                if (memcmp(&value[i], LPF2_SERVICE_UUID, 16) == 0) uuidMatched = true;
            }
            break;
        case 0x14:  // service data - 16-bit UUID
            if (len >= 2 &&
                value[0] == (LPF2_SERVICE_UUID16 & 0xFF) &&
                value[1] == ((LPF2_SERVICE_UUID16 >> 8) & 0xFF))
                uuidMatched = true;
            break;
        case 0x16:  // service data - 128-bit UUID
            if (len >= 16 && memcmp(value, LPF2_SERVICE_UUID, 16) == 0) uuidMatched = true;
            break;
        case 0xFF:  // manufacturer specific data
            if (len >= 4 && value[0] == (LEGO_COMPANY_ID & 0xFF) && value[1] == ((LEGO_COMPANY_ID >> 8) & 0xFF))
            {
                haveManufacturerData = true;
                hubTypeId = value[3];
            }
            break;
        case 0x08:  // shortened local name
        case 0x09:  // complete local name
            if (len < sizeof(localName))
            {
                memcpy(localName, value, len);
                localName[len] = 0;
            }
            break;
        default:
            break;
        }
        ad_iterator_next(&context);
    }

    // ---- diagnostic: track advertising reports to debug scan issues ----
    static uint32_t adReportCount = 0;
    adReportCount++;

    if (haveManufacturerData || uuidMatched) {
        log_d("ad #%u LEGO: %02x:%02x:%02x:%02x:%02x:%02x, uuid=%d, mfg=%d, hubId=0x%02x, name=\"%s\", state=%d, adTypes=0x%08x",
              adReportCount,
              address[5], address[4], address[3], address[2], address[1], address[0],
              uuidMatched, haveManufacturerData, hubTypeId,
              localName[0] ? localName : "(none)",
              _state,
              (unsigned int)adTypeMask);
    } else if ((adReportCount % 100) == 0) {
        log_v("ad #%u heartbeat (non-LEGO): last=%02x:%02x:%02x:%02x:%02x:%02x, state=%d",
              adReportCount,
              address[5], address[4], address[3], address[2], address[1], address[0],
              _state);
    }
    // ---- end diagnostic ----

    // optional address filter
    if (_hasRequestedAddress && memcmp(address, _requestedAddress, 6) != 0)
    {
        return;
    }

    // A hub may advertise the LPF2 service UUID, the LEGO manufacturer data,
    // or both. Accept either as a valid LEGO hub identification.
    if (!uuidMatched && !haveManufacturerData)
    {
        // BTstack does not merge scan responses into the advertisement. A scan
        // response which only carries the local name completes the hub that has
        // already been found.
        if (localName[0] != 0 && _state == STATE_HUB_FOUND &&
            memcmp(address, _peerAddress, 6) == 0 && _hub)
        {
            _hub->_hubName = std::string(localName);
            log_d("hub name: %s", localName);
            btstack_run_loop_remove_timer(&_scanTimer);
            stopScanIfNobodyElseScans();
        }
        return;
    }

    // Duplicate advertisement or scan response for a hub that is already found,
    // connecting or connected.
    if (_state != STATE_SCANNING)
    {
        return;
    }

    memcpy(_peerAddress, address, 6);
    _peerAddressType = addressType;

    if (_hub)
    {
        if (localName[0] != 0) _hub->_hubName = std::string(localName);
        _hub->_isConnecting = true;
        _hub->_isConnected = false;

        if (haveManufacturerData)
        {
            switch (hubTypeId)
            {
            case DUPLO_TRAIN_HUB_ID:  _hub->_hubType = HubType::DUPLO_TRAIN_HUB;  break;
            case BOOST_MOVE_HUB_ID:   _hub->_hubType = HubType::BOOST_MOVE_HUB;   break;
            case POWERED_UP_HUB_ID:   _hub->_hubType = HubType::POWERED_UP_HUB;   break;
            case POWERED_UP_REMOTE_ID: _hub->_hubType = HubType::POWERED_UP_REMOTE; break;
            case CONTROL_PLUS_HUB_ID: _hub->_hubType = HubType::CONTROL_PLUS_HUB; break;
            case MARIO_HUB_ID:        _hub->_hubType = HubType::MARIO_HUB;        break;
            default:                  _hub->_hubType = HubType::UNKNOWNHUB;       break;
            }
        }
    }

    _state = STATE_HUB_FOUND;
    log_d("found hub %s", getHubAddress().c_str());

    // Keep scanning until the scan response with the local name arrived (or
    // connect() stops the scan / the scan timer expires) so that getHubName()
    // works on the BTstack backend as well.
    if (localName[0] != 0)
    {
        btstack_run_loop_remove_timer(&_scanTimer);
        stopScanIfNobodyElseScans();
    }
}

void BleTransportBtstack::handleConnectionComplete(uint8_t *packet)
{
    uint8_t status = gap_subevent_le_connection_complete_get_status(packet);
    if (status != ERROR_CODE_SUCCESS)
    {
        log_e("connection failed: 0x%02x", status);
        _state = STATE_HUB_FOUND;
        if (_hub)
        {
            _hub->_isConnecting = false;
            _hub->_isConnected = false;
        }
        return;
    }

    _connectionHandle = gap_subevent_le_connection_complete_get_connection_handle(packet);
    gap_subevent_le_connection_complete_get_peer_address(packet, _peerAddress);
    _peerAddressType = (bd_addr_type_t)gap_subevent_le_connection_complete_get_peer_address_type(packet);

    _state = STATE_W4_SERVICE_RESULT;
    gatt_client_discover_primary_services_by_uuid128(
        &legoino_gatt_client_packet_handler, _connectionHandle, LPF2_SERVICE_UUID);
}


void BleTransportBtstack::handleDisconnection(uint8_t *packet)
{
    (void)packet;
    // The listener refers to this connection, it must not be left registered.
    gatt_client_stop_listening_for_characteristic_value_updates(&_notificationListener);
    btstack_run_loop_remove_timer(&_settleTimer);
    _connectionHandle = HCI_CON_HANDLE_INVALID;
    _haveService = false;
    _haveCharacteristic = false;
    if (_hub)
    {
        _hub->_isConnected = false;
        _hub->_isConnecting = false;
    }
    // A disconnect that was triggered by a re-entrant begin() must not cancel
    // the scan which has just been started.
    if (_state != STATE_SCANNING)
    {
        _state = STATE_IDLE;
    }
    log_d("hub disconnected");
}

// Central failure handling for the attach sequence. Without this the transport
// stays in a W4_* state forever while Lpf2Hub::connectHub() already returned
// true, i.e. the sketch waits for a connection that will never happen.
void BleTransportBtstack::failConnection(const char *reason, uint8_t status)
{
    log_e("%s (att status 0x%02x), connection aborted", reason, status);
    _haveService = false;
    _haveCharacteristic = false;
    if (_connectionHandle != HCI_CON_HANDLE_INVALID)
    {
        gatt_client_stop_listening_for_characteristic_value_updates(&_notificationListener);
        btstack_run_loop_remove_timer(&_settleTimer);
        gap_disconnect(_connectionHandle);
        _connectionHandle = HCI_CON_HANDLE_INVALID;
    }
    _state = STATE_IDLE;
    if (_hub)
    {
        _hub->_isConnected = false;
        _hub->_isConnecting = false;
    }
}

void BleTransportBtstack::handleGattClientPacket(uint8_t *packet)
{
    uint8_t event = hci_event_packet_get_type(packet);
    switch (event)
    {
    case GATT_EVENT_SERVICE_QUERY_RESULT:
        gatt_event_service_query_result_get_service(packet, &_service);
        _haveService = true;
        break;
    case GATT_EVENT_CHARACTERISTIC_QUERY_RESULT:
        gatt_event_characteristic_query_result_get_characteristic(packet, &_characteristic);
        _haveCharacteristic = true;
        break;
    case GATT_EVENT_QUERY_COMPLETE:
        handleQueryComplete(packet, gatt_event_query_complete_get_att_status(packet));
        break;
    case GATT_EVENT_NOTIFICATION:
    {
        uint16_t length = gatt_event_notification_get_value_length(packet);
        const uint8_t *value = gatt_event_notification_get_value(packet);
        if (_hub && value && length >= 3)
        {
            _hub->handleNotification(value, length);
        }
        break;
    }
    default:
        break;
    }
}

void BleTransportBtstack::handleQueryComplete(uint8_t *packet, uint8_t status)
{
    (void)packet;
    switch (_state)
    {
    case STATE_W4_SERVICE_RESULT:
        if (status == ATT_ERROR_SUCCESS && _haveService)
        {
            _state = STATE_W4_CHARACTERISTIC_RESULT;
            gatt_client_discover_characteristics_for_service_by_uuid128(
                &legoino_gatt_client_packet_handler, _connectionHandle, &_service, LPF2_CHARACTERISTIC_UUID);
        }
        else
        {
            failConnection("primary service discovery failed", status);
        }
        break;

    case STATE_W4_CHARACTERISTIC_RESULT:
        if (status == ATT_ERROR_SUCCESS && _haveCharacteristic)
        {
            gatt_client_listen_for_characteristic_value_updates(
                &_notificationListener, &legoino_gatt_client_packet_handler, _connectionHandle, &_characteristic);
            _state = STATE_W4_ENABLE_NOTIFICATIONS;
            gatt_client_write_client_characteristic_configuration(
                &legoino_gatt_client_packet_handler, _connectionHandle, &_characteristic,
                GATT_CLIENT_CHARACTERISTICS_CONFIGURATION_NOTIFICATION);
        }
        else
        {
            failConnection("characteristic discovery failed", status);
        }
        break;

    case STATE_W4_ENABLE_NOTIFICATIONS:
        if (status == ATT_ERROR_SUCCESS)
        {
            // Notifications are enabled, but the hub needs a short time to push
            // its initial notifications (HUB_ATTACHED_IO for every port). Only
            // report the hub as connected after those have been delivered and
            // processed, otherwise getPortForDeviceType() still returns 255 and
            // the first setLedColor() would target a non-existent port.
            _state = STATE_W4_CONNECTION_SETTLE;
            log_i("notifications enabled, waiting %u ms for initial hub data",
                  LEGOINO_BTSTACK_CONNECT_SETTLE_MS);
            btstack_run_loop_remove_timer(&_settleTimer);
            btstack_run_loop_set_timer_context(&_settleTimer, this);
            btstack_run_loop_set_timer_handler(&_settleTimer, &BleTransportBtstack::settleTimerCallback);
            btstack_run_loop_set_timer(&_settleTimer, LEGOINO_BTSTACK_CONNECT_SETTLE_MS);
            btstack_run_loop_add_timer(&_settleTimer);
        }
        else
        {
            failConnection("enabling notifications failed", status);
        }
        break;

    default:
        break;
    }
}

void BleTransportBtstack::writeCharacteristic(const uint8_t *data, uint16_t length)
{
    if (length == 0 || length > (uint16_t)sizeof(_pendingWrites[0].data))
    {
        log_e("invalid write length %d", length);
        return;
    }
    if (_writeMutex == nullptr) return;

    int slot = -1;
    if (xSemaphoreTake(_writeMutex, portMAX_DELAY) == pdTRUE)
    {
        for (int i = 0; i < (int)(sizeof(_pendingWrites) / sizeof(_pendingWrites[0])); i++)
        {
            if (!_pendingWrites[i].inUse)
            {
                slot = i;
                break;
            }
        }
        if (slot >= 0)
        {
            memcpy(_pendingWrites[slot].data, data, length);
            _pendingWrites[slot].length = length;
            _pendingWrites[slot].inUse = true;
        }
        xSemaphoreGive(_writeMutex);
    }

    if (slot < 0)
    {
        log_w("write queue full, dropping command");
        return;
    }

    PendingWrite &w = _pendingWrites[slot];
    w.registration.context = &w;
    w.registration.callback = &BleTransportBtstack::writeOnMainThread;
    btstack_run_loop_execute_on_main_thread(&w.registration);
}

void BleTransportBtstack::writeOnMainThread(void *context)
{
    PendingWrite *w = (PendingWrite *)context;
    BleTransportBtstack *hub = w->transport;
    if (hub == nullptr || hub->_writeMutex == nullptr)
    {
        // The transport was destroyed while the write was queued.
        return;
    }

    if ((hub->_state == STATE_READY || hub->_state == STATE_W4_CONNECTION_SETTLE) &&
        hub->_connectionHandle != HCI_CON_HANDLE_INVALID)
    {
        uint16_t mtu = 23;  // ATT default payload before MTU negotiation
        gatt_client_get_mtu(hub->_connectionHandle, &mtu);
        if (mtu >= 3 && w->length <= (uint16_t)(mtu - 3))
        {
            gatt_client_write_value_of_characteristic_without_response(
                hub->_connectionHandle, hub->_characteristic.value_handle, w->length, w->data);
        }
        else
        {
            // A write without response can never carry more than MTU-3 bytes; the
            // controller would silently drop it. Happens if the hub did not
            // negotiate a larger MTU (23 -> 20 byte payload).
            log_e("command of %d bytes exceeds the MTU payload of %d bytes", w->length, mtu - 3);
        }
    }

    xSemaphoreTake(hub->_writeMutex, portMAX_DELAY);
    w->inUse = false;
    xSemaphoreGive(hub->_writeMutex);
}

void BleTransportBtstack::requestConnectionParameterUpdate(int minInterval, int maxInterval)
{
    // Always store the parameters — they will be applied at connection time
    // (gap_set_connection_parameters before gap_connect) or via a live update
    // if the hub is already connected.
    _connParamUpdateMinInterval = (uint16_t)minInterval;
    _connParamUpdateMaxInterval = (uint16_t)maxInterval;

    if (_connectionHandle != HCI_CON_HANDLE_INVALID && !_connParamUpdateQueued)
    {
        _connParamUpdateQueued = true;
        _connParamUpdateRegistration.context = this;
        _connParamUpdateRegistration.callback = &BleTransportBtstack::connParamUpdateOnMainThread;
        btstack_run_loop_execute_on_main_thread(&_connParamUpdateRegistration);
    }
}

void BleTransportBtstack::connParamUpdateOnMainThread(void *context)
{
    BleTransportBtstack *hub = (BleTransportBtstack *)context;
    hub->_connParamUpdateQueued = false;
    if (hub->_connectionHandle != HCI_CON_HANDLE_INVALID)
    {
        log_i("requesting connection parameter update: interval [%d, %d] * 1.25 ms",
              hub->_connParamUpdateMinInterval, hub->_connParamUpdateMaxInterval);
        int err = gap_request_connection_parameter_update(
            hub->_connectionHandle,
            hub->_connParamUpdateMinInterval,
            hub->_connParamUpdateMaxInterval,
            0,     // latency - platform default (no slave latency)
            100);  // supervision timeout - platform default (100 x 10 ms = 1 s)
        if (err != ERROR_CODE_SUCCESS)
        {
            log_w("connection parameter update request failed (0x%02x)", err);
        }

        // The request is asynchronous and BTstack does not emit a completion
        // event for the negotiated result in this version, so the values below
        // are the current (pre-update) ones. The new interval is observable
        // later via getConnectionInterval()/gap_le_connection_interval().
        uint16_t connInterval = gap_le_connection_interval(hub->_connectionHandle);
        uint16_t connIntervalMs = (uint16_t)(((uint32_t)connInterval * 5u) / 4u);
        uint16_t connIntervalMsFraction = (uint16_t)((((uint32_t)connInterval * 5u) % 4u) * 25u);
        uint16_t mtu = 0;
        gatt_client_get_mtu(hub->_connectionHandle, &mtu);
        log_i("current (pre-update) connection interval: %u * 1.25 ms (%u.%02u ms), MTU: %u",
              connInterval, connIntervalMs, connIntervalMsFraction, mtu);
    }
}

void BleTransportBtstack::disconnect()
{
    if (_connectionHandle == HCI_CON_HANDLE_INVALID || _disconnectQueued)
    {
        if (_connectionHandle == HCI_CON_HANDLE_INVALID)
            log_d("cannot disconnect: not connected");
        return;
    }
    _disconnectQueued = true;
    _disconnectRegistration.context = this;
    _disconnectRegistration.callback = &BleTransportBtstack::disconnectOnMainThread;
    btstack_run_loop_execute_on_main_thread(&_disconnectRegistration);
}

void BleTransportBtstack::disconnectOnMainThread(void *context)
{
    BleTransportBtstack *hub = (BleTransportBtstack *)context;
    hub->_disconnectQueued = false;
    if (hub->_connectionHandle == HCI_CON_HANDLE_INVALID) return;

    // Stop the notification listener before tearing down the connection — it
    // refers to this specific connection handle.
    gatt_client_stop_listening_for_characteristic_value_updates(&hub->_notificationListener);
    btstack_run_loop_remove_timer(&hub->_settleTimer);
    gap_disconnect(hub->_connectionHandle);
    hub->_connectionHandle = HCI_CON_HANDLE_INVALID;
    hub->_haveService = false;
    hub->_haveCharacteristic = false;
    hub->_state = BleTransportBtstack::STATE_IDLE;
    if (hub->_hub)
    {
        hub->_hub->_isConnected = false;
        hub->_hub->_isConnecting = false;
    }
    log_d("disconnect requested");
}

int BleTransportBtstack::getMTU()
{
    if (_connectionHandle == HCI_CON_HANDLE_INVALID) return 23;
    uint16_t mtu = 23;
    gatt_client_get_mtu(_connectionHandle, &mtu);
    return (int)mtu;
}

int BleTransportBtstack::getConnectionInterval()
{
    if (_connectionHandle == HCI_CON_HANDLE_INVALID) return 0;
    return (int)gap_le_connection_interval(_connectionHandle);
}

LegoHubAddress BleTransportBtstack::getHubAddress()
{
    // bd_addr_t is stored little endian, the user facing format is big endian
    // like in the NimBLE backend ("aa:bb:cc:dd:ee:ff").
    char buffer[18];
    snprintf(buffer, sizeof(buffer), "%02x:%02x:%02x:%02x:%02x:%02x",
             _peerAddress[5], _peerAddress[4], _peerAddress[3],
             _peerAddress[2], _peerAddress[1], _peerAddress[0]);
    return std::string(buffer);
}

BleTransportBtstack::~BleTransportBtstack()
{
    // Stop being a dispatch target first: no new event can be routed to a
    // transport that is about to go away.
    unregisterTransport(this);

    // Pending writes may still be linked into the run loop. Clearing the back
    // pointer turns them into no-ops if they are executed after this point.
    for (int i = 0; i < LEGOINO_BTSTACK_WRITE_SLOTS; i++)
    {
        _pendingWrites[i].transport = nullptr;
    }

    // The listener and the scan timer belong to this instance and must not be
    // left armed. Note: a transport should be destroyed from the sketch task
    // while it is not connected (e.g. after Lpf2Hub::shutDownHub()); the calls
    // below are plain list removals and are not meant to race with a running
    // BTstack callback of this transport.
    gatt_client_stop_listening_for_characteristic_value_updates(&_notificationListener);
    btstack_run_loop_remove_timer(&_scanTimer);
    btstack_run_loop_remove_timer(&_settleTimer);

    if (_writeMutex != nullptr)
    {
        vSemaphoreDelete(_writeMutex);
        _writeMutex = nullptr;
    }
}

#endif // ESP32 && LEGOINO_BLE_BTSTACK
