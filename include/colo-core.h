#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define COLO_CORE_ABI_VERSION 1

#if defined(COLO_CORE_STATIC)
#define COLO_CORE_API
#elif defined(_WIN32)
#if defined(COLO_CORE_BUILDING)
#define COLO_CORE_API __declspec(dllexport)
#else
#define COLO_CORE_API __declspec(dllimport)
#endif
#else
#define COLO_CORE_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

// ---------- Version, features & allocator helpers ----------

COLO_CORE_API const char *colo_core_version(void);
COLO_CORE_API int colo_core_abi_version(void);
COLO_CORE_API bool colo_core_has_builtin_llm(void);
COLO_CORE_API char *colo_strdup(const char *s);
COLO_CORE_API void colo_free(void *ptr);

// ---------- Opaque handles ----------

typedef struct ColoProfile ColoProfile;
typedef struct ColoBatch ColoBatch;
typedef struct ColoToolContext ColoToolContext;
typedef struct ColoEngine ColoEngine;

// ---------- Enums ----------

typedef enum {
    COLO_FINISH_COMPLETE = 0,
    COLO_FINISH_LENGTH,
    COLO_FINISH_STREAM_ERROR,
    COLO_FINISH_FILTER,
    COLO_FINISH_UNKNOWN
} ColoFinish;

typedef enum {
    COLO_ROLE_ACTION = 0,
    COLO_ROLE_PASSIVE,
    COLO_ROLE_PAUSE,
    COLO_ROLE_TERMINAL,
    COLO_ROLE_END
} ColoTurnRole;

typedef enum {
    COLO_TURN_END_AUTO = 0,
    COLO_TURN_END_TERMINAL_CMD,
    COLO_TURN_END_NO_ACTIONS,
    COLO_TURN_END_SINGLE_STEP
} ColoTurnEndPolicy;

typedef enum {
    COLO_EFFECT_NONE        = 0,
    COLO_EFFECT_READ        = 1u << 0,
    COLO_EFFECT_MUTATE      = 1u << 1,
    COLO_EFFECT_BASH        = 1u << 2,
    COLO_EFFECT_BG          = 1u << 3,
    COLO_EFFECT_ASYNC_SPAWN = 1u << 4,
    COLO_EFFECT_CLEANUP     = 1u << 5,
    COLO_EFFECT_EXEC_OTHER  = 1u << 6,
    COLO_EFFECT_NO_SUBAGENT = 1u << 7,
    COLO_EFFECT_SELF_AUTHOR = 1u << 8
} ColoEffectFlags;

typedef enum {
    COLO_RESULT_DONE = 0,
    COLO_RESULT_PAUSED,
    COLO_RESULT_CANCELLED,
    COLO_RESULT_ERROR
} ColoOutcome;

// ---------- Profile & prompt builder ----------

COLO_CORE_API ColoProfile *colo_profile_new(const char *agent_name, const char *role_description);
COLO_CORE_API void colo_profile_free(ColoProfile *p);
COLO_CORE_API void colo_profile_set_system_prompt(ColoProfile *p, const char *prompt,
                                                  bool replace_defaults);
COLO_CORE_API void colo_profile_set_plain_chat(ColoProfile *p, bool plain_chat);
COLO_CORE_API void colo_profile_set_turn_control(ColoProfile *p, ColoTurnEndPolicy policy,
                                                 bool allow_empty_end, bool no_workspace);
COLO_CORE_API void colo_profile_add_command(ColoProfile *p, const char *name,
                                            const char *signature, const char *description,
                                            bool takes_header, bool takes_body);
COLO_CORE_API void colo_profile_set_command_control(ColoProfile *p, const char *name,
                                                    ColoTurnRole role, bool ends_turn_on_ok,
                                                    bool singleton, bool raw_body,
                                                    uint32_t effect_flags);
COLO_CORE_API bool colo_profile_set_command_enabled(ColoProfile *p, const char *name, bool enabled);
COLO_CORE_API bool colo_profile_has_command(const ColoProfile *p, const char *name);
// Returns a newly allocated system prompt string; release with colo_free().
COLO_CORE_API char *colo_profile_build_prompt(const ColoProfile *p);

// ---------- Protocol parser & escaping ----------

COLO_CORE_API ColoBatch *colo_protocol_parse(const ColoProfile *p, const char *data, size_t size,
                                             ColoFinish finish);
COLO_CORE_API void colo_batch_free(ColoBatch *b);
COLO_CORE_API bool colo_batch_ok(const ColoBatch *b);
COLO_CORE_API bool colo_batch_only_end(const ColoBatch *b);
COLO_CORE_API bool colo_batch_ended(const ColoBatch *b);
COLO_CORE_API const char *colo_batch_issue(const ColoBatch *b);
COLO_CORE_API const char *colo_batch_detail(const ColoBatch *b);
COLO_CORE_API size_t colo_batch_block_count(const ColoBatch *b);
COLO_CORE_API const char *colo_batch_block_name(const ColoBatch *b, size_t index);
COLO_CORE_API const char *colo_batch_block_argument(const ColoBatch *b, size_t index);
COLO_CORE_API const char *colo_batch_block_body(const ColoBatch *b, size_t index);
COLO_CORE_API int colo_batch_block_line(const ColoBatch *b, size_t index);
// Escapes column-0 '&<cmd>' and '§' sigils in untrusted tool text; release with colo_free().
COLO_CORE_API char *colo_escape_sigils(const char *text);

// ---------- LLM transport & built-in HTTP client ----------

typedef struct {
    const char *url;
    const char *detail;
} ColoImageView;

