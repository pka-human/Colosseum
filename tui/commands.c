#include "ui.h"
#include <string.h>

const Command commands[] = {{"/demo", "Play the workspace inspection trace", false},
                            {"/read", "Read a file or directory", true},
                            {"/plan", "Inspect the plan and checklist", false},
                            {"/log", "Return to the journal", false},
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
    u->events = session_events(u->session, 120);
    g_free(u->plan);
    u->plan = session_latest(u->session, "plan");
    g_free(u->todo);
    u->todo = session_latest(u->session, "todo");
    g_free(u->status);
    u->status = session_latest(u->session, "status");
    u->scroll = 0;
    u->dirty = true;
    u->flash = g_get_monotonic_time();
}
static void notice(UI *u, const char *s) {
    g_free(u->notice);
    u->notice = g_strdup(s);
    u->dirty = true;
}
static bool apply(UI *u, const char *s) {
    bool accepted = false;
    if (!session_apply(u->session, s, strlen(s), COMPLETE, &accepted)) {
        notice(u, u->session->error);
    }
    refresh(u);
    return accepted;
}
static const char *const trace[] = {
    ("&status Opening the workspace\n"
     "&plan Inspect the project root and keep its listing in the journal.\n"
     "&todo\n[~] Read the project root\n[ ] Record the result\n"
     "&say This trace will read the current directory. Its listing will appear under §out."),
    "&status Reading the project root\n&read .\n&end",
    "&status Recording the result\n&todo\n[x] Read the project root\n[~] Record the result",
    ("&status Trace complete\n"
     "&todo\n[x] Read the project root\n[x] Record the result\n"
     "&say The directory listing is in the journal. Use /read to inspect a file.")};
void demo_tick(UI *u, gint64 now) {
    if (!u->demo_due || now < u->demo_due) {
        return;
    }
    bool ok = apply(u, trace[u->demo_step++]);
    if (!ok || u->demo_step == (int)G_N_ELEMENTS(trace)) {
        u->demo_due = 0;
    } else {
        u->demo_due = now + 780000;
    }
}
static void reset_input(UI *u) {
    g_string_truncate(u->input, 0);
    u->cursor = 0;
    u->selection = 0;
    u->dirty = true;
}
static void change_view(UI *u, bool plan) {
    u->plan_view = plan;
    u->scroll = 0;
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
    notice(u, NULL);
    if (*s == '&') {
        change_view(u, false);
        apply(u, s);
    } else if (*s != '/') {
        change_view(u, false);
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
            change_view(u, false);
            apply(u, msg);
        } else if (!strcmp(copy, "/resume") && arg && *arg) {
            guint64 id;
            if (g_ascii_string_to_unsigned(arg, 10, 1, G_MAXINT, &id, NULL) &&
                session_resume(u->session, (int)id)) {
                u->demo_due = 0;
                change_view(u, false);
                refresh(u);
            } else {
                notice(u, "Session not found. Use /sessions to see available numbers.");
            }
        } else if (arg && *arg) {
            notice(u, "Unexpected argument. Type / to browse commands.");
        } else if (!strcmp(copy, "/demo")) {
            change_view(u, false);
            u->demo_step = 0;
            u->demo_due = g_get_monotonic_time();
        } else if (!strcmp(copy, "/plan")) {
            change_view(u, true);
        } else if (!strcmp(copy, "/log")) {
            change_view(u, false);
        } else if (!strcmp(copy, "/motion")) {
            u->motion = !u->motion;
            notice(u, u->motion ? "Motion enabled" : "Motion reduced");
        } else if (!strcmp(copy, "/sessions")) {
            u->notice = session_list(u->session);
        } else if (!strcmp(copy, "/new")) {
            if (session_new(u->session)) {
                u->demo_due = 0;
                change_view(u, false);
                refresh(u);
                u->start = g_get_monotonic_time();
            } else {
                notice(u, u->session->error);
            }
        } else if (!strcmp(copy, "/quit")) {
            u->quit = true;
        } else if (!strcmp(copy, "/help")) {
            notice(u, "Controls\n/ or Ctrl+P   Open commands\nTab   Switch journal / plan     "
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
        reset_input(u);
        notice(u, NULL);
        u->demo_due = 0;
    } else if (e.code == OT_INPUT_KEY_ENTER) {
        submit(u);
    } else if (e.code == OT_INPUT_KEY_TAB) {
        change_view(u, !u->plan_view);
    } else if (count && e.code == OT_INPUT_KEY_DOWN) {
        u->selection = (u->selection + 1) % count;
    } else if (count && e.code == OT_INPUT_KEY_UP) {
        u->selection = (u->selection + count - 1) % count;
    } else if (e.code == OT_INPUT_KEY_PAGE_UP || e.code == OT_INPUT_KEY_PAGE_DOWN) {
        int delta = MAX(1, u->canvas.h - 11);
        if ((e.code == OT_INPUT_KEY_PAGE_DOWN) != u->plan_view) {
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
