#include "ui.h"
#include <string.h>

const Command commands[] = {
    {"/connect", "Configure OpenAI endpoint & API key", false},
    {"/model", "Browse or switch the active model", false},
    {"/effort", "Set reasoning effort (off, low, medium, high)", false},
    {"/compact", "Compact conversation context into a new epoch", false},
    {"/status", "Show model, tokens, cache hit rate & stats", false},
    {"/thoughts", "Toggle reasoning display (/thoughts protocol)", false},
    {"/read", "Read a file or directory", true},
    {"/todo", "Open the current checklist", false},
    {"/activity", "Inspect the latest commands and results", false},
    {"/diff", "Review workspace Git changes", false},
    {"/theme", "Preview and select a color theme", false},
    {"/sessions", "Resume or delete a workspace session", false},
    {"/resume", "Open a session by number", true},
    {"/new", "Start an empty session", false},
    {"/motion", "Toggle UI animations", false},
    {"/help", "Show keys and shortcuts", false},
    {"/quit", "Close Colosseum", false},
    {"/exit", "Close Colosseum", false},
    {NULL, NULL, false}};

static const char *const EFFORT_LEVELS[] = {"off", "low", "medium", "high"};

int palette(UI *u, int *matches) {
    const char *s = u->input->str;
    if (*s != '/' || strpbrk(s, " \t\n")) {
        return 0;
    }
    int n = 0;
    for (int i = 0; commands[i].name; i++) {
        if (g_str_has_prefix(commands[i].name, s)) {
            matches[n++] = i;
        }
    }
    return n;
}

void refresh(UI *u) {
    int previous_question = u->question ? u->question->id : 0;
    u->question = NULL;
    g_clear_pointer(&u->events, g_ptr_array_unref);
    g_clear_pointer(&u->rows, g_ptr_array_unref);
    g_clear_pointer(&u->chat_rows, g_ptr_array_unref);
    g_clear_pointer(&u->sidebar_rows, g_ptr_array_unref);
    int conversation = u->session->id;
    bool same = u->conversation == conversation;
    g_autofree char *title = session_title(u->session);
    if (!same || g_strcmp0(title, u->title)) {
        g_free(u->title);
        u->title = g_steal_pointer(&title);
        u->title_start = g_get_monotonic_time();
    }
    if (!same) {
        u->anchor_turn = 0;
        u->sidebar_amount = 0;
        u->grabbing = false;
        u->reveal_turn = 0;
    }
    u->conversation = conversation;
    bool show_th = u->config && u->config->show_thoughts;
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
    g_free(u->todo);
    u->todo = session_latest(u->session, "todo");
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
    char *live_reasoning;
    char *summary;
    char *error;
    bool step_dirty;
    bool stored, accepted;
    AgentOutcome outcome;
    gint finished;
};

struct ModelFetchJob {
    ColoConfig *cfg_copy;
    GThread *thread;
    GPtrArray *models;
    char *error;
    gint finished;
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
    g_clear_pointer(&w->live_reasoning, g_free);
    w->step_dirty = true;
    g_mutex_unlock(&w->lock);
}

