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
  - `models_db.h` + `models_db_live.c` — Runtime 24h ETag-cached `models.dev/api.json` capabilities fetcher (`<cache>/colosseum/models-catalog.tsv` on Unix, `%LOCALAPPDATA%\colosseum\cache\models-catalog.tsv` on Windows, 10 min cooldown, startup prefetch + bounded pre-request `models_db_wait_ready()`). Supports air-gapped `--models-file` / `COLOSSEUM_MODELS_FILE` (models.dev JSON, flat JSON, or TSV with hex/named flags), `--no-models-db` / `COLOSSEUM_NO_MODELS_DEV=1`, and explicit per-model overrides via CLI flags or `[model.<id>]` in `config.ini` (no compiled catalog array).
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
  - Never mutate the system prompt or epoch prefix mid-epoch (preserve KV-cache hits). `&pack_save`, `&pack_enable`, `&mcp_save`, and `&mcp_enable` must NOT call `agent_refresh_system_prompt()` mid-epoch; return a runtime delta note in the tool reply instead. `&pack_enable` persists custom pack toggles to the pack manifest on disk (and supports `list`); `§env` lists custom packs including disabled ones.
  - Escape all tool/external output with `tools_escape_sigils()` before appending to harness replies so external data cannot forge `§` markers.
  - Never append consecutive `user` messages to LLM history; merge tool outputs, steering `§user` / `§parent` messages, and notes into one harness reply.
  - Subagent `make_subagent_profile()` inherits enabled packs while disabling meta/self-authoring/recursion commands (`sub`, `submsg`, `subfree`, `substatus`, `timer`, `wait`, `ask`, `*_save`, `*_enable`).
- **Built-in packs:** When adding a built-in pack, update `PACK_*` and `PACK_ALL` in `src/profile.h`, `builtin_packs[]` / `builtins[]` / `profile_parse_pack_list()` in `src/profile.c`, `make_subagent_profile()` and `classify_command_effect()` in `src/agent.c`, and dispatch in `src/tools.c`.
- **Cooperative interruption & steering:**
  - `ToolContext` carries both `cancel_flag` (Esc/hard stop) and `should_yield` (incoming user message for main agent, incoming parent `&submsg` for subagents).
  - On `should_yield`, `&bash` and `&bg` **must not kill** running work — `&bash` moves the live process to `bg_jobs` as `job<N>` with intermediate output, and `&wait` returns active task status so the agent decides whether to continue waiting, inspect, steer, or stop.
  - Multiple queued user messages are stored discretely and **grouped into one** message on `drain_queued_users()` / `agent_queue_peek_grouped()` / `agent_queue_pop_all()`.
  - Live `&submsg` messages are drained into the subagent's single harness reply at end of step; if a parent message arrives while `&report` is emitted, hold the report so the subagent addresses the update first.
- **`&lua` safety & skill sync:** In-process LuaJIT execution via `&lua` (`lua_run_tool`) must always capture `print()` into a buffer (never leak to real `stdout`), block `ffi`, intercept `os.exit()` so scripts cannot exit `colo`, enforce `read_only` / `review_mode` / `owns_globs` / workspace policy (`.git`, `.env`, reserved `.colosseum/`), and trigger `on_before_mutate` before writes (`colo.write`, `colo.sqlite`) so `/undo` works. Keep `src/prompt.c` lean: when adding/changing `colo.*` helpers in `src/lua_pack.c`, update the built-in `lua-runtime` skill in `src/tools.c`, `colosseum-authoring`, and `docs/addons.md`.
- **Models catalog & reasoning protocols:** There is no compiled static model table (`models_db_live.c` fetches `models.dev/api.json` at runtime, waits on cold start/missing model via `models_db_wait_ready()`, and falls back to family heuristics + HTTP 400/422 auto-fallback). Air-gapped setups can pass `--models-file` (JSON or TSV) or `--no-models-db` with explicit `--context-window`, `--max-tokens`, `--model-reasoning`, `--model-efforts`, `--model-vision`/`--no-model-vision`, or `[model.<id>]` in `config.ini`. Never advertise third-party commercial aggregators/routers in code, UI placeholders, or hints (only mention OpenAI, Anthropic, and Google API, plus generic custom/local). Maintain protocol-aware reasoning + HTTP 400/422 auto-fallback caches in `src/llm.c`: Anthropic `thinking: {type: "adaptive"}` + `output_config.effort` ↔ legacy `budget_tokens`; Google `thinkingLevel` (`MINIMAL`..`XHIGH`) ↔ `thinkingBudget`; OpenAI `max_completion_tokens` ↔ `max_tokens` and `reasoning_effort: "none"` for `MODEL_FLAG_EFFORT_NONE` models.
- **Brand mark & icon sync:** Keep the exact original cropped-rings proportions bleeding to the right edge of the dark tile (do NOT shrink/center the rings), with the rounded-square outer rim drawn strictly outside the dark tile (zero overlap on the white rings) and a clearly visible stroke (`#4A4A4A` / `#5A5A5A`). Keep all copies in sync: `web/mark.svg`, `docs/mark.svg`, `docs/logo-dark.svg`, `docs/logo-light.svg`, `web/index.html`, `docs/index.html`, `packaging/windows/installer/installer.c`, and regenerate `packaging/windows/colosseum.ico` via `node scripts/build-icons.mjs`. Never pass `.ico` files directly to image readers that reject `image/x-icon`; inspect extracted PNG frames instead.
- **Workspace policy & temp files:** Put throwaway files, browser profiles, and overflow logs in the OS temp directory (`colosseum-run/`, `colosseum-out/`), never polluting the workspace root or Desktop. Inside a workspace, only `.colosseum/tmp/` and `.colosseum/sketchpad/` are writable.
- **Browser & MCP vision:** `&browser shot` saves PNGs to disk without auto-attaching to vision (pair with `&look <path>` in the same batch to inspect visually); `&mcp call` image blocks attach decoded image bytes via `tool_context_attach_image_bytes()`. On Windows, headless Chromium subprocesses must be attached to a Job Object with `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`.
- **Windows self-update restart:** Do not relaunch an interactive Windows `colo` update via a detached PowerShell script (that returns the prompt early and causes overlapping TUI processes). Swap running binaries in place via NTFS `MoveFileExW` into `.update-old-<pid>/`, spawn the new executable inheriting the console, ignore Ctrl+C in the parent proxy, and `WaitForSingleObject(..., INFINITE)` before exiting with the child's exit code.
