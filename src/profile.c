#include "profile.h"
#include <errno.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    char *name;
    char *description;
    unsigned bit;
} RegisteredPack;

typedef struct {
    char *name;
    char *signature;
    char *description;
    char *pack_name;
    CmdGroup group;
    unsigned pack;
    bool takes_header;
    bool takes_body;
    CmdTurnRole turn_role;
    unsigned effect_flags;
    bool ends_turn_on_ok;
    bool singleton;
    bool raw_body;
    bool allow_order_flex;
    bool hoist_before_action;
    bool partial_preview;
    CmdValidateFn validate_fn;
} RegisteredCmd;

typedef struct {
    char *pack_name;
    PackPromptHookFn fn;
    void *userdata;
} RegisteredPromptHook;

static GMutex g_registry_lock;
static GPtrArray *g_builtin_packs = NULL; // RegisteredPack*
static GPtrArray *g_builtin_cmds = NULL;  // RegisteredCmd*
static GPtrArray *g_prompt_hooks = NULL;  // RegisteredPromptHook*
static ProfileLuaLoadFn g_lua_load_fn = NULL;
static ProfileLuaSetEnabledFn g_lua_set_enabled_fn = NULL;
static ProfileLuaPackPromptFn g_lua_pack_prompt_fn = NULL;
static ProfileLuaBuildPromptFn g_lua_build_prompt_fn = NULL;

static void registered_pack_free(gpointer data) {
    RegisteredPack *pk = data;
    if (!pk) {
        return;
    }
    g_free(pk->name);
    g_free(pk->description);
    g_free(pk);
}

static void registered_cmd_free(gpointer data) {
    RegisteredCmd *c = data;
    if (!c) {
        return;
    }
    g_free(c->name);
    g_free(c->signature);
    g_free(c->description);
    g_free(c->pack_name);
    g_free(c);
}

static void registered_prompt_hook_free(gpointer data) {
    RegisteredPromptHook *h = data;
    if (!h) {
        return;
    }
    g_free(h->pack_name);
    g_free(h);
}

static void ensure_registry_locked(void) {
    if (!g_builtin_packs) {
        g_builtin_packs = g_ptr_array_new_with_free_func(registered_pack_free);
    }
    if (!g_builtin_cmds) {
        g_builtin_cmds = g_ptr_array_new_with_free_func(registered_cmd_free);
    }
    if (!g_prompt_hooks) {
        g_prompt_hooks = g_ptr_array_new_with_free_func(registered_prompt_hook_free);
    }
}

void profile_register_builtin_pack(const ColoBuiltinPackDef *pack,
                                   const ColoBuiltinCmdDef *cmds, size_t cmd_count) {
    if (!pack || !pack->name || !*pack->name) {
        return;
    }
    g_mutex_lock(&g_registry_lock);
    ensure_registry_locked();
    for (guint i = 0; i < g_builtin_packs->len; i++) {
        const RegisteredPack *ex = g_builtin_packs->pdata[i];
        if (g_ascii_strcasecmp(ex->name, pack->name) == 0) {
            g_mutex_unlock(&g_registry_lock);
            return;
        }
    }
    RegisteredPack *rp = g_new0(RegisteredPack, 1);
    rp->name = g_strdup(pack->name);
    rp->description = g_strdup(pack->description ? pack->description : "");
    rp->bit = pack->bit;
    g_ptr_array_add(g_builtin_packs, rp);
    for (size_t i = 0; i < cmd_count; i++) {
        const ColoBuiltinCmdDef *src = &cmds[i];
        if (!src->name || !*src->name) {
            continue;
        }
        RegisteredCmd *rc = g_new0(RegisteredCmd, 1);
        rc->name = g_strdup(src->name);
        rc->signature = g_strdup(src->signature ? src->signature : "");
        rc->description = g_strdup(src->description ? src->description : "");
        rc->pack_name = g_strdup(src->pack_name ? src->pack_name : pack->name);
        rc->group = src->group;
        rc->pack = src->pack;
        rc->takes_header = src->takes_header;
        rc->takes_body = src->takes_body;
        rc->turn_role = src->turn_role;
        rc->effect_flags = src->effect_flags;
        rc->ends_turn_on_ok = src->ends_turn_on_ok;
        rc->singleton = src->singleton;
        rc->raw_body = src->raw_body;
        rc->allow_order_flex = src->allow_order_flex;
        rc->hoist_before_action = src->hoist_before_action;
        rc->partial_preview = src->partial_preview;
        rc->validate_fn = src->validate_fn;
        g_ptr_array_add(g_builtin_cmds, rc);
    }
    g_mutex_unlock(&g_registry_lock);
}

void profile_register_lua_loader(ProfileLuaLoadFn load_fn, ProfileLuaSetEnabledFn set_enabled_fn) {
    g_mutex_lock(&g_registry_lock);
    g_lua_load_fn = load_fn;
    g_lua_set_enabled_fn = set_enabled_fn;
    g_mutex_unlock(&g_registry_lock);
}

void profile_register_lua_prompt_hooks(ProfileLuaPackPromptFn pack_prompt_fn,
                                       ProfileLuaBuildPromptFn build_prompt_fn) {
    g_mutex_lock(&g_registry_lock);
    g_lua_pack_prompt_fn = pack_prompt_fn;
    g_lua_build_prompt_fn = build_prompt_fn;
    g_mutex_unlock(&g_registry_lock);
}

char *profile_eval_lua_pack_prompt(const ProtocolProfile *p, const PackInfo *pk,
                                   LuaPackPromptField field) {
    g_mutex_lock(&g_registry_lock);
    ProfileLuaPackPromptFn fn = g_lua_pack_prompt_fn;
    g_mutex_unlock(&g_registry_lock);
    if (!fn || !p || !pk) {
        return NULL;
    }
    return fn(p, pk, field);
}

char *profile_eval_lua_build_prompt(const ProtocolProfile *p, const PackInfo *agent_pk,
                                    const PromptParts *parts) {
    g_mutex_lock(&g_registry_lock);
    ProfileLuaBuildPromptFn fn = g_lua_build_prompt_fn;
    g_mutex_unlock(&g_registry_lock);
    if (!fn || !p || !agent_pk || !parts) {
        return NULL;
    }
    return fn(p, agent_pk, parts);
}

void profile_register_pack_prompt_hook(const char *pack_name, PackPromptHookFn fn, void *userdata) {
    if (!pack_name || !*pack_name || !fn) {
        return;
    }
    g_mutex_lock(&g_registry_lock);
    ensure_registry_locked();
    for (guint i = 0; i < g_prompt_hooks->len; i++) {
        RegisteredPromptHook *ex = g_prompt_hooks->pdata[i];
        if (g_ascii_strcasecmp(ex->pack_name, pack_name) == 0 && ex->fn == fn) {
            ex->userdata = userdata;
            g_mutex_unlock(&g_registry_lock);
            return;
        }
    }
    RegisteredPromptHook *h = g_new0(RegisteredPromptHook, 1);
    h->pack_name = g_strdup(pack_name);
    h->fn = fn;
    h->userdata = userdata;
    g_ptr_array_add(g_prompt_hooks, h);
    g_mutex_unlock(&g_registry_lock);
}

bool profile_collect_pack_prompt_hooks(const ProtocolProfile *p, PromptHookSlot slot, GString *out,
                                       GHashTable *by_pack_out) {
    if (!p || !out) {
        return false;
    }
    g_mutex_lock(&g_registry_lock);
    if (!g_prompt_hooks || g_prompt_hooks->len == 0) {
        g_mutex_unlock(&g_registry_lock);
        return false;
    }
    typedef struct {
        char *pack_name;
        PackPromptHookFn fn;
        void *userdata;
    } HookSnap;
    g_autoptr(GArray) snapshot = g_array_new(FALSE, FALSE, sizeof(HookSnap));
    for (guint i = 0; i < g_prompt_hooks->len; i++) {
        const RegisteredPromptHook *h = g_prompt_hooks->pdata[i];
        HookSnap s = {.pack_name = g_strdup(h->pack_name), .fn = h->fn, .userdata = h->userdata};
        g_array_append_val(snapshot, s);
    }
    g_mutex_unlock(&g_registry_lock);

    bool added = false;
    for (guint i = 0; i < snapshot->len; i++) {
        const HookSnap *h = &g_array_index(snapshot, HookSnap, i);
        const PackInfo *pk = profile_find_pack(p, h->pack_name);
        if (!pk || !pk->enabled) {
            continue;
        }
        g_autofree char *chunk = h->fn(p, slot, h->userdata);
        if (chunk && *chunk) {
            g_string_append(out, chunk);
            if (by_pack_out) {
                const char *existing = g_hash_table_lookup(by_pack_out, h->pack_name);
                if (existing) {
                    char *merged = g_strconcat(existing, chunk, NULL);
                    g_hash_table_replace(by_pack_out, g_strdup(h->pack_name), merged);
                } else {
                    g_hash_table_replace(by_pack_out, g_strdup(h->pack_name), g_strdup(chunk));
                }
            }
            added = true;
        }
    }
    for (guint i = 0; i < snapshot->len; i++) {
        g_free(g_array_index(snapshot, HookSnap, i).pack_name);
    }
    return added;
}

bool profile_append_pack_prompt_hooks(const ProtocolProfile *p, PromptHookSlot slot, GString *out) {
    return profile_collect_pack_prompt_hooks(p, slot, out, NULL);
}

static void addon_skill_free(gpointer data) {
    AddonSkill *sk = data;
    if (!sk) {
        return;
    }
    g_free(sk->name);
    g_free(sk->summary);
    g_free(sk->body);
    g_free(sk->pack_name);
    g_free(sk);
}

static void pack_info_free(gpointer data) {
    PackInfo *pk = data;
    if (!pk) {
        return;
    }
    g_free(pk->name);
    g_free(pk->description);
    g_free(pk->instructions);
    g_free(pk->source_path);
    g_free(pk->agent_name);
    g_free(pk->role_description);
    g_free(pk->system_prompt);
    g_free(pk->preset_packs);
    g_free(pk->force_enable_packs);
    g_free(pk->force_disable_packs);
    g_free(pk->preset_enable);
    g_free(pk->preset_disable);
    g_free(pk->wake_prompt);
    g_free(pk->prompt_style);
    g_free(pk->prompt_section);
    g_free(pk->prompt_examples);
    g_free(pk);
}

static void cmd_free(gpointer data) {
    CommandSpec *c = data;
    if (!c) {
        return;
    }
    g_free(c->name);
    g_free(c->signature);
    g_free(c->description);
    g_free(c->pack_name);
    g_free(c->handler_target);
    g_free(c);
}

static CommandSpec *find_mut(ProtocolProfile *p, const char *name) {
    if (!p || !name) {
        return NULL;
    }
    for (guint i = 0; i < p->commands->len; i++) {
        CommandSpec *c = p->commands->pdata[i];
        if (g_str_equal(c->name, name)) {
            return c;
        }
    }
    return NULL;
}

bool profile_valid_slug(const char *name) {
    if (!name || !*name || strlen(name) > 48) {
        return false;
    }
    if (!g_ascii_isalnum(name[0])) {
        return false;
    }
    for (const char *p = name; *p; p++) {
        if (!g_ascii_isalnum(*p) && *p != '_' && *p != '-') {
            return false;
        }
    }
    return true;
}

const char *profile_handler_name(CustomCommandHandler kind) {
    switch (kind) {
    case CMD_HANDLER_EXEC:
        return "exec";
    case CMD_HANDLER_WEBHOOK:
        return "webhook";
    case CMD_HANDLER_EXTERNAL:
        return "external";
    case CMD_HANDLER_LUA:
        return "lua";
    case CMD_HANDLER_EVENT:
        return "event";
    default:
        return "builtin";
    }
}

PackInfo *profile_find_pack(const ProtocolProfile *p, const char *pack_name) {
    if (!p || !p->packs || !pack_name || !*pack_name) {
        return NULL;
    }
    for (guint i = 0; i < p->packs->len; i++) {
        PackInfo *pk = p->packs->pdata[i];
        if (g_ascii_strcasecmp(pk->name, pack_name) == 0) {
            return pk;
        }
    }
    return NULL;
}

static void refresh_builtin_pack_states(ProtocolProfile *p) {
    if (!p || !p->packs) {
        return;
    }
    for (guint i = 0; i < p->packs->len; i++) {
        PackInfo *pk = p->packs->pdata[i];
        if (!pk->builtin) {
            continue;
        }
        bool any = false;
        for (guint j = 0; j < p->commands->len; j++) {
            const CommandSpec *c = p->commands->pdata[j];
            if (!c->custom && (c->pack & pk->builtin_bit)) {
                // `&end` is always enabled; core counts as enabled if any other core block is on.
                if (pk->builtin_bit == PACK_CORE && g_str_equal(c->name, "end")) {
                    continue;
                }
                if (c->enabled) {
                    any = true;
                    break;
                }
            }
        }
        pk->enabled = any;
    }
}

static ProtocolProfile *alloc_base(const char *name, const char *role) {
    ProtocolProfile *p = g_new0(ProtocolProfile, 1);
    p->active_agent = g_strdup("coding");
    p->agent_name = g_strdup(name && *name ? name : "Colosseum");
    p->role_description = g_strdup(role && *role ? role : "a coding agent harness");
    p->custom_system_prompt = g_strdup("");
    p->replace_system_prompt = false;
    p->commands = g_ptr_array_new_with_free_func(cmd_free);
    p->packs = g_ptr_array_new_with_free_func(pack_info_free);
    p->addon_skills = g_ptr_array_new_with_free_func(addon_skill_free);
    g_mutex_lock(&g_registry_lock);
    ensure_registry_locked();
    for (guint i = 0; i < g_builtin_packs->len; i++) {
        const RegisteredPack *bp = g_builtin_packs->pdata[i];
        PackInfo *pk = g_new0(PackInfo, 1);
        pk->name = g_strdup(bp->name);
        pk->description = g_strdup(bp->description);
        pk->builtin = true;
        pk->builtin_bit = bp->bit;
        pk->enabled = false;
        g_ptr_array_add(p->packs, pk);
    }
    bool has_end = false;
    for (guint i = 0; i < g_builtin_cmds->len; i++) {
        const RegisteredCmd *bc = g_builtin_cmds->pdata[i];
        CommandSpec *c = g_new0(CommandSpec, 1);
        c->name = g_strdup(bc->name);
        c->signature = g_strdup(bc->signature);
        c->description = g_strdup(bc->description);
        c->pack_name = g_strdup(bc->pack_name);
        c->group = bc->group;
        c->pack = bc->pack;
        c->takes_header = bc->takes_header;
        c->takes_body = bc->takes_body;
        c->enabled = false;
        c->handler_kind = CMD_HANDLER_NONE;
        c->timeout_sec = 30;
        c->turn_role = bc->turn_role;
        c->effect_flags = bc->effect_flags;
        c->ends_turn_on_ok = bc->ends_turn_on_ok;
        c->singleton = bc->singleton;
        c->raw_body = bc->raw_body;
        c->allow_order_flex = bc->allow_order_flex;
        c->hoist_before_action = bc->hoist_before_action;
        c->partial_preview = bc->partial_preview;
        c->validate_fn = bc->validate_fn;
        if (g_str_equal(c->name, "end")) {
            has_end = true;
        }
        g_ptr_array_add(p->commands, c);
    }
    g_mutex_unlock(&g_registry_lock);
    if (!has_end) {
        CommandSpec *endc = g_new0(CommandSpec, 1);
        endc->name = g_strdup("end");
        endc->signature = g_strdup("&end");
        endc->description =
            g_strdup("Mandatory last line of every message. No body. Stop immediately after it.");
        endc->pack_name = g_strdup("core");
        endc->group = CMD_GROUP_END;
        endc->pack = PACK_CORE;
        endc->takes_header = false;
        endc->takes_body = false;
        endc->enabled = true;
        endc->handler_kind = CMD_HANDLER_NONE;
        endc->timeout_sec = 30;
        endc->turn_role = CMD_ROLE_END;
        endc->singleton = true;
        g_ptr_array_add(p->commands, endc);
    }
    return p;
}

