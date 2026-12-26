#pragma once
#include "profile.h"
#include "tools.h"
#include <stdbool.h>

typedef char *(*ColoPackCommandFn)(ToolContext *tc, const ProtocolProfile *prof, const Block *block,
                                   const char **kind, void *userdata);

void colo_packs_register_command(const char *name, ColoPackCommandFn fn, void *userdata);
bool colo_packs_dispatch_command(ToolContext *tc, const ProtocolProfile *prof, const Block *block,
                                 const char **kind, char **out_result);

// Idempotently register all 9 built-in C packs, prompt hooks, tool handlers, and Lua pack loader.
void colo_packs_init(void);

// Individual pack registration entrypoints (called in canonical order by colo_packs_init).
void colo_pack_dialog_register(void);
void colo_pack_fs_register(void);
void colo_pack_exec_register(void);
void colo_pack_web_register(void);
void colo_pack_vision_register(void);
void colo_pack_swarm_register(void);
void colo_pack_skills_register(void);
void colo_pack_mcp_register(void);
void colo_pack_browser_register(void);
