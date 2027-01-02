#include "ui.h"
#include "mcp.h"
#include "snapshot.h"
#include "web_mods.h"
#include <dirent.h>
#include <string.h>
#include <sys/stat.h>

const Command commands[] = {
    {"/providers", "Manage & switch LLM providers", false},
    {"/connect", "Add an OpenAI, Anthropic, or Google provider", false},
    {"/gladius", "Gladius Arena.ai dashboard, accounts & routing", false},
    {"/prepare", "Prepare frontier Arena.ai battles (ZeBench)", false},
    {"/prepared", "List, prune, or remove prepared frontier chats", false},
    {"/recycle", "Recycle a Gladius account to refresh frontier battles", false},
    {"/model", "Pick main, subagent (explore/work/review) & title models", false},
    {"/models", "Pick main, subagent (explore/work/review) & title models", false},
    {"/effort", "Set reasoning effort (model-aware: off..max)", false},
    {"/ua", "Set custom HTTP User-Agent (/ua [provider] <value|clear>)", true},
    {"/user-agent", "Set custom HTTP User-Agent (alias for /ua)", true},
    {"/context", "Show or set context window (/context [auto|<tokens>])", true},
    {"/packs", "Open Studio Packs tab (or install/reload via CLI args)", false},
    {"/studio", "Open Studio tile hub (Packs, Agents, Skills, MCP + Lua/INI editor)", false},
    {"/addons", "Open Studio tile hub (alias for /studio)", false},
    {"/agents", "Open Studio Agents tab", false},
    {"/skills", "Open Studio Skills tab", false},
    {"/agent", "Open Studio Agents tab (or /agent <name>)", false},
    {"/prompt", "Set or clear custom system prompt (/prompt <text|clear>)", false},
    {"/mcp", "Manage & test Model Context Protocol (MCP) servers", false},
    {"/cd", "Change active workspace directory", true},
    {"/dir", "Change active workspace directory (alias for /cd)", true},
    {"/undo", "Undo last turn & restore modified workspace files", false},
    {"/redo", "Redo the last undone turn (conversation + files)", false},
    {"/compact", "Compact conversation context into a new epoch (/compact [new | fast])", false},
    {"/subagents", "Inspect active and completed subagents", false},
    {"/copy", "Copy the last assistant reply to clipboard", false},
    {"/export", "Export session transcript to Markdown", false},
    {"/rename", "Rename the current session", true},
    {"/status", "Show provider, model, tokens & cache hit rate", false},
    {"/stats", "Open the compact stats table (context, cache, tokens)", false},
    {"/reasoning", "Show or hide model reasoning & &memo in UI", false},
    {"/memo", "Enable or disable protocol &memo checkpoint", false},
    {"/read", "Read a file or directory", true},
    {"/todo", "Open the current checklist", false},
    {"/activity", "Inspect the latest commands and results", false},
    {"/diff", "Review workspace Git changes", false},
    {"/theme", "Preview and select a color theme", false},
    {"/mods", "Manage Web UI mods (/mods [list|info|create|install|enable|disable|toggle|remove|path])", false},
    {"/sessions", "Resume or delete a workspace session", false},
    {"/resume", "Open a session by number", true},
    {"/new", "Start an empty session", false},
    {"/clear", "Start an empty session (alias for /new)", false},
    {"/reset", "Wipe all sessions & SQLite files (/reset confirm)", false},
    {"/motion", "Toggle UI animations", false},
    {"/update", "Check for updates, download & restart", false},
    {"/help", "Open interactive help, keys & commands modal", false},
    {"/quit", "Close Colosseum", false},
    {"/exit", "Close Colosseum", false},
    {NULL, NULL, false}};

typedef struct {
    const char *name;
    const char *url;
} ProviderPreset;

static const ProviderPreset PROVIDER_PRESETS[] = {
    {"OpenAI", "https://api.openai.com/v1"},
    {"Anthropic", "https://api.anthropic.com/v1"},
    {"Google", "https://generativelanguage.googleapis.com/v1beta"},
    {"Gladius", ""},
};

void pasted_chunk_free(gpointer data) {
    PastedChunk *c = data;
    if (!c) {
        return;
    }
    g_free(c->token);
    g_free(c->text);
    g_free(c);
}

static bool is_gladius_cmd(const char *name) {
    return g_str_equal(name, "/gladius") || g_str_equal(name, "/prepare") ||
           g_str_equal(name, "/prepared") || g_str_equal(name, "/recycle");
}

int palette(UI *u, int *matches) {
    const char *s = u->input->str;
    if (*s != '/' || strpbrk(s, " \t\n")) {
        return 0;
    }
    int n = 0;
    bool gladius = config_is_gladius(u->config);
    for (int i = 0; commands[i].name && n < MAX_PALETTE_MATCHES; i++) {
        if (!u->gladius_available && is_gladius_cmd(commands[i].name)) {
            continue;
        }
        if (gladius && g_str_equal(commands[i].name, "/effort")) {
            continue;
        }
        if (g_str_has_prefix(commands[i].name, s)) {
            matches[n++] = i;
        }
    }
    return n;
}

static void walk_workspace_files(const char *abs_dir, const char *rel_prefix, int depth,
                                 gint64 deadline_us, GPtrArray *out) {
    if (out->len >= 1500 || depth > 5 || g_get_monotonic_time() >= deadline_us) {
        return;
    }
    DIR *d = opendir(abs_dir);
    if (!d) {
        return;
    }
    struct dirent *e;
    while ((e = readdir(d)) != NULL && out->len < 1500) {
        if (g_get_monotonic_time() >= deadline_us) {
            break;
        }
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || !strcmp(e->d_name, ".git") ||
            !strcmp(e->d_name, ".colosseum") || !strcmp(e->d_name, "node_modules") ||
            !strcmp(e->d_name, ".venv") || !strcmp(e->d_name, "__pycache__") ||
            !strcmp(e->d_name, ".env") || g_str_has_prefix(e->d_name, ".env.") ||
            g_str_has_prefix(e->d_name, "build")) {
            continue;
        }
        g_autofree char *abs_child = g_build_filename(abs_dir, e->d_name, NULL);
        g_autofree char *rel_child =
            rel_prefix && *rel_prefix ? g_strdup_printf("%s/%s", rel_prefix, e->d_name)
                                      : g_strdup(e->d_name);
        struct stat st;
#ifdef _WIN32
        if (stat(abs_child, &st) < 0) {
            continue;
        }
#else
        if (lstat(abs_child, &st) < 0 || S_ISLNK(st.st_mode)) {
            continue;
        }
#endif
        if (S_ISDIR(st.st_mode)) {
            walk_workspace_files(abs_child, rel_child, depth + 1, deadline_us, out);
        } else if (S_ISREG(st.st_mode)) {
            g_ptr_array_add(out, g_steal_pointer(&rel_child));
        }
    }
    closedir(d);
}

static int cmp_str_ci(gconstpointer a, gconstpointer b) {
    return g_ascii_strcasecmp(*(char *const *)a, *(char *const *)b);
}

static bool contains_ci(const char *hay, const char *needle) {
    if (!needle || !*needle) {
        return true;
    }
    g_autofree char *lh = g_ascii_strdown(hay ? hay : "", -1);
    g_autofree char *ln = g_ascii_strdown(needle, -1);
    return strstr(lh, ln) != NULL;
}

static bool mention_path_like(UI *u, const char *path) {
    if (!path || !*path) {
        return false;
    }
    if (strpbrk(path, "/\\")) {
        return true;
    }
    if (g_ascii_isalpha(path[0]) && path[1] == ':') {
        return true;
    }
    if (!strcmp(path, ".") || !strcmp(path, "..")) {
        return true;
    }
    const char *dot = strrchr(path, '.');
    if (dot && dot != path && strlen(dot + 1) <= 10) {
        return true;
    }
    if (u && u->workspace_files) {
        for (guint i = 0; i < u->workspace_files->len; i++) {
            if (!strcmp(u->workspace_files->pdata[i], path)) {
                return true;
            }
        }
    }
    return false;
}

// Normalize one @tag path for the model: workspace-relative inside the session
// workspace, absolute (forward slashes) otherwise.
static char *normalize_mention_path(UI *u, const char *path) {
    if (!path || !*path || path[0] == '~') {
        return g_strdup(path ? path : "");
    }
    g_autofree char *abs = g_canonicalize_filename(path, u->session->path);
    g_autofree char *root = g_strdup(u->session->path);
    for (char *q = abs; *q; q++) {
        if (*q == '\\') {
            *q = '/';
        }
    }
    for (char *q = root; *q; q++) {
        if (*q == '\\') {
            *q = '/';
        }
    }
    size_t rl = strlen(root);
    while (rl > 1 && root[rl - 1] == '/') {
        root[--rl] = '\0';
    }
#ifdef _WIN32
    bool inside = g_ascii_strncasecmp(abs, root, rl) == 0;
#else
    bool inside = strncmp(abs, root, rl) == 0;
#endif
    if (inside && (abs[rl] == '/' || abs[rl] == '\0')) {
        const char *rel = abs[rl] == '/' ? abs + rl + 1 : abs + rl;
        return g_strdup(*rel ? rel : ".");
    }
    return g_steal_pointer(&abs);
}

// Strip '@' from file tags and normalize their paths before the message reaches the model.
static char *normalize_mentions_for_model(UI *u, const char *text) {
    GString *out = g_string_new(NULL);
    const char *p = text;
    while (p && *p) {
        if (*p == '@' && p[1] && !g_ascii_isspace(p[1]) &&
            (p == text || g_ascii_isspace(p[-1]))) {
            bool quoted = p[1] == '"';
            const char *raw_start = p + 1 + (quoted ? 1 : 0);
            const char *raw_end = raw_start;
            const char *end = NULL;
            if (quoted) {
                const char *close = strchr(raw_start, '"');
                raw_end = close ? close : raw_start + strlen(raw_start);
                end = close ? close + 1 : raw_end;
            } else {
                while (*raw_end && !g_ascii_isspace(*raw_end)) {
                    raw_end++;
                }
                end = raw_end;
            }
            g_autofree char *raw = g_strndup(raw_start, (gsize)(raw_end - raw_start));
            g_autofree char *suffix = NULL;
            if (!quoted) {
                size_t n = strlen(raw), cut = n;
                while (cut > 0 && strchr(".,;:!?)]}", raw[cut - 1])) {
                    cut--;
                }
                if (cut < n) {
                    suffix = g_strdup(raw + cut);
                    raw[cut] = '\0';
                }
            }
            if (mention_path_like(u, raw)) {
                g_autofree char *norm = normalize_mention_path(u, raw);
                bool need_q = quoted || strchr(norm, ' ') != NULL;
                g_string_append_printf(out, "%s%s%s%s", need_q ? "\"" : "", norm,
                                       need_q ? "\"" : "", suffix ? suffix : "");
            } else {
                g_string_append_len(out, p, (gssize)(end - p));
            }
            p = end;
            continue;
        }
        const char *next = g_utf8_next_char(p);
        if (next <= p) {
            next = p + 1;
        }
        g_string_append_len(out, p, (gssize)(next - p));
        p = next;
    }
    return g_string_free(out, false);
}

int mention_candidates(UI *u) {
    if (u->page != CHAT || u->mention_dismissed || !u->input->len || u->input->str[0] == '/') {
        if (u->mention_matches) {
            g_ptr_array_set_size(u->mention_matches, 0);
        }
        return 0;
    }
    const char *s = u->input->str;
    size_t cur = MIN(u->cursor, u->input->len);
    size_t at = cur;
    while (at > 0 && s[at - 1] != ' ' && s[at - 1] != '\t' && s[at - 1] != '\n') {
        at--;
    }
    if (at >= cur || s[at] != '@') {
        if (u->mention_matches) {
            g_ptr_array_set_size(u->mention_matches, 0);
        }
        return 0;
    }
    u->mention_start = at;
    g_autofree char *query = g_strndup(s + at + 1, cur - at - 1);
    if (query[0] == '"') {
        char *inner = query + 1;
        size_t il = strlen(inner);
        if (il && inner[il - 1] == '"') {
            inner[il - 1] = '\0';
        }
        memmove(query, inner, strlen(inner) + 1);
    }
    gint64 now = g_get_monotonic_time();
    if (!u->workspace_files || now - u->workspace_files_at > 5000000) {
        g_clear_pointer(&u->workspace_files, g_ptr_array_unref);
        u->workspace_files = g_ptr_array_new_with_free_func(g_free);
        walk_workspace_files(u->session->path, "", 0, now + 80000, u->workspace_files);
        g_ptr_array_sort(u->workspace_files, cmp_str_ci);
        u->workspace_files_at = now;
    }
    if (!u->mention_matches) {
        u->mention_matches = g_ptr_array_new_with_free_func(g_free);
    }
    g_ptr_array_set_size(u->mention_matches, 0);
    for (guint i = 0; i < u->workspace_files->len && u->mention_matches->len < 30; i++) {
        const char *f = u->workspace_files->pdata[i];
        if (contains_ci(f, query)) {
            g_ptr_array_add(u->mention_matches, g_strdup(f));
        }
    }
    // Arbitrary typed paths (absolute, ../outside, drive paths) can be accepted verbatim.
    if (*query && mention_path_like(u, query)) {
        bool exact = false;
        for (guint i = 0; i < u->mention_matches->len; i++) {
            if (!strcmp(u->mention_matches->pdata[i], query)) {
                exact = true;
                break;
            }
        }
        if (!exact) {
            g_ptr_array_insert(u->mention_matches, 0, g_strdup(query));
        }
    }
    if (u->mention_matches->len) {
        u->mention_sel = CLAMP(u->mention_sel, 0, (int)u->mention_matches->len - 1);
    } else {
        u->mention_sel = 0;
    }
    return (int)u->mention_matches->len;
}

static void apply_mention(UI *u, int idx) {
    if (!u->mention_matches || idx < 0 || idx >= (int)u->mention_matches->len) {
        return;
    }
    const char *path = u->mention_matches->pdata[idx];
    size_t start = u->mention_start;
    size_t end = MIN(u->cursor, u->input->len);
    if (start <= end && end <= u->input->len) {
        bool was_quoted = start + 1 < u->input->len && u->input->str[start + 1] == '"';
        g_string_erase(u->input, (gssize)start, (gssize)(end - start));
        g_autofree char *ins = (was_quoted || strchr(path, ' '))
                                   ? g_strdup_printf("@\"%s\" ", path)
                                   : g_strdup_printf("@%s ", path);
        g_string_insert(u->input, (gssize)start, ins);
        u->cursor = start + strlen(ins);
        u->mention_sel = 0;
        u->dirty = true;
    }
}

static void open_subagent_chat(UI *u, const char *name, int round) {
    if (!u || !name || !*name) {
        return;
    }
    SubAgentChatView *cv = agent_snapshot_subagent_chat(u->agent, u->session, name, round);
    if (!cv) {
        ui_notice(u, "Subagent transcript not found.");
        return;
    }
    if (!u->viewing_subagent_name) {
        u->saved_main_chat_scroll = u->chat_scroll;
        u->saved_main_prev_chat_len = u->prev_chat_len;
    }
    g_free(u->viewing_subagent_name);
    u->viewing_subagent_name = g_strdup(name);
    u->viewing_subagent_round = cv->meta ? cv->meta->review_round : round;
    g_clear_pointer(&u->subagent_chat, subagent_chat_view_free);
    u->subagent_chat = cv;
    u->page = CHAT;
    u->chat_scroll = 0;
    u->anchor_turn = 0;
    u->anchor_cmd = 0;
    g_clear_pointer(&u->chat_rows, g_ptr_array_unref);
    u->dirty = true;
}

static void close_subagent_chat(UI *u) {
    if (!u || !u->viewing_subagent_name) {
        return;
    }
    g_clear_pointer(&u->viewing_subagent_name, g_free);
    u->viewing_subagent_round = 0;
    g_clear_pointer(&u->subagent_chat, subagent_chat_view_free);
    u->chat_scroll = u->saved_main_chat_scroll;
    u->prev_chat_len = u->saved_main_prev_chat_len;
    u->anchor_turn = 0;
    u->anchor_cmd = 0;
    g_clear_pointer(&u->chat_rows, g_ptr_array_unref);
    u->dirty = true;
}

static void refresh_subagents(UI *u) {
    GPtrArray *list = agent_snapshot_subagents_full(u->agent, u->session);
    if (u->agent) {
        u->seen_swarm_seq = g_atomic_int_get(&u->agent->swarm_seq);
    }
    g_clear_pointer(&u->subagents, g_ptr_array_unref);
    u->subagents = list;
    if (u->subagent_detail_idx >= (int)u->subagents->len) {
        u->subagent_detail_idx = -1;
    }
    if (u->viewing_subagent_name) {
        SubAgentChatView *cv = agent_snapshot_subagent_chat(
            u->agent, u->session, u->viewing_subagent_name, u->viewing_subagent_round);
        g_clear_pointer(&u->subagent_chat, subagent_chat_view_free);
        u->subagent_chat = cv;
        g_clear_pointer(&u->chat_rows, g_ptr_array_unref);
    }
}

static void ui_set_todo(UI *u, const char *todo_text) {
    const char *next = todo_text ? todo_text : "";
    if (u->todo && g_str_equal(u->todo, next)) {
        return;
    }
    g_free(u->todo);
    u->todo = g_strdup(next);
    u->done_count = 0;
    u->todo_count = 0;
    for (const char *line = u->todo; line && *line;) {
        if (*line == '[') {
            u->todo_count++;
            u->done_count += g_str_has_prefix(line, "[x]");
        }
        const char *nl = strchr(line, '\n');
        line = nl ? nl + 1 : NULL;
    }
    g_clear_pointer(&u->sidebar_rows, g_ptr_array_unref);
}

static void refresh_todo(UI *u) {
    g_autofree char *latest = session_latest(u->session, "todo");
    ui_set_todo(u, latest);
}

void refresh(UI *u) {
    int previous_question = u->question ? u->question->id : 0;
    u->question = NULL;
    g_clear_pointer(&u->events, g_ptr_array_unref);
    g_clear_pointer(&u->rows, g_ptr_array_unref);
    g_clear_pointer(&u->chat_rows, g_ptr_array_unref);
    int conversation = u->session->id;
    bool same = u->conversation == conversation;
    if (!same) {
        g_clear_pointer(&u->sidebar_rows, g_ptr_array_unref);
    }
    g_autofree char *title = session_title(u->session);
    if (!same || g_strcmp0(title, u->title)) {
        g_free(u->title);
        u->title = g_steal_pointer(&title);
        u->title_start = g_get_monotonic_time();
    }
    if (!same) {
        u->anchor_turn = 0;
        u->anchor_cmd = 0;
        u->sidebar_amount = 0;
        u->grabbing = false;
        u->reveal_turn = 0;
        u->prev_chat_len = 0;
        image_cache_clear(u);
    }
    u->conversation = conversation;
    bool show_th = u->config && u->config->show_reasoning;
    u->events = session_chat_ex(u->session, 120, show_th);
    for (guint i = 0; i < u->events->len; i++) {
        Event *e = u->events->pdata[i];
        if (!strcmp(e->kind, "ask") && !e->answer) {
            u->question = e;
            break;
        }
    }
    u->ask_total = u->ask_index = 0;
    for (guint i = 0; u->question && i < u->events->len; i++) {
        Event *e = u->events->pdata[i];
        if (e->turn == u->question->turn && !strcmp(e->kind, "ask")) {
            u->ask_total++;
            if (e == u->question) {
                u->ask_index = u->ask_total;
            }
        }
    }
    if (!same || (u->question ? u->question->id : 0) != previous_question) {
        u->ask_start = g_get_monotonic_time();
        u->option = u->checked = 0;
        u->editing_answer = false;
        u->custom_cursor = 0;
        g_string_truncate(u->custom, 0);
        g_array_set_size(u->hits, 0);
    }
    chat_project(u, same);
    refresh_subagents(u);
    refresh_todo(u);
    if (!same) {
        u->todo_progress = u->todo_count ? (double)u->done_count / u->todo_count : 0.0;
    }
    if (!u->work) {
        g_clear_pointer(&u->status, g_free);
        g_clear_pointer(&u->live_say, g_free);
        g_clear_pointer(&u->live_reasoning, g_free);
    }
    if (u->page == CHAT && !same) {
        u->chat_scroll = 0;
    }
    u->dirty = true;
}

static void notice(UI *u, const char *s) {
    g_free(u->notice);
    u->notice = g_strdup(s);
    u->notice_opened = s ? g_get_monotonic_time() : 0;
    u->dirty = true;
}

typedef enum { WORK_LOCAL, WORK_AGENT_USER, WORK_AGENT_ASK, WORK_COMPACT } WorkKind;

struct TurnWork {
    WorkKind kind;
    Session *session;
    Agent *agent;
    GThread *thread;
    GMutex lock;
    char *raw;
    char *ask_title;
    Batch *batch;
    char *live_status;
    char *live_say;
    char *live_todo;
    char *live_reasoning;
    char *summary;
    char *error;
    bool step_dirty;
    bool stored, accepted;
    int user_turn;
    AgentOutcome outcome;
    gint finished;
};

struct ModelFetchJob {
    ColoConfig *cfg_copy;
    GThread *thread;
    GPtrArray *models;
    char *warning;
    char *error;
    bool refresh;
    gint finished;
};

struct PrepareWork {
    ColoConfig *cfg_copy;
    GThread *thread;
    GMutex lock;
    bool is_recycle;
    int count;
    int parallel;
    bool no_undo;
    int timeout_secs;
    char *account;
    char *job_id;
    char *status;
    GPtrArray *lines; // char*
    char *error;
    int exit_code;
    volatile gint cancel;
    volatile gint finished;
};

struct GladiusInfoJob {
    ColoConfig *cfg_copy;
    GThread *thread;
    bool refresh_accounts;
    GladiusStatus *status;
    GPtrArray *accounts; // GladiusAccountInfo*
    char *error;
    volatile gint finished;
};

static void cb_on_status(const char *status, void *userdata) {
    TurnWork *w = userdata;
    g_mutex_lock(&w->lock);
    g_free(w->live_status);
    w->live_status = g_strdup(status);
    g_mutex_unlock(&w->lock);
}

static void cb_on_say(const char *say, void *userdata) {
    TurnWork *w = userdata;
    g_mutex_lock(&w->lock);
    g_free(w->live_say);
    w->live_say = g_strdup(say);
    g_mutex_unlock(&w->lock);
}

static void cb_on_todo(const char *todo, void *userdata) {
    TurnWork *w = userdata;
    g_mutex_lock(&w->lock);
    g_free(w->live_todo);
    w->live_todo = g_strdup(todo);
    g_mutex_unlock(&w->lock);
}

static void cb_on_reasoning(const char *reasoning, void *userdata) {
    TurnWork *w = userdata;
    g_mutex_lock(&w->lock);
    g_free(w->live_reasoning);
    w->live_reasoning = g_strdup(reasoning);
    g_mutex_unlock(&w->lock);
}

static void cb_on_step_done(void *userdata) {
    TurnWork *w = userdata;
    g_mutex_lock(&w->lock);
    g_clear_pointer(&w->live_say, g_free);
    g_clear_pointer(&w->live_todo, g_free);
    g_clear_pointer(&w->live_reasoning, g_free);
    g_free(w->live_status);
    w->live_status = g_strdup("Thinking");
    w->step_dirty = true;
    g_mutex_unlock(&w->lock);
}

static gpointer run_work_thread(gpointer data) {
    TurnWork *w = data;
    AgentCallbacks cb = {
        .on_status = cb_on_status,
        .on_say_stream = cb_on_say,
        .on_todo_stream = cb_on_todo,
        .on_reasoning_stream = cb_on_reasoning,
        .on_step_done = cb_on_step_done,
        .userdata = w,
    };
    if (w->kind == WORK_LOCAL) {
        w->stored = session_apply_batch(w->session, w->raw, w->batch, COMPLETE, &w->accepted);
    } else if (w->kind == WORK_AGENT_USER) {
        w->outcome = agent_run_user(w->agent, w->raw, &cb);
        if (w->outcome == AGENT_ERROR && w->agent->last_error) {
            w->error = g_strdup(w->agent->last_error);
        }
    } else if (w->kind == WORK_AGENT_ASK) {
        w->outcome = agent_resume_ask(w->agent, w->ask_title, w->raw, &cb);
        if (w->outcome == AGENT_ERROR && w->agent->last_error) {
            w->error = g_strdup(w->agent->last_error);
        }
    } else if (w->kind == WORK_COMPACT) {
        const char *why = (w->raw && *w->raw) ? w->raw : "manual";
        w->accepted = agent_compact(w->agent, why, &cb, &w->summary);
        if (!w->accepted && !w->summary) {
            w->error = g_strdup("Compaction failed.");
        }
    }
    g_atomic_int_set(&w->finished, 1);
    return NULL;
}

static void start_local_turn(UI *u, const char *s) {
    TurnWork *work = g_new0(TurnWork, 1);
    g_mutex_init(&work->lock);
    work->kind = WORK_LOCAL;
    work->session = u->session;
    work->raw = g_strdup(s);
    work->batch = protocol_parse(s, strlen(s), COMPLETE);
    const char *status = "Processing turn";
    for (guint i = 0; i < work->batch->blocks->len; i++) {
        Block *block = work->batch->blocks->pdata[i];
        if (!strcmp(block->name, "status")) {
            status = block->argument;
        }
    }
    g_free(u->status);
    u->status = g_strdup(status);
    g_clear_pointer(&u->chat_rows, g_ptr_array_unref);
    u->work = work;
    work->thread = g_thread_new("local-turn", run_work_thread, work);
    u->dirty = true;
}

static void start_agent_turn(UI *u, WorkKind kind, const char *text, const char *ask_title) {
    TurnWork *work = g_new0(TurnWork, 1);
    g_mutex_init(&work->lock);
    work->kind = kind;
    work->session = u->session;
    work->agent = u->agent;
    work->raw = g_strdup(text ? text : "");
    work->ask_title = g_strdup(ask_title);
    work->user_turn = (kind == WORK_AGENT_USER && u->session) ? u->session->last_turn : 0;
    g_free(u->status);
    u->status = g_strdup(kind == WORK_COMPACT ? "Compacting context" : "Thinking");
    u->interrupt_until = 0;
    g_clear_pointer(&u->live_say, g_free);
    g_clear_pointer(&u->live_reasoning, g_free);
    g_clear_pointer(&u->chat_rows, g_ptr_array_unref);
    u->work = work;
    work->thread = g_thread_new("agent-turn", run_work_thread, work);
    u->dirty = true;
}

struct TitleWork {
    GThread *thread;
    ColoConfig *cfg_copy;
    int sid;
    char *prompt;
    char *title;
    volatile gint cancel;
    volatile gint finished;
};

static ColoConfig *config_clone_minimal(const ColoConfig *src) {
    ColoConfig *c = g_new0(ColoConfig, 1);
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
    const char *ua = config_effective_user_agent(src);
    c->user_agent = g_strdup(ua ? ua : "");
    c->effort = g_strdup(src->effort ? src->effort : "off");
    return c;
}

static gpointer run_title_thread(gpointer data) {
    TitleWork *tw = data;
    tw->title = agent_generate_title(tw->cfg_copy, tw->prompt, &tw->cancel);
    g_atomic_int_set(&tw->finished, 1);
    return NULL;
}

void finish_title_work(UI *u) {
    if (!u->title_work) {
        return;
    }
    TitleWork *tw = u->title_work;
    g_atomic_int_set(&tw->cancel, 1);
    g_thread_join(tw->thread);
    if (!u->quit && tw->title && *tw->title && !session_has_custom_title(u->session, tw->sid)) {
        if (session_rename_id(u->session, tw->sid, tw->title) && tw->sid == u->session->id) {
            refresh(u);
        }
    }
    config_free(tw->cfg_copy);
    g_free(tw->prompt);
    g_free(tw->title);
    g_free(tw);
    u->title_work = NULL;
}

