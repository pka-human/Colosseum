#include "arena.h"
#include "config.h"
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
    config_free(reloaded);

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
int main(int argc, char **argv) {
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/protocol/grammar", grammar);
    g_test_add_func("/protocol/finish-at-every-byte", gate);
    g_test_add_func("/protocol/composable-profiles", composable_profiles);
    g_test_add_func("/workspace/read", reader);
    g_test_add_func("/workspace/scratch-and-sketchpad", scratch_and_sketchpad);
    g_test_add_func("/config/persistence", config_persistence);
    g_test_add_func("/tools/execution", tools_suite);
    g_test_add_func("/session/journal", journal);
    g_test_add_func("/session/activity", activity);
    g_test_add_func("/session/delete", deletion);
    g_test_add_func("/session/ask-and-timing", ask_and_timing);
    return g_test_run();
}
