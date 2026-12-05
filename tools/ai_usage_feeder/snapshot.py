"""Usage snapshot model and the v1 wire encoding shared with main/usage_proto.c."""

from __future__ import annotations

import struct
from dataclasses import dataclass, field
from typing import Dict, List, Optional

MAGIC = b"AIU1"
VERSION = 1
HEADER_SIZE = 16
RECORD_SIZE = 96
DAYS = 7
MODEL_LEN = 18
PCT_UNKNOWN = 0xFF

FRAME_MAGIC = 0xA5
FRAME_HEADER_SIZE = 6
FRAME_MAX_TOTAL = 512

PROVIDERS = ("claude", "codex", "gemini")
PROVIDER_LABELS = {"claude": "Claude Code", "codex": "Codex CLI", "gemini": "Gemini"}

FLAG_HAS_DATA = 0x01
FLAG_PRIMARY_LIMIT = 0x02
FLAG_SECONDARY_LIMIT = 0x04

U32_MAX = 0xFFFFFFFF
U64_MAX = 0xFFFFFFFFFFFFFFFF


@dataclass
class Limit:
    """A rate-limit window as recorded locally by the CLI itself."""

    used_percent: float
    window_minutes: int
    reset_seconds: int


@dataclass
class ProviderUsage:
    provider: str
    has_data: bool = False
    today_total: int = 0
    today_input: int = 0
    today_output: int = 0
    daily: List[int] = field(default_factory=lambda: [0] * DAYS)  # index 6 = today
    sessions_today: int = 0
    model: str = ""
    primary: Optional[Limit] = None
    secondary: Optional[Limit] = None
    files_scanned: int = 0
    files_skipped: int = 0

    @property
    def week_total(self) -> int:
        return sum(self.daily)


@dataclass
class Snapshot:
    generated_unix: int
    utc_offset_min: int
    providers: Dict[str, ProviderUsage]


def _clamp(value: int, upper: int) -> int:
    return max(0, min(int(value), upper))


def _ascii_model(name: str) -> bytes:
    cleaned = "".join(ch if 0x20 <= ord(ch) < 0x7F else "?" for ch in name)
    return cleaned.encode("ascii")[:MODEL_LEN]


def _limit_fields(limit: Optional[Limit]):
    if limit is None or limit.reset_seconds <= 0:
        return False, PCT_UNKNOWN, 0, 0
    pct = _clamp(round(limit.used_percent), 100)
    return True, pct, _clamp(limit.window_minutes, 0xFFFF), _clamp(limit.reset_seconds, U32_MAX)


def encode_provider(index: int, usage: ProviderUsage) -> bytes:
    has_primary, p_pct, p_win, p_reset = _limit_fields(usage.primary)
    has_secondary, s_pct, s_win, s_reset = _limit_fields(usage.secondary)
    flags = 0
    if usage.has_data:
        flags |= FLAG_HAS_DATA
    if has_primary:
        flags |= FLAG_PRIMARY_LIMIT
    if has_secondary:
        flags |= FLAG_SECONDARY_LIMIT
    daily_ktok = [_clamp((v + 500) // 1000, U32_MAX) for v in usage.daily]
    today_total = _clamp(usage.today_total, U64_MAX)
    week_total = max(_clamp(usage.week_total, U64_MAX), today_total)
    record = struct.pack(
        "<BBH4Q7IBBHIHI",
        index,
        flags,
        _clamp(usage.sessions_today, 0xFFFF),
        today_total,
        _clamp(usage.today_input, U64_MAX),
        _clamp(usage.today_output, U64_MAX),
        week_total,
        *daily_ktok,
        p_pct,
        s_pct,
        p_win,
        p_reset,
        s_win,
        s_reset,
    )
    record += _ascii_model(usage.model).ljust(MODEL_LEN, b"\0")
    assert len(record) == RECORD_SIZE, len(record)
    return record


def encode_snapshot(snapshot: Snapshot) -> bytes:
    records = [
        encode_provider(index, snapshot.providers[name])
        for index, name in enumerate(PROVIDERS)
        if name in snapshot.providers
    ]
    header = MAGIC + struct.pack(
        "<BBHIhH",
        VERSION,
        len(records),
        0,
        _clamp(snapshot.generated_unix, U32_MAX),
        max(-14 * 60, min(14 * 60, snapshot.utc_offset_min)),
        0,
    )
    assert len(header) == HEADER_SIZE
    return header + b"".join(records)


def frames(payload: bytes, transfer_id: int, max_write: int) -> List[bytes]:
    """Split a payload into ordered GATT writes, each at most max_write bytes."""
    if not payload or len(payload) > FRAME_MAX_TOTAL:
        raise ValueError(f"payload must be 1..{FRAME_MAX_TOTAL} bytes")
    chunk = max_write - FRAME_HEADER_SIZE
    if chunk <= 0:
        raise ValueError("max_write is too small for the frame header")
    out = []
    for offset in range(0, len(payload), chunk):
        data = payload[offset : offset + chunk]
        out.append(
            struct.pack("<BBHH", FRAME_MAGIC, transfer_id & 0xFF, offset, len(payload)) + data
        )
    return out
