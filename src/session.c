#include "arena.h"
#include "tools.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool fail(Session *s, const char *message) {
    g_strlcpy(s->error, message, sizeof s->error);
    return false;
}
static bool sql(Session *s, const char *q) {
    return sqlite3_exec(s->db, q, NULL, NULL, NULL) == SQLITE_OK || fail(s, sqlite3_errmsg(s->db));
}
static sqlite3_stmt *prepare(Session *s, const char *q) {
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
    if (!sql(s, "BEGIN IMMEDIATE")) {
        return false;
    }
    if (!insert_session(s) || !sql(s, "UPDATE workspace SET active=last_insert_rowid(); COMMIT")) {
        sql(s, "ROLLBACK");
        return false;
    }
    s->id = (int)sqlite3_last_insert_rowid(s->db);
    s->last_turn = 0;
    return true;
}
bool session_resume(Session *s, int id) {
    sqlite3_stmt *q = prepare(
        s, "UPDATE workspace SET active=?1 WHERE EXISTS(SELECT 1 FROM sessions WHERE id=?1)");
    if (!q) {
        return false;
    }
    sqlite3_bind_int(q, 1, id);
    if (!done(s, q)) {
        return false;
    }
    if (!sqlite3_changes(s->db)) {
        return fail(s, "Session not found");
    }
    s->id = id;
    s->last_turn = 0;
    return true;
}
bool session_open(Session *s, const char *root, const char *database) {
    *s = (Session){.root = -1};
    s->path = realpath(root, NULL);
    if (!s->path || (s->root = open(s->path, O_RDONLY | O_DIRECTORY | O_CLOEXEC)) < 0) {
        return fail(s, g_strerror(errno));
    }
    g_autofree char *file = NULL;
    if (!database) {
        g_autofree char *dir = g_build_filename(g_get_user_state_dir(), "colosseum", NULL);
        if (g_mkdir_with_parents(dir, 0700) < 0) {
            return fail(s, g_strerror(errno));
        }
        g_autofree char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, s->path, -1);
        file = g_strdup_printf("%s/%s.sqlite3", dir, hash);
        database = file;
    }
    if (sqlite3_open(database, &s->db) != SQLITE_OK) {
        return fail(s, sqlite3_errmsg(s->db));
    }
    sqlite3_busy_timeout(s->db, 2500);
    if (!sql(
            s,
            "PRAGMA foreign_keys=ON; BEGIN IMMEDIATE;"
            "CREATE TABLE IF NOT EXISTS sessions(id INTEGER PRIMARY KEY);"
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
            "CREATE INDEX IF NOT EXISTS turns_session ON turns(sid,id);"
            "CREATE INDEX IF NOT EXISTS events_turn ON events(turn,id);"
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
void session_close(Session *s) {
    if (s->db) {
        sqlite3_close(s->db);
    }
    if (s->root >= 0) {
        close(s->root);
    }
    free(s->path);
}
static int start_turn(Session *s, const char *role, const char *raw, size_t len,
                      const char *finish) {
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
        return true;
    }
    sql(s, "ROLLBACK");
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
    if (!sql(s, "BEGIN IMMEDIATE")) {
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
    ok = ok &&
         execute_id(s, "DELETE FROM events WHERE turn IN (SELECT id FROM turns WHERE sid=?)", id) &&
         execute_id(s, "DELETE FROM turns WHERE sid=?", id) &&
         execute_id(s, "DELETE FROM sessions WHERE id=?", id);
    if (!finish_turn(s, ok)) {
        return false;
    }
    if (next != s->id) {
        s->last_turn = 0;
    }
    s->id = next;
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
bool session_note(Session *s, const char *text) {
    size_t len = strlen(text);
    if (len > MESSAGE_LIMIT || !g_utf8_validate(text, len, NULL)) {
        return fail(s, "Expected UTF-8 text, up to 256 KiB");
    }
    if (!sql(s, "BEGIN IMMEDIATE")) {
        return false;
    }
    int turn = start_turn(s, "user", text, len, "complete");
    return finish_turn(s, turn && event(s, turn, "user", text) &&
                              record_time(s, turn, g_get_real_time(), 0));
}
bool session_compact_note(Session *s, const char *summary) {
    if (!summary || !*summary) {
        return false;
    }
    if (!sql(s, "BEGIN IMMEDIATE")) {
        return false;
    }
    int turn = start_turn(s, "system", summary, strlen(summary), "complete");
    bool ok = finish_turn(s, turn && event(s, turn, "compact", summary) &&
                                 record_time(s, turn, g_get_real_time(), 0));
    if (ok) {
        s->last_turn = turn;
    }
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
    if (!*answer || strlen(answer) > MESSAGE_LIMIT || !g_utf8_validate(answer, -1, NULL)) {
        return fail(s, "Expected a nonempty UTF-8 answer, up to 256 KiB");
    }
    return sql(s, "BEGIN IMMEDIATE") && finish_turn(s, answer_question(s, question, answer));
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
    gint64 started = g_get_real_time(), clock = g_get_monotonic_time();
    gint64 status_start = clock;
    int status_id = 0;
    *accepted = false;
    if (!sql(s, "BEGIN IMMEDIATE")) {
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
            ok = event(s, turn, block->name, block->body->str);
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
                               const char *reasoning, GPtrArray *tool_events, bool *accepted) {
    gint64 started = g_get_real_time(), clock = g_get_monotonic_time();
    gint64 status_start = clock;
    int status_id = 0;
    if (accepted) {
        *accepted = false;
    }
    if (!sql(s, "BEGIN IMMEDIATE")) {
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
                if (status_id) {
                    gint64 now = g_get_monotonic_time();
                    ok = record_status_time(s, status_id, status_start, now);
                    status_start = now;
                }
                ok = ok && event(s, turn, "status", block->argument);
                status_id = (int)sqlite3_last_insert_rowid(s->db);
            } else if (g_str_equal(block->name, "thoughts") || g_str_equal(block->name, "plan") ||
                       g_str_equal(block->name, "todo") || g_str_equal(block->name, "say") ||
                       g_str_equal(block->name, "handover")) {
                ok = event(s, turn, block->name, block->body->str);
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
    gint64 end = g_get_monotonic_time();
    if (ok && status_id) {
        ok = record_status_time(s, status_id, status_start, end);
    }
    ok = finish_turn(s, ok && record_time(s, turn, started, MAX(1, end - clock)));
    if (accepted) {
        *accepted = ok && (!b || !b->issue) && !failed;
    }
    if (ok) {
        s->last_turn = turn;
    }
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
    return collect(s,
                   "SELECT * FROM (SELECT e.id,e.turn,e.kind,e.body FROM events e JOIN turns t ON "
                   "t.id=e.turn WHERE sid=? ORDER BY e.id DESC LIMIT ?) ORDER BY id",
                   s->id, limit);
}
GPtrArray *session_chat_ex(Session *s, int turn_limit, bool include_thoughts) {
    const char *q =
        include_thoughts
            ? "SELECT e.id,e.turn,kind,CASE WHEN kind IN "
              "('say','user','partial','status','ask','compact','thoughts','reasoning') THEN body "
              "ELSE substr(body,1,8) END,coalesce(st.elapsed,tm.elapsed),tm.cycle,a.answer FROM "
              "events e LEFT JOIN timing tm ON tm.turn=e.turn LEFT JOIN status_time st ON "
              "st.status=e.id LEFT JOIN ask_answers a ON a.question=e.id WHERE e.turn IN (SELECT "
              "id FROM turns WHERE sid=? ORDER BY id DESC LIMIT ?) AND kind NOT IN ('plan','todo') "
              "AND NOT(kind='out' AND body LIKE 'ask: %') ORDER BY e.turn,e.id"
            : "SELECT e.id,e.turn,kind,CASE WHEN kind IN "
              "('say','user','partial','status','ask','compact') THEN body "
              "ELSE substr(body,1,8) END,coalesce(st.elapsed,tm.elapsed),tm.cycle,a.answer FROM "
              "events e LEFT JOIN timing tm ON tm.turn=e.turn LEFT JOIN status_time st ON "
              "st.status=e.id LEFT JOIN ask_answers a ON a.question=e.id WHERE e.turn IN (SELECT "
              "id FROM turns WHERE sid=? ORDER BY id DESC LIMIT ?) AND kind NOT IN "
              "('thoughts','reasoning','plan','todo') "
              "AND NOT(kind='out' AND body LIKE 'ask: %') ORDER BY e.turn,e.id";
    return collect(s, q, s->id, turn_limit);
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
static bool is_action_event(const Event *e, char *cmd_name, size_t cmd_len) {
    if (strcmp(e->kind, "out") && strcmp(e->kind, "err")) {
        return false;
    }
    const char *sp = strchr(e->body, ' ');
    if (!sp || sp == e->body) {
        return false;
    }
    size_t n = (size_t)(sp - e->body);
    if (n >= cmd_len) {
        return false;
    }
    memcpy(cmd_name, e->body, n);
    cmd_name[n] = '\0';
    static const char *const actions[] = {"read",  "write", "edit", "patch", "find",  "grep",
                                          "mv",    "rm",    "bash", "bg",    "bglog", "bgkill",
                                          "look",  "fetch", "skill"};
    for (size_t i = 0; i < G_N_ELEMENTS(actions); i++) {
        if (!strcmp(cmd_name, actions[i])) {
            return true;
        }
    }
    return false;
}
// Pair executed actions with their literal command lines, including ranges and quoting.
// Existing journals contain both halves; inspecting a turn never runs it again.
GPtrArray *session_activity(Session *s, int turn) {
    GPtrArray *details = g_ptr_array_new_with_free_func(free_event);
    sqlite3_stmt *q = prepare(s, "SELECT raw FROM turns WHERE sid=? AND id=?");
    if (!q) {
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
        const char *raw = (const char *)sqlite3_column_text(q, 0);
        g_auto(GStrv) lines = g_strsplit(raw ? raw : "", "\n", -1);
        char **line = lines;
        for (guint i = 0; i < saved->len; i++) {
            Event *e = saved->pdata[i];
            char cname[32];
            if (is_action_event(e, cname, sizeof cname)) {
                g_autofree char *prefix = g_strconcat("&", cname, NULL);
                size_t plen = strlen(prefix);
                while (*line) {
                    char *p = *line++;
                    if (p == lines[0] && g_str_has_prefix(p, "\xef\xbb\xbf")) {
                        p += 3;
                    }
                    if (g_str_has_prefix(p, prefix) &&
                        (p[plen] == '\0' || p[plen] == ' ' || p[plen] == '\t' || p[plen] == '\r')) {
                        Event *cmd = g_new0(Event, 1);
                        cmd->turn = turn;
                        cmd->kind = g_strdup("command");
                        cmd->body = g_strdup(g_strchomp(p));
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
    return details;
}
GPtrArray *session_turn_events(Session *s) {
    return collect(s, "SELECT id,turn,kind,body FROM events WHERE turn=? ORDER BY id LIMIT ?",
                   s->last_turn, -1);
}
char *session_latest(Session *s, const char *kind) {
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
    return result ? result : g_strdup("");
}
static void free_info(gpointer data) {
    SessionInfo *info = data;
    g_free(info->title);
    g_free(info);
}
#define CHAT_TITLE                                                                                 \
    "(SELECT substr(e.body,1,100) FROM turns t2 JOIN events e ON e.turn=t2.id "                    \
    "WHERE t2.sid=s.id AND e.kind IN ('user','say') ORDER BY t2.id,e.id LIMIT 1)"
char *session_title(Session *s) {
    sqlite3_stmt *q = prepare(s, "SELECT " CHAT_TITLE " FROM sessions s WHERE s.id=?");
    char *title = NULL;
    if (q) {
        sqlite3_bind_int(q, 1, s->id);
        if (sqlite3_step(q) == SQLITE_ROW) {
            title = g_strdup((const char *)sqlite3_column_text(q, 0));
        }
        sqlite3_finalize(q);
    }
    if (title) {
        title[strcspn(title, "\r\n")] = 0;
    }
    return title ? title : g_strdup("New conversation");
}
GPtrArray *session_list(Session *s) {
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
    return out;
}
