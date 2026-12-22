# Bluetooth LE protocol

This is the contract between the pad firmware and anything on the other end
of the link: the Android phone (Phone Relay, a separate project) and the
laptop updater `tools/ble_ota.py`. Change it only together with
`firmware/lib/pad_logic/` and its tests.

All multi-byte fields are **little endian**. All UUIDs are 128-bit custom
UUIDs except the standard HID service.

| Service | UUID | Characteristics |
|---|---|---|
| HID (standard) | `0x1812` | HID over GATT, consumer control report |
| Stroke | `8110cd5b-763d-4234-9877-554292282f6f` | Stroke (notify) |
| OTA | `a5ef244c-e860-4ce6-8da3-95f62f5d0c74` | Control (write, notify), Data (write without response) |

## Link and security

- Device name: `Capacitor Surface`. It advertises the HID service UUID
  `0x1812` with a HID appearance, so Android lists it as an input device.
- Bonding is on, Just Works (no PIN, no display), LE Secure Connections.
- **Pairing window.** A new bond is accepted only during the first 120 s
  after power-up, or at any time while the pad has no bonds at all. Outside
  that window an unknown peer's pairing request is rejected. Phones that are
  already bonded reconnect as usual at any time. The car's USB power cycles
  the pad on every drive, so "plug in, then pair within two minutes" is the
  normal way to add a phone or a laptop.
- **Pairing again counts as a new bond.** Just Works cannot tell who is on
  the other end, so the pad records the key of every bond. After the window
  a known address that pairs again (and so gets a new key) is rejected like
  a stranger: its bond is deleted and the link dropped. A phone that only
  reconnects keeps its key and is not affected. If the phone itself lost the
  pairing, forget the pad on the phone and pair again inside the window.
- The pad keeps advertising while fewer than two clients are connected (a
  phone plus a laptop for an update), and re-advertises after a disconnect.
- Media keys and stroke packets go only to links the pad accepted (a known
  peer with its recorded key, or a bond made inside the window). The OTA
  characteristics require encryption at the GATT level, and the firmware
  checks again before it accepts a BEGIN: the link must be encrypted, bonded
  and accepted (see `ERR_NOT_BONDED`). A peer the pad is rejecting gets
  nothing in the moment before its link drops.

## HID: media keys

Standard HID over GATT with one consumer control input report. Each key is a
press (the usage) followed by a release (usage 0). Android's HID host reads
the report map by itself; the phone app needs nothing for this part.

| Gesture | Usage | Key |
|---|---|---|
| Tap | `0xCD` | Play/Pause |
| Swipe right | `0xB5` | Next track |
| Swipe left | `0xB6` | Previous track |
| Swipe up (toward the knee) | `0xE9` | Volume up |
| Swipe down (toward the hip) | `0xEA` | Volume down |

A scribble, a hold and anything unclassified send no key. Two key gestures
less than 250 ms apart send only the first key (the cooldown). After a
scribble, a tap or swipe whose stroke starts less than 1.5 s after the
previous stroke ended sends no key either (the writing window). Both are in
`docs/design.md`.

## Stroke service

Service `8110cd5b-763d-4234-9877-554292282f6f`

Stroke characteristic `a9b59d1c-7e17-462c-a6af-f564cae1af5a`: **notify**.
Subscribe (write `01 00` to its CCCD) on a bonded, encrypted link; the
firmware asks for encryption on the subscription.

Every stroke, from touch-down to lift, is streamed as a sequence of
notifications, each at most 20 bytes so they fit the default ATT MTU of 23:

```
START   POINTS*   END
```

### Packets

| Type | Layout | Size |
|---|---|---|
| START `0x01` | `[0x01][stroke_id u8][t0 u32 ms]` | 6 bytes |
| POINTS `0x02` | `[0x02][stroke_id u8][count u8]` then `count` times `[x u8][y u8][dt_ms u8]` | 3 + 3 x count, count 1..5, at most 18 bytes |
| END `0x03` | `[0x03][stroke_id u8][gesture u8]` | 3 bytes |

- **stroke_id** counts up by one per stroke, starting at 0 after boot, and
  wraps from 255 to 0. Every packet of a stroke carries the same id.
- **t0** is the pad's `millis()` at the first contact sample of the stroke.
  It is a device clock, not wall time, and wraps after about 49 days.
- **x, y** are the position scaled from 0..1 to 0..255 (rounded, clamped).
  x = 0 is the left edge and 255 the right edge as the driver looks down at
  the pad; y = 0 is the far edge (toward the knee, "up") and 255 the near
  edge. Any mounting flips (`FLIP_X`, `FLIP_Y`, `SWAP_XY` in
  `firmware/include/config.h`) are already applied.
