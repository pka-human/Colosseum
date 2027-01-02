#include "session.h"
#include "snapshot.h"
#include "workspace.h"
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool fail(Session *s, const char *message) {
    g_strlcpy(s->error, message, sizeof s->error);
    return false;
}
static bool sql(Session *s, const char *q) {
    if (!s || !s->db) {
        return false;
    }
    return sqlite3_exec(s->db, q, NULL, NULL, NULL) == SQLITE_OK || fail(s, sqlite3_errmsg(s->db));
}
static sqlite3_stmt *prepare(Session *s, const char *q) {
    if (!s || !s->db) {
        return NULL;
    }
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(s->db, q, -1, &stmt, NULL) != SQLITE_OK) {
        fail(s, sqlite3_errmsg(s->db));
    }
    return stmt;
}
static bool done(Session *s, sqlite3_stmt *stmt) {
    bool ok = sqlite3_step(stmt) == SQLITE_DONE || fail(s, sqlite3_errmsg(s->db));
    sqlite3_finalize(stmt);
    return ok;
}
// Keep IDs stable even when two open terminals outlive the highest-numbered session.
static bool insert_session(Session *s) {
    return sql(s, "UPDATE session_sequence SET high=max(high,(SELECT max(id) FROM sessions))+1;"
                  "INSERT INTO sessions SELECT high FROM session_sequence");
}
bool session_new(Session *s) {
    if (!s || !s->db) {
        return false;
    }
    g_mutex_lock(&s->lock);
    if (!sql(s, "BEGIN IMMEDIATE")) {
        g_mutex_unlock(&s->lock);
        return false;
    }
    if (!insert_session(s) || !sql(s, "UPDATE workspace SET active=last_insert_rowid(); COMMIT")) {
        sql(s, "ROLLBACK");
        g_mutex_unlock(&s->lock);
        return false;
    }
    s->id = (int)sqlite3_last_insert_rowid(s->db);
    s->last_turn = 0;
    g_mutex_unlock(&s->lock);
    return true;
}
bool session_resume(Session *s, int id) {
    if (!s || !s->db) {
        return false;
    }
    g_mutex_lock(&s->lock);
    sqlite3_stmt *q = prepare(
        s, "UPDATE workspace SET active=?1 WHERE EXISTS(SELECT 1 FROM sessions WHERE id=?1)");
    if (!q) {
        g_mutex_unlock(&s->lock);
        return false;
    }
    sqlite3_bind_int(q, 1, id);
    if (!done(s, q)) {
        g_mutex_unlock(&s->lock);
        return false;
    }
    if (!sqlite3_changes(s->db)) {
        fail(s, "Session not found");
        g_mutex_unlock(&s->lock);
        return false;
    }
    s->id = id;
    s->last_turn = 0;
    g_mutex_unlock(&s->lock);
    return true;
}
static char *session_state_root(void) {
    const char *xdg_state = g_getenv("XDG_STATE_HOME");
    const char *state_base = (xdg_state && *xdg_state) ? xdg_state : g_get_user_state_dir();
    return g_build_filename(state_base, "colosseum", NULL);
}

static void migrate_legacy_sqlite_files(const char *state_dir, const char *sessions_dir) {
    GDir *d = g_dir_open(state_dir, 0, NULL);
    if (!d) {
        return;
    }
    GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
    const char *name = NULL;
    while ((name = g_dir_read_name(d)) != NULL) {
        if (g_str_has_suffix(name, ".sqlite3") || g_str_has_suffix(name, ".sqlite3-wal") ||
            g_str_has_suffix(name, ".sqlite3-shm")) {
            g_ptr_array_add(names, g_strdup(name));
        }
    }
    g_dir_close(d);
    for (guint i = 0; i < names->len; i++) {
        const char *n = names->pdata[i];
        g_autofree char *from = g_build_filename(state_dir, n, NULL);
        g_autofree char *to = g_build_filename(sessions_dir, n, NULL);
        if (!g_file_test(to, G_FILE_TEST_EXISTS)) {
            g_rename(from, to);
        } else {
            g_remove(from);
        }
    }
    g_ptr_array_unref(names);
}

static void purge_sqlite_files_in(const char *dir) {
    if (!dir || !*dir) {
        return;
    }
    GDir *d = g_dir_open(dir, 0, NULL);
    if (!d) {
        return;
    }
    const char *name = NULL;
    while ((name = g_dir_read_name(d)) != NULL) {
        if (!g_str_has_suffix(name, ".sqlite3") && !g_str_has_suffix(name, ".sqlite3-wal") &&
            !g_str_has_suffix(name, ".sqlite3-shm")) {
            continue;
        }
        g_autofree char *path = g_build_filename(dir, name, NULL);
        g_remove(path);
    }
    g_dir_close(d);
}

static void purge_tree_in(const char *dir) {
    if (!dir || !*dir) {
        return;
    }
    GDir *d = g_dir_open(dir, 0, NULL);
    if (!d) {
        return;
    }
    const char *name = NULL;
    while ((name = g_dir_read_name(d)) != NULL) {
        g_autofree char *path = g_build_filename(dir, name, NULL);
        if (!g_file_test(path, G_FILE_TEST_IS_SYMLINK) && g_file_test(path, G_FILE_TEST_IS_DIR)) {
            purge_tree_in(path);
            g_rmdir(path);
        } else {
            g_remove(path);
        }
    }
    g_dir_close(d);
}

static char *canonical_root(const char *root) {
#ifdef _WIN32
    char *abs = _fullpath(NULL, root, 0);
    if (!abs) {
        return NULL;
    }
    for (char *p = abs; *p; p++) {
        if (*p == '\\') {
            *p = '/';
        }
    }
    size_t len = strlen(abs);
    while (len > 3 && abs[len - 1] == '/') {
        abs[--len] = '\0';
    }
    return abs;
#else
    return realpath(root, NULL);
#endif
}

bool session_open(Session *s, const char *root, const char *database) {
    *s = (Session){.root = -1};
    g_mutex_init(&s->lock);
    s->path = canonical_root(root);
    if (!s->path || (s->root = workspace_open_root(s->path)) < 0) {
        return fail(s, g_strerror(errno));
    }
    g_autofree char *file = NULL;
    if (!database) {
        g_autofree char *dir = session_state_root();
        if (g_mkdir_with_parents(dir, 0700) < 0) {
            return fail(s, g_strerror(errno));
        }
        // Keep session databases in their own subdirectory so the config directory
        // (skills/packs/themes/mcp.json) is not cluttered with one file per workspace.
        g_autofree char *db_dir = g_build_filename(dir, "sessions", NULL);
        if (g_mkdir_with_parents(db_dir, 0700) < 0) {
            return fail(s, g_strerror(errno));
        }
        migrate_legacy_sqlite_files(dir, db_dir);
        g_autofree char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, s->path, -1);
        file = g_build_filename(db_dir, hash, NULL);
        if (!g_str_has_suffix(file, ".sqlite3")) {
            char *with_ext = g_strconcat(file, ".sqlite3", NULL);
            g_free(file);
            file = with_ext;
        }
        // Migrate the legacy flat state-dir database on first open.
        g_autofree char *legacy = g_strdup_printf("%s/%s.sqlite3", dir, hash);
        if (!g_file_test(file, G_FILE_TEST_EXISTS) && g_file_test(legacy, G_FILE_TEST_EXISTS)) {
            if (g_rename(legacy, file) != 0 && g_file_test(legacy, G_FILE_TEST_EXISTS)) {
                g_free(file);
                file = g_strdup(legacy);
            }
        }
        database = file;
    }
    if (sqlite3_open(database, &s->db) != SQLITE_OK) {
        return fail(s, sqlite3_errmsg(s->db));
    }
    if (!g_str_equal(database, ":memory:")) {
        s->db_path = g_strdup(database);
    }
    sqlite3_busy_timeout(s->db, 2500);
    if (s->db_path) {
        sqlite3_exec(s->db,
                     "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;"
                     "PRAGMA cache_size=-512; PRAGMA temp_store=MEMORY;"
                     "PRAGMA wal_autocheckpoint=200;",
                     NULL, NULL, NULL);
    }
    if (!sql(
            s,
            "PRAGMA foreign_keys=ON; BEGIN IMMEDIATE;"
            "CREATE TABLE IF NOT EXISTS sessions(id INTEGER PRIMARY KEY);"
            "CREATE TABLE IF NOT EXISTS session_meta(sid INTEGER PRIMARY KEY REFERENCES sessions "
            "ON DELETE CASCADE, title TEXT NOT NULL);"
            "CREATE TABLE IF NOT EXISTS undo_files(id INTEGER PRIMARY KEY, sid INTEGER NOT NULL "
            "REFERENCES sessions ON DELETE CASCADE, user_turn INTEGER NOT NULL, abs_path TEXT NOT "
            "NULL, existed INTEGER NOT NULL, backup_path TEXT NOT NULL);"
            "CREATE TABLE IF NOT EXISTS turns(id INTEGER PRIMARY KEY,sid INTEGER NOT NULL "
            "REFERENCES sessions,role TEXT NOT NULL,raw BLOB NOT NULL,finish TEXT NOT NULL);"
            "CREATE TABLE IF NOT EXISTS events(id INTEGER PRIMARY KEY,turn INTEGER NOT NULL "
            "REFERENCES turns,kind TEXT NOT NULL,body TEXT NOT NULL);"
            "CREATE TABLE IF NOT EXISTS timing(turn INTEGER PRIMARY KEY REFERENCES turns ON DELETE "
            "CASCADE, started INTEGER NOT NULL, elapsed INTEGER NOT NULL, cycle INTEGER NOT NULL);"
            "CREATE TABLE IF NOT EXISTS status_time(status INTEGER PRIMARY KEY REFERENCES events "
            "ON DELETE CASCADE, elapsed INTEGER NOT NULL);"
            "CREATE TABLE IF NOT EXISTS ask_answers(question INTEGER PRIMARY KEY REFERENCES events "
            "ON DELETE CASCADE, answer TEXT NOT NULL);"
            "CREATE TABLE IF NOT EXISTS redo_batches(id INTEGER PRIMARY KEY, sid INTEGER NOT NULL "
            "REFERENCES sessions ON DELETE CASCADE, from_turn INTEGER NOT NULL, prompt TEXT NOT "
            "NULL);"
            "CREATE TABLE IF NOT EXISTS redo_turns(batch INTEGER NOT NULL REFERENCES redo_batches "
            "ON DELETE CASCADE, id INTEGER NOT NULL, sid INTEGER NOT NULL, role TEXT NOT NULL, "
            "raw BLOB NOT NULL, finish TEXT NOT NULL, PRIMARY KEY(batch,id));"
            "CREATE TABLE IF NOT EXISTS redo_events(batch INTEGER NOT NULL REFERENCES redo_batches "
            "ON DELETE CASCADE, id INTEGER NOT NULL, turn INTEGER NOT NULL, kind TEXT NOT NULL, "
            "body TEXT NOT NULL, PRIMARY KEY(batch,id));"
            "CREATE TABLE IF NOT EXISTS redo_timing(batch INTEGER NOT NULL REFERENCES redo_batches "
            "ON DELETE CASCADE, turn INTEGER NOT NULL, started INTEGER NOT NULL, elapsed INTEGER "
            "NOT NULL, cycle INTEGER NOT NULL, PRIMARY KEY(batch,turn));"
            "CREATE TABLE IF NOT EXISTS redo_status_time(batch INTEGER NOT NULL REFERENCES "
            "redo_batches ON DELETE CASCADE, status INTEGER NOT NULL, elapsed INTEGER NOT NULL, "
            "PRIMARY KEY(batch,status));"
            "CREATE TABLE IF NOT EXISTS redo_ask_answers(batch INTEGER NOT NULL REFERENCES "
            "redo_batches ON DELETE CASCADE, question INTEGER NOT NULL, answer TEXT NOT NULL, "
            "PRIMARY KEY(batch,question));"
            "CREATE TABLE IF NOT EXISTS redo_undo_files(batch INTEGER NOT NULL REFERENCES "
            "redo_batches ON DELETE CASCADE, id INTEGER NOT NULL, user_turn INTEGER NOT NULL, "
            "abs_path TEXT NOT NULL, existed INTEGER NOT NULL, backup_path TEXT NOT NULL, "
            "PRIMARY KEY(batch,id));"
            "CREATE TABLE IF NOT EXISTS redo_files(batch INTEGER NOT NULL REFERENCES redo_batches "
            "ON DELETE CASCADE, seq INTEGER NOT NULL, abs_path TEXT NOT NULL, existed INTEGER NOT "
            "NULL, backup_path TEXT NOT NULL, PRIMARY KEY(batch,seq));"
            "CREATE INDEX IF NOT EXISTS turns_session ON turns(sid,id);"
            "CREATE INDEX IF NOT EXISTS events_turn ON events(turn,id);"
            "CREATE INDEX IF NOT EXISTS events_kind_turn ON events(kind,turn,id);"
            "INSERT INTO sessions SELECT 1 WHERE NOT EXISTS(SELECT 1 FROM sessions);"
            "CREATE TABLE IF NOT EXISTS session_sequence(high INTEGER NOT NULL "
            "CHECK(high<=2147483647));"
            "INSERT INTO session_sequence SELECT max(id) FROM sessions HAVING NOT EXISTS"
            "(SELECT 1 FROM session_sequence);"
            "CREATE TABLE IF NOT EXISTS workspace(slot INTEGER PRIMARY KEY CHECK(slot=1), "
            "active INTEGER NOT NULL REFERENCES sessions);"
            "INSERT OR IGNORE INTO workspace SELECT 1,MAX(id) FROM sessions; COMMIT")) {
        return false;
    }
    if (!sql(s,
             "CREATE TABLE IF NOT EXISTS subagent_runs("
             "id INTEGER PRIMARY KEY,"
             "sid INTEGER NOT NULL REFERENCES sessions ON DELETE CASCADE,"
             "name TEXT NOT NULL,"
             "review_round INTEGER NOT NULL DEFAULT 0,"
             "role TEXT NOT NULL DEFAULT 'work',"
             "model TEXT NOT NULL DEFAULT '',"
             "owns TEXT NOT NULL DEFAULT '',"
             "state TEXT NOT NULL DEFAULT 'working',"
             "turns INTEGER NOT NULL DEFAULT 0,"
             "total_tokens INTEGER NOT NULL DEFAULT 0,"
             "verdict TEXT NOT NULL DEFAULT '',"
             "report_status TEXT NOT NULL DEFAULT '',"
             "report_path TEXT NOT NULL DEFAULT '',"
             "brief TEXT NOT NULL DEFAULT '',"
             "started_us INTEGER NOT NULL DEFAULT 0,"
             "finished_us INTEGER NOT NULL DEFAULT 0);"
             "CREATE INDEX IF NOT EXISTS subagent_runs_sid ON subagent_runs(sid,id);"
             "CREATE TABLE IF NOT EXISTS subagent_events("
             "id INTEGER PRIMARY KEY,"
             "run_id INTEGER NOT NULL REFERENCES subagent_runs ON DELETE CASCADE,"
             "step INTEGER NOT NULL DEFAULT 0,"
             "kind TEXT NOT NULL,"
             "body TEXT NOT NULL,"
             "elapsed_us INTEGER NOT NULL DEFAULT 0);"
             "CREATE INDEX IF NOT EXISTS subagent_events_run ON subagent_events(run_id,id);"
             "CREATE TABLE IF NOT EXISTS session_stats("
             "sid INTEGER PRIMARY KEY REFERENCES sessions ON DELETE CASCADE,"
             "epoch INTEGER NOT NULL DEFAULT 1,"
             "compactions INTEGER NOT NULL DEFAULT 0,"
             "steps INTEGER NOT NULL DEFAULT 0,"
             "last_prompt_tokens INTEGER NOT NULL DEFAULT 0,"
             "last_cached_tokens INTEGER NOT NULL DEFAULT 0,"
             "last_completion_tokens INTEGER NOT NULL DEFAULT 0,"
             "last_reasoning_tokens INTEGER NOT NULL DEFAULT 0,"
             "total_prompt_tokens INTEGER NOT NULL DEFAULT 0,"
             "total_completion_tokens INTEGER NOT NULL DEFAULT 0,"
             "total_cached_tokens INTEGER NOT NULL DEFAULT 0,"
             "total_reasoning_tokens INTEGER NOT NULL DEFAULT 0);")) {
        return false;
    }
    sqlite3_stmt *q = prepare(s, "SELECT active FROM workspace");
    if (!q) {
        return false;
    }
    bool ok = sqlite3_step(q) == SQLITE_ROW;
    if (ok) {
        s->id = sqlite3_column_int(q, 0);
    }
    sqlite3_finalize(q);
    return ok || fail(s, sqlite3_errmsg(s->db));
}
static void redo_drop_trash_locked(Session *s) {
    if (s->redo_trash_paths) {
        g_ptr_array_set_size(s->redo_trash_paths, 0);
    }
    if (s->redo_trash_batches) {
        g_array_set_size(s->redo_trash_batches, 0);
    }
}

