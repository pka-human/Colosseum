#include "ui.h"
#include "builder.h"
#include "mcp.h"
#include "tools.h"
#include <json-glib/json-glib.h>
#include <string.h>

typedef enum {
    ST_TAB_PACKS = 0,
    ST_TAB_AGENTS = 1,
    ST_TAB_SKILLS = 2,
    ST_TAB_MCP = 3,
    ST_TAB_COUNT = 4
} StudioTab;

typedef struct {
    StudioTab kind;
    char *name;
    char *desc;
    char *meta;
    char *badge;
    char *path;
    char *pack_name;
    bool enabled;
    bool active;
    bool builtin;
    bool editable;
    bool deletable;
    int forced_state; // +1 forced ON, -1 forced OFF, 0 toggleable
    int cmd_count;
    int cmd_enabled;
    int skill_count;
    bool is_agent;
    bool is_folder;
    bool mcp_http;
    bool mcp_connected;
    int mcp_tools;
} StudioCard;

static void studio_card_free(gpointer data) {
    StudioCard *c = data;
    if (!c) {
        return;
    }
    g_free(c->name);
    g_free(c->desc);
    g_free(c->meta);
    g_free(c->badge);
    g_free(c->path);
    g_free(c->pack_name);
    g_free(c);
}

typedef struct {
    GMutex lock;
    char *server_name;
    char *root_path;
    GThread *thread;
    volatile gint finished;
    bool ok;
    char *result_summary;
} McpTestJob;

typedef struct {
    GMutex lock;
    GThread *thread;
    guint session_id;
    volatile gint cancel;
    volatile gint finished;
    ColoConfig *cfg_copy;
    ProtocolProfile *prof_copy;
    char *workspace_root;
    StudioKind kind;
    bool prefer_ini;
    char *filename;
    char *code;
    char *prompt;
    GPtrArray *history_copy;
    char *live_status;
    bool draft_dirty;
    char *live_code;
    StudioValidation *live_validation;
    StudioAiResult *result;
} StudioAiJob;

typedef struct {
    char *code;
    char *filename;
    bool prefer_ini;
    bool dirty;
    guint ai_log_len;
    char *prompt;
} StudioAiUndo;

static void studio_ai_undo_free(gpointer data) {
    StudioAiUndo *u = data;
    if (!u) {
        return;
    }
    g_free(u->code);
    g_free(u->filename);
    g_free(u->prompt);
    g_free(u);
}

struct StudioState {
    StudioTab tab;
    int sel;
    int scroll_row;
    int cols;
    int last_cols;
    GPtrArray *cards; // StudioCard*
    char *status_msg;
    bool status_err;
    // Pack command drill-down inside STUDIO
    char *drill_pack;
    int drill_sel;
    // Delete confirmation
    char *pending_del_name;
    char *pending_del_scope;
    StudioTab pending_del_tab;
    // Async MCP test job
    McpTestJob *mcp_job;
    // Fullscreen Editor state
    StudioKind ed_kind;
    bool ed_prefer_ini;
    bool ed_workspace_scope;
    bool ed_readonly_view;
    bool ed_follow_cursor;
    guint ed_session_id;
    bool ed_dirty;
    bool ed_confirm_discard;
    bool ed_editing_filename;
    char *ed_orig_name;
    GString *ed_filename;
    size_t ed_filename_cursor;
    GString *ed_buf;
    size_t ed_cursor;
    int ed_scroll_y;
    int ed_scroll_x;
    int ed_vis_lines;
    int ed_code_x;
    int ed_code_y;
    int ed_code_w;
    int ed_gutter_w;
    StudioValidation *ed_val;
    // Editor AI builder split pane
    bool ai_open;
    bool ai_focus;
    GString *ai_input;
    size_t ai_cursor;
    GPtrArray *ai_log; // char* ("You: ...", "AI: ...", "Err: ...")
    int ai_log_scroll;
    int ai_log_prev_len;
    int ai_log_max_scroll;
    GPtrArray *ai_undo; // StudioAiUndo*
    StudioAiJob *ai_job;
    char *ed_banner;
    bool ed_banner_err;
};

static const char *const BUILTIN_SKILL_PACKS[][2] = {
    {"subagents", "design-review"},
    {"skills", "colosseum-authoring"},
    {"exec", "lua-runtime"},
    {"browser", "browser"},
};

static void mcp_job_free(McpTestJob *j) {
    if (!j) {
        return;
    }
    if (j->thread) {
        g_thread_join(j->thread);
    }
    g_mutex_clear(&j->lock);
    g_free(j->server_name);
    g_free(j->root_path);
    g_free(j->result_summary);
    g_free(j);
}

static void cfg_copy_free(ColoConfig *c) {
    if (!c) {
        return;
    }
    g_free(c->provider_kind);
    g_free(c->base_url);
    g_free(c->api_key);
    g_free(c->model);
    g_free(c->model_explore);
    g_free(c->model_work);
    g_free(c->model_review);
    g_free(c->model_title);
    g_free(c->gladius_bin);
    g_free(c->gladius_account);
    g_free(c->user_agent);
    g_free(c->effort);
    g_free(c->active_provider);
    g_free(c);
}

static ColoConfig *cfg_copy_snapshot(const ColoConfig *src) {
    if (!src) {
        return NULL;
    }
    ColoConfig *c = g_new0(ColoConfig, 1);
    c->provider_kind = g_strdup(src->provider_kind);
    c->base_url = g_strdup(src->base_url);
    c->api_key = g_strdup(src->api_key);
    c->model = g_strdup(src->model);
    c->model_explore = g_strdup(src->model_explore);
    c->model_work = g_strdup(src->model_work);
    c->model_review = g_strdup(src->model_review);
    c->model_title = g_strdup(src->model_title);
    c->gladius_bin = g_strdup(src->gladius_bin);
    c->gladius_account = g_strdup(src->gladius_account);
    c->gladius_auto_start = src->gladius_auto_start;
    const char *ua = config_effective_user_agent(src);
    c->user_agent = g_strdup(ua ? ua : "");
    c->effort = g_strdup(src->effort ? src->effort : "medium");
    c->context_window = src->context_window;
    c->context_window_manual = src->context_window_manual;
    c->max_tokens = src->max_tokens;
    c->use_primer = src->use_primer;
    c->memo_protocol = src->memo_protocol;
    c->active_provider = g_strdup("");
    return c;
}

static void ai_job_free(StudioAiJob *j) {
    if (!j) {
        return;
    }
    g_atomic_int_set(&j->cancel, 1);
    if (j->thread) {
        g_thread_join(j->thread);
    }
    g_mutex_clear(&j->lock);
    cfg_copy_free(j->cfg_copy);
    if (j->prof_copy) {
        profile_free(j->prof_copy);
    }
    g_free(j->workspace_root);
    g_free(j->filename);
    g_free(j->code);
    g_free(j->prompt);
    if (j->history_copy) {
        g_ptr_array_unref(j->history_copy);
    }
    g_free(j->live_status);
    g_free(j->live_code);
    studio_validation_free(j->live_validation);
    studio_ai_result_free(j->result);
    g_free(j);
}

static void studio_set_status(StudioState *st, const char *msg, bool err) {
    char *copy = g_strdup(msg);
    g_free(st->status_msg);
    st->status_msg = copy;
    st->status_err = err;
}

static void editor_set_banner(StudioState *st, const char *msg, bool err) {
    char *copy = g_strdup(msg);
    g_free(st->ed_banner);
    st->ed_banner = copy;
    st->ed_banner_err = err;
}

void studio_init(UI *u) {
    if (!u || u->studio) {
        return;
    }
    StudioState *st = g_new0(StudioState, 1);
    st->cards = g_ptr_array_new_with_free_func(studio_card_free);
    st->ed_filename = g_string_new("my-pack.lua");
    st->ed_buf = g_string_new(NULL);
    st->ai_input = g_string_new(NULL);
    st->ai_log = g_ptr_array_new_with_free_func(g_free);
    st->ai_undo = g_ptr_array_new_with_free_func(studio_ai_undo_free);
    st->cols = 2;
    u->studio = st;
}

void studio_free(UI *u) {
    if (!u || !u->studio) {
        return;
    }
    StudioState *st = u->studio;
    mcp_job_free(st->mcp_job);
    ai_job_free(st->ai_job);
    g_ptr_array_unref(st->cards);
    g_free(st->status_msg);
    g_free(st->drill_pack);
    g_free(st->pending_del_name);
    g_free(st->pending_del_scope);
    g_free(st->ed_orig_name);
    g_string_free(st->ed_filename, true);
    g_string_free(st->ed_buf, true);
    studio_validation_free(st->ed_val);
    g_string_free(st->ai_input, true);
    g_ptr_array_unref(st->ai_log);
    g_ptr_array_unref(st->ai_undo);
    g_free(st->ed_banner);
    g_free(st);
    u->studio = NULL;
}

bool studio_is_busy(const UI *u) {
    if (!u || !u->studio) {
        return false;
    }
    return u->studio->mcp_job != NULL || u->studio->ai_job != NULL;
}

static StudioKind tab_to_kind(StudioTab tab) {
    switch (tab) {
    case ST_TAB_PACKS: return STUDIO_KIND_PACK;
    case ST_TAB_AGENTS: return STUDIO_KIND_AGENT;
    case ST_TAB_SKILLS: return STUDIO_KIND_SKILL;
    case ST_TAB_MCP: return STUDIO_KIND_MCP;
    default: return STUDIO_KIND_PACK;
    }
}

static const char *kind_label(StudioKind k) {
    switch (k) {
    case STUDIO_KIND_PACK: return "Pack";
    case STUDIO_KIND_AGENT: return "Agent";
    case STUDIO_KIND_SKILL: return "Skill";
    case STUDIO_KIND_MCP: return "MCP";
    default: return "File";
    }
}

static const char *editor_lang(const StudioState *st) {
    if (st->ed_kind == STUDIO_KIND_SKILL) return "md";
    if (st->ed_kind == STUDIO_KIND_MCP) return "json";
    if (st->ed_filename && g_str_has_suffix(st->ed_filename->str, ".ini")) return "ini";
    if (st->ed_prefer_ini) return "ini";
    return "lua";
}