- **dt_ms** is the time since the previous point, clamped to 255. The first
  point's dt is counted from t0; it is normally 0 because the first point is
  the touch-down itself. The pad samples about every 20 ms, so dt is usually
  around 20. Absolute time of point n is `t0 + dt_1 + ... + dt_n` (only
  approximate after a clamped dt).
- POINTS packets are sent as soon as 5 points are buffered; the last one of
  a stroke may hold fewer, and is sent right before END.
- **gesture** in END:

| Code | Gesture |
|---|---|
| 0 | None (hold, too short, noise, or the stroke was cancelled) |
| 1 | Tap |
| 2 | Swipe right |
| 3 | Swipe left |
| 4 | Swipe up |
| 5 | Swipe down |
| 6 | Scribble |

The gesture in END is what the pad classified, for the phone's
information. If it was a key gesture, the media key has already gone out
over HID (or was held back by the cooldown or the writing window); **the
phone must not send its own media key for it.** A stroke the pad cancelled
(a touch that lasted 8 s, or contact that spread over most of the pad, like
a palm) ends with gesture 0.

### Example

A quick left-to-right stroke of 7 points 20 ms apart, starting at t0 =
123456 ms (`0x0001E240`), stroke id 9. x goes from 0x20 to 0xD0 (0.13 to
0.82 of the width) at mid height, so it classifies as a swipe right:

```
01 09 40 E2 01 00                                   START id 9, t0 123456
02 09 05 20 80 00 40 80 14 60 80 14 80 81 14 A0 81 14   POINTS 5 points
02 09 02 C0 82 14 D0 82 14                          POINTS 2 points
03 09 02                                            END swipe right
```

### Receiving strokes

- Reassemble by stroke_id. Ignore POINTS or END whose id has no START (for
  example after subscribing mid-stroke).
- A new START before the previous stroke's END means packets were lost:
  drop the unfinished stroke. The touch loop never waits on Bluetooth, so
  under heavy congestion the firmware can skip a notification rather than
  stall.
- Strokes are short (a second of writing is about 50 points, 10 POINTS
  packets), so a 7.5 to 30 ms connection interval is plenty.

## OTA service

Service `a5ef244c-e860-4ce6-8da3-95f62f5d0c74`

| Characteristic | UUID | Properties |
|---|---|---|
| Control | `b16b22a4-2a5f-49aa-bd1d-67c949086db4` | write with response, notify; encryption required |
| Data | `eb273453-8f5c-41a0-9dbe-0e5c210d6f0d` | write without response; encryption required |

The image is the app binary PlatformIO builds,
`firmware/.pio/build/esp32/firmware.bin` (not the bootloader or partition
table). It goes into the inactive app slot of `min_spiffs.csv`, which holds
1,966,080 bytes (`0x1E0000`).

The phone should request an ATT MTU of 247 before starting. BEGIN is 37
bytes, so on a smaller MTU it arrives as a long (prepared) write, which the
firmware accepts.

### Control writes

| Command | Layout | Size |
|---|---|---|
| BEGIN | `[0x01][size u32][sha256 32 bytes]` | 37 bytes |
| END | `[0x02]` | 1 byte |
| ABORT | `[0x03]` | 1 byte |

`sha256` is the raw 32-byte SHA-256 digest of the whole image (what Python's
`hashlib.sha256(image).digest()` returns), not hex text.

### Data writes

`[offset u32][payload]`, payload 1 or more bytes. The largest payload is the
largest write without response the link allows, minus 4 (with MTU 247:
244 - 4 = 240 bytes).

`offset` must equal the number of bytes the pad has accepted so far. The pad
only ever appends; there is no random access.

### Status notify

Every reply is a notify on the Control characteristic:
`[code u8][value u32]`, 5 bytes.

| Code | Name | value | Transfer after it |
|---|---|---|---|
| `0x00` | READY | slot size | BEGIN accepted: receiving. After ABORT: idle, ready for a new BEGIN |
| `0x01` | PROGRESS | bytes received | receiving |
| `0x02` | OK | image size | done; the pad reboots into the new image about 1 s later |
| `0x10` | ERR_NOT_BONDED | 0 | idle (BEGIN on a link that is not encrypted and bonded) |
| `0x11` | ERR_SIZE | slot size | idle (size 0, or larger than the slot) |
| `0x12` | ERR_BAD_OFFSET | expected offset | **still receiving**: resume sending from value |
| `0x13` | ERR_OVERFLOW | bytes received | aborted (data past the announced size) |
| `0x14` | ERR_HASH | bytes received | aborted (SHA-256 of what arrived does not match BEGIN) |
| `0x15` | ERR_FLASH | 0 on BEGIN, else bytes received | aborted (erase, write or final image check failed) |
| `0x16` | ERR_TIMEOUT | bytes received | aborted (15 s without an accepted write; the clock starts once READY went out, after the erase) |
| `0x17` | ERR_STATE | see below | see below |
| `0x18` | BUSY | offset to resend from (bytes queued so far, not yet necessarily written) | **still receiving**: the pad's write queue was full and it dropped a write; resend from value |

