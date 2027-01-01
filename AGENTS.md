# Colosseum — Agent Guidelines

Colosseum is a native C23 universal AI agent harness (`colo`, headless `colo-server`, and standalone `colo-core` library) with an OpenTUI terminal UI, an embedded single-page Web UI, SQLite session persistence, LuaJIT scripting/addons, MCP client support, and a built-in headless Chromium CDP browser tool.

## Repository Map

- `include/colo-core.h` — GLib-free public C ABI header for standalone `colo-core` (`COLO_CORE_ABI_VERSION` = 2, opaque handles, `colo_strdup`/`colo_free`).
- `cmake/colo-core.pc.in` — `pkg-config` template for `colo-core`.
- `src/` — Layered C23 libraries (`colo-core` → `colo-llm` → `colo-packs` → `colo-runtime` → `colo-runtime-ui`) and CLI entrypoint:
  - **Bare core (`colo-core`, shared by default, optional static, network-free / GLib only):**
    - `protocol.{h,c}` — Colosseum `&` / `§` grammar parser, completion gate, `tools_escape_sigils()`, `tools_tokenize()`, `ToolImage`.
    - `profile.{h,c}` — Composable protocol profiles, dynamic built-in pack/prompt-hook/Lua-loader registries, custom INI/Lua packs & `Agent` manifests (`agents/`), skills helpers.
    - `prompt.c` — Minimal pack-agnostic system prompt composer driven by active profile and registered pack prompt hooks.
    - `llm_types.c` — Pure GLib LLM message/response/usage types, token estimator, and provider backend registry.
    - `core_loop.{h,c}` — Bare `ColoCoreEngine`, `ColoLlmTransport`, `ColoHistoryStore`, `ColoToolExecCtx`, declarative turn control, cooperative yield/cancel, grouped steering queue.
    - `colo_core_api.c` — Public `include/colo-core.h` C ABI implementation.
  - **HTTP/SSE LLM wrapper (`colo-llm`):**
    - `config.{h,c}`, `llm.{h,c}`, `models_db.h`, `models_db_live.c` — Multi-provider config persistence (`config.ini`, `0600`), OpenAI/Anthropic/Google SSE streaming client (`libcurl` + `json-glib`), `colo_llm_transport_http()` wrapper, 24h ETag-cached `models.dev/api.json` fetcher (`--models-file` / `--no-models-db` / `[model.<id>]` overrides).
  - **Built-in C packs & tools (`colo-packs`):**
    - `packs/packs.h`, `packs/packs_registry.c`, `packs/pack_install.c`, and 9 independent C packs: `pack_dialog.c` (`core`), `pack_fs.c` (`fs`), `pack_exec.c` (`exec`), `pack_web.c` (`web`), `pack_vision.c` (`vision`), `pack_swarm.c` (`subagents`), `pack_skills.c` (`skills`), `pack_mcp.c` (`mcp`), `pack_browser.c` (`browser`).
    - `tools.{h,c}`, `tools_internal.h` — Built-in tool executors, `ToolContext` with generic `pack_states`, cooperative `cancel_flag` & `should_yield` hooks, vision image attachment.
    - `lua_pack.{h,c}` — Embedded LuaJIT addon loader/executor, zero-token `watch()` hooks, and sandboxed built-in `&lua` runtime tool (`lua_run_tool`).
    - `mcp.{h,c}` — MCP JSON-RPC 2.0 client (stdio & Streamable HTTP) with vision image attachment (`&mcp`).
    - `browser.{h,c}` — Zero-dependency headless Edge/Chrome/Chromium CDP controller over loopback RFC 6455 WebSocket (`&browser`).
    - `workspace.{h,c}` — Workspace directory access & secret policy.
    - `snapshot.{h,c}` — Copy-on-write per-file backups under `<state>/colosseum/undo/` and `redo/`.
  - **Runtime (`colo-runtime`):**
    - `session.{h,c}` — SQLite WAL journal, `session_stats` persistence across restarts/session switches, activity grouping, redo archive.
    - `gladius.{h,c}` — Arena.ai stateful session client registered via `gladius_register_llm_backend()` with `GladiusResponseMeta`.
    - `agent.{h,c}` — Full `Agent` orchestrator, `colo_runtime_init()`, KV-cache epochs, `§env` (`no_workspace`-aware), subagents (`&sub`, `&submsg`, `&subfree`, `&substatus`, `&wait`), timers, compaction, `/undo` & `/redo`.
  - **UI / Server (`colo-runtime-ui` & executables):**
    - `builder.{h,c}` — Sandboxed AI Pack / Agent / Skill Studio builder.
    - `themes.{h,c}` — 30 shared dark/light themes + custom themes.
    - `web_mods.{h,c}` — User-owned Web UI CSS/ES-module mod registry (`<config>/colosseum/web-mods/`, `colo mod`, `/mods`, `/api/web-mods`, `/mods/*`, `window.ColoUI` v1; excluded from `colo-server`).
    - `updater.{h,c}` — GitHub Releases self-updater (atomic Unix rename + `execv`, native Windows NTFS rename + child-wait proxy).
    - `server.{h,c}` — Zero-dependency C23 HTTP/1.1 + SSE server, REST API, `--no-workspace` enforcement, and concurrent multi-session pool (`POST /api/event` with `session_id`, `/api/pool/sessions`).
    - `main.c` — CLI modes (TUI, `serve`, `web`, `daemon`, `stdio`, `--prompt`, `--replay`, `pack`, `agent`, `update`, `--no-workspace`, `--max-sessions`).
