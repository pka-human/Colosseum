#include "builder.h"
#include "agent.h"
#include "lua_pack.h"
#include "mcp.h"
#include "tools.h"
#include "web_assets.h"
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <string.h>

void studio_validation_free(StudioValidation *v) {
    if (!v) {
        return;
    }
    g_free(v->filename);
    g_free(v->name);
    g_free(v->error);
    if (v->commands) {
        g_ptr_array_unref(v->commands);
    }
    if (v->skills) {
        g_ptr_array_unref(v->skills);
    }
    g_free(v);
}

StudioValidation *studio_validation_copy(const StudioValidation *src) {
    if (!src) {
        return NULL;
    }
    StudioValidation *dst = g_new0(StudioValidation, 1);
    dst->valid = src->valid;
    dst->filename = g_strdup(src->filename);
    dst->name = g_strdup(src->name);
    dst->is_agent = src->is_agent;
    dst->error = g_strdup(src->error);
    dst->commands = g_ptr_array_new_with_free_func(g_free);
    for (guint i = 0; src->commands && i < src->commands->len; i++) {
        g_ptr_array_add(dst->commands, g_strdup(src->commands->pdata[i]));
    }
    dst->skills = g_ptr_array_new_with_free_func(g_free);
    for (guint i = 0; src->skills && i < src->skills->len; i++) {
        g_ptr_array_add(dst->skills, g_strdup(src->skills->pdata[i]));
    }
    return dst;
}

static char *normalize_studio_filename(StudioKind kind, bool prefer_ini, const char *filename) {
    const char *raw =
        (filename && *filename)
            ? filename
            : (kind == STUDIO_KIND_SKILL
                   ? "my-skill.md"
                   : (kind == STUDIO_KIND_MCP
                          ? "mcp.json"
                          : (kind == STUDIO_KIND_AGENT
                                 ? (prefer_ini ? "agent.ini" : "agent.lua")
                                 : (prefer_ini ? "addon.ini" : "addon.lua"))));
    g_autofree char *base = g_path_get_basename(raw);
    if (kind == STUDIO_KIND_SKILL) {
        if (!g_str_has_suffix(base, ".md") && !g_str_has_suffix(base, ".markdown")) {
            return g_strconcat(base, ".md", NULL);
        }
    } else if (kind == STUDIO_KIND_MCP) {
        if (!g_str_has_suffix(base, ".json")) {
            return g_strconcat(base, ".json", NULL);
        }
    } else {
        if (!g_str_has_suffix(base, ".lua") && !g_str_has_suffix(base, ".ini")) {
            return g_strconcat(base, prefer_ini ? ".ini" : ".lua", NULL);
        }
    }
    return g_steal_pointer(&base);
}

static bool json_obj_has_nonempty_str(JsonObject *o, const char *k) {
    if (!o || !json_object_has_member(o, k) || json_object_get_null_member(o, k)) {
        return false;
    }
    JsonNode *n = json_object_get_member(o, k);
    if (!n || !JSON_NODE_HOLDS_VALUE(n) || json_node_get_value_type(n) != G_TYPE_STRING) {
        return false;
    }
    const char *s = json_node_get_string(n);
    return s && *s;
}

static bool validate_mcp_server_obj(const char *sname, JsonObject *so, char **err_out) {
    if (!sname || !*sname || !profile_valid_slug(sname)) {
        if (err_out) {
            *err_out = g_strdup_printf("Invalid MCP server name '%s'", sname ? sname : "");
        }
        return false;
    }
    bool has_cmd = json_obj_has_nonempty_str(so, "command");
    bool has_url = json_obj_has_nonempty_str(so, "url");
    if (!has_cmd && !has_url) {
        if (err_out) {
            *err_out = g_strdup_printf("MCP server '%s' must specify 'command' or 'url'", sname);
        }
        return false;
    }
    return true;
}

