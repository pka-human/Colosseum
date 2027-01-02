// 602
#include "agent.h"
#include "config.h"
#include "gladius.h"
#include "lua_pack.h"
#include "mcp.h"
#include "models_db.h"
#include "server.h"
#include "snapshot.h"
#include "tools.h"
#ifndef COLOSSEUM_SERVER_ONLY
#include "themes.h"
#include "ui.h"
#include "web_mods.h"
#endif
#include "updater.h"
#include <errno.h>
#include <getopt.h>
#include <json-glib/json-glib.h>
#include <locale.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#endif

#ifndef COLOSSEUM_VERSION
#define COLOSSEUM_VERSION "2.1.0"
#endif

static int replay(Session *s, const char *path, Finish finish, bool verbose) {
    FILE *file = !strcmp(path, "-") ? stdin : fopen(path, "rb");
    if (!file) {
        perror(path);
        return 1;
    }
    g_autofree char *raw = g_malloc(MESSAGE_LIMIT + 1);
    size_t len = fread(raw, 1, MESSAGE_LIMIT + 1, file);
    bool error = ferror(file);
    if (file != stdin) {
        fclose(file);
    }
    if (error || len > MESSAGE_LIMIT) {
        fputs("Cannot read message or input exceeds 256 KiB\n", stderr);
        return 1;
    }
    bool accepted;
    if (!session_apply(s, raw, len, finish, &accepted)) {
        fprintf(stderr, "%s\n", s->error);
        return 1;
    }
    g_autoptr(GPtrArray) events = session_turn_events(s);
    for (guint i = 0; i < events->len; i++) {
        Event *e = events->pdata[i];
        const char *kind = e->kind, *body = e->body;
        if (!strcmp(kind, "memo") || !strcmp(kind, "reasoning")) {
            continue;
        }
        bool section = !strcmp(kind, "err") || !strcmp(kind, "aborted") || !strcmp(kind, "out");
        if (!verbose && strcmp(kind, "say") && strcmp(kind, "status") && strcmp(kind, "partial")) {
            continue;
        }
        if (!strcmp(kind, "partial")) {
            fputs("[incomplete] ", stdout);
            if (!verbose && *body == '&' && strchr(body, ' ')) {
                body = strchr(body, ' ') + 1;
            }
        } else if (verbose) {
            printf("%s%s ", section ? "§" : "&", kind);
        }
        for (const char *p = body; *p;) {
            const char *next = g_utf8_next_char(p);
            if (g_unichar_iscntrl(g_utf8_get_char(p)) && *p != '\n' && *p != '\t') {
                fputs("", stdout);
            } else {
                fwrite(p, 1, (size_t)(next - p), stdout);
            }
            p = next;
        }
        puts(!verbose && !strcmp(kind, "status") ? "..." : "");
    }
    if (!verbose) {
        g_autofree char *summary = activity_summary(events, 0, events->len, false);
        if (summary) {
            printf("- %s\n", summary);
        }
    }
    return accepted ? 0 : 2;
}

static char *builder_to_json(JsonBuilder *b) {
    g_autoptr(JsonGenerator) gen = json_generator_new();
    g_autoptr(JsonNode) root = json_builder_get_root(b);
    json_generator_set_root(gen, root);
    return json_generator_to_data(gen, NULL);
}

static void persist_gladius_rollover(ColoConfig *cfg, Agent *agent) {
    if (cfg && agent && agent->gladius_config_dirty) {
        agent->gladius_config_dirty = false;
        config_save(cfg, NULL);
    }
}

static void headless_on_status(const char *st, void *ud) {
    bool verbose = *(bool *)ud;
    if (verbose && st && *st) {
        fprintf(stderr, "- %s...\n", st);
    }
}

static int run_headless(Session *s, ColoConfig *cfg, ProtocolProfile *prof, GPtrArray *prompts,
                        bool compact_between, bool verbose, bool json_out) {
    Agent *agent = agent_new(s, cfg, prof);
    AgentCallbacks cb = {.on_status = headless_on_status, .userdata = &verbose};
    int exit_code = 0;
    gint64 total_t0 = g_get_monotonic_time();
    AgentOutcome last_out = AGENT_DONE;
    g_autofree char *last_say = NULL;

    for (guint i = 0; i < prompts->len; i++) {
        const char *prompt = prompts->pdata[i];
        session_note(s, prompt);
        AgentOutcome out = agent_run_user(agent, prompt, &cb);
        persist_gladius_rollover(cfg, agent);
        last_out = out;
        g_free(last_say);
        last_say = session_latest(s, "say");
        if (!json_out && last_say && *last_say) {
            printf("%s\n", last_say);
        }
        if (verbose) {
            const AgentStats *st = &agent->stats;
            int hit_pct = st->total_prompt_tokens > 0
                              ? (int)((st->total_cached_tokens * 100) / st->total_prompt_tokens)
                              : 0;
            g_autofree char *reasoning = session_latest(s, "reasoning");
            fprintf(stderr,
                    "[turn %u] epoch=%d steps=%d in=%d out=%d cached=%d (total_in=%" G_GINT64_FORMAT
                    " total_out=%" G_GINT64_FORMAT " total_cached=%" G_GINT64_FORMAT
                    " %d%%) reasoning_chars=%zu\n",
                    i + 1, st->epoch, st->steps, st->last_prompt_tokens, st->last_completion_tokens,
                    st->last_cached_tokens, st->total_prompt_tokens, st->total_completion_tokens,
                    st->total_cached_tokens, hit_pct, reasoning ? strlen(reasoning) : 0);
        }
        if (out == AGENT_ERROR) {
            if (!json_out) {
                fprintf(stderr, "colo: %s\n", agent->last_error ? agent->last_error : "agent error");
            }
            exit_code = 1;
            break;
        }
        if (compact_between && i + 1 < prompts->len) {
            g_autofree char *csum = NULL;
            bool ok = agent_compact(agent, "manual", &cb, &csum);
            persist_gladius_rollover(cfg, agent);
            fprintf(stderr, "[compact] ok=%d %s\n", ok ? 1 : 0, csum ? csum : "");
        }
    }

    if (json_out) {
        gint64 elapsed_ms = (g_get_monotonic_time() - total_t0) / 1000;
        const AgentStats *st = &agent->stats;
        int hit_pct = st->total_prompt_tokens > 0
                          ? (int)((st->total_cached_tokens * 100) / st->total_prompt_tokens)
                          : 0;
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, exit_code == 0);
        json_builder_set_member_name(b, "outcome");
        json_builder_add_string_value(b, last_out == AGENT_DONE          ? "done"
                                         : last_out == AGENT_WAITING_ASK ? "ask"
                                         : last_out == AGENT_CANCELLED   ? "cancelled"
                                                                         : "error");
        json_builder_set_member_name(b, "model");
        json_builder_add_string_value(b, cfg->model ? cfg->model : "");
        json_builder_set_member_name(b, "say");
        json_builder_add_string_value(b, last_say ? last_say : "");
        if (agent->last_error) {
            json_builder_set_member_name(b, "error");
            json_builder_add_string_value(b, agent->last_error);
        }
        json_builder_set_member_name(b, "elapsed_ms");
        json_builder_add_int_value(b, elapsed_ms);
        json_builder_set_member_name(b, "stats");
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "epoch");
        json_builder_add_int_value(b, st->epoch);
        json_builder_set_member_name(b, "compactions");
        json_builder_add_int_value(b, st->compactions);
        json_builder_set_member_name(b, "steps");
        json_builder_add_int_value(b, st->steps);
        json_builder_set_member_name(b, "prompt_tokens");
        json_builder_add_int_value(b, st->total_prompt_tokens);
        json_builder_set_member_name(b, "completion_tokens");
        json_builder_add_int_value(b, st->total_completion_tokens);
        json_builder_set_member_name(b, "cached_tokens");
        json_builder_add_int_value(b, st->total_cached_tokens);
        json_builder_set_member_name(b, "reasoning_tokens");
        json_builder_add_int_value(b, st->total_reasoning_tokens);
        json_builder_set_member_name(b, "cache_hit_pct");
        json_builder_add_int_value(b, hit_pct);
        json_builder_end_object(b);
        json_builder_end_object(b);
        g_autofree char *js = builder_to_json(b);
        printf("%s\n", js);
        fflush(stdout);
    }

    agent_free(agent);
    return exit_code;
}

// ---------- Stdio NDJSON Headless Backend Mode ----------

static void stdio_emit(const char *type, JsonBuilder *b) {
    g_autofree char *js = builder_to_json(b);
    (void)type;
    printf("%s\n", js);
    fflush(stdout);
}

static void stdio_on_status(const char *st, void *ud) {
    (void)ud;
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "type");
    json_builder_add_string_value(b, "status");
    json_builder_set_member_name(b, "status");
    json_builder_add_string_value(b, st ? st : "");
    json_builder_end_object(b);
    stdio_emit("status", b);
}

static void stdio_on_tool_start(const char *name, const char *arg, const char *body, void *ud) {
    (void)ud;
    (void)body;
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "type");
    json_builder_add_string_value(b, "tool_start");
    json_builder_set_member_name(b, "name");
    json_builder_add_string_value(b, name ? name : "");
    json_builder_set_member_name(b, "argument");
    json_builder_add_string_value(b, arg ? arg : "");
    json_builder_end_object(b);
    stdio_emit("tool_start", b);
}

static void stdio_on_tool_result(const char *name, const char *arg, const char *kind,
                                 const char *output, void *ud) {
    (void)ud;
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "type");
    json_builder_add_string_value(b, "tool_result");
    json_builder_set_member_name(b, "name");
    json_builder_add_string_value(b, name ? name : "");
    json_builder_set_member_name(b, "argument");
    json_builder_add_string_value(b, arg ? arg : "");
    json_builder_set_member_name(b, "kind");
    json_builder_add_string_value(b, kind ? kind : "out");
    json_builder_set_member_name(b, "output");
    json_builder_add_string_value(b, output ? output : "");
    json_builder_end_object(b);
    stdio_emit("tool_result", b);
}

static const char *stdio_jstr(JsonObject *obj, const char *key) {
    if (!obj || !key || !json_object_has_member(obj, key)) {
        return "";
    }
    JsonNode *n = json_object_get_member(obj, key);
    if (!n || !JSON_NODE_HOLDS_VALUE(n) || json_node_get_value_type(n) != G_TYPE_STRING) {
        return "";
    }
    const char *v = json_node_get_string(n);
    return v ? v : "";
}

static bool stdio_jbool(JsonObject *obj, const char *key, bool fallback) {
    if (!obj || !key || !json_object_has_member(obj, key)) {
        return fallback;
    }
    JsonNode *n = json_object_get_member(obj, key);
    if (!n || !JSON_NODE_HOLDS_VALUE(n) || json_node_get_value_type(n) != G_TYPE_BOOLEAN) {
        return fallback;
    }
    return json_node_get_boolean(n);
}

