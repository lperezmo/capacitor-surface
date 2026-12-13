# Capacitor Surface

**[Project page and interactive 3D model](https://lperezmo.github.io/capacitor-surface/)**

A finger pad worn on the right thigh while driving. Tap or swipe it for
media keys, or write on it with a finger and the strokes go to the phone for
handwriting. It is ten strips of kitchen foil in a 5x5 grid, sealed in
ziploc bags and read by the touch pins of a spare classic ESP32, powered
from the car's USB and talking to an Android phone over Bluetooth LE only.
There is no Wi-Fi anywhere, not even for updates.

```
right thigh                         ESP32 (car USB)                 Android phone
+---------------------+             +-----------------+   BLE    +------------------+
| 5 row strips   ===  |  10 jumper  | touchRead x10   |--------->| media keys (HID) |
| 5 col strips  | | | |------------>| every ~20 ms    |  bonded  | strokes (notify) |
| (foil in ziplocs)   |   wires     | pad_logic       |<---------| updates (OTA)    |
+---------------------+             +-----------------+          +------------------+
```

| Gesture | Key |
|---|---|
| Tap | Play/Pause |
| Swipe right | Next track |
| Swipe left | Previous track |
| Swipe up (toward the knee) | Volume up |
| Swipe down (toward the hip) | Volume down |
| Writing (scribble) | No key; the stroke goes to the phone for handwriting |
| Holding a finger still | Nothing |

Every stroke, whatever it was, is also streamed to the phone over a custom
Bluetooth characteristic. The handwriting side lives in Phone Relay, a
separate project; `docs/ble-protocol.md` is the contract it codes against.

## Layout

| Path | What |
|---|---|
| `firmware/` | PlatformIO project (Arduino core on the ESP32) |
| `firmware/lib/pad_logic/` | Touch grid, gesture classifier, stroke packets, SHA-256 and the OTA state machine: plain C++17 with no Arduino code, tested on the PC |
| `firmware/test/test_logic/` | Unity tests for all of it (`pio test -e native`) |
| `firmware/src/` | Board glue: pin sampling, NimBLE (HID, stroke and OTA services), flash writes |
| `firmware/include/config.h` | Pins, thresholds, timings, mounting flips, pairing window |
| `tools/ble_ota.py` | Laptop updater over Bluetooth |
| `docs/design.md` | Signal model, gestures, OTA safety, what is left out |
| `docs/ble-protocol.md` | The Bluetooth protocol: stroke packets, OTA commands and status codes |
| `site/` | The project page on GitHub Pages, with the interactive 3D model of the pad |

## The $2 build

You need:

- A classic ESP32 board, the 38-pin DevKitC kind (`esp32dev`). Not an S3 or
  C3: their touch pins and numbering are different.
- Kitchen aluminium foil.
- Two or three zip-top (ziploc) bags.
- Clear packing tape.
- 10 female-to-male (or female-to-bare) jumper wires.
- A USB cable to the car's USB port, and a strap or tape to hold the pad on
  your leg.

Building the grid:

1. Cut 5 row strips about 1 cm wide and 5 column strips about 1.6 cm wide,
   each about 2 cm longer than the side of the pad it runs along (the extra
   is the tab for the wire). A 12 x 9 cm pad reads well on a thigh: rows
   about 14 cm long, columns about 11 cm. If you fold a strip lengthwise for
   strength, cut it twice as wide first.
2. Lay the 5 row strips side by side, evenly spaced (on a 12 x 9 cm pad,
   about 1.8 cm center to center, a gap of about 0.8 cm), on the side of a
   flattened ziploc bag that will face up, toward your finger. These are the
   **rows**. Tape them down.
3. Lay the 5 column strips at right angles on the **other** side of the same
   bag layer, toward your leg, evenly spaced (about 2.4 cm center to center
   on that pad). These are the **columns**. They sit under the rows, so they
   need the extra width to feel a finger. The bag plastic between the layers
   is what keeps rows and columns apart. A row must never touch a column, or
   the two channels read as one.
4. Strip the end of a jumper wire, fold the end of a foil strip around the
   bare wire a few times and tape it tight. Foil cannot be soldered, so the
   tape is the joint: press it hard. Do this for all 10 strips.
5. Slide the whole thing into a second ziploc bag, wires out through the
   zipper, and seal it. Tape the zipper around the wires. Sweat and spilled
   coffee stay out.
6. Label the wires (R0..R4, C0..C4).

Orientation as worn on the right thigh, looking down: **row 0 is the far
edge, toward the knee** ("up"), and **column 0 is the left edge**. If you
mount it another way, set `FLIP_X`, `FLIP_Y` or `SWAP_XY` in
`firmware/include/config.h` instead of rewiring.

Route the wires so a hand can never touch a row wire and a column wire at
once. A finger on a wire counts as a touch on that strip, and a hand on a
bundle that carries both kinds couples into a row AND a column, which is
exactly what a real touch looks like: a brush against it can send
play/pause or a stray swipe. So:

- Bring the five row wires out of one edge of the pad and the five column
  wires out of a different edge, and keep the two groups apart all the way
  to the board.
- Keep them short, and tape them flat to the leg, away from where your hand
  rests or moves.

The pad ignores a single strip on its own (only rows, or only columns),
which keeps a leg, a forearm or the seat belt lying across the strips from
triggering anything, and it ignores contact that covers most of the pad at
once (a flat palm). Neither protects against touching a mixed bundle of
wires.

## Wiring

On the classic ESP32, `touchRead()` drops when a finger comes near the
strip.

| Strip | GPIO | Touch channel |
|---|---|---|
| Row 0 (far edge, toward the knee) | GPIO4 | T0 |
| Row 1 | GPIO13 | T4 |
| Row 2 | GPIO14 | T6 |
| Row 3 | GPIO27 | T7 |
| Row 4 (near edge, toward the hip) | GPIO32 | T9 |
| Col 0 (left edge) | GPIO33 | T8 |
| Col 1 | GPIO15 | T3 |
| Col 2 | GPIO2 | T2 |
| Col 3 | GPIO0 | T1 |
| Col 4 (right edge) | GPIO12 | T5 |

Nothing else is connected: no resistors, no ground wire to the pad. The
board is powered over USB.

### Boot pins: read this before you flash

GPIO0, GPIO2, GPIO12 and GPIO15 are the ESP32's **boot strapping pins**.
Their level at reset decides how the chip starts.

- **If the board will not boot or will not flash, unplug the grid** (all
  four column wires on those pins, or simply all ten) and try again. Plug
  it back in once the board runs.
- GPIO0 is also the BOOT button on the DevKitC. Pressing it grounds column
  3, which then reads as the strongest possible column. On its own that
  sends nothing, because a touch needs a row and a column. But if any row is
  lit at the same time, it starts a touch at column 3, and during a stroke
  the position jumps to column 3. Leave the button alone while the pad is in
  use.
- GPIO2 drives an onboard LED on some boards. The LED adds load and can make
  column 2 read differently from the others. The relative delta mostly
  hides it; if column 2 is still weak or noisy, check it with the `d`
  stream below.
- GPIO12 high at boot selects 1.8 V flash and the board will not start. A
  foil strip does not pull it high (it only adds a little capacitance), but
  the strip must never touch anything at 3.3 V.

## First flash over USB

Install [PlatformIO Core](https://docs.platformio.org/en/latest/core/installation/index.html)
(or the VS Code extension), plug the board into the laptop and run:

```sh
cd firmware
pio run -e esp32 -t upload
pio device monitor
```

The first build downloads the ESP32 platform and NimBLE-Arduino, which
takes a few minutes. The monitor runs at 115200 baud and prints the raw
baselines of all ten channels at boot. Keep your hands off the pad while it
boots: it calibrates from the first samples. After this first USB flash,
updates can go over Bluetooth.

## Pairing with Android

New phones (and laptops) can pair **only during the first 2 minutes after
the pad powers up**, or at any time while it has no pairings at all. The car
powers the pad up on every drive, so:

1. Start the car (or plug the pad in).
2. Within 2 minutes, on the phone: Settings, Connected devices, Pair new
   device, **Capacitor Surface**. Confirm the pairing. There is no PIN.
3. From then on the phone reconnects by itself on every drive.

Outside that window a new device's pairing is refused, so nobody in the
parking lot can pair with it later. That includes a device that claims the
address of a paired phone and pairs again: only the key the phone was
paired with is accepted after the window. To add another device, unplug
and replug the pad first.

**If the pad forgot a phone** (it refused a pairing after the window, or
you cleared its pairings), the phone still lists it as paired, keeps its
old keys, and every reconnect fails. Replugging the pad does not help on
its own. On the phone, open Bluetooth settings, tap **Capacitor Surface**,
choose **Forget**, then replug the pad and pair again within 2 minutes.

To forget every pairing on the pad, type **`x`** in the serial monitor (see
below); the pad accepts the next device that pairs. Erasing the flash over
USB (`pio run -e esp32 -t erase`, then upload again) does the same the slow
way. Either way, choose Forget on each phone afterwards.

The pad shows up as a Bluetooth input device. Media keys go to whatever app
is playing.

## Tuning with the serial monitor

Connect the pad to the laptop over USB and open `pio device monitor` in
`firmware/`.

- At boot it prints the raw baseline of each channel. Untouched values
  should be similar within a row or column group; one far off usually means
  a loose foil-to-wire joint.
- Type **`d`** to toggle streaming the deltas (the relative drop of each
  channel, 0 = untouched). Touch each crossing of the grid: the row and the
  column under your finger should both go clearly above the on threshold
  (0.10 by default), and every channel should fall back under the off
  threshold (0.06) when you lift. Rest your leg or palm across the pad the
  way it sits while driving and check that it stays low.
- Type **`c`** to recalibrate (take the current readings as the new
  baseline). Keep hands off the pad when you do.
- Type **`s`** for a status line: Bluetooth connections, subscribers,
  pairings, whether the pairing window is open, whether an update is
  running, the touch state, stuck-guard re-baselines, dropped packets and
  the current baselines.
- Type **`x`** to forget every paired phone. Connected devices are dropped
  and pairing stays open until one pairs. Choose Forget on the phone too.
- Type **`h`** (or `?`) to list the commands.
- Every stroke prints a line with its gesture, its duration, its path
  length and how far it moved from where it started, and whether a key went
  out (or was held back by the cooldown or the writing window).

Knobs (thresholds, timings, flips, pairing window) live in
`firmware/include/config.h`, each with a comment. Override one without
editing the file with a build flag in `platformio.ini`, for example
`-DTOUCH_ON_THRESHOLD=0.12f`. Gesture thresholds (tap length, swipe
distance, cooldown, writing window) are described in `docs/design.md`.
A few worth knowing:

- `TOUCH_MEASURE_MS` (1 ms per strip): the hardware scan time. Ten strips
  take ten times this, and a scan must stay under half of
  `SAMPLE_PERIOD_MS` (20 ms); the build fails otherwise. Longer gives
  larger, steadier counts.
- `TOUCH_MAX_ACTIVE_PER_AXIS` (3): more strips than this lit on either axis
  is a palm or the leg, not a finger.
- `TOUCH_SNAP_SAMPLES` (10): how long a channel must read clearly above its
  baseline before the baseline snaps up.
- `WRITING_HOLD_MS` (1500): after writing, how long taps and swipes stay
  silent. 0 turns it off.

## Updating over Bluetooth

`tools/ble_ota.py` sends a new image from a laptop. It needs
[uv](https://docs.astral.sh/uv/), which installs its one dependency
([bleak](https://github.com/hbldh/bleak)) by itself.

```sh
cd firmware && pio run -e esp32 && cd ..
uv run tools/ble_ota.py firmware/.pio/build/esp32/firmware.bin
```

Or take `firmware.bin` from a GitHub release, check it with
`sha256sum -c firmware.bin.sha256`, and pass that file.

- **The laptop has to be paired** like the phone: run the tool (or pair from
  the laptop's Bluetooth settings) within 2 minutes of powering the pad.
  After that it can update any time.
- **The phone can stay connected.** The pad keeps advertising while fewer
  than two devices are connected, so the laptop connects next to the
  phone. While both are connected, media keys go to both.
- The tool scans for "Capacitor Surface" (or use `--address`), pairs,
  sends the image with its size and SHA-256, shows progress and resumes by
  itself if packets are lost. Expect a minute or so for a 1 MB image; it
  depends on the laptop's Bluetooth.
- The pad writes the image into the spare app slot and only switches to it
  after the whole image arrived and its SHA-256 matches. Any failure
  (lost link, timeout, wrong hash, Ctrl-C) leaves the current firmware
  running. Then it reboots into the new one and the phone reconnects.

`docs/ble-protocol.md` has the protocol, for writing the same updater on the
phone.

## Development

```sh
cd firmware
pio test -e native   # logic tests on the PC
pio run -e esp32     # full firmware build
```

Touch, gesture and OTA decisions live in `firmware/lib/pad_logic/`; every
behaviour change there gets a test. CI (`.github/workflows/ci.yml`) runs both
commands when `firmware/` changes. The project page in `site/` is static
HTML (no build step); `.github/workflows/pages.yml` publishes it to GitHub
Pages when `site/` changes on `main`. Pushing a `v*` tag also builds the image
and attaches `firmware.bin` and `firmware.bin.sha256` to a GitHub release.

## Troubleshooting

| Problem | Try |
|---|---|
| Board will not boot or flash | Unplug the grid (strapping pins 0, 2, 12, 15), flash, plug it back in |
| One strip never triggers | `d` stream: a channel that barely moves has a bad foil-to-wire joint. Re-tape it tight |
| One strip triggers by itself | A foil edge touching a strip of the other axis through a tear in the bag, or a wire lying under your hand. Check with `d` |
| Touches ignored after a boot with a hand on the pad | The pad snaps its baseline back up about 0.2 s after the hand leaves; if it still seems dull, type `c` with hands off |
| Pad goes dead for a moment after a long touch | The stuck guard: a touch over 8 s is treated as not a finger, re-baselines and sends nothing |
| Random play/pause or skips | Check the wire routing (rows and columns apart, see the build steps); raise the on threshold a little in `config.h`; check for a strip touching the other layer |
| Writing sends a media key | After a scribble, keys are held back for 1.5 s between strokes. The first stroke of a word (an I, a 1, a dot) can still be a key; raise `WRITING_HOLD_MS` if strokes are slow (see `docs/design.md`) |
| Tap or swipe does nothing right after writing | The writing window: pause 1.5 s first |
| Phone will not pair | The 2-minute pairing window: unplug and replug the pad, then pair right away. If the phone already lists the pad, choose Forget on the phone first, then pair |
| Paired phone stopped connecting | The pad forgot it (a refused re-pairing, `x`, a flash erase): Forget the pad on the phone, replug the pad, pair within 2 minutes |
| On-screen keyboard disappears while the pad is connected | Android may treat the pad as a physical keyboard: Settings, System, Keyboard, Physical keyboard, turn on "Show on-screen keyboard" |
| `ble_ota.py` cannot find the pad | Make sure the pad is powered and within a few metres. It accepts two devices at once; if two are connected already, turn one's Bluetooth off |
| `ERR_NOT_BONDED` from the updater | The laptop is not paired: replug the pad and run it again within 2 minutes |
| Update failed partway | Nothing changed on the pad; run it again |
| New firmware does not come up | Flash over USB (`pio run -e esp32 -t upload`) |

## Docs

- [docs/design.md](docs/design.md): signal model, gestures, OTA safety,
  what is deliberately left out and known gaps.
- [docs/ble-protocol.md](docs/ble-protocol.md): the Bluetooth contract
  (stroke packets, OTA commands, status codes, a full update sequence).

## License

MIT, see [LICENSE](LICENSE). The project page vendors three.js r128 (MIT,
`site/vendor/LICENSE-three.txt`).
