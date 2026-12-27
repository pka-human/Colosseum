#include "core_loop.h"
#include <string.h>

CoreEffectClass core_effect_class_from_flags(unsigned flags) {
    if (flags & CMD_EFFECT_CLEANUP) {
        return CORE_EFFECT_CLEANUP;
    }
    if (flags & CMD_EFFECT_READ) {
        return CORE_EFFECT_READ;
    }
    if (flags & CMD_EFFECT_MUTATE) {
        return CORE_EFFECT_MUTATE;
    }
    if (flags & CMD_EFFECT_BASH) {
        return CORE_EFFECT_BASH;
    }
    if (flags & CMD_EFFECT_BG) {
        return CORE_EFFECT_BG;
    }
    if (flags & CMD_EFFECT_ASYNC_SPAWN) {
        return CORE_EFFECT_ASYNC_SPAWN;
    }
    return CORE_EFFECT_EXEC_OTHER;
}

CoreEffectClass core_classify_command_effect(const ProtocolProfile *prof, const char *cmd,
                                             const char *arg) {
    (void)arg;
    if (!cmd || !*cmd) {
        return CORE_EFFECT_EXEC_OTHER;
    }
    if (prof) {
        const CommandSpec *spec = profile_find_command(prof, cmd, strlen(cmd));
        if (spec && spec->effect_flags != 0) {
            return core_effect_class_from_flags(spec->effect_flags);
        }
    }
    return CORE_EFFECT_EXEC_OTHER;
}

bool core_batch_should_abort(const ProtocolProfile *prof, const char *failed_cmd,
                             const char *failed_arg, const char *err_body, const char *next_cmd,
                             const char *next_arg, bool cancelled) {
    if (cancelled || (err_body && strstr(err_body, "cancelled"))) {
        return true;
    }
    CoreEffectClass fcls = core_classify_command_effect(prof, failed_cmd, failed_arg);
    CoreEffectClass ncls = core_classify_command_effect(prof, next_cmd, next_arg);
    if (fcls == CORE_EFFECT_CLEANUP) {
        return false;
    }
    if (fcls == CORE_EFFECT_READ) {
        return ncls == CORE_EFFECT_MUTATE;
    }
    if (fcls == CORE_EFFECT_BASH) {
        if (err_body && g_str_has_prefix(err_body, "bash exit ")) {
            return ncls == CORE_EFFECT_MUTATE || ncls == CORE_EFFECT_BG ||
                   ncls == CORE_EFFECT_EXEC_OTHER || ncls == CORE_EFFECT_ASYNC_SPAWN;
        }
        return ncls != CORE_EFFECT_READ && ncls != CORE_EFFECT_CLEANUP;
    }
    if (fcls == CORE_EFFECT_ASYNC_SPAWN) {
        return ncls == CORE_EFFECT_MUTATE;
    }
    return ncls != CORE_EFFECT_READ && ncls != CORE_EFFECT_CLEANUP;
}

bool core_is_meta_command(const ProtocolProfile *prof, const char *name) {
    if (!name || !*name) {
        return false;
    }
    if (prof) {
        const CommandSpec *spec = profile_find_command(prof, name, strlen(name));
        if (spec) {
            return spec->turn_role != CMD_ROLE_ACTION;
        }
    }
    return g_str_equal(name, "end");
}

TurnEndPolicy core_effective_turn_end_policy(const ProtocolProfile *prof) {
    if (!prof) {
        return TURN_END_NO_ACTIONS;
    }
    if (prof->turn_end_policy != TURN_END_AUTO) {
        return prof->turn_end_policy;
    }
    if (prof->enable_say && prof->require_final_say) {
        return TURN_END_TERMINAL_CMD;
    }
    if (profile_has_terminal_command(prof)) {
        return TURN_END_TERMINAL_CMD;
    }
    return TURN_END_NO_ACTIONS;
}

#if COLO_CORE_WITH_LLM
static LlmResponse *http_transport_chat(GPtrArray *messages, const char *prompt_cache_key,
                                        const LlmCallbacks *cb, void *userdata) {
    const ColoConfig *cfg = userdata;
    return llm_chat_stream(cfg, messages, prompt_cache_key, cb);
}

ColoLlmTransport colo_llm_transport_http(const ColoConfig *cfg) {
    ColoLlmTransport t = {
        .chat_stream = http_transport_chat,
        .userdata = (void *)cfg,
    };
    return t;
}
#endif

ColoToolOutput *colo_tool_output_new(const char *kind, const char *body) {
    ColoToolOutput *ev = g_new0(ColoToolOutput, 1);
    ev->kind = g_strdup(kind ? kind : "out");
    ev->body = g_strdup(body ? body : "");
    return ev;
}

void colo_tool_output_free(gpointer data) {
    ColoToolOutput *ev = data;
    if (!ev) {
        return;
    }
    g_free(ev->kind);
    g_free(ev->body);
    g_free(ev);
}

