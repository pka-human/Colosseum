# Skills

A **skill** is a markdown note the model can load on demand with `&skill <name>`. Use skills for long instructions that should *not* sit in the prompt all the time (coding conventions, a risk policy, a runbook, a style guide). The model only sees the skill's name and one-line description until it decides to load it, so skills cost nothing while unused.

## Where skills live

| Source | Location | Notes |
| --- | --- | --- |
| **Workspace skill** | `<workspace>/.colosseum/skills/<name>.md` or `<name>/SKILL.md` | Project-local skill. Available when workspace file access (`fs`) is enabled. |
| **Global skill** | `<config>/colosseum/skills/<name>.md` or `<name>/SKILL.md` | Available across **every** workspace and in any agent where `&skill` is enabled (`%LOCALAPPDATA%\colosseum\skills` on Windows, `~/.config/colosseum/skills` on Linux/macOS). |
| **Addon-bundled skill** | Inside a pack or agent: `skills = { ["name"] = "text" }` (Lua) or `[skill.name]` (INI) | Shipped with a custom agent/pack (agent skills only load while that agent is active). |
| **Built-in** | `design-review`, `colosseum-authoring`, `lua-runtime` | Ship with Colosseum. `colosseum-authoring` is always listed/loadable; `lua-runtime` appears whenever `&lua` is enabled. |

**Precedence:** Workspace > Global > Addon > Built-in. A workspace skill overrides a global skill with the same name, and a global skill can override an addon or built-in skill.

The `skills` pack must be enabled (it is by default) — it provides `&skill`, `&skill_save`, `&skill_delete`, `&pack_save`, `&pack_enable`, `&agent_save`, `&mcp_save`, `&mcp_enable`, and `&digest`.

## One unified format everywhere (Claude `SKILL.md` protocol)

Every skill in Colosseum — global, workspace, addon-bundled (Lua or INI), and built-in — uses the **same** Claude / Agent Skills Markdown format with YAML frontmatter (`name:` and `description:`):

```markdown
---
name: frontend-design
description: Create distinctive, production-grade frontend interfaces with high design quality. Use this skill when the user asks to build web components, pages, or applications.
---

# Frontend Design
...full multi-line skill instructions...
```

- `name:` sets the slug used with `&skill <name>` (falls back to the filename or folder name).
- `description:` (single-line, quoted, or multi-line YAML `>` / `|`) becomes the summary shown to the model in `§env` (plain `.md` files without frontmatter are still supported as fallback using their first heading/line).
- When the model calls `&skill frontend-design`, Colosseum strips the YAML header and delivers the full Markdown instructions (plus a note listing bundled companion files when loaded from a `<name>/SKILL.md` folder).
- You can drop `.md` / `SKILL.md` files directly into the **Skills** section of **Studio** in Web UI, create/edit them in-place, or copy the global skills folder path with one click.

## Creating a global or workspace skill (step by step)

