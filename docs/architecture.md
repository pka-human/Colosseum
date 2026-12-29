# Architecture & Development

Colosseum is a native C23 universal AI agent harness (`colo`, headless `colo-server`, and standalone `colo-core` library) with zero JavaScript or Python runtime in production.

---

## Project Layout

```text
include/
  colo-core.h      GLib-free public C ABI header for standalone colo-core (shared or static)

cmake/
  colo-core.pc.in  pkg-config descriptor for colo-core
  OpenTUI.cmake    Pinned OpenTUI v0.9.9 download & SHA-256 verification
  EmbedWebAssets.cmake  Optionally embeds web/ and docs/{addons,skills}.md into web_assets.h (COLOSSEUM_EMBED_WEB)
  WriteReleaseManifest.cmake  Writes share/colosseum/manifest.txt for updater stale-file pruning

src/
  -- colo-core (bare protocol + prompt + loop + optional HTTP LLM client; zero SQLite/LuaJIT/packs) --
  protocol.{h,c}   Colosseum &/§ parser, completion gate, tools_escape_sigils(), tools_tokenize()
  profile.{h,c}    Composable profiles, dynamic builtin pack/prompt-hook/Lua-loader registries, custom packs & Agents
  prompt.c         Minimal pack-agnostic system prompt composer driven by active profile & prompt hooks
  llm_types.c      Pure GLib LLM types, token estimator, provider backend registry
  core_loop.{h,c}  ColoCoreEngine, ColoLlmTransport, ColoHistoryStore, declarative turn control, steering queue
  colo_core_api.c  Public include/colo-core.h C ABI implementation
  config.{h,c}     XDG config persistence (multi-provider registry, 0600 key storage, effort, active agent)
  llm.{h,c}        OpenAI, Anthropic, and Google Gemini SSE streaming client (libcurl + native Windows CA + json-glib)
  models_db*.{h,c} Runtime 24h ETag-cached models.dev/api.json fetcher + air-gapped overrides

  -- colo-packs (9 independent C packs + tools + LuaJIT + MCP + browser + workspace + snapshot) --
  packs/           pack_dialog, pack_fs, pack_exec, pack_web, pack_vision, pack_swarm, pack_skills, pack_mcp, pack_browser, pack_install, packs_registry
  tools.{h,c}      Built-in tool executors, ToolContext (generic pack_states), cooperative cancel/yield hooks
  lua_pack.{h,c}   LuaJIT addon loader/executor, watch() hooks, sandboxed &lua runtime tool
  mcp.{h,c}        MCP JSON-RPC 2.0 client (stdio & Streamable HTTP)
  browser.{h,c}    Headless Edge/Chrome/Chromium CDP controller over loopback WebSocket
  workspace.{h,c}  Pinned directory-fd reader/writer with secret & .colosseum/ policy enforcement
  snapshot.{h,c}   Instant copy-on-write per-file backups under <state>/colosseum/undo/ for /undo & /redo

  -- colo-runtime (SQLite + Gladius + full Agent orchestrator) --
  session.{h,c}    SQLite journal (WAL), turn timing, activity pairing, undo metadata, Markdown export
  gladius.{h,c}    Arena.ai stateful session client registered via llm_register_provider_backend()
  agent.{h,c}      Full Agent orchestrator, colo_runtime_init(), KV-cache epochs, no_workspace-aware §env, subagents, compaction

  -- colo-runtime-ui & executables --
  builder.{h,c}    Sandboxed AI Studio builder for packs, agents & skills
  themes.{h,c}     30 shared color palettes (dark & light) used by both TUI and Web UI
  updater.{h,c}    GitHub Releases self-updater (atomic Unix rename + execv, Windows NTFS rename + child-wait proxy)
  server.{h,c}     Zero-dependency C23 HTTP/1.1 + SSE server, --no-workspace mode, concurrent multi-session agent pool
  main.c           CLI entrypoint (interactive TUI, serve/web/daemon/stdio, --prompt [--json], --replay, pack, agent, update)
  arena.h          Umbrella header re-exporting protocol.h, workspace.h, session.h

web/
  index.html       Single-page Web UI (Chat, Packs Studio, 30-Theme Gallery, Providers, Backend API)
  styles.css       Flat, neutral, theme-driven stylesheet
  src/*.ts         TypeScript source parts of the zero-dependency SSE + REST client (concatenated in order)
  app.js           Generated from src/*.ts (esbuild) and committed; shipped in share/colosseum/web/
  mark.svg         Colosseum SVG emblem (shipped in share/colosseum/web/)

tui/
  ui.h             Shared TUI state, hit-testing actions, selection & image cache structs
  terminal.c       OpenTUI v0.9.9 host, 60 fps event loop, raw-mode lifecycle, scene frame presentation
  view.c           Welcome screen, chat timeline, live streaming, numbered &write, modals, scroll lock
  commands.c       Slash commands (including /packs), keyboard-only & mouse input dispatch, background worker threads
  chat.c           Activity grouping & expandable turn traces
  image.c          Native OpenTUI image decoder/downscaler (≤480×300) with per-frame eviction
  selection.c      Content-only drag/double-/triple-click selection, Wayland/X11 clipboard & OSC 52
  rich.c           CommonMark (libcmark) + syntax highlighting
  art.c            Aspect-ratio-locked rotating 3D Braille Colosseum amphitheatre
  diff.c           Async workspace `git diff` reader

packaging/windows/
  colosseum.ico    Multi-resolution Windows application icon
  colosseum.rc     Windows PE version & icon resource compiled into colo.exe
  colosseum.nsi    NSIS Modern UI 2 per-user Windows Setup installer (PATH + Start Menu + Uninstaller)
  install.ps1      Portable PowerShell user installer (PATH + Start Menu shortcuts)
  uninstall.ps1    Portable uninstaller
  colo.cmd         Portable CLI launcher
  colo-web.cmd     One-click local Web UI launcher

bench/
  run_bench.py     Cross-platform Colosseum vs OpenCode benchmark runner (Linux/macOS/Windows; cost, tokens, KV-cache, hidden tests)
  tasks/           5 multi-file C engineering tasks
  graders/         Independent hidden acceptance test suites

tests/
  colo_core_c_api.c  GLib-free public C ABI smoke test (links only colo-core)
  core_isolated.c    Isolated bare protocol + engine test (links only colo-core)
  core.c             Full GLib unit & integration tests (protocol, agents, packs, themes, HTTP/SSE server, multi-session pool, workspace, config, tools, undo, swarm, SQLite)
  terminal.py        Real PTY end-to-end tests (TUI modals, keyboard-only, paste, scroll, images, resize)
```

