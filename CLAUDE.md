# CLAUDE.md - Capacitor Surface

A finger writing pad for the car: a 5x5 grid of foil strips sealed in ziploc
bags, read by a classic ESP32's touch pins, sending media keys and scribbles to
an Android phone over Bluetooth LE. Firmware only (PlatformIO, Arduino core).
README.md has the build and wiring; docs/design.md is the design;
docs/ble-protocol.md is the Bluetooth contract the phone side codes against.

## Rules
- No em dashes, no emojis, anywhere (code, comments, commits, docs).
- Bluetooth only. No Wi-Fi code in the firmware, including for updates.
- Touch, gesture and OTA decisions live in `firmware/lib/pad_logic/` with no
  Arduino or ESP-IDF code. Every behaviour change there gets a test in
  `firmware/test/` (`pio test -e native`).
- Firmware updates must check the full image (size and SHA-256) before the
  boot partition changes, and only over an encrypted, bonded link.
- A gesture never repeats a key on its own: noise, a resting leg or a held
  finger must not spam media keys while someone is driving.
- Keep CI lean: path-filtered, no matrix builds.
- Phone Relay is a separate repo. Changes there are their own work.