static void sync_flags(ProtocolProfile *p) {
    CommandSpec *c;
    if ((c = find_mut(p, "memo"))) {
        c->enabled = p->memo != MEMO_OFF;
    }
    if ((c = find_mut(p, "status"))) {
        c->enabled = p->enable_status;
    }
    if ((c = find_mut(p, "say"))) {
        c->enabled = p->enable_say;
    }
    if (!p->enable_say) {
        p->require_final_say = false;
    }
    if ((c = find_mut(p, "final"))) {
        c->enabled = p->enable_say && p->require_final_say;
    }
    if ((c = find_mut(p, "todo"))) {
        c->enabled = p->enable_todo;
    }
    if ((c = find_mut(p, "ask"))) {
        c->enabled = p->enable_ask;
    }
    if ((c = find_mut(p, "look"))) {
        if (p->vision == VISION_NONE) {
            c->enabled = false;
        } else if (p->vision == VISION_PROXY) {
            c->takes_body = true;
            g_free(c->description);
            c->description =
                g_strdup("Body: what to check or compare (up to 4 images, via vision proxy).");
        } else {
            c->takes_body = false;
            g_free(c->description);
            c->description =
                g_strdup("Inspect up to 4 images directly (one-line command, no body).");
        }
    }
    if ((c = find_mut(p, "end"))) {
        c->enabled = true;
    }
    refresh_builtin_pack_states(p);
}

ProtocolProfile *profile_new_default(void) {
    ProtocolProfile *p = alloc_base("Colosseum", "a coding agent harness");
    p->memo = MEMO_REQUIRED;
    p->enable_status = true;
    p->enable_say = true;
    p->require_final_say = true;
    p->enable_todo = true;
    p->enable_ask = true;
    p->enable_scratch = true;
    p->vision = VISION_NATIVE;
    p->parse_mode = PARSE_LENIENT;
    p->end_required = true;
    p->warn_trailing = true;
    profile_set_packs(p, PACK_ALL);
    return p;
}

ProtocolProfile *profile_new_local(void) {
    ProtocolProfile *p = alloc_base("Colosseum", "a local protocol workbench");
    p->memo = MEMO_OPTIONAL;
    p->enable_status = true;
    p->enable_say = true;
    p->require_final_say = false;
    p->enable_todo = true;
    p->enable_ask = true;
    p->enable_scratch = true;
    p->vision = VISION_NONE;
    p->parse_mode = PARSE_STRICT;
    p->end_required = false;
    p->warn_trailing = false;
    const char *local_cmds[] = {"memo",  "status", "todo", "say",
                                "final", "read",   "ask",  "end"};
    for (size_t i = 0; i < G_N_ELEMENTS(local_cmds); i++) {
        CommandSpec *c = find_mut(p, local_cmds[i]);
        if (c) {
            c->enabled = true;
        }
    }
    refresh_builtin_pack_states(p);
    return p;
}

ProtocolProfile *profile_new_minimal(const char *agent_name, const char *role_description) {
    ProtocolProfile *p = alloc_base(agent_name, role_description ? role_description : "an AI agent");
    g_free(p->active_agent);
    p->active_agent = g_strdup("custom");
    p->memo = MEMO_OFF;
    p->enable_status = false;
    p->enable_say = false;
    p->require_final_say = false;
    p->enable_todo = false;
    p->enable_ask = false;
    p->enable_scratch = false;
    p->vision = VISION_NONE;
    p->parse_mode = PARSE_LENIENT;
    p->end_required = true;
    p->warn_trailing = true;
    sync_flags(p);
    return p;
}

ProtocolProfile *profile_clone(const ProtocolProfile *src) {
    if (!src) {
        return profile_new_default();
    }
    ProtocolProfile *p = g_new0(ProtocolProfile, 1);
    p->active_agent = g_strdup(src->active_agent ? src->active_agent : "coding");
    p->plain_chat = src->plain_chat;
    p->agent_name = g_strdup(src->agent_name ? src->agent_name : "Colosseum");
    p->role_description = g_strdup(src->role_description ? src->role_description : "a coding agent harness");
    p->custom_system_prompt = g_strdup(src->custom_system_prompt ? src->custom_system_prompt : "");
    p->replace_system_prompt = src->replace_system_prompt;
    p->memo = src->memo;
    p->enable_status = src->enable_status;
    p->enable_say = src->enable_say;
    p->require_final_say = src->require_final_say;
    p->enable_todo = src->enable_todo;
    p->enable_ask = src->enable_ask;
    p->enable_scratch = src->enable_scratch;
    p->vision = src->vision;
    p->parse_mode = src->parse_mode;
    p->end_required = src->end_required;
    p->warn_trailing = src->warn_trailing;
    p->turn_end_policy = src->turn_end_policy;
    p->allow_empty_end = src->allow_empty_end;
    p->no_workspace = src->no_workspace;
    p->is_subagent = src->is_subagent;
    p->packs = g_ptr_array_new_with_free_func(pack_info_free);
    for (guint i = 0; src->packs && i < src->packs->len; i++) {
        const PackInfo *sp = src->packs->pdata[i];
        PackInfo *dp = g_new0(PackInfo, 1);
        dp->name = g_strdup(sp->name);
        dp->description = g_strdup(sp->description);
        dp->instructions = g_strdup(sp->instructions);
        dp->source_path = g_strdup(sp->source_path);
        dp->builtin_bit = sp->builtin_bit;
        dp->builtin = sp->builtin;
        dp->enabled = sp->enabled;
        dp->is_agent = sp->is_agent;
        dp->agent_name = g_strdup(sp->agent_name);
        dp->role_description = g_strdup(sp->role_description);
        dp->system_prompt = g_strdup(sp->system_prompt);
        dp->replace_system_prompt = sp->replace_system_prompt;
        dp->has_scratch_override = sp->has_scratch_override;
        dp->scratch_enabled = sp->scratch_enabled;
        dp->preset_packs = g_strdup(sp->preset_packs);
        dp->force_enable_packs = g_strdup(sp->force_enable_packs);
        dp->force_disable_packs = g_strdup(sp->force_disable_packs);
        dp->preset_enable = g_strdup(sp->preset_enable);
        dp->preset_disable = g_strdup(sp->preset_disable);
        dp->wake_interval_sec = sp->wake_interval_sec;
        dp->wake_prompt = g_strdup(sp->wake_prompt);
        dp->has_watcher = sp->has_watcher;
        dp->watch_interval_sec = sp->watch_interval_sec;
        dp->has_turn_end_override = sp->has_turn_end_override;
        dp->turn_end_policy = sp->turn_end_policy;
        dp->has_allow_empty_end_override = sp->has_allow_empty_end_override;
        dp->allow_empty_end = sp->allow_empty_end;
        dp->has_no_workspace_override = sp->has_no_workspace_override;
        dp->no_workspace = sp->no_workspace;
        dp->prompt_style = g_strdup(sp->prompt_style);
        dp->prompt_section = g_strdup(sp->prompt_section);
        dp->prompt_examples = g_strdup(sp->prompt_examples);
        dp->has_lua_instructions = sp->has_lua_instructions;
        dp->has_lua_prompt_style = sp->has_lua_prompt_style;
        dp->has_lua_prompt_section = sp->has_lua_prompt_section;
        dp->has_lua_prompt_example = sp->has_lua_prompt_example;
        dp->has_lua_build_prompt = sp->has_lua_build_prompt;
        g_ptr_array_add(p->packs, dp);
    }
    p->addon_skills = g_ptr_array_new_with_free_func(addon_skill_free);
    for (guint i = 0; src->addon_skills && i < src->addon_skills->len; i++) {
        const AddonSkill *sk = src->addon_skills->pdata[i];
        AddonSkill *dk = g_new0(AddonSkill, 1);
        dk->name = g_strdup(sk->name);
        dk->summary = g_strdup(sk->summary);
        dk->body = g_strdup(sk->body);
        dk->pack_name = g_strdup(sk->pack_name);
        g_ptr_array_add(p->addon_skills, dk);
    }
    p->commands = g_ptr_array_new_with_free_func(cmd_free);
    for (guint i = 0; src->commands && i < src->commands->len; i++) {
        const CommandSpec *sc = src->commands->pdata[i];
        CommandSpec *dc = g_new0(CommandSpec, 1);
        dc->name = g_strdup(sc->name);
        dc->signature = g_strdup(sc->signature);
        dc->description = g_strdup(sc->description);
        dc->pack_name = g_strdup(sc->pack_name);
        dc->group = sc->group;
        dc->pack = sc->pack;
        dc->enabled = sc->enabled;
        dc->takes_header = sc->takes_header;
        dc->takes_body = sc->takes_body;
        dc->custom = sc->custom;
        dc->handler_kind = sc->handler_kind;
        dc->handler_target = g_strdup(sc->handler_target);
        dc->timeout_sec = sc->timeout_sec;
        dc->turn_role = sc->turn_role;
        dc->effect_flags = sc->effect_flags;
        dc->ends_turn_on_ok = sc->ends_turn_on_ok;
        dc->singleton = sc->singleton;
        dc->raw_body = sc->raw_body;
        dc->allow_order_flex = sc->allow_order_flex;
        dc->hoist_before_action = sc->hoist_before_action;
        dc->partial_preview = sc->partial_preview;
        dc->validate_fn = sc->validate_fn;
        g_ptr_array_add(p->commands, dc);
    }
    return p;
}

void profile_free(ProtocolProfile *p) {
    if (!p) {
        return;
    }
    g_free(p->active_agent);
    g_free(p->agent_name);
    g_free(p->role_description);
    g_free(p->custom_system_prompt);
    if (p->commands) {
        g_ptr_array_unref(p->commands);
    }
    if (p->packs) {
        g_ptr_array_unref(p->packs);
    }
    if (p->addon_skills) {
        g_ptr_array_unref(p->addon_skills);
    }
    g_free(p);
}

void profile_set_identity(ProtocolProfile *p, const char *name, const char *role) {
    if (!p) {
        return;
    }
    if (name && *name) {
        g_free(p->agent_name);
        p->agent_name = g_strdup(name);
    }
    if (role && *role) {
        g_free(p->role_description);
        p->role_description = g_strdup(role);
    }
}

void profile_set_system_prompt(ProtocolProfile *p, const char *prompt, bool replace) {
    if (!p) {
        return;
    }
    if (prompt) {
        g_free(p->custom_system_prompt);
        p->custom_system_prompt = g_strdup(prompt);
    }
    p->replace_system_prompt = replace;
}

static bool csv_contains_ci(const char *csv, const char *needle) {
    if (!csv || !*csv || !needle || !*needle) {
        return false;
    }
    g_auto(GStrv) parts = g_strsplit(csv, ",", -1);
    for (char **it = parts; *it; it++) {
        char *s = g_strstrip(*it);
        if (*s && g_ascii_strcasecmp(s, needle) == 0) {
            return true;
        }
    }
    return false;
}

static void apply_command_csv(ProtocolProfile *p, const char *csv, bool enabled) {
    if (!p || !csv || !*csv) {
        return;
    }
    g_auto(GStrv) parts = g_strsplit(csv, ",", -1);
    for (char **it = parts; *it; it++) {
        char *s = g_strstrip(*it);
        if (*s) {
            profile_set_command_enabled(p, s, enabled);
        }
    }
}

static void apply_pack_csv(ProtocolProfile *p, const char *csv, bool enabled) {
    if (!p || !csv || !*csv) {
        return;
    }
    g_auto(GStrv) parts = g_strsplit(csv, ",", -1);
    for (char **it = parts; *it; it++) {
        char *s = g_strstrip(*it);
        if (!*s || g_ascii_strcasecmp(s, "none") == 0) {
            continue;
        }
        if (g_ascii_strcasecmp(s, "all") == 0) {
            for (guint i = 0; p->packs && i < p->packs->len; i++) {
                PackInfo *pk = p->packs->pdata[i];
                if (!pk->is_agent) {
                    profile_set_pack_enabled(p, pk->name, enabled);
                }
            }
            continue;
        }
        PackInfo *pk = profile_find_pack(p, s);
        if (pk && !pk->is_agent) {
            profile_set_pack_enabled(p, pk->name, enabled);
        }
    }
}

int profile_pack_forced_state(const ProtocolProfile *p, const char *pack_name) {
    if (!p || !pack_name || !*pack_name) {
        return 0;
    }
    PackInfo *pk = profile_find_pack(p, pack_name);
    if (!pk || pk->is_agent) {
        return 0;
    }
    const char *active = (p->active_agent && *p->active_agent) ? p->active_agent : "coding";
    if (g_ascii_strcasecmp(active, "custom") == 0) {
        return 0;
    }
    if (g_ascii_strcasecmp(active, "chat") == 0 || p->plain_chat) {
        return -1;
    }
    if (g_ascii_strcasecmp(active, "coding") == 0) {
        return pk->builtin ? 1 : 0;
    }
    PackInfo *agent = profile_find_pack(p, active);
    if (!agent || agent->builtin || !agent->is_agent) {
        return 0;
    }
    if (agent->force_enable_packs && *agent->force_enable_packs &&
        (csv_contains_ci(agent->force_enable_packs, pack_name) ||
         csv_contains_ci(agent->force_enable_packs, "all"))) {
        return 1;
    }
    if (agent->force_disable_packs && *agent->force_disable_packs &&
        (csv_contains_ci(agent->force_disable_packs, pack_name) ||
         csv_contains_ci(agent->force_disable_packs, "all"))) {
        return -1;
    }
    if (agent->preset_packs) {
        if (csv_contains_ci(agent->preset_packs, pack_name)) {
            return 1;
        }
        if (pk->builtin) {
            if (csv_contains_ci(agent->preset_packs, "all")) {
                return 1;
            }
            return -1;
        }
    }
    return 0;
}

bool profile_path_is_agent_dir(const char *path) {
    if (!path || !*path) {
        return false;
    }
    g_autofree char *base = g_path_get_basename(path);
    if (base && (g_ascii_strcasecmp(base, "agent.lua") == 0 ||
                 g_ascii_strcasecmp(base, "agent.ini") == 0)) {
        return true;
    }
    g_autofree char *dir = g_path_get_dirname(path);
    if (dir && *dir) {
        g_autofree char *dbase = g_path_get_basename(dir);
        if (dbase && g_ascii_strcasecmp(dbase, "agents") == 0) {
            return true;
        }
        g_autofree char *pdir = g_path_get_dirname(dir);
        if (pdir && *pdir) {
            g_autofree char *pbase = g_path_get_basename(pdir);
            if (pbase && g_ascii_strcasecmp(pbase, "agents") == 0) {
                return true;
            }
        }
    }
    return false;
}

