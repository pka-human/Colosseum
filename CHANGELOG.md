# Changelog

All notable changes to Colosseum (`colo`) are documented in this file.

## [Unreleased]

## [1.2.0] - 2026-12-09

### Added

- **Cross-platform builds & GitHub Actions Releases (Linux, macOS, Windows)**:
  - Extended `cmake/OpenTUI.cmake`, `CMakeLists.txt`, workspace/process/terminal layers, and `core_tests` for Linux (`x64`/`arm64`), macOS (`arm64`/`x64`), and native Windows (`x64` via MSYS2 UCRT64).
  - Added `.github/workflows/ci.yml` (cross-platform build & test matrix) and `.github/workflows/release.yml` (automated self-contained `.tar.gz`/`.zip` archives + `SHA256SUMS.txt` attached to GitHub Releases on `v*` tags).
  - Added `--version` CLI flag (`colo --version`) and CMake `install()` targets with portable `$ORIGIN` / `@executable_path` RPATHs.
- Added `/clear` (alias for `/new`) and `/models` (alias for `/model`) slash commands.
- Streamed `&todo` updates live into the sidebar as soon as the model writes `&todo` (before long `&write` blocks finish).
- Added client-side automatic recovery (`POST /v1/sessions/{id}/recover`) in `gladius_turn_stream` whenever a Gladius SSE stream drops or ends before `event: done`.

### Changed

- Rendered streamed `&say` above live status/subagents so live streaming matches the committed chat order without a status block appearing above `&say`.
- Raised the `&write` single-message output budget hint in the system prompt to ~1000 lines.
- Renamed the top-bar collapsed thoughts indicator from `thoughts:off` to `thoughts:hidden` (and accepted `/thoughts hide|hidden|show`) so it is not confused with protocol `&thoughts` being disabled.
- Removed the redundant provider/model line from the welcome screen when connected (already displayed in the top-right header).
- Removed `effort:` from `§env` for all providers (only `model:` is passed to the model), and hid/disabled `/effort` when using Gladius.

### Fixed

- Automatically drop `reasoning_effort` (and remember the model/endpoint pair for subsequent turns) when an OpenAI-compatible provider rejects it with HTTP 400/422 mentioning `thinking`/`think`/`effort` (for example Ollama's `"gemma3:270m" does not support thinking`).

## [1.1.0] - 2026-12-09

### Added

- **Native Gladius Arena.ai integration (`kind=gladius`)**:
  - Auto-discovery and pipe-free managed lifecycle for `gladius serve` (`--gladius`, `--gladius-bin`, `--gladius-account`, and `6:Gladius` preset in `/connect`).
  - Stateful SSE streaming with keepalive-aware silence timeouts, forced `&thoughts` continuity across turns, BID auto-skip resets, and structured error classification.
  - Frontier access via single-channel anonymous battle (`battle:a` / `battle:b`), automatic best-ZeBench `frontier` mode, and strictly single-session `prepared:<uuid>:<ch>` chats (with automatic rollover to `frontier` once claimed).
  - Dedicated TUI commands and overlays: `/gladius` dashboard (server/session/accounts/quotas/prepared pool + live background job log), `/prepare`, `/prepared`, and `/recycle [account_id] [--yes]` (dry-run preview + confirmed exclusive account recycle to refresh exhausted frontier battle pools).
  - Enriched `/model` picker on Gladius with ZeBench scores, channel/sibling details, capabilities, `(free)` tags, and quick `[Refresh ^R]` / `[Prepare ^P]` / `[Gladius]` actions.
  - Native 1-step Arena `/undo` sync with frontier-session protection and `/undo force` (`§undo` continuation notice).
  - Deferred post-Turn-1 warm auto-titling (`model_title` or `max` with `autoDelete: true`).
  - Full subagent support (`&sub`, `&submsg`, `&wait`, `&subfree`) over Gladius with per-role routing, multi-account round-robin, live status telemetry, context-overflow recovery, and automatic remote session cleanup.
- **Per-role model selection for all providers (OpenAI-compatible & Gladius)**:
  - Independent `Main`, `Explore`, `Work`, `Review`, and `Title` model slots via `config.ini` (`model`, `model_explore`, `model_work`, `model_review`, `model_title`), `COLOSSEUM_MODEL_*` env vars, CLI flags (`--model-explore`, `--model-work`, `--model-review`, `--model-title`), `/model <role> <id|inherit>`, and clickable/`Alt+1..5` role tabs in the `/model` modal.
- **TUI & Agent enhancements since 1.0.0**:
  - Complete keyboard-only TUI navigation (including Russian `ЙЦУКЕН` layout shortcuts), native OpenTUI `&look` image thumbnails, copy-on-write `/undo` & `/redo`, Protocol v4.1 steering queue, spec LLM handover compaction, and subagent inspector UI.

## [1.0.0] - 2026-12-05

- Initial release of Colosseum (`colo`): C23 + OpenTUI v0.9.9 coding agent harness, OpenAI-compatible streaming client, SQLite workspace sessions, tools, subagents, compaction, and interactive setup.

[Unreleased]: https://github.com/pka-human/Colosseum/compare/v1.2.0...HEAD
[1.2.0]: https://github.com/pka-human/Colosseum/compare/v1.1.0...v1.2.0
[1.1.0]: https://github.com/pka-human/Colosseum/compare/66116d1...v1.1.0