static void maybe_start_auto_title(UI *u, const char *user_text, const char *gladius_account) {
    if (!u->config || !u->config->auto_title || !config_is_connected(u->config) ||
        u->title_work || !user_text || !*user_text || u->auto_titled_sid == u->session->id) {
        return;
    }
    if (session_has_custom_title(u->session, u->session->id)) {
        return;
    }
    u->auto_titled_sid = u->session->id;
    TitleWork *tw = g_new0(TitleWork, 1);
    tw->cfg_copy = config_clone_minimal(u->config);
    if (config_is_gladius(tw->cfg_copy)) {
        if (!tw->cfg_copy->model_title || !*tw->cfg_copy->model_title) {
            g_free(tw->cfg_copy->model);
            tw->cfg_copy->model = g_strdup("max");
        }
        if (gladius_account && *gladius_account) {
            g_free(tw->cfg_copy->gladius_account);
            tw->cfg_copy->gladius_account = g_strdup(gladius_account);
        }
    }
    tw->sid = u->session->id;
    g_autofree char *first_prompt = session_first_user_prompt(u->session);
    tw->prompt = g_strdup((first_prompt && *first_prompt) ? first_prompt : user_text);
    u->title_work = tw;
    tw->thread = g_thread_new("auto-title", run_title_thread, tw);
}

static bool dispatch_user_message(UI *u, const char *s);

static gpointer run_model_fetch(gpointer data) {
    ModelFetchJob *job = data;
    if (config_is_gladius(job->cfg_copy)) {
        gladius_fetch_models(job->cfg_copy, job->refresh, false, &job->models, &job->warning,
                             &job->error);
    } else {
        llm_fetch_models(job->cfg_copy, &job->models, &job->error);
    }
    g_atomic_int_set(&job->finished, 1);
    return NULL;
}

void model_fetch_close(UI *u) {
    if (!u->model_fetch) {
        return;
    }
    g_thread_join(u->model_fetch->thread);
    config_free(u->model_fetch->cfg_copy);
    if (u->model_fetch->models) {
        g_ptr_array_unref(u->model_fetch->models);
    }
    g_free(u->model_fetch->warning);
    g_free(u->model_fetch->error);
    g_free(u->model_fetch);
    u->model_fetch = NULL;
}

static bool gladius_model_matches(const LlmModelInfo *info, const char *q) {
    if (!q || !*q) {
        return true;
    }
    if (contains_ci(info->id, q)) {
        return true;
    }
    if (info->label && contains_ci(info->label, q)) {
        return true;
    }
    if (info->provider_name && contains_ci(info->provider_name, q)) {
        return true;
    }
    if (info->model_name && contains_ci(info->model_name, q)) {
        return true;
    }
    if (info->owned_by && contains_ci(info->owned_by, q)) {
        return true;
    }
    if (info->session_id && contains_ci(info->session_id, q)) {
        return true;
    }
    if (info->account_id && contains_ci(info->account_id, q)) {
        return true;
    }
    if (info->capabilities && contains_ci(info->capabilities, q)) {
        return true;
    }
    if (info->kind == LLM_MODEL_PREPARED &&
        (contains_ci("prepared", q) || contains_ci("zebench", q))) {
        return true;
    }
    if (info->kind == LLM_MODEL_FRONTIER && contains_ci("frontier", q)) {
        return true;
    }
    if (info->kind == LLM_MODEL_BATTLE && contains_ci("battle", q)) {
        return true;
    }
    if (info->kind == LLM_MODEL_DIRECT && contains_ci("direct", q)) {
        return true;
    }
    return false;
}

static bool gladius_model_allowed_for_slot(const LlmModelInfo *info, ModelSlot slot) {
    if (!info) {
        return true;
    }
    if (slot == MODEL_SLOT_MAIN) {
        return true;
    }
    // One-shot prepared chats are strictly single-session and cannot be saved to reusable roles.
    if (info->kind == LLM_MODEL_PREPARED) {
        return false;
    }
    if (slot == MODEL_SLOT_TITLE &&
        (info->kind == LLM_MODEL_FRONTIER || info->kind == LLM_MODEL_BATTLE)) {
        return false;
    }
    return true;
}

void rebuild_filtered_models(UI *u) {
    if (!u->filtered_models) {
        u->filtered_models = g_ptr_array_new_with_free_func(g_free);
    }
    g_ptr_array_set_size(u->filtered_models, 0);
    const char *q = u->model_filter ? u->model_filter->str : "";
    g_autoptr(GHashTable) seen = g_hash_table_new(g_str_hash, g_str_equal);
    ModelSlot slot = u->model_slot;
    const char *cur_slot_model = config_get_slot_model(u->config, slot);

    // Non-main slots can always be cleared back to inherit/default.
    if (slot != MODEL_SLOT_MAIN &&
        (!*q || contains_ci("inherit", q) || contains_ci("default", q) || contains_ci("auto", q))) {
        g_ptr_array_add(u->filtered_models, g_strdup("(inherit)"));
        g_hash_table_add(seen, u->filtered_models->pdata[u->filtered_models->len - 1]);
    }

    if (config_is_gladius(u->config)) {
        if (u->fetched_models && u->fetched_models->len > 0) {
            // Preserve curated Gladius order: prepared (ZeBench desc, Main only) -> modes -> direct.
            if (cur_slot_model && *cur_slot_model && contains_ci(cur_slot_model, q) &&
                (slot == MODEL_SLOT_MAIN || !config_is_oneshot_prepared(cur_slot_model))) {
                bool in_fetched = false;
                for (guint i = 0; i < u->fetched_models->len; i++) {
                    LlmModelInfo *info = u->fetched_models->pdata[i];
                    if (g_str_equal(info->id, cur_slot_model) &&
                        gladius_model_allowed_for_slot(info, slot)) {
                        in_fetched = true;
                        break;
                    }
                }
                if (!in_fetched && !g_hash_table_contains(seen, cur_slot_model)) {
                    g_ptr_array_add(u->filtered_models, g_strdup(cur_slot_model));
                    g_hash_table_add(seen, u->filtered_models->pdata[u->filtered_models->len - 1]);
                }
            }
            for (guint i = 0; i < u->fetched_models->len; i++) {
                LlmModelInfo *info = u->fetched_models->pdata[i];
                if (!gladius_model_allowed_for_slot(info, slot)) {
                    continue;
                }
                if (!g_hash_table_contains(seen, info->id) && gladius_model_matches(info, q)) {
                    g_ptr_array_add(u->filtered_models, g_strdup(info->id));
                    g_hash_table_add(seen, u->filtered_models->pdata[u->filtered_models->len - 1]);
                }
            }
        } else {
            static const char *const defaults_all[] = {"frontier", "battle:a", "battle:b", "max"};
            static const char *const defaults_title[] = {"max"};
            const char *const *defs =
                (slot == MODEL_SLOT_TITLE) ? defaults_title : defaults_all;
            size_t ndefs =
                (slot == MODEL_SLOT_TITLE) ? G_N_ELEMENTS(defaults_title) : G_N_ELEMENTS(defaults_all);
            if (cur_slot_model && *cur_slot_model && contains_ci(cur_slot_model, q) &&
                !g_hash_table_contains(seen, cur_slot_model)) {
                g_ptr_array_add(u->filtered_models, g_strdup(cur_slot_model));
                g_hash_table_add(seen, u->filtered_models->pdata[u->filtered_models->len - 1]);
            }
            for (size_t i = 0; i < ndefs; i++) {
                if (!g_hash_table_contains(seen, defs[i]) && contains_ci(defs[i], q)) {
                    g_ptr_array_add(u->filtered_models, g_strdup(defs[i]));
                    g_hash_table_add(seen, u->filtered_models->pdata[u->filtered_models->len - 1]);
                }
            }
            if (u->config->recent_models) {
                for (guint i = 0; i < u->config->recent_models->len; i++) {
                    const char *m = u->config->recent_models->pdata[i];
                    if (slot != MODEL_SLOT_MAIN && config_is_oneshot_prepared(m)) {
                        continue;
                    }
                    if (slot == MODEL_SLOT_TITLE &&
                        (g_ascii_strcasecmp(m, "frontier") == 0 ||
                         g_ascii_strncasecmp(m, "battle", 6) == 0)) {
                        continue;
                    }
                    if (!g_hash_table_contains(seen, m) && contains_ci(m, q)) {
                        g_ptr_array_add(u->filtered_models, g_strdup(m));
                        g_hash_table_add(seen,
                                         u->filtered_models->pdata[u->filtered_models->len - 1]);
                    }
                }
            }
        }
        u->picked = CLAMP(u->picked, 0, MAX(0, (int)u->filtered_models->len - 1));
        return;
    }

    if (cur_slot_model && *cur_slot_model && contains_ci(cur_slot_model, q) &&
        !g_hash_table_contains(seen, cur_slot_model)) {
        g_ptr_array_add(u->filtered_models, g_strdup(cur_slot_model));
        g_hash_table_add(seen, u->filtered_models->pdata[u->filtered_models->len - 1]);
    }
    if (u->config && u->config->model && *u->config->model &&
        !g_hash_table_contains(seen, u->config->model) && contains_ci(u->config->model, q)) {
        g_ptr_array_add(u->filtered_models, g_strdup(u->config->model));
        g_hash_table_add(seen, u->filtered_models->pdata[u->filtered_models->len - 1]);
    }
    if (u->config && u->config->recent_models) {
        for (guint i = 0; i < u->config->recent_models->len; i++) {
            const char *m = u->config->recent_models->pdata[i];
            if (!g_hash_table_contains(seen, m) && contains_ci(m, q)) {
                g_ptr_array_add(u->filtered_models, g_strdup(m));
                g_hash_table_add(seen, u->filtered_models->pdata[u->filtered_models->len - 1]);
            }
        }
    }
    if (u->fetched_models) {
        for (guint i = 0; i < u->fetched_models->len; i++) {
            LlmModelInfo *info = u->fetched_models->pdata[i];
            if (!g_hash_table_contains(seen, info->id) &&
                (contains_ci(info->id, q) || (info->label && contains_ci(info->label, q)))) {
                g_ptr_array_add(u->filtered_models, g_strdup(info->id));
                g_hash_table_add(seen, u->filtered_models->pdata[u->filtered_models->len - 1]);
            }
        }
    }
    u->picked = CLAMP(u->picked, 0, MAX(0, (int)u->filtered_models->len - 1));
}

static void start_model_fetch(UI *u, bool refresh) {
    model_fetch_close(u);
    if (!refresh) {
        g_clear_pointer(&u->fetched_models, g_ptr_array_unref);
    }
    g_clear_pointer(&u->model_fetch_error, g_free);
    if (!u->config ||
        (!config_is_gladius(u->config) && (!u->config->base_url || !*u->config->base_url))) {
        u->model_fetch_error =
            g_strdup("No provider configured. Run /connect first, or type a model ID.");
        return;
    }
    ModelFetchJob *job = g_new0(ModelFetchJob, 1);
    job->cfg_copy = config_clone_minimal(u->config);
    job->refresh = refresh;
    u->model_fetch = job;
    job->thread = g_thread_new("fetch-models", run_model_fetch, job);
}

static void prepare_on_line(const char *stream, const char *line, void *ud) {
    PrepareWork *pw = ud;
    (void)stream;
    if (!line) {
        return;
    }
    g_autofree char *clean = g_strstrip(g_strdup(line));
    if (!*clean) {
        return;
    }
    g_mutex_lock(&pw->lock);
    if (!pw->lines) {
        pw->lines = g_ptr_array_new_with_free_func(g_free);
    }
    if (pw->lines->len >= 40) {
        g_ptr_array_remove_index(pw->lines, 0);
    }
    g_ptr_array_add(pw->lines, g_strdup(clean));
    g_free(pw->status);
    pw->status = g_strdup(clean);
    g_mutex_unlock(&pw->lock);
}

static bool prepare_should_cancel(void *ud) {
    PrepareWork *pw = ud;
    return g_atomic_int_get(&pw->cancel) != 0;
}

static gpointer run_prepare_thread(gpointer data) {
    PrepareWork *pw = data;
    g_autofree char *job_id = NULL;
    g_autofree char *err = NULL;
    bool has_google_pw = false;
    bool started = pw->is_recycle
                       ? gladius_start_recycle(pw->cfg_copy, pw->account, pw->timeout_secs, &job_id,
                                               &has_google_pw, &err)
                       : gladius_start_prepare(pw->cfg_copy, pw->count, pw->parallel, pw->no_undo,
                                               pw->account, &job_id, &err);
    if (!started) {
        g_mutex_lock(&pw->lock);
        pw->error = g_strdup(err ? err
                                 : (pw->is_recycle ? "Failed to start gladius account recycle"
                                                   : "Failed to start gladius prepare"));
        pw->exit_code = -1;
        g_mutex_unlock(&pw->lock);
        g_atomic_int_set(&pw->finished, 1);
        return NULL;
    }
    g_mutex_lock(&pw->lock);
    pw->job_id = g_strdup(job_id);
    g_free(pw->status);
    if (pw->is_recycle) {
        pw->status = g_strdup_printf("Recycling account %s (%s · job %.8s)…",
                                     pw->account ? pw->account : "?",
                                     has_google_pw ? "headless auto-login" : "browser window",
                                     job_id);
    } else {
        pw->status = g_strdup_printf("Preparing %d frontier battle%s (job %.8s)…", pw->count,
                                     pw->count == 1 ? "" : "s", job_id);
    }
    g_mutex_unlock(&pw->lock);

    int exit_code = 0;
    g_autofree char *stream_err = NULL;
    bool ok = gladius_stream_job_events(pw->cfg_copy, job_id, prepare_on_line,
                                        prepare_should_cancel, pw, &exit_code, &stream_err);
    g_mutex_lock(&pw->lock);
    pw->exit_code = exit_code;
    if (!ok && !g_atomic_int_get(&pw->cancel)) {
        pw->error = g_strdup(stream_err ? stream_err
                                        : (pw->is_recycle ? "Recycle stream failed"
                                                          : "Prepare stream failed"));
    } else if (exit_code != 0 && !g_atomic_int_get(&pw->cancel)) {
        pw->error = g_strdup_printf("%s exited with code %d",
                                    pw->is_recycle ? "gladius account recycle" : "gladius prepare",
                                    exit_code);
    }
    g_mutex_unlock(&pw->lock);
    g_atomic_int_set(&pw->finished, 1);
    return NULL;
}

static void prepare_work_cancel(UI *u) {
    if (!u->prepare_work) {
        return;
    }
    g_atomic_int_set(&u->prepare_work->cancel, 1);
    const char *label = u->prepare_work->is_recycle ? "recycle" : "prepare";
    g_mutex_lock(&u->prepare_work->lock);
    g_autofree char *jid = g_strdup(u->prepare_work->job_id);
    g_free(u->prepare_work->status);
    u->prepare_work->status = g_strdup_printf("Cancelling %s job…", label);
    g_mutex_unlock(&u->prepare_work->lock);
    if (jid && *jid) {
        g_autofree char *cerr = NULL;
        gladius_cancel_job(u->prepare_work->cfg_copy, jid, &cerr);
    }
    g_free(u->prepare_status);
    u->prepare_status = g_strdup_printf("Cancelling %s job…", label);
    u->dirty = true;
}

void prepare_work_close(UI *u) {
    if (!u->prepare_work) {
        return;
    }
    PrepareWork *pw = u->prepare_work;
    g_atomic_int_set(&pw->cancel, 1);
    g_thread_join(pw->thread);
    g_mutex_clear(&pw->lock);
    config_free(pw->cfg_copy);
    g_free(pw->account);
    g_free(pw->job_id);
    g_free(pw->status);
    g_clear_pointer(&pw->lines, g_ptr_array_unref);
    g_free(pw->error);
    g_free(pw);
    u->prepare_work = NULL;
}

static ColoConfig *make_gladius_job_config(const ColoConfig *src) {
    ColoConfig *copy = config_clone_minimal(src);
    g_free(copy->provider_kind);
    copy->provider_kind = g_strdup("gladius");
    if (!config_is_gladius(src)) {
        g_free(copy->base_url);
        copy->base_url = g_strdup("");
        g_free(copy->api_key);
        copy->api_key = g_strdup("");
        copy->gladius_auto_start = true;
    }
    return copy;
}

static void start_prepare_work(UI *u, int count, int parallel, bool no_undo, const char *account) {
    if (u->prepare_work) {
        notice(u, "A Gladius background job is already running. Open /gladius or run /prepare cancel.");
        return;
    }
    PrepareWork *pw = g_new0(PrepareWork, 1);
    g_mutex_init(&pw->lock);
    pw->cfg_copy = make_gladius_job_config(u->config);
    pw->is_recycle = false;
    pw->count = CLAMP(count, 1, 20);
    pw->parallel = CLAMP(parallel, 1, 6);
    pw->no_undo = no_undo;
    pw->account = (account && *account) ? g_strdup(account) : NULL;
    pw->status = g_strdup_printf("Starting gladius prepare (%d)…", pw->count);
    pw->lines = g_ptr_array_new_with_free_func(g_free);

    g_free(u->prepare_status);
    u->prepare_status = g_strdup(pw->status);
    g_clear_pointer(&u->prepare_log, g_ptr_array_unref);
    u->prepare_log = g_ptr_array_new_with_free_func(g_free);

    u->prepare_work = pw;
    pw->thread = g_thread_new("gladius-prepare", run_prepare_thread, pw);
    u->dirty = true;
}

static void start_recycle_work(UI *u, const char *account, int timeout_secs) {
    if (u->prepare_work) {
        notice(u, "A Gladius background job is already running. Open /gladius or cancel it first.");
        return;
    }
    PrepareWork *pw = g_new0(PrepareWork, 1);
    g_mutex_init(&pw->lock);
    pw->cfg_copy = make_gladius_job_config(u->config);
    pw->is_recycle = true;
    pw->timeout_secs = timeout_secs;
    pw->account = g_strdup(account);
    pw->status = g_strdup_printf("Starting gladius account recycle (%s)…", account);
    pw->lines = g_ptr_array_new_with_free_func(g_free);

    g_free(u->prepare_status);
    u->prepare_status = g_strdup(pw->status);
    g_clear_pointer(&u->prepare_log, g_ptr_array_unref);
    u->prepare_log = g_ptr_array_new_with_free_func(g_free);

    u->prepare_work = pw;
    pw->thread = g_thread_new("gladius-recycle", run_prepare_thread, pw);
    u->dirty = true;
}

static gpointer run_gladius_info_thread(gpointer data) {
    GladiusInfoJob *job = data;
    job->status = gladius_get_status(job->cfg_copy);
    if (job->status && job->status->running) {
        gladius_fetch_accounts(job->cfg_copy, job->refresh_accounts, false, &job->accounts,
                               &job->error);
    } else if (job->status && job->status->error) {
        job->error = g_strdup(job->status->error);
    }
    g_atomic_int_set(&job->finished, 1);
    return NULL;
}

void gladius_info_close(UI *u) {
    if (!u->gladius_info_job) {
        return;
    }
    g_thread_join(u->gladius_info_job->thread);
    config_free(u->gladius_info_job->cfg_copy);
    gladius_status_free(u->gladius_info_job->status);
    g_clear_pointer(&u->gladius_info_job->accounts, g_ptr_array_unref);
    g_free(u->gladius_info_job->error);
    g_free(u->gladius_info_job);
    u->gladius_info_job = NULL;
}

struct UpdateWork {
    GThread *thread;
    GMutex lock;
    bool is_apply;
    bool manual;
    UpdateStatus *input_snap;
    UpdateStatus result;
    char *stage_dir;
    char *error;
    bool ok;
    volatile gint finished;
};

static gpointer tui_update_check_fn(gpointer data) {
    UpdateWork *w = data;
    g_autofree char *err = NULL;
    UpdateStatus st = {0};
    bool ok = updater_check_sync(&st, &err);
    g_mutex_lock(&w->lock);
    w->result = st;
    w->ok = ok;
    w->error = g_strdup(err);
    g_mutex_unlock(&w->lock);
    g_atomic_int_set(&w->finished, 1);
    return NULL;
}

static void tui_update_progress_cb(UpdateState state, int pct, const char *msg, void *ud) {
    UpdateWork *w = ud;
    g_mutex_lock(&w->lock);
    w->result.state = state;
    w->result.progress_pct = pct;
    g_free(w->result.message);
    w->result.message = g_strdup(msg ? msg : "");
    g_mutex_unlock(&w->lock);
}

static gpointer tui_update_apply_fn(gpointer data) {
    UpdateWork *w = data;
    g_autofree char *stage = NULL;
    g_autofree char *err = NULL;
    bool ok = updater_prepare_sync(w->input_snap, tui_update_progress_cb, w, &stage, &err);
    g_mutex_lock(&w->lock);
    w->ok = ok;
    w->stage_dir = g_strdup(stage);
    w->error = g_strdup(err);
    if (!ok) {
        w->result.state = UPDATE_ERROR;
        g_free(w->result.message);
        w->result.message = g_strdup(err ? err : "Update failed");
    } else {
        w->result.state = UPDATE_RESTARTING;
        w->result.progress_pct = 100;
        g_free(w->result.message);
        w->result.message = g_strdup("Restarting Colosseum…");
    }
    g_mutex_unlock(&w->lock);
    g_atomic_int_set(&w->finished, 1);
    return NULL;
}

void update_work_close(UI *u) {
    if (!u || !u->update_work) {
        return;
    }
    UpdateWork *w = u->update_work;
    u->update_work = NULL;
    if (w->thread) {
        g_thread_join(w->thread);
    }
    g_mutex_clear(&w->lock);
    update_status_free(w->input_snap);
    update_status_clear(&w->result);
    g_free(w->stage_dir);
    g_free(w->error);
    g_free(w);
}

void update_check_start(UI *u, bool manual) {
    if (!u || u->update_work) {
        return;
    }
    UpdateWork *w = g_new0(UpdateWork, 1);
    g_mutex_init(&w->lock);
    w->is_apply = false;
    w->manual = manual;
    if (manual) {
        update_status_clear(&u->update_status);
        u->update_status.current_version = g_strdup(COLOSSEUM_VERSION);
        u->update_status.state = UPDATE_CHECKING;
        g_clear_pointer(&u->rows, g_ptr_array_unref);
    }
    u->update_work = w;
    w->thread = g_thread_new("colo-tui-upd-chk", tui_update_check_fn, w);
    u->dirty = true;
}

void update_apply_start(UI *u) {
    if (!u || u->update_work) {
        return;
    }
    if (u->work) {
        notice(u, "Stop the active agent turn before updating.");
        return;
    }
    if (u->update_status.state != UPDATE_AVAILABLE || !u->update_status.asset_url ||
        !*u->update_status.asset_url) {
        notice(u, "No downloadable update available for this platform.");
        return;
    }
    UpdateWork *w = g_new0(UpdateWork, 1);
    g_mutex_init(&w->lock);
    w->is_apply = true;
    w->manual = true;
    w->input_snap = update_status_copy(&u->update_status);
    u->update_status.state = UPDATE_DOWNLOADING;
    u->update_status.progress_pct = 0;
    g_free(u->update_status.message);
    u->update_status.message = g_strdup("Starting download…");
    g_clear_pointer(&u->rows, g_ptr_array_unref);
    u->update_work = w;
    w->thread = g_thread_new("colo-tui-upd-app", tui_update_apply_fn, w);
    u->dirty = true;
}

static void start_gladius_info(UI *u, bool refresh_accounts) {
    gladius_info_close(u);
    g_clear_pointer(&u->gladius_info_error, g_free);
    GladiusInfoJob *job = g_new0(GladiusInfoJob, 1);
    job->cfg_copy = config_clone_minimal(u->config);
    g_free(job->cfg_copy->provider_kind);
    job->cfg_copy->provider_kind = g_strdup("gladius");
    if (!config_is_gladius(u->config)) {
        g_free(job->cfg_copy->base_url);
        job->cfg_copy->base_url = g_strdup("");
        g_free(job->cfg_copy->api_key);
        job->cfg_copy->api_key = g_strdup("");
        job->cfg_copy->gladius_auto_start = true;
    }
    job->refresh_accounts = refresh_accounts;
    u->gladius_info_job = job;
    job->thread = g_thread_new("gladius-info", run_gladius_info_thread, job);
    u->dirty = true;
}

static void ensure_gladius_provider_selected(UI *u, const char *model_if_empty) {
    if (!config_is_gladius(u->config)) {
        ProviderConfig *existing = NULL;
        for (guint i = 0; u->config->providers && i < u->config->providers->len; i++) {
            ProviderConfig *p = u->config->providers->pdata[i];
            if (p->kind && g_ascii_strcasecmp(p->kind, "gladius") == 0) {
                existing = p;
                break;
            }
        }
        if (existing) {
            config_select_provider(u->config, existing->id);
        } else {
            ProviderConfig *p = config_upsert_gladius(u->config, NULL, "Gladius", "", "",
                                                      model_if_empty ? model_if_empty : "frontier",
                                                      NULL, NULL, true);
            if (p) {
                config_select_provider(u->config, p->id);
            }
        }
    }
    if (model_if_empty && (!u->config->model || !*u->config->model)) {
        config_set_model(u->config, model_if_empty);
    }
    agent_clear_gladius_session(u->agent);
    agent_sync_profile(u->agent);
}

static void open_page(UI *u, Page page);

