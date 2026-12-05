#!/usr/bin/env python3
"""Host tests for tools/ai_usage_feeder using synthetic CLI logs (no real user data)."""

from __future__ import annotations

import json
import os
import re
import sqlite3
import sys
import tempfile
import unittest
from datetime import datetime, timedelta, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from tools.ai_usage_feeder import collectors  # noqa: E402
from tools.ai_usage_feeder.__main__ import describe, main  # noqa: E402
from tools.ai_usage_feeder.snapshot import (  # noqa: E402
    FRAME_HEADER_SIZE, Limit, ProviderUsage, Snapshot, encode_snapshot, frames,
)

TZ = timezone(timedelta(hours=8))
NOW = datetime(2026, 12, 5, 15, 0, tzinfo=TZ)


def iso(dt: datetime) -> str:
    return dt.astimezone(timezone.utc).isoformat().replace("+00:00", "Z")


def write_jsonl(path: Path, records) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("".join(json.dumps(r) + "\n" for r in records), encoding="utf-8")


def pb_varint(value: int) -> bytes:
    out = bytearray()
    while True:
        byte = value & 0x7F
        value >>= 7
        out.append(byte | (0x80 if value else 0))
        if not value:
            return bytes(out)


def pb(*fields) -> bytes:
    """Minimal protobuf encoder: (number, int) -> varint, (number, bytes|str) -> length."""
    out = bytearray()
    for number, value in fields:
        if isinstance(value, int):
            out += pb_varint(number << 3) + pb_varint(value)
        else:
            raw = value.encode() if isinstance(value, str) else value
            out += pb_varint(number << 3 | 2) + pb_varint(len(raw)) + raw
    return bytes(out)


def write_agy_db(path: Path, steps, gens) -> None:
    """Synthetic Antigravity conversation: steps {idx: unix}, gens [(step idxs, usage, model)]."""
    path.parent.mkdir(parents=True, exist_ok=True)
    con = sqlite3.connect(path)
    con.execute("CREATE TABLE steps (idx integer PRIMARY KEY, step_type integer, metadata blob)")
    con.execute("CREATE TABLE gen_metadata (idx integer PRIMARY KEY, data blob)")
    for idx, unix in steps.items():
        con.execute("INSERT INTO steps VALUES (?, 15, ?)", (idx, pb((1, pb((1, unix), (2, 5))))))
    for idx, (step_idxs, usage, model) in enumerate(gens):
        inner = [(3, 1535)]
        if usage is not None:
            inner.append((4, pb(*usage)))
        if model:
            inner.append((19, model))
        data = pb((2, b"".join(pb_varint(i) for i in step_idxs)),
                  (4, "00000000-0000-0000-0000-000000000000"), (1, pb(*inner)))
        con.execute("INSERT INTO gen_metadata VALUES (?, ?)", (idx, data))
    con.commit()
    con.close()


def golden_hex() -> str:
    source = (ROOT / "tests" / "test_usage_proto.c").read_text(encoding="utf-8")
    block = source.split("GOLDEN_SNAPSHOT_HEX[] =", 1)[1].split(";", 1)[0]
    return "".join(re.findall(r'"([0-9a-f]+)"', block))