static bool pack_has_bundled_skills(const ProtocolProfile *p, const char *pack_name) {
    if (!p || !p->addon_skills || !pack_name || !*pack_name) {
        return false;
    }
    for (guint i = 0; i < p->addon_skills->len; i++) {
        const AddonSkill *sk = p->addon_skills->pdata[i];
        if (sk->pack_name && g_ascii_strcasecmp(sk->pack_name, pack_name) == 0) {
            return true;
        }
    }
    return false;
}

bool profile_set_agent(ProtocolProfile *p, const char *agent_name) {
    if (!p || !agent_name || !*agent_name) {
        return false;
    }
    g_autofree char *agent = g_strstrip(g_strdup(agent_name));
    if (g_ascii_strcasecmp(agent, "coding") == 0) {
        // Disable any active custom agents and restore built-in Coding defaults.
        for (guint i = 0; p->packs && i < p->packs->len; i++) {
            PackInfo *pk = p->packs->pdata[i];
            if (!pk->builtin && pk->is_agent) {
                profile_set_pack_enabled(p, pk->name, false);
            }
        }
        g_free(p->active_agent);
        p->active_agent = g_strdup("coding");
        p->plain_chat = false;
        profile_set_identity(p, "Colosseum", "a coding agent harness");
        profile_set_system_prompt(p, "", false);
        p->enable_status = true;
        p->enable_say = true;
        p->require_final_say = true;
        p->enable_todo = true;
        p->enable_ask = true;
        p->enable_scratch = true;
        p->memo = MEMO_REQUIRED;
        p->vision = VISION_NATIVE;
        p->turn_end_policy = TURN_END_AUTO;
        p->allow_empty_end = false;
        p->no_workspace = false;
        profile_set_packs(p, PACK_ALL);
        profile_set_command_enabled(p, "report", false);
        return true;
    }
    if (g_ascii_strcasecmp(agent, "chat") == 0) {
        // Pure LLM chat agent: zero &-protocol, zero packs, verbatim user system prompt.
        for (guint i = 0; p->packs && i < p->packs->len; i++) {
            PackInfo *pk = p->packs->pdata[i];
            if (!pk->builtin) {
                profile_set_pack_enabled(p, pk->name, false);
            }
        }
        g_free(p->active_agent);
        p->active_agent = g_strdup("chat");
        p->plain_chat = true;
        p->enable_scratch = false;
        profile_set_packs(p, 0);
        return true;
    }
    if (g_ascii_strcasecmp(agent, "custom") == 0) {
        bool was_plain = p->plain_chat;
        for (guint i = 0; p->packs && i < p->packs->len; i++) {
            PackInfo *pk = p->packs->pdata[i];
            if (!pk->builtin && pk->is_agent) {
                profile_set_pack_enabled(p, pk->name, false);
            }
        }
        g_free(p->active_agent);
        p->active_agent = g_strdup("custom");
        p->plain_chat = false;
        if (was_plain) {
            p->enable_status = true;
            p->enable_say = true;
            p->require_final_say = true;
            p->enable_todo = true;
            p->enable_ask = true;
            p->enable_scratch = true;
            p->memo = MEMO_REQUIRED;
            p->vision = VISION_NATIVE;
            profile_set_packs(p, PACK_ALL);
            profile_set_command_enabled(p, "report", false);
        }
        return true;
    }

    PackInfo *target = profile_find_pack(p, agent);
    if (!target || target->builtin) {
        return false;
    }

    // Disable all other custom agents so only the active agent governs settings.
    for (guint i = 0; p->packs && i < p->packs->len; i++) {
        PackInfo *pk = p->packs->pdata[i];
        if (!pk->builtin && pk->is_agent && pk != target) {
            profile_set_pack_enabled(p, pk->name, false);
        }
    }

    g_free(p->active_agent);
    p->active_agent = g_strdup(target->name);
    p->plain_chat = false;

    // Reset identity, system prompt, and core/pack flags to baseline before applying the
    // selected agent so switching from chat or another agent never leaks prior state.
    profile_set_identity(p, "Colosseum", "a coding agent harness");
    profile_set_system_prompt(p, "", false);
    p->enable_status = true;
    p->enable_say = true;
    p->require_final_say = true;
    p->enable_todo = true;
    p->enable_ask = true;
    p->memo = MEMO_REQUIRED;
    p->vision = VISION_NATIVE;
    p->turn_end_policy = TURN_END_AUTO;
    p->allow_empty_end = false;
    p->no_workspace = false;
    profile_set_packs(p, PACK_ALL);
    profile_set_command_enabled(p, "report", false);

    // Apply agent identity & system prompt.
    if (target->agent_name && *target->agent_name) {
        profile_set_identity(p, target->agent_name, NULL);
    }
    if (target->role_description && *target->role_description) {
        profile_set_identity(p, NULL, target->role_description);
    }
    if (target->system_prompt && *target->system_prompt) {
        profile_set_system_prompt(p, target->system_prompt, target->replace_system_prompt);
    } else if (target->replace_system_prompt) {
        p->replace_system_prompt = true;
    }
    if (target->has_scratch_override) {
        p->enable_scratch = target->scratch_enabled;
    } else if (target->is_agent) {
        p->enable_scratch = false;
    }
    if (target->has_turn_end_override) {
        p->turn_end_policy = target->turn_end_policy;
    }
    if (target->has_allow_empty_end_override) {
        p->allow_empty_end = target->allow_empty_end;
    }
    if (target->has_no_workspace_override) {
        p->no_workspace = target->no_workspace;
    }

    // Apply `packs` preset if declared (sets built-in mask AND enables listed custom packs).
    if (target->preset_packs) {
        bool ok = true;
        unsigned mask = profile_parse_pack_list(target->preset_packs, &ok);
        profile_set_packs(p, mask);
        profile_set_command_enabled(p, "report", false);
        apply_pack_csv(p, target->preset_packs, true);
    }
    // Apply explicit pack-level forced disables and forced enables (works for built-in & custom packs).
    apply_pack_csv(p, target->force_disable_packs, false);
    apply_pack_csv(p, target->force_enable_packs, true);
    // If the agent bundles its own skills, ensure `&skill` is available unless explicitly disabled.
    if (pack_has_bundled_skills(p, target->name) &&
        profile_pack_forced_state(p, "skills") != -1 &&
        !csv_contains_ci(target->preset_disable, "skill")) {
        profile_set_command_enabled(p, "skill", true);
    }
    // Apply command-level disables before enables so explicit enables win (e.g. exec off + timer,wait on).
    apply_command_csv(p, target->preset_disable, false);
    apply_command_csv(p, target->preset_enable, true);
    profile_set_pack_enabled(p, target->name, true);
    return true;
}

void profile_set_packs(ProtocolProfile *p, unsigned pack_mask) {
    for (guint i = 0; i < p->commands->len; i++) {
        CommandSpec *c = p->commands->pdata[i];
        if (!c->custom) {
            c->enabled = (c->pack & pack_mask) != 0;
        }
    }
    if (!(pack_mask & PACK_CORE)) {
        p->memo = MEMO_OFF;
        p->enable_status = false;
        p->enable_say = false;
        p->require_final_say = false;
        p->enable_todo = false;
        p->enable_ask = false;
    } else if (!p->enable_status && !p->enable_say && !p->enable_todo && !p->enable_ask) {
        p->enable_status = true;
        p->enable_say = true;
        p->require_final_say = true;
        p->enable_todo = true;
        p->enable_ask = true;
        if (p->memo == MEMO_OFF) {
            p->memo = MEMO_REQUIRED;
        }
    }
    if (!(pack_mask & PACK_VISION)) {
        p->vision = VISION_NONE;
    } else if (p->vision == VISION_NONE) {
        p->vision = VISION_NATIVE;
    }
    sync_flags(p);
}

bool profile_set_pack_enabled(ProtocolProfile *p, const char *pack_name, bool enabled) {
    if (!p || !pack_name || !*pack_name) {
        return false;
    }
    PackInfo *pk = profile_find_pack(p, pack_name);
    if (!pk) {
        return false;
    }
    pk->enabled = enabled;
    if (pk->builtin) {
        if (pk->builtin_bit == PACK_CORE) {
            p->enable_status = enabled;
            p->enable_say = enabled;
            p->require_final_say = enabled;
            p->enable_todo = enabled;
            p->enable_ask = enabled;
            if (!enabled) {
                p->memo = MEMO_OFF;
            } else if (p->memo == MEMO_OFF) {
                p->memo = MEMO_REQUIRED;
            }
        } else if (pk->builtin_bit == PACK_VISION) {
            p->vision = enabled ? (p->vision == VISION_NONE ? VISION_NATIVE : p->vision)
                                : VISION_NONE;
        }
        for (guint i = 0; i < p->commands->len; i++) {
            CommandSpec *c = p->commands->pdata[i];
            if (!c->custom && (c->pack & pk->builtin_bit)) {
                if (g_str_equal(c->name, "end")) {
                    c->enabled = true;
                } else if (g_str_equal(c->name, "report") && enabled) {
                    // &report is subagents-only (depth >= 1 always enables it explicitly in
                    // make_subagent_profile).
                    c->enabled = false;
                } else {
                    c->enabled = enabled;
                }
            }
        }
        sync_flags(p);
    } else {
        for (guint i = 0; i < p->commands->len; i++) {
            CommandSpec *c = p->commands->pdata[i];
            if (c->custom && c->pack_name && g_ascii_strcasecmp(c->pack_name, pk->name) == 0) {
                c->enabled = enabled;
            }
        }
    }
    return true;
}

bool profile_set_command_enabled(ProtocolProfile *p, const char *name, bool enabled) {
    CommandSpec *c = find_mut(p, name);
    if (!c) {
        return false;
    }
    if (g_str_equal(name, "memo")) {
        p->memo = enabled ? MEMO_REQUIRED : MEMO_OFF;
    } else if (g_str_equal(name, "status")) {
        p->enable_status = enabled;
    } else if (g_str_equal(name, "say")) {
        p->enable_say = enabled;
        if (!enabled) {
            p->require_final_say = false;
        }
    } else if (g_str_equal(name, "final")) {
        p->require_final_say = enabled;
        if (enabled) {
            p->enable_say = true;
        }
    } else if (g_str_equal(name, "todo")) {
        p->enable_todo = enabled;
    } else if (g_str_equal(name, "ask")) {
        p->enable_ask = enabled;
    } else if (g_str_equal(name, "look")) {
        p->vision = enabled ? (p->vision == VISION_NONE ? VISION_NATIVE : p->vision) : VISION_NONE;
    }
    c->enabled = enabled;
    if (g_str_equal(name, "end")) {
        c->enabled = true;
    }
    if (g_str_equal(name, "say") || g_str_equal(name, "final")) {
        sync_flags(p);
    }
    refresh_builtin_pack_states(p);
    return true;
}

void profile_set_memo(ProtocolProfile *p, MemoMode mode) {
    p->memo = mode;
    sync_flags(p);
}

void profile_set_status(ProtocolProfile *p, bool enabled) {
    p->enable_status = enabled;
    sync_flags(p);
}

void profile_set_say(ProtocolProfile *p, bool enabled, bool require_final) {
    p->enable_say = enabled;
    p->require_final_say = enabled && require_final;
    sync_flags(p);
}

void profile_set_todo(ProtocolProfile *p, bool enabled) {
    p->enable_todo = enabled;
    sync_flags(p);
}

void profile_set_vision(ProtocolProfile *p, VisionMode mode) {
    p->vision = mode;
    CommandSpec *c = find_mut(p, "look");
    if (c) {
        c->enabled = mode != VISION_NONE;
    }
    sync_flags(p);
}

PackInfo *profile_upsert_custom_pack(ProtocolProfile *p, const char *name, const char *description,
                                     const char *instructions, bool enabled,
                                     const char *source_path) {
    if (!p || !name || !*name) {
        return NULL;
    }
    PackInfo *pk = profile_find_pack(p, name);
    if (pk) {
        if (pk->builtin) {
            return NULL;
        }
        g_free(pk->description);
        g_free(pk->instructions);
        pk->description = g_strdup(description ? description : "");
        pk->instructions = g_strdup(instructions ? instructions : "");
        if (source_path && *source_path) {
            g_free(pk->source_path);
            pk->source_path = g_strdup(source_path);
        }
        pk->enabled = enabled;
        return pk;
    }
    pk = g_new0(PackInfo, 1);
    pk->name = g_strdup(name);
    pk->description = g_strdup(description ? description : "");
    pk->instructions = g_strdup(instructions ? instructions : "");
    pk->source_path = g_strdup(source_path ? source_path : "");
    pk->builtin = false;
    pk->builtin_bit = 0;
    pk->enabled = enabled;
    g_ptr_array_add(p->packs, pk);
    return pk;
}

void profile_set_pack_agent(PackInfo *pk, bool is_agent, const char *agent_name,
                            const char *role_description, const char *system_prompt,
                            bool replace_system_prompt, bool has_scratch_override,
                            bool scratch_enabled, const char *preset_packs,
                            const char *preset_enable, const char *preset_disable,
                            int wake_interval_sec, const char *wake_prompt, bool has_watcher,
                            int watch_interval_sec) {
    if (!pk || pk->builtin) {
        return;
    }
    pk->is_agent = is_agent;
    g_free(pk->agent_name);
    pk->agent_name = (agent_name && *agent_name) ? g_strdup(agent_name) : NULL;
    g_free(pk->role_description);
    pk->role_description =
        (role_description && *role_description) ? g_strdup(role_description) : NULL;
    g_free(pk->system_prompt);
    pk->system_prompt = (system_prompt && *system_prompt) ? g_strdup(system_prompt) : NULL;
    pk->replace_system_prompt = replace_system_prompt;
    pk->has_scratch_override = has_scratch_override;
    pk->scratch_enabled = scratch_enabled;
    g_free(pk->preset_packs);
    pk->preset_packs = preset_packs ? g_strdup(preset_packs) : NULL;
    g_free(pk->preset_enable);
    pk->preset_enable = (preset_enable && *preset_enable) ? g_strdup(preset_enable) : NULL;
    g_free(pk->preset_disable);
    pk->preset_disable = (preset_disable && *preset_disable) ? g_strdup(preset_disable) : NULL;
    pk->wake_interval_sec = wake_interval_sec > 0 ? wake_interval_sec : 0;
    g_free(pk->wake_prompt);
    pk->wake_prompt = (wake_prompt && *wake_prompt) ? g_strdup(wake_prompt) : NULL;
    pk->has_watcher = has_watcher;
    pk->watch_interval_sec = watch_interval_sec > 0 ? watch_interval_sec : (has_watcher ? 30 : 0);
}

