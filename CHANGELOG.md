# Changelog

All notable changes to Colosseum (`colo`) are documented in this file.

## [2.1.0] - 2027-01-01

Colosseum 2.1.0 introduces the user-owned Web UI Mod System (`web-mods/` + `window.ColoUI` v1) with full CLI and TUI management parity, externalizes Web UI assets to `share/colosseum/web/` with release manifest stale-file pruning, switches protocol working memory to `&memo` decoupled from UI reasoning visibility, compresses the default system prompt under 15 KB, adds custom pack prompt hooks, persists per-session token stats in SQLite, and fixes Linux/macOS bundled `libcolocore` packaging and CI PTY tests.

### Breaking Changes & Upgrade Notes
- **Windows upgrade from `v2.0.0`:** Release builds ship the Web UI externally in `share/colosseum/web/` with `COLOSSEUM_EMBED_WEB=OFF` (no embedded fallback). Because the `v2.0.0` Windows self-updater only copied `bin/` and root launcher scripts, Windows users upgrading from `v2.0.0` should reinstall once using the setup installer, `install.ps1`, or the full ZIP; subsequent updates (`2.1.0+`) copy `share/` and prune stale files automatically via `share/colosseum/manifest.txt`.
- **Removed `&plan` and `&patch`:** Removed cleanly across protocol, runtime, UI, and public C ABI (`COLO_CORE_ABI_VERSION` = 2, no `on_plan_stream`).
- **Renamed `&thoughts` to `&memo`:** Renamed to avoid frontier CoT-refusal heuristics and separated `[ui] show_reasoning` (`/reasoning`) from `[protocol] memo_protocol` (`/memo`, default `true`).

### Added
- **Web UI Mod System (`src/web_mods.{h,c}`, `src/server.{h,c}`, `src/main.c`, `tui/commands.c`, `web/`, `docs/web-mods.md`):**
  - User-owned global mod directory (`<XDG_CONFIG_HOME or user_config_dir>/colosseum/web-mods/<id>/`) that survives `colo update` and never executes JS from untrusted git workspaces.
  - Strict ID/path/symlink validation, manifest `mod.json` parsing/validation, auto-discovery of `style.css` and `mod.js`, generalized static asset serving from `--web-dir` / `share/colosseum/web/`, `/mods/<id>/<path>` with ETag/`304` and `X-Content-Type-Options: nosniff`, and REST API (`GET/POST /api/web-mods`, `POST /api/web-mods/reload`, `GET/PATCH/DELETE /api/web-mods/:id`).
  - Versioned `window.ColoUI` v1 frontend SDK (`ready`, `sse`, `view:change`, `session:change`, `theme:change`, `status:update`, `chat:render`, custom views, inspector tabs, topbar/composer actions, slash commands, tool renderers, message decorators, namespaced `storage(modId)`), Safe Mode (`?nomods=1` / `?safe=1` and `--no-web-mods` / `COLOSSEUM_NO_WEB_MODS=1`), and in-app **Web Mods** manager with file editor modal.
  - Full CLI (`colo mod [list|path|info|create|install|enable|disable|toggle|remove]`) and TUI (`/mods ...`) parity; excluded from `colo-core` and `colo-server`.
- **External Web UI assets & release manifest pruning (`cmake/WriteReleaseManifest.cmake`, `src/server.c`, `src/updater.c`, `packaging/windows/`):**
  - Release builds serve Web UI assets from `share/colosseum/web/` with mtime/size ETag and `304 Not Modified`, and prune removed files on updates using `share/colosseum/manifest.txt`.
- **Custom pack prompt hooks & agent `build_prompt(ctx)` (`src/profile.{h,c}`, `src/prompt.c`, `src/lua_pack.c`):** Added pluggable pack prompt hooks and agent-level prompt composition hooks.
- **Persistent per-session `AgentStats` in SQLite (`src/session.{h,c}`, `src/agent.c`):** Preserved token, cache, epoch, compaction, and step stats across restarts and session switches.
- **Automatic `.git/info/exclude` for scratch paths (`src/workspace.{h,c}`):** Automatically excludes `.colosseum/{tmp,sketchpad,reports}/` in workspace git repos without modifying `.gitignore`.

### Changed
- **Compact system prompt (`< 15 KB`):** Compressed default system prompt while keeping strict anti-XML/DSML tool-call guards, clarified `§env` metadata, `# Skills`, `&status`/`&say` steering & user-language rules, `colo.glob` dir-relative paths, and documented the max `n=500` cap for `&find` and `&grep`.
- **Decoupled reasoning display from protocol `&memo`:** `[ui] show_reasoning` (`/reasoning`) controls UI visibility only; `[protocol] memo_protocol` (`/memo`) controls the factual engineering checkpoint block in protocol prompts.
- **Installer examples updated:** Updated post-install CLI examples in `scripts/install.sh` and `scripts/install-server.sh` from `--persona`/`--mode` to `--agent`.

### Fixed
- **Bundled `libcolocore` packaging on Linux & macOS (`.github/workflows/release.yml`):** Materialized `lib/libcolocore.so.1` and `lib/libcolocore.1.dylib` as regular files inside `colosseum-*` and `colosseum-server-*` app bundles (keeping full versioned symlinks only in `libcolocore-*` SDK archives), fixing missing `libcolocore.so.1` errors on updates and preventing stale `libcolocore.so.2.0.x` accumulation.
- **Server release manifests (`.github/workflows/release.yml`):** Generated `share/colosseum/manifest.txt` for `colo-server` bundles across Linux, macOS, and Windows.
- **Linux `server_resolve_exe_path()` (`src/server.c`):** Stripped trailing `" (deleted)"` suffix from `/proc/self/exe` so disk Web UI assets continue resolving after in-place binary replacement.
- **CRLF-tolerant `&edit` (`src/tools.c`):** Preserved line endings and matched CRLF files cleanly during `&edit` replacements.
- **CI PTY tests & compiler warnings (`tests/terminal.py`, `src/tools.c`):** Updated `terminal.py` for removed `&plan` and renamed `/reasoning` / `&memo`, and guarded Windows-only `tmp_is_symlink_or_reparse()` to eliminate GCC `-Wunused-function` warnings on Linux/macOS.

## [2.0.0] - 2026-12-27

Colosseum 2.0.0 is a major architectural release introducing the standalone, network-free `libcolocore` C23 library, a unified `Agent` model replacing legacy modes and personas, declarative protocol turn control, multi-session `--no-workspace` `colo-server` hosting, persistent subagent transcripts, cross-turn `&thoughts` working memory, automatic temp/snapshot GC, and a comprehensive security, concurrency, and memory-safety hardening pass across every layer.

### Breaking Changes
- **Unified `Agent` model (replaces `mode` & `persona`):** Built-in modes and custom personas are unified into `Agent` (`coding`, `chat`, `custom`, plus custom agents in `agents/` with `agent = true`, `agent.lua` / `agent.ini`). Legacy `mode`/`persona` flags, slash commands, API fields, and Studio labels are replaced by `--agent`, `/agent`, `/agents`, `&agent_save`, and the Agents tab.
- **Removed compiled `models_db.c` table:** Model context windows and capability metadata are now loaded dynamically from the 24h ETag-cached `models.dev` catalog (with cold-start `models_db_wait_ready()`), local `--models-file` files, `--no-models-db`, or explicit CLI / `config.ini` `[model.<id>]` overrides.
- **Standalone network-free `libcolocore` layering:** Core protocol, profile, prompt, and engine loop live in `libcolocore` (GLib-only, zero networking/SQLite/LuaJIT) with a GLib-free public C ABI (`include/colo-core.h`); HTTP/SSE LLM transport, config persistence, and live `models.dev` caching now live in `colo-llm`.

### Added
- **Standalone `libcolocore` library & SDK release packages (`include/colo-core.h`, `src/colo_core_api.c`, `src/core_loop.{h,c}`):**
  - Extracted bare `ColoCoreEngine`, `ColoLlmTransport`, `ColoHistoryStore`, `ColoToolExecCtx`, dynamic pack/prompt-hook/Lua-loader registries, and explicit `colo_runtime_init()` initialization.
  - Added GLib-free public C ABI (`COLO_CORE_ABI_VERSION`, opaque handles, `colo_strdup`/`colo_free`), `colo-core.pc` (`pkg-config`), `-DCOLO_CORE_SHARED=ON|OFF`, `-DCOLO_ONLY_CORE=ON`, dedicated network-free CI verification, and prebuilt `libcolocore-v2.0.0-<target>` SDK archives for Linux x64/arm64, macOS arm64, and Windows x64.
- **Declarative protocol command metadata & turn-completion control (`src/protocol.{h,c}`, `src/profile.{h,c}`, `src/core_loop.c`):**
  - Replaced hardcoded tool names in the parser and loop with declarative command metadata (`turn_role`, `ends_turn_on_ok`, `singleton`, `raw_body`, `effect_flags`) and profile policies (`turn_end_policy`, `allow_empty_end`, `no_workspace`), allowing custom agents to define their own delivery and terminal commands.
- **Multi-session agent pool & `--no-workspace` mode in `colo-server` (`src/server.{h,c}`, `src/agent.c`, `src/main.c`):**
  - Added concurrent multi-session pooling (`--max-sessions`, `POST /api/event` with `session_id`, `/api/pool/sessions`) for serving parallel independent conversations from one `colo-server` instance.
  - Added `--no-workspace` (and per-agent `no_workspace = true`) to run workspace-free custom agents: omits `cwd:`/`project-root:`/`temp:`/`git:`/`paths:` from `§env`, suppresses `§ctx`, and enforces HTTP `403` on workspace filesystem REST endpoints.
- **Persistent subagent transcripts & read-only subagent chat viewer (`src/session.c`, `src/agent.c`, `src/server.c`, `tui/`, `web/`):**
  - Persisted full subagent message, tool, and thought transcripts in SQLite and added an interactive read-only subagent chat viewer in both Web UI and TUI for inspecting live and historical/freed subagent runs across session resumes.
- **Offline model catalog & capability override flags (`src/models_db_live.c`, `src/config.{h,c}`, `src/main.c`):**
  - Added `--models-file <path.{json,tsv}>` (`COLOSSEUM_MODELS_FILE`), `--no-models-db` (`COLOSSEUM_NO_MODELS_DEV=1`), `--model-reasoning`, `--model-efforts`, `--model-vision`, `--max-tokens`, and persistent `[model.<id>]` overrides in `config.ini`.
  - Added `output_tokens_details.reasoning_tokens` and top-level `usage.reasoning_tokens` parsing in `src/llm.c`.
- **Automatic temp file & undo snapshot garbage collection (`src/tools.{h,c}`, `src/snapshot.{h,c}`, `src/server.c`, `tui/terminal.c`):**
  - Added stale cleanup across OS temp (`colosseum-run/`, `colosseum-out/`), workspace `.colosseum/tmp/`, undo/redo snapshot archives, updater backups, startup runs, and periodic 6-hour server GC (configurable via `COLOSSEUM_TMP_MAX_AGE_HOURS`).

### Changed
- **Protocol `&thoughts` enabled by default for structured cross-turn working memory:** Enabled `&thoughts` by default across agents, upgraded its system prompt and primer guidance for concise structured working memory, and strengthened language rules separating internal English protocol/thought blocks from user-facing replies in the user's language.
- **Leaner headless `colo-server` & footprint benchmarks:** Stripped themes, Web UI static/studio handlers, browser launcher, and GUI resources from `colo-server`, and documented binary size and idle RAM footprint benchmarks against OpenCode and Pi in `README.md`.
- **KV-cache-preserving stream retries:** Preferred clean KV-cache-preserving retries over synthetic stream continuations on interrupted provider streams so provider prompt caches stay warm.
- **AI Builder, token stats & Windows cache polish:** Polished AI Builder replies, layout, borders/padding, button grouping, Undo/Copy controls, and `Enter`-to-submit (`Shift+Enter` for newline) across Web UI and TUI; removed duplicate loading spinners in AI Builder and subagent live views; clarified KV cache vs cumulative token labels (eliminating `1.4M / 1.4M` rounding collisions); and moved the Windows models cache to `%LOCALAPPDATA%\colosseum\cache`.
- **Documentation & authoring guides:** Updated `docs/colo-core.md`, `docs/addons.md`, `docs/server.md`, `docs/architecture.md`, embedded Studio authoring docs, and `AGENTS.md` for `libcolocore`, the unified `Agent` model, and multi-session `colo-server`.