static void studio_rebuild_cards(UI *u) {
    StudioState *st = u->studio;
    if (!st) {
        return;
    }
    g_ptr_array_set_size(st->cards, 0);
    ProtocolProfile *prof = u->agent ? u->agent->profile : NULL;
    const char *root = u->session ? u->session->path : NULL;

    if (st->tab == ST_TAB_PACKS && prof && prof->packs) {
        for (guint i = 0; i < prof->packs->len; i++) {
            const PackInfo *pk = prof->packs->pdata[i];
            if (!pk->builtin && pk->is_agent) {
                continue;
            }
            StudioCard *c = g_new0(StudioCard, 1);
            c->kind = ST_TAB_PACKS;
            c->name = g_strdup(pk->name);
            c->desc = g_strdup(pk->description && *pk->description ? pk->description : "Command pack");
            c->path = g_strdup(pk->source_path);
            c->enabled = pk->enabled;
            c->builtin = pk->builtin;
            c->editable = !pk->builtin && pk->source_path && *pk->source_path;
            c->deletable = !pk->builtin;
            c->forced_state = profile_pack_forced_state(prof, pk->name);
            for (guint ci = 0; prof->commands && ci < prof->commands->len; ci++) {
                const CommandSpec *cs = prof->commands->pdata[ci];
                if (cs->pack_name && g_ascii_strcasecmp(cs->pack_name, pk->name) == 0 &&
                    !g_str_equal(cs->name, "report")) {
                    c->cmd_count++;
                    if (cs->enabled) c->cmd_enabled++;
                }
            }
            for (guint si = 0; prof->addon_skills && si < prof->addon_skills->len; si++) {
                const AddonSkill *sk = prof->addon_skills->pdata[si];
                if (sk->pack_name && g_ascii_strcasecmp(sk->pack_name, pk->name) == 0) {
                    c->skill_count++;
                }
            }
            if (pk->builtin) {
                for (size_t bi = 0; bi < G_N_ELEMENTS(BUILTIN_SKILL_PACKS); bi++) {
                    if (g_ascii_strcasecmp(pk->name, BUILTIN_SKILL_PACKS[bi][0]) == 0) {
                        c->skill_count++;
                    }
                }
            }
            if (c->forced_state > 0) {
                c->badge = g_strdup("LOCK+");
            } else if (c->forced_state < 0) {
                c->badge = g_strdup("LOCK-");
            } else {
                c->badge = g_strdup(pk->builtin ? "built-in" : "custom");
            }
            if (c->skill_count > 0) {
                c->meta = g_strdup_printf("%d/%d cmds · %d skill%s", c->cmd_enabled, c->cmd_count,
                                          c->skill_count, c->skill_count == 1 ? "" : "s");
            } else {
                c->meta = g_strdup_printf("%d/%d cmds", c->cmd_enabled, c->cmd_count);
            }
            g_ptr_array_add(st->cards, c);
        }
    } else if (st->tab == ST_TAB_AGENTS && prof) {
        const char *cur_agent =
            (prof->active_agent && *prof->active_agent) ? prof->active_agent : "coding";
        static const struct {
            const char *name;
            const char *desc;
            const char *meta;
        } builtins[] = {
            {"coding", "Default Colosseum coding harness with full protocol & packs.",
             "built-in · full tools"},
            {"chat", "Pure LLM conversation: zero &-protocol, zero tools.",
             "built-in · plain chat"},
            {"custom", "Custom identity, prompt, and pack toggles.",
             "built-in · user-configured"},
        };
        for (size_t i = 0; i < G_N_ELEMENTS(builtins); i++) {
            StudioCard *c = g_new0(StudioCard, 1);
            c->kind = ST_TAB_AGENTS;
            c->name = g_strdup(builtins[i].name);
            c->desc = g_strdup(builtins[i].desc);
            c->meta = g_strdup(builtins[i].meta);
            c->badge = g_strdup("built-in");
            c->builtin = true;
            c->active = g_ascii_strcasecmp(cur_agent, builtins[i].name) == 0;
            c->enabled = c->active;
            g_ptr_array_add(st->cards, c);
        }
        for (guint i = 0; prof->packs && i < prof->packs->len; i++) {
            const PackInfo *pk = prof->packs->pdata[i];
            if (pk->builtin || !pk->is_agent) {
                continue;
            }
            StudioCard *c = g_new0(StudioCard, 1);
            c->kind = ST_TAB_AGENTS;
            c->name = g_strdup(pk->name);
            c->desc = g_strdup(pk->description && *pk->description
                                   ? pk->description
                                   : (pk->role_description ? pk->role_description : "Custom agent"));
            c->path = g_strdup(pk->source_path);
            c->badge = g_strdup("agent");
            c->is_agent = true;
            c->active = g_ascii_strcasecmp(cur_agent, pk->name) == 0;
            c->enabled = c->active;
            c->editable = pk->source_path && *pk->source_path;
            c->deletable = true;
            GString *m = g_string_new(pk->agent_name && *pk->agent_name ? pk->agent_name : "custom");
            if (pk->force_enable_packs && *pk->force_enable_packs) {
                g_string_append_printf(m, " · +%s", pk->force_enable_packs);
            }
            if (pk->force_disable_packs && *pk->force_disable_packs) {
                g_string_append_printf(m, " · -%s", pk->force_disable_packs);
            }
            c->meta = g_string_free(m, false);
            g_ptr_array_add(st->cards, c);
        }
    } else if (st->tab == ST_TAB_SKILLS) {
        g_autoptr(GPtrArray) sks = tools_collect_skills(root, prof);
        for (guint i = 0; sks && i < sks->len; i++) {
            const SkillInfo *sk = sks->pdata[i];
            StudioCard *c = g_new0(StudioCard, 1);
            c->kind = ST_TAB_SKILLS;
            c->name = g_strdup(sk->name);
            c->desc = g_strdup(sk->description && *sk->description ? sk->description : "Skill");
            c->path = g_strdup(sk->path);
            c->pack_name = g_strdup(sk->pack_name);
            c->is_folder = sk->is_folder;
            bool is_disk = sk->source &&
                           (g_str_equal(sk->source, "global") || g_str_equal(sk->source, "workspace"));
            c->builtin = !is_disk;
            c->editable = is_disk;
            c->deletable = is_disk;
            c->enabled = true;
            if (is_disk) {
                c->badge = g_strdup(sk->source);
            } else if (sk->pack_name && *sk->pack_name) {
                c->badge = g_strdup_printf("%s·%s", sk->source ? sk->source : "builtin", sk->pack_name);
            } else {
                c->badge = g_strdup(sk->source ? sk->source : "builtin");
            }
            c->meta = g_strdup_printf("&skill %s · %.1f KB", sk->name,
                                      (double)sk->size_bytes / 1024.0);
            g_ptr_array_add(st->cards, c);
        }
    } else if (st->tab == ST_TAB_MCP) {
        g_autoptr(GPtrArray) srvs = mcp_snapshot_servers();
        for (guint i = 0; srvs && i < srvs->len; i++) {
            const McpServerInfo *m = srvs->pdata[i];
            StudioCard *c = g_new0(StudioCard, 1);
            c->kind = ST_TAB_MCP;
            c->name = g_strdup(m->name);
            c->enabled = m->enabled;
            c->mcp_http = (m->transport == MCP_TRANSPORT_HTTP);
            c->mcp_connected = m->connected;
            c->mcp_tools = m->tool_count;
            c->editable = true;
            c->deletable = true;
            c->path = g_strdup(m->source_path);
            c->badge = g_strdup_printf("%s·%s", c->mcp_http ? "http" : "stdio",
                                       m->from_workspace ? "ws" : "global");
            const char *target = c->mcp_http ? (m->url ? m->url : "")
                                             : (m->command ? m->command : "");
            if (m->last_error && *m->last_error) {
                c->desc = g_strdup_printf("ERR: %s", m->last_error);
            } else if (m->description && *m->description) {
                c->desc = g_strdup(m->description);
            } else {
                c->desc = g_strdup(target);
            }
            c->meta = m->connected
                          ? g_strdup_printf("%d tools · %s", m->tool_count, target)
                          : g_strdup_printf("%s · %s", m->enabled ? "enabled" : "disabled", target);
            g_ptr_array_add(st->cards, c);
        }
    }

    if (st->cards->len == 0) {
        st->sel = 0;
        st->scroll_row = 0;
    } else if (st->sel >= (int)st->cards->len) {
        st->sel = (int)st->cards->len - 1;
    } else if (st->sel < 0) {
        st->sel = 0;
    }
}

void studio_open(UI *u, int tab) {
    if (!u) {
        return;
    }
    if (!u->studio) {
        studio_init(u);
    }
    StudioState *st = u->studio;
    StudioTab next_tab = (StudioTab)CLAMP(tab, 0, ST_TAB_COUNT - 1);
    if (u->page != STUDIO || st->tab != next_tab) {
        studio_set_status(st, NULL, false);
    }
    st->tab = next_tab;
    st->sel = 0;
    st->scroll_row = 0;
    g_clear_pointer(&st->drill_pack, g_free);
    g_clear_pointer(&st->pending_del_name, g_free);
    g_clear_pointer(&st->pending_del_scope, g_free);
    studio_rebuild_cards(u);
    ui_open_page(u, STUDIO);
    u->dirty = true;
}

static void editor_revalidate(StudioState *st) {
    studio_validation_free(st->ed_val);
    st->ed_val = studio_validate_draft(st->ed_kind, st->ed_prefer_ini,
                                       st->ed_filename->str, st->ed_buf->str);
}

static void editor_leave(UI *u) {
    StudioState *st = u ? u->studio : NULL;
    if (!st) {
        return;
    }
    st->ed_session_id++;
    if (st->ai_job) {
        g_atomic_int_set(&st->ai_job->cancel, 1);
    }
}

static void editor_open_content(UI *u, StudioKind kind, bool prefer_ini, bool ws_scope,
                                const char *orig_name, const char *filename, const char *code,
                                bool readonly_view) {
    StudioState *st = u->studio;
    editor_leave(u);
    st->ed_follow_cursor = true;
    st->ed_kind = kind;
    st->ed_prefer_ini = prefer_ini;
    st->ed_workspace_scope = ws_scope;
    st->ed_readonly_view = readonly_view;
    st->ed_dirty = false;
    st->ed_confirm_discard = false;
    st->ed_editing_filename = false;
    g_free(st->ed_orig_name);
    st->ed_orig_name = g_strdup(orig_name);
    g_string_assign(st->ed_filename, filename && *filename ? filename : "draft");
    st->ed_filename_cursor = st->ed_filename->len;
    g_autofree char *valid_code = code ? g_utf8_make_valid(code, -1) : g_strdup("");
    g_string_assign(st->ed_buf, valid_code);
    st->ed_cursor = 0;
    st->ed_scroll_y = 0;
    st->ed_scroll_x = 0;
    st->ai_open = !readonly_view && (code == NULL || !*code || !orig_name);
    st->ai_focus = false;
    g_string_truncate(st->ai_input, 0);
    st->ai_cursor = 0;
    g_ptr_array_set_size(st->ai_log, 0);
    g_ptr_array_set_size(st->ai_undo, 0);
    st->ai_log_scroll = 0;
    st->ai_log_prev_len = 0;
    st->ai_log_max_scroll = 0;
    editor_set_banner(st, NULL, false);
    editor_revalidate(st);
    ui_open_page(u, EDITOR);
    u->dirty = true;
}

void studio_open_editor_new(UI *u, int tab) {
    if (!u) {
        return;
    }
    if (!u->studio) {
        studio_init(u);
    }
    StudioTab t = (StudioTab)CLAMP(tab, 0, ST_TAB_COUNT - 1);
    u->studio->tab = t;
    StudioKind k = tab_to_kind(t);
    bool prefer_ini = false;
    g_autofree char *fn = NULL;
    g_autofree char *tpl = studio_template_for(k, prefer_ini, &fn);
    editor_open_content(u, k, prefer_ini, false, NULL, fn, tpl, false);
}

static char *mcp_server_to_json(const McpServerInfo *m) {
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "mcpServers");
    json_builder_begin_object(b);
    json_builder_set_member_name(b, m->name ? m->name : "server");
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "enabled");
    json_builder_add_boolean_value(b, m->enabled);
    if (m->transport == MCP_TRANSPORT_HTTP) {
        json_builder_set_member_name(b, "url");
        json_builder_add_string_value(b, m->url ? m->url : "");
    } else {
        json_builder_set_member_name(b, "command");
        json_builder_add_string_value(b, m->command ? m->command : "");
        if (m->args && m->args->len > 0) {
            json_builder_set_member_name(b, "args");
            json_builder_begin_array(b);
            for (guint i = 0; i < m->args->len; i++) {
                json_builder_add_string_value(b, m->args->pdata[i]);
            }
            json_builder_end_array(b);
        }
    }
    if (m->env && g_hash_table_size(m->env) > 0) {
        json_builder_set_member_name(b, "env");
        json_builder_begin_object(b);
        GHashTableIter it;
        gpointer k, v;
        g_hash_table_iter_init(&it, m->env);
        while (g_hash_table_iter_next(&it, &k, &v)) {
            json_builder_set_member_name(b, k);
            json_builder_add_string_value(b, v);
        }
        json_builder_end_object(b);
    }
    if (m->headers && g_hash_table_size(m->headers) > 0) {
        json_builder_set_member_name(b, "headers");
        json_builder_begin_object(b);
        GHashTableIter it;
        gpointer k, v;
        g_hash_table_iter_init(&it, m->headers);
        while (g_hash_table_iter_next(&it, &k, &v)) {
            json_builder_set_member_name(b, k);
            json_builder_add_string_value(b, v);
        }
        json_builder_end_object(b);
    }
    json_builder_end_object(b);
    json_builder_end_object(b);
    json_builder_end_object(b);
    g_autoptr(JsonGenerator) g = json_generator_new();
    json_generator_set_pretty(g, TRUE);
    g_autoptr(JsonNode) r = json_builder_get_root(b);
    json_generator_set_root(g, r);
    return json_generator_to_data(g, NULL);
}

static void studio_edit_card(UI *u, int idx) {
    StudioState *st = u->studio;
    if (!st || idx < 0 || idx >= (int)st->cards->len) {
        return;
    }
    const StudioCard *c = st->cards->pdata[idx];
    const char *root = u->session ? u->session->path : NULL;

    if (c->kind == ST_TAB_PACKS || c->kind == ST_TAB_AGENTS) {
        if (!c->editable || !c->path || !*c->path) {
            studio_set_status(st, "Built-in items are read-only — press N to create a custom one.", false);
            return;
        }
        g_autofree char *data = NULL;
        gsize dlen = 0;
        if (!g_file_get_contents(c->path, &data, &dlen, NULL)) {
            studio_set_status(st, "Failed to read file from disk.", true);
            return;
        }
        g_autofree char *valid_data = data ? g_utf8_make_valid(data, (gssize)dlen) : g_strdup("");
        g_autofree char *base = g_path_get_basename(c->path);
        bool is_ini = g_str_has_suffix(base, ".ini");
        bool ws = strstr(c->path, ".colosseum") != NULL;
        editor_open_content(u, c->kind == ST_TAB_AGENTS ? STUDIO_KIND_AGENT : STUDIO_KIND_PACK,
                            is_ini, ws, c->name, base, valid_data, false);
        return;
    }

    if (c->kind == ST_TAB_SKILLS) {
        if (!c->builtin) {
            g_autofree char *content = NULL;
            g_autofree char *spath = NULL;
            g_autofree char *src = NULL;
            char err[256] = {0};
            if (!tools_read_skill_source(root, c->name, c->badge, &content, &spath, &src, err,
                                         sizeof err)) {
                studio_set_status(st, err[0] ? err : "Failed to read skill", true);
                return;
            }
            bool ws = src && g_str_equal(src, "workspace");
            g_autofree char *fn = g_strdup_printf("%s.md", c->name);
            editor_open_content(u, STUDIO_KIND_SKILL, false, ws, c->name, fn, content, false);
            return;
        }
        // Built-in or addon skill: open strictly read-only (no AI builder, no saving).
        if (u->work) {
            studio_set_status(st, "Stop the current turn before inspecting skills.", true);
            return;
        }
        if (!u->agent || !u->agent->tools || !u->agent->profile) {
            studio_set_status(st, "Agent tools unavailable — cannot load skill.", true);
            return;
        }
        const char *k = NULL;
        Block b = {.name = "skill", .argument = c->name, .body = g_string_new("")};
        g_autofree char *txt = tool_execute_with_profile(u->agent->tools, u->agent->profile, &b, &k);
        g_string_free(b.body, true);
        const char *body = txt ? strchr(txt, '\n') : NULL;
        g_autofree char *md = g_strdup_printf(
            "---\nname: %s\ndescription: %s\n---\n\n%s\n", c->name, c->desc ? c->desc : "Skill",
            body ? body + 1 : (txt ? txt : ""));
        g_autofree char *fn = g_strdup_printf("%s.md", c->name);
        editor_open_content(u, STUDIO_KIND_SKILL, false, false, c->name, fn, md, true);
        editor_set_banner(st, "Read-only built-in/addon skill — press Esc to close (N in Studio to create a custom skill).", false);
        return;
    }

    if (c->kind == ST_TAB_MCP) {
        g_autoptr(GPtrArray) srvs = mcp_snapshot_servers();
        for (guint i = 0; srvs && i < srvs->len; i++) {
            const McpServerInfo *m = srvs->pdata[i];
            if (g_ascii_strcasecmp(m->name, c->name) == 0) {
                g_autofree char *json = mcp_server_to_json(m);
                editor_open_content(u, STUDIO_KIND_MCP, false, m->from_workspace, m->name,
                                    "mcp.json", json, false);
                return;
            }
        }
    }
}

