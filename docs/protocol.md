# Colosseum v4.1 Protocol (rev. v8.0)

Colosseum replaces JSON tool-calling schemas with a plain-text, line-oriented `&` protocol designed for minimal token overhead, single-pass batch execution, and high KV-cache reuse.

---

## Wire Structure

Every assistant turn is a sequence of `&` blocks terminated by `&end`:

```text
&status Inspecting auth middleware
&read src/auth.c:1-120
&grep src/ mode=files
verify_token
&end
```

The harness executes the batch in order and replies with `§` sections (`§out`, `§err`, `§aborted`, `§subdone`, `§bgexit`, `§timer`, `§remind`, `§compact`).

Put `&memo` first when present. The default lenient parser tolerates a misplaced `&memo`, `&status`, or `&todo` before `&end` without reordering actions. Strict profiles enforce block order.

- **Completion gate:** Only turns that finish cleanly with `&end` execute (if truncated on `finish=length`, the last incomplete command is dropped and the rest is reported accurately).
- **Single-instance blocks:** each message may contain at most one `&memo`, `&status`, `&todo`, `&final`, and `&report`. Repeating one is a protocol error (`§err parse`) and the entire batch is rejected; after repeated violations the turn stops. Batch multiple action commands instead of spamming `&status`. `&say` and `&ask` may repeat (`&ask` is capped at 4).
- **Persistent `&memo`:** Enabled by default (`memo_protocol = true`; toggle with `/memo` or `--no-memo`). Record new facts, decisions or constraints needed on later turns in English, usually in 1–3 short lines. Keep code in the action blocks. Routine action batches can start with `&status` alone. Provider `reasoning_content` streams to the UI and is excluded from subsequent model requests. `/reasoning` controls display independently of `/memo`.
- **Checkpoint lifetime:** During a live turn, the next request includes `&memo` as part of the assistant's previous batch. When rebuilding a session from SQLite or compacting it, Colosseum includes up to five recent checkpoints in chronological order (3,500 bytes each, 8,192 bytes total before escaping). The session rebuild reads the latest 2,000 events and skips checkpoints in plain chat or when Memo is disabled. Provider reasoning is stored separately for display.
- **Coding workflow:** With editing and shell tools available, the built-in `coding` agent aims to act after a short analysis (under 300 tokens for well-specified edits), then use focused checks. The prompt explicitly allows deeper analysis for correctness, safety and ambiguity. This guidance sets no API limit and leaves `--effort`, output limits and custom agents unchanged.

---

## Built-in Command Packs

### Core (`core`)

| Command | Summary |
| --- | --- |
| `&status <≤8 words>` | Live progress label shown in the chat timeline. At most one per message. |
| `&todo` | Checklist rendered in the sidebar (`[ ]`, `[~]`, `[x]` — updated as each milestone completes). |
| `&say` | User-facing message (Markdown). |
| `&ask <question> [multi]` | Interactive 2–5 choice prompt (`label \| explanation`) pausing the loop for user input. Questions are the last blocks before `&end`; up to 4 per message are shown one at a time. |
| `&memo` | Persistent factual English engineering checkpoint for later turns (enabled by default). |
| `&end` | Mandatory closing delimiter for every turn. |

### Filesystem (`fs`)

| Command | Summary |
| --- | --- |
| `&read <path>[:from-to]` | Read a file with line numbers (unchanged-read caching + stale-read tracking) or list a directory. |
| `&find <glob> [in=<dir>] [n=100] [ignored]` | Sorted glob search respecting `.gitignore` unless `ignored` is passed. |
| `&grep <path> [n=100] [ctx=0] [mode=lines\|files\|count] [glob=<g>] [ci] [lit]` | Ripgrep-style search over workspace files. |
| `&write <path>` | Write full file contents (auto-creates parent dirs; enforces read-before-overwrite on existing files). |
| `&edit <path> [all]` | Atomic multi-pair `&search` / `&replace` edits with stale-read protection (no closing `&end` per edit). |
| `&mv <src> <dst>`, `&rm <path>` | Move/rename files or move a file to `.colosseum/trash/`. |

### Execution & Async (`exec`)