StudioValidation *studio_validate_draft(StudioKind kind, bool prefer_ini, const char *filename,
                                        const char *code) {
    StudioValidation *v = g_new0(StudioValidation, 1);
    v->filename = normalize_studio_filename(kind, prefer_ini, filename);
    v->commands = g_ptr_array_new_with_free_func(g_free);
    v->skills = g_ptr_array_new_with_free_func(g_free);
    v->is_agent = (kind == STUDIO_KIND_AGENT);

    if (!code || !*code) {
        v->error = g_strdup("draft body is empty");
        return v;
    }

    if (kind == STUDIO_KIND_SKILL) {
        const char *p = code;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            p++;
        }
        if (!g_str_has_prefix(p, "---")) {
            v->error = g_strdup(
                "SKILL.md must start with YAML frontmatter (---, name:, description:, ---)");
            return v;
        }
        const char *fm_start = strchr(p, '\n');
        if (!fm_start) {
            v->error = g_strdup("Incomplete YAML frontmatter header");
            return v;
        }
        fm_start++;
        const char *fm_end = NULL;
        const char *scan = fm_start;
        while (*scan) {
            const char *nl = strchr(scan, '\n');
            size_t llen = nl ? (size_t)(nl - scan) : strlen(scan);
            g_autofree char *ln = g_strstrip(g_strndup(scan, llen));
            if (g_str_equal(ln, "---") || g_str_equal(ln, "...")) {
                fm_end = nl ? nl + 1 : scan + llen;
                break;
            }
            if (!nl) {
                break;
            }
            scan = nl + 1;
        }
        if (!fm_end) {
            v->error = g_strdup("Missing closing --- for YAML frontmatter");
            return v;
        }
        g_autofree char *fm = g_strndup(fm_start, (size_t)(scan - fm_start));
        g_autofree char *sk_name = NULL;
        bool has_desc = false;
        g_auto(GStrv) flines = g_strsplit(fm, "\n", -1);
        for (char **lp = flines; *lp; lp++) {
            char *ln = g_strstrip(*lp);
            if (g_str_has_prefix(ln, "name:")) {
                char *val = g_strstrip(ln + 5);
                if (*val == '"' || *val == '\'') {
                    size_t vl = strlen(val);
                    if (vl >= 2 && val[vl - 1] == val[0]) {
                        val[vl - 1] = '\0';
                        val++;
                    }
                }
                if (*val) {
                    g_free(sk_name);
                    sk_name = g_strdup(val);
                }
            } else if (g_str_has_prefix(ln, "description:")) {
                char *val = g_strstrip(ln + 12);
                if (*val) {
                    has_desc = true;
                }
            }
        }
        if (!sk_name || !*sk_name) {
            v->error = g_strdup("YAML frontmatter is missing name: <slug>");
            return v;
        }
        if (!profile_valid_skill_name(sk_name)) {
            v->error = g_strdup_printf("Invalid skill slug '%s'", sk_name);
            return v;
        }
        if (!has_desc) {
            v->error = g_strdup("YAML frontmatter is missing description: <trigger>");
            return v;
        }
        const char *body_p = fm_end;
        while (*body_p == ' ' || *body_p == '\t' || *body_p == '\r' || *body_p == '\n') {
            body_p++;
        }
        if (!*body_p) {
            v->error = g_strdup("SKILL.md body after frontmatter is empty");
            return v;
        }
        v->valid = true;
        v->name = g_strdup(sk_name);
        g_free(v->filename);
        v->filename = g_strdup_printf("%s.md", sk_name);
        g_ptr_array_add(v->skills, g_strdup(sk_name));
        return v;
    }

    if (kind == STUDIO_KIND_MCP) {
        g_autoptr(JsonParser) jp = json_parser_new();
        g_autoptr(GError) gerr = NULL;
        if (!json_parser_load_from_data(jp, code, -1, &gerr)) {
            v->error = g_strdup(gerr ? gerr->message : "Invalid JSON");
            return v;
        }
        JsonNode *root = json_parser_get_root(jp);
        if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
            v->error = g_strdup("MCP JSON root must be an object");
            return v;
        }
        JsonObject *ro = json_node_get_object(root);
        if (json_object_has_member(ro, "mcpServers") &&
            JSON_NODE_HOLDS_OBJECT(json_object_get_member(ro, "mcpServers"))) {
            JsonObject *servers = json_object_get_object_member(ro, "mcpServers");
            GList *members = json_object_get_members(servers);
            if (!members) {
                v->error = g_strdup("mcpServers object is empty");
                return v;
            }
            for (GList *it = members; it; it = it->next) {
                const char *sname = it->data;
                JsonNode *sn = json_object_get_member(servers, sname);
                if (!sn || !JSON_NODE_HOLDS_OBJECT(sn)) {
                    v->error = g_strdup_printf("MCP server '%s' must be an object", sname);
                    g_list_free(members);
                    return v;
                }
                g_autofree char *serr = NULL;
                if (!validate_mcp_server_obj(sname, json_node_get_object(sn), &serr)) {
                    v->error = g_steal_pointer(&serr);
                    g_list_free(members);
                    return v;
                }
                g_ptr_array_add(v->commands, g_strdup(sname));
            }
            g_list_free(members);
            v->valid = true;
            v->name = g_strdup(v->commands->len == 1 ? (const char *)v->commands->pdata[0]
                                                     : "mcpServers");
            return v;
        }
        if (json_obj_has_nonempty_str(ro, "command") || json_obj_has_nonempty_str(ro, "url")) {
            g_autofree char *fallback = NULL;
            if (json_obj_has_nonempty_str(ro, "name")) {
                fallback = g_strdup(json_object_get_string_member(ro, "name"));
            } else {
                fallback = g_strdup(v->filename);
                char *dot = strrchr(fallback, '.');
                if (dot) {
                    *dot = '\0';
                }
            }
            g_autofree char *serr = NULL;
            if (!validate_mcp_server_obj(fallback, ro, &serr)) {
                v->error = g_steal_pointer(&serr);
                return v;
            }
            v->valid = true;
            v->name = g_steal_pointer(&fallback);
            g_ptr_array_add(v->commands, g_strdup(v->name));
            return v;
        }
        v->error = g_strdup("Expected {\"mcpServers\": {...}} or server with 'command'/'url'");
        return v;
    }

    // STUDIO_KIND_PACK or STUDIO_KIND_AGENT
    g_autofree char *tmp_dir = g_dir_make_tmp("colo-studio-check-XXXXXX", NULL);
    if (!tmp_dir) {
        v->error = g_strdup("failed to allocate temp validation directory");
        return v;
    }
    bool as_agent = (kind == STUDIO_KIND_AGENT);
    g_autofree char *tmp_file = g_build_filename(tmp_dir, v->filename, NULL);
    g_autoptr(GError) gerr = NULL;
    if (!g_file_set_contents(tmp_file, code, -1, &gerr)) {
        v->error = g_strdup(gerr ? gerr->message : "failed to write temp draft");
        g_rmdir(tmp_dir);
        return v;
    }

    ProtocolProfile *probe = profile_new_default();
    guint before_n = probe->packs->len;
    char verr[512] = {0};
    bool ok = g_str_has_suffix(tmp_file, ".lua")
                  ? lua_pack_validate_file(probe, tmp_file, verr, sizeof verr)
                  : profile_load_pack_file(probe, tmp_file, verr, sizeof verr);
    if (ok && probe->packs->len > before_n) {
        PackInfo *added = probe->packs->pdata[probe->packs->len - 1];
        if (as_agent && !added->is_agent) {
            v->error = g_strdup("Agent manifest must set agent = true");
        } else if (!as_agent && added->is_agent) {
            v->error = g_strdup("Pack manifest must NOT set agent = true (use Agents tab)");
        } else {
            v->valid = true;
            v->name = g_strdup(added->name ? added->name : "");
            v->is_agent = added->is_agent;
            for (guint i = 0; probe->commands && i < probe->commands->len; i++) {
                const CommandSpec *c = probe->commands->pdata[i];
                if (c->custom && c->pack_name &&
                    g_ascii_strcasecmp(c->pack_name, added->name) == 0) {
                    g_ptr_array_add(v->commands, g_strdup(c->name));
                }
            }
            for (guint i = 0; probe->addon_skills && i < probe->addon_skills->len; i++) {
                const AddonSkill *sk = probe->addon_skills->pdata[i];
                if (sk->pack_name && g_ascii_strcasecmp(sk->pack_name, added->name) == 0) {
                    g_ptr_array_add(v->skills, g_strdup(sk->name));
                }
            }
        }
    } else {
        v->error = g_strdup(verr[0] ? verr : "validation failed");
    }

    profile_free(probe);
    g_unlink(tmp_file);
    g_rmdir(tmp_dir);
    return v;
}