void profile_set_pack_forced_packs(PackInfo *pk, const char *force_enable_packs,
                                   const char *force_disable_packs) {
    if (!pk || pk->builtin) {
        return;
    }
    g_free(pk->force_enable_packs);
    pk->force_enable_packs =
        (force_enable_packs && *force_enable_packs) ? g_strdup(force_enable_packs) : NULL;
    g_free(pk->force_disable_packs);
    pk->force_disable_packs =
        (force_disable_packs && *force_disable_packs) ? g_strdup(force_disable_packs) : NULL;
}

bool profile_valid_skill_name(const char *name) {
    if (!name || !*name) {
        return false;
    }
    size_t len = strlen(name);
    if (len > 64 || !g_ascii_isalnum(name[0])) {
        return false;
    }
    if (strstr(name, "..") != NULL) {
        return false;
    }
    for (const char *p = name; *p; p++) {
        if (!g_ascii_isalnum(*p) && *p != '-' && *p != '_' && *p != '.') {
            return false;
        }
    }
    return true;
}

static char *normalize_skill_desc_p(const char *raw) {
    if (!raw || !*raw) {
        return g_strdup("");
    }
    g_autofree char *valid = g_utf8_make_valid(raw, -1);
    GString *out = g_string_new(NULL);
    bool prev_ws = true;
    for (const char *p = valid; *p; p++) {
        unsigned char ch = (unsigned char)*p;
        if (ch == '\r' || ch == '\n' || ch == '\t' || ch == ' ') {
            if (!prev_ws) {
                g_string_append_c(out, ' ');
                prev_ws = true;
            }
        } else {
            g_string_append_c(out, (char)ch);
            prev_ws = false;
        }
    }
    while (out->len > 0 && out->str[out->len - 1] == ' ') {
        g_string_truncate(out, out->len - 1);
    }
    if (out->len > 300) {
        const char *end = out->str + 297;
        while (end > out->str && (((unsigned char)*end) & 0xC0) == 0x80) {
            end--;
        }
        g_string_truncate(out, (gsize)(end - out->str));
        while (out->len > 0 && out->str[out->len - 1] == ' ') {
            g_string_truncate(out, out->len - 1);
        }
        g_string_append(out, "...");
    }
    return g_string_free(out, false);
}

static char *unquote_yaml_scalar_p(const char *s) {
    if (!s) {
        return g_strdup("");
    }
    g_autofree char *trimmed = g_strstrip(g_strdup(s));
    size_t len = strlen(trimmed);
    if (len >= 2 && ((trimmed[0] == '"' && trimmed[len - 1] == '"') ||
                     (trimmed[0] == '\'' && trimmed[len - 1] == '\''))) {
        char q = trimmed[0];
        GString *out = g_string_new(NULL);
        for (size_t i = 1; i + 1 < len; i++) {
            if (q == '"' && trimmed[i] == '\\' && i + 2 < len) {
                char next = trimmed[++i];
                if (next == 'n' || next == 't') {
                    g_string_append_c(out, ' ');
                } else {
                    g_string_append_c(out, next);
                }
            } else if (q == '\'' && trimmed[i] == '\'' && i + 2 < len && trimmed[i + 1] == '\'') {
                g_string_append_c(out, '\'');
                i++;
            } else {
                g_string_append_c(out, trimmed[i]);
            }
        }
        return g_string_free(out, false);
    }
    return g_strdup(trimmed);
}

static bool is_yaml_delim_line_p(const char *line, size_t len, bool allow_dots) {
    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == ' ' || line[len - 1] == '\t')) {
        len--;
    }
    if (len == 3 && line[0] == '-' && line[1] == '-' && line[2] == '-') {
        return true;
    }
    if (allow_dots && len == 3 && line[0] == '.' && line[1] == '.' && line[2] == '.') {
        return true;
    }
    return false;
}

const char *profile_parse_skill_markdown(const char *raw, char **name_out, char **desc_out) {
    if (name_out) {
        *name_out = NULL;
    }
    if (desc_out) {
        *desc_out = NULL;
    }
    if (!raw || !*raw) {
        return raw ? raw : "";
    }
    const char *p = raw;
    if (g_str_has_prefix(p, "\xef\xbb\xbf")) {
        p += 3;
    }
    const char *start = p;
    const char *scan = p;
    while (*scan == ' ' || *scan == '\t' || *scan == '\r' || *scan == '\n') {
        scan++;
    }
    const char *first_nl = strchr(scan, '\n');
    size_t first_len = first_nl ? (size_t)(first_nl - scan) : strlen(scan);
    if (first_nl && is_yaml_delim_line_p(scan, first_len, false)) {
        const char *cur = first_nl + 1;
        const char *fm_start = cur;
        const char *fm_end = NULL;
        const char *after_fm = NULL;
        while (*cur) {
            const char *nl = strchr(cur, '\n');
            size_t llen = nl ? (size_t)(nl - cur) : strlen(cur);
            if (is_yaml_delim_line_p(cur, llen, true)) {
                fm_end = cur;
                after_fm = nl ? (nl + 1) : (cur + llen);
                break;
            }
            if (!nl) {
                break;
            }
            cur = nl + 1;
        }
        if (fm_end) {
            g_autofree char *fm_text = g_strndup(fm_start, (size_t)(fm_end - fm_start));
            g_auto(GStrv) lines = g_strsplit(fm_text, "\n", -1);
            g_autofree char *found_name = NULL;
            g_autofree char *found_desc = NULL;
            for (int i = 0; lines[i]; i++) {
                char *ln = lines[i];
                size_t ll = strlen(ln);
                if (ll > 0 && ln[ll - 1] == '\r') {
                    ln[--ll] = '\0';
                }
                if (ln[0] == ' ' || ln[0] == '\t' || ln[0] == '#' || !ln[0]) {
                    continue;
                }
                char *colon = strchr(ln, ':');
                if (!colon) {
                    continue;
                }
                g_autofree char *key = g_strstrip(g_strndup(ln, (size_t)(colon - ln)));
                const char *val = colon + 1;
                while (*val == ' ' || *val == '\t') {
                    val++;
                }
                if (g_ascii_strcasecmp(key, "name") == 0 && *val) {
                    g_free(found_name);
                    found_name = unquote_yaml_scalar_p(val);
                } else if (g_ascii_strcasecmp(key, "description") == 0) {
                    bool is_block = (!*val || g_str_equal(val, ">") || g_str_equal(val, ">-") ||
                                     g_str_equal(val, ">+") || g_str_equal(val, "|") ||
                                     g_str_equal(val, "|-") || g_str_equal(val, "|+"));
                    GString *acc = g_string_new(NULL);
                    if (!is_block) {
                        g_string_append(acc, val);
                    }
                    while (lines[i + 1]) {
                        char *nxt = lines[i + 1];
                        size_t nl2 = strlen(nxt);
                        if (nl2 > 0 && nxt[nl2 - 1] == '\r') {
                            nxt[--nl2] = '\0';
                        }
                        if (nxt[0] == ' ' || nxt[0] == '\t') {
                            const char *s = nxt;
                            while (*s == ' ' || *s == '\t') {
                                s++;
                            }
                            if (*s) {
                                if (acc->len > 0) {
                                    g_string_append_c(acc, ' ');
                                }
                                g_string_append(acc, s);
                            }
                            i++;
                        } else if (!*nxt && is_block) {
                            i++;
                        } else {
                            break;
                        }
                    }
                    g_autofree char *raw_d = g_string_free(acc, false);
                    g_autofree char *unq = is_block ? g_strdup(raw_d) : unquote_yaml_scalar_p(raw_d);
                    g_free(found_desc);
                    found_desc = normalize_skill_desc_p(unq);
                }
            }
            if (name_out && found_name && profile_valid_skill_name(found_name)) {
                *name_out = g_steal_pointer(&found_name);
            }
            if (desc_out && found_desc && *found_desc) {
                *desc_out = g_steal_pointer(&found_desc);
            }
            while (*after_fm == '\r' || *after_fm == '\n') {
                after_fm++;
            }
            if (desc_out && !*desc_out && *after_fm) {
                const char *bnl = strchr(after_fm, '\n');
                g_autofree char *fl =
                    g_strndup(after_fm, bnl ? (size_t)(bnl - after_fm) : strlen(after_fm));
                const char *d = g_strstrip(fl);
                while (*d == '#' || *d == ' ') {
                    d++;
                }
                if (*d) {
                    *desc_out = normalize_skill_desc_p(d);
                }
            }
            return *after_fm ? after_fm : start;
        }
    }

    const char *cur = start;
    while (*cur) {
        const char *nl = strchr(cur, '\n');
        size_t llen = nl ? (size_t)(nl - cur) : strlen(cur);
        g_autofree char *line = g_strndup(cur, llen);
        const char *d = g_strstrip(line);
        while (*d == '#' || *d == ' ') {
            d++;
        }
        if (*d) {
            if (desc_out) {
                *desc_out = normalize_skill_desc_p(d);
            }
            break;
        }
        if (!nl) {
            break;
        }
        cur = nl + 1;
    }
    return start;
}

void profile_add_addon_skill(ProtocolProfile *p, const char *pack_name, const char *name,
                             const char *summary, const char *body) {
    if (!p || !p->addon_skills || !body || !*body) {
        return;
    }
    g_autofree char *fm_name = NULL;
    g_autofree char *fm_desc = NULL;
    profile_parse_skill_markdown(body, &fm_name, &fm_desc);

    const char *resolved_name = (name && *name) ? name : fm_name;
    if (!resolved_name || !*resolved_name || !profile_valid_skill_name(resolved_name)) {
        return;
    }
    const char *resolved_sum =
        (summary && *summary) ? summary : ((fm_desc && *fm_desc) ? fm_desc : "");
    const char *pname = (pack_name && *pack_name) ? pack_name : "custom";
    for (guint i = 0; i < p->addon_skills->len; i++) {
        AddonSkill *ex = p->addon_skills->pdata[i];
        if (g_ascii_strcasecmp(ex->name, resolved_name) == 0) {
            g_free(ex->name);
            g_free(ex->summary);
            g_free(ex->body);
            g_free(ex->pack_name);
            ex->name = g_strdup(resolved_name);
            ex->summary = g_strdup(resolved_sum);
            ex->body = g_strdup(body);
            ex->pack_name = g_strdup(pname);
            return;
        }
    }
    AddonSkill *sk = g_new0(AddonSkill, 1);
    sk->name = g_strdup(resolved_name);
    sk->summary = g_strdup(resolved_sum);
    sk->body = g_strdup(body);
    sk->pack_name = g_strdup(pname);
    g_ptr_array_add(p->addon_skills, sk);
}

void profile_clear_pack_skills(ProtocolProfile *p, const char *pack_name) {
    if (!p || !p->addon_skills || !pack_name || !*pack_name) {
        return;
    }
    for (gint i = (gint)p->addon_skills->len - 1; i >= 0; i--) {
        AddonSkill *sk = p->addon_skills->pdata[i];
        if (sk->pack_name && g_ascii_strcasecmp(sk->pack_name, pack_name) == 0) {
            g_ptr_array_remove_index(p->addon_skills, (guint)i);
        }
    }
}

const AddonSkill *profile_find_addon_skill(const ProtocolProfile *p, const char *name) {
    if (!p || !p->addon_skills || !name || !*name) {
        return NULL;
    }
    for (guint i = 0; i < p->addon_skills->len; i++) {
        const AddonSkill *sk = p->addon_skills->pdata[i];
        if (g_str_equal(sk->name, name)) {
            PackInfo *pk = profile_find_pack(p, sk->pack_name);
            if (!pk || pk->enabled) {
                return sk;
            }
        }
    }
    return NULL;
}

void profile_clear_pack_commands(ProtocolProfile *p, const char *pack_name) {
    if (!p || !pack_name || !*pack_name) {
        return;
    }
    for (gint i = (gint)p->commands->len - 1; i >= 0; i--) {
        CommandSpec *c = p->commands->pdata[i];
        if (c->custom && c->pack_name && g_ascii_strcasecmp(c->pack_name, pack_name) == 0) {
            g_ptr_array_remove_index(p->commands, (guint)i);
        }
    }
}

static void profile_rm_tree_bounded(const char *path, int depth) {
    if (!path || !*path || depth > 16) {
        return;
    }
    if (!g_file_test(path, G_FILE_TEST_IS_SYMLINK) && g_file_test(path, G_FILE_TEST_IS_DIR)) {
        GDir *gd = g_dir_open(path, 0, NULL);
        if (gd) {
            const char *fn;
            while ((fn = g_dir_read_name(gd)) != NULL) {
                g_autofree char *fp = g_build_filename(path, fn, NULL);
                profile_rm_tree_bounded(fp, depth + 1);
            }
            g_dir_close(gd);
        }
        g_rmdir(path);
    } else {
        g_unlink(path);
    }
}

bool profile_delete_custom_pack(ProtocolProfile *p, const char *pack_name, bool delete_file,
                                char *err, size_t err_size) {
    if (!p || !pack_name || !*pack_name) {
        if (err && err_size) {
            snprintf(err, err_size, "missing pack name");
        }
        return false;
    }
    for (guint i = 0; i < p->packs->len; i++) {
        PackInfo *pk = p->packs->pdata[i];
        if (g_ascii_strcasecmp(pk->name, pack_name) == 0) {
            if (pk->builtin) {
                if (err && err_size) {
                    snprintf(err, err_size, "cannot delete built-in pack '%s'", pack_name);
                }
                return false;
            }
            if (delete_file && pk->source_path && *pk->source_path) {
                g_autofree char *bname = g_path_get_basename(pk->source_path);
                g_autofree char *adir = g_path_get_dirname(pk->source_path);
                g_autofree char *adir_base = g_path_get_basename(adir);
                g_autofree char *parent_dir = g_path_get_dirname(adir);
                g_autofree char *parent_base = g_path_get_basename(parent_dir);
                bool is_manifest_name =
                    g_ascii_strcasecmp(bname, "pack.lua") == 0 ||
                    g_ascii_strcasecmp(bname, "pack.ini") == 0 ||
                    g_ascii_strcasecmp(bname, "agent.lua") == 0 ||
                    g_ascii_strcasecmp(bname, "agent.ini") == 0;
                bool is_addon_subdir =
                    is_manifest_name &&
                    g_ascii_strcasecmp(adir_base, "packs") != 0 &&
                    g_ascii_strcasecmp(adir_base, "agents") != 0 &&
                    (g_ascii_strcasecmp(parent_base, "packs") == 0 ||
                     g_ascii_strcasecmp(parent_base, "agents") == 0);
                if (is_addon_subdir) {
                    // Folder-based addon: remove all files and subdirs inside the addon folder.
                    profile_rm_tree_bounded(adir, 0);
                } else if (g_file_test(pk->source_path, G_FILE_TEST_EXISTS) &&
                           g_unlink(pk->source_path) != 0) {
                    if (err && err_size) {
                        snprintf(err, err_size, "failed to remove %s: %s", pk->source_path,
                                 g_strerror(errno));
                    }
                    return false;
                }
            }
            bool was_active_agent =
                p->active_agent && g_ascii_strcasecmp(p->active_agent, pk->name) == 0;
            profile_clear_pack_commands(p, pk->name);
            profile_clear_pack_skills(p, pk->name);
            g_ptr_array_remove_index(p->packs, i);
            if (was_active_agent) {
                profile_set_agent(p, "coding");
            }
            return true;
        }
    }
    if (err && err_size) {
        snprintf(err, err_size, "pack '%s' not found", pack_name);
    }
    return false;
}