void work_tick(UI *u, gint64 now) {
    if (u->interrupt_until && now >= u->interrupt_until) {
        u->interrupt_until = 0;
        u->dirty = true;
    }
    if (u->title_work && g_atomic_int_get(&u->title_work->finished)) {
        finish_title_work(u);
        u->dirty = true;
    }
    if (u->update_work) {
        UpdateWork *uw = u->update_work;
        if (uw->is_apply) {
            bool prog_changed = false;
            g_mutex_lock(&uw->lock);
            if (uw->result.state != UPDATE_IDLE &&
                (u->update_status.state != uw->result.state ||
                 u->update_status.progress_pct != uw->result.progress_pct ||
                 g_strcmp0(u->update_status.message, uw->result.message) != 0)) {
                u->update_status.state = uw->result.state;
                u->update_status.progress_pct = uw->result.progress_pct;
                g_free(u->update_status.message);
                u->update_status.message = g_strdup(uw->result.message);
                prog_changed = true;
            }
            g_mutex_unlock(&uw->lock);
            if (prog_changed) {
                if (u->page == UPDATE) {
                    g_clear_pointer(&u->rows, g_ptr_array_unref);
                }
                u->dirty = true;
            }
        }
        if (g_atomic_int_get(&uw->finished)) {
            bool was_apply = uw->is_apply;
            bool was_manual = uw->manual;
            bool ok = uw->ok;
            g_autofree char *stage = g_steal_pointer(&uw->stage_dir);
            g_autofree char *uerr = g_steal_pointer(&uw->error);
            if (!was_apply) {
                UpdateStatus next = uw->result;
                uw->result = (UpdateStatus){0};
                update_work_close(u);
                bool was_dismissed = u->update_status.dismissed &&
                                     u->update_status.latest_version && next.latest_version &&
                                     g_str_equal(u->update_status.latest_version,
                                                 next.latest_version);
                update_status_clear(&u->update_status);
                u->update_status = next;
                u->update_status.dismissed = was_manual ? false : was_dismissed;
                if (u->page == UPDATE) {
                    g_clear_pointer(&u->rows, g_ptr_array_unref);
                } else if (!was_manual && u->update_status.state == UPDATE_AVAILABLE &&
                           !u->update_status.dismissed && !u->update_prompt_shown &&
                           u->page == CHAT && !u->work) {
                    u->update_prompt_shown = true;
                    open_page(u, UPDATE);
                }
                u->dirty = true;
            } else {
                update_work_close(u);
                if (ok && stage) {
                    updater_request_restart(stage, false, true);
                    u->update_restart_now = true;
                    u->quit = true;
                } else {
                    u->update_status.state = UPDATE_ERROR;
                    g_free(u->update_status.message);
                    u->update_status.message = g_strdup(uerr ? uerr : "Update failed");
                    g_clear_pointer(&u->rows, g_ptr_array_unref);
                }
                u->dirty = true;
            }
        }
    }
    if (u->model_fetch && g_atomic_int_get(&u->model_fetch->finished)) {
        g_thread_join(u->model_fetch->thread);
        if (u->model_fetch->models) {
            g_clear_pointer(&u->fetched_models, g_ptr_array_unref);
            u->fetched_models = g_steal_pointer(&u->model_fetch->models);
        }
        g_free(u->model_fetch_error);
        if (u->model_fetch->error && *u->model_fetch->error) {
            u->model_fetch_error = g_steal_pointer(&u->model_fetch->error);
        } else if (u->model_fetch->warning && *u->model_fetch->warning) {
            u->model_fetch_error = g_steal_pointer(&u->model_fetch->warning);
        } else {
            u->model_fetch_error = NULL;
        }
        g_free(u->model_fetch->warning);
        g_free(u->model_fetch->error);
        config_free(u->model_fetch->cfg_copy);
        g_free(u->model_fetch);
        u->model_fetch = NULL;
        rebuild_filtered_models(u);
        u->dirty = true;
    }

    if (u->gladius_info_job && g_atomic_int_get(&u->gladius_info_job->finished)) {
        g_thread_join(u->gladius_info_job->thread);
        gladius_status_free(u->gladius_status);
        u->gladius_status = g_steal_pointer(&u->gladius_info_job->status);
        g_clear_pointer(&u->gladius_accounts, g_ptr_array_unref);
        u->gladius_accounts = g_steal_pointer(&u->gladius_info_job->accounts);
        g_free(u->gladius_info_error);
        u->gladius_info_error = g_steal_pointer(&u->gladius_info_job->error);
        config_free(u->gladius_info_job->cfg_copy);
        g_free(u->gladius_info_job);
        u->gladius_info_job = NULL;
        if (u->page == GLADIUS) {
            g_clear_pointer(&u->rows, g_ptr_array_unref);
        }
        u->dirty = true;
    }

    if (u->prepare_work) {
        PrepareWork *pw = u->prepare_work;
        bool prep_changed = false;
        g_mutex_lock(&pw->lock);
        if (pw->status && g_strcmp0(u->prepare_status, pw->status) != 0) {
            g_free(u->prepare_status);
            u->prepare_status = g_strdup(pw->status);
            prep_changed = true;
        }
        if (pw->lines && (!u->prepare_log || u->prepare_log->len != pw->lines->len ||
                          (pw->lines->len > 0 &&
                           g_strcmp0(u->prepare_log->pdata[u->prepare_log->len - 1],
                                     pw->lines->pdata[pw->lines->len - 1]) != 0))) {
            g_clear_pointer(&u->prepare_log, g_ptr_array_unref);
            u->prepare_log = g_ptr_array_new_with_free_func(g_free);
            for (guint i = 0; i < pw->lines->len; i++) {
                g_ptr_array_add(u->prepare_log, g_strdup(pw->lines->pdata[i]));
            }
            prep_changed = true;
        }
        g_mutex_unlock(&pw->lock);
        if (prep_changed) {
            if (u->page == GLADIUS) {
                g_clear_pointer(&u->rows, g_ptr_array_unref);
            }
            u->dirty = true;
        }
        if (g_atomic_int_get(&pw->finished)) {
            g_thread_join(pw->thread);
            bool was_cancelled = g_atomic_int_get(&pw->cancel) != 0;
            bool was_recycle = pw->is_recycle;
            g_autofree char *acc_done = g_steal_pointer(&pw->account);
            g_autofree char *perr = g_steal_pointer(&pw->error);
            int pexit = pw->exit_code;
            g_mutex_clear(&pw->lock);
            config_free(pw->cfg_copy);
            g_free(pw->job_id);
            g_free(pw->status);
            g_clear_pointer(&pw->lines, g_ptr_array_unref);
            g_free(pw);
            u->prepare_work = NULL;

            g_free(u->prepare_status);
            if (was_recycle) {
                if (was_cancelled) {
                    u->prepare_status = g_strdup("Recycle cancelled.");
                    notice(u, "Gladius account recycle cancelled.");
                } else if (perr && *perr) {
                    u->prepare_status = g_strdup_printf("Recycle failed: %s", perr);
                    notice(u, u->prepare_status);
                } else {
                    if (u->agent && acc_done && !u->work && u->agent->gladius_account_id &&
                        g_str_equal(u->agent->gladius_account_id, acc_done)) {
                        agent_clear_gladius_session(u->agent);
                    } else if (u->work) {
                        u->pending_gladius_clear = true;
                    }
                    u->prepare_status = g_strdup_printf("Recycled account %s (exit %d).",
                                                        acc_done ? acc_done : "?", pexit);
                    g_autofree char *done_msg = g_strdup_printf(
                        "Account %s recycled & signed back in! Remote chats were reset — run "
                        "/prepare to stock fresh frontier models.",
                        acc_done ? acc_done : "?");
                    notice(u, done_msg);
                }
            } else if (was_cancelled) {
                u->prepare_status = g_strdup("Prepare cancelled.");
                notice(u, "Gladius prepare cancelled.");
            } else if (perr && *perr) {
                u->prepare_status = g_strdup_printf("Prepare failed: %s", perr);
                notice(u, u->prepare_status);
            } else {
                u->prepare_status = g_strdup_printf("Prepare finished (exit %d).", pexit);
                notice(u, "Gladius prepare finished! Open /model to see updated prepared chats.");
            }
            if (u->page == MODELS && config_is_gladius(u->config)) {
                start_model_fetch(u, true);
            } else if (u->page == GLADIUS) {
                g_clear_pointer(&u->rows, g_ptr_array_unref);
                start_gladius_info(u, was_recycle);
            }
            u->dirty = true;
        }
    }

    static gint64 last_sub_tick = 0;
    if (u->agent && g_atomic_int_get(&u->agent->swarm_seq) != u->seen_swarm_seq) {
        refresh_subagents(u);
        last_sub_tick = now;
        g_clear_pointer(&u->chat_rows, g_ptr_array_unref);
        if (u->page == SUBAGENTS) {
            g_clear_pointer(&u->rows, g_ptr_array_unref);
        }
        u->dirty = true;
    } else if (u->agent && agent_working_subagent_count(u->agent) > 0) {
        gint64 interval = u->motion ? 80000 : 500000;
        if (now - last_sub_tick >= interval) {
            last_sub_tick = now;
            if (u->viewing_subagent_name) {
                SubAgentChatView *cv = agent_snapshot_subagent_chat(
                    u->agent, u->session, u->viewing_subagent_name, u->viewing_subagent_round);
                g_clear_pointer(&u->subagent_chat, subagent_chat_view_free);
                u->subagent_chat = cv;
            }
            g_clear_pointer(&u->chat_rows, g_ptr_array_unref);
            if (u->page == SUBAGENTS) {
                g_clear_pointer(&u->rows, g_ptr_array_unref);
            }
            u->dirty = true;
        }
    }

    if (!u->work) {
        return;
    }

    bool need_refresh = false;
    bool stream_changed = false;
    bool todo_changed = false;
    bool reset_todo = false;
    g_mutex_lock(&u->work->lock);
    if (u->work->live_status && g_strcmp0(u->status, u->work->live_status)) {
        g_free(u->status);
        u->status = g_strdup(u->work->live_status);
        stream_changed = true;
    }
    if (g_strcmp0(u->live_say, u->work->live_say)) {
        g_free(u->live_say);
        u->live_say = g_strdup(u->work->live_say);
        stream_changed = true;
    }
    if (u->work->live_todo) {
        if (*u->work->live_todo) {
            if (g_strcmp0(u->todo, u->work->live_todo)) {
                ui_set_todo(u, u->work->live_todo);
                todo_changed = true;
            }
        } else {
            g_clear_pointer(&u->work->live_todo, g_free);
            reset_todo = true;
            todo_changed = true;
        }
    }
    if (g_strcmp0(u->live_reasoning, u->work->live_reasoning)) {
        g_free(u->live_reasoning);
        u->live_reasoning = g_strdup(u->work->live_reasoning);
        stream_changed = true;
    }
    if (u->work->step_dirty) {
        u->work->step_dirty = false;
        need_refresh = true;
    }
    g_mutex_unlock(&u->work->lock);

    if (need_refresh) {
        refresh(u);
    } else if (stream_changed || todo_changed) {
        if (reset_todo) {
            refresh_todo(u);
        }
        if (todo_changed && u->page == TODO) {
            g_clear_pointer(&u->rows, g_ptr_array_unref);
        }
        if (stream_changed) {
            g_clear_pointer(&u->chat_rows, g_ptr_array_unref);
        }
        u->dirty = true;
    }

    if (g_atomic_int_get(&u->work->finished)) {
        finish_work(u);
    }
}

void finish_work(UI *u) {
    TurnWork *work = u->work;
    if (!work) {
        return;
    }
    if (work->kind != WORK_LOCAL && !g_atomic_int_get(&work->finished)) {
        agent_cancel(u->agent);
    }
    g_thread_join(work->thread);
    if (u->pending_gladius_clear) {
        u->pending_gladius_clear = false;
        agent_clear_gladius_session(u->agent);
    }
    WorkKind kind = work->kind;
    int user_turn = work->user_turn;
    AgentOutcome outcome = work->outcome;
    g_autofree char *err = g_steal_pointer(&work->error);
    g_autofree char *summary = g_steal_pointer(&work->summary);
    bool stored = work->stored;

    g_mutex_clear(&work->lock);
    g_free(work->raw);
    g_free(work->ask_title);
    g_free(work->live_status);
    g_free(work->live_say);
    g_free(work->live_todo);
    g_free(work->live_reasoning);
    if (work->batch) {
        batch_free(work->batch);
    }
    g_free(work);
    u->work = NULL;
    u->interrupt_until = 0;

    g_clear_pointer(&u->live_say, g_free);
    g_clear_pointer(&u->live_reasoning, g_free);
    g_clear_pointer(&u->status, g_free);

    if (kind == WORK_LOCAL) {
        if (!stored) {
            notice(u, u->session->error);
        }
        u->fade_turn = u->session->last_turn;
        u->fade_start = g_get_monotonic_time();
    } else if (kind == WORK_COMPACT) {
        if (err) {
            notice(u, err);
        } else if (summary) {
            notice(u, summary);
        }
    } else {
        u->waiting_ask = (outcome == AGENT_WAITING_ASK);
        bool restored = false;
        if (kind == WORK_AGENT_USER &&
            (outcome == AGENT_CANCELLED || outcome == AGENT_ERROR) && user_turn > 0 &&
            u->session->last_turn == user_turn) {
            g_autofree char *prompt = NULL;
            g_autoptr(GPtrArray) entries = NULL;
            int removed = 0;
            if (session_undo_from_turn_ex(u->session, user_turn, &prompt, &entries, &removed,
                                          NULL)) {
                if (entries && entries->len > 0) {
                    int files_restored = 0;
                    undo_restore_entries_ex(u->session->path, entries, true, &files_restored);
                }
                agent_reset(u->agent);
                agent_rebuild_from_session(u->agent);
                if (prompt && *prompt) {
                    if (u->input->len > 0) {
                        g_string_prepend_c(u->input, '\n');
                        g_string_prepend(u->input, prompt);
                    } else {
                        g_string_assign(u->input, prompt);
                    }
                    u->cursor = u->input->len;
                    restored = true;
                }
            }
        }
        if (outcome == AGENT_CANCELLED) {
            notice(u, restored ? "Turn cancelled — prompt restored." : "Turn cancelled.");
        } else if (outcome == AGENT_ERROR && err) {
            notice(u, err);
        }
        u->fade_turn = 0;
    }
    refresh(u);
    if (u->agent && u->agent->gladius_config_dirty) {
        u->agent->gladius_config_dirty = false;
        config_save(u->config, NULL);
    }

    // Auto-dispatch grouped queued user messages if turn finished normally without &ask.
    bool ok_for_queue = (kind == WORK_LOCAL && stored) ||
                        (kind != WORK_LOCAL && outcome == AGENT_DONE && !u->question);
    if (!u->quit && ok_for_queue) {
        g_autofree char *next = agent_queue_pop_all(u->agent);
        if (next) {
            dispatch_user_message(u, next);
            return;
        }
    }

    // On Gladius, defer auto-titling until Turn 1 completes so we reuse the already-warm
    // Chromium browser on the same account with model `max` + autoDelete (0ms launch,
    // zero Turn 1 lock contention, never wastes prepared/frontier chats).
    if (!u->quit && kind == WORK_AGENT_USER && outcome == AGENT_DONE && !u->question &&
        config_is_gladius(u->config) && u->agent && u->agent->user_requests &&
        u->agent->user_requests->len > 0) {
        const char *first_prompt = u->agent->user_requests->pdata[0];
        maybe_start_auto_title(u, first_prompt, u->agent->gladius_account_id);
    }
}

static void reset_input(UI *u) {
    g_string_truncate(u->input, 0);
    if (u->pasted_chunks) {
        g_ptr_array_set_size(u->pasted_chunks, 0);
    }
    u->cursor = 0;
    u->selection = 0;
    u->mention_sel = 0;
    u->command_pressed = 0;
    u->dirty = true;
}

static void close_command_input(UI *u) {
    reset_input(u);
    if (u->draft) {
        g_string_assign(u->input, u->draft);
        u->cursor = u->draft_cursor;
        g_clear_pointer(&u->draft, g_free);
    }
}

static void open_connect_modal(UI *u, const ProviderConfig *edit) {
    g_free(u->connect_edit_id);
    u->connect_edit_id = edit ? g_strdup(edit->id) : NULL;
    g_string_assign(u->connect_fields[0], edit && edit->name ? edit->name : "");
    g_string_assign(u->connect_fields[1], edit && edit->base_url ? edit->base_url : "");
    g_string_assign(u->connect_fields[2], edit && edit->api_key ? edit->api_key : "");
    g_string_assign(u->connect_fields[3], edit && edit->user_agent ? edit->user_agent : "");
    for (int i = 0; i < 4; i++) {
        u->connect_cursor[i] = u->connect_fields[i]->len;
    }
    u->connect_focus = edit ? 1 : 0;
}

static void open_page(UI *u, Page page) {
    if (page == GLADIUS && !u->gladius_available) {
        return;
    }
    if (page == EFFORT && config_is_gladius(u->config)) {
        notice(u, "Reasoning effort is not configurable on Gladius (Arena.ai controls model reasoning).");
        return;
    }
    u->selected = (TextSelection){0};
    if (u->page == THEMES) {
        u->canvas.theme = u->saved_theme;
    }
    if (u->page == MODELS) {
        model_fetch_close(u);
    }
    u->pending_delete = 0;
    g_clear_pointer(&u->pending_delete_provider, g_free);
    u->prov_inline_edit = 0;
    u->picked = 0;
    g_clear_pointer(&u->sessions, g_ptr_array_unref);
    if (u->page == DIFF) {
        diff_close(&u->diff);
        g_clear_pointer(&u->diff_files, g_ptr_array_unref);
        g_clear_pointer(&u->diff_file, g_free);
    }
    u->page = page;
    u->modal_opened = page != CHAT ? g_get_monotonic_time() : 0;
    u->grabbing = false;
    if (page == DIFF) {
        diff_start(&u->diff, u->session->path);
    } else if (page == SESSIONS) {
        u->sessions = session_list(u->session);
        for (guint i = 0; i < u->sessions->len; i++) {
            SessionInfo *s = u->sessions->pdata[i];
            if (s->id == u->session->id) {
                u->picked = (int)i;
            }
        }
    } else if (page == THEMES) {
        u->picked = u->saved_theme;
    } else if (page == PROVIDERS) {
        ProviderConfig *act = config_active_provider(u->config);
        for (guint i = 0; u->config->providers && i < u->config->providers->len; i++) {
            if (u->config->providers->pdata[i] == act) {
                u->picked = (int)i;
                break;
            }
        }
    } else if (page == CONNECT) {
        // Default /connect opens blank to add a new provider (or edit active if invoked via /providers -> Edit).
        open_connect_modal(u, NULL);
    } else if (page == MODELS) {
        g_string_truncate(u->model_filter, 0);
        u->model_filter_cursor = 0;
        rebuild_filtered_models(u);
        start_model_fetch(u, false);
    } else if (page == GLADIUS) {
        start_gladius_info(u, false);
    } else if (page == EFFORT) {
        g_autoptr(GPtrArray) levels = llm_supported_effort_levels(u->config);
        u->picked = 0;
        for (int i = 0; levels && i < (int)levels->len; i++) {
            if (u->config && u->config->effort && g_str_equal(u->config->effort, levels->pdata[i])) {
                u->picked = i;
                break;
            }
        }
    } else if (page == SUBAGENTS) {
        u->subagent_detail_idx = -1;
        refresh_subagents(u);
    } else if (page == PACKS) {
        g_clear_pointer(&u->pack_detail_name, g_free);
    }
    u->scroll = 0;
    g_array_set_size(u->hits, 0);
    g_clear_pointer(&u->rows, g_ptr_array_unref);
    u->dirty = true;
}

static void complete_command(UI *u, const Command *cmd) {
    g_string_assign(u->input, cmd->name);
    if (cmd->arg) {
        g_string_append_c(u->input, ' ');
    }
    u->cursor = u->input->len;
    u->selection = 0;
    u->dirty = true;
}

static bool multi_question(UI *u) {
    const char *nl = strchr(u->question->body, '\n');
    return nl && nl - u->question->body >= 8 && !memcmp(nl - 8, " [multi]", 8);
}

static int option_count(UI *u) {
    int n = 0;
    for (const char *p = u->question->body; *p; p++) {
        n += *p == '\n';
    }
    return n;
}

static void answer(UI *u, bool dismiss) {
    g_auto(GStrv) lines = g_strsplit(u->question->body, "\n", -1);
    int options = (int)g_strv_length(lines) - 1;
    g_autoptr(GString) result = g_string_new(NULL);
    if (dismiss) {
        g_string_append(result, "dismissed");
    } else {
        bool custom = u->option == options;
        if (custom && (!u->editing_answer || !u->custom->len)) {
            u->editing_answer = true;
            return;
        }
        int choices = u->checked ? u->checked : custom ? 0 : 1 << u->option;
        for (int i = 0; i < options; i++) {
            if (choices & (1 << i)) {
                char *option = lines[i + 1];
                option[strcspn(option, "|")] = 0;
                g_string_append_printf(result, "%s%s", result->len ? ", " : "", g_strstrip(option));
            }
        }
        if (custom) {
            g_string_append_printf(result, "%s%s", result->len ? ", " : "", u->custom->str);
        }
    }
    g_autofree char *qtitle = g_strndup(u->question->body, strcspn(u->question->body, "\n"));
    if (!session_answer(u->session, u->question->id, result->str)) {
        notice(u, u->session->error);
    }
    refresh(u);
    if (u->waiting_ask && !u->question && config_is_connected(u->config)) {
        u->waiting_ask = false;
        start_agent_turn(u, WORK_AGENT_ASK, result->str, qtitle);
    }
}

static void choose_option(UI *u, int index) {
    u->option = index;
    u->editing_answer = index == option_count(u);
    if (!u->editing_answer) {
        if (multi_question(u)) {
            u->checked ^= 1 << index;
        } else {
            answer(u, false);
        }
    }
    u->dirty = true;
}

static void save_config_with_notice(UI *u, const char *ok_msg) {
    g_autoptr(GError) err = NULL;
    if (config_save(u->config, &err)) {
        notice(u, ok_msg);
    } else {
        notice(u, err ? err->message : "Could not save configuration.");
    }
}

static char *format_role_models_line(const ColoConfig *cfg) {
    if (!cfg) {
        return g_strdup("");
    }
    const char *me = cfg->model_explore ? cfg->model_explore : "";
    const char *mw = cfg->model_work ? cfg->model_work : "";
    const char *mr = cfg->model_review ? cfg->model_review : "";
    const char *mt = cfg->model_title ? cfg->model_title : "";
    if (!*me && !*mw && !*mr && !*mt) {
        return g_strdup("");
    }
    GString *s = g_string_new("Roles:     ");
    bool sep = false;
    if (*me) {
        g_string_append_printf(s, "%sexplore=%s", sep ? " · " : "", me);
        sep = true;
    }
    if (*mw) {
        g_string_append_printf(s, "%swork=%s", sep ? " · " : "", mw);
        sep = true;
    }
    if (*mr) {
        g_string_append_printf(s, "%sreview=%s", sep ? " · " : "", mr);
        sep = true;
    }
    if (*mt) {
        g_string_append_printf(s, "%stitle=%s", sep ? " · " : "", mt);
    }
    g_string_append_c(s, '\n');
    return g_string_free(s, false);
}

static void show_status_notice(UI *u) {
    const AgentStats *st = &u->agent->stats;
    int hit_pct = st->total_prompt_tokens > 0
                      ? (int)((st->total_cached_tokens * 100) / st->total_prompt_tokens)
                      : 0;
    ProviderConfig *prov = config_active_provider(u->config);
    g_autofree char *roles_line = format_role_models_line(u->config);
    if (config_is_gladius(u->config)) {
        const char *endpoint = (u->config->base_url && *u->config->base_url)
                                   ? u->config->base_url
                                   : "managed local gladius serve";
        g_autofree char *arena_line = NULL;
        if (!u->work && u->agent->gladius_session_id && *u->agent->gladius_session_id) {
            g_autofree char *zb =
                u->agent->gladius_zebench_score >= 0.0
                    ? g_strdup_printf(" · ZeBench %.2f", u->agent->gladius_zebench_score)
                    : g_strdup("");
            g_autofree char *qt =
                u->agent->gladius_quota_pct >= 0.0
                    ? g_strdup_printf(" · quota %.0f%%", u->agent->gladius_quota_pct)
                    : g_strdup("");
            arena_line = g_strdup_printf(
                "%.8s… · acct=%s · %s%s%s%s%s · undo=%s", u->agent->gladius_session_id,
                u->agent->gladius_account_id ? u->agent->gladius_account_id : "auto",
                u->agent->gladius_mode ? u->agent->gladius_mode : "direct",
                u->agent->gladius_channel ? ":" : "",
                u->agent->gladius_channel ? u->agent->gladius_channel : "", zb, qt,
                u->agent->gladius_undone_once ? "used (1-step)" : "ready (1-step)");
        } else {
            arena_line = g_strdup("none yet (starts on next prompt)");
        }
        const char *title_mod = (u->config->model_title && *u->config->model_title)
                                    ? u->config->model_title
                                    : "max";
        g_autofree char *title_str =
            u->config->auto_title ? g_strdup_printf("on (via %s, post-turn)", title_mod)
                                  : g_strdup("off");
        g_autofree char *msg = g_strdup_printf(
            "Session status (Gladius Native API)\n"
            "Provider:  %s (%s)\n"
            "Model:     %s   Account: %s\n"
            "%s"
            "Arena:     %s\n"
            "Reasoning: display=%s   &memo=on (forced)   Auto-title: %s\n"
            "Epoch:     %d (compactions: %d, steps: %d)\n"
            "Tokens:    ~in %" G_GINT64_FORMAT " · ~out %" G_GINT64_FORMAT "\n"
            "Workspace: %s",
            prov ? prov->name : "Gladius", endpoint,
            *u->config->model ? u->config->model : "frontier",
            (u->config->gladius_account && *u->config->gladius_account) ? u->config->gladius_account
                                                                        : "auto (round-robin)",
            roles_line, arena_line, u->config->show_reasoning ? "on" : "hidden", title_str, st->epoch,
            st->compactions, st->steps, st->total_prompt_tokens, st->total_completion_tokens,
            u->session->path);
        notice(u, msg);
        return;
    }
    const char *api_lbl = config_is_anthropic(u->config)
                              ? "Anthropic Messages API"
                              : (config_is_google(u->config) ? "Google Gemini API"
                                                             : "OpenAI-compatible");
    bool cw_auto = true;
    int eff_cw = llm_effective_context_window(u->config, &cw_auto);
    int ctx_pct = (eff_cw > 0 && st->last_prompt_tokens > 0)
                      ? (int)MIN(100, ((gint64)st->last_prompt_tokens * 100) / eff_cw)
                      : 0;
    const char *eff_ua = config_effective_user_agent(u->config);
    g_autofree char *ua_line =
        (eff_ua && *eff_ua) ? g_strdup_printf("User-Agent: %s\n", eff_ua) : g_strdup("");
    g_autofree char *msg = g_strdup_printf(
        "Session status (%s)\n"
        "Provider:  %s (%s)\n"
        "Model:     %s   Effort: %s\n"
        "Context:   %d tokens (%s, auto-compact @ 85%% · last prompt: %d / %d%%)\n"
        "%s"
        "%s"
        "Reasoning: display=%s   &memo=%s   Auto-title: %s\n"
        "Epoch:     %d (compactions: %d, steps: %d)\n"
        "Tokens:    in %" G_GINT64_FORMAT " · out %" G_GINT64_FORMAT " · cached %" G_GINT64_FORMAT
        " (%d%%)\n"
        "Workspace: %s",
        api_lbl, prov ? prov->name : "(none — run /connect)",
        *u->config->base_url ? u->config->base_url : "not connected",
        *u->config->model ? u->config->model : "(not set — run /model)", u->config->effort, eff_cw,
        cw_auto ? "auto" : "manual", st->last_prompt_tokens, ctx_pct, ua_line, roles_line,
        u->config->show_reasoning ? "on" : "hidden",
        u->config->memo_protocol ? "on" : "off", u->config->auto_title ? "on" : "off",
        st->epoch, st->compactions, st->steps, st->total_prompt_tokens, st->total_completion_tokens,
        st->total_cached_tokens, hit_pct, u->session->path);
    notice(u, msg);
}

static char *expand_pasted_chunks(UI *u, const char *raw) {
    if (!u->pasted_chunks || !u->pasted_chunks->len) {
        return g_strdup(raw);
    }
    char *cur = g_strdup(raw);
    for (guint i = 0; i < u->pasted_chunks->len; i++) {
        PastedChunk *ch = u->pasted_chunks->pdata[i];
        const char *hit = strstr(cur, ch->token);
        if (!hit) {
            continue;
        }
        GString *next = g_string_new(NULL);
        g_string_append_len(next, cur, (gssize)(hit - cur));
        g_string_append(next, ch->text);
        g_string_append(next, hit + strlen(ch->token));
        g_free(cur);
        cur = g_string_free(next, false);
    }
    return cur;
}

static void run_slash_string(UI *u, const char *cmd_str) {
    g_string_assign(u->input, cmd_str);
    u->cursor = u->input->len;
    u->selection = 0;
    submit(u);
}

static bool dispatch_user_message(UI *u, const char *s) {
    g_clear_pointer(&u->redo_entries, g_ptr_array_unref);
    g_clear_pointer(&u->redo_prompt, g_free);
    if (*s == '&') {
        open_page(u, CHAT);
        start_local_turn(u, s);
        return true;
    }
    if (!config_is_connected(u->config)) {
        if (u->input->len == 0 && s && *s) {
            g_string_assign(u->input, s);
            u->cursor = u->input->len;
        }
        open_page(u, CONNECT);
        return false;
    }
    open_page(u, CHAT);
    // Keep @file tags in the stored/displayed turn; the model gets normalized paths only.
    g_autofree char *normalized = normalize_mentions_for_model(u, s);
    if (!session_note_ex(u->session, s, normalized)) {
        notice(u, u->session->error);
        refresh(u);
        return false;
    }
    refresh(u);
    if (config_is_gladius(u->config)) {
        if (u->title_work) {
            g_atomic_int_set(&u->title_work->cancel, 1);
        }
    } else {
        maybe_start_auto_title(u, normalized, NULL);
    }
    start_agent_turn(u, WORK_AGENT_USER, normalized, NULL);
    return true;
}