static int run_stdio_backend(Session *s, ColoConfig *cfg, ProtocolProfile *prof) {
    Agent *agent = agent_new(s, cfg, prof);
    AgentCallbacks cb = {
        .on_status = stdio_on_status,
        .on_tool_start = stdio_on_tool_start,
        .on_tool_result = stdio_on_tool_result,
    };

    {
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "type");
        json_builder_add_string_value(b, "ready");
        json_builder_set_member_name(b, "version");
        json_builder_add_string_value(b, COLOSSEUM_VERSION);
        json_builder_set_member_name(b, "root");
        json_builder_add_string_value(b, s->path ? s->path : ".");
        json_builder_set_member_name(b, "connected");
        json_builder_add_boolean_value(b, config_is_connected(cfg));
        json_builder_end_object(b);
        stdio_emit("ready", b);
    }

    char line[65536];
    while (fgets(line, sizeof line, stdin)) {
        g_strstrip(line);
        if (!*line) {
            continue;
        }
        g_autoptr(JsonParser) parser = json_parser_new();
        if (!json_parser_load_from_data(parser, line, -1, NULL)) {
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "type");
            json_builder_add_string_value(b, "error");
            json_builder_set_member_name(b, "error");
            json_builder_add_string_value(b, "Invalid JSON input line");
            json_builder_end_object(b);
            stdio_emit("error", b);
            continue;
        }
        JsonNode *root = json_parser_get_root(parser);
        if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
            continue;
        }
        JsonObject *obj = json_node_get_object(root);
        const char *type = stdio_jstr(obj, "type");
        if (g_str_equal(type, "quit") || g_str_equal(type, "exit")) {
            break;
        }
        if (g_str_equal(type, "packs")) {
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "type");
            json_builder_add_string_value(b, "packs");
            json_builder_set_member_name(b, "packs");
            json_builder_begin_array(b);
            for (guint i = 0; agent->profile->packs && i < agent->profile->packs->len; i++) {
                const PackInfo *pk = agent->profile->packs->pdata[i];
                json_builder_begin_object(b);
                json_builder_set_member_name(b, "name");
                json_builder_add_string_value(b, pk->name);
                json_builder_set_member_name(b, "builtin");
                json_builder_add_boolean_value(b, pk->builtin);
                json_builder_set_member_name(b, "enabled");
                json_builder_add_boolean_value(b, pk->enabled);
                json_builder_end_object(b);
            }
            json_builder_end_array(b);
            json_builder_end_object(b);
            stdio_emit("packs", b);
        } else if (g_str_equal(type, "pack_toggle")) {
            const char *pname = stdio_jstr(obj, "pack");
            bool en = stdio_jbool(obj, "enabled", true);
            bool ok = profile_set_pack_enabled(agent->profile, pname, en);
            if (ok) {
                agent_refresh_system_prompt(agent);
            }
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "type");
            json_builder_add_string_value(b, "pack_toggle");
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, ok);
            json_builder_set_member_name(b, "pack");
            json_builder_add_string_value(b, pname);
            json_builder_set_member_name(b, "enabled");
            json_builder_add_boolean_value(b, en);
            json_builder_end_object(b);
            stdio_emit("pack_toggle", b);
        } else if (g_str_equal(type, "pack_load")) {
            const char *path = stdio_jstr(obj, "path");
            char perr[256] = {0};
            bool ok = profile_load_pack_file(agent->profile, path, perr, sizeof perr);
            if (ok) {
                agent_refresh_system_prompt(agent);
            }
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "type");
            json_builder_add_string_value(b, "pack_load");
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, ok);
            if (!ok) {
                json_builder_set_member_name(b, "error");
                json_builder_add_string_value(b, perr);
            }
            json_builder_end_object(b);
            stdio_emit("pack_load", b);
        } else if (g_str_equal(type, "prompt")) {
            g_autofree char *pr = prompt_build(agent->profile);
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "type");
            json_builder_add_string_value(b, "prompt");
            json_builder_set_member_name(b, "prompt");
            json_builder_add_string_value(b, pr);
            json_builder_end_object(b);
            stdio_emit("prompt", b);
        } else if (g_str_equal(type, "reset")) {
            session_new(s);
            agent_reset(agent);
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "type");
            json_builder_add_string_value(b, "reset");
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, TRUE);
            json_builder_set_member_name(b, "session_id");
            json_builder_add_int_value(b, s->id);
            json_builder_end_object(b);
            stdio_emit("reset", b);
        } else if (g_str_equal(type, "compact")) {
            g_autofree char *csum = NULL;
            bool ok = agent_compact(agent, "manual", &cb, &csum);
            persist_gladius_rollover(cfg, agent);
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "type");
            json_builder_add_string_value(b, "compact");
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, ok);
            json_builder_set_member_name(b, "summary");
            json_builder_add_string_value(b, csum ? csum : "");
            json_builder_end_object(b);
            stdio_emit("compact", b);
        } else if (g_str_equal(type, "run")) {
            const char *prompt = stdio_jstr(obj, "prompt");
            gint64 t0 = g_get_monotonic_time();
            session_note(s, prompt);
            AgentOutcome out = agent_run_user(agent, prompt, &cb);
            persist_gladius_rollover(cfg, agent);
            gint64 elapsed_ms = (g_get_monotonic_time() - t0) / 1000;
            g_autofree char *say = session_latest(s, "say");
            const AgentStats *st = &agent->stats;
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "type");
            json_builder_add_string_value(b, "done");
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, out != AGENT_ERROR);
            json_builder_set_member_name(b, "say");
            json_builder_add_string_value(b, say ? say : "");
            if (out == AGENT_ERROR && agent->last_error) {
                json_builder_set_member_name(b, "error");
                json_builder_add_string_value(b, agent->last_error);
            }
            json_builder_set_member_name(b, "elapsed_ms");
            json_builder_add_int_value(b, elapsed_ms);
            json_builder_set_member_name(b, "prompt_tokens");
            json_builder_add_int_value(b, st->total_prompt_tokens);
            json_builder_set_member_name(b, "completion_tokens");
            json_builder_add_int_value(b, st->total_completion_tokens);
            json_builder_set_member_name(b, "cached_tokens");
            json_builder_add_int_value(b, st->total_cached_tokens);
            json_builder_end_object(b);
            stdio_emit("done", b);
        } else {
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "type");
            json_builder_add_string_value(b, "error");
            json_builder_set_member_name(b, "error");
            json_builder_add_string_value(b, "Unknown stdio command type");
            json_builder_end_object(b);
            stdio_emit("error", b);
        }
    }

    agent_free(agent);
    return 0;
}

// ---------- Autonomous Long-Lived CLI Daemon Mode (`colo daemon`) ----------

static volatile gint g_daemon_stop = 0;
static Agent *volatile g_daemon_agent = NULL;

#ifdef _WIN32
static BOOL WINAPI daemon_ctrl_handler(DWORD type) {
    (void)type;
    g_atomic_int_set(&g_daemon_stop, 1);
    Agent *a = g_daemon_agent;
    if (a) {
        g_atomic_int_set(&a->cancel, 1);
    }
    return TRUE;
}
#else
static void daemon_sig_handler(int sig) {
    (void)sig;
    g_atomic_int_set(&g_daemon_stop, 1);
    Agent *a = g_daemon_agent;
    if (a) {
        g_atomic_int_set(&a->cancel, 1);
    }
}
#endif

static int parse_duration_seconds(const char *s) {
    if (!s || !*s) {
        return 0;
    }
    char *end = NULL;
    double v = g_ascii_strtod(s, &end);
    if (!end || end == s || !isfinite(v) || v <= 0) {
        return 0;
    }
    while (*end == ' ' || *end == '\t') {
        end++;
    }
    double mult = 1.0;
    char u = g_ascii_tolower(*end);
    if (u == 'd') {
        mult = 86400.0;
    } else if (u == 'h') {
        mult = 3600.0;
    } else if (u == 'm') {
        mult = 60.0;
    }
    double max_sec = (double)(86400 * 365);
    double secs = v * mult;
    if (!isfinite(secs) || secs > max_sec) {
        return (int)max_sec;
    }
    return (int)secs;
}

static char *daemon_timestamp(void) {
    g_autoptr(GDateTime) dt = g_date_time_new_now_local();
    return g_date_time_format(dt, "%Y-%m-%d %H:%M:%S");
}

static void daemon_on_status(const char *st, void *ud) {
    bool verbose = *(bool *)ud;
    if (verbose && st && *st) {
        g_autofree char *ts = daemon_timestamp();
        fprintf(stderr, "[%s] - %s...\n", ts, st);
        fflush(stderr);
    }
}

static void daemon_on_tool_start(const char *name, const char *arg, const char *body, void *ud) {
    (void)body;
    bool verbose = *(bool *)ud;
    if (verbose) {
        g_autofree char *ts = daemon_timestamp();
        fprintf(stderr, "[%s] > &%s %s\n", ts, name ? name : "", arg ? arg : "");
        fflush(stderr);
    }
}

static void daemon_on_tool_result(const char *name, const char *arg, const char *kind,
                                  const char *output, void *ud) {
    (void)arg;
    bool verbose = *(bool *)ud;
    if (verbose) {
        g_autofree char *ts = daemon_timestamp();
        g_autofree char *first = g_strndup(output ? output : "", 180);
        char *nl = strchr(first, '\n');
        if (nl) {
            *nl = '\0';
        }
        fprintf(stderr, "[%s] < §%s %s: %s\n", ts, kind ? kind : "out", name ? name : "", first);
        fflush(stderr);
    }
}

typedef struct {
    volatile gint refcount;
    GMutex lock;
    GPtrArray *lines;
    Agent *agent;
    ColoServer *srv;
    bool busy;
    bool shutting_down;
} DaemonStdinCtx;

static DaemonStdinCtx *daemon_stdin_ctx_new(Agent *agent, ColoServer *srv) {
    DaemonStdinCtx *c = g_new0(DaemonStdinCtx, 1);
    c->refcount = 1;
    g_mutex_init(&c->lock);
    c->lines = g_ptr_array_new_with_free_func(g_free);
    c->agent = agent;
    c->srv = srv;
    return c;
}

static DaemonStdinCtx *daemon_stdin_ctx_ref(DaemonStdinCtx *c) {
    g_atomic_int_inc(&c->refcount);
    return c;
}

static void daemon_stdin_ctx_unref(DaemonStdinCtx *c) {
    if (c && g_atomic_int_dec_and_test(&c->refcount)) {
        g_mutex_clear(&c->lock);
        if (c->lines) {
            g_ptr_array_unref(c->lines);
        }
        g_free(c);
    }
}

static void daemon_stdin_ctx_detach(DaemonStdinCtx *c) {
    if (!c) {
        return;
    }
    g_mutex_lock(&c->lock);
    c->shutting_down = true;
    c->agent = NULL;
    c->srv = NULL;
    g_mutex_unlock(&c->lock);
    daemon_stdin_ctx_unref(c);
}

static gpointer daemon_stdin_thread(gpointer data) {
    DaemonStdinCtx *ctx = data;
    char buf[16384];
    while (!g_atomic_int_get(&g_daemon_stop) && fgets(buf, sizeof buf, stdin)) {
        g_strstrip(buf);
        if (!*buf) {
            continue;
        }
        g_mutex_lock(&ctx->lock);
        if (ctx->shutting_down) {
            g_mutex_unlock(&ctx->lock);
            break;
        }
        Agent *ag = ctx->agent;
        ColoServer *srv = ctx->srv;
        if (g_str_equal(buf, "/quit") || g_str_equal(buf, "/exit")) {
            g_atomic_int_set(&g_daemon_stop, 1);
            if (ag) {
                agent_cancel(ag);
            }
            if (srv) {
                colo_server_stop(srv);
            }
            g_mutex_unlock(&ctx->lock);
            break;
        }
        if (srv) {
            colo_server_trigger_event(srv, "user", buf, NULL);
            g_mutex_unlock(&ctx->lock);
        } else if (ag && ctx->busy) {
            agent_queue_push(ag, buf);
            g_mutex_unlock(&ctx->lock);
        } else {
            g_ptr_array_add(ctx->lines, g_strdup(buf));
            g_mutex_unlock(&ctx->lock);
        }
    }
    daemon_stdin_ctx_unref(ctx);
    return NULL;
}