void colo_core_tool_ctx_attach_image(ColoToolExecCtx *ctx, const char *url, const char *detail) {
    if (!ctx || !url || !*url) {
        return;
    }
    if (!ctx->pending_images) {
        ctx->pending_images = g_ptr_array_new_with_free_func(tool_image_free);
    }
    ToolImage *img = g_new0(ToolImage, 1);
    img->url = g_strdup(url);
    img->detail = (detail && *detail) ? g_strdup(detail) : NULL;
    g_ptr_array_add(ctx->pending_images, img);
}

struct ColoCoreEngine {
    ProtocolProfile *profile; // borrowed or owned? borrowed to match Agent pattern
    ColoLlmTransport transport;
    ColoHistoryStore store;
    bool has_store;
    ColoToolDispatchFn dispatch;
    void *dispatch_userdata;
    char *env_header;
    char *cache_key;
    char *last_error;
    char *pending_pause_reply;
    GPtrArray *pending_pause_images; // optional ToolImage*
    GPtrArray *history; // LlmMessage*
    GMutex queue_lock;
    GPtrArray *queued_users; // char*
    bool epoch_started;
    volatile gint cancel;
    ColoCoreStats stats;
};

ColoCoreEngine *colo_core_engine_new(ProtocolProfile *profile, const ColoLlmTransport *transport,
                                     const ColoHistoryStore *store, ColoToolDispatchFn dispatch,
                                     void *dispatch_userdata) {
    ColoCoreEngine *eng = g_new0(ColoCoreEngine, 1);
    eng->profile = profile;
    if (transport) {
        eng->transport = *transport;
    }
    if (store) {
        eng->store = *store;
        eng->has_store = true;
    }
    eng->dispatch = dispatch;
    eng->dispatch_userdata = dispatch_userdata;
    eng->history = g_ptr_array_new_with_free_func(llm_message_free);
    eng->queued_users = g_ptr_array_new_with_free_func(g_free);
    g_mutex_init(&eng->queue_lock);
    eng->stats.epoch = 1;
    eng->cache_key = g_strdup_printf("colo-core-e%d", eng->stats.epoch);
    return eng;
}

void colo_core_engine_free(ColoCoreEngine *eng) {
    if (!eng) {
        return;
    }
    if (eng->transport.free_userdata && eng->transport.userdata) {
        eng->transport.free_userdata(eng->transport.userdata);
    }
    if (eng->has_store && eng->store.free_userdata && eng->store.userdata) {
        eng->store.free_userdata(eng->store.userdata);
    }
    g_ptr_array_unref(eng->history);
    g_ptr_array_unref(eng->queued_users);
    g_mutex_clear(&eng->queue_lock);
    g_free(eng->env_header);
    g_free(eng->cache_key);
    g_free(eng->last_error);
    g_free(eng->pending_pause_reply);
    if (eng->pending_pause_images) {
        g_ptr_array_unref(eng->pending_pause_images);
    }
    g_free(eng);
}

void colo_core_engine_reset(ColoCoreEngine *eng) {
    if (!eng) {
        return;
    }
    g_ptr_array_set_size(eng->history, 0);
    g_mutex_lock(&eng->queue_lock);
    g_ptr_array_set_size(eng->queued_users, 0);
    g_mutex_unlock(&eng->queue_lock);
    eng->epoch_started = false;
    eng->stats.epoch++;
    g_free(eng->cache_key);
    eng->cache_key = g_strdup_printf("colo-core-e%d", eng->stats.epoch);
    g_clear_pointer(&eng->last_error, g_free);
    g_clear_pointer(&eng->pending_pause_reply, g_free);
    g_clear_pointer(&eng->pending_pause_images, g_ptr_array_unref);
    if (eng->transport.on_reset) {
        eng->transport.on_reset(eng->transport.userdata);
    }
    if (eng->has_store && eng->store.reset) {
        eng->store.reset(eng->store.userdata);
    }
}

void colo_core_engine_cancel(ColoCoreEngine *eng) {
    if (eng) {
        g_atomic_int_set(&eng->cancel, 1);
    }
}

void colo_core_engine_set_env_header(ColoCoreEngine *eng, const char *env_section) {
    if (!eng) {
        return;
    }
    g_free(eng->env_header);
    eng->env_header = (env_section && *env_section) ? g_strdup(env_section) : NULL;
}

void colo_core_engine_queue_push(ColoCoreEngine *eng, const char *text) {
    if (!eng || !text || !*text) {
        return;
    }
    g_mutex_lock(&eng->queue_lock);
    g_ptr_array_add(eng->queued_users, g_strdup(text));
    g_mutex_unlock(&eng->queue_lock);
}

guint colo_core_engine_queue_len(ColoCoreEngine *eng) {
    if (!eng) {
        return 0;
    }
    g_mutex_lock(&eng->queue_lock);
    guint n = eng->queued_users->len;
    g_mutex_unlock(&eng->queue_lock);
    return n;
}

