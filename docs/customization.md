# Customizing Colosseum Harness

**Colosseum Harness** is a universal, modular platform for running LLMs in the terminal, in a local Web UI, as headless long-lived daemons and multi-session API backends, or embedded directly via **`colo-core`**. Out of the box it ships with **`coding`** (coding tools + `&` command protocol) and **`chat`** (pure LLM chat with zero protocol overhead), and you can reshape it into virtually anything — a trading bot, a news desk reporter, a customer-support backend, or a custom multimodal assistant.

---

## 1. Built-in & Custom Agents

Colosseum uses one unified **`Agent`** model, switchable from CLI (`colo agent` / `--agent`), TUI (`/agent`), Web UI (**Studio → Agents**), or HTTP API (`PATCH /api/profile`):

| Agent | Purpose | `&` Protocol | Built-in Packs & Prompt Editing |
| --- | --- | --- | --- |
| **`coding`** *(default)* | Software engineering agent | Enabled | **Preset (locked):** `core`, `fs`, `exec`, `web`, `vision`, `subagents`, `skills`, `mcp`, `browser` |
| **`chat`** | Pure LLM chat with any system prompt | **Disabled (0 overhead)** | None; edit verbatim `system_prompt` only |
| **`custom`** | Full manual control over packs, commands, identity & prompt | Enabled | **Unlocked:** toggle any pack, any individual `&command`, identity, and prompt |
| **`<agent>`** | Installed custom Agent in `agents/` (e.g. `support-bot`, `crypto-trader`, `news-reporter`) | Enabled | **Agent-driven:** sets identity, prompt, own skills, turn-end policy (`turn_end`, `allow_empty_end`, `no_workspace`), and forces listed packs ON (`enable_packs`) / OFF (`disable_packs`); unlisted packs remain toggleable |

> **Separated Packs & Agents:** **Packs** (`packs/`) provide reusable `&commands`, instructions, and skills. **Agents** (`agents/`) define agent identity, `system_prompt`, agent-scoped `skills`, declarative turn-completion rules, and forced pack rules (`enable_packs` / `disable_packs`) covering both built-in and custom packs. Packs forced ON or OFF by the active agent are locked (`403` on toggle), while non-forced packs can be toggled freely. Switch to **`custom`** to unlock full manual control over everything.

### Switching Agents

**CLI (one-shot or persistent):**
```bash
# Persist default agent
colo agent list
colo agent chat
colo agent coding
colo agent custom
colo agent crypto-trader

# One-shot override without changing saved default
colo chat --system-prompt "You are a concise technical editor."
colo --agent chat --system-prompt @./my-prompt.txt
colo --agent crypto-trader --print-prompt
```

**Inside the TUI:**
```text
/agent                    # Show current agent and installed custom agents
/agent chat               # Switch to plain LLM chat (no packs, no &-protocol)
/agent coding             # Restore standard coding agent
/agent custom             # Unlock manual command & pack controls
/agent crypto-trader      # Activate installed custom agent
/prompt Be concise.       # Set custom system prompt
/prompt clear             # Clear custom system prompt
```

**HTTP API:**
```bash
curl -X PATCH http://127.0.0.1:4096/api/profile \
  -H "Content-Type: application/json" \
  -d '{
    "agent": "chat",
    "system_prompt": "Answer in Russian, concise bullet points only."
  }'
```

---

## 2. Pure Chat Mode (Zero Protocol, Zero Packs)

When you just want to talk to any configured model (OpenAI, Anthropic, Google Gemini, local Ollama/vLLM, or Gladius/Arena.ai) with full Markdown rendering, reasoning display, session history, themes, and custom system prompts — without sending a single `&`-protocol instruction or tool definition:

```bash
# Terminal TUI in pure Chat mode
colo chat

# Pure Chat mode with custom system prompt from a file
colo chat --system-prompt @./prompts/translator.md

# Headless one-shot plain chat
colo chat --system-prompt "Translate to English." --prompt "Привет, мир!"
```

In `chat` mode:
- No `§env`, `§ctx`, `§user`, `&say`, `&final`, or `&end` tokens are added.
- If `system_prompt` is non-empty, it is sent verbatim as the `system` message; if empty, no `system` message is sent at all.
- Switching back to `coding`, `custom`, or a custom agent is instant via `/agent` or Web UI.

---

## 3. Customizing Packs, Commands & System Prompts

In **`custom`** mode (or via CLI flags / `.ini` profile files), you control every individual pack and command:

### Built-in Packs
- `core` — `&thoughts`, `&status`, `&plan`, `&todo`, `&say`, `&final`, `&ask`, `&end`
- `fs` — `&read`, `&find`, `&grep`, `&write`, `&edit`, `&patch`, `&mv`, `&rm`
- `exec` — `&bash`, `&bg`, `&bglog`, `&bgkill`, `&timer`, `&wait`
- `web` — `&web`, `&fetch`
- `vision` — `&look`
- `subagents` — `&sub`, `&submsg`, `&subfree`, `&report`
- `skills` — `&skill`, `&skill_save`, `&skill_delete`, `&pack_save`, `&pack_enable`, `&agent_save`, `&mcp_save`, `&mcp_enable`, `&digest`
- `mcp` — `&mcp`