char *studio_template_for(StudioKind kind, bool prefer_ini, char **default_filename_out) {
    if (kind == STUDIO_KIND_SKILL) {
        if (default_filename_out) *default_filename_out = g_strdup("my-skill.md");
        return g_strdup(
            "---\n"
            "name: my-skill\n"
            "description: Load when working on <task or file type>. Describe the trigger clearly.\n"
            "---\n"
            "\n"
            "# My Skill\n"
            "\n"
            "## Workflow\n"
            "1. Inspect relevant files first with `&read` / `&grep`.\n"
            "2. Apply targeted changes and verify the result.\n"
            "\n"
            "## Rules\n"
            "- Keep instructions concrete and actionable.\n"
            "- Avoid filler prose.\n");
    }
    if (kind == STUDIO_KIND_MCP) {
        if (default_filename_out) *default_filename_out = g_strdup("mcp.json");
        return g_strdup(
            "{\n"
            "  \"mcpServers\": {\n"
            "    \"example\": {\n"
            "      \"command\": \"npx\",\n"
            "      \"args\": [\"-y\", \"@modelcontextprotocol/server-filesystem\", \".\"],\n"
            "      \"enabled\": true\n"
            "    }\n"
            "  }\n"
            "}\n");
    }
    if (kind == STUDIO_KIND_AGENT) {
        if (prefer_ini) {
            if (default_filename_out) *default_filename_out = g_strdup("my-agent.ini");
            return g_strdup(
                "[agent]\n"
                "name = my-agent\n"
                "description = Focused custom agent\n"
                "agent = true\n"
                "agent_name = Specialist\n"
                "role = a concise, pragmatic specialist\n"
                "enable_packs = core, fs, exec\n"
                "disable_packs = browser\n"
                "replace_prompt = false\n"
                "system_prompt = Always explain trade-offs briefly before editing.\n");
        }
        if (default_filename_out) *default_filename_out = g_strdup("my-agent.lua");
        return g_strdup(
            "return {\n"
            "  name = \"my-agent\",\n"
            "  description = \"Focused custom agent\",\n"
            "  agent = true,\n"
            "  agent_name = \"Specialist\",\n"
            "  role = \"a concise, pragmatic specialist\",\n"
            "  enable_packs = { \"core\", \"fs\", \"exec\" },\n"
            "  disable_packs = { \"browser\" },\n"
            "  replace_prompt = false,\n"
            "  system_prompt = \"Always explain trade-offs briefly before editing.\",\n"
            "}\n");
    }
    if (prefer_ini) {
        if (default_filename_out) *default_filename_out = g_strdup("my-pack.ini");
        return g_strdup(
            "[pack]\n"
            "name = my-pack\n"
            "description = Custom command pack\n"
            "enabled = true\n"
            "instructions = Use &hello to greet the user.\n"
            "\n"
            "[command.hello]\n"
            "signature = &hello [name]\n"
            "description = Return a short greeting.\n"
            "header = true\n"
            "body = false\n"
            "timeout = 10\n"
            "exec = echo \"Hello, ${COLO_ARG:-world}!\"\n");
    }
    if (default_filename_out) *default_filename_out = g_strdup("my-pack.lua");
    return g_strdup(
        "return {\n"
        "  name = \"my-pack\",\n"
        "  description = \"Custom LuaJIT command pack\",\n"
        "  enabled = true,\n"
        "  instructions = \"Use &hello to run a fast Lua helper.\",\n"
        "  commands = {\n"
        "    hello = {\n"
        "      signature = \"&hello [name]\",\n"
        "      description = \"Return a short greeting.\",\n"
        "      header = true,\n"
        "      body = false,\n"
        "      run = function(ctx)\n"
        "        local who = (ctx.arg and ctx.arg ~= \"\") and ctx.arg or \"world\"\n"
        "        return colo.ok(\"Hello, \" .. who .. \"!\")\n"
        "      end,\n"
        "    },\n"
        "  },\n"
        "}\n");
}