const char *colo_core_engine_last_error(const ColoCoreEngine *eng) {
    return eng ? eng->last_error : NULL;
}

const ColoCoreStats *colo_core_engine_stats(const ColoCoreEngine *eng) {
    return eng ? &eng->stats : NULL;
}

static bool core_should_yield(void *ud) {
    ColoCoreEngine *eng = ud;
    return colo_core_engine_queue_len(eng) > 0;
}

static int drain_queued_users(ColoCoreEngine *eng, GString *dst) {
    g_mutex_lock(&eng->queue_lock);
    if (eng->queued_users->len == 0) {
        g_mutex_unlock(&eng->queue_lock);
        return 0;
    }
    int count = (int)eng->queued_users->len;
    for (guint i = 0; i < eng->queued_users->len; i++) {
        const char *q = eng->queued_users->pdata[i];
        g_autofree char *esc = tools_escape_sigils(q);
        if (dst->len && dst->str[dst->len - 1] != '\n') {
            g_string_append_c(dst, '\n');
        }
        g_string_append_printf(dst, "§user\n%s\n", esc);
    }
    g_ptr_array_set_size(eng->queued_users, 0);
    g_mutex_unlock(&eng->queue_lock);
    return count;
}

static void append_message(ColoCoreEngine *eng, const char *role, const char *content,
                           GPtrArray *images) {
    if (role && g_str_equal(role, "user") && eng->history->len > 0) {
        LlmMessage *last = eng->history->pdata[eng->history->len - 1];
        if (last && last->role && g_str_equal(last->role, "user")) {
            const char *add = content ? content : "";
            if (*add) {
                char *merged = (last->content && *last->content)
                                   ? g_strdup_printf("%s\n%s", last->content, add)
                                   : g_strdup(add);
                g_free(last->content);
                last->content = merged;
            }
            if (images && images->len > 0) {
                if (!last->images) {
                    last->images = g_ptr_array_new_with_free_func(tool_image_free);
                }
                for (guint i = 0; i < images->len; i++) {
                    const ToolImage *src = images->pdata[i];
                    ToolImage *cp = g_new0(ToolImage, 1);
                    cp->url = g_strdup(src->url);
                    cp->detail = g_strdup(src->detail);
                    g_ptr_array_add(last->images, cp);
                }
            }
            return;
        }
    }
    LlmMessage *m = llm_message_new(role, content);
    if (images && images->len > 0) {
        m->images = g_ptr_array_new_with_free_func(tool_image_free);
        for (guint i = 0; i < images->len; i++) {
            const ToolImage *src = images->pdata[i];
            ToolImage *cp = g_new0(ToolImage, 1);
            cp->url = g_strdup(src->url);
            cp->detail = g_strdup(src->detail);
            g_ptr_array_add(m->images, cp);
        }
    }
    g_ptr_array_add(eng->history, m);
}

static void ensure_epoch_prefix(ColoCoreEngine *eng) {
    if (eng->epoch_started) {
        return;
    }
    eng->epoch_started = true;
    g_autofree char *sys = prompt_build(eng->profile);
    if (sys && *sys) {
        append_message(eng, "system", sys, NULL);
    }
}

static void record_usage(ColoCoreEngine *eng, const LlmUsage *u) {
    if (!u) {
        return;
    }
    eng->stats.last_prompt_tokens = u->prompt_tokens;
    eng->stats.last_cached_tokens = u->cached_tokens;
    eng->stats.last_completion_tokens = u->completion_tokens;
    eng->stats.last_reasoning_tokens = u->reasoning_tokens;
    eng->stats.total_prompt_tokens += u->prompt_tokens;
    eng->stats.total_cached_tokens += u->cached_tokens;
    eng->stats.total_completion_tokens += u->completion_tokens;
    eng->stats.total_reasoning_tokens += u->reasoning_tokens;
}

typedef struct {
    ColoCoreEngine *eng;
    const ColoCoreCallbacks *cb;
    GString *line_buf;
    GString *say_buf;
    GString *plan_buf;
    GString *todo_buf;
    GString *reasoning_buf;
    bool in_say;
    bool in_plan;
    bool in_todo;
    bool saw_reasoning;
    bool saw_content;
    bool has_explicit_status;
} CoreLiveParse;

static void live_flush_atomic(CoreLiveParse *lp) {
    if (!lp->cb) {
        return;
    }
    if (lp->in_todo) {
        lp->in_todo = false;
        if (lp->todo_buf->len > 0 && lp->cb->on_todo_stream) {
            lp->cb->on_todo_stream(lp->todo_buf->str, lp->cb->userdata);
        }
    }
    if (lp->in_plan) {
        lp->in_plan = false;
        if (lp->plan_buf->len > 0 && lp->cb->on_plan_stream) {
            lp->cb->on_plan_stream(lp->plan_buf->str, lp->cb->userdata);
        }
    }
}

