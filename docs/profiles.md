# Headless CLI & Composable Profiles

`colo` works both as an interactive TUI and as a scriptable headless runner. Every command pack and individual protocol block can be enabled, disabled, or replaced with custom commands to build specialized agents (CI fixers, triage bots, trading/ops workers, etc.) with dynamically composed system prompts.

---

## Headless Mode

```sh
# Single-prompt headless run (uses saved config or CLI/env overrides)
./build/colo --root . \
  --base-url https://api.openai.com/v1 \
  --model gpt-4.1-mini \
  --effort low \
  --prompt "Run the test suite and summarize any failures."

# Multiple sequential turns with compaction between them
./build/colo --root . --verbose --compact-between \
  --prompt "Audit src/ for memory leaks and note findings in .colosseum/sketchpad/audit.md" \
  --prompt "Fix the highest-severity issue from the sketchpad."

# Replay and validate a raw protocol transcript offline (no network)
printf '&status Checking\n&read README.md:1-5\n&end\n' |
  ./build/colo --memory --replay - --finish unknown
```

---

## CLI Reference

| Flag | Description |
| --- | --- |
| `--root <dir>` | Workspace root directory (default: `.`). |
| `--prompt <text>` | Run headlessly (repeatable for multi-turn scripts). |
| `--json` | Emit structured JSON output + token/cache stats for `--prompt`. |
| `--compact-between` | Trigger compaction between multiple `--prompt` turns. |
| `serve` / `--serve` | Start the local HTTP/SSE web UI + backend API (`--host`, `--port`, `--open`, `--api-only`, `--token`, `--cors`, `--web-dir`). |
| `web` / `--web` | Shortcut for `colo serve --open` (opens the local Web UI in the default browser). |
| `stdio` / `--stdio` | Run as a zero-port NDJSON stdin/stdout backend engine. |
| `--replay <file\|->` | Replay a raw protocol message offline (`-` reads stdin). |
| `--finish <complete\|length\|unknown>` | Finish reason simulated during `--replay`. |
| `--api <openai\|anthropic\|google>` | Explicitly select the wire protocol (auto-detected from `--base-url` for Anthropic and Google endpoints). |
| `--base-url <url>`, `--api-key <key>` | Override active provider endpoint / API key. |
| `--model <id>`, `--effort <off\|minimal\|low\|medium\|high\|xhigh\|max>` | Override primary model ID or reasoning effort. Supported levels depend on the model and endpoint. |
| `--model-explore <id>`, `--model-work <id>`, `--model-review <id>`, `--model-title <id>` | Optional per-role model overrides for `explore`/`work`/`review` subagents and automatic session titles. |
| `--memory` | Use an ephemeral in-memory SQLite database instead of persisting to disk. |
| `--no-motion` | Disable TUI animations. |
| `--no-auto-title` / `--auto-title` | Disable or enable automatic LLM session title generation. |
| `--verbose` | Print step status lines, token counts, and cache hit metrics to stderr. |
| `--print-prompt` | Print the dynamically composed system prompt for the active profile and exit. |

For DeepSeek V4.1 Flash and `deepseek-flash` on the OpenAI-compatible API, `--effort off` requests `reasoning_effort: "none"`. If the endpoint rejects it with HTTP 400/422, Colosseum retries with the catalog's reasoning toggle when available, then without the unsupported option. The endpoint controls the effective behavior. A zero `reasoning_tokens` counter can also mean the provider omitted the breakdown.

### Profile Flags

| Flag | Description |
| --- | --- |
| `--agent <name>` | Select agent (`coding`, `chat`, `custom`, or installed custom agent name). |
| `--no-workspace` | Omit `cwd:`/`temp:`/`git:` from `§env`, skip workspace `§ctx`/packs/agents/MCP, and disable FS REST routes in `colo-server` (HTTP `403`). |
| `--max-sessions <N>` | Cap concurrent pooled sessions in `colo-server` (default `64`, range `1..1024`). |
| `--profile <path.ini>` | Load a composable profile definition from an INI file. |
| `--name <name>` | Override the agent's display name (default: `Colosseum`). |
| `--role <desc>` | Override the agent's role description (default: `a coding agent harness`). |
| `--packs <csv>` | Comma-separated command packs: `all`, `none`, `core`, `fs`, `exec`, `web`, `vision`, `subagents`, `skills`, or any loaded custom pack name. |
| `--enable-pack <csv>` / `--disable-pack <csv>` | Selectively enable or disable built-in or custom packs by name. |
| `--pack-file <path.ini>` / `--pack-dir <dir>` | Load custom pack `.ini` files (repeatable); auto-loads `$XDG_CONFIG_HOME/colosseum/packs/*.ini` and `.colosseum/packs/*.ini` unless `--no-default-packs` is set. |
| `--enable <csv>` / `--disable <csv>` | Toggle individual commands (e.g. `--disable web,fetch --enable read`). |
| `--no-memo` / `--with-memo` | Disable or enable (default) protocol `&memo` checkpoint. |
| `--no-status`, `--no-say` | Disable `&status` progress markers or `&say` user reporting (ideal for silent autonomous workers). |

---

## Custom INI Profiles

Create any `.ini` file to define a stripped-down or domain-specific agent and inspect its composed prompt with `--print-prompt`:

```ini
[profile]
name = SupportBot
role = a customer-support triage agent
packs = none
memo = off
status = false
say = true
require_final_say = true
todo = false
ask = true
scratch = false
vision = none
parse = strict

[command.lookup_ticket]
signature = &lookup_ticket <ticket-id>
description = Fetch ticket history and customer tier.
header = true
body = false

[command.reply_ticket]
signature = &reply_ticket <ticket-id>
description = Body: final customer reply text.
header = true
body = true
```

Preview the generated prompt:

```sh
./build/colo --profile support.ini --print-prompt
```

For a silent background automation agent (no `&say`, no `&status`, no `&memo`):

```sh
./build/colo --print-prompt \
  --name TradeBot \
  --role "an automated execution agent" \
  --packs none \
  --no-memo --no-status --no-say
```

---

## Environment Variables

Used as fallbacks when a setting is not configured in `$XDG_CONFIG_HOME/colosseum/config.ini` or passed via CLI flags:

| Variable | Purpose |
| --- | --- |
| `COLOSSEUM_BASE_URL` / `OPENAI_BASE_URL` | Default OpenAI-compatible API base URL. |
| `COLOSSEUM_API_KEY` / `OPENAI_API_KEY` | Default OpenAI-compatible API key. |
| `ANTHROPIC_API_KEY` / `ANTHROPIC_BASE_URL` | Fallback Anthropic Messages API key & optional base URL. |
| `GEMINI_API_KEY` / `GOOGLE_API_KEY` / `GEMINI_BASE_URL` | Fallback Google Gemini API key & optional base URL. |
| `COLOSSEUM_MODEL` | Default primary model ID. |
| `COLOSSEUM_MODEL_EXPLORE`, `COLOSSEUM_MODEL_WORK`, `COLOSSEUM_MODEL_REVIEW`, `COLOSSEUM_MODEL_TITLE` | Optional per-role model overrides for subagents and auto-titling. |
| `COLOSSEUM_EFFORT` | Default reasoning effort (`off`, `low`, `medium`, `high`). |
| `COLOSSEUM_REDUCED_MOTION` | If set, disables TUI animations. |
| `XDG_CONFIG_HOME` | Config & theme directory (default `~/.config/colosseum/`). |
| `XDG_STATE_HOME` | SQLite session database directory (default `~/.local/state/colosseum/`). |
