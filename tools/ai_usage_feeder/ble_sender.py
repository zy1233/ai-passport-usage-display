"""Send an encoded snapshot to the AI Passport over BLE (requires the `bleak` package)."""

from __future__ import annotations

import asyncio
from typing import Optional

from .snapshot import frames

SERVICE_UUID = "7a1e0001-5c3b-4b8e-9d55-2f3c6a9e41b0"
SNAPSHOT_CHAR_UUID = "7a1e0002-5c3b-4b8e-9d55-2f3c6a9e41b0"
# One ATT write must fit the negotiated MTU; stay below the device's 256-byte preference.
MAX_WRITE = 200


class SendError(RuntimeError):
    pass


def _import_bleak():
    try:
        import bleak  # noqa: F401
    except ImportError as error:
        raise SendError(
            "BLE sending needs the 'bleak' package: python3 -m pip install -r "
            "tools/ai_usage_feeder/requirements.txt (or use --dry-run)"
        ) from error
    return bleak


async def _find(address: Optional[str], timeout: float):
    bleak = _import_bleak()
    if address:
        device = await bleak.BleakScanner.find_device_by_address(address, timeout=timeout)
    else:
        def matches(_device, adv) -> bool:
            return SERVICE_UUID in [u.lower() for u in (adv.service_uuids or [])]

        device = await bleak.BleakScanner.find_device_by_filter(matches, timeout=timeout)
    if device is None:
        raise SendError("AI Passport usage display not found; is it powered on and nearby?")
    return device


async def send(payload: bytes, transfer_id: int, address: Optional[str] = None,
               timeout: float = 10.0) -> str:
    """Connect, write every frame with response, disconnect. Returns the device address."""
    bleak = _import_bleak()
    device = await _find(address, timeout)
    async with bleak.BleakClient(device, timeout=timeout) as client:
        char = client.services.get_characteristic(SNAPSHOT_CHAR_UUID)
        if char is None:
            raise SendError("device does not expose the usage snapshot characteristic")
        max_write = min(MAX_WRITE, max(20, char.max_write_without_response_size))
        for frame in frames(payload, transfer_id, max_write):
            await client.write_gatt_char(char, frame, response=True)
    return device.address


def send_blocking(payload: bytes, transfer_id: int, address: Optional[str] = None,
                  timeout: float = 10.0) -> str:
    return asyncio.run(send(payload, transfer_id, address, timeout))
