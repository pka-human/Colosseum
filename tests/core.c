#include "agent.h"
#include "arena.h"
#include "config.h"
#include "snapshot.h"
#include "tools.h"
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
    int root = open(dir, O_RDONLY | O_DIRECTORY);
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

    unlinkat(root, ".colosseum/tmp/smoke.js", 0);
    unlinkat(root, ".colosseum/sketchpad/notes.md", 0);
    unlinkat(root, ".colosseum/tmp", AT_REMOVEDIR);
    unlinkat(root, ".colosseum/sketchpad", AT_REMOVEDIR);
    unlinkat(root, ".colosseum", AT_REMOVEDIR);
    close(root);
    rmdir(dir);
}
static void config_persistence(void) {
    g_autofree char *dir = g_dir_make_tmp("colosseum-cfg-XXXXXX", NULL);
    g_assert_nonnull(dir);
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
    rmdir(dir);
}
static void tools_suite(void) {
    g_autofree char *dir = g_dir_make_tmp("colosseum-tools-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *fpath = g_build_filename(dir, "sample.txt", NULL);
    g_assert_true(g_file_set_contents(fpath, "alpha\nbeta\ngamma\n", -1, NULL));
    int root = open(dir, O_RDONLY | O_DIRECTORY);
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
    close(root);
}
static void snapshot_and_undo(void) {
    g_autofree char *dir = g_dir_make_tmp("colosseum-undo-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *f1 = g_build_filename(dir, "keep.txt", NULL);
    g_autofree char *f2 = g_build_filename(dir, "sub", "created.txt", NULL);
    g_assert_true(g_file_set_contents(f1, "original\n", -1, NULL));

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
int main(int argc, char **argv) {
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/protocol/grammar", grammar);
    g_test_add_func("/protocol/finish-at-every-byte", gate);
    g_test_add_func("/protocol/composable-profiles", composable_profiles);
    g_test_add_func("/workspace/read", reader);
    g_test_add_func("/workspace/scratch-and-sketchpad", scratch_and_sketchpad);
    g_test_add_func("/config/persistence", config_persistence);
    g_test_add_func("/tools/execution", tools_suite);
    g_test_add_func("/snapshot/undo", snapshot_and_undo);
    g_test_add_func("/swarm/spec", swarm_and_spec);
    g_test_add_func("/session/journal", journal);
    g_test_add_func("/session/activity", activity);
    g_test_add_func("/session/delete", deletion);
    g_test_add_func("/session/ask-and-timing", ask_and_timing);
    return g_test_run();
}
