"""Read token usage that Claude Code, Codex CLI, Gemini CLI and Antigravity record locally.

Compliance boundary (see README.md):
- Only local session/transcript files that each official CLI writes for its own user are
  read. Credential files (for example ~/.claude/.credentials.json, ~/.codex/auth.json,
  ~/.gemini/oauth_creds.json) are never opened. Antigravity conversation databases are
  opened read-only and only their usage metadata and step timestamps are decoded.
- No network request is made to Anthropic, OpenAI or Google, no web page is scraped and no
  undocumented endpoint is called.
- Only numbers, timestamps, model names and session ids are kept in memory; prompt and
  response text is ignored, and only aggregate counts leave this module.
"""

from __future__ import annotations

import glob
import io
import json
import os
import sqlite3
from datetime import date, datetime, timedelta, timezone
from pathlib import Path
from typing import Callable, Dict, Iterable, Iterator, List, Optional, Tuple

from .snapshot import DAYS, Limit, ProviderUsage

# Files untouched for longer than this cannot hold events from the last seven days.
_MTIME_WINDOW = timedelta(days=DAYS + 1)

try:  # Python 3.14+: archived Codex sessions are zstd-compressed.
    from compression import zstd as _zstd  # type: ignore
except ImportError:  # pragma: no cover - depends on interpreter version
    _zstd = None


class _Window:
    """Maps event timestamps onto the seven local calendar days ending today."""

    def __init__(self, now: datetime):
        if now.tzinfo is None:
            raise ValueError("now must be timezone-aware")
        self.now = now
        self.today: date = now.date()
        self.cutoff = now - _MTIME_WINDOW

    def day_index(self, ts: Optional[datetime]) -> Optional[int]:
        if ts is None:
            return None
        delta = (self.today - ts.astimezone(self.now.tzinfo).date()).days
        if 0 <= delta < DAYS:
            return DAYS - 1 - delta
        return None


class _Accumulator:
    def __init__(self, usage: ProviderUsage):
        self.usage = usage
        self.sessions_today: set = set()
        self.model_today: Dict[str, int] = {}
        self.latest_model: Tuple[Optional[datetime], str] = (None, "")

    def add(self, day: int, ts: datetime, session: str, model: str,
            total: int, input_tokens: int, output_tokens: int) -> None:
        if total <= 0:
            return
        u = self.usage
        u.daily[day] += total
        if model and (self.latest_model[0] is None or ts > self.latest_model[0]):
            self.latest_model = (ts, model)
        if day == DAYS - 1:
            u.today_total += total
            u.today_input += max(0, input_tokens)
            u.today_output += max(0, output_tokens)
            self.sessions_today.add(session)
            if model:
                self.model_today[model] = self.model_today.get(model, 0) + total

    def finish(self) -> ProviderUsage:
        u = self.usage
        u.sessions_today = len(self.sessions_today)
        if self.model_today:
            u.model = max(self.model_today.items(), key=lambda item: item[1])[0]
        else:
            u.model = self.latest_model[1]
        return u


def parse_timestamp(value) -> Optional[datetime]:
    if not isinstance(value, str) or not value:
        return None
    text = value.strip()
    if text.endswith("Z"):
        text = text[:-1] + "+00:00"
    try:
        ts = datetime.fromisoformat(text)
    except ValueError:
        return None
    if ts.tzinfo is None:
        ts = ts.replace(tzinfo=timezone.utc)
    return ts


def _int(value) -> int:
    if isinstance(value, bool):
        return 0
    if isinstance(value, (int, float)):
        return max(0, int(value))
    return 0


def _recent_files(patterns: Iterable[str], window: _Window) -> Iterator[Path]:
    seen = set()
    cutoff = window.cutoff.timestamp()
    for pattern in patterns:
        for name in glob.iglob(pattern, recursive=True):
            path = Path(name)
            if path in seen:
                continue
            seen.add(path)
            try:
                if not path.is_file() or path.stat().st_mtime < cutoff:
                    continue
            except OSError:
                continue
            yield path