static void redo_flush_trash_locked(Session *s) {
    if (s->redo_trash_paths) {
        for (guint i = 0; i < s->redo_trash_paths->len; i++) {
            const char *path = s->redo_trash_paths->pdata[i];
            if (!path || !*path) {
                continue;
            }
            g_remove(path);
            g_autofree char *parent = g_path_get_dirname(path);
            if (parent) {
                g_rmdir(parent);
            }
        }
        g_ptr_array_set_size(s->redo_trash_paths, 0);
    }
    if (s->redo_trash_batches) {
        for (guint i = 0; i < s->redo_trash_batches->len; i++) {
            int batch = g_array_index(s->redo_trash_batches, int, i);
            undo_redo_cleanup_batch(s->path, batch);
        }
        g_array_set_size(s->redo_trash_batches, 0);
    }
}

void session_close(Session *s) {
    redo_drop_trash_locked(s);
    g_clear_pointer(&s->redo_trash_paths, g_ptr_array_unref);
    g_clear_pointer(&s->redo_trash_batches, g_array_unref);
    if (s->db) {
        sqlite3_close(s->db);
    }
    if (s->root >= 0) {
        workspace_close_root(s->root);
    }
    free(s->path);
    g_free(s->db_path);
    s->db_path = NULL;
    g_mutex_clear(&s->lock);
}

static char *resolve_switch_path(const char *base_path, const char *raw_path) {
    if (!raw_path) {
        return NULL;
    }
    g_autofree char *trimmed = g_strdup(raw_path);
    g_strstrip(trimmed);
    if (!*trimmed) {
        return NULL;
    }
    // Strip surrounding quotes if pasted from Explorer/terminal
    size_t tlen = strlen(trimmed);
    if (tlen >= 2 && ((trimmed[0] == '"' && trimmed[tlen - 1] == '"') ||
                      (trimmed[0] == '\'' && trimmed[tlen - 1] == '\''))) {
        memmove(trimmed, trimmed + 1, tlen - 2);
        trimmed[tlen - 2] = '\0';
        g_strstrip(trimmed);
    }
    if (!*trimmed) {
        return NULL;
    }
    g_autofree char *expanded = NULL;
    if (trimmed[0] == '~' &&
        (trimmed[1] == '\0' || trimmed[1] == '/' || trimmed[1] == '\\')) {
        const char *home = g_get_home_dir();
        if (home && *home) {
            expanded = g_strconcat(home, trimmed + 1, NULL);
        }
    }
#ifdef _WIN32
    if (!expanded && (trimmed[0] == '/' || trimmed[0] == '\\') && g_ascii_isalpha(trimmed[1]) &&
        (trimmed[2] == '/' || trimmed[2] == '\\' || trimmed[2] == '\0')) {
        expanded = g_strdup_printf("%c:%s", g_ascii_toupper(trimmed[1]),
                                   trimmed[2] ? trimmed + 2 : "/");
    }
#endif
    if (!expanded) {
        expanded = g_strdup(trimmed);
    }

    bool is_abs = g_path_is_absolute(expanded);
#ifdef _WIN32
    if (!is_abs && g_ascii_isalpha(expanded[0]) && expanded[1] == ':') {
        is_abs = true;
    }
#endif
    if (!is_abs && base_path && *base_path) {
        return g_build_filename(base_path, expanded, NULL);
    }
    return g_steal_pointer(&expanded);
}

bool session_switch_root(Session *s, const char *new_root, char *err, size_t err_size) {
    if (!s || !new_root || !*new_root) {
        if (err && err_size) {
            g_strlcpy(err, "Directory path is required", err_size);
        }
        return false;
    }
    g_mutex_lock(&s->lock);
    g_autofree char *cur_path = g_strdup(s->path);
    g_mutex_unlock(&s->lock);
    g_autofree char *target = resolve_switch_path(cur_path, new_root);
    if (!target || !*target) {
        if (err && err_size) {
            g_strlcpy(err, "Invalid directory path", err_size);
        }
        return false;
    }
    if (!g_file_test(target, G_FILE_TEST_EXISTS)) {
        if (err && err_size) {
            snprintf(err, err_size, "Directory does not exist: %s", target);
        }
        return false;
    }
    if (!g_file_test(target, G_FILE_TEST_IS_DIR)) {
        if (err && err_size) {
            snprintf(err, err_size, "Path is not a directory: %s", target);
        }
        return false;
    }

    Session next;
    if (!session_open(&next, target, NULL)) {
        if (err && err_size) {
            g_strlcpy(err, next.error[0] ? next.error : "Failed to open workspace", err_size);
        }
        session_close(&next);
        return false;
    }

    // Swap opened workspace into *s while preserving s->lock and s->interactive.
    g_mutex_lock(&s->lock);
    bool was_interactive = s->interactive;
    if (s->db) {
        sqlite3_close(s->db);
    }
    if (s->root >= 0) {
        workspace_close_root(s->root);
    }
    free(s->path);
    g_free(s->db_path);

    s->db = next.db;
    s->root = next.root;
    s->id = next.id;
    s->last_turn = next.last_turn;
    s->interactive = was_interactive;
    s->path = next.path;
    s->db_path = next.db_path;
    next.db_path = NULL;
    s->error[0] = '\0';
    g_autofree char *chdir_path = g_strdup(s->path);
    g_mutex_clear(&next.lock);
    g_mutex_unlock(&s->lock);

    (void)g_chdir(chdir_path);
    return true;
}
static void redo_add_trash_path_locked(Session *s, const char *path) {
    if (!path || !*path) {
        return;
    }
    if (!s->redo_trash_paths) {
        s->redo_trash_paths = g_ptr_array_new_with_free_func(g_free);
    }
    g_ptr_array_add(s->redo_trash_paths, g_strdup(path));
}

static void redo_collect_trash_locked(Session *s, int sid) {
    if (!s->redo_trash_batches) {
        s->redo_trash_batches = g_array_new(FALSE, FALSE, sizeof(int));
    }
    sqlite3_stmt *q = prepare(s,
                              "SELECT r.backup_path FROM redo_batches b JOIN redo_files r ON "
                              "r.batch=b.id WHERE b.sid=?1 AND r.backup_path<>''");
    if (q) {
        sqlite3_bind_int(q, 1, sid);
        while (sqlite3_step(q) == SQLITE_ROW) {
            redo_add_trash_path_locked(s, (const char *)sqlite3_column_text(q, 0));
        }
        sqlite3_finalize(q);
    }
    q = prepare(s, "SELECT u.backup_path FROM redo_batches b JOIN redo_undo_files u ON "
                   "u.batch=b.id WHERE b.sid=?1 AND u.backup_path<>''");
    if (q) {
        sqlite3_bind_int(q, 1, sid);
        while (sqlite3_step(q) == SQLITE_ROW) {
            redo_add_trash_path_locked(s, (const char *)sqlite3_column_text(q, 0));
        }
        sqlite3_finalize(q);
    }
    q = prepare(s, "SELECT id FROM redo_batches WHERE sid=?1");
    if (q) {
        sqlite3_bind_int(q, 1, sid);
        while (sqlite3_step(q) == SQLITE_ROW) {
            int batch = sqlite3_column_int(q, 0);
            g_array_append_val(s->redo_trash_batches, batch);
        }
        sqlite3_finalize(q);
    }
}

