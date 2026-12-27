#include "colo-core.h"
#include "core_loop.h"
#include <string.h>

#ifndef COLOSSEUM_VERSION
#define COLOSSEUM_VERSION "1.10.7"
#endif

struct ColoProfile {
    ProtocolProfile *inner;
};

struct ColoBatch {
    Batch *inner;
};

struct ColoToolContext {
    ColoToolExecCtx *inner;
};

typedef struct {
    ColoTransport transport;
    ColoToolFn tool_dispatch;
    void *tool_userdata;
} AbiEngineState;

struct ColoEngine {
    ColoCoreEngine *inner;
    AbiEngineState *state;
};

const char *colo_core_version(void) {
    return COLOSSEUM_VERSION;
}

int colo_core_abi_version(void) {
    return COLO_CORE_ABI_VERSION;
}

bool colo_core_has_builtin_llm(void) {
#if COLO_CORE_WITH_LLM
    return true;
#else
    return false;
#endif
}

char *colo_strdup(const char *s) {
    return g_strdup(s);
}

void colo_free(void *ptr) {
    g_free(ptr);
}

static Finish to_internal_finish(ColoFinish f) {
    switch (f) {
    case COLO_FINISH_COMPLETE:
        return COMPLETE;
    case COLO_FINISH_LENGTH:
        return LENGTH;
    case COLO_FINISH_STREAM_ERROR:
        return STREAM_ERROR;
    case COLO_FINISH_FILTER:
        return FILTER;
    default:
        return UNKNOWN;
    }
}

static CmdTurnRole to_internal_role(ColoTurnRole r) {
    switch (r) {
    case COLO_ROLE_PASSIVE:
        return CMD_ROLE_PASSIVE;
    case COLO_ROLE_PAUSE:
        return CMD_ROLE_PAUSE;
    case COLO_ROLE_TERMINAL:
        return CMD_ROLE_TERMINAL;
    case COLO_ROLE_END:
        return CMD_ROLE_END;
    default:
        return CMD_ROLE_ACTION;
    }
}

static TurnEndPolicy to_internal_policy(ColoTurnEndPolicy pol) {
    switch (pol) {
    case COLO_TURN_END_TERMINAL_CMD:
        return TURN_END_TERMINAL_CMD;
    case COLO_TURN_END_NO_ACTIONS:
        return TURN_END_NO_ACTIONS;
    case COLO_TURN_END_SINGLE_STEP:
        return TURN_END_SINGLE_STEP;
    default:
        return TURN_END_AUTO;
    }
}

static ColoOutcome from_internal_outcome(ColoCoreOutcome o) {
    switch (o) {
    case COLO_OUTCOME_DONE:
        return COLO_RESULT_DONE;
    case COLO_OUTCOME_PAUSED:
        return COLO_RESULT_PAUSED;
    case COLO_OUTCOME_CANCELLED:
        return COLO_RESULT_CANCELLED;
    default:
        return COLO_RESULT_ERROR;
    }
}

// ---------- Profile ----------

ColoProfile *colo_profile_new(const char *agent_name, const char *role_description) {
    ColoProfile *p = g_new0(ColoProfile, 1);
    p->inner = profile_new_minimal(agent_name, role_description);
    return p;
}

void colo_profile_free(ColoProfile *p) {
    if (!p) {
        return;
    }
    profile_free(p->inner);
    g_free(p);
}

void colo_profile_set_system_prompt(ColoProfile *p, const char *prompt, bool replace_defaults) {
    if (p && p->inner) {
        profile_set_system_prompt(p->inner, prompt, replace_defaults);
    }
}

void colo_profile_set_plain_chat(ColoProfile *p, bool plain_chat) {
    if (p && p->inner) {
        p->inner->plain_chat = plain_chat;
    }
}

void colo_profile_set_turn_control(ColoProfile *p, ColoTurnEndPolicy policy, bool allow_empty_end,
                                   bool no_workspace) {
    if (p && p->inner) {
        profile_set_turn_control(p->inner, to_internal_policy(policy), allow_empty_end,
                                 no_workspace);
    }
}

