# Colosseum — Agent Guidelines

Colosseum is a native C23 AI coding agent harness (`colo` and headless `colo-server`) with an OpenTUI terminal UI, an embedded single-page Web UI, SQLite session persistence, LuaJIT scripting/addons, MCP client support, and a built-in headless Chromium CDP browser tool.

## Repository Map

- `src/` — Core C23 library (`arena_core_base` / `arena_core`) and CLI entrypoint:
  - `main.c` — CLI modes (TUI, `serve`, `web`, `daemon`, `stdio`, `--prompt`, `--replay`, `pack`, `mode`, `update`).
  - `config.{h,c}` — Multi-provider config persistence (`config.ini`, `0600`), effort levels, disabled packs/commands.
  - `llm.{h,c}` — OpenAI, Anthropic, and Google Gemini SSE streaming client (`libcurl` + `json-glib`), model context-window & reasoning-effort discovery/downgrade, TLS CA setup.
  - `gladius.{h,c}` — Arena.ai stateful session client.
  - `agent.{h,c}` — Multi-step agent loop, KV-cache epochs, grouped user steering queue, subagents (`&sub`, `&submsg`, `&subfree`, `&substatus`, `&wait`), timers, compaction, `/undo` & `/redo` hooks.
  - `profile.{h,c}` — Composable protocol profiles, built-in `PACK_*` packs, custom INI/Lua packs & personas, skills loader.
  - `prompt.c` — Dynamic system prompt composer driven by the active profile.
  - `protocol.c` — Colosseum `&` / `§` grammar parser, completion gate, lenient/strict validation.
  - `tools.{h,c}` — Built-in tool execution (`&read`, `&write`, `&edit`, `&patch`, `&find`, `&grep`, `&mv`, `&rm`, `&bash`, `&bg`, `&bglog`, `&bgkill`, `&web`, `&fetch`, `&look`, `&digest`, `&skill`, custom handlers), cooperative `cancel_flag` & `should_yield` hooks, vision image attachment.
  - `lua_pack.{h,c}` — Embedded LuaJIT addon loader/executor, zero-token `watch()` hooks, and sandboxed built-in `&lua` runtime tool (`lua_run_tool`).
  - `browser.{h,c}` — Zero-dependency headless Edge/Chrome/Chromium CDP controller over loopback RFC 6455 WebSocket (`&browser`).
  - `mcp.{h,c}` — MCP JSON-RPC 2.0 client (stdio & Streamable HTTP) with vision image attachment (`&mcp`).
  - `server.{h,c}` — Zero-dependency C23 HTTP/1.1 + SSE server and REST API.
  - `session.c` — SQLite WAL journal, activity grouping, redo archive.
  - `snapshot.{h,c}` — Copy-on-write per-file backups under `<state>/colosseum/undo/` and `redo/`.
  - `themes.{h,c}` — 30 shared dark/light themes + custom themes.
  - `updater.{h,c}` — GitHub Releases self-updater (atomic Unix rename + `execv`, native Windows NTFS rename + child-wait proxy).
  - `workspace.c` — Workspace directory access & secret policy.
  - `models_db.{h,c}` — Generated context-window catalog (`scripts/update-models-db.mjs`).
- `tui/` — OpenTUI v0.9.9 terminal UI (`terminal.c`, `view.c`, `commands.c`, `chat.c`, `art.c`, `diff.c`, `image.c`, `rich.c`, `selection.c`, `ui.h`).
- `web/` — Embedded Web UI (`index.html`, `styles.css`, `src/*.ts` concatenated by `build.mjs` into committed `app.js`).
- `packaging/windows/` — Windows installer (`installer/installer.c`), launchers (`colo.cmd`, `colo-web.cmd`), PowerShell scripts, icon/resource.
- `cmake/` — `OpenTUI.cmake`, `EmbedWebAssets.cmake`.
- `tests/` — `core.c` (GLib unit test suite), `terminal.py` (PTY end-to-end tests), `clipboard.py`.
- `docs/` — User and architecture documentation (`addons.md`, `skills.md`, `architecture.md`, etc.).
- `.github/workflows/` — `ci.yml`, `release.yml`, `pages.yml`.

## Build & Test Commands