// Invalidate the redo stack for a session. Must run inside an active write transaction; files are
// only removed once finish_turn() commits successfully.
static bool invalidate_redo_locked(Session *s, int sid) {
    redo_collect_trash_locked(s, sid);
    sqlite3_stmt *q = prepare(s, "DELETE FROM redo_batches WHERE sid=?");
    if (!q) {
        return false;
    }
    sqlite3_bind_int(q, 1, sid);
    return done(s, q);
}

static bool invalidate_redo_self_locked(Session *s) {
    return invalidate_redo_locked(s, s->id);
}

static int start_turn(Session *s, const char *role, const char *raw, size_t len,
                      const char *finish) {
    if (!invalidate_redo_self_locked(s)) {
        return 0;
    }
    sqlite3_stmt *q = prepare(s, "INSERT INTO turns(sid,role,raw,finish) VALUES(?,?,?,?)");
    if (!q) {
        return 0;
    }
    sqlite3_bind_int(q, 1, s->id);
    sqlite3_bind_text(q, 2, role, -1, SQLITE_STATIC);
    sqlite3_bind_blob(q, 3, raw, (int)len, SQLITE_STATIC);
    sqlite3_bind_text(q, 4, finish, -1, SQLITE_STATIC);
    return done(s, q) ? (int)sqlite3_last_insert_rowid(s->db) : 0;
}
static bool event(Session *s, int turn, const char *kind, const char *body) {
    sqlite3_stmt *q = prepare(s, "INSERT INTO events(turn,kind,body) VALUES(?,?,?)");
    if (!q) {
        return false;
    }
    sqlite3_bind_int(q, 1, turn);
    sqlite3_bind_text(q, 2, kind, -1, SQLITE_STATIC);
    sqlite3_bind_text(q, 3, body, -1, SQLITE_STATIC);
    return done(s, q);
}
static bool finish_turn(Session *s, bool ok) {
    if (ok && sql(s, "COMMIT")) {
        redo_flush_trash_locked(s);
        return true;
    }
    sql(s, "ROLLBACK");
    redo_drop_trash_locked(s);
    return false;
}
static bool execute_id(Session *s, const char *query, int id) {
    sqlite3_stmt *q = prepare(s, query);
    if (!q) {
        return false;
    }
    sqlite3_bind_int(q, 1, id);
    return done(s, q);
}
bool session_delete(Session *s, int id) {
    if (!s || !s->db) {
        return false;
    }
    g_mutex_lock(&s->lock);
    if (!sql(s, "BEGIN IMMEDIATE")) {
        g_mutex_unlock(&s->lock);
        return false;
    }
    int next = s->id;
    sqlite3_stmt *q = prepare(s, "SELECT active, (SELECT max(id) FROM sessions WHERE id<>?1) "
                                 "FROM workspace WHERE EXISTS(SELECT 1 FROM sessions WHERE id=?1)");
    bool ok = false;
    if (q) {
        sqlite3_bind_int(q, 1, id);
        int rc = sqlite3_step(q);
        if (rc == SQLITE_ROW) {
            int active = sqlite3_column_int(q, 0), other = sqlite3_column_int(q, 1);
            sqlite3_finalize(q);
            q = NULL;
            ok = other || insert_session(s);
            if (ok && active == id) {
                active = other ? other : (int)sqlite3_last_insert_rowid(s->db);
                ok = execute_id(s, "UPDATE workspace SET active=?", active);
            }
            if (next == id) {
                next = active;
            }
        } else {
            fail(s, rc == SQLITE_DONE ? "Session not found" : sqlite3_errmsg(s->db));
        }
        sqlite3_finalize(q);
    }
    if (ok) {
        redo_collect_trash_locked(s, id);
        sqlite3_stmt *uq = prepare(
            s, "SELECT backup_path FROM undo_files WHERE sid=? AND backup_path IS NOT NULL");
        if (uq) {
            sqlite3_bind_int(uq, 1, id);
            while (sqlite3_step(uq) == SQLITE_ROW) {
                const char *bp = (const char *)sqlite3_column_text(uq, 0);
                if (bp && *bp) {
                    if (!s->redo_trash_paths) {
                        s->redo_trash_paths = g_ptr_array_new_with_free_func(g_free);
                    }
                    g_ptr_array_add(s->redo_trash_paths, g_strdup(bp));
                }
            }
            sqlite3_finalize(uq);
        }
    }
    ok = ok &&
         execute_id(s, "DELETE FROM events WHERE turn IN (SELECT id FROM turns WHERE sid=?)", id) &&
         execute_id(s, "DELETE FROM turns WHERE sid=?", id) &&
         execute_id(s, "DELETE FROM sessions WHERE id=?", id);
    if (!finish_turn(s, ok)) {
        g_mutex_unlock(&s->lock);
        return false;
    }
    if (next != s->id) {
        s->last_turn = 0;
    }
    s->id = next;
    g_mutex_unlock(&s->lock);
    return true;
}
bool session_full_reset(Session *s, bool purge_all_workspaces, char *err, size_t err_size) {
    if (!s || !s->db || !s->path) {
        if (err && err_size) {
            g_strlcpy(err, "No active session database", err_size);
        }
        return false;
    }
    g_mutex_lock(&s->lock);
    redo_drop_trash_locked(s);
    g_autofree char *path_copy = g_strdup(s->path);
    g_autofree char *db_copy = g_strdup(s->db_path);
    bool was_memory = (s->db_path == NULL);
    bool was_interactive = s->interactive;

    if (s->db) {
        sqlite3_close(s->db);
        s->db = NULL;
    }
    if (s->root >= 0) {
        workspace_close_root(s->root);
        s->root = -1;
    }
    free(s->path);
    s->path = NULL;
    g_free(s->db_path);
    s->db_path = NULL;

    if (purge_all_workspaces) {
        g_autofree char *state_root = session_state_root();
        purge_sqlite_files_in(state_root);
        g_autofree char *sessions_dir = g_build_filename(state_root, "sessions", NULL);
        purge_sqlite_files_in(sessions_dir);
        g_autofree char *redo_dir = g_build_filename(state_root, "redo", NULL);
        purge_tree_in(redo_dir);
        g_autofree char *undo_dir = g_build_filename(state_root, "undo", NULL);
        purge_tree_in(undo_dir);
    } else if (db_copy) {
        g_remove(db_copy);
        g_autofree char *wal = g_strconcat(db_copy, "-wal", NULL);
        g_autofree char *shm = g_strconcat(db_copy, "-shm", NULL);
        g_remove(wal);
        g_remove(shm);
    }

    Session next;
    if (!session_open(&next, path_copy, was_memory ? ":memory:" : NULL)) {
        if (err && err_size) {
            g_strlcpy(err, next.error[0] ? next.error : "Failed to recreate session database",
                      err_size);
        }
        session_close(&next);
        // Fall back to an in-memory DB so callers never dereference s->db == NULL.
        if (session_open(&next, path_copy, ":memory:")) {
            s->db = next.db;
            s->root = next.root;
            s->id = next.id;
            s->last_turn = next.last_turn;
            s->path = next.path;
            s->db_path = next.db_path;
            s->interactive = was_interactive;
            next.db = NULL;
            next.root = -1;
            next.path = NULL;
            next.db_path = NULL;
            session_close(&next);
        } else {
            session_close(&next);
        }
        g_mutex_unlock(&s->lock);
        return false;
    }
    s->db = next.db;
    s->root = next.root;
    s->id = next.id;
    s->last_turn = next.last_turn;
    s->path = next.path;
    s->db_path = next.db_path;
    s->interactive = was_interactive;
    s->error[0] = '\0';
    g_autofree char *chdir_path = g_strdup(s->path);
    next.db = NULL;
    next.root = -1;
    next.path = NULL;
    next.db_path = NULL;
    session_close(&next);
    g_mutex_unlock(&s->lock);
    (void)g_chdir(chdir_path);
    return true;
}

static bool record_time(Session *s, int turn, gint64 started, gint64 elapsed) {
    // A reply closes the cycle. Start the next one at the user message (or first local turn).
    sqlite3_stmt *q = prepare(
        s,
        "INSERT INTO timing SELECT id,?2,?3,CASE WHEN role='user' THEN 0 ELSE "
        "max(?3,?2+?3-coalesce("
        "(SELECT CASE WHEN EXISTS(SELECT 1 FROM events WHERE turn=t.id AND kind='say') THEN NULL "
        "ELSE tm.started+tm.elapsed-tm.cycle END FROM turns t LEFT JOIN timing tm ON tm.turn=t.id "
        "WHERE t.sid=?4 AND t.id<?1 ORDER BY t.id DESC LIMIT 1),?2)) END FROM turns WHERE id=?1");
    if (!q) {
        return false;
    }
    sqlite3_bind_int(q, 1, turn);
    sqlite3_bind_int64(q, 2, started);
    sqlite3_bind_int64(q, 3, elapsed);
    sqlite3_bind_int(q, 4, s->id);
    return done(s, q);
}
static bool record_status_time(Session *s, int status, gint64 started, gint64 end) {
    sqlite3_stmt *q = prepare(s, "INSERT INTO status_time VALUES(?,?)");
    if (!q) {
        return false;
    }
    sqlite3_bind_int(q, 1, status);
    sqlite3_bind_int64(q, 2, MAX(1, end - started));
    return done(s, q);
}
bool session_rename_id(Session *s, int sid, const char *title) {
    if (!title || !*title || strlen(title) > 200 || !g_utf8_validate(title, -1, NULL)) {
        return fail(s, "Expected a non-empty UTF-8 title (up to 200 bytes)");
    }
    g_autofree char *clean = g_strstrip(g_strdup(title));
    if (!*clean) {
        return fail(s, "Expected a non-empty title");
    }
    clean[strcspn(clean, "\r\n")] = 0;
    g_mutex_lock(&s->lock);
    bool ok = false;
    if (sql(s, "BEGIN IMMEDIATE")) {
        sqlite3_stmt *q = prepare(
            s, "INSERT INTO session_meta(sid,title) VALUES(?1,?2) "
               "ON CONFLICT(sid) DO UPDATE SET title=excluded.title");
        if (q) {
            sqlite3_bind_int(q, 1, sid);
            sqlite3_bind_text(q, 2, clean, -1, SQLITE_STATIC);
            ok = done(s, q);
        }
        ok = finish_turn(s, ok);
    }
    g_mutex_unlock(&s->lock);
    return ok;
}
bool session_rename(Session *s, const char *title) {
    if (!s || !s->db) {
        return false;
    }
    g_mutex_lock(&s->lock);
    int sid = s->id;
    g_mutex_unlock(&s->lock);
    return session_rename_id(s, sid, title);
}
bool session_has_custom_title(Session *s, int sid) {
    g_mutex_lock(&s->lock);
    sqlite3_stmt *q = prepare(s, "SELECT 1 FROM session_meta WHERE sid=? LIMIT 1");
    bool found = false;
    if (q) {
        sqlite3_bind_int(q, 1, sid);
        found = sqlite3_step(q) == SQLITE_ROW;
        sqlite3_finalize(q);
    }
    g_mutex_unlock(&s->lock);
    return found;
}
bool session_record_undo_file(Session *s, int user_turn, const char *abs_path, bool existed,
                              const char *backup_path) {
    if (!s || !s->db || user_turn <= 0 || !abs_path || !*abs_path) {
        return false;
    }
    g_mutex_lock(&s->lock);
    bool ok = sql(s, "BEGIN IMMEDIATE") && invalidate_redo_self_locked(s);
    if (ok) {
        sqlite3_stmt *q = prepare(
            s, "INSERT INTO undo_files(sid,user_turn,abs_path,existed,backup_path) "
               "SELECT ?1,?2,?3,?4,?5 WHERE NOT EXISTS("
               "SELECT 1 FROM undo_files WHERE sid=?1 AND user_turn=?2 AND abs_path=?3)");
        if (q) {
            sqlite3_bind_int(q, 1, s->id);
            sqlite3_bind_int(q, 2, user_turn);
            sqlite3_bind_text(q, 3, abs_path, -1, SQLITE_STATIC);
            sqlite3_bind_int(q, 4, existed ? 1 : 0);
            sqlite3_bind_text(q, 5, backup_path ? backup_path : "", -1, SQLITE_STATIC);
            ok = done(s, q);
        } else {
            ok = false;
        }
    }
    if (ok || sqlite3_get_autocommit(s->db) == 0) {
        ok = finish_turn(s, ok);
    }
    g_mutex_unlock(&s->lock);
    return ok;
}
static bool redo_batch_exec3(Session *s, const char *query, int batch, int sid, int target) {
    sqlite3_stmt *q = prepare(s, query);
    if (!q) {
        return false;
    }
    sqlite3_bind_int(q, 1, batch);
    sqlite3_bind_int(q, 2, sid);
    sqlite3_bind_int(q, 3, target);
    return done(s, q);
}

