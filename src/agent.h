#pragma once
#include "arena.h"
#include "config.h"
#include "llm.h"
#include "profile.h"
#include "tools.h"
#include <glib.h>
#include <stdbool.h>

typedef enum {
    AGENT_DONE = 0,
    AGENT_WAITING_ASK,
    AGENT_CANCELLED,
    AGENT_ERROR
} AgentOutcome;

typedef struct {
    void (*on_status)(const char *status, void *userdata);
    void (*on_say_stream)(const char *say_text, void *userdata);
    void (*on_reasoning_stream)(const char *reasoning_text, void *userdata);
    void (*on_step_done)(void *userdata);
    void *userdata;
} AgentCallbacks;

typedef struct {
    int epoch;
    int compactions;
    int steps;
    int last_prompt_tokens;
    int last_cached_tokens;
    int last_completion_tokens;
    int last_reasoning_tokens;
    gint64 total_prompt_tokens;
    gint64 total_completion_tokens;
    gint64 total_cached_tokens;
    gint64 total_reasoning_tokens;
} AgentStats;

typedef struct {
    Session *session;
    ColoConfig *config;
    ProtocolProfile *profile;
    ToolContext *tools;
    GPtrArray *history;        // LlmMessage* (append-only inside an epoch)
    GPtrArray *user_requests;  // char* (for §handover section A)
    GPtrArray *recent_actions; // char* (for §handover section E)
    GPtrArray *recent_thoughts;// char* (for §handover section G)
    char *cache_key;
    bool epoch_started;
    AgentStats stats;
    volatile gint cancel;
    char *last_error;
} Agent;

Agent *agent_new(Session *session, ColoConfig *config, ProtocolProfile *profile);
void agent_free(Agent *a);

// Reset conversation context (e.g. after /new or /sessions switch).
void agent_reset(Agent *a);

// Request cooperative cancellation from another thread (e.g. Esc in TUI).
void agent_cancel(Agent *a);

// Sync profile flags (e.g. after toggling protocol &thoughts or switching model).
void agent_sync_profile(Agent *a);

// Submit a new user message and run the full agent loop (no turn limit) until completion,
// &ask pause, cancellation, or error.
AgentOutcome agent_run_user(Agent *a, const char *user_text, const AgentCallbacks *cb);

// Feed an answer to a pending &ask question and resume the agent loop.
AgentOutcome agent_resume_ask(Agent *a, const char *question_title, const char *answer,
                              const AgentCallbacks *cb);

// Run context compaction (Phase 1 warm-cache §compact -> &handover, fallback mechanical -> Phase 2
// new epoch). Writes human-readable summary into *summary_out if non-NULL.
bool agent_compact(Agent *a, const char *reason, const AgentCallbacks *cb, char **summary_out);

// Build a clean default runtime profile for colo (only real implemented tools enabled).
ProtocolProfile *agent_default_profile(const ColoConfig *cfg);
