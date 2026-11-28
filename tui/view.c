#include "ui.h"
#include <string.h>

typedef struct {
    const char *mark;
    int color, ink, indent, turn;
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
        s = p + (*p == '\n' || *p == ' ');
    }
}
static void gap(GPtrArray *rows) {
    row(rows, (Style){0}, "", 0);
}
static void hit(UI *u, int x, int y, int w, Page page, int turn) {
    Hit h = {x, y, w, turn, page};
    g_array_append_val(u->hits, h);
}
static void paint_row(UI *u, Row *r, int x, int y, int w) {
    Style s = r->style;
    if (s.mark) {
        label(&u->canvas, x, y, s.indent, s.ink, true, s.mark);
    }
    label(&u->canvas, x + s.indent, y, w - s.indent, s.color, false, r->text);
    if (s.turn) {
        hit(u, x, y, w, ACTIVITY, s.turn);
    }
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
            style.ink = PURPLE;
        }
        if (state == 'x') {
            style.mark = "☑";
            style.ink = MINT;
            style.color = MUTED;
        }
        wrap(rows, *p + 4, width, style);
    }
}
static GPtrArray *preview_items(UI *u, int width) {
    if (!u->todo_rows || width != u->todo_width) {
        g_clear_pointer(&u->todo_rows, g_ptr_array_unref);
        u->todo_rows = g_ptr_array_new_with_free_func(g_free);
        u->todo_width = width;
        u->active_row = 0;
        todo_rows(u, u->todo_rows, width);
        for (guint i = 0; i < u->todo_rows->len; i++) {
            Row *r = u->todo_rows->pdata[i];
            if (r->style.ink == PURPLE) {
                u->active_row = (int)i;
                break;
            }
        }
    }
    return u->todo_rows;
}
static void chat_rows(UI *u, GPtrArray *rows, int width) {
    for (guint first = 0; first < u->events->len;) {
        Event *head = u->events->pdata[first];
        guint end = first;
        while (end < u->events->len) {
            Event *e = u->events->pdata[end];
            if (e->turn != head->turn) {
                break;
            }
            if (!strcmp(e->kind, "user")) {
                wrap(rows, e->body, width, (Style){"›", TEXT, PURPLE, 3, 0});
                gap(rows);
            } else if (!strcmp(e->kind, "say")) {
                wrap(rows, e->body, width, (Style){"●", TEXT, MUTED, 3, 0});
                gap(rows);
            } else if (!strcmp(e->kind, "partial")) {
                const char *body = strchr(e->body, ' ');
                g_autofree char *partial =
                    g_strdup_printf("%s  (incomplete)", body ? body + 1 : e->body);
                wrap(rows, partial, width, (Style){"◌", MUTED, PURPLE, 3, 0});
                gap(rows);
            }
            end++;
        }
        g_autofree char *summary = activity_summary(u->events, first, end);
        if (summary) {
            wrap(rows, summary, width, (Style){"▸", MUTED, PURPLE, 3, head->turn});
            gap(rows);
        }
        first = end;
    }
}
static int diff_color(const char *line) {
    if (*line == '+') {
        return MINT;
    }
    if (*line == '-') {
        return RED;
    }
    if (g_str_has_prefix(line, "@@") || g_str_has_prefix(line, "diff --git")) {
        return PURPLE;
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
static void activity_rows(UI *u, GPtrArray *rows, int width) {
    for (guint i = 0; i < u->details->len; i++) {
        Event *e = u->details->pdata[i];
        if (!strcmp(e->kind, "command")) {
            if (i) {
                gap(rows);
            }
            wrap(rows, e->body, width, (Style){"›", TEXT, PURPLE, 2, 0});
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
            wrap(rows, message, width, (Style){.color = RED, .indent = 2});
        }
    }
}
static void timeline(UI *u, int x, int y, int w, int h) {
    if (!u->rows || u->layout_width != w) {
        g_clear_pointer(&u->rows, g_ptr_array_unref);
        u->rows = g_ptr_array_new_with_free_func(g_free);
        u->layout_width = w;
        switch (u->page) {
        case CHAT:
            chat_rows(u, u->rows, w);
            break;
        case TODO:
            todo_rows(u, u->rows, w);
            break;
        case ACTIVITY:
            activity_rows(u, u->rows, w);
            break;
        case DIFF:
            if (u->diff.text) {
                patch_rows(u->rows, u->diff.text, w, false);
            }
            break;
        }
    }
    u->max_scroll = MAX(0, (int)u->rows->len - h);
    u->scroll = CLAMP(u->scroll, 0, u->max_scroll);
    int first = u->page == CHAT ? u->max_scroll - u->scroll : u->scroll;
    for (int i = 0; i < h && first + i < (int)u->rows->len; i++) {
        paint_row(u, u->rows->pdata[first + i], x, y + i, w);
    }
    if (u->max_scroll) {
        int thumb = MAX(1, h * h / (int)u->rows->len);
        rect(&u->canvas, x + w, y, 1, h, PANEL);
        rect(&u->canvas, x + w, y + (h - thumb) * first / u->max_scroll, 1, thumb, BORDER);
    }
}
static double orbit_angle(UI *u, gint64 now) {
    return .18 + (u->motion ? (now - u->start) / 11000000. : 0);
}
static void welcome(UI *u, int x, int y, int w, int h, gint64 now) {
    Canvas *c = &u->canvas;
    int artw = MIN(53, w * 5 / 9), arth = MIN(14, h);
    if (w >= 64 && h >= 6) {
        u->orbit_visible = true;
        amphitheatre(c, x + w - artw, y + (h - arth) / 2, artw, arth, orbit_angle(u, now), false);
    }
    int left = x + (w >= 64 ? w / 12 : 0), top = y + MAX(0, (h - 5) / 2);
    label(c, left, top, w - 2, PURPLE, true, "Workspace ready.");
    if (top + 2 < y + h) {
        label(c, left, top + 2, w - 3, TEXT, false, "/demo   Play a local trace");
    }
    if (top + 3 < y + h) {
        label(c, left, top + 3, w - 3, MUTED, false, "/read   Inspect a file");
    }
}
static int todo_panel(UI *u, int x, int y, int w, int h) {
    Canvas *c = &u->canvas;
    GPtrArray *list = preview_items(u, w - 4);
    h = MIN(h, 5 + (int)list->len);
    rect(c, x, y, w, h, PANEL);
    g_autofree char *title = g_strdup_printf("Todo   %d/%d", u->done_count, u->todo_count);
    label(c, x + 2, y + 1, w - 4, TEXT, true, title);
    hit(u, x, y + 1, w, TODO, 0);
    int track = w - 4;
    rect(c, x + 2, y + 2, track, 1, RAISED);
    rect(c, x + 2, y + 2, track * u->done_count / MAX(1, u->todo_count), 1, 0x325347);
    int available = h - 4;
    for (int i = 0; i < available && i < (int)list->len; i++) {
        if (i == available - 1 && (int)list->len > available) {
            label(c, x + 2, y + 4 + i, w - 4, MUTED, false, "Open full Todo ›");
        } else {
            paint_row(u, list->pdata[i], x + 2, y + 4 + i, w - 4);
        }
        hit(u, x, y + 4 + i, w, TODO, 0);
    }
    return h;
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
        label(c, x + 2, y, w - 4, PURPLE, true, "Commands");
        for (int i = 0; i < shown; i++) {
            const Command *cmd = &commands[list[start + i]];
            bool selected = start + i == sel;
            if (selected) {
                rect(c, x, y + i + 1, w, 1, 0x30283d);
            }
            label(c, x + 1, y + i + 1, 1, PURPLE, true, selected ? "›" : " ");
            label(c, x + 3, y + i + 1, 11, TEXT, selected, cmd->name);
            label(c, x + 15, y + i + 1, w - 16, MUTED, false, cmd->description);
        }
        label(c, x + 2, base - 1, w - 4, MUTED, false, "↑↓ select   Enter use   Esc close");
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
    rect(c, x, y, 1, 3, PURPLE);
    label(c, x + 2, y + 1, 1, PURPLE, true, "›");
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
    rect(c, x + 4 + before, y + 1, 1, 1, PURPLE);
    if (*cursor && *cursor != '\n') {
        g_autofree char *ch = g_strndup(cursor, g_utf8_next_char(cursor) - cursor);
        label(c, x + 4 + before, y + 1, 2, INK, true, ch);
    }
    if (strchr(s, '\n')) {
        label(c, x + 4, y, w - 6, PURPLE, false, "Multiline input");
    }
}
static void nav(UI *u, int x, int w, Page page, const char *text) {
    bool selected = u->page == page;
    if (selected) {
        rect(&u->canvas, x, 2, w, 1, RAISED);
    }
    label(&u->canvas, x + 1, 2, w - 1, selected ? PURPLE : MUTED, selected, text);
    hit(u, x, 2, w, page, 0);
}
void view(UI *u, gint64 now) {
    Canvas *c = &u->canvas;
    int w = c->w, h = c->h;
    u->orbit_visible = false;
    g_array_set_size(u->hits, 0);
    rect(c, 0, 0, w, h, INK);
    if (w < 28 || h < 12) {
        label(c, 0, 0, w, PURPLE, true, "Colosseum needs 28×12 cells");
        return;
    }
    int dx = MAX(1, (w - 128) / 2), width = w - 2 * dx;
    label(c, dx, 0, 15, TEXT, true, "◒  Colosseum");
    if (width >= 42) {
        label(c, dx + 14, 0, 1, BORDER, false, "/");
        label(c, dx + 17, 0, width - 32, MUTED, false, u->project);
    }
    g_autofree char *id = g_strdup_printf("local · #%03d", u->session->id);
    label(c, dx + width - 13, 0, 13, MUTED, false, id);
    nav(u, dx, 7, CHAT, u->page == ACTIVITY ? "‹ Chat" : "Chat");
    nav(u, dx + 7, 7, TODO, "Todo");
    nav(u, dx + 14, 12, DIFF, "Staged diff");
    int top = 4, bottom = h - 6, main = width;
    if (u->page == CHAT && u->todo_count && width >= 82 && h >= 19) {
        int side = CLAMP(width / 3, 26, 34);
        main -= side + 3;
        int right = dx + main + 3, card = todo_panel(u, right, top, side, bottom - top);
        int art_h = MIN(9, bottom - top - card - 3);
        if (art_h >= 6) {
            u->orbit_visible = true;
            amphitheatre(c, right + 1, bottom - art_h, side - 2, art_h, orbit_angle(u, now), true);
        }
    } else if (u->page == CHAT && u->todo_count && bottom - top >= 5) {
        int dock = MIN(3, (bottom - top) / 3);
        bottom -= dock + 1;
        rect(c, dx, bottom + 1, width, dock, PANEL);
        g_autofree char *title = g_strdup_printf("Todo  %d/%d ›", u->done_count, u->todo_count);
        label(c, dx + 1, bottom + 1, width - 2, PURPLE, true, title);
        hit(u, dx, bottom + 1, width, TODO, 0);
        if (dock > 1) {
            GPtrArray *items = preview_items(u, width - 3);
            int first = u->active_row;
            for (int i = 0; i < dock - 1 && first + i < (int)items->len; i++) {
                paint_row(u, items->pdata[first + i], dx + 1, bottom + 2 + i, width - 3);
                hit(u, dx, bottom + 2 + i, width, TODO, 0);
            }
        }
    }
    if (u->page != CHAT) {
        g_autofree char *title = NULL;
        if (u->page == ACTIVITY) {
            title = g_strdup_printf("Activity  /  turn %d", u->detail_turn);
        } else if (u->page == TODO) {
            title = g_strdup_printf("Todo   %d/%d", u->done_count, u->todo_count);
        } else {
            title = g_strdup("Staged changes");
        }
        label(c, dx + 1, top++, width - 2, TEXT, true, title);
    }
    if (u->page == CHAT && !u->events->len && !u->todo_count) {
        welcome(u, dx, top, main, bottom - top, now);
    } else {
        timeline(u, dx + 1, top, main - 3, bottom - top);
    }
    bool busy = u->demo_due || u->diff.pid || u->work;
    if (busy || *u->status) {
        static const char *const spinner[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
        guint frame = u->motion ? (now / 80000) % G_N_ELEMENTS(spinner) : 0;
        label(c, dx + 1, h - 5, 1, busy ? PURPLE : MUTED, false, busy ? spinner[frame] : "·");
        const char *status =
            u->diff.pid ? "Loading staged changes" : (*u->status ? u->status : "Working");
        g_autofree char *line = g_strdup_printf("%s...", status);
        label(c, dx + 4, h - 5, width - 5, MUTED, false, line);
    }
    composer(u, dx, h - 4, width);
    label(c, dx + 1, h - 1, width - 2, MUTED, false,
          u->page == CHAT ? (width < 56 ? "/ commands   Tab Todo"
                                        : "/ commands     Tab Todo     Click ▸ to inspect activity")
                          : "Esc back     PgUp / PgDn scroll");
    overlays(u, dx, h - 4, width, now);
}