static gpointer mcp_test_thread_fn(gpointer data) {
    McpTestJob *j = data;
    bool ok = false;
    g_autofree char *json = mcp_test_server_json(j->server_name, j->root_path, &ok);
    g_autofree char *summary = NULL;
    if (json && *json) {
        g_autoptr(JsonParser) p = json_parser_new();
        if (json_parser_load_from_data(p, json, -1, NULL)) {
            JsonNode *root = json_parser_get_root(p);
            if (root && JSON_NODE_HOLDS_OBJECT(root)) {
                JsonObject *o = json_node_get_object(root);
                if (ok && json_object_has_member(o, "tools") &&
                    JSON_NODE_HOLDS_ARRAY(json_object_get_member(o, "tools"))) {
                    JsonArray *arr = json_object_get_array_member(o, "tools");
                    guint n = json_array_get_length(arr);
                    GString *s = g_string_new(NULL);
                    g_string_append_printf(s, "MCP '%s': OK · %u tool%s", j->server_name, n,
                                           n == 1 ? "" : "s");
                    for (guint i = 0; i < MIN(n, 6u); i++) {
                        JsonObject *to = json_array_get_object_element(arr, i);
                        const char *tn = to && json_object_has_member(to, "name")
                                             ? json_object_get_string_member(to, "name")
                                             : NULL;
                        if (tn) {
                            g_string_append_printf(s, "%s%s", i == 0 ? " (" : ", ", tn);
                        }
                    }
                    if (n > 0) g_string_append(s, n > 6 ? ", …)" : ")");
                    summary = g_string_free(s, false);
                } else if (json_object_has_member(o, "error")) {
                    summary = g_strdup_printf("MCP '%s' failed: %s", j->server_name,
                                              json_object_get_string_member(o, "error"));
                }
            }
        }
    }
    g_mutex_lock(&j->lock);
    j->ok = ok;
    j->result_summary = summary ? g_steal_pointer(&summary)
                                : g_strdup_printf("MCP '%s': %s", j->server_name,
                                                  ok ? "connected" : "failed");
    g_mutex_unlock(&j->lock);
    g_atomic_int_set(&j->finished, 1);
    return NULL;
}

static void studio_start_mcp_test(UI *u, int idx) {
    StudioState *st = u->studio;
    if (!st || st->mcp_job || idx < 0 || idx >= (int)st->cards->len) {
        return;
    }
    const StudioCard *c = st->cards->pdata[idx];
    if (c->kind != ST_TAB_MCP) {
        return;
    }
    McpTestJob *j = g_new0(McpTestJob, 1);
    g_mutex_init(&j->lock);
    j->server_name = g_strdup(c->name);
    j->root_path = g_strdup(u->session ? u->session->path : ".");
    j->thread = g_thread_new("colo-mcp-test", mcp_test_thread_fn, j);
    st->mcp_job = j;
    g_autofree char *msg = g_strdup_printf("Testing MCP '%s'…", c->name);
    studio_set_status(st, msg, false);
    u->dirty = true;
}

static void studio_primary_action(UI *u, int idx) {
    StudioState *st = u->studio;
    if (!st || idx < 0 || idx >= (int)st->cards->len) {
        return;
    }
    if (u->work) {
        studio_set_status(st, "Stop the current turn before changing packs, agents, or MCP.", true);
        u->dirty = true;
        return;
    }
    const StudioCard *c = st->cards->pdata[idx];
    StudioTab kind = c->kind;
    int forced_state = c->forced_state;
    bool was_enabled = c->enabled;
    g_autofree char *card_name = g_strdup(c->name ? c->name : "");
    c = NULL; // studio_rebuild_cards() frees st->cards and all StudioCard pointers.
    ProtocolProfile *prof = u->agent ? u->agent->profile : NULL;

    if (kind == ST_TAB_PACKS && prof) {
        if (forced_state != 0) {
            studio_set_status(st,
                              forced_state > 0
                                  ? "Pack is forced ON by active agent."
                                  : "Pack is forced OFF by active agent.",
                              false);
            return;
        }
        PackInfo *pk = profile_find_pack(prof, card_name);
        if (!pk) return;
        bool next_en = !pk->enabled;
        profile_set_pack_enabled(prof, pk->name, next_en);
        agent_refresh_system_prompt(u->agent);
        if (pk->builtin) {
            if (!config_is_gladius(u->config) || !g_str_equal(pk->name, "vision") || next_en) {
                config_set_pack_disabled(u->config, pk->name, !next_en);
                config_save(u->config, NULL);
            }
        } else if (pk->source_path && *pk->source_path) {
            char serr[128] = {0};
            profile_save_pack_file(prof, pk->name, pk->source_path, serr, sizeof serr);
        }
        studio_rebuild_cards(u);
        g_autofree char *msg =
            g_strdup_printf("Pack '%s' %s.", card_name, next_en ? "enabled" : "disabled");
        studio_set_status(st, msg, false);
        u->dirty = true;
        return;
    }

    if (kind == ST_TAB_AGENTS && prof) {
        bool prev_plain = prof->plain_chat;
        if (!profile_set_agent(prof, card_name)) {
            studio_set_status(st, "Failed to activate agent.", true);
            return;
        }
        if (u->config) {
            config_set_active_agent(u->config, prof->active_agent);
            if (g_str_equal(prof->active_agent, "coding")) {
                config_set_agent_identity(u->config, "", "");
                config_set_system_prompt(u->config, "", false);
                config_set_disabled_packs(u->config, "");
                config_set_disabled_commands(u->config, "");
                config_set_enabled_commands(u->config, "");
                if (config_is_gladius(u->config)) {
                    profile_set_pack_enabled(prof, "vision", false);
                }
            }
            config_save(u->config, NULL);
        }
        if (prev_plain != prof->plain_chat && !u->work) {
            agent_rebuild_from_session(u->agent);
        } else {
            agent_refresh_system_prompt(u->agent);
        }
        studio_rebuild_cards(u);
        g_autofree char *msg = g_strdup_printf("Activated agent '%s'.", prof->active_agent);
        studio_set_status(st, msg, false);
        u->dirty = true;
        return;
    }

    if (kind == ST_TAB_SKILLS) {
        studio_edit_card(u, idx);
        return;
    }

    if (kind == ST_TAB_MCP) {
        char merr[256] = {0};
        bool next_en = !was_enabled;
        if (mcp_set_enabled(card_name, next_en, merr, sizeof merr)) {
            agent_refresh_system_prompt(u->agent);
            studio_rebuild_cards(u);
            g_autofree char *msg =
                g_strdup_printf("MCP '%s' %s.", card_name, next_en ? "enabled" : "disabled");
            studio_set_status(st, msg, false);
        } else {
            studio_set_status(st, merr[0] ? merr : "Failed to toggle MCP server.", true);
        }
        u->dirty = true;
    }
}

static void studio_reload(UI *u) {
    StudioState *st = u->studio;
    if (u->work) {
        studio_set_status(st, "Stop the current turn before reloading Studio items.", true);
        u->dirty = true;
        return;
    }
    const char *root = u->session ? u->session->path : ".";
    if (st->tab == ST_TAB_MCP) {
        int n = mcp_reload(root);
        agent_refresh_system_prompt(u->agent);
        g_autofree char *msg = g_strdup_printf("Reloaded %d MCP server(s).", n);
        studio_set_status(st, msg, false);
    } else if (st->tab == ST_TAB_SKILLS) {
        studio_set_status(st, "Reloaded skills list.", false);
    } else if (u->agent && u->agent->profile) {
        profile_load_default_packs(u->agent->profile, root);
        agent_refresh_system_prompt(u->agent);
        studio_set_status(st, "Reloaded custom packs & agents from disk.", false);
    }
    g_clear_pointer(&st->drill_pack, g_free);
    studio_rebuild_cards(u);
    u->dirty = true;
}

static void studio_confirm_delete(UI *u) {
    StudioState *st = u->studio;
    if (!st->pending_del_name) {
        return;
    }
    if (u->work) {
        studio_set_status(st, "Stop the current turn before deleting Studio items.", true);
        u->dirty = true;
        return;
    }
    g_autofree char *name = g_steal_pointer(&st->pending_del_name);
    g_autofree char *scope = g_steal_pointer(&st->pending_del_scope);
    StudioTab tab = st->pending_del_tab;
    char err[256] = {0};
    bool ok = false;
    if (tab == ST_TAB_PACKS || tab == ST_TAB_AGENTS) {
        ok = u->agent && u->agent->profile &&
             profile_delete_custom_pack(u->agent->profile, name, true, err, sizeof err);
        if (ok) agent_refresh_system_prompt(u->agent);
    } else if (tab == ST_TAB_SKILLS) {
        ok = tools_delete_skill(u->session ? u->session->path : NULL, name, scope, err, sizeof err);
    } else if (tab == ST_TAB_MCP) {
        ok = mcp_delete_server(name, err, sizeof err);
        if (ok) agent_refresh_system_prompt(u->agent);
    }
    studio_rebuild_cards(u);
    if (ok) {
        g_autofree char *msg = g_strdup_printf("Deleted '%s'.", name);
        studio_set_status(st, msg, false);
    } else {
        studio_set_status(st, err[0] ? err : "Delete failed.", true);
    }
    u->dirty = true;
}

// ---------- Studio AI Builder Background Thread ----------

static void ai_cb_status(const char *text, void *ud) {
    StudioAiJob *j = ud;
    g_mutex_lock(&j->lock);
    g_free(j->live_status);
    j->live_status = g_strdup(text ? text : "Thinking…");
    g_mutex_unlock(&j->lock);
}

static void ai_cb_draft(const StudioValidation *v, const char *code, void *ud) {
    StudioAiJob *j = ud;
    g_mutex_lock(&j->lock);
    g_free(j->live_code);
    j->live_code = g_strdup(code ? code : "");
    studio_validation_free(j->live_validation);
    j->live_validation = studio_validation_copy(v);
    j->draft_dirty = true;
    g_mutex_unlock(&j->lock);
}

static bool ai_cb_cancel(void *ud) {
    StudioAiJob *j = ud;
    return g_atomic_int_get(&j->cancel) != 0;
}

static gpointer ai_job_thread_fn(gpointer data) {
    StudioAiJob *j = data;
    StudioAiCallbacks cb = {
        .on_status = ai_cb_status,
        .on_draft = ai_cb_draft,
        .should_cancel = ai_cb_cancel,
        .userdata = j,
    };
    j->result = studio_ai_build(j->cfg_copy, j->prof_copy, j->workspace_root, j->kind,
                                j->prefer_ini, j->filename, j->code, j->prompt, j->history_copy,
                                &cb);
    g_atomic_int_set(&j->finished, 1);
    return NULL;
}

static void editor_start_ai_build(UI *u) {
    StudioState *st = u->studio;
    if (!st || st->ed_readonly_view || st->ai_job) {
        return;
    }
    if (u->work) {
        editor_set_banner(st, "Stop the current turn before running AI Builder.", true);
        u->dirty = true;
        return;
    }
    g_autofree char *prompt = g_strstrip(g_strdup(st->ai_input->str));
    if (!*prompt) {
        return;
    }
    if (!config_is_connected(u->config)) {
        editor_set_banner(st, "Connect an LLM provider first (/connect).", true);
        return;
    }
    StudioAiUndo *snap = g_new0(StudioAiUndo, 1);
    snap->code = g_strdup(st->ed_buf->str);
    snap->filename = g_strdup(st->ed_filename->str);
    snap->prefer_ini = st->ed_prefer_ini;
    snap->dirty = st->ed_dirty;
    snap->ai_log_len = st->ai_log->len;
    snap->prompt = g_strdup(prompt);
    if (st->ai_undo->len >= 32) {
        g_ptr_array_remove_index(st->ai_undo, 0);
    }
    g_ptr_array_add(st->ai_undo, snap);

    g_ptr_array_add(st->ai_log, g_strdup_printf("You: %s", prompt));
    st->ai_log_scroll = 0;
    g_string_truncate(st->ai_input, 0);
    st->ai_cursor = 0;

    StudioAiJob *j = g_new0(StudioAiJob, 1);
    g_mutex_init(&j->lock);
    j->session_id = st->ed_session_id;
    j->cfg_copy = cfg_copy_snapshot(u->config);
    j->prof_copy = (u->agent && u->agent->profile) ? profile_clone(u->agent->profile) : NULL;
    j->workspace_root = g_strdup(u->session ? u->session->path : ".");
    j->kind = st->ed_kind;
    j->prefer_ini = st->ed_prefer_ini;
    j->filename = g_strdup(st->ed_filename->str);
    j->code = g_strdup(st->ed_buf->str);
    j->prompt = g_strdup(prompt);
    j->history_copy = g_ptr_array_new_with_free_func(g_free);
    for (guint i = 0; i < st->ai_log->len; i++) {
        g_ptr_array_add(j->history_copy, g_strdup(st->ai_log->pdata[i]));
    }
    j->live_status = g_strdup("Thinking…");
    j->thread = g_thread_new("colo-studio-ai", ai_job_thread_fn, j);
    st->ai_job = j;
    editor_set_banner(st, "AI Builder running…", false);
    u->dirty = true;
}

