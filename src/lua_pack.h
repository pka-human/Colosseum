#pragma once
#include "profile.h"
#include "tools.h"
#include <glib.h>
#include <stdbool.h>
#include <stddef.h>

// Load a LuaJIT pack addon file (*.lua returning a manifest table {name, description, instructions, enabled, commands}).
bool lua_pack_load_file(ProtocolProfile *p, const char *path, char *err, size_t err_size);

// Validate an untrusted LuaJIT pack/agent draft file in a restricted sandbox (2s timeout, no os/io/ffi/debug/exec/net/write).
bool lua_pack_validate_file(ProtocolProfile *p, const char *path, char *err, size_t err_size);

// Update the enabled flag persisted inside a .lua pack file (or sidecar/inline comment toggle) —
// falls back gracefully if the Lua file computes enabled dynamically.
bool lua_pack_set_file_enabled(const char *path, bool enabled);

// Execute a CMD_HANDLER_LUA command via LuaJIT.
// handler_target can be:
//   "file:<abs_pack.lua>#<cmd_name>" (invokes commands[cmd_name].run(ctx) from a .lua pack addon)
//   "script:<path.lua>"              (loads external script returning function(ctx) or running with global ctx)
//   "<inline lua code>"              (evaluates inline LuaJIT chunk with global `ctx` and `colo`)
// Sets *kind to "out" or "err" and returns a g_malloc'd result string (already sigil-escaped).
char *lua_pack_execute(ToolContext *tc, const CommandSpec *spec, const char *root_path,
                       const char *argument, const char *body, volatile gint *cancel_flag,
                       const char **kind);

// Run an addon's optional `watch(ctx)` function (zero LLM tokens).
// Returns a newly allocated trigger message string if an alert fired, or NULL to stay asleep.
char *lua_pack_run_watcher(const char *pack_path, const char *pack_name, const char *root_path,
                           volatile gint *cancel_flag);

// Execute the built-in `&lua [file=<path.lua>] [timeout=<sec>] [cwd=<dir>] [n=<lines>]` runtime tool.
// Captures print(), disables ffi, sandboxes os.exit(), enforces workspace policy /undo/owns/read_only,
// and honors cancel_flag + should_yield. Sets *kind to "out" or "err".
char *lua_run_tool(ToolContext *tc, const char *argument, const char *body, const char **kind);

// Register Lua pack loader/toggle hooks with colo-core profile.c.
void lua_pack_register_loader(void);