static void live_handle_line(CoreLiveParse *lp, const char *line) {
    if (!lp->cb) {
        return;
    }
    if (*line == '&') {
        size_t n = strcspn(line + 1, " \t\r");
        const CommandSpec *sp = profile_find_command(lp->eng->profile, line + 1, n);
        if (sp) {
            live_flush_atomic(lp);
            lp->in_say = false;
            const char *tail = line + 1 + n;
            while (*tail == ' ' || *tail == '\t') {
                tail++;
            }
            if (sp->group == CMD_GROUP_STATUS && *tail && lp->cb->on_status) {
                g_autofree char *st = g_strchomp(g_strdup(tail));
                lp->has_explicit_status = true;
                lp->cb->on_status(st, lp->cb->userdata);
            } else if (sp->group == CMD_GROUP_PLAN) {
                lp->in_plan = true;
                g_string_set_size(lp->plan_buf, 0);
                if (*tail) {
                    g_string_append(lp->plan_buf, tail);
                }
            } else if (sp->group == CMD_GROUP_TODO) {
                lp->in_todo = true;
                g_string_set_size(lp->todo_buf, 0);
            } else if (sp->group == CMD_GROUP_SAY || sp->partial_preview) {
                lp->in_say = true;
                if (*tail) {
                    if (lp->say_buf->len) {
                        g_string_append_c(lp->say_buf, '\n');
                    }
                    g_string_append(lp->say_buf, tail);
                    if (lp->cb->on_say_stream) {
                        lp->cb->on_say_stream(lp->say_buf->str, lp->cb->userdata);
                    }
                }
            } else if (sp->group == CMD_GROUP_ACTION && !lp->has_explicit_status &&
                       lp->cb->on_status) {
                g_autofree char *st = g_strdup_printf("Preparing &%s", sp->name);
                lp->cb->on_status(st, lp->cb->userdata);
            }
            return;
        }
    }
    if (lp->in_plan) {
        if (lp->plan_buf->len) {
            g_string_append_c(lp->plan_buf, '\n');
        }
        g_string_append(lp->plan_buf, line);
    } else if (lp->in_todo) {
        const char *item = line;
        while (*item == ' ' || *item == '\t') {
            item++;
        }
        if (g_str_has_prefix(item, "- [") || g_str_has_prefix(item, "* [")) {
            item += 2;
        }
        if ((g_str_has_prefix(item, "[ ] ") || g_str_has_prefix(item, "[~] ") ||
             g_str_has_prefix(item, "[x] ")) &&
            item[4]) {
            if (lp->todo_buf->len) {
                g_string_append_c(lp->todo_buf, '\n');
            }
            g_string_append(lp->todo_buf, item);
        }
    } else if (lp->in_say) {
        if (lp->say_buf->len) {
            g_string_append_c(lp->say_buf, '\n');
        }
        g_string_append(lp->say_buf, line);
        if (lp->cb->on_say_stream) {
            lp->cb->on_say_stream(lp->say_buf->str, lp->cb->userdata);
        }
    }
}

static void live_on_reasoning(const char *delta, size_t len, void *ud) {
    CoreLiveParse *lp = ud;
    g_string_append_len(lp->reasoning_buf, delta, (gssize)len);
    if (!lp->saw_reasoning) {
        lp->saw_reasoning = true;
        if (lp->cb && lp->cb->on_status && !lp->has_explicit_status) {
            lp->cb->on_status("Thinking", lp->cb->userdata);
        }
    }
    if (lp->cb && lp->cb->on_reasoning_stream) {
        lp->cb->on_reasoning_stream(lp->reasoning_buf->str, lp->cb->userdata);
    }
}

static void live_on_content(const char *delta, size_t len, void *ud) {
    CoreLiveParse *lp = ud;
    if (!lp->saw_content) {
        lp->saw_content = true;
        if (lp->cb && lp->cb->on_status && !lp->has_explicit_status) {
            lp->cb->on_status("Responding", lp->cb->userdata);
        }
    }
    g_string_append_len(lp->line_buf, delta, (gssize)len);
    char *nl;
    while ((nl = strchr(lp->line_buf->str, '\n')) != NULL) {
        size_t l = (size_t)(nl - lp->line_buf->str);
        g_autofree char *line = g_strndup(lp->line_buf->str, l);
        g_string_erase(lp->line_buf, 0, (gssize)(l + 1));
        if (l > 0 && line[l - 1] == '\r') {
            line[l - 1] = '\0';
        }
        live_handle_line(lp, line);
    }
    if (lp->in_say && lp->line_buf->len > 0 && lp->line_buf->str[0] != '&' &&
        lp->cb && lp->cb->on_say_stream) {
        g_autofree char *preview =
            lp->say_buf->len ? g_strdup_printf("%s\n%s", lp->say_buf->str, lp->line_buf->str)
                             : g_strdup(lp->line_buf->str);
        lp->cb->on_say_stream(preview, lp->cb->userdata);
    }
}