void colo_profile_add_command(ColoProfile *p, const char *name, const char *signature,
                              const char *description, bool takes_header, bool takes_body) {
    if (p && p->inner) {
        profile_add_custom_command(p->inner, name, signature, description, takes_header,
                                   takes_body);
    }
}

void colo_profile_set_command_control(ColoProfile *p, const char *name, ColoTurnRole role,
                                      bool ends_turn_on_ok, bool singleton, bool raw_body,
                                      uint32_t effect_flags) {
    if (p && p->inner) {
        profile_set_command_control(p->inner, name, to_internal_role(role), ends_turn_on_ok,
                                    singleton, raw_body, (unsigned)effect_flags);
    }
}

bool colo_profile_set_command_enabled(ColoProfile *p, const char *name, bool enabled) {
    return (p && p->inner) ? profile_set_command_enabled(p->inner, name, enabled) : false;
}

bool colo_profile_has_command(const ColoProfile *p, const char *name) {
    return (p && p->inner) ? profile_has_command(p->inner, name) : false;
}

char *colo_profile_build_prompt(const ColoProfile *p) {
    return (p && p->inner) ? prompt_build(p->inner) : NULL;
}

// ---------- Protocol ----------

ColoBatch *colo_protocol_parse(const ColoProfile *p, const char *data, size_t size,
                               ColoFinish finish) {
    if (!p || !p->inner) {
        return NULL;
    }
    ColoBatch *b = g_new0(ColoBatch, 1);
    b->inner = protocol_parse_with_profile(data ? data : "", data ? size : 0,
                                           to_internal_finish(finish),
                                           p->inner);
    return b;
}

void colo_batch_free(ColoBatch *b) {
    if (!b) {
        return;
    }
    if (b->inner) {
        batch_free(b->inner);
    }
    g_free(b);
}

bool colo_batch_ok(const ColoBatch *b) {
    return b && b->inner && !b->inner->issue;
}

bool colo_batch_only_end(const ColoBatch *b) {
    return b && b->inner && b->inner->only_end;
}

bool colo_batch_ended(const ColoBatch *b) {
    return b && b->inner && b->inner->ended;
}

const char *colo_batch_issue(const ColoBatch *b) {
    return (b && b->inner) ? b->inner->issue : NULL;
}

const char *colo_batch_detail(const ColoBatch *b) {
    return (b && b->inner) ? b->inner->detail : NULL;
}

size_t colo_batch_block_count(const ColoBatch *b) {
    return (b && b->inner && b->inner->blocks) ? b->inner->blocks->len : 0;
}

static const Block *batch_block_at(const ColoBatch *b, size_t index) {
    if (!b || !b->inner || !b->inner->blocks || index >= b->inner->blocks->len) {
        return NULL;
    }
    return b->inner->blocks->pdata[index];
}

const char *colo_batch_block_name(const ColoBatch *b, size_t index) {
    const Block *blk = batch_block_at(b, index);
    return blk ? blk->name : NULL;
}

const char *colo_batch_block_argument(const ColoBatch *b, size_t index) {
    const Block *blk = batch_block_at(b, index);
    return blk ? blk->argument : NULL;
}

const char *colo_batch_block_body(const ColoBatch *b, size_t index) {
    const Block *blk = batch_block_at(b, index);
    return (blk && blk->body) ? blk->body->str : "";
}

int colo_batch_block_line(const ColoBatch *b, size_t index) {
    const Block *blk = batch_block_at(b, index);
    return blk ? blk->line : 0;
}

char *colo_escape_sigils(const char *text) {
    return tools_escape_sigils(text);
}

// ---------- Transport ----------

#if COLO_CORE_WITH_LLM
static void free_owned_config(void *userdata) {
    config_free((ColoConfig *)userdata);
}