---

## Persistence, Safety & Memory

- **Configuration:** Saved to `$XDG_CONFIG_HOME/colosseum/config.ini` with `0600` permissions; selected theme saved alongside it.
- **Sessions:** Stored per workspace hash in `$XDG_STATE_HOME/colosseum/<sha256>.sqlite3` (`turns`, `events`, `timing`, `undo_files`, `sessions`, and `redo_*` archive tables). Use `--memory` for ephemeral runs.
- **Copy-on-write `/undo` & persistent `/redo`:** Before mutating any workspace file, only that exact file's pre-image (or creation marker) is recorded under `<state>/colosseum/undo/`. Undone turns are archived in SQLite (conversation rows and file backups) and the post-turn file state is kept under `<state>/colosseum/redo/`, so `/redo` restores both the conversation and the files in LIFO order. No full-tree Git scans, sub-millisecond dispatch latency even in multi-gigabyte directories.
- **Workspace policy:** Relative, absolute, and `~/` paths are supported; `.git`, `.env`, `.env.*`, and internal `.colosseum/` paths (other than `.colosseum/tmp/` and `.colosseum/sketchpad/`) are blocked from writes.
- **Zero-leak terminal images:** Expanded `&look` previews decode, downscale immediately, destroy the full-resolution OpenTUI image handle, cap live thumbnails at 4, and run `image_cache_prune()` every frame so any collapsed, offscreen, or modal-covered image is destroyed immediately.

---

## Building & Testing

### Requirements

Linux (glibc, x86-64 or arm64), C23 compiler (GCC 13+ / Clang 17+), CMake 3.24+, `pkg-config`, GLib 2.72+, SQLite 3, `libcurl`, `json-glib-1.0`, `libcmark`, and Python 3 (for PTY tests). Ninja is optional.

### Release Build

```sh
cmake -S . -B build -G Ninja
cmake --build build -j
ctest --test-dir build --output-on-failure
```

### Offline OpenTUI Build

The first configure downloads the pinned OpenTUI v0.9.9 native archive and verifies its SHA-256. To build offline using a pre-extracted archive:

```sh
cmake -S . -B build -G Ninja -DOPENTUI_ROOT=/path/to/opentui
```

### AddressSanitizer + UBSan Build

```sh
cmake -S . -B build-asan -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
cmake --build build-asan -j
ASAN_OPTIONS=detect_leaks=0 ctest --test-dir build-asan --output-on-failure
```