### Mixing Individual Commands (Example: Timers Without Shell Access)

Suppose you want an autonomous agent that can browse the web and arm self-waking timers (`&timer`, `&wait`), while **completely blocking** filesystem access (`fs`), shell execution (`&bash`, `&bg`), status banners (`&status`), and interactive prompts (`&ask`):

```bash
colo daemon \
  --mode custom \
  --packs web,skills \
  --enable timer,wait,say,final \
  --disable status,ask,plan,todo \
  --no-scratch \
  --system-prompt @./trader-prompt.md \
  --replace-prompt
```

Notice how `--replace-prompt` replaces the default coding agent framing completely while keeping the exact `&` grammar and only the commands you enabled. Inspect the composed prompt anytime with `--print-prompt` or **Packs Studio → Preview Prompt**.

---

## 4. Headless Server (`colo serve --api-only`)

Run Colosseum Harness on any IP/port with optional authentication and zero Web UI assets served:

```bash
colo serve \
  --api-only \
  --host 0.0.0.0 \
  --port 8080 \
  --token "super-secret-token" \
  --mode crypto-trader
```

Authentication accepts any of:
- `Authorization: Bearer <token>`
- `X-API-Key: <token>`
- `?token=<token>` (exact query parameter match, useful for browser `EventSource`)

Key endpoints:
- `GET /api/health` — readiness check (always public)
- `GET /api/status` — active provider, model, workspace, mode, stats
- `GET /api/profile` & `PATCH /api/profile` — inspect or update mode, identity, system prompt, and core commands
- `GET /api/packs`, `POST /api/packs`, `POST /api/packs/install`, `PATCH /api/packs/:name`, `DELETE /api/packs/:name`
- `GET /api/prompt` — live composed system prompt + token estimate
- `POST /api/event` — wake an idle agent immediately (or steer a running turn) with `{"source": "...", "message": "..."}`
- `GET /api/events` — live Server-Sent Events stream (`status`, `say`, `reasoning`, `tool_start`, `tool_result`, `external_tool_call`, `done`)
- `POST /api/run` — isolated stateless one-shot turn with custom `packs`

---

## 5. Long-Lived Autonomous Agents (`colo daemon`)

For multi-week autonomous bots (crypto traders, market monitors, news desks, DevOps watchdogs) that run in the background without a TUI while still accepting live user messages and external webhook events:

```bash
# 1. Install a custom agent addon
colo pack install examples/crypto-trader.lua

# 2. Run headlessly in the terminal (or under systemd / tmux / screen)
colo daemon \
  --mode crypto-trader \
  --wake-every 15m \
  --prompt "Initialize portfolio state and verify live prices." \
  --verbose

# 3. Or attach an authenticated HTTP/SSE control API to the exact same daemon!
colo daemon \
  --mode crypto-trader \
  --host 0.0.0.0 --port 8080 --token "$BOT_TOKEN" \
  --api-only --no-stdin
```

How multi-week autonomy works under the hood:
1. **Zero-token Lua watchers (`watch(ctx)`):** Addons can define a `watch(ctx)` function polled every `watch_interval` seconds using LuaJIT (`colo.http`, `colo.state_get`/`colo.state_set`). The LLM is only woken when `watch()` returns a non-empty alert string — spending **0 LLM tokens** while idle.
2. **Self-scheduled `&timer` wakeups:** The agent can arm timers up to 7 days (`&timer 900 check-funding` or `&timer 2026-12-20T09:00:00Z daily-open`), finish its turn, go to sleep, and wake itself automatically when the timer fires.
3. **Periodic schedules (`--wake-every` / `wake_interval`):** Optional fallback heartbeat wakeups.
4. **Live user & webhook injection:** Type directly into stdin (or POST to `/api/event`) at any time — if the agent is asleep it wakes immediately; if mid-turn it receives the message cleanly as steering.
5. **Automatic compaction:** When context grows over days or weeks, Colosseum automatically compacts the session into a fresh epoch with a structured compact summary so the agent never hits context overflow.

---

## Next Guides

- **[Standalone `colo-core` Library](colo-core.md)** — Embedding Colosseum's bare protocol & agent-loop C library (shared/static, GLib-free C ABI, optional `-DCOLO_CORE_WITH_LLM=OFF`).
- **[Addons, Packs & Agents Reference](addons.md)** — Exact file paths, installation commands, INI/Lua schemas, declarative turn control, `exec`/`webhook`/`lua`/`event` handlers, stateful `watch(ctx)`, and custom vision commands.
- **[Skills Guide](skills.md)** — Where `.md` and addon-bundled skills live and how the model loads them on demand via `&skill`.
- **[Custom Themes Guide](themes.md)** — Exact directories, 19 color tokens, JSON/INI formats, and Vesper default setup across TUI and Web UI.
- **[Examples Directory](../examples/)** — Ready-to-install custom Agents (`crypto-trader.lua`, `news-reporter.lua`), custom vision command (`chart-vision.lua`), and custom theme (`midnight-amber.json`).