static void editor_ai_undo(UI *u) {
    StudioState *st = u->studio;
    if (!st || st->ed_readonly_view) {
        return;
    }
    if (st->ai_job) {
        editor_set_banner(st, "Stop AI Builder before undoing.", true);
        u->dirty = true;
        return;
    }
    if (!st->ai_undo || st->ai_undo->len == 0) {
        editor_set_banner(st, "Nothing to undo.", false);
        u->dirty = true;
        return;
    }
    StudioAiUndo *snap = g_ptr_array_steal_index(st->ai_undo, st->ai_undo->len - 1);
    g_string_assign(st->ed_buf, snap->code ? snap->code : "");
    st->ed_cursor = 0;
    st->ed_follow_cursor = true;
    g_string_assign(st->ed_filename, snap->filename && *snap->filename ? snap->filename : "draft");
    st->ed_filename_cursor = st->ed_filename->len;
    st->ed_prefer_ini = snap->prefer_ini;
    st->ed_dirty = snap->dirty;
    if (snap->ai_log_len < st->ai_log->len) {
        g_ptr_array_set_size(st->ai_log, snap->ai_log_len);
    }
    st->ai_log_scroll = 0;
    if (st->ai_input->len == 0 && snap->prompt && *snap->prompt) {
        g_string_assign(st->ai_input, snap->prompt);
        st->ai_cursor = st->ai_input->len;
    }
    studio_ai_undo_free(snap);
    editor_revalidate(st);
    editor_set_banner(st, "Undid last AI Builder turn.", false);
    u->dirty = true;
}

bool studio_tick(UI *u, gint64 now) {
    (void)now;
    if (!u || !u->studio) {
        return false;
    }
    StudioState *st = u->studio;
    bool changed = false;

    if (st->mcp_job && g_atomic_int_get(&st->mcp_job->finished)) {
        McpTestJob *j = st->mcp_job;
        st->mcp_job = NULL;
        g_thread_join(j->thread);
        j->thread = NULL;
        studio_set_status(st, j->result_summary ? j->result_summary : "MCP test done.", !j->ok);
        studio_rebuild_cards(u);
        mcp_job_free(j);
        changed = true;
    }

    if (st->ai_job) {
        StudioAiJob *j = st->ai_job;
        bool stale = (j->session_id != st->ed_session_id);
        g_mutex_lock(&j->lock);
        if (j->draft_dirty) {
            j->draft_dirty = false;
            if (!stale) {
                if (j->live_code) {
                    g_autofree char *valid_live = g_utf8_make_valid(j->live_code, -1);
                    g_string_assign(st->ed_buf, valid_live);
                    st->ed_cursor = MIN(st->ed_cursor, st->ed_buf->len);
                    while (st->ed_cursor > 0 &&
                           (((unsigned char)st->ed_buf->str[st->ed_cursor]) & 0xC0) == 0x80) {
                        st->ed_cursor--;
                    }
                    st->ed_dirty = true;
                    st->ed_follow_cursor = true;
                }
                if (j->live_validation && j->live_validation->filename && *j->live_validation->filename) {
                    g_string_assign(st->ed_filename, j->live_validation->filename);
                    st->ed_filename_cursor = st->ed_filename->len;
                }
                studio_validation_free(st->ed_val);
                st->ed_val = studio_validation_copy(j->live_validation);
                changed = true;
            }
        }
        g_mutex_unlock(&j->lock);

        if (g_atomic_int_get(&j->finished)) {
            st->ai_job = NULL;
            g_thread_join(j->thread);
            j->thread = NULL;
            StudioAiResult *r = stale ? NULL : j->result;
            if (r) {
                if (r->code && *r->code) {
                    g_string_assign(st->ed_buf, r->code);
                    st->ed_cursor = 0;
                    st->ed_dirty = true;
                    st->ed_follow_cursor = true;
                }
                if (r->filename && *r->filename) {
                    g_string_assign(st->ed_filename, r->filename);
                    st->ed_filename_cursor = st->ed_filename->len;
                }
                editor_revalidate(st);
                if (r->waiting_ask && r->ask_question) {
                    g_ptr_array_add(st->ai_log,
                                    g_strdup_printf("AI asks: %s", r->ask_question));
                    if (r->ask_body && *r->ask_body) {
                        g_ptr_array_add(st->ai_log, g_strdup(r->ask_body));
                    }
                    editor_set_banner(st, "AI asked a clarifying question — reply below.", false);
                } else if (r->ok) {
                    g_ptr_array_add(st->ai_log,
                                    g_strdup_printf("AI: %s",
                                                    r->message && *r->message ? r->message
                                                                              : "Draft updated."));
                    if (r->code && *r->code) {
                        editor_set_banner(st, "AI draft ready — review & Ctrl+S to save.", false);
                    } else {
                        editor_set_banner(st, "AI replied.", false);
                    }
                } else {
                    const char *er = r->error ? r->error : "AI build failed.";
                    g_ptr_array_add(st->ai_log, g_strdup_printf("Err: %s", er));
                    editor_set_banner(st, er, true);
                }
            }
            ai_job_free(j);
            changed = true;
        }
    }

    if (changed) {
        u->dirty = true;
    }
    return changed;
}

// ---------- Editor Save & Text Utilities ----------

static void editor_save(UI *u) {
    StudioState *st = u->studio;
    if (!st || st->ed_readonly_view) {
        return;
    }
    if (u->work) {
        editor_set_banner(st, "Stop the current turn before saving Studio changes.", true);
        u->dirty = true;
        return;
    }
    editor_leave(u);
    editor_revalidate(st);
    if (!st->ed_val || !st->ed_val->valid) {
        editor_set_banner(st,
                          (st->ed_val && st->ed_val->error) ? st->ed_val->error
                                                            : "Fix validation errors before saving.",
                          true);
        return;
    }
    const char *ws_root =
        st->ed_workspace_scope ? (u->session ? u->session->path : ".") : NULL;
    char err[512] = {0};
    g_autofree char *installed_name = NULL;
    bool ok = false;

    if (st->ed_kind == STUDIO_KIND_PACK) {
        ok = u->agent && u->agent->profile &&
             profile_install_pack_content(u->agent->profile, st->ed_val->filename,
                                          st->ed_buf->str, ws_root, &installed_name, err,
                                          sizeof err);
        if (ok) agent_refresh_system_prompt(u->agent);
    } else if (st->ed_kind == STUDIO_KIND_AGENT) {
        ok = u->agent && u->agent->profile &&
             profile_install_agent_content(u->agent->profile, st->ed_val->filename,
                                             st->ed_buf->str, ws_root, &installed_name, err,
                                             sizeof err);
        if (ok) agent_refresh_system_prompt(u->agent);
    } else if (st->ed_kind == STUDIO_KIND_SKILL) {
        g_autofree char *spath = NULL;
        ok = tools_install_skill_content(st->ed_val->filename, st->ed_buf->str, ws_root,
                                         &installed_name, &spath, err, sizeof err);
    } else if (st->ed_kind == STUDIO_KIND_MCP) {
        int n = mcp_import_json(st->ed_buf->str, ws_root, err, sizeof err);
        ok = n >= 0;
        if (ok) {
            agent_refresh_system_prompt(u->agent);
            installed_name = g_strdup_printf("%d MCP server(s)", n);
        }
    }

    if (!ok) {
        editor_set_banner(st, err[0] ? err : "Save failed.", true);
        return;
    }
    st->ed_dirty = false;
    g_autofree char *msg =
        g_strdup_printf("Saved %s '%s' (%s).", kind_label(st->ed_kind),
                        installed_name ? installed_name : st->ed_val->filename,
                        st->ed_workspace_scope ? "workspace" : "global");
    studio_set_status(st, msg, false);
    studio_rebuild_cards(u);
    ui_open_page(u, STUDIO);
    u->dirty = true;
}

static size_t ed_line_start(const GString *gs, size_t pos) {
    pos = MIN(pos, gs->len);
    while (pos > 0 && gs->str[pos - 1] != '\n') {
        pos--;
    }
    return pos;
}

static size_t ed_line_end(const GString *gs, size_t pos) {
    pos = MIN(pos, gs->len);
    while (pos < gs->len && gs->str[pos] != '\n') {
        pos++;
    }
    return pos;
}

static int ed_cursor_row_col(const GString *gs, size_t pos, int *col_out) {
    pos = MIN(pos, gs->len);
    int row = 0, col = 0;
    for (size_t i = 0; i < pos; i++) {
        if (gs->str[i] == '\n') {
            row++;
            col = 0;
        } else if ((unsigned char)gs->str[i] < 0x80 || (unsigned char)gs->str[i] >= 0xc0) {
            col++;
        }
    }
    if (col_out) *col_out = col;
    return row;
}

static size_t ed_pos_from_row_col(const GString *gs, int target_row, int target_col) {
    int row = 0;
    size_t i = 0;
    while (i < gs->len && row < target_row) {
        if (gs->str[i] == '\n') row++;
        i++;
    }
    int col = 0;
    while (i < gs->len && gs->str[i] != '\n' && col < target_col) {
        i = (size_t)(g_utf8_next_char(gs->str + i) - gs->str);
        col++;
    }
    return i;
}

static void ed_ensure_cursor_visible(StudioState *st, int vis_h, int vis_w) {
    int col = 0;
    int row = ed_cursor_row_col(st->ed_buf, st->ed_cursor, &col);
    if (vis_h > 0) {
        if (row < st->ed_scroll_y) st->ed_scroll_y = row;
        if (row >= st->ed_scroll_y + vis_h) st->ed_scroll_y = row - vis_h + 1;
        if (st->ed_scroll_y < 0) st->ed_scroll_y = 0;
    }
    if (vis_w > 0) {
        if (col < st->ed_scroll_x) st->ed_scroll_x = col;
        if (col >= st->ed_scroll_x + vis_w) st->ed_scroll_x = col - vis_w + 1;
        if (st->ed_scroll_x < 0) st->ed_scroll_x = 0;
    }
}

// ---------- STUDIO Tile Hub Rendering ----------

static int utf8_cell_width(const char *s) {
    if (!s || !*s) {
        return 0;
    }
    int w = 0;
    for (const char *p = s; *p; p = g_utf8_next_char(p)) {
        gunichar ch = g_utf8_get_char(p);
        if (g_unichar_iszerowidth(ch)) {
            continue;
        }
        w += g_unichar_iswide(ch) ? 2 : 1;
    }
    return w;
}

