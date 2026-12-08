<br>

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/logo-dark.svg">
    <img src="docs/logo-light.svg" alt="Colosseum" width="340">
  </picture>
</p>

<p align="center">
  A native C23 coding agent harness for any OpenAI-compatible endpoint.<br>
  Plain-text <code>&amp;</code> protocol, no JSON tool calls, no JavaScript runtime.
</p>

<p align="center">
  <a href="#build--run">Build</a>&nbsp;&nbsp;·&nbsp;
  <a href="#quickstart">Quickstart</a>&nbsp;&nbsp;·&nbsp;
  <a href="#interactive-commands">Commands</a>&nbsp;&nbsp;·&nbsp;
  <a href="#headless-cli--composable-profiles">Headless</a>&nbsp;&nbsp;·&nbsp;
  <a href="LICENSE">MIT</a>
</p>

<br>

**Colosseum** (binary: `colo`) speaks the plain-text `&` Colosseum v4.1 protocol: models emit line-oriented command blocks instead of JSON tool calls, and the harness keeps the KV cache warm across the whole session.

## Highlights

- **Plain-text `&` protocol (v4.1 rev. v8.0):** Models speak simple line-oriented `&` command blocks across the full spec: files (`&read`, `&write`, `&edit`, `&patch`, `&find`, `&grep`, `&mv`, `&rm`), shell/async (`&bash`, `&bg`, `&bglog`, `&bgkill`, `&timer`, `&wait`), web/vision/reducers (`&web`, `&fetch`, `&look`, `&digest`, `&skill`), and swarm/critique (`&sub`, `&submsg`, `&subfree`, `&report`, built-in `design-review` skill). Batches execute in order with atomic multi-pair edits, stale-read protection, unchanged-read caching, and spill-file truncation.
- **Subagents & independent critique:** Spawn concurrent `role=explore`, `role=work` (with disjoint `owns=<globs>` enforcement), and `role=review` critic subagents (max 3 rounds/turn, no `fork`, persistent `.colosseum/reports/<name>-<round>.md`, plateau detection `§remind review-plateau`).
- **Composable profiles & custom agents:** Every command pack (`core`, `fs`, `exec`, `web`, `vision`, `subagents`, `skills`) and individual block (`&thoughts`, `&status`, `&say`, `&plan`, `&todo`) can be toggled or extended with custom commands via CLI flags or INI profiles. Disable `&say` for headless workers/bots, rename the agent, and generate the matching system prompt dynamically.
- **Multi-provider management in-app:** Launch `colo`, run `/connect` (with quick presets for OpenAI, OpenRouter, TokenHarbor, DeepSeek, Ollama) to add providers, `/providers` to switch/edit/delete saved endpoints, `/model` to pick from live `/v1/models` for the active provider, and `/effort` to choose reasoning depth. Credentials persist to `$XDG_CONFIG_HOME/colosseum/config.ini` (`0600`).
- **KV-cache epochs & `/compact`:** Append-only conversation epochs with a static 3-turn calibration primer and stable `prompt_cache_key` keep prompt cache hit rates high (typically 80–95%+). `/compact` (and automatic threshold compaction) runs a warm-cache `§compact` → `&handover` summary (with mechanical fallback) into a fresh epoch while keeping the prefix warm.
- **Instant copy-on-write `/undo` & `/redo`:** Before mutating any file (`&write`, `&edit`, `&patch`, `&mv`, `&rm`), `colo` backs up only that exact file into `.colosseum/undo/` (zero scan latency, zero disk bloat even on large directories like `~/Desktop`). `/undo` rolls back the turn, restores/removes touched files, and returns the prompt to the composer.
- **Reasoning & thoughts:** Provider `reasoning_content` streams cleanly without polluting protocol commands; thoughts are hidden by default (showing live statuses only) and can be toggled anytime via `/thinking` or `/thoughts` (or clicking `thoughts:on/off` in the header), with expandable UTF-8-safe thinking cards.
- **Native OpenTUI interface:** Full mouse + keyboard navigation (clickable headers, sidebar, welcome rows, modals, buttons, mid-turn expandable statuses, numbered `&write` code blocks excluded from drag-selection, and expandable `&look` inline terminal image previews via OpenTUI Kitty/Sixel/half-blocks with immediate offscreen/collapse eviction), preserved chat scroll position while reading earlier messages with a floating `↓ Bottom` button (`↓` / `End`), message queueing while working, automatic LLM session title generation (`--no-auto-title`), CommonMark + syntax highlighting, interactive `&ask` docks, `@file` autocomplete, content-only drag/double-/triple-click selection, `Ctrl+V` clipboard paste with yellow `[Pasted ~N lines]` chips, double-`Esc` turn cancellation, SQLite session history, and 8 themes.
- **No artificial turn limits:** Runs until the task completes, asks a question, or is cancelled with double-`Esc` (`Ctrl+C` cancels immediately).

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

