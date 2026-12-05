<p align="right">
  <a href="README.zh_CN.md">简体中文</a> · <strong>English</strong>
</p>

# AI Usage Display

This firmware turns the AI Passport into a desk display for the usage of three AI coding
CLIs: **Claude Code**, **Codex CLI**, and **Gemini** (Gemini CLI and Antigravity). A small feeder script on your
computer reads the usage records each CLI already writes to local disk, reduces them to a
handful of numbers, and sends that summary to the device over Bluetooth LE.

```text
~/.claude/projects/**/*.jsonl ─┐
~/.codex/sessions/**/*.jsonl  ─┼─> ai_usage_feeder (your computer) ──BLE──> AI Passport
~/.gemini/tmp/*/chats/*       ─┤     aggregate numbers only              display only
~/.gemini/antigravity*/conversations/*.db ─┘
```

## Terms-of-service boundary

The design deliberately avoids the patterns that the providers' terms restrict:

- **No credentials are used or moved.** The feeder never opens `~/.claude/.credentials.json`,
  `~/.codex/auth.json`, `~/.gemini/oauth_creds.json`, API keys, or browser cookies. The
  device stores no account data at all.
- **No requests to the services.** Nothing calls the Anthropic, OpenAI, or Google APIs, web
  apps, or undocumented endpoints, and nothing scrapes `claude.ai`, `chatgpt.com`, or
  Google pages. Subscription OAuth tokens are never reused outside their official clients.
- **Only your own local files.** The feeder reads session logs that the official CLIs write
  for the signed-in user on the same computer, the same way you could open them yourself.
  Antigravity conversation databases are opened read-only (SQLite `mode=ro`), and only the
  token-count, model-name, and timestamp fields are decoded.
- **Only aggregate numbers leave the computer.** Token counts, session counts, model names,
  and the Codex CLI's own rate-limit snapshot are sent. Prompts, responses, file paths, and
  project names are never sent; prompt and response text is not kept in memory beyond
  parsing a line.

You remain responsible for your own accounts. If a provider changes its local log format or
terms, review this tool before continuing to use it.

## What is shown

| Field | Claude Code | Codex CLI | Gemini (CLI + Antigravity) |
| --- | --- | --- | --- |
| Today / last 7 days | input + cache write + cache read + output tokens | `total_tokens` deltas from `token_count` events | CLI: `tokens.total` of each `gemini` message; Antigravity: input + cached input + output of each generation |
| In / Out | input incl. cache / output | input incl. cached / output incl. reasoning | input incl. cached / output incl. thoughts |
| Sessions today | distinct `sessionId` | rollout files with usage today | CLI session files and Antigravity conversations with usage today |
| Plan limits | not available locally | primary and secondary windows recorded by the CLI | not available locally |

Antigravity's conversation database format is not documented. The feeder decodes it on a
best-effort basis: an unreadable or changed file is skipped and counted, never guessed. If
a future Antigravity release changes the format, its usage may disappear from the Gemini
slot until the collector is updated. A conversation found in both `antigravity` and
`antigravity-ide` is counted once.

Days are the computer's local calendar days. The numbers describe CLI use on that computer
only. They are not billing figures and do not include the web or desktop apps, other
computers, or direct API use. Claude and Gemini plan quotas are not shown because no
official local source records them, and fetching them would require the restricted
patterns above.

## Set up the computer

The feeder uses only the Python standard library to read logs. Bluetooth sending needs
[`bleak`](https://pypi.org/project/bleak/):

```bash
python3 -m pip install -r tools/ai_usage_feeder/requirements.txt
```

Check what would be sent, without Bluetooth:

```bash
python3 -m tools.ai_usage_feeder --dry-run
```

Send once, or keep the display updated every five minutes (run from the repository root):

```bash
python3 -m tools.ai_usage_feeder --once
python3 -m tools.ai_usage_feeder --interval 300
```

Useful options: `--providers claude,codex` to limit the sources, `--device <address>` to
skip scanning, and `--claude-dir`, `--codex-dir`, `--gemini-dir` for non-default homes.
`CLAUDE_CONFIG_DIR` and `CODEX_HOME` are honoured. On macOS, allow Bluetooth access for the
terminal application the first time it asks. Run the sending modes from a terminal
application such as Terminal or iTerm: when an app that has no Bluetooth permission
declaration launches the feeder (some IDEs and agent apps), macOS terminates Python with
exit code 134 and a TCC crash report instead of asking. `--dry-run` never touches
Bluetooth and works anywhere. Python 3.14 or newer also reads archived
Codex sessions compressed with zstd; older versions skip those files and say so.

## Use the device

The device advertises as `AI Usage Passport` and accepts one connection at a time.

| Key | Action |
| --- | --- |
| UP / DOWN | Previous / next page: Overview, Claude, Codex, Gemini (double-click jumps two) |
| OK | Back to the overview |
| OK hold | Screen off |
| Any key while dimmed or off | Wake the screen only |

The interface is in Simplified Chinese. Its Chinese glyphs come from a Source Han Sans SC
subset generated for this application; see the [assets README](../../assets/README.md#ai-usage-display-subsets).

The screen dims after one minute without a key press and turns off after ten minutes;
new data does not wake it. The overview footer shows when the last snapshot arrived and
turns yellow when it is older than two hours. The battery level is shown at the top right
when the fuel gauge is available.

## Wire format (v1)

Each GATT write to characteristic `7a1e0002-5c3b-4b8e-9d55-2f3c6a9e41b0` (service
`7a1e0001-…`) is one frame: `A5`, transfer id, payload offset (u16 LE), payload length
(u16 LE), then data. Frames arrive in order; offset 0 starts a new transfer.

The payload is a 16-byte header (`AIU1`, version 1, provider count, generation time,
UTC offset in minutes) followed by one 96-byte record per provider: id, flags, today's
sessions, today's total/input/output and 7-day total (u64), seven daily kilo-token values
(u32, last is today), primary/secondary limit percent, window minutes and seconds to reset,
and an 18-byte ASCII model name. `main/usage_proto.c` is the decoder;
`tools/ai_usage_feeder/snapshot.py` is the encoder, and `tests/test_usage_proto.c` holds a
golden snapshot both sides are tested against.

The link is unencrypted and unauthenticated so it works without pairing. A nearby BLE
device could therefore read or replace the displayed numbers; it cannot reach your
computer's files or accounts through this channel.