"Aborted" always means the partial image was dropped and the running
firmware stays the boot image. Nothing changes the boot partition except an
END whose size and SHA-256 both match.

Details the phone has to get right:

- **PROGRESS** comes each time the received count crosses a multiple of
  4096, and once more when it reaches the image size.
- **ERR_BAD_OFFSET** is sent once for a run of wrong offsets: the packets
  already in flight behind the bad one are dropped silently until a write at
  the expected offset is accepted. Writes at a wrong offset do not reset the
  15 s timeout.
- **END too early** (before every byte arrived) replies ERR_BAD_OFFSET with
  the bytes received, and the transfer keeps receiving: send the rest, then
  END again.
- **ERR_STATE** covers: a second BEGIN while receiving (this also aborts the
  transfer, value = bytes received); BEGIN, END or ABORT after OK (value =
  image size); DATA or END while idle; an unknown opcode or a malformed
  write (wrong length). The last two do not touch a transfer in progress.
- **ABORT** while receiving or idle drops any transfer and replies READY with
  the slot size.
- **Disconnect** aborts the transfer silently. A new connection starts over
  with BEGIN.
- **One owner.** A transfer belongs to the link that sent its BEGIN. While
  it runs, control writes (BEGIN, END, ABORT) from any other link get
  ERR_STATE (value = bytes received) and do not touch the transfer, and data
  writes from any other link are dropped without a reply.
- **BUSY** comes when the pad's queue between Bluetooth and flash is full.
  The dropped write and everything after it is discarded, so resend from
  value. Writes already in flight behind the dropped one are ignored
  silently until the resend arrives. value counts bytes queued, not bytes
  confirmed, so it does not move the flow-control count below.

### Flow control

Data writes have no per-packet acknowledgement, so the phone keeps **at most
8 KB (8192 bytes) in flight beyond the last confirmed count**. The confirmed
count is the latest value from PROGRESS or ERR_BAD_OFFSET, which report
bytes received. BUSY does not count: its value is where to resend from.
With PROGRESS every 4096 bytes that keeps the pipe full without overrunning
the pad's queue.

When nothing comes back for a few seconds while data is outstanding (a
write lost below the GATT layer), resend from the last confirmed count. If
the pad is actually further along, it replies ERR_BAD_OFFSET with the real
count and the phone resumes from there. Because the pad only accepts the
exact next offset, resending is always safe.

### Sequence example

A 1,000,000-byte image (`0x000F4240`), MTU 247, 240-byte payloads.

```
Phone                                              Pad
  | connect, bond (Just Works), MTU 247              |
  | subscribe Control notify                         |
  | Control  01 40 42 0F 00 <32-byte sha256>         |  BEGIN size 1000000
  |                                                  |  erase the slot
  |                         00 00 00 1E 00  READY    |  slot 1966080
  | Data  00 00 00 00 <240 bytes>                    |  offset 0
  | Data  F0 00 00 00 <240 bytes>                    |  offset 240
  | ...   (up to 8192 bytes ahead of the last count) |
  |                         01 E0 10 00 00  PROGRESS |  4320 received
  | ...                                              |
  |    a write at offset 4320 was lost; the pad      |
  |    sees offset 4560 next                         |
  |                         12 E0 10 00 00  BAD_OFF  |  expected 4320
  | Data  E0 10 00 00 <240 bytes>                    |  resume at 4320
  | ...                                              |
  |                         01 40 42 0F 00  PROGRESS |  1000000 received
  | Control  02                                      |  END
  |                                                  |  check SHA-256, set boot slot
  |                         02 40 42 0F 00  OK       |
  |                    link drops, pad reboots ~1 s  |
```

On boot the new firmware advertises again and marks itself valid. If its
Bluetooth or update service does not start, it stays unconfirmed and the next reset brings back
the old firmware, so OK is not proof that the new one stayed. Bonds are kept
across updates, so the phone reconnects as before.