### Fixed
- **Full-stack security, concurrency & memory-safety audit:**
  - **`colo-core`:** Fixed memory safety, concurrency, protocol parser, profile, config, and LLM streaming edge cases.
  - **`colo-packs`:** Hardened LuaJIT and tool sandboxing, workspace path/secret policies, MCP client concurrency, headless browser cleanup, and snapshot/resource lifecycles; linked `libm` and resolved GCC `-Warray-bounds` warnings.
  - **`colo-runtime`:** Fixed concurrency, lifecycle, Gladius, and SQLite transaction bugs in `agent.c`, `gladius.c`, and `session.c`.
  - **Server, CLI, updater & themes:** Fixed server pool/SSE deadlocks, shutdown use-after-free, HTTP security gaps, self-updater edge cases, theme resource leaks, and CLI bugs.
  - **TUI & Windows installer:** Fixed memory leaks, concurrency races, and UI/input bugs across `tui/` and `packaging/windows/installer/installer.c`.
  - **Web UI security & reliability:** Fixed XSS vectors, SSE session isolation and streaming races, logo rendering, first-message error display, live thinking freeze, connection indicator, merged Stop/Send button, and turn layout, backed by expanded regression tests in `tests/core.c`, `tests/colo_core_c_api.c`, and `tests/terminal.py`.
- **Windows shell argument quoting (`src/win_spawn.{c,h}`, `src/lua_pack.c`, `src/tools.c`):** Spawned `cmd.exe` directly via `CreateProcessW` with a raw `cmd.exe /d /s /c "..."` command line in `colo.exec` and `cmd.exe` fallback paths, fixing broken MSVCRT `\"` escaping on quoted arguments (e.g., `python -c "..."` and quoted script paths).
- **Session resume, protocol & Lua/skill fixes:** Fixed session resume context restoration, historical subagent state display, auto-title triggering, lenient mid-batch `&end` handling, plain-prose `§env` fallback, 2-argument `colo.glob(pattern, opts)`, and `&skill` not-found diagnostics.

## [1.10.7] - 2026-12-25

### Fixed
- **Strict pack & command isolation in system prompt generation (`src/prompt.c`, `src/profile.c`):** Eliminated all cross-pack mentions of disabled packs/commands (`&look`, `&browser`, `&skill`, `&bash`, `&lua`, `&wait`, `&read`, `&write`, `&edit`, `&say`, `&final`, `&sub`) across `# Message format`, `# Protocol`, `# Turn completion`, `# Planning`, `# Working rules`, and the adaptive skills/subagents/vision/browser section; fixed the missing `|| has_browser` guard on the browser guidance section; and removed hardcoded cross-pack references from `builtins[]` command descriptions.
- **Persona mode-switching & `disable = say` hygiene (`src/profile.c`):** Reset baseline core/pack flags in `profile_set_mode()` before applying a target persona so switching from `chat` or another persona never leaks prior state; called `sync_flags()` in `profile_set_command_enabled()` so disabling `say` automatically disables `final`.
- **Unit tests (`tests/core.c`):** Added `/profile/prompt-pack-isolation-and-persona` covering disabled `vision`, `browser`, `skills`, `exec`, browser-only mode, and a custom `support-agent` persona replacing `&say` with `&reply_ticket` (including `chat` → `support-agent` round-trip).

## [1.10.6] - 2026-12-25

### Changed
- **Fast single-syscall `colo.glob` & `max_depth` (`src/lua_pack.c`):** Replaced `g_dir_open`/`g_dir_read_name` + 3 per-entry `g_file_test()` syscalls with `FindFirstFileExW(..., FindExInfoBasic, ..., FIND_FIRST_EX_LARGE_FETCH)` on Windows (stack UTF-8 buffer, skipping `FILE_ATTRIBUTE_REPARSE_POINT`) and `opendir`/`readdir` using `d_type` (with `lstat` fallback only for `DT_UNKNOWN`) on POSIX. Added optional `max_depth` (`0..64`, default `32`), periodic cancel/yield/timeout checks every 256 entries, synced `lua-runtime` skill (`src/tools.c`) and `docs/addons.md`, and added unit tests for `max_results`/`max_depth`.
- **Raised `AGENTS.md` / `§ctx` size cap (`src/agent.c`):** Increased `agent_build_ctx_section()` limit from `16 KB` to `40 KB` (`40000` bytes) with clean UTF-8 and newline-boundary truncation, covered by unit tests at 36 KB and 42 KB.
- **Clarified `&lua` bulk-processing & bulk-edit guidance (`src/prompt.c`, `src/tools.c`):** Updated `# Working rules` and added recipe #4 in `lua-runtime` so agents use `&lua` (`colo.glob` + `colo.regex_replace` + `colo.write`, undo-safe) for uniform/mechanical bulk edits across many files instead of burning turns or spawning subagents, while keeping `&edit`/`&patch`/`&write` for normal targeted code edits.

### Fixed
- **Smart bottom-pinned auto-scroll (WebUI + TUI):** Tightened main WebUI chat stick threshold to `<= 24px` (`web/src/09-chat-actions.ts`), added sticky-bottom `scroll` tracking (`<= 24px`) to Skills AI Builder (`#sk-ai-log`, `web/src/12-skills.ts`), Pack/Persona AI Builder (`#pi-ai-log`, `web/src/13-pack-editor.ts`), and `/btw` (`#btw-messages`, `web/src/20-slash-btw.ts`), and wired up the previously unused `ai_log_scroll` in TUI Studio AI Builder (`tui/studio.c`) with scroll preservation, header indicator, mouse wheel, and `PgUp`/`PgDn`/`End`.
- **Memory leak & static-analysis audit fixes:** Freed leaked `g_path_get_basename(img)` in `tui/chat.c`; explicitly released GLib heap allocations before `luaL_error()` longjmps (which skip `__attribute__((cleanup))`) in `l_colo_exec`, `l_colo_regex_find_all`, `l_colo_glob`, and `l_colo_sqlite` (`src/lua_pack.c`); and added defensive `NULL` guards in `agent_sync_profile()` and `extract_timer_label()` (`src/agent.c`).

## [1.10.5] - 2026-12-25

### Added
- **WebUI `&look` image preview gallery & lightbox:** Added inline image thumbnails inside expanded `&look` tool cards with click-to-zoom lightbox (`#image-lightbox-modal`, fit / 1:1 toggle), backed by a secure raster-only `GET /api/look-image` endpoint (`src/server.c`, `web/index.html`, `web/styles.css`, `web/src/07-chat.ts`, `web/src/09-chat-actions.ts`, `web/src/19-main.ts`) enforcing workspace/OS-temp canonical boundaries, `.git`/`.env` blocking, 8 MiB limit, and strict magic-byte validation (SVG rejected).
- **Real file line numbers & collapsible LCS diffs (WebUI + TUI):** `do_edit()` (`src/tools.c`) now reports real 1-based edit start lines (`(L42)` / `(L42, L118)`). Both WebUI (2-column old/new gutter, click-to-expand) and TUI (`tui/view.c`) now render LCS line diffs for `&edit` and collapse long unchanged context runs (>6 lines, or >4 edge lines in `&search`/`&replace`) with 3 lines of surrounding context.
- **Two-stage critic workflow & proactive `AGENTS.md` guidance:** Updated `src/prompt.c` and `BUILTIN_DESIGN_REVIEW_SKILL` (`src/tools.c`) with explicit self-check → fresh independent critic (`&sub critic role=review`) verification before `&final`, interactive app/game QA rubric (desktop 1280×800 + mobile 390×844), proactive `AGENTS.md` creation/maintenance rules for real multi-file projects, automatic `§ctx (AGENTS.md)` inheritance for fresh subagents, and subagent step-budget warnings (`4 steps left` / `FINAL STEP`) in `src/agent.c`.

### Changed
- **Lightweight, performance & memory optimizations:** Enabled esbuild minification in `web/build.mjs` (`web/app.js` `394,940 → 245,866` bytes, `-37.7%`); added Release dead-code & symbol stripping (`-ffunction-sections -fdata-sections -Wl,--gc-sections,-s` / `-Wl,-dead_strip` in `CMakeLists.txt`, reducing `colo.exe` `-232 KB` and `colo-server.exe` `-84 KB`); tightened SQLite pragmas (`cache_size=-512`, `temp_store=MEMORY`, `wal_autocheckpoint=200`), added `events_kind_turn` index, and called `sqlite3_db_release_memory()` (`src/session.c`); replaced per-request HTTP thread spawning with a bounded `GThreadPool` + `TCP_NODELAY` + single-buffer `<=16 KB` responses (`src/server.c`); cached the compiled `GRegex` in `llm_infer_context_window()` (`src/llm.c`); and stripped base64 screenshots from idle/finished subagent histories (`src/agent.c`).
- **Consistent WebUI tool-call cards & line numbering:** Removed copy buttons from collapsed tool summary headers (kept flush right inside panel headers), enabled consistent line numbering across tool code, skill, shell, JSON, MCP, subagent, output, and error panels (`web/src/02-text.ts`, `web/src/07-chat.ts`), eliminated the vertical gutter gap above line 1 in code & diff panels (`web/styles.css`), and updated summary badges to show call-body line counts for call-body commands (`&lua`, `&write`, `&edit`, `&patch`, `&browser js`, etc.) in both `07-chat.ts` and `08-live.ts`.
- **Expanded `§ctx` loader:** Updated `build_ctx_section()` (`src/agent.c`) to check `AGENTS.md`, `.colosseum/AGENTS.md`, `CLAUDE.md`, `CONTEXT.md`, and `.colosseum/ctx` with UTF-8-safe 16 KB truncation (never bisecting multi-byte characters).

### Fixed
- **Lua PCRE2 regex `'u'` flag:** Fixed `parse_regex_flags()` (`src/lua_pack.c`) mapping lowercase `'u'` to `G_REGEX_UNGREEDY` instead of uppercase `'U'`; `'u'` is now a safe UTF-8 no-op (GLib `GRegex` is always UTF-8), and synced `lua-runtime` skill & `docs/addons.md` (`m.groups[i]` string array, `http_batch` timeout units, recursive basename `colo.glob`).
- **Persistent per-script `colo.sqlite(":memory:", ...)`:** Retained the `:memory:` SQLite handle on `LuaExecCtx` (`src/lua_pack.c`) across calls within a single Lua execution and cleaned it up on exit via `lua_exec_ctx_cleanup()`.
- **WebUI tool-row chevron alignment:** Fixed `.act-cmd-head` and `.act-panel-hdr` flex alignment (`web/styles.css`) so trailing chevrons and copy buttons always sit flush right even when no meta chip is present (e.g., `&browser console`, `&browser status`, `Skill`).
- **Windows absolute paths in TUI `&look` previews:** Fixed `resolve_image_path()` (`tui/image.c`) and `resolve_look_path()` (`tui/view.c`) to recognize Windows drive paths (e.g., `C:/...`).

## [1.10.4] - 2026-12-24

### Changed
- **Model-aware `max_tokens` ceiling & cached fallback:** Replaced the fixed `32768` output cap with `llm_effective_max_tokens()` (`src/llm.{h,c}`, `src/config.c`) so default `32768`/`0` configs automatically scale up to `min(db.max_output, 131072)` (or `65536` for uncatalogued reasoning models) while preserving explicit low/high user limits, with smooth HTTP 400/422 step-down (`131072 → 65536 → 32768 → 16384 → 8192`) cached per `(url, model)`.
- **Flatter WebUI tool-call cards:** Removed nested collapsible `.act-fold` panels inside already-expandable tool calls (`web/src/07-chat.ts`, `web/styles.css`, `web/app.js`), eliminating double-click expansion and redundant filename/line-count headers while keeping scrollable code/diff/output viewers and subtle always-discoverable copy buttons.
- **Always-visible `Expand all / Collapse all` control:** Made `.work-expand-btn` visible even on collapsed multi-step groups (`web/styles.css`) to eliminate the awkward trailing gap on the header row.