def _open_text(path: Path):
    if path.suffix == ".zst":
        if _zstd is None:
            return None
        with open(path, "rb") as raw:
            return io.StringIO(_zstd.decompress(raw.read()).decode("utf-8", "replace"))
    return open(path, "r", encoding="utf-8", errors="replace")


def _json_lines(path: Path) -> Optional[Iterator[dict]]:
    handle = _open_text(path)
    if handle is None:
        return None

    def generate() -> Iterator[dict]:
        with handle:
            for line in handle:
                line = line.strip()
                if not line:
                    continue
                try:
                    record = json.loads(line)
                except ValueError:
                    continue  # a CLI may be appending the last line right now
                if isinstance(record, dict):
                    yield record

    return generate()


# ---------------------------------------------------------------------------
# Claude Code: <config>/projects/**/*.jsonl, one line per transcript entry.
# ---------------------------------------------------------------------------

def default_claude_dirs() -> List[Path]:
    configured = os.environ.get("CLAUDE_CONFIG_DIR", "").strip()
    if configured:
        return [Path(p).expanduser() for p in configured.split(",") if p.strip()]
    home = Path.home()
    return [home / ".config" / "claude", home / ".claude"]


def collect_claude(dirs: Iterable[Path], now: datetime) -> ProviderUsage:
    window = _Window(now)
    acc = _Accumulator(ProviderUsage("claude"))
    acc.usage.has_data = any((Path(d) / "projects").is_dir() for d in dirs)
    seen_messages = set()
    patterns = [str(Path(d) / "projects" / "**" / "*.jsonl") for d in dirs]
    for path in _recent_files(patterns, window):
        lines = _json_lines(path)
        if lines is None:
            acc.usage.files_skipped += 1
            continue
        acc.usage.files_scanned += 1
        for record in lines:
            if record.get("type") != "assistant":
                continue
            message = record.get("message")
            if not isinstance(message, dict):
                continue
            usage = message.get("usage")
            if not isinstance(usage, dict):
                continue
            # Streaming can write the same API response on several lines.
            key = (message.get("id"), record.get("requestId"))
            if key != (None, None):
                if key in seen_messages:
                    continue
                seen_messages.add(key)
            ts = parse_timestamp(record.get("timestamp"))
            day = window.day_index(ts)
            if day is None:
                continue
            input_tokens = (_int(usage.get("input_tokens"))
                            + _int(usage.get("cache_creation_input_tokens"))
                            + _int(usage.get("cache_read_input_tokens")))
            output_tokens = _int(usage.get("output_tokens"))
            model = message.get("model") if isinstance(message.get("model"), str) else ""
            if model.startswith("<"):
                model = ""  # synthetic placeholder entries
            session = str(record.get("sessionId") or path.stem)
            acc.add(day, ts, session, model, input_tokens + output_tokens,
                    input_tokens, output_tokens)
    return acc.finish()


# ---------------------------------------------------------------------------
# Codex CLI: $CODEX_HOME/sessions/**/rollout-*.jsonl (+ archived_sessions).
# token_count events carry cumulative totals and the CLI's own rate-limit snapshot.
# ---------------------------------------------------------------------------

def default_codex_dir() -> Path:
    configured = os.environ.get("CODEX_HOME", "").strip()
    return Path(configured).expanduser() if configured else Path.home() / ".codex"


_CODEX_FIELDS = ("input_tokens", "output_tokens", "total_tokens")