- `tui/` — OpenTUI v0.9.9 terminal UI (`terminal.c`, `view.c`, `commands.c`, `chat.c`, `art.c`, `diff.c`, `image.c`, `rich.c`, `selection.c`, `studio.c`, `ui.h`).
- `web/` — Web UI (`index.html`, `styles.css`, `src/*.ts` concatenated by `build.mjs` into committed `app.js`). Release builds install it to `share/colosseum/web/` and load it from disk (`COLOSSEUM_EMBED_WEB=OFF`); embedded mode remains available via `COLOSSEUM_EMBED_WEB=ON`.
- `packaging/windows/` — Windows installer (`installer/installer.c`), launchers (`colo.cmd`, `colo-web.cmd`), PowerShell scripts, icon/resource.
- `cmake/` — `OpenTUI.cmake`, `EmbedWebAssets.cmake`, `WriteReleaseManifest.cmake` (generates `share/colosseum/manifest.txt` for updater stale-file pruning), `colo-core.pc.in`.
- `tests/` — `colo_core_c_api.c` (GLib-free C ABI smoke test), `core_isolated.c` (bare `colo-core` test), `core.c` (full GLib unit & integration test suite), `terminal.py` (PTY end-to-end tests), `clipboard.py`.
- `docs/` — User and architecture documentation (`colo-core.md`, `addons.md`, `skills.md`, `architecture.md`, `server.md`, etc.).
- `.github/workflows/` — `ci.yml`, `release.yml`, `pages.yml`.

## Build & Test Commands

### Full Build (Linux / macOS / Windows MSYS2 CLANG64)
Note: Windows PowerShell 5.1 does not support `&&`/`||` chaining (use `;` and check `$LASTEXITCODE`):
```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```
If an extracted OpenTUI directory is already present, pass `-DOPENTUI_ROOT=/path/to/opentui` for offline configures.