class SnapshotEncodingTest(unittest.TestCase):
    def test_matches_c_golden_snapshot(self) -> None:
        snapshot = Snapshot(1764900000, 480, {
            "claude": ProviderUsage(
                "claude", True, 5_012_345, 4_965_000, 47_345,
                [1_000_000, 0, 2_000_000, 3_000_000, 0, 12_500_000, 5_012_345],
                3, "claude-opus-5-5"),
            "codex": ProviderUsage(
                "codex", True, 812_000, 790_000, 22_000,
                [0, 0, 0, 0, 0, 400_000, 812_000], 1, "gpt-5.5-codex",
                Limit(34.4, 300, 7980), Limit(12.0, 10080, 360000)),
            "gemini": ProviderUsage("gemini", False),
        })
        self.assertEqual(encode_snapshot(snapshot).hex(), golden_hex())

    def test_expired_limit_and_non_ascii_model(self) -> None:
        usage = ProviderUsage("codex", True, model="模型-x", primary=Limit(50, 300, 0))
        data = encode_snapshot(Snapshot(0, 0, {"codex": usage}))
        self.assertEqual(len(data), 16 + 96)
        record = data[16:]
        self.assertEqual(record[1], 0x01)            # limit dropped: reset already passed
        self.assertEqual(record[64], 0xFF)
        self.assertEqual(record[78:84], b"??-x\0\0")

    def test_frames_split_and_cover_payload(self) -> None:
        payload = bytes(range(256)) + bytes(48)
        parts = frames(payload, 0x1FF, 200)
        self.assertEqual(len(parts), 2)
        self.assertTrue(all(len(p) <= 200 for p in parts))
        self.assertEqual(parts[0][:6], bytes([0xA5, 0xFF, 0, 0, 48, 1]))
        self.assertEqual(parts[1][2:4], (194).to_bytes(2, "little"))
        self.assertEqual(b"".join(p[FRAME_HEADER_SIZE:] for p in parts), payload)
        with self.assertRaises(ValueError):
            frames(bytes(513), 0, 200)
        with self.assertRaises(ValueError):
            frames(b"x", 0, FRAME_HEADER_SIZE)


