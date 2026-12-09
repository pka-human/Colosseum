# Architecture & Development

Colosseum is a single native C23 binary (`colo`) with no JavaScript or Python runtime in production.

---

## Project Layout

```text
src/
  main.c           CLI entrypoint (interactive TUI, --prompt headless mode, --replay, --print-prompt)
  config.{h,c}     XDG config persistence (multi-provider registry, 0600 key storage, effort, UI flags)
  profile.{h,c}    Composable protocol profiles, command packs, INI profile & custom command loader
  prompt.c         Dynamic system prompt composer built from the active profile
  protocol.c       Colosseum v4.1 parser, completion gate, lenient/strict validator
  workspace.c      Pinned directory-fd reader/writer with secret & .colosseum/ policy enforcement
  snapshot.{h,c}   Instant copy-on-write per-file backups in .colosseum/undo/ for /undo & /redo
  tools.{h,c}      Tool executor (&read cache, &write, &edit, &patch, &find, &grep, &mv, &rm, &bash,
                   &bg*, &timer, &wait, &web, &fetch, &look, &digest, &skill)
  llm.{h,c}        OpenAI-compatible SSE streaming client (libcurl + json-glib) & /v1/models fetcher
  gladius.{h,c}    Gladius native Arena.ai REST+SSE client, managed `gladius serve` lifecycle, prepared/account APIs
  agent.{h,c}      Multi-step agent loop, KV-cache epochs, &ask pause/resume, compaction, subagents & critique, Gladius stateful session & 1-step undo sync
  session.c        SQLite journal (WAL), turn timing, activity pairing, undo metadata, Markdown export
  arena.h          Shared core types and interfaces

tui/
  ui.h             Shared TUI state, hit-testing actions, selection & image cache structs
  terminal.c       OpenTUI v0.9.9 host, 60 fps event loop, raw-mode lifecycle, scene frame presentation
  view.c           Welcome screen, chat timeline, live streaming, numbered &write, modals, scroll lock
  commands.c       Slash commands, keyboard-only & mouse input dispatch, background worker threads
  chat.c           Activity grouping & expandable turn traces
  image.c          Native OpenTUI image decoder/downscaler (≤480×300) with per-frame eviction
  selection.c      Content-only drag/double-/triple-click selection, Wayland/X11 clipboard & OSC 52
  rich.c           CommonMark (libcmark) + syntax highlighting
  art.c            Aspect-ratio-locked rotating 3D Braille Colosseum amphitheatre
  diff.c           Async workspace `git diff` reader
  theme.c          8 bundled color palettes (Aura default)

tests/
  core.c           GLib unit tests (protocol, profiles, workspace, scratchpad, config, tools, undo, swarm, SQLite)
  terminal.py      Real PTY end-to-end tests (TUI modals, keyboard-only, paste, scroll, images, resize)
```

---

## Persistence, Safety & Memory

- **Configuration:** Saved to `$XDG_CONFIG_HOME/colosseum/config.ini` with `0600` permissions; selected theme saved alongside it.
- **Sessions:** Stored per workspace hash in `$XDG_STATE_HOME/colosseum/<sha256>.sqlite3` (`turns`, `events`, `timing`, `undo_files`, `sessions`). Use `--memory` for ephemeral runs.
- **Copy-on-write `/undo`:** Before mutating any workspace file, only that exact file's pre-image (or creation marker) is recorded into `.colosseum/undo/`. No full-tree Git scans, sub-millisecond dispatch latency even in multi-gigabyte directories.
- **Workspace policy:** Relative, absolute, and `~/` paths are supported; `.git`, `.env`, `.env.*`, and internal `.colosseum/` paths (other than `.colosseum/tmp/` and `.colosseum/sketchpad/`) are blocked from writes.
- **Zero-leak terminal images:** Expanded `&look` previews decode, downscale immediately, destroy the full-resolution OpenTUI image handle, cap live thumbnails at 4, and run `image_cache_prune()` every frame so any collapsed, offscreen, or modal-covered image is destroyed immediately.
- **Gladius native stateful backend (`src/gladius.c`):** Auto-discovers `gladius` and spawns a managed `gladius serve --port 0 --token <ephemeral>` using unlinked temp stdio files (zero broken-pipe `SIGPIPE`), streaming typed SSE frames (`status`, `session`, `reasoning`, `text`, `metadata`, `reset`, `done`, `error`) with keepalive-aware silence timeouts. Forces `&thoughts` (`THOUGHTS_REQUIRED`) so chain-of-thought persists across stateful Arena turns and feeds `/compact`, rolls one-shot `prepared:<uuid>:<ch>` defaults back to `frontier` once claimed, syncs 1-step Arena `/undo` (with pinned frontier protection + `/undo force` `§undo` notice), defers auto-titling post-Turn-1 on the already-warm browser (`model_title` or `max` with `autoDelete`), and supports per-role subagent model routing (`explore`, `work`, `review`) with remote cleanup on `&subfree`.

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