static bool http_abi_chat_marker(const ColoMessageView *messages, size_t message_count,
                                 const char *prompt_cache_key, const ColoStreamCallbacks *cb,
                                 ColoLlmResult *out_result, void *userdata) {
    (void)messages;
    (void)message_count;
    (void)prompt_cache_key;
    (void)cb;
    (void)out_result;
    (void)userdata;
    return false;
}
#endif

bool colo_transport_http_init(const ColoHttpLlmConfig *cfg, ColoTransport *out_transport) {
    if (!out_transport) {
        return false;
    }
    memset(out_transport, 0, sizeof(*out_transport));
#if COLO_CORE_WITH_LLM
    if (!cfg || !cfg->base_url || !*cfg->base_url || !cfg->model || !*cfg->model) {
        return false;
    }
    ColoConfig *owned = g_new0(ColoConfig, 1);
    owned->base_url = g_strdup(cfg->base_url);
    owned->api_key = g_strdup(cfg->api_key ? cfg->api_key : "");
    owned->model = g_strdup(cfg->model);
    owned->provider_kind = g_strdup((cfg->provider_kind && *cfg->provider_kind)
                                        ? cfg->provider_kind
                                        : config_detect_provider_kind(cfg->base_url));
    owned->effort = g_strdup((cfg->effort && *cfg->effort) ? cfg->effort : "medium");
    if (cfg->max_tokens > 0) {
        owned->max_tokens = cfg->max_tokens;
        owned->max_tokens_manual = true;
    }
    if (cfg->context_window > 0) {
        owned->context_window = cfg->context_window;
        owned->context_window_manual = true;
    }
    if (cfg->user_agent && *cfg->user_agent) {
        owned->user_agent = g_strdup(cfg->user_agent);
    }
    out_transport->chat_stream = http_abi_chat_marker;
    out_transport->free_userdata = free_owned_config;
    out_transport->userdata = owned;
    return true;
#else
    (void)cfg;
    return false;
#endif
}

typedef struct {
    const LlmCallbacks *inner;
} StreamCbWrap;

static void wrap_on_reasoning(const char *delta, size_t len, void *ud) {
    StreamCbWrap *w = ud;
    if (w->inner && w->inner->on_reasoning) {
        w->inner->on_reasoning(delta, len, w->inner->userdata);
    }
}

static void wrap_on_content(const char *delta, size_t len, void *ud) {
    StreamCbWrap *w = ud;
    if (w->inner && w->inner->on_content) {
        w->inner->on_content(delta, len, w->inner->userdata);
    }
}

static void wrap_on_status(const char *status, void *ud) {
    StreamCbWrap *w = ud;
    if (w->inner && w->inner->on_status) {
        w->inner->on_status(status, w->inner->userdata);
    }
}

static void wrap_on_reset(const char *reason, void *ud) {
    StreamCbWrap *w = ud;
    if (w->inner && w->inner->on_reset) {
        w->inner->on_reset(reason, w->inner->userdata);
    }
}

static bool wrap_should_cancel(void *ud) {
    StreamCbWrap *w = ud;
    return (w->inner && w->inner->should_cancel) ? w->inner->should_cancel(w->inner->userdata)
                                                 : false;
}

