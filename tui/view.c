#include "ui.h"
#include <string.h>

typedef struct {
    int color;
    bool bold;
    char text[];
} Row;
static void row(GPtrArray *rows, int color, bool bold, const char *s, size_t len) {
    Row *r = g_malloc(sizeof *r + len + 1);
    r->color = color;
    r->bold = bold;
    memcpy(r->text, s, len);
    r->text[len] = 0;
    g_ptr_array_add(rows, r);
}
static int cells(gunichar c) {
    if (c == '\t') {
        return 2;
    }
    return g_unichar_iswide(c) ? 2 : !g_unichar_iszerowidth(c);
}
static void wrap(GPtrArray *rows, const char *s, int width, int color) {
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
        row(rows, color, false, s, p - s);
        s = p + (*p == '\n' || *p == ' ');
    }
}
static void heading(GPtrArray *rows, const char *s, int color) {
    row(rows, color, true, s, strlen(s));
}
static void plan_rows(UI *u, GPtrArray *rows, int width) {
    heading(rows, "Plan", BRASS);
    wrap(rows, *u->plan ? u->plan : "Set a goal with &plan.", width, *u->plan ? MARBLE : MUTED);
    heading(rows, "", INK);
    heading(rows, "Checklist", PATINA);
    if (!*u->todo) {
        wrap(rows, "Add steps with &todo.", width, MUTED);
    }
    g_auto(GStrv) items = g_strsplit(u->todo, "\n", -1);
    for (char **p = items; *p; p++) {
        if (strlen(*p) < 4) {
            continue;
        }
        char state = (*p)[1];
        g_autofree char *line =
            g_strdup_printf("%s  %s", state == 'x' ? "✓" : (state == '~' ? "◆" : "◇"), *p + 4);
        wrap(rows, line, width, state == 'x' ? PATINA : (state == '~' ? BRASS : MUTED));
    }
}
static void log_rows(UI *u, GPtrArray *rows, int width) {
    for (guint i = 0; i < u->events->len; i++) {
        Event *e = u->events->pdata[i];
        if (!strcmp(e->kind, "thoughts")) {
            continue;
        }
        bool section = !strcmp(e->kind, "out") || !strcmp(e->kind, "err") ||
                       !strcmp(e->kind, "aborted") || !strcmp(e->kind, "user");
        int color = !strcmp(e->kind, "err") ? ROSE : (section ? PATINA : BRASS);
        g_autofree char *title =
            g_strdup_printf("%03d  %s%s", e->turn, section ? "§" : "&", e->kind);
        heading(rows, title, color);
        wrap(rows, e->body, width, !strcmp(e->kind, "status") ? MUTED : MARBLE);
        heading(rows, "", INK);
    }
}
static void timeline(UI *u, int x, int top, int width, int height) {
    if (!u->rows || u->layout_width != width) {
        g_clear_pointer(&u->rows, g_ptr_array_unref);
        u->rows = g_ptr_array_new_with_free_func(g_free);
        u->layout_width = width;
        if (u->plan_view) {
            plan_rows(u, u->rows, width);
        } else {
            log_rows(u, u->rows, width);
        }
    }
    u->max_scroll = MAX(0, (int)u->rows->len - height);
    u->scroll = CLAMP(u->scroll, 0, u->max_scroll);
    int first = u->plan_view ? u->scroll : u->max_scroll - u->scroll;
    for (int i = 0; i < height && first + i < (int)u->rows->len; i++) {
        Row *r = u->rows->pdata[first + i];
        label(&u->canvas, x, top + i, width, r->color, r->bold, r->text);
    }
    if (u->max_scroll) {
        int thumb = MAX(1, height * height / (int)u->rows->len);
        rect(&u->canvas, x + width, top, 1, height, SLAB);
        rect(&u->canvas, x + width, top + (height - thumb) * first / u->max_scroll, 1, thumb, EDGE);
    }
}
static void welcome(UI *u, int width, int top, int height, double reveal) {
    Canvas *c = &u->canvas;
    int w = MIN(width - 4, 62), h = MIN(MAX(0, height - 5), 16);
    int x = (width - w) / 2, y = top + MAX(0, (height - h - 4) / 2);
    if (h >= 4) {
        label(c, x, y, 2, EDGE, false, "⌜");
        label(c, x + w - 1, y, 1, EDGE, false, "⌝");
        amphitheatre(c, x + 1, y, w - 2, h, reveal);
        label(c, x, y + h - 1, 1, EDGE, false, "⌞");
        label(c, x + w - 1, y + h - 1, 1, EDGE, false, "⌟");
        y += h;
    }
    label(c, MAX(1, (width - 20) / 2), y, width - 2, BRASS, true, "C O L O S S E U M");
    if (y + 2 < top + height) {
        label(c, MAX(1, (width - 31) / 2), y + 2, width - 2, MARBLE, false,
              "/demo   Play the first trace");
    }
    if (y + 3 < top + height) {
        label(c, MAX(1, (width - 31) / 2), y + 3, width - 2, MUTED, false,
              "/read   Inspect a workspace file");
    }
}
static void inspector(UI *u, int x, int width, int height) {
    Canvas *c = &u->canvas;
    rect(c, x, 3, width, height, SLAB);
    int left = x + 2, w = width - 4;
    label(c, left, 4, w, BRASS, true, "Session details");
    label(c, left, 6, w, MUTED, false, "Workspace");
    label(c, left, 7, w, MARBLE, false, u->project);
    label(c, left, 9, w, MUTED, false, "Message source");
    label(c, left, 10, w, PATINA, false, u->demo_due ? "◉  Recorded trace" : "◇  Local input");
    if (height < 13) {
        return;
    }
    g_autoptr(GPtrArray) rows = g_ptr_array_new_with_free_func(g_free);
    plan_rows(u, rows, w);
    for (int i = 0; i < (int)rows->len && 13 + i < 3 + height - 1; i++) {
        Row *r = rows->pdata[i];
        label(c, left, 13 + i, w, r->color, r->bold, r->text);
    }
}
static void overlays(UI *u, int base, int width, gint64 now) {
    Canvas *c = &u->canvas;
    int list[32], n = palette(u, list);
    if (n) {
        if (!u->palette_opened) {
            u->palette_opened = now;
        }
        int shown = MIN(n, MIN(7, base - 4)), sel = MIN(u->selection, n - 1);
        if (u->motion) {
            double remaining = 1. - CLAMP((now - u->palette_opened) / 160000., 0., 1.);
            shown = MAX(1, shown - (int)(shown * remaining * remaining));
        }
        int start = MAX(0, sel - shown + 1);
        int y = base - shown - 2, w = MIN(width - 2, 65);
        rect(c, 1, y, w, shown + 2, RECESS);
        label(c, 3, y, w - 3, PATINA, true, "Commands");
        for (int i = 0; i < shown; i++) {
            const Command *cmd = &commands[list[start + i]];
            bool selected = start + i == sel;
            if (selected) {
                rect(c, 1, y + i + 1, w, 1, EDGE);
            }
            label(c, 2, y + i + 1, 2, BRASS, true, selected ? "›" : " ");
            label(c, 4, y + i + 1, 12, MARBLE, selected, cmd->name);
            label(c, 16, y + i + 1, w - 16, selected ? MARBLE : MUTED, false, cmd->description);
        }
        label(c, 3, base - 1, w - 3, MUTED, false, "↑↓ select   Enter use   Esc close");
    } else {
        u->palette_opened = 0;
        if (!u->notice) {
            return;
        }
        int w = MIN(width - 2, 72);
        g_autoptr(GPtrArray) lines = g_ptr_array_new_with_free_func(g_free);
        wrap(lines, u->notice, w - 4, MARBLE);
        int h = MIN((int)lines->len, base - 3), y = base - h - 1;
        rect(c, 1, y, w, h + 1, RECESS);
        for (int i = 0; i < h; i++) {
            Row *r = lines->pdata[i];
            label(c, 3, y + i, w - 4, i ? MARBLE : BRASS, i == 0, r->text);
        }
        label(c, 3, base - 1, w - 4, MUTED, false, "Esc close");
    }
}
static void composer(UI *u, int y, int width, gint64 now) {
    Canvas *c = &u->canvas;
    rect(c, 1, y, width - 2, 3, SLAB);
    rect(c, 1, y, 1, 3, u->motion && now - u->flash < 320000 ? MARBLE : BRASS);
    if (u->demo_due) {
        // The rail measures replay time within the current recorded turn.
        int rail = MIN(32, width / 3);
        double step = u->motion ? CLAMP(1. - (u->demo_due - now) / 780000., 0., 1.) : 0.;
        int filled = CLAMP((int)((u->demo_step - 1 + step) * rail / 4.), 0, rail);
        rect(c, width - rail - 2, y, rail, 1, RECESS);
        rect(c, width - rail - 2, y, filled, 1, EDGE);
        if (filled < rail) {
            label(c, width - rail - 2 + filled, y, 1, PATINA, true, "━");
        }
    }
    label(c, 3, y + 1, 2, BRASS, true, "›");
    if (!u->input->len) {
        label(c, 5, y + 1, width - 7, MUTED, false, "Message, &block or /command");
        return;
    }
    const char *s = u->input->str, *cursor = s + u->cursor, *start = cursor;
    int before = 0;
    while (start > s) {
        const char *p = g_utf8_prev_char(start);
        if (*p == '\n' || before + cells(g_utf8_get_char(p)) > width - 9) {
            break;
        }
        before += cells(g_utf8_get_char(p));
        start = p;
    }
    const char *end = strchr(cursor, '\n');
    g_autofree char *visible = g_strndup(start, end ? (size_t)(end - start) : strlen(start));
    label(c, 5, y + 1, width - 7, MARBLE, false, visible);
    rect(c, 5 + before, y + 1, 1, 1, BRASS);
    if (*cursor && *cursor != '\n') {
        g_autofree char *ch = g_strndup(cursor, g_utf8_next_char(cursor) - cursor);
        label(c, 5 + before, y + 1, 2, INK, true, ch);
    }
    if (strchr(s, '\n')) {
        label(c, 5, y, width - 8, PATINA, false, "Multiline input");
    }
}
void view(UI *u, gint64 now) {
    Canvas *c = &u->canvas;
    int w = c->w, h = c->h;
    rect(c, 0, 0, w, h, INK);
    if (w < 28 || h < 12) {
        label(c, 0, 0, w, BRASS, true, "Colosseum needs 28×12 cells");
        return;
    }
    bool wide = w >= 88 && h >= 22;
    int side = wide ? CLAMP(w / 4, 25, 38) : 0, main = w - side;
    rect(c, 0, 0, w, 1, SLAB);
    label(c, 2, 0, 15, BRASS, true, "▟▙  Colosseum");
    g_autofree char *id = g_strdup_printf("/  %s   #%03d", u->project, u->session->id);
    label(c, 17, 0, w - 34, MUTED, false, id);
    label(c, w - 14, 0, 13, PATINA, true, "◇  local");
    label(c, 2, 2, 12, u->plan_view ? MUTED : MARBLE, !u->plan_view,
          u->plan_view ? "  Journal" : "▰ Journal");
    label(c, 15, 2, 12, u->plan_view ? MARBLE : MUTED, u->plan_view,
          u->plan_view ? "▰ Plan" : "  Plan");
    if (main >= 48 && *u->status) {
        const char *marks[] = {"◇◇◇◇", "◆◇◇◇", "◆◆◇◇", "◆◆◆◇", "◆◆◆◆"};
        g_autofree char *progress =
            g_strdup_printf("%s  %s", u->demo_due ? marks[u->demo_step] : "◈", u->status);
        label(c, 30, 2, main - 32, PATINA, false, progress);
    }
    int bottom = h - 4;
    if (wide) {
        inspector(u, main, side, bottom - 4);
    }
    if (!u->plan_view && !u->events->len) {
        welcome(u, main, 4, bottom - 5, u->motion ? (now - u->start) / 1150000. : 2.);
    } else {
        timeline(u, 2, 4, main - 4, bottom - 5);
    }
    composer(u, bottom, w, now);
    label(c, 2, h - 1, w - 3, MUTED, false,
          w < 62 ? "/ commands   Tab view   ^Q quit"
                 : "/ commands     Tab journal / plan     PgUp PgDn scroll     ^Q quit");
    overlays(u, bottom, w, now);
}
