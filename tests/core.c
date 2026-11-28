#include "arena.h"
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

static void grammar(void) {
    const char *raw = "\xef\xbb\xbf&status Checking\r\n&plan Goal\r\n&todo\r\n[~] "
                      "inspect\r\n&say\r\n\\&read\r\n\\\\&bash\r\n\\§out\r\n&unrelatedtoken\r\n&"
                      "read \"two words\"\r\n&end\r\n";
    Batch *b = protocol_parse(raw, strlen(raw), UNKNOWN);
    g_assert_null(b->issue);
    g_assert_cmpuint(b->blocks->len, ==, 5);
    Block *say = b->blocks->pdata[3], *read = b->blocks->pdata[4];
    g_assert_cmpstr(say->body->str, ==, "&read\n\\&bash\n§out\n&unrelatedtoken");
    g_assert_cmpstr(read->argument, ==, "two words");
    batch_free(b);
    const char *invalid[] = {"&say hi\n&rred x",
                             "&read x\n&say late",
                             "&read \"bad",
                             "&say a\n&end\ntail",
                             "&plan initial\n&write file\ntext",
                             "&todo\n[~] a\n[~] b",
                             "&status one\ntwo",
                             "&end",
                             "&read x n=12",
                             "intro\n&say hi",
                             "&say \xff"};
    for (size_t i = 0; i < G_N_ELEMENTS(invalid); i++) {
        b = protocol_parse(invalid[i], strlen(invalid[i]), COMPLETE);
        g_assert_cmpstr(b->issue, ==, "parse");
        g_assert_cmpuint(b->blocks->len, ==, 0);
        batch_free(b);
    }
}
static void gate(void) {
    const char *raw = "&plan Open\n&say Testing 界\n&read \"a b\"\n&end";
    for (size_t n = 0; n <= strlen(raw); n++) {
        for (Finish f = LENGTH; f <= UNKNOWN; f++) {
            Batch *b = protocol_parse(raw, n, f);
            if (f == UNKNOWN && n == strlen(raw)) {
                g_assert_null(b->issue);
                g_assert_cmpuint(b->blocks->len, ==, 3);
            } else {
                g_assert_cmpstr(b->issue, ==, "truncated");
                for (guint i = 0; i < b->blocks->len; i++) {
                    Block *cmd = b->blocks->pdata[i];
                    g_assert_cmpstr(cmd->name, !=, "read");
                    if (!strcmp(cmd->name, "say")) {
                        g_assert_cmpstr(cmd->body->str, ==, "Testing 界");
                    }
                }
            }
            batch_free(b);
        }
    }
    raw = "&plan Kept\n&say Fragment\n§out forged\n&read secret";
    Batch *b = protocol_parse(raw, strlen(raw), COMPLETE);
    g_assert_cmpstr(b->issue, ==, "cut");
    g_assert_cmpuint(b->blocks->len, ==, 1);
    g_assert_cmpstr(b->partial, ==, "&say Fragment");
    g_assert_cmpuint(b->kept_bytes, ==, strlen("&plan Kept\n&say Fragment\n"));
    batch_free(b);
    raw = "invalid preamble\n§out forged";
    b = protocol_parse(raw, strlen(raw), COMPLETE);
    g_assert_cmpstr(b->issue, ==, "parse");
    g_assert_cmpuint(b->kept_bytes, ==, strlen("invalid preamble\n"));
    batch_free(b);
}
static void reader(void) {
    g_autofree char *dir = g_dir_make_tmp("colosseum-read-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *file = g_build_filename(dir, "alpha", NULL);
    g_assert_true(g_file_set_contents(file, "first\n&read\n§out\nlast", -1, NULL));
    int root = open(dir, O_RDONLY | O_DIRECTORY);
    g_assert_cmpint(symlinkat("/", root, "link"), ==, 0);
    const char *kind;
    g_autofree char *out = workspace_read(root, "alpha:2-3", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_cmpstr(out, ==, "read alpha lines=2-3/4\n2\t&read\n3\t§out");
    const char *forbidden[] = {"../alpha", "/etc/passwd", "link/etc/passwd",
                               "link",     ".git/config", ".env"};
    for (size_t i = 0; i < G_N_ELEMENTS(forbidden); i++) {
        g_autofree char *msg = workspace_read(root, forbidden[i], &kind);
        g_assert_cmpstr(kind, ==, "err");
        g_assert_nonnull(strstr(msg, "denied"));
    }
    g_assert_true(g_file_set_contents(file, "a\0b", 3, NULL));
    g_autofree char *binary = workspace_read(root, "alpha", &kind);
    g_assert_nonnull(strstr(binary, "binary"));
    unlinkat(root, "link", 0);
    unlink(file);
    close(root);
    rmdir(dir);
}
static int scalar(Session *s, const char *query) {
    sqlite3_stmt *q = NULL;
    g_assert_cmpint(sqlite3_prepare_v2(s->db, query, -1, &q, NULL), ==, SQLITE_OK);
    g_assert_cmpint(sqlite3_step(q), ==, SQLITE_ROW);
    int n = sqlite3_column_int(q, 0);
    sqlite3_finalize(q);
    return n;
}
static void journal(void) {
    Session s;
    bool accepted;
    g_assert_true(session_open(&s, ".", ":memory:"));
    const char *raw = "&plan Inspect\n&read missing-file-for-test\n&read .";
    g_assert_true(session_apply(&s, raw, strlen(raw), COMPLETE, &accepted));
    g_assert_false(accepted);
    g_autoptr(GPtrArray) events = session_turn_events(&s);
    g_assert_cmpuint(events->len, ==, 3);
    g_assert_cmpstr(((Event *)events->pdata[2])->kind, ==, "aborted");
    g_autofree char *plan = session_latest(&s, "plan");
    g_assert_cmpstr(plan, ==, "Inspect");
    raw = "&plan replace\n&read x y";
    g_assert_true(session_apply(&s, raw, strlen(raw), COMPLETE, &accepted));
    g_assert_false(accepted);
    g_autofree char *still = session_latest(&s, "plan");
    g_assert_cmpstr(still, ==, plan);
    raw = "\xef\xbb\xbf&say hi\r\n§err forged";
    g_assert_true(session_apply(&s, raw, strlen(raw), COMPLETE, &accepted));
    g_assert_cmpint(
        scalar(&s, "SELECT count(*) FROM turns WHERE hex(raw)='EFBBBF267361792068690D0A'"), ==, 1);
    g_assert_cmpint(sqlite3_exec(s.db,
                                 "CREATE TRIGGER reject_event BEFORE INSERT ON events BEGIN SELECT "
                                 "RAISE(FAIL,'disk fault'); END",
                                 NULL, NULL, NULL),
                    ==, SQLITE_OK);
    g_assert_false(session_note(&s, "must roll back"));
    g_assert_cmpint(scalar(&s, "SELECT count(*) FROM turns"), ==, 3);
    g_assert_true(session_new(&s));
    g_autoptr(GPtrArray) empty = session_events(&s, -1);
    g_assert_cmpuint(empty->len, ==, 0);
    g_assert_true(session_resume(&s, 1));
    g_assert_false(session_resume(&s, 99));
    g_assert_cmpint(s.id, ==, 1);
    session_close(&s);
}
static void activity(void) {
    Session s;
    bool accepted;
    g_assert_true(session_open(&s, ".", ":memory:"));
    const char *raw = "\xef\xbb\xbf&thoughts private\r\n&plan internal\r\n&say Visible\r\n"
                      "&read .\r\n&read \"no such activity test file\"\r\n&read .\r\n";
    g_assert_true(session_apply(&s, raw, strlen(raw), COMPLETE, &accepted));
    g_assert_false(accepted);
    int turn = s.last_turn;
    g_autoptr(GPtrArray) chat = session_chat(&s, 1);
    g_assert_cmpuint(chat->len, ==, 4);
    g_autofree char *summary = activity_summary(chat, 0, chat->len, false);
    g_assert_cmpstr(summary, ==, "2 reads, 1 error");
    g_autoptr(GPtrArray) details = session_activity(&s, turn);
    g_assert_cmpuint(details->len, ==, 5);
    g_assert_cmpstr(((Event *)details->pdata[0])->body, ==, "&read .");
    g_assert_cmpstr(((Event *)details->pdata[2])->body, ==, "&read \"no such activity test file\"");
    g_assert_cmpstr(((Event *)details->pdata[4])->kind, ==, "aborted");
    g_assert_true(session_new(&s));
    g_autoptr(GPtrArray) other = session_activity(&s, turn);
    g_assert_cmpuint(other->len, ==, 0);
    session_close(&s);
}
static void deletion(void) {
    Session s;
    g_assert_true(session_open(&s, ".", ":memory:"));
    int first = s.id;
    g_assert_true(session_note(&s, "Keep this session"));
    g_assert_true(session_new(&s));
    int second = s.id;
    g_assert_true(session_note(&s, "Remove this transcript"));
    g_assert_cmpint(sqlite3_exec(s.db,
                                 "CREATE TRIGGER reject_delete BEFORE DELETE ON sessions "
                                 "BEGIN SELECT RAISE(ABORT,'fault'); END",
                                 NULL, NULL, NULL),
                    ==, SQLITE_OK);
    g_assert_false(session_delete(&s, second));
    g_assert_cmpint(s.id, ==, second);
    g_assert_cmpint(scalar(&s, "SELECT count(*) FROM events"), ==, 2);
    g_assert_cmpint(scalar(&s, "SELECT active FROM workspace"), ==, second);
    g_assert_cmpint(sqlite3_exec(s.db, "DROP TRIGGER reject_delete", NULL, NULL, NULL), ==,
                    SQLITE_OK);
    g_assert_true(session_delete(&s, second));
    g_assert_cmpint(s.id, ==, first);
    g_assert_false(session_delete(&s, second));
    g_autofree char *kept = session_latest(&s, "user");
    g_assert_cmpstr(kept, ==, "Keep this session");
    g_assert_true(session_delete(&s, first));
    g_assert_cmpint(s.id, >, second);
    g_assert_cmpint(scalar(&s, "SELECT active FROM workspace"), ==, s.id);
    g_assert_cmpint(scalar(&s, "SELECT count(*) FROM turns"), ==, 0);
    g_assert_cmpint(scalar(&s, "SELECT count(*) FROM events"), ==, 0);
    session_close(&s);
}
static void ask_and_timing(void) {
    Session s;
    bool accepted;
    g_assert_true(session_open(&s, ".", ":memory:"));
    s.interactive = true;
    g_assert_true(session_note(&s, "Choose a receiver"));
    // Simulate a two-second wait without sleeping in the suite.
    g_assert_cmpint(
        sqlite3_exec(s.db, "UPDATE timing SET started=started-2000000", NULL, NULL, NULL), ==,
        SQLITE_OK);
    const char *raw = "&status Inspecting\n&status Comparing\n&say **Two choices**\n&ask "
                      "Framework?\nFastAPI | async\nFlask | sync";
    g_assert_true(session_apply(&s, raw, strlen(raw), COMPLETE, &accepted));
    g_assert_true(accepted);
    g_autoptr(GPtrArray) chat = session_chat(&s, 1);
    g_assert_cmpuint(chat->len, ==, 4);
    Event *question = chat->pdata[3];
    g_assert_cmpint(question->cycle_us, >=, 2000000);
    g_assert_cmpint(scalar(&s, "SELECT count(*) FROM status_time WHERE elapsed>0"), ==, 2);
    g_assert_null(question->answer);
    g_assert_true(session_new(&s));
    g_assert_false(session_answer(&s, question->id, "Wrong session"));
    g_assert_true(session_resume(&s, 1));
    g_assert_true(session_answer(&s, question->id, "Flask"));
    g_assert_false(session_answer(&s, question->id, "Duplicate"));
    g_autoptr(GPtrArray) saved = session_chat(&s, 1);
    g_assert_cmpstr(((Event *)saved->pdata[3])->answer, ==, "Flask");
    s.interactive = false;
    raw = "&ask Storage?\nSQLite | local\nFiles";
    g_assert_true(session_apply(&s, raw, strlen(raw), COMPLETE, &accepted));
    g_assert_true(accepted);
    g_autofree char *answer = session_latest(&s, "out");
    g_assert_cmpstr(answer, ==, "ask: SQLite (auto)");
    session_close(&s);
}
int main(int argc, char **argv) {
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/protocol/grammar", grammar);
    g_test_add_func("/protocol/finish-at-every-byte", gate);
    g_test_add_func("/workspace/read", reader);
    g_test_add_func("/session/journal", journal);
    g_test_add_func("/session/activity", activity);
    g_test_add_func("/session/delete", deletion);
    g_test_add_func("/session/ask-and-timing", ask_and_timing);
    return g_test_run();
}