static int run_daemon(Session *s, ColoConfig *cfg, ProtocolProfile *prof, GPtrArray *kickoff,
                      int wake_interval_sec, const char *wake_prompt, bool no_stdin, bool verbose,
                      bool with_http, const ColoServerConfig *http_opts) {
    g_atomic_int_set(&g_daemon_stop, 0);
#ifdef _WIN32
    SetConsoleCtrlHandler(daemon_ctrl_handler, TRUE);
#else
    signal(SIGINT, daemon_sig_handler);
    signal(SIGTERM, daemon_sig_handler);
#endif

    // If `--port` was requested on `colo daemon`, run the unified ColoServer with scheduler + stdin!
    if (with_http && http_opts) {
        ColoServerConfig sopts = *http_opts;
        sopts.enable_scheduler = true;
        sopts.wake_interval_sec = wake_interval_sec;
        sopts.wake_prompt = wake_prompt;
        char serr[256] = {0};
        ColoServer *srv = colo_server_new(s, cfg, prof, &sopts, serr, sizeof serr);
        if (!srv) {
            fprintf(stderr, "colo daemon: %s\n", serr);
            return 1;
        }
        DaemonStdinCtx *sctx = daemon_stdin_ctx_new(NULL, srv);
        GThread *sth = NULL;
        if (!no_stdin) {
            sth = g_thread_new("colo-d-stdin", daemon_stdin_thread, daemon_stdin_ctx_ref(sctx));
        }
        for (guint i = 0; kickoff && i < kickoff->len; i++) {
            colo_server_trigger_event(srv, "startup", kickoff->pdata[i], NULL);
        }
        int code = colo_server_run(srv);
        g_atomic_int_set(&g_daemon_stop, 1);
        daemon_stdin_ctx_detach(sctx);
        colo_server_free(srv);
        if (sth) {
            g_thread_unref(sth);
        }
        return code;
    }

    Agent *agent = agent_new(s, cfg, prof);
    g_daemon_agent = agent;
    AgentCallbacks cb = {
        .on_status = daemon_on_status,
        .on_tool_start = daemon_on_tool_start,
        .on_tool_result = daemon_on_tool_result,
        .userdata = &verbose,
    };

    DaemonStdinCtx *sctx = daemon_stdin_ctx_new(agent, NULL);
    GThread *sth = NULL;
    if (!no_stdin) {
        sth = g_thread_new("colo-d-stdin", daemon_stdin_thread, daemon_stdin_ctx_ref(sctx));
    }

    g_autofree char *ts0 = daemon_timestamp();
    fprintf(stderr, "[%s] Colosseum Harness %s daemon started (agent=%s, model=%s)\n", ts0,
            COLOSSEUM_VERSION,
            (prof->active_agent && *prof->active_agent) ? prof->active_agent : "coding",
            (cfg->model && *cfg->model) ? cfg->model : "none");
    if (!no_stdin) {
        fprintf(stderr, "[%s] Type a message + Enter to steer/message the agent, or Ctrl+C to stop.\n",
                ts0);
    }
    fflush(stderr);

    // Optional kickoff prompt(s)
    for (guint i = 0; kickoff && i < kickoff->len && !g_atomic_int_get(&g_daemon_stop); i++) {
        const char *kp = kickoff->pdata[i];
        g_mutex_lock(&sctx->lock);
        sctx->busy = true;
        g_mutex_unlock(&sctx->lock);
        AgentOutcome out = agent_run_event(agent, "startup", kp, &cb);
        g_mutex_lock(&sctx->lock);
        sctx->busy = false;
        g_mutex_unlock(&sctx->lock);
        g_autofree char *say = session_latest(s, "say");
        g_autofree char *ts = daemon_timestamp();
        if (say && *say) {
            printf("[%s] %s\n", ts, say);
            fflush(stdout);
        }
        if (out == AGENT_ERROR && agent->last_error) {
            fprintf(stderr, "[%s] error: %s\n", ts, agent->last_error);
            fflush(stderr);
        }
    }

    g_autoptr(GHashTable) watcher_last = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    gint64 last_wake_us = g_get_monotonic_time();

    while (!g_atomic_int_get(&g_daemon_stop)) {
        // 1. Drain any pending stdin user messages
        g_autofree char *user_line = NULL;
        g_mutex_lock(&sctx->lock);
        if (sctx->lines->len > 0) {
            user_line = g_steal_pointer(&sctx->lines->pdata[0]);
            g_ptr_array_remove_index(sctx->lines, 0);
            sctx->busy = true;
        }
        g_mutex_unlock(&sctx->lock);
        if (user_line && *user_line) {
            session_note(s, user_line);
            AgentOutcome out = agent_run_user(agent, user_line, &cb);
            g_mutex_lock(&sctx->lock);
            sctx->busy = false;
            g_mutex_unlock(&sctx->lock);
            persist_gladius_rollover(cfg, agent);
            g_autofree char *say = session_latest(s, "say");
            g_autofree char *ts = daemon_timestamp();
            if (say && *say) {
                printf("[%s] %s\n", ts, say);
                fflush(stdout);
            }
            if (out == AGENT_ERROR && agent->last_error) {
                fprintf(stderr, "[%s] error: %s\n", ts, agent->last_error);
                fflush(stderr);
            }
            continue;
        }

        // 2. Check armed &timer wakeups
        g_autoptr(GPtrArray) fired = agent_pop_fired_timers(agent);
        if (fired && fired->len > 0) {
            g_autoptr(GString) msg = g_string_new(NULL);
            for (guint i = 0; i < fired->len; i++) {
                g_string_append_printf(msg, "%s§wake %s", i ? "\n" : "",
                                       (const char *)fired->pdata[i]);
            }
            g_mutex_lock(&sctx->lock);
            sctx->busy = true;
            g_mutex_unlock(&sctx->lock);
            AgentOutcome out = agent_run_event(agent, "timer", msg->str, &cb);
            g_mutex_lock(&sctx->lock);
            sctx->busy = false;
            g_mutex_unlock(&sctx->lock);
            persist_gladius_rollover(cfg, agent);
            g_autofree char *say = session_latest(s, "say");
            g_autofree char *ts = daemon_timestamp();
            if (say && *say) {
                printf("[%s] [timer] %s\n", ts, say);
                fflush(stdout);
            }
            if (out == AGENT_ERROR && agent->last_error) {
                fprintf(stderr, "[%s] error: %s\n", ts, agent->last_error);
                fflush(stderr);
            }
            continue;
        }

        // 3. Check periodic wake interval (CLI or active agent) + Lua watchers
        gint64 now = g_get_monotonic_time();
        int eff_wake = wake_interval_sec;
        const char *eff_prompt = (wake_prompt && *wake_prompt) ? wake_prompt : NULL;
        bool triggered = false;

        for (guint i = 0; agent->profile->packs && i < agent->profile->packs->len &&
                          !g_atomic_int_get(&g_daemon_stop);
             i++) {
            const PackInfo *pk = agent->profile->packs->pdata[i];
            if (pk->builtin || !pk->enabled) {
                continue;
            }
            if (!eff_wake && pk->wake_interval_sec > 0) {
                eff_wake = pk->wake_interval_sec;
            }
            if (!eff_prompt && pk->wake_prompt && *pk->wake_prompt) {
                eff_prompt = pk->wake_prompt;
            }
            if (pk->has_watcher && pk->source_path && *pk->source_path) {
                int wiv = pk->watch_interval_sec > 0 ? pk->watch_interval_sec : 30;
                gint64 *last = g_hash_table_lookup(watcher_last, pk->name);
                if (!last || (now - *last) >= (gint64)wiv * G_USEC_PER_SEC) {
                    if (!last) {
                        last = g_new0(gint64, 1);
                        g_hash_table_insert(watcher_last, g_strdup(pk->name), last);
                    }
                    *last = now;
                    g_autofree char *alert =
                        lua_pack_run_watcher(pk->source_path, pk->name, s->path, &g_daemon_stop);
                    if (alert && *alert) {
                        g_autofree char *src = g_strdup_printf("watch:%s", pk->name);
                        g_mutex_lock(&sctx->lock);
                        sctx->busy = true;
                        g_mutex_unlock(&sctx->lock);
                        AgentOutcome out = agent_run_event(agent, src, alert, &cb);
                        g_mutex_lock(&sctx->lock);
                        sctx->busy = false;
                        g_mutex_unlock(&sctx->lock);
                        persist_gladius_rollover(cfg, agent);
                        g_autofree char *say = session_latest(s, "say");
                        g_autofree char *ts = daemon_timestamp();
                        if (say && *say) {
                            printf("[%s] [%s] %s\n", ts, src, say);
                            fflush(stdout);
                        }
                        if (out == AGENT_ERROR && agent->last_error) {
                            fprintf(stderr, "[%s] error: %s\n", ts, agent->last_error);
                            fflush(stderr);
                        }
                        triggered = true;
                        break;
                    }
                }
            }
        }
        if (triggered) {
            continue;
        }

        if (eff_wake > 0 && (now - last_wake_us) >= (gint64)eff_wake * G_USEC_PER_SEC) {
            last_wake_us = now;
            const char *wp =
                eff_prompt
                    ? eff_prompt
                    : "Scheduled periodic check. Inspect current state, act if needed, or confirm status.";
            g_mutex_lock(&sctx->lock);
            sctx->busy = true;
            g_mutex_unlock(&sctx->lock);
            AgentOutcome out = agent_run_event(agent, "schedule", wp, &cb);
            g_mutex_lock(&sctx->lock);
            sctx->busy = false;
            g_mutex_unlock(&sctx->lock);
            persist_gladius_rollover(cfg, agent);
            g_autofree char *say = session_latest(s, "say");
            g_autofree char *ts = daemon_timestamp();
            if (say && *say) {
                printf("[%s] [schedule] %s\n", ts, say);
                fflush(stdout);
            }
            if (out == AGENT_ERROR && agent->last_error) {
                fprintf(stderr, "[%s] error: %s\n", ts, agent->last_error);
                fflush(stderr);
            }
            continue;
        }

        g_usleep(250000);
    }

    g_autofree char *tse = daemon_timestamp();
    fprintf(stderr, "[%s] Colosseum Harness daemon stopped.\n", tse);
#ifdef _WIN32
    SetConsoleCtrlHandler(daemon_ctrl_handler, FALSE);
#else
    signal(SIGINT, SIG_DFL);
    signal(SIGTERM, SIG_DFL);
#endif
    g_daemon_agent = NULL;
    daemon_stdin_ctx_detach(sctx);
    if (sth) {
        g_thread_unref(sth);
    }
    agent_free(agent);
    return 0;
}

static char *load_text_or_at_file(const char *arg, char *err, size_t err_size) {
    if (!arg || !*arg) {
        return g_strdup("");
    }
    if (arg[0] == '@' && arg[1]) {
        g_autofree char *data = NULL;
        g_autoptr(GError) gerr = NULL;
        if (!g_file_get_contents(arg + 1, &data, NULL, &gerr)) {
            if (err && err_size) {
                snprintf(err, err_size, "failed to read '%s': %s", arg + 1,
                         gerr ? gerr->message : "read error");
            }
            return NULL;
        }
        return g_steal_pointer(&data);
    }
    return g_strdup(arg);
}