void profile_add_pack_command(ProtocolProfile *p, const char *pack_name, const char *name,
                              const char *signature, const char *description, bool takes_header,
                              bool takes_body, CustomCommandHandler handler_kind,
                              const char *handler_target, int timeout_sec, bool enabled) {
    if (!p || !name || !*name) {
        return;
    }
    const char *pname = (pack_name && *pack_name) ? pack_name : "custom";
    if (!profile_find_pack(p, pname)) {
        profile_upsert_custom_pack(p, pname, "Custom command pack", "", enabled, NULL);
    }
    if (timeout_sec < 0) {
        timeout_sec = 30; // 0 disables the timeout for trusted packs
    }
    g_autofree char *default_sig = g_strdup_printf("&%s", name);
    const char *sig = (signature && *signature) ? signature : default_sig;

    CommandSpec *existing = find_mut(p, name);
    if (existing) {
        if (!existing->custom) {
            return;
        }
        g_free(existing->signature);
        g_free(existing->description);
        g_free(existing->pack_name);
        g_free(existing->handler_target);
        existing->signature = g_strdup(sig);
        existing->description = g_strdup(description ? description : "");
        existing->pack_name = g_strdup(pname);
        existing->takes_header = takes_header;
        existing->takes_body = takes_body;
        existing->enabled = enabled;
        existing->custom = true;
        existing->handler_kind = handler_kind;
        existing->handler_target = g_strdup(handler_target ? handler_target : "");
        existing->timeout_sec = timeout_sec;
        return;
    }
    CommandSpec *c = g_new0(CommandSpec, 1);
    c->name = g_strdup(name);
    c->signature = g_strdup(sig);
    c->description = g_strdup(description ? description : "");
    c->pack_name = g_strdup(pname);
    c->group = CMD_GROUP_ACTION;
    c->pack = 0;
    c->takes_header = takes_header;
    c->takes_body = takes_body;
    c->enabled = enabled;
    c->custom = true;
    c->handler_kind = handler_kind;
    c->handler_target = g_strdup(handler_target ? handler_target : "");
    c->timeout_sec = timeout_sec;
    c->turn_role = CMD_ROLE_ACTION;
    c->effect_flags = CMD_EFFECT_EXEC_OTHER;
    // Insert right before &end so &end stays last in command listing.
    if (p->commands->len > 0) {
        g_ptr_array_insert(p->commands, (gint)p->commands->len - 1, c);
    } else {
        g_ptr_array_add(p->commands, c);
    }
}

void profile_set_command_control(ProtocolProfile *p, const char *name, CmdTurnRole turn_role,
                                 bool ends_turn_on_ok, bool singleton, bool raw_body,
                                 unsigned effect_flags) {
    CommandSpec *c = find_mut(p, name);
    if (!c) {
        return;
    }
    c->turn_role = turn_role;
    c->ends_turn_on_ok = ends_turn_on_ok;
    c->singleton = singleton;
    c->raw_body = raw_body;
    if (effect_flags != 0) {
        c->effect_flags = effect_flags;
    } else if (turn_role == CMD_ROLE_ACTION) {
        c->effect_flags = CMD_EFFECT_EXEC_OTHER;
    } else {
        c->effect_flags = CMD_EFFECT_NONE;
    }
    if (c->custom) {
        switch (turn_role) {
        case CMD_ROLE_TERMINAL:
            c->group = CMD_GROUP_REPORT;
            break;
        case CMD_ROLE_PAUSE:
            c->group = CMD_GROUP_ASK;
            break;
        case CMD_ROLE_PASSIVE:
            c->group = CMD_GROUP_SAY;
            break;
        case CMD_ROLE_END:
            c->group = CMD_GROUP_END;
            break;
        case CMD_ROLE_ACTION:
        default:
            c->group = CMD_GROUP_ACTION;
            break;
        }
    }
}

void profile_set_turn_control(ProtocolProfile *p, TurnEndPolicy policy, bool allow_empty_end,
                              bool no_workspace) {
    if (!p) {
        return;
    }
    p->turn_end_policy = policy;
    p->allow_empty_end = allow_empty_end;
    p->no_workspace = no_workspace;
}

void profile_set_pack_turn_control(PackInfo *pk, bool has_turn_end, TurnEndPolicy policy,
                                   bool has_allow_empty_end, bool allow_empty_end,
                                   bool has_no_workspace, bool no_workspace) {
    if (!pk) {
        return;
    }
    pk->has_turn_end_override = has_turn_end;
    pk->turn_end_policy = policy;
    pk->has_allow_empty_end_override = has_allow_empty_end;
    pk->allow_empty_end = allow_empty_end;
    pk->has_no_workspace_override = has_no_workspace;
    pk->no_workspace = no_workspace;
}

void profile_set_pack_prompt(PackInfo *pk, const char *prompt_style, const char *prompt_section,
                             const char *prompt_examples, bool has_lua_instructions,
                             bool has_lua_prompt_style, bool has_lua_prompt_section,
                             bool has_lua_prompt_example, bool has_lua_build_prompt) {
    if (!pk) {
        return;
    }
    g_free(pk->prompt_style);
    pk->prompt_style = (prompt_style && *prompt_style) ? g_strdup(prompt_style) : NULL;
    g_free(pk->prompt_section);
    pk->prompt_section = (prompt_section && *prompt_section) ? g_strdup(prompt_section) : NULL;
    g_free(pk->prompt_examples);
    pk->prompt_examples = (prompt_examples && *prompt_examples) ? g_strdup(prompt_examples) : NULL;
    pk->has_lua_instructions = has_lua_instructions;
    pk->has_lua_prompt_style = has_lua_prompt_style;
    pk->has_lua_prompt_section = has_lua_prompt_section;
    pk->has_lua_prompt_example = has_lua_prompt_example;
    pk->has_lua_build_prompt = has_lua_build_prompt;
}

const CommandSpec *profile_first_terminal_command(const ProtocolProfile *p) {
    if (!p || !p->commands) {
        return NULL;
    }
    for (guint i = 0; i < p->commands->len; i++) {
        const CommandSpec *c = p->commands->pdata[i];
        if (c->enabled && c->turn_role == CMD_ROLE_TERMINAL) {
            return c;
        }
    }
    for (guint i = 0; i < p->commands->len; i++) {
        const CommandSpec *c = p->commands->pdata[i];
        if (c->enabled && c->ends_turn_on_ok) {
            return c;
        }
    }
    return NULL;
}

bool profile_has_terminal_command(const ProtocolProfile *p) {
    return profile_first_terminal_command(p) != NULL;
}

bool profile_parse_turn_end(const char *s, TurnEndPolicy *out) {
    if (!s || !*s) {
        return false;
    }
    TurnEndPolicy val = TURN_END_AUTO;
    if (g_ascii_strcasecmp(s, "auto") == 0) {
        val = TURN_END_AUTO;
    } else if (g_ascii_strcasecmp(s, "terminal") == 0 ||
               g_ascii_strcasecmp(s, "terminal_cmd") == 0) {
        val = TURN_END_TERMINAL_CMD;
    } else if (g_ascii_strcasecmp(s, "no_actions") == 0 ||
               g_ascii_strcasecmp(s, "no-actions") == 0) {
        val = TURN_END_NO_ACTIONS;
    } else if (g_ascii_strcasecmp(s, "single_step") == 0 ||
               g_ascii_strcasecmp(s, "single-step") == 0) {
        val = TURN_END_SINGLE_STEP;
    } else {
        return false;
    }
    if (out) {
        *out = val;
    }
    return true;
}

const char *profile_turn_end_name(TurnEndPolicy policy) {
    switch (policy) {
    case TURN_END_TERMINAL_CMD:
        return "terminal";
    case TURN_END_NO_ACTIONS:
        return "no_actions";
    case TURN_END_SINGLE_STEP:
        return "single_step";
    case TURN_END_AUTO:
    default:
        return "auto";
    }
}

const char *profile_turn_role_name(CmdTurnRole role) {
    switch (role) {
    case CMD_ROLE_PASSIVE:
        return "passive";
    case CMD_ROLE_PAUSE:
        return "pause";
    case CMD_ROLE_TERMINAL:
        return "terminal";
    case CMD_ROLE_END:
        return "end";
    case CMD_ROLE_ACTION:
    default:
        return "action";
    }
}

unsigned profile_parse_effect_flags(const char *csv) {
    if (!csv || !*csv) {
        return 0;
    }
    unsigned flags = 0;
    g_auto(GStrv) parts = g_strsplit(csv, ",", -1);
    for (char **it = parts; *it; it++) {
        char *s = g_strstrip(*it);
        if (!*s) {
            continue;
        }
        if (g_ascii_strcasecmp(s, "read") == 0) {
            flags |= CMD_EFFECT_READ;
        } else if (g_ascii_strcasecmp(s, "mutate") == 0) {
            flags |= CMD_EFFECT_MUTATE;
        } else if (g_ascii_strcasecmp(s, "bash") == 0) {
            flags |= CMD_EFFECT_BASH;
        } else if (g_ascii_strcasecmp(s, "bg") == 0) {
            flags |= CMD_EFFECT_BG;
        } else if (g_ascii_strcasecmp(s, "async") == 0 ||
                   g_ascii_strcasecmp(s, "async_spawn") == 0) {
            flags |= CMD_EFFECT_ASYNC_SPAWN;
        } else if (g_ascii_strcasecmp(s, "cleanup") == 0) {
            flags |= CMD_EFFECT_CLEANUP;
        } else if (g_ascii_strcasecmp(s, "exec") == 0) {
            flags |= CMD_EFFECT_EXEC_OTHER;
        } else if (g_ascii_strcasecmp(s, "no_subagent") == 0) {
            flags |= CMD_EFFECT_NO_SUBAGENT;
        } else if (g_ascii_strcasecmp(s, "self_author") == 0) {
            flags |= CMD_EFFECT_SELF_AUTHOR;
        }
    }
    return flags;
}

void profile_add_custom_command(ProtocolProfile *p, const char *name, const char *signature,
                                const char *description, bool takes_header, bool takes_body) {
    profile_add_pack_command(p, "custom", name, signature, description, takes_header, takes_body,
                             CMD_HANDLER_EXTERNAL, "", 30, true);
}

const CommandSpec *profile_find_command(const ProtocolProfile *p, const char *name, size_t len) {
    if (!p || !name || !len) {
        return NULL;
    }
    for (guint i = 0; i < p->commands->len; i++) {
        const CommandSpec *c = p->commands->pdata[i];
        if (strlen(c->name) == len && !memcmp(c->name, name, len)) {
            return c;
        }
    }
    return NULL;
}

bool profile_has_command(const ProtocolProfile *p, const char *name) {
    if (!p || !name || !*name) {
        return false;
    }
    const CommandSpec *c = profile_find_command(p, name, strlen(name));
    return c && c->enabled;
}

bool profile_has_pack_enabled(const ProtocolProfile *p, unsigned pack) {
    for (guint i = 0; i < p->commands->len; i++) {
        const CommandSpec *c = p->commands->pdata[i];
        if (c->enabled && (c->pack & pack)) {
            return true;
        }
    }
    return false;
}

unsigned profile_parse_pack_list(const char *csv, bool *ok) {
    if (ok) {
        *ok = true;
    }
    if (!csv || !*csv) {
        return 0;
    }
    unsigned mask = 0;
    g_auto(GStrv) parts = g_strsplit(csv, ",", -1);
    g_mutex_lock(&g_registry_lock);
    ensure_registry_locked();
    for (char **it = parts; *it; it++) {
        char *s = g_strstrip(*it);
        if (!*s || g_str_equal(s, "none")) {
            continue;
        }
        if (g_str_equal(s, "all")) {
            mask |= PACK_ALL;
            continue;
        }
        bool matched = false;
        for (guint i = 0; i < g_builtin_packs->len; i++) {
            const RegisteredPack *bp = g_builtin_packs->pdata[i];
            if (g_str_equal(s, bp->name)) {
                mask |= bp->bit;
                matched = true;
                break;
            }
        }
        if (!matched && ok) {
            *ok = false;
        }
    }
    g_mutex_unlock(&g_registry_lock);
    return mask;
}

static void parse_command_group(GKeyFile *kf, const char *group, const char *cname,
                                ProtocolProfile *p, const char *default_pack, bool pack_enabled) {
    const CommandSpec *existing = profile_find_command(p, cname, strlen(cname));
    if (existing && !existing->custom) {
        return;
    }
    g_autofree char *sig = g_key_file_get_string(kf, group, "signature", NULL);
    g_autofree char *desc = g_key_file_get_string(kf, group, "description", NULL);
    g_autofree char *cpack = g_key_file_get_string(kf, group, "pack", NULL);
    g_autofree char *exec_cmd = g_key_file_get_string(kf, group, "exec", NULL);
    g_autofree char *webhook = g_key_file_get_string(kf, group, "webhook", NULL);
    g_autofree char *lua_code = g_key_file_get_string(kf, group, "lua", NULL);
    g_autofree char *lua_file = g_key_file_get_string(kf, group, "lua_file", NULL);
    g_autofree char *handler = g_key_file_get_string(kf, group, "handler", NULL);
    g_autofree char *reply = g_key_file_get_string(kf, group, "reply", NULL);
    bool hdr = g_key_file_has_key(kf, group, "header", NULL)
                   ? g_key_file_get_boolean(kf, group, "header", NULL)
                   : true;
    bool body = g_key_file_has_key(kf, group, "body", NULL)
                    ? g_key_file_get_boolean(kf, group, "body", NULL)
                    : false;
    bool enabled = pack_enabled;
    if (g_key_file_has_key(kf, group, "enabled", NULL)) {
        enabled = pack_enabled && g_key_file_get_boolean(kf, group, "enabled", NULL);
    }
    int timeout = 30;
    if (g_key_file_has_key(kf, group, "timeout", NULL)) {
        g_autoptr(GError) terr = NULL;
        int t = g_key_file_get_integer(kf, group, "timeout", &terr);
        if (!terr && t >= 0) {
            timeout = t; // 0 disables the timeout for trusted packs
        }
    }

    bool ends_turn = g_key_file_has_key(kf, group, "ends_turn", NULL)
                         ? g_key_file_get_boolean(kf, group, "ends_turn", NULL)
                         : false;
    bool is_terminal = g_key_file_has_key(kf, group, "terminal", NULL)
                           ? g_key_file_get_boolean(kf, group, "terminal", NULL)
                           : false;
    bool pauses_turn = g_key_file_has_key(kf, group, "pauses_turn", NULL)
                           ? g_key_file_get_boolean(kf, group, "pauses_turn", NULL)
                           : false;
    bool is_passive = g_key_file_has_key(kf, group, "passive", NULL)
                          ? g_key_file_get_boolean(kf, group, "passive", NULL)
                          : false;
    bool is_singleton = g_key_file_has_key(kf, group, "singleton", NULL)
                            ? g_key_file_get_boolean(kf, group, "singleton", NULL)
                            : false;
    bool is_raw_body = g_key_file_has_key(kf, group, "raw_body", NULL)
                           ? g_key_file_get_boolean(kf, group, "raw_body", NULL)
                           : false;
    g_autofree char *effects_csv = g_key_file_get_string(kf, group, "effects", NULL);

    CustomCommandHandler hkind = CMD_HANDLER_EXTERNAL;
    g_autofree char *htarget_owned = NULL;
    const char *htarget = "";
    if (lua_file && *lua_file) {
        hkind = CMD_HANDLER_LUA;
        htarget_owned = g_strdup_printf("script:%s", lua_file);
        htarget = htarget_owned;
    } else if (lua_code && *lua_code) {
        hkind = CMD_HANDLER_LUA;
        htarget = lua_code;
    } else if (exec_cmd && *exec_cmd) {
        hkind = CMD_HANDLER_EXEC;
        htarget = exec_cmd;
    } else if (webhook && *webhook) {
        hkind = CMD_HANDLER_WEBHOOK;
        htarget = webhook;
    } else if (handler && (g_ascii_strcasecmp(handler, "event") == 0 ||
                           g_ascii_strcasecmp(handler, "log") == 0 ||
                           g_ascii_strcasecmp(handler, "none") == 0)) {
        hkind = CMD_HANDLER_EVENT;
        htarget = (reply && *reply) ? reply : "";
    } else if (handler && g_ascii_strcasecmp(handler, "external") == 0) {
        hkind = CMD_HANDLER_EXTERNAL;
        htarget = "";
    } else if (reply && *reply) {
        hkind = CMD_HANDLER_EVENT;
        htarget = reply;
    } else if (is_terminal || is_passive) {
        hkind = CMD_HANDLER_EVENT;
        htarget = "";
    }

    CmdTurnRole role = CMD_ROLE_ACTION;
    if (is_terminal) {
        role = CMD_ROLE_TERMINAL;
    } else if (pauses_turn) {
        role = CMD_ROLE_PAUSE;
    } else if (is_passive) {
        role = CMD_ROLE_PASSIVE;
    }
    unsigned eff_flags = profile_parse_effect_flags(effects_csv);

    const char *pname = (cpack && *cpack) ? cpack : default_pack;
    profile_add_pack_command(p, pname, cname, sig, desc, hdr, body, hkind, htarget, timeout,
                             enabled);
    profile_set_command_control(p, cname, role, ends_turn, is_singleton, is_raw_body, eff_flags);
}

