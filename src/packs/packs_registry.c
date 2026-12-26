#include "packs.h"
#include "lua_pack.h"

typedef struct {
    ColoPackCommandFn fn;
    void *userdata;
} PackCommandEntry;

static GMutex g_cmd_lock;
static GHashTable *g_pack_commands = NULL; // char* name -> PackCommandEntry*

void colo_packs_register_command(const char *name, ColoPackCommandFn fn, void *userdata) {
    if (!name || !*name || !fn) {
        return;
    }
    g_mutex_lock(&g_cmd_lock);
    if (!g_pack_commands) {
        g_pack_commands = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    }
    PackCommandEntry *e = g_new0(PackCommandEntry, 1);
    e->fn = fn;
    e->userdata = userdata;
    g_hash_table_replace(g_pack_commands, g_strdup(name), e);
    g_mutex_unlock(&g_cmd_lock);
}

bool colo_packs_dispatch_command(ToolContext *tc, const ProtocolProfile *prof, const Block *block,
                                 const char **kind, char **out_result) {
    if (out_result) {
        *out_result = NULL;
    }
    if (!tc || !block || !block->name) {
        return false;
    }
    ColoPackCommandFn fn = NULL;
    void *ud = NULL;
    g_mutex_lock(&g_cmd_lock);
    if (g_pack_commands) {
        const PackCommandEntry *e = g_hash_table_lookup(g_pack_commands, block->name);
        if (e) {
            fn = e->fn;
            ud = e->userdata;
        }
    }
    g_mutex_unlock(&g_cmd_lock);
    if (!fn) {
        return false;
    }
    char *res = fn(tc, prof, block, kind, ud);
    if (out_result) {
        *out_result = res;
    } else {
        g_free(res);
    }
    return true;
}

void colo_packs_init(void) {
    static gsize inited = 0;
    if (g_once_init_enter(&inited)) {
        // Canonical registration order matching legacy builtin_packs[].
        colo_pack_dialog_register();
        colo_pack_fs_register();
        colo_pack_exec_register();
        colo_pack_web_register();
        colo_pack_vision_register();
        colo_pack_swarm_register();
        colo_pack_skills_register();
        colo_pack_mcp_register();
        colo_pack_browser_register();
        lua_pack_register_loader();
        g_once_init_leave(&inited, 1);
    }
}