static void live_on_status(const char *status, void *ud) {
    CoreLiveParse *lp = ud;
    if (lp->cb && lp->cb->on_status && status && *status && !lp->has_explicit_status) {
        lp->cb->on_status(status, lp->cb->userdata);
    }
}

static void live_on_reset(const char *reason, void *ud) {
    CoreLiveParse *lp = ud;
    g_string_set_size(lp->line_buf, 0);
    g_string_set_size(lp->say_buf, 0);
    g_string_set_size(lp->plan_buf, 0);
    g_string_set_size(lp->todo_buf, 0);
    g_string_set_size(lp->reasoning_buf, 0);
    lp->in_say = false;
    lp->in_plan = false;
    lp->in_todo = false;
    lp->saw_reasoning = false;
    lp->saw_content = false;
    lp->has_explicit_status = false;
    if (lp->cb && lp->cb->on_status) {
        g_autofree char *st = g_strdup_printf("Resetting reply: %s", reason ? reason : "retry");
        lp->cb->on_status(st, lp->cb->userdata);
    }
}

static bool live_should_cancel(void *ud) {
    CoreLiveParse *lp = ud;
    return g_atomic_int_get(&lp->eng->cancel) != 0;
}

typedef struct {
    const char *name;
    const char *arg;
    char *err_body;
} CoreBatchFailure;

static void core_batch_failure_clear(gpointer data) {
    CoreBatchFailure *f = data;
    g_free(f->err_body);
}

static bool core_batch_blocked(const ProtocolProfile *prof, const GArray *failures,
                               const char *next_cmd, const char *next_arg, bool cancelled) {
    if (cancelled) {
        return true;
    }
    for (guint i = 0; i < failures->len; i++) {
        const CoreBatchFailure *f = &g_array_index(failures, CoreBatchFailure, i);
        if (core_batch_should_abort(prof, f->name, f->arg, f->err_body, next_cmd, next_arg,
                                    false)) {
            return true;
        }
    }
    return false;
}

static ColoCoreOutcome run_plain_chat(ColoCoreEngine *eng, const ColoCoreCallbacks *cb) {
    gint64 t0 = g_get_monotonic_time();
    CoreLiveParse lp = {
        .eng = eng,
        .cb = cb,
        .line_buf = g_string_new(NULL),
        .say_buf = g_string_new(NULL),
        .plan_buf = g_string_new(NULL),
        .todo_buf = g_string_new(NULL),
        .reasoning_buf = g_string_new(NULL),
    };
    LlmCallbacks lcb = {
        .on_status = live_on_status,
        .on_reasoning = live_on_reasoning,
        .should_cancel = live_should_cancel,
        .max_retries = 3,
        .userdata = &lp,
    };
    LlmResponse *resp = eng->transport.chat_stream(eng->history, eng->cache_key, &lcb,
                                                   eng->transport.userdata);
    gint64 elapsed = MAX(1, g_get_monotonic_time() - t0);
    g_string_free(lp.line_buf, true);
    g_string_free(lp.say_buf, true);
    g_string_free(lp.plan_buf, true);
    g_string_free(lp.todo_buf, true);
    g_string_free(lp.reasoning_buf, true);

    if (!resp || resp->cancelled || g_atomic_int_get(&eng->cancel)) {
        llm_response_free(resp);
        return COLO_OUTCOME_CANCELLED;
    }
    if (resp->error) {
        g_free(eng->last_error);
        eng->last_error = g_strdup(resp->error);
        llm_response_free(resp);
        return COLO_OUTCOME_ERROR;
    }
    record_usage(eng, &resp->usage);
    eng->stats.steps++;
    const char *text = resp->content ? resp->content : "";
    if (cb && cb->on_say_stream && *text) {
        cb->on_say_stream(text, cb->userdata);
    }
    append_message(eng, "assistant", text, NULL);
    if (eng->has_store && eng->store.commit_plain) {
        eng->store.commit_plain(text, resp->finish, resp->reasoning, elapsed, eng->store.userdata);
    }
    if (cb && cb->on_step_done) {
        cb->on_step_done(cb->userdata);
    }
    llm_response_free(resp);
    return COLO_OUTCOME_DONE;
}

