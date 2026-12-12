/*
 * BleTransportBtstack.h - BTstack/Bluepad32 transport for the LEGO BLE backend.
 *
 * Guarded by LEGOINO_BLE_BTSTACK so it can be included unconditionally by
 * Lpf2Hub.cpp; the whole backend compiles to nothing when NimBLE is selected.
 */

#ifndef BleTransportBtstack_h
#define BleTransportBtstack_h

#include "BleDetect.h"

#if defined(ESP32) && defined(LEGOINO_BLE_BTSTACK)

#include "BleTransport.h"

#include <btstack.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

// Largest LPF2 message (the length byte is 7 bit wide -> 127) plus the two byte
// common header that Lpf2Hub::WriteValue prepends.
#ifndef LEGOINO_BTSTACK_WRITE_BUFFER_SIZE
#define LEGOINO_BTSTACK_WRITE_BUFFER_SIZE 130
#endif

// Number of commands that may be queued for the BTstack main thread.
#ifndef LEGOINO_BTSTACK_WRITE_SLOTS
#define LEGOINO_BTSTACK_WRITE_SLOTS 8
#endif

// How long to keep processing the hub's initial notifications (port
// attachments, etc.) after the CCCD write before declaring the connection
// ready. Without this, isConnected() can return true before the port mapping
// is known and the first setLedColor() would target port 255.
#ifndef LEGOINO_BTSTACK_CONNECT_SETTLE_MS
#define LEGOINO_BTSTACK_CONNECT_SETTLE_MS 500
#endif

class Lpf2Hub;

// BTstack BLE transport (central role) for the LEGO Wireless Protocol.
//
// The complete GAP/GATT state machine lives in BleTransportBtstack.cpp so
// that Lpf2Hub only talks to the transport-agnostic BleTransport interface.
// BTstack runs on its own main thread (Bluepad32 drives it through
// BP32.update()); every BTstack API call is therefore marshaled with
// btstack_run_loop_execute_on_main_thread().
class BleTransportBtstack : public BleTransport
{
public:
    enum State : uint8_t
    {
        STATE_IDLE = 0,
        STATE_SCANNING,
        STATE_HUB_FOUND,                 // advertisement matched; waiting for connectHub()
        STATE_W4_CONNECTION,             // gap_connect() issued
        STATE_W4_SERVICE_RESULT,         // primary service discovery in flight
        STATE_W4_CHARACTERISTIC_RESULT,  // characteristic discovery in flight
        STATE_W4_ENABLE_NOTIFICATIONS,   // CCCD write in flight
        STATE_W4_CONNECTION_SETTLE,      // waiting for the hub's initial notifications
        STATE_READY
    };

    BleTransportBtstack() : _writeMutex(xSemaphoreCreateMutex()) {}

    // Stops this instance from being a dispatch target and releases the
    // BTstack objects that belong to it. Handled hubs are typically static in a
    // sketch; if a transport is destroyed it must not be connected anymore (see
    // the note in the destructor implementation).
    ~BleTransportBtstack() override;

    void begin(Lpf2Hub *hub, const std::string &requestedAddress, uint32_t scanDurationSec) override;
    bool connect() override;
    bool connect(int timeoutMillis);
    bool isConnected() override;
    bool isConnecting() override;
    bool isScanning() override;
    void writeCharacteristic(const uint8_t *data, uint16_t length) override;
    void disconnect() override;
    void requestConnectionParameterUpdate(int minInterval, int maxInterval) override;
    int getMTU() override;
    int getConnectionInterval() override;
    LegoHubAddress getHubAddress() override;

    // Accessors used by the static BTstack packet handlers.
    uint8_t state() const { return (uint8_t)_state; }
    hci_con_handle_t connectionHandle() const { return _connectionHandle; }
    const uint8_t *peerAddress() const { return _peerAddress; }

    // Event handlers invoked on the BTstack main thread from the static handlers.
    void handleAdvertisingReport(uint8_t *packet);
    void handleConnectionComplete(uint8_t *packet);
    void handleDisconnection(uint8_t *packet);
    void handleGattClientPacket(uint8_t *packet);

private:
    static void beginOnMainThread(void *context);
    static void connectOnMainThread(void *context);
    static void writeOnMainThread(void *context);
    static void scanTimeout(btstack_timer_source_t *ts);
    static void settleTimerCallback(btstack_timer_source_t *ts);
    static void connParamUpdateOnMainThread(void *context);
    static void disconnectOnMainThread(void *context);

    void doBeginOnMainThread();
    void doScanTimeout();
    void doSettleTimer();
    void stopScanIfNobodyElseScans();
    void failConnection(const char *reason, uint8_t status);
    void handleQueryComplete(uint8_t *packet, uint8_t status);
    static bool parseRequestedAddress(const std::string &str, bd_addr_t out);

    Lpf2Hub *_hub = nullptr;
    State _state = STATE_IDLE;

    hci_con_handle_t _connectionHandle = HCI_CON_HANDLE_INVALID;
    bd_addr_t _peerAddress = {0};
    bd_addr_type_t _peerAddressType = BD_ADDR_TYPE_LE_PUBLIC;

    bd_addr_t _requestedAddress = {0};
    bool _hasRequestedAddress = false;

    uint32_t _scanDurationSec = 10;

    gatt_client_service_t _service = {0};
    gatt_client_characteristic_t _characteristic = {0};
    gatt_client_notification_t _notificationListener = {0}; // must outlive the connection
    bool _haveService = false;
    bool _haveCharacteristic = false;

    btstack_context_callback_registration_t _beginCallbackRegistration = {0};
    btstack_context_callback_registration_t _connectCallbackRegistration = {0};
    btstack_timer_source_t _scanTimer = {0};
    btstack_timer_source_t _settleTimer = {0};

    // btstack_run_loop_execute_on_main_thread() links the registration struct
    // into a list without checking whether it is already queued. Queueing the
    // same struct twice would make the list self-referential, so a pending
    // begin()/connect() has to be detected and skipped.
    bool _beginQueued = false;
    bool _connectQueued = false;
    bool _connParamUpdateQueued = false;
    uint16_t _connParamUpdateMinInterval = 0;
    uint16_t _connParamUpdateMaxInterval = 0;

    btstack_context_callback_registration_t _connParamUpdateRegistration = {0};

    // Disconnect queuing (mirrors the same pattern as _beginQueued / _connectQueued).
    bool _disconnectQueued = false;
    btstack_context_callback_registration_t _disconnectRegistration = {0};

    struct PendingWrite
    {
        btstack_context_callback_registration_t registration = {0};
        BleTransportBtstack *transport = nullptr;
        uint8_t data[LEGOINO_BTSTACK_WRITE_BUFFER_SIZE];
        uint16_t length = 0;
        bool inUse = false;
    };
    PendingWrite _pendingWrites[LEGOINO_BTSTACK_WRITE_SLOTS];
    SemaphoreHandle_t _writeMutex;
};

#endif // ESP32 && LEGOINO_BLE_BTSTACK

#endif // BleTransportBtstack_h