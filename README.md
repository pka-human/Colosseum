# Colosseum

A local C23 workbench for the Colosseum v4 text protocol. Journal a conversation, inspect workspace files, or replay a sample coding session. No model, credentials, network service, or JavaScript runtime is needed to use it.

![A rate-limit change in Colosseum: the conversation sidebar slides in, action counts grow beside the status, and a click expands the recorded commands in chat](docs/terminal.gif)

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

Type **`/demo`** to replay a nine-step coding session adapted from §10.4 of the v4 specification. A user asks for a default API rate limit of 60. An edit matches two classes; the agent checks both, narrows the change, documents the setting, and verifies it with a regression test. Commands, output, and the patch are sample data. The replay runs in memory, without reading files, executing commands, or writing to your session journal. **Esc** returns to your original conversation.

Chat groups recorded actions under their status: **▸ Documenting and testing the limit... (2 edits, 1 tool)**. Counts grow as more actions arrive. Hover to highlight the row; click to unfold commands and output directly below it, then click again to fold it. Each group opens independently. The welcome screen has no sidebar. In a conversation, the sidebar slides in and its title decodes letter by letter above the checklist; narrow terminals show a compact version above chat. Reduced motion shows the final panel and title immediately.

| Input | Result |
| --- | --- |
| `/` or Ctrl+P | Open the command palette. Type a prefix, use ↑/↓ to select, and **Tab** to complete without running. For example, `/rea` + Tab inserts `/read `, ready for a path. Enter runs the command. Ctrl+P keeps your unfinished message while you inspect the workspace. |
| `/read README.md:1-12` | Read numbered lines inside the workspace. Double-quote a path containing spaces. |
| `&say Hello` | Submit a protocol message. Paste a block or use Ctrl+J for a new line. |
| Plain text | Append a user message to the journal. |
| `/todo` | Open the checklist over chat. Click the completion count for the same dialog. Esc returns to your place in chat. |
| `/activity` | Expand or fold the latest activity group in chat. Scroll the conversation with PgUp/PgDn or the mouse wheel. |
| `/diff` | Inspect the staged Git patch in a scrollable dialog. Git is optional. A `.patch` or `.diff` read also displays in color inside its activity entry. |
| Drag to select | Drag across text and release to copy. On Wayland and X11 the app serves subsequent paste requests while running. With no desktop clipboard it sends OSC 52; the terminal must allow clipboard writes. The footer shows which path was used. |
| `/sessions` | Pick a session with ↑/↓ and Enter. Delete asks for confirmation: Y erases the selected transcript, Esc cancels. |
| `/new`, `/resume 1` | Start an empty session or resume one by number. |
| `/theme` | Preview colors with ↑/↓. Enter saves the theme across workspaces; Esc restores the previous one. |
| `/motion`, `/help`, `/quit` | Toggle animation, see controls, or exit. Ctrl+Q also exits. |

The eight bundled [OpenCode palettes](https://github.com/anomalyco/opencode/tree/2204311ec6e966db8d67988ab3638ad95a811a46/packages/tui/src/theme/assets) are Aura (default), Catppuccin, Dracula, Nord, Gruvbox, Tokyo Night, GitHub Light and Solarized. The selected name is stored in `$XDG_CONFIG_HOME/colosseum/theme` (normally `~/.config/colosseum/theme`). The Braille amphitheatre fades in and rotates on the welcome screen. It fades out when the conversation starts. `--no-motion`, `/motion` or `COLOSSEUM_REDUCED_MOTION=1` freezes the model, makes transitions instant, and uses a static busy indicator.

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