| Command | Summary |
| --- | --- |
| `&bash <timeout-sec> [cwd=<dir>] [n=<lines>]` | Non-interactive shell execution with ANSI stripping, secret env scrubbing, spill-file truncation (`.colosseum/out/`), and automatic timeout-to-background promotion. |
| `&bg <name> [t=<sec>] [ready="<substr>"] [wait=<sec>]` | Start long-running servers/watchers with optional readiness wait and log capture (`.colosseum/run/<name>.log`). |
| `&bglog <name> [n=50] [new]`, `&bgkill <name>` | Inspect incremental logs or stop a background job. |
| `&timer <sec\|ISO8601> [label]`, `&wait [t=<sec>]` | Set timers and wait for subagents, background processes, or timers. |

### Web, Vision & Reducers (`web`, `vision`, `skills`)

| Command | Summary |
| --- | --- |
| `&web [n=5] [site=<domain>] [recent=<days>] <query>` | Web search returning titles and URLs. |
| `&fetch <url>` | SSRF-guarded URL fetch and targeted content extraction. |
| `&look <path\|url> [...] [detail=low\|high]` | Native multimodal vision (single-line, up to 4 images attached directly to the model turn; no separate caption prompt required). |
| `&digest <path> [n=<lines>]` | Ask a focused question over a long log or spill file. |
| `&skill <name>` | Load a matching skill listed in the `env` section (workspace/global/addon/built-in, including `colosseum-authoring`, `design-review`, and `lua-runtime`). |
| `&skill_save <name> [scope=global\|workspace]` | Body: full `SKILL.md`; save or update a skill for immediate `&skill <name>` loading. |
| `&skill_delete <name> [scope=global\|workspace]` | Delete an installed global or workspace skill. |
| `&pack_save <name> [scope=global\|workspace] [format=ini\|lua] [enable=true\|false]` | Body: full non-agent pack manifest; validate and install (returns runtime delta note without mutating active epoch prefix). |
| `&pack_enable <name> [off]` | Enable/disable an installed custom pack live in the current profile (agents and built-ins rejected). |
| `&agent_save <name> [scope=global\|workspace] [format=ini\|lua]` | Body: full agent manifest (`agent = true`); validate and save only — never activates live. |
| `&mcp_save <name> [scope=global\|workspace] [enable=true\|false]` | Body: JSON for one MCP server (`command`/`args`/`env` or `url`/`headers`) or standard `mcpServers` JSON; validate, install, reload, optionally enable live. |
| `&mcp_enable <name> [off]` | Enable or disable an installed MCP server live. |

### Subagents & Critique (`subagents`)

| Command | Summary |
| --- | --- |
| `&sub <name> [role=explore\|work\|review] [model=<alias>] [owns=<globs>] [fork]` | Spawn concurrent read-only explorers, disjoint-ownership workers (`owns=`), or independent critics (`role=review`, max 3 rounds/turn, no `fork`, persistent `.colosseum/reports/<name>-<round>.md`, plateau detection via `§remind review-plateau`). |
| `&submsg <name>`, `&subfree <name>[,<name>]` | Send follow-ups to live subagents or cancel/free them. |
| `&report [status=...] [verdict=pass\|revise] [better=N same=N worse=N]` | Structured final report block returned by subagents. |

---

## KV-Cache Epochs & Compaction

Colosseum keeps the prefix strictly append-only across each epoch:

1. A static 3-turn calibration primer and stable `prompt_cache_key` warm the provider's prompt cache (typically 80–95%+ cache hit rate across multi-step sessions).
2. When context grows large (or when you run `/compact`), the harness runs warm-cache compaction (`§compact` with a plain-Markdown summary prompt) with a mechanical fallback, starting a fresh epoch with the compact summary while keeping the system prefix identical. Compaction never depends on a pack command.

---

## Workspace Scratch & Sketchpad

Two dedicated directories inside `.colosseum/` are writable by the agent (and by `role=work` subagents regardless of `owns=`) without cluttering the project repository, `/diff`, or `/undo` backups:

- **`.colosseum/tmp/`** — temporary scratch scripts, smoke tests, screenshots, and throwaway artifacts (auto-pruned after 24h via `COLOSSEUM_TMP_MAX_AGE_HOURS`).
- **`.colosseum/sketchpad/`** — persistent working notes, architecture sketches, and findings kept across turns and compactions (also the default output folder for `/export`).

All three local scratch directories (`.colosseum/tmp/`, `.colosseum/sketchpad/`, `.colosseum/reports/`) are automatically excluded in `.git/info/exclude` without modifying your tracked `.gitignore`.

All other `.colosseum/` internals (`undo/`, `trash/`, `out/`, `run/`, `reports/`) plus `.git`, `.env`, and `.env.*` remain protected from agent writes.