1. Drop a `.md` file or Claude skill folder (`frontend-design/SKILL.md`) into:
   - **Global (all workspaces):** `%LOCALAPPDATA%\colosseum\skills\` (Windows) or `~/.config/colosseum/skills/` (Linux/macOS), or upload via **Web UI → Packs Studio → Skills**.
   - **Workspace-only:** `<project>/.colosseum/skills/`.
2. Example `release-checklist.md`:
   ```markdown
   ---
   name: release-checklist
   description: Steps to follow before tagging and publishing a release
   ---

   # Release Checklist

   1. Run the full test suite.
   2. Update CHANGELOG.md.
   3. Bump the version in CMakeLists.txt.
   ```
3. Start `colo` in any project. The model sees the skill in `§env` and loads it on demand:
   ```
   &skill release-checklist
   &end
   ```
   It receives the complete Markdown guide as the tool result.

Ask it directly: *"Use the frontend-design skill to redesign the landing page."*

## Agent self-authoring (skills, packs & agents)

The agent can author and update its own capabilities through `&` commands (in the `skills` pack) without restarting:

| Command | What it does |
| --- | --- |
| `&skill_save <name> [scope=global\|workspace]` | Body: full `SKILL.md` with YAML frontmatter. Saves/updates the skill; it is loadable immediately with `&skill <name>`. |
| `&skill_delete <name> [scope=global\|workspace]` | Deletes an installed global/workspace skill. |
| `&pack_save <name> [scope=global\|workspace] [format=ini\|lua] [enable=true\|false]` | Body: complete non-agent pack manifest. Validates in a scratch profile and installs it (returns runtime delta note without mutating the active epoch prefix). |
| `&pack_enable <name> [off]` | Enables or disables an installed custom pack **live** in the current agent profile. Built-in packs and agents are rejected. |
| `&agent_save <name> [scope=global\|workspace] [format=ini\|lua]` | Body: complete agent manifest (`agent = true`). Validates and saves **only** — never activates it. |
| `&mcp_save <name> [scope=global\|workspace] [enable=true\|false]` | Body: JSON for one MCP server (`command`/`args`/`env` or `url`/`headers`) or standard `mcpServers` JSON. Validates, writes `mcp.json`, reloads, and optionally enables it live. |
| `&mcp_enable <name> [off]` | Enable or disable an installed MCP server live. |

**Rules:**
- Skills saved by the agent default to `scope=global` (available in every workspace and any agent where `&skill` is enabled). `scope=workspace` writes to `<workspace>/.colosseum/skills/`.
- Packs saved by the agent can be activated live with `enable=true` or `&pack_enable <name>`; their custom commands take effect cleanly on the next epoch.
- Custom agents are **never** activated live by the agent itself. Activation is always a separate, explicit user action via `/agent <name>`, `colo --agent <name>`, or WebUI → Studio → Agents. `&pack_enable` refuses agent manifests.
- MCP servers can be installed from the agent with `&mcp_save` (research the exact package/command/URL first with `&web`/`&fetch`) and enabled/disabled live with `&mcp_enable`. Global `mcp.json` lives in the Colosseum config directory (`~/.config/colosseum/` on Linux/macOS, `%LOCALAPPDATA%\colosseum\` on Windows); workspace MCP config lives in `<workspace>/.colosseum/mcp.json`.
- The built-in **`colosseum-authoring`** skill is the detailed authoring guide (SKILL.md format, INI/Lua pack schemas, agent manifests, turn-control keys, MCP server JSON, validation, scope, OS config paths, and safety rules). It is always listed and loadable with `&skill colosseum-authoring`, and the system prompt directs the agent to load it before writing skills, packs, agents, or MCP servers.

## Addon-bundled skills (same Claude format)

Packs and Agents bundle skills using the **exact same** multi-line Claude `SKILL.md` format — no duplicate `summary` fields needed!

Lua (list of multi-line `[[ ... ]]` skills, or `{ file = "skills/frontend-design/SKILL.md" }`):
```lua
return {
  name = "trader",
  agent = true,
  skills = {
    [[
---
name: risk-management
description: Position sizing, stop-loss, and drawdown limits
---

# Risk Management

1. Never risk more than 1% of account equity per trade.
2. Every order must define an explicit stop-loss before entry.
3. Do not average down into a losing position.
]],
  },
}
```

INI (multi-line `body = |` or `file = ./refund-policy/SKILL.md`):
```ini
[pack]
name = support-kit

[skill.refund-policy]
body = |
  ---
  name: refund-policy
  description: Refund rules and escalation guide for support answers
  ---

  # Refund Policy

  1. Refunds are possible within 30 days of purchase.
  2. Always ask for the order number and verify eligibility first.
  3. Escalate chargeback or fraud cases to billing ops.
```
(`file = ./policy.md` or an absolute path also works and reads `name:` / `description:` directly from the file's YAML frontmatter; legacy keyed Lua tables and separate `summary =` keys remain supported for backward compatibility.)

## Tips

- Put large, thorough, multi-line guides, rubrics, and design systems (like `frontend-design/SKILL.md`) into skills — that is the entire reason skills live in separate files and load on demand via `&skill <name>`: they cost zero tokens until the model actually needs them, keeping the base system prompt lean.
- In your agent's `system_prompt`, tell the model *when* to load a skill ("Before opening any position, load `risk-management`").
- Loaded skills are remembered by the harness so the model is not re-sent unchanged skills needlessly.