typedef struct {
    const char *role;
    const char *content;
    const ColoImageView *images;
    size_t image_count;
} ColoMessageView;

typedef struct {
    int prompt_tokens;
    int completion_tokens;
    int total_tokens;
    int cached_tokens;
    int reasoning_tokens;
} ColoUsage;

typedef struct {
    void (*on_reasoning)(const char *delta, size_t len, void *userdata);
    void (*on_content)(const char *delta, size_t len, void *userdata);
    void (*on_status)(const char *status, void *userdata);
    void (*on_reset)(const char *reason, void *userdata);
    bool (*should_cancel)(void *userdata);
    void *userdata;
} ColoStreamCallbacks;

typedef struct ColoLlmResult {
    char *content;
    char *reasoning;
    char *error;
    ColoFinish finish;
    ColoUsage usage;
    bool cancelled;
    // Optional custom releaser for content/reasoning/error. When NULL, colo_free() is used.
    void (*free_fields)(struct ColoLlmResult *res, void *userdata);
    void *free_userdata;
} ColoLlmResult;

typedef bool (*ColoLlmChatFn)(const ColoMessageView *messages, size_t message_count,
                              const char *prompt_cache_key, const ColoStreamCallbacks *cb,
                              ColoLlmResult *out_result, void *userdata);

typedef struct {
    ColoLlmChatFn chat_stream;
    void (*on_reset)(void *userdata);
    void (*free_userdata)(void *userdata);
    void *userdata;
} ColoTransport;

typedef struct {
    const char *provider_kind; // "openai", "anthropic", "google", or NULL to auto-detect from base_url
    const char *base_url;
    const char *api_key;
    const char *model;
    const char *effort; // optional: "off", "minimal", "low", "medium", "high", "xhigh", "max"
    int max_tokens;     // 0 = auto
    int context_window; // 0 = auto
    const char *user_agent;
} ColoHttpLlmConfig;

// Initialize a ColoTransport backed by colo-core's built-in OpenAI/Anthropic/Google SSE client.
// Returns false when built with COLO_CORE_WITH_LLM=OFF or when base_url/model are missing.
// On success, out_transport->free_userdata releases the owned config during colo_engine_free().
COLO_CORE_API bool colo_transport_http_init(const ColoHttpLlmConfig *cfg,
                                            ColoTransport *out_transport);

// ---------- Tool context & core agent engine ----------

typedef struct {
    const char *name;
    const char *argument;
    const char *body;
    int line;
} ColoBlockView;

COLO_CORE_API bool colo_tool_ctx_is_cancelled(const ColoToolContext *ctx);
COLO_CORE_API bool colo_tool_ctx_should_yield(const ColoToolContext *ctx);
COLO_CORE_API void colo_tool_ctx_attach_image(ColoToolContext *ctx, const char *url,
                                              const char *detail);

// Execute a single protocol block. Return a newly allocated result string (using colo_strdup())
// or NULL for empty output; set *is_error_out = true on error.
typedef char *(*ColoToolFn)(const ColoBlockView *block, ColoToolContext *ctx, bool *is_error_out,
                            void *userdata);

typedef struct {
    void (*on_status)(const char *status, void *userdata);
    void (*on_say_stream)(const char *say_text, void *userdata);
    void (*on_plan_stream)(const char *plan_text, void *userdata);
    void (*on_todo_stream)(const char *todo_text, void *userdata);
    void (*on_reasoning_stream)(const char *reasoning_text, void *userdata);
    void (*on_tool_start)(const char *name, const char *argument, const char *body, void *userdata);
    void (*on_tool_result)(const char *name, const char *argument, bool is_error,
                           const char *output, void *userdata);
    void (*on_step_done)(void *userdata);
    void *userdata;
} ColoCallbacks;

typedef struct {
    int epoch;
    int steps;
    int last_prompt_tokens;
    int last_cached_tokens;
    int last_completion_tokens;
    int last_reasoning_tokens;
    int64_t total_prompt_tokens;
    int64_t total_completion_tokens;
    int64_t total_cached_tokens;
    int64_t total_reasoning_tokens;
} ColoStats;

COLO_CORE_API ColoEngine *colo_engine_new(ColoProfile *profile, const ColoTransport *transport,
                                          ColoToolFn tool_dispatch, void *tool_userdata);
COLO_CORE_API void colo_engine_free(ColoEngine *eng);
COLO_CORE_API void colo_engine_reset(ColoEngine *eng);
COLO_CORE_API void colo_engine_cancel(ColoEngine *eng);
COLO_CORE_API void colo_engine_set_env_header(ColoEngine *eng, const char *env_section);
COLO_CORE_API void colo_engine_queue_push(ColoEngine *eng, const char *text);
COLO_CORE_API size_t colo_engine_queue_len(const ColoEngine *eng);
COLO_CORE_API const char *colo_engine_last_error(const ColoEngine *eng);
COLO_CORE_API void colo_engine_get_stats(const ColoEngine *eng, ColoStats *out_stats);

COLO_CORE_API ColoOutcome colo_engine_run_user(ColoEngine *eng, const char *user_text,
                                               const ColoCallbacks *cb);
COLO_CORE_API ColoOutcome colo_engine_run_event(ColoEngine *eng, const char *source,
                                                const char *message, const ColoCallbacks *cb);
COLO_CORE_API ColoOutcome colo_engine_resume_pause(ColoEngine *eng, const char *prompt_title,
                                                   const char *answer, const ColoCallbacks *cb);

#ifdef __cplusplus
}
#endif
