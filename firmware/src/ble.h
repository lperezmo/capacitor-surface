// Bluetooth LE: the HID consumer-control keyboard (media keys), the stroke
// notify service, pairing policy and advertising. The OTA service is in
// ota.cpp. NimBLE-Arduino 2.3.6.
//
// The touch loop never waits on Bluetooth: sendStroke() and sendKey() only
// put the packet on a queue, and a sender task does the notifies.
#pragma once

#include <stdint.h>

#include "PadLogic.h"

namespace ble {

// Starts NimBLE, builds the GATT services and starts advertising. False when
// NimBLE, the update service or advertising did not start, so this image could
// not be updated over Bluetooth.
bool begin();

// Queues one stroke packet for every encrypted subscriber of the stroke
// characteristic. False when the queue is full (the packet is dropped).
bool sendStroke(const pad::StrokePacket& packet);

// Queues a media key (HID consumer usage, e.g. 0xCD play/pause): press, a
// short hold, release. False when the queue is full.
bool sendKey(uint16_t usage);

// The pad trusts this link: it encrypted as a known peer with its recorded
// key, or bonded inside the pairing window. False for a link it rejected,
// even while that link is still encrypted and bonded until it drops. Safe
// from any task.
bool isTrusted(uint16_t connHandle);

// Forgets every paired phone (serial 'x'). Connected clients are dropped.
void forgetBonds();

// One status line on serial: connections, subscribers, bonds, pairing.
void printStatus();

}  // namespace ble