class ClaudeCollectorTest(unittest.TestCase):
    def test_dedupes_streamed_lines_and_buckets_local_days(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            usage = {"input_tokens": 10, "cache_creation_input_tokens": 100,
                     "cache_read_input_tokens": 1000, "output_tokens": 5}

            def entry(msg_id, req, when, session="s1", model="claude-opus-5-5"):
                return {"type": "assistant", "sessionId": session, "requestId": req,
                        "timestamp": iso(when),
                        "message": {"id": msg_id, "model": model, "usage": usage,
                                    "content": [{"type": "text", "text": "secret prompt"}]}}

            write_jsonl(base / "projects" / "p" / "a.jsonl", [
                {"type": "user", "message": {"content": "hello"}},
                entry("m1", "r1", NOW - timedelta(hours=1)),
                entry("m1", "r1", NOW - timedelta(hours=1)),   # streamed duplicate
                entry("m2", "r2", NOW - timedelta(hours=2), session="s2",
                      model="claude-sonnet-5-5"),
                # 2026-12-04 23:30 local is yesterday even though it is the 4th in UTC too
                entry("m3", "r3", datetime(2026, 12, 4, 23, 30, tzinfo=TZ)),
                entry("m4", "r4", NOW - timedelta(days=9)),    # outside the window
                entry("m5", "r5", NOW - timedelta(minutes=5), model="<synthetic>"),
            ])
            (base / "projects" / "p" / "broken.jsonl").write_text("{not json\n")
            result = collectors.collect_claude([base], NOW)

        self.assertTrue(result.has_data)
        self.assertEqual(result.today_total, 3 * 1115)
        self.assertEqual(result.today_input, 3 * 1110)
        self.assertEqual(result.today_output, 3 * 5)
        self.assertEqual(result.daily[5], 1115)
        self.assertEqual(result.week_total, 4 * 1115)
        self.assertEqual(result.sessions_today, 2)
        self.assertEqual(result.model, "claude-opus-5-5")

    def test_missing_directory(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            result = collectors.collect_claude([Path(tmp) / "absent"], NOW)
        self.assertFalse(result.has_data)
        self.assertEqual(result.week_total, 0)


class CodexCollectorTest(unittest.TestCase):
    @staticmethod
    def token_event(when, total_in, total_out, last_in, last_out, limits=None):
        return {"type": "event_msg", "timestamp": iso(when), "payload": {
            "type": "token_count",
            "info": {
                "total_token_usage": {"input_tokens": total_in, "output_tokens": total_out,
                                      "total_tokens": total_in + total_out},
                "last_token_usage": {"input_tokens": last_in, "output_tokens": last_out,
                                     "total_tokens": last_in + last_out},
            },
            "rate_limits": limits,
        }}

    def test_cumulative_totals_and_latest_rate_limits(self) -> None:
        reset_at = int((NOW + timedelta(hours=2)).timestamp())
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp)
            t0 = NOW - timedelta(hours=3)
            write_jsonl(home / "sessions" / "2026" / "12" / "05" / "rollout-a.jsonl", [
                {"type": "session_meta", "timestamp": iso(t0), "payload": {"id": "sess-a"}},
                {"type": "turn_context", "timestamp": iso(t0), "payload": {"model": "gpt-x"}},
                self.token_event(t0, 100, 10, 100, 10, {
                    "primary": {"used_percent": 10.0, "window_minutes": 300,
                                "resets_at": reset_at}}),
                # repeated event with unchanged totals must not double count
                self.token_event(t0 + timedelta(seconds=1), 100, 10, 100, 10),
                {"type": "token_usage_record", "timestamp": iso(t0), "payload": {}},
                self.token_event(t0 + timedelta(minutes=5), 300, 30, 200, 20, {
                    "primary": {"used_percent": 42.4, "window_minutes": 300,
                                "resets_at": reset_at},
                    "secondary": {"used_percent": 7.0, "window_minutes": 10080,
                                  "resets_in_seconds": 3600}}),
                {"type": "event_msg", "timestamp": iso(t0), "payload": {
                    "type": "token_count", "info": None, "rate_limits": None}},
            ])
            # an older session from yesterday whose secondary window already reset
            write_jsonl(home / "archived_sessions" / "rollout-b.jsonl", [
                self.token_event(NOW - timedelta(days=1), 50, 5, 50, 5, {
                    "primary": {"used_percent": 99.0, "window_minutes": 300,
                                "resets_at": int((NOW - timedelta(hours=1)).timestamp())}}),
            ])
            result = collectors.collect_codex(home, NOW)

        self.assertTrue(result.has_data)
        self.assertEqual(result.today_total, 330)
        self.assertEqual((result.today_input, result.today_output), (300, 30))
        self.assertEqual(result.daily[5], 55)
        self.assertEqual(result.sessions_today, 1)
        self.assertEqual(result.model, "gpt-x")
        self.assertAlmostEqual(result.primary.used_percent, 42.4)
        self.assertEqual(result.primary.window_minutes, 300)
        self.assertEqual(result.primary.reset_seconds, 7200)
        # resets_in_seconds counts from the event: 3h ago + 5m + 1h is already past
        self.assertIsNone(result.secondary)


class GeminiCollectorTest(unittest.TestCase):
    def test_json_and_append_only_jsonl_sessions(self) -> None:
        tokens = {"input": 1000, "output": 50, "cached": 400, "thoughts": 20,
                  "tool": 0, "total": 1070}
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp)
            chats = home / "tmp" / "abc123" / "chats"
            chats.mkdir(parents=True)
            (chats / "session-2026-12-05T01-00-aaaa.json").write_text(json.dumps({
                "sessionId": "legacy", "messages": [
                    {"id": "u1", "type": "user", "timestamp": iso(NOW), "content": "hi"},
                    {"id": "g1", "type": "gemini", "timestamp": iso(NOW - timedelta(hours=1)),
                     "model": "gemini-3-pro", "tokens": tokens, "content": "answer"},
                ]}), encoding="utf-8")
            write_jsonl(chats / "session-2026-12-05T02-00-bbbb.jsonl", [
                {"sessionId": "new", "projectHash": "abc123"},
                {"id": "g2", "type": "gemini", "timestamp": iso(NOW - timedelta(minutes=9)),
                 "model": "gemini-3-flash", "content": "partial"},
                {"id": "g2", "type": "gemini", "tokens": {"input": 10, "output": 2,
                                                          "total": 12}},
                {"id": "g3", "type": "gemini",
                 "timestamp": iso(NOW - timedelta(days=2)), "tokens": tokens},
            ])
            result = collectors.collect_gemini(home, NOW)

        self.assertTrue(result.has_data)
        self.assertEqual(result.today_total, 1070 + 12)
        self.assertEqual(result.today_input, 1010)
        self.assertEqual(result.today_output, 72)
        self.assertEqual(result.daily[4], 1070)
        self.assertEqual(result.sessions_today, 2)
        self.assertEqual(result.model, "gemini-3-pro")