static bool redo_batch_exec1(Session *s, const char *query, int batch) {
    sqlite3_stmt *q = prepare(s, query);
    if (!q) {
        return false;
    }
    sqlite3_bind_int(q, 1, batch);
    return done(s, q);
}

static bool archive_redo_batch_locked(Session *s, int target_turn, const char *prompt,
                                      int *batch_out) {
    sqlite3_stmt *q = prepare(s, "INSERT INTO redo_batches(sid,from_turn,prompt) VALUES(?,?,?)");
    if (!q) {
        return false;
    }
    sqlite3_bind_int(q, 1, s->id);
    sqlite3_bind_int(q, 2, target_turn);
    sqlite3_bind_text(q, 3, prompt ? prompt : "", -1, SQLITE_STATIC);
    if (!done(s, q)) {
        return false;
    }
    int batch = (int)sqlite3_last_insert_rowid(s->db);
    bool ok =
        redo_batch_exec3(s,
                         "INSERT INTO redo_turns(batch,id,sid,role,raw,finish) "
                         "SELECT ?1,id,sid,role,raw,finish FROM turns WHERE sid=?2 AND id>=?3",
                         batch, s->id, target_turn) &&
        redo_batch_exec3(s,
                         "INSERT INTO redo_events(batch,id,turn,kind,body) "
                         "SELECT ?1,id,turn,kind,body FROM events WHERE turn IN "
                         "(SELECT id FROM turns WHERE sid=?2 AND id>=?3)",
                         batch, s->id, target_turn) &&
        redo_batch_exec3(s,
                         "INSERT INTO redo_timing(batch,turn,started,elapsed,cycle) "
                         "SELECT ?1,turn,started,elapsed,cycle FROM timing WHERE turn IN "
                         "(SELECT id FROM turns WHERE sid=?2 AND id>=?3)",
                         batch, s->id, target_turn) &&
        redo_batch_exec3(s,
                         "INSERT INTO redo_status_time(batch,status,elapsed) "
                         "SELECT ?1,status,elapsed FROM status_time WHERE status IN "
                         "(SELECT e.id FROM events e JOIN turns t ON t.id=e.turn "
                         "WHERE t.sid=?2 AND t.id>=?3)",
                         batch, s->id, target_turn) &&
        redo_batch_exec3(s,
                         "INSERT INTO redo_ask_answers(batch,question,answer) "
                         "SELECT ?1,question,answer FROM ask_answers WHERE question IN "
                         "(SELECT e.id FROM events e JOIN turns t ON t.id=e.turn "
                         "WHERE t.sid=?2 AND t.id>=?3)",
                         batch, s->id, target_turn) &&
        redo_batch_exec3(s,
                         "INSERT INTO redo_undo_files(batch,id,user_turn,abs_path,existed,"
                         "backup_path) SELECT ?1,id,user_turn,abs_path,existed,backup_path "
                         "FROM undo_files WHERE sid=?2 AND user_turn>=?3",
                         batch, s->id, target_turn);
    if (ok && batch_out) {
        *batch_out = batch;
    }
    return ok;
}

bool session_undo_from_turn_ex(Session *s, int from_turn, char **prompt_out,
                               GPtrArray **undo_entries_out, int *turns_removed_out,
                               int *redo_batch_out) {
    if (prompt_out) {
        *prompt_out = NULL;
    }
    if (undo_entries_out) {
        *undo_entries_out = NULL;
    }
    if (turns_removed_out) {
        *turns_removed_out = 0;
    }
    if (redo_batch_out) {
        *redo_batch_out = 0;
    }
    g_mutex_lock(&s->lock);
    if (!sql(s, "BEGIN IMMEDIATE")) {
        g_mutex_unlock(&s->lock);
        return false;
    }
    sqlite3_stmt *q = NULL;
    if (from_turn > 0) {
        q = prepare(s, "SELECT id, raw FROM turns WHERE sid=? AND role='user' AND id<=? "
                       "ORDER BY id DESC LIMIT 1");
    } else {
        q = prepare(s, "SELECT id, raw FROM turns WHERE sid=? AND role='user' "
                       "ORDER BY id DESC LIMIT 1");
    }
    int target_turn = 0;
    g_autofree char *prompt = NULL;
    if (q) {
        sqlite3_bind_int(q, 1, s->id);
        if (from_turn > 0) {
            sqlite3_bind_int(q, 2, from_turn);
        }
        if (sqlite3_step(q) == SQLITE_ROW) {
            target_turn = sqlite3_column_int(q, 0);
            const void *blob = sqlite3_column_blob(q, 1);
            int blen = sqlite3_column_bytes(q, 1);
            prompt = blob && blen > 0 ? g_strndup((const char *)blob, (size_t)blen) : g_strdup("");
        }
        sqlite3_finalize(q);
    }
    if (!target_turn) {
        q = prepare(s, from_turn > 0
                           ? "SELECT id FROM turns WHERE sid=? AND id<=? ORDER BY id DESC LIMIT 1"
                           : "SELECT id FROM turns WHERE sid=? ORDER BY id DESC LIMIT 1");
        if (q) {
            sqlite3_bind_int(q, 1, s->id);
            if (from_turn > 0) {
                sqlite3_bind_int(q, 2, from_turn);
            }
            if (sqlite3_step(q) == SQLITE_ROW) {
                target_turn = sqlite3_column_int(q, 0);
            }
            sqlite3_finalize(q);
        }
    }
    if (!target_turn) {
        sql(s, "ROLLBACK");
        g_mutex_unlock(&s->lock);
        return fail(s, "Nothing to undo in this session.");
    }

    GPtrArray *entries = g_ptr_array_new_with_free_func(undo_entry_free);
    q = prepare(s, "SELECT abs_path, existed, backup_path FROM undo_files "
                   "WHERE sid=? AND user_turn>=? ORDER BY id ASC");
    if (q) {
        sqlite3_bind_int(q, 1, s->id);
        sqlite3_bind_int(q, 2, target_turn);
        while (sqlite3_step(q) == SQLITE_ROW) {
            const char *ap = (const char *)sqlite3_column_text(q, 0);
            bool ex = sqlite3_column_int(q, 1) != 0;
            const char *bp = (const char *)sqlite3_column_text(q, 2);
            g_ptr_array_add(entries, undo_entry_new(ap, ex, (bp && *bp) ? bp : NULL));
        }
        sqlite3_finalize(q);
    }

    int removed = 0;
    q = prepare(s, "SELECT count(*) FROM turns WHERE sid=? AND id>=?");
    if (q) {
        sqlite3_bind_int(q, 1, s->id);
        sqlite3_bind_int(q, 2, target_turn);
        if (sqlite3_step(q) == SQLITE_ROW) {
            removed = sqlite3_column_int(q, 0);
        }
        sqlite3_finalize(q);
    }

    bool ok = true;
    int redo_batch = 0;
    if (ok) {
        ok = archive_redo_batch_locked(s, target_turn, prompt, &redo_batch);
    }
    if (ok) {
        sqlite3_stmt *d1 = prepare(
            s, "DELETE FROM events WHERE turn IN (SELECT id FROM turns WHERE sid=? AND id>=?)");
        if (d1) {
            sqlite3_bind_int(d1, 1, s->id);
            sqlite3_bind_int(d1, 2, target_turn);
            ok = done(s, d1);
        } else {
            ok = false;
        }
    }
    if (ok) {
        sqlite3_stmt *d2 = prepare(s, "DELETE FROM turns WHERE sid=? AND id>=?");
        if (d2) {
            sqlite3_bind_int(d2, 1, s->id);
            sqlite3_bind_int(d2, 2, target_turn);
            ok = done(s, d2);
        } else {
            ok = false;
        }
    }
    if (ok) {
        sqlite3_stmt *d3 = prepare(s, "DELETE FROM undo_files WHERE sid=? AND user_turn>=?");
        if (d3) {
            sqlite3_bind_int(d3, 1, s->id);
            sqlite3_bind_int(d3, 2, target_turn);
            ok = done(s, d3);
        } else {
            ok = false;
        }
    }
    ok = finish_turn(s, ok);
    if (ok) {
        q = prepare(s, "SELECT coalesce(max(id), 0) FROM turns WHERE sid=?");
        if (q) {
            sqlite3_bind_int(q, 1, s->id);
            if (sqlite3_step(q) == SQLITE_ROW) {
                s->last_turn = sqlite3_column_int(q, 0);
            }
            sqlite3_finalize(q);
        }
        if (prompt_out) {
            *prompt_out = g_steal_pointer(&prompt);
        }
        if (undo_entries_out) {
            *undo_entries_out = g_steal_pointer(&entries);
        } else {
            g_ptr_array_unref(entries);
        }
        if (turns_removed_out) {
            *turns_removed_out = removed;
        }
        if (redo_batch_out) {
            *redo_batch_out = redo_batch;
        }
    } else {
        g_ptr_array_unref(entries);
    }
    g_mutex_unlock(&s->lock);
    return ok;
}

bool session_undo_from_turn(Session *s, int from_turn, char **prompt_out,
                            GPtrArray **undo_entries_out, int *turns_removed_out) {
    return session_undo_from_turn_ex(s, from_turn, prompt_out, undo_entries_out, turns_removed_out,
                                     NULL);
}

bool session_undo_turn(Session *s, char **prompt_out, GPtrArray **undo_entries_out,
                       int *turns_removed_out) {
    return session_undo_from_turn(s, 0, prompt_out, undo_entries_out, turns_removed_out);
}

bool session_redo_prepare_files(Session *s, int redo_batch, GPtrArray *undo_entries) {
    if (redo_batch <= 0 || !undo_entries || undo_entries->len == 0) {
        return true;
    }
    g_mutex_lock(&s->lock);
    GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    g_autoptr(GPtrArray) paths = g_ptr_array_new_with_free_func(g_free);
    for (guint i = 0; i < undo_entries->len; i++) {
        UndoEntry *e = undo_entries->pdata[i];
        if (!e || !e->abs_path || !*e->abs_path || g_hash_table_contains(seen, e->abs_path)) {
            continue;
        }
        g_hash_table_add(seen, g_strdup(e->abs_path));
        g_ptr_array_add(paths, g_strdup(e->abs_path));
    }
    g_hash_table_unref(seen);

    bool ok = sql(s, "BEGIN IMMEDIATE");
    if (!ok) {
        g_mutex_unlock(&s->lock);
        return false;
    }
    if (ok) {
        sqlite3_stmt *q = prepare(s,
                                  "INSERT INTO redo_files(batch,seq,abs_path,existed,backup_path) "
                                  "VALUES(?,?,?,?,?)");
        if (!q) {
            ok = false;
        } else {
            int seq = 0;
            for (guint i = 0; ok && i < paths->len; i++) {
                const char *path = paths->pdata[i];
                UndoEntry *re = undo_capture_redo_file(s->path, redo_batch, path, ++seq);
                if (!re) {
                    continue;
                }
                sqlite3_reset(q);
                sqlite3_clear_bindings(q);
                sqlite3_bind_int(q, 1, redo_batch);
                sqlite3_bind_int(q, 2, seq);
                sqlite3_bind_text(q, 3, re->abs_path, -1, SQLITE_STATIC);
                sqlite3_bind_int(q, 4, re->existed ? 1 : 0);
                sqlite3_bind_text(q, 5, re->backup_path ? re->backup_path : "", -1, SQLITE_STATIC);
                if (sqlite3_step(q) != SQLITE_DONE) {
                    fail(s, sqlite3_errmsg(s->db));
                    ok = false;
                }
                undo_entry_free(re);
            }
            sqlite3_finalize(q);
        }
        ok = finish_turn(s, ok);
        if (!ok) {
            undo_redo_cleanup_batch(s->path, redo_batch);
        }
    }
    g_mutex_unlock(&s->lock);
    return ok;
}

