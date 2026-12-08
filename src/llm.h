#pragma once
#include "arena.h"
#include "config.h"
#include "tools.h"
#include <glib.h>
#include <stdbool.h>

typedef struct {
    char *role;      // "system", "user", "assistant"
    char *content;
    GPtrArray *images; // optional ToolImage* for native vision (&look)
} LlmMessage;

typedef struct {
    int prompt_tokens;
    int completion_tokens;
    int total_tokens;
    int cached_tokens;
    int reasoning_tokens;
} LlmUsage;

typedef struct {
    char *content;
    char *reasoning;
    Finish finish;
    LlmUsage usage;
    long http_status;
    bool cancelled;
    char *error;
} LlmResponse;

typedef struct {
    char *id;
    char *label;
    char *owned_by;
} LlmModelInfo;

typedef struct {
    void (*on_reasoning)(const char *delta, size_t len, void *userdata);
    void (*on_content)(const char *delta, size_t len, void *userdata);
    bool (*should_cancel)(void *userdata);
    void *userdata;
} LlmCallbacks;

LlmMessage *llm_message_new(const char *role, const char *content);
void llm_message_free(gpointer data);
void llm_response_free(LlmResponse *resp);
void llm_model_info_free(gpointer data);

// Stream an OpenAI-compatible /chat/completions request.
LlmResponse *llm_chat_stream(const ColoConfig *cfg, GPtrArray *messages,
                             const char *prompt_cache_key, const LlmCallbacks *cb);

// Fetch model list from GET <base_url>/models.
bool llm_fetch_models(const ColoConfig *cfg, GPtrArray **models_out, char **err_out);