class AntigravityCollectorTest(unittest.TestCase):
    def test_conversation_databases(self) -> None:
        today = int((NOW - timedelta(hours=2)).timestamp())
        earlier = int((NOW - timedelta(days=3)).timestamp())
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp)
            write_agy_db(home / "antigravity" / "conversations" / "conv-a.db",
                         {1: today, 2: today + 5, 3: earlier},
                         [
                             # uncached 1000 + cached 4000 in, 300 out (250 thinking + 50 reply)
                             ([1, 2], [(1, 1535), (2, 1000), (3, 300), (5, 4000),
                                       (9, 250), (10, 50)], "gemini-4-neon"),
                             ([3], [(2, 70), (3, 30)], "gemini-4-neon"),
                             ([200], [(2, 9), (3, 9)], "gemini-4-neon"),  # unknown step
                             ([], None, ""),                            # cancelled call
                         ])
            # The IDE copy of a conversation is counted once.
            write_agy_db(home / "antigravity-ide" / "conversations" / "conv-a.db",
                         {1: today}, [([1], [(2, 5), (3, 5)], "old")])
            for root, mtime in (("antigravity", today + 600), ("antigravity-ide", today)):
                os.utime(home / root / "conversations" / "conv-a.db", (mtime, mtime))
            write_agy_db(home / "antigravity" / "conversations" / "conv-b.db",
                         {1: today + 60}, [([1], [(2, 200), (3, 100)], "gemini-4-flash")])
            (home / "antigravity" / "conversations" / "broken.db").write_bytes(b"not sqlite")
            result = collectors.collect_gemini(home, NOW)

        self.assertTrue(result.has_data)
        self.assertEqual(result.today_total, 5300 + 300)
        self.assertEqual(result.today_input, 5000 + 200)
        self.assertEqual(result.today_output, 300 + 100)
        self.assertEqual(result.daily[3], 100)
        self.assertEqual(result.sessions_today, 2)
        self.assertEqual(result.model, "gemini-4-neon")
        self.assertEqual(result.files_skipped, 1)

    def test_protobuf_reader_rejects_truncated_data(self) -> None:
        self.assertIsNone(collectors._pb_fields(b"\x0a\x05ab"))
        self.assertEqual(collectors._pb_int(pb((1, pb((1, 42)))), 1, 1), 42)
        self.assertEqual(collectors._pb_packed(b"\x01\x96\x01"), [1, 150])


class CommandLineTest(unittest.TestCase):
    def test_dry_run_never_imports_bleak(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            argv = ["--dry-run", "--claude-dir", tmp, "--codex-dir", tmp, "--gemini-dir", tmp]
            sys.modules.pop("tools.ai_usage_feeder.ble_sender", None)
            stdout = sys.stdout
            try:
                with open(os.devnull, "w") as sink:
                    sys.stdout = sink
                    self.assertEqual(main(argv), 0)
            finally:
                sys.stdout = stdout
            self.assertNotIn("bleak", sys.modules)

    def test_describe_marks_missing_cli(self) -> None:
        text = describe(Snapshot(0, 0, {"gemini": ProviderUsage("gemini", False)}))
        self.assertIn("no local data", text)


if __name__ == "__main__":
    unittest.main()
