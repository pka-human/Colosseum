<p align="center">
  <img src="docs/logo.svg" alt="Colosseum (colo) — Composable C23 AI coding agent harness" width="760">
</p>

<p align="center">
  <strong>Colosseum (<code>colo</code>)</strong> is a fast, native C23 AI coding agent harness built on the plain-text <code>&amp;</code> Colosseum v4.1 protocol.<br/>
  Works with any OpenAI-compatible endpoint — no JSON tool-calling quirks, no JavaScript runtime, full KV-cache discipline.
</p>

---

## Highlights

- **Plain-text `&` protocol (v4.1 rev. v8.0):** Models speak simple line-oriented `&` command blocks (`&read`, `&write`, `&edit`, `&patch`, `&find`, `&grep`, `&mv`, `&rm`, `&bash`, `&bg`, `&look`, `&fetch`, `&ask`, `&end`). Batches execute in order with atomic multi-pair edits, stale-read protection, unchanged-read caching, and spill-file truncation.
- **Composable profiles & custom agents:** Every command pack (`core`, `fs`, `exec`, `web`, `vision`, `subagents`, `skills`) and individual block (`&thoughts`, `&status`, `&say`, `&plan`, `&todo`) can be toggled or extended with custom commands via CLI flags or INI profiles. Disable `&say` for headless workers/bots, rename the agent, and generate the matching system prompt dynamically.
- **In-app OpenAI setup (no config editing required):** Launch `colo`, run `/connect` to enter any OpenAI-compatible Base URL and API key, pick from live `/v1/models` with `/model`, and choose reasoning depth with `/effort`. Settings persist to `$XDG_CONFIG_HOME/colosseum/config.ini` (`0600`).
- **KV-cache epochs & `/compact`:** Append-only conversation epochs with a static 3-turn calibration primer and stable `prompt_cache_key` keep prompt cache hit rates high (typically 80–95%+). `/compact` (and automatic threshold compaction) runs a warm-cache `§compact` → `&handover` summary (with mechanical fallback) into a fresh epoch while keeping the prefix warm.
- **Reasoning & thoughts:** Provider `reasoning_content` streams cleanly without polluting protocol commands; thoughts are hidden by default (showing live statuses only) and can be toggled anytime via `/thoughts` (or `--with-thoughts` for protocol `&thoughts`).
- **Native OpenTUI interface:** 60 fps animations, CommonMark + syntax-highlighted code blocks, interactive `&ask` docks, expandable inline tool traces, live token & cache hit stats, persistent SQLite session history, drag-to-copy clipboard support, and 8 bundled themes.
- **No artificial turn limits:** Runs until the task completes, asks a question, or is cancelled with `Esc`.

## Build & Run

Requires Linux (glibc, x86-64 or arm64), a C23 compiler, CMake 3.24+, `pkg-config`, GLib 2.72+, SQLite 3, `libcurl`, `json-glib-1.0`, `libcmark`, and Python 3 (for PTY tests). Ninja is optional.

```sh
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
./build/colo
```