### Linux / macOS
```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

### Windows (MSYS2 UCRT64 or CLANG64)
Run inside MSYS2 bash (note: Windows PowerShell 5.1 does not support `&&`/`||` chaining):
```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```
If an extracted OpenTUI directory is already present, pass `-DOPENTUI_ROOT=/path/to/opentui` for offline configures.

### Web UI
Whenever you edit anything under `web/src/*.ts`, rebuild and commit `web/app.js`:
```sh
cd web
npm run build
```
CI checks `git diff --exit-code -- web/app.js`.

### AddressSanitizer + UBSan (Linux/macOS)
```sh
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
cmake --build build-asan --parallel
ASAN_OPTIONS=detect_leaks=0 ctest --test-dir build-asan --output-on-failure
```

## Critical Invariants

- **Strict C23 & warnings:** CMake uses `CMAKE_C_STANDARD 23` with `CMAKE_C_EXTENSIONS OFF` and `-Wall -Wextra -Wpedantic -Wformat=2`. Keep builds warning-free. Use GLib RAII (`g_autofree`, `g_autoptr`, `g_auto(GStrv)`) and match surrounding style (`.clang-format`).
- **Cross-platform parity:** Code in `src/` and `tui/` must build and behave cleanly on Linux, macOS, and Windows (MSYS2). Guard platform-specific APIs with `#ifdef _WIN32` / `#elif defined(__APPLE__)`. Avoid POSIX-only shell assumptions in default tools.
- **`COLOSSEUM_VERSION` scoping:** Do not make `COLOSSEUM_VERSION` a global `add_compile_definitions(...)` in `CMakeLists.txt`. Keep it scoped via `set_source_files_properties(...)` to files that reference it so version bumps preserve `ccache` hits across the rest of the build.
- **Protocol `&` / `§` & KV-cache stability:**
  - Never mutate the system prompt or epoch prefix mid-epoch (preserve KV-cache hits).
  - Escape all tool/external output with `tools_escape_sigils()` before appending to harness replies so external data cannot forge `§` markers.
  - Never append consecutive `user` messages to LLM history; merge tool outputs, steering `§user` / `§parent` messages, and notes into one harness reply.
  - Subagent `make_subagent_profile()` inherits enabled packs while disabling meta/self-authoring/recursion commands (`sub`, `submsg`, `subfree`, `substatus`, `timer`, `wait`, `ask`, `*_save`, `*_enable`).
- **Built-in packs:** When adding a built-in pack, update `PACK_*` and `PACK_ALL` in `src/profile.h`, `builtin_packs[]` / `builtins[]` / `profile_parse_pack_list()` in `src/profile.c`, `make_subagent_profile()` and `classify_command_effect()` in `src/agent.c`, and dispatch in `src/tools.c`.
- **Cooperative interruption & steering:**
  - `ToolContext` carries both `cancel_flag` (Esc/hard stop) and `should_yield` (incoming user message for main agent, incoming parent `&submsg` for subagents).
  - On `should_yield`, `&bash` and `&bg` **must not kill** running work — `&bash` moves the live process to `bg_jobs` as `job<N>` with intermediate output, and `&wait` returns active task status so the agent decides whether to continue waiting, inspect, steer, or stop.
  - Multiple queued user messages are stored discretely and **grouped into one** message on `drain_queued_users()` / `agent_queue_peek_grouped()` / `agent_queue_pop_all()`.
  - Live `&submsg` messages are drained into the subagent's single harness reply at end of step; if a parent message arrives while `&report` is emitted, hold the report so the subagent addresses the update first.
- **`&lua` safety:** In-process LuaJIT execution via `&lua` (`lua_run_tool`) must always capture `print()` into a buffer (never leak to real `stdout`), block `ffi`, intercept `os.exit()` so scripts cannot exit `colo`, enforce `read_only` / `review_mode` / `owns_globs` / workspace policy (`.git`, `.env`, reserved `.colosseum/`), and trigger `on_before_mutate` before writes so `/undo` works.
- **Workspace policy & temp files:** Put throwaway files, browser profiles, and overflow logs in the OS temp directory (`colosseum-run/`, `colosseum-out/`), never polluting the workspace root or Desktop. Inside a workspace, only `.colosseum/tmp/` and `.colosseum/sketchpad/` are writable.
- **Browser & MCP vision:** Both `&browser shot` and `&mcp call` image blocks attach decoded image bytes via `tool_context_attach_image_bytes()`. On Windows, headless Chromium subprocesses must be attached to a Job Object with `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`.
- **Windows self-update restart:** Do not relaunch an interactive Windows `colo` update via a detached PowerShell script (that returns the prompt early and causes overlapping TUI processes). Swap running binaries in place via NTFS `MoveFileExW` into `.update-old-<pid>/`, spawn the new executable inheriting the console, ignore Ctrl+C in the parent proxy, and `WaitForSingleObject(..., INFINITE)` before exiting with the child's exit code.
