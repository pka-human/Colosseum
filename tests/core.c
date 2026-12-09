#include "agent.h"
#include "arena.h"
#include "config.h"
#include "gladius.h"
#include "llm.h"
#include "snapshot.h"
#include "tools.h"
#include <errno.h>
#include <fcntl.h>
#include <json-glib/json-glib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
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
static void composable_profiles(void) {
    // 1. Default profile: thoughts off, native &look without body, detailed truncated target.
    ProtocolProfile *def = profile_new_default();
    g_assert_cmpint(def->thoughts, ==, THOUGHTS_OFF);
    g_assert_cmpint(def->vision, ==, VISION_NATIVE);
    g_autofree char *prompt = prompt_build(def);
    g_assert_nonnull(strstr(prompt, "running in Colosseum"));
    g_assert_null(strstr(prompt, "not a chat assistant"));
    g_assert_null(strstr(prompt, "&thoughts"));
    g_assert_nonnull(strstr(prompt, "&look <path|url>"));
    g_assert_nonnull(strstr(prompt, ".colosseum/sketchpad/"));
    g_assert_nonnull(strstr(prompt, ".colosseum/tmp/"));

    const char *look_msg = "&status Inspecting UI\n&look .colosseum/tmp/shot.png detail=high\n&end\n";
    Batch *b = protocol_parse_with_profile(look_msg, strlen(look_msg), COMPLETE, def);
    g_assert_null(b->issue);
    g_assert_cmpuint(b->blocks->len, ==, 2);
    g_assert_cmpstr(((Block *)b->blocks->pdata[1])->name, ==, "look");
    g_assert_cmpstr(((Block *)b->blocks->pdata[1])->body->str, ==, "");
    batch_free(b);

    const char *thoughts_msg = "&thoughts hidden\n&read README.md\n&end\n";
    b = protocol_parse_with_profile(thoughts_msg, strlen(thoughts_msg), COMPLETE, def);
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
    g_unsetenv("TOKENHARBOR_API_KEY");
    g_unsetenv("COLOSSEUM_MODEL");
    g_unsetenv("COLOSSEUM_EFFORT");

    ColoConfig *cfg = config_load();
    g_assert_false(config_is_connected(cfg));
    config_set_base_url(cfg, "https://example.test/v1/chat/completions/");
    g_assert_cmpstr(cfg->base_url, ==, "https://example.test/v1");
    g_autofree char *chat_url = config_chat_url(cfg);
    g_autofree char *models_url = config_models_url(cfg);
    g_assert_cmpstr(chat_url, ==, "https://example.test/v1/chat/completions");
    g_assert_cmpstr(models_url, ==, "https://example.test/v1/models");

    config_set_api_key(cfg, "sk-test-123456");
    config_set_model(cfg, "demo-model:free");
    g_assert_true(config_is_connected(cfg));
    g_assert_true(config_set_effort(cfg, "high"));
    g_assert_false(config_set_effort(cfg, "invalid"));
    cfg->show_thoughts = true;
    cfg->thoughts_protocol = true;
    g_autoptr(GError) err = NULL;
    g_assert_true(config_save(cfg, &err));
    g_assert_null(err);
    config_free(cfg);

    ColoConfig *reloaded = config_load();
    g_assert_cmpstr(reloaded->base_url, ==, "https://example.test/v1");
    g_assert_cmpstr(reloaded->api_key, ==, "sk-test-123456");
    g_assert_cmpstr(reloaded->model, ==, "demo-model:free");
    g_assert_cmpstr(reloaded->effort, ==, "high");
    g_assert_true(reloaded->show_thoughts);
    g_assert_true(reloaded->thoughts_protocol);
    g_assert_cmpuint(reloaded->recent_models->len, ==, 1);
    g_assert_cmpuint(reloaded->providers->len, ==, 1);

    // Multi-provider add, switch, delete & persistence
    ProviderConfig *p2 = config_upsert_provider(reloaded, NULL, "LocalOllama",
                                                "http://localhost:11434/v1", "", "qwen2.5-coder");
    g_assert_nonnull(p2);
    g_assert_cmpuint(reloaded->providers->len, ==, 2);
    g_assert_true(config_select_provider(reloaded, p2->id));
    g_assert_cmpstr(reloaded->base_url, ==, "http://localhost:11434/v1");
    g_assert_cmpstr(reloaded->model, ==, "qwen2.5-coder");
    g_assert_true(config_save(reloaded, &err));
    config_free(reloaded);

    ColoConfig *reloaded2 = config_load();
    g_assert_cmpuint(reloaded2->providers->len, ==, 2);
    g_assert_cmpstr(reloaded2->base_url, ==, "http://localhost:11434/v1");
    g_assert_cmpstr(reloaded2->model, ==, "qwen2.5-coder");
    g_assert_true(config_delete_provider(reloaded2, "localollama"));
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
    g_assert_nonnull(strstr(e2, "1 pair applied"));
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

static void handover_validation(void) {
    ProtocolProfile *prof = profile_new_default();
    profile_set_command_enabled(prof, "handover", true);

    const char *full_handover =
        "## State\nImplement user login and session refresh.\n"
        "## Decisions\nUse HS256 JWT with short expiry.\n"
        "## Code map\nsrc/auth.c handles verification and signing.\n"
        "## Facts\nAll 12 unit tests pass on Linux gcc-13.\n"
        "## Dead ends\nOpaque cookie tokens rejected by mobile client.\n"
        "## In flight\nAdd refresh rotation test in tests/core.c.\n"
        "## Open questions\nConfirm token TTL with product team.\n";

    g_autofree char *raw_block = g_strdup_printf("&thoughts\nReady.\n&handover\n%s&end\n",
                                                full_handover);
    g_autofree char *ext1 = agent_extract_handover(raw_block, COMPLETE, prof);
    g_assert_nonnull(ext1);
    g_assert_nonnull(strstr(ext1, "src/auth.c"));

    // Truncated without &end still extracts via manual fallback.
    g_autofree char *trunc_block = g_strdup_printf("&handover\n%s", full_handover);
    g_autofree char *ext2 = agent_extract_handover(trunc_block, LENGTH, prof);
    g_assert_nonnull(ext2);
    g_assert_nonnull(strstr(ext2, "## Facts"));

    // Raw Markdown 7-section reply (§8.10 summarizer format) extracts cleanly too.
    g_autofree char *ext3 = agent_extract_handover(full_handover, COMPLETE, prof);
    g_assert_nonnull(ext3);

    g_autofree char *missing = NULL;
    int words = 0;
    g_assert_true(agent_validate_handover(ext1, 20, &missing, &words));
    g_assert_null(missing);
    g_assert_cmpint(words, >=, 40);

    const char *partial = "## State\nShort summary.\n## Facts\nBuilds ok.\n";
    g_assert_false(agent_validate_handover(partial, 5, &missing, &words));
    g_assert_nonnull(missing);
    g_assert_nonnull(strstr(missing, "Decisions"));
    g_assert_nonnull(strstr(missing, "Code map"));
    g_assert_nonnull(strstr(missing, "In flight"));

    profile_free(prof);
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
        "&thoughts\nPrepared full handover.\n"
        "&handover\n"
        "## State\nBuild feature X for user session; initial file inspected and skill loaded.\n"
        "## Decisions\nKeep plain-text & protocol with append-only epochs for high KV cache.\n"
        "## Code map\nfile note.txt read into registry; helper functions in src/agent.c.\n"
        "## Facts\nAll tests pass; verified local file note.txt exists in workspace.\n"
        "## Dead ends\nNone so far; earlier draft handover missed sections and was retried.\n"
        "## In flight\nContinue editing note.txt after re-reading it with &read.\n"
        "## Open questions\nNone pending.\n"
        "&end\n";
    const char *sep_md =
        "## State\nContinued epoch 2 handover for overflow recovery and merged facts.\n"
        "## Decisions\nStateless separate §8.10 summarizer preserves strict epoch structure.\n"
        "## Code map\nnote.txt tracked in workspace; design-review skill loaded previously.\n"
        "## Facts\nLoopback test mock confirmed previous handover included cleanly.\n"
        "## Dead ends\nSimulated context overflow and HTTP 400 Phase-1 failure handled.\n"
        "## In flight\nProceed directly with next user-requested change after reading note.txt.\n"
        "## Open questions\nNone.\n";

    MockReply r1 = {200, "&handover\n## State\nOnly state section here.\n&end\n"};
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

    // 1. Phase 1 warm-cache compaction (reply 1 missing sections -> §err handover retry -> reply 2).
    g_autofree char *sum1 = NULL;
    g_assert_true(agent_compact(a, "manual", NULL, &sum1));
    g_assert_nonnull(sum1);
    g_assert_nonnull(strstr(sum1, "LLM handover"));
    g_assert_cmpint(a->stats.epoch, ==, 2);
    g_assert_nonnull(a->last_handover);

    g_mutex_lock(&srv.lock);
    g_assert_cmpuint(srv.requests->len, ==, 2);
    const char *req1 = srv.requests->pdata[0];
    const char *req2 = srv.requests->pdata[1];
    g_mutex_unlock(&srv.lock);
    assert_strict_alternation_json(req1);
    assert_strict_alternation_json(req2);
    g_assert_nonnull(strstr(req1, "compact"));
    g_assert_nonnull(strstr(req2, "handover:"));

    // Verify new epoch §handover structure & strict role alternation in a->history.
    bool saw_handover = false;
    const char *prev_r = NULL;
    for (guint i = 0; i < a->history->len; i++) {
        const LlmMessage *m = a->history->pdata[i];
        if (prev_r && !g_str_equal(prev_r, "system")) {
            g_assert_cmpstr(prev_r, !=, m->role);
        }
        prev_r = m->role;
        if (strstr(m->content, "§handover epoch=2 reason=manual")) {
            saw_handover = true;
            g_assert_nonnull(strstr(m->content, "## A. User requests"));
            g_assert_nonnull(strstr(m->content, "## D. Agents"));
            g_assert_nonnull(strstr(m->content, "worker(role=work"));
            g_assert_nonnull(strstr(m->content, "design-review"));
            g_assert_nonnull(strstr(m->content, "## E. Workspace"));
            g_assert_nonnull(strstr(m->content, "note.txt (hash "));
            g_assert_nonnull(strstr(m->content, "## G. Handover from the previous context"));
            g_assert_nonnull(strstr(m->content, "## I. Continue"));
        }
    }
    g_assert_true(saw_handover);

    // Check compact note persisted in SQLite includes both summary header and handover body.
    g_autoptr(GPtrArray) chat = session_chat(&s, 20);
    bool saw_compact_ev = false;
    for (guint i = 0; i < chat->len; i++) {
        const Event *ev = chat->pdata[i];
        if (g_str_equal(ev->kind, "compact") && strstr(ev->body, "## State") &&
            strstr(ev->body, "LLM handover")) {
            saw_compact_ev = true;
        }
    }
    g_assert_true(saw_compact_ev);

    // 2. Spec §8.10 Separate Compact (overflow triggers stateless summarizer + Previous handover).
    g_autofree char *sum2 = NULL;
    g_assert_true(agent_compact(a, "overflow", NULL, &sum2));
    g_assert_nonnull(strstr(sum2, "separate handover"));
    g_assert_cmpint(a->stats.epoch, ==, 3);

    g_mutex_lock(&srv.lock);
    g_assert_cmpuint(srv.requests->len, ==, 3);
    const char *req3 = srv.requests->pdata[2];
    g_mutex_unlock(&srv.lock);
    g_assert_nonnull(strstr(req3, "You summarize a coding-agent session"));
    g_assert_nonnull(strstr(req3, "Previous handover"));

    // 3. Phase 1 error (HTTP 400) -> falls back to §8.10 separate compact, NOT mechanical.
    g_autofree char *sum3 = NULL;
    g_assert_true(agent_compact(a, "manual", NULL, &sum3));
    g_assert_nonnull(strstr(sum3, "separate handover"));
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

    // Gladius must force &thoughts even when cfg->thoughts_protocol is false.
    cfg->thoughts_protocol = false;
    ProtocolProfile *prof = agent_default_profile(cfg);
    g_assert_cmpint(prof->thoughts, ==, THOUGHTS_REQUIRED);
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
    g_assert_cmpint(a->profile->thoughts, ==, THOUGHTS_REQUIRED);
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
    g_assert_cmpint(a->profile->thoughts, ==, THOUGHTS_OFF);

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
        char buf[16384];
        ssize_t n = test_sock_read(cfd, buf, sizeof buf - 1);
        if (n <= 0) {
            test_sock_close(cfd);
            continue;
        }
        buf[n] = '\0';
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
                             "event: text\ndata: {\"text\":\"&thoughts\\nexploring workspace\\n&report status=done\\n"
                             "Found 0 issues in explore pass.\\n&end\\n\"}\n\n"
                             "event: done\ndata: {\"finishReason\":\"stop\"}\n\n"
                           : "event: status\ndata: {\"stage\":\"connecting\",\"message\":\"Warm browser\"}\n\n"
                             "event: session\ndata: {\"sessionId\":\"11111111-2222-3333-4444-555555555555\","
                             "\"accountId\":\"acct-1\",\"mode\":\"prepared\",\"channel\":\"a\","
                             "\"model\":\"claude-opus-4-6-thinking\",\"prepared\":true,"
                             "\"zebenchScore\":10.0}\n\n"
                             "event: reasoning\ndata: {\"text\":\"planning step\"}\n\n"
                             "event: text\ndata: {\"text\":\"&thoughts\\nchecking files\\n&ls\\n&end\\n\"}\n\n"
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
                "event: text\ndata: {\"text\":\"\\n&say RECOVERED_OK\\n&end\\n\"}\n\n"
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
                      "event: text\ndata: {\"text\":\"&thoughts\\npartial before drop\"}\n\n"
                    : (is_sub_followup
                           ? "event: text\ndata: {\"text\":\"&thoughts\\nfollow-up done\\n&report status=done\\n"
                             "Follow-up confirmed on same Arena chat.\\n&end\\n\"}\n\n"
                             "event: done\ndata: {\"finishReason\":\"stop\"}\n\n"
                           : "event: text\ndata: {\"text\":\"discarded-bid-text\"}\n\n"
                             "event: reset\ndata: {\"reason\":\"bid_skipped\"}\n\n"
                             "event: text\ndata: {\"text\":\"&thoughts\\nchecked ok\\n&status Building game\\n"
                             "&todo\\n[~] Step one\\n[ ] Step two\\n&say\\nGLADIUS_OK\\n&end\\n\"}\n\n"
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
    g_assert_false(agent_undo_gladius_prepare(a, false, &umsg1));
    g_assert_nonnull(umsg1);
    g_assert_nonnull(strstr(umsg1, "/undo force"));

    // Simulate a 1-step turn -> 1st undo succeeds remotely!
    a->gladius_last_turn_steps = 1;
    a->gladius_undone_once = false;
    g_autofree char *umsg2 = NULL;
    g_assert_true(agent_undo_gladius_prepare(a, false, &umsg2));
    g_assert_true(a->gladius_undone_once);
    g_assert_cmpint(srv.undo_posts, ==, 1);

    // 2nd consecutive undo on pinned frontier without force is blocked!
    g_autofree char *umsg3 = NULL;
    g_assert_false(agent_undo_gladius_prepare(a, false, &umsg3));
    g_assert_nonnull(strstr(umsg3, "/undo force"));

    // 2nd undo WITH force=true keeps pinned frontier and sets §undo notice!
    g_autofree char *umsg4 = NULL;
    g_assert_true(agent_undo_gladius_prepare(a, true, &umsg4));
    g_assert_cmpstr(a->gladius_session_id, ==, "11111111-2222-3333-4444-555555555555");
    g_assert_nonnull(a->gladius_pending_notice);
    g_assert_nonnull(strstr(a->gladius_pending_notice, "§undo"));

    // agent_rebuild_from_session preserves live Gladius binding & pending notice!
    agent_rebuild_from_session(a);
    g_assert_cmpstr(a->gladius_session_id, ==, "11111111-2222-3333-4444-555555555555");
    g_assert_nonnull(a->gladius_pending_notice);

    // On direct mode (not prepared/battle), 2nd undo cleanly resets Arena session!
    a->gladius_prepared = false;
    g_free(a->gladius_mode);
    a->gladius_mode = g_strdup("direct");
    a->gladius_undone_once = true;
    g_autofree char *umsg5 = NULL;
    g_assert_true(agent_undo_gladius_prepare(a, false, &umsg5));
    g_assert_null(a->gladius_session_id);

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
    cfg->api_key = g_strdup("ollama");
    cfg->model = g_strdup("gemma3:270m");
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

int main(int argc, char **argv) {
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/protocol/grammar", grammar);
    g_test_add_func("/protocol/finish-at-every-byte", gate);
    g_test_add_func("/protocol/composable-profiles", composable_profiles);
    g_test_add_func("/protocol/sub-brief-lenient", sub_brief_lenient);
    g_test_add_func("/workspace/read", reader);
    g_test_add_func("/workspace/scratch-and-sketchpad", scratch_and_sketchpad);
    g_test_add_func("/config/persistence", config_persistence);
    g_test_add_func("/llm/error-classification", llm_error_classification);
    g_test_add_func("/llm/thinking-unsupported-fallback", llm_thinking_unsupported_fallback);
    g_test_add_func("/gladius/config-and-profile", gladius_config_and_profile);
    g_test_add_func("/gladius/prompt-and-errors", gladius_prompt_and_errors);
    g_test_add_func("/gladius/native-http-and-undo", gladius_native_http_and_undo);
    g_test_add_func("/tools/execution", tools_suite);
    g_test_add_func("/snapshot/undo", snapshot_and_undo);
    g_test_add_func("/swarm/spec", swarm_and_spec);
    g_test_add_func("/swarm/snapshots", swarm_snapshots);
    g_test_add_func("/swarm/empty-report-nudge", swarm_empty_report_nudge);
    g_test_add_func("/agent/steering-queue", steering_queue);
    g_test_add_func("/agent/handover-validation", handover_validation);
    g_test_add_func("/agent/compact-llm-spec", compact_llm_spec);
    g_test_add_func("/session/journal", journal);
    g_test_add_func("/session/activity", activity);
    g_test_add_func("/session/delete", deletion);
    g_test_add_func("/session/ask-and-timing", ask_and_timing);
    return g_test_run();
}
