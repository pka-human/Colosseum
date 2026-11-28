#include "ui.h"
#include <string.h>

const Command commands[] = {{"/demo", "Play the workspace inspection trace", false},
                            {"/read", "Read a file or directory", true},
                            {"/todo", "Open the current checklist", false},
                            {"/activity", "Inspect the latest commands and results", false},
                            {"/diff", "Review staged workspace changes", false},
                            {"/log", "Return to the conversation", false},
                            {"/sessions", "List recent sessions", false},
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
    g_clear_pointer(&u->todo_rows, g_ptr_array_unref);
    u->events = session_chat(u->session, 120);
    g_free(u->todo);
    u->todo = session_latest(u->session, "todo");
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
    g_free(u->status);
    u->status = session_latest(u->session, "status");
    if (u->page == CHAT) {
        u->scroll = 0;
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
    bool stored, accepted, replay;
};
static gpointer run_turn(gpointer data) {
    TurnWork *work = data;
    work->stored =
        session_apply_batch(work->session, work->raw, work->batch, COMPLETE, &work->accepted);
    g_atomic_int_set(&work->finished, 1);
    return NULL;
}
static void apply(UI *u, const char *s, bool replay) {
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
    work->replay = replay;
    u->work = work;
    work->thread = g_thread_new("local-turn", run_turn, work);
    u->dirty = true;
}
static const char *const trace[] = {
    ("&status Opening the workspace\n"
     "&plan Inspect the project root and keep its listing in the journal.\n"
     "&todo\n[~] Read the project root\n[ ] Record the result\n"
     "&say I’ll check what’s in this workspace."),
    "&status Reading the project root\n&read .\n&end",
    "&status Recording the result\n&todo\n[x] Read the project root\n[~] Record the result",
    ("&status Trace complete\n"
     "&todo\n[x] Read the project root\n[x] Record the result\n"
     "&say The directory listing is ready. Open the read above to inspect it.")};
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
    apply(u, trace[u->demo_step++], true);
}
void finish_work(UI *u) {
    TurnWork *work = u->work;
    if (!work) {
        return;
    }
    g_thread_join(work->thread);
    if (work->replay && u->demo_due) {
        u->demo_due = work->accepted && u->demo_step < (int)G_N_ELEMENTS(trace)
                          ? g_get_monotonic_time() + 780000
                          : 0;
    }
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
void open_page(UI *u, Page page, int turn) {
    if (page == ACTIVITY && u->work) {
        notice(u, "Finishing the current turn. Open activity again in a moment.");
        return;
    }
    if (u->page == CHAT) {
        u->chat_scroll = u->scroll;
    }
    g_clear_pointer(&u->details, g_ptr_array_unref);
    if (u->page == DIFF) {
        diff_close(&u->diff);
    }
    u->page = page;
    if (page == ACTIVITY) {
        u->details = session_activity(u->session, turn);
        u->detail_turn = turn;
    } else if (page == DIFF) {
        diff_start(&u->diff, u->session->path);
    }
    u->scroll = page == CHAT ? u->chat_scroll : 0;
    g_array_set_size(u->hits, 0);
    g_clear_pointer(&u->rows, g_ptr_array_unref);
    u->dirty = true;
}
void submit(UI *u) {
    int matches[32], count = palette(u, matches);
    if (count) {
        const Command *cmd = &commands[matches[MIN(u->selection, count - 1)]];
        g_string_assign(u->input, cmd->name);
        if (cmd->arg) {
            g_string_append_c(u->input, ' ');
            u->cursor = u->input->len;
            u->dirty = true;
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
    if (*s == '&') {
        open_page(u, CHAT, 0);
        apply(u, s, false);
    } else if (*s != '/') {
        open_page(u, CHAT, 0);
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
        if (!strcmp(copy, "/read") && arg && *arg) {
            if (strpbrk(arg, "\r\n")) {
                notice(u, "/read takes a single path on one line");
                reset_input(u);
                return;
            }
            g_autofree char *msg = g_strdup_printf("&read %s", arg);
            open_page(u, CHAT, 0);
            apply(u, msg, false);
        } else if (!strcmp(copy, "/resume") && arg && *arg) {
            guint64 id;
            if (g_ascii_string_to_unsigned(arg, 10, 1, G_MAXINT, &id, NULL) &&
                session_resume(u->session, (int)id)) {
                u->demo_due = 0;
                open_page(u, CHAT, 0);
                refresh(u);
            } else {
                notice(u, "Session not found. Use /sessions to see available numbers.");
            }
        } else if (arg && *arg) {
            notice(u, "Unexpected argument. Type / to browse commands.");
        } else if (!strcmp(copy, "/demo")) {
            open_page(u, CHAT, 0);
            u->demo_step = 0;
            u->demo_due = g_get_monotonic_time();
        } else if (!strcmp(copy, "/todo") || !strcmp(copy, "/plan")) {
            open_page(u, TODO, 0);
        } else if (!strcmp(copy, "/activity")) {
            int turn = 0;
            for (guint i = u->events->len; i && !turn; i--) {
                Event *e = u->events->pdata[i - 1];
                if (!strcmp(e->kind, "out") || !strcmp(e->kind, "err")) {
                    turn = e->turn;
                }
            }
            if (turn) {
                open_page(u, ACTIVITY, turn);
            } else {
                notice(u, "No recorded activity yet.");
            }
        } else if (!strcmp(copy, "/diff")) {
            open_page(u, DIFF, 0);
        } else if (!strcmp(copy, "/log")) {
            open_page(u, CHAT, 0);
        } else if (!strcmp(copy, "/motion")) {
            u->motion = !u->motion;
            notice(u, u->motion ? "Motion enabled" : "Motion reduced");
        } else if (!strcmp(copy, "/sessions")) {
            u->notice = session_list(u->session);
        } else if (!strcmp(copy, "/new")) {
            if (session_new(u->session)) {
                u->demo_due = 0;
                open_page(u, CHAT, 0);
                refresh(u);
                u->start = g_get_monotonic_time();
            } else {
                notice(u, u->session->error);
            }
        } else if (!strcmp(copy, "/quit")) {
            u->quit = true;
        } else if (!strcmp(copy, "/help")) {
            notice(u, "Controls\n/ or Ctrl+P   Open commands\nTab   Switch chat / Todo     "
                      "PgUp, PgDn   Scroll\nCtrl+J   New line     Enter   Send     Esc   Dismiss "
                      "or stop trace\n&say Hello   Submit a protocol message\n/read \"path with "
                      "spaces\"   Read a file\nPlain text stays in the journal as a user message.");
        } else {
            notice(u, "Unknown command or missing argument. Type / to browse commands.");
        }
    }
    reset_input(u);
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
        int matches[32];
        if (palette(u, matches) || u->notice) {
            return;
        }
        if (e.action == OT_INPUT_MOUSE_SCROLL && e.code < 2) {
            int delta = e.code == 0 ? -3 : 3;
            u->scroll = CLAMP(u->scroll + (u->page == CHAT ? -delta : delta), 0, u->max_scroll);
            u->dirty = true;
        } else if (e.action == OT_INPUT_MOUSE_DOWN && e.code == 0) {
            for (guint i = 0; i < u->hits->len; i++) {
                Hit hit = g_array_index(u->hits, Hit, i);
                if (e.y == hit.y && e.x >= hit.x && e.x < hit.x + hit.w) {
                    open_page(u, hit.page, hit.turn);
                    break;
                }
            }
        }
        return;
    }
    if (e.kind == OT_INPUT_PASTE) {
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
    if (ctrl && (e.code == 'c' || e.code == 'q')) {
        u->quit = true;
    } else if (ctrl && e.code == 'p') {
        reset_input(u);
        insert(u, "/", 1);
    } else if (ctrl && e.code == 'u') {
        reset_input(u);
    } else if (ctrl && e.code == 'j') {
        insert(u, "\n", 1);
    } else if (e.code == OT_INPUT_KEY_ESCAPE) {
        bool back = !u->input->len && !u->notice && u->page != CHAT;
        reset_input(u);
        notice(u, NULL);
        if (back) {
            open_page(u, CHAT, 0);
        } else {
            u->demo_due = 0;
        }
    } else if (e.code == OT_INPUT_KEY_ENTER) {
        submit(u);
    } else if (e.code == OT_INPUT_KEY_TAB) {
        open_page(u, u->page == CHAT ? TODO : CHAT, 0);
    } else if (count && e.code == OT_INPUT_KEY_DOWN) {
        u->selection = (u->selection + 1) % count;
    } else if (count && e.code == OT_INPUT_KEY_UP) {
        u->selection = (u->selection + count - 1) % count;
    } else if (e.code == OT_INPUT_KEY_PAGE_UP || e.code == OT_INPUT_KEY_PAGE_DOWN) {
        int delta = MAX(1, u->canvas.h - 11);
        if ((e.code == OT_INPUT_KEY_PAGE_DOWN) == (u->page == CHAT)) {
            delta = -delta;
        }
        u->scroll = CLAMP(u->scroll + delta, 0, u->max_scroll);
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