static char *normalize_native_path(char *path) {
#ifdef _WIN32
    if (path) {
        for (char *p = path; *p; p++) {
            if (*p == '/') {
                *p = '\\';
            }
        }
    }
#endif
    return path;
}

char *profile_packs_dir(void) {
    const char *xdg = g_getenv("XDG_CONFIG_HOME");
    const char *base = (xdg && *xdg) ? xdg : g_get_user_config_dir();
    return normalize_native_path(g_build_filename(base, "colosseum", "packs", NULL));
}

char *profile_workspace_packs_dir(const char *workspace_root) {
    if (!workspace_root || !*workspace_root) {
        return NULL;
    }
    return normalize_native_path(g_build_filename(workspace_root, ".colosseum", "packs", NULL));
}

char *profile_agents_dir(void) {
    const char *xdg = g_getenv("XDG_CONFIG_HOME");
    const char *base = (xdg && *xdg) ? xdg : g_get_user_config_dir();
    return normalize_native_path(g_build_filename(base, "colosseum", "agents", NULL));
}

char *profile_workspace_agents_dir(const char *workspace_root) {
    if (!workspace_root || !*workspace_root) {
        return NULL;
    }
    return normalize_native_path(g_build_filename(workspace_root, ".colosseum", "agents", NULL));
}

char *profile_skills_dir(void) {
    const char *xdg = g_getenv("XDG_CONFIG_HOME");
    const char *base = (xdg && *xdg) ? xdg : g_get_user_config_dir();
    return normalize_native_path(g_build_filename(base, "colosseum", "skills", NULL));
}

char *profile_workspace_skills_dir(const char *workspace_root) {
    if (!workspace_root || !*workspace_root) {
        return NULL;
    }
    return normalize_native_path(g_build_filename(workspace_root, ".colosseum", "skills", NULL));
}

static void append_gkeyfile_escaped(GString *dst, const char *s) {
    for (const char *p = s; p && *p; p++) {
        if (*p == '\\') {
            g_string_append(dst, "\\\\");
        } else if (*p == '\n') {
            g_string_append(dst, "\\n");
        } else if (*p == '\r') {
            // strip CR
        } else {
            g_string_append_c(dst, *p);
        }
    }
}

// Preprocess INI multiline blocks (`key = |` followed by indented lines, or `key = first` followed
// by indented continuation lines) into standard GKeyFile single-line `\n`-escaped entries.
static char *preprocess_ini_multiline(const char *raw) {
    if (!raw) {
        return g_strdup("");
    }
    const char *src = g_str_has_prefix(raw, "\xef\xbb\xbf") ? (raw + 3) : raw;
    g_auto(GStrv) lines = g_strsplit(src, "\n", -1);
    GString *out = g_string_new(NULL);
    for (int i = 0; lines[i]; i++) {
        char *ln = lines[i];
        size_t ll = strlen(ln);
        if (ll > 0 && ln[ll - 1] == '\r') {
            ln[--ll] = '\0';
        }
        char *eq = (ln[0] && ln[0] != ' ' && ln[0] != '\t' && ln[0] != '[' && ln[0] != '#' &&
                    ln[0] != ';')
                       ? strchr(ln, '=')
                       : NULL;
        if (!eq) {
            g_string_append(out, ln);
            g_string_append_c(out, '\n');
            continue;
        }
        const char *val = eq + 1;
        while (*val == ' ' || *val == '\t') {
            val++;
        }
        bool is_pipe = (g_str_equal(val, "|") || g_str_equal(val, "|-") || g_str_equal(val, ">") ||
                        g_str_equal(val, ">-"));
        bool has_indented_next = false;
        if (lines[i + 1]) {
            char c0 = lines[i + 1][0];
            has_indented_next = (c0 == ' ' || c0 == '\t');
        }
        if (!is_pipe && !has_indented_next) {
            g_string_append(out, ln);
            g_string_append_c(out, '\n');
            continue;
        }

        int start_j = i + 1;
        int end_j = start_j;
        int j = start_j;
        while (lines[j]) {
            char *nxt = lines[j];
            size_t nl = strlen(nxt);
            if (nl > 0 && nxt[nl - 1] == '\r') {
                nxt[--nl] = '\0';
            }
            if (nxt[0] == ' ' || nxt[0] == '\t') {
                j++;
                end_j = j;
            } else if (nxt[0] == '\0') {
                int k = j + 1;
                while (lines[k] && (lines[k][0] == '\0' ||
                                    (lines[k][0] == '\r' && lines[k][1] == '\0'))) {
                    k++;
                }
                if (lines[k] && (lines[k][0] == ' ' || lines[k][0] == '\t')) {
                    j++;
                } else {
                    break;
                }
            } else {
                break;
            }
        }

        gsize min_indent = G_MAXSIZE;
        for (int k = start_j; k < end_j; k++) {
            const char *s = lines[k];
            if (!s[0]) {
                continue;
            }
            gsize ind = 0;
            while (s[ind] == ' ' || s[ind] == '\t') {
                ind++;
            }
            if (s[ind] && ind < min_indent) {
                min_indent = ind;
            }
        }
        if (min_indent == G_MAXSIZE) {
            min_indent = 0;
        }

        g_string_append_len(out, ln, (gssize)(eq - ln));
        g_string_append(out, "= ");
        bool first_out = true;
        if (!is_pipe && *val) {
            append_gkeyfile_escaped(out, val);
            first_out = false;
        }
        for (int k = start_j; k < end_j; k++) {
            const char *s = lines[k];
            gsize slen = strlen(s);
            const char *trimmed = (slen >= min_indent) ? (s + min_indent) : "";
            if (!first_out) {
                g_string_append(out, "\\n");
            }
            append_gkeyfile_escaped(out, trimmed);
            first_out = false;
        }
        g_string_append_c(out, '\n');
        i = end_j - 1;
    }
    return g_string_free(out, false);
}

bool profile_load_pack_file(ProtocolProfile *p, const char *path, char *err, size_t err_size) {
    if (!p || !path || !*path) {
        if (err && err_size) {
            snprintf(err, err_size, "invalid pack path");
        }
        return false;
    }
    if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
        const char *const candidates[] = {"agent.lua", "agent.ini", "pack.lua", "pack.ini"};
        for (size_t i = 0; i < G_N_ELEMENTS(candidates); i++) {
            g_autofree char *fp = g_build_filename(path, candidates[i], NULL);
            if (g_file_test(fp, G_FILE_TEST_IS_REGULAR)) {
                if (g_str_has_suffix(fp, ".lua")) {
                    ProfileLuaLoadFn fn = NULL;
                    g_mutex_lock(&g_registry_lock);
                    fn = g_lua_load_fn;
                    g_mutex_unlock(&g_registry_lock);
                    if (!fn) {
                        if (err && err_size) {
                            snprintf(err, err_size,
                                     "Lua pack loader is not registered in this runtime");
                        }
                        return false;
                    }
                    return fn(p, fp, err, err_size);
                }
                return profile_load_pack_file(p, fp, err, err_size);
            }
        }
        if (err && err_size) {
            snprintf(err, err_size,
                     "directory '%s' has no pack.lua, pack.ini, agent.lua, or agent.ini", path);
        }
        return false;
    }
    if (g_str_has_suffix(path, ".lua")) {
        ProfileLuaLoadFn fn = NULL;
        g_mutex_lock(&g_registry_lock);
        fn = g_lua_load_fn;
        g_mutex_unlock(&g_registry_lock);
        if (!fn) {
            if (err && err_size) {
                snprintf(err, err_size, "Lua pack loader is not registered in this runtime");
            }
            return false;
        }
        return fn(p, path, err, err_size);
    }
    g_autofree char *raw_ini = NULL;
    g_autoptr(GError) gerr = NULL;
    if (!g_file_get_contents(path, &raw_ini, NULL, &gerr)) {
        if (err && err_size) {
            snprintf(err, err_size, "%s", gerr ? gerr->message : "failed to read INI file");
        }
        return false;
    }
    g_autofree char *norm_ini = preprocess_ini_multiline(raw_ini);
    g_autoptr(GKeyFile) kf = g_key_file_new();
    if (!g_key_file_load_from_data(kf, norm_ini, -1, G_KEY_FILE_NONE, &gerr)) {
        if (err && err_size) {
            snprintf(err, err_size, "%s", gerr->message);
        }
        return false;
    }

    bool has_agent_grp = g_key_file_has_group(kf, "agent");
    const char *meta_grp = has_agent_grp ? "agent" : "pack";

    g_autofree char *name = g_key_file_get_string(kf, meta_grp, "name", NULL);
    if (!name || !*name) {
        g_autofree char *base = g_path_get_basename(path);
        if (g_ascii_strcasecmp(base, "pack.ini") == 0 ||
            g_ascii_strcasecmp(base, "agent.ini") == 0) {
            g_autofree char *pdir = g_path_get_dirname(path);
            g_free(name);
            name = g_path_get_basename(pdir);
        } else {
            char *dot = strrchr(base, '.');
            if (dot) {
                *dot = '\0';
            }
            g_free(name);
            name = g_strdup(base);
        }
    }
    g_strstrip(name);
    if (!profile_valid_slug(name)) {
        if (err && err_size) {
            snprintf(err, err_size, "invalid pack name '%s'", name);
        }
        return false;
    }
    PackInfo *existing = profile_find_pack(p, name);
    if (existing && existing->builtin) {
        if (err && err_size) {
            snprintf(err, err_size, "custom pack cannot reuse built-in name '%s'", name);
        }
        return false;
    }

    g_autofree char *desc = g_key_file_get_string(kf, meta_grp, "description", NULL);
    g_autofree char *instr = g_key_file_get_string(kf, meta_grp, "instructions", NULL);
    bool default_agent = has_agent_grp || profile_path_is_agent_dir(path);
    bool is_agent = g_key_file_has_key(kf, meta_grp, "agent", NULL)
                        ? g_key_file_get_boolean(kf, meta_grp, "agent", NULL)
                        : default_agent;
    bool enabled = g_key_file_has_key(kf, meta_grp, "enabled", NULL)
                       ? g_key_file_get_boolean(kf, meta_grp, "enabled", NULL)
                       : !is_agent;

    PackInfo *pk =
        profile_upsert_custom_pack(p, name, desc ? desc : "", instr ? instr : "", enabled, path);
    if (pk) {
        g_autofree char *aname = g_key_file_get_string(kf, meta_grp, "agent_name", NULL);
        g_autofree char *arole = g_key_file_get_string(kf, meta_grp, "role", NULL);
        g_autofree char *sprompt = g_key_file_get_string(kf, meta_grp, "system_prompt", NULL);
        bool rprompt = g_key_file_has_key(kf, meta_grp, "replace_prompt", NULL)
                           ? g_key_file_get_boolean(kf, meta_grp, "replace_prompt", NULL)
                           : false;
        bool has_scr = g_key_file_has_key(kf, meta_grp, "scratch", NULL);
        bool scr_en = has_scr ? g_key_file_get_boolean(kf, meta_grp, "scratch", NULL) : false;
        g_autofree char *ppacks = g_key_file_get_string(kf, meta_grp, "packs", NULL);
        g_autofree char *fen = g_key_file_get_string(kf, meta_grp, "enable_packs", NULL);
        if (!fen) {
            fen = g_key_file_get_string(kf, meta_grp, "force_enable_packs", NULL);
        }
        g_autofree char *fdis = g_key_file_get_string(kf, meta_grp, "disable_packs", NULL);
        if (!fdis) {
            fdis = g_key_file_get_string(kf, meta_grp, "force_disable_packs", NULL);
        }
        g_autofree char *penable = g_key_file_get_string(kf, meta_grp, "enable", NULL);
        g_autofree char *pdisable = g_key_file_get_string(kf, meta_grp, "disable", NULL);
        int wake_iv = g_key_file_has_key(kf, meta_grp, "wake_interval", NULL)
                          ? g_key_file_get_integer(kf, meta_grp, "wake_interval", NULL)
                          : 0;
        g_autofree char *wprompt = g_key_file_get_string(kf, meta_grp, "wake_prompt", NULL);
        profile_set_pack_agent(pk, is_agent, aname, arole, sprompt, rprompt, has_scr, scr_en,
                               ppacks, penable, pdisable, wake_iv, wprompt, false, 0);
        profile_set_pack_forced_packs(pk, fen, fdis);
        g_autofree char *tend_str = g_key_file_get_string(kf, meta_grp, "turn_end", NULL);
        TurnEndPolicy tend_pol = TURN_END_AUTO;
        bool has_tend = tend_str && profile_parse_turn_end(tend_str, &tend_pol);
        bool has_empty_end = g_key_file_has_key(kf, meta_grp, "allow_empty_end", NULL);
        bool empty_end =
            has_empty_end ? g_key_file_get_boolean(kf, meta_grp, "allow_empty_end", NULL) : false;
        bool has_nowork = g_key_file_has_key(kf, meta_grp, "no_workspace", NULL);
        bool nowork =
            has_nowork ? g_key_file_get_boolean(kf, meta_grp, "no_workspace", NULL) : false;
        profile_set_pack_turn_control(pk, has_tend, tend_pol, has_empty_end, empty_end, has_nowork,
                                      nowork);
        g_autofree char *p_style = g_key_file_get_string(kf, meta_grp, "prompt_style", NULL);
        g_autofree char *p_section = g_key_file_get_string(kf, meta_grp, "prompt_section", NULL);
        g_autofree char *p_examples = g_key_file_get_string(kf, meta_grp, "examples", NULL);
        profile_set_pack_prompt(pk, p_style, p_section, p_examples, false, false, false, false,
                                false);
    }
    profile_clear_pack_commands(p, name);
    profile_clear_pack_skills(p, name);

    g_autofree char *pack_dir = g_path_get_dirname(path);
    g_auto(GStrv) groups = g_key_file_get_groups(kf, NULL);
    for (char **g = groups; groups && *g; g++) {
        if (g_str_has_prefix(*g, "command.")) {
            const char *cname = *g + strlen("command.");
            if (!*cname || !profile_valid_slug(cname)) {
                continue;
            }
            parse_command_group(kf, *g, cname, p, name, enabled);
        } else if (g_str_equal(*g, "skill") || g_str_has_prefix(*g, "skill.")) {
            const char *sname = g_str_has_prefix(*g, "skill.") ? (*g + strlen("skill.")) : "";
            g_autofree char *sum = g_key_file_get_string(kf, *g, "summary", NULL);
            g_autofree char *sbody = g_key_file_get_string(kf, *g, "body", NULL);
            g_autofree char *sfile = g_key_file_get_string(kf, *g, "file", NULL);
            if ((!sbody || !*sbody) && sfile && *sfile) {
                bool bad_rel =
                    g_path_is_absolute(sfile) || sfile[0] == '/' || sfile[0] == '\\' ||
                    (g_ascii_isalpha((guchar)sfile[0]) && sfile[1] == ':') ||
                    strstr(sfile, "..") != NULL;
                if (!bad_rel) {
                    g_autofree char *fp = g_build_filename(pack_dir, sfile, NULL);
                    g_autofree char *canon_dir = g_canonicalize_filename(pack_dir, NULL);
                    g_autofree char *canon_fp = g_canonicalize_filename(fp, NULL);
                    size_t dlen = canon_dir ? strlen(canon_dir) : 0;
                    bool inside = canon_dir && canon_fp && dlen > 0 &&
                                  g_str_has_prefix(canon_fp, canon_dir) &&
                                  (canon_fp[dlen] == '/' || canon_fp[dlen] == '\\');
#ifdef _WIN32
                    if (!inside && canon_dir && canon_fp && dlen > 0 &&
                        g_ascii_strncasecmp(canon_fp, canon_dir, dlen) == 0 &&
                        (canon_fp[dlen] == '/' || canon_fp[dlen] == '\\')) {
                        inside = true;
                    }
#endif
                    if (inside && !g_file_test(fp, G_FILE_TEST_IS_SYMLINK)) {
                        g_free(sbody);
                        sbody = NULL;
                        g_file_get_contents(fp, &sbody, NULL, NULL);
                    }
                }
            }
            if (sbody && *sbody) {
                g_autofree char *fm_name = NULL;
                profile_parse_skill_markdown(sbody, &fm_name, NULL);
                const char *use_name =
                    (fm_name && *fm_name) ? fm_name : (profile_valid_skill_name(sname) ? sname : NULL);
                if (use_name && *use_name) {
                    profile_add_addon_skill(p, name, use_name, sum ? sum : "", sbody);
                }
            }
        }
    }
    return true;
}

