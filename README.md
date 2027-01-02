<br>

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/logo-dark.svg">
    <img src="docs/logo-light.svg" alt="Colosseum" width="340">
  </picture>
</p>

<p align="center">
  Colosseum Harness: an open, scriptable platform for LLM agents with a TUI, local Web UI, headless server, and standalone <code>colo-core</code> C library. Ships with <code>coding</code> and plain <code>chat</code> agents; extend with addons, custom agents, and themes.<br>
  Native C23 (~0.8–1.7 MiB binary · 7–10 MiB idle private RAM) · plain-text <code>&amp;</code> protocol · warm KV-cache epochs · LuaJIT addons · MCP · custom themes · zero JS/Python runtime.
</p>

<p align="center">
  <a href="#install">Install</a>&nbsp;&nbsp;·&nbsp;
  <a href="#quickstart">Quickstart</a>&nbsp;&nbsp;·&nbsp;
  <a href="docs/customization.md">Customize</a>&nbsp;&nbsp;·&nbsp;
  <a href="docs/addons.md">Addons</a>&nbsp;&nbsp;·&nbsp;<a href="docs/skills.md">Skills</a>&nbsp;&nbsp;·&nbsp;
  <a href="docs/themes.md">Themes</a>&nbsp;&nbsp;·&nbsp;
  <a href="examples/">Examples</a>&nbsp;&nbsp;·&nbsp;
  <a href="docs/server.md">Web UI &amp; Backend</a>&nbsp;&nbsp;·&nbsp;
  <a href="docs/benchmark.md">Benchmark vs OpenCode</a>&nbsp;&nbsp;·&nbsp;
  <a href="#footprint-binary-size--ram">Footprint</a>&nbsp;&nbsp;·&nbsp;
  <a href="docs/tui.md">TUI &amp; Keys</a>&nbsp;&nbsp;·&nbsp;
  <a href="docs/protocol.md">Protocol</a>&nbsp;&nbsp;·&nbsp;
  <a href="docs/profiles.md">Profiles &amp; CLI</a>&nbsp;&nbsp;·&nbsp;
  <a href="docs/colo-core.md">colo-core</a>&nbsp;&nbsp;·&nbsp;
  <a href="docs/architecture.md">Architecture</a>&nbsp;&nbsp;·&nbsp;
  <a href="LICENSE">MIT</a>
</p>

<br>

## Install

### macOS & Linux (per-user, no `sudo`)

```sh
curl -fsSL https://raw.githubusercontent.com/pka-human/Colosseum/main/scripts/install.sh | sh
```

Uninstall (add `--purge` to also remove saved config & sessions):

```sh
curl -fsSL https://raw.githubusercontent.com/pka-human/Colosseum/main/scripts/uninstall.sh | sh
```

### Windows (x64)