### Fixed
- **Stale `&browser` console/network logs across reloads:** Cleared `console_logs` and `network_errors` on `&browser reload` and full document navigations in `open`, `back`, and `forward` (`browser_urls_same_document()`, `br_clear_page_logs()` in `src/browser.{h,c}`), preserving logs on `#hash`-only navigation and keeping monotonic `console_seq`.
- **Lenient `&write` paths containing spaces:** Accepted unquoted single paths with spaces in `&write` under `PARSE_LENIENT` (`src/protocol.c`) so large generated files are not discarded on a missing quote, while keeping strict quoting in `PARSE_STRICT` and `&read`.
- **WebUI live thinking scroll hijacking:** Auto-scroll live thoughts (`web/src/08-live.ts`, `web/src/12-skills.ts`, `web/src/13-pack-editor.ts`) only when already pinned to the bottom (`<= 24px`), allowing free manual scrolling during streaming.
- **`Expand all / Collapse all` state sync edge cases:** Synchronized button labels on every manual `work-summary` and `status-block` toggle (`web/src/09-chat-actions.ts`, `web/src/07-chat.ts`) and handled expanding directly from a collapsed group.

## [1.10.3] - 2026-12-24

### Added
- **WebUI panel copy & multi-step Expand/Collapse all:** Added per-panel copy buttons (`.act-panel-copy`) inside expanded tool-call panels (scripts, shell commands, code, output, diffs) and an `Expand all` / `Collapse all` toggle button (`.work-expand-btn`) on multi-step tool-action groups (`web/src/07-chat.ts`, `web/src/09-chat-actions.ts`, `web/styles.css`, `web/app.js`).
- **Proactive `&status` & `&todo` reminders:** Added automatic harness nudges when an agent omits `&status` across multi-step runs (every 2 action steps, or 4 steps after the last update) and tightened `&todo` tracking reminders (3-step cadence on missing/stale lists plus pending-only `[ ]` gap detection) in `src/agent.c`.
- **Embedded WebUI HTTP `ETag` / `304 Not Modified` caching:** Embedded SHA-256 weak ETags in `cmake/EmbedWebAssets.cmake` and served `ETag` + `If-None-Match` → `304 Not Modified` responses from `src/server.c`.
- **Regression tests:** Added unit tests in `tests/core.c` covering DSML rejection/recovery, `&todo`/`&status` reminders, Linux updater path sanitization, duplicate `&end` tolerance, SQLite WAL mode, and embedded asset `ETag`/`304` handling.

### Changed
- **Unified, deduplicated WebUI tool-call cards:** Removed the redundant `TOOL CALL` code block above specialized panels across both committed and live streaming views (`web/src/07-chat.ts`, `web/src/08-live.ts`, `web/styles.css`, `web/app.js`), added inline shell/Lua/grep header previews, and compacted syntax-highlighted code panels.
- **Plain-text TUI todo glyphs:** Replaced the emoji-rendered `☑` checkmark in `tui/view.c` with crisp plain-text status glyphs (`○` pending, `◐` in progress, `✓` done) matching Markdown task lists.
- **Runtime & protocol optimizations:** Enabled SQLite `WAL` mode + `synchronous=NORMAL` in `src/session.c`, added thread-safe `libcurl` `CURLSH` pooling (`CONNECT`/`DNS`/`SSL_SESSION`) with `CURLOPT_TCP_KEEPALIVE` in `src/llm.c`, and trimmed verbose self-authoring command descriptions in `src/profile.c` alongside tighter `# Message format` / `# Hard rules` guidance in `src/prompt.c`.
- **Windows CI & Release toolchain:** Switched `.github/workflows/ci.yml` and `.github/workflows/release.yml` Windows builds from MSYS2 `UCRT64` GCC to `CLANG64` Clang (keeping Linux on GCC and macOS on Apple Clang), and added `__pycache__/` / `*.py[cod]` to `.gitignore`.

### Fixed
- **DeepSeek DSML tool-call leakage:** Detected and rejected `<｜｜DSML｜｜ ...>` XML/DSML fragments in `src/protocol.c` (`PARSE_REJECT_DSML`) and `src/agent.c` so leaked DSML is never swallowed into `&plan`/`&todo` bodies or wrapped as `&final`, returning a targeted recovery hint with `&` syntax.
- **Linux self-update restart failure (`(deleted)` exe path):** Added `updater_sanitize_exe_path()` and `updater_resolve_self_exe()` in `src/updater.{h,c}`, preserved symlinked targets during atomic updates, and deferred replacing the running binary until the end of `copy_tree_atomic_unix()` so `execv()` restarts cleanly.
- **Windows UTF-8 CLI arguments:** Decoded Windows CLI `argv` via `g_win32_get_command_line()` in `src/main.c` so non-ASCII `--prompt`, `--system-prompt`, and file paths work reliably regardless of the ANSI code page.
- **Duplicate `&end` & dead-code cleanup:** Ignored harmless duplicate `&end\n&end` in lenient protocol mode (`src/protocol.c`), removed an unreachable `&sub` branch inside `&look` in `tui/view.c`, and pruned unused WebUI CSS rules.

## [1.10.2] - 2026-12-23

### Fixed
- **TUI UTF-8 chat message corruption:** Fixed `normalize_mentions_for_model()` in `tui/commands.c` appending only the first byte of multi-byte UTF-8 characters (Cyrillic, CJK, emoji, etc.), which caused `session_note_ex()` to fail with `Expected UTF-8 text, up to 256 KiB`; also preserved user composer input on `session_note_ex()` failure.
- **Windows PowerShell `colo update` mojibake & formatting:** Replaced UTF-8 ellipsis/em-dash in `src/updater.c` and `src/main.c` with clean ASCII (`...`, `-`), enabled/restored `CP_UTF8` console code pages on Windows CLI startup, eliminated duplicate `(100%)` progress output and extra blank lines between update stages, and aligned version prefix formatting.
- **Read-only viewer for built-in/addon skills in TUI & WebUI Studio:** Marked built-in/addon skills as non-editable in `tui/studio.c` (`[View]` instead of `[Edit]`), blocked `e` from opening the editor, and enforced strict read-only viewing (`ed_readonly_view = true`) with AI Builder (`^B`), saving (`^S`), and editing completely disabled. Extended `GET /api/skills/<name>/source` (`tools_read_skill_source_for_profile()`) and WebUI Skills Studio with a **View** button and read-only Markdown preview modal (`read-only` badge, Copy & Fullscreen enabled, AI Builder/Save/Clear/drop/editing disabled) for built-in and addon-bundled skills. Added a pure-Python ANSI `ScreenTracker` to `tests/terminal.py` so `studio_and_providers_ui` asserts against the rendered grid across OpenTUI cell-diff updates.
- **Windows installer compiler warning:** Fixed `-Wformat-truncation` warning in `packaging/windows/installer/installer.c`.

## [1.10.1] - 2026-12-23

### Fixed
- **TUI Studio use-after-free crash when toggling packs or MCP servers:** Snapshotted card fields before calling `studio_rebuild_cards()` in `studio_primary_action()` (`tui/studio.c`), preventing freed `c->name` reads (garbled pack names and crashes on repeated toggles), plus self-alias-safe status/banner updates, tab-switch status clearing, bounds checks on mouse hits, null guards on built-in skill forking, and filename cursor sync on Lua/INI format switch.
- **PTY regression test:** Extended `studio_and_providers_ui` in `tests/terminal.py` to unlock built-in packs via `custom` mode and repeatedly toggle `core` and `fs`, verifying exact status messages across OpenTUI cell-diff renders.

## [1.10.0] - 2026-12-23

### Added
- **TUI Studio tile hub & fullscreen code/AI editor:** Added `/studio` (`/addons`, `/packs`, `/personas`, `/skills`, `/mcp`, and clicking `packs:N/M` in the header) featuring a responsive 2-column/1-column tile hub with full keyboard & mouse navigation (`1..4`/`Tab`, arrows/`hjkl`, wheel, action chips), pack command drill-down, async MCP server testing, and a fullscreen syntax-highlighted Lua/INI/Markdown/JSON editor (`src/builder.{h,c}`, `tui/studio.c`) with live validation, format/scope toggles, line numbers, and a split-pane sandboxed AI Builder (`^B`).
- **Enhanced TUI Providers, per-role routing & User-Agent:** Added a 4th **Custom User-Agent** field to `/connect` and upgraded `/providers` with interactive **Per-task models** routing (`1:Main`, `2:Explore`, `3:Work`, `4:Review`, `5:Title`) plus global settings chips (`Effort [F]`, inline `UA [U]`, inline `Ctx [X]`, `Thoughts [T]`, `Title`).
- **Browser JS Console (`&browser eval` / `&browser js`) & built-in `browser` skill:** Upgraded `&browser eval` (with `js` alias, inline expression, and `timeout=<ms>`) to a full DevTools-style JS Console with Command Line API (`$()`, `$$()`, `$x()`, `keys()`, `values()`), `replMode` top-level `await`, automatic async IIFE retry on `Illegal return statement`, monotonic `console_seq` log capture, safe circular/DOM previews, and full exception stack traces. Added built-in `browser` skill (`&skill browser`).
- **Windows installer & uninstaller console/silent modes:** Added `--console`/`-c`, `--silent`/`--quiet`/`/S`/`/Q`/`/verysilent`, `--verbose`, `--yes`, `--purge`/`--remove-settings`, `--dir`/`/D=`, `--launch`, `--no-desktop`, `--help`, standalone `--version`, `QuietUninstallString` registry registration, and synchronous NTFS-safe `Uninstall.exe` temp relaunch. Added `-Silent`, `-Purge`, and `-Desktop` switches (plus shortcut/registry cleanup) to `install.ps1` and `uninstall.ps1`.

### Changed
- **Pack-gated built-in skills & leaner system prompt:** Attached all 4 built-in skills to their owning packs (`design-review` → `subagents`, `colosseum-authoring` → `skills`, `lua-runtime` → `exec`, `browser` → `browser`), exposed them in the Packs API & `built-in · <pack>` WebUI badges, and slimmed `&browser` in `src/prompt.c` and `src/profile.c` to point to `&skill browser`.
- **Save-only `&browser shot`:** Screenshots now save to disk without auto-attaching to vision (pair with `&look <path>` in the same batch when visual inspection is desired).
- **Model catalog & SubQ 1.4:** Updated SubQ 1.4 context window detection (`4194304`) and bumped `MODELS_DB_CACHE_SCHEMA` to `2`.
- **Disconnected provider UX:** Sending a plain message while disconnected opens the Connect Provider modal and preserves the typed draft across `Esc` in both TUI and WebUI.
- **Unix installer & docs:** Switched Unix installer logos to solid full-block `█` glyphs and added an interactive `--purge` checkbox plus Windows CLI flags info to `docs/index.html`.

### Fixed
- **Zero-leak headless browser cleanup:** Added Linux `prctl(PR_SET_PDEATHSIG, SIGKILL)`, a process-wide `atexit` live-browser registry, and `tool_context_close_browser()` on `agent_reset()` and every subagent exit path.
- **Prompt restore & friendly errors:** Restored the user prompt to the composer when cancelling or hitting an error before any model output, and improved human-readable retry/error messages.
- **WebUI & TUI polish:** Fixed provider modal dropdown/combobox clipping, kept live thinking blocks pinned above streamed text, and added/fixed syntax highlighting (including INI/JSON/Markdown) and unclipped numbered code gutters across WebUI and TUI.

## [1.9.0] - 2026-12-23

