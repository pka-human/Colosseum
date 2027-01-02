#include "server.h"
#include "gladius.h"
#include "lua_pack.h"
#include "mcp.h"
#include "snapshot.h"
#include "updater.h"
#include "workspace.h"
#ifndef COLOSSEUM_SERVER_ONLY
#include "themes.h"
#include "web_assets.h"
#include "web_mods.h"
#endif
#include <curl/curl.h>
#include <errno.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#ifndef COLOSSEUM_SERVER_ONLY
#include <shellapi.h>
#endif
typedef SOCKET srv_sock_t;
#define SRV_INVALID_SOCK INVALID_SOCKET
#define srv_sock_close(s) closesocket(s)
#define srv_sock_shutdown(s) shutdown((s), SD_BOTH)
#define srv_sock_poll(p, n, t) WSAPoll((p), (n), (t))
#define SRV_POLLIN POLLRDNORM
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
typedef int srv_sock_t;
#define SRV_INVALID_SOCK (-1)
#define srv_sock_close(s) close(s)
#define srv_sock_shutdown(s) shutdown((s), SHUT_RDWR)
#define srv_sock_poll(p, n, t) poll((p), (n), (t))
#define SRV_POLLIN POLLIN
#endif

#ifndef COLOSSEUM_VERSION
#define COLOSSEUM_VERSION "2.1.0"
#endif

#define MAX_HTTP_HEADER (64 * 1024)
#define MAX_HTTP_BODY (4 * 1024 * 1024)

typedef struct {
    GMutex lock;
    GCond cond;
    GPtrArray *queue; // char* SSE frames
    bool closed;
    int session_filter; // 0 = all sessions
} SseClient;

typedef struct {
    char *id;
    char *command;
    char *pack;
    char *argument;
    char *body;
    GMutex lock;
    GCond cond;
    bool resolved;
    bool ok;
    char *output;
} PendingExtCall;

typedef struct ColoServer ColoServer;

typedef struct {
    ColoServer *srv;
    Agent *agent;
    char *session_key;
} SrvExtHookCtx;

struct ColoServer {
    Session *session;
    ColoConfig *cfg;
    ProtocolProfile *prof;
    Agent *agent;
    char *host;
    int port;
    bool api_only;
#ifndef COLOSSEUM_SERVER_ONLY
    bool open_browser;
#endif
    char *auth_token;
    char *cors_origin;
#ifndef COLOSSEUM_SERVER_ONLY
    char *web_dir;
    bool no_web_mods;
#endif
    srv_sock_t listen_fd;
    volatile gint stop_flag;
    gint64 started_us;

    GMutex lock;
    GCond busy_cond;
    bool busy;
    GThread *turn_thread;
    GThread *accept_thread;
    GThreadPool *http_pool;
#ifndef COLOSSEUM_SERVER_ONLY
    int active_theme;
#endif
    int step_seq;
    char *last_turn_error;
    char *live_status;
    char *stream_say;
    char *stream_reasoning;
    gint64 last_say_emit_us;
    gint64 last_reasoning_emit_us;
    int pending_ask_id;
    char *pending_ask_question;
    char *pending_ask_body;

    GPtrArray *sse_clients; // SseClient*
    GPtrArray *ephemeral_agents; // active ephemeral Agent* (run / AI builders) for shutdown cancel
    GHashTable *ext_calls;  // call_id -> PendingExtCall*
    int ext_seq;
    int last_swarm_seq;
    char *boot_id;

    UpdateStatus update;
    bool update_busy;
    GThread *update_thread;

    // Autonomous scheduler (timers + Lua watchers + periodic wakeups)
    int wake_interval_sec;
    char *wake_prompt;
    bool enable_scheduler;
    GThread *scheduler_thread;
    gint64 last_wake_us;
    GHashTable *watcher_last_us; // pack_name -> gint64*

    // Custom-agent runtime & concurrent multi-session pool
    bool no_workspace;
    int max_concurrent_sessions;
    GMutex pool_lock;
    GHashTable *session_pool; // char* key -> PooledSession*
    SrvExtHookCtx ext_hook_ctx;
};

typedef struct {
    char *key;
    Session session;
    ColoConfig *cfg;
    ProtocolProfile *prof;
    Agent *agent;
    GMutex lock;
    GCond done_cond;
    bool busy;
    GThread *turn_thread;
    gint64 last_active_us;
    volatile gint refcount;
    SrvExtHookCtx ext_hook_ctx;
    char *last_error;
    char *last_say;
    char *last_tool_output;
    AgentOutcome last_outcome;
    int pending_ask_id;
    char *pending_ask_question;
    char *pending_ask_body;
} PooledSession;

static ColoConfig *clone_server_config_locked(const ColoConfig *src);
static void http_pool_worker(gpointer data, gpointer user_data);

static void server_free_ext_hook_ctx(SrvExtHookCtx *ctx) {
    if (ctx) {
        g_clear_pointer(&ctx->session_key, g_free);
    }
}

static bool server_no_workspace_locked(const ColoServer *srv) {
    return srv->no_workspace || (srv->prof && srv->prof->no_workspace);
}

static guint server_pool_count(ColoServer *srv) {
    g_mutex_lock(&srv->pool_lock);
    guint n = srv->session_pool ? g_hash_table_size(srv->session_pool) : 0;
    g_mutex_unlock(&srv->pool_lock);
    return n;
}

typedef struct {
    ColoServer *srv;
    srv_sock_t fd;
} ConnTask;

typedef struct {
    char method[16];
    char *raw_path;
    char *path;
    char *query;
    GHashTable *headers; // lower-case key -> value
    char *body;
    size_t body_len;
} HttpReq;

static void ensure_sockets_init(void) {
#ifdef _WIN32
    static gsize once = 0;
    if (g_once_init_enter(&once)) {
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
        g_once_init_leave(&once, 1);
    }
#else
    static gsize once = 0;
    if (g_once_init_enter(&once)) {
        signal(SIGPIPE, SIG_IGN);
        g_once_init_leave(&once, 1);
    }
#endif
}

static bool sock_send_all(srv_sock_t fd, const void *buf, size_t len) {
    const char *p = (const char *)buf;
    size_t sent = 0;
    while (sent < len) {
#ifdef _WIN32
        int chunk = (int)MIN(len - sent, (size_t)65536);
        int n = send(fd, p + sent, chunk, 0);
#else
        ssize_t n = send(fd, p + sent, len - sent, 0);
        if (n < 0 && errno == EINTR) {
            continue;
        }
#endif
        if (n <= 0) {
            return false;
        }
        sent += (size_t)n;
    }
    return true;
}

static void sse_client_free(SseClient *c) {
    if (!c) {
        return;
    }
    g_mutex_clear(&c->lock);
    g_cond_clear(&c->cond);
    g_clear_pointer(&c->queue, g_ptr_array_unref);
    g_free(c);
}

static void pending_ext_free(gpointer data) {
    PendingExtCall *c = data;
    if (!c) {
        return;
    }
    g_free(c->id);
    g_free(c->command);
    g_free(c->pack);
    g_free(c->argument);
    g_free(c->body);
    g_free(c->output);
    g_mutex_clear(&c->lock);
    g_cond_clear(&c->cond);
    g_free(c);
}

static char *json_build_to_string(JsonBuilder *b) {
    g_autoptr(JsonGenerator) gen = json_generator_new();
    g_autoptr(JsonNode) root = json_builder_get_root(b);
    json_generator_set_root(gen, root);
    return json_generator_to_data(gen, NULL);
}

static void broadcast_sse_locked(ColoServer *srv, int sid, const char *event_name,
                                 const char *json_data) {
    if (!srv || !srv->sse_clients || !srv->sse_clients->len) {
        return;
    }
    bool is_stream =
        event_name && (g_str_equal(event_name, "reasoning") || g_str_equal(event_name, "say"));
    g_autofree char *frame =
        g_strdup_printf("event: %s\ndata: %s\n\n", event_name, json_data ? json_data : "{}");
    for (guint i = 0; i < srv->sse_clients->len; i++) {
        SseClient *c = srv->sse_clients->pdata[i];
        if (c->session_filter > 0 && sid > 0 && c->session_filter != sid) {
            continue;
        }
        g_mutex_lock(&c->lock);
        if (!c->closed) {
            if (is_stream) {
                // Drop/coalesce redundant streaming frames under backpressure, never lifecycle events.
                if (c->queue->len < 128) {
                    g_ptr_array_add(c->queue, g_strdup(frame));
                    g_cond_signal(&c->cond);
                }
            } else {
                // Critical lifecycle event (done, step_done, status, tools, subagents, etc.):
                // evict oldest queued frames if full so delivery is guaranteed!
                while (c->queue->len >= 512) {
                    g_ptr_array_remove_index(c->queue, 0);
                }
                g_ptr_array_add(c->queue, g_strdup(frame));
                g_cond_signal(&c->cond);
            }
        }
        g_mutex_unlock(&c->lock);
    }
}

static void broadcast_sse(ColoServer *srv, int sid, const char *event_name, const char *json_data) {
    g_mutex_lock(&srv->lock);
    broadcast_sse_locked(srv, sid, event_name, json_data);
    g_mutex_unlock(&srv->lock);
}

static void json_add_stats_obj(JsonBuilder *b, const AgentStats *st) {
    int hit_pct = st->total_prompt_tokens > 0
                      ? (int)((st->total_cached_tokens * 100) / st->total_prompt_tokens)
                      : 0;
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "epoch");
    json_builder_add_int_value(b, st->epoch);
    json_builder_set_member_name(b, "compactions");
    json_builder_add_int_value(b, st->compactions);
    json_builder_set_member_name(b, "steps");
    json_builder_add_int_value(b, st->steps);
    json_builder_set_member_name(b, "last_prompt_tokens");
    json_builder_add_int_value(b, st->last_prompt_tokens);
    json_builder_set_member_name(b, "last_cached_tokens");
    json_builder_add_int_value(b, st->last_cached_tokens);
    json_builder_set_member_name(b, "last_completion_tokens");
    json_builder_add_int_value(b, st->last_completion_tokens);
    json_builder_set_member_name(b, "last_reasoning_tokens");
    json_builder_add_int_value(b, st->last_reasoning_tokens);
    json_builder_set_member_name(b, "total_prompt_tokens");
    json_builder_add_int_value(b, st->total_prompt_tokens);
    json_builder_set_member_name(b, "total_completion_tokens");
    json_builder_add_int_value(b, st->total_completion_tokens);
    json_builder_set_member_name(b, "total_cached_tokens");
    json_builder_add_int_value(b, st->total_cached_tokens);
    json_builder_set_member_name(b, "total_reasoning_tokens");
    json_builder_add_int_value(b, st->total_reasoning_tokens);
    json_builder_set_member_name(b, "cache_hit_pct");
    json_builder_add_int_value(b, hit_pct);
    json_builder_end_object(b);
}

#ifndef COLOSSEUM_SERVER_ONLY
static void json_add_theme_obj(JsonBuilder *b, int idx) {
    Theme tcopy = {0};
    g_autofree char *name_copy = NULL;
    g_autofree char *id_copy = NULL;
    g_autofree char *src = NULL;
    if (!theme_copy_by_index(idx, &tcopy, &name_copy, &id_copy, &src)) {
        json_builder_begin_object(b);
        json_builder_end_object(b);
        return;
    }
    bool is_custom = theme_is_custom(idx);
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "index");
    json_builder_add_int_value(b, idx);
    json_builder_set_member_name(b, "id");
    json_builder_add_string_value(b, id_copy ? id_copy : "");
    json_builder_set_member_name(b, "name");
    json_builder_add_string_value(b, name_copy ? name_copy : "");
    json_builder_set_member_name(b, "is_light");
    json_builder_add_boolean_value(b, tcopy.is_light);
    json_builder_set_member_name(b, "custom");
    json_builder_add_boolean_value(b, is_custom);
    if (src && *src) {
        json_builder_set_member_name(b, "source_path");
        json_builder_add_string_value(b, src);
    }
    json_builder_set_member_name(b, "colors");
    json_builder_begin_object(b);
    for (int i = 0; i < COLOR_COUNT; i++) {
        char hex[16];
        snprintf(hex, sizeof hex, "#%06x", tcopy.rgb[i] & 0xffffff);
        json_builder_set_member_name(b, theme_color_key((Color)i));
        json_builder_add_string_value(b, hex);
    }
    json_builder_end_object(b);
    json_builder_end_object(b);
}

static void json_add_web_mod_obj(JsonBuilder *b, const WebMod *wm) {
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "id");
    json_builder_add_string_value(b, wm->id ? wm->id : "");
    json_builder_set_member_name(b, "name");
    json_builder_add_string_value(b, wm->name ? wm->name : "");
    json_builder_set_member_name(b, "version");
    json_builder_add_string_value(b, wm->version ? wm->version : "1.0.0");
    json_builder_set_member_name(b, "description");
    json_builder_add_string_value(b, wm->description ? wm->description : "");
    json_builder_set_member_name(b, "author");
    json_builder_add_string_value(b, wm->author ? wm->author : "");
    json_builder_set_member_name(b, "enabled");
    json_builder_add_boolean_value(b, wm->enabled);
    json_builder_set_member_name(b, "order");
    json_builder_add_int_value(b, wm->order);
    json_builder_set_member_name(b, "dir_path");
    json_builder_add_string_value(b, wm->dir_path ? wm->dir_path : "");
    json_builder_set_member_name(b, "manifest_path");
    json_builder_add_string_value(b, wm->manifest_path ? wm->manifest_path : "");
    json_builder_set_member_name(b, "error");
    json_builder_add_string_value(b, wm->error ? wm->error : "");
    json_builder_set_member_name(b, "styles");
    json_builder_begin_array(b);
    for (guint j = 0; wm->styles && j < wm->styles->len; j++) {
        json_builder_add_string_value(b, wm->styles->pdata[j]);
    }
    json_builder_end_array(b);
    json_builder_set_member_name(b, "scripts");
    json_builder_begin_array(b);
    for (guint j = 0; wm->scripts && j < wm->scripts->len; j++) {
        json_builder_add_string_value(b, wm->scripts->pdata[j]);
    }
    json_builder_end_array(b);
    json_builder_end_object(b);
}

static void json_add_web_mods_array(JsonBuilder *b, GPtrArray *list) {
    json_builder_begin_array(b);
    for (guint i = 0; list && i < list->len; i++) {
        json_add_web_mod_obj(b, list->pdata[i]);
    }
    json_builder_end_array(b);
}
#endif

static void json_add_mcp_servers_array(JsonBuilder *b) {
    g_autoptr(GPtrArray) list = mcp_snapshot_servers();
    json_builder_begin_array(b);
    for (guint i = 0; list && i < list->len; i++) {
        const McpServerInfo *s = list->pdata[i];
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "name");
        json_builder_add_string_value(b, s->name ? s->name : "");
        json_builder_set_member_name(b, "description");
        json_builder_add_string_value(b, s->description ? s->description : "");
        json_builder_set_member_name(b, "transport");
        json_builder_add_string_value(b, s->transport == MCP_TRANSPORT_HTTP ? "http" : "stdio");
        json_builder_set_member_name(b, "command");
        json_builder_add_string_value(b, s->command ? s->command : "");
        json_builder_set_member_name(b, "args");
        json_builder_begin_array(b);
        for (guint j = 0; s->args && j < s->args->len; j++) {
            json_builder_add_string_value(b, s->args->pdata[j]);
        }
        json_builder_end_array(b);
        json_builder_set_member_name(b, "env");
        json_builder_begin_object(b);
        if (s->env) {
            GHashTableIter it;
            gpointer k, v;
            g_hash_table_iter_init(&it, s->env);
            while (g_hash_table_iter_next(&it, &k, &v)) {
                json_builder_set_member_name(b, k);
                json_builder_add_string_value(b, v);
            }
        }
        json_builder_end_object(b);
        json_builder_set_member_name(b, "url");
        json_builder_add_string_value(b, s->url ? s->url : "");
        json_builder_set_member_name(b, "headers");
        json_builder_begin_object(b);
        if (s->headers) {
            GHashTableIter it;
            gpointer k, v;
            g_hash_table_iter_init(&it, s->headers);
            while (g_hash_table_iter_next(&it, &k, &v)) {
                json_builder_set_member_name(b, k);
                json_builder_add_string_value(b, v);
            }
        }
        json_builder_end_object(b);
        json_builder_set_member_name(b, "enabled");
        json_builder_add_boolean_value(b, s->enabled);
        json_builder_set_member_name(b, "scope");
        json_builder_add_string_value(b, s->from_workspace ? "workspace" : "global");
        json_builder_set_member_name(b, "source_path");
        json_builder_add_string_value(b, s->source_path ? s->source_path : "");
        json_builder_set_member_name(b, "connected");
        json_builder_add_boolean_value(b, s->connected);
        json_builder_set_member_name(b, "tool_count");
        json_builder_add_int_value(b, s->tool_count);
        if (s->last_error && *s->last_error) {
            json_builder_set_member_name(b, "last_error");
            json_builder_add_string_value(b, s->last_error);
        }
        json_builder_end_object(b);
    }
    json_builder_end_array(b);
}

static char *srv_url_decode(const char *s, size_t len) {
    GString *out = g_string_sized_new(len);
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '%' && i + 2 < len && g_ascii_isxdigit(s[i + 1]) &&
            g_ascii_isxdigit(s[i + 2])) {
            int hi = g_ascii_xdigit_value(s[i + 1]);
            int lo = g_ascii_xdigit_value(s[i + 2]);
            g_string_append_c(out, (char)((hi << 4) | lo));
            i += 2;
        } else if (s[i] == '+') {
            g_string_append_c(out, ' ');
        } else {
            g_string_append_c(out, s[i]);
        }
    }
    return g_string_free(out, false);
}

static char *srv_url_decode_path(const char *s, size_t len) {
    g_autofree char *seg = g_strndup(s ? s : "", len);
    char *dec = g_uri_unescape_string(seg, NULL);
    if (!dec || !*dec) {
        g_free(dec);
        return NULL;
    }
    if (strchr(dec, '/') || strchr(dec, '\\') || g_str_equal(dec, ".") ||
        g_str_equal(dec, "..") || strstr(dec, "..")) {
        g_free(dec);
        return NULL;
    }
    return dec;
}

static char *srv_query_param(const char *query, const char *key) {
    if (!query || !*query || !key || !*key) {
        return NULL;
    }
    size_t klen = strlen(key);
    const char *p = query;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t seg = amp ? (size_t)(amp - p) : strlen(p);
        if (seg > klen && strncmp(p, key, klen) == 0 && p[klen] == '=') {
            return srv_url_decode(p + klen + 1, seg - klen - 1);
        }
        if (!amp) {
            break;
        }
        p = amp + 1;
    }
    return NULL;
}

static int cmp_str_ci_srv(gconstpointer a, gconstpointer b) {
    return g_ascii_strcasecmp(*(const char *const *)a, *(const char *const *)b);
}

static void json_add_pack_skills_and_cmds(JsonBuilder *b, const ProtocolProfile *prof,
                                          const PackInfo *pk) {
    json_builder_set_member_name(b, "skills");
    json_builder_begin_array(b);
    if (pk->builtin) {
        static const struct {
            const char *pack;
            const char *skill;
            const char *summary;
        } builtin_pack_skills[] = {
            {"subagents", "design-review",
             "3-layer Colosseum design rubric and verdict format for role=review subagents."},
            {"skills", "colosseum-authoring",
             "Reference for creating/updating skills, packs, agents, and MCP servers."},
            {"exec", "lua-runtime",
             "LuaJIT &lua runtime and colo.* API reference (regex, glob, http_batch, SQLite)."},
            {"browser", "browser",
             "Headless Edge/Chrome/Chromium CDP commands, flags, JS console, and shot+&look."},
        };
        for (size_t i = 0; i < G_N_ELEMENTS(builtin_pack_skills); i++) {
            if (g_ascii_strcasecmp(pk->name, builtin_pack_skills[i].pack) == 0) {
                json_builder_begin_object(b);
                json_builder_set_member_name(b, "name");
                json_builder_add_string_value(b, builtin_pack_skills[i].skill);
                json_builder_set_member_name(b, "summary");
                json_builder_add_string_value(b, builtin_pack_skills[i].summary);
                json_builder_end_object(b);
            }
        }
    }
    for (guint j = 0; prof->addon_skills && j < prof->addon_skills->len; j++) {
        const AddonSkill *sk = prof->addon_skills->pdata[j];
        if (sk->pack_name && g_ascii_strcasecmp(sk->pack_name, pk->name) == 0) {
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "name");
            json_builder_add_string_value(b, sk->name);
            json_builder_set_member_name(b, "summary");
            json_builder_add_string_value(b, sk->summary ? sk->summary : "");
            json_builder_end_object(b);
        }
    }
    json_builder_end_array(b);
    json_builder_set_member_name(b, "commands");
    json_builder_begin_array(b);
    for (guint j = 0; prof->commands && j < prof->commands->len; j++) {
        const CommandSpec *c = prof->commands->pdata[j];
        bool match = pk->builtin
                         ? (!c->custom && (c->pack & pk->builtin_bit) != 0)
                         : (c->custom && c->pack_name &&
                            g_ascii_strcasecmp(c->pack_name, pk->name) == 0);
        if (!match) {
            continue;
        }
        bool subagent_only = (!c->custom && g_str_equal(c->name, "report"));
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "name");
        json_builder_add_string_value(b, c->name);
        json_builder_set_member_name(b, "signature");
        json_builder_add_string_value(b, c->signature ? c->signature : "");
        json_builder_set_member_name(b, "description");
        json_builder_add_string_value(b, c->description ? c->description : "");
        json_builder_set_member_name(b, "enabled");
        json_builder_add_boolean_value(b, subagent_only ? pk->enabled : c->enabled);
        json_builder_set_member_name(b, "subagent_only");
        json_builder_add_boolean_value(b, subagent_only);
        json_builder_set_member_name(b, "takes_header");
        json_builder_add_boolean_value(b, c->takes_header);
        json_builder_set_member_name(b, "takes_body");
        json_builder_add_boolean_value(b, c->takes_body);
        json_builder_set_member_name(b, "custom");
        json_builder_add_boolean_value(b, c->custom);
        json_builder_set_member_name(b, "handler");
        json_builder_add_string_value(b, profile_handler_name(c->handler_kind));
        json_builder_set_member_name(b, "target");
        json_builder_add_string_value(b, c->handler_target ? c->handler_target : "");
        json_builder_set_member_name(b, "timeout");
        json_builder_add_int_value(b, c->timeout_sec >= 0 ? c->timeout_sec : 30);
        json_builder_set_member_name(b, "turn_role");
        json_builder_add_string_value(b, profile_turn_role_name(c->turn_role));
        json_builder_set_member_name(b, "ends_turn");
        json_builder_add_boolean_value(b, c->ends_turn_on_ok);
        json_builder_set_member_name(b, "singleton");
        json_builder_add_boolean_value(b, c->singleton);
        json_builder_set_member_name(b, "raw_body");
        json_builder_add_boolean_value(b, c->raw_body);
        json_builder_end_object(b);
    }
    json_builder_end_array(b);
}

static void json_add_packs_array(JsonBuilder *b, const ProtocolProfile *prof) {
    json_builder_begin_array(b);
    for (guint i = 0; prof && prof->packs && i < prof->packs->len; i++) {
        const PackInfo *pk = prof->packs->pdata[i];
        if (!pk->builtin && pk->is_agent) {
            continue;
        }
        int forced = profile_pack_forced_state(prof, pk->name);
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "name");
        json_builder_add_string_value(b, pk->name);
        json_builder_set_member_name(b, "description");
        json_builder_add_string_value(b, pk->description ? pk->description : "");
        json_builder_set_member_name(b, "instructions");
        json_builder_add_string_value(b, pk->instructions ? pk->instructions : "");
        json_builder_set_member_name(b, "builtin");
        json_builder_add_boolean_value(b, pk->builtin);
        json_builder_set_member_name(b, "enabled");
        json_builder_add_boolean_value(b, pk->enabled);
        json_builder_set_member_name(b, "forced");
        json_builder_add_string_value(b, forced > 0 ? "on" : (forced < 0 ? "off" : ""));
        json_builder_set_member_name(b, "source_path");
        json_builder_add_string_value(b, pk->source_path ? pk->source_path : "");
        json_builder_set_member_name(b, "is_agent");
        json_builder_add_boolean_value(b, FALSE);
        json_builder_set_member_name(b, "wake_interval_sec");
        json_builder_add_int_value(b, pk->wake_interval_sec);
        json_builder_set_member_name(b, "has_watcher");
        json_builder_add_boolean_value(b, pk->has_watcher);
        json_builder_set_member_name(b, "watch_interval_sec");
        json_builder_add_int_value(b, pk->watch_interval_sec);
        json_add_pack_skills_and_cmds(b, prof, pk);
        json_builder_end_object(b);
    }
    json_builder_end_array(b);
}

static void json_add_skills_array(JsonBuilder *b, const char *root_path,
                                  const ProtocolProfile *prof) {
    g_autoptr(GPtrArray) skills = tools_collect_skills(root_path, prof);
    json_builder_begin_array(b);
    for (guint i = 0; skills && i < skills->len; i++) {
        const SkillInfo *sk = skills->pdata[i];
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "name");
        json_builder_add_string_value(b, sk->name ? sk->name : "");
        json_builder_set_member_name(b, "description");
        json_builder_add_string_value(b, sk->description ? sk->description : "");
        json_builder_set_member_name(b, "source");
        json_builder_add_string_value(b, sk->source ? sk->source : "");
        json_builder_set_member_name(b, "path");
        json_builder_add_string_value(b, sk->path ? sk->path : "");
        json_builder_set_member_name(b, "pack_name");
        json_builder_add_string_value(b, sk->pack_name ? sk->pack_name : "");
        json_builder_set_member_name(b, "is_folder");
        json_builder_add_boolean_value(b, sk->is_folder);
        json_builder_set_member_name(b, "size_bytes");
        json_builder_add_int_value(b, (gint64)sk->size_bytes);
        json_builder_end_object(b);
    }
    json_builder_end_array(b);
}

static void json_add_agents_array(JsonBuilder *b, const ProtocolProfile *prof) {
    json_builder_begin_array(b);
    for (guint i = 0; prof && prof->packs && i < prof->packs->len; i++) {
        const PackInfo *pk = prof->packs->pdata[i];
        if (pk->builtin || !pk->is_agent) {
            continue;
        }
        bool is_active =
            prof->active_agent && g_ascii_strcasecmp(prof->active_agent, pk->name) == 0;
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "name");
        json_builder_add_string_value(b, pk->name);
        json_builder_set_member_name(b, "description");
        json_builder_add_string_value(b, pk->description ? pk->description : "");
        json_builder_set_member_name(b, "instructions");
        json_builder_add_string_value(b, pk->instructions ? pk->instructions : "");
        json_builder_set_member_name(b, "enabled");
        json_builder_add_boolean_value(b, pk->enabled);
        json_builder_set_member_name(b, "active");
        json_builder_add_boolean_value(b, is_active);
        json_builder_set_member_name(b, "is_agent");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "builtin");
        json_builder_add_boolean_value(b, FALSE);
        json_builder_set_member_name(b, "source_path");
        json_builder_add_string_value(b, pk->source_path ? pk->source_path : "");
        json_builder_set_member_name(b, "agent_name");
        json_builder_add_string_value(b, pk->agent_name ? pk->agent_name : "");
        json_builder_set_member_name(b, "role_description");
        json_builder_add_string_value(b, pk->role_description ? pk->role_description : "");
        json_builder_set_member_name(b, "system_prompt");
        json_builder_add_string_value(b, pk->system_prompt ? pk->system_prompt : "");
        json_builder_set_member_name(b, "replace_system_prompt");
        json_builder_add_boolean_value(b, pk->replace_system_prompt);
        json_builder_set_member_name(b, "preset_packs");
        json_builder_add_string_value(b, pk->preset_packs ? pk->preset_packs : "");
        json_builder_set_member_name(b, "force_enable_packs");
        json_builder_add_string_value(b, pk->force_enable_packs ? pk->force_enable_packs : "");
        json_builder_set_member_name(b, "force_disable_packs");
        json_builder_add_string_value(b, pk->force_disable_packs ? pk->force_disable_packs : "");
        json_builder_set_member_name(b, "preset_enable");
        json_builder_add_string_value(b, pk->preset_enable ? pk->preset_enable : "");
        json_builder_set_member_name(b, "preset_disable");
        json_builder_add_string_value(b, pk->preset_disable ? pk->preset_disable : "");
        json_builder_set_member_name(b, "wake_interval_sec");
        json_builder_add_int_value(b, pk->wake_interval_sec);
        json_builder_set_member_name(b, "has_watcher");
        json_builder_add_boolean_value(b, pk->has_watcher);
        json_builder_set_member_name(b, "watch_interval_sec");
        json_builder_add_int_value(b, pk->watch_interval_sec);
        json_builder_set_member_name(b, "turn_end");
        json_builder_add_string_value(b, pk->has_turn_end_override
                                             ? profile_turn_end_name(pk->turn_end_policy)
                                             : "");
        json_builder_set_member_name(b, "allow_empty_end");
        json_builder_add_boolean_value(b, pk->has_allow_empty_end_override && pk->allow_empty_end);
        json_builder_set_member_name(b, "no_workspace");
        json_builder_add_boolean_value(b, pk->has_no_workspace_override && pk->no_workspace);
        json_add_pack_skills_and_cmds(b, prof, pk);
        json_builder_end_object(b);
    }
    json_builder_end_array(b);
}

static void json_add_profile_obj(JsonBuilder *b, const ProtocolProfile *prof) {
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "agent");
    json_builder_add_string_value(
        b, (prof && prof->active_agent && *prof->active_agent) ? prof->active_agent : "coding");
    json_builder_set_member_name(b, "plain_chat");
    json_builder_add_boolean_value(b, prof ? prof->plain_chat : false);
    json_builder_set_member_name(b, "turn_end");
    json_builder_add_string_value(b, prof ? profile_turn_end_name(prof->turn_end_policy) : "auto");
    json_builder_set_member_name(b, "allow_empty_end");
    json_builder_add_boolean_value(b, prof ? prof->allow_empty_end : false);
    json_builder_set_member_name(b, "no_workspace");
    json_builder_add_boolean_value(b, prof ? prof->no_workspace : false);
    json_builder_set_member_name(b, "agent_name");
    json_builder_add_string_value(b, (prof && prof->agent_name) ? prof->agent_name : "Colosseum");
    json_builder_set_member_name(b, "role_description");
    json_builder_add_string_value(
        b, (prof && prof->role_description) ? prof->role_description : "a coding agent harness");
    json_builder_set_member_name(b, "system_prompt");
    json_builder_add_string_value(
        b, (prof && prof->custom_system_prompt) ? prof->custom_system_prompt : "");
    json_builder_set_member_name(b, "replace_system_prompt");
    json_builder_add_boolean_value(b, prof ? prof->replace_system_prompt : false);
    json_builder_set_member_name(b, "enable_status");
    json_builder_add_boolean_value(b, prof ? prof->enable_status : true);
    json_builder_set_member_name(b, "enable_say");
    json_builder_add_boolean_value(b, prof ? prof->enable_say : true);
    json_builder_set_member_name(b, "require_final_say");
    json_builder_add_boolean_value(b, prof ? prof->require_final_say : true);
    json_builder_set_member_name(b, "enable_todo");
    json_builder_add_boolean_value(b, prof ? prof->enable_todo : true);
    json_builder_set_member_name(b, "enable_ask");
    json_builder_add_boolean_value(b, prof ? prof->enable_ask : true);
    json_builder_set_member_name(b, "enable_scratch");
    json_builder_add_boolean_value(b, prof ? prof->enable_scratch : true);
    json_builder_set_member_name(b, "memo");
    json_builder_add_string_value(
        b, !prof ? "off"
                 : (prof->memo == MEMO_REQUIRED
                        ? "required"
                        : (prof->memo == MEMO_OPTIONAL ? "optional" : "off")));
    json_builder_set_member_name(b, "agents");
    json_add_agents_array(b, prof);
    json_builder_end_object(b);
}

static char *srv_external_tool_hook(const CommandSpec *spec, const char *argument, const char *body,
                                    const char **kind, void *userdata) {
    SrvExtHookCtx *hctx = userdata;
    ColoServer *srv = hctx ? hctx->srv : NULL;
    Agent *caller_agent = hctx ? hctx->agent : NULL;
    const char *session_key = hctx ? hctx->session_key : NULL;
    if (!srv) {
        *kind = "err";
        return g_strdup("External tool host unavailable");
    }
    PendingExtCall *call = g_new0(PendingExtCall, 1);
    g_mutex_init(&call->lock);
    g_cond_init(&call->cond);
    call->command = g_strdup(spec->name);
    call->pack = g_strdup(spec->pack_name ? spec->pack_name : "custom");
    call->argument = g_strdup(argument ? argument : "");
    call->body = g_strdup(body ? body : "");

    int sid = 0;
    g_mutex_lock(&srv->lock);
    call->id = g_strdup_printf("call-%d", ++srv->ext_seq);
    sid = (!session_key && srv->session) ? srv->session->id : 0;
    g_hash_table_insert(srv->ext_calls, g_strdup(call->id), call);

    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "call_id");
    json_builder_add_string_value(b, call->id);
    json_builder_set_member_name(b, "session_id");
    json_builder_add_int_value(b, sid);
    if (session_key && *session_key) {
        json_builder_set_member_name(b, "session_key");
        json_builder_add_string_value(b, session_key);
    }
    json_builder_set_member_name(b, "command");
    json_builder_add_string_value(b, call->command);
    json_builder_set_member_name(b, "pack");
    json_builder_add_string_value(b, call->pack);
    json_builder_set_member_name(b, "argument");
    json_builder_add_string_value(b, call->argument);
    json_builder_set_member_name(b, "body");
    json_builder_add_string_value(b, call->body);
    json_builder_end_object(b);
    g_autofree char *payload = json_build_to_string(b);
    broadcast_sse_locked(srv, sid, "external_tool_call", payload);
    g_mutex_unlock(&srv->lock);

    int timeout_sec = spec->timeout_sec >= 0 ? spec->timeout_sec : 120;
    gint64 deadline =
        timeout_sec > 0 ? g_get_monotonic_time() + (gint64)timeout_sec * G_USEC_PER_SEC : 0;
    bool resolved = false, ok = false;
    char *output = NULL;

    g_mutex_lock(&call->lock);
    while (!call->resolved) {
        if (g_atomic_int_get(&srv->stop_flag) ||
            (caller_agent && g_atomic_int_get(&caller_agent->cancel))) {
            break;
        }
        gint64 now = g_get_monotonic_time();
        if (deadline && now >= deadline) {
            break;
        }
        g_cond_wait_until(&call->cond, &call->lock,
                          deadline ? MIN(deadline, now + 200000) : now + 200000);
    }
    resolved = call->resolved;
    ok = call->ok;
    output = g_strdup(call->output ? call->output : "");
    g_mutex_unlock(&call->lock);

    g_mutex_lock(&srv->lock);
    g_hash_table_remove(srv->ext_calls, call->id);
    g_mutex_unlock(&srv->lock);

    if (!resolved) {
        g_free(output);
        *kind = "err";
        return g_strdup_printf("%s timeout/cancelled waiting for external host handler", spec->name);
    }
    *kind = ok ? "out" : "err";
    return output;
}

// ---------- Agent SSE Callbacks ----------

static void cb_on_status(const char *status, void *ud) {
    ColoServer *srv = ud;
    g_mutex_lock(&srv->lock);
    g_free(srv->live_status);
    srv->live_status = g_strdup(status ? status : "");
    int sid = srv->session->id;
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "session_id");
    json_builder_add_int_value(b, sid);
    json_builder_set_member_name(b, "step_seq");
    json_builder_add_int_value(b, srv->step_seq);
    json_builder_set_member_name(b, "status");
    json_builder_add_string_value(b, srv->live_status);
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    broadcast_sse_locked(srv, sid, "status", js);
    g_mutex_unlock(&srv->lock);
}

static void cb_on_say_stream(const char *say, void *ud) {
    ColoServer *srv = ud;
    g_mutex_lock(&srv->lock);
    g_free(srv->stream_say);
    srv->stream_say = g_strdup(say ? say : "");
    gint64 now = g_get_monotonic_time();
    // Never throttle empty-string resets (retry / step clear).
    if (srv->stream_say[0] != '\0' && srv->last_say_emit_us > 0 &&
        (now - srv->last_say_emit_us) < 50000) {
        g_mutex_unlock(&srv->lock);
        return;
    }
    srv->last_say_emit_us = srv->stream_say[0] != '\0' ? now : 0;
    int sid = srv->session->id;
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "session_id");
    json_builder_add_int_value(b, sid);
    json_builder_set_member_name(b, "step_seq");
    json_builder_add_int_value(b, srv->step_seq);
    json_builder_set_member_name(b, "text");
    json_builder_add_string_value(b, srv->stream_say);
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    broadcast_sse_locked(srv, sid, "say", js);
    g_mutex_unlock(&srv->lock);
}

static void cb_on_reasoning_stream(const char *r, void *ud) {
    ColoServer *srv = ud;
    g_mutex_lock(&srv->lock);
    g_free(srv->stream_reasoning);
    srv->stream_reasoning = g_strdup(r ? r : "");
    gint64 now = g_get_monotonic_time();
    // Never throttle empty-string resets (retry / step clear).
    if (srv->stream_reasoning[0] != '\0' && srv->last_reasoning_emit_us > 0 &&
        (now - srv->last_reasoning_emit_us) < 50000) {
        g_mutex_unlock(&srv->lock);
        return;
    }
    srv->last_reasoning_emit_us = srv->stream_reasoning[0] != '\0' ? now : 0;
    int sid = srv->session->id;
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "session_id");
    json_builder_add_int_value(b, sid);
    json_builder_set_member_name(b, "step_seq");
    json_builder_add_int_value(b, srv->step_seq);
    json_builder_set_member_name(b, "text");
    json_builder_add_string_value(b, srv->stream_reasoning);
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    broadcast_sse_locked(srv, sid, "reasoning", js);
    g_mutex_unlock(&srv->lock);
}

static void cb_on_todo_stream(const char *todo, void *ud) {
    ColoServer *srv = ud;
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "todo");
    json_builder_add_string_value(b, todo ? todo : "");
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    broadcast_sse(srv, srv->session->id, "todo", js);
}

static char *srv_utf8_strndup_safe(const char *s, size_t max_bytes) {
    if (!s) {
        return g_strdup("");
    }
    size_t len = strlen(s);
    if (len <= max_bytes) {
        return g_strdup(s);
    }
    size_t cut = max_bytes;
    while (cut > 0 && (((unsigned char)s[cut]) & 0xC0) == 0x80) {
        cut--;
    }
    return g_strndup(s, cut);
}

static void srv_track_ephemeral_agent(ColoServer *srv, Agent *ag) {
    if (!srv || !ag) {
        return;
    }
    g_mutex_lock(&srv->lock);
    if (!srv->ephemeral_agents) {
        srv->ephemeral_agents = g_ptr_array_new();
    }
    g_ptr_array_add(srv->ephemeral_agents, ag);
    g_mutex_unlock(&srv->lock);
}

static void srv_untrack_ephemeral_agent(ColoServer *srv, Agent *ag) {
    if (!srv || !ag) {
        return;
    }
    g_mutex_lock(&srv->lock);
    if (srv->ephemeral_agents) {
        g_ptr_array_remove_fast(srv->ephemeral_agents, ag);
    }
    g_mutex_unlock(&srv->lock);
}

static void cb_on_tool_start(const char *name, const char *arg, const char *body, void *ud) {
    ColoServer *srv = ud;
    g_mutex_lock(&srv->lock);
    int sid = srv->session->id;
    int seq = srv->step_seq;
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "step_seq");
    json_builder_add_int_value(b, seq);
    json_builder_set_member_name(b, "name");
    json_builder_add_string_value(b, name ? name : "");
    json_builder_set_member_name(b, "argument");
    json_builder_add_string_value(b, arg ? arg : "");
    if (body && *body) {
        g_autofree char *snip = srv_utf8_strndup_safe(body, 2000);
        json_builder_set_member_name(b, "body");
        json_builder_add_string_value(b, snip);
    }
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    broadcast_sse_locked(srv, sid, "tool_start", js);
    g_mutex_unlock(&srv->lock);
}

static void json_add_subagent_obj(JsonBuilder *b, const SubAgentSnapshot *sn, gint64 now) {
    const char *st = sn->state == SUB_STATE_WORKING   ? "working"
                     : sn->state == SUB_STATE_IDLE    ? "idle"
                     : sn->state == SUB_STATE_ABORTED ? "aborted"
                                                      : "freed";
    gint64 elapsed_ms = 0;
    if (sn->started_us > 0) {
        gint64 end_us = sn->finished_us > sn->started_us ? sn->finished_us : now;
        if (end_us > sn->started_us) {
            elapsed_ms = (end_us - sn->started_us) / 1000;
        }
    }
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "name");
    json_builder_add_string_value(b, sn->name ? sn->name : "");
    json_builder_set_member_name(b, "role");
    json_builder_add_string_value(b, sn->role ? sn->role : "");
    json_builder_set_member_name(b, "model");
    json_builder_add_string_value(b, sn->model ? sn->model : "");
    json_builder_set_member_name(b, "owns");
    json_builder_add_string_value(b, sn->owns_csv ? sn->owns_csv : "");
    json_builder_set_member_name(b, "state");
    json_builder_add_string_value(b, st);
    json_builder_set_member_name(b, "turns");
    json_builder_add_int_value(b, sn->turns);
    json_builder_set_member_name(b, "total_tokens");
    json_builder_add_int_value(b, sn->total_tokens);
    json_builder_set_member_name(b, "review_round");
    json_builder_add_int_value(b, sn->review_round);
    json_builder_set_member_name(b, "elapsed_ms");
    json_builder_add_int_value(b, elapsed_ms);
    json_builder_set_member_name(b, "live_status");
    json_builder_add_string_value(b, sn->live_status ? sn->live_status : "");
    json_builder_set_member_name(b, "report_status");
    json_builder_add_string_value(b, sn->report_status ? sn->report_status : "");
    json_builder_set_member_name(b, "verdict");
    json_builder_add_string_value(b, sn->verdict ? sn->verdict : "");
    if (sn->brief && *sn->brief) {
        g_autofree char *bs = srv_utf8_strndup_safe(sn->brief, 1200);
        json_builder_set_member_name(b, "brief");
        json_builder_add_string_value(b, bs);
    }
    if (sn->report_path && *sn->report_path) {
        json_builder_set_member_name(b, "report_path");
        json_builder_add_string_value(b, sn->report_path);
    }
    if (sn->report_body && *sn->report_body) {
        g_autofree char *rb = srv_utf8_strndup_safe(sn->report_body, 4000);
        json_builder_set_member_name(b, "report_body");
        json_builder_add_string_value(b, rb);
    }
    json_builder_set_member_name(b, "changed_files");
    json_builder_begin_array(b);
    for (guint j = 0; sn->changed_files && j < sn->changed_files->len; j++) {
        json_builder_add_string_value(b, sn->changed_files->pdata[j]);
    }
    json_builder_end_array(b);
    json_builder_set_member_name(b, "trace");
    json_builder_begin_array(b);
    if (sn->trace && sn->trace->len > 0) {
        guint start = sn->trace->len > 16 ? sn->trace->len - 16 : 0;
        for (guint j = start; j < sn->trace->len; j++) {
            json_builder_add_string_value(b, sn->trace->pdata[j]);
        }
    }
    json_builder_end_array(b);
    json_builder_end_object(b);
}

static void json_add_subagents_array(JsonBuilder *b, GPtrArray *subs) {
    gint64 now = g_get_monotonic_time();
    json_builder_begin_array(b);
    for (guint i = 0; subs && i < subs->len; i++) {
        json_add_subagent_obj(b, subs->pdata[i], now);
    }
    json_builder_end_array(b);
}

static void broadcast_subagents_locked(ColoServer *srv) {
    if (!srv || !srv->agent) {
        return;
    }
    srv->last_swarm_seq = g_atomic_int_get(&srv->agent->swarm_seq);
    if (!srv->sse_clients || srv->sse_clients->len == 0) {
        return;
    }
    int sid = srv->session ? srv->session->id : 0;
    g_autoptr(GPtrArray) subs = agent_snapshot_subagents_full(srv->agent, srv->session);
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "session_id");
    json_builder_add_int_value(b, sid);
    json_builder_set_member_name(b, "subagents");
    json_add_subagents_array(b, subs);
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    broadcast_sse_locked(srv, sid, "subagents", js);
}

static void cb_on_tool_result(const char *name, const char *arg, const char *kind,
                              const char *output, void *ud) {
    ColoServer *srv = ud;
    g_mutex_lock(&srv->lock);
    int sid = srv->session->id;
    int seq = srv->step_seq;
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "step_seq");
    json_builder_add_int_value(b, seq);
    json_builder_set_member_name(b, "name");
    json_builder_add_string_value(b, name ? name : "");
    json_builder_set_member_name(b, "argument");
    json_builder_add_string_value(b, arg ? arg : "");
    json_builder_set_member_name(b, "kind");
    json_builder_add_string_value(b, kind ? kind : "out");
    g_autofree char *snip = srv_utf8_strndup_safe(output ? output : "", 4000);
    json_builder_set_member_name(b, "output");
    json_builder_add_string_value(b, snip);
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    broadcast_sse_locked(srv, sid, "tool_result", js);
    if (name && (g_str_equal(name, "sub") || g_str_equal(name, "submsg") ||
                 g_str_equal(name, "subfree") || g_str_equal(name, "wait"))) {
        broadcast_subagents_locked(srv);
    }
    g_mutex_unlock(&srv->lock);
}

static void broadcast_queue_locked(ColoServer *srv) {
    if (!srv || !srv->agent || !srv->session) {
        return;
    }
    guint qlen = agent_queue_len(srv->agent);
    g_autofree char *qtxt = agent_queue_peek_grouped(srv->agent);
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "session_id");
    json_builder_add_int_value(b, srv->session->id);
    json_builder_set_member_name(b, "queue_len");
    json_builder_add_int_value(b, (gint64)qlen);
    json_builder_set_member_name(b, "queued_text");
    json_builder_add_string_value(b, qtxt ? qtxt : "");
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    broadcast_sse_locked(srv, srv->session->id, "queue", js);
}

static void cb_on_step_done(void *ud) {
    ColoServer *srv = ud;
    g_mutex_lock(&srv->lock);
    srv->step_seq++;
    g_clear_pointer(&srv->stream_say, g_free);
    g_clear_pointer(&srv->stream_reasoning, g_free);
    srv->last_say_emit_us = 0;
    srv->last_reasoning_emit_us = 0;
    int sid = srv->session->id;
    AgentStats st = srv->agent->stats;
    guint qlen = agent_queue_len(srv->agent);
    g_autofree char *qtxt = agent_queue_peek_grouped(srv->agent);
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "session_id");
    json_builder_add_int_value(b, sid);
    json_builder_set_member_name(b, "step_seq");
    json_builder_add_int_value(b, srv->step_seq);
    json_builder_set_member_name(b, "queue_len");
    json_builder_add_int_value(b, (gint64)qlen);
    json_builder_set_member_name(b, "queued_text");
    json_builder_add_string_value(b, qtxt ? qtxt : "");
    json_builder_set_member_name(b, "stats");
    json_add_stats_obj(b, &st);
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    broadcast_sse_locked(srv, sid, "step_done", js);
    broadcast_subagents_locked(srv);
    g_mutex_unlock(&srv->lock);
}

typedef struct {
    ColoServer *srv;
    char *prompt;
    bool is_ask_resume;
    char *ask_title;
    int user_turn;
} TurnJob;

static void detect_pending_ask_locked(ColoServer *srv) {
    g_clear_pointer(&srv->pending_ask_question, g_free);
    g_clear_pointer(&srv->pending_ask_body, g_free);
    srv->pending_ask_id = 0;
    g_autoptr(GPtrArray) evs = session_turn_events(srv->session);
    for (guint i = 0; evs && i < evs->len; i++) {
        Event *e = evs->pdata[i];
        if (g_str_equal(e->kind, "ask") && (!e->answer || !*e->answer)) {
            srv->pending_ask_id = e->id;
            const char *nl = strchr(e->body, '\n');
            srv->pending_ask_question =
                nl ? g_strndup(e->body, (size_t)(nl - e->body)) : g_strdup(e->body);
            srv->pending_ask_body = nl ? g_strdup(nl + 1) : g_strdup("");
            break;
        }
    }
}

static gpointer run_turn_thread(gpointer data) {
    TurnJob *job = data;
    ColoServer *srv = job->srv;
    AgentCallbacks cb = {
        .on_status = cb_on_status,
        .on_say_stream = cb_on_say_stream,
        .on_todo_stream = cb_on_todo_stream,
        .on_reasoning_stream = cb_on_reasoning_stream,
        .on_tool_start = cb_on_tool_start,
        .on_tool_result = cb_on_tool_result,
        .on_step_done = cb_on_step_done,
        .userdata = srv,
    };

    int cur_user_turn = job->user_turn;
    AgentOutcome out;
    if (job->is_ask_resume) {
        out = agent_resume_ask(srv->agent, job->ask_title ? job->ask_title : "", job->prompt, &cb);
    } else {
        out = agent_run_user(srv->agent, job->prompt, &cb);
    }
    while (out == AGENT_DONE && agent_queue_len(srv->agent) > 0) {
        g_autofree char *q_disp = NULL;
        g_autofree char *q_model = NULL;
        if (!agent_queue_pop_all_ex(srv->agent, &q_disp, &q_model) || !q_model || !*q_model) {
            break;
        }
        g_mutex_lock(&srv->lock);
        broadcast_queue_locked(srv);
        g_mutex_unlock(&srv->lock);
        session_note_ex(srv->session, q_disp, q_model);
        cur_user_turn = srv->session->last_turn;
        out = agent_run_user(srv->agent, q_model, &cb);
    }
    if (srv->agent->gladius_config_dirty) {
        srv->agent->gladius_config_dirty = false;
        g_mutex_lock(&srv->lock);
        config_save(srv->cfg, NULL);
        g_mutex_unlock(&srv->lock);
    }

    // Optional auto-title on first completed/ask turn if session is still untitled.
    g_autofree char *generated_title = NULL;
    ColoConfig *title_cfg = NULL;
    bool want_title = false;
    g_mutex_lock(&srv->lock);
    if ((out == AGENT_DONE || out == AGENT_WAITING_ASK) && srv->cfg->auto_title &&
        !session_has_custom_title(srv->session, srv->session->id)) {
        want_title = true;
        title_cfg = clone_server_config_locked(srv->cfg);
    }
    g_mutex_unlock(&srv->lock);
    if (want_title && title_cfg) {
        g_autofree char *first_prompt = session_first_user_prompt(srv->session);
        const char *title_src = (first_prompt && *first_prompt) ? first_prompt : job->prompt;
        if (title_src && *title_src) {
            generated_title = agent_generate_title(title_cfg, title_src, &srv->agent->cancel);
            if (generated_title && *generated_title) {
                session_rename(srv->session, generated_title);
            }
        }
        config_free(title_cfg);
    }

    g_mutex_lock(&srv->lock);
    srv->busy = false;
    g_clear_pointer(&srv->live_status, g_free);
    g_clear_pointer(&srv->stream_say, g_free);
    g_clear_pointer(&srv->stream_reasoning, g_free);
    srv->last_say_emit_us = 0;
    srv->last_reasoning_emit_us = 0;
    if (out == AGENT_WAITING_ASK) {
        detect_pending_ask_locked(srv);
    } else {
        srv->pending_ask_id = 0;
        g_clear_pointer(&srv->pending_ask_question, g_free);
        g_clear_pointer(&srv->pending_ask_body, g_free);
    }

    // Capture error BEFORE agent_reset() clears srv->agent->last_error on first-message undo!
    g_autofree char *turn_err = NULL;
    if (out == AGENT_ERROR) {
        turn_err = (srv->agent->last_error && *srv->agent->last_error)
                       ? g_strdup(srv->agent->last_error)
                       : g_strdup("Request failed");
    }
    g_free(srv->last_turn_error);
    srv->last_turn_error = turn_err ? g_strdup(turn_err) : NULL;

    g_autofree char *restored_prompt = NULL;
    if (!job->is_ask_resume && (out == AGENT_CANCELLED || out == AGENT_ERROR) &&
        cur_user_turn > 0 && srv->session->last_turn == cur_user_turn) {
        g_autoptr(GPtrArray) undo_entries = NULL;
        int removed = 0;
        if (session_undo_from_turn_ex(srv->session, cur_user_turn, &restored_prompt,
                                      &undo_entries, &removed, NULL)) {
            if (undo_entries && undo_entries->len > 0) {
                int files_changed = 0;
                undo_restore_entries_ex(srv->session->path, undo_entries, true, &files_changed);
            }
            agent_reset(srv->agent);
            agent_rebuild_from_session(srv->agent);
        }
    }

    int sid = srv->session->id;
    const char *outcome_str = out == AGENT_DONE          ? "done"
                              : out == AGENT_WAITING_ASK ? "ask"
                              : out == AGENT_CANCELLED   ? "cancelled"
                                                         : "error";
    g_autofree char *say = session_latest(srv->session, "say");
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "session_id");
    json_builder_add_int_value(b, sid);
    json_builder_set_member_name(b, "outcome");
    json_builder_add_string_value(b, outcome_str);
    json_builder_set_member_name(b, "say");
    json_builder_add_string_value(b, say ? say : "");
    if (restored_prompt && *restored_prompt) {
        json_builder_set_member_name(b, "restored_prompt");
        json_builder_add_string_value(b, restored_prompt);
    }
    if (generated_title && *generated_title) {
        json_builder_set_member_name(b, "title");
        json_builder_add_string_value(b, generated_title);
    }
    if (turn_err && *turn_err) {
        json_builder_set_member_name(b, "error");
        json_builder_add_string_value(b, turn_err);
    }
    if (srv->pending_ask_id > 0) {
        json_builder_set_member_name(b, "ask");
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "id");
        json_builder_add_int_value(b, srv->pending_ask_id);
        json_builder_set_member_name(b, "question");
        json_builder_add_string_value(b, srv->pending_ask_question ? srv->pending_ask_question : "");
        json_builder_set_member_name(b, "body");
        json_builder_add_string_value(b, srv->pending_ask_body ? srv->pending_ask_body : "");
        json_builder_end_object(b);
    }
    json_builder_set_member_name(b, "stats");
    json_add_stats_obj(b, &srv->agent->stats);
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    broadcast_sse_locked(srv, sid, "done", js);
    broadcast_subagents_locked(srv);
    g_cond_broadcast(&srv->busy_cond);
    g_mutex_unlock(&srv->lock);

    g_free(job->prompt);
    g_free(job->ask_title);
    g_free(job);
    return NULL;
}

// ---------- HTTP Parsing & Response Helpers ----------

static void http_req_free(HttpReq *r) {
    g_free(r->raw_path);
    g_free(r->path);
    g_free(r->query);
    if (r->headers) {
        g_hash_table_unref(r->headers);
    }
    g_free(r->body);
}

static bool http_read_request(srv_sock_t fd, HttpReq *req, volatile gint *stop_flag) {
    memset(req, 0, sizeof *req);
    req->headers = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    g_autoptr(GByteArray) buf = g_byte_array_new();
    char tmp[4096];
    char *hdr_end = NULL;
    gint64 deadline = g_get_monotonic_time() + 30 * G_USEC_PER_SEC;

    while (!hdr_end) {
        if (stop_flag && g_atomic_int_get(stop_flag)) {
            return false;
        }
        gint64 now = g_get_monotonic_time();
        if (now >= deadline) {
            return false;
        }
        struct pollfd pfd = {.fd = fd, .events = SRV_POLLIN};
        int wait_ms = (int)MIN((deadline - now) / 1000, 250);
        if (wait_ms < 1) {
            wait_ms = 1;
        }
        int pr = srv_sock_poll(&pfd, 1, wait_ms);
        if (pr < 0) {
#ifndef _WIN32
            if (errno == EINTR) {
                continue;
            }
#endif
            return false;
        }
        if (pr == 0) {
            continue;
        }
#ifdef _WIN32
        int n = recv(fd, tmp, (int)sizeof tmp, 0);
#else
        ssize_t n = recv(fd, tmp, sizeof tmp, 0);
        if (n < 0 && errno == EINTR) {
            continue;
        }
#endif
        if (n <= 0) {
            return false;
        }
        g_byte_array_append(buf, (const guint8 *)tmp, (guint)n);
        if (buf->len > MAX_HTTP_HEADER) {
            return false;
        }
        // Null-terminate temporary copy to search for \r\n\r\n.
        g_byte_array_append(buf, (const guint8 *)"\0", 1);
        hdr_end = strstr((char *)buf->data, "\r\n\r\n");
        buf->len--;
        if (hdr_end) {
            break;
        }
    }

    size_t hdr_len = (size_t)(hdr_end - (char *)buf->data);
    g_autofree char *hdr_str = g_strndup((char *)buf->data, hdr_len);
    g_auto(GStrv) lines = g_strsplit(hdr_str, "\r\n", -1);
    if (!lines || !lines[0]) {
        return false;
    }
    g_auto(GStrv) rl = g_strsplit(lines[0], " ", 3);
    if (!rl || !rl[0] || !rl[1]) {
        return false;
    }
    g_strlcpy(req->method, rl[0], sizeof req->method);
    req->raw_path = g_strdup(rl[1]);
    char *q = strchr(req->raw_path, '?');
    if (q) {
        req->path = g_strndup(req->raw_path, (size_t)(q - req->raw_path));
        req->query = g_strdup(q + 1);
    } else {
        req->path = g_strdup(req->raw_path);
        req->query = g_strdup("");
    }

    size_t content_len = 0;
    for (int i = 1; lines[i] && *lines[i]; i++) {
        char *colon = strchr(lines[i], ':');
        if (!colon) {
            continue;
        }
        g_autofree char *k = g_ascii_strdown(lines[i], (gssize)(colon - lines[i]));
        g_strstrip(k);
        char *v = g_strstrip(g_strdup(colon + 1));
        if (g_str_equal(k, "content-length")) {
            unsigned long cl = strtoul(v, NULL, 10);
            if (cl > MAX_HTTP_BODY) {
                g_free(v);
                return false;
            }
            content_len = (size_t)cl;
        }
        g_hash_table_insert(req->headers, g_steal_pointer(&k), v);
    }

    size_t body_off = hdr_len + 4;
    size_t have = buf->len > body_off ? buf->len - body_off : 0;
    req->body = g_malloc(content_len + 1);
    if (have > 0) {
        size_t copy_n = MIN(have, content_len);
        memcpy(req->body, buf->data + body_off, copy_n);
        have = copy_n;
    }
    while (have < content_len) {
        if (stop_flag && g_atomic_int_get(stop_flag)) {
            return false;
        }
        gint64 now = g_get_monotonic_time();
        if (now >= deadline) {
            return false;
        }
        struct pollfd pfd = {.fd = fd, .events = SRV_POLLIN};
        int wait_ms = (int)MIN((deadline - now) / 1000, 250);
        if (wait_ms < 1) {
            wait_ms = 1;
        }
        int pr = srv_sock_poll(&pfd, 1, wait_ms);
        if (pr < 0) {
#ifndef _WIN32
            if (errno == EINTR) {
                continue;
            }
#endif
            return false;
        }
        if (pr == 0) {
            continue;
        }
#ifdef _WIN32
        int want = (int)MIN(content_len - have, (size_t)65536);
        int n = recv(fd, req->body + have, want, 0);
#else
        ssize_t n = recv(fd, req->body + have, content_len - have, 0);
        if (n < 0 && errno == EINTR) {
            continue;
        }
#endif
        if (n <= 0) {
            return false;
        }
        have += (size_t)n;
    }
    req->body[content_len] = '\0';
    req->body_len = content_len;
    return true;
}

static const char *status_text(int code) {
    switch (code) {
    case 200:
        return "OK";
    case 201:
        return "Created";
    case 202:
        return "Accepted";
    case 204:
        return "No Content";
    case 304:
        return "Not Modified";
    case 400:
        return "Bad Request";
    case 401:
        return "Unauthorized";
    case 403:
        return "Forbidden";
    case 404:
        return "Not Found";
    case 405:
        return "Method Not Allowed";
    case 409:
        return "Conflict";
    case 413:
        return "Payload Too Large";
    case 415:
        return "Unsupported Media Type";
    case 503:
        return "Service Unavailable";
    default:
        return "Internal Server Error";
    }
}

static void append_cors_header(GString *hdr, const ColoServer *srv, bool include_methods) {
    if (!srv || !srv->cors_origin || !*srv->cors_origin) {
        return;
    }
    g_string_append_printf(hdr, "Access-Control-Allow-Origin: %s\r\n", srv->cors_origin);
    if (include_methods) {
        g_string_append(
            hdr,
            "Access-Control-Allow-Methods: GET, POST, PATCH, DELETE, OPTIONS\r\n"
            "Access-Control-Allow-Headers: Content-Type, Authorization, X-API-Key\r\n");
    }
}

static void send_response_etag(ColoServer *srv, srv_sock_t fd, int code, const char *ctype,
                               const char *etag, const void *data, size_t len) {
    g_autoptr(GString) hdr = g_string_new(NULL);
    g_string_append_printf(hdr, "HTTP/1.1 %d %s\r\n", code, status_text(code));
    if (code != 304) {
        g_string_append_printf(hdr,
                               "Content-Type: %s\r\n"
                               "Content-Length: %zu\r\n",
                               ctype, len);
    }
    if (etag && *etag) {
        g_string_append_printf(hdr, "ETag: %s\r\n", etag);
    }
    g_string_append(hdr, "Cache-Control: no-cache\r\n"
                         "X-Content-Type-Options: nosniff\r\n");
    append_cors_header(hdr, srv, true);
    g_string_append(hdr, "Connection: close\r\n\r\n");
    if (code != 304 && data && len > 0 && len <= 16384) {
        g_string_append_len(hdr, (const char *)data, (gssize)len);
        sock_send_all(fd, hdr->str, hdr->len);
    } else {
        sock_send_all(fd, hdr->str, hdr->len);
        if (code != 304 && data && len > 0) {
            sock_send_all(fd, data, len);
        }
    }
}

static void send_response(ColoServer *srv, srv_sock_t fd, int code, const char *ctype,
                          const void *data, size_t len) {
    send_response_etag(srv, fd, code, ctype, NULL, data, len);
}

static void send_json(ColoServer *srv, srv_sock_t fd, int code, const char *json) {
    send_response(srv, fd, code, "application/json; charset=utf-8", json, strlen(json));
}

static void send_json_error(ColoServer *srv, srv_sock_t fd, int code, const char *msg) {
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "ok");
    json_builder_add_boolean_value(b, FALSE);
    json_builder_set_member_name(b, "error");
    json_builder_add_string_value(b, msg ? msg : "error");
    json_builder_end_object(b);
    g_autofree char *s = json_build_to_string(b);
    send_json(srv, fd, code, s);
}

static JsonObject *parse_json_obj(const char *body, size_t len, JsonParser **parser_out) {
    *parser_out = NULL;
    if (!body || !len) {
        return NULL;
    }
    JsonParser *p = json_parser_new();
    if (!json_parser_load_from_data(p, body, (gssize)len, NULL)) {
        g_object_unref(p);
        return NULL;
    }
    JsonNode *r = json_parser_get_root(p);
    if (!r || !JSON_NODE_HOLDS_OBJECT(r)) {
        g_object_unref(p);
        return NULL;
    }
    *parser_out = p;
    return json_node_get_object(r);
}

static const char *jstr(JsonObject *o, const char *k) {
    if (!o || !json_object_has_member(o, k) || json_object_get_null_member(o, k)) {
        return NULL;
    }
    JsonNode *n = json_object_get_member(o, k);
    if (!n || !JSON_NODE_HOLDS_VALUE(n) || json_node_get_value_type(n) != G_TYPE_STRING) {
        return NULL;
    }
    return json_node_get_string(n);
}

static bool jbool(JsonObject *o, const char *k, bool def) {
    if (!o || !json_object_has_member(o, k) || json_object_get_null_member(o, k)) {
        return def;
    }
    JsonNode *n = json_object_get_member(o, k);
    if (!n || !JSON_NODE_HOLDS_VALUE(n) || json_node_get_value_type(n) != G_TYPE_BOOLEAN) {
        return def;
    }
    return json_node_get_boolean(n);
}

static gint64 jint(JsonObject *o, const char *k, gint64 def) {
    if (!o || !json_object_has_member(o, k) || json_object_get_null_member(o, k)) {
        return def;
    }
    JsonNode *n = json_object_get_member(o, k);
    if (!n || !JSON_NODE_HOLDS_VALUE(n)) {
        return def;
    }
    return json_node_get_int(n);
}

static bool query_has_true(const char *query, const char *key) {
    if (!query || !*query) {
        return false;
    }
    g_auto(GStrv) parts = g_strsplit(query, "&", -1);
    for (char **p = parts; *p; p++) {
        g_auto(GStrv) kv = g_strsplit(*p, "=", 2);
        if (kv[0] && g_str_equal(kv[0], key)) {
            if (!kv[1] || g_str_equal(kv[1], "1") || g_ascii_strcasecmp(kv[1], "true") == 0) {
                return true;
            }
        }
    }
    return false;
}

static bool ws_skip_dir_name(const char *name) {
    if (!name || !*name) {
        return true;
    }
    if (name[0] == '.') {
        return true; // .git, .colosseum, .venv, .env, editor dirs
    }
    return g_ascii_strcasecmp(name, "node_modules") == 0 ||
           g_ascii_strcasecmp(name, "__pycache__") == 0 ||
           g_ascii_strcasecmp(name, "dist") == 0 ||
           g_ascii_strcasecmp(name, "build") == 0 ||
           g_ascii_strncasecmp(name, "build-", 6) == 0 ||
           g_ascii_strcasecmp(name, "target") == 0;
}

static void ws_walk_files(const char *abs_dir, const char *rel_prefix, int depth, gint64 deadline,
                          GPtrArray *out, guint max_files) {
    if (!abs_dir || out->len >= max_files || depth > 6 || g_get_monotonic_time() >= deadline) {
        return;
    }
    GDir *d = g_dir_open(abs_dir, 0, NULL);
    if (!d) {
        return;
    }
    const char *name = NULL;
    while ((name = g_dir_read_name(d)) != NULL && out->len < max_files) {
        if (g_get_monotonic_time() >= deadline) {
            break;
        }
        if (ws_skip_dir_name(name)) {
            continue;
        }
        g_autofree char *abs_child = g_build_filename(abs_dir, name, NULL);
        g_autofree char *rel_child =
            (rel_prefix && *rel_prefix) ? g_strdup_printf("%s/%s", rel_prefix, name)
                                        : g_strdup(name);
        if (g_file_test(abs_child, G_FILE_TEST_IS_DIR)) {
            ws_walk_files(abs_child, rel_child, depth + 1, deadline, out, max_files);
        } else if (g_file_test(abs_child, G_FILE_TEST_IS_REGULAR)) {
            g_ptr_array_add(out, g_steal_pointer(&rel_child));
        }
    }
    g_dir_close(d);
}

static char *attachment_safe_basename(const char *filename, const char *mime) {
    const char *base = filename ? filename : "";
    const char *slash = strrchr(base, '/');
    const char *back = strrchr(base, '\\');
    if (slash && slash[1]) {
        base = slash + 1;
    }
    if (back && back[1] && (!slash || back > slash)) {
        base = back + 1;
    }
    GString *s = g_string_new(NULL);
    for (const char *p = base; *p && s->len < 90; p++) {
        unsigned char c = (unsigned char)*p;
        if (g_ascii_isalnum(c) || c == '.' || c == '_' || c == '-') {
            g_string_append_c(s, (char)c);
        } else if (c == ' ' || c == '(' || c == ')') {
            g_string_append_c(s, '_');
        }
    }
    if (s->len == 0) {
        g_string_append(s, "image");
    }
    const char *dot = strrchr(s->str, '.');
    if (!dot || !dot[1]) {
        const char *ext = "png";
        if (mime && strstr(mime, "jpeg")) {
            ext = "jpg";
        } else if (mime && strstr(mime, "gif")) {
            ext = "gif";
        } else if (mime && strstr(mime, "webp")) {
            ext = "webp";
        } else if (mime && strstr(mime, "bmp")) {
            ext = "bmp";
        }
        g_string_append_c(s, '.');
        g_string_append(s, ext);
    }
    return g_string_free(s, false);
}

static const char *look_sniff_raster_mime(const unsigned char *bytes, size_t len) {
    if (!bytes || len < 2) {
        return NULL;
    }
    if (len >= 8 && memcmp(bytes, "\x89PNG\r\n\x1a\n", 8) == 0) {
        return "image/png";
    }
    if (len >= 3 && bytes[0] == 0xff && bytes[1] == 0xd8 && bytes[2] == 0xff) {
        return "image/jpeg";
    }
    if (len >= 6 && (memcmp(bytes, "GIF87a", 6) == 0 || memcmp(bytes, "GIF89a", 6) == 0)) {
        return "image/gif";
    }
    if (len >= 12 && memcmp(bytes, "RIFF", 4) == 0 && memcmp(bytes + 8, "WEBP", 4) == 0) {
        return "image/webp";
    }
    if (len >= 2 && bytes[0] == 'B' && bytes[1] == 'M') {
        return "image/bmp";
    }
    return NULL;
}

static char *look_realpath(const char *path) {
    if (!path || !*path) {
        return NULL;
    }
#ifdef _WIN32
    g_autofree gunichar2 *wpath = g_utf8_to_utf16(path, -1, NULL, NULL, NULL);
    if (!wpath) {
        return NULL;
    }
    HANDLE h = CreateFileW((LPCWSTR)wpath, 0,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        return NULL;
    }
    DWORD need = GetFinalPathNameByHandleW(h, NULL, 0, FILE_NAME_NORMALIZED);
    if (need == 0) {
        CloseHandle(h);
        return NULL;
    }
    g_autofree wchar_t *wbuf = g_new0(wchar_t, need + 1);
    DWORD got = GetFinalPathNameByHandleW(h, wbuf, need + 1, FILE_NAME_NORMALIZED);
    CloseHandle(h);
    if (got == 0 || got > need) {
        return NULL;
    }
    const wchar_t *wp = wbuf;
    if (wcsncmp(wp, L"\\\\?\\UNC\\", 8) == 0) {
        g_autofree char *tail = g_utf16_to_utf8((const gunichar2 *)(wp + 8), -1, NULL, NULL, NULL);
        return tail ? g_strconcat("//", tail, NULL) : NULL;
    }
    if (wcsncmp(wp, L"\\\\?\\", 4) == 0) {
        wp += 4;
    }
    return g_utf16_to_utf8((const gunichar2 *)wp, -1, NULL, NULL, NULL);
#else
    char *rp = realpath(path, NULL);
    if (!rp) {
        return NULL;
    }
    char *dup = g_strdup(rp);
    free(rp);
    return dup;
#endif
}

static char *look_norm_slashes(const char *path) {
    char *s = g_strdup(path ? path : "");
    for (char *p = s; *p; p++) {
        if (*p == '\\') {
            *p = '/';
        }
    }
    size_t len = strlen(s);
    while (len > 1 && s[len - 1] == '/') {
        // Keep Windows drive roots like "C:/"
#ifdef _WIN32
        if (len == 3 && g_ascii_isalpha((guchar)s[0]) && s[1] == ':') {
            break;
        }
#endif
        s[--len] = '\0';
    }
    return s;
}

static bool look_path_is_within(const char *norm_path, const char *norm_base) {
    if (!norm_path || !norm_base || !*norm_base) {
        return false;
    }
    size_t blen = strlen(norm_base);
    size_t plen = strlen(norm_path);
    if (plen < blen) {
        return false;
    }
#ifdef _WIN32
    bool match = (g_ascii_strncasecmp(norm_path, norm_base, blen) == 0);
#else
    bool match = (strncmp(norm_path, norm_base, blen) == 0);
#endif
    if (!match) {
        return false;
    }
    if (blen > 0 && norm_base[blen - 1] == '/') {
        return true;
    }
    return plen == blen || norm_path[blen] == '/';
}

static bool look_path_has_secret_seg(const char *norm_path) {
    if (!norm_path || !*norm_path) {
        return true;
    }
    g_auto(GStrv) segs = g_strsplit(norm_path, "/", -1);
    for (int i = 0; segs[i]; i++) {
        const char *seg = segs[i];
        if (!*seg) {
            continue;
        }
        if (g_ascii_strcasecmp(seg, ".git") == 0 || g_ascii_strcasecmp(seg, ".env") == 0 ||
            g_ascii_strncasecmp(seg, ".env.", 5) == 0) {
            return true;
        }
    }
    return false;
}

static bool attachment_is_supported_image(const char *mime, const char *filename) {
    if (mime && *mime) {
        if (g_ascii_strncasecmp(mime, "image/", 6) != 0) {
            return false;
        }
        if (strstr(mime, "svg")) {
            return false; // avoid storing active SVG content
        }
    }
    const char *ext = filename ? strrchr(filename, '.') : NULL;
    if (!ext || !ext[1]) {
        return mime && g_ascii_strncasecmp(mime, "image/", 6) == 0;
    }
    static const char *const ok[] = {".png", ".jpg", ".jpeg", ".gif", ".webp", ".bmp"};
    for (size_t i = 0; i < G_N_ELEMENTS(ok); i++) {
        if (g_ascii_strcasecmp(ext, ok[i]) == 0) {
            return true;
        }
    }
    return false;
}

static char *run_git_cmd(const char *cwd, char *const argv[]) {
    g_autofree char *out = NULL;
    int status = 0;
    if (!g_spawn_sync(cwd, (char **)argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL,
                      NULL, NULL, &out, NULL, &status, NULL)) {
        return g_strdup("");
    }
    return out ? g_steal_pointer(&out) : g_strdup("");
}

// ---------- Endpoint Handlers ----------

#ifndef COLOSSEUM_SERVER_ONLY
static char *server_resolve_exe_path(void) {
#ifdef _WIN32
    wchar_t wbuf[4096];
    DWORD n = GetModuleFileNameW(NULL, wbuf, (DWORD)G_N_ELEMENTS(wbuf));
    if (n == 0 || n >= G_N_ELEMENTS(wbuf)) {
        return NULL;
    }
    return g_utf16_to_utf8((const gunichar2 *)wbuf, -1, NULL, NULL, NULL);
#elif defined(__APPLE__)
    uint32_t sz = 0;
    _NSGetExecutablePath(NULL, &sz);
    if (sz == 0) {
        return NULL;
    }
    g_autofree char *raw = g_malloc(sz + 1);
    if (_NSGetExecutablePath(raw, &sz) != 0) {
        return NULL;
    }
    char resolved[4096];
    if (realpath(raw, resolved)) {
        return g_strdup(resolved);
    }
    return g_strdup(raw);
#else
    char buf[4096];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0 || (size_t)n >= sizeof buf) {
        return NULL;
    }
    buf[n] = '\0';
    const char *del = " (deleted)";
    size_t dlen = strlen(del);
    size_t len = strlen(buf);
    while (len > dlen && g_str_has_suffix(buf, del)) {
        len -= dlen;
        buf[len] = '\0';
    }
    return *buf ? g_strdup(buf) : NULL;
#endif
}

static void server_add_web_candidate(GPtrArray *dirs, const char *dir) {
    if (!dir || !*dir) {
        return;
    }
    for (guint i = 0; i < dirs->len; i++) {
        if (g_str_equal(dirs->pdata[i], dir)) {
            return;
        }
    }
    g_ptr_array_add(dirs, g_strdup(dir));
}

// Locate the external Web UI directory. Search order:
//   1. --web-dir override (opts->web_dir)
//   2. COLOSSEUM_WEB_DIR environment variable
//   3. <install-root>/share/colosseum/web next to the executable
//   4. <exe-dir>/share/colosseum/web
//   5. <exe-dir>/web (portable layouts)
static GPtrArray *server_web_search_dirs(ColoServer *srv) {
    GPtrArray *dirs = g_ptr_array_new_with_free_func(g_free);
    if (srv && srv->web_dir && *srv->web_dir) {
        server_add_web_candidate(dirs, srv->web_dir);
    }
    const char *env_dir = g_getenv("COLOSSEUM_WEB_DIR");
    if (env_dir && *env_dir) {
        server_add_web_candidate(dirs, env_dir);
    }
    g_autofree char *exe = server_resolve_exe_path();
    if (exe && *exe) {
        g_autofree char *exe_dir = g_path_get_dirname(exe);
        g_autofree char *base = g_path_get_basename(exe_dir);
        if (g_ascii_strcasecmp(base, "bin") == 0) {
            g_autofree char *root = g_path_get_dirname(exe_dir);
            g_autofree char *share_web =
                g_build_filename(root, "share", "colosseum", "web", NULL);
            server_add_web_candidate(dirs, share_web);
        }
        g_autofree char *exe_share =
            g_build_filename(exe_dir, "share", "colosseum", "web", NULL);
        server_add_web_candidate(dirs, exe_share);
        g_autofree char *exe_web = g_build_filename(exe_dir, "web", NULL);
        server_add_web_candidate(dirs, exe_web);
    }
    return dirs;
}

static const char *mime_type_for_path(const char *path) {
    if (!path) {
        return "application/octet-stream";
    }
    const char *dot = strrchr(path, '.');
    if (!dot) {
        return "application/octet-stream";
    }
    if (g_ascii_strcasecmp(dot, ".html") == 0 || g_ascii_strcasecmp(dot, ".htm") == 0) {
        return "text/html; charset=utf-8";
    }
    if (g_ascii_strcasecmp(dot, ".css") == 0) {
        return "text/css; charset=utf-8";
    }
    if (g_ascii_strcasecmp(dot, ".js") == 0 || g_ascii_strcasecmp(dot, ".mjs") == 0) {
        return "application/javascript; charset=utf-8";
    }
    if (g_ascii_strcasecmp(dot, ".json") == 0 || g_ascii_strcasecmp(dot, ".map") == 0) {
        return "application/json; charset=utf-8";
    }
    if (g_ascii_strcasecmp(dot, ".svg") == 0) {
        return "image/svg+xml";
    }
    if (g_ascii_strcasecmp(dot, ".png") == 0) {
        return "image/png";
    }
    if (g_ascii_strcasecmp(dot, ".jpg") == 0 || g_ascii_strcasecmp(dot, ".jpeg") == 0) {
        return "image/jpeg";
    }
    if (g_ascii_strcasecmp(dot, ".webp") == 0) {
        return "image/webp";
    }
    if (g_ascii_strcasecmp(dot, ".gif") == 0) {
        return "image/gif";
    }
    if (g_ascii_strcasecmp(dot, ".ico") == 0) {
        return "image/x-icon";
    }
    if (g_ascii_strcasecmp(dot, ".woff2") == 0) {
        return "font/woff2";
    }
    if (g_ascii_strcasecmp(dot, ".woff") == 0) {
        return "font/woff";
    }
    if (g_ascii_strcasecmp(dot, ".ttf") == 0) {
        return "font/ttf";
    }
    if (g_ascii_strcasecmp(dot, ".otf") == 0) {
        return "font/otf";
    }
    if (g_ascii_strcasecmp(dot, ".txt") == 0 || g_ascii_strcasecmp(dot, ".md") == 0) {
        return "text/plain; charset=utf-8";
    }
    return "application/octet-stream";
}

static char *srv_compute_file_etag(const char *fpath) {
    GStatBuf st;
    if (fpath && g_stat(fpath, &st) == 0) {
        return g_strdup_printf("\"%" G_GINT64_FORMAT "-%" G_GINT64_FORMAT "\"",
                               (gint64)st.st_mtime, (gint64)st.st_size);
    }
    return NULL;
}

static bool srv_path_under_dir(const char *base_dir, const char *candidate) {
    g_autofree char *cbase = g_canonicalize_filename(base_dir, NULL);
    g_autofree char *ccand = g_canonicalize_filename(candidate, NULL);
    if (!cbase || !ccand) {
        return false;
    }
    size_t blen = strlen(cbase);
    while (blen > 1 && (cbase[blen - 1] == '/' || cbase[blen - 1] == '\\')) {
        cbase[--blen] = '\0';
    }
#ifdef _WIN32
    if (g_ascii_strncasecmp(cbase, ccand, blen) != 0) {
        return false;
    }
#else
    if (strncmp(cbase, ccand, blen) != 0) {
        return false;
    }
#endif
    return ccand[blen] == '/' || ccand[blen] == '\\';
}

static bool srv_has_symlink_chain(const char *base_dir, const char *rel_path) {
    if (g_file_test(base_dir, G_FILE_TEST_IS_SYMLINK)) {
        return true;
    }
    g_auto(GStrv) segs = g_strsplit(rel_path, "/", -1);
    g_autofree char *cur = g_strdup(base_dir);
    for (int i = 0; segs && segs[i]; i++) {
        g_autofree char *next = g_build_filename(cur, segs[i], NULL);
        if (g_file_test(next, G_FILE_TEST_IS_SYMLINK)) {
            return true;
        }
        g_free(cur);
        cur = g_steal_pointer(&next);
    }
    return false;
}

static char *server_load_disk_asset(ColoServer *srv, const char *asset_name, gsize *len_out,
                                    char **etag_out) {
    if (!web_mod_safe_rel_path(asset_name)) {
        return NULL;
    }
    g_autoptr(GPtrArray) dirs = server_web_search_dirs(srv);
    for (guint i = 0; i < dirs->len; i++) {
        const char *base = dirs->pdata[i];
        if (!base || !g_file_test(base, G_FILE_TEST_IS_DIR)) {
            continue;
        }
        if (srv_has_symlink_chain(base, asset_name)) {
            continue;
        }
        g_autofree char *fpath = g_build_filename(base, asset_name, NULL);
        if (!srv_path_under_dir(base, fpath) || !g_file_test(fpath, G_FILE_TEST_IS_REGULAR)) {
            continue;
        }
        g_autofree char *data = NULL;
        gsize len = 0;
        if (!g_file_get_contents(fpath, &data, &len, NULL)) {
            continue;
        }
        if (etag_out) {
            *etag_out = srv_compute_file_etag(fpath);
        }
        if (len_out) {
            *len_out = len;
        }
        return g_steal_pointer(&data);
    }
    return NULL;
}
#endif

static void handle_static(ColoServer *srv, srv_sock_t fd, const HttpReq *req) {
#ifdef COLOSSEUM_SERVER_ONLY
    (void)req;
#else
    const char *path = req->path;
#endif
    if (srv->api_only) {
        g_mutex_lock(&srv->lock);
        const char *aactive =
            (srv->prof && srv->prof->active_agent && *srv->prof->active_agent)
                ? srv->prof->active_agent
                : "coding";
        const char *aname = (srv->prof && srv->prof->agent_name) ? srv->prof->agent_name : "";
        bool auth_req = (srv->auth_token && *srv->auth_token);
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "name");
        json_builder_add_string_value(b,
#ifdef COLOSSEUM_SERVER_ONLY
                                      "Colosseum Server (headless API)"
#else
                                      "Colosseum Harness Backend API"
#endif
        );
        json_builder_set_member_name(b, "version");
        json_builder_add_string_value(b, COLOSSEUM_VERSION);
        json_builder_set_member_name(b, "server_only");
        json_builder_add_boolean_value(b,
#ifdef COLOSSEUM_SERVER_ONLY
                                       TRUE
#else
                                       FALSE
#endif
        );
        json_builder_set_member_name(b, "mode");
        json_builder_add_string_value(b, "api-only");
        json_builder_set_member_name(b, "agent");
        json_builder_add_string_value(b, aactive);
        if (*aname) {
            json_builder_set_member_name(b, "agent_name");
            json_builder_add_string_value(b, aname);
        }
        bool no_ws = server_no_workspace_locked(srv);
        json_builder_set_member_name(b, "no_workspace");
        json_builder_add_boolean_value(b, no_ws);
        json_builder_set_member_name(b, "max_sessions");
        json_builder_add_int_value(b, srv->max_concurrent_sessions);
        json_builder_set_member_name(b, "auth_required");
        json_builder_add_boolean_value(b, auth_req);
        json_builder_set_member_name(b, "endpoints");
        json_builder_begin_array(b);
        const char *eps[] = {"/api/health",   "/api/status",   "/api/config",   "/api/profile",
                             "/api/providers","/api/models",
#ifndef COLOSSEUM_SERVER_ONLY
                             "/api/themes",   "/api/web-mods",
#endif
                             "/api/packs",
                             "/api/agents", "/api/skills",   "/api/subagents","/api/prompt",
                             "/api/sessions", "/api/sessions/reset", "/api/btw",
                             "/api/workspace/files", "/api/attachments", "/api/look-image",
                             "/api/events",   "/api/event",    "/api/pool/sessions", "/api/run",
                             "/api/tool-calls/:id"};
        for (size_t i = 0; i < G_N_ELEMENTS(eps); i++) {
            if (no_ws && (g_str_equal(eps[i], "/api/workspace/files") ||
                          g_str_equal(eps[i], "/api/attachments") ||
                          g_str_equal(eps[i], "/api/look-image"))) {
                continue;
            }
            json_builder_add_string_value(b, eps[i]);
        }
        json_builder_end_array(b);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        g_mutex_unlock(&srv->lock);
        send_json(srv, fd, 200, js);
        return;
    }

#ifndef COLOSSEUM_SERVER_ONLY
    if (g_str_has_prefix(path, "/mods/")) {
        if (srv->no_web_mods) {
            send_json_error(srv, fd, 403, "Web UI mods are disabled (--no-web-mods)");
            return;
        }
        const char *rest = path + strlen("/mods/");
        const char *slash = strchr(rest, '/');
        if (!slash || slash == rest || !slash[1]) {
            send_json_error(srv, fd, 404, "Not found");
            return;
        }
        g_autofree char *mod_id = srv_url_decode(rest, (size_t)(slash - rest));
        g_autofree char *rel_raw = srv_url_decode(slash + 1, strlen(slash + 1));
        if (!web_mod_valid_id(mod_id) || !web_mod_safe_rel_path(rel_raw)) {
            send_json_error(srv, fd, 400, "Invalid mod asset path");
            return;
        }
        char rerr[256] = {0};
        g_autofree char *full = web_mods_resolve_asset(mod_id, rel_raw, rerr, sizeof rerr);
        if (!full) {
            send_json_error(srv, fd, 404, rerr[0] ? rerr : "Mod asset not found");
            return;
        }
        g_autofree char *data = NULL;
        gsize dlen = 0;
        if (!g_file_get_contents(full, &data, &dlen, NULL)) {
            send_json_error(srv, fd, 404, "Mod asset not readable");
            return;
        }
        g_autofree char *etag = srv_compute_file_etag(full);
        const char *ctype_mod = mime_type_for_path(rel_raw);
        const char *inm_mod = req->headers ? g_hash_table_lookup(req->headers, "if-none-match") : NULL;
        if (inm_mod && etag && *etag && strstr(inm_mod, etag) != NULL) {
            send_response_etag(srv, fd, 304, ctype_mod, etag, NULL, 0);
            return;
        }
        send_response_etag(srv, fd, 200, ctype_mod, etag, data, dlen);
        return;
    }

    const char *asset_name = NULL;
    g_autofree char *dynamic_asset = NULL;
    const char *ctype = "text/plain; charset=utf-8";
    const unsigned char *embedded = NULL;
    size_t embedded_size = 0;
    const char *embedded_etag = NULL;

    if (g_str_equal(path, "/") || g_str_equal(path, "/index.html")) {
        asset_name = "index.html";
        ctype = "text/html; charset=utf-8";
        embedded = web_index_html_data;
        embedded_size = web_index_html_size;
        embedded_etag = web_index_html_etag;
    } else if (g_str_equal(path, "/styles.css")) {
        asset_name = "styles.css";
        ctype = "text/css; charset=utf-8";
        embedded = web_styles_css_data;
        embedded_size = web_styles_css_size;
        embedded_etag = web_styles_css_etag;
    } else if (g_str_equal(path, "/app.js")) {
        asset_name = "app.js";
        ctype = "application/javascript; charset=utf-8";
        embedded = web_app_js_data;
        embedded_size = web_app_js_size;
        embedded_etag = web_app_js_etag;
    } else if (g_str_equal(path, "/mark.svg") || g_str_equal(path, "/favicon.svg")) {
        asset_name = "mark.svg";
        ctype = "image/svg+xml";
        embedded = web_mark_svg_data;
        embedded_size = web_mark_svg_size;
        embedded_etag = web_mark_svg_etag;
    } else if (path && path[0] == '/' && path[1]) {
        dynamic_asset = srv_url_decode(path + 1, strlen(path + 1));
        if (!web_mod_safe_rel_path(dynamic_asset)) {
            send_json_error(srv, fd, 404, "Not found");
            return;
        }
        asset_name = dynamic_asset;
        ctype = mime_type_for_path(dynamic_asset);
    } else {
        send_json_error(srv, fd, 404, "Not found");
        return;
    }

    gsize dlen = 0;
    g_autofree char *disk_etag = NULL;
    g_autofree char *disk = server_load_disk_asset(srv, asset_name, &dlen, &disk_etag);
    if (disk) {
        const char *dinm = req->headers ? g_hash_table_lookup(req->headers, "if-none-match") : NULL;
        if (dinm && disk_etag && *disk_etag && strstr(dinm, disk_etag) != NULL) {
            send_response_etag(srv, fd, 304, ctype, disk_etag, NULL, 0);
            return;
        }
        send_response_etag(srv, fd, 200, ctype, disk_etag, disk, dlen);
        return;
    }
    if (!embedded || embedded_size == 0) {
        send_json_error(srv, fd, 404, "Not found");
        return;
    }
    const char *inm = req->headers ? g_hash_table_lookup(req->headers, "if-none-match") : NULL;
    if (inm && embedded_etag && *embedded_etag && strstr(inm, embedded_etag) != NULL) {
        send_response_etag(srv, fd, 304, ctype, embedded_etag, NULL, 0);
        return;
    }
    send_response_etag(srv, fd, 200, ctype, embedded_etag, embedded, embedded_size);
#else
    send_json_error(srv, fd, 404, "Not found");
#endif
}

static void handle_sse(ColoServer *srv, srv_sock_t fd, int session_filter) {
    g_autoptr(GString) hdr = g_string_new(NULL);
    g_string_append(hdr,
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Type: text/event-stream\r\n"
                    "Cache-Control: no-cache\r\n"
                    "Connection: keep-alive\r\n");
    append_cors_header(hdr, srv, false);
    g_string_append(hdr, "\r\n");
    if (!sock_send_all(fd, hdr->str, hdr->len)) {
        return;
    }
    const char *hello = "event: connected\ndata: {\"ok\":true}\n\n";
    if (!sock_send_all(fd, hello, strlen(hello))) {
        return;
    }

    SseClient *client = g_new0(SseClient, 1);
    g_mutex_init(&client->lock);
    g_cond_init(&client->cond);
    client->queue = g_ptr_array_new_with_free_func(g_free);
    client->session_filter = session_filter;

    g_mutex_lock(&srv->lock);
    g_ptr_array_add(srv->sse_clients, client);
    g_mutex_unlock(&srv->lock);

    while (!g_atomic_int_get(&srv->stop_flag)) {
        g_autoptr(GPtrArray) batch = NULL;
        g_mutex_lock(&client->lock);
        if (!client->closed && client->queue->len == 0) {
            g_cond_wait_until(&client->cond, &client->lock, g_get_monotonic_time() + 15000000);
        }
        if (client->closed) {
            g_mutex_unlock(&client->lock);
            break;
        }
        if (client->queue->len > 0) {
            batch = g_ptr_array_new_with_free_func(g_free);
            for (guint i = 0; i < client->queue->len; i++) {
                g_ptr_array_add(batch, g_steal_pointer(&client->queue->pdata[i]));
            }
            g_ptr_array_set_size(client->queue, 0);
        }
        g_mutex_unlock(&client->lock);

        if (batch) {
            bool ok = true;
            for (guint i = 0; i < batch->len; i++) {
                const char *frame = batch->pdata[i];
                if (!sock_send_all(fd, frame, strlen(frame))) {
                    ok = false;
                    break;
                }
            }
            if (!ok) {
                break;
            }
        } else {
            const char *ping = "event: ping\ndata: {}\n\n";
            if (!sock_send_all(fd, ping, strlen(ping))) {
                break;
            }
        }
    }

    g_mutex_lock(&srv->lock);
    g_ptr_array_remove(srv->sse_clients, client);
    g_mutex_unlock(&srv->lock);
    sse_client_free(client);
}

static bool const_time_str_eq(const char *a, const char *b) {
    if (!a || !b) {
        return false;
    }
    size_t la = strlen(a), lb = strlen(b);
    if (la != lb || la == 0) {
        return false;
    }
    unsigned char diff = 0;
    for (size_t i = 0; i < la; i++) {
        diff |= (unsigned char)(a[i] ^ b[i]);
    }
    return diff == 0;
}

static bool token_matches_list(const char *configured, const char *candidate) {
    if (!configured || !*configured || !candidate || !*candidate) {
        return false;
    }
    // Support single key or comma-separated list of access keys ("key1,key2,...").
    const char *p = configured;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',') {
            p++;
        }
        if (!*p) {
            break;
        }
        const char *end = p;
        while (*end && *end != ',') {
            end++;
        }
        const char *trim = end;
        while (trim > p && (trim[-1] == ' ' || trim[-1] == '\t')) {
            trim--;
        }
        if (trim > p) {
            g_autofree char *tok = g_strndup(p, (size_t)(trim - p));
            if (const_time_str_eq(tok, candidate)) {
                return true;
            }
        }
        p = end;
    }
    return false;
}

static bool check_origin(const ColoServer *srv, const HttpReq *req) {
    if (!srv || !req || !req->headers) {
        return true;
    }
    const char *m = req->method;
    bool is_mut = g_str_equal(m, "POST") || g_str_equal(m, "PATCH") || g_str_equal(m, "PUT") ||
                  g_str_equal(m, "DELETE");
    if (!is_mut) {
        return true;
    }
    if ((srv->auth_token && *srv->auth_token) || (srv->cors_origin && *srv->cors_origin)) {
        return true;
    }
    const char *origin = g_hash_table_lookup(req->headers, "origin");
    if (!origin || !*origin) {
        return true;
    }
    g_autofree char *o_low = g_ascii_strdown(origin, -1);
    g_strstrip(o_low);
    g_autofree char *a_local = g_strdup_printf("http://localhost:%d", srv->port);
    g_autofree char *a_v4 = g_strdup_printf("http://127.0.0.1:%d", srv->port);
    g_autofree char *a_v6 = g_strdup_printf("http://[::1]:%d", srv->port);
    if (g_str_equal(o_low, a_local) || g_str_equal(o_low, a_v4) || g_str_equal(o_low, a_v6)) {
        return true;
    }
    if (srv->host && *srv->host && !g_str_equal(srv->host, "0.0.0.0") &&
        !g_str_equal(srv->host, "::") && !g_str_equal(srv->host, "*")) {
        g_autofree char *a_host = strchr(srv->host, ':')
                                      ? g_strdup_printf("http://[%s]:%d", srv->host, srv->port)
                                      : g_strdup_printf("http://%s:%d", srv->host, srv->port);
        if (g_ascii_strcasecmp(o_low, a_host) == 0) {
            return true;
        }
    }
    return false;
}

static bool check_auth(ColoServer *srv, const HttpReq *req) {
    if (!srv->auth_token || !*srv->auth_token) {
        return true;
    }
    const char *auth = g_hash_table_lookup(req->headers, "authorization");
    if (auth && g_str_has_prefix(auth, "Bearer ")) {
        if (token_matches_list(srv->auth_token, auth + 7)) {
            return true;
        }
    }
    const char *apikey = g_hash_table_lookup(req->headers, "x-api-key");
    if (apikey && token_matches_list(srv->auth_token, apikey)) {
        return true;
    }
    if (req->query && *req->query) {
        g_autofree char *qtok = srv_query_param(req->query, "token");
        if (qtok && token_matches_list(srv->auth_token, qtok)) {
            return true;
        }
        g_autofree char *qkey = srv_query_param(req->query, "api_key");
        if (qkey && token_matches_list(srv->auth_token, qkey)) {
            return true;
        }
    }
    return false;
}

static char *build_update_json_locked(ColoServer *srv) {
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "ok");
    json_builder_add_boolean_value(b, TRUE);
    json_builder_set_member_name(b, "state");
    json_builder_add_string_value(b, updater_state_name(srv->update.state));
    json_builder_set_member_name(b, "current_version");
    json_builder_add_string_value(b, srv->update.current_version ? srv->update.current_version
                                                                 : COLOSSEUM_VERSION);
    json_builder_set_member_name(b, "latest_version");
    json_builder_add_string_value(b, srv->update.latest_version ? srv->update.latest_version : "");
    json_builder_set_member_name(b, "tag_name");
    json_builder_add_string_value(b, srv->update.tag_name ? srv->update.tag_name : "");
    json_builder_set_member_name(b, "release_notes");
    json_builder_add_string_value(b, srv->update.release_notes ? srv->update.release_notes : "");
    json_builder_set_member_name(b, "release_url");
    json_builder_add_string_value(b, srv->update.release_url ? srv->update.release_url : "");
    json_builder_set_member_name(b, "asset_name");
    json_builder_add_string_value(b, srv->update.asset_name ? srv->update.asset_name : "");
    json_builder_set_member_name(b, "can_auto_update");
    json_builder_add_boolean_value(b, srv->update.asset_url && *srv->update.asset_url);
    json_builder_set_member_name(b, "progress_pct");
    json_builder_add_int_value(b, srv->update.progress_pct);
    json_builder_set_member_name(b, "message");
    json_builder_add_string_value(b, srv->update.message ? srv->update.message : "");
    json_builder_set_member_name(b, "dismissed");
    json_builder_add_boolean_value(b, srv->update.dismissed);
    json_builder_set_member_name(b, "busy");
    json_builder_add_boolean_value(b, srv->update_busy);
    json_builder_end_object(b);
    return json_build_to_string(b);
}

static void broadcast_update_locked(ColoServer *srv) {
    g_autofree char *js = build_update_json_locked(srv);
    broadcast_sse_locked(srv, 0, "update", js);
}

static gpointer srv_update_check_thread(gpointer data) {
    ColoServer *srv = data;
    UpdateStatus res = {0};
    g_autofree char *err = NULL;
    updater_check_sync(&res, &err);

    g_mutex_lock(&srv->lock);
    bool was_dismissed =
        srv->update.dismissed && srv->update.latest_version && res.latest_version &&
        g_str_equal(srv->update.latest_version, res.latest_version);
    update_status_clear(&srv->update);
    srv->update = res;
    srv->update.dismissed = was_dismissed;
    srv->update_busy = false;
    broadcast_update_locked(srv);
    g_mutex_unlock(&srv->lock);
    return NULL;
}

static void srv_update_progress_cb(UpdateState state, int pct, const char *msg, void *userdata) {
    ColoServer *srv = userdata;
    g_mutex_lock(&srv->lock);
    srv->update.state = state;
    srv->update.progress_pct = pct;
    g_free(srv->update.message);
    srv->update.message = g_strdup(msg ? msg : "");
    broadcast_update_locked(srv);
    g_mutex_unlock(&srv->lock);
}

static gpointer srv_update_apply_thread(gpointer data) {
    ColoServer *srv = data;
    g_mutex_lock(&srv->lock);
    UpdateStatus *snap = update_status_copy(&srv->update);
    g_mutex_unlock(&srv->lock);

    g_autofree char *stage_dir = NULL;
    g_autofree char *err = NULL;
    bool ok = updater_prepare_sync(snap, srv_update_progress_cb, srv, &stage_dir, &err);
    update_status_free(snap);

    g_mutex_lock(&srv->lock);
    if (!ok) {
        srv->update.state = UPDATE_ERROR;
        srv->update.progress_pct = 0;
        g_free(srv->update.message);
        srv->update.message = g_strdup(err ? err : "Update failed");
        srv->update_busy = false;
        broadcast_update_locked(srv);
        g_mutex_unlock(&srv->lock);
        return NULL;
    }
    srv->update.state = UPDATE_RESTARTING;
    srv->update.progress_pct = 100;
    g_free(srv->update.message);
    srv->update.message = g_strdup("Restarting Colosseum…");
    broadcast_update_locked(srv);
    g_mutex_unlock(&srv->lock);

    // Give SSE clients a brief moment to receive the restarting event before closing sockets.
    g_usleep(350000);
    updater_request_restart(stage_dir, true, false);
    colo_server_stop(srv);
    return NULL;
}

static void handle_api_status(ColoServer *srv, srv_sock_t fd) {
    g_mutex_lock(&srv->lock);
    // Kick off a one-shot /models metadata probe so the WebUI learns context_length promptly.
    llm_probe_model_context_async(srv->cfg);
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "ok");
    json_builder_add_boolean_value(b, TRUE);
    json_builder_set_member_name(b, "version");
    json_builder_add_string_value(b, COLOSSEUM_VERSION);
    json_builder_set_member_name(b, "boot_id");
    json_builder_add_string_value(b, srv->boot_id ? srv->boot_id : "");
    bool no_ws = server_no_workspace_locked(srv);
    json_builder_set_member_name(b, "root");
    json_builder_add_string_value(b, no_ws ? "" : (srv->session->path ? srv->session->path : "."));
    json_builder_set_member_name(b, "session_id");
    json_builder_add_int_value(b, srv->session->id);
    json_builder_set_member_name(b, "busy");
    json_builder_add_boolean_value(b, srv->busy);
    json_builder_set_member_name(b, "no_workspace");
    json_builder_add_boolean_value(b, no_ws);
    json_builder_set_member_name(b, "pool_sessions");
    json_builder_add_int_value(b, (gint64)server_pool_count(srv));
    json_builder_set_member_name(b, "max_sessions");
    json_builder_add_int_value(b, srv->max_concurrent_sessions);
    json_builder_set_member_name(b, "connected");
    json_builder_add_boolean_value(b, config_is_connected(srv->cfg));
    json_builder_set_member_name(b, "live_status");
    json_builder_add_string_value(b, srv->live_status ? srv->live_status : "");
    json_builder_set_member_name(b, "step_seq");
    json_builder_add_int_value(b, srv->step_seq);
    if (srv->last_turn_error && *srv->last_turn_error) {
        json_builder_set_member_name(b, "last_error");
        json_builder_add_string_value(b, srv->last_turn_error);
    }
    json_builder_set_member_name(b, "provider_id");
    json_builder_add_string_value(b, srv->cfg->active_provider ? srv->cfg->active_provider : "");
    json_builder_set_member_name(b, "provider_kind");
    json_builder_add_string_value(b, srv->cfg->provider_kind ? srv->cfg->provider_kind : "openai");
    ProviderConfig *ap = config_active_provider(srv->cfg);
    json_builder_set_member_name(b, "provider_name");
    json_builder_add_string_value(b, ap && ap->name ? ap->name : "");
    json_builder_set_member_name(b, "base_url");
    json_builder_add_string_value(b, srv->cfg->base_url ? srv->cfg->base_url : "");
    json_builder_set_member_name(b, "model");
    json_builder_add_string_value(b, srv->cfg->model ? srv->cfg->model : "");
    json_builder_set_member_name(b, "gladius_available");
    json_builder_add_boolean_value(b, gladius_is_available(srv->cfg));
    json_builder_set_member_name(b, "model_explore");
    json_builder_add_string_value(b, srv->cfg->model_explore ? srv->cfg->model_explore : "");
    json_builder_set_member_name(b, "model_work");
    json_builder_add_string_value(b, srv->cfg->model_work ? srv->cfg->model_work : "");
    json_builder_set_member_name(b, "model_review");
    json_builder_add_string_value(b, srv->cfg->model_review ? srv->cfg->model_review : "");
    json_builder_set_member_name(b, "model_title");
    json_builder_add_string_value(b, srv->cfg->model_title ? srv->cfg->model_title : "");
    json_builder_set_member_name(b, "effort");
    json_builder_add_string_value(b, srv->cfg->effort ? srv->cfg->effort : "medium");
    json_builder_set_member_name(b, "effort_levels");
    json_builder_begin_array(b);
    {
        g_autoptr(GPtrArray) elevels = llm_supported_effort_levels(srv->cfg);
        for (guint i = 0; elevels && i < elevels->len; i++) {
            json_builder_add_string_value(b, elevels->pdata[i]);
        }
    }
    json_builder_end_array(b);
    json_builder_set_member_name(b, "user_agent");
    json_builder_add_string_value(b, srv->cfg->user_agent ? srv->cfg->user_agent : "");
    const char *eff_ua = config_effective_user_agent(srv->cfg);
    json_builder_set_member_name(b, "effective_user_agent");
    json_builder_add_string_value(b, eff_ua ? eff_ua : "");
    bool cw_auto = true;
    int eff_cw = llm_effective_context_window(srv->cfg, &cw_auto);
    json_builder_set_member_name(b, "context_window");
    json_builder_add_int_value(b, srv->cfg->context_window_manual ? srv->cfg->context_window : 0);
    json_builder_set_member_name(b, "context_window_auto");
    json_builder_add_boolean_value(b, cw_auto);
    json_builder_set_member_name(b, "effective_context_window");
    json_builder_add_int_value(b, eff_cw);
    json_builder_set_member_name(b, "show_reasoning");
    json_builder_add_boolean_value(b, srv->cfg->show_reasoning);
    json_builder_set_member_name(b, "memo_protocol");
    json_builder_add_boolean_value(b, srv->cfg->memo_protocol);
    json_builder_set_member_name(b, "auto_title");
    json_builder_add_boolean_value(b, srv->cfg->auto_title);
#ifndef COLOSSEUM_SERVER_ONLY
    json_builder_set_member_name(b, "theme");
    json_add_theme_obj(b, srv->active_theme);
#endif
    json_builder_set_member_name(b, "profile");
    json_add_profile_obj(b, srv->prof);
    json_builder_set_member_name(b, "stats");
    json_add_stats_obj(b, &srv->agent->stats);
    json_builder_set_member_name(b, "queue_len");
    json_builder_add_int_value(b, (gint64)agent_queue_len(srv->agent));
    g_autofree char *qtxt = agent_queue_peek_grouped(srv->agent);
    json_builder_set_member_name(b, "queued_text");
    json_builder_add_string_value(b, qtxt ? qtxt : "");
    if (srv->pending_ask_id > 0) {
        json_builder_set_member_name(b, "pending_ask");
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "id");
        json_builder_add_int_value(b, srv->pending_ask_id);
        json_builder_set_member_name(b, "question");
        json_builder_add_string_value(b, srv->pending_ask_question ? srv->pending_ask_question : "");
        json_builder_set_member_name(b, "body");
        json_builder_add_string_value(b, srv->pending_ask_body ? srv->pending_ask_body : "");
        json_builder_end_object(b);
    }
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    g_mutex_unlock(&srv->lock);
    send_json(srv, fd, 200, js);
}

typedef struct {
    ColoServer *srv;
    srv_sock_t fd;
    bool client_gone;
    GString *content;
} BtwCtx;

static void btw_send_event(BtwCtx *ctx, const char *event, const char *member, const char *value) {
    if (!ctx || ctx->client_gone) {
        return;
    }
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, member ? member : "text");
    json_builder_add_string_value(b, value ? value : "");
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    g_autofree char *frame = g_strdup_printf("event: %s\ndata: %s\n\n", event, js);
    if (!sock_send_all(ctx->fd, frame, strlen(frame))) {
        ctx->client_gone = true;
    }
}

static void btw_on_status(const char *status, void *userdata) {
    BtwCtx *ctx = userdata;
    if (status && *status) {
        btw_send_event(ctx, "btw_status", "status", status);
    }
}

static void btw_on_content(const char *delta, size_t len, void *userdata) {
    BtwCtx *ctx = userdata;
    if (!delta || !len || !ctx) {
        return;
    }
    g_string_append_len(ctx->content, delta, (gssize)len);
    g_autofree char *chunk = g_strndup(delta, len);
    btw_send_event(ctx, "btw_delta", "text", chunk);
}

static bool btw_should_cancel(void *userdata) {
    BtwCtx *ctx = userdata;
    return !ctx || ctx->client_gone ||
           (ctx->srv && g_atomic_int_get(&ctx->srv->stop_flag));
}

static void btw_append_context_block(GString *out, const char *role, const char *body,
                                     int max_chars, int *used_tokens, int budget_tokens,
                                     bool *truncated) {
    if (!body || !*body) {
        return;
    }
    g_autofree char *cut = max_chars > 0 ? g_strndup(body, (size_t)max_chars) : g_strdup(body);
    g_autofree char *block = g_strdup_printf("%s:\n%s\n\n", role, cut);
    int t = llm_estimate_tokens(block);
    if (*used_tokens + t > budget_tokens) {
        *truncated = true;
        return;
    }
    g_string_prepend(out, block);
    *used_tokens += t;
}

static void handle_api_btw(ColoServer *srv, srv_sock_t fd, const HttpReq *req) {
    JsonParser *parser = NULL;
    JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
    const char *question = obj ? jstr(obj, "question") : NULL;
    if (!question || !*question) {
        g_clear_object(&parser);
        send_json_error(srv, fd, 400, "Missing 'question'");
        return;
    }

    // Snapshot the provider config (the main agent may be running concurrently).
    g_mutex_lock(&srv->lock);
    if (!config_is_connected(srv->cfg)) {
        g_mutex_unlock(&srv->lock);
        g_clear_object(&parser);
        send_json_error(srv, fd, 400, "No LLM provider/model configured yet");
        return;
    }
    ColoConfig run_cfg = {0};
    run_cfg.provider_kind = g_strdup(srv->cfg->provider_kind);
    run_cfg.base_url = g_strdup(srv->cfg->base_url);
    run_cfg.api_key = g_strdup(srv->cfg->api_key);
    run_cfg.model = g_strdup(srv->cfg->model);
    run_cfg.gladius_bin = g_strdup(srv->cfg->gladius_bin);
    run_cfg.gladius_account = g_strdup(srv->cfg->gladius_account);
    run_cfg.gladius_auto_start = srv->cfg->gladius_auto_start;
    const char *btw_ua = config_effective_user_agent(srv->cfg);
    run_cfg.user_agent = g_strdup(btw_ua ? btw_ua : "");
    run_cfg.effort = g_strdup(srv->cfg->effort ? srv->cfg->effort : "medium");
    run_cfg.context_window = srv->cfg->context_window;
    run_cfg.context_window_manual = srv->cfg->context_window_manual;
    run_cfg.max_tokens = srv->cfg->max_tokens > 0 ? MIN(srv->cfg->max_tokens, 4096) : 4096;
    run_cfg.use_primer = false;
    run_cfg.memo_protocol = false;
    run_cfg.active_provider = g_strdup("");
    ProviderConfig *ap = config_active_provider(srv->cfg);
    g_autofree char *prov_label =
        g_strdup(ap && ap->name ? ap->name : (srv->cfg->provider_kind ? srv->cfg->provider_kind : ""));
    g_autofree char *model_label = g_strdup(run_cfg.model ? run_cfg.model : "");
    int win = llm_effective_context_window(&run_cfg, NULL);
    g_mutex_unlock(&srv->lock);

    g_autoptr(GPtrArray) events = session_events(srv->session, 400);
    g_autoptr(GHashTable) model_texts = session_model_texts(events);
    g_autofree char *todo = session_latest(srv->session, "todo");

    int budget = CLAMP((int)((gint64)win * 55 / 100), 3000, 80000);
    int question_tokens = llm_estimate_tokens(question);
    int history_tokens = 0;
    g_autoptr(GString) btw_history = g_string_new(NULL);
    if (obj && json_object_has_member(obj, "history") &&
        !json_object_get_null_member(obj, "history")) {
        JsonNode *hn = json_object_get_member(obj, "history");
        if (JSON_NODE_HOLDS_ARRAY(hn)) {
            JsonArray *arr = json_node_get_array(hn);
            guint n = json_array_get_length(arr);
            for (guint i = n; i > 0; i--) {
                JsonNode *el = json_array_get_element(arr, i - 1);
                if (!el || !JSON_NODE_HOLDS_OBJECT(el)) {
                    continue;
                }
                JsonObject *ho = json_node_get_object(el);
                const char *role = jstr(ho, "role");
                const char *text = jstr(ho, "content");
                if (!role) {
                    role = jstr(ho, "text");
                    text = NULL;
                }
                if (!text || !*text) {
                    text = jstr(ho, "text");
                }
                if (!text || !*text) {
                    continue;
                }
                g_autofree char *cut = g_strndup(text, 6000);
                g_autofree char *block =
                    g_strdup_printf("%s: %s\n\n", role && *role ? role : "user", cut);
                int t = llm_estimate_tokens(block);
                if (history_tokens + t + question_tokens > budget / 3) {
                    break;
                }
                g_string_prepend(btw_history, block);
                history_tokens += t;
            }
        }
    }

    int context_budget = MAX(800, budget - question_tokens - history_tokens - 800);
    int used = 0;
    bool truncated = false;
    g_autoptr(GString) context = g_string_new(NULL);
    if (todo && *todo) {
        btw_append_context_block(context, "CURRENT TODO", todo, 2500, &used, context_budget,
                                 &truncated);
    }
    for (guint i = events->len; i > 0 && used < context_budget; i--) {
        const Event *e = events->pdata[i - 1];
        if (!e || !e->kind || !e->body || !*e->body) {
            continue;
        }
        const char *role = NULL;
        int max_chars = 2500;
        if (g_str_equal(e->kind, "user")) {
            role = "USER";
            max_chars = 5000;
        } else if (g_str_equal(e->kind, "say")) {
            role = "ASSISTANT";
            max_chars = 5000;
        } else if (g_str_equal(e->kind, "ask")) {
            role = "ASSISTANT QUESTION";
            max_chars = 2500;
        } else if (g_str_equal(e->kind, "compact")) {
            role = "COMPACTION NOTE";
            max_chars = 2500;
        } else if (g_str_equal(e->kind, "out") || g_str_equal(e->kind, "err")) {
            role = g_str_equal(e->kind, "err") ? "TOOL ERROR" : "TOOL RESULT";
            max_chars = 1200;
        } else {
            continue; // status/todo/memo/reasoning are noise for a side-channel Q&A
        }
        const char *body = e->body;
        if (g_str_equal(e->kind, "user")) {
            const char *mt = g_hash_table_lookup(model_texts, GINT_TO_POINTER(e->turn));
            if (mt && *mt) {
                body = mt;
            }
        }
        btw_append_context_block(context, role, body, max_chars, &used, context_budget,
                                 &truncated);
    }
    if (truncated) {
        g_string_prepend(context, "[Earlier session context omitted to fit the token budget.]\n\n");
    }

    g_autoptr(GString) prompt = g_string_new(NULL);
    g_string_append(prompt, "SESSION CONTEXT (read-only; newest material is at the end):\n");
    if (context->len) {
        g_string_append(prompt, context->str);
    } else {
        g_string_append(prompt, "(no transcript yet)\n");
    }
    if (btw_history->len) {
        g_string_append(prompt, "PRIOR BTW Q&A:\n");
        g_string_append(prompt, btw_history->str);
    }
    g_string_append_printf(prompt, "BTW QUESTION:\n%s", question);

    static const char *btw_system =
        "You are Colosseum BTW, a read-only side-channel assistant for a coding session. "
        "The user is asking a quick question while the main agent continues working. "
        "You have NO tools and MUST NOT emit Colosseum '&' protocol commands, tool calls, or "
        "modify anything. Use only the supplied session context. Answer the question directly, "
        "concisely, and accurately in the user's language. If the context is insufficient, say "
        "what is missing instead of guessing. Never claim you performed actions.";

    g_autoptr(GPtrArray) msgs = g_ptr_array_new_with_free_func(llm_message_free);
    g_ptr_array_add(msgs, llm_message_new("system", btw_system));
    g_ptr_array_add(msgs, llm_message_new("user", prompt->str));

    BtwCtx ctx = {
        .srv = srv,
        .fd = fd,
        .client_gone = false,
        .content = g_string_new(NULL),
    };
    g_autoptr(GString) hdr = g_string_new(NULL);
    g_string_append(hdr,
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Type: text/event-stream; charset=utf-8\r\n"
                    "Cache-Control: no-cache\r\n"
                    "X-Accel-Buffering: no\r\n");
    append_cors_header(hdr, srv, false);
    g_string_append(hdr, "Connection: close\r\n\r\n");
    if (!sock_send_all(fd, hdr->str, hdr->len)) {
        ctx.client_gone = true;
    } else {
        g_autoptr(JsonBuilder) sb = json_builder_new();
        json_builder_begin_object(sb);
        json_builder_set_member_name(sb, "provider");
        json_builder_add_string_value(sb, prov_label ? prov_label : "");
        json_builder_set_member_name(sb, "model");
        json_builder_add_string_value(sb, model_label ? model_label : "");
        json_builder_set_member_name(sb, "context_tokens_est");
        json_builder_add_int_value(sb, used + history_tokens + question_tokens);
        json_builder_set_member_name(sb, "context_omitted");
        json_builder_add_boolean_value(sb, truncated);
        json_builder_end_object(sb);
        g_autofree char *start_js = json_build_to_string(sb);
        g_autofree char *start_frame = g_strdup_printf("event: btw_start\ndata: %s\n\n", start_js);
        if (!sock_send_all(fd, start_frame, strlen(start_frame))) {
            ctx.client_gone = true;
        }
    }

    LlmCallbacks lcb = {
        .on_status = btw_on_status,
        .on_content = btw_on_content,
        .should_cancel = btw_should_cancel,
        .max_retries = 2,
        .userdata = &ctx,
    };
    LlmResponse *resp = ctx.client_gone ? NULL : llm_chat_stream(&run_cfg, msgs, NULL, &lcb);
    if (!ctx.client_gone) {
        if (!resp) {
            btw_send_event(&ctx, "btw_error", "error", "No response from provider");
        } else if (resp->cancelled) {
            // Client closed the modal; nothing to deliver.
        } else if (resp->error) {
            btw_send_event(&ctx, "btw_error", "error", resp->error);
        } else {
            const char *text = resp->content ? resp->content : ctx.content->str;
            btw_send_event(&ctx, "btw_done", "text", text ? text : "");
        }
    }
    llm_response_free(resp);
    g_string_free(ctx.content, true);

    g_free(run_cfg.provider_kind);
    g_free(run_cfg.base_url);
    g_free(run_cfg.api_key);
    g_free(run_cfg.model);
    g_free(run_cfg.gladius_bin);
    g_free(run_cfg.gladius_account);
    g_free(run_cfg.user_agent);
    g_free(run_cfg.effort);
    g_free(run_cfg.active_provider);
    g_clear_object(&parser);
}

static void handle_api_session_detail(ColoServer *srv, srv_sock_t fd, int sid) {
    g_mutex_lock(&srv->lock);
    if (sid > 0 && sid != srv->session->id) {
        if (srv->busy) {
            g_mutex_unlock(&srv->lock);
            send_json_error(srv, fd, 409, "Cannot switch sessions while a turn is running");
            return;
        }
        if (!session_resume(srv->session, sid)) {
            g_autofree char *err = g_strdup(srv->session->error);
            g_mutex_unlock(&srv->lock);
            send_json_error(srv, fd, 404, err);
            return;
        }
        agent_reset(srv->agent);
        agent_rebuild_from_session(srv->agent);
        detect_pending_ask_locked(srv);
    }

    g_autofree char *title = session_title(srv->session);
    g_autofree char *todo = session_latest(srv->session, "todo");
    g_autoptr(GPtrArray) events = session_chat_ex(srv->session, 400, true);
    g_autoptr(GPtrArray) subs = agent_snapshot_subagents_full(srv->agent, srv->session);

    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "ok");
    json_builder_add_boolean_value(b, TRUE);
    json_builder_set_member_name(b, "id");
    json_builder_add_int_value(b, srv->session->id);
    json_builder_set_member_name(b, "title");
    json_builder_add_string_value(b, title ? title : "");
    json_builder_set_member_name(b, "busy");
    json_builder_add_boolean_value(b, srv->busy);
    json_builder_set_member_name(b, "step_seq");
    json_builder_add_int_value(b, srv->step_seq);
    json_builder_set_member_name(b, "redo_available");
    json_builder_add_boolean_value(b, session_redo_available(srv->session));
    json_builder_set_member_name(b, "live_status");
    json_builder_add_string_value(b, srv->live_status ? srv->live_status : "");
    json_builder_set_member_name(b, "stream_say");
    json_builder_add_string_value(b, srv->stream_say ? srv->stream_say : "");
    json_builder_set_member_name(b, "stream_reasoning");
    json_builder_add_string_value(b, srv->stream_reasoning ? srv->stream_reasoning : "");
    json_builder_set_member_name(b, "queue_len");
    json_builder_add_int_value(b, (gint64)agent_queue_len(srv->agent));
    g_autofree char *sess_qtxt = agent_queue_peek_grouped(srv->agent);
    json_builder_set_member_name(b, "queued_text");
    json_builder_add_string_value(b, sess_qtxt ? sess_qtxt : "");
    json_builder_set_member_name(b, "todo");
    json_builder_add_string_value(b, todo ? todo : "");
    json_builder_set_member_name(b, "stats");
    json_add_stats_obj(b, &srv->agent->stats);

    if (srv->pending_ask_id > 0) {
        json_builder_set_member_name(b, "pending_ask");
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "id");
        json_builder_add_int_value(b, srv->pending_ask_id);
        json_builder_set_member_name(b, "question");
        json_builder_add_string_value(b, srv->pending_ask_question ? srv->pending_ask_question : "");
        json_builder_set_member_name(b, "body");
        json_builder_add_string_value(b, srv->pending_ask_body ? srv->pending_ask_body : "");
        json_builder_end_object(b);
    }

    json_builder_set_member_name(b, "events");
    json_builder_begin_array(b);
    for (guint i = 0; events && i < events->len; i++) {
        const Event *e = events->pdata[i];
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "id");
        json_builder_add_int_value(b, e->id);
        json_builder_set_member_name(b, "turn");
        json_builder_add_int_value(b, e->turn);
        json_builder_set_member_name(b, "kind");
        json_builder_add_string_value(b, e->kind ? e->kind : "");
        json_builder_set_member_name(b, "body");
        json_builder_add_string_value(b, e->body ? e->body : "");
        json_builder_set_member_name(b, "elapsed_ms");
        json_builder_add_int_value(b, e->elapsed_us / 1000);
        if (e->cycle_us > 0) {
            json_builder_set_member_name(b, "cycle_ms");
            json_builder_add_int_value(b, e->cycle_us / 1000);
        }
        if (e->answer && *e->answer) {
            json_builder_set_member_name(b, "answer");
            json_builder_add_string_value(b, e->answer);
        }
        json_builder_end_object(b);
    }
    json_builder_end_array(b);

    json_builder_set_member_name(b, "subagents");
    json_add_subagents_array(b, subs);
    json_builder_end_object(b);

    g_autofree char *js = json_build_to_string(b);
    g_mutex_unlock(&srv->lock);
    send_json(srv, fd, 200, js);
}

static void handle_api_run(ColoServer *srv, srv_sock_t fd, const HttpReq *req) {
    JsonParser *parser = NULL;
    JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
    if (!obj) {
        send_json_error(srv, fd, 400, "Invalid JSON body");
        return;
    }
    const char *prompt = jstr(obj, "prompt");
    if (!prompt || !*prompt) {
        g_object_unref(parser);
        send_json_error(srv, fd, 400, "Missing 'prompt' field");
        return;
    }

    // Clone current config & profile safely under lock so stateless runs are isolated!
    g_mutex_lock(&srv->lock);
    bool no_ws = server_no_workspace_locked(srv);
    const char *root_override = jstr(obj, "root");
    if (no_ws && root_override && *root_override) {
        g_mutex_unlock(&srv->lock);
        g_object_unref(parser);
        send_json_error(srv, fd, 403, "Workspace root override is disabled (--no-workspace)");
        return;
    }
    ProtocolProfile *prof = profile_clone(srv->prof);
    if (no_ws && prof) {
        prof->no_workspace = true;
    }
    g_autofree char *root_path =
        g_strdup((root_override && *root_override) ? root_override : srv->session->path);
    ColoConfig *run_cfg = clone_server_config_locked(srv->cfg);
    g_mutex_unlock(&srv->lock);

    const char *m_ov = jstr(obj, "model");
    if (m_ov && *m_ov) {
        g_free(run_cfg->model);
        run_cfg->model = g_strdup(m_ov);
    }
    const char *ua_ov = jstr(obj, "user_agent");
    if (ua_ov) {
        config_set_user_agent(run_cfg, ua_ov);
    }
    if (json_object_has_member(obj, "context_window") &&
        !json_object_get_null_member(obj, "context_window")) {
        config_set_context_window(run_cfg, (int)jint(obj, "context_window", run_cfg->context_window));
    }
    const char *e_ov = jstr(obj, "effort");
    if (e_ov && *e_ov) {
        config_set_effort(run_cfg, e_ov);
    }
    const char *agent_ov = jstr(obj, "agent");
    if (agent_ov && *agent_ov) {
        if (!profile_set_agent(prof, agent_ov)) {
            g_autofree char *merr = g_strdup_printf("Unknown agent '%s'", agent_ov);
            profile_free(prof);
            config_free(run_cfg);
            g_object_unref(parser);
            send_json_error(srv, fd, 400, merr);
            return;
        }
        if (no_ws && prof) {
            prof->no_workspace = true;
            profile_set_pack_enabled(prof, "fs", false);
            profile_set_pack_enabled(prof, "exec", false);
        }
    }
    const char *sys_ov = jstr(obj, "system_prompt");
    if (sys_ov && *sys_ov) {
        bool rep_ov = jbool(obj, "replace_prompt", prof->replace_system_prompt);
        profile_set_system_prompt(prof, sys_ov, rep_ov);
    }
    const char *name_ov = jstr(obj, "name");
    const char *role_ov = jstr(obj, "role");
    profile_set_identity(prof, name_ov, role_ov);

    if (json_object_has_member(obj, "packs") && !json_object_get_null_member(obj, "packs")) {
        JsonNode *pn = json_object_get_member(obj, "packs");
        if (JSON_NODE_HOLDS_ARRAY(pn)) {
            JsonArray *arr = json_node_get_array(pn);
            guint n = json_array_get_length(arr);
            if (no_ws) {
                for (guint i = 0; i < n; i++) {
                    JsonNode *el = json_array_get_element(arr, i);
                    const char *pkname = (el && JSON_NODE_HOLDS_VALUE(el) &&
                                          json_node_get_value_type(el) == G_TYPE_STRING)
                                             ? json_node_get_string(el)
                                             : NULL;
                    if (pkname && (g_ascii_strcasecmp(pkname, "fs") == 0 ||
                                   g_ascii_strcasecmp(pkname, "exec") == 0)) {
                        profile_free(prof);
                        config_free(run_cfg);
                        g_object_unref(parser);
                        send_json_error(
                            srv, fd, 403,
                            "Packs 'fs' and 'exec' are disabled (--no-workspace)");
                        return;
                    }
                }
            }
            // Disable all first, then enable listed packs.
            for (guint i = 0; prof->packs && i < prof->packs->len; i++) {
                PackInfo *pk = prof->packs->pdata[i];
                profile_set_pack_enabled(prof, pk->name, false);
            }
            for (guint i = 0; i < n; i++) {
                JsonNode *el = json_array_get_element(arr, i);
                const char *pkname = (el && JSON_NODE_HOLDS_VALUE(el) &&
                                      json_node_get_value_type(el) == G_TYPE_STRING)
                                         ? json_node_get_string(el)
                                         : NULL;
                if (pkname && *pkname) {
                    profile_set_pack_enabled(prof, pkname, true);
                }
            }
        }
    }

    Session tmp_s;
    if (!session_open(&tmp_s, root_path, ":memory:")) {
        g_autofree char *err = g_strdup(tmp_s.error);
        session_close(&tmp_s);
        profile_free(prof);
        config_free(run_cfg);
        g_object_unref(parser);
        send_json_error(srv, fd, 400, err);
        return;
    }

    gint64 t0 = g_get_monotonic_time();
    Agent *ag = agent_new(&tmp_s, run_cfg, prof);
    srv_track_ephemeral_agent(srv, ag);
    SrvExtHookCtx run_hctx = {.srv = srv, .agent = ag, .session_key = NULL};
    agent_set_external_tool_hook(ag, srv_external_tool_hook, &run_hctx);
    session_note(&tmp_s, prompt);
    AgentCallbacks cb = {0};
    AgentOutcome out = agent_run_user(ag, prompt, &cb);
    srv_untrack_ephemeral_agent(srv, ag);
    gint64 elapsed_ms = (g_get_monotonic_time() - t0) / 1000;
    g_autofree char *say = session_latest(&tmp_s, "say");

    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "ok");
    json_builder_add_boolean_value(b, out == AGENT_DONE || out == AGENT_WAITING_ASK);
    json_builder_set_member_name(b, "outcome");
    json_builder_add_string_value(b, out == AGENT_DONE          ? "done"
                                     : out == AGENT_WAITING_ASK ? "ask"
                                     : out == AGENT_CANCELLED   ? "cancelled"
                                                                : "error");
    json_builder_set_member_name(b, "say");
    json_builder_add_string_value(b, say ? say : "");
    json_builder_set_member_name(b, "elapsed_ms");
    json_builder_add_int_value(b, elapsed_ms);
    if (out == AGENT_ERROR && ag->last_error) {
        json_builder_set_member_name(b, "error");
        json_builder_add_string_value(b, ag->last_error);
    }
    json_builder_set_member_name(b, "stats");
    json_add_stats_obj(b, &ag->stats);
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);

    agent_free(ag);
    session_close(&tmp_s);
    config_free(run_cfg);
    g_object_unref(parser);

    send_json(srv, fd, out == AGENT_ERROR ? 500 : 200, js);
}

#ifndef COLOSSEUM_SERVER_ONLY
static void srv_rm_tree_no_follow(const char *path) {
    if (!path || !*path) {
        return;
    }
    if (g_file_test(path, G_FILE_TEST_IS_DIR) && !g_file_test(path, G_FILE_TEST_IS_SYMLINK)) {
        GDir *d = g_dir_open(path, 0, NULL);
        if (d) {
            const char *fn;
            while ((fn = g_dir_read_name(d)) != NULL) {
                g_autofree char *child = g_build_filename(path, fn, NULL);
                srv_rm_tree_no_follow(child);
            }
            g_dir_close(d);
        }
        g_rmdir(path);
    } else {
        g_unlink(path);
    }
}

static void srv_sync_draft_to_sandbox(const char *sandbox_dir, const char *filename,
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
    bool as_agent;
    bool as_skill;
    bool prefer_ini;
    char *filename;
    char *code;
    char *sandbox_dir;
    bool has_draft;
    bool valid;
    char *validation_error;
    char *pack_name;
    bool detected_agent;
    GPtrArray *commands; // char*
    GPtrArray *skills;   // char*
    char *installed_summary;
    // Optional real-time SSE streaming for Web UI AI Lua Builder
    bool stream_sse;
    srv_sock_t fd;
    Agent *agent;
    gint64 t0;
    gint64 last_reason_emit_us;
    gint64 last_say_emit_us;
    size_t last_reason_len;
    size_t last_say_len;
    char *last_reason_text;
    char *last_say_text;
    int step_num;
    bool client_gone;
} PackBuilderCtx;

static void pack_builder_emit_sse(PackBuilderCtx *ctx, const char *event, const char *json) {
    if (!ctx || !ctx->stream_sse || ctx->client_gone || !event || !json) {
        return;
    }
    g_autoptr(GString) frame = g_string_new(NULL);
    g_string_append_printf(frame, "event: %s\n", event);
    const char *p = json;
    while (*p) {
        const char *nl = strchr(p, '\n');
        g_string_append(frame, "data: ");
        if (nl) {
            g_string_append_len(frame, p, (gssize)(nl - p));
            g_string_append_c(frame, '\n');
            p = nl + 1;
        } else {
            g_string_append(frame, p);
            g_string_append_c(frame, '\n');
            break;
        }
    }
    g_string_append_c(frame, '\n');
    if (!sock_send_all(ctx->fd, frame->str, frame->len)) {
        ctx->client_gone = true;
        if (ctx->agent) {
            agent_cancel(ctx->agent);
        }
    }
}

static void pack_builder_on_status(const char *status, void *ud) {
    PackBuilderCtx *ctx = ud;
    if (!ctx || !ctx->stream_sse || ctx->client_gone) {
        return;
    }
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "status");
    json_builder_add_string_value(b, status ? status : "");
    json_builder_set_member_name(b, "step");
    json_builder_add_int_value(b, ctx->step_num + 1);
    json_builder_set_member_name(b, "elapsed_ms");
    json_builder_add_int_value(b, (g_get_monotonic_time() - ctx->t0) / 1000);
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    pack_builder_emit_sse(ctx, "status", js);
}

static void pack_builder_emit_stream(PackBuilderCtx *ctx, const char *event, const char *text,
                                     gint64 *last_emit_us, size_t *last_len, char **last_text,
                                     bool include_step) {
    if (!ctx || !ctx->stream_sse || ctx->client_gone) {
        return;
    }
    size_t len = text ? strlen(text) : 0;
    if (len == 0) {
        if (*last_len > 0 || *last_text) {
            *last_len = 0;
            *last_emit_us = 0;
            g_clear_pointer(last_text, g_free);
            g_autoptr(JsonBuilder) rb = json_builder_new();
            json_builder_begin_object(rb);
            json_builder_set_member_name(rb, "text");
            json_builder_add_string_value(rb, "");
            if (include_step) {
                json_builder_set_member_name(rb, "step");
                json_builder_add_int_value(rb, ctx->step_num + 1);
            }
            json_builder_set_member_name(rb, "elapsed_ms");
            json_builder_add_int_value(rb, (g_get_monotonic_time() - ctx->t0) / 1000);
            json_builder_end_object(rb);
            g_autofree char *rjs = json_build_to_string(rb);
            pack_builder_emit_sse(ctx, event, rjs);
        }
        return;
    }
    if (len == *last_len && *last_text && strcmp(text, *last_text) == 0) {
        return;
    }
    gint64 now = g_get_monotonic_time();
    if (*last_emit_us > 0 && (now - *last_emit_us) < 100000) {
        return;
    }
    *last_emit_us = now;
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    if (*last_len > 0 && *last_text && len > *last_len &&
        strncmp(text, *last_text, *last_len) == 0) {
        json_builder_set_member_name(b, "delta");
        json_builder_add_string_value(b, text + *last_len);
    } else {
        json_builder_set_member_name(b, "text");
        json_builder_add_string_value(b, text);
    }
    g_free(*last_text);
    *last_text = g_strdup(text);
    *last_len = len;
    if (include_step) {
        json_builder_set_member_name(b, "step");
        json_builder_add_int_value(b, ctx->step_num + 1);
    }
    json_builder_set_member_name(b, "elapsed_ms");
    json_builder_add_int_value(b, (now - ctx->t0) / 1000);
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    pack_builder_emit_sse(ctx, event, js);
}

static void pack_builder_on_reasoning(const char *text, void *ud) {
    PackBuilderCtx *ctx = ud;
    if (!ctx) return;
    pack_builder_emit_stream(ctx, "reasoning", text, &ctx->last_reason_emit_us,
                             &ctx->last_reason_len, &ctx->last_reason_text, true);
}

static void pack_builder_on_say(const char *text, void *ud) {
    PackBuilderCtx *ctx = ud;
    if (!ctx) return;
    pack_builder_emit_stream(ctx, "say", text, &ctx->last_say_emit_us, &ctx->last_say_len,
                             &ctx->last_say_text, false);
}

static void pack_builder_on_tool_start(const char *name, const char *arg, const char *body,
                                       void *ud) {
    (void)body;
    PackBuilderCtx *ctx = ud;
    if (!ctx || !ctx->stream_sse || ctx->client_gone) {
        return;
    }
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "name");
    json_builder_add_string_value(b, name ? name : "");
    json_builder_set_member_name(b, "argument");
    json_builder_add_string_value(b, arg ? arg : "");
    json_builder_set_member_name(b, "step");
    json_builder_add_int_value(b, ctx->step_num + 1);
    json_builder_set_member_name(b, "elapsed_ms");
    json_builder_add_int_value(b, (g_get_monotonic_time() - ctx->t0) / 1000);
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    pack_builder_emit_sse(ctx, "tool_start", js);
}

static void pack_builder_on_tool_result(const char *name, const char *arg, const char *kind,
                                        const char *output, void *ud) {
    PackBuilderCtx *ctx = ud;
    if (!ctx || !ctx->stream_sse || ctx->client_gone) {
        return;
    }
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "name");
    json_builder_add_string_value(b, name ? name : "");
    json_builder_set_member_name(b, "argument");
    json_builder_add_string_value(b, arg ? arg : "");
    json_builder_set_member_name(b, "kind");
    json_builder_add_string_value(b, kind ? kind : "out");
    g_autofree char *snip = srv_utf8_strndup_safe(output ? output : "", 800);
    json_builder_set_member_name(b, "output");
    json_builder_add_string_value(b, snip);
    json_builder_set_member_name(b, "step");
    json_builder_add_int_value(b, ctx->step_num + 1);
    json_builder_set_member_name(b, "elapsed_ms");
    json_builder_add_int_value(b, (g_get_monotonic_time() - ctx->t0) / 1000);
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    pack_builder_emit_sse(ctx, "tool_result", js);
}

static void pack_builder_on_step_done(void *ud) {
    PackBuilderCtx *ctx = ud;
    if (!ctx || !ctx->stream_sse || ctx->client_gone) {
        return;
    }
    ctx->step_num++;
    ctx->last_reason_emit_us = 0;
    ctx->last_say_emit_us = 0;
    ctx->last_reason_len = 0;
    ctx->last_say_len = 0;
    g_clear_pointer(&ctx->last_reason_text, g_free);
    g_clear_pointer(&ctx->last_say_text, g_free);
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "step");
    json_builder_add_int_value(b, ctx->step_num);
    json_builder_set_member_name(b, "elapsed_ms");
    json_builder_add_int_value(b, (g_get_monotonic_time() - ctx->t0) / 1000);
    if (ctx->agent) {
        json_builder_set_member_name(b, "stats");
        json_add_stats_obj(b, &ctx->agent->stats);
    }
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    pack_builder_emit_sse(ctx, "step_done", js);
}

static void pack_builder_validate_draft(PackBuilderCtx *ctx, const char *filename,
                                        const char *code) {
    // Duplicate inputs BEFORE freeing existing fields in case caller passed ctx->filename/code.
    const char *raw_fn = (filename && *filename)
                             ? filename
                             : (ctx->as_skill
                                    ? "my-skill.md"
                                    : (ctx->as_agent
                                           ? (ctx->prefer_ini ? "agent.ini" : "agent.lua")
                                           : (ctx->prefer_ini ? "addon.ini" : "addon.lua")));
    g_autofree char *base = g_path_get_basename(raw_fn);
    if (ctx->as_skill) {
        if (!g_str_has_suffix(base, ".md") && !g_str_has_suffix(base, ".markdown")) {
            char *with_ext = g_strconcat(base, ".md", NULL);
            g_free(base);
            base = with_ext;
        }
    } else if (!g_str_has_suffix(base, ".lua") && !g_str_has_suffix(base, ".ini")) {
        char *with_ext = g_strconcat(base, ctx->prefer_ini ? ".ini" : ".lua", NULL);
        g_free(base);
        base = with_ext;
    }
    char *new_filename = g_strdup(base);
    char *new_code = g_strdup(code ? code : "");

    g_free(ctx->filename);
    g_free(ctx->code);
    g_free(ctx->validation_error);
    g_free(ctx->pack_name);
    ctx->filename = new_filename;
    ctx->code = new_code;
    ctx->validation_error = NULL;
    ctx->pack_name = NULL;
    ctx->valid = false;
    ctx->detected_agent = ctx->as_agent;
    g_ptr_array_set_size(ctx->commands, 0);
    g_ptr_array_set_size(ctx->skills, 0);
    ctx->has_draft = ctx->code && *ctx->code;

    if (!ctx->has_draft) {
        ctx->validation_error = g_strdup("draft body is empty");
        return;
    }

    if (ctx->as_skill) {
        // Validate unified Claude SKILL.md format: YAML frontmatter (--- name: + description: ---) + Markdown body
        const char *p = ctx->code;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            p++;
        }
        if (!g_str_has_prefix(p, "---")) {
            ctx->validation_error =
                g_strdup("SKILL.md must start with YAML frontmatter (`---`, `name:`, `description:`, `---`)");
            return;
        }
        const char *fm_start = strchr(p, '\n');
        if (!fm_start) {
            ctx->validation_error = g_strdup("Incomplete YAML frontmatter header");
            return;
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
            ctx->validation_error = g_strdup("Missing closing `---` for YAML frontmatter");
            return;
        }
        g_autofree char *fm = g_strndup(fm_start, (size_t)(scan - fm_start));
        g_autofree char *sk_name = NULL;
        bool has_desc = false;
        g_auto(GStrv) flines = g_strsplit(fm, "\n", -1);
        for (char **lp = flines; *lp; lp++) {
            char *ln = g_strstrip(*lp);
            if (g_str_has_prefix(ln, "name:")) {
                char *v = g_strstrip(ln + 5);
                if (*v == '"' || *v == '\'') {
                    size_t vl = strlen(v);
                    if (vl >= 2 && v[vl - 1] == v[0]) {
                        v[vl - 1] = '\0';
                        v++;
                    }
                }
                if (*v) {
                    g_free(sk_name);
                    sk_name = g_strdup(v);
                }
            } else if (g_str_has_prefix(ln, "description:")) {
                char *v = g_strstrip(ln + 12);
                if (*v) {
                    has_desc = true;
                }
            }
        }
        if (!sk_name || !*sk_name) {
            ctx->validation_error = g_strdup("YAML frontmatter is missing `name: <slug>`");
            return;
        }
        if (!profile_valid_slug(sk_name)) {
            ctx->validation_error = g_strdup_printf(
                "Invalid skill slug '%s' (use lowercase letters, digits, hyphens, or underscores)",
                sk_name);
            return;
        }
        if (!has_desc) {
            ctx->validation_error =
                g_strdup("YAML frontmatter is missing `description: <when the agent should load this skill>`");
            return;
        }
        const char *body_p = fm_end;
        while (*body_p == ' ' || *body_p == '\t' || *body_p == '\r' || *body_p == '\n') {
            body_p++;
        }
        if (!*body_p) {
            ctx->validation_error =
                g_strdup("SKILL.md body after YAML frontmatter is empty; include the Markdown guide");
            return;
        }
        ctx->valid = true;
        ctx->pack_name = g_strdup(sk_name);
        g_free(ctx->filename);
        ctx->filename = g_strdup_printf("%s.md", sk_name);
        g_ptr_array_add(ctx->skills, g_strdup(sk_name));
        return;
    }

    g_autofree char *tmp_dir = g_dir_make_tmp("colo-aibuild-check-XXXXXX", NULL);
    if (!tmp_dir) {
        ctx->validation_error = g_strdup("failed to allocate temp validation directory");
        return;
    }
    g_autofree char *check_dir =
        ctx->as_agent ? g_build_filename(tmp_dir, "agents", NULL) : g_strdup(tmp_dir);
    if (ctx->as_agent && check_dir) {
        g_mkdir_with_parents(check_dir, 0700);
    }
    g_autofree char *tmp_file = g_build_filename(check_dir, ctx->filename, NULL);
    g_autoptr(GError) gerr = NULL;
    if (!g_file_set_contents(tmp_file, ctx->code, -1, &gerr)) {
        ctx->validation_error = g_strdup(gerr ? gerr->message : "failed to write temp draft");
        if (ctx->as_agent) {
            g_rmdir(check_dir);
        }
        g_rmdir(tmp_dir);
        return;
    }

    ProtocolProfile *probe = profile_new_default();
    guint before_n = probe->packs->len;
    char verr[512] = {0};
    bool ok = g_str_has_suffix(tmp_file, ".lua")
                  ? lua_pack_validate_file(probe, tmp_file, verr, sizeof verr)
                  : profile_load_pack_file(probe, tmp_file, verr, sizeof verr);
    if (ok && probe->packs->len > before_n) {
        PackInfo *added = probe->packs->pdata[probe->packs->len - 1];
        if (ctx->as_agent && !added->is_agent) {
            ctx->valid = false;
            ctx->validation_error =
                g_strdup("Agent manifest must set agent = true (not false)");
        } else {
            ctx->valid = true;
            ctx->pack_name = g_strdup(added->name ? added->name : "");
            ctx->detected_agent = added->is_agent;
            for (guint i = 0; probe->commands && i < probe->commands->len; i++) {
                const CommandSpec *c = probe->commands->pdata[i];
                if (c->custom && c->pack_name &&
                    g_ascii_strcasecmp(c->pack_name, added->name) == 0) {
                    g_ptr_array_add(ctx->commands, g_strdup(c->name));
                }
            }
            for (guint i = 0; probe->addon_skills && i < probe->addon_skills->len; i++) {
                const AddonSkill *sk = probe->addon_skills->pdata[i];
                if (sk->pack_name && g_ascii_strcasecmp(sk->pack_name, added->name) == 0) {
                    g_ptr_array_add(ctx->skills, g_strdup(sk->name));
                }
            }
        }
    } else {
        ctx->valid = false;
        ctx->validation_error = g_strdup(verr[0] ? verr : "validation failed");
    }

    profile_free(probe);
    g_unlink(tmp_file);
    if (ctx->as_agent) {
        g_rmdir(check_dir);
    }
    g_rmdir(tmp_dir);
}

static char *pack_builder_tool_hook(const CommandSpec *spec, const char *argument, const char *body,
                                    const char **kind, void *userdata) {
    PackBuilderCtx *ctx = userdata;
    if (!spec || !spec->name) {
        *kind = "err";
        return g_strdup("unknown tool");
    }
    if (g_str_equal(spec->name, "list_installed")) {
        *kind = "out";
        return g_strdup(ctx->installed_summary && *ctx->installed_summary
                            ? ctx->installed_summary
                            : "No installed packs.");
    }
    if (g_str_equal(spec->name, "get_draft")) {
        *kind = "out";
        if (!ctx->code || !*ctx->code) {
            return g_strdup_printf("Draft is currently empty (filename: %s).",
                                   ctx->filename ? ctx->filename : "addon.lua");
        }
        return g_strdup_printf("Filename: %s\nValid: %s\n\n%s",
                               ctx->filename ? ctx->filename : "addon.lua",
                               ctx->valid ? "yes" : "no", ctx->code);
    }
    if (g_str_equal(spec->name, "set_draft")) {
        g_autofree char *fn = g_strstrip(g_strdup(argument ? argument : ""));
        pack_builder_validate_draft(ctx, *fn ? fn : ctx->filename, body ? body : "");
        if (!ctx->as_skill) {
            srv_sync_draft_to_sandbox(ctx->sandbox_dir, ctx->filename, ctx->code);
        }
        if (ctx->stream_sse && !ctx->client_gone) {
            g_autoptr(JsonBuilder) db = json_builder_new();
            json_builder_begin_object(db);
            json_builder_set_member_name(db, "filename");
            json_builder_add_string_value(db, ctx->filename ? ctx->filename : "");
            json_builder_set_member_name(db, "valid");
            json_builder_add_boolean_value(db, ctx->valid);
            json_builder_set_member_name(db, "pack_name");
            json_builder_add_string_value(db, ctx->pack_name ? ctx->pack_name : "");
            json_builder_set_member_name(db, "is_agent");
            json_builder_add_boolean_value(db, ctx->detected_agent);
            json_builder_set_member_name(db, "validation_error");
            json_builder_add_string_value(db, ctx->validation_error ? ctx->validation_error : "");
            json_builder_set_member_name(db, "code");
            json_builder_add_string_value(db, ctx->has_draft && ctx->code ? ctx->code : "");
            json_builder_set_member_name(db, "commands");
            json_builder_begin_array(db);
            for (guint i = 0; ctx->commands && i < ctx->commands->len; i++) {
                json_builder_add_string_value(db, ctx->commands->pdata[i]);
            }
            json_builder_end_array(db);
            json_builder_set_member_name(db, "skills");
            json_builder_begin_array(db);
            for (guint i = 0; ctx->skills && i < ctx->skills->len; i++) {
                json_builder_add_string_value(db, ctx->skills->pdata[i]);
            }
            json_builder_end_array(db);
            json_builder_end_object(db);
            g_autofree char *djs = json_build_to_string(db);
            pack_builder_emit_sse(ctx, "draft", djs);
        }
        if (ctx->valid) {
            *kind = "out";
            GString *out = g_string_new(NULL);
            g_string_append_printf(out, "valid: file=%s name=%s kind=%s",
                                   ctx->filename ? ctx->filename : "",
                                   ctx->pack_name ? ctx->pack_name : "",
                                   ctx->as_skill         ? "skill"
                                   : ctx->detected_agent ? "agent"
                                                         : "pack");
            if (ctx->commands->len > 0) {
                g_string_append(out, " commands=[");
                for (guint i = 0; i < ctx->commands->len; i++) {
                    g_string_append_printf(out, "%s%s", i ? "," : "",
                                           (const char *)ctx->commands->pdata[i]);
                }
                g_string_append_c(out, ']');
            }
            if (ctx->skills->len > 0) {
                g_string_append(out, " skills=[");
                for (guint i = 0; i < ctx->skills->len; i++) {
                    g_string_append_printf(out, "%s%s", i ? "," : "",
                                           (const char *)ctx->skills->pdata[i]);
                }
                g_string_append_c(out, ']');
            }
            return g_string_free(out, false);
        }
        *kind = "err";
        return g_strdup_printf("validation error: %s",
                               ctx->validation_error ? ctx->validation_error : "invalid addon");
    }
    *kind = "err";
    return g_strdup_printf("unsupported builder tool: %s", spec->name);
}

static char *extract_fenced_code_fallback(const char *text, bool prefer_ini, bool as_skill) {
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
            bool match = as_skill
                             ? (!*lang || g_ascii_strcasecmp(lang, "md") == 0 ||
                                g_ascii_strcasecmp(lang, "markdown") == 0 ||
                                g_ascii_strcasecmp(lang, "yaml") == 0)
                             : (!*lang || g_ascii_strcasecmp(lang, prefer_ini ? "ini" : "lua") == 0 ||
                                g_ascii_strcasecmp(lang, "lua") == 0 ||
                                g_ascii_strcasecmp(lang, "ini") == 0);
            if (match) {
                return g_strndup(nl + 1, (size_t)(end - (nl + 1)));
            }
        }
        p = end ? strstr(end + 3, "```") : NULL;
    }
    return NULL;
}

static void handle_api_packs_ai_build(ColoServer *srv, srv_sock_t fd, const HttpReq *req) {
    JsonParser *parser = NULL;
    JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
    if (!obj) {
        send_json_error(srv, fd, 400, "Invalid JSON body");
        return;
    }
    const char *user_prompt = jstr(obj, "prompt");
    if (!user_prompt || !*user_prompt) {
        g_object_unref(parser);
        send_json_error(srv, fd, 400, "Missing 'prompt' field");
        return;
    }
    const char *kind_s = jstr(obj, "kind");
    const char *fmt_s = jstr(obj, "format");
    const char *cur_fn = jstr(obj, "filename");
    const char *cur_code = jstr(obj, "current_code");
    bool as_skill = (kind_s && g_ascii_strcasecmp(kind_s, "skill") == 0) ||
                    (req->path && g_str_equal(req->path, "/api/skills/ai-build"));
    bool as_agent = !as_skill && kind_s && g_ascii_strcasecmp(kind_s, "agent") == 0;
    bool prefer_ini = !as_skill && fmt_s && g_ascii_strcasecmp(fmt_s, "ini") == 0;
    const char *accept_hdr = g_hash_table_lookup(req->headers, "accept");
    bool stream_sse = query_has_true(req->query, "stream") ||
                      (json_object_has_member(obj, "stream") &&
                       !json_object_get_null_member(obj, "stream") &&
                       json_object_get_boolean_member(obj, "stream")) ||
                      (accept_hdr && strstr(accept_hdr, "text/event-stream") != NULL);

    // Snapshot active provider/model config and installed packs summary safely under lock.
    g_mutex_lock(&srv->lock);
    if (!config_is_connected(srv->cfg)) {
        g_mutex_unlock(&srv->lock);
        g_object_unref(parser);
        send_json_error(srv, fd, 400, "No LLM provider/model configured yet. Connect a provider first.");
        return;
    }
    ColoConfig run_cfg = {0};
    run_cfg.provider_kind = g_strdup(srv->cfg->provider_kind);
    run_cfg.base_url = g_strdup(srv->cfg->base_url);
    run_cfg.api_key = g_strdup(srv->cfg->api_key);
    run_cfg.model = g_strdup(srv->cfg->model);
    run_cfg.model_explore = g_strdup(srv->cfg->model_explore);
    run_cfg.model_work = g_strdup(srv->cfg->model_work);
    run_cfg.model_review = g_strdup(srv->cfg->model_review);
    run_cfg.model_title = g_strdup(srv->cfg->model_title);
    run_cfg.gladius_bin = g_strdup(srv->cfg->gladius_bin);
    run_cfg.gladius_account = g_strdup(srv->cfg->gladius_account);
    run_cfg.gladius_auto_start = srv->cfg->gladius_auto_start;
    const char *ab_ua = config_effective_user_agent(srv->cfg);
    run_cfg.user_agent = g_strdup(ab_ua ? ab_ua : "");
    run_cfg.effort = g_strdup(srv->cfg->effort ? srv->cfg->effort : "medium");
    run_cfg.context_window = srv->cfg->context_window;
    run_cfg.context_window_manual = srv->cfg->context_window_manual;
    run_cfg.max_tokens = srv->cfg->max_tokens;
    run_cfg.max_tokens_manual = srv->cfg->max_tokens_manual;
    run_cfg.use_primer = srv->cfg->use_primer;
    run_cfg.memo_protocol = srv->cfg->memo_protocol;
    run_cfg.active_provider = g_strdup("");
    ProviderConfig *ap = config_active_provider(srv->cfg);
    g_autofree char *prov_label = g_strdup(ap && ap->name ? ap->name : (srv->cfg->provider_kind ? srv->cfg->provider_kind : ""));
    g_autofree char *model_label = g_strdup(run_cfg.model ? run_cfg.model : "");

    g_autoptr(GString) inst = g_string_new(NULL);
    if (as_skill) {
        g_string_append(inst, "Installed skills:\n");
        g_autoptr(GPtrArray) skills = tools_collect_skills(srv->session->path, srv->prof);
        if (!skills || skills->len == 0) {
            g_string_append(inst, "- (none)\n");
        } else {
            for (guint i = 0; i < skills->len; i++) {
                const SkillInfo *sk = skills->pdata[i];
                g_string_append_printf(inst, "- %s (%s): %s\n", sk->name ? sk->name : "",
                                       sk->source ? sk->source : "skill",
                                       sk->description ? sk->description : "");
            }
        }
    } else {
        g_string_append(inst, "Built-in packs: core, fs, exec, web, vision, subagents, skills, mcp\n");
        g_string_append(inst, "Installed custom packs:\n");
        bool any_cp = false;
        for (guint i = 0; srv->prof->packs && i < srv->prof->packs->len; i++) {
            const PackInfo *pk = srv->prof->packs->pdata[i];
            if (!pk->builtin && !pk->is_agent) {
                any_cp = true;
                g_string_append_printf(inst, "- %s (%s): %s\n", pk->name, pk->enabled ? "on" : "off",
                                       pk->description ? pk->description : "");
            }
        }
        if (!any_cp) {
            g_string_append(inst, "- (none)\n");
        }
        g_string_append(inst, "Installed custom agents:\n");
        bool any_ag = false;
        for (guint i = 0; srv->prof->packs && i < srv->prof->packs->len; i++) {
            const PackInfo *pk = srv->prof->packs->pdata[i];
            if (!pk->builtin && pk->is_agent) {
                any_ag = true;
                g_string_append_printf(inst, "- %s: %s\n", pk->name,
                                       pk->description ? pk->description : "");
            }
        }
        if (!any_ag) {
            g_string_append(inst, "- (none)\n");
        }
    }
    g_mutex_unlock(&srv->lock);

    // Construct a sandboxed Colosseum agent with ZERO host FS/exec/subagent tools,
    // plus live &web / &fetch research and interactive &ask clarification.
    ProtocolProfile *prof = profile_new_minimal(
        as_skill ? "Colosseum Skill Studio" : "Colosseum Pack Studio",
        as_skill ? "a sandboxed Claude SKILL.md authoring assistant"
                 : "a sandboxed Lua/INI pack and agent builder assistant");
    profile_set_say(prof, true, true);
    profile_set_status(prof, true);
    prof->memo = run_cfg.memo_protocol ? MEMO_OPTIONAL : MEMO_OFF;
    prof->enable_todo = false;
    prof->enable_ask = true;
    prof->enable_scratch = false;
    profile_set_command_enabled(prof, "ask", true);
    profile_set_pack_enabled(prof, "web", true);
    if (!as_skill) {
        profile_set_command_enabled(prof, "lua", true);
    }

    if (as_skill) {
        profile_add_pack_command(
            prof, "builder", "set_draft", "&set_draft <slug.md>",
            "Body: complete Claude SKILL.md file (YAML frontmatter with name: and description:, "
            "followed by the full multi-line Markdown guide). Stores and validates the draft.",
            true, true, CMD_HANDLER_EXTERNAL, "", 15, true);
    } else {
        profile_add_pack_command(
            prof, "builder", "set_draft", "&set_draft <filename.lua|filename.ini>",
            "Body: complete LuaJIT or INI source code. Stores the draft for the editor and validates "
            "LuaJIT syntax, manifest fields, command slugs, and bundled skills immediately.",
            true, true, CMD_HANDLER_EXTERNAL, "", 15, true);
    }
    profile_add_pack_command(
        prof, "builder", "get_draft", "&get_draft",
        "Inspect the current draft filename and source code in the editor.",
        false, false, CMD_HANDLER_EXTERNAL, "", 10, true);
    profile_add_pack_command(
        prof, "builder", "list_installed", "&list_installed",
        as_skill ? "Read-only list of installed global, workspace, addon, and built-in skills."
                 : "Read-only list of built-in packs, installed custom packs, and installed custom agents.",
        false, false, CMD_HANDLER_EXTERNAL, "", 10, true);

    g_autoptr(GString) sys = g_string_new(NULL);
    if (as_skill) {
        g_string_append_printf(
            sys,
            "You are Colosseum Skill Studio, a dedicated sandboxed assistant that crafts high-signal, "
            "actionable Colosseum skills in the unified Claude `SKILL.md` format.\n\n"
            "## Rules\n"
            "1. You have NO host shell or filesystem access — only `&set_draft`, `&get_draft`, "
            "`&list_installed`, `&web`, `&fetch`, `&ask`, and `&final`.\n"
            "2. Use `&web` and `&fetch` whenever writing a skill about evolving frameworks, libraries, "
            "APIs, standards, or tools so versions, syntax, and best practices are genuinely current.\n"
            "3. Use `&ask` when important scope, target stack, style, or strictness constraints are "
            "unspecified and the user has not explicitly asked you to choose defaults yourself. Do not "
            "re-ask questions already answered in conversation history.\n"
            "4. Always call `&set_draft <slug.md>` with the COMPLETE `SKILL.md` content (never partial "
            "diffs or placeholders). Put raw Markdown directly in the `&set_draft` body — do NOT wrap "
            "the whole file in outer markdown code fences.\n"
            "5. Required format (validated immediately by `&set_draft`):\n"
            "   - Top YAML frontmatter delimited by `---` lines:\n"
            "     - `name: <lowercase-slug>` (letters, digits, `-` or `_`, used via `&skill <name>`)\n"
            "     - `description: <crisp trigger description telling the agent WHEN to load this skill>`\n"
            "   - Rich, concrete, well-structured Markdown body after closing `---`:\n"
            "     - Clear workflow / step-by-step instructions, concrete rules & rubrics, edge cases, "
            "anti-patterns (what NOT to do), and short concrete examples.\n"
            "     - When referencing Colosseum tools inside a skill, remember Colosseum uses `&` commands "
            "(`&read`, `&edit`, `&write`, `&grep`, `&find`, `&bash`, `&web`, `&fetch`, `&look`, `&sub`, `&ask`).\n"
            "     - STRICT ENGLISH OUTPUT: Write the entire `SKILL.md` file (frontmatter `name:`, "
            "`description:`, headings, instructions, rules, checklists, and examples) strictly in "
            "English — even when the user's prompt is in another language. Only your chat replies "
            "(`&ask` and `&final`) should match the user's language.\n"
            "     - Keep every line high-signal and actionable — avoid filler prose.\n"
            "6. If `&set_draft` returns `§err`, fix the exact issue and call `&set_draft` again until "
            "it returns `§out valid:`.\n"
            "7. After `&set_draft` succeeds, reply with `&final` (in the user's language) briefly "
            "summarizing the skill name, trigger description, and key sections, followed by `&end`.\n\n"
            "## Official Colosseum Skills Documentation\n%s\n",
            docs_skills_md_size > 0 ? (const char *)docs_skills_md_data : "");
    } else {
        g_string_append_printf(
            sys,
            "You are Colosseum Pack Studio, a dedicated sandboxed builder that writes clean, "
            "idiomatic, ready-to-run Colosseum %s files in %s.\n\n"
            "## Rules\n"
            "1. You have NO host shell or filesystem access — only `&set_draft`, `&get_draft`, "
            "`&list_installed`, `&lua`, `&web`, `&fetch`, `&ask`, and `&final`.\n"
            "2. Use `&web` and `&fetch` to verify up-to-date external APIs, endpoints, auth headers, "
            "payload schemas, library/service docs, or anything that may have changed instead of "
            "guessing from memory.\n"
            "3. Use `&lua` (confined in-process LuaJIT sandbox — NO host FS, NO `colo.exec`) to "
            "test your helpers, probe public HTTP endpoints with `colo.http`, test JSON/regex/"
            "SQLite logic, or load & invoke the current draft with `dofile(\"<filename>\")` "
            "(your draft is automatically synced into the sandbox cwd on `&set_draft`).\n"
            "4. Use `&ask` when important requirements (service/API choice, auth method, desired "
            "commands, behavior, or agent constraints) are missing and the user has not explicitly "
            "asked you to decide or pick the best defaults yourself. Do not re-ask questions already "
            "answered in the conversation history.\n"
            "4. Always call `&set_draft <slug.%s>` with the COMPLETE file body (never partial diffs "
            "or placeholders). Do NOT escape Lua code with markdown code fences inside `&set_draft` — "
            "put raw %s directly in the `&set_draft` body.\n"
            "5. `&set_draft` validates your code immediately with Colosseum's real LuaJIT/INI loader. "
            "If it returns `§err`, read the exact error, fix the code, and call `&set_draft` again "
            "until it returns `§out valid:`.\n"
            "6. Never run HTTP calls, shell commands, or file I/O at top-level of a `.lua` file — "
            "top-level code must only define local helpers and return the manifest table. Put all "
            "runtime logic inside `commands.<name>.run(ctx)` or `watch(ctx)`.\n"
            "7. Never collide with built-in command names (`read`, `write`, `edit`, `find`, "
            "`grep`, `mv`, `rm`, `bash`, `bg`, `bglog`, `bgkill`, `timer`, `wait`, `web`, `fetch`, "
            "`look`, `digest`, `skill`, `mcp`, `sub`, `submsg`, `subfree`, `report`, `say`, `final`, "
            "`status`, `todo`, `ask`, `memo`, `end`).\n"
            "8. Packs and Agents are separate concepts:\n"
            "   - A **Pack** (`agent = false` or omitted) provides reusable `&commands`, optional "
            "`instructions`, and optional `skills`.\n"
            "   - An **Agent** (`agent = true`) defines agent identity (`agent_name`, `role`), "
            "`system_prompt` (+ `replace_prompt`), turn-completion (`turn_end`, `allow_empty_end`, "
            "`no_workspace`), its own bundled `skills`, and forces specific "
            "packs ON (`enable_packs = { ... }`) and/or OFF (`disable_packs = { ... }`) — both "
            "built-in (`core`, `fs`, `exec`, `web`, `vision`, `subagents`, `skills`, `mcp`) and "
            "installed custom pack names.\n"
            "9. Always write bundled `skills` in the unified Claude SKILL.md format (YAML frontmatter "
            "`---\\nname: <slug>\\ndescription: <when to load>\\n---\\n\\n# Title\\n...`) as rich, "
            "multi-line Markdown: use `skills = { [[ ... ]] }` in `.lua`, or `[skill.<slug>]` with "
            "`body = |` followed by indented lines (or `file = ./guide.md`) in `.ini`. Skills exist "
            "specifically to hold large, thorough multi-line guides off-prompt until loaded via `&skill <name>`.\n"
            "10. STRICT ENGLISH OUTPUT: Write ALL generated pack, agent, and bundled skill files "
            "strictly in English — including `name`, `description`, `agent_name`, `role`, "
            "`instructions`, `system_prompt`, command signatures/descriptions, bundled `SKILL.md` "
            "guides, code comments, and runtime messages — even when the user prompts you in another "
            "language. Only your chat replies (`&ask` and `&final`) should match the user's language.\n"
            "11. After `&set_draft` succeeds, reply with `&final` (in the user's language) briefly "
            "summarizing what you created, its `&commands` / `skills` / pack rules, and any env vars "
            "or setup notes, followed by `&end`.\n\n"
            "## Official Colosseum Addons Documentation\n%s\n",
            as_agent ? "Agent" : "Pack", prefer_ini ? "INI" : "LuaJIT (.lua)",
            prefer_ini ? "ini" : "lua", prefer_ini ? "INI" : "Lua",
            docs_addons_md_size > 0 ? (const char *)docs_addons_md_data : "");
    }
    profile_set_system_prompt(prof, sys->str, false);

    // Build user prompt including target kind/format, current editor draft, and refinement history.
    g_autoptr(GString) msg = g_string_new(NULL);
    g_string_append_printf(msg, "Target type: %s\nTarget format: %s\n",
                           as_skill   ? "Skill (unified Claude SKILL.md)"
                           : as_agent ? "Agent (agent = true)"
                                      : "Pack (reusable tool pack)",
                           as_skill     ? "Markdown (.md with YAML frontmatter)"
                           : prefer_ini ? "INI (.ini)"
                                        : "LuaJIT (.lua)");
    if (cur_fn && *cur_fn) {
        g_string_append_printf(msg, "Current editor filename: %s\n", cur_fn);
    }
    if (cur_code && *cur_code) {
        g_autofree char *esc_code = tools_escape_sigils(cur_code);
        g_string_append_printf(msg, "\nCurrent editor content:\n```\n%s\n```\n", esc_code);
    } else {
        g_string_append(msg, "\nCurrent editor content: (empty — creating from scratch)\n");
    }
    if (json_object_has_member(obj, "history") && !json_object_get_null_member(obj, "history")) {
        JsonNode *hn = json_object_get_member(obj, "history");
        if (JSON_NODE_HOLDS_ARRAY(hn)) {
            JsonArray *arr = json_node_get_array(hn);
            guint n = json_array_get_length(arr);
            guint start = n > 8 ? n - 8 : 0;
            if (n > 0) {
                g_string_append(msg, "\nRecent builder conversation:\n");
                for (guint i = start; i < n; i++) {
                    JsonNode *el = json_array_get_element(arr, i);
                    if (el && JSON_NODE_HOLDS_OBJECT(el)) {
                        JsonObject *ho = json_node_get_object(el);
                        const char *r = jstr(ho, "role");
                        const char *t = jstr(ho, "text");
                        if (t && *t) {
                            g_autofree char *snip = g_strndup(t, 600);
                            g_string_append_printf(msg, "[%s]: %s\n", r ? r : "user", snip);
                        }
                    }
                }
            }
        }
    }
    g_string_append_printf(msg, "\nUser request:\n%s", user_prompt);

    g_autofree char *sandbox_dir = g_dir_make_tmp("colo-aibuild-ws-XXXXXX", NULL);
    PackBuilderCtx bctx = {
        .as_agent = as_agent,
        .as_skill = as_skill,
        .prefer_ini = prefer_ini,
        .filename = g_strdup(cur_fn && *cur_fn
                                 ? cur_fn
                                 : (as_skill
                                        ? "my-skill.md"
                                        : (as_agent
                                               ? (prefer_ini ? "agent.ini" : "agent.lua")
                                               : (prefer_ini ? "addon.ini" : "addon.lua")))),
        .code = g_strdup(cur_code ? cur_code : ""),
        .sandbox_dir = sandbox_dir,
        .commands = g_ptr_array_new_with_free_func(g_free),
        .skills = g_ptr_array_new_with_free_func(g_free),
        .installed_summary = g_strdup(inst->str),
    };
    if (!as_skill && bctx.code && *bctx.code) {
        srv_sync_draft_to_sandbox(sandbox_dir, bctx.filename, bctx.code);
    }

    Session tmp_s;
    if (!session_open(&tmp_s, sandbox_dir ? sandbox_dir : ".", ":memory:")) {
        g_autofree char *serr = g_strdup(tmp_s.error);
        session_close(&tmp_s);
        profile_free(prof);
        if (sandbox_dir) {
            srv_rm_tree_no_follow(sandbox_dir);
        }
        g_free(bctx.filename);
        g_free(bctx.code);
        g_free(bctx.validation_error);
        g_free(bctx.pack_name);
        g_free(bctx.installed_summary);
        g_ptr_array_unref(bctx.commands);
        g_ptr_array_unref(bctx.skills);
        g_free(run_cfg.provider_kind);
        g_free(run_cfg.base_url);
        g_free(run_cfg.api_key);
        g_free(run_cfg.model);
        g_free(run_cfg.model_explore);
        g_free(run_cfg.model_work);
        g_free(run_cfg.model_review);
        g_free(run_cfg.model_title);
        g_free(run_cfg.gladius_bin);
        g_free(run_cfg.gladius_account);
        g_free(run_cfg.user_agent);
        g_free(run_cfg.effort);
        g_free(run_cfg.active_provider);
        g_object_unref(parser);
        send_json_error(srv, fd, 500, serr ? serr : "Failed to open builder sandbox session");
        return;
    }

    gint64 t0 = g_get_monotonic_time();
    bctx.stream_sse = stream_sse;
    bctx.fd = fd;
    bctx.t0 = t0;
    if (stream_sse) {
        g_autoptr(GString) hdr = g_string_new(NULL);
        g_string_append(hdr,
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: text/event-stream; charset=utf-8\r\n"
                        "Cache-Control: no-cache\r\n"
                        "X-Accel-Buffering: no\r\n");
        append_cors_header(hdr, srv, false);
        g_string_append(hdr, "Connection: close\r\n\r\n");
        if (!sock_send_all(fd, hdr->str, hdr->len)) {
            bctx.client_gone = true;
        } else {
            g_autoptr(JsonBuilder) sb = json_builder_new();
            json_builder_begin_object(sb);
            json_builder_set_member_name(sb, "provider");
            json_builder_add_string_value(sb, prov_label ? prov_label : "");
            json_builder_set_member_name(sb, "model");
            json_builder_add_string_value(sb, model_label ? model_label : "");
            json_builder_set_member_name(sb, "kind");
            json_builder_add_string_value(sb, as_skill ? "skill" : (as_agent ? "agent" : "pack"));
            json_builder_set_member_name(sb, "format");
            json_builder_add_string_value(sb, as_skill ? "md" : (prefer_ini ? "ini" : "lua"));
            json_builder_end_object(sb);
            g_autofree char *sjs = json_build_to_string(sb);
            pack_builder_emit_sse(&bctx, "start", sjs);
        }
    }

    tmp_s.interactive = true;
    Agent *ag = agent_new(&tmp_s, &run_cfg, prof);
    if (ag && ag->tools && !as_skill) {
        ag->tools->lua_sandbox_confined = true;
    }
    bctx.agent = ag;
    srv_track_ephemeral_agent(srv, ag);
    agent_set_external_tool_hook(ag, pack_builder_tool_hook, &bctx);
    session_note(&tmp_s, user_prompt);
    AgentCallbacks cb = {
        .on_status = stream_sse ? pack_builder_on_status : NULL,
        .on_say_stream = stream_sse ? pack_builder_on_say : NULL,
        .on_reasoning_stream = stream_sse ? pack_builder_on_reasoning : NULL,
        .on_tool_start = stream_sse ? pack_builder_on_tool_start : NULL,
        .on_tool_result = stream_sse ? pack_builder_on_tool_result : NULL,
        .on_step_done = stream_sse ? pack_builder_on_step_done : NULL,
        .userdata = &bctx,
    };
    AgentOutcome out = bctx.client_gone ? AGENT_CANCELLED : agent_run_user(ag, msg->str, &cb);
    srv_untrack_ephemeral_agent(srv, ag);
    g_clear_pointer(&bctx.last_reason_text, g_free);
    g_clear_pointer(&bctx.last_say_text, g_free);
    gint64 elapsed_ms = (g_get_monotonic_time() - t0) / 1000;
    g_autofree char *say = session_latest(&tmp_s, "say");
    g_autofree char *ask_question = NULL;
    g_autofree char *ask_body = NULL;
    if (out == AGENT_WAITING_ASK) {
        g_autoptr(GPtrArray) tevs = session_turn_events(&tmp_s);
        for (guint i = 0; tevs && i < tevs->len; i++) {
            const Event *e = tevs->pdata[i];
            if (e->kind && g_str_equal(e->kind, "ask") && e->body && *e->body) {
                const char *nl = strchr(e->body, '\n');
                ask_question =
                    nl ? g_strndup(e->body, (size_t)(nl - e->body)) : g_strdup(e->body);
                ask_body = nl ? g_strdup(nl + 1) : g_strdup("");
                break;
            }
        }
    }

    // Fallback: if the model emitted a fenced Lua/INI/Markdown block inside &final instead of
    // calling &set_draft, extract and validate it automatically so the user still gets a draft.
    if (out != AGENT_WAITING_ASK && !bctx.has_draft && say && *say) {
        g_autofree char *fb = extract_fenced_code_fallback(say, prefer_ini, as_skill);
        if (fb && *fb) {
            pack_builder_validate_draft(&bctx, bctx.filename, fb);
        }
    }

    bool has_reply = (say && *say);
    bool build_ok = (out == AGENT_WAITING_ASK) || (out == AGENT_DONE && (bctx.has_draft || has_reply));
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "ok");
    json_builder_add_boolean_value(b, build_ok);
    json_builder_set_member_name(b, "outcome");
    json_builder_add_string_value(b, out == AGENT_DONE          ? "done"
                                     : out == AGENT_WAITING_ASK ? "ask"
                                     : out == AGENT_CANCELLED   ? "cancelled"
                                                                : "error");
    if (out == AGENT_WAITING_ASK && ask_question && *ask_question) {
        json_builder_set_member_name(b, "ask");
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "question");
        json_builder_add_string_value(b, ask_question);
        json_builder_set_member_name(b, "body");
        json_builder_add_string_value(b, ask_body ? ask_body : "");
        json_builder_end_object(b);
    }
    json_builder_set_member_name(b, "has_draft");
    json_builder_add_boolean_value(b, bctx.has_draft);
    json_builder_set_member_name(b, "filename");
    json_builder_add_string_value(b, bctx.filename ? bctx.filename : "");
    json_builder_set_member_name(b, "code");
    json_builder_add_string_value(b, bctx.has_draft && bctx.code ? bctx.code : "");
    json_builder_set_member_name(b, "valid");
    json_builder_add_boolean_value(b, bctx.valid);
    json_builder_set_member_name(b, "validation_error");
    json_builder_add_string_value(b, bctx.validation_error ? bctx.validation_error : "");
    json_builder_set_member_name(b, "pack_name");
    json_builder_add_string_value(b, bctx.pack_name ? bctx.pack_name : "");
    json_builder_set_member_name(b, "is_agent");
    json_builder_add_boolean_value(b, bctx.detected_agent);
    json_builder_set_member_name(b, "commands");
    json_builder_begin_array(b);
    for (guint i = 0; i < bctx.commands->len; i++) {
        json_builder_add_string_value(b, bctx.commands->pdata[i]);
    }
    json_builder_end_array(b);
    json_builder_set_member_name(b, "skills");
    json_builder_begin_array(b);
    for (guint i = 0; i < bctx.skills->len; i++) {
        json_builder_add_string_value(b, bctx.skills->pdata[i]);
    }
    json_builder_end_array(b);
    json_builder_set_member_name(b, "message");
    json_builder_add_string_value(b, say ? say : "");
    json_builder_set_member_name(b, "provider");
    json_builder_add_string_value(b, prov_label ? prov_label : "");
    json_builder_set_member_name(b, "model");
    json_builder_add_string_value(b, model_label ? model_label : "");
    json_builder_set_member_name(b, "elapsed_ms");
    json_builder_add_int_value(b, elapsed_ms);
    if (out == AGENT_CANCELLED) {
        json_builder_set_member_name(b, "error");
        json_builder_add_string_value(b, "Cancelled.");
    } else if (out == AGENT_ERROR && ag->last_error) {
        json_builder_set_member_name(b, "error");
        json_builder_add_string_value(b, ag->last_error);
    } else if (!build_ok) {
        json_builder_set_member_name(b, "error");
        json_builder_add_string_value(b, "Builder finished without a response");
    }
    json_builder_set_member_name(b, "stats");
    json_add_stats_obj(b, &ag->stats);
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);

    bctx.agent = NULL;
    agent_free(ag);
    session_close(&tmp_s);
    if (sandbox_dir) {
        srv_rm_tree_no_follow(sandbox_dir);
    }
    g_free(bctx.filename);
    g_free(bctx.code);
    g_free(bctx.validation_error);
    g_free(bctx.pack_name);
    g_free(bctx.installed_summary);
    g_ptr_array_unref(bctx.commands);
    g_ptr_array_unref(bctx.skills);
    g_free(run_cfg.provider_kind);
    g_free(run_cfg.base_url);
    g_free(run_cfg.api_key);
    g_free(run_cfg.model);
    g_free(run_cfg.model_explore);
    g_free(run_cfg.model_work);
    g_free(run_cfg.model_review);
    g_free(run_cfg.model_title);
    g_free(run_cfg.gladius_bin);
    g_free(run_cfg.gladius_account);
    g_free(run_cfg.user_agent);
    g_free(run_cfg.effort);
    g_free(run_cfg.active_provider);
    g_object_unref(parser);

    if (stream_sse) {
        pack_builder_emit_sse(&bctx, "done", js);
    } else {
        send_json(srv, fd, out == AGENT_ERROR ? 500 : 200, js);
    }
}

// ---------- Web Mods AI Builder ----------

typedef struct {
    char *mod_id;
    char *mod_name;
    GHashTable *files;       // char* rel_path -> char* content
    GPtrArray *changed_list; // char* rel_path (unique)
    bool has_draft;
    bool valid;
    char *validation_error;
    char *installed_summary;
    bool stream_sse;
    srv_sock_t fd;
    Agent *agent;
    gint64 t0;
    gint64 last_reason_emit_us;
    gint64 last_say_emit_us;
    size_t last_reason_len;
    size_t last_say_len;
    char *last_reason_text;
    char *last_say_text;
    int step_num;
    bool client_gone;
} WebModBuilderCtx;

static void wmb_emit_sse(WebModBuilderCtx *ctx, const char *event, const char *json) {
    if (!ctx || !ctx->stream_sse || ctx->client_gone || !event || !json) {
        return;
    }
    g_autoptr(GString) frame = g_string_new(NULL);
    g_string_append_printf(frame, "event: %s\n", event);
    const char *p = json;
    while (*p) {
        const char *nl = strchr(p, '\n');
        g_string_append(frame, "data: ");
        if (nl) {
            g_string_append_len(frame, p, (gssize)(nl - p));
            g_string_append_c(frame, '\n');
            p = nl + 1;
        } else {
            g_string_append(frame, p);
            g_string_append_c(frame, '\n');
            break;
        }
    }
    g_string_append_c(frame, '\n');
    if (!sock_send_all(ctx->fd, frame->str, frame->len)) {
        ctx->client_gone = true;
        if (ctx->agent) {
            agent_cancel(ctx->agent);
        }
    }
}

static void wmb_on_status(const char *status, void *ud) {
    WebModBuilderCtx *ctx = ud;
    if (!ctx || !ctx->stream_sse || ctx->client_gone) return;
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "status");
    json_builder_add_string_value(b, status ? status : "");
    json_builder_set_member_name(b, "step");
    json_builder_add_int_value(b, ctx->step_num + 1);
    json_builder_set_member_name(b, "elapsed_ms");
    json_builder_add_int_value(b, (g_get_monotonic_time() - ctx->t0) / 1000);
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    wmb_emit_sse(ctx, "status", js);
}

static void wmb_emit_stream(WebModBuilderCtx *ctx, const char *event, const char *text,
                            gint64 *last_emit_us, size_t *last_len, char **last_text,
                            bool include_step) {
    if (!ctx || !ctx->stream_sse || ctx->client_gone) return;
    size_t len = text ? strlen(text) : 0;
    if (len == 0) {
        if (*last_len > 0 || *last_text) {
            *last_len = 0;
            *last_emit_us = 0;
            g_clear_pointer(last_text, g_free);
            g_autoptr(JsonBuilder) rb = json_builder_new();
            json_builder_begin_object(rb);
            json_builder_set_member_name(rb, "text");
            json_builder_add_string_value(rb, "");
            if (include_step) {
                json_builder_set_member_name(rb, "step");
                json_builder_add_int_value(rb, ctx->step_num + 1);
            }
            json_builder_set_member_name(rb, "elapsed_ms");
            json_builder_add_int_value(rb, (g_get_monotonic_time() - ctx->t0) / 1000);
            json_builder_end_object(rb);
            g_autofree char *rjs = json_build_to_string(rb);
            wmb_emit_sse(ctx, event, rjs);
        }
        return;
    }
    if (len == *last_len && *last_text && strcmp(text, *last_text) == 0) return;
    gint64 now = g_get_monotonic_time();
    if (*last_emit_us > 0 && (now - *last_emit_us) < 100000) return;
    *last_emit_us = now;
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    if (*last_len > 0 && *last_text && len > *last_len &&
        strncmp(text, *last_text, *last_len) == 0) {
        json_builder_set_member_name(b, "delta");
        json_builder_add_string_value(b, text + *last_len);
    } else {
        json_builder_set_member_name(b, "text");
        json_builder_add_string_value(b, text);
    }
    g_free(*last_text);
    *last_text = g_strdup(text);
    *last_len = len;
    if (include_step) {
        json_builder_set_member_name(b, "step");
        json_builder_add_int_value(b, ctx->step_num + 1);
    }
    json_builder_set_member_name(b, "elapsed_ms");
    json_builder_add_int_value(b, (now - ctx->t0) / 1000);
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    wmb_emit_sse(ctx, event, js);
}

static void wmb_on_reasoning(const char *text, void *ud) {
    WebModBuilderCtx *ctx = ud;
    if (!ctx) return;
    wmb_emit_stream(ctx, "reasoning", text, &ctx->last_reason_emit_us, &ctx->last_reason_len,
                    &ctx->last_reason_text, true);
}

static void wmb_on_say(const char *text, void *ud) {
    WebModBuilderCtx *ctx = ud;
    if (!ctx) return;
    wmb_emit_stream(ctx, "say", text, &ctx->last_say_emit_us, &ctx->last_say_len,
                    &ctx->last_say_text, false);
}

static void wmb_on_tool_start(const char *name, const char *arg, const char *body, void *ud) {
    (void)body;
    WebModBuilderCtx *ctx = ud;
    if (!ctx || !ctx->stream_sse || ctx->client_gone) return;
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "name");
    json_builder_add_string_value(b, name ? name : "");
    json_builder_set_member_name(b, "argument");
    json_builder_add_string_value(b, arg ? arg : "");
    json_builder_set_member_name(b, "step");
    json_builder_add_int_value(b, ctx->step_num + 1);
    json_builder_set_member_name(b, "elapsed_ms");
    json_builder_add_int_value(b, (g_get_monotonic_time() - ctx->t0) / 1000);
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    wmb_emit_sse(ctx, "tool_start", js);
}

static void wmb_on_tool_result(const char *name, const char *arg, const char *kind,
                               const char *output, void *ud) {
    WebModBuilderCtx *ctx = ud;
    if (!ctx || !ctx->stream_sse || ctx->client_gone) return;
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "name");
    json_builder_add_string_value(b, name ? name : "");
    json_builder_set_member_name(b, "argument");
    json_builder_add_string_value(b, arg ? arg : "");
    json_builder_set_member_name(b, "kind");
    json_builder_add_string_value(b, kind ? kind : "out");
    g_autofree char *snip = srv_utf8_strndup_safe(output ? output : "", 800);
    json_builder_set_member_name(b, "output");
    json_builder_add_string_value(b, snip);
    json_builder_set_member_name(b, "step");
    json_builder_add_int_value(b, ctx->step_num + 1);
    json_builder_set_member_name(b, "elapsed_ms");
    json_builder_add_int_value(b, (g_get_monotonic_time() - ctx->t0) / 1000);
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    wmb_emit_sse(ctx, "tool_result", js);
}

static void wmb_on_step_done(void *ud) {
    WebModBuilderCtx *ctx = ud;
    if (!ctx || !ctx->stream_sse || ctx->client_gone) return;
    ctx->step_num++;
    ctx->last_reason_emit_us = 0;
    ctx->last_say_emit_us = 0;
    ctx->last_reason_len = 0;
    ctx->last_say_len = 0;
    g_clear_pointer(&ctx->last_reason_text, g_free);
    g_clear_pointer(&ctx->last_say_text, g_free);
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "step");
    json_builder_add_int_value(b, ctx->step_num);
    json_builder_set_member_name(b, "elapsed_ms");
    json_builder_add_int_value(b, (g_get_monotonic_time() - ctx->t0) / 1000);
    if (ctx->agent) {
        json_builder_set_member_name(b, "stats");
        json_add_stats_obj(b, &ctx->agent->stats);
    }
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    wmb_emit_sse(ctx, "step_done", js);
}

static void wmb_record_changed(WebModBuilderCtx *ctx, const char *rel) {
    if (!ctx || !rel || !*rel) return;
    for (guint i = 0; i < ctx->changed_list->len; i++) {
        if (g_str_equal(ctx->changed_list->pdata[i], rel)) {
            return;
        }
    }
    g_ptr_array_add(ctx->changed_list, g_strdup(rel));
}

static void wmb_add_files_obj(JsonBuilder *b, GHashTable *files) {
    json_builder_begin_object(b);
    if (files) {
        g_autoptr(GList) keys = g_hash_table_get_keys(files);
        keys = g_list_sort(keys, (GCompareFunc)g_strcmp0);
        for (GList *l = keys; l; l = l->next) {
            const char *k = l->data;
            const char *v = g_hash_table_lookup(files, k);
            json_builder_set_member_name(b, k);
            json_builder_add_string_value(b, v ? v : "");
        }
    }
    json_builder_end_object(b);
}

static void wmb_validate(WebModBuilderCtx *ctx) {
    ctx->valid = false;
    g_clear_pointer(&ctx->validation_error, g_free);

    const char *mraw = g_hash_table_lookup(ctx->files, "mod.json");
    if (!mraw || !*mraw) {
        ctx->validation_error = g_strdup("Missing mod.json");
        return;
    }

    // Validate all .json files in the draft
    GHashTableIter it;
    gpointer fk, fv;
    g_hash_table_iter_init(&it, ctx->files);
    while (g_hash_table_iter_next(&it, &fk, &fv)) {
        const char *rel = fk;
        const char *val = fv;
        if (rel && g_str_has_suffix(rel, ".json")) {
            g_autoptr(JsonParser) jp = json_parser_new();
            g_autoptr(GError) gerr = NULL;
            if (!json_parser_load_from_data(jp, val ? val : "", -1, &gerr)) {
                ctx->validation_error = g_strdup_printf("Invalid JSON in '%s': %s", rel,
                                                        gerr ? gerr->message : "parse error");
                return;
            }
        }
    }

    g_autoptr(JsonParser) mp = json_parser_new();
    g_autoptr(GError) gerr = NULL;
    if (!json_parser_load_from_data(mp, mraw, -1, &gerr)) {
        ctx->validation_error = g_strdup_printf("Invalid mod.json: %s",
                                                gerr ? gerr->message : "parse error");
        return;
    }
    JsonNode *root = json_parser_get_root(mp);
    if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
        ctx->validation_error = g_strdup("Invalid mod.json: root must be a JSON object");
        return;
    }
    JsonObject *obj = json_node_get_object(root);

    const char *mid = jstr(obj, "id");
    if (mid && *mid) {
        if (!web_mod_valid_id(mid)) {
            ctx->validation_error = g_strdup_printf(
                "Invalid mod id '%s' (use 1-64 chars: a-z, 0-9, '-', '_', starting with a-z/0-9)",
                mid);
            return;
        }
        g_free(ctx->mod_id);
        ctx->mod_id = g_strdup(mid);
    }
    const char *mname = jstr(obj, "name");
    if (mname && *mname) {
        g_free(ctx->mod_name);
        ctx->mod_name = g_strdup(mname);
    }

    bool has_styles = json_object_has_member(obj, "styles");
    bool has_scripts = json_object_has_member(obj, "scripts");
    const char *arr_keys[2] = {"styles", "scripts"};
    for (int ak = 0; ak < 2; ak++) {
        const char *key = arr_keys[ak];
        if (!json_object_has_member(obj, key) || json_object_get_null_member(obj, key)) {
            continue;
        }
        JsonNode *n = json_object_get_member(obj, key);
        if (!n || !JSON_NODE_HOLDS_ARRAY(n)) {
            ctx->validation_error =
                g_strdup_printf("mod.json '%s' must be an array of relative paths", key);
            return;
        }
        JsonArray *arr = json_node_get_array(n);
        guint len = arr ? json_array_get_length(arr) : 0;
        for (guint i = 0; i < len; i++) {
            JsonNode *el = json_array_get_element(arr, i);
            if (!el || !JSON_NODE_HOLDS_VALUE(el) ||
                json_node_get_value_type(el) != G_TYPE_STRING) {
                ctx->validation_error =
                    g_strdup_printf("mod.json '%s' must contain only strings", key);
                return;
            }
            const char *path = json_node_get_string(el);
            if (!web_mod_safe_rel_path(path)) {
                ctx->validation_error =
                    g_strdup_printf("Unsafe path '%s' in mod.json '%s'", path ? path : "", key);
                return;
            }
            if (!g_hash_table_contains(ctx->files, path)) {
                ctx->validation_error =
                    g_strdup_printf("mod.json '%s' references missing file '%s'", key, path);
                return;
            }
        }
    }
    if (!has_styles && !has_scripts && !g_hash_table_contains(ctx->files, "style.css") &&
        !g_hash_table_contains(ctx->files, "mod.js")) {
        ctx->validation_error =
            g_strdup("Mod must define styles/scripts or provide style.css / mod.js");
        return;
    }
    ctx->valid = true;
}

static void wmb_emit_mod_file(WebModBuilderCtx *ctx, const char *rel, const char *content,
                              bool deleted) {
    if (!ctx->stream_sse || ctx->client_gone) return;
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "path");
    json_builder_add_string_value(b, rel ? rel : "");
    json_builder_set_member_name(b, "deleted");
    json_builder_add_boolean_value(b, deleted);
    json_builder_set_member_name(b, "content");
    json_builder_add_string_value(b, content ? content : "");
    json_builder_set_member_name(b, "mod_id");
    json_builder_add_string_value(b, ctx->mod_id ? ctx->mod_id : "");
    json_builder_set_member_name(b, "mod_name");
    json_builder_add_string_value(b, ctx->mod_name ? ctx->mod_name : "");
    json_builder_set_member_name(b, "valid");
    json_builder_add_boolean_value(b, ctx->valid);
    json_builder_set_member_name(b, "validation_error");
    json_builder_add_string_value(b, ctx->validation_error ? ctx->validation_error : "");
    json_builder_set_member_name(b, "files");
    wmb_add_files_obj(b, ctx->files);
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    wmb_emit_sse(ctx, "mod_file", js);
}

static char *wmb_tool_hook(const CommandSpec *spec, const char *argument, const char *body,
                           const char **kind, void *userdata) {
    WebModBuilderCtx *ctx = userdata;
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
    if (g_str_equal(spec->name, "list_files")) {
        *kind = "out";
        g_autoptr(GList) keys = g_hash_table_get_keys(ctx->files);
        if (!keys) {
            return g_strdup("(no files in draft)");
        }
        keys = g_list_sort(keys, (GCompareFunc)g_strcmp0);
        GString *sb = g_string_new(NULL);
        for (GList *l = keys; l; l = l->next) {
            const char *k = l->data;
            const char *v = g_hash_table_lookup(ctx->files, k);
            g_string_append_printf(sb, "- %s (%zu bytes)\n", k, v ? strlen(v) : 0);
        }
        return g_string_free(sb, false);
    }
    if (g_str_equal(spec->name, "get_file")) {
        g_autofree char *rel = g_strstrip(g_strdup(argument ? argument : ""));
        if (!web_mod_safe_rel_path(rel)) {
            *kind = "err";
            return g_strdup_printf("invalid relative path '%s'", rel);
        }
        const char *val = g_hash_table_lookup(ctx->files, rel);
        if (!val) {
            *kind = "err";
            return g_strdup_printf("file not found in draft: %s", rel);
        }
        *kind = "out";
        return g_strdup(val);
    }
    if (g_str_equal(spec->name, "delete_file")) {
        g_autofree char *rel = g_strstrip(g_strdup(argument ? argument : ""));
        if (!web_mod_safe_rel_path(rel)) {
            *kind = "err";
            return g_strdup_printf("invalid relative path '%s'", rel);
        }
        if (g_str_equal(rel, "mod.json")) {
            *kind = "err";
            return g_strdup("cannot delete mod.json");
        }
        if (!g_hash_table_remove(ctx->files, rel)) {
            *kind = "err";
            return g_strdup_printf("file not found in draft: %s", rel);
        }
        ctx->has_draft = true;
        wmb_record_changed(ctx, rel);
        wmb_validate(ctx);
        wmb_emit_mod_file(ctx, rel, "", true);
        *kind = "out";
        return g_strdup_printf("deleted %s (valid=%s%s%s)", rel, ctx->valid ? "yes" : "no",
                               ctx->validation_error ? ", note: " : "",
                               ctx->validation_error ? ctx->validation_error : "");
    }
    if (g_str_equal(spec->name, "set_file")) {
        g_autofree char *rel = g_strstrip(g_strdup(argument ? argument : ""));
        if (!web_mod_safe_rel_path(rel)) {
            *kind = "err";
            return g_strdup_printf("invalid relative path '%s'", rel);
        }
        const char *content = body ? body : "";
        size_t clen = strlen(content);
        if (clen > 512u * 1024u) {
            *kind = "err";
            return g_strdup("file exceeds 512 KB limit");
        }
        if (g_str_has_suffix(rel, ".json")) {
            g_autoptr(JsonParser) jp = json_parser_new();
            g_autoptr(GError) gerr = NULL;
            if (!json_parser_load_from_data(jp, content, (gssize)clen, &gerr)) {
                *kind = "err";
                return g_strdup_printf("invalid JSON in '%s': %s", rel,
                                       gerr ? gerr->message : "parse error");
            }
            if (g_str_equal(rel, "mod.json")) {
                JsonNode *r = json_parser_get_root(jp);
                if (!r || !JSON_NODE_HOLDS_OBJECT(r)) {
                    *kind = "err";
                    return g_strdup("mod.json root must be a JSON object");
                }
                JsonObject *mo = json_node_get_object(r);
                const char *mid = jstr(mo, "id");
                if (mid && *mid && !web_mod_valid_id(mid)) {
                    *kind = "err";
                    return g_strdup_printf("invalid mod id '%s'", mid);
                }
            }
        }
        g_hash_table_replace(ctx->files, g_strdup(rel), g_strdup(content));
        ctx->has_draft = true;
        wmb_record_changed(ctx, rel);
        wmb_validate(ctx);
        wmb_emit_mod_file(ctx, rel, content, false);
        *kind = "out";
        if (ctx->valid) {
            return g_strdup_printf("saved %s (%zu bytes) · valid mod=%s", rel, clen,
                                   ctx->mod_id ? ctx->mod_id : "");
        }
        return g_strdup_printf("saved %s (%zu bytes) · pending: %s", rel, clen,
                               ctx->validation_error ? ctx->validation_error : "incomplete");
    }
    *kind = "err";
    return g_strdup_printf("unsupported builder tool: %s", spec->name);
}

static void handle_api_web_mods_ai_build(ColoServer *srv, srv_sock_t fd, const HttpReq *req) {
    JsonParser *parser = NULL;
    JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
    if (!obj) {
        send_json_error(srv, fd, 400, "Invalid JSON body");
        return;
    }
    const char *user_prompt = jstr(obj, "prompt");
    if (!user_prompt || !*user_prompt) {
        g_object_unref(parser);
        send_json_error(srv, fd, 400, "Missing 'prompt' field");
        return;
    }
    const char *req_mod_id = jstr(obj, "mod_id");
    const char *active_file = jstr(obj, "active_file");
    bool is_new = jbool(obj, "is_new", false);
    const char *accept_hdr = g_hash_table_lookup(req->headers, "accept");
    bool stream_sse = query_has_true(req->query, "stream") ||
                      (json_object_has_member(obj, "stream") &&
                       !json_object_get_null_member(obj, "stream") &&
                       json_object_get_boolean_member(obj, "stream")) ||
                      (accept_hdr && strstr(accept_hdr, "text/event-stream") != NULL);

    g_mutex_lock(&srv->lock);
    if (!config_is_connected(srv->cfg)) {
        g_mutex_unlock(&srv->lock);
        g_object_unref(parser);
        send_json_error(srv, fd, 400,
                        "No LLM provider/model configured yet. Connect a provider first.");
        return;
    }
    ColoConfig run_cfg = {0};
    run_cfg.provider_kind = g_strdup(srv->cfg->provider_kind);
    run_cfg.base_url = g_strdup(srv->cfg->base_url);
    run_cfg.api_key = g_strdup(srv->cfg->api_key);
    run_cfg.model = g_strdup(srv->cfg->model);
    run_cfg.model_explore = g_strdup(srv->cfg->model_explore);
    run_cfg.model_work = g_strdup(srv->cfg->model_work);
    run_cfg.model_review = g_strdup(srv->cfg->model_review);
    run_cfg.model_title = g_strdup(srv->cfg->model_title);
    run_cfg.gladius_bin = g_strdup(srv->cfg->gladius_bin);
    run_cfg.gladius_account = g_strdup(srv->cfg->gladius_account);
    run_cfg.gladius_auto_start = srv->cfg->gladius_auto_start;
    const char *ab_ua = config_effective_user_agent(srv->cfg);
    run_cfg.user_agent = g_strdup(ab_ua ? ab_ua : "");
    run_cfg.effort = g_strdup(srv->cfg->effort ? srv->cfg->effort : "medium");
    run_cfg.context_window = srv->cfg->context_window;
    run_cfg.context_window_manual = srv->cfg->context_window_manual;
    run_cfg.max_tokens = srv->cfg->max_tokens;
    run_cfg.max_tokens_manual = srv->cfg->max_tokens_manual;
    run_cfg.use_primer = srv->cfg->use_primer;
    run_cfg.memo_protocol = srv->cfg->memo_protocol;
    run_cfg.active_provider = g_strdup("");
    ProviderConfig *ap = config_active_provider(srv->cfg);
    g_autofree char *prov_label = g_strdup(
        ap && ap->name ? ap->name : (srv->cfg->provider_kind ? srv->cfg->provider_kind : ""));
    g_autofree char *model_label = g_strdup(run_cfg.model ? run_cfg.model : "");
    g_mutex_unlock(&srv->lock);

    g_autoptr(GString) inst = g_string_new("Installed Web UI mods:\n");
    g_autoptr(GPtrArray) installed = web_mods_scan();
    if (!installed || installed->len == 0) {
        g_string_append(inst, "- (none)\n");
    } else {
        for (guint i = 0; i < installed->len; i++) {
            const WebMod *wm = installed->pdata[i];
            g_string_append_printf(inst, "- %s (%s, %s): %s\n", wm->id ? wm->id : "",
                                   wm->name ? wm->name : "", wm->enabled ? "on" : "off",
                                   wm->description ? wm->description : "");
        }
    }

    WebModBuilderCtx bctx = {
        .mod_id = g_strdup(req_mod_id && *req_mod_id ? req_mod_id : ""),
        .mod_name = g_strdup(""),
        .files = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free),
        .changed_list = g_ptr_array_new_with_free_func(g_free),
        .installed_summary = g_strdup(inst->str),
    };
    if (json_object_has_member(obj, "files") && !json_object_get_null_member(obj, "files")) {
        JsonNode *fn = json_object_get_member(obj, "files");
        if (fn && JSON_NODE_HOLDS_OBJECT(fn)) {
            JsonObject *fobj = json_node_get_object(fn);
            g_autoptr(GList) keys = json_object_get_members(fobj);
            for (GList *l = keys; l; l = l->next) {
                const char *rel = l->data;
                const char *val = jstr(fobj, rel);
                if (rel && val && web_mod_safe_rel_path(rel)) {
                    g_hash_table_replace(bctx.files, g_strdup(rel), g_strdup(val));
                }
            }
        }
    }
    if (g_hash_table_size(bctx.files) > 0) {
        wmb_validate(&bctx);
    }

    ProtocolProfile *prof = profile_new_minimal("Colosseum Web Mod Studio",
                                                "a sandboxed Web UI mod authoring assistant");
    profile_set_say(prof, true, true);
    profile_set_status(prof, true);
    prof->memo = run_cfg.memo_protocol ? MEMO_OPTIONAL : MEMO_OFF;
    prof->enable_todo = false;
    prof->enable_ask = true;
    prof->enable_scratch = false;
    profile_set_command_enabled(prof, "ask", true);
    profile_set_pack_enabled(prof, "web", true);

    profile_add_pack_command(
        prof, "builder", "set_file", "&set_file <rel_path>",
        "Body: complete raw file contents (no outer markdown fences). Creates or replaces a file "
        "in the mod draft (e.g. mod.json, style.css, mod.js) and validates mod.json immediately.",
        true, true, CMD_HANDLER_EXTERNAL, "", 15, true);
    profile_add_pack_command(prof, "builder", "get_file", "&get_file <rel_path>",
                             "Read a file from the current mod draft.", true, false,
                             CMD_HANDLER_EXTERNAL, "", 10, true);
    profile_add_pack_command(prof, "builder", "list_files", "&list_files",
                             "List all files in the current mod draft with byte sizes.", false,
                             false, CMD_HANDLER_EXTERNAL, "", 10, true);
    profile_add_pack_command(prof, "builder", "delete_file", "&delete_file <rel_path>",
                             "Delete a non-manifest file from the current mod draft.", true, false,
                             CMD_HANDLER_EXTERNAL, "", 10, true);
    profile_add_pack_command(prof, "builder", "list_installed", "&list_installed",
                             "List installed Web UI mods.", false, false, CMD_HANDLER_EXTERNAL, "",
                             10, true);

    g_autoptr(GString) sys = g_string_new(NULL);
    g_string_append_printf(
        sys,
        "You are Colosseum Web Mod Studio, a sandboxed assistant that builds polished, reliable "
        "Colosseum Web UI mods using CSS and native ES modules via `window.ColoUI` (v1).\n\n"
        "## Rules\n"
        "1. You have NO host shell or filesystem access — only `&set_file`, `&get_file`, "
        "`&list_files`, `&delete_file`, `&list_installed`, `&web`, `&fetch`, `&ask`, and `&final`.\n"
        "2. Use `&web` and `&fetch` if you need up-to-date browser Web APIs, CSS features, or "
        "external docs.\n"
        "3. Use `&ask` when key design choices or behavior are ambiguous and the user did not "
        "tell you to choose defaults. Do not re-ask answered questions.\n"
        "4. Always write complete files via `&set_file <rel_path>` with raw file text (never wrap "
        "the whole file in outer markdown fences). Keep `mod.json` valid JSON with lowercase slug "
        "`id` (`[a-z0-9][a-z0-9_-]{0,63}`), `name`, `version`, `description`, `enabled: true`, "
        "`order`, `styles: [...]`, and `scripts: [...]`. Make sure every file listed in `styles` "
        "or `scripts` is created via `&set_file`.\n"
        "5. Mod JS runs as a native ES module loaded via `/mods/<id>/<file>`. Export `default` "
        "(or `init(ColoUI)`). Never use Node.js APIs, bundlers, or bare npm imports. Handle "
        "errors gracefully and escape dynamic HTML with `ColoUI.escapeHtml()`.\n"
        "   - For custom multi-control topbar widgets (timers, badges, segmented toggles), use "
        "`ColoUI.registerTopbarWidget({ id, className?, title?, render(el) })` instead of hiding "
        "`registerTopbarAction` buttons with a `MutationObserver`.\n"
        "   - For `ColoUI.registerSlashCommand({ name, hint, arg?: boolean, run(arg, raw) })`, "
        "`arg` is a boolean (`true` if the command accepts arguments).\n"
        "6. Scope CSS classes/ids with your mod id prefix (e.g. `.my-mod-*`) and reuse Colosseum "
        "theme CSS variables so mods look native across all 30 dark/light themes: `--ink`, "
        "`--panel`, `--raised`, `--border`, `--muted`, `--text`, `--accent`, `--added`, `--removed`, "
        "`--surface-1`, `--surface-2`, `--hairline`, `--radius-sm`, `--radius-md`, `--font-mono`.\n"
        "7. Clean up timers/listeners carefully when views hide, persist settings via "
        "`ColoUI.storage(\"<id>\")`, and never mutate unrelated core elements destructively.\n"
        "8. STRICT ENGLISH OUTPUT: Write ALL mod files (`mod.json`, CSS, JS, comments, labels) "
        "strictly in English — even if the user writes in another language. Reply in the user's "
        "language in `&ask` and `&final`.\n"
        "9. After writing all files and confirming `mod.json` is valid, summarize what you built "
        "(files, slash commands, UI hooks, usage) in `&final`, followed by `&end`.\n\n"
        "## Official Colosseum Web Mods Documentation\n%s\n",
        docs_web_mods_md_size > 0 ? (const char *)docs_web_mods_md_data : "");
    profile_set_system_prompt(prof, sys->str, false);

    g_autoptr(GString) msg = g_string_new(NULL);
    if (bctx.mod_id && *bctx.mod_id) {
        g_string_append_printf(msg, "Current mod id: %s\n", bctx.mod_id);
    }
    if (is_new || !bctx.mod_id || !*bctx.mod_id || g_str_equal(bctx.mod_id, "my-mod")) {
        if (is_new || !bctx.mod_id || !*bctx.mod_id) {
            g_string_append(
                msg,
                "NOTE: You are creating a NEW mod from a starter scaffold — replace the "
                "placeholder id `my-mod` with a descriptive lowercase slug matching the feature "
                "(e.g. `pomodoro-timer`, `zen-mode`, `quick-snippets`), and use that same id "
                "consistently in `mod.json`, CSS class prefixes, and `ColoUI.storage(...)`.\n");
        }
    }
    if (active_file && *active_file) {
        g_string_append_printf(msg, "Active editor tab: %s\n", active_file);
    }
    if (g_hash_table_size(bctx.files) > 0) {
        g_string_append(msg, "\nCurrent mod draft files:\n");
        g_autoptr(GList) keys = g_hash_table_get_keys(bctx.files);
        keys = g_list_sort(keys, (GCompareFunc)g_strcmp0);
        for (GList *l = keys; l; l = l->next) {
            const char *rel = l->data;
            const char *val = g_hash_table_lookup(bctx.files, rel);
            g_autofree char *esc_val = tools_escape_sigils(val ? val : "");
            g_string_append_printf(msg, "\n--- FILE: %s ---\n%s\n", rel, esc_val);
        }
    } else {
        g_string_append(msg, "\nCurrent mod draft: (empty — creating a new mod from scratch)\n");
    }
    if (json_object_has_member(obj, "history") && !json_object_get_null_member(obj, "history")) {
        JsonNode *hn = json_object_get_member(obj, "history");
        if (JSON_NODE_HOLDS_ARRAY(hn)) {
            JsonArray *arr = json_node_get_array(hn);
            guint n = json_array_get_length(arr);
            guint start = n > 8 ? n - 8 : 0;
            if (n > 0) {
                g_string_append(msg, "\nRecent builder conversation:\n");
                for (guint i = start; i < n; i++) {
                    JsonNode *el = json_array_get_element(arr, i);
                    if (el && JSON_NODE_HOLDS_OBJECT(el)) {
                        JsonObject *ho = json_node_get_object(el);
                        const char *r = jstr(ho, "role");
                        const char *t = jstr(ho, "text");
                        if (t && *t) {
                            g_autofree char *snip = g_strndup(t, 600);
                            g_string_append_printf(msg, "[%s]: %s\n", r ? r : "user", snip);
                        }
                    }
                }
            }
        }
    }
    g_string_append_printf(msg, "\nUser request:\n%s", user_prompt);

    g_autofree char *sandbox_dir = g_dir_make_tmp("colo-modbuild-ws-XXXXXX", NULL);
    Session tmp_s;
    if (!session_open(&tmp_s, sandbox_dir ? sandbox_dir : ".", ":memory:")) {
        g_autofree char *serr = g_strdup(tmp_s.error);
        session_close(&tmp_s);
        profile_free(prof);
        if (sandbox_dir) srv_rm_tree_no_follow(sandbox_dir);
        g_free(bctx.mod_id);
        g_free(bctx.mod_name);
        g_hash_table_unref(bctx.files);
        g_ptr_array_unref(bctx.changed_list);
        g_free(bctx.validation_error);
        g_free(bctx.installed_summary);
        g_free(run_cfg.provider_kind);
        g_free(run_cfg.base_url);
        g_free(run_cfg.api_key);
        g_free(run_cfg.model);
        g_free(run_cfg.model_explore);
        g_free(run_cfg.model_work);
        g_free(run_cfg.model_review);
        g_free(run_cfg.model_title);
        g_free(run_cfg.gladius_bin);
        g_free(run_cfg.gladius_account);
        g_free(run_cfg.user_agent);
        g_free(run_cfg.effort);
        g_free(run_cfg.active_provider);
        g_object_unref(parser);
        send_json_error(srv, fd, 500, serr ? serr : "Failed to open builder sandbox session");
        return;
    }

    gint64 t0 = g_get_monotonic_time();
    bctx.stream_sse = stream_sse;
    bctx.fd = fd;
    bctx.t0 = t0;
    if (stream_sse) {
        g_autoptr(GString) hdr = g_string_new(NULL);
        g_string_append(hdr,
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: text/event-stream; charset=utf-8\r\n"
                        "Cache-Control: no-cache\r\n"
                        "X-Accel-Buffering: no\r\n");
        append_cors_header(hdr, srv, false);
        g_string_append(hdr, "Connection: close\r\n\r\n");
        if (!sock_send_all(fd, hdr->str, hdr->len)) {
            bctx.client_gone = true;
        } else {
            g_autoptr(JsonBuilder) sb = json_builder_new();
            json_builder_begin_object(sb);
            json_builder_set_member_name(sb, "provider");
            json_builder_add_string_value(sb, prov_label ? prov_label : "");
            json_builder_set_member_name(sb, "model");
            json_builder_add_string_value(sb, model_label ? model_label : "");
            json_builder_set_member_name(sb, "kind");
            json_builder_add_string_value(sb, "web-mod");
            json_builder_end_object(sb);
            g_autofree char *sjs = json_build_to_string(sb);
            wmb_emit_sse(&bctx, "start", sjs);
        }
    }

    tmp_s.interactive = true;
    Agent *ag = agent_new(&tmp_s, &run_cfg, prof);
    bctx.agent = ag;
    srv_track_ephemeral_agent(srv, ag);
    agent_set_external_tool_hook(ag, wmb_tool_hook, &bctx);
    session_note(&tmp_s, user_prompt);
    AgentCallbacks cb = {
        .on_status = stream_sse ? wmb_on_status : NULL,
        .on_say_stream = stream_sse ? wmb_on_say : NULL,
        .on_reasoning_stream = stream_sse ? wmb_on_reasoning : NULL,
        .on_tool_start = stream_sse ? wmb_on_tool_start : NULL,
        .on_tool_result = stream_sse ? wmb_on_tool_result : NULL,
        .on_step_done = stream_sse ? wmb_on_step_done : NULL,
        .userdata = &bctx,
    };
    AgentOutcome out = bctx.client_gone ? AGENT_CANCELLED : agent_run_user(ag, msg->str, &cb);
    srv_untrack_ephemeral_agent(srv, ag);
    g_clear_pointer(&bctx.last_reason_text, g_free);
    g_clear_pointer(&bctx.last_say_text, g_free);
    gint64 elapsed_ms = (g_get_monotonic_time() - t0) / 1000;
    g_autofree char *say = session_latest(&tmp_s, "say");
    g_autofree char *ask_question = NULL;
    g_autofree char *ask_body = NULL;
    if (out == AGENT_WAITING_ASK) {
        g_autoptr(GPtrArray) tevs = session_turn_events(&tmp_s);
        for (guint i = 0; tevs && i < tevs->len; i++) {
            const Event *e = tevs->pdata[i];
            if (e->kind && g_str_equal(e->kind, "ask") && e->body && *e->body) {
                const char *nl = strchr(e->body, '\n');
                ask_question =
                    nl ? g_strndup(e->body, (size_t)(nl - e->body)) : g_strdup(e->body);
                ask_body = nl ? g_strdup(nl + 1) : g_strdup("");
                break;
            }
        }
    }

    wmb_validate(&bctx);
    bool has_reply = (say && *say);
    bool build_ok = (out == AGENT_WAITING_ASK) || (out == AGENT_DONE && (bctx.has_draft || has_reply));
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "ok");
    json_builder_add_boolean_value(b, build_ok);
    json_builder_set_member_name(b, "outcome");
    json_builder_add_string_value(b, out == AGENT_DONE          ? "done"
                                     : out == AGENT_WAITING_ASK ? "ask"
                                     : out == AGENT_CANCELLED   ? "cancelled"
                                                                : "error");
    if (out == AGENT_WAITING_ASK && ask_question && *ask_question) {
        json_builder_set_member_name(b, "ask");
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "question");
        json_builder_add_string_value(b, ask_question);
        json_builder_set_member_name(b, "body");
        json_builder_add_string_value(b, ask_body ? ask_body : "");
        json_builder_end_object(b);
    }
    json_builder_set_member_name(b, "has_draft");
    json_builder_add_boolean_value(b, bctx.has_draft);
    json_builder_set_member_name(b, "mod_id");
    json_builder_add_string_value(b, bctx.mod_id ? bctx.mod_id : "");
    json_builder_set_member_name(b, "mod_name");
    json_builder_add_string_value(b, bctx.mod_name ? bctx.mod_name : "");
    json_builder_set_member_name(b, "valid");
    json_builder_add_boolean_value(b, bctx.valid);
    json_builder_set_member_name(b, "validation_error");
    json_builder_add_string_value(b, bctx.validation_error ? bctx.validation_error : "");
    json_builder_set_member_name(b, "files");
    wmb_add_files_obj(b, bctx.files);
    json_builder_set_member_name(b, "changed_files");
    json_builder_begin_array(b);
    for (guint i = 0; i < bctx.changed_list->len; i++) {
        json_builder_add_string_value(b, bctx.changed_list->pdata[i]);
    }
    json_builder_end_array(b);
    json_builder_set_member_name(b, "message");
    json_builder_add_string_value(b, say ? say : "");
    json_builder_set_member_name(b, "provider");
    json_builder_add_string_value(b, prov_label ? prov_label : "");
    json_builder_set_member_name(b, "model");
    json_builder_add_string_value(b, model_label ? model_label : "");
    json_builder_set_member_name(b, "elapsed_ms");
    json_builder_add_int_value(b, elapsed_ms);
    if (out == AGENT_CANCELLED) {
        json_builder_set_member_name(b, "error");
        json_builder_add_string_value(b, "Cancelled.");
    } else if (out == AGENT_ERROR && ag->last_error) {
        json_builder_set_member_name(b, "error");
        json_builder_add_string_value(b, ag->last_error);
    } else if (!build_ok) {
        json_builder_set_member_name(b, "error");
        json_builder_add_string_value(b, "Builder finished without a response");
    }
    json_builder_set_member_name(b, "stats");
    json_add_stats_obj(b, &ag->stats);
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);

    bctx.agent = NULL;
    agent_free(ag);
    session_close(&tmp_s);
    if (sandbox_dir) srv_rm_tree_no_follow(sandbox_dir);
    g_free(bctx.mod_id);
    g_free(bctx.mod_name);
    g_hash_table_unref(bctx.files);
    g_ptr_array_unref(bctx.changed_list);
    g_free(bctx.validation_error);
    g_free(bctx.installed_summary);
    g_free(run_cfg.provider_kind);
    g_free(run_cfg.base_url);
    g_free(run_cfg.api_key);
    g_free(run_cfg.model);
    g_free(run_cfg.model_explore);
    g_free(run_cfg.model_work);
    g_free(run_cfg.model_review);
    g_free(run_cfg.model_title);
    g_free(run_cfg.gladius_bin);
    g_free(run_cfg.gladius_account);
    g_free(run_cfg.user_agent);
    g_free(run_cfg.effort);
    g_free(run_cfg.active_provider);
    g_object_unref(parser);

    if (stream_sse) {
        wmb_emit_sse(&bctx, "done", js);
    } else {
        send_json(srv, fd, out == AGENT_ERROR ? 500 : 200, js);
    }
}
#endif

static void handle_api_packs_post(ColoServer *srv, srv_sock_t fd, const HttpReq *req) {
    JsonParser *parser = NULL;
    JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
    if (!obj) {
        send_json_error(srv, fd, 400, "Invalid JSON body");
        return;
    }
    const char *name = jstr(obj, "name");
    if (!name || !profile_valid_slug(name)) {
        g_object_unref(parser);
        send_json_error(srv, fd, 400,
                        "Pack 'name' must start with alphanumeric and use only [a-zA-Z0-9_-]");
        return;
    }
    const char *desc = jstr(obj, "description");
    const char *instr = jstr(obj, "instructions");
    const char *scope = jstr(obj, "scope"); // "global" (default) or "workspace"
    bool enabled = jbool(obj, "enabled", true);

    g_mutex_lock(&srv->lock);
    if (srv->busy) {
        g_mutex_unlock(&srv->lock);
        g_object_unref(parser);
        send_json_error(srv, fd, 409, "Cannot modify packs while a turn is running");
        return;
    }
    if (scope && g_ascii_strcasecmp(scope, "workspace") == 0 && server_no_workspace_locked(srv)) {
        g_mutex_unlock(&srv->lock);
        g_object_unref(parser);
        send_json_error(srv, fd, 403,
                        "Workspace pack mutations are disabled (--no-workspace)");
        return;
    }
    PackInfo *existing = profile_find_pack(srv->prof, name);
    if (existing && existing->builtin) {
        g_mutex_unlock(&srv->lock);
        g_object_unref(parser);
        send_json_error(srv, fd, 400, "Cannot overwrite built-in pack");
        return;
    }

    bool is_agent = jbool(obj, "is_agent", false);
    g_autofree char *target_path = NULL;
    if (scope && g_ascii_strcasecmp(scope, "workspace") == 0) {
        g_autofree char *wdir = is_agent ? profile_workspace_agents_dir(srv->session->path)
                                         : profile_workspace_packs_dir(srv->session->path);
        target_path = g_strdup_printf("%s/%s.ini", wdir, name);
    } else if (existing && existing->source_path && *existing->source_path) {
        target_path = g_strdup(existing->source_path);
    } else {
        g_autofree char *gdir = is_agent ? profile_agents_dir() : profile_packs_dir();
        target_path = g_strdup_printf("%s/%s.ini", gdir, name);
    }

    PackInfo *pk = profile_upsert_custom_pack(srv->prof, name, desc ? desc : "",
                                              instr ? instr : "", enabled, target_path);
    if (pk) {
        const char *aname = jstr(obj, "agent_name");
        const char *arole = jstr(obj, "role_description");
        if (!arole) {
            arole = jstr(obj, "role");
        }
        const char *sprompt = jstr(obj, "system_prompt");
        bool rprompt = jbool(obj, "replace_system_prompt", jbool(obj, "replace_prompt", false));
        const char *ppacks = jstr(obj, "preset_packs");
        const char *fen = jstr(obj, "force_enable_packs");
        if (!fen) {
            fen = jstr(obj, "enable_packs");
        }
        const char *fdis = jstr(obj, "force_disable_packs");
        if (!fdis) {
            fdis = jstr(obj, "disable_packs");
        }
        const char *penable = jstr(obj, "preset_enable");
        const char *pdisable = jstr(obj, "preset_disable");
        int wake_iv = (int)jint(obj, "wake_interval_sec", jint(obj, "wake_interval", 0));
        const char *wprompt = jstr(obj, "wake_prompt");
        if (is_agent || aname || arole || sprompt || ppacks || fen || fdis || penable ||
            pdisable || wake_iv > 0) {
            profile_set_pack_agent(pk, is_agent, aname, arole, sprompt, rprompt, false, false,
                                   ppacks, penable, pdisable, wake_iv, wprompt, false, 0);
            profile_set_pack_forced_packs(pk, fen, fdis);
        }
    }
    profile_clear_pack_commands(srv->prof, name);

    if (json_object_has_member(obj, "commands") && !json_object_get_null_member(obj, "commands")) {
        JsonNode *cn = json_object_get_member(obj, "commands");
        if (JSON_NODE_HOLDS_ARRAY(cn)) {
            JsonArray *arr = json_node_get_array(cn);
            guint n = json_array_get_length(arr);
            for (guint i = 0; i < n; i++) {
                JsonNode *el = json_array_get_element(arr, i);
                if (!el || !JSON_NODE_HOLDS_OBJECT(el)) {
                    continue;
                }
                JsonObject *co = json_node_get_object(el);
                const char *cname = jstr(co, "name");
                if (!cname || !profile_valid_slug(cname)) {
                    continue;
                }
                const char *sig = jstr(co, "signature");
                const char *cdesc = jstr(co, "description");
                bool hdr = jbool(co, "takes_header", true);
                bool body = jbool(co, "takes_body", false);
                bool cen = enabled && jbool(co, "enabled", true);
                int timeout = (int)jint(co, "timeout", 30);
                const char *hstr = jstr(co, "handler");
                const char *target = jstr(co, "target");
                bool ends_turn = jbool(co, "ends_turn", false);
                bool is_terminal = jbool(co, "terminal", false);
                bool pauses_turn = jbool(co, "pauses_turn", false);
                bool is_passive = jbool(co, "passive", false);
                bool is_singleton = jbool(co, "singleton", false);
                bool is_raw_body = jbool(co, "raw_body", false);
                const char *effects_csv = jstr(co, "effects");
                CustomCommandHandler hkind = CMD_HANDLER_EXTERNAL;
                if (hstr && g_ascii_strcasecmp(hstr, "lua") == 0) {
                    hkind = CMD_HANDLER_LUA;
                } else if (hstr && g_ascii_strcasecmp(hstr, "exec") == 0) {
                    hkind = CMD_HANDLER_EXEC;
                } else if (hstr && g_ascii_strcasecmp(hstr, "webhook") == 0) {
                    hkind = CMD_HANDLER_WEBHOOK;
                } else if (hstr && (g_ascii_strcasecmp(hstr, "event") == 0 ||
                                    g_ascii_strcasecmp(hstr, "log") == 0 ||
                                    g_ascii_strcasecmp(hstr, "none") == 0)) {
                    hkind = CMD_HANDLER_EVENT;
                } else if (!hstr && (is_terminal || is_passive)) {
                    hkind = CMD_HANDLER_EVENT;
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
                profile_add_pack_command(srv->prof, name, cname, sig, cdesc, hdr, body, hkind,
                                         target ? target : "", timeout, cen);
                profile_set_command_control(srv->prof, cname, role, ends_turn, is_singleton,
                                            is_raw_body, eff_flags);
            }
        }
    }

    char serr[256] = {0};
    bool saved = profile_save_pack_file(srv->prof, name, target_path, serr, sizeof serr);
    agent_refresh_system_prompt(srv->agent);

    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "ok");
    json_builder_add_boolean_value(b, saved);
    if (!saved) {
        json_builder_set_member_name(b, "error");
        json_builder_add_string_value(b, serr);
    }
    json_builder_set_member_name(b, "packs");
    json_add_packs_array(b, srv->prof);
    json_builder_set_member_name(b, "agents");
    json_add_agents_array(b, srv->prof);
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    g_mutex_unlock(&srv->lock);
    g_object_unref(parser);
    send_json(srv, fd, saved ? 200 : 500, js);
}

// ---------- Concurrent Multi-Session Agent Pool ----------

static ColoConfig *clone_server_config_locked(const ColoConfig *src) {
    ColoConfig *c = g_new0(ColoConfig, 1);
    if (!src) {
        return c;
    }
    c->provider_kind = g_strdup(src->provider_kind ? src->provider_kind : "openai");
    c->base_url = g_strdup(src->base_url ? src->base_url : "");
    c->api_key = g_strdup(src->api_key ? src->api_key : "");
    c->model = g_strdup(src->model ? src->model : "");
    c->model_explore = g_strdup(src->model_explore ? src->model_explore : "");
    c->model_work = g_strdup(src->model_work ? src->model_work : "");
    c->model_review = g_strdup(src->model_review ? src->model_review : "");
    c->model_title = g_strdup(src->model_title ? src->model_title : "");
    c->gladius_bin = g_strdup(src->gladius_bin ? src->gladius_bin : "");
    c->gladius_account = g_strdup(src->gladius_account ? src->gladius_account : "");
    c->gladius_auto_start = src->gladius_auto_start;
    const char *eff_ua = config_effective_user_agent(src);
    c->user_agent = g_strdup(eff_ua ? eff_ua : "");
    c->effort = g_strdup(src->effort ? src->effort : "medium");
    c->max_tokens = src->max_tokens;
    c->max_tokens_manual = src->max_tokens_manual;
    c->context_window = src->context_window;
    c->context_window_manual = src->context_window_manual;
    c->models_file = g_strdup(src->models_file ? src->models_file : "");
    c->no_models_db = src->no_models_db;
    c->show_reasoning = src->show_reasoning;
    c->memo_protocol = src->memo_protocol;
    c->use_primer = src->use_primer;
    c->auto_title = src->auto_title;
    c->disabled_packs = g_strdup(src->disabled_packs ? src->disabled_packs : "");
    c->disabled_commands = g_strdup(src->disabled_commands ? src->disabled_commands : "");
    c->enabled_commands = g_strdup(src->enabled_commands ? src->enabled_commands : "");
    c->active_agent = g_strdup(src->active_agent ? src->active_agent : "coding");
    c->active_provider = g_strdup(src->active_provider ? src->active_provider : "");
    return c;
}

static bool pool_valid_key(const char *key) {
    if (!key || !*key) {
        return false;
    }
    size_t len = strlen(key);
    if (len > 128) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)key[i];
        if (ch < 0x20 || ch == '/' || ch == '\\') {
            return false;
        }
    }
    return true;
}

static void pooled_session_free(PooledSession *ps) {
    if (!ps) {
        return;
    }
    if (ps->turn_thread) {
        g_thread_join(ps->turn_thread);
        ps->turn_thread = NULL;
    }
    if (ps->agent) {
        agent_free(ps->agent);
        ps->agent = NULL;
    }
    server_free_ext_hook_ctx(&ps->ext_hook_ctx);
    session_close(&ps->session);
    config_free(ps->cfg);
    g_free(ps->key);
    g_free(ps->last_error);
    g_free(ps->last_say);
    g_free(ps->last_tool_output);
    g_free(ps->pending_ask_question);
    g_free(ps->pending_ask_body);
    g_mutex_clear(&ps->lock);
    g_cond_clear(&ps->done_cond);
    g_free(ps);
}

static const char *outcome_to_str(AgentOutcome out) {
    switch (out) {
    case AGENT_DONE:
        return "done";
    case AGENT_WAITING_ASK:
        return "ask";
    case AGENT_CANCELLED:
        return "cancelled";
    default:
        return "error";
    }
}

static void pool_detect_pending_ask_locked(PooledSession *ps) {
    g_clear_pointer(&ps->pending_ask_question, g_free);
    g_clear_pointer(&ps->pending_ask_body, g_free);
    ps->pending_ask_id = 0;
    g_autoptr(GPtrArray) evs = session_turn_events(&ps->session);
    for (guint i = 0; evs && i < evs->len; i++) {
        Event *e = evs->pdata[i];
        if (g_str_equal(e->kind, "ask") && (!e->answer || !*e->answer)) {
            ps->pending_ask_id = e->id;
            const char *nl = strchr(e->body, '\n');
            ps->pending_ask_question =
                nl ? g_strndup(e->body, (size_t)(nl - e->body)) : g_strdup(e->body);
            ps->pending_ask_body = nl ? g_strdup(nl + 1) : g_strdup("");
            break;
        }
    }
}

static PooledSession *pool_acquire_session(ColoServer *srv, const char *key, bool create,
                                           char *err, size_t err_size) {
    if (!pool_valid_key(key)) {
        if (err && err_size) {
            snprintf(err, err_size, "Invalid session_id");
        }
        return NULL;
    }
    PooledSession *evicted = NULL;
    g_mutex_lock(&srv->pool_lock);
    PooledSession *ps = g_hash_table_lookup(srv->session_pool, key);
    if (ps) {
        g_atomic_int_inc(&ps->refcount);
        g_mutex_unlock(&srv->pool_lock);
        g_mutex_lock(&ps->lock);
        ps->last_active_us = g_get_monotonic_time();
        g_mutex_unlock(&ps->lock);
        return ps;
    }
    if (!create) {
        g_mutex_unlock(&srv->pool_lock);
        if (err && err_size) {
            snprintf(err, err_size, "Pooled session not found");
        }
        return NULL;
    }
    if (g_hash_table_size(srv->session_pool) >= (guint)srv->max_concurrent_sessions) {
        PooledSession *victim = NULL;
        gint64 victim_last = 0;
        GHashTableIter it;
        gpointer k, v;
        g_hash_table_iter_init(&it, srv->session_pool);
        while (g_hash_table_iter_next(&it, &k, &v)) {
            PooledSession *cand = v;
            if (g_atomic_int_get(&cand->refcount) > 0) {
                continue;
            }
            if (g_mutex_trylock(&cand->lock)) {
                bool idle = !cand->busy;
                gint64 last_us = cand->last_active_us;
                g_mutex_unlock(&cand->lock);
                if (idle && (!victim || last_us < victim_last)) {
                    victim = cand;
                    victim_last = last_us;
                }
            }
        }
        if (!victim) {
            g_mutex_unlock(&srv->pool_lock);
            if (err && err_size) {
                snprintf(err, err_size, "Session pool full (max %d concurrent sessions)",
                         srv->max_concurrent_sessions);
            }
            return NULL;
        }
        g_hash_table_steal(srv->session_pool, victim->key);
        evicted = victim;
    }
    g_mutex_unlock(&srv->pool_lock);

    if (evicted) {
        pooled_session_free(evicted);
    }

    g_mutex_lock(&srv->lock);
    ColoConfig *cfg_copy = clone_server_config_locked(srv->cfg);
    ProtocolProfile *prof_copy = profile_clone(srv->prof);
    bool no_ws = server_no_workspace_locked(srv);
    if (no_ws && prof_copy) {
        prof_copy->no_workspace = true;
    }
    g_autofree char *ws_root = g_strdup(srv->session->path ? srv->session->path : ".");
    g_mutex_unlock(&srv->lock);

    PooledSession *np = g_new0(PooledSession, 1);
    np->key = g_strdup(key);
    np->cfg = cfg_copy;
    g_mutex_init(&np->lock);
    g_cond_init(&np->done_cond);
    np->last_active_us = g_get_monotonic_time();
    if (!session_open(&np->session, ws_root, ":memory:")) {
        if (err && err_size) {
            snprintf(err, err_size, "%s", np->session.error);
        }
        session_close(&np->session);
        profile_free(prof_copy);
        config_free(cfg_copy);
        g_free(np->key);
        g_mutex_clear(&np->lock);
        g_cond_clear(&np->done_cond);
        g_free(np);
        return NULL;
    }
    np->session.interactive = true;
    np->agent = agent_new(&np->session, np->cfg, prof_copy);
    np->prof = np->agent->profile;
    np->ext_hook_ctx.srv = srv;
    np->ext_hook_ctx.agent = np->agent;
    np->ext_hook_ctx.session_key = g_strdup(np->key);
    agent_set_external_tool_hook(np->agent, srv_external_tool_hook, &np->ext_hook_ctx);
    g_atomic_int_set(&np->refcount, 1);

    PooledSession *evicted2 = NULL;
    g_mutex_lock(&srv->pool_lock);
    PooledSession *race = g_hash_table_lookup(srv->session_pool, key);
    if (race) {
        g_atomic_int_inc(&race->refcount);
        g_mutex_unlock(&srv->pool_lock);
        g_mutex_lock(&race->lock);
        race->last_active_us = g_get_monotonic_time();
        g_mutex_unlock(&race->lock);
        pooled_session_free(np);
        return race;
    }
    if (g_hash_table_size(srv->session_pool) >= (guint)srv->max_concurrent_sessions) {
        PooledSession *victim = NULL;
        gint64 victim_last = 0;
        GHashTableIter it;
        gpointer k, v;
        g_hash_table_iter_init(&it, srv->session_pool);
        while (g_hash_table_iter_next(&it, &k, &v)) {
            PooledSession *cand = v;
            if (g_atomic_int_get(&cand->refcount) > 0) {
                continue;
            }
            if (g_mutex_trylock(&cand->lock)) {
                bool idle = !cand->busy;
                gint64 last_us = cand->last_active_us;
                g_mutex_unlock(&cand->lock);
                if (idle && (!victim || last_us < victim_last)) {
                    victim = cand;
                    victim_last = last_us;
                }
            }
        }
        if (!victim) {
            g_mutex_unlock(&srv->pool_lock);
            pooled_session_free(np);
            if (err && err_size) {
                snprintf(err, err_size, "Session pool full (max %d concurrent sessions)",
                         srv->max_concurrent_sessions);
            }
            return NULL;
        }
        g_hash_table_steal(srv->session_pool, victim->key);
        evicted2 = victim;
    }
    g_hash_table_insert(srv->session_pool, np->key, np);
    g_mutex_unlock(&srv->pool_lock);
    if (evicted2) {
        pooled_session_free(evicted2);
    }
    return np;
}

static void pool_release_session(ColoServer *srv, PooledSession *ps) {
    (void)srv;
    if (!ps) {
        return;
    }
    g_atomic_int_add(&ps->refcount, -1);
}

typedef struct {
    ColoServer *srv;
    PooledSession *ps;
    char *prompt;
    char *ask_title;
    bool is_ask_resume;
} PoolTurnJob;

static void pool_cb_on_tool_result(const char *name, const char *argument, const char *kind,
                                   const char *output, void *userdata) {
    PoolTurnJob *job = userdata;
    PooledSession *ps = job->ps;
    g_mutex_lock(&ps->lock);
    g_free(ps->last_tool_output);
    ps->last_tool_output = g_strdup(output ? output : "");
    ps->last_active_us = g_get_monotonic_time();
    g_mutex_unlock(&ps->lock);

    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "session_key");
    json_builder_add_string_value(b, ps->key);
    json_builder_set_member_name(b, "name");
    json_builder_add_string_value(b, name ? name : "");
    json_builder_set_member_name(b, "argument");
    json_builder_add_string_value(b, argument ? argument : "");
    json_builder_set_member_name(b, "kind");
    json_builder_add_string_value(b, kind ? kind : "out");
    json_builder_set_member_name(b, "output");
    json_builder_add_string_value(b, output ? output : "");
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    g_mutex_lock(&job->srv->lock);
    broadcast_sse_locked(job->srv, 0, "tool_result", js);
    g_mutex_unlock(&job->srv->lock);
}

static gpointer pool_turn_thread(gpointer data) {
    PoolTurnJob *job = data;
    ColoServer *srv = job->srv;
    PooledSession *ps = job->ps;
    AgentCallbacks cb = {
        .on_tool_result = pool_cb_on_tool_result,
        .userdata = job,
    };
    AgentOutcome out;
    if (job->is_ask_resume) {
        out = agent_resume_ask(ps->agent, job->ask_title ? job->ask_title : "", job->prompt, &cb);
    } else {
        out = agent_run_user(ps->agent, job->prompt, &cb);
    }
    while (out == AGENT_DONE && agent_queue_len(ps->agent) > 0) {
        g_autofree char *q_disp = NULL;
        g_autofree char *q_model = NULL;
        if (!agent_queue_pop_all_ex(ps->agent, &q_disp, &q_model) || !q_model || !*q_model) {
            break;
        }
        session_note_ex(&ps->session, q_disp, q_model);
        out = agent_run_user(ps->agent, q_model, &cb);
    }
    g_autofree char *say = session_latest(&ps->session, "say");
    g_mutex_lock(&ps->lock);
    ps->last_outcome = out;
    g_free(ps->last_say);
    ps->last_say = g_strdup(say ? say : "");
    g_free(ps->last_error);
    ps->last_error = (out == AGENT_ERROR)
                         ? g_strdup((ps->agent->last_error && *ps->agent->last_error)
                                        ? ps->agent->last_error
                                        : "Request failed")
                         : NULL;
    if (out == AGENT_WAITING_ASK) {
        pool_detect_pending_ask_locked(ps);
    } else {
        ps->pending_ask_id = 0;
        g_clear_pointer(&ps->pending_ask_question, g_free);
        g_clear_pointer(&ps->pending_ask_body, g_free);
    }
    ps->busy = false;
    ps->last_active_us = g_get_monotonic_time();
    g_cond_broadcast(&ps->done_cond);

    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "session_key");
    json_builder_add_string_value(b, ps->key);
    json_builder_set_member_name(b, "outcome");
    json_builder_add_string_value(b, outcome_to_str(out));
    json_builder_set_member_name(b, "say");
    json_builder_add_string_value(b, ps->last_say ? ps->last_say : "");
    json_builder_set_member_name(b, "last_tool_output");
    json_builder_add_string_value(b, ps->last_tool_output ? ps->last_tool_output : "");
    if (ps->last_error && *ps->last_error) {
        json_builder_set_member_name(b, "error");
        json_builder_add_string_value(b, ps->last_error);
    }
    json_builder_set_member_name(b, "stats");
    json_add_stats_obj(b, &ps->agent->stats);
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    g_mutex_unlock(&ps->lock);

    g_mutex_lock(&srv->lock);
    broadcast_sse_locked(srv, 0, "done", js);
    g_mutex_unlock(&srv->lock);

    g_free(job->prompt);
    g_free(job->ask_title);
    g_free(job);
    pool_release_session(srv, ps);
    return NULL;
}

static void pool_send_wait_result_locked(ColoServer *srv, srv_sock_t fd, PooledSession *ps) {
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "ok");
    json_builder_add_boolean_value(b, TRUE);
    json_builder_set_member_name(b, "session_id");
    json_builder_add_string_value(b, ps->key);
    json_builder_set_member_name(b, "outcome");
    json_builder_add_string_value(b, outcome_to_str(ps->last_outcome));
    json_builder_set_member_name(b, "say");
    json_builder_add_string_value(b, ps->last_say ? ps->last_say : "");
    json_builder_set_member_name(b, "last_tool_output");
    json_builder_add_string_value(b, ps->last_tool_output ? ps->last_tool_output : "");
    if (ps->last_error && *ps->last_error) {
        json_builder_set_member_name(b, "error");
        json_builder_add_string_value(b, ps->last_error);
    }
    if (ps->pending_ask_id > 0) {
        json_builder_set_member_name(b, "ask");
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "id");
        json_builder_add_int_value(b, ps->pending_ask_id);
        json_builder_set_member_name(b, "question");
        json_builder_add_string_value(b, ps->pending_ask_question ? ps->pending_ask_question : "");
        json_builder_set_member_name(b, "body");
        json_builder_add_string_value(b, ps->pending_ask_body ? ps->pending_ask_body : "");
        json_builder_end_object(b);
    }
    json_builder_set_member_name(b, "stats");
    json_add_stats_obj(b, &ps->agent->stats);
    json_builder_end_object(b);
    g_autofree char *js = json_build_to_string(b);
    g_mutex_unlock(&ps->lock);
    pool_release_session(srv, ps);
    send_json(srv, fd, 200, js);
}

static void handle_pool_event(ColoServer *srv, srv_sock_t fd, const char *session_key,
                              const char *source, const char *msg, bool wait_sync) {
    g_mutex_lock(&srv->lock);
    bool connected = config_is_connected(srv->cfg);
    g_mutex_unlock(&srv->lock);
    if (!connected) {
        send_json_error(srv, fd, 400, "Agent not connected (no LLM provider/model configured)");
        return;
    }
    char perr[256] = {0};
    PooledSession *ps = pool_acquire_session(srv, session_key, true, perr, sizeof perr);
    if (!ps) {
        int code = strstr(perr, "full") ? 503 : 400;
        send_json_error(srv, fd, code, perr[0] ? perr : "Failed to acquire pooled session");
        return;
    }
    g_autofree char *formatted = (source && *source)
                                     ? g_strdup_printf("[event:%s]\n%s", source, msg)
                                     : g_strdup(msg);
    g_mutex_lock(&ps->lock);
    if (ps->busy) {
        agent_queue_push(ps->agent, formatted);
        g_mutex_unlock(&ps->lock);
        g_autoptr(JsonBuilder) jb = json_builder_new();
        json_builder_begin_object(jb);
        json_builder_set_member_name(jb, "ok");
        json_builder_add_boolean_value(jb, TRUE);
        json_builder_set_member_name(jb, "session_id");
        json_builder_add_string_value(jb, session_key);
        json_builder_set_member_name(jb, "queued");
        json_builder_add_boolean_value(jb, TRUE);
        json_builder_end_object(jb);
        g_autofree char *js = json_build_to_string(jb);
        pool_release_session(srv, ps);
        send_json(srv, fd, 202, js);
        return;
    }
    while (ps->turn_thread) {
        GThread *old = g_steal_pointer(&ps->turn_thread);
        g_mutex_unlock(&ps->lock);
        g_thread_join(old);
        g_mutex_lock(&ps->lock);
    }
    if (ps->busy) {
        agent_queue_push(ps->agent, formatted);
        g_mutex_unlock(&ps->lock);
        g_autoptr(JsonBuilder) jb = json_builder_new();
        json_builder_begin_object(jb);
        json_builder_set_member_name(jb, "ok");
        json_builder_add_boolean_value(jb, TRUE);
        json_builder_set_member_name(jb, "session_id");
        json_builder_add_string_value(jb, session_key);
        json_builder_set_member_name(jb, "queued");
        json_builder_add_boolean_value(jb, TRUE);
        json_builder_end_object(jb);
        g_autofree char *js = json_build_to_string(jb);
        pool_release_session(srv, ps);
        send_json(srv, fd, 202, js);
        return;
    }
    g_atomic_int_inc(&ps->refcount); // worker thread ref
    session_note(&ps->session, formatted);
    ps->busy = true;
    ps->last_active_us = g_get_monotonic_time();
    g_clear_pointer(&ps->last_error, g_free);
    g_clear_pointer(&ps->last_tool_output, g_free);
    PoolTurnJob *job = g_new0(PoolTurnJob, 1);
    job->srv = srv;
    job->ps = ps;
    job->prompt = g_strdup(formatted);
    ps->turn_thread = g_thread_new("colo-pool-turn", pool_turn_thread, job);

    if (wait_sync) {
        while (ps->busy && !g_atomic_int_get(&srv->stop_flag)) {
            g_cond_wait(&ps->done_cond, &ps->lock);
        }
        if (ps->busy) {
            g_mutex_unlock(&ps->lock);
            pool_release_session(srv, ps);
            send_json_error(srv, fd, 503, "Server shutting down");
            return;
        }
        pool_send_wait_result_locked(srv, fd, ps);
        return;
    }
    g_mutex_unlock(&ps->lock);
    pool_release_session(srv, ps);
    g_autoptr(JsonBuilder) jb = json_builder_new();
    json_builder_begin_object(jb);
    json_builder_set_member_name(jb, "ok");
    json_builder_add_boolean_value(jb, TRUE);
    json_builder_set_member_name(jb, "session_id");
    json_builder_add_string_value(jb, session_key);
    json_builder_set_member_name(jb, "started");
    json_builder_add_boolean_value(jb, TRUE);
    json_builder_end_object(jb);
    g_autofree char *js = json_build_to_string(jb);
    send_json(srv, fd, 202, js);
}

static void handle_api(ColoServer *srv, srv_sock_t fd, const HttpReq *req) {
    const char *m = req->method;
    const char *p = req->path;

    if (g_str_equal(m, "OPTIONS")) {
        send_response(srv, fd, 204, "text/plain", NULL, 0);
        return;
    }

    // /api/health is always readable for readiness checks.
    if (g_str_equal(m, "GET") && g_str_equal(p, "/api/health")) {
        g_mutex_lock(&srv->lock);
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "version");
        json_builder_add_string_value(b, COLOSSEUM_VERSION);
        json_builder_set_member_name(b, "api_only");
        json_builder_add_boolean_value(b, srv->api_only);
        json_builder_set_member_name(b, "server_only");
        json_builder_add_boolean_value(b,
#ifdef COLOSSEUM_SERVER_ONLY
                                       TRUE
#else
                                       FALSE
#endif
        );
        json_builder_set_member_name(b, "agent");
        json_builder_add_string_value(
            b, (srv->prof && srv->prof->active_agent && *srv->prof->active_agent)
                   ? srv->prof->active_agent
                   : "coding");
        bool no_ws = server_no_workspace_locked(srv);
        json_builder_set_member_name(b, "no_workspace");
        json_builder_add_boolean_value(b, no_ws);
        json_builder_set_member_name(b, "pool_sessions");
        json_builder_add_int_value(b, (gint64)server_pool_count(srv));
        json_builder_set_member_name(b, "max_sessions");
        json_builder_add_int_value(b, srv->max_concurrent_sessions);
        json_builder_set_member_name(b, "endpoints");
        json_builder_begin_array(b);
        const char *eps[] = {"/api/health", "/api/status", "/api/config", "/api/profile",
                             "/api/packs", "/api/agents", "/api/skills", "/api/sessions",
                             "/api/workspace/files", "/api/attachments", "/api/look-image",
                             "/api/events", "/api/event", "/api/pool/sessions", "/api/run"};
        for (size_t i = 0; i < G_N_ELEMENTS(eps); i++) {
            if (no_ws && (g_str_equal(eps[i], "/api/workspace/files") ||
                          g_str_equal(eps[i], "/api/attachments") ||
                          g_str_equal(eps[i], "/api/look-image"))) {
                continue;
            }
            json_builder_add_string_value(b, eps[i]);
        }
        json_builder_end_array(b);
        json_builder_set_member_name(b, "auth_required");
        json_builder_add_boolean_value(b, srv->auth_token && *srv->auth_token);
        json_builder_set_member_name(b, "root");
        json_builder_add_string_value(b, no_ws ? "" : (srv->session->path ? srv->session->path : "."));
        json_builder_set_member_name(b, "uptime_s");
        json_builder_add_int_value(b, (g_get_monotonic_time() - srv->started_us) / G_USEC_PER_SEC);
        json_builder_set_member_name(b, "connected");
        json_builder_add_boolean_value(b, config_is_connected(srv->cfg));
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        g_mutex_unlock(&srv->lock);
        send_json(srv, fd, 200, js);
        return;
    }

    if (!check_auth(srv, req)) {
        send_json_error(srv, fd, 401, "Unauthorized: provide Authorization: Bearer <token>");
        return;
    }
    if (!check_origin(srv, req)) {
        send_json_error(srv, fd, 403, "Cross-origin request denied");
        return;
    }

    if (g_str_equal(m, "GET") && g_str_equal(p, "/api/events")) {
        handle_sse(srv, fd, 0);
        return;
    }
    if (g_str_equal(m, "GET") && g_str_equal(p, "/api/status")) {
        handle_api_status(srv, fd);
        return;
    }
    if (g_str_equal(m, "GET") && g_str_equal(p, "/api/prompt")) {
        g_mutex_lock(&srv->lock);
        g_autofree char *prompt = prompt_build(srv->prof);
        g_mutex_unlock(&srv->lock);
        size_t chars = strlen(prompt);
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "prompt");
        json_builder_add_string_value(b, prompt);
        json_builder_set_member_name(b, "chars");
        json_builder_add_int_value(b, (gint64)chars);
        json_builder_set_member_name(b, "approx_tokens");
        json_builder_add_int_value(b, (gint64)(chars / 4));
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        send_json(srv, fd, 200, js);
        return;
    }

    // ---------- Agent Profile / Mode / System Prompt ----------
    if (g_str_equal(m, "GET") && g_str_equal(p, "/api/profile")) {
        g_mutex_lock(&srv->lock);
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "profile");
        json_add_profile_obj(b, srv->prof);
        json_builder_set_member_name(b, "packs");
        json_add_packs_array(b, srv->prof);
        json_builder_set_member_name(b, "agents");
        json_add_agents_array(b, srv->prof);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        g_mutex_unlock(&srv->lock);
        send_json(srv, fd, 200, js);
        return;
    }
    if ((g_str_equal(m, "PATCH") || g_str_equal(m, "POST")) && g_str_equal(p, "/api/profile")) {
        JsonParser *parser = NULL;
        JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
        if (!obj) {
            send_json_error(srv, fd, 400, "Invalid JSON");
            return;
        }
        g_mutex_lock(&srv->lock);
        if (srv->busy) {
            g_mutex_unlock(&srv->lock);
            g_object_unref(parser);
            send_json_error(srv, fd, 409, "Cannot modify profile while a turn is running");
            return;
        }
        bool prev_plain = srv->prof->plain_chat;
        const char *want_agent = jstr(obj, "agent");
        if (want_agent && *want_agent) {
            if (!profile_set_agent(srv->prof, want_agent)) {
                g_mutex_unlock(&srv->lock);
                g_object_unref(parser);
                send_json_error(srv, fd, 404, "Unknown agent");
                return;
            }
            if (server_no_workspace_locked(srv)) {
                srv->prof->no_workspace = true;
                profile_set_pack_enabled(srv->prof, "fs", false);
                profile_set_pack_enabled(srv->prof, "exec", false);
            }
            config_set_active_agent(srv->cfg, srv->prof->active_agent);
            if (g_str_equal(srv->prof->active_agent, "coding")) {
                config_set_agent_identity(srv->cfg, "", "");
                config_set_system_prompt(srv->cfg, "", false);
                config_set_disabled_packs(srv->cfg, "");
                config_set_disabled_commands(srv->cfg, "");
                config_set_enabled_commands(srv->cfg, "");
                if (config_is_gladius(srv->cfg)) {
                    profile_set_pack_enabled(srv->prof, "vision", false);
                }
            }
        }
        bool edits_prompt = json_object_has_member(obj, "agent_name") || json_object_has_member(obj, "role_description") ||
                            json_object_has_member(obj, "role") || json_object_has_member(obj, "system_prompt") ||
                            json_object_has_member(obj, "replace_system_prompt") || json_object_has_member(obj, "replace_prompt") ||
                            json_object_has_member(obj, "enable_status") || json_object_has_member(obj, "enable_say") ||
                            json_object_has_member(obj, "require_final_say") ||
                            json_object_has_member(obj, "enable_todo") || json_object_has_member(obj, "enable_ask") ||
                            json_object_has_member(obj, "enable_scratch");
        bool editable = srv->prof->plain_chat || g_str_equal(srv->prof->active_agent, "custom");
        if (edits_prompt && !editable) {
            g_mutex_unlock(&srv->lock);
            g_object_unref(parser);
            send_json_error(srv, fd, 403,
                            "Built-in agent is read-only. Switch to Custom (or Chat for the system prompt) to edit identity and prompt.");
            return;
        }
        const char *aname = jstr(obj, "agent_name");
        const char *arole = jstr(obj, "role_description");
        if (!arole) {
            arole = jstr(obj, "role");
        }
        if (aname || arole) {
            profile_set_identity(srv->prof, aname, arole);
            config_set_agent_identity(srv->cfg, aname, arole);
        }
        bool has_sp = json_object_has_member(obj, "system_prompt");
        bool has_rp = json_object_has_member(obj, "replace_system_prompt") ||
                      json_object_has_member(obj, "replace_prompt");
        if (has_sp || has_rp) {
            const char *sp = has_sp ? (jstr(obj, "system_prompt") ? jstr(obj, "system_prompt") : "")
                                    : srv->prof->custom_system_prompt;
            bool rp = json_object_has_member(obj, "replace_system_prompt")
                          ? jbool(obj, "replace_system_prompt", srv->prof->replace_system_prompt)
                          : (json_object_has_member(obj, "replace_prompt")
                                 ? jbool(obj, "replace_prompt", srv->prof->replace_system_prompt)
                                 : srv->prof->replace_system_prompt);
            profile_set_system_prompt(srv->prof, sp, rp);
            config_set_system_prompt(srv->cfg, sp, rp);
        }
        if (!srv->prof->plain_chat) {
            if (json_object_has_member(obj, "enable_status")) {
                profile_set_status(srv->prof, jbool(obj, "enable_status", srv->prof->enable_status));
            }
            if (json_object_has_member(obj, "enable_say") ||
                json_object_has_member(obj, "require_final_say")) {
                bool sy = jbool(obj, "enable_say", srv->prof->enable_say);
                bool rf = jbool(obj, "require_final_say", srv->prof->require_final_say);
                profile_set_say(srv->prof, sy, rf);
            }
            if (json_object_has_member(obj, "enable_todo")) {
                profile_set_todo(srv->prof, jbool(obj, "enable_todo", srv->prof->enable_todo));
            }
            if (json_object_has_member(obj, "enable_ask")) {
                profile_set_command_enabled(srv->prof, "ask",
                                            jbool(obj, "enable_ask", srv->prof->enable_ask));
            }
            if (json_object_has_member(obj, "enable_scratch")) {
                srv->prof->enable_scratch =
                    jbool(obj, "enable_scratch", srv->prof->enable_scratch);
            }
            // Persist core command overrides when customized
            if (!g_str_equal(srv->prof->active_agent, "coding") &&
                (json_object_has_member(obj, "enable_status") ||
                 json_object_has_member(obj, "enable_say") ||
                 json_object_has_member(obj, "require_final_say") ||
                 json_object_has_member(obj, "enable_todo") ||
                 json_object_has_member(obj, "enable_ask"))) {
                g_autoptr(GString) dis = g_string_new(NULL);
                const char *core_cmds[] = {"status", "todo", "ask", "say", "final"};
                for (size_t i = 0; i < G_N_ELEMENTS(core_cmds); i++) {
                    if (!profile_has_command(srv->prof, core_cmds[i])) {
                        g_string_append_printf(dis, "%s%s", dis->len ? "," : "", core_cmds[i]);
                    }
                }
                config_set_disabled_commands(srv->cfg, dis->str);
            }
        }
        config_save(srv->cfg, NULL);
        if (prev_plain != srv->prof->plain_chat && !srv->busy) {
            agent_rebuild_from_session(srv->agent);
        } else {
            agent_refresh_system_prompt(srv->agent);
        }
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "profile");
        json_add_profile_obj(b, srv->prof);
        json_builder_set_member_name(b, "packs");
        json_add_packs_array(b, srv->prof);
        json_builder_set_member_name(b, "agents");
        json_add_agents_array(b, srv->prof);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        g_mutex_unlock(&srv->lock);
        g_object_unref(parser);
        send_json(srv, fd, 200, js);
        return;
    }

    // ---------- Autonomous Event Wakeup (POST /api/event) ----------
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/event")) {
        JsonParser *parser = NULL;
        JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
        const char *msg = obj ? jstr(obj, "message") : NULL;
        if (!msg && obj) {
            msg = jstr(obj, "text");
        }
        if (!msg && obj) {
            msg = jstr(obj, "prompt");
        }
        if (!msg || !*msg) {
            g_clear_object(&parser);
            send_json_error(srv, fd, 400, "Missing 'message' or 'text'");
            return;
        }
        const char *source = obj ? jstr(obj, "source") : NULL;
        const char *pool_key = obj ? jstr(obj, "session_id") : NULL;
        if ((!pool_key || !*pool_key) && obj) {
            pool_key = jstr(obj, "session_key");
        }
        bool wait_sync = query_has_true(req->query, "wait") || (obj && jbool(obj, "wait", false));
        if (pool_key && *pool_key) {
            g_autofree char *key_copy = g_strdup(pool_key);
            g_autofree char *src_copy = g_strdup(source ? source : "api");
            g_autofree char *msg_copy = g_strdup(msg);
            g_clear_object(&parser);
            handle_pool_event(srv, fd, key_copy, src_copy, msg_copy, wait_sync);
            return;
        }
        bool queued = false;
        bool ok = colo_server_trigger_event(srv, source ? source : "api", msg, &queued);
        g_clear_object(&parser);
        if (!ok) {
            send_json_error(srv, fd, 400, "Agent not connected (no LLM provider/model configured)");
            return;
        }
        if (queued) {
            send_json(srv, fd, 202, "{\"ok\":true,\"queued\":true}");
            return;
        }
        if (wait_sync) {
            g_mutex_lock(&srv->lock);
            while (srv->busy && !g_atomic_int_get(&srv->stop_flag)) {
                g_cond_wait(&srv->busy_cond, &srv->lock);
            }
            if (srv->busy) {
                g_mutex_unlock(&srv->lock);
                send_json_error(srv, fd, 503, "Server shutting down");
                return;
            }
            g_autofree char *say = session_latest(srv->session, "say");
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, TRUE);
            json_builder_set_member_name(b, "say");
            json_builder_add_string_value(b, say ? say : "");
            json_builder_set_member_name(b, "stats");
            json_add_stats_obj(b, &srv->agent->stats);
            json_builder_end_object(b);
            g_autofree char *js = json_build_to_string(b);
            g_mutex_unlock(&srv->lock);
            send_json(srv, fd, 200, js);
            return;
        }
        send_json(srv, fd, 202, "{\"ok\":true,\"started\":true}");
        return;
    }

    // ---------- Multi-Session Agent Pool Endpoints ----------
    if (g_str_equal(m, "GET") && g_str_equal(p, "/api/pool/sessions")) {
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "max_sessions");
        json_builder_add_int_value(b, srv->max_concurrent_sessions);
        json_builder_set_member_name(b, "sessions");
        json_builder_begin_array(b);
        g_mutex_lock(&srv->pool_lock);
        GHashTableIter it;
        gpointer k, v;
        g_hash_table_iter_init(&it, srv->session_pool);
        while (g_hash_table_iter_next(&it, &k, &v)) {
            PooledSession *ps = v;
            g_mutex_lock(&ps->lock);
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "session_id");
            json_builder_add_string_value(b, ps->key);
            json_builder_set_member_name(b, "busy");
            json_builder_add_boolean_value(b, ps->busy);
            json_builder_set_member_name(b, "steps");
            json_builder_add_int_value(b, ps->agent ? ps->agent->stats.steps : 0);
            json_builder_set_member_name(b, "queue_len");
            json_builder_add_int_value(b, ps->agent ? (gint64)agent_queue_len(ps->agent) : 0);
            json_builder_set_member_name(b, "last_outcome");
            json_builder_add_string_value(b, outcome_to_str(ps->last_outcome));
            json_builder_set_member_name(b, "last_active_us");
            json_builder_add_int_value(b, ps->last_active_us);
            json_builder_end_object(b);
            g_mutex_unlock(&ps->lock);
        }
        g_mutex_unlock(&srv->pool_lock);
        json_builder_end_array(b);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        send_json(srv, fd, 200, js);
        return;
    }
    if (g_str_has_prefix(p, "/api/pool/sessions/")) {
        const char *rest = p + strlen("/api/pool/sessions/");
        const char *slash = strchr(rest, '/');
        g_autofree char *key = srv_url_decode_path(rest, slash ? (size_t)(slash - rest) : strlen(rest));
        const char *sub = slash ? slash : "";
        if (!key) {
            send_json_error(srv, fd, 400, "Invalid session_id");
            return;
        }
        if (g_str_equal(m, "POST") && g_str_equal(sub, "/cancel")) {
            PooledSession *ps = pool_acquire_session(srv, key, false, NULL, 0);
            if (!ps) {
                send_json_error(srv, fd, 404, "Pooled session not found");
                return;
            }
            agent_cancel(ps->agent);
            pool_release_session(srv, ps);
            send_json(srv, fd, 200, "{\"ok\":true}");
            return;
        }
        if (g_str_equal(m, "POST") && g_str_equal(sub, "/ask")) {
            JsonParser *parser = NULL;
            JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
            const char *answer = obj ? jstr(obj, "answer") : NULL;
            if (!answer || !*answer) {
                g_clear_object(&parser);
                send_json_error(srv, fd, 400, "Missing 'answer'");
                return;
            }
            bool wait_sync = query_has_true(req->query, "wait") || (obj && jbool(obj, "wait", false));
            PooledSession *ps = pool_acquire_session(srv, key, false, NULL, 0);
            if (!ps) {
                g_clear_object(&parser);
                send_json_error(srv, fd, 404, "Pooled session not found");
                return;
            }
            g_mutex_lock(&ps->lock);
            if (ps->busy || ps->pending_ask_id <= 0) {
                g_mutex_unlock(&ps->lock);
                pool_release_session(srv, ps);
                g_clear_object(&parser);
                send_json_error(srv, fd, 409, "No pending &ask question on this session");
                return;
            }
            while (ps->turn_thread) {
                GThread *old = g_steal_pointer(&ps->turn_thread);
                g_mutex_unlock(&ps->lock);
                g_thread_join(old);
                g_mutex_lock(&ps->lock);
            }
            if (ps->busy || ps->pending_ask_id <= 0) {
                g_mutex_unlock(&ps->lock);
                pool_release_session(srv, ps);
                g_clear_object(&parser);
                send_json_error(srv, fd, 409, "No pending &ask question on this session");
                return;
            }
            g_atomic_int_inc(&ps->refcount);
            session_answer(&ps->session, ps->pending_ask_id, answer);
            g_autofree char *qtitle = g_strdup(ps->pending_ask_question ? ps->pending_ask_question : "");
            ps->pending_ask_id = 0;
            g_clear_pointer(&ps->pending_ask_question, g_free);
            g_clear_pointer(&ps->pending_ask_body, g_free);
            ps->busy = true;
            PoolTurnJob *job = g_new0(PoolTurnJob, 1);
            job->srv = srv;
            job->ps = ps;
            job->is_ask_resume = true;
            job->ask_title = g_steal_pointer(&qtitle);
            job->prompt = g_strdup(answer);
            ps->turn_thread = g_thread_new("colo-pool-ask", pool_turn_thread, job);
            g_clear_object(&parser);
            if (wait_sync) {
                while (ps->busy && !g_atomic_int_get(&srv->stop_flag)) {
                    g_cond_wait(&ps->done_cond, &ps->lock);
                }
                if (ps->busy) {
                    g_mutex_unlock(&ps->lock);
                    pool_release_session(srv, ps);
                    send_json_error(srv, fd, 503, "Server shutting down");
                    return;
                }
                pool_send_wait_result_locked(srv, fd, ps);
                return;
            }
            g_mutex_unlock(&ps->lock);
            pool_release_session(srv, ps);
            send_json(srv, fd, 202, "{\"ok\":true,\"resumed\":true}");
            return;
        }
        if (g_str_equal(m, "DELETE") && !*sub) {
            PooledSession *victim = NULL;
            g_mutex_lock(&srv->pool_lock);
            PooledSession *ps = g_hash_table_lookup(srv->session_pool, key);
            if (!ps) {
                g_mutex_unlock(&srv->pool_lock);
                send_json_error(srv, fd, 404, "Pooled session not found");
                return;
            }
            if (g_atomic_int_get(&ps->refcount) > 0) {
                g_mutex_unlock(&srv->pool_lock);
                send_json_error(srv, fd, 409, "Pooled session is currently in use");
                return;
            }
            if (g_mutex_trylock(&ps->lock)) {
                bool is_busy = ps->busy;
                g_mutex_unlock(&ps->lock);
                if (is_busy) {
                    g_mutex_unlock(&srv->pool_lock);
                    send_json_error(srv, fd, 409, "Pooled session is currently running");
                    return;
                }
            } else {
                g_mutex_unlock(&srv->pool_lock);
                send_json_error(srv, fd, 409, "Pooled session is busy");
                return;
            }
            g_hash_table_steal(srv->session_pool, key);
            victim = ps;
            g_mutex_unlock(&srv->pool_lock);
            pooled_session_free(victim);
            send_json(srv, fd, 200, "{\"ok\":true}");
            return;
        }
    }

    // ---------- Workspace Directory Browsing & Switching ----------
    if (g_str_equal(m, "GET") && g_str_equal(p, "/api/fs/list")) {
        g_mutex_lock(&srv->lock);
        bool no_ws = server_no_workspace_locked(srv);
        g_mutex_unlock(&srv->lock);
        if (no_ws) {
            send_json_error(srv, fd, 403,
                            "Workspace filesystem endpoints are disabled (--no-workspace)");
            return;
        }
        g_autofree char *req_path = srv_query_param(req->query, "path");
        g_mutex_lock(&srv->lock);
        g_autofree char *cur_ws = g_strdup(srv->session->path ? srv->session->path : ".");
        g_mutex_unlock(&srv->lock);

        g_autofree char *dir_path = NULL;
        if (!req_path || !*req_path) {
            dir_path = g_strdup(cur_ws);
        } else if (req_path[0] == '~' &&
                   (req_path[1] == '\0' || req_path[1] == '/' || req_path[1] == '\\')) {
            const char *home = g_get_home_dir();
            dir_path = g_strconcat(home ? home : "", req_path + 1, NULL);
        } else {
            dir_path = g_strdup(req_path);
        }
#ifdef _WIN32
        for (char *c = dir_path; *c; c++) {
            if (*c == '\\') *c = '/';
        }
        size_t dlen = strlen(dir_path);
        if (dlen == 2 && g_ascii_isalpha(dir_path[0]) && dir_path[1] == ':') {
            char *tmp = g_strdup_printf("%s/", dir_path);
            g_free(dir_path);
            dir_path = tmp;
        }
#endif
        if (!g_file_test(dir_path, G_FILE_TEST_IS_DIR)) {
            send_json_error(srv, fd, 400, "Directory not found");
            return;
        }
        g_autofree char *parent = g_path_get_dirname(dir_path);
#ifdef _WIN32
        for (char *c = parent; parent && *c; c++) {
            if (*c == '\\') *c = '/';
        }
#endif
        if (parent && g_str_equal(parent, dir_path)) {
            g_clear_pointer(&parent, g_free);
        }

        g_autoptr(GPtrArray) dirs = g_ptr_array_new_with_free_func(g_free);
        GDir *gd = g_dir_open(dir_path, 0, NULL);
        if (gd) {
            const char *entry;
            while ((entry = g_dir_read_name(gd)) != NULL) {
                if (entry[0] == '.' && !g_str_equal(entry, ".colosseum")) {
                    continue;
                }
                g_autofree char *full = g_build_filename(dir_path, entry, NULL);
                if (g_file_test(full, G_FILE_TEST_IS_DIR)) {
                    g_ptr_array_add(dirs, g_strdup(entry));
                }
            }
            g_dir_close(gd);
            g_ptr_array_sort(dirs, cmp_str_ci_srv);
        }

        const char *home_dir = g_get_home_dir();
        g_autofree char *home_norm = g_strdup(home_dir ? home_dir : "");
#ifdef _WIN32
        for (char *c = home_norm; *c; c++) {
            if (*c == '\\') *c = '/';
        }
#endif

        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "path");
        json_builder_add_string_value(b, dir_path);
        json_builder_set_member_name(b, "parent");
        json_builder_add_string_value(b, parent ? parent : "");
        json_builder_set_member_name(b, "home");
        json_builder_add_string_value(b, home_norm);
        json_builder_set_member_name(b, "current_workspace");
        json_builder_add_string_value(b, cur_ws);
        json_builder_set_member_name(b, "drives");
        json_builder_begin_array(b);
#ifdef _WIN32
        DWORD mask = GetLogicalDrives();
        for (int i = 0; i < 26; i++) {
            if (mask & (1u << i)) {
                char drv[4] = {(char)('A' + i), ':', '/', '\0'};
                json_builder_add_string_value(b, drv);
            }
        }
#else
        json_builder_add_string_value(b, "/");
#endif
        json_builder_end_array(b);
        json_builder_set_member_name(b, "dirs");
        json_builder_begin_array(b);
        for (guint i = 0; i < dirs->len; i++) {
            const char *name = dirs->pdata[i];
            g_autofree char *full = g_build_filename(dir_path, name, NULL);
#ifdef _WIN32
            for (char *c = full; *c; c++) {
                if (*c == '\\') *c = '/';
            }
#endif
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "name");
            json_builder_add_string_value(b, name);
            json_builder_set_member_name(b, "path");
            json_builder_add_string_value(b, full);
            json_builder_end_object(b);
        }
        json_builder_end_array(b);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        send_json(srv, fd, 200, js);
        return;
    }

    if (g_str_equal(m, "GET") && g_str_equal(p, "/api/look-image")) {
        g_mutex_lock(&srv->lock);
        bool no_ws = server_no_workspace_locked(srv);
        g_mutex_unlock(&srv->lock);
        if (no_ws) {
            send_json_error(srv, fd, 403,
                            "Workspace filesystem endpoints are disabled (--no-workspace)");
            return;
        }
        g_autofree char *raw_path = srv_query_param(req->query, "path");
        if (!raw_path || !*raw_path) {
            send_json_error(srv, fd, 400, "Missing 'path' query parameter");
            return;
        }
        g_mutex_lock(&srv->lock);
        g_autofree char *root = g_strdup(srv->session->path ? srv->session->path : ".");
        g_mutex_unlock(&srv->lock);

        g_autofree char *expanded = NULL;
        if (raw_path[0] == '~' &&
            (raw_path[1] == '\0' || raw_path[1] == '/' || raw_path[1] == '\\')) {
            const char *home = g_get_home_dir();
            expanded =
                (home && *home) ? g_strconcat(home, raw_path + 1, NULL) : g_strdup(raw_path);
        } else {
            expanded = g_strdup(raw_path);
        }
        bool is_abs = g_path_is_absolute(expanded) || expanded[0] == '/';
#ifdef _WIN32
        if (!is_abs && g_ascii_isalpha((guchar)expanded[0]) && expanded[1] == ':') {
            is_abs = true;
        }
#endif
        g_autofree char *joined =
            is_abs ? g_strdup(expanded) : g_build_filename(root, expanded, NULL);
        g_autofree char *canon = look_realpath(joined);
        g_autofree char *canon_root = look_realpath(root);
        g_autofree char *canon_tmp = look_realpath(g_get_tmp_dir());
        if (!canon) {
            send_json_error(srv, fd, 404, "Image file not found");
            return;
        }
        g_autofree char *norm_path = look_norm_slashes(canon);
        g_autofree char *norm_root = look_norm_slashes(canon_root ? canon_root : root);
        g_autofree char *norm_tmp = look_norm_slashes(canon_tmp ? canon_tmp : g_get_tmp_dir());

        if (look_path_has_secret_seg(norm_path) ||
            (!look_path_is_within(norm_path, norm_root) &&
             !look_path_is_within(norm_path, norm_tmp))) {
            send_json_error(srv, fd, 403, "Path is outside allowed workspace or temp directories");
            return;
        }
        GStatBuf st;
        if (g_stat(canon, &st) != 0 || !S_ISREG(st.st_mode)) {
            send_json_error(srv, fd, 404, "Image file not found");
            return;
        }
        if (st.st_size <= 0) {
            send_json_error(srv, fd, 404, "Image file is empty");
            return;
        }
        if (st.st_size > 8 * 1024 * 1024) {
            send_json_error(srv, fd, 413, "Image exceeds 8 MiB limit");
            return;
        }
        g_autofree char *bytes = NULL;
        gsize len = 0;
        if (!g_file_get_contents(canon, &bytes, &len, NULL) || len == 0) {
            send_json_error(srv, fd, 404, "Could not read image file");
            return;
        }
        if (len > 8 * 1024 * 1024) {
            send_json_error(srv, fd, 413, "Image exceeds 8 MiB limit");
            return;
        }
        const char *mime = look_sniff_raster_mime((const unsigned char *)bytes, len);
        if (!mime) {
            send_json_error(srv, fd, 415, "Unsupported image format (expected PNG/JPEG/GIF/WebP/BMP)");
            return;
        }
        send_response(srv, fd, 200, mime, bytes, len);
        return;
    }

    if (g_str_equal(m, "GET") && g_str_equal(p, "/api/workspace/files")) {
        g_mutex_lock(&srv->lock);
        bool no_ws = server_no_workspace_locked(srv);
        g_mutex_unlock(&srv->lock);
        if (no_ws) {
            send_json_error(srv, fd, 403,
                            "Workspace filesystem endpoints are disabled (--no-workspace)");
            return;
        }
        g_autofree char *q = srv_query_param(req->query, "q");
        g_mutex_lock(&srv->lock);
        g_autofree char *root = g_strdup(srv->session->path ? srv->session->path : ".");
        g_mutex_unlock(&srv->lock);
        g_autoptr(GPtrArray) files = g_ptr_array_new_with_free_func(g_free);
        ws_walk_files(root, "", 0, g_get_monotonic_time() + 120000, files, 2500);
        g_ptr_array_sort(files, cmp_str_ci_srv);
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "files");
        json_builder_begin_array(b);
        guint emitted = 0;
        for (guint i = 0; i < files->len && emitted < 500; i++) {
            const char *f = files->pdata[i];
            if (q && *q) {
                g_autofree char *lf = g_ascii_strdown(f, -1);
                g_autofree char *lq = g_ascii_strdown(q, -1);
                if (!strstr(lf, lq)) {
                    continue;
                }
            }
            json_builder_add_string_value(b, f);
            emitted++;
        }
        json_builder_end_array(b);
        json_builder_set_member_name(b, "truncated");
        json_builder_add_boolean_value(b, files->len >= 2500);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        send_json(srv, fd, 200, js);
        return;
    }

    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/attachments")) {
        g_mutex_lock(&srv->lock);
        bool no_ws = server_no_workspace_locked(srv);
        g_mutex_unlock(&srv->lock);
        if (no_ws) {
            send_json_error(srv, fd, 403,
                            "Workspace filesystem endpoints are disabled (--no-workspace)");
            return;
        }
        JsonParser *parser = NULL;
        JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
        const char *filename = obj ? jstr(obj, "filename") : NULL;
        const char *mime = obj ? jstr(obj, "mime") : NULL;
        const char *data = obj ? jstr(obj, "data") : NULL;
        if (!data || !*data) {
            g_clear_object(&parser);
            send_json_error(srv, fd, 400, "Missing 'data' (base64 image)");
            return;
        }
        g_autofree char *derived_mime = NULL;
        const char *b64 = strstr(data, ";base64,");
        if (b64) {
            if (!mime || !*mime) {
                if (g_ascii_strncasecmp(data, "data:", 5) == 0) {
                    derived_mime =
                        g_strndup(data + 5, (gsize)(b64 - (data + 5)));
                    mime = derived_mime;
                }
            }
            b64 += strlen(";base64,");
        } else if (g_str_has_prefix(data, "data:")) {
            const char *comma = strchr(data, ',');
            b64 = comma ? comma + 1 : data;
        } else {
            b64 = data;
        }
        g_autofree char *safe_name = attachment_safe_basename(filename, mime);
        if (!attachment_is_supported_image(mime, safe_name)) {
            g_clear_object(&parser);
            send_json_error(srv, fd, 400, "Only PNG, JPEG, GIF, WebP, or BMP images are supported");
            return;
        }
        gsize decoded_len = 0;
        g_autofree guchar *decoded = g_base64_decode(b64, &decoded_len);
        if (!decoded || decoded_len == 0 || decoded_len > 3 * 1024 * 1024) {
            g_clear_object(&parser);
            send_json_error(srv, fd, 400,
                            "Invalid or too large image (base64 upload limit is ~3 MB)");
            return;
        }
        g_mutex_lock(&srv->lock);
        g_autofree char *root = g_strdup(srv->session->path ? srv->session->path : ".");
        g_mutex_unlock(&srv->lock);
        workspace_ensure_git_exclude(root);
        g_autofree char *dir = g_build_filename(root, ".colosseum", "tmp", "attachments", NULL);
        if (g_mkdir_with_parents(dir, 0700) < 0) {
            g_clear_object(&parser);
            send_json_error(srv, fd, 500, "Could not create attachment directory");
            return;
        }
        g_autofree char *unique =
            g_strdup_printf("%" G_GINT64_FORMAT "-%u-%s", g_get_real_time(),
                            g_random_int_range(1000, 9999), safe_name);
        g_autofree char *abs = g_build_filename(dir, unique, NULL);
        g_autoptr(GError) gerr = NULL;
        if (!g_file_set_contents_full(abs, (const char *)decoded, (gssize)decoded_len,
                                      G_FILE_SET_CONTENTS_CONSISTENT, 0600, &gerr)) {
            g_clear_object(&parser);
            send_json_error(srv, fd, 500,
                            gerr ? gerr->message : "Could not write attachment");
            return;
        }
        g_autofree char *rel = g_strdup_printf(".colosseum/tmp/attachments/%s", unique);
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "path");
        json_builder_add_string_value(b, rel);
        json_builder_set_member_name(b, "absolute");
        json_builder_add_string_value(b, abs);
        json_builder_set_member_name(b, "name");
        json_builder_add_string_value(b, safe_name);
        json_builder_set_member_name(b, "bytes");
        json_builder_add_int_value(b, (gint64)decoded_len);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        g_clear_object(&parser);
        send_json(srv, fd, 200, js);
        return;
    }

    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/workspace")) {
        g_mutex_lock(&srv->lock);
        bool no_ws = server_no_workspace_locked(srv);
        g_mutex_unlock(&srv->lock);
        if (no_ws) {
            send_json_error(srv, fd, 403,
                            "Workspace filesystem endpoints are disabled (--no-workspace)");
            return;
        }
        JsonParser *parser = NULL;
        JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
        const char *new_path = obj ? jstr(obj, "path") : NULL;
        if (!new_path || !*new_path) {
            g_clear_object(&parser);
            send_json_error(srv, fd, 400, "Missing 'path'");
            return;
        }
        g_mutex_lock(&srv->lock);
        if (srv->busy) {
            g_mutex_unlock(&srv->lock);
            g_object_unref(parser);
            send_json_error(srv, fd, 409, "Stop the active turn before changing directory");
            return;
        }
        char werr[256] = {0};
        if (!session_switch_root(srv->session, new_path, werr, sizeof werr)) {
            g_mutex_unlock(&srv->lock);
            g_object_unref(parser);
            send_json_error(srv, fd, 400, werr[0] ? werr : "Failed to switch directory");
            return;
        }
        agent_sync_workspace(srv->agent);
#ifndef COLOSSEUM_SERVER_ONLY
        theme_reload(srv->session->path);
        if (srv->active_theme >= theme_total_count()) {
            srv->active_theme = theme_load_or(theme_find("vesper"));
        }
#endif
        detect_pending_ask_locked(srv);
        g_autoptr(JsonBuilder) evb = json_builder_new();
        json_builder_begin_object(evb);
        json_builder_set_member_name(evb, "root");
        json_builder_add_string_value(evb, srv->session->path ? srv->session->path : ".");
        json_builder_end_object(evb);
        g_autofree char *evjs = json_build_to_string(evb);
        broadcast_sse_locked(srv, 0, "workspace", evjs);
        g_autofree char *ws_path =
            (!server_no_workspace_locked(srv) && srv->session && srv->session->path)
                ? g_strdup(srv->session->path)
                : NULL;
        g_mutex_unlock(&srv->lock);
        if (ws_path && *ws_path) {
            tools_cleanup_stale_workspace_tmp(ws_path);
        }
        g_object_unref(parser);
        handle_api_status(srv, fd);
        return;
    }

#ifndef COLOSSEUM_SERVER_ONLY
    // ---------- Themes ----------
    if (g_str_equal(m, "GET") && g_str_equal(p, "/api/themes")) {
        g_mutex_lock(&srv->lock);
        int total = theme_total_count();
        if (srv->active_theme < 0 || srv->active_theme >= total) {
            srv->active_theme = theme_load_or(theme_find("vesper"));
        }
        int active = srv->active_theme;
        Theme active_copy = {0};
        g_autofree char *active_id_copy = NULL;
        theme_copy_by_index(active, &active_copy, NULL, &active_id_copy, NULL);
        g_autofree char *tdir = theme_user_dir();
        g_autofree char *wtdir = theme_workspace_dir(srv->session->path);
        g_mutex_unlock(&srv->lock);
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "active");
        json_builder_add_int_value(b, active);
        json_builder_set_member_name(b, "active_id");
        json_builder_add_string_value(b, active_id_copy ? active_id_copy : "");
        json_builder_set_member_name(b, "themes_dir");
        json_builder_add_string_value(b, tdir ? tdir : "");
        json_builder_set_member_name(b, "workspace_themes_dir");
        json_builder_add_string_value(b, wtdir ? wtdir : "");
        json_builder_set_member_name(b, "themes");
        json_builder_begin_array(b);
        for (int i = 0; i < total; i++) {
            json_add_theme_obj(b, i);
        }
        json_builder_end_array(b);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        send_json(srv, fd, 200, js);
        return;
    }
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/themes/reload")) {
        g_mutex_lock(&srv->lock);
        theme_reload(srv->session->path);
        int total = theme_total_count();
        if (srv->active_theme >= total) {
            srv->active_theme = theme_load_or(theme_find("vesper"));
        }
        int active = srv->active_theme;
        g_mutex_unlock(&srv->lock);
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "active");
        json_builder_add_int_value(b, active);
        json_builder_set_member_name(b, "themes");
        json_builder_begin_array(b);
        for (int i = 0; i < total; i++) {
            json_add_theme_obj(b, i);
        }
        json_builder_end_array(b);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        send_json(srv, fd, 200, js);
        return;
    }
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/themes")) {
        JsonParser *parser = NULL;
        JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
        if (!obj) {
            send_json_error(srv, fd, 400, "Invalid JSON");
            return;
        }
        const char *scope = jstr(obj, "scope");
        const char *raw_json = jstr(obj, "raw_json");
        bool select_now = jbool(obj, "select", true);
        g_mutex_lock(&srv->lock);
        if (scope && g_ascii_strcasecmp(scope, "workspace") == 0 &&
            server_no_workspace_locked(srv)) {
            g_mutex_unlock(&srv->lock);
            g_object_unref(parser);
            send_json_error(srv, fd, 403,
                            "Workspace theme mutations are disabled (--no-workspace)");
            return;
        }
        const char *ws_root =
            (scope && g_ascii_strcasecmp(scope, "workspace") == 0) ? srv->session->path : NULL;
        char terr[256] = {0};
        int new_idx = -1;
        bool ok = false;
        if (raw_json && *raw_json) {
            ok = theme_import_json(raw_json, ws_root, &new_idx, terr, sizeof terr);
        } else {
            // Re-serialize request body directly into theme_import_json!
            ok = theme_import_json(req->body, ws_root, &new_idx, terr, sizeof terr);
        }
        if (ok && select_now && new_idx >= 0) {
            srv->active_theme = new_idx;
            theme_save(new_idx, NULL);
        }
        int total = theme_total_count();
        int active = srv->active_theme;
        g_mutex_unlock(&srv->lock);
        g_object_unref(parser);
        if (!ok) {
            send_json_error(srv, fd, 400, terr[0] ? terr : "Failed to save custom theme");
            return;
        }
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "active");
        json_builder_add_int_value(b, active);
        if (new_idx >= 0) {
            json_builder_set_member_name(b, "theme");
            json_add_theme_obj(b, new_idx);
        }
        json_builder_set_member_name(b, "themes");
        json_builder_begin_array(b);
        for (int i = 0; i < total; i++) {
            json_add_theme_obj(b, i);
        }
        json_builder_end_array(b);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        send_json(srv, fd, 200, js);
        return;
    }
    if (g_str_has_prefix(p, "/api/themes/")) {
        const char *rest = p + strlen("/api/themes/");
        const char *slash = strchr(rest, '/');
        if (g_str_equal(m, "GET") && slash && g_str_equal(slash, "/export")) {
            g_autofree char *tid = srv_url_decode(rest, (size_t)(slash - rest));
            int idx = theme_find(tid);
            if (idx < 0) {
                send_json_error(srv, fd, 404, "Theme not found");
                return;
            }
            g_autofree char *json = theme_export_json(idx);
            send_response(srv, fd, 200, "application/json; charset=utf-8", json ? json : "{}",
                          json ? strlen(json) : 2);
            return;
        }
        if (g_str_equal(m, "DELETE") && !slash) {
            g_autofree char *tid = srv_url_decode(rest, strlen(rest));
            char derr[256] = {0};
            g_mutex_lock(&srv->lock);
            int cur_idx = theme_find(tid);
            bool ok = theme_delete_custom(tid, derr, sizeof derr);
            if (ok) {
                if (srv->active_theme == cur_idx || srv->active_theme >= theme_total_count()) {
                    srv->active_theme = theme_find("vesper");
                    if (srv->active_theme < 0) srv->active_theme = 0;
                    theme_save(srv->active_theme, NULL);
                }
            }
            int active = srv->active_theme;
            int total = theme_total_count();
            g_mutex_unlock(&srv->lock);
            if (!ok) {
                send_json_error(srv, fd, 400, derr[0] ? derr : "Failed to delete theme");
                return;
            }
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, TRUE);
            json_builder_set_member_name(b, "active");
            json_builder_add_int_value(b, active);
            json_builder_set_member_name(b, "theme");
            json_add_theme_obj(b, active);
            json_builder_set_member_name(b, "themes");
            json_builder_begin_array(b);
            for (int i = 0; i < total; i++) {
                json_add_theme_obj(b, i);
            }
            json_builder_end_array(b);
            json_builder_end_object(b);
            g_autofree char *js = json_build_to_string(b);
            send_json(srv, fd, 200, js);
            return;
        }
    }
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/theme")) {
        JsonParser *parser = NULL;
        JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
        if (!obj) {
            send_json_error(srv, fd, 400, "Invalid JSON");
            return;
        }
        const char *tname = jstr(obj, "theme");
        if (!tname) {
            tname = jstr(obj, "id");
        }
        if (!tname) {
            tname = jstr(obj, "name");
        }
        g_mutex_lock(&srv->lock);
        int idx = tname ? theme_find(tname) : (int)jint(obj, "index", -1);
        g_object_unref(parser);
        if (idx < 0 || idx >= theme_total_count()) {
            g_mutex_unlock(&srv->lock);
            send_json_error(srv, fd, 400, "Unknown theme");
            return;
        }
        srv->active_theme = idx;
        g_autoptr(GError) gerr = NULL;
        theme_save(idx, &gerr);
        g_mutex_unlock(&srv->lock);
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "theme");
        json_add_theme_obj(b, idx);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        send_json(srv, fd, 200, js);
        return;
    }

    // ---------- Web UI Mods ----------
    if ((g_str_equal(m, "GET") && g_str_equal(p, "/api/web-mods")) ||
        (g_str_equal(m, "POST") && g_str_equal(p, "/api/web-mods/reload"))) {
        g_autoptr(GPtrArray) list = web_mods_scan();
        g_autofree char *mdir = web_mods_user_dir();
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "disabled_by_flag");
        json_builder_add_boolean_value(b, srv->no_web_mods);
        json_builder_set_member_name(b, "mods_dir");
        json_builder_add_string_value(b, mdir ? mdir : "");
        json_builder_set_member_name(b, "mods");
        json_add_web_mods_array(b, list);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        send_json(srv, fd, 200, js);
        return;
    }
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/web-mods")) {
        JsonParser *parser = NULL;
        JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
        if (!obj) {
            send_json_error(srv, fd, 400, "Invalid JSON");
            return;
        }
        char merr[256] = {0};
        g_autofree char *created_id = NULL;
        const char *install_path = jstr(obj, "install_path");
        bool ok = false;
        if (install_path && *install_path) {
            ok = web_mods_install_dir(install_path, &created_id, merr, sizeof merr);
        } else {
            const char *id = jstr(obj, "id");
            const char *name = jstr(obj, "name");
            const char *desc = jstr(obj, "description");
            const char *css = jstr(obj, "css");
            const char *js_src = jstr(obj, "js");
            ok = web_mods_create(id, name, desc, css, js_src, NULL, merr, sizeof merr);
            if (ok) {
                created_id = g_strdup(id);
            }
        }
        g_object_unref(parser);
        if (!ok) {
            send_json_error(srv, fd, 400, merr[0] ? merr : "Failed to create mod");
            return;
        }
        WebMod *wm = web_mods_find(created_id);
        g_autoptr(GPtrArray) list = web_mods_scan();
        g_autofree char *mdir = web_mods_user_dir();
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "mods_dir");
        json_builder_add_string_value(b, mdir ? mdir : "");
        if (wm) {
            json_builder_set_member_name(b, "mod");
            json_add_web_mod_obj(b, wm);
            web_mod_free(wm);
        }
        json_builder_set_member_name(b, "mods");
        json_add_web_mods_array(b, list);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        send_json(srv, fd, 201, js);
        return;
    }
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/web-mods/ai-build")) {
        handle_api_web_mods_ai_build(srv, fd, req);
        return;
    }
    if (g_str_has_prefix(p, "/api/web-mods/")) {
        const char *rest = p + strlen("/api/web-mods/");
        if (strchr(rest, '/')) {
            send_json_error(srv, fd, 404, "Not found");
            return;
        }
        g_autofree char *mod_id = srv_url_decode(rest, strlen(rest));
        if (!web_mod_valid_id(mod_id)) {
            send_json_error(srv, fd, 400, "Invalid mod id");
            return;
        }
        if (g_str_equal(m, "GET")) {
            WebMod *wm = web_mods_find(mod_id);
            if (!wm) {
                send_json_error(srv, fd, 404, "Mod not found");
                return;
            }
            g_autoptr(GPtrArray) file_list = web_mods_list_files(mod_id);
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, TRUE);
            json_builder_set_member_name(b, "mod");
            json_add_web_mod_obj(b, wm);
            json_builder_set_member_name(b, "file_list");
            json_builder_begin_array(b);
            for (guint j = 0; file_list && j < file_list->len; j++) {
                json_builder_add_string_value(b, file_list->pdata[j]);
            }
            json_builder_end_array(b);
            json_builder_set_member_name(b, "files");
            json_builder_begin_object(b);
            for (guint j = 0; file_list && j < file_list->len; j++) {
                const char *rel = file_list->pdata[j];
                bool is_text = g_str_has_suffix(rel, ".json") || g_str_has_suffix(rel, ".css") ||
                               g_str_has_suffix(rel, ".js") || g_str_has_suffix(rel, ".mjs") ||
                               g_str_has_suffix(rel, ".svg") || g_str_has_suffix(rel, ".txt") ||
                               g_str_has_suffix(rel, ".md") || g_str_has_suffix(rel, ".html");
                if (!is_text) {
                    continue;
                }
                g_autofree char *fdata = NULL;
                gsize flen = 0;
                if (web_mods_read_file(mod_id, rel, &fdata, &flen, NULL, 0) &&
                    flen <= 512u * 1024u && g_utf8_validate(fdata, (gssize)flen, NULL)) {
                    json_builder_set_member_name(b, rel);
                    json_builder_add_string_value(b, fdata);
                }
            }
            json_builder_end_object(b);
            json_builder_end_object(b);
            web_mod_free(wm);
            g_autofree char *js = json_build_to_string(b);
            send_json(srv, fd, 200, js);
            return;
        }
        if (g_str_equal(m, "PATCH")) {
            JsonParser *parser = NULL;
            JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
            if (!obj) {
                send_json_error(srv, fd, 400, "Invalid JSON");
                return;
            }
            char merr[256] = {0};
            bool ok = true;
            if (json_object_has_member(obj, "files") && !json_object_get_null_member(obj, "files")) {
                JsonNode *fn = json_object_get_member(obj, "files");
                if (!fn || !JSON_NODE_HOLDS_OBJECT(fn)) {
                    g_object_unref(parser);
                    send_json_error(srv, fd, 400, "'files' must be an object");
                    return;
                }
                JsonObject *fobj = json_node_get_object(fn);
                g_autoptr(GList) keys = json_object_get_members(fobj);
                for (GList *l = keys; l && ok; l = l->next) {
                    const char *rel = l->data;
                    const char *val = jstr(fobj, rel);
                    if (!val) {
                        snprintf(merr, sizeof merr, "File '%s' content must be a string", rel);
                        ok = false;
                        break;
                    }
                    ok = web_mods_save_file(mod_id, rel, val, merr, sizeof merr);
                }
            }
            if (ok && json_object_has_member(obj, "enabled") &&
                !json_object_get_null_member(obj, "enabled")) {
                ok = web_mods_set_enabled(mod_id, jbool(obj, "enabled", true), merr, sizeof merr);
            }
            g_object_unref(parser);
            if (!ok) {
                send_json_error(srv, fd, 400, merr[0] ? merr : "Failed to update mod");
                return;
            }
            WebMod *wm = web_mods_find(mod_id);
            g_autoptr(GPtrArray) list = web_mods_scan();
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, TRUE);
            if (wm) {
                json_builder_set_member_name(b, "mod");
                json_add_web_mod_obj(b, wm);
                web_mod_free(wm);
            }
            json_builder_set_member_name(b, "mods");
            json_add_web_mods_array(b, list);
            json_builder_end_object(b);
            g_autofree char *js = json_build_to_string(b);
            send_json(srv, fd, 200, js);
            return;
        }
        if (g_str_equal(m, "DELETE")) {
            char derr[256] = {0};
            if (!web_mods_delete(mod_id, derr, sizeof derr)) {
                send_json_error(srv, fd, 404, derr[0] ? derr : "Failed to delete mod");
                return;
            }
            g_autoptr(GPtrArray) list = web_mods_scan();
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, TRUE);
            json_builder_set_member_name(b, "mods");
            json_add_web_mods_array(b, list);
            json_builder_end_object(b);
            g_autofree char *js = json_build_to_string(b);
            send_json(srv, fd, 200, js);
            return;
        }
    }
#endif

    // ---------- Skills (Global & Workspace, incl. Claude SKILL.md YAML frontmatter) ----------
    if (g_str_equal(m, "GET") && g_str_equal(p, "/api/skills")) {
        g_autofree char *gdir = profile_skills_dir();
        if (gdir && *gdir) {
            g_mkdir_with_parents(gdir, 0700);
        }
        g_mutex_lock(&srv->lock);
        bool no_ws = server_no_workspace_locked(srv);
        const char *sk_root = no_ws ? NULL : srv->session->path;
        g_autofree char *wdir = no_ws ? NULL : profile_workspace_skills_dir(srv->session->path);
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "skills_dir");
        json_builder_add_string_value(b, gdir ? gdir : "");
        json_builder_set_member_name(b, "workspace_skills_dir");
        json_builder_add_string_value(b, wdir ? wdir : "");
        json_builder_set_member_name(b, "skills");
        json_add_skills_array(b, sk_root, srv->prof);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        g_mutex_unlock(&srv->lock);
        send_json(srv, fd, 200, js);
        return;
    }
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/skills/install")) {
        JsonParser *parser = NULL;
        JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
        if (!obj) {
            send_json_error(srv, fd, 400, "Invalid JSON");
            return;
        }
        const char *filename = jstr(obj, "filename");
        const char *content = jstr(obj, "content");
        const char *scope = jstr(obj, "scope");
        if (!content || !*content) {
            g_object_unref(parser);
            send_json_error(srv, fd, 400, "Missing 'content' field");
            return;
        }
        g_mutex_lock(&srv->lock);
        if (scope && g_ascii_strcasecmp(scope, "workspace") == 0 &&
            server_no_workspace_locked(srv)) {
            g_mutex_unlock(&srv->lock);
            g_object_unref(parser);
            send_json_error(srv, fd, 403,
                            "Workspace skill mutations are disabled (--no-workspace)");
            return;
        }
        const char *ws =
            (scope && g_ascii_strcasecmp(scope, "workspace") == 0) ? srv->session->path : NULL;
        g_autofree char *inst_name = NULL;
        g_autofree char *inst_path = NULL;
        char serr[256] = {0};
        bool ok = tools_install_skill_content(filename ? filename : "skill.md", content, ws,
                                              &inst_name, &inst_path, serr, sizeof serr);
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, ok);
        if (!ok) {
            json_builder_set_member_name(b, "error");
            json_builder_add_string_value(b, serr[0] ? serr : "Failed to save skill");
        } else {
            json_builder_set_member_name(b, "installed");
            json_builder_add_string_value(b, inst_name ? inst_name : "");
            json_builder_set_member_name(b, "path");
            json_builder_add_string_value(b, inst_path ? inst_path : "");
            json_builder_set_member_name(b, "skills");
            json_add_skills_array(b, server_no_workspace_locked(srv) ? NULL : srv->session->path,
                                  srv->prof);
        }
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        g_mutex_unlock(&srv->lock);
        g_object_unref(parser);
        send_json(srv, fd, ok ? 200 : 400, js);
        return;
    }
    if (g_str_has_prefix(p, "/api/skills/")) {
        const char *sk_rest = p + strlen("/api/skills/");
        const char *slash = strchr(sk_rest, '/');
        g_autofree char *scope_q = srv_query_param(req->query, "scope");
        if (g_str_equal(m, "GET") && slash && g_str_equal(slash, "/source")) {
            g_autofree char *sk_name = srv_url_decode(sk_rest, (size_t)(slash - sk_rest));
            g_mutex_lock(&srv->lock);
            g_autofree char *content = NULL;
            g_autofree char *spath = NULL;
            g_autofree char *src = NULL;
            bool readonly = false;
            char serr[256] = {0};
            const char *sk_root = server_no_workspace_locked(srv) ? NULL : srv->session->path;
            bool ok = tools_read_skill_source_for_profile(sk_root, srv->prof, sk_name,
                                                          scope_q, &content, &spath, &src,
                                                          &readonly, serr, sizeof serr);
            g_mutex_unlock(&srv->lock);
            if (!ok) {
                send_json_error(srv, fd, 404, serr[0] ? serr : "Skill not found");
                return;
            }
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, TRUE);
            json_builder_set_member_name(b, "name");
            json_builder_add_string_value(b, sk_name);
            json_builder_set_member_name(b, "source");
            json_builder_add_string_value(b, src ? src : "");
            json_builder_set_member_name(b, "path");
            json_builder_add_string_value(b, spath ? spath : "");
            json_builder_set_member_name(b, "readonly");
            json_builder_add_boolean_value(b, readonly);
            json_builder_set_member_name(b, "content");
            json_builder_add_string_value(b, content ? content : "");
            json_builder_end_object(b);
            g_autofree char *js = json_build_to_string(b);
            send_json(srv, fd, 200, js);
            return;
        }
        if (g_str_equal(m, "DELETE") && !slash) {
            g_autofree char *sk_name = srv_url_decode(sk_rest, strlen(sk_rest));
            g_mutex_lock(&srv->lock);
            bool no_ws = server_no_workspace_locked(srv);
            if (no_ws && scope_q && g_ascii_strcasecmp(scope_q, "workspace") == 0) {
                g_mutex_unlock(&srv->lock);
                send_json_error(srv, fd, 403,
                                "Workspace skill mutations are disabled (--no-workspace)");
                return;
            }
            const char *sk_root = no_ws ? NULL : srv->session->path;
            char derr[256] = {0};
            bool ok = tools_delete_skill(sk_root, sk_name, scope_q, derr, sizeof derr);
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, ok);
            if (!ok) {
                json_builder_set_member_name(b, "error");
                json_builder_add_string_value(b, derr[0] ? derr : "Failed to delete skill");
            } else {
                json_builder_set_member_name(b, "skills");
                json_add_skills_array(b, sk_root, srv->prof);
            }
            json_builder_end_object(b);
            g_autofree char *js = json_build_to_string(b);
            g_mutex_unlock(&srv->lock);
            send_json(srv, fd, ok ? 200 : 400, js);
            return;
        }
    }

    // ---------- Subagents ----------
    if (g_str_equal(m, "GET") && g_str_equal(p, "/api/subagents")) {
        g_mutex_lock(&srv->lock);
        g_autoptr(GPtrArray) subs = agent_snapshot_subagents_full(srv->agent, srv->session);
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "subagents");
        json_add_subagents_array(b, subs);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        g_mutex_unlock(&srv->lock);
        send_json(srv, fd, 200, js);
        return;
    }
    if (g_str_equal(m, "GET") && g_str_has_prefix(p, "/api/subagents/") &&
        g_str_has_suffix(p, "/chat")) {
        const char *ns = p + strlen("/api/subagents/");
        size_t nlen = strlen(ns) - strlen("/chat");
        g_autofree char *sub_name = srv_url_decode(ns, nlen);
        g_autofree char *round_s = srv_query_param(req->query, "round");
        int round = round_s ? atoi(round_s) : 0;
        g_mutex_lock(&srv->lock);
        int sid = srv->session ? srv->session->id : 0;
        SubAgentChatView *cv =
            agent_snapshot_subagent_chat(srv->agent, srv->session, sub_name, round);
        if (!cv) {
            g_mutex_unlock(&srv->lock);
            send_json_error(srv, fd, 404, "Subagent not found");
            return;
        }
        gint64 now = g_get_monotonic_time();
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "session_id");
        json_builder_add_int_value(b, sid);
        json_builder_set_member_name(b, "read_only");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "from_transcript");
        json_builder_add_boolean_value(b, cv->from_transcript);
        json_builder_set_member_name(b, "subagent");
        json_add_subagent_obj(b, cv->meta, now);
        json_builder_set_member_name(b, "live_status");
        json_builder_add_string_value(b, cv->live_status ? cv->live_status : "");
        json_builder_set_member_name(b, "live_reasoning");
        json_builder_add_string_value(b, cv->live_reasoning ? cv->live_reasoning : "");
        if (cv->live_tool_name && *cv->live_tool_name) {
            json_builder_set_member_name(b, "live_tool");
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "name");
            json_builder_add_string_value(b, cv->live_tool_name);
            json_builder_set_member_name(b, "argument");
            json_builder_add_string_value(b, cv->live_tool_arg ? cv->live_tool_arg : "");
            json_builder_end_object(b);
        }
        json_builder_set_member_name(b, "events");
        json_builder_begin_array(b);
        for (guint i = 0; cv->events && i < cv->events->len; i++) {
            const Event *e = cv->events->pdata[i];
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "id");
            json_builder_add_int_value(b, e->id);
            json_builder_set_member_name(b, "turn");
            json_builder_add_int_value(b, e->turn);
            json_builder_set_member_name(b, "kind");
            json_builder_add_string_value(b, e->kind ? e->kind : "");
            json_builder_set_member_name(b, "body");
            json_builder_add_string_value(b, e->body ? e->body : "");
            json_builder_set_member_name(b, "elapsed_ms");
            json_builder_add_int_value(b, e->elapsed_us > 0 ? e->elapsed_us / 1000 : 0);
            json_builder_end_object(b);
        }
        json_builder_end_array(b);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        subagent_chat_view_free(cv);
        g_mutex_unlock(&srv->lock);
        send_json(srv, fd, 200, js);
        return;
    }
    if (g_str_equal(m, "POST") && g_str_has_prefix(p, "/api/subagents/") &&
        g_str_has_suffix(p, "/stop")) {
        const char *ns = p + strlen("/api/subagents/");
        size_t nlen = strlen(ns) - strlen("/stop");
        g_autofree char *sub_name = srv_url_decode(ns, nlen);
        g_autofree char *smsg = NULL;
        bool ok = agent_stop_subagent(srv->agent, sub_name, &smsg);
        g_mutex_lock(&srv->lock);
        broadcast_subagents_locked(srv);
        g_autoptr(GPtrArray) subs = agent_snapshot_subagents_full(srv->agent, srv->session);
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, ok);
        json_builder_set_member_name(b, "message");
        json_builder_add_string_value(b, smsg ? smsg : (ok ? "Subagent stopped" : "Subagent not found"));
        json_builder_set_member_name(b, "subagents");
        json_add_subagents_array(b, subs);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        g_mutex_unlock(&srv->lock);
        send_json(srv, fd, ok ? 200 : 404, js);
        return;
    }

    // ---------- Agents (separated from Packs) ----------
    if (g_str_equal(m, "GET") && g_str_equal(p, "/api/agents")) {
        g_autofree char *gdir = profile_agents_dir();
        g_mutex_lock(&srv->lock);
        bool no_ws = server_no_workspace_locked(srv);
        g_autofree char *wdir = no_ws ? NULL : profile_workspace_agents_dir(srv->session->path);
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "active_agent");
        json_builder_add_string_value(
            b, (srv->prof->active_agent && *srv->prof->active_agent) ? srv->prof->active_agent
                                                                     : "coding");
        json_builder_set_member_name(b, "agents_dir");
        json_builder_add_string_value(b, gdir ? gdir : "");
        json_builder_set_member_name(b, "workspace_agents_dir");
        json_builder_add_string_value(b, wdir ? wdir : "");
        json_builder_set_member_name(b, "agents");
        json_add_agents_array(b, srv->prof);
        json_builder_set_member_name(b, "packs");
        json_add_packs_array(b, srv->prof);
        json_builder_set_member_name(b, "profile");
        json_add_profile_obj(b, srv->prof);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        g_mutex_unlock(&srv->lock);
        send_json(srv, fd, 200, js);
        return;
    }
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/agents/reload")) {
        g_mutex_lock(&srv->lock);
        if (srv->busy) {
            g_mutex_unlock(&srv->lock);
            send_json_error(srv, fd, 409, "Cannot reload agents while a turn is running");
            return;
        }
        profile_load_default_packs(srv->prof,
                                   server_no_workspace_locked(srv) ? NULL : srv->session->path);
        agent_refresh_system_prompt(srv->agent);
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "agents");
        json_add_agents_array(b, srv->prof);
        json_builder_set_member_name(b, "packs");
        json_add_packs_array(b, srv->prof);
        json_builder_set_member_name(b, "profile");
        json_add_profile_obj(b, srv->prof);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        g_mutex_unlock(&srv->lock);
        send_json(srv, fd, 200, js);
        return;
    }
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/agents/install")) {
        JsonParser *parser = NULL;
        JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
        if (!obj) {
            send_json_error(srv, fd, 400, "Invalid JSON");
            return;
        }
        const char *filename = jstr(obj, "filename");
        const char *content = jstr(obj, "content");
        const char *source = jstr(obj, "source");
        const char *scope = jstr(obj, "scope");

        g_mutex_lock(&srv->lock);
        if (srv->busy) {
            g_mutex_unlock(&srv->lock);
            g_object_unref(parser);
            send_json_error(srv, fd, 409, "Cannot install agents while a turn is running");
            return;
        }
        if (scope && g_ascii_strcasecmp(scope, "workspace") == 0 &&
            server_no_workspace_locked(srv)) {
            g_mutex_unlock(&srv->lock);
            g_object_unref(parser);
            send_json_error(srv, fd, 403,
                            "Workspace agent mutations are disabled (--no-workspace)");
            return;
        }
        const char *ws_root =
            (scope && g_ascii_strcasecmp(scope, "workspace") == 0) ? srv->session->path : NULL;
        char ierr[256] = {0};
        g_autofree char *installed_name = NULL;
        bool ok = false;
        if (content && *content) {
            ok = profile_install_agent_content(srv->prof, filename ? filename : "agent.lua",
                                               content, ws_root, &installed_name, ierr,
                                               sizeof ierr);
        } else if (source && *source) {
            ok = profile_install_agent_addon(srv->prof, source, ws_root, &installed_name, ierr,
                                             sizeof ierr);
        } else {
            g_strlcpy(ierr, "Provide either 'content' (file upload/paste) or 'source' (path/URL)",
                      sizeof ierr);
        }
        if (ok) {
            agent_refresh_system_prompt(srv->agent);
        }
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, ok);
        if (ok) {
            json_builder_set_member_name(b, "name");
            json_builder_add_string_value(b, installed_name ? installed_name : "");
            json_builder_set_member_name(b, "is_agent");
            json_builder_add_boolean_value(b, TRUE);
            json_builder_set_member_name(b, "agents");
            json_add_agents_array(b, srv->prof);
            json_builder_set_member_name(b, "packs");
            json_add_packs_array(b, srv->prof);
            json_builder_set_member_name(b, "profile");
            json_add_profile_obj(b, srv->prof);
        } else {
            json_builder_set_member_name(b, "error");
            json_builder_add_string_value(b, ierr[0] ? ierr : "Agent install failed");
        }
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        g_mutex_unlock(&srv->lock);
        g_object_unref(parser);
        send_json(srv, fd, ok ? 200 : 400, js);
        return;
    }
    if (g_str_has_prefix(p, "/api/agents/")) {
        const char *rest = p + strlen("/api/agents/");
        const char *slash = strchr(rest, '/');
        if (g_str_equal(m, "GET") && slash && g_str_equal(slash, "/source")) {
            g_autofree char *pname = srv_url_decode(rest, (size_t)(slash - rest));
            g_mutex_lock(&srv->lock);
            PackInfo *pk = profile_find_pack(srv->prof, pname);
            g_autofree char *spath = (pk && pk->source_path) ? g_strdup(pk->source_path) : NULL;
            bool is_ag = pk ? pk->is_agent : true;
            g_mutex_unlock(&srv->lock);
            if (!spath || !*spath || !g_file_test(spath, G_FILE_TEST_IS_REGULAR)) {
                send_json_error(srv, fd, 404, "Agent source file not found");
                return;
            }
            g_autofree char *raw = NULL;
            if (!g_file_get_contents(spath, &raw, NULL, NULL)) {
                send_json_error(srv, fd, 500, "Failed to read agent source");
                return;
            }
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, TRUE);
            json_builder_set_member_name(b, "name");
            json_builder_add_string_value(b, pname);
            json_builder_set_member_name(b, "is_agent");
            json_builder_add_boolean_value(b, is_ag);
            json_builder_set_member_name(b, "source_path");
            json_builder_add_string_value(b, spath);
            json_builder_set_member_name(b, "is_lua");
            json_builder_add_boolean_value(b, g_str_has_suffix(spath, ".lua"));
            json_builder_set_member_name(b, "content");
            json_builder_add_string_value(b, raw ? raw : "");
            json_builder_end_object(b);
            g_autofree char *js = json_build_to_string(b);
            send_json(srv, fd, 200, js);
            return;
        }
        if (g_str_equal(m, "DELETE") && !slash) {
            g_autofree char *pname = srv_url_decode_path(rest, strlen(rest));
            if (!pname) {
                send_json_error(srv, fd, 400, "Invalid agent name");
                return;
            }
            char derr[256] = {0};
            g_mutex_lock(&srv->lock);
            if (srv->busy) {
                g_mutex_unlock(&srv->lock);
                send_json_error(srv, fd, 409, "Cannot delete agents while a turn is running");
                return;
            }
            bool was_active = srv->prof->active_agent &&
                              g_ascii_strcasecmp(srv->prof->active_agent, pname) == 0;
            bool ok = profile_delete_custom_pack(srv->prof, pname, true, derr, sizeof derr);
            if (ok) {
                if (was_active) {
                    if (server_no_workspace_locked(srv)) {
                srv->prof->no_workspace = true;
                profile_set_pack_enabled(srv->prof, "fs", false);
                profile_set_pack_enabled(srv->prof, "exec", false);
            }
            config_set_active_agent(srv->cfg, srv->prof->active_agent);
                    config_save(srv->cfg, NULL);
                }
                agent_refresh_system_prompt(srv->agent);
            }
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, ok);
            if (!ok) {
                json_builder_set_member_name(b, "error");
                json_builder_add_string_value(b, derr[0] ? derr : "Delete failed");
            } else {
                json_builder_set_member_name(b, "agents");
                json_add_agents_array(b, srv->prof);
                json_builder_set_member_name(b, "packs");
                json_add_packs_array(b, srv->prof);
                json_builder_set_member_name(b, "profile");
                json_add_profile_obj(b, srv->prof);
            }
            json_builder_end_object(b);
            g_autofree char *js = json_build_to_string(b);
            g_mutex_unlock(&srv->lock);
            send_json(srv, fd, ok ? 200 : 400, js);
            return;
        }
    }

    // ---------- Packs ----------
    if (g_str_equal(m, "GET") && g_str_equal(p, "/api/packs")) {
        g_autofree char *gdir = profile_packs_dir();
        g_autofree char *gadir = profile_agents_dir();
        g_mutex_lock(&srv->lock);
        bool no_ws = server_no_workspace_locked(srv);
        g_autofree char *wdir = no_ws ? NULL : profile_workspace_packs_dir(srv->session->path);
        g_autofree char *wadir = no_ws ? NULL : profile_workspace_agents_dir(srv->session->path);
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "packs_dir");
        json_builder_add_string_value(b, gdir ? gdir : "");
        json_builder_set_member_name(b, "workspace_packs_dir");
        json_builder_add_string_value(b, wdir ? wdir : "");
        json_builder_set_member_name(b, "agents_dir");
        json_builder_add_string_value(b, gadir ? gadir : "");
        json_builder_set_member_name(b, "workspace_agents_dir");
        json_builder_add_string_value(b, wadir ? wadir : "");
        json_builder_set_member_name(b, "packs");
        json_add_packs_array(b, srv->prof);
        json_builder_set_member_name(b, "agents");
        json_add_agents_array(b, srv->prof);
        json_builder_set_member_name(b, "profile");
        json_add_profile_obj(b, srv->prof);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        g_mutex_unlock(&srv->lock);
        send_json(srv, fd, 200, js);
        return;
    }
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/packs/reload")) {
        g_mutex_lock(&srv->lock);
        if (srv->busy) {
            g_mutex_unlock(&srv->lock);
            send_json_error(srv, fd, 409, "Cannot reload packs while a turn is running");
            return;
        }
        profile_load_default_packs(srv->prof,
                                   server_no_workspace_locked(srv) ? NULL : srv->session->path);
        agent_refresh_system_prompt(srv->agent);
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "packs");
        json_add_packs_array(b, srv->prof);
        json_builder_set_member_name(b, "agents");
        json_add_agents_array(b, srv->prof);
        json_builder_set_member_name(b, "profile");
        json_add_profile_obj(b, srv->prof);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        g_mutex_unlock(&srv->lock);
        send_json(srv, fd, 200, js);
        return;
    }
#ifndef COLOSSEUM_SERVER_ONLY
    if (g_str_equal(m, "POST") &&
        (g_str_equal(p, "/api/packs/ai-build") || g_str_equal(p, "/api/skills/ai-build"))) {
        handle_api_packs_ai_build(srv, fd, req);
        return;
    }
#endif
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/packs/validate")) {
        JsonParser *parser = NULL;
        JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
        if (!obj) {
            send_json_error(srv, fd, 400, "Invalid JSON");
            return;
        }
        const char *filename = jstr(obj, "filename");
        const char *content = jstr(obj, "content");
        const char *kind = jstr(obj, "kind");
        bool as_agent = kind && g_ascii_strcasecmp(kind, "agent") == 0;
        if (!content || !*content) {
            g_object_unref(parser);
            send_json_error(srv, fd, 400, "Content is empty");
            return;
        }
        g_autofree char *tmp_dir = g_dir_make_tmp("colo-validate-XXXXXX", NULL);
        if (!tmp_dir) {
            g_object_unref(parser);
            send_json_error(srv, fd, 500, "Failed to allocate temporary validation directory");
            return;
        }
        g_autofree char *check_dir =
            as_agent ? g_build_filename(tmp_dir, "agents", NULL) : g_strdup(tmp_dir);
        if (as_agent && check_dir) {
            g_mkdir_with_parents(check_dir, 0700);
        }
        g_autofree char *base = g_path_get_basename(filename && *filename ? filename : "addon.lua");
        if (!g_str_has_suffix(base, ".lua") && !g_str_has_suffix(base, ".ini")) {
            char *with_ext = g_strconcat(base, ".lua", NULL);
            g_free(base);
            base = with_ext;
        }
        g_autofree char *tmp_file = g_build_filename(check_dir, base, NULL);
        g_file_set_contents(tmp_file, content, -1, NULL);

        ProtocolProfile *probe = profile_new_default();
        guint before_n = probe->packs->len;
        char verr[512] = {0};
        bool valid = g_str_has_suffix(tmp_file, ".lua")
                         ? lua_pack_validate_file(probe, tmp_file, verr, sizeof verr)
                         : profile_load_pack_file(probe, tmp_file, verr, sizeof verr);
        PackInfo *added =
            (valid && probe->packs->len > before_n) ? probe->packs->pdata[probe->packs->len - 1]
                                                    : NULL;

        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "valid");
        json_builder_add_boolean_value(b, valid && added != NULL);
        if (valid && added) {
            json_builder_set_member_name(b, "name");
            json_builder_add_string_value(b, added->name ? added->name : "");
            json_builder_set_member_name(b, "is_agent");
            json_builder_add_boolean_value(b, added->is_agent);
            json_builder_set_member_name(b, "description");
            json_builder_add_string_value(b, added->description ? added->description : "");
            json_add_pack_skills_and_cmds(b, probe, added);
        } else {
            json_builder_set_member_name(b, "error");
            json_builder_add_string_value(b, verr[0] ? verr : "Validation failed");
        }
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);

        profile_free(probe);
        g_unlink(tmp_file);
        if (as_agent) {
            g_rmdir(check_dir);
        }
        g_rmdir(tmp_dir);
        g_object_unref(parser);
        send_json(srv, fd, 200, js);
        return;
    }
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/packs/install")) {
        JsonParser *parser = NULL;
        JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
        if (!obj) {
            send_json_error(srv, fd, 400, "Invalid JSON");
            return;
        }
        const char *filename = jstr(obj, "filename");
        const char *content = jstr(obj, "content");
        const char *source = jstr(obj, "source");
        const char *scope = jstr(obj, "scope");

        g_mutex_lock(&srv->lock);
        if (srv->busy) {
            g_mutex_unlock(&srv->lock);
            g_object_unref(parser);
            send_json_error(srv, fd, 409, "Cannot install packs while a turn is running");
            return;
        }
        if (scope && g_ascii_strcasecmp(scope, "workspace") == 0 &&
            server_no_workspace_locked(srv)) {
            g_mutex_unlock(&srv->lock);
            g_object_unref(parser);
            send_json_error(srv, fd, 403,
                            "Workspace pack mutations are disabled (--no-workspace)");
            return;
        }
        const char *ws_root =
            (scope && g_ascii_strcasecmp(scope, "workspace") == 0) ? srv->session->path : NULL;
        char ierr[256] = {0};
        g_autofree char *installed_name = NULL;
        bool ok = false;
        if (content && *content) {
            ok = profile_install_pack_content(srv->prof, filename ? filename : "addon.lua", content,
                                              ws_root, &installed_name, ierr, sizeof ierr);
        } else if (source && *source) {
            ok = profile_install_pack_addon(srv->prof, source, ws_root, &installed_name, ierr,
                                            sizeof ierr);
        } else {
            g_strlcpy(ierr, "Provide either 'content' (file upload/paste) or 'source' (path/URL)",
                      sizeof ierr);
        }
        bool installed_is_agent = false;
        if (ok) {
            PackInfo *ipk = installed_name ? profile_find_pack(srv->prof, installed_name) : NULL;
            installed_is_agent = ipk && ipk->is_agent;
            agent_refresh_system_prompt(srv->agent);
        }
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, ok);
        if (ok) {
            json_builder_set_member_name(b, "name");
            json_builder_add_string_value(b, installed_name ? installed_name : "");
            json_builder_set_member_name(b, "is_agent");
            json_builder_add_boolean_value(b, installed_is_agent);
            json_builder_set_member_name(b, "packs");
            json_add_packs_array(b, srv->prof);
            json_builder_set_member_name(b, "agents");
            json_add_agents_array(b, srv->prof);
            json_builder_set_member_name(b, "profile");
            json_add_profile_obj(b, srv->prof);
        } else {
            json_builder_set_member_name(b, "error");
            json_builder_add_string_value(b, ierr[0] ? ierr : "Install failed");
        }
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        g_mutex_unlock(&srv->lock);
        g_object_unref(parser);
        send_json(srv, fd, ok ? 200 : 400, js);
        return;
    }
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/packs/test")) {
        JsonParser *parser = NULL;
        JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
        if (!obj) {
            send_json_error(srv, fd, 400, "Invalid JSON");
            return;
        }
        const char *cmd_name = jstr(obj, "command");
        const char *lua_code = jstr(obj, "lua_code");
        const char *arg = jstr(obj, "argument");
        const char *body_txt = jstr(obj, "body");
        g_autofree char *arg_dup = g_strdup(arg ? arg : "");
        g_autofree char *body_dup = g_strdup(body_txt ? body_txt : "");

        g_mutex_lock(&srv->lock);
        if (server_no_workspace_locked(srv)) {
            g_mutex_unlock(&srv->lock);
            g_object_unref(parser);
            send_json_error(srv, fd, 403, "Pack Lua testing is disabled (--no-workspace)");
            return;
        }
        g_autofree char *root_dup = g_strdup(srv->session->path ? srv->session->path : ".");
        CommandSpec tmp = {0};
        bool found = false;
        if (lua_code && *lua_code) {
            tmp.name = g_strdup(cmd_name && *cmd_name ? cmd_name : "test");
            tmp.pack_name = g_strdup("preview");
            tmp.handler_kind = CMD_HANDLER_LUA;
            tmp.handler_target = g_strdup(lua_code);
            tmp.timeout_sec = 10;
            found = true;
        } else if (cmd_name && *cmd_name) {
            const CommandSpec *spec = profile_find_command(srv->prof, cmd_name, strlen(cmd_name));
            if (spec && spec->custom && spec->handler_kind == CMD_HANDLER_LUA) {
                tmp.name = g_strdup(spec->name);
                tmp.pack_name = g_strdup(spec->pack_name ? spec->pack_name : "custom");
                tmp.handler_kind = CMD_HANDLER_LUA;
                tmp.handler_target = g_strdup(spec->handler_target ? spec->handler_target : "");
                tmp.timeout_sec = spec->timeout_sec >= 0 ? spec->timeout_sec : 15;
                found = true;
            }
        }
        g_mutex_unlock(&srv->lock);
        g_object_unref(parser);

        if (!found) {
            send_json_error(srv, fd, 404, "Lua command not found");
            return;
        }
        const char *rkind = "err";
        g_autofree char *out =
            lua_pack_execute(NULL, &tmp, root_dup, arg_dup, body_dup, NULL, &rkind);
        g_free(tmp.name);
        g_free(tmp.pack_name);
        g_free(tmp.handler_target);

        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, g_str_equal(rkind, "out"));
        json_builder_set_member_name(b, "kind");
        json_builder_add_string_value(b, rkind);
        json_builder_set_member_name(b, "output");
        json_builder_add_string_value(b, out ? out : "");
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        send_json(srv, fd, 200, js);
        return;
    }
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/packs")) {
        handle_api_packs_post(srv, fd, req);
        return;
    }
    if (g_str_has_prefix(p, "/api/packs/")) {
        const char *pack_rest = p + strlen("/api/packs/");
        const char *slash = strchr(pack_rest, '/');
        if (g_str_equal(m, "GET") && slash && g_str_equal(slash, "/source")) {
            g_autofree char *pname = srv_url_decode(pack_rest, (size_t)(slash - pack_rest));
            g_mutex_lock(&srv->lock);
            PackInfo *pk = profile_find_pack(srv->prof, pname);
            g_autofree char *spath = (pk && pk->source_path) ? g_strdup(pk->source_path) : NULL;
            g_mutex_unlock(&srv->lock);
            if (!spath || !*spath || !g_file_test(spath, G_FILE_TEST_IS_REGULAR)) {
                send_json_error(srv, fd, 404, "Pack source file not found");
                return;
            }
            g_autofree char *raw = NULL;
            if (!g_file_get_contents(spath, &raw, NULL, NULL)) {
                send_json_error(srv, fd, 500, "Failed to read pack source");
                return;
            }
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, TRUE);
            json_builder_set_member_name(b, "name");
            json_builder_add_string_value(b, pname);
            json_builder_set_member_name(b, "source_path");
            json_builder_add_string_value(b, spath);
            json_builder_set_member_name(b, "is_lua");
            json_builder_add_boolean_value(b, g_str_has_suffix(spath, ".lua"));
            json_builder_set_member_name(b, "content");
            json_builder_add_string_value(b, raw ? raw : "");
            json_builder_end_object(b);
            g_autofree char *js = json_build_to_string(b);
            send_json(srv, fd, 200, js);
            return;
        }
        const char *pack_name = pack_rest;
        if (g_str_equal(m, "PATCH") || g_str_equal(m, "POST")) {
            JsonParser *parser = NULL;
            JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
            if (!obj) {
                send_json_error(srv, fd, 400, "Invalid JSON");
                return;
            }
            const char *cmd_name = jstr(obj, "command");
            bool has_en = json_object_has_member(obj, "enabled");
            bool want_en = jbool(obj, "enabled", true);

            g_mutex_lock(&srv->lock);
            if (srv->busy) {
                g_mutex_unlock(&srv->lock);
                g_object_unref(parser);
                send_json_error(srv, fd, 409, "Cannot modify packs while a turn is running");
                return;
            }
            g_autofree char *decoded_pack = srv_url_decode_path(pack_name, strlen(pack_name));
            if (!decoded_pack) {
                g_mutex_unlock(&srv->lock);
                g_object_unref(parser);
                send_json_error(srv, fd, 400, "Invalid pack name");
                return;
            }
            PackInfo *pk = profile_find_pack(srv->prof, decoded_pack);
            if (!pk) {
                g_mutex_unlock(&srv->lock);
                g_object_unref(parser);
                send_json_error(srv, fd, 404, "Pack not found");
                return;
            }
            // Enforce pack-level locks from built-in or active custom Agent.
            // Packs forced ON or OFF by the active agent cannot be toggled manually;
            // non-forced packs remain freely toggleable!
            int forced = profile_pack_forced_state(srv->prof, pk->name);
            if (forced != 0) {
                g_autofree char *fmsg = g_strdup_printf(
                    "Pack '%s' is forced %s by active agent '%s'.", pk->name,
                    forced > 0 ? "ON" : "OFF",
                    srv->prof->active_agent ? srv->prof->active_agent : "coding");
                g_mutex_unlock(&srv->lock);
                g_object_unref(parser);
                send_json_error(srv, fd, 403, fmsg);
                return;
            }
            if (cmd_name && *cmd_name) {
                if (g_str_equal(cmd_name, "report")) {
                    // &report is automatically enabled for subagents (depth >= 1) and intentionally
                    // kept off for the depth-0 main agent (which replies with &say).
                } else {
                    profile_set_command_enabled(srv->prof, cmd_name, want_en);
                    if (pk->builtin && srv->prof->active_agent &&
                        g_str_equal(srv->prof->active_agent, "custom")) {
                        // Persist built-in command overrides in Custom agent across restarts.
                        g_autoptr(GString) dis = g_string_new(NULL);
                        g_autoptr(GString) ena = g_string_new(NULL);
                        for (guint ci = 0; srv->prof->commands && ci < srv->prof->commands->len;
                             ci++) {
                            const CommandSpec *cs = srv->prof->commands->pdata[ci];
                            if (cs->custom || g_str_equal(cs->name, "end") ||
                                g_str_equal(cs->name, "report")) {
                                continue;
                            }
                            PackInfo *cpk = profile_find_pack(srv->prof, cs->pack_name);
                            bool pack_on = cpk ? cpk->enabled : true;
                            if (pack_on && !cs->enabled) {
                                g_string_append_printf(dis, "%s%s", dis->len ? "," : "", cs->name);
                            } else if (!pack_on && cs->enabled) {
                                g_string_append_printf(ena, "%s%s", ena->len ? "," : "", cs->name);
                            }
                        }
                        config_set_disabled_commands(srv->cfg, dis->str);
                        config_set_enabled_commands(srv->cfg, ena->str);
                        config_save(srv->cfg, NULL);
                    }
                }
            } else {
                bool next_en = has_en ? want_en : !pk->enabled;
                profile_set_pack_enabled(srv->prof, pk->name, next_en);
                if (pk->builtin) {
                    if (srv->prof->active_agent && g_str_equal(srv->prof->active_agent, "custom")) {
                        config_set_pack_disabled(srv->cfg, pk->name, !next_en);
                        config_save(srv->cfg, NULL);
                    }
                } else if (pk->source_path && *pk->source_path) {
                    profile_save_pack_file(srv->prof, pk->name, pk->source_path, NULL, 0);
                }
            }
            agent_refresh_system_prompt(srv->agent);
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, TRUE);
            json_builder_set_member_name(b, "packs");
            json_add_packs_array(b, srv->prof);
            json_builder_set_member_name(b, "agents");
            json_add_agents_array(b, srv->prof);
            json_builder_end_object(b);
            g_autofree char *js = json_build_to_string(b);
            g_mutex_unlock(&srv->lock);
            g_object_unref(parser);
            send_json(srv, fd, 200, js);
            return;
        }
        if (g_str_equal(m, "DELETE")) {
            g_autofree char *decoded_name = srv_url_decode_path(pack_name, strlen(pack_name));
            if (!decoded_name) {
                send_json_error(srv, fd, 400, "Invalid pack name");
                return;
            }
            char derr[256] = {0};
            g_mutex_lock(&srv->lock);
            if (srv->busy) {
                g_mutex_unlock(&srv->lock);
                send_json_error(srv, fd, 409, "Cannot delete packs while a turn is running");
                return;
            }
            bool was_active = srv->prof->active_agent &&
                              g_ascii_strcasecmp(srv->prof->active_agent, decoded_name) == 0;
            bool ok = profile_delete_custom_pack(srv->prof, decoded_name, true, derr, sizeof derr);
            if (ok) {
                if (was_active) {
                    if (server_no_workspace_locked(srv)) {
                srv->prof->no_workspace = true;
                profile_set_pack_enabled(srv->prof, "fs", false);
                profile_set_pack_enabled(srv->prof, "exec", false);
            }
            config_set_active_agent(srv->cfg, srv->prof->active_agent);
                    config_save(srv->cfg, NULL);
                }
                agent_refresh_system_prompt(srv->agent);
            }
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, ok);
            if (!ok) {
                json_builder_set_member_name(b, "error");
                json_builder_add_string_value(b, derr);
            } else {
                json_builder_set_member_name(b, "packs");
                json_add_packs_array(b, srv->prof);
                json_builder_set_member_name(b, "agents");
                json_add_agents_array(b, srv->prof);
                json_builder_set_member_name(b, "profile");
                json_add_profile_obj(b, srv->prof);
            }
            json_builder_end_object(b);
            g_autofree char *js = json_build_to_string(b);
            g_mutex_unlock(&srv->lock);
            send_json(srv, fd, ok ? 200 : 400, js);
            return;
        }
    }

    // ---------- MCP Servers ----------
    if (g_str_equal(m, "GET") && g_str_equal(p, "/api/mcp")) {
        g_autofree char *upath = mcp_user_config_path();
        g_mutex_lock(&srv->lock);
        g_autofree char *wpath = mcp_workspace_config_path(srv->session->path);
        g_mutex_unlock(&srv->lock);
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "user_path");
        json_builder_add_string_value(b, upath ? upath : "");
        json_builder_set_member_name(b, "workspace_path");
        json_builder_add_string_value(b, wpath ? wpath : "");
        json_builder_set_member_name(b, "servers");
        json_add_mcp_servers_array(b);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        send_json(srv, fd, 200, js);
        return;
    }
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/mcp/reload")) {
        g_mutex_lock(&srv->lock);
        if (srv->busy) {
            g_mutex_unlock(&srv->lock);
            send_json_error(srv, fd, 409, "Cannot reload MCP servers while a turn is running");
            return;
        }
        mcp_reload(server_no_workspace_locked(srv) ? NULL : srv->session->path);
        agent_refresh_system_prompt(srv->agent);
        g_mutex_unlock(&srv->lock);
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "servers");
        json_add_mcp_servers_array(b);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        send_json(srv, fd, 200, js);
        return;
    }
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/mcp/import")) {
        JsonParser *parser = NULL;
        JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
        if (!obj) {
            send_json_error(srv, fd, 400, "Invalid JSON");
            return;
        }
        const char *raw_json = jstr(obj, "json");
        const char *scope = jstr(obj, "scope");
        g_mutex_lock(&srv->lock);
        if (srv->busy) {
            g_mutex_unlock(&srv->lock);
            g_object_unref(parser);
            send_json_error(srv, fd, 409, "Cannot import MCP servers while a turn is running");
            return;
        }
        if (scope && g_ascii_strcasecmp(scope, "workspace") == 0 &&
            server_no_workspace_locked(srv)) {
            g_mutex_unlock(&srv->lock);
            g_object_unref(parser);
            send_json_error(srv, fd, 403,
                            "Workspace MCP mutations are disabled (--no-workspace)");
            return;
        }
        const char *ws_root =
            (scope && g_ascii_strcasecmp(scope, "workspace") == 0) ? srv->session->path : NULL;
        char merr[256] = {0};
        int count = mcp_import_json(raw_json ? raw_json : req->body, ws_root, merr, sizeof merr);
        if (count > 0) {
            agent_refresh_system_prompt(srv->agent);
        }
        g_mutex_unlock(&srv->lock);
        g_object_unref(parser);
        if (count < 0) {
            send_json_error(srv, fd, 400, merr[0] ? merr : "Failed to import MCP JSON");
            return;
        }
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "imported");
        json_builder_add_int_value(b, count);
        json_builder_set_member_name(b, "servers");
        json_add_mcp_servers_array(b);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        send_json(srv, fd, 200, js);
        return;
    }
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/mcp")) {
        JsonParser *parser = NULL;
        JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
        if (!obj) {
            send_json_error(srv, fd, 400, "Invalid JSON");
            return;
        }
        McpServerInfo info = {0};
        info.name = g_strdup(jstr(obj, "name") ? jstr(obj, "name") : "");
        info.description = g_strdup(jstr(obj, "description") ? jstr(obj, "description") : "");
        const char *tr = jstr(obj, "transport");
        info.transport = (tr && g_ascii_strcasecmp(tr, "http") == 0) ? MCP_TRANSPORT_HTTP
                                                                     : MCP_TRANSPORT_STDIO;
        info.command = g_strdup(jstr(obj, "command") ? jstr(obj, "command") : "");
        info.url = g_strdup(jstr(obj, "url") ? jstr(obj, "url") : "");
        info.enabled = jbool(obj, "enabled", true);
        info.args = g_ptr_array_new_with_free_func(g_free);
        info.env = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
        info.headers = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
        if (json_object_has_member(obj, "args") && !json_object_get_null_member(obj, "args")) {
            JsonNode *an = json_object_get_member(obj, "args");
            if (JSON_NODE_HOLDS_ARRAY(an)) {
                JsonArray *arr = json_node_get_array(an);
                for (guint i = 0; i < json_array_get_length(arr); i++) {
                    const char *a = json_array_get_string_element(arr, i);
                    if (a) g_ptr_array_add(info.args, g_strdup(a));
                }
            }
        }
        if (json_object_has_member(obj, "env") && !json_object_get_null_member(obj, "env")) {
            JsonNode *en = json_object_get_member(obj, "env");
            if (JSON_NODE_HOLDS_OBJECT(en)) {
                JsonObject *eo = json_node_get_object(en);
                GList *keys = json_object_get_members(eo);
                for (GList *it = keys; it; it = it->next) {
                    const char *k = it->data;
                    const char *v = jstr(eo, k);
                    if (k && v) g_hash_table_replace(info.env, g_strdup(k), g_strdup(v));
                }
                g_list_free(keys);
            }
        }
        if (json_object_has_member(obj, "headers") && !json_object_get_null_member(obj, "headers")) {
            JsonNode *hn = json_object_get_member(obj, "headers");
            if (JSON_NODE_HOLDS_OBJECT(hn)) {
                JsonObject *ho = json_node_get_object(hn);
                GList *keys = json_object_get_members(ho);
                for (GList *it = keys; it; it = it->next) {
                    const char *k = it->data;
                    const char *v = jstr(ho, k);
                    if (k && v) g_hash_table_replace(info.headers, g_strdup(k), g_strdup(v));
                }
                g_list_free(keys);
            }
        }
        const char *scope = jstr(obj, "scope");
        g_mutex_lock(&srv->lock);
        if (srv->busy) {
            g_mutex_unlock(&srv->lock);
            g_free(info.name);
            g_free(info.description);
            g_free(info.command);
            g_free(info.url);
            g_ptr_array_unref(info.args);
            g_hash_table_unref(info.env);
            g_hash_table_unref(info.headers);
            g_object_unref(parser);
            send_json_error(srv, fd, 409, "Cannot modify MCP servers while a turn is running");
            return;
        }
        if (scope && g_ascii_strcasecmp(scope, "workspace") == 0 &&
            server_no_workspace_locked(srv)) {
            g_mutex_unlock(&srv->lock);
            g_free(info.name);
            g_free(info.description);
            g_free(info.command);
            g_free(info.url);
            g_ptr_array_unref(info.args);
            g_hash_table_unref(info.env);
            g_hash_table_unref(info.headers);
            g_object_unref(parser);
            send_json_error(srv, fd, 403,
                            "Workspace MCP mutations are disabled (--no-workspace)");
            return;
        }
        const char *ws_root =
            (scope && g_ascii_strcasecmp(scope, "workspace") == 0) ? srv->session->path : NULL;
        char merr[256] = {0};
        bool ok = mcp_upsert_server(&info, ws_root, merr, sizeof merr);
        if (ok) {
            agent_refresh_system_prompt(srv->agent);
        }
        g_mutex_unlock(&srv->lock);
        g_free(info.name);
        g_free(info.description);
        g_free(info.command);
        g_free(info.url);
        g_ptr_array_unref(info.args);
        g_hash_table_unref(info.env);
        g_hash_table_unref(info.headers);
        g_object_unref(parser);
        if (!ok) {
            send_json_error(srv, fd, 400, merr[0] ? merr : "Failed to save MCP server");
            return;
        }
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "servers");
        json_add_mcp_servers_array(b);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        send_json(srv, fd, 200, js);
        return;
    }
    if (g_str_has_prefix(p, "/api/mcp/")) {
        const char *rest = p + strlen("/api/mcp/");
        const char *slash = strchr(rest, '/');
        if (g_str_equal(m, "POST") && slash && g_str_equal(slash, "/test")) {
            g_autofree char *sname = srv_url_decode(rest, (size_t)(slash - rest));
            g_mutex_lock(&srv->lock);
            g_autofree char *root_dup = g_strdup(srv->session->path ? srv->session->path : ".");
            g_mutex_unlock(&srv->lock);
            bool ok = false;
            g_autofree char *js = mcp_test_server_json(sname, root_dup, &ok);
            send_json(srv, fd, 200, js ? js : "{\"ok\":false}");
            return;
        }
        if (g_str_equal(m, "PATCH") && !slash) {
            JsonParser *parser = NULL;
            JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
            if (!obj) {
                send_json_error(srv, fd, 400, "Invalid JSON");
                return;
            }
            g_autofree char *sname = srv_url_decode_path(rest, strlen(rest));
            if (!sname) {
                g_object_unref(parser);
                send_json_error(srv, fd, 400, "Invalid MCP server name");
                return;
            }
            bool en = jbool(obj, "enabled", true);
            char merr[256] = {0};
            g_mutex_lock(&srv->lock);
            if (srv->busy) {
                g_mutex_unlock(&srv->lock);
                g_object_unref(parser);
                send_json_error(srv, fd, 409, "Cannot modify MCP servers while a turn is running");
                return;
            }
            bool ok = mcp_set_enabled(sname, en, merr, sizeof merr);
            if (ok) {
                agent_refresh_system_prompt(srv->agent);
            }
            g_mutex_unlock(&srv->lock);
            g_object_unref(parser);
            if (!ok) {
                send_json_error(srv, fd, 404, merr[0] ? merr : "MCP server not found");
                return;
            }
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, TRUE);
            json_builder_set_member_name(b, "servers");
            json_add_mcp_servers_array(b);
            json_builder_end_object(b);
            g_autofree char *js = json_build_to_string(b);
            send_json(srv, fd, 200, js);
            return;
        }
        if (g_str_equal(m, "DELETE") && !slash) {
            g_autofree char *sname = srv_url_decode_path(rest, strlen(rest));
            if (!sname) {
                send_json_error(srv, fd, 400, "Invalid MCP server name");
                return;
            }
            char merr[256] = {0};
            g_mutex_lock(&srv->lock);
            if (srv->busy) {
                g_mutex_unlock(&srv->lock);
                send_json_error(srv, fd, 409, "Cannot delete MCP servers while a turn is running");
                return;
            }
            bool ok = mcp_delete_server(sname, merr, sizeof merr);
            if (ok) {
                agent_refresh_system_prompt(srv->agent);
            }
            g_mutex_unlock(&srv->lock);
            if (!ok) {
                send_json_error(srv, fd, 404, merr[0] ? merr : "MCP server not found");
                return;
            }
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, TRUE);
            json_builder_set_member_name(b, "servers");
            json_add_mcp_servers_array(b);
            json_builder_end_object(b);
            g_autofree char *js = json_build_to_string(b);
            send_json(srv, fd, 200, js);
            return;
        }
    }

    // ---------- Config & Providers & Models ----------
    if (g_str_equal(m, "GET") && g_str_equal(p, "/api/config")) {
        handle_api_status(srv, fd);
        return;
    }
    if (g_str_equal(m, "PATCH") && g_str_equal(p, "/api/config")) {
        JsonParser *parser = NULL;
        JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
        if (!obj) {
            send_json_error(srv, fd, 400, "Invalid JSON");
            return;
        }
        g_mutex_lock(&srv->lock);
        if (srv->busy) {
            g_mutex_unlock(&srv->lock);
            g_object_unref(parser);
            send_json_error(srv, fd, 409, "Cannot modify config while a turn is running");
            return;
        }
        const char *s;
        if ((s = jstr(obj, "model"))) {
            config_set_model(srv->cfg, s);
        }
        if ((s = jstr(obj, "model_explore"))) {
            config_set_slot_model(srv->cfg, MODEL_SLOT_EXPLORE, s, NULL);
        }
        if ((s = jstr(obj, "model_work"))) {
            config_set_slot_model(srv->cfg, MODEL_SLOT_WORK, s, NULL);
        }
        if ((s = jstr(obj, "model_review"))) {
            config_set_slot_model(srv->cfg, MODEL_SLOT_REVIEW, s, NULL);
        }
        if ((s = jstr(obj, "model_title"))) {
            config_set_slot_model(srv->cfg, MODEL_SLOT_TITLE, s, NULL);
        }
        if ((s = jstr(obj, "effort"))) {
            config_set_effort(srv->cfg, s);
        }
        if (json_object_has_member(obj, "user_agent") &&
            !json_object_get_null_member(obj, "user_agent")) {
            config_set_user_agent(srv->cfg, json_object_get_string_member(obj, "user_agent"));
        }
        if (json_object_has_member(obj, "context_window") &&
            !json_object_get_null_member(obj, "context_window")) {
            JsonNode *cwn = json_object_get_member(obj, "context_window");
            int cw_val = 0;
            if (cwn && JSON_NODE_HOLDS_VALUE(cwn)) {
                GType ct = json_node_get_value_type(cwn);
                if (ct == G_TYPE_INT64) {
                    cw_val = (int)json_node_get_int(cwn);
                } else if (ct == G_TYPE_DOUBLE) {
                    cw_val = (int)json_node_get_double(cwn);
                } else if (ct == G_TYPE_STRING) {
                    const char *cs = json_node_get_string(cwn);
                    cw_val = (cs && g_ascii_strcasecmp(cs, "auto") != 0) ? atoi(cs) : 0;
                }
            }
            config_set_context_window(srv->cfg, cw_val);
        }
        if (json_object_has_member(obj, "show_reasoning")) {
            srv->cfg->show_reasoning = jbool(obj, "show_reasoning", srv->cfg->show_reasoning);
        }
        if (json_object_has_member(obj, "memo_protocol")) {
            srv->cfg->memo_protocol =
                jbool(obj, "memo_protocol", srv->cfg->memo_protocol);
            agent_sync_profile(srv->agent);
        }
        if (json_object_has_member(obj, "auto_title")) {
            srv->cfg->auto_title = jbool(obj, "auto_title", srv->cfg->auto_title);
        }
        config_save(srv->cfg, NULL);
        g_mutex_unlock(&srv->lock);
        g_object_unref(parser);
        handle_api_status(srv, fd);
        return;
    }
    if (g_str_equal(m, "GET") && g_str_equal(p, "/api/providers")) {
        g_mutex_lock(&srv->lock);
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "active");
        json_builder_add_string_value(b, srv->cfg->active_provider ? srv->cfg->active_provider : "");
        json_builder_set_member_name(b, "providers");
        json_builder_begin_array(b);
        for (guint i = 0; srv->cfg->providers && i < srv->cfg->providers->len; i++) {
            const ProviderConfig *pc = srv->cfg->providers->pdata[i];
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "id");
            json_builder_add_string_value(b, pc->id);
            json_builder_set_member_name(b, "name");
            json_builder_add_string_value(b, pc->name ? pc->name : pc->id);
            json_builder_set_member_name(b, "kind");
            json_builder_add_string_value(b, pc->kind ? pc->kind : "openai");
            json_builder_set_member_name(b, "base_url");
            json_builder_add_string_value(b, pc->base_url ? pc->base_url : "");
            json_builder_set_member_name(b, "has_key");
            json_builder_add_boolean_value(b, pc->api_key && *pc->api_key);
            json_builder_set_member_name(b, "model");
            json_builder_add_string_value(b, pc->model ? pc->model : "");
            json_builder_set_member_name(b, "user_agent");
            json_builder_add_string_value(b, pc->user_agent ? pc->user_agent : "");
            json_builder_set_member_name(b, "active");
            json_builder_add_boolean_value(
                b, srv->cfg->active_provider && g_str_equal(srv->cfg->active_provider, pc->id));
            json_builder_end_object(b);
        }
        json_builder_end_array(b);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        g_mutex_unlock(&srv->lock);
        send_json(srv, fd, 200, js);
        return;
    }
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/providers")) {
        JsonParser *parser = NULL;
        JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
        if (!obj) {
            send_json_error(srv, fd, 400, "Invalid JSON");
            return;
        }
        const char *id = jstr(obj, "id");
        const char *name = jstr(obj, "name");
        const char *kind = jstr(obj, "kind");
        const char *url = jstr(obj, "base_url");
        const char *key = jstr(obj, "api_key");
        const char *model = jstr(obj, "model");
        bool has_ua = json_object_has_member(obj, "user_agent") &&
                      !json_object_get_null_member(obj, "user_agent");
        const char *p_ua = has_ua ? json_object_get_string_member(obj, "user_agent") : NULL;
        bool is_gladius = kind && g_ascii_strcasecmp(kind, "gladius") == 0;
        if (!is_gladius && (!url || !*url)) {
            g_object_unref(parser);
            send_json_error(srv, fd, 400, "Missing 'base_url'");
            return;
        }
        g_mutex_lock(&srv->lock);
        if (srv->busy) {
            g_mutex_unlock(&srv->lock);
            g_object_unref(parser);
            send_json_error(srv, fd, 409, "Cannot modify providers while a turn is running");
            return;
        }
        ProviderConfig *existing = id ? config_find_provider(srv->cfg, id) : NULL;
        const char *use_key =
            (key && *key) ? key : (existing && existing->api_key ? existing->api_key : "");
        ProviderConfig *pc =
            is_gladius
                ? config_upsert_gladius(srv->cfg, id, name, url ? url : "", use_key,
                                        model && *model ? model : "frontier",
                                        existing ? existing->gladius_bin : "",
                                        existing ? existing->gladius_account : "",
                                        existing ? existing->gladius_auto_start : true)
                : config_upsert_provider(srv->cfg, id, name, url, use_key, model ? model : "");
        if (pc) {
            config_select_provider(srv->cfg, pc->id);
            if (!is_gladius && kind && *kind) {
                config_set_provider_kind(srv->cfg, kind);
            }
            if (has_ua) {
                config_set_provider_user_agent(srv->cfg, pc->id, p_ua);
            }
            agent_clear_gladius_session(srv->agent);
            agent_sync_profile(srv->agent);
            config_save(srv->cfg, NULL);
        }
        g_mutex_unlock(&srv->lock);
        g_object_unref(parser);
        handle_api_status(srv, fd);
        return;
    }
    if (g_str_has_prefix(p, "/api/providers/")) {
        const char *rest = p + strlen("/api/providers/");
        const char *slash = strchr(rest, '/');
        if (g_str_equal(m, "POST") && slash && g_str_equal(slash, "/select")) {
            g_autofree char *pid = srv_url_decode_path(rest, (size_t)(slash - rest));
            if (!pid) {
                send_json_error(srv, fd, 400, "Invalid provider id");
                return;
            }
            g_mutex_lock(&srv->lock);
            if (srv->busy) {
                g_mutex_unlock(&srv->lock);
                send_json_error(srv, fd, 409, "Cannot switch provider while a turn is running");
                return;
            }
            bool ok = config_select_provider(srv->cfg, pid);
            if (ok) {
                agent_clear_gladius_session(srv->agent);
                agent_sync_profile(srv->agent);
                config_save(srv->cfg, NULL);
            }
            g_mutex_unlock(&srv->lock);
            if (!ok) {
                send_json_error(srv, fd, 404, "Provider not found");
                return;
            }
            handle_api_status(srv, fd);
            return;
        }
        if (g_str_equal(m, "DELETE") && !slash) {
            g_autofree char *pid = srv_url_decode_path(rest, strlen(rest));
            if (!pid) {
                send_json_error(srv, fd, 400, "Invalid provider id");
                return;
            }
            g_mutex_lock(&srv->lock);
            if (srv->busy) {
                g_mutex_unlock(&srv->lock);
                send_json_error(srv, fd, 409, "Cannot delete provider while a turn is running");
                return;
            }
            bool ok = config_delete_provider(srv->cfg, pid);
            if (ok) {
                config_save(srv->cfg, NULL);
            }
            g_mutex_unlock(&srv->lock);
            if (!ok) {
                send_json_error(srv, fd, 404, "Provider not found");
                return;
            }
            handle_api_status(srv, fd);
            return;
        }
    }
    if ((g_str_equal(m, "GET") || g_str_equal(m, "POST")) && g_str_equal(p, "/api/models")) {
        JsonParser *req_parser = NULL;
        JsonObject *req_obj =
            (g_str_equal(m, "POST") && req->body_len > 0)
                ? parse_json_obj(req->body, req->body_len, &req_parser)
                : NULL;
        const char *ov_id = req_obj ? jstr(req_obj, "id") : NULL;
        const char *ov_kind = req_obj ? jstr(req_obj, "kind") : NULL;
        const char *ov_url = req_obj ? jstr(req_obj, "base_url") : NULL;
        const char *ov_key = req_obj ? jstr(req_obj, "api_key") : NULL;
        const char *ov_ua = req_obj ? jstr(req_obj, "user_agent") : NULL;

        g_mutex_lock(&srv->lock);
        ProviderConfig *ref_pc = (ov_id && *ov_id) ? config_find_provider(srv->cfg, ov_id) : NULL;
        ColoConfig *snap = clone_server_config_locked(srv->cfg);
        if (ov_kind && *ov_kind) {
            g_free(snap->provider_kind);
            snap->provider_kind = g_strdup(ov_kind);
        } else if (ref_pc && ref_pc->kind) {
            g_free(snap->provider_kind);
            snap->provider_kind = g_strdup(ref_pc->kind);
        }
        if (ov_url && *ov_url) {
            g_free(snap->base_url);
            snap->base_url = g_strdup(ov_url);
        } else if (ref_pc && ref_pc->base_url) {
            g_free(snap->base_url);
            snap->base_url = g_strdup(ref_pc->base_url);
        }
        if (ov_key && *ov_key) {
            g_free(snap->api_key);
            snap->api_key = g_strdup(ov_key);
        } else if (ref_pc && ref_pc->api_key) {
            g_free(snap->api_key);
            snap->api_key = g_strdup(ref_pc->api_key);
        }
        if (ref_pc && ref_pc->model) {
            g_free(snap->model);
            snap->model = g_strdup(ref_pc->model);
        }
        if (ref_pc && ref_pc->gladius_bin) {
            g_free(snap->gladius_bin);
            snap->gladius_bin = g_strdup(ref_pc->gladius_bin);
        }
        if (ref_pc && ref_pc->gladius_account) {
            g_free(snap->gladius_account);
            snap->gladius_account = g_strdup(ref_pc->gladius_account);
        }
        if (ov_ua && *ov_ua) {
            g_free(snap->user_agent);
            snap->user_agent = g_strdup(ov_ua);
        } else if (ref_pc && ref_pc->user_agent && *ref_pc->user_agent) {
            g_free(snap->user_agent);
            snap->user_agent = g_strdup(ref_pc->user_agent);
        }
        g_autoptr(GPtrArray) recents = g_ptr_array_new_with_free_func(g_free);
        GPtrArray *src_rec = (ref_pc && ref_pc->recent_models) ? ref_pc->recent_models
                                                               : srv->cfg->recent_models;
        for (guint i = 0; src_rec && i < src_rec->len; i++) {
            g_ptr_array_add(recents, g_strdup(src_rec->pdata[i]));
        }
        g_mutex_unlock(&srv->lock);
        g_clear_object(&req_parser);

        g_autoptr(GPtrArray) models = NULL;
        g_autofree char *merr = NULL;
        bool ok = llm_fetch_models(snap, &models, &merr);
        config_free(snap);

        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, ok);
        if (!ok && merr) {
            json_builder_set_member_name(b, "error");
            json_builder_add_string_value(b, merr);
        }
        json_builder_set_member_name(b, "models");
        json_builder_begin_array(b);
        for (guint i = 0; models && i < models->len; i++) {
            const LlmModelInfo *mi = models->pdata[i];
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "id");
            json_builder_add_string_value(b, mi->id ? mi->id : "");
            json_builder_set_member_name(b, "label");
            json_builder_add_string_value(b, mi->label ? mi->label : (mi->id ? mi->id : ""));
            if (mi->context_window > 0) {
                json_builder_set_member_name(b, "context_window");
                json_builder_add_int_value(b, mi->context_window);
            }
            json_builder_end_object(b);
        }
        json_builder_end_array(b);
        json_builder_set_member_name(b, "recent");
        json_builder_begin_array(b);
        for (guint i = 0; i < recents->len; i++) {
            json_builder_add_string_value(b, recents->pdata[i]);
        }
        json_builder_end_array(b);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        send_json(srv, fd, 200, js);
        return;
    }

    // ---------- External tool call resolution ----------
    if (g_str_equal(m, "POST") && g_str_has_prefix(p, "/api/tool-calls/")) {
        const char *cid = p + strlen("/api/tool-calls/");
        JsonParser *parser = NULL;
        JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
        if (!obj) {
            send_json_error(srv, fd, 400, "Invalid JSON");
            return;
        }
        bool ok = jbool(obj, "ok", true);
        const char *out = jstr(obj, "output");
        g_mutex_lock(&srv->lock);
        PendingExtCall *call = g_hash_table_lookup(srv->ext_calls, cid);
        if (!call) {
            g_mutex_unlock(&srv->lock);
            g_object_unref(parser);
            send_json_error(srv, fd, 404, "Tool call not found or already resolved");
            return;
        }
        g_mutex_lock(&call->lock);
        call->resolved = true;
        call->ok = ok;
        g_free(call->output);
        call->output = g_strdup(out ? out : "");
        g_cond_broadcast(&call->cond);
        g_mutex_unlock(&call->lock);
        g_mutex_unlock(&srv->lock);
        g_object_unref(parser);
        send_json(srv, fd, 200, "{\"ok\":true}");
        return;
    }

    // ---------- Stateless headless backend /api/run ----------
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/run")) {
        handle_api_run(srv, fd, req);
        return;
    }

    // ---------- /btw: read-only side-channel Q&A (does not touch the main turn/context) ----------
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/btw")) {
        handle_api_btw(srv, fd, req);
        return;
    }

    // ---------- Sessions ----------
    if (g_str_equal(m, "GET") && g_str_equal(p, "/api/sessions")) {
        g_mutex_lock(&srv->lock);
        g_autoptr(GPtrArray) list = session_list(srv->session);
        int active_id = srv->session->id;
        g_autoptr(JsonBuilder) b = json_builder_new();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "ok");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_set_member_name(b, "active_id");
        json_builder_add_int_value(b, active_id);
        json_builder_set_member_name(b, "sessions");
        json_builder_begin_array(b);
        for (guint i = 0; list && i < list->len; i++) {
            const SessionInfo *si = list->pdata[i];
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "id");
            json_builder_add_int_value(b, si->id);
            json_builder_set_member_name(b, "turns");
            json_builder_add_int_value(b, si->turns);
            json_builder_set_member_name(b, "title");
            json_builder_add_string_value(b, si->title ? si->title : "");
            json_builder_set_member_name(b, "active");
            json_builder_add_boolean_value(b, si->id == active_id);
            json_builder_end_object(b);
        }
        json_builder_end_array(b);
        json_builder_end_object(b);
        g_autofree char *js = json_build_to_string(b);
        g_mutex_unlock(&srv->lock);
        send_json(srv, fd, 200, js);
        return;
    }
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/sessions/reset")) {
        bool purge_all = true;
        if (req->body && req->body_len > 0) {
            JsonParser *rp = NULL;
            JsonObject *ro = parse_json_obj(req->body, req->body_len, &rp);
            if (ro) {
                purge_all = jbool(ro, "purge_files", true);
            }
            g_clear_object(&rp);
        }
        g_mutex_lock(&srv->lock);
        if (srv->busy) {
            g_mutex_unlock(&srv->lock);
            send_json_error(srv, fd, 409, "Stop the active turn before resetting sessions");
            return;
        }
        char rerr[256] = {0};
        bool ok = session_full_reset(srv->session, purge_all, rerr, sizeof rerr);
        if (ok) {
            agent_reset(srv->agent);
            agent_queue_clear(srv->agent);
            srv->pending_ask_id = 0;
            g_clear_pointer(&srv->pending_ask_question, g_free);
            g_clear_pointer(&srv->pending_ask_body, g_free);
        }
        int active_id = srv->session->id;
        g_mutex_unlock(&srv->lock);
        g_autoptr(JsonBuilder) rb = json_builder_new();
        json_builder_begin_object(rb);
        json_builder_set_member_name(rb, "ok");
        json_builder_add_boolean_value(rb, ok);
        json_builder_set_member_name(rb, "active_id");
        json_builder_add_int_value(rb, active_id);
        if (!ok) {
            json_builder_set_member_name(rb, "error");
            json_builder_add_string_value(rb, rerr[0] ? rerr : "Reset failed");
        }
        json_builder_end_object(rb);
        g_autofree char *rjs = json_build_to_string(rb);
        send_json(srv, fd, ok ? 200 : 500, rjs);
        return;
    }
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/sessions")) {
        g_mutex_lock(&srv->lock);
        if (srv->busy) {
            g_mutex_unlock(&srv->lock);
            send_json_error(srv, fd, 409, "Stop the active turn before creating a new session");
            return;
        }
        if (!session_new(srv->session)) {
            g_autofree char *err = g_strdup(srv->session->error);
            g_mutex_unlock(&srv->lock);
            send_json_error(srv, fd, 500, err);
            return;
        }
        agent_reset(srv->agent);
        agent_queue_clear(srv->agent);
        srv->pending_ask_id = 0;
        g_clear_pointer(&srv->pending_ask_question, g_free);
        g_clear_pointer(&srv->pending_ask_body, g_free);
        int nid = srv->session->id;
        g_mutex_unlock(&srv->lock);
        handle_api_session_detail(srv, fd, nid);
        return;
    }
    if (g_str_has_prefix(p, "/api/sessions/")) {
        const char *rest = p + strlen("/api/sessions/");
        char *endp = NULL;
        long sid_l = strtol(rest, &endp, 10);
        if (endp == rest || sid_l <= 0) {
            send_json_error(srv, fd, 400, "Invalid session id");
            return;
        }
        int sid = (int)sid_l;
        const char *sub = *endp ? endp : "";

        if (g_str_equal(m, "GET") && !*sub) {
            handle_api_session_detail(srv, fd, sid);
            return;
        }
        if (g_str_equal(m, "GET") && g_str_equal(sub, "/events")) {
            handle_sse(srv, fd, sid);
            return;
        }
        if (g_str_equal(m, "POST") && g_str_equal(sub, "/select")) {
            handle_api_session_detail(srv, fd, sid);
            return;
        }
        if (g_str_equal(m, "PATCH") && !*sub) {
            JsonParser *parser = NULL;
            JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
            const char *title = obj ? jstr(obj, "title") : NULL;
            if (!title) {
                g_clear_object(&parser);
                send_json_error(srv, fd, 400, "Missing 'title'");
                return;
            }
            g_mutex_lock(&srv->lock);
            bool ok = session_rename_id(srv->session, sid, title);
            g_mutex_unlock(&srv->lock);
            g_object_unref(parser);
            send_json(srv, fd, ok ? 200 : 404, ok ? "{\"ok\":true}" : "{\"ok\":false}");
            return;
        }
        if (g_str_equal(m, "DELETE") && !*sub) {
            g_mutex_lock(&srv->lock);
            bool deleting_active = (sid == srv->session->id);
            if (srv->busy && deleting_active) {
                g_mutex_unlock(&srv->lock);
                send_json_error(srv, fd, 409, "Cannot delete active running session");
                return;
            }
            bool ok = session_delete(srv->session, sid);
            if (ok && deleting_active) {
                agent_reset(srv->agent);
                agent_rebuild_from_session(srv->agent);
                agent_queue_clear(srv->agent);
                detect_pending_ask_locked(srv);
            }
            int active_id = srv->session->id;
            g_mutex_unlock(&srv->lock);
            g_autofree char *js =
                g_strdup_printf("{\"ok\":%s,\"active_id\":%d}", ok ? "true" : "false", active_id);
            send_json(srv, fd, ok ? 200 : 404, js);
            return;
        }
        if ((g_str_equal(m, "DELETE") && g_str_equal(sub, "/queue")) ||
            (g_str_equal(m, "POST") && g_str_equal(sub, "/queue/pop"))) {
            g_mutex_lock(&srv->lock);
            if (sid != srv->session->id) {
                g_mutex_unlock(&srv->lock);
                send_json_error(srv, fd, 409, "Session is not active");
                return;
            }
            g_autofree char *popped = agent_queue_pop_all(srv->agent);
            guint qlen = agent_queue_len(srv->agent);
            broadcast_queue_locked(srv);
            g_mutex_unlock(&srv->lock);
            g_autoptr(JsonBuilder) qb = json_builder_new();
            json_builder_begin_object(qb);
            json_builder_set_member_name(qb, "ok");
            json_builder_add_boolean_value(qb, TRUE);
            json_builder_set_member_name(qb, "removed");
            json_builder_add_boolean_value(qb, popped != NULL);
            json_builder_set_member_name(qb, "text");
            json_builder_add_string_value(qb, popped ? popped : "");
            json_builder_set_member_name(qb, "queue_len");
            json_builder_add_int_value(qb, (gint64)qlen);
            json_builder_end_object(qb);
            g_autofree char *js = json_build_to_string(qb);
            send_json(srv, fd, 200, js);
            return;
        }
        if (g_str_equal(m, "POST") && g_str_equal(sub, "/message")) {
            JsonParser *parser = NULL;
            JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
            const char *text = obj ? jstr(obj, "text") : NULL;
            if (!text && obj) {
                text = jstr(obj, "prompt");
            }
            if (!text || !*text) {
                g_clear_object(&parser);
                send_json_error(srv, fd, 400, "Missing 'text' or 'prompt'");
                return;
            }
            // The UI sends the raw display text (with @file tags) plus the normalized model
            // text; older clients only send one string, used for both.
            const char *model_text = obj ? jstr(obj, "model_text") : NULL;
            if (!model_text || !*model_text) {
                model_text = text;
            }
            bool wait_sync = query_has_true(req->query, "wait") || jbool(obj, "wait", false);

            g_mutex_lock(&srv->lock);
            if (!config_is_connected(srv->cfg)) {
                g_mutex_unlock(&srv->lock);
                g_object_unref(parser);
                send_json_error(srv, fd, 400, "No LLM provider/model configured yet");
                return;
            }
            if (sid != srv->session->id) {
                if (srv->busy) {
                    g_mutex_unlock(&srv->lock);
                    g_object_unref(parser);
                    send_json_error(srv, fd, 409, "Another session turn is currently running");
                    return;
                }
                if (!session_resume(srv->session, sid)) {
                    g_mutex_unlock(&srv->lock);
                    g_object_unref(parser);
                    send_json_error(srv, fd, 404, "Session not found");
                    return;
                }
                agent_reset(srv->agent);
                agent_rebuild_from_session(srv->agent);
            }
            if (srv->busy) {
                // Multi-message mid-turn steering queue (messages are grouped into one §user block).
                agent_queue_push_ex(srv->agent, text, model_text);
                guint qlen = agent_queue_len(srv->agent);
                g_autofree char *qtxt = agent_queue_peek_grouped(srv->agent);
                broadcast_queue_locked(srv);
                g_mutex_unlock(&srv->lock);
                g_object_unref(parser);
                g_autoptr(JsonBuilder) qb = json_builder_new();
                json_builder_begin_object(qb);
                json_builder_set_member_name(qb, "ok");
                json_builder_add_boolean_value(qb, TRUE);
                json_builder_set_member_name(qb, "queued");
                json_builder_add_boolean_value(qb, TRUE);
                json_builder_set_member_name(qb, "queue_len");
                json_builder_add_int_value(qb, (gint64)qlen);
                json_builder_set_member_name(qb, "queued_text");
                json_builder_add_string_value(qb, qtxt ? qtxt : "");
                json_builder_end_object(qb);
                g_autofree char *js = json_build_to_string(qb);
                send_json(srv, fd, 202, js);
                return;
            }

            while (srv->turn_thread) {
                GThread *old = g_steal_pointer(&srv->turn_thread);
                g_mutex_unlock(&srv->lock);
                g_thread_join(old);
                g_mutex_lock(&srv->lock);
            }
            if (sid != srv->session->id) {
                g_mutex_unlock(&srv->lock);
                g_object_unref(parser);
                send_json_error(srv, fd, 409, "Session changed while preparing request");
                return;
            }
            if (srv->busy) {
                agent_queue_push_ex(srv->agent, text, model_text);
                guint qlen = agent_queue_len(srv->agent);
                g_autofree char *qtxt = agent_queue_peek_grouped(srv->agent);
                broadcast_queue_locked(srv);
                g_mutex_unlock(&srv->lock);
                g_object_unref(parser);
                g_autoptr(JsonBuilder) qb = json_builder_new();
                json_builder_begin_object(qb);
                json_builder_set_member_name(qb, "ok");
                json_builder_add_boolean_value(qb, TRUE);
                json_builder_set_member_name(qb, "queued");
                json_builder_add_boolean_value(qb, TRUE);
                json_builder_set_member_name(qb, "queue_len");
                json_builder_add_int_value(qb, (gint64)qlen);
                json_builder_set_member_name(qb, "queued_text");
                json_builder_add_string_value(qb, qtxt ? qtxt : "");
                json_builder_end_object(qb);
                g_autofree char *js = json_build_to_string(qb);
                send_json(srv, fd, 202, js);
                return;
            }
            session_note_ex(srv->session, text, model_text);
            srv->busy = true;
            srv->step_seq++;
            g_clear_pointer(&srv->last_turn_error, g_free);
            srv->pending_ask_id = 0;
            g_clear_pointer(&srv->pending_ask_question, g_free);
            g_clear_pointer(&srv->pending_ask_body, g_free);
            TurnJob *job = g_new0(TurnJob, 1);
            job->srv = srv;
            job->prompt = g_strdup(model_text);
            job->user_turn = srv->session->last_turn;
            srv->turn_thread = g_thread_new("colo-srv-turn", run_turn_thread, job);

            if (wait_sync) {
                while (srv->busy && !g_atomic_int_get(&srv->stop_flag)) {
                    g_cond_wait(&srv->busy_cond, &srv->lock);
                }
                if (srv->busy) {
                    g_mutex_unlock(&srv->lock);
                    g_object_unref(parser);
                    send_json_error(srv, fd, 503, "Server shutting down");
                    return;
                }
                g_autofree char *say = session_latest(srv->session, "say");
                g_autoptr(JsonBuilder) b = json_builder_new();
                json_builder_begin_object(b);
                json_builder_set_member_name(b, "ok");
                json_builder_add_boolean_value(b, TRUE);
                json_builder_set_member_name(b, "say");
                json_builder_add_string_value(b, say ? say : "");
                json_builder_set_member_name(b, "stats");
                json_add_stats_obj(b, &srv->agent->stats);
                json_builder_end_object(b);
                g_autofree char *js = json_build_to_string(b);
                g_mutex_unlock(&srv->lock);
                g_object_unref(parser);
                send_json(srv, fd, 200, js);
                return;
            }
            g_mutex_unlock(&srv->lock);
            g_object_unref(parser);
            send_json(srv, fd, 202, "{\"ok\":true,\"started\":true}");
            return;
        }
        if (g_str_equal(m, "POST") && g_str_equal(sub, "/ask")) {
            JsonParser *parser = NULL;
            JsonObject *obj = parse_json_obj(req->body, req->body_len, &parser);
            const char *answer = obj ? jstr(obj, "answer") : NULL;
            if (!answer || !*answer) {
                g_clear_object(&parser);
                send_json_error(srv, fd, 400, "Missing 'answer'");
                return;
            }
            g_mutex_lock(&srv->lock);
            if (sid != srv->session->id) {
                g_mutex_unlock(&srv->lock);
                g_object_unref(parser);
                send_json_error(srv, fd, 409, "Session is not active");
                return;
            }
            if (srv->busy || srv->pending_ask_id <= 0) {
                g_mutex_unlock(&srv->lock);
                g_object_unref(parser);
                send_json_error(srv, fd, 409, "No pending &ask question to answer");
                return;
            }
            while (srv->turn_thread) {
                GThread *old = g_steal_pointer(&srv->turn_thread);
                g_mutex_unlock(&srv->lock);
                g_thread_join(old);
                g_mutex_lock(&srv->lock);
            }
            if (sid != srv->session->id) {
                g_mutex_unlock(&srv->lock);
                g_object_unref(parser);
                send_json_error(srv, fd, 409, "Session changed while preparing request");
                return;
            }
            if (srv->busy || srv->pending_ask_id <= 0) {
                g_mutex_unlock(&srv->lock);
                g_object_unref(parser);
                send_json_error(srv, fd, 409, "No pending &ask question to answer");
                return;
            }
            session_answer(srv->session, srv->pending_ask_id, answer);
            TurnJob *job = g_new0(TurnJob, 1);
            job->srv = srv;
            job->is_ask_resume = true;
            job->ask_title = g_strdup(srv->pending_ask_question ? srv->pending_ask_question : "");
            job->prompt = g_strdup(answer);
            srv->busy = true;
            srv->step_seq++;
            g_clear_pointer(&srv->last_turn_error, g_free);
            srv->pending_ask_id = 0;
            g_clear_pointer(&srv->pending_ask_question, g_free);
            g_clear_pointer(&srv->pending_ask_body, g_free);
            srv->turn_thread = g_thread_new("colo-srv-ask", run_turn_thread, job);
            g_mutex_unlock(&srv->lock);
            g_object_unref(parser);
            send_json(srv, fd, 202, "{\"ok\":true,\"resumed\":true}");
            return;
        }
        if (g_str_equal(m, "POST") && g_str_equal(sub, "/cancel")) {
            g_mutex_lock(&srv->lock);
            agent_cancel(srv->agent);
            g_mutex_unlock(&srv->lock);
            send_json(srv, fd, 200, "{\"ok\":true}");
            return;
        }
        if (g_str_equal(m, "POST") && g_str_equal(sub, "/compact")) {
            g_autofree char *compact_mode = g_strdup("manual");
            if (req->body && req->body_len > 0) {
                JsonParser *cp = NULL;
                JsonObject *co = parse_json_obj(req->body, req->body_len, &cp);
                const char *cm = co ? jstr(co, "mode") : NULL;
                if (cm && (g_ascii_strcasecmp(cm, "fast") == 0 ||
                           g_ascii_strcasecmp(cm, "mechanical") == 0 ||
                           g_ascii_strcasecmp(cm, "programmatic") == 0 ||
                           g_ascii_strcasecmp(cm, "new") == 0)) {
                    g_free(compact_mode);
                    compact_mode = g_strdup(g_ascii_strcasecmp(cm, "new") == 0 ? "separate"
                                                                            : "mechanical");
                }
                g_clear_object(&cp);
            }
            g_mutex_lock(&srv->lock);
            if (srv->busy) {
                g_mutex_unlock(&srv->lock);
                send_json_error(srv, fd, 409, "Cannot compact while a turn is running");
                return;
            }
            if (sid != srv->session->id) {
                if (!session_resume(srv->session, sid)) {
                    g_mutex_unlock(&srv->lock);
                    send_json_error(srv, fd, 404, "Session not found");
                    return;
                }
                agent_reset(srv->agent);
                agent_rebuild_from_session(srv->agent);
            }
            while (srv->turn_thread) {
                GThread *old = g_steal_pointer(&srv->turn_thread);
                g_mutex_unlock(&srv->lock);
                g_thread_join(old);
                g_mutex_lock(&srv->lock);
            }
            if (srv->busy || sid != srv->session->id) {
                g_mutex_unlock(&srv->lock);
                send_json_error(srv, fd, 409, "Cannot compact while session state is changing");
                return;
            }
            srv->busy = true;
            g_free(srv->live_status);
            srv->live_status = g_strdup("Compacting context…");
            g_mutex_unlock(&srv->lock);

            AgentCallbacks cb = {
                .on_status = cb_on_status,
                .on_step_done = cb_on_step_done,
                .userdata = srv,
            };
            g_autofree char *summary = NULL;
            bool ok = agent_compact(srv->agent, compact_mode, &cb, &summary);
            if (srv->agent->gladius_config_dirty) {
                srv->agent->gladius_config_dirty = false;
                config_save(srv->cfg, NULL);
            }

            g_mutex_lock(&srv->lock);
            srv->busy = false;
            g_clear_pointer(&srv->live_status, g_free);
            g_cond_broadcast(&srv->busy_cond);
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, ok);
            json_builder_set_member_name(b, "summary");
            json_builder_add_string_value(b, summary ? summary : "");
            if (!ok) {
                json_builder_set_member_name(b, "error");
                json_builder_add_string_value(
                    b, (summary && *summary) ? summary : "Compaction failed");
            }
            json_builder_set_member_name(b, "stats");
            json_add_stats_obj(b, &srv->agent->stats);
            json_builder_end_object(b);
            g_autofree char *js = json_build_to_string(b);
            g_mutex_unlock(&srv->lock);
            int status = ok ? 200
                            : (summary && (strstr(summary, "Nothing to compact") ||
                                           strstr(summary, "cancelled"))
                                   ? 400
                                   : 500);
            send_json(srv, fd, status, js);
            return;
        }
        if (g_str_equal(m, "POST") && g_str_equal(sub, "/undo")) {
            int req_turn = 0;
            bool req_force = false;
            if (req->body && req->body_len > 0) {
                JsonParser *up = NULL;
                JsonObject *uo = parse_json_obj(req->body, req->body_len, &up);
                if (uo) {
                    req_turn = (int)jint(uo, "turn", 0);
                    req_force = jbool(uo, "force", false);
                }
                g_clear_object(&up);
            }
            g_mutex_lock(&srv->lock);
            if (sid != srv->session->id) {
                g_mutex_unlock(&srv->lock);
                send_json_error(srv, fd, 409, "Session is not active");
                return;
            }
            if (srv->busy) {
                g_mutex_unlock(&srv->lock);
                send_json_error(srv, fd, 409, "Cannot undo while a turn is running");
                return;
            }
            g_autofree char *gmsg = NULL;
            if (!agent_undo_gladius_prepare(srv->agent, req_force, req_turn, &gmsg)) {
                g_mutex_unlock(&srv->lock);
                send_json_error(srv, fd, 409, gmsg ? gmsg : "Cannot undo right now");
                return;
            }
            g_autofree char *prompt_restored = NULL;
            g_autoptr(GPtrArray) entries = NULL;
            int turns_removed = 0;
            int redo_batch = 0;
            bool ok = session_undo_from_turn_ex(srv->session, req_turn, &prompt_restored, &entries,
                                                &turns_removed, &redo_batch);
            int files_changed = 0;
            if (ok && entries && entries->len > 0) {
                session_redo_prepare_files(srv->session, redo_batch, entries);
                undo_restore_entries_ex(srv->session->path, entries, true, &files_changed);
            }
            if (ok) {
                agent_rebuild_from_session(srv->agent);
                detect_pending_ask_locked(srv);
            }
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, ok);
            json_builder_set_member_name(b, "turns_removed");
            json_builder_add_int_value(b, turns_removed);
            json_builder_set_member_name(b, "files_restored");
            json_builder_add_int_value(b, files_changed);
            json_builder_set_member_name(b, "prompt");
            json_builder_add_string_value(b, prompt_restored ? prompt_restored : "");
            json_builder_set_member_name(b, "notice");
            json_builder_add_string_value(b, gmsg ? gmsg : "");
            json_builder_set_member_name(b, "redo_available");
            json_builder_add_boolean_value(b, ok && session_redo_available(srv->session));
            json_builder_end_object(b);
            g_autofree char *js = json_build_to_string(b);
            g_mutex_unlock(&srv->lock);
            send_json(srv, fd, ok ? 200 : 400, js);
            return;
        }
        if (g_str_equal(m, "POST") && g_str_equal(sub, "/redo")) {
            g_mutex_lock(&srv->lock);
            if (sid != srv->session->id) {
                g_mutex_unlock(&srv->lock);
                send_json_error(srv, fd, 409, "Session is not active");
                return;
            }
            if (srv->busy) {
                g_mutex_unlock(&srv->lock);
                send_json_error(srv, fd, 409, "Cannot redo while a turn is running");
                return;
            }
            g_autoptr(GPtrArray) files = NULL;
            int turns_restored = 0;
            int redo_batch = 0;
            bool ok = session_redo(srv->session, &files, &turns_restored, &redo_batch);
            int files_restored = 0;
            if (ok) {
                if (files && files->len > 0) {
                    undo_restore_entries_ex(srv->session->path, files, false, &files_restored);
                }
                if (redo_batch > 0) {
                    undo_redo_cleanup_batch(srv->session->path, redo_batch);
                }
                agent_rebuild_from_session(srv->agent);
                agent_after_redo(srv->agent);
                detect_pending_ask_locked(srv);
            }
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, ok);
            json_builder_set_member_name(b, "turns_restored");
            json_builder_add_int_value(b, turns_restored);
            json_builder_set_member_name(b, "files_restored");
            json_builder_add_int_value(b, files_restored);
            if (!ok) {
                json_builder_set_member_name(b, "error");
                json_builder_add_string_value(b, srv->session->error);
            }
            json_builder_set_member_name(b, "redo_available");
            json_builder_add_boolean_value(b, ok && session_redo_available(srv->session));
            json_builder_end_object(b);
            g_autofree char *js = json_build_to_string(b);
            g_mutex_unlock(&srv->lock);
            send_json(srv, fd, ok ? 200 : 400, js);
            return;
        }
        if (g_str_equal(m, "GET") && g_str_equal(sub, "/export")) {
            g_mutex_lock(&srv->lock);
            if (sid != srv->session->id) {
                g_mutex_unlock(&srv->lock);
                send_json_error(srv, fd, 409, "Session is not active");
                return;
            }
            g_autofree char *md = session_export_markdown(srv->session);
            g_mutex_unlock(&srv->lock);
            send_response(srv, fd, 200, "text/markdown; charset=utf-8", md ? md : "",
                          md ? strlen(md) : 0);
            return;
        }
        if (g_str_equal(m, "GET") && g_str_equal(sub, "/activity")) {
            g_mutex_lock(&srv->lock);
            if (sid != srv->session->id) {
                if (srv->busy) {
                    g_mutex_unlock(&srv->lock);
                    send_json_error(srv, fd, 409, "Busy on another session");
                    return;
                }
                if (!session_resume(srv->session, sid)) {
                    g_mutex_unlock(&srv->lock);
                    send_json_error(srv, fd, 404, "Session not found");
                    return;
                }
                agent_reset(srv->agent);
                agent_rebuild_from_session(srv->agent);
                detect_pending_ask_locked(srv);
            }
            const char *q = req->query ? req->query : "";
            const char *tp = strstr(q, "turns=");
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, TRUE);
            json_builder_set_member_name(b, "turns");
            json_builder_begin_array(b);
            if (tp) {
                tp += 6;
                const char *amp = strchr(tp, '&');
                g_autofree char *list = amp ? g_strndup(tp, (size_t)(amp - tp)) : g_strdup(tp);
                g_auto(GStrv) parts = g_strsplit(list, ",", 64);
                for (int pi = 0; parts && parts[pi]; pi++) {
                    long t_l = strtol(parts[pi], NULL, 10);
                    if (t_l <= 0) {
                        continue;
                    }
                    g_autoptr(GPtrArray) det = session_activity(srv->session, (int)t_l);
                    json_builder_begin_object(b);
                    json_builder_set_member_name(b, "turn");
                    json_builder_add_int_value(b, t_l);
                    json_builder_set_member_name(b, "events");
                    json_builder_begin_array(b);
                    for (guint j = 0; det && j < det->len; j++) {
                        const Event *ev = det->pdata[j];
                        json_builder_begin_object(b);
                        json_builder_set_member_name(b, "id");
                        json_builder_add_int_value(b, ev->id);
                        json_builder_set_member_name(b, "kind");
                        json_builder_add_string_value(b, ev->kind ? ev->kind : "");
                        json_builder_set_member_name(b, "body");
                        json_builder_add_string_value(b, ev->body ? ev->body : "");
                        json_builder_end_object(b);
                    }
                    json_builder_end_array(b);
                    json_builder_end_object(b);
                }
            }
            json_builder_end_array(b);
            json_builder_end_object(b);
            g_autofree char *js = json_build_to_string(b);
            g_mutex_unlock(&srv->lock);
            send_json(srv, fd, 200, js);
            return;
        }
        if (g_str_equal(m, "GET") && g_str_equal(sub, "/diff")) {
            g_mutex_lock(&srv->lock);
            if (server_no_workspace_locked(srv)) {
                g_mutex_unlock(&srv->lock);
                send_json_error(srv, fd, 403,
                                "Workspace filesystem endpoints are disabled (--no-workspace)");
                return;
            }
            g_autofree char *ws_path = g_strdup(srv->session->path ? srv->session->path : ".");
            g_mutex_unlock(&srv->lock);
            char *st_argv[] = {"git", "status", "--short", NULL};
            char *df_argv[] = {"git", "diff", NULL};
            g_autofree char *gst = run_git_cmd(ws_path, st_argv);
            g_autofree char *gdf = run_git_cmd(ws_path, df_argv);
            g_autoptr(JsonBuilder) b = json_builder_new();
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "ok");
            json_builder_add_boolean_value(b, TRUE);
            json_builder_set_member_name(b, "status");
            json_builder_add_string_value(b, gst ? gst : "");
            json_builder_set_member_name(b, "diff");
            json_builder_add_string_value(b, gdf ? gdf : "");
            json_builder_end_object(b);
            g_autofree char *js = json_build_to_string(b);
            send_json(srv, fd, 200, js);
            return;
        }
    }

    if (g_str_equal(m, "GET") && g_str_equal(p, "/api/update")) {
        g_mutex_lock(&srv->lock);
        g_autofree char *js = build_update_json_locked(srv);
        g_mutex_unlock(&srv->lock);
        send_json(srv, fd, 200, js);
        return;
    }
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/update/dismiss")) {
        g_mutex_lock(&srv->lock);
        srv->update.dismissed = true;
        g_mutex_unlock(&srv->lock);
        send_json(srv, fd, 200, "{\"ok\":true}");
        return;
    }
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/update/check")) {
        g_mutex_lock(&srv->lock);
        if (srv->update_busy) {
            g_mutex_unlock(&srv->lock);
            send_json(srv, fd, 202, "{\"ok\":true,\"checking\":true}");
            return;
        }
        while (srv->update_thread) {
            GThread *old = g_steal_pointer(&srv->update_thread);
            g_mutex_unlock(&srv->lock);
            g_thread_join(old);
            g_mutex_lock(&srv->lock);
        }
        if (srv->update_busy) {
            g_mutex_unlock(&srv->lock);
            send_json(srv, fd, 202, "{\"ok\":true,\"checking\":true}");
            return;
        }
        srv->update_busy = true;
        srv->update.state = UPDATE_CHECKING;
        srv->update.dismissed = false;
        g_free(srv->update.message);
        srv->update.message = g_strdup("Checking for updates…");
        broadcast_update_locked(srv);
        srv->update_thread = g_thread_new("colo-upd-chk", srv_update_check_thread, srv);
        g_mutex_unlock(&srv->lock);
        send_json(srv, fd, 202, "{\"ok\":true,\"checking\":true}");
        return;
    }
    if (g_str_equal(m, "POST") && g_str_equal(p, "/api/update/apply")) {
        g_mutex_lock(&srv->lock);
        if (srv->update_busy) {
            g_mutex_unlock(&srv->lock);
            send_json_error(srv, fd, 409, "Update already in progress");
            return;
        }
        if (srv->busy) {
            g_mutex_unlock(&srv->lock);
            send_json_error(srv, fd, 409, "Stop the active agent turn before updating");
            return;
        }
        if (srv->update.state != UPDATE_AVAILABLE || !srv->update.asset_url ||
            !*srv->update.asset_url) {
            g_mutex_unlock(&srv->lock);
            send_json_error(srv, fd, 400, "No downloadable update available");
            return;
        }
        while (srv->update_thread) {
            GThread *old = g_steal_pointer(&srv->update_thread);
            g_mutex_unlock(&srv->lock);
            g_thread_join(old);
            g_mutex_lock(&srv->lock);
        }
        if (srv->update_busy) {
            g_mutex_unlock(&srv->lock);
            send_json_error(srv, fd, 409, "Update already in progress");
            return;
        }
        if (srv->busy) {
            g_mutex_unlock(&srv->lock);
            send_json_error(srv, fd, 409, "Stop the active agent turn before updating");
            return;
        }
        if (srv->update.state != UPDATE_AVAILABLE || !srv->update.asset_url ||
            !*srv->update.asset_url) {
            g_mutex_unlock(&srv->lock);
            send_json_error(srv, fd, 400, "No downloadable update available");
            return;
        }
        srv->update_busy = true;
        srv->update.state = UPDATE_DOWNLOADING;
        srv->update.progress_pct = 0;
        g_free(srv->update.message);
        srv->update.message = g_strdup("Starting download…");
        broadcast_update_locked(srv);
        srv->update_thread = g_thread_new("colo-upd-apply", srv_update_apply_thread, srv);
        g_mutex_unlock(&srv->lock);
        send_json(srv, fd, 202, "{\"ok\":true,\"started\":true}");
        return;
    }

    send_json_error(srv, fd, 404, "API endpoint not found");
}

static gpointer conn_thread(gpointer data) {
    ConnTask *task = data;
    HttpReq req = {0};
    if (http_read_request(task->fd, &req, &task->srv->stop_flag)) {
        if (g_str_has_prefix(req.path, "/api/")) {
            handle_api(task->srv, task->fd, &req);
        } else {
            handle_static(task->srv, task->fd, &req);
        }
    }
    http_req_free(&req);
    srv_sock_shutdown(task->fd);
    srv_sock_close(task->fd);
    g_free(task);
    return NULL;
}

// ---------- Lifecycle ----------

#ifndef COLOSSEUM_SERVER_ONLY
void colo_open_browser(const char *url) {
    if (!url || !*url) {
        return;
    }
#ifdef _WIN32
    ShellExecuteA(NULL, "open", url, NULL, NULL, SW_SHOWNORMAL);
#elif defined(__APPLE__)
    char *argv[] = {"open", (char *)url, NULL};
    g_spawn_async(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL);
#else
    char *argv[] = {"xdg-open", (char *)url, NULL};
    g_spawn_async(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL);
#endif
}

static size_t probe_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    GString *buf = userdata;
    size_t n = size * nmemb;
    if (buf->len + n > 256 * 1024) {
        return 0;
    }
    g_string_append_len(buf, ptr, (gssize)n);
    return n;
}

bool colo_server_probe_http(const char *host, int port, char **version_out, char **url_out) {
    if (version_out) {
        *version_out = NULL;
    }
    if (url_out) {
        *url_out = NULL;
    }
    if (!host || !*host || port <= 0 || port > 65535) {
        return false;
    }
    const char *probe_host = g_str_equal(host, "0.0.0.0") || g_str_equal(host, "*")
                                 ? "127.0.0.1"
                                 : (g_str_equal(host, "::") ? "::1" : host);
    g_autofree char *url =
        strchr(probe_host, ':')
            ? g_strdup_printf("http://[%s]:%d/api/health", probe_host, port)
            : g_strdup_printf("http://%s:%d/api/health", probe_host, port);
    static gsize curl_ready = 0;
    if (g_once_init_enter(&curl_ready)) {
        curl_global_init(CURL_GLOBAL_DEFAULT);
        g_once_init_leave(&curl_ready, 1);
    }
    CURL *curl = curl_easy_init();
    if (!curl) {
        return false;
    }
    GString *body = g_string_new(NULL);
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 600L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 1500L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, probe_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, body);
    CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);
    bool ok = (rc == CURLE_OK && status == 200);
    g_autofree char *version = NULL;
    if (ok) {
        g_autoptr(JsonParser) parser = json_parser_new();
        if (json_parser_load_from_data(parser, body->str, (gssize)body->len, NULL)) {
            JsonNode *root = json_parser_get_root(parser);
            if (root && JSON_NODE_HOLDS_OBJECT(root)) {
                JsonObject *o = json_node_get_object(root);
                if (json_object_has_member(o, "version") &&
                    JSON_NODE_HOLDS_VALUE(json_object_get_member(o, "version"))) {
                    const char *v = json_object_get_string_member(o, "version");
                    if (v && *v) {
                        version = g_strdup(v);
                    }
                }
            }
        }
        ok = version != NULL;
    }
    g_string_free(body, true);
    if (ok) {
        if (version_out) {
            *version_out = g_steal_pointer(&version);
        }
        if (url_out) {
            *url_out = g_strdup_printf("%s", url);
            char *health = strstr(*url_out, "/api/health");
            if (health) {
                *health = '\0';
            }
        }
    }
    return ok;
}
#endif

ColoServer *colo_server_new(Session *session, ColoConfig *cfg, ProtocolProfile *prof,
                            const ColoServerConfig *opts, char *err, size_t err_size) {
    ensure_sockets_init();
    const char *host = (opts && opts->host && *opts->host) ? opts->host : "127.0.0.1";
    int port = opts ? opts->port : 4096;

    bool is_ipv6 = (strchr(host, ':') != NULL);
    srv_sock_t lfd = socket(is_ipv6 ? AF_INET6 : AF_INET, SOCK_STREAM, 0);
    if (lfd == SRV_INVALID_SOCK) {
        if (err && err_size) {
            snprintf(err, err_size, "socket() failed");
        }
        return NULL;
    }
    int yes = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof yes);
#ifndef _WIN32
    fcntl(lfd, F_SETFD, FD_CLOEXEC);
#endif

    int bound_port = port;
    if (is_ipv6) {
        int v6only = g_str_equal(host, "::") ? 0 : 1;
        setsockopt(lfd, IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&v6only, sizeof v6only);
        struct sockaddr_in6 addr6;
        memset(&addr6, 0, sizeof addr6);
        addr6.sin6_family = AF_INET6;
        addr6.sin6_port = htons((uint16_t)port);
        if (g_str_equal(host, "::")) {
            addr6.sin6_addr = in6addr_any;
        } else if (inet_pton(AF_INET6, host, &addr6.sin6_addr) != 1) {
            srv_sock_close(lfd);
            if (err && err_size) {
                snprintf(err, err_size, "Invalid IPv6 bind host: %s", host);
            }
            return NULL;
        }
        if (bind(lfd, (struct sockaddr *)&addr6, sizeof addr6) != 0) {
            srv_sock_close(lfd);
            if (err && err_size) {
                snprintf(err, err_size, "Failed to bind [%s]:%d (port may already be in use)",
                         host, port);
            }
            return NULL;
        }
        if (listen(lfd, 32) != 0) {
            srv_sock_close(lfd);
            if (err && err_size) {
                snprintf(err, err_size, "listen() failed");
            }
            return NULL;
        }
        socklen_t alen = sizeof addr6;
        if (getsockname(lfd, (struct sockaddr *)&addr6, &alen) == 0) {
            bound_port = (int)ntohs(addr6.sin6_port);
        }
    } else {
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof addr);
        addr.sin_family = AF_INET;
        addr.sin_port = htons((uint16_t)port);
        if (g_str_equal(host, "0.0.0.0") || g_str_equal(host, "*")) {
            addr.sin_addr.s_addr = htonl(INADDR_ANY);
        } else if (g_str_equal(host, "localhost")) {
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        } else if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
            srv_sock_close(lfd);
            if (err && err_size) {
                snprintf(err, err_size, "Invalid bind host: %s", host);
            }
            return NULL;
        }
        if (bind(lfd, (struct sockaddr *)&addr, sizeof addr) != 0) {
            srv_sock_close(lfd);
            if (err && err_size) {
                snprintf(err, err_size, "Failed to bind %s:%d (port may already be in use)", host,
                         port);
            }
            return NULL;
        }
        if (listen(lfd, 32) != 0) {
            srv_sock_close(lfd);
            if (err && err_size) {
                snprintf(err, err_size, "listen() failed");
            }
            return NULL;
        }
        socklen_t alen = sizeof addr;
        if (getsockname(lfd, (struct sockaddr *)&addr, &alen) == 0) {
            bound_port = (int)ntohs(addr.sin_port);
        }
    }

    ColoServer *srv = g_new0(ColoServer, 1);
    srv->session = session;
    srv->session->interactive = true;
    srv->cfg = cfg;
    srv->prof = prof;
    // Give agent a clone of prof? Wait: agent_free frees its profile; keep shared ownership safe
    // by having server own srv->prof via srv->agent->profile!
    srv->agent = agent_new(session, cfg, profile_clone(prof));
    srv->agent->shared_state_lock = &srv->lock;
    srv->prof = srv->agent->profile;
    srv->ext_hook_ctx.srv = srv;
    srv->ext_hook_ctx.agent = srv->agent;
    srv->ext_hook_ctx.session_key = NULL;
    agent_set_external_tool_hook(srv->agent, srv_external_tool_hook, &srv->ext_hook_ctx);

    srv->host = g_strdup(host);
    srv->port = bound_port;
#ifdef COLOSSEUM_SERVER_ONLY
    srv->api_only = true;
#else
    srv->api_only = opts ? opts->api_only : false;
    srv->open_browser = opts ? opts->open_browser : false;
#endif
    srv->auth_token = g_strdup(opts && opts->auth_token ? opts->auth_token : "");
    srv->cors_origin = (opts && opts->cors_origin && *opts->cors_origin)
                           ? g_strdup(opts->cors_origin)
                           : NULL;
#ifndef COLOSSEUM_SERVER_ONLY
    srv->web_dir = g_strdup(opts && opts->web_dir ? opts->web_dir : "");
    const char *env_no_mods = g_getenv("COLOSSEUM_NO_WEB_MODS");
    srv->no_web_mods = (opts && opts->no_web_mods) ||
                       (env_no_mods && (*env_no_mods == '1' ||
                                        g_ascii_strcasecmp(env_no_mods, "true") == 0));
#endif
    srv->wake_interval_sec = opts ? opts->wake_interval_sec : 0;
    srv->wake_prompt = g_strdup(opts && opts->wake_prompt ? opts->wake_prompt : "");
    srv->enable_scheduler = opts ? opts->enable_scheduler : false;
    srv->no_workspace = (opts && opts->no_workspace) || (srv->prof && srv->prof->no_workspace);
    if (srv->no_workspace && srv->prof) {
        srv->prof->no_workspace = true;
    }
    srv->max_concurrent_sessions =
        (opts && opts->max_concurrent_sessions > 0)
            ? CLAMP(opts->max_concurrent_sessions, 1, 1024)
            : 64;
    g_mutex_init(&srv->pool_lock);
    srv->session_pool = g_hash_table_new(g_str_hash, g_str_equal);
    srv->listen_fd = lfd;
    srv->http_pool = g_thread_pool_new(http_pool_worker, srv, 64, FALSE, NULL);
    g_thread_pool_set_max_idle_time(10000);
    g_thread_pool_set_max_unused_threads(4);
    srv->started_us = g_get_monotonic_time();
    srv->last_wake_us = srv->started_us;
    srv->watcher_last_us = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    srv->boot_id = g_strdup_printf("%" G_GINT64_FORMAT "-%d", g_get_real_time(), (int)getpid());
    srv->update.current_version = g_strdup(COLOSSEUM_VERSION);
    /* Load MCP configs (and custom themes in full build) for this workspace. */
#ifndef COLOSSEUM_SERVER_ONLY
    theme_reload(session->path);
#endif
    mcp_reload(srv->no_workspace ? NULL : session->path);
#ifndef COLOSSEUM_SERVER_ONLY
    srv->active_theme = theme_load_or(theme_find("vesper"));
#endif
    g_mutex_init(&srv->lock);
    g_cond_init(&srv->busy_cond);
    srv->sse_clients = g_ptr_array_new();
    srv->ext_calls = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, pending_ext_free);
    detect_pending_ask_locked(srv);
    if (!srv->api_only && !updater_auto_check_disabled()) {
        srv->update_busy = true;
        srv->update.state = UPDATE_CHECKING;
        srv->update_thread = g_thread_new("colo-upd-chk", srv_update_check_thread, srv);
    }
    return srv;
}

typedef struct {
    char *name;
    char *path;
    int interval_sec;
} WatcherJob;

static void watcher_job_free(gpointer data) {
    WatcherJob *w = data;
    if (!w) {
        return;
    }
    g_free(w->name);
    g_free(w->path);
    g_free(w);
}

bool colo_server_trigger_event(ColoServer *srv, const char *source, const char *message,
                               bool *queued_out) {
    if (queued_out) {
        *queued_out = false;
    }
    if (!srv || !message || !*message) {
        return false;
    }
    g_autofree char *formatted = (source && *source)
                                     ? g_strdup_printf("[event:%s]\n%s", source, message)
                                     : g_strdup(message);
    g_mutex_lock(&srv->lock);
    if (!config_is_connected(srv->cfg)) {
        g_mutex_unlock(&srv->lock);
        return false;
    }
    if (srv->busy) {
        agent_queue_push(srv->agent, formatted);
        if (queued_out) {
            *queued_out = true;
        }
        g_mutex_unlock(&srv->lock);
        return true;
    }
    while (srv->turn_thread) {
        GThread *old = g_steal_pointer(&srv->turn_thread);
        g_mutex_unlock(&srv->lock);
        g_thread_join(old);
        g_mutex_lock(&srv->lock);
        if (srv->busy) {
            agent_queue_push(srv->agent, formatted);
            if (queued_out) {
                *queued_out = true;
            }
            g_mutex_unlock(&srv->lock);
            return true;
        }
    }
    session_note(srv->session, formatted);
    srv->busy = true;
    srv->step_seq++;
    g_clear_pointer(&srv->last_turn_error, g_free);
    srv->pending_ask_id = 0;
    g_clear_pointer(&srv->pending_ask_question, g_free);
    g_clear_pointer(&srv->pending_ask_body, g_free);
    TurnJob *job = g_new0(TurnJob, 1);
    job->srv = srv;
    job->prompt = g_strdup(formatted);
    srv->turn_thread = g_thread_new("colo-srv-event", run_turn_thread, job);
    g_mutex_unlock(&srv->lock);
    return true;
}

static gpointer srv_scheduler_thread(gpointer data) {
    ColoServer *srv = data;
    gint64 last_tmp_gc_us = g_get_monotonic_time();
    while (!g_atomic_int_get(&srv->stop_flag)) {
        g_usleep(200000);
        if (g_atomic_int_get(&srv->stop_flag)) {
            break;
        }

        // Periodically prune stale Colosseum temp files and undo snapshots (every 6 hours).
        gint64 gc_now = g_get_monotonic_time();
        if (gc_now - last_tmp_gc_us >= 6LL * 3600 * G_USEC_PER_SEC) {
            last_tmp_gc_us = gc_now;
            tools_cleanup_stale_temp();
            undo_cleanup_stale();
            g_autofree char *ws_path = NULL;
            g_mutex_lock(&srv->lock);
            if (!server_no_workspace_locked(srv) && srv->session && srv->session->path) {
                ws_path = g_strdup(srv->session->path);
            }
            g_mutex_unlock(&srv->lock);
            if (ws_path && *ws_path) {
                tools_cleanup_stale_workspace_tmp(ws_path);
            }
        }

        // 0. Broadcast live subagent telemetry whenever swarm_seq advances.
        if (srv->agent) {
            int cur_seq = g_atomic_int_get(&srv->agent->swarm_seq);
            g_mutex_lock(&srv->lock);
            if (cur_seq != srv->last_swarm_seq) {
                broadcast_subagents_locked(srv);
            }
            g_mutex_unlock(&srv->lock);
        }

        if (!srv->enable_scheduler) {
            continue;
        }
        gint64 now = g_get_monotonic_time();

        // 1. Check armed &timer wakeups when idle.
        g_mutex_lock(&srv->lock);
        bool is_busy = srv->busy;
        bool connected = config_is_connected(srv->cfg);
        g_mutex_unlock(&srv->lock);
        if (!connected) {
            continue;
        }
        if (!is_busy) {
            g_autoptr(GPtrArray) fired = agent_pop_fired_timers(srv->agent);
            if (fired && fired->len > 0) {
                g_autoptr(GString) msg = g_string_new(NULL);
                for (guint i = 0; i < fired->len; i++) {
                    g_string_append_printf(msg, "%s§wake %s", i ? "\n" : "",
                                           (const char *)fired->pdata[i]);
                }
                colo_server_trigger_event(srv, "timer", msg->str, NULL);
                continue;
            }
        }

        // 2. Check periodic wakeup interval (CLI override or active agent default).
        int eff_wake = 0;
        g_autofree char *eff_prompt = NULL;
        g_autoptr(GPtrArray) due_watchers = g_ptr_array_new_with_free_func(watcher_job_free);
        g_autofree char *ws_root = NULL;

        g_mutex_lock(&srv->lock);
        eff_wake = srv->wake_interval_sec;
        if (srv->wake_prompt && *srv->wake_prompt) {
            eff_prompt = g_strdup(srv->wake_prompt);
        }
        ws_root = g_strdup(srv->session && srv->session->path ? srv->session->path : ".");
        for (guint i = 0; srv->prof && srv->prof->packs && i < srv->prof->packs->len; i++) {
            const PackInfo *pk = srv->prof->packs->pdata[i];
            if (pk->builtin || !pk->enabled) {
                continue;
            }
            if (!eff_wake && pk->wake_interval_sec > 0) {
                eff_wake = pk->wake_interval_sec;
            }
            if (!eff_prompt && pk->wake_prompt && *pk->wake_prompt) {
                eff_prompt = g_strdup(pk->wake_prompt);
            }
            if (pk->has_watcher && pk->source_path && *pk->source_path) {
                int wiv = pk->watch_interval_sec > 0 ? pk->watch_interval_sec : 30;
                gint64 *last = g_hash_table_lookup(srv->watcher_last_us, pk->name);
                if (!last || (now - *last) >= (gint64)wiv * G_USEC_PER_SEC) {
                    if (!last) {
                        last = g_new0(gint64, 1);
                        g_hash_table_insert(srv->watcher_last_us, g_strdup(pk->name), last);
                    }
                    *last = now;
                    WatcherJob *wj = g_new0(WatcherJob, 1);
                    wj->name = g_strdup(pk->name);
                    wj->path = g_strdup(pk->source_path);
                    wj->interval_sec = wiv;
                    g_ptr_array_add(due_watchers, wj);
                }
            }
        }
        bool periodic_due =
            !srv->busy && eff_wake > 0 &&
            (now - srv->last_wake_us) >= (gint64)eff_wake * G_USEC_PER_SEC;
        if (periodic_due) {
            srv->last_wake_us = now;
        }
        g_mutex_unlock(&srv->lock);

        if (periodic_due) {
            const char *wp =
                (eff_prompt && *eff_prompt)
                    ? eff_prompt
                    : "Scheduled periodic check. Inspect current state, act if needed, or confirm status.";
            colo_server_trigger_event(srv, "schedule", wp, NULL);
            continue;
        }

        // 3. Run any due zero-token Lua watchers outside srv->lock.
        for (guint i = 0; i < due_watchers->len && !g_atomic_int_get(&srv->stop_flag); i++) {
            WatcherJob *wj = due_watchers->pdata[i];
            g_autofree char *alert =
                lua_pack_run_watcher(wj->path, wj->name, ws_root, &srv->stop_flag);
            if (alert && *alert) {
                g_autofree char *src = g_strdup_printf("watch:%s", wj->name);
                colo_server_trigger_event(srv, src, alert, NULL);
            }
        }
    }
    return NULL;
}

static void srv_ensure_scheduler(ColoServer *srv) {
    if (srv && !srv->scheduler_thread) {
        srv->scheduler_thread = g_thread_new("colo-srv-sched", srv_scheduler_thread, srv);
    }
}

int colo_server_port(const ColoServer *srv) {
    return srv ? srv->port : 0;
}

static void http_pool_worker(gpointer data, gpointer user_data) {
    (void)user_data;
    conn_thread(data);
}

static gpointer accept_loop_fn(gpointer data) {
    ColoServer *srv = data;
    while (!g_atomic_int_get(&srv->stop_flag)) {
        struct pollfd pfd = {.fd = srv->listen_fd, .events = SRV_POLLIN};
        int pr = srv_sock_poll(&pfd, 1, 200);
        if (pr <= 0) {
            continue;
        }
        struct sockaddr_storage cli;
        socklen_t clen = sizeof cli;
        srv_sock_t cfd = accept(srv->listen_fd, (struct sockaddr *)&cli, &clen);
        if (cfd == SRV_INVALID_SOCK) {
            if (g_atomic_int_get(&srv->stop_flag)) {
                break;
            }
            continue;
        }
#ifndef _WIN32
        fcntl(cfd, F_SETFD, FD_CLOEXEC);
#endif
        int one = 1;
        setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
#ifdef _WIN32
        DWORD snd_to_ms = 15000;
        setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, (const char *)&snd_to_ms, sizeof snd_to_ms);
#else
        struct timeval snd_tv = {.tv_sec = 15, .tv_usec = 0};
        setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &snd_tv, sizeof snd_tv);
#endif
        ConnTask *t = g_new0(ConnTask, 1);
        t->srv = srv;
        t->fd = cfd;
        if (!srv->http_pool || !g_thread_pool_push(srv->http_pool, t, NULL)) {
            srv_sock_close(cfd);
            g_free(t);
        }
    }
    return NULL;
}

bool colo_server_start_async(ColoServer *srv) {
    if (!srv || srv->accept_thread) {
        return false;
    }
    if (!srv->http_pool) {
        srv->http_pool = g_thread_pool_new(http_pool_worker, srv, 64, FALSE, NULL);
        g_thread_pool_set_max_idle_time(10000);
        g_thread_pool_set_max_unused_threads(4);
    }
    srv_ensure_scheduler(srv);
    srv->accept_thread = g_thread_new("colo-srv-accept", accept_loop_fn, srv);
    return srv->accept_thread != NULL;
}

static ColoServer *g_signal_server = NULL;
#ifndef _WIN32
static void handle_sigint(int sig) {
    (void)sig;
    if (g_signal_server) {
        g_atomic_int_set(&g_signal_server->stop_flag, 1);
    }
}
#else
static BOOL WINAPI handle_ctrl_c(DWORD type) {
    (void)type;
    if (g_signal_server) {
        g_atomic_int_set(&g_signal_server->stop_flag, 1);
        return TRUE;
    }
    return FALSE;
}
#endif

int colo_server_run(ColoServer *srv) {
    if (!srv) {
        return 1;
    }
    g_signal_server = srv;
#ifndef _WIN32
    signal(SIGINT, handle_sigint);
    signal(SIGTERM, handle_sigint);
#else
    SetConsoleCtrlHandler(handle_ctrl_c, TRUE);
#endif

    srv_ensure_scheduler(srv);

    bool is_ipv6 = (strchr(srv->host, ':') != NULL);
    const char *disp_host = g_str_equal(srv->host, "0.0.0.0") ? "127.0.0.1"
                            : g_str_equal(srv->host, "::")    ? "::1"
                                                              : srv->host;
    g_autofree char *open_url =
        is_ipv6 ? g_strdup_printf("http://[%s]:%d", disp_host, srv->port)
                : g_strdup_printf("http://%s:%d", disp_host, srv->port);
    const char *kind_label =
#ifdef COLOSSEUM_SERVER_ONLY
        "server (headless API)";
#else
        srv->api_only ? "backend API" : "web server";
#endif
    if (g_str_equal(srv->host, "0.0.0.0") || g_str_equal(srv->host, "*")) {
        fprintf(stderr, "Colosseum %s %s listening on http://0.0.0.0:%d (local: %s)\n",
                COLOSSEUM_VERSION, kind_label, srv->port, open_url);
    } else if (g_str_equal(srv->host, "::")) {
        fprintf(stderr, "Colosseum %s %s listening on http://[::]:%d (local: %s)\n",
                COLOSSEUM_VERSION, kind_label, srv->port, open_url);
    } else if (is_ipv6) {
        fprintf(stderr, "Colosseum %s %s listening on http://[%s]:%d\n", COLOSSEUM_VERSION,
                kind_label, srv->host, srv->port);
    } else {
        fprintf(stderr, "Colosseum %s %s listening on http://%s:%d\n", COLOSSEUM_VERSION,
                kind_label, srv->host, srv->port);
    }
    fprintf(stderr, "Agent: %s | Workspace: %s\n",
            (srv->prof && srv->prof->active_agent) ? srv->prof->active_agent : "coding",
            srv->session->path ? srv->session->path : ".");
    if (srv->auth_token && *srv->auth_token) {
        fprintf(stderr, "Auth: Access key required (Authorization: Bearer / X-API-Key / ?token=)\n");
    } else {
        fprintf(stderr, "Auth: Open (no access key configured)\n");
    }
    fprintf(stderr, "Press Ctrl+C to stop.\n");
    fflush(stderr);

#ifndef COLOSSEUM_SERVER_ONLY
    if (srv->open_browser && !srv->api_only) {
        colo_open_browser(open_url);
    }
#else
    (void)open_url;
#endif

    accept_loop_fn(srv);
    g_signal_server = NULL;
    return 0;
}

void colo_server_stop(ColoServer *srv) {
    if (!srv) {
        return;
    }
    g_atomic_int_set(&srv->stop_flag, 1);
    if (srv->agent) {
        agent_cancel(srv->agent);
    }
    if (srv->session_pool) {
        g_mutex_lock(&srv->pool_lock);
        GHashTableIter pit;
        gpointer pk, pv;
        g_hash_table_iter_init(&pit, srv->session_pool);
        while (g_hash_table_iter_next(&pit, &pk, &pv)) {
            PooledSession *ps = pv;
            if (ps->agent) {
                agent_cancel(ps->agent);
            }
            g_mutex_lock(&ps->lock);
            g_cond_broadcast(&ps->done_cond);
            g_mutex_unlock(&ps->lock);
        }
        g_mutex_unlock(&srv->pool_lock);
    }
    g_mutex_lock(&srv->lock);
    for (guint i = 0; srv->ephemeral_agents && i < srv->ephemeral_agents->len; i++) {
        agent_cancel(srv->ephemeral_agents->pdata[i]);
    }
    for (guint i = 0; srv->sse_clients && i < srv->sse_clients->len; i++) {
        SseClient *c = srv->sse_clients->pdata[i];
        g_mutex_lock(&c->lock);
        c->closed = true;
        g_cond_broadcast(&c->cond);
        g_mutex_unlock(&c->lock);
    }
    GHashTableIter it;
    gpointer k, v;
    g_hash_table_iter_init(&it, srv->ext_calls);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        PendingExtCall *c = v;
        g_mutex_lock(&c->lock);
        g_cond_broadcast(&c->cond);
        g_mutex_unlock(&c->lock);
    }
    g_cond_broadcast(&srv->busy_cond);
    g_mutex_unlock(&srv->lock);
}

void colo_server_free(ColoServer *srv) {
    if (!srv) {
        return;
    }
    colo_server_stop(srv);
    if (srv->accept_thread) {
        g_thread_join(srv->accept_thread);
        srv->accept_thread = NULL;
    }
    if (srv->listen_fd != SRV_INVALID_SOCK) {
        srv_sock_close(srv->listen_fd);
        srv->listen_fd = SRV_INVALID_SOCK;
    }
    if (srv->scheduler_thread) {
        g_thread_join(srv->scheduler_thread);
        srv->scheduler_thread = NULL;
    }
    if (srv->http_pool) {
        g_thread_pool_free(srv->http_pool, FALSE, TRUE);
        srv->http_pool = NULL;
    }
    if (srv->turn_thread) {
        g_thread_join(srv->turn_thread);
        srv->turn_thread = NULL;
    }
    if (srv->session_pool) {
        GPtrArray *all = g_ptr_array_new();
        g_mutex_lock(&srv->pool_lock);
        GHashTableIter pit;
        gpointer pk, pv;
        g_hash_table_iter_init(&pit, srv->session_pool);
        while (g_hash_table_iter_next(&pit, &pk, &pv)) {
            g_ptr_array_add(all, pv);
            g_hash_table_iter_steal(&pit);
        }
        g_mutex_unlock(&srv->pool_lock);
        for (guint i = 0; i < all->len; i++) {
            pooled_session_free(all->pdata[i]);
        }
        g_ptr_array_free(all, true);
        g_hash_table_destroy(srv->session_pool);
        srv->session_pool = NULL;
    }
    g_mutex_clear(&srv->pool_lock);
    if (srv->update_thread) {
        g_thread_join(srv->update_thread);
        srv->update_thread = NULL;
    }
    update_status_clear(&srv->update);
    g_free(srv->boot_id);
    g_free(srv->wake_prompt);
    g_clear_pointer(&srv->watcher_last_us, g_hash_table_unref);
    server_free_ext_hook_ctx(&srv->ext_hook_ctx);
    agent_free(srv->agent);
    g_hash_table_unref(srv->ext_calls);
    g_clear_pointer(&srv->ephemeral_agents, g_ptr_array_unref);
    g_ptr_array_unref(srv->sse_clients);
    g_mutex_clear(&srv->lock);
    g_cond_clear(&srv->busy_cond);
    g_free(srv->host);
    g_free(srv->auth_token);
    g_free(srv->cors_origin);
#ifndef COLOSSEUM_SERVER_ONLY
    g_free(srv->web_dir);
#endif
    g_free(srv->live_status);
    g_free(srv->last_turn_error);
    g_free(srv->stream_say);
    g_free(srv->stream_reasoning);
    g_free(srv->pending_ask_question);
    g_free(srv->pending_ask_body);
    g_free(srv);
}
