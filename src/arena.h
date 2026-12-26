#pragma once
#include "profile.h"
#include <glib.h>
#include <sqlite3.h>

#define MESSAGE_LIMIT (256 * 1024)
typedef enum { COMPLETE, LENGTH, STREAM_ERROR, FILTER, UNKNOWN } Finish;
typedef struct {
    const char *name;
    char *argument;
    GString *body;
    int line;
} Block;
typedef struct {
    GPtrArray *blocks;
    size_t kept_bytes;      // Raw transcript prefix, before a forged section.
    char *issue, *detail;   // Gate diagnostic; parse errors clear the entire batch.
    char *partial;          // Display only. Never becomes authoritative state.
    char *trailing_preview; // First non-empty line ignored after &end in lenient mode.
    bool trailing_after_end;
    bool mid_batch_end; // True when lenient mode recovered valid commands after an early &end.
    bool only_end;
    bool ended;
} Batch;
Batch *protocol_parse(const char *data, size_t size, Finish finish);
Batch *protocol_parse_with_profile(const char *data, size_t size, Finish finish,
                                   const ProtocolProfile *profile);
bool protocol_has_leaked_tool_markup(const char *raw);
void batch_free(Batch *batch);
const char *finish_name(Finish finish);
bool finish_parse(const char *s, Finish *finish);

// Confined workspace actions. Result body already escapes protocol sigils.
int workspace_open_root(const char *path);
void workspace_close_root(int root);
char *workspace_read(int root, const char *argument, const char **kind);
char *workspace_write(int root, const char *argument, const char *body, const char **kind);

typedef struct {
    char *kind, *body;
    int turn;
    gint64 elapsed_us, cycle_us;
    int id;
    char *answer;
} Event;
typedef struct {
    sqlite3 *db;
    GMutex lock;
    int root, id, last_turn;
    bool interactive;
    char *path;
    char *db_path; // NULL for :memory:
    char error[256];
    GPtrArray *redo_trash_paths; // char* files to unlink after redo invalidation commits
    GArray *redo_trash_batches;  // int redo batch ids whose snapshot dirs can be removed
} Session;
bool session_open(Session *s, const char *root, const char *database);
bool session_switch_root(Session *s, const char *new_root, char *err, size_t err_size);
void session_close(Session *s);
bool session_new(Session *s);
bool session_resume(Session *s, int id);
bool session_delete(Session *s, int id);
// Wipe all sessions and restore a fresh empty session. When purge_all_workspaces is true,
// also deletes every other workspace SQLite session file in the Colosseum state directory.
bool session_full_reset(Session *s, bool purge_all_workspaces, char *err, size_t err_size);
bool session_rename(Session *s, const char *title);
bool session_rename_id(Session *s, int sid, const char *title);
bool session_has_custom_title(Session *s, int sid);
bool session_record_undo_file(Session *s, int user_turn, const char *abs_path, bool existed,
                              const char *backup_path);
bool session_undo_turn(Session *s, char **prompt_out, GPtrArray **undo_entries_out,
                       int *turns_removed_out);
bool session_undo_from_turn(Session *s, int from_turn, char **prompt_out,
                            GPtrArray **undo_entries_out, int *turns_removed_out);
// Like session_undo_from_turn, also returns the redo batch id archiving the undone turns.
bool session_undo_from_turn_ex(Session *s, int from_turn, char **prompt_out,
                               GPtrArray **undo_entries_out, int *turns_removed_out,
                               int *redo_batch_out);
// Snapshot the current (post-turn) state of every file affected by undo_entries into redo batch
// storage and record it for persistent redo. Call before undo_restore_entries_ex().
bool session_redo_prepare_files(Session *s, int redo_batch, GPtrArray *undo_entries);
// Restore the most recently undone turn batch. Files are returned in *redo_files_out and must
// be restored by the caller with undo_restore_entries_ex(..., preserve_backups=false, ...).
bool session_redo(Session *s, GPtrArray **redo_files_out, int *turns_restored_out,
                  int *redo_batch_out);
bool session_redo_available(Session *s);
// Highest user turn id in this session (0 when none), used to scope undo coordination.
int session_last_user_turn(Session *s);
char *session_export_markdown(Session *s);
bool session_apply(Session *s, const char *raw, size_t size, Finish finish, bool *accepted);
// Commit the batch returned by protocol_parse for these raw bytes (caller retains ownership).
bool session_apply_batch(Session *s, const char *raw, const Batch *batch, Finish finish,
                         bool *accepted);
bool session_note(Session *s, const char *text);
// Store a user turn: `display` is what the UI shows (keeps @file tags), `model_text` is the
// normalized text replayed to the model (stored as a user_model event when it differs).
bool session_note_ex(Session *s, const char *display, const char *model_text);
// Map turn id -> model text from user_model events (keys are GINT_TO_POINTER(turn)).
GHashTable *session_model_texts(GPtrArray *events);
bool session_compact_note(Session *s, const char *summary);
bool session_answer(Session *s, int question, const char *answer);
GPtrArray *session_events(Session *s, int limit);
GPtrArray *session_chat(Session *s, int turn_limit);
GPtrArray *session_chat_ex(Session *s, int turn_limit, bool include_thoughts);
GPtrArray *session_turn_events(Session *s);
GPtrArray *session_activity(Session *s, int turn);
char *activity_summary(GPtrArray *events, guint first, guint end, bool group_tools);
char *session_latest(Session *s, const char *kind);
char *session_first_user_prompt(Session *s);
char *session_title(Session *s);
typedef struct {
    int id, turns;
    char *title;
} SessionInfo;
GPtrArray *session_list(Session *s);

// Persisted subagent run metadata & turn-by-turn transcripts (for read-only viewer).
typedef struct {
    int id;
    int sid;
    char *name;
    int review_round;
    char *role;
    char *model;
    char *owns;
    char *state;
    int turns;
    int total_tokens;
    char *verdict;
    char *report_status;
    char *report_path;
    char *brief;
    gint64 started_us;
    gint64 finished_us;
} SubAgentRunRecord;
void subagent_run_record_free(gpointer data);
int session_subagent_run_create(Session *s, const char *name, int review_round, const char *role,
                                const char *model, const char *owns, const char *brief,
                                gint64 started_us);
bool session_subagent_run_update(Session *s, int run_id, const char *state, int turns,
                                 int total_tokens, const char *verdict, const char *report_status,
                                 const char *report_path, gint64 finished_us);
bool session_subagent_event_add(Session *s, int run_id, int step, const char *kind,
                                const char *body, gint64 elapsed_us);
GPtrArray *session_subagent_runs_list(Session *s);
GPtrArray *session_subagent_events(Session *s, const char *name, int review_round,
                                   int *run_id_out);