### Added
- **Built-in LuaJIT runtime (`&lua`):** Execute inline LuaJIT code or `.lua` scripts directly in-process with captured `print()`, JSON-encoded table returns, blocked `ffi`, intercepted `os.exit()`, workspace-policy/read-only/review/owns enforcement, and `/undo` hooks before writes. Added extended `colo.*` helpers (`regex_match`/`find_all`/`replace` via PCRE2, `stat`, `glob`, parallel `http_batch` via `curl_multi`, `sqlite`, `json_array`/pretty `json_encode`, `base64_encode`/`decode`, `hash`, `now_ms`, cancellable/yieldable `sleep_ms`) and the built-in `lua-runtime` skill.
- **Built-in headless Chromium CDP browser (`&browser`):** Zero-dependency browser automation over loopback WebSocket driving installed Edge/Chrome/Chromium (`open`, `shot`, `wait`, `snapshot`, `click`, `type`, `key`, `scroll`, `resize`, `eval`, `console`, `status`, `close`) with direct PNG vision attachment and Windows Job Object process cleanup. `open` and `shot` now auto-wait for main-frame load, network idle (ignoring `EventSource`/`WebSocket`/`Ping`/`data:`/`blob:`/`about:`/`javascript:`/`text/event-stream` and HTTP `101`, pruning requests older than 25s), `document.readyState === 'complete'`, `document.fonts.ready`, visible non-lazy `<img>` load/decode, and 2× `requestAnimationFrame` paint commit (`nowait` skips; timeouts still attach the PNG with a warning). Added `&browser wait [selector=|gone=|text=|idle|ms=|<N>]` (or JS predicate body) and immediate `Page.navigate` error reporting.
- **Live `models.dev` runtime catalog & extended capabilities:** Added `src/models_db_live.c` providing a 24h ETag-cached (`If-None-Match` → `304`) runtime catalog at `<cache>/colosseum/models-catalog.tsv` (10 min cooldown, disable via `COLOSSEUM_NO_MODELS_DEV=1`) with schema versioning (`MODELS_DB_CACHE_SCHEMA`), compiled-snapshot freshness precedence (`models_db_snapshot_sec()`), and offline fallback to the embedded `src/models_db.c` catalog. Extended model flags (`REASONING`, `EFFORT_NONE..MAX`, `TOGGLE`, `BUDGET_TOKENS`, `VISION`) and protocol-aware reasoning requests + HTTP 400/422 fallbacks for Anthropic (`adaptive` + `output_config.effort` ↔ `budget_tokens`), Google (`thinkingLevel` ↔ `thinkingBudget`), and OpenAI (`max_completion_tokens` ↔ `max_tokens`, `reasoning_effort: "none"`, toggle fallback).
- **Grouped steering queue & cooperative interruption:** Multiple queued user messages are stored discretely and merged into one `§user` message on delivery. Cooperative `should_yield` interruption lets incoming user/parent messages interrupt `&wait`, `&lua`, `&browser`, and `&bash` without killing running work (`&bash` promotes live processes to `job<N>` with intermediate output). Added live subagent `&submsg` steering inbox that delivers updates on the subagent's next harness reply and holds premature `&report`.
- **Pack visibility & persistence:** Added `&pack_enable list` (and no-arg listing) showing enabled/disabled custom packs, built-in packs, and personas, plus a `packs:` section in `§env` listing custom packs (including disabled ones with enable hints). `&pack_enable` and `&pack_save ... enable=...` now persist state to `.ini`/`.lua` manifests on disk and clear `disabled_packs` when re-enabling.
- **Agent guidelines (`AGENTS.md`):** Added repository map, build/test commands, and architectural invariants for coding agents.

### Changed
- **Default reasoning effort & discovery:** Raised default effort from `low` to `medium`, added dynamic `/models` effort discovery, and added `resolve_initial_effort()` tier snapping (e.g., `medium` → `high` for models like `deepseek-v4.1-flash:free` that omit `medium`).
- **Brand mark & icon sync:** Moved the rounded-square outer rim strictly outside the dark tile with a clearly visible stroke while preserving the original full-bleed cropped-rings proportions across WebUI, Docs, Windows installer, and regenerated `colosseum.ico`.
- **Provider neutrality & skill triggers:** Removed third-party commercial aggregator references from code, presets, and hints; sharpened built-in skill `description:` fields (`lua-runtime`, `design-review`, `colosseum-authoring`) and strengthened `colosseum-authoring` guidance to write explicit when-to-load triggers.
- **CI/CD modernization:** Restored `macos-latest` builds, upgraded `actions/cache@v4` to `actions/cache@v6` (Node.js 24), added `ccache`/OpenTUI/MSYS2 caching and `ImageVersion`-rotating Homebrew cache keys on macOS, scoped `COLOSSEUM_VERSION` to the 6 files referencing it, and raised workflow timeouts.

### Fixed
- **Windows self-update restart:** Eliminated overlapping TUI processes on interactive Windows updates by swapping running binaries in place via NTFS `MoveFileExW` into `.update-old-<pid>/`, launching the updated executable inheriting the console, ignoring Ctrl+C in the parent proxy, and waiting for the child's exit code.
- **KV-cache preservation for MCP self-mod:** Removed `agent_refresh_system_prompt()` calls from `&mcp_save` and `&mcp_enable`; both now preserve the cached system prompt prefix and return a `Runtime MCP update` delta in the tool reply.
- **Pack manifest persistence edge cases:** Updated `lua_pack_set_file_enabled()` to modify only a top-level `enabled = ...` before `commands =` (inserting after `return {` when omitted), and updated `profile_save_pack_file()` so saving a disabled INI pack no longer marks its sub-commands permanently disabled.
- **Glob matching:** Fixed zero-segment `/**/` matching in `tools_glob_match()` (e.g., `src/**/*.c` now matches `src/a.c`).

## [1.8.0] - 2026-12-22

### Added
- **Persistent redo & per-message undo:** `/undo` and `/redo` archive and restore conversation turns plus workspace files (SQLite redo batches with snapshot backups), exposed in the TUI, WebUI and HTTP API; a new turn or `&ask` answer invalidates the redo stack. WebUI Copy/Undo controls are icon-only with a copied check state. Gladius undo coordination now covers WebUI undos, multi-message undo, and `/redo` reconciliation of Arena's 1-message undo limit.
- **`@file` mentions:** `@` tags autocomplete workspace paths, highlight in the composer and rendered messages, and accept arbitrary paths (quoted, absolute, `../`). Before reaching the model they are normalized to workspace-relative paths inside the workspace and absolute forward-slash paths outside it. The displayed turn keeps the original tags while the agent, compaction and `/btw` receive the normalized text only; `/undo` restores the tagged prompt.
- **Trusted Lua packs:** `timeout=0` disables pack and watchdog deadlines, and `colo.wait` can block on subagent, timer or user events.

### Changed
- **Compaction summaries:** the internal `&handover` command was removed from the protocol, packs and prompt. Compaction now asks the model for a plain-Markdown 7-section summary (warm-cache pass and stateless summarizer), starts the new epoch with `§compact`, and labels the result as a compaction summary in the TUI and WebUI. Compaction no longer depends on packs or personas.
- **Gladius Stop:** stopping a generation now calls Arena's native `/stop` endpoint instead of only aborting the local stream. A stopped turn cannot be undone (not even with `/undo force`); resend the prompt to replace it or start a new chat with `/new`.
- **WebUI composer polish:** the `/ commands · @ tag files · paste/drop images` hint moved into the gray placeholder instead of a separate row, the Stop and Expand-composer buttons swapped order, and `running`/meta chips are right-aligned.

### Fixed
- **Chat auto-scroll:** the TUI and WebUI stay pinned to the bottom while thoughts, tools and streamed replies grow when the user is already at the bottom (expanded thoughts follow their newest text), and preserve the reading position when scrolled up.
- **Shell & read output:** a CR run ending in LF (Windows `\r\r\n`) is treated as a line ending, `&read` strips the trailing CR from CRLF lines, and the `&bash` prompt polls timed-out background jobs with `&bglog` instead of sleeping.
- **WebUI type-check:** removed an unused `@mention` replace callback parameter.
- **GitHub Pages:** the deploy workflow is split into build/deploy jobs with one deploy retry to survive artifact-visibility races.

## [1.7.4] - 2026-12-20

