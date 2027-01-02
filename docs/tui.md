# Terminal UI & Controls

`colo` runs on a native C23 [OpenTUI v0.9.9](https://github.com/anomalyco/opentui) interface designed to work **100% from the keyboard** as well as with full mouse support.

---

## Slash Commands

Type `/` or press `Ctrl+P` to open the live command palette (`↑`/`↓` to pick, `Tab` to complete, `Enter` to run, `Esc` to cancel).

### Providers & Models

| Command | Description |
| --- | --- |
| `/providers [name]` | Open the provider manager (`Enter` use, `A` add, `E` edit, `M` models, `D`/`Del` delete) or switch directly by name. Alias: `/provider`. |
| `/connect [url\|openai\|anthropic\|google] [key] [model]` | Add an OpenAI-compatible, Anthropic Messages API, or Google Gemini API provider (`Alt+1..3` / `Ctrl+1..3` presets: OpenAI, Anthropic, Google). |
| `/model [role] [id\|inherit]` | Open the model picker with clickable/`Alt+1..5` **role tabs** (`1:Main`, `2:Explore`, `3:Work`, `4:Review`, `5:Title`). Alias: `/models`. |
| `/effort [off\|low\|medium\|high]` | Set reasoning effort / thinking depth. |

### Conversation & Workspace

| Command | Description |
| --- | --- |
| `/undo [force]` | Roll back the last turn, restore or remove files touched by that turn (copy-on-write snapshots under the Colosseum state directory), and return the prompt to the composer. `force` keeps a pinned Gladius frontier session and sends a §undo notice. |
| `/redo` | Redo the most recently undone turn: restore its conversation turns and workspace files. |
| `/compact [new\|fast]` | Compact into a fresh KV-cache epoch. `new` forces a separate stateless summary; `fast` skips all model calls and builds the new epoch programmatically (recommended for Gladius overflow recovery). |
| `/reasoning [on\|off]` | Show or hide model reasoning & `&memo` blocks in chat (`reasoning:on/hidden` in the top bar). |
| `/memo [on\|off]` | Enable or disable protocol `&memo` checkpoint (always forced ON for Gladius). |
| `/copy` | Copy the latest assistant reply to the desktop clipboard (Wayland/X11 native service with OSC 52 fallback). |
| `/export [path]` | Export the current session transcript to Markdown (default: `.colosseum/sketchpad/session-NNN.md`). |
| `/rename <title>` | Set a custom title for the current session (overrides auto-titling). |
| `/status` | Display active provider, model, effort, reasoning/`&memo` state, epoch, token counts, and KV-cache hit rate. |
| `/stats` | Open the compact Stats table (model/runtime, context & auto-compact threshold, token totals, cache hit rate, Gladius session details). |
| `/read <path>[:from-to]` | Inspect a file or directory directly from the composer. |
| `/todo` | Open the current task checklist overlay. |
| `/activity` | Expand or collapse the latest activity status trace. |
| `/diff` | Inspect workspace Git changes (excludes `.env*` and `.colosseum/**`). |

### Sessions & Appearance

| Command | Description |
| --- | --- |
| `/sessions` | Browse, resume (`Enter`), or delete (`D`/`Del`) persistent SQLite sessions for the current workspace. |
| `/agent [name]` | Open the Agents tab in Studio (`/agents`) or switch directly to `coding`, `chat`, `custom`, or an installed [agent](customization.md). |
| `/mods` | Manage [Web UI mods](web-mods.md). Use `/mods install <folder\|mod.json-url>` to install from disk or a trusted HTTP(S) URL. |
| `/resume <n>` | Open session `#n` directly. |
| `/new`, `/clear` | Start an empty session. |
| `/reset confirm` | Full reset: wipe every workspace session and delete all Colosseum SQLite session files. Requires the literal `confirm` argument. |
| `/theme` | Live-preview (keyboard `↑`/`↓` or mouse hover) and save one of 8 bundled themes: Aura, Catppuccin, Dracula, Nord, Gruvbox, Tokyo Night, GitHub Light, Solarized. |
| `/motion` | Toggle UI animations (also controllable via `--no-motion` or `COLOSSEUM_REDUCED_MOTION=1`). |
| `/help` | Show keybindings and shortcuts overlay. |
| `/quit`, `/exit` | Exit `colo` cleanly. |

---

## Keyboard Reference (No Mouse Required)

All `Ctrl+...` and modal letter shortcuts work identically in both English and Russian (`ЙЦУКЕН`) keyboard layouts.

### Composer & Editing

| Key | Action |
| --- | --- |
| `Enter` | Send message (or queue it if a turn is running; closes an active notice if input is empty). |
| `Shift+Enter` / `Ctrl+J` | Insert newline. |
| `Ctrl+V` | Paste from desktop clipboard without `Shift` (large pastes collapse into yellow `[Pasted ~N lines]` chips; pasting the same block twice expands it inline). |
| `Ctrl+Backspace` / `Ctrl+W` / `Alt+Backspace` | Delete word backward (atomically removes `[Pasted ...]` chips). Works with both Kitty CSI u and legacy `0x08` terminals. |
| `Ctrl+Delete` / `Alt+D` | Delete word forward. |
| `Ctrl+←` / `Ctrl+→` or `Alt+B` / `Alt+F` | Jump by word. |
| `Home` / `Ctrl+A`, `End` / `Ctrl+E` | Start / end of current line. |
| `Ctrl+Home` / `Ctrl+End` | Start / end of full composer buffer. |
| `Ctrl+K` / `Ctrl+U` | Kill to end of line / kill to start of line. |
| `Ctrl+C` | Clear current input (or clear queued messages if input is empty; cancels active turn if queue is empty). **Never exits the app.** |
| `@` | Workspace file autocomplete (`↑`/`↓`, `Tab`/`Enter` to insert, `Esc` to dismiss). |
| `/` or `Ctrl+P` | Open command palette. |
| `↑` / `↓` | Walk prompt history (or pop the latest queued message back into the composer when input is empty). |

### Chat Navigation & Turn Control

| Key | Action |
| --- | --- |
| `PageUp` / `PageDown` | Scroll chat by page. |
| `Alt+↑` / `Alt+↓` (or `Ctrl+↑`) | Scroll chat smoothly by 3 lines. |
| `Home` (on empty input) | Jump to top of conversation. |
| `End` / `↓` / `Ctrl+↓` (on empty input) | Jump back to bottom of conversation (clears `↓ Bottom` / `↓ New output` lock). |
| `Esc` | Dismiss notice → close command palette → dismiss `@file` popup → arm turn cancellation. |
| `Esc` twice (within 5 s) | Cancel the currently running turn. |
| `Ctrl+Q` | Quit `colo`. |

### Modals & Interactive Prompts

| Context | Keys |
| --- | --- |
| `/connect` | `Tab` / `↓` next field · `Shift+Tab` / `↑` previous field · `Alt+1..3` / `Ctrl+1..3` presets (OpenAI, Anthropic, Google) · `Ctrl+V` paste · `Ctrl+C` clear field · `Enter` save · `Esc` cancel. |
| `/providers` | `↑`/`↓` or `j`/`k` navigate · `Home`/`End` jump · `Enter` select · `A`/`+` add · `E` edit · `M` models · `D`/`Del` delete · `Esc` close. |
| `/model` | `Alt+1..5` (or `←`/`→` on empty filter) switch role tab (`Main`/`Explore`/`Work`/`Review`/`Title`) · Type to filter or enter custom ID · `↑`/`↓` select · `PageUp`/`PageDown` page · `Tab` switch provider · `Ctrl+C` clear filter · `Enter` confirm. |
| `/sessions`, `/theme`, `/effort` | `↑`/`↓` or `j`/`k` navigate · `Home`/`End` jump · `D`/`Del` delete session · `Enter` confirm · `Esc` cancel. |
| `/todo`, `/diff` | `↑`/`↓` or `j`/`k` scroll · `PageUp`/`PageDown` page · `Home`/`End` jump · `Esc` close. |
| Delete confirmation | `Y` or `Enter` confirm · `N` or `Esc` cancel. |
| `&ask` dock | `1`–`6` pick option · `↑`/`↓` move · `Space` toggle multi-select · type or `Ctrl+V` for custom answer · `Enter` submit · `Esc` dismiss. |

---

## Visual Inspection & Mouse Features

- **Scroll preservation:** Reading earlier messages while the model streams or commits steps keeps your exact viewport pinned; a floating **`↓ Bottom`** (or **`↓ New output`**) button appears at the bottom-right.
- **Expandable traces & numbered `&write`:** Click any status row (even mid-turn) to expand its commands. Clicking `&write` / `&append` reveals syntax-highlighted code with muted line numbers (` 1 │ ...`) excluded from drag-to-copy selection.
- **Inline `&look` image previews:** Clicking `&look` inside an expanded status decodes and renders a compact thumbnail natively via OpenTUI (`OT_IMAGE_PROTOCOL_AUTO`: Kitty Graphics, Sixel, or truecolor Unicode half-blocks). Thumbnails are downscaled immediately (`≤480×300`) and evicted from memory on the very frame they are collapsed, scrolled offscreen, or covered by a modal.
- **Expandable reasoning blocks:** Long `Reasoning` / `Memo` blocks render with UTF-8-safe previews and expand/collapse on click.
- **Content-only selection:** Dragging, double-clicking (word), or triple-clicking (line) only selects actual message/code content — never UI chrome, line numbers, or clickable headers — and copies automatically.
