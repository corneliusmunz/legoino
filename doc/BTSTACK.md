# Legoino BTstack backend

Legoino supports two Bluetooth Low Energy backends on the ESP32. The correct
one is picked automatically at compile time based on which Bluetooth libraries
are present in your sketch workspace (see `src/BleTransport.h`):

| Present library | Backend |
| --- | --- |
| `<Bluepad32.h>` or `<btstack.h>` | **BTstack** (Bluepad32 / standalone BTstack host) |
| `<NimBLEDevice.h>` | **NimBLE-Arduino** |

This document covers the **BTstack** backend. If you are using NimBLE-Arduino
nothing in this document applies to you.

> **Note:** Hub emulation is **not yet supported** on the BTstack backend.
> `Lpf2HubEmulation` currently requires NimBLE-Arduino (2.6.x or newer).

## How the backend is detected

`src/BleTransport.h` uses `__has_include` to select the backend:

* `<btstack.h>` -> `LEGOINO_BLE_BTSTACK`
* `<Bluepad32.h>` -> `LEGOINO_BLE_BTSTACK` + `LEGOINO_BLE_BLUEPAD32` (a BTstack
  host that is already running, so the stack is not re-initialized)
* `<NimBLEDevice.h>` -> `LEGOINO_BLE_NIMBLE`

The checks are evaluated in that order, so BTstack wins if both `<btstack.h>` and
`<NimBLEDevice.h>` are visible to the build. The sketch can test the result with
`#if defined(LEGOINO_BLE_BTSTACK)` / `#if defined(LEGOINO_BLE_NIMBLE)`.

The whole BTstack transport lives in `src/BleTransportBtstack.{h,cpp}` and
the NimBLE transport in `src/BleTransportNimble.{h,cpp}`, so `Lpf2Hub` itself
stays transport-agnostic.

## Installation

### Bluepad32 board (recommended)

Install the **ESP32 + Bluepad32** board in the Arduino boards manager:

https://retro.moe/bluepad32/plat_arduino/

This board ships `<btstack.h>` and `<Bluepad32.h>` and runs the BTstack host for
you. Because the host is already powered on, Legoino only registers its own
GAP/GATT packet handlers.

### Standalone BTstack host

Alternatively provide a standalone `<btstack.h>` host the Arduino build can
resolve. This path is selected automatically when `<Bluepad32.h>` is absent.

In that case Legoino registers its own GAP/GATT packet handlers and brings up the
LEGO relevant layers (`l2cap_init()`, `sm_init()`, `gatt_client_init()`,
`hci_power_control(HCI_POWER_ON)`). Legoino does **not** create the run loop and
does not call `btstack_run_loop_init()` or `hci_init()`, so the host has to do
that before the first Legoino call:

```c++
btstack_run_loop_init(btstack_run_loop_esp32_instance());
hci_init(hci_transport_esp32_instance(), NULL);
```

and the run loop has to be executed from `loop()` (or from a dedicated task):

```c++
void loop() {
    btstack_run_loop_esp32_instance()->execute();
    // ... Legoino scan/connect/control code ...
}
```

Without a running run loop `init()`/`connectHub()` never make progress: every
Legoino to BTstack call is queued and only executed by the run loop, so the
state machine stays where it is, the callbacks never fire and `isConnected()`
keeps returning `false`.

## Required sketch code

With the Bluepad32 host you have to start the host and pump its run loop. Add
`BP32.setup()` once in `setup()` and `BP32.update()` in `loop()`:

```c++
#include "Lpf2Hub.h" // auto-detects BTstack vs NimBLE

#if defined(LEGOINO_BLE_BLUEPAD32)
#include <Bluepad32.h>
#endif

Lpf2Hub myHub;

#if defined(LEGOINO_BLE_BLUEPAD32)
void onConnectedController(ControllerPtr controller) { (void)controller; }
void onDisconnectedController(ControllerPtr controller) { (void)controller; }
#endif

void setup() {
    Serial.begin(115200);
#if defined(LEGOINO_BLE_BLUEPAD32)
    BP32.setup(&onConnectedController, &onDisconnectedController);
#endif
}

void loop() {
#if defined(LEGOINO_BLE_BLUEPAD32)
    BP32.update(); // drive the BTstack run loop once per frame
#endif
    // ... Legoino scan/connect/control code ...
}
```