static ProtocolProfile *build_profile_from_cli(
    const ColoConfig *cfg, bool for_print_prompt, const char *workspace_root,
    bool load_default_packs, GPtrArray *pack_dirs, GPtrArray *pack_files, const char *profile_path,
    const char *cli_agent, const char *agent_name, const char *agent_role,
    const char *cli_system_prompt, int replace_prompt_opt, const char *packs_csv,
    const char *enable_packs_csv, const char *disable_packs_csv, const char *enable_csv,
    const char *disable_csv, int memo_opt, int status_opt, int say_opt, int ask_opt,
    int todo_opt, int scratch_opt, char *err, size_t err_size) {
    ProtocolProfile *prof = for_print_prompt ? profile_new_default() : agent_default_profile(cfg);
    if (load_default_packs) {
        profile_load_default_packs(prof, workspace_root);
    }
    for (guint i = 0; pack_dirs && i < pack_dirs->len; i++) {
        profile_load_packs_dir(prof, pack_dirs->pdata[i]);
    }
    for (guint i = 0; pack_files && i < pack_files->len; i++) {
        if (!profile_load_pack_file(prof, pack_files->pdata[i], err, err_size)) {
            profile_free(prof);
            return NULL;
        }
    }
    if (!for_print_prompt) {
        agent_apply_config_agent(prof, cfg);
    }
    if (cli_agent && *cli_agent) {
        if (!profile_set_agent(prof, cli_agent)) {
            snprintf(err, err_size, "unknown agent '%s' (expected coding, chat, "
                                    "custom, or installed custom agent name)",
                     cli_agent);
            profile_free(prof);
            return NULL;
        }
    }
    if (profile_path) {
        if (!profile_load_file(prof, profile_path, err, err_size)) {
            profile_free(prof);
            return NULL;
        }
    }
    profile_set_identity(prof, agent_name, agent_role);
    if (cli_system_prompt || replace_prompt_opt >= 0) {
        g_autofree char *sp = NULL;
        if (cli_system_prompt) {
            sp = load_text_or_at_file(cli_system_prompt, err, err_size);
            if (!sp) {
                profile_free(prof);
                return NULL;
            }
        }
        bool rep = replace_prompt_opt >= 0 ? (replace_prompt_opt != 0) : prof->replace_system_prompt;
        profile_set_system_prompt(prof, sp, rep);
    }
    if (packs_csv) {
        // Support built-in pack names (all, none, core, fs, ...) AND loaded custom pack names!
        bool has_all = false;
        unsigned builtin_mask = 0;
        g_autoptr(GPtrArray) custom_enable = g_ptr_array_new_with_free_func(g_free);
        g_auto(GStrv) parts = g_strsplit(packs_csv, ",", -1);
        for (char **it = parts; *it; it++) {
            char *s = g_strstrip(*it);
            if (!*s || g_str_equal(s, "none")) {
                continue;
            }
            if (g_str_equal(s, "all")) {
                has_all = true;
                builtin_mask |= PACK_ALL;
                continue;
            }
            bool bok = false;
            unsigned bit = profile_parse_pack_list(s, &bok);
            if (bok && bit) {
                builtin_mask |= bit;
            } else if (profile_find_pack(prof, s)) {
                g_ptr_array_add(custom_enable, g_strdup(s));
            } else {
                snprintf(err, err_size, "unknown pack in --packs=%s", s);
                profile_free(prof);
                return NULL;
            }
        }
        profile_set_packs(prof, builtin_mask);
        if (!has_all) {
            for (guint i = 0; prof->packs && i < prof->packs->len; i++) {
                PackInfo *pk = prof->packs->pdata[i];
                if (!pk->builtin) {
                    profile_set_pack_enabled(prof, pk->name, false);
                }
            }
        } else {
            for (guint i = 0; prof->packs && i < prof->packs->len; i++) {
                PackInfo *pk = prof->packs->pdata[i];
                if (!pk->builtin) {
                    profile_set_pack_enabled(prof, pk->name, true);
                }
            }
        }
        for (guint i = 0; i < custom_enable->len; i++) {
            profile_set_pack_enabled(prof, custom_enable->pdata[i], true);
        }
    }
    if (disable_packs_csv) {
        g_auto(GStrv) parts = g_strsplit(disable_packs_csv, ",", -1);
        for (char **it = parts; *it; it++) {
            char *s = g_strstrip(*it);
            if (*s && !profile_set_pack_enabled(prof, s, false)) {
                snprintf(err, err_size, "unknown pack in --disable-pack=%s", s);
                profile_free(prof);
                return NULL;
            }
        }
    }
    if (enable_packs_csv) {
        g_auto(GStrv) parts = g_strsplit(enable_packs_csv, ",", -1);
        for (char **it = parts; *it; it++) {
            char *s = g_strstrip(*it);
            if (*s && !profile_set_pack_enabled(prof, s, true)) {
                snprintf(err, err_size, "unknown pack in --enable-pack=%s", s);
                profile_free(prof);
                return NULL;
            }
        }
    }
    if (memo_opt >= 0) {
        profile_set_memo(prof, (MemoMode)memo_opt);
    }
    if (status_opt == 0) {
        profile_set_status(prof, false);
    }
    if (say_opt == 0) {
        profile_set_say(prof, false, false);
    }
    if (ask_opt == 0) {
        profile_set_command_enabled(prof, "ask", false);
    }
    if (todo_opt == 0) {
        profile_set_todo(prof, false);
    }
    if (scratch_opt == 0) {
        prof->enable_scratch = false;
    }
    if (disable_csv) {
        g_auto(GStrv) parts = g_strsplit(disable_csv, ",", -1);
        for (char **it = parts; *it; it++) {
            char *s = g_strstrip(*it);
            if (*s) {
                profile_set_command_enabled(prof, s, false);
            }
        }
    }
    if (enable_csv) {
        g_auto(GStrv) parts = g_strsplit(enable_csv, ",", -1);
        for (char **it = parts; *it; it++) {
            char *s = g_strstrip(*it);
            if (*s) {
                profile_set_command_enabled(prof, s, true);
            }
        }
    }
    return prof;
}

#ifdef _WIN32
static UINT g_win_orig_in_cp = 0;
static UINT g_win_orig_out_cp = 0;
static bool g_win_cp_saved = false;

static void win_restore_console_cp(void) {
    if (!g_win_cp_saved) {
        return;
    }
    if (g_win_orig_in_cp) {
        SetConsoleCP(g_win_orig_in_cp);
    }
    if (g_win_orig_out_cp) {
        SetConsoleOutputCP(g_win_orig_out_cp);
    }
    g_win_cp_saved = false;
}

static void win_enable_utf8_console(void) {
    UINT in_cp = GetConsoleCP();
    UINT out_cp = GetConsoleOutputCP();
    if (in_cp || out_cp) {
        g_win_orig_in_cp = in_cp;
        g_win_orig_out_cp = out_cp;
        g_win_cp_saved = true;
        SetConsoleCP(CP_UTF8);
        SetConsoleOutputCP(CP_UTF8);
        atexit(win_restore_console_cp);
    }
}
#endif

typedef struct {
    bool on_progress_line;
} CliUpdateProgressCtx;

static void cli_update_progress(UpdateState st, int pct, const char *msg, void *ud) {
    CliUpdateProgressCtx *ctx = ud;
    const char *text = msg ? msg : "";
    if (st == UPDATE_DOWNLOADING) {
        if (strchr(text, '%')) {
            fprintf(stderr, "\r  %s   ", text);
        } else {
            fprintf(stderr, "\r  %s (%d%%)   ", text, pct);
        }
        if (ctx) {
            ctx->on_progress_line = true;
        }
    } else {
        if (ctx && ctx->on_progress_line) {
            fputc('\n', stderr);
            ctx->on_progress_line = false;
        }
        fprintf(stderr, "  %s\n", text);
    }
    fflush(stderr);
}

static int run_cli_update(bool check_only) {
    UpdateStatus st = {0};
    g_autofree char *err = NULL;
    printf("Checking for Colosseum updates (current: v%s, platform: %s)...\n", COLOSSEUM_VERSION,
           updater_platform_target());
    if (!updater_check_sync(&st, &err)) {
        fprintf(stderr, "Update check failed: %s\n", err ? err : "unknown error");
        update_status_clear(&st);
        return 1;
    }
    if (st.state != UPDATE_AVAILABLE) {
        printf("Colosseum v%s is already up to date (latest: %s).\n", COLOSSEUM_VERSION,
               st.tag_name ? st.tag_name : COLOSSEUM_VERSION);
        update_status_clear(&st);
        return 0;
    }
    const char *tag = st.tag_name ? st.tag_name : "";
    printf("New version available: v%s -> %s%s\n", COLOSSEUM_VERSION,
           (tag[0] == 'v' || tag[0] == 'V') ? "" : "v", tag);
    if (st.release_url && *st.release_url) {
        printf("Release: %s\n", st.release_url);
    }
    if (check_only) {
        update_status_clear(&st);
        return 0;
    }
    g_autofree char *stage_dir = NULL;
    CliUpdateProgressCtx prog_ctx = {0};
    if (!updater_prepare_sync(&st, cli_update_progress, &prog_ctx, &stage_dir, &err)) {
        if (prog_ctx.on_progress_line) {
            fputc('\n', stderr);
        }
        fprintf(stderr, "Update failed: %s\n", err ? err : "unknown error");
        update_status_clear(&st);
        return 1;
    }
    printf("Update ready - launching Colosseum %s...\n", st.tag_name);
    fflush(stdout);
#ifdef _WIN32
    win_restore_console_cp();
#endif
    // For CLI `colo update`, relaunch with `--version` so user sees the updated binary verify itself.
    char *ver_argv[] = {(char *)"colo", (char *)"--version", NULL};
    updater_set_launch_args(2, ver_argv);
    if (!updater_execute_restart(stage_dir, false, true, &err)) {
        fprintf(stderr, "Update handoff failed: %s\n", err ? err : "unknown error");
        update_status_clear(&st);
        return 1;
    }
    update_status_clear(&st);
    return 0;
}

