# Web UI Mods

Colosseum supports user-owned CSS and ES module mods for the Web UI. Mods live outside the install root so they survive `colo update`, load without Node.js, and are never loaded from untrusted git workspaces.

## Install a mod

In **Web Mods → Install from URL**, paste a direct HTTP(S) link to a `mod.json` file. On GitHub, use the **Raw** link. You can also use the CLI or TUI:

```sh
colo mod install https://example.org/my-mod/mod.json
colo mod install ./my-mod
```

```text
/mods install https://example.org/my-mod/mod.json
```

Install only mods you trust. Enabled JavaScript runs with access to the Web UI and its API. Installing an existing ID replaces the entire mod directory, including local edits. Reload the browser page to apply changes.

For a URL, the manifest must provide a valid `id`. Colosseum downloads the files listed in `styles` and `scripts` relative to the final manifest URL after redirects. List any additional files (imported modules, images, fonts) in `assets`; these are saved without being loaded as entry points. If both entry lists are omitted, the installer tries `style.css` and `mod.js` and skips a missing default (HTTP 404). Local installs copy the folder, including supporting files.

Remote limits: 64 files plus the manifest, 2 MiB per file, 8 MiB total, 20 seconds per request and 60 seconds overall. A failed download leaves the installed version in place. Use HTTPS and pin the URL to a reviewed revision when possible.

The full `colo` server accepts `POST /api/web-mods` with `{"install_path":"https://example.org/my-mod/mod.json"}` or a directory on the server. The standalone `colo-server` has no Web Mods support.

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
  "enabled": true,
  "order": 100,
  "styles": ["style.css"],
  "scripts": ["mod.js"],
  "assets": []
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

## CLI & TUI commands

```sh
# CLI
colo mod list
colo mod path
colo mod info <id>
colo mod create <id> [name]
colo mod install <folder|mod.json-url>
colo mod enable <id>
colo mod disable <id>
colo mod toggle <id>
colo mod remove <id>
```

Inside the TUI: `/mods [list | path | info <id> | create <id> [name] | install <folder|mod.json-url> | enable|disable|toggle <id> | remove <id>]`.
