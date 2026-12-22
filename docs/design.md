# Design

Capacitor Surface is a finger pad on the right thigh for the car: tap and
swipe for media keys, and write with a finger so the phone can read
handwriting. It is ten strips of kitchen foil on a classic ESP32's touch
pins, Bluetooth LE only.

```
foil grid (5 rows x 5 cols)
   | touchRead() x10, every ~20 ms
   v
TouchGrid ---- Down / Move / Up / Cancel + position (x, y in 0..1)
   |                         |
   v                         v
GestureClassifier        StrokeEncoder
   | one result per stroke   | START / POINTS / END notifies
   v                         v
HID consumer key         Stroke characteristic  ---> phone (handwriting)
   ---> phone media
```

Every decision lives in `firmware/lib/pad_logic/` (plain C++17, tested on
the PC with `pio test -e native`). `firmware/src/` only samples the pins,
moves bytes to and from NimBLE and flash, and never blocks the touch loop on
Bluetooth.

## Signal model

The ESP32's `touchRead()` value **drops** when a finger is near a pad. Each
strip is one channel: rows 0..4 and columns 0..4.

- **Scan timing.** The touch hardware measures the ten pads one after
  another and `touchRead()` returns the driver's filtered value of the
  latest scans. The Arduino core's default (5 ms per pad, about 50 ms per
  scan) is slower than the 20 ms loop, so consecutive samples would repeat
  one scan and a 2-sample debounce would pass on one glitch. The firmware
  sets 1 ms per pad (`TOUCH_MEASURE_MS`, about 10 ms per scan) before the
  first read, and a compile-time check keeps the scan under half a sample
  period.

- **Baseline.** At boot the pad takes a burst of samples with nobody
  touching it and uses the per-channel median. After that the baseline
  follows the raw value with a slow EMA (weight 0.002 per sample, a time
  constant of about 10 s at 50 Hz), but only while no touch is in progress.
  Quiet channels (below the off threshold) always follow. Channels in the
  dead band between the off and on thresholds follow only while nothing on
  the pad is at or above the on threshold, which is how a baseline that
  ended up too high comes back down; otherwise those channels would sit in
  the dead band for good and every later touch would fail to release. A
  finger or a resting leg (at or above the on threshold) is never learned
  as the new normal.
- **Baseline snap-up.** A channel reading more than the off threshold
  *above* its baseline for 10 samples in a row (200 ms) moves the baseline
  up to the lowest reading of that run. That happens when the baseline was
  learned with something on the pad (a hand at boot, or the stuck guard
  below). Without it, touches would go unseen for about 20 s while the slow
  EMA caught up. A single noise sample (car USB noise, one count at low
  counts) does not move it.
- **Delta.** `delta = max(0, baseline - raw) / baseline`. Relative, so a
  long strip and a short one, or the GPIO2 channel with an LED on it, behave
  alike.
- **Touch.** Down when the strongest row AND the strongest column are both
  at or above 0.10 for 2 samples in a row; up when either drops below 0.06
  for 2 samples (hysteresis plus debounce). Down's time is the first contact
  sample; Up's time is the first sample below the off threshold, and its
  position is the last real one.
- **Single axis is not a touch.** A row with no column (or the reverse) is a
  leg, a palm or a seat belt lying across the strips. It never starts a
  stroke.
- **Wide contact is not a touch.** A fingertip lights one to three strips
  per axis. A palm slapped flat, a forearm, the thigh muscle tensing on a
  brake press or the pad settling back onto the leg lights most of them on
  both axes at once, which the single-axis rule does not catch. A frame with
  more than 3 strips (`TOUCH_MAX_ACTIVE_PER_AXIS`) at or above the on
  threshold on either axis never starts a stroke, and 2 such frames in a
  row during a stroke end it with Cancel: no gesture, no key.
- **Position.** A weighted centroid per axis over the channels at or above
  40% of that axis's strongest channel: x from the columns, y from the rows,
  0..1. Then the mounting orientation: swap x and y first, then the flips
  (`SWAP_XY`, `FLIP_X`, `FLIP_Y` in `config.h`). Because this is in the
  logic, the flips are tested.
