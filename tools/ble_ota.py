# /// script
# requires-python = ">=3.10"
# dependencies = ["bleak"]
# ///
"""Update Capacitor Surface firmware over Bluetooth LE.

Usage:
    uv run tools/ble_ota.py firmware/.pio/build/esp32/firmware.bin
    uv run tools/ble_ota.py firmware.bin --address AA:BB:CC:DD:EE:FF

The protocol is docs/ble-protocol.md (OTA service). In short: BEGIN with the
image size and SHA-256, stream [offset u32][payload] data writes with at most
8 KB in flight beyond the last confirmed count (PROGRESS or ERR_BAD_OFFSET),
resume from the offset the pad reports on ERR_BAD_OFFSET or BUSY, then END. The pad checks the size and
hash before it switches the boot partition, then reboots.

The laptop has to be bonded with the pad first. New bonds are accepted only
in the first 120 s after the pad powers up (or while it has no bonds), so
plug it in and run this within two minutes the first time.
"""

from __future__ import annotations

import argparse
import asyncio
import contextlib
import hashlib
import struct
import sys
import time
from pathlib import Path

from bleak import BleakClient, BleakScanner
from bleak.exc import BleakError

DEVICE_NAME = "Capacitor Surface"

OTA_SERVICE = "a5ef244c-e860-4ce6-8da3-95f62f5d0c74"
CONTROL_CHAR = "b16b22a4-2a5f-49aa-bd1d-67c949086db4"
DATA_CHAR = "eb273453-8f5c-41a0-9dbe-0e5c210d6f0d"

OP_BEGIN = 0x01
OP_END = 0x02
OP_ABORT = 0x03

READY = 0x00
PROGRESS = 0x01
OK = 0x02
ERR_NOT_BONDED = 0x10
ERR_SIZE = 0x11
ERR_BAD_OFFSET = 0x12
ERR_OVERFLOW = 0x13
ERR_HASH = 0x14
ERR_FLASH = 0x15
ERR_TIMEOUT = 0x16
ERR_STATE = 0x17
BUSY = 0x18

STATUS_NAMES = {
    READY: "READY",
    PROGRESS: "PROGRESS",
    OK: "OK",
    ERR_NOT_BONDED: "ERR_NOT_BONDED",
    ERR_SIZE: "ERR_SIZE",
    ERR_BAD_OFFSET: "ERR_BAD_OFFSET",
    ERR_OVERFLOW: "ERR_OVERFLOW",
    ERR_HASH: "ERR_HASH",
    ERR_FLASH: "ERR_FLASH",
    ERR_TIMEOUT: "ERR_TIMEOUT",
    ERR_STATE: "ERR_STATE",
    BUSY: "BUSY",
}

FATAL_HINTS = {
    ERR_NOT_BONDED: "the link is not encrypted and bonded; pair the laptop with the pad "
    "within 120 s of plugging it in, then try again",
    ERR_SIZE: "the image is empty or larger than the app slot",
    ERR_OVERFLOW: "the pad got data past the announced size",
    ERR_HASH: "the SHA-256 of what arrived does not match; nothing was changed",
    ERR_FLASH: "the pad could not erase, write or validate the image",
    ERR_TIMEOUT: "15 s without data; the pad dropped the transfer",
    ERR_STATE: "the pad was not expecting this (another update running, or already done)",
}

WINDOW = 8192  # bytes in flight beyond the last confirmed count
SLOT_SIZE = 0x1E0000  # min_spiffs.csv app slot, for a local sanity check
WANTED_MTU = 247
READY_TIMEOUT = 45.0  # BEGIN erases the slot first, which takes a while
STALL_TIMEOUT = 3.0  # no notify while data is outstanding: resend
END_TIMEOUT = 20.0
ESP_IMAGE_MAGIC = 0xE9


class OtaError(Exception):
    pass


def status_name(code: int) -> str:
    return STATUS_NAMES.get(code, f"0x{code:02X}")


def load_image(path: Path, force: bool) -> bytes:
    data = path.read_bytes()
    if not data:
        raise OtaError(f"{path} is empty")
    if len(data) > SLOT_SIZE:
        raise OtaError(f"{path} is {len(data)} bytes, larger than the {SLOT_SIZE} byte app slot")
    if data[0] != ESP_IMAGE_MAGIC and not force:
        raise OtaError(
            f"{path} does not start with the ESP32 app image magic byte 0xE9. "
            "Use firmware/.pio/build/esp32/firmware.bin (or --force)."
        )
    return data