### Fixed
- **WebUI select menus clipped by the composer:** custom dropdown menus (for example the composer's Reasoning effort picker) were absolutely positioned inside the composer box, which uses `overflow: hidden`, so a menu opening upward was cut off at the composer's top edge and could overlap the input. Menus are now anchored with fixed positioning relative to the viewport, flip up or down based on available space, clamp to the viewport edges, cap their height to the free space, and close on scroll/resize. This also fixes selects inside other clipped or scrollable panels.

## [1.7.3] - 2026-12-20

### Fixed
- **macOS terminal-test shutdown timeout:** the exercise TUI connects a provider with an unreachable URL, so a background auto-title request could keep the process busy during exit and trip `proc.wait(timeout=2)` after the app had already left the alternate screen. The test now runs that TUI with `--no-auto-title` and allows up to 10 seconds for a clean exit.

## [1.7.2] - 2026-12-20

### Fixed
- **Multi-question `&ask` restored:** `&ask` is intentionally repeatable in one message (the question dock shows "Question 1 of 2", up to 4). Duplicate-block rejection now applies only to `&thoughts`, `&status`, `&plan`, `&todo`, `&final`, `&report`, and `&handover`; `&say` and `&ask` may repeat. This supersedes the `&ask` restriction from 1.7.0.
- **Duplicate-block diagnostic lifetime:** the duplicate error text is kept alive for the whole block so the `§err parse` detail can never read freed memory.

## [1.7.1] - 2026-12-20

### Fixed
- **CI terminal test (TUI):** the version label added to the TUI header was clickable, so the test's mouse drag across the header row triggered a mouse-up hit and opened the Update page instead of the expected Connect modal. The version is now display-only (`/update` and the `↑vX` badge still open updates).
- **TUI `/diff` keyboard navigation:** with the new per-file diff browser, `Enter` and arrow keys now operate the file list (previously the list was treated as a scrollable page, so Enter never opened a file).
- **Terminal test fixtures:** `tests/terminal.py` now reads session databases from `<state>/colosseum/sessions/` and exercises the new two-level `/diff` UI (file list → per-file patch → back → close).
- **WebUI composer hint:** the `/` commands · `@` files · images hint now hides as soon as the composer has any text or attached image.

## [1.7.0] - 2026-12-20

### Added
- **WebUI slash commands & `/btw`:** Composer now supports an adapted slash-command palette (`/new`, `/compact`, `/stats`, `/diff`, `/undo`, `/providers`, `/connect`, `/model`, `/mcp`, `/packs`, `/btw`, and more) with provider pages/modals instead of TUI-only views. `/btw [question]` opens a separate streaming side-channel chat using the active model, full trimmed session context and no tools/protocol; the temporary chat is cleared when the modal closes and never touches the main context or turn.
- **WebUI `@` file mentions and image attachments:** Added TUI-style `@file` autocomplete backed by `GET /api/workspace/files`, plus an attach/paste/drop image picker with previews. Images upload to `.colosseum/tmp/attachments/` through `POST /api/attachments` and the agent receives only workspace paths (for `&look`). Composer hints now advertise `/` commands, `@` file tagging and image attachment.
- **MCP self-install:** Added `&mcp_save` (single server JSON or `mcpServers` JSON, global/workspace scope, optional live enable) and `&mcp_enable <name> [off]` so the agent can install, verify, enable, and disable MCP servers without manual file editing. `colosseum-authoring` now documents MCP JSON, OS config paths, and web research for current MCP packages/endpoints.
- **TUI stats & version:** Added a compact `/stats` modal with model/runtime, context/auto-compact, token/cache and Gladius details; the current version is now shown in the top-left header.
- **Per-file diff browser:** WebUI Diff inspector now lists files with `+N/-M`, opens a modal per file, fills changed-line backgrounds (not the text) and keeps syntax highlighting. TUI `/diff` also gained a per-file list and drill-down view.
- **Full session reset & SQLite cleanup:** Added WebUI reset button, TUI `/reset confirm`, and `POST /api/sessions/reset`. Session databases now live under `colosseum/sessions/`, legacy flat files migrate automatically, and full reset removes every Colosseum SQLite session file.

### Fixed
- **Protocol singleton enforcement:** Duplicate `&status`, `&ask`, `&plan`, `&todo`, `&say`, `&final`, `&thoughts`, `&report`, or `&handover` blocks now reject the whole message (`§err parse`); repeated violations stop the turn. The internal `&handover` block is no longer exposed in the normal toolset.
- **Gladius edge cases:** Gladius is hidden when neither the binary nor a remote URL is available; context-overflow generation errors are recognized from message text; Gladius threshold/overflow compaction uses the programmatic fast path with no neural handover; prepared-chat rollover to `frontier` is persisted by TUI, server and headless modes; BTW/subagents/titles never consume one-shot prepared chats.
- **Gladius/WebUI stats and `colo web` singleton:** Auto-Compact/Stats values were compacted to fit their tiles; `colo web`/`serve --open` now detects an already-running Colosseum instance and opens it instead of racing for the bind.
- **Windows installer intro:** The static header emblem is hidden during the intro animation, removing the duplicate icon that appeared before the falling emblem landed.
- **GitHub Pages:** Title is now simply `Colosseum Harness`.

## [1.6.10] - 2026-12-16

### Added
- **Context-Window Fill Percentage in TUI & WebUI:** TUI sidebar now shows `ctx N%` next to prompt tokens and cache hit rate; WebUI topbar adds a live `ctx N%` pill, the composer displays `ctx N% · used / limit tok` (with full tooltip including auto-compact threshold and total tokens), and the Inspector Context tile shows exact `used / limit` tokens. Values use the effective context window (provider metadata / embedded models.dev catalog / manual override) and last prompt tokens.

### Fixed
- **KV-Cache Preservation for Runtime Self-Modification:** Agent-created skills and live pack activation no longer rewrite the system prompt prefix mid-epoch. `&skill_save` only writes the skill file (loadable immediately with `&skill <name>`), and `&pack_save` / `&pack_enable` update the live profile and return a `Runtime pack update` delta in the tool result (enabled/disabled commands, signatures, descriptions, instructions and bundled skills) while keeping the system message unchanged, so provider prompt/KV cache stays warm. Persona save refreshes the prompt only when the currently active persona itself is updated.

## [1.6.9] - 2026-12-16

### Added
- **Embedded models.dev Model Catalog Fallback:** Added a compact embedded context-window catalog generated from the MIT-licensed [models.dev](https://models.dev) database (4,946 normalized model IDs, snapshot 2026-12-17) and used it in `llm_infer_context_window()` after provider `/models` metadata and explicit model-name size tags, before the family heuristics. This gives accurate context windows for thousands of models (e.g. `deepseek-v4.1-flash-1214` → `1,048,576`, `gpt-4.1` → `1,047,576`, `anthropic/claude-opus-4-5` → `200,000`) even when the router/provider omits `context_length`; matching is case-insensitive and supports provider prefixes and `:variant` suffixes. Added `scripts/update-models-db.mjs` to refresh `src/models_db.c` from `https://models.dev/api.json`, `THIRD_PARTY_NOTICES.md` with the models.dev MIT license, and catalog lookup tests.

## [1.6.8] - 2026-12-16

### Fixed
- **DeepSeek V4.x Context Window Detection:** Corrected the model-name fallback to `1,048,576` (1M) tokens for `deepseek-v4*` (including `deepseek-v4.1-flash-1214`) and the official `deepseek-flash` alias; DeepSeek V3.2/V3.1 remain at `163,840`. Previously `deepseek-v4*` was misclassified as `163,840` until the background `/models` metadata probe completed. The probe dedup key now includes the model ID (so switching models on the same router re-probes), and `GET /api/status` triggers the one-shot metadata probe so the WebUI learns provider `context_length` promptly. Added `/llm/context-window-inference` tests.

## [1.6.7] - 2026-12-16

### Added
- **Agent Self-Modification (Skills, Packs & Personas):** Added built-in `skills`-pack commands for the agent to author capabilities for itself: `&skill_save <name> [scope=global|workspace]` (save/update a `SKILL.md` skill, immediately loadable with `&skill <name>`), `&skill_delete`, `&pack_save <name> [scope=global|workspace] [format=ini|lua] [enable=true|false]` (validates in a scratch profile, installs a non-persona pack manifest, refreshes the live prompt), `&pack_enable <name> [off]` (toggles installed custom packs live), and `&persona_save <name> [scope=global|workspace] [format=ini|lua]` (validates and saves only). Persona activation remains strictly separate and user-only (`/mode`, `--mode`, WebUI) — `&persona_save` never activates, keeps `active_mode` unchanged and leaves the persona disabled; `&pack_enable` refuses persona and built-in packs. Added the detailed built-in **`colosseum-authoring`** skill (always listed and loadable with `&skill colosseum-authoring` even when `fs` is disabled) covering SKILL.md, INI/Lua pack schemas, persona manifests, validation, scope, safety rules and examples, plus prompt guidance to load it before authoring. Updated `docs/skills.md`, `docs/addons.md`, `docs/customization.md`, `docs/protocol.md`.
- **Custom HTTP User-Agent Everywhere:** Added configurable User-Agent for all Colosseum HTTP requests with global and per-provider overrides, `COLOSSEUM_USER_AGENT` environment variable, CLI `--user-agent`, TUI `/ua` (`/user-agent`) with provider override, WebUI settings/provider fields, and server/lightweight-build support. Applied to LLM chat/completions, model listing/context probes, title generation, web/fetch and auxiliary requests; status APIs and TUI status show the effective User-Agent.
- **Automatic Context-Window Detection & 85% Auto-Compact:** Automatic context-window detection from model metadata (`/models`), model-name heuristics, error learning/cache and async background probing; effective window available through `llm_effective_context_window`. Added `context_window_manual` config migration, CLI `--context-window`, TUI `/context [auto|<tokens>]`, WebUI settings/status tiles, and status fields. Auto-compaction now triggers at ~85% of the effective context window (using last prompt tokens or estimated history tokens when unavailable), and compaction budget/tail calculations use the effective window.
- **WebUI & TUI Single-Slot Steering Queue:** Only one message can be queued while a turn is running (WebUI returns `409` for a second). WebUI shows a queue bar with the queued message and edit/remove controls returning its text to the composer; TUI lets you edit/clear the queued message. Queue length/text is included in status, session detail, `step_done` and dedicated `queue` SSE events, and the queued item disappears as soon as it is delivered.
- **Enhanced `&fetch` Spill Handling:** Truncated `&fetch` output now spills the full content to a temporary file and reports its path for `&read` / `&digest`.

### Fixed
- **WebUI Status / Thoughts / `&say` Activity Timeline:** Fixed chronological interleaving of thoughts, status blocks, `&say`/`&final` and tool calls (`projectChat`), prevented `step_done`/`loadSession` races from overwriting live state, fixed live-region ordering, and ensured `&say` messages stay visible instead of disappearing. TUI queue hit detection now uses `hit.action`.
- **Protocol / Fallback & Leaked Native Tool Markup:** Added detection of leaked native XML/DSML tool-call markup in assistant responses with a protocol-specific parse error; plain-text replies containing command-looking lines are wrapped correctly while line-start `&` command sigils are preserved; improved the no-command protocol diagnostic; clarified prompt guidance to prefer built-in filesystem tools over shell text utilities and to move promptly from investigation to execution.
- **Test suite:** `MockLlm` ignores background `/models` context-window probes (not counted as model calls); added `/v167/agent-self-modification` covering the built-in authoring skill, skill save/load/delete, INI/Lua pack save and live enable/disable, persona save-only guarantees, and rejection of persona/built-in toggles.

## [1.6.6] - 2026-12-16

### Added
- **AI Skill Builder in Skills Editor (`POST /api/skills/ai-build`) & English-Only Generated Artifacts:** Added a sandboxed `✦ AI Builder` split-pane chat inside the WebUI `SKILL.md` editor modal (plus a `✦ AI Build Skill` shortcut in Packs Studio → Skills) fed with embedded `docs/skills.md` authoring guidelines, live SSE progress & flying thoughts, `&web`/`&fetch` web lookup, interactive `&ask` question cards, Claude `SKILL.md` YAML frontmatter validation, live draft injection, Undo AI, and Stop/Cancel. Both AI builders (Packs/Personas and Skills) now enforce strictly English generated files (manifests, instructions, prompts, commands, `SKILL.md` guides, and comments) while still chatting (`&ask`/`&final`) in the user's language.
- **`&wait all` and `&wait from=<name1>,<name2>`:** Extended `&wait` to collect all active subagent reports in a single turn (`&wait all`) or wait specifically for named subagents (`&wait from=scout-a,scout-b`), keeping default first-event (`any`) behavior unchanged.
- **Clearer Subagent Semantics in System Prompt:** Documented in the composed prompt that subagents (`depth = 1`) inherit active packs & skills (respecting disabled packs), share the workspace filesystem (so parallel `role=work` need non-overlapping `owns=`), cannot spawn nested subagents, support `&wait [all|from=a,b]`, may pair `&subfree` with `&final`, and can read truncated `report=` files via `&read`.

### Fixed
- **Subagents not inheriting custom packs, addon skills, or disabled-pack restrictions:** Fixed `make_subagent_profile()` using `profile_new_default()` instead of cloning `parent->profile`. Subagents now inherit installed Lua/INI packs (e.g. `github-issues`) and bundled addon skills, while strictly preserving persona/custom pack restrictions (e.g. disabled `exec`/`web`).
- **`&subfree` paired with `&final` causing a redundant extra turn:** Allowed `&subfree` cleanup in the same message as `&final` without rejecting turn completion.
- **WebUI stuck on "Thinking..." until page refresh:** Fixed four causes of missed completion updates: (1) throttled `cb_on_reasoning_stream`/`cb_on_say_stream` to ~20 fps and prevented `broadcast_sse_locked()` from ever dropping lifecycle events (`done`, `step_done`, `status`, `subagents`, tools) when fast reasoning streams fill the SSE queue; (2) fixed the `composer-form` submit race overwriting `busy=false` back to `"Thinking..."`; (3) synced `updateBusyUI(!!s.busy)` inside `loadSession()`; and (4) added a silent busy-reconciliation watchdog + `visibilitychange` sync so the UI automatically recovers even after background tab throttling or dropped connections.
- **Linux `colo web` / `colo` self-update restart failing with `ENOENT`:** Fixed `updater_self_exe_path()` / `updater_execute_restart()` on Linux where `readlink("/proc/self/exe")` returns a `" (deleted)"` suffix after in-place atomic `rename()`, cached the original executable path at startup, set `FD_CLOEXEC` on server/client sockets, and printed `Applying Colosseum update and restarting...` in the same terminal before `execv()` matching Windows UX.

## [1.6.5] - 2026-12-16

### Added
- **Live Web Research & Clarification Rules in System Prompt:** When the `web` pack is enabled, the composed system prompt now instructs the agent not to rely solely on prior knowledge for evolving or updatable information (APIs, SDKs, library versions, model names, docs, endpoints, current facts) and to verify via `&web` / `&fetch`. When `&ask` is enabled, the prompt instructs the agent to ask clarifying questions whenever important details are missing and the user has not explicitly authorized autonomous defaults.
- **Web Search (`&web` / `&fetch`) & Interactive `&ask` in AI Pack Builder:** Enabled `&web`, `&fetch`, and `&ask` inside the sandboxed WebUI AI Pack & Persona Builder so it can look up live API docs/schemas and pause with interactive single/multi-select question cards (or free-text replies) inside the builder pane before writing code.
- **Full-Featured Markdown Skills Editor in WebUI:** Upgraded the `SKILL.md` editor modal to the full code editor shell with a `⛶ Fullscreen` toggle (plus `Esc` exit), synced line-number gutter, Markdown + YAML frontmatter syntax highlighting (with nested fenced-code highlighting), live `SKILL.md` frontmatter validation badge, `Ln/Col` status bar, `Copy`/`Clear` buttons, `Tab`/`Shift+Tab` indent, `Ctrl+S` save, and drag-and-drop `.md` loading.

### Fixed
- **Skills Editor Modal Layout:** Fixed the misaligned `Filename` / `Scope` header row and clipped filename placeholder so both fields align cleanly on one baseline across desktop and narrow viewports.

## [1.6.4] - 2026-12-16

### Added
- **Lightweight Server-Only Builds (`colo-server`) for Linux, macOS & Windows:** Added a dedicated headless server-only target (`COLOSSEUM_BUILD_SERVER` / `COLOSSEUM_ONLY_SERVER=ON`) with zero OpenTUI, zero `libcmark`, and zero embedded Web UI assets. Defaults straight to headless HTTP/SSE API mode, supports any mode or persona (`--mode`, `--persona`, plus per-request `mode`/`persona`/`system_prompt` in `POST /api/run`), IPv4 & IPv6 bind addresses (`--host`/`--bind 0.0.0.0|::|IP`), custom ports (`--port`), and optional single or comma-separated multi-key auth (`--token`/`--access-key`, `COLOSSEUM_ACCESS_KEY`, or `--no-auth`). Ships as portable ZIP on Windows (no separate `.exe` installer) and one-command installer on Linux & macOS (`scripts/install-server.sh` and `scripts/install.sh --server`).
- **Live Streaming Progress & Flying Thoughts in WebUI AI Lua Editor:** Upgraded `POST /api/packs/ai-build` with real-time Server-Sent Events (`?stream=1`) streaming agent status, live reasoning/thoughts, `&set_draft` / LuaJIT validation retries, live draft updates, streaming summary text, ticking elapsed timer, and mid-build Stop/Cancel so the AI Lua builder never appears frozen.
- **Windows Setup Installer Launch Animation:** Added a smooth 60 fps Vesper-themed GDI+ launch animation in `colosseum-windows-x64-setup.exe` with layered fade-in, concentric Colosseum ring sweep-draw, warm ambient halo & pulse ripple, wordmark reveal, and smooth emblem morph into the setup header (click or press any key to skip).

### Fixed
- **Subagents not displayed in WebUI:** Added real-time `subagents` SSE streaming driven by `swarm_seq` (plus immediate pushes on `&sub`/`&submsg`/`&subfree`/`&wait`, `step_done`, and `done`), full historical subagent reconstruction from SQLite session events (`agent_snapshot_subagents_full`), `GET /api/subagents` and `POST /api/subagents/:name/stop` endpoints, a live subagents strip directly inside the chat area (visible even when the Inspector is collapsed), and rich expandable Agents cards in the Inspector (role, model, turns, tokens, elapsed time, brief, live activity trace, changed files, verdict/report, and Stop button).
- **Windows WebUI self-update hiding the console window:** Fixed `updater_execute_restart()` detaching with `CREATE_NO_WINDOW` and closing the active console window when WebUI was launched with a console (e.g. Desktop/Start Menu shortcut or `colo-web.cmd`); the update handoff script now inherits and stays attached to the existing visible console window (including ConPTY / Windows Terminal without `WT_SESSION`) so the restarted server continues cleanly in the same visible console with working `Ctrl+C`.

## [1.6.3] - 2026-12-16

### Added
- **Unified Claude `SKILL.md` Format & Global Skills Directory:** Standardized **all** skills in Colosseum — global (`%LOCALAPPDATA%\colosseum\skills` on Windows, `~/.config/colosseum/skills` / `$XDG_CONFIG_HOME/colosseum/skills` on Linux/macOS), workspace (`.colosseum/skills/`), addon-bundled Lua (`skills = { [[ ... ]] }`) and INI (`body = |` multiline blocks or `file =`), and built-in `design-review` — on the Claude / Agent Skills Markdown format (`name:` + single/multi-line `description:` YAML frontmatter + full multi-line guide, stripped on `&skill` load). Supports both flat `<name>.md` files and `<name>/SKILL.md` folders with companion files, with `Workspace > Global > Addon > Built-in` precedence (legacy plain Markdown and `{ summary, body }` formats remain supported).
- **Web UI Skills Manager & API (`/api/skills`):** Added `GET /api/skills`, `POST /api/skills/install`, `GET /api/skills/:name/source`, and `DELETE /api/skills/:name`, plus a dedicated **Skills** section in Web UI Packs Studio with click-to-copy Global/Workspace paths, drag-and-drop `.md` / `SKILL.md` upload, in-place Markdown creation/editing, and deletion.
- **Linux & macOS Installer Banner (`scripts/install.sh`):** Added the Vesper-styled Colosseum concentric-ring emblem rendered in Unicode half-blocks alongside the `Colosseum` wordmark in `install.sh` (with automatic `NO_COLOR`/non-TTY fallback).

### Fixed
- **Windows Web UI auto-update hiding the console window:** Fixed `updater_execute_restart()` on Windows unconditionally launching the restarted server with `-WindowStyle Hidden` — when Colosseum was launched via the Desktop/Start Menu shortcut or a visible terminal (conhost, Windows Terminal, or ConPTY), the restarted `colo serve` now preserves console visibility (`-WindowStyle Normal` / `Minimized`) instead of vanishing into the background.

## [1.6.2] - 2026-12-16

### Added
- **Unified Colosseum Icon:** Updated the brand emblem across the Web UI (favicon, sidebar, hero), GitHub Pages (`docs/index.html`, `docs/mark.svg`, `docs/logo-dark.svg`, `docs/logo-light.svg`), and multi-resolution Windows `.ico` (`packaging/windows/colosseum.ico`).
- **Sandboxed AI Lua Pack & Persona Builder (`POST /api/packs/ai-build`):** Build and iteratively refine LuaJIT or INI packs and personas right inside the Web UI editor using your active provider and model. Runs a scoped Colosseum agent with the full embedded Addons documentation, zero host filesystem/shell access, and live LuaJIT syntax + manifest validation (`&set_draft`, `&get_draft`, `&list_installed`).
- **Fullscreen LuaJIT / INI Editor + Safe Empty-Only Starters:** Added fullscreen mode (`⛶ Fullscreen`), live syntax/manifest validation (`POST /api/packs/validate`), Copy/Clear toolbar actions, and Pack/Persona type switching. Starter/template buttons now appear only when the editor is empty so user code can never be wiped accidentally.
- **Separated Packs & Personas Studio + Direct Upload/Delete:** Split Personas (`<config>/personas/` & `.colosseum/personas/`, `/api/personas`) cleanly from Packs (`<config>/packs/` & `.colosseum/packs/`, `/api/packs`). Personas support explicit `enable_packs` and `disable_packs` (forcing both built-in and custom packs ON/OFF while keeping unlisted packs freely toggleable), plus persona-scoped skills and identity. Added direct drag-and-drop / multi-file upload and 1-click delete for both Packs and Personas in Web UI.
- **Clickable Tool Call Inspection in Web UI:** Clicking any agent action (built-in, `&mcp`, or custom Lua/INI commands) now displays the exact literal `&command arg` + body text sent by the model with a Copy button, matching TUI parity.

### Fixed
- **Web UI Compact deadlock:** Fixed a self-deadlock in `POST /api/sessions/:id/compact` where `srv->lock` was held while `agent_compact()` invoked `cb_on_status`, hanging the server. Added proper busy locking, session switching, and `plain_chat` handling.
- **Auto-title generation on OpenRouter & reasoning models:** Increased title generation `max_tokens` headroom (1024 with 2560 retry on truncation), added OpenRouter `reasoning: { enabled: false }` when `effort=off` with automatic HTTP 400/422 fallback & per-model caching for mandatory-reasoning models (e.g. `meta/muse-ember-1.1:free`), added automatic fallback from `model_title` to the main model, and stripped inline `<think>` blocks.
- **Web UI Click-to-Copy:** Implemented a resilient `copyText()` helper (with Clipboard API + non-HTTPS fallback) fixing the missing `copyText` call on path bars and unifying copy across Packs, Personas, MCP, Themes, prompt preview, code blocks, messages, and tool calls.
- **Preview Prompt toggle:** Clicking **Preview Prompt** a second time now cleanly hides the prompt preview panel and toggles button state.
- **Custom & MCP command activity pairing:** Updated `session_activity()` so custom pack commands (e.g. `&hello`) and `&mcp` are paired with their literal `&cmd` header and body from `turns.raw`.
- **GitHub Pages typography:** Added `font-family: inherit` for form/button elements in `docs/index.html` so docs sidebar links and buttons render crisply in Inter instead of system Arial.

## [1.6.1] - 2026-12-16

### Added
- **Built-in WebUI LuaJIT & INI Code Editor:** Live syntax-highlighted code editor right inside Packs Studio (`Lua / INI Editor` + `Edit Lua` / `Edit INI` on custom pack cards) with line numbers, Tab/auto-indent, `Ctrl+S` save, drag-and-drop file loading, contextual API cheatsheet, and one-click starter templates (`Lua Tool`, `Lua Vision`, `Lua Persona + Watch`, `INI Pack`).
- **GitHub Pages Landing & Docs Site (`docs/index.html` + `.github/workflows/pages.yml`):** Vesper-themed static landing page with Colosseum logo, repository link, 1-click copyable Linux/macOS install command, direct Windows online installer download button, and built-in interactive Markdown documentation reader.

### Changed
- **Vesper default everywhere:** Vesper (`#101010` / `#FFC799`) is now the default color theme across both the Terminal TUI and Web UI.
- **Version-agnostic Windows Online Installer:** Renamed to `colosseum-windows-x64-setup.exe` (always fetches and verifies the latest GitHub release dynamically without hardcoding a version number).
- **Packs Studio presets & UX:** Built-in presets (`Agent Coding` and Personas) now lock built-in packs, commands, identity, and prompt (with a 1-click **Switch to Custom** banner); removed redundant core command checkboxes in Custom mode; persisted individual `&command` chip toggles to `config.ini`; clarified the **Replace default instructions** option; normalized and formatted Global/Workspace pack paths cleanly with click-to-copy.
- **Chat message Undo:** Added an **Undo** button right next to **Copy** on both user messages and assistant replies, backed by turn-targeted rollback (`POST /api/sessions/:id/undo` with `{"turn": <id>}`).

### Fixed
- **Chronological thoughts & actions in WebUI:** Thoughts and tool calls under a shared status block are now interleaved in exact per-turn chronological order (`Thought → Tool(s)` per step) instead of grouping all thoughts at the top above all tool calls.
- **Linux standalone portability:** Linux release tarballs now recursively bundle all non-glibc shared libraries (`libglib-2.0`, `libgobject-2.0`, `libgio-2.0`, `libjson-glib`, `libcurl`, `libsqlite3`, `libluajit`, `libcmark`, OpenSSL, etc.) into `lib/` with `$ORIGIN` RPATH (no `LD_LIBRARY_PATH` pollution) and auto-detect distro CA certificate bundles across Debian/Ubuntu, Fedora/RHEL, Arch, and openSUSE.
- **Clean Windows out-of-the-box reliability:**
  - `&bash` and `&bg` now fall back to PowerShell (UTF-8 `-EncodedCommand` / `.ps1`) instead of single-line `cmd.exe /C` when Git Bash / MSYS2 is absent, and `§env` accurately reports the active shell (`bash`, `powershell`, or `cmd.exe`).
  - `&bash` and `&bg` immediately return an actionable parse error when the command body is empty (preventing `/usr/bin/bash: -c: option requires an argument` retry loops).
  - `&grep` includes a built-in pure-C PCRE2 fallback (`GRegex`) when neither `rg` nor `grep` is installed on Windows.
  - `&patch` returns a clear hint to use `&edit` when the external `patch` utility is not installed.
- **LuaJIT `colo.state_set` / `colo.json_encode` scalar bug:** Fixed a GLib `JsonBuilder` assertion crash when storing bare strings/numbers/booleans via `colo.state_set()`.
- **Custom pack creation API:** Fixed `POST /api/packs` rejecting persona fields when `Agent Coding` mode was active.

## [1.6.0] - 2026-12-16

### Added
- Modes: `Agent Coding` (default), pure `Chat` (no packs, no `&` protocol, verbatim system prompt), `Custom`, and persona addons (`colo mode`, `--mode`, `--chat`, `--system-prompt`, `/mode`, `/prompt`, WebUI Packs Studio).
- Persona addons: identity, replaced prompt, pack toggles, bundled skills, wake intervals and zero-token Lua `watch(ctx)` with `colo.state_get/set`.
- Scriptless `event` commands; custom vision commands via `colo.attach_image` / `colo.attach_image_bytes` / `images` return (analog of `&look`).
- `colo daemon` autonomous headless loop; `POST /api/event`, `GET/PATCH /api/profile`; `colo serve --api-only --host --port --token`.
- Docs (`docs/customization.md`, `docs/addons.md`, `docs/themes.md`) and runnable `examples/`.
- WebUI: `+ Add Provider` modal.

### Changed
- Protocol: `&say` (mid-task message) no longer ends the turn; `&final` ends it.
- Windows installer is now a ~350 KB online downloader that verifies SHA-256.
- Branding simplified to "Colosseum Harness".

### Fixed
- Windows WebUI auto-update failing at the restart step.
- `.colosseum` folder appearing on the Desktop (spill/undo data moved to temp/state dirs; shortcut working dir fixed).

## [1.5.1] - 2026-12-15

### Fixed

- **Web UI — Calm Error Highlighting (`web/app.js`, `web/styles.css`):**
  - A single tool error inside a multi-step sequence no longer turns the entire `N steps` group caret/summary or the whole step title bright red — only the `N error(s)` counter fragment itself is tinted subtly red, while expanded command rows keep localized error indicators.
- **Web UI — Centered Thought Spinner & Seamless Active-Step Shimmer (`web/app.js`, `web/styles.css`):**
  - Replaced the off-center rotating snowflake (`✻`) on live Thoughts with the centered ring spinner (`.spinner.accent`).
  - Fixed the active-step shimmer gradient twitching in two places: aligned the CSS `background-size: 200% 100%` / `background-position: 200% → 0%` loop to an exact seamless tile period, and refactored `renderLiveRegion()` to patch persistent DOM slots in place so live streaming updates never reset `.shimmer` or `.spinner` animations.
  - Aligned the busy status strip above the composer (`[spinner] Thinking 3s`) on a shared typographic baseline with a vertically centered spinner.
- **Web UI — Clarified `&report` Subagents-Only Command (`src/server.c`, `src/profile.c`, `web/app.js`, `web/styles.css`):**
  - Marked `&report` as `subagent_only` in `/api/packs` and rendered it as `&report·subagents` (reflecting that it is always enabled for subagents at depth ≥ 1 while depth-0 main agents reply with `&say`), preventing it from appearing crossed out as disabled.
- **CI & Portability (`tests/terminal.py`, `tests/core.c`):**
  - Eliminated bare-ESC frame races in `tests/terminal.py` and resolved GCC 13 `-Wunused-result` warnings in `tests/core.c` mock sockets.

## [1.5.0] - 2026-12-15

### Added

- **macOS & Linux Per-User Shell Installer & Uninstaller (`scripts/install.sh`, `scripts/uninstall.sh`):**
  - One-line POSIX shell install (`curl -fsSL https://raw.githubusercontent.com/pka-human/Colosseum/main/scripts/install.sh | sh`) supporting Linux (`x64`/`arm64`) and macOS (`arm64`/`x64`) with zero `sudo` required, SHA-256 checksum verification, macOS Gatekeeper quarantine cleanup, isolated runtime install (`~/.local/lib/colosseum` + `~/.local/bin/colo` shim), and automatic shell `PATH` setup.
  - Matching one-line uninstaller (`scripts/uninstall.sh`, optional `--purge` to also delete saved config and session databases).
- **Cross-Platform Auto-Update & Seamless Restart (`src/updater.{h,c}`):**
  - Background GitHub Releases version check with SHA-256 verification and atomic in-place updates on Linux, macOS, and Windows (plus CLI `colo update [--check]`).
  - Interactive **"New Version Available"** modal with release notes, **Update & Restart**, live download progress, and **Not now** dismissal in both **TUI** (`/update`, plus top-bar `↑vX.Y.Z` indicator) and **Web UI** (`GET /api/update`, `POST /api/update/{check,apply,dismiss}` + clickable sidebar version badge).
  - Automatically restarts the harness into the updated version after install, and Web UI tabs detect the restarted server (`boot_id`) and reload automatically.
- **Theme-Synced Syntax Highlighting in Web UI (`web/app.js`, `web/styles.css`):**
  - Added full theme-synced syntax highlighting (1:1 with TUI's token palette) across `&read` file previews (with aligned line-number gutters), `&write` / `&append` previews, `&edit` / `&patch` & right-hand `Diff` views, `&bash` / `&bg` scripts, Markdown fenced code blocks, and Backend API integration snippets.
- **Collapsible Icon-Rail Sidebar in Web UI (`web/index.html`, `web/styles.css`, `web/app.js`):**
  - Left sidebar smoothly collapses to a clean `60px` icon-only rail (persisted in `localStorage`) with centered navigation icons, active indicator bar, compact `#id` session pills with hover tooltips, and workspace/theme icon controls.
- **Interactive `/help` Modal & Smooth Hover Marquee in TUI (`tui/view.c`, `tui/commands.c`, `tui/terminal.c`):**
  - Replaced the cramped `/help` notice popup with a clean, scrollable, sectioned Help modal covering composer shortcuts, mouse controls, providers/models, workspace tools, and session commands.
  - Added smooth ping-pong marquee scrolling on mouse hover for truncated text across the Welcome screen, command palette, `@file` mentions, sidebar titles/metrics, modals, and top header bar (with `…` indicator when clipped and idle).
- **Full GFM Markdown Across Web UI & TUI (`web/app.js`, `tui/rich.c`):**
  - Upgraded Web UI Markdown renderer with `h1`–`h6`, `~~~` and `` ``` `` syntax-highlighted code fences, double-backtick inline code, backslash escapes, `__bold__`/`_italic_`/`***bold italic***`/`~~strikethrough~~`, balanced-paren links & autolinks, images, recursive multi-line blockquotes, nested lists + `[~]` task checkboxes, and column-aligned pipe tables with escaped pipes.
  - Upgraded TUI `tui/rich.c` with aligned Unicode GFM pipe tables, task list markers (`○`/`◐`/`✓`), strikethrough, images, and bordered syntax-highlighted code blocks with language headers.

### Changed

- **Smart Batch Failure Propagation (`src/agent.{h,c}`, `src/prompt.c`):**
  - Replaced blanket abort-on-first-`§err` with effect-aware dependency rules: failed file mutations (`&write`/`&edit`/`&patch`/`&mv`/`&rm`) still abort subsequent mutations, shell/bg/exec, and subagent spawns; failed read-only tools (`&read`/`&grep`/`&find`/`&fetch`) abort later file mutations (preventing blind edits) while allowing independent reads/checks to continue; non-zero `&bash` exits abort later mutations/`&bg`/`&sub` while allowing independent reads and subsequent `&bash` checks to continue.
- **Clearer `&fetch` & `&digest` UI and System Prompt Descriptions (`src/profile.c`, `src/agent.c`, `src/tools.c`, `web/app.js`):**
  - Web UI now explicitly labels `&fetch` and `&digest` bodies as **Extract prompt → auxiliary reader LLM** (with Markdown-rendered summaries and HTTP status badges), clarifying why the agent writes extraction prompts and who processes them.
  - Rewrote all unclear command descriptions identified in real-world usage (`&timer`, `&wait`, `&bg`, `&bglog`, `&bash`, `&digest`, `&find`, `&grep`, `&ask`, `&sub`, `&submsg`, `&subfree`, `&report`, `&say`, `&todo`, `&edit`, `&fetch`).
  - Enhanced `&timer` to support multi-word labels, `label=<text>`, ISO8601 durations (`PT30S`), duplicate label updates, `&timer list`, and `&timer off all`; added Web UI `[multi]` checkbox support for `&ask`; improved `&grep` empty-body error message with an inline example.

### Fixed

- **Eliminated `.colosseum/run/` Workspace Pollution on `&bash` (`src/tools.c`):**
  - Moved ephemeral capture logs for synchronous `&bash` and custom `exec` commands from `<workspace>/.colosseum/run/` into the OS temp directory (`colosseum-run/`), preventing stray `.colosseum/run/bash-*.log` folders from appearing in clean directories like Desktop.
  - Added full Windows process-tree termination (`taskkill /F /T`) and unlink retry on cancelled `&bash` runs so grandchild processes never hold orphaned log handles.

## [1.4.0] - 2026-12-15

### Added

- **Vesper-Themed Native Windows Setup Installer (`packaging/windows/installer/`):**
  - Replaced plain NSIS with a custom native Win32 + GDI+ self-extracting installer (`colosseum-v1.4.0-windows-x64-setup.exe`, zero external DLL dependencies, dark title bar, PerMonitorV2 DPI scaling) styled after the standard Vesper Web UI theme.
  - Supports **Fresh Install**, **In-Place Update / Reinstall** (preserving settings & sessions), and **Uninstall** (both from Setup and Windows Apps & Features `Uninstall.exe`), with User `PATH` enabled by default and automatically cleaned up on uninstall, plus an **"Also remove settings"** toggle (`%LOCALAPPDATA%\colosseum`).
  - Installs the native dynamically linked Windows binary (`bin/colo.exe`) alongside all runtime libraries (`opentui.dll`, `lua51.dll`, GLib, SQLite, libcurl, json-glib, cmark, `ca-bundle.crt`).
- **LuaJIT Custom Pack Addons (`src/lua_pack.{h,c}`):**
  - Embedded **LuaJIT 2.1** runtime enabling drop-in `.lua` pack addons (`packs/<name>.lua` or folder-based `packs/<name>/pack.lua` with `require()` module support) and inline `lua` handlers inside `.ini` packs.
  - Full `colo.*` host API (`colo.ok`, `colo.err`, `colo.read`, `colo.write`, `colo.exists`, `colo.list_dir`, `colo.exec`, `colo.http`, `colo.json_encode`, `colo.json_decode`, `colo.env`) with per-command timeout/cancellation watchdog and custom pack instructions injected into the agent prompt.
  - Easy installation via CLI (`colo pack install <file|folder|url> [--workspace]`, `colo pack list`, `colo pack remove <name>`), TUI (`/packs install <path|url>`), and Web UI Packs Studio (drag-and-drop `.lua`/`.ini` uploader, LuaJIT template editor, and inline **Test Lua** runner).
- **Model Context Protocol (MCP) Support (`src/mcp.{h,c}`):**
  - Built-in cache-friendly `mcp` pack with `&mcp list | tools <server> [filter] | call <server> <tool> | resources <server> | read <server> <uri> | prompts <server> | prompt <server> <name>` — discovers tool schemas on demand without bloating the system prompt.
  - Supports both **`stdio`** (native Win32 & POSIX subprocess pipes) and **`Streamable HTTP`** (JSON-RPC 2.0 + SSE responses, `Mcp-Session-Id`, custom headers) configured via standard `mcpServers` JSON (`~/.config/colosseum/mcp.json` and `<workspace>/.colosseum/mcp.json`).
  - Dedicated **MCP Servers** Web UI view (with live `Test & List Tools` inspector and `mcpServers` JSON importer) and TUI `/mcp` command.
- **Custom Themes Synced Across Web UI & TUI (`src/themes.{h,c}`):**
  - Dynamic theme registry loading custom `.json` and `.ini` palettes from `$XDG_CONFIG_HOME/colosseum/themes/` and `<workspace>/.colosseum/themes/` (supporting full 19-token palettes or partial overrides from any base preset).
  - Interactive **Custom Theme Editor** with live color pickers, live preview, JSON import/export, and delete in Web UI, automatically reflected in TUI `/theme` (with `R` reload and `/theme <id>`).
- **Live Workspace Directory Switching (Web UI & TUI):**
  - Added clickable workspace directory switcher modal in Web UI sidebar (`GET /api/fs/list`, `POST /api/workspace`) with folder browser, quick Up/Home/Drives navigation, and direct path entry.
  - Added `/cd <path>` and `/dir <path>` slash commands in TUI.
- **Default Model Live Auto-Fetch & Picker (`POST /api/models`):**
  - Automatically fetches available models when an API key is entered (or when editing an existing provider) in **Providers & Model Routing**, with a searchable themed dropdown picker right inside the **Default Model** input.
- **Unsaved Changes Guard in Providers & Model Routing:**
  - Prompts with a themed confirmation dialog (`Stay` / `Discard & Leave` / `Save & Leave`) when navigating away from **Providers & Model Routing** with unsaved edits.

### Changed

- **Compact Collapsible Chat Activity & Nested Thoughts:**
  - Completed multi-step tool/thought sequences now collapse into a single compact step summary toggle (`N steps · M actions · Ts`), expanding into a clean list of steps with thoughts tucked inside each status block rather than spamming top-level rows.
  - During live execution, statuses display concisely with action counts when collapsed and expand on click to show live reasoning and tool details.
- Updated **Default Model** placeholders and provider presets to current-generation models (`claude-opus-5.5`, `gpt-5.2`, `gemini-3.5-pro`, `deepseek-v4.1-flash`).

### Fixed

- Fixed vertical baseline misalignment between sans-serif titles and monospace character counts in Thought headers.
- Fixed sidebar `Filter...` input right-edge alignment so it sits flush with session cards.
- Removed the hardcoded `260px` width cap on the topbar model pill so full provider/model names display whenever space is available.

## [1.3.0] - 2026-12-15

### Added

- **Local Web Server & Calm Embedded Web UI (`colo serve` / `colo web`):**
  - Built-in native C23 HTTP/1.1 + SSE server (`src/server.{h,c}`) with zero extra dependencies and static web assets embedded directly into the `colo` binary at build time via `cmake/EmbedWebAssets.cmake`.
  - Clean, flat, neutral single-page workspace featuring real-time SSE streaming chat, collapsible reasoning/tool traces, interactive `&ask` prompts, mid-turn steering queue, right-hand inspector (`Todo`, `Plan`, `Diff`, `Agents`, `Stats`), **Packs Studio** (with live composed system prompt & token counter), **Providers & Per-Role Model Routing**, and a **Backend API Hub** with live `/api/run` playground.
- **30 Bundled Dark & Light Themes (`src/themes.{h,c}`):**
  - Expanded the shared palette registry from 8 to 30 themes (Aura, Colosseum, Colosseum Marble, OpenCode, Catppuccin / Macchiato / Latte, Dracula, Tokyo Night, Nord, Gruvbox / Light, One Dark, Rose Pine / Dawn, Kanagawa, Everforest, Monokai, Ayu Dark, Night Owl, Palenight, Cobalt2, Synthwave84, Vesper, GitHub Dark / Light, Solarized / Light, Zenburn, Matrix), synced 1:1 between TUI and Web UI.
- **Headless Backend Modes & Dynamic Custom Packs:**
  - `colo serve --api-only [--token SECRET] [--cors ORIGIN]`: run Colosseum strictly as an HTTP/SSE agent backend (`POST /api/run`, `/api/sessions/*`, `/api/packs/*`, `/api/tool-calls/:id`).
  - `colo stdio`: zero-port NDJSON stdin/stdout backend engine for embedding into editors, bots, or services.
  - `--json` structured output flag for headless `--prompt` runs (including exact token, KV-cache, step, and timing telemetry).
  - First-class **Custom Packs** loaded from `$XDG_CONFIG_HOME/colosseum/packs/*.ini`, `<workspace>/.colosseum/packs/*.ini`, `--pack-file`, `--pack-dir`, or created via `POST /api/packs` / Packs Studio, with three executable handler backends: `exec` (local shell command with `COLO_CMD`/`COLO_PACK`/`COLO_ARG`/`COLO_ROOT` + stdin body), `webhook` (HTTP POST JSON), and `external` (SSE `external_tool_call` + `POST /api/tool-calls/:id` host callback).
  - Dynamic enable/disable toggling for both built-in and custom packs across Web UI, REST API, CLI (`--enable-pack` / `--disable-pack`), and TUI (`/packs`), with default disabled packs persisted in `config.ini`.
- **Native Anthropic & Google Gemini APIs + `/plan` Modal:**
  - Native **Anthropic Messages API** (`x-api-key`, `anthropic-version`, SSE text/thinking deltas, ephemeral prompt caching, vision images, `/v1/models`) and **Google Gemini API** (`x-goog-api-key`, `streamGenerateContent?alt=sse`, `thinkingConfig`, `inlineData` images, `/v1beta/models`) support alongside OpenAI-compatible endpoints, with `--api openai|anthropic|google`, `ANTHROPIC_API_KEY` / `GEMINI_API_KEY` / `GOOGLE_API_KEY` env fallbacks, and `/connect` presets.
  - Dedicated `/plan` command and scrollable Markdown modal (plus clickable `[Plan]` button in the sidebar and `P`/`T` switching between `/todo` and `/plan`).
- **Colosseum vs OpenCode Benchmark Suite (`bench/`, `docs/benchmark.md`):**
  - Cross-platform 5-task C engineering benchmark (`bench/run_bench.py`) with independent hidden acceptance suites and manual per-run code & trajectory reviews comparing Colosseum 1.3.0 against OpenCode v2.4.3 on the identical `deepseek-v4.1-flash` endpoint: **5/5** vs **4/5** hidden suites passed, **31–38% lower cost per task** (**45–50% lower per passed task**), **2.54× fewer total prompt tokens**, **25.2% fewer output tokens**, and **19.4% faster** wall-clock completion.
- **Native Windows Distribution (`packaging/windows/`, `scripts/package-windows.ps1`):**
  - Added NSIS Modern UI 2 per-user Windows Setup Installer (`colosseum-v1.3.0-windows-x64-setup.exe`, ~9.8 MB, no admin required, auto-configures user `PATH`, Start Menu & optional Desktop shortcuts, and Add/Remove Programs uninstaller).
  - Reorganized Windows portable ZIP with clean `bin/` runtime layout, `colo.cmd`, `colo-web.cmd`, `install.ps1` / `uninstall.ps1`, embedded `.ico` + Windows PE VersionInfo (`colosseum.rc`), and `ca-bundle.crt`.

### Changed

- Updated the system prompt so `&plan` is written as a detailed, actionable technical execution blueprint for the agent itself.
- Simplified `/connect` presets to standard API protocols (OpenAI, Anthropic, Google).
- Updated `.github/workflows/release.yml` to build and attach both the Windows NSIS Setup Installer (`.exe`) and the portable `.zip` alongside Linux and macOS archives.

### Fixed

- Fixed Windows standalone HTTPS TLS verification on machines without MSYS2 by enabling `CURLSSLOPT_NATIVE_CA` (Windows native system root certificate store) with a bundled sibling `ca-bundle.crt` fallback across all `libcurl` clients.
- Fixed Windows ConPTY startup crash (`OpenTUI error: -19` / `OT_INVALID_PHASE`) by deferring `ot_session_resize_renderer()` until `OT_TERMINAL_ACTIVE` and draining non-character key-up / modifier events before `ReadFile`.
- Fixed sidebar todo jitter during live updates by emitting `&todo` and `&plan` blocks atomically on block completion and keeping the sidebar heading offset stable.

## [1.2.0] - 2026-12-09

### Added

- **Cross-platform builds & GitHub Actions Releases (Linux, macOS, Windows)**:
  - Extended `cmake/OpenTUI.cmake`, `CMakeLists.txt`, workspace/process/terminal layers, and `core_tests` for Linux (`x64`/`arm64`), macOS (`arm64`/`x64`), and native Windows (`x64` via MSYS2 UCRT64).
  - Added `.github/workflows/ci.yml` (cross-platform build & test matrix) and `.github/workflows/release.yml` (automated self-contained `.tar.gz`/`.zip` archives + `SHA256SUMS.txt` attached to GitHub Releases on `v*` tags).
  - Added `--version` CLI flag (`colo --version`) and CMake `install()` targets with portable `$ORIGIN` / `@executable_path` RPATHs.
- Added `/clear` (alias for `/new`) and `/models` (alias for `/model`) slash commands.
- Streamed `&todo` updates live into the sidebar as soon as the model writes `&todo` (before long `&write` blocks finish).

### Changed

- Rendered streamed `&say` above live status/subagents so live streaming matches the committed chat order without a status block appearing above `&say`.
- Raised the `&write` single-message output budget hint in the system prompt to ~1000 lines.
- Renamed the top-bar collapsed thoughts indicator from `thoughts:off` to `thoughts:hidden` (and accepted `/thoughts hide|hidden|show`) so it is not confused with protocol `&thoughts` being disabled.
- Removed the redundant provider/model line from the welcome screen when connected (already displayed in the top-right header).
- Removed `effort:` from `§env` for all providers (only `model:` is passed to the model).

### Fixed

- Automatically drop `reasoning_effort` (and remember the model/endpoint pair for subsequent turns) when an endpoint rejects it with HTTP 400/422 mentioning `thinking`/`think`/`effort`.

## [1.1.0] - 2026-12-09

### Added

- **Per-role model selection for all providers**:
  - Independent `Main`, `Explore`, `Work`, `Review`, and `Title` model slots via `config.ini` (`model`, `model_explore`, `model_work`, `model_review`, `model_title`), `COLOSSEUM_MODEL_*` env vars, CLI flags (`--model-explore`, `--model-work`, `--model-review`, `--model-title`), `/model <role> <id|inherit>`, and clickable/`Alt+1..5` role tabs in the `/model` modal.
- **TUI & Agent enhancements since 1.0.0**:
  - Complete keyboard-only TUI navigation (including Russian `ЙЦУКЕН` layout shortcuts), native OpenTUI `&look` image thumbnails, copy-on-write `/undo` & `/redo`, Protocol v4.1 steering queue, spec LLM handover compaction, and subagent inspector UI.

## [1.0.0] - 2026-12-05

- Initial release of Colosseum (`colo`): C23 + OpenTUI v0.9.9 coding agent harness, OpenAI-compatible streaming client, SQLite workspace sessions, tools, subagents, compaction, and interactive setup.

[2.0.0]: https://github.com/pka-human/Colosseum/compare/v1.10.7...v2.0.0
[1.10.7]: https://github.com/pka-human/Colosseum/compare/v1.10.6...v1.10.7
[1.10.6]: https://github.com/pka-human/Colosseum/compare/v1.10.5...v1.10.6
[1.10.5]: https://github.com/pka-human/Colosseum/compare/v1.10.4...v1.10.5
[1.10.4]: https://github.com/pka-human/Colosseum/compare/v1.10.3...v1.10.4
[1.10.3]: https://github.com/pka-human/Colosseum/compare/v1.10.2...v1.10.3
[1.10.2]: https://github.com/pka-human/Colosseum/compare/v1.10.1...v1.10.2
[1.10.1]: https://github.com/pka-human/Colosseum/compare/v1.10.0...v1.10.1
[1.10.0]: https://github.com/pka-human/Colosseum/compare/v1.9.0...v1.10.0
[1.9.0]: https://github.com/pka-human/Colosseum/compare/v1.8.0...v1.9.0
[1.8.0]: https://github.com/pka-human/Colosseum/compare/v1.7.4...v1.8.0
[1.7.4]: https://github.com/pka-human/Colosseum/compare/v1.7.3...v1.7.4
[1.7.3]: https://github.com/pka-human/Colosseum/compare/v1.7.2...v1.7.3
[1.7.2]: https://github.com/pka-human/Colosseum/compare/v1.7.1...v1.7.2
[1.7.1]: https://github.com/pka-human/Colosseum/compare/v1.7.0...v1.7.1
[1.7.0]: https://github.com/pka-human/Colosseum/compare/v1.6.10...v1.7.0
[1.6.10]: https://github.com/pka-human/Colosseum/compare/v1.6.9...v1.6.10
[1.6.9]: https://github.com/pka-human/Colosseum/compare/v1.6.8...v1.6.9
[1.6.8]: https://github.com/pka-human/Colosseum/compare/v1.6.7...v1.6.8
[1.6.7]: https://github.com/pka-human/Colosseum/compare/v1.6.6...v1.6.7
[1.6.6]: https://github.com/pka-human/Colosseum/compare/v1.6.5...v1.6.6
[1.6.5]: https://github.com/pka-human/Colosseum/compare/v1.6.4...v1.6.5
[1.6.4]: https://github.com/pka-human/Colosseum/compare/v1.6.3...v1.6.4
[1.6.3]: https://github.com/pka-human/Colosseum/compare/v1.6.2...v1.6.3
[1.6.2]: https://github.com/pka-human/Colosseum/compare/v1.6.1...v1.6.2
[1.6.1]: https://github.com/pka-human/Colosseum/compare/v1.6.0...v1.6.1
[1.6.0]: https://github.com/pka-human/Colosseum/compare/v1.5.1...v1.6.0
[1.5.1]: https://github.com/pka-human/Colosseum/compare/v1.5.0...v1.5.1
[1.5.0]: https://github.com/pka-human/Colosseum/compare/v1.4.0...v1.5.0
[1.4.0]: https://github.com/pka-human/Colosseum/compare/v1.3.0...v1.4.0
[1.3.0]: https://github.com/pka-human/Colosseum/compare/v1.2.0...v1.3.0
[1.2.0]: https://github.com/pka-human/Colosseum/compare/v1.1.0...v1.2.0
[1.1.0]: https://github.com/pka-human/Colosseum/compare/66706d1...v1.1.0
[1.0.0]: https://github.com/pka-human/Colosseum/tree/66706d1
