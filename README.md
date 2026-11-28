# Colosseum

A local workbench for the Colosseum v4 text protocol. Type a message, replay a recorded turn, or watch a trace read the current workspace. The same C23 core handles all three paths. No model, credentials, network service, or JavaScript runtime is needed to use it.

![A terminal recording of the amphitheatre, command palette, and workspace inspection trace](docs/terminal.gif)

## Build and run

Linux (glibc, x86-64 or arm64), a C23 compiler, CMake 3.24+, pkg-config, GLib 2.72+, SQLite 3 and Python 3 for the terminal test. Ninja is optional.

```sh
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
./build/colosseum
```

The first configure fetches the official [OpenTUI v0.9.9 native release](https://github.com/anomalyco/opentui/releases/tag/v0.9.9) and checks its SHA-256. For an offline build, pass `-DOPENTUI_ROOT=/path/to/extracted/native-release`; keep `opentui.h` and `libopentui.so` together. The executable links the native library from that location or the build tree.

## First session

Type **`/demo`** and press Enter. Watch the status spinner and Todo checklist as the trace reads your workspace. The conversation shows replies and a small **▸ 1 read** entry. Click that entry for the exact command and its recorded directory listing; **Esc** takes you back. Opening an entry never reruns the command. Technical plans and thoughts stay in session storage.

| Input | Result |
| --- | --- |
| `/` or Ctrl+P | Open the filterable command palette. Use ↑/↓ and Enter. |
| `/read README.md:1-12` | Read numbered lines inside the workspace. Double-quote a path containing spaces. |
| `&say Hello` | Submit a protocol message. Paste a block or use Ctrl+J for a new line. |
| Plain text | Append a user message to the journal. |
| `/todo`, `/log`, Tab | Switch between Todo and the conversation. |
| `/activity` | Inspect the latest activity. Click an older summary to inspect that turn. PgUp/PgDn or the mouse wheel scroll the view. |
| `/diff` or **Staged diff** | Open a colorized, read-only preview of this workspace’s staged Git changes. Git is optional. A `.patch` or `.diff` read also displays in color inside its activity entry. |
| `/new`, `/sessions`, `/resume 1` | Start, list, or resume a workspace session. |
| `/motion`, `/help`, `/quit` | Toggle animation, see controls, or exit. Ctrl+Q also exits. |

The default palette draws on [OpenCode’s Aura theme](https://github.com/anomalyco/opencode/blob/dev/packages/tui/src/theme/assets/aura.json): near-black panels, violet focus and mint checkmarks. Wide terminals place Todo beside the conversation; compact layouts show a checklist preview above the prompt. A quiet, rotating Braille amphitheatre occupies spare space. `--no-motion`, `/motion` or `COLOSSEUM_REDUCED_MOTION=1` freezes the backdrop, uses a static busy indicator and opens menus immediately.

### Replay without a terminal

```sh
printf '&status Inspecting the project\n&read README.md:1-3\n&end\n' |
  ./build/colosseum --memory --replay - --finish unknown
```

`--replay FILE` accepts one assistant message and prints its status, reply and activity counts. Add `--verbose` to inspect protocol sections and tool output. `--finish` accepts `complete`, `length`, `error`, `filter`, or `unknown`. Exit code 0 means the batch succeeded; 2 indicates a protocol/action rejection or invalid arguments; 1 indicates a host or storage failure. `--root DIR` selects the workspace for both replay and the TUI.

## Core behavior in this milestone

- **Parse before running.** The local profile accepts `&thoughts`, `&status`, `&plan`, `&todo`, `&say`, `&read`, and `&end`. BOM/CRLF normalization, column-zero recognition, escaping, quoted paths, typo detection, and block ordering apply to the whole message. A syntax error executes nothing. `&thoughts` remains in storage and is omitted from the journal view.
- **Gate incomplete input.** A truncated finish drops the last recognized command; `unknown` needs a trailing `&end`. A column-zero `§` cuts the message before that line. A partial `&say` or `&status` is marked incomplete and never becomes the active status. Execution stops after the first failed action and records the remaining commands in `§aborted`.
- **Read the workspace.** `&read` opens files and lists directories relative to a pinned root. It rejects absolute paths, `..`, symlinks, special files, and private paths (`.git`, `.colosseum`, `.env`, `.env.*`). Reads are bounded: 2 MiB per file, up to 300 lines, 2,000 characters per line and 20,000 content characters per result. Directories show the first 100 entries in sorted order.
- **Keep the evidence.** SQLite stores raw messages and projected events separately, in one transaction per turn. A cut stores only the raw prefix. The latest `&plan` and `&todo` replace their previous projections. Chat summarizes the most recent 120 turns and loads full action output on demand; the entire transcript stays on disk. Restarting opens the selected session without re-executing tools.

Workspace state lives in `$XDG_STATE_HOME/colosseum/` (normally `~/.local/state/colosseum/`), keyed by the canonical workspace path. `--memory` makes the whole session disposable.

## Implementation plan

| Milestone | Deliverable | Verification |
| --- | --- | --- |
| **Local workbench — implemented** | Strict local protocol profile (`src/protocol.c`), confined reader (`src/workspace.c`), session journal (`src/session.c`), native OpenTUI host and views (`tui/`). | Grammar cases, truncation at every byte, traversal rejection, transaction rollback, and a real PTY workflow covering resize, paste, resume and terminal restoration. |
| **Workspace changes** | Add the file-read registry and stale checks; then permissions, plan gate, atomic `&write`/`&edit`, and checkpoints (spec §§4.3, 4.8, 6). | A stale or denied edit leaves the file intact; multi-edit failure changes nothing. |
| **Turn lifecycle** | Add incremental stream projection, `&ask`/away, process supervision, timers and waits (spec §§2, 4). | A cancelled question or process, a late event, and a restarted session reach the expected state. |
| **Context and providers** | Add epochs and mechanical handover before connecting an optional model adapter (spec §§8–9). | Recorded sessions survive compaction; transport-specific finish reasons pass the same gate as local replay. |

The local profile is deliberately smaller than the full v4 grammar. Unsupported v4 actions are reported as unavailable rather than simulated.