static gpointer run_work_thread(gpointer data) {
    TurnWork *w = data;
    AgentCallbacks cb = {
        .on_status = cb_on_status,
        .on_say_stream = cb_on_say,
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
        w->accepted = agent_compact(w->agent, "manual", &cb, &w->summary);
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
    g_free(u->status);
    u->status = g_strdup(kind == WORK_COMPACT ? "Compacting context" : "Thinking");
    g_clear_pointer(&u->live_say, g_free);
    g_clear_pointer(&u->live_reasoning, g_free);
    g_clear_pointer(&u->chat_rows, g_ptr_array_unref);
    u->work = work;
    work->thread = g_thread_new("agent-turn", run_work_thread, work);
    u->dirty = true;
}

static ColoConfig *config_clone_minimal(const ColoConfig *src) {
    ColoConfig *c = g_new0(ColoConfig, 1);
    c->base_url = g_strdup(src->base_url ? src->base_url : "");
    c->api_key = g_strdup(src->api_key ? src->api_key : "");
    c->model = g_strdup(src->model ? src->model : "");
    c->effort = g_strdup(src->effort ? src->effort : "off");
    return c;
}

static gpointer run_model_fetch(gpointer data) {
    ModelFetchJob *job = data;
    llm_fetch_models(job->cfg_copy, &job->models, &job->error);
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
    g_free(u->model_fetch->error);
    g_free(u->model_fetch);
    u->model_fetch = NULL;
}

static bool contains_ci(const char *hay, const char *needle) {
    if (!needle || !*needle) {
        return true;
    }
    g_autofree char *lh = g_ascii_strdown(hay ? hay : "", -1);
    g_autofree char *ln = g_ascii_strdown(needle, -1);
    return strstr(lh, ln) != NULL;
}

void rebuild_filtered_models(UI *u) {
    if (!u->filtered_models) {
        u->filtered_models = g_ptr_array_new_with_free_func(g_free);
    }
    g_ptr_array_set_size(u->filtered_models, 0);
    const char *q = u->model_filter ? u->model_filter->str : "";
    g_autoptr(GHashTable) seen = g_hash_table_new(g_str_hash, g_str_equal);

    // Current and recent models first.
    if (u->config && u->config->model && *u->config->model && contains_ci(u->config->model, q)) {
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

static void start_model_fetch(UI *u) {
    model_fetch_close(u);
    g_clear_pointer(&u->model_fetch_error, g_free);
    if (!u->config || !u->config->base_url || !*u->config->base_url) {
        u->model_fetch_error = g_strdup("No endpoint configured. Run /connect first, or type a model ID.");
        return;
    }
    ModelFetchJob *job = g_new0(ModelFetchJob, 1);
    job->cfg_copy = config_clone_minimal(u->config);
    u->model_fetch = job;
    job->thread = g_thread_new("fetch-models", run_model_fetch, job);
}

void work_tick(UI *u, gint64 now) {
    (void)now;
    if (u->model_fetch && g_atomic_int_get(&u->model_fetch->finished)) {
        g_thread_join(u->model_fetch->thread);
        g_clear_pointer(&u->fetched_models, g_ptr_array_unref);
        u->fetched_models = g_steal_pointer(&u->model_fetch->models);
        g_free(u->model_fetch_error);
        u->model_fetch_error = g_steal_pointer(&u->model_fetch->error);
        config_free(u->model_fetch->cfg_copy);
        g_free(u->model_fetch);
        u->model_fetch = NULL;
        rebuild_filtered_models(u);
        u->dirty = true;
    }

    if (!u->work) {
        return;
    }

    bool need_refresh = false;
    bool stream_changed = false;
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
        u->chat_scroll = 0;
    } else if (stream_changed) {
        g_clear_pointer(&u->chat_rows, g_ptr_array_unref);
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
    WorkKind kind = work->kind;
    AgentOutcome outcome = work->outcome;
    g_autofree char *err = g_steal_pointer(&work->error);
    g_autofree char *summary = g_steal_pointer(&work->summary);
    bool stored = work->stored;

    g_mutex_clear(&work->lock);
    g_free(work->raw);
    g_free(work->ask_title);
    g_free(work->live_status);
    g_free(work->live_say);
    g_free(work->live_reasoning);
    if (work->batch) {
        batch_free(work->batch);
    }
    g_free(work);
    u->work = NULL;

    g_clear_pointer(&u->live_say, g_free);
    g_clear_pointer(&u->live_reasoning, g_free);
    g_clear_pointer(&u->status, g_free);

    if (kind == WORK_LOCAL) {
        if (!stored) {
            notice(u, u->session->error);
        }
        u->say_turn = u->session->last_turn;
        u->say_start = g_get_monotonic_time();
    } else if (kind == WORK_COMPACT) {
        if (err) {
            notice(u, err);
        } else if (summary) {
            notice(u, summary);
        }
    } else {
        u->waiting_ask = (outcome == AGENT_WAITING_ASK);
        if (outcome == AGENT_CANCELLED) {
            notice(u, "Turn cancelled.");
        } else if (outcome == AGENT_ERROR && err) {
            notice(u, err);
        }
        u->say_turn = 0; // Already streamed live
    }
    refresh(u);
    u->chat_scroll = 0;
}

static void reset_input(UI *u) {
    g_string_truncate(u->input, 0);
    u->cursor = 0;
    u->selection = 0;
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

static void open_page(UI *u, Page page) {
    u->selected = (TextSelection){0};
    if (u->page == THEMES) {
        u->canvas.theme = u->saved_theme;
    }
    if (u->page == MODELS) {
        model_fetch_close(u);
    }
    u->pending_delete = 0;
    u->picked = 0;
    g_clear_pointer(&u->sessions, g_ptr_array_unref);
    if (u->page == DIFF) {
        diff_close(&u->diff);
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
    } else if (page == CONNECT) {
        g_string_assign(u->connect_fields[0],
                        u->config && u->config->base_url ? u->config->base_url : "");
        g_string_assign(u->connect_fields[1],
                        u->config && u->config->api_key ? u->config->api_key : "");
        g_string_assign(u->connect_fields[2],
                        u->config && u->config->model ? u->config->model : "");
        for (int i = 0; i < 3; i++) {
            u->connect_cursor[i] = u->connect_fields[i]->len;
        }
        u->connect_focus = 0;
    } else if (page == MODELS) {
        g_string_truncate(u->model_filter, 0);
        u->model_filter_cursor = 0;
        rebuild_filtered_models(u);
        start_model_fetch(u);
    } else if (page == EFFORT) {
        u->picked = 1;
        for (int i = 0; i < (int)G_N_ELEMENTS(EFFORT_LEVELS); i++) {
            if (u->config && u->config->effort && g_str_equal(u->config->effort, EFFORT_LEVELS[i])) {
                u->picked = i;
                break;
            }
        }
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

static void show_status_notice(UI *u) {
    const AgentStats *st = &u->agent->stats;
    int hit_pct = st->total_prompt_tokens > 0
                      ? (int)((st->total_cached_tokens * 100) / st->total_prompt_tokens)
                      : 0;
    g_autofree char *msg = g_strdup_printf(
        "Session status\n"
        "Endpoint:  %s\n"
        "Model:     %s   Effort: %s\n"
        "Thoughts:  display=%s   &thoughts=%s\n"
        "Epoch:     %d (compactions: %d, steps: %d)\n"
        "Tokens:    in %" G_GINT64_FORMAT " · out %" G_GINT64_FORMAT " · cached %" G_GINT64_FORMAT
        " (%d%%)\n"
        "Workspace: %s",
        *u->config->base_url ? u->config->base_url : "(not set — run /connect)",
        *u->config->model ? u->config->model : "(not set — run /model)",
        u->config->effort,
        u->config->show_thoughts ? "on" : "off",
        u->config->thoughts_protocol ? "on" : "off",
        st->epoch, st->compactions, st->steps,
        st->total_prompt_tokens, st->total_completion_tokens, st->total_cached_tokens, hit_pct,
        u->session->path);
    notice(u, msg);
}

void submit(UI *u) {
    int previous_session = u->session->id;
    int matches[32], count = palette(u, matches);
    if (count) {
        const Command *cmd = &commands[matches[MIN(u->selection, count - 1)]];
        complete_command(u, cmd);
        if (cmd->arg) {
            return;
        }
    }
    const char *s = u->input->str;
    if (!strcmp(s, "/quit") || !strcmp(s, "/exit") || !strcmp(s, "exit")) {
        u->quit = true;
        return;
    }
    if (!*s) {
        return;
    }
    if (u->work) {
        notice(u, "A turn is running. Press Esc to cancel, or wait for it to finish.");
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

    if (*s == '&') {
        open_page(u, CHAT);
        start_local_turn(u, s);
    } else if (*s != '/') {
        open_page(u, CHAT);
        if (!session_note(u->session, s)) {
            notice(u, u->session->error);
            refresh(u);
        } else {
            refresh(u);
            if (config_is_connected(u->config)) {
                start_agent_turn(u, WORK_AGENT_USER, s, NULL);
            } else {
                notice(u, "Saved to journal. Run /connect to configure an OpenAI endpoint & model.");
            }
        }
    } else {
        g_autofree char *copy = g_strdup(s);
        char *arg = strchr(copy, ' ');
        if (arg) {
            *arg++ = 0;
            arg = g_strstrip(arg);
        }
        if (!strcmp(copy, "/connect")) {
            if (arg && *arg) {
                g_autoptr(GPtrArray) toks = tools_tokenize(arg);
                if (toks->len >= 1) {
                    config_set_base_url(u->config, toks->pdata[0]);
                }
                if (toks->len >= 2) {
                    config_set_api_key(u->config, toks->pdata[1]);
                }
                if (toks->len >= 3) {
                    config_set_model(u->config, toks->pdata[2]);
                }
                g_autofree char *ok = g_strdup_printf("Connected to %s%s%s", u->config->base_url,
                                                      *u->config->model ? " · " : "",
                                                      u->config->model);
                save_config_with_notice(u, ok);
                if (!*u->config->model) {
                    open_page(u, MODELS);
                }
            } else {
                open_page(u, CONNECT);
            }
        } else if (!strcmp(copy, "/model")) {
            if (arg && *arg) {
                config_set_model(u->config, arg);
                g_autofree char *ok = g_strdup_printf("Model set to %s", u->config->model);
                save_config_with_notice(u, ok);
            } else {
                open_page(u, MODELS);
            }
        } else if (!strcmp(copy, "/effort")) {
            if (arg && *arg) {
                if (config_set_effort(u->config, arg)) {
                    g_autofree char *ok = g_strdup_printf("Reasoning effort: %s", u->config->effort);
                    save_config_with_notice(u, ok);
                } else {
                    notice(u, "Invalid effort. Choose: off, low, medium, or high.");
                }
            } else {
                open_page(u, EFFORT);
            }
        } else if (!strcmp(copy, "/compact")) {
            if (!u->agent->epoch_started) {
                notice(u, "Nothing to compact yet. Send a message first.");
            } else {
                open_page(u, CHAT);
                start_agent_turn(u, WORK_COMPACT, NULL, NULL);
            }
        } else if (!strcmp(copy, "/status")) {
            show_status_notice(u);
        } else if (!strcmp(copy, "/thoughts")) {
            if (arg && g_str_equal(arg, "protocol")) {
                u->config->thoughts_protocol = !u->config->thoughts_protocol;
                agent_sync_profile(u->agent);
                save_config_with_notice(
                    u, u->config->thoughts_protocol
                           ? "Protocol &thoughts enabled (applies to new epochs)"
                           : "Protocol &thoughts disabled (default)");
            } else if (arg && (g_str_equal(arg, "on") || g_str_equal(arg, "off"))) {
                u->config->show_thoughts = g_str_equal(arg, "on");
                save_config_with_notice(u, u->config->show_thoughts ? "Thoughts display enabled"
                                                                    : "Thoughts display hidden");
                refresh(u);
            } else {
                u->config->show_thoughts = !u->config->show_thoughts;
                save_config_with_notice(u, u->config->show_thoughts ? "Thoughts display enabled"
                                                                    : "Thoughts display hidden");
                refresh(u);
            }
        } else if (!strcmp(copy, "/read") && arg && *arg) {
            if (strpbrk(arg, "\r\n")) {
                notice(u, "/read takes a single path on one line");
                close_command_input(u);
                return;
            }
            g_autofree char *msg = g_strdup_printf("&read %s", arg);
            open_page(u, CHAT);
            start_local_turn(u, msg);
        } else if (!strcmp(copy, "/resume") && arg && *arg) {
            guint64 id;
            if (g_ascii_string_to_unsigned(arg, 10, 1, G_MAXINT, &id, NULL) &&
                session_resume(u->session, (int)id)) {
                agent_reset(u->agent);
                open_page(u, CHAT);
                refresh(u);
            } else {
                notice(u, "Session not found. Use /sessions to see available numbers.");
            }
        } else if (arg && *arg) {
            notice(u, "Unexpected argument. Type / to browse commands.");
        } else if (!strcmp(copy, "/todo") || !strcmp(copy, "/plan")) {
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
        } else if (!strcmp(copy, "/new")) {
            if (session_new(u->session)) {
                agent_reset(u->agent);
                open_page(u, CHAT);
                refresh(u);
            } else {
                notice(u, u->session->error);
            }
        } else if (!strcmp(copy, "/quit") || !strcmp(copy, "/exit")) {
            u->quit = true;
        } else if (!strcmp(copy, "/help")) {
            notice(u,
                   "Controls\n"
                   "/ or Ctrl+P     Open command palette        Esc   Cancel turn or close modal\n"
                   "Enter           Send message                Shift+Enter / Ctrl+J   New line\n"
                   "PgUp / PgDn     Scroll chat                 Drag text   Copy to clipboard\n"
                   "/connect        Set OpenAI URL & API key    /model      Browse or pick model\n"
                   "/effort         Set reasoning effort        /compact    Compact context\n"
                   "/status         Tokens & cache hit stats    /thoughts   Toggle reasoning view\n"
                   "Ctrl+Q          Quit Colosseum");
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
    return true;
}

static void pick(UI *u, int index) {
    int n = 0;
    if (u->page == THEMES) {
        n = theme_count;
    } else if (u->page == SESSIONS) {
        n = (int)u->sessions->len;
    } else if (u->page == MODELS) {
        n = u->filtered_models ? (int)u->filtered_models->len : 0;
    } else if (u->page == EFFORT) {
        n = (int)G_N_ELEMENTS(EFFORT_LEVELS);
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

static void edit_key(UI *u, GString *input, size_t *cursor, ot_input_event e,
                     const uint8_t *payload) {
    const char *s = input->str;
    bool ctrl = e.modifiers & OT_INPUT_MOD_CTRL;
    if (ctrl && e.code == 'u') {
        g_string_truncate(input, 0);
        *cursor = 0;
        u->selection = 0;
    } else if (e.code == OT_INPUT_KEY_LEFT && *cursor) {
        *cursor = (size_t)(g_utf8_prev_char(s + *cursor) - s);
    } else if (e.code == OT_INPUT_KEY_RIGHT && *cursor < input->len) {
        *cursor = (size_t)(g_utf8_next_char(s + *cursor) - s);
    } else if (e.code == OT_INPUT_KEY_HOME) {
        *cursor = 0;
    } else if (e.code == OT_INPUT_KEY_END) {
        *cursor = input->len;
    } else if (e.code == OT_INPUT_KEY_UP || e.code == OT_INPUT_KEY_DOWN) {
        move_line(input, cursor, e.code == OT_INPUT_KEY_DOWN);
    } else if (e.code == OT_INPUT_KEY_BACKSPACE && *cursor) {
        size_t prev = (size_t)(g_utf8_prev_char(s + *cursor) - s);
        g_string_erase(input, (gssize)prev, (gssize)(*cursor - prev));
        *cursor = prev;
        u->selection = 0;
    } else if (e.code == OT_INPUT_KEY_DELETE && *cursor < input->len) {
        g_string_erase(input, (gssize)*cursor,
                       (gssize)(g_utf8_next_char(s + *cursor) - (s + *cursor)));
    } else if (!ctrl && e.text_len) {
        insert(u, input, cursor, (const char *)payload + e.text_offset, e.text_len);
    }
}

static void connect_modal_key(UI *u, ot_input_event e, const uint8_t *payload) {
    bool ctrl = e.modifiers & OT_INPUT_MOD_CTRL;
    if (e.code == OT_INPUT_KEY_ESCAPE) {
        open_page(u, CHAT);
        return;
    }
    if (ctrl && e.code >= '1' && e.code <= '4') {
        static const char *const presets[] = {
            "https://api.openai.com/v1",
            "https://openrouter.ai/api/v1",
            "https://tokenharbor.ai/v1",
            "http://localhost:11434/v1"};
        g_string_assign(u->connect_fields[0], presets[e.code - '1']);
        u->connect_cursor[0] = u->connect_fields[0]->len;
        u->connect_focus = 1;
        return;
    }
    if (e.code == OT_INPUT_KEY_TAB || e.code == OT_INPUT_KEY_DOWN) {
        u->connect_focus = (u->connect_focus + 1) % 3;
        return;
    }
    if (e.code == OT_INPUT_KEY_UP) {
        u->connect_focus = (u->connect_focus + 2) % 3;
        return;
    }
    if (e.code == OT_INPUT_KEY_ENTER) {
        g_autofree char *url = g_strstrip(g_strdup(u->connect_fields[0]->str));
        g_autofree char *key = g_strstrip(g_strdup(u->connect_fields[1]->str));
        g_autofree char *mod = g_strstrip(g_strdup(u->connect_fields[2]->str));
        if (!*url) {
            u->connect_focus = 0;
            return;
        }
        config_set_base_url(u->config, url);
        config_set_api_key(u->config, key);
        if (*mod) {
            config_set_model(u->config, mod);
        }
        g_autofree char *ok = g_strdup_printf("Saved endpoint: %s%s%s", u->config->base_url,
                                              *u->config->model ? " · " : "", u->config->model);
        save_config_with_notice(u, ok);
        if (!*u->config->model) {
            open_page(u, MODELS);
        } else {
            open_page(u, CHAT);
        }
        return;
    }
    edit_key(u, u->connect_fields[u->connect_focus], &u->connect_cursor[u->connect_focus], e,
             payload);
}

static void models_modal_key(UI *u, ot_input_event e, const uint8_t *payload) {
    if (e.code == OT_INPUT_KEY_ESCAPE) {
        open_page(u, CHAT);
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
    if (e.code == OT_INPUT_KEY_ENTER) {
        const char *chosen = NULL;
        if (u->filtered_models && u->filtered_models->len > 0 &&
            u->picked < (int)u->filtered_models->len) {
            chosen = u->filtered_models->pdata[u->picked];
        } else if (u->model_filter->len > 0) {
            chosen = u->model_filter->str;
        }
        if (chosen && *chosen) {
            config_set_model(u->config, chosen);
            g_autofree char *ok = g_strdup_printf("Model set to %s", u->config->model);
            open_page(u, CHAT);
            save_config_with_notice(u, ok);
        } else {
            open_page(u, CHAT);
        }
        return;
    }
    edit_key(u, u->model_filter, &u->model_filter_cursor, e, payload);
    rebuild_filtered_models(u);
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
    if (e.modifiers & OT_INPUT_MOD_CTRL) {
        return;
    }
    if (u->pending_delete) {
        if (code == OT_INPUT_KEY_ESCAPE || code == 'n') {
            u->pending_delete = 0;
        } else if (code == 'y') {
            bool deleting_open = u->pending_delete == u->session->id;
            bool ok = session_delete(u->session, u->pending_delete);
            open_page(u, ok ? SESSIONS : CHAT);
            if (ok) {
                if (deleting_open) {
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
        open_page(u, CHAT);
        return;
    }
    int delta = 0;
    if (code == OT_INPUT_KEY_UP) {
        delta = -1;
    }
    if (code == OT_INPUT_KEY_DOWN) {
        delta = 1;
    }
    if (code == OT_INPUT_KEY_PAGE_UP) {
        delta = -MAX(1, u->canvas.h - 8);
    }
    if (code == OT_INPUT_KEY_PAGE_DOWN) {
        delta = MAX(1, u->canvas.h - 8);
    }
    if (u->page != THEMES && u->page != SESSIONS && u->page != EFFORT) {
        u->scroll = CLAMP(u->scroll + delta, 0, u->max_scroll);
        return;
    }
    if (delta) {
        pick(u, u->picked + delta);
        return;
    }
    if (u->page == EFFORT && code == OT_INPUT_KEY_ENTER) {
        int idx = CLAMP(u->picked, 0, (int)G_N_ELEMENTS(EFFORT_LEVELS) - 1);
        config_set_effort(u->config, EFFORT_LEVELS[idx]);
        g_autofree char *ok = g_strdup_printf("Reasoning effort: %s", u->config->effort);
        open_page(u, CHAT);
        save_config_with_notice(u, ok);
    } else if (u->page == THEMES && code == OT_INPUT_KEY_ENTER) {
        g_autoptr(GError) err = NULL;
        if (theme_save(u->picked, &err)) {
            u->saved_theme = u->picked;
        }
        open_page(u, CHAT);
        if (err) {
            notice(u, err->message);
        }
    } else if (u->page == SESSIONS && u->sessions->len) {
        SessionInfo *s = u->sessions->pdata[u->picked];
        if (code == OT_INPUT_KEY_DELETE) {
            u->pending_delete = s->id;
        }
        if (code == OT_INPUT_KEY_ENTER) {
            bool switching = s->id != u->session->id;
            bool ok = session_resume(u->session, s->id);
            open_page(u, CHAT);
            if (ok) {
                if (switching) {
                    agent_reset(u->agent);
                    reset_input(u);
                }
                refresh(u);
            } else {
                notice(u, u->session->error);
            }
        }
    }
}

static bool live_question(UI *u) {
    return u->page == CHAT && u->question && !u->work && !u->notice && u->input->str[0] != '/';
}

static void question_key(UI *u, ot_input_event e, const uint8_t *payload) {
    int custom = option_count(u);
    if (e.code == OT_INPUT_KEY_ESCAPE) {
        if (u->editing_answer) {
            u->editing_answer = false;
        } else {
            answer(u, true);
        }
    } else if (e.code == OT_INPUT_KEY_ENTER) {
        answer(u, false);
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

void key_event(UI *u, ot_input_event e, const uint8_t *payload) {
    if (u->quit) {
        return;
    }
    if (e.kind == OT_INPUT_MOUSE) {
        if (e.x != u->hover_x || e.y != u->hover_y) {
            u->hover_x = e.x;
            u->hover_y = e.y;
            u->dirty = true;
        }
        int matches[32];
        int count = u->page == CHAT ? palette(u, matches) : 0;
        if (count) {
            Area a = u->command_items;
            int row = e.y - a.y;
            int item = (row >= 0 && row < a.h && e.x >= a.x && e.x < a.x + a.w)
                           ? u->command_first + row
                           : -1;
            if (e.action == OT_INPUT_MOUSE_DOWN && e.code == 0) {
                u->command_pressed = item + 1;
            }
            if (e.action == OT_INPUT_MOUSE_UP && e.code == 0) {
                if (item >= 0 && item < count && u->command_pressed == item + 1) {
                    u->selection = item;
                    submit(u);
                }
                u->command_pressed = 0;
            }
            if (e.action == OT_INPUT_MOUSE_SCROLL && e.code < 2) {
                u->selection = CLAMP(u->selection + (e.code ? 1 : -1), 0, count - 1);
            }
            u->dirty = true;
            return;
        }
        if (u->pending_delete || (u->page == CHAT && u->notice)) {
            return;
        }
        if (scroll_mouse(u, e) || selection_mouse(u, e)) {
            return;
        }
        if (e.action == OT_INPUT_MOUSE_SCROLL && e.code < 2) {
            int delta = e.code == 0 ? -3 : 3;
            Area dock = u->ask_area;
            if (live_question(u) && e.x >= dock.x && e.x < dock.x + dock.w && e.y >= dock.y &&
                e.y < dock.y + dock.h) {
                u->editing_answer = false;
                u->option = CLAMP(u->option + (e.code ? 1 : -1), 0, option_count(u));
            } else if (u->page == CHAT) {
                u->chat_scroll = CLAMP(u->chat_scroll - delta, 0, u->max_scroll);
            } else if (u->page == THEMES || u->page == SESSIONS || u->page == MODELS ||
                       u->page == EFFORT) {
                pick(u, u->picked + delta);
            } else {
                u->scroll = CLAMP(u->scroll + delta, 0, u->max_scroll);
            }
            u->dirty = true;
        } else if (e.action == OT_INPUT_MOUSE_UP && e.code == 0) {
            for (guint i = 0; i < u->hits->len; i++) {
                Hit hit = g_array_index(u->hits, Hit, i);
                if (e.y == hit.y && e.x >= hit.x && e.x < hit.x + hit.w) {
                    if (u->page == SESSIONS || u->page == THEMES || u->page == MODELS ||
                        u->page == EFFORT) {
                        pick(u, hit.turn);
                    } else if (u->page == CONNECT) {
                        u->connect_focus = CLAMP(hit.turn, 0, 2);
                    } else if (hit.page == ASK) {
                        if (!u->question || u->work) {
                            break;
                        }
                        choose_option(u, hit.turn);
                    } else if (hit.page == ACTIVITY) {
                        if (!toggle_activity(u, hit.turn, hit.y)) {
                            notice(u, "Activity is available when the current turn finishes.");
                        }
                    } else {
                        open_page(u, hit.page);
                    }
                    break;
                }
            }
        }
        return;
    }
    if (e.kind == OT_INPUT_PASTE) {
        u->selected = (TextSelection){0};
        if (u->page != CHAT && u->page != CONNECT && u->page != MODELS) {
            return;
        }
        if (e.flags & OT_INPUT_PASTE_START) {
            g_byte_array_set_size(u->paste, 0);
            u->paste_too_large = false;
        }
        bool custom = u->page == CHAT && live_question(u);
        GString *target = u->page == CONNECT ? u->connect_fields[u->connect_focus]
                          : u->page == MODELS ? u->model_filter
                          : custom            ? u->custom
                                              : u->input;
        size_t *tcur = u->page == CONNECT ? &u->connect_cursor[u->connect_focus]
                       : u->page == MODELS ? &u->model_filter_cursor
                       : custom            ? &u->custom_cursor
                                           : &u->cursor;
        if (u->paste->len + e.text_len + target->len > MESSAGE_LIMIT) {
            u->paste_too_large = true;
        }
        if (!u->paste_too_large) {
            g_byte_array_append(u->paste, payload + e.text_offset, e.text_len);
        }
        if (e.flags & OT_INPUT_PASTE_END) {
            if (u->paste_too_large) {
                notice(u, "Paste exceeds 256 KiB; input left unchanged");
            } else if (u->paste->len) {
                g_autofree char *s = g_utf8_make_valid((const char *)u->paste->data, u->paste->len);
                char *to = s;
                for (const char *from = s; *from; from++) {
                    if (*from == '\r' || *from == '\n') {
                        if (u->page == CONNECT || u->page == MODELS) {
                            continue; // single-line fields
                        }
                        *to++ = '\n';
                        if (*from == '\r' && from[1] == '\n') {
                            from++;
                        }
                    } else {
                        *to++ = *from;
                    }
                }
                *to = 0;
                if (custom) {
                    u->editing_answer = true;
                    u->option = option_count(u);
                }
                insert(u, target, tcur, s, (size_t)(to - s));
                if (u->page == MODELS) {
                    rebuild_filtered_models(u);
                }
            }
        }
        u->dirty = true;
        return;
    }
    if (e.kind != OT_INPUT_KEY || e.action == OT_INPUT_KEY_RELEASE) {
        return;
    }
    int matches[32], count = palette(u, matches);
    bool ctrl = e.modifiers & OT_INPUT_MOD_CTRL;
    const char *s = u->input->str;
    u->dirty = true;
    bool selected = u->selected.dragged;
    u->selected = (TextSelection){0};
    if (selected && (e.code == OT_INPUT_KEY_ESCAPE || (ctrl && e.code == 'c'))) {
        return;
    }
    if (ctrl && e.code == 'q') {
        u->quit = true;
    } else if (ctrl && e.code == 'c') {
        if (u->work && u->work->kind != WORK_LOCAL) {
            agent_cancel(u->agent);
            g_free(u->status);
            u->status = g_strdup("Cancelling");
        } else {
            u->quit = true;
        }
    } else if (u->page != CHAT) {
        modal_key(u, e, payload);
    } else if (e.code == OT_INPUT_KEY_ESCAPE && u->work && u->work->kind != WORK_LOCAL) {
        agent_cancel(u->agent);
        g_free(u->status);
        u->status = g_strdup("Cancelling");
    } else if ((ctrl && e.code == 'p') ||
               (live_question(u) && !u->editing_answer && e.code == '/')) {
        if (u->input->len && !u->draft && *s != '/') {
            u->draft = g_strdup(s);
            u->draft_cursor = u->cursor;
        }
        reset_input(u);
        insert(u, u->input, &u->cursor, "/", 1);
    } else if ((e.code == OT_INPUT_KEY_ENTER && (e.modifiers & OT_INPUT_MOD_SHIFT)) ||
               (ctrl && e.code == 'j') || (e.raw_len == 1 && payload[e.raw_offset] == '\n')) {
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
        if (u->notice) {
            notice(u, NULL);
        } else if (*s == '/') {
            close_command_input(u);
        }
    } else if (e.code == OT_INPUT_KEY_ENTER) {
        submit(u);
    } else if (e.code == OT_INPUT_KEY_TAB && count) {
        complete_command(u, &commands[matches[MIN(u->selection, count - 1)]]);
    } else if (e.code == OT_INPUT_KEY_UP && count) {
        u->selection = (u->selection + count - 1) % count;
    } else if (e.code == OT_INPUT_KEY_DOWN && count) {
        u->selection = (u->selection + 1) % count;
    } else if (e.code == OT_INPUT_KEY_PAGE_UP) {
        u->chat_scroll = CLAMP(u->chat_scroll + MAX(1, u->canvas.h - 8), 0, u->max_scroll);
    } else if (e.code == OT_INPUT_KEY_PAGE_DOWN) {
        u->chat_scroll = CLAMP(u->chat_scroll - MAX(1, u->canvas.h - 8), 0, u->max_scroll);
    } else if (e.code == OT_INPUT_KEY_UP || e.code == OT_INPUT_KEY_DOWN) {
        if (!move_line(u->input, &u->cursor, e.code == OT_INPUT_KEY_DOWN)) {
            history_move(u, e.code == OT_INPUT_KEY_UP ? -1 : 1);
        }
    } else {
        edit_key(u, u->input, &u->cursor, e, payload);
    }
}