def _codex_limit(raw, event_ts: Optional[datetime], now: datetime) -> Optional[Limit]:
    if not isinstance(raw, dict) or not isinstance(raw.get("used_percent"), (int, float)):
        return None
    reset_at = None
    if isinstance(raw.get("resets_at"), (int, float)):
        reset_at = datetime.fromtimestamp(raw["resets_at"], tz=timezone.utc)
    elif isinstance(raw.get("resets_in_seconds"), (int, float)) and event_ts is not None:
        reset_at = event_ts + timedelta(seconds=raw["resets_in_seconds"])
    if reset_at is None:
        return None
    remaining = int((reset_at - now).total_seconds())
    if remaining <= 0:
        return None  # the window has rolled over; the recorded percentage is stale
    return Limit(float(raw["used_percent"]), _int(raw.get("window_minutes")), remaining)


def collect_codex(codex_dir: Path, now: datetime) -> ProviderUsage:
    window = _Window(now)
    acc = _Accumulator(ProviderUsage("codex"))
    latest_limits: Tuple[Optional[datetime], Optional[dict]] = (None, None)
    root = Path(codex_dir)
    acc.usage.has_data = (root / "sessions").is_dir() or (root / "archived_sessions").is_dir()
    patterns = [
        str(root / "sessions" / "**" / "*.jsonl"),
        str(root / "sessions" / "**" / "*.jsonl.zst"),
        str(root / "archived_sessions" / "*.jsonl"),
        str(root / "archived_sessions" / "*.jsonl.zst"),
    ]
    for path in _recent_files(patterns, window):
        lines = _json_lines(path)
        if lines is None:
            acc.usage.files_skipped += 1
            continue
        acc.usage.files_scanned += 1
        session = path.name.split(".")[0]
        model = ""
        previous: Optional[dict] = None
        for record in lines:
            kind = record.get("type")
            payload = record.get("payload") if isinstance(record.get("payload"), dict) else {}
            if kind == "session_meta" and isinstance(payload.get("id"), str):
                session = payload["id"]
            elif kind == "turn_context" and isinstance(payload.get("model"), str):
                model = payload["model"]
            if kind != "event_msg" or payload.get("type") != "token_count":
                continue
            ts = parse_timestamp(record.get("timestamp"))
            if payload.get("rate_limits") and ts is not None:
                if latest_limits[0] is None or ts >= latest_limits[0]:
                    latest_limits = (ts, payload["rate_limits"])
            info = payload.get("info")
            if not isinstance(info, dict):
                continue
            totals = info.get("total_token_usage")
            last = info.get("last_token_usage")
            if not isinstance(totals, dict):
                continue
            current = {k: _int(totals.get(k)) for k in _CODEX_FIELDS}
            if previous is not None and current["total_tokens"] >= previous["total_tokens"]:
                # Cumulative totals: repeated events (same totals) add nothing.
                delta = {k: max(0, current[k] - previous[k]) for k in _CODEX_FIELDS}
            elif isinstance(last, dict):
                delta = {k: _int(last.get(k)) for k in _CODEX_FIELDS}
            else:
                delta = dict(current)
            previous = current
            day = window.day_index(ts)
            if day is None:
                continue
            acc.add(day, ts, session, model, delta["total_tokens"],
                    delta["input_tokens"], delta["output_tokens"])
    usage = acc.finish()
    limits_ts, limits = latest_limits
    if isinstance(limits, dict):
        usage.primary = _codex_limit(limits.get("primary"), limits_ts, now)
        usage.secondary = _codex_limit(limits.get("secondary"), limits_ts, now)
    return usage


# ---------------------------------------------------------------------------
# Gemini CLI: ~/.gemini/tmp/<project>/chats/**/session-*.json[l]; gemini messages
# carry a tokens summary. JSONL files are append-only, so a message id can repeat.
# ---------------------------------------------------------------------------

def default_gemini_dir() -> Path:
    return Path.home() / ".gemini"