static ColoCoreOutcome run_core_loop(ColoCoreEngine *eng, const ColoCoreCallbacks *cb) {
    if (!eng->transport.chat_stream) {
        g_free(eng->last_error);
        eng->last_error = g_strdup("No LLM transport configured");
        return COLO_OUTCOME_ERROR;
    }
    if (eng->profile && eng->profile->plain_chat) {
        return run_plain_chat(eng, cb);
    }

    int parse_errors = 0;
    int trunc_errors = 0;
    int nosay_errors = 0;

    for (;;) {
        if (g_atomic_int_get(&eng->cancel)) {
            return COLO_OUTCOME_CANCELLED;
        }
        gint64 t0 = g_get_monotonic_time();
        CoreLiveParse lp = {
            .eng = eng,
            .cb = cb,
            .line_buf = g_string_new(NULL),
            .say_buf = g_string_new(NULL),
            .plan_buf = g_string_new(NULL),
            .todo_buf = g_string_new(NULL),
            .reasoning_buf = g_string_new(NULL),
        };
        LlmCallbacks lcb = {
            .on_reasoning = live_on_reasoning,
            .on_content = live_on_content,
            .on_status = live_on_status,
            .on_reset = live_on_reset,
            .should_cancel = live_should_cancel,
            .userdata = &lp,
        };
        LlmResponse *resp = eng->transport.chat_stream(eng->history, eng->cache_key, &lcb,
                                                       eng->transport.userdata);
        if (lp.line_buf->len > 0) {
            if (lp.line_buf->str[lp.line_buf->len - 1] == '\r') {
                g_string_truncate(lp.line_buf, lp.line_buf->len - 1);
            }
            live_handle_line(&lp, lp.line_buf->str);
        }
        live_flush_atomic(&lp);
        g_string_free(lp.line_buf, true);
        g_string_free(lp.say_buf, true);
        g_string_free(lp.plan_buf, true);
        g_string_free(lp.todo_buf, true);
        g_string_free(lp.reasoning_buf, true);

        gint64 elapsed = MAX(1, g_get_monotonic_time() - t0);
        if (!resp || resp->cancelled || g_atomic_int_get(&eng->cancel)) {
            llm_response_free(resp);
            return COLO_OUTCOME_CANCELLED;
        }
        if (resp->error) {
            g_free(eng->last_error);
            eng->last_error = g_strdup(resp->error);
            llm_response_free(resp);
            return COLO_OUTCOME_ERROR;
        }
        record_usage(eng, &resp->usage);
        eng->stats.steps++;

        const char *raw = resp->content ? resp->content : "";
        Batch *batch = protocol_parse_with_profile(raw, strlen(raw), resp->finish, eng->profile);
        bool accepted = !batch->issue;
        g_autoptr(GPtrArray) tool_outputs = g_ptr_array_new_with_free_func(colo_tool_output_free);
        g_autoptr(GString) reply = g_string_new(NULL);

        TurnEndPolicy eff_policy = core_effective_turn_end_policy(eng->profile);
        if (batch->only_end) {
            int queued_n = drain_queued_users(eng, reply);
            if (queued_n == 0 &&
                (eff_policy == TURN_END_SINGLE_STEP ||
                 (eff_policy == TURN_END_NO_ACTIONS && eng->profile &&
                  eng->profile->allow_empty_end))) {
                append_message(eng, "assistant", raw, NULL);
                if (eng->has_store && eng->store.commit_turn) {
                    bool st_acc = true;
                    eng->store.commit_turn(raw, batch, resp->finish, resp->reasoning, tool_outputs,
                                           elapsed, &st_acc, eng->store.userdata);
                }
                if (cb && cb->on_step_done) {
                    cb->on_step_done(cb->userdata);
                }
                batch_free(batch);
                llm_response_free(resp);
                return COLO_OUTCOME_DONE;
            }
            if (queued_n > 0) {
                append_message(eng, "assistant", raw, NULL);
                append_message(eng, "user", reply->str, NULL);
                batch_free(batch);
                llm_response_free(resp);
                continue;
            }
        }

        if (!accepted) {
            if (eng->has_store && eng->store.commit_turn) {
                bool st_acc = false;
                eng->store.commit_turn(raw, batch, resp->finish, resp->reasoning, tool_outputs,
                                       elapsed, &st_acc, eng->store.userdata);
            }
            if (cb && cb->on_step_done) {
                cb->on_step_done(cb->userdata);
            }
            if (g_str_equal(batch->issue, "truncated")) {
                trunc_errors++;
                if (trunc_errors > 4) {
                    g_free(eng->last_error);
                    eng->last_error = g_strdup("Too many truncated responses");
                    batch_free(batch);
                    llm_response_free(resp);
                    return COLO_OUTCOME_ERROR;
                }
            } else {
                parse_errors++;
                if (parse_errors > 4) {
                    g_free(eng->last_error);
                    eng->last_error = g_strdup_printf("Protocol parse failure: %s",
                                                      batch->detail ? batch->detail : batch->issue);
                    batch_free(batch);
                    llm_response_free(resp);
                    return COLO_OUTCOME_ERROR;
                }
            }
            append_message(eng, "assistant", raw, NULL);
            g_autofree char *esc_detail = tools_escape_sigils(batch->detail ? batch->detail : "");
            g_string_append_printf(reply, "§err %s: %s\n", batch->issue, esc_detail);
            drain_queued_users(eng, reply);
            append_message(eng, "user", reply->str, NULL);
            batch_free(batch);
            llm_response_free(resp);
            continue;
        }

        // Execute accepted batch in order.
        parse_errors = 0;
        trunc_errors = 0;
        bool has_action = false;
        bool has_terminal = false;
        bool has_pause = false;
        bool ended_by_action = false;
        bool had_failure_or_skip = false;
        g_autoptr(GArray) failures = g_array_new(FALSE, TRUE, sizeof(CoreBatchFailure));
        g_array_set_clear_func(failures, core_batch_failure_clear);
        ColoToolExecCtx tctx = {
            .cancel_flag = &eng->cancel,
            .should_yield = core_should_yield,
            .yield_userdata = eng,
        };

        for (guint i = 0; i < batch->blocks->len; i++) {
            const Block *blk = batch->blocks->pdata[i];
            const CommandSpec *sp =
                eng->profile ? profile_find_command(eng->profile, blk->name, strlen(blk->name))
                             : NULL;
            CmdTurnRole role = sp ? sp->turn_role : CMD_ROLE_ACTION;
            if (role == CMD_ROLE_PASSIVE || role == CMD_ROLE_END) {
                continue;
            }
            if (role == CMD_ROLE_PAUSE) {
                has_pause = true;
                continue;
            }
            if (role == CMD_ROLE_TERMINAL) {
                has_terminal = true;
                continue;
            }
            has_action = true;
            if (core_batch_blocked(eng->profile, failures, blk->name, blk->argument,
                                   g_atomic_int_get(&eng->cancel) != 0)) {
                had_failure_or_skip = true;
                g_autofree char *skip_msg =
                    g_strdup_printf("%s skipped due to prior failure in batch", blk->name);
                g_ptr_array_add(tool_outputs, colo_tool_output_new("aborted", skip_msg));
                g_string_append_printf(reply, "§aborted %s\n", skip_msg);
                if (cb && cb->on_tool_result) {
                    cb->on_tool_result(blk->name, blk->argument ? blk->argument : "", "aborted",
                                       skip_msg, cb->userdata);
                }
                continue;
            }
            if (cb && cb->on_tool_start) {
                cb->on_tool_start(blk->name, blk->argument ? blk->argument : "",
                                  blk->body ? blk->body->str : "", cb->userdata);
            }
            const char *kind = "out";
            g_autofree char *raw_out = NULL;
            if (eng->dispatch) {
                raw_out = eng->dispatch(sp, blk, &tctx, &kind, eng->dispatch_userdata);
            } else {
                kind = "err";
                raw_out = g_strdup_printf("%s unavailable: no tool dispatcher registered",
                                          blk->name);
            }
            if (!kind) {
                kind = "out";
            }
            g_autofree char *esc_out = tools_escape_sigils(raw_out ? raw_out : "");
            g_ptr_array_add(tool_outputs, colo_tool_output_new(kind, esc_out));
            g_string_append_printf(reply, "§%s %s\n", kind, esc_out);
            if (cb && cb->on_tool_result) {
                cb->on_tool_result(blk->name, blk->argument ? blk->argument : "", kind, esc_out,
                                   cb->userdata);
            }
            if (g_str_equal(kind, "err")) {
                had_failure_or_skip = true;
                CoreBatchFailure f = {
                    .name = blk->name,
                    .arg = blk->argument,
                    .err_body = g_strdup(raw_out ? raw_out : ""),
                };
                g_array_append_val(failures, f);
            } else if (sp && sp->ends_turn_on_ok) {
                ended_by_action = true;
            }
        }

        append_message(eng, "assistant", raw, NULL);
        if (eng->has_store && eng->store.commit_turn) {
            bool st_acc = true;
            eng->store.commit_turn(raw, batch, resp->finish, resp->reasoning, tool_outputs, elapsed,
                                   &st_acc, eng->store.userdata);
        }
        if (cb && cb->on_step_done) {
            cb->on_step_done(cb->userdata);
        }

        int queued_n = drain_queued_users(eng, reply);
        if (tctx.pending_images && tctx.pending_images->len > 0) {
            if (reply->len == 0) {
                g_string_append(reply, "§out attached images\n");
            }
        }

        if (has_pause && queued_n == 0) {
            g_clear_pointer(&eng->pending_pause_reply, g_free);
            g_clear_pointer(&eng->pending_pause_images, g_ptr_array_unref);
            if (reply->len > 0) {
                eng->pending_pause_reply = g_strdup(reply->str);
            }
            if (tctx.pending_images && tctx.pending_images->len > 0) {
                eng->pending_pause_images = g_steal_pointer(&tctx.pending_images);
            } else {
                g_clear_pointer(&tctx.pending_images, g_ptr_array_unref);
            }
            batch_free(batch);
            llm_response_free(resp);
            return COLO_OUTCOME_PAUSED;
        }

        TurnEndPolicy policy = core_effective_turn_end_policy(eng->profile);
        bool clean_terminal = has_terminal && !had_failure_or_skip && queued_n == 0;
        bool clean_action_end = ended_by_action && !had_failure_or_skip && queued_n == 0;
        bool done_now = false;
        if (policy == TURN_END_SINGLE_STEP && queued_n == 0) {
            done_now = true;
        } else if (clean_terminal || clean_action_end) {
            done_now = true;
        } else if (policy == TURN_END_NO_ACTIONS && !has_action && queued_n == 0) {
            done_now = true;
        } else if (policy == TURN_END_TERMINAL_CMD && !has_action && !has_terminal &&
                   !ended_by_action && queued_n == 0 && nosay_errors < 1) {
            nosay_errors++;
            const CommandSpec *term_cmd =
                eng->profile ? profile_first_terminal_command(eng->profile) : NULL;
            if (term_cmd) {
                g_string_append_printf(reply, "§err noterminal: end your turn with &%s, then &end.\n",
                                       term_cmd->name);
            } else {
                done_now = true;
            }
        } else if (policy == TURN_END_TERMINAL_CMD && !has_action && !has_terminal &&
                   !ended_by_action && queued_n == 0) {
            done_now = true;
        }

        if (done_now) {
            g_clear_pointer(&tctx.pending_images, g_ptr_array_unref);
            batch_free(batch);
            llm_response_free(resp);
            return COLO_OUTCOME_DONE;
        }

        if (reply->len == 0) {
            g_string_append(reply, "§out ok\n");
        }
        append_message(eng, "user", reply->str, tctx.pending_images);
        g_clear_pointer(&tctx.pending_images, g_ptr_array_unref);
        batch_free(batch);
        llm_response_free(resp);
    }
}