Download and run [**`colosseum-windows-x64-setup.exe`**](https://github.com/pka-human/Colosseum/releases/latest/download/colosseum-windows-x64-setup.exe) (lightweight ~350 KB online installer — always fetches & verifies the latest release per-user, with Install, Update & Uninstall), or grab a portable ZIP from [GitHub Releases](https://github.com/pka-human/Colosseum/releases).

### Lightweight Server-Only (`colo-server`, no WebUI / no TUI)

Pure headless Colosseum HTTP/SSE/stdio/daemon server without OpenTUI, `libcmark`, or embedded Web UI assets — run any built-in or custom Agent (`--no-workspace`, concurrent multi-session pool via `POST /api/event` with `session_id`) on any IP/port with or without access keys:

```sh
# Linux & macOS (per-user, no sudo)
curl -fsSL https://raw.githubusercontent.com/pka-human/Colosseum/main/scripts/install-server.sh | sh

# Start on any IP/port, with any agent, with or without access keys:
colo-server --host 0.0.0.0 --port 4096 --agent support-bot --no-workspace --max-sessions 64 --access-key secret1,secret2
colo-server --agent chat --bind 127.0.0.1 --port 8080 --no-auth
```

On **Windows**, download the portable `colosseum-server-v*-windows-x64.zip` directly from [GitHub Releases](https://github.com/pka-human/Colosseum/releases) (no separate `.exe` installer required — just extract and run `colo-server.exe`).

> **Auto-Update:** Colosseum checks GitHub Releases automatically and shows an in-app **New Version Available** dialog in both TUI (`/update`) and Web UI (with **Not now**). Accepting downloads, verifies SHA-256, updates in place, and restarts seamlessly (reloading Web UI tabs automatically). You can also run `colo update` from the terminal.

---

**Colosseum** (`colo`) is a fast, native AI agent harness built on the plain-text `&` Colosseum v4.1 protocol, [OpenTUI](https://github.com/anomalyco/opentui), and an embedded zero-dependency HTTP/SSE Web UI & backend server. Models emit simple line-oriented command blocks instead of JSON tool calls while the harness keeps the prompt cache warm across long multi-step sessions.

## Why Colosseum

- **Tiny native C23 binary & minimal RAM:** `colo` is a **1.74 MiB** native executable (**0.82 MiB / 835 KiB** for headless `colo-server`, with themes, WebUI, and GUI resources stripped) with zero Node.js, Bun, or Python runtime and no compiled model table. At idle it uses **7.0–10.0 MiB private RAM** (**27.9–33.5 MiB** working set) — **11–50× less private RAM** and **3.2–6.7× lower working set** than Pi and OpenCode ([measurements & table](#footprint-binary-size--ram)).
- **Plain-text `&` protocol (v4.1 rev. v8.0):** Full file, shell, background-job, web, native vision (`&look`), reducer (`&digest`), timer, and subagent/critique (`&sub`, `role=review`) toolset without JSON schema bloat.
- **Self-authoring & embeddable core:** Built-in `colosseum-authoring` skill plus `&skill_save`, `&pack_save`, live `&pack_enable`, save-only `&agent_save` (custom agents stay user-activated), and MCP install/enable via `&mcp_save` / `&mcp_enable`. Standalone network-free **`colo-core`** library (shared by default, optional static, GLib only) exposes a GLib-free C ABI (`include/colo-core.h`) for embedding Colosseum's bare protocol and agent loop in custom harnesses, while `colo-llm` provides the HTTP/SSE transport wrapper.
- **31–38% lower cost per task vs OpenCode:** In our reproducible 5-task C benchmark on identical `deepseek-v4.1-flash`, Colosseum passed **5/5 hidden suites** vs **4/5** while using **2.54× fewer total prompt tokens**, **25.2% fewer output tokens**, and finishing **19% faster** ([full report & per-run code/trajectory review](docs/benchmark.md)).
- **Local Web UI + Custom Themes (`colo web` / `colo serve`):** Calm, flat single-binary web interface with streaming chat, slash commands, `@file` workspace mentions, image attachments with previews (paths are passed to the agent for `&look`), `/btw` side-channel Q&A that does not interrupt or pollute the main context, per-file diff browser, collapsible step summaries, workspace directory switcher, live `Todo`/`Plan`/`Diff`/`Agents`/`Stats` inspector, Packs Studio, MCP Servers, Providers & Per-Role Routing, and 30 built-in + custom dark & light themes synced 1:1 with the TUI. `colo web` is single-instance: launching it again just opens the already-running Web UI.
- **Embeddable Headless Backend, LuaJIT Addons & MCP:** Run as a pure REST/SSE server (`colo serve --api-only`), zero-port NDJSON engine (`colo stdio`), or JSON CLI (`colo --prompt ... --json`). Toggle built-in packs (`core`, `fs`, `exec`, `web`, `vision`, `subagents`, `skills`, `mcp`), install drop-in **LuaJIT** `.lua` / `.ini` pack addons (`colo pack install ...`), or connect `stdio` / `Streamable HTTP` **MCP** servers (`&mcp` / `/mcp`).
- **Native keyboard-first TUI:** 60 fps OpenTUI interface with 100% keyboard navigation + full mouse support, `/cd`, `/providers`, `/connect`, `/model` (`Main`/`Explore`/`Work`/`Review`/`Title`), `/packs`, `/mcp`, `/todo`, copy-on-write `/undo` & `/redo`, inline `&look` previews, and built-in + custom themes.

## Benchmark vs OpenCode

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/benchmark-dark.svg">
    <img src="docs/benchmark-light.svg" alt="Colosseum vs OpenCode Benchmark Infographic" width="100%">
  </picture>
</p>

Measured on 5 multi-file C engineering tasks (`deepseek-v4.1-flash`, identical provider/prompts, isolated temp sandboxes & independent hidden test suites — [full report, raw telemetry & per-run code/trajectory review](docs/benchmark.md)):

| Metric | Colosseum `v1.3.0` | OpenCode `v2.4.3` | Delta |
| --- | ---: | ---: | ---: |
| Hidden Acceptance Pass Rate | **5 / 5 (100%)** | 4 / 5 (80%) | **+1 solved task** |
| Zero-Warning Builds (`-Wall -Wextra -Werror`) | **5 / 5** | 5 / 5 | Equal |
| Total Prompt Tokens (Uncached + Cached) | **266,229** | 676,513 | **-60.6% (2.54× fewer)** |
| Uncached Input Tokens | **30,453** | 38,945 | **-21.8%** |
| Output Tokens | **40,223** | 53,799 | **-25.2%** |
| Total Steps / Wall-Clock Time | **41 steps · 332 s** | 49 steps · 412 s | **-16% steps · -19% time** |
| Cost / Task (DeepSeek / Sonnet rates) | **\$0.0064 / \$0.153** | \$0.0103 / \$0.223 | **-37.6% / -31.4%** |
| Cost / Passed Task (DeepSeek / Sonnet) | **\$0.0064 / \$0.153** | \$0.0128 / \$0.279 | **-50.1% / -45.1%** |

**Per-task summary:** Both harnesses solved `T1 LRU Bugfix`, `T2 RFC-4180 CSV Parser`, `T3 INI Inheritance`, and `T5 Expression Evaluator` with zero compiler warnings (`-Wall -Wextra -Werror`). On `T4 HTTP URL Router`, Colosseum passed every hidden check while OpenCode hardcoded wildcard param names to literal `"*"` instead of extracting `*path` -> `"path"`. Full manual review of every generated implementation and execution trajectory is in [docs/benchmark.md](docs/benchmark.md).

## Footprint: Binary Size & RAM

Measured on Windows 11 x64 (`10.0.26100`, Intel Core i7-12650H) after 4 s steady-state idle in an isolated empty workspace with zero active LLM requests (`WorkingSet64` and `PrivateMemorySize64`):

| Harness | Runtime | Executable / Package Size | Full Windows Footprint | Idle Working Set | Idle Private RAM |
| --- | --- | ---: | ---: | ---: | ---: |
| **Colosseum `colo-server` `v1.10.7`** | Native C23 | **0.82 MiB** (`colo-server.exe`, 835 KiB) | **22.5 MiB** (+26 DLLs) | **28.1 MiB** | **7.0 MiB** |
| **Colosseum `colo` `v1.10.7` (`stdio`)** | Native C23 | **1.74 MiB** (`colo.exe`) | **32.4 MiB** (+`opentui.dll` & 27 DLLs) | **27.9 MiB** | **8.9 MiB** |
| **Colosseum `colo` `v1.10.7` (`serve` + Web UI)** | Native C23 | **1.74 MiB** (`colo.exe`) | **32.4 MiB** (+`opentui.dll` & 27 DLLs) | **33.5 MiB** | **10.0 MiB** |
| Pi `v1.12.0` (`@earendil-works/pi-coding-agent`, `--mode rpc`) | Node.js `v26.15.0` (V8) | 119.4 MiB (`node_modules`, 121 pkgs) | 214.7 MiB (+`node.exe`, 95.3 MiB) | 89.6 MiB | 96.5 MiB |
| OpenCode `v2.6.7` (`opencode serve`) | Bun-compiled binary | 260.7 MiB (`opencode.exe`) | 260.7 MiB (single binary) | 187.7 MiB | 353.1 MiB |

- `colo serve --api-only` measures **28.2 MiB** working set / **8.8 MiB** private RAM.
- **vs OpenCode (`opencode serve`):** `colo-server` uses **50× less private RAM** (**6.7× lower working set**) and `colo serve` (with embedded Web UI) uses **35× less private RAM** (**5.6× lower working set**), with a **150–320× smaller executable** (**8–12× smaller** even with all bundled Windows DLLs).
- **vs Pi (`pi --mode rpc`):** `colo stdio` uses **10.9× less private RAM** (**3.2× lower working set**) and **3.7–6.6× less disk space** (`32.4 MiB` full Windows bundle vs `119.4 MiB` `node_modules` / `214.7 MiB` with `node.exe`). Pi also ships a Bun-compiled standalone Windows release archive (`pi-windows-x64.zip`, `59.2 MiB` compressed).
- On Linux/macOS, `colo` links dynamically against system libraries (`glib`, `curl`, `sqlite3`, `luajit`, etc.), keeping disk usage close to the ~0.8–1.7 MiB native binary (plus `libopentui` for the TUI).
- **Dynamic model catalog (zero compiled table):** Model context windows and reasoning flags are fetched from `models.dev/api.json` into a 24h ETag cache (prefetched at startup; the first request waits briefly if the cache is cold). For offline or air-gapped environments, pass a local catalog file (`--models-file path.{json,tsv}` / `COLOSSEUM_MODELS_FILE`), or disable fetching (`--no-models-db` / `COLOSSEUM_NO_MODELS_DEV=1`) and configure models explicitly:
  ```sh
  colo --no-models-db --model my-model --context-window 262144 --max-tokens 32768 \
       --model-reasoning effort --model-efforts low,high,max --model-vision
  ```
  Persistent per-model overrides are also supported under `[model.<id>]` in `config.ini` (`context_window`, `max_output`, `reasoning`, `efforts`, `vision`).

## Quickstart

### Download Prebuilt Releases

Grab the latest release from [GitHub Releases](https://github.com/pka-human/Colosseum/releases):

- **macOS (arm64) & Linux (x64 / arm64):** Run the one-line installer at the top of this README (installs to `~/.local/lib/colosseum` and links `~/.local/bin/colo`), or extract the `.tar.gz` archive manually and run `./colo` or `./colo web`.
- **Windows (x64):** Run [**`colosseum-windows-x64-setup.exe`**](https://github.com/pka-human/Colosseum/releases/latest/download/colosseum-windows-x64-setup.exe) (lightweight online Vesper-themed per-user installer that fetches & verifies the latest release, with Install, Update & Uninstall + optional "Also remove settings"), or extract the portable ZIP (`colo-web.cmd`, `colo.cmd`, or `.\install.ps1`).

### Run Modes

```sh
# 1. Interactive Terminal TUI
colo

# 2. Local Web UI (opens http://127.0.0.1:4096)
colo web

# 3. Headless HTTP/SSE Backend API (full binary or lightweight colo-server)
colo serve --api-only --host 127.0.0.1 --port 4096 --token my-secret
colo-server --host 0.0.0.0 --port 4096 --agent support-bot --no-workspace --access-key key1,key2

# 4. Zero-Port NDJSON Stdio Backend
colo stdio --root . --packs core,fs

# 5. One-Shot Headless CLI (plain text or structured JSON)
colo --root . --prompt "Run the test suite and fix any failures." --json
```

### Build from Source

Requires a C23 compiler, CMake 3.24+, `pkg-config`, GLib 2.72+, SQLite 3, `libcurl`, `json-glib-1.0`, `libcmark`, and `luajit`:

```sh
cmake -S . -B build -G Ninja
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/colo
```

To build the self-contained Windows portable ZIP & native Vesper-themed Setup installer locally:

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\package-windows.ps1 -Version 1.5.0
```

## Documentation

| Guide | Covers |
| --- | --- |
| **[Web UI, Backend API & Custom Packs](docs/server.md)** | `colo web`, `colo serve --api-only`, `colo stdio`, REST/SSE endpoints, custom `.ini` packs (`exec`/`webhook`/`external`), and 30 themes. |
| **[Web UI Mods](docs/web-mods.md)** | Install CSS and JavaScript mods from a directory or a direct `mod.json` URL with `colo mod install`, `/mods install`, or the Web UI. |
| **[Benchmark vs OpenCode](docs/benchmark.md)** | Full 5-task cost, token, KV-cache, latency, and hidden-test quality comparison + reproduction script. |
| **[TUI & Controls](docs/tui.md)** | All slash commands (including `/packs`, `/todo`, `/reasoning`, `/memo`, `/theme`), keyboard & mouse shortcuts, scroll-lock, and inline `&look` previews. |
| **[Protocol v4.1](docs/protocol.md)** | Plain-text `&` command reference, subagents & critique, KV-cache compaction, `.colosseum/tmp/` & `.colosseum/sketchpad/`. |
| **[Headless CLI & Profiles](docs/profiles.md)** | `--prompt`, `--json`, `--replay`, `--print-prompt`, env vars, composable packs & custom INI profiles. |
| **[Architecture & Dev](docs/architecture.md)** | Codebase layout (`src/`, `web/`, `tui/`, `packaging/`, `bench/`, `tests/`), SQLite & copy-on-write `/undo`, offline builds & ASan/UBSan tests. |

## License

[MIT](LICENSE)