def _gemini_messages(path: Path) -> Optional[Tuple[str, List[dict]]]:
    session = path.stem
    if path.suffix == ".json":
        try:
            with open(path, "r", encoding="utf-8", errors="replace") as handle:
                data = json.load(handle)
        except (OSError, ValueError):
            return None
        if not isinstance(data, dict) or not isinstance(data.get("messages"), list):
            return None
        session = str(data.get("sessionId") or session)
        return session, [m for m in data["messages"] if isinstance(m, dict)]
    lines = _json_lines(path)
    if lines is None:
        return None
    by_id: Dict[str, dict] = {}
    order: List[str] = []
    for record in lines:
        if isinstance(record.get("sessionId"), str) and "type" not in record:
            session = record["sessionId"]
            continue
        message_id = record.get("id")
        if not isinstance(message_id, str) or "type" not in record:
            continue
        if message_id not in by_id:
            order.append(message_id)
            by_id[message_id] = dict(record)
        else:
            by_id[message_id].update(record)  # later lines update the same message
    return session, [by_id[i] for i in order]


def collect_gemini(gemini_dir: Path, now: datetime) -> ProviderUsage:
    """Gemini usage on this computer: Gemini CLI chats plus Antigravity (agy) conversations."""
    window = _Window(now)
    acc = _Accumulator(ProviderUsage("gemini"))
    root = Path(gemini_dir) / "tmp"
    agy_dirs = [Path(gemini_dir) / name / "conversations" for name in _AGY_ROOTS]
    acc.usage.has_data = root.is_dir() or any(d.is_dir() for d in agy_dirs)
    _collect_antigravity(agy_dirs, window, acc)
    patterns = [str(root / "*" / "chats" / "**" / "*.json"),
                str(root / "*" / "chats" / "**" / "*.jsonl")]
    for path in _recent_files(patterns, window):
        parsed = _gemini_messages(path)
        if parsed is None:
            acc.usage.files_skipped += 1
            continue
        acc.usage.files_scanned += 1
        session, messages = parsed
        for message in messages:
            if message.get("type") != "gemini":
                continue
            tokens = message.get("tokens")
            if not isinstance(tokens, dict):
                continue
            ts = parse_timestamp(message.get("timestamp"))
            day = window.day_index(ts)
            if day is None:
                continue
            input_tokens = _int(tokens.get("input"))
            output_tokens = _int(tokens.get("output")) + _int(tokens.get("thoughts"))
            total = _int(tokens.get("total")) or (
                input_tokens + output_tokens + _int(tokens.get("tool")))
            model = message.get("model") if isinstance(message.get("model"), str) else ""
            acc.add(day, ts, session, model, total, input_tokens, output_tokens)
    return acc.finish()


# ---------------------------------------------------------------------------
# Antigravity (agy): ~/.gemini/antigravity{,-ide}/conversations/<conversation>.db.
# Each SQLite database has a gen_metadata row per model call, protobuf-encoded:
#   1.4  usage   {2: uncached input, 5: cached input, 3: output (= 9 thinking + 10 reply)}
#   1.19 model name
#   2    packed indices of the steps that call produced
# and steps.metadata field 1.1 holds each step's creation time in Unix seconds.
# The format is not documented, so anything that does not decode is skipped.
# ---------------------------------------------------------------------------

_AGY_ROOTS = ("antigravity", "antigravity-ide")
_PbField = Tuple[int, int, object]


def _pb_varint(buf: bytes, i: int) -> Tuple[int, int]:
    result = shift = 0
    while True:
        if i >= len(buf) or shift > 63:
            raise ValueError("truncated varint")
        byte = buf[i]
        i += 1
        result |= (byte & 0x7F) << shift
        shift += 7
        if byte < 0x80:
            return result, i


def _pb_fields(buf) -> Optional[List[_PbField]]:
    if not isinstance(buf, (bytes, bytearray)):
        return None
    fields: List[_PbField] = []
    i = 0
    try:
        while i < len(buf):
            key, i = _pb_varint(buf, i)
            number, wire = key >> 3, key & 7
            if number == 0:
                return None
            if wire == 0:
                value, i = _pb_varint(buf, i)
            elif wire == 2:
                size, i = _pb_varint(buf, i)
                if i + size > len(buf):
                    return None
                value, i = bytes(buf[i:i + size]), i + size
            elif wire in (1, 5):
                width = 8 if wire == 1 else 4
                value, i = bytes(buf[i:i + width]), i + width
            else:
                return None
            fields.append((number, wire, value))
    except ValueError:
        return None
    return fields if i == len(buf) else None