void submit(UI *u) {
    int previous_session = u->session->id;
    int matches[MAX_PALETTE_MATCHES], count = palette(u, matches);
    if (count) {
        const Command *cmd = &commands[matches[MIN(u->selection, count - 1)]];
        complete_command(u, cmd);
        if (cmd->arg) {
            return;
        }
    } else if (mention_candidates(u) > 0) {
        apply_mention(u, u->mention_sel);
        return;
    }

    g_autofree char *expanded = expand_pasted_chunks(u, u->input->str);
    const char *s = expanded;
    if (!strcmp(s, "/quit") || !strcmp(s, "/exit") || !strcmp(s, "exit")) {
        u->quit = true;
        return;
    }
    if (!*s) {
        return;
    }
    if (*s != '/' &&
        (!u->history->len || strcmp(s, u->history->pdata[u->history->len - 1]))) {
        if (u->history->len >= 100) {
            g_ptr_array_remove_index(u->history, 0);
        }
        g_ptr_array_add(u->history, g_strdup(s));
    }
    u->history_index = (int)u->history->len;
    g_clear_pointer(&u->history_draft, g_free);
    notice(u, NULL);

    // Queue non-slash messages while a turn is running; multiple messages group into one!
    if (u->work && *s != '/') {
        g_autofree char *queued = *s == '&' ? NULL : normalize_mentions_for_model(u, s);
        agent_queue_push_ex(u->agent, s, queued ? queued : s);
        guint qlen = agent_queue_len(u->agent);
        if (qlen > 1) {
            u->copy_message = "Added to queued message (grouped)";
            u->copied_until = g_get_monotonic_time() + 1800000;
        }
        reset_input(u);
        u->dirty = true;
        return;
    }

    if (*s != '/') {
        u->chat_scroll = 0;
        u->anchor_turn = 0;
        u->anchor_cmd = 0;
        if (!dispatch_user_message(u, s)) {
            return;
        }
    } else {
        g_autofree char *copy = g_strdup(s);
        char *arg = strchr(copy, ' ');
        if (arg) {
            *arg++ = 0;
            arg = g_strstrip(arg);
        }
        if (!strcmp(copy, "/providers") || !strcmp(copy, "/provider")) {
            if (arg && *arg) {
                if (u->work) {
                    notice(u, "Stop the current turn before switching providers.");
                    close_command_input(u);
                    return;
                }
                ProviderConfig *found = NULL;
                for (guint i = 0; u->config->providers && i < u->config->providers->len; i++) {
                    ProviderConfig *p = u->config->providers->pdata[i];
                    if (g_ascii_strcasecmp(p->id, arg) == 0 ||
                        g_ascii_strcasecmp(p->name, arg) == 0) {
                        found = p;
                        break;
                    }
                }
                if (found && config_select_provider(u->config, found->id)) {
                    agent_clear_gladius_session(u->agent);
                    agent_sync_profile(u->agent);
                    g_autofree char *ok =
                        g_strdup_printf("Active provider: %s (%s)", found->name,
                                        *found->model ? found->model : "pick model with /model");
                    save_config_with_notice(u, ok);
                    if (!*found->model) {
                        open_page(u, MODELS);
                    }
                } else {
                    notice(u, "Provider not found. Run /providers to list or /connect to add one.");
                }
            } else {
                open_page(u, PROVIDERS);
            }
        } else if (!strcmp(copy, "/gladius")) {
            g_autoptr(GPtrArray) toks = (arg && *arg) ? tools_tokenize(arg) : NULL;
            const char *sub = (toks && toks->len >= 1) ? toks->pdata[0] : "";
            bool explicit_connect =
                g_ascii_strcasecmp(sub, "connect") == 0 && toks && toks->len >= 2;
            if (!u->gladius_available && !explicit_connect) {
                notice(u, "Unknown command or missing argument. Type / to browse commands.");
            } else if (!arg || !*arg || g_ascii_strcasecmp(arg, "status") == 0) {
                open_page(u, GLADIUS);
            } else {
                if (g_ascii_strcasecmp(sub, "connect") == 0) {
                    if (u->work) {
                        notice(u, "Stop the current turn before changing Gladius settings.");
                        close_command_input(u);
                        return;
                    }
                    const char *url = toks->len >= 2 ? toks->pdata[1] : "";
                    const char *tok = toks->len >= 3 ? toks->pdata[2] : "";
                    bool auto_start = (*url == '\0');
                    ProviderConfig *p = config_upsert_gladius(u->config, NULL, "Gladius", url, tok,
                                                              "", NULL, NULL, auto_start);
                    if (p) {
                        u->gladius_available = true;
                        config_select_provider(u->config, p->id);
                        agent_clear_gladius_session(u->agent);
                        agent_sync_profile(u->agent);
                        g_autofree char *ok = g_strdup_printf(
                            "Connected Gladius (%s · &memo forced ON)",
                            auto_start ? "auto-managed local gladius serve" : p->base_url);
                        save_config_with_notice(u, ok);
                        open_page(u, MODELS);
                    }
                } else if (g_ascii_strcasecmp(sub, "accounts") == 0) {
                    bool refresh_acc = toks->len >= 2 &&
                                       (g_ascii_strcasecmp(toks->pdata[1], "refresh") == 0 ||
                                        g_ascii_strcasecmp(toks->pdata[1], "--refresh") == 0);
                    open_page(u, GLADIUS);
                    if (refresh_acc) {
                        start_gladius_info(u, true);
                    }
                } else if (g_ascii_strcasecmp(sub, "frontier") == 0) {
                    if (u->work) {
                        notice(u, "Stop the current turn first.");
                    } else {
                        ensure_gladius_provider_selected(u, NULL);
                        config_set_model(u->config, "frontier");
                        agent_clear_gladius_session(u->agent);
                        agent_sync_profile(u->agent);
                        save_config_with_notice(
                            u, "Gladius model set to frontier (claims best ZeBench prepared, "
                               "falls back to single-channel battle)");
                    }
                } else if (g_ascii_strcasecmp(sub, "battle") == 0) {
                    if (u->work) {
                        notice(u, "Stop the current turn first.");
                    } else {
                        const char *ch = (toks->len >= 2 &&
                                          g_ascii_strcasecmp(toks->pdata[1], "b") == 0)
                                             ? "b"
                                             : "a";
                        g_autofree char *mod = g_strdup_printf("battle:%s", ch);
                        ensure_gladius_provider_selected(u, NULL);
                        config_set_model(u->config, mod);
                        agent_clear_gladius_session(u->agent);
                        agent_sync_profile(u->agent);
                        g_autofree char *ok = g_strdup_printf(
                            "Gladius single-channel battle enabled (%s · keeps channel %s only)",
                            mod, g_ascii_strcasecmp(ch, "b") == 0 ? "B" : "A");
                        save_config_with_notice(u, ok);
                    }
                } else if (g_ascii_strcasecmp(sub, "account") == 0 && toks->len >= 2) {
                    if (u->work) {
                        notice(u, "Stop the current turn first.");
                    } else {
                        const char *acc = toks->pdata[1];
                        bool is_auto = g_ascii_strcasecmp(acc, "auto") == 0 ||
                                       g_ascii_strcasecmp(acc, "none") == 0 ||
                                       g_ascii_strcasecmp(acc, "clear") == 0;
                        ensure_gladius_provider_selected(u, "frontier");
                        config_set_gladius_account(u->config, is_auto ? "" : acc);
                        agent_clear_gladius_session(u->agent);
                        g_autofree char *ok = g_strdup_printf(
                            "Gladius account routing: %s", is_auto ? "auto (round-robin)" : acc);
                        save_config_with_notice(u, ok);
                    }
                } else if (g_ascii_strcasecmp(sub, "bin") == 0 && toks->len >= 2) {
                    if (u->work) {
                        notice(u, "Stop the current turn first.");
                    } else {
                        const char *bin = toks->pdata[1];
                        ensure_gladius_provider_selected(u, "frontier");
                        config_set_gladius_bin(u->config, bin);
                        g_autofree char *ok = g_strdup_printf("Gladius binary path: %s", bin);
                        save_config_with_notice(u, ok);
                    }
                } else if (g_ascii_strcasecmp(sub, "stop") == 0) {
                    if (u->work) {
                        notice(u, "Stop the current turn first.");
                    } else {
                        gladius_shutdown();
                        agent_clear_gladius_session(u->agent);
                        notice(u, "Stopped Colosseum-managed Gladius server.");
                    }
                } else {
                    notice(u, "Usage: /gladius [connect [url] [token] | status | accounts "
                              "[refresh] | frontier | battle [a|b] | account <id|auto> | bin "
                              "<path> | stop]");
                }
            }
        } else if (!strcmp(copy, "/prepare") && !u->gladius_available) {
            notice(u, "Unknown command or missing argument. Type / to browse commands.");
        } else if (!strcmp(copy, "/prepare")) {
            int count = 1;
            int parallel = 1;
            bool no_undo = false;
            g_autofree char *acc = NULL;
            bool want_cancel = false;
            bool bad_arg = false;
            if (arg && *arg) {
                g_autoptr(GPtrArray) toks = tools_tokenize(arg);
                for (guint i = 0; i < toks->len; i++) {
                    const char *t = toks->pdata[i];
                    if (g_ascii_strcasecmp(t, "cancel") == 0 ||
                        g_ascii_strcasecmp(t, "stop") == 0) {
                        want_cancel = true;
                    } else if (g_str_equal(t, "--no-undo")) {
                        no_undo = true;
                    } else if ((g_str_equal(t, "--parallel") || g_str_equal(t, "-p")) &&
                               i + 1 < toks->len) {
                        parallel = atoi(toks->pdata[++i]);
                    } else if ((g_str_equal(t, "--account") || g_str_equal(t, "-a")) &&
                               i + 1 < toks->len) {
                        g_free(acc);
                        acc = g_strdup(toks->pdata[++i]);
                    } else if (g_ascii_isdigit(*t)) {
                        count = atoi(t);
                    } else {
                        bad_arg = true;
                    }
                }
            }
            if (bad_arg || count < 1) {
                notice(u, "Usage: /prepare [count] [--parallel N] [--no-undo] [--account ID] | "
                          "/prepare cancel");
            } else if (want_cancel) {
                if (u->prepare_work) {
                    prepare_work_cancel(u);
                    notice(u, "Cancelling running Gladius prepare job…");
                } else {
                    notice(u, "No /prepare job is currently running.");
                }
            } else if (u->prepare_work) {
                notice(u, "A /prepare job is already running. Open /gladius or run /prepare cancel.");
            } else {
                start_prepare_work(u, count, parallel, no_undo, acc);
                g_autofree char *msg = g_strdup_printf(
                    "Started gladius prepare (count=%d%s). Open /gladius for live progress or "
                    "/prepare cancel.",
                    count, no_undo ? ", --no-undo" : "");
                notice(u, msg);
            }
        } else if (!strcmp(copy, "/prepared") && !u->gladius_available) {
            notice(u, "Unknown command or missing argument. Type / to browse commands.");
        } else if (!strcmp(copy, "/prepared")) {
            if (!arg || !*arg) {
                if (config_is_gladius(u->config)) {
                    open_page(u, MODELS);
                } else if (u->work) {
                    notice(u, "Stop the current turn first.");
                } else {
                    ensure_gladius_provider_selected(u, "frontier");
                    save_config_with_notice(u, "Switched to Gladius — showing prepared chats.");
                    open_page(u, MODELS);
                }
            } else {
                g_autoptr(GPtrArray) toks = tools_tokenize(arg);
                const char *sub = toks->len >= 1 ? toks->pdata[0] : "";
                if (g_ascii_strcasecmp(sub, "prune") == 0) {
                    int pruned = 0;
                    g_autofree char *err = NULL;
                    if (gladius_prune_prepared(u->config, &pruned, &err)) {
                        g_autofree char *msg = g_strdup_printf(
                            "Pruned %d used prepared chat%s.", pruned, pruned == 1 ? "" : "s");
                        notice(u, msg);
                    } else {
                        notice(u, err ? err : "Failed to prune prepared chats.");
                    }
                } else if ((g_ascii_strcasecmp(sub, "remove") == 0 ||
                            g_ascii_strcasecmp(sub, "rm") == 0) &&
                           toks->len >= 2) {
                    const char *sid = toks->pdata[1];
                    bool keep_remote = toks->len >= 3 &&
                                       (g_ascii_strcasecmp(toks->pdata[2], "keep") == 0 ||
                                        g_ascii_strcasecmp(toks->pdata[2], "--keep-remote") == 0);
                    int removed = 0;
                    g_autofree char *err = NULL;
                    if (gladius_remove_prepared(u->config, sid, keep_remote, &removed, &err)) {
                        g_autofree char *msg = g_strdup_printf(
                            "Removed %d prepared entry for %s%s.", removed, sid,
                            keep_remote ? " (kept remote)" : "");
                        notice(u, msg);
                    } else {
                        notice(u, err ? err : "Failed to remove prepared chat.");
                    }
                } else if (g_ascii_strcasecmp(sub, "all") == 0 ||
                           g_ascii_strcasecmp(sub, "list") == 0) {
                    bool inc_all = g_ascii_strcasecmp(sub, "all") == 0;
                    g_autoptr(GPtrArray) list = NULL;
                    g_autofree char *err = NULL;
                    if (!gladius_fetch_prepared(u->config, inc_all, &list, &err)) {
                        notice(u, err ? err : "Failed to load prepared chats.");
                    } else if (!list || list->len == 0) {
                        notice(u, "No prepared frontier chats found. Run /prepare to create one.");
                    } else {
                        GString *out = g_string_new("Prepared frontier chats (sorted by ZeBench):\n");
                        for (guint i = 0; i < list->len && i < 16; i++) {
                            const LlmModelInfo *m = list->pdata[i];
                            g_autofree char *zb =
                                m->zebench_score >= 0.0
                                    ? g_strdup_printf("ZB %.2f", m->zebench_score)
                                    : g_strdup("ZB —");
                            g_string_append_printf(
                                out, "  [%s] %s  (%s · %.8s · acct=%s%s)\n",
                                m->channel ? m->channel : "?", m->label ? m->label : m->id, zb,
                                m->session_id ? m->session_id : "?",
                                m->account_id ? m->account_id : "default",
                                m->used ? " · USED" : "");
                        }
                        if (list->len > 16) {
                            g_string_append_printf(out, "  … and %u more (open /model to browse)",
                                                   list->len - 16);
                        }
                        notice(u, out->str);
                        g_string_free(out, true);
                    }
                } else {
                    notice(u, "Usage: /prepared [all | list | prune | remove <session-id> [keep]]");
                }
            }
        } else if (!strcmp(copy, "/recycle") && !u->gladius_available) {
            notice(u, "Unknown command or missing argument. Type / to browse commands.");
        } else if (!strcmp(copy, "/recycle")) {
            g_autofree char *acc = NULL;
            bool confirmed = false;
            bool want_cancel = false;
            bool bad_arg = false;
            int timeout_secs = 0;
            if (arg && *arg) {
                g_autoptr(GPtrArray) toks = tools_tokenize(arg);
                for (guint i = 0; i < toks->len; i++) {
                    const char *t = toks->pdata[i];
                    if (g_ascii_strcasecmp(t, "cancel") == 0 ||
                        g_ascii_strcasecmp(t, "stop") == 0) {
                        want_cancel = true;
                    } else if (g_str_equal(t, "--yes") || g_str_equal(t, "-y") ||
                               g_ascii_strcasecmp(t, "yes") == 0) {
                        confirmed = true;
                    } else if (g_str_equal(t, "--timeout") && i + 1 < toks->len) {
                        timeout_secs = atoi(toks->pdata[++i]);
                    } else if (t[0] != '-' && !acc) {
                        acc = g_strdup(t);
                    } else {
                        bad_arg = true;
                    }
                }
            }
            if (bad_arg) {
                notice(u, "Usage: /recycle [account_id] [--yes] [--timeout N] | /recycle cancel");
            } else if (want_cancel) {
                if (u->prepare_work && u->prepare_work->is_recycle) {
                    prepare_work_cancel(u);
                    notice(u, "Cancelling running Gladius recycle job…");
                } else {
                    notice(u, "No /recycle job is currently running.");
                }
            } else {
                ColoConfig *gcfg = make_gladius_job_config(u->config);
                if (!acc && u->config->gladius_account && *u->config->gladius_account) {
                    acc = g_strdup(u->config->gladius_account);
                }
                if (!acc) {
                    g_autoptr(GPtrArray) accs = NULL;
                    g_autofree char *aerr = NULL;
                    if (!gladius_fetch_accounts(gcfg, false, false, &accs, &aerr)) {
                        notice(u, aerr ? aerr : "Could not load Gladius accounts.");
                    } else if (!accs || accs->len == 0) {
                        notice(u, "No Gladius accounts found. Run `gladius account add --login`.");
                    } else if (accs->len == 1) {
                        GladiusAccountInfo *only = accs->pdata[0];
                        acc = g_strdup(only->id);
                    } else {
                        GString *ids = g_string_new("Specify an account ID: /recycle <id> [--yes]\nAccounts: ");
                        for (guint i = 0; i < accs->len; i++) {
                            GladiusAccountInfo *a = accs->pdata[i];
                            g_string_append_printf(ids, "%s%s%s%s", i ? ", " : "",
                                                   a->id ? a->id : "?",
                                                   (a->identity && *a->identity) ? " (" : "",
                                                   (a->identity && *a->identity) ? a->identity : "");
                            if (a->identity && *a->identity) {
                                g_string_append_c(ids, ')');
                            }
                        }
                        notice(u, ids->str);
                        g_string_free(ids, true);
                    }
                }
                if (acc) {
                    if (!confirmed) {
                        GladiusRecyclePreview *prev = NULL;
                        g_autofree char *perr = NULL;
                        if (!gladius_recycle_preview(gcfg, acc, &prev, &perr)) {
                            notice(u, perr ? perr : "Failed to preview account recycle.");
                        } else {
                            g_autofree char *msg = g_strdup_printf(
                                "Recycle preview for %s%s%s%s:\n"
                                "  Deletes Arena account & ALL remote chats (%d local session%s, "
                                "%d prepared label%s), then re-signs in (%s).\n"
                                "  To execute: /recycle %s --yes",
                                prev->id, prev->identity ? " (" : "",
                                prev->identity ? prev->identity : "", prev->identity ? ")" : "",
                                prev->local_sessions, prev->local_sessions == 1 ? "" : "s",
                                prev->local_prepared_labels,
                                prev->local_prepared_labels == 1 ? "" : "s",
                                prev->has_google_password
                                    ? "headless via google-password.txt"
                                    : "visible browser window for Google sign-in",
                                prev->id);
                            notice(u, msg);
                            gladius_recycle_preview_free(prev);
                        }
                    } else if (u->work) {
                        notice(u, "Wait for the active turn to finish before running /recycle.");
                    } else if (u->prepare_work) {
                        notice(u, "A Gladius background job is already running. Open /gladius or cancel it first.");
                    } else {
                        start_recycle_work(u, acc, timeout_secs);
                        g_autofree char *msg = g_strdup_printf(
                            "Started account recycle for %s (closes pooled browsers, wipes remote "
                            "chats, re-signs in). Open /gladius for live progress.",
                            acc);
                        notice(u, msg);
                    }
                }
                config_free(gcfg);
            }
        } else if (!strcmp(copy, "/connect")) {
            if (arg && *arg) {
                if (u->work) {
                    notice(u, "Stop the current turn before connecting a provider.");
                    close_command_input(u);
                    return;
                }
                g_autoptr(GPtrArray) toks = tools_tokenize(arg);
                const char *url = toks->len >= 1 ? toks->pdata[0] : "";
                const char *key = toks->len >= 2 ? toks->pdata[1] : "";
                const char *mod = toks->len >= 3 ? toks->pdata[2] : "";
                if (g_ascii_strcasecmp(url, "gladius") == 0 &&
                    (u->gladius_available || toks->len >= 2)) {
                    const char *gurl = toks->len >= 2 ? toks->pdata[1] : "";
                    const char *gtok = toks->len >= 3 ? toks->pdata[2] : "";
                    bool auto_start = (*gurl == '\0');
                    ProviderConfig *p = config_upsert_gladius(u->config, NULL, "Gladius", gurl,
                                                              gtok, "", NULL, NULL, auto_start);
                    if (p) {
                        u->gladius_available = true;
                        config_select_provider(u->config, p->id);
                        agent_clear_gladius_session(u->agent);
                        agent_sync_profile(u->agent);
                        save_config_with_notice(
                            u, "Connected Gladius (Arena.ai native API · &memo forced ON)");
                        open_page(u, MODELS);
                    }
                } else {
                    const char *resolved_url = url;
                    const char *resolved_name = NULL;
                    if (g_ascii_strcasecmp(url, "openai") == 0) {
                        resolved_url = "https://api.openai.com/v1";
                        resolved_name = "OpenAI";
                    } else if (g_ascii_strcasecmp(url, "anthropic") == 0) {
                        resolved_url = "https://api.anthropic.com/v1";
                        resolved_name = "Anthropic";
                    } else if (g_ascii_strcasecmp(url, "google") == 0 ||
                               g_ascii_strcasecmp(url, "gemini") == 0) {
                        resolved_url = "https://generativelanguage.googleapis.com/v1beta";
                        resolved_name = "Google";
                    }
                    ProviderConfig *p =
                        config_upsert_provider(u->config, NULL, resolved_name, resolved_url, key, mod);
                    if (p) {
                        config_select_provider(u->config, p->id);
                        agent_clear_gladius_session(u->agent);
                        agent_sync_profile(u->agent);
                        g_autofree char *ok = g_strdup_printf(
                            "Connected %s (%s)%s%s", p->name, p->base_url,
                            *p->model ? " · " : "", p->model);
                        save_config_with_notice(u, ok);
                        if (!*p->model) {
                            open_page(u, MODELS);
                        }
                    }
                }
            } else {
                open_page(u, CONNECT);
            }
        } else if (!strcmp(copy, "/model") || !strcmp(copy, "/models")) {
            if (arg && *arg) {
                g_autoptr(GPtrArray) toks = tools_tokenize(arg);
                ModelSlot slot = MODEL_SLOT_MAIN;
                if (toks->len == 1 && config_parse_model_slot(toks->pdata[0], &slot)) {
                    u->model_slot = slot;
                    open_page(u, MODELS);
                } else if (toks->len >= 2 && config_parse_model_slot(toks->pdata[0], &slot)) {
                    if (u->work) {
                        notice(u, "Stop the current turn before changing models.");
                        close_command_input(u);
                        return;
                    }
                    g_autofree char *merr = NULL;
                    if (!config_set_slot_model(u->config, slot, toks->pdata[1], &merr)) {
                        notice(u, merr ? merr : "Invalid model for role.");
                    } else {
                        if (slot == MODEL_SLOT_MAIN) {
                            agent_clear_gladius_session(u->agent);
                            agent_sync_profile(u->agent);
                        }
                        const char *cur = config_get_slot_model(u->config, slot);
                        g_autofree char *ok =
                            (cur && *cur)
                                ? g_strdup_printf("%s model set to %s", config_slot_name(slot), cur)
                                : g_strdup_printf("%s model cleared (inherits default)",
                                                  config_slot_name(slot));
                        save_config_with_notice(u, ok);
                    }
                } else {
                    if (u->work) {
                        notice(u, "Stop the current turn before changing models.");
                        close_command_input(u);
                        return;
                    }
                    config_set_model(u->config, arg);
                    agent_clear_gladius_session(u->agent);
                    agent_sync_profile(u->agent);
                    g_autofree char *ok = g_strdup_printf("Model set to %s", u->config->model);
                    save_config_with_notice(u, ok);
                }
            } else {
                u->model_slot = MODEL_SLOT_MAIN;
                open_page(u, MODELS);
            }
        } else if (!strcmp(copy, "/effort")) {
            if (config_is_gladius(u->config)) {
                notice(u, "Reasoning effort is not configurable on Gladius (Arena.ai controls model reasoning).");
            } else if (arg && *arg) {
                if (u->work) {
                    notice(u, "Stop the current turn before changing reasoning effort.");
                    close_command_input(u);
                    return;
                }
                if (config_set_effort(u->config, arg)) {
                    g_autofree char *ok = g_strdup_printf("Reasoning effort: %s", u->config->effort);
                    save_config_with_notice(u, ok);
                } else {
                    notice(u, "Invalid effort. Choose: off, minimal, low, medium, high, xhigh, or max.");
                }
            } else {
                open_page(u, EFFORT);
            }
        } else if (!strcmp(copy, "/undo")) {
            bool force_undo = arg && *arg && g_ascii_strcasecmp(arg, "force") == 0;
            if (arg && *arg && !force_undo) {
                notice(u, "Usage: /undo [force]");
            } else if (u->work) {
                notice(u, "Wait for the current turn to finish (or press Esc twice) before /undo.");
            } else {
                g_autofree char *gmsg = NULL;
                if (!agent_undo_gladius_prepare(u->agent, force_undo, 0, &gmsg)) {
                    notice(u, gmsg ? gmsg : "Cannot undo right now.");
                } else {
                    g_autofree char *prompt = NULL;
                    g_autoptr(GPtrArray) entries = NULL;
                    int removed = 0;
                    int redo_batch = 0;
                    if (!session_undo_from_turn_ex(u->session, 0, &prompt, &entries, &removed,
                                                   &redo_batch)) {
                        notice(u, u->session->error);
                    } else {
                        int files_restored = 0;
                        g_clear_pointer(&u->redo_entries, g_ptr_array_unref);
                        if (entries && entries->len > 0) {
                            session_redo_prepare_files(u->session, redo_batch, entries);
                            undo_restore_entries_ex(u->session->path, entries, true,
                                                    &files_restored);
                        }
                        g_free(u->redo_prompt);
                        u->redo_prompt = prompt && *prompt ? g_strdup(prompt) : NULL;
                        agent_rebuild_from_session(u->agent);
                        g_hash_table_remove_all(u->expanded_cmds);
                        image_cache_clear(u);
                        refresh(u);
                        reset_input(u);
                        if (prompt && *prompt) {
                            g_string_assign(u->input, prompt);
                            u->cursor = u->input->len;
                        }
                        g_autofree char *base_msg =
                            files_restored > 0
                                ? g_strdup_printf(
                                      "Undid %d turn%s (restored %d file%s). Edit prompt below or "
                                      "run /redo.",
                                      removed, removed == 1 ? "" : "s", files_restored,
                                      files_restored == 1 ? "" : "s")
                                : g_strdup_printf("Undid %d turn%s from session.", removed,
                                                  removed == 1 ? "" : "s");
                        g_autofree char *msg =
                            (gmsg && *gmsg) ? g_strdup_printf("%s\n%s", base_msg, gmsg)
                                            : g_strdup(base_msg);
                        notice(u, msg);
                        return; // keep restored prompt in composer!
                    }
                }
            }
        } else if (!strcmp(copy, "/redo")) {
            if (u->work) {
                notice(u, "Wait for the current turn to finish before /redo.");
            } else {
                g_autoptr(GPtrArray) redo_files = NULL;
                int turns_restored = 0;
                int redo_batch = 0;
                if (!session_redo(u->session, &redo_files, &turns_restored, &redo_batch)) {
                    notice(u, u->session->error);
                } else {
                    int files_restored = 0;
                    if (redo_files && redo_files->len > 0) {
                        undo_restore_entries_ex(u->session->path, redo_files, false,
                                                &files_restored);
                    }
                    undo_redo_cleanup_batch(u->session->path, redo_batch);
                    agent_rebuild_from_session(u->agent);
                    agent_after_redo(u->agent);
                    g_hash_table_remove_all(u->expanded_cmds);
                    image_cache_clear(u);
                    if (u->redo_prompt && g_str_equal(u->input->str, u->redo_prompt)) {
                        g_string_truncate(u->input, 0);
                        u->cursor = 0;
                        u->draft_cursor = 0;
                    }
                    g_clear_pointer(&u->redo_entries, g_ptr_array_unref);
                    g_clear_pointer(&u->redo_prompt, g_free);
                    refresh(u);
                    g_autofree char *msg =
                        files_restored > 0
                            ? g_strdup_printf(
                                  "Redid %d turn%s (restored %d file%s).", turns_restored,
                                  turns_restored == 1 ? "" : "s", files_restored,
                                  files_restored == 1 ? "" : "s")
                            : g_strdup_printf("Redid %d turn%s.", turns_restored,
                                              turns_restored == 1 ? "" : "s");
                    notice(u, msg);
                }
            }
        } else if (!strcmp(copy, "/compact")) {
            if (u->work) {
                notice(u, "Wait for the current turn to finish before compacting.");
            } else if (!u->agent->epoch_started && (!u->events || !u->events->len)) {
                notice(u, "Nothing to compact yet. Send a message first.");
            } else if (arg && *arg && !g_str_equal(arg, "new") && !g_str_equal(arg, "fast") &&
                       !g_str_equal(arg, "mechanical")) {
                notice(u, "Usage: /compact [new | fast]");
            } else {
                const char *mode = (arg && g_str_equal(arg, "new")) ? "separate"
                                   : (arg && (g_str_equal(arg, "fast") ||
                                              g_str_equal(arg, "mechanical")))
                                       ? "mechanical"
                                       : "manual";
                open_page(u, CHAT);
                start_agent_turn(u, WORK_COMPACT, mode, NULL);
            }
        } else if (!strcmp(copy, "/subagents")) {
            open_page(u, SUBAGENTS);
        } else if (!strcmp(copy, "/copy")) {
            g_autofree char *last = session_latest(u->session, "say");
            if (last && *last) {
                clipboard_copy_text(u, last);
                notice(u, "Copied last assistant reply to clipboard.");
            } else {
                notice(u, "No assistant reply to copy yet.");
            }
        } else if (!strcmp(copy, "/export")) {
            g_autofree char *md = session_export_markdown(u->session);
            g_autofree char *rel = (arg && *arg)
                                       ? g_strdup(arg)
                                       : g_strdup_printf(".colosseum/sketchpad/session-%03d.md",
                                                         u->session->id);
            const char *kind = NULL;
            g_autofree char *res = workspace_write(u->session->root, rel, md, &kind);
            if (g_str_equal(kind, "out")) {
                g_autofree char *msg = g_strdup_printf("Exported transcript to %s", rel);
                notice(u, msg);
            } else {
                notice(u, res);
            }
        } else if (!strcmp(copy, "/rename") && arg && *arg) {
            if (session_rename(u->session, arg)) {
                refresh(u);
                g_autofree char *msg = g_strdup_printf("Renamed session to: %s", arg);
                notice(u, msg);
            } else {
                notice(u, u->session->error);
            }
        } else if (!strcmp(copy, "/status")) {
            show_status_notice(u);
        } else if (!strcmp(copy, "/stats")) {
            open_page(u, STATS);
        } else if (!strcmp(copy, "/ua") || !strcmp(copy, "/user-agent")) {
            ProviderConfig *ap = config_active_provider(u->config);
            if (!arg || !*arg) {
                const char *eff = config_effective_user_agent(u->config);
                g_autofree char *m = g_strdup_printf(
                    "HTTP User-Agent\n"
                    "Effective: %s\n"
                    "Global:    %s\n"
                    "Provider:  %s\n"
                    "Usage: /ua <string> | /ua clear | /ua provider <string|clear>",
                    (eff && *eff) ? eff : "(default)",
                    (u->config->user_agent && *u->config->user_agent) ? u->config->user_agent
                                                                      : "(default)",
                    (ap && ap->user_agent && *ap->user_agent) ? ap->user_agent : "(inherit)");
                notice(u, m);
            } else if (g_str_has_prefix(arg, "provider ") || g_str_equal(arg, "provider")) {
                if (u->work) {
                    notice(u, "Stop the current turn before changing User-Agent.");
                    close_command_input(u);
                    return;
                }
                const char *val = g_str_has_prefix(arg, "provider ") ? arg + 9 : "";
                while (*val == ' ' || *val == '\t') {
                    val++;
                }
                if (!ap) {
                    notice(u, "No active provider configured yet.");
                } else if (!*val || g_ascii_strcasecmp(val, "clear") == 0 ||
                           g_ascii_strcasecmp(val, "default") == 0 ||
                           g_ascii_strcasecmp(val, "off") == 0) {
                    config_set_provider_user_agent(u->config, ap->id, "");
                    save_config_with_notice(u, "Cleared active provider User-Agent override");
                } else {
                    config_set_provider_user_agent(u->config, ap->id, val);
                    g_autofree char *m =
                        g_strdup_printf("Provider (%s) User-Agent set to: %s",
                                        ap->name ? ap->name : ap->id, ap->user_agent);
                    save_config_with_notice(u, m);
                }
            } else if (g_ascii_strcasecmp(arg, "clear") == 0 ||
                       g_ascii_strcasecmp(arg, "default") == 0 ||
                       g_ascii_strcasecmp(arg, "off") == 0) {
                if (u->work) {
                    notice(u, "Stop the current turn before changing User-Agent.");
                    close_command_input(u);
                    return;
                }
                config_set_user_agent(u->config, "");
                save_config_with_notice(u, "Reset global User-Agent to default");
            } else {
                if (u->work) {
                    notice(u, "Stop the current turn before changing User-Agent.");
                    close_command_input(u);
                    return;
                }
                config_set_user_agent(u->config, arg);
                g_autofree char *m =
                    g_strdup_printf("Global User-Agent set to: %s", u->config->user_agent);
                save_config_with_notice(u, m);
            }
        } else if (!strcmp(copy, "/context")) {
            if (!arg || !*arg) {
                bool cw_auto = true;
                int eff_cw = llm_effective_context_window(u->config, &cw_auto);
                int trigger = (int)((gint64)eff_cw * 85 / 100);
                g_autofree char *m = g_strdup_printf(
                    "Context window: %d tokens (%s)\n"
                    "Auto-compact threshold: ~%d tokens (85%%)\n"
                    "Usage: /context auto | /context <tokens>",
                    eff_cw, cw_auto ? "auto-detected" : "manual override", trigger);
                notice(u, m);
            } else if (g_ascii_strcasecmp(arg, "auto") == 0 || g_str_equal(arg, "0")) {
                if (u->work) {
                    notice(u, "Stop the current turn before changing context window.");
                    close_command_input(u);
                    return;
                }
                config_set_context_window(u->config, 0);
                int eff_cw = llm_effective_context_window(u->config, NULL);
                g_autofree char *m = g_strdup_printf(
                    "Context window set to Auto (detected %d tokens for %s)", eff_cw,
                    *u->config->model ? u->config->model : "current model");
                save_config_with_notice(u, m);
            } else {
                if (u->work) {
                    notice(u, "Stop the current turn before changing context window.");
                    close_command_input(u);
                    return;
                }
                int cw = atoi(arg);
                if (cw < 4096 || cw > 20000000) {
                    notice(u, "Invalid context window. Expected 'auto' or 4096..20000000.");
                } else {
                    config_set_context_window(u->config, cw);
                    g_autofree char *m =
                        g_strdup_printf("Context window manually set to %d tokens (auto-compact @ 85%%)",
                                        u->config->context_window);
                    save_config_with_notice(u, m);
                }
            }
        } else if (!strcmp(copy, "/reasoning")) {
            if (arg && (g_str_equal(arg, "on") || g_str_equal(arg, "show") ||
                        g_str_equal(arg, "off") || g_str_equal(arg, "hide") ||
                        g_str_equal(arg, "hidden"))) {
                u->config->show_reasoning = g_str_equal(arg, "on") || g_str_equal(arg, "show");
            } else {
                u->config->show_reasoning = !u->config->show_reasoning;
            }
            save_config_with_notice(u, u->config->show_reasoning ? "Reasoning display enabled"
                                                                : "Reasoning display hidden");
            refresh(u);
        } else if (!strcmp(copy, "/memo")) {
            if (u->work) {
                notice(u, "Stop the current turn first.");
            } else if (config_is_gladius(u->config)) {
                agent_sync_profile(u->agent);
                notice(u, "Protocol &memo is always forced ON for Gladius stateful chats.");
            } else {
                if (arg && (g_str_equal(arg, "on") || g_str_equal(arg, "off"))) {
                    u->config->memo_protocol = g_str_equal(arg, "on");
                } else {
                    u->config->memo_protocol = !u->config->memo_protocol;
                }
                agent_sync_profile(u->agent);
                save_config_with_notice(
                    u, u->config->memo_protocol
                           ? "Protocol &memo enabled (applies to new epochs)"
                           : "Protocol &memo disabled (applies to new epochs)");
            }
        } else if (!strcmp(copy, "/cd") || !strcmp(copy, "/dir")) {
            if (u->work) {
                notice(u, "Stop the active turn before changing directory.");
            } else if (!arg || !*arg) {
                g_autofree char *msg =
                    g_strdup_printf("Current workspace: %s\nUsage: /cd <path> (supports ~, .., relative or absolute paths)",
                                    u->session ? u->session->path : ".");
                notice(u, msg);
            } else {
                char cerr[256] = {0};
                if (!session_switch_root(u->session, arg, cerr, sizeof cerr)) {
                    notice(u, cerr[0] ? cerr : "Failed to switch directory");
                } else {
                    agent_sync_workspace(u->agent);
                    theme_reload(u->session->path);
                    g_free(u->project);
                    g_autofree char *base = g_path_get_basename(u->session->path);
                    u->project = g_filename_display_name(base);
                    g_clear_pointer(&u->workspace_files, g_ptr_array_unref);
                    u->workspace_files_at = 0;
                    diff_close(&u->diff);
                    g_hash_table_remove_all(u->expanded_cmds);
                    image_cache_clear(u);
                    g_clear_pointer(&u->redo_entries, g_ptr_array_unref);
                    g_clear_pointer(&u->redo_prompt, g_free);
                    u->auto_titled_sid = 0;
                    open_page(u, CHAT);
                    refresh(u);
                    g_autofree char *okm =
                        g_strdup_printf("Switched workspace to: %s", u->session->path);
                    notice(u, okm);
                }
            }
        } else if (!strcmp(copy, "/mcp")) {
            if (!arg || !*arg) {
                studio_open(u, 3);
            } else if (g_ascii_strcasecmp(arg, "list") == 0) {
                g_autoptr(GPtrArray) list = mcp_snapshot_servers();
                g_autofree char *upath = mcp_user_config_path();
                g_autoptr(GString) msg = g_string_new("MCP Servers");
                g_string_append_printf(msg, " (%s)\n", upath);
                if (!list || !list->len) {
                    g_string_append(
                        msg,
                        "No MCP servers configured.\n"
                        "Add one: /mcp add <name> stdio <cmd> [args...]  or  /mcp add <name> http <url>\n"
                        "Or drop mcp.json into global config or .colosseum/mcp.json.");
                } else {
                    for (guint i = 0; i < list->len; i++) {
                        const McpServerInfo *s = list->pdata[i];
                        g_string_append_printf(
                            msg, "  %s [%s, %s%s] %s\n", s->name,
                            s->transport == MCP_TRANSPORT_HTTP ? "http" : "stdio",
                            s->enabled ? "on" : "off", s->connected ? ", connected" : "",
                            s->transport == MCP_TRANSPORT_HTTP ? s->url : s->command);
                    }
                    g_string_append(
                        msg,
                        "Commands: /mcp test <name> | /mcp enable|disable|remove <name> | /mcp reload");
                }
                notice(u, msg->str);
            } else if (g_ascii_strcasecmp(arg, "reload") == 0) {
                if (u->work) {
                    notice(u, "Stop the current turn before reloading MCP servers.");
                    close_command_input(u);
                    return;
                }
                int n = mcp_reload(u->session ? u->session->path : NULL);
                agent_refresh_system_prompt(u->agent);
                g_autofree char *m = g_strdup_printf("Reloaded %d MCP server(s).", n);
                notice(u, m);
            } else {
                g_autoptr(GPtrArray) toks = tools_tokenize(arg);
                const char *verb = (toks && toks->len >= 1) ? toks->pdata[0] : "";
                const char *sname = (toks && toks->len >= 2) ? toks->pdata[1] : NULL;
                if (g_ascii_strcasecmp(verb, "test") == 0 && sname) {
                    if (u->work) {
                        notice(u, "Stop the current turn first.");
                    } else {
                        const char *kind = "err";
                        g_autofree char *cmd_arg = g_strdup_printf("tools %s", sname);
                        g_autofree char *out = mcp_execute_command(
                            u->agent ? u->agent->tools : NULL, cmd_arg, "", &kind);
                        notice(u, out ? out : "MCP test finished");
                    }
                } else if ((g_ascii_strcasecmp(verb, "enable") == 0 ||
                            g_ascii_strcasecmp(verb, "disable") == 0) &&
                           sname) {
                    if (u->work) {
                        notice(u, "Stop the current turn before modifying MCP servers.");
                        close_command_input(u);
                        return;
                    }
                    bool en = g_ascii_strcasecmp(verb, "enable") == 0;
                    char merr[256] = {0};
                    if (mcp_set_enabled(sname, en, merr, sizeof merr)) {
                        agent_refresh_system_prompt(u->agent);
                        g_autofree char *m =
                            g_strdup_printf("MCP server '%s' %s.", sname, en ? "enabled" : "disabled");
                        notice(u, m);
                    } else {
                        notice(u, merr[0] ? merr : "Failed to update MCP server");
                    }
                } else if ((g_ascii_strcasecmp(verb, "remove") == 0 ||
                            g_ascii_strcasecmp(verb, "rm") == 0 ||
                            g_ascii_strcasecmp(verb, "delete") == 0) &&
                           sname) {
                    if (u->work) {
                        notice(u, "Stop the current turn before removing MCP servers.");
                        close_command_input(u);
                        return;
                    }
                    char merr[256] = {0};
                    if (mcp_delete_server(sname, merr, sizeof merr)) {
                        agent_refresh_system_prompt(u->agent);
                        g_autofree char *m = g_strdup_printf("Removed MCP server '%s'.", sname);
                        notice(u, m);
                    } else {
                        notice(u, merr[0] ? merr : "Failed to remove MCP server");
                    }
                } else if (g_ascii_strcasecmp(verb, "add") == 0 && toks && toks->len >= 4) {
                    if (u->work) {
                        notice(u, "Stop the current turn before adding MCP servers.");
                        close_command_input(u);
                        return;
                    }
                    const char *tr = toks->pdata[2];
                    McpServerInfo info = {0};
                    info.name = g_strdup(sname);
                    info.enabled = true;
                    info.args = g_ptr_array_new_with_free_func(g_free);
                    info.env = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
                    info.headers = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
                    if (g_ascii_strcasecmp(tr, "http") == 0) {
                        info.transport = MCP_TRANSPORT_HTTP;
                        info.url = g_strdup(toks->pdata[3]);
                    } else {
                        info.transport = MCP_TRANSPORT_STDIO;
                        info.command = g_strdup(toks->pdata[3]);
                        for (guint i = 4; i < toks->len; i++) {
                            g_ptr_array_add(info.args, g_strdup(toks->pdata[i]));
                        }
                    }
                    char merr[256] = {0};
                    if (mcp_upsert_server(&info, NULL, merr, sizeof merr)) {
                        agent_refresh_system_prompt(u->agent);
                        g_autofree char *m =
                            g_strdup_printf("Added MCP server '%s' (%s).", sname, tr);
                        notice(u, m);
                    } else {
                        notice(u, merr[0] ? merr : "Failed to add MCP server");
                    }
                    g_free(info.name);
                    g_free(info.command);
                    g_free(info.url);
                    g_ptr_array_unref(info.args);
                    g_hash_table_unref(info.env);
                    g_hash_table_unref(info.headers);
                } else {
                    notice(u,
                           "Usage: /mcp [list | reload | test <name> | enable|disable|remove <name> "
                           "| add <name> stdio <cmd> [args...] | add <name> http <url>]");
                }
            }
        } else if (!strcmp(copy, "/studio") || !strcmp(copy, "/addons")) {
            studio_open(u, 0);
        } else if (!strcmp(copy, "/agents")) {
            studio_open(u, 1);
        } else if (!strcmp(copy, "/skills")) {
            studio_open(u, 2);
        } else if (!strcmp(copy, "/agent")) {
            ProtocolProfile *prof = u->agent ? u->agent->profile : NULL;
            if (!prof) {
                notice(u, "No active profile.");
            } else if (!arg || !*arg) {
                studio_open(u, 1);
            } else {
                if (u->work) {
                    notice(u, "Stop the current turn before switching agents.");
                    close_command_input(u);
                    return;
                }
                bool prev_plain = prof->plain_chat;
                if (!profile_set_agent(prof, arg)) {
                    g_autofree char *e = g_strdup_printf(
                        "Unknown agent '%s'. Expected coding, chat, custom, or custom agent name.",
                        arg);
                    notice(u, e);
                } else {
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
                    g_autofree char *okm = g_strdup_printf(
                        "Switched agent to '%s'%s.", prof->active_agent,
                        prof->plain_chat ? " (plain LLM chat, zero &-protocol)" : "");
                    notice(u, okm);
                }
            }
        } else if (!strcmp(copy, "/prompt")) {
            ProtocolProfile *prof = u->agent ? u->agent->profile : NULL;
            if (!prof) {
                notice(u, "No active profile.");
            } else if (!arg || !*arg) {
                if (prof->custom_system_prompt && *prof->custom_system_prompt) {
                    const char *sp = prof->custom_system_prompt;
                    size_t splen = strlen(sp);
                    size_t show_len = splen;
                    if (show_len > 120) {
                        show_len = 120;
                        while (show_len > 0 && ((unsigned char)sp[show_len] & 0xc0) == 0x80) {
                            show_len--;
                        }
                    }
                    g_autofree char *snip = g_strndup(sp, show_len);
                    g_autofree char *msg = g_strdup_printf(
                        "Custom prompt (%s, %zu chars): %s",
                        prof->plain_chat ? "chat"
                                         : (prof->replace_system_prompt ? "replace" : "append"),
                        splen, snip);
                    notice(u, msg);
                } else {
                    notice(u, "No custom prompt set. Usage: /prompt <text> or /prompt clear");
                }
            } else if (u->work) {
                notice(u, "Stop the current turn before editing the custom system prompt.");
            } else if (g_ascii_strcasecmp(arg, "clear") == 0 ||
                       g_ascii_strcasecmp(arg, "off") == 0) {
                profile_set_system_prompt(prof, "", false);
                if (u->config) {
                    config_set_system_prompt(u->config, "", false);
                    config_save(u->config, NULL);
                }
                agent_refresh_system_prompt(u->agent);
                notice(u, "Cleared custom system prompt.");
            } else {
                bool rep = prof->plain_chat || prof->replace_system_prompt;
                profile_set_system_prompt(prof, arg, rep);
                if (u->config) {
                    config_set_system_prompt(u->config, arg, rep);
                    config_save(u->config, NULL);
                }
                agent_refresh_system_prompt(u->agent);
                notice(u, "Updated custom system prompt.");
            }
        } else if (!strcmp(copy, "/packs")) {
            ProtocolProfile *prof = u->agent ? u->agent->profile : NULL;
            if (!prof) {
                notice(u, "No active profile.");
            } else if (!arg || !*arg) {
                studio_open(u, 0);
            } else if (u->work) {
                notice(u, "Stop the current turn before modifying packs.");
            } else if (g_ascii_strcasecmp(arg, "reload") == 0) {
                profile_load_default_packs(prof, u->session ? u->session->path : ".");
                agent_refresh_system_prompt(u->agent);
                notice(u, "Reloaded custom packs from config and workspace.");
            } else {
                g_auto(GStrv) parts = g_strsplit(arg, " ", 2);
                const char *verb = parts[0] ? g_strstrip(parts[0]) : "";
                const char *pname = (parts[0] && parts[1]) ? g_strstrip(parts[1]) : NULL;
                if (g_ascii_strcasecmp(verb, "install") == 0 && pname && *pname) {
                    g_autoptr(GPtrArray) itoks = tools_tokenize(pname);
                    const char *src = (itoks && itoks->len >= 1) ? itoks->pdata[0] : pname;
                    bool ws_scope =
                        (itoks && itoks->len >= 2 &&
                         (g_ascii_strcasecmp(itoks->pdata[1], "workspace") == 0 ||
                          g_str_equal(itoks->pdata[1], "--workspace")));
                    char ierr[256] = {0};
                    g_autofree char *installed = NULL;
                    if (profile_install_pack_addon(prof, src,
                                                   ws_scope && u->session ? u->session->path : NULL,
                                                   &installed, ierr, sizeof ierr)) {
                        agent_refresh_system_prompt(u->agent);
                        g_autofree char *okm = g_strdup_printf(
                            "Installed pack addon '%s' (%s).", installed ? installed : "addon",
                            ws_scope ? "workspace" : "global");
                        notice(u, okm);
                    } else {
                        notice(u, ierr[0] ? ierr : "Failed to install pack addon");
                    }
                } else if (!pname || !*pname) {
                    notice(u,
                           "Usage: /packs [enable|disable|toggle <name> | install <path|url> "
                           "[workspace] | reload]");
                } else {
                    PackInfo *pk = profile_find_pack(prof, pname);
                    if (!pk) {
                        g_autofree char *e = g_strdup_printf("Unknown pack: %s", pname);
                        notice(u, e);
                    } else {
                        bool want = pk->enabled;
                        if (g_ascii_strcasecmp(verb, "enable") == 0 ||
                            g_ascii_strcasecmp(verb, "on") == 0) {
                            want = true;
                        } else if (g_ascii_strcasecmp(verb, "disable") == 0 ||
                                   g_ascii_strcasecmp(verb, "off") == 0) {
                            want = false;
                        } else if (g_ascii_strcasecmp(verb, "toggle") == 0) {
                            want = !pk->enabled;
                        } else {
                            notice(u, "Usage: /packs [enable|disable|toggle <name> | reload]");
                            pname = NULL;
                        }
                        if (pname) {
                            profile_set_pack_enabled(prof, pk->name, want);
                            agent_refresh_system_prompt(u->agent);
                            if (pk->builtin) {
                                config_set_pack_disabled(u->config, pk->name, !want);
                                g_autofree char *okm =
                                    g_strdup_printf("Pack '%s' %s", pk->name,
                                                    want ? "enabled" : "disabled");
                                save_config_with_notice(u, okm);
                            } else {
                                char serr[128] = {0};
                                if (pk->source_path && *pk->source_path) {
                                    profile_save_pack_file(prof, pk->name, pk->source_path, serr,
                                                           sizeof serr);
                                }
                                g_autofree char *okm =
                                    g_strdup_printf("Custom pack '%s' %s", pk->name,
                                                    want ? "enabled" : "disabled");
                                notice(u, okm);
                            }
                        }
                    }
                }
            }
        } else if (!strcmp(copy, "/read") && arg && *arg) {
            if (u->work) {
                notice(u, "A turn is running.");
            } else if (strpbrk(arg, "\r\n")) {
                notice(u, "/read takes a single path on one line");
                close_command_input(u);
                return;
            } else {
                g_autofree char *msg = g_strdup_printf("&read %s", arg);
                open_page(u, CHAT);
                u->chat_scroll = 0;
                start_local_turn(u, msg);
            }
        } else if (!strcmp(copy, "/resume") && arg && *arg) {
            guint64 id;
            if (u->work) {
                notice(u, "Stop the current turn before switching sessions.");
            } else if (g_ascii_string_to_unsigned(arg, 10, 1, G_MAXINT, &id, NULL) &&
                       session_resume(u->session, (int)id)) {
                close_subagent_chat(u);
                agent_reset(u->agent);
                agent_queue_clear(u->agent);
                g_hash_table_remove_all(u->expanded_cmds);
                image_cache_clear(u);
                g_clear_pointer(&u->redo_entries, g_ptr_array_unref);
                g_clear_pointer(&u->redo_prompt, g_free);
                open_page(u, CHAT);
                refresh(u);
            } else {
                notice(u, "Session not found. Use /sessions to see available numbers.");
            }
        } else if (!strcmp(copy, "/theme") && arg && *arg) {
            if (g_ascii_strcasecmp(arg, "reload") == 0) {
                int custom_n = theme_reload(u->session ? u->session->path : NULL);
                g_autofree char *m =
                    g_strdup_printf("Reloaded themes (%d custom theme(s)).", custom_n);
                notice(u, m);
            } else {
                int idx = theme_find(arg);
                if (idx < 0) {
                    notice(u, "Theme not found. Use /theme to browse or /theme reload.");
                } else {
                    g_autoptr(GError) terr = NULL;
                    u->canvas.theme = idx;
                    if (theme_save(idx, &terr)) {
                        u->saved_theme = idx;
                        g_autofree char *m =
                            g_strdup_printf("Theme set to %s", theme_get(idx)->name);
                        notice(u, m);
                    } else if (terr) {
                        notice(u, terr->message);
                    }
                    u->dirty = true;
                }
            }
        } else if (!strcmp(copy, "/mods")) {
            g_autofree char *sub = arg ? g_strstrip(g_strdup(arg)) : g_strdup("");
            if (!*sub || g_ascii_strcasecmp(sub, "list") == 0 ||
                g_ascii_strcasecmp(sub, "ls") == 0) {
                g_autofree char *mdir = web_mods_user_dir();
                g_autoptr(GPtrArray) list = web_mods_scan();
                if (!list || list->len == 0) {
                    g_autofree char *msg =
                        g_strdup_printf("No Web UI mods installed. Dir: %s", mdir ? mdir : "");
                    notice(u, msg);
                } else {
                    g_autoptr(GString) sb = g_string_new("Web mods: ");
                    for (guint i = 0; i < list->len; i++) {
                        const WebMod *wm = list->pdata[i];
                        const char *st = (wm->error && *wm->error) ? "err"
                                         : wm->enabled             ? "on"
                                                                   : "off";
                        if (i > 0) {
                            g_string_append(sb, ", ");
                        }
                        g_string_append_printf(sb, "%s [%s]", wm->id ? wm->id : "", st);
                    }
                    g_string_append_printf(sb, " (dir: %s)", mdir ? mdir : "");
                    notice(u, sb->str);
                }
            } else if (g_ascii_strcasecmp(sub, "path") == 0) {
                g_autofree char *mdir = web_mods_user_dir();
                notice(u, mdir ? mdir : "");
            } else {
                g_auto(GStrv) parts = g_strsplit(sub, " ", 3);
                const char *verb = parts[0] ? g_strstrip(parts[0]) : "";
                const char *a1 = (parts[0] && parts[1]) ? g_strstrip(parts[1]) : NULL;
                const char *a2 = (parts[0] && parts[1] && parts[2]) ? g_strstrip(parts[2]) : NULL;
                char merr[256] = {0};
                if (g_ascii_strcasecmp(verb, "info") == 0 && a1 && *a1) {
                    WebMod *wm = web_mods_find(a1);
                    if (!wm) {
                        g_autofree char *m = g_strdup_printf("Web mod '%s' not found.", a1);
                        notice(u, m);
                    } else {
                        g_autofree char *m = g_strdup_printf(
                            "Mod '%s' v%s [%s] styles=%u scripts=%u %s",
                            wm->id ? wm->id : "", wm->version ? wm->version : "1.0.0",
                            (wm->error && *wm->error) ? wm->error
                            : wm->enabled             ? "on"
                                                      : "off",
                            wm->styles ? wm->styles->len : 0u,
                            wm->scripts ? wm->scripts->len : 0u,
                            wm->dir_path ? wm->dir_path : "");
                        notice(u, m);
                        web_mod_free(wm);
                    }
                } else if ((g_ascii_strcasecmp(verb, "create") == 0 ||
                            g_ascii_strcasecmp(verb, "new") == 0) &&
                           a1 && *a1) {
                    g_autofree char *out_dir = NULL;
                    if (web_mods_create(a1, a2, NULL, NULL, NULL, &out_dir, merr, sizeof merr)) {
                        g_autofree char *m = g_strdup_printf(
                            "Created Web UI mod '%s' at %s", a1, out_dir ? out_dir : "");
                        notice(u, m);
                    } else {
                        notice(u, merr[0] ? merr : "Failed to create mod.");
                    }
                } else if ((g_ascii_strcasecmp(verb, "install") == 0 ||
                            g_ascii_strcasecmp(verb, "add") == 0) &&
                           a1 && *a1) {
                    const char *rest = sub + strlen(verb);
                    while (*rest == ' ') {
                        rest++;
                    }
                    g_autofree char *inst_id = NULL;
                    if (web_mods_install(rest, &inst_id, merr, sizeof merr)) {
                        g_autofree char *m = g_strdup_printf(
                            "Installed Web UI mod '%s'.", inst_id ? inst_id : "");
                        notice(u, m);
                    } else {
                        notice(u, merr[0] ? merr : "Failed to install mod.");
                    }
                } else if ((g_ascii_strcasecmp(verb, "enable") == 0 ||
                            g_ascii_strcasecmp(verb, "on") == 0 ||
                            g_ascii_strcasecmp(verb, "disable") == 0 ||
                            g_ascii_strcasecmp(verb, "off") == 0 ||
                            g_ascii_strcasecmp(verb, "toggle") == 0) &&
                           a1 && *a1) {
                    bool want = true;
                    bool ok_target = true;
                    if (g_ascii_strcasecmp(verb, "disable") == 0 ||
                        g_ascii_strcasecmp(verb, "off") == 0) {
                        want = false;
                    } else if (g_ascii_strcasecmp(verb, "toggle") == 0) {
                        WebMod *wm = web_mods_find(a1);
                        if (!wm) {
                            g_autofree char *m = g_strdup_printf("Web mod '%s' not found.", a1);
                            notice(u, m);
                            ok_target = false;
                        } else {
                            want = !wm->enabled;
                            web_mod_free(wm);
                        }
                    }
                    if (ok_target) {
                        if (web_mods_set_enabled(a1, want, merr, sizeof merr)) {
                            g_autofree char *m = g_strdup_printf(
                                "Web mod '%s' %s.", a1, want ? "enabled" : "disabled");
                            notice(u, m);
                        } else {
                            notice(u, merr[0] ? merr : "Failed to update mod.");
                        }
                    }
                } else if ((g_ascii_strcasecmp(verb, "remove") == 0 ||
                            g_ascii_strcasecmp(verb, "rm") == 0 ||
                            g_ascii_strcasecmp(verb, "delete") == 0) &&
                           a1 && *a1) {
                    if (web_mods_delete(a1, merr, sizeof merr)) {
                        g_autofree char *m = g_strdup_printf("Removed Web UI mod '%s'.", a1);
                        notice(u, m);
                    } else {
                        notice(u, merr[0] ? merr : "Failed to remove mod.");
                    }
                } else {
                    notice(u, "Usage: /mods [list | path | info <id> | create <id> [name] | "
                              "install <folder|mod.json-url> | enable|disable|toggle <id> | remove <id>]");
                }
            }
        } else if (!strcmp(copy, "/reset")) {
            if (!arg || (g_ascii_strcasecmp(arg, "confirm") != 0 &&
                         g_ascii_strcasecmp(arg, "yes") != 0)) {
                notice(u, "This deletes ALL workspace sessions and every Colosseum SQLite session "
                          "file in the state directory. Run /reset confirm to proceed.");
            } else if (u->work) {
                notice(u, "Stop the current turn before resetting sessions.");
            } else {
                char rerr[256] = {0};
                if (!session_full_reset(u->session, true, rerr, sizeof rerr)) {
                    notice(u, rerr[0] ? rerr : "Session reset failed.");
                } else {
                    agent_reset(u->agent);
                    agent_queue_clear(u->agent);
                    g_hash_table_remove_all(u->expanded_cmds);
                    image_cache_clear(u);
                    g_clear_pointer(&u->redo_entries, g_ptr_array_unref);
                    g_clear_pointer(&u->redo_prompt, g_free);
                    open_page(u, CHAT);
                    refresh(u);
                    notice(u, "All sessions reset. SQLite session files were removed.");
                }
            }
        } else if (arg && *arg) {
            notice(u, "Unexpected argument. Type / to browse commands.");
        } else if (!strcmp(copy, "/todo")) {
            open_page(u, TODO);
        } else if (!strcmp(copy, "/activity")) {
            if (!toggle_activity(u, 0, -1)) {
                notice(u, "No recorded activity yet.");
            }
        } else if (!strcmp(copy, "/diff")) {
            open_page(u, DIFF);
        } else if (!strcmp(copy, "/log")) {
            open_page(u, CHAT);
        } else if (!strcmp(copy, "/theme")) {
            open_page(u, THEMES);
        } else if (!strcmp(copy, "/motion")) {
            u->motion = !u->motion;
            notice(u, u->motion ? "Motion enabled" : "Motion reduced");
        } else if (!strcmp(copy, "/sessions")) {
            open_page(u, SESSIONS);
        } else if (!strcmp(copy, "/new") || !strcmp(copy, "/clear")) {
            if (u->work) {
                notice(u, "Stop the current turn before starting a new session.");
            } else if (session_new(u->session)) {
                close_subagent_chat(u);
                agent_reset(u->agent);
                agent_queue_clear(u->agent);
                g_hash_table_remove_all(u->expanded_cmds);
                image_cache_clear(u);
                g_clear_pointer(&u->redo_entries, g_ptr_array_unref);
                g_clear_pointer(&u->redo_prompt, g_free);
                open_page(u, CHAT);
                refresh(u);
            } else {
                notice(u, u->session->error);
            }
        } else if (!strcmp(copy, "/quit") || !strcmp(copy, "/exit")) {
            u->quit = true;
        } else if (!strcmp(copy, "/update")) {
            open_page(u, UPDATE);
            if (u->update_status.state != UPDATE_AVAILABLE &&
                u->update_status.state != UPDATE_DOWNLOADING &&
                u->update_status.state != UPDATE_VERIFYING &&
                u->update_status.state != UPDATE_INSTALLING) {
                update_check_start(u, true);
            }
        } else if (!strcmp(copy, "/help")) {
            open_page(u, HELP);
        } else {
            notice(u, "Unknown command or missing argument. Type / to browse commands.");
        }
    }
    if (previous_session != u->session->id) {
        g_clear_pointer(&u->draft, g_free);
    }
    close_command_input(u);
}

