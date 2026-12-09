#pragma once
#include "arena.h"
#include <glib.h>
#include <stdbool.h>

struct ColoConfig;

typedef struct {
    char *url;    // data:<mime>;base64,... or https://...
    char *detail; // "low", "high", or NULL
} ToolImage;

typedef struct {
    int root_fd;
    char *root_path;
    GHashTable *read_hashes;    // path_key -> sha256 hex (stale check, owned unless shared)
    GMutex *hash_lock;          // optional external mutex when sharing read_hashes with subagents
    bool owns_read_hashes;
    GHashTable *read_ranges;    // "path_key:lo-hi" -> ReadCacheEntry*
    GHashTable *bg_jobs;        // name -> BgJob*
    GPtrArray *pending_images;  // ToolImage* queued by &look for next user message
    GPtrArray *owns_globs;      // optional char* glob patterns for work subagent writes
    GPtrArray *changed_files;   // char* ("write path", "edit path", ...) tracked by harness
    GPtrArray *loaded_skills;   // char* loaded skill names in current epoch
    bool read_only;             // true for explore subagent (no writes, no bash)
    bool review_mode;           // true for review subagent (can only write .colosseum/tmp/)
    const struct ColoConfig *llm_config; // optional LLM config for &digest / &fetch extraction
    int step;
    int bg_seq;
    int web_calls;
    int fetch_calls;
    int unchanged_hits;
    volatile gint *cancel_flag; // optional external cancellation flag
    void (*on_before_mutate)(const char *abs_path, void *userdata);
    void *mutate_userdata;
} ToolContext;

ToolContext *tool_context_new(int root_fd, const char *root_path);
void tool_context_free(ToolContext *tc);
void tool_context_reset_epoch(ToolContext *tc);
void tool_context_set_cancel(ToolContext *tc, volatile gint *cancel_flag);
void tool_context_set_mutate_hook(ToolContext *tc,
                                  void (*cb)(const char *abs_path, void *userdata),
                                  void *userdata);
void tool_context_set_llm(ToolContext *tc, const struct ColoConfig *cfg);
void tool_context_share_hashes(ToolContext *tc, GHashTable *shared_hashes, GMutex *lock);
void tool_context_set_owns(ToolContext *tc, const char *csv_globs);
bool tools_glob_match(const char *pattern, const char *path);
GPtrArray *tool_context_take_images(ToolContext *tc);
// Poll background jobs for newly exited ones (returns array of char* messages, or NULL).
GPtrArray *tool_context_poll_bg_exits(ToolContext *tc);
bool tool_context_has_running_bg(ToolContext *tc);
char *tool_context_describe_bg(ToolContext *tc);
char *tool_context_describe_registry(ToolContext *tc);
char *tool_context_describe_skills(ToolContext *tc);
void tool_image_free(gpointer data);

// Execute one protocol action block. Sets *kind to "out" or "err", returns newly allocated
// result text (without leading "§out " / "§err " prefix, matching Session event format).
char *tool_execute(ToolContext *tc, const Block *block, const char **kind);

// List available skills from .colosseum/skills/*.md + built-in skills, or NULL if none.
char *tools_list_skills(const char *root_path);

// Escape protocol sigils at column 0 in tool output body.
char *tools_escape_sigils(const char *text);

// Helper: parse command header tokens respecting double quotes.
GPtrArray *tools_tokenize(const char *header);

typedef struct {
    char *kind; // "out", "err", "aborted"
    char *body;
} ToolEvent;

void tool_event_free(gpointer data);

// Commit a completed agent turn (already executed tools) atomically into SQLite.
bool session_commit_agent_turn(Session *s, const char *raw, const Batch *batch, Finish finish,
                               const char *reasoning, GPtrArray *tool_events, gint64 elapsed_us,
                               bool *accepted);