void studio_ai_result_free(StudioAiResult *r) {
    if (!r) {
        return;
    }
    g_free(r->filename);
    g_free(r->code);
    studio_validation_free(r->validation);
    g_free(r->message);
    g_free(r->ask_question);
    g_free(r->ask_body);
    g_free(r->error);
    g_free(r);
}

static void sb_rm_tree_no_follow(const char *path) {
    if (!path || !*path) {
        return;
    }
    if (g_file_test(path, G_FILE_TEST_IS_DIR) && !g_file_test(path, G_FILE_TEST_IS_SYMLINK)) {
        GDir *d = g_dir_open(path, 0, NULL);
        if (d) {
            const char *fn;
            while ((fn = g_dir_read_name(d)) != NULL) {
                g_autofree char *child = g_build_filename(path, fn, NULL);
                sb_rm_tree_no_follow(child);
            }
            g_dir_close(d);
        }
        g_rmdir(path);
    } else {
        g_unlink(path);
    }
}

static void sb_sync_draft_to_sandbox(const char *sandbox_dir, const char *filename,
                                     const char *code) {
    if (!sandbox_dir || !*sandbox_dir || !filename || !*filename || !code || !*code) {
        return;
    }
    g_autofree char *base = g_path_get_basename(filename);
    if (!base || !*base || g_str_equal(base, ".") || g_str_equal(base, "..")) {
        return;
    }
    g_autofree char *full = g_build_filename(sandbox_dir, base, NULL);
    g_file_set_contents(full, code, -1, NULL);
}

typedef struct {
    StudioKind kind;
    bool prefer_ini;
    char *filename;
    char *code;
    char *sandbox_dir;
    bool has_draft;
    StudioValidation *validation;
    char *installed_summary;
    const StudioAiCallbacks *cb;
    Agent *agent;
} StudioBuilderCtx;

static void sb_on_status(const char *text, void *ud) {
    StudioBuilderCtx *ctx = ud;
    if (ctx->cb && ctx->cb->should_cancel && ctx->cb->should_cancel(ctx->cb->userdata)) {
        if (ctx->agent) {
            agent_cancel(ctx->agent);
        }
        return;
    }
    if (ctx->cb && ctx->cb->on_status && text && *text) {
        ctx->cb->on_status(text, ctx->cb->userdata);
    }
}

