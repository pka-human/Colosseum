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
                            {"/exit", "Close the harness", false},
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
    int previous_question = u->question ? u->question->id : 0;
    u->question = NULL;
    g_clear_pointer(&u->events, g_ptr_array_unref);
    g_clear_pointer(&u->rows, g_ptr_array_unref);
    g_clear_pointer(&u->chat_rows, g_ptr_array_unref);
    g_clear_pointer(&u->sidebar_rows, g_ptr_array_unref);
    int conversation = u->demo_step ? -1 : u->session->id;
    bool same = u->conversation == conversation;
    g_autofree char *title =
        u->demo_step ? g_strdup("Signed webhook receiver") : session_title(u->session);
    if (!same || g_strcmp0(title, u->title)) {
        g_free(u->title);
        u->title = g_steal_pointer(&title);
        u->title_start = g_get_monotonic_time();
    }
    if (!same) {
        u->anchor_turn = 0;
        u->sidebar_amount = 0;
        u->grabbing = false;
        u->reveal_turn = 0;
    }
    u->conversation = conversation;
    u->events = u->demo_step ? demo_events(u->demo_step, false) : session_chat(u->session, 120);
    for (guint i = 0; i < u->events->len; i++) {
        Event *e = u->events->pdata[i];
        if (!strcmp(e->kind, "ask") && !e->answer) {
            u->question = e;
            break;
        }
    }
    u->ask_total = u->ask_index = 0;
    for (guint i = 0; u->question && i < u->events->len; i++) {
        Event *e = u->events->pdata[i];
        if (e->turn == u->question->turn && !strcmp(e->kind, "ask")) {
            u->ask_total++;
            if (e == u->question) {
                u->ask_index = u->ask_total;
            }
        }
    }
    if (!same || (u->question ? u->question->id : 0) != previous_question) {
        u->ask_start = g_get_monotonic_time();
        u->option = u->checked = 0;
        u->editing_answer = false;
        u->custom_cursor = 0;
        g_string_truncate(u->custom, 0);
        g_array_set_size(u->hits, 0);
    }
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
    if (u->page == CHAT && (!same || !u->demo_step)) {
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
    if (u->page != CHAT || u->selected.pressed || u->grabbing || u->input->str[0] == '/') {
        u->demo_due = now + 500000;
        return;
    }
    u->demo_step++;
    u->demo_start = now;
    gint64 hold = u->motion ? 1400000 : 580000;
    if (u->motion && (u->demo_step == 5 || u->demo_step == 6)) {
        hold = 2400000;
    }
    u->demo_due = u->demo_step < demo_step_count ? now + hold : 0;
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
    u->command_pressed = 0;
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
    u->grabbing = false;
    if (page == DIFF) {
        if (u->demo_step) {
            u->diff.text = demo_diff(u->demo_step);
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
static bool multi_question(UI *u) {
    const char *nl = strchr(u->question->body, '\n');
    return nl && nl - u->question->body >= 8 && !memcmp(nl - 8, " [multi]", 8);
}
static int option_count(UI *u) {
    int n = 0;
    for (const char *p = u->question->body; *p; p++) {
        n += *p == '\n';
    }
    return n;
}
static void answer(UI *u, bool dismiss) {
    g_auto(GStrv) lines = g_strsplit(u->question->body, "\n", -1);
    int options = g_strv_length(lines) - 1;
    g_autoptr(GString) result = g_string_new(NULL);
    if (dismiss) {
        g_string_append(result, "dismissed");
    } else {
        bool custom = u->option == options;
        if (custom && (!u->editing_answer || !u->custom->len)) {
            u->editing_answer = true;
            return;
        }
        int choices = u->checked ? u->checked : custom ? 0 : 1 << u->option;
        for (int i = 0; i < options; i++) {
            if (choices & (1 << i)) {
                char *option = lines[i + 1];
                option[strcspn(option, "|")] = 0;
                g_string_append_printf(result, "%s%s", result->len ? ", " : "", g_strstrip(option));
            }
        }
        if (custom) {
            g_string_append_printf(result, "%s%s", result->len ? ", " : "", u->custom->str);
        }
    }
    if (!session_answer(u->session, u->question->id, result->str)) {
        notice(u, u->session->error);
    }
    refresh(u);
}
static void choose_option(UI *u, int index) {
    u->option = index;
    u->editing_answer = index == option_count(u);
    if (!u->editing_answer) {
        if (multi_question(u)) {
            u->checked ^= 1 << index;
        } else {
            answer(u, false);
        }
    }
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
    if (!strcmp(s, "/quit") || !strcmp(s, "/exit") || !strcmp(s, "exit")) {
        u->quit = true;
        return;
    }
    if (!*s) {
        return;
    }
    if (u->work) {
        notice(u, "A turn is running. Your input is ready to send when it finishes.");
        return;
    }
    if (*s != '/' && !u->demo_step &&
        (!u->history->len || strcmp(s, u->history->pdata[u->history->len - 1]))) {
        if (u->history->len >= 100) {
            g_ptr_array_remove_index(u->history, 0);
        }
        g_ptr_array_add(u->history, g_strdup(s));
    }
    u->history_index = u->history->len;
    g_clear_pointer(&u->history_draft, g_free);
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
            u->demo_start = g_get_monotonic_time();
            u->chat_scroll = 0;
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
        } else if (!strcmp(copy, "/quit") || !strcmp(copy, "/exit")) {
            u->quit = true;
        } else if (!strcmp(copy, "/help")) {
            notice(u, "Controls\n/ or Ctrl+P   Open commands\nEsc   Close a dialog     "
                      "PgUp, PgDn   Scroll\nShift+Enter or Ctrl+J   New line     Enter   Send     "
                      "Esc   Dismiss "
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
static void history_move(UI *u, int delta) {
    int count = u->history->len;
    if (!count || (u->history_index == count && delta > 0)) {
        return;
    }
    if (u->history_index == count) {
        g_free(u->history_draft);
        u->history_draft = g_strdup(u->input->str);
    }
    u->history_index = CLAMP(u->history_index + delta, 0, count);
    g_string_assign(u->input, u->history_index == count ? u->history_draft
                                                        : u->history->pdata[u->history_index]);
    u->cursor = u->input->len;
    u->selection = 0;
}
static bool scroll_mouse(UI *u, ot_input_event e) {
    if (e.action == OT_INPUT_MOUSE_DOWN && e.code == 0 && u->track.h && e.x == u->track.x &&
        e.y >= u->track.y && e.y < u->track.y + u->track.h) {
        u->grabbing = true;
        u->grab_offset =
            e.y >= u->thumb_y && e.y < u->thumb_y + u->thumb_h ? e.y - u->thumb_y : u->thumb_h / 2;
    }
    if (!u->grabbing) {
        return false;
    }
    int travel = MAX(1, u->track.h - u->thumb_h),
        pos = CLAMP(e.y - u->track.y - u->grab_offset, 0, travel);
    int first = ((gint64)pos * u->max_scroll + travel / 2) / travel;
    if (u->page == CHAT) {
        u->chat_scroll = u->max_scroll - first;
    } else {
        u->scroll = first;
    }
    if (e.action == OT_INPUT_MOUSE_UP) {
        u->grabbing = false;
    }
    u->dirty = true;
    u->anchor_turn = 0;
    return true;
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
static void insert(UI *u, GString *input, size_t *cursor, const char *s, size_t len) {
    if (input->len + len > MESSAGE_LIMIT) {
        notice(u, "Input limit: 256 KiB");
        return;
    }
    g_string_insert_len(input, *cursor, s, len);
    *cursor += len;
    u->selection = 0;
}
static bool move_line(GString *input, size_t *cursor, bool down) {
    const char *here = input->str + *cursor, *start = here;
    while (start > input->str && start[-1] != '\n') {
        start--;
    }
    glong column = g_utf8_pointer_to_offset(start, here);
    if (down) {
        const char *nl = strchr(here, '\n');
        if (!nl) {
            return false;
        }
        start = nl + 1;
    } else {
        if (start == input->str) {
            return false;
        }
        start--;
        while (start > input->str && start[-1] != '\n') {
            start--;
        }
    }
    while (column > 0 && *start && *start != '\n') {
        start = g_utf8_next_char(start);
        column--;
    }
    *cursor = start - input->str;
    return true;
}
static void edit_key(UI *u, GString *input, size_t *cursor, ot_input_event e,
                     const uint8_t *payload) {
    const char *s = input->str;
    bool ctrl = e.modifiers & OT_INPUT_MOD_CTRL;
    if (ctrl && e.code == 'u') {
        g_string_truncate(input, 0);
        *cursor = 0;
        u->selection = 0;
    } else if (e.code == OT_INPUT_KEY_LEFT && *cursor) {
        *cursor = g_utf8_prev_char(s + *cursor) - s;
    } else if (e.code == OT_INPUT_KEY_RIGHT && *cursor < input->len) {
        *cursor = g_utf8_next_char(s + *cursor) - s;
    } else if (e.code == OT_INPUT_KEY_HOME) {
        *cursor = 0;
    } else if (e.code == OT_INPUT_KEY_END) {
        *cursor = input->len;
    } else if (e.code == OT_INPUT_KEY_UP || e.code == OT_INPUT_KEY_DOWN) {
        move_line(input, cursor, e.code == OT_INPUT_KEY_DOWN);
    } else if (e.code == OT_INPUT_KEY_BACKSPACE && *cursor) {
        size_t prev = g_utf8_prev_char(s + *cursor) - s;
        g_string_erase(input, prev, *cursor - prev);
        *cursor = prev;
        u->selection = 0;
    } else if (e.code == OT_INPUT_KEY_DELETE && *cursor < input->len) {
        g_string_erase(input, *cursor, g_utf8_next_char(s + *cursor) - (s + *cursor));
    } else if (!ctrl && e.text_len) {
        insert(u, input, cursor, (const char *)payload + e.text_offset, e.text_len);
    }
}
static bool live_question(UI *u) {
    return u->page == CHAT && u->question && !u->demo_step && !u->work && !u->notice &&
           u->input->str[0] != '/';
}
static void question_key(UI *u, ot_input_event e, const uint8_t *payload) {
    int custom = option_count(u);
    if (e.code == OT_INPUT_KEY_ESCAPE) {
        if (u->editing_answer) {
            u->editing_answer = false;
        } else {
            answer(u, true);
        }
    } else if (e.code == OT_INPUT_KEY_ENTER) {
        answer(u, false);
    } else if (u->editing_answer) {
        edit_key(u, u->custom, &u->custom_cursor, e, payload);
    } else if (e.code == OT_INPUT_KEY_DOWN || e.code == OT_INPUT_KEY_UP) {
        int total = custom + 1;
        u->option = (u->option + (e.code == OT_INPUT_KEY_DOWN ? 1 : total - 1)) % total;
    } else if (!e.modifiers && e.code >= '1' && e.code <= (uint32_t)('1' + custom)) {
        choose_option(u, e.code - '1');
    } else if (e.code == ' ' && multi_question(u)) {
        choose_option(u, u->option);
    } else if (e.text_len && !(e.modifiers & OT_INPUT_MOD_CTRL)) {
        u->option = custom;
        u->editing_answer = true;
        edit_key(u, u->custom, &u->custom_cursor, e, payload);
    }
}
void key_event(UI *u, ot_input_event e, const uint8_t *payload) {
    if (u->quit) {
        return;
    }
    if (e.kind == OT_INPUT_MOUSE) {
        if (e.x != u->hover_x || e.y != u->hover_y) {
            u->hover_x = e.x;
            u->hover_y = e.y;
            u->dirty = true;
        }
        int matches[32];
        int count = u->page == CHAT ? palette(u, matches) : 0;
        if (count) {
            Area a = u->command_items;
            int row = e.y - a.y;
            int item = (row >= 0 && row < a.h && e.x >= a.x && e.x < a.x + a.w)
                           ? u->command_first + row
                           : -1;
            if (e.action == OT_INPUT_MOUSE_DOWN && e.code == 0) {
                u->command_pressed = item + 1;
            }
            if (e.action == OT_INPUT_MOUSE_UP && e.code == 0) {
                if (item >= 0 && item < count && u->command_pressed == item + 1) {
                    u->selection = item;
                    submit(u);
                }
                u->command_pressed = 0;
            }
            if (e.action == OT_INPUT_MOUSE_SCROLL && e.code < 2) {
                u->selection = CLAMP(u->selection + (e.code ? 1 : -1), 0, count - 1);
            }
            u->dirty = true;
            return;
        }
        if (u->pending_delete || (u->page == CHAT && u->notice)) {
            return;
        }
        if (scroll_mouse(u, e) || selection_mouse(u, e)) {
            return;
        }
        if (e.action == OT_INPUT_MOUSE_SCROLL && e.code < 2) {
            int delta = e.code == 0 ? -3 : 3;
            Area dock = u->ask_area;
            if (live_question(u) && e.x >= dock.x && e.x < dock.x + dock.w && e.y >= dock.y &&
                e.y < dock.y + dock.h) {
                u->editing_answer = false;
                u->option = CLAMP(u->option + (e.code ? 1 : -1), 0, option_count(u));
            } else if (u->page == CHAT) {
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
                    } else if (hit.page == ASK) {
                        if (!u->question || u->work || u->demo_step) {
                            break;
                        }
                        choose_option(u, hit.turn);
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
        bool custom = live_question(u);
        GString *input = custom ? u->custom : u->input;
        if (u->paste->len + e.text_len + input->len > MESSAGE_LIMIT) {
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
                if (custom) {
                    u->editing_answer = true;
                    u->option = option_count(u);
                }
                insert(u, input, custom ? &u->custom_cursor : &u->cursor, s, to - s);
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
    } else if ((ctrl && e.code == 'p') ||
               (live_question(u) && !u->editing_answer && e.code == '/')) {
        if (u->input->len && !u->draft && *s != '/') {
            u->draft = g_strdup(s);
            u->draft_cursor = u->cursor;
        }
        reset_input(u);
        insert(u, u->input, &u->cursor, "/", 1);
    } else if ((e.code == OT_INPUT_KEY_ENTER && (e.modifiers & OT_INPUT_MOD_SHIFT)) ||
               (ctrl && e.code == 'j') || (e.raw_len == 1 && payload[e.raw_offset] == '\n')) {
        if (live_question(u)) {
            u->option = option_count(u);
            u->editing_answer = true;
            insert(u, u->custom, &u->custom_cursor, "\n", 1);
        } else {
            insert(u, u->input, &u->cursor, "\n", 1);
        }
    } else if (live_question(u) && e.code != OT_INPUT_KEY_PAGE_UP &&
               e.code != OT_INPUT_KEY_PAGE_DOWN) {
        question_key(u, e, payload);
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
    } else if (e.code == OT_INPUT_KEY_UP || e.code == OT_INPUT_KEY_DOWN) {
        int delta = e.code == OT_INPUT_KEY_UP ? -1 : 1;
        if (!move_line(u->input, &u->cursor, delta > 0)) {
            history_move(u, delta);
        }
    } else if (e.code == OT_INPUT_KEY_PAGE_UP || e.code == OT_INPUT_KEY_PAGE_DOWN) {
        int delta = MAX(1, u->canvas.h - 11);
        if ((e.code == OT_INPUT_KEY_PAGE_DOWN) == (u->page == CHAT)) {
            delta = -delta;
        }
        u->chat_scroll = CLAMP(u->chat_scroll + delta, 0, u->max_scroll);
    } else {
        edit_key(u, u->input, &u->cursor, e, payload);
    }
}
