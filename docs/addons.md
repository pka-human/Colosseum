# Addons (Packs & Agents) — Complete Reference

An **addon** is one file (or folder) that adds commands (`&name ...`) the model can call, and optionally defines a standalone **Agent** (identity, prompt, pack preset, turn-completion policy, watchers). Addons come in three formats:

| Format | File | Needs a script? | Best for |
| --- | --- | --- | --- |
| **INI** | `name.ini` | No | Shell one-liners, webhooks, fixed replies, reusable skills |
| **Lua** | `name.lua` | Yes (LuaJIT, built in, nothing to install) | HTTP APIs, JSON, state, images, watchers |
| **Folder** | `name/pack.lua` or `name/pack.ini` (+ helper `.lua` files) | Optional | Bigger addons split across files |

---

## 1. Where files go

`<config>` and `<state>` depend on your OS (the `XDG_CONFIG_HOME` / `XDG_STATE_HOME` environment variables override them on every OS):

| | Windows | Linux | macOS |
| --- | --- | --- | --- |
| `<config>` | `%LOCALAPPDATA%\colosseum` (e.g. `C:\Users\You\AppData\Local\colosseum`) | `~/.config/colosseum` | `~/.config/colosseum` |
| `<state>` | `%LOCALAPPDATA%\colosseum` | `~/.local/state/colosseum` | `~/.local/state/colosseum` |

| What | Global (all projects) | Per project (only this workspace) |
| --- | --- | --- |
| Packs (`.ini` / `.lua` / folder) | `<config>/packs/` | `<workspace>/.colosseum/packs/` |
| Agents (`.ini` / `.lua` / folder) | `<config>/agents/` | `<workspace>/.colosseum/agents/` |
| Themes (`.json` / `.ini`) | `<config>/themes/` | `<workspace>/.colosseum/themes/` |
| Skills (`.md`) | `<config>/skills/` | `<workspace>/.colosseum/skills/` |
| Settings (providers, agent, prompt) | `<config>/config.ini` | — |
| Addon state (`colo.state_get/set`) | `<state>/pack-state/<addon>.json` | — |
| Session history (SQLite) | `<state>/<hash>.sqlite3` | — |
| Undo snapshots | `<state>/undo/` | — |
| Redo snapshots | `<state>/redo/` | — |
| Temporary output / background jobs | OS temp dir (`colosseum-run`, `colosseum-out`) | — |