static LlmResponse *abi_transport_chat(GPtrArray *messages, const char *prompt_cache_key,
                                       const LlmCallbacks *cb, void *userdata) {
    AbiEngineState *st = userdata;
    guint n = messages ? messages->len : 0;
    ColoMessageView *views = n ? g_new0(ColoMessageView, n) : NULL;
    ColoImageView **img_arrays = n ? g_new0(ColoImageView *, n) : NULL;

    for (guint i = 0; i < n; i++) {
        const LlmMessage *m = messages->pdata[i];
        views[i].role = m->role;
        views[i].content = m->content;
        if (m->images && m->images->len > 0) {
            ColoImageView *iv = g_new0(ColoImageView, m->images->len);
            for (guint j = 0; j < m->images->len; j++) {
                const ToolImage *ti = m->images->pdata[j];
                iv[j].url = ti->url;
                iv[j].detail = ti->detail;
            }
            img_arrays[i] = iv;
            views[i].images = iv;
            views[i].image_count = m->images->len;
        }
    }

    StreamCbWrap cb_wrap = {.inner = cb};
    ColoStreamCallbacks scb = {
        .on_reasoning = wrap_on_reasoning,
        .on_content = wrap_on_content,
        .on_status = wrap_on_status,
        .on_reset = wrap_on_reset,
        .should_cancel = wrap_should_cancel,
        .userdata = &cb_wrap,
    };
    ColoLlmResult res = {0};
    res.finish = COLO_FINISH_UNKNOWN;
    bool ok = st->transport.chat_stream(views, n, prompt_cache_key, &scb, &res,
                                        st->transport.userdata);

    for (guint i = 0; i < n; i++) {
        g_free(img_arrays[i]);
    }
    g_free(img_arrays);
    g_free(views);

    LlmResponse *resp = g_new0(LlmResponse, 1);
    resp->content = g_strdup(res.content ? res.content : "");
    resp->reasoning = g_strdup(res.reasoning ? res.reasoning : "");
    resp->cancelled = res.cancelled;
    resp->finish = to_internal_finish(res.finish);
    resp->usage.prompt_tokens = res.usage.prompt_tokens;
    resp->usage.completion_tokens = res.usage.completion_tokens;
    resp->usage.total_tokens = res.usage.total_tokens;
    resp->usage.cached_tokens = res.usage.cached_tokens;
    resp->usage.reasoning_tokens = res.usage.reasoning_tokens;
    if (!ok && !res.cancelled && (!res.error || !*res.error)) {
        resp->error = g_strdup("LLM transport call failed");
    } else if (res.error && *res.error) {
        resp->error = g_strdup(res.error);
    }

    if (res.free_fields) {
        res.free_fields(&res, res.free_userdata);
    } else {
        g_free(res.content);
        g_free(res.reasoning);
        g_free(res.error);
    }
    return resp;
}

static void abi_transport_reset(void *userdata) {
    AbiEngineState *st = userdata;
    if (st && st->transport.on_reset) {
        st->transport.on_reset(st->transport.userdata);
    }
}

static void abi_transport_free(void *userdata) {
    AbiEngineState *st = userdata;
    if (!st) {
        return;
    }
    if (st->transport.free_userdata && st->transport.userdata) {
        st->transport.free_userdata(st->transport.userdata);
    }
    g_free(st);
}

// ---------- Tool context ----------

bool colo_tool_ctx_is_cancelled(const ColoToolContext *ctx) {
    return ctx && ctx->inner && ctx->inner->cancel_flag &&
           g_atomic_int_get(ctx->inner->cancel_flag) != 0;
}

bool colo_tool_ctx_should_yield(const ColoToolContext *ctx) {
    return ctx && ctx->inner && ctx->inner->should_yield &&
           ctx->inner->should_yield(ctx->inner->yield_userdata);
}

void colo_tool_ctx_attach_image(ColoToolContext *ctx, const char *url, const char *detail) {
    if (ctx && ctx->inner) {
        colo_core_tool_ctx_attach_image(ctx->inner, url, detail);
    }
}

static char *abi_tool_dispatch(const CommandSpec *spec, const Block *block, ColoToolExecCtx *ctx,
                               const char **kind_out, void *userdata) {
    (void)spec;
    AbiEngineState *st = userdata;
    if (!st || !st->tool_dispatch) {
        *kind_out = "err";
        return g_strdup_printf("%s unavailable: no tool dispatcher registered",
                               block && block->name ? block->name : "tool");
    }
    ColoBlockView bv = {
        .name = block ? block->name : "",
        .argument = (block && block->argument) ? block->argument : "",
        .body = (block && block->body) ? block->body->str : "",
        .line = block ? block->line : 0,
    };
    ColoToolContext tctx = {.inner = ctx};
    bool is_err = false;
    char *out = st->tool_dispatch(&bv, &tctx, &is_err, st->tool_userdata);
    *kind_out = is_err ? "err" : "out";
    return out ? out : g_strdup("");
}

