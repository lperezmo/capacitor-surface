// Which connections subscribed to a characteristic's notifications.
//
// NimBLE-Arduino 2.x sends a notify with a custom value to every connected
// peer, subscribed or not, and a plain notify() reads the shared value later
// (so two quick packets can collapse into one). The pad therefore notifies
// each subscriber by connection handle with its own copy of the packet, and
// keeps this list itself. Written from the NimBLE host task (subscribe and
// disconnect events), read from the sender tasks; a spinlock guards it.
#pragma once

#include <Arduino.h>
#include <NimBLEDevice.h>

class SubscriberSet {
 public:
  static constexpr size_t kMax = 4;

  void set(uint16_t conn, bool on) {
    portENTER_CRITICAL(&lock_);
    size_t freeSlot = kMax;
    bool done = false;
    for (size_t i = 0; i < kMax; i++) {
      if (handles_[i] == conn) {
        if (!on) handles_[i] = BLE_HS_CONN_HANDLE_NONE;
        done = true;
        break;
      }
      if (handles_[i] == BLE_HS_CONN_HANDLE_NONE && freeSlot == kMax) freeSlot = i;
    }
    if (!done && on && freeSlot < kMax) handles_[freeSlot] = conn;
    portEXIT_CRITICAL(&lock_);
  }

  void remove(uint16_t conn) { set(conn, false); }

  bool contains(uint16_t conn) const {
    bool found = false;
    portENTER_CRITICAL(&lock_);
    for (size_t i = 0; i < kMax; i++) found = found || handles_[i] == conn;
    portEXIT_CRITICAL(&lock_);
    return found;
  }

  // Copies the subscribed handles into out; returns how many.
  size_t snapshot(uint16_t out[kMax]) const {
    size_t n = 0;
    portENTER_CRITICAL(&lock_);
    for (size_t i = 0; i < kMax; i++) {
      if (handles_[i] != BLE_HS_CONN_HANDLE_NONE) out[n++] = handles_[i];
    }
    portEXIT_CRITICAL(&lock_);
    return n;
  }

 private:
  mutable portMUX_TYPE lock_ = portMUX_INITIALIZER_UNLOCKED;
  uint16_t handles_[kMax] = {BLE_HS_CONN_HANDLE_NONE, BLE_HS_CONN_HANDLE_NONE, BLE_HS_CONN_HANDLE_NONE,
                             BLE_HS_CONN_HANDLE_NONE};
};