Nothing is ever written to your Desktop or to a project folder unless **you** create a project-level `.colosseum/` yourself (or the agent's scratch/sketchpad feature does in the workspace).

Loading order: global first, then workspace. Keep addon names unique across both folders.

### Install, list, remove (CLI)

```sh
colo pack install ./weather.lua              # copy to <config>/packs/
colo pack install ./weather.ini
colo pack install ./my-addon-folder/         # folder that contains pack.lua or pack.ini
colo pack install https://example.com/bot.lua
colo pack install ./weather.lua --workspace  # copy to <workspace>/.colosseum/packs/ instead
colo pack install examples/news-reporter.lua # agent = true routes this file to <config>/agents/
colo agent list                              # verify the agent is installed
colo --agent news-reporter --print-prompt    # preview without changing the default
colo pack list                               # built-in + custom packs and whether they are on
colo pack remove weather
```

You can also **drop `.lua`/`.ini` files directly into the Packs or Agents drop zones in Web UI → Studio** (or drop them into the folders above and click *Reload Disk*). The built-in fullscreen **Lua / INI Editor** also includes a sandboxed **AI Pack Builder** that writes and validates packs and agents with your active provider/model.

To try an addon without installing it: `colo --pack-file ./weather.lua --print-prompt` (prints the prompt the model would get) or `colo --pack-dir ./my-packs`.

### Agent self-authoring (live)

The agent itself can write and activate addons through built-in commands in the `skills` pack (documented in the built-in **`colosseum-authoring`** skill, loadable anytime with `&skill colosseum-authoring`):

- `&skill_save <name> [scope=global|workspace]` — save/update a `SKILL.md` skill for immediate `&skill <name>` loading.
- `&pack_save <name> [scope=global|workspace] [format=ini|lua] [enable=true|false]` — validate via a scratch profile and install a **non-agent** pack manifest (returns a runtime delta note without mutating the active epoch prefix).
- `&pack_enable <name> [off]` — toggle an installed custom pack **live** (built-in packs and agents are rejected).
- `&agent_save <name> [scope=global|workspace] [format=ini|lua]` — validate and save an agent manifest **only**. Agents are never activated live by the agent itself; the user must explicitly select them via `/agent <name>` or WebUI → Studio → Agents. `&pack_enable` refuses agent manifests.
- `&mcp_save <name> [scope=global|workspace] [enable=true|false]` — validate a single MCP server JSON object (or standard `mcpServers` JSON), write `mcp.json`, reload, and optionally enable it live.
- `&mcp_enable <name> [off]` — toggle an installed MCP server live. The agent can research a package/endpoint with `&web`/`&fetch` and install it without manual file editing.

---

## 2. How the model uses a command

1. The system prompt lists every enabled command with its `signature` and `description`.
2. The model writes a block, for example:
   ```
   &weather Berlin
   &end
   ```
   Line 1 is `&<name> <header argument>`. Lines after it, up to `&end`, are the **body** (only if the command has `body = true`).
3. Colosseum finds the command, runs its handler, and returns the result in the next message:
   - success → `§out` block with the text,
   - failure → `§err` block with the error text.
4. The model reads the result and continues.

Rules:
- **Command name**: lowercase letters, digits, `_` and `-` (a "slug"). Must not collide with a built-in command (`read`, `bash`, `say`, …).
- `header = true` means the first line may carry an argument (`ctx.arg` / `$COLO_ARG`). `body = true` means a multi-line body is allowed (`ctx.body` / stdin).
- If one command in a batch fails, later commands that could do damage on stale assumptions are skipped (e.g. after a failed `&edit` the following `&bash`/`&edit` are not run; read-only commands still run).
- Long output is shortened (about 200 lines / 32 000 characters) and the full text is saved to a temp file whose path the model gets.
- Result text is escaped so a command cannot forge `§out`/`§err` markers.

---

## 3. INI addon reference

File: `weather.ini`

```ini
[pack]
name = weather                       ; required, slug, must match the file's purpose
description = Weather lookup         ; shown in Packs Studio and `colo pack list`
enabled = true                       ; false = installed but off
instructions = Use &weather before answering weather questions.   ; appended to the system prompt while enabled

[command.weather]
signature = &weather <city>          ; what the model sees
description = Current weather for a city.
header = true                        ; first line carries an argument
body = false                         ; no multi-line body
timeout = 20                         ; seconds, default 30; 0 = no limit
exec = curl -s "wttr.in/$COLO_ARG?format=3"

[command.ping]
signature = &ping
description = Check the service.
webhook = https://example.com/hook   ; POST JSON, see §4

[command.note]
signature = &note <topic>
description = Body: text to record.
header = true
body = true
handler = event                      ; no script, see §5
reply = Note recorded.
```

### `[pack]` keys

| Key | Meaning |
| --- | --- |
| `name`, `description`, `instructions`, `enabled` | As above. |
| `prompt_style`, `prompt_section`, `examples` | Optional prompt hooks: extra bullet(s) in `# Style`, raw Markdown section after `# Commands`, and `# Examples` override (active agent) or append (custom pack). |
| `agent` | `true` makes this a custom Agent (see §7). |
| `agent_name`, `role` | Identity written into the prompt (agent). |
| `system_prompt`, `replace_prompt` | Custom prompt text; `replace_prompt = true` replaces the default harness intro instead of appending (agent). |
| `packs` | Comma list of built-in packs to keep on, e.g. `web,skills` or `none` (agent). |
| `enable`, `disable` | Comma lists of individual commands to force on/off, e.g. `disable = status,ask,todo` (agent). |
| `scratch` | `true/false`: scratch/sketchpad feature (agent). |
| `turn_end` | Declarative turn-end policy: `auto`, `terminal`, `no_actions`, or `single_step`. |
| `allow_empty_end` | `true/false`: allow bare `&end` to finish a turn when `turn_end = no_actions`. |
| `no_workspace` | `true/false`: omit `cwd:`/`temp:`/`git:` from `§env`, disable workspace `§ctx`, and reject workspace FS REST endpoints with HTTP `403`. |
| `wake_interval`, `wake_prompt` | Seconds between automatic wake-ups, and the message sent (agent; used by `colo daemon` and `colo serve`). |

### `[command.<name>]` keys

| Key | Meaning |
| --- | --- |
| `signature`, `description` | Shown to the model. Required. |
| `header`, `body` | Booleans, see §2. |
| `timeout` | Seconds, default 30. `0` disables the timeout (packs are trusted local content). |
| `exec` | Shell command. See below. |
| `webhook` | `http(s)://` URL. See §4. |
| `lua` | Inline Lua code. Globals: `ctx`, `colo`. Return `colo.ok(...)`/`colo.err(...)` or a string. |
| `lua_file` | **Absolute** path to a `.lua` script that returns `function(ctx) ... end` (or runs with the global `ctx`). |
| `handler` | Optional explicit kind: `exec`, `webhook`, `lua`, `event`. Inferred from the keys above when omitted. |
| `ends_turn` | `true`: command automatically ends the turn when it succeeds (if it returns `§err`, the loop continues so the model can recover). |
| `terminal` | `true`: standalone terminal command (ends turn when not paired with unfinished actions). |
| `pauses_turn` | `true`: pauses the turn waiting for host input (like `&ask`). |
| `passive` | `true`: host-observed block that does not execute a tool. |
| `singleton` | `true`: allow at most one occurrence of this command per message. |
| `raw_body` | `true`: skip typo/markup checks inside the command body. |
| `effects` | Comma list of effect flags (`read`, `mutate`, `bash`, `bg`, `async_spawn`, `cleanup`, `exec`, `no_subagent`, `self_author`) used for smart batch abort and subagent gating. |
| `reply` | Fixed answer text for `handler = event`. |
| `enabled` | `false` hides just this command. |

### `exec` handlers — exactly what happens

- Runs through `bash -c "<your text>"` (on Windows: Git-for-Windows/MSYS bash if found, else `cmd.exe /C`). Working directory = the workspace.
- Body (if any) is sent on **stdin**.
- Environment: your normal environment **minus the LLM provider keys** (`OPENAI_API_KEY`, `ANTHROPIC_API_KEY`, `GEMINI_API_KEY`, `GOOGLE_API_KEY`, `COLOSSEUM_API_KEY`). Your own variables (e.g. `BINANCE_API_KEY`) **are** passed through, plus `COLO_CMD` (command name), `COLO_PACK` (addon name), `COLO_ARG` (header argument), `COLO_ROOT` (workspace path), `CI=1`, `TERM=dumb`, `PAGER=cat`, `GIT_TERMINAL_PROMPT=0`.
- **Always quote `$COLO_ARG`** (`"$COLO_ARG"`): the model controls its value.
- stdout + stderr are captured together. Exit code `0` → `§out` (`<name>\n<output>`, or `<name> ok` when empty). Non-zero → `§err` (`<name> exit=N\n<output>`). Time limit exceeded → `§err <name> timeout: exceeded Ns`.

---

## 4. Webhook handlers

`webhook = https://host/path` makes Colosseum `POST` this JSON (`Content-Type: application/json`):

```json
{"command":"ping","pack":"weather","argument":"Berlin","body":"","root":"/path/to/workspace"}
```

Your server answers with either plain text (HTTP 2xx = success, other = error), or JSON:

```json
{"ok": true, "output": "text for the model", "images": ["https://…/chart.png", "data:image/png;base64,…", {"url": "https://…", "detail": "high"}]}
```

- `ok` (optional, overrides the HTTP status), `output` or `error` (text for the model).
- `images` (optional, max 4): attached to the model's **next** turn exactly like `&look` (see §8).

---

## 5. Scriptless `event` commands

`handler = event` runs **nothing**. Colosseum records the call (argument + body) in the session log and answers with `reply`. Use it for "notebook"-style commands: `&trade_journal`, `&publish_brief`, `&note`. Your external tools can read the session via the HTTP API. In Lua addons write `handler = 'event'` and `reply = '…'` inside the command table.

---

## 6. Lua addon reference

File: `weather.lua` — returns one table.

```lua
return {
  name = "weather",
  description = "Weather lookup",
  enabled = true,
  instructions = "Use &weather before answering weather questions.",

  commands = {
    weather = {
      signature = "&weather <city>",
      description = "Current weather for a city.",
      header = true, body = false, timeout = 20,
      run = function(ctx)
        if ctx.arg == "" then return colo.err("missing <city>") end
        local r = colo.http("GET", "https://wttr.in/" .. ctx.arg .. "?format=3")
        if not r.ok then return colo.err(r.error or ("HTTP " .. r.status)) end
        return colo.ok(r.body)
      end,
    },
  },
}
```

### `ctx` (argument of every `run`)

| Field | Meaning |
| --- | --- |
| `ctx.command` | Command name (no `&`). |
| `ctx.pack` | Addon name. |
| `ctx.arg` | Header argument (string, `""` if none). |
| `ctx.body` | Body text (`""` if none). |
| `ctx.root` | Workspace path. |

### What `run` may return

| Return | Result |
| --- | --- |
| `colo.ok("text")` | Success, `§out`. |
| `colo.err("text")` | Failure, `§err`. |
| a plain string | Success. |
| `{ ok = true, output = "…", images = { "path-or-url", … } }` | Success with images (see §8). |
| `nil` | Success with empty output. |
| A runtime error / timeout | `§err lua error: …` / `timeout`. Default timeout 30 s, set per command with `timeout` (`0` disables it). |

### The `colo` library

| Function | Description |
| --- | --- |
| `colo.ok(s)`, `colo.err(s)` | Build a result. |
| `colo.http(method, url, body, headers, timeout)` | HTTP(S) request. Returns `{ ok=bool, status=int, body=string, error=string }`. `headers` is a table `{["Authorization"]="Bearer …"}`. `timeout` seconds, default 25; `0` = no limit. |
| `colo.http_batch(requests)` | Run up to 32 HTTP(S) requests in parallel via `curl_multi`. Each item is `{ method?, url, body?, headers?, timeout? }` (`timeout` in seconds, default 25). Returns an ordered array of `{ ok, status, body, error? }`. |
| `colo.wait{ timeout=600, all=false, from="name" }` | Block on model events: async subagent reports, timers, or an incoming user message. `timeout=0` waits without a deadline, `all=true` waits for every subagent, `from` limits to named subagent(s). Returns `{ ok, timed_out, interrupted, text, events }`. |
| `colo.json_encode(v [, opts])` / `colo.json_decode(s)` | Any Lua value ⇄ JSON (`opts = true` or `{ pretty=true, indent=2 }`). |
| `colo.json_array([t])` | Tag a table (including empty `{}`) so `json_encode` emits a JSON array `[]`. Decoded empty JSON arrays carry this tag automatically. |
| `colo.regex_match(s, pat [, flags])` | PCRE2 match (`GLib GRegex`). Flags: `i`, `m`, `s`, `U` (ungreedy), `x` (UTF-8/Unicode is always enabled; `u` is a no-op). Returns `{ match, start, stop, groups }` (1-based bytes; `groups` is a 1-based array of captured strings), `nil`, or `nil, err`. |
| `colo.regex_find_all(s, pat [, flags])` | Array of all PCRE2 matches (up to 50,000), or `nil, err`. |
| `colo.regex_replace(s, pat, repl [, flags])` | Replace PCRE2 matches, or `nil, err`. |
| `colo.read(path)` | File contents, or `nil, err`. |
| `colo.write(path, data)` | Write file (creates parent folders), `true` or `nil, err`. |
| `colo.exists(path)`, `colo.list_dir(path)` | Check / list directory entries. |
| `colo.stat(path)` | File metadata: `{ exists, is_file, is_dir, size, mtime }`. |
| `colo.glob(pattern [, dir] [, opts])` | Sorted recursive glob match (`**` supported). Returns paths relative to `dir` (or workspace root when `dir` is omitted — prepend `dir .. "/"` before `colo.read(f)`, or omit `dir` and scope via pattern like `src/packs/pack_*.c`). Patterns without `/` match recursively by basename across subdirectories. `opts = { include_ignored=false, dirs=false, max_results=2000, max_depth=32 }`. Traversal stops immediately once `max_results` is reached, then sorts collected matches. |
| `colo.sqlite(path, sql [, params])` | Execute SQLite query (`":memory:"` persists across calls within the same script execution and is freed on exit; file paths respect `read_only`/policy/`/undo`). `SELECT` returns array of row tables; writes return `{ ok, changes, last_insert_rowid }`. |
| `colo.base64_encode(s)` / `colo.base64_decode(s)` | Base64 encode/decode (`decode` returns `nil, err` on invalid input). |
| `colo.hash(algo, s)` | Lowercase hex digest (`sha256`, `sha512`, `sha384`, `sha1`, `md5`). |
| `colo.now_ms()` / `colo.sleep_ms(ms)` | Unix epoch ms / cancellable & yieldable sleep (`0..300000` ms). |
| `colo.exec(cmd)` | Run a shell command; `{ ok, exit_code, output, stdout, stderr }`. On Unix it runs via `/bin/sh -c`; on Windows it runs via raw `cmd.exe /d /s /c "..."` (`CreateProcessW`) so quoted arguments reach the child process intact. |
| `colo.env(name)` | Environment variable or `nil`. Put API keys here, **not** in the addon file. |
| `colo.state_get(key)` / `colo.state_set(key, value)` | Persistent per-addon storage (any JSON value, `nil` deletes). Survives restarts. |
| `colo.attach_image(path_or_url, detail)` | Show an image to the model next turn (§8). |
| `colo.attach_image_bytes(bytes, mime, detail)` | Same with raw bytes (e.g. `colo.http(...).body`). |

Paths: relative → workspace; `~/` → home; absolute as is. Folder addons can `require("helper")` for `helper.lua` next to `pack.lua`.

### Dynamic pack prompt hooks (Lua)

In a Lua pack, `instructions` can be either a string or `function(ctx)` (return `nil` or `""` to omit when unconfigured), and you can declare targeted prompt slots under `prompt`:

```lua
return {
  name = "jira",
  instructions = function(ctx)
    if not ctx.commands.jira_get then return nil end
    return "Use &jira_get before answering issue questions."
  end,
  prompt = {
    style = function(ctx)
      return "- Always cite Jira issue keys (e.g. `PROJ-123`)."
    end,
    section = function(ctx)
      local project = colo.env("JIRA_PROJECT")
      if not project then return nil end
      return "# Jira\nDefault project: `" .. project .. "`."
    end,
    example = "&jira_get PROJ-123\n&end",
  },
}
```

Prompt callbacks run once when assembling the prompt (preserving KV-cache hits) in a read-only sandbox (`read_only = true`, 2s timeout, `print()` captured). `ctx` includes `pack`, `agent`, `no_workspace`, `memo`, `is_subagent`, `packs`, `commands`, `enabled_packs`, and `enabled_commands`. For custom packs, `example`/`examples` appends to `# Examples`; for the active agent, it replaces `# Examples`.

### Bundled skills (unified Claude `SKILL.md` format)

All skills in Colosseum use the same Claude YAML frontmatter format (`name:` + `description:` + multi-line Markdown body), loaded on demand via `&skill <name>` so they can hold rich, thorough guides without bloating the base prompt. In Lua, list multi-line `[[ ... ]]` skill documents directly (or `{ file = "skills/guide/SKILL.md" }`):

```lua
skills = {
  [[
---
name: risk-rules
description: Position sizing, stop-loss, and exposure limits
---

# Risk Rules

1. Never risk more than 1% of equity per trade.
2. Always attach a stop-loss order before entering.
3. Pause trading after 3% daily drawdown.
]],
}
```
The model sees the `name` and `description` in `§env` and loads the full guide with `&skill risk-rules`. (Global & workspace `.md` / Claude `SKILL.md` skills are covered in [skills.md](skills.md).)

---

## 7. Custom Agents (Separated from Packs)

**Packs** and **Agents** are distinct:
- A **Pack** lives in `<config>/packs/` (or `.colosseum/packs/`) and provides reusable `&commands`, instructions, and optional skills.
- An **Agent** lives in `<config>/agents/` (or `.colosseum/agents/`), using `agent.lua` / `agent.ini` (or `agent = true`). Built-in agents are `coding`, `chat`, and `custom`. Selecting an agent (`colo --agent <name>`, `/agent <name>`, or Web UI → **Studio → Agents**) sets the agent's **identity** (`agent_name`, `role`), **system prompt**, **declarative turn control** (`turn_end`, `allow_empty_end`, `no_workspace`), **agent-scoped `skills`**, and **forces specific packs ON or OFF** — for both built-in packs (`core`, `fs`, `exec`, `web`, `vision`, `subagents`, `skills`, `mcp`, `browser`) and custom pack names!

Any pack not listed in `enable_packs` / `disable_packs` remains freely toggleable by the user while the agent is active. (`packs = { ... }` or `packs = "none"` disables unlisted built-in packs while enabling all listed built-in and custom packs.)

### Example: No-Workspace Support Bot (`agents/support-bot.lua`)

```lua
return {
  name = "support-bot",
  agent = true,                           -- auto-true for files inside agents/
  description = "No-workspace customer support bot with one-shot &reply_user",
  agent_name = "SupportBot",
  role = "a customer support agent",
  system_prompt = "Look up orders before answering and send your reply with &reply_user.",
  replace_prompt = true,
  packs = "none",
  no_workspace = true,                    -- omits cwd/temp/git from §env, disables FS REST routes
  disable = { "say" },
  commands = {
    lookup_order = {
      signature = "&lookup_order <id>",
      description = "Look up order status.",
      header = true, body = false,
      effects = { "read" },
      run = function(ctx) return colo.ok("order " .. ctx.arg .. ": shipped") end,
    },
    reply_user = {
      signature = "&reply_user <id>",
      description = "Send the final reply to the customer and end the turn.",
      header = true, body = true,
      ends_turn = true,                   -- stops turn on success without extra &final call
      effects = { "exec" },
      run = function(ctx) return colo.ok("sent: " .. ctx.body) end,
    },
  },
}
```

```sh
# Run concurrently for multiple users over HTTP (multi-session pool):
colo-server --agent support-bot --no-workspace --max-sessions 64 --host 127.0.0.1 --port 4096
```

### Example: Security Auditor Agent

```lua
return {
  name = "security-auditor",
  agent = true,
  description = "Read-only security reviewer with OWASP checklist skill",
  agent_name = "Sentinel",
  role = "an application security auditor",
  system_prompt = "You are Sentinel. Inspect code carefully and report findings with file:line citations.",
  replace_prompt = false,                 -- true = replace default intro instead of appending
  enable_packs = { "fs", "skills" },      -- built-in or custom packs forced ON
  disable_packs = { "exec", "web" },      -- built-in or custom packs forced OFF
  enable = { "say", "final" },            -- optional command-level force ON
  disable = { "rm", "mv" },               -- optional command-level force OFF
  scratch = false,
  wake_interval = 900,                    -- optional seconds; daemon/server wakes the agent
  wake_prompt = "Periodic check: …",
  watch_interval = 30,                    -- seconds between watch() runs (default 30)
  watch = function(ctx) return nil end,   -- zero-token watcher, see below
  skills = {
    [[
---
name: owasp-audit
description: OWASP Top 10 & injection/auth review checklist
---

# OWASP Security Audit Checklist

1. Injection & input validation (SQL, shell, SSRF, path traversal).
2. Authentication, session integrity, and access control on every endpoint.
3. Secret handling, cryptography, and error leakage.
]],
  },
}
```

In INI format, use `[agent]` (or `[pack]` with `agent = true`) plus `enable_packs = fs, skills` and `disable_packs = exec, web`. For multi-line skills or prompts in INI, use `body = |` followed by indented lines (or `file = ./guide.md`).

**`watch(ctx)`** runs on a timer **without calling the model** (zero tokens). Return a string to wake the agent with that text ("BTC moved 2%"); return `nil` to stay silent. `ctx` has `pack`, `root`, `now`. Use `colo.state_get/set` to remember values between runs. Only runs under `colo daemon` / `colo serve`.

### Custom prompt composition (`build_prompt(ctx)`)

An active Lua agent can optionally define `build_prompt(ctx)` to assemble its system prompt from prebuilt harness blocks (or return a completely custom prompt). Returning `nil` or `""` falls back to `ctx.default_prompt`. It runs once per prompt build (read-only sandbox, 2s timeout, `print()` captured) and is not invoked for subagents.

```lua
build_prompt = function(ctx)
  local custom_ex = "Order lookup:\n&lookup_order 42\n&end\n"
  return ctx.opening .. ctx.protocol .. ctx.commands .. ctx.sections ..
         "# Examples\n\n" .. custom_ex .. "\n" .. ctx.end_of_message
end
```

`ctx` fields: `opening`, `identity`, `format_rules`, `protocol_rules`, `protocol` (`format_rules` + `protocol_rules`), `commands`, `sections`, `pack_sections` (table keyed by pack name), `examples`, `end_of_message`, `default_prompt`, and `meta` (`agent`, `agent_name`, `role`, `system_prompt`, `replace_prompt`, `no_workspace`, `memo`, `packs`, `commands`, `enabled_packs`, `enabled_commands`).

Complete runnable examples: [`examples/crypto-trader.lua`](../examples/crypto-trader.lua), [`examples/news-reporter.lua`](../examples/news-reporter.lua).

---

## 8. Images: building your own `&look`

Any Lua command or webhook can hand images to the model:

```lua
-- examples/chart-vision.lua
return { name = "chart-vision", commands = { snapshot = {
  signature = "&snapshot <url-or-path>", description = "Show an image to the model.",
  header = true, run = function(ctx)
    colo.attach_image(ctx.arg, "auto")      -- file path, https:// URL or data:image/...;base64,…
    return colo.ok("image attached")
  end } } }
```

- Accepted: PNG, JPEG, GIF, WebP. Max 4 images per command. `detail`: `low`, `high`, `auto`.
- The image is added to the **next** model turn (so the model sees it right after the tool result).
- The model must support vision, and the vision pack should be on (it is enabled in the `coding` agent).

---

## 9. Enable / disable / troubleshoot

- `enabled = false` in the file, or toggle in **Packs Studio**, or `colo --disable-pack weather`.
- `colo --pack-file weather.lua --print-prompt` shows whether the command is in the prompt. If it is missing: bad `name`, `enabled=false`, a slug error in the command name, or a Lua syntax error (the error is printed on startup).
- Lua errors appear as `§err lua error: <file>:<line>: <message>` in the chat.
- Webhook failures: `§err <name> webhook network: …` (DNS/TLS/timeouts) or the HTTP status.
- Test an `exec` command directly in a terminal first with `COLO_ARG=test bash -c '<your command>'`.