static void draw_tile(UI *u, int x, int y, int w, const StudioCard *card, int idx,
                      bool selected, gint64 now) {
    Canvas *c = &u->canvas;
    bool hov = ui_hovered(u, x, y, w) || ui_hovered(u, x, y + 1, w) ||
               ui_hovered(u, x, y + 2, w) || ui_hovered(u, x, y + 3, w);
    int bg = selected ? RAISED : (hov ? BORDER : INK);
    rect(c, x, y, w, 4, bg);
    int accent = card->active ? ADDED
                 : (card->forced_state > 0 ? ACCENT
                 : (card->forced_state < 0 ? REMOVED
                 : (card->enabled ? ACCENT : BORDER)));
    rect(c, x, y, 1, 4, accent);
    int inner_x = x + 2;
    int inner_w = MAX(4, w - 3);

    // Whole tile background click (drawn BEFORE chips so chips win in reverse hit order!)
    for (int r = 0; r < 4; r++) {
        ui_add_hit(u, x, y + r, w, HIT_STUDIO_CARD, idx, NULL, false, true);
    }

    // Row 0: toggle/active marker + name + right-aligned badge
    int b_len = card->badge ? (int)g_utf8_strlen(card->badge, -1) + 2 : 0;
    int cx = inner_x;
    if (card->kind == ST_TAB_PACKS || card->kind == ST_TAB_MCP) {
        const char *chk = card->enabled ? "[✓]" : "[ ]";
        ui_add_hit(u, cx, y, 3, HIT_STUDIO_TOGGLE, idx, NULL, false, true);
        label(c, cx, y, 3, card->enabled ? ADDED : MUTED, card->enabled, chk);
        cx += 4;
    } else if (card->kind == ST_TAB_AGENTS) {
        const char *mk = card->active ? "★" : "○";
        label(c, cx, y, 1, card->active ? ADDED : MUTED, card->active, mk);
        cx += 2;
    } else {
        label(c, cx, y, 1, ACCENT, true, "◆");
        cx += 2;
    }
    int name_w = MAX(4, inner_x + inner_w - cx - b_len - 1);
    ui_label_marquee(u, cx, y, name_w,
                     (card->active || (card->enabled && card->kind != ST_TAB_AGENTS)) ? ACCENT
                                                                                        : TEXT,
                     selected || card->active, card->name, selected || hov, now);
    if (card->badge && b_len > 0 && inner_x + inner_w - b_len > cx + 2) {
        int bx = inner_x + inner_w - b_len;
        g_autofree char *bl = g_strdup_printf("[%s]", card->badge);
        int bcol = card->forced_state < 0 ? REMOVED
                   : (card->forced_state > 0 ? ACCENT
                   : (card->builtin ? MUTED : EMPHASIS));
        label(c, bx, y, b_len, bcol, false, bl);
    }

    // Rows 1-2: wrapped 2-line description
    const char *d = card->desc ? card->desc : "";
    g_auto(GStrv) words = g_strsplit(d, " ", -1);
    GString *l1 = g_string_new(NULL);
    GString *l2 = g_string_new(NULL);
    int l1_w = 0, l2_w = 0;
    bool on_l2 = false;
    for (char **wp = words; *wp; wp++) {
        if (!**wp) continue;
        GString *cur = on_l2 ? l2 : l1;
        int *cur_w = on_l2 ? &l2_w : &l1_w;
        int ww = utf8_cell_width(*wp);
        int need = (*cur_w ? 1 : 0) + ww;
        if (!on_l2 && *cur_w + need > inner_w) {
            on_l2 = true;
            cur = l2;
            cur_w = &l2_w;
            need = ww;
        }
        if (on_l2 && *cur_w + need > inner_w) {
            if (*cur_w + 1 <= inner_w) {
                g_string_append(cur, "…");
                *cur_w += 1;
            }
            break;
        }
        if (*cur_w) {
            g_string_append_c(cur, ' ');
            *cur_w += 1;
        }
        g_string_append(cur, *wp);
        *cur_w += ww;
    }
    int dcol = (card->desc && g_str_has_prefix(card->desc, "ERR:")) ? REMOVED
               : (card->enabled ? TEXT : MUTED);
    label(c, inner_x, y + 1, inner_w, dcol, false, l1->str);
    label(c, inner_x, y + 2, inner_w, dcol, false, l2->str);
    g_string_free(l1, true);
    g_string_free(l2, true);

    // Row 3: meta (left) + clickable action chips (right)
    int right_x = inner_x + inner_w;
    if (card->deletable) {
        const char *lbl = "[Del]";
        int lw = 5;
        right_x -= lw;
        ui_add_hit(u, right_x, y + 3, lw, HIT_STUDIO_DEL, idx, NULL, false, true);
        label(c, right_x, y + 3, lw, REMOVED, false, lbl);
        right_x -= 1;
    }
    if (card->editable) {
        const char *lbl = "[Edit]";
        int lw = 6;
        right_x -= lw;
        ui_add_hit(u, right_x, y + 3, lw, HIT_STUDIO_EDIT, idx, NULL, false, true);
        label(c, right_x, y + 3, lw, ACCENT, false, lbl);
        right_x -= 1;
    } else if (card->kind == ST_TAB_SKILLS && card->builtin) {
        const char *lbl = "[View]";
        int lw = 6;
        right_x -= lw;
        ui_add_hit(u, right_x, y + 3, lw, HIT_STUDIO_EDIT, idx, NULL, false, true);
        label(c, right_x, y + 3, lw, MUTED, false, lbl);
        right_x -= 1;
    }
    if (card->kind == ST_TAB_PACKS && card->cmd_count > 0) {
        const char *lbl = "[Cmds]";
        int lw = 6;
        right_x -= lw;
        ui_add_hit(u, right_x, y + 3, lw, HIT_STUDIO_CMDS, idx, NULL, false, true);
        label(c, right_x, y + 3, lw, TEXT, false, lbl);
        right_x -= 1;
    }
    if (card->kind == ST_TAB_MCP) {
        const char *lbl = "[Test]";
        int lw = 6;
        right_x -= lw;
        ui_add_hit(u, right_x, y + 3, lw, HIT_STUDIO_TEST_MCP, idx, NULL, false, true);
        label(c, right_x, y + 3, lw, ADDED, false, lbl);
        right_x -= 1;
    }
    if (card->kind == ST_TAB_AGENTS && !card->active) {
        const char *lbl = "[Use]";
        int lw = 5;
        right_x -= lw;
        ui_add_hit(u, right_x, y + 3, lw, HIT_STUDIO_TOGGLE, idx, NULL, false, true);
        label(c, right_x, y + 3, lw, ADDED, false, lbl);
        right_x -= 1;
    }
    int mw = MAX(0, right_x - inner_x);
    if (mw > 3 && card->meta) {
        label(c, inner_x, y + 3, mw, MUTED, false, card->meta);
    }
}

