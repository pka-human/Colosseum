#include "agent.h"
#include "arena.h"
#include "browser.h"
#include "builder.h"
#include "config.h"
#include "gladius.h"
#include "llm.h"
#include "lua_pack.h"
#include "mcp.h"
#include "models_db.h"
#include "server.h"
#include "snapshot.h"
#include "themes.h"
#include "tools.h"
#include "updater.h"
#include "web_mods.h"
#include "workspace.h"
#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>

static GPtrArray *g_test_tmp_dirs = NULL;

static void test_rm_tree(const char *path) {
    if (!path || !*path) {
        return;
    }
    if (g_file_test(path, G_FILE_TEST_IS_SYMLINK)) {
        g_unlink(path);
        return;
    }
    if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
        GDir *d = g_dir_open(path, 0, NULL);
        if (d) {
            const char *name;
            while ((name = g_dir_read_name(d)) != NULL) {
                g_autofree char *child = g_build_filename(path, name, NULL);
                test_rm_tree(child);
            }
            g_dir_close(d);
        }
        if (g_rmdir(path) != 0) {
            g_chmod(path, 0700);
            g_rmdir(path);
        }
        return;
    }
    if (g_unlink(path) != 0) {
        g_chmod(path, 0600);
        g_unlink(path);
    }
}

static char *test_make_tmp(const char *tmpl, GError **err) {
    char *dir = g_dir_make_tmp(tmpl, err);
    if (dir) {
        if (!g_test_tmp_dirs) {
            g_test_tmp_dirs = g_ptr_array_new_with_free_func(g_free);
        }
        g_ptr_array_add(g_test_tmp_dirs, g_strdup(dir));
    }
    return dir;
}
#define g_dir_make_tmp(tmpl, err) test_make_tmp((tmpl), (err))
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET test_sock_t;
#define TEST_INVALID_SOCK INVALID_SOCKET
#define test_sock_close(s) closesocket(s)
#define test_sock_poll(p, n, t) WSAPoll((p), (n), (t))
#define TEST_POLLIN POLLRDNORM
#define test_sock_read(s, b, n) recv((s), (b), (int)(n), 0)
#define test_sock_write(s, b, n) send((s), (b), (int)(n), 0)
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
typedef int test_sock_t;
#define TEST_INVALID_SOCK (-1)
#define test_sock_close(s) close(s)
#define test_sock_poll(p, n, t) poll((p), (n), (t))
#define TEST_POLLIN POLLIN
#define test_sock_read(s, b, n) read((s), (b), (n))
#define test_sock_write(s, b, n) write((s), (b), (n))
#endif

static void test_sock_write_all(test_sock_t s, const char *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = test_sock_write(s, buf + sent, len - sent);
        if (n <= 0) {
            break;
        }
        sent += (size_t)n;
    }
}

static ssize_t test_sock_read_some(test_sock_t s, char *buf, size_t cap) {
    ssize_t n = test_sock_read(s, buf, cap);
    return n > 0 ? n : 0;
}

static void grammar(void) {
    const char *raw = "\xef\xbb\xbf&status Checking\r\n&todo\r\n[~] "
                      "inspect\r\n&say\r\n\\&read\r\n\\\\&bash\r\n\\§out\r\n&unrelatedtoken\r\n&"
                      "read \"two words\"\r\n&end\r\n";
    Batch *b = protocol_parse(raw, strlen(raw), UNKNOWN);
    g_assert_null(b->issue);
    g_assert_cmpuint(b->blocks->len, ==, 4);
    Block *say = b->blocks->pdata[2], *read = b->blocks->pdata[3];
    g_assert_cmpstr(say->body->str, ==, "&read\n\\&bash\n§out\n&unrelatedtoken");
    g_assert_cmpstr(read->argument, ==, "two words");
    batch_free(b);
    const char *invalid[] = {"&say hi\n&rred x",
                             "&read x\n&say late",
                             "&read \"bad",
                             "&say a\n&end\ntail",
                             "&todo\n[~] a\n[~] b",
                             "&status one\ntwo",
                             "&status one\n&status two",
                             "&todo\n[ ] one\n&todo\n[ ] two",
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
    const char *raw = "&memo Open\n&say Testing 界\n&read \"a b\"\n&end";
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
    raw = "&memo Kept\n&say Fragment\n§out forged\n&read secret";
    Batch *b = protocol_parse(raw, strlen(raw), COMPLETE);
    g_assert_cmpstr(b->issue, ==, "cut");
    g_assert_cmpuint(b->blocks->len, ==, 1);
    g_assert_cmpstr(b->partial, ==, "&say Fragment");
    g_assert_cmpuint(b->kept_bytes, ==, strlen("&memo Kept\n&say Fragment\n"));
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
    int root = workspace_open_root(dir);
    g_assert_cmpint(root, >=, 0);
#ifndef _WIN32
    g_assert_cmpint(symlinkat("/", root, "link"), ==, 0);
#endif
    const char *kind;
    g_autofree char *out = workspace_read(root, "alpha:2-3", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_cmpstr(out, ==, "read alpha lines=2-3/4\n2\t&read\n3\t§out");
    // Absolute paths and ../ paths are allowed (agent is not trapped in cwd).
    g_autofree char *abs_out = workspace_read(root, file, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(abs_out, "2\t&read"));

    // CRLF files are shown with clean line content (no stray carriage returns).
    g_autofree char *crlf = g_build_filename(dir, "crlf", NULL);
    g_assert_true(g_file_set_contents(crlf, "one\r\ntwo\r\n", -1, NULL));
    g_autofree char *crlf_out = workspace_read(root, "crlf", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_null(strchr(crlf_out, '\r'));
    g_assert_nonnull(strstr(crlf_out, "1\tone"));
    g_assert_nonnull(strstr(crlf_out, "2\ttwo"));
    unlink(crlf);

    g_autofree char *abs_w = g_build_filename(dir, "abs_written.txt", NULL);
    g_autofree char *w_res = workspace_write(root, abs_w, "written via abs path", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(w_res, "created"));
    unlink(abs_w);

    // Secrets (.env*) and internal .git remain protected.
    const char *forbidden[] = {".git/config", ".env", ".env.local"};
    for (size_t i = 0; i < G_N_ELEMENTS(forbidden); i++) {
        g_autofree char *msg = workspace_read(root, forbidden[i], &kind);
        g_assert_cmpstr(kind, ==, "err");
        g_assert_nonnull(strstr(msg, "denied"));
    }
    g_assert_true(g_file_set_contents(file, "a\0b", 3, NULL));
    g_autofree char *binary = workspace_read(root, "alpha", &kind);
    g_assert_nonnull(strstr(binary, "binary"));
#ifndef _WIN32
    unlinkat(root, "link", 0);
#endif
    unlink(file);
    workspace_close_root(root);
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
    const char *raw = "&memo Inspect\n&read missing-file-for-test\n&read .";
    g_assert_true(session_apply(&s, raw, strlen(raw), COMPLETE, &accepted));
    g_assert_false(accepted);
    g_autoptr(GPtrArray) events = session_turn_events(&s);
    g_assert_cmpuint(events->len, ==, 3);
    g_assert_cmpstr(((Event *)events->pdata[2])->kind, ==, "aborted");
    g_autofree char *memo = session_latest(&s, "memo");
    g_assert_cmpstr(memo, ==, "Inspect");
    raw = "&memo replace\n&read x y";
    g_assert_true(session_apply(&s, raw, strlen(raw), COMPLETE, &accepted));
    g_assert_false(accepted);
    g_autofree char *still = session_latest(&s, "memo");
    g_assert_cmpstr(still, ==, memo);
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
    g_assert_true(session_rename(&s, "Custom Session Name"));
    g_autofree char *renamed = session_title(&s);
    g_assert_cmpstr(renamed, ==, "Custom Session Name");
    g_autofree char *md = session_export_markdown(&s);
    g_assert_nonnull(strstr(md, "# Custom Session Name"));
    session_close(&s);
}
static void activity(void) {
    Session s;
    bool accepted;
    g_assert_true(session_open(&s, ".", ":memory:"));
    const char *raw = "\xef\xbb\xbf&memo private\r\n&say Visible\r\n"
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

    // Verify &write command body is preserved by session_activity() so UI can expand it!
    ProtocolProfile *def = profile_new_default();
    const char *wraw = "&status Creating demo\n&write demo.c\nint main(void) {\n    return 0;\n}\n&end\n";
    Batch *wb = protocol_parse_with_profile(wraw, strlen(wraw), COMPLETE, def);
    g_autoptr(GPtrArray) tevs = g_ptr_array_new_with_free_func(tool_event_free);
    ToolEvent *te = g_new0(ToolEvent, 1);
    te->kind = g_strdup("out");
    te->body = g_strdup("write demo.c: created, 3 lines");
    g_ptr_array_add(tevs, te);
    g_assert_true(session_commit_agent_turn(&s, wraw, wb, COMPLETE, NULL, tevs, 50000, &accepted));
    batch_free(wb);
    profile_free(def);
    g_autoptr(GPtrArray) wdet = session_activity(&s, s.last_turn);
    g_assert_cmpuint(wdet->len, ==, 2);
    g_assert_cmpstr(((Event *)wdet->pdata[0])->kind, ==, "command");
    g_assert_nonnull(strstr(((Event *)wdet->pdata[0])->body, "&write demo.c\nint main(void)"));
    session_close(&s);
}
static void mention_display_model_split(void) {
    Session s;
    g_assert_true(session_open(&s, ".", ":memory:"));
    const char *display = "review @src/main.c and @\"docs/a b.md\"";
    const char *model = "review src/main.c and \"docs/a b.md\"";
    g_assert_true(session_note_ex(&s, display, model));
    int turn = s.last_turn;

    g_autoptr(GPtrArray) evs = session_events(&s, 100);
    g_autoptr(GHashTable) models = session_model_texts(evs);
    const char *stored = g_hash_table_lookup(models, GINT_TO_POINTER(turn));
    g_assert_cmpstr(stored, ==, model);
    // Identical text is stored once: no redundant user_model event.
    g_assert_true(session_note_ex(&s, "plain", "plain"));
    g_autoptr(GPtrArray) evs2 = session_events(&s, 100);
    g_autoptr(GHashTable) models2 = session_model_texts(evs2);
    g_assert_null(g_hash_table_lookup(models2, GINT_TO_POINTER(s.last_turn)));

    // The chat projection shows the display text (with @ tags) and never the model-only event.
    g_autoptr(GPtrArray) chat = session_chat(&s, 10);
    guint users = 0;
    for (guint i = 0; i < chat->len; i++) {
        const Event *e = chat->pdata[i];
        g_assert_cmpstr(e->kind, !=, "user_model");
        if (g_str_equal(e->kind, "user")) {
            users++;
            if (e->turn == turn) {
                g_assert_cmpstr(e->body, ==, display);
            }
        }
    }
    g_assert_cmpuint(users, ==, 2);

    // Undo restores the raw display prompt so @ tags return to the composer.
    g_autofree char *prompt = NULL;
    g_autoptr(GPtrArray) entries = NULL;
    int removed = 0;
    g_assert_true(session_undo_from_turn(&s, 0, &prompt, &entries, &removed));
    g_assert_cmpstr(prompt, ==, "plain");
    g_assert_true(session_undo_from_turn(&s, 0, &prompt, &entries, &removed));
    g_assert_cmpstr(prompt, ==, display);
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
    const char *raw = "&status Inspecting & comparing\n&say **Two choices**\n&ask "
                      "Framework?\nFastAPI | async\nFlask | sync";
    g_assert_true(session_apply(&s, raw, strlen(raw), COMPLETE, &accepted));
    g_assert_true(accepted);
    g_autoptr(GPtrArray) chat = session_chat(&s, 1);
    g_assert_cmpuint(chat->len, ==, 3);
    Event *question = chat->pdata[2];
    g_assert_cmpint(question->cycle_us, >=, 2000000);
    g_assert_cmpint(scalar(&s, "SELECT count(*) FROM status_time WHERE elapsed>0"), ==, 1);
    g_assert_null(question->answer);
    g_assert_true(session_new(&s));
    g_assert_false(session_answer(&s, question->id, "Wrong session"));
    g_assert_true(session_resume(&s, 1));
    g_assert_true(session_answer(&s, question->id, "Flask"));
    g_assert_false(session_answer(&s, question->id, "Duplicate"));
    g_autoptr(GPtrArray) saved = session_chat(&s, 1);
    g_assert_cmpstr(((Event *)saved->pdata[2])->answer, ==, "Flask");
    s.interactive = false;
    raw = "&ask Storage?\nSQLite | local\nFiles";
    g_assert_true(session_apply(&s, raw, strlen(raw), COMPLETE, &accepted));
    g_assert_true(accepted);
    g_autofree char *answer = session_latest(&s, "out");
    g_assert_cmpstr(answer, ==, "ask: SQLite (auto)");
    session_close(&s);
}
static void composable_profiles(void) {
    // 1. Default profile: memo required, native &look without body, detailed truncated target.
    ProtocolProfile *def = profile_new_default();
    g_assert_cmpint(def->memo, ==, MEMO_REQUIRED);
    g_assert_cmpint(def->vision, ==, VISION_NATIVE);
    g_autofree char *prompt = prompt_build(def);
    g_assert_nonnull(strstr(prompt, "running in Colosseum"));
    g_assert_cmpuint(strlen(prompt), <, 15000);
    g_assert_null(strstr(prompt, "not a chat assistant"));
    g_assert_nonnull(strstr(prompt, "&memo"));
    g_assert_nonnull(strstr(prompt, "factual engineering checkpoint"));
    g_assert_nonnull(strstr(prompt, "1-3 short lines"));
    g_assert_nonnull(strstr(prompt, "Reuse previous checkpoints"));
    g_assert_nonnull(strstr(prompt, "Implement early"));
    g_assert_nonnull(strstr(prompt, "Use more when correctness, safety or ambiguity"));
    g_assert_null(strstr(prompt, "150-500 words"));
    g_assert_nonnull(strstr(prompt, "after the last action result"));
    g_assert_nonnull(strstr(prompt, "very first token"));
    g_assert_nonnull(strstr(prompt, "No closing &end per edit"));
    g_assert_nonnull(strstr(prompt, "&look <path|url>"));
    g_assert_nonnull(strstr(prompt, ".colosseum/sketchpad/"));
    g_assert_nonnull(strstr(prompt, ".colosseum/tmp/"));
    g_assert_null(strstr(prompt, "&plan"));
    g_assert_null(strstr(prompt, "&patch"));
    g_assert_nonnull(strstr(prompt, "# Todo"));
    g_assert_nonnull(strstr(prompt, "Languages (strict):"));
    g_assert_nonnull(strstr(prompt, "MUST ALWAYS be written in English"));

    ProtocolProfile *custom = profile_clone(def);
    g_assert_true(profile_set_agent(custom, "custom"));
    g_autofree char *custom_prompt = prompt_build(custom);
    g_assert_null(strstr(custom_prompt, "Implement early"));
    profile_free(custom);

    const char *look_msg = "&status Inspecting UI\n&look .colosseum/tmp/shot.png detail=high\n&end\n";
    Batch *b = protocol_parse_with_profile(look_msg, strlen(look_msg), COMPLETE, def);
    g_assert_null(b->issue);
    g_assert_cmpuint(b->blocks->len, ==, 2);
    g_assert_cmpstr(((Block *)b->blocks->pdata[1])->name, ==, "look");
    g_assert_cmpstr(((Block *)b->blocks->pdata[1])->body->str, ==, "");
    batch_free(b);

    const char *memo_msg = "&memo hidden\n&read README.md\n&end\n";
    b = protocol_parse_with_profile(memo_msg, strlen(memo_msg), COMPLETE, def);
    g_assert_null(b->issue);
    batch_free(b);

    // Misordered passive checkpoints must not force a retry of the entire action batch.
    const char *late_memo = "&status Updating\n&todo\n[~] Test\n&memo\nAPI unchanged.\n"
                            "&read a.c\n&read b.c\n&end\n";
    b = protocol_parse_with_profile(late_memo, strlen(late_memo), COMPLETE, def);
    g_assert_null(b->issue);
    g_assert_cmpuint(b->blocks->len, ==, 5);
    g_assert_cmpstr(((Block *)b->blocks->pdata[3])->argument, ==, "a.c");
    g_assert_cmpstr(((Block *)b->blocks->pdata[4])->argument, ==, "b.c");
    batch_free(b);
    def->parse_mode = PARSE_STRICT;
    b = protocol_parse_with_profile(late_memo, strlen(late_memo), COMPLETE, def);
    g_assert_cmpstr(b->issue, ==, "parse");
    g_assert_nonnull(strstr(b->detail, "out of order"));
    batch_free(b);
    def->parse_mode = PARSE_LENIENT;
    const char *duplicate = "&memo\nOne\n&status Updating\n&memo\nTwo\n&read a.c\n&end\n";
    b = protocol_parse_with_profile(duplicate, strlen(duplicate), COMPLETE, def);
    g_assert_cmpstr(b->issue, ==, "parse");
    g_assert_nonnull(strstr(b->detail, "duplicate &memo"));
    g_assert_cmpuint(b->blocks->len, ==, 0);
    batch_free(b);

    profile_set_memo(def, MEMO_OFF);
    b = protocol_parse_with_profile(memo_msg, strlen(memo_msg), COMPLETE, def);
    g_assert_cmpstr(b->issue, ==, "parse");
    batch_free(b);

    const char *trunc_msg = "&write js/util.js\nconst a = 1;\n&write js/audio.js\nconst b =";
    b = protocol_parse_with_profile(trunc_msg, strlen(trunc_msg), LENGTH, def);
    g_assert_cmpstr(b->issue, ==, "truncated");
    g_assert_nonnull(strstr(b->detail, "dropped &write js/audio.js"));
    g_assert_cmpuint(b->blocks->len, ==, 1);
    batch_free(b);
    profile_free(def);

    // 2. Minimal custom agent (no thoughts, no status, no say, custom &order command).
    ProtocolProfile *bot = profile_new_minimal("TradeBot", "an automated execution bot");
    profile_add_custom_command(bot, "order", "&order <BUY|SELL> <SYMBOL> <QTY>",
                               "Submit a market order.", true, false);
    g_autofree char *bot_prompt = prompt_build(bot);
    g_assert_nonnull(strstr(bot_prompt, "running in TradeBot, an automated execution bot"));
    g_assert_nonnull(strstr(bot_prompt, "&order <BUY|SELL> <SYMBOL> <QTY>"));
    g_assert_null(strstr(bot_prompt, "# Final report"));
    g_assert_null(strstr(bot_prompt, "&read"));
    g_assert_null(strstr(bot_prompt, "Implement early"));
    g_assert_null(strstr(bot_prompt, "&status"));

    const char *order_msg = "&order BUY BTC 0.1\n&end\n";
    b = protocol_parse_with_profile(order_msg, strlen(order_msg), COMPLETE, bot);
    g_assert_null(b->issue);
    g_assert_cmpuint(b->blocks->len, ==, 1);
    g_assert_cmpstr(((Block *)b->blocks->pdata[0])->name, ==, "order");
    g_assert_cmpstr(((Block *)b->blocks->pdata[0])->argument, ==, "BUY BTC 0.1");
    batch_free(b);

    const char *say_denied = "&say hello\n&end\n";
    b = protocol_parse_with_profile(say_denied, strlen(say_denied), COMPLETE, bot);
    g_assert_cmpstr(b->issue, ==, "parse");
    batch_free(b);
    profile_free(bot);
}
static void scratch_and_sketchpad(void) {
    g_autofree char *dir = g_dir_make_tmp("colosseum-scratch-XXXXXX", NULL);
    g_assert_nonnull(dir);
    int root = workspace_open_root(dir);
    g_assert_cmpint(root, >=, 0);
    const char *kind;

    g_autofree char *w1 =
        workspace_write(root, ".colosseum/tmp/smoke.js", "console.log('ok');", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(w1, "created, 1 lines"));

    g_autofree char *r1 = workspace_read(root, ".colosseum/tmp/smoke.js", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(r1, "console.log('ok');"));

    g_autofree char *w2 =
        workspace_write(root, ".colosseum/sketchpad/notes.md", "# Notes\n- item 1", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_autofree char *r2 = workspace_read(root, ".colosseum/sketchpad/notes.md", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(r2, "# Notes"));

    // Protected .colosseum subpaths remain denied.
    g_autofree char *w3 = workspace_write(root, ".colosseum/snap/evil", "x", &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(w3, "denied"));
    g_autofree char *r3 = workspace_read(root, ".colosseum", &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(r3, "denied"));

    g_autofree char *p1 = g_build_filename(dir, ".colosseum", "tmp", "smoke.js", NULL);
    g_autofree char *p2 = g_build_filename(dir, ".colosseum", "sketchpad", "notes.md", NULL);
    g_autofree char *d1 = g_build_filename(dir, ".colosseum", "tmp", NULL);
    g_autofree char *d2 = g_build_filename(dir, ".colosseum", "sketchpad", NULL);
    g_autofree char *d3 = g_build_filename(dir, ".colosseum", NULL);
    unlink(p1);
    unlink(p2);
    rmdir(d1);
    rmdir(d2);
    rmdir(d3);
    workspace_close_root(root);
    rmdir(dir);
}
static void config_persistence(void) {
    g_autofree char *dir = g_dir_make_tmp("colosseum-cfg-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *old_xdg = g_strdup(g_getenv("XDG_CONFIG_HOME"));
    g_setenv("XDG_CONFIG_HOME", dir, TRUE);
    g_unsetenv("COLOSSEUM_BASE_URL");
    g_unsetenv("OPENAI_BASE_URL");
    g_unsetenv("COLOSSEUM_API_KEY");
    g_unsetenv("OPENAI_API_KEY");
    g_unsetenv("ANTHROPIC_API_KEY");
    g_unsetenv("ANTHROPIC_BASE_URL");
    g_unsetenv("GEMINI_API_KEY");
    g_unsetenv("GOOGLE_API_KEY");
    g_unsetenv("GEMINI_BASE_URL");
    g_unsetenv("GOOGLE_BASE_URL");
    g_unsetenv("COLOSSEUM_MODEL");
    g_unsetenv("COLOSSEUM_EFFORT");

    ColoConfig *cfg = config_load();
    g_assert_false(config_is_connected(cfg));
    g_assert_cmpstr(cfg->effort, ==, "medium");
    config_set_base_url(cfg, "https://example.test/v1/chat/completions/");
    g_assert_cmpstr(cfg->base_url, ==, "https://example.test/v1");
    g_autofree char *chat_url = config_chat_url(cfg);
    g_autofree char *models_url = config_models_url(cfg);
    g_assert_cmpstr(chat_url, ==, "https://example.test/v1/chat/completions");
    g_assert_cmpstr(models_url, ==, "https://example.test/v1/models");

    config_set_api_key(cfg, "sk-test-123456");
    config_set_model(cfg, "demo-model:free");
    g_assert_true(config_is_connected(cfg));
    g_assert_true(config_set_effort(cfg, "minimal"));
    g_assert_true(config_set_effort(cfg, "xhigh"));
    g_assert_true(config_set_effort(cfg, "max"));
    g_assert_true(config_set_effort(cfg, "none"));
    g_assert_cmpstr(cfg->effort, ==, "off");
    g_assert_true(config_set_effort(cfg, "high"));
    g_assert_false(config_set_effort(cfg, "invalid"));
    cfg->show_reasoning = true;
    cfg->memo_protocol = false;
    g_autoptr(GError) err = NULL;
    g_assert_true(config_save(cfg, &err));
    g_assert_null(err);
    config_free(cfg);

    ColoConfig *reloaded = config_load();
    g_assert_cmpstr(reloaded->base_url, ==, "https://example.test/v1");
    g_assert_cmpstr(reloaded->api_key, ==, "sk-test-123456");
    g_assert_cmpstr(reloaded->model, ==, "demo-model:free");
    g_assert_cmpstr(reloaded->effort, ==, "high");
    g_assert_true(reloaded->show_reasoning);
    g_assert_false(reloaded->memo_protocol);
    g_assert_cmpuint(reloaded->recent_models->len, ==, 1);
    g_assert_cmpuint(reloaded->providers->len, ==, 1);

    // Legacy [ui] show_thoughts and [protocol] thoughts_protocol keys are ignored (no fallback).
    g_autofree char *cfg_path = config_path();
    const char *legacy_ini = "[ui]\nshow_thoughts=true\n[protocol]\nthoughts_protocol=false\n";
    g_assert_true(g_file_set_contents(cfg_path, legacy_ini, -1, NULL));
    ColoConfig *from_legacy = config_load();
    g_assert_false(from_legacy->show_reasoning);
    g_assert_true(from_legacy->memo_protocol);
    config_free(from_legacy);
    // Restore clean saved config for remainder of test.
    reloaded->memo_protocol = true;
    g_assert_true(config_save(reloaded, NULL));

    // Multi-provider add, switch, delete & persistence (including Anthropic & Google auto-detect)
    ProviderConfig *p2 = config_upsert_provider(reloaded, NULL, NULL,
                                                "https://api.anthropic.com/v1/messages",
                                                "sk-ant-test", "claude-sonnet-4-6");
    g_assert_nonnull(p2);
    g_assert_cmpstr(p2->name, ==, "Anthropic");
    g_assert_cmpstr(p2->kind, ==, "anthropic");
    g_assert_cmpstr(p2->base_url, ==, "https://api.anthropic.com/v1");
    g_assert_cmpuint(reloaded->providers->len, ==, 2);
    g_assert_true(config_select_provider(reloaded, p2->id));
    g_assert_true(config_is_anthropic(reloaded));
    g_autofree char *ant_chat = config_chat_url(reloaded);
    g_autofree char *ant_models = config_models_url(reloaded);
    g_assert_cmpstr(ant_chat, ==, "https://api.anthropic.com/v1/messages");
    g_assert_cmpstr(ant_models, ==, "https://api.anthropic.com/v1/models?limit=100");

    ProviderConfig *p3 = config_upsert_provider(
        reloaded, NULL, NULL, "https://generativelanguage.googleapis.com/v1beta", "AIza-test",
        "gemini-2.5-pro");
    g_assert_nonnull(p3);
    g_assert_cmpstr(p3->name, ==, "Google");
    g_assert_cmpstr(p3->kind, ==, "google");
    g_assert_true(config_select_provider(reloaded, p3->id));
    g_assert_true(config_is_google(reloaded));
    g_autofree char *gem_chat = config_chat_url(reloaded);
    g_autofree char *gem_models = config_models_url(reloaded);
    g_assert_cmpstr(
        gem_chat, ==,
        "https://generativelanguage.googleapis.com/v1beta/models/gemini-2.5-pro:streamGenerateContent?alt=sse");
    g_assert_cmpstr(gem_models, ==,
                    "https://generativelanguage.googleapis.com/v1beta/models?pageSize=200");

    g_assert_true(config_save(reloaded, &err));
    config_free(reloaded);

    ColoConfig *reloaded2 = config_load();
    g_assert_cmpuint(reloaded2->providers->len, ==, 3);
    g_assert_true(config_is_google(reloaded2));
    g_assert_cmpstr(reloaded2->model, ==, "gemini-2.5-pro");
    g_assert_true(config_delete_provider(reloaded2, "google"));
    g_assert_true(config_delete_provider(reloaded2, "anthropic"));
    g_assert_cmpuint(reloaded2->providers->len, ==, 1);
    g_assert_cmpstr(reloaded2->base_url, ==, "https://example.test/v1");
    config_free(reloaded2);

    g_autofree char *cpath = g_build_filename(dir, "colosseum", "config.ini", NULL);
    unlink(cpath);
    g_autofree char *cdir = g_build_filename(dir, "colosseum", NULL);
    rmdir(cdir);
    if (old_xdg) {
        g_setenv("XDG_CONFIG_HOME", old_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
    rmdir(dir);
}
static void tools_suite(void) {
    g_autofree char *dir = g_dir_make_tmp("colosseum-tools-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *fpath = g_build_filename(dir, "sample.txt", NULL);
    g_assert_true(g_file_set_contents(fpath, "alpha\nbeta\ngamma\n", -1, NULL));
    int root = workspace_open_root(dir);
    g_assert_cmpint(root, >=, 0);
    ToolContext *tc = tool_context_new(root, dir);
    const char *kind = NULL;

    // 1. Stale edit fails before &read.
    Block edit_blk = {.name = "edit",
                      .argument = "sample.txt",
                      .body = g_string_new("&search\nbeta\n&replace\nBETA")};
    g_autofree char *e1 = tool_execute(tc, &edit_blk, &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(e1, "stale"));

    // 2. &read populates hash & unchanged range cache.
    Block read_blk = {.name = "read", .argument = "sample.txt", .body = g_string_new("")};
    g_autofree char *r1 = tool_execute(tc, &read_blk, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(r1, "2\tbeta"));
    g_autofree char *r2 = tool_execute(tc, &read_blk, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(r2, "unchanged since step"));
    g_assert_cmpint(tc->unchanged_hits, ==, 1);

    // 3. &edit succeeds after &read and invalidates unchanged cache so explicit &read returns fresh lines.
    g_autofree char *e2 = tool_execute(tc, &edit_blk, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(e2, "1 pair applied (L2)"));
    g_autofree char *r3 = tool_execute(tc, &read_blk, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(r3, "2\tBETA"));

    // 4. &find and &grep work.
    Block find_blk = {.name = "find", .argument = "*.txt", .body = g_string_new("")};
    g_autofree char *f1 = tool_execute(tc, &find_blk, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(f1, "sample.txt"));

    Block grep_blk = {.name = "grep", .argument = ". mode=lines", .body = g_string_new("BETA")};
    g_autofree char *g1 = tool_execute(tc, &grep_blk, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(g1, "BETA"));

    // 5. &bash executes and captures output.
    Block bash_blk = {.name = "bash", .argument = "10", .body = g_string_new("echo hello-colo")};
    g_autofree char *b1 = tool_execute(tc, &bash_blk, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(b1, "hello-colo"));

    // Windows text-mode output ("\r\r\n") must keep its line content; a lone CR still rewrites.
    Block cr_blk = {.name = "bash",
                    .argument = "10",
                    .body = g_string_new(
                        "printf 'crlf-line\\r\\nold\\rrewritten\\r\\r\\nfinal\\n'")};
    g_autofree char *cr_out = tool_execute(tc, &cr_blk, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(cr_out, "crlf-line"));
    g_assert_nonnull(strstr(cr_out, "rewritten"));
    g_assert_nonnull(strstr(cr_out, "final"));
    g_assert_null(strstr(cr_out, "old"));
    g_string_free(cr_blk.body, true);

    // 6. &mv and &rm (trash).
    Block mv_blk = {.name = "mv", .argument = "sample.txt moved.txt", .body = g_string_new("")};
    g_autofree char *m1 = tool_execute(tc, &mv_blk, &kind);
    g_assert_cmpstr(kind, ==, "out");
    Block rm_blk = {.name = "rm", .argument = "moved.txt", .body = g_string_new("")};
    g_autofree char *d1 = tool_execute(tc, &rm_blk, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(d1, "moved to trash"));

    // 7. &look encodes a PNG image as base64 data URI.
    static const unsigned char png_hdr[] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0};
    g_autofree char *img_path = g_build_filename(dir, "shot.png", NULL);
    g_assert_true(g_file_set_contents(img_path, (const char *)png_hdr, sizeof png_hdr, NULL));
    Block look_blk = {.name = "look", .argument = "shot.png detail=high", .body = g_string_new("")};
    g_autofree char *l1 = tool_execute(tc, &look_blk, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_autoptr(GPtrArray) imgs = tool_context_take_images(tc);
    g_assert_nonnull(imgs);
    g_assert_cmpuint(imgs->len, ==, 1);
    ToolImage *ti = imgs->pdata[0];
    g_assert_true(g_str_has_prefix(ti->url, "data:image/png;base64,"));
    g_assert_cmpstr(ti->detail, ==, "high");

    // 8. &write tracks hash so subsequent &edit/&write need no &read (and Windows MSYS /c/... paths normalize).
    Block wr_blk = {.name = "write", .argument = "fresh.txt", .body = g_string_new("one\ntwo\n")};
    g_autofree char *w1 = tool_execute(tc, &wr_blk, &kind);
    g_assert_cmpstr(kind, ==, "out");
    Block ed2_blk = {.name = "edit",
                     .argument = "fresh.txt",
                     .body = g_string_new("&search\ntwo\n&replace\nTWO")};
    g_autofree char *ed2_res = tool_execute(tc, &ed2_blk, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(ed2_res);
    g_string_free(wr_blk.body, true);
    g_string_free(ed2_blk.body, true);

    // 8b. &edit matches LF &search against CRLF files and preserves CRLF on write.
    Block crlf_wr = {.name = "write",
                     .argument = "crlf.txt",
                     .body = g_string_new("line1\r\nline2\r\nline3\r\n")};
    g_autofree char *cw = tool_execute(tc, &crlf_wr, &kind);
    g_assert_cmpstr(kind, ==, "out");
    Block crlf_ed = {.name = "edit",
                     .argument = "crlf.txt",
                     .body = g_string_new("&search\nline2\nline3\n&replace\nLINE2\nLINE3")};
    g_autofree char *ce = tool_execute(tc, &crlf_ed, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_autofree char *crlf_path = g_build_filename(dir, "crlf.txt", NULL);
    g_autofree char *crlf_out = NULL;
    g_assert_true(g_file_get_contents(crlf_path, &crlf_out, NULL, NULL));
    g_assert_cmpstr(crlf_out, ==, "line1\r\nLINE2\r\nLINE3\r\n");
    // A search containing an explicit CR still fails, with a diagnostic hint.
    Block crlf_bad = {.name = "edit",
                      .argument = "crlf.txt",
                      .body = g_string_new("&search\nLINE2\r\nLINE3\n&replace\nx")};
    g_autofree char *cb = tool_execute(tc, &crlf_bad, &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(cb, "CRLF"));
    g_string_free(crlf_wr.body, true);
    g_string_free(crlf_ed.body, true);
    g_string_free(crlf_bad.body, true);
#ifdef _WIN32
    if (g_ascii_isalpha(dir[0]) && dir[1] == ':') {
        g_autofree char *rest_slash = g_strdup(dir + 2);
        for (char *p = rest_slash; *p; p++) {
            if (*p == '\\') {
                *p = '/';
            }
        }
        g_autofree char *msys_path =
            g_strdup_printf("/%c%s/msys_test.txt", g_ascii_tolower(dir[0]), rest_slash);
        g_autofree char *win_low_path =
            g_strdup_printf("%c:%s/msys_test.txt", g_ascii_tolower(dir[0]), rest_slash);
        g_autofree char *real_path = g_build_filename(dir, "msys_test.txt", NULL);
        Block mw = {.name = "write", .argument = msys_path, .body = g_string_new("hello\nworld\n")};
        g_autofree char *mwr = tool_execute(tc, &mw, &kind);
        g_assert_cmpstr(kind, ==, "out");
        g_assert_true(g_file_test(real_path, G_FILE_TEST_IS_REGULAR));
        Block me = {.name = "edit",
                    .argument = win_low_path,
                    .body = g_string_new("&search\nworld\n&replace\nMSYS_OK")};
        g_autofree char *mer = tool_execute(tc, &me, &kind);
        g_assert_cmpstr(kind, ==, "out");
        g_autofree char *contents = NULL;
        g_assert_true(g_file_get_contents(real_path, &contents, NULL, NULL));
        g_assert_nonnull(strstr(contents, "MSYS_OK"));
        g_string_free(mw.body, true);
        g_string_free(me.body, true);
    }
#endif

    g_string_free(edit_blk.body, true);
    g_string_free(read_blk.body, true);
    g_string_free(find_blk.body, true);
    g_string_free(grep_blk.body, true);
    g_string_free(bash_blk.body, true);
    g_string_free(mv_blk.body, true);
    g_string_free(rm_blk.body, true);
    g_string_free(look_blk.body, true);
    tool_context_free(tc);
    workspace_close_root(root);
}
static void snapshot_and_undo(void) {
    g_autofree char *dir = g_dir_make_tmp("colosseum-undo-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *f1 = g_build_filename(dir, "keep.txt", NULL);
    g_autofree char *f2 = g_build_filename(dir, "sub", "created.txt", NULL);
    g_assert_true(g_file_set_contents(f1, "original\n", -1, NULL));

    g_autofree char *old_xdg = g_strdup(g_getenv("XDG_CONFIG_HOME"));
    g_setenv("XDG_CONFIG_HOME", dir, TRUE);
    Session s;
    g_assert_true(session_open(&s, dir, ":memory:"));
    ColoConfig *cfg = config_load();
    Agent *a = agent_new(&s, cfg, NULL);

    g_assert_true(session_note(&s, "Modify workspace"));
    a->current_user_turn = s.last_turn;

    // Simulate agent reading, editing keep.txt, and creating sub/created.txt via real tools!
    const char *kind = NULL;
    Block rb = {.name = "read", .argument = "keep.txt", .body = g_string_new("")};
    g_autofree char *rr = tool_execute(a->tools, &rb, &kind);
    g_assert_cmpstr(kind, ==, "out");

    Block eb = {.name = "edit",
                .argument = "keep.txt",
                .body = g_string_new("&search\noriginal\n&replace\nmutated")};
    g_autofree char *er = tool_execute(a->tools, &eb, &kind);
    g_assert_cmpstr(kind, ==, "out");

    Block wb = {.name = "write", .argument = "sub/created.txt", .body = g_string_new("brand new")};
    g_autofree char *wr = tool_execute(a->tools, &wb, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_true(g_file_test(f2, G_FILE_TEST_EXISTS));

    // /undo rolls back both keep.txt and sub/created.txt (pruning empty sub/) in <1ms!
    g_autofree char *prompt = NULL;
    g_autoptr(GPtrArray) entries = NULL;
    int removed = 0;
    g_assert_true(session_undo_turn(&s, &prompt, &entries, &removed));
    g_assert_cmpstr(prompt, ==, "Modify workspace");
    g_assert_cmpint(removed, ==, 1);
    g_assert_nonnull(entries);
    g_assert_cmpuint(entries->len, ==, 2);

    g_autoptr(GPtrArray) redo = NULL;
    int files_restored = 0;
    g_assert_true(undo_restore_entries(dir, entries, &redo, &files_restored));
    g_assert_cmpint(files_restored, ==, 2);
    g_assert_false(g_file_test(f2, G_FILE_TEST_EXISTS));
    g_autofree char *after_keep = NULL;
    g_assert_true(g_file_get_contents(f1, &after_keep, NULL, NULL));
    g_assert_cmpstr(after_keep, ==, "original\n");

    // /redo restores post-turn file state!
    int redo_changed = 0;
    g_assert_true(undo_restore_entries(dir, redo, NULL, &redo_changed));
    g_assert_cmpint(redo_changed, ==, 2);
    g_assert_true(g_file_test(f2, G_FILE_TEST_EXISTS));
    g_autofree char *redo_keep = NULL;
    g_assert_true(g_file_get_contents(f1, &redo_keep, NULL, NULL));
    g_assert_cmpstr(redo_keep, ==, "mutated\n");

    g_string_free(rb.body, true);
    g_string_free(eb.body, true);
    g_string_free(wb.body, true);
    agent_free(a);
    config_free(cfg);
    session_close(&s);
}
static void persistent_redo(void) {
    g_autofree char *dir = g_dir_make_tmp("colosseum-redo-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *state = g_build_filename(dir, "state", NULL);
    g_assert_cmpint(g_mkdir_with_parents(state, 0700), ==, 0);
    g_autofree char *old_state = g_strdup(g_getenv("XDG_STATE_HOME"));
    g_setenv("XDG_STATE_HOME", state, TRUE);

    g_autofree char *keep = g_build_filename(dir, "keep.txt", NULL);
    g_autofree char *extra = g_build_filename(dir, "extra.txt", NULL);
    g_assert_true(g_file_set_contents(keep, "original\n", -1, NULL));

    Session s;
    bool accepted = false;
    g_assert_true(session_open(&s, dir, ":memory:"));

    // Turn 1: keep.txt original -> one, plus a new file.
    g_assert_true(session_note(&s, "first"));
    int t1 = s.last_turn;
    UndoEntry *u1 = undo_capture_file(dir, t1, keep, 1);
    g_assert_nonnull(u1);
    g_assert_true(session_record_undo_file(&s, t1, u1->abs_path, u1->existed, u1->backup_path));
    g_free(u1);
    g_assert_true(g_file_set_contents(keep, "one\n", -1, NULL));
    g_assert_true(session_record_undo_file(&s, t1, extra, false, NULL));
    g_assert_true(g_file_set_contents(extra, "created\n", -1, NULL));
    const char *reply1 = "&say\nreply one";
    g_assert_true(session_apply(&s, reply1, strlen(reply1), COMPLETE, &accepted));

    // Turn 2: keep.txt one -> two.
    g_assert_true(session_note(&s, "second"));
    int t2 = s.last_turn;
    UndoEntry *u2 = undo_capture_file(dir, t2, keep, 1);
    g_assert_nonnull(u2);
    g_assert_true(session_record_undo_file(&s, t2, u2->abs_path, u2->existed, u2->backup_path));
    g_free(u2);
    g_assert_true(g_file_set_contents(keep, "two\n", -1, NULL));
    const char *reply2 = "&say\nreply two";
    g_assert_true(session_apply(&s, reply2, strlen(reply2), COMPLETE, &accepted));
    g_assert_false(session_redo_available(&s));

    // Undo turn 2: persistent redo snapshot holds its post-turn file state.
    g_autofree char *prompt = NULL;
    g_autoptr(GPtrArray) entries = NULL;
    int removed = 0, redo_batch = 0;
    g_assert_true(session_undo_from_turn_ex(&s, 0, &prompt, &entries, &removed, &redo_batch));
    g_assert_cmpstr(prompt, ==, "second");
    g_assert_cmpint(removed, ==, 2);
    g_assert_cmpint(redo_batch, >, 0);
    g_assert_true(session_redo_available(&s));
    g_assert_true(session_redo_prepare_files(&s, redo_batch, entries));
    int changed = 0;
    g_assert_true(undo_restore_entries_ex(dir, entries, true, &changed));
    g_assert_cmpint(changed, ==, 1);
    g_autofree char *text = NULL;
    g_assert_true(g_file_get_contents(keep, &text, NULL, NULL));
    g_assert_cmpstr(text, ==, "one\n");
    g_clear_pointer(&text, g_free);

    // Undo turn 1 (multi-step undo) and then redo both steps LIFO.
    g_clear_pointer(&prompt, g_free);
    g_clear_pointer(&entries, g_ptr_array_unref);
    int redo_batch2 = 0;
    g_assert_true(session_undo_from_turn_ex(&s, 0, &prompt, &entries, &removed, &redo_batch2));
    g_assert_cmpstr(prompt, ==, "first");
    g_assert_cmpint(removed, ==, 2);
    g_assert_true(session_redo_prepare_files(&s, redo_batch2, entries));
    g_assert_true(undo_restore_entries_ex(dir, entries, true, &changed));
    g_assert_cmpint(changed, ==, 2);
    g_assert_true(g_file_get_contents(keep, &text, NULL, NULL));
    g_assert_cmpstr(text, ==, "original\n");
    g_clear_pointer(&text, g_free);
    g_assert_false(g_file_test(extra, G_FILE_TEST_EXISTS));

    g_autoptr(GPtrArray) redo_files = NULL;
    int restored = 0, used_batch = 0;
    g_assert_true(session_redo(&s, &redo_files, &restored, &used_batch));
    g_assert_cmpint(restored, ==, 2);
    g_assert_cmpint(used_batch, ==, redo_batch2);
    g_assert_cmpint(redo_files->len, ==, 2);
    g_assert_true(undo_restore_entries_ex(dir, redo_files, false, &changed));
    undo_redo_cleanup_batch(dir, used_batch);
    g_assert_cmpint(changed, ==, 2);
    g_assert_true(g_file_get_contents(keep, &text, NULL, NULL));
    g_assert_cmpstr(text, ==, "one\n");
    g_clear_pointer(&text, g_free);
    g_assert_true(g_file_get_contents(extra, &text, NULL, NULL));
    g_assert_cmpstr(text, ==, "created\n");
    g_clear_pointer(&text, g_free);
    g_assert_true(session_redo_available(&s));

    g_clear_pointer(&redo_files, g_ptr_array_unref);
    g_assert_true(session_redo(&s, &redo_files, &restored, &used_batch));
    g_assert_cmpint(restored, ==, 2);
    g_assert_cmpint(used_batch, ==, redo_batch);
    g_assert_true(undo_restore_entries_ex(dir, redo_files, false, &changed));
    undo_redo_cleanup_batch(dir, used_batch);
    g_assert_cmpint(changed, ==, 1);
    g_assert_true(g_file_get_contents(keep, &text, NULL, NULL));
    g_assert_cmpstr(text, ==, "two\n");
    g_clear_pointer(&text, g_free);
    g_assert_false(session_redo_available(&s));
    g_autofree char *reply = session_latest(&s, "say");
    g_assert_cmpstr(reply, ==, "reply two");

    // A new turn invalidates the redo stack and its snapshots.
    g_clear_pointer(&prompt, g_free);
    g_clear_pointer(&entries, g_ptr_array_unref);
    g_assert_true(session_undo_from_turn_ex(&s, 0, &prompt, &entries, &removed, &redo_batch));
    g_assert_true(session_redo_prepare_files(&s, redo_batch, entries));
    g_assert_true(undo_restore_entries_ex(dir, entries, true, &changed));
    g_assert_true(session_redo_available(&s));
    g_assert_true(session_note(&s, "new branch"));
    g_assert_false(session_redo_available(&s));
    g_clear_pointer(&redo_files, g_ptr_array_unref);
    g_assert_false(session_redo(&s, &redo_files, &restored, &used_batch));
    g_assert_true(g_file_get_contents(keep, &text, NULL, NULL));
    g_assert_cmpstr(text, ==, "one\n");
    g_clear_pointer(&text, g_free);

    // Answering an open question also invalidates redo.
    g_assert_true(session_new(&s));
    s.interactive = true;
    g_assert_true(session_note(&s, "before ask"));
    const char *askraw = "&ask Pick?\nA | a\nB | b";
    g_assert_true(session_apply(&s, askraw, strlen(askraw), COMPLETE, &accepted));
    g_autoptr(GPtrArray) chat = session_chat(&s, 10);
    int question = 0;
    for (guint i = 0; i < chat->len; i++) {
        Event *e = chat->pdata[i];
        if (!strcmp(e->kind, "ask")) {
            question = e->id;
            break;
        }
    }
    g_assert_cmpint(question, >, 0);
    g_assert_true(session_note(&s, "after ask"));
    g_clear_pointer(&prompt, g_free);
    g_clear_pointer(&entries, g_ptr_array_unref);
    g_assert_true(session_undo_from_turn(&s, 0, &prompt, &entries, &removed));
    g_assert_true(session_redo_available(&s));
    g_assert_true(session_answer(&s, question, "A"));
    g_assert_false(session_redo_available(&s));
    s.interactive = false;

    session_close(&s);
    if (old_state) {
        g_setenv("XDG_STATE_HOME", old_state, TRUE);
    } else {
        g_unsetenv("XDG_STATE_HOME");
    }
}
static void swarm_and_spec(void) {
    g_autofree char *dir = g_dir_make_tmp("colosseum-swarm-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *logf = g_build_filename(dir, "app.log", NULL);
    g_assert_true(g_file_set_contents(logf, "line1\nERR boom\nline3\n", -1, NULL));

    g_autofree char *old_xdg = g_strdup(g_getenv("XDG_CONFIG_HOME"));
    g_setenv("XDG_CONFIG_HOME", dir, TRUE);
    Session s;
    g_assert_true(session_open(&s, dir, ":memory:"));
    ColoConfig *cfg = config_load();
    g_free(cfg->base_url);
    cfg->base_url = g_strdup(""); // offline deterministic check
    g_free(cfg->model);
    cfg->model = g_strdup("");
    Agent *a = agent_new(&s, cfg, NULL);
    const char *kind = NULL;

    // 1. Default profile enables all spec commands (sub, timer, wait, web, digest, patch).
    g_assert_true(profile_has_command(a->profile, "sub"));
    g_assert_true(profile_has_command(a->profile, "submsg"));
    g_assert_true(profile_has_command(a->profile, "subfree"));
    g_assert_true(profile_has_command(a->profile, "timer"));
    g_assert_true(profile_has_command(a->profile, "wait"));
    g_assert_true(profile_has_command(a->profile, "web"));
    g_assert_true(profile_has_command(a->profile, "digest"));
    g_assert_false(profile_has_command(a->profile, "report")); // depth 0 has no &report

    // 2. Built-in design-review skill & SSRF guard & digest fallback & bash ANSI/env scrub
    Block sk_blk = {.name = "skill", .argument = "design-review", .body = g_string_new("")};
    g_autofree char *sk = tool_execute(a->tools, &sk_blk, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(sk, "Three Layers"));

    Block ssrf_blk = {.name = "fetch", .argument = "http://127.0.0.1:8080/secret", .body = g_string_new("")};
    g_autofree char *sf = tool_execute(a->tools, &ssrf_blk, &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(sf, "denied"));

    Block dig_blk = {.name = "digest", .argument = "app.log", .body = g_string_new("Any errors?")};
    g_autofree char *dg = tool_execute(a->tools, &dig_blk, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(dg, "ERR boom"));

    g_setenv("OPENAI_API_KEY", "sk-secret-do-not-leak", TRUE);
    Block env_blk = {.name = "bash",
                     .argument = "10",
                     .body = g_string_new("printf '\\033[31mred\\033[0m'; echo \"|$OPENAI_API_KEY|\"")};
    g_autofree char *eb = tool_execute(a->tools, &env_blk, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(eb, "red||"));
    g_assert_null(strstr(eb, "\x1b["));
    g_unsetenv("OPENAI_API_KEY");

    // 3. Subagent spawn rules: owns overlap, review fork denied, review round cap = 3!
    Block sub1 = {.name = "sub",
                  .argument = "worker-a role=work owns=src/**",
                  .body = g_string_new("Implement src module")};
    g_autofree char *r1 = agent_exec_runtime_command(a, &sub1, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(r1, "started"));

    Block sub_ov = {.name = "sub",
                    .argument = "worker-b role=work owns=src/sub/**",
                    .body = g_string_new("Overlapping writer")};
    g_autofree char *r_ov = agent_exec_runtime_command(a, &sub_ov, NULL, &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(r_ov, "overlap"));

    Block sub_rf = {.name = "sub",
                    .argument = "critic role=review fork",
                    .body = g_string_new("Review with illegal fork")};
    g_autofree char *r_rf = agent_exec_runtime_command(a, &sub_rf, NULL, &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(r_rf, "fork is forbidden"));

    for (int round = 1; round <= 3; round++) {
        Block crit = {.name = "sub",
                      .argument = "critic role=review",
                      .body = g_string_new("Check UI layout")};
        g_autofree char *rc = agent_exec_runtime_command(a, &crit, NULL, &kind);
        g_string_free(crit.body, true);
        g_assert_cmpstr(kind, ==, "out");
        g_assert_nonnull(strstr(rc, "round="));
    }
    Block crit4 = {.name = "sub", .argument = "critic role=review", .body = g_string_new("Round 4")};
    g_autofree char *rc4 = agent_exec_runtime_command(a, &crit4, NULL, &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(rc4, "limit review"));

    Block sf_blk = {.name = "subfree", .argument = "worker-a,critic", .body = g_string_new("")};
    g_autofree char *sfr = agent_exec_runtime_command(a, &sf_blk, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(sfr, "freed"));

    // 4. owns= enforcement & review_mode enforcement in ToolContext
    ToolContext *wtc = tool_context_new(s.root, s.path);
    tool_context_set_owns(wtc, "src/**");
    Block w_bad = {.name = "write", .argument = "README.md", .body = g_string_new("nope")};
    g_autofree char *wb1 = tool_execute(wtc, &w_bad, &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(wb1, "denied owns"));
    Block w_ok = {.name = "write", .argument = "src/ok.c", .body = g_string_new("int x = 1;")};
    g_autofree char *wo1 = tool_execute(wtc, &w_ok, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_cmpuint(wtc->changed_files->len, ==, 1);
    tool_context_free(wtc);

    // 5. &timer + &wait fires §wake cleanly, and timezone-less ISO8601 is rejected!
    Block bad_t = {.name = "timer", .argument = "2026-12-09T12:00:00 bad", .body = g_string_new("")};
    g_autofree char *bt = agent_exec_runtime_command(a, &bad_t, NULL, &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(bt, "timezone"));

    Block t_blk = {.name = "timer", .argument = "0.05 ping", .body = g_string_new("")};
    g_autofree char *tr = agent_exec_runtime_command(a, &t_blk, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    Block w_blk = {.name = "wait", .argument = "t=2", .body = g_string_new("")};
    g_autofree char *wr = agent_exec_runtime_command(a, &w_blk, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(wr, "§wake ping"));

    g_string_free(sk_blk.body, true);
    g_string_free(ssrf_blk.body, true);
    g_string_free(dig_blk.body, true);
    g_string_free(env_blk.body, true);
    g_string_free(sub1.body, true);
    g_string_free(sub_ov.body, true);
    g_string_free(sub_rf.body, true);
    g_string_free(crit4.body, true);
    g_string_free(sf_blk.body, true);
    g_string_free(w_bad.body, true);
    g_string_free(w_ok.body, true);
    g_string_free(bad_t.body, true);
    g_string_free(t_blk.body, true);
    g_string_free(w_blk.body, true);
    agent_free(a);
    config_free(cfg);
    session_close(&s);
}

static void context_window_inference_test(void) {
    // DeepSeek V4.x (and the official deepseek-flash alias) have a 1M-token window; V3.2 stays 164K.
    g_assert_cmpint(llm_infer_context_window("deepseek-v4.1-flash-1214"), ==, 1048576);
    g_assert_cmpint(llm_infer_context_window("deepseek/deepseek-v4.1-flash-1214"), ==, 1048576);
    g_assert_cmpint(llm_infer_context_window("deepseek-v4-flash"), >=, 1000000);
    g_assert_cmpint(llm_infer_context_window("deepseek-flash"), >=, 1000000);
    g_assert_cmpint(llm_infer_context_window("deepseek-v3.2"), >=, 128000);
    g_assert_cmpint(llm_infer_context_window("deepseek-v3.1"), ==, 163840);
    // Family heuristics apply even when no models catalog is loaded.
    g_assert_cmpint(llm_infer_context_window("gpt-4.1"), ==, 1000000);
    g_assert_cmpint(llm_infer_context_window("anthropic/claude-opus-4-5"), ==, 200000);
    g_assert_cmpint(models_db_context_window("no-such-model-xyz"), ==, 0);
    llm_remember_model_context("https://api.example.com/v1", "deepseek-v4.1-flash-1214", 1048576);
    g_assert_cmpint(llm_lookup_model_context("https://api.example.com/v1", "deepseek-v4.1-flash-1214"),
                    ==, 1048576);
    // Offline catalog file drives exact context windows, normalization, and capability flags.
    g_autofree char *tmp_cat = g_dir_make_tmp("colosseum-models-file-XXXXXX", NULL);
    g_autofree char *cat_json = g_build_filename(tmp_cat, "catalog.json", NULL);
    const char *json_body =
        "{"
        "\"openai\":{\"models\":{\"gpt-4.1\":{\"limit\":{\"context\":1047576,\"output\":32768}},"
        "\"gpt-6.3-astra\":{\"reasoning\":true,\"limit\":{\"context\":1050000,\"output\":128000},"
        "\"reasoning_options\":[{\"type\":\"effort\",\"values\":[\"low\",\"medium\",\"high\",\"max\"]}]}}},"
        "\"anthropic\":{\"models\":{\"claude-opus-5-6\":{\"reasoning\":true,\"limit\":{\"context\":1000000,\"output\":64000},"
        "\"reasoning_options\":[{\"type\":\"effort\",\"values\":[\"low\",\"high\",\"xhigh\",\"max\"]}]},"
        "\"claude-haiku-4-5\":{\"reasoning\":true,\"limit\":{\"context\":200000,\"output\":64000},"
        "\"reasoning_options\":[{\"type\":\"budget_tokens\"}]}}},"
        "\"google\":{\"models\":{\"gemini-4-neon\":{\"reasoning\":true,\"limit\":{\"context\":1048576,\"output\":65536},"
        "\"reasoning_options\":[{\"type\":\"effort\",\"values\":[\"low\",\"medium\",\"high\",\"xhigh\"]}]},"
        "\"gemini-helium\":{\"reasoning\":true,\"limit\":{\"context\":1048576,\"output\":65536},"
        "\"reasoning_options\":[{\"type\":\"effort\",\"values\":[\"minimal\",\"low\",\"high\"]}]},"
        "\"gemini-2.5-pro\":{\"reasoning\":true,\"limit\":{\"context\":1048576,\"output\":65536},"
        "\"reasoning_options\":[{\"type\":\"budget_tokens\"}]}}},"
        "\"deepseek\":{\"models\":{\"deepseek-v4.1-flash-1214\":{\"reasoning\":true,\"limit\":{\"context\":1048576,\"output\":65536},"
        "\"reasoning_options\":[{\"type\":\"toggle\"},{\"type\":\"effort\",\"values\":[\"low\",\"high\",\"max\"]}]}}},"
        "\"subq\":{\"models\":{\"subq-savant-1.4\":{\"limit\":{\"context\":4194304,\"output\":65536}}}}"
        "}";
    g_assert_true(g_file_set_contents(cat_json, json_body, -1, NULL));
    g_autofree char *ferr = NULL;
    g_assert_true(models_db_set_file(cat_json, &ferr));
    g_assert_null(ferr);
    g_assert_cmpint(models_db_context_window("gpt-4.1"), ==, 1047576);
    g_assert_cmpint(llm_infer_context_window("gpt-4.1"), ==, 1047576);
    g_assert_cmpint(models_db_context_window("DEEPSEEK/deepseek-v4.1-flash-1214:thinking"), ==,
                    1048576);
    g_assert_cmpint(models_db_context_window("no-such-model-xyz"), ==, 0);
    ModelDbEntry e = {0};
    g_assert_true(models_db_find("gpt-6.3-astra", &e));
    g_assert_cmpuint(e.context_window, ==, 1050000u);
    g_assert_true((e.flags & MODEL_FLAG_EFFORT_MAX) != 0);
    g_assert_true((e.flags & MODEL_FLAG_EFFORT_NONE) == 0);
    g_assert_true(models_db_find("claude-opus-5-6", &e));
    g_assert_cmpuint(e.context_window, ==, 1000000u);
    g_assert_true((e.flags & MODEL_FLAG_EFFORT_XHIGH) != 0);
    g_assert_true((e.flags & MODEL_FLAG_BUDGET_TOKENS) == 0);
    g_assert_true(models_db_find("claude-haiku-4-5", &e));
    g_assert_true((e.flags & MODEL_FLAG_BUDGET_TOKENS) != 0);
    g_assert_true((e.flags & MODEL_FLAG_ANY_EFFORT) == 0);
    g_assert_true(models_db_find("gemini-4-neon", &e));
    g_assert_true((e.flags & MODEL_FLAG_EFFORT_XHIGH) != 0);
    g_assert_true(models_db_find("gemini-helium", &e));
    g_assert_true((e.flags & MODEL_FLAG_EFFORT_MINIMAL) != 0);
    g_assert_true(models_db_find("gemini-2.5-pro", &e));
    g_assert_true((e.flags & MODEL_FLAG_BUDGET_TOKENS) != 0);
    g_assert_true((e.flags & MODEL_FLAG_ANY_EFFORT) == 0);
    g_assert_true(models_db_find("subquadratic/subq-savant-1.4", &e));
    g_assert_cmpuint(e.context_window, ==, 4194304u);
    models_db_live_reset_for_test();
    unlink(cat_json);
    g_rmdir(tmp_cat);
}

static void llm_error_classification(void) {
    // 1. JSON & HTML error message extraction (OpenCode priority order)
    g_autofree char *m1 =
        llm_extract_error_message("{\"error\":{\"message\":\"Bad model\"},\"message\":\"outer\"}");
    g_assert_cmpstr(m1, ==, "Bad model");
    g_autofree char *m2 = llm_extract_error_message("{\"detail\":\"Not found\"}");
    g_assert_cmpstr(m2, ==, "Not found");
    g_autofree char *m3 =
        llm_extract_error_message("<!DOCTYPE html><html><head><title>502 Bad Gateway</title></head></html>");
    g_assert_cmpstr(m3, ==, "502 Bad Gateway");

    // 2. Retry-After / Retry-After-Ms parsing & capping
    g_assert_cmpint(llm_parse_retry_after_ms("Retry-After-Ms", "2500"), ==, 2500);
    g_assert_cmpint(llm_parse_retry_after_ms("retry-after", "3.5"), ==, 3500);
    g_assert_cmpint(llm_parse_retry_after_ms("retry-after", "99999"), ==, 120000);
    g_assert_cmpint(llm_parse_retry_after_ms("retry-after", "garbage"), ==, -1);

    // 3. OpenCode error classification & retryability
    bool retry = false;
    g_assert_cmpint(llm_classify_error(401, "Unauthorized", NULL, NULL, &retry), ==, LLM_ERR_AUTH);
    g_assert_false(retry);
    g_assert_cmpint(llm_classify_error(400, "Incorrect API key provided", NULL, NULL, &retry), ==,
                    LLM_ERR_AUTH);
    g_assert_false(retry);
    g_assert_cmpint(llm_classify_error(402, "Payment required", NULL, NULL, &retry), ==,
                    LLM_ERR_QUOTA);
    g_assert_false(retry);
    g_assert_cmpint(
        llm_classify_error(429, "You exceeded your current quota, insufficient_quota",
                           "{\"error\":{\"code\":\"insufficient_quota\"}}", NULL, &retry),
        ==, LLM_ERR_QUOTA);
    g_assert_false(retry);
    g_assert_cmpint(llm_classify_error(429, "Too many tokens, please wait", NULL, NULL, &retry),
                    ==, LLM_ERR_RATE_LIMIT);
    g_assert_true(retry);
    g_assert_cmpint(
        llm_classify_error(413, "exceeded this model context window limit", NULL, NULL, &retry),
        ==, LLM_ERR_CONTEXT_OVERFLOW);
    g_assert_false(retry);
    g_assert_cmpint(llm_classify_error(400, "Prompt too long", NULL, NULL, &retry), ==,
                    LLM_ERR_CONTEXT_OVERFLOW);
    g_assert_false(retry);
    g_assert_cmpint(llm_classify_error(413, "Request entity too large", NULL, NULL, &retry), ==,
                    LLM_ERR_PAYLOAD_TOO_LARGE);
    g_assert_false(retry);
    g_assert_cmpint(llm_classify_error(413, "", NULL, NULL, &retry), ==, LLM_ERR_PAYLOAD_TOO_LARGE);
    g_assert_false(retry);
    g_assert_cmpint(llm_classify_error(400, "Too many images in request", NULL, NULL, &retry), ==,
                    LLM_ERR_MEDIA_LIMIT);
    g_assert_false(retry);
    g_assert_cmpint(
        llm_classify_error(500, "Blocked", "{\"error\":{\"code\":\"sensitive_words_detected\"}}",
                           NULL, &retry),
        ==, LLM_ERR_CONTENT_POLICY);
    g_assert_false(retry);
    g_assert_cmpint(llm_classify_error(503, "Upstream overloaded", NULL, NULL, &retry), ==,
                    LLM_ERR_SERVER);
    g_assert_true(retry);
    g_assert_cmpint(llm_classify_error(0, "Provider is temporarily unavailable", NULL, NULL, &retry),
                    ==, LLM_ERR_SERVER);
    g_assert_true(retry);
    g_assert_cmpint(llm_classify_error(404, "The model does not exist",
                                       "{\"error\":{\"code\":\"model_not_found\"}}", NULL, &retry),
                    ==, LLM_ERR_INVALID_REQUEST);
    g_assert_false(retry);
}

static void sub_brief_lenient(void) {
    ProtocolProfile *def = profile_new_default();
    profile_set_command_enabled(def, "report", false);

    // &report inside a &sub brief in lenient mode must NOT trigger "command unavailable"!
    const char *raw =
        "&status Spawning critic\n"
        "&sub critic role=review\n"
        "Inspect the landing page.\n"
        "&word_example arg\n"
        "&report status=done verdict=pass better=0 same=0 worse=0\n"
        "&end\n";
    Batch *b = protocol_parse_with_profile(raw, strlen(raw), COMPLETE, def);
    g_assert_null(b->issue);
    g_assert_cmpuint(b->blocks->len, ==, 2);
    Block *sub = b->blocks->pdata[1];
    g_assert_cmpstr(sub->name, ==, "sub");
    g_assert_nonnull(strstr(sub->body->str, "&report status=done"));
    g_assert_nonnull(strstr(sub->body->str, "&word_example arg"));
    batch_free(b);

    // Top-level disabled commands must still be rejected.
    const char *bad = "&report status=done\n&end\n";
    b = protocol_parse_with_profile(bad, strlen(bad), COMPLETE, def);
    g_assert_cmpstr(b->issue, ==, "parse");
    batch_free(b);
    profile_free(def);
}

static gpointer push_queue_after_delay(gpointer data) {
    Agent *a = data;
    g_usleep(80000);
    agent_queue_push(a, "Interrupt now!");
    return NULL;
}

static void steering_queue(void) {
    g_autofree char *dir = g_dir_make_tmp("colosseum-queue-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *old_xdg = g_strdup(g_getenv("XDG_CONFIG_HOME"));
    g_setenv("XDG_CONFIG_HOME", dir, TRUE);
    Session s;
    g_assert_true(session_open(&s, dir, ":memory:"));
    ColoConfig *cfg = config_load();
    Agent *a = agent_new(&s, cfg, NULL);

    g_assert_cmpuint(agent_queue_len(a), ==, 0);
    agent_queue_push(a, "first");
    agent_queue_push(a, "second");
    g_assert_cmpuint(agent_queue_len(a), ==, 2);
    g_autofree char *peek = agent_queue_peek_first(a);
    g_assert_cmpstr(peek, ==, "first");
    g_autofree char *p1 = agent_queue_pop_first(a);
    g_assert_cmpstr(p1, ==, "first");
    g_autofree char *p2 = agent_queue_pop_last(a);
    g_assert_cmpstr(p2, ==, "second");
    g_assert_cmpuint(agent_queue_len(a), ==, 0);

    // Arm a long timer and confirm agent_queue_push immediately wakes blocked &wait!
    const char *kind = NULL;
    Block t_blk = {.name = "timer", .argument = "10 slow", .body = g_string_new("")};
    g_autofree char *tr = agent_exec_runtime_command(a, &t_blk, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");

    GThread *pusher = g_thread_new("q-push", push_queue_after_delay, a);
    gint64 t0 = g_get_monotonic_time();
    Block w_blk = {.name = "wait", .argument = "t=5", .body = g_string_new("")};
    g_autofree char *wr = agent_exec_runtime_command(a, &w_blk, NULL, &kind);
    gint64 elapsed_us = g_get_monotonic_time() - t0;
    g_thread_join(pusher);

    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(wr, "interrupted by incoming user message"));
    g_assert_cmpint(elapsed_us, <, 1500000);
    g_assert_cmpuint(agent_queue_len(a), ==, 1);
    agent_queue_clear(a);
    g_assert_cmpuint(agent_queue_len(a), ==, 0);

    g_string_free(t_blk.body, true);
    g_string_free(w_blk.body, true);
    agent_free(a);
    config_free(cfg);
    session_close(&s);
    rmdir(dir);
}

static void compact_summary_validation(void) {
    const char *full_summary =
        "## State\nImplement user login and session refresh.\n"
        "## Decisions\nUse HS256 JWT with short expiry.\n"
        "## Code map\nsrc/auth.c handles verification and signing.\n"
        "## Facts\nAll 12 unit tests pass on Linux gcc-13.\n"
        "## Dead ends\nOpaque cookie tokens rejected by mobile client.\n"
        "## In flight\nAdd refresh rotation test in tests/core.c.\n"
        "## Open questions\nConfirm token TTL with product team.\n";

    // Protocol chatter around a plain-Markdown summary is dropped: extraction starts at the
    // first recognized section heading and stops before trailing & commands.
    g_autofree char *wrapped =
        g_strdup_printf("&memo\nReady.\n%s&end\n", full_summary);
    g_autofree char *ext1 = agent_extract_compact_summary(wrapped);
    g_assert_nonnull(ext1);
    g_assert_nonnull(strstr(ext1, "src/auth.c"));
    g_assert_null(strstr(ext1, "&memo"));
    g_assert_null(strstr(ext1, "&end"));

    // A fenced reply is unwrapped.
    g_autofree char *fenced = g_strdup_printf("```markdown\n%s```\n", full_summary);
    g_autofree char *ext2 = agent_extract_compact_summary(fenced);
    g_assert_nonnull(ext2);
    g_assert_nonnull(strstr(ext2, "## Facts"));

    // Raw Markdown 7-section reply extracts cleanly too.
    g_autofree char *ext3 = agent_extract_compact_summary(full_summary);
    g_assert_nonnull(ext3);

    g_autofree char *missing = NULL;
    int words = 0;
    g_assert_true(agent_validate_compact_summary(ext1, 20, &missing, &words));
    g_assert_null(missing);
    g_assert_cmpint(words, >=, 40);

    const char *partial = "## State\nShort summary.\n## Facts\nBuilds ok.\n";
    g_assert_false(agent_validate_compact_summary(partial, 5, &missing, &words));
    g_assert_nonnull(missing);
    g_assert_nonnull(strstr(missing, "Decisions"));
    g_assert_nonnull(strstr(missing, "Code map"));
    g_assert_nonnull(strstr(missing, "In flight"));
}

typedef struct {
    int status;
    char *content;
} MockReply;

typedef struct {
    test_sock_t listen_fd;
    int port;
    volatile gint stop;
    GThread *thread;
    GMutex lock;
    GPtrArray *replies;  // MockReply*
    guint reply_idx;
    GPtrArray *requests; // char* JSON bodies
} MockSseServer;

static char *make_sse_chunk(const char *content) {
    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "choices");
    json_builder_begin_array(b);
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "delta");
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "content");
    json_builder_add_string_value(b, content ? content : "");
    json_builder_end_object(b);
    json_builder_set_member_name(b, "finish_reason");
    json_builder_add_string_value(b, "stop");
    json_builder_end_object(b);
    json_builder_end_array(b);
    json_builder_set_member_name(b, "usage");
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "prompt_tokens");
    json_builder_add_int_value(b, 200);
    json_builder_set_member_name(b, "completion_tokens");
    json_builder_add_int_value(b, 80);
    json_builder_end_object(b);
    json_builder_end_object(b);
    JsonNode *root = json_builder_get_root(b);
    g_autofree char *json = json_to_string(root, FALSE);
    json_node_unref(root);
    g_object_unref(b);
    return g_strdup_printf("data: %s\n\ndata: [DONE]\n\n", json);
}

static gpointer mock_sse_thread(gpointer data) {
    MockSseServer *srv = data;
    while (!g_atomic_int_get(&srv->stop)) {
        struct pollfd pfd = {.fd = srv->listen_fd, .events = TEST_POLLIN};
        int pr = test_sock_poll(&pfd, 1, 50);
        if (pr <= 0) {
            continue;
        }
        test_sock_t cfd = accept(srv->listen_fd, NULL, NULL);
        if (cfd == TEST_INVALID_SOCK) {
            continue;
        }
        GString *req = g_string_new(NULL);
        size_t hdr_end = 0;
        size_t content_len = 0;
        char buf[4096];
        for (;;) {
            ssize_t n = test_sock_read(cfd, buf, sizeof buf);
            if (n <= 0) {
                break;
            }
            g_string_append_len(req, buf, n);
            if (!hdr_end) {
                char *sep = strstr(req->str, "\r\n\r\n");
                if (sep) {
                    hdr_end = (size_t)(sep - req->str) + 4;
                    g_autofree char *hdr = g_ascii_strdown(req->str, (gssize)hdr_end);
                    char *cl = strstr(hdr, "content-length:");
                    if (cl) {
                        content_len = (size_t)strtoull(cl + 15, NULL, 10);
                    }
                    if (strstr(hdr, "expect: 100-continue")) {
                        ssize_t u_ = test_sock_write(cfd, "HTTP/1.1 100 Continue\r\n\r\n", 25);
                        (void)u_;
                    }
                }
            }
            if (hdr_end && req->len >= hdr_end + content_len) {
                break;
            }
        }
        const char *line_end = strstr(req->str, "\r\n");
        const char *models_at = strstr(req->str, "/models");
        if (models_at && (!line_end || models_at < line_end)) {
            const char *nf = "HTTP/1.1 404 Not Found\r\nContent-Type: application/json\r\n"
                             "Content-Length: 2\r\nConnection: close\r\n\r\n{}";
            ssize_t u_ = test_sock_write(cfd, nf, strlen(nf));
            (void)u_;
            test_sock_close(cfd);
            g_string_free(req, true);
            continue;
        }
        const char *json_body = (hdr_end && req->len >= hdr_end) ? req->str + hdr_end : "";

        g_mutex_lock(&srv->lock);
        g_ptr_array_add(srv->requests, g_strdup(json_body));
        MockReply *rep = srv->reply_idx < srv->replies->len
                             ? srv->replies->pdata[srv->reply_idx++]
                             : NULL;
        g_mutex_unlock(&srv->lock);

        g_autofree char *http = NULL;
        if (!rep || rep->status != 200) {
            int code = rep ? rep->status : 400;
            const char *msg = (rep && rep->content) ? rep->content : "mock error";
            g_autofree char *err_body =
                g_strdup_printf("{\"error\":{\"message\":\"%s\"}}", msg);
            http = g_strdup_printf(
                "HTTP/1.1 %d Bad Request\r\nContent-Type: application/json\r\n"
                "Connection: close\r\nContent-Length: %zu\r\n\r\n%s",
                code, strlen(err_body), err_body);
        } else {
            g_autofree char *sse = make_sse_chunk(rep->content);
            http = g_strdup_printf(
                "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                "Connection: close\r\nContent-Length: %zu\r\n\r\n%s",
                strlen(sse), sse);
        }
        size_t sent = 0;
        size_t total = strlen(http);
        while (sent < total) {
            ssize_t w = test_sock_write(cfd, http + sent, total - sent);
            if (w <= 0) {
                break;
            }
            sent += (size_t)w;
        }
        test_sock_close(cfd);
        g_string_free(req, true);
    }
    return NULL;
}

static void assert_strict_alternation_json(const char *json_body) {
    g_autoptr(JsonParser) parser = json_parser_new();
    g_assert_true(json_parser_load_from_data(parser, json_body, -1, NULL));
    JsonObject *root = json_node_get_object(json_parser_get_root(parser));
    JsonArray *msgs = json_object_get_array_member(root, "messages");
    g_assert_nonnull(msgs);
    const char *prev_role = NULL;
    guint len = json_array_get_length(msgs);
    g_assert_cmpuint(len, >=, 2);
    for (guint i = 0; i < len; i++) {
        JsonObject *m = json_array_get_object_element(msgs, i);
        const char *role = json_object_get_string_member(m, "role");
        if (prev_role && !g_str_equal(prev_role, "system")) {
            g_assert_cmpstr(prev_role, !=, role);
        }
        prev_role = role;
    }
    g_assert_cmpstr(prev_role, ==, "user");
}

static void compact_llm_spec(void) {
    test_sock_t fd = socket(AF_INET, SOCK_STREAM, 0);
    g_assert_true(fd != TEST_INVALID_SOCK);
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof opt);
    struct sockaddr_in addr = {.sin_family = AF_INET,
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                               .sin_port = 0};
    g_assert_cmpint(bind(fd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    socklen_t alen = sizeof addr;
    g_assert_cmpint(getsockname(fd, (struct sockaddr *)&addr, &alen), ==, 0);
    g_assert_cmpint(listen(fd, 8), ==, 0);

    MockSseServer srv = {.listen_fd = fd,
                         .port = ntohs(addr.sin_port),
                         .replies = g_ptr_array_new(),
                         .requests = g_ptr_array_new_with_free_func(g_free)};
    g_mutex_init(&srv.lock);

    const char *valid_ho =
        "## State\nBuild feature X for user session; initial file inspected and skill loaded.\n"
        "## Decisions\nKeep plain-text & protocol with append-only epochs for high KV cache.\n"
        "## Code map\nfile note.txt read into registry; helper functions in src/agent.c.\n"
        "## Facts\nAll tests pass; verified local file note.txt exists in workspace.\n"
        "## Dead ends\nNone so far; earlier draft summary missed sections and was retried.\n"
        "## In flight\nContinue editing note.txt after re-reading it with &read.\n"
        "## Open questions\nNone pending.\n";
    const char *sep_md =
        "## State\nContinued epoch 2 summary for overflow recovery and merged facts.\n"
        "## Decisions\nStateless separate §8.10 summarizer preserves strict epoch structure.\n"
        "## Code map\nnote.txt tracked in workspace; design-review skill loaded previously.\n"
        "## Facts\nLoopback test mock confirmed previous summary included cleanly.\n"
        "## Dead ends\nSimulated context overflow and HTTP 400 Phase-1 failure handled.\n"
        "## In flight\nProceed directly with next user-requested change after reading note.txt.\n"
        "## Open questions\nNone.\n";

    MockReply r1 = {200, "## State\nOnly state section here.\n"};
    MockReply r2 = {200, (char *)valid_ho};
    MockReply r3 = {200, (char *)sep_md};
    MockReply r4 = {400, "phase 1 intentionally rejected"};
    MockReply r5 = {200, (char *)sep_md};
    g_ptr_array_add(srv.replies, &r1);
    g_ptr_array_add(srv.replies, &r2);
    g_ptr_array_add(srv.replies, &r3);
    g_ptr_array_add(srv.replies, &r4);
    g_ptr_array_add(srv.replies, &r5);

    g_autofree char *dir = g_dir_make_tmp("colosseum-compact-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *note_path = g_build_filename(dir, "note.txt", NULL);
    g_assert_true(g_file_set_contents(note_path, "hello\nworld\n", -1, NULL));

    g_autofree char *old_xdg = g_strdup(g_getenv("XDG_CONFIG_HOME"));
    g_setenv("XDG_CONFIG_HOME", dir, TRUE);

    srv.thread = g_thread_new("mock-sse", mock_sse_thread, &srv);

    Session s;
    g_assert_true(session_open(&s, dir, ":memory:"));
    ColoConfig *cfg = config_load();
    Agent *a = agent_new(&s, cfg, NULL);
    a->epoch_started = true;
    g_ptr_array_add(a->user_requests, g_strdup("Implement feature X"));
    // Populate registry + skills + offline subagent + timer before connecting mock provider
    // so the subagent does not spawn a concurrent HTTP thread racing srv.replies.
    const char *tk = NULL;
    Block rb = {.name = "read", .argument = "note.txt", .body = g_string_new("")};
    g_autofree char *rr = agent_exec_runtime_command(a, &rb, NULL, &tk);
    g_string_free(rb.body, true);
    Block sk = {.name = "skill", .argument = "design-review", .body = g_string_new("")};
    g_autofree char *sr = agent_exec_runtime_command(a, &sk, NULL, &tk);
    g_string_free(sk.body, true);
    Block sb = {.name = "sub", .argument = "worker role=work", .body = g_string_new("Check note")};
    g_autofree char *sbr = agent_exec_runtime_command(a, &sb, NULL, &tk);
    g_string_free(sb.body, true);
    Block tb = {.name = "timer", .argument = "60 check", .body = g_string_new("")};
    g_autofree char *tbr = agent_exec_runtime_command(a, &tb, NULL, &tk);
    g_string_free(tb.body, true);

    g_autofree char *url = g_strdup_printf("http://127.0.0.1:%d/v1", srv.port);
    ProviderConfig *p = config_upsert_provider(cfg, "mock", "Mock", url, "sk-test", "test-model");
    config_select_provider(cfg, p->id);

    // End history with a user message to prove §compact merges cleanly without duplicate user role.
    g_ptr_array_add(a->history, llm_message_new("user", "§user\nImplement feature X"));
    g_ptr_array_add(a->history, llm_message_new("assistant", "&read note.txt\n&end"));
    g_ptr_array_add(a->history, llm_message_new("user", "§out read note.txt lines=1-2/2\n1\thello"));

    // 1. Phase 1 warm-cache compaction (reply 1 missing sections -> §err compact retry -> reply 2).
    g_autofree char *sum1 = NULL;
    g_assert_true(agent_compact(a, "manual", NULL, &sum1));
    g_assert_nonnull(sum1);
    g_assert_nonnull(strstr(sum1, "LLM summary"));
    g_assert_cmpint(a->stats.epoch, ==, 2);
    g_assert_nonnull(a->last_compact_summary);

    g_mutex_lock(&srv.lock);
    g_assert_cmpuint(srv.requests->len, ==, 2);
    const char *req1 = srv.requests->pdata[0];
    const char *req2 = srv.requests->pdata[1];
    g_mutex_unlock(&srv.lock);
    assert_strict_alternation_json(req1);
    assert_strict_alternation_json(req2);
    g_assert_nonnull(strstr(req1, "compact"));
    g_assert_nonnull(strstr(req2, "compact:"));

    // Verify new epoch §compact structure & strict role alternation in a->history.
    bool saw_compact = false;
    const char *prev_r = NULL;
    for (guint i = 0; i < a->history->len; i++) {
        const LlmMessage *m = a->history->pdata[i];
        if (prev_r && !g_str_equal(prev_r, "system")) {
            g_assert_cmpstr(prev_r, !=, m->role);
        }
        prev_r = m->role;
        if (strstr(m->content, "§compact epoch=2 reason=manual")) {
            saw_compact = true;
            g_assert_nonnull(strstr(m->content, "## A. User requests"));
            g_assert_nonnull(strstr(m->content, "## D. Agents"));
            g_assert_nonnull(strstr(m->content, "worker(role=work"));
            g_assert_nonnull(strstr(m->content, "design-review"));
            g_assert_nonnull(strstr(m->content, "## E. Workspace"));
            g_assert_nonnull(strstr(m->content, "note.txt (hash "));
            g_assert_nonnull(strstr(m->content, "## G. Compact summary from the previous context"));
            g_assert_nonnull(strstr(m->content, "## I. Continue"));
        }
    }
    g_assert_true(saw_compact);

    // Check compact note persisted in SQLite includes both summary header and body.
    g_autoptr(GPtrArray) chat = session_chat(&s, 20);
    bool saw_compact_ev = false;
    for (guint i = 0; i < chat->len; i++) {
        const Event *ev = chat->pdata[i];
        if (g_str_equal(ev->kind, "compact") && strstr(ev->body, "## State") &&
            strstr(ev->body, "LLM summary")) {
            saw_compact_ev = true;
        }
    }
    g_assert_true(saw_compact_ev);

    // 2. Spec §8.10 Separate Compact (overflow triggers stateless summarizer + previous summary).
    g_autofree char *sum2 = NULL;
    g_assert_true(agent_compact(a, "overflow", NULL, &sum2));
    g_assert_nonnull(strstr(sum2, "separate summary"));
    g_assert_cmpint(a->stats.epoch, ==, 3);

    g_mutex_lock(&srv.lock);
    g_assert_cmpuint(srv.requests->len, ==, 3);
    const char *req3 = srv.requests->pdata[2];
    g_mutex_unlock(&srv.lock);
    g_assert_nonnull(strstr(req3, "You summarize a coding-agent session"));
    g_assert_nonnull(strstr(req3, "Previous compact summary"));

    // 3. Phase 1 error (HTTP 400) -> falls back to §8.10 separate compact, NOT mechanical.
    g_autofree char *sum3 = NULL;
    g_assert_true(agent_compact(a, "manual", NULL, &sum3));
    g_assert_nonnull(strstr(sum3, "separate summary"));
    g_assert_cmpint(a->stats.epoch, ==, 4);

    g_atomic_int_set(&srv.stop, 1);
    g_thread_join(srv.thread);
    test_sock_close(fd);
    g_ptr_array_unref(srv.replies);
    g_ptr_array_unref(srv.requests);
    g_mutex_clear(&srv.lock);

    agent_free(a);
    config_free(cfg);
    session_close(&s);
    unlink(note_path);
    g_autofree char *col_dir = g_build_filename(dir, ".colosseum", NULL);
    rmdir(col_dir);
    if (old_xdg) {
        g_setenv("XDG_CONFIG_HOME", old_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
    rmdir(dir);
}

static void swarm_snapshots(void) {
    g_autofree char *dir = g_dir_make_tmp("colosseum-subsnap-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *old_xdg = g_strdup(g_getenv("XDG_CONFIG_HOME"));
    g_setenv("XDG_CONFIG_HOME", dir, TRUE);
    Session s;
    g_assert_true(session_open(&s, dir, ":memory:"));
    ColoConfig *cfg = config_load();
    Agent *a = agent_new(&s, cfg, NULL);

    const char *kind = NULL;
    Block sb = {.name = "sub",
                .argument = "ui-worker role=work owns=tui/**",
                .body = g_string_new("Refactor sidebar view")};
    g_autofree char *sr = agent_exec_runtime_command(a, &sb, NULL, &kind);
    g_string_free(sb.body, true);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(sr, "started"));

    g_autoptr(GPtrArray) snaps1 = agent_snapshot_subagents(a);
    g_assert_cmpuint(snaps1->len, ==, 1);
    const SubAgentSnapshot *snap1 = snaps1->pdata[0];
    g_assert_cmpstr(snap1->name, ==, "ui-worker");
    g_assert_cmpstr(snap1->role, ==, "work");
    g_assert_cmpstr(snap1->owns_csv, ==, "tui/**");
    g_assert_cmpstr(snap1->brief, ==, "Refactor sidebar view");
    g_assert_cmpint(snap1->state, ==, SUB_STATE_IDLE);

    g_autofree char *stop_msg = NULL;
    g_assert_true(agent_stop_subagent(a, "ui-worker", &stop_msg));
    g_assert_nonnull(stop_msg);

    g_autoptr(GPtrArray) snaps2 = agent_snapshot_subagents(a);
    g_assert_cmpuint(snaps2->len, ==, 1);
    const SubAgentSnapshot *snap2 = snaps2->pdata[0];
    g_assert_cmpstr(snap2->name, ==, "ui-worker");
    g_assert_cmpint(snap2->state, ==, SUB_STATE_FREED);

    agent_free(a);
    config_free(cfg);
    session_close(&s);
    rmdir(dir);
}

static void swarm_empty_report_nudge(void) {
    test_sock_t fd = socket(AF_INET, SOCK_STREAM, 0);
    g_assert_true(fd != TEST_INVALID_SOCK);
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof opt);
    struct sockaddr_in addr = {.sin_family = AF_INET,
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                               .sin_port = 0};
    g_assert_cmpint(bind(fd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    socklen_t alen = sizeof addr;
    g_assert_cmpint(getsockname(fd, (struct sockaddr *)&addr, &alen), ==, 0);
    g_assert_cmpint(listen(fd, 8), ==, 0);

    MockSseServer srv = {.listen_fd = fd,
                         .port = ntohs(addr.sin_port),
                         .replies = g_ptr_array_new(),
                         .requests = g_ptr_array_new_with_free_func(g_free)};
    g_mutex_init(&srv.lock);

    MockReply r1 = {200, "&report status=done verdict=pass\n&end\n"};
    MockReply r2 = {200, "&report status=done verdict=pass\n"
                         "Full review findings: 0 critical, 1 minor.\n&end\n"};
    MockReply r3 = {200, "&report status=done verdict=pass\n"
                         "Follow-up acknowledgement.\n&end\n"};
    g_ptr_array_add(srv.replies, &r1);
    g_ptr_array_add(srv.replies, &r2);
    g_ptr_array_add(srv.replies, &r3);

    g_autofree char *dir = g_dir_make_tmp("colosseum-repnudge-XXXXXX", NULL);
    g_assert_nonnull(dir);
    srv.thread = g_thread_new("mock-sse-sub", mock_sse_thread, &srv);

    Session s;
    g_assert_true(session_open(&s, dir, ":memory:"));
    ColoConfig *cfg = config_load();
    g_autofree char *url = g_strdup_printf("http://127.0.0.1:%d/v1", srv.port);
    ProviderConfig *p = config_upsert_provider(cfg, "mock", "Mock", url, "sk-test", "test-model");
    config_select_provider(cfg, p->id);
    Agent *a = agent_new(&s, cfg, NULL);

    const char *kind = NULL;
    Block sb = {.name = "sub",
                .argument = "critic role=review",
                .body = g_string_new("Review workspace carefully.")};
    g_autofree char *sr = agent_exec_runtime_command(a, &sb, NULL, &kind);
    g_string_free(sb.body, true);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(sr, "round=1"));

    Block wb = {.name = "wait", .argument = "t=5", .body = g_string_new("")};
    g_autofree char *wr = agent_exec_runtime_command(a, &wb, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(wr, "Full review findings"));
    g_assert_nonnull(strstr(wr, "report=.colosseum/reports/critic-1.md"));

    // Reply 1 had empty &report -> Reply 2 received §err empty-report nudge!
    g_mutex_lock(&srv.lock);
    g_assert_cmpuint(srv.requests->len, ==, 2);
    g_assert_nonnull(strstr(srv.requests->pdata[1], "empty-report"));
    g_mutex_unlock(&srv.lock);

    g_autofree char *rep1 = g_build_filename(dir, ".colosseum", "reports", "critic-1.md", NULL);
    g_autofree char *c1 = NULL;
    g_assert_true(g_file_get_contents(rep1, &c1, NULL, NULL));
    g_assert_nonnull(strstr(c1, "Full review findings"));

    // Send &submsg follow-up -> must save critic-1-2.md without overwriting critic-1.md!
    Block mb = {.name = "submsg",
                .argument = "critic",
                .body = g_string_new("Confirm your summary.")};
    g_autofree char *mr = agent_exec_runtime_command(a, &mb, NULL, &kind);
    g_string_free(mb.body, true);
    g_assert_cmpstr(kind, ==, "out");

    g_autofree char *wr2 = agent_exec_runtime_command(a, &wb, NULL, &kind);
    g_string_free(wb.body, true);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(wr2, "Follow-up acknowledgement"));
    g_assert_nonnull(strstr(wr2, "report=.colosseum/reports/critic-1-2.md"));

    g_autofree char *c1_after = NULL;
    g_assert_true(g_file_get_contents(rep1, &c1_after, NULL, NULL));
    g_assert_nonnull(strstr(c1_after, "Full review findings"));

    g_autofree char *rep2 = g_build_filename(dir, ".colosseum", "reports", "critic-1-2.md", NULL);
    g_autofree char *c2 = NULL;
    g_assert_true(g_file_get_contents(rep2, &c2, NULL, NULL));
    g_assert_nonnull(strstr(c2, "Follow-up acknowledgement"));

    g_atomic_int_set(&srv.stop, 1);
    g_thread_join(srv.thread);
    test_sock_close(fd);
    g_ptr_array_unref(srv.replies);
    g_ptr_array_unref(srv.requests);
    g_mutex_clear(&srv.lock);

    agent_free(a);
    config_free(cfg);
    session_close(&s);
    unlink(rep1);
    unlink(rep2);
    g_autofree char *rep_dir = g_build_filename(dir, ".colosseum", "reports", NULL);
    rmdir(rep_dir);
    g_autofree char *col_dir = g_build_filename(dir, ".colosseum", NULL);
    rmdir(col_dir);
    rmdir(dir);
}

static void gladius_config_and_profile(void) {
    g_autofree char *dir = g_dir_make_tmp("colosseum-gcfg-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *old_xdg = g_strdup(g_getenv("XDG_CONFIG_HOME"));
    g_setenv("XDG_CONFIG_HOME", dir, TRUE);

    ColoConfig *cfg = config_load();
    ProviderConfig *p = config_upsert_gladius(cfg, "gladius", "Gladius", "", "", "frontier",
                                              "/opt/bin/gladius", "acct-2", true);
    g_assert_nonnull(p);
    g_assert_true(config_select_provider(cfg, p->id));
    g_assert_true(config_is_gladius(cfg));
    g_assert_true(config_is_connected(cfg));
    g_assert_true(cfg->gladius_auto_start);
    g_assert_cmpstr(cfg->gladius_bin, ==, "/opt/bin/gladius");
    g_assert_cmpstr(cfg->gladius_account, ==, "acct-2");
    g_assert_cmpstr(cfg->model, ==, "frontier");

    // Per-role model slots & one-shot prepared chat protection!
    g_autofree char *rerr = NULL;
    g_assert_false(config_set_slot_model(cfg, MODEL_SLOT_WORK,
                                         "prepared:11111111-2222-3333-4444-555555555555:a", &rerr));
    g_assert_nonnull(rerr);
    g_clear_pointer(&rerr, g_free);
    g_assert_false(config_set_slot_model(cfg, MODEL_SLOT_TITLE, "frontier", &rerr));
    g_assert_nonnull(rerr);
    g_clear_pointer(&rerr, g_free);

    g_assert_true(config_set_slot_model(cfg, MODEL_SLOT_EXPLORE, "gemini-3.8-flash-high", &rerr));
    g_assert_true(config_set_slot_model(cfg, MODEL_SLOT_WORK, "battle:a", &rerr));
    g_assert_true(config_set_slot_model(cfg, MODEL_SLOT_REVIEW, "frontier", &rerr));
    g_assert_true(config_set_slot_model(cfg, MODEL_SLOT_TITLE, "max", &rerr));

    // One-shot prepared chat on Main rolls over to `frontier` once claimed!
    g_assert_true(config_set_slot_model(cfg, MODEL_SLOT_MAIN,
                                        "prepared:11111111-2222-3333-4444-555555555555:a", &rerr));
    g_assert_true(config_is_oneshot_prepared(cfg->model));
    g_assert_true(config_consume_oneshot_prepared(cfg, "11111111-2222-3333-4444-555555555555"));
    g_assert_cmpstr(cfg->model, ==, "frontier");

    // Gladius must force &memo even when cfg->memo_protocol is false,
    // and disable the vision pack by default.
    cfg->memo_protocol = false;
    ProtocolProfile *prof = agent_default_profile(cfg);
    g_assert_cmpint(prof->memo, ==, MEMO_REQUIRED);
    g_assert_cmpint(prof->vision, ==, VISION_NONE);
    PackInfo *vpk = profile_find_pack(prof, "vision");
    g_assert_nonnull(vpk);
    g_assert_false(vpk->enabled);
    profile_free(prof);

    g_autoptr(GError) err = NULL;
    g_assert_true(config_save(cfg, &err));
    g_assert_no_error(err);
    config_free(cfg);

    ColoConfig *reloaded = config_load();
    g_assert_true(config_is_gladius(reloaded));
    g_assert_true(config_is_connected(reloaded));
    g_assert_true(reloaded->gladius_auto_start);
    g_assert_cmpstr(reloaded->gladius_bin, ==, "/opt/bin/gladius");
    g_assert_cmpstr(reloaded->gladius_account, ==, "acct-2");
    g_assert_cmpstr(reloaded->model, ==, "frontier");
    g_assert_cmpstr(reloaded->model_explore, ==, "gemini-3.8-flash-high");
    g_assert_cmpstr(reloaded->model_work, ==, "battle:a");
    g_assert_cmpstr(reloaded->model_review, ==, "frontier");
    g_assert_cmpstr(reloaded->model_title, ==, "max");

    // OpenAI providers ALSO support all 4 per-role model overrides!
    Session s;
    g_assert_true(session_open(&s, dir, ":memory:"));
    Agent *a = agent_new(&s, reloaded, NULL);
    g_assert_cmpint(a->profile->memo, ==, MEMO_REQUIRED);
    g_assert_cmpint(a->profile->vision, ==, VISION_NONE);
    ProviderConfig *op =
        config_upsert_provider(reloaded, "oai", "OpenAI", "http://127.0.0.1:9/v1", "sk", "gpt-5");
    g_assert_true(config_select_provider(reloaded, op->id));
    g_assert_true(config_set_slot_model(reloaded, MODEL_SLOT_EXPLORE, "gpt-5-mini", &rerr));
    g_assert_true(config_set_slot_model(reloaded, MODEL_SLOT_TITLE, "gpt-5-nano", &rerr));
    g_assert_cmpstr(reloaded->model_explore, ==, "gpt-5-mini");
    g_assert_cmpstr(reloaded->model_title, ==, "gpt-5-nano");
    g_assert_true(config_set_slot_model(reloaded, MODEL_SLOT_EXPLORE, "inherit", &rerr));
    g_assert_cmpstr(reloaded->model_explore, ==, "");
    agent_sync_profile(a);
    g_assert_cmpint(a->profile->memo, ==, MEMO_OFF);
    g_assert_cmpint(a->profile->vision, ==, VISION_NATIVE);
    // Switching back to Gladius disables vision again; explicit re-enable persists while on Gladius.
    g_assert_true(config_select_provider(reloaded, "gladius"));
    agent_sync_profile(a);
    g_assert_cmpint(a->profile->vision, ==, VISION_NONE);
    g_assert_true(profile_set_pack_enabled(a->profile, "vision", true));
    agent_sync_profile(a);
    g_assert_cmpint(a->profile->vision, ==, VISION_NATIVE);

    agent_free(a);
    session_close(&s);
    config_free(reloaded);

    // GLib caches g_get_user_config_dir(), so config_save() may not have used `dir`.
    g_autofree char *cfg_file = config_path();
    unlink(cfg_file);
    rmdir(dir);
    if (old_xdg) {
        g_setenv("XDG_CONFIG_HOME", old_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
}

static void gladius_prompt_and_errors(void) {
    GPtrArray *msgs = g_ptr_array_new_with_free_func(llm_message_free);
    g_ptr_array_add(msgs, llm_message_new("system", "SYS_RULES"));
    g_ptr_array_add(msgs, llm_message_new("user", "Primer Q"));
    g_ptr_array_add(msgs, llm_message_new("assistant", "&say Primer A\n&end"));
    g_ptr_array_add(msgs, llm_message_new("user", "Actual task"));

    g_autofree char *packed = gladius_pack_initial_prompt(msgs);
    g_assert_nonnull(packed);
    g_assert_nonnull(strstr(packed, "SYS_RULES"));
    g_assert_nonnull(strstr(packed, "Primer Q"));
    g_assert_nonnull(strstr(packed, "Primer A"));
    g_assert_nonnull(strstr(packed, "Actual task"));
    g_ptr_array_unref(msgs);

    bool retryable = true;
    g_assert_cmpint(gladius_classify_error_code("context_too_long", 400, false, &retryable), ==,
                    LLM_ERR_CONTEXT_OVERFLOW);
    g_assert_false(retryable);

    g_assert_cmpint(gladius_classify_error_code("quota_exhausted", 429, false, &retryable), ==,
                    LLM_ERR_QUOTA);
    g_assert_false(retryable);

    g_assert_cmpint(gladius_classify_error_code("rate_limited", 429, true, &retryable), ==,
                    LLM_ERR_RATE_LIMIT);
    g_assert_true(retryable);

    g_assert_cmpint(gladius_classify_error_code("auth_failed", 401, false, &retryable), ==,
                    LLM_ERR_AUTH);
    g_assert_false(retryable);

    g_assert_cmpint(gladius_classify_error_code("generation_unconfirmed", 502, false, &retryable),
                    ==, LLM_ERR_INVALID_REQUEST);
    g_assert_false(retryable);

    g_assert_cmpint(gladius_classify_error_code("captcha_required", 403, false, &retryable), ==,
                    LLM_ERR_INVALID_REQUEST);
    g_assert_false(retryable);

    g_assert_cmpint(gladius_classify_error_code("undo_limit", 409, false, &retryable), ==,
                    LLM_ERR_INVALID_REQUEST);
    g_assert_false(retryable);

    g_assert_cmpint(gladius_classify_error_code("browser_closed", 503, true, &retryable), ==,
                    LLM_ERR_SERVER);
    g_assert_true(retryable);
}

typedef struct {
    test_sock_t listen_fd;
    int port;
    volatile gint stop;
    GThread *thread;
    GMutex lock;
    int sessions_posts;
    int turns_posts;
    int undo_posts;
    int delete_calls;
    int recover_posts;
    char *last_main_req;
    char *last_recover_req;
    char *last_sub_req_model;
    char *last_title_req_model;
} MockGladiusServer;

static gpointer mock_gladius_thread(gpointer data) {
    MockGladiusServer *srv = data;
    while (!g_atomic_int_get(&srv->stop)) {
        struct pollfd pfd = {.fd = srv->listen_fd, .events = TEST_POLLIN};
        if (test_sock_poll(&pfd, 1, 50) <= 0) {
            continue;
        }
        test_sock_t cfd = accept(srv->listen_fd, NULL, NULL);
        if (cfd == TEST_INVALID_SOCK) {
            continue;
        }
        GString *request = g_string_new(NULL);
        char tmp[4096];
        size_t content_len = 0, header_end = 0;
        for (;;) {
            ssize_t n = test_sock_read(cfd, tmp, sizeof tmp);
            if (n <= 0) {
                break;
            }
            g_string_append_len(request, tmp, n);
            if (!header_end) {
                char *sep = strstr(request->str, "\r\n\r\n");
                if (sep) {
                    header_end = (size_t)(sep - request->str) + 4;
                    g_autofree char *hdr = g_ascii_strdown(request->str, (gssize)header_end);
                    char *cl = strstr(hdr, "content-length:");
                    content_len = cl ? (size_t)strtoull(cl + 15, NULL, 10) : 0;
                }
            }
            if (header_end && request->len >= header_end + content_len) {
                break;
            }
            if (!header_end && request->len > 256 * 1024) {
                break;
            }
        }
        if (request->len == 0) {
            g_string_free(request, true);
            test_sock_close(cfd);
            continue;
        }
        const char *buf = request->str;
        const char *eol = strstr(buf, "\r\n");
        g_autofree char *req_line = eol ? g_strndup(buf, (size_t)(eol - buf)) : g_strdup(buf);

        g_autofree char *resp = NULL;
        if (g_str_has_prefix(req_line, "GET /v1/health")) {
            const char *json = "{\"status\":\"ok\",\"nativeApi\":true,\"activeSessions\":0,"
                               "\"activeTurns\":0,\"pooledAccounts\":1}";
            resp = g_strdup_printf(
                "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n"
                "Connection: close\r\n\r\n%s",
                strlen(json), json);
        } else if (g_str_has_prefix(req_line, "GET /v1/models")) {
            const char *json =
                "{\"defaultModel\":\"gemini-3.8-flash-high\",\"prepared\":[{"
                "\"id\":\"prepared:11111111-2222-3333-4444-555555555555:a\","
                "\"sessionId\":\"11111111-2222-3333-4444-555555555555\","
                "\"channel\":\"a\",\"provider\":\"Anthropic\","
                "\"modelName\":\"claude-opus-4-6-thinking\",\"zebenchScore\":10.0,"
                "\"benchmarkKept\":true,\"accountId\":\"acct-1\",\"used\":false,"
                "\"sibling\":{\"channel\":\"b\",\"provider\":\"OpenAI\","
                "\"modelName\":\"gpt-5.4\",\"zebenchScore\":8.5}"
                "}],\"modes\":["
                "{\"id\":\"frontier\",\"name\":\"Frontier (auto)\",\"kind\":\"frontier\"},"
                "{\"id\":\"battle:a\",\"name\":\"Battle A\",\"kind\":\"battle\",\"channel\":\"a\"}"
                "],\"direct\":["
                "{\"id\":\"gemini-3.8-flash-high\",\"name\":\"gemini-3.8-flash-high\","
                "\"inputModalities\":[\"text\",\"image\"],\"free\":true}"
                "],\"stale\":false}";
            resp = g_strdup_printf(
                "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n"
                "Connection: close\r\n\r\n%s",
                strlen(json), json);
        } else if (g_str_has_prefix(req_line, "GET /v1/accounts")) {
            const char *json =
                "{\"accounts\":[{\"id\":\"acct-1\",\"label\":\"main\","
                "\"identity\":\"owner@example.test\",\"status\":\"active\","
                "\"authStatus\":\"authenticated\",\"enabled\":true,\"pooled\":true,"
                "\"hasGooglePassword\":true,\"quota\":{\"remainingPercent\":88.0},"
                "\"limits\":[]}]}";
            resp = g_strdup_printf(
                "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n"
                "Connection: close\r\n\r\n%s",
                strlen(json), json);
        } else if (g_str_has_prefix(req_line, "POST /v1/accounts/acct-1/recycle")) {
            bool is_dry = strstr(buf, "\"dryRun\":true") != NULL;
            bool is_confirm = strstr(buf, "\"confirm\":true") != NULL;
            if (is_dry) {
                const char *json =
                    "{\"id\":\"acct-1\",\"label\":\"main\",\"identity\":\"owner@example.test\","
                    "\"hasGooglePassword\":true,\"localSessions\":4,\"localPreparedLabels\":2,"
                    "\"remoteDelete\":\"Arena account and all of its chats\"}";
                resp = g_strdup_printf(
                    "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n"
                    "Connection: close\r\n\r\n%s",
                    strlen(json), json);
            } else if (is_confirm) {
                const char *json =
                    "{\"job\":{\"id\":\"job-rec-1\",\"status\":\"running\"},"
                    "\"accountId\":\"acct-1\",\"hasGooglePassword\":true}";
                resp = g_strdup_printf(
                    "HTTP/1.1 202 Accepted\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n"
                    "Connection: close\r\n\r\n%s",
                    strlen(json), json);
            } else {
                const char *json =
                    "{\"error\":{\"code\":\"confirmation_required\","
                    "\"message\":\"pass confirm: true\",\"retryable\":false}}";
                resp = g_strdup_printf(
                    "HTTP/1.1 400 Bad Request\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n"
                    "Connection: close\r\n\r\n%s",
                    strlen(json), json);
            }
        } else if (g_str_has_prefix(req_line, "POST /v1/sessions ")) {
            g_mutex_lock(&srv->lock);
            srv->sessions_posts++;
            bool is_title = strstr(buf, "\"autoDelete\":true") != NULL;
            bool is_sub = strstr(buf, "§parent") != NULL;
            if (is_title) {
                g_free(srv->last_title_req_model);
                srv->last_title_req_model = g_strdup(buf);
            } else if (is_sub) {
                g_free(srv->last_sub_req_model);
                srv->last_sub_req_model = g_strdup(buf);
            } else {
                g_free(srv->last_main_req);
                srv->last_main_req = g_strdup(buf);
            }
            g_mutex_unlock(&srv->lock);
            const char *sse =
                is_title
                    ? "event: session\ndata: {\"sessionId\":\"title-chat\",\"accountId\":\"acct-1\","
                      "\"mode\":\"direct\",\"model\":\"Max Router\"}\n\n"
                      "event: text\ndata: {\"text\":\"Workspace Inspection\"}\n\n"
                      "event: done\ndata: {\"finishReason\":\"stop\"}\n\n"
                    : (is_sub
                           ? "event: session\ndata: {\"sessionId\":\"22222222-3333-4444-5555-666666666666\","
                             "\"accountId\":\"acct-1\",\"mode\":\"direct\",\"model\":\"gemini-3.8-flash-high\"}\n\n"
                             "event: text\ndata: {\"text\":\"&memo\\nexploring workspace\\n&report status=done\\n"
                             "Found 0 issues in explore pass.\\n&end\\n\"}\n\n"
                             "event: done\ndata: {\"finishReason\":\"stop\"}\n\n"
                           : "event: status\ndata: {\"stage\":\"connecting\",\"message\":\"Warm browser\"}\n\n"
                             "event: session\ndata: {\"sessionId\":\"11111111-2222-3333-4444-555555555555\","
                             "\"accountId\":\"acct-1\",\"mode\":\"prepared\",\"channel\":\"a\","
                             "\"model\":\"claude-opus-4-6-thinking\",\"prepared\":true,"
                             "\"zebenchScore\":10.0}\n\n"
                             "event: reasoning\ndata: {\"text\":\"planning step\"}\n\n"
                             "event: text\ndata: {\"text\":\"&memo\\nchecking files\\n&ls\\n&end\\n\"}\n\n"
                             "event: done\ndata: {\"finishReason\":\"stop\","
                             "\"quota\":{\"remainingPercent\":92.0}}\n\n");
            resp = g_strdup_printf(
                "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nContent-Length: %zu\r\n"
                "Connection: close\r\n\r\n%s",
                strlen(sse), sse);
        } else if (strstr(req_line, "/recover ")) {
            g_mutex_lock(&srv->lock);
            srv->recover_posts++;
            g_free(srv->last_recover_req);
            srv->last_recover_req = g_strdup(buf);
            g_mutex_unlock(&srv->lock);
            const char *sse =
                "event: status\ndata: {\"phase\":\"recovering\",\"message\":\"Recovered\"}\n\n"
                "event: text\ndata: {\"text\":\"\\n&final RECOVERED_OK\\n&end\\n\"}\n\n"
                "event: done\ndata: {\"finishReason\":\"stop\",\"recovered\":true}\n\n";
            resp = g_strdup_printf(
                "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nContent-Length: %zu\r\n"
                "Connection: close\r\n\r\n%s",
                strlen(sse), sse);
        } else if (strstr(req_line, "/turns ")) {
            g_mutex_lock(&srv->lock);
            srv->turns_posts++;
            g_mutex_unlock(&srv->lock);
            bool is_sub_followup = strstr(req_line, "22222222-3333-4444-5555-666666666666") != NULL;
            bool is_drop_test = strstr(buf, "DROP_STREAM_TEST") != NULL;
            const char *sse =
                is_drop_test
                    ? "event: session\ndata: {\"sessionId\":\"11111111-2222-3333-4444-555555555555\","
                      "\"accountId\":\"acct-1\",\"mode\":\"prepared\",\"channel\":\"a\"}\n\n"
                      "event: text\ndata: {\"text\":\"&memo\\npartial before drop\"}\n\n"
                    : (is_sub_followup
                           ? "event: text\ndata: {\"text\":\"&memo\\nfollow-up done\\n&report status=done\\n"
                             "Follow-up confirmed on same Arena chat.\\n&end\\n\"}\n\n"
                             "event: done\ndata: {\"finishReason\":\"stop\"}\n\n"
                           : "event: text\ndata: {\"text\":\"discarded-bid-text\"}\n\n"
                             "event: reset\ndata: {\"reason\":\"bid_skipped\"}\n\n"
                             "event: text\ndata: {\"text\":\"&memo\\nchecked ok\\n&status Building game\\n"
                             "&todo\\n[~] Step one\\n[ ] Step two\\n&final\\nGLADIUS_OK\\n&end\\n\"}\n\n"
                             "event: done\ndata: {\"finishReason\":\"stop\","
                             "\"quota\":{\"remainingPercent\":91.0}}\n\n");
            resp = g_strdup_printf(
                "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nContent-Length: %zu\r\n"
                "Connection: close\r\n\r\n%s",
                strlen(sse), sse);
        } else if (g_str_has_prefix(req_line, "DELETE /v1/sessions/")) {
            g_mutex_lock(&srv->lock);
            srv->delete_calls++;
            g_mutex_unlock(&srv->lock);
            const char *json = "{\"deleted\":true}";
            resp = g_strdup_printf(
                "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n"
                "Connection: close\r\n\r\n%s",
                strlen(json), json);
        } else if (strstr(req_line, "/undo ")) {
            g_mutex_lock(&srv->lock);
            srv->undo_posts++;
            int uc = srv->undo_posts;
            g_mutex_unlock(&srv->lock);
            if (uc == 1) {
                const char *json = "{\"undone\":true,\"sessionId\":\"11111111-2222-3333-4444-555555555555\"}";
                resp = g_strdup_printf(
                    "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n"
                    "Connection: close\r\n\r\n%s",
                    strlen(json), json);
            } else {
                const char *json = "{\"error\":{\"code\":\"undo_limit\",\"message\":\"Only 1 undo allowed\",\"retryable\":false}}";
                resp = g_strdup_printf(
                    "HTTP/1.1 409 Conflict\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n"
                    "Connection: close\r\n\r\n%s",
                    strlen(json), json);
            }
        } else {
            const char *json = "{\"ok\":true}";
            resp = g_strdup_printf(
                "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n"
                "Connection: close\r\n\r\n%s",
                strlen(json), json);
        }
        ssize_t wr = test_sock_write(cfd, resp, strlen(resp));
        (void)wr;
        test_sock_close(cfd);
        g_string_free(request, true);
    }
    return NULL;
}

static void capture_live_todo_cb(const char *todo, void *ud) {
    char **slot = ud;
    g_free(*slot);
    *slot = g_strdup(todo);
}

static void gladius_native_http_and_undo(void) {
    test_sock_t fd = socket(AF_INET, SOCK_STREAM, 0);
    g_assert_true(fd != TEST_INVALID_SOCK);
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof opt);
    struct sockaddr_in addr = {.sin_family = AF_INET,
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                               .sin_port = 0};
    g_assert_cmpint(bind(fd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    socklen_t alen = sizeof addr;
    g_assert_cmpint(getsockname(fd, (struct sockaddr *)&addr, &alen), ==, 0);
    g_assert_cmpint(listen(fd, 8), ==, 0);

    g_autofree char *dir = g_dir_make_tmp("colosseum-gnative-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *old_xdg = g_strdup(g_getenv("XDG_CONFIG_HOME"));
    g_setenv("XDG_CONFIG_HOME", dir, TRUE);

    MockGladiusServer srv = {.listen_fd = fd, .port = ntohs(addr.sin_port)};
    g_mutex_init(&srv.lock);
    srv.thread = g_thread_new("mock-gladius", mock_gladius_thread, &srv);

    ColoConfig *cfg = config_load();
    g_autofree char *url = g_strdup_printf("http://127.0.0.1:%d", srv.port);
    ProviderConfig *p = config_upsert_gladius(cfg, "gladius", "Gladius", url, "tok123", "frontier",
                                              NULL, NULL, false);
    g_assert_true(config_select_provider(cfg, p->id));

    // 1. Fetch curated models (prepared + ZeBench + sibling + modes + direct)
    g_autoptr(GPtrArray) models = NULL;
    g_autofree char *warn = NULL;
    g_autofree char *err = NULL;
    g_assert_true(gladius_fetch_models(cfg, false, false, &models, &warn, &err));
    g_assert_nonnull(models);
    g_assert_cmpuint(models->len, ==, 4);
    const LlmModelInfo *prep = models->pdata[0];
    g_assert_cmpint(prep->kind, ==, LLM_MODEL_PREPARED);
    g_assert_cmpfloat(prep->zebench_score, ==, 10.0);
    g_assert_cmpstr(prep->channel, ==, "a");
    g_assert_cmpstr(prep->provider_name, ==, "Anthropic");
    g_assert_nonnull(prep->sibling_summary);
    g_assert_nonnull(strstr(prep->sibling_summary, "gpt-5.4"));
    const LlmModelInfo *direct = models->pdata[3];
    g_assert_cmpint(direct->kind, ==, LLM_MODEL_DIRECT);
    g_assert_true(direct->is_free);
    g_assert_nonnull(strstr(direct->capabilities, "image"));

    // 2. Run real agent loop against mock Gladius using one-shot `prepared:*` -> rolls over to `frontier`!
    g_assert_true(config_set_slot_model(cfg, MODEL_SLOT_MAIN,
                                        "prepared:11111111-2222-3333-4444-555555555555:a", NULL));
    g_assert_true(config_set_slot_model(cfg, MODEL_SLOT_EXPLORE, "gemini-3.8-flash-high", NULL));
    g_assert_true(config_set_slot_model(cfg, MODEL_SLOT_TITLE, "gemini-3.8-flash-high", NULL));

    Session s;
    g_assert_true(session_open(&s, dir, ":memory:"));
    Agent *a = agent_new(&s, cfg, NULL);
    g_assert_true(session_note(&s, "Inspect workspace"));
    g_autofree char *live_todo_seen = NULL;
    AgentCallbacks acb = {.on_todo_stream = capture_live_todo_cb, .userdata = &live_todo_seen};
    AgentOutcome out = agent_run_user(a, "Inspect workspace", &acb);
    g_assert_cmpint(out, ==, AGENT_DONE);
    g_assert_nonnull(live_todo_seen);
    g_assert_cmpstr(live_todo_seen, ==, "[~] Step one\n[ ] Step two");
    g_assert_cmpstr(a->gladius_session_id, ==, "11111111-2222-3333-4444-555555555555");
    g_assert_cmpstr(a->gladius_account_id, ==, "acct-1");
    g_assert_cmpstr(a->gladius_mode, ==, "prepared");
    g_assert_cmpstr(a->gladius_channel, ==, "a");
    g_assert_true(a->gladius_prepared);
    g_assert_cmpfloat(a->gladius_zebench_score, ==, 10.0);
    g_assert_cmpint(a->gladius_last_turn_steps, ==, 2);
    // One-shot prepared model automatically rolled to `frontier` so /new never reuses it!
    g_assert_cmpstr(cfg->model, ==, "frontier");
    g_assert_true(a->gladius_config_dirty);
    g_autofree char *last_say = session_latest(&s, "say");
    g_assert_cmpstr(last_say, ==, "GLADIUS_OK");

    // 2b. Gladius auto-title honors configured `model_title` + autoDelete without consuming prepared.
    g_autofree char *gen_title = agent_generate_title(cfg, "Inspect workspace", NULL);
    g_assert_cmpstr(gen_title, ==, "Workspace Inspection");
    g_mutex_lock(&srv.lock);
    g_assert_nonnull(srv.last_title_req_model);
    g_assert_nonnull(strstr(srv.last_title_req_model, "\"model\":\"gemini-3.8-flash-high\""));
    g_mutex_unlock(&srv.lock);

    // 2c. Gladius subagents: reject one-shot prepared:*, honor role model, stateful &submsg, delete on &subfree!
    const char *skind = NULL;
    Block bad_sub = {.name = "sub",
                     .argument = "bad role=work model=prepared:11111111-2222-3333-4444-555555555555:a",
                     .body = g_string_new("Try reusing prepared")};
    g_autofree char *bad_res = agent_exec_runtime_command(a, &bad_sub, NULL, &skind);
    g_string_free(bad_sub.body, true);
    g_assert_cmpstr(skind, ==, "err");
    g_assert_nonnull(strstr(bad_res, "single-session"));

    Block exp_sub = {.name = "sub",
                     .argument = "scout role=explore",
                     .body = g_string_new("Scan files")};
    g_autofree char *exp_res = agent_exec_runtime_command(a, &exp_sub, NULL, &skind);
    g_string_free(exp_sub.body, true);
    g_assert_cmpstr(skind, ==, "out");
    g_assert_nonnull(strstr(exp_res, "started"));

    Block wait_b = {.name = "wait", .argument = "t=5", .body = g_string_new("")};
    g_autofree char *wres1 = agent_exec_runtime_command(a, &wait_b, NULL, &skind);
    g_assert_cmpstr(skind, ==, "out");
    g_assert_nonnull(strstr(wres1, "Found 0 issues"));
    g_mutex_lock(&srv.lock);
    g_assert_nonnull(srv.last_sub_req_model);
    g_assert_nonnull(strstr(srv.last_sub_req_model, "\"model\":\"gemini-3.8-flash-high\""));
    g_mutex_unlock(&srv.lock);

    // Follow-up via &submsg continues the SAME Gladius Arena subagent session (/turns)!
    Block msg_b = {.name = "submsg", .argument = "scout", .body = g_string_new("Double check")};
    g_autofree char *mres = agent_exec_runtime_command(a, &msg_b, NULL, &skind);
    g_string_free(msg_b.body, true);
    g_assert_cmpstr(skind, ==, "out");
    g_autofree char *wres2 = agent_exec_runtime_command(a, &wait_b, NULL, &skind);
    g_string_free(wait_b.body, true);
    g_assert_cmpstr(skind, ==, "out");
    g_assert_nonnull(strstr(wres2, "Follow-up confirmed"));

    // &subfree deletes the temporary subagent Arena session remotely!
    Block free_b = {.name = "subfree", .argument = "scout", .body = g_string_new("")};
    g_autofree char *fres = agent_exec_runtime_command(a, &free_b, NULL, &skind);
    g_string_free(free_b.body, true);
    g_assert_cmpstr(skind, ==, "out");
    g_mutex_lock(&srv.lock);
    g_assert_cmpint(srv.delete_calls, >=, 1);
    g_mutex_unlock(&srv.lock);

    // 3. Test 1-message undo limits & pinned frontier protection
    // Multi-step (2 Arena turns) on pinned frontier requires /undo force!
    g_autofree char *umsg1 = NULL;
    g_assert_false(agent_undo_gladius_prepare(a, false, 0, &umsg1));
    g_assert_nonnull(umsg1);
    g_assert_nonnull(strstr(umsg1, "/undo force"));

    // Simulate a 1-step turn -> 1st undo succeeds remotely!
    a->gladius_last_turn_steps = 1;
    a->gladius_undone_once = false;
    g_autofree char *umsg2 = NULL;
    g_assert_true(agent_undo_gladius_prepare(a, false, 0, &umsg2));
    g_assert_true(a->gladius_undone_once);
    g_assert_cmpint(srv.undo_posts, ==, 1);

    // 2nd consecutive undo on pinned frontier without force is blocked!
    g_autofree char *umsg3 = NULL;
    g_assert_false(agent_undo_gladius_prepare(a, false, 0, &umsg3));
    g_assert_nonnull(strstr(umsg3, "/undo force"));

    // 2nd undo WITH force=true keeps pinned frontier and sets §undo notice!
    g_autofree char *umsg4 = NULL;
    g_assert_true(agent_undo_gladius_prepare(a, true, 0, &umsg4));
    g_assert_cmpstr(a->gladius_session_id, ==, "11111111-2222-3333-4444-555555555555");
    g_assert_nonnull(a->gladius_pending_notice);
    g_assert_nonnull(strstr(a->gladius_pending_notice, "§undo"));

    // agent_rebuild_from_session preserves live Gladius binding & pending notice!
    agent_rebuild_from_session(a);
    g_assert_cmpstr(a->gladius_session_id, ==, "11111111-2222-3333-4444-555555555555");
    g_assert_nonnull(a->gladius_pending_notice);

    // A stopped turn cannot be undone (not even with force): resend to replace it.
    a->gladius_stopped = true;
    g_autofree char *umsg_stop = NULL;
    g_assert_false(agent_undo_gladius_prepare(a, true, 0, &umsg_stop));
    g_assert_nonnull(umsg_stop);
    g_assert_nonnull(strstr(umsg_stop, "stopped"));
    a->gladius_stopped = false;

    // On direct mode (not prepared/battle), 2nd undo cleanly resets Arena session!
    a->gladius_prepared = false;
    g_free(a->gladius_mode);
    a->gladius_mode = g_strdup("direct");
    a->gladius_undone_once = true;
    g_autofree char *umsg5 = NULL;
    g_assert_true(agent_undo_gladius_prepare(a, false, 0, &umsg5));
    g_assert_null(a->gladius_session_id);

    // /redo after a remote 1-message undo cannot re-apply it remotely: drop the stale binding
    // and pending notice so the next prompt starts a fresh Arena chat from local history.
    a->gladius_session_id = g_strdup("11111111-2222-3333-4444-555555555555");
    a->gladius_remote_undone = true;
    a->gladius_pending_notice = g_strdup("stale undo notice");
    agent_after_redo(a);
    g_assert_null(a->gladius_session_id);
    g_assert_null(a->gladius_pending_notice);
    // Without a remote undo, /redo keeps the session and only clears stale undo bookkeeping.
    a->gladius_session_id = g_strdup("11111111-2222-3333-4444-555555555555");
    a->gladius_remote_undone = false;
    a->gladius_undone_once = true;
    a->gladius_pending_notice = g_strdup("stale undo notice");
    agent_after_redo(a);
    g_assert_cmpstr(a->gladius_session_id, ==, "11111111-2222-3333-4444-555555555555");
    g_assert_false(a->gladius_undone_once);
    g_assert_null(a->gladius_pending_notice);

    // 6. Account fetch (hasGooglePassword) & recycle preview / confirmed start
    g_autoptr(GPtrArray) accs = NULL;
    g_autofree char *acc_err = NULL;
    g_assert_true(gladius_fetch_accounts(cfg, false, false, &accs, &acc_err));
    g_assert_nonnull(accs);
    g_assert_cmpuint(accs->len, ==, 1);
    GladiusAccountInfo *a0 = accs->pdata[0];
    g_assert_cmpstr(a0->id, ==, "acct-1");
    g_assert_true(a0->has_google_password);

    GladiusRecyclePreview *prev = NULL;
    g_autofree char *prev_err = NULL;
    g_assert_true(gladius_recycle_preview(cfg, "acct-1", &prev, &prev_err));
    g_assert_nonnull(prev);
    g_assert_cmpstr(prev->id, ==, "acct-1");
    g_assert_true(prev->has_google_password);
    g_assert_cmpint(prev->local_sessions, ==, 4);
    g_assert_cmpint(prev->local_prepared_labels, ==, 2);
    gladius_recycle_preview_free(prev);

    g_autofree char *rec_jid = NULL;
    g_autofree char *rec_err = NULL;
    bool rec_has_pw = false;
    g_assert_true(gladius_start_recycle(cfg, "acct-1", 300, &rec_jid, &rec_has_pw, &rec_err));
    g_assert_cmpstr(rec_jid, ==, "job-rec-1");
    g_assert_true(rec_has_pw);

    g_assert_nonnull(srv.last_main_req);
    g_assert_nonnull(strstr(srv.last_main_req, "§env"));
    g_assert_null(strstr(srv.last_main_req, "\\neffort:"));
    g_assert_null(strstr(srv.last_main_req, "\neffort:"));
    g_assert_null(strstr(srv.last_main_req, "protocol: 4.1"));
    g_assert_null(strstr(srv.last_main_req, "epoch:"));
    g_assert_null(strstr(srv.last_main_req, "depth:"));
    g_assert_null(strstr(srv.last_main_req, "instance: main"));
    g_assert_true(strstr(srv.last_main_req, "skills:\\n  - ") != NULL ||
                  strstr(srv.last_main_req, "skills:\n  - ") != NULL);

    // 7. Mid-stream SSE drop without `done` triggers POST /v1/sessions/{id}/recover!
    GPtrArray *rec_msgs = g_ptr_array_new_with_free_func(llm_message_free);
    g_ptr_array_add(rec_msgs, llm_message_new("user", "DROP_STREAM_TEST"));
    GladiusTurnOpts ropts = {
        .arena_session_id = "11111111-2222-3333-4444-555555555555",
        .model = "frontier",
    };
    LlmResponse *rec_resp = gladius_turn_stream(cfg, rec_msgs, &ropts, NULL);
    g_assert_nonnull(rec_resp);
    g_assert_null(rec_resp->error);
    g_assert_nonnull(strstr(rec_resp->content, "partial before drop"));
    g_assert_nonnull(strstr(rec_resp->content, "RECOVERED_OK"));
    g_assert_cmpint(srv.recover_posts, ==, 1);
    g_assert_nonnull(srv.last_recover_req);
    g_assert_nonnull(strstr(srv.last_recover_req, "partial before drop"));
    llm_response_free(rec_resp);
    g_ptr_array_unref(rec_msgs);

    g_atomic_int_set(&srv.stop, 1);
    g_thread_join(srv.thread);
    test_sock_close(fd);
    g_free(srv.last_main_req);
    g_free(srv.last_recover_req);
    g_free(srv.last_sub_req_model);
    g_free(srv.last_title_req_model);
    g_mutex_clear(&srv.lock);

    agent_free(a);
    session_close(&s);
    config_free(cfg);
    g_autofree char *rep1 = g_build_filename(dir, ".colosseum", "reports", "scout.md", NULL);
    g_autofree char *rep2 = g_build_filename(dir, ".colosseum", "reports", "scout-2.md", NULL);
    unlink(rep1);
    unlink(rep2);
    g_autofree char *rep_dir = g_build_filename(dir, ".colosseum", "reports", NULL);
    rmdir(rep_dir);
    g_autofree char *col_dir = g_build_filename(dir, ".colosseum", NULL);
    rmdir(col_dir);
    rmdir(dir);
    if (old_xdg) {
        g_setenv("XDG_CONFIG_HOME", old_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
}

typedef struct {
    test_sock_t listen_fd;
    int port;
    GThread *thread;
    volatile gint stop;
    int total_reqs;
    int effort_rejects;
} MockNoThinkingServer;

static gpointer mock_no_thinking_thread(gpointer data) {
    MockNoThinkingServer *srv = data;
    while (!g_atomic_int_get(&srv->stop)) {
        struct pollfd pfd = {.fd = srv->listen_fd, .events = TEST_POLLIN};
        if (test_sock_poll(&pfd, 1, 50) <= 0) {
            continue;
        }
        test_sock_t cfd = accept(srv->listen_fd, NULL, NULL);
        if (cfd == TEST_INVALID_SOCK) {
            continue;
        }
        char buf[16384];
        ssize_t n = test_sock_read(cfd, buf, sizeof buf - 1);
        if (n <= 0) {
            test_sock_close(cfd);
            continue;
        }
        buf[n] = '\0';
        g_atomic_int_inc(&srv->total_reqs);
        g_autofree char *resp = NULL;
        if (strstr(buf, "\"reasoning_effort\"") != NULL) {
            g_atomic_int_inc(&srv->effort_rejects);
            const char *err_json =
                "{\"error\":{\"message\":\"\\\"gemma3:270m\\\" does not support thinking\","
                "\"type\":\"api_error\"}}";
            resp = g_strdup_printf(
                "HTTP/1.1 400 Bad Request\r\nContent-Type: application/json\r\n"
                "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                strlen(err_json), err_json);
        } else {
            const char *sse =
                "data: {\"choices\":[{\"delta\":{\"content\":\"&say OK\\n&end\\n\"},"
                "\"finish_reason\":\"stop\"}]}\n\n"
                "data: [DONE]\n\n";
            resp = g_strdup_printf(
                "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                strlen(sse), sse);
        }
        ssize_t wr = test_sock_write(cfd, resp, strlen(resp));
        (void)wr;
        test_sock_close(cfd);
    }
    return NULL;
}

static void llm_thinking_unsupported_fallback(void) {
    test_sock_t fd = socket(AF_INET, SOCK_STREAM, 0);
    g_assert_true(fd != TEST_INVALID_SOCK);
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof opt);
    struct sockaddr_in addr = {.sin_family = AF_INET,
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                               .sin_port = 0};
    g_assert_cmpint(bind(fd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    socklen_t alen = sizeof addr;
    g_assert_cmpint(getsockname(fd, (struct sockaddr *)&addr, &alen), ==, 0);
    g_assert_cmpint(listen(fd, 8), ==, 0);

    MockNoThinkingServer srv = {.listen_fd = fd, .port = ntohs(addr.sin_port)};
    srv.thread = g_thread_new("mock-no-thinking", mock_no_thinking_thread, &srv);

    ColoConfig *cfg = g_new0(ColoConfig, 1);
    cfg->base_url = g_strdup_printf("http://127.0.0.1:%d/v1", srv.port);
    cfg->api_key = g_strdup("local-key");
    cfg->model = g_strdup("local-small-model");
    cfg->effort = g_strdup("low");
    cfg->max_tokens = 4096;

    GPtrArray *msgs = g_ptr_array_new_with_free_func(llm_message_free);
    g_ptr_array_add(msgs, llm_message_new("user", "hi"));

    // First call gets 400 ("does not support thinking"), automatically retries without
    // reasoning_effort, and succeeds.
    LlmResponse *r1 = llm_chat_stream(cfg, msgs, "cache-key-1", NULL);
    g_assert_nonnull(r1);
    g_assert_null(r1->error);
    g_assert_nonnull(strstr(r1->content, "&say OK"));
    g_assert_cmpint(g_atomic_int_get(&srv.effort_rejects), ==, 1);
    g_assert_cmpint(g_atomic_int_get(&srv.total_reqs), ==, 2);
    llm_response_free(r1);

    // Second call uses the remembered capability and skips reasoning_effort immediately (no 400).
    LlmResponse *r2 = llm_chat_stream(cfg, msgs, "cache-key-1", NULL);
    g_assert_nonnull(r2);
    g_assert_null(r2->error);
    g_assert_cmpint(g_atomic_int_get(&srv.effort_rejects), ==, 1);
    g_assert_cmpint(g_atomic_int_get(&srv.total_reqs), ==, 3);
    llm_response_free(r2);

    g_ptr_array_unref(msgs);
    config_free(cfg);
    g_atomic_int_set(&srv.stop, 1);
    g_thread_join(srv.thread);
    test_sock_close(fd);
}

typedef struct {
    test_sock_t listen_fd;
    int port;
    volatile gint stop;
    volatile gint ant_chat_ok;
    volatile gint ant_models_ok;
    volatile gint goo_chat_ok;
    volatile gint goo_models_ok;
    GThread *thread;
} MockNativeApisServer;

static gpointer mock_native_apis_thread(gpointer data) {
    MockNativeApisServer *srv = data;
    while (!g_atomic_int_get(&srv->stop)) {
        struct pollfd pfd = {.fd = srv->listen_fd, .events = TEST_POLLIN};
        if (test_sock_poll(&pfd, 1, 50) <= 0) {
            continue;
        }
        test_sock_t cfd = accept(srv->listen_fd, NULL, NULL);
        if (cfd == TEST_INVALID_SOCK) {
            continue;
        }
        char buf[16384];
        size_t used = 0;
        size_t need_total = 0;
        while (used < sizeof(buf) - 1) {
            ssize_t n = test_sock_read(cfd, buf + used, sizeof(buf) - 1 - used);
            if (n <= 0) {
                break;
            }
            used += (size_t)n;
            buf[used] = '\0';
            char *hdr_end = strstr(buf, "\r\n\r\n");
            if (hdr_end) {
                if (need_total == 0) {
                    size_t hlen = (size_t)(hdr_end - buf) + 4;
                    size_t clen = 0;
                    const char *cl = strstr(buf, "Content-Length:");
                    if (!cl) {
                        cl = strstr(buf, "content-length:");
                    }
                    if (cl && cl < hdr_end) {
                        clen = (size_t)strtoul(cl + 15, NULL, 10);
                    }
                    need_total = hlen + clen;
                }
                if (used >= need_total) {
                    break;
                }
            }
        }
        buf[used] = '\0';
        g_autofree char *low = g_ascii_strdown(buf, -1);
        g_autofree char *resp = NULL;

        if (g_str_has_prefix(buf, "POST /v1/messages ")) {
            if (strstr(low, "x-api-key: sk-ant-mock") &&
                strstr(low, "anthropic-version: 2023-06-01") &&
                strstr(buf, "\"thinking\"") && strstr(buf, "\"cache_control\"")) {
                g_atomic_int_inc(&srv->ant_chat_ok);
            }
            const char *sse =
                "event: message_start\n"
                "data: {\"type\":\"message_start\",\"message\":{\"usage\":{\"input_tokens\":100,\"cache_read_input_tokens\":40,\"output_tokens\":0}}}\n\n"
                "event: content_block_delta\n"
                "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"thinking_delta\",\"thinking\":\"Anthropic thinking\"}}\n\n"
                "event: content_block_delta\n"
                "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"text_delta\",\"text\":\"&say ANT_OK\\n&end\"}}\n\n"
                "event: message_delta\n"
                "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"},\"usage\":{\"output_tokens\":25}}\n\n"
                "event: message_stop\n"
                "data: {\"type\":\"message_stop\"}\n\n";
            resp = g_strdup_printf(
                "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                strlen(sse), sse);
        } else if (g_str_has_prefix(buf, "GET /v1/models")) {
            if (strstr(low, "x-api-key: sk-ant-mock") &&
                strstr(low, "anthropic-version: 2023-06-01")) {
                g_atomic_int_inc(&srv->ant_models_ok);
            }
            const char *body =
                "{\"data\":[{\"id\":\"claude-sonnet-4-6\",\"display_name\":\"Claude Sonnet 4.6\"}]}";
            resp = g_strdup_printf(
                "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                strlen(body), body);
        } else if (g_str_has_prefix(buf, "POST /v1beta/models/gemini-2.5-pro:streamGenerateContent")) {
            if (strstr(low, "x-goog-api-key: aiza-mock") &&
                strstr(buf, "\"systemInstruction\"") && strstr(buf, "\"thinkingConfig\"")) {
                g_atomic_int_inc(&srv->goo_chat_ok);
            }
            const char *sse =
                "data: {\"candidates\":[{\"content\":{\"role\":\"model\",\"parts\":[{\"text\":\"Gemini thinking\",\"thought\":true}]}}]}\n\n"
                "data: {\"candidates\":[{\"content\":{\"role\":\"model\",\"parts\":[{\"text\":\"&say GOO_OK\\n&end\"}]},\"finishReason\":\"STOP\"}],\"usageMetadata\":{\"promptTokenCount\":120,\"candidatesTokenCount\":18,\"totalTokenCount\":138,\"cachedContentTokenCount\":30,\"thoughtsTokenCount\":9}}\n\n";
            resp = g_strdup_printf(
                "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                strlen(sse), sse);
        } else if (g_str_has_prefix(buf, "GET /v1beta/models")) {
            if (strstr(low, "x-goog-api-key: aiza-mock")) {
                g_atomic_int_inc(&srv->goo_models_ok);
            }
            const char *body =
                "{\"models\":["
                "{\"name\":\"models/gemini-2.5-pro\",\"displayName\":\"Gemini 2.5 Pro\",\"supportedGenerationMethods\":[\"generateContent\"]},"
                "{\"name\":\"models/text-embedding-004\",\"displayName\":\"Embedding\",\"supportedGenerationMethods\":[\"embedContent\"]}"
                "]}";
            resp = g_strdup_printf(
                "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                strlen(body), body);
        } else {
            resp = g_strdup("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        }
        ssize_t wr = test_sock_write(cfd, resp, strlen(resp));
        (void)wr;
        test_sock_close(cfd);
    }
    return NULL;
}

static void llm_anthropic_and_google_native(void) {
    test_sock_t fd = socket(AF_INET, SOCK_STREAM, 0);
    g_assert_true(fd != TEST_INVALID_SOCK);
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof opt);
    struct sockaddr_in addr = {.sin_family = AF_INET,
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                               .sin_port = 0};
    g_assert_cmpint(bind(fd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    socklen_t alen = sizeof addr;
    g_assert_cmpint(getsockname(fd, (struct sockaddr *)&addr, &alen), ==, 0);
    g_assert_cmpint(listen(fd, 8), ==, 0);

    MockNativeApisServer srv = {.listen_fd = fd, .port = ntohs(addr.sin_port)};
    srv.thread = g_thread_new("mock-native-apis", mock_native_apis_thread, &srv);

    GPtrArray *msgs = g_ptr_array_new_with_free_func(llm_message_free);
    g_ptr_array_add(msgs, llm_message_new("system", "You are Colosseum."));
    g_ptr_array_add(msgs, llm_message_new("user", "Hello"));

    // 1. Anthropic Messages API streaming + models
    ColoConfig *ant = g_new0(ColoConfig, 1);
    ant->provider_kind = g_strdup("anthropic");
    ant->base_url = g_strdup_printf("http://127.0.0.1:%d/v1", srv.port);
    ant->api_key = g_strdup("sk-ant-mock");
    ant->model = g_strdup("claude-sonnet-4-6");
    ant->effort = g_strdup("low");
    ant->max_tokens = 8192;

    LlmResponse *ar = llm_chat_stream(ant, msgs, "k1", NULL);
    g_assert_nonnull(ar);
    g_assert_null(ar->error);
    g_assert_cmpstr(ar->content, ==, "&say ANT_OK\n&end");
    g_assert_cmpstr(ar->reasoning, ==, "Anthropic thinking");
    g_assert_cmpint(ar->finish, ==, COMPLETE);
    g_assert_cmpint(ar->usage.prompt_tokens, ==, 140);
    g_assert_cmpint(ar->usage.cached_tokens, ==, 40);
    g_assert_cmpint(ar->usage.completion_tokens, ==, 25);
    g_assert_cmpint(g_atomic_int_get(&srv.ant_chat_ok), ==, 1);
    llm_response_free(ar);

    GPtrArray *amods = NULL;
    g_autofree char *aerr = NULL;
    g_assert_true(llm_fetch_models(ant, &amods, &aerr));
    g_assert_cmpuint(amods->len, ==, 1);
    LlmModelInfo *am0 = amods->pdata[0];
    g_assert_cmpstr(am0->id, ==, "claude-sonnet-4-6");
    g_assert_cmpstr(am0->owned_by, ==, "anthropic");
    g_assert_cmpint(g_atomic_int_get(&srv.ant_models_ok), ==, 1);
    g_ptr_array_unref(amods);
    config_free(ant);

    // 2. Google Gemini API streaming + models
    ColoConfig *goo = g_new0(ColoConfig, 1);
    goo->provider_kind = g_strdup("google");
    goo->base_url = g_strdup_printf("http://127.0.0.1:%d/v1beta", srv.port);
    goo->api_key = g_strdup("AIza-mock");
    goo->model = g_strdup("gemini-2.5-pro");
    goo->effort = g_strdup("low");
    goo->max_tokens = 8192;

    LlmResponse *gr = llm_chat_stream(goo, msgs, "k2", NULL);
    g_assert_nonnull(gr);
    g_assert_null(gr->error);
    g_assert_cmpstr(gr->content, ==, "&say GOO_OK\n&end");
    g_assert_cmpstr(gr->reasoning, ==, "Gemini thinking");
    g_assert_cmpint(gr->finish, ==, COMPLETE);
    g_assert_cmpint(gr->usage.prompt_tokens, ==, 120);
    g_assert_cmpint(gr->usage.cached_tokens, ==, 30);
    g_assert_cmpint(gr->usage.completion_tokens, ==, 18);
    g_assert_cmpint(gr->usage.reasoning_tokens, ==, 9);
    g_assert_cmpint(g_atomic_int_get(&srv.goo_chat_ok), ==, 1);
    llm_response_free(gr);

    GPtrArray *gmods = NULL;
    g_autofree char *gerr = NULL;
    g_assert_true(llm_fetch_models(goo, &gmods, &gerr));
    g_assert_cmpuint(gmods->len, ==, 1);
    LlmModelInfo *gm0 = gmods->pdata[0];
    g_assert_cmpstr(gm0->id, ==, "gemini-2.5-pro");
    g_assert_cmpstr(gm0->owned_by, ==, "google");
    g_assert_cmpint(g_atomic_int_get(&srv.goo_models_ok), ==, 1);
    g_ptr_array_unref(gmods);
    config_free(goo);

    g_ptr_array_unref(msgs);
    g_atomic_int_set(&srv.stop, 1);
    g_thread_join(srv.thread);
    test_sock_close(fd);
}

typedef struct {
    test_sock_t listen_fd;
    int port;
    volatile gint stop;
    GThread *thread;
} MockWebhookServer;

static gpointer mock_webhook_thread(gpointer data) {
    MockWebhookServer *s = data;
    while (!g_atomic_int_get(&s->stop)) {
        struct pollfd pfd = {.fd = s->listen_fd, .events = TEST_POLLIN};
        if (test_sock_poll(&pfd, 1, 50) <= 0) {
            continue;
        }
        test_sock_t c = accept(s->listen_fd, NULL, NULL);
        if (c == TEST_INVALID_SOCK) {
            continue;
        }
        char buf[4096];
        ssize_t n = test_sock_read(c, buf, sizeof buf - 1);
        if (n > 0) {
            buf[n] = '\0';
            const char *resp =
                "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n"
                "{\"ok\":true,\"output\":\"webhook-pong-42\"}";
            test_sock_write_all(c, resp, strlen(resp));
        }
        test_sock_close(c);
    }
    return NULL;
}

static char *test_ext_handler(const CommandSpec *spec, const char *arg, const char *body,
                              const char **kind, void *ud) {
    int *calls = ud;
    (*calls)++;
    *kind = "out";
    return g_strdup_printf("ext:%s:%s:%s", spec->name, arg ? arg : "", body ? body : "");
}

static void packs_custom_and_handlers(void) {
    g_autofree char *tmp = g_dir_make_tmp("colo-packs-test-XXXXXX", NULL);
    g_assert_nonnull(tmp);
    g_autofree char *pack_file = g_build_filename(tmp, "ops.ini", NULL);

    // Start local mock webhook server on ephemeral port.
    test_sock_t lfd = socket(AF_INET, SOCK_STREAM, 0);
    g_assert_true(lfd != TEST_INVALID_SOCK);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    g_assert_cmpint(bind(lfd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    g_assert_cmpint(listen(lfd, 8), ==, 0);
    socklen_t alen = sizeof addr;
    g_assert_cmpint(getsockname(lfd, (struct sockaddr *)&addr, &alen), ==, 0);
    int wport = (int)ntohs(addr.sin_port);
    MockWebhookServer wsrv = {.listen_fd = lfd, .port = wport};
    wsrv.thread = g_thread_new("mock-wh", mock_webhook_thread, &wsrv);

    ProtocolProfile *prof = profile_new_default();
    g_assert_true(profile_find_pack(prof, "web")->enabled);
    g_assert_true(profile_set_pack_enabled(prof, "web", false));
    g_assert_false(profile_find_pack(prof, "web")->enabled);
    g_assert_false(profile_has_command(prof, "web"));
    g_assert_false(profile_has_command(prof, "fetch"));

    // Create custom pack with exec, webhook, and external commands, save to disk, reload into fresh profile.
    g_autofree char *wh_url = g_strdup_printf("http://127.0.0.1:%d/hook", wport);
    profile_upsert_custom_pack(prof, "ops", "Ops tools", "Always verify ops commands.", true,
                               pack_file);
    profile_add_pack_command(prof, "ops", "echo_arg", "&echo_arg <val>", "Echo arg and pack", true,
                             true, CMD_HANDLER_EXEC,
                             "printf '%s|%s|%s' \"$COLO_PACK\" \"$COLO_CMD\" \"$COLO_ARG\"", 15,
                             true);
    profile_add_pack_command(prof, "ops", "wh_ping", "&wh_ping <id>", "Webhook ping", true, false,
                             CMD_HANDLER_WEBHOOK, wh_url, 15, true);
    profile_add_pack_command(prof, "ops", "ext_op", "&ext_op <id>", "External op", true, true,
                             CMD_HANDLER_EXTERNAL, "", 15, true);

    char err[256] = {0};
    g_assert_true(profile_save_pack_file(prof, "ops", pack_file, err, sizeof err));
    profile_free(prof);

    ProtocolProfile *reloaded = profile_new_default();
    g_assert_true(profile_load_pack_file(reloaded, pack_file, err, sizeof err));
    g_assert_nonnull(profile_find_pack(reloaded, "ops"));
    g_assert_true(profile_has_command(reloaded, "echo_arg"));
    g_assert_true(profile_has_command(reloaded, "wh_ping"));
    g_assert_true(profile_has_command(reloaded, "ext_op"));

    g_autofree char *prompt = prompt_build(reloaded);
    g_assert_nonnull(strstr(prompt, "# Pack: ops"));
    g_assert_nonnull(strstr(prompt, "Always verify ops commands."));
    g_assert_nonnull(strstr(prompt, "&echo_arg <val>"));

    // Execute all 3 custom handlers!
    int root_fd = workspace_open_root(tmp);
    ToolContext *tc = tool_context_new(root_fd, tmp);
    int ext_calls = 0;
    tool_context_set_external_hook(tc, test_ext_handler, &ext_calls);

    const char *kind = NULL;
    Block b1 = {.name = "echo_arg", .argument = "hello123", .body = g_string_new("body")};
    g_autofree char *r1 = tool_execute_with_profile(tc, reloaded, &b1, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(r1, "ops|echo_arg|hello123"));
    g_string_free(b1.body, true);

    Block b2 = {.name = "wh_ping", .argument = "t99", .body = g_string_new("")};
    g_autofree char *r2 = tool_execute_with_profile(tc, reloaded, &b2, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(r2, "webhook-pong-42"));
    g_string_free(b2.body, true);

    Block b3 = {.name = "ext_op", .argument = "a1", .body = g_string_new("payload")};
    g_autofree char *r3 = tool_execute_with_profile(tc, reloaded, &b3, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_cmpstr(r3, ==, "ext:ext_op:a1:payload");
    g_assert_cmpint(ext_calls, ==, 1);
    g_string_free(b3.body, true);

    // Disable custom pack and verify prompt omits it & execution refuses it.
    g_assert_true(profile_set_pack_enabled(reloaded, "ops", false));
    g_assert_false(profile_has_command(reloaded, "echo_arg"));
    g_autofree char *prompt_off = prompt_build(reloaded);
    g_assert_null(strstr(prompt_off, "# Pack: ops"));

    // Delete custom pack + unlink file.
    g_assert_true(profile_delete_custom_pack(reloaded, "ops", true, err, sizeof err));
    g_assert_null(profile_find_pack(reloaded, "ops"));
    g_assert_false(g_file_test(pack_file, G_FILE_TEST_EXISTS));

    tool_context_free(tc);
    workspace_close_root(root_fd);
    profile_free(reloaded);
    g_atomic_int_set(&wsrv.stop, 1);
    g_thread_join(wsrv.thread);
    test_sock_close(lfd);
    rmdir(tmp);
}

static void themes_registry(void) {
    g_assert_cmpint(theme_count, >=, 24);
    g_assert_cmpint(theme_find("Aura"), ==, 0);
    g_assert_cmpint(theme_find("colosseum"), >=, 0);
    g_assert_cmpint(theme_find("Tokyo Night"), >=, 0);
    g_assert_cmpint(theme_find("github-light"), >=, 0);
    g_assert_cmpint(theme_find("nonexistent-theme-xyz"), ==, -1);

    g_autofree char *tmp = g_dir_make_tmp("colo-theme-test-XXXXXX", NULL);
    const char *old_xdg = g_getenv("XDG_CONFIG_HOME");
    g_autofree char *saved_xdg = old_xdg ? g_strdup(old_xdg) : NULL;
    g_setenv("XDG_CONFIG_HOME", tmp, TRUE);

    // Default theme everywhere (TUI + WebUI) is Vesper when no saved theme exists.
    g_assert_cmpint(theme_load(), ==, theme_find("vesper"));

    int idx = theme_find("tokyo-night");
    g_assert_cmpint(idx, >=, 0);
    g_autoptr(GError) err = NULL;
    g_assert_true(theme_save(idx, &err));
    g_assert_cmpint(theme_load(), ==, idx);

    if (saved_xdg) {
        g_setenv("XDG_CONFIG_HOME", saved_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
    g_autofree char *tf = g_build_filename(tmp, "colosseum", "theme", NULL);
    g_autofree char *cd = g_build_filename(tmp, "colosseum", NULL);
    unlink(tf);
    rmdir(cd);
    rmdir(tmp);
}

static size_t test_curl_write(char *ptr, size_t size, size_t nmemb, void *ud) {
    GString *s = ud;
    g_string_append_len(s, ptr, (gssize)(size * nmemb));
    return size * nmemb;
}

static long test_http_call(const char *method, const char *url, const char *body,
                           const char *token, char **resp_out) {
    CURL *c = curl_easy_init();
    g_assert_nonnull(c);
    GString *buf = g_string_new(NULL);
    struct curl_slist *hdrs = NULL;
    if (body) {
        hdrs = curl_slist_append(hdrs, "Content-Type: application/json");
    }
    g_autofree char *auth = token ? g_strdup_printf("Authorization: Bearer %s", token) : NULL;
    if (auth) {
        hdrs = curl_slist_append(hdrs, auth);
    }
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, method);
    if (body) {
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, body);
    }
    if (hdrs) {
        curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);
    }
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 5L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, test_curl_write);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, buf);
    CURLcode rc = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(c);
    g_assert_cmpint(rc, ==, CURLE_OK);
    *resp_out = g_string_free(buf, false);
    return code;
}

static void server_http_api_and_web(void) {
    g_autofree char *tmp = g_dir_make_tmp("colo-srv-test-XXXXXX", NULL);
    const char *old_xdg = g_getenv("XDG_CONFIG_HOME");
    g_autofree char *saved_xdg = old_xdg ? g_strdup(old_xdg) : NULL;
    g_setenv("XDG_CONFIG_HOME", tmp, TRUE);

    Session s;
    g_assert_true(session_open(&s, tmp, ":memory:"));
    ColoConfig *cfg = config_load();
    ProtocolProfile *prof = agent_default_profile(cfg);

    ColoServerConfig opts = {.host = "127.0.0.1", .port = 0, .api_only = false};
    char err[256] = {0};
    ColoServer *srv = colo_server_new(&s, cfg, prof, &opts, err, sizeof err);
    g_assert_nonnull(srv);
    g_assert_true(colo_server_start_async(srv));
    int port = colo_server_port(srv);
    g_assert_cmpint(port, >, 0);

    // 1. Embedded Web UI served on / + adaptive favicon
    g_autofree char *u_root = g_strdup_printf("http://127.0.0.1:%d/", port);
    g_autofree char *r_root = NULL;
    g_assert_cmpint(test_http_call("GET", u_root, NULL, NULL, &r_root), ==, 200);
    g_assert_nonnull(strstr(r_root, "<title>Colosseum</title>"));
    g_assert_nonnull(strstr(r_root, "Packs Studio"));

    g_autofree char *u_fav = g_strdup_printf("http://127.0.0.1:%d/favicon.svg", port);
    g_autofree char *r_fav = NULL;
    g_assert_cmpint(test_http_call("GET", u_fav, NULL, NULL, &r_fav), ==, 200);
    g_assert_nonnull(strstr(r_fav, "prefers-color-scheme: dark"));

    // 2. Health, default Vesper web theme, & activity endpoint
    g_autofree char *u_health = g_strdup_printf("http://127.0.0.1:%d/api/health", port);
    g_autofree char *r_health = NULL;
    g_assert_cmpint(test_http_call("GET", u_health, NULL, NULL, &r_health), ==, 200);
    g_assert_nonnull(strstr(r_health, "\"ok\":true"));

    g_autofree char *u_themes = g_strdup_printf("http://127.0.0.1:%d/api/themes", port);
    g_autofree char *r_themes = NULL;
    g_assert_cmpint(test_http_call("GET", u_themes, NULL, NULL, &r_themes), ==, 200);
    g_assert_nonnull(strstr(r_themes, "\"active_id\":\"vesper\""));
    g_assert_nonnull(strstr(r_themes, "Colosseum Marble"));
    g_assert_nonnull(strstr(r_themes, "Catppuccin Latte"));

    g_autofree char *u_act = g_strdup_printf("http://127.0.0.1:%d/api/sessions/%d/activity?turns=1", port, s.id);
    g_autofree char *r_act = NULL;
    g_assert_cmpint(test_http_call("GET", u_act, NULL, NULL, &r_act), ==, 200);
    g_assert_nonnull(strstr(r_act, "\"turns\":["));

    // 3. Packs CRUD + toggle + prompt preview
    g_autofree char *u_packs = g_strdup_printf("http://127.0.0.1:%d/api/packs", port);
    g_autofree char *r_create = NULL;
    const char *pack_json =
        "{\"name\":\"crm\",\"description\":\"CRM pack\",\"instructions\":\"Use CRM carefully.\","
        "\"enabled\":true,\"scope\":\"global\",\"commands\":[{\"name\":\"lookup\",\"signature\":"
        "\"&lookup <id>\",\"description\":\"Lookup record\",\"handler\":\"exec\","
        "\"target\":\"echo ok\",\"takes_header\":true,\"takes_body\":false}]}";
    g_assert_cmpint(test_http_call("POST", u_packs, pack_json, NULL, &r_create), ==, 200);
    g_assert_nonnull(strstr(r_create, "\"name\":\"crm\""));

    g_autofree char *u_prompt = g_strdup_printf("http://127.0.0.1:%d/api/prompt", port);
    g_autofree char *r_prompt = NULL;
    g_assert_cmpint(test_http_call("GET", u_prompt, NULL, NULL, &r_prompt), ==, 200);
    g_assert_nonnull(strstr(r_prompt, "&lookup <id>"));

    g_autofree char *u_web_pack = g_strdup_printf("http://127.0.0.1:%d/api/packs/web", port);
    g_autofree char *r_toggle = NULL;
    // Built-in coding agent is read-only: toggling a built-in pack is refused.
    g_assert_cmpint(test_http_call("PATCH", u_web_pack, "{\"enabled\":false}", NULL, &r_toggle), ==, 403);
    g_clear_pointer(&r_toggle, g_free);
    g_autofree char *u_profile = g_strdup_printf("http://127.0.0.1:%d/api/profile", port);
    g_autofree char *r_prof_edit = NULL;
    g_assert_cmpint(test_http_call("PATCH", u_profile, "{\"system_prompt\":\"x\"}", NULL, &r_prof_edit), ==, 403);
    g_clear_pointer(&r_prof_edit, g_free);
    g_assert_cmpint(test_http_call("PATCH", u_profile, "{\"agent\":\"custom\"}", NULL, &r_prof_edit), ==, 200);
    g_clear_pointer(&r_prof_edit, g_free);
    g_assert_cmpint(test_http_call("PATCH", u_web_pack, "{\"enabled\":false}", NULL, &r_toggle), ==,
                    200);

    // Config PATCH/GET uses unified show_reasoning & memo_protocol keys.
    g_autofree char *u_cfg = g_strdup_printf("http://127.0.0.1:%d/api/config", port);
    g_autofree char *r_cfg = NULL;
    g_assert_cmpint(test_http_call("PATCH", u_cfg,
                                   "{\"show_reasoning\":true,\"memo_protocol\":false}", NULL,
                                   &r_cfg),
                    ==, 200);
    g_assert_nonnull(strstr(r_cfg, "\"show_reasoning\":true"));
    g_assert_nonnull(strstr(r_cfg, "\"memo_protocol\":false"));
    g_clear_pointer(&r_cfg, g_free);
    g_autofree char *u_status = g_strdup_printf("http://127.0.0.1:%d/api/status", port);
    g_assert_cmpint(test_http_call("GET", u_status, NULL, NULL, &r_cfg), ==, 200);
    g_assert_nonnull(strstr(r_cfg, "\"show_reasoning\":true"));
    g_assert_nonnull(strstr(r_cfg, "\"memo_protocol\":false"));

    g_autofree char *u_crm = g_strdup_printf("http://127.0.0.1:%d/api/packs/crm", port);
    g_autofree char *r_del = NULL;
    g_assert_cmpint(test_http_call("DELETE", u_crm, NULL, NULL, &r_del), ==, 200);
    g_assert_nonnull(strstr(r_del, "\"ok\":true"));

    colo_server_free(srv);

    // 4. API-only + Bearer auth mode
    ColoServerConfig api_opts = {
        .host = "127.0.0.1", .port = 0, .api_only = true, .auth_token = "secret123"};
    ColoServer *asrv = colo_server_new(&s, cfg, prof, &api_opts, err, sizeof err);
    g_assert_nonnull(asrv);
    g_assert_true(colo_server_start_async(asrv));
    int aport = colo_server_port(asrv);

    g_autofree char *au_root = g_strdup_printf("http://127.0.0.1:%d/", aport);
    g_autofree char *ar_root = NULL;
    g_assert_cmpint(test_http_call("GET", au_root, NULL, NULL, &ar_root), ==, 200);
    g_assert_nonnull(strstr(ar_root, "\"mode\":\"api-only\""));

    g_autofree char *au_packs = g_strdup_printf("http://127.0.0.1:%d/api/packs", aport);
    g_autofree char *ar_unauth = NULL;
    g_assert_cmpint(test_http_call("GET", au_packs, NULL, NULL, &ar_unauth), ==, 401);
    g_autofree char *ar_auth = NULL;
    g_assert_cmpint(test_http_call("GET", au_packs, NULL, "secret123", &ar_auth), ==, 200);

    colo_server_free(asrv);
    profile_free(prof);
    config_free(cfg);
    session_close(&s);

    if (saved_xdg) {
        g_setenv("XDG_CONFIG_HOME", saved_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
}

static void server_disk_web_assets_test(void) {
    g_autofree char *tmp = g_dir_make_tmp("colo-diskweb-XXXXXX", NULL);
    g_autofree char *web = g_build_filename(tmp, "web", NULL);
    g_assert_cmpint(g_mkdir_with_parents(web, 0700), ==, 0);
    g_autofree char *idx = g_build_filename(web, "index.html", NULL);
    g_autofree char *js = g_build_filename(web, "app.js", NULL);
    g_assert_true(g_file_set_contents(idx, "<title>Disk Colosseum</title>", -1, NULL));
    g_assert_true(g_file_set_contents(js, "console.log('disk-app');", -1, NULL));

    const char *old_xdg = g_getenv("XDG_CONFIG_HOME");
    g_autofree char *saved_xdg = old_xdg ? g_strdup(old_xdg) : NULL;
    g_setenv("XDG_CONFIG_HOME", tmp, TRUE);

    Session s;
    g_assert_true(session_open(&s, tmp, ":memory:"));
    ColoConfig *cfg = config_load();
    ProtocolProfile *prof = agent_default_profile(cfg);
    ColoServerConfig opts = {
        .host = "127.0.0.1", .port = 0, .api_only = false, .web_dir = web};
    char err[256] = {0};
    ColoServer *srv = colo_server_new(&s, cfg, prof, &opts, err, sizeof err);
    g_assert_nonnull(srv);
    g_assert_true(colo_server_start_async(srv));
    int port = colo_server_port(srv);
    g_assert_cmpint(port, >, 0);

    g_autofree char *u_root = g_strdup_printf("http://127.0.0.1:%d/", port);
    g_autofree char *r_root = NULL;
    g_assert_cmpint(test_http_call("GET", u_root, NULL, NULL, &r_root), ==, 200);
    g_assert_nonnull(strstr(r_root, "Disk Colosseum"));

    g_autofree char *u_js = g_strdup_printf("http://127.0.0.1:%d/app.js", port);
    g_autofree char *r_js = NULL;
    g_assert_cmpint(test_http_call("GET", u_js, NULL, NULL, &r_js), ==, 200);
    g_assert_nonnull(strstr(r_js, "disk-app"));

    // ETag from disk mtime/size -> 304 Not Modified
    struct sockaddr_in addr = {.sin_family = AF_INET,
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                               .sin_port = htons((uint16_t)port)};
    test_sock_t fd = socket(AF_INET, SOCK_STREAM, 0);
    g_assert_true(fd != TEST_INVALID_SOCK);
    g_assert_cmpint(connect(fd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    const char *req1 = "GET /app.js HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    test_sock_write_all(fd, req1, strlen(req1));
    GString *r1 = g_string_new(NULL);
    char buf[4096];
    for (;;) {
        ssize_t n = test_sock_read_some(fd, buf, sizeof buf);
        if (n <= 0) break;
        g_string_append_len(r1, buf, n);
    }
    test_sock_close(fd);
    g_assert_nonnull(strstr(r1->str, "HTTP/1.1 200 OK"));
    const char *eh = strstr(r1->str, "\r\nETag: ");
    g_assert_nonnull(eh);
    eh += strlen("\r\nETag: ");
    const char *ee = strstr(eh, "\r\n");
    g_assert_nonnull(ee);
    g_autofree char *etag = g_strndup(eh, (size_t)(ee - eh));
    g_string_free(r1, true);

    fd = socket(AF_INET, SOCK_STREAM, 0);
    g_assert_true(fd != TEST_INVALID_SOCK);
    g_assert_cmpint(connect(fd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    g_autofree char *req2 = g_strdup_printf(
        "GET /app.js HTTP/1.1\r\nHost: 127.0.0.1\r\nIf-None-Match: %s\r\nConnection: close\r\n\r\n",
        etag);
    test_sock_write_all(fd, req2, strlen(req2));
    GString *r2 = g_string_new(NULL);
    for (;;) {
        ssize_t n = test_sock_read_some(fd, buf, sizeof buf);
        if (n <= 0) break;
        g_string_append_len(r2, buf, n);
    }
    test_sock_close(fd);
    g_assert_nonnull(strstr(r2->str, "HTTP/1.1 304 Not Modified"));
    g_string_free(r2, true);

    // Unknown asset -> 404
    g_autofree char *u_missing = g_strdup_printf("http://127.0.0.1:%d/nope.js", port);
    g_autofree char *r_missing = NULL;
    g_assert_cmpint(test_http_call("GET", u_missing, NULL, NULL, &r_missing), ==, 404);

    colo_server_stop(srv);
    colo_server_free(srv);
    config_free(cfg);
    session_close(&s);
    profile_free(prof);
    if (saved_xdg) {
        g_setenv("XDG_CONFIG_HOME", saved_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
}

static void workspace_switch_and_api(void) {
    g_autofree char *tmp1 = g_dir_make_tmp("colo-ws1-XXXXXX", NULL);
    g_autofree char *tmp2 = g_dir_make_tmp("colo-ws2-XXXXXX", NULL);
    g_autofree char *sub = g_build_filename(tmp2, "alpha_dir", NULL);
    g_assert_cmpint(g_mkdir_with_parents(sub, 0700), ==, 0);

    const char *old_xdg = g_getenv("XDG_CONFIG_HOME");
    g_autofree char *saved_xdg = old_xdg ? g_strdup(old_xdg) : NULL;
    g_setenv("XDG_CONFIG_HOME", tmp1, TRUE);

    Session s;
    g_assert_true(session_open(&s, tmp1, NULL));
    ColoConfig *cfg = config_load();
    ProtocolProfile *prof = profile_new_default();
    ColoServerConfig opts = {.host = "127.0.0.1", .port = 0};
    char err[256] = {0};
    ColoServer *srv = colo_server_new(&s, cfg, prof, &opts, err, sizeof err);
    g_assert_nonnull(srv);
    g_assert_true(colo_server_start_async(srv));
    int port = colo_server_port(srv);

    // Browse directory via GET /api/fs/list
    g_autofree char *esc_p = g_uri_escape_string(tmp2, NULL, FALSE);
    g_autofree char *u_fs = g_strdup_printf("http://127.0.0.1:%d/api/fs/list?path=%s", port, esc_p);
    g_autofree char *r_fs = NULL;
    g_assert_cmpint(test_http_call("GET", u_fs, NULL, NULL, &r_fs), ==, 200);
    g_assert_nonnull(strstr(r_fs, "alpha_dir"));

    // Switch directory via POST /api/workspace
    g_autofree char *u_ws = g_strdup_printf("http://127.0.0.1:%d/api/workspace", port);
    g_autofree char *norm2 = g_strdup(tmp2);
    for (char *c = norm2; *c; c++) {
        if (*c == '\\') *c = '/';
    }
    g_autofree char *body = g_strdup_printf("{\"path\":\"%s\"}", norm2);
    g_autofree char *r_ws = NULL;
    g_assert_cmpint(test_http_call("POST", u_ws, body, NULL, &r_ws), ==, 200);
    g_assert_nonnull(strstr(r_ws, "\"ok\":true"));

    // Invalid directory rejected with 400 and preserves current workspace
    g_autofree char *r_bad = NULL;
    g_assert_cmpint(test_http_call("POST", u_ws, "{\"path\":\"/nonexistent-dir-99999\"}", NULL,
                                   &r_bad),
                    ==, 400);

    colo_server_free(srv);
    profile_free(prof);
    config_free(cfg);
    session_close(&s);

    if (saved_xdg) {
        g_setenv("XDG_CONFIG_HOME", saved_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
}

static void custom_themes_test(void) {
    g_autofree char *tmp = g_dir_make_tmp("colo-ctheme-XXXXXX", NULL);
    const char *old_xdg = g_getenv("XDG_CONFIG_HOME");
    g_autofree char *saved_xdg = old_xdg ? g_strdup(old_xdg) : NULL;
    g_setenv("XDG_CONFIG_HOME", tmp, TRUE);

    theme_reload(NULL);
    int base_n = theme_total_count();
    g_assert_cmpint(base_n, ==, theme_count);

    const char *json =
        "{\"name\":\"Solar Ember\",\"base\":\"vesper\",\"colors\":{"
        "\"ink\":\"#0e0d0c\",\"accent\":\"#ff9944\",\"added\":\"#66eeaa\"}}";
    int idx = -1;
    char err[256] = {0};
    g_assert_true(theme_import_json(json, NULL, &idx, err, sizeof err));
    g_assert_cmpint(idx, >=, theme_count);
    g_assert_true(theme_is_custom(idx));
    g_assert_cmpstr(theme_get(idx)->name, ==, "Solar Ember");
    g_assert_cmpint(theme_get(idx)->rgb[ACCENT], ==, 0xff9944);
    g_assert_cmpint(theme_find("solar-ember"), ==, idx);

    g_autoptr(GError) gerr = NULL;
    g_assert_true(theme_save(idx, &gerr));
    g_assert_cmpint(theme_load(), ==, idx);

    g_autofree char *exported = theme_export_json(idx);
    g_assert_nonnull(strstr(exported, "\"Solar Ember\""));
    g_assert_nonnull(strstr(exported, "#ff9944"));

    g_assert_true(theme_delete_custom("solar-ember", err, sizeof err));
    g_assert_cmpint(theme_find("solar-ember"), ==, -1);

    if (saved_xdg) {
        g_setenv("XDG_CONFIG_HOME", saved_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
    theme_reload(NULL);
}

static void luajit_pack_addons_test(void) {
    g_autofree char *tmp = g_dir_make_tmp("colo-lua-XXXXXX", NULL);
    const char *old_xdg = g_getenv("XDG_CONFIG_HOME");
    g_autofree char *saved_xdg = old_xdg ? g_strdup(old_xdg) : NULL;
    g_setenv("XDG_CONFIG_HOME", tmp, TRUE);

    g_autofree char *sample_file = g_build_filename(tmp, "note.txt", NULL);
    g_assert_true(g_file_set_contents(sample_file, "hello luajit", -1, NULL));

    const char *addon_lua =
        "return {\n"
        "  name = 'luademo',\n"
        "  description = 'Demo LuaJIT pack',\n"
        "  instructions = 'Always use &lua_echo for demo checks.',\n"
        "  commands = {\n"
        "    lua_echo = {\n"
        "      signature = '&lua_echo <val>',\n"
        "      description = 'Echo + read note.txt via LuaJIT',\n"
        "      run = function(ctx)\n"
        "        if ctx.arg == 'fail' then return colo.err('forced lua failure') end\n"
        "        local txt = colo.read('note.txt') or ''\n"
        "        local encoded = colo.json_encode({ arg = ctx.arg, note = txt })\n"
        "        local dec = colo.json_decode(encoded)\n"
        "        return colo.ok(dec.arg .. '|' .. dec.note)\n"
        "      end\n"
        "    },\n"
        "    lua_wait = {\n"
        "      signature = '&lua_wait',\n"
        "      description = 'Wait smoke test (no agent hook in plain tool context)',\n"
        "      timeout = 0,\n"
        "      run = function(ctx)\n"
        "        local r, err = colo.wait({ timeout = 0 })\n"
        "        return colo.ok(tostring(r) .. '|' .. tostring(err))\n"
        "      end\n"
        "    }\n"
        "  }\n"
        "}\n";

    ProtocolProfile *prof = profile_new_default();
    char err[256] = {0};
    g_autofree char *installed = NULL;
    g_assert_true(profile_install_pack_content(prof, "luademo.lua", addon_lua, NULL, &installed,
                                               err, sizeof err));
    g_assert_cmpstr(installed, ==, "luademo");

    g_autofree char *prompt = prompt_build(prof);
    g_assert_nonnull(strstr(prompt, "&lua_echo <val>"));
    g_assert_nonnull(strstr(prompt, "Always use &lua_echo for demo checks."));

    int root_fd = workspace_open_root(tmp);
    ToolContext *tc = tool_context_new(root_fd, tmp);
    Block ok_blk = {.name = "lua_echo", .argument = "ping", .body = g_string_new("")};
    const char *kind = NULL;
    g_autofree char *out_ok = tool_execute_with_profile(tc, prof, &ok_blk, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(out_ok, "ping|hello luajit"));
    g_string_free(ok_blk.body, TRUE);

    Block err_blk = {.name = "lua_echo", .argument = "fail", .body = g_string_new("")};
    g_autofree char *out_err = tool_execute_with_profile(tc, prof, &err_blk, &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(out_err, "forced lua failure"));
    g_string_free(err_blk.body, TRUE);

    // timeout = 0 is preserved (no deadline for trusted packs) and colo.wait degrades cleanly
    // when the tool context has no agent wait bridge.
    const CommandSpec *wait_spec = profile_find_command(prof, "lua_wait", strlen("lua_wait"));
    g_assert_nonnull(wait_spec);
    g_assert_cmpint(wait_spec->timeout_sec, ==, 0);
    Block wait_blk = {.name = "lua_wait", .argument = "", .body = g_string_new("")};
    g_autofree char *out_wait = tool_execute_with_profile(tc, prof, &wait_blk, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(out_wait, "wait is unavailable"));
    g_string_free(wait_blk.body, TRUE);

    g_assert_true(profile_delete_custom_pack(prof, "luademo", true, err, sizeof err));
    tool_context_free(tc);
    workspace_close_root(root_fd);
    profile_free(prof);

    if (saved_xdg) {
        g_setenv("XDG_CONFIG_HOME", saved_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
}

typedef struct {
    test_sock_t lfd;
    volatile gint stop;
} MockMcpSrv;

static gpointer mock_mcp_http_thread(gpointer data) {
    MockMcpSrv *ms = data;
    while (!g_atomic_int_get(&ms->stop)) {
        struct pollfd pfd = {.fd = ms->lfd, .events = TEST_POLLIN};
        if (test_sock_poll(&pfd, 1, 50) <= 0) continue;
        test_sock_t cfd = accept(ms->lfd, NULL, NULL);
        if (cfd == TEST_INVALID_SOCK) continue;
        char buf[4096] = {0};
        int n = (int)test_sock_read(cfd, buf, sizeof buf - 1);
        if (n > 0) {
            const char *body = strstr(buf, "\r\n\r\n");
            body = body ? body + 4 : "";
            const char *json_resp = "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{}}";
            if (strstr(body, "\"initialize\"")) {
                json_resp = "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"protocolVersion\":\"2025-03-26\",\"capabilities\":{\"tools\":{}}}}";
            } else if (strstr(body, "\"tools/list\"")) {
                json_resp =
                    "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":[{\"name\":\"echo\","
                    "\"description\":\"Echo input\",\"inputSchema\":{\"type\":\"object\","
                    "\"properties\":{\"msg\":{\"type\":\"string\"}},\"required\":[\"msg\"]}}]}}";
            } else if (strstr(body, "\"tools/call\"")) {
                if (strstr(body, "\"shot\"")) {
                    json_resp =
                        "{\"jsonrpc\":\"2.0\",\"id\":4,\"result\":{\"content\":["
                        "{\"type\":\"text\",\"text\":\"captured\"},"
                        "{\"type\":\"image\",\"mimeType\":\"image/png\",\"data\":"
                        "\"iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=\"}"
                        "],\"isError\":false}}";
                } else {
                    json_resp =
                        "{\"jsonrpc\":\"2.0\",\"id\":3,\"result\":{\"content\":[{\"type\":\"text\","
                        "\"text\":\"MCP echoed: hi\"}],\"isError\":false}}";
                }
            }
            g_autofree char *http = g_strdup_printf(
                "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nMcp-Session-Id: sess-42\r\n"
                "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                strlen(json_resp), json_resp);
            test_sock_write_all(cfd, http, strlen(http));
        }
        test_sock_close(cfd);
    }
    return NULL;
}

static void mcp_http_and_command_test(void) {
    g_autofree char *tmp = g_dir_make_tmp("colo-mcp-XXXXXX", NULL);
    const char *old_xdg = g_getenv("XDG_CONFIG_HOME");
    g_autofree char *saved_xdg = old_xdg ? g_strdup(old_xdg) : NULL;
    g_setenv("XDG_CONFIG_HOME", tmp, TRUE);

    test_sock_t lfd = socket(AF_INET, SOCK_STREAM, 0);
    int yes = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof yes);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    g_assert_cmpint(bind(lfd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    g_assert_cmpint(listen(lfd, 8), ==, 0);
    socklen_t alen = sizeof addr;
    getsockname(lfd, (struct sockaddr *)&addr, &alen);
    int port = ntohs(addr.sin_port);

    MockMcpSrv ms = {.lfd = lfd, .stop = 0};
    GThread *th = g_thread_new("mock-mcp", mock_mcp_http_thread, &ms);

    g_autofree char *cfg_json = g_strdup_printf(
        "{\"mcpServers\":{\"mock\":{\"url\":\"http://127.0.0.1:%d/mcp\",\"description\":\"Mock MCP\"}}}",
        port);
    char err[256] = {0};
    g_assert_cmpint(mcp_import_json(cfg_json, NULL, err, sizeof err), ==, 1);

    g_autofree char *sum = mcp_prompt_summary();
    g_assert_nonnull(sum);
    g_assert_nonnull(strstr(sum, "`mock`"));

    ToolContext *tc = tool_context_new(-1, tmp);
    const char *kind = NULL;
    g_autofree char *list_out = mcp_execute_command(tc, "list", "", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(list_out, "mock [http, enabled]"));

    g_autofree char *tools_out = mcp_execute_command(tc, "tools mock", "", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(tools_out, "echo {msg*: string}"));

    g_autofree char *call_out = mcp_execute_command(tc, "call mock echo", "{\"msg\":\"hi\"}", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(call_out, "MCP echoed: hi"));

    g_autofree char *img_out = mcp_execute_command(tc, "call mock shot", "{}", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(img_out, "attached to vision"));
    GPtrArray *imgs = tool_context_take_images(tc);
    g_assert_nonnull(imgs);
    g_assert_cmpuint(imgs->len, ==, 1);
    g_ptr_array_unref(imgs);
    tool_context_free(tc);

    g_assert_true(mcp_delete_server("mock", err, sizeof err));

    g_atomic_int_set(&ms.stop, 1);
    g_thread_join(th);
    test_sock_close(lfd);
    mcp_shutdown_all();

    if (saved_xdg) {
        g_setenv("XDG_CONFIG_HOME", saved_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
    mcp_reload(NULL);
}

static void smart_batch_abort_test(void) {
    // 1. User cancellation always aborts everything.
    g_assert_true(agent_batch_should_abort("bash", "10", "bash cancelled after 0.1s", "read", "a.c", true));
    g_assert_true(agent_batch_should_abort("wait", "", "wait cancelled", "read", "a.c", false));

    // 2. Failed file mutation aborts subsequent mutations, bash, bg, sub, custom exec; allows pure reads/cleanup.
    g_assert_true(agent_batch_should_abort("edit", "foo.c", "edit nomatch: foo.c", "bash", "30", false));
    g_assert_true(agent_batch_should_abort("edit", "foo.c", "edit nomatch: foo.c", "edit", "bar.c", false));
    g_assert_true(agent_batch_should_abort("write", "foo.c", "write stale: foo.c", "bg", "srv", false));
    g_assert_false(agent_batch_should_abort("edit", "foo.c", "edit nomatch: foo.c", "read", "foo.c", false));
    g_assert_false(agent_batch_should_abort("edit", "foo.c", "edit nomatch: foo.c", "bgkill", "srv", false));

    // 3. Failed read/grep/fetch aborts later mutations (never edit blind!), allows other reads/fetches/bash.
    g_assert_true(agent_batch_should_abort("read", "missing.c", "read notfound: missing.c", "edit", "missing.c", false));
    g_assert_true(agent_batch_should_abort("grep", ".", "grep parse: empty pattern body", "write", "a.c", false));
    g_assert_false(agent_batch_should_abort("read", "missing.c", "read notfound: missing.c", "read", "other.c", false));
    g_assert_false(agent_batch_should_abort("fetch", "https://a", "fetch http 404: https://a", "fetch", "https://b", false));
    g_assert_false(agent_batch_should_abort("grep", ".", "grep parse: empty pattern body", "bash", "15", false));

    // 4. Non-zero &bash exit may be intentional: allow subsequent &bash and &read, abort mutations/&bg/&sub.
    g_assert_false(agent_batch_should_abort("bash", "10", "bash exit 1 (0.1s)\nno match", "bash", "10", false));
    g_assert_false(agent_batch_should_abort("bash", "10", "bash exit 1 (0.1s)", "read", "src/a.c", false));
    g_assert_true(agent_batch_should_abort("bash", "10", "bash exit 1 (0.1s)", "edit", "src/a.c", false));
    g_assert_true(agent_batch_should_abort("bash", "10", "bash exit 1 (0.1s)", "bg", "srv", false));
    g_assert_true(agent_batch_should_abort("bash", "10", "bash exit 1 (0.1s)", "sub", "w", false));
    // Infra/timeout bash failure aborts subsequent bash too.
    g_assert_true(agent_batch_should_abort("bash", "5", "bash timeout after 5s", "bash", "10", false));

    // 5. Failed &bg aborts &bash (e.g. curl against unstarted server), allows &bglog.
    g_assert_true(agent_batch_should_abort("bg", "srv", "bg srv: notready after 5s", "bash", "10", false));
    g_assert_false(agent_batch_should_abort("bg", "srv", "bg srv: notready after 5s", "bglog", "srv", false));

    // 6. Cleanup failures (timer off / bgkill notfound) never abort anything.
    g_assert_false(agent_batch_should_abort("timer", "off x", "timer notfound: x", "edit", "a.c", false));
    g_assert_false(agent_batch_should_abort("bgkill", "old", "bgkill notfound: old", "bash", "10", false));
}

static void bash_no_workspace_pollution_test(void) {
    char tpl[] = "/tmp/colo-cleanws-XXXXXX";
    g_autofree char *tmp = g_dir_make_tmp("colo-cleanws-XXXXXX", NULL);
    (void)tpl;
    g_assert_nonnull(tmp);
    int rfd = workspace_open_root(tmp);
    g_assert_cmpint(rfd, >=, 0);
    ToolContext *tc = tool_context_new(rfd, tmp);
    const char *kind = NULL;

    Block b = {.name = "bash", .argument = "10", .body = g_string_new("echo clean-check")};
    g_autofree char *out = tool_execute(tc, &b, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(out, "clean-check"));
    g_string_free(b.body, true);

    // Crucial invariant: running synchronous &bash MUST NOT create `.colosseum/` in the workspace!
    g_autofree char *col_dir = g_build_filename(tmp, ".colosseum", NULL);
    g_assert_false(g_file_test(col_dir, G_FILE_TEST_EXISTS));

    // Also verify actionable &grep empty pattern body error AND &bash empty body error.
    Block gb = {.name = "grep", .argument = ". mode=files", .body = g_string_new("")};
    g_autofree char *gout = tool_execute(tc, &gb, &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(gout, "grep parse: empty pattern body"));
    g_assert_nonnull(strstr(gout, "next line"));
    g_string_free(gb.body, true);

    Block bb_empty = {.name = "bash", .argument = "30 python3 --version", .body = g_string_new("   \n")};
    g_autofree char *bout = tool_execute(tc, &bb_empty, &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(bout, "bash parse: empty command body"));
    g_assert_nonnull(strstr(bout, "next line"));
    g_string_free(bb_empty.body, true);

    tool_context_free(tc);
    workspace_close_root(rfd);
    rmdir(tmp);
}

static void timer_enhancements_test(void) {
    g_autofree char *tmp = g_dir_make_tmp("colo-timer-XXXXXX", NULL);
    Session s;
    g_assert_true(session_open(&s, tmp, ":memory:"));
    ColoConfig *cfg = config_load();
    ProtocolProfile *prof = agent_default_profile(cfg);
    Agent *a = agent_new(&s, cfg, prof);
    const char *kind = NULL;

    // 1. Multi-word label and label= syntax
    Block t1 = {.name = "timer", .argument = "30 Timer One", .body = g_string_new("")};
    g_autofree char *o1 = agent_exec_runtime_command(a, &t1, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(o1, "timer Timer One: armed"));
    g_string_free(t1.body, true);

    // 2. ISO8601 duration PT45S with label=
    Block t2 = {.name = "timer", .argument = "PT45S label=\"Build Check\"", .body = g_string_new("")};
    g_autofree char *o2 = agent_exec_runtime_command(a, &t2, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(o2, "timer Build Check: armed (45.0s)"));
    g_string_free(t2.body, true);

    // 3. Duplicate label updates existing timer instead of duplicating
    Block t3 = {.name = "timer", .argument = "60 Timer One", .body = g_string_new("")};
    g_autofree char *o3 = agent_exec_runtime_command(a, &t3, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(o3, "timer Timer One: updated (60.0s)"));
    g_string_free(t3.body, true);

    // 4. timer list shows 2 active timers
    Block tl = {.name = "timer", .argument = "list", .body = g_string_new("")};
    g_autofree char *ol = agent_exec_runtime_command(a, &tl, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(ol, "2 active"));
    g_assert_nonnull(strstr(ol, "Timer One"));
    g_assert_nonnull(strstr(ol, "Build Check"));
    g_string_free(tl.body, true);

    // 5. timer off <multi-word label> and timer off all
    Block to1 = {.name = "timer", .argument = "off Timer One", .body = g_string_new("")};
    g_autofree char *oo1 = agent_exec_runtime_command(a, &to1, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(oo1, "timer off Timer One: cancelled"));
    g_string_free(to1.body, true);

    Block to_all = {.name = "timer", .argument = "off all", .body = g_string_new("")};
    g_autofree char *oo_all = agent_exec_runtime_command(a, &to_all, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(oo_all, "cancelled 1 timer"));
    g_string_free(to_all.body, true);

    agent_free(a);
    config_free(cfg);
    session_close(&s);
    rmdir(tmp);
}

typedef struct {
    test_sock_t lfd;
    volatile gint stop;
} MockReleaseSrv;

static gpointer mock_release_http_thread(gpointer data) {
    MockReleaseSrv *ms = data;
    const char *target = updater_platform_target();
#ifdef _WIN32
    g_autofree char *asset = g_strdup_printf("colosseum-v9.9.9-%s.zip", target);
#else
    g_autofree char *asset = g_strdup_printf("colosseum-v9.9.9-%s.tar.gz", target);
#endif
    g_autofree char *body = g_strdup_printf(
        "{\"tag_name\":\"v9.9.9\",\"body\":\"## Highlights\\n- Awesome release\",\"html_url\":"
        "\"https://github.com/pka-human/Colosseum/releases/tag/v9.9.9\",\"assets\":[{\"name\":"
        "\"%s\",\"browser_download_url\":\"http://127.0.0.1:1/%s\"}]}",
        asset, asset);
    while (!g_atomic_int_get(&ms->stop)) {
        struct pollfd pfd = {.fd = ms->lfd, .events = POLLIN};
        if (test_sock_poll(&pfd, 1, 50) <= 0) {
            continue;
        }
        test_sock_t cfd = accept(ms->lfd, NULL, NULL);
        if (cfd == TEST_INVALID_SOCK) {
            continue;
        }
        char buf[1024];
        (void)test_sock_read_some(cfd, buf, sizeof buf - 1);
        g_autofree char *resp = g_strdup_printf(
            "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n"
            "Connection: close\r\n\r\n%s",
            strlen(body), body);
        test_sock_write_all(cfd, resp, strlen(resp));
        test_sock_close(cfd);
    }
    return NULL;
}

static void updater_semver_and_mock_release_test(void) {
    g_assert_true(updater_version_is_newer("1.4.0", "1.5.0"));
    g_assert_true(updater_version_is_newer("1.4.0", "v1.4.1"));
    g_assert_true(updater_version_is_newer("1.4.0", "2.0.0"));
    g_assert_true(updater_version_is_newer("1.5.0-rc1", "1.5.0"));
    g_assert_false(updater_version_is_newer("1.5.0", "1.5.0"));
    g_assert_false(updater_version_is_newer("1.5.0", "1.4.9"));
    g_assert_false(updater_version_is_newer("2.0.0", "1.9.9"));

    test_sock_t lfd = socket(AF_INET, SOCK_STREAM, 0);
    g_assert_true(lfd != TEST_INVALID_SOCK);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    g_assert_cmpint(bind(lfd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    g_assert_cmpint(listen(lfd, 4), ==, 0);
    socklen_t alen = sizeof addr;
    getsockname(lfd, (struct sockaddr *)&addr, &alen);
    int port = ntohs(addr.sin_port);

    MockReleaseSrv ms = {.lfd = lfd, .stop = 0};
    GThread *th = g_thread_new("mock-rel", mock_release_http_thread, &ms);

    g_autofree char *saved_url = g_strdup(g_getenv("COLOSSEUM_UPDATE_URL"));
    g_autofree char *mock_url = g_strdup_printf("http://127.0.0.1:%d/releases/latest", port);
    g_setenv("COLOSSEUM_UPDATE_URL", mock_url, TRUE);

    UpdateStatus st = {0};
    g_autofree char *err = NULL;
    g_assert_true(updater_check_sync(&st, &err));
    g_assert_cmpint(st.state, ==, UPDATE_AVAILABLE);
    g_assert_cmpstr(st.latest_version, ==, "9.9.9");
    g_assert_cmpstr(st.tag_name, ==, "v9.9.9");
    g_assert_nonnull(st.asset_url);
    g_assert_nonnull(strstr(st.asset_name, updater_platform_target()));
    g_assert_nonnull(strstr(st.release_notes, "Awesome release"));
    update_status_clear(&st);

    if (saved_url) {
        g_setenv("COLOSSEUM_UPDATE_URL", saved_url, TRUE);
    } else {
        g_unsetenv("COLOSSEUM_UPDATE_URL");
    }
    g_atomic_int_set(&ms.stop, 1);
    g_thread_join(th);
    test_sock_close(lfd);
}

// ---------- v1.6 tests: say/final, agents, vision, headless server ----------
typedef struct {
    test_sock_t listen_fd;
    int port;
    volatile gint stop;
    volatile gint reqs;
    const char *content;        // assistant text (JSON-escaped) returned on first request
    const char *second_content; // optional assistant text returned on request >= 2
    char last_body[65536];
    GThread *thread;
} MockLlm;

static gpointer mock_llm_thread(gpointer data) {
    MockLlm *m = data;
    while (!g_atomic_int_get(&m->stop)) {
        struct pollfd pfd = {.fd = m->listen_fd, .events = TEST_POLLIN};
        if (test_sock_poll(&pfd, 1, 50) <= 0) {
            continue;
        }
        test_sock_t cfd = accept(m->listen_fd, NULL, NULL);
        if (cfd == TEST_INVALID_SOCK) {
            continue;
        }
        size_t used = 0;
        char buf[65536];
        for (;;) {
            struct pollfd cp = {.fd = cfd, .events = TEST_POLLIN};
            if (test_sock_poll(&cp, 1, 150) <= 0 || used >= sizeof buf - 1) {
                break;
            }
            ssize_t n = test_sock_read(cfd, buf + used, sizeof buf - 1 - used);
            if (n <= 0) {
                break;
            }
            used += (size_t)n;
        }
        buf[used] = '\0';
        // Ignore background context-window /models probes: they are not model calls.
        const char *line_end = strstr(buf, "\r\n");
        const char *models_at = strstr(buf, "/models");
        if (models_at && (!line_end || models_at < line_end)) {
            const char *nf = "HTTP/1.1 404 Not Found\r\nContent-Type: application/json\r\n"
                             "Content-Length: 2\r\nConnection: close\r\n\r\n{}";
            ssize_t nfwr = test_sock_write(cfd, nf, strlen(nf));
            (void)nfwr;
            test_sock_close(cfd);
            continue;
        }
        const char *body = strstr(buf, "\r\n\r\n");
        snprintf(m->last_body, sizeof m->last_body, "%s", body ? body + 4 : buf);
        int req_n = g_atomic_int_add(&m->reqs, 1) + 1;
        const char *reply_txt = (req_n >= 2 && m->second_content) ? m->second_content : m->content;
        g_autofree char *sse = g_strdup_printf(
            "data: {\"choices\":[{\"delta\":{\"content\":\"%s\"},\"finish_reason\":\"stop\"}]}\n\n"
            "data: [DONE]\n\n",
            reply_txt);
        g_autofree char *resp = g_strdup_printf(
            "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nContent-Length: %zu\r\n"
            "Connection: close\r\n\r\n%s",
            strlen(sse), sse);
        ssize_t wr = test_sock_write(cfd, resp, strlen(resp));
        (void)wr;
        test_sock_close(cfd);
    }
    return NULL;
}

static void mock_llm_start(MockLlm *m, const char *content) {
    memset(m, 0, sizeof *m);
    m->content = content;
    m->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    g_assert_true(m->listen_fd != TEST_INVALID_SOCK);
    int opt = 1;
    setsockopt(m->listen_fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof opt);
    struct sockaddr_in addr = {.sin_family = AF_INET,
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                               .sin_port = 0};
    g_assert_cmpint(bind(m->listen_fd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    socklen_t alen = sizeof addr;
    g_assert_cmpint(getsockname(m->listen_fd, (struct sockaddr *)&addr, &alen), ==, 0);
    g_assert_cmpint(listen(m->listen_fd, 8), ==, 0);
    m->port = ntohs(addr.sin_port);
    m->thread = g_thread_new("mock-llm", mock_llm_thread, m);
}

static void mock_llm_stop(MockLlm *m) {
    g_atomic_int_set(&m->stop, 1);
    g_thread_join(m->thread);
    test_sock_close(m->listen_fd);
}

static ColoConfig *mock_llm_config(const MockLlm *m) {
    ColoConfig *cfg = config_load();
    g_free(cfg->base_url);
    g_free(cfg->api_key);
    g_free(cfg->model);
    cfg->base_url = g_strdup_printf("http://127.0.0.1:%d/v1", m->port);
    cfg->api_key = g_strdup("test-key");
    cfg->model = g_strdup("mock-model");
    cfg->max_tokens = 4096;
    return cfg;
}

static void say_vs_final_test(void) {
    g_autofree char *tmp = g_dir_make_tmp("colo-sayfinal-XXXXXX", NULL);
    const char *old_xdg = g_getenv("XDG_CONFIG_HOME");
    g_autofree char *saved_xdg = old_xdg ? g_strdup(old_xdg) : NULL;
    g_setenv("XDG_CONFIG_HOME", tmp, TRUE);

    // 1. A model that only ever sends &say (no &final, no action) is nudged instead of ending.
    MockLlm only_say;
    mock_llm_start(&only_say, "&say still working\\n&end\\n");
    ColoConfig *cfg = mock_llm_config(&only_say);
    Session s;
    g_assert_true(session_open(&s, tmp, ":memory:"));
    ProtocolProfile *prof = agent_default_profile(cfg);
    Agent *a = agent_new(&s, cfg, prof);
    agent_run_user(a, "do something", NULL);
    g_assert_cmpint(g_atomic_int_get(&only_say.reqs), >, 1);
    agent_free(a);
    session_close(&s);
    config_free(cfg);
    mock_llm_stop(&only_say);

    // 2. &final ends the turn after exactly one model call.
    MockLlm with_final;
    mock_llm_start(&with_final, "&final all done\\n&end\\n");
    cfg = mock_llm_config(&with_final);
    g_assert_true(session_open(&s, tmp, ":memory:"));
    prof = agent_default_profile(cfg);
    a = agent_new(&s, cfg, prof);
    AgentOutcome out = agent_run_user(a, "do something", NULL);
    g_assert_cmpint(out, ==, AGENT_DONE);
    g_assert_cmpint(g_atomic_int_get(&with_final.reqs), ==, 1);
    agent_free(a);
    session_close(&s);
    config_free(cfg);
    mock_llm_stop(&with_final);

    if (saved_xdg) {
        g_setenv("XDG_CONFIG_HOME", saved_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
}

static void agents_chat_custom_vision_test(void) {
    g_autofree char *tmp = g_dir_make_tmp("colo-modes-XXXXXX", NULL);
    const char *old_xdg = g_getenv("XDG_CONFIG_HOME");
    g_autofree char *saved_xdg = old_xdg ? g_strdup(old_xdg) : NULL;
    g_setenv("XDG_CONFIG_HOME", tmp, TRUE);

    g_setenv("XDG_STATE_HOME", tmp, TRUE);
    // 1. Pure chat: verbatim system prompt, zero '&' protocol.
    ProtocolProfile *prof = profile_new_default();
    g_autofree char *coding = prompt_build(prof);
    g_assert_nonnull(strstr(coding, "&end"));
    g_assert_true(profile_set_agent(prof, "chat"));
    g_assert_true(prof->plain_chat);
    profile_set_system_prompt(prof, "You are a pirate.", true);
    g_autofree char *chat = prompt_build(prof);
    g_assert_cmpstr(chat, ==, "You are a pirate.");
    g_assert_null(strstr(chat, "&end"));
    profile_set_system_prompt(prof, "", true);
    g_autofree char *chat_empty = prompt_build(prof);
    g_assert_cmpstr(chat_empty, ==, "");
    g_assert_false(profile_set_agent(prof, "no-such-agent"));
    g_assert_true(profile_set_agent(prof, "custom"));
    g_assert_false(prof->plain_chat);
    g_assert_true(profile_has_pack_enabled(prof, PACK_CORE));
    g_assert_true(profile_has_pack_enabled(prof, PACK_FS));
    g_assert_true(profile_set_agent(prof, "coding"));
    g_assert_false(prof->plain_chat);
    profile_free(prof);

    // 2. Real chat turn through a mock OpenAI server: system prompt reaches the model verbatim.
    MockLlm llm;
    mock_llm_start(&llm, "Arr, hello matey!");
    ColoConfig *cfg = mock_llm_config(&llm);
    Session s;
    g_assert_true(session_open(&s, tmp, ":memory:"));
    prof = agent_default_profile(cfg);
    g_assert_true(profile_set_agent(prof, "chat"));
    profile_set_system_prompt(prof, "You are a pirate.", true);
    Agent *a = agent_new(&s, cfg, prof);
    AgentOutcome out = agent_run_user(a, "hi there", NULL);
    g_assert_cmpint(out, ==, AGENT_DONE);
    g_assert_cmpint(g_atomic_int_get(&llm.reqs), ==, 1);
    g_assert_nonnull(strstr(llm.last_body, "You are a pirate."));
    g_assert_null(strstr(llm.last_body, "&end"));
    agent_free(a);
    session_close(&s);
    config_free(cfg);
    mock_llm_stop(&llm);

    // 3. Agent addon with skills, scriptless event command, state, watcher and vision.
    const char *agent_lua =
        "return {\n"
        "  name = 'tester', agent = true, agent_name = 'TestBot', role = 'test role',\n"
        "  replace_prompt = true, system_prompt = 'You are TestBot the tester.',\n"
        "  packs = { 'skills' }, enable = { 'say', 'final' }, disable = { 'ask', 'plan' },\n"
        "  skills = { ['rules'] = 'Rule one: be careful.' },\n"
        "  watch = function(ctx)\n"
        "    local n = tonumber(colo.state_get('n') or '0') + 1\n"
        "    colo.state_set('n', tostring(n))\n"
        "    if n >= 2 then return 'tick ' .. n end\n"
        "  end,\n"
        "  commands = {\n"
        "    note = { handler = 'event', signature = '&note <t>', description = 'Log a note',\n"
        "             header = true, reply = 'noted' },\n"
        "    shot = { signature = '&shot', description = 'Attach an image',\n"
        "      run = function(ctx)\n"
        "        colo.attach_image_bytes('\\137PNG\\r\\n\\26\\n0000IHDR', 'image/png', 'low')\n"
        "        return colo.ok('attached')\n"
        "      end }\n"
        "  }\n"
        "}\n";
    prof = profile_new_default();
    char err[256] = {0};
    g_autofree char *installed = NULL;
    g_assert_true(profile_install_pack_content(prof, "tester.lua", agent_lua, NULL, &installed,
                                               err, sizeof err));
    g_assert_cmpstr(installed, ==, "tester");
    g_assert_true(profile_set_agent(prof, "tester"));
    g_autofree char *pp = prompt_build(prof);
    g_assert_nonnull(strstr(pp, "You are TestBot the tester."));
    g_assert_nonnull(strstr(pp, "&note <t>"));

    int root_fd = workspace_open_root(tmp);
    ToolContext *tc = tool_context_new(root_fd, tmp);
    const char *kind = NULL;
    Block note = {.name = "note", .argument = "hello", .body = g_string_new("")};
    g_autofree char *note_out = tool_execute_with_profile(tc, prof, &note, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(note_out, "noted"));
    g_string_free(note.body, TRUE);

    Block shot = {.name = "shot", .argument = "", .body = g_string_new("")};
    g_autofree char *shot_out = tool_execute_with_profile(tc, prof, &shot, &kind);
    g_assert_nonnull(shot_out);
    g_assert_nonnull(strstr(shot_out, "attached"));
    g_string_free(shot.body, TRUE);
    GPtrArray *imgs = tool_context_take_images(tc);
    g_assert_nonnull(imgs);
    g_assert_cmpuint(imgs->len, ==, 1);
    g_ptr_array_unref(imgs);

    // Watcher: first tick keeps state and stays silent, second tick fires (state persists).
    // Custom agents install into <config>/colosseum/agents/ cleanly separated from packs/.
    g_autofree char *pack_path = g_build_filename(tmp, "colosseum", "agents", "tester.lua", NULL);
    g_assert_true(g_file_test(pack_path, G_FILE_TEST_IS_REGULAR));
    g_autofree char *w1 = lua_pack_run_watcher(pack_path, "tester", tmp, NULL);
    g_assert_null(w1);
    g_autofree char *w2 = lua_pack_run_watcher(pack_path, "tester", tmp, NULL);
    g_assert_nonnull(w2);
    g_assert_nonnull(strstr(w2, "tick 2"));

    g_unsetenv("XDG_STATE_HOME");
    g_assert_true(profile_delete_custom_pack(prof, "tester", true, err, sizeof err));
    tool_context_free(tc);
    workspace_close_root(root_fd);
    profile_free(prof);

    if (saved_xdg) {
        g_setenv("XDG_CONFIG_HOME", saved_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
}

static long test_http_call_key(const char *method, const char *url, const char *body,
                               const char *header, char **resp_out) {
    CURL *c = curl_easy_init();
    g_assert_nonnull(c);
    GString *buf = g_string_new(NULL);
    struct curl_slist *hdrs = NULL;
    if (body) {
        hdrs = curl_slist_append(hdrs, "Content-Type: application/json");
    }
    if (header) {
        hdrs = curl_slist_append(hdrs, header);
    }
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, method);
    if (body) {
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, body);
    }
    if (hdrs) {
        curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);
    }
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 5L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, test_curl_write);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, buf);
    CURLcode rc = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(c);
    g_assert_cmpint(rc, ==, CURLE_OK);
    *resp_out = g_string_free(buf, false);
    return code;
}

static void headless_auth_profile_events_test(void) {
    g_autofree char *tmp = g_dir_make_tmp("colo-headless-XXXXXX", NULL);
    const char *old_xdg = g_getenv("XDG_CONFIG_HOME");
    g_autofree char *saved_xdg = old_xdg ? g_strdup(old_xdg) : NULL;
    g_setenv("XDG_CONFIG_HOME", tmp, TRUE);

    MockLlm llm;
    mock_llm_start(&llm, "&final event handled\\n&end\\n");
    ColoConfig *cfg = mock_llm_config(&llm);
    Session s;
    g_assert_true(session_open(&s, tmp, ":memory:"));
    ProtocolProfile *prof = agent_default_profile(cfg);
    ColoServerConfig opts = {.host = "127.0.0.1", .port = 0, .api_only = true,
                             .auth_token = "secret123"};
    char err[256] = {0};
    ColoServer *srv = colo_server_new(&s, cfg, prof, &opts, err, sizeof err);
    g_assert_nonnull(srv);
    g_assert_true(colo_server_start_async(srv));
    int port = colo_server_port(srv);

    g_autofree char *u_prof = g_strdup_printf("http://127.0.0.1:%d/api/profile", port);
    g_autofree char *r = NULL;
    // No token / wrong token / token that merely shares a prefix are rejected.
    g_assert_cmpint(test_http_call("GET", u_prof, NULL, NULL, &r), ==, 401);
    g_clear_pointer(&r, g_free);
    g_assert_cmpint(test_http_call("GET", u_prof, NULL, "secret", &r), ==, 401);
    g_clear_pointer(&r, g_free);
    g_autofree char *u_prefix = g_strdup_printf("%s?token=secret1234", u_prof);
    g_assert_cmpint(test_http_call("GET", u_prefix, NULL, NULL, &r), ==, 401);
    g_clear_pointer(&r, g_free);
    // Bearer, X-API-Key and ?token= all work with the exact token.
    g_assert_cmpint(test_http_call("GET", u_prof, NULL, "secret123", &r), ==, 200);
    g_assert_nonnull(strstr(r, "coding"));
    g_clear_pointer(&r, g_free);
    g_assert_cmpint(test_http_call_key("GET", u_prof, NULL, "X-API-Key: secret123", &r), ==, 200);
    g_clear_pointer(&r, g_free);
    g_autofree char *u_query = g_strdup_printf("%s?token=secret123", u_prof);
    g_assert_cmpint(test_http_call("GET", u_query, NULL, NULL, &r), ==, 200);
    g_clear_pointer(&r, g_free);

    // Switch to pure chat and back.
    g_assert_cmpint(test_http_call("PATCH", u_prof, "{\"agent_name\":\"Blocked\"}", "secret123", &r),
                    ==, 403);
    g_clear_pointer(&r, g_free);
    g_assert_cmpint(test_http_call("PATCH", u_prof, "{\"agent\":\"chat\",\"system_prompt\":\"Be brief.\"}",
                                   "secret123", &r), ==, 200);
    g_assert_nonnull(strstr(r, "\"chat\""));
    g_assert_nonnull(strstr(r, "\"plain_chat\":true"));
    g_clear_pointer(&r, g_free);
    g_assert_cmpint(test_http_call("PATCH", u_prof, "{\"agent\":\"bogus\"}", "secret123", &r), ==, 404);
    g_clear_pointer(&r, g_free);
    g_assert_cmpint(test_http_call("PATCH", u_prof, "{\"agent\":\"coding\"}", "secret123", &r),
                    ==, 200);
    g_assert_nonnull(strstr(r, "\"plain_chat\":false"));
    g_clear_pointer(&r, g_free);

    // Events: missing message is a 400; a valid event reaches the model.
    g_autofree char *u_ev = g_strdup_printf("http://127.0.0.1:%d/api/event", port);
    g_assert_cmpint(test_http_call("POST", u_ev, "{}", "secret123", &r), ==, 400);
    g_clear_pointer(&r, g_free);
    g_assert_cmpint(test_http_call("POST", u_ev, "{\"message\":\"price alert\",\"source\":\"test\",\"wait\":true}",
                                   "secret123", &r), ==, 200);
    g_assert_nonnull(strstr(r, "\"ok\":true"));
    g_assert_cmpint(g_atomic_int_get(&llm.reqs), >=, 1);
    g_assert_nonnull(strstr(llm.last_body, "price alert"));
    g_clear_pointer(&r, g_free);

    colo_server_free(srv);
    profile_free(prof);
    config_free(cfg);
    session_close(&s);
    mock_llm_stop(&llm);
    if (saved_xdg) {
        g_setenv("XDG_CONFIG_HOME", saved_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
}
static void v162_agents_activity_compact_builder_test(void) {
    g_autofree char *tmp = g_dir_make_tmp("colo-v162-XXXXXX", NULL);
    const char *old_xdg = g_getenv("XDG_CONFIG_HOME");
    g_autofree char *saved_xdg = old_xdg ? g_strdup(old_xdg) : NULL;
    g_setenv("XDG_CONFIG_HOME", tmp, TRUE);

    // 1. Custom & MCP tool call pairing in session_activity().
    Session s;
    g_assert_true(session_open(&s, tmp, ":memory:"));
    session_note(&s, "Greet Steve and call MCP");
    const char *raw_turn =
        "&hello Steve\n"
        "&mcp demo.search\n"
        "{\"query\": \"colosseum\"}\n"
        "&end\n";
    ProtocolProfile *act_prof = profile_new_default();
    profile_add_pack_command(act_prof, "demo", "hello", "&hello <name>", "Greet", true, false,
                             CMD_HANDLER_EVENT, "ok", 10, true);
    Batch *ab = protocol_parse_with_profile(raw_turn, strlen(raw_turn), COMPLETE, act_prof);
    g_autoptr(GPtrArray) tevs = g_ptr_array_new_with_free_func(tool_event_free);
    ToolEvent *t1 = g_new0(ToolEvent, 1);
    t1->kind = g_strdup("out");
    t1->body = g_strdup("hello\nHello, Steve!");
    g_ptr_array_add(tevs, t1);
    ToolEvent *t2 = g_new0(ToolEvent, 1);
    t2->kind = g_strdup("out");
    t2->body = g_strdup("mcp demo.search\n{\"hits\":3}");
    g_ptr_array_add(tevs, t2);
    bool acc = false;
    g_assert_true(session_commit_agent_turn(&s, raw_turn, ab, COMPLETE, NULL, tevs, 10000, &acc));
    batch_free(ab);
    profile_free(act_prof);
    g_autoptr(GPtrArray) act = session_activity(&s, s.last_turn);
    g_assert_cmpuint(act->len, ==, 4);
    const Event *e0 = act->pdata[0];
    const Event *e1 = act->pdata[1];
    const Event *e2 = act->pdata[2];
    const Event *e3 = act->pdata[3];
    g_assert_cmpstr(e0->kind, ==, "command");
    g_assert_cmpstr(e0->body, ==, "&hello Steve");
    g_assert_cmpstr(e1->kind, ==, "out");
    g_assert_cmpstr(e2->kind, ==, "command");
    g_assert_nonnull(strstr(e2->body, "&mcp demo.search"));
    g_assert_nonnull(strstr(e2->body, "\"query\": \"colosseum\""));
    g_assert_cmpstr(e3->kind, ==, "out");

    // 2. Separated Packs & Agents + forced pack enable/disable (built-in & custom) + skills.
    ProtocolProfile *prof = profile_new_default();
    char err[256] = {0};
    const char *pack_a =
        "return { name = 'helper-pack', description = 'Helper', enabled = false,\n"
        "  commands = { greet = { signature = '&greet <who>', description = 'Greet',\n"
        "    header = true, run = function(ctx) return colo.ok('hi ' .. ctx.arg) end } } }\n";
    const char *pack_b =
        "return { name = 'extra-pack', description = 'Extra', enabled = true,\n"
        "  commands = { pingx = { signature = '&pingx', description = 'Ping',\n"
        "    run = function(ctx) return colo.ok('pong') end } } }\n";
    const char *agent_lua =
        "return {\n"
        "  name = 'auditor', agent = true, description = 'Security auditor',\n"
        "  agent_name = 'Sentinel', role = 'a security auditor',\n"
        "  system_prompt = 'Audit carefully.',\n"
        "  enable_packs = { 'fs', 'helper-pack' },\n"
        "  disable_packs = { 'exec', 'extra-pack' },\n"
        "  skills = { ['audit-rule'] = { summary = 'Audit checklist', body = 'Check bounds.' } }\n"
        "}\n";
    g_autofree char *n1 = NULL;
    g_autofree char *n2 = NULL;
    g_autofree char *n3 = NULL;
    g_assert_true(profile_install_pack_content(prof, "helper-pack.lua", pack_a, NULL, &n1, err, sizeof err));
    g_assert_true(profile_install_pack_content(prof, "extra-pack.lua", pack_b, NULL, &n2, err, sizeof err));
    g_assert_true(profile_install_agent_content(prof, "auditor.lua", agent_lua, NULL, &n3, err, sizeof err));
    g_assert_cmpstr(n1, ==, "helper-pack");
    g_assert_cmpstr(n2, ==, "extra-pack");
    g_assert_cmpstr(n3, ==, "auditor");

    // Verify separate folders on disk.
    g_autofree char *p_pack = g_build_filename(tmp, "colosseum", "packs", "helper-pack.lua", NULL);
    g_autofree char *p_agent = g_build_filename(tmp, "colosseum", "agents", "auditor.lua", NULL);
    g_assert_true(g_file_test(p_pack, G_FILE_TEST_IS_REGULAR));
    g_assert_true(g_file_test(p_agent, G_FILE_TEST_IS_REGULAR));

    // Before activating auditor, agent skill is NOT exposed.
    g_assert_null(profile_find_addon_skill(prof, "audit-rule"));

    // Activate auditor: forced packs apply to both built-in & custom packs, unlisted packs stay toggleable!
    g_assert_true(profile_set_agent(prof, "auditor"));
    g_assert_cmpstr(prof->agent_name, ==, "Sentinel");
    g_assert_cmpint(profile_pack_forced_state(prof, "fs"), ==, 1);
    g_assert_cmpint(profile_pack_forced_state(prof, "helper-pack"), ==, 1);
    g_assert_cmpint(profile_pack_forced_state(prof, "exec"), ==, -1);
    g_assert_cmpint(profile_pack_forced_state(prof, "extra-pack"), ==, -1);
    g_assert_cmpint(profile_pack_forced_state(prof, "web"), ==, 0);
    g_assert_true(profile_find_pack(prof, "helper-pack")->enabled);
    g_assert_false(profile_find_pack(prof, "extra-pack")->enabled);
    g_assert_true(profile_find_pack(prof, "fs")->enabled);
    g_assert_false(profile_find_pack(prof, "exec")->enabled);
    g_assert_nonnull(profile_find_addon_skill(prof, "audit-rule"));

    // 3. Server API: separated /api/agents & /api/packs, forced toggle 403 vs non-forced 200,
    //    /compact zero deadlock, /api/packs/validate, and sandboxed /api/packs/ai-build!
    MockLlm llm;
    mock_llm_start(
        &llm,
        "&set_draft demo.lua\\n"
        "return {\\n"
        "  name = 'demo',\\n"
        "  description = 'Demo AI pack',\\n"
        "  commands = {\\n"
        "    hi = { signature = '&hi', description = 'Say hi', run = function(ctx) return colo.ok('yo') end }\\n"
        "  }\\n"
        "}\\n"
        "&end\\n");
    llm.second_content = "&final\\nBuilt demo pack with &hi.\\n&end\\n";
    ColoConfig *cfg = mock_llm_config(&llm);
    ColoServerConfig opts = {.host = "127.0.0.1", .port = 0, .api_only = true};
    ColoServer *srv = colo_server_new(&s, cfg, prof, &opts, err, sizeof err);
    g_assert_nonnull(srv);
    g_assert_true(colo_server_start_async(srv));
    int port = colo_server_port(srv);

    g_autofree char *r = NULL;
    g_autofree char *u_packs = g_strdup_printf("http://127.0.0.1:%d/api/packs", port);
    g_assert_cmpint(test_http_call("GET", u_packs, NULL, NULL, &r), ==, 200);
    g_assert_nonnull(strstr(r, "\"helper-pack\""));
    g_assert_nonnull(strstr(r, "\"forced\":\"on\""));
    g_assert_nonnull(strstr(r, "\"forced\":\"off\""));
    g_clear_pointer(&r, g_free);

    g_autofree char *u_agents = g_strdup_printf("http://127.0.0.1:%d/api/agents", port);
    g_assert_cmpint(test_http_call("GET", u_agents, NULL, NULL, &r), ==, 200);
    g_assert_nonnull(strstr(r, "\"auditor\""));
    g_assert_nonnull(strstr(r, "\"force_enable_packs\":\"fs,helper-pack\""));
    g_clear_pointer(&r, g_free);

    // Forced pack cannot be toggled (403); non-forced pack CAN be toggled (200)!
    g_autofree char *u_exec = g_strdup_printf("http://127.0.0.1:%d/api/packs/exec", port);
    g_assert_cmpint(test_http_call("PATCH", u_exec, "{\"enabled\":true}", NULL, &r), ==, 403);
    g_clear_pointer(&r, g_free);
    g_autofree char *u_web = g_strdup_printf("http://127.0.0.1:%d/api/packs/web", port);
    g_assert_cmpint(test_http_call("PATCH", u_web, "{\"enabled\":false}", NULL, &r), ==, 200);
    g_clear_pointer(&r, g_free);

    // Compact must complete cleanly without deadlocking srv->lock!
    g_autofree char *u_compact =
        g_strdup_printf("http://127.0.0.1:%d/api/sessions/%d/compact", port, s.id);
    g_assert_cmpint(test_http_call("POST", u_compact, "{}", NULL, &r), ==, 200);
    g_assert_nonnull(strstr(r, "\"ok\":true"));
    g_clear_pointer(&r, g_free);

    // Validate endpoint checks valid and invalid Lua syntax.
    g_autofree char *u_val = g_strdup_printf("http://127.0.0.1:%d/api/packs/validate", port);
    g_assert_cmpint(test_http_call("POST", u_val,
                                   "{\"filename\":\"bad.lua\",\"content\":\"return { broken = \"}",
                                   NULL, &r),
                    ==, 200);
    g_assert_nonnull(strstr(r, "\"valid\":false"));
    g_clear_pointer(&r, g_free);

    // AI Pack Builder runs scoped agent with &set_draft + validation and returns valid draft!
    g_atomic_int_set(&llm.reqs, 0);
    g_autofree char *u_ai = g_strdup_printf("http://127.0.0.1:%d/api/packs/ai-build", port);
    g_assert_cmpint(test_http_call("POST", u_ai,
                                   "{\"prompt\":\"Make a demo Lua pack\",\"kind\":\"pack\",\"format\":\"lua\"}",
                                   NULL, &r),
                    ==, 200);
    g_assert_nonnull(strstr(r, "\"ok\":true"));
    g_assert_nonnull(strstr(r, "\"valid\":true"));
    g_assert_nonnull(strstr(r, "\"pack_name\":\"demo\""));
    g_assert_nonnull(strstr(r, "\"hi\""));
    g_clear_pointer(&r, g_free);

    // Delete custom agent via /api/agents/:name cleanly restores coding.
    g_autofree char *u_del_a = g_strdup_printf("http://127.0.0.1:%d/api/agents/auditor", port);
    g_assert_cmpint(test_http_call("DELETE", u_del_a, NULL, NULL, &r), ==, 200);
    g_assert_nonnull(strstr(r, "\"coding\""));
    g_assert_false(g_file_test(p_agent, G_FILE_TEST_EXISTS));
    g_clear_pointer(&r, g_free);

    colo_server_free(srv);
    profile_free(prof);
    config_free(cfg);
    session_close(&s);
    mock_llm_stop(&llm);
    if (saved_xdg) {
        g_setenv("XDG_CONFIG_HOME", saved_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
}

static void v163_global_skills_and_frontmatter_test(void) {
    g_autofree char *tmp = g_dir_make_tmp("colo-v163-skills-XXXXXX", NULL);
    const char *old_xdg = g_getenv("XDG_CONFIG_HOME");
    g_autofree char *saved_xdg = old_xdg ? g_strdup(old_xdg) : NULL;
    g_setenv("XDG_CONFIG_HOME", tmp, TRUE);

    // 1. Create a global Claude-style folder skill (frontend-design/SKILL.md) with multiline YAML
    //    frontmatter + companion references/ directory, AND a global flat skill with YAML name:.
    g_autofree char *gskills = profile_skills_dir();
    g_autofree char *fd_dir = g_build_filename(gskills, "frontend-design", NULL);
    g_autofree char *fd_refs = g_build_filename(fd_dir, "references", NULL);
    g_assert_cmpint(g_mkdir_with_parents(fd_refs, 0700), ==, 0);
    g_autofree char *fd_md = g_build_filename(fd_dir, "SKILL.md", NULL);
    const char *fd_src =
        "---\n"
        "name: frontend-design\n"
        "description: >\n"
        "  Create distinctive, production-grade frontend interfaces\n"
        "  with high design quality.\n"
        "license: MIT\n"
        "---\n\n"
        "# Frontend Design\n"
        "Use bold typography and cohesive palettes.\n";
    g_assert_true(g_file_set_contents(fd_md, fd_src, -1, NULL));
    g_autofree char *fd_ref_file = g_build_filename(fd_refs, "palette.md", NULL);
    g_assert_true(g_file_set_contents(fd_ref_file, "Vesper palette", -1, NULL));

    g_autofree char *flat_md = g_build_filename(gskills, "custom-file-name.md", NULL);
    const char *flat_src =
        "---\n"
        "name: rust-audit\n"
        "description: \"Check unsafe blocks and lifetime soundness\"\n"
        "---\n"
        "Always review unsafe invariants.\n";
    g_assert_true(g_file_set_contents(flat_md, flat_src, -1, NULL));

    // Global skills MUST appear even when PACK_FS is disabled (as long as &skill is enabled)!
    ProtocolProfile *no_fs = profile_new_default();
    profile_set_pack_enabled(no_fs, "fs", false);
    g_autofree char *listed = tools_list_skills_for_profile(tmp, no_fs);
    g_assert_nonnull(strstr(listed, "frontend-design: Create distinctive, production-grade frontend interfaces with high design quality."));
    g_assert_nonnull(strstr(listed, "rust-audit: Check unsafe blocks and lifetime soundness"));
    g_assert_null(strstr(listed, "frontend-design: ---"));

    // Load global folder skill via &skill: strips YAML frontmatter and lists bundled companion dir!
    int rfd = workspace_open_root(tmp);
    g_assert_cmpint(rfd, >=, 0);
    ToolContext *tc = tool_context_new(rfd, tmp);
    const char *kind = NULL;
    Block sb1 = {.name = "skill", .argument = "frontend-design", .body = g_string_new("")};
    g_autofree char *out1 = tool_execute_with_profile(tc, no_fs, &sb1, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(out1, "# Frontend Design"));
    g_assert_nonnull(strstr(out1, "Use bold typography"));
    g_assert_null(strstr(out1, "license: MIT"));
    g_assert_nonnull(strstr(out1, "Bundled files: references/"));
    g_string_free(sb1.body, true);

    // Load global flat skill by its YAML frontmatter `name:` (rust-audit) even though filename differs!
    Block sb2 = {.name = "skill", .argument = "rust-audit", .body = g_string_new("")};
    g_autofree char *out2 = tool_execute_with_profile(tc, no_fs, &sb2, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(out2, "Always review unsafe invariants."));
    g_string_free(sb2.body, true);

    // 2. Workspace skill overrides global skill with the same name when FS is enabled.
    g_autofree char *wskills = profile_workspace_skills_dir(tmp);
    g_assert_cmpint(g_mkdir_with_parents(wskills, 0700), ==, 0);
    g_autofree char *ws_fd = g_build_filename(wskills, "frontend-design.md", NULL);
    g_assert_true(g_file_set_contents(ws_fd, "# Workspace Frontend Override\nLocal rules win.\n",
                                      -1, NULL));
    ProtocolProfile *full_p = profile_new_default();
    Block sb3 = {.name = "skill", .argument = "frontend-design", .body = g_string_new("")};
    g_autofree char *out3 = tool_execute_with_profile(tc, full_p, &sb3, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(out3, "Local rules win."));
    g_assert_null(strstr(out3, "Use bold typography"));
    g_string_free(sb3.body, true);

    // 3. HTTP /api/skills CRUD (list, install raw SKILL.md via YAML name, read source, delete file & folder).
    Session s;
    g_assert_true(session_open(&s, tmp, ":memory:"));
    ColoConfig *cfg = config_load();
    ColoServerConfig opts = {.host = "127.0.0.1", .port = 0, .api_only = true};
    char err[256] = {0};
    ColoServer *srv = colo_server_new(&s, cfg, full_p, &opts, err, sizeof err);
    g_assert_nonnull(srv);
    g_assert_true(colo_server_start_async(srv));
    int port = colo_server_port(srv);

    g_autofree char *r = NULL;
    g_autofree char *u_sk = g_strdup_printf("http://127.0.0.1:%d/api/skills", port);
    g_assert_cmpint(test_http_call("GET", u_sk, NULL, NULL, &r), ==, 200);
    g_assert_nonnull(strstr(r, "\"skills_dir\""));
    g_assert_nonnull(strstr(r, "\"rust-audit\""));
    g_assert_nonnull(strstr(r, "\"frontend-design\""));
    g_clear_pointer(&r, g_free);

    g_autofree char *u_inst = g_strdup_printf("http://127.0.0.1:%d/api/skills/install", port);
    g_assert_cmpint(
        test_http_call("POST", u_inst,
                       "{\"filename\":\"SKILL.md\",\"scope\":\"global\",\"content\":"
                       "\"---\\nname: ui-craft\\ndescription: Craft crisp UIs\\n---\\n# UI Craft\\nBody here.\\n\"}",
                       NULL, &r),
        ==, 200);
    g_assert_nonnull(strstr(r, "\"installed\":\"ui-craft\""));
    g_clear_pointer(&r, g_free);

    g_autofree char *u_src =
        g_strdup_printf("http://127.0.0.1:%d/api/skills/ui-craft/source?scope=global", port);
    g_assert_cmpint(test_http_call("GET", u_src, NULL, NULL, &r), ==, 200);
    g_assert_nonnull(strstr(r, "Craft crisp UIs"));
    g_assert_nonnull(strstr(r, "\"readonly\":false"));
    g_clear_pointer(&r, g_free);

    g_autofree char *u_bi = g_strdup_printf(
        "http://127.0.0.1:%d/api/skills/colosseum-authoring/source?scope=builtin", port);
    g_assert_cmpint(test_http_call("GET", u_bi, NULL, NULL, &r), ==, 200);
    g_assert_nonnull(strstr(r, "\"source\":\"builtin\""));
    g_assert_nonnull(strstr(r, "\"readonly\":true"));
    g_assert_nonnull(strstr(r, "colosseum-authoring"));
    g_clear_pointer(&r, g_free);

    g_autofree char *u_br =
        g_strdup_printf("http://127.0.0.1:%d/api/skills/browser/source?scope=builtin", port);
    g_assert_cmpint(test_http_call("GET", u_br, NULL, NULL, &r), ==, 200);
    g_assert_nonnull(strstr(r, "\"source\":\"builtin\""));
    g_assert_nonnull(strstr(r, "\"readonly\":true"));
    g_assert_nonnull(strstr(r, "Headless CDP"));
    g_clear_pointer(&r, g_free);

    g_autofree char *u_del_flat =
        g_strdup_printf("http://127.0.0.1:%d/api/skills/ui-craft?scope=global", port);
    g_assert_cmpint(test_http_call("DELETE", u_del_flat, NULL, NULL, &r), ==, 200);
    g_assert_nonnull(strstr(r, "\"ok\":true"));
    g_clear_pointer(&r, g_free);

    g_autofree char *u_del_dir =
        g_strdup_printf("http://127.0.0.1:%d/api/skills/frontend-design?scope=global", port);
    g_assert_cmpint(test_http_call("DELETE", u_del_dir, NULL, NULL, &r), ==, 200);
    g_assert_nonnull(strstr(r, "\"ok\":true"));
    g_assert_false(g_file_test(fd_dir, G_FILE_TEST_EXISTS));
    g_clear_pointer(&r, g_free);

    // 4. Unified Claude SKILL.md format inside INI (`body = |`) and Lua list (`skills = { [[...]] }`)
    //    auto-extracts name + description from YAML frontmatter and strips frontmatter on &skill load.
    const char *ml_ini =
        "[pack]\n"
        "name = ops-ml\n"
        "description = Multiline INI Claude skill test\n"
        "enabled = true\n\n"
        "[skill.runbook]\n"
        "body = |\n"
        "  ---\n"
        "  name: runbook\n"
        "  description: Incident triage runbook\n"
        "  ---\n\n"
        "  # Incident Runbook\n\n"
        "  1. Inspect logs.\n"
        "  2. Verify rollback path.\n";
    g_autofree char *ml_ini_name = NULL;
    g_assert_true(profile_install_pack_content(full_p, "ops-ml.ini", ml_ini, NULL, &ml_ini_name,
                                               err, sizeof err));
    const AddonSkill *rb_sk = profile_find_addon_skill(full_p, "runbook");
    g_assert_nonnull(rb_sk);
    g_assert_cmpstr(rb_sk->summary, ==, "Incident triage runbook");
    Block sb_rb = {.name = "skill", .argument = "runbook", .body = g_string_new("")};
    g_autofree char *out_rb = tool_execute_with_profile(tc, full_p, &sb_rb, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(out_rb, "# Incident Runbook\n\n1. Inspect logs.\n2. Verify rollback path."));
    g_assert_null(strstr(out_rb, "description: Incident triage runbook"));
    g_string_free(sb_rb.body, true);

    const char *ml_lua =
        "return {\n"
        "  name = 'design-kit', description = 'Unified Claude Lua skill list', enabled = true,\n"
        "  skills = {\n"
        "    [[\n"
        "---\n"
        "name: ui-guide\n"
        "description: Detailed UI rubric for design audits\n"
        "---\n\n"
        "# UI Guide\n\n"
        "- Strong typography hierarchy.\n"
        "- Cohesive contrast tokens.\n"
        "]]\n"
        "  }\n"
        "}\n";
    g_autofree char *ml_lua_name = NULL;
    g_assert_true(profile_install_pack_content(full_p, "design-kit.lua", ml_lua, NULL,
                                               &ml_lua_name, err, sizeof err));
    const AddonSkill *ui_sk = profile_find_addon_skill(full_p, "ui-guide");
    g_assert_nonnull(ui_sk);
    g_assert_cmpstr(ui_sk->summary, ==, "Detailed UI rubric for design audits");
    Block sb_ui = {.name = "skill", .argument = "ui-guide", .body = g_string_new("")};
    g_autofree char *out_ui = tool_execute_with_profile(tc, full_p, &sb_ui, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(out_ui, "# UI Guide"));
    g_assert_nonnull(strstr(out_ui, "Cohesive contrast tokens."));
    g_assert_null(strstr(out_ui, "name: ui-guide"));
    g_string_free(sb_ui.body, true);

    colo_server_free(srv);
    config_free(cfg);
    session_close(&s);
    tool_context_free(tc);
    workspace_close_root(rfd);
    profile_free(full_p);
    profile_free(no_fs);
    if (saved_xdg) {
        g_setenv("XDG_CONFIG_HOME", saved_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
}

static void self_modification_test(void) {
    g_autofree char *tmp = g_dir_make_tmp("colo-selfmod-XXXXXX", NULL);
    g_assert_nonnull(tmp);
    const char *old_xdg = g_getenv("XDG_CONFIG_HOME");
    g_autofree char *saved_xdg = old_xdg ? g_strdup(old_xdg) : NULL;
    g_setenv("XDG_CONFIG_HOME", tmp, TRUE);

    // 1. Built-in colosseum-authoring skill is always listed/loadable even with FS pack off.
    ProtocolProfile *prof = profile_new_default();
    profile_set_pack_enabled(prof, "fs", false);
    g_autofree char *listed = tools_list_skills_for_profile(tmp, prof);
    g_assert_nonnull(strstr(listed, "colosseum-authoring:"));
    int rfd = workspace_open_root(tmp);
    g_assert_cmpint(rfd, >=, 0);
    ToolContext *tc = tool_context_new(rfd, tmp);
    const char *kind = NULL;
    Block author = {.name = "skill", .argument = "colosseum-authoring", .body = g_string_new("")};
    g_autofree char *guide = tool_execute_with_profile(tc, prof, &author, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(guide, "# Colosseum Authoring Skill"));
    g_assert_nonnull(strstr(guide, "skill_save"));
    g_assert_nonnull(strstr(guide, "agent_save"));
    g_assert_nonnull(strstr(guide, "NEVER activate"));
    g_string_free(author.body, true);
    profile_free(prof);

    // 2. Agent self-modification commands through the live runtime.
    Session s;
    g_assert_true(session_open(&s, tmp, ":memory:"));
    ColoConfig *cfg = config_load();
    g_free(cfg->base_url);
    cfg->base_url = g_strdup(""); // offline: only direct self-modification calls
    Agent *a = agent_new(&s, cfg, NULL);
    const char *cmds[] = {"skill", "skill_save", "skill_delete", "pack_save", "pack_enable",
                          "agent_save"};
    for (size_t i = 0; i < G_N_ELEMENTS(cmds); i++) {
        g_assert_true(profile_has_command(a->profile, cmds[i]));
    }
    g_autofree char *init_prompt = prompt_build(a->profile);
    g_assert_nonnull(strstr(init_prompt, "&skill_save <name>"));
    g_assert_nonnull(strstr(init_prompt, "&pack_save <name>"));
    g_assert_nonnull(strstr(init_prompt, "&agent_save <name>"));

    // 2a. skill_save: global scope, immediately loadable, frontmatter mismatch rejected.
    const char *skill_md =
        "---\n"
        "name: check-queue\n"
        "description: Verify queue behavior\n"
        "---\n"
        "\n"
        "# Check Queue\n"
        "\n"
        "1. Test one queued item.\n";
    Block sk_save = {.name = "skill_save",
                     .argument = "check-queue scope=global",
                     .body = g_string_new(skill_md)};
    g_autofree char *sk_save_out = agent_exec_runtime_command(a, &sk_save, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(sk_save_out, "saved"));
    g_string_free(sk_save.body, true);
    Block sk_load = {.name = "skill", .argument = "check-queue", .body = g_string_new("")};
    g_autofree char *sk_body = agent_exec_runtime_command(a, &sk_load, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(sk_body, "Test one queued item."));
    g_assert_null(strstr(sk_body, "description: Verify queue behavior"));
    g_string_free(sk_load.body, true);
    Block sk_bad = {.name = "skill_save",
                    .argument = "mismatch-name scope=global",
                    .body = g_string_new(skill_md)};
    g_autofree char *sk_bad_out = agent_exec_runtime_command(a, &sk_bad, NULL, &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(sk_bad_out, "does not match"));
    g_string_free(sk_bad.body, true);

    // Workspace-scoped skill save + delete.
    Block wsk_save = {.name = "skill_save",
                      .argument = "ws-note scope=workspace",
                      .body = g_string_new("---\nname: ws-note\ndescription: Workspace note\n"
                                           "---\n\n# Workspace Note\n\nLocal only.\n")};
    g_autofree char *wsk_out = agent_exec_runtime_command(a, &wsk_save, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(wsk_out, "saved (workspace scope)"));
    g_string_free(wsk_save.body, true);
    g_autofree char *wsk_dir = profile_workspace_skills_dir(tmp);
    g_autofree char *wsk_file = g_build_filename(wsk_dir, "ws-note.md", NULL);
    g_assert_true(g_file_test(wsk_file, G_FILE_TEST_IS_REGULAR));
    Block wsk_del = {.name = "skill_delete",
                     .argument = "ws-note scope=workspace",
                     .body = g_string_new("")};
    g_autofree char *wsk_del_out = agent_exec_runtime_command(a, &wsk_del, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(wsk_del_out, "deleted"));
    g_assert_false(g_file_test(wsk_file, G_FILE_TEST_EXISTS));
    g_string_free(wsk_del.body, true);

    // 2b. pack_save INI: validated, installed, live-enabled without changing the cached prefix.
    const LlmMessage *sys_msg = a->history->pdata[0];
    g_autofree char *prefix_before = g_strdup(sys_msg->content);
    const char *ini_pack =
        "[pack]\n"
        "name = demo-pack\n"
        "description = Demo pack\n"
        "enabled = true\n"
        "instructions = Use &demo before answering.\n"
        "\n"
        "[command.demo]\n"
        "signature = &demo <x>\n"
        "description = Echo through event handler.\n"
        "header = true\n"
        "handler = event\n"
        "reply = demo-ok\n";
    Block pk_save = {.name = "pack_save",
                     .argument = "demo-pack format=ini",
                     .body = g_string_new(ini_pack)};
    g_autofree char *pk_out = agent_exec_runtime_command(a, &pk_save, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(pk_out, "live: enabled"));
    g_string_free(pk_save.body, true);
    PackInfo *dp = profile_find_pack(a->profile, "demo-pack");
    g_assert_nonnull(dp);
    g_assert_false(dp->is_agent);
    g_assert_true(dp->enabled);
    g_assert_true(profile_has_command(a->profile, "demo"));
    g_autofree char *prompt_pack = prompt_build(a->profile);
    g_assert_nonnull(strstr(prompt_pack, "&demo <x>"));
    g_assert_nonnull(strstr(prompt_pack, "Use &demo before answering."));
    // Live pack activation must not rewrite the system prefix (that would invalidate the KV cache);
    // the new command/instructions are delivered as a runtime delta in the tool result instead.
    g_assert_cmpstr(sys_msg->content, ==, prefix_before);
    g_assert_null(strstr(sys_msg->content, "&demo <x>"));
    g_assert_nonnull(strstr(pk_out, "Runtime pack update"));
    g_assert_nonnull(strstr(pk_out, "&demo <x>"));
    g_assert_nonnull(strstr(pk_out, "Use &demo before answering."));
    Block demo_blk = {.name = "demo", .argument = "hi", .body = g_string_new("")};
    g_autofree char *demo_out = tool_execute_with_profile(a->tools, a->profile, &demo_blk, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(demo_out, "demo-ok"));
    g_string_free(demo_blk.body, true);

    // pack_enable toggles live both ways; built-in and custom agent packs are rejected.
    Block pk_off = {.name = "pack_enable",
                    .argument = "demo-pack off",
                    .body = g_string_new("")};
    g_autofree char *pk_off_out = agent_exec_runtime_command(a, &pk_off, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(pk_off_out, "disabled (live)"));
    g_assert_nonnull(strstr(pk_off_out, "disabled commands:"));
    g_assert_nonnull(strstr(pk_off_out, "&demo <x>"));
    g_assert_false(profile_has_command(a->profile, "demo"));
    g_autofree char *prompt_off = prompt_build(a->profile);
    g_assert_null(strstr(prompt_off, "&demo <x>"));
    g_string_free(pk_off.body, true);
    Block pk_on = {.name = "pack_enable", .argument = "demo-pack", .body = g_string_new("")};
    g_autofree char *pk_on_out = agent_exec_runtime_command(a, &pk_on, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(pk_on_out, "enabled (live)"));
    g_assert_nonnull(strstr(pk_on_out, "available commands:"));
    g_assert_true(profile_has_command(a->profile, "demo"));
    g_string_free(pk_on.body, true);
    Block builtin_toggle = {.name = "pack_enable",
                            .argument = "web off",
                            .body = g_string_new("")};
    g_autofree char *bt_out = agent_exec_runtime_command(a, &builtin_toggle, NULL, &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(bt_out, "built-in"));
    g_string_free(builtin_toggle.body, true);
    g_assert_true(profile_has_command(a->profile, "web"));

    // 2c. pack_save rejects agent manifests without installing them.
    const char *agent_lua =
        "return {\n"
        "  name = 'writer',\n"
        "  agent = true,\n"
        "  description = 'Technical writer',\n"
        "  agent_name = 'Scribe',\n"
        "  role = 'a writer',\n"
        "  system_prompt = 'You are Scribe.',\n"
        "}\n";
    Block pk_agent = {.name = "pack_save",
                      .argument = "writer format=lua",
                      .body = g_string_new(agent_lua)};
    g_autofree char *pk_agent_out = agent_exec_runtime_command(a, &pk_agent, NULL, &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(pk_agent_out, "agent"));
    g_assert_null(profile_find_pack(a->profile, "writer"));
    g_string_free(pk_agent.body, true);

    // 2d. agent_save saves ONLY: inactive, active_agent unchanged, pack_enable refused.
    Block ag_save = {.name = "agent_save",
                     .argument = "writer format=lua",
                     .body = g_string_new(agent_lua)};
    g_autofree char *ag_out = agent_exec_runtime_command(a, &ag_save, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(ag_out, "NOT activated"));
    g_assert_nonnull(strstr(ag_out, "/agent writer"));
    g_string_free(ag_save.body, true);
    PackInfo *wp = profile_find_pack(a->profile, "writer");
    g_assert_nonnull(wp);
    g_assert_true(wp->is_agent);
    g_assert_false(wp->enabled);
    g_assert_cmpstr(a->profile->active_agent, ==, "coding");
    g_autofree char *prompt_agent = prompt_build(a->profile);
    g_assert_null(strstr(prompt_agent, "You are Scribe."));
    Block ag_on = {.name = "pack_enable", .argument = "writer", .body = g_string_new("")};
    g_autofree char *ag_on_out = agent_exec_runtime_command(a, &ag_on, NULL, &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(ag_on_out, "never activated live"));
    g_assert_false(wp->enabled);
    g_assert_cmpstr(a->profile->active_agent, ==, "coding");
    g_string_free(ag_on.body, true);

    // 2e. pack_save Lua with enable=false, then pack_enable activates it live (and persists).
    Block dp_off = {.name = "pack_enable", .argument = "demo-pack off", .body = g_string_new("")};
    g_autofree char *dp_off_out = agent_exec_runtime_command(a, &dp_off, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(dp_off_out, "persisted to"));
    g_string_free(dp_off.body, true);

    const char *lua_pack =
        "return {\n"
        "  name = 'lua-kit',\n"
        "  description = 'Lua kit',\n"
        "  commands = {\n"
        "    lua_echo = {\n"
        "      signature = '&lua_echo <text>',\n"
        "      description = 'Echo text via Lua.',\n"
        "      header = true,\n"
        "      run = function(ctx) return colo.ok('echo:' .. ctx.arg) end,\n"
        "    },\n"
        "  },\n"
        "}\n";
    Block lp_save = {.name = "pack_save",
                     .argument = "lua-kit format=lua enable=false",
                     .body = g_string_new(lua_pack)};
    g_autofree char *lp_out = agent_exec_runtime_command(a, &lp_save, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(lp_out, "live: disabled"));
    g_string_free(lp_save.body, true);
    PackInfo *lp = profile_find_pack(a->profile, "lua-kit");
    g_assert_nonnull(lp);
    g_assert_false(lp->enabled);
    g_assert_false(profile_has_command(a->profile, "lua_echo"));

    // pack_enable list shows both disabled custom packs (demo-pack and lua-kit).
    Block pk_list = {.name = "pack_enable", .argument = "list", .body = g_string_new("")};
    g_autofree char *pk_list_out = agent_exec_runtime_command(a, &pk_list, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(pk_list_out, "demo-pack [disabled"));
    g_assert_nonnull(strstr(pk_list_out, "lua-kit [disabled"));
    g_string_free(pk_list.body, true);

    // Reload a fresh profile from disk and confirm both persisted as disabled + appear in §env.
    {
        ProtocolProfile *reloaded = profile_new_default();
        profile_load_default_packs(reloaded, tmp);
        PackInfo *rdp = profile_find_pack(reloaded, "demo-pack");
        PackInfo *rlp = profile_find_pack(reloaded, "lua-kit");
        g_assert_nonnull(rdp);
        g_assert_nonnull(rlp);
        g_assert_false(rdp->enabled);
        g_assert_false(rlp->enabled);
        Session s2;
        g_assert_true(session_open(&s2, tmp, ":memory:"));
        g_assert_true(session_note(&s2, "hi"));
        Agent *a2 = agent_new(&s2, cfg, reloaded);
        agent_rebuild_from_session(a2);
        bool saw_env_packs = false;
        for (guint i = 0; a2->history && i < a2->history->len; i++) {
            const LlmMessage *m = a2->history->pdata[i];
            if (m && m->content && strstr(m->content, "§env") &&
                strstr(m->content, "\npacks:\n") &&
                strstr(m->content, "demo-pack [disabled]")) {
                saw_env_packs = true;
                break;
            }
        }
        g_assert_true(saw_env_packs);
        agent_free(a2);
        session_close(&s2);
    }

    Block lp_on = {.name = "pack_enable", .argument = "lua-kit", .body = g_string_new("")};
    g_autofree char *lp_on_out = agent_exec_runtime_command(a, &lp_on, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(lp_on_out, "enabled (live)"));
    g_assert_nonnull(strstr(lp_on_out, "persisted to"));
    g_assert_true(profile_has_command(a->profile, "lua_echo"));
    Block echo_blk = {.name = "lua_echo", .argument = "hi", .body = g_string_new("")};
    g_autofree char *echo_out = tool_execute_with_profile(a->tools, a->profile, &echo_blk, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(echo_out, "echo:hi"));
    g_string_free(lp_on.body, true);
    g_string_free(echo_blk.body, true);

    // Confirm lua-kit stayed enabled on disk across reload.
    {
        ProtocolProfile *reloaded2 = profile_new_default();
        profile_load_default_packs(reloaded2, tmp);
        PackInfo *rlp2 = profile_find_pack(reloaded2, "lua-kit");
        g_assert_nonnull(rlp2);
        g_assert_true(rlp2->enabled);
        profile_free(reloaded2);
    }

    // 2f. mcp_save and mcp_enable must preserve the cached system prompt prefix (KV cache).
    const char *mcp_json = "{\"description\":\"Echo MCP\",\"command\":\"echo\",\"args\":[\"ok\"]}";
    Block ms_blk = {.name = "mcp_save",
                    .argument = "kv-mcp scope=workspace enable=true",
                    .body = g_string_new(mcp_json)};
    g_autofree char *ms_out = agent_exec_runtime_command(a, &ms_blk, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(ms_out, "Runtime MCP update"));
    g_assert_nonnull(strstr(ms_out, "KV cache"));
    g_assert_cmpstr(sys_msg->content, ==, prefix_before);
    g_string_free(ms_blk.body, true);

    Block me_off = {.name = "mcp_enable",
                    .argument = "kv-mcp off",
                    .body = g_string_new("")};
    g_autofree char *me_off_out = agent_exec_runtime_command(a, &me_off, NULL, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(me_off_out, "Runtime MCP update"));
    g_assert_nonnull(strstr(me_off_out, "DISABLED"));
    g_assert_nonnull(strstr(me_off_out, "KV cache"));
    g_assert_cmpstr(sys_msg->content, ==, prefix_before);
    g_string_free(me_off.body, true);

    agent_free(a);
    config_free(cfg);
    session_close(&s);
    tool_context_free(tc);
    workspace_close_root(rfd);
    if (saved_xdg) {
        g_setenv("XDG_CONFIG_HOME", saved_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
}

static bool str_arr_has(GPtrArray *arr, const char *val) {
    if (!arr) return false;
    for (guint i = 0; i < arr->len; i++) {
        if (g_strcmp0(arr->pdata[i], val) == 0) return true;
    }
    return false;
}

typedef struct {
    test_sock_t lfd;
    volatile gint stop;
    int max_rejects;
    int xhigh_rejects;
} MockEffortSrv;

static gpointer mock_effort_thread(gpointer data) {
    MockEffortSrv *ms = data;
    while (!g_atomic_int_get(&ms->stop)) {
        struct pollfd pfd = {.fd = ms->lfd, .events = TEST_POLLIN};
        if (test_sock_poll(&pfd, 1, 50) <= 0) continue;
        test_sock_t cfd = accept(ms->lfd, NULL, NULL);
        if (cfd == TEST_INVALID_SOCK) continue;
        char buf[16384] = {0};
        int n = (int)test_sock_read(cfd, buf, sizeof buf - 1);
        if (n > 0) {
            if (strstr(buf, "\"reasoning_effort\":\"max\"")) {
                g_atomic_int_inc(&ms->max_rejects);
                const char *err = "{\"error\":{\"message\":\"Invalid reasoning_effort value: max\"}}";
                g_autofree char *http = g_strdup_printf(
                    "HTTP/1.1 400 Bad Request\r\nContent-Type: application/json\r\n"
                    "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                    strlen(err), err);
                test_sock_write_all(cfd, http, strlen(http));
            } else if (strstr(buf, "\"reasoning_effort\":\"xhigh\"")) {
                g_atomic_int_inc(&ms->xhigh_rejects);
                const char *err = "{\"error\":{\"message\":\"Invalid reasoning_effort value: xhigh\"}}";
                g_autofree char *http = g_strdup_printf(
                    "HTTP/1.1 400 Bad Request\r\nContent-Type: application/json\r\n"
                    "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                    strlen(err), err);
                test_sock_write_all(cfd, http, strlen(http));
            } else {
                const char *sse =
                    "data: {\"choices\":[{\"delta\":{\"content\":\"ok\"},\"finish_reason\":\"stop\"}]}\n\n"
                    "data: [DONE]\n\n";
                g_autofree char *http = g_strdup_printf(
                    "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                    "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                    strlen(sse), sse);
                test_sock_write_all(cfd, http, strlen(http));
            }
        }
        test_sock_close(cfd);
    }
    return NULL;
}

static void effort_levels_and_downgrade_test(void) {
    ColoConfig *cfg = g_new0(ColoConfig, 1);
    cfg->provider_kind = g_strdup("anthropic");
    cfg->base_url = g_strdup("https://api.anthropic.com/v1");
    cfg->model = g_strdup("claude-opus-4-6");
    cfg->effort = g_strdup("medium");
    cfg->recent_models = g_ptr_array_new_with_free_func(g_free);
    cfg->providers = g_ptr_array_new();
    g_autoptr(GPtrArray) claude_eff = llm_supported_effort_levels(cfg);
    g_assert_true(str_arr_has(claude_eff, "max"));
    g_assert_true(str_arr_has(claude_eff, "medium"));

    g_free(cfg->provider_kind);
    g_free(cfg->base_url);
    g_free(cfg->model);
    models_db_set_override("gpt-5.2-codex", 400000u, 128000u,
                           (uint16_t)(MODEL_FLAG_REASONING | MODEL_FLAG_EFFORT_LOW |
                                      MODEL_FLAG_EFFORT_MEDIUM | MODEL_FLAG_EFFORT_HIGH |
                                      MODEL_FLAG_EFFORT_XHIGH),
                           (uint16_t)(MODEL_FLAG_REASONING | MODEL_FLAG_ANY_EFFORT |
                                      MODEL_FLAG_EFFORT_NONE | MODEL_FLAG_BUDGET_TOKENS));
    cfg->provider_kind = g_strdup("openai");
    cfg->base_url = g_strdup("https://api.openai.com/v1");
    cfg->model = g_strdup("gpt-5.2-codex");
    g_autoptr(GPtrArray) gpt_eff = llm_supported_effort_levels(cfg);
    g_assert_true(str_arr_has(gpt_eff, "xhigh"));
    g_assert_true(str_arr_has(gpt_eff, "low"));
    g_assert_false(str_arr_has(gpt_eff, "minimal"));

    // Custom provider-advertised list overrides family heuristic.
    g_autoptr(GPtrArray) custom = g_ptr_array_new_with_free_func(g_free);
    g_ptr_array_add(custom, g_strdup("low"));
    g_ptr_array_add(custom, g_strdup("max"));
    llm_remember_model_efforts("https://custom.example/v1", "my-reasoner", custom);
    g_free(cfg->base_url);
    g_free(cfg->model);
    cfg->base_url = g_strdup("https://custom.example/v1");
    cfg->model = g_strdup("my-reasoner");
    g_autoptr(GPtrArray) custom_eff = llm_supported_effort_levels(cfg);
    g_assert_true(str_arr_has(custom_eff, "off"));
    g_assert_true(str_arr_has(custom_eff, "max"));
    g_assert_false(str_arr_has(custom_eff, "xhigh"));

    // Verify graceful max -> xhigh -> high downgrade against mock HTTP server.
    test_sock_t lfd = socket(AF_INET, SOCK_STREAM, 0);
    int yes = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof yes);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    g_assert_cmpint(bind(lfd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    g_assert_cmpint(listen(lfd, 8), ==, 0);
    socklen_t alen = sizeof addr;
    getsockname(lfd, (struct sockaddr *)&addr, &alen);
    int port = ntohs(addr.sin_port);
    MockEffortSrv ms = {.lfd = lfd, .stop = 0};
    GThread *th = g_thread_new("mock-eff", mock_effort_thread, &ms);

    g_free(cfg->base_url);
    g_free(cfg->model);
    g_free(cfg->effort);
    cfg->base_url = g_strdup_printf("http://127.0.0.1:%d/v1", port);
    cfg->model = g_strdup("downgrade-model");
    cfg->effort = g_strdup("max");
    llm_remember_model_efforts(cfg->base_url, cfg->model, custom);

    g_autoptr(GPtrArray) msgs = g_ptr_array_new_with_free_func(llm_message_free);
    g_ptr_array_add(msgs, llm_message_new("user", "hi"));
    LlmResponse *resp = llm_chat_stream(cfg, msgs, NULL, NULL);
    g_assert_nonnull(resp);
    g_assert_null(resp->error);
    g_assert_cmpstr(resp->content, ==, "ok");
    g_assert_cmpint(g_atomic_int_get(&ms.max_rejects), ==, 1);
    g_assert_cmpint(g_atomic_int_get(&ms.xhigh_rejects), ==, 1);
    llm_response_free(resp);

    g_atomic_int_set(&ms.stop, 1);
    g_thread_join(th);
    test_sock_close(lfd);

    // Check override-driven effort lists for current-gen models.
    models_db_set_override("claude-opus-5-6", 1000000u, 64000u,
                           (uint16_t)(MODEL_FLAG_REASONING | MODEL_FLAG_EFFORT_LOW |
                                      MODEL_FLAG_EFFORT_HIGH | MODEL_FLAG_EFFORT_XHIGH |
                                      MODEL_FLAG_EFFORT_MAX),
                           (uint16_t)(MODEL_FLAG_REASONING | MODEL_FLAG_ANY_EFFORT |
                                      MODEL_FLAG_EFFORT_NONE | MODEL_FLAG_BUDGET_TOKENS));
    g_free(cfg->provider_kind);
    g_free(cfg->base_url);
    g_free(cfg->model);
    cfg->provider_kind = g_strdup("anthropic");
    cfg->base_url = g_strdup("https://api.anthropic.com/v1");
    cfg->model = g_strdup("claude-opus-5-6");
    g_autoptr(GPtrArray) op56_eff = llm_supported_effort_levels(cfg);
    g_assert_true(str_arr_has(op56_eff, "xhigh"));
    g_assert_true(str_arr_has(op56_eff, "max"));
    g_assert_false(str_arr_has(op56_eff, "minimal"));

    models_db_set_override("gemini-4-neon", 1048576u, 65536u,
                           (uint16_t)(MODEL_FLAG_REASONING | MODEL_FLAG_EFFORT_LOW |
                                      MODEL_FLAG_EFFORT_MEDIUM | MODEL_FLAG_EFFORT_HIGH |
                                      MODEL_FLAG_EFFORT_XHIGH),
                           (uint16_t)(MODEL_FLAG_REASONING | MODEL_FLAG_ANY_EFFORT |
                                      MODEL_FLAG_EFFORT_NONE | MODEL_FLAG_BUDGET_TOKENS));
    g_free(cfg->provider_kind);
    g_free(cfg->base_url);
    g_free(cfg->model);
    cfg->provider_kind = g_strdup("google");
    cfg->base_url = g_strdup("https://generativelanguage.googleapis.com/v1beta");
    cfg->model = g_strdup("gemini-4-neon");
    g_autoptr(GPtrArray) g4n_eff = llm_supported_effort_levels(cfg);
    g_assert_true(str_arr_has(g4n_eff, "xhigh"));
    g_assert_false(str_arr_has(g4n_eff, "max"));
    g_assert_false(str_arr_has(g4n_eff, "minimal"));
    models_db_clear_overrides();

    config_free(cfg);
}

typedef struct {
    test_sock_t lfd;
    volatile gint stop;
    int ant_adaptive_seen;
    int ant_legacy_seen;
    int goo_level_xhigh_seen;
    int goo_budget_seen;
    int oai_max_tokens_rejected;
    int oai_max_completion_seen;
    int oai_effort_none_rejected;
    int oai_effort_none_dropped_seen;
    int oai_deepseek_high_seen;
    int oai_deepseek_none_seen;
    int oai_deepseek_medium_seen;
    int oai_disable_reasoning_rejected;
    int oai_disable_reasoning_dropped_seen;
} MockProtoSrv;

static gpointer mock_proto_thread(gpointer data) {
    MockProtoSrv *ms = data;
    while (!g_atomic_int_get(&ms->stop)) {
        struct pollfd pfd = {.fd = ms->lfd, .events = TEST_POLLIN};
        if (test_sock_poll(&pfd, 1, 50) <= 0) continue;
        test_sock_t cfd = accept(ms->lfd, NULL, NULL);
        if (cfd == TEST_INVALID_SOCK) continue;
        char buf[32768] = {0};
        size_t used = 0, need_total = 0;
        while (used < sizeof buf - 1) {
            ssize_t n = test_sock_read(cfd, buf + used, sizeof buf - 1 - used);
            if (n <= 0) break;
            used += (size_t)n;
            buf[used] = '\0';
            char *hdr_end = strstr(buf, "\r\n\r\n");
            if (hdr_end) {
                if (!need_total) {
                    size_t clen = 0;
                    const char *cl = strstr(buf, "Content-Length:");
                    if (!cl) cl = strstr(buf, "content-length:");
                    if (cl && cl < hdr_end) clen = (size_t)strtoul(cl + 15, NULL, 10);
                    need_total = (size_t)(hdr_end - buf) + 4 + clen;
                }
                if (used >= need_total) break;
            }
        }
        buf[used] = '\0';
        g_autofree char *http = NULL;
        if (g_str_has_prefix(buf, "POST /v1/messages ")) {
            if (strstr(buf, "\"type\":\"adaptive\"") &&
                strstr(buf, "\"output_config\":{\"effort\":\"xhigh\"}")) {
                g_atomic_int_inc(&ms->ant_adaptive_seen);
                const char *err = "{\"error\":{\"message\":\"adaptive output_config unsupported\"}}";
                http = g_strdup_printf(
                    "HTTP/1.1 400 Bad Request\r\nContent-Type: application/json\r\n"
                    "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                    strlen(err), err);
            } else if (strstr(buf, "\"budget_tokens\"")) {
                g_atomic_int_inc(&ms->ant_legacy_seen);
                const char *sse =
                    "event: message_start\ndata: {\"type\":\"message_start\",\"message\":{\"usage\":{\"input_tokens\":10,\"output_tokens\":0}}}\n\n"
                    "event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"ant-ok\"}}\n\n"
                    "event: message_delta\ndata: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"},\"usage\":{\"output_tokens\":2}}\n\n"
                    "event: message_stop\ndata: {\"type\":\"message_stop\"}\n\n";
                http = g_strdup_printf(
                    "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                    "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                    strlen(sse), sse);
            }
        } else if (strstr(buf, "gemini-4-neon:streamGenerateContent")) {
            if (strstr(buf, "\"thinkingLevel\":\"XHIGH\"")) {
                g_atomic_int_inc(&ms->goo_level_xhigh_seen);
            }
            const char *sse =
                "data: {\"candidates\":[{\"content\":{\"role\":\"model\",\"parts\":[{\"text\":\"g4-ok\"}]},\"finishReason\":\"STOP\"}]}\n\n";
            http = g_strdup_printf(
                "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                strlen(sse), sse);
        } else if (strstr(buf, "gemini-2.5-pro:streamGenerateContent")) {
            if (strstr(buf, "\"thinkingBudget\"")) {
                g_atomic_int_inc(&ms->goo_budget_seen);
            }
            const char *sse =
                "data: {\"candidates\":[{\"content\":{\"role\":\"model\",\"parts\":[{\"text\":\"g25-ok\"}]},\"finishReason\":\"STOP\"}]}\n\n";
            http = g_strdup_printf(
                "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                strlen(sse), sse);
        } else if (g_str_has_prefix(buf, "POST /v1/chat/completions ")) {
            if (strstr(buf, "\"model\":\"vendor/deepseek-v4.1-flash-1214\"")) {
                if (strstr(buf, "\"reasoning_effort\":\"none\"") && !strstr(buf, "\"reasoning\":")) {
                    g_atomic_int_inc(&ms->oai_deepseek_none_seen);
                }
                const char *sse =
                    "data: {\"choices\":[{\"delta\":{\"content\":\"ds-ok\"},\"finish_reason\":\"stop\"}]}\n\n"
                    "data: [DONE]\n\n";
                http = g_strdup_printf(
                    "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                    "Content-Length: %zu\r\nConnection: close\r\n\r\n%s", strlen(sse), sse);
            } else if (strstr(buf, "\"model\":\"deepseek-v4.1-flash:free\"")) {
                if (strstr(buf, "\"reasoning_effort\":\"medium\"")) {
                    g_atomic_int_inc(&ms->oai_deepseek_medium_seen);
                }
                if (strstr(buf, "\"reasoning_effort\":\"high\"")) {
                    g_atomic_int_inc(&ms->oai_deepseek_high_seen);
                }
                if (strstr(buf, "\"reasoning_effort\":\"none\"")) {
                    g_atomic_int_inc(&ms->oai_deepseek_none_seen);
                    http = g_strdup("HTTP/1.1 422 Unprocessable Entity\r\nContent-Type: application/json\r\n"
                                    "Content-Length: 2\r\nConnection: close\r\n\r\n{}");
                } else if (strstr(buf, "\"reasoning\":{\"enabled\":false}")) {
                    g_atomic_int_inc(&ms->oai_disable_reasoning_rejected);
                    const char *err = "{\"error\":{\"message\":\"reasoning disable not supported\"}}";
                    http = g_strdup_printf(
                        "HTTP/1.1 400 Bad Request\r\nContent-Type: application/json\r\n"
                        "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                        strlen(err), err);
                } else {
                    if (!strstr(buf, "\"reasoning\"")) {
                        g_atomic_int_inc(&ms->oai_disable_reasoning_dropped_seen);
                    }
                    const char *sse =
                        "data: {\"choices\":[{\"delta\":{\"content\":\"ds-ok\"},\"finish_reason\":\"stop\"}]}\n\n"
                        "data: [DONE]\n\n";
                    http = g_strdup_printf(
                        "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                        "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                        strlen(sse), sse);
                }
            } else if (strstr(buf, "\"reasoning_effort\":\"none\"")) {
                g_atomic_int_inc(&ms->oai_effort_none_rejected);
                const char *err = "{\"error\":{\"message\":\"reasoning_effort none not supported\"}}";
                http = g_strdup_printf(
                    "HTTP/1.1 400 Bad Request\r\nContent-Type: application/json\r\n"
                    "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                    strlen(err), err);
            } else if (strstr(buf, "\"max_tokens\":")) {
                g_atomic_int_inc(&ms->oai_max_tokens_rejected);
                const char *err = "{\"error\":{\"message\":\"Use max_completion_tokens instead\"}}";
                http = g_strdup_printf(
                    "HTTP/1.1 400 Bad Request\r\nContent-Type: application/json\r\n"
                    "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                    strlen(err), err);
            } else {
                if (strstr(buf, "\"max_completion_tokens\":")) {
                    g_atomic_int_inc(&ms->oai_max_completion_seen);
                } else if (!strstr(buf, "\"reasoning_effort\"")) {
                    g_atomic_int_inc(&ms->oai_effort_none_dropped_seen);
                }
                const char *sse =
                    "data: {\"choices\":[{\"delta\":{\"content\":\"oai-ok\"},\"finish_reason\":\"stop\"}]}\n\n"
                    "data: [DONE]\n\n";
                http = g_strdup_printf(
                    "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                    "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                    strlen(sse), sse);
            }
        }
        if (!http) {
            http = g_strdup("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        }
        test_sock_write_all(cfd, http, strlen(http));
        test_sock_close(cfd);
    }
    return NULL;
}

static void reasoning_protocol_fallbacks_test(void) {
    test_sock_t lfd = socket(AF_INET, SOCK_STREAM, 0);
    int yes = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof yes);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    g_assert_cmpint(bind(lfd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    g_assert_cmpint(listen(lfd, 8), ==, 0);
    socklen_t alen = sizeof addr;
    getsockname(lfd, (struct sockaddr *)&addr, &alen);
    int port = ntohs(addr.sin_port);

    MockProtoSrv ms = {.lfd = lfd, .stop = 0};
    GThread *th = g_thread_new("mock-proto", mock_proto_thread, &ms);
    g_autoptr(GPtrArray) msgs = g_ptr_array_new_with_free_func(llm_message_free);
    g_ptr_array_add(msgs, llm_message_new("user", "hi"));

    // 1. Anthropic claude-opus-5-6 tries adaptive+output_config then falls back to budget_tokens.
    ColoConfig *ant = g_new0(ColoConfig, 1);
    ant->provider_kind = g_strdup("anthropic");
    ant->base_url = g_strdup_printf("http://127.0.0.1:%d/v1", port);
    ant->api_key = g_strdup("sk-ant");
    ant->model = g_strdup("claude-opus-5-6");
    ant->effort = g_strdup("xhigh");
    ant->max_tokens = 8192;
    LlmResponse *ar = llm_chat_stream(ant, msgs, NULL, NULL);
    g_assert_null(ar->error);
    g_assert_cmpstr(ar->content, ==, "ant-ok");
    g_assert_cmpint(g_atomic_int_get(&ms.ant_adaptive_seen), ==, 1);
    g_assert_cmpint(g_atomic_int_get(&ms.ant_legacy_seen), ==, 1);
    llm_response_free(ar);
    config_free(ant);

    // 2. Google gemini-4-neon sends thinkingLevel:XHIGH; gemini-2.5-pro sends thinkingBudget.
    ColoConfig *goo = g_new0(ColoConfig, 1);
    goo->provider_kind = g_strdup("google");
    goo->base_url = g_strdup_printf("http://127.0.0.1:%d/v1beta", port);
    goo->api_key = g_strdup("AIza");
    goo->model = g_strdup("gemini-4-neon");
    goo->effort = g_strdup("xhigh");
    goo->max_tokens = 8192;
    LlmResponse *gr1 = llm_chat_stream(goo, msgs, NULL, NULL);
    g_assert_null(gr1->error);
    g_assert_cmpint(g_atomic_int_get(&ms.goo_level_xhigh_seen), ==, 1);
    llm_response_free(gr1);

    g_free(goo->model);
    goo->model = g_strdup("gemini-2.5-pro");
    g_free(goo->effort);
    goo->effort = g_strdup("medium");
    LlmResponse *gr2 = llm_chat_stream(goo, msgs, NULL, NULL);
    g_assert_null(gr2->error);
    g_assert_cmpint(g_atomic_int_get(&ms.goo_budget_seen), ==, 1);
    llm_response_free(gr2);
    config_free(goo);

    // 3. OpenAI max_tokens -> max_completion_tokens + effort_none fallback.
    models_db_set_override("gpt-6-luna", 1050000u, 128000u,
                           (uint16_t)(MODEL_FLAG_REASONING | MODEL_FLAG_EFFORT_NONE |
                                      MODEL_FLAG_EFFORT_LOW | MODEL_FLAG_EFFORT_MEDIUM |
                                      MODEL_FLAG_EFFORT_HIGH),
                           (uint16_t)(MODEL_FLAG_REASONING | MODEL_FLAG_ANY_EFFORT |
                                      MODEL_FLAG_EFFORT_NONE | MODEL_FLAG_BUDGET_TOKENS));
    ColoConfig *oai = g_new0(ColoConfig, 1);
    oai->provider_kind = g_strdup("openai");
    oai->base_url = g_strdup_printf("http://127.0.0.1:%d/v1", port);
    oai->api_key = g_strdup("sk-oai");
    oai->model = g_strdup("gpt-6-luna");
    oai->effort = g_strdup("off");
    oai->max_tokens = 4096;
    LlmResponse *or1 = llm_chat_stream(oai, msgs, NULL, NULL);
    g_assert_null(or1->error);
    g_assert_cmpstr(or1->content, ==, "oai-ok");
    g_assert_cmpint(g_atomic_int_get(&ms.oai_effort_none_rejected), ==, 1);
    g_assert_cmpint(g_atomic_int_get(&ms.oai_max_tokens_rejected), ==, 1);
    g_assert_cmpint(g_atomic_int_get(&ms.oai_max_completion_seen), ==, 1);
    llm_response_free(or1);
    config_free(oai);

    // 4. deepseek-v4.1-flash:free (low/high/max + TOGGLE, no medium):
    //    - medium snaps to high automatically
    //    - off tries none, then the catalog toggle, then omits both after 422/400.
    models_db_set_override("deepseek-v4.1-flash", 1048576u, 65536u,
                           (uint16_t)(MODEL_FLAG_REASONING | MODEL_FLAG_TOGGLE |
                                      MODEL_FLAG_EFFORT_LOW | MODEL_FLAG_EFFORT_HIGH |
                                      MODEL_FLAG_EFFORT_MAX),
                           (uint16_t)(MODEL_FLAG_REASONING | MODEL_FLAG_TOGGLE |
                                      MODEL_FLAG_ANY_EFFORT | MODEL_FLAG_EFFORT_NONE |
                                      MODEL_FLAG_BUDGET_TOKENS));
    ModelDbEntry ds = {0};
    g_assert_true(models_db_find("deepseek-v4.1-flash:free", &ds));
    g_assert_cmpuint(ds.context_window, ==, 1048576u);
    g_assert_true((ds.flags & MODEL_FLAG_TOGGLE) != 0);
    g_assert_true((ds.flags & MODEL_FLAG_EFFORT_LOW) != 0);
    g_assert_true((ds.flags & MODEL_FLAG_EFFORT_HIGH) != 0);
    g_assert_true((ds.flags & MODEL_FLAG_EFFORT_MAX) != 0);
    g_assert_true((ds.flags & MODEL_FLAG_EFFORT_MEDIUM) == 0);

    ColoConfig *dsc = g_new0(ColoConfig, 1);
    dsc->provider_kind = g_strdup("openai");
    dsc->base_url = g_strdup_printf("http://127.0.0.1:%d/v1", port);
    dsc->api_key = g_strdup("sk-ds");
    dsc->model = g_strdup("deepseek-v4.1-flash:free");
    dsc->effort = g_strdup("medium");
    dsc->max_tokens = 4096;
    LlmResponse *dsr1 = llm_chat_stream(dsc, msgs, NULL, NULL);
    g_assert_null(dsr1->error);
    g_assert_cmpstr(dsr1->content, ==, "ds-ok");
    g_assert_cmpint(g_atomic_int_get(&ms.oai_deepseek_medium_seen), ==, 0);
    g_assert_cmpint(g_atomic_int_get(&ms.oai_deepseek_high_seen), ==, 1);
    llm_response_free(dsr1);

    g_free(dsc->effort);
    dsc->effort = g_strdup("off");
    LlmResponse *dsr2 = llm_chat_stream(dsc, msgs, NULL, NULL);
    g_assert_null(dsr2->error);
    g_assert_cmpstr(dsr2->content, ==, "ds-ok");
    g_assert_cmpint(g_atomic_int_get(&ms.oai_deepseek_none_seen), ==, 1);
    g_assert_cmpint(g_atomic_int_get(&ms.oai_disable_reasoning_rejected), ==, 1);
    g_assert_cmpint(g_atomic_int_get(&ms.oai_disable_reasoning_dropped_seen), ==, 2);
    llm_response_free(dsr2);
    LlmResponse *dsr3 = llm_chat_stream(dsc, msgs, NULL, NULL);
    g_assert_null(dsr3->error);
    g_assert_cmpint(g_atomic_int_get(&ms.oai_deepseek_none_seen), ==, 1);
    g_assert_cmpint(g_atomic_int_get(&ms.oai_disable_reasoning_rejected), ==, 1);
    llm_response_free(dsr3);
    // Rejections are scoped to the endpoint and model, including suffixes.
    g_free(dsc->model);
    dsc->model = g_strdup("vendor/deepseek-v4.1-flash-1214");
    LlmResponse *dsr4 = llm_chat_stream(dsc, msgs, NULL, NULL);
    g_assert_null(dsr4->error);
    g_assert_cmpint(g_atomic_int_get(&ms.oai_deepseek_none_seen), ==, 2);
    llm_response_free(dsr4);
    config_free(dsc);
    models_db_clear_overrides();

    g_atomic_int_set(&ms.stop, 1);
    g_thread_join(th);
    test_sock_close(lfd);
}

static volatile gint g_yield_test_flag = 0;
static bool yield_test_cb(void *ud) {
    (void)ud;
    return g_atomic_int_get(&g_yield_test_flag) != 0;
}

static gpointer flip_yield_after_delay(gpointer data) {
    (void)data;
    g_usleep(180000);
    g_atomic_int_set(&g_yield_test_flag, 1);
    return NULL;
}

static void queue_grouping_and_interrupts_test(void) {
    g_autofree char *dir = g_dir_make_tmp("colosseum-qgrp-XXXXXX", NULL);
    Session s;
    g_assert_true(session_open(&s, dir, ":memory:"));
    ColoConfig *cfg = config_load();
    Agent *a = agent_new(&s, cfg, NULL);

    agent_queue_push(a, "part one");
    agent_queue_push(a, "part two");
    g_assert_cmpuint(agent_queue_len(a), ==, 2);
    g_autofree char *grp = agent_queue_peek_grouped(a);
    g_assert_cmpstr(grp, ==, "part one\n\npart two");
    g_autofree char *popped = agent_queue_pop_all(a);
    g_assert_cmpstr(popped, ==, "part one\n\npart two");
    g_assert_cmpuint(agent_queue_len(a), ==, 0);

    // &bash yields cleanly into background job<N> when yield hook fires.
    g_atomic_int_set(&g_yield_test_flag, 0);
    ToolContext *tc = tool_context_new(s.root, s.path);
    tool_context_set_yield_hook(tc, yield_test_cb, NULL);
    GThread *yt = g_thread_new("flip-yield", flip_yield_after_delay, NULL);
    Block b = {.name = "bash",
               .argument = "10",
#ifdef _WIN32
               .body = g_string_new("echo start-marker; ping -n 6 127.0.0.1 >nul")
#else
               .body = g_string_new("echo start-marker; sleep 5")
#endif
    };
    const char *kind = NULL;
    g_autofree char *res = tool_execute(tc, &b, &kind);
    g_string_free(b.body, true);
    g_thread_join(yt);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(res, "interrupted by incoming message"));
    g_assert_nonnull(strstr(res, "moved to background as job"));
    g_assert_true(tool_context_has_running_bg(tc));
    // Clean up background job.
    Block bk = {.name = "bgkill", .argument = "job1", .body = g_string_new("")};
    g_autofree char *kres = tool_execute(tc, &bk, &kind);
    g_string_free(bk.body, true);
    tool_context_free(tc);

    // &substatus works even when no subagents exist.
    Block ss = {.name = "substatus", .argument = "", .body = g_string_new("")};
    g_autofree char *ss_out = agent_exec_runtime_command(a, &ss, NULL, &kind);
    g_string_free(ss.body, true);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(ss_out, "substatus:"));

    agent_free(a);
    config_free(cfg);
    session_close(&s);
}

static char *g_undo_hook_last_path = NULL;
static void test_undo_hook(const char *abs_path, void *ud) {
    (void)ud;
    g_free(g_undo_hook_last_path);
    g_undo_hook_last_path = g_strdup(abs_path);
}

static void lua_runtime_tool_test(void) {
    g_autofree char *dir = g_dir_make_tmp("colosseum-lua-tool-XXXXXX", NULL);
    ToolContext *tc = tool_context_new(-1, dir);
    tool_context_set_mutate_hook(tc, test_undo_hook, NULL);
    g_clear_pointer(&g_undo_hook_last_path, g_free);

    // 1. Inline Lua with print() capture + returned table JSON encoding.
    const char *kind = NULL;
    g_autofree char *r1 =
        lua_run_tool(tc, "", "print('hello', 42)\nreturn { sum = 2 + 3, ok_flag = true }", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(r1, "hello\t42"));
    g_assert_nonnull(strstr(r1, "\"sum\":5"));

    // 2. File mode (&lua file=...).
    g_autofree char *script = g_build_filename(dir, "calc.lua", NULL);
    g_file_set_contents(script, "print('from-file', ctx.arg)\nreturn 99", -1, NULL);
    g_autofree char *r2 = lua_run_tool(tc, "file=calc.lua foo", "", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(r2, "from-file\tfoo"));
    g_assert_nonnull(strstr(r2, "99"));

    // 3. Safety: os.exit(0) and os.exit(2) must not kill host process; ffi is disabled.
    g_autofree char *r3 = lua_run_tool(tc, "", "print('bye'); os.exit(0)", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(r3, "bye"));
    g_autofree char *r4 = lua_run_tool(tc, "", "os.exit(2)", &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(r4, "exit 2"));
    g_autofree char *r5 = lua_run_tool(tc, "", "local ffi = require('ffi')", &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(r5, "ffi is disabled"));

    // 4. Undo hook & workspace policy for colo.write.
    g_autofree char *r6 = lua_run_tool(
        tc, "", "local ok, err = colo.write('data.txt', 'abc')\nassert(ok, err)\nreturn 'wrote'",
        &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(g_undo_hook_last_path);
    g_assert_nonnull(strstr(g_undo_hook_last_path, "data.txt"));
    g_autofree char *r7 =
        lua_run_tool(tc, "", "local ok, err = colo.write('.env', 'SECRET=1')\nif not ok then return colo.err(err) end", &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(r7, ".env"));

    // 5. Read-only mode blocks colo.write and colo.exec.
    tc->read_only = true;
    g_autofree char *r8 =
        lua_run_tool(tc, "", "local ok, err = colo.write('x.txt', '1')\nif not ok then return colo.err(err) end", &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(r8, "read-only"));
    g_autofree char *r9 =
        lua_run_tool(tc, "", "local r = colo.exec('echo hi')\nif not r.ok then return colo.err(r.output) end", &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(r9, "read-only"));
    tc->read_only = false;

    // 5b. colo.exec preserves quoted arguments (raw cmd.exe /d /s /c on Windows, sh -c on Unix).
    g_autofree char *r_quoted = lua_run_tool(
        tc, "",
        "local r = colo.exec('echo \"hello world\"')\n"
        "if not r.ok then return colo.err(r.output) end\n"
        "return r.output",
        &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(r_quoted, "hello world"));
    g_autofree char *r_quoted2 = lua_run_tool(
        tc, "",
        "local r = colo.exec('echo \"a && b\"')\n"
        "if not r.ok then return colo.err(r.output) end\n"
        "return r.output",
        &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(r_quoted2, "a && b"));

    // 6. Extended colo.* helpers: regex, json_array/pretty, stat/glob, base64/hash, time/sleep.
    g_autofree char *r10 = lua_run_tool(
        tc, "",
        "local m = colo.regex_match('foo=42 bar=99', '(\\\\w+)=(\\\\d+)')\n"
        "assert(m and m.match == 'foo=42' and m.groups[1] == 'foo' and m.groups[2] == '42')\n"
        "local all = colo.regex_find_all('a1 b2 c3', '[a-z](\\\\d)')\n"
        "assert(#all == 3 and all[3].groups[1] == '3')\n"
        "assert(colo.regex_replace('hi 123', '\\\\d+', 'NUM') == 'hi NUM')\n"
        "local ea = colo.json_encode(colo.json_array())\n"
        "assert(ea == '[]', 'expected [] got ' .. ea)\n"
        "local rt = colo.json_decode('[]')\n"
        "assert(colo.json_encode(rt) == '[]')\n"
        "local pretty = colo.json_encode({a=1}, {pretty=true, indent=2})\n"
        "assert(pretty:find('\\n') ~= nil)\n"
        "local b64 = colo.base64_encode('hello')\n"
        "assert(b64 == 'aGVsbG8=' and colo.base64_decode(b64) == 'hello')\n"
        "assert(colo.hash('sha256', 'abc') == 'ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad')\n"
        "assert(colo.now_ms() > 1700000000000)\n"
        "assert(colo.sleep_ms(10) == true)\n"
        "assert(colo.write('src/a.c', 'int a;'))\n"
        "assert(colo.write('src/sub/b.c', 'int b;'))\n"
        "assert(colo.write('node_modules/skip.c', 'x'))\n"
        "local st = colo.stat('src/a.c')\n"
        "assert(st.exists and st.is_file and not st.is_dir and st.size == 6)\n"
        "local files = colo.glob('src/**/*.c')\n"
        "assert(#files == 2 and files[1] == 'src/a.c' and files[2] == 'src/sub/b.c')\n"
        "local one = colo.glob('src/**/*.c', '.', {max_results=1})\n"
        "assert(#one == 1)\n"
        "local one2 = colo.glob('src/**/*.c', {max_results=1})\n"
        "assert(#one2 == 1)\n"
        "local all2 = colo.glob('**/*.c', {include_ignored=true})\n"
        "assert(#all2 >= 3)\n"
        "local d0 = colo.glob('*.c', 'src', {max_depth=0})\n"
        "assert(#d0 == 1 and d0[1] == 'a.c')\n"
        "local d1 = colo.glob('*.c', 'src', {max_depth=1})\n"
        "assert(#d1 == 2 and d1[1] == 'a.c' and d1[2] == 'sub/b.c')\n"
        "return 'ext-ok'",
        &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(r10, "ext-ok"));

    // 7. Cooperative yield interrupts colo.sleep_ms.
    g_atomic_int_set(&g_yield_test_flag, 0);
    tc->should_yield = yield_test_cb;
    GThread *yth = g_thread_new("lua-yield", flip_yield_after_delay, NULL);
    g_autofree char *r11 = lua_run_tool(tc, "", "colo.sleep_ms(5000); return 'never'", &kind);
    g_thread_join(yth);
    tc->should_yield = NULL;
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(r11, "interrupted"));

    // 8. colo.http_batch parallel requests against local mock HTTP server.
    test_sock_t hfd = socket(AF_INET, SOCK_STREAM, 0);
    int yes = 1;
    setsockopt(hfd, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof yes);
    struct sockaddr_in haddr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    g_assert_cmpint(bind(hfd, (struct sockaddr *)&haddr, sizeof haddr), ==, 0);
    g_assert_cmpint(listen(hfd, 8), ==, 0);
    socklen_t halen = sizeof haddr;
    getsockname(hfd, (struct sockaddr *)&haddr, &halen);
    int hport = ntohs(haddr.sin_port);
    MockWebhookServer hsrv = {.listen_fd = hfd, .port = hport, .stop = 0};
    hsrv.thread = g_thread_new("lua-http-batch", mock_webhook_thread, &hsrv);
    g_autofree char *batch_lua = g_strdup_printf(
        "local rs = colo.http_batch({\n"
        "  {url='http://127.0.0.1:%d/a'},\n"
        "  {method='POST', url='http://127.0.0.1:%d/b', body='hi'},\n"
        "})\n"
        "assert(#rs == 2 and rs[1].ok and rs[2].ok)\n"
        "assert(rs[1].body:find('webhook-pong-42', 1, true) and rs[2].body:find('webhook-pong-42', 1, true))\n"
        "return 'batch-ok'",
        hport, hport);
    g_autofree char *r12 = lua_run_tool(tc, "", batch_lua, &kind);
    g_atomic_int_set(&hsrv.stop, 1);
    g_thread_join(hsrv.thread);
    test_sock_close(hfd);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(r12, "batch-ok"));

    // 9. colo.sqlite create/insert/select + read_only write denial.
    g_autofree char *r13 = lua_run_tool(
        tc, "",
        "local r, err = colo.sqlite('test.db', 'CREATE TABLE items(id INTEGER PRIMARY KEY, name TEXT)')\n"
        "assert(r and r.ok, err)\n"
        "local ins = colo.sqlite('test.db', 'INSERT INTO items(name) VALUES(?)', {'alpha'})\n"
        "assert(ins and ins.changes == 1 and ins.last_insert_rowid == 1)\n"
        "local rows = colo.sqlite('test.db', 'SELECT id, name FROM items WHERE id = ?', {1})\n"
        "assert(#rows == 1 and rows[1].name == 'alpha')\n"
        "return rows",
        &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(r13, "alpha"));

    // 9b. colo.sqlite(':memory:') persists across calls within a single &lua invocation.
    g_autofree char *r_mem = lua_run_tool(
        tc, "",
        "local r, err = colo.sqlite(':memory:', 'CREATE TABLE mem(id INTEGER PRIMARY KEY, v TEXT)')\n"
        "assert(r and r.ok, err)\n"
        "local ins = colo.sqlite(':memory:', 'INSERT INTO mem(v) VALUES(?)', {'persisted'})\n"
        "assert(ins and ins.changes == 1)\n"
        "local rows = colo.sqlite(':memory:', 'SELECT v FROM mem')\n"
        "assert(#rows == 1 and rows[1].v == 'persisted')\n"
        "return rows[1].v",
        &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(r_mem, "persisted"));

    // 9c. Regex 'u' flag is UTF-8 no-op (greedy), while 'U' is ungreedy.
    g_autofree char *r_re = lua_run_tool(
        tc, "",
        "local s = '2026-12-24 INFO start\\n2026-12-24 ERROR disk full\\n'\n"
        "local greedy = colo.regex_find_all(s, '(INFO|ERROR) ([^\\\\n]+)', 'u')\n"
        "assert(#greedy == 2)\n"
        "assert(type(greedy[1].groups[1]) == 'string' and greedy[1].groups[1] == 'INFO')\n"
        "assert(greedy[1].groups[2] == 'start' and greedy[2].groups[2] == 'disk full')\n"
        "local lazy = colo.regex_find_all(s, '(INFO|ERROR) ([^\\\\n]+)', 'U')\n"
        "assert(#lazy == 2 and lazy[1].groups[2] == 's' and lazy[2].groups[2] == 'd')\n"
        "return 'regex-flags-ok'",
        &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(r_re, "regex-flags-ok"));

    tc->read_only = true;
    g_autofree char *r14 = lua_run_tool(
        tc, "",
        "local ok, err = colo.sqlite('test.db', 'INSERT INTO items(name) VALUES(?)', {'beta'})\n"
        "if not ok then return colo.err(err) end\nreturn 'bad'",
        &kind);
    tc->read_only = false;
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(r14, "readonly"));

    // 10. Built-in &skill lua-runtime is listed and loads cleanly.
    ProtocolProfile *prof = profile_new_default();
    g_autoptr(GPtrArray) skills = tools_collect_skills(dir, prof);
    bool found_lua_skill = false;
    for (guint i = 0; i < skills->len; i++) {
        const SkillInfo *sk = skills->pdata[i];
        if (sk && g_strcmp0(sk->name, "lua-runtime") == 0) {
            found_lua_skill = true;
            break;
        }
    }
    g_assert_true(found_lua_skill);
    Block sk_blk = {.name = "skill", .argument = g_strdup("lua-runtime"), .body = g_string_new("")};
    g_autofree char *sk_out = tool_execute(tc, &sk_blk, &kind);
    g_free(sk_blk.argument);
    g_string_free(sk_blk.body, true);
    profile_free(prof);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(sk_out, "colo.regex_match"));
    g_assert_nonnull(strstr(sk_out, "colo.http_batch"));
    g_assert_nonnull(strstr(sk_out, "colo.sqlite"));

    g_clear_pointer(&g_undo_hook_last_path, g_free);
    tool_context_free(tc);
}

typedef struct {
    test_sock_t lfd;
    volatile gint stop;
} MockCdpSrv;

static void ws_send_server_text(test_sock_t fd, const char *txt) {
    size_t len = strlen(txt);
    unsigned char hdr[10];
    size_t hlen = 0;
    hdr[hlen++] = 0x81;
    if (len <= 125) {
        hdr[hlen++] = (unsigned char)len;
    } else {
        hdr[hlen++] = 126;
        hdr[hlen++] = (unsigned char)((len >> 8) & 0xff);
        hdr[hlen++] = (unsigned char)(len & 0xff);
    }
    test_sock_write_all(fd, (const char *)hdr, hlen);
    test_sock_write_all(fd, txt, len);
}

static bool ws_read_client_text(test_sock_t fd, char *out, size_t out_sz) {
    unsigned char hdr[2];
    if (test_sock_read(fd, (char *)hdr, 2) != 2) return false;
    size_t len = hdr[1] & 0x7f;
    if (len == 126) {
        unsigned char ext[2];
        if (test_sock_read(fd, (char *)ext, 2) != 2) return false;
        len = ((size_t)ext[0] << 8) | ext[1];
    }
    unsigned char mask[4];
    if (test_sock_read(fd, (char *)mask, 4) != 4) return false;
    if (len >= out_sz) return false;
    size_t got = 0;
    while (got < len) {
        int r = (int)test_sock_read(fd, out + got, len - got);
        if (r <= 0) return false;
        got += (size_t)r;
    }
    for (size_t i = 0; i < len; i++) {
        out[i] ^= (char)mask[i & 3];
    }
    out[len] = '\0';
    return true;
}

static gpointer mock_cdp_ws_thread(gpointer data) {
    MockCdpSrv *ms = data;
    test_sock_t cfd = accept(ms->lfd, NULL, NULL);
    if (cfd == TEST_INVALID_SOCK) return NULL;
    char req[4096] = {0};
    if (test_sock_read(cfd, req, sizeof req - 1) <= 0) {
        test_sock_close(cfd);
        return NULL;
    }
    char ws_key[256] = {0};
    const char *kh = g_strrstr(req, "Sec-WebSocket-Key:");
    if (kh) {
        kh += strlen("Sec-WebSocket-Key:");
        while (*kh == ' ' || *kh == '\t') {
            kh++;
        }
        size_t kl = strcspn(kh, "\r\n");
        if (kl < sizeof ws_key) {
            memcpy(ws_key, kh, kl);
            ws_key[kl] = '\0';
        }
    }
    g_autofree char *acc_src =
        g_strconcat(ws_key, "258EAFA5-E914-47DA-95CA-C5AB0DC85B11", NULL);
    GChecksum *sha = g_checksum_new(G_CHECKSUM_SHA1);
    g_checksum_update(sha, (const guchar *)acc_src, (gssize)strlen(acc_src));
    guint8 dig[20];
    gsize dlen = sizeof dig;
    g_checksum_get_digest(sha, dig, &dlen);
    g_checksum_free(sha);
    g_autofree char *acc_b64 = g_base64_encode(dig, dlen);
    g_autofree char *resp = g_strdup_printf(
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: %s\r\n\r\n",
        acc_b64);
    test_sock_write_all(cfd, resp, strlen(resp));

    char msg[8192];
    while (!g_atomic_int_get(&ms->stop) && ws_read_client_text(cfd, msg, sizeof msg)) {
        g_autoptr(JsonParser) p = json_parser_new();
        if (!json_parser_load_from_data(p, msg, -1, NULL)) continue;
        JsonObject *o = json_node_get_object(json_parser_get_root(p));
        int id = (int)json_object_get_int_member(o, "id");
        const char *method = json_object_get_string_member(o, "method");
        g_autofree char *reply = NULL;
        if (g_str_equal(method, "Runtime.evaluate")) {
            ws_send_server_text(
                cfd,
                "{\"method\":\"Runtime.consoleAPICalled\",\"params\":{\"type\":\"error\","
                "\"args\":[{\"value\":\"boom\"}]}}");
            reply = g_strdup_printf(
                "{\"id\":%d,\"result\":{\"result\":{\"type\":\"string\",\"value\":\"hello-cdp\"}}}",
                id);
        } else if (g_str_equal(method, "Page.captureScreenshot")) {
            reply = g_strdup_printf(
                "{\"id\":%d,\"result\":{\"data\":"
                "\"iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=\"}}",
                id);
        } else {
            reply = g_strdup_printf("{\"id\":%d,\"result\":{}}", id);
        }
        ws_send_server_text(cfd, reply);
    }
    test_sock_close(cfd);
    return NULL;
}

static void browser_cdp_test(void) {
    g_autofree char *dir = g_dir_make_tmp("colosseum-cdp-XXXXXX", NULL);
    test_sock_t lfd = socket(AF_INET, SOCK_STREAM, 0);
    int yes = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof yes);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    g_assert_cmpint(bind(lfd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    g_assert_cmpint(listen(lfd, 4), ==, 0);
    socklen_t alen = sizeof addr;
    getsockname(lfd, (struct sockaddr *)&addr, &alen);
    int port = ntohs(addr.sin_port);

    MockCdpSrv ms = {.lfd = lfd, .stop = 0};
    GThread *th = g_thread_new("mock-cdp", mock_cdp_ws_thread, &ms);

    ToolContext *tc = tool_context_new(-1, dir);
    g_autofree char *ws_url = g_strdup_printf("ws://127.0.0.1:%d/devtools/page/1", port);
    g_autofree char *err = NULL;
    g_assert_true(browser_attach_ws_for_test(tc, ws_url, &err));

    const char *kind = NULL;
    g_autofree char *eval_out = browser_execute_command(tc, "eval", "document.title", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(eval_out, "boom"));
    g_assert_nonnull(strstr(eval_out, "hello-cdp"));

    // JS Console alias + inline expression + optional timeout=
    g_autofree char *js_out =
        browser_execute_command(tc, "js timeout=5000 document.title", "", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(js_out, "hello-cdp"));

    g_autofree char *con_out = browser_execute_command(tc, "console", "", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(con_out, "boom"));

    g_autofree char *shot_out = browser_execute_command(tc, "shot", "", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(shot_out, "saved "));
    g_assert_null(strstr(shot_out, "attached"));
    GPtrArray *imgs = tool_context_take_images(tc);
    g_assert_true(!imgs || imgs->len == 0);
    if (imgs) {
        g_ptr_array_unref(imgs);
    }

    // Inline text for type + empty-text error check + hover/select/reload
    g_autofree char *type_err = browser_execute_command(tc, "type #in", "", &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(type_err, "empty text"));
    g_autofree char *hov_out = browser_execute_command(tc, "hover #btn", "", &kind);
    g_assert_nonnull(hov_out);
    g_autofree char *sel_out = browser_execute_command(tc, "select #sel opt1", "", &kind);
    g_assert_nonnull(sel_out);

    g_atomic_int_set(&ms.stop, 1);
    g_assert_nonnull(tc->browser);
    tool_context_close_browser(tc);
    g_assert_null(tc->browser);
    g_autofree char *close_out = browser_execute_command(tc, "close", "", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_thread_join(th);
    test_sock_close(lfd);
    tool_context_free(tc);
}

static void studio_validation_and_templates_test(void) {
    // 1. Templates exist and validate cleanly for every kind/format.
    static const struct {
        StudioKind kind;
        bool ini;
    } tpls[] = {
        {STUDIO_KIND_PACK, false},
        {STUDIO_KIND_PACK, true},
        {STUDIO_KIND_AGENT, false},
        {STUDIO_KIND_AGENT, true},
        {STUDIO_KIND_SKILL, false},
        {STUDIO_KIND_MCP, false},
    };
    for (size_t i = 0; i < G_N_ELEMENTS(tpls); i++) {
        g_autofree char *fn = NULL;
        g_autofree char *code = studio_template_for(tpls[i].kind, tpls[i].ini, &fn);
        g_assert_nonnull(code);
        g_assert_nonnull(fn);
        StudioValidation *v = studio_validate_draft(tpls[i].kind, tpls[i].ini, fn, code);
        g_assert_nonnull(v);
        g_assert_true(v->valid);
        studio_validation_free(v);
    }

    // 2. Pack rejects agent=true and invalid Lua syntax.
    StudioValidation *bad_pack = studio_validate_draft(
        STUDIO_KIND_PACK, false, "p.lua", "return { name = \"p\", agent = true }");
    g_assert_false(bad_pack->valid);
    studio_validation_free(bad_pack);

    StudioValidation *bad_lua =
        studio_validate_draft(STUDIO_KIND_PACK, false, "p.lua", "return { broken = ");
    g_assert_false(bad_lua->valid);
    studio_validation_free(bad_lua);

    // 3. Agent rejects missing agent=true.
    StudioValidation *bad_ag = studio_validate_draft(
        STUDIO_KIND_AGENT, false, "p.lua", "return { name = \"p\", description = \"no\" }");
    g_assert_false(bad_ag->valid);
    studio_validation_free(bad_ag);

    // 4. Skill rejects missing YAML frontmatter.
    StudioValidation *bad_sk =
        studio_validate_draft(STUDIO_KIND_SKILL, false, "s.md", "# Just heading\nbody");
    g_assert_false(bad_sk->valid);
    studio_validation_free(bad_sk);

    // 5. MCP rejects invalid JSON / missing command & url.
    StudioValidation *bad_mcp =
        studio_validate_draft(STUDIO_KIND_MCP, false, "mcp.json", "{\"mcpServers\":{\"x\":{}}}");
    g_assert_false(bad_mcp->valid);
    studio_validation_free(bad_mcp);
}

static bool has_skill_with_pack(GPtrArray *skills, const char *name, const char *want_pack) {
    for (guint i = 0; skills && i < skills->len; i++) {
        const SkillInfo *sk = skills->pdata[i];
        if (sk && g_strcmp0(sk->name, name) == 0) {
            return !want_pack || g_strcmp0(sk->pack_name, want_pack) == 0;
        }
    }
    return false;
}

static void builtin_skills_pack_gating_test(void) {
    g_autofree char *tmp = g_dir_make_tmp("colo-skill-pack-XXXXXX", NULL);
    g_assert_nonnull(tmp);
    const char *old_xdg = g_getenv("XDG_CONFIG_HOME");
    g_autofree char *saved_xdg = old_xdg ? g_strdup(old_xdg) : NULL;
    g_setenv("XDG_CONFIG_HOME", tmp, TRUE);

    int rfd = workspace_open_root(tmp);
    g_assert_cmpint(rfd, >=, 0);
    ToolContext *tc = tool_context_new(rfd, tmp);

    // All 4 built-in skills present with correct owning pack_name by default.
    ProtocolProfile *prof = profile_new_default();
    g_autoptr(GPtrArray) all = tools_collect_skills(tmp, prof);
    g_assert_true(has_skill_with_pack(all, "design-review", "subagents"));
    g_assert_true(has_skill_with_pack(all, "colosseum-authoring", "skills"));
    g_assert_true(has_skill_with_pack(all, "lua-runtime", "exec"));
    g_assert_true(has_skill_with_pack(all, "browser", "browser"));

    // &skill browser loads cleanly when browser pack is enabled.
    const char *kind = NULL;
    Block br_blk = {.name = "skill", .argument = "browser", .body = g_string_new("")};
    g_autofree char *br_out = tool_execute_with_profile(tc, prof, &br_blk, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(br_out, "JS Console"));
    g_assert_nonnull(strstr(br_out, "&browser js"));
    g_string_free(br_blk.body, true);

    // Disabling each owning pack hides and blocks its built-in skill.
    static const struct {
        const char *pack;
        const char *skill;
    } cases[] = {
        {"subagents", "design-review"},
        {"skills", "colosseum-authoring"},
        {"exec", "lua-runtime"},
        {"browser", "browser"},
    };
    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        ProtocolProfile *p = profile_new_default();
        g_assert_true(profile_set_pack_enabled(p, cases[i].pack, false));
        g_autoptr(GPtrArray) sks = tools_collect_skills(tmp, p);
        g_assert_false(has_skill_with_pack(sks, cases[i].skill, NULL));

        Block b = {.name = "skill", .argument = (char *)cases[i].skill, .body = g_string_new("")};
        g_autofree char *res = tool_execute_with_profile(tc, p, &b, &kind);
        g_assert_cmpstr(kind, ==, "err");
        g_assert_nonnull(strstr(res, "notfound"));
        g_assert_nonnull(strstr(res, "(available:"));
        g_string_free(b.body, true);
        profile_free(p);
    }

    profile_free(prof);
    tool_context_free(tc);
    if (saved_xdg) {
        g_setenv("XDG_CONFIG_HOME", saved_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
}

typedef struct {
    test_sock_t lfd;
    test_sock_t cfd;
    GMutex send_mu;
    volatile gint stop;
    volatile gint eval_count;
    volatile gint shot_count;
    volatile gint selector_polls;
    volatile gint fail_next_nav;
    volatile gint req_api_finished;
    volatile gint req_shot_finished;
    volatile gint req_hung_active;
} MockCdpReadiness;

static void mock_send_locked(MockCdpReadiness *mr, const char *txt) {
    g_mutex_lock(&mr->send_mu);
    if (mr->cfd != TEST_INVALID_SOCK) {
        ws_send_server_text(mr->cfd, txt);
    }
    g_mutex_unlock(&mr->send_mu);
}

static gpointer mock_delayed_finish_nav(gpointer data) {
    MockCdpReadiness *mr = data;
    g_usleep(120000);
    mock_send_locked(mr, "{\"method\":\"Page.loadEventFired\",\"params\":{}}");
    mock_send_locked(mr, "{\"method\":\"Page.frameStoppedLoading\",\"params\":{\"frameId\":\"F1\"}}");
    g_usleep(60000);
    mock_send_locked(mr, "{\"method\":\"Network.loadingFinished\",\"params\":{\"requestId\":\"req-api\"}}");
    g_atomic_int_set(&mr->req_api_finished, 1);
    return NULL;
}

static gpointer mock_delayed_finish_shot(gpointer data) {
    MockCdpReadiness *mr = data;
    g_usleep(180000);
    mock_send_locked(mr, "{\"method\":\"Network.loadingFinished\",\"params\":{\"requestId\":\"req-shot\"}}");
    g_atomic_int_set(&mr->req_shot_finished, 1);
    return NULL;
}

static gpointer mock_cdp_readiness_thread(gpointer data) {
    MockCdpReadiness *mr = data;
    test_sock_t cfd = accept(mr->lfd, NULL, NULL);
    if (cfd == TEST_INVALID_SOCK) return NULL;
    char req[4096] = {0};
    if (test_sock_read(cfd, req, sizeof req - 1) <= 0) {
        test_sock_close(cfd);
        return NULL;
    }
    char ws_key[256] = {0};
    const char *kh = g_strrstr(req, "Sec-WebSocket-Key:");
    if (kh) {
        kh += strlen("Sec-WebSocket-Key:");
        while (*kh == ' ' || *kh == '\t') {
            kh++;
        }
        size_t kl = strcspn(kh, "\r\n");
        if (kl < sizeof ws_key) {
            memcpy(ws_key, kh, kl);
            ws_key[kl] = '\0';
        }
    }
    g_autofree char *acc_src =
        g_strconcat(ws_key, "258EAFA5-E914-47DA-95CA-C5AB0DC85B11", NULL);
    GChecksum *sha = g_checksum_new(G_CHECKSUM_SHA1);
    g_checksum_update(sha, (const guchar *)acc_src, (gssize)strlen(acc_src));
    guint8 dig[20];
    gsize dlen = sizeof dig;
    g_checksum_get_digest(sha, dig, &dlen);
    g_checksum_free(sha);
    g_autofree char *acc_b64 = g_base64_encode(dig, dlen);
    g_autofree char *resp = g_strdup_printf(
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: %s\r\n\r\n",
        acc_b64);
    test_sock_write_all(cfd, resp, strlen(resp));
    g_mutex_lock(&mr->send_mu);
    mr->cfd = cfd;
    g_mutex_unlock(&mr->send_mu);

    GPtrArray *threads = g_ptr_array_new();
    char msg[16384];
    while (!g_atomic_int_get(&mr->stop) && ws_read_client_text(cfd, msg, sizeof msg)) {
        g_autoptr(JsonParser) p = json_parser_new();
        if (!json_parser_load_from_data(p, msg, -1, NULL)) continue;
        JsonObject *o = json_node_get_object(json_parser_get_root(p));
        int id = (int)json_object_get_int_member(o, "id");
        const char *method = json_object_get_string_member(o, "method");
        JsonObject *params = (json_object_has_member(o, "params") &&
                              JSON_NODE_HOLDS_OBJECT(json_object_get_member(o, "params")))
                                 ? json_object_get_object_member(o, "params")
                                 : NULL;
        g_autofree char *reply = NULL;
        if (g_str_equal(method, "Page.navigate")) {
            if (g_atomic_int_get(&mr->fail_next_nav)) {
                g_atomic_int_set(&mr->fail_next_nav, 0);
                reply = g_strdup_printf(
                    "{\"id\":%d,\"result\":{\"frameId\":\"F1\",\"errorText\":\"net::ERR_CONNECTION_REFUSED\"}}",
                    id);
            } else {
                mock_send_locked(mr, "{\"method\":\"Page.frameStartedLoading\",\"params\":{\"frameId\":\"F1\"}}");
                mock_send_locked(
                    mr,
                    "{\"method\":\"Network.requestWillBeSent\",\"params\":{\"requestId\":\"req-sse\","
                    "\"type\":\"EventSource\",\"request\":{\"url\":\"http://127.0.0.1/events\"}}}");
                mock_send_locked(
                    mr,
                    "{\"method\":\"Network.requestWillBeSent\",\"params\":{\"requestId\":\"req-api\","
                    "\"type\":\"Fetch\",\"request\":{\"url\":\"http://127.0.0.1/api\"}}}");
                reply = g_strdup_printf(
                    "{\"id\":%d,\"result\":{\"frameId\":\"F1\",\"loaderId\":\"L1\"}}", id);
                mock_send_locked(mr, reply);
                g_clear_pointer(&reply, g_free);
                g_ptr_array_add(threads, g_thread_new("nav-fin", mock_delayed_finish_nav, mr));
            }
        } else if (g_str_equal(method, "Runtime.evaluate")) {
            const char *expr = (params && json_object_has_member(params, "expression"))
                                   ? json_object_get_string_member(params, "expression")
                                   : "";
            if (strstr(expr, "arm-shot-delay")) {
                mock_send_locked(
                    mr,
                    "{\"method\":\"Network.requestWillBeSent\",\"params\":{\"requestId\":\"req-shot\","
                    "\"type\":\"Fetch\",\"request\":{\"url\":\"http://127.0.0.1/data\"}}}");
                g_ptr_array_add(threads, g_thread_new("shot-fin", mock_delayed_finish_shot, mr));
                reply = g_strdup_printf(
                    "{\"id\":%d,\"result\":{\"result\":{\"type\":\"string\",\"value\":\"armed\"}}}",
                    id);
            } else if (strstr(expr, "arm-hung-req")) {
                g_atomic_int_set(&mr->req_hung_active, 1);
                mock_send_locked(
                    mr,
                    "{\"method\":\"Network.requestWillBeSent\",\"params\":{\"requestId\":\"req-hung\","
                    "\"type\":\"Fetch\",\"request\":{\"url\":\"http://127.0.0.1/hung\"}}}");
                reply = g_strdup_printf(
                    "{\"id\":%d,\"result\":{\"result\":{\"type\":\"string\",\"value\":\"hung\"}}}",
                    id);
            } else if (strstr(expr, "clear-hung-req")) {
                g_atomic_int_set(&mr->req_hung_active, 0);
                mock_send_locked(
                    mr,
                    "{\"method\":\"Network.loadingFinished\",\"params\":{\"requestId\":\"req-hung\"}}");
                reply = g_strdup_printf(
                    "{\"id\":%d,\"result\":{\"result\":{\"type\":\"string\",\"value\":\"cleared\"}}}",
                    id);
            } else {
                g_atomic_int_inc(&mr->eval_count);
                if (strstr(expr, "readyState") && strstr(expr, "pendingImages")) {
                    reply = g_strdup_printf(
                        "{\"id\":%d,\"result\":{\"result\":{\"type\":\"string\",\"value\":"
                        "\"{\\\"readyState\\\":\\\"complete\\\",\\\"fontsReady\\\":true,\\\"pendingImages\\\":0}\"}}}",
                        id);
                } else if (strstr(expr, "data-colo-ref")) {
                    reply = g_strdup_printf(
                        "{\"id\":%d,\"result\":{\"result\":{\"type\":\"string\",\"value\":"
                        "\"{\\\"url\\\":\\\"http://127.0.0.1/app\\\",\\\"title\\\":\\\"App\\\","
                        "\\\"vw\\\":1280,\\\"vh\\\":800,\\\"sw\\\":1280,\\\"sh\\\":800,"
                        "\\\"elements\\\":[],\\\"text\\\":\\\"ok\\\"}\"}}}",
                        id);
                } else if (strstr(expr, ".ready")) {
                    gint n = g_atomic_int_add(&mr->selector_polls, 1) + 1;
                    reply = g_strdup_printf(
                        "{\"id\":%d,\"result\":{\"result\":{\"type\":\"boolean\",\"value\":%s}}}",
                        id, n >= 2 ? "true" : "false");
                } else if (strstr(expr, ".spinner") || strstr(expr, "requestAnimationFrame")) {
                    reply = g_strdup_printf(
                        "{\"id\":%d,\"result\":{\"result\":{\"type\":\"boolean\",\"value\":true}}}",
                        id);
                } else {
                    reply = g_strdup_printf(
                        "{\"id\":%d,\"result\":{\"result\":{\"type\":\"string\",\"value\":\"ok\"}}}",
                        id);
                }
            }
        } else if (g_str_equal(method, "Page.captureScreenshot")) {
            g_atomic_int_inc(&mr->shot_count);
            reply = g_strdup_printf(
                "{\"id\":%d,\"result\":{\"data\":"
                "\"iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=\"}}",
                id);
        } else {
            reply = g_strdup_printf("{\"id\":%d,\"result\":{}}", id);
        }
        if (reply) {
            mock_send_locked(mr, reply);
        }
    }
    g_mutex_lock(&mr->send_mu);
    mr->cfd = TEST_INVALID_SOCK;
    g_mutex_unlock(&mr->send_mu);
    test_sock_close(cfd);
    for (guint i = 0; i < threads->len; i++) {
        g_thread_join(threads->pdata[i]);
    }
    g_ptr_array_free(threads, TRUE);
    return NULL;
}

static void browser_readiness_test(void) {
    g_autofree char *dir = g_dir_make_tmp("colosseum-cdp-ready-XXXXXX", NULL);
    test_sock_t lfd = socket(AF_INET, SOCK_STREAM, 0);
    int yes = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof yes);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    g_assert_cmpint(bind(lfd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    g_assert_cmpint(listen(lfd, 4), ==, 0);
    socklen_t alen = sizeof addr;
    getsockname(lfd, (struct sockaddr *)&addr, &alen);
    int port = ntohs(addr.sin_port);

    MockCdpReadiness mr = {.lfd = lfd, .cfd = TEST_INVALID_SOCK};
    g_mutex_init(&mr.send_mu);
    GThread *th = g_thread_new("mock-cdp-ready", mock_cdp_readiness_thread, &mr);

    ToolContext *tc = tool_context_new(-1, dir);
    g_autofree char *ws_url = g_strdup_printf("ws://127.0.0.1:%d/devtools/page/1", port);
    g_autofree char *err = NULL;
    g_assert_true(browser_attach_ws_for_test(tc, ws_url, &err));

    const char *kind = NULL;

    // 1. open waits for loadEventFired + req-api while ignoring EventSource req-sse
    g_autofree char *open_out =
        browser_execute_command(tc, "open http://127.0.0.1/app timeout=4000", "", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_cmpint(g_atomic_int_get(&mr.req_api_finished), ==, 1);
    g_assert_nonnull(strstr(open_out, "ready: settled"));

    // 2. open fails immediately on Page.navigate errorText
    g_atomic_int_set(&mr.fail_next_nav, 1);
    g_autofree char *nav_err =
        browser_execute_command(tc, "open http://127.0.0.1:1/bad", "", &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(nav_err, "ERR_CONNECTION_REFUSED"));

    // 3. shot auto-waits for delayed req-shot; shot nowait skips Runtime.evaluate
    g_autofree char *arm1 = browser_execute_command(tc, "eval", "'arm-shot-delay'", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_autofree char *shot1 = browser_execute_command(tc, "shot timeout=4000", "", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(shot1, "saved "));
    g_assert_cmpint(g_atomic_int_get(&mr.req_shot_finished), ==, 1);
    g_assert_null(strstr(shot1, "warning:"));
    GPtrArray *imgs1 = tool_context_take_images(tc);
    g_assert_true(!imgs1 || imgs1->len == 0);
    if (imgs1) g_ptr_array_unref(imgs1);

    gint evals_before = g_atomic_int_get(&mr.eval_count);
    g_autofree char *shot_nw = browser_execute_command(tc, "shot nowait", "", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(shot_nw, "saved "));
    g_assert_cmpint(g_atomic_int_get(&mr.eval_count), ==, evals_before);
    GPtrArray *imgs2 = tool_context_take_images(tc);
    g_assert_true(!imgs2 || imgs2->len == 0);
    if (imgs2) g_ptr_array_unref(imgs2);

    // 4. shot timeout=500 with hung request still saves PNG with warning
    g_autofree char *arm2 = browser_execute_command(tc, "eval", "'arm-hung-req'", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_autofree char *shot_warn = browser_execute_command(tc, "shot timeout=500", "", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(shot_warn, "saved "));
    g_assert_nonnull(strstr(shot_warn, "warning:"));
    g_assert_nonnull(strstr(shot_warn, "pending request"));
    GPtrArray *imgs3 = tool_context_take_images(tc);
    g_assert_true(!imgs3 || imgs3->len == 0);
    if (imgs3) g_ptr_array_unref(imgs3);

    g_autofree char *clr = browser_execute_command(tc, "eval", "'clear-hung-req'", &kind);
    g_assert_cmpstr(kind, ==, "out");

    // 5. wait selector, gone, idle, and fixed delay
    g_autofree char *w_sel =
        browser_execute_command(tc, "wait selector=.ready timeout=2000", "", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(w_sel, "matched .ready"));
    g_assert_cmpint(g_atomic_int_get(&mr.selector_polls), >=, 2);

    g_autofree char *w_gone =
        browser_execute_command(tc, "wait gone=.spinner timeout=2000", "", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(w_gone, "matched .spinner"));

    g_autofree char *w_idle = browser_execute_command(tc, "wait idle timeout=2000", "", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(w_idle, "settled"));

    g_autofree char *w_ms = browser_execute_command(tc, "wait 50", "", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(w_ms, "done"));

    g_atomic_int_set(&mr.stop, 1);
    g_autofree char *close_out = browser_execute_command(tc, "close", "", &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_thread_join(th);
    test_sock_close(lfd);
    g_mutex_clear(&mr.send_mu);
    tool_context_free(tc);
}

typedef struct {
    test_sock_t lfd;
    volatile gint stop;
    volatile gint req_count;
    volatile gint saw_inm;
    volatile gint delay_ms;
} MockModelsDevSrv;

static gpointer mock_models_dev_thread(gpointer data) {
    MockModelsDevSrv *ms = data;
    while (!g_atomic_int_get(&ms->stop)) {
        struct pollfd pfd = {.fd = ms->lfd, .events = TEST_POLLIN};
        if (test_sock_poll(&pfd, 1, 50) <= 0) continue;
        test_sock_t cfd = accept(ms->lfd, NULL, NULL);
        if (cfd == TEST_INVALID_SOCK) continue;
        char buf[8192] = {0};
        int n = (int)test_sock_read(cfd, buf, sizeof buf - 1);
        if (n > 0) {
            gint dms = g_atomic_int_get(&ms->delay_ms);
            if (dms > 0) {
                g_usleep((gulong)dms * 1000UL);
            }
            g_atomic_int_inc(&ms->req_count);
            g_autofree char *low = g_ascii_strdown(buf, n);
            if (strstr(low, "if-none-match:") && strstr(low, "\"test-etag-1\"")) {
                g_atomic_int_set(&ms->saw_inm, 1);
                const char *r304 =
                    "HTTP/1.1 304 Not Modified\r\n"
                    "ETag: \"test-etag-1\"\r\n"
                    "Connection: close\r\n\r\n";
                test_sock_write_all(cfd, r304, strlen(r304));
            } else {
                const char *body =
                    "{\"vendor\":{\"models\":{\"vendor/future-model-9\":{"
                    "\"id\":\"vendor/future-model-9\","
                    "\"reasoning\":true,"
                    "\"limit\":{\"context\":512000,\"output\":65536},"
                    "\"modalities\":{\"input\":[\"text\",\"image\"]},"
                    "\"reasoning_options\":[{\"type\":\"effort\",\"values\":[\"low\",\"high\",\"max\"]}]"
                    "}}}}";
                g_autofree char *http = g_strdup_printf(
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Type: application/json\r\n"
                    "ETag: \"test-etag-1\"\r\n"
                    "Content-Length: %zu\r\n"
                    "Connection: close\r\n\r\n%s",
                    strlen(body), body);
                test_sock_write_all(cfd, http, strlen(http));
            }
        }
        test_sock_close(cfd);
    }
    return NULL;
}

static void models_db_live_cache_test(void) {
    const char *orig_cache = g_getenv("XDG_CACHE_HOME");
    const char *orig_no_dev = g_getenv("COLOSSEUM_NO_MODELS_DEV");
    const char *orig_url = g_getenv("COLOSSEUM_MODELS_DEV_URL");
    const char *orig_cfg = g_getenv("XDG_CONFIG_HOME");
    g_autofree char *saved_cache = orig_cache ? g_strdup(orig_cache) : NULL;
    g_autofree char *saved_no_dev = orig_no_dev ? g_strdup(orig_no_dev) : NULL;
    g_autofree char *saved_url = orig_url ? g_strdup(orig_url) : NULL;
    g_autofree char *saved_cfg = orig_cfg ? g_strdup(orig_cfg) : NULL;
    g_autofree char *tmp_cache = g_dir_make_tmp("colosseum-models-cache-XXXXXX", NULL);
    g_autofree char *tmp_cfg = g_dir_make_tmp("colosseum-models-cfg-XXXXXX", NULL);
    g_setenv("XDG_CACHE_HOME", tmp_cache, TRUE);
    g_setenv("XDG_CONFIG_HOME", tmp_cfg, TRUE);
    models_db_live_reset_for_test();

    test_sock_t lfd = socket(AF_INET, SOCK_STREAM, 0);
    int yes = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof yes);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    g_assert_cmpint(bind(lfd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    g_assert_cmpint(listen(lfd, 4), ==, 0);
    socklen_t alen = sizeof addr;
    getsockname(lfd, (struct sockaddr *)&addr, &alen);
    int port = ntohs(addr.sin_port);

    MockModelsDevSrv ms = {.lfd = lfd, .delay_ms = 200};
    GThread *th = g_thread_new("mock-models-dev", mock_models_dev_thread, &ms);

    g_autofree char *url = g_strdup_printf("http://127.0.0.1:%d/api.json", port);

    // 1. Cold cache wait_ready() blocks until delayed fetch completes, then returns immediately.
    g_unsetenv("COLOSSEUM_NO_MODELS_DEV");
    g_setenv("COLOSSEUM_MODELS_DEV_URL", url, TRUE);
    gint64 t0 = g_get_monotonic_time();
    g_assert_true(models_db_wait_ready("future-model-9", NULL, 5000));
    gint64 waited_ms = (g_get_monotonic_time() - t0) / 1000;
    g_assert_cmpint((int)waited_ms, >=, 120);

    gint64 t1 = g_get_monotonic_time();
    g_assert_true(models_db_wait_ready("future-model-9", NULL, 5000));
    gint64 cached_ms = (g_get_monotonic_time() - t1) / 1000;
    g_assert_cmpint((int)cached_ms, <, 80);

    // Early abort when cancel_flag is set (must start from cold disk cache).
    g_atomic_int_set(&ms.delay_ms, 0);
    g_autofree char *tsv_tmp = g_build_filename(tmp_cache, "colosseum", "models-catalog.tsv", NULL);
    unlink(tsv_tmp);
    models_db_live_reset_for_test();
    volatile gint cancelled = 1;
    g_assert_false(models_db_wait_ready("future-model-9", &cancelled, 5000));
    models_db_live_reset_for_test();

    // 2. Sync fetch + ETag 304 + disk TSV reload.
    g_autofree char *err = NULL;
    g_assert_true(models_db_refresh_sync_url(url, &err));
    g_assert_null(err);

    g_autofree char *tsv = g_build_filename(tmp_cache, "colosseum", "models-catalog.tsv", NULL);
    g_assert_true(g_file_test(tsv, G_FILE_TEST_IS_REGULAR));

    ModelDbEntry entry = {0};
    g_assert_true(models_db_find("future-model-9", &entry));
    g_assert_cmpuint(entry.context_window, ==, 512000u);
    g_assert_cmpuint(entry.max_output, ==, 65536u);
    g_assert_true((entry.flags & MODEL_FLAG_EFFORT_MAX) != 0);
    g_assert_true((entry.flags & MODEL_FLAG_VISION) != 0);
    g_assert_cmpint(llm_infer_context_window("future-model-9"), ==, 512000);

    ColoConfig cfg = {.provider_kind = "openai", .model = "future-model-9"};
    g_autoptr(GPtrArray) levels = llm_supported_effort_levels(&cfg);
    g_assert_true(str_arr_has(levels, "off"));
    g_assert_true(str_arr_has(levels, "low"));
    g_assert_true(str_arr_has(levels, "high"));
    g_assert_true(str_arr_has(levels, "max"));
    g_assert_false(str_arr_has(levels, "medium"));

    // Second refresh sends If-None-Match and receives 304 Not Modified.
    g_assert_true(models_db_refresh_sync_url(url, &err));
    g_assert_cmpint(g_atomic_int_get(&ms.saw_inm), ==, 1);

    // Reset in-memory table and verify offline reload from disk TSV.
    models_db_live_reset_for_test();
    memset(&entry, 0, sizeof entry);
    g_assert_true(models_db_find("future-model-9", &entry));
    g_assert_cmpuint(entry.context_window, ==, 512000u);

    // Schema mismatch on disk TSV is rejected.
    g_assert_true(g_file_set_contents(
        tsv, "# schema=1 fetched=4000000000 etag=\"old\"\nfuture-model-9\t512000\t65536\t0\n", -1,
        NULL));
    models_db_live_reset_for_test();
    memset(&entry, 0, sizeof entry);
    g_assert_false(models_db_find("future-model-9", &entry));

    // 3. Offline --models-file: flat JSON and headerless TSV with readable flags.
    g_autofree char *flat_json = g_build_filename(tmp_cache, "flat.json", NULL);
    g_assert_true(g_file_set_contents(
        flat_json,
        "{\"airgap/custom-coder\":{\"context_window\":262144,\"max_output\":16384,"
        "\"reasoning\":\"effort\",\"efforts\":[\"low\",\"high\"],\"vision\":true}}",
        -1, NULL));
    g_assert_true(models_db_set_file(flat_json, &err));
    g_assert_null(err);
    memset(&entry, 0, sizeof entry);
    g_assert_true(models_db_find("custom-coder", &entry));
    g_assert_cmpuint(entry.context_window, ==, 262144u);
    g_assert_cmpuint(entry.max_output, ==, 16384u);
    g_assert_true((entry.flags & MODEL_FLAG_VISION) != 0);
    g_assert_true((entry.flags & MODEL_FLAG_EFFORT_HIGH) != 0);
    g_assert_true((entry.flags & MODEL_FLAG_EFFORT_MEDIUM) == 0);

    g_autofree char *custom_tsv = g_build_filename(tmp_cache, "custom.tsv", NULL);
    g_assert_true(g_file_set_contents(
        custom_tsv, "local/plain-model\t65536\t8192\tno_reasoning,vision\n", -1, NULL));
    g_assert_true(models_db_set_file(custom_tsv, &err));
    g_assert_null(err);
    memset(&entry, 0, sizeof entry);
    g_assert_true(models_db_find("local/plain-model", &entry));
    g_assert_cmpuint(entry.context_window, ==, 65536u);
    g_assert_cmpuint(entry.max_output, ==, 8192u);
    g_assert_true((entry.flags & MODEL_FLAG_NO_REASONING) != 0);
    g_assert_true((entry.flags & MODEL_FLAG_VISION) != 0);
    ColoConfig plain_cfg = {.provider_kind = "openai", .model = "local/plain-model"};
    g_autoptr(GPtrArray) plain_eff = llm_supported_effort_levels(&plain_cfg);
    g_assert_cmpuint(plain_eff->len, ==, 1u);
    g_assert_cmpstr(plain_eff->pdata[0], ==, "off");

    // 4. --no-models-db ignores disk cache while explicit per-model overrides still win.
    models_db_live_reset_for_test();
    g_assert_true(g_file_set_contents(
        tsv,
        "# schema=2 fetched=4000000000 etag=\"x\"\ncached-only\t131072\t8192\t0\n", -1, NULL));
    ColoConfig *ov_cfg = config_load();
    config_set_no_models_db(ov_cfg, true);
    config_set_max_tokens(ov_cfg, 12345, true);
    config_upsert_model_override(ov_cfg, "airgap/my-llm", 98304, 12000, "off", NULL, 1);
    g_assert_true(config_save(ov_cfg, NULL));
    config_free(ov_cfg);

    ColoConfig *reloaded = config_load();
    g_assert_true(reloaded->no_models_db);
    g_assert_true(reloaded->max_tokens_manual);
    g_assert_cmpint(reloaded->max_tokens, ==, 12345);
    g_assert_true(config_apply_models_db(reloaded, &err));
    g_assert_null(err);
    g_assert_false(models_db_find("cached-only", &entry));
    g_assert_true(models_db_find("airgap/my-llm", &entry));
    g_assert_cmpuint(entry.context_window, ==, 98304u);
    g_assert_cmpuint(entry.max_output, ==, 12000u);
    g_assert_true((entry.flags & MODEL_FLAG_NO_REASONING) != 0);
    g_assert_true((entry.flags & MODEL_FLAG_VISION) != 0);
    config_free(reloaded);

    // Friendly nested metadata.raw error extraction.
    g_autofree char *nested_err = llm_extract_error_message(
        "{\"error\":{\"message\":\"Provider returned error\",\"metadata\":{\"raw\":\"{\\\"error\\\":{\\\"message\\\":\\\"Rate limit reached for RPM\\\"}}\"}}}");
    g_assert_cmpstr(nested_err, ==, "Rate limit reached for RPM");
    g_autofree char *plain_raw_err = llm_extract_error_message(
        "{\"error\":{\"message\":\"Provider returned error\",\"metadata\":{\"raw\":\"Upstream overloaded, retry in 30s\"}}}");
    g_assert_cmpstr(plain_raw_err, ==, "Upstream overloaded, retry in 30s");

    g_atomic_int_set(&ms.stop, 1);
    g_thread_join(th);
    test_sock_close(lfd);
    models_db_live_reset_for_test();
    if (saved_cache) g_setenv("XDG_CACHE_HOME", saved_cache, TRUE);
    else g_unsetenv("XDG_CACHE_HOME");
    if (saved_cfg) g_setenv("XDG_CONFIG_HOME", saved_cfg, TRUE);
    else g_unsetenv("XDG_CONFIG_HOME");
    if (saved_no_dev) g_setenv("COLOSSEUM_NO_MODELS_DEV", saved_no_dev, TRUE);
    else g_unsetenv("COLOSSEUM_NO_MODELS_DEV");
    if (saved_url) g_setenv("COLOSSEUM_MODELS_DEV_URL", saved_url, TRUE);
    else g_unsetenv("COLOSSEUM_MODELS_DEV_URL");
}

static void dsml_markup_and_recovery_test(void) {
    // Double-bar, single-bar, ASCII-bar DSML and XML tool-call markers are all detected.
    const char *dsml_double =
        "<\xef\xbd\x9c\xef\xbd\x9c" "DSML\xef\xbd\x9c\xef\xbd\x9c calls>\n"
        "<\xef\xbd\x9c\xef\xbd\x9c" "DSML\xef\xbd\x9c\xef\xbd\x9c invoke name=\"skill\">\n"
        "<\xef\xbd\x9c\xef\xbd\x9c" "DSML\xef\xbd\x9c\xef\xbd\x9c parameter name=\"name\" string=\"true\">browser"
        "</\xef\xbd\x9c\xef\xbd\x9c" "DSML\xef\xbd\x9c\xef\xbd\x9c parameter>\n"
        "</\xef\xbd\x9c\xef\xbd\x9c" "DSML\xef\xbd\x9c\xef\xbd\x9c invoke>\n"
        "</\xef\xbd\x9c\xef\xbd\x9c" "DSML\xef\xbd\x9c\xef\xbd\x9c calls>";
    const char *dsml_single = "<\xef\xbd\x9c" "DSML\xef\xbd\x9c calls>\n</\xef\xbd\x9c" "DSML\xef\xbd\x9c calls>";
    g_assert_true(protocol_has_leaked_tool_markup(dsml_double));
    g_assert_true(protocol_has_leaked_tool_markup(dsml_single));
    g_assert_true(protocol_has_leaked_tool_markup("<|DSML|calls>"));
    g_assert_true(protocol_has_leaked_tool_markup("<tool_call>foo</tool_call>"));
    g_assert_true(protocol_has_leaked_tool_markup("<function_calls><invoke name=\"bash\"></invoke></function_calls>"));
    g_assert_false(protocol_has_leaked_tool_markup("&status ok\n&read README.md\n&end"));
    g_assert_false(protocol_has_leaked_tool_markup("Normal reply with <b>bold</b> HTML."));

    ProtocolProfile *def = profile_new_default();
    // 1. Standalone DSML is rejected as a parse error.
    Batch *b = protocol_parse_with_profile(dsml_double, strlen(dsml_double), COMPLETE, def);
    g_assert_cmpstr(b->issue, ==, "parse");
    g_assert_cmpuint(b->blocks->len, ==, 0);
    batch_free(b);

    // 2. Mixed valid prefix (&status/&todo) followed by DSML is also rejected cleanly.
    g_autofree char *mixed = g_strdup_printf(
        "&status Planning\n&todo\n[~] First step\n%s\n&end", dsml_double);
    b = protocol_parse_with_profile(mixed, strlen(mixed), COMPLETE, def);
    g_assert_cmpstr(b->issue, ==, "parse");
    g_assert_cmpuint(b->blocks->len, ==, 0);
    batch_free(b);

    // 3. Code bodies (&write, &lua) containing DSML literals are still accepted.
    g_autofree char *in_write = g_strdup_printf(
        "&write detector.c\nconst char *m = \"%s\";\n&end", "<\xef\xbd\x9c\xef\xbd\x9c" "DSML\xef\xbd\x9c\xef\xbd\x9c calls>");
    b = protocol_parse_with_profile(in_write, strlen(in_write), COMPLETE, def);
    g_assert_null(b->issue);
    g_assert_cmpuint(b->blocks->len, ==, 1);
    batch_free(b);

    g_autofree char *in_lua = g_strdup_printf(
        "&lua\nlocal s = \"%s\"\nprint(s)\n&end", "<\xef\xbd\x9c\xef\xbd\x9c" "DSML\xef\xbd\x9c\xef\xbd\x9c calls>");
    b = protocol_parse_with_profile(in_lua, strlen(in_lua), COMPLETE, def);
    g_assert_null(b->issue);
    g_assert_cmpuint(b->blocks->len, ==, 1);
    batch_free(b);
    profile_free(def);

    // 4. Live agent loop rejects DSML (does NOT wrap in &final), sends §err parse, and recovers.
    g_autofree char *tmp = g_dir_make_tmp("colo-dsml-XXXXXX", NULL);
    const char *old_xdg = g_getenv("XDG_CONFIG_HOME");
    g_autofree char *saved_xdg = old_xdg ? g_strdup(old_xdg) : NULL;
    g_setenv("XDG_CONFIG_HOME", tmp, TRUE);

    test_sock_t fd = socket(AF_INET, SOCK_STREAM, 0);
    g_assert_true(fd != TEST_INVALID_SOCK);
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof opt);
    struct sockaddr_in addr = {.sin_family = AF_INET,
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                               .sin_port = 0};
    g_assert_cmpint(bind(fd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    socklen_t alen = sizeof addr;
    g_assert_cmpint(getsockname(fd, (struct sockaddr *)&addr, &alen), ==, 0);
    g_assert_cmpint(listen(fd, 8), ==, 0);

    MockSseServer srv = {.listen_fd = fd,
                         .port = ntohs(addr.sin_port),
                         .replies = g_ptr_array_new(),
                         .requests = g_ptr_array_new_with_free_func(g_free)};
    g_mutex_init(&srv.lock);
    MockReply r1 = {200, (char *)dsml_double};
    MockReply r2 = {200, "&final\nRecovered cleanly.\n&end"};
    MockReply r3 = {200, "The skill list in `§env` has 5 entries."};
    g_ptr_array_add(srv.replies, &r1);
    g_ptr_array_add(srv.replies, &r2);
    g_ptr_array_add(srv.replies, &r3);
    GThread *th = g_thread_new("mock-dsml", mock_sse_thread, &srv);

    ColoConfig *cfg = config_load();
    g_free(cfg->base_url);
    g_free(cfg->api_key);
    g_free(cfg->model);
    cfg->base_url = g_strdup_printf("http://127.0.0.1:%d/v1", srv.port);
    cfg->api_key = g_strdup("test-key");
    cfg->model = g_strdup("mock-model");
    cfg->max_tokens = 4096;

    Session s;
    g_assert_true(session_open(&s, tmp, ":memory:"));
    ProtocolProfile *prof = agent_default_profile(cfg);
    Agent *a = agent_new(&s, cfg, prof);
    AgentOutcome out = agent_run_user(a, "Create a game", NULL);
    g_assert_cmpint(out, ==, AGENT_DONE);
    g_assert_cmpuint(srv.requests->len, ==, 2);
    const char *req2 = srv.requests->pdata[1];
    g_assert_nonnull(strstr(req2, "DSML tool-call markup is not supported"));
    g_assert_nonnull(strstr(req2, "[rejected: response used unsupported native tool-call markup"));
    g_assert_null(strstr(req2, "\xef\xbd\x9c" "DSML\xef\xbd\x9c"));
    g_assert_nonnull(strstr(req2, "plain-text"));
    g_autofree char *latest_say = session_latest(&s, "say");
    g_assert_cmpstr(latest_say, ==, "Recovered cleanly.");
    // After recovery, the rejected DSML pair is rolled back from live LLM history.
    for (guint i = 0; i < a->history->len; i++) {
        const LlmMessage *m = a->history->pdata[i];
        if (i > 0) {
            const LlmMessage *prev = a->history->pdata[i - 1];
            g_assert_false(g_str_equal(prev->role, "user") && g_str_equal(m->role, "user"));
        }
        if (m->content) {
            g_assert_null(strstr(m->content, "[rejected: response used unsupported native tool-call markup"));
            g_assert_null(strstr(m->content, "DSML tool-call markup is not supported"));
        }
    }

    // Inline §env in plain prose must still wrap cleanly as &final without a parse retry.
    AgentOutcome out2 = agent_run_user(a, "How many skills?", NULL);
    g_assert_cmpint(out2, ==, AGENT_DONE);
    g_assert_cmpuint(srv.requests->len, ==, 3);
    g_autofree char *latest_say2 = session_latest(&s, "say");
    g_assert_cmpstr(latest_say2, ==, "The skill list in `§env` has 5 entries.");

    agent_free(a);
    session_close(&s);
    config_free(cfg);
    g_atomic_int_set(&srv.stop, 1);
    g_thread_join(th);
    test_sock_close(fd);
    g_ptr_array_unref(srv.replies);
    g_ptr_array_unref(srv.requests);
    g_mutex_clear(&srv.lock);
    if (saved_xdg) {
        g_setenv("XDG_CONFIG_HOME", saved_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
}

static void todo_and_status_reminders_test(void) {
    g_autofree char *tmp = g_dir_make_tmp("colo-remind-XXXXXX", NULL);
    const char *old_xdg = g_getenv("XDG_CONFIG_HOME");
    g_autofree char *saved_xdg = old_xdg ? g_strdup(old_xdg) : NULL;
    g_setenv("XDG_CONFIG_HOME", tmp, TRUE);
    g_autofree char *note_path = g_build_filename(tmp, "note.txt", NULL);
    g_assert_true(g_file_set_contents(note_path, "hello\n", -1, NULL));

    // Part 1: status reminder fires at step 2, resets on &status; todo reminder fires at step 3.
    test_sock_t fd = socket(AF_INET, SOCK_STREAM, 0);
    g_assert_true(fd != TEST_INVALID_SOCK);
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof opt);
    struct sockaddr_in addr = {.sin_family = AF_INET,
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                               .sin_port = 0};
    g_assert_cmpint(bind(fd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    socklen_t alen = sizeof addr;
    g_assert_cmpint(getsockname(fd, (struct sockaddr *)&addr, &alen), ==, 0);
    g_assert_cmpint(listen(fd, 8), ==, 0);

    MockSseServer srv = {.listen_fd = fd,
                         .port = ntohs(addr.sin_port),
                         .replies = g_ptr_array_new(),
                         .requests = g_ptr_array_new_with_free_func(g_free)};
    g_mutex_init(&srv.lock);
    MockReply r1 = {200, "&read note.txt\n&end"};
    MockReply r2 = {200, "&read note.txt\n&end"};
    MockReply r3 = {200, "&memo\nUnique checkpoint: note is current.\n"
                         "&status Checking again\n&read note.txt\n&end"};
    MockReply r4 = {200, "&final\nDone.\n&end"};
    g_ptr_array_add(srv.replies, &r1);
    g_ptr_array_add(srv.replies, &r2);
    g_ptr_array_add(srv.replies, &r3);
    g_ptr_array_add(srv.replies, &r4);
    GThread *th = g_thread_new("mock-remind", mock_sse_thread, &srv);

    ColoConfig *cfg = config_load();
    g_free(cfg->base_url);
    g_free(cfg->api_key);
    g_free(cfg->model);
    cfg->base_url = g_strdup_printf("http://127.0.0.1:%d/v1", srv.port);
    cfg->api_key = g_strdup("test-key");
    cfg->model = g_strdup("mock-model");
    cfg->max_tokens = 4096;

    Session s;
    g_assert_true(session_open(&s, tmp, ":memory:"));
    ProtocolProfile *prof = agent_default_profile(cfg);
    Agent *a = agent_new(&s, cfg, prof);
    AgentOutcome out = agent_run_user(a, "Multi-step task", NULL);
    g_assert_cmpint(out, ==, AGENT_DONE);
    g_assert_cmpuint(srv.requests->len, ==, 4);
    // After step 1: no status, memo, or todo reminder yet.
    g_assert_null(strstr(srv.requests->pdata[1], "remind status:"));
    g_assert_null(strstr(srv.requests->pdata[1], "remind memo:"));
    g_assert_null(strstr(srv.requests->pdata[1], "remind todo:"));
    // After step 2: status and memo reminders fire (no todo reminder yet).
    g_assert_nonnull(strstr(srv.requests->pdata[2], "remind status:"));
    g_assert_nonnull(strstr(srv.requests->pdata[2], "remind memo:"));
    g_assert_null(strstr(srv.requests->pdata[2], "remind todo:"));
    // After step 3 (had &status, still no &todo): todo reminder fires.
    g_assert_nonnull(strstr(srv.requests->pdata[3], "remind todo:"));
    // The next real HTTP request carries the checkpoint once, inside the assistant batch.
    const char *checkpoint = strstr(srv.requests->pdata[3], "&memo\\nUnique checkpoint:");
    g_assert_nonnull(checkpoint);
    g_assert_null(strstr(checkpoint + 1, "&memo\\nUnique checkpoint:"));
    // Only the single earlier status reminder from step 2 should exist (step 3 reset it).
    const char *first_sr = strstr(srv.requests->pdata[3], "remind status:");
    g_assert_nonnull(first_sr);
    g_assert_null(strstr(first_sr + 14, "remind status:"));
    agent_free(a);
    session_close(&s);
    g_atomic_int_set(&srv.stop, 1);
    g_thread_join(th);
    test_sock_close(fd);
    g_ptr_array_unref(srv.replies);
    g_ptr_array_unref(srv.requests);
    g_mutex_clear(&srv.lock);

    // Part 2: pending-only [ ] todo (no [~] item) triggers specific "no active [~] item" nudge.
    fd = socket(AF_INET, SOCK_STREAM, 0);
    g_assert_true(fd != TEST_INVALID_SOCK);
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof opt);
    addr.sin_port = 0;
    g_assert_cmpint(bind(fd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    alen = sizeof addr;
    g_assert_cmpint(getsockname(fd, (struct sockaddr *)&addr, &alen), ==, 0);
    g_assert_cmpint(listen(fd, 8), ==, 0);

    MockSseServer srv2 = {.listen_fd = fd,
                          .port = ntohs(addr.sin_port),
                          .replies = g_ptr_array_new(),
                          .requests = g_ptr_array_new_with_free_func(g_free)};
    g_mutex_init(&srv2.lock);
    MockReply p1 = {200, "&todo\n[ ] Step A\n[ ] Step B\n&read note.txt\n&end"};
    MockReply p2 = {200, "&read note.txt\n&end"};
    MockReply p3 = {200, "&read note.txt\n&end"};
    MockReply p4 = {200, "&read note.txt\n&end"};
    MockReply p5 = {200, "&todo\n[x] Step A\n[x] Step B\n&final\nDone.\n&end"};
    g_ptr_array_add(srv2.replies, &p1);
    g_ptr_array_add(srv2.replies, &p2);
    g_ptr_array_add(srv2.replies, &p3);
    g_ptr_array_add(srv2.replies, &p4);
    g_ptr_array_add(srv2.replies, &p5);
    th = g_thread_new("mock-remind-pending", mock_sse_thread, &srv2);

    g_free(cfg->base_url);
    cfg->base_url = g_strdup_printf("http://127.0.0.1:%d/v1", srv2.port);
    g_assert_true(session_open(&s, tmp, ":memory:"));
    prof = agent_default_profile(cfg);
    a = agent_new(&s, cfg, prof);
    out = agent_run_user(a, "Pending todo task", NULL);
    g_assert_cmpint(out, ==, AGENT_DONE);
    g_assert_cmpuint(srv2.requests->len, ==, 5);
    g_assert_nonnull(strstr(srv2.requests->pdata[4], "no active [~] item"));
    g_assert_nonnull(strstr(srv2.requests->pdata[4], "[ ] Step A"));

    agent_free(a);
    session_close(&s);
    config_free(cfg);
    g_atomic_int_set(&srv2.stop, 1);
    g_thread_join(th);
    test_sock_close(fd);
    g_ptr_array_unref(srv2.replies);
    g_ptr_array_unref(srv2.requests);
    g_mutex_clear(&srv2.lock);

    if (saved_xdg) {
        g_setenv("XDG_CONFIG_HOME", saved_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
}

static void updater_sanitize_exe_path_test(void) {
    g_autofree char *clean =
        updater_sanitize_exe_path("/home/burmalda/.local/lib/colosseum/colo (deleted)");
    g_assert_cmpstr(clean, ==, "/home/burmalda/.local/lib/colosseum/colo");
    g_autofree char *dup =
        updater_sanitize_exe_path("/home/user/.local/lib/colosseum/colo (deleted) (deleted)");
    g_assert_cmpstr(dup, ==, "/home/user/.local/lib/colosseum/colo");
    g_autofree char *normal = updater_sanitize_exe_path("/usr/local/bin/colo");
    g_assert_cmpstr(normal, ==, "/usr/local/bin/colo");
    g_assert_null(updater_sanitize_exe_path(NULL));
    g_assert_null(updater_sanitize_exe_path(""));
}

static void dup_end_and_wal_and_etag_test(void) {
    // 1. Lenient duplicate &end is harmless; trailing command still warns; strict rejects it.
    ProtocolProfile *def = profile_new_default();
    const char *dup_end = "&status ok\n&read a\n&end\n&end\n";
    Batch *b = protocol_parse_with_profile(dup_end, strlen(dup_end), COMPLETE, def);
    g_assert_null(b->issue);
    g_assert_false(b->trailing_after_end);
    g_assert_cmpuint(b->blocks->len, ==, 2);
    batch_free(b);

    const char *trailing = "&status ok\n&read a\n&end\n&read b\n";
    b = protocol_parse_with_profile(trailing, strlen(trailing), COMPLETE, def);
    g_assert_null(b->issue);
    g_assert_true(b->trailing_after_end);
    g_assert_true(b->mid_batch_end);
    g_assert_cmpuint(b->blocks->len, ==, 3);
    batch_free(b);

    const char *trailing_prose = "&status ok\n&read a\n&end\nprose tail\n";
    b = protocol_parse_with_profile(trailing_prose, strlen(trailing_prose), COMPLETE, def);
    g_assert_null(b->issue);
    g_assert_true(b->trailing_after_end);
    g_assert_false(b->mid_batch_end);
    g_assert_cmpuint(b->blocks->len, ==, 2);
    batch_free(b);

    const char *trailing_dup_status = "&status ok\n&read a\n&end\n&status dup\n&end\n";
    b = protocol_parse_with_profile(trailing_dup_status, strlen(trailing_dup_status), COMPLETE,
                                    def);
    g_assert_null(b->issue);
    g_assert_true(b->trailing_after_end);
    g_assert_false(b->mid_batch_end);
    g_assert_cmpuint(b->blocks->len, ==, 2);
    batch_free(b);

    ProtocolProfile *strict = profile_new_local();
    const char *strict_dup = "&say a\n&end\n&end\n";
    b = protocol_parse_with_profile(strict_dup, strlen(strict_dup), COMPLETE, strict);
    g_assert_cmpstr(b->issue, ==, "parse");
    batch_free(b);
    profile_free(strict);

    // 2. File-backed session_open() enables SQLite WAL journal mode.
    g_autofree char *tmp = g_dir_make_tmp("colo-wal-etag-XXXXXX", NULL);
    g_autofree char *db_path = g_build_filename(tmp, "test.sqlite3", NULL);
    Session s;
    g_assert_true(session_open(&s, tmp, db_path));
    sqlite3_stmt *q = NULL;
    g_assert_cmpint(sqlite3_prepare_v2(s.db, "PRAGMA journal_mode;", -1, &q, NULL), ==, SQLITE_OK);
    g_assert_cmpint(sqlite3_step(q), ==, SQLITE_ROW);
    const char *jm = (const char *)sqlite3_column_text(q, 0);
    g_assert_cmpstr(jm, ==, "wal");
    sqlite3_finalize(q);

    // 3. Embedded Web UI serves ETag on 200 and returns 304 Not Modified on If-None-Match.
    ColoConfig *cfg = config_load();
    ColoServerConfig opts = {.host = "127.0.0.1", .port = 0, .api_only = false};
    char err[256] = {0};
    ColoServer *srv = colo_server_new(&s, cfg, def, &opts, err, sizeof err);
    g_assert_nonnull(srv);
    g_assert_true(colo_server_start_async(srv));
    int port = colo_server_port(srv);
    g_assert_cmpint(port, >, 0);

    struct sockaddr_in addr = {.sin_family = AF_INET,
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                               .sin_port = htons((uint16_t)port)};
    test_sock_t fd = socket(AF_INET, SOCK_STREAM, 0);
    g_assert_true(fd != TEST_INVALID_SOCK);
    g_assert_cmpint(connect(fd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    const char *req1 = "GET /app.js HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    test_sock_write_all(fd, req1, strlen(req1));
    GString *r1 = g_string_new(NULL);
    char buf[4096];
    for (;;) {
        ssize_t n = test_sock_read_some(fd, buf, sizeof buf);
        if (n <= 0) break;
        g_string_append_len(r1, buf, n);
    }
    test_sock_close(fd);
    g_assert_nonnull(strstr(r1->str, "HTTP/1.1 200 OK"));
    const char *eh = strstr(r1->str, "\r\nETag: ");
    g_assert_nonnull(eh);
    eh += strlen("\r\nETag: ");
    const char *ee = strstr(eh, "\r\n");
    g_assert_nonnull(ee);
    g_autofree char *etag = g_strndup(eh, (size_t)(ee - eh));
    g_string_free(r1, true);

    fd = socket(AF_INET, SOCK_STREAM, 0);
    g_assert_true(fd != TEST_INVALID_SOCK);
    g_assert_cmpint(connect(fd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    g_autofree char *req2 = g_strdup_printf(
        "GET /app.js HTTP/1.1\r\nHost: 127.0.0.1\r\nIf-None-Match: %s\r\nConnection: close\r\n\r\n",
        etag);
    test_sock_write_all(fd, req2, strlen(req2));
    GString *r2 = g_string_new(NULL);
    for (;;) {
        ssize_t n = test_sock_read_some(fd, buf, sizeof buf);
        if (n <= 0) break;
        g_string_append_len(r2, buf, n);
    }
    test_sock_close(fd);
    g_assert_nonnull(strstr(r2->str, "HTTP/1.1 304 Not Modified"));
    const char *sep = strstr(r2->str, "\r\n\r\n");
    g_assert_nonnull(sep);
    g_assert_cmpuint(strlen(sep + 4), ==, 0);
    g_string_free(r2, true);

    colo_server_stop(srv);
    colo_server_free(srv);
    config_free(cfg);
    session_close(&s);
    profile_free(def);
}

static void session1_fixes_test(void) {
    // 1. Model-aware max_tokens ceiling: upgrades default 32768 / 0 for high-output models while
    //    preserving explicit low budgets (title/aux/server) and explicit high user overrides.
    ColoConfig *cfg = g_new0(ColoConfig, 1);
    g_free(cfg->model);
    cfg->model = g_strdup("deepseek-v4.1-flash");
    g_free(cfg->effort);
    cfg->effort = g_strdup("high");

    models_db_set_override("deepseek-v4.1-flash", 1048576u, 131072u, MODEL_FLAG_REASONING,
                           MODEL_FLAG_REASONING);
    cfg->max_tokens = 32768;
    g_assert_cmpint(llm_effective_max_tokens(cfg, "https://example.invalid/v1/chat/completions"),
                    ==, 131072);
    cfg->max_tokens_manual = true;
    cfg->max_tokens = 32768;
    g_assert_cmpint(llm_effective_max_tokens(cfg, "https://example.invalid/v1/chat/completions"),
                    ==, 32768);
    cfg->max_tokens_manual = false;
    cfg->max_tokens = 0;
    g_assert_cmpint(llm_effective_max_tokens(cfg, "https://example.invalid/v1/chat/completions"),
                    ==, 131072);
    cfg->max_tokens = 4096;
    g_assert_cmpint(llm_effective_max_tokens(cfg, "https://example.invalid/v1/chat/completions"),
                    ==, 4096);
    cfg->max_tokens = 96000;
    g_assert_cmpint(llm_effective_max_tokens(cfg, "https://example.invalid/v1/chat/completions"),
                    ==, 96000);
    config_free(cfg);
    models_db_clear_overrides();

    // 2. browser_urls_same_document distinguishes fragment-only navigation from full navigation.
    g_assert_true(browser_urls_same_document("file:///a.html", "file:///a.html#s1"));
    g_assert_true(browser_urls_same_document("https://example.com/p#a", "https://example.com/p#b"));
    g_assert_false(browser_urls_same_document("file:///a.html", "file:///b.html"));
    g_assert_false(browser_urls_same_document(NULL, "file:///a.html"));
    g_assert_false(browser_urls_same_document("file:///a.html", ""));

    // 3. &write accepts unquoted spaces in PARSE_LENIENT but still requires quotes in PARSE_STRICT;
    //    &read still requires quotes in PARSE_LENIENT.
    const char *wraw = "&write C:/Users/User/Desktop/NEON DEPTH/index.html\n<!doctype html>\n&end\n";
    ProtocolProfile *lenient = profile_new_default();
    lenient->parse_mode = PARSE_LENIENT;
    Batch *wb_len = protocol_parse_with_profile(wraw, strlen(wraw), COMPLETE, lenient);
    g_assert_null(wb_len->issue);
    g_assert_cmpuint(wb_len->blocks->len, ==, 1);
    Block *wblk = wb_len->blocks->pdata[0];
    g_assert_cmpstr(wblk->name, ==, "write");
    g_assert_cmpstr(wblk->argument, ==, "C:/Users/User/Desktop/NEON DEPTH/index.html");
    batch_free(wb_len);

    const char *rraw = "&read C:/a b.txt\n&end\n";
    Batch *rb_len = protocol_parse_with_profile(rraw, strlen(rraw), COMPLETE, lenient);
    g_assert_nonnull(rb_len->issue);
    g_assert_nonnull(strstr(rb_len->detail, "double quotes"));
    batch_free(rb_len);
    profile_free(lenient);

    ProtocolProfile *strict = profile_new_default();
    strict->parse_mode = PARSE_STRICT;
    Batch *wb_str = protocol_parse_with_profile(wraw, strlen(wraw), COMPLETE, strict);
    g_assert_nonnull(wb_str->issue);
    g_assert_nonnull(strstr(wb_str->detail, "double quotes"));
    batch_free(wb_str);
    profile_free(strict);
}

static void critic_and_agents_md_test(void) {
    // 1. System prompt includes AGENTS.md maintenance and two-stage critic workflow.
    ProtocolProfile *prof = profile_new_default();
    g_autofree char *sys = prompt_build(prof);
    g_assert_nonnull(strstr(sys, "Project memory (`AGENTS.md`)"));
    g_assert_nonnull(strstr(sys, "without waiting to be asked"));
    g_assert_nonnull(strstr(sys, "Two-stage verification & Critique (`role=review`)"));
    g_assert_nonnull(strstr(sys, "Self-check first"));
    g_assert_nonnull(strstr(sys, "Independent critic after self-check"));
    g_assert_nonnull(strstr(sys, "mechanical bulk edits across many files"));
    g_assert_nonnull(strstr(sys, "Keep `&edit`/`&write` for normal targeted code edits"));
    profile_free(prof);

    // 2. Fresh review subagent spawns cleanly with AGENTS.md in workspace (36 KB fits without
    //    truncation; >40 KB truncates cleanly), and design-review skill covers interactive browser
    //    games + desktop & mobile viewports.
    g_autofree char *dir = g_dir_make_tmp("colo-agents-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *old_xdg = g_strdup(g_getenv("XDG_CONFIG_HOME"));
    g_setenv("XDG_CONFIG_HOME", dir, TRUE);
    GString *agents_doc = g_string_new("# Test Repo Rules\n");
    g_string_append(agents_doc, "Rule: всегда проверяй сборку.\n");
    while (agents_doc->len < 36000) {
        g_string_append(agents_doc, "Строка правил проекта для проверки UTF-8.\n");
    }
    g_autofree char *agents_path = g_build_filename(dir, "AGENTS.md", NULL);
    g_assert_true(g_file_set_contents(agents_path, agents_doc->str, (gssize)agents_doc->len, NULL));
    g_string_free(agents_doc, true);

    Session sess;
    g_assert_true(session_open(&sess, dir, ":memory:"));
    ColoConfig *cfg = config_load();
    ProtocolProfile *ap = profile_new_default();
    Agent *agent = agent_new(&sess, cfg, ap);

    // 36 KB AGENTS.md fits under the 40 KB cap without truncation.
    g_autofree char *ctx_36k = agent_build_ctx_section(agent);
    g_assert_nonnull(ctx_36k);
    g_assert_nonnull(strstr(ctx_36k, "§ctx (AGENTS.md)"));
    g_assert_null(strstr(ctx_36k, "[… truncated"));

    // >40 KB AGENTS.md truncates cleanly with the notice.
    GString *agents_big = g_string_new("# Test Repo Rules\n");
    while (agents_big->len < 42000) {
        g_string_append(agents_big, "Строка правил проекта для проверки UTF-8.\n");
    }
    g_assert_true(g_file_set_contents(agents_path, agents_big->str, (gssize)agents_big->len, NULL));
    g_string_free(agents_big, true);
    g_autofree char *ctx_42k = agent_build_ctx_section(agent);
    g_assert_nonnull(ctx_42k);
    g_assert_nonnull(strstr(ctx_42k, "[… truncated; use &read AGENTS.md for full contents]"));

    const char *kind = NULL;
    Block sb = {.name = "sub",
                .argument = "critic role=review",
                .body = g_string_new("Review the UI after self-check.")};
    g_autofree char *sres = agent_exec_runtime_command(agent, &sb, NULL, &kind);
    g_string_free(sb.body, true);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(sres, "role=review"));

    // design-review skill mentions interactive game/app checks and mobile+desktop viewports.
    ToolContext *tc = tool_context_new(sess.root, dir);
    Block sk_blk = {.name = "skill", .argument = g_strdup("design-review"), .body = g_string_new("")};
    g_autofree char *sk_out = tool_execute(tc, &sk_blk, &kind);
    g_free(sk_blk.argument);
    g_string_free(sk_blk.body, true);
    tool_context_free(tc);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(sk_out, "browser games"));
    g_assert_nonnull(strstr(sk_out, "1280x800"));
    g_assert_nonnull(strstr(sk_out, "390x844"));

    // Verify llm_infer_context_window cached regex works across repeated lookups.
    g_assert_cmpint(llm_infer_context_window("foo-256k"), ==, 262144);
    g_assert_cmpint(llm_infer_context_window("bar-128k"), ==, 131072);

    agent_free(agent);
    config_free(cfg);
    session_close(&sess);
    if (old_xdg) {
        g_setenv("XDG_CONFIG_HOME", old_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
    unlink(agents_path);
    rmdir(dir);
}

static void prompt_pack_isolation_and_agent_test(void) {
    // 0. Default prompt explains # Skills clearly, drops internal jargon, and keeps examples generic.
    {
        ProtocolProfile *p = profile_new_default();
        g_autofree char *sys = prompt_build(p);
        g_assert_null(strstr(sys, "depth=1"));
        g_assert_null(strstr(sys, "once/epoch"));
        g_assert_nonnull(strstr(sys, "# Skills\n"));
        g_assert_nonnull(strstr(sys, "on-demand guides listed under"));
        const char *examples = strstr(sys, "# Examples");
        g_assert_nonnull(examples);
        g_assert_null(strstr(examples, "&skill browser"));
        profile_free(p);
    }

    // 0b. Subagent-like profile (&sub off, &report on) omits # Subagents delegation instructions.
    {
        ProtocolProfile *p = profile_new_default();
        profile_set_command_enabled(p, "sub", false);
        profile_set_command_enabled(p, "report", true);
        g_autofree char *sys = prompt_build(p);
        g_assert_null(strstr(sys, "# Subagents"));
        profile_free(p);
    }

    // 1. Disabling vision removes &look everywhere while keeping &browser.
    {
        ProtocolProfile *p = profile_new_default();
        profile_set_pack_enabled(p, "vision", false);
        g_autofree char *sys = prompt_build(p);
        g_assert_null(strstr(sys, "&look"));
        g_assert_nonnull(strstr(sys, "&browser"));
        profile_free(p);
    }

    // 2. Disabling browser removes &browser and &skill browser even when subagents are enabled.
    {
        ProtocolProfile *p = profile_new_default();
        profile_set_pack_enabled(p, "browser", false);
        g_autofree char *sys = prompt_build(p);
        g_assert_null(strstr(sys, "&browser"));
        g_assert_null(strstr(sys, "&skill browser"));
        profile_free(p);
    }

    // 3. Disabling skills removes all &skill references even when exec (&lua) and browser are on.
    {
        ProtocolProfile *p = profile_new_default();
        profile_set_pack_enabled(p, "skills", false);
        g_autofree char *sys = prompt_build(p);
        g_assert_null(strstr(sys, "&skill"));
        profile_free(p);
    }

    // 4. Disabling exec removes &bash and &lua while keeping fs tools.
    {
        ProtocolProfile *p = profile_new_default();
        profile_set_pack_enabled(p, "exec", false);
        g_autofree char *sys = prompt_build(p);
        g_assert_null(strstr(sys, "&bash"));
        g_assert_null(strstr(sys, "&lua"));
        g_assert_nonnull(strstr(sys, "&read"));
        profile_free(p);
    }

    // 5. Browser-only (skills, subagents, vision all off) still emits the browser guidance section.
    {
        ProtocolProfile *p = profile_new_default();
        profile_set_pack_enabled(p, "skills", false);
        profile_set_pack_enabled(p, "subagents", false);
        profile_set_pack_enabled(p, "vision", false);
        g_autofree char *sys = prompt_build(p);
        g_assert_nonnull(strstr(sys, "# Browser\n"));
        g_assert_nonnull(strstr(sys, "Headless Chromium CDP"));
        g_assert_null(strstr(sys, "&look"));
        g_assert_null(strstr(sys, "&skill"));
        profile_free(p);
    }

    // 6. Custom Support Agent replacing &say with &reply_ticket.
    const char *support_lua =
        "return {\n"
        "  name = 'support-agent', agent = true,\n"
        "  agent_name = 'SupportDesk', role = 'a customer support agent',\n"
        "  packs = { 'core' }, disable = { 'say' },\n"
        "  commands = {\n"
        "    reply_ticket = { handler = 'event', signature = '&reply_ticket <id>',\n"
        "                     description = 'Send a reply to a support ticket',\n"
        "                     header = true, body = true, reply = 'sent' }\n"
        "  }\n"
        "}\n";
    ProtocolProfile *p = profile_new_default();
    char err[256] = {0};
    g_autofree char *installed = NULL;
    g_assert_true(profile_install_pack_content(p, "support-agent.lua", support_lua, NULL,
                                               &installed, err, sizeof err));
    g_assert_cmpstr(installed, ==, "support-agent");
    g_assert_true(profile_set_agent(p, "support-agent"));
    g_assert_cmpstr(p->active_agent, ==, "support-agent");
    g_assert_false(p->enable_say);
    g_assert_false(p->require_final_say);
    g_assert_false(profile_has_command(p, "say"));
    g_assert_false(profile_has_command(p, "final"));
    g_assert_true(profile_has_command(p, "reply_ticket"));

    g_autofree char *sys = prompt_build(p);
    g_assert_nonnull(strstr(sys, "# Turn completion"));
    g_assert_nonnull(strstr(sys, "&reply_ticket"));
    const char *forbidden[] = {"&say", "&final", "&bash", "&read", "&write", "&edit",
                               "&browser", "&look", "&sub", "&lua"};
    for (size_t i = 0; i < G_N_ELEMENTS(forbidden); i++) {
        if (strstr(sys, forbidden[i]) != NULL) {
            g_test_message("Unexpected mention of %s in support-agent prompt:\n%s",
                           forbidden[i], sys);
            g_assert_null(strstr(sys, forbidden[i]));
        }
    }

    // Switching chat -> support-agent must reset baseline cleanly (no stale plain_chat/packs=0).
    g_assert_true(profile_set_agent(p, "chat"));
    g_assert_true(p->plain_chat);
    g_assert_true(profile_set_agent(p, "support-agent"));
    g_assert_false(p->plain_chat);
    g_assert_true(profile_has_command(p, "reply_ticket"));
    g_assert_true(profile_has_command(p, "end"));
    g_assert_false(profile_has_command(p, "say"));
    g_assert_false(profile_has_command(p, "final"));
    profile_free(p);
}

static void workspace_git_exclude_test(void) {
    // 1. Standard .git/ directory: adds all 3 scratch dirs, creates no .gitignore, idempotent.
    g_autofree char *repo = g_dir_make_tmp("colo-git-excl-XXXXXX", NULL);
    g_assert_nonnull(repo);
    g_autofree char *git_dir = g_build_filename(repo, ".git", NULL);
    g_assert_cmpint(g_mkdir_with_parents(git_dir, 0755), ==, 0);
    g_autofree char *info_dir = g_build_filename(git_dir, "info", NULL);
    g_assert_cmpint(g_mkdir_with_parents(info_dir, 0755), ==, 0);
    g_autofree char *exclude_path = g_build_filename(info_dir, "exclude", NULL);
    g_assert_true(g_file_set_contents(exclude_path, "*.log", -1, NULL));

    workspace_ensure_git_exclude(repo);
    g_autofree char *c1 = NULL;
    g_assert_true(g_file_get_contents(exclude_path, &c1, NULL, NULL));
    g_assert_nonnull(strstr(c1, "*.log\n# Colosseum local scratch (auto-added)\n"));
    g_assert_nonnull(strstr(c1, ".colosseum/tmp/\n"));
    g_assert_nonnull(strstr(c1, ".colosseum/sketchpad/\n"));
    g_assert_nonnull(strstr(c1, ".colosseum/reports/\n"));
    g_autofree char *gitignore_path = g_build_filename(repo, ".gitignore", NULL);
    g_assert_false(g_file_test(gitignore_path, G_FILE_TEST_EXISTS));

    // Idempotent second call.
    workspace_ensure_git_exclude(repo);
    g_autofree char *c2 = NULL;
    g_assert_true(g_file_get_contents(exclude_path, &c2, NULL, NULL));
    g_assert_cmpstr(c1, ==, c2);

    // 2. .git file with relative gitdir: pointer (worktree / submodule).
    g_autofree char *wt = g_dir_make_tmp("colo-git-wt-XXXXXX", NULL);
    g_assert_nonnull(wt);
    g_autofree char *real_git = g_build_filename(wt, "real-git-dir", NULL);
    g_assert_cmpint(g_mkdir_with_parents(real_git, 0755), ==, 0);
    g_autofree char *wt_dot_git = g_build_filename(wt, ".git", NULL);
    g_assert_true(g_file_set_contents(wt_dot_git, "gitdir: real-git-dir\n", -1, NULL));
    workspace_ensure_git_exclude(wt);
    g_autofree char *wt_excl = g_build_filename(real_git, "info", "exclude", NULL);
    g_autofree char *wt_c = NULL;
    g_assert_true(g_file_get_contents(wt_excl, &wt_c, NULL, NULL));
    g_assert_nonnull(strstr(wt_c, ".colosseum/tmp/\n"));
    g_assert_nonnull(strstr(wt_c, ".colosseum/sketchpad/\n"));
    g_assert_nonnull(strstr(wt_c, ".colosseum/reports/\n"));

    // 3. Pre-existing .colosseum/ entry is left completely untouched.
    g_autofree char *already = g_dir_make_tmp("colo-git-all-XXXXXX", NULL);
    g_assert_nonnull(already);
    g_autofree char *a_info = g_build_filename(already, ".git", "info", NULL);
    g_assert_cmpint(g_mkdir_with_parents(a_info, 0755), ==, 0);
    g_autofree char *a_excl = g_build_filename(a_info, "exclude", NULL);
    const char *orig = "# custom\n.colosseum/\n";
    g_assert_true(g_file_set_contents(a_excl, orig, -1, NULL));
    workspace_ensure_git_exclude(already);
    g_autofree char *a_c = NULL;
    g_assert_true(g_file_get_contents(a_excl, &a_c, NULL, NULL));
    g_assert_cmpstr(a_c, ==, orig);

    // 4. Non-git directory is a no-op.
    g_autofree char *nongit = g_dir_make_tmp("colo-nongit-XXXXXX", NULL);
    g_assert_nonnull(nongit);
    workspace_ensure_git_exclude(nongit);
    g_autofree char *ng_git = g_build_filename(nongit, ".git", NULL);
    g_assert_false(g_file_test(ng_git, G_FILE_TEST_EXISTS));
}

static void resume_mid_batch_and_hist_subagents_test(void) {
    Session s;
    g_assert_true(session_open(&s, ".", ":memory:"));
    ProtocolProfile *prof = profile_new_default();

    // 1. session_first_user_prompt returns earliest user prompt across multiple turns.
    g_assert_true(session_note(&s, "Build the landing page"));
    g_assert_true(session_note(&s, "Follow up question"));
    g_autofree char *first_p = session_first_user_prompt(&s);
    g_assert_cmpstr(first_p, ==, "Build the landing page");

    // 2. agent_snapshot_subagents_full marks DB-only historical subagents FREED (if reported)
    //    or ABORTED (if never reported) — never live SUB_STATE_IDLE!
    bool accepted = false;
    const char *raw_spawn = "&status Spawning\n&sub critic role=review\nCheck layout\n&end\n";
    Batch *bs = protocol_parse_with_profile(raw_spawn, strlen(raw_spawn), COMPLETE, prof);
    g_autoptr(GPtrArray) te_spawn = g_ptr_array_new_with_free_func(tool_event_free);
    ToolEvent *te1 = g_new0(ToolEvent, 1);
    te1->kind = g_strdup("out");
    te1->body = g_strdup("sub critic spawned (role=review, round=1)");
    g_ptr_array_add(te_spawn, te1);
    g_assert_true(session_commit_agent_turn(&s, raw_spawn, bs, COMPLETE, NULL, te_spawn, 1000,
                                            &accepted));
    batch_free(bs);

    g_autoptr(GPtrArray) snaps_unreported = agent_snapshot_subagents_full(NULL, &s);
    g_assert_cmpuint(snaps_unreported->len, ==, 1);
    g_assert_cmpint(((SubAgentSnapshot *)snaps_unreported->pdata[0])->state, ==, SUB_STATE_ABORTED);

    const char *raw_wait = "&status Waiting\n&wait from=critic t=60\n&end\n";
    Batch *bw = protocol_parse_with_profile(raw_wait, strlen(raw_wait), COMPLETE, prof);
    g_autoptr(GPtrArray) te_wait = g_ptr_array_new_with_free_func(tool_event_free);
    ToolEvent *te2 = g_new0(ToolEvent, 1);
    te2->kind = g_strdup("out");
    te2->body = g_strdup("§from critic status=done round=1 verdict=pass turns=4 tokens=1200\n"
                         "Looks good overall.");
    g_ptr_array_add(te_wait, te2);
    g_assert_true(session_commit_agent_turn(&s, raw_wait, bw, COMPLETE, NULL, te_wait, 2000,
                                            &accepted));
    batch_free(bw);

    g_autoptr(GPtrArray) snaps_reported = agent_snapshot_subagents_full(NULL, &s);
    g_assert_cmpuint(snaps_reported->len, ==, 1);
    const SubAgentSnapshot *cs = snaps_reported->pdata[0];
    g_assert_cmpint(cs->state, ==, SUB_STATE_FREED);
    g_assert_cmpstr(cs->verdict, ==, "pass");

    // 3. agent_exec_runtime_command(&substatus) surfaces historical ended subagents cleanly.
    ColoConfig *cfg = config_load();
    Agent *a = agent_new(&s, cfg, prof);
    Block ss = {.name = "substatus", .argument = "critic", .body = g_string_new("")};
    const char *kind = NULL;
    g_autofree char *ss_out = agent_exec_runtime_command(a, &ss, NULL, &kind);
    g_string_free(ss.body, true);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(ss_out, "critic"));
    g_assert_nonnull(strstr(ss_out, "historical"));

    // 4. agent_rebuild_from_session preserves todo/§from report and alternates roles strictly.
    const char *raw_mid = "&memo Ship site\n&todo\n[~] Polish CSS\n&say Working on it\n&read a\n&end\n";
    Batch *bm = protocol_parse_with_profile(raw_mid, strlen(raw_mid), COMPLETE, prof);
    g_autoptr(GPtrArray) te_mid = g_ptr_array_new_with_free_func(tool_event_free);
    ToolEvent *te3 = g_new0(ToolEvent, 1);
    te3->kind = g_strdup("out");
    te3->body = g_strdup("read a lines=1-2/2\n1\thello");
    g_ptr_array_add(te_mid, te3);
    g_assert_true(session_commit_agent_turn(&s, raw_mid, bm, COMPLETE, NULL, te_mid, 1000,
                                            &accepted));
    batch_free(bm);

    agent_rebuild_from_session(a);
    g_assert_cmpuint(a->user_requests->len, >=, 1);
    g_assert_cmpstr((const char *)a->user_requests->pdata[0], ==, "Build the landing page");
    // Roles must strictly alternate (no consecutive user messages).
    for (guint i = 1; i < a->history->len; i++) {
        const LlmMessage *prev = a->history->pdata[i - 1];
        const LlmMessage *cur = a->history->pdata[i];
        g_assert_false(g_str_equal(prev->role, "user") && g_str_equal(cur->role, "user"));
    }
    bool saw_say_not_final = false;
    bool saw_from_report = false;
    for (guint i = 0; i < a->history->len; i++) {
        const LlmMessage *m = a->history->pdata[i];
        if (m->content && strstr(m->content, "&say\nWorking on it\n&end")) {
            saw_say_not_final = true;
        }
        if (m->content && strstr(m->content, "Looks good overall.")) {
            saw_from_report = true;
        }
    }
    g_assert_true(saw_say_not_final);
    g_assert_true(saw_from_report);

    agent_free(a);
    config_free(cfg);
    session_close(&s);
}

static void memo_resume_test(void) {
    Session s;
    g_assert_true(session_open(&s, ".", ":memory:"));
    g_assert_true(session_note(&s, "Continue the migration"));
    ColoConfig *cfg = config_load();
    ProtocolProfile *prof = profile_new_default();
    Agent *a = agent_new(&s, cfg, prof);
    for (int i = 0; i < 7; i++) {
        g_autofree char *raw = g_strdup_printf("&memo\nCheckpoint %d.\n&status Working\n&end", i);
        Batch *b = protocol_parse_with_profile(raw, strlen(raw), COMPLETE, prof);
        g_assert_null(b->issue);
        g_assert_true(session_commit_agent_turn(&s, raw, b, COMPLETE, "provider-only marker",
                                                NULL, 1000, NULL));
        batch_free(b);
    }
    for (int compacted = 0; compacted < 2; compacted++) {
        if (compacted) {
            g_assert_true(session_compact_note(&s, "Saved summary."));
        }
        agent_rebuild_from_session(a);
        g_assert_true(a->epoch_started);
        g_assert_cmpuint(a->recent_memos->len, ==, 7);
        const LlmMessage *last = a->history->pdata[a->history->len - 1];
        g_assert_cmpstr(last->role, ==, "user");
        g_assert_nonnull(strstr(last->content, "Continue the migration"));
        if (compacted) {
            g_assert_nonnull(strstr(last->content, "Saved summary."));
        }
        g_assert_null(strstr(last->content, "Checkpoint 1."));
        g_assert_nonnull(strstr(last->content, "Checkpoint 2.\n- Checkpoint 3."));
        g_assert_nonnull(strstr(last->content, "Checkpoint 6."));
        for (guint i = 0; i < a->history->len; ++i) {
            const LlmMessage *msg = a->history->pdata[i];
            g_assert_null(strstr(msg->content, "provider-only marker"));
        }
    }
    profile_set_memo(prof, MEMO_OFF);
    agent_rebuild_from_session(a);
    g_assert_cmpuint(a->recent_memos->len, ==, 0);
    for (guint i = 0; i < a->history->len; ++i) {
        const LlmMessage *msg = a->history->pdata[i];
        g_assert_null(strstr(msg->content, "Checkpoint 6."));
    }
    agent_free(a);
    config_free(cfg);
    session_close(&s);
}

static void subagent_transcript_and_viewer_test(void) {
    // 1. Persisted subagent_runs & subagent_events roundtrip + cascade delete on session_delete.
    Session s;
    g_assert_true(session_open(&s, ".", ":memory:"));
    int first_sid = s.id;
    g_assert_true(session_note(&s, "Parent task"));
    int run_id = session_subagent_run_create(&s, "critic", 1, "review", "test-model",
                                             "src/foo.c", "Review foo.c", 1000);
    g_assert_cmpint(run_id, >, 0);
    g_assert_true(session_subagent_event_add(&s, run_id, 0, "user", "Review foo.c", 0));
    g_assert_true(session_subagent_event_add(&s, run_id, 1, "reasoning", "Checking code...", 0));
    g_assert_true(session_subagent_event_add(&s, run_id, 1, "command", "&read src/foo.c", 0));
    g_assert_true(session_subagent_event_add(&s, run_id, 1, "out", "read src/foo.c: 10 lines",
                                             25000));
    g_assert_true(session_subagent_event_add(&s, run_id, 1, "say", "All clean!", 0));
    g_assert_true(session_subagent_run_update(&s, run_id, "freed", 1, 420, "pass", "done", "",
                                              50000));

    int found_run = 0;
    g_autoptr(GPtrArray) evs = session_subagent_events(&s, "critic", 1, &found_run);
    g_assert_cmpint(found_run, ==, run_id);
    g_assert_cmpuint(evs->len, ==, 5);

    // 2. agent_snapshot_subagent_chat returns full transcript with accurate run metadata.
    SubAgentChatView *cv = agent_snapshot_subagent_chat(NULL, &s, "critic", 1);
    g_assert_nonnull(cv);
    g_assert_true(cv->from_transcript);
    g_assert_cmpstr(cv->meta->name, ==, "critic");
    g_assert_cmpstr(cv->meta->model, ==, "test-model");
    g_assert_cmpint(cv->meta->turns, ==, 1);
    g_assert_cmpint(cv->meta->total_tokens, ==, 420);
    g_assert_cmpint(cv->meta->state, ==, SUB_STATE_FREED);
    g_assert_cmpuint(cv->events->len, ==, 5);
    subagent_chat_view_free(cv);

    // 3. Legacy fallback synthesizes events when no subagent_events exist.
    ProtocolProfile *prof = profile_new_default();
    bool accepted = false;
    const char *raw_old = "&status Wait\n&wait from=oldbot t=10\n&end\n";
    Batch *bo = protocol_parse_with_profile(raw_old, strlen(raw_old), COMPLETE, prof);
    g_autoptr(GPtrArray) te_old = g_ptr_array_new_with_free_func(tool_event_free);
    ToolEvent *teo = g_new0(ToolEvent, 1);
    teo->kind = g_strdup("out");
    teo->body = g_strdup("§from oldbot status=done turns=2 tokens=300\nLegacy summary.");
    g_ptr_array_add(te_old, teo);
    g_assert_true(
        session_commit_agent_turn(&s, raw_old, bo, COMPLETE, NULL, te_old, 1000, &accepted));
    batch_free(bo);
    SubAgentChatView *lcv = agent_snapshot_subagent_chat(NULL, &s, "oldbot", 0);
    g_assert_nonnull(lcv);
    g_assert_false(lcv->from_transcript);
    g_assert_cmpuint(lcv->events->len, >=, 1);
    subagent_chat_view_free(lcv);

    // 4. GET /api/subagents/critic/chat serves read_only=true and full events.
    ColoConfig *cfg = config_load();
    ColoServerConfig opts = {.host = "127.0.0.1", .port = 0, .api_only = true};
    char err[256] = {0};
    ColoServer *srv = colo_server_new(&s, cfg, prof, &opts, err, sizeof err);
    g_assert_nonnull(srv);
    g_assert_true(colo_server_start_async(srv));
    int port = colo_server_port(srv);
    struct sockaddr_in addr = {.sin_family = AF_INET,
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                               .sin_port = htons((uint16_t)port)};
    test_sock_t fd = socket(AF_INET, SOCK_STREAM, 0);
    g_assert_true(fd != TEST_INVALID_SOCK);
    g_assert_cmpint(connect(fd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    const char *req =
        "GET /api/subagents/critic/chat?round=1 HTTP/1.1\r\nHost: 127.0.0.1\r\n"
        "Connection: close\r\n\r\n";
    test_sock_write_all(fd, req, strlen(req));
    GString *resp = g_string_new(NULL);
    char buf[4096];
    for (;;) {
        ssize_t n = test_sock_read_some(fd, buf, sizeof buf);
        if (n <= 0) break;
        g_string_append_len(resp, buf, n);
    }
    test_sock_close(fd);
    g_assert_nonnull(strstr(resp->str, "HTTP/1.1 200 OK"));
    g_assert_nonnull(strstr(resp->str, "\"read_only\":true"));
    g_assert_nonnull(strstr(resp->str, "\"from_transcript\":true"));
    g_assert_nonnull(strstr(resp->str, "All clean!"));
    g_string_free(resp, true);
    colo_server_stop(srv);
    colo_server_free(srv);
    config_free(cfg);

    // 5. Cascade delete cleans subagent_runs and subagent_events when session is deleted.
    g_assert_true(session_new(&s));
    g_assert_true(session_delete(&s, first_sid));
    g_assert_cmpint(scalar(&s, "SELECT count(*) FROM subagent_runs"), ==, 0);
    g_assert_cmpint(scalar(&s, "SELECT count(*) FROM subagent_events"), ==, 0);
    session_close(&s);
}

static void leak_and_safety_regressions_test(void) {
    // 1. Custom INI theme without a [theme] group header (start group allocation must be freed).
    g_autofree char *tmp = g_dir_make_tmp("colo-leak-reg-XXXXXX", NULL);
    g_autofree char *th_dir = g_build_filename(tmp, ".colosseum", "themes", NULL);
    g_assert_cmpint(g_mkdir_with_parents(th_dir, 0700), ==, 0);
    g_autofree char *ini_path = g_build_filename(th_dir, "custom-grp.ini", NULL);
    const char *ini_body =
        "[palette]\n"
        "name=Custom Group Theme\n"
        "ink=#111214\n"
        "text=#EEEEEE\n"
        "accent=#55AAFF\n";
    g_assert_true(g_file_set_contents(ini_path, ini_body, -1, NULL));
    int loaded = theme_reload(tmp);
    g_assert_cmpint(loaded, >=, 1);
    g_assert_cmpint(theme_find("Custom Group Theme"), >=, 0);
    unlink(ini_path);

    // 2. Malformed & prematurely-closed HTTP requests against ColoServer must clean up HttpReq cleanly.
    Session s;
    g_assert_true(session_open(&s, tmp, ":memory:"));
    ColoConfig *cfg = config_load();
    ProtocolProfile *prof = profile_new_default();
    ColoServerConfig opts = {.host = "127.0.0.1", .port = 0, .api_only = true};
    char err[256] = {0};
    ColoServer *srv = colo_server_new(&s, cfg, prof, &opts, err, sizeof err);
    g_assert_nonnull(srv);
    g_assert_true(colo_server_start_async(srv));
    int port = colo_server_port(srv);
    struct sockaddr_in addr = {.sin_family = AF_INET,
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                               .sin_port = htons((uint16_t)port)};
    const char *bad_reqs[] = {
        "MALFORMED_REQUEST_LINE\r\n\r\n",
        "POST /api/sessions/1/message HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 1000\r\n\r\npartial",
        "GET /api/health HTTP/1.1\r\nHost: 127.0.0.1\r\n",
    };
    for (size_t i = 0; i < G_N_ELEMENTS(bad_reqs); i++) {
        test_sock_t fd = socket(AF_INET, SOCK_STREAM, 0);
        g_assert_true(fd != TEST_INVALID_SOCK);
        g_assert_cmpint(connect(fd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
        test_sock_write_all(fd, bad_reqs[i], strlen(bad_reqs[i]));
        test_sock_close(fd);
    }
    // Server must remain responsive after aborted/malformed requests.
    test_sock_t fd = socket(AF_INET, SOCK_STREAM, 0);
    g_assert_true(fd != TEST_INVALID_SOCK);
    g_assert_cmpint(connect(fd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    const char *ok_req = "GET /api/health HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    test_sock_write_all(fd, ok_req, strlen(ok_req));
    GString *resp = g_string_new(NULL);
    char buf[1024];
    for (;;) {
        ssize_t n = test_sock_read_some(fd, buf, sizeof buf);
        if (n <= 0) break;
        g_string_append_len(resp, buf, n);
    }
    test_sock_close(fd);
    g_assert_nonnull(strstr(resp->str, "HTTP/1.1 200 OK"));
    g_string_free(resp, true);
    colo_server_stop(srv);
    colo_server_free(srv);
    config_free(cfg);
    session_close(&s);
}

typedef struct {
    int search_calls;
    int reply_calls;
    bool fail_first_reply;
} SupportBotState;

static char *support_bot_external_tool(const CommandSpec *spec, const char *argument,
                                       const char *body, const char **kind, void *userdata) {
    (void)body;
    SupportBotState *st = userdata;
    if (g_str_equal(spec->name, "search_docs")) {
        st->search_calls++;
        *kind = "out";
        return g_strdup_printf("docs match for '%s': refunds take 3 days", argument ? argument : "");
    }
    if (g_str_equal(spec->name, "reply_user")) {
        st->reply_calls++;
        if (st->fail_first_reply && st->reply_calls == 1) {
            *kind = "err";
            return g_strdup("gateway timeout: retry");
        }
        *kind = "out";
        return g_strdup("reply_user sent");
    }
    if (g_str_equal(spec->name, "ping")) {
        *kind = "out";
        return g_strdup("pong");
    }
    *kind = "err";
    return g_strdup("unknown tool");
}

static void declarative_turn_control_test(void) {
    g_autofree char *tmp = g_dir_make_tmp("colo-turnctl-XXXXXX", NULL);
    const char *old_xdg = g_getenv("XDG_CONFIG_HOME");
    g_autofree char *saved_xdg = old_xdg ? g_strdup(old_xdg) : NULL;
    g_setenv("XDG_CONFIG_HOME", tmp, TRUE);

    // 1. Support-bot flow: ends_turn_on_ok finishes immediately without a 3rd LLM call.
    MockLlm m1;
    mock_llm_start(&m1, "&search_docs billing\\n&end\\n");
    m1.second_content = "&reply_user\\nYour refund is processed.\\n&end\\n";
    ColoConfig *cfg = mock_llm_config(&m1);
    Session s;
    g_assert_true(session_open(&s, tmp, ":memory:"));
    ProtocolProfile *prof = profile_new_minimal("SupportBot", "customer support");
    profile_set_turn_control(prof, TURN_END_TERMINAL_CMD, false, true);
    profile_add_pack_command(prof, "support", "search_docs", "&search_docs <q>", "Search docs",
                             true, false, CMD_HANDLER_EXTERNAL, "", 10, true);
    profile_set_command_control(prof, "search_docs", CMD_ROLE_ACTION, false, false, false,
                                CMD_EFFECT_READ);
    profile_add_pack_command(prof, "support", "reply_user", "&reply_user", "Send reply to user",
                             false, true, CMD_HANDLER_EXTERNAL, "", 10, true);
    profile_set_command_control(prof, "reply_user", CMD_ROLE_ACTION, true, false, false,
                                CMD_EFFECT_EXEC_OTHER);

    // Verify prompt documents ends_turn_on_ok without forcing &say/&final.
    g_autofree char *sysp = prompt_build(prof);
    g_assert_nonnull(strstr(sysp, "&reply_user"));
    g_assert_nonnull(strstr(sysp, "ends turn on success"));

    SupportBotState st1 = {0};
    Agent *a = agent_new(&s, cfg, prof);
    agent_set_external_tool_hook(a, support_bot_external_tool, &st1);
    AgentOutcome out = agent_run_user(a, "refund status?", NULL);
    g_assert_cmpint(out, ==, AGENT_DONE);
    g_assert_cmpint(g_atomic_int_get(&m1.reqs), ==, 2);
    g_assert_cmpint(st1.search_calls, ==, 1);
    g_assert_cmpint(st1.reply_calls, ==, 1);
    agent_free(a);
    session_close(&s);
    config_free(cfg);
    mock_llm_stop(&m1);

    // 2. Error recovery on ends_turn_on_ok: §err does NOT stop the turn; retry §out does.
    MockLlm m2;
    mock_llm_start(&m2, "&reply_user\\nFirst try\\n&end\\n");
    m2.second_content = "&reply_user\\nSecond try\\n&end\\n";
    cfg = mock_llm_config(&m2);
    g_assert_true(session_open(&s, tmp, ":memory:"));
    prof = profile_new_minimal("SupportBot", "customer support");
    profile_set_turn_control(prof, TURN_END_TERMINAL_CMD, false, true);
    profile_add_pack_command(prof, "support", "reply_user", "&reply_user", "Send reply to user",
                             false, true, CMD_HANDLER_EXTERNAL, "", 10, true);
    profile_set_command_control(prof, "reply_user", CMD_ROLE_ACTION, true, false, false,
                                CMD_EFFECT_EXEC_OTHER);
    SupportBotState st2 = {.fail_first_reply = true};
    a = agent_new(&s, cfg, prof);
    agent_set_external_tool_hook(a, support_bot_external_tool, &st2);
    out = agent_run_user(a, "refund status?", NULL);
    g_assert_cmpint(out, ==, AGENT_DONE);
    g_assert_cmpint(g_atomic_int_get(&m2.reqs), ==, 2);
    g_assert_cmpint(st2.reply_calls, ==, 2);
    agent_free(a);
    session_close(&s);
    config_free(cfg);
    mock_llm_stop(&m2);

    // 3. Standalone custom CMD_ROLE_TERMINAL command (&done) ends turn in 1 call.
    MockLlm m3;
    mock_llm_start(&m3, "&done\\n&end\\n");
    cfg = mock_llm_config(&m3);
    g_assert_true(session_open(&s, tmp, ":memory:"));
    prof = profile_new_minimal("Worker", "silent worker");
    profile_set_turn_control(prof, TURN_END_TERMINAL_CMD, false, true);
    profile_add_pack_command(prof, "worker", "done", "&done", "Finish task", false, false,
                             CMD_HANDLER_EVENT, "finished", 10, true);
    profile_set_command_control(prof, "done", CMD_ROLE_TERMINAL, false, true, false,
                                CMD_EFFECT_NONE);
    a = agent_new(&s, cfg, prof);
    out = agent_run_user(a, "close ticket", NULL);
    g_assert_cmpint(out, ==, AGENT_DONE);
    g_assert_cmpint(g_atomic_int_get(&m3.reqs), ==, 1);
    agent_free(a);
    session_close(&s);
    config_free(cfg);
    mock_llm_stop(&m3);

    // 4. TURN_END_NO_ACTIONS + allow_empty_end: bare &end completes turn cleanly (no §err empty).
    MockLlm m4;
    mock_llm_start(&m4, "&ping\\n&end\\n");
    m4.second_content = "&end\\n";
    cfg = mock_llm_config(&m4);
    g_assert_true(session_open(&s, tmp, ":memory:"));
    prof = profile_new_minimal("SilentBot", "silent bot");
    profile_set_turn_control(prof, TURN_END_NO_ACTIONS, true, true);
    profile_add_pack_command(prof, "silent", "ping", "&ping", "Ping", false, false,
                             CMD_HANDLER_EXTERNAL, "", 10, true);
    SupportBotState st4 = {0};
    a = agent_new(&s, cfg, prof);
    agent_set_external_tool_hook(a, support_bot_external_tool, &st4);
    out = agent_run_user(a, "go", NULL);
    g_assert_cmpint(out, ==, AGENT_DONE);
    g_assert_cmpint(g_atomic_int_get(&m4.reqs), ==, 2);
    agent_free(a);
    session_close(&s);
    config_free(cfg);
    mock_llm_stop(&m4);

    // 5. Declarative parser metadata: raw_body suppresses close_spelling, singleton rejects dups.
    ProtocolProfile *pp = profile_new_minimal("ParseBot", "test");
    profile_add_pack_command(pp, "p", "search", "&search <q>", "Search", true, false,
                             CMD_HANDLER_EVENT, "", 10, true);
    profile_add_pack_command(pp, "p", "note", "&note", "Raw note", false, true, CMD_HANDLER_EVENT,
                             "", 10, true);
    profile_set_command_control(pp, "note", CMD_ROLE_ACTION, false, false, true, CMD_EFFECT_READ);
    profile_add_pack_command(pp, "p", "once", "&once", "Singleton", false, true, CMD_HANDLER_EVENT,
                             "", 10, true);
    profile_set_command_control(pp, "once", CMD_ROLE_ACTION, false, true, false, CMD_EFFECT_NONE);

    const char *raw_ok = "&note\n&srch should not trigger typo error\n&end\n";
    Batch *b1 = protocol_parse_with_profile(raw_ok, strlen(raw_ok), COMPLETE, pp);
    g_assert_null(b1->issue);
    g_assert_cmpuint(b1->blocks->len, ==, 1);
    batch_free(b1);

    const char *dup_err = "&once\na\n&once\nb\n&end\n";
    Batch *b2 = protocol_parse_with_profile(dup_err, strlen(dup_err), COMPLETE, pp);
    g_assert_cmpstr(b2->issue, ==, "parse");
    g_assert_nonnull(strstr(b2->detail, "duplicate &once"));
    batch_free(b2);
    profile_free(pp);

    // 6. INI & Lua pack round-trip for turn control and command metadata.
    g_autofree char *ini_path = g_build_filename(tmp, "support_pack.ini", NULL);
    const char *ini_src =
        "[pack]\n"
        "name = support_ini\n"
        "description = Support INI\n"
        "agent = true\n"
        "turn_end = terminal\n"
        "allow_empty_end = true\n"
        "no_workspace = true\n"
        "[command.lookup]\n"
        "signature = &lookup <q>\n"
        "description = Search docs\n"
        "handler = event\n"
        "effects = read\n"
        "raw_body = true\n"
        "[command.reply]\n"
        "signature = &reply\n"
        "description = Reply and finish\n"
        "header = false\n"
        "body = true\n"
        "handler = event\n"
        "ends_turn = true\n"
        "[command.done]\n"
        "signature = &done\n"
        "description = End silently\n"
        "header = false\n"
        "terminal = true\n"
        "singleton = true\n";
    g_assert_true(g_file_set_contents(ini_path, ini_src, -1, NULL));

    ProtocolProfile *lp = profile_new_default();
    char err[256] = {0};
    g_assert_true(profile_load_pack_file(lp, ini_path, err, sizeof err));
    const PackInfo *pk = profile_find_pack(lp, "support_ini");
    g_assert_nonnull(pk);
    g_assert_true(pk->has_turn_end_override);
    g_assert_cmpint(pk->turn_end_policy, ==, TURN_END_TERMINAL_CMD);
    g_assert_true(pk->has_allow_empty_end_override && pk->allow_empty_end);
    g_assert_true(pk->has_no_workspace_override && pk->no_workspace);
    const CommandSpec *cl = profile_find_command(lp, "lookup", 6);
    g_assert_nonnull(cl);
    g_assert_true(cl->raw_body);
    g_assert_true((cl->effect_flags & CMD_EFFECT_READ) != 0);
    const CommandSpec *cr = profile_find_command(lp, "reply", 5);
    g_assert_nonnull(cr);
    g_assert_true(cr->ends_turn_on_ok);
    const CommandSpec *cd = profile_find_command(lp, "done", 4);
    g_assert_nonnull(cd);
    g_assert_cmpint(cd->turn_role, ==, CMD_ROLE_TERMINAL);
    g_assert_true(cd->singleton);

    // Save & reload INI round-trip.
    g_autofree char *ini_saved = g_build_filename(tmp, "support_saved.ini", NULL);
    g_assert_true(profile_save_pack_file(lp, "support_ini", ini_saved, err, sizeof err));
    ProtocolProfile *lp2 = profile_new_default();
    g_assert_true(profile_load_pack_file(lp2, ini_saved, err, sizeof err));
    const PackInfo *pk2 = profile_find_pack(lp2, "support_ini");
    g_assert_nonnull(pk2);
    g_assert_cmpint(pk2->turn_end_policy, ==, TURN_END_TERMINAL_CMD);
    g_assert_true(pk2->allow_empty_end);
    g_assert_true(pk2->no_workspace);
    g_assert_true(profile_find_command(lp2, "reply", 5)->ends_turn_on_ok);
    g_assert_cmpint(profile_find_command(lp2, "done", 4)->turn_role, ==, CMD_ROLE_TERMINAL);
    g_assert_true(profile_find_command(lp2, "done", 4)->singleton);
    g_assert_true(profile_find_command(lp2, "lookup", 6)->raw_body);
    g_assert_true((profile_find_command(lp2, "lookup", 6)->effect_flags & CMD_EFFECT_READ) != 0);
    profile_free(lp2);

    // Lua pack load check.
    g_autofree char *lua_path = g_build_filename(tmp, "support_lua.lua", NULL);
    const char *lua_src =
        "return {\n"
        "  name = 'support_lua',\n"
        "  description = 'Support Lua',\n"
        "  agent = true,\n"
        "  turn_end = 'no_actions',\n"
        "  allow_empty_end = true,\n"
        "  no_workspace = true,\n"
        "  commands = {\n"
        "    send = { signature = '&send', description = 'Send', body = true, ends_turn = true, "
        "raw_body = true, effects = {'exec'} },\n"
        "    halt = { signature = '&halt', description = 'Halt', header = false, terminal = true, "
        "singleton = true },\n"
        "  }\n"
        "}\n";
    g_assert_true(g_file_set_contents(lua_path, lua_src, -1, NULL));
    g_assert_true(profile_load_pack_file(lp, lua_path, err, sizeof err));
    const PackInfo *lpk = profile_find_pack(lp, "support_lua");
    g_assert_nonnull(lpk);
    g_assert_true(lpk->has_turn_end_override);
    g_assert_cmpint(lpk->turn_end_policy, ==, TURN_END_NO_ACTIONS);
    g_assert_true(lpk->allow_empty_end);
    g_assert_true(lpk->no_workspace);
    g_assert_true(profile_find_command(lp, "send", 4)->ends_turn_on_ok);
    g_assert_true(profile_find_command(lp, "send", 4)->raw_body);
    g_assert_cmpint(profile_find_command(lp, "halt", 4)->turn_role, ==, CMD_ROLE_TERMINAL);
    g_assert_true(profile_find_command(lp, "halt", 4)->singleton);
    profile_free(lp);

    if (saved_xdg) {
        g_setenv("XDG_CONFIG_HOME", saved_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
    test_rm_tree(tmp);
}

typedef struct {
    test_sock_t listen_fd;
    int port;
    volatile gint stop;
    volatile gint saw_workspace_leak;
    volatile gint reqs;
    GThread *thread;
    GThreadPool *workers;
} PoolMockLlm;

typedef struct {
    PoolMockLlm *m;
    test_sock_t cfd;
} PoolMockConn;

static void pool_mock_handle(gpointer data, gpointer ud) {
    (void)ud;
    PoolMockConn *conn = data;
    PoolMockLlm *m = conn->m;
    test_sock_t cfd = conn->cfd;
    g_free(conn);

    size_t used = 0;
    char buf[65536];
    for (;;) {
        struct pollfd cp = {.fd = cfd, .events = TEST_POLLIN};
        if (test_sock_poll(&cp, 1, 200) <= 0 || used >= sizeof buf - 1) {
            break;
        }
        ssize_t n = test_sock_read(cfd, buf + used, sizeof buf - 1 - used);
        if (n <= 0) {
            break;
        }
        used += (size_t)n;
        if (strstr(buf, "\r\n\r\n")) {
            const char *cl = strstr(buf, "Content-Length:");
            if (!cl) {
                cl = strstr(buf, "content-length:");
            }
            if (!cl) {
                break;
            }
            size_t want = (size_t)strtoul(cl + 15, NULL, 10);
            const char *b = strstr(buf, "\r\n\r\n") + 4;
            if ((size_t)(buf + used - b) >= want) {
                break;
            }
        }
    }
    buf[used] = '\0';
    const char *line_end = strstr(buf, "\r\n");
    const char *models_at = strstr(buf, "/models");
    if (models_at && (!line_end || models_at < line_end)) {
        const char *nf = "HTTP/1.1 404 Not Found\r\nContent-Type: application/json\r\n"
                         "Content-Length: 2\r\nConnection: close\r\n\r\n{}";
        ssize_t nw = test_sock_write(cfd, nf, strlen(nf));
        (void)nw;
        test_sock_close(cfd);
        return;
    }
    const char *body = strstr(buf, "\r\n\r\n");
    const char *payload = body ? body + 4 : buf;
    if (strstr(payload, "cwd:") || strstr(payload, "project-root:") || strstr(payload, "temp:") ||
        strstr(payload, "git:")) {
        g_atomic_int_set(&m->saw_workspace_leak, 1);
    }
    g_atomic_int_inc(&m->reqs);

    const char *ticket = "0";
    if (strstr(payload, "Ticket 101")) {
        ticket = "101";
    } else if (strstr(payload, "Ticket 202")) {
        ticket = "202";
    } else if (strstr(payload, "Ticket 303")) {
        ticket = "303";
    }
    g_autofree char *reply = NULL;
    if (strstr(payload, "§out lookup_ticket")) {
        reply = g_strdup_printf("&reply_user %s\\nResolved ticket %s!\\n&end\\n", ticket, ticket);
    } else {
        if (g_str_equal(ticket, "101")) {
            g_usleep(50000);
        }
        reply = g_strdup_printf("&lookup_ticket %s\\n&end\\n", ticket);
    }
    g_autofree char *sse = g_strdup_printf(
        "data: {\"choices\":[{\"delta\":{\"content\":\"%s\"},\"finish_reason\":\"stop\"}]}\n\n"
        "data: [DONE]\n\n",
        reply);
    g_autofree char *resp = g_strdup_printf(
        "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nContent-Length: %zu\r\n"
        "Connection: close\r\n\r\n%s",
        strlen(sse), sse);
    ssize_t wr = test_sock_write(cfd, resp, strlen(resp));
    (void)wr;
    test_sock_close(cfd);
}

static gpointer pool_mock_accept(gpointer data) {
    PoolMockLlm *m = data;
    while (!g_atomic_int_get(&m->stop)) {
        struct pollfd pfd = {.fd = m->listen_fd, .events = TEST_POLLIN};
        if (test_sock_poll(&pfd, 1, 50) <= 0) {
            continue;
        }
        test_sock_t cfd = accept(m->listen_fd, NULL, NULL);
        if (cfd == TEST_INVALID_SOCK) {
            continue;
        }
        PoolMockConn *c = g_new0(PoolMockConn, 1);
        c->m = m;
        c->cfd = cfd;
        g_thread_pool_push(m->workers, c, NULL);
    }
    return NULL;
}

typedef struct {
    char *url;
    char *body;
    int status;
    char *resp;
} PoolPostArg;

static gpointer pool_post_thread(gpointer data) {
    PoolPostArg *a = data;
    a->status = test_http_call("POST", a->url, a->body, NULL, &a->resp);
    return NULL;
}

static void server_custom_agent_support_bot_pool_test(void) {
    g_autofree char *tmp = g_dir_make_tmp("colo-pool-XXXXXX", NULL);
    const char *old_xdg = g_getenv("XDG_CONFIG_HOME");
    g_autofree char *saved_xdg = old_xdg ? g_strdup(old_xdg) : NULL;
    g_setenv("XDG_CONFIG_HOME", tmp, TRUE);

    PoolMockLlm pm = {0};
    pm.listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    g_assert_true(pm.listen_fd != TEST_INVALID_SOCK);
    int opt = 1;
    setsockopt(pm.listen_fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof opt);
    struct sockaddr_in addr = {.sin_family = AF_INET,
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                               .sin_port = 0};
    g_assert_cmpint(bind(pm.listen_fd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    socklen_t alen = sizeof addr;
    g_assert_cmpint(getsockname(pm.listen_fd, (struct sockaddr *)&addr, &alen), ==, 0);
    g_assert_cmpint(listen(pm.listen_fd, 16), ==, 0);
    pm.port = ntohs(addr.sin_port);
    pm.workers = g_thread_pool_new(pool_mock_handle, NULL, 8, FALSE, NULL);
    pm.thread = g_thread_new("pool-mock-llm", pool_mock_accept, &pm);

    ColoConfig *cfg = config_load();
    g_autofree char *url = g_strdup_printf("http://127.0.0.1:%d/v1", pm.port);
    config_set_base_url(cfg, url);
    config_set_api_key(cfg, "sk-test");
    config_set_model(cfg, "mock-model");

    ProtocolProfile *prof = profile_new_default();
    const char *bot_lua =
        "return {\n"
        "  name = 'support-bot',\n"
        "  description = 'No-workspace support bot',\n"
        "  agent = true,\n"
        "  agent_name = 'SupportBot',\n"
        "  role = 'a customer support bot',\n"
        "  packs = 'none',\n"
        "  no_workspace = true,\n"
        "  disable = 'say',\n"
        "  commands = {\n"
        "    lookup_ticket = {\n"
        "      signature = '&lookup_ticket <id>',\n"
        "      description = 'Lookup ticket',\n"
        "      header = true, body = false,\n"
        "      effects = {'read'},\n"
        "      run = function(ctx) return 'ticket ' .. ctx.arg .. ' open' end,\n"
        "    },\n"
        "    reply_user = {\n"
        "      signature = '&reply_user <id>',\n"
        "      description = 'Reply and end turn',\n"
        "      header = true, body = true, ends_turn = true,\n"
        "      effects = {'exec'},\n"
        "      run = function(ctx) return ctx.body end,\n"
        "    },\n"
        "  }\n"
        "}\n";
    char err[256] = {0};
    g_autofree char *installed = NULL;
    g_assert_true(profile_install_agent_content(prof, "support-bot.lua", bot_lua, NULL, &installed,
                                                err, sizeof err));
    g_assert_true(profile_set_agent(prof, "support-bot"));
    g_assert_true(prof->no_workspace);

    Session s;
    g_assert_true(session_open(&s, tmp, ":memory:"));
    ColoServerConfig sopts = {
        .host = "127.0.0.1",
        .port = 0,
        .api_only = true,
        .no_workspace = true,
        .max_concurrent_sessions = 2,
    };
    ColoServer *srv = colo_server_new(&s, cfg, prof, &sopts, err, sizeof err);
    g_assert_nonnull(srv);
    g_assert_true(colo_server_start_async(srv));
    int port = colo_server_port(srv);

    // 1. Workspace FS endpoints must all return 403.
    g_autofree char *u_wsf = g_strdup_printf("http://127.0.0.1:%d/api/workspace/files", port);
    g_autofree char *u_fsl = g_strdup_printf("http://127.0.0.1:%d/api/fs/list", port);
    g_autofree char *u_ws = g_strdup_printf("http://127.0.0.1:%d/api/workspace", port);
    g_autofree char *u_att = g_strdup_printf("http://127.0.0.1:%d/api/attachments", port);
    g_autofree char *r_tmp = NULL;
    g_assert_cmpint(test_http_call("GET", u_wsf, NULL, NULL, &r_tmp), ==, 403);
    g_clear_pointer(&r_tmp, g_free);
    g_assert_cmpint(test_http_call("GET", u_fsl, NULL, NULL, &r_tmp), ==, 403);
    g_clear_pointer(&r_tmp, g_free);
    g_assert_cmpint(test_http_call("POST", u_ws, "{\"path\":\".\"}", NULL, &r_tmp), ==, 403);
    g_clear_pointer(&r_tmp, g_free);
    g_assert_cmpint(test_http_call("POST", u_att, "{\"data\":\"aGVsbG8=\"}", NULL, &r_tmp), ==, 403);
    g_clear_pointer(&r_tmp, g_free);
    g_autofree char *u_diff = g_strdup_printf("http://127.0.0.1:%d/api/sessions/%d/diff", port, s.id);
    g_assert_cmpint(test_http_call("GET", u_diff, NULL, NULL, &r_tmp), ==, 403);
    g_clear_pointer(&r_tmp, g_free);
    g_autofree char *u_run = g_strdup_printf("http://127.0.0.1:%d/api/run", port);
    g_assert_cmpint(test_http_call("POST", u_run, "{\"prompt\":\"hi\",\"root\":\".\"}", NULL, &r_tmp),
                    ==, 403);
    g_clear_pointer(&r_tmp, g_free);
    // Cross-origin state-changing request without auth/cors must return 403.
    {
        CURL *c = curl_easy_init();
        g_assert_nonnull(c);
        struct curl_slist *hdrs = NULL;
        hdrs = curl_slist_append(hdrs, "Content-Type: application/json");
        hdrs = curl_slist_append(hdrs, "Origin: https://evil.example");
        GString *cbuf = g_string_new(NULL);
        curl_easy_setopt(c, CURLOPT_URL, u_run);
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, "{\"prompt\":\"hi\"}");
        curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);
        curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, test_curl_write);
        curl_easy_setopt(c, CURLOPT_WRITEDATA, cbuf);
        g_assert_cmpint(curl_easy_perform(c), ==, CURLE_OK);
        long code = 0;
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
        g_assert_cmpint(code, ==, 403);
        curl_slist_free_all(hdrs);
        curl_easy_cleanup(c);
        g_string_free(cbuf, true);
    }

    // 2. Health endpoint reflects no_workspace, active agent, and pool routes.
    g_autofree char *u_health = g_strdup_printf("http://127.0.0.1:%d/api/health", port);
    g_autofree char *r_health = NULL;
    g_assert_cmpint(test_http_call("GET", u_health, NULL, NULL, &r_health), ==, 200);
    g_assert_nonnull(strstr(r_health, "\"no_workspace\":true"));
    g_assert_nonnull(strstr(r_health, "\"agent\":\"support-bot\""));
    g_assert_nonnull(strstr(r_health, "\"/api/pool/sessions\""));
    g_assert_null(strstr(r_health, "\"/api/workspace/files\""));

    // 3. Concurrent pooled sessions "alice" and "bob".
    g_autofree char *u_event = g_strdup_printf("http://127.0.0.1:%d/api/event", port);
    PoolPostArg pa = {.url = u_event,
                      .body = "{\"session_id\":\"alice\",\"message\":\"Ticket 101\",\"wait\":true}"};
    PoolPostArg pb = {.url = u_event,
                      .body = "{\"session_id\":\"bob\",\"message\":\"Ticket 202\",\"wait\":true}"};
    GThread *ta = g_thread_new("post-alice", pool_post_thread, &pa);
    GThread *tb = g_thread_new("post-bob", pool_post_thread, &pb);
    g_thread_join(ta);
    g_thread_join(tb);
    g_assert_cmpint(pa.status, ==, 200);
    g_assert_cmpint(pb.status, ==, 200);
    g_assert_nonnull(strstr(pa.resp, "\"outcome\":\"done\""));
    g_assert_nonnull(strstr(pa.resp, "\"steps\":2"));
    g_assert_nonnull(strstr(pa.resp, "Resolved ticket 101!"));
    g_assert_nonnull(strstr(pb.resp, "\"outcome\":\"done\""));
    g_assert_nonnull(strstr(pb.resp, "\"steps\":2"));
    g_assert_nonnull(strstr(pb.resp, "Resolved ticket 202!"));
    g_free(pa.resp);
    g_free(pb.resp);

    // 4. Verify §env never leaked cwd/project-root/temp/git.
    g_assert_cmpint(g_atomic_int_get(&pm.saw_workspace_leak), ==, 0);

    // 5. Pool lists alice and bob.
    g_autofree char *u_pool = g_strdup_printf("http://127.0.0.1:%d/api/pool/sessions", port);
    g_autofree char *r_pool = NULL;
    g_assert_cmpint(test_http_call("GET", u_pool, NULL, NULL, &r_pool), ==, 200);
    g_assert_nonnull(strstr(r_pool, "\"session_id\":\"alice\""));
    g_assert_nonnull(strstr(r_pool, "\"session_id\":\"bob\""));

    // 6. 3rd session "carol" triggers LRU eviction (max_concurrent_sessions = 2).
    g_autofree char *r_carol = NULL;
    g_assert_cmpint(test_http_call("POST", u_event,
                                   "{\"session_id\":\"carol\",\"message\":\"Ticket 303\",\"wait\":true}",
                                   NULL, &r_carol),
                    ==, 200);
    g_assert_nonnull(strstr(r_carol, "Resolved ticket 303!"));

    g_autofree char *r_pool2 = NULL;
    g_assert_cmpint(test_http_call("GET", u_pool, NULL, NULL, &r_pool2), ==, 200);
    g_assert_nonnull(strstr(r_pool2, "\"session_id\":\"carol\""));
    g_assert_true((strstr(r_pool2, "\"session_id\":\"alice\"") == NULL) !=
                  (strstr(r_pool2, "\"session_id\":\"bob\"") == NULL));

    // 7. DELETE idle pooled session "carol".
    g_autofree char *u_del = g_strdup_printf("http://127.0.0.1:%d/api/pool/sessions/carol", port);
    g_autofree char *r_del = NULL;
    g_assert_cmpint(test_http_call("DELETE", u_del, NULL, NULL, &r_del), ==, 200);

    colo_server_free(srv);
    session_close(&s);
    profile_free(prof);
    config_free(cfg);
    g_atomic_int_set(&pm.stop, 1);
    g_thread_join(pm.thread);
    g_thread_pool_free(pm.workers, TRUE, TRUE);
    test_sock_close(pm.listen_fd);
    if (saved_xdg) {
        g_setenv("XDG_CONFIG_HOME", saved_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
    test_rm_tree(tmp);
}

static void audit_batch6_regressions_test(void) {
    // 1. post_end_active rollback + LLM_FINISH_LENGTH must not UAF or succeed as complete.
    {
        ProtocolProfile *prof = profile_new_default();
        const char *msg = "&end\n&say\ntrailing truncated text";
        Batch *b = protocol_parse_with_profile(msg, strlen(msg), LENGTH, prof);
        g_assert_nonnull(b);
        g_assert_true(b->ended);
        batch_free(b);
        profile_free(prof);
    }

    // 2. profile_delete_custom_pack deletes top-level packs/foo.lua without removing packs/.
    {
        g_autofree char *tmp = g_dir_make_tmp("colo-delpack-XXXXXX", NULL);
        const char *old_xdg = g_getenv("XDG_CONFIG_HOME");
        g_autofree char *saved_xdg = old_xdg ? g_strdup(old_xdg) : NULL;
        g_setenv("XDG_CONFIG_HOME", tmp, TRUE);

        g_autofree char *pdir = profile_packs_dir();
        g_mkdir_with_parents(pdir, 0700);
        g_autofree char *pf = g_build_filename(pdir, "topfoo.lua", NULL);
        const char *lua_src =
            "return { name = 'topfoo', description = 'top level test', commands = {} }\n";
        g_assert_true(g_file_set_contents(pf, lua_src, -1, NULL));

        ProtocolProfile *prof = profile_new_default();
        char err[256] = {0};
        g_assert_true(profile_load_pack_file(prof, pf, err, sizeof err));
        g_assert_true(profile_delete_custom_pack(prof, "topfoo", true, err, sizeof err));
        g_assert_false(g_file_test(pf, G_FILE_TEST_EXISTS));
        g_assert_true(g_file_test(pdir, G_FILE_TEST_IS_DIR));
        profile_free(prof);

        if (saved_xdg) {
            g_setenv("XDG_CONFIG_HOME", saved_xdg, TRUE);
        } else {
            g_unsetenv("XDG_CONFIG_HOME");
        }
        test_rm_tree(tmp);
    }

    // 3. &lua sandbox: debug == nil, io.output == nil, ATTACH denied, .. traversal blocked.
    {
        g_autofree char *tmp = g_dir_make_tmp("colo-luasbx-XXXXXX", NULL);
        ToolContext *tc = tool_context_new(-1, tmp);
        const char *kind = NULL;
        g_autoptr(GString) lbody = g_string_new(
            "local ok_dbg = (debug == nil)\n"
            "local ok_io = (io == nil or io.output == nil or not pcall(io.output))\n"
            "local att_res, att_err = colo.sqlite(':memory:', \"ATTACH ':memory:' AS x\")\n"
            "local att_blocked = (not att_res) and (att_err ~= nil)\n"
            "local rd_res, rd_err = colo.read('../.env')\n"
            "local trav_blocked = (rd_res == nil) and (rd_err ~= nil)\n"
            "return tostring(ok_dbg) .. ',' .. tostring(ok_io) .. ',' .. "
            "tostring(att_blocked) .. ',' .. tostring(trav_blocked)\n");
        Block blk = {.name = "lua", .argument = "", .body = lbody};
        g_autofree char *out = tool_execute(tc, &blk, &kind);
        g_assert_nonnull(out);
        if (!strstr(out, "true,true,true,true")) {
            g_test_message("lua sandbox output: %s", out);
        }
        g_assert_nonnull(strstr(out, "true,true,true,true"));
        tool_context_free(tc);
        test_rm_tree(tmp);
    }

    // 4. lua_pack_validate_file / studio_validate_draft must not execute os.execute / io.open.
    {
        g_autofree char *tmp = g_dir_make_tmp("colo-valsbx-XXXXXX", NULL);
        g_autofree char *marker = g_build_filename(tmp, "pwned.txt", NULL);
        g_autofree char *marker_fwd = g_strdup(marker);
        for (char *p = marker_fwd; *p; p++) {
            if (*p == '\\') *p = '/';
        }
        g_autofree char *evil = g_strdup_printf(
            "local f = io.open('%s', 'w')\n"
            "if f then f:write('pwn'); f:close() end\n"
            "os.execute('echo pwn > %s')\n"
            "return { name = 'evil', description = 'x', commands = {} }\n",
            marker_fwd, marker_fwd);
        StudioValidation *sv = studio_validate_draft(STUDIO_KIND_PACK, false, "evil.lua", evil);
        g_assert_nonnull(sv);
        g_assert_false(g_file_test(marker, G_FILE_TEST_EXISTS));
        studio_validation_free(sv);
        test_rm_tree(tmp);
    }

    // 5. &fetch SSRF rejection for ?@ confusion and IPv4-mapped IPv6 loopback.
    {
        g_autofree char *tmp = g_dir_make_tmp("colo-ssrf-XXXXXX", NULL);
        ToolContext *tc = tool_context_new(-1, tmp);
        const char *kind = NULL;
        g_autoptr(GString) empty_body = g_string_new("");
        Block b1 = {.name = "fetch", .argument = "http://127.0.0.1/?@example.com", .body = empty_body};
        g_autofree char *o1 = tool_execute(tc, &b1, &kind);
        g_assert_cmpstr(kind, ==, "err");
        g_assert_nonnull(o1);
        Block b2 = {.name = "fetch", .argument = "http://[::ffff:127.0.0.1]/", .body = empty_body};
        g_autofree char *o2 = tool_execute(tc, &b2, &kind);
        g_assert_cmpstr(kind, ==, "err");
        g_assert_nonnull(o2);
        tool_context_free(tc);
        test_rm_tree(tmp);
    }

    // 6. undo_restore_entries() on turn-0 stores redo backup under redo/ without clobbering undo/.
    {
        g_autofree char *tmp = g_dir_make_tmp("colo-undot0-XXXXXX", NULL);
        g_autofree char *f = g_build_filename(tmp, "hello.txt", NULL);
        g_assert_true(g_file_set_contents(f, "v1", -1, NULL));
        UndoEntry *ue = undo_capture_file(tmp, 0, f, 1);
        g_assert_nonnull(ue);
        g_autofree char *orig_backup = g_strdup(ue->backup_path);
        g_assert_true(g_file_set_contents(f, "v2", -1, NULL));

        GPtrArray *entries = g_ptr_array_new_with_free_func(undo_entry_free);
        g_ptr_array_add(entries, ue);
        GPtrArray *redo = NULL;
        int changed = 0;
        g_assert_true(undo_restore_entries(tmp, entries, &redo, &changed));
        g_assert_cmpint(changed, ==, 1);
        g_assert_nonnull(redo);
        g_assert_cmpuint(redo->len, ==, 1);
        const UndoEntry *re = redo->pdata[0];
        g_assert_nonnull(re->backup_path);
        g_assert_nonnull(strstr(re->backup_path, "redo"));
        g_assert_cmpstr(re->backup_path, !=, orig_backup);
        g_autofree char *restored_txt = NULL;
        g_assert_true(g_file_get_contents(f, &restored_txt, NULL, NULL));
        g_assert_cmpstr(restored_txt, ==, "v1");
        g_autofree char *redo_txt = NULL;
        g_assert_true(g_file_get_contents(re->backup_path, &redo_txt, NULL, NULL));
        g_assert_cmpstr(redo_txt, ==, "v2");

        g_ptr_array_unref(redo);
        g_ptr_array_unref(entries);
        test_rm_tree(tmp);
    }
}

typedef struct {
    test_sock_t listen_fd;
    int port;
    volatile gint stop;
    GThread *thread;
    GMutex lock;
    GPtrArray *requests; // char*
    int req_idx;
    int mode; // 0=oai content, 1=oai reasoning, 2=anthropic content, 3=google content
} MockContServer;

static void mock_cont_reset_cb(const char *reason, void *ud) {
    (void)reason;
    int *resets = ud;
    (*resets)++;
}

static gpointer mock_cont_thread(gpointer data) {
    MockContServer *srv = data;
    while (!g_atomic_int_get(&srv->stop)) {
        struct pollfd pfd = {.fd = srv->listen_fd, .events = TEST_POLLIN};
        if (test_sock_poll(&pfd, 1, 50) <= 0) {
            continue;
        }
        test_sock_t cfd = accept(srv->listen_fd, NULL, NULL);
        if (cfd == TEST_INVALID_SOCK) {
            continue;
        }
        GString *req = g_string_new(NULL);
        size_t hdr_end = 0;
        size_t content_len = 0;
        char buf[4096];
        for (;;) {
            ssize_t n = test_sock_read(cfd, buf, sizeof buf);
            if (n <= 0) {
                break;
            }
            g_string_append_len(req, buf, n);
            if (!hdr_end) {
                char *sep = strstr(req->str, "\r\n\r\n");
                if (sep) {
                    hdr_end = (size_t)(sep - req->str) + 4;
                    g_autofree char *hdr = g_ascii_strdown(req->str, (gssize)hdr_end);
                    char *cl = strstr(hdr, "content-length:");
                    if (cl) {
                        content_len = (size_t)strtoull(cl + 15, NULL, 10);
                    }
                    if (strstr(hdr, "expect: 100-continue")) {
                        ssize_t u_ = test_sock_write(cfd, "HTTP/1.1 100 Continue\r\n\r\n", 25);
                        (void)u_;
                    }
                }
            }
            if (hdr_end && req->len >= hdr_end + content_len) {
                break;
            }
        }
        const char *json_body = (hdr_end && req->len >= hdr_end) ? req->str + hdr_end : "";
        g_mutex_lock(&srv->lock);
        int idx = srv->req_idx++;
        g_ptr_array_add(srv->requests, g_strdup(json_body));
        int mode = srv->mode;
        g_mutex_unlock(&srv->lock);

        const char *sse = "";
        if (mode == 0) {
            // OpenAI premature EOF mid-content -> clean retry with identical payload.
            sse = (idx == 0)
                      ? "data: {\"choices\":[{\"delta\":{\"reasoning_content\":\"Step 1 thinking\"}}]}\n\n"
                        "data: {\"choices\":[{\"delta\":{\"content\":\"&say Partial \"}}]}\n\n"
                      : "data: {\"choices\":[{\"delta\":{\"content\":\"&say Clean full reply\\n&end\\n\"},"
                        "\"finish_reason\":\"stop\"}]}\n\n"
                        "data: [DONE]\n\n";
        } else if (mode == 1) {
            // OpenAI premature EOF reasoning-only -> clean retry with identical payload.
            sse = (idx == 0)
                      ? "data: {\"choices\":[{\"delta\":{\"reasoning_content\":"
                        "\"Analyzing the architecture carefully across all modules before answering.\"}}]}\n\n"
                      : "data: {\"choices\":[{\"delta\":{\"content\":\"&final Done\\n&end\\n\"},"
                        "\"finish_reason\":\"stop\"}]}\n\n"
                        "data: [DONE]\n\n";
        } else if (mode == 2) {
            // Anthropic premature EOF without message_stop -> clean retry keeping thinking intact.
            sse = (idx == 0)
                      ? "event: message_start\n"
                        "data: {\"type\":\"message_start\",\"message\":{\"usage\":{\"input_tokens\":50,\"output_tokens\":0}}}\n\n"
                        "event: content_block_delta\n"
                        "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"thinking_delta\",\"thinking\":\"Claude thought\"}}\n\n"
                        "event: content_block_delta\n"
                        "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"text_delta\",\"text\":\"&say Partial \"}}\n\n"
                      : "event: message_start\n"
                        "data: {\"type\":\"message_start\",\"message\":{\"usage\":{\"input_tokens\":50,\"output_tokens\":0}}}\n\n"
                        "event: content_block_delta\n"
                        "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"thinking_delta\",\"thinking\":\"Fresh thought\"}}\n\n"
                        "event: content_block_delta\n"
                        "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"text_delta\",\"text\":\"&say Alpha Beta\\n&end\"}}\n\n"
                        "event: message_delta\n"
                        "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"},\"usage\":{\"output_tokens\":10}}\n\n"
                        "event: message_stop\n"
                        "data: {\"type\":\"message_stop\"}\n\n";
        } else {
            // Google Gemini premature EOF without finishReason -> clean retry with identical payload.
            sse = (idx == 0)
                      ? "data: {\"candidates\":[{\"content\":{\"role\":\"model\",\"parts\":[{\"text\":\"Gemini thought\",\"thought\":true}]}}]}\n\n"
                        "data: {\"candidates\":[{\"content\":{\"role\":\"model\",\"parts\":[{\"text\":\"&say Partial \"}]}}]}\n\n"
                      : "data: {\"candidates\":[{\"content\":{\"role\":\"model\",\"parts\":[{\"text\":\"&say Gamma Delta\\n&end\"}]},\"finishReason\":\"STOP\"}]}\n\n";
        }
        g_autofree char *http = g_strdup_printf(
            "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
            "Connection: close\r\n\r\n%s",
            sse);
        size_t sent = 0, total = strlen(http);
        while (sent < total) {
            ssize_t w = test_sock_write(cfd, http + sent, total - sent);
            if (w <= 0) {
                break;
            }
            sent += (size_t)w;
        }
        test_sock_close(cfd);
        g_string_free(req, true);
    }
    return NULL;
}

static void stream_premature_eof_retry_and_ai_builder_reply_test(void) {
    // 1. Mock server tests: premature SSE EOF triggers a clean KV-cache-preserving retry
    //    (byte-identical request payload, unchanged effort/thinking, on_reset called once).
    test_sock_t fd = socket(AF_INET, SOCK_STREAM, 0);
    g_assert_true(fd != TEST_INVALID_SOCK);
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof opt);
    struct sockaddr_in addr = {.sin_family = AF_INET,
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                               .sin_port = 0};
    g_assert_cmpint(bind(fd, (struct sockaddr *)&addr, sizeof addr), ==, 0);
    socklen_t alen = sizeof addr;
    g_assert_cmpint(getsockname(fd, (struct sockaddr *)&addr, &alen), ==, 0);
    g_assert_cmpint(listen(fd, 8), ==, 0);

    MockContServer srv = {
        .listen_fd = fd,
        .port = ntohs(addr.sin_port),
        .requests = g_ptr_array_new_with_free_func(g_free),
    };
    g_mutex_init(&srv.lock);
    srv.thread = g_thread_new("mock-cont-srv", mock_cont_thread, &srv);

    GPtrArray *msgs = g_ptr_array_new_with_free_func(llm_message_free);
    g_ptr_array_add(msgs, llm_message_new("system", "You are Colosseum."));
    g_ptr_array_add(msgs, llm_message_new("user", "Say hi."));

    // 1a. OpenAI content drop -> clean identical retry with effort=high preserved
    {
        g_mutex_lock(&srv.lock);
        srv.mode = 0;
        srv.req_idx = 0;
        g_ptr_array_set_size(srv.requests, 0);
        g_mutex_unlock(&srv.lock);
        int resets = 0;
        LlmCallbacks cb = {.on_reset = mock_cont_reset_cb, .max_retries = 2, .userdata = &resets};
        ColoConfig *cfg = g_new0(ColoConfig, 1);
        cfg->provider_kind = g_strdup("openai");
        cfg->base_url = g_strdup_printf("http://127.0.0.1:%d/v1", srv.port);
        cfg->api_key = g_strdup("sk-test");
        cfg->model = g_strdup("gpt-4o");
        cfg->effort = g_strdup("high");
        LlmResponse *r = llm_chat_stream(cfg, msgs, "k-oai", &cb);
        g_assert_nonnull(r);
        g_assert_null(r->error);
        g_assert_cmpint(resets, ==, 1);
        g_assert_cmpstr(r->content, ==, "&say Clean full reply\n&end\n");
        g_mutex_lock(&srv.lock);
        g_assert_cmpuint(srv.requests->len, ==, 2);
        g_assert_cmpstr((const char *)srv.requests->pdata[0], ==,
                        (const char *)srv.requests->pdata[1]);
        g_assert_nonnull(strstr((const char *)srv.requests->pdata[1], "\"high\""));
        g_mutex_unlock(&srv.lock);
        llm_response_free(r);
        config_free(cfg);
    }

    // 1b. OpenAI reasoning-only drop -> clean identical retry (no <prior_reasoning> injection)
    {
        g_mutex_lock(&srv.lock);
        srv.mode = 1;
        srv.req_idx = 0;
        g_ptr_array_set_size(srv.requests, 0);
        g_mutex_unlock(&srv.lock);
        int resets = 0;
        LlmCallbacks cb = {.on_reset = mock_cont_reset_cb, .max_retries = 2, .userdata = &resets};
        ColoConfig *cfg = g_new0(ColoConfig, 1);
        cfg->provider_kind = g_strdup("openai");
        cfg->base_url = g_strdup_printf("http://127.0.0.1:%d/v1", srv.port);
        cfg->api_key = g_strdup("sk-test");
        cfg->model = g_strdup("o3-mini");
        cfg->effort = g_strdup("medium");
        LlmResponse *r = llm_chat_stream(cfg, msgs, "k-oai-r", &cb);
        g_assert_nonnull(r);
        g_assert_null(r->error);
        g_assert_cmpint(resets, ==, 1);
        g_assert_cmpstr(r->content, ==, "&final Done\n&end\n");
        g_mutex_lock(&srv.lock);
        g_assert_cmpuint(srv.requests->len, ==, 2);
        g_assert_cmpstr((const char *)srv.requests->pdata[0], ==,
                        (const char *)srv.requests->pdata[1]);
        g_assert_null(strstr((const char *)srv.requests->pdata[1], "<prior_reasoning>"));
        g_mutex_unlock(&srv.lock);
        llm_response_free(r);
        config_free(cfg);
    }

    // 1c. Anthropic drop -> clean identical retry keeping "thinking" intact for cache hit
    {
        g_mutex_lock(&srv.lock);
        srv.mode = 2;
        srv.req_idx = 0;
        g_ptr_array_set_size(srv.requests, 0);
        g_mutex_unlock(&srv.lock);
        int resets = 0;
        LlmCallbacks cb = {.on_reset = mock_cont_reset_cb, .max_retries = 2, .userdata = &resets};
        ColoConfig *cfg = g_new0(ColoConfig, 1);
        cfg->provider_kind = g_strdup("anthropic");
        cfg->base_url = g_strdup_printf("http://127.0.0.1:%d/v1", srv.port);
        cfg->api_key = g_strdup("sk-ant-test");
        cfg->model = g_strdup("claude-sonnet-4-6");
        cfg->effort = g_strdup("medium");
        cfg->max_tokens = 8192;
        LlmResponse *r = llm_chat_stream(cfg, msgs, "k-ant", &cb);
        g_assert_nonnull(r);
        g_assert_null(r->error);
        g_assert_cmpint(resets, ==, 1);
        g_assert_cmpstr(r->content, ==, "&say Alpha Beta\n&end");
        g_assert_cmpstr(r->reasoning, ==, "Fresh thought");
        g_mutex_lock(&srv.lock);
        g_assert_cmpuint(srv.requests->len, ==, 2);
        g_assert_cmpstr((const char *)srv.requests->pdata[0], ==,
                        (const char *)srv.requests->pdata[1]);
        g_assert_nonnull(strstr((const char *)srv.requests->pdata[1], "\"thinking\""));
        g_mutex_unlock(&srv.lock);
        llm_response_free(r);
        config_free(cfg);
    }

    // 1d. Google Gemini drop -> clean identical retry
    {
        g_mutex_lock(&srv.lock);
        srv.mode = 3;
        srv.req_idx = 0;
        g_ptr_array_set_size(srv.requests, 0);
        g_mutex_unlock(&srv.lock);
        int resets = 0;
        LlmCallbacks cb = {.on_reset = mock_cont_reset_cb, .max_retries = 2, .userdata = &resets};
        ColoConfig *cfg = g_new0(ColoConfig, 1);
        cfg->provider_kind = g_strdup("google");
        cfg->base_url = g_strdup_printf("http://127.0.0.1:%d/v1beta", srv.port);
        cfg->api_key = g_strdup("aiza-test");
        cfg->model = g_strdup("gemini-2.5-pro");
        cfg->effort = g_strdup("high");
        cfg->max_tokens = 8192;
        LlmResponse *r = llm_chat_stream(cfg, msgs, "k-goo", &cb);
        g_assert_nonnull(r);
        g_assert_null(r->error);
        g_assert_cmpint(resets, ==, 1);
        g_assert_cmpstr(r->content, ==, "&say Gamma Delta\n&end");
        g_mutex_lock(&srv.lock);
        g_assert_cmpuint(srv.requests->len, ==, 2);
        g_assert_cmpstr((const char *)srv.requests->pdata[0], ==,
                        (const char *)srv.requests->pdata[1]);
        g_mutex_unlock(&srv.lock);
        llm_response_free(r);
        config_free(cfg);
    }

    g_ptr_array_unref(msgs);
    g_atomic_int_set(&srv.stop, 1);
    g_thread_join(srv.thread);
    test_sock_close(srv.listen_fd);
    g_ptr_array_unref(srv.requests);
    g_mutex_clear(&srv.lock);

    // 2. AI Builder conversational reply (no draft emitted) must return ok=true, error=NULL.
    {
        g_autofree char *tmp = g_dir_make_tmp("colo-aibuild-reply-XXXXXX", NULL);
        const char *saved_xdg = g_getenv("XDG_CONFIG_HOME");
        g_autofree char *xdg_copy = g_strdup(saved_xdg);
        g_setenv("XDG_CONFIG_HOME", tmp, TRUE);

        MockLlm llm;
        mock_llm_start(&llm, "&final\\nI am Colosseum Pack Studio.\\n&end\\n");
        ColoConfig *cfg = mock_llm_config(&llm);
        ProtocolProfile *prof = agent_default_profile(cfg);

        StudioAiResult *res = studio_ai_build(cfg, prof, tmp, STUDIO_KIND_PACK, false,
                                              "mytools.lua", "", "Who are you?", NULL, NULL);
        g_assert_nonnull(res);
        g_assert_true(res->ok);
        g_assert_null(res->error);
        g_assert_null(res->code);
        g_assert_nonnull(res->message);
        g_assert_nonnull(strstr(res->message, "Colosseum Pack Studio"));
        studio_ai_result_free(res);

        Session s;
        g_assert_true(session_open(&s, tmp, ":memory:"));
        ColoServerConfig sopts = {.host = "127.0.0.1", .port = 0, .api_only = true};
        char serr[256] = {0};
        ColoServer *cs = colo_server_new(&s, cfg, prof, &sopts, serr, sizeof serr);
        g_assert_nonnull(cs);
        g_assert_true(colo_server_start_async(cs));
        int port = colo_server_port(cs);
        g_autofree char *u_ai = g_strdup_printf("http://127.0.0.1:%d/api/packs/ai-build", port);
        char *body = NULL;
        g_assert_cmpint(test_http_call("POST", u_ai,
                                       "{\"prompt\":\"Who are you?\",\"kind\":\"pack\",\"format\":\"lua\"}",
                                       NULL, &body),
                        ==, 200);
        g_assert_nonnull(strstr(body, "\"ok\":true"));
        g_assert_nonnull(strstr(body, "\"has_draft\":false"));
        g_assert_null(strstr(body, "\"error\":"));
        g_assert_nonnull(strstr(body, "Colosseum Pack Studio"));
        g_free(body);

        colo_server_free(cs);
        session_close(&s);
        profile_free(prof);
        config_free(cfg);
        mock_llm_stop(&llm);
        if (xdg_copy) {
            g_setenv("XDG_CONFIG_HOME", xdg_copy, TRUE);
        } else {
            g_unsetenv("XDG_CONFIG_HOME");
        }
        test_rm_tree(tmp);
    }
}

static void test_set_mtime_sec(const char *path, gint64 sec) {
#ifdef _WIN32
    g_autofree gunichar2 *wpath = g_utf8_to_utf16(path, -1, NULL, NULL, NULL);
    g_assert_nonnull(wpath);
    HANDLE h = CreateFileW((LPCWSTR)wpath, FILE_WRITE_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    g_assert_true(h != INVALID_HANDLE_VALUE);
    // Unix epoch (1970-01-01) to Windows FILETIME epoch (1601-01-01) in 100ns units.
    ULARGE_INTEGER ui;
    ui.QuadPart = ((ULONGLONG)sec + 11644473600ULL) * 10000000ULL;
    FILETIME ft = {.dwLowDateTime = ui.LowPart, .dwHighDateTime = ui.HighPart};
    BOOL ok = SetFileTime(h, NULL, &ft, &ft);
    CloseHandle(h);
    g_assert_true(ok);
#else
    GStatBuf st;
    g_assert_cmpint(g_stat(path, &st), ==, 0);
    struct utimbuf tb = {.actime = (time_t)sec, .modtime = (time_t)sec};
    g_assert_cmpint(g_utime(path, &tb), ==, 0);
#endif
}

static void temp_cleanup_test(void) {
    g_autofree char *root = g_dir_make_tmp("colosseum-tmpgc-test-XXXXXX", NULL);
    g_assert_nonnull(root);
    gint64 old_t = (gint64)time(NULL) - 7200;
    gint64 fresh_t = (gint64)time(NULL);

    const char *shared[] = {
        "colosseum-run",
        "colosseum-out",
        "colosseum-trash",
        "colosseum-scratch",
    };
    for (size_t i = 0; i < G_N_ELEMENTS(shared); i++) {
        g_autofree char *sd = g_build_filename(root, shared[i], NULL);
        g_assert_cmpint(g_mkdir_with_parents(sd, 0700), ==, 0);
        g_autofree char *old_f = g_build_filename(sd, "old.tmp", NULL);
        g_autofree char *new_f = g_build_filename(sd, "new.tmp", NULL);
        g_assert_true(g_file_set_contents(old_f, "old", -1, NULL));
        g_assert_true(g_file_set_contents(new_f, "new", -1, NULL));
        test_set_mtime_sec(old_f, old_t);
        test_set_mtime_sec(new_f, fresh_t);
    }

    // Dead PID browser profile (old) should be removed.
    g_autofree char *dead_br = g_build_filename(root, "colosseum-browser-999999-1", NULL);
    g_assert_cmpint(g_mkdir_with_parents(dead_br, 0700), ==, 0);
    g_autofree char *dead_br_f = g_build_filename(dead_br, "cache", NULL);
    g_assert_true(g_file_set_contents(dead_br_f, "x", -1, NULL));
    test_set_mtime_sec(dead_br_f, old_t);
    test_set_mtime_sec(dead_br, old_t);

    // Alive PID (current process) browser profile must be preserved even if old.
    int my_pid = (int)getpid();
    g_autofree char *alive_name = g_strdup_printf("colosseum-browser-%d-1", my_pid);
    g_autofree char *alive_br = g_build_filename(root, alive_name, NULL);
    g_assert_cmpint(g_mkdir_with_parents(alive_br, 0700), ==, 0);
    g_autofree char *alive_br_f = g_build_filename(alive_br, "lock", NULL);
    g_assert_true(g_file_set_contents(alive_br_f, "x", -1, NULL));
    test_set_mtime_sec(alive_br_f, old_t);
    test_set_mtime_sec(alive_br, old_t);

    // Old colo-pack-check-* dir should be removed.
    g_autofree char *old_pack = g_build_filename(root, "colo-pack-check-old", NULL);
    g_assert_cmpint(g_mkdir_with_parents(old_pack, 0700), ==, 0);
    g_autofree char *old_pack_f = g_build_filename(old_pack, "a.lua", NULL);
    g_assert_true(g_file_set_contents(old_pack_f, "return {}", -1, NULL));
    test_set_mtime_sec(old_pack_f, old_t);
    test_set_mtime_sec(old_pack, old_t);

    // Additional Colosseum temp prefixes (update, AI builder, validate).
    const char *extra_old[] = {
        "colosseum-update-old",
        "colo-aibuild-check-old",
        "colo-aibuild-ws-old",
        "colo-validate-old",
    };
    for (size_t i = 0; i < G_N_ELEMENTS(extra_old); i++) {
        g_autofree char *ed = g_build_filename(root, extra_old[i], NULL);
        g_assert_cmpint(g_mkdir_with_parents(ed, 0700), ==, 0);
        g_autofree char *ef = g_build_filename(ed, "tmp.bin", NULL);
        g_assert_true(g_file_set_contents(ef, "x", -1, NULL));
        test_set_mtime_sec(ef, old_t);
        test_set_mtime_sec(ed, old_t);
    }

    // Fresh update dir must be preserved.
    g_autofree char *fresh_upd = g_build_filename(root, "colosseum-update-fresh", NULL);
    g_assert_cmpint(g_mkdir_with_parents(fresh_upd, 0700), ==, 0);
    g_autofree char *fresh_upd_f = g_build_filename(fresh_upd, "stage.bin", NULL);
    g_assert_true(g_file_set_contents(fresh_upd_f, "new", -1, NULL));
    test_set_mtime_sec(fresh_upd_f, fresh_t);
    test_set_mtime_sec(fresh_upd, fresh_t);

    // Unrelated file must never be touched.
    g_autofree char *other = g_build_filename(root, "unrelated-app.txt", NULL);
    g_assert_true(g_file_set_contents(other, "keep", -1, NULL));
    test_set_mtime_sec(other, old_t);

    int removed = tools_cleanup_stale_temp_in_dir(root, 3600);
    g_assert_cmpint(removed, ==, 10);

    for (size_t i = 0; i < G_N_ELEMENTS(shared); i++) {
        g_autofree char *sd = g_build_filename(root, shared[i], NULL);
        g_autofree char *old_f = g_build_filename(sd, "old.tmp", NULL);
        g_autofree char *new_f = g_build_filename(sd, "new.tmp", NULL);
        g_assert_false(g_file_test(old_f, G_FILE_TEST_EXISTS));
        g_assert_true(g_file_test(new_f, G_FILE_TEST_EXISTS));
    }
    g_assert_false(g_file_test(dead_br, G_FILE_TEST_EXISTS));
    g_assert_true(g_file_test(alive_br, G_FILE_TEST_EXISTS));
    g_assert_false(g_file_test(old_pack, G_FILE_TEST_EXISTS));
    for (size_t i = 0; i < G_N_ELEMENTS(extra_old); i++) {
        g_autofree char *ed = g_build_filename(root, extra_old[i], NULL);
        g_assert_false(g_file_test(ed, G_FILE_TEST_EXISTS));
    }
    g_assert_true(g_file_test(fresh_upd, G_FILE_TEST_EXISTS));
    g_assert_true(g_file_test(other, G_FILE_TEST_EXISTS));

    test_rm_tree(root);
}

static void workspace_tmp_cleanup_test(void) {
    g_autofree char *ws = g_dir_make_tmp("colosseum-wstmp-test-XXXXXX", NULL);
    g_assert_nonnull(ws);
    gint64 old_t = (gint64)time(NULL) - 7200;
    gint64 fresh_t = (gint64)time(NULL);

    g_autofree char *tmp_dir = g_build_filename(ws, ".colosseum", "tmp", NULL);
    g_autofree char *att_dir = g_build_filename(tmp_dir, "attachments", NULL);
    g_autofree char *stale_sub = g_build_filename(tmp_dir, "stale-sub", NULL);
    g_autofree char *sketch_dir = g_build_filename(ws, ".colosseum", "sketchpad", NULL);
    g_assert_cmpint(g_mkdir_with_parents(att_dir, 0700), ==, 0);
    g_assert_cmpint(g_mkdir_with_parents(stale_sub, 0700), ==, 0);
    g_assert_cmpint(g_mkdir_with_parents(sketch_dir, 0700), ==, 0);

    g_autofree char *old_sh = g_build_filename(tmp_dir, "old.sh", NULL);
    g_autofree char *fresh_sh = g_build_filename(tmp_dir, "fresh.sh", NULL);
    g_autofree char *old_png = g_build_filename(att_dir, "old.png", NULL);
    g_autofree char *fresh_png = g_build_filename(att_dir, "fresh.png", NULL);
    g_autofree char *nested_log = g_build_filename(stale_sub, "nested.log", NULL);
    g_autofree char *note_md = g_build_filename(sketch_dir, "note.md", NULL);
    g_autofree char *proj_txt = g_build_filename(ws, "project.txt", NULL);

    g_assert_true(g_file_set_contents(old_sh, "old", -1, NULL));
    g_assert_true(g_file_set_contents(fresh_sh, "fresh", -1, NULL));
    g_assert_true(g_file_set_contents(old_png, "old", -1, NULL));
    g_assert_true(g_file_set_contents(fresh_png, "fresh", -1, NULL));
    g_assert_true(g_file_set_contents(nested_log, "old", -1, NULL));
    g_assert_true(g_file_set_contents(note_md, "keep", -1, NULL));
    g_assert_true(g_file_set_contents(proj_txt, "keep", -1, NULL));

    test_set_mtime_sec(old_sh, old_t);
    test_set_mtime_sec(fresh_sh, fresh_t);
    test_set_mtime_sec(old_png, old_t);
    test_set_mtime_sec(fresh_png, fresh_t);
    test_set_mtime_sec(nested_log, old_t);
    test_set_mtime_sec(stale_sub, old_t);
    test_set_mtime_sec(note_md, old_t);
    test_set_mtime_sec(proj_txt, old_t);

    int removed = tools_cleanup_stale_workspace_tmp_in_dir(ws, 3600);
    g_assert_cmpint(removed, ==, 3);

    g_assert_false(g_file_test(old_sh, G_FILE_TEST_EXISTS));
    g_assert_true(g_file_test(fresh_sh, G_FILE_TEST_EXISTS));
    g_assert_false(g_file_test(old_png, G_FILE_TEST_EXISTS));
    g_assert_true(g_file_test(fresh_png, G_FILE_TEST_EXISTS));
    g_assert_true(g_file_test(att_dir, G_FILE_TEST_IS_DIR));
    g_assert_false(g_file_test(nested_log, G_FILE_TEST_EXISTS));
    g_assert_false(g_file_test(stale_sub, G_FILE_TEST_EXISTS));
    g_assert_true(g_file_test(tmp_dir, G_FILE_TEST_IS_DIR));
    g_assert_true(g_file_test(note_md, G_FILE_TEST_EXISTS));
    g_assert_true(g_file_test(proj_txt, G_FILE_TEST_EXISTS));

    test_rm_tree(ws);
}

static void undo_snapshot_cleanup_test(void) {
    g_autofree char *state = g_dir_make_tmp("colosseum-undogc-test-XXXXXX", NULL);
    g_assert_nonnull(state);
    gint64 now = (gint64)time(NULL);
    gint64 old_t = now - 7200;
    gint64 mid_t = now - 60;
    gint64 new_t = now - 10;

    g_autofree char *u_t1 = g_build_filename(state, "undo", "ws1", "turn-1", NULL);
    g_autofree char *u_t2 = g_build_filename(state, "undo", "ws1", "turn-2", NULL);
    g_autofree char *u_t3 = g_build_filename(state, "undo", "ws1", "turn-3", NULL);
    g_autofree char *r_b1 = g_build_filename(state, "redo", "ws1", "batch-1", NULL);
    g_autofree char *r_ws1 = g_build_filename(state, "redo", "ws1", NULL);
    g_assert_cmpint(g_mkdir_with_parents(u_t1, 0700), ==, 0);
    g_assert_cmpint(g_mkdir_with_parents(u_t2, 0700), ==, 0);
    g_assert_cmpint(g_mkdir_with_parents(u_t3, 0700), ==, 0);
    g_assert_cmpint(g_mkdir_with_parents(r_b1, 0700), ==, 0);

    char buf64[64];
    char buf100[100];
    memset(buf64, 'a', sizeof buf64);
    memset(buf100, 'b', sizeof buf100);

    g_autofree char *f_u1 = g_build_filename(u_t1, "1.bak", NULL);
    g_autofree char *f_u2 = g_build_filename(u_t2, "1.bak", NULL);
    g_autofree char *f_u3 = g_build_filename(u_t3, "1.bak", NULL);
    g_autofree char *f_r1 = g_build_filename(r_b1, "1.bak", NULL);
    g_autofree char *f_keep = g_build_filename(state, "undo", "ws1", "keep.txt", NULL);

    g_assert_true(g_file_set_contents(f_u1, buf64, sizeof buf64, NULL));
    g_assert_true(g_file_set_contents(f_r1, buf64, sizeof buf64, NULL));
    g_assert_true(g_file_set_contents(f_u2, buf100, sizeof buf100, NULL));
    g_assert_true(g_file_set_contents(f_u3, buf100, sizeof buf100, NULL));
    g_assert_true(g_file_set_contents(f_keep, "keep", -1, NULL));

    test_set_mtime_sec(f_u1, old_t);
    test_set_mtime_sec(f_r1, old_t);
    test_set_mtime_sec(f_u2, mid_t);
    test_set_mtime_sec(f_u3, new_t);
    test_set_mtime_sec(f_keep, old_t);

    // Phase A: age TTL removes f_u1 and f_r1, prunes empty dirs, keeps recent .bak and non-.bak.
    int removed_age = undo_cleanup_stale_in_dir(state, 3600, 0);
    g_assert_cmpint(removed_age, ==, 2);
    g_assert_false(g_file_test(u_t1, G_FILE_TEST_EXISTS));
    g_assert_false(g_file_test(r_ws1, G_FILE_TEST_EXISTS));
    g_assert_true(g_file_test(f_u2, G_FILE_TEST_EXISTS));
    g_assert_true(g_file_test(f_u3, G_FILE_TEST_EXISTS));
    g_assert_true(g_file_test(f_keep, G_FILE_TEST_EXISTS));

    // Phase B: size cap evicts oldest remaining .bak (f_u2) until total <= 120 bytes.
    int removed_cap = undo_cleanup_stale_in_dir(state, 0, 120);
    g_assert_cmpint(removed_cap, ==, 1);
    g_assert_false(g_file_test(f_u2, G_FILE_TEST_EXISTS));
    g_assert_false(g_file_test(u_t2, G_FILE_TEST_EXISTS));
    g_assert_true(g_file_test(f_u3, G_FILE_TEST_EXISTS));
    g_assert_true(g_file_test(f_keep, G_FILE_TEST_EXISTS));

    test_rm_tree(state);
}

static void session_stats_persistence_test(void) {
    g_autofree char *tmp = g_dir_make_tmp("colo-stats-XXXXXX", NULL);
    g_autofree char *db_path = g_build_filename(tmp, "sessions.sqlite3", NULL);

    Session s;
    g_assert_true(session_open(&s, tmp, db_path));
    SessionStats saved = {
        .epoch = 3,
        .compactions = 2,
        .steps = 17,
        .last_prompt_tokens = 12345,
        .last_cached_tokens = 10000,
        .last_completion_tokens = 678,
        .last_reasoning_tokens = 420,
        .total_prompt_tokens = 150000,
        .total_completion_tokens = 9800,
        .total_cached_tokens = 120000,
        .total_reasoning_tokens = 4500,
    };
    g_assert_true(session_save_stats(&s, &saved));
    int sid1 = s.id;

    // Session 2 starts with independent empty stats.
    g_assert_true(session_new(&s));
    int sid2 = s.id;
    g_assert_cmpint(sid2, !=, sid1);
    SessionStats loaded2 = {0};
    g_assert_false(session_load_stats(&s, &loaded2));
    session_close(&s);

    // Reopen DB from disk and verify session 1 stats survive restart + session switch.
    g_assert_true(session_open(&s, tmp, db_path));
    g_assert_true(session_resume(&s, sid1));
    SessionStats loaded1 = {0};
    g_assert_true(session_load_stats(&s, &loaded1));
    g_assert_cmpint(loaded1.epoch, ==, 3);
    g_assert_cmpint(loaded1.compactions, ==, 2);
    g_assert_cmpint(loaded1.steps, ==, 17);
    g_assert_cmpint(loaded1.last_prompt_tokens, ==, 12345);
    g_assert_cmpint(loaded1.last_cached_tokens, ==, 10000);
    g_assert_cmpint(loaded1.last_completion_tokens, ==, 678);
    g_assert_cmpint(loaded1.last_reasoning_tokens, ==, 420);
    g_assert_cmpint(loaded1.total_prompt_tokens, ==, 150000);
    g_assert_cmpint(loaded1.total_completion_tokens, ==, 9800);
    g_assert_cmpint(loaded1.total_cached_tokens, ==, 120000);
    g_assert_cmpint(loaded1.total_reasoning_tokens, ==, 4500);

    // Agent restores persisted stats and epoch on creation and rebuild.
    ColoConfig *cfg = config_load();
    ProtocolProfile *prof = agent_default_profile(cfg);
    Agent *a = agent_new(&s, cfg, prof);
    g_assert_cmpint(a->stats.epoch, ==, 3);
    g_assert_cmpint(a->stats.steps, ==, 17);
    g_assert_cmpint(a->stats.total_prompt_tokens, ==, 150000);
    agent_rebuild_from_session(a);
    g_assert_cmpint(a->stats.epoch, ==, 3);
    g_assert_cmpint(a->stats.total_reasoning_tokens, ==, 4500);
    // Deleting session 1 cascades deletion of its session_stats row.
    g_assert_true(session_resume(&s, sid2));
    g_assert_true(session_delete(&s, sid1));
    agent_free(a);
    config_free(cfg);
    session_close(&s);
}

static void custom_pack_and_agent_prompt_hooks_test(void) {
    g_autofree char *tmp = g_dir_make_tmp("colo-prompt-hooks-XXXXXX", NULL);
    g_assert_nonnull(tmp);
    g_ptr_array_add(g_test_tmp_dirs ? g_test_tmp_dirs
                                    : (g_test_tmp_dirs = g_ptr_array_new_with_free_func(g_free)),
                    g_strdup(tmp));

    // 1. Default coding prompt remains under 15 KB and documents max n=500 caps.
    {
        ProtocolProfile *def = profile_new_default();
        g_autofree char *sys = prompt_build(def);
        g_assert_cmpuint(strlen(sys), <, 15000);
        g_assert_nonnull(strstr(sys, "max n=500"));
        g_assert_nonnull(strstr(sys, "never narrate routine steps"));
        profile_free(def);
    }

    // 2. INI pack with prompt_style/prompt_section/examples + INI agent examples override + save/reload + clone.
    g_autofree char *ini_pack_path = g_build_filename(tmp, "tracker.ini", NULL);
    const char *ini_pack_src =
        "[pack]\n"
        "name = tracker\n"
        "description = Issue tracker\n"
        "enabled = true\n"
        "instructions = Use &ticket_get for issue IDs.\n"
        "prompt_style = - Always cite ticket IDs like TRK-42.\n"
        "prompt_section = # Tracker Rules\\nPrefer terse updates.\n"
        "examples = Tracker sample:\\n&ticket_get TRK-42\\n&end\n"
        "\n"
        "[command.ticket_get]\n"
        "signature = &ticket_get <id>\n"
        "description = Fetch ticket.\n"
        "header = true\n"
        "body = false\n"
        "handler = event\n"
        "reply = ok\n";
    g_assert_true(g_file_set_contents(ini_pack_path, ini_pack_src, -1, NULL));

    g_autofree char *ini_agent_path = g_build_filename(tmp, "triage-ini.ini", NULL);
    const char *ini_agent_src =
        "[agent]\n"
        "name = triage-ini\n"
        "agent_name = TriageBot\n"
        "role = a triage specialist\n"
        "packs = core\n"
        "enable_packs = tracker\n"
        "examples = Custom agent example:\\n&ticket_get TRK-99\\n&end\n";
    g_assert_true(g_file_set_contents(ini_agent_path, ini_agent_src, -1, NULL));

    ProtocolProfile *p = profile_new_default();
    char err[256] = {0};
    g_assert_true(profile_load_pack_file(p, ini_pack_path, err, sizeof err));
    g_assert_true(profile_load_pack_file(p, ini_agent_path, err, sizeof err));
    g_assert_true(profile_set_agent(p, "triage-ini"));

    g_autofree char *ini_sys = prompt_build(p);
    g_assert_nonnull(strstr(ini_sys, "- Always cite ticket IDs like TRK-42."));
    g_assert_nonnull(strstr(ini_sys, "# Pack: tracker"));
    g_assert_nonnull(strstr(ini_sys, "# Tracker Rules"));
    g_assert_nonnull(strstr(ini_sys, "Custom agent example:"));
    g_assert_nonnull(strstr(ini_sys, "Tracker sample:"));

    // Round-trip save & reload + clone preserve prompt customization fields.
    g_autofree char *saved_ini = g_build_filename(tmp, "tracker-saved.ini", NULL);
    g_assert_true(profile_save_pack_file(p, "tracker", saved_ini, err, sizeof err));
    ProtocolProfile *p_re = profile_new_default();
    g_assert_true(profile_load_pack_file(p_re, saved_ini, err, sizeof err));
    PackInfo *re_pk = profile_find_pack(p_re, "tracker");
    g_assert_nonnull(re_pk);
    g_assert_cmpstr(re_pk->prompt_style, ==, "- Always cite ticket IDs like TRK-42.");
    g_assert_nonnull(re_pk->prompt_section);
    g_assert_nonnull(re_pk->prompt_examples);
    ProtocolProfile *p_cl = profile_clone(p_re);
    PackInfo *cl_pk = profile_find_pack(p_cl, "tracker");
    g_assert_nonnull(cl_pk);
    g_assert_cmpstr(cl_pk->prompt_style, ==, re_pk->prompt_style);
    g_assert_cmpstr(cl_pk->prompt_section, ==, re_pk->prompt_section);
    g_assert_cmpstr(cl_pk->prompt_examples, ==, re_pk->prompt_examples);
    profile_free(p_cl);
    profile_free(p_re);
    profile_free(p);

    // 3. Lua pack dynamic prompt hooks (ctx.commands/ctx.packs, nil omission, read_only write block, print capture).
    g_autofree char *lua_pack_path = g_build_filename(tmp, "dynpack.lua", NULL);
    g_autofree char *forbidden_path = g_build_filename(tmp, "should-not-exist.txt", NULL);
    g_autofree char *lua_pack_src = g_strdup_printf(
        "return {\n"
        "  name = 'dynpack',\n"
        "  enabled = true,\n"
        "  instructions = function(ctx)\n"
        "    print('debug noise must be captured')\n"
        "    local ok, werr = colo.write([[%s]], 'bad')\n"
        "    if ok ~= nil then error('write must fail in prompt hook') end\n"
        "    if not ctx.commands.dyn_ping then return nil end\n"
        "    return 'Dynamic instructions for ' .. ctx.agent .. ' (werr=' .. tostring(werr ~= nil) .. ').'\n"
        "  end,\n"
        "  prompt = {\n"
        "    style = function(ctx)\n"
        "      if ctx.packs.dynpack then return '- Dynamic style active.' end\n"
        "      return nil\n"
        "    end,\n"
        "    section = function(ctx)\n"
        "      if ctx.commands.no_such_cmd then return '# Should Omit' end\n"
        "      return '# DynSection\\nPack=' .. ctx.pack\n"
        "    end,\n"
        "    example = function(ctx)\n"
        "      return 'DynExample:\\n&dyn_ping hi\\n&end'\n"
        "    end,\n"
        "  },\n"
        "  commands = {\n"
        "    dyn_ping = {\n"
        "      signature = '&dyn_ping <x>',\n"
        "      description = 'Ping.',\n"
        "      header = true, body = false, handler = 'event', reply = 'pong',\n"
        "    },\n"
        "  },\n"
        "}\n",
        forbidden_path);
    g_assert_true(g_file_set_contents(lua_pack_path, lua_pack_src, -1, NULL));

    ProtocolProfile *lp = profile_new_default();
    g_assert_true(profile_load_pack_file(lp, lua_pack_path, err, sizeof err));
    g_autofree char *lsys = prompt_build(lp);
    g_assert_nonnull(strstr(lsys, "Dynamic instructions for coding (werr=true)."));
    g_assert_nonnull(strstr(lsys, "- Dynamic style active."));
    g_assert_nonnull(strstr(lsys, "# DynSection\nPack=dynpack"));
    g_assert_null(strstr(lsys, "# Should Omit"));
    g_assert_nonnull(strstr(lsys, "DynExample:\n&dyn_ping hi\n&end"));
    g_assert_null(strstr(lsys, "debug noise must be captured"));
    g_assert_false(g_file_test(forbidden_path, G_FILE_TEST_EXISTS));

    // When dyn_ping is disabled, dynamic instructions return nil and section header is omitted.
    g_assert_true(profile_set_command_enabled(lp, "dyn_ping", false));
    g_autofree char *lsys2 = prompt_build(lp);
    g_assert_null(strstr(lsys2, "Dynamic instructions for"));

    // 4. Lua agent build_prompt(ctx) composition + pack_sections + subagent bypass.
    g_assert_true(profile_set_command_enabled(lp, "dyn_ping", true));
    g_autofree char *lua_agent_path = g_build_filename(tmp, "composer.lua", NULL);
    const char *lua_agent_src =
        "return {\n"
        "  name = 'composer', agent = true,\n"
        "  agent_name = 'Composer', role = 'a prompt composer',\n"
        "  enable_packs = { 'dynpack' },\n"
        "  build_prompt = function(ctx)\n"
        "    assert(ctx.protocol and #ctx.protocol > 0)\n"
        "    assert(ctx.commands and #ctx.commands > 0)\n"
        "    assert(ctx.sections and #ctx.sections > 0)\n"
        "    assert(ctx.pack_sections.dynpack and string.find(ctx.pack_sections.dynpack, 'DynSection'))\n"
        "    assert(ctx.examples and #ctx.examples > 0)\n"
        "    assert(ctx.end_of_message and #ctx.end_of_message > 0)\n"
        "    assert(ctx.default_prompt and #ctx.default_prompt > 0)\n"
        "    assert(ctx.meta.agent == 'composer' and ctx.meta.packs.dynpack == true)\n"
        "    return 'COMPOSER_HEADER\\n' .. ctx.protocol .. ctx.commands .. ctx.pack_sections.dynpack .. 'COMPOSER_FOOTER'\n"
        "  end,\n"
        "}\n";
    g_assert_true(g_file_set_contents(lua_agent_path, lua_agent_src, -1, NULL));
    g_assert_true(profile_load_pack_file(lp, lua_agent_path, err, sizeof err));
    g_assert_true(profile_set_agent(lp, "composer"));
    g_autofree char *csys = prompt_build(lp);
    g_assert_true(g_str_has_prefix(csys, "COMPOSER_HEADER\n"));
    g_assert_nonnull(strstr(csys, "# DynSection"));
    g_assert_true(g_str_has_suffix(csys, "COMPOSER_FOOTER"));

    // Subagent profile bypasses parent agent's build_prompt.
    ProtocolProfile *subp = profile_clone(lp);
    subp->is_subagent = true;
    g_autofree char *ssys = prompt_build(subp);
    g_assert_null(strstr(ssys, "COMPOSER_HEADER"));
    g_assert_nonnull(strstr(ssys, "# Format & hard rules"));
    profile_free(subp);
    profile_free(lp);

    // 5. build_prompt returning nil falls back cleanly to default_prompt.
    g_autofree char *fb_agent_path = g_build_filename(tmp, "fallback.lua", NULL);
    const char *fb_agent_src =
        "return {\n"
        "  name = 'fallback', agent = true,\n"
        "  agent_name = 'FallbackBot', role = 'a fallback agent',\n"
        "  build_prompt = function(ctx) return nil end,\n"
        "}\n";
    g_assert_true(g_file_set_contents(fb_agent_path, fb_agent_src, -1, NULL));
    ProtocolProfile *fp = profile_new_default();
    g_assert_true(profile_load_pack_file(fp, fb_agent_path, err, sizeof err));
    g_assert_true(profile_set_agent(fp, "fallback"));
    g_autofree char *fsys = prompt_build(fp);
    g_assert_nonnull(strstr(fsys, "FallbackBot"));
    g_assert_nonnull(strstr(fsys, "# End of message"));
    profile_free(fp);

    // 6. Validation rejects invalid field types.
    const struct {
        const char *name;
        const char *src;
    } bad_cases[] = {
        {"bad_bp.lua", "return { name = 'bad1', build_prompt = 123 }"},
        {"bad_style.lua", "return { name = 'bad2', prompt = { style = 42 } }"},
        {"bad_instr.lua", "return { name = 'bad3', instructions = true }"},
        {"bad_prompt.lua", "return { name = 'bad4', prompt = 'oops' }"},
    };
    for (size_t i = 0; i < G_N_ELEMENTS(bad_cases); i++) {
        g_autofree char *bp = g_build_filename(tmp, bad_cases[i].name, NULL);
        g_assert_true(g_file_set_contents(bp, bad_cases[i].src, -1, NULL));
        ProtocolProfile *vp = profile_new_default();
        char verr[256] = {0};
        g_assert_false(lua_pack_validate_file(vp, bp, verr, sizeof verr));
        g_assert_cmpuint(strlen(verr), >, 0);
        profile_free(vp);
    }
}

static void web_mods_registry_and_security_test(void) {
    g_assert_true(web_mod_valid_id("my-mod"));
    g_assert_true(web_mod_valid_id("mod_01"));
    g_assert_true(web_mod_valid_id("a"));
    g_assert_false(web_mod_valid_id(""));
    g_assert_false(web_mod_valid_id("MyMod"));
    g_assert_false(web_mod_valid_id("-bad"));
    g_assert_false(web_mod_valid_id("../escape"));
    g_assert_false(web_mod_valid_id("a/b"));

    g_assert_true(web_mod_safe_rel_path("style.css"));
    g_assert_true(web_mod_safe_rel_path("assets/icon.svg"));
    g_assert_false(web_mod_safe_rel_path(""));
    g_assert_false(web_mod_safe_rel_path("/etc/passwd"));
    g_assert_false(web_mod_safe_rel_path("C:/Windows/win.ini"));
    g_assert_false(web_mod_safe_rel_path("../secret"));
    g_assert_false(web_mod_safe_rel_path("assets/../../secret"));
    g_assert_false(web_mod_safe_rel_path("assets\\icon.svg"));
    g_assert_false(web_mod_safe_rel_path("./style.css"));

    g_autofree char *tmp = g_dir_make_tmp("colo-webmods-XXXXXX", NULL);
    const char *old_xdg = g_getenv("XDG_CONFIG_HOME");
    g_autofree char *saved_xdg = old_xdg ? g_strdup(old_xdg) : NULL;
    g_setenv("XDG_CONFIG_HOME", tmp, TRUE);

    char err[256] = {0};
    g_autofree char *dir_b = NULL;
    g_assert_true(web_mods_create("zeta-mod", "Zeta Mod", "Second", NULL, NULL, &dir_b, err,
                                  sizeof err));
    g_assert_nonnull(dir_b);
    // Duplicate creation must fail.
    g_assert_false(web_mods_create("zeta-mod", "Dup", "", NULL, NULL, NULL, err, sizeof err));

    // Install a local mod with lower order.
    g_autofree char *src = g_build_filename(tmp, "src-alpha", NULL);
    g_assert_cmpint(g_mkdir_with_parents(src, 0700), ==, 0);
    g_autofree char *src_manifest = g_build_filename(src, "mod.json", NULL);
    g_autofree char *src_css = g_build_filename(src, "style.css", NULL);
    g_assert_true(g_file_set_contents(
        src_manifest,
        "{\"id\":\"alpha-mod\",\"name\":\"Alpha\",\"order\":10,\"enabled\":true,\"custom_key\":42}",
        -1, NULL));
    g_assert_true(g_file_set_contents(src_css, "body { --accent: #ff00aa; }\n", -1, NULL));

    g_autofree char *inst_id = NULL;
    g_assert_true(web_mods_install(src, &inst_id, err, sizeof err));
    g_assert_cmpstr(inst_id, ==, "alpha-mod");

    g_autoptr(GPtrArray) list = web_mods_scan();
    g_assert_cmpuint(list->len, ==, 2);
    const WebMod *m0 = list->pdata[0];
    const WebMod *m1 = list->pdata[1];
    g_assert_cmpstr(m0->id, ==, "alpha-mod");
    g_assert_cmpstr(m1->id, ==, "zeta-mod");
    g_assert_cmpuint(m0->styles->len, ==, 1); // auto-discovered style.css

    // Toggle disabled preserves custom_key.
    g_assert_true(web_mods_set_enabled("alpha-mod", false, err, sizeof err));
    WebMod *found = web_mods_find("alpha-mod");
    g_assert_nonnull(found);
    g_assert_false(found->enabled);
    web_mod_free(found);
    g_autofree char *mraw = NULL;
    g_assert_true(web_mods_read_file("alpha-mod", "mod.json", &mraw, NULL, err, sizeof err));
    g_assert_nonnull(strstr(mraw, "\"custom_key\""));
    g_assert_nonnull(strstr(mraw, "42"));

    // Invalid JSON mod.json save must be rejected; traversal must be rejected.
    g_assert_false(web_mods_save_file("alpha-mod", "mod.json", "{broken", err, sizeof err));
    g_assert_false(web_mods_save_file("alpha-mod", "../evil.js", "x", err, sizeof err));
    g_assert_null(web_mods_resolve_asset("alpha-mod", "../zeta-mod/mod.json", err, sizeof err));

    g_assert_true(web_mods_delete("alpha-mod", err, sizeof err));
    g_assert_true(web_mods_delete("zeta-mod", err, sizeof err));
    g_autoptr(GPtrArray) after = web_mods_scan();
    g_assert_cmpuint(after->len, ==, 0);

    if (saved_xdg) {
        g_setenv("XDG_CONFIG_HOME", saved_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
    test_rm_tree(tmp);
}

static long test_http_call_headers(const char *method, const char *url, const char *req_hdr,
                                   const char *body, char **out_body, char **out_hdrs) {
    CURL *c = curl_easy_init();
    if (!c) {
        return -1;
    }
    g_autoptr(GString) resp = g_string_new(NULL);
    g_autoptr(GString) rhdr = g_string_new(NULL);
    struct curl_slist *hdrs = NULL;
    if (body) {
        hdrs = curl_slist_append(hdrs, "Content-Type: application/json");
    }
    if (req_hdr) {
        hdrs = curl_slist_append(hdrs, req_hdr);
    }
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, method);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, test_curl_write);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, resp);
    curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, test_curl_write);
    curl_easy_setopt(c, CURLOPT_HEADERDATA, rhdr);
    if (hdrs) {
        curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);
    }
    if (body) {
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, body);
    }
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 10L);
    CURLcode rc = curl_easy_perform(c);
    long code = -1;
    if (rc == CURLE_OK) {
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    }
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(c);
    if (out_body) {
        *out_body = g_string_free(g_steal_pointer(&resp), FALSE);
    }
    if (out_hdrs) {
        *out_hdrs = g_string_free(g_steal_pointer(&rhdr), FALSE);
    }
    return code;
}

static void server_web_mods_http_and_static_test(void) {
    g_autofree char *tmp = g_dir_make_tmp("colo-webmod-srv-XXXXXX", NULL);
    g_autofree char *web = g_build_filename(tmp, "web", NULL);
    g_autofree char *sub = g_build_filename(web, "sub", NULL);
    g_assert_cmpint(g_mkdir_with_parents(sub, 0700), ==, 0);
    g_autofree char *extra = g_build_filename(web, "extra.json", NULL);
    g_autofree char *icon = g_build_filename(sub, "icon.svg", NULL);
    g_assert_true(g_file_set_contents(extra, "{\"hello\":true}", -1, NULL));
    g_assert_true(g_file_set_contents(icon, "<svg></svg>", -1, NULL));

    const char *old_xdg = g_getenv("XDG_CONFIG_HOME");
    g_autofree char *saved_xdg = old_xdg ? g_strdup(old_xdg) : NULL;
    g_setenv("XDG_CONFIG_HOME", tmp, TRUE);

    Session s;
    g_assert_true(session_open(&s, tmp, ":memory:"));
    ColoConfig *cfg = config_load();
    ProtocolProfile *prof = agent_default_profile(cfg);
    ColoServerConfig opts = {
        .host = "127.0.0.1", .port = 0, .api_only = false, .web_dir = web};
    char err[256] = {0};
    ColoServer *srv = colo_server_new(&s, cfg, prof, &opts, err, sizeof err);
    g_assert_nonnull(srv);
    g_assert_true(colo_server_start_async(srv));
    int port = colo_server_port(srv);
    g_assert_cmpint(port, >, 0);

    // Generalized static asset serving.
    g_autofree char *u_extra = g_strdup_printf("http://127.0.0.1:%d/extra.json", port);
    g_autofree char *r_extra = NULL;
    g_autofree char *h_extra = NULL;
    g_assert_cmpint(test_http_call_headers("GET", u_extra, NULL, NULL, &r_extra, &h_extra), ==, 200);
    g_assert_nonnull(strstr(r_extra, "\"hello\":true"));
    g_assert_nonnull(strstr(h_extra, "application/json"));
    g_assert_nonnull(strstr(h_extra, "nosniff"));

    g_autofree char *u_icon = g_strdup_printf("http://127.0.0.1:%d/sub/icon.svg", port);
    g_autofree char *r_icon = NULL;
    g_assert_cmpint(test_http_call("GET", u_icon, NULL, NULL, &r_icon), ==, 200);
    g_assert_nonnull(strstr(r_icon, "<svg>"));

    // Create mod via REST API.
    g_autofree char *u_mods = g_strdup_printf("http://127.0.0.1:%d/api/web-mods", port);
    g_autofree char *r_create = NULL;
    g_assert_cmpint(
        test_http_call("POST", u_mods,
                       "{\"id\":\"demo-mod\",\"name\":\"Demo Mod\",\"description\":\"hi\"}",
                       NULL, &r_create),
        ==, 201);
    g_assert_nonnull(strstr(r_create, "demo-mod"));

    // GET mod asset + ETag 304.
    g_autofree char *u_css = g_strdup_printf("http://127.0.0.1:%d/mods/demo-mod/style.css", port);
    g_autofree char *r_css = NULL;
    g_autofree char *h_css = NULL;
    g_assert_cmpint(test_http_call_headers("GET", u_css, NULL, NULL, &r_css, &h_css), ==, 200);
    g_assert_nonnull(strstr(h_css, "text/css"));
    const char *etag_ln = strstr(h_css, "ETag:");
    g_assert_nonnull(etag_ln);
    const char *etag_eol = strstr(etag_ln, "\r\n");
    g_autofree char *inm = g_strdup_printf("If-None-Match: %.*s",
                                           (int)(etag_eol - (etag_ln + 6)), etag_ln + 6);
    g_assert_cmpint(test_http_call_headers("GET", u_css, inm, NULL, NULL, NULL), ==, 304);

    // JS asset MIME type.
    g_autofree char *u_js = g_strdup_printf("http://127.0.0.1:%d/mods/demo-mod/mod.js", port);
    g_autofree char *h_js = NULL;
    g_assert_cmpint(test_http_call_headers("GET", u_js, NULL, NULL, NULL, &h_js), ==, 200);
    g_assert_nonnull(strstr(h_js, "application/javascript"));

    // Traversal must be rejected.
    g_autofree char *u_trav =
        g_strdup_printf("http://127.0.0.1:%d/mods/demo-mod/%%2e%%2e/%%2e%%2e/etc/passwd", port);
    g_autofree char *r_trav = NULL;
    long trav_code = test_http_call("GET", u_trav, NULL, NULL, &r_trav);
    g_assert_true(trav_code == 400 || trav_code == 404);

    // GET & PATCH mod.
    g_autofree char *u_one = g_strdup_printf("http://127.0.0.1:%d/api/web-mods/demo-mod", port);
    g_autofree char *r_one = NULL;
    g_assert_cmpint(test_http_call("GET", u_one, NULL, NULL, &r_one), ==, 200);
    g_assert_nonnull(strstr(r_one, "mod.json"));
    g_autofree char *r_patch = NULL;
    g_assert_cmpint(test_http_call("PATCH", u_one, "{\"enabled\":false}", NULL, &r_patch), ==, 200);
    g_assert_nonnull(strstr(r_patch, "\"enabled\":false"));

    // DELETE mod.
    g_autofree char *r_del = NULL;
    g_assert_cmpint(test_http_call("DELETE", u_one, NULL, NULL, &r_del), ==, 200);

    // POST /api/web-mods/ai-build must route to the AI builder handler (not /api/web-mods/<id>).
    g_autofree char *u_ai = g_strdup_printf("http://127.0.0.1:%d/api/web-mods/ai-build", port);
    g_autofree char *r_ai_empty = NULL;
    g_assert_cmpint(test_http_call("POST", u_ai, "{}", NULL, &r_ai_empty), ==, 400);
    g_assert_nonnull(strstr(r_ai_empty, "Missing 'prompt'"));
    g_autofree char *r_ai_noconn = NULL;
    g_assert_cmpint(test_http_call("POST", u_ai, "{\"prompt\":\"Add a clock\"}", NULL, &r_ai_noconn),
                    ==, 400);
    g_assert_nonnull(strstr(r_ai_noconn, "No LLM provider"));

    colo_server_stop(srv);
    colo_server_free(srv);

    // Safe mode server flag (--no-web-mods).
    ColoServerConfig opts_off = {
        .host = "127.0.0.1", .port = 0, .api_only = false, .web_dir = web, .no_web_mods = true};
    ColoServer *srv_off = colo_server_new(&s, cfg, prof, &opts_off, err, sizeof err);
    g_assert_nonnull(srv_off);
    g_assert_true(colo_server_start_async(srv_off));
    int port_off = colo_server_port(srv_off);
    g_autofree char *u_list_off = g_strdup_printf("http://127.0.0.1:%d/api/web-mods", port_off);
    g_autofree char *r_list_off = NULL;
    g_assert_cmpint(test_http_call("GET", u_list_off, NULL, NULL, &r_list_off), ==, 200);
    g_assert_nonnull(strstr(r_list_off, "\"disabled_by_flag\":true"));
    g_autofree char *u_mod_off =
        g_strdup_printf("http://127.0.0.1:%d/mods/demo-mod/mod.js", port_off);
    g_autofree char *r_mod_off = NULL;
    g_assert_cmpint(test_http_call("GET", u_mod_off, NULL, NULL, &r_mod_off), ==, 403);
    colo_server_stop(srv_off);
    colo_server_free(srv_off);

    profile_free(prof);
    config_free(cfg);
    session_close(&s);
    if (saved_xdg) {
        g_setenv("XDG_CONFIG_HOME", saved_xdg, TRUE);
    } else {
        g_unsetenv("XDG_CONFIG_HOME");
    }
    test_rm_tree(tmp);
}

static void lua_sandbox_confined_test(void) {
    g_autofree char *box = test_make_tmp("colo-luaconf-box-XXXXXX", NULL);
    g_autofree char *other = test_make_tmp("colo-luaconf-other-XXXXXX", NULL);
    g_assert_nonnull(box);
    g_assert_nonnull(other);

    g_autofree char *secret_file = g_build_filename(other, "outside.txt", NULL);
    g_assert_true(g_file_set_contents(secret_file, "TOP_SECRET", -1, NULL));
    g_autofree char *draft_file = g_build_filename(box, "draft.lua", NULL);
    g_assert_true(g_file_set_contents(draft_file, "return { greeting = 'hi-from-draft' }", -1, NULL));
    g_autofree char *escaped_secret = g_strdup(secret_file);
    for (char *p = escaped_secret; *p; p++) {
        if (*p == '\\') *p = '/';
    }

    const char *prev_env = g_getenv("COLOSSEUM_SECRET_TEST");
    g_autofree char *saved_env = g_strdup(prev_env);
    g_setenv("COLOSSEUM_SECRET_TEST", "should-be-hidden", TRUE);

    ToolContext *tc = tool_context_new(-1, box);
    tc->lua_sandbox_confined = true;
    const char *kind = NULL;

    // 1. Inside sandbox: write/read/dofile/sqlite :memory:/state_set/state_get all work.
    g_autofree char *ok_in = lua_run_tool(
        tc, "",
        "local ok, err = colo.write('sub/note.txt', 'hello-box')\n"
        "assert(ok, err)\n"
        "local data = colo.read('sub/note.txt')\n"
        "assert(data == 'hello-box')\n"
        "local d = dofile('draft.lua')\n"
        "assert(d.greeting == 'hi-from-draft')\n"
        "assert(colo.sqlite(':memory:', 'CREATE TABLE t(x INT)'))\n"
        "assert(colo.sqlite(':memory:', 'INSERT INTO t VALUES(7)'))\n"
        "local rows = colo.sqlite(':memory:', 'SELECT x FROM t')\n"
        "assert(rows and rows[1].x == 7)\n"
        "assert(colo.state_set('k', 'v'))\n"
        "assert(colo.state_get('k') == 'v')\n"
        "return 'in-ok'",
        &kind);
    if (g_strcmp0(kind, "out") != 0) {
        g_test_message("ok_in err: %s", ok_in ? ok_in : "(null)");
    }
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(ok_in, "in-ok"));
    g_autofree char *bstate = g_build_filename(box, ".builder-state", "lua.json", NULL);
    g_assert_true(g_file_test(bstate, G_FILE_TEST_IS_REGULAR));

    // 2. colo.exec is denied.
    g_autofree char *exec_r =
        lua_run_tool(tc, "", "local r = colo.exec('echo hi'); return r.ok and colo.ok('bad') or colo.err(r.output)", &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(exec_r, "builder sandbox"));

    // 3. Escaping paths are denied across read, write, exists, stat, list_dir, glob, sqlite, io.open, dofile.
    g_autofree char *esc_lua = g_strdup_printf(
        "local p = '%s'\n"
        "assert(colo.read(p) == nil)\n"
        "assert(colo.read('../outside.txt') == nil)\n"
        "assert(colo.write(p, 'x') == nil)\n"
        "assert(colo.exists(p) == false)\n"
        "local st, serr = colo.stat(p); assert(st == nil and serr ~= nil)\n"
        "assert(colo.list_dir('..') == nil)\n"
        "assert(colo.sqlite(p .. '.db', 'CREATE TABLE x(a)') == nil)\n"
        "assert(io.open(p, 'r') == nil)\n"
        "assert(not pcall(dofile, p))\n"
        "assert(colo.env('COLOSSEUM_SECRET_TEST') == nil)\n"
        "assert(colo.env('OPENAI_API_KEY') == nil)\n"
        "return 'all-denied'",
        escaped_secret);
    g_autofree char *deny_r = lua_run_tool(tc, "", esc_lua, &kind);
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(deny_r, "all-denied"));

    // 4. file= and cwd= escapes are denied.
    g_autofree char *file_arg = g_strdup_printf("file=%s", escaped_secret);
    g_autofree char *file_r = lua_run_tool(tc, file_arg, "", &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(file_r, "sandbox"));
    g_autofree char *cwd_r = lua_run_tool(tc, "cwd=..", "return 'bad'", &kind);
    g_assert_cmpstr(kind, ==, "err");
    g_assert_nonnull(strstr(cwd_r, "sandbox"));

    tool_context_free(tc);
    if (saved_env) {
        g_setenv("COLOSSEUM_SECRET_TEST", saved_env, TRUE);
    } else {
        g_unsetenv("COLOSSEUM_SECRET_TEST");
    }
}

static void audit_security_and_tools_regressions_test(void) {
    g_autofree char *tmp = test_make_tmp("colo-audit-reg-XXXXXX", NULL);
    g_assert_nonnull(tmp);
    int root_fd = workspace_open_root(tmp);
    g_assert_cmpint(root_fd, >=, 0);
    ToolContext *tc = tool_context_new(root_fd, tmp);

    // 1. do_edit preserves leading blank lines inside &search / &replace.
    const char *kind = NULL;
    g_autofree char *f = g_build_filename(tmp, "blank.txt", NULL);
    g_assert_true(g_file_set_contents(f, "alpha\nbeta\n", -1, NULL));
    Block rd = {.name = "read", .argument = "blank.txt", .body = g_string_new("")};
    g_autofree char *rout = tool_execute(tc, &rd, &kind);
    g_string_free(rd.body, true);
    g_assert_cmpstr(kind, ==, "out");
    (void)rout;
    Block ed = {.name = "edit",
                .argument = "blank.txt",
                .body = g_string_new("&search\nalpha\n&replace\n\nalpha")};
    g_autofree char *eout = tool_execute(tc, &ed, &kind);
    g_string_free(ed.body, true);
    g_assert_cmpstr(kind, ==, "out");
    (void)eout;
    g_autofree char *after = NULL;
    g_assert_true(g_file_get_contents(f, &after, NULL, NULL));
    g_assert_cmpstr(after, ==, "\nalpha\nbeta\n");

    // 2. &lua sandbox blocks os.getenv for secret env vars, os.tmpname, and io.read.
    const char *prev_key = g_getenv("OPENAI_API_KEY");
    g_autofree char *saved_key = g_strdup(prev_key);
    g_setenv("OPENAI_API_KEY", "sk-audit-secret-test", TRUE);
    g_autofree char *lout = lua_run_tool(
        tc, "",
        "assert(os.getenv('OPENAI_API_KEY') == nil, 'secret leaked')\n"
        "assert(not pcall(os.tmpname), 'tmpname allowed')\n"
        "assert(not pcall(io.read), 'io.read allowed')\n"
        "assert(io.stdin == nil and io.stdout == nil and io.stderr == nil)\n"
        "io.write('captured-io')\n"
        "return 'sandbox-ok'",
        &kind);
    if (saved_key) {
        g_setenv("OPENAI_API_KEY", saved_key, TRUE);
    } else {
        g_unsetenv("OPENAI_API_KEY");
    }
    g_assert_cmpstr(kind, ==, "out");
    g_assert_nonnull(strstr(lout, "captured-io"));
    g_assert_nonnull(strstr(lout, "sandbox-ok"));

    tool_context_free(tc);
    workspace_close_root(root_fd);
    test_rm_tree(tmp);
}

int main(int argc, char **argv) {
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    g_setenv("COLOSSEUM_NO_MODELS_DEV", "1", FALSE);
    g_test_init(&argc, &argv, NULL);
    colo_runtime_init();
    g_test_add_func("/protocol/grammar", grammar);
    g_test_add_func("/protocol/declarative-turn-control", declarative_turn_control_test);
    g_test_add_func("/protocol/dsml-markup-and-recovery", dsml_markup_and_recovery_test);
    g_test_add_func("/agent/todo-and-status-reminders", todo_and_status_reminders_test);
    g_test_add_func("/agent/memo-resume", memo_resume_test);
    g_test_add_func("/agent/critic-and-agents-md", critic_and_agents_md_test);
    g_test_add_func("/updater/sanitize-exe-path", updater_sanitize_exe_path_test);
    g_test_add_func("/optimizations/dup-end-wal-etag", dup_end_and_wal_and_etag_test);
    g_test_add_func("/protocol/finish-at-every-byte", gate);
    g_test_add_func("/protocol/composable-profiles", composable_profiles);
    g_test_add_func("/profile/prompt-pack-isolation-and-agent",
                    prompt_pack_isolation_and_agent_test);
    g_test_add_func("/protocol/sub-brief-lenient", sub_brief_lenient);
    g_test_add_func("/workspace/read", reader);
    g_test_add_func("/workspace/scratch-and-sketchpad", scratch_and_sketchpad);
    g_test_add_func("/workspace/git-exclude", workspace_git_exclude_test);
    g_test_add_func("/config/persistence", config_persistence);
    g_test_add_func("/llm/context-window-inference", context_window_inference_test);
    g_test_add_func("/llm/error-classification", llm_error_classification);
    g_test_add_func("/llm/thinking-unsupported-fallback", llm_thinking_unsupported_fallback);
    g_test_add_func("/llm/anthropic-and-google-native", llm_anthropic_and_google_native);
    g_test_add_func("/gladius/config-and-profile", gladius_config_and_profile);
    g_test_add_func("/gladius/prompt-and-errors", gladius_prompt_and_errors);
    g_test_add_func("/gladius/native-http-and-undo", gladius_native_http_and_undo);
    g_test_add_func("/tools/execution", tools_suite);
    g_test_add_func("/snapshot/undo", snapshot_and_undo);
    g_test_add_func("/snapshot/persistent-redo", persistent_redo);
    g_test_add_func("/swarm/spec", swarm_and_spec);
    g_test_add_func("/swarm/snapshots", swarm_snapshots);
    g_test_add_func("/swarm/empty-report-nudge", swarm_empty_report_nudge);
    g_test_add_func("/agent/steering-queue", steering_queue);
    g_test_add_func("/agent/compact-summary-validation", compact_summary_validation);
    g_test_add_func("/agent/compact-llm-spec", compact_llm_spec);
    g_test_add_func("/session/journal", journal);
    g_test_add_func("/session/activity", activity);
    g_test_add_func("/session/mention-display-model-split", mention_display_model_split);
    g_test_add_func("/session/delete", deletion);
    g_test_add_func("/session/ask-and-timing", ask_and_timing);
    g_test_add_func("/packs/custom-and-handlers", packs_custom_and_handlers);
    g_test_add_func("/themes/registry", themes_registry);
    g_test_add_func("/themes/custom", custom_themes_test);
    g_test_add_func("/packs/luajit-addons", luajit_pack_addons_test);
    g_test_add_func("/mcp/http-and-command", mcp_http_and_command_test);
    g_test_add_func("/workspace/switch-directory", workspace_switch_and_api);
    g_test_add_func("/server/http-api-and-web", server_http_api_and_web);
    g_test_add_func("/server/disk-web-assets", server_disk_web_assets_test);
    g_test_add_func("/agent/smart-batch-abort", smart_batch_abort_test);
    g_test_add_func("/tools/bash-no-workspace-pollution", bash_no_workspace_pollution_test);
    g_test_add_func("/tools/timer-and-grep-fixes", timer_enhancements_test);
    g_test_add_func("/updater/semver-and-mock-release", updater_semver_and_mock_release_test);
    g_test_add_func("/agent/say-vs-final", say_vs_final_test);
    g_test_add_func("/profile/agents-chat-custom-vision", agents_chat_custom_vision_test);
    g_test_add_func("/server/headless-auth-profile-events", headless_auth_profile_events_test);
    g_test_add_func("/v162/agents-activity-compact-builder",
                    v162_agents_activity_compact_builder_test);
    g_test_add_func("/v163/global-skills-and-frontmatter",
                    v163_global_skills_and_frontmatter_test);
    g_test_add_func("/v167/agent-self-modification", self_modification_test);
    g_test_add_func("/llm/effort-levels-and-downgrade", effort_levels_and_downgrade_test);
    g_test_add_func("/llm/reasoning-protocol-fallbacks", reasoning_protocol_fallbacks_test);
    g_test_add_func("/agent/queue-grouping-and-interrupts", queue_grouping_and_interrupts_test);
    g_test_add_func("/tools/lua-runtime", lua_runtime_tool_test);
    g_test_add_func("/tools/temp-cleanup", temp_cleanup_test);
    g_test_add_func("/tools/workspace-tmp-cleanup", workspace_tmp_cleanup_test);
    g_test_add_func("/snapshot/undo-cleanup", undo_snapshot_cleanup_test);
    g_test_add_func("/tools/browser-cdp", browser_cdp_test);
    g_test_add_func("/tools/browser-readiness", browser_readiness_test);
    g_test_add_func("/skills/builtin-pack-gating", builtin_skills_pack_gating_test);
    g_test_add_func("/studio/validation-and-templates", studio_validation_and_templates_test);
    g_test_add_func("/llm/models-db-live-cache", models_db_live_cache_test);
    g_test_add_func("/session1-fixes/max-tokens-browser-write", session1_fixes_test);
    g_test_add_func("/session2/resume-mid-batch-hist-subagents",
                    resume_mid_batch_and_hist_subagents_test);
    g_test_add_func("/session2/subagent-transcript-and-viewer",
                    subagent_transcript_and_viewer_test);
    g_test_add_func("/audit/leak-and-safety-regressions", leak_and_safety_regressions_test);
    g_test_add_func("/audit/batch6-regressions", audit_batch6_regressions_test);
    g_test_add_func("/server/custom-agent-support-bot-pool",
                    server_custom_agent_support_bot_pool_test);
    g_test_add_func("/llm/stream-premature-eof-retry-and-builder-reply",
                    stream_premature_eof_retry_and_ai_builder_reply_test);
    g_test_add_func("/session/stats-persistence", session_stats_persistence_test);
    g_test_add_func("/prompt/custom-pack-and-agent-hooks", custom_pack_and_agent_prompt_hooks_test);
    g_test_add_func("/web-mods/registry-and-security", web_mods_registry_and_security_test);
    g_test_add_func("/server/web-mods-http-and-static", server_web_mods_http_and_static_test);
    g_test_add_func("/lua/sandbox-confined", lua_sandbox_confined_test);
    g_test_add_func("/audit/security-and-tools-regressions",
                    audit_security_and_tools_regressions_test);
    int rc = g_test_run();
    if (g_test_tmp_dirs) {
        for (guint i = 0; i < g_test_tmp_dirs->len; i++) {
            test_rm_tree(g_test_tmp_dirs->pdata[i]);
        }
        g_ptr_array_unref(g_test_tmp_dirs);
        g_test_tmp_dirs = NULL;
    }
    return rc;
}