static void sb_on_stream_cancel_check(const char *text, void *ud) {
    (void)text;
    StudioBuilderCtx *ctx = ud;
    if (ctx->cb && ctx->cb->should_cancel && ctx->cb->should_cancel(ctx->cb->userdata)) {
        if (ctx->agent) {
            agent_cancel(ctx->agent);
        }
    }
}

static void sb_on_tool_start(const char *name, const char *arg, const char *body, void *ud) {
    (void)body;
    StudioBuilderCtx *ctx = ud;
    if (ctx->cb && ctx->cb->on_status) {
        g_autofree char *s =
            (arg && *arg) ? g_strdup_printf("&%s %s", name, arg) : g_strdup_printf("&%s", name);
        ctx->cb->on_status(s, ctx->cb->userdata);
    }
}

static char *sb_tool_hook(const CommandSpec *spec, const char *argument, const char *body,
                          const char **kind, void *userdata) {
    StudioBuilderCtx *ctx = userdata;
    if (!spec || !spec->name) {
        *kind = "err";
        return g_strdup("unknown tool");
    }
    if (g_str_equal(spec->name, "list_installed")) {
        *kind = "out";
        return g_strdup(ctx->installed_summary && *ctx->installed_summary
                            ? ctx->installed_summary
                            : "(none)");
    }
    if (g_str_equal(spec->name, "get_draft")) {
        *kind = "out";
        if (!ctx->code || !*ctx->code) {
            return g_strdup_printf("Draft is currently empty (filename: %s).",
                                   ctx->filename ? ctx->filename : "draft");
        }
        return g_strdup_printf("Filename: %s\nValid: %s\n\n%s",
                               ctx->filename ? ctx->filename : "draft",
                               (ctx->validation && ctx->validation->valid) ? "yes" : "no",
                               ctx->code);
    }
    if (g_str_equal(spec->name, "set_draft")) {
        g_autofree char *fn = g_strstrip(g_strdup(argument ? argument : ""));
        const char *use_fn = *fn ? fn : ctx->filename;
        StudioValidation *v = studio_validate_draft(ctx->kind, ctx->prefer_ini, use_fn, body ? body : "");
        g_free(ctx->filename);
        ctx->filename = g_strdup(v->filename);
        g_free(ctx->code);
        ctx->code = g_strdup(body ? body : "");
        ctx->has_draft = ctx->code && *ctx->code;
        studio_validation_free(ctx->validation);
        ctx->validation = v;
        if (ctx->kind == STUDIO_KIND_PACK || ctx->kind == STUDIO_KIND_AGENT) {
            sb_sync_draft_to_sandbox(ctx->sandbox_dir, ctx->filename, ctx->code);
        }
        if (ctx->cb && ctx->cb->on_draft) {
            ctx->cb->on_draft(ctx->validation, ctx->code, ctx->cb->userdata);
        }
        if (v->valid) {
            *kind = "out";
            return g_strdup_printf("valid: file=%s name=%s", v->filename ? v->filename : "",
                                   v->name ? v->name : "");
        }
        *kind = "err";
        return g_strdup_printf("validation error: %s", v->error ? v->error : "invalid draft");
    }
    *kind = "err";
    return g_strdup_printf("unsupported builder tool: %s", spec->name);
}

static char *sb_extract_fenced(const char *text, StudioKind kind, bool prefer_ini) {
    if (!text || !*text) {
        return NULL;
    }
    const char *p = strstr(text, "```");
    while (p) {
        p += 3;
        const char *nl = strchr(p, '\n');
        if (!nl) {
            break;
        }
        g_autofree char *lang = g_strstrip(g_strndup(p, (size_t)(nl - p)));
        const char *end = strstr(nl + 1, "\n```");
        if (!end) {
            end = strstr(nl + 1, "```");
        }
        if (end && end > nl + 1) {
            bool match =
                kind == STUDIO_KIND_SKILL
                    ? (!*lang || g_ascii_strcasecmp(lang, "md") == 0 ||
                       g_ascii_strcasecmp(lang, "markdown") == 0)
                    : (kind == STUDIO_KIND_MCP
                           ? (!*lang || g_ascii_strcasecmp(lang, "json") == 0)
                           : (!*lang || g_ascii_strcasecmp(lang, prefer_ini ? "ini" : "lua") == 0 ||
                              g_ascii_strcasecmp(lang, "lua") == 0 ||
                              g_ascii_strcasecmp(lang, "ini") == 0));
            if (match) {
                return g_strndup(nl + 1, (size_t)(end - (nl + 1)));
            }
        }
        p = end ? strstr(end + 3, "```") : NULL;
    }
    return NULL;
}

static void sb_free_cfg(ColoConfig *c) {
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
}

