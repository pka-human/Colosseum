#include "ui.h"
#include <string.h>

typedef struct {
    const char *mark;
    int color, ink, indent, turn;
    bool live;
} Style;
typedef struct {
    Style style;
    char text[];
} Row;

static int cells(gunichar c) {
    if (c == '\t') {
        return 2;
    }
    if (g_unichar_iscntrl(c)) {
        return 1;
    }
    return g_unichar_iswide(c) ? 2 : !g_unichar_iszerowidth(c);
}
static void row(GPtrArray *rows, Style style, const char *text, size_t len) {
    Row *r = g_malloc(sizeof *r + len + 1);
    r->style = style;
    memcpy(r->text, text, len);
    r->text[len] = 0;
    g_ptr_array_add(rows, r);
}
static void wrap(GPtrArray *rows, const char *s, int width, Style style) {
    width = MAX(2, width - style.indent);
    while (*s) {
        const char *p = s, *space = NULL;
        int used = 0;
        while (*p && *p != '\n') {
            int w = cells(g_utf8_get_char(p));
            if (used + w > width) {
                break;
            }
            if (*p == ' ') {
                space = p;
            }
            used += w;
            p = g_utf8_next_char(p);
        }
        if (*p && *p != '\n' && space && space > s) {
            p = space;
        }
        row(rows, style, s, p - s);
        style.mark = NULL;
        style.live = false;
        s = p + (*p == '\n' || *p == ' ');
    }
}
static void gap(GPtrArray *rows) {
    row(rows, (Style){0}, "", 0);
}
static void hit(UI *u, int x, int y, int w, Page page, int turn) {
    // Before a dialog is painted, the chat underneath is still drawn in full.
    if (u->page != CHAT && !(page == u->page && (page == THEMES || page == SESSIONS))) {
        return;
    }
    Hit h = {x, y, w, turn, page};
    g_array_append_val(u->hits, h);
    int matches[32];
    if (u->hover_y == y && u->hover_x >= x && u->hover_x < x + w && !u->selected.pressed &&
        (u->page != CHAT || (!u->notice && !palette(u, matches)))) {
        rect(&u->canvas, x, y, w, 1, BORDER);
    }
}
static void paint_row(UI *u, Row *r, int x, int y, int w) {
    Style s = r->style;
    if (s.turn) {
        hit(u, x, y, w, ACTIVITY, s.turn);
    }
    if (s.live && (u->work || u->demo_due)) {
        static const char *const spinner[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
        s.mark = spinner[u->motion ? (g_get_monotonic_time() / 80000) % G_N_ELEMENTS(spinner) : 0];
        s.ink = ACCENT;
    }
    if (s.mark) {
        label(&u->canvas, x, y, s.indent, s.ink, true, s.mark);
    }
    label(&u->canvas, x + s.indent, y, w - s.indent, s.color, false, r->text);
}
static void todo_rows(UI *u, GPtrArray *rows, int width) {
    if (!*u->todo) {
        wrap(rows, "No tasks yet.", width, (Style){.color = MUTED});
        return;
    }
    g_auto(GStrv) items = g_strsplit(u->todo, "\n", -1);
    for (char **p = items; *p; p++) {
        if (strlen(*p) < 5) {
            continue;
        }
        char state = (*p)[1];
        Style style = {.indent = 3, .color = TEXT, .ink = MUTED, .mark = "☐"};
        if (state == '~') {
            style.mark = "▣";
            style.ink = ACCENT;
        }
        if (state == 'x') {
            style.mark = "☑";
            style.ink = ADDED;
            style.color = MUTED;
        }
        wrap(rows, *p + 4, width, style);
    }
}
static void activity_rows(GPtrArray *details, GPtrArray *rows, int width);
static void status_row(GPtrArray *rows, const ChatEntry *e, int width, bool live) {
    const char *dots =
        g_str_has_suffix(e->status, "...") || g_str_has_suffix(e->status, "…") ? "" : "...";
    g_autofree char *line = e->counts ? g_strdup_printf("%s%s (%s)", e->status, dots, e->counts)
                                      : g_strconcat(e->status, dots, NULL);
    const char *mark = e->details ? "▾" : e->turn ? "▸" : "·";
    wrap(rows, line, width, (Style){mark, MUTED, e->turn ? ACCENT : MUTED, 3, e->turn, live});
    if (e->details) {
        for (guint i = 0; i < e->details->len; i++) {
            activity_rows(e->details->pdata[i], rows, width);
        }
    }
}
static void chat_rows(UI *u, GPtrArray *rows, int width) {
    for (guint i = 0; i < u->entries->len; i++) {
        ChatEntry *entry = &g_array_index(u->entries, ChatEntry, i);
        const Event *e = entry->message;
        if (e) {
            if (!strcmp(e->kind, "user")) {
                wrap(rows, e->body, width, (Style){"›", TEXT, ACCENT, 3, 0, false});
            } else if (!strcmp(e->kind, "say")) {
                wrap(rows, e->body, width, (Style){"●", TEXT, MUTED, 3, 0, false});
            } else if (!strcmp(e->kind, "partial")) {
                const char *body = strchr(e->body, ' ');
                g_autofree char *partial =
                    g_strdup_printf("%s  (incomplete)", body ? body + 1 : e->body);
                wrap(rows, partial, width, (Style){"◌", MUTED, ACCENT, 3, 0, false});
            }
        } else {
            status_row(rows, entry, width, i + 1 == u->entries->len && !u->work);
        }
        gap(rows);
    }
    if (u->work && u->status) {
        status_row(rows, &(ChatEntry){.status = u->status}, width, true);
    }
}
static int diff_color(const char *line) {
    if (*line == '+') {
        return ADDED;
    }
    if (*line == '-') {
        return REMOVED;
    }
    if (g_str_has_prefix(line, "@@") || g_str_has_prefix(line, "diff --git")) {
        return ACCENT;
    }
    return MUTED;
}
static void patch_rows(GPtrArray *rows, const char *body, int width, bool numbered) {
    g_auto(GStrv) lines = g_strsplit(body, "\n", -1);
    for (char **p = lines; *p; p++) {
        const char *line = *p;
        if (numbered) {
            const char *tab = strchr(line, '\t');
            if (tab && g_ascii_isdigit(*line)) {
                line = tab + 1;
            }
        }
        if (*line) {
            wrap(rows, line, width, (Style){.color = diff_color(line), .indent = 2});
        } else {
            gap(rows);
        }
    }
}
static void activity_rows(GPtrArray *details, GPtrArray *rows, int width) {
    guint first = rows->len;
    width -= 3;
    for (guint i = 0; i < details->len; i++) {
        Event *e = details->pdata[i];
        if (!strcmp(e->kind, "command")) {
            if (i) {
                gap(rows);
            }
            wrap(rows, e->body, width, (Style){"   ›", TEXT, ACCENT, 2, 0, false});
        } else if (!strcmp(e->kind, "out")) {
            const char *nl = strchr(e->body, '\n');
            g_autofree char *header =
                g_strndup(e->body, nl ? (size_t)(nl - e->body) : strlen(e->body));
            wrap(rows, header, width, (Style){.color = MUTED, .indent = 2});
            if (nl && (strstr(header, ".diff lines=") || strstr(header, ".patch lines="))) {
                patch_rows(rows, nl + 1, width, true);
            } else if (nl) {
                wrap(rows, nl + 1, width, (Style){.color = TEXT, .indent = 2});
            }
        } else if (!strcmp(e->kind, "diff")) {
            patch_rows(rows, e->body, width, false);
        } else {
            g_autofree char *message = g_strdup_printf("%s: %s", e->kind, e->body);
            wrap(rows, message, width, (Style){.color = REMOVED, .indent = 2});
        }
    }
    for (guint i = first; i < rows->len; i++) {
        Row *r = rows->pdata[i];
        r->style.indent += 3;
    }
}
static void timeline(UI *u, GPtrArray *rows, int x, int y, int w, int h, bool chat) {
    int max = MAX(0, (int)rows->len - h);
    if (!chat || u->page == CHAT) {
        u->max_scroll = max;
    }
    int *scroll = chat ? &u->chat_scroll : &u->scroll;
    if (chat && u->anchor_turn) {
        for (guint i = 0; i < rows->len; i++) {
            Row *r = rows->pdata[i];
            if (r->style.turn == u->anchor_turn) {
                *scroll = max - (int)i + CLAMP(u->anchor_y - y, 0, MAX(0, h - 3));
                break;
            }
        }
        u->anchor_turn = 0;
    }
    *scroll = CLAMP(*scroll, 0, max);
    int first = chat ? max - *scroll : *scroll;
    for (int i = 0; i < h && first + i < (int)rows->len; i++) {
        paint_row(u, rows->pdata[first + i], x, y + i, w);
    }
    if (max) {
        int thumb = MAX(1, h * h / (int)rows->len);
        rect(&u->canvas, x + w, y, 1, h, PANEL);
        rect(&u->canvas, x + w, y + (h - thumb) * first / max, 1, thumb, BORDER);
    }
}
static void welcome(UI *u, int x, int y, int w, int h, gint64 now, bool empty) {
    Canvas *c = &u->canvas;
    int artw = MIN(53, w * 5 / 9), arth = MIN(14, h);
    bool stacked = w < 64;
    if (stacked) {
        artw = MIN(40, w);
        arth = MIN(10, h - 5);
    }
    double target = empty && u->page == CHAT && arth >= 4 ? 1 : 0;
    // Cap the first frame after idle: a long pause mustn't skip the exit transition.
    double dt = CLAMP(now - u->art_last, 0, 50000) / 1000000.;
    u->art_last = now;
    if (!u->motion || u->page != CHAT) {
        u->art_amount = target;
    } else if (target > 0) {
        u->art_amount = MIN(target, u->art_amount + dt / .64);
    } else {
        u->art_amount = MAX(target, u->art_amount - dt / .32);
    }
    u->art_moving = u->motion && (target > 0 || u->art_amount > 0);
    if (u->art_moving) {
        u->art_angle += dt / 11.;
    }
    if (!u->art_amount) {
        u->art_angle = 0;
    }
    if (u->art_amount > 0) {
        amphitheatre(c, x + (stacked ? (w - artw) / 2 : w - artw),
                     y + (stacked ? 0 : (h - arth) / 2), artw, arth, u->art_amount, u->art_angle);
    }
    if (!empty) {
        return;
    }
    int left = x + (w >= 64 ? w / 12 : 0), top = y + MAX(0, (h - 5) / 2);
    if (stacked && arth >= 4) {
        top = y + arth;
    }
    label(c, left, top, w - 2, ACCENT, true, "Workspace ready.");
    if (top + 2 < y + h) {
        label(c, left, top + 2, w - 3, TEXT, false, "/demo   Replay a sample session");
    }
    if (top + 3 < y + h) {
        label(c, left, top + 3, w - 3, MUTED, false, "/read   Inspect a file");
    }
}
static void overlays(UI *u, int x, int base, int width, gint64 now) {
    Canvas *c = &u->canvas;
    int list[32], n = palette(u, list), w = MIN(width, 64);
    if (n) {
        if (!u->palette_opened) {
            u->palette_opened = now;
        }
        int shown = MIN(n, MIN(7, base - 4)), sel = MIN(u->selection, n - 1);
        if (u->motion) {
            double remaining = 1. - CLAMP((now - u->palette_opened) / 150000., 0., 1.);
            shown = MAX(1, shown - (int)(shown * remaining * remaining));
        }
        int start = MAX(0, sel - shown + 1), y = base - shown - 2;
        rect(c, x, y, w, shown + 2, RAISED);
        label(c, x + 2, y, w - 4, ACCENT, true, "Commands");
        for (int i = 0; i < shown; i++) {
            const Command *cmd = &commands[list[start + i]];
            bool selected = start + i == sel;
            if (selected) {
                rect(c, x, y + i + 1, w, 1, BORDER);
            }
            label(c, x + 1, y + i + 1, 1, ACCENT, true, selected ? "›" : " ");
            label(c, x + 3, y + i + 1, 11, TEXT, selected, cmd->name);
            label(c, x + 15, y + i + 1, w - 16, MUTED, false, cmd->description);
        }
        label(c, x + 2, base - 1, w - 4, MUTED, false,
              w < 44 ? "Tab complete   Enter use"
                     : "↑↓ select   Tab complete   Enter use   Esc close");
    } else {
        u->palette_opened = 0;
        if (!u->notice) {
            return;
        }
        g_autoptr(GPtrArray) lines = g_ptr_array_new_with_free_func(g_free);
        wrap(lines, u->notice, w - 4, (Style){.color = TEXT});
        int h = MIN((int)lines->len, base - 3), y = base - h - 1;
        rect(c, x, y, w, h + 1, RAISED);
        for (int i = 0; i < h; i++) {
            paint_row(u, lines->pdata[i], x + 2, y + i, w - 4);
        }
        label(c, x + 2, base - 1, w - 4, MUTED, false, "Esc close");
    }
}
static void composer(UI *u, int x, int y, int w) {
    Canvas *c = &u->canvas;
    rect(c, x, y, w, 3, PANEL);
    rect(c, x, y, 1, 3, ACCENT);
    label(c, x + 2, y + 1, 1, ACCENT, true, "›");
    if (!u->input->len) {
        label(c, x + 4, y + 1, w - 6, MUTED, false, "Message or /command");
        return;
    }
    const char *s = u->input->str, *cursor = s + u->cursor, *start = cursor;
    int before = 0;
    while (start > s) {
        const char *p = g_utf8_prev_char(start);
        if (*p == '\n' || before + cells(g_utf8_get_char(p)) > w - 7) {
            break;
        }
        before += cells(g_utf8_get_char(p));
        start = p;
    }
    const char *end = strchr(cursor, '\n');
    g_autofree char *visible = g_strndup(start, end ? (size_t)(end - start) : strlen(start));
    label(c, x + 4, y + 1, w - 5, TEXT, false, visible);
    rect(c, x + 4 + before, y + 1, 1, 1, ACCENT);
    if (*cursor && *cursor != '\n') {
        g_autofree char *ch = g_strndup(cursor, g_utf8_next_char(cursor) - cursor);
        label(c, x + 4 + before, y + 1, 2, INK, true, ch);
    }
    if (strchr(s, '\n')) {
        label(c, x + 4, y, w - 6, ACCENT, false, "Multiline input");
    }
}
static void modal(UI *u) {
    Canvas *c = &u->canvas;
    int w = MIN(u->chat_area.w, u->page == DIFF ? 94 : 72), body = w - 6;
    bool picker = u->page == SESSIONS || u->page == THEMES;
    int count = 0;
    const char *hint = "↑↓ scroll", *title = NULL;
    g_autofree char *heading = NULL;
    if (picker) {
        bool sessions = u->page == SESSIONS;
        count = sessions ? (int)u->sessions->len : theme_count;
        title = sessions ? "Workspace sessions" : "Color theme";
        hint = sessions ? "↑↓ select   Enter open   Del delete" : "↑↓ preview   Enter save";
    } else {
        if (!u->rows || u->layout_width != body) {
            g_clear_pointer(&u->rows, g_ptr_array_unref);
            u->rows = g_ptr_array_new_with_free_func(g_free);
            u->layout_width = body;
            if (u->page == TODO) {
                todo_rows(u, u->rows, body);
            }
            if (u->page == DIFF && u->diff.text) {
                patch_rows(u->rows, u->diff.text, body, false);
            }
            if (u->page == DIFF && !u->diff.text) {
                wrap(u->rows, "Loading staged changes…", body, (Style){.color = MUTED});
            }
        }
        count = u->rows->len;
        if (u->page == TODO) {
            heading = g_strdup_printf("Todo   %d/%d", u->done_count, u->todo_count);
        }
        title = heading ? heading : (u->demo_step ? "Sample patch" : "Staged changes");
    }
    if (u->pending_delete) {
        count = 2;
    }
    int room = c->h - u->chat_area.y;
    int shown = CLAMP(count, 1, room - 5), h = shown + 5;
    int x = u->chat_area.x + (u->chat_area.w - w) / 2, y = u->chat_area.y + (room - h) / 2;
    u->modal_area = (Area){x + 1, y + 1, w - 2, h - 2};
    g_array_set_size(u->hits, 0);
    rect(c, x, y, w, h, PANEL);
    int close_width = w < 44 ? 5 : 11;
    label(c, x + 3, y + 1, w - close_width - 4, ACCENT, true, title);
    label(c, x + w - close_width, y + 1, close_width - 1, MUTED, false,
          w < 44 ? "Esc" : "Esc close");
    if (u->pending_delete) {
        g_autofree char *prompt = g_strdup_printf("Delete session #%03d?", u->pending_delete);
        label(c, x + 3, y + 3, body, REMOVED, true, prompt);
        label(c, x + 3, y + 4, body, TEXT, false, "Its saved turns will be erased.");
        hint = "Y delete   Esc cancel";
    } else if (picker) {
        int first = MAX(0, u->picked - shown + 1);
        for (int i = first; i < MIN(count, first + shown); i++) {
            int line = y + 2 + i - first;
            bool selected = i == u->picked;
            if (selected) {
                rect(c, x + 1, line, w - 2, 1, RAISED);
            }
            hit(u, x + 1, line, w - 2, u->page, i);
            label(c, x + 2, line, 1, ACCENT, true, selected ? "›" : " ");
            if (u->page == THEMES) {
                label(c, x + 4, line, body - 6, TEXT, selected, themes[i].name);
                label_rgb(c, x + w - 9, line, 2, themes[i].rgb[ACCENT], true, "●");
                label_rgb(c, x + w - 7, line, 2, themes[i].rgb[ADDED], true, "●");
                label_rgb(c, x + w - 5, line, 2, themes[i].rgb[REMOVED], true, "●");
            } else {
                SessionInfo *s = u->sessions->pdata[i];
                g_autofree char *text = g_strdup_printf(
                    "#%03d %s %s", s->id, s->id == u->session->id ? "◆" : "·",
                    s->title ? s->title : (s->turns ? "Recorded session" : "Empty session"));
                label(c, x + 4, line, body - 1, TEXT, selected, text);
            }
        }
    } else {
        timeline(u, u->rows, x + 3, y + 2, body, shown, false);
    }
    label(c, x + 3, y + h - 2, body, MUTED, false, hint);
}
static void decode_title(UI *u, int x, int y, int width, gint64 now) {
    const char *p = u->title;
    int length = MIN(g_utf8_strlen(p, -1), width);
    int tick = MAX(0, (now - u->title_start) / 30000);
    int settled = u->motion ? MIN(length, tick) : length;
    if (settled == length) {
        label(&u->canvas, x, y, width, TEXT, true, p);
        return;
    }
    const char *end = g_utf8_offset_to_pointer(p, settled);
    g_autofree char *prefix = g_strndup(p, end - p);
    label(&u->canvas, x, y, width, TEXT, true, prefix);
    int used = 0;
    for (; p < end; p = g_utf8_next_char(p)) {
        used += cells(g_utf8_get_char(p));
    }
    const char alphabet[] = "AC37E59F";
    char cipher[] = {alphabet[(tick * 3) % 8], alphabet[(tick + 5) % 8], 0};
    label(&u->canvas, x + used, y, MIN(width - used, length - settled), ACCENT, false, cipher);
    u->sidebar_moving = true;
}
static void sidebar(UI *u, int x, int y, int w, int h, bool compact, gint64 now) {
    Canvas *c = &u->canvas;
    u->side_area = (Area){x, y, w, h};
    rect(c, x, y, w, h, PANEL);
    if (w < (compact ? 20 : 8)) {
        return;
    }
    int inset = compact ? 1 : 2;
    int inner = w - 2 * inset;
    int title_y = y + (compact ? 0 : 2);
    if (!compact) {
        label(c, x + inset, y + 1, inner, MUTED, false, "Conversation");
    }
    decode_title(u, x + inset, title_y, inner, now);
    int heading = title_y + (compact ? 1 : 3);
    g_autofree char *progress = g_strdup_printf("Todo  %d/%d", u->done_count, u->todo_count);
    hit(u, x, heading, compact ? 14 : w, TODO, 0);
    label(c, x + inset, heading, inner, ACCENT, true, progress);
    int first_y = heading + 2, item_x = x + inset, item_w = inner;
    if (compact) {
        first_y = heading;
        item_x += 13;
        item_w -= 13;
    } else {
        const char *track = "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━";
        label(c, x + inset, heading + 1, inner, BORDER, false, track);
        label(c, x + inset, heading + 1, inner * u->done_count / MAX(1, u->todo_count), ADDED,
              false, track);
        first_y++;
    }
    if (!u->sidebar_rows || u->sidebar_width != item_w) {
        g_clear_pointer(&u->sidebar_rows, g_ptr_array_unref);
        u->sidebar_rows = g_ptr_array_new_with_free_func(g_free);
        u->sidebar_width = item_w;
        todo_rows(u, u->sidebar_rows, item_w);
        u->active_task = 0;
        for (guint i = 0; i < u->sidebar_rows->len; i++) {
            Row *r = u->sidebar_rows->pdata[i];
            if (r->style.mark && r->style.ink == ACCENT) {
                u->active_task = i;
                break;
            }
        }
    }
    int available = MAX(0, y + h - first_y);
    int start = MAX(0, u->active_task - available + 1);
    for (int i = 0; i < available && start + i < (int)u->sidebar_rows->len; i++) {
        hit(u, item_x, first_y + i, item_w, TODO, 0);
        paint_row(u, u->sidebar_rows->pdata[start + i], item_x, first_y + i, item_w);
    }
}
void view(UI *u, gint64 now) {
    Canvas *c = &u->canvas;
    int w = c->w, h = c->h;
    u->art_moving = false;
    u->sidebar_moving = false;
    g_array_set_size(u->hits, 0);
    rect(c, 0, 0, w, h, INK);
    if (w < 28 || h < 12) {
        u->chat_area = u->side_area = u->modal_area = (Area){0};
        label(c, 0, 0, w, ACCENT, true, "Colosseum needs 28×12 cells");
        return;
    }
    int dx = MAX(1, (w - 128) / 2), width = w - 2 * dx;
    label(c, dx, 0, 15, TEXT, true, "◒  Colosseum");
    if (width >= 42) {
        label(c, dx + 14, 0, 1, BORDER, false, "/");
        label(c, dx + 17, 0, width - 32, MUTED, false, u->project);
    }
    g_autofree char *id =
        u->demo_step ? g_strdup("sample replay") : g_strdup_printf("local · #%03d", u->session->id);
    label(c, dx + width - 13, 0, 13, MUTED, false, id);
    int top = 2;
    bool empty = !u->events->len && !u->todo_count && !u->work;
    u->side_area = (Area){0};
    if (empty) {
        u->sidebar_amount = 0;
    } else {
        if (u->sidebar_amount == 0) {
            u->title_start = now;
        }
        double dt = CLAMP(now - u->art_last, 0, 50000) / 1000000.;
        u->sidebar_amount = u->motion ? MIN(1., u->sidebar_amount + dt / .32) : 1.;
        u->sidebar_moving = u->sidebar_amount < 1.;
        bool compact = width < 76 || h < 15;
        double t = u->sidebar_amount;
        int side = (compact ? width : CLAMP(width / 3, 25, 34)) * (t * t * (3 - 2 * t)) + .5;
        if (side) {
            sidebar(u, dx + width - side, top, side, compact ? 2 : h - top - 1, compact, now);
        }
        if (compact) {
            top += 3;
        } else {
            width -= side + 2;
        }
    }
    int available = h - 4 - top, chat_width = width - 3;
    u->chat_area = (Area){dx + 1, top, chat_width, available};
    welcome(u, dx, top, width, available, now, empty);
    if (!empty) {
        if (!u->chat_rows || u->chat_width != chat_width) {
            g_clear_pointer(&u->chat_rows, g_ptr_array_unref);
            u->chat_rows = g_ptr_array_new_with_free_func(g_free);
            u->chat_width = chat_width;
            chat_rows(u, u->chat_rows, chat_width);
        }
        timeline(u, u->chat_rows, dx + 1, top, chat_width, available, true);
    }
    composer(u, dx, h - 4, width);
    if (u->copied_until > now) {
        label(c, dx + 1, h - 1, width - 2, ACCENT, false, u->copy_message);
    } else if (u->demo_step) {
        g_autofree char *progress =
            g_strdup_printf("Sample  %d/%d     Esc return", u->demo_step, demo_step_count);
        label(c, dx + 1, h - 1, width - 2, ACCENT, false, progress);
    } else {
        label(c, dx + 1, h - 1, width - 2, MUTED, false,
              width < 56 ? "/ commands   Drag to copy"
                         : "/ commands     Click ▸ to inspect     Drag to copy");
    }
    if (u->page != CHAT) {
        modal(u);
    } else {
        overlays(u, dx, h - 4, width, now);
    }
    selection_paint(u);
}
