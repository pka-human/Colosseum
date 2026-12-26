#pragma once
#ifndef COLO_CORE_WITH_LLM
#define COLO_CORE_WITH_LLM 1
#endif
#if COLO_CORE_WITH_LLM
#include "config.h"
#endif
#include "llm.h"
#include "profile.h"
#include "protocol.h"
#include <glib.h>
#include <stdbool.h>
#include <stddef.h>

typedef enum {
    CORE_EFFECT_READ = 0,
    CORE_EFFECT_MUTATE,
    CORE_EFFECT_BASH,
    CORE_EFFECT_BG,
    CORE_EFFECT_ASYNC_SPAWN,
    CORE_EFFECT_CLEANUP,
    CORE_EFFECT_EXEC_OTHER
} CoreEffectClass;

// Pure-protocol batch/turn helpers shared by ColoCoreEngine and Colosseum runtime Agent.
CoreEffectClass core_effect_class_from_flags(unsigned flags);
CoreEffectClass core_classify_command_effect(const ProtocolProfile *prof, const char *cmd,
                                             const char *arg);
bool core_batch_should_abort(const ProtocolProfile *prof, const char *failed_cmd,
                             const char *failed_arg, const char *err_body, const char *next_cmd,
                             const char *next_arg, bool cancelled);
bool core_is_meta_command(const ProtocolProfile *prof, const char *name);
TurnEndPolicy core_effective_turn_end_policy(const ProtocolProfile *prof);

// Pluggable LLM transport vtable (default HTTP wrapper: colo_llm_transport_http).
typedef struct {
    LlmResponse *(*chat_stream)(GPtrArray *messages, const char *prompt_cache_key,
                                const LlmCallbacks *cb, void *userdata);
    void (*on_reset)(void *userdata);
    void (*free_userdata)(void *userdata);
    void *userdata;
} ColoLlmTransport;

#if COLO_CORE_WITH_LLM
ColoLlmTransport colo_llm_transport_http(const ColoConfig *cfg);
#endif

// Tool output entry passed to ColoHistoryStore::commit_turn.
typedef struct {
    char *kind; // "out", "err", "aborted"
    char *body;
} ColoToolOutput;

ColoToolOutput *colo_tool_output_new(const char *kind, const char *body);
void colo_tool_output_free(gpointer data);

// Optional pluggable history store vtable (NULL = in-memory history only, zero SQLite).
typedef struct {
    bool (*append_user)(const char *display, const char *model, void *userdata);
    bool (*commit_turn)(const char *raw, const Batch *batch, Finish finish, const char *reasoning,
                        GPtrArray *tool_outputs, gint64 elapsed_us, bool *accepted_out,
                        void *userdata);
    bool (*commit_plain)(const char *content, Finish finish, const char *reasoning,
                         gint64 elapsed_us, void *userdata);
    void (*reset)(void *userdata);
    void (*free_userdata)(void *userdata);
    void *userdata;
} ColoHistoryStore;

// Minimal tool execution context passed to host dispatch callbacks.
typedef struct {
    volatile gint *cancel_flag;
    bool (*should_yield)(void *userdata);
    void *yield_userdata;
    GPtrArray *pending_images; // ToolImage* attached during tool execution
} ColoToolExecCtx;

void colo_core_tool_ctx_attach_image(ColoToolExecCtx *ctx, const char *url, const char *detail);

// Host tool executor callback. Returns newly g_malloc'd output string (may be unescaped;
// ColoCoreEngine always escapes sigils via tools_escape_sigils()).
typedef char *(*ColoToolDispatchFn)(const CommandSpec *spec, const Block *block,
                                    ColoToolExecCtx *ctx, const char **kind_out, void *userdata);

typedef enum {
    COLO_OUTCOME_DONE = 0,
    COLO_OUTCOME_PAUSED,
    COLO_OUTCOME_CANCELLED,
    COLO_OUTCOME_ERROR
} ColoCoreOutcome;

typedef struct {
    void (*on_status)(const char *status, void *userdata);
    void (*on_say_stream)(const char *say_text, void *userdata);
    void (*on_plan_stream)(const char *plan_text, void *userdata);
    void (*on_todo_stream)(const char *todo_text, void *userdata);
    void (*on_reasoning_stream)(const char *reasoning_text, void *userdata);
    void (*on_tool_start)(const char *name, const char *argument, const char *body, void *userdata);
    void (*on_tool_result)(const char *name, const char *argument, const char *kind,
                           const char *output, void *userdata);
    void (*on_step_done)(void *userdata);
    void *userdata;
} ColoCoreCallbacks;

typedef struct {
    int epoch;
    int steps;
    int last_prompt_tokens;
    int last_cached_tokens;
    int last_completion_tokens;
    int last_reasoning_tokens;
    gint64 total_prompt_tokens;
    gint64 total_completion_tokens;
    gint64 total_cached_tokens;
    gint64 total_reasoning_tokens;
} ColoCoreStats;

typedef struct ColoCoreEngine ColoCoreEngine;

ColoCoreEngine *colo_core_engine_new(ProtocolProfile *profile, const ColoLlmTransport *transport,
                                     const ColoHistoryStore *store, ColoToolDispatchFn dispatch,
                                     void *dispatch_userdata);
void colo_core_engine_free(ColoCoreEngine *eng);
void colo_core_engine_reset(ColoCoreEngine *eng);
void colo_core_engine_cancel(ColoCoreEngine *eng);
void colo_core_engine_set_env_header(ColoCoreEngine *eng, const char *env_section);
void colo_core_engine_queue_push(ColoCoreEngine *eng, const char *text);
guint colo_core_engine_queue_len(ColoCoreEngine *eng);
const char *colo_core_engine_last_error(const ColoCoreEngine *eng);
const ColoCoreStats *colo_core_engine_stats(const ColoCoreEngine *eng);

ColoCoreOutcome colo_core_engine_run_user(ColoCoreEngine *eng, const char *user_text,
                                          const ColoCoreCallbacks *cb);
ColoCoreOutcome colo_core_engine_run_event(ColoCoreEngine *eng, const char *source,
                                           const char *message, const ColoCoreCallbacks *cb);
ColoCoreOutcome colo_core_engine_resume_pause(ColoCoreEngine *eng, const char *prompt_title,
                                              const char *answer, const ColoCoreCallbacks *cb);