static void history_move(UI *u, int delta) {
    int count = (int)u->history->len;
    if (!count || (u->history_index == count && delta > 0)) {
        return;
    }
    if (u->history_index == count) {
        g_free(u->history_draft);
        u->history_draft = g_strdup(u->input->str);
    }
    u->history_index = CLAMP(u->history_index + delta, 0, count);
    g_string_assign(u->input, u->history_index == count ? u->history_draft
                                                        : u->history->pdata[u->history_index]);
    u->cursor = u->input->len;
    u->selection = 0;
}

static bool scroll_mouse(UI *u, ot_input_event e) {
    if (e.action == OT_INPUT_MOUSE_DOWN && e.code == 0 && u->track.h && e.x == u->track.x &&
        e.y >= u->track.y && e.y < u->track.y + u->track.h) {
        u->grabbing = true;
        u->grab_offset =
            e.y >= u->thumb_y && e.y < u->thumb_y + u->thumb_h ? e.y - u->thumb_y : u->thumb_h / 2;
    }
    if (!u->grabbing) {
        return false;
    }
    if (e.action == OT_INPUT_MOUSE_MOVE || e.action == OT_INPUT_MOUSE_SCROLL) {
        u->grabbing = false;
        u->dirty = true;
        return false;
    }
    int travel = MAX(1, u->track.h - u->thumb_h),
        pos = CLAMP(e.y - u->track.y - u->grab_offset, 0, travel);
    int first = (int)(((gint64)pos * u->max_scroll + travel / 2) / travel);
    if (u->page == CHAT) {
        u->chat_scroll = u->max_scroll - first;
    } else {
        u->scroll = first;
    }
    if (e.action == OT_INPUT_MOUSE_UP) {
        u->grabbing = false;
    }
    u->dirty = true;
    u->anchor_turn = 0;
    u->anchor_cmd = 0;
    return true;
}