void studio_render(UI *u, gint64 now) {
    StudioState *st = u->studio;
    if (!st) {
        return;
    }
    Canvas *c = &u->canvas;
    int w = MIN(c->w - 2, 134);
    int h = MIN(c->h - 2, 42);
    if (w < 36) w = c->w;
    if (h < 14) h = c->h;
    int x = (c->w - w) / 2;
    int y = (c->h - h) / 2;
    u->modal_box = (Area){x, y, w, h};
    u->modal_area = (Area){x + 1, y + 1, w - 2, h - 2};
    g_array_set_size(u->hits, 0);
    g_array_set_size(u->select_lines, 0);
    g_array_set_size(u->visible_images, 0);

    rect(c, x, y, w, h, PANEL);
    rect(c, x, y, 1, h, ACCENT);
    g_autoptr(GString) rule = g_string_sized_new(3 * (size_t)(w - 2));
    for (int i = 0; i < w - 2; i++) g_string_append(rule, "─");
    label(c, x + 1, y, w - 2, BORDER, false, rule->str);

    // Header row: title + close
    label(c, x + 3, y + 1, 24, ACCENT, true, "Studio · Addons & MCP");
    const char *cl = "Esc close";
    ui_add_hit(u, x + w - 11, y + 1, 9, HIT_MODAL_CLOSE, 0, NULL, true, true);
    label(c, x + w - 11, y + 1, 9, MUTED, false, cl);

    // Tabs + global actions bar
    int ty = y + 2;
    static const char *const tab_lbls[ST_TAB_COUNT] = {
        " 1:Packs ", " 2:Agents ", " 3:Skills ", " 4:MCP "};
    int tx = x + 3;
    for (int t = 0; t < ST_TAB_COUNT; t++) {
        int tw = (int)strlen(tab_lbls[t]);
        bool active = (int)st->tab == t;
        bool hov = ui_hovered(u, tx, ty, tw);
        rect(c, tx, ty, tw, 1, active ? ACCENT : (hov ? BORDER : RAISED));
        ui_add_hit(u, tx, ty, tw, HIT_STUDIO_TAB, t, NULL, false, true);
        label(c, tx, ty, tw, active ? INK : (hov ? ACCENT : TEXT), active, tab_lbls[t]);
        tx += tw + 1;
    }
    int rx = x + w - 3;
    const char *rl_lbl = " Reload R ";
    int rlw = (int)strlen(rl_lbl);
    rx -= rlw;
    rect(c, rx, ty, rlw, 1, ui_hovered(u, rx, ty, rlw) ? BORDER : RAISED);
    ui_add_hit(u, rx, ty, rlw, HIT_STUDIO_RELOAD, 0, NULL, false, true);
    label(c, rx, ty, rlw, TEXT, false, rl_lbl);
    rx -= 1;

    const char *nw_lbl = " + New N ";
    int nww = (int)strlen(nw_lbl);
    rx -= nww;
    rect(c, rx, ty, nww, 1, ui_hovered(u, rx, ty, nww) ? ADDED : RAISED);
    ui_add_hit(u, rx, ty, nww, HIT_STUDIO_NEW, 0, NULL, false, true);
    label(c, rx, ty, nww, ui_hovered(u, rx, ty, nww) ? INK : ADDED, true, nw_lbl);

    int body_x = x + 3;
    int body_y = y + 4;
    int body_w = w - 6;
    int body_bottom = y + h - 3;
    int body_h = MAX(1, body_bottom - body_y);

    if (st->pending_del_name) {
        g_autofree char *q = g_strdup_printf("Delete '%s'?", st->pending_del_name);
        label(c, body_x, body_y + 1, body_w, REMOVED, true, q);
        label(c, body_x, body_y + 2, body_w, TEXT, false,
              "This removes the entry from disk and reloads.");
        const char *yes = " Delete (Y) ";
        int yw = (int)strlen(yes);
        rect(c, body_x, body_y + 4, yw, 1, REMOVED);
        ui_add_hit(u, body_x, body_y + 4, yw, HIT_STUDIO_DEL_CONFIRM, 1, NULL, false, true);
        label(c, body_x, body_y + 4, yw, INK, true, yes);
        const char *no = " Cancel (N) ";
        int nw = (int)strlen(no);
        rect(c, body_x + yw + 2, body_y + 4, nw, 1, RAISED);
        ui_add_hit(u, body_x + yw + 2, body_y + 4, nw, HIT_STUDIO_DEL_CONFIRM, 0, NULL, false, true);
        label(c, body_x + yw + 2, body_y + 4, nw, TEXT, false, no);
    } else if (st->drill_pack && u->agent && u->agent->profile) {
        // Pack command drill-down view
        ProtocolProfile *prof = u->agent->profile;
        const char *bk = "[← Back]";
        ui_add_hit(u, body_x, body_y, 8, HIT_STUDIO_BACK, 0, NULL, true, true);
        label(c, body_x, body_y, 8, ACCENT, true, bk);
        g_autofree char *hdr = g_strdup_printf("Commands in pack: %s", st->drill_pack);
        label(c, body_x + 10, body_y, MAX(4, body_w - 10), TEXT, true, hdr);
        g_autoptr(GPtrArray) cmds = g_ptr_array_new();
        for (guint i = 0; prof->commands && i < prof->commands->len; i++) {
            CommandSpec *cs = prof->commands->pdata[i];
            if (cs->pack_name && g_ascii_strcasecmp(cs->pack_name, st->drill_pack) == 0 &&
                !g_str_equal(cs->name, "report")) {
                g_ptr_array_add(cmds, cs);
            }
        }
        int list_y = body_y + 2;
        int list_h = MAX(1, body_bottom - list_y);
        int first = MAX(0, st->drill_sel - list_h + 1);
        for (int i = first; i < (int)cmds->len && i < first + list_h; i++) {
            const CommandSpec *cs = cmds->pdata[i];
            int ly = list_y + (i - first);
            bool sel = i == st->drill_sel;
            if (sel) rect(c, body_x, ly, body_w, 1, RAISED);
            ui_add_hit(u, body_x, ly, body_w, HIT_STUDIO_CMD_TOGGLE, i, NULL, !sel, true);
            label(c, body_x + 1, ly, 3, cs->enabled ? ADDED : MUTED, cs->enabled,
                  cs->enabled ? "[✓]" : "[ ]");
            g_autofree char *cn = g_strdup_printf("&%s", cs->name);
            label(c, body_x + 5, ly, 16, cs->enabled ? ACCENT : MUTED, sel, cn);
            label(c, body_x + 22, ly, MAX(4, body_w - 22), cs->enabled ? TEXT : MUTED, false,
                  cs->description ? cs->description : cs->signature);
        }
    } else if (st->cards->len == 0) {
        label(c, body_x, body_y + 2, body_w, MUTED, false,
              "Nothing here yet. Press N (or click + New) to create one in the editor + AI Builder.");
    } else {
        int cols = (body_w >= 86) ? 2 : 1;
        st->cols = cols;
        st->last_cols = cols;
        int gap = cols == 2 ? 2 : 0;
        int card_w = (body_w - gap * (cols - 1)) / cols;
        int row_h = 5; // 4 rows + 1 gap
        int vis_rows = MAX(1, (body_h + 1) / row_h);
        int total_rows = ((int)st->cards->len + cols - 1) / cols;
        int sel_row = st->sel / cols;
        if (sel_row < st->scroll_row) st->scroll_row = sel_row;
        if (sel_row >= st->scroll_row + vis_rows) st->scroll_row = sel_row - vis_rows + 1;
        st->scroll_row = CLAMP(st->scroll_row, 0, MAX(0, total_rows - vis_rows));

        for (int r = 0; r < vis_rows; r++) {
            int gr = st->scroll_row + r;
            if (gr >= total_rows) break;
            for (int col = 0; col < cols; col++) {
                int idx = gr * cols + col;
                if (idx >= (int)st->cards->len) break;
                int cx = body_x + col * (card_w + gap);
                int cy = body_y + r * row_h;
                if (cy + 4 > body_bottom) break;
                draw_tile(u, cx, cy, card_w, st->cards->pdata[idx], idx, idx == st->sel, now);
            }
        }
    }

    // Status line + footer hints
    int sy = y + h - 2;
    if (st->mcp_job) {
        static const char *const sp[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
        g_autofree char *sline = g_strdup_printf(
            "%s %s", sp[u->motion ? (now / 80000) % G_N_ELEMENTS(sp) : 0],
            st->status_msg ? st->status_msg : "Testing MCP…");
        label(c, x + 3, sy, w - 6, ACCENT, false, sline);
    } else if (st->status_msg && *st->status_msg) {
        label(c, x + 3, sy, w - 6, st->status_err ? REMOVED : ADDED, false, st->status_msg);
    }
    const char *hint =
        st->drill_pack
            ? "↑↓ move   Space/Enter/Click toggle cmd   ←/Esc back"
            : "1..4/Tab tabs   ↑↓←→ tiles   Space/Enter toggle/use   N new   E edit   C cmds   T test MCP   D del";
    label(c, x + 3, y + h - 1, w - 6, MUTED, false, hint);
}

void studio_paste(UI *u, const char *clean, size_t len) {
    (void)u;
    (void)clean;
    (void)len;
}

void studio_scroll(UI *u, int delta) {
    StudioState *st = u->studio;
    if (!st) return;
    if (st->drill_pack) {
        int max_cmd = 0;
        if (u->agent && u->agent->profile && u->agent->profile->commands) {
            for (guint i = 0; i < u->agent->profile->commands->len; i++) {
                const CommandSpec *cs = u->agent->profile->commands->pdata[i];
                if (cs->pack_name && g_ascii_strcasecmp(cs->pack_name, st->drill_pack) == 0 &&
                    !g_str_equal(cs->name, "report")) {
                    max_cmd++;
                }
            }
        }
        st->drill_sel = CLAMP(st->drill_sel + delta, 0, MAX(0, max_cmd - 1));
        u->dirty = true;
        return;
    }
    int step = delta * MAX(1, st->cols);
    if (st->cards->len > 0) {
        st->sel = CLAMP(st->sel + step, 0, (int)st->cards->len - 1);
    }
    u->dirty = true;
}

void studio_key(UI *u, ot_input_event e, const uint8_t *payload) {
    (void)payload;
    StudioState *st = u->studio;
    if (!st) return;
    uint32_t code = e.code;
    uint32_t lkey = (code >= 'A' && code <= 'Z') ? code + 32 : code;
    bool shift = (e.modifiers & OT_INPUT_MOD_SHIFT) != 0;

    if (st->pending_del_name) {
        if (lkey == 'y' || code == OT_INPUT_KEY_ENTER) {
            studio_confirm_delete(u);
        } else if (lkey == 'n' || code == OT_INPUT_KEY_ESCAPE) {
            g_clear_pointer(&st->pending_del_name, g_free);
            g_clear_pointer(&st->pending_del_scope, g_free);
        }
        return;
    }

    if (code == OT_INPUT_KEY_ESCAPE) {
        if (st->drill_pack) {
            g_clear_pointer(&st->drill_pack, g_free);
            return;
        }
        ui_open_page(u, CHAT);
        return;
    }

    if (st->drill_pack && u->agent && u->agent->profile) {
        ProtocolProfile *prof = u->agent->profile;
        g_autoptr(GPtrArray) cmds = g_ptr_array_new();
        for (guint i = 0; prof->commands && i < prof->commands->len; i++) {
            CommandSpec *cs = prof->commands->pdata[i];
            if (cs->pack_name && g_ascii_strcasecmp(cs->pack_name, st->drill_pack) == 0 &&
                !g_str_equal(cs->name, "report")) {
                g_ptr_array_add(cmds, cs);
            }
        }
        if (code == OT_INPUT_KEY_LEFT || code == OT_INPUT_KEY_BACKSPACE || code == 8) {
            g_clear_pointer(&st->drill_pack, g_free);
        } else if (code == OT_INPUT_KEY_UP || lkey == 'k') {
            st->drill_sel = MAX(0, st->drill_sel - 1);
        } else if (code == OT_INPUT_KEY_DOWN || lkey == 'j') {
            if (cmds->len > 0) st->drill_sel = MIN((int)cmds->len - 1, st->drill_sel + 1);
        } else if ((code == ' ' || code == OT_INPUT_KEY_ENTER) &&
                   st->drill_sel >= 0 && st->drill_sel < (int)cmds->len) {
            if (u->work) {
                studio_set_status(st, "Stop the current turn before toggling commands.", true);
                return;
            }
            CommandSpec *cs = cmds->pdata[st->drill_sel];
            profile_set_command_enabled(prof, cs->name, !cs->enabled);
            agent_refresh_system_prompt(u->agent);
            PackInfo *pk = profile_find_pack(prof, st->drill_pack);
            if (pk && !pk->builtin && pk->source_path && *pk->source_path) {
                char serr[128] = {0};
                profile_save_pack_file(prof, pk->name, pk->source_path, serr, sizeof serr);
            }
            studio_rebuild_cards(u);
        }
        return;
    }

    if (code >= '1' && code <= '4') {
        studio_open(u, (int)(code - '1'));
        return;
    }
    if (code == OT_INPUT_KEY_TAB) {
        int next = ((int)st->tab + (shift ? ST_TAB_COUNT - 1 : 1)) % ST_TAB_COUNT;
        studio_open(u, next);
        return;
    }
    if (lkey == 'n') {
        studio_open_editor_new(u, (int)st->tab);
        return;
    }
    if (lkey == 'r') {
        studio_reload(u);
        return;
    }
    if (st->cards->len == 0) {
        return;
    }
    int cols = MAX(1, st->cols);
    int max_i = (int)st->cards->len - 1;
    if (code == OT_INPUT_KEY_LEFT || lkey == 'h') {
        st->sel = MAX(0, st->sel - 1);
    } else if (code == OT_INPUT_KEY_RIGHT || lkey == 'l') {
        st->sel = MIN(max_i, st->sel + 1);
    } else if (code == OT_INPUT_KEY_UP || lkey == 'k') {
        st->sel = MAX(0, st->sel - cols);
    } else if (code == OT_INPUT_KEY_DOWN || lkey == 'j') {
        st->sel = MIN(max_i, st->sel + cols);
    } else if (code == OT_INPUT_KEY_HOME) {
        st->sel = 0;
    } else if (code == OT_INPUT_KEY_END) {
        st->sel = max_i;
    } else if (code == OT_INPUT_KEY_PAGE_UP) {
        st->sel = MAX(0, st->sel - cols * 4);
    } else if (code == OT_INPUT_KEY_PAGE_DOWN) {
        st->sel = MIN(max_i, st->sel + cols * 4);
    } else if (code == ' ' || code == OT_INPUT_KEY_ENTER) {
        studio_primary_action(u, st->sel);
    } else if (lkey == 'e') {
        const StudioCard *c = st->cards->pdata[st->sel];
        if (c->kind == ST_TAB_SKILLS && c->builtin) {
            studio_set_status(st,
                              "Built-in skills are read-only — press Enter to view, or N to create a custom one.",
                              false);
            return;
        }
        studio_edit_card(u, st->sel);
    } else if (lkey == 'c' && st->tab == ST_TAB_PACKS) {
        const StudioCard *c = st->cards->pdata[st->sel];
        if (c->cmd_count > 0) {
            g_free(st->drill_pack);
            st->drill_pack = g_strdup(c->name);
            st->drill_sel = 0;
        }
    } else if (lkey == 't' && st->tab == ST_TAB_MCP) {
        studio_start_mcp_test(u, st->sel);
    } else if (lkey == 'd' || code == OT_INPUT_KEY_DELETE) {
        const StudioCard *c = st->cards->pdata[st->sel];
        if (c->deletable) {
            g_free(st->pending_del_name);
            g_free(st->pending_del_scope);
            st->pending_del_name = g_strdup(c->name);
            st->pending_del_scope = (c->kind == ST_TAB_SKILLS) ? g_strdup(c->badge) : NULL;
            st->pending_del_tab = st->tab;
        }
    }
}

bool studio_handle_hit(UI *u, Hit hit, ot_input_event e) {
    (void)e;
    StudioState *st = u->studio;
    if (!st) return false;
    switch (hit.action) {
    case HIT_STUDIO_TAB:
        studio_open(u, hit.arg);
        return true;
    case HIT_STUDIO_NEW:
        studio_open_editor_new(u, (int)st->tab);
        return true;
    case HIT_STUDIO_RELOAD:
        studio_reload(u);
        return true;
    case HIT_STUDIO_CARD:
        if (st->sel == hit.arg) {
            studio_primary_action(u, hit.arg);
        } else {
            st->sel = CLAMP(hit.arg, 0, MAX(0, (int)st->cards->len - 1));
        }
        return true;
    case HIT_STUDIO_TOGGLE:
        if (hit.arg >= 0 && hit.arg < (int)st->cards->len) {
            st->sel = hit.arg;
            studio_primary_action(u, hit.arg);
        }
        return true;
    case HIT_STUDIO_CMDS:
        if (hit.arg >= 0 && hit.arg < (int)st->cards->len) {
            const StudioCard *c = st->cards->pdata[hit.arg];
            st->sel = hit.arg;
            g_free(st->drill_pack);
            st->drill_pack = g_strdup(c->name);
            st->drill_sel = 0;
        }
        return true;
    case HIT_STUDIO_EDIT:
        if (hit.arg >= 0 && hit.arg < (int)st->cards->len) {
            st->sel = hit.arg;
            studio_edit_card(u, hit.arg);
        }
        return true;
    case HIT_STUDIO_TEST_MCP:
        if (hit.arg >= 0 && hit.arg < (int)st->cards->len) {
            st->sel = hit.arg;
            studio_start_mcp_test(u, hit.arg);
        }
        return true;
    case HIT_STUDIO_DEL:
        if (hit.arg >= 0 && hit.arg < (int)st->cards->len) {
            const StudioCard *c = st->cards->pdata[hit.arg];
            if (c->deletable) {
                g_free(st->pending_del_name);
                g_free(st->pending_del_scope);
                st->pending_del_name = g_strdup(c->name);
                st->pending_del_scope = (c->kind == ST_TAB_SKILLS) ? g_strdup(c->badge) : NULL;
                st->pending_del_tab = st->tab;
            }
        }
        return true;
    case HIT_STUDIO_DEL_CONFIRM:
        if (hit.arg) {
            studio_confirm_delete(u);
        } else {
            g_clear_pointer(&st->pending_del_name, g_free);
            g_clear_pointer(&st->pending_del_scope, g_free);
        }
        return true;
    case HIT_STUDIO_BACK:
        g_clear_pointer(&st->drill_pack, g_free);
        return true;
    case HIT_STUDIO_CMD_TOGGLE:
        if (u->work) {
            studio_set_status(st, "Stop the current turn before toggling commands.", true);
            return true;
        }
        if (st->drill_pack && u->agent && u->agent->profile) {
            ProtocolProfile *prof = u->agent->profile;
            int idx = 0;
            for (guint i = 0; prof->commands && i < prof->commands->len; i++) {
                CommandSpec *cs = prof->commands->pdata[i];
                if (cs->pack_name && g_ascii_strcasecmp(cs->pack_name, st->drill_pack) == 0 &&
                    !g_str_equal(cs->name, "report")) {
                    if (idx == hit.arg) {
                        st->drill_sel = idx;
                        profile_set_command_enabled(prof, cs->name, !cs->enabled);
                        agent_refresh_system_prompt(u->agent);
                        PackInfo *pk = profile_find_pack(prof, st->drill_pack);
                        if (pk && !pk->builtin && pk->source_path && *pk->source_path) {
                            char serr[128] = {0};
                            profile_save_pack_file(prof, pk->name, pk->source_path, serr, sizeof serr);
                        }
                        studio_rebuild_cards(u);
                        break;
                    }
                    idx++;
                }
            }
        }
        return true;
    default:
        return false;
    }
}

// ---------- Fullscreen Code Editor + AI Builder ----------

void editor_render(UI *u, gint64 now) {
    StudioState *st = u->studio;
    if (!st) return;
    Canvas *c = &u->canvas;
    int w = c->w, h = c->h;
    u->modal_box = (Area){0, 0, w, h};
    u->modal_area = (Area){0, 0, w, h};
    g_array_set_size(u->hits, 0);
    g_array_set_size(u->select_lines, 0);
    g_array_set_size(u->visible_images, 0);
    rect(c, 0, 0, w, h, INK);

    // Header bar (row 0)
    rect(c, 0, 0, w, 1, PANEL);
    int hx = 1;
    g_autofree char *kb = g_strdup_printf(" %s ", kind_label(st->ed_kind));
    int kbw = (int)strlen(kb);
    rect(c, hx, 0, kbw, 1, ACCENT);
    label(c, hx, 0, kbw, INK, true, kb);
    hx += kbw + 1;

    // Filename field
    int fn_w = CLAMP((int)st->ed_filename->len + 4, 14, 28);
    rect(c, hx, 0, fn_w, 1, (!st->ed_readonly_view && st->ed_editing_filename) ? RAISED : BORDER);
    if (!st->ed_readonly_view) {
        ui_add_hit(u, hx, 0, fn_w, HIT_EDITOR_FILENAME, 0, NULL, false, true);
    }
    if (!st->ed_readonly_view && st->ed_editing_filename) {
        ui_editor_line(u, hx + 1, 0, fn_w - 2, st->ed_filename->str, st->ed_filename_cursor);
    } else {
        g_autofree char *fn_disp = g_strdup_printf(
            "%s%s", st->ed_filename->str, (!st->ed_readonly_view && st->ed_dirty) ? "*" : "");
        label(c, hx + 1, 0, fn_w - 2, TEXT, false, fn_disp);
    }
    hx += fn_w + 1;

    // Right-aligned header action chips
    int rx = w - 1;
    const char *esc_lbl = " Esc ";
    rx -= (int)strlen(esc_lbl);
    ui_add_hit(u, rx, 0, (int)strlen(esc_lbl), HIT_EDITOR_CLOSE, 0, NULL, true, true);
    label(c, rx, 0, (int)strlen(esc_lbl), MUTED, false, esc_lbl);
    rx -= 1;

    if (st->ed_readonly_view) {
        const char *ro_lbl = " Read-only ";
        int row_w = (int)strlen(ro_lbl);
        if (rx - row_w > hx + 2) {
            rx -= row_w;
            rect(c, rx, 0, row_w, 1, RAISED);
            label(c, rx, 0, row_w, MUTED, false, ro_lbl);
        }
    } else {
        const char *sv_lbl = " Save ^S ";
        int svw = (int)strlen(sv_lbl);
        rx -= svw;
        rect(c, rx, 0, svw, 1, (st->ed_val && st->ed_val->valid) ? ADDED : BORDER);
        ui_add_hit(u, rx, 0, svw, HIT_EDITOR_SAVE, 0, NULL, false, true);
        label(c, rx, 0, svw, (st->ed_val && st->ed_val->valid) ? INK : MUTED, true, sv_lbl);
        rx -= 1;

        const char *ai_lbl = st->ai_open ? " AI:ON ^B " : " AI ^B ";
        int aiw = (int)strlen(ai_lbl);
        rx -= aiw;
        rect(c, rx, 0, aiw, 1, st->ai_open ? ACCENT : RAISED);
        ui_add_hit(u, rx, 0, aiw, HIT_EDITOR_AI_TOGGLE, 0, NULL, false, true);
        label(c, rx, 0, aiw, st->ai_open ? INK : ACCENT, st->ai_open, ai_lbl);
        rx -= 1;

        const char *ck_lbl = " Check ^T ";
        int ckw = (int)strlen(ck_lbl);
        if (rx - ckw > hx + 2) {
            rx -= ckw;
            rect(c, rx, 0, ckw, 1, RAISED);
            ui_add_hit(u, rx, 0, ckw, HIT_EDITOR_VALIDATE, 0, NULL, false, true);
            label(c, rx, 0, ckw, TEXT, false, ck_lbl);
            rx -= 1;
        }

        const char *sc_lbl = st->ed_workspace_scope ? " WS " : " Global ";
        int scw = (int)strlen(sc_lbl);
        if (rx - scw > hx + 2) {
            rx -= scw;
            rect(c, rx, 0, scw, 1, RAISED);
            ui_add_hit(u, rx, 0, scw, HIT_EDITOR_SCOPE, 0, NULL, false, true);
            label(c, rx, 0, scw, EMPHASIS, false, sc_lbl);
            rx -= 1;
        }

        if ((st->ed_kind == STUDIO_KIND_PACK || st->ed_kind == STUDIO_KIND_AGENT) &&
            rx - 7 > hx + 2) {
            const char *fl = st->ed_prefer_ini ? " INI " : " Lua ";
            int flw = (int)strlen(fl);
            rx -= flw;
            rect(c, rx, 0, flw, 1, RAISED);
            ui_add_hit(u, rx, 0, flw, HIT_EDITOR_FMT, 0, NULL, false, true);
            label(c, rx, 0, flw, ACCENT, false, fl);
        }
    }

    // Status / validation strip (row 1)
    rect(c, 0, 1, w, 1, PANEL);
    if (st->ed_confirm_discard) {
        label(c, 2, 1, 34, REMOVED, true, "Discard unsaved changes?");
        rect(c, 37, 1, 9, 1, REMOVED);
        ui_add_hit(u, 37, 1, 9, HIT_EDITOR_DISCARD_CONFIRM, 1, NULL, false, true);
        label(c, 37, 1, 9, INK, true, " Yes (Y) ");
        rect(c, 48, 1, 8, 1, RAISED);
        ui_add_hit(u, 48, 1, 8, HIT_EDITOR_DISCARD_CONFIRM, 0, NULL, false, true);
        label(c, 48, 1, 8, TEXT, false, " No (N) ");
    } else if (st->ed_banner && *st->ed_banner) {
        label(c, 2, 1, w - 4, st->ed_banner_err ? REMOVED : ACCENT, false, st->ed_banner);
    } else if (st->ed_val && st->ed_val->valid) {
        g_autofree char *ok =
            g_strdup_printf("✓ Valid · %s (%u cmds, %u skills)",
                            st->ed_val->name ? st->ed_val->name : st->ed_filename->str,
                            st->ed_val->commands ? st->ed_val->commands->len : 0,
                            st->ed_val->skills ? st->ed_val->skills->len : 0);
        label(c, 2, 1, w - 4, ADDED, false, ok);
    } else if (st->ed_val && st->ed_val->error) {
        g_autofree char *er = g_strdup_printf("✗ %s", st->ed_val->error);
        label(c, 2, 1, w - 4, REMOVED, false, er);
    }

    // Split geometry: right pane when wide (>=100), else bottom pane
    int body_y = 2;
    int body_h = MAX(2, h - 3);
    bool show_ai = st->ai_open && !st->ed_readonly_view;
    bool split_right = show_ai && w >= 100;
    bool split_bottom = show_ai && w < 100;
    int ai_w = split_right ? CLAMP(w * 38 / 100, 32, 54) : w;
    int ai_h = split_bottom ? CLAMP(body_h / 3, 6, 12) : body_h;
    int code_w = split_right ? (w - ai_w - 1) : w;
    int code_h = split_bottom ? (body_h - ai_h - 1) : body_h;

    int cur_col = 0;
    int cur_row = ed_cursor_row_col(st->ed_buf, st->ed_cursor, &cur_col);
    const char *lang = editor_lang(st);
    int gutter_w = 6; // "1234 │" + 1 gap = 7
    int text_w = MAX(4, code_w - gutter_w - 2);
    st->ed_vis_lines = code_h;
    st->ed_code_x = gutter_w + 1;
    st->ed_code_y = body_y;
    st->ed_code_w = text_w;
    st->ed_gutter_w = gutter_w;
    if (!st->ed_readonly_view && !st->ai_focus && !st->ed_editing_filename && st->ed_follow_cursor) {
        ed_ensure_cursor_visible(st, code_h, text_w);
        st->ed_follow_cursor = false;
    }

    g_auto(GStrv) lines = g_strsplit(st->ed_buf->str, "\n", -1);
    int nlines = (int)g_strv_length(lines);
    if (nlines == 0) nlines = 1;
    if (st->ed_readonly_view) {
        st->ed_scroll_y = CLAMP(st->ed_scroll_y, 0, MAX(0, nlines - code_h));
    } else {
        st->ed_scroll_y = CLAMP(st->ed_scroll_y, 0, MAX(0, nlines - 1));
    }

    for (int r = 0; r < code_h; r++) {
        int ln = st->ed_scroll_y + r;
        int sy = body_y + r;
        if (ln >= nlines) {
            label(c, 1, sy, gutter_w, BORDER, false, "   ~ ");
            continue;
        }
        bool active_ln = !st->ed_readonly_view && (ln == cur_row) && !st->ai_focus && !st->ed_editing_filename;
        if (active_ln) {
            rect(c, 0, sy, code_w, 1, RAISED);
        }
        if (!st->ed_readonly_view) {
            ui_add_hit(u, 0, sy, code_w, HIT_EDITOR_LINE, ln, NULL, false, true);
        }
        g_autofree char *gnum = g_strdup_printf("%4d │", ln + 1);
        label(c, 0, sy, gutter_w, active_ln ? ACCENT : MUTED, active_ln, gnum);
        const char *ltext = lines[ln] ? lines[ln] : "";
        // Horizontal slice by UTF-8 chars
        const char *lp = ltext;
        for (int sx = 0; sx < st->ed_scroll_x && *lp; sx++) {
            lp = g_utf8_next_char(lp);
        }
        if (*lp) {
            g_autoptr(RichText) rt = rich_text_for(lp, lang);
            int draw_x = gutter_w + 1;
            int col_used = 0;
            size_t bi = 0;
            while (bi < rt->text->len && col_used < text_w) {
                guint8 style_id = rt->styles->data[bi];
                size_t bj = bi + 1;
                while (bj < rt->text->len && rt->styles->data[bj] == style_id) bj++;
                g_autofree char *seg = g_strndup(rt->text->str + bi, bj - bi);
                int seg_w = 0;
                for (const char *sp = seg; *sp; sp = g_utf8_next_char(sp)) {
                    gunichar ch = g_utf8_get_char(sp);
                    if (g_unichar_iszerowidth(ch)) {
                        continue;
                    }
                    seg_w += (ch == '\t') ? 2 : (g_unichar_iswide(ch) ? 2 : 1);
                }
                if (seg_w > 0) {
                    label(c, draw_x + col_used, sy, MIN(seg_w, text_w - col_used), style_id, false, seg);
                    col_used += seg_w;
                }
                bi = bj;
            }
        }
        if (active_ln) {
            int cell_x = 0;
            const char *ch_p = ltext;
            for (int k = 0; k < cur_col && *ch_p; k++) {
                gunichar ch = g_utf8_get_char(ch_p);
                if (!g_unichar_iszerowidth(ch)) {
                    cell_x += (ch == '\t') ? 2 : (g_unichar_iswide(ch) ? 2 : 1);
                }
                ch_p = g_utf8_next_char(ch_p);
            }
            int scroll_cell = 0;
            const char *sp = ltext;
            for (int k = 0; k < st->ed_scroll_x && *sp; k++) {
                gunichar ch = g_utf8_get_char(sp);
                if (!g_unichar_iszerowidth(ch)) {
                    scroll_cell += (ch == '\t') ? 2 : (g_unichar_iswide(ch) ? 2 : 1);
                }
                sp = g_utf8_next_char(sp);
            }
            int cx = gutter_w + 1 + (cell_x - scroll_cell);
            if (cx >= gutter_w + 1 && cx < code_w) {
                if (*ch_p) {
                    g_autofree char *ch =
                        g_strndup(ch_p, (size_t)(g_utf8_next_char(ch_p) - ch_p));
                    gunichar uch = g_utf8_get_char(ch_p);
                    int cw = g_unichar_iswide(uch) ? 2 : 1;
                    rect(c, cx, sy, cw, 1, ACCENT);
                    label(c, cx, sy, cw, INK, true, ch);
                } else {
                    label(c, cx, sy, 1, ACCENT, true, "▏");
                }
            }
        }
    }

    // AI Builder Pane
    if (st->ai_open && !st->ed_readonly_view) {
        int ax = split_right ? code_w + 1 : 0;
        int ay = split_right ? body_y : body_y + code_h + 1;
        if (split_right) {
            for (int r = 0; r < body_h; r++) {
                label(c, code_w, body_y + r, 1, st->ai_focus ? ACCENT : BORDER, false, "│");
            }
        } else {
            g_autoptr(GString) sep = g_string_sized_new(3 * (size_t)w);
            for (int i = 0; i < w; i++) g_string_append(sep, "─");
            label(c, 0, body_y + code_h, w, st->ai_focus ? ACCENT : BORDER, false, sep->str);
        }
        rect(c, ax, ay, ai_w, ai_h, PANEL);
        int log_y = ay + 1;
        int log_h = MAX(1, ai_h - 3);
        g_autoptr(GPtrArray) wrapped = g_ptr_array_new_with_free_func(g_free);
        if (st->ai_log->len == 0) {
            g_ptr_array_add(wrapped,
                            g_strdup("Describe what to build or refine (e.g. 'add a weather command')."));
        } else {
            for (guint i = 0; i < st->ai_log->len; i++) {
                const char *entry = st->ai_log->pdata[i];
                int mw = MAX(8, ai_w - 3);
                const char *p = entry;
                while (*p) {
                    const char *nl = strchr(p, '\n');
                    size_t avail = nl ? (size_t)(nl - p) : strlen(p);
                    if (avail == 0) {
                        g_ptr_array_add(wrapped, g_strdup(""));
                        p = nl ? nl + 1 : p;
                        continue;
                    }
                    const char *q = p;
                    while (q < p + avail) {
                        const char *s = q;
                        int cnt = 0;
                        while (s < p + avail && cnt < mw) {
                            s = g_utf8_next_char(s);
                            cnt++;
                        }
                        g_ptr_array_add(wrapped, g_strndup(q, (size_t)(s - q)));
                        q = s;
                    }
                    p = nl ? nl + 1 : p + avail;
                }
            }
        }
        int total = (int)wrapped->len;
        int max_sc = MAX(0, total - log_h);
        if (st->ai_log_scroll > 0 && st->ai_log_prev_len > 0 && total != st->ai_log_prev_len) {
            st->ai_log_scroll = MAX(0, st->ai_log_scroll + (total - st->ai_log_prev_len));
        }
        st->ai_log_scroll = CLAMP(st->ai_log_scroll, 0, max_sc);
        st->ai_log_prev_len = total;
        st->ai_log_max_scroll = max_sc;
        bool show_undo = !st->ai_job && st->ai_undo && st->ai_undo->len > 0;
        const char *undo_lbl = " Undo ^Z ";
        int uw = show_undo ? (int)strlen(undo_lbl) : 0;
        int hdr_w = show_undo ? MAX(4, ai_w - 2 - uw - 1) : (ai_w - 2);
        label(c, ax + 1, ay, hdr_w, ACCENT, true,
              st->ai_log_scroll > 0 ? "AI Builder  ↑ scrolled · End bottom"
                                    : "AI Builder  (Ctrl+B focus/toggle)");
        if (show_undo && ai_w >= uw + 14) {
            int ux = ax + ai_w - 1 - uw;
            rect(c, ux, ay, uw, 1, RAISED);
            ui_add_hit(u, ux, ay, uw, HIT_EDITOR_AI_UNDO, 0, NULL, false, true);
            label(c, ux, ay, uw, EMPHASIS, false, undo_lbl);
        }
        int start = MAX(0, max_sc - st->ai_log_scroll);
        for (int i = 0; i < log_h && start + i < total; i++) {
            const char *ln = wrapped->pdata[start + i];
            int col = g_str_has_prefix(ln, "You:") ? ACCENT
                      : (g_str_has_prefix(ln, "Err:") ? REMOVED : TEXT);
            label(c, ax + 1, log_y + i, ai_w - 2, col, false, ln);
        }
        // Prompt box row
        int py = ay + ai_h - 2;
        if (st->ai_job && st->ai_job->session_id == st->ed_session_id) {
            static const char *const sp[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
            g_mutex_lock(&st->ai_job->lock);
            g_autofree char *ls = g_strdup(st->ai_job->live_status ? st->ai_job->live_status : "Thinking…");
            g_mutex_unlock(&st->ai_job->lock);
            g_autofree char *line =
                g_strdup_printf("%s %s", sp[u->motion ? (now / 80000) % G_N_ELEMENTS(sp) : 0], ls);
            label(c, ax + 1, py, MAX(4, ai_w - 9), ACCENT, false, line);
            rect(c, ax + ai_w - 7, py, 6, 1, REMOVED);
            ui_add_hit(u, ax + ai_w - 7, py, 6, HIT_EDITOR_AI_STOP, 0, NULL, false, true);
            label(c, ax + ai_w - 7, py, 6, INK, true, " Stop ");
        } else {
            int pw = MAX(6, ai_w - 9);
            rect(c, ax + 1, py, pw, 1, st->ai_focus ? RAISED : INK);
            ui_add_hit(u, ax + 1, py, pw, HIT_EDITOR_AI_FOCUS, 0, NULL, false, true);
            if (st->ai_focus) {
                ui_editor_line(u, ax + 2, py, pw - 2, st->ai_input->str, st->ai_cursor);
            } else {
                label(c, ax + 2, py, pw - 2, st->ai_input->len ? TEXT : MUTED, false,
                      st->ai_input->len ? st->ai_input->str : "Ask AI to build/edit…");
            }
            rect(c, ax + ai_w - 7, py, 6, 1, ACCENT);
            ui_add_hit(u, ax + ai_w - 7, py, 6, HIT_EDITOR_AI_SEND, 0, NULL, false, true);
            label(c, ax + ai_w - 7, py, 6, INK, true, " Send ");
        }
        label(c, ax + 1, ay + ai_h - 1, ai_w - 2, MUTED, false,
              (st->ai_undo && st->ai_undo->len > 0)
                  ? "Enter send · ^Z undo · Esc back to code"
                  : "Enter send · Esc back to code");
    }

    // Footer bar
    rect(c, 0, h - 1, w, 1, PANEL);
    g_autofree char *foot =
        st->ed_readonly_view
            ? g_strdup_printf(
                  "Line %d/%d · %s · read-only · ↑↓/j/k/PgUp/PgDn scroll · Esc close",
                  st->ed_scroll_y + 1, nlines, lang)
            : g_strdup_printf(
                  "Ln %d, Col %d · %s · ^S save · ^T check · ^B AI%s · ^G rename · ^K del line · Esc close",
                  cur_row + 1, cur_col + 1, lang,
                  (st->ai_undo && st->ai_undo->len > 0) ? " · ^Z undo" : "");
    label(c, 1, h - 1, w - 2, MUTED, false, foot);
}

void editor_scroll(UI *u, int delta) {
    StudioState *st = u->studio;
    if (!st) return;
    if (st->ai_open && !st->ed_readonly_view && st->ai_focus) {
        st->ai_log_scroll = CLAMP(st->ai_log_scroll - delta, 0, st->ai_log_max_scroll);
    } else {
        st->ed_scroll_y = MAX(0, st->ed_scroll_y + delta);
    }
    u->dirty = true;
}

void editor_paste(UI *u, const char *clean, size_t len) {
    StudioState *st = u->studio;
    if (!st || st->ed_readonly_view || !clean || !len) return;
    if (st->ed_editing_filename) {
        g_autofree char *sl = g_strdup(clean);
        for (char *p = sl; *p; p++) {
            if (*p == '\n' || *p == '\r') *p = ' ';
        }
        ui_insert_text(u, st->ed_filename, &st->ed_filename_cursor, sl, strlen(sl));
        editor_revalidate(st);
    } else if (st->ai_focus) {
        ui_insert_text(u, st->ai_input, &st->ai_cursor, clean, len);
    } else {
        g_string_insert_len(st->ed_buf, (gssize)st->ed_cursor, clean, (gssize)len);
        st->ed_cursor += len;
        st->ed_dirty = true;
        st->ed_follow_cursor = true;
    }
    u->dirty = true;
}

void editor_key(UI *u, ot_input_event e, const uint8_t *payload) {
    StudioState *st = u->studio;
    if (!st) return;
    uint32_t code = e.code;
    bool ctrl = (e.modifiers & OT_INPUT_MOD_CTRL) != 0;
    uint32_t lkey = (code >= 'A' && code <= 'Z') ? code + 32 : code;

    if (st->ed_readonly_view) {
        if (code == OT_INPUT_KEY_ESCAPE || lkey == 'q') {
            editor_leave(u);
            ui_open_page(u, STUDIO);
            return;
        }
        int page_step = MAX(1, st->ed_vis_lines - 2);
        if (code == OT_INPUT_KEY_UP || lkey == 'k') {
            st->ed_scroll_y = MAX(0, st->ed_scroll_y - 1);
        } else if (code == OT_INPUT_KEY_DOWN || lkey == 'j') {
            st->ed_scroll_y++;
        } else if (code == OT_INPUT_KEY_PAGE_UP || (ctrl && lkey == 'u')) {
            st->ed_scroll_y = MAX(0, st->ed_scroll_y - page_step);
        } else if (code == OT_INPUT_KEY_PAGE_DOWN || (ctrl && lkey == 'd') || code == ' ') {
            st->ed_scroll_y += page_step;
        } else if (code == OT_INPUT_KEY_HOME || lkey == 'g') {
            st->ed_scroll_y = 0;
        } else if (code == OT_INPUT_KEY_END || code == 'G') {
            st->ed_scroll_y = 1000000;
        } else if (code == OT_INPUT_KEY_LEFT || lkey == 'h') {
            st->ed_scroll_x = MAX(0, st->ed_scroll_x - 4);
        } else if (code == OT_INPUT_KEY_RIGHT || lkey == 'l') {
            st->ed_scroll_x += 4;
        } else if ((ctrl && lkey == 'b') || (ctrl && lkey == 's')) {
            editor_set_banner(st,
                              "Built-in/addon skills are read-only — AI editor and editing are disabled.",
                              false);
        }
        return;
    }

    if (st->ed_confirm_discard) {
        if (lkey == 'y' || code == OT_INPUT_KEY_ENTER) {
            st->ed_confirm_discard = false;
            st->ed_dirty = false;
            editor_leave(u);
            ui_open_page(u, STUDIO);
        } else if (lkey == 'n' || code == OT_INPUT_KEY_ESCAPE) {
            st->ed_confirm_discard = false;
        }
        return;
    }

    if (ctrl && lkey == 's') {
        editor_save(u);
        return;
    }
    if (ctrl && lkey == 't') {
        editor_revalidate(st);
        editor_set_banner(st, NULL, false);
        return;
    }
    if (ctrl && lkey == 'g') {
        st->ed_editing_filename = !st->ed_editing_filename;
        st->ai_focus = false;
        st->ed_filename_cursor = st->ed_filename->len;
        return;
    }
    if (ctrl && lkey == 'z' && !st->ed_editing_filename) {
        editor_ai_undo(u);
        return;
    }
    if (ctrl && lkey == 'b') {
        if (!st->ai_open) {
            st->ai_open = true;
            st->ai_focus = true;
        } else if (!st->ai_focus) {
            st->ai_focus = true;
        } else {
            st->ai_open = false;
            st->ai_focus = false;
        }
        st->ed_editing_filename = false;
        return;
    }

    if (st->ed_editing_filename) {
        if (code == OT_INPUT_KEY_ESCAPE || code == OT_INPUT_KEY_ENTER) {
            st->ed_editing_filename = false;
            editor_revalidate(st);
            return;
        }
        ui_edit_key(u, st->ed_filename, &st->ed_filename_cursor, e, payload);
        return;
    }

    if (st->ai_focus) {
        if (code == OT_INPUT_KEY_ESCAPE) {
            if (st->ai_job && st->ai_job->session_id == st->ed_session_id) {
                g_atomic_int_set(&st->ai_job->cancel, 1);
            } else {
                st->ai_focus = false;
            }
            return;
        }
        if (code == OT_INPUT_KEY_ENTER) {
            editor_start_ai_build(u);
            return;
        }
        if (code == OT_INPUT_KEY_PAGE_UP) {
            st->ai_log_scroll = CLAMP(st->ai_log_scroll + 5, 0, st->ai_log_max_scroll);
            return;
        }
        if (code == OT_INPUT_KEY_PAGE_DOWN) {
            st->ai_log_scroll = CLAMP(st->ai_log_scroll - 5, 0, st->ai_log_max_scroll);
            return;
        }
        if (code == OT_INPUT_KEY_END && st->ai_input->len == 0 && st->ai_log_scroll > 0) {
            st->ai_log_scroll = 0;
            return;
        }
        ui_edit_key(u, st->ai_input, &st->ai_cursor, e, payload);
        return;
    }

    if (code == OT_INPUT_KEY_ESCAPE) {
        if (st->ed_dirty) {
            st->ed_confirm_discard = true;
        } else {
            editor_leave(u);
            ui_open_page(u, STUDIO);
        }
        return;
    }

    GString *b = st->ed_buf;
    if (ctrl && lkey == 'k') {
        size_t ls = ed_line_start(b, st->ed_cursor);
        size_t le = ed_line_end(b, st->ed_cursor);
        if (le < b->len && b->str[le] == '\n') le++;
        g_string_erase(b, (gssize)ls, (gssize)(le - ls));
        st->ed_cursor = MIN(ls, b->len);
        st->ed_dirty = true;
        st->ed_follow_cursor = true;
        return;
    }
    if (ctrl && code == OT_INPUT_KEY_HOME) {
        st->ed_cursor = 0;
        st->ed_follow_cursor = true;
        return;
    }
    if (ctrl && code == OT_INPUT_KEY_END) {
        st->ed_cursor = b->len;
        st->ed_follow_cursor = true;
        return;
    }
    if (code == OT_INPUT_KEY_HOME) {
        st->ed_cursor = ed_line_start(b, st->ed_cursor);
        st->ed_follow_cursor = true;
        return;
    }
    if (code == OT_INPUT_KEY_END) {
        st->ed_cursor = ed_line_end(b, st->ed_cursor);
        st->ed_follow_cursor = true;
        return;
    }
    if (code == OT_INPUT_KEY_PAGE_UP || code == OT_INPUT_KEY_PAGE_DOWN) {
        int col = 0;
        int row = ed_cursor_row_col(b, st->ed_cursor, &col);
        int jump = MAX(1, st->ed_vis_lines - 2);
        row = MAX(0, row + (code == OT_INPUT_KEY_PAGE_UP ? -jump : jump));
        st->ed_cursor = ed_pos_from_row_col(b, row, col);
        st->ed_follow_cursor = true;
        return;
    }
    if (code == OT_INPUT_KEY_TAB) {
        g_string_insert_len(b, (gssize)st->ed_cursor, "  ", 2);
        st->ed_cursor += 2;
        st->ed_dirty = true;
        st->ed_follow_cursor = true;
        return;
    }
    if (code == OT_INPUT_KEY_ENTER) {
        // Preserve leading indentation of the current line
        size_t ls = ed_line_start(b, st->ed_cursor);
        size_t ind = ls;
        while (ind < st->ed_cursor && (b->str[ind] == ' ' || b->str[ind] == '\t')) ind++;
        g_autofree char *nl = g_strndup(b->str + ls, ind - ls);
        g_string_insert_c(b, (gssize)st->ed_cursor, '\n');
        st->ed_cursor++;
        if (nl && *nl) {
            g_string_insert(b, (gssize)st->ed_cursor, nl);
            st->ed_cursor += strlen(nl);
        }
        st->ed_dirty = true;
        st->ed_follow_cursor = true;
        editor_set_banner(st, NULL, false);
        return;
    }

    size_t prev_len = b->len;
    ui_edit_key(u, b, &st->ed_cursor, e, payload);
    st->ed_follow_cursor = true;
    if (b->len != prev_len) {
        st->ed_dirty = true;
        editor_set_banner(st, NULL, false);
    }
}

bool editor_handle_hit(UI *u, Hit hit, ot_input_event e) {
    StudioState *st = u->studio;
    if (!st) return false;
    if (hit.action == HIT_EDITOR_CLOSE) {
        if (st->ed_readonly_view) {
            editor_leave(u);
            ui_open_page(u, STUDIO);
        } else if (st->ed_dirty) {
            st->ed_confirm_discard = true;
        } else {
            editor_leave(u);
            ui_open_page(u, STUDIO);
        }
        return true;
    }
    if (st->ed_readonly_view) return false;
    switch (hit.action) {
    case HIT_EDITOR_SAVE:
        editor_save(u);
        return true;
    case HIT_EDITOR_VALIDATE:
        editor_revalidate(st);
        editor_set_banner(st, NULL, false);
        return true;
    case HIT_EDITOR_AI_TOGGLE:
        st->ai_open = !st->ai_open;
        st->ai_focus = st->ai_open;
        st->ed_editing_filename = false;
        return true;
    case HIT_EDITOR_FMT:
        if (st->ed_kind == STUDIO_KIND_PACK || st->ed_kind == STUDIO_KIND_AGENT) {
            st->ed_prefer_ini = !st->ed_prefer_ini;
            g_autofree char *fn = NULL;
            g_autofree char *tpl = studio_template_for(st->ed_kind, st->ed_prefer_ini, &fn);
            if (!st->ed_dirty && fn && tpl) {
                g_string_assign(st->ed_filename, fn);
                st->ed_filename_cursor = st->ed_filename->len;
                g_string_assign(st->ed_buf, tpl);
                st->ed_cursor = 0;
            }
            editor_revalidate(st);
        }
        return true;
    case HIT_EDITOR_SCOPE:
        st->ed_workspace_scope = !st->ed_workspace_scope;
        return true;
    case HIT_EDITOR_FILENAME:
        st->ed_editing_filename = true;
        st->ai_focus = false;
        st->ed_filename_cursor = st->ed_filename->len;
        return true;
    case HIT_EDITOR_LINE:
        st->ed_editing_filename = false;
        st->ai_focus = false;
        {
            int rel_col = MAX(0, e.x - st->ed_code_x) + st->ed_scroll_x;
            st->ed_cursor = ed_pos_from_row_col(st->ed_buf, hit.arg, rel_col);
            st->ed_follow_cursor = true;
        }
        return true;
    case HIT_EDITOR_AI_FOCUS:
        st->ai_focus = true;
        st->ed_editing_filename = false;
        return true;
    case HIT_EDITOR_AI_SEND:
        editor_start_ai_build(u);
        return true;
    case HIT_EDITOR_AI_STOP:
        if (st->ai_job) g_atomic_int_set(&st->ai_job->cancel, 1);
        return true;
    case HIT_EDITOR_AI_UNDO:
        editor_ai_undo(u);
        return true;
    case HIT_EDITOR_DISCARD_CONFIRM:
        st->ed_confirm_discard = false;
        if (hit.arg) {
            st->ed_dirty = false;
            editor_leave(u);
            ui_open_page(u, STUDIO);
        }
        return true;
    default:
        return false;
    }
}