int main(int argc, char **argv) {
#ifdef _WIN32
    win_enable_utf8_console();
    g_auto(GStrv) win_argv = g_win32_get_command_line();
    if (win_argv && win_argv[0]) {
        argc = (int)g_strv_length(win_argv);
        argv = win_argv;
    }
#endif
    setlocale(LC_ALL, "");
    umask(0077);
    colo_runtime_init();
    updater_cleanup_old_binaries();
    updater_set_launch_args(argc, argv);
    const char *root = ".", *file = NULL, *db = NULL;
    const char *profile_path = NULL, *agent_name = NULL, *agent_role = NULL;
    const char *cli_agent = NULL, *cli_system_prompt = NULL;
    const char *packs_csv = NULL, *enable_packs_csv = NULL, *disable_packs_csv = NULL;
    const char *enable_csv = NULL, *disable_csv = NULL;
    const char *cli_url = NULL, *cli_key = NULL, *cli_model = NULL, *cli_effort = NULL;
    const char *cli_api = NULL, *cli_user_agent = NULL, *cli_context_window = NULL;
    const char *cli_models_file = NULL, *cli_max_tokens = NULL;
    const char *cli_model_reasoning = NULL, *cli_model_efforts = NULL;
    bool cli_no_models_db = false;
    int cli_model_vision = -1;
    const char *cli_model_explore = NULL, *cli_model_work = NULL;
    const char *cli_model_review = NULL, *cli_model_title = NULL;
    const char *cli_gladius_bin = NULL, *cli_gladius_account = NULL;
    bool cli_gladius = false;
#ifndef COLOSSEUM_SERVER_ONLY
    bool motion = getenv("COLOSSEUM_REDUCED_MOTION") == NULL;
#endif
    Finish finish = COMPLETE;
    bool verbose = false, print_prompt = false, compact_between = false;
    bool json_out = false, stdio_mode = false, load_default_packs = true;
    bool serve_mode = false, daemon_mode = false, api_only = false, open_browser = false;
#ifdef COLOSSEUM_SERVER_ONLY
    api_only = true;
#endif
    bool daemon_with_http = false, daemon_no_stdin = false;
    const char *srv_host = "127.0.0.1";
    int srv_port = 4096;
    const char *srv_token = getenv("COLOSSEUM_SERVER_TOKEN");
    if (!srv_token || !*srv_token) {
        srv_token = getenv("COLOSSEUM_ACCESS_KEY");
    }
    const char *srv_cors = NULL;
    const char *srv_web_dir = NULL;
    int srv_max_sessions = 0;
    bool no_workspace_opt = false;
#ifndef COLOSSEUM_SERVER_ONLY
    bool no_web_mods_opt = false;
#endif
    int wake_interval_sec = 0;
    const char *wake_prompt = NULL;

    int memo_opt = -1, status_opt = -1, say_opt = -1, auto_title_opt = -1;
    int ask_opt = -1, todo_opt = -1, scratch_opt = -1, replace_prompt_opt = -1;
    g_autoptr(GPtrArray) prompts = g_ptr_array_new();
    g_autoptr(GPtrArray) pack_files = g_ptr_array_new();
    g_autoptr(GPtrArray) pack_dirs = g_ptr_array_new();

    // Support friendly subcommands: `colo serve ...`, `colo web ...`, `colo stdio ...`, `colo pack ...`
    if (argc >= 2 && argv[1][0] != '-') {
        if (g_str_equal(argv[1], "pack") || g_str_equal(argv[1], "packs")) {
            const char *action = argc >= 3 ? argv[2] : "list";
            bool ws_scope = false;
            const char *arg_val = NULL;
            for (int i = 3; i < argc; i++) {
                if (g_str_equal(argv[i], "--workspace") || g_str_equal(argv[i], "-w")) {
                    ws_scope = true;
                } else if (!arg_val) {
                    arg_val = argv[i];
                }
            }
            g_autofree char *cwd = g_get_current_dir();
            ProtocolProfile *prof = profile_new_default();
            profile_load_default_packs(prof, cwd);
            if (g_str_equal(action, "install") || g_str_equal(action, "add")) {
                if (!arg_val) {
                    fputs("Usage: colo pack install <file.lua|file.ini|folder|url> [--workspace]\n",
                          stderr);
                    profile_free(prof);
                    return 2;
                }
                char ierr[256] = {0};
                g_autofree char *installed = NULL;
                if (!profile_install_pack_addon(prof, arg_val, ws_scope ? cwd : NULL, &installed,
                                                ierr, sizeof ierr)) {
                    fprintf(stderr, "Failed to install pack addon: %s\n", ierr);
                    profile_free(prof);
                    return 1;
                }
                printf("Installed pack addon '%s' (%s)\n", installed ? installed : "addon",
                       ws_scope ? "workspace" : "global");
                profile_free(prof);
                return 0;
            }
            if (g_str_equal(action, "remove") || g_str_equal(action, "rm") ||
                g_str_equal(action, "delete")) {
                if (!arg_val) {
                    fputs("Usage: colo pack remove <name>\n", stderr);
                    profile_free(prof);
                    return 2;
                }
                char derr[256] = {0};
                if (!profile_delete_custom_pack(prof, arg_val, true, derr, sizeof derr)) {
                    fprintf(stderr, "Failed to remove pack '%s': %s\n", arg_val, derr);
                    profile_free(prof);
                    return 1;
                }
                printf("Removed custom pack '%s'\n", arg_val);
                profile_free(prof);
                return 0;
            }
            // Default: list
            g_autofree char *gdir = profile_packs_dir();
            g_autofree char *gadir = profile_agents_dir();
            g_autofree char *gsdir = profile_skills_dir();
            printf("Global packs dir:  %s\nGlobal agents dir: %s\nGlobal skills dir: %s\n",
                   gdir, gadir, gsdir);
            for (guint i = 0; prof->packs && i < prof->packs->len; i++) {
                const PackInfo *pk = prof->packs->pdata[i];
                const char *kind_s = pk->builtin ? "builtin" : (pk->is_agent ? "agent" : "custom");
                printf("  %-14s [%s, %s]  %s\n", pk->name, kind_s,
                       pk->enabled ? "on" : "off", pk->description ? pk->description : "");
            }
            profile_free(prof);
            return 0;
        } else if (g_str_equal(argv[1], "agent") || g_str_equal(argv[1], "agents")) {
            g_autofree char *cwd = g_get_current_dir();
            ColoConfig *mcfg = config_load();
            ProtocolProfile *mprof = agent_default_profile(mcfg);
            profile_load_default_packs(mprof, cwd);
            if (argc >= 3 && !g_str_equal(argv[2], "list")) {
                const char *target = g_str_equal(argv[2], "set") && argc >= 4 ? argv[3] : argv[2];
                if (!profile_set_agent(mprof, target)) {
                    fprintf(stderr, "Unknown agent '%s'\n", target);
                    profile_free(mprof);
                    config_free(mcfg);
                    return 1;
                }
                config_set_active_agent(mcfg, mprof->active_agent);
                if (g_str_equal(mprof->active_agent, "coding")) {
                    config_set_agent_identity(mcfg, "", "");
                    config_set_system_prompt(mcfg, "", false);
                    config_set_disabled_packs(mcfg, "");
                    config_set_disabled_commands(mcfg, "");
                    config_set_enabled_commands(mcfg, "");
                }
                config_save(mcfg, NULL);
                printf("Active agent set to '%s'\n", mprof->active_agent);
            } else {
                const char *cur = (mcfg->active_agent && *mcfg->active_agent) ? mcfg->active_agent
                                                                              : "coding";
                printf("Active agent: %s\n\nBuilt-in agents:\n", cur);
                printf("  %-16s Full &-protocol coding agent (default packs)\n", "coding");
                printf("  %-16s Plain LLM chat (zero &-protocol, zero packs, custom prompt)\n", "chat");
                printf("  %-16s Manual pack, command, identity & system prompt control\n", "custom");
                bool any_a = false;
                for (guint i = 0; mprof->packs && i < mprof->packs->len; i++) {
                    const PackInfo *pk = mprof->packs->pdata[i];
                    if (!pk->builtin && pk->is_agent) {
                        if (!any_a) {
                            printf("\nInstalled custom agents:\n");
                            any_a = true;
                        }
                        printf("  %-16s %s\n", pk->name, pk->description ? pk->description : "");
                    }
                }
            }
            profile_free(mprof);
            config_free(mcfg);
            return 0;
        } else if (g_str_equal(argv[1], "daemon")) {
            daemon_mode = true;
#ifdef _WIN32
            g_free(argv[1]);
            argv[1] = g_strdup(argv[0]);
#else
            argv[1] = argv[0];
#endif
            argv++;
            argc--;
        } else if (g_str_equal(argv[1], "chat")) {
            cli_agent = "chat";
#ifdef _WIN32
            g_free(argv[1]);
            argv[1] = g_strdup(argv[0]);
#else
            argv[1] = argv[0];
#endif
            argv++;
            argc--;
        } else if (g_str_equal(argv[1], "update")) {
            bool check_only = false;
            for (int i = 2; i < argc; i++) {
                if (g_str_equal(argv[i], "--check") || g_str_equal(argv[i], "-c")) {
                    check_only = true;
                }
            }
            return run_cli_update(check_only);
        } else if (g_str_equal(argv[1], "serve") || g_str_equal(argv[1], "server")) {
            serve_mode = true;
#ifdef _WIN32
            g_free(argv[1]);
            argv[1] = g_strdup(argv[0]);
#else
            argv[1] = argv[0];
#endif
            argv++;
            argc--;
        } else if (g_str_equal(argv[1], "web")) {
            serve_mode = true;
#ifdef COLOSSEUM_SERVER_ONLY
            fprintf(stderr,
                    "colo-server: server-only build has no embedded Web UI; starting headless API server.\n");
            open_browser = false;
#else
            open_browser = true;
#endif
#ifdef _WIN32
            g_free(argv[1]);
            argv[1] = g_strdup(argv[0]);
#else
            argv[1] = argv[0];
#endif
            argv++;
            argc--;
        } else if (g_str_equal(argv[1], "stdio")) {
            stdio_mode = true;
#ifdef _WIN32
            g_free(argv[1]);
            argv[1] = g_strdup(argv[0]);
#else
            argv[1] = argv[0];
#endif
            argv++;
            argc--;
#ifndef COLOSSEUM_SERVER_ONLY
        } else if (g_str_equal(argv[1], "mod") || g_str_equal(argv[1], "mods")) {
            const char *action = argc >= 3 ? argv[2] : "list";
            const char *arg1 = argc >= 4 ? argv[3] : NULL;
            const char *arg2 = argc >= 5 ? argv[4] : NULL;
            if (g_str_equal(action, "path")) {
                g_autofree char *dir = web_mods_user_dir();
                puts(dir ? dir : "");
                return 0;
            }
            if (g_str_equal(action, "list") || g_str_equal(action, "ls")) {
                g_autofree char *dir = web_mods_user_dir();
                g_autoptr(GPtrArray) list = web_mods_scan();
                printf("Web mods dir: %s\n", dir ? dir : "");
                if (!list || list->len == 0) {
                    puts("  (no mods installed)");
                    return 0;
                }
                for (guint i = 0; i < list->len; i++) {
                    const WebMod *wm = list->pdata[i];
                    const char *st = (wm->error && *wm->error) ? "err"
                                     : wm->enabled             ? "on"
                                                               : "off";
                    printf("  %-18s [%-3s] ord=%-3d v%-7s %s%s%s\n",
                           wm->id ? wm->id : "", st, wm->order,
                           wm->version ? wm->version : "1.0.0",
                           wm->name ? wm->name : "",
                           (wm->error && *wm->error) ? "  ERROR: "
                           : (wm->description && *wm->description) ? "  - "
                                                                   : "",
                           (wm->error && *wm->error) ? wm->error
                           : (wm->description ? wm->description : ""));
                }
                return 0;
            }
            if (g_str_equal(action, "info")) {
                if (!arg1) {
                    fputs("Usage: colo mod info <id>\n", stderr);
                    return 2;
                }
                WebMod *wm = web_mods_find(arg1);
                if (!wm) {
                    fprintf(stderr, "Web mod '%s' not found\n", arg1);
                    return 1;
                }
                printf("id:          %s\nname:        %s\nversion:     %s\nenabled:     %s\n"
                       "order:       %d\ndir:         %s\nmanifest:    %s\n",
                       wm->id ? wm->id : "", wm->name ? wm->name : "",
                       wm->version ? wm->version : "1.0.0", wm->enabled ? "true" : "false",
                       wm->order, wm->dir_path ? wm->dir_path : "",
                       wm->manifest_path ? wm->manifest_path : "");
                if (wm->description && *wm->description) {
                    printf("description: %s\n", wm->description);
                }
                if (wm->author && *wm->author) {
                    printf("author:      %s\n", wm->author);
                }
                if (wm->error && *wm->error) {
                    printf("error:       %s\n", wm->error);
                }
                printf("styles:      ");
                for (guint i = 0; wm->styles && i < wm->styles->len; i++) {
                    printf("%s%s", i ? ", " : "", (const char *)wm->styles->pdata[i]);
                }
                putchar('\n');
                printf("scripts:     ");
                for (guint i = 0; wm->scripts && i < wm->scripts->len; i++) {
                    printf("%s%s", i ? ", " : "", (const char *)wm->scripts->pdata[i]);
                }
                putchar('\n');
                g_autoptr(GPtrArray) files = web_mods_list_files(arg1);
                printf("files:       ");
                for (guint i = 0; files && i < files->len; i++) {
                    printf("%s%s", i ? ", " : "", (const char *)files->pdata[i]);
                }
                putchar('\n');
                web_mod_free(wm);
                return 0;
            }
            if (g_str_equal(action, "create") || g_str_equal(action, "new")) {
                if (!arg1) {
                    fputs("Usage: colo mod create <id> [name]\n", stderr);
                    return 2;
                }
                char merr[256] = {0};
                g_autofree char *out_dir = NULL;
                if (!web_mods_create(arg1, arg2, NULL, NULL, NULL, &out_dir, merr, sizeof merr)) {
                    fprintf(stderr, "Failed to create mod: %s\n", merr);
                    return 1;
                }
                printf("Created web mod '%s' at %s\n", arg1, out_dir ? out_dir : "");
                return 0;
            }
            if (g_str_equal(action, "install") || g_str_equal(action, "add")) {
                if (!arg1) {
                    fputs("Usage: colo mod install <folder>\n", stderr);
                    return 2;
                }
                char merr[256] = {0};
                g_autofree char *installed_id = NULL;
                if (!web_mods_install_dir(arg1, &installed_id, merr, sizeof merr)) {
                    fprintf(stderr, "Failed to install mod: %s\n", merr);
                    return 1;
                }
                g_autofree char *dir = web_mods_user_dir();
                printf("Installed web mod '%s' into %s/%s\n", installed_id ? installed_id : "",
                       dir ? dir : "", installed_id ? installed_id : "");
                return 0;
            }
            if (g_str_equal(action, "enable") || g_str_equal(action, "on") ||
                g_str_equal(action, "disable") || g_str_equal(action, "off") ||
                g_str_equal(action, "toggle")) {
                if (!arg1) {
                    fprintf(stderr, "Usage: colo mod %s <id>\n", action);
                    return 2;
                }
                bool want = true;
                if (g_str_equal(action, "disable") || g_str_equal(action, "off")) {
                    want = false;
                } else if (g_str_equal(action, "toggle")) {
                    WebMod *wm = web_mods_find(arg1);
                    if (!wm) {
                        fprintf(stderr, "Web mod '%s' not found\n", arg1);
                        return 1;
                    }
                    want = !wm->enabled;
                    web_mod_free(wm);
                }
                char merr[256] = {0};
                if (!web_mods_set_enabled(arg1, want, merr, sizeof merr)) {
                    fprintf(stderr, "Failed to update mod '%s': %s\n", arg1, merr);
                    return 1;
                }
                printf("Web mod '%s' %s\n", arg1, want ? "enabled" : "disabled");
                return 0;
            }
            if (g_str_equal(action, "remove") || g_str_equal(action, "rm") ||
                g_str_equal(action, "delete")) {
                if (!arg1) {
                    fputs("Usage: colo mod remove <id>\n", stderr);
                    return 2;
                }
                char merr[256] = {0};
                if (!web_mods_delete(arg1, merr, sizeof merr)) {
                    fprintf(stderr, "Failed to remove mod '%s': %s\n", arg1, merr);
                    return 1;
                }
                printf("Removed web mod '%s'\n", arg1);
                return 0;
            }
            fprintf(stderr,
                    "Usage: colo mod [list | path | info <id> | create <id> [name] | "
                    "install <folder> | enable|disable|toggle <id> | remove <id>]\n");
            return 2;
#endif
        }
    }

    enum {
        OPT_PROFILE = 1000,
        OPT_NAME,
        OPT_ROLE,
        OPT_PACKS,
        OPT_ENABLE_PACK,
        OPT_DISABLE_PACK,
        OPT_PACK_FILE,
        OPT_PACK_DIR,
        OPT_NO_DEFAULT_PACKS,
        OPT_ENABLE,
        OPT_DISABLE,
        OPT_NO_MEMO,
        OPT_WITH_MEMO,
        OPT_NO_STATUS,
        OPT_NO_SAY,
        OPT_NO_AUTO_TITLE,
        OPT_AUTO_TITLE,
        OPT_PRINT_PROMPT,
        OPT_BASE_URL,
        OPT_API_KEY,
        OPT_API,
        OPT_USER_AGENT,
        OPT_CONTEXT_WINDOW,
        OPT_MODELS_FILE,
        OPT_NO_MODELS_DB,
        OPT_MAX_TOKENS,
        OPT_MODEL_REASONING,
        OPT_MODEL_EFFORTS,
        OPT_MODEL_VISION,
        OPT_NO_MODEL_VISION,
        OPT_EFFORT,
        OPT_PROMPT,
        OPT_COMPACT_BETWEEN,
        OPT_JSON,
        OPT_STDIO,
        OPT_SERVE,
        OPT_WEB,
        OPT_HOST,
        OPT_PORT,
        OPT_API_ONLY,
        OPT_OPEN,
        OPT_TOKEN,
        OPT_NO_AUTH,
        OPT_CORS,
        OPT_WEB_DIR,
        OPT_GLADIUS,
        OPT_GLADIUS_BIN,
        OPT_GLADIUS_ACCOUNT,
        OPT_MODEL_EXPLORE,
        OPT_MODEL_WORK,
        OPT_MODEL_REVIEW,
        OPT_MODEL_TITLE,
        OPT_MODE,
        OPT_CHAT,
        OPT_SYSTEM_PROMPT,
        OPT_REPLACE_PROMPT,
        OPT_NO_ASK,
        OPT_NO_TODO,
        OPT_NO_SCRATCH,
        OPT_WAKE_EVERY,
        OPT_WAKE_PROMPT,
        OPT_NO_STDIN,
        OPT_NO_WORKSPACE,
#ifndef COLOSSEUM_SERVER_ONLY
        OPT_NO_WEB_MODS,
#endif
        OPT_MAX_SESSIONS
    };
    const struct option options[] = {
        {"root", 1, NULL, 'r'},
        {"replay", 1, NULL, 'p'},
        {"finish", 1, NULL, 'f'},
        {"memory", 0, NULL, 'm'},
        {"no-motion", 0, NULL, 'n'},
        {"help", 0, NULL, 'h'},
        {"version", 0, NULL, 'V'},
        {"verbose", 0, NULL, 'v'},
        {"model", 1, NULL, 'M'},
        {"model-explore", 1, NULL, OPT_MODEL_EXPLORE},
        {"model-work", 1, NULL, OPT_MODEL_WORK},
        {"model-review", 1, NULL, OPT_MODEL_REVIEW},
        {"model-title", 1, NULL, OPT_MODEL_TITLE},
        {"base-url", 1, NULL, OPT_BASE_URL},
        {"api-key", 1, NULL, OPT_API_KEY},
        {"api", 1, NULL, OPT_API},
        {"user-agent", 1, NULL, OPT_USER_AGENT},
        {"context-window", 1, NULL, OPT_CONTEXT_WINDOW},
        {"models-file", 1, NULL, OPT_MODELS_FILE},
        {"no-models-db", 0, NULL, OPT_NO_MODELS_DB},
        {"max-tokens", 1, NULL, OPT_MAX_TOKENS},
        {"max-output", 1, NULL, OPT_MAX_TOKENS},
        {"model-reasoning", 1, NULL, OPT_MODEL_REASONING},
        {"model-efforts", 1, NULL, OPT_MODEL_EFFORTS},
        {"model-vision", 0, NULL, OPT_MODEL_VISION},
        {"no-model-vision", 0, NULL, OPT_NO_MODEL_VISION},
        {"effort", 1, NULL, OPT_EFFORT},
        {"prompt", 1, NULL, OPT_PROMPT},
        {"compact-between", 0, NULL, OPT_COMPACT_BETWEEN},
        {"json", 0, NULL, OPT_JSON},
        {"stdio", 0, NULL, OPT_STDIO},
        {"serve", 0, NULL, OPT_SERVE},
        {"web", 0, NULL, OPT_WEB},
        {"host", 1, NULL, OPT_HOST},
        {"bind", 1, NULL, OPT_HOST},
        {"port", 1, NULL, OPT_PORT},
        {"api-only", 0, NULL, OPT_API_ONLY},
        {"open", 0, NULL, OPT_OPEN},
        {"token", 1, NULL, OPT_TOKEN},
        {"access-key", 1, NULL, OPT_TOKEN},
        {"no-auth", 0, NULL, OPT_NO_AUTH},
        {"cors", 1, NULL, OPT_CORS},
        {"web-dir", 1, NULL, OPT_WEB_DIR},
        {"gladius", 0, NULL, OPT_GLADIUS},
        {"gladius-bin", 1, NULL, OPT_GLADIUS_BIN},
        {"gladius-account", 1, NULL, OPT_GLADIUS_ACCOUNT},
        {"profile", 1, NULL, OPT_PROFILE},
        {"agent", 1, NULL, OPT_MODE},
        {"chat", 0, NULL, OPT_CHAT},
        {"name", 1, NULL, OPT_NAME},
        {"role", 1, NULL, OPT_ROLE},
        {"system-prompt", 1, NULL, OPT_SYSTEM_PROMPT},
        {"replace-prompt", 0, NULL, OPT_REPLACE_PROMPT},
        {"packs", 1, NULL, OPT_PACKS},
        {"enable-pack", 1, NULL, OPT_ENABLE_PACK},
        {"disable-pack", 1, NULL, OPT_DISABLE_PACK},
        {"pack-file", 1, NULL, OPT_PACK_FILE},
        {"pack-dir", 1, NULL, OPT_PACK_DIR},
        {"no-default-packs", 0, NULL, OPT_NO_DEFAULT_PACKS},
        {"enable", 1, NULL, OPT_ENABLE},
        {"disable", 1, NULL, OPT_DISABLE},
        {"no-memo", 0, NULL, OPT_NO_MEMO},
        {"with-memo", 0, NULL, OPT_WITH_MEMO},
        {"no-status", 0, NULL, OPT_NO_STATUS},
        {"no-say", 0, NULL, OPT_NO_SAY},
        {"no-ask", 0, NULL, OPT_NO_ASK},
        {"no-todo", 0, NULL, OPT_NO_TODO},
        {"no-scratch", 0, NULL, OPT_NO_SCRATCH},
        {"wake-every", 1, NULL, OPT_WAKE_EVERY},
        {"wake-prompt", 1, NULL, OPT_WAKE_PROMPT},
        {"no-stdin", 0, NULL, OPT_NO_STDIN},
        {"no-workspace", 0, NULL, OPT_NO_WORKSPACE},
#ifndef COLOSSEUM_SERVER_ONLY
        {"no-web-mods", 0, NULL, OPT_NO_WEB_MODS},
#endif
        {"max-sessions", 1, NULL, OPT_MAX_SESSIONS},
        {"no-auto-title", 0, NULL, OPT_NO_AUTO_TITLE},
        {"auto-title", 0, NULL, OPT_AUTO_TITLE},
        {"print-prompt", 0, NULL, OPT_PRINT_PROMPT},
        {NULL, 0, NULL, 0}};
    int opt;
    while ((opt = getopt_long(argc, argv, "", options, NULL)) != -1) {
        switch (opt) {
        case 'M':
            cli_model = optarg;
            break;
        case OPT_BASE_URL:
            cli_url = optarg;
            break;
        case OPT_API_KEY:
            cli_key = optarg;
            break;
        case OPT_API:
            cli_api = optarg;
            break;
        case OPT_USER_AGENT:
            cli_user_agent = optarg;
            break;
        case OPT_CONTEXT_WINDOW:
            cli_context_window = optarg;
            break;
        case OPT_MODELS_FILE:
            cli_models_file = optarg;
            break;
        case OPT_NO_MODELS_DB:
            cli_no_models_db = true;
            break;
        case OPT_MAX_TOKENS:
            cli_max_tokens = optarg;
            break;
        case OPT_MODEL_REASONING:
            cli_model_reasoning = optarg;
            break;
        case OPT_MODEL_EFFORTS:
            cli_model_efforts = optarg;
            break;
        case OPT_MODEL_VISION:
            cli_model_vision = 1;
            break;
        case OPT_NO_MODEL_VISION:
            cli_model_vision = 0;
            break;
        case OPT_EFFORT:
            cli_effort = optarg;
            break;
        case OPT_PROMPT:
            g_ptr_array_add(prompts, (gpointer)optarg);
            break;
        case OPT_COMPACT_BETWEEN:
            compact_between = true;
            break;
        case OPT_JSON:
            json_out = true;
            break;
        case OPT_STDIO:
            stdio_mode = true;
            break;
        case OPT_SERVE:
            serve_mode = true;
            break;
        case OPT_WEB:
            serve_mode = true;
            open_browser = true;
            break;
        case OPT_HOST:
            srv_host = optarg;
            break;
        case OPT_PORT: {
            char *pend = NULL;
            long pv = strtol(optarg, &pend, 10);
            if (!pend || pend == optarg || *pend != '\0' || pv < 0 || pv > 65535) {
                fputs("Invalid --port (expected 0-65535)\n", stderr);
                return 2;
            }
            srv_port = (int)pv;
            if (daemon_mode) {
                daemon_with_http = true;
            }
            break;
        }
        case OPT_API_ONLY:
            api_only = true;
            if (daemon_mode) {
                daemon_with_http = true;
            } else {
                serve_mode = true;
            }
            break;
        case OPT_OPEN:
#ifndef COLOSSEUM_SERVER_ONLY
            open_browser = true;
#endif
            break;
        case OPT_TOKEN:
            srv_token = optarg;
            break;
        case OPT_NO_AUTH:
            srv_token = NULL;
            break;
        case OPT_CORS:
            srv_cors = optarg;
            break;
        case OPT_WEB_DIR:
            srv_web_dir = optarg;
            break;
        case OPT_GLADIUS:
            cli_gladius = true;
            break;
        case OPT_GLADIUS_BIN:
            cli_gladius_bin = optarg;
            break;
        case OPT_GLADIUS_ACCOUNT:
            cli_gladius_account = optarg;
            break;
        case OPT_MODEL_EXPLORE:
            cli_model_explore = optarg;
            break;
        case OPT_MODEL_WORK:
            cli_model_work = optarg;
            break;
        case OPT_MODEL_REVIEW:
            cli_model_review = optarg;
            break;
        case OPT_MODEL_TITLE:
            cli_model_title = optarg;
            break;
        case 'r':
            root = optarg;
            break;
        case 'p':
            file = optarg;
            break;
        case 'm':
            db = ":memory:";
            break;
        case 'v':
            verbose = true;
            break;
        case 'n':
#ifndef COLOSSEUM_SERVER_ONLY
            motion = false;
#endif
            break;
        case 'f':
            if (!finish_parse(optarg, &finish)) {
                fputs("Unknown finish reason\n", stderr);
                return 2;
            }
            break;
        case OPT_PROFILE:
            profile_path = optarg;
            break;
        case OPT_MODE:
            cli_agent = optarg;
            break;
        case OPT_CHAT:
            cli_agent = "chat";
            break;
        case OPT_NAME:
            agent_name = optarg;
            break;
        case OPT_ROLE:
            agent_role = optarg;
            break;
        case OPT_SYSTEM_PROMPT:
            cli_system_prompt = optarg;
            break;
        case OPT_REPLACE_PROMPT:
            replace_prompt_opt = 1;
            break;
        case OPT_NO_ASK:
            ask_opt = 0;
            break;
        case OPT_NO_TODO:
            todo_opt = 0;
            break;
        case OPT_NO_SCRATCH:
            scratch_opt = 0;
            break;
        case OPT_WAKE_EVERY:
            wake_interval_sec = parse_duration_seconds(optarg);
            if (wake_interval_sec <= 0) {
                fputs("Invalid --wake-every duration (e.g. 60, 5m, 1h)\n", stderr);
                return 2;
            }
            break;
        case OPT_WAKE_PROMPT:
            wake_prompt = optarg;
            break;
        case OPT_NO_STDIN:
            daemon_no_stdin = true;
            break;
        case OPT_NO_WORKSPACE:
            no_workspace_opt = true;
            break;
#ifndef COLOSSEUM_SERVER_ONLY
        case OPT_NO_WEB_MODS:
            no_web_mods_opt = true;
            break;
#endif
        case OPT_MAX_SESSIONS:
            srv_max_sessions = atoi(optarg);
            if (srv_max_sessions < 1) {
                srv_max_sessions = 1;
            } else if (srv_max_sessions > 1024) {
                srv_max_sessions = 1024;
            }
            break;
        case OPT_PACKS:
            packs_csv = optarg;
            break;
        case OPT_ENABLE_PACK:
            enable_packs_csv = optarg;
            break;
        case OPT_DISABLE_PACK:
            disable_packs_csv = optarg;
            break;
        case OPT_PACK_FILE:
            g_ptr_array_add(pack_files, (gpointer)optarg);
            break;
        case OPT_PACK_DIR:
            g_ptr_array_add(pack_dirs, (gpointer)optarg);
            break;
        case OPT_NO_DEFAULT_PACKS:
            load_default_packs = false;
            break;
        case OPT_ENABLE:
            enable_csv = optarg;
            break;
        case OPT_DISABLE:
            disable_csv = optarg;
            break;
        case OPT_NO_MEMO:
            memo_opt = MEMO_OFF;
            break;
        case OPT_WITH_MEMO:
            memo_opt = MEMO_REQUIRED;
            break;
        case OPT_NO_STATUS:
            status_opt = 0;
            break;
        case OPT_NO_SAY:
            say_opt = 0;
            break;
        case OPT_NO_AUTO_TITLE:
            auto_title_opt = 0;
            break;
        case OPT_AUTO_TITLE:
            auto_title_opt = 1;
            break;
        case OPT_PRINT_PROMPT:
            print_prompt = true;
            break;
        case 'V':
#ifdef COLOSSEUM_SERVER_ONLY
            puts("Colosseum Server (colo-server) " COLOSSEUM_VERSION);
#else
            puts("Colosseum Harness (colo) " COLOSSEUM_VERSION);
#endif
            return 0;
        case 'h':
#ifdef COLOSSEUM_SERVER_ONLY
            puts("Colosseum Server (colo-server) " COLOSSEUM_VERSION " - lightweight headless API server (no WebUI, no TUI)\n\n"
                 "HTTP/SSE API Server (default mode):\n"
                 "  colo-server [--host|--bind 127.0.0.1|0.0.0.0|::|IP] [--port 4096]\n"
                 "              [--token|--access-key KEY[,KEY2,...] | --no-auth] [--cors ORIGIN]\n"
                 "              [--agent coding|chat|custom|<agent>] [--no-workspace] [--max-sessions N]\n"
                 "              [--root DIR] [--memory] [--system-prompt TEXT|@FILE] [--replace-prompt]\n"
                 "              [--api openai|anthropic|google] [--base-url URL] [--api-key KEY]\n"
                 "              [--model ID] [--effort off|minimal|low|medium|high|xhigh|max] [--user-agent UA]\n"
                 "              [--context-window auto|TOKENS] [--max-tokens TOKENS]\n"
                 "              [--models-file PATH] [--no-models-db]\n"
                 "              [--model-reasoning auto|off|effort|adaptive|budget|toggle]\n"
                 "              [--model-efforts LIST] [--model-vision|--no-model-vision]\n"
                 "              [--model-explore ID] [--model-work ID] [--model-review ID] [--model-title ID]\n"
                 "              [--wake-every 5m] [--wake-prompt TEXT]\n\n"
                 "Autonomous Daemon, Stdio & Headless CLI:\n"
                 "  colo-server daemon [--agent <agent>] [--wake-every 5m] [--prompt KICKOFF]\n"
                 "                     [--host IP] [--port PORT] [--token KEY] [--no-stdin]\n"
                 "  colo-server stdio  [--root DIR]            (NDJSON stdin/stdout backend engine)\n"
                 "  colo-server --prompt TEXT [--json] [--compact-between] [--verbose]\n"
                 "  colo-server --replay FILE|- [--verbose] [--finish complete|length|error|filter|unknown]\n\n"
                 "Agents, Packs & Updates:\n"
                 "  colo-server agent  [list | coding | chat | custom | <agent>]\n"
                 "  colo-server pack   install <file.lua|file.ini|folder|url> [--workspace]\n"
                 "  colo-server pack   list | colo-server pack remove <name>\n"
                 "  colo-server update [--check]               (update server-only binary from GitHub)\n"
                 "  colo-server [--profile FILE] [--pack-file FILE] [--pack-dir DIR] [--no-default-packs]\n"
                 "              [--packs all|none|core,fs,exec,web,vision,subagents,skills,mcp,<custom>]\n"
                 "              [--enable-pack NAME,...] [--disable-pack NAME,...]\n"
                 "              [--enable CMD,...] [--disable CMD,...] [--print-prompt]\n"
                 "              [--name NAME] [--role ROLE] [--no-memo|--with-memo]\n"
                 "              [--no-status] [--no-say] [--no-ask] [--no-todo] [--no-scratch]\n\n"
                 "Environment:\n"
                 "  COLOSSEUM_SERVER_TOKEN / COLOSSEUM_ACCESS_KEY  Comma-separated access key(s)\n"
                 "  COLOSSEUM_USER_AGENT                           Default HTTP User-Agent for LLM requests\n"
                 "  COLOSSEUM_MODELS_FILE                          Offline models catalog file (JSON or TSV)\n"
                 "  COLOSSEUM_NO_MODELS_DEV=1                      Disable automatic models.dev fetching\n"
                 "  COLOSSEUM_MODELS_DEV_URL                       Override models.dev catalog URL");
#else
            puts("Colosseum Harness (colo) " COLOSSEUM_VERSION "\n\n"
                 "TUI & Chat:\n"
                 "  colo [--agent coding|chat|custom|<agent>] [--system-prompt TEXT|@FILE]\n"
                 "       [--root DIR] [--memory] [--no-motion] [--no-auto-title] [--version]\n"
                 "       [--api openai|anthropic|google] [--base-url URL] [--api-key KEY]\n"
                 "       [--model ID] [--effort off|minimal|low|medium|high|xhigh|max] [--user-agent UA]\n"
                 "       [--context-window auto|TOKENS] [--max-tokens TOKENS]\n"
                 "       [--models-file PATH] [--no-models-db]\n"
                 "       [--model-reasoning auto|off|effort|adaptive|budget|toggle]\n"
                 "       [--model-efforts LIST] [--model-vision|--no-model-vision]\n"
                 "       [--model-explore ID] [--model-work ID] [--model-review ID] [--model-title ID]\n"
                 "  colo chat  [--system-prompt TEXT|@FILE]   (plain LLM chat, zero &-protocol)\n\n"
                 "Server, API & Autonomous Daemon:\n"
                 "  colo serve [--host|--bind 127.0.0.1] [--port 4096] [--open] [--api-only]\n"
                 "             [--token|--access-key SECRET | --no-auth] [--cors ORIGIN] [--web-dir DIR]\n"
                 "             [--no-workspace] [--no-web-mods] [--max-sessions N] [--wake-every 5m] [--wake-prompt TEXT]\n"
                 "  colo web   [--port 4096]                  (shortcut for `colo serve --open`)\n"
                 "  colo daemon [--agent <agent>] [--wake-every 5m] [--prompt KICKOFF]\n"
                 "              [--port PORT] [--host IP] [--token SECRET] [--api-only] [--no-stdin]\n"
                 "  colo stdio [--root DIR]                   (NDJSON stdin/stdout backend engine)\n"
                 "  colo --prompt TEXT [--json] [--compact-between] [--verbose]\n"
                 "  colo --replay FILE|- [--verbose] [--finish complete|length|error|filter|unknown]\n\n"
                 "Agents, Packs & Updates:\n"
                 "  colo agent [list | coding | chat | custom | <agent>]\n"
                 "  colo pack  install <file.lua|file.ini|folder|url> [--workspace]\n"
                 "  colo pack  list | colo pack remove <name>\n"
                 "  colo mod   [list | path | info <id> | create <id> [name] | install <folder> |\n"
                 "              enable|disable|toggle <id> | remove <id>]\n"
                 "  colo update [--check]                     (check or install latest GitHub release)\n"
                 "  colo [--profile FILE] [--pack-file FILE] [--pack-dir DIR] [--no-default-packs]\n"
                 "       [--packs all|none|core,fs,exec,web,vision,subagents,skills,mcp,<custom>]\n"
                 "       [--enable-pack NAME,...] [--disable-pack NAME,...]\n"
                 "       [--enable CMD,...] [--disable CMD,...] [--print-prompt]\n"
                 "       [--name NAME] [--role ROLE] [--system-prompt TEXT|@FILE] [--replace-prompt]\n"
                 "       [--no-memo|--with-memo] [--no-status] [--no-say] [--no-ask]\n"
                 "       [--no-todo] [--no-scratch]\n\n"
                 "Inside the TUI: /agent, /cd, /connect, /providers, /model, /packs, /mcp,\n"
                 "/todo, /theme, /effort, /compact, /undo, /help, Ctrl+Q quits.");
#endif
            return 0;
        default:
            return 2;
        }
    }
#ifdef COLOSSEUM_SERVER_ONLY
    if (!file && !print_prompt && !prompts->len && !daemon_mode && !stdio_mode) {
        serve_mode = true;
        api_only = true;
    }
#endif
    if (optind != argc ||
        (!file && !print_prompt && !prompts->len && !serve_mode && !daemon_mode && !stdio_mode &&
         (finish != COMPLETE || verbose))) {
        fputs("See --help for usage\n", stderr);
        return 2;
    }

    tools_cleanup_stale_temp();
    undo_cleanup_stale();
    ColoConfig *cfg = config_load();
    if (cli_gladius) {
        ProviderConfig *gp = config_find_provider(cfg, "gladius");
        const char *gurl = cli_url ? cli_url : (gp && gp->base_url ? gp->base_url : "");
        const char *gkey = cli_key ? cli_key : (gp && gp->api_key ? gp->api_key : "");
        const char *gmod =
            cli_model ? cli_model : (gp && gp->model && *gp->model ? gp->model : "frontier");
        const char *gbin =
            cli_gladius_bin ? cli_gladius_bin : (gp && gp->gladius_bin ? gp->gladius_bin : "");
        const char *gacc = cli_gladius_account
                               ? cli_gladius_account
                               : (gp && gp->gladius_account ? gp->gladius_account : "");
        bool auto_start = (!gurl || !*gurl);
        config_upsert_gladius(cfg, "gladius", "Gladius (Arena.ai)", gurl, gkey, gmod, gbin, gacc,
                              auto_start);
        config_select_provider(cfg, "gladius");
    } else {
        if (cli_url) {
            config_set_base_url(cfg, cli_url);
        }
        if (cli_api) {
            if (g_ascii_strcasecmp(cli_api, "openai") != 0 &&
                g_ascii_strcasecmp(cli_api, "anthropic") != 0 &&
                g_ascii_strcasecmp(cli_api, "google") != 0 &&
                g_ascii_strcasecmp(cli_api, "gemini") != 0) {
                fputs("Unknown --api. Expected: openai, anthropic, or google.\n", stderr);
                config_free(cfg);
                return 2;
            }
            if (!*cfg->base_url) {
                if (g_ascii_strcasecmp(cli_api, "anthropic") == 0) {
                    config_set_base_url(cfg, "https://api.anthropic.com/v1");
                } else if (g_ascii_strcasecmp(cli_api, "google") == 0 ||
                           g_ascii_strcasecmp(cli_api, "gemini") == 0) {
                    config_set_base_url(cfg, "https://generativelanguage.googleapis.com/v1beta");
                }
            }
            config_set_provider_kind(cfg, cli_api);
        }
        if (cli_key) {
            config_set_api_key(cfg, cli_key);
        }
        if (cli_model) {
            config_set_model(cfg, cli_model);
        }
        if (cli_gladius_bin) {
            config_set_gladius_bin(cfg, cli_gladius_bin);
        }
        if (cli_gladius_account) {
            config_set_gladius_account(cfg, cli_gladius_account);
        }
    }
    if (cli_model_explore) {
        g_autofree char *merr = NULL;
        if (!config_set_slot_model(cfg, MODEL_SLOT_EXPLORE, cli_model_explore, &merr)) {
            fprintf(stderr, "colo: --model-explore: %s\n", merr ? merr : "invalid model");
            config_free(cfg);
            return 2;
        }
    }
    if (cli_model_work) {
        g_autofree char *merr = NULL;
        if (!config_set_slot_model(cfg, MODEL_SLOT_WORK, cli_model_work, &merr)) {
            fprintf(stderr, "colo: --model-work: %s\n", merr ? merr : "invalid model");
            config_free(cfg);
            return 2;
        }
    }
    if (cli_model_review) {
        g_autofree char *merr = NULL;
        if (!config_set_slot_model(cfg, MODEL_SLOT_REVIEW, cli_model_review, &merr)) {
            fprintf(stderr, "colo: --model-review: %s\n", merr ? merr : "invalid model");
            config_free(cfg);
            return 2;
        }
    }
    if (cli_model_title) {
        g_autofree char *merr = NULL;
        if (!config_set_slot_model(cfg, MODEL_SLOT_TITLE, cli_model_title, &merr)) {
            fprintf(stderr, "colo: --model-title: %s\n", merr ? merr : "invalid model");
            config_free(cfg);
            return 2;
        }
    }
    if (cli_effort && !config_set_effort(cfg, cli_effort)) {
        fputs("Unknown effort. Expected: off, minimal, low, medium, high, xhigh, or max.\n", stderr);
        config_free(cfg);
        return 2;
    }
    if (cli_user_agent) {
        config_set_user_agent(cfg, cli_user_agent);
        if (config_active_provider(cfg)) {
            config_set_provider_user_agent(cfg, NULL, cli_user_agent);
        }
    }
    if (cli_context_window) {
        if (g_ascii_strcasecmp(cli_context_window, "auto") == 0 ||
            g_str_equal(cli_context_window, "0")) {
            config_set_context_window(cfg, 0);
        } else {
            int cw = atoi(cli_context_window);
            if (cw < 4096 || cw > 20000000) {
                fputs("Invalid --context-window. Expected 'auto' or 4096..20000000.\n", stderr);
                config_free(cfg);
                return 2;
            }
            config_set_context_window(cfg, cw);
        }
    }
    if (cli_max_tokens) {
        if (g_ascii_strcasecmp(cli_max_tokens, "auto") == 0 || g_str_equal(cli_max_tokens, "0")) {
            config_set_max_tokens(cfg, 0, false);
        } else {
            int mt = atoi(cli_max_tokens);
            if (mt < 256 || mt > 262144) {
                fputs("Invalid --max-tokens. Expected 'auto' or 256..262144.\n", stderr);
                config_free(cfg);
                return 2;
            }
            config_set_max_tokens(cfg, mt, true);
        }
    }
    if (cli_models_file) {
        config_set_models_file(cfg, cli_models_file);
    }
    if (cli_no_models_db) {
        config_set_no_models_db(cfg, true);
    }
    if (cli_model_reasoning || cli_model_efforts || cli_model_vision >= 0 ||
        (cli_context_window && cfg->context_window_manual) ||
        (cli_max_tokens && cfg->max_tokens_manual)) {
        uint16_t tf = 0, tm = 0;
        g_autofree char *ferr = NULL;
        if (!models_db_parse_override_flags(cli_model_reasoning, cli_model_efforts,
                                            cli_model_vision, &tf, &tm, &ferr)) {
            fprintf(stderr, "colo: %s\n", ferr ? ferr : "invalid model override flag");
            config_free(cfg);
            return 2;
        }
        const char *ov_id = (cfg->model && *cfg->model) ? cfg->model : "*";
        config_upsert_model_override(cfg, ov_id, cfg->context_window_manual ? cfg->context_window : 0,
                                     cfg->max_tokens_manual ? cfg->max_tokens : 0,
                                     cli_model_reasoning, cli_model_efforts, cli_model_vision);
    }
    if (!print_prompt && !file) {
        g_autofree char *merr = NULL;
        if (!config_apply_models_db(cfg, &merr)) {
            fprintf(stderr, "colo: %s\n", merr ? merr : "failed to load models catalog");
            config_free(cfg);
            return 2;
        }
        models_db_refresh_async(cfg->model);
    }
    if (memo_opt == MEMO_REQUIRED) {
        cfg->memo_protocol = true;
    } else if (memo_opt == MEMO_OFF) {
        cfg->memo_protocol = false;
    }
    if (auto_title_opt == 0) {
        cfg->auto_title = false;
    } else if (auto_title_opt == 1) {
        cfg->auto_title = true;
    }

    char perr[256] = {0};
    ProtocolProfile *prof = build_profile_from_cli(
        cfg, print_prompt, no_workspace_opt ? NULL : root, load_default_packs, pack_dirs,
        pack_files, profile_path, cli_agent, agent_name, agent_role, cli_system_prompt,
        replace_prompt_opt, packs_csv, enable_packs_csv, disable_packs_csv, enable_csv, disable_csv,
        memo_opt, status_opt, say_opt, ask_opt, todo_opt, scratch_opt, perr,
        sizeof perr);
    if (!prof) {
        fprintf(stderr, "colo: profile error: %s\n", perr);
        config_free(cfg);
        return 2;
    }
    if (no_workspace_opt) {
        prof->no_workspace = true;
    }

    if (print_prompt) {
        g_autofree char *prompt = prompt_build(prof);
        fputs(prompt, stdout);
        profile_free(prof);
        config_free(cfg);
        return 0;
    }

    Session s;
    if (!session_open(&s, root, db)) {
        fprintf(stderr, "Colosseum: %s\n", s.error);
        session_close(&s);
        profile_free(prof);
        config_free(cfg);
        return 1;
    }
    if (!prof->no_workspace && s.path && *s.path) {
        tools_cleanup_stale_workspace_tmp(s.path);
    }
#ifndef COLOSSEUM_SERVER_ONLY
    theme_reload(prof->no_workspace ? NULL : s.path);
#endif
    mcp_reload(prof->no_workspace ? NULL : s.path);

    int code = 0;
    if (file) {
        code = replay(&s, file, finish, verbose);
        profile_free(prof);
    } else if (daemon_mode) {
        ColoServerConfig sopts = {
            .host = srv_host,
            .port = srv_port,
            .api_only = api_only,
            .open_browser = open_browser,
            .auth_token = srv_token,
            .cors_origin = srv_cors,
            .web_dir = srv_web_dir,
            .wake_interval_sec = wake_interval_sec,
            .wake_prompt = wake_prompt,
            .enable_scheduler = true,
            .no_workspace = no_workspace_opt || prof->no_workspace,
#ifndef COLOSSEUM_SERVER_ONLY
            .no_web_mods = no_web_mods_opt,
#endif
            .max_concurrent_sessions = srv_max_sessions,
        };
        code = run_daemon(&s, cfg, prof, prompts, wake_interval_sec, wake_prompt, daemon_no_stdin,
                          verbose, daemon_with_http, &sopts);
        if (daemon_with_http) {
            profile_free(prof);
        }
    } else if (serve_mode) {
        ColoServerConfig sopts = {
            .host = srv_host,
            .port = srv_port,
            .api_only = api_only,
            .open_browser = open_browser,
            .auth_token = srv_token,
            .cors_origin = srv_cors,
            .web_dir = srv_web_dir,
            .wake_interval_sec = wake_interval_sec,
            .wake_prompt = wake_prompt,
            .enable_scheduler = true,
            .no_workspace = no_workspace_opt || prof->no_workspace,
#ifndef COLOSSEUM_SERVER_ONLY
            .no_web_mods = no_web_mods_opt,
#endif
            .max_concurrent_sessions = srv_max_sessions,
        };
#ifndef COLOSSEUM_SERVER_ONLY
        // `colo web` / `serve --open` is a single-instance launcher: if a Colosseum server
        // already answers on this host:port, just open it instead of racing for the bind.
        if (open_browser && !api_only) {
            g_autofree char *pv = NULL;
            g_autofree char *pu = NULL;
            if (colo_server_probe_http(srv_host, srv_port, &pv, &pu)) {
                fprintf(stderr, "Colosseum %s is already running at %s; opening it.\n",
                        pv ? pv : "", pu ? pu : "");
                colo_open_browser(pu);
                profile_free(prof);
                config_free(cfg);
                session_close(&s);
                mcp_shutdown_all();
                return 0;
            }
        }
#endif
        char serr[256] = {0};
        ColoServer *srv = colo_server_new(&s, cfg, prof, &sopts, serr, sizeof serr);
        if (!srv) {
#ifndef COLOSSEUM_SERVER_ONLY
            g_autofree char *pv = NULL;
            g_autofree char *pu = NULL;
            bool already = false;
            if (open_browser && !api_only) {
                for (int attempt = 0; attempt < 12 && !already; attempt++) {
                    if (colo_server_probe_http(srv_host, srv_port, &pv, &pu)) {
                        already = true;
                        break;
                    }
                    g_usleep(100000);
                }
            }
            if (already) {
                fprintf(stderr, "Colosseum %s is already running at %s; opening it.\n",
                        pv ? pv : "", pu ? pu : "");
                colo_open_browser(pu);
                profile_free(prof);
                code = 0;
            } else {
                fprintf(stderr, "colo serve: %s\n", serr);
                profile_free(prof);
                code = 1;
            }
#else
            fprintf(stderr, "colo serve: %s\n", serr);
            profile_free(prof);
            code = 1;
#endif
        } else {
            code = colo_server_run(srv);
            colo_server_free(srv);
            profile_free(prof);
        }
    } else if (stdio_mode) {
        code = run_stdio_backend(&s, cfg, prof);
    } else if (prompts->len > 0) {
        code = run_headless(&s, cfg, prof, prompts, compact_between, verbose, json_out);
    } else {
#ifdef COLOSSEUM_SERVER_ONLY
        fputs("colo-server: TUI is not included in the server-only build.\n", stderr);
        profile_free(prof);
        code = 2;
#else
        code = run_tui(&s, cfg, prof, motion);
#endif
    }
    session_close(&s);
    mcp_shutdown_all();
    gladius_shutdown();
    config_free(cfg);

    g_autofree char *upd_stage = NULL;
    bool upd_strip_open = false;
    bool upd_is_tui = false;
    if (updater_take_pending_restart(&upd_stage, &upd_strip_open, &upd_is_tui)) {
        g_autofree char *rerr = NULL;
        if (!updater_execute_restart(upd_stage, upd_strip_open, upd_is_tui, &rerr)) {
            fprintf(stderr, "colo: update restart failed: %s\n", rerr ? rerr : "unknown error");
            return 1;
        }
        return 0;
    }
    return code;
}