static int pack_command_count(const ProtocolProfile *prof, const char *pack_name) {
    if (!prof || !prof->commands || !pack_name || !*pack_name) {
        return 0;
    }
    int n = 0;
    for (guint i = 0; i < prof->commands->len; i++) {
        const CommandSpec *c = prof->commands->pdata[i];
        if (c->pack_name && g_ascii_strcasecmp(c->pack_name, pack_name) == 0 &&
            !g_str_equal(c->name, "report")) {
            n++;
        }
    }
    return n;
}

static CommandSpec *pack_command_at(const ProtocolProfile *prof, const char *pack_name, int idx) {
    if (!prof || !prof->commands || !pack_name || !*pack_name || idx < 0) {
        return NULL;
    }
    int n = 0;
    for (guint i = 0; i < prof->commands->len; i++) {
        CommandSpec *c = prof->commands->pdata[i];
        if (c->pack_name && g_ascii_strcasecmp(c->pack_name, pack_name) == 0 &&
            !g_str_equal(c->name, "report")) {
            if (n == idx) {
                return c;
            }
            n++;
        }
    }
    return NULL;
}

static void toggle_pack_item(UI *u) {
    if (u->work) {
        notice(u, "Stop the current turn before modifying packs.");
        return;
    }
    ProtocolProfile *prof = u->agent ? u->agent->profile : NULL;
    if (!prof) {
        return;
    }
    if (u->pack_detail_name) {
        CommandSpec *cmd = pack_command_at(prof, u->pack_detail_name, u->picked);
        if (!cmd) {
            return;
        }
        bool next_en = !cmd->enabled;
        profile_set_command_enabled(prof, cmd->name, next_en);
        agent_refresh_system_prompt(u->agent);
        PackInfo *pk = profile_find_pack(prof, u->pack_detail_name);
        if (pk && !pk->builtin && pk->source_path && *pk->source_path) {
            char serr[128] = {0};
            profile_save_pack_file(prof, pk->name, pk->source_path, serr, sizeof serr);
        }
        u->dirty = true;
        return;
    }
    if (!prof->packs || u->picked < 0 || u->picked >= (int)prof->packs->len) {
        return;
    }
    PackInfo *pk = prof->packs->pdata[u->picked];
    bool next_en = !pk->enabled;
    profile_set_pack_enabled(prof, pk->name, next_en);
    agent_refresh_system_prompt(u->agent);
    if (pk->builtin) {
        // Keep global disabled_packs clean for Gladius's default-off vision unless user turns it off
        // on a non-Gladius provider, and clear it whenever the user explicitly turns a pack on.
        if (!config_is_gladius(u->config) || !g_str_equal(pk->name, "vision") || next_en) {
            config_set_pack_disabled(u->config, pk->name, !next_en);
            config_save(u->config, NULL);
        }
    } else if (pk->source_path && *pk->source_path) {
        char serr[128] = {0};
        profile_save_pack_file(prof, pk->name, pk->source_path, serr, sizeof serr);
    }
    u->dirty = true;
}

static void open_pack_commands(UI *u, int pack_idx) {
    ProtocolProfile *prof = u->agent ? u->agent->profile : NULL;
    if (!prof || !prof->packs || pack_idx < 0 || pack_idx >= (int)prof->packs->len) {
        return;
    }
    PackInfo *pk = prof->packs->pdata[pack_idx];
    if (pack_command_count(prof, pk->name) == 0) {
        return;
    }
    g_free(u->pack_detail_name);
    u->pack_detail_name = g_strdup(pk->name);
    u->picked = 0;
    u->dirty = true;
}

static void close_pack_commands(UI *u) {
    if (!u->pack_detail_name) {
        return;
    }
    g_autofree char *prev = g_steal_pointer(&u->pack_detail_name);
    u->picked = 0;
    ProtocolProfile *prof = u->agent ? u->agent->profile : NULL;
    for (guint i = 0; prof && prof->packs && i < prof->packs->len; i++) {
        const PackInfo *pk = prof->packs->pdata[i];
        if (g_ascii_strcasecmp(pk->name, prev) == 0) {
            u->picked = (int)i;
            break;
        }
    }
    u->dirty = true;
}

static void pick(UI *u, int index) {
    int n = 0;
    if (u->page == THEMES) {
        n = theme_total_count();
    } else if (u->page == SESSIONS) {
        n = u->sessions ? (int)u->sessions->len : 0;
    } else if (u->page == MODELS) {
        n = u->filtered_models ? (int)u->filtered_models->len : 0;
    } else if (u->page == EFFORT) {
        g_autoptr(GPtrArray) levels = llm_supported_effort_levels(u->config);
        n = levels ? (int)levels->len : 0;
    } else if (u->page == PROVIDERS) {
        n = (u->config->providers ? (int)u->config->providers->len : 0) + 1; // + Add row
    } else if (u->page == SUBAGENTS) {
        n = u->subagents ? (int)u->subagents->len : 0;
    } else if (u->page == PACKS) {
        ProtocolProfile *prof = u->agent ? u->agent->profile : NULL;
        if (u->pack_detail_name) {
            n = pack_command_count(prof, u->pack_detail_name);
        } else {
            n = (prof && prof->packs) ? (int)prof->packs->len : 0;
        }
    } else if (u->page == DIFF && !u->diff_file) {
        n = u->diff_files ? (int)u->diff_files->len : 0;
    }
    u->picked = CLAMP(index, 0, MAX(0, n - 1));
    if (u->page == THEMES) {
        u->canvas.theme = u->picked;
    }
    u->dirty = true;
}

static void insert(UI *u, GString *input, size_t *cursor, const char *s, size_t len) {
    if (input->len + len > MESSAGE_LIMIT) {
        notice(u, "Input limit: 256 KiB");
        return;
    }
    g_string_insert_len(input, (gssize)*cursor, s, (gssize)len);
    *cursor += len;
    u->selection = 0;
    u->last_type = g_get_monotonic_time();
}

static char *strip_ansi_and_normalize(const char *raw, size_t len) {
    g_autofree char *valid = g_utf8_make_valid(raw, (gssize)len);
    GString *out = g_string_sized_new(strlen(valid));
    for (const char *p = valid; *p;) {
        if (*p == '\x1b') {
            p++;
            if (*p == '[') {
                p++;
                while (*p && (*p < '@' || *p > '~')) {
                    p++;
                }
                if (*p) {
                    p++;
                }
            } else if (*p == ']') {
                p++;
                while (*p && *p != '\a' && !(*p == '\x1b' && p[1] == '\\')) {
                    p++;
                }
                if (*p == '\a') {
                    p++;
                } else if (*p == '\x1b') {
                    p += 2;
                }
            }
            continue;
        }
        if (*p == '\r') {
            g_string_append_c(out, '\n');
            p++;
            if (*p == '\n') {
                p++;
            }
            continue;
        }
        g_string_append_c(out, *p++);
    }
    return g_string_free(out, false);
}

static bool live_question(UI *u);

void paste_deliver(UI *u, const char *raw, size_t len) {
    if (!raw || !len) {
        return;
    }
    g_autofree char *clean = strip_ansi_and_normalize(raw, len);
    if (u->page == EDITOR) {
        editor_paste(u, clean, strlen(clean));
        return;
    }
    if (u->page == STUDIO) {
        studio_paste(u, clean, strlen(clean));
        return;
    }
    bool single_line = u->page == CONNECT || u->page == MODELS ||
                       (u->page == PROVIDERS && u->prov_inline_edit != 0);
    if (single_line) {
        char *to = clean;
        for (const char *from = clean; *from; from++) {
            if (*from != '\n') {
                *to++ = *from;
            }
        }
        *to = '\0';
        GString *target = u->page == CONNECT
                              ? u->connect_fields[u->connect_focus]
                              : (u->page == PROVIDERS ? u->prov_edit_buf : u->model_filter);
        size_t *tcur = u->page == CONNECT
                           ? &u->connect_cursor[u->connect_focus]
                           : (u->page == PROVIDERS ? &u->prov_edit_cursor : &u->model_filter_cursor);
        insert(u, target, tcur, clean, strlen(clean));
        if (u->page == MODELS) {
            rebuild_filtered_models(u);
        }
        u->dirty = true;
        return;
    }

    if (u->page != CHAT) {
        return;
    }
    bool custom = live_question(u);
    if (custom) {
        u->editing_answer = true;
        u->option = option_count(u);
        insert(u, u->custom, &u->custom_cursor, clean, strlen(clean));
        u->dirty = true;
        return;
    }

    // OpenCode-style large paste summarization into [Pasted ~N lines] (keeps raw &protocol pastes direct).
    int lines = 1;
    for (const char *p = clean; *p; p++) {
        if (*p == '\n') {
            lines++;
        }
    }
    size_t clen = strlen(clean);
    if (*clean != '&' && (lines >= 4 || clen > 200)) {
        if (!u->pasted_chunks) {
            u->pasted_chunks = g_ptr_array_new_with_free_func(pasted_chunk_free);
        }
        // If user pastes the exact same block right after its pill, expand it inline (OpenCode trick!).
        for (guint i = 0; i < u->pasted_chunks->len; i++) {
            PastedChunk *ch = u->pasted_chunks->pdata[i];
            size_t tlen = strlen(ch->token);
            if (g_str_equal(ch->text, clean) && u->cursor >= tlen &&
                !memcmp(u->input->str + u->cursor - tlen, ch->token, tlen)) {
                size_t pos = u->cursor - tlen;
                g_string_erase(u->input, (gssize)pos, (gssize)tlen);
                u->cursor = pos;
                insert(u, u->input, &u->cursor, clean, clen);
                g_ptr_array_remove_index(u->pasted_chunks, i);
                u->dirty = true;
                return;
            }
        }
        PastedChunk *chunk = g_new0(PastedChunk, 1);
        guint seq = ++u->paste_seq;
        chunk->token = seq > 1 ? g_strdup_printf("[Pasted #%u ~%d lines]", seq, lines)
                               : g_strdup_printf("[Pasted ~%d lines]", lines);
        chunk->text = g_strdup(clean);
        g_ptr_array_add(u->pasted_chunks, chunk);
        insert(u, u->input, &u->cursor, chunk->token, strlen(chunk->token));
        u->dirty = true;
        return;
    }

    insert(u, u->input, &u->cursor, clean, clen);
    u->dirty = true;
}

static bool move_line(GString *input, size_t *cursor, bool down) {
    const char *here = input->str + *cursor, *start = here;
    while (start > input->str && start[-1] != '\n') {
        start--;
    }
    glong column = g_utf8_pointer_to_offset(start, here);
    if (down) {
        const char *nl = strchr(here, '\n');
        if (!nl) {
            return false;
        }
        start = nl + 1;
    } else {
        if (start == input->str) {
            return false;
        }
        start--;
        while (start > input->str && start[-1] != '\n') {
            start--;
        }
    }
    while (column > 0 && *start && *start != '\n') {
        start = g_utf8_next_char(start);
        column--;
    }
    *cursor = (size_t)(start - input->str);
    return true;
}

static bool is_word_char(gunichar ch) {
    return g_unichar_isalnum(ch) || ch == '_';
}

static size_t word_prev(const char *s, size_t cursor) {
    const char *p = s + cursor;
    while (p > s) {
        const char *prev = g_utf8_prev_char(p);
        if (is_word_char(g_utf8_get_char(prev))) {
            break;
        }
        p = prev;
    }
    while (p > s) {
        const char *prev = g_utf8_prev_char(p);
        if (!is_word_char(g_utf8_get_char(prev))) {
            break;
        }
        p = prev;
    }
    return (size_t)(p - s);
}

static size_t word_next(const char *s, size_t len, size_t cursor) {
    const char *p = s + cursor;
    const char *end = s + len;
    while (p < end && is_word_char(g_utf8_get_char(p))) {
        p = g_utf8_next_char(p);
    }
    while (p < end && !is_word_char(g_utf8_get_char(p))) {
        p = g_utf8_next_char(p);
    }
    return (size_t)(p - s);
}

static uint32_t ctrl_latin_key(uint32_t code) {
    if (code >= 'A' && code <= 'Z') {
        return code + ('a' - 'A');
    }
    // Map Cyrillic ЙЦУКЕН keys so Ctrl/Alt shortcuts work even in Russian layout.
    switch (code) {
    case 0x0439: case 0x0419: return 'q'; // й
    case 0x0446: case 0x0426: return 'w'; // ц
    case 0x0443: case 0x0423: return 'e'; // у
    case 0x043A: case 0x041A: return 'r'; // к
    case 0x0435: case 0x0415: return 't'; // е
    case 0x043D: case 0x041D: return 'y'; // н
    case 0x0433: case 0x0413: return 'u'; // г
    case 0x0448: case 0x0428: return 'i'; // ш
    case 0x0449: case 0x0429: return 'o'; // щ
    case 0x0437: case 0x0417: return 'p'; // з
    case 0x0444: case 0x0424: return 'a'; // ф
    case 0x044B: case 0x042B: return 's'; // ы
    case 0x0432: case 0x0412: return 'd'; // в
    case 0x0430: case 0x0410: return 'f'; // а
    case 0x043F: case 0x041F: return 'g'; // п
    case 0x0440: case 0x0420: return 'h'; // р
    case 0x043E: case 0x041E: return 'j'; // о
    case 0x043B: case 0x041B: return 'k'; // л
    case 0x0434: case 0x0414: return 'l'; // д
    case 0x044F: case 0x042F: return 'z'; // я
    case 0x0447: case 0x0427: return 'x'; // ч
    case 0x0441: case 0x0421: return 'c'; // с
    case 0x043C: case 0x041C: return 'v'; // м
    case 0x0438: case 0x0418: return 'b'; // и
    case 0x0442: case 0x0422: return 'n'; // т
    case 0x044C: case 0x042C: return 'm'; // ь
    default: return code;
    }
}

static bool delete_pasted_chip_before(UI *u, GString *input, size_t *cursor) {
    if (input != u->input || !u->pasted_chunks) {
        return false;
    }
    const char *s = input->str;
    for (guint i = 0; i < u->pasted_chunks->len; i++) {
        PastedChunk *ch = u->pasted_chunks->pdata[i];
        size_t tlen = strlen(ch->token);
        if (*cursor >= tlen && !memcmp(s + *cursor - tlen, ch->token, tlen)) {
            g_string_erase(input, (gssize)(*cursor - tlen), (gssize)tlen);
            *cursor -= tlen;
            g_ptr_array_remove_index(u->pasted_chunks, i);
            u->selection = 0;
            return true;
        }
    }
    return false;
}

static void prune_orphaned_pasted(UI *u, GString *input) {
    if (input != u->input || !u->pasted_chunks) {
        return;
    }
    for (guint i = u->pasted_chunks->len; i > 0; i--) {
        PastedChunk *ch = u->pasted_chunks->pdata[i - 1];
        if (!strstr(input->str, ch->token)) {
            g_ptr_array_remove_index(u->pasted_chunks, i - 1);
        }
    }
}

static void edit_key(UI *u, GString *input, size_t *cursor, ot_input_event e,
                     const uint8_t *payload) {
    const char *s = input->str;
    bool ctrl = (e.modifiers & OT_INPUT_MOD_CTRL) != 0;
    bool alt = (e.modifiers & OT_INPUT_MOD_ALT) != 0;
    uint32_t key = (ctrl || alt) ? ctrl_latin_key(e.code) : e.code;

    bool legacy_ctrl_bs = (e.code == OT_INPUT_KEY_BACKSPACE && !ctrl && !alt && e.raw_len == 1 &&
                           payload[e.raw_offset] == 0x08);
    if (ctrl && key == 'v') {
        clipboard_paste_start(u);
    } else if (ctrl && key == 'u') {
        const char *p = s + *cursor;
        while (p > s && p[-1] != '\n') {
            p--;
        }
        size_t start = (size_t)(p - s);
        if (*cursor > start) {
            g_string_erase(input, (gssize)start, (gssize)(*cursor - start));
            *cursor = start;
        } else {
            g_string_truncate(input, 0);
            *cursor = 0;
        }
        prune_orphaned_pasted(u, input);
        u->selection = 0;
    } else if (ctrl && key == 'k') {
        const char *nl = strchr(s + *cursor, '\n');
        size_t end = nl ? (size_t)(nl - s) : input->len;
        if (end > *cursor) {
            g_string_erase(input, (gssize)*cursor, (gssize)(end - *cursor));
            prune_orphaned_pasted(u, input);
        }
    } else if ((ctrl && (key == 'w' || key == 'h' || e.code == OT_INPUT_KEY_BACKSPACE ||
                         e.code == 8)) ||
               (alt && e.code == OT_INPUT_KEY_BACKSPACE) || legacy_ctrl_bs) {
        if (*cursor > 0 && !delete_pasted_chip_before(u, input, cursor)) {
            size_t prev = word_prev(s, *cursor);
            g_string_erase(input, (gssize)prev, (gssize)(*cursor - prev));
            *cursor = prev;
            prune_orphaned_pasted(u, input);
            u->selection = 0;
        }
    } else if ((ctrl && e.code == OT_INPUT_KEY_DELETE) || (alt && key == 'd')) {
        if (*cursor < input->len) {
            size_t next = word_next(s, input->len, *cursor);
            g_string_erase(input, (gssize)*cursor, (gssize)(next - *cursor));
            prune_orphaned_pasted(u, input);
            u->selection = 0;
        }
    } else if ((ctrl && e.code == OT_INPUT_KEY_LEFT) || (alt && key == 'b')) {
        *cursor = word_prev(s, *cursor);
    } else if ((ctrl && e.code == OT_INPUT_KEY_RIGHT) || (alt && key == 'f')) {
        *cursor = word_next(s, input->len, *cursor);
    } else if (ctrl && e.code == OT_INPUT_KEY_HOME) {
        *cursor = 0;
    } else if (ctrl && e.code == OT_INPUT_KEY_END) {
        *cursor = input->len;
    } else if ((ctrl && key == 'a') || e.code == OT_INPUT_KEY_HOME) {
        const char *p = s + *cursor;
        while (p > s && p[-1] != '\n') {
            p--;
        }
        *cursor = (size_t)(p - s);
    } else if ((ctrl && key == 'e') || e.code == OT_INPUT_KEY_END) {
        const char *nl = strchr(s + *cursor, '\n');
        *cursor = nl ? (size_t)(nl - s) : input->len;
    } else if (e.code == OT_INPUT_KEY_LEFT && *cursor) {
        *cursor = (size_t)(g_utf8_prev_char(s + *cursor) - s);
    } else if (e.code == OT_INPUT_KEY_RIGHT && *cursor < input->len) {
        *cursor = (size_t)(g_utf8_next_char(s + *cursor) - s);
    } else if (e.code == OT_INPUT_KEY_UP || e.code == OT_INPUT_KEY_DOWN) {
        move_line(input, cursor, e.code == OT_INPUT_KEY_DOWN);
    } else if (e.code == OT_INPUT_KEY_BACKSPACE && *cursor) {
        if (delete_pasted_chip_before(u, input, cursor)) {
            return;
        }
        size_t prev = (size_t)(g_utf8_prev_char(s + *cursor) - s);
        g_string_erase(input, (gssize)prev, (gssize)(*cursor - prev));
        *cursor = prev;
        u->selection = 0;
    } else if (e.code == OT_INPUT_KEY_DELETE && *cursor < input->len) {
        g_string_erase(input, (gssize)*cursor,
                       (gssize)(g_utf8_next_char(s + *cursor) - (s + *cursor)));
        prune_orphaned_pasted(u, input);
    } else if (!ctrl && !alt && e.text_len) {
        insert(u, input, cursor, (const char *)payload + e.text_offset, e.text_len);
    }
}

static void connect_apply_preset(UI *u, int idx) {
    int max_presets = u->gladius_available ? (int)G_N_ELEMENTS(PROVIDER_PRESETS)
                                           : (int)G_N_ELEMENTS(PROVIDER_PRESETS) - 1;
    if (idx < 0 || idx >= max_presets) {
        return;
    }
    if (idx == 3 && u->gladius_available) {
        if (u->work) {
            notice(u, "Stop the current turn first.");
            return;
        }
        ProviderConfig *p = config_upsert_gladius(u->config, u->connect_edit_id, "Gladius", "", "",
                                                  "", NULL, NULL, true);
        if (p) {
            config_select_provider(u->config, p->id);
            agent_clear_gladius_session(u->agent);
            agent_sync_profile(u->agent);
            save_config_with_notice(
                u, "Connected Gladius (Arena.ai native API · &memo forced ON)");
            open_page(u, MODELS);
        }
        return;
    }
    g_string_assign(u->connect_fields[0], PROVIDER_PRESETS[idx].name);
    u->connect_cursor[0] = u->connect_fields[0]->len;
    g_string_assign(u->connect_fields[1], PROVIDER_PRESETS[idx].url);
    u->connect_cursor[1] = u->connect_fields[1]->len;
    u->connect_focus = 2; // Jump straight to API Key
    u->dirty = true;
}

