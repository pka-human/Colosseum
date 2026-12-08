#pragma once
#include "arena.h"
#include <glib.h>
#include <stdbool.h>

typedef struct {
    char *url;    // data:<mime>;base64,... or https://...
    char *detail; // "low", "high", or NULL
} ToolImage;

typedef struct {
    int root_fd;
    char *root_path;
    GHashTable *read_hashes; // rel_path -> sha256 hex (stale check)
    GHashTable *read_ranges; // "rel_path:lo-hi" -> ReadCacheEntry*
    GHashTable *bg_jobs;     // name -> BgJob*
    GPtrArray *pending_images; // ToolImage* queued by &look for next user message
    int step;
    int unchanged_hits;
    volatile gint *cancel_flag; // optional external cancellation flag
} ToolContext;

ToolContext *tool_context_new(int root_fd, const char *root_path);
void tool_context_free(ToolContext *tc);
void tool_context_reset_epoch(ToolContext *tc);
void tool_context_set_cancel(ToolContext *tc, volatile gint *cancel_flag);
GPtrArray *tool_context_take_images(ToolContext *tc);
void tool_image_free(gpointer data);

// Execute one protocol action block. Sets *kind to "out" or "err", returns newly allocated
// result text (without leading "§out " / "§err " prefix, matching Session event format).
char *tool_execute(ToolContext *tc, const Block *block, const char **kind);

// List available skills from .colosseum/skills/*.md (formatted lines for §env), or NULL if none.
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
                               const char *reasoning, GPtrArray *tool_events, bool *accepted);