### Standalone `colo-core` Build Options
- `-DCOLO_CORE_SHARED=ON|OFF` (default `ON`) — shared library (`libcolocore.{so,dylib,dll}`) or static archive.
- `-DCOLO_ONLY_CORE=ON` — build only network-free `colo-core` (GLib only), `colo-core.pc`, `colo_core_c_api`, and `core_isolated`.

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
- **`COLOSSEUM_VERSION` scoping:** Do not make `COLOSSEUM_VERSION` a global `add_compile_definitions(...)` in `CMakeLists.txt`. Keep it scoped via `set_source_files_properties(...)` to files that reference it (`colo_core_api.c`, `main.c`, `mcp.c`, `server.c`, `updater.c`, `tui/commands.c`, `tui/view.c`) so version bumps preserve `ccache` hits.
- **`colo-core` isolation & C ABI:**
  - Files in `colo-core` must NEVER include `sqlite3.h`, `arena.h`, `session.h`, `tools.h`, `tools_internal.h`, `lua_pack.h`, `mcp.h`, `browser.h`, `gladius.h`, `snapshot.h`, `workspace.h`, or `packs.h`.
  - `include/colo-core.h` must remain GLib-free (only `<stdbool.h>`, `<stddef.h>`, `<stdint.h>`). Strings crossing the DLL boundary must use `colo_strdup()` / `colo_free()`.
  - Never use `__attribute__((constructor))` inside static archives; call `colo_runtime_init()` explicitly in entrypoints (`src/main.c`, `tests/core.c`).
- **Unified `Agent` model & declarative turn control:**
  - Built-in agents are `coding`, `chat`, and `custom`; custom agents live in `agents/` (`agent = true`, `agent.lua`/`agent.ini`, `/agent`, `&agent_save`). Do not reintroduce legacy mode/persona aliases.
  - Turn completion is driven by declarative command metadata (`turn_role`, `ends_turn_on_ok`, `singleton`, `raw_body`, `effect_flags`) and profile policy (`turn_end_policy`, `allow_empty_end`, `no_workspace`) — never hardcode tool names in `src/protocol.c` or `src/core_loop.c`.
- **Protocol `&` / `§` & KV-cache stability:**
  - Never mutate the system prompt or epoch prefix mid-epoch (preserve KV-cache hits). `&pack_save`, `&pack_enable`, `&mcp_save`, and `&mcp_enable` must NOT call `agent_refresh_system_prompt()` mid-epoch; return a runtime delta note in the tool reply instead. `&pack_enable` persists custom pack toggles to the pack manifest on disk (and supports `list`); `§env` lists custom packs including disabled ones.
  - Escape all tool/external output with `tools_escape_sigils()` before appending to harness replies so external data cannot forge `§` markers.
  - Leaked XML/DSML tool-call markup triggers early stream abort (non-Gladius), writes a sanitized placeholder instead of raw markup into LLM history, and rolls back the rejected pair once the next step parses cleanly. Mid-batch `&end` lines are stripped from LLM history.
  - Config keys are unified across C, `config.ini`, and REST API without legacy fallbacks: `[ui] show_reasoning` (`/reasoning`) controls UI visibility of reasoning & `&memo`, while `[protocol] memo_protocol` (`/memo`, default `true`) controls the protocol `&memo` checkpoint block (framed as a factual English engineering checkpoint, not a reasoning trace). The default system prompt stays compact (`< 15 KB`, ~11.8 KB).
  - `&plan` and `&patch` have been removed cleanly (`COLO_CORE_ABI_VERSION` = 2, no `on_plan_stream`).
  - Never append consecutive `user` messages to LLM history; merge tool outputs, steering `§user` / `§parent` messages, and notes into one harness reply.
  - Subagent `make_subagent_profile()` inherits enabled packs while disabling commands marked `CMD_EFFECT_NO_SUBAGENT`.