The `#if defined(LEGOINO_BLE_BLUEPAD32)` guards make the same sketch compile for
the standalone-BTstack and NimBLE backends too (where the Bluepad32
`BP32.setup()`/`BP32.update()` calls disappear entirely).

## Connection model

BTstack delivers its HCI events from whatever thread pumps the run loop. With the
Bluepad32 board that is the sketch task (`BP32.update()`), with a standalone host
it is your run loop task. Because of that Legoino never calls into BTstack
directly from the sketch code: API calls are marshaled with
`btstack_run_loop_execute_on_main_thread()` and the results are routed back
through static packet handlers. The transport implements a full GAP/GATT state
machine:

```
scan -> hub found -> gap_connect -> discover service -> discover characteristic
     -> enable notifications -> ready
```

Every hub object owns one `BleTransportBtstack` instance. The live instances are
kept in a small registry (`src/BleTransportBtstack.cpp`). Advertising reports and
connection completes are broadcast by BTstack without a transport id, so they are
matched against all registered instances (by scan state, by peer address or by
connection handle). A failure in the attach sequence (service/characteristic not
found, CCCD write rejected) logs the ATT status, disconnects and resets the
transport, so `isConnected()`/`isConnecting()` never stay stuck.

## Connecting to more than 3 hubs (BTstack)

The Bluetooth controller supports up to 9 simultaneous connections. The BTstack
backend tracks its hubs in a registry of `LEGOINO_MAX_HUBS` slots in
`src/BleTransportBtstack.cpp` (default `9`; every gamepad of the Bluepad32 board
consumes one of the 9 controller connections as well).

`LEGOINO_MAX_HUBS` is a compile time define of the library source, so it cannot
be changed from the sketch. To override it, add the define for the whole
compilation:

* Arduino IDE: put a file `build_opt.h` next to your `.ino` sketch containing
  `-DLEGOINO_MAX_HUBS=4`.
* PlatformIO: `build_flags = -DLEGOINO_MAX_HUBS=4` in `platformio.ini`.

Editing the `#define` in `src/BleTransportBtstack.cpp` and restarting the IDE
works as well. `LEGOINO_BTSTACK_WRITE_BUFFER_SIZE` (130) and
`LEGOINO_BTSTACK_WRITE_SLOTS` (8) can be overridden the same way if a sketch sends
very long commands or bursts of commands.

## Differences and limitations of the BTstack backend

The BTstack backend is not a drop-in replacement for the NimBLE backend. The
following differences are known:

1. **`getHubAddress()` returns `std::string`, not `NimBLEAddress`.** The typedef
   `LegoHubAddress` is backend dependent (`NimBLEAddress` on NimBLE,
   `std::string` on BTstack). `getHubAddress().toString()` - as shown in older
   examples - does not compile with the BTstack backend; use `getHubAddress()`
   directly, e.g. `Serial.println(getHubAddress().c_str())`. The format is the
   same lowercase `aa:bb:cc:dd:ee:ff` in both backends, so an address can still
   be passed to `init(std::string)` in a portable sketch.

2. **Hub emulation is not available.** `Lpf2HubEmulation` is only compiled when
   `LEGOINO_ENABLE_HUB_EMULATION` is defined, and it still needs NimBLE-Arduino
   (2.6.x or newer).
   A sketch that uses `Lpf2HubEmulation` therefore does not compile with the
   BTstack backend; remove the emulation part of the sketch or use the NimBLE
   backend for it.

3. **The hub name arrives separately.** BTstack reports advertisements and scan
   responses as separate events, while NimBLE merges them. A LEGO hub advertises
   its service UUID and the local name in the scan response, so Legoino keeps
   scanning for a few more milliseconds after the hub was found and stops the
   scan once the name arrived - or when `connectHub()` is called, or when the
   scan duration expires. Consequence: `getHubName()` can still be empty right
   after `connectHub()` returned `true`; it is filled from the scan response or
   from the advertising-name hub property update shortly after the connection.
   `connectHub()` itself is not delayed by this.