async def find_device(address: str | None, timeout: float):
    if address:
        device = await BleakScanner.find_device_by_address(address, timeout=timeout)
        if device is None:
            raise OtaError(f"no device at {address} (is the pad powered, with a free connection?)")
        return device
    device = await BleakScanner.find_device_by_name(DEVICE_NAME, timeout=timeout)
    if device is None:
        raise OtaError(
            f'"{DEVICE_NAME}" not found. Is it powered and within a few metres? It keeps '
            "advertising while the phone is connected (two clients at most); if a second "
            "device is already connected, turn that one's Bluetooth off."
        )
    return device


async def setup_mtu(client: BleakClient) -> None:
    # BlueZ negotiates the MTU on its own but bleak only learns it after this
    # (private, so guarded). Windows and macOS report the negotiated value.
    acquire = getattr(client._backend, "_acquire_mtu", None)  # noqa: SLF001
    if acquire is not None:
        with contextlib.suppress(Exception):
            await acquire()
    if client.mtu_size < WANTED_MTU:
        print(f"MTU is {client.mtu_size} (wanted {WANTED_MTU}); the update will just be slower.")


def data_payload_size(client: BleakClient) -> int:
    size = 0
    with contextlib.suppress(Exception):
        char = client.services.get_characteristic(DATA_CHAR)
        if char is not None:
            size = char.max_write_without_response_size
    if size <= 0:
        size = client.mtu_size - 3
    size = min(size, 512)
    payload = size - 4
    if payload < 1:
        raise OtaError(f"link allows only {size} byte writes, too small for data")
    return payload


class Progress:
    def __init__(self, total: int) -> None:
        self.total = total
        self.start = time.monotonic()
        self.last_print = 0.0

    def show(self, done: int, force: bool = False) -> None:
        now = time.monotonic()
        if not force and now - self.last_print < 0.25:
            return
        self.last_print = now
        elapsed = max(now - self.start, 1e-6)
        rate = done / elapsed / 1024
        pct = 100.0 * done / self.total
        width = 30
        filled = int(width * done / self.total)
        bar = "#" * filled + "." * (width - filled)
        sys.stdout.write(f"\r[{bar}] {pct:5.1f}%  {done}/{self.total} bytes  {rate:5.1f} KB/s")
        sys.stdout.flush()


async def next_status(queue: asyncio.Queue, timeout: float) -> tuple[int, int] | None:
    try:
        return await asyncio.wait_for(queue.get(), timeout)
    except asyncio.TimeoutError:
        return None


async def run_update(client: BleakClient, image: bytes, verbose: bool) -> None:
    size = len(image)
    digest = hashlib.sha256(image).digest()
    queue: asyncio.Queue[tuple[int, int]] = asyncio.Queue()

    def on_notify(_sender, data: bytearray) -> None:
        if len(data) != 5:
            return
        code, value = struct.unpack("<BI", bytes(data))
        queue.put_nowait((code, value))

    await client.start_notify(CONTROL_CHAR, on_notify)

    def fatal(code: int, value: int) -> OtaError:
        hint = FATAL_HINTS.get(code, "unexpected reply")
        return OtaError(f"pad replied {status_name(code)} (value {value}): {hint}")

    # BEGIN. 37 bytes: a long write when the MTU is small, which the pad accepts.
    begin = struct.pack("<BI", OP_BEGIN, size) + digest
    print(f"BEGIN {size} bytes, sha256 {digest.hex()}")
    await client.write_gatt_char(CONTROL_CHAR, begin, response=True)
    print("Waiting for the pad to erase the update slot...")
    while True:
        status = await next_status(queue, READY_TIMEOUT)
        if status is None:
            raise OtaError("no READY after BEGIN")
        code, value = status
        if code == READY:
            if value and size > value:
                raise OtaError(f"image ({size}) is larger than the pad's slot ({value})")
            break
        raise fatal(code, value)

    payload = data_payload_size(client)
    print(f"Sending in {payload}-byte chunks, {WINDOW} bytes in flight at most")
    progress = Progress(size)
    confirmed = 0  # bytes the pad has confirmed receiving
    next_offset = 0

    while True:
        # Stream until the pad confirms the whole image.
        while confirmed < size:
            while next_offset < size:
                chunk = image[next_offset : next_offset + payload]
                if next_offset + len(chunk) - confirmed > WINDOW:
                    break
                await client.write_gatt_char(
                    DATA_CHAR, struct.pack("<I", next_offset) + chunk, response=False
                )
                next_offset += len(chunk)

            status = await next_status(queue, STALL_TIMEOUT)
            if status is None:
                # A write was lost without a trace: resend from the last
                # confirmed count. If the pad is further along it answers
                # ERR_BAD_OFFSET with the real count.
                if verbose:
                    print(f"\nno reply for {STALL_TIMEOUT:.0f} s, resending from {confirmed}")
                next_offset = confirmed
                continue
            code, value = status
            if code == PROGRESS:
                confirmed = max(confirmed, value)
                progress.show(confirmed, force=confirmed == size)
            elif code == ERR_BAD_OFFSET:
                # value is the count the pad actually received.
                if verbose:
                    print(f"\nERR_BAD_OFFSET: resuming from {value}")
                confirmed = max(confirmed, value)
                next_offset = confirmed
            elif code == BUSY:
                # value is where to resend from: the bytes the pad has
                # queued, not yet written, so it does not raise confirmed.
                if verbose:
                    print(f"\nBUSY: resending from {value}")
                await asyncio.sleep(0.2)
                next_offset = max(confirmed, value)
            else:
                raise fatal(code, value)

        print()
        print("END: the pad checks the size and SHA-256 now")
        await client.write_gatt_char(CONTROL_CHAR, bytes([OP_END]), response=True)
        while True:
            status = await next_status(queue, END_TIMEOUT)
            if status is None:
                raise OtaError("no reply to END")
            code, value = status
            # Leftovers from the stream: late progress, or a resent write
            # that arrived after the last byte (reported with value = size).
            if code in (PROGRESS, BUSY) or (code == ERR_BAD_OFFSET and value >= size):
                continue
            break
        if code == OK:
            print(f"OK: {value} bytes verified. The pad reboots into the new firmware in about 1 s.")
            return
        if code == ERR_BAD_OFFSET and value < size:
            # END came before every byte arrived; the transfer is still open.
            print(f"The pad has {value} of {size} bytes; sending the rest")
            confirmed = value
            next_offset = value
            continue
        raise fatal(code, value)