bool profile_save_pack_file(ProtocolProfile *p, const char *pack_name, const char *path,
                            char *err, size_t err_size) {
    PackInfo *pk = profile_find_pack(p, pack_name);
    if (!pk || pk->builtin) {
        if (err && err_size) {
            snprintf(err, err_size, "custom pack '%s' not found", pack_name ? pack_name : "");
        }
        return false;
    }
    g_autofree char *target = NULL;
    if (path && *path) {
        target = g_strdup(path);
    } else if (pk->source_path && *pk->source_path) {
        target = g_strdup(pk->source_path);
    } else {
        g_autofree char *dir = profile_packs_dir();
        target = g_strdup_printf("%s%c%s.ini", dir, G_DIR_SEPARATOR, pk->name);
    }
    if (g_str_has_suffix(target, ".lua")) {
        ProfileLuaSetEnabledFn fn = NULL;
        g_mutex_lock(&g_registry_lock);
        fn = g_lua_set_enabled_fn;
        g_mutex_unlock(&g_registry_lock);
        if (!fn || !fn(target, pk->enabled)) {
            if (err && err_size) {
                snprintf(err, err_size, "could not persist enabled state for Lua pack '%s'",
                         pk->name);
            }
            return false;
        }
        return true;
    }
    g_autofree char *dir = g_path_get_dirname(target);
    if (g_mkdir_with_parents(dir, 0700) < 0) {
        if (err && err_size) {
            snprintf(err, err_size, "could not create pack directory: %s", g_strerror(errno));
        }
        return false;
    }

    g_autoptr(GKeyFile) kf = g_key_file_new();
    g_key_file_set_string(kf, "pack", "name", pk->name);
    g_key_file_set_string(kf, "pack", "description", pk->description ? pk->description : "");
    if (pk->instructions && *pk->instructions) {
        g_key_file_set_string(kf, "pack", "instructions", pk->instructions);
    }
    g_key_file_set_boolean(kf, "pack", "enabled", pk->enabled);
    if (pk->is_agent) {
        g_key_file_set_boolean(kf, "pack", "agent", TRUE);
    }
    if (pk->agent_name && *pk->agent_name) {
        g_key_file_set_string(kf, "pack", "agent_name", pk->agent_name);
    }
    if (pk->role_description && *pk->role_description) {
        g_key_file_set_string(kf, "pack", "role", pk->role_description);
    }
    if (pk->system_prompt && *pk->system_prompt) {
        g_key_file_set_string(kf, "pack", "system_prompt", pk->system_prompt);
    }
    if (pk->replace_system_prompt) {
        g_key_file_set_boolean(kf, "pack", "replace_prompt", TRUE);
    }
    if (pk->has_scratch_override) {
        g_key_file_set_boolean(kf, "pack", "scratch", pk->scratch_enabled);
    }
    if (pk->preset_packs) {
        g_key_file_set_string(kf, "pack", "packs", pk->preset_packs);
    }
    if (pk->force_enable_packs && *pk->force_enable_packs) {
        g_key_file_set_string(kf, "pack", "enable_packs", pk->force_enable_packs);
    }
    if (pk->force_disable_packs && *pk->force_disable_packs) {
        g_key_file_set_string(kf, "pack", "disable_packs", pk->force_disable_packs);
    }
    if (pk->preset_enable && *pk->preset_enable) {
        g_key_file_set_string(kf, "pack", "enable", pk->preset_enable);
    }
    if (pk->preset_disable && *pk->preset_disable) {
        g_key_file_set_string(kf, "pack", "disable", pk->preset_disable);
    }
    if (pk->wake_interval_sec > 0) {
        g_key_file_set_integer(kf, "pack", "wake_interval", pk->wake_interval_sec);
    }
    if (pk->wake_prompt && *pk->wake_prompt) {
        g_key_file_set_string(kf, "pack", "wake_prompt", pk->wake_prompt);
    }
    if (pk->has_turn_end_override) {
        g_key_file_set_string(kf, "pack", "turn_end", profile_turn_end_name(pk->turn_end_policy));
    }
    if (pk->has_allow_empty_end_override) {
        g_key_file_set_boolean(kf, "pack", "allow_empty_end", pk->allow_empty_end);
    }
    if (pk->has_no_workspace_override) {
        g_key_file_set_boolean(kf, "pack", "no_workspace", pk->no_workspace);
    }
    if (pk->prompt_style && *pk->prompt_style) {
        g_key_file_set_string(kf, "pack", "prompt_style", pk->prompt_style);
    }
    if (pk->prompt_section && *pk->prompt_section) {
        g_key_file_set_string(kf, "pack", "prompt_section", pk->prompt_section);
    }
    if (pk->prompt_examples && *pk->prompt_examples) {
        g_key_file_set_string(kf, "pack", "examples", pk->prompt_examples);
    }

    for (guint i = 0; i < p->commands->len; i++) {
        const CommandSpec *c = p->commands->pdata[i];
        if (!c->custom || !c->pack_name || g_ascii_strcasecmp(c->pack_name, pk->name) != 0) {
            continue;
        }
        g_autofree char *grp = g_strdup_printf("command.%s", c->name);
        g_key_file_set_string(kf, grp, "signature", c->signature ? c->signature : "");
        g_key_file_set_string(kf, grp, "description", c->description ? c->description : "");
        g_key_file_set_boolean(kf, grp, "header", c->takes_header);
        g_key_file_set_boolean(kf, grp, "body", c->takes_body);
        g_key_file_set_boolean(kf, grp, "enabled", pk->enabled ? c->enabled : TRUE);
        if (c->timeout_sec >= 0 && c->timeout_sec != 30) {
            g_key_file_set_integer(kf, grp, "timeout", c->timeout_sec);
        }
        if (c->ends_turn_on_ok) {
            g_key_file_set_boolean(kf, grp, "ends_turn", TRUE);
        }
        if (c->turn_role == CMD_ROLE_TERMINAL) {
            g_key_file_set_boolean(kf, grp, "terminal", TRUE);
        } else if (c->turn_role == CMD_ROLE_PAUSE) {
            g_key_file_set_boolean(kf, grp, "pauses_turn", TRUE);
        } else if (c->turn_role == CMD_ROLE_PASSIVE) {
            g_key_file_set_boolean(kf, grp, "passive", TRUE);
        }
        if (c->singleton) {
            g_key_file_set_boolean(kf, grp, "singleton", TRUE);
        }
        if (c->raw_body) {
            g_key_file_set_boolean(kf, grp, "raw_body", TRUE);
        }
        if (c->effect_flags && c->effect_flags != CMD_EFFECT_EXEC_OTHER) {
            g_autoptr(GString) eff = g_string_new(NULL);
            static const struct {
                unsigned bit;
                const char *name;
            } eff_map[] = {
                {CMD_EFFECT_READ, "read"},
                {CMD_EFFECT_MUTATE, "mutate"},
                {CMD_EFFECT_BASH, "bash"},
                {CMD_EFFECT_BG, "bg"},
                {CMD_EFFECT_ASYNC_SPAWN, "async"},
                {CMD_EFFECT_CLEANUP, "cleanup"},
                {CMD_EFFECT_EXEC_OTHER, "exec"},
                {CMD_EFFECT_NO_SUBAGENT, "no_subagent"},
                {CMD_EFFECT_SELF_AUTHOR, "self_author"},
            };
            for (size_t ei = 0; ei < G_N_ELEMENTS(eff_map); ei++) {
                if (c->effect_flags & eff_map[ei].bit) {
                    g_string_append_printf(eff, "%s%s", eff->len ? "," : "", eff_map[ei].name);
                }
            }
            if (eff->len > 0) {
                g_key_file_set_string(kf, grp, "effects", eff->str);
            }
        }
        if (c->handler_kind == CMD_HANDLER_LUA && c->handler_target && *c->handler_target) {
            if (g_str_has_prefix(c->handler_target, "script:")) {
                g_key_file_set_string(kf, grp, "lua_file", c->handler_target + 7);
            } else {
                g_key_file_set_string(kf, grp, "lua", c->handler_target);
            }
        } else if (c->handler_kind == CMD_HANDLER_EXEC && c->handler_target && *c->handler_target) {
            g_key_file_set_string(kf, grp, "exec", c->handler_target);
        } else if (c->handler_kind == CMD_HANDLER_WEBHOOK && c->handler_target &&
                   *c->handler_target) {
            g_key_file_set_string(kf, grp, "webhook", c->handler_target);
        } else if (c->handler_kind == CMD_HANDLER_EVENT) {
            g_key_file_set_string(kf, grp, "handler", "event");
            if (c->handler_target && *c->handler_target) {
                g_key_file_set_string(kf, grp, "reply", c->handler_target);
            }
        } else {
            g_key_file_set_string(kf, grp, "handler", "external");
        }
    }
    for (guint i = 0; p->addon_skills && i < p->addon_skills->len; i++) {
        const AddonSkill *sk = p->addon_skills->pdata[i];
        if (!sk->pack_name || g_ascii_strcasecmp(sk->pack_name, pk->name) != 0) {
            continue;
        }
        g_autofree char *grp = g_strdup_printf("skill.%s", sk->name);
        if (sk->summary && *sk->summary) {
            g_key_file_set_string(kf, grp, "summary", sk->summary);
        }
        g_key_file_set_string(kf, grp, "body", sk->body ? sk->body : "");
    }

    g_autoptr(GError) gerr = NULL;
    gsize len = 0;
    g_autofree char *data = g_key_file_to_data(kf, &len, &gerr);
    if (!data ||
        !g_file_set_contents_full(target, data, (gssize)len, G_FILE_SET_CONTENTS_CONSISTENT, 0600,
                                  &gerr)) {
        if (err && err_size) {
            snprintf(err, err_size, "%s", gerr ? gerr->message : "failed to save pack");
        }
        return false;
    }
    g_free(pk->source_path);
    pk->source_path = g_strdup(target);
    return true;
}

static gint cmp_str_ptr(gconstpointer a, gconstpointer b) {
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return g_strcmp0(sa, sb);
}

int profile_load_packs_dir(ProtocolProfile *p, const char *dir) {
    if (!p || !dir || !*dir || !g_file_test(dir, G_FILE_TEST_IS_DIR)) {
        return 0;
    }
    GDir *d = g_dir_open(dir, 0, NULL);
    if (!d) {
        return 0;
    }
    g_autoptr(GPtrArray) files = g_ptr_array_new_with_free_func(g_free);
    const char *entry;
    while ((entry = g_dir_read_name(d)) != NULL) {
        g_autofree char *full = g_build_filename(dir, entry, NULL);
        if (g_str_has_suffix(entry, ".ini") || g_str_has_suffix(entry, ".lua")) {
            g_ptr_array_add(files, g_steal_pointer(&full));
        } else if (g_file_test(full, G_FILE_TEST_IS_DIR)) {
            const char *const candidates[] = {"agent.lua", "agent.ini", "pack.lua", "pack.ini"};
            for (size_t ci = 0; ci < G_N_ELEMENTS(candidates); ci++) {
                g_autofree char *fp = g_build_filename(full, candidates[ci], NULL);
                if (g_file_test(fp, G_FILE_TEST_IS_REGULAR)) {
                    g_ptr_array_add(files, g_steal_pointer(&fp));
                    break;
                }
            }
        }
    }
    g_dir_close(d);
    g_ptr_array_sort(files, cmp_str_ptr);
    int loaded = 0;
    for (guint i = 0; i < files->len; i++) {
        if (profile_load_pack_file(p, files->pdata[i], NULL, 0)) {
            loaded++;
        }
    }
    return loaded;
}

