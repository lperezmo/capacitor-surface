// Firmware update over Bluetooth: the OTA GATT service, a queue between the
// NimBLE host callbacks and a writer task, and the esp_ota_* flash sink. The
// protocol decisions are pad::OtaSession's (lib/pad_logic); this file only
// moves bytes. See docs/ble-protocol.md for the wire format.
#pragma once

#include <stdint.h>

class NimBLEServer;

namespace ota {

// Confirms the running image so the bootloader does not roll it back.
// Called at the end of setup(), once Bluetooth is up, because a fresh image
// boots in "pending verify" (see verifyRollbackLater() in main.cpp).
void markRunningAppValid();

// Creates the OTA service on the server and starts the writer task. Call
// before NimBLEServer::start().
void attach(NimBLEServer* server);

// After NimBLEServer::start(): the OTA service is registered and its writer
// runs, so this image can take the next update.
bool ready();

// The server's disconnect callback forwards every dropped link here.
void onDisconnect(uint16_t connHandle);

// A transfer is in progress (for the serial status line).
bool active();

// Size of the app slot an update is written into, 0 if there is none.
uint32_t slotSize();

}  // namespace ota