// ---------- Engine callbacks wrapper ----------

typedef struct {
    const ColoCallbacks *inner;
} CoreCbWrap;

static void cb_status(const char *s, void *ud) {
    CoreCbWrap *w = ud;
    if (w->inner && w->inner->on_status) {
        w->inner->on_status(s, w->inner->userdata);
    }
}
static void cb_say(const char *s, void *ud) {
    CoreCbWrap *w = ud;
    if (w->inner && w->inner->on_say_stream) {
        w->inner->on_say_stream(s, w->inner->userdata);
    }
}
static void cb_plan(const char *s, void *ud) {
    CoreCbWrap *w = ud;
    if (w->inner && w->inner->on_plan_stream) {
        w->inner->on_plan_stream(s, w->inner->userdata);
    }
}
static void cb_todo(const char *s, void *ud) {
    CoreCbWrap *w = ud;
    if (w->inner && w->inner->on_todo_stream) {
        w->inner->on_todo_stream(s, w->inner->userdata);
    }
}
static void cb_reason(const char *s, void *ud) {
    CoreCbWrap *w = ud;
    if (w->inner && w->inner->on_reasoning_stream) {
        w->inner->on_reasoning_stream(s, w->inner->userdata);
    }
}
static void cb_tool_start(const char *n, const char *a, const char *b, void *ud) {
    CoreCbWrap *w = ud;
    if (w->inner && w->inner->on_tool_start) {
        w->inner->on_tool_start(n, a, b, w->inner->userdata);
    }
}
static void cb_tool_result(const char *n, const char *a, const char *kind, const char *out,
                           void *ud) {
    CoreCbWrap *w = ud;
    if (w->inner && w->inner->on_tool_result) {
        bool is_err = kind && g_str_equal(kind, "err");
        w->inner->on_tool_result(n, a, is_err, out, w->inner->userdata);
    }
}
static void cb_step_done(void *ud) {
    CoreCbWrap *w = ud;
    if (w->inner && w->inner->on_step_done) {
        w->inner->on_step_done(w->inner->userdata);
    }
}

static ColoCoreCallbacks make_core_cbs(CoreCbWrap *wrap, const ColoCallbacks *cb) {
    wrap->inner = cb;
    ColoCoreCallbacks out = {
        .on_status = cb_status,
        .on_say_stream = cb_say,
        .on_plan_stream = cb_plan,
        .on_todo_stream = cb_todo,
        .on_reasoning_stream = cb_reason,
        .on_tool_start = cb_tool_start,
        .on_tool_result = cb_tool_result,
        .on_step_done = cb_step_done,
        .userdata = wrap,
    };
    return out;
}

// ---------- Engine lifecycle & execution ----------

ColoEngine *colo_engine_new(ColoProfile *profile, const ColoTransport *transport,
                            ColoToolFn tool_dispatch, void *tool_userdata) {
    if (!profile || !profile->inner || !transport || !transport->chat_stream) {
        if (transport && transport->free_userdata && transport->userdata) {
            transport->free_userdata(transport->userdata);
        }
        return NULL;
    }
    AbiEngineState *st = g_new0(AbiEngineState, 1);
    st->transport = *transport;
    st->tool_dispatch = tool_dispatch;
    st->tool_userdata = tool_userdata;

    ColoLlmTransport tr = {0};
#if COLO_CORE_WITH_LLM
    if (transport->chat_stream == http_abi_chat_marker) {
        tr = colo_llm_transport_http((const ColoConfig *)transport->userdata);
        // Ownership of the ColoConfig stays in st->transport.userdata, freed by abi_transport_free().
        tr.free_userdata = NULL;
    } else
#endif
    {
        tr.chat_stream = abi_transport_chat;
        tr.on_reset = abi_transport_reset;
        tr.free_userdata = NULL;
        tr.userdata = st;
    }

    ColoEngine *eng = g_new0(ColoEngine, 1);
    eng->state = st;
    eng->inner = colo_core_engine_new(profile->inner, &tr, NULL, abi_tool_dispatch, st);
    return eng;
}