static void connect_save_form(UI *u) {
    if (u->work) {
        notice(u, "Stop the current turn before saving provider settings.");
        return;
    }
    g_autofree char *name = g_strstrip(g_strdup(u->connect_fields[0]->str));
    g_autofree char *url = g_strstrip(g_strdup(u->connect_fields[1]->str));
    g_autofree char *key = g_strstrip(g_strdup(u->connect_fields[2]->str));
    g_autofree char *ua = g_strstrip(g_strdup(u->connect_fields[3]->str));
    ProviderConfig *existing =
        u->connect_edit_id ? config_find_provider(u->config, u->connect_edit_id) : NULL;
    bool editing_gladius =
        existing && existing->kind && g_ascii_strcasecmp(existing->kind, "gladius") == 0;
    if (!editing_gladius && !*url) {
        u->connect_focus = 1;
        return;
    }
    const char *keep_model = existing ? existing->model : "";
    ProviderConfig *p =
        editing_gladius
            ? config_upsert_gladius(u->config, u->connect_edit_id, *name ? name : "Gladius", url,
                                    key, keep_model, existing->gladius_bin,
                                    existing->gladius_account, !*url)
            : config_upsert_provider(u->config, u->connect_edit_id, name, url, key, keep_model);
    if (p) {
        config_set_provider_user_agent(u->config, p->id, ua);
        config_select_provider(u->config, p->id);
        agent_clear_gladius_session(u->agent);
        agent_sync_profile(u->agent);
        g_autofree char *ok =
            g_strdup_printf("Saved provider: %s (%s)", p->name,
                            *p->base_url ? p->base_url : "managed local gladius serve");
        save_config_with_notice(u, ok);
        if (!*p->model) {
            open_page(u, MODELS);
        } else {
            open_page(u, CHAT);
        }
    } else {
        open_page(u, CHAT);
    }
}

static void connect_modal_key(UI *u, ot_input_event e, const uint8_t *payload) {
    bool ctrl = (e.modifiers & OT_INPUT_MOD_CTRL) != 0;
    bool alt = (e.modifiers & OT_INPUT_MOD_ALT) != 0;
    bool shift = (e.modifiers & OT_INPUT_MOD_SHIFT) != 0;
    if (e.code == OT_INPUT_KEY_ESCAPE) {
        open_page(u, CHAT);
        return;
    }
    int max_presets = u->gladius_available ? (int)G_N_ELEMENTS(PROVIDER_PRESETS)
                                           : (int)G_N_ELEMENTS(PROVIDER_PRESETS) - 1;
    if ((ctrl || alt) && e.code >= '1' && e.code < (uint32_t)('1' + max_presets)) {
        connect_apply_preset(u, (int)(e.code - '1'));
        return;
    }
    if ((e.code == OT_INPUT_KEY_TAB && shift) || e.code == OT_INPUT_KEY_UP) {
        u->connect_focus = (u->connect_focus + 3) % 4;
        return;
    }
    if (e.code == OT_INPUT_KEY_TAB || e.code == OT_INPUT_KEY_DOWN) {
        u->connect_focus = (u->connect_focus + 1) % 4;
        return;
    }
    if (e.code == OT_INPUT_KEY_ENTER) {
        connect_save_form(u);
        return;
    }
    edit_key(u, u->connect_fields[u->connect_focus], &u->connect_cursor[u->connect_focus], e,
             payload);
}

static void activate_model_pick(UI *u) {
    if (u->work) {
        open_page(u, CHAT);
        notice(u, "Stop the current turn before changing models.");
        return;
    }
    const char *chosen = NULL;
    if (u->filtered_models && u->filtered_models->len > 0 &&
        u->picked < (int)u->filtered_models->len) {
        chosen = u->filtered_models->pdata[u->picked];
    } else if (u->model_filter->len > 0) {
        chosen = u->model_filter->str;
    }
    if (chosen && *chosen) {
        const char *val = g_str_equal(chosen, "(inherit)") ? "" : chosen;
        g_autofree char *merr = NULL;
        if (!config_set_slot_model(u->config, u->model_slot, val, &merr)) {
            open_page(u, CHAT);
            notice(u, merr ? merr : "Invalid model for this role.");
            return;
        }
        if (u->model_slot == MODEL_SLOT_MAIN) {
            agent_clear_gladius_session(u->agent);
            agent_sync_profile(u->agent);
        }
        const char *cur = config_get_slot_model(u->config, u->model_slot);
        g_autofree char *ok =
            u->model_slot == MODEL_SLOT_MAIN
                ? g_strdup_printf("Model set to %s", cur)
                : ((cur && *cur)
                       ? g_strdup_printf("%s model set to %s", config_slot_name(u->model_slot), cur)
                       : g_strdup_printf("%s model cleared (inherits default)",
                                         config_slot_name(u->model_slot)));
        open_page(u, CHAT);
        save_config_with_notice(u, ok);
    } else {
        open_page(u, CHAT);
    }
}

static void models_modal_key(UI *u, ot_input_event e, const uint8_t *payload) {
    bool ctrl = (e.modifiers & OT_INPUT_MOD_CTRL) != 0;
    bool alt = (e.modifiers & OT_INPUT_MOD_ALT) != 0;
    uint32_t ckey = ctrl ? ctrl_latin_key(e.code) : e.code;
    if (e.code == OT_INPUT_KEY_ESCAPE) {
        open_page(u, CHAT);
        return;
    }
    if (e.code == OT_INPUT_KEY_TAB) {
        open_page(u, PROVIDERS);
        return;
    }
    if ((alt || ctrl) && e.code >= '1' && e.code <= '5') {
        u->model_slot = (ModelSlot)(e.code - '1');
        u->picked = 0;
        rebuild_filtered_models(u);
        return;
    }
    if (!ctrl && !alt && u->model_filter->len == 0 &&
        (e.code == OT_INPUT_KEY_LEFT || e.code == OT_INPUT_KEY_RIGHT)) {
        int next = ((int)u->model_slot + (e.code == OT_INPUT_KEY_RIGHT ? 1 : MODEL_SLOT_COUNT - 1)) %
                   MODEL_SLOT_COUNT;
        u->model_slot = (ModelSlot)next;
        u->picked = 0;
        rebuild_filtered_models(u);
        return;
    }
    if (ctrl && ckey == 'r') {
        start_model_fetch(u, true);
        return;
    }
    if (ctrl && ckey == 'p' && config_is_gladius(u->config)) {
        if (!u->prepare_work) {
            start_prepare_work(u, 1, 1, false, NULL);
        }
        open_page(u, GLADIUS);
        return;
    }
    if (e.code == OT_INPUT_KEY_UP) {
        pick(u, u->picked - 1);
        return;
    }
    if (e.code == OT_INPUT_KEY_DOWN) {
        pick(u, u->picked + 1);
        return;
    }
    if (e.code == OT_INPUT_KEY_PAGE_UP) {
        pick(u, u->picked - 8);
        return;
    }
    if (e.code == OT_INPUT_KEY_PAGE_DOWN) {
        pick(u, u->picked + 8);
        return;
    }
    if (e.code == OT_INPUT_KEY_ENTER) {
        activate_model_pick(u);
        return;
    }
    edit_key(u, u->model_filter, &u->model_filter_cursor, e, payload);
    rebuild_filtered_models(u);
}

static void activate_provider_pick(UI *u, bool open_models_after) {
    int n = u->config->providers ? (int)u->config->providers->len : 0;
    if (u->picked >= n) {
        open_page(u, CONNECT);
        return;
    }
    if (u->work) {
        notice(u, "Stop the current turn before switching providers.");
        return;
    }
    ProviderConfig *p = u->config->providers->pdata[u->picked];
    config_select_provider(u->config, p->id);
    agent_clear_gladius_session(u->agent);
    agent_sync_profile(u->agent);
    g_autofree char *ok = g_strdup_printf("Switched provider to %s%s%s", p->name,
                                          *p->model ? " · " : "", p->model);
    save_config_with_notice(u, ok);
    if (open_models_after || !*p->model) {
        open_page(u, MODELS);
    } else {
        open_page(u, CHAT);
    }
}

static void activate_picker_item(UI *u) {
    if (u->page == EFFORT) {
        if (u->work) {
            open_page(u, CHAT);
            notice(u, "Stop the current turn before changing reasoning effort.");
            return;
        }
        g_autoptr(GPtrArray) levels = llm_supported_effort_levels(u->config);
        if (levels && levels->len > 0) {
            int idx = CLAMP(u->picked, 0, (int)levels->len - 1);
            config_set_effort(u->config, levels->pdata[idx]);
        }
        g_autofree char *ok = g_strdup_printf("Reasoning effort: %s", u->config->effort);
        open_page(u, CHAT);
        save_config_with_notice(u, ok);
    } else if (u->page == THEMES) {
        g_autoptr(GError) err = NULL;
        if (theme_save(u->picked, &err)) {
            u->saved_theme = u->picked;
        }
        open_page(u, CHAT);
        if (err) {
            notice(u, err->message);
        }
    } else if (u->page == PROVIDERS) {
        activate_provider_pick(u, false);
    } else if (u->page == PACKS) {
        toggle_pack_item(u);
    } else if (u->page == MODELS) {
        activate_model_pick(u);
    } else if (u->page == SUBAGENTS && u->subagents && u->subagent_detail_idx < 0 &&
               u->picked < (int)u->subagents->len) {
        const SubAgentSnapshot *sub = u->subagents->pdata[u->picked];
        open_subagent_chat(u, sub->name, sub->review_round);
    } else if (u->page == DIFF && u->diff_files && u->picked < (int)u->diff_files->len) {
        const DiffFileInfo *df = u->diff_files->pdata[u->picked];
        if (df && df->path) {
            g_free(u->diff_file);
            u->diff_file = g_strdup(df->path);
            u->scroll = 0;
            g_clear_pointer(&u->rows, g_ptr_array_unref);
            u->dirty = true;
        }
    } else if (u->page == SESSIONS && u->sessions && u->sessions->len) {
        if (u->work) {
            notice(u, "Stop the current turn before switching sessions.");
            return;
        }
        SessionInfo *s = u->sessions->pdata[u->picked];
        bool switching = s->id != u->session->id;
        bool ok = session_resume(u->session, s->id);
        open_page(u, CHAT);
        if (ok) {
            if (switching) {
                close_subagent_chat(u);
                agent_reset(u->agent);
                reset_input(u);
            }
            refresh(u);
        } else {
            notice(u, u->session->error);
        }
    }
}

static void modal_key(UI *u, ot_input_event e, const uint8_t *payload) {
    uint32_t code = e.code;
    if (u->page == CONNECT) {
        connect_modal_key(u, e, payload);
        return;
    }
    if (u->page == MODELS) {
        models_modal_key(u, e, payload);
        return;
    }
    if (u->page == PROVIDERS && u->prov_inline_edit) {
        if (code == OT_INPUT_KEY_ESCAPE) {
            u->prov_inline_edit = 0;
            return;
        }
        if (code == OT_INPUT_KEY_ENTER) {
            if (u->work) {
                notice(u, "Stop the current turn before changing provider settings.");
                u->prov_inline_edit = 0;
                return;
            }
            g_autofree char *val = g_strstrip(g_strdup(u->prov_edit_buf->str));
            if (u->prov_inline_edit == 1) {
                config_set_user_agent(u->config, val);
                save_config_with_notice(u, *val ? "Updated global User-Agent."
                                                : "Reset global User-Agent to default.");
            } else if (u->prov_inline_edit == 2) {
                if (!*val || g_ascii_strcasecmp(val, "auto") == 0 || strcmp(val, "0") == 0) {
                    config_set_context_window(u->config, 0);
                    save_config_with_notice(u, "Context window set to auto-detect.");
                } else {
                    int cw = atoi(val);
                    if (cw >= 4096 && cw <= 20000000) {
                        config_set_context_window(u->config, cw);
                        save_config_with_notice(u, "Updated context window.");
                    } else {
                        notice(u, "Expected 'auto' or 4096..20000000.");
                    }
                }
            }
            u->prov_inline_edit = 0;
            return;
        }
        edit_key(u, u->prov_edit_buf, &u->prov_edit_cursor, e, payload);
        return;
    }
    if (e.modifiers & OT_INPUT_MOD_CTRL) {
        return;
    }
    if (u->page == DIFF && u->diff_file &&
        (code == OT_INPUT_KEY_ESCAPE || code == OT_INPUT_KEY_BACKSPACE || code == 8)) {
        g_clear_pointer(&u->diff_file, g_free);
        g_clear_pointer(&u->rows, g_ptr_array_unref);
        u->scroll = 0;
        u->dirty = true;
        return;
    }
    uint32_t lkey = ctrl_latin_key(code);
    if (u->pending_delete_provider) {
        if (code == OT_INPUT_KEY_ESCAPE || lkey == 'n') {
            g_clear_pointer(&u->pending_delete_provider, g_free);
        } else if (lkey == 'y' || code == OT_INPUT_KEY_ENTER) {
            if (u->work) {
                g_clear_pointer(&u->pending_delete_provider, g_free);
                notice(u, "Stop the current turn before deleting a provider.");
                return;
            }
            g_autofree char *id = g_steal_pointer(&u->pending_delete_provider);
            config_delete_provider(u->config, id);
            agent_clear_gladius_session(u->agent);
            agent_sync_profile(u->agent);
            save_config_with_notice(u, "Deleted provider.");
            open_page(u, PROVIDERS);
        }
        return;
    }
    if (u->pending_delete) {
        if (code == OT_INPUT_KEY_ESCAPE || lkey == 'n') {
            u->pending_delete = 0;
        } else if (lkey == 'y' || code == OT_INPUT_KEY_ENTER) {
            if (u->work) {
                u->pending_delete = 0;
                notice(u, "Stop the current turn before deleting a session.");
                return;
            }
            bool deleting_open = u->pending_delete == u->session->id;
            bool ok = session_delete(u->session, u->pending_delete);
            open_page(u, ok ? SESSIONS : CHAT);
            if (ok) {
                if (deleting_open) {
                    close_subagent_chat(u);
                    agent_reset(u->agent);
                    reset_input(u);
                }
                refresh(u);
            } else {
                notice(u, u->session->error);
            }
        }
        return;
    }
    if (code == OT_INPUT_KEY_ESCAPE) {
        if (u->page == UPDATE) {
            if (u->update_work && u->update_work->is_apply) {
                return;
            }
            u->update_status.dismissed = true;
            open_page(u, CHAT);
            return;
        }
        if (u->page == PACKS && u->pack_detail_name) {
            close_pack_commands(u);
            return;
        }
        open_page(u, CHAT);
        return;
    }
    if (u->page == UPDATE) {
        if (code == OT_INPUT_KEY_ENTER && u->update_status.state == UPDATE_AVAILABLE &&
            !u->update_work) {
            update_apply_start(u);
            return;
        }
        if (lkey == 'r' && !u->update_work) {
            update_check_start(u, true);
            return;
        }
    }
    if (u->page == GLADIUS) {
        if (lkey == 'm') {
            if (u->work) {
                notice(u, "Stop the current turn first.");
                return;
            }
            ensure_gladius_provider_selected(u, "frontier");
            open_page(u, MODELS);
            return;
        }
        if (lkey == 'p') {
            if (!u->prepare_work) {
                start_prepare_work(u, 1, 1, false, NULL);
                g_clear_pointer(&u->rows, g_ptr_array_unref);
            }
            return;
        }
        if (lkey == 'c' && u->prepare_work) {
            prepare_work_cancel(u);
            g_clear_pointer(&u->rows, g_ptr_array_unref);
            return;
        }
        if (lkey == 'r') {
            start_gladius_info(u, true);
            g_clear_pointer(&u->rows, g_ptr_array_unref);
            return;
        }
        if (lkey == 'f') {
            if (u->work) {
                notice(u, "Stop the current turn before changing Gladius mode.");
                return;
            }
            ensure_gladius_provider_selected(u, NULL);
            config_set_model(u->config, "frontier");
            agent_clear_gladius_session(u->agent);
            agent_sync_profile(u->agent);
            save_config_with_notice(u, "Gladius switched to frontier mode.");
            g_clear_pointer(&u->rows, g_ptr_array_unref);
            return;
        }
        if (lkey == 'b') {
            if (u->work) {
                notice(u, "Stop the current turn before changing Gladius mode.");
                return;
            }
            ensure_gladius_provider_selected(u, NULL);
            config_set_model(u->config, "battle:a");
            agent_clear_gladius_session(u->agent);
            agent_sync_profile(u->agent);
            save_config_with_notice(u, "Gladius switched to single-channel battle:a.");
            g_clear_pointer(&u->rows, g_ptr_array_unref);
            return;
        }
        if (lkey == 'x') {
            int pruned = 0;
            g_autofree char *err = NULL;
            if (gladius_prune_prepared(u->config, &pruned, &err)) {
                g_autofree char *msg = g_strdup_printf("Pruned %d used prepared chat%s.", pruned,
                                                       pruned == 1 ? "" : "s");
                notice(u, msg);
                start_gladius_info(u, false);
            } else {
                notice(u, err ? err : "Failed to prune prepared chats.");
            }
            g_clear_pointer(&u->rows, g_ptr_array_unref);
            return;
        }
    }
    if (u->page == SUBAGENTS && u->subagent_detail_idx >= 0 &&
        (code == OT_INPUT_KEY_BACKSPACE || code == 8)) {
        u->subagent_detail_idx = -1;
        u->scroll = 0;
        g_clear_pointer(&u->rows, g_ptr_array_unref);
        u->dirty = true;
        return;
    }
    int delta = 0;
    if (code == OT_INPUT_KEY_UP || lkey == 'k') {
        delta = -1;
    }
    if (code == OT_INPUT_KEY_DOWN || lkey == 'j') {
        delta = 1;
    }
    if (code == OT_INPUT_KEY_PAGE_UP) {
        delta = -MAX(1, u->canvas.h - 8);
    }
    if (code == OT_INPUT_KEY_PAGE_DOWN) {
        delta = MAX(1, u->canvas.h - 8);
    }
    if ((u->page != THEMES && u->page != SESSIONS && u->page != EFFORT && u->page != PROVIDERS &&
         u->page != SUBAGENTS && u->page != PACKS &&
         !(u->page == DIFF && !u->diff_file)) ||
        (u->page == SUBAGENTS && u->subagent_detail_idx >= 0)) {
        if (code == OT_INPUT_KEY_HOME) {
            u->scroll = 0;
        } else if (code == OT_INPUT_KEY_END) {
            u->scroll = u->max_scroll;
        } else {
            u->scroll = CLAMP(u->scroll + delta, 0, u->max_scroll);
        }
        return;
    }
    if (code == OT_INPUT_KEY_HOME) {
        pick(u, 0);
        return;
    }
    if (code == OT_INPUT_KEY_END) {
        pick(u, 10000);
        return;
    }
    if (delta) {
        pick(u, u->picked + delta);
        return;
    }
    if (u->page == PROVIDERS) {
        int n = u->config->providers ? (int)u->config->providers->len : 0;
        if (code >= '1' && code <= '5') {
            ui_open_models_slot(u, (ModelSlot)(code - '1'));
            return;
        }
        if (lkey == 'u') {
            u->prov_inline_edit = 1;
            g_string_assign(u->prov_edit_buf,
                            u->config->user_agent ? u->config->user_agent : "");
            u->prov_edit_cursor = u->prov_edit_buf->len;
            return;
        }
        if (lkey == 'x') {
            u->prov_inline_edit = 2;
            if (!u->config->context_window_manual || u->config->context_window <= 0) {
                g_string_assign(u->prov_edit_buf, "auto");
            } else {
                g_string_printf(u->prov_edit_buf, "%d", u->config->context_window);
            }
            u->prov_edit_cursor = u->prov_edit_buf->len;
            return;
        }
        if (lkey == 'f') {
            open_page(u, EFFORT);
            return;
        }
        if (lkey == 't') {
            u->config->show_reasoning = !u->config->show_reasoning;
            save_config_with_notice(u, u->config->show_reasoning ? "Reasoning shown."
                                                                 : "Reasoning hidden.");
            return;
        }
        if (lkey == 'a' || code == '+') {
            open_page(u, CONNECT);
            return;
        }
        if (lkey == 'e' && u->picked < n) {
            ProviderConfig *p = u->config->providers->pdata[u->picked];
            open_page(u, CONNECT);
            open_connect_modal(u, p);
            return;
        }
        if (lkey == 'm' && u->picked < n) {
            activate_provider_pick(u, true);
            return;
        }
        if ((code == OT_INPUT_KEY_DELETE || lkey == 'd') && u->picked < n) {
            ProviderConfig *p = u->config->providers->pdata[u->picked];
            u->pending_delete_provider = g_strdup(p->id);
            return;
        }
    }
    if (u->page == SESSIONS && u->sessions && u->sessions->len &&
        (code == OT_INPUT_KEY_DELETE || lkey == 'd')) {
        SessionInfo *s = u->sessions->pdata[u->picked];
        u->pending_delete = s->id;
        return;
    }
    if (u->page == SUBAGENTS && u->subagent_detail_idx < 0 && u->subagents && u->subagents->len &&
        (code == OT_INPUT_KEY_DELETE || lkey == 'x') && u->picked < (int)u->subagents->len) {
        const SubAgentSnapshot *sub = u->subagents->pdata[u->picked];
        g_autofree char *msg = NULL;
        if (agent_stop_subagent(u->agent, sub->name, &msg)) {
            refresh_subagents(u);
            g_clear_pointer(&u->rows, g_ptr_array_unref);
            u->dirty = true;
            if (msg) {
                notice(u, msg);
            }
        }
        return;
    }
    if (u->page == PACKS) {
        if (code == ' ' || code == OT_INPUT_KEY_ENTER) {
            toggle_pack_item(u);
            return;
        }
        if (!u->pack_detail_name && (code == OT_INPUT_KEY_RIGHT || lkey == 'c')) {
            open_pack_commands(u, u->picked);
            return;
        }
        if (u->pack_detail_name &&
            (code == OT_INPUT_KEY_LEFT || code == OT_INPUT_KEY_BACKSPACE || code == 8)) {
            close_pack_commands(u);
            return;
        }
        if (lkey == 'r' && u->agent && u->agent->profile) {
            if (u->work) {
                notice(u, "Stop the current turn before reloading packs.");
                return;
            }
            profile_load_default_packs(u->agent->profile, u->session ? u->session->path : ".");
            agent_refresh_system_prompt(u->agent);
            g_clear_pointer(&u->pack_detail_name, g_free);
            pick(u, u->picked);
            notice(u, "Reloaded custom packs from disk.");
            return;
        }
        return;
    }
    if (u->page == THEMES && lkey == 'r') {
        int cn = theme_reload(u->session ? u->session->path : NULL);
        pick(u, u->picked);
        g_autofree char *m = g_strdup_printf("Reloaded themes (%d custom).", cn);
        notice(u, m);
        return;
    }
    if (code == OT_INPUT_KEY_ENTER) {
        activate_picker_item(u);
    }
}

static bool live_question(UI *u) {
    return u->page == CHAT && u->question && !u->work && !u->notice && u->input->str[0] != '/';
}

static void question_key(UI *u, ot_input_event e, const uint8_t *payload) {
    int custom = option_count(u);
    bool ctrl = (e.modifiers & OT_INPUT_MOD_CTRL) != 0;
    uint32_t ckey = ctrl ? ctrl_latin_key(e.code) : e.code;
    if (e.code == OT_INPUT_KEY_ESCAPE) {
        if (u->editing_answer) {
            u->editing_answer = false;
        } else {
            answer(u, true);
        }
    } else if (e.code == OT_INPUT_KEY_ENTER) {
        answer(u, false);
    } else if (ctrl && ckey == 'v') {
        clipboard_paste_start(u);
    } else if (u->editing_answer) {
        edit_key(u, u->custom, &u->custom_cursor, e, payload);
    } else if (e.code == OT_INPUT_KEY_DOWN || e.code == OT_INPUT_KEY_UP) {
        int total = custom + 1;
        u->option = (u->option + (e.code == OT_INPUT_KEY_DOWN ? 1 : total - 1)) % total;
    } else if (!e.modifiers && e.code >= '1' && e.code <= (uint32_t)('1' + custom)) {
        choose_option(u, (int)(e.code - '1'));
    } else if (e.code == ' ' && multi_question(u)) {
        choose_option(u, u->option);
    } else if (e.text_len && !(e.modifiers & OT_INPUT_MOD_CTRL)) {
        u->option = custom;
        u->editing_answer = true;
        edit_key(u, u->custom, &u->custom_cursor, e, payload);
    }
}

static void position_cursor_in_line_at(const GString *gs, size_t *cursor, size_t line_off,
                                       int rel_col) {
    line_off = MIN(line_off, gs->len);
    const char *p = gs->str + line_off;
    int col = 0;
    while (*p && *p != '\n' && col < rel_col) {
        gunichar ch = g_utf8_get_char(p);
        col += g_unichar_iswide(ch) ? 2 : 1;
        p = g_utf8_next_char(p);
    }
    *cursor = (size_t)(p - gs->str);
}

static void confirm_pending_delete(UI *u) {
    if (u->pending_delete_provider) {
        if (u->work) {
            g_clear_pointer(&u->pending_delete_provider, g_free);
            notice(u, "Stop the current turn before deleting a provider.");
            return;
        }
        g_autofree char *del_id = g_steal_pointer(&u->pending_delete_provider);
        if (config_delete_provider(u->config, del_id)) {
            agent_clear_gladius_session(u->agent);
            agent_sync_profile(u->agent);
            save_config_with_notice(u, "Provider removed.");
        }
        open_page(u, PROVIDERS);
    } else if (u->pending_delete) {
        if (u->work) {
            u->pending_delete = 0;
            notice(u, "Stop the current turn before deleting a session.");
            return;
        }
        int del_sid = u->pending_delete;
        u->pending_delete = 0;
        bool deleting_open = del_sid == u->session->id;
        bool ok = session_delete(u->session, del_sid);
        open_page(u, ok ? SESSIONS : CHAT);
        if (ok) {
            if (deleting_open) {
                close_subagent_chat(u);
                agent_reset(u->agent);
                reset_input(u);
            }
            refresh(u);
        } else {
            notice(u, u->session->error);
        }
    }
}

static bool in_area(Area a, int x, int y) {
    return x >= a.x && x < a.x + a.w && y >= a.y && y < a.y + a.h;
}