ColoCoreOutcome colo_core_engine_run_user(ColoCoreEngine *eng, const char *user_text,
                                          const ColoCoreCallbacks *cb) {
    if (!eng) {
        return COLO_OUTCOME_ERROR;
    }
    g_atomic_int_set(&eng->cancel, 0);
    g_clear_pointer(&eng->last_error, g_free);
    g_clear_pointer(&eng->pending_pause_reply, g_free);
    g_clear_pointer(&eng->pending_pause_images, g_ptr_array_unref);
    bool first = !eng->epoch_started;
    ensure_epoch_prefix(eng);
    const char *ut = user_text ? user_text : "";
    if (eng->has_store && eng->store.append_user) {
        eng->store.append_user(ut, ut, eng->store.userdata);
    }
    if (eng->profile && eng->profile->plain_chat) {
        append_message(eng, "user", ut, NULL);
    } else if (first && eng->env_header && *eng->env_header) {
        g_autofree char *esc = tools_escape_sigils(ut);
        g_autofree char *msg = g_strdup_printf("%s\n§user\n%s", eng->env_header, esc);
        append_message(eng, "user", msg, NULL);
    } else {
        g_autofree char *esc = tools_escape_sigils(ut);
        g_autofree char *msg = g_strdup_printf("§user\n%s", esc);
        append_message(eng, "user", msg, NULL);
    }
    return run_core_loop(eng, cb);
}