void colo_engine_free(ColoEngine *eng) {
    if (!eng) {
        return;
    }
    colo_core_engine_free(eng->inner);
    abi_transport_free(eng->state);
    g_free(eng);
}

void colo_engine_reset(ColoEngine *eng) {
    if (eng && eng->inner) {
        colo_core_engine_reset(eng->inner);
    }
}

void colo_engine_cancel(ColoEngine *eng) {
    if (eng && eng->inner) {
        colo_core_engine_cancel(eng->inner);
    }
}

void colo_engine_set_env_header(ColoEngine *eng, const char *env_section) {
    if (eng && eng->inner) {
        colo_core_engine_set_env_header(eng->inner, env_section);
    }
}

void colo_engine_queue_push(ColoEngine *eng, const char *text) {
    if (eng && eng->inner) {
        colo_core_engine_queue_push(eng->inner, text);
    }
}

size_t colo_engine_queue_len(const ColoEngine *eng) {
    return (eng && eng->inner) ? (size_t)colo_core_engine_queue_len(eng->inner) : 0;
}

const char *colo_engine_last_error(const ColoEngine *eng) {
    return (eng && eng->inner) ? colo_core_engine_last_error(eng->inner) : NULL;
}

void colo_engine_get_stats(const ColoEngine *eng, ColoStats *out_stats) {
    if (!out_stats) {
        return;
    }
    memset(out_stats, 0, sizeof(*out_stats));
    if (!eng || !eng->inner) {
        return;
    }
    const ColoCoreStats *s = colo_core_engine_stats(eng->inner);
    if (!s) {
        return;
    }
    out_stats->epoch = s->epoch;
    out_stats->steps = s->steps;
    out_stats->last_prompt_tokens = s->last_prompt_tokens;
    out_stats->last_cached_tokens = s->last_cached_tokens;
    out_stats->last_completion_tokens = s->last_completion_tokens;
    out_stats->last_reasoning_tokens = s->last_reasoning_tokens;
    out_stats->total_prompt_tokens = s->total_prompt_tokens;
    out_stats->total_completion_tokens = s->total_completion_tokens;
    out_stats->total_cached_tokens = s->total_cached_tokens;
    out_stats->total_reasoning_tokens = s->total_reasoning_tokens;
}

ColoOutcome colo_engine_run_user(ColoEngine *eng, const char *user_text, const ColoCallbacks *cb) {
    if (!eng || !eng->inner) {
        return COLO_RESULT_ERROR;
    }
    CoreCbWrap w;
    ColoCoreCallbacks ccb = make_core_cbs(&w, cb);
    return from_internal_outcome(colo_core_engine_run_user(eng->inner, user_text, cb ? &ccb : NULL));
}

ColoOutcome colo_engine_run_event(ColoEngine *eng, const char *source, const char *message,
                                  const ColoCallbacks *cb) {
    if (!eng || !eng->inner) {
        return COLO_RESULT_ERROR;
    }
    CoreCbWrap w;
    ColoCoreCallbacks ccb = make_core_cbs(&w, cb);
    return from_internal_outcome(
        colo_core_engine_run_event(eng->inner, source, message, cb ? &ccb : NULL));
}

ColoOutcome colo_engine_resume_pause(ColoEngine *eng, const char *prompt_title, const char *answer,
                                     const ColoCallbacks *cb) {
    if (!eng || !eng->inner) {
        return COLO_RESULT_ERROR;
    }
    CoreCbWrap w;
    ColoCoreCallbacks ccb = make_core_cbs(&w, cb);
    return from_internal_outcome(
        colo_core_engine_resume_pause(eng->inner, prompt_title, answer, cb ? &ccb : NULL));
}
