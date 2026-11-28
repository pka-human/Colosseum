#include "ui.h"
#include <string.h>

const Command commands[] = {{"/demo", "Replay a sample coding session", false},
                            {"/read", "Read a file or directory", true},
                            {"/todo", "Open the current checklist", false},
                            {"/activity", "Inspect the latest commands and results", false},
                            {"/diff", "Review staged workspace changes", false},
                            {"/theme", "Preview and select a color theme", false},
                            {"/sessions", "Resume or delete a workspace session", false},
                            {"/resume", "Open a session by number", true},
                            {"/new", "Start an empty session", false},
                            {"/motion", "Toggle animation", false},
                            {"/help", "Show keys and protocol input", false},
                            {"/quit", "Close the harness", false},
                            {NULL, NULL, false}};
int palette(UI *u, int *matches) {
    const char *s = u->input->str;
    if (*s != '/' || strpbrk(s, " \t\n")) {
        return 0;
    }
    int n = 0;
    for (int i = 0; commands[i].name; i++) {
        if (g_str_has_prefix(commands[i].name, s)) {
            matches[n++] = i;
        }
    }
    return n;
}
void refresh(UI *u) {
    g_clear_pointer(&u->events, g_ptr_array_unref);
    g_clear_pointer(&u->rows, g_ptr_array_unref);
    g_clear_pointer(&u->chat_rows, g_ptr_array_unref);
    g_clear_pointer(&u->sidebar_rows, g_ptr_array_unref);
    int conversation = u->demo_step ? -1 : u->session->id;
    bool same = u->conversation == conversation;
    g_autofree char *title =
        u->demo_step ? g_strdup("API rate-limit default") : session_title(u->session);
    if (!same || g_strcmp0(title, u->title)) {
        g_free(u->title);
        u->title = g_steal_pointer(&title);
        u->title_start = g_get_monotonic_time();
    }
    if (!same) {
        u->anchor_turn = 0;
        u->sidebar_amount = 0;
    }
    u->conversation = conversation;
    u->events = u->demo_step ? demo_events(u->demo_step, false) : session_chat(u->session, 120);
    chat_project(u, same);
    g_free(u->todo);
    u->todo = u->demo_step ? g_strdup(demo_latest(u->demo_step, "todo"))
                           : session_latest(u->session, "todo");
    u->done_count = 0;
    u->todo_count = 0;
    for (const char *line = u->todo; line && *line;) {
        if (*line == '[') {
            u->todo_count++;
            u->done_count += g_str_has_prefix(line, "[x]");
        }
        const char *nl = strchr(line, '\n');
        line = nl ? nl + 1 : NULL;
    }
    g_clear_pointer(&u->status, g_free);
    if (u->page == CHAT) {
        u->chat_scroll = 0;
    }
    u->dirty = true;
}
static void notice(UI *u, const char *s) {
    g_free(u->notice);
    u->notice = g_strdup(s);
    u->dirty = true;
}
// The worker owns this session's database connection until joined. The renderer can
// continue to paint its last committed snapshot, accept text and handle resizes.
struct TurnWork {
    Session *session;
    GThread *thread;
    char *raw;
    Batch *batch;
    gint finished;
    bool stored, accepted;
};
static gpointer run_turn(gpointer data) {
    TurnWork *work = data;
    work->stored =
        session_apply_batch(work->session, work->raw, work->batch, COMPLETE, &work->accepted);
    g_atomic_int_set(&work->finished, 1);
    return NULL;
}
static void apply(UI *u, const char *s) {
    TurnWork *work = g_new0(TurnWork, 1);
    work->session = u->session;
    work->raw = g_strdup(s);
    work->batch = protocol_parse(s, strlen(s), COMPLETE);
    const char *status = "Processing turn";
    for (guint i = 0; i < work->batch->blocks->len; i++) {
        Block *block = work->batch->blocks->pdata[i];
        if (!strcmp(block->name, "status")) {
            status = block->argument;
        }
    }
    g_free(u->status);
    u->status = g_strdup(status);
    g_clear_pointer(&u->chat_rows, g_ptr_array_unref);
    u->work = work;
    work->thread = g_thread_new("local-turn", run_turn, work);
    u->dirty = true;
}
void demo_tick(UI *u, gint64 now) {
    if (u->work) {
        if (!g_atomic_int_get(&u->work->finished)) {
            return;
        }
        finish_work(u);
    }
    if (!u->demo_due || now < u->demo_due) {
        return;
    }
    if (u->page != CHAT || u->selected.pressed || u->selected.dragged || u->input->str[0] == '/') {
        u->demo_due = now + 500000;
        return;
    }
    u->demo_step++;
    u->demo_due = u->demo_step < demo_step_count ? now + 1350000 : 0;
    refresh(u);
}
void finish_work(UI *u) {
    TurnWork *work = u->work;
    if (!work) {
        return;
    }
    g_thread_join(work->thread);
    if (!work->stored) {
        notice(u, u->session->error);
    }
    g_free(work->raw);
    batch_free(work->batch);
    g_free(work);
    u->work = NULL;
    refresh(u);
}
static void reset_input(UI *u) {
    g_string_truncate(u->input, 0);
    u->cursor = 0;
    u->selection = 0;
    u->dirty = true;
}
static void close_command_input(UI *u) {
    reset_input(u);
    if (u->draft) {
        g_string_assign(u->input, u->draft);
        u->cursor = u->draft_cursor;
        g_clear_pointer(&u->draft, g_free);
    }
}
static void open_page(UI *u, Page page) {
    u->selected = (TextSelection){0};
    if (u->page == THEMES) {
        u->canvas.theme = u->saved_theme;
    }
    u->pending_delete = 0;
    u->picked = 0;
    g_clear_pointer(&u->sessions, g_ptr_array_unref);
    if (u->page == DIFF) {
        diff_close(&u->diff);
    }
    u->page = page;
    if (page == DIFF) {
        if (u->demo_step) {
            const char *sample = demo_latest(u->demo_step, "diff");
            u->diff.text = g_strdup(*sample ? sample : "No sample edit yet.");
        } else {
            diff_start(&u->diff, u->session->path);
        }
    } else if (page == SESSIONS) {
        u->sessions = session_list(u->session);
        for (guint i = 0; i < u->sessions->len; i++) {
            SessionInfo *s = u->sessions->pdata[i];
            if (s->id == u->session->id) {
                u->picked = i;
            }
        }
    } else if (page == THEMES) {
        u->picked = u->saved_theme;
    }
    u->scroll = 0;
    g_array_set_size(u->hits, 0);
    g_clear_pointer(&u->rows, g_ptr_array_unref);
    u->dirty = true;
}
static void leave_demo(UI *u) {
    u->demo_due = 0;
    u->demo_step = 0;
    refresh(u);
    u->chat_scroll = u->saved_scroll;
}
static void complete_command(UI *u, const Command *cmd) {
    g_string_assign(u->input, cmd->name);
    if (cmd->arg) {
        g_string_append_c(u->input, ' ');
    }
    u->cursor = u->input->len;
    u->selection = 0;
    u->dirty = true;
}
void submit(UI *u) {
    int previous_session = u->session->id;
    int matches[32], count = palette(u, matches);
    if (count) {
        const Command *cmd = &commands[matches[MIN(u->selection, count - 1)]];
        complete_command(u, cmd);
        if (cmd->arg) {
            return;
        }
    }
    const char *s = u->input->str;
    if (!*s) {
        return;
    }
    if (u->work && strcmp(s, "/quit")) {
        notice(u, "A turn is running. Your input is ready to send when it finishes.");
        return;
    }
    notice(u, NULL);
    if (u->demo_step && (*s != '/' || g_str_has_prefix(s, "/read "))) {
        notice(u, "This is a sample session. Press Esc to return to your workspace.");
        return;
    }
    if (*s == '&') {
        open_page(u, CHAT);
        apply(u, s);
    } else if (*s != '/') {
        open_page(u, CHAT);
        if (!session_note(u->session, s)) {
            notice(u, u->session->error);
        }
        refresh(u);
    } else {
        g_autofree char *copy = g_strdup(s);
        char *arg = strchr(copy, ' ');
        if (arg) {
            *arg++ = 0;
            arg = g_strstrip(arg);
        }
        if (u->demo_step &&
            (!strcmp(copy, "/sessions") || !strcmp(copy, "/new") || !strcmp(copy, "/resume"))) {
            leave_demo(u);
        }
        if (!strcmp(copy, "/read") && arg && *arg) {
            if (strpbrk(arg, "\r\n")) {
                notice(u, "/read takes a single path on one line");
                close_command_input(u);
                return;
            }
            g_autofree char *msg = g_strdup_printf("&read %s", arg);
            open_page(u, CHAT);
            apply(u, msg);
        } else if (!strcmp(copy, "/resume") && arg && *arg) {
            guint64 id;
            if (g_ascii_string_to_unsigned(arg, 10, 1, G_MAXINT, &id, NULL) &&
                session_resume(u->session, (int)id)) {
                open_page(u, CHAT);
                refresh(u);
            } else {
                notice(u, "Session not found. Use /sessions to see available numbers.");
            }
        } else if (arg && *arg) {
            notice(u, "Unexpected argument. Type / to browse commands.");
        } else if (!strcmp(copy, "/demo")) {
            open_page(u, CHAT);
            if (!u->demo_step) {
                u->saved_scroll = u->chat_scroll;
            }
            u->demo_step = 1;
            u->conversation = 0;
            u->demo_due = g_get_monotonic_time() + 1200000;
            refresh(u);
        } else if (!strcmp(copy, "/todo") || !strcmp(copy, "/plan")) {
            open_page(u, TODO);
        } else if (!strcmp(copy, "/activity")) {
            if (!toggle_activity(u, 0, -1)) {
                notice(u, "No recorded activity yet.");
            }
        } else if (!strcmp(copy, "/diff")) {
            open_page(u, DIFF);
        } else if (!strcmp(copy, "/log")) {
            open_page(u, CHAT);
        } else if (!strcmp(copy, "/theme")) {
            open_page(u, THEMES);
        } else if (!strcmp(copy, "/motion")) {
            u->motion = !u->motion;
            notice(u, u->motion ? "Motion enabled" : "Motion reduced");
        } else if (!strcmp(copy, "/sessions")) {
            open_page(u, SESSIONS);
        } else if (!strcmp(copy, "/new")) {
            if (session_new(u->session)) {
                open_page(u, CHAT);
                refresh(u);
            } else {
                notice(u, u->session->error);
            }
        } else if (!strcmp(copy, "/quit")) {
            u->quit = true;
        } else if (!strcmp(copy, "/help")) {
            notice(u, "Controls\n/ or Ctrl+P   Open commands\nEsc   Close a dialog     "
                      "PgUp, PgDn   Scroll\nCtrl+J   New line     Enter   Send     Esc   Dismiss "
                      "or stop trace\n&say Hello   Submit a protocol message\n/read \"path with "
                      "spaces\"   Read a file\nPlain text stays in the journal as a user message.");
        } else {
            notice(u, "Unknown command or missing argument. Type / to browse commands.");
        }
    }
    if (previous_session != u->session->id) {
        g_clear_pointer(&u->draft, g_free);
    }
    close_command_input(u);
}
static void pick(UI *u, int index) {
    int n = u->page == THEMES ? theme_count : (int)u->sessions->len;
    u->picked = CLAMP(index, 0, MAX(0, n - 1));
    if (u->page == THEMES) {
        u->canvas.theme = u->picked;
    }
    u->dirty = true;
}
static void modal_key(UI *u, uint32_t code) {
    if (u->pending_delete) {
        if (code == OT_INPUT_KEY_ESCAPE || code == 'n') {
            u->pending_delete = 0;
        } else if (code == 'y') {
            bool deleting_open = u->pending_delete == u->session->id;
            bool ok = session_delete(u->session, u->pending_delete);
            open_page(u, ok ? SESSIONS : CHAT);
            if (ok) {
                if (deleting_open) {
                    reset_input(u);
                }
                refresh(u);
            } else {
                notice(u, u->session->error);
            }
        }
        return;
    }
    if (code == OT_INPUT_KEY_ESCAPE) {
        open_page(u, CHAT);
        return;
    }
    int delta = 0;
    if (code == OT_INPUT_KEY_UP) {
        delta = -1;
    }
    if (code == OT_INPUT_KEY_DOWN) {
        delta = 1;
    }
    if (code == OT_INPUT_KEY_PAGE_UP) {
        delta = -MAX(1, u->canvas.h - 8);
    }
    if (code == OT_INPUT_KEY_PAGE_DOWN) {
        delta = MAX(1, u->canvas.h - 8);
    }
    if (u->page != THEMES && u->page != SESSIONS) {
        u->scroll = CLAMP(u->scroll + delta, 0, u->max_scroll);
        return;
    }
    if (delta) {
        pick(u, u->picked + delta);
        return;
    }
    if (u->page == THEMES && code == OT_INPUT_KEY_ENTER) {
        g_autoptr(GError) err = NULL;
        if (theme_save(u->picked, &err)) {
            u->saved_theme = u->picked;
        }
        open_page(u, CHAT);
        if (err) {
            notice(u, err->message);
        }
    } else if (u->page == SESSIONS && u->sessions->len) {
        SessionInfo *s = u->sessions->pdata[u->picked];
        if (code == OT_INPUT_KEY_DELETE) {
            u->pending_delete = s->id;
        }
        if (code == OT_INPUT_KEY_ENTER) {
            bool switching = s->id != u->session->id;
            bool ok = session_resume(u->session, s->id);
            open_page(u, CHAT);
            if (ok) {
                if (switching) {
                    reset_input(u);
                }
                refresh(u);
            } else {
                notice(u, u->session->error);
            }
        }
    }
}
static void insert(UI *u, const char *s, size_t len) {
    if (u->input->len + len > MESSAGE_LIMIT) {
        notice(u, "Input limit: 256 KiB");
        return;
    }
    g_string_insert_len(u->input, u->cursor, s, len);
    u->cursor += len;
    u->selection = 0;
}
void key_event(UI *u, ot_input_event e, const uint8_t *payload) {
    if (e.kind == OT_INPUT_MOUSE) {
        if (e.x != u->hover_x || e.y != u->hover_y) {
            u->hover_x = e.x;
            u->hover_y = e.y;
            u->dirty = true;
        }
        int matches[32];
        if (u->pending_delete || (u->page == CHAT && (palette(u, matches) || u->notice))) {
            return;
        }
        if (selection_mouse(u, e)) {
            return;
        }
        if (e.action == OT_INPUT_MOUSE_SCROLL && e.code < 2) {
            int delta = e.code == 0 ? -3 : 3;
            if (u->page == CHAT) {
                u->chat_scroll = CLAMP(u->chat_scroll - delta, 0, u->max_scroll);
            } else if (u->page == THEMES || u->page == SESSIONS) {
                pick(u, u->picked + delta);
            } else {
                u->scroll = CLAMP(u->scroll + delta, 0, u->max_scroll);
            }
            u->dirty = true;
        } else if (e.action == OT_INPUT_MOUSE_UP && e.code == 0) {
            for (guint i = 0; i < u->hits->len; i++) {
                Hit hit = g_array_index(u->hits, Hit, i);
                if (e.y == hit.y && e.x >= hit.x && e.x < hit.x + hit.w) {
                    if (u->page == SESSIONS || u->page == THEMES) {
                        pick(u, hit.turn);
                    } else if (hit.page == ACTIVITY) {
                        if (!toggle_activity(u, hit.turn, hit.y)) {
                            notice(u, "Activity is available when the current turn finishes.");
                        }
                    } else {
                        open_page(u, hit.page);
                    }
                    break;
                }
            }
        }
        return;
    }
    if (e.kind == OT_INPUT_PASTE) {
        u->selected = (TextSelection){0};
        if (u->page != CHAT) {
            return;
        }
        if (e.flags & OT_INPUT_PASTE_START) {
            g_byte_array_set_size(u->paste, 0);
            u->paste_too_large = false;
        }
        if (u->paste->len + e.text_len + u->input->len > MESSAGE_LIMIT) {
            u->paste_too_large = true;
        }
        if (!u->paste_too_large) {
            g_byte_array_append(u->paste, payload + e.text_offset, e.text_len);
        }
        if (e.flags & OT_INPUT_PASTE_END) {
            if (u->paste_too_large) {
                notice(u, "Paste exceeds 256 KiB; input left unchanged");
            } else if (u->paste->len) {
                g_autofree char *s = g_utf8_make_valid((const char *)u->paste->data, u->paste->len);
                char *to = s;
                for (const char *from = s; *from; from++) {
                    if (*from == '\r') {
                        *to++ = '\n';
                        if (from[1] == '\n') {
                            from++;
                        }
                    } else {
                        *to++ = *from;
                    }
                }
                *to = 0;
                insert(u, s, to - s);
            }
        }
        u->dirty = true;
        return;
    }
    if (e.kind != OT_INPUT_KEY || e.action == OT_INPUT_KEY_RELEASE) {
        return;
    }
    int matches[32], count = palette(u, matches);
    bool ctrl = e.modifiers & OT_INPUT_MOD_CTRL;
    const char *s = u->input->str;
    u->dirty = true;
    bool selected = u->selected.dragged;
    u->selected = (TextSelection){0};
    if (selected && (e.code == OT_INPUT_KEY_ESCAPE || (ctrl && e.code == 'c'))) {
        return;
    }
    if (ctrl && (e.code == 'c' || e.code == 'q')) {
        u->quit = true;
    } else if (u->page != CHAT) {
        if (!ctrl) {
            modal_key(u, e.code);
        }
    } else if (ctrl && e.code == 'p') {
        if (u->input->len && !u->draft && *s != '/') {
            u->draft = g_strdup(s);
            u->draft_cursor = u->cursor;
        }
        reset_input(u);
        insert(u, "/", 1);
    } else if (ctrl && e.code == 'u') {
        reset_input(u);
    } else if (ctrl && e.code == 'j') {
        insert(u, "\n", 1);
    } else if (e.code == OT_INPUT_KEY_ESCAPE) {
        if (!u->notice && (*s == '/' || u->draft)) {
            close_command_input(u);
        } else if (!u->notice && u->demo_step) {
            leave_demo(u);
        }
        notice(u, NULL);
    } else if (e.code == OT_INPUT_KEY_ENTER) {
        submit(u);
    } else if (e.code == OT_INPUT_KEY_TAB) {
        if (count) {
            complete_command(u, &commands[matches[MIN(u->selection, count - 1)]]);
        }
    } else if (count && e.code == OT_INPUT_KEY_DOWN) {
        u->selection = (u->selection + 1) % count;
    } else if (count && e.code == OT_INPUT_KEY_UP) {
        u->selection = (u->selection + count - 1) % count;
    } else if (e.code == OT_INPUT_KEY_PAGE_UP || e.code == OT_INPUT_KEY_PAGE_DOWN) {
        int delta = MAX(1, u->canvas.h - 11);
        if ((e.code == OT_INPUT_KEY_PAGE_DOWN) == (u->page == CHAT)) {
            delta = -delta;
        }
        u->chat_scroll = CLAMP(u->chat_scroll + delta, 0, u->max_scroll);
    } else if (e.code == OT_INPUT_KEY_LEFT && u->cursor) {
        u->cursor = g_utf8_prev_char(s + u->cursor) - s;
    } else if (e.code == OT_INPUT_KEY_RIGHT && u->cursor < u->input->len) {
        u->cursor = g_utf8_next_char(s + u->cursor) - s;
    } else if (e.code == OT_INPUT_KEY_HOME) {
        u->cursor = 0;
    } else if (e.code == OT_INPUT_KEY_END) {
        u->cursor = u->input->len;
    } else if (e.code == OT_INPUT_KEY_BACKSPACE && u->cursor) {
        size_t prev = g_utf8_prev_char(s + u->cursor) - s;
        g_string_erase(u->input, prev, u->cursor - prev);
        u->cursor = prev;
        u->selection = 0;
    } else if (e.code == OT_INPUT_KEY_DELETE && u->cursor < u->input->len) {
        g_string_erase(u->input, u->cursor, g_utf8_next_char(s + u->cursor) - (s + u->cursor));
    } else if (!ctrl && e.text_len) {
        insert(u, (const char *)payload + e.text_offset, e.text_len);
    }
}
