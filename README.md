# Colosseum

A local C23 workbench for the Colosseum v4 text protocol. Journal a conversation, inspect workspace files, or replay a sample coding session. No model, credentials, network service, or JavaScript runtime is needed to use it.

![Colosseum replays a signed webhook receiver: numbered questions in the composer, a timed build, Markdown replies, a command trace and theme previews](docs/terminal.gif)

## Build and run

Linux (glibc, x86-64 or arm64), a C23 compiler, CMake 3.24+, pkg-config, GLib 2.72+, SQLite 3, libcmark (CommonMark) and Python 3 for the terminal test. Ninja is optional.

```sh
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
./build/colosseum
```

The first configure fetches the official [OpenTUI v0.9.9 native release](https://github.com/anomalyco/opentui/releases/tag/v0.9.9) and checks its SHA-256. For an offline build, pass `-DOPENTUI_ROOT=/path/to/extracted/native-release`; keep `opentui.h` and `libopentui.so` together. The executable links the native library from that location or the build tree.

## First session

Type **`/demo`** for the 17-step webhook receiver from §11.1 of the v4 specification. Watch the agent ask about the framework and signature scheme, write the endpoint, test valid and invalid signatures, then verify a signed request against a running server. Replies stream word by word; statuses appear immediately and counts advance as each recorded result arrives. The replay, including its choices, timings and patch, is sample data. It executes no commands and neither reads workspace files nor writes journal entries. **Esc** returns to your conversation.

Chat groups actions under their status: **▸ Building and testing the receiver... (2 edits, 1 tool, 32s)**. Click to unfold the commands and output in place. Status times measure local execution; the **Cycle** below a reply includes elapsed time since the user message or the start of the next response cycle. Older journals without timings are still readable. The welcome artwork stays in place as the conversation sidebar enters; narrow terminals move the checklist above chat.

The header reads `Colosseum / <workspace>`. **Model: offline** means no model is connected; **Model: replay** identifies the sample. If another model supplies your protocol text, `--model NAME` or `COLOSSEUM_MODEL` labels its source without making an API call.

| Input | Result |
| --- | --- |
| `/` or Ctrl+P | Open the command palette. Type a prefix, use ↑/↓ to select, and **Tab** to complete without running. For example, `/rea` + Tab inserts `/read `, ready for a path. Enter runs the command. Ctrl+P keeps your unfinished message while you inspect the workspace. |
| `/read README.md:1-12` | Read numbered lines inside the workspace. Double-quote a path containing spaces. |
| `&say Hello` | Render a CommonMark reply: headings, emphasis, lists, quotes, links, inline code and syntax-colored code blocks. Paste a block or use Shift+Enter for a new line. |
| `&ask Framework?` | Put 2–5 options on the following lines, optionally as `label \| explanation`. The question takes the place of the composer. Press a number, click a choice, or use ↑/↓ and Enter. The last row lets you type your own answer; Esc leaves the editor, then Esc dismisses the question. With ` [multi]`, Space marks choices and Enter sends them. Up to four questions appear in sequence. The conversation keeps each question and its answer. Noninteractive replay records the recommended first choice. |
| Plain text | Shift+Enter adds a line; Enter sends the whole message. Ctrl+J also adds a line on terminals that send Enter and Shift+Enter identically. The composer shows up to six draft lines. ↑/↓ recalls previous input and restores your draft. |
| `/todo` | Open the checklist over chat. Click the completion count for the same dialog. Esc returns to your place in chat. |
| `/activity` | Expand or fold the latest activity group. Drag the scrollbar beside the sidebar, click its track, use PgUp/PgDn, or turn the mouse wheel. |
| `/diff` | Inspect the staged Git patch in a scrollable dialog. Git is optional. A `.patch` or `.diff` read also displays in color inside its activity entry. |
| Drag to select | Drag across text and release to copy. On Wayland and X11 the app serves subsequent paste requests while running. With no desktop clipboard it sends OSC 52; the terminal must allow clipboard writes. The footer shows which path was used. |
| `/sessions` | Pick a session with ↑/↓ and Enter. Delete asks for confirmation: Y erases the selected transcript, Esc cancels. |
| `/new`, `/resume 1` | Start an empty session or resume one by number. |
| `/theme` | Compare background and accent swatches; wider pickers also show their HEX values. ↑/↓ previews, Enter saves and Esc restores the previous theme. |
| `/motion`, `/help`, `/quit` | Toggle animation, see controls, or exit. `/exit`, `exit` and Ctrl+Q also close the arena. Reduced motion skips the closing animation. |

The eight bundled [OpenCode palettes](https://github.com/anomalyco/opencode/tree/2204311ec6e966db8d67988ab3638ad95a811a46/packages/tui/src/theme/assets) are Aura (default), Catppuccin, Dracula, Nord, Gruvbox, Tokyo Night, GitHub Light and Solarized. The selected name is stored in `$XDG_CONFIG_HOME/colosseum/theme` (normally `~/.config/colosseum/theme`). The Braille amphitheatre fades in and rotates on the welcome screen. It fades out when the conversation starts. `--no-motion`, `/motion` or `COLOSSEUM_REDUCED_MOTION=1` freezes the model, makes transitions instant, and uses a static busy indicator.

### Replay without a terminal

```sh
printf '&status Inspecting the project\n&read README.md:1-3\n&end\n' |
  ./build/colosseum --memory --replay - --finish unknown
```

`--replay FILE` accepts one assistant message and prints its status, reply and activity counts. Add `--verbose` to inspect protocol sections and tool output. `--finish` accepts `complete`, `length`, `error`, `filter`, or `unknown`. Exit code 0 means the batch succeeded; 2 indicates a protocol/action rejection or invalid arguments; 1 indicates a host or storage failure. `--root DIR` selects the workspace for both replay and the TUI.

## Core behavior in this milestone

- **Parse before running.** The local profile accepts `&thoughts`, `&status`, `&plan`, `&todo`, `&say`, `&read`, `&ask`, and `&end`. BOM/CRLF normalization, column-zero recognition, escaping, quoted paths, typo detection, and block ordering apply to the whole message. A syntax error executes nothing. `&thoughts` remains in storage and is omitted from the journal view.
- **Gate incomplete input.** A truncated finish drops the last recognized command; `unknown` needs a trailing `&end`. A column-zero `§` cuts the message before that line. A partial `&say` or `&status` is marked incomplete and never becomes the active status. Execution stops after the first failed action and records the remaining commands in `§aborted`.
- **Read the workspace.** `&read` opens files and lists directories relative to a pinned root. It rejects absolute paths, `..`, symlinks, special files, and private paths (`.git`, `.colosseum`, `.env`, `.env.*`). Reads are bounded: 2 MiB per file, up to 300 lines, 2,000 characters per line and 20,000 content characters per result. Directories show the first 100 entries in sorted order.
- **Keep the evidence.** SQLite stores raw messages and projected events separately, in one transaction per turn. A cut stores only the raw prefix. The latest `&plan` and `&todo` replace their previous projections. Chat summarizes the most recent 120 turns and loads full action output on demand; the entire transcript stays on disk. Restarting opens the selected session without re-executing tools.

Workspace state lives in `$XDG_STATE_HOME/colosseum/` (normally `~/.local/state/colosseum/`), keyed by the canonical workspace path. `--memory` makes the whole session disposable.

## Implementation plan

| Milestone | Deliverable | Verification |
| --- | --- | --- |
| **Local workbench — implemented** | Strict local protocol profile (`src/protocol.c`), confined reader (`src/workspace.c`), session journal (`src/session.c`), native OpenTUI host and views (`tui/`). | Grammar cases, truncation at every byte, traversal rejection, transaction rollback, and a real PTY workflow covering resize, paste, resume and terminal restoration. |
| **Workspace changes** | Add the file-read registry and stale checks; then permissions, plan gate, atomic `&write`/`&edit`, and checkpoints (spec §§4.3, 4.8, 6). | A stale or denied edit leaves the file intact; multi-edit failure changes nothing. |
| **Turn lifecycle** | Add incremental provider streams, away-timeout policy, process supervision, timers and waits (spec §§2, 4). | A cancelled process, a late event, and a restarted session reach the expected state. |
| **Context and providers** | Add epochs and mechanical handover before connecting an optional model adapter (spec §§8–9). | Recorded sessions survive compaction; transport-specific finish reasons pass the same gate as local replay. |

The local profile is deliberately smaller than the full v4 grammar. Unsupported v4 actions are reported as unavailable rather than simulated.
