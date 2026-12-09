<br>

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/logo-dark.svg">
    <img src="docs/logo-light.svg" alt="Colosseum" width="340">
  </picture>
</p>

<p align="center">
  A native C23 coding agent harness for OpenAI-compatible endpoints &amp; Gladius (Arena.ai).<br>
  Plain-text <code>&amp;</code> protocol · warm KV-cache epochs · per-role model routing · zero JS runtime.
</p>

<p align="center">
  <a href="#quickstart">Quickstart</a>&nbsp;&nbsp;·&nbsp;
  <a href="docs/tui.md">TUI &amp; Keys</a>&nbsp;&nbsp;·&nbsp;
  <a href="docs/protocol.md">Protocol</a>&nbsp;&nbsp;·&nbsp;
  <a href="docs/profiles.md">Profiles &amp; CLI</a>&nbsp;&nbsp;·&nbsp;
  <a href="docs/architecture.md">Architecture</a>&nbsp;&nbsp;·&nbsp;
  <a href="LICENSE">MIT</a>
</p>

<br>

**Colosseum** (`colo`) is a fast, native terminal agent harness built on the plain-text `&` Colosseum v4.1 protocol and [OpenTUI](https://github.com/anomalyco/opentui). Models emit simple line-oriented command blocks instead of JSON tool calls while the harness keeps the prompt cache warm across long multi-step sessions.

## Why Colosseum

- **Plain-text `&` protocol (v4.1 rev. v8.0):** Full file, shell, background-job, web, native vision (`&look`), reducer (`&digest`), timer, and subagent/critique (`&sub`, `role=review`) toolset without JSON schema bloat.
- **Warm KV-cache epochs:** Append-only history with a static primer and warm-cache `/compact` (`§compact` → `&handover`) keeps cache hit rates around 80–95%+.
- **Native keyboard-first TUI:** 60 fps OpenTUI interface with 100% keyboard navigation + full mouse support, multi-provider switching (`/providers`, `/connect`, `/model` with per-role `Main`/`Explore`/`Work`/`Review`/`Title` tabs), automatic **Gladius** Arena.ai native API integration (`/gladius`, `/prepare`, `/prepared`, ZeBench prepared frontier picker, single-channel battle mode), copy-on-write `/undo` & `/redo`, scroll-lock with `↓ Bottom`, numbered `&write` diffs, inline `&look` image previews with automatic eviction, and 8 themes.
- **Composable profiles:** Enable or strip any command pack (`core`, `fs`, `exec`, `web`, `vision`, `subagents`, `skills`) or individual block (`&thoughts`, `&status`, `&say`) via CLI flags or INI files — including headless non-coding agents.

## Quickstart

Download a prebuilt archive for **Linux (x64/arm64)**, **macOS (arm64/x64)**, or **Windows (x64)** from [GitHub Releases](https://github.com/pka-human/Colosseum/releases), extract it, and run `./colo` (or `colo.exe`).

Or build from source on Linux, macOS, or Windows (MSYS2 UCRT64) with a C23 compiler, CMake 3.24+, `pkg-config`, GLib 2.72+, SQLite 3, `libcurl`, `json-glib-1.0`, and `libcmark`:

```sh
cmake -S . -B build -G Ninja
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/colo
```

Inside `colo`:

1. **`/connect`** — add an OpenAI-compatible provider (presets `1..5` for OpenAI, OpenRouter, TokenHarbor, DeepSeek, Ollama) or **`6:Gladius`** (auto-starts `gladius serve` for Arena.ai native streaming, prepared ZeBench frontiers & single-channel battles). Manage multiple endpoints anytime via **`/providers`** or **`/gladius`**.
2. **`/model`** — pick models for `Main` as well as optional per-role overrides (`Explore`, `Work`, `Review`, `Title`) via `Alt+1..5` or `/model <role> <id>`. On Gladius, browse curated **prepared frontier chats** (with ZeBench scores and opponent siblings), `frontier`, `battle:a`/`b`, and direct models.
3. **`/effort`** — choose reasoning depth (`off`, `low`, `medium`, `high`).
4. **Chat** — reference files with `@file`, paste directly with `Ctrl+V`, toggle thoughts with `/thinking`, undo turns & files with `/undo`, or stop a turn with `Esc` twice.

Or run headlessly:

```sh
./build/colo --root . --prompt "Run the test suite and fix any failures."
```

## Documentation

| Guide | Covers |
| --- | --- |
| **[TUI & Controls](docs/tui.md)** | All slash commands, full keyboard-only & mouse shortcuts, scroll-lock, inline `&look` previews, clipboard & themes. |
| **[Protocol v4.1](docs/protocol.md)** | Plain-text `&` command reference, subagents & critique, KV-cache compaction, `.colosseum/tmp/` & `.colosseum/sketchpad/`. |
| **[Headless CLI & Profiles](docs/profiles.md)** | `--prompt`, `--replay`, `--print-prompt`, env vars, composable packs & custom INI agent profiles. |
| **[Architecture & Dev](docs/architecture.md)** | Codebase layout (`src/`, `tui/`, `tests/`), SQLite & copy-on-write `/undo`, offline builds & ASan/UBSan tests. |

## License

[MIT](LICENSE)