1. Run **`/connect`** to add an OpenAI-compatible provider (OpenAI, OpenRouter, TokenHarbor, DeepSeek, Ollama, vLLM, or any custom `/v1` server). Manage multiple endpoints anytime via **`/providers`**.
2. Run **`/model`** to browse models fetched live from `/v1/models` for the active provider (or type any custom model ID, or press `Tab` to switch provider).
3. Run **`/effort`** to pick reasoning effort (`off`, `low`, `medium`, `high`).
4. Start chatting — use `@file` to reference workspace files, `Ctrl+V` to paste (large blocks collapse cleanly into `[Pasted ~N lines]`), click activity rows anytime (even mid-turn) to inspect tool traces, and drag across message content to copy.

### Interactive Commands

| Command | Action |
| --- | --- |
| `/providers [name]` | Switch, edit, add, or delete saved OpenAI-compatible providers (`/provider`). |
| `/connect [url] [key] [model]` | Add a new provider with presets or configure inline. |
| `/model [id]` | Browse live `/v1/models` for the active provider, or set any custom model ID. |
| `/effort [off\|low\|medium\|high]` | Pick reasoning effort level. |
| `/undo`, `/redo` | Undo last turn & restore modified/created files (`.colosseum/undo/`), or redo restored files. |
| `/compact` | Compact conversation context into a new epoch (`§compact` → `&handover`). |
| `/status` | Inspect active provider, model, effort, epoch, token counts, and KV-cache hit rate. |
| `/copy` | Copy the latest assistant reply to the clipboard. |
| `/export [path]` | Export the current session transcript to Markdown (default `.colosseum/sketchpad/session-NNN.md`). |
| `/rename <title>` | Rename the current session title. |
| `/thoughts`, `/thinking` | Show or hide model reasoning/thoughts in chat (`on\|off\|protocol`), or click `thoughts:on/off` in the header. |
| `/read <path>[:from-to]` | Inspect a workspace file or directory directly. |
| `/todo` | Open the checklist overlay. |
| `/activity` | Expand or fold the latest tool activity group. |
| `/diff` | Review workspace Git changes (excluding `.env*` and `.colosseum/**`). |
| `/sessions`, `/resume <n>`, `/new` | Switch, delete, or start persistent SQLite workspace sessions. |
| `/theme` | Live-preview (hover or ↑↓) and save one of 8 themes (Aura, Catppuccin, Dracula, Nord, Gruvbox, Tokyo Night, GitHub Light, Solarized). |
| `/motion`, `/help`, `/quit` | Toggle animations, view shortcuts, or exit (`Ctrl+Q`). |

**Shortcuts:** `/` or `Ctrl+P` opens commands · `@` autocompletes workspace files · `Ctrl+V` pastes directly from the desktop clipboard (no Shift needed; large pastes collapse into yellow `[Pasted ~N lines]` chips) · `Ctrl+Backspace` / `Ctrl+Delete` / `Ctrl+W` / `Alt+Backspace` delete words · `Ctrl+C` clears the current message (never exits; use `Ctrl+Q` or `/quit` to quit) · `↓` / `End` / `Ctrl+↓` (or click `↓ Bottom`) jumps back to the latest message · `Ctrl+A/E/K/U` & `Alt+B/F/D` edit text · `Shift+Enter` or `Ctrl+J` inserts a newline · `Esc` dismisses notices/modals, or press **`Esc` twice** to stop a running turn · Drag, double-click (word), or triple-click (line) on message content to copy.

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

- Relative paths resolve from the workspace root; absolute paths and `~/` paths are also supported. `.git`, `.env`, `.env.*`, and internal `.colosseum/` state directories remain protected.
- Two paths inside `.colosseum/` are writable for the agent without cluttering your repository:
  - **`.colosseum/tmp/`** — temporary scratch scripts, smoke tests, and throwaway artifacts.
  - **`.colosseum/sketchpad/`** — persistent working notes and design sketches across turns and compactions.
- Session databases live in `$XDG_STATE_HOME/colosseum/` (pass `--memory` for an ephemeral in-memory session; pass `--no-auto-title` to disable automatic LLM session title generation). Configuration and themes live in `$XDG_CONFIG_HOME/colosseum/`.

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