def _pb_get(buf, *path: int):
    """Value of the first field along path (sub-messages for all but the last), or None."""
    value = buf
    for number in path:
        fields = _pb_fields(value)
        if fields is None:
            return None
        value = next((v for n, _, v in fields if n == number), None)
        if value is None:
            return None
    return value


def _pb_int(buf, *path: int) -> int:
    value = _pb_get(buf, *path)
    return value if isinstance(value, int) else 0


def _pb_packed(buf) -> List[int]:
    values: List[int] = []
    i = 0
    try:
        while isinstance(buf, (bytes, bytearray)) and i < len(buf):
            value, i = _pb_varint(buf, i)
            values.append(value)
    except ValueError:
        return []
    return values


def _agy_rows(path: Path) -> Optional[Tuple[Dict[int, int], List[bytes]]]:
    """Step timestamps and gen_metadata blobs, read without writing to the database."""
    try:
        con = sqlite3.connect(path.resolve().as_uri() + "?mode=ro", uri=True, timeout=1)
    except sqlite3.Error:
        return None
    try:
        step_times: Dict[int, int] = {}
        for idx, metadata in con.execute("SELECT idx, metadata FROM steps"):
            seconds = _pb_int(metadata, 1, 1)
            if isinstance(idx, int) and seconds > 0:
                step_times[idx] = seconds
        gens = [row[0] for row in con.execute("SELECT data FROM gen_metadata ORDER BY idx")]
        return step_times, gens
    except sqlite3.Error:
        return None  # the app may be migrating or holding a write lock
    finally:
        con.close()


def _agy_mtime(path: Path) -> float:
    """Latest write time; an open database receives new rows in its -wal file first."""
    times = []
    for candidate in (path, path.with_name(path.name + "-wal")):
        try:
            times.append(candidate.stat().st_mtime)
        except OSError:
            pass
    return max(times, default=0.0)


def _collect_antigravity(dirs: Iterable[Path], window: _Window, acc: _Accumulator) -> None:
    cutoff = window.cutoff.timestamp()
    newest: Dict[str, Tuple[float, Path]] = {}
    for d in dirs:
        for name in glob.iglob(str(Path(d) / "*.db")):
            path = Path(name)
            mtime = _agy_mtime(path)
            if mtime < cutoff or not path.is_file():
                continue
            if path.stem not in newest or mtime > newest[path.stem][0]:
                newest[path.stem] = (mtime, path)
    for session, (_, path) in sorted(newest.items()):
        rows = _agy_rows(path)
        if rows is None:
            acc.usage.files_skipped += 1
            continue
        acc.usage.files_scanned += 1
        step_times, gens = rows
        for data in gens:
            usage = _pb_get(data, 1, 4)
            if not isinstance(usage, bytes):
                continue  # a call that was cancelled or is still running
            steps = [step_times[i] for i in _pb_packed(_pb_get(data, 2)) if i in step_times]
            if not steps:
                continue
            ts = datetime.fromtimestamp(min(steps), tz=timezone.utc)
            day = window.day_index(ts)
            if day is None:
                continue
            input_tokens = _pb_int(usage, 2) + _pb_int(usage, 5)
            output_tokens = _pb_int(usage, 3)
            model = _pb_get(data, 1, 19)
            model = model.decode("ascii", "replace") if isinstance(model, bytes) else ""
            acc.add(day, ts, session, model, input_tokens + output_tokens,
                    input_tokens, output_tokens)


COLLECTORS: Dict[str, Callable[..., ProviderUsage]] = {
    "claude": collect_claude,
    "codex": collect_codex,
    "gemini": collect_gemini,
}