void profile_load_default_packs(ProtocolProfile *p, const char *workspace_root) {
    if (!p) {
        return;
    }
    g_autofree char *global_dir = profile_packs_dir();
    profile_load_packs_dir(p, global_dir);
    g_autofree char *global_agents = profile_agents_dir();
    profile_load_packs_dir(p, global_agents);
    if (workspace_root && *workspace_root) {
        g_autofree char *ws_dir = profile_workspace_packs_dir(workspace_root);
        profile_load_packs_dir(p, ws_dir);
        g_autofree char *ws_agents = profile_workspace_agents_dir(workspace_root);
        profile_load_packs_dir(p, ws_agents);
    }
    if (p->active_agent && *p->active_agent &&
        g_ascii_strcasecmp(p->active_agent, "coding") != 0 &&
        g_ascii_strcasecmp(p->active_agent, "chat") != 0 &&
        g_ascii_strcasecmp(p->active_agent, "custom") != 0) {
        PackInfo *ap = profile_find_pack(p, p->active_agent);
        if (ap && !ap->builtin && ap->is_agent) {
            profile_set_agent(p, ap->name);
        }
    }
}

static char *sanitize_pack_filename(const char *raw_name, bool *is_lua_out) {
    g_autofree char *base = g_path_get_basename(raw_name ? raw_name : "addon.lua");
    bool is_lua = g_str_has_suffix(base, ".lua");
    bool is_ini = g_str_has_suffix(base, ".ini");
    if (!is_lua && !is_ini) {
        is_lua = true;
    }
    if (is_lua_out) {
        *is_lua_out = is_lua;
    }
    char *dot = strrchr(base, '.');
    if (dot) {
        *dot = '\0';
    }
    GString *slug = g_string_new(NULL);
    for (const char *c = base; *c && slug->len < 40; c++) {
        if (g_ascii_isalnum(*c) || *c == '_' || *c == '-') {
            g_string_append_c(slug, *c);
        } else if (slug->len > 0 && slug->str[slug->len - 1] != '-') {
            g_string_append_c(slug, '-');
        }
    }
    while (slug->len > 0 && !g_ascii_isalnum(slug->str[0])) {
        g_string_erase(slug, 0, 1);
    }
    if (!slug->len) {
        g_string_assign(slug, "addon");
    }
    g_string_append(slug, is_lua ? ".lua" : ".ini");
    return g_string_free(slug, false);
}

static bool install_content_internal(ProtocolProfile *p, const char *filename, const char *content,
                                     const char *workspace_root_or_null, bool force_agent,
                                     bool reject_agent, char **installed_name_out, char *err,
                                     size_t err_size) {
    if (err && err_size) {
        err[0] = '\0';
    }
    if (!content || !*content) {
        if (err && err_size) {
            snprintf(err, err_size, "%s content is empty", force_agent ? "agent" : "pack");
        }
        return false;
    }
    bool is_lua = false;
    g_autofree char *safe_fn = sanitize_pack_filename(filename, &is_lua);

    // Validate in a scratch profile before installing permanently!
    g_autofree char *tmp_dir = g_dir_make_tmp("colo-pack-check-XXXXXX", NULL);
    if (!tmp_dir) {
        if (err && err_size) {
            snprintf(err, err_size, "failed to create temp validation dir");
        }
        return false;
    }
    g_autofree char *check_dir =
        force_agent ? g_build_filename(tmp_dir, "agents", NULL) : g_strdup(tmp_dir);
    if (force_agent && g_mkdir_with_parents(check_dir, 0700) < 0) {
        if (err && err_size) {
            snprintf(err, err_size, "failed to create temp agents dir");
        }
        g_rmdir(tmp_dir);
        return false;
    }
    g_autofree char *tmp_file = g_build_filename(check_dir, safe_fn, NULL);
    g_autoptr(GError) gerr = NULL;
    if (!g_file_set_contents(tmp_file, content, -1, &gerr)) {
        if (err && err_size) {
            snprintf(err, err_size, "%s", gerr ? gerr->message : "write temp failed");
        }
        if (force_agent) {
            g_rmdir(check_dir);
        }
        g_rmdir(tmp_dir);
        return false;
    }

    ProtocolProfile *probe = profile_new_default();
    guint before_n = probe->packs->len;
    bool valid = profile_load_pack_file(probe, tmp_file, err, err_size);
    g_autofree char *pack_name = NULL;
    bool actually_agent = force_agent;
    if (valid && probe->packs->len > before_n) {
        PackInfo *primary = probe->packs->pdata[before_n];
        pack_name = g_strdup(primary->name);
        actually_agent = primary->is_agent;
        for (guint i = before_n; i < probe->packs->len; i++) {
            PackInfo *pk = probe->packs->pdata[i];
            if (pk->is_agent) {
                actually_agent = true;
            }
        }
    }
    profile_free(probe);
    g_unlink(tmp_file);
    if (force_agent) {
        g_rmdir(check_dir);
    }
    g_rmdir(tmp_dir);
    if (!valid || !pack_name) {
        if (err && err_size && !*err) {
            snprintf(err, err_size, "addon validation failed");
        }
        return false;
    }
    if (reject_agent && actually_agent) {
        if (err && err_size) {
            snprintf(err, err_size,
                     "manifest defines an agent (agent = true); save agents with "
                     "agent_save instead (agents are never activated live)");
        }
        return false;
    }
    if (force_agent && !actually_agent) {
        if (err && err_size) {
            snprintf(err, err_size,
                     "file explicitly sets agent = false; install it under Packs instead");
        }
        return false;
    }

    g_autofree char *dest_dir = NULL;
    if (actually_agent) {
        dest_dir = (workspace_root_or_null && *workspace_root_or_null)
                       ? profile_workspace_agents_dir(workspace_root_or_null)
                       : profile_agents_dir();
    } else {
        dest_dir = (workspace_root_or_null && *workspace_root_or_null)
                       ? profile_workspace_packs_dir(workspace_root_or_null)
                       : profile_packs_dir();
    }
    if (!dest_dir || g_mkdir_with_parents(dest_dir, 0700) < 0) {
        if (err && err_size) {
            snprintf(err, err_size, "failed to create destination dir: %s", g_strerror(errno));
        }
        return false;
    }

    g_autofree char *old_path = NULL;
    if (p) {
        PackInfo *prev = profile_find_pack(p, pack_name);
        if (prev && !prev->builtin && prev->source_path && *prev->source_path) {
            old_path = g_strdup(prev->source_path);
        }
    }

    g_autofree char *final_path =
        g_strdup_printf("%s%c%s.%s", dest_dir, G_DIR_SEPARATOR, pack_name, is_lua ? "lua" : "ini");
    if (!g_file_set_contents_full(final_path, content, -1, G_FILE_SET_CONTENTS_CONSISTENT, 0600,
                                  &gerr)) {
        if (err && err_size) {
            snprintf(err, err_size, "%s", gerr ? gerr->message : "failed to save addon");
        }
        return false;
    }
    // If migrating between packs/ and agents/ or between .ini and .lua, clean up the old path.
    if (old_path && !g_str_equal(old_path, final_path) &&
        g_file_test(old_path, G_FILE_TEST_IS_REGULAR)) {
        g_unlink(old_path);
    }
    if (p) {
        if (!profile_load_pack_file(p, final_path, err, err_size)) {
            return false;
        }
        if (p->active_agent && *p->active_agent &&
            g_ascii_strcasecmp(p->active_agent, "coding") != 0 &&
            g_ascii_strcasecmp(p->active_agent, "chat") != 0 &&
            g_ascii_strcasecmp(p->active_agent, "custom") != 0) {
            PackInfo *ap = profile_find_pack(p, p->active_agent);
            if (ap && !ap->builtin && ap->is_agent) {
                profile_set_agent(p, ap->name);
            }
        }
    }
    if (installed_name_out) {
        *installed_name_out = g_steal_pointer(&pack_name);
    }
    return true;
}

bool profile_install_pack_content(ProtocolProfile *p, const char *filename, const char *content,
                                  const char *workspace_root_or_null, char **installed_name_out,
                                  char *err, size_t err_size) {
    return install_content_internal(p, filename, content, workspace_root_or_null, false, false,
                                    installed_name_out, err, err_size);
}

bool profile_install_pack_only_content(ProtocolProfile *p, const char *filename, const char *content,
                                       const char *workspace_root_or_null,
                                       char **installed_name_out, char *err, size_t err_size) {
    return install_content_internal(p, filename, content, workspace_root_or_null, false, true,
                                    installed_name_out, err, err_size);
}

bool profile_install_agent_content(ProtocolProfile *p, const char *filename, const char *content,
                                   const char *workspace_root_or_null, char **installed_name_out,
                                   char *err, size_t err_size) {
    return install_content_internal(p, filename, content, workspace_root_or_null, true, false,
                                    installed_name_out, err, err_size);
}

bool profile_load_file(ProtocolProfile *p, const char *path, char *err, size_t err_size) {
    if (!p || !path || !*path) {
        if (err && err_size) {
            snprintf(err, err_size, "invalid profile path");
        }
        return false;
    }
    g_autoptr(GKeyFile) kf = g_key_file_new();
    g_autoptr(GError) gerr = NULL;
    if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, &gerr)) {
        if (err && err_size) {
            snprintf(err, err_size, "%s", gerr ? gerr->message : "failed to load profile");
        }
        return false;
    }
    if (g_key_file_has_group(kf, "profile")) {
        g_autofree char *agent = g_key_file_get_string(kf, "profile", "agent", NULL);
        if (agent && *agent) {
            profile_set_agent(p, agent);
        }
        g_autofree char *name = g_key_file_get_string(kf, "profile", "name", NULL);
        g_autofree char *role = g_key_file_get_string(kf, "profile", "role", NULL);
        profile_set_identity(p, name, role);
        g_autofree char *sprompt = g_key_file_get_string(kf, "profile", "system_prompt", NULL);
        bool rprompt = g_key_file_has_key(kf, "profile", "replace_prompt", NULL)
                           ? g_key_file_get_boolean(kf, "profile", "replace_prompt", NULL)
                           : p->replace_system_prompt;
        if (sprompt || g_key_file_has_key(kf, "profile", "replace_prompt", NULL)) {
            profile_set_system_prompt(p, sprompt, rprompt);
        }

        g_autofree char *packs = g_key_file_get_string(kf, "profile", "packs", NULL);
        if (packs) {
            bool ok = true;
            unsigned mask = profile_parse_pack_list(packs, &ok);
            if (!ok) {
                if (err && err_size) {
                    snprintf(err, err_size, "unknown pack in packs=%s", packs);
                }
                return false;
            }
            profile_set_packs(p, mask);
        }

        g_autofree char *memo = g_key_file_get_string(kf, "profile", "memo", NULL);
        if (memo) {
            if (g_str_equal(memo, "off")) {
                profile_set_memo(p, MEMO_OFF);
            } else if (g_str_equal(memo, "optional")) {
                profile_set_memo(p, MEMO_OPTIONAL);
            } else if (g_str_equal(memo, "required")) {
                profile_set_memo(p, MEMO_REQUIRED);
            }
        }
        if (g_key_file_has_key(kf, "profile", "status", NULL)) {
            profile_set_status(p, g_key_file_get_boolean(kf, "profile", "status", NULL));
        }
        if (g_key_file_has_key(kf, "profile", "say", NULL)) {
            bool say_on = g_key_file_get_boolean(kf, "profile", "say", NULL);
            bool req = g_key_file_has_key(kf, "profile", "require_final_say", NULL)
                           ? g_key_file_get_boolean(kf, "profile", "require_final_say", NULL)
                           : say_on;
            profile_set_say(p, say_on, req);
        } else if (g_key_file_has_key(kf, "profile", "require_final_say", NULL)) {
            profile_set_say(p, p->enable_say,
                            g_key_file_get_boolean(kf, "profile", "require_final_say", NULL));
        }
        if (g_key_file_has_key(kf, "profile", "todo", NULL)) {
            profile_set_todo(p, g_key_file_get_boolean(kf, "profile", "todo", NULL));
        }
        if (g_key_file_has_key(kf, "profile", "ask", NULL)) {
            profile_set_command_enabled(p, "ask",
                                        g_key_file_get_boolean(kf, "profile", "ask", NULL));
        }
        if (g_key_file_has_key(kf, "profile", "scratch", NULL)) {
            p->enable_scratch = g_key_file_get_boolean(kf, "profile", "scratch", NULL);
        }
        g_autofree char *vision = g_key_file_get_string(kf, "profile", "vision", NULL);
        if (vision) {
            if (g_str_equal(vision, "native")) {
                profile_set_vision(p, VISION_NATIVE);
            } else if (g_str_equal(vision, "proxy")) {
                profile_set_vision(p, VISION_PROXY);
            } else if (g_str_equal(vision, "none")) {
                profile_set_vision(p, VISION_NONE);
            }
        }
        g_autofree char *pm = g_key_file_get_string(kf, "profile", "parse", NULL);
        if (pm) {
            p->parse_mode = g_str_equal(pm, "strict") ? PARSE_STRICT : PARSE_LENIENT;
        }
        g_autofree char *disable = g_key_file_get_string(kf, "profile", "disable", NULL);
        if (disable) {
            g_auto(GStrv) parts = g_strsplit(disable, ",", -1);
            for (char **it = parts; *it; it++) {
                char *s = g_strstrip(*it);
                if (*s) {
                    profile_set_command_enabled(p, s, false);
                }
            }
        }
        g_autofree char *enable = g_key_file_get_string(kf, "profile", "enable", NULL);
        if (enable) {
            g_auto(GStrv) parts = g_strsplit(enable, ",", -1);
            for (char **it = parts; *it; it++) {
                char *s = g_strstrip(*it);
                if (*s) {
                    profile_set_command_enabled(p, s, true);
                }
            }
        }
    }
    // Custom packs declared inline: [pack.<name>]
    g_auto(GStrv) groups = g_key_file_get_groups(kf, NULL);
    for (char **g = groups; groups && *g; g++) {
        if (!g_str_has_prefix(*g, "pack.")) {
            continue;
        }
        const char *pname = *g + strlen("pack.");
        if (!*pname || !profile_valid_slug(pname)) {
            continue;
        }
        g_autofree char *desc = g_key_file_get_string(kf, *g, "description", NULL);
        g_autofree char *instr = g_key_file_get_string(kf, *g, "instructions", NULL);
        bool en = g_key_file_has_key(kf, *g, "enabled", NULL)
                      ? g_key_file_get_boolean(kf, *g, "enabled", NULL)
                      : true;
        profile_upsert_custom_pack(p, pname, desc ? desc : "", instr ? instr : "", en, NULL);
    }
    // Custom commands: [command.<name>]
    for (char **g = groups; groups && *g; g++) {
        if (!g_str_has_prefix(*g, "command.")) {
            continue;
        }
        const char *cname = *g + strlen("command.");
        if (!*cname || !profile_valid_slug(cname)) {
            continue;
        }
        g_autofree char *cpack = g_key_file_get_string(kf, *g, "pack", NULL);
        const char *pname = (cpack && *cpack) ? cpack : "custom";
        PackInfo *pk = profile_find_pack(p, pname);
        bool pen = pk ? pk->enabled : true;
        parse_command_group(kf, *g, cname, p, pname, pen);
    }
    return true;
}