bool session_redo_available(Session *s) {
    g_mutex_lock(&s->lock);
    sqlite3_stmt *q = prepare(s, "SELECT 1 FROM redo_batches WHERE sid=? LIMIT 1");
    bool found = false;
    if (q) {
        sqlite3_bind_int(q, 1, s->id);
        found = sqlite3_step(q) == SQLITE_ROW;
        sqlite3_finalize(q);
    }
    g_mutex_unlock(&s->lock);
    return found;
}

int session_last_user_turn(Session *s) {
    if (!s || !s->db) {
        return 0;
    }
    g_mutex_lock(&s->lock);
    sqlite3_stmt *q =
        prepare(s, "SELECT coalesce(max(id),0) FROM turns WHERE sid=? AND role='user'");
    int turn = 0;
    if (q) {
        sqlite3_bind_int(q, 1, s->id);
        if (sqlite3_step(q) == SQLITE_ROW) {
            turn = sqlite3_column_int(q, 0);
        }
        sqlite3_finalize(q);
    }
    g_mutex_unlock(&s->lock);
    return turn;
}

bool session_redo(Session *s, GPtrArray **redo_files_out, int *turns_restored_out,
                  int *redo_batch_out) {
    if (redo_files_out) {
        *redo_files_out = NULL;
    }
    if (turns_restored_out) {
        *turns_restored_out = 0;
    }
    if (redo_batch_out) {
        *redo_batch_out = 0;
    }
    g_mutex_lock(&s->lock);
    if (!sql(s, "BEGIN IMMEDIATE")) {
        g_mutex_unlock(&s->lock);
        return false;
    }
    sqlite3_stmt *q = prepare(s, "SELECT id FROM redo_batches WHERE sid=? ORDER BY id DESC LIMIT 1");
    int batch = 0;
    if (q) {
        sqlite3_bind_int(q, 1, s->id);
        if (sqlite3_step(q) == SQLITE_ROW) {
            batch = sqlite3_column_int(q, 0);
        }
        sqlite3_finalize(q);
    }
    if (!batch) {
        sql(s, "ROLLBACK");
        fail(s, "Nothing to redo in this session.");
        g_mutex_unlock(&s->lock);
        return false;
    }
    GPtrArray *files = g_ptr_array_new_with_free_func(undo_entry_free);
    q = prepare(s, "SELECT abs_path,existed,backup_path FROM redo_files WHERE batch=? "
                   "ORDER BY seq ASC");
    if (q) {
        sqlite3_bind_int(q, 1, batch);
        while (sqlite3_step(q) == SQLITE_ROW) {
            const char *ap = (const char *)sqlite3_column_text(q, 0);
            bool ex = sqlite3_column_int(q, 1) != 0;
            const char *bp = (const char *)sqlite3_column_text(q, 2);
            g_ptr_array_add(files, undo_entry_new(ap, ex, (bp && *bp) ? bp : NULL));
        }
        sqlite3_finalize(q);
    }
    int turns_restored = 0;
    q = prepare(s, "SELECT count(*) FROM redo_turns WHERE batch=?");
    if (q) {
        sqlite3_bind_int(q, 1, batch);
        if (sqlite3_step(q) == SQLITE_ROW) {
            turns_restored = sqlite3_column_int(q, 0);
        }
        sqlite3_finalize(q);
    }
    bool ok = true;
    if (ok) {
        ok = redo_batch_exec1(s,
                              "INSERT INTO turns(id,sid,role,raw,finish) "
                              "SELECT id,sid,role,raw,finish FROM redo_turns WHERE batch=?1 "
                              "ORDER BY id",
                              batch) &&
             redo_batch_exec1(s,
                              "INSERT INTO events(id,turn,kind,body) "
                              "SELECT id,turn,kind,body FROM redo_events WHERE batch=?1 ORDER BY id",
                              batch) &&
             redo_batch_exec1(s,
                              "INSERT INTO timing(turn,started,elapsed,cycle) "
                              "SELECT turn,started,elapsed,cycle FROM redo_timing WHERE batch=?1",
                              batch) &&
             redo_batch_exec1(s,
                              "INSERT INTO status_time(status,elapsed) "
                              "SELECT status,elapsed FROM redo_status_time WHERE batch=?1",
                              batch) &&
             redo_batch_exec1(s,
                              "INSERT INTO ask_answers(question,answer) "
                              "SELECT question,answer FROM redo_ask_answers WHERE batch=?1",
                              batch) &&
             redo_batch_exec1(s,
                              "INSERT INTO undo_files(id,sid,user_turn,abs_path,existed,"
                              "backup_path) SELECT id,(SELECT sid FROM redo_batches WHERE id=?1),"
                              "user_turn,abs_path,existed,backup_path FROM redo_undo_files "
                              "WHERE batch=?1 ORDER BY id",
                              batch) &&
             redo_batch_exec1(s, "DELETE FROM redo_batches WHERE id=?1", batch);
    }
    ok = finish_turn(s, ok);
    if (ok) {
        q = prepare(s, "SELECT coalesce(max(id),0) FROM turns WHERE sid=?");
        if (q) {
            sqlite3_bind_int(q, 1, s->id);
            if (sqlite3_step(q) == SQLITE_ROW) {
                s->last_turn = sqlite3_column_int(q, 0);
            }
            sqlite3_finalize(q);
        }
        if (turns_restored_out) {
            *turns_restored_out = turns_restored;
        }
        if (redo_batch_out) {
            *redo_batch_out = batch;
        }
        if (redo_files_out) {
            *redo_files_out = g_steal_pointer(&files);
        }
    }
    g_clear_pointer(&files, g_ptr_array_unref);
    g_mutex_unlock(&s->lock);
    return ok;
}
char *session_export_markdown(Session *s) {
    if (!s || !s->db) {
        return g_strdup("");
    }
    g_mutex_lock(&s->lock);
    int sid = s->id;
    g_autofree char *spath = g_strdup(s->path ? s->path : ".");
    g_mutex_unlock(&s->lock);
    g_autofree char *title = session_title(s);
    g_autoptr(GPtrArray) evs = session_events(s, 10000);
    GString *md = g_string_new(NULL);
    g_string_append_printf(md, "# %s\n\n_Session #%03d · Workspace `%s`_\n\n", title, sid, spath);
    for (guint i = 0; i < evs->len; i++) {
        Event *e = evs->pdata[i];
        if (!strcmp(e->kind, "user")) {
            g_string_append_printf(md, "## User\n\n%s\n\n", e->body);
        } else if (!strcmp(e->kind, "say")) {
            g_string_append_printf(md, "## Assistant\n\n%s\n\n", e->body);
        } else if (!strcmp(e->kind, "status")) {
            g_string_append_printf(md, "> _%s_\n\n", e->body);
        } else if (!strcmp(e->kind, "out") || !strcmp(e->kind, "err")) {
            g_string_append_printf(md, "```text\n§%s %s\n```\n\n", e->kind, e->body);
        } else if (!strcmp(e->kind, "compact")) {
            g_string_append_printf(md, "---\n_%s_\n---\n\n", e->body);
        }
    }
    return g_string_free(md, false);
}
bool session_note_ex(Session *s, const char *display, const char *model_text) {
    if (!display) {
        display = "";
    }
    if (!model_text) {
        model_text = display;
    }
    size_t len = strlen(display);
    size_t mlen = strlen(model_text);
    if (len > MESSAGE_LIMIT || mlen > MESSAGE_LIMIT || !g_utf8_validate(display, len, NULL) ||
        !g_utf8_validate(model_text, mlen, NULL)) {
        return fail(s, "Expected UTF-8 text, up to 256 KiB");
    }
    g_mutex_lock(&s->lock);
    if (!sql(s, "BEGIN IMMEDIATE")) {
        g_mutex_unlock(&s->lock);
        return false;
    }
    int turn = start_turn(s, "user", display, len, "complete");
    bool ok = turn && event(s, turn, "user", display);
    if (ok && strcmp(display, model_text) != 0) {
        ok = event(s, turn, "user_model", model_text);
    }
    ok = finish_turn(s, ok && record_time(s, turn, g_get_real_time(), 0));
    if (ok) {
        s->last_turn = turn;
    }
    g_mutex_unlock(&s->lock);
    return ok;
}
bool session_note(Session *s, const char *text) {
    return session_note_ex(s, text, text);
}
GHashTable *session_model_texts(GPtrArray *events) {
    GHashTable *map = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
    for (guint i = 0; events && i < events->len; i++) {
        const Event *e = events->pdata[i];
        if (e && g_str_equal(e->kind, "user_model") && e->body && *e->body) {
            g_hash_table_replace(map, GINT_TO_POINTER(e->turn), g_strdup(e->body));
        }
    }
    return map;
}
bool session_compact_note(Session *s, const char *summary) {
    if (!summary || !*summary) {
        return false;
    }
    g_mutex_lock(&s->lock);
    if (!sql(s, "BEGIN IMMEDIATE")) {
        g_mutex_unlock(&s->lock);
        return false;
    }
    int turn = start_turn(s, "system", summary, strlen(summary), "complete");
    bool ok = finish_turn(s, turn && event(s, turn, "compact", summary) &&
                                 record_time(s, turn, g_get_real_time(), 0));
    if (ok) {
        s->last_turn = turn;
    }
    g_mutex_unlock(&s->lock);
    return ok;
}
static bool answer_question(Session *s, int question, const char *answer) {
    sqlite3_stmt *q = prepare(
        s, "INSERT INTO ask_answers SELECT e.id,?2 FROM events e JOIN turns t ON t.id=e.turn WHERE "
           "e.id=?1 AND e.kind='ask' AND t.sid=?3 ON CONFLICT(question) DO NOTHING");
    if (!q) {
        return false;
    }
    sqlite3_bind_int(q, 1, question);
    sqlite3_bind_text(q, 2, answer, -1, SQLITE_STATIC);
    sqlite3_bind_int(q, 3, s->id);
    if (!done(s, q)) {
        return false;
    }
    if (!sqlite3_changes(s->db)) {
        return fail(s, "Question is no longer open.");
    }
    q = prepare(
        s,
        "INSERT INTO events(turn,kind,body) SELECT turn,'out','ask: '||?2 FROM events WHERE id=?1");
    if (!q) {
        return false;
    }
    sqlite3_bind_int(q, 1, question);
    sqlite3_bind_text(q, 2, answer, -1, SQLITE_STATIC);
    return done(s, q);
}
bool session_answer(Session *s, int question, const char *answer) {
    if (!s || !s->db || !answer || !*answer || strlen(answer) > MESSAGE_LIMIT ||
        !g_utf8_validate(answer, -1, NULL)) {
        return fail(s, "Expected a nonempty UTF-8 answer, up to 256 KiB");
    }
    g_mutex_lock(&s->lock);
    if (!sql(s, "BEGIN IMMEDIATE")) {
        g_mutex_unlock(&s->lock);
        return false;
    }
    bool ok = invalidate_redo_self_locked(s) && answer_question(s, question, answer);
    ok = finish_turn(s, ok);
    g_mutex_unlock(&s->lock);
    return ok;
}
bool session_apply(Session *s, const char *raw, size_t size, Finish finish, bool *accepted) {
    *accepted = false;
    if (size > MESSAGE_LIMIT) {
        return fail(s, "Message exceeds 256 KiB");
    }
    Batch *b = protocol_parse(raw, size, finish);
    bool ok = session_apply_batch(s, raw, b, finish, accepted);
    batch_free(b);
    return ok;
}
bool session_apply_batch(Session *s, const char *raw, const Batch *b, Finish finish,
                         bool *accepted) {
    if (!s || !s->db) {
        return false;
    }
    gint64 started = g_get_real_time(), clock = g_get_monotonic_time();
    gint64 status_start = clock;
    int status_id = 0;
    *accepted = false;
    g_mutex_lock(&s->lock);
    if (!sql(s, "BEGIN IMMEDIATE")) {
        g_mutex_unlock(&s->lock);
        return false;
    }
    int turn = start_turn(s, "assistant", raw, b->kept_bytes, finish_name(finish));
    bool ok = turn != 0, failed = false;
    if (ok && b->issue) {
        g_autofree char *message = g_strdup_printf("%s: %s", b->issue, b->detail);
        ok = event(s, turn, "err", message);
    }
    for (guint i = 0; ok && i < b->blocks->len; i++) {
        Block *block = b->blocks->pdata[i];
        if (g_str_equal(block->name, "read")) {
            const char *kind;
            g_autofree char *body = workspace_read(s->root, block->argument, &kind);
            ok = event(s, turn, kind, body);
            if (g_str_equal(kind, "err")) {
                failed = true;
                if (ok && i + 1 < b->blocks->len) {
                    g_autoptr(GString) skipped = g_string_new(NULL);
                    for (guint j = i + 1; j < b->blocks->len; j++) {
                        Block *next = b->blocks->pdata[j];
                        g_string_append_printf(skipped, "%s%s", j == i + 1 ? "" : ", ", next->name);
                    }
                    ok = event(s, turn, "aborted", skipped->str);
                }
                break;
            }
        } else if (g_str_equal(block->name, "ask")) {
            g_autofree char *question = g_strconcat(block->argument, "\n", block->body->str, NULL);
            ok = event(s, turn, "ask", question);
            if (ok && !s->interactive) {
                g_autofree char *first =
                    g_strndup(block->body->str, strcspn(block->body->str, "|\n"));
                g_autofree char *answer = g_strconcat(g_strstrip(first), " (auto)", NULL);
                ok = answer_question(s, sqlite3_last_insert_rowid(s->db), answer);
            }
        } else if (g_str_equal(block->name, "status")) {
            if (status_id) {
                gint64 now = g_get_monotonic_time();
                ok = record_status_time(s, status_id, status_start, now);
                status_start = now;
            }
            ok = ok && event(s, turn, "status", block->argument);
            status_id = sqlite3_last_insert_rowid(s->db);
        } else {
            const char *ekind = g_str_equal(block->name, "final") ? "say" : block->name;
            ok = event(s, turn, ekind, block->body->str);
        }
    }
    if (ok && b->partial) {
        ok = event(s, turn, "partial", b->partial);
    }
    gint64 end = g_get_monotonic_time();
    if (ok && status_id) {
        ok = record_status_time(s, status_id, status_start, end);
    }
    ok = finish_turn(s, ok && record_time(s, turn, started, MAX(1, end - clock)));
    *accepted = ok && !b->issue && !failed;
    if (ok) {
        s->last_turn = turn;
    }
    g_mutex_unlock(&s->lock);
    return ok;
}
void tool_event_free(gpointer data) {
    ToolEvent *te = data;
    if (!te) {
        return;
    }
    g_free(te->kind);
    g_free(te->body);
    g_free(te);
}
bool session_commit_agent_turn(Session *s, const char *raw, const Batch *b, Finish finish,
                               const char *reasoning, GPtrArray *tool_events, gint64 elapsed_us,
                               bool *accepted) {
    gint64 real_elapsed = MAX(1, elapsed_us);
    gint64 started = g_get_real_time() - real_elapsed;
    int status_id = 0;
    if (accepted) {
        *accepted = false;
    }
    g_mutex_lock(&s->lock);
    if (!sql(s, "BEGIN IMMEDIATE")) {
        g_mutex_unlock(&s->lock);
        return false;
    }
    int turn = start_turn(s, "assistant", raw, b ? b->kept_bytes : strlen(raw), finish_name(finish));
    bool ok = turn != 0, failed = false;
    if (ok && reasoning && *reasoning) {
        ok = event(s, turn, "reasoning", reasoning);
    }
    if (ok && b && b->issue) {
        g_autofree char *message = g_strdup_printf("%s: %s", b->issue, b->detail);
        ok = event(s, turn, "err", message);
    }
    if (b) {
        for (guint i = 0; ok && i < b->blocks->len; i++) {
            Block *block = b->blocks->pdata[i];
            if (g_str_equal(block->name, "ask")) {
                g_autofree char *question =
                    g_strconcat(block->argument, "\n", block->body->str, NULL);
                ok = event(s, turn, "ask", question);
                if (ok && !s->interactive) {
                    g_autofree char *first =
                        g_strndup(block->body->str, strcspn(block->body->str, "|\n"));
                    g_autofree char *answer = g_strconcat(g_strstrip(first), " (auto)", NULL);
                    ok = answer_question(s, (int)sqlite3_last_insert_rowid(s->db), answer);
                }
            } else if (g_str_equal(block->name, "status")) {
                ok = ok && event(s, turn, "status", block->argument);
                status_id = (int)sqlite3_last_insert_rowid(s->db);
            } else if (g_str_equal(block->name, "memo") || g_str_equal(block->name, "todo") ||
                       g_str_equal(block->name, "say") || g_str_equal(block->name, "final")) {
                const char *ekind = g_str_equal(block->name, "final") ? "say" : block->name;
                ok = event(s, turn, ekind, block->body->str);
            }
        }
    }
    if (tool_events) {
        for (guint i = 0; ok && i < tool_events->len; i++) {
            ToolEvent *te = tool_events->pdata[i];
            ok = event(s, turn, te->kind, te->body);
            if (g_str_equal(te->kind, "err")) {
                failed = true;
            }
        }
    }
    if (ok && b && b->partial) {
        ok = event(s, turn, "partial", b->partial);
    }
    if (ok && status_id) {
        ok = record_status_time(s, status_id, 0, real_elapsed);
    }
    ok = finish_turn(s, ok && record_time(s, turn, started, real_elapsed));
    if (accepted) {
        *accepted = ok && (!b || !b->issue) && !failed;
    }
    if (ok) {
        s->last_turn = turn;
    }
    g_mutex_unlock(&s->lock);
    return ok;
}
bool session_commit_plain_turn(Session *s, const char *content, Finish finish,
                               const char *reasoning, gint64 elapsed_us) {
    gint64 real_elapsed = MAX(1, elapsed_us);
    gint64 started = g_get_real_time() - real_elapsed;
    const char *raw = content ? content : "";
    g_mutex_lock(&s->lock);
    if (!sql(s, "BEGIN IMMEDIATE")) {
        g_mutex_unlock(&s->lock);
        return false;
    }
    int turn = start_turn(s, "assistant", raw, strlen(raw), finish_name(finish));
    bool ok = turn != 0;
    if (ok && reasoning && *reasoning) {
        ok = event(s, turn, "reasoning", reasoning);
    }
    if (ok && *raw) {
        ok = event(s, turn, "say", raw);
    }
    ok = finish_turn(s, ok && record_time(s, turn, started, real_elapsed));
    if (ok) {
        s->last_turn = turn;
    }
    g_mutex_unlock(&s->lock);
    return ok;
}
static void free_event(gpointer data) {
    Event *e = data;
    g_free(e->kind);
    g_free(e->body);
    g_free(e->answer);
    g_free(e);
}
static GPtrArray *collect(Session *s, const char *query, int id, int limit) {
    GPtrArray *events = g_ptr_array_new_with_free_func(free_event);
    sqlite3_stmt *q = prepare(s, query);
    if (!q) {
        return events;
    }
    sqlite3_bind_int(q, 1, id);
    sqlite3_bind_int(q, 2, limit);
    while (sqlite3_step(q) == SQLITE_ROW) {
        Event *e = g_new0(Event, 1);
        e->id = sqlite3_column_int(q, 0);
        e->turn = sqlite3_column_int(q, 1);
        e->kind = g_strdup((const char *)sqlite3_column_text(q, 2));
        e->body = g_strdup((const char *)sqlite3_column_text(q, 3));
        if (sqlite3_column_count(q) > 4) {
            e->elapsed_us = sqlite3_column_int64(q, 4);
            e->cycle_us = sqlite3_column_int64(q, 5);
            e->answer = g_strdup((const char *)sqlite3_column_text(q, 6));
        }
        g_ptr_array_add(events, e);
    }
    sqlite3_finalize(q);
    return events;
}
GPtrArray *session_events(Session *s, int limit) {
    if (!s || !s->db) {
        return g_ptr_array_new_with_free_func(free_event);
    }
    g_mutex_lock(&s->lock);
    GPtrArray *out = collect(
        s,
        "SELECT * FROM (SELECT e.id,e.turn,e.kind,e.body FROM events e JOIN turns t ON "
        "t.id=e.turn WHERE sid=? ORDER BY e.id DESC LIMIT ?) ORDER BY id",
        s->id, limit);
    sqlite3_db_release_memory(s->db);
    g_mutex_unlock(&s->lock);
    return out;
}
GPtrArray *session_chat_ex(Session *s, int turn_limit, bool include_memo) {
    if (!s || !s->db) {
        return g_ptr_array_new_with_free_func(free_event);
    }
    const char *q =
        include_memo
            ? "SELECT e.id,e.turn,kind,CASE WHEN kind IN "
              "('say','user','partial','status','ask','compact','memo','reasoning') THEN body "
              "WHEN body LIKE 'wait:%' OR body LIKE '§from %' THEN substr(body,1,240) "
              "WHEN instr(body,char(10))>0 THEN substr(body,1,min(160,instr(body,char(10))-1)) "
              "ELSE substr(body,1,160) END,coalesce(st.elapsed,tm.elapsed),tm.cycle,a.answer FROM "
              "events e LEFT JOIN timing tm ON tm.turn=e.turn LEFT JOIN status_time st ON "
              "st.status=e.id LEFT JOIN ask_answers a ON a.question=e.id WHERE e.turn IN (SELECT "
              "id FROM turns WHERE sid=? ORDER BY id DESC LIMIT ?) AND kind NOT IN "
              "('todo','user_model') "
              "AND NOT(kind='out' AND body LIKE 'ask: %') ORDER BY e.turn,e.id"
            : "SELECT e.id,e.turn,kind,CASE WHEN kind IN "
              "('say','user','partial','status','ask','compact') THEN body "
              "WHEN body LIKE 'wait:%' OR body LIKE '§from %' THEN substr(body,1,240) "
              "WHEN instr(body,char(10))>0 THEN substr(body,1,min(160,instr(body,char(10))-1)) "
              "ELSE substr(body,1,160) END,coalesce(st.elapsed,tm.elapsed),tm.cycle,a.answer FROM "
              "events e LEFT JOIN timing tm ON tm.turn=e.turn LEFT JOIN status_time st ON "
              "st.status=e.id LEFT JOIN ask_answers a ON a.question=e.id WHERE e.turn IN (SELECT "
              "id FROM turns WHERE sid=? ORDER BY id DESC LIMIT ?) AND kind NOT IN "
              "('memo','reasoning','todo','user_model') "
              "AND NOT(kind='out' AND body LIKE 'ask: %') ORDER BY e.turn,e.id";
    g_mutex_lock(&s->lock);
    GPtrArray *out = collect(s, q, s->id, turn_limit);
    sqlite3_db_release_memory(s->db);
    g_mutex_unlock(&s->lock);
    return out;
}
GPtrArray *session_chat(Session *s, int turn_limit) {
    return session_chat_ex(s, turn_limit, false);
}
static bool event_is_read(const Event *e) {
    return (!strcmp(e->kind, "out") || !strcmp(e->kind, "err")) &&
           g_str_has_prefix(e->body, "read ");
}
char *activity_summary(GPtrArray *events, guint first, guint end, bool group_tools) {
    enum { COMMANDS, EDITS, READS, TOOLS, ERRORS, COUNT };
    guint counts[COUNT] = {0};
    const char *const units[COUNT] = {"command", "edit", "read", "tool", "error"};
    for (guint i = first; i < end; i++) {
        Event *e = events->pdata[i];
        bool out = !strcmp(e->kind, "out"), error = !strcmp(e->kind, "err");
        if (!out && !error) {
            continue;
        }
        counts[ERRORS] += error;
        if (event_is_read(e)) {
            counts[READS]++;
        } else if (g_str_has_prefix(e->body, "bash ") || g_str_has_prefix(e->body, "bg ")) {
            counts[COMMANDS]++;
        } else if (g_str_has_prefix(e->body, "edit ") || g_str_has_prefix(e->body, "write ") ||
                   g_str_has_prefix(e->body, "patch ") || g_str_has_prefix(e->body, "mv ") ||
                   g_str_has_prefix(e->body, "rm ")) {
            counts[EDITS]++;
        } else if (out) {
            counts[TOOLS]++;
        }
    }
    if (group_tools) {
        counts[TOOLS] += counts[READS] + counts[COMMANDS];
        counts[READS] = counts[COMMANDS] = 0;
    }
    GString *s = g_string_new(NULL);
    for (int i = 0; i < COUNT; i++) {
        if (counts[i]) {
            g_string_append_printf(s, "%s%u %s%s", s->len ? ", " : "", counts[i], units[i],
                                   counts[i] == 1 ? "" : "s");
        }
    }
    if (!s->len) {
        g_string_free(s, true);
        return NULL;
    }
    return g_string_free(s, false);
}
static bool is_valid_cmd_slug(const char *s, size_t len) {
    if (!s || !len || len >= 32) {
        return false;
    }
    if (!(s[0] >= 'a' && s[0] <= 'z')) {
        return false;
    }
    for (size_t i = 1; i < len; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}
static bool is_meta_cmd_name(const char *name) {
    static const char *const metas[] = {"memo", "status", "todo", "say",
                                        "final",    "ask",    "end",  "report"};
    for (size_t i = 0; i < G_N_ELEMENTS(metas); i++) {
        if (!strcmp(name, metas[i])) {
            return true;
        }
    }
    return false;
}
static bool is_known_header_line_for(const char *line, const char *parent_cmd,
                                     GHashTable *turn_cmds) {
    if (!line) {
        return false;
    }
    if (g_str_has_prefix(line, "§")) {
        return true;
    }
    if (*line != '&') {
        return false;
    }
    size_t n = strcspn(line + 1, " \t\r\n");
    if (!is_valid_cmd_slug(line + 1, n)) {
        return false;
    }
    char name[32];
    memcpy(name, line + 1, n);
    name[n] = '\0';
    if (parent_cmd && (!strcmp(parent_cmd, "sub") || !strcmp(parent_cmd, "submsg")) &&
        !strcmp(name, "report")) {
        return false;
    }
    static const char *const cmds[] = {
        "memo", "status", "todo",   "say",     "final",  "ask",     "end",
        "read",     "write",  "edit",   "find",    "grep",   "mv",      "rm",
        "bash",     "bg",     "bglog",  "bgkill",  "timer",  "wait",    "web",    "fetch",
        "look",     "digest", "skill",  "sub",     "submsg", "subfree", "report",
        "mcp"};
    for (size_t i = 0; i < G_N_ELEMENTS(cmds); i++) {
        if (!strcmp(name, cmds[i])) {
            return true;
        }
    }
    if (turn_cmds && g_hash_table_contains(turn_cmds, name)) {
        return true;
    }
    return false;
}
static bool command_never_takes_body(const char *cname) {
    static const char *const arg_only_cmds[] = {"read",  "find",   "mv",    "rm",
                                                "bglog", "bgkill", "timer", "wait",
                                                "web",   "look",   "skill", "subfree"};
    for (size_t i = 0; i < G_N_ELEMENTS(arg_only_cmds); i++) {
        if (!strcmp(cname, arg_only_cmds[i])) {
            return true;
        }
    }
    return false;
}
static bool extract_action_cmd(const Event *e, char *cmd_name, size_t cmd_len) {
    if (!e || !e->body || (strcmp(e->kind, "out") && strcmp(e->kind, "err"))) {
        return false;
    }
    size_t n = strcspn(e->body, " :\t\r\n");
    if (!n || n >= cmd_len || !is_valid_cmd_slug(e->body, n)) {
        return false;
    }
    memcpy(cmd_name, e->body, n);
    cmd_name[n] = '\0';
    if (is_meta_cmd_name(cmd_name)) {
        return false;
    }
    return true;
}
// Pair executed actions (built-in, MCP, and custom Lua/INI pack commands) with their literal
// command lines AND block bodies (&write, &edit, &bash, &sub, &mcp, custom commands, etc.).
GPtrArray *session_activity(Session *s, int turn) {
    g_mutex_lock(&s->lock);
    GPtrArray *details = g_ptr_array_new_with_free_func(free_event);
    sqlite3_stmt *q = prepare(s, "SELECT raw FROM turns WHERE sid=? AND id=?");
    if (!q) {
        g_mutex_unlock(&s->lock);
        return details;
    }
    sqlite3_bind_int(q, 1, s->id);
    sqlite3_bind_int(q, 2, turn);
    if (sqlite3_step(q) == SQLITE_ROW) {
        g_autoptr(GPtrArray) saved =
            collect(s,
                    "SELECT id,turn,kind,body FROM events WHERE turn=? "
                    "AND kind IN ('out','err','aborted','diff') AND NOT(kind='out' AND body LIKE "
                    "'ask: %') ORDER BY id LIMIT ?",
                    turn, -1);
        g_autoptr(GHashTable) turn_cmds =
            g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
        for (guint i = 0; i < saved->len; i++) {
            char cn[32];
            if (extract_action_cmd(saved->pdata[i], cn, sizeof cn)) {
                g_hash_table_add(turn_cmds, g_strdup(cn));
            }
        }
        const char *raw = (const char *)sqlite3_column_text(q, 0);
        g_auto(GStrv) lines = g_strsplit(raw ? raw : "", "\n", -1);
        char **line = lines;
        for (guint i = 0; i < saved->len; i++) {
            Event *e = saved->pdata[i];
            char cname[32];
            if (extract_action_cmd(e, cname, sizeof cname)) {
                g_autofree char *prefix = g_strconcat("&", cname, NULL);
                size_t plen = strlen(prefix);
                char **probe = line;
                while (*probe) {
                    char *p = *probe++;
                    if (p == lines[0] && g_str_has_prefix(p, "\xef\xbb\xbf")) {
                        p += 3;
                    }
                    if (g_str_has_prefix(p, prefix) &&
                        (p[plen] == '\0' || p[plen] == ' ' || p[plen] == '\t' || p[plen] == '\r')) {
                        GString *full = g_string_new(g_strchomp(p));
                        if (!command_never_takes_body(cname)) {
                            while (*probe && !is_known_header_line_for(*probe, cname, turn_cmds)) {
                                char *bl = g_strchomp(*probe++);
                                if (full->len < 64 * 1024) {
                                    g_string_append_c(full, '\n');
                                    g_string_append(full, bl);
                                }
                            }
                            while (full->len > 0 && full->str[full->len - 1] == '\n') {
                                g_string_truncate(full, full->len - 1);
                            }
                        }
                        line = probe;
                        Event *cmd = g_new0(Event, 1);
                        cmd->turn = turn;
                        cmd->kind = g_strdup("command");
                        cmd->body = g_string_free(full, false);
                        g_ptr_array_add(details, cmd);
                        break;
                    }
                }
            }
            g_ptr_array_add(details, e);
        }
        g_ptr_array_set_free_func(saved, NULL);
    }
    sqlite3_finalize(q);
    g_mutex_unlock(&s->lock);
    return details;
}
GPtrArray *session_turn_events(Session *s) {
    g_mutex_lock(&s->lock);
    GPtrArray *out =
        collect(s, "SELECT id,turn,kind,body FROM events WHERE turn=? ORDER BY id LIMIT ?",
                s->last_turn, -1);
    g_mutex_unlock(&s->lock);
    return out;
}
char *session_latest(Session *s, const char *kind) {
    g_mutex_lock(&s->lock);
    sqlite3_stmt *q = prepare(s, "SELECT body FROM events e JOIN turns t ON t.id=e.turn WHERE "
                                 "sid=? AND kind=? ORDER BY e.id DESC LIMIT 1");
    char *result = NULL;
    if (q) {
        sqlite3_bind_int(q, 1, s->id);
        sqlite3_bind_text(q, 2, kind, -1, SQLITE_STATIC);
        if (sqlite3_step(q) == SQLITE_ROW) {
            result = g_strdup((const char *)sqlite3_column_text(q, 0));
        }
        sqlite3_finalize(q);
    }
    g_mutex_unlock(&s->lock);
    return result ? result : g_strdup("");
}
char *session_first_user_prompt(Session *s) {
    if (!s) {
        return NULL;
    }
    g_mutex_lock(&s->lock);
    sqlite3_stmt *q = prepare(s, "SELECT e.body FROM events e JOIN turns t ON t.id=e.turn WHERE "
                                 "t.sid=? AND e.kind='user' ORDER BY t.id ASC, e.id ASC LIMIT 1");
    char *result = NULL;
    if (q) {
        sqlite3_bind_int(q, 1, s->id);
        if (sqlite3_step(q) == SQLITE_ROW) {
            const char *txt = (const char *)sqlite3_column_text(q, 0);
            if (txt && *txt) {
                result = g_strdup(txt);
            }
        }
        sqlite3_finalize(q);
    }
    g_mutex_unlock(&s->lock);
    return result;
}
static void free_info(gpointer data) {
    SessionInfo *info = data;
    g_free(info->title);
    g_free(info);
}
#define CHAT_TITLE                                                                                 \
    "coalesce((SELECT m.title FROM session_meta m WHERE m.sid=s.id),"                              \
    "(SELECT substr(e.body,1,100) FROM turns t2 JOIN events e ON e.turn=t2.id "                    \
    "WHERE t2.sid=s.id AND e.kind IN ('user','say') ORDER BY t2.id,e.id LIMIT 1))"
char *session_title(Session *s) {
    g_mutex_lock(&s->lock);
    sqlite3_stmt *q = prepare(s, "SELECT " CHAT_TITLE " FROM sessions s WHERE s.id=?");
    char *title = NULL;
    if (q) {
        sqlite3_bind_int(q, 1, s->id);
        if (sqlite3_step(q) == SQLITE_ROW) {
            title = g_strdup((const char *)sqlite3_column_text(q, 0));
        }
        sqlite3_finalize(q);
    }
    g_mutex_unlock(&s->lock);
    if (title) {
        title[strcspn(title, "\r\n")] = 0;
    }
    return title ? title : g_strdup("New conversation");
}
GPtrArray *session_list(Session *s) {
    if (!s || !s->db) {
        return g_ptr_array_new_with_free_func(free_info);
    }
    g_mutex_lock(&s->lock);
    GPtrArray *out = g_ptr_array_new_with_free_func(free_info);
    sqlite3_stmt *q =
        prepare(s, "SELECT s.id,count(t.id)," CHAT_TITLE " FROM sessions s LEFT JOIN turns t ON "
                   "s.id=t.sid GROUP BY s.id ORDER BY s.id DESC");
    while (q && sqlite3_step(q) == SQLITE_ROW) {
        SessionInfo *info = g_new0(SessionInfo, 1);
        info->id = sqlite3_column_int(q, 0);
        info->turns = sqlite3_column_int(q, 1);
        info->title = g_strdup((const char *)sqlite3_column_text(q, 2));
        g_ptr_array_add(out, info);
    }
    sqlite3_finalize(q);
    g_mutex_unlock(&s->lock);
    return out;
}

void subagent_run_record_free(gpointer data) {
    SubAgentRunRecord *r = data;
    if (!r) {
        return;
    }
    g_free(r->name);
    g_free(r->role);
    g_free(r->model);
    g_free(r->owns);
    g_free(r->state);
    g_free(r->verdict);
    g_free(r->report_status);
    g_free(r->report_path);
    g_free(r->brief);
    g_free(r);
}

int session_subagent_run_create(Session *s, const char *name, int review_round, const char *role,
                                const char *model, const char *owns, const char *brief,
                                gint64 started_us) {
    if (!s || !name || !*name) {
        return 0;
    }
    g_mutex_lock(&s->lock);
    sqlite3_stmt *q =
        prepare(s, "INSERT INTO subagent_runs(sid,name,review_round,role,model,owns,state,brief,"
                   "started_us) VALUES(?,?,?,?,?,?,'working',?,?)");
    int run_id = 0;
    if (q) {
        sqlite3_bind_int(q, 1, s->id);
        sqlite3_bind_text(q, 2, name, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(q, 3, review_round);
        sqlite3_bind_text(q, 4, (role && *role) ? role : "work", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(q, 5, model ? model : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(q, 6, owns ? owns : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(q, 7, brief ? brief : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(q, 8, started_us);
        if (sqlite3_step(q) == SQLITE_DONE) {
            run_id = (int)sqlite3_last_insert_rowid(s->db);
        } else {
            fail(s, sqlite3_errmsg(s->db));
        }
        sqlite3_finalize(q);
    }
    g_mutex_unlock(&s->lock);
    return run_id;
}

bool session_subagent_run_update(Session *s, int run_id, const char *state, int turns,
                                 int total_tokens, const char *verdict, const char *report_status,
                                 const char *report_path, gint64 finished_us) {
    if (!s || run_id <= 0) {
        return false;
    }
    g_mutex_lock(&s->lock);
    sqlite3_stmt *q =
        prepare(s, "UPDATE subagent_runs SET "
                   "state=coalesce(nullif(?,''),state),"
                   "turns=?,"
                   "total_tokens=?,"
                   "verdict=coalesce(nullif(?,''),verdict),"
                   "report_status=coalesce(nullif(?,''),report_status),"
                   "report_path=coalesce(nullif(?,''),report_path),"
                   "finished_us=CASE WHEN ?>0 THEN ? ELSE finished_us END "
                   "WHERE id=?");
    bool ok = false;
    if (q) {
        sqlite3_bind_text(q, 1, state ? state : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(q, 2, turns);
        sqlite3_bind_int(q, 3, total_tokens);
        sqlite3_bind_text(q, 4, verdict ? verdict : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(q, 5, report_status ? report_status : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(q, 6, report_path ? report_path : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(q, 7, finished_us);
        sqlite3_bind_int64(q, 8, finished_us);
        sqlite3_bind_int(q, 9, run_id);
        ok = done(s, q);
    }
    g_mutex_unlock(&s->lock);
    return ok;
}

bool session_subagent_event_add(Session *s, int run_id, int step, const char *kind,
                                const char *body, gint64 elapsed_us) {
    if (!s || run_id <= 0 || !kind || !*kind) {
        return false;
    }
    g_mutex_lock(&s->lock);
    sqlite3_stmt *q =
        prepare(s, "INSERT INTO subagent_events(run_id,step,kind,body,elapsed_us) "
                   "VALUES(?,?,?,?,?)");
    bool ok = false;
    if (q) {
        sqlite3_bind_int(q, 1, run_id);
        sqlite3_bind_int(q, 2, step);
        sqlite3_bind_text(q, 3, kind, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(q, 4, body ? body : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(q, 5, elapsed_us);
        ok = done(s, q);
    }
    g_mutex_unlock(&s->lock);
    return ok;
}

GPtrArray *session_subagent_runs_list(Session *s) {
    GPtrArray *out = g_ptr_array_new_with_free_func(subagent_run_record_free);
    if (!s) {
        return out;
    }
    g_mutex_lock(&s->lock);
    sqlite3_stmt *q =
        prepare(s, "SELECT id,sid,name,review_round,role,model,owns,state,turns,total_tokens,"
                   "verdict,report_status,report_path,brief,started_us,finished_us "
                   "FROM subagent_runs WHERE sid=? ORDER BY id ASC");
    if (q) {
        sqlite3_bind_int(q, 1, s->id);
        while (sqlite3_step(q) == SQLITE_ROW) {
            SubAgentRunRecord *r = g_new0(SubAgentRunRecord, 1);
            r->id = sqlite3_column_int(q, 0);
            r->sid = sqlite3_column_int(q, 1);
            r->name = g_strdup((const char *)sqlite3_column_text(q, 2));
            r->review_round = sqlite3_column_int(q, 3);
            r->role = g_strdup((const char *)sqlite3_column_text(q, 4));
            r->model = g_strdup((const char *)sqlite3_column_text(q, 5));
            r->owns = g_strdup((const char *)sqlite3_column_text(q, 6));
            r->state = g_strdup((const char *)sqlite3_column_text(q, 7));
            r->turns = sqlite3_column_int(q, 8);
            r->total_tokens = sqlite3_column_int(q, 9);
            r->verdict = g_strdup((const char *)sqlite3_column_text(q, 10));
            r->report_status = g_strdup((const char *)sqlite3_column_text(q, 11));
            r->report_path = g_strdup((const char *)sqlite3_column_text(q, 12));
            r->brief = g_strdup((const char *)sqlite3_column_text(q, 13));
            r->started_us = sqlite3_column_int64(q, 14);
            r->finished_us = sqlite3_column_int64(q, 15);
            g_ptr_array_add(out, r);
        }
        sqlite3_finalize(q);
    }
    g_mutex_unlock(&s->lock);
    return out;
}

GPtrArray *session_subagent_events(Session *s, const char *name, int review_round,
                                   int *run_id_out) {
    if (run_id_out) {
        *run_id_out = 0;
    }
    GPtrArray *out = g_ptr_array_new_with_free_func(free_event);
    if (!s || !name || !*name) {
        return out;
    }
    g_mutex_lock(&s->lock);
    sqlite3_stmt *rq = NULL;
    if (review_round > 0) {
        rq = prepare(s, "SELECT id FROM subagent_runs WHERE sid=? AND name=? AND review_round=? "
                        "ORDER BY id DESC LIMIT 1");
    } else {
        rq = prepare(s, "SELECT id FROM subagent_runs WHERE sid=? AND name=? "
                        "ORDER BY id DESC LIMIT 1");
    }
    int run_id = 0;
    if (rq) {
        sqlite3_bind_int(rq, 1, s->id);
        sqlite3_bind_text(rq, 2, name, -1, SQLITE_TRANSIENT);
        if (review_round > 0) {
            sqlite3_bind_int(rq, 3, review_round);
        }
        if (sqlite3_step(rq) == SQLITE_ROW) {
            run_id = sqlite3_column_int(rq, 0);
        }
        sqlite3_finalize(rq);
    }
    if (run_id <= 0) {
        g_mutex_unlock(&s->lock);
        return out;
    }
    if (run_id_out) {
        *run_id_out = run_id;
    }
    sqlite3_stmt *eq =
        prepare(s, "SELECT id,step,kind,body,elapsed_us FROM subagent_events WHERE run_id=? "
                   "ORDER BY id ASC");
    if (eq) {
        sqlite3_bind_int(eq, 1, run_id);
        while (sqlite3_step(eq) == SQLITE_ROW) {
            Event *e = g_new0(Event, 1);
            e->id = sqlite3_column_int(eq, 0);
            e->turn = sqlite3_column_int(eq, 1);
            e->kind = g_strdup((const char *)sqlite3_column_text(eq, 2));
            e->body = g_strdup((const char *)sqlite3_column_text(eq, 3));
            e->elapsed_us = sqlite3_column_int64(eq, 4);
            g_ptr_array_add(out, e);
        }
        sqlite3_finalize(eq);
    }
    g_mutex_unlock(&s->lock);
    return out;
}

bool session_save_stats(Session *s, const SessionStats *st) {
    if (!s || !s->db || s->id <= 0 || !st) {
        return false;
    }
    g_mutex_lock(&s->lock);
    sqlite3_stmt *q = prepare(
        s, "INSERT INTO session_stats("
           "sid,epoch,compactions,steps,"
           "last_prompt_tokens,last_cached_tokens,last_completion_tokens,last_reasoning_tokens,"
           "total_prompt_tokens,total_completion_tokens,total_cached_tokens,total_reasoning_tokens"
           ") VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12) "
           "ON CONFLICT(sid) DO UPDATE SET "
           "epoch=excluded.epoch,"
           "compactions=excluded.compactions,"
           "steps=excluded.steps,"
           "last_prompt_tokens=excluded.last_prompt_tokens,"
           "last_cached_tokens=excluded.last_cached_tokens,"
           "last_completion_tokens=excluded.last_completion_tokens,"
           "last_reasoning_tokens=excluded.last_reasoning_tokens,"
           "total_prompt_tokens=excluded.total_prompt_tokens,"
           "total_completion_tokens=excluded.total_completion_tokens,"
           "total_cached_tokens=excluded.total_cached_tokens,"
           "total_reasoning_tokens=excluded.total_reasoning_tokens");
    if (!q) {
        g_mutex_unlock(&s->lock);
        return false;
    }
    sqlite3_bind_int(q, 1, s->id);
    sqlite3_bind_int(q, 2, st->epoch > 0 ? st->epoch : 1);
    sqlite3_bind_int(q, 3, st->compactions);
    sqlite3_bind_int(q, 4, st->steps);
    sqlite3_bind_int(q, 5, st->last_prompt_tokens);
    sqlite3_bind_int(q, 6, st->last_cached_tokens);
    sqlite3_bind_int(q, 7, st->last_completion_tokens);
    sqlite3_bind_int(q, 8, st->last_reasoning_tokens);
    sqlite3_bind_int64(q, 9, st->total_prompt_tokens);
    sqlite3_bind_int64(q, 10, st->total_completion_tokens);
    sqlite3_bind_int64(q, 11, st->total_cached_tokens);
    sqlite3_bind_int64(q, 12, st->total_reasoning_tokens);
    bool ok = done(s, q);
    g_mutex_unlock(&s->lock);
    return ok;
}

bool session_load_stats(Session *s, SessionStats *out) {
    if (!s || !s->db || s->id <= 0 || !out) {
        return false;
    }
    g_mutex_lock(&s->lock);
    sqlite3_stmt *q = prepare(
        s, "SELECT epoch,compactions,steps,"
           "last_prompt_tokens,last_cached_tokens,last_completion_tokens,last_reasoning_tokens,"
           "total_prompt_tokens,total_completion_tokens,total_cached_tokens,total_reasoning_tokens "
           "FROM session_stats WHERE sid=?1");
    if (!q) {
        g_mutex_unlock(&s->lock);
        return false;
    }
    sqlite3_bind_int(q, 1, s->id);
    bool found = false;
    if (sqlite3_step(q) == SQLITE_ROW) {
        out->epoch = sqlite3_column_int(q, 0);
        if (out->epoch < 1) {
            out->epoch = 1;
        }
        out->compactions = sqlite3_column_int(q, 1);
        out->steps = sqlite3_column_int(q, 2);
        out->last_prompt_tokens = sqlite3_column_int(q, 3);
        out->last_cached_tokens = sqlite3_column_int(q, 4);
        out->last_completion_tokens = sqlite3_column_int(q, 5);
        out->last_reasoning_tokens = sqlite3_column_int(q, 6);
        out->total_prompt_tokens = sqlite3_column_int64(q, 7);
        out->total_completion_tokens = sqlite3_column_int64(q, 8);
        out->total_cached_tokens = sqlite3_column_int64(q, 9);
        out->total_reasoning_tokens = sqlite3_column_int64(q, 10);
        found = true;
    }
    sqlite3_finalize(q);
    g_mutex_unlock(&s->lock);
    return found;
}
