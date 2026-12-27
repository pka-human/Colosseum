#pragma once
#include <glib.h>
#include <stdbool.h>

// Instant, copy-on-write file undo system (0 ms overhead before a turn, 0 bytes for untouched
// files, safe in huge non-git directories like ~/Desktop or ~/).

typedef struct {
    char *abs_path;    // absolute path of the file touched during the turn
    bool existed;      // true if file existed before the turn, false if newly created
    char *backup_path; // copy saved under .colosseum/undo/turn-<id>/... (NULL when !existed)
} UndoEntry;

UndoEntry *undo_entry_new(const char *abs_path, bool existed, const char *backup_path);
void undo_entry_free(gpointer data);

// Back up a single file right before it is created/modified/deleted.
// Returns a newly allocated UndoEntry (caller owns), or NULL if backup fails/skipped (>16 MiB).
UndoEntry *undo_capture_file(const char *root_path, int user_turn, const char *abs_path, int seq);
// Capture the current state of a file into a persistent per-redo-batch snapshot.
UndoEntry *undo_capture_redo_file(const char *root_path, int redo_batch, const char *abs_path,
                                  int seq);

// Restore a list of UndoEntry* (in reverse order), restoring original contents or removing newly
// created files. If redo_out is non-NULL, populates it with UndoEntry* capturing post-turn state
// so /redo can reverse the /undo. Sets *files_changed to count of files restored/removed.
bool undo_restore_entries(const char *root_path, GPtrArray *entries, GPtrArray **redo_out,
                          int *files_changed);

// Persistent /undo and /redo file restoration.
// When preserve_backups is true, original turn backup files are kept intact so /redo can
// restore them as undo backups. When false, consumed snapshot backups are unlinked as restored.
bool undo_restore_entries_ex(const char *root_path, GPtrArray *entries, bool preserve_backups,
                             int *files_changed);
// Remove a consumed or invalidated redo batch snapshot directory.
void undo_redo_cleanup_batch(const char *root_path, int redo_batch);

// Prune stale or over-quota snapshot backups under <colosseum_state_dir>/undo and /redo.
// Removes .bak files older than max_age_sec (when > 0), then evicts oldest .bak files
// while total remaining bytes exceed max_bytes (when > 0), and prunes empty subdirectories.
// Returns the number of .bak files removed.
int undo_cleanup_stale_in_dir(const char *colosseum_state_dir, gint64 max_age_sec,
                              gint64 max_bytes);
// Convenience wrapper using <g_get_user_state_dir()>/colosseum with env-configurable limits:
// COLOSSEUM_UNDO_MAX_AGE_DAYS (default 30, <= 0 disables) and
// COLOSSEUM_UNDO_MAX_MB (default 512, <= 0 disables).
void undo_cleanup_stale(void);