void key_event(UI *u, ot_input_event e, const uint8_t *payload) {
    if (u->quit) {
        return;
    }
    if (e.kind == OT_INPUT_MOUSE) {
        if (e.x != u->hover_x || e.y != u->hover_y) {
            u->hover_x = e.x;
            u->hover_y = e.y;
            // Live-preview themes on mouse hover too!
            if (u->page == THEMES) {
                for (guint i = 0; i < u->hits->len; i++) {
                    Hit hit = g_array_index(u->hits, Hit, i);
                    if (hit.action == HIT_MODAL_PICK && e.y == hit.y && e.x >= hit.x &&
                        e.x < hit.x + hit.w) {
                        pick(u, hit.arg);
                        break;
                    }
                }
            }
            u->dirty = true;
        }
        int matches[MAX_PALETTE_MATCHES];
        int count = u->page == CHAT ? palette(u, matches) : 0;
        int mcount = (!count && u->page == CHAT) ? mention_candidates(u) : 0;
        if (count || mcount) {
            Area a = u->command_items;
            int row = e.y - a.y;
            int total = count ? count : mcount;
            int item = (row >= 0 && row < a.h && e.x >= a.x && e.x < a.x + a.w)
                           ? u->command_first + row
                           : -1;
            if (e.action == OT_INPUT_MOUSE_DOWN && e.code == 0) {
                u->command_pressed = item + 1;
            }
            if (e.action == OT_INPUT_MOUSE_UP && e.code == 0) {
                if (item >= 0 && item < total && u->command_pressed == item + 1) {
                    if (count) {
                        u->selection = item;
                        submit(u);
                    } else {
                        apply_mention(u, item);
                    }
                }
                u->command_pressed = 0;
            }
            if (e.action == OT_INPUT_MOUSE_SCROLL && e.code < 2) {
                int *sel = count ? &u->selection : &u->mention_sel;
                *sel = CLAMP(*sel + (e.code ? 1 : -1), 0, total - 1);
            }
            u->dirty = true;
            return;
        }
        if (u->page == CHAT && u->notice) {
            if (e.action == OT_INPUT_MOUSE_UP && e.code == 0) {
                notice(u, NULL);
            }
            return;
        }
        if (scroll_mouse(u, e) || selection_mouse(u, e)) {
            return;
        }
        if (e.action == OT_INPUT_MOUSE_SCROLL && e.code < 2) {
            int delta = e.code == 0 ? -3 : 3;
            Area dock = u->ask_area;
            if (live_question(u) && in_area(dock, e.x, e.y)) {
                u->editing_answer = false;
                u->option = CLAMP(u->option + (e.code ? 1 : -1), 0, option_count(u));
            } else if (u->page == CHAT) {
                u->chat_scroll = CLAMP(u->chat_scroll - delta, 0, u->max_scroll);
                u->anchor_turn = 0;
                u->anchor_cmd = 0;
            } else if (u->page == STUDIO) {
                studio_scroll(u, delta);
            } else if (u->page == EDITOR) {
                editor_scroll(u, delta);
            } else if (u->page == THEMES || u->page == SESSIONS || u->page == MODELS ||
                       u->page == EFFORT || u->page == PROVIDERS || u->page == PACKS ||
                       (u->page == DIFF && !u->diff_file) ||
                       (u->page == SUBAGENTS && u->subagent_detail_idx < 0)) {
                pick(u, u->picked + delta);
            } else {
                u->scroll = CLAMP(u->scroll + delta, 0, u->max_scroll);
            }
            u->dirty = true;
        } else if (e.action == OT_INPUT_MOUSE_UP && e.code == 0) {
            // Check exact hit targets (reverse order so inline buttons inside rows win over full row!).
            bool handled = false;
            for (guint idx = u->hits->len; idx > 0; idx--) {
                Hit hit = g_array_index(u->hits, Hit, idx - 1);
                if (e.y == hit.y && e.x >= hit.x && e.x < hit.x + hit.w) {
                    handled = true;
                    switch (hit.action) {
                    case HIT_OPEN_PAGE:
                        if ((Page)hit.arg == STUDIO) {
                            studio_open(u, 0);
                        } else {
                            open_page(u, (Page)hit.arg);
                        }
                        break;
                    case HIT_RUN_CMD:
                        if (hit.cmd) {
                            run_slash_string(u, hit.cmd);
                        }
                        break;
                    case HIT_ACTIVITY:
                        toggle_activity(u, hit.arg, hit.y);
                        break;
                    case HIT_ASK:
                        if (u->question && !u->work) {
                            choose_option(u, hit.arg);
                        }
                        break;
                    case HIT_MODAL_PICK:
                        pick(u, hit.arg);
                        activate_picker_item(u);
                        break;
                    case HIT_MODAL_CLOSE:
                        if (u->pending_delete) {
                            u->pending_delete = 0;
                        } else if (u->pending_delete_provider) {
                            g_clear_pointer(&u->pending_delete_provider, g_free);
                        } else {
                            open_page(u, CHAT);
                        }
                        break;
                    case HIT_CONNECT_FIELD:
                        u->connect_focus = CLAMP(hit.arg, 0, 3);
                        position_cursor_in_line_at(u->connect_fields[u->connect_focus],
                                                   &u->connect_cursor[u->connect_focus], 0,
                                                   MAX(0, e.x - hit.x - 2));
                        break;
                    case HIT_CONNECT_PRESET:
                        connect_apply_preset(u, hit.arg);
                        break;
                    case HIT_CONNECT_SAVE:
                        connect_save_form(u);
                        break;
                    case HIT_PROVIDER_ADD:
                        open_page(u, CONNECT);
                        break;
                    case HIT_PROVIDER_EDIT:
                        if (u->config->providers && hit.arg >= 0 &&
                            hit.arg < (int)u->config->providers->len) {
                            ProviderConfig *p = u->config->providers->pdata[hit.arg];
                            open_page(u, CONNECT);
                            open_connect_modal(u, p);
                        }
                        break;
                    case HIT_PROVIDER_MODELS:
                        pick(u, hit.arg);
                        activate_provider_pick(u, true);
                        break;
                    case HIT_PROVIDER_DEL:
                        if (u->config->providers && hit.arg >= 0 &&
                            hit.arg < (int)u->config->providers->len) {
                            ProviderConfig *p = u->config->providers->pdata[hit.arg];
                            u->pending_delete_provider = g_strdup(p->id);
                        }
                        break;
                    case HIT_PACK_EXPAND:
                        open_pack_commands(u, hit.arg);
                        break;
                    case HIT_PACK_BACK:
                        close_pack_commands(u);
                        break;
                    case HIT_PACK_RELOAD:
                        if (u->work) {
                            notice(u, "Stop the current turn first.");
                        } else if (u->agent && u->agent->profile) {
                            profile_load_default_packs(u->agent->profile,
                                                       u->session ? u->session->path : ".");
                            agent_refresh_system_prompt(u->agent);
                            g_clear_pointer(&u->pack_detail_name, g_free);
                            pick(u, u->picked);
                            notice(u, "Reloaded custom packs from disk.");
                        }
                        break;
                    case HIT_SESSION_DEL:
                        if (u->sessions && hit.arg >= 0 && hit.arg < (int)u->sessions->len) {
                            SessionInfo *s = u->sessions->pdata[hit.arg];
                            u->pending_delete = s->id;
                        }
                        break;
                    case HIT_NOTICE_CLOSE:
                        notice(u, NULL);
                        break;
                    case HIT_COMPOSER:
                        u->mention_dismissed = false;
                        position_cursor_in_line_at(u->input, &u->cursor,
                                                   (size_t)MAX(0, hit.arg),
                                                   MAX(0, e.x - hit.x));
                        break;
                    case HIT_SHOW_STATUS:
                        show_status_notice(u);
                        break;
                    case HIT_MODELS_SWITCH_PROVIDER:
                        open_page(u, PROVIDERS);
                        break;
                    case HIT_DELETE_CONFIRM:
                        confirm_pending_delete(u);
                        break;
                    case HIT_CMD_TOGGLE: {
                        gpointer key = GINT_TO_POINTER(hit.arg);
                        if (g_hash_table_contains(u->expanded_cmds, key)) {
                            g_hash_table_remove(u->expanded_cmds, key);
                        } else {
                            g_hash_table_add(u->expanded_cmds, key);
                        }
                        if (u->chat_scroll == 0) {
                            // Pinned to the bottom: let the new content push the view down
                            // instead of anchoring the clicked row and getting stuck.
                            u->anchor_cmd = 0;
                            u->anchor_turn = 0;
                            u->chat_scroll = 0;
                        } else {
                            u->anchor_cmd = hit.arg;
                            u->anchor_y = hit.y;
                            u->anchor_turn = 0;
                        }
                        g_clear_pointer(&u->chat_rows, g_ptr_array_unref);
                        break;
                    }
                    case HIT_QUEUE_POP:
                    case HIT_QUEUE_CLEAR: {
                        g_autofree char *q = agent_queue_pop_all(u->agent);
                        if (q) {
                            if (u->input->len == 0) {
                                reset_input(u);
                                g_string_assign(u->input, q);
                                u->cursor = u->input->len;
                            } else if (hit.action == HIT_QUEUE_POP) {
                                reset_input(u);
                                g_string_assign(u->input, q);
                                u->cursor = u->input->len;
                            } else {
                                g_string_prepend_c(u->input, '\n');
                                g_string_prepend(u->input, q);
                                u->cursor = u->input->len;
                            }
                            u->copy_message = "Returned queued message to input";
                            u->copied_until = g_get_monotonic_time() + 1800000;
                        }
                        break;
                    }
                    case HIT_SCROLL_BOTTOM:
                        u->chat_scroll = 0;
                        u->anchor_turn = 0;
                        u->anchor_cmd = 0;
                        break;
                    case HIT_TOGGLE_REASONING:
                        u->config->show_reasoning = !u->config->show_reasoning;
                        config_save(u->config, NULL);
                        refresh(u);
                        break;
                    case HIT_SUBAGENT_INSPECT:
                    case HIT_SUBAGENT_CHAT:
                        if (u->subagents && hit.arg >= 0 && hit.arg < (int)u->subagents->len) {
                            const SubAgentSnapshot *sub = u->subagents->pdata[hit.arg];
                            open_subagent_chat(u, sub->name, sub->review_round);
                        }
                        break;
                    case HIT_SUBAGENT_CHAT_CLOSE:
                        close_subagent_chat(u);
                        break;
                    case HIT_SUBAGENT_STOP:
                        if (u->subagents && hit.arg >= 0 && hit.arg < (int)u->subagents->len) {
                            const SubAgentSnapshot *sub = u->subagents->pdata[hit.arg];
                            g_autofree char *msg = NULL;
                            if (agent_stop_subagent(u->agent, sub->name, &msg)) {
                                refresh_subagents(u);
                                g_clear_pointer(&u->rows, g_ptr_array_unref);
                                if (msg) {
                                    notice(u, msg);
                                }
                            }
                        } else if (hit.arg == -1 && u->viewing_subagent_name) {
                            g_autofree char *msg = NULL;
                            if (agent_stop_subagent(u->agent, u->viewing_subagent_name, &msg)) {
                                refresh_subagents(u);
                                if (msg) {
                                    notice(u, msg);
                                }
                            }
                        }
                        break;
                    case HIT_SUBAGENT_BACK:
                        if (u->page == SUBAGENTS) {
                            u->subagent_detail_idx = -1;
                            u->scroll = 0;
                            g_clear_pointer(&u->rows, g_ptr_array_unref);
                        }
                        break;
                    case HIT_MODELS_REFRESH:
                        start_model_fetch(u, true);
                        break;
                    case HIT_GLADIUS_PREPARE:
                        if (!u->prepare_work) {
                            start_prepare_work(u, 1, 1, false, NULL);
                        }
                        if (u->page != GLADIUS) {
                            open_page(u, GLADIUS);
                        } else {
                            g_clear_pointer(&u->rows, g_ptr_array_unref);
                        }
                        break;
                    case HIT_GLADIUS_PREPARE_CANCEL:
                        prepare_work_cancel(u);
                        g_clear_pointer(&u->rows, g_ptr_array_unref);
                        break;
                    case HIT_GLADIUS_REFRESH:
                        start_gladius_info(u, true);
                        g_clear_pointer(&u->rows, g_ptr_array_unref);
                        break;
                    case HIT_GLADIUS_PRUNE: {
                        int pruned = 0;
                        g_autofree char *err = NULL;
                        if (gladius_prune_prepared(u->config, &pruned, &err)) {
                            g_autofree char *msg = g_strdup_printf(
                                "Pruned %d used prepared chat%s.", pruned, pruned == 1 ? "" : "s");
                            notice(u, msg);
                            start_gladius_info(u, false);
                        } else {
                            notice(u, err ? err : "Failed to prune prepared chats.");
                        }
                        g_clear_pointer(&u->rows, g_ptr_array_unref);
                        break;
                    }
                    case HIT_GLADIUS_FRONTIER:
                        if (u->work) {
                            notice(u, "Stop the current turn first.");
                            break;
                        }
                        ensure_gladius_provider_selected(u, NULL);
                        config_set_model(u->config, "frontier");
                        agent_clear_gladius_session(u->agent);
                        agent_sync_profile(u->agent);
                        save_config_with_notice(u, "Gladius switched to frontier mode.");
                        g_clear_pointer(&u->rows, g_ptr_array_unref);
                        break;
                    case HIT_GLADIUS_BATTLE:
                        if (u->work) {
                            notice(u, "Stop the current turn first.");
                            break;
                        }
                        ensure_gladius_provider_selected(u, NULL);
                        config_set_model(u->config, "battle:a");
                        agent_clear_gladius_session(u->agent);
                        agent_sync_profile(u->agent);
                        save_config_with_notice(u, "Gladius switched to single-channel battle:a.");
                        g_clear_pointer(&u->rows, g_ptr_array_unref);
                        break;
                    case HIT_MODEL_SLOT:
                        u->model_slot = (ModelSlot)CLAMP(hit.arg, 0, MODEL_SLOT_COUNT - 1);
                        u->picked = 0;
                        rebuild_filtered_models(u);
                        break;
                    case HIT_PROV_ROLE:
                        ui_open_models_slot(u, (ModelSlot)CLAMP(hit.arg, 0, MODEL_SLOT_COUNT - 1));
                        break;
                    case HIT_PROV_EFFORT:
                        open_page(u, EFFORT);
                        break;
                    case HIT_PROV_UA:
                        u->prov_inline_edit = 1;
                        g_string_assign(u->prov_edit_buf,
                                        u->config->user_agent ? u->config->user_agent : "");
                        u->prov_edit_cursor = u->prov_edit_buf->len;
                        break;
                    case HIT_PROV_CTX:
                        u->prov_inline_edit = 2;
                        if (!u->config->context_window_manual || u->config->context_window <= 0) {
                            g_string_assign(u->prov_edit_buf, "auto");
                        } else {
                            g_string_printf(u->prov_edit_buf, "%d", u->config->context_window);
                        }
                        u->prov_edit_cursor = u->prov_edit_buf->len;
                        break;
                    case HIT_PROV_REASONING:
                        u->config->show_reasoning = !u->config->show_reasoning;
                        save_config_with_notice(u, u->config->show_reasoning ? "Reasoning shown."
                                                                             : "Reasoning hidden.");
                        break;
                    case HIT_PROV_AUTOTITLE:
                        u->config->auto_title = !u->config->auto_title;
                        save_config_with_notice(u, u->config->auto_title ? "Auto-title enabled."
                                                                         : "Auto-title disabled.");
                        break;
                    case HIT_UPDATE_APPLY:
                        update_apply_start(u);
                        break;
                    default:
                        if (!studio_handle_hit(u, hit, e)) {
                            editor_handle_hit(u, hit, e);
                        }
                        break;
                    case HIT_UPDATE_DISMISS:
                        u->update_status.dismissed = true;
                        open_page(u, CHAT);
                        break;
                    case HIT_UPDATE_CHECK:
                        update_check_start(u, true);
                        break;
                    }
                    break;
                }
            }
            // Clicking outside an open modal closes it cleanly (like desktop/web dialogs!).
            if (!handled && u->page != CHAT && u->modal_box.w > 0 &&
                !in_area(u->modal_box, e.x, e.y)) {
                open_page(u, CHAT);
            }
            u->dirty = true;
        }
        return;
    }
    if (e.kind == OT_INPUT_PASTE) {
        u->selected = (TextSelection){0};
        if (u->page == CHAT && u->viewing_subagent_name) {
            return;
        }
        if (u->page != CHAT && u->page != CONNECT && u->page != MODELS &&
            u->page != EDITOR && u->page != STUDIO && u->page != PROVIDERS) {
            return;
        }
        if (e.flags & OT_INPUT_PASTE_START) {
            g_byte_array_set_size(u->paste, 0);
            u->paste_too_large = false;
        }
        if (u->paste->len + e.text_len > MESSAGE_LIMIT) {
            u->paste_too_large = true;
        }
        if (!u->paste_too_large) {
            g_byte_array_append(u->paste, payload + e.text_offset, e.text_len);
        }
        if (e.flags & OT_INPUT_PASTE_END) {
            if (u->paste_too_large) {
                notice(u, "Paste exceeds 256 KiB; input left unchanged");
            } else if (u->paste->len) {
                paste_deliver(u, (const char *)u->paste->data, u->paste->len);
            }
        }
        u->dirty = true;
        return;
    }
    if (e.kind != OT_INPUT_KEY || e.action == OT_INPUT_KEY_RELEASE) {
        return;
    }
    int matches[MAX_PALETTE_MATCHES], count = palette(u, matches);
    int mcount = (!count && u->page == CHAT) ? mention_candidates(u) : 0;
    bool ctrl = (e.modifiers & OT_INPUT_MOD_CTRL) != 0;
    uint32_t ckey = ctrl ? ctrl_latin_key(e.code) : e.code;
    const char *s = u->input->str;
    u->dirty = true;
    bool selected = u->selected.dragged;
    u->selected = (TextSelection){0};
    if (selected && (e.code == OT_INPUT_KEY_ESCAPE || (ctrl && ckey == 'c'))) {
        return;
    }
    if (ctrl && ckey == 'q') {
        u->quit = true;
    } else if (u->page == STUDIO) {
        studio_key(u, e, payload);
    } else if (u->page == EDITOR) {
        editor_key(u, e, payload);
    } else if (ctrl && ckey == 'c') {
        // Ctrl+C clears the active input (never exits — use Ctrl+Q or /quit to exit!).
        if (u->page == CONNECT) {
            GString *f = u->connect_fields[u->connect_focus];
            if (f->len > 0) {
                g_string_truncate(f, 0);
                u->connect_cursor[u->connect_focus] = 0;
            } else {
                open_page(u, CHAT);
            }
        } else if (u->page == MODELS) {
            if (u->model_filter->len > 0) {
                g_string_truncate(u->model_filter, 0);
                u->model_filter_cursor = 0;
                rebuild_filtered_models(u);
            } else {
                open_page(u, CHAT);
            }
        } else if (u->page != CHAT) {
            open_page(u, CHAT);
        } else if (live_question(u) && u->editing_answer && u->custom->len > 0) {
            g_string_truncate(u->custom, 0);
            u->custom_cursor = 0;
        } else if (u->input->len > 0) {
            reset_input(u);
            g_clear_pointer(&u->draft, g_free);
            g_clear_pointer(&u->history_draft, g_free);
            u->history_index = (int)u->history->len;
            u->mention_dismissed = false;
            if (u->mention_matches) {
                g_ptr_array_set_size(u->mention_matches, 0);
            }
        } else if (agent_queue_len(u->agent) > 0) {
            g_autofree char *q = agent_queue_pop_all(u->agent);
            if (q && u->input->len == 0) {
                g_string_assign(u->input, q);
                u->cursor = u->input->len;
                u->copy_message = "Returned queued message to input";
            } else {
                u->copy_message = "Removed queued message";
            }
            u->copied_until = g_get_monotonic_time() + 1800000;
        } else if (u->work && u->work->kind != WORK_LOCAL) {
            agent_cancel(u->agent);
            u->interrupt_until = 0;
            g_free(u->status);
            u->status = g_strdup("Cancelling");
        } else {
            u->copy_message = "Use Ctrl+Q or /quit to exit";
            u->copied_until = g_get_monotonic_time() + 1800000;
        }
    } else if (u->page != CHAT) {
        modal_key(u, e, payload);
    } else if (u->viewing_subagent_name) {
        // Strict read-only viewer: no composer typing, no Enter submission, no direct messaging.
        if (e.code == OT_INPUT_KEY_ESCAPE || e.code == OT_INPUT_KEY_BACKSPACE || e.code == 8) {
            close_subagent_chat(u);
        } else if (e.code == OT_INPUT_KEY_UP || ckey == 'k') {
            u->chat_scroll = CLAMP(u->chat_scroll + 1, 0, u->max_scroll);
        } else if (e.code == OT_INPUT_KEY_DOWN || ckey == 'j') {
            u->chat_scroll = CLAMP(u->chat_scroll - 1, 0, u->max_scroll);
        } else if (e.code == OT_INPUT_KEY_PAGE_UP) {
            u->chat_scroll = CLAMP(u->chat_scroll + MAX(1, u->chat_area.h - 2), 0, u->max_scroll);
        } else if (e.code == OT_INPUT_KEY_PAGE_DOWN) {
            u->chat_scroll = CLAMP(u->chat_scroll - MAX(1, u->chat_area.h - 2), 0, u->max_scroll);
        } else if (e.code == OT_INPUT_KEY_HOME) {
            u->chat_scroll = u->max_scroll;
        } else if (e.code == OT_INPUT_KEY_END) {
            u->chat_scroll = 0;
        } else if ((ckey == 'x' || ckey == 'X') && u->subagent_chat && u->subagent_chat->meta &&
                   u->subagent_chat->meta->state == SUB_STATE_WORKING) {
            g_autofree char *msg = NULL;
            if (agent_stop_subagent(u->agent, u->viewing_subagent_name, &msg)) {
                refresh_subagents(u);
                if (msg) {
                    notice(u, msg);
                }
            }
        }
    } else if ((ctrl && ckey == 'p') ||
               (live_question(u) && !u->editing_answer && e.code == '/')) {
        if (u->input->len && !u->draft && *s != '/') {
            u->draft = g_strdup(s);
            u->draft_cursor = u->cursor;
        }
        reset_input(u);
        insert(u, u->input, &u->cursor, "/", 1);
    } else if ((e.code == OT_INPUT_KEY_ENTER && (e.modifiers & OT_INPUT_MOD_SHIFT)) ||
               (ctrl && ckey == 'j') || (e.raw_len == 1 && payload[e.raw_offset] == '\n')) {
        if (live_question(u)) {
            u->option = option_count(u);
            u->editing_answer = true;
            insert(u, u->custom, &u->custom_cursor, "\n", 1);
        } else {
            insert(u, u->input, &u->cursor, "\n", 1);
        }
    } else if (live_question(u)) {
        question_key(u, e, payload);
    } else if (e.code == OT_INPUT_KEY_ESCAPE) {
        // Priority order: Notice -> Command Palette -> @Mention -> Double-Esc turn interrupt!
        if (u->notice) {
            notice(u, NULL);
        } else if (*s == '/') {
            close_command_input(u);
        } else if (mcount > 0) {
            u->mention_dismissed = true;
            g_ptr_array_set_size(u->mention_matches, 0);
        } else if (agent_queue_len(u->agent) > 0) {
            g_autofree char *q = agent_queue_pop_all(u->agent);
            if (q && u->input->len == 0) {
                g_string_assign(u->input, q);
                u->cursor = u->input->len;
                u->copy_message = "Returned queued message to input";
            } else {
                u->copy_message = "Removed queued message";
            }
            u->copied_until = g_get_monotonic_time() + 1800000;
        } else if (u->work && u->work->kind != WORK_LOCAL) {
            gint64 now = g_get_monotonic_time();
            if (u->interrupt_until && now < u->interrupt_until) {
                agent_cancel(u->agent);
                u->interrupt_until = 0;
                g_free(u->status);
                u->status = g_strdup("Cancelling");
            } else {
                u->interrupt_until = now + 5000000; // 5s window (OpenCode double-Esc)
            }
        }
    } else if (e.code == OT_INPUT_KEY_ENTER) {
        if (u->notice && !u->input->len) {
            notice(u, NULL);
        } else {
            submit(u);
        }
    } else if (e.code == OT_INPUT_KEY_TAB && count) {
        complete_command(u, &commands[matches[MIN(u->selection, count - 1)]]);
    } else if (e.code == OT_INPUT_KEY_TAB && mcount) {
        apply_mention(u, u->mention_sel);
    } else if (e.code == OT_INPUT_KEY_UP && count) {
        u->selection = (u->selection + count - 1) % count;
    } else if (e.code == OT_INPUT_KEY_DOWN && count) {
        u->selection = (u->selection + 1) % count;
    } else if (e.code == OT_INPUT_KEY_UP && mcount) {
        u->mention_sel = (u->mention_sel + mcount - 1) % mcount;
    } else if (e.code == OT_INPUT_KEY_DOWN && mcount) {
        u->mention_sel = (u->mention_sel + 1) % mcount;
    } else if (e.code == OT_INPUT_KEY_PAGE_UP) {
        u->chat_scroll = CLAMP(u->chat_scroll + MAX(1, u->canvas.h - 8), 0, u->max_scroll);
        u->anchor_turn = 0;
        u->anchor_cmd = 0;
    } else if (e.code == OT_INPUT_KEY_PAGE_DOWN) {
        u->chat_scroll = CLAMP(u->chat_scroll - MAX(1, u->canvas.h - 8), 0, u->max_scroll);
        u->anchor_turn = 0;
        u->anchor_cmd = 0;
    } else if ((e.modifiers & OT_INPUT_MOD_ALT) && e.code == OT_INPUT_KEY_UP) {
        u->chat_scroll = CLAMP(u->chat_scroll + 3, 0, u->max_scroll);
        u->anchor_turn = 0;
        u->anchor_cmd = 0;
    } else if ((e.modifiers & OT_INPUT_MOD_ALT) && e.code == OT_INPUT_KEY_DOWN) {
        u->chat_scroll = CLAMP(u->chat_scroll - 3, 0, u->max_scroll);
        u->anchor_turn = 0;
        u->anchor_cmd = 0;
    } else if (ctrl && e.code == OT_INPUT_KEY_UP) {
        u->chat_scroll = CLAMP(u->chat_scroll + 3, 0, u->max_scroll);
        u->anchor_turn = 0;
        u->anchor_cmd = 0;
    } else if (e.code == OT_INPUT_KEY_HOME && !u->input->len && u->max_scroll > 0) {
        u->chat_scroll = u->max_scroll;
        u->anchor_turn = 0;
        u->anchor_cmd = 0;
    } else if ((e.code == OT_INPUT_KEY_END && !u->input->len && u->chat_scroll > 0) ||
               (ctrl && e.code == OT_INPUT_KEY_DOWN && u->chat_scroll > 0)) {
        u->chat_scroll = 0;
        u->anchor_turn = 0;
        u->anchor_cmd = 0;
    } else if (!ctrl && (e.code == OT_INPUT_KEY_UP || e.code == OT_INPUT_KEY_DOWN)) {
        if (e.code == OT_INPUT_KEY_DOWN && u->chat_scroll > 0 && !u->input->len &&
            u->history_index >= (int)u->history->len) {
            u->chat_scroll = 0;
            u->anchor_turn = 0;
            u->anchor_cmd = 0;
        } else if (e.code == OT_INPUT_KEY_UP && !u->input->len && agent_queue_len(u->agent) > 0) {
            g_autofree char *q = agent_queue_pop_last(u->agent);
            if (q) {
                g_string_assign(u->input, q);
                u->cursor = u->input->len;
            }
        } else if (!move_line(u->input, &u->cursor, e.code == OT_INPUT_KEY_DOWN)) {
            history_move(u, e.code == OT_INPUT_KEY_UP ? -1 : 1);
        }
    } else {
        u->mention_dismissed = false;
        edit_key(u, u->input, &u->cursor, e, payload);
    }
}

void ui_open_page(UI *u, Page page) {
    open_page(u, page);
}

void ui_notice(UI *u, const char *msg) {
    notice(u, msg);
}

void ui_save_config_with_notice(UI *u, const char *msg) {
    save_config_with_notice(u, msg);
}

void ui_edit_key(UI *u, GString *input, size_t *cursor, ot_input_event e, const uint8_t *payload) {
    edit_key(u, input, cursor, e, payload);
}

void ui_open_models_slot(UI *u, ModelSlot slot) {
    u->model_slot = (ModelSlot)CLAMP(slot, 0, MODEL_SLOT_COUNT - 1);
    open_page(u, MODELS);
}

void ui_persist_pack_and_cmd_toggles(UI *u) {
    if (!u || !u->config || !u->agent || !u->agent->profile) {
        return;
    }
    ProtocolProfile *prof = u->agent->profile;
    g_autoptr(GString) dis_packs = g_string_new(NULL);
    for (guint i = 0; prof->packs && i < prof->packs->len; i++) {
        const PackInfo *pk = prof->packs->pdata[i];
        if (pk->builtin && !pk->enabled) {
            if (config_is_gladius(u->config) && g_str_equal(pk->name, "vision")) {
                continue;
            }
            g_string_append_printf(dis_packs, "%s%s", dis_packs->len ? "," : "", pk->name);
        }
    }
    config_set_disabled_packs(u->config, dis_packs->str);
    config_save(u->config, NULL);
}

void ui_insert_text(UI *u, GString *target, size_t *cursor, const char *text, size_t len) {
    insert(u, target, cursor, text, len);
}