StudioAiResult *studio_ai_build(const ColoConfig *cfg, const ProtocolProfile *cur_prof,
                                const char *workspace_root, StudioKind kind, bool prefer_ini,
                                const char *filename, const char *current_code, const char *prompt,
                                GPtrArray *history_lines, const StudioAiCallbacks *cb) {
    StudioAiResult *res = g_new0(StudioAiResult, 1);
    if (!cfg || !config_is_connected(cfg)) {
        res->error = g_strdup("No LLM provider/model configured. Connect a provider first.");
        return res;
    }
    if (!prompt || !*prompt) {
        res->error = g_strdup("Empty builder prompt.");
        return res;
    }

    ColoConfig run_cfg = {0};
    run_cfg.provider_kind = g_strdup(cfg->provider_kind);
    run_cfg.base_url = g_strdup(cfg->base_url);
    run_cfg.api_key = g_strdup(cfg->api_key);
    run_cfg.model = g_strdup(cfg->model);
    run_cfg.model_explore = g_strdup(cfg->model_explore);
    run_cfg.model_work = g_strdup(cfg->model_work);
    run_cfg.model_review = g_strdup(cfg->model_review);
    run_cfg.model_title = g_strdup(cfg->model_title);
    run_cfg.gladius_bin = g_strdup(cfg->gladius_bin);
    run_cfg.gladius_account = g_strdup(cfg->gladius_account);
    run_cfg.gladius_auto_start = cfg->gladius_auto_start;
    const char *ua = config_effective_user_agent(cfg);
    run_cfg.user_agent = g_strdup(ua ? ua : "");
    run_cfg.effort = g_strdup(cfg->effort ? cfg->effort : "medium");
    run_cfg.context_window = cfg->context_window;
    run_cfg.context_window_manual = cfg->context_window_manual;
    run_cfg.max_tokens = cfg->max_tokens;
    run_cfg.max_tokens_manual = cfg->max_tokens_manual;
    run_cfg.use_primer = cfg->use_primer;
    run_cfg.memo_protocol = cfg->memo_protocol;
    run_cfg.active_provider = g_strdup("");

    g_autoptr(GString) inst = g_string_new(NULL);
    if (kind == STUDIO_KIND_SKILL) {
        g_string_append(inst, "Installed skills:\n");
        g_autoptr(GPtrArray) sks = tools_collect_skills(workspace_root, cur_prof);
        for (guint i = 0; sks && i < sks->len; i++) {
            const SkillInfo *sk = sks->pdata[i];
            g_string_append_printf(inst, "- %s (%s): %s\n", sk->name ? sk->name : "",
                                   sk->source ? sk->source : "skill",
                                   sk->description ? sk->description : "");
        }
    } else if (kind == STUDIO_KIND_MCP) {
        g_string_append(inst, "Installed MCP servers:\n");
        g_autoptr(GPtrArray) srvs = mcp_snapshot_servers();
        for (guint i = 0; srvs && i < srvs->len; i++) {
            const McpServerInfo *m = srvs->pdata[i];
            g_string_append_printf(inst, "- %s (%s, %s)\n", m->name ? m->name : "",
                                   m->transport == MCP_TRANSPORT_HTTP ? "http" : "stdio",
                                   m->enabled ? "on" : "off");
        }
    } else if (cur_prof && cur_prof->packs) {
        g_string_append(inst, "Built-in packs: core, fs, exec, web, vision, subagents, skills, mcp, browser\nInstalled custom packs & agents:\n");
        for (guint i = 0; i < cur_prof->packs->len; i++) {
            const PackInfo *pk = cur_prof->packs->pdata[i];
            if (!pk->builtin) {
                g_string_append_printf(inst, "- %s (%s): %s\n", pk->name,
                                       pk->is_agent ? "agent" : "pack",
                                       pk->description ? pk->description : "");
            }
        }
    }

    ProtocolProfile *prof = profile_new_minimal(
        kind == STUDIO_KIND_SKILL ? "Colosseum Skill Studio"
                                  : (kind == STUDIO_KIND_MCP ? "Colosseum MCP Studio"
                                                             : "Colosseum Pack Studio"),
        "a sandboxed authoring assistant");
    profile_set_say(prof, true, true);
    profile_set_status(prof, true);
    prof->memo = run_cfg.memo_protocol ? MEMO_OPTIONAL : MEMO_OFF;
    prof->enable_todo = false;
    prof->enable_ask = true;
    prof->enable_scratch = false;
    profile_set_command_enabled(prof, "ask", true);
    profile_set_pack_enabled(prof, "web", true);
    if (kind == STUDIO_KIND_PACK || kind == STUDIO_KIND_AGENT) {
        profile_set_command_enabled(prof, "lua", true);
    }

    profile_add_pack_command(
        prof, "builder", "set_draft",
        kind == STUDIO_KIND_SKILL ? "&set_draft <slug.md>"
                                  : (kind == STUDIO_KIND_MCP ? "&set_draft mcp.json"
                                                             : "&set_draft <file.lua|file.ini>"),
        "Body: complete validated file contents (no outer markdown fences).",
        true, true, CMD_HANDLER_EXTERNAL, "", 15, true);
    profile_add_pack_command(prof, "builder", "get_draft", "&get_draft",
                             "Inspect the current draft in the editor.", false, false,
                             CMD_HANDLER_EXTERNAL, "", 10, true);
    profile_add_pack_command(prof, "builder", "list_installed", "&list_installed",
                             "List installed items.", false, false, CMD_HANDLER_EXTERNAL, "", 10,
                             true);

    g_autoptr(GString) sys = g_string_new(NULL);
    if (kind == STUDIO_KIND_SKILL) {
        g_string_append_printf(
            sys,
            "You are Colosseum Skill Studio. Craft a complete Claude `SKILL.md` file with YAML "
            "frontmatter (`---`, `name: <slug>`, `description: <when to load>`, `---`) and a "
            "crisp Markdown guide. Use `&web`/`&fetch` to verify current frameworks, libraries, "
            "or APIs when relevant. Always call `&set_draft <slug.md>` with raw file text. Write "
            "the skill file strictly in English; reply in the user's language in `&final`.\n\n%s\n",
            docs_skills_md_size > 0 ? (const char *)docs_skills_md_data : "");
    } else if (kind == STUDIO_KIND_MCP) {
        g_string_append(
            sys,
            "You are Colosseum MCP Studio. Produce valid `mcp.json` configuration in the format:\n"
            "{\"mcpServers\": {\"<slug>\": {\"command\": \"...\", \"args\": [...], \"env\": {...}, "
            "\"enabled\": true}}} OR for Streamable HTTP: {\"url\": \"https://...\", \"headers\": "
            "{...}, \"enabled\": true}.\n"
            "Use `&web`/`&fetch` if needed to verify package names or endpoints. Always call "
            "`&set_draft mcp.json` with raw JSON (no code fences), then summarize in `&final`.");
    } else {
        g_string_append_printf(
            sys,
            "You are Colosseum Pack Studio. Generate a complete, ready-to-run Colosseum %s in %s.\n"
            "Rules:\n"
            "- Tools: `&set_draft`, `&get_draft`, `&list_installed`, `&lua`, `&web`, `&fetch`, `&ask`, `&final`.\n"
            "- Use `&web`/`&fetch` to verify live APIs, endpoints, auth headers, and current docs.\n"
            "- Use `&lua` (confined in-process LuaJIT sandbox, no host FS, no `colo.exec`) to test "
            "helpers, probe public HTTP APIs with `colo.http`, test JSON/regex/SQLite logic, or "
            "load and invoke the current draft via `dofile(\"<filename>\")` (your draft is synced "
            "into the sandbox cwd).\n"
            "- No FS/shell access at top-level. Call `&set_draft <slug.%s>` with raw %s (no "
            "outer markdown fences). Fix any validation error until `&set_draft` returns `valid:`. "
            "Packs must NOT set `agent = true`; Agents MUST set `agent = true`. "
            "Custom commands may declare `ends_turn = true`, `terminal = true`, `pauses_turn = true`, "
            "`singleton = true`, `raw_body = true`, `effects = read|mutate|bash|bg|async|cleanup|exec`; "
            "Agents may declare `turn_end = auto|terminal|no_actions|single_step`, `allow_empty_end`, "
            "and `no_workspace`. Write code strictly in English; reply in the user's language in `&final`.\n\n%s\n",
            kind == STUDIO_KIND_AGENT ? "Agent" : "Pack", prefer_ini ? "INI" : "LuaJIT",
            prefer_ini ? "ini" : "lua", prefer_ini ? "INI" : "Lua",
            docs_addons_md_size > 0 ? (const char *)docs_addons_md_data : "");
    }
    profile_set_system_prompt(prof, sys->str, false);

    g_autoptr(GString) msg = g_string_new(NULL);
    g_string_append_printf(msg, "Target: %s\nFormat: %s\n",
                           kind == STUDIO_KIND_SKILL ? "Skill (SKILL.md)"
                           : kind == STUDIO_KIND_MCP ? "MCP (mcp.json)"
                           : kind == STUDIO_KIND_AGENT ? "Agent (agent=true)"
                                                       : "Pack (tool pack)",
                           kind == STUDIO_KIND_SKILL ? "md"
                           : kind == STUDIO_KIND_MCP ? "json"
                           : prefer_ini              ? "ini"
                                                     : "lua");
    if (filename && *filename) {
        g_string_append_printf(msg, "Current filename: %s\n", filename);
    }
    if (current_code && *current_code) {
        g_autofree char *esc = tools_escape_sigils(current_code);
        g_string_append_printf(msg, "\nCurrent editor content:\n```\n%s\n```\n", esc);
    }
    if (history_lines && history_lines->len > 0) {
        guint start = history_lines->len > 8 ? history_lines->len - 8 : 0;
        g_string_append(msg, "\nRecent conversation:\n");
        for (guint i = start; i < history_lines->len; i++) {
            g_string_append_printf(msg, "%s\n", (const char *)history_lines->pdata[i]);
        }
    }
    g_string_append_printf(msg, "\nUser request:\n%s", prompt);

    g_autofree char *sandbox = g_dir_make_tmp("colo-tui-builder-XXXXXX", NULL);
    StudioBuilderCtx bctx = {
        .kind = kind,
        .prefer_ini = prefer_ini,
        .filename = normalize_studio_filename(kind, prefer_ini, filename),
        .code = g_strdup(current_code ? current_code : ""),
        .sandbox_dir = sandbox,
        .installed_summary = g_strdup(inst->str),
        .cb = cb,
    };
    if ((kind == STUDIO_KIND_PACK || kind == STUDIO_KIND_AGENT) && bctx.code && *bctx.code) {
        sb_sync_draft_to_sandbox(sandbox, bctx.filename, bctx.code);
    }

    Session tmp_s;
    if (!session_open(&tmp_s, sandbox ? sandbox : ".", ":memory:")) {
        res->error = g_strdup(tmp_s.error);
        session_close(&tmp_s);
        profile_free(prof);
        if (sandbox) sb_rm_tree_no_follow(sandbox);
        g_free(bctx.filename);
        g_free(bctx.code);
        g_free(bctx.installed_summary);
        sb_free_cfg(&run_cfg);
        return res;
    }
    tmp_s.interactive = true;
    Agent *ag = agent_new(&tmp_s, &run_cfg, prof);
    if (ag && ag->tools && (kind == STUDIO_KIND_PACK || kind == STUDIO_KIND_AGENT)) {
        ag->tools->lua_sandbox_confined = true;
    }
    bctx.agent = ag;
    agent_set_external_tool_hook(ag, sb_tool_hook, &bctx);
    session_note(&tmp_s, prompt);
    AgentCallbacks acb = {
        .on_status = sb_on_status,
        .on_say_stream = sb_on_stream_cancel_check,
        .on_reasoning_stream = sb_on_stream_cancel_check,
        .on_tool_start = sb_on_tool_start,
        .userdata = &bctx,
    };
    AgentOutcome out = agent_run_user(ag, msg->str, &acb);
    g_autofree char *say = session_latest(&tmp_s, "say");
    if (out == AGENT_WAITING_ASK) {
        g_autoptr(GPtrArray) tevs = session_turn_events(&tmp_s);
        for (guint i = 0; tevs && i < tevs->len; i++) {
            const Event *e = tevs->pdata[i];
            if (e->kind && g_str_equal(e->kind, "ask") && e->body && *e->body) {
                const char *nl = strchr(e->body, '\n');
                res->ask_question =
                    nl ? g_strndup(e->body, (size_t)(nl - e->body)) : g_strdup(e->body);
                res->ask_body = nl ? g_strdup(nl + 1) : g_strdup("");
                res->waiting_ask = true;
                break;
            }
        }
    }
    if (!res->waiting_ask && !bctx.has_draft && say && *say) {
        g_autofree char *fb = sb_extract_fenced(say, kind, prefer_ini);
        if (fb && *fb) {
            bctx.has_draft = true;
            g_free(bctx.code);
            bctx.code = g_steal_pointer(&fb);
            studio_validation_free(bctx.validation);
            bctx.validation =
                studio_validate_draft(kind, prefer_ini, bctx.filename, bctx.code);
            if (cb && cb->on_draft) {
                cb->on_draft(bctx.validation, bctx.code, cb->userdata);
            }
        }
    }

    bool has_reply = (say && *say);
    res->ok = res->waiting_ask || (out == AGENT_DONE && (bctx.has_draft || has_reply));
    res->filename = g_strdup(bctx.filename);
    res->code = bctx.has_draft ? g_strdup(bctx.code) : NULL;
    res->validation = studio_validation_copy(bctx.validation);
    res->message = g_strdup(say ? say : "");
    if (out == AGENT_CANCELLED) {
        res->error = g_strdup("Cancelled.");
    } else if (out == AGENT_ERROR && ag->last_error) {
        res->error = g_strdup(ag->last_error);
    } else if (!res->ok) {
        res->error = g_strdup("Builder finished without a response");
    }

    agent_free(ag);
    session_close(&tmp_s);
    if (sandbox) sb_rm_tree_no_follow(sandbox);
    g_free(bctx.filename);
    g_free(bctx.code);
    g_free(bctx.installed_summary);
    studio_validation_free(bctx.validation);
    sb_free_cfg(&run_cfg);
    return res;
}
