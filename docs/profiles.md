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
| `--compact-between` | Trigger compaction between multiple `--prompt` turns. |
| `--replay <file\|->` | Replay a raw protocol message offline (`-` reads stdin). |
| `--finish <complete\|length\|unknown>` | Finish reason simulated during `--replay`. |
| `--base-url <url>`, `--api-key <key>` | Override active provider endpoint / API key. |
| `--model <id>`, `--effort <off\|low\|medium\|high>` | Override primary model ID or reasoning effort. |
| `--model-explore <id>`, `--model-work <id>`, `--model-review <id>`, `--model-title <id>` | Optional per-role model overrides for `explore`/`work`/`review` subagents and automatic session titles (works for both OpenAI-compatible providers and Gladius). |
| `--gladius` | Use Gladius native Arena.ai API backend (auto-starts managed `gladius serve` if no `--base-url` is given, forces `&thoughts` protocol). |
| `--gladius-bin <path>`, `--gladius-account <id>` | Override `gladius` executable path or pin a specific Arena.ai account ID. |
| `--memory` | Use an ephemeral in-memory SQLite database instead of persisting to disk. |
| `--no-motion` | Disable TUI animations. |
| `--no-auto-title` / `--auto-title` | Disable or enable automatic LLM session title generation. |
| `--verbose` | Print step status lines, token counts, and cache hit metrics to stderr. |
| `--print-prompt` | Print the dynamically composed system prompt for the active profile and exit. |

### Profile Flags

| Flag | Description |
| --- | --- |
| `--profile <path.ini>` | Load a composable profile definition from an INI file. |
| `--name <name>` | Override the agent's display name (default: `Colosseum`). |
| `--role <desc>` | Override the agent's role description (default: `a coding agent harness`). |
| `--packs <csv>` | Comma-separated command packs: `all`, `none`, `core`, `fs`, `exec`, `web`, `vision`, `subagents`, `skills`. |
| `--enable <csv>` / `--disable <csv>` | Toggle individual commands (e.g. `--disable web,fetch --enable read`). |
| `--no-thoughts` / `--with-thoughts` | Disable (default) or enable protocol `&thoughts`. |
| `--no-status`, `--no-say` | Disable `&status` progress markers or `&say` user reporting (ideal for silent autonomous workers). |

---

## Custom INI Profiles

Create any `.ini` file to define a stripped-down or domain-specific agent and inspect its composed prompt with `--print-prompt`:

```ini
[profile]
name = SupportBot
role = a customer-support triage agent
packs = none
thoughts = off
status = false
say = true
require_final_say = true
plan = false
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

For a silent background automation agent (no `&say`, no `&status`, no `&thoughts`):

```sh
./build/colo --print-prompt \
  --name TradeBot \
  --role "an automated execution agent" \
  --packs none \
  --no-thoughts --no-status --no-say
```

---

## Environment Variables

Used as fallbacks when a setting is not configured in `$XDG_CONFIG_HOME/colosseum/config.ini` or passed via CLI flags:

| Variable | Purpose |
| --- | --- |
| `COLOSSEUM_BASE_URL` / `OPENAI_BASE_URL` | Default OpenAI-compatible API base URL. |
| `COLOSSEUM_API_KEY` / `OPENAI_API_KEY` | Default API key. |
| `COLOSSEUM_MODEL` | Default primary model ID. |
| `COLOSSEUM_MODEL_EXPLORE`, `COLOSSEUM_MODEL_WORK`, `COLOSSEUM_MODEL_REVIEW`, `COLOSSEUM_MODEL_TITLE` | Optional per-role model overrides for subagents and auto-titling. |
| `COLOSSEUM_GLADIUS_BIN` / `GLADIUS_BIN` | Override path to the `gladius` binary. |
| `COLOSSEUM_GLADIUS_ACCOUNT` | Pin a specific Gladius account ID (otherwise round-robin). |
| `COLOSSEUM_EFFORT` | Default reasoning effort (`off`, `low`, `medium`, `high`). |
| `COLOSSEUM_REDUCED_MOTION` | If set, disables TUI animations. |
| `XDG_CONFIG_HOME` | Config & theme directory (default `~/.config/colosseum/`). |
| `XDG_STATE_HOME` | SQLite session database directory (default `~/.local/state/colosseum/`). |