4. **No MTU negotiation.** Legoino writes with "write without response", which
   cannot carry more than MTU-3 bytes. With the default ATT MTU of 23 a command is
   limited to 20 bytes; longer commands are dropped with a log message instead of
   silently never arriving. The commands used by `Lpf2Hub` stay below that, so
   this only matters for custom or forwarded LPF2 messages.

5. **No automatic reconnection.** After a disconnect or a failed attach the
   transport is reset and `init()` has to be called again, exactly as with the
   NimBLE backend.

6. **Bluepad32 shares the global GAP scanner with Legoino.** This is the most
   relevant limitation on a Bluepad32 board, see below.

7. **Destroying a hub object requires care.** `~Lpf2Hub()` deletes its transport,
   which unregisters it and removes its scan timer and notification listener.
   This is safe from the sketch task while the hub is not connected; call
   `shutDownHub()` first if the connection has to be released cleanly.

8. **The BTstack run loop has to be pumped by the sketch** (`BP32.update()` on Bluepad32, a run loop call on a standalone host). Without it `init()`/`connectHub()` never make progress

### Why Bluepad32 and Legoino share the GAP scanner

`gap_start_scan()`/`gap_stop_scan()` are controller-wide commands, not per
connection, and both Bluepad32 and Legoino register a GAP event handler on the
same HCI event stream. Bluepad32 scans the same way while it searches for its
gamepads (inquiry for Bluetooth Classic controllers, LE scan for BLE ones). What
follows from that:

* **Scanning is all-or-nothing.** A `gap_stop_scan()` issued by Bluepad32 stops
  the LE scan Legoino is using, and a `gap_start_scan()` issued by Bluepad32 can
  start one while Legoino is not scanning. Legoino mitigates the second case
  internally (it stops the scan only when no other Legoino hub is still looking
  for one), but it cannot see Bluepad32's intentions.

* **Gamepad discovery can be interrupted.** Legoino stops scanning as soon as its
  hub is found (or when the scan timeout expires). If a controller is powering up
  in exactly that window, the scan Bluepad32 relies on can end early, so the
  controller is found later than usual or has to be switched on again. The
  reverse case is harmless: Bluepad32 receives the LEGO advertisements too, but
  filters LE devices by its supported appearance/vendor data and ignores them,
  so a scan started by Legoino does not hand a LEGO hub to Bluepad32 as a
  controller. The risk is timing, not misidentification.

* **Connecting a gamepad can be delayed.** The BTstack transport scans with a
  fixed interval/window of 0x30 (30 ms), and scan enable/disable commands travel
  through the shared HCI queue. During a Legoino scan, Bluepad32's own connection
  setup messages can therefore be delayed by up to one scan interval, which shows
  up as a controller connecting a few hundred milliseconds later or, in the worst
  case, as a failed connection attempt when the supervision timeout is very
  short.

* **State updates are unaffected - but only while BTstack runs.** `BP32.update()`
  pumps the run loop and therefore the Legoino state machine. If a sketch calls it
  conditionally (for example only while a controller is connected), then
  `init()`/`connectHub()` never progress and `isConnected()`/`isConnecting()`
  never change. Call `BP32.update()` unconditionally at the top of `loop()`.

* **Connection slots are shared.** The controller allows 9 connections in total;
  every gamepad and every connected LEGO hub counts. With 4 gamepads at most 5
  Legoino hubs can be attached - `LEGOINO_MAX_HUBS` does not reserve controller
  slots.

Practical advice: connect the controllers first, then call `init()` for the Legoino
hubs, and keep the scan duration as short as reasonable. If a hub has to be
discovered while gamepads are in use, prefer `init("aa:bb:cc:dd:ee:ff")` - the
address filter avoids scanning the whole neighbourhood.