The first CMake configure downloads the pinned [OpenTUI v0.9.9 native release](https://github.com/anomalyco/opentui/releases/tag/v0.9.9) and verifies its SHA-256. For offline builds, pass `-DOPENTUI_ROOT=/path/to/opentui`.

## Quickstart

Launch `./build/colo` inside any project directory:

1. Run **`/connect`** to configure your OpenAI-compatible endpoint (OpenAI, OpenRouter, TokenHarbor, Ollama, vLLM, or any custom `/v1` server) and API key.
2. Run **`/model`** to browse models fetched live from `/v1/models` (or type any custom model ID).
3. Run **`/effort`** to pick reasoning effort (`off`, `low`, `medium`, `high`).
4. Start chatting — `colo` streams replies and statuses live, runs workspace tools safely inside the project root, and tracks token & KV-cache hit rates in the sidebar.

### Interactive Commands

| Command | Action |
| --- | --- |
| `/connect [url] [key] [model]` | Open the endpoint & API key setup modal (or configure inline). |
| `/model [id]` | Browse live `/v1/models` with instant filtering, or set any model ID. |
| `/effort [off\|low\|medium\|high]` | Pick reasoning effort level. |
| `/compact` | Compact conversation context into a new epoch (`§compact` → `&handover`). |
| `/status` | Inspect endpoint, model, effort, epoch, token counts, and KV-cache hit rate. |
| `/thoughts [on\|off\|protocol]` | Toggle reasoning/thoughts display in chat, or enable protocol `&thoughts`. |
| `/read <path>[:from-to]` | Inspect a workspace file or directory directly. |
| `/todo` | Open the checklist overlay. |
| `/activity` | Expand or fold the latest tool activity group. |
| `/diff` | Review workspace Git changes (excluding `.env*` and `.colosseum/**`). |
| `/sessions`, `/resume <n>`, `/new` | Switch, delete, or start persistent SQLite workspace sessions. |
| `/theme` | Live-preview and save one of 8 themes (Aura, Catppuccin, Dracula, Nord, Gruvbox, Tokyo Night, GitHub Light, Solarized). |
| `/motion`, `/help`, `/quit` | Toggle animations, view shortcuts, or exit (`Ctrl+Q`). |

**Shortcuts:** `/` or `Ctrl+P` opens the command palette · `Shift+Enter` or `Ctrl+J` inserts a newline · `Esc` cancels an active turn or closes a modal · Drag across text to copy.

## Headless CLI & Composable Profiles

`colo` also runs headlessly for scripts, CI checks, or custom non-coding agents:

```sh
# Headless multi-step run (uses saved config or flags / env vars)
./build/colo --root . \
  --base-url https://api.openai.com/v1 \
  --model gpt-4.1-mini \
  --effort low \
  --prompt "Run the test suite and summarize any failures."

# Print a dynamically composed system prompt for a custom agent profile
./build/colo --print-prompt \
  --name TradeBot \
  --role "an automated execution agent" \
  --packs none \
  --no-thoughts --no-status --no-say

# Replay and validate a raw protocol transcript offline
printf '&status Checking\n&read README.md:1-5\n&end\n' |
  ./build/colo --memory --replay - --finish unknown
```

Environment variables (`COLOSSEUM_BASE_URL` / `OPENAI_BASE_URL`, `COLOSSEUM_API_KEY` / `OPENAI_API_KEY`, `COLOSSEUM_MODEL`, `COLOSSEUM_EFFORT`, `COLOSSEUM_REDUCED_MOTION=1`) are supported as fallbacks when no value is set in `config.ini`.

## Workspace Safety & Scratch Areas

- All file and shell paths are confined to the workspace root. Absolute paths, `..` traversal, symlinks escaping the root, `.git`, `.env`, and `.env.*` are rejected.
- Two paths inside `.colosseum/` are writable for the agent without cluttering your repository:
  - **`.colosseum/tmp/`** — temporary scratch scripts, smoke tests, and throwaway artifacts.
  - **`.colosseum/sketchpad/`** — persistent working notes and design sketches across turns and compactions.
- Session databases live in `$XDG_STATE_HOME/colosseum/` (pass `--memory` for an ephemeral in-memory session). Configuration and themes live in `$XDG_CONFIG_HOME/colosseum/`.

## Project Layout

```text
src/
  config.{h,c}     XDG config persistence (endpoint, API key, model, effort, UI/protocol flags)
  profile.{h,c}    Composable protocol profiles, command packs, INI profile loader
  prompt.c         Dynamic system prompt builder from active profile
  protocol.c       Colosseum v4.1 parser, completeness gate, lenient/strict validator
  workspace.c      Pinned directory-fd confined reader and writer
  tools.{h,c}      Full tool executor (&read cache, &write, &edit, &patch, &find, &grep, &mv, &rm, &bash, &bg*, &look, &fetch, &skill)
  llm.{h,c}        OpenAI-compatible SSE streaming client (libcurl + json-glib) & /v1/models fetcher
  agent.{h,c}      Agent loop, append-only KV-cache epochs, &ask pause/resume, Phase 1/2 compaction
  session.c        SQLite journal, turn timing, activity pairing
  main.c           CLI entrypoint (TUI, --prompt headless mode, --replay, --print-prompt)
tui/
  terminal.c       OpenTUI host, 60 fps event loop, raw-mode lifecycle
  view.c           Welcome screen, chat timeline, live streaming, modals (/connect, /model, /effort, /theme, /sessions, /diff, /todo)
  commands.c       Slash command dispatch, background workers, modal keybindings
  chat.c           Activity grouping & expandable traces
  art.c            Rotating 3D Braille Colosseum amphitheatre
  rich.c           CommonMark & syntax highlighting
  selection.c      Drag selection, Wayland/X11 clipboard service & OSC 52 fallback
  theme.c          Bundled palettes (Aura default)
tests/
  core.c           Unit tests (protocol, profiles, workspace, config, tools, SQLite journal)
  terminal.py      Real PTY end-to-end tests (TUI modals, resize, paste, scroll, clipboard, restore)
```

## License

[MIT](LICENSE)
