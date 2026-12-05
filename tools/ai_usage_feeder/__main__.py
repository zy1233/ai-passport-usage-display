"""Summarise local AI CLI usage and push it to the AI Passport usage display.

    python3 -m tools.ai_usage_feeder --dry-run          # print, send nothing
    python3 -m tools.ai_usage_feeder --once             # send one snapshot over BLE
    python3 -m tools.ai_usage_feeder --interval 300     # keep the display updated
"""

from __future__ import annotations

import argparse
import sys
import time
from datetime import datetime
from pathlib import Path
from typing import Dict, List, Optional

from . import collectors
from .snapshot import PROVIDER_LABELS, PROVIDERS, ProviderUsage, Snapshot, encode_snapshot


def build_snapshot(args: argparse.Namespace, now: Optional[datetime] = None) -> Snapshot:
    now = now or datetime.now().astimezone()
    claude_dirs = [Path(p).expanduser() for p in args.claude_dir] if args.claude_dir \
        else collectors.default_claude_dirs()
    codex_dir = Path(args.codex_dir).expanduser() if args.codex_dir \
        else collectors.default_codex_dir()
    gemini_dir = Path(args.gemini_dir).expanduser() if args.gemini_dir \
        else collectors.default_gemini_dir()

    providers: Dict[str, ProviderUsage] = {}
    for name in PROVIDERS:
        if name not in args.providers:
            continue
        if name == "claude":
            providers[name] = collectors.collect_claude(claude_dirs, now)
        elif name == "codex":
            providers[name] = collectors.collect_codex(codex_dir, now)
        else:
            providers[name] = collectors.collect_gemini(gemini_dir, now)
    offset = now.utcoffset()
    return Snapshot(
        generated_unix=int(now.timestamp()),
        utc_offset_min=int(offset.total_seconds() // 60) if offset else 0,
        providers=providers,
    )


def _fmt(n: int) -> str:
    for unit, suffix in ((10**9, "B"), (10**6, "M"), (10**3, "K")):
        if n >= unit:
            return f"{n / unit:.1f}{suffix}"
    return str(n)


def describe(snapshot: Snapshot) -> str:
    lines: List[str] = []
    for name in PROVIDERS:
        u = snapshot.providers.get(name)
        if u is None:
            continue
        label = PROVIDER_LABELS[name]
        if not u.has_data:
            lines.append(f"{label:12} no local data directory found")
            continue
        text = (f"{label:12} today {_fmt(u.today_total):>7} "
                f"(in {_fmt(u.today_input)}, out {_fmt(u.today_output)}), "
                f"7d {_fmt(u.week_total)}, sessions {u.sessions_today}")
        if u.model:
            text += f", model {u.model}"
        for tag, limit in (("primary", u.primary), ("secondary", u.secondary)):
            if limit:
                text += (f", {tag} limit {limit.used_percent:.0f}% of "
                         f"{limit.window_minutes}m window")
        if u.files_skipped:
            text += f" [{u.files_skipped} unreadable file(s) skipped]"
        lines.append(text)
    return "\n".join(lines)


def parse_args(argv: Optional[List[str]] = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(prog="ai_usage_feeder", description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--dry-run", action="store_true",
                      help="print the summary and encoded size; do not use Bluetooth")
    mode.add_argument("--once", action="store_true", help="send a single snapshot and exit")
    parser.add_argument("--interval", type=int, default=300,
                        help="seconds between snapshots in continuous mode (default 300)")
    parser.add_argument("--device", help="BLE address/identifier; default: scan by service")
    parser.add_argument("--providers", default=",".join(PROVIDERS),
                        help="comma-separated subset of claude,codex,gemini")
    parser.add_argument("--claude-dir", action="append",
                        help="Claude Code config dir (repeatable; default: CLAUDE_CONFIG_DIR "
                             "or ~/.config/claude and ~/.claude)")
    parser.add_argument("--codex-dir", help="Codex home (default: CODEX_HOME or ~/.codex)")
    parser.add_argument("--gemini-dir", help="Gemini home with CLI chats and Antigravity data (default: ~/.gemini)")
    args = parser.parse_args(argv)
    args.providers = [p.strip() for p in args.providers.split(",") if p.strip()]
    unknown = sorted(set(args.providers) - set(PROVIDERS))
    if unknown:
        parser.error(f"unknown provider(s): {', '.join(unknown)}")
    if args.interval < 30:
        parser.error("--interval must be at least 30 seconds")
    return args


def main(argv: Optional[List[str]] = None) -> int:
    args = parse_args(argv)
    transfer_id = int(time.time()) & 0xFF
    while True:
        snapshot = build_snapshot(args)
        payload = encode_snapshot(snapshot)
        print(describe(snapshot), flush=True)
        if args.dry_run:
            print(f"encoded snapshot: {len(payload)} bytes (not sent)")
            return 0
        from .ble_sender import SendError, send_blocking

        try:
            address = send_blocking(payload, transfer_id, args.device)
            print(f"sent {len(payload)} bytes to {address}", flush=True)
        except SendError as error:
            print(f"send failed: {error}", file=sys.stderr, flush=True)
            if args.once:
                return 1
        except Exception as error:  # BLE stacks raise backend-specific errors
            print(f"send failed: {type(error).__name__}: {error}", file=sys.stderr, flush=True)
            if args.once:
                return 1
        if args.once:
            return 0
        transfer_id = (transfer_id + 1) & 0xFF
        time.sleep(args.interval)


if __name__ == "__main__":
    sys.exit(main())