async def main_async(args: argparse.Namespace) -> int:
    image = load_image(Path(args.image), args.force)
    print(f"Image: {args.image} ({len(image)} bytes)")

    print(f'Scanning for "{DEVICE_NAME}"...')
    device = await find_device(args.address, args.scan_timeout)
    print(f"Found {device.name or DEVICE_NAME} at {device.address}")

    async with BleakClient(device, timeout=20.0) as client:
        print("Connected. Pairing (Just Works)...")
        try:
            await client.pair()
        except NotImplementedError:
            # macOS pairs by itself on the first encrypted access.
            pass
        except BleakError as exc:
            print(f"Pairing reported: {exc}. Continuing; an already bonded laptop is fine.")
        await setup_mtu(client)
        if client.services.get_service(OTA_SERVICE) is None:
            raise OtaError("the pad has no OTA service; is this a Capacitor Surface?")
        try:
            await run_update(client, image, args.verbose)
        except (OtaError, KeyboardInterrupt, asyncio.CancelledError):
            # Tell the pad to drop the partial image right away rather than
            # waiting for its timeout. Harmless when it already did.
            with contextlib.suppress(Exception):
                await client.write_gatt_char(CONTROL_CHAR, bytes([OP_ABORT]), response=True)
            raise
        # The pad restarts about a second after OK.
        with contextlib.suppress(Exception):
            await asyncio.sleep(1.5)
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Update Capacitor Surface firmware over Bluetooth LE."
    )
    parser.add_argument("image", help="app image, e.g. firmware/.pio/build/esp32/firmware.bin")
    parser.add_argument("--address", help="connect to this address instead of scanning by name")
    parser.add_argument(
        "--scan-timeout", type=float, default=15.0, help="seconds to scan (default 15)"
    )
    parser.add_argument(
        "--force", action="store_true", help="send even if the file does not look like an ESP32 app image"
    )
    parser.add_argument("-v", "--verbose", action="store_true", help="log resumes and stalls")
    args = parser.parse_args()
    try:
        return asyncio.run(main_async(args))
    except OtaError as exc:
        print(f"\nUpdate failed: {exc}", file=sys.stderr)
        print("The pad keeps running its current firmware.", file=sys.stderr)
        return 1
    except BleakError as exc:
        print(f"\nBluetooth error: {exc}", file=sys.stderr)
        print("The pad keeps running its current firmware.", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("\nCancelled. The pad keeps running its current firmware.", file=sys.stderr)
        return 130


if __name__ == "__main__":
    sys.exit(main())