- **Stuck guard.** A touch that lasts 8 s is not a finger (a wet bag, folded
  foil, a hand left on the pad). The grid re-baselines from the current
  readings and ends the stroke with Cancel: no gesture, no key. A
  single-axis activation that lasts 8 s is re-baselined the same way, with
  no event at all.

The orientation is fixed by how the pad is worn: row 0 is the far edge
(toward the knee, "up"), column 0 the left edge as the driver looks down at
the right thigh.

## Gestures

The classifier keeps running stats of a stroke (first and last point,
duration, path length, and the farthest any point got from the first one)
and produces exactly one result per stroke, at release. Never while the
finger is held, never twice. Distances are in pad units (1.0 = the full
width or height). In the order they are tested:

| Result | Rule | Key |
|---|---|---|
| None | shorter than 30 ms | none |
| Tap | under 300 ms and never more than 0.15 from where it started | play/pause |
| Swipe right/left/up/down | dominant displacement over 0.35, dominant/minor over 2, under 900 ms, path/displacement under 1.6 | next, previous, volume up, volume down |
| None (hold) | never more than 0.15 from where it started (long and stationary) | none |
| Scribble | path 0.20 or more | none (strokes go to the phone) |
| None | anything else (short and noisy) | none |

Tap and hold are measured by distance from the start point
(`TAP_MAX_MOVE`, `HOLD_MAX_MOVE`), not by path length as the first design
had it. The centroid of five strips jitters a little on every 50 Hz sample
and that jitter adds up along the path: a 250 ms tap with a 0.01 wobble
already has a path over 0.15, and a 2 s still finger over 1.8, so both read
as scribbles. The path still measures a swipe's straightness and a
scribble.

**Key cooldown.** A key gesture that ends less than 250 ms after the
previous key gesture still gets reported in the END packet (the phone may
want it for handwriting) but sends no key. Suppressed gestures restart the
cooldown, so a burst of noise taps sends one key at most. Together with
"one result per stroke" and the stuck guard, this is what keeps a resting
leg, a held finger or a flickering strip from spamming media keys while
someone drives.

**Writing window.** Handwriting is full of strokes that look like keys: the
dot on an i is a tap, and an l, a 1, the bar of a t or a hyphen written
quickly is a straight line over 0.35 of the pad, which is a swipe. After a
Scribble the pad is "writing": a key gesture whose stroke starts less than
1.5 s (`WRITING_HOLD_MS`) after the previous stroke ended is still reported
in END but sends no key. Every stroke inside the window keeps it open; a
1.5 s pause closes it. So after writing, a deliberate tap or swipe needs a
short pause first.

All thresholds are constructor config (`TouchConfig`, `GestureConfig`) with
the defaults above, overridable from `config.h` and `platformio.ini`.

## Strokes to the phone

Every stroke is streamed whatever it was classified as: START, then the
points five to a packet (x, y quantized to a byte, time deltas in ms), then
END with the gesture code. Packets are at most 20 bytes so they fit the
default MTU. The format is in `docs/ble-protocol.md`. The pad does no
handwriting recognition itself.

## Firmware updates over Bluetooth

No Wi-Fi anywhere, so updates go over the same BLE link. The protocol state
machine is `OtaSession` in the logic library; the ESP32 side is a thin
`OtaSink` on `esp_ota_*`.

Safety rules, all covered by tests:

- **Only over an encrypted, bonded link.** The OTA characteristics require
  encryption, and BEGIN is refused unless the link is both encrypted and
  bonded.
- **The size is checked up front**: more than 0 and no larger than the
  inactive app slot (1,966,080 bytes with `min_spiffs.csv`).
- **Strictly sequential.** Each data write carries its offset, which must
  equal the bytes received so far. A wrong offset is reported once with the
  expected value and the transfer stays open, so the sender resumes instead
  of starting over. Nothing past the announced size is accepted.
- **Verify before switching.** END needs every byte and a SHA-256 of the
  received bytes equal to the one in BEGIN. Only then does the sink finish
  the image (ESP-IDF validates the app image too) and set the boot
  partition.
- **Every failure aborts.** Hash mismatch, overflow, flash error, 15 s of
  inactivity, a second BEGIN, an ABORT or a disconnect all drop the partial
  image. The running firmware stays the boot image. The 15 s start once
  BEGIN has finished erasing the slot and READY went out, so a slow erase
  does not eat the sender's time.
