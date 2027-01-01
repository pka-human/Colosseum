# Web UI Mods

Colosseum supports user-owned CSS and ES module mods for the Web UI. Mods live outside the install root so they survive `colo update`, load without Node.js, and are never loaded from untrusted git workspaces.

## Directory Layout

Mods live under the global config directory:

- Linux: `$XDG_CONFIG_HOME/colosseum/web-mods/` (default `~/.config/colosseum/web-mods/`)
- macOS: `~/Library/Application Support/colosseum/web-mods/` (or `$XDG_CONFIG_HOME/colosseum/web-mods/`)
- Windows: `%LOCALAPPDATA%\colosseum\web-mods\` (or `$XDG_CONFIG_HOME/colosseum/web-mods/`)

Each mod is a folder named with a lowercase slug ID (`[a-z0-9][a-z0-9_-]{0,63}`):

```text
web-mods/
  my-mod/
    mod.json
    style.css
    mod.js
```

## `mod.json` Manifest

```json
{
  "id": "my-mod",
  "name": "My Mod",
  "version": "1.0.0",
  "description": "Adds a custom slash command and status badge",
  "author": "you",
  "enabled": true,
  "order": 100,
  "styles": ["style.css"],
  "scripts": ["mod.js"]
}
```

If both `styles` and `scripts` are omitted, Colosseum auto-discovers `style.css` and `mod.js` if present. Symlinks, absolute paths, backslashes, and `..` segments are rejected.

## `window.ColoUI` API (v1)

Scripts are loaded as native ES modules via `/mods/<id>/<file>`. Export `default` (or `init`):

```js
export default function init(ColoUI) {
  const store = ColoUI.storage("my-mod");

  ColoUI.on("sse", ({ type, data }) => {
    if (type === "done") {
      const n = store.get("turns", 0) + 1;
      store.set("turns", n);
    }
  });

  ColoUI.registerSlashCommand({
    name: "/hello",
    hint: "Say hello from my-mod",
    run: (arg) => ColoUI.toast(`Hello ${arg || "world"}!`, "ok"),
  });

  ColoUI.registerTopbarAction({
    id: "my-mod-ping",
    label: "Ping",
    onClick: () => ColoUI.toast(`Turns: ${store.get("turns", 0)}`),
  });
}
```

Available methods:

- `apiVersion`: `1`
- `on(event, fn)` / `off(event, fn)`: events are `ready`, `sse`, `view:change`, `session:change`, `theme:change`, `status:update`, `chat:render`.
- `registerView({ id, title, group?, icon?, render, onShow?, onHide? })`
- `registerInspectorTab({ id, title, render })`
- `registerTopbarAction({ id, label, title?, className?, onClick })` (returns the created `<button>`)
- `registerTopbarWidget({ id, className?, title?, render(el) })` (mounts and returns a `<div>` container inside `#topbar-mod-actions` for multi-control widgets)
- `registerComposerAction({ id, label, title?, onClick })` (returns the created `<button>`)
- `registerSlashCommand({ name, hint, arg?: boolean, run(arg, raw) })`
- `registerToolRenderer(toolName, (ctx) => htmlString)`
- `registerMessageDecorator((container, session) => void)`
- `storage(modId)` → `{ get(key, fallback?), set(key, value), remove(key) }`
- `api(path, opts)`, `toast(msg, kind?)`, `escapeHtml(s)`, `switchView(id)`, `sendMessage(text)`, `getState()`

## Safe Mode

- Add `?nomods=1` (or `?safe=1`) to the Web UI URL to bypass loading mods in that browser tab.
- Start the server with `--no-web-mods` (or `COLOSSEUM_NO_WEB_MODS=1`) to disable `/mods/*` serving globally (returns HTTP `403`).

## CLI & TUI Parity

Every mod action works identically from Web UI (**Web Mods** tab), CLI, and TUI:

```sh
# CLI
colo mod list
colo mod path
colo mod info <id>
colo mod create <id> [name]
colo mod install <folder>
colo mod enable <id>
colo mod disable <id>
colo mod toggle <id>
colo mod remove <id>
```

Inside the TUI: `/mods [list | path | info <id> | create <id> [name] | install <dir> | enable|disable|toggle <id> | remove <id>]`.
