#include "ui.h"
#include <math.h>
#include <string.h>

typedef struct {
    const char *mark;
    int color, ink, indent, turn;
    bool live;
    bool user, bold;
    int option;
} Style;
typedef struct {
    Style style;
    size_t len;
    bool rich;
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
static void row(GPtrArray *rows, Style style, const char *text, size_t len, const guint8 *colors) {
    Row *r = g_malloc(sizeof *r + len + 1 + (colors ? len : 0));
    r->style = style;
    memcpy(r->text, text, len);
    r->text[len] = 0;
    r->len = len;
    r->rich = colors != NULL;
    if (colors) {
        memcpy(r->text + len + 1, colors, len);
    }
    g_ptr_array_add(rows, r);
}
static void wrap_spans(GPtrArray *rows, const char *s, int width, Style style,
                       const guint8 *colors) {
    const char *start = s;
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
        row(rows, style, s, p - s, colors ? colors + (s - start) : NULL);
        style.mark = NULL;
        style.live = false;
        s = p + (*p == '\n' || *p == ' ');
        if (style.user && *p == '\n' && !*s) {
            row(rows, style, "", 0, NULL);
        }
    }
}
static void wrap(GPtrArray *rows, const char *s, int width, Style style) {
    wrap_spans(rows, s, width, style, NULL);
}
static void formatted(GPtrArray *rows, const char *s, int width, Style style, bool markdown) {
    g_autoptr(RichText) rich = rich_text(s, markdown);
    wrap_spans(rows, rich->text->str, width, style, rich->styles->data);
}
static void gap(GPtrArray *rows) {
    row(rows, (Style){0}, "", 0, NULL);
}
static void hit(UI *u, int x, int y, int w, Page page, int turn) {
    // Before a dialog is painted, the chat underneath is still drawn in full.
    if (u->page != CHAT &&
        !(page == u->page && (page == THEMES || page == SESSIONS || page == CONNECT ||
                              page == MODELS || page == EFFORT))) {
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
    if (s.user) {
        const int *rgb = themes[u->canvas.theme].rgb;
        rect_rgb(&u->canvas, x, y, w, 1, blend(rgb[INK], rgb[TEXT], .09));
        label(&u->canvas, x, y, 1, ACCENT, true, "▌");
    }
    if (s.option) {
        hit(u, x, y, w, ASK, s.option - 1);
    }
    if (s.turn) {
        hit(u, x, y, w, ACTIVITY, s.turn);
    }
    if (s.live && u->work) {
        static const char *const spinner[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
        s.mark = spinner[u->motion ? (g_get_monotonic_time() / 80000) % G_N_ELEMENTS(spinner) : 0];
        s.ink = ACCENT;
    }
    if (s.mark) {
        if (s.option && s.option == u->option + 1) {
            rect(&u->canvas, x, y, 2, 1, ACCENT);
            s.ink = INK;
        }
        label(&u->canvas, x, y, s.indent, s.ink, true, s.mark);
    }
    if (!r->rich) {
        label(&u->canvas, x + s.indent, y, w - s.indent, s.color, s.bold, r->text);
        return;
    }
    const guint8 *colors = (const guint8 *)r->text + r->len + 1;
    int col = s.indent;
    for (size_t i = 0; i < r->len && col < w;) {
        size_t j = i + 1;
        while (j < r->len && colors[j] == colors[i]) {
            j++;
        }
        char saved = r->text[j];
        r->text[j] = 0;
        label(&u->canvas, x + col, y, w - col, colors[i] & 127, colors[i] & 128, r->text + i);
        for (const char *p = r->text + i; *p; p = g_utf8_next_char(p)) {
            col += cells(g_utf8_get_char(p));
        }
        r->text[j] = saved;
        i = j;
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
static char *duration(gint64 us) {
    if (us < 1000) {
        return g_strdup("<1ms");
    }
    if (us < G_USEC_PER_SEC) {
        return g_strdup_printf("%" G_GINT64_FORMAT "ms", us / 1000);
    }
    return g_strdup_printf("%" G_GINT64_FORMAT "s", us / G_USEC_PER_SEC);
}
static void status_row(UI *u, GPtrArray *rows, const ChatEntry *e, int width, bool live,
                       gint64 now) {
    const char *dots =
        g_str_has_suffix(e->status, "...") || g_str_has_suffix(e->status, "…") ? "" : "...";
    g_autofree char *time = e->elapsed_us ? duration(e->elapsed_us) : NULL;
    g_autofree char *line =
        e->counts || time
            ? g_strdup_printf("%s%s (%s%s%s)", e->status, dots, e->counts ? e->counts : "",
                              e->counts && time ? ", " : "", time ? time : "")
            : g_strconcat(e->status, dots, NULL);
    const char *mark = e->details ? "▾" : e->turn ? "▸" : "·";
    wrap(rows, line, width,
         (Style){.mark = mark,
                 .color = MUTED,
                 .ink = e->turn ? ACCENT : MUTED,
                 .indent = 3,
                 .turn = e->turn,
                 .live = live});
    if (e->details) {
        guint start = rows->len;
        for (guint i = 0; i < e->details->len; i++) {
            activity_rows(e->details->pdata[i], rows, width);
        }
        if (u->motion && e->turn == u->reveal_turn && now - u->reveal_start < 260000) {
            double p = CLAMP((now - u->reveal_start) / 260000., 0., 1.);
            g_ptr_array_set_size(rows, start + ceil((rows->len - start) * p * (2 - p)));
            u->animating = true;
        }
    }
}
static char *question_title(const Event *e) {
    char *title = g_strndup(e->body, strcspn(e->body, "\n"));
    if (g_str_has_suffix(title, " [multi]")) {
        title[strlen(title) - 8] = 0;
    }
    return title;
}
static void chat_rows(UI *u, GPtrArray *rows, int width, gint64 now) {
    for (guint i = 0; i < u->entries->len; i++) {
        ChatEntry *entry = &g_array_index(u->entries, ChatEntry, i);
        const Event *e = entry->message;
        if (e) {
            if (!strcmp(e->kind, "user")) {
                wrap(rows, e->body, width, (Style){.color = TEXT, .indent = 3, .user = true});
            } else if (!strcmp(e->kind, "compact")) {
                wrap(rows, e->body, width,
                     (Style){.mark = "⟳", .color = ACCENT, .ink = ACCENT, .indent = 3, .bold = true});
            } else if (!strcmp(e->kind, "reasoning") || !strcmp(e->kind, "thoughts")) {
                const char *heading = !strcmp(e->kind, "reasoning") ? "Thinking" : "Thoughts";
                wrap(rows, heading, width,
                     (Style){.mark = "◇", .color = MUTED, .ink = MUTED, .indent = 3, .bold = true});
                g_autofree char *preview = g_strndup(e->body, 1200);
                wrap(rows, preview, width, (Style){.color = MUTED, .indent = 5});
            } else if (!strcmp(e->kind, "say")) {
                const char *end = e->body + strlen(e->body);
                bool streaming = false;
                if (u->motion && u->say_turn == e->turn && u->say_start) {
                    const char *p = e->body;
                    int tokens = 1 + (int)(MAX(0, now - u->say_start) / 34000);
                    while (*p && tokens-- > 0) {
                        while (*p && g_ascii_isspace(*p)) {
                            p++;
                        }
                        while (*p && !g_ascii_isspace(*p)) {
                            p++;
                        }
                    }
                    end = p;
                    streaming = *end != 0;
                }
                g_autofree char *visible = streaming
                                               ? g_strdup_printf("%.*s▍", (int)(end - e->body), e->body)
                                               : g_strndup(e->body, (size_t)(end - e->body));
                formatted(rows, visible, width,
                          (Style){.mark = "●", .color = TEXT, .ink = streaming ? ACCENT : MUTED, .indent = 3},
                          true);
                if (streaming) {
                    u->animating = true;
                } else if (e->cycle_us) {
                    g_autofree char *time = duration(e->cycle_us);
                    g_autofree char *footer = g_strconcat("Cycle · ", time, NULL);
                    wrap(rows, footer, width, (Style){.indent = 3, .color = MUTED});
                }
            } else if (!strcmp(e->kind, "ask")) {
                if (e->answer) {
                    g_autofree char *question = question_title(e);
                    wrap(rows, question, width,
                         (Style){.mark = "?", .ink = MUTED, .color = MUTED, .indent = 3});
                    wrap(rows, e->answer, width,
                         (Style){.mark = "↳", .ink = ACCENT, .color = TEXT, .indent = 3});
                } else {
                    wrap(rows, "Asked a question", width,
                         (Style){.mark = "→", .ink = MUTED, .color = MUTED, .indent = 3});
                }
            } else if (!strcmp(e->kind, "partial")) {
                const char *body = strchr(e->body, ' ');
                g_autofree char *partial =
                    g_strdup_printf("%s  (incomplete)", body ? body + 1 : e->body);
                wrap(rows, partial, width,
                     (Style){.mark = "◌", .color = MUTED, .ink = ACCENT, .indent = 3});
            }
        } else {
            status_row(u, rows, entry, width, i + 1 == u->entries->len && !u->work, now);
        }
        gap(rows);
    }
    if (u->work) {
        if (u->config && u->config->show_thoughts && u->live_reasoning && *u->live_reasoning) {
            wrap(rows, "Thinking", width,
                 (Style){.mark = "◇", .color = MUTED, .ink = ACCENT, .indent = 3, .bold = true});
            size_t rlen = strlen(u->live_reasoning);
            const char *tail = rlen > 600 ? g_utf8_find_next_char(u->live_reasoning + rlen - 600, NULL)
                                          : u->live_reasoning;
            wrap(rows, tail ? tail : u->live_reasoning, width, (Style){.color = MUTED, .indent = 5});
            gap(rows);
        }
        if (u->status && *u->status) {
            status_row(u, rows, &(ChatEntry){.status = u->status}, width, true, now);
            gap(rows);
        }
        if (u->live_say && *u->live_say) {
            g_autofree char *live = g_strdup_printf("%s▍", u->live_say);
            formatted(rows, live, width,
                      (Style){.mark = "●", .color = TEXT, .ink = ACCENT, .indent = 3}, true);
            u->animating = true;
        }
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
            const char *body = strchr(e->body, '\n');
            g_autofree char *head =
                g_strndup(e->body, body ? (size_t)(body - e->body) : strlen(e->body));
            wrap(rows, head, width,
                 (Style){.mark = "   ›", .color = TEXT, .ink = ACCENT, .indent = 2});
            if (body) {
                formatted(rows, body + 1, width, (Style){.indent = 2}, false);
            }
        } else if (!strcmp(e->kind, "out")) {
            const char *nl = strchr(e->body, '\n');
            g_autofree char *header =
                g_strndup(e->body, nl ? (size_t)(nl - e->body) : strlen(e->body));
            wrap(rows, header, width, (Style){.color = MUTED, .indent = 2});
            if (nl && (strstr(header, ".diff lines=") || strstr(header, ".patch lines="))) {
                patch_rows(rows, nl + 1, width, true);
            } else if (nl) {
                if (g_str_has_prefix(header, "read ")) {
                    formatted(rows, nl + 1, width, (Style){.indent = 2}, false);
                } else {
                    wrap(rows, nl + 1, width, (Style){.color = TEXT, .indent = 2});
                }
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
        if (!u->animating) {
            u->anchor_turn = 0;
        }
    }
    *scroll = CLAMP(*scroll, 0, max);
    int first = chat ? max - *scroll : *scroll;
    for (int i = 0; i < h && first + i < (int)rows->len; i++) {
        paint_row(u, rows->pdata[first + i], x, y + i, w);
    }
    if (max) {
        int thumb = MAX(1, h * h / (int)rows->len);
        int rail = chat ? (u->side_area.h > 2 ? u->side_area.x - 1 : u->canvas.w - 2) : x + w;
        int thumb_y = y + (gint64)(h - thumb) * first / max;
        if (!chat || u->page == CHAT) {
            u->track = (Area){rail, y, 1, h};
            u->thumb_h = thumb;
            u->thumb_y = thumb_y;
        }
        rect(&u->canvas, rail, y, 1, h, PANEL);
        rect(&u->canvas, rail, thumb_y, 1, thumb,
             u->grabbing || u->hover_x == rail ? ACCENT : MUTED);
    }
}
static void welcome(UI *u, int x, int y, int w, int h, gint64 now, bool empty) {
    Canvas *c = &u->canvas;
    static const struct {
        const char *cmd;
        const char *desc;
    } hints[] = {
        {"/connect", "Set OpenAI endpoint, API key & model"},
        {"/model", "Browse models or enter a custom ID"},
        {"/effort", "Set reasoning effort (off · low · medium · high)"},
        {"/compact", "Compact conversation context"},
        {"/sessions", "Resume or manage workspace sessions"},
        {"/theme", "Preview and select a color theme"},
        {"/help", "Controls, shortcuts & protocol reference"},
    };
    bool stacked = w < 86;
    int left = x + (stacked ? 1 : MAX(2, w / 16));
    int text_col_w = stacked ? w - 2 : MIN(56, w - 34);
    int art_left = stacked ? x : left + text_col_w + 2;
    int art_space = MAX(0, x + w - art_left);
    int artw = MIN(50, art_space), arth = MIN(14, h);
    if (stacked) {
        artw = MIN(40, w);
        arth = MIN(8, h - 10);
    }
    double target = empty && u->page == CHAT && arth >= 4 && artw >= 16 ? 1 : 0;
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
        int art_height = stacked ? MAX(4, h - 10) : h;
        amphitheatre(c, art_left + (art_space - artw) / 2, y + (art_height - arth) / 2, artw, arth,
                     u->art_amount, u->art_angle);
    }
    if (!empty) {
        return;
    }
    int block_h = 3 + (int)G_N_ELEMENTS(hints);
    int top = y + MAX(0, (h - block_h) / 2);
    if (stacked && arth >= 4) {
        top = y + MAX(0, h - block_h);
    }
    label(c, left, top, text_col_w, ACCENT, true, "Welcome aboard, Captain!");
    bool connected = config_is_connected(u->config);
    if (top + 1 < y + h) {
        if (connected) {
            g_autofree char *conn = g_strdup_printf("● %s · effort: %s", u->config->model,
                                                    u->config->effort);
            label(c, left, top + 1, text_col_w, ADDED, false, conn);
        } else {
            label(c, left, top + 1, text_col_w, MUTED, false,
                  "○ Not connected — run /connect to get started");
        }
    }
    for (size_t i = 0; i < G_N_ELEMENTS(hints); i++) {
        int row_y = top + 3 + (int)i;
        if (row_y >= y + h) {
            break;
        }
        bool hi = (!connected && i == 0);
        label(c, left, row_y, 10, hi ? ACCENT : TEXT, hi, hints[i].cmd);
        label(c, left + 11, row_y, MAX(0, text_col_w - 11), hi ? TEXT : MUTED, false,
              hints[i].desc);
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
        double p = u->motion ? CLAMP((now - u->palette_opened) / 280000., 0., 1.) : 1.;
        double ease = 1. - pow(1. - p, 3);
        int height = 1 + lround((shown + 1) * ease), y = base - height;
        int start = MAX(0, sel - shown + 1);
        u->command_items = (Area){x, y + 1, w, MIN(shown, height - 1)};
        u->command_first = start;
        rect(c, x, y, w, height, RAISED);
        int accent = themes[c->theme].rgb[ACCENT];
        label_rgb(c, x + 2, y, w - 4, blend(themes[c->theme].rgb[MUTED], accent, ease), true,
                  "Commands");
        label(c, x + 13, y, MIN(w - 15, (int)(ease * (w - 15))), BORDER, false,
              "────────────────────────────────────────────────");
        for (int i = 0; i < MIN(shown, height - 1); i++) {
            const Command *cmd = &commands[list[start + i]];
            bool selected = start + i == sel;
            if (selected) {
                rect(c, x, y + i + 1, w, 1, BORDER);
            } else if (u->hover_y == y + i + 1 && u->hover_x >= x && u->hover_x < x + w) {
                const int *rgb = themes[c->theme].rgb;
                rect_rgb(c, x, y + i + 1, w, 1, blend(rgb[RAISED], rgb[ACCENT], .12));
            }
            label(c, x + 1, y + i + 1, 1, ACCENT, true, selected ? "›" : " ");
            label(c, x + 3, y + i + 1, 11, TEXT, selected, cmd->name);
            label(c, x + 15, y + i + 1, w - 16, MUTED, false, cmd->description);
        }
        if (height == shown + 2) {
            label(c, x + 2, base - 1, w - 4, MUTED, false,
                  w < 44 ? "Tab complete   Enter use"
                         : "↑↓ select   Tab complete   Enter use   Esc close");
        }
    } else {
        u->palette_opened = 0;
        if (!u->notice) {
            return;
        }
        g_autoptr(GPtrArray) lines = g_ptr_array_new_with_free_func(g_free);
        wrap(lines, u->notice, w - 4, (Style){.color = TEXT});
        int full_h = MIN((int)lines->len, base - 3) + 1;
        double p = u->motion && u->notice_opened ? CLAMP((now - u->notice_opened) / 180000., 0., 1.) : 1.;
        double ease = 1. - pow(1. - p, 3);
        if (p < 1.) {
            u->animating = true;
        }
        int cur_h = MAX(1, (int)lround(full_h * ease)), y = base - cur_h;
        const int *rgb = themes[c->theme].rgb;
        rect(c, x, y, w, cur_h, RAISED);
        rect_rgb(c, x, y, 1, cur_h, blend(rgb[BORDER], rgb[ACCENT], ease));
        int shown = MIN((int)lines->len, cur_h - (cur_h == full_h ? 1 : 0));
        for (int i = 0; i < shown; i++) {
            paint_row(u, lines->pdata[i], x + 2, y + i, w - 4);
        }
        if (cur_h == full_h) {
            label(c, x + 2, base - 1, w - 4, MUTED, false, "Esc close");
        }
    }
}
static void editor_line(UI *u, int x, int y, int w, const char *s, size_t offset, gint64 now) {
    Canvas *c = &u->canvas;
    const char *cursor = s + offset, *start = cursor;
    int before = 0;
    while (start > s) {
        const char *p = g_utf8_prev_char(start);
        if (*p == '\n' || before + cells(g_utf8_get_char(p)) > w - 2) {
            break;
        }
        before += cells(g_utf8_get_char(p));
        start = p;
    }
    const char *end = strchr(cursor, '\n');
    g_autofree char *visible = g_strndup(start, end ? (size_t)(end - start) : strlen(start));
    label(c, x, y, w, TEXT, false, visible);
    const int *rgb = themes[c->theme].rgb;
    int caret_rgb = rgb[ACCENT];
    if (u->motion) {
        double idle = (now - u->last_type) / 1000000.;
        if (idle > 0.35) {
            double breath = 0.55 + 0.45 * (0.5 + 0.5 * cos((idle - 0.35) * 4.2));
            caret_rgb = blend(rgb[PANEL], rgb[ACCENT], breath);
        } else {
            double burst = 1. - CLAMP(idle / 0.18, 0., 1.);
            caret_rgb = blend(rgb[ACCENT], rgb[TEXT], 0.35 * burst * burst);
            u->animating = true;
        }
    }
    rect_rgb(c, x + before, y, 1, 1, caret_rgb);
    if (*cursor && *cursor != '\n') {
        g_autofree char *ch = g_strndup(cursor, g_utf8_next_char(cursor) - cursor);
        label(c, x + before, y, 2, INK, true, ch);
    }
}
static int composer(UI *u, int x, int bottom, int w, int max_lines, gint64 now, double dt) {
    Canvas *c = &u->canvas;
    const char *text = u->input->str, *cursor = text + u->cursor, *first = cursor;
    for (int i = 0; i < max_lines; i++) {
        while (first > text && first[-1] != '\n') {
            first--;
        }
        if (first == text || i + 1 == max_lines) {
            break;
        }
        first--;
    }
    int lines = 1;
    const char *p = first;
    while (lines < max_lines && (p = strchr(p, '\n'))) {
        lines++;
        p++;
    }
    if (!u->motion || u->composer_lines <= 0) {
        u->composer_lines = lines;
    } else if (fabs(u->composer_lines - lines) > 0.02) {
        double step = MIN(1., dt * 16.);
        u->composer_lines += (lines - u->composer_lines) * step;
        if (fabs(u->composer_lines - lines) <= 0.05) {
            u->composer_lines = lines;
        } else {
            u->animating = true;
        }
    } else {
        u->composer_lines = lines;
    }
    int box_lines = MAX(1, (int)lround(u->composer_lines));
    int y = bottom - box_lines - 2;
    const int *rgb = themes[c->theme].rgb;
    double pulse = u->motion && u->last_type ? 1. - CLAMP((now - u->last_type) / 220000., 0., 1.) : 0.;
    if (pulse > 0.) {
        u->animating = true;
    }
    int rail_rgb = blend(rgb[ACCENT], rgb[TEXT], 0.42 * pulse * pulse);
    rect(c, x, y, w, box_lines + 2, PANEL);
    rect_rgb(c, x, y, 1, box_lines + 2, rail_rgb);
    for (int i = 0; i < MIN(lines, box_lines); i++) {
        const char *end = strchr(first, '\n');
        int line = y + 1 + i;
        if (!u->input->len) {
            label_rgb(c, x + 2, line, 1, rail_rgb, true, "›");
            label(c, x + 4, line, w - 6, MUTED, false, "Message or /command");
        } else if (first <= cursor && (!end || cursor <= end)) {
            label_rgb(c, x + 2, line, 1, rail_rgb, true, "›");
            editor_line(u, x + 4, line, w - 5, first, cursor - first, now);
        } else {
            g_autofree char *part = g_strndup(first, end ? (size_t)(end - first) : strlen(first));
            label(c, x + 4, line, w - 5, TEXT, false, part);
        }
        if (end) {
            first = end + 1;
        }
    }
    return y;
}
// Keep the question in the composer region while the transcript scrolls independently.
static int question_dock(UI *u, int x, int top, int bottom, int w, gint64 now) {
    Canvas *c = &u->canvas;
    static const char *const numbers[] = {"1.", "2.", "3.", "4.", "5.", "6."};
    g_auto(GStrv) lines = g_strsplit(u->question->body, "\n", -1);
    const int count = g_strv_length(lines) - 1, inner = w - 5;
    bool multi = g_str_has_suffix(lines[0], " [multi]");
    g_autofree char *title = question_title(u->question);
    g_autoptr(GPtrArray) heading = g_ptr_array_new_with_free_func(g_free);
    wrap(heading, title, inner, (Style){.color = TEXT, .bold = true});
    g_autoptr(GPtrArray) choices = g_ptr_array_new_with_free_func(g_free);
    int focus = 0, custom_row = 0;
    for (int i = 0; i <= count; i++) {
        bool custom = i == count, active = i == u->option;
        g_auto(GStrv) parts = custom ? NULL : g_strsplit(lines[i + 1], "|", 2);
        const char *name = custom ? "Type your own answer" : g_strstrip(parts[0]);
        if (custom) {
            custom_row = choices->len;
        }
        if (active) {
            focus = choices->len;
        }
        const char *check = !multi ? "" : (u->checked & (1 << i)) ? "[x] " : "[ ] ";
        g_autofree char *label_text =
            g_strdup_printf("%s%s%s", check, name, i == 0 ? " (recommended)" : "");
        wrap(choices, label_text, inner,
             (Style){.mark = numbers[i],
                     .ink = MUTED,
                     .color = active ? ACCENT : TEXT,
                     .indent = 3,
                     .bold = active,
                     .option = i + 1});
        if (parts && parts[1]) {
            wrap(choices, g_strstrip(parts[1]), inner,
                 (Style){.color = MUTED, .indent = multi ? 7 : 3, .option = i + 1});
        }
    }
    int room = bottom - top - 1; // Leave at least one transcript row even at 28×12.
    bool spacious = room >= 9;
    int head = MIN((int)heading->len, MAX(1, room / 3));
    int fixed = head + 1 + (spacious ? 3 : 0); // footer, section label and breathing room
    int shown = MIN((int)choices->len, room - fixed);
    int full_height = fixed + shown;
    double reveal = u->motion ? CLAMP((now - u->ask_start) / 200000., 0., 1.) : 1.;
    double ease = 1. - pow(1. - reveal, 3);
    u->animating |= reveal < 1.;
    int height = MAX(MIN(2, full_height), (int)lround(full_height * ease));
    int y = bottom - height;
    u->ask_area = (Area){x, y, w, height};
    rect(c, x, y, w, height, RAISED);
    const int *rgb = themes[c->theme].rgb;
    rect_rgb(c, x, y, 1, height, blend(rgb[BORDER], rgb[ACCENT], ease));
    int line = y;
    if (spacious && line < bottom - 1) {
        g_autofree char *caption =
            u->ask_total > 1 ? g_strdup_printf("Question %d of %d", u->ask_index, u->ask_total)
                             : g_strdup("Question");
        label(c, x + 3, line++, inner, MUTED, false, caption);
        if (line < bottom - 1) {
            line++;
        }
    }
    for (int i = 0; i < head && line < bottom - 1; i++) {
        paint_row(u, heading->pdata[i], x + 3, line++, inner);
    }
    if (spacious && line < bottom - 1) {
        line++;
    }
    int first = CLAMP(focus - shown + 1, 0, (int)choices->len - shown);
    for (int i = first; i < first + shown && line < bottom - 1; i++, line++) {
        Row *r = choices->pdata[i];
        paint_row(u, r, x + 3, line, inner);
        if (i == custom_row && u->editing_answer) {
            int indent = multi ? 7 : 3;
            rect(c, x + 3 + indent, line, inner - indent, 1, PANEL);
            editor_line(u, x + 3 + indent, line, inner - indent, u->custom->str, u->custom_cursor,
                        now);
        }
    }
    const char *hint = u->editing_answer ? "Enter send   Esc back"
                       : multi           ? "Space mark   Enter send   Esc dismiss"
                                         : "↑↓ move   Enter select   Esc dismiss";
    if (w < 41 && !u->editing_answer) {
        hint = multi ? "Space mark · Enter send" : "↑↓ move · Enter select";
    }
    label(c, x + 3, bottom - 1, inner, MUTED, false, hint);
    return y;
}
static void swatch(Canvas *c, int x, int y, int rgb, bool hex) {
    // A dark chip on a dark picker (or white on white) still needs a visible edge.
    int luma = (299 * ((rgb >> 16) & 255) + 587 * ((rgb >> 8) & 255) + 114 * (rgb & 255)) / 1000;
    rect_rgb(c, x, y, 3, 1, blend(rgb, luma < 128 ? 0xffffff : 0x000000, .48));
    label_rgb(c, x + 1, y, 1, rgb, false, "●");
    if (hex) {
        char value[8];
        g_snprintf(value, sizeof value, "#%06X", (unsigned)rgb);
        label(c, x + 4, y, 7, TEXT, false, value);
    }
}
static char *mask_api_key(const char *key) {
    size_t len = key ? strlen(key) : 0;
    if (!len) {
        return g_strdup("");
    }
    if (len <= 6) {
        return g_strdup("••••••");
    }
    return g_strdup_printf("••••••••%s", key + len - 4);
}
static const LlmModelInfo *find_fetched_model(const UI *u, const char *id) {
    if (!u->fetched_models || !id) {
        return NULL;
    }
    for (guint i = 0; i < u->fetched_models->len; i++) {
        const LlmModelInfo *m = u->fetched_models->pdata[i];
        if (g_str_equal(m->id, id)) {
            return m;
        }
    }
    return NULL;
}
static void modal(UI *u, gint64 now) {
    Canvas *c = &u->canvas;
    static const struct {
        const char *id;
        const char *desc;
    } effort_items[] = {
        {"off", "Disable reasoning_effort parameter"},
        {"low", "Fast, concise reasoning (recommended)"},
        {"medium", "Balanced reasoning depth"},
        {"high", "Deep reasoning for complex tasks"},
    };
    int w = MIN(u->chat_area.w, u->page == DIFF ? 94 : (u->page == CONNECT || u->page == MODELS ? 78 : 72));
    int body = w - 6;
    bool picker = u->page == SESSIONS || u->page == THEMES || u->page == EFFORT;
    int count = 0;
    const char *hint = "↑↓ scroll", *title = NULL;
    g_autofree char *heading = NULL;
    if (u->page == CONNECT) {
        count = 9;
        title = "Connect OpenAI-compatible endpoint";
        hint = "Tab/↑↓ field   Enter save   Ctrl+1 OpenAI  2 OpenRouter  3 TokenHarbor  4 Ollama";
        if (w < 74) {
            hint = "Tab field   Enter save   Ctrl+1-4 presets   Esc cancel";
        }
    } else if (u->page == MODELS) {
        int nmodels = u->filtered_models ? (int)u->filtered_models->len : 0;
        count = CLAMP(nmodels, 1, 12) + 3;
        title = "Select model";
        hint = "Type to filter or enter custom ID   ↑↓ select   Enter use   Esc close";
        if (w < 68) {
            hint = "Type filter/ID   ↑↓ select   Enter use";
        }
    } else if (picker) {
        if (u->page == SESSIONS) {
            count = (int)u->sessions->len;
            title = "Workspace sessions";
            hint = "↑↓ select   Enter open   Del delete";
        } else if (u->page == EFFORT) {
            count = (int)G_N_ELEMENTS(effort_items);
            title = "Reasoning effort";
            hint = "↑↓ select   Enter save   Esc cancel";
        } else {
            count = theme_count;
            title = "Color theme";
            hint = "↑↓ preview   Enter save";
        }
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
                wrap(u->rows, "Loading workspace diff…", body, (Style){.color = MUTED});
            }
        }
        count = (int)u->rows->len;
        if (u->page == TODO) {
            heading = g_strdup_printf("Todo   %d/%d", u->done_count, u->todo_count);
        }
        title = heading ? heading : "Workspace changes";
    }
    if (u->pending_delete) {
        count = 2;
    }
    int room = c->h - u->chat_area.y;
    int legend = u->page == THEMES;
    int shown = CLAMP(count, 1, MAX(1, room - 5 - legend)), h = shown + 5 + legend;
    double mp = u->motion && u->modal_opened ? CLAMP((now - u->modal_opened) / 210000., 0., 1.) : 1.;
    double ease = 1. - pow(1. - mp, 3);
    if (mp < 1.) {
        u->animating = true;
    }
    int cur_h = MAX(3, (int)lround(h * ease));
    int x = u->chat_area.x + (u->chat_area.w - w) / 2;
    int y = u->chat_area.y + (room - cur_h) / 2;
    u->modal_area = (Area){x + 1, y + 1, w - 2, MAX(1, cur_h - 2)};
    g_array_set_size(u->hits, 0);
    const int *rgb = themes[c->theme].rgb;
    rect(c, x, y, w, cur_h, PANEL);
    rect_rgb(c, x, y, 1, cur_h, blend(rgb[BORDER], rgb[ACCENT], ease));
    int rule_w = (int)lround((w - 2) * ease);
    if (rule_w > 0) {
        g_autoptr(GString) rule = g_string_sized_new(3 * rule_w);
        for (int i = 0; i < rule_w; i++) {
            g_string_append(rule, "─");
        }
        label_rgb(c, x + 1 + (w - 2 - rule_w) / 2, y, rule_w,
                  blend(rgb[ACCENT], rgb[BORDER], ease), false, rule->str);
    }
    int close_width = w < 44 ? 5 : 11;
    label_rgb(c, x + 3, y + 1, w - close_width - 4, blend(rgb[MUTED], rgb[ACCENT], ease), true,
              title);
    label(c, x + w - close_width, y + 1, close_width - 1, MUTED, false,
          w < 44 ? "Esc" : "Esc close");
    int vis_shown = MAX(0, cur_h - 4 - legend);
    int content_bottom = y + cur_h - 2;
    if (u->page == CONNECT) {
        static const char *const labels[3] = {
            "Base URL (e.g. https://api.openai.com/v1)",
            "API Key (saved locally with 0600 permissions; optional for local servers)",
            "Model ID (leave blank to browse /v1/models after saving)"};
        for (int f = 0; f < 3; f++) {
            int fy = y + 3 + f * 3;
            if (fy + 1 >= content_bottom) {
                break;
            }
            bool active = u->connect_focus == f;
            hit(u, x + 2, fy + 1, w - 4, CONNECT, f);
            label(c, x + 3, fy, body, active ? ACCENT : MUTED, active, labels[f]);
            rect(c, x + 3, fy + 1, body, 1, active ? RAISED : INK);
            if (active) {
                rect(c, x + 2, fy + 1, 1, 1, ACCENT);
                editor_line(u, x + 4, fy + 1, body - 2, u->connect_fields[f]->str,
                            u->connect_cursor[f], now);
            } else {
                g_autofree char *disp =
                    f == 1 ? mask_api_key(u->connect_fields[1]->str)
                           : g_strdup(u->connect_fields[f]->str);
                label(c, x + 4, fy + 1, body - 2, *disp ? TEXT : MUTED, false,
                      *disp ? disp : "(empty)");
            }
        }
    } else if (u->page == MODELS) {
        if (y + 2 < content_bottom) {
            rect(c, x + 3, y + 2, body, 1, RAISED);
            label(c, x + 4, y + 2, 1, ACCENT, true, "›");
            if (u->model_filter->len) {
                editor_line(u, x + 6, y + 2, body - 4, u->model_filter->str,
                            u->model_filter_cursor, now);
            } else {
                label(c, x + 6, y + 2, body - 4, MUTED, false,
                      "Filter models or type custom model ID…");
            }
        }
        int status_y = y + 3;
        if (status_y < content_bottom) {
            if (u->model_fetch) {
                static const char *const sp[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
                g_autofree char *loading = g_strdup_printf(
                    "%s Fetching %s/models…",
                    sp[u->motion ? (now / 80000) % G_N_ELEMENTS(sp) : 0], u->config->base_url);
                label(c, x + 3, status_y, body, ACCENT, false, loading);
            } else if (u->model_fetch_error) {
                label(c, x + 3, status_y, body, REMOVED, false, u->model_fetch_error);
            } else {
                int total = u->filtered_models ? (int)u->filtered_models->len : 0;
                g_autofree char *st =
                    g_strdup_printf("%d model%s available", total, total == 1 ? "" : "s");
                label(c, x + 3, status_y, body, MUTED, false, st);
            }
        }
        int list_y = y + 4;
        int list_h = MAX(0, content_bottom - list_y);
        int total = u->filtered_models ? (int)u->filtered_models->len : 0;
        if (total == 0 && list_h > 0) {
            g_autofree char *custom =
                u->model_filter->len
                    ? g_strdup_printf("Press Enter to use custom model: %s", u->model_filter->str)
                    : g_strdup("No models listed yet. Type a model ID and press Enter.");
            label(c, x + 4, list_y, body - 2, TEXT, false, custom);
        } else if (list_h > 0) {
            int first = MAX(0, u->picked - list_h + 1);
            for (int i = first; i < MIN(total, first + list_h); i++) {
                int line = list_y + i - first;
                bool selected = i == u->picked;
                const char *id = u->filtered_models->pdata[i];
                bool active = u->config->model && g_str_equal(u->config->model, id);
                if (selected) {
                    rect(c, x + 1, line, w - 2, 1, RAISED);
                }
                hit(u, x + 1, line, w - 2, MODELS, i);
                label(c, x + 2, line, 1, ACCENT, true, selected ? "›" : (active ? "★" : " "));
                const LlmModelInfo *info = find_fetched_model(u, id);
                int id_w = (info && info->owned_by && w >= 54) ? body - 16 : body - 2;
                label(c, x + 4, line, id_w, active ? ACCENT : TEXT, selected || active, id);
                if (info && info->owned_by && w >= 54) {
                    label(c, x + 4 + id_w + 1, line, 14, MUTED, false, info->owned_by);
                }
            }
        }
    } else if (u->pending_delete) {
        if (cur_h >= 6) {
            g_autofree char *prompt = g_strdup_printf("Delete session #%03d?", u->pending_delete);
            label(c, x + 3, y + 3, body, REMOVED, true, prompt);
            label(c, x + 3, y + 4, body, TEXT, false, "Its saved turns will be erased.");
        }
        hint = "Y delete   Esc cancel";
    } else if (picker) {
        if (vis_shown > 0) {
            bool hex = w >= 46;
            int slot = hex ? 13 : w >= 36 ? 11 : 5;
            int bg_x = x + w - 2 - 2 * slot, accent_x = bg_x + slot;
            if (legend && cur_h >= 5) {
                label(c, x + 4, y + 2, bg_x - x - 5, MUTED, true, "Theme");
                label(c, bg_x, y + 2, slot, MUTED, true, slot >= 10 ? "Background" : "BG");
                label(c, accent_x, y + 2, slot, MUTED, true, slot >= 6 ? "Accent" : "ACC");
            }
            int first = MAX(0, u->picked - shown + 1);
            for (int i = first; i < MIN(count, first + MIN(shown, vis_shown)); i++) {
                int line = y + 2 + legend + i - first;
                bool selected = i == u->picked;
                if (selected) {
                    rect(c, x + 1, line, w - 2, 1, RAISED);
                }
                hit(u, x + 1, line, w - 2, u->page, i);
                label(c, x + 2, line, 1, ACCENT, true, selected ? "›" : " ");
                if (u->page == THEMES) {
                    label(c, x + 4, line, bg_x - x - 5, TEXT, selected, themes[i].name);
                    swatch(c, bg_x, line, themes[i].rgb[INK], hex);
                    swatch(c, accent_x, line, themes[i].rgb[ACCENT], hex);
                } else if (u->page == EFFORT) {
                    bool active = u->config && u->config->effort &&
                                  g_str_equal(u->config->effort, effort_items[i].id);
                    label(c, x + 4, line, 8, active ? ACCENT : TEXT, selected || active,
                          effort_items[i].id);
                    label(c, x + 13, line, MAX(0, body - 10), MUTED, false, effort_items[i].desc);
                } else {
                    SessionInfo *s = u->sessions->pdata[i];
                    g_autofree char *text = g_strdup_printf(
                        "#%03d %s %s", s->id, s->id == u->session->id ? "◆" : "·",
                        s->title ? s->title : (s->turns ? "Recorded session" : "Empty session"));
                    label(c, x + 4, line, body - 1, TEXT, selected, text);
                }
            }
        }
    } else if (u->rows && vis_shown > 0) {
        timeline(u, u->rows, x + 3, y + 2, body, MIN(shown, vis_shown), false);
    }
    if (cur_h >= 4) {
        label(c, x + 3, y + cur_h - 2, body, MUTED, false, hint);
    }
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
    if (!compact && u->agent && u->agent->stats.total_prompt_tokens > 0) {
        const AgentStats *st = &u->agent->stats;
        int pct = (int)((st->total_cached_tokens * 100) / MAX(1, st->total_prompt_tokens));
        g_autofree char *meta = g_strdup_printf("E%d · %.1fk tok · %d%% cache", st->epoch,
                                                st->last_prompt_tokens / 1000.0, pct);
        label(c, x + inset, title_y + 2, inner, MUTED, false, meta);
        heading = title_y + 4;
    }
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
        double target = (double)u->done_count / MAX(1, u->todo_count);
        if (!u->motion) {
            u->todo_progress = target;
        } else if (fabs(u->todo_progress - target) > 0.005) {
            double dt = CLAMP(now - u->anim_last, 1000, 50000) / 1000000.;
            u->todo_progress += (target - u->todo_progress) * MIN(1., dt * 10.);
            if (fabs(u->todo_progress - target) <= 0.01) {
                u->todo_progress = target;
            } else {
                u->sidebar_moving = true;
            }
        }
        label(c, x + inset, heading + 1, inner, BORDER, false, track);
        label(c, x + inset, heading + 1, (int)lround(inner * u->todo_progress), ADDED, false,
              track);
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
    if (u->animating) {
        g_clear_pointer(&u->chat_rows, g_ptr_array_unref);
    }
    u->animating = false;
    u->track = (Area){0};
    u->ask_area = (Area){0};
    u->command_items = (Area){0};
    g_array_set_size(u->hits, 0);
    rect(c, 0, 0, w, h, INK);
    if (w < 28 || h < 12) {
        u->chat_area = u->side_area = u->modal_area = (Area){0};
        label(c, 0, 0, w, ACCENT, true, "Colosseum needs 28×12 cells");
        return;
    }
    int dx = 1, width = w - 2 * dx;
    label(c, dx, 0, 15, TEXT, true, "◒  Colosseum");
    g_autofree char *model =
        config_is_connected(u->config)
            ? g_strdup_printf("%s · %s", u->config->model, u->config->effort)
            : g_strdup("Not connected");
    int session_width = width >= 70 ? 11 : 0;
    int model_width = MIN(MAX(14, (int)g_utf8_strlen(model, -1)), MAX(12, width / 2));
    int model_x = dx + width - session_width - model_width;
    if (model_x - dx >= 22) {
        label(c, dx + 14, 0, 1, BORDER, false, "/");
        label(c, dx + 17, 0, model_x - dx - 18, MUTED, false, u->project);
    }
    g_autofree char *id = g_strdup_printf("E%d · #%03d", u->agent ? u->agent->stats.epoch : 1,
                                          u->session->id);
    label(c, model_x, 0, model_width, config_is_connected(u->config) ? ACCENT : MUTED, false, model);
    if (session_width) {
        label(c, dx + width - 10, 0, 10, MUTED, false, id);
    }
    int top = 2;
    bool empty = !u->events->len && !u->todo_count && !u->work;
    double dt = CLAMP(now - u->art_last, 0, 50000) / 1000000.;
    welcome(u, dx, top, width, h - 4 - top, now, empty);
    u->side_area = (Area){0};
    if (empty) {
        u->sidebar_amount = 0;
    } else {
        if (u->sidebar_amount == 0) {
            u->title_start = now;
        }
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
    double anim_dt = u->anim_last ? CLAMP(now - u->anim_last, 0, 50000) / 1000000. : 0.016;
    bool asking =
        u->question && u->page == CHAT && !u->work && !u->notice && u->input->str[0] != '/';
    int base = asking ? question_dock(u, dx, top, h - 1, width, now)
                      : composer(u, dx, h - 1, width, CLAMP(h - top - 4, 1, 6), now, anim_dt);
    u->anim_last = now;
    int available = base - top, chat_width = width - 3;
    u->chat_area = (Area){dx + 1, top, chat_width, available};
    if (!empty) {
        if (!u->chat_rows || u->chat_width != chat_width) {
            g_clear_pointer(&u->chat_rows, g_ptr_array_unref);
            u->chat_rows = g_ptr_array_new_with_free_func(g_free);
            u->chat_width = chat_width;
            chat_rows(u, u->chat_rows, chat_width, now);
        }
        timeline(u, u->chat_rows, dx + 1, top, chat_width, available, true);
    }
    if (u->copied_until > now) {
        label(c, dx + 1, h - 1, width - 2, ACCENT, false, u->copy_message);
    } else if (u->work) {
        label(c, dx + 1, h - 1, width - 2, ACCENT, false,
              "Running turn…     Esc cancel     Ctrl+Q quit");
    } else if (!asking) {
        label(c, dx + 1, h - 1, width - 2, MUTED, false,
              width < 56 ? "/ commands   Shift+Enter newline"
                         : "/ commands     Shift+Enter newline     Drag to copy     Ctrl+Q quit");
    }
    if (u->page != CHAT) {
        modal(u, now);
    } else {
        overlays(u, dx, asking ? h - 4 : base, width, now);
    }
    selection_paint(u);
}

// Two shutters meet at the horizon; the last sliver of the arena contracts to its seal.
void exit_frame(UI *u, gint64 now) {
    Canvas *c = &u->canvas;
    double t = CLAMP((now - u->closing) / 460000., 0., 1.), p = MIN(1., t / .66);
    int mid = c->h / 2, cover = ceil(mid * p * p * (3. - 2. * p));
    rect(c, 0, 0, c->w, cover, INK);
    rect(c, 0, c->h - cover, c->w, cover, INK);
    if (p >= 1.) {
        rect(c, 0, 0, c->w, c->h, INK);
    }
    double k = t < .66 ? 1. : (1. - t) / .34;
    int length = MAX(1, (int)(c->w * k * k)), left = (c->w - length) / 2;
    if (cover || p >= 1.) {
        g_autoptr(GString) rail = g_string_sized_new(3 * length);
        for (int i = 0; i < length; i++) {
            g_string_append(rail, "─");
        }
        label(c, left, p >= 1. ? mid : cover - 1, length, BORDER, false, rail->str);
        if (p < 1.) {
            label(c, left, c->h - cover, length, BORDER, false, rail->str);
        } else {
            label(c, c->w / 2, mid, 1, ACCENT, true, "◒");
        }
    }
}