- **One owner.** The link that sent BEGIN owns the transfer. Control writes
  from another link get ERR_STATE and its data writes are dropped.
- **Flash work stays off the Bluetooth host task.** Data writes are copied
  into a queue and written to flash by an OTA task; the slot erase in BEGIN
  runs there too. If the queue is full the write is dropped and the sender
  is told BUSY with the count to resend from. `OtaSession` is not thread
  safe and is driven only from that task.
- **Reboot is the platform's job**, about 1 s after OK so the notify gets
  out.
- **Rollback.** The Arduino core is built with app rollback enabled
  (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`), so a new image boots "pending
  verify". The firmware overrides `verifyRollbackLater()` so the core does
  not confirm it before `setup()`, and calls
  `esp_ota_mark_app_valid_cancel_rollback()` only at the end of `setup()`,
  once Bluetooth is up and the grid has calibrated. An image that crashes or
  resets before that point, or whose Bluetooth or update service does not start, is
  rolled back to the previous one by the bootloader on the next boot.

Interpretations made in the logic, beyond the bare protocol:

- Repeated wrong offsets for the same expected offset are reported once,
  until data is accepted again, so a burst of in-flight packets costs one
  notify. Wrong-offset writes do not reset the 15 s timeout.
- END before all bytes arrived replies ERR_BAD_OFFSET with the bytes
  received, and the transfer stays open.
- A second BEGIN while receiving replies ERR_STATE and aborts the transfer.
- ABORT replies READY with the slot size (idle, ready again). ABORT after OK
  replies ERR_STATE: too late.
- A malformed write or an unknown opcode replies ERR_STATE without killing
  the transfer.
- OK carries the image size; ERR_SIZE the slot size; timeout, overflow and
  flash errors the bytes received.

## Pairing

Just Works bonding with LE Secure Connections: the pad has no screen or
buttons. New bonds are accepted only during the first 120 s after power-up,
or while no bond exists. The car power-cycles the pad on every drive, so
adding a phone means "pair within two minutes of starting the car", and a
stranger in the parking lot cannot pair later.

Just Works has no MITM protection, so a peer's identity address is the only
thing that names it, and anyone can claim a bonded phone's address. NimBLE
handles a repeat pairing from a known address by itself: it deletes the old
bond and lets the new pairing run. So the pad records the key (LTK) of every
bond, at boot and whenever it accepts one inside the window. After the
window a known address is trusted only with its recorded key; one that
paired again with a new key is treated as a new bond and rejected (bond
deleted, link dropped). A genuine phone that lost its pairing pairs again
inside the window. The decision is `judgePairing()` in `Pairing.h`, tested
like the rest. Media keys, stroke packets and OTA go only to links the pad
accepted, not merely to encrypted or bonded ones: a peer being rejected
stays encrypted and bonded until its disconnect completes.

## Deliberately left out

- **Wi-Fi.** Not for updates, not for anything. Bluetooth is enough and the
  radio stays simple.
- **Handwriting recognition on the pad.** The phone has far better models;
  the pad just streams points.
- **Signed firmware.** Authorization is the bond: whoever is bonded can
  flash an image. With Just Works there is no protection against someone
  in radio range during the 120 s pairing window, which is accepted for a
  media remote. The SHA-256 protects against a corrupted transfer, not a
  malicious one.
- **Rollback after start-up.** The bootloader rolls back an image that
  does not reach the end of `setup()` with Bluetooth and its update service
  running (see above). An image that starts
  fine but misbehaves later (touch dead, keys wrong) stays; recovery is a
  USB flash or another Bluetooth update.
- **Per-channel thresholds.** The relative delta makes one pair of
  thresholds work for strips of different lengths.
- **Multi-finger input, pressure, palm rejection beyond the single-axis
  and wide-contact rules.**

## Known gaps

- **The first stroke of a word can still be a key.** The writing window
  opens only after a Scribble. A straight stroke written as the very first
  stroke (an I, a 1, a hyphen after a pause) is still a swipe, and a dot
  written first is a tap.
- **A key right after writing needs a pause.** Within 1.5 s of the last
  stroke of writing, taps and swipes send nothing.
- The phone cannot tell when a POINTS packet in the middle of a stroke was
  dropped under congestion; it only sees a missing START or END.