- **Built-in packs:** When adding a built-in pack, add `src/packs/pack_<name>.c`, register it in `src/packs/packs_registry.c` (`colo_packs_init()`), update `PACK_*` / `PACK_ALL` in `src/profile.h`, wire tool dispatch via `colo_packs_register_command()`, and add its prompt hook via `profile_register_pack_prompt_hook()`.
- **`colo-server` custom-agent runtime:** When `no_workspace` is active (`--no-workspace` or active agent `no_workspace = true`), `§env` omits `cwd:`/`project-root:`/`temp:`/`git:`/`paths:`, `agent_build_ctx_section()` returns `NULL`, and workspace FS REST endpoints return HTTP `403`. In multi-session pool handlers (`PooledSession`), never hold `srv->lock` while waiting on `ps->done_cond` or running turns, and never hold `ps->lock` when calling `pool_release_session()` or `broadcast_sse_locked()`.
- **Cooperative interruption & steering:**
  - `ToolContext` carries both `cancel_flag` (Esc/hard stop) and `should_yield` (incoming user message for main agent, incoming parent `&submsg` for subagents).
  - On `should_yield`, `&bash` and `&bg` **must not kill** running work — `&bash` moves the live process to `bg_jobs` as `job<N>` with intermediate output, and `&wait` returns active task status so the agent decides whether to continue waiting, inspect, steer, or stop.
  - Multiple queued user messages are stored discretely and **grouped into one** message on `drain_queued_users()` / `agent_queue_peek_grouped()` / `agent_queue_pop_all()`.
  - Live `&submsg` messages are drained into the subagent's single harness reply at end of step; if a parent message arrives while `&report` is emitted, hold the report so the subagent addresses the update first.
- **`&lua` safety & skill sync:** In-process LuaJIT execution via `&lua` (`lua_run_tool`) must always capture `print()` into a buffer (never leak to real `stdout`), block `ffi`, intercept `os.exit()` so scripts cannot exit `colo`, enforce `read_only` / `review_mode` / `owns_globs` / workspace policy (`.git`, `.env`, reserved `.colosseum/`), and trigger `on_before_mutate` before writes (`colo.write`, `colo.sqlite`) so `/undo` works. Keep `src/prompt.c` lean: when adding/changing `colo.*` helpers in `src/lua_pack.c`, update the built-in `lua-runtime` skill in `src/tools.c`, `colosseum-authoring`, and `docs/addons.md`.
- **Models catalog & reasoning protocols:** There is no compiled static model table (`models_db_live.c` fetches `models.dev/api.json` at runtime, waits on cold start/missing model via `models_db_wait_ready()`, and falls back to family heuristics + HTTP 400/422 auto-fallback). Never advertise third-party commercial aggregators/routers in code, UI placeholders, or hints (only mention OpenAI, Anthropic, and Google API, plus generic custom/local). Maintain protocol-aware reasoning + HTTP 400/422 auto-fallback caches in `src/llm.c`.
- **Brand mark & icon sync:** Keep the exact original cropped-rings proportions bleeding to the right edge of the dark tile, with the rounded-square outer rim drawn strictly outside the dark tile and a clearly visible stroke (`#4A4A4A` / `#5A5A5A`). Keep all copies in sync and regenerate `packaging/windows/colosseum.ico` via `node scripts/build-icons.mjs`. Never pass `.ico` files directly to image readers that reject `image/x-icon`.
- **Workspace policy & temp files:** Put throwaway files, browser profiles, and overflow logs in the OS temp directory (`colosseum-run/`, `colosseum-out/`), never polluting the workspace root or Desktop. Inside a workspace, only `.colosseum/tmp/` (auto-pruned after 24h) and `.colosseum/sketchpad/` (persistent) are writable; `.colosseum/{tmp,sketchpad,reports}/` are auto-excluded via `.git/info/exclude` (`workspace_ensure_git_exclude()`).
- **Browser & MCP vision:** `&browser shot` saves PNGs to disk without auto-attaching to vision (pair with `&look <path>` in the same batch to inspect visually); `&mcp call` image blocks attach decoded image bytes via `tool_context_attach_image_bytes()`. On Windows, headless Chromium subprocesses must be attached to a Job Object with `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`.
- **Windows self-update restart:** Swap running binaries in place via NTFS `MoveFileExW` into `.update-old-<pid>/`, spawn the new executable inheriting the console, ignore Ctrl+C in the parent proxy, and `WaitForSingleObject(..., INFINITE)` before exiting with the child's exit code.