ColoCoreOutcome colo_core_engine_run_event(ColoCoreEngine *eng, const char *source,
                                           const char *message, const ColoCoreCallbacks *cb) {
    if (!eng) {
        return COLO_OUTCOME_ERROR;
    }
    g_autofree char *evt =
        g_strdup_printf("[event:%s] %s", (source && *source) ? source : "api",
                        message ? message : "");
    return colo_core_engine_run_user(eng, evt, cb);
}

ColoCoreOutcome colo_core_engine_resume_pause(ColoCoreEngine *eng, const char *prompt_title,
                                              const char *answer, const ColoCoreCallbacks *cb) {
    if (!eng) {
        return COLO_OUTCOME_ERROR;
    }
    g_atomic_int_set(&eng->cancel, 0);
    g_clear_pointer(&eng->last_error, g_free);
    g_clear_pointer(&eng->pending_pause_reply, g_free);
    g_clear_pointer(&eng->pending_pause_images, g_ptr_array_unref);
    ensure_epoch_prefix(eng);
    g_autofree char *esc_q = tools_escape_sigils(prompt_title ? prompt_title : "");
    g_autofree char *esc_a = tools_escape_sigils(answer ? answer : "");
    g_autofree char *ans = g_strdup_printf("§answer %s\n%s", esc_q, esc_a);
    g_autofree char *msg = NULL;
    if (eng->pending_pause_reply && *eng->pending_pause_reply) {
        msg = g_strdup_printf("%s\n%s", eng->pending_pause_reply, ans);
    } else {
        msg = g_steal_pointer(&ans);
    }
    g_autoptr(GPtrArray) imgs = g_steal_pointer(&eng->pending_pause_images);
    g_clear_pointer(&eng->pending_pause_reply, g_free);
    append_message(eng, "user", msg, imgs);
    return run_core_loop(eng, cb);
}
