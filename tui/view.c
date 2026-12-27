#include "ui.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#ifndef COLOSSEUM_VERSION
#define COLOSSEUM_VERSION "1.10.7"
#endif

typedef struct {
    const char *mark;
    char mark_buf[24];
    int color, ink, indent, turn;
    bool live;
    bool user, bold, selectable;
    int option;
    int cmd_id;    // non-zero for individually expandable commands or thinking blocks
    int img_slot;  // 1-based index into u->chat_image_paths for expanded &look thumbnails
    int img_row;   // 0..img_total-1 row offset inside thumbnail
    int img_total; // total reserved cell rows for this thumbnail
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
        row(rows, style, s, (size_t)(p - s), colors ? colors + (s - start) : NULL);
        style.mark = NULL;
        style.mark_buf[0] = '\0';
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
static bool hovered(const UI *u, int x, int y, int w) {
    return u->hover_y == y && u->hover_x >= x && u->hover_x < x + w && !u->selected.pressed;
}
static int text_display_cells(const char *text) {
    int total = 0;
    for (const char *p = text; p && *p; p = g_utf8_next_char(p)) {
        total += cells(g_utf8_get_char(p));
    }
    return total;
}
static void label_marquee(UI *u, int x, int y, int w, int color, bool bold, const char *text,
                          bool active_hover, gint64 now) {
    if (!text || !*text || w <= 0) {
        return;
    }
    int total = text_display_cells(text);
    if (total <= w) {
        label(&u->canvas, x, y, w, color, bold, text);
        return;
    }
    if (!active_hover || !u->motion) {
        if (w <= 1) {
            label(&u->canvas, x, y, w, color, bold, "…");
            return;
        }
        GString *clipped = g_string_sized_new(strlen(text) + 4);
        int used = 0;
        for (const char *p = text; *p; p = g_utf8_next_char(p)) {
            int cw = cells(g_utf8_get_char(p));
            if (used + cw > w - 1) {
                break;
            }
            const char *nx = g_utf8_next_char(p);
            g_string_append_len(clipped, p, (gssize)(nx - p));
            used += cw;
        }
        g_string_append(clipped, "…");
        label(&u->canvas, x, y, w, color, bold, clipped->str);
        g_string_free(clipped, true);
        return;
    }

    // Track continuous hover on this specific cell slot so small horizontal jiggles never reset scroll.
    guint64 key = ((guint64)(guint)(y + 1) << 24) ^ ((guint64)(guint)(x + 1) << 8) ^
                  (guint64)(total & 0xff);
    if (u->marquee_key != key) {
        u->marquee_key = key;
        u->marquee_since = now;
    }
    u->marquee_active = true;

    int overflow = total - w;
    double elapsed = MAX(0.0, (double)(now - u->marquee_since) / 1000000.0);
    double pause_s = 0.45;
    double speed = 11.0; // cells per second
    double travel_s = MAX(0.25, (double)overflow / speed);
    double cycle = 2.0 * (pause_s + travel_s);
    double t = fmod(elapsed, cycle);
    double pos = 0.0;
    if (t < pause_s) {
        pos = 0.0;
    } else if (t < pause_s + travel_s) {
        pos = ((t - pause_s) / travel_s) * overflow;
    } else if (t < 2.0 * pause_s + travel_s) {
        pos = (double)overflow;
    } else {
        pos = (1.0 - (t - 2.0 * pause_s - travel_s) / travel_s) * overflow;
    }
    int skip = CLAMP((int)lround(pos), 0, overflow);

    const char *p = text;
    int skipped = 0;
    while (*p && skipped < skip) {
        int cw = cells(g_utf8_get_char(p));
        skipped += cw;
        p = g_utf8_next_char(p);
    }
    GString *slice = g_string_sized_new((size_t)w * 4 + 8);
    if (skipped > skip) {
        // Wide glyph straddled the left clip edge: pad one space to keep smooth 1-cell panning.
        g_string_append_c(slice, ' ');
    }
    int used = skipped > skip ? 1 : 0;
    while (*p) {
        int cw = cells(g_utf8_get_char(p));
        if (used + cw > w) {
            break;
        }
        const char *nx = g_utf8_next_char(p);
        g_string_append_len(slice, p, (gssize)(nx - p));
        used += cw;
        p = nx;
    }
    label(&u->canvas, x, y, w, color, bold, slice->str);
    g_string_free(slice, true);
}
static void add_hit(UI *u, int x, int y, int w, HitAction action, int arg, const char *cmd,
                    bool hover_bg, bool modal_hit) {
    if (w <= 0 || y < 0 || y >= u->canvas.h) {
        return;
    }
    if (!modal_hit && u->page != CHAT) {
        return;
    }
    Hit h = {.x = x, .y = y, .w = w, .arg = arg, .action = action, .cmd = cmd};
    g_array_append_val(u->hits, h);
    int matches[48];
    bool popup_open = u->page == CHAT && (u->notice || palette(u, matches) > 0 ||
                                          (u->mention_matches && u->mention_matches->len > 0));
    if (hover_bg && hovered(u, x, y, w) && (modal_hit || !popup_open)) {
        rect(&u->canvas, x, y, w, 1, BORDER);
    }
}
static void add_select_line(UI *u, int y, int x_start, int x_end, bool is_modal) {
    if (!u->select_lines || x_start > x_end) {
        return;
    }
    if (!is_modal && u->page != CHAT) {
        return;
    }
    SelectLine sl = {.y = y, .x_start = x_start, .x_end = x_end};
    g_array_append_val(u->select_lines, sl);
}
static void paint_row(UI *u, Row *r, int x, int y, int w, bool is_modal) {
    Style s = r->style;
    if (s.user) {
        const int *rgb = theme_get(u->canvas.theme)->rgb;
        rect_rgb(&u->canvas, x, y, w, 1, blend(rgb[INK], rgb[TEXT], .08));
        label(&u->canvas, x, y, 1, ACCENT, true, "▌");
    }
    if (s.option) {
        add_hit(u, x, y, w, HIT_ASK, s.option - 1, NULL, true, false);
    }
    if (s.turn) {
        add_hit(u, x, y, w, HIT_ACTIVITY, s.turn, NULL, true, false);
    }
    if (s.cmd_id) {
        add_hit(u, x, y, w, HIT_CMD_TOGGLE, s.cmd_id, NULL, true, false);
    }
    if (s.selectable && r->len > 0 && w > s.indent) {
        add_select_line(u, y, x + s.indent, x + w - 1, is_modal);
    }
    if (s.live && u->work) {
        static const char *const spinner[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
        s.mark = spinner[u->motion ? (g_get_monotonic_time() / 80000) % G_N_ELEMENTS(spinner) : 0];
        s.ink = ACCENT;
    }
    const char *mark = s.mark_buf[0] ? s.mark_buf : s.mark;
    if (mark) {
        if (s.option && s.option == u->option + 1) {
            rect(&u->canvas, x, y, 2, 1, ACCENT);
            s.ink = INK;
        }
        label(&u->canvas, x, y, s.indent, s.ink, !s.mark_buf[0], mark);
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
static void todo_rows(UI *u, GPtrArray *rows, int width, bool selectable) {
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
        Style style = {
            .indent = 3, .color = TEXT, .ink = MUTED, .mark = "○", .selectable = selectable};
        if (state == '~') {
            style.mark = "◐";
            style.ink = ACCENT;
        }
        if (state == 'x') {
            style.mark = "✓";
            style.ink = ADDED;
            style.color = MUTED;
        }
        wrap(rows, *p + 4, width, style);
    }
}
static void activity_rows(UI *u, GPtrArray *details, GPtrArray *rows, int width);
static char *duration(gint64 us) {
    if (us < 1000) {
        return g_strdup("<1ms");
    }
    if (us < G_USEC_PER_SEC) {
        return g_strdup_printf("%" G_GINT64_FORMAT "ms", us / 1000);
    }
    if (us < 10 * G_USEC_PER_SEC) {
        return g_strdup_printf("%.1fs", us / (double)G_USEC_PER_SEC);
    }
    return g_strdup_printf("%" G_GINT64_FORMAT "s", us / G_USEC_PER_SEC);
}
static void status_row(UI *u, GPtrArray *rows, const ChatEntry *e, int width, bool live,
                       gint64 now) {
    const char *dots =
        (live || e->explicit_status) &&
                !(g_str_has_suffix(e->status, "...") || g_str_has_suffix(e->status, "…"))
            ? "..."
            : "";
    g_autofree char *time = e->elapsed_us ? duration(e->elapsed_us) : NULL;
    g_autofree char *line =
        e->counts || time
            ? g_strdup_printf("%s%s (%s%s%s)", e->status, dots, e->counts ? e->counts : "",
                              e->counts && time ? ", " : "", time ? time : "")
            : g_strconcat(e->status, dots, NULL);
    const char *mark = e->details ? "▾" : e->turn ? "▸" : "·";
    int ink = (e->has_error && !e->explicit_status) ? REMOVED : (e->turn ? ACCENT : MUTED);
    int color = (e->has_error && !e->explicit_status && !e->details) ? REMOVED : MUTED;
    wrap(rows, line, width,
         (Style){.mark = mark,
                 .color = color,
                 .ink = ink,
                 .indent = 3,
                 .turn = e->turn,
                 .live = live,
                 .selectable = false});
    if (e->details) {
        guint start = rows->len;
        for (guint i = 0; i < e->details->len; i++) {
            activity_rows(u, e->details->pdata[i], rows, width);
        }
        if (u->motion && e->turn == u->reveal_turn && now - u->reveal_start < 220000) {
            double p = CLAMP((now - u->reveal_start) / 220000., 0., 1.);
            g_ptr_array_set_size(rows, start + (guint)ceil((rows->len - start) * p * (2 - p)));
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
static void subagent_chat_rows(UI *u, GPtrArray *rows, int width, gint64 now) {
    SubAgentChatView *cv = u->subagent_chat;
    if (!cv) {
        wrap(rows, "Subagent transcript unavailable.", width, (Style){.color = MUTED, .indent = 3});
        return;
    }
    const SubAgentSnapshot *meta = cv->meta;
    bool working = meta && meta->state == SUB_STATE_WORKING;
    if (cv->events && cv->events->len > 0) {
        for (guint i = 0; i < cv->events->len; ) {
            const Event *e = cv->events->pdata[i];
            if (!e->kind) {
                i++;
                continue;
            }
            if (g_str_equal(e->kind, "user")) {
                g_autofree char *hdr = e->turn == 0
                                           ? g_strdup("Brief")
                                           : g_strdup_printf("Parent message (step %d)", e->turn);
                wrap(rows, hdr, width,
                     (Style){.color = ACCENT, .indent = 3, .bold = true, .selectable = false});
                wrap(rows, e->body ? e->body : "", width,
                     (Style){.color = TEXT, .indent = 3, .user = true, .selectable = true});
                i++;
            } else if (g_str_equal(e->kind, "reasoning") || g_str_equal(e->kind, "thoughts")) {
                if (u->config && !u->config->show_thoughts) {
                    i++;
                    continue;
                }
                const char *heading = g_str_equal(e->kind, "reasoning") ? "Thinking" : "Thoughts";
                const char *body = e->body ? e->body : "";
                bool long_body = strlen(body) > 420;
                int th_key = 0x40000000 | ((e->id ^ 0x05555555) & 0x0fffffff);
                bool folded = long_body && u->expanded_cmds &&
                              g_hash_table_contains(u->expanded_cmds, GINT_TO_POINTER(th_key));
                bool open = !folded;
                if (long_body) {
                    glong chars = g_utf8_strlen(body, -1);
                    g_autofree char *hdr =
                        open ? g_strdup_printf("%s (%ld chars · click to fold)", heading, chars)
                             : g_strdup_printf("%s (%ld chars · click to expand)", heading, chars);
                    wrap(rows, hdr, width,
                         (Style){.mark = open ? "▾" : "▸",
                                 .color = MUTED,
                                 .ink = ACCENT,
                                 .indent = 3,
                                 .bold = true,
                                 .cmd_id = th_key});
                } else {
                    wrap(rows, heading, width,
                         (Style){.mark = "◇", .color = MUTED, .ink = MUTED, .indent = 3, .bold = true});
                }
                if (open && *body) {
                    wrap(rows, body, width,
                         (Style){.color = MUTED, .indent = 5, .selectable = true});
                }
                i++;
            } else if (g_str_equal(e->kind, "say")) {
                formatted(rows, e->body ? e->body : "", width,
                          (Style){.mark = "●",
                                  .color = TEXT,
                                  .ink = ACCENT,
                                  .indent = 3,
                                  .selectable = true},
                          true);
                i++;
            } else if (g_str_equal(e->kind, "status") || g_str_equal(e->kind, "command") ||
                       g_str_equal(e->kind, "out") || g_str_equal(e->kind, "err") ||
                       g_str_equal(e->kind, "aborted")) {
                int step = e->turn;
                const char *st_label = NULL;
                gint64 el_us = 0;
                int act_n = 0;
                bool has_err = false;
                g_autoptr(GPtrArray) step_evs = g_ptr_array_new();
                guint j = i;
                while (j < cv->events->len) {
                    Event *se = cv->events->pdata[j];
                    if (se->turn != step || !se->kind) {
                        break;
                    }
                    if (!g_str_equal(se->kind, "status") && !g_str_equal(se->kind, "command") &&
                        !g_str_equal(se->kind, "out") && !g_str_equal(se->kind, "err") &&
                        !g_str_equal(se->kind, "aborted")) {
                        break;
                    }
                    if (g_str_equal(se->kind, "status")) {
                        st_label = se->body;
                    } else {
                        g_ptr_array_add(step_evs, se);
                        if (g_str_equal(se->kind, "out") || g_str_equal(se->kind, "err")) {
                            act_n++;
                            if (g_str_equal(se->kind, "err")) {
                                has_err = true;
                            }
                            el_us = MAX(el_us, se->elapsed_us);
                        }
                    }
                    j++;
                }
                int step_key = 0x20000000 | (step & 0x0fffffff);
                bool open = u->expanded_cmds &&
                            g_hash_table_contains(u->expanded_cmds, GINT_TO_POINTER(step_key));
                g_autofree char *dt = el_us ? duration(el_us) : NULL;
                g_autofree char *hdr =
                    st_label && *st_label
                        ? g_strdup_printf("%s (%d action%s%s%s)", st_label, act_n,
                                          act_n == 1 ? "" : "s", dt ? ", " : "", dt ? dt : "")
                        : g_strdup_printf("Step %d (%d action%s%s%s)", step, act_n,
                                          act_n == 1 ? "" : "s", dt ? ", " : "", dt ? dt : "");
                wrap(rows, hdr, width,
                     (Style){.mark = open ? "▾" : "▸",
                             .color = has_err ? REMOVED : MUTED,
                             .ink = has_err ? REMOVED : ACCENT,
                             .indent = 3,
                             .cmd_id = step_evs->len > 0 ? step_key : 0,
                             .selectable = false});
                if (open && step_evs->len > 0) {
                    activity_rows(u, step_evs, rows, width);
                }
                i = j;
            } else {
                i++;
            }
            if (i < cv->events->len || working) {
                gap(rows);
            }
        }
    } else if (!working) {
        wrap(rows, "No transcript events recorded for this subagent.", width,
             (Style){.color = MUTED, .indent = 3});
    }
    if (working) {
        if (u->config && u->config->show_thoughts && cv->live_reasoning && *cv->live_reasoning) {
            wrap(rows, "Thinking", width,
                 (Style){.mark = "◇", .color = MUTED, .ink = ACCENT, .indent = 3, .bold = true});
            wrap(rows, cv->live_reasoning, width,
                 (Style){.color = MUTED, .indent = 5, .selectable = true});
            gap(rows);
        }
        g_autofree char *st =
            (cv->live_tool_name && *cv->live_tool_name)
                ? g_strdup_printf("&%s%s%s", cv->live_tool_name,
                                  (cv->live_tool_arg && *cv->live_tool_arg) ? " " : "",
                                  (cv->live_tool_arg && *cv->live_tool_arg) ? cv->live_tool_arg
                                                                            : "")
                : g_strdup(cv->live_status && *cv->live_status ? cv->live_status : "Working");
        status_row(u, rows, &(ChatEntry){.status = st}, width, true, now);
    }
}

static void chat_rows(UI *u, GPtrArray *rows, int width, gint64 now) {
    if (u->viewing_subagent_name) {
        subagent_chat_rows(u, rows, width, now);
        return;
    }
    for (guint i = 0; i < u->entries->len; i++) {
        ChatEntry *entry = &g_array_index(u->entries, ChatEntry, i);
        const Event *e = entry->message;
        if (e) {
            if (!strcmp(e->kind, "user")) {
                wrap(rows, e->body, width,
                     (Style){.color = TEXT, .indent = 3, .user = true, .selectable = true});
            } else if (!strcmp(e->kind, "compact")) {
                const char *nl = strchr(e->body, '\n');
                if (nl && nl[1]) {
                    g_autofree char *first = g_strndup(e->body, (size_t)(nl - e->body));
                    int cp_key = 0x50000000 | (e->id & 0x0fffffff);
                    bool open = u->expanded_cmds &&
                                g_hash_table_contains(u->expanded_cmds, GINT_TO_POINTER(cp_key));
                    g_autofree char *hdr = g_strdup_printf(
                        "%s  (click to %s summary)", first, open ? "hide" : "inspect");
                    wrap(rows, hdr, width,
                         (Style){.mark = open ? "▾" : "▸",
                                 .color = ACCENT,
                                 .ink = ACCENT,
                                 .indent = 3,
                                 .bold = true,
                                 .cmd_id = cp_key});
                    if (open) {
                        formatted(rows, nl + 1, width,
                                  (Style){.indent = 5, .selectable = true}, true);
                    }
                } else {
                    wrap(rows, e->body, width,
                         (Style){.mark = "⟳", .color = ACCENT, .ink = ACCENT, .indent = 3, .bold = true});
                }
            } else if (!strcmp(e->kind, "reasoning") || !strcmp(e->kind, "thoughts")) {
                const char *heading = !strcmp(e->kind, "reasoning") ? "Thinking" : "Thoughts";
                size_t blen = strlen(e->body);
                bool long_body = blen > 420;
                int th_key = 0x40000000 | (e->id & 0x3fffffff);
                bool folded = long_body && u->expanded_cmds &&
                              g_hash_table_contains(u->expanded_cmds, GINT_TO_POINTER(th_key));
                bool open = !folded;
                if (long_body) {
                    glong chars = g_utf8_strlen(e->body, -1);
                    g_autofree char *hdr =
                        open ? g_strdup_printf("%s (%ld chars · click to fold)", heading, chars)
                             : g_strdup_printf("%s (%ld chars · click to expand)", heading, chars);
                    wrap(rows, hdr, width,
                         (Style){.mark = open ? "▾" : "▸",
                                 .color = MUTED,
                                 .ink = ACCENT,
                                 .indent = 3,
                                 .bold = true,
                                 .cmd_id = th_key});
                } else {
                    wrap(rows, heading, width,
                         (Style){.mark = "◇",
                                 .color = MUTED,
                                 .ink = MUTED,
                                 .indent = 3,
                                 .bold = true});
                }
                if (open) {
                    wrap(rows, e->body, width,
                         (Style){.color = MUTED, .indent = 5, .selectable = true});
                }
            } else if (!strcmp(e->kind, "say")) {
                // Clean, crisp Markdown rendering (no choppy typewriter replay!).
                bool fading = u->motion && u->fade_turn == e->turn && u->fade_start &&
                              now - u->fade_start < 160000;
                if (fading) {
                    u->animating = true;
                }
                formatted(rows, e->body, width,
                          (Style){.mark = "●",
                                  .color = fading ? MUTED : TEXT,
                                  .ink = fading ? ACCENT : MUTED,
                                  .indent = 3,
                                  .selectable = true},
                          true);
                if (e->cycle_us) {
                    g_autofree char *time = duration(e->cycle_us);
                    g_autofree char *footer = g_strconcat("Cycle · ", time, NULL);
                    wrap(rows, footer, width,
                         (Style){.indent = 3, .color = MUTED, .selectable = false});
                }
            } else if (!strcmp(e->kind, "ask")) {
                if (e->answer) {
                    g_autofree char *question = question_title(e);
                    wrap(rows, question, width,
                         (Style){.mark = "?",
                                 .ink = MUTED,
                                 .color = MUTED,
                                 .indent = 3,
                                 .selectable = true});
                    wrap(rows, e->answer, width,
                         (Style){.mark = "↳",
                                 .ink = ACCENT,
                                 .color = TEXT,
                                 .indent = 3,
                                 .selectable = true});
                } else {
                    wrap(rows, "Asked a question", width,
                         (Style){.mark = "→", .ink = MUTED, .color = MUTED, .indent = 3});
                }
            } else if (!strcmp(e->kind, "partial")) {
                const char *body = strchr(e->body, ' ');
                g_autofree char *partial =
                    g_strdup_printf("%s  (incomplete)", body ? body + 1 : e->body);
                wrap(rows, partial, width,
                     (Style){.mark = "◌",
                             .color = MUTED,
                             .ink = ACCENT,
                             .indent = 3,
                             .selectable = true});
            }
        } else {
            status_row(u, rows, entry, width, false, now);
        }
        if (i + 1 < u->entries->len || u->work) {
            gap(rows);
        }
    }
    if (u->work) {
        if (u->config && u->config->show_thoughts && u->live_reasoning && *u->live_reasoning) {
            wrap(rows, "Thinking", width,
                 (Style){.mark = "◇", .color = MUTED, .ink = ACCENT, .indent = 3, .bold = true});
            wrap(rows, u->live_reasoning, width,
                 (Style){.color = MUTED, .indent = 5, .selectable = true});
            gap(rows);
        }
        // Render streamed &say BEFORE live status/subagents so the live layout matches
        // the committed chat_project() order with zero stray block appearing above &say.
        if (u->live_say && *u->live_say) {
            formatted(rows, u->live_say, width,
                      (Style){.mark = "●",
                              .color = TEXT,
                              .ink = ACCENT,
                              .indent = 3,
                              .selectable = true},
                      true);
            if ((u->status && *u->status) || (u->subagents && u->subagents->len > 0)) {
                gap(rows);
            }
        }
        if (u->status && *u->status) {
            status_row(u, rows, &(ChatEntry){.status = u->status}, width, true, now);
            gap(rows);
        }
        if (u->subagents && u->subagents->len > 0) {
            int active_shown = 0;
            for (guint si = 0; si < u->subagents->len && active_shown < 4; si++) {
                const SubAgentSnapshot *sub = u->subagents->pdata[si];
                if (sub->state != SUB_STATE_WORKING) {
                    continue;
                }
                gint64 el_us = sub->started_us ? MAX(0, now - sub->started_us) : 0;
                g_autofree char *dt = duration(el_us);
                const char *st = (sub->live_status && *sub->live_status) ? sub->live_status : "working";
                g_autofree char *rtag =
                    sub->review_round > 0
                        ? g_strdup_printf("%s#%d", sub->role ? sub->role : "review",
                                          sub->review_round)
                        : g_strdup(sub->role ? sub->role : "work");
                g_autofree char *line = g_strdup_printf("%s [%s] · %s (%s)", sub->name, rtag, st, dt);
                wrap(rows, line, width,
                     (Style){.mark = "  ◉",
                             .color = MUTED,
                             .ink = ACCENT,
                             .indent = 5,
                             .selectable = false});
                active_shown++;
            }
            if (active_shown > 0) {
                gap(rows);
            }
        }
    }
}
typedef struct {
    char op; // ' ', '-', '+'
    int ln;
    char *text;
} TuiDiffRow;

static void tui_diff_row_clear(gpointer p) {
    TuiDiffRow *r = p;
    g_free(r->text);
}

static void render_tui_diff_row(GPtrArray *rows, const TuiDiffRow *dr, int width,
                                const char *cur_lang) {
    bool is_add = (dr->op == '+');
    bool is_del = (dr->op == '-');
    Style st = {
        .color = is_add ? ADDED : (is_del ? REMOVED : TEXT),
        .ink = is_add ? ADDED : (is_del ? REMOVED : MUTED),
        .indent = 9,
        .selectable = true,
    };
    g_snprintf(st.mark_buf, sizeof st.mark_buf, "%4d %c │", dr->ln,
               is_add ? '+' : (is_del ? '-' : ' '));
    const char *code = dr->text ? dr->text : "";
    if (!*code) {
        row(rows, st, "", 0, NULL);
    } else {
        g_autoptr(RichText) rich = rich_text_for(code, cur_lang);
        wrap_spans(rows, rich->text->str, width, st, rich->styles->data);
    }
}

static void flush_tui_diff_rows(GPtrArray *rows, GArray *buf, int width, const char *cur_lang,
                                bool is_search_replace) {
    if (!buf || buf->len == 0) {
        return;
    }
    guint n = buf->len;
    const guint ctx = 3;
    guint i = 0;
    while (i < n) {
        TuiDiffRow *dr = &g_array_index(buf, TuiDiffRow, i);
        if (dr->op != ' ') {
            render_tui_diff_row(rows, dr, width, cur_lang);
            i++;
            continue;
        }
        guint j = i;
        while (j < n && g_array_index(buf, TuiDiffRow, j).op == ' ') {
            j++;
        }
        guint run = j - i;
        bool at_start = (i == 0);
        bool at_end = (j == n);
        bool has_changes = !(at_start && at_end);
        if (!has_changes) {
            if (run > 6) {
                for (guint k = 0; k < ctx; k++) {
                    render_tui_diff_row(rows, &g_array_index(buf, TuiDiffRow, i + k), width,
                                        cur_lang);
                }
                g_autofree char *msg =
                    g_strdup_printf("··· %u unchanged lines ···", run - ctx * 2);
                wrap(rows, msg, width, (Style){.color = MUTED, .indent = 9, .selectable = false});
                for (guint k = j - ctx; k < j; k++) {
                    render_tui_diff_row(rows, &g_array_index(buf, TuiDiffRow, k), width, cur_lang);
                }
            } else {
                for (guint k = i; k < j; k++) {
                    render_tui_diff_row(rows, &g_array_index(buf, TuiDiffRow, k), width, cur_lang);
                }
            }
        } else if (is_search_replace && (at_start || at_end) && run > 4) {
            if (at_start) {
                g_autofree char *msg = g_strdup_printf("··· %u unchanged lines ···", run - ctx);
                wrap(rows, msg, width, (Style){.color = MUTED, .indent = 9, .selectable = false});
                for (guint k = j - ctx; k < j; k++) {
                    render_tui_diff_row(rows, &g_array_index(buf, TuiDiffRow, k), width, cur_lang);
                }
            } else {
                for (guint k = i; k < i + ctx; k++) {
                    render_tui_diff_row(rows, &g_array_index(buf, TuiDiffRow, k), width, cur_lang);
                }
                g_autofree char *msg = g_strdup_printf("··· %u unchanged lines ···", run - ctx);
                wrap(rows, msg, width, (Style){.color = MUTED, .indent = 9, .selectable = false});
            }
        } else if (!at_start && !at_end && run > 6) {
            for (guint k = i; k < i + ctx; k++) {
                render_tui_diff_row(rows, &g_array_index(buf, TuiDiffRow, k), width, cur_lang);
            }
            g_autofree char *msg = g_strdup_printf("··· %u unchanged lines ···", run - ctx * 2);
            wrap(rows, msg, width, (Style){.color = MUTED, .indent = 9, .selectable = false});
            for (guint k = j - ctx; k < j; k++) {
                render_tui_diff_row(rows, &g_array_index(buf, TuiDiffRow, k), width, cur_lang);
            }
        } else {
            for (guint k = i; k < j; k++) {
                render_tui_diff_row(rows, &g_array_index(buf, TuiDiffRow, k), width, cur_lang);
            }
        }
        i = j;
    }
    g_array_set_size(buf, 0);
}

static void patch_rows_lang(GPtrArray *rows, const char *body, int width, bool numbered,
                            const char *lang_hint) {
    g_auto(GStrv) lines = g_strsplit(body ? body : "", "\n", -1);
    int old_ln = 1, new_ln = 1;
    g_autofree char *cur_lang = g_strdup(lang_hint ? lang_hint : "");
    g_autoptr(GArray) hunk = g_array_new(false, true, sizeof(TuiDiffRow));
    g_array_set_clear_func(hunk, tui_diff_row_clear);
    for (char **p = lines; *p; p++) {
        const char *line = *p;
        if (numbered) {
            const char *tab = strchr(line, '\t');
            if (tab && g_ascii_isdigit((guchar)*line)) {
                line = tab + 1;
            }
        }
        if (g_str_has_prefix(line, "diff --git a/")) {
            flush_tui_diff_rows(rows, hunk, width, cur_lang, false);
            old_ln = 1;
            new_ln = 1;
            const char *bp = strstr(line, " b/");
            if (bp && bp[3]) {
                g_free(cur_lang);
                cur_lang = g_strdup(bp + 3);
            }
            wrap(rows, line, width, (Style){.color = ACCENT, .indent = 2, .selectable = true});
            continue;
        }
        if (g_str_has_prefix(line, "+++ ")) {
            flush_tui_diff_rows(rows, hunk, width, cur_lang, false);
            const char *fp = line + 4;
            if (g_str_has_prefix(fp, "b/")) {
                fp += 2;
            }
            if (*fp && !g_str_equal(fp, "/dev/null")) {
                g_free(cur_lang);
                cur_lang = g_strdup(fp);
            }
            wrap(rows, line, width, (Style){.color = MUTED, .indent = 2, .selectable = true});
            continue;
        }
        if (g_str_has_prefix(line, "--- ")) {
            flush_tui_diff_rows(rows, hunk, width, cur_lang, false);
            wrap(rows, line, width, (Style){.color = MUTED, .indent = 2, .selectable = true});
            continue;
        }
        if (g_str_has_prefix(line, "@@")) {
            flush_tui_diff_rows(rows, hunk, width, cur_lang, false);
            int o = 0, n = 0;
            if (sscanf(line, "@@ -%d", &o) == 1) {
                old_ln = o;
                const char *plus = strchr(line, '+');
                if (plus && sscanf(plus, "+%d", &n) == 1) {
                    new_ln = n;
                }
            }
            wrap(rows, line, width, (Style){.color = ACCENT, .indent = 2, .selectable = true});
            continue;
        }
        if (!*line) {
            // Ignore trailing empty split element after final newline.
            if (!p[1]) {
                continue;
            }
            TuiDiffRow dr = {.op = ' ', .ln = new_ln++, .text = g_strdup("")};
            old_ln++;
            g_array_append_val(hunk, dr);
            continue;
        }
        bool is_add = (*line == '+');
        bool is_del = (*line == '-');
        char op = is_add ? '+' : (is_del ? '-' : ' ');
        int ln_num = 0;
        if (is_add) {
            ln_num = new_ln++;
        } else if (is_del) {
            ln_num = old_ln++;
        } else {
            ln_num = new_ln++;
            old_ln++;
        }
        const char *code = (is_add || is_del || *line == ' ') ? line + 1 : line;
        TuiDiffRow dr = {.op = op, .ln = ln_num, .text = g_strdup(code)};
        g_array_append_val(hunk, dr);
    }
    flush_tui_diff_rows(rows, hunk, width, cur_lang, false);
}
static void patch_rows(GPtrArray *rows, const char *body, int width, bool numbered) {
    patch_rows_lang(rows, body, width, numbered, NULL);
}
static int count_lines_in(const char *s) {
    if (!s || !*s) {
        return 0;
    }
    int n = 1;
    for (const char *p = s; *p; p++) {
        if (*p == '\n') {
            n++;
        }
    }
    return n;
}
static void formatted_numbered_lang(GPtrArray *rows, const char *s, int width,
                                    const char *lang_hint) {
    g_autoptr(RichText) rich = rich_text_for(s, lang_hint);
    char *buf = rich->text->str;
    size_t total_bytes = rich->text->len;
    size_t eff_bytes =
        (total_bytes > 0 && buf[total_bytes - 1] == '\n') ? total_bytes - 1 : total_bytes;
    int total_ln = 1;
    for (size_t i = 0; i < eff_bytes; i++) {
        if (buf[i] == '\n') {
            total_ln++;
        }
    }
    int digits = total_ln >= 1000 ? 4 : (total_ln >= 100 ? 3 : 2);
    size_t pos = 0;
    for (int ln = 1; ln <= total_ln; ln++) {
        size_t end = pos;
        while (end < eff_bytes && buf[end] != '\n') {
            end++;
        }
        Style st = {.ink = MUTED, .indent = digits + 5, .selectable = true};
        g_snprintf(st.mark_buf, sizeof st.mark_buf, "  %*d │", digits, ln);
        if (end == pos) {
            row(rows, st, "", 0, NULL);
        } else {
            char saved = buf[end];
            buf[end] = '\0';
            wrap_spans(rows, buf + pos, width, st, rich->styles->data + pos);
            buf[end] = saved;
        }
        pos = (end < eff_bytes) ? end + 1 : eff_bytes;
    }
}
static void formatted_read_rows(GPtrArray *rows, const char *s, int width, const char *lang_hint) {
    g_auto(GStrv) lines = g_strsplit(s ? s : "", "\n", -1);
    int nlines = (int)g_strv_length(lines);
    if (nlines > 1 && !*lines[nlines - 1]) {
        nlines--;
    }
    int numbered = 0;
    for (int i = 0; i < nlines; i++) {
        const char *tab = strchr(lines[i], '\t');
        if (tab && tab > lines[i] && g_ascii_isdigit((guchar)lines[i][0])) {
            numbered++;
        }
    }
    if (numbered < MAX(1, nlines / 2)) {
        g_autoptr(RichText) rich = rich_text_for(s, lang_hint);
        wrap_spans(rows, rich->text->str, width, (Style){.indent = 2, .selectable = true},
                   rich->styles->data);
        return;
    }
    for (int i = 0; i < nlines; i++) {
        const char *line = lines[i];
        const char *tab = strchr(line, '\t');
        if (tab && tab > line && g_ascii_isdigit((guchar)line[0])) {
            int ln = atoi(line);
            const char *code = tab + 1;
            Style st = {.ink = MUTED, .indent = 9, .selectable = true};
            g_snprintf(st.mark_buf, sizeof st.mark_buf, "  %4d │", ln);
            if (!*code) {
                row(rows, st, "", 0, NULL);
            } else {
                g_autoptr(RichText) rich = rich_text_for(code, lang_hint);
                wrap_spans(rows, rich->text->str, width, st, rich->styles->data);
            }
        } else {
            g_autoptr(RichText) rich = rich_text_for(line, lang_hint);
            wrap_spans(rows, rich->text->str, width, (Style){.indent = 2, .selectable = true},
                       rich->styles->data);
        }
    }
}
static GArray *parse_edit_start_lines(const char *res_head) {
    GArray *starts = g_array_new(false, false, sizeof(int));
    if (!res_head || !*res_head) {
        return starts;
    }
    const char *lp = strrchr(res_head, '(');
    if (!lp) {
        return starts;
    }
    const char *p = lp + 1;
    while (*p && *p != ')') {
        if (*p == 'L' && g_ascii_isdigit((guchar)p[1])) {
            char *end = NULL;
            long v = strtol(p + 1, &end, 10);
            if (v > 0 && v < 10000000) {
                int iv = (int)v;
                g_array_append_val(starts, iv);
            }
            p = end ? end : p + 1;
        } else {
            p++;
        }
    }
    return starts;
}

static void emit_edit_pair_diff(GPtrArray *rows, GPtrArray *old_lines, GPtrArray *new_lines,
                                int start_ln, int width, const char *lang_hint) {
    size_t old_n = old_lines->len;
    size_t new_n = new_lines->len;
    size_t prefix = 0;
    while (prefix < old_n && prefix < new_n &&
           g_str_equal((const char *)old_lines->pdata[prefix],
                       (const char *)new_lines->pdata[prefix])) {
        prefix++;
    }
    size_t suffix = 0;
    while (suffix < (old_n - prefix) && suffix < (new_n - prefix) &&
           g_str_equal((const char *)old_lines->pdata[old_n - 1 - suffix],
                       (const char *)new_lines->pdata[new_n - 1 - suffix])) {
        suffix++;
    }
    g_autoptr(GArray) out = g_array_new(false, true, sizeof(TuiDiffRow));
    g_array_set_clear_func(out, tui_diff_row_clear);

    int oln = start_ln;
    int nln = start_ln;
    for (size_t i = 0; i < prefix; i++) {
        TuiDiffRow dr = {.op = ' ', .ln = nln++, .text = g_strdup(old_lines->pdata[i])};
        oln++;
        g_array_append_val(out, dr);
    }

    size_t m = old_n - prefix - suffix;
    size_t k = new_n - prefix - suffix;
    if (m > 0 && k > 0 && m * k <= 65536) {
        size_t cols = k + 1;
        int *dp = g_new0(int, (m + 1) * cols);
        for (size_t i = m; i-- > 0;) {
            const char *ol = old_lines->pdata[prefix + i];
            for (size_t j = k; j-- > 0;) {
                const char *nl = new_lines->pdata[prefix + j];
                if (g_str_equal(ol, nl)) {
                    dp[i * cols + j] = dp[(i + 1) * cols + (j + 1)] + 1;
                } else {
                    int a = dp[(i + 1) * cols + j];
                    int b = dp[i * cols + (j + 1)];
                    dp[i * cols + j] = a >= b ? a : b;
                }
            }
        }
        size_t i = 0, j = 0;
        while (i < m && j < k) {
            const char *ol = old_lines->pdata[prefix + i];
            const char *nl = new_lines->pdata[prefix + j];
            if (g_str_equal(ol, nl)) {
                TuiDiffRow dr = {.op = ' ', .ln = nln++, .text = g_strdup(ol)};
                oln++;
                g_array_append_val(out, dr);
                i++;
                j++;
            } else if (dp[(i + 1) * cols + j] >= dp[i * cols + (j + 1)]) {
                TuiDiffRow dr = {.op = '-', .ln = oln++, .text = g_strdup(ol)};
                g_array_append_val(out, dr);
                i++;
            } else {
                TuiDiffRow dr = {.op = '+', .ln = nln++, .text = g_strdup(nl)};
                g_array_append_val(out, dr);
                j++;
            }
        }
        while (i < m) {
            TuiDiffRow dr = {.op = '-', .ln = oln++, .text = g_strdup(old_lines->pdata[prefix + i])};
            g_array_append_val(out, dr);
            i++;
        }
        while (j < k) {
            TuiDiffRow dr = {.op = '+', .ln = nln++, .text = g_strdup(new_lines->pdata[prefix + j])};
            g_array_append_val(out, dr);
            j++;
        }
        g_free(dp);
    } else {
        for (size_t i = 0; i < m; i++) {
            TuiDiffRow dr = {.op = '-', .ln = oln++, .text = g_strdup(old_lines->pdata[prefix + i])};
            g_array_append_val(out, dr);
        }
        for (size_t j = 0; j < k; j++) {
            TuiDiffRow dr = {.op = '+', .ln = nln++, .text = g_strdup(new_lines->pdata[prefix + j])};
            g_array_append_val(out, dr);
        }
    }

    for (size_t i = old_n - suffix; i < old_n; i++) {
        TuiDiffRow dr = {.op = ' ', .ln = nln++, .text = g_strdup(old_lines->pdata[i])};
        oln++;
        g_array_append_val(out, dr);
    }

    flush_tui_diff_rows(rows, out, width, lang_hint, true);
}

static void formatted_edit_rows(GPtrArray *rows, const char *s, int width, const char *lang_hint,
                                const char *res_head) {
    g_autoptr(GArray) starts = parse_edit_start_lines(res_head);
    g_auto(GStrv) lines = g_strsplit(s ? s : "", "\n", -1);
    int mode = 0; // 0=none, 1=del (&search), 2=add (&replace)
    guint pair_idx = 0;
    g_autoptr(GPtrArray) old_lines = g_ptr_array_new_with_free_func(g_free);
    g_autoptr(GPtrArray) new_lines = g_ptr_array_new_with_free_func(g_free);
    for (char **p = lines; *p; p++) {
        g_autofree char *trim = g_strstrip(g_strdup(*p));
        if (g_str_equal(trim, "&search")) {
            if (mode != 0) {
                int st = (pair_idx < starts->len) ? g_array_index(starts, int, pair_idx) : 1;
                emit_edit_pair_diff(rows, old_lines, new_lines, st, width, lang_hint);
                g_ptr_array_set_size(old_lines, 0);
                g_ptr_array_set_size(new_lines, 0);
                pair_idx++;
                wrap(rows, "────────────────────────────────", width,
                     (Style){.color = BORDER, .indent = 2, .selectable = false});
            }
            mode = 1;
            continue;
        }
        if (g_str_equal(trim, "&replace")) {
            mode = 2;
            continue;
        }
        if (mode == 1) {
            g_ptr_array_add(old_lines, g_strdup(*p));
        } else if (mode == 2) {
            g_ptr_array_add(new_lines, g_strdup(*p));
        } else {
            g_autoptr(RichText) rich = rich_text_for(*p, lang_hint);
            wrap_spans(rows, rich->text->str, width, (Style){.indent = 2, .selectable = true},
                       rich->styles->data);
        }
    }
    if (mode != 0 && (old_lines->len > 0 || new_lines->len > 0)) {
        int st = (pair_idx < starts->len) ? g_array_index(starts, int, pair_idx) : 1;
        emit_edit_pair_diff(rows, old_lines, new_lines, st, width, lang_hint);
    }
}
static char *resolve_look_path(const UI *u, const char *raw) {
    if (!raw || !*raw) {
        return NULL;
    }
    if (raw[0] == '~' && (raw[1] == '/' || raw[1] == '\\' || raw[1] == '\0')) {
        const char *home = g_get_home_dir();
        return (home && *home) ? g_strconcat(home, raw + 1, NULL) : g_strdup(raw);
    }
    if (raw[0] == '/' || g_path_is_absolute(raw)) {
        return g_strdup(raw);
    }
#ifdef _WIN32
    if (g_ascii_isalpha((guchar)raw[0]) && raw[1] == ':') {
        return g_strdup(raw);
    }
#endif
    return g_build_filename(u->session->path, raw, NULL);
}
static GPtrArray *extract_look_targets(const char *args) {
    GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
    if (!args || !*args) {
        return out;
    }
    g_autoptr(GPtrArray) toks = tools_tokenize(args);
    for (guint i = 0; i < toks->len; i++) {
        const char *tok = toks->pdata[i];
        if (!*tok || g_str_has_prefix(tok, "detail=") || g_str_has_prefix(tok, "http://") ||
            g_str_has_prefix(tok, "https://")) {
            continue;
        }
        g_ptr_array_add(out, g_strdup(tok));
    }
    return out;
}
static char *extract_kv_attr(const char *hdr, const char *key) {
    if (!hdr || !key) {
        return NULL;
    }
    g_autofree char *needle = g_strdup_printf("%s=", key);
    const char *p = hdr;
    while ((p = strstr(p, needle)) != NULL) {
        // Check token boundary before key=
        if (p == hdr || p[-1] == ' ' || p[-1] == '\t' || p[-1] == ',' || p[-1] == '(') {
            const char *val = p + strlen(needle);
            size_t len = strcspn(val, " \t\r\n,)");
            return len > 0 ? g_strndup(val, len) : g_strdup("");
        }
        p += strlen(needle);
    }
    return NULL;
}

static bool has_from_reports(const char *body) {
    return body && (g_str_has_prefix(body, "§from ") || strstr(body, "\n§from ") != NULL);
}

static void render_subagent_from_cards(UI *u, GPtrArray *rows, const Event *e, guint idx,
                                       int width) {
    const char *cur = g_str_has_prefix(e->body, "§from ") ? e->body : strstr(e->body, "\n§from ");
    if (!cur) {
        return;
    }
    if (*cur == '\n') {
        cur++;
    }
    int card_idx = 0;
    while (cur && g_str_has_prefix(cur, "§from ")) {
        const char *next_card = strstr(cur + 6, "\n§from ");
        const char *nl = strchr(cur, '\n');
        g_autofree char *hdr_line =
            nl ? g_strndup(cur, (size_t)(nl - cur)) : g_strdup(cur);
        const char *body_start = nl ? nl + 1 : cur + strlen(cur);
        const char *body_end = next_card ? next_card : cur + strlen(cur);
        g_autofree char *body = body_end > body_start
                                    ? g_strstrip(g_strndup(body_start, (size_t)(body_end - body_start)))
                                    : g_strdup("");

        // Parse: "§from <name> status=... round=... verdict=... files=... turns=... tokens=... report=..."
        const char *np = hdr_line + strlen("§from ");
        while (*np == ' ') {
            np++;
        }
        size_t nlen = strcspn(np, " \t\r\n");
        g_autofree char *name = nlen ? g_strndup(np, nlen) : g_strdup("subagent");
        g_autofree char *status = extract_kv_attr(hdr_line, "status");
        g_autofree char *round = extract_kv_attr(hdr_line, "round");
        g_autofree char *verdict = extract_kv_attr(hdr_line, "verdict");
        g_autofree char *turns = extract_kv_attr(hdr_line, "turns");
        g_autofree char *tokens = extract_kv_attr(hdr_line, "tokens");
        g_autofree char *files = extract_kv_attr(hdr_line, "files");
        g_autofree char *report = extract_kv_attr(hdr_line, "report");

        const char *mark = "   ✓";
        int ink = ADDED;
        if (status && g_str_equal(status, "failed")) {
            mark = "   ✗";
            ink = REMOVED;
        } else if ((verdict && g_str_equal(verdict, "revise")) ||
                   (status && !g_str_equal(status, "done"))) {
            mark = "   ◈";
            ink = EMPHASIS;
        }

        int card_key = e->id ? (0x30000000 | ((e->id * 7 + card_idx) & 0x0fffffff))
                             : (0x30000000 | (((e->turn << 8) ^ (int)(idx * 13 + card_idx)) & 0x0fffffff));
        bool toggled = u->expanded_cmds &&
                       g_hash_table_contains(u->expanded_cmds, GINT_TO_POINTER(card_key));
        int blines = *body ? count_lines_in(body) : 0;
        bool default_open = blines > 0 && blines <= 16;
        bool open = (blines > 0) && (toggled ? !default_open : default_open);

        GString *badge = g_string_new(NULL);
        if (round && *round) {
            g_string_append_printf(badge, "round %s", round);
        }
        if (verdict && *verdict) {
            g_string_append_printf(badge, "%s%s", badge->len ? " · " : "", verdict);
        } else if (status && *status) {
            g_string_append_printf(badge, "%s%s", badge->len ? " · " : "", status);
        }

        GString *stats = g_string_new(NULL);
        if (turns && *turns) {
            g_string_append_printf(stats, "%s turns", turns);
        }
        if (tokens && *tokens) {
            int tok = atoi(tokens);
            g_string_append_printf(stats, "%s%.1fk tok", stats->len ? " · " : "", tok / 1000.0);
        }

        g_autofree char *card_hdr = g_strdup_printf(
            "%s  [%s]%s%s%s", name, badge->len ? badge->str : "done",
            stats->len ? "  " : "", stats->len ? stats->str : "",
            blines > 0 ? (open ? "  · click to fold" : "  · click to expand") : "");
        g_string_free(badge, true);
        g_string_free(stats, true);

        wrap(rows, card_hdr, width,
             (Style){.mark = mark,
                     .color = TEXT,
                     .ink = ink,
                     .indent = 2,
                     .bold = true,
                     .cmd_id = blines > 0 ? card_key : 0,
                     .selectable = true});

        if (open || blines == 0) {
            bool has_files = files && *files && !g_str_equal(files, "none");
            bool has_rep = report && *report;
            if (has_files || has_rep) {
                g_autofree char *meta = g_strdup_printf(
                    "%s%s%s%s%s", has_files ? "files: " : "", has_files ? files : "",
                    (has_files && has_rep) ? " · " : "", has_rep ? "report: " : "",
                    has_rep ? report : "");
                wrap(rows, meta, width,
                     (Style){.color = MUTED, .indent = 3, .selectable = true});
            }
            if (*body && open) {
                formatted(rows, body, width,
                          (Style){.color = TEXT, .indent = 3, .selectable = true}, true);
            }
        }
        cur = next_card ? next_card + 1 : NULL;
        card_idx++;
    }
}

static void activity_rows(UI *u, GPtrArray *details, GPtrArray *rows, int width) {
    guint first = rows->len;
    width -= 3;
    int cmd_idx = 0;
    for (guint i = 0; i < details->len; i++) {
        Event *e = details->pdata[i];
        if (!strcmp(e->kind, "command")) {
            cmd_idx++;
            if (i) {
                gap(rows);
            }
            const char *body = strchr(e->body, '\n');
            g_autofree char *head =
                g_strndup(e->body, body ? (size_t)(body - e->body) : strlen(e->body));
            int cmd_key = (e->turn << 10) | (cmd_idx & 0x3ff);
            bool toggled = u->expanded_cmds &&
                           g_hash_table_contains(u->expanded_cmds, GINT_TO_POINTER(cmd_key));
            if (g_str_has_prefix(head, "&look ")) {
                g_autoptr(GPtrArray) imgs = extract_look_targets(head + 6);
                if (imgs->len > 0) {
                    bool open = toggled; // &look image previews start folded; click to view/evict
                    g_autofree char *hdr = g_strdup_printf(
                        "%s  (%u image%s · click to %s)", head, imgs->len,
                        imgs->len == 1 ? "" : "s", open ? "hide" : "preview");
                    wrap(rows, hdr, width,
                         (Style){.mark = open ? "   ▾" : "   ▸",
                                 .color = TEXT,
                                 .ink = ACCENT,
                                 .indent = 2,
                                 .cmd_id = cmd_key,
                                 .selectable = false});
                    if (open) {
                        for (guint im = 0; im < imgs->len; im++) {
                            const char *target = imgs->pdata[im];
                            g_autofree char *abs = resolve_look_path(u, target);
                            if (abs && g_file_test(abs, G_FILE_TEST_IS_REGULAR) &&
                                u->chat_image_paths) {
                                g_ptr_array_add(u->chat_image_paths, g_strdup(target));
                                int slot = (int)u->chat_image_paths->len;
                                const int img_rows = 12;
                                for (int r = 0; r < img_rows; r++) {
                                    row(rows,
                                        (Style){.indent = 2,
                                                .selectable = false,
                                                .img_slot = slot,
                                                .img_row = r,
                                                .img_total = img_rows},
                                        "", 0, NULL);
                                }
                                g_autofree char *base = g_path_get_basename(target);
                                g_autofree char *cap =
                                    g_strdup_printf("%s  (click &look header to hide)", base);
                                wrap(rows, cap, width,
                                     (Style){.color = MUTED, .indent = 2, .selectable = false});
                            } else {
                                g_autofree char *miss =
                                    g_strdup_printf("(image file not on disk: %s)", target);
                                wrap(rows, miss, width,
                                     (Style){.color = MUTED, .indent = 2, .selectable = false});
                            }
                        }
                        if (body && body[1]) {
                            wrap(rows, body + 1, width,
                                 (Style){.color = MUTED, .indent = 2, .selectable = true});
                        }
                    }
                    continue;
                }
            }
            if (g_str_has_prefix(head, "&read ")) {
                const Event *next = (i + 1 < details->len) ? details->pdata[i + 1] : NULL;
                if (next && !strcmp(next->kind, "out") && g_str_has_prefix(next->body, "read ")) {
                    const char *nl = strchr(next->body, '\n');
                    if (nl && nl[1]) {
                        int rlines = count_lines_in(nl + 1);
                        bool default_open = rlines <= 12;
                        bool open = toggled ? !default_open : default_open;
                        g_autofree char *hdr = g_strdup_printf(
                            "%s  (%d line%s · click to %s)", head, rlines,
                            rlines == 1 ? "" : "s", open ? "fold" : "expand");
                        wrap(rows, hdr, width,
                             (Style){.mark = open ? "   ▾" : "   ▸",
                                     .color = TEXT,
                                     .ink = ACCENT,
                                     .indent = 2,
                                     .cmd_id = cmd_key,
                                     .selectable = false});
                        if (open) {
                            g_autofree char *out_hdr =
                                g_strndup(next->body, (size_t)(nl - next->body));
                            const char *rp = head + 6;
                            while (*rp == ' ') {
                                rp++;
                            }
                            g_autofree char *read_path = g_strndup(rp, strcspn(rp, " \t\r\n"));
                            wrap(rows, out_hdr, width,
                                 (Style){.color = MUTED, .indent = 2, .selectable = true});
                            if (strstr(out_hdr, ".diff lines=") ||
                                strstr(out_hdr, ".patch lines=")) {
                                patch_rows_lang(rows, nl + 1, width, true, read_path);
                            } else {
                                formatted_read_rows(rows, nl + 1, width, read_path);
                            }
                        }
                        i++;
                        continue;
                    }
                }
            }
            if (g_str_has_prefix(head, "&sub ") && body && body[1]) {
                const char *np = head + 5;
                while (*np == ' ') {
                    np++;
                }
                size_t nlen = strcspn(np, " \t");
                g_autofree char *sname = nlen ? g_strndup(np, nlen) : g_strdup("subagent");
                g_autofree char *srole = extract_kv_attr(head, "role");
                g_autofree char *sowns = extract_kv_attr(head, "owns");
                g_autofree char *sround = NULL;
                const Event *next = (i + 1 < details->len) ? details->pdata[i + 1] : NULL;
                bool absorb_next = next && !strcmp(next->kind, "out") &&
                                   g_str_has_prefix(next->body, "sub ") &&
                                   strstr(next->body, sname);
                if (absorb_next) {
                    sround = extract_kv_attr(next->body, "round");
                }
                int blines = count_lines_in(body + 1);
                bool default_open = blines <= 6;
                bool open = toggled ? !default_open : default_open;
                GString *meta = g_string_new(srole ? srole : "work");
                if (sround && *sround) {
                    g_string_append_printf(meta, " #%s", sround);
                }
                if (sowns && *sowns) {
                    g_string_append_printf(meta, " · owns %s", sowns);
                }
                g_autofree char *hdr = g_strdup_printf(
                    "subagent %s  [%s]  (%d line%s · click to %s)", sname, meta->str, blines,
                    blines == 1 ? "" : "s", open ? "fold" : "expand");
                g_string_free(meta, true);
                wrap(rows, hdr, width,
                     (Style){.mark = open ? "   ▾" : "   ▸",
                             .color = TEXT,
                             .ink = ACCENT,
                             .indent = 2,
                             .cmd_id = cmd_key,
                             .selectable = false});
                if (open) {
                    formatted(rows, body + 1, width, (Style){.indent = 2, .selectable = true},
                              false);
                }
                if (absorb_next) {
                    i++;
                }
                continue;
            }
            if (body && body[1]) {
                int blines = count_lines_in(body + 1);
                bool is_file_write =
                    g_str_has_prefix(head, "&write") || g_str_has_prefix(head, "&append");
                bool is_lua = g_str_has_prefix(head, "&lua");
                bool is_edit = g_str_has_prefix(head, "&edit");
                bool is_patch = g_str_has_prefix(head, "&patch");
                // &write and long blocks (>12 lines) start folded with click-to-expand;
                // short blocks (<=12 lines, e.g. &bash/&edit/&lua) start expanded and can fold.
                bool default_open = !is_file_write && blines <= 12;
                bool open = toggled ? !default_open : default_open;
                g_autofree char *hdr = g_strdup_printf(
                    "%s  (%d line%s%s)", head, blines, blines == 1 ? "" : "s",
                    open ? "" : " · click to expand");
                wrap(rows, hdr, width,
                     (Style){.mark = open ? "   ▾" : "   ▸",
                             .color = TEXT,
                             .ink = ACCENT,
                             .indent = 2,
                             .cmd_id = cmd_key,
                             .selectable = false});
                if (open) {
                    if (is_file_write) {
                        const char *p = strchr(head, ' ');
                        formatted_numbered_lang(rows, body + 1, width, p ? p + 1 : NULL);
                    } else if (is_lua) {
                        formatted_numbered_lang(rows, body + 1, width, "lua");
                    } else if (is_edit) {
                        const char *p = strchr(head, ' ');
                        const Event *next = (i + 1 < details->len) ? details->pdata[i + 1] : NULL;
                        const char *res_head = (next && !strcmp(next->kind, "out") &&
                                                g_str_has_prefix(next->body, "edit "))
                                                   ? next->body
                                                   : NULL;
                        formatted_edit_rows(rows, body + 1, width, p ? p + 1 : NULL, res_head);
                    } else if (is_patch) {
                        const char *p = strchr(head, ' ');
                        patch_rows_lang(rows, body + 1, width, false, p ? p + 1 : NULL);
                    } else {
                        formatted(rows, body + 1, width, (Style){.indent = 2, .selectable = true},
                                  false);
                    }
                }
            } else {
                wrap(rows, head, width,
                     (Style){.mark = "   ›",
                             .color = TEXT,
                             .ink = ACCENT,
                             .indent = 2,
                             .selectable = true});
            }
        } else if (!strcmp(e->kind, "out")) {
            if (has_from_reports(e->body)) {
                render_subagent_from_cards(u, rows, e, i, width);
                continue;
            }
            const char *nl = strchr(e->body, '\n');
            g_autofree char *header =
                g_strndup(e->body, nl ? (size_t)(nl - e->body) : strlen(e->body));
            if (nl && nl[1]) {
                int olines = count_lines_in(nl + 1);
                int out_key = e->id ? (0x20000000 | (e->id & 0x1fffffff))
                                    : (0x20000000 | ((e->turn << 8) ^ (int)(i + 1)));
                bool toggled = u->expanded_cmds &&
                               g_hash_table_contains(u->expanded_cmds, GINT_TO_POINTER(out_key));
                bool default_open = olines <= 12;
                bool open = toggled ? !default_open : default_open;
                g_autofree char *hdr =
                    g_strdup_printf("%s  (%d line%s · click to %s)", header, olines,
                                    olines == 1 ? "" : "s", open ? "fold" : "expand");
                wrap(rows, hdr, width,
                     (Style){.mark = open ? "   ▾" : "   ▸",
                             .color = MUTED,
                             .ink = ACCENT,
                             .indent = 2,
                             .cmd_id = out_key,
                             .selectable = false});
                if (open) {
                    if (strstr(header, ".diff lines=") || strstr(header, ".patch lines=")) {
                        patch_rows(rows, nl + 1, width, true);
                    } else if (g_str_has_prefix(header, "read ")) {
                        formatted(rows, nl + 1, width, (Style){.indent = 2, .selectable = true},
                                  false);
                    } else {
                        wrap(rows, nl + 1, width,
                             (Style){.color = TEXT, .indent = 2, .selectable = true});
                    }
                }
            } else {
                wrap(rows, header, width,
                     (Style){.color = MUTED, .indent = 2, .selectable = true});
            }
        } else if (!strcmp(e->kind, "diff")) {
            patch_rows(rows, e->body, width, false);
        } else {
            g_autofree char *message = g_strdup_printf("%s: %s", e->kind, e->body);
            wrap(rows, message, width, (Style){.color = REMOVED, .indent = 2, .selectable = true});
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
    if (chat && (u->anchor_cmd || u->anchor_turn)) {
        for (guint i = 0; i < rows->len; i++) {
            Row *r = rows->pdata[i];
            if ((u->anchor_cmd && r->style.cmd_id == u->anchor_cmd) ||
                (!u->anchor_cmd && u->anchor_turn && r->style.turn == u->anchor_turn)) {
                *scroll = max - (int)i + CLAMP(u->anchor_y - y, 0, MAX(0, h - 3));
                break;
            }
        }
        if (!u->animating) {
            u->anchor_turn = 0;
            u->anchor_cmd = 0;
        }
    }
    *scroll = CLAMP(*scroll, 0, max);
    int first = chat ? max - *scroll : *scroll;
    for (int i = 0; i < h && first + i < (int)rows->len; i++) {
        Row *r = rows->pdata[first + i];
        if (chat && u->page == CHAT && r->style.img_slot > 0 && u->chat_image_paths &&
            r->style.img_slot <= (int)u->chat_image_paths->len) {
            int ix = x + r->style.indent;
            int iw = MIN(MAX(4, w - r->style.indent - 2), 52);
            rect(&u->canvas, ix, y + i, iw, 1, PANEL);
            const char *path = u->chat_image_paths->pdata[r->style.img_slot - 1];
            ImageCacheEntry *ce =
                u->image_cache ? g_hash_table_lookup(u->image_cache, path) : NULL;
            if (ce && ce->failed) {
                if (r->style.img_row == 0) {
                    label(&u->canvas, ix + 1, y + i, MAX(1, iw - 2), MUTED, false,
                          "Could not preview image");
                }
                continue;
            }
            bool merged = false;
            if (u->visible_images->len > 0) {
                VisibleImage *prev =
                    &g_array_index(u->visible_images, VisibleImage, u->visible_images->len - 1);
                if (g_str_equal(prev->path, path) && prev->y + prev->h == y + i &&
                    prev->vis_bot + 1 == r->style.img_row) {
                    prev->h++;
                    prev->vis_bot = r->style.img_row;
                    merged = true;
                }
            }
            if (!merged) {
                VisibleImage vi = {
                    .path = g_strdup(path),
                    .x = ix,
                    .y = y + i,
                    .w = iw,
                    .h = 1,
                    .vis_top = r->style.img_row,
                    .vis_bot = r->style.img_row,
                    .total_rows = r->style.img_total,
                };
                g_array_append_val(u->visible_images, vi);
            }
        } else {
            paint_row(u, r, x, y + i, w, !chat);
        }
    }
    if (max) {
        int rail = chat ? (u->side_area.h > 2 ? u->side_area.x - 1 : u->canvas.w - 2) : x + w;
        int track_h = (chat && u->side_area.h > 2) ? u->side_area.h : h;
        int thumb = CLAMP((int)((gint64)h * track_h / (int)rows->len), 1, MAX(1, track_h - 1));
        int travel = track_h - thumb;
        int thumb_y =
            y + (first <= 0 ? 0
                            : (first >= max ? travel : (int)(((gint64)travel * first + max / 2) / max)));
        if (!chat || u->page == CHAT) {
            u->track = (Area){rail, y, 1, track_h};
            u->thumb_h = thumb;
            u->thumb_y = thumb_y;
        }
        rect(&u->canvas, rail, y, 1, track_h, chat ? INK : PANEL);
        for (int ti = 0; ti < track_h; ti++) {
            label(&u->canvas, rail, y + ti, 1, BORDER, false, "│");
        }
        bool hover_track =
            u->hover_x == rail && u->hover_y >= y && u->hover_y < y + track_h;
        rect(&u->canvas, rail, thumb_y, 1, thumb,
             u->grabbing || hover_track ? ACCENT : MUTED);
    }
}
static void welcome(UI *u, int x, int y, int w, int h, gint64 now, bool empty) {
    Canvas *c = &u->canvas;
    static const struct {
        const char *cmd;
        const char *desc;
    } hints[] = {
        {"/providers", "Switch, edit or add LLM providers"},
        {"/connect", "Add a provider (OpenAI, Anthropic, Google, custom…)"},
        {"/gladius", "Arena.ai native API, accounts & prepared frontiers"},
        {"/model", "Browse and select models per role"},
        {"/effort", "Set reasoning effort (model-aware: off..max)"},
        {"/compact", "Compact conversation context into a new epoch"},
        {"/sessions", "Resume or manage workspace sessions"},
        {"/help", "Controls, /plan, @files, paste & shortcuts"},
    };
    bool stacked = w < 88;
    int left = x + (stacked ? 1 : MAX(2, w / 16));
    int text_col_w = stacked ? w - 2 : MIN(58, w - 34);
    int art_left = stacked ? x : left + text_col_w + 2;
    int art_space = MAX(0, x + w - art_left);
    int artw = MIN(50, art_space), arth = MIN(14, h);
    if (stacked) {
        artw = MIN(44, w);
        arth = MIN(10, h - 11);
    }
    double target = empty && u->page == CHAT && arth >= 4 && artw >= 16 ? 1 : 0;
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
        int art_height = stacked ? MAX(4, h - 11) : h;
        amphitheatre(c, art_left + (art_space - artw) / 2, y + (art_height - arth) / 2, artw, arth,
                     u->art_amount, u->art_angle);
    }
    if (!empty) {
        return;
    }
    bool connected = config_is_connected(u->config);
    bool is_gladius = config_is_gladius(u->config);
    int visible_hints = 0;
    for (size_t i = 0; i < G_N_ELEMENTS(hints); i++) {
        if (!u->gladius_available && g_str_equal(hints[i].cmd, "/gladius")) {
            continue;
        }
        if (is_gladius && g_str_equal(hints[i].cmd, "/effort")) {
            continue;
        }
        visible_hints++;
    }
    int block_h = (connected ? 2 : 3) + visible_hints;
    int top = y + MAX(0, (h - block_h) / 2);
    if (stacked && arth >= 4) {
        top = y + MAX(0, h - block_h);
    }
    label(c, left, top, text_col_w, ACCENT, true, "Welcome aboard, Captain!");
    if (!connected && top + 1 < y + h) {
        label(c, left, top + 1, text_col_w, MUTED, false,
              "○ Not connected — click /connect below to get started");
    }
    int list_top = top + (connected ? 2 : 3);
    int row_idx = 0;
    for (size_t i = 0; i < G_N_ELEMENTS(hints); i++) {
        if (!u->gladius_available && g_str_equal(hints[i].cmd, "/gladius")) {
            continue;
        }
        if (is_gladius && g_str_equal(hints[i].cmd, "/effort")) {
            continue;
        }
        int row_y = list_top + row_idx++;
        if (row_y >= y + h) {
            break;
        }
        bool hi = (!connected && i == 1);
        int hit_w = MIN(text_col_w + 1, w - (left - x));
        bool row_hov = hovered(u, left - 1, row_y, hit_w);
        add_hit(u, left - 1, row_y, hit_w, HIT_RUN_CMD, 0, hints[i].cmd, true, false);
        label(c, left, row_y, 11, hi ? ACCENT : TEXT, hi || row_hov, hints[i].cmd);
        label_marquee(u, left + 12, row_y, MAX(0, text_col_w - 12),
                      (hi || row_hov) ? TEXT : MUTED, false, hints[i].desc, row_hov, now);
    }
}
static void clip_images_above(UI *u, int cutoff_y, int box_x, int box_w) {
    if (!u->visible_images || !u->visible_images->len) {
        return;
    }
    for (guint i = u->visible_images->len; i > 0; i--) {
        VisibleImage *vi = &g_array_index(u->visible_images, VisibleImage, i - 1);
        if (vi->x >= box_x + box_w || vi->x + vi->w <= box_x || vi->y + vi->h <= cutoff_y) {
            continue;
        }
        if (vi->y >= cutoff_y) {
            g_array_remove_index(u->visible_images, i - 1);
        } else {
            int cut = (vi->y + vi->h) - cutoff_y;
            vi->h -= cut;
            vi->vis_bot -= cut;
            if (vi->h <= 0 || vi->vis_bot < vi->vis_top) {
                g_array_remove_index(u->visible_images, i - 1);
            }
        }
    }
}
static void overlays(UI *u, int x, int base, int width, gint64 now) {
    Canvas *c = &u->canvas;
    int list[48], n = palette(u, list);
    int mn = (!n && u->page == CHAT) ? mention_candidates(u) : 0;
    int w = MIN(width, 68);
    if (n || mn) {
        int total = n ? n : mn;
        int sel = MIN(n ? u->selection : u->mention_sel, total - 1);
        if (!u->palette_opened) {
            u->palette_opened = now;
        }
        int shown = MIN(total, MIN(8, base - 4));
        double p = u->motion ? CLAMP((now - u->palette_opened) / 220000., 0., 1.) : 1.;
        double ease = 1. - pow(1. - p, 3);
        int height = 1 + (int)lround((shown + 1) * ease), y = base - height;
        clip_images_above(u, y, x, w);
        int start = MAX(0, sel - shown + 1);
        u->command_items = (Area){x, y + 1, w, MIN(shown, height - 1)};
        u->command_first = start;
        rect(c, x, y, w, height, RAISED);
        const int *th_rgb = theme_get(c->theme)->rgb;
        int accent = th_rgb[ACCENT];
        label_rgb(c, x + 2, y, w - 4, blend(th_rgb[MUTED], accent, ease), true,
                  n ? "Commands" : "Workspace files");
        int rule_x = x + (n ? 12 : 19);
        int rule_max = MAX(0, x + w - rule_x - 2);
        label(c, rule_x, y, MIN(rule_max, (int)(ease * rule_max)), BORDER, false,
              "────────────────────────────────────────────────────────");
        for (int i = 0; i < MIN(shown, height - 1); i++) {
            bool selected = start + i == sel;
            bool row_hov = u->hover_y == y + i + 1 && u->hover_x >= x && u->hover_x < x + w;
            if (selected) {
                rect(c, x, y + i + 1, w, 1, BORDER);
            } else if (row_hov) {
                const int *rgb = theme_get(c->theme)->rgb;
                rect_rgb(c, x, y + i + 1, w, 1, blend(rgb[RAISED], rgb[ACCENT], .12));
            }
            label(c, x + 1, y + i + 1, 1, ACCENT, true, selected ? "›" : " ");
            if (n) {
                const Command *cmd = &commands[list[start + i]];
                label(c, x + 3, y + i + 1, 12, TEXT, selected, cmd->name);
                label_marquee(u, x + 16, y + i + 1, w - 17, row_hov ? TEXT : MUTED, false,
                              cmd->description, row_hov || selected, now);
            } else {
                const char *fpath = u->mention_matches->pdata[start + i];
                label_marquee(u, x + 3, y + i + 1, w - 5, selected ? ACCENT : TEXT, selected,
                              fpath, row_hov || selected, now);
            }
        }
        if (height == shown + 2) {
            label(c, x + 2, base - 1, w - 4, MUTED, false,
                  w < 46 ? "Tab complete   Enter use"
                         : "↑↓ select   Click or Enter use   Tab complete   Esc close");
        }
    } else {
        u->palette_opened = 0;
        if (!u->notice) {
            u->notice_area = (Area){0};
            return;
        }
        g_autoptr(GPtrArray) lines = g_ptr_array_new_with_free_func(g_free);
        wrap(lines, u->notice, w - 4, (Style){.color = TEXT});
        int full_h = MIN((int)lines->len, base - 3) + 1;
        double p =
            u->motion && u->notice_opened ? CLAMP((now - u->notice_opened) / 160000., 0., 1.) : 1.;
        double ease = 1. - pow(1. - p, 3);
        if (p < 1.) {
            u->animating = true;
        }
        int cur_h = MAX(1, (int)lround(full_h * ease)), y = base - cur_h;
        clip_images_above(u, y, x, w);
        u->notice_area = (Area){x, y, w, cur_h};
        const int *rgb = theme_get(c->theme)->rgb;
        rect(c, x, y, w, cur_h, RAISED);
        rect_rgb(c, x, y, 1, cur_h, blend(rgb[BORDER], rgb[ACCENT], ease));
        int shown = MIN((int)lines->len, cur_h - (cur_h == full_h ? 1 : 0));
        for (int i = 0; i < shown; i++) {
            paint_row(u, lines->pdata[i], x + 2, y + i, w - 4, false);
        }
        if (cur_h == full_h) {
            add_hit(u, x + 2, base - 1, 20, HIT_NOTICE_CLOSE, 0, NULL, false, false);
            label(c, x + 2, base - 1, w - 4, MUTED, false, "Esc or click to close");
        }
    }
}
static void paint_composer_text(UI *u, int x, int y, int w, const char *s) {
    Canvas *c = &u->canvas;
    const int *rgb = theme_get(c->theme)->rgb;
    int bg_luma = (299 * ((rgb[PANEL] >> 16) & 255) + 587 * ((rgb[PANEL] >> 8) & 255) +
                   114 * (rgb[PANEL] & 255)) /
                  1000;
    int yellow_fg = bg_luma < 128 ? 0xF5C542 : 0xB57614;
    int yellow_bg = blend(rgb[PANEL], yellow_fg, bg_luma < 128 ? 0.24 : 0.18);
    int col = 0;
    const char *p = s;
    while (*p && col < w) {
        if (*p == '@' && p[1] && !g_ascii_isspace(p[1]) &&
            (p == s || g_ascii_isspace(p[-1]))) {
            const char *end = p + 1;
            while (*end && !g_ascii_isspace(*end)) {
                end++;
            }
            g_autofree char *tok = g_strndup(p, (size_t)(end - p));
            int tok_w = 0;
            for (const char *q = tok; *q; q = g_utf8_next_char(q)) {
                tok_w += cells(g_utf8_get_char(q));
            }
            int draw_w = MIN(tok_w, w - col);
            if (draw_w > 0) {
                label(c, x + col, y, draw_w, ACCENT, true, tok);
            }
            col += tok_w;
            p = end;
            continue;
        }
        if (g_str_has_prefix(p, "[Pasted ")) {
            const char *close = strchr(p, ']');
            if (close) {
                g_autofree char *chip = g_strndup(p, (size_t)(close - p + 1));
                int chip_w = 0;
                for (const char *q = chip; *q; q = g_utf8_next_char(q)) {
                    chip_w += cells(g_utf8_get_char(q));
                }
                int draw_w = MIN(chip_w, w - col);
                if (draw_w > 0) {
                    rect_rgb(c, x + col, y, draw_w, 1, yellow_bg);
                    label_rgb(c, x + col, y, draw_w, yellow_fg, true, chip);
                }
                col += chip_w;
                p = close + 1;
                continue;
            }
        }
        const char *next = p + 1;
        while (*next) {
            if (*next == '@' && g_ascii_isspace(next[-1])) {
                break;
            }
            if (g_str_has_prefix(next, "[Pasted ")) {
                break;
            }
            next++;
        }
        g_autofree char *run = g_strndup(p, (size_t)(next - p));
        label(c, x + col, y, w - col, TEXT, false, run);
        for (const char *q = run; *q; q = g_utf8_next_char(q)) {
            col += cells(g_utf8_get_char(q));
        }
        p = next;
    }
}
// Clean, calm single-line editor with slim beam cursor (no distracting flashing block!).
static void editor_line(UI *u, int x, int y, int w, const char *s, size_t offset) {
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
    paint_composer_text(u, x, y, w, visible);
    if (*cursor && *cursor != '\n') {
        g_autofree char *ch = g_strndup(cursor, (size_t)(g_utf8_next_char(cursor) - cursor));
        rect(c, x + before, y, 1, 1, ACCENT);
        label(c, x + before, y, 2, INK, true, ch);
    } else {
        label(c, x + before, y, 1, ACCENT, false, "▏");
    }
}
static int composer(UI *u, int x, int bottom, int w, int max_lines, double dt) {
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
    u->composer_area = (Area){x, y, w, box_lines + 2};
    rect(c, x, y, w, box_lines + 2, PANEL);
    rect(c, x, y, 1, box_lines + 2, ACCENT);
    for (int i = 0; i < MIN(lines, box_lines); i++) {
        const char *end = strchr(first, '\n');
        int line = y + 1 + i;
        add_hit(u, x + 4, line, MAX(1, w - 5), HIT_COMPOSER, (int)(first - text), NULL, false,
                false);
        if (!u->input->len) {
            label(c, x + 2, line, 1, ACCENT, true, "›");
            label(c, x + 4, line, w - 6, MUTED, false, "Message, @file, or /command");
        } else if (first <= cursor && (!end || cursor <= end)) {
            label(c, x + 2, line, 1, ACCENT, true, "›");
            editor_line(u, x + 4, line, w - 5, first, (size_t)(cursor - first));
        } else {
            g_autofree char *part = g_strndup(first, end ? (size_t)(end - first) : strlen(first));
            paint_composer_text(u, x + 4, line, w - 5, part);
        }
        if (end) {
            first = end + 1;
        }
    }
    return y;
}
static int question_dock(UI *u, int x, int top, int bottom, int w, gint64 now) {
    Canvas *c = &u->canvas;
    static const char *const numbers[] = {"1.", "2.", "3.", "4.", "5.", "6."};
    g_auto(GStrv) lines = g_strsplit(u->question->body, "\n", -1);
    const int count = (int)g_strv_length(lines) - 1, inner = w - 5;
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
            custom_row = (int)choices->len;
        }
        if (active) {
            focus = (int)choices->len;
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
    int room = bottom - top - 1;
    bool spacious = room >= 9;
    int head = MIN((int)heading->len, MAX(1, room / 3));
    int fixed = head + 1 + (spacious ? 3 : 0);
    int shown = MIN((int)choices->len, room - fixed);
    int full_height = fixed + shown;
    double reveal = u->motion ? CLAMP((now - u->ask_start) / 200000., 0., 1.) : 1.;
    double ease = 1. - pow(1. - reveal, 3);
    u->animating |= reveal < 1.;
    int height = MAX(MIN(2, full_height), (int)lround(full_height * ease));
    int y = bottom - height;
    u->ask_area = (Area){x, y, w, height};
    rect(c, x, y, w, height, RAISED);
    const int *rgb = theme_get(c->theme)->rgb;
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
        paint_row(u, heading->pdata[i], x + 3, line++, inner, false);
    }
    if (spacious && line < bottom - 1) {
        line++;
    }
    int first = CLAMP(focus - shown + 1, 0, (int)choices->len - shown);
    for (int i = first; i < first + shown && line < bottom - 1; i++, line++) {
        Row *r = choices->pdata[i];
        paint_row(u, r, x + 3, line, inner, false);
        if (i == custom_row && u->editing_answer) {
            int indent = multi ? 7 : 3;
            rect(c, x + 3 + indent, line, inner - indent, 1, PANEL);
            editor_line(u, x + 3 + indent, line, inner - indent, u->custom->str, u->custom_cursor);
        }
    }
    const char *hint = u->editing_answer ? "Enter send   Esc back"
                       : multi           ? "Space mark   Enter send   Esc dismiss"
                                         : "↑↓ move   Click or Enter select   Esc dismiss";
    if (w < 46 && !u->editing_answer) {
        hint = multi ? "Space mark · Enter send" : "↑↓ move · Enter select";
    }
    label(c, x + 3, bottom - 1, inner, MUTED, false, hint);
    return y;
}
static void swatch(Canvas *c, int x, int y, int rgb, bool hex) {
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
static void subagent_state_visual(UI *u, const SubAgentSnapshot *sub, gint64 now,
                                  const char **icon_out, int *ink_out, const char **state_out) {
    if (sub->state == SUB_STATE_WORKING) {
        static const char *const dots[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
        *icon_out = dots[u->motion ? (now / 80000) % G_N_ELEMENTS(dots) : 0];
        *ink_out = ACCENT;
        *state_out = "working";
        return;
    }
    if (sub->state == SUB_STATE_ABORTED) {
        *icon_out = "✗";
        *ink_out = REMOVED;
        *state_out = "aborted";
        return;
    }
    if (sub->state == SUB_STATE_FREED) {
        *icon_out = "○";
        *ink_out = MUTED;
        *state_out = "freed";
        return;
    }
    if (sub->report_status && g_str_equal(sub->report_status, "failed")) {
        *icon_out = "✗";
        *ink_out = REMOVED;
        *state_out = "failed";
        return;
    }
    if (sub->verdict && g_str_equal(sub->verdict, "revise")) {
        *icon_out = "◈";
        *ink_out = EMPHASIS;
        *state_out = "revise";
        return;
    }
    if (sub->verdict && g_str_equal(sub->verdict, "pass")) {
        *icon_out = "✓";
        *ink_out = ADDED;
        *state_out = "pass";
        return;
    }
    if (sub->report_status && !g_str_equal(sub->report_status, "done")) {
        *icon_out = "◈";
        *ink_out = EMPHASIS;
        *state_out = sub->report_status;
        return;
    }
    *icon_out = "✓";
    *ink_out = ADDED;
    *state_out = "done";
}

static void subagent_detail_rows(UI *u, const SubAgentSnapshot *sub, GPtrArray *rows, int width,
                                 gint64 now) {
    const char *icon = "·", *st_lbl = "idle";
    int ink = MUTED;
    subagent_state_visual(u, sub, now, &icon, &ink, &st_lbl);
    gint64 end_us = sub->finished_us ? sub->finished_us : now;
    gint64 el_us = sub->started_us ? MAX(0, end_us - sub->started_us) : 0;
    g_autofree char *dt = sub->started_us ? duration(el_us) : g_strdup("—");
    g_autofree char *round_suffix =
        sub->review_round > 0 ? g_strdup_printf(" round=%d", sub->review_round) : g_strdup("");
    g_autofree char *summary = g_strdup_printf(
        "%s  ·  role=%s%s  ·  %d turns  ·  %.1fk tok  ·  %s", st_lbl,
        sub->role ? sub->role : "work", round_suffix,
        sub->turns, sub->total_tokens / 1000.0, dt);
    wrap(rows, summary, width, (Style){.mark = icon, .color = TEXT, .ink = ink, .indent = 3, .bold = true});
    if (sub->owns_csv && *sub->owns_csv) {
        g_autofree char *o = g_strdup_printf("owns: %s", sub->owns_csv);
        wrap(rows, o, width, (Style){.color = MUTED, .indent = 3, .selectable = true});
    }
    if (sub->model && *sub->model) {
        g_autofree char *m = g_strdup_printf("model: %s", sub->model);
        wrap(rows, m, width, (Style){.color = MUTED, .indent = 3, .selectable = true});
    }
    if (sub->changed_files && sub->changed_files->len > 0) {
        GString *fs = g_string_new("files: ");
        for (guint i = 0; i < sub->changed_files->len; i++) {
            g_string_append_printf(fs, "%s%s", i ? ", " : "",
                                   (const char *)sub->changed_files->pdata[i]);
        }
        wrap(rows, fs->str, width, (Style){.color = MUTED, .indent = 3, .selectable = true});
        g_string_free(fs, true);
    }
    if (sub->report_path && *sub->report_path) {
        g_autofree char *rp = g_strdup_printf("report file: %s", sub->report_path);
        wrap(rows, rp, width, (Style){.color = MUTED, .indent = 3, .selectable = true});
    }

    if ((sub->trace && sub->trace->len > 0) || (sub->live_status && *sub->live_status)) {
        gap(rows);
        wrap(rows, "Activity", width,
             (Style){.mark = "▸", .color = ACCENT, .ink = ACCENT, .indent = 2, .bold = true});
        if (sub->live_status && *sub->live_status && sub->state == SUB_STATE_WORKING) {
            wrap(rows, sub->live_status, width,
                 (Style){.mark = "•", .color = ACCENT, .ink = ACCENT, .indent = 3});
        }
        if (sub->trace) {
            for (guint i = 0; i < sub->trace->len; i++) {
                wrap(rows, sub->trace->pdata[i], width,
                     (Style){.mark = "›", .color = MUTED, .ink = MUTED, .indent = 3, .selectable = true});
            }
        }
    }

    g_autofree char *disk_report = NULL;
    const char *rep_body = (sub->report_body && *sub->report_body) ? sub->report_body : NULL;
    if (!rep_body && sub->report_path && *sub->report_path && u->session && u->session->path) {
        g_autofree char *abs_rep = g_build_filename(u->session->path, sub->report_path, NULL);
        if (g_file_get_contents(abs_rep, &disk_report, NULL, NULL) && disk_report && *disk_report) {
            rep_body = disk_report;
        }
    }
    if (rep_body && *rep_body) {
        gap(rows);
        wrap(rows, "Report", width,
             (Style){.mark = "●", .color = ACCENT, .ink = ACCENT, .indent = 2, .bold = true});
        formatted(rows, rep_body, width, (Style){.color = TEXT, .indent = 3, .selectable = true},
                  true);
    }

    if (sub->brief && *sub->brief) {
        gap(rows);
        wrap(rows, "Brief", width,
             (Style){.mark = "◇", .color = MUTED, .ink = MUTED, .indent = 2, .bold = true});
        wrap(rows, sub->brief, width, (Style){.color = MUTED, .indent = 3, .selectable = true});
    }
}

static int zebench_color(double score) {
    if (score >= 9.0) {
        return ADDED;
    }
    if (score >= 7.5) {
        return ACCENT;
    }
    if (score >= 5.0) {
        return EMPHASIS;
    }
    return MUTED;
}

static char *short_gladius_model(const char *model) {
    if (!model || !*model) {
        return g_strdup("frontier");
    }
    if (g_str_has_prefix(model, "prepared:")) {
        const char *rest = model + strlen("prepared:");
        const char *colon = strchr(rest, ':');
        size_t idlen = colon ? (size_t)(colon - rest) : strlen(rest);
        g_autofree char *sid = g_strndup(rest, MIN(idlen, (size_t)8));
        return colon ? g_strdup_printf("prep:%s%s", sid, colon) : g_strdup_printf("prep:%s", sid);
    }
    return g_strdup(model);
}

static void gladius_dashboard_rows(UI *u, GPtrArray *rows, int width, gint64 now) {
    static const char *const sp[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
    const char *spin = sp[u->motion ? (now / 80000) % G_N_ELEMENTS(sp) : 0];

    // Section 1: Server & Config
    wrap(rows, "Server & Routing", width,
         (Style){.mark = "▸", .color = ACCENT, .ink = ACCENT, .indent = 2, .bold = true});
    if (u->gladius_info_job) {
        g_autofree char *ld = g_strdup_printf("%s Querying Gladius native API…", spin);
        wrap(rows, ld, width, (Style){.color = ACCENT, .indent = 3});
    } else if (u->gladius_status) {
        const GladiusStatus *st = u->gladius_status;
        if (st->running) {
            g_autofree char *sline = g_strdup_printf(
                "● Running (%s)  ·  %s  ·  warm browsers: %d  ·  sessions: %d",
                st->managed ? "managed by colo" : "external server",
                st->url ? st->url : "127.0.0.1", st->pooled_accounts, st->active_sessions);
            wrap(rows, sline, width,
                 (Style){.color = ADDED, .indent = 3, .bold = true, .selectable = true});
        } else {
            g_autofree char *sline = g_strdup_printf(
                "○ Not running  ·  %s", st->error ? st->error : "will auto-start on first prompt");
            wrap(rows, sline, width, (Style){.color = REMOVED, .indent = 3, .selectable = true});
        }
        if (st->binary_path && *st->binary_path) {
            g_autofree char *bline = g_strdup_printf("binary: %s", st->binary_path);
            wrap(rows, bline, width, (Style){.color = MUTED, .indent = 3, .selectable = true});
        }
    } else {
        wrap(rows, "Status pending…", width, (Style){.color = MUTED, .indent = 3});
    }
    if (u->gladius_info_error && *u->gladius_info_error) {
        wrap(rows, u->gladius_info_error, width, (Style){.color = REMOVED, .indent = 3});
    }

    g_autofree char *cfg_line = g_strdup_printf(
        "active provider: %s  ·  model: %s  ·  account: %s  ·  &thoughts: ON (forced)",
        config_is_gladius(u->config) ? "Gladius" : "(not selected — click Frontier/Battle/Models)",
        (u->config->model && *u->config->model) ? u->config->model : "frontier",
        (u->config->gladius_account && *u->config->gladius_account) ? u->config->gladius_account
                                                                    : "auto (round-robin)");
    wrap(rows, cfg_line, width, (Style){.color = TEXT, .indent = 3, .selectable = true});

    // Section 2: Active Arena Session
    gap(rows);
    wrap(rows, "Active Arena.ai Session", width,
         (Style){.mark = "▸", .color = ACCENT, .ink = ACCENT, .indent = 2, .bold = true});
    if (u->agent && u->agent->gladius_session_id && *u->agent->gladius_session_id) {
        g_autofree char *zb =
            u->agent->gladius_zebench_score >= 0.0
                ? g_strdup_printf("  ·  ZeBench %.2f", u->agent->gladius_zebench_score)
                : g_strdup("");
        g_autofree char *qt =
            u->agent->gladius_quota_pct >= 0.0
                ? g_strdup_printf("  ·  quota %.0f%%", u->agent->gladius_quota_pct)
                : g_strdup("");
        g_autofree char *a1 = g_strdup_printf(
            "session: %s  ·  acct: %s", u->agent->gladius_session_id,
            u->agent->gladius_account_id ? u->agent->gladius_account_id : "auto");
        wrap(rows, a1, width, (Style){.color = TEXT, .indent = 3, .selectable = true});
        g_autofree char *a2 = g_strdup_printf(
            "mode: %s%s%s  ·  model: %s%s%s",
            u->agent->gladius_mode ? u->agent->gladius_mode : "direct",
            u->agent->gladius_channel ? " (ch " : "",
            u->agent->gladius_channel ? u->agent->gladius_channel : "",
            u->agent->gladius_model_label ? u->agent->gladius_model_label
                                          : (u->config->model ? u->config->model : "direct"),
            u->agent->gladius_channel ? ")" : "", zb);
        g_autofree char *a2_full = g_strconcat(a2, qt, NULL);
        wrap(rows, a2_full, width, (Style){.color = TEXT, .indent = 3, .selectable = true});
        const char *undo_desc =
            u->agent->gladius_undone_once
                ? "1-step Arena undo already used — next /undo needs /undo force (on frontier) or resets direct chat"
                : "1-step Arena undo available (synced automatically on /undo)";
        wrap(rows, undo_desc, width, (Style){.color = MUTED, .indent = 3});
    } else {
        wrap(rows, "No active Arena session yet — will start automatically on your next prompt.",
             width, (Style){.color = MUTED, .indent = 3});
    }

    // Section 3: Prepared Frontier Pool
    gap(rows);
    wrap(rows, "Prepared Frontier Pool (ZeBench)", width,
         (Style){.mark = "▸", .color = ACCENT, .ink = ACCENT, .indent = 2, .bold = true});
    if (u->gladius_status && u->gladius_status->running) {
        if (u->gladius_status->unused_prepared > 0) {
            g_autofree char *zb_s =
                u->gladius_status->top_zebench_score >= 0.0
                    ? g_strdup_printf("  ·  best ZeBench %.2f (%s)",
                                      u->gladius_status->top_zebench_score,
                                      u->gladius_status->top_prepared_label
                                          ? u->gladius_status->top_prepared_label
                                          : "frontier")
                    : g_strdup("");
            g_autofree char *pline = g_strdup_printf(
                "%d unused prepared chat%s ready%s", u->gladius_status->unused_prepared,
                u->gladius_status->unused_prepared == 1 ? "" : "s", zb_s);
            wrap(rows, pline, width,
                 (Style){.color = ADDED, .indent = 3, .bold = true, .selectable = true});
        } else {
            wrap(rows, "0 unused prepared chats. Press P (or /prepare) to prepare frontier battles.",
                 width, (Style){.color = MUTED, .indent = 3});
        }
    } else {
        wrap(rows, "Start or refresh Gladius to inspect prepared chats.", width,
             (Style){.color = MUTED, .indent = 3});
    }

    // Section 4: Accounts & Quotas
    gap(rows);
    wrap(rows, "Accounts & Quotas", width,
         (Style){.mark = "▸", .color = ACCENT, .ink = ACCENT, .indent = 2, .bold = true});
    if (u->gladius_accounts && u->gladius_accounts->len > 0) {
        for (guint i = 0; i < u->gladius_accounts->len; i++) {
            const GladiusAccountInfo *a = u->gladius_accounts->pdata[i];
            bool ok = a->enabled && (!a->status || g_str_equal(a->status, "active"));
            const char *mark = a->pooled ? "●" : (ok ? "◆" : "○");
            int ink = !ok ? REMOVED : (a->quota_known && a->quota_pct <= 5.0 ? REMOVED : ADDED);
            g_autofree char *qstr =
                a->quota_known ? g_strdup_printf("quota %.0f%%", a->quota_pct)
                               : g_strdup("quota —");
            g_autofree char *lstr =
                a->active_limits > 0 ? g_strdup_printf(" · %d limit(s)", a->active_limits)
                                     : g_strdup("");
            g_autofree char *rstr = (a->reset_local && *a->reset_local)
                                        ? g_strdup_printf(" · reset %s", a->reset_local)
                                        : g_strdup("");
            g_autofree char *line = g_strdup_printf(
                "%s (%s)  ·  %s  ·  %s%s%s%s%s", a->id ? a->id : "?",
                (a->identity && *a->identity) ? a->identity : (a->label ? a->label : "account"),
                a->status ? a->status : "unknown", qstr, a->pooled ? " · warm" : "",
                a->has_google_password ? " · auto-login" : "", lstr, rstr);
            wrap(rows, line, width,
                 (Style){.mark = mark, .color = TEXT, .ink = ink, .indent = 3, .selectable = true});
            if (a->error && *a->error) {
                wrap(rows, a->error, width, (Style){.color = REMOVED, .indent = 5});
            }
        }
        wrap(rows,
             "Stopped getting frontiers? Run /recycle <id> (preview) or /recycle <id> --yes.",
             width, (Style){.color = MUTED, .indent = 3});
    } else if (!u->gladius_info_job) {
        wrap(rows, "No accounts reported yet (run `gladius account add` or press R to refresh).",
             width, (Style){.color = MUTED, .indent = 3});
    }

    // Section 5: Live /prepare or /recycle job log
    if (u->prepare_work || (u->prepare_log && u->prepare_log->len > 0) ||
        (u->prepare_status && *u->prepare_status)) {
        gap(rows);
        g_autofree char *phdr =
            u->prepare_work ? g_strdup_printf("%s Background Job (running)", spin)
                            : g_strdup("Last Background Job");
        wrap(rows, phdr, width,
             (Style){.mark = "▸",
                     .color = u->prepare_work ? ACCENT : MUTED,
                     .ink = u->prepare_work ? ACCENT : MUTED,
                     .indent = 2,
                     .bold = true});
        if (u->prepare_status && *u->prepare_status) {
            wrap(rows, u->prepare_status, width,
                 (Style){.color = u->prepare_work ? ACCENT : TEXT, .indent = 3});
        }
        if (u->prepare_log && u->prepare_log->len > 0) {
            guint start = u->prepare_log->len > 10 ? u->prepare_log->len - 10 : 0;
            for (guint i = start; i < u->prepare_log->len; i++) {
                wrap(rows, u->prepare_log->pdata[i], width,
                     (Style){.color = MUTED, .indent = 3, .selectable = true});
            }
        }
    }
}

static void help_section(GPtrArray *rows, const char *title, int width) {
    if (rows->len > 0) {
        gap(rows);
    }
    wrap(rows, title, width, (Style){.mark = "▸", .color = ACCENT, .ink = ACCENT, .indent = 2, .bold = true});
}

static void help_item(GPtrArray *rows, const char *key, const char *desc, int width) {
    int col_w = CLAMP(width / 3, 14, 22);
    int klen = text_display_cells(key);
    GString *line = g_string_new("  ");
    g_string_append(line, key);
    int pad = MAX(2, col_w - klen);
    for (int i = 0; i < pad; i++) {
        g_string_append_c(line, ' ');
    }
    g_string_append(line, desc);
    GByteArray *styles = g_byte_array_new();
    size_t key_end = 2 + strlen(key);
    g_byte_array_set_size(styles, (guint)line->len);
    memset(styles->data, TEXT, line->len);
    memset(styles->data + 2, CODE, key_end - 2);
    if (key_end + (size_t)pad < line->len) {
        memset(styles->data + key_end + (size_t)pad, MUTED, line->len - key_end - (size_t)pad);
    }
    wrap_spans(rows, line->str, width, (Style){.selectable = true}, styles->data);
    g_byte_array_unref(styles);
    g_string_free(line, true);
}

static void help_modal_rows(UI *u, GPtrArray *rows, int width) {
    help_section(rows, "Composer & Keyboard Shortcuts", width);
    help_item(rows, "/ or Ctrl+P", "Open slash command palette", width);
    help_item(rows, "@file", "Autocomplete & insert workspace file paths", width);
    help_item(rows, "Shift+Enter", "Insert newline without sending", width);
    help_item(rows, "Ctrl+V", "Paste text or clipboard content", width);
    help_item(rows, "Ctrl+A / E / K", "Jump to line start, end, or kill to end", width);
    help_item(rows, "Ctrl+Bksp / Del", "Delete previous or next word", width);
    help_item(rows, "Ctrl+C", "Clear composer input or queued prompt", width);
    help_item(rows, "Esc twice", "Stop a running agent turn immediately", width);
    help_item(rows, "Ctrl+Q", "Quit Colosseum cleanly", width);

    help_section(rows, "Chat, Scrolling & Mouse", width);
    help_item(rows, "Alt+↑/↓ · PgUp/Dn", "Scroll conversation history", width);
    help_item(rows, "Home / End", "Jump to top or latest message", width);
    help_item(rows, "Click status row", "Expand or collapse tool calls & outputs", width);
    help_item(rows, "Drag text", "Select & auto-copy to clipboard", width);
    help_item(rows, "Hover clipped row", "Smoothly marquee-scroll truncated text", width);

    help_section(rows, "Models & Providers", width);
    help_item(rows, "/providers", "Switch, edit providers, per-role models, UA & settings", width);
    help_item(rows, "/connect", "Add OpenAI, Anthropic, Google, or custom API (+ User-Agent)", width);
    help_item(rows, "/model", "Pick models per role (Main/Explore/Work/Review/Title)", width);
    if (u->gladius_available) {
        help_item(rows, "/gladius", "Arena.ai native API dashboard & accounts", width);
        help_item(rows, "/prepare [N]", "Prepare frontier Arena.ai battles", width);
    } else {
        help_item(rows, "/effort", "Set reasoning effort (model-aware: off..max)", width);
    }

    help_section(rows, "Workspace & Agent Tools", width);
    help_item(rows, "/cd <dir>", "Change active workspace directory", width);
    help_item(rows, "/plan  ·  /todo", "View agent execution blueprint or task list", width);
    help_item(rows, "/diff  ·  /activity", "Inspect Git diff or latest tool outputs", width);
    help_item(rows, "/studio  ·  /packs", "Tile hub for Packs, Agents, Skills & MCP + Lua/INI editor", width);
    help_item(rows, "/agents  ·  /skills", "Open Studio directly on Agents or Skills tab", width);
    help_item(rows, "/mcp", "Manage & test MCP servers in Studio (or CLI args)", width);
    help_item(rows, "/subagents", "Inspect live or completed subagents & reports", width);
    help_item(rows, "/read <path>", "Quick-read a workspace file or directory", width);

    help_section(rows, "Sessions & System", width);
    help_item(rows, "/sessions  ·  /new", "Switch, delete, or start a new session", width);
    help_item(rows, "/rename <title>", "Rename the active session", width);
    help_item(rows, "/undo  ·  /redo", "Roll back or redo turns (conversation + files)", width);
    help_item(rows, "/compact [new|fast]", "Compact into a new epoch (fast = mechanical, no LLM summary)", width);
    help_item(rows, "/stats  ·  /status", "Open the compact stats table or quick status notice", width);
    help_item(rows, "/reset confirm", "Delete all sessions & every SQLite session file", width);
    help_item(rows, "/thinking", "Toggle visibility of model reasoning & thoughts", width);
    help_item(rows, "/theme", "Live-preview & switch built-in or custom themes", width);
    help_item(rows, "/copy  ·  /export", "Copy last reply or export session to Markdown", width);
    help_item(rows, "/update", "Check GitHub releases, update & restart", width);
}

static void update_modal_rows(UI *u, GPtrArray *rows, int width) {
    const UpdateStatus *st = &u->update_status;
    if (st->state == UPDATE_CHECKING) {
        wrap(rows, "Checking GitHub Releases for a newer version of Colosseum…", width,
             (Style){.color = MUTED});
        return;
    }
    if (st->state == UPDATE_AVAILABLE || st->state == UPDATE_DOWNLOADING ||
        st->state == UPDATE_VERIFYING || st->state == UPDATE_INSTALLING ||
        st->state == UPDATE_RESTARTING) {
        g_autofree char *ver_line =
            g_strdup_printf("v%s  →  v%s  (%s)",
                            st->current_version ? st->current_version : COLOSSEUM_VERSION,
                            st->latest_version ? st->latest_version : "?",
                            updater_platform_target());
        wrap(rows, ver_line, width,
             (Style){.mark = "↑", .color = ACCENT, .ink = ADDED, .indent = 2, .bold = true});
        if (st->state == UPDATE_DOWNLOADING || st->state == UPDATE_VERIFYING ||
            st->state == UPDATE_INSTALLING || st->state == UPDATE_RESTARTING) {
            gap(rows);
            int bar_w = CLAMP(width - 10, 12, 36);
            int fill = CLAMP((bar_w * st->progress_pct) / 100, 0, bar_w);
            GString *bar = g_string_new("[");
            for (int i = 0; i < bar_w; i++) {
                g_string_append(bar, i < fill ? "█" : "░");
            }
            g_string_append_printf(bar, "] %d%%", st->progress_pct);
            wrap(rows, bar->str, width, (Style){.color = ACCENT, .indent = 2, .bold = true});
            g_string_free(bar, true);
            if (st->message && *st->message) {
                wrap(rows, st->message, width, (Style){.color = TEXT, .indent = 2});
            }
        }
        if (st->release_notes && *st->release_notes) {
            gap(rows);
            wrap(rows, "Release notes", width,
                 (Style){.mark = "▸", .color = HEADING, .ink = ACCENT, .indent = 2, .bold = true});
            formatted(rows, st->release_notes, width, (Style){.indent = 2, .selectable = true},
                      true);
        }
        if (st->release_url && *st->release_url) {
            gap(rows);
            wrap(rows, st->release_url, width, (Style){.color = LINK, .indent = 2, .selectable = true});
        }
        return;
    }
    if (st->state == UPDATE_UP_TO_DATE) {
        g_autofree char *ok_line = g_strdup_printf(
            "Colosseum v%s is up to date (latest release: %s).",
            st->current_version ? st->current_version : COLOSSEUM_VERSION,
            st->tag_name && *st->tag_name ? st->tag_name : COLOSSEUM_VERSION);
        wrap(rows, ok_line, width,
             (Style){.mark = "✓", .color = ADDED, .ink = ADDED, .indent = 2, .bold = true});
        return;
    }
    if (st->state == UPDATE_ERROR) {
        wrap(rows, st->message && *st->message ? st->message : "Could not check for updates.",
             width, (Style){.mark = "!", .color = REMOVED, .ink = REMOVED, .indent = 2});
        return;
    }
    wrap(rows, "Press R to check GitHub Releases for updates.", width, (Style){.color = MUTED});
}

static char *compact_token_count(gint64 n) {
    if (n >= 1000000) {
        return g_strdup_printf("%.1fM", (double)n / 1000000.0);
    }
    if (n >= 1000) {
        return g_strdup_printf("%.1fk", (double)n / 1000.0);
    }
    return g_strdup_printf("%" G_GINT64_FORMAT, n);
}

static void stats_modal_rows(UI *u, GPtrArray *rows, int width) {
    const AgentStats *st = u->agent ? &u->agent->stats : NULL;
    if (!st) {
        wrap(rows, "No active agent stats.", width, (Style){.color = MUTED});
        return;
    }
    ProviderConfig *prov = config_active_provider(u->config);
    bool cw_auto = true;
    int eff_cw = llm_effective_context_window(u->config, &cw_auto);
    int trigger = (int)((gint64)eff_cw * 85 / 100);
    int ctx_pct = (eff_cw > 0 && st->last_prompt_tokens > 0)
                      ? (int)MIN(100, ((gint64)st->last_prompt_tokens * 100) / eff_cw)
                      : 0;
    int hit_pct = st->total_prompt_tokens > 0
                      ? (int)((st->total_cached_tokens * 100) / MAX(1, st->total_prompt_tokens))
                      : 0;
    help_section(rows, "Model & Runtime", width);
    g_autofree char *prov_line = g_strdup_printf(
        "%s · %s", prov && prov->name ? prov->name : "(none)",
        u->config->provider_kind ? u->config->provider_kind : "openai");
    help_item(rows, "Provider", prov_line, width);
    help_item(rows, "Model", (u->config->model && *u->config->model) ? u->config->model : "(not set)",
              width);
    g_autofree char *agent_line = g_strdup_printf(
        "%s · effort %s", u->config->active_agent ? u->config->active_agent : "coding",
        u->config->effort ? u->config->effort : "off");
    help_item(rows, "Agent", agent_line, width);
    g_autofree char *epoch_line =
        g_strdup_printf("%d · %d steps · %d compactions", st->epoch, st->steps, st->compactions);
    help_item(rows, "Epoch", epoch_line, width);

    help_section(rows, "Context & Compaction", width);
    g_autofree char *win_fmt = compact_token_count(eff_cw);
    g_autofree char *last_fmt = compact_token_count(st->last_prompt_tokens);
    g_autofree char *trig_fmt = compact_token_count(trigger);
    g_autofree char *win_line = g_strdup_printf("%s (%d tokens · %s)", win_fmt, eff_cw,
                                                cw_auto ? "auto-detected" : "manual override");
    help_item(rows, "Window", win_line, width);
    g_autofree char *usage_line =
        g_strdup_printf("%s / %s (%d%%)", last_fmt, win_fmt, ctx_pct);
    help_item(rows, "Last prompt", usage_line, width);
    g_autofree char *trig_line = g_strdup_printf("85%% · ~%s tokens", trig_fmt);
    help_item(rows, "Auto-compact", trig_line, width);

    help_section(rows, "Tokens", width);
    g_autofree char *p = compact_token_count(st->total_prompt_tokens);
    g_autofree char *c = compact_token_count(st->total_cached_tokens);
    g_autofree char *o = compact_token_count(st->total_completion_tokens);
    g_autofree char *r = compact_token_count(st->total_reasoning_tokens);
    g_autofree char *prompt_line =
        g_strdup_printf("%s total · %s cached (%d%% hit)", p, c, hit_pct);
    help_item(rows, "Prompt", prompt_line, width);
    g_autofree char *output_line = g_strdup_printf("%s output · %s reasoning", o, r);
    help_item(rows, "Completion", output_line, width);

    if (!u->work && config_is_gladius(u->config) && u->agent && u->agent->gladius_session_id &&
        *u->agent->gladius_session_id) {
        help_section(rows, "Gladius / Arena", width);
        help_item(rows, "Arena session", u->agent->gladius_session_id, width);
        g_autofree char *acct_line =
            g_strdup_printf("%s · %s%s%s",
                            u->agent->gladius_account_id ? u->agent->gladius_account_id : "auto",
                            u->agent->gladius_mode ? u->agent->gladius_mode : "direct",
                            u->agent->gladius_channel ? " · channel " : "",
                            u->agent->gladius_channel ? u->agent->gladius_channel : "");
        help_item(rows, "Account", acct_line, width);
        if (u->agent->gladius_zebench_score >= 0.0 || u->agent->gladius_quota_pct >= 0.0) {
            GString *gs = g_string_new(NULL);
            if (u->agent->gladius_zebench_score >= 0.0) {
                g_string_append_printf(gs, "ZeBench %.2f", u->agent->gladius_zebench_score);
            }
            if (u->agent->gladius_quota_pct >= 0.0) {
                g_string_append_printf(gs, "%squota %.0f%%", gs->len ? " · " : "",
                                       u->agent->gladius_quota_pct);
            }
            help_item(rows, "Frontier", gs->str, width);
            g_string_free(gs, true);
        }
    }

    help_section(rows, "Workspace", width);
    help_item(rows, "Directory", u->session->path ? u->session->path : ".", width);
    g_autofree char *qline = g_strdup_printf("%u queued", agent_queue_len(u->agent));
    help_item(rows, "Queue", qline, width);
}

static void modal(UI *u, gint64 now) {
    Canvas *c = &u->canvas;
    g_autoptr(GPtrArray) effort_levels =
        (u->page == EFFORT) ? llm_supported_effort_levels(u->config) : NULL;
    static const char *const preset_labels[] = {"OpenAI", "Anthropic", "Google", "Gladius"};
    int preset_count = u->gladius_available ? (int)G_N_ELEMENTS(preset_labels)
                                            : (int)G_N_ELEMENTS(preset_labels) - 1;
    bool is_gladius_models = (u->page == MODELS && config_is_gladius(u->config));
    int max_w = u->page == DIFF ? 96
                : (is_gladius_models || u->page == CONNECT ? 96
                   : (u->page == GLADIUS
                          ? 94
                          : (u->page == SUBAGENTS || u->page == PLAN || u->page == HELP
                                 ? 92
                                 : (u->page == PACKS || u->page == UPDATE
                                        ? 86
                                        : (u->page == MODELS || u->page == PROVIDERS ||
                                                   u->page == STATS
                                               ? 82
                                               : 74)))));
    int w = MIN(u->chat_area.w, max_w);
    int body = w - 6;
    bool sub_detail = u->page == SUBAGENTS && u->subagents && u->subagent_detail_idx >= 0 &&
                      u->subagent_detail_idx < (int)u->subagents->len;
    if (u->page == DIFF && u->diff.text && !u->diff_files) {
        u->diff_files = diff_parse_files(u->diff.text);
    }
    bool diff_list = u->page == DIFF && !u->diff_file;
    bool picker = u->page == SESSIONS || u->page == THEMES || u->page == EFFORT ||
                  u->page == PROVIDERS || diff_list ||
                  (u->page == SUBAGENTS && !sub_detail);
    int count = 0;
    const char *hint = "↑↓ scroll", *title = NULL;
    g_autofree char *heading = NULL;

    if (u->page == CONNECT) {
        count = 13;
        title = u->connect_edit_id ? "Edit provider" : "Add provider";
        hint = u->gladius_available
                   ? "Tab/↑↓ field   Alt+1..4 preset   Ctrl+V paste   Enter save"
                   : "Tab/↑↓ field   Alt+1..3 preset   Ctrl+V paste   Enter save";
    } else if (u->page == MODELS) {
        int nmodels = u->filtered_models ? (int)u->filtered_models->len : 0;
        count = CLAMP(nmodels, 1, is_gladius_models ? 13 : 11) + (is_gladius_models ? 6 : 5);
        ProviderConfig *prov = config_active_provider(u->config);
        heading = is_gladius_models
                      ? g_strdup_printf("Models · Gladius [%s]", config_slot_name(u->model_slot))
                      : g_strdup_printf("Models · %s [%s]", prov ? prov->name : "no provider",
                                        config_slot_name(u->model_slot));
        title = heading;
        hint = is_gladius_models
                   ? "Alt+1..5 role   Type filter   Enter pick   ^R refresh   ^P prepare   Tab provider"
                   : "Alt+1..5 role   Type filter or ID   Click/Enter pick   Tab provider";
    } else if (u->page == GLADIUS) {
        if (!u->rows || u->layout_width != body || u->gladius_info_job || u->prepare_work) {
            g_clear_pointer(&u->rows, g_ptr_array_unref);
            u->rows = g_ptr_array_new_with_free_func(g_free);
            u->layout_width = body;
            gladius_dashboard_rows(u, u->rows, body, now);
        }
        count = (int)u->rows->len + 2;
        title = "Gladius · Arena.ai Native API";
        hint = u->prepare_work
                   ? "M models   C cancel prepare   F frontier   B battle:a   R refresh   Esc close"
                   : "M models   P prepare +1   F frontier   B battle:a   R refresh   X prune   Esc close";
    } else if (u->page == PROVIDERS) {
        int np = u->config->providers ? (int)u->config->providers->len : 0;
        count = CLAMP(np + 1, 2, 10) + 5;
        title = "Providers";
        hint = u->prov_inline_edit
                   ? "Type value   Enter save   Esc cancel"
                   : "Click/Enter use   A add   E edit   M models   1..5 role   U UA   X ctx   F effort   T thoughts   D del";
    } else if (u->page == PACKS) {
        ProtocolProfile *prof = u->agent ? u->agent->profile : NULL;
        if (u->pack_detail_name && prof) {
            int ncmd = 0, en_cmd = 0;
            for (guint i = 0; prof->commands && i < prof->commands->len; i++) {
                const CommandSpec *cs = prof->commands->pdata[i];
                if (cs->pack_name && g_ascii_strcasecmp(cs->pack_name, u->pack_detail_name) == 0 &&
                    !g_str_equal(cs->name, "report")) {
                    ncmd++;
                    if (cs->enabled) {
                        en_cmd++;
                    }
                }
            }
            count = CLAMP(ncmd, 1, 14) + 2;
            heading = g_strdup_printf("Pack · %s  (%d/%d cmds)", u->pack_detail_name, en_cmd, ncmd);
            title = heading;
            hint = "Space/Enter/Click toggle cmd   ←/Esc back";
        } else {
            int np = (prof && prof->packs) ? (int)prof->packs->len : 0;
            int en = 0;
            for (int i = 0; i < np; i++) {
                const PackInfo *pk = prof->packs->pdata[i];
                if (pk->enabled) {
                    en++;
                }
            }
            count = CLAMP(np, 1, 12) + 2;
            heading = g_strdup_printf("Packs   %d/%d enabled", en, np);
            title = heading;
            hint = "Space/Enter/Click toggle   →/C commands   R reload   Esc close";
        }
    } else if (picker) {
        if (u->page == SESSIONS) {
            count = u->sessions ? (int)u->sessions->len : 0;
            title = "Workspace sessions";
            hint = "Click/Enter open   D/Del delete   Esc close";
        } else if (u->page == DIFF) {
            count = u->diff_files ? (int)u->diff_files->len : 0;
            title = "Workspace changes";
            hint = count ? "Click/Enter file   ↑↓ select   Esc close"
                         : "No workspace diff   Esc close";
        } else if (u->page == SUBAGENTS) {
            count = u->subagents ? (int)u->subagents->len : 0;
            heading = g_strdup_printf("Subagents (%d)", count);
            title = heading;
            hint = count ? "Click/Enter inspect   X stop   Esc close" : "No subagents yet   Esc close";
        } else if (u->page == EFFORT) {
            count = effort_levels ? (int)effort_levels->len : 0;
            title = "Reasoning effort";
            hint = "↑↓ or click to select   Enter save   Esc cancel";
        } else {
            count = theme_total_count();
            title = "Color theme";
            hint = "↑↓/hover preview   Click/Enter save   R reload   Esc restore";
        }
    } else {
        if (!u->rows || u->layout_width != body) {
            g_clear_pointer(&u->rows, g_ptr_array_unref);
            u->rows = g_ptr_array_new_with_free_func(g_free);
            u->layout_width = body;
            if (u->page == TODO) {
                todo_rows(u, u->rows, body, true);
            }
            if (u->page == PLAN) {
                if (u->plan && *u->plan) {
                    formatted(u->rows, u->plan, body, (Style){.selectable = true}, true);
                } else {
                    wrap(u->rows,
                         "No plan yet. The agent creates a detailed plan for multi-step tasks.",
                         body, (Style){.color = MUTED});
                }
            }
            if (u->page == HELP) {
                help_modal_rows(u, u->rows, body);
            }
            if (u->page == UPDATE) {
                update_modal_rows(u, u->rows, body);
            }
            if (u->page == STATS) {
                stats_modal_rows(u, u->rows, body);
            }
            if (u->page == SUBAGENTS && sub_detail) {
                subagent_detail_rows(u, u->subagents->pdata[u->subagent_detail_idx], u->rows, body,
                                     now);
            }
            if (u->page == DIFF && u->diff_file) {
                const DiffFileInfo *df = NULL;
                for (guint di = 0; u->diff_files && di < u->diff_files->len; di++) {
                    const DiffFileInfo *cand = u->diff_files->pdata[di];
                    if (cand->path && g_str_equal(cand->path, u->diff_file)) {
                        df = cand;
                        break;
                    }
                }
                if (df) {
                    patch_rows(u->rows, df->patch, body, false);
                } else {
                    wrap(u->rows, "This file is no longer in the diff.", body,
                         (Style){.color = MUTED});
                }
            } else if (u->page == DIFF && !u->diff.text) {
                wrap(u->rows, "Loading workspace diff…", body, (Style){.color = MUTED});
            }
        }
        count = (int)u->rows->len + (u->page == UPDATE ? 2 : 0);
        if (u->page == TODO) {
            heading = g_strdup_printf("Todo   %d/%d", u->done_count, u->todo_count);
            hint = "↑↓/PgUp/PgDn scroll   P plan   Esc close";
        } else if (u->page == PLAN) {
            heading = g_strdup("Plan");
            hint = "↑↓/PgUp/PgDn scroll   T todo   Esc close";
        } else if (u->page == HELP) {
            heading = g_strdup("Help · Controls, Shortcuts & Commands");
            hint = "↑↓/PgUp/PgDn scroll   Home/End jump   Esc close";
        } else if (u->page == STATS) {
            heading = g_strdup("Stats · Context, Cache & Tokens");
            hint = "↑↓/PgUp/PgDn scroll   Home/End jump   Esc close";
        } else if (u->page == DIFF && u->diff_file) {
            const DiffFileInfo *df = NULL;
            for (guint di = 0; u->diff_files && di < u->diff_files->len; di++) {
                const DiffFileInfo *cand = u->diff_files->pdata[di];
                if (cand->path && g_str_equal(cand->path, u->diff_file)) {
                    df = cand;
                    break;
                }
            }
            heading = df ? g_strdup_printf("Diff · %s  +%d -%d", df->path, df->added,
                                           df->removed)
                         : g_strdup("Diff");
            hint = "↑↓/PgUp/PgDn scroll   Backspace/Esc back";
        } else if (u->page == UPDATE) {
            if (u->update_status.state == UPDATE_AVAILABLE) {
                heading = g_strdup_printf("New Version Available · v%s",
                                          u->update_status.latest_version
                                              ? u->update_status.latest_version
                                              : "");
                hint = "Enter Update & Restart   Esc Not now   ↑↓ scroll notes";
            } else if (u->update_status.state == UPDATE_DOWNLOADING ||
                       u->update_status.state == UPDATE_VERIFYING ||
                       u->update_status.state == UPDATE_INSTALLING ||
                       u->update_status.state == UPDATE_RESTARTING) {
                heading = g_strdup("Updating Colosseum…");
                hint = "Downloading, verifying SHA-256 & restarting automatically";
            } else {
                heading = g_strdup("Colosseum Updates");
                hint = "R Check again   Esc close";
            }
        } else if (sub_detail) {
            const SubAgentSnapshot *sub = u->subagents->pdata[u->subagent_detail_idx];
            heading = g_strdup_printf("Subagent · %s [%s]", sub->name,
                                      sub->role ? sub->role : "work");
            hint = "↑↓/PgUp/PgDn scroll   Backspace list   Esc close";
        }
        title = heading ? heading : "Workspace changes";
    }
    if (u->pending_delete || u->pending_delete_provider) {
        count = 4;
    }
    int room = c->h - u->chat_area.y;
    int legend = u->page == THEMES;
    int shown = CLAMP(count, 1, MAX(1, room - 5 - legend)), h = shown + 5 + legend;
    double mp = u->motion && u->modal_opened ? CLAMP((now - u->modal_opened) / 190000., 0., 1.) : 1.;
    double ease = 1. - pow(1. - mp, 3);
    if (mp < 1.) {
        u->animating = true;
    }
    int cur_h = MAX(3, (int)lround(h * ease));
    int x = u->chat_area.x + (u->chat_area.w - w) / 2;
    int y = u->chat_area.y + (room - cur_h) / 2;
    u->modal_box = (Area){x, y, w, cur_h};
    u->modal_area = (Area){x + 1, y + 1, w - 2, MAX(1, cur_h - 2)};
    g_array_set_size(u->hits, 0);
    g_array_set_size(u->select_lines, 0);
    g_array_set_size(u->visible_images, 0);
    const int *rgb = theme_get(c->theme)->rgb;
    rect(c, x, y, w, cur_h, PANEL);
    rect_rgb(c, x, y, 1, cur_h, blend(rgb[BORDER], rgb[ACCENT], ease));
    int rule_w = (int)lround((w - 2) * ease);
    if (rule_w > 0) {
        g_autoptr(GString) rule = g_string_sized_new(3 * (size_t)rule_w);
        for (int i = 0; i < rule_w; i++) {
            g_string_append(rule, "─");
        }
        label_rgb(c, x + 1 + (w - 2 - rule_w) / 2, y, rule_w,
                  blend(rgb[ACCENT], rgb[BORDER], ease), false, rule->str);
    }
    int close_width = w < 44 ? 5 : 11;
    label_rgb(c, x + 3, y + 1, w - close_width - 4, blend(rgb[MUTED], rgb[ACCENT], ease), true,
              title);
    add_hit(u, x + w - close_width, y + 1, close_width - 1, HIT_MODAL_CLOSE, 0, NULL, true, true);
    label(c, x + w - close_width, y + 1, close_width - 1, MUTED, false,
          w < 44 ? "Esc" : "Esc close");

    int vis_shown = MAX(0, cur_h - 4 - legend);
    int content_bottom = y + cur_h - 2;

    if (u->page == CONNECT) {
        // Row 1: clickable quick preset pills (no clutter, no double bars!)
        int py = y + 2;
        if (py < content_bottom) {
            int px = x + 3;
            label(c, px, py, 6, MUTED, false, "Quick:");
            px += 7;
            for (int p = 0; p < preset_count; p++) {
                g_autofree char *plbl = g_strdup_printf("%d:%s", p + 1, preset_labels[p]);
                int plen = (int)strlen(plbl) + 2;
                if (px + plen >= x + w - 2) {
                    break;
                }
                bool hov = hovered(u, px, py, plen);
                rect(c, px, py, plen, 1, hov ? BORDER : RAISED);
                add_hit(u, px, py, plen, HIT_CONNECT_PRESET, p, NULL, false, true);
                label(c, px + 1, py, plen - 2, hov ? ACCENT : TEXT, hov, plbl);
                px += plen + 1;
            }
        }
        static const char *const labels[4] = {
            "Provider Name (e.g. OpenAI, Anthropic, Google, Local)",
            "Base URL (OpenAI-compatible, Anthropic, or Google API)",
            "API Key (optional for local servers; Ctrl+V to paste)",
            "Custom User-Agent (optional override, e.g. Claude-Code/2.1.0)"};
        int fstep = (content_bottom - (y + 3) >= 12) ? 3 : 2;
        for (int f = 0; f < 4; f++) {
            int fy = y + 3 + f * fstep;
            if (fy + 1 >= content_bottom) {
                break;
            }
            bool active = u->connect_focus == f;
            label(c, x + 3, fy, body, active ? ACCENT : MUTED, active, labels[f]);
            rect(c, x + 3, fy + 1, body, 1, active ? RAISED : INK);
            add_hit(u, x + 3, fy + 1, body, HIT_CONNECT_FIELD, f, NULL, false, true);
            label(c, x + 3, fy + 1, 2, active ? ACCENT : BORDER, active, active ? "›" : " ");
            if (active) {
                editor_line(u, x + 5, fy + 1, body - 3, u->connect_fields[f]->str,
                            u->connect_cursor[f]);
            } else {
                g_autofree char *disp =
                    f == 2 ? mask_api_key(u->connect_fields[2]->str)
                           : g_strdup(u->connect_fields[f]->str);
                label(c, x + 5, fy + 1, body - 3, *disp ? TEXT : MUTED, false,
                      *disp ? disp : (f == 3 ? "(inherit global)" : "(empty)"));
            }
        }
        // Clickable Save / Cancel buttons row
        int by = MIN(content_bottom - 1, y + 3 + 4 * fstep);
        if (by >= y + 2 && by < content_bottom) {
            const char *save_lbl = " Save & pick model ";
            int sw = (int)strlen(save_lbl);
            bool shov = hovered(u, x + 3, by, sw);
            rect(c, x + 3, by, sw, 1, shov ? ADDED : ACCENT);
            add_hit(u, x + 3, by, sw, HIT_CONNECT_SAVE, 0, NULL, false, true);
            label(c, x + 3, by, sw, INK, true, save_lbl);

            const char *cancel_lbl = " Cancel ";
            int cw = (int)strlen(cancel_lbl);
            int cx = x + 3 + sw + 2;
            bool chov = hovered(u, cx, by, cw);
            rect(c, cx, by, cw, 1, chov ? BORDER : RAISED);
            add_hit(u, cx, by, cw, HIT_MODAL_CLOSE, 0, NULL, false, true);
            label(c, cx, by, cw, TEXT, false, cancel_lbl);
        }
    } else if (u->page == MODELS) {
        // Row 1 (y + 2): clickable Role Target Bar (works for ALL providers: OpenAI & Gladius!)
        if (y + 2 < content_bottom) {
            static const char *const slot_labels[MODEL_SLOT_COUNT] = {"1:Main", "2:Explore",
                                                                      "3:Work", "4:Review",
                                                                      "5:Title"};
            int rx = x + 3;
            label(c, rx, y + 2, 5, MUTED, false, "Role:");
            rx += 6;
            for (int sl = 0; sl < MODEL_SLOT_COUNT; sl++) {
                const char *sval = config_get_slot_model(u->config, (ModelSlot)sl);
                bool has_val = (sl != MODEL_SLOT_MAIN) && sval && *sval;
                bool active_sl = (int)u->model_slot == sl;
                g_autofree char *plbl =
                    has_val ? g_strdup_printf(" %s● ", slot_labels[sl])
                            : g_strdup_printf(" %s ", slot_labels[sl]);
                int pw = (int)g_utf8_strlen(plbl, -1);
                if (rx + pw >= x + w - 2) {
                    break;
                }
                bool hov = hovered(u, rx, y + 2, pw);
                rect(c, rx, y + 2, pw, 1, active_sl ? ACCENT : (hov ? BORDER : RAISED));
                add_hit(u, rx, y + 2, pw, HIT_MODEL_SLOT, sl, NULL, false, true);
                label(c, rx, y + 2, pw,
                      active_sl ? INK : (has_val ? ACCENT : (hov ? ACCENT : TEXT)),
                      active_sl || hov, plbl);
                rx += pw + 1;
            }
            const char *cur_val = config_get_slot_model(u->config, u->model_slot);
            if (rx + 8 < x + w - 2) {
                g_autofree char *cur_disp =
                    (cur_val && *cur_val) ? g_strdup_printf("= %s", cur_val)
                                          : g_strdup("= (inherit)");
                label(c, rx + 1, y + 2, MAX(0, x + w - 2 - rx - 1), MUTED, false, cur_disp);
            }
        }
        // Row 2 (y + 3): clickable top action bar (filter box + Gladius/Provider pills)
        int filter_y = y + 3;
        if (filter_y < content_bottom) {
            int right_edge = x + w - 2;
            const char *sw_lbl = is_gladius_models ? "[Provider]" : "Switch provider [Tab]";
            int sw_w = (int)strlen(sw_lbl);
            int sx = right_edge - sw_w;
            if (sx > x + 22) {
                bool shov = hovered(u, sx, filter_y, sw_w);
                rect(c, sx, filter_y, sw_w, 1, shov ? BORDER : RAISED);
                add_hit(u, sx, filter_y, sw_w, HIT_MODELS_SWITCH_PROVIDER, 0, NULL, false, true);
                label(c, sx, filter_y, sw_w, shov ? ACCENT : MUTED, false, sw_lbl);
                right_edge = sx - 1;
            }
            if (is_gladius_models) {
                const char *gl_lbl = "[Gladius]";
                int gl_w = (int)strlen(gl_lbl);
                if (right_edge - gl_w > x + 24) {
                    int gx = right_edge - gl_w;
                    bool ghov = hovered(u, gx, filter_y, gl_w);
                    rect(c, gx, filter_y, gl_w, 1, ghov ? BORDER : RAISED);
                    add_hit(u, gx, filter_y, gl_w, HIT_OPEN_PAGE, GLADIUS, NULL, false, true);
                    label(c, gx, filter_y, gl_w, ghov ? ACCENT : TEXT, false, gl_lbl);
                    right_edge = gx - 1;
                }
                const char *pr_lbl = "[Prepare ^P]";
                int pr_w = (int)strlen(pr_lbl);
                if (right_edge - pr_w > x + 24) {
                    int px = right_edge - pr_w;
                    bool phov = hovered(u, px, filter_y, pr_w);
                    rect(c, px, filter_y, pr_w, 1, phov ? BORDER : RAISED);
                    add_hit(u, px, filter_y, pr_w, HIT_GLADIUS_PREPARE, 0, NULL, false, true);
                    label(c, px, filter_y, pr_w, phov ? ADDED : ADDED, false, pr_lbl);
                    right_edge = px - 1;
                }
                const char *rf_lbl = "[Refresh ^R]";
                int rf_w = (int)strlen(rf_lbl);
                if (right_edge - rf_w > x + 22) {
                    int rx = right_edge - rf_w;
                    bool rhov = hovered(u, rx, filter_y, rf_w);
                    rect(c, rx, filter_y, rf_w, 1, rhov ? BORDER : RAISED);
                    add_hit(u, rx, filter_y, rf_w, HIT_MODELS_REFRESH, 0, NULL, false, true);
                    label(c, rx, filter_y, rf_w, rhov ? ACCENT : ACCENT, false, rf_lbl);
                    right_edge = rx - 1;
                }
            }
            int filter_w = MAX(10, right_edge - (x + 3) - 1);
            rect(c, x + 3, filter_y, filter_w, 1, RAISED);
            label(c, x + 4, filter_y, 1, ACCENT, true, "›");
            if (u->model_filter->len) {
                editor_line(u, x + 6, filter_y, filter_w - 4, u->model_filter->str,
                            u->model_filter_cursor);
            } else {
                label(c, x + 6, filter_y, filter_w - 4, MUTED, false,
                      is_gladius_models
                          ? (u->model_slot == MODEL_SLOT_MAIN
                                 ? "Filter prepared, ZeBench, frontier, or direct…"
                                 : (u->model_slot == MODEL_SLOT_TITLE
                                        ? "Filter direct models for session titles…"
                                        : "Filter frontier, battle, or direct models…"))
                          : "Filter models or type custom ID…");
            }
        }
        int status_y = y + 4;
        if (status_y < content_bottom) {
            if (u->model_fetch) {
                static const char *const sp[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
                ProviderConfig *prov = config_active_provider(u->config);
                g_autofree char *loading =
                    is_gladius_models
                        ? g_strdup_printf("%s Loading Gladius prepared chats & Arena catalog…",
                                          sp[u->motion ? (now / 80000) % G_N_ELEMENTS(sp) : 0])
                        : g_strdup_printf("%s Fetching models from %s…",
                                          sp[u->motion ? (now / 80000) % G_N_ELEMENTS(sp) : 0],
                                          (prov && prov->name && *prov->name) ? prov->name
                                                                              : u->config->base_url);
                label(c, x + 3, status_y, body, ACCENT, false, loading);
            } else if (u->model_fetch_error &&
                       (!u->fetched_models || u->fetched_models->len == 0)) {
                label(c, x + 3, status_y, body, REMOVED, false, u->model_fetch_error);
            } else if (is_gladius_models) {
                int n_prep = 0, n_mode = 0, n_dir = 0;
                for (guint i = 0; u->filtered_models && i < u->filtered_models->len; i++) {
                    const LlmModelInfo *mi = find_fetched_model(u, u->filtered_models->pdata[i]);
                    if (!mi) {
                        continue;
                    }
                    if (mi->kind == LLM_MODEL_PREPARED) {
                        n_prep++;
                    } else if (mi->kind == LLM_MODEL_FRONTIER || mi->kind == LLM_MODEL_BATTLE) {
                        n_mode++;
                    } else {
                        n_dir++;
                    }
                }
                g_autofree char *st = NULL;
                if (u->model_slot != MODEL_SLOT_MAIN) {
                    st = g_strdup_printf(
                        "%d modes · %d direct  (one-shot prepared chats are Main-only)", n_mode,
                        n_dir);
                } else if (u->model_fetch_error) {
                    st = g_strdup_printf("%d prepared · %d modes · %d direct  ·  %s", n_prep,
                                         n_mode, n_dir, u->model_fetch_error);
                } else {
                    st = g_strdup_printf("%d prepared · %d modes · %d direct", n_prep, n_mode,
                                         n_dir);
                }
                label(c, x + 3, status_y, body, u->model_fetch_error ? EMPHASIS : MUTED, false, st);
            } else {
                int total = u->filtered_models ? (int)u->filtered_models->len : 0;
                g_autofree char *st =
                    g_strdup_printf("%d option%s available for %s", total, total == 1 ? "" : "s",
                                    config_slot_name(u->model_slot));
                label(c, x + 3, status_y, body, MUTED, false, st);
            }
        }
        int detail_reserve = (is_gladius_models && content_bottom - (y + 5) >= 3) ? 1 : 0;
        int list_y = y + 5;
        int list_h = MAX(0, content_bottom - list_y - detail_reserve);
        int total = u->filtered_models ? (int)u->filtered_models->len : 0;
        const char *cur_slot_val = config_get_slot_model(u->config, u->model_slot);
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
                bool is_inherit = g_str_equal(id, "(inherit)");
                bool active = is_inherit ? (!cur_slot_val || !*cur_slot_val)
                                         : (cur_slot_val && g_str_equal(cur_slot_val, id));
                if (selected) {
                    rect(c, x + 1, line, w - 2, 1, RAISED);
                }
                bool rhov = hovered(u, x + 1, line, w - 2);
                add_hit(u, x + 1, line, w - 2, HIT_MODAL_PICK, i, NULL, !selected, true);
                label(c, x + 2, line, 1, ACCENT, true, selected ? "›" : (active ? "★" : " "));
                const LlmModelInfo *info = is_inherit ? NULL : find_fetched_model(u, id);
                if (is_inherit) {
                    const char *desc =
                        is_gladius_models
                            ? (u->model_slot == MODEL_SLOT_TITLE
                                   ? "(default) — use `max` on warm browser (auto-delete)"
                                   : "(inherit) — direct main model, or `max` if main is frontier")
                            : "(inherit) — use main provider model";
                    label_marquee(u, x + 4, line, body - 2, active ? ACCENT : ADDED,
                                  selected || active, desc, rhov || selected, now);
                } else if (is_gladius_models && info) {
                    int cx = x + 4;
                    int right_lim = x + w - 2;
                    if (info->kind == LLM_MODEL_PREPARED) {
                        g_autofree char *ch_up =
                            g_ascii_strup(info->channel ? info->channel : "?", -1);
                        g_autofree char *tag = g_strdup_printf("[PREP %s]", ch_up);
                        label(c, cx, line, 8, info->used ? MUTED : ACCENT, !info->used, tag);
                        cx += 9;
                        // Right-aligned metadata: ZeBench score + short session/acct
                        g_autofree char *zb =
                            info->zebench_score >= 0.0
                                ? g_strdup_printf("ZB %5.2f", info->zebench_score)
                                : g_strdup("ZB   —  ");
                        g_autofree char *meta = g_strdup_printf(
                            "%.8s%s%s%s", info->session_id ? info->session_id : "",
                            info->account_id ? " · " : "", info->account_id ? info->account_id : "",
                            info->used ? " [USED]" : "");
                        int zb_w = 8;
                        int meta_w = (w >= 76) ? MIN((int)strlen(meta), 22) : 0;
                        int name_w = MAX(8, right_lim - cx - zb_w - (meta_w ? meta_w + 2 : 0) - 1);
                        g_autofree char *disp =
                            (info->provider_name && info->model_name)
                                ? g_strdup_printf("%s / %s", info->provider_name, info->model_name)
                                : g_strdup(id);
                        label(c, cx, line, name_w,
                              info->used ? MUTED : (active ? ACCENT : TEXT),
                              selected || active, disp);
                        int zbx = cx + name_w + 1;
                        if (zbx + zb_w <= right_lim) {
                            label(c, zbx, line, zb_w,
                                  info->zebench_score >= 0.0 ? zebench_color(info->zebench_score)
                                                             : MUTED,
                                  info->zebench_score >= 9.0, zb);
                        }
                        if (meta_w > 0 && zbx + zb_w + 2 + meta_w <= right_lim) {
                            label(c, zbx + zb_w + 2, line, meta_w, MUTED, false, meta);
                        }
                    } else if (info->kind == LLM_MODEL_FRONTIER) {
                        label(c, cx, line, 10, ADDED, true, "[FRONTIER]");
                        cx += 11;
                        const char *disp =
                            (info->model_name && *info->model_name)
                                ? info->model_name
                                : "frontier — auto-claim best ZeBench prepared, fallback battle:a";
                        label(c, cx, line, MAX(8, right_lim - cx), active ? ACCENT : TEXT,
                              selected || active, disp);
                    } else if (info->kind == LLM_MODEL_BATTLE) {
                        g_autofree char *ch_up =
                            g_ascii_strup(info->channel ? info->channel : "A", -1);
                        g_autofree char *tag = g_strdup_printf("[BATTLE %s]", ch_up);
                        label(c, cx, line, 10, EMPHASIS, true, tag);
                        cx += 11;
                        const char *disp =
                            (info->model_name && *info->model_name) ? info->model_name : id;
                        label(c, cx, line, MAX(8, right_lim - cx), active ? ACCENT : TEXT,
                              selected || active, disp);
                    } else {
                        label(c, cx, line, 8, MUTED, false, "[DIRECT]");
                        cx += 9;
                        g_autofree char *tail = g_strdup_printf(
                            "%s%s%s%s", info->owned_by ? info->owned_by : "",
                            (info->capabilities && *info->capabilities) ? " [" : "",
                            (info->capabilities && *info->capabilities) ? info->capabilities : "",
                            (info->capabilities && *info->capabilities) ? "]" : "");
                        int free_w = info->is_free ? 7 : 0;
                        int tail_w = (w >= 64 && *tail) ? MIN((int)strlen(tail), 26) : 0;
                        int id_w = MAX(8, right_lim - cx - tail_w - free_w - (tail_w ? 2 : 0));
                        label(c, cx, line, id_w, active ? ACCENT : TEXT, selected || active, id);
                        int tx = cx + id_w + 1;
                        if (tail_w > 0 && tx + tail_w <= right_lim) {
                            label(c, tx, line, tail_w, MUTED, false, tail);
                            tx += tail_w + 1;
                        }
                        if (free_w > 0 && tx + free_w <= right_lim) {
                            label(c, tx, line, free_w, ADDED, false, "(free)");
                        }
                    }
                } else {
                    int id_w = (info && info->owned_by && w >= 56) ? body - 16 : body - 2;
                    label_marquee(u, x + 4, line, id_w, active ? ACCENT : TEXT, selected || active,
                                  id, rhov || selected, now);
                    if (info && info->owned_by && w >= 56) {
                        label_marquee(u, x + 4 + id_w + 1, line, 14, MUTED, false, info->owned_by,
                                      rhov, now);
                    }
                }
            }
        }
        // Selected model detail strip (full UUID, sibling, account, single-channel note)
        if (detail_reserve && total > 0 && u->picked >= 0 && u->picked < total) {
            int dy = content_bottom - 1;
            rect(c, x + 1, dy, w - 2, 1, INK);
            const char *sid = u->filtered_models->pdata[u->picked];
            const LlmModelInfo *sel_info = find_fetched_model(u, sid);
            g_autofree char *detail = NULL;
            if (sel_info && sel_info->kind == LLM_MODEL_PREPARED) {
                detail = g_strdup_printf(
                    "Session: %s · acct: %s%s%s",
                    sel_info->session_id ? sel_info->session_id : "?",
                    sel_info->account_id ? sel_info->account_id : "default",
                    (sel_info->sibling_summary && *sel_info->sibling_summary) ? " · sibling: " : "",
                    (sel_info->sibling_summary && *sel_info->sibling_summary)
                        ? sel_info->sibling_summary
                        : "");
            } else if (sel_info && sel_info->kind == LLM_MODEL_FRONTIER) {
                detail = g_strdup("Auto-claims highest-ZeBench unused prepared chat on an eligible "
                                  "account; falls back to single-channel battle:a.");
            } else if (sel_info && sel_info->kind == LLM_MODEL_BATTLE) {
                detail = g_strdup("Single-channel battle trick: stops rival channel & streams only "
                                  "the selected frontier channel.");
            } else if (sel_info && sel_info->kind == LLM_MODEL_DIRECT) {
                detail = g_strdup_printf(
                    "Direct Arena chat · org: %s · caps: %s · &thoughts forced ON",
                    sel_info->owned_by ? sel_info->owned_by : "arena",
                    (sel_info->capabilities && *sel_info->capabilities) ? sel_info->capabilities
                                                                        : "text");
            } else {
                detail = g_strdup_printf("Gladius target: %s · &thoughts forced ON", sid);
            }
            label(c, x + 3, dy, body, MUTED, false, detail);
        }
    } else if (u->page == GLADIUS) {
        // Clickable action pills row
        int ay = y + 2;
        if (ay < content_bottom) {
            struct {
                const char *lbl;
                HitAction act;
                int arg;
                int fg;
            } btns[] = {
                {"[Models M]", HIT_OPEN_PAGE, MODELS, ACCENT},
                {u->prepare_work ? "[Cancel C]" : "[Prepare +1 P]",
                 u->prepare_work ? HIT_GLADIUS_PREPARE_CANCEL : HIT_GLADIUS_PREPARE, 0,
                 u->prepare_work ? REMOVED : ADDED},
                {"[Frontier F]", HIT_GLADIUS_FRONTIER, 0, TEXT},
                {"[Battle:A B]", HIT_GLADIUS_BATTLE, 0, EMPHASIS},
                {"[Refresh R]", HIT_GLADIUS_REFRESH, 0, TEXT},
                {"[Prune X]", HIT_GLADIUS_PRUNE, 0, MUTED},
            };
            int bx = x + 3;
            for (size_t i = 0; i < G_N_ELEMENTS(btns); i++) {
                int bw = (int)strlen(btns[i].lbl);
                if (bx + bw >= x + w - 2) {
                    break;
                }
                bool hov = hovered(u, bx, ay, bw);
                rect(c, bx, ay, bw, 1, hov ? BORDER : RAISED);
                add_hit(u, bx, ay, bw, btns[i].act, btns[i].arg, NULL, false, true);
                label(c, bx, ay, bw, hov ? ACCENT : btns[i].fg, hov, btns[i].lbl);
                bx += bw + 1;
            }
        }
        int gy = y + 4;
        int gh = MAX(0, content_bottom - gy);
        if (u->rows && gh > 0) {
            timeline(u, u->rows, x + 3, gy, body, gh, false);
        }
    } else if (u->pending_delete_provider) {
        if (cur_h >= 7) {
            g_autofree char *prompt =
                g_strdup_printf("Delete provider '%s'?", u->pending_delete_provider);
            label(c, x + 3, y + 2, body, REMOVED, true, prompt);
            label(c, x + 3, y + 3, body, TEXT, false, "Its saved URL and API key will be removed.");
            const char *del_lbl = " Delete (Y) ";
            int dw = (int)strlen(del_lbl);
            bool dhov = hovered(u, x + 3, y + 5, dw);
            rect(c, x + 3, y + 5, dw, 1, dhov ? ACCENT : REMOVED);
            add_hit(u, x + 3, y + 5, dw, HIT_DELETE_CONFIRM, 0, NULL, false, true);
            label(c, x + 3, y + 5, dw, INK, true, del_lbl);
            const char *can_lbl = " Cancel (Esc) ";
            int cw = (int)strlen(can_lbl);
            int cx = x + 3 + dw + 2;
            bool chov = hovered(u, cx, y + 5, cw);
            rect(c, cx, y + 5, cw, 1, chov ? BORDER : RAISED);
            add_hit(u, cx, y + 5, cw, HIT_MODAL_CLOSE, 0, NULL, false, true);
            label(c, cx, y + 5, cw, TEXT, false, can_lbl);
        }
        hint = "Y or click Delete   Esc cancel";
    } else if (u->pending_delete) {
        if (cur_h >= 7) {
            g_autofree char *prompt = g_strdup_printf("Delete session #%03d?", u->pending_delete);
            label(c, x + 3, y + 2, body, REMOVED, true, prompt);
            label(c, x + 3, y + 3, body, TEXT, false, "Its saved turns will be erased.");
            const char *del_lbl = " Delete (Y) ";
            int dw = (int)strlen(del_lbl);
            bool dhov = hovered(u, x + 3, y + 5, dw);
            rect(c, x + 3, y + 5, dw, 1, dhov ? ACCENT : REMOVED);
            add_hit(u, x + 3, y + 5, dw, HIT_DELETE_CONFIRM, 0, NULL, false, true);
            label(c, x + 3, y + 5, dw, INK, true, del_lbl);
            const char *can_lbl = " Cancel (Esc) ";
            int cw = (int)strlen(can_lbl);
            int cx = x + 3 + dw + 2;
            bool chov = hovered(u, cx, y + 5, cw);
            rect(c, cx, y + 5, cw, 1, chov ? BORDER : RAISED);
            add_hit(u, cx, y + 5, cw, HIT_MODAL_CLOSE, 0, NULL, false, true);
            label(c, cx, y + 5, cw, TEXT, false, can_lbl);
        }
        hint = "Y or click Delete   Esc cancel";
    } else if (u->page == PROVIDERS) {
        int np = u->config->providers ? (int)u->config->providers->len : 0;
        int total_rows = np + 1;
        ProviderConfig *act = config_active_provider(u->config);
        int extra_h = (content_bottom - (y + 2) >= 7) ? 5 : 0;
        int list_h = MAX(1, content_bottom - (y + 2) - extra_h);
        int first = MAX(0, u->picked - MAX(1, list_h) + 1);
        for (int i = first; i < MIN(total_rows, first + list_h); i++) {
            int line = y + 2 + i - first;
            bool selected = i == u->picked;
            if (selected) {
                rect(c, x + 1, line, w - 2, 1, RAISED);
            }
            if (i < np) {
                ProviderConfig *p = u->config->providers->pdata[i];
                bool is_act = (p == act);
                int btn_zone = w >= 62 ? 22 : 0;
                bool rhov = hovered(u, x + 1, line, w - 2 - btn_zone);
                add_hit(u, x + 1, line, w - 2 - btn_zone, HIT_MODAL_PICK, i, NULL, !selected, true);
                label(c, x + 2, line, 1, ACCENT, true, selected ? "›" : (is_act ? "★" : " "));
                int name_w = MIN(15, MAX(8, body / 4));
                label_marquee(u, x + 4, line, name_w, is_act ? ACCENT : TEXT, selected || is_act,
                              p->name, rhov, now);
                int url_w = MAX(0, body - name_w - btn_zone - 2);
                if (url_w > 4) {
                    const char *sub_txt =
                        (p->kind && g_ascii_strcasecmp(p->kind, "gladius") == 0 &&
                         (!p->base_url || !*p->base_url))
                            ? "managed local gladius serve"
                            : p->base_url;
                    label_marquee(u, x + 5 + name_w, line, url_w, MUTED, false, sub_txt,
                                  rhov || selected, now);
                }
                if (btn_zone) {
                    int bx = x + w - 2 - btn_zone;
                    add_hit(u, bx, line, 8, HIT_PROVIDER_MODELS, i, NULL, true, true);
                    label(c, bx, line, 8, ACCENT, false, "[Models]");
                    add_hit(u, bx + 9, line, 6, HIT_PROVIDER_EDIT, i, NULL, true, true);
                    label(c, bx + 9, line, 6, TEXT, false, "[Edit]");
                    add_hit(u, bx + 16, line, 5, HIT_PROVIDER_DEL, i, NULL, true, true);
                    label(c, bx + 16, line, 5, REMOVED, false, "[Del]");
                }
            } else {
                add_hit(u, x + 1, line, w - 2, HIT_PROVIDER_ADD, 0, NULL, !selected, true);
                label(c, x + 2, line, 1, ADDED, true, "+");
                label(c, x + 4, line, body - 2, ADDED, selected, "Add new provider");
            }
        }
        if (extra_h) {
            int ry = content_bottom - extra_h;
            // Separator
            g_autoptr(GString) sep = g_string_sized_new(3 * (size_t)body);
            for (int si = 0; si < body; si++) g_string_append(sep, "─");
            label(c, x + 3, ry, body, BORDER, false, sep->str);

            // Per-task model routing strip
            static const char *const slot_lbls[MODEL_SLOT_COUNT] = {
                "1:Main", "2:Explore", "3:Work", "4:Review", "5:Title"};
            label(c, x + 3, ry + 1, body, MUTED, true, "Per-task models (click or press 1..5):");
            int rx = x + 3;
            for (int sl = 0; sl < MODEL_SLOT_COUNT; sl++) {
                const char *sval = config_get_slot_model(u->config, (ModelSlot)sl);
                g_autofree char *short_v = NULL;
                if (sval && *sval) {
                    size_t slen = strlen(sval);
                    if (slen > 12) {
                        slen = 12;
                        while (slen > 0 && ((unsigned char)sval[slen] & 0xc0) == 0x80) {
                            slen--;
                        }
                    }
                    short_v = g_strndup(sval, slen);
                } else {
                    short_v = g_strdup("inherit");
                }
                g_autofree char *chip =
                    (sl == MODEL_SLOT_MAIN && (!sval || !*sval))
                        ? g_strdup_printf(" %s:none ", slot_lbls[sl])
                        : g_strdup_printf(" %s:%s ", slot_lbls[sl], short_v);
                int cw = (int)strlen(chip);
                if (rx + cw >= x + w - 2) break;
                bool hov = hovered(u, rx, ry + 2, cw);
                rect(c, rx, ry + 2, cw, 1, hov ? BORDER : RAISED);
                add_hit(u, rx, ry + 2, cw, HIT_PROV_ROLE, sl, NULL, false, true);
                label(c, rx, ry + 2, cw,
                      (sval && *sval) ? ACCENT : (hov ? ACCENT : TEXT), hov, chip);
                rx += cw + 1;
            }

            // Global settings strip / inline editor
            int sy = ry + 3;
            if (u->prov_inline_edit) {
                const char *lbl = u->prov_inline_edit == 1
                                      ? "Global User-Agent (blank = default):"
                                      : "Context Window (auto or 4096..20000000):";
                label(c, x + 3, sy, body, ACCENT, true, lbl);
                rect(c, x + 3, sy + 1, body, 1, RAISED);
                label(c, x + 3, sy + 1, 2, ACCENT, true, "›");
                editor_line(u, x + 5, sy + 1, body - 3, u->prov_edit_buf->str, u->prov_edit_cursor);
            } else {
                label(c, x + 3, sy, body, MUTED, true, "Global settings:");
                int sx = x + 3;
                const char *eff = (u->config->effort && *u->config->effort) ? u->config->effort : "medium";
                const char *gua = (u->config->user_agent && *u->config->user_agent) ? u->config->user_agent : "default";
                size_t ualen = strlen(gua);
                if (ualen > 14) {
                    ualen = 14;
                    while (ualen > 0 && ((unsigned char)gua[ualen] & 0xc0) == 0x80) {
                        ualen--;
                    }
                }
                g_autofree char *ua_short = g_strndup(gua, ualen);
                bool cw_auto = !u->config->context_window_manual || u->config->context_window <= 0;
                g_autofree char *cw_txt = cw_auto ? g_strdup("auto")
                                                  : compact_token_count(u->config->context_window);
                g_autofree char *b_eff = g_strdup_printf(" Effort:%s [F] ", eff);
                g_autofree char *b_ua = g_strdup_printf(" UA:%s [U] ", ua_short);
                g_autofree char *b_ctx = g_strdup_printf(" Ctx:%s [X] ", cw_txt);
                g_autofree char *b_th = g_strdup_printf(" Thoughts:%s [T] ", u->config->show_thoughts ? "on" : "off");
                g_autofree char *b_at = g_strdup_printf(" Title:%s ", u->config->auto_title ? "on" : "off");
                struct {
                    const char *t;
                    HitAction a;
                    int fg;
                } pills[] = {
                    {b_eff, HIT_PROV_EFFORT, ACCENT},
                    {b_ua, HIT_PROV_UA, TEXT},
                    {b_ctx, HIT_PROV_CTX, TEXT},
                    {b_th, HIT_PROV_THOUGHTS, u->config->show_thoughts ? ADDED : MUTED},
                    {b_at, HIT_PROV_AUTOTITLE, u->config->auto_title ? ADDED : MUTED},
                };
                for (size_t pi = 0; pi < G_N_ELEMENTS(pills); pi++) {
                    int pw = (int)strlen(pills[pi].t);
                    if (sx + pw >= x + w - 2) break;
                    bool hov = hovered(u, sx, sy + 1, pw);
                    rect(c, sx, sy + 1, pw, 1, hov ? BORDER : RAISED);
                    add_hit(u, sx, sy + 1, pw, pills[pi].a, 0, NULL, false, true);
                    label(c, sx, sy + 1, pw, hov ? ACCENT : pills[pi].fg, hov, pills[pi].t);
                    sx += pw + 1;
                }
            }
        }
    } else if (u->page == PACKS) {
        ProtocolProfile *prof = u->agent ? u->agent->profile : NULL;
        if (!prof) {
            label(c, x + 4, y + 2, body - 2, MUTED, false, "No active profile.");
        } else if (u->pack_detail_name) {
            // Command drill-down for a single pack
            int bar_y = y + 2;
            if (bar_y < content_bottom) {
                const char *back_lbl = "[← Packs]";
                int bw = (int)g_utf8_strlen(back_lbl, -1);
                bool bhov = hovered(u, x + 3, bar_y, bw);
                rect(c, x + 3, bar_y, bw, 1, bhov ? BORDER : RAISED);
                add_hit(u, x + 3, bar_y, bw, HIT_PACK_BACK, 0, NULL, false, true);
                label(c, x + 3, bar_y, bw, bhov ? ACCENT : TEXT, bhov, back_lbl);
                PackInfo *pk = profile_find_pack(prof, u->pack_detail_name);
                if (pk && pk->description && *pk->description) {
                    label(c, x + 5 + bw, bar_y, MAX(0, body - bw - 3), MUTED, false,
                          pk->description);
                }
            }
            g_autoptr(GPtrArray) cmds = g_ptr_array_new();
            for (guint i = 0; prof->commands && i < prof->commands->len; i++) {
                CommandSpec *cs = prof->commands->pdata[i];
                if (cs->pack_name && g_ascii_strcasecmp(cs->pack_name, u->pack_detail_name) == 0 &&
                    !g_str_equal(cs->name, "report")) {
                    g_ptr_array_add(cmds, cs);
                }
            }
            int total = (int)cmds->len;
            int list_y = y + 4;
            int list_h = MAX(0, content_bottom - list_y);
            int first = MAX(0, u->picked - MAX(1, list_h) + 1);
            for (int i = first; i < MIN(total, first + list_h); i++) {
                int line = list_y + i - first;
                const CommandSpec *cs = cmds->pdata[i];
                bool selected = i == u->picked;
                if (selected) {
                    rect(c, x + 1, line, w - 2, 1, RAISED);
                }
                bool rhov = hovered(u, x + 1, line, w - 2);
                add_hit(u, x + 1, line, w - 2, HIT_MODAL_PICK, i, NULL, !selected, true);
                label(c, x + 2, line, 1, ACCENT, true, selected ? "›" : " ");
                label(c, x + 4, line, 3, cs->enabled ? ADDED : MUTED, cs->enabled,
                      cs->enabled ? "[✓]" : "[ ]");
                g_autofree char *cname = g_strdup_printf("&%s", cs->name);
                int nw = MIN(16, MAX(10, body / 4));
                label(c, x + 8, line, nw, cs->enabled ? ACCENT : MUTED, selected || cs->enabled,
                      cname);
                int dw = MAX(0, body - nw - 6);
                if (dw > 4) {
                    label_marquee(u, x + 9 + nw, line, dw, cs->enabled ? TEXT : MUTED, false,
                                  cs->description && *cs->description ? cs->description
                                                                      : cs->signature,
                                  rhov || selected, now);
                }
            }
        } else {
            // Packs list view
            int np = prof->packs ? (int)prof->packs->len : 0;
            int detail_h = (content_bottom - (y + 2) >= 4) ? 2 : 0;
            int list_h = MAX(0, content_bottom - (y + 2) - detail_h);
            int first = MAX(0, u->picked - MAX(1, list_h) + 1);
            for (int i = first; i < MIN(np, first + list_h); i++) {
                int line = y + 2 + i - first;
                const PackInfo *pk = prof->packs->pdata[i];
                bool selected = i == u->picked;
                if (selected) {
                    rect(c, x + 1, line, w - 2, 1, RAISED);
                }
                int ncmd = 0, en_cmd = 0;
                for (guint ci = 0; prof->commands && ci < prof->commands->len; ci++) {
                    const CommandSpec *cs = prof->commands->pdata[ci];
                    if (cs->pack_name && g_ascii_strcasecmp(cs->pack_name, pk->name) == 0 &&
                        !g_str_equal(cs->name, "report")) {
                        ncmd++;
                        if (cs->enabled) {
                            en_cmd++;
                        }
                    }
                }
                int btn_w = (w >= 58 && ncmd > 0) ? 7 : 0;
                bool rhov = hovered(u, x + 1, line, w - 2 - btn_w);
                add_hit(u, x + 1, line, w - 2 - btn_w, HIT_MODAL_PICK, i, NULL, !selected, true);
                label(c, x + 2, line, 1, ACCENT, true, selected ? "›" : " ");
                label(c, x + 4, line, 3, pk->enabled ? ADDED : MUTED, pk->enabled,
                      pk->enabled ? "[✓]" : "[ ]");
                int nw = MIN(13, MAX(9, body / 5));
                label(c, x + 8, line, nw, pk->enabled ? ACCENT : MUTED, selected || pk->enabled,
                      pk->name);
                int cx = x + 9 + nw;
                if (!pk->builtin && w >= 64) {
                    label(c, cx, line, 8, EMPHASIS, false, "[custom]");
                    cx += 9;
                }
                g_autofree char *cnt = g_strdup_printf("%d/%d", en_cmd, ncmd);
                int cw = 5;
                if (cx + cw < x + w - 2 - btn_w) {
                    label(c, cx, line, cw, MUTED, false, cnt);
                    cx += cw + 1;
                }
                int dw = MAX(0, (x + w - 2 - btn_w) - cx - 1);
                if (dw > 4 && pk->description) {
                    label_marquee(u, cx, line, dw, pk->enabled ? TEXT : MUTED, false,
                                  pk->description, rhov || selected, now);
                }
                if (btn_w) {
                    int bx = x + w - 2 - btn_w;
                    add_hit(u, bx, line, btn_w, HIT_PACK_EXPAND, i, NULL, true, true);
                    label(c, bx, line, btn_w, MUTED, false, "[Cmds]");
                }
            }
            // Bottom selected pack command preview + Reload button
            if (detail_h && np > 0 && u->picked >= 0 && u->picked < np) {
                int dy = content_bottom - 1;
                rect(c, x + 1, dy, w - 2, 1, INK);
                const PackInfo *sel_pk = prof->packs->pdata[u->picked];
                g_autoptr(GString) clist = g_string_new("Cmds: ");
                int shown_c = 0;
                for (guint ci = 0; prof->commands && ci < prof->commands->len; ci++) {
                    const CommandSpec *cs = prof->commands->pdata[ci];
                    if (cs->pack_name && g_ascii_strcasecmp(cs->pack_name, sel_pk->name) == 0 &&
                        !g_str_equal(cs->name, "report")) {
                        g_string_append_printf(clist, "%s&%s%s", shown_c ? ", " : "", cs->name,
                                               cs->enabled ? "" : "(off)");
                        shown_c++;
                    }
                }
                if (!shown_c) {
                    g_string_append(clist, "(instructions / core flags only)");
                }
                const char *rl_lbl = "[Reload R]";
                int rw = (int)strlen(rl_lbl);
                int rx = x + w - 2 - rw;
                bool rhov = hovered(u, rx, dy, rw);
                add_hit(u, rx, dy, rw, HIT_PACK_RELOAD, 0, NULL, false, true);
                label(c, rx, dy, rw, rhov ? ACCENT : MUTED, rhov, rl_lbl);
                label(c, x + 3, dy, MAX(0, rx - x - 4), MUTED, false, clist->str);
            }
        }
    } else if (picker) {
        if (u->page == SUBAGENTS && count == 0 && vis_shown > 0) {
            label(c, x + 4, y + 2, body - 2, MUTED, false, "No subagents in this session yet.");
        } else if (vis_shown > 0) {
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
                int del_w = (u->page == SESSIONS && w >= 48) ? 6
                            : (u->page == SUBAGENTS && w >= 60)
                                ? 18
                                : 0;
                bool rhov = hovered(u, x + 1, line, w - 2 - del_w);
                add_hit(u, x + 1, line, w - 2 - del_w, HIT_MODAL_PICK, i, NULL, !selected, true);
                label(c, x + 2, line, 1, ACCENT, true, selected ? "›" : " ");
                if (u->page == THEMES) {
                    const Theme *th = theme_get(i);
                    g_autofree char *tlabel = theme_is_custom(i)
                                                  ? g_strdup_printf("%s [custom]", th->name)
                                                  : g_strdup(th->name);
                    label_marquee(u, x + 4, line, bg_x - x - 5, TEXT, selected, tlabel, rhov, now);
                    swatch(c, bg_x, line, th->rgb[INK], hex);
                    swatch(c, accent_x, line, th->rgb[ACCENT], hex);
                } else if (u->page == EFFORT) {
                    const char *eid = (effort_levels && i < (int)effort_levels->len)
                                          ? effort_levels->pdata[i]
                                          : "";
                    bool active = u->config && u->config->effort &&
                                  g_str_equal(u->config->effort, eid);
                    label(c, x + 4, line, 9, active ? ACCENT : TEXT, selected || active, eid);
                    label_marquee(u, x + 14, line, MAX(0, body - 11), MUTED, false,
                                  llm_effort_description(eid), rhov || selected, now);
                } else if (u->page == DIFF) {
                    const DiffFileInfo *df =
                        u->diff_files && i < (int)u->diff_files->len ? u->diff_files->pdata[i]
                                                                    : NULL;
                    if (df) {
                        g_autofree char *plus = g_strdup_printf("+%d", df->added);
                        g_autofree char *minus = g_strdup_printf("-%d", df->removed);
                        int pw = (int)strlen(plus);
                        int mw = (int)strlen(minus);
                        int stats_w = pw + 1 + mw + 2;
                        label_marquee(u, x + 4, line, MAX(8, body - stats_w - 3), TEXT,
                                      selected, df->path, rhov || selected, now);
                        int sx = x + w - 3 - stats_w;
                        label(c, sx, line, pw, ADDED, false, plus);
                        label(c, sx + pw + 1, line, mw, REMOVED, false, minus);
                    }
                } else if (u->page == SUBAGENTS) {
                    const SubAgentSnapshot *sub = u->subagents->pdata[i];
                    const char *icon = "·", *st_lbl = "idle";
                    int ink = MUTED;
                    subagent_state_visual(u, sub, now, &icon, &ink, &st_lbl);
                    label(c, x + 4, line, 2, ink, true, icon);
                    gint64 end_us = sub->finished_us ? sub->finished_us : now;
                    gint64 el_us = sub->started_us ? MAX(0, end_us - sub->started_us) : 0;
                    g_autofree char *dt = sub->started_us ? duration(el_us) : g_strdup("");
                    g_autofree char *rtag =
                        sub->review_round > 0 ? g_strdup_printf("#%d", sub->review_round)
                                              : g_strdup("");
                    g_autofree char *main_txt = g_strdup_printf(
                        "%s [%s%s] · %s · %dt %.1fk%s%s%s%s", sub->name,
                        sub->role ? sub->role : "work", rtag,
                        st_lbl, sub->turns, sub->total_tokens / 1000.0, *dt ? " · " : "", dt,
                        (sub->live_status && *sub->live_status) ? " — " : "",
                        (sub->live_status && *sub->live_status) ? sub->live_status : "");
                    label_marquee(u, x + 6, line, MAX(8, w - 9 - del_w), TEXT, selected, main_txt,
                                  rhov || selected, now);
                    if (del_w) {
                        int bx = x + w - 2 - del_w;
                        add_hit(u, bx, line, 9, HIT_SUBAGENT_INSPECT, i, NULL, true, true);
                        label(c, bx, line, 9, ACCENT, false, "[Inspect]");
                        if (sub->state == SUB_STATE_WORKING) {
                            add_hit(u, bx + 10, line, 6, HIT_SUBAGENT_STOP, i, NULL, true, true);
                            label(c, bx + 10, line, 6, REMOVED, false, "[Stop]");
                        }
                    }
                } else {
                    SessionInfo *s = u->sessions->pdata[i];
                    g_autofree char *text = g_strdup_printf(
                        "#%03d %s %s", s->id, s->id == u->session->id ? "◆" : "·",
                        s->title ? s->title : (s->turns ? "Recorded session" : "Empty session"));
                    label_marquee(u, x + 4, line, body - 1 - del_w, TEXT, selected, text,
                                  rhov || selected, now);
                    if (del_w) {
                        int dx = x + w - 2 - del_w;
                        add_hit(u, dx, line, 5, HIT_SESSION_DEL, i, NULL, true, true);
                        label(c, dx, line, 5, REMOVED, false, "[Del]");
                    }
                }
            }
        }
    } else if (u->page == UPDATE && u->rows && vis_shown > 0) {
        int ay = y + 2;
        if (ay < content_bottom) {
            int bx = x + 3;
            UpdateState ust = u->update_status.state;
            if (ust == UPDATE_AVAILABLE && u->update_status.asset_url &&
                *u->update_status.asset_url) {
                const char *upd_lbl = " Update & Restart ";
                int uw = (int)strlen(upd_lbl);
                bool uhov = hovered(u, bx, ay, uw);
                rect(c, bx, ay, uw, 1, uhov ? TEXT : ACCENT);
                add_hit(u, bx, ay, uw, HIT_UPDATE_APPLY, 0, NULL, false, true);
                label(c, bx, ay, uw, INK, true, upd_lbl);
                bx += uw + 2;
                const char *lat_lbl = " Not now ";
                int lw = (int)strlen(lat_lbl);
                bool lhov = hovered(u, bx, ay, lw);
                rect(c, bx, ay, lw, 1, lhov ? BORDER : RAISED);
                add_hit(u, bx, ay, lw, HIT_UPDATE_DISMISS, 0, NULL, false, true);
                label(c, bx, ay, lw, lhov ? ACCENT : TEXT, lhov, lat_lbl);
            } else if (ust != UPDATE_CHECKING && ust != UPDATE_DOWNLOADING &&
                       ust != UPDATE_VERIFYING && ust != UPDATE_INSTALLING &&
                       ust != UPDATE_RESTARTING) {
                const char *chk_lbl = " Check for updates ";
                int cw = (int)strlen(chk_lbl);
                bool chov = hovered(u, bx, ay, cw);
                rect(c, bx, ay, cw, 1, chov ? BORDER : RAISED);
                add_hit(u, bx, ay, cw, HIT_UPDATE_CHECK, 0, NULL, false, true);
                label(c, bx, ay, cw, chov ? ACCENT : TEXT, chov, chk_lbl);
                bx += cw + 2;
                const char *cl_lbl = " Close ";
                int kw = (int)strlen(cl_lbl);
                bool khov = hovered(u, bx, ay, kw);
                rect(c, bx, ay, kw, 1, khov ? BORDER : RAISED);
                add_hit(u, bx, ay, kw, HIT_MODAL_CLOSE, 0, NULL, false, true);
                label(c, bx, ay, kw, khov ? ACCENT : TEXT, khov, cl_lbl);
            }
        }
        int body_h = MAX(0, vis_shown - 2);
        if (body_h > 0) {
            timeline(u, u->rows, x + 3, y + 4, body, body_h, false);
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
    int length = (int)MIN(g_utf8_strlen(p, -1), width);
    int tick = (int)MAX(0, (now - u->title_start) / 30000);
    int settled = u->motion ? MIN(length, tick) : length;
    if (settled == length) {
        label_marquee(u, x, y, width, TEXT, true, p, hovered(u, x, y, width), now);
        return;
    }
    const char *end = g_utf8_offset_to_pointer(p, settled);
    g_autofree char *prefix = g_strndup(p, (size_t)(end - p));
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
    int heading = title_y + (compact ? 1 : 4);
    if (!compact && u->agent && u->agent->stats.total_prompt_tokens > 0) {
        const AgentStats *st = &u->agent->stats;
        int pct = (int)((st->total_cached_tokens * 100) / MAX(1, st->total_prompt_tokens));
        int eff_cw = u->config ? llm_effective_context_window(u->config, NULL) : 0;
        int ctx_pct = (eff_cw > 0 && st->last_prompt_tokens > 0)
                          ? (int)MIN(100, ((gint64)st->last_prompt_tokens * 100) / eff_cw)
                          : 0;
        g_autofree char *meta =
            st->epoch > 1
                ? g_strdup_printf("Epoch %d · %.1fk tok · ctx %d%% · %d%% cache", st->epoch,
                                  st->last_prompt_tokens / 1000.0, ctx_pct, pct)
                : g_strdup_printf("%.1fk tok · ctx %d%% · %d%% cache",
                                  st->last_prompt_tokens / 1000.0, ctx_pct, pct);
        add_hit(u, x + inset, title_y + 2, inner, HIT_SHOW_STATUS, 0, NULL, true, false);
        label_marquee(u, x + inset, title_y + 2, inner, MUTED, false, meta,
                      hovered(u, x + inset, title_y + 2, inner), now);
    }
    g_autofree char *progress = g_strdup_printf("Todo  %d/%d", u->done_count, u->todo_count);
    bool show_plan_btn = !compact && u->plan && *u->plan && inner >= 20;
    int plan_btn_w = show_plan_btn ? 6 : 0;
    add_hit(u, x, heading, compact ? 14 : w - (show_plan_btn ? plan_btn_w + inset : 0),
            HIT_OPEN_PAGE, TODO, NULL, true, false);
    label(c, x + inset, heading, inner - plan_btn_w, ACCENT, true, progress);
    if (show_plan_btn) {
        int px = x + inset + inner - plan_btn_w;
        bool phov = hovered(u, px, heading, plan_btn_w);
        add_hit(u, px, heading, plan_btn_w, HIT_OPEN_PAGE, PLAN, NULL, true, false);
        label(c, px, heading, plan_btn_w, phov ? ACCENT : MUTED, phov, "[Plan]");
    }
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
        todo_rows(u, u->sidebar_rows, item_w, false);
        u->active_task = 0;
        for (guint i = 0; i < u->sidebar_rows->len; i++) {
            Row *r = u->sidebar_rows->pdata[i];
            if (r->style.mark && r->style.ink == ACCENT) {
                guint end_i = i;
                while (end_i + 1 < u->sidebar_rows->len) {
                    Row *nr = u->sidebar_rows->pdata[end_i + 1];
                    if (nr->style.mark) {
                        break;
                    }
                    end_i++;
                }
                u->active_task = (int)end_i;
                break;
            }
        }
    }
    int sub_reserve = 0;
    int live_idx[32];
    int live_count = 0;
    if (!compact && u->subagents && h >= 14) {
        for (guint si = 0; si < u->subagents->len && live_count < 32; si++) {
            const SubAgentSnapshot *s = u->subagents->pdata[si];
            if (s->state == SUB_STATE_WORKING || s->state == SUB_STATE_IDLE) {
                live_idx[live_count++] = (int)si;
            }
        }
    }
    if (live_count > 0) {
        sub_reserve = CLAMP(live_count * 2 + 2, 4, MAX(4, h / 3));
    }
    int available = MAX(0, y + h - first_y - sub_reserve);
    int max_start = MAX(0, (int)u->sidebar_rows->len - available);
    int start = CLAMP(u->active_task - available + 1, 0, max_start);
    for (int i = 0; i < available && start + i < (int)u->sidebar_rows->len; i++) {
        add_hit(u, item_x, first_y + i, item_w, HIT_OPEN_PAGE, TODO, NULL, true, false);
        paint_row(u, u->sidebar_rows->pdata[start + i], item_x, first_y + i, item_w, false);
    }
    if (sub_reserve > 0) {
        int sy = y + h - sub_reserve;
        int working_n = 0;
        for (int li = 0; li < live_count; li++) {
            const SubAgentSnapshot *s = u->subagents->pdata[live_idx[li]];
            if (s->state == SUB_STATE_WORKING) {
                working_n++;
            }
        }
        g_autofree char *shdr =
            working_n > 0 ? g_strdup_printf("Subagents  %d active", working_n)
                          : g_strdup_printf("Subagents  %d", live_count);
        add_hit(u, x, sy, w, HIT_OPEN_PAGE, SUBAGENTS, NULL, true, false);
        label(c, x + inset, sy, inner, ACCENT, true, shdr);
        int cy = sy + 1;
        for (int li = 0; li < live_count && cy < y + h; li++) {
            int sidx = live_idx[li];
            const SubAgentSnapshot *sub = u->subagents->pdata[sidx];
            const char *icon = "·", *st_lbl = "idle";
            int ink = MUTED;
            subagent_state_visual(u, sub, now, &icon, &ink, &st_lbl);
            int remaining = live_count - 1 - li;
            bool two_lines = (cy + 1 + remaining < y + h) &&
                             (sub->live_status && *sub->live_status);
            add_hit(u, x, cy, w, HIT_SUBAGENT_INSPECT, sidx, NULL, true, false);
            label(c, x + inset, cy, 2, ink, true, icon);
            g_autofree char *row1 = g_strdup_printf(
                "%s [%s] · %s", sub->name, sub->role ? sub->role : "work", st_lbl);
            label(c, x + inset + 2, cy, MAX(1, inner - 2), TEXT,
                  sub->state == SUB_STATE_WORKING, row1);
            cy++;
            if (two_lines) {
                add_hit(u, x, cy, w, HIT_SUBAGENT_INSPECT, sidx, NULL, true, false);
                label(c, x + inset + 2, cy, MAX(1, inner - 2), MUTED, false, sub->live_status);
                cy++;
            }
        }
    }
}
void view(UI *u, gint64 now) {
    Canvas *c = &u->canvas;
    int w = c->w, h = c->h;
    u->art_moving = false;
    u->sidebar_moving = false;
    u->marquee_active = false;
    if (u->animating) {
        g_clear_pointer(&u->chat_rows, g_ptr_array_unref);
    }
    u->animating = false;
    u->track = (Area){0};
    u->ask_area = (Area){0};
    u->modal_box = (Area){0};
    u->command_items = (Area){0};
    g_array_set_size(u->hits, 0);
    g_array_set_size(u->select_lines, 0);
    g_array_set_size(u->visible_images, 0);
    rect(c, 0, 0, w, h, INK);
    if (w < 28 || h < 12) {
        u->chat_area = u->side_area = u->modal_area = (Area){0};
        label(c, 0, 0, w, ACCENT, true, "Colosseum needs 28×12 cells");
        return;
    }
    int dx = 1, width = w - 2 * dx;
    label(c, dx, 0, 13, TEXT, true, "◒  Colosseum");
    g_autofree char *ver_lbl = g_strdup_printf("v%s", COLOSSEUM_VERSION);
    int ver_w = (int)strlen(ver_lbl);
    int ver_x = dx + 13;
    bool show_ver = width >= 44;
    if (show_ver) {
        // Display-only: the header row is also used for text selection, and a clickable
        // cell here would hijack drags/clicks. /update and the ↑vX badge open updates.
        label(c, ver_x, 0, ver_w, MUTED, false, ver_lbl);
    }
    int brand_end = show_ver ? ver_x + ver_w : dx + 13;

    // Clickable header pills: [Provider/Model]  [effort]  [#002 / Epoch N · #002]
    ProviderConfig *prov = config_active_provider(u->config);
    int ep = u->agent ? u->agent->stats.epoch : 1;
    g_autofree char *sess_lbl =
        ep > 1 ? g_strdup_printf("Epoch %d · #%03d", ep, u->session->id)
               : g_strdup_printf("#%03d", u->session->id);
    g_autofree char *eff_lbl = g_strdup_printf("effort:%s", u->config->effort);
    g_autofree char *mod_lbl = NULL;
    if (config_is_gladius(u->config)) {
        g_autofree char *short_m =
            (!u->work && u->agent && u->agent->gladius_session_id &&
             u->agent->gladius_model_label && *u->agent->gladius_model_label)
                ? g_strdup(u->agent->gladius_model_label)
                : short_gladius_model(u->config->model);
        if (!u->work && u->agent && u->agent->gladius_zebench_score >= 0.0) {
            mod_lbl = g_strdup_printf("%s/%s (ZB %.1f)", prov ? prov->name : "Gladius", short_m,
                                      u->agent->gladius_zebench_score);
        } else {
            mod_lbl = g_strdup_printf("%s/%s", prov ? prov->name : "Gladius", short_m);
        }
    } else if (config_is_connected(u->config)) {
        mod_lbl = g_strdup_printf("%s/%s", prov ? prov->name : "", u->config->model);
    } else {
        mod_lbl = g_strdup("Not connected");
    }
    int right_x = dx + width;
    if (width >= 60 && u->update_status.state == UPDATE_AVAILABLE &&
        u->update_status.latest_version && *u->update_status.latest_version) {
        g_autofree char *up_lbl = g_strdup_printf("↑v%s", u->update_status.latest_version);
        int uw = (int)g_utf8_strlen(up_lbl, -1);
        right_x -= uw;
        add_hit(u, right_x, 0, uw, HIT_OPEN_PAGE, UPDATE, NULL, true, false);
        label(c, right_x, 0, uw, ADDED, true, up_lbl);
        right_x -= 2;
    }
    if (width >= 68) {
        int sw = (int)g_utf8_strlen(sess_lbl, -1);
        right_x -= sw;
        add_hit(u, right_x, 0, sw, HIT_OPEN_PAGE, SESSIONS, NULL, true, false);
        label(c, right_x, 0, sw, MUTED, false, sess_lbl);
        right_x -= 2;
    }
    if (width >= 86) {
        const char *th_lbl = u->config->show_thoughts ? "thoughts:on" : "thoughts:hidden";
        int tw = (int)strlen(th_lbl);
        right_x -= tw;
        add_hit(u, right_x, 0, tw, HIT_TOGGLE_THOUGHTS, 0, NULL, true, false);
        label(c, right_x, 0, tw, u->config->show_thoughts ? ACCENT : MUTED, false, th_lbl);
        right_x -= 2;
    }
    if (width >= 108 && u->agent && u->agent->profile && u->agent->profile->packs) {
        guint total_p = u->agent->profile->packs->len, en_p = 0;
        for (guint pi = 0; pi < total_p; pi++) {
            const PackInfo *pk = u->agent->profile->packs->pdata[pi];
            if (pk->enabled) {
                en_p++;
            }
        }
        g_autofree char *pk_lbl = g_strdup_printf("packs:%u/%u", en_p, total_p);
        int pw = (int)strlen(pk_lbl);
        right_x -= pw;
        add_hit(u, right_x, 0, pw, HIT_OPEN_PAGE, STUDIO, NULL, true, false);
        label(c, right_x, 0, pw, en_p < total_p ? ACCENT : MUTED, false, pk_lbl);
        right_x -= 2;
    }
    if (width >= 98 && u->subagents && u->subagents->len > 0) {
        guint wk = 0, live_n = 0;
        for (guint si = 0; si < u->subagents->len; si++) {
            const SubAgentSnapshot *sub = u->subagents->pdata[si];
            if (sub->state == SUB_STATE_WORKING) {
                wk++;
                live_n++;
            } else if (sub->state == SUB_STATE_IDLE) {
                live_n++;
            }
        }
        if (live_n > 0) {
            g_autofree char *ag_lbl =
                wk > 0 ? g_strdup_printf("agents:%u●", wk)
                       : g_strdup_printf("agents:%u", live_n);
            int aw = (int)g_utf8_strlen(ag_lbl, -1);
            right_x -= aw;
            add_hit(u, right_x, 0, aw, HIT_OPEN_PAGE, SUBAGENTS, NULL, true, false);
            label(c, right_x, 0, aw, wk > 0 ? ACCENT : MUTED, wk > 0, ag_lbl);
            right_x -= 2;
        }
    }
    if (width >= 54 && config_is_gladius(u->config)) {
        bool has_gsess = !u->work && u->agent && u->agent->gladius_session_id &&
                         *u->agent->gladius_session_id;
        const char *gl_lbl = has_gsess ? "Gladius●" : "Gladius";
        int gw = (int)g_utf8_strlen(gl_lbl, -1);
        right_x -= gw;
        add_hit(u, right_x, 0, gw, HIT_OPEN_PAGE, GLADIUS, NULL, true, false);
        label(c, right_x, 0, gw, has_gsess ? ADDED : ACCENT, false, gl_lbl);
        right_x -= 2;
    } else if (width >= 54 && config_is_connected(u->config)) {
        int ew = (int)g_utf8_strlen(eff_lbl, -1);
        right_x -= ew;
        add_hit(u, right_x, 0, ew, HIT_OPEN_PAGE, EFFORT, NULL, true, false);
        label(c, right_x, 0, ew, MUTED, false, eff_lbl);
        right_x -= 2;
    }
    int mw = MIN((int)g_utf8_strlen(mod_lbl, -1), MAX(12, width / 2));
    int model_x = right_x - mw;
    add_hit(u, model_x, 0, mw, HIT_OPEN_PAGE, config_is_connected(u->config) ? MODELS : CONNECT,
            NULL, true, false);
    label_marquee(u, model_x, 0, mw, config_is_connected(u->config) ? ACCENT : MUTED, false,
                  mod_lbl, hovered(u, model_x, 0, mw), now);

    if (model_x - brand_end >= 9) {
        int proj_x = brand_end + 2;
        int proj_w = model_x - proj_x - 1;
        label(c, brand_end + 1, 0, 1, BORDER, false, "/");
        label_marquee(u, proj_x, 0, proj_w, MUTED, false, u->project,
                      hovered(u, proj_x, 0, proj_w), now);
    }

    int top = 2;
    bool viewing_sub = (u->viewing_subagent_name != NULL);
    bool empty = !viewing_sub && !u->events->len && !u->todo_count && !u->work;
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
        int side = (int)((compact ? width : CLAMP(width / 3, 25, 34)) * (t * t * (3 - 2 * t)) + .5);
        if (side) {
            sidebar(u, dx + width - side, top, side, compact ? 2 : h - top - 1, compact, now);
        }
        if (compact) {
            top += 3;
        } else {
            width -= side + 2;
        }
    }
    if (viewing_sub) {
        const SubAgentSnapshot *sm = u->subagent_chat ? u->subagent_chat->meta : NULL;
        const char *icon = "·", *st_lbl = "freed";
        int ink = MUTED;
        if (sm) {
            subagent_state_visual(u, sm, now, &icon, &ink, &st_lbl);
        }
        rect(c, dx, top, width, 2, PANEL);
        rect(c, dx, top, 1, 2, ink);
        const char *back_lbl = "[← Back]";
        int bw = (int)g_utf8_strlen(back_lbl, -1);
        bool bhov = hovered(u, dx + 2, top, bw);
        add_hit(u, dx + 2, top, bw, HIT_SUBAGENT_CHAT_CLOSE, 0, NULL, false, false);
        label(c, dx + 2, top, bw, bhov ? ACCENT : TEXT, bhov, back_lbl);
        int hx = dx + 3 + bw;
        int stop_w = (sm && sm->state == SUB_STATE_WORKING) ? 7 : 0;
        if (stop_w) {
            int sx = dx + width - stop_w - 1;
            bool shov = hovered(u, sx, top, stop_w);
            add_hit(u, sx, top, stop_w, HIT_SUBAGENT_STOP, -1, NULL, false, false);
            label(c, sx, top, stop_w, shov ? TEXT : REMOVED, true, "[Stop]");
        }
        g_autofree char *rtag =
            (sm && sm->review_round > 0) ? g_strdup_printf(" R%d", sm->review_round) : g_strdup("");
        g_autofree char *title = g_strdup_printf(
            "%s %s [%s%s] · %s · %dt %.1fk tok  (read-only)", icon, u->viewing_subagent_name,
            sm && sm->role ? sm->role : "work", rtag, st_lbl, sm ? sm->turns : 0,
            sm ? sm->total_tokens / 1000.0 : 0.0);
        label(c, hx, top, MAX(4, dx + width - hx - stop_w - 2), TEXT, true, title);
        g_autofree char *meta_line = g_strdup_printf(
            "model: %s%s%s%s%s", sm && sm->model && *sm->model ? sm->model : "inherited",
            sm && sm->owns_csv && *sm->owns_csv ? " · owns: " : "",
            sm && sm->owns_csv && *sm->owns_csv ? sm->owns_csv : "",
            sm && sm->verdict && *sm->verdict ? " · verdict: " : "",
            sm && sm->verdict && *sm->verdict ? sm->verdict : "");
        label(c, dx + 2, top + 1, MAX(4, width - 3), MUTED, false, meta_line);
        top += 3;
    }
    double anim_dt = u->anim_last ? CLAMP(now - u->anim_last, 0, 50000) / 1000000. : 0.016;
    bool asking =
        !viewing_sub && u->question && u->page == CHAT && !u->work && !u->notice &&
        u->input->str[0] != '/';
    int base = 0;
    if (viewing_sub) {
        const SubAgentSnapshot *sm = u->subagent_chat ? u->subagent_chat->meta : NULL;
        bool is_wk = sm && sm->state == SUB_STATE_WORKING;
        int ro_h = 3;
        base = h - 1 - ro_h;
        u->composer_area = (Area){dx, base, width, ro_h};
        rect(c, dx, base, width, ro_h, PANEL);
        rect(c, dx, base, 1, ro_h, BORDER);
        g_autofree char *ro_title = g_strdup_printf(
            "Read-only view: subagent %s — direct messaging disabled", u->viewing_subagent_name);
        label(c, dx + 2, base + 1, MAX(4, width - 4), TEXT, false, ro_title);
        g_autofree char *ro_hint = g_strdup_printf(
            "Esc / Backspace back to main chat · ↑↓/PgUp/PgDn scroll · Click step to expand%s",
            is_wk ? " · X stop" : "");
        label(c, dx + 2, base + 2, MAX(4, width - 4), MUTED, false, ro_hint);
    } else {
        base = asking ? question_dock(u, dx, top, h - 1, width, now)
                      : composer(u, dx, h - 1, width, CLAMP(h - top - 4, 1, 6), anim_dt);
    }
    // Queued messages banner right above the composer (clickable to edit or clear!)
    guint qlen = viewing_sub ? 0 : agent_queue_len(u->agent);
    if (!asking && qlen > 0 && base - top >= 2) {
        int qy = base - 1;
        base = qy;
        g_autofree char *first_q = agent_queue_peek_grouped(u->agent);
        g_autofree char *flat = g_strdup(first_q ? first_q : "");
        for (char *p = flat; *p; p++) {
            if (*p == '\n' || *p == '\r') {
                *p = ' ';
            }
        }
        rect(c, dx, qy, width, 1, RAISED);
        rect(c, dx, qy, 1, 1, ACCENT);
        const char *clr_lbl = " × edit ";
        int cw = (int)strlen(clr_lbl);
        int cx = dx + width - cw;
        g_autofree char *qmsg = qlen > 1 ? g_strdup_printf("Queued (%u): %s", qlen, flat)
                                         : g_strdup_printf("Queued: %s", flat);
        int msg_w = MAX(8, cx - dx - 3);
        add_hit(u, dx + 2, qy, msg_w, HIT_QUEUE_POP, 0, NULL, true, false);
        label(c, dx + 2, qy, msg_w, ACCENT, false, qmsg);
        if (cx > dx + 10) {
            bool chov = hovered(u, cx, qy, cw);
            rect(c, cx, qy, cw, 1, chov ? BORDER : PANEL);
            add_hit(u, cx, qy, cw, HIT_QUEUE_CLEAR, 0, NULL, false, false);
            label(c, cx, qy, cw, chov ? REMOVED : MUTED, false, clr_lbl);
        }
    }
    u->anim_last = now;
    int available = base - top, chat_width = width - 3;
    u->chat_area = (Area){dx + 1, top, chat_width, available};
    if (!empty) {
        if (!u->chat_rows || u->chat_width != chat_width) {
            int old_len = (u->chat_width == chat_width) ? u->prev_chat_len : 0;
            g_clear_pointer(&u->chat_rows, g_ptr_array_unref);
            u->chat_rows = g_ptr_array_new_with_free_func(g_free);
            g_ptr_array_set_size(u->chat_image_paths, 0);
            u->chat_width = chat_width;
            chat_rows(u, u->chat_rows, chat_width, now);
            int new_len = (int)u->chat_rows->len;
            if (u->chat_scroll > 0 && !u->anchor_turn && !u->anchor_cmd && old_len > 0 &&
                new_len != old_len) {
                u->chat_scroll = MAX(0, u->chat_scroll + (new_len - old_len));
            }
            u->prev_chat_len = new_len;
        }
        timeline(u, u->chat_rows, dx + 1, top, chat_width, available, true);
        int pmatch[48];
        bool popup_up = palette(u, pmatch) > 0 || mention_candidates(u) > 0;
        if (u->page == CHAT && u->chat_scroll > 0 && !asking && !u->notice && !popup_up &&
            available >= 2) {
            const char *btn = u->work ? " ↓ New output " : " ↓ Bottom ";
            int bw = (int)g_utf8_strlen(btn, -1);
            int bx = dx + 1 + MAX(0, chat_width - bw - 1);
            int by = top + available - 1;
            clip_images_above(u, by, bx, bw);
            bool bhov = hovered(u, bx, by, bw);
            rect(c, bx, by, bw, 1, bhov ? ACCENT : RAISED);
            add_hit(u, bx, by, bw, HIT_SCROLL_BOTTOM, 0, NULL, false, false);
            label(c, bx, by, bw, bhov ? INK : ACCENT, true, btn);
        }
    }
    if (u->copied_until > now) {
        label(c, dx + 1, h - 1, width - 2, ACCENT, false, u->copy_message);
    } else if (viewing_sub) {
        label(c, dx + 1, h - 1, width - 2, MUTED, false,
              "Read-only subagent view     Esc/Backspace back     ↑↓/PgUp/PgDn scroll     Ctrl+Q quit");
    } else if (u->work && u->interrupt_until && now < u->interrupt_until) {
        label(c, dx + 1, h - 1, width - 2, REMOVED, true,
              "Press Esc again to stop the current turn");
    } else if (u->work) {
        label(c, dx + 1, h - 1, width - 2, ACCENT, false,
              "Running…     Esc ×2 stop     Click activity to inspect     Ctrl+Q quit");
    } else if (u->prepare_work) {
        static const char *const sp[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
        g_autofree char *pl = g_strdup_printf(
            "%s %s   (/gladius to view · /prepare cancel)",
            sp[u->motion ? (now / 80000) % G_N_ELEMENTS(sp) : 0],
            u->prepare_status ? u->prepare_status : "Preparing frontier battles…");
        label(c, dx + 1, h - 1, width - 2, ACCENT, false, pl);
    } else if (!asking) {
        label(c, dx + 1, h - 1, width - 2, MUTED, false,
              width < 60 ? "/ commands   @ file   Ctrl+V paste"
                         : "/ commands     @ files     Ctrl+V paste     Shift+Enter newline     Ctrl+Q quit");
    }
    if (u->page == STUDIO) {
        studio_render(u, now);
    } else if (u->page == EDITOR) {
        editor_render(u, now);
    } else if (u->page != CHAT) {
        modal(u, now);
    } else {
        overlays(u, dx, asking ? h - 4 : base, width, now);
    }
    selection_paint(u);
}

void ui_add_hit(UI *u, int x, int y, int w, HitAction action, int arg, const char *cmd,
                bool hover_bg, bool modal_hit) {
    add_hit(u, x, y, w, action, arg, cmd, hover_bg, modal_hit);
}

bool ui_hovered(const UI *u, int x, int y, int w) {
    return hovered(u, x, y, w);
}

void ui_label_marquee(UI *u, int x, int y, int w, int color, bool bold, const char *text,
                      bool active, gint64 now) {
    label_marquee(u, x, y, w, color, bold, text, active, now);
}

void ui_editor_line(UI *u, int x, int y, int w, const char *text, size_t cursor) {
    editor_line(u, x, y, w, text, cursor);
}

void exit_frame(UI *u, gint64 now) {
    Canvas *c = &u->canvas;
    double t = CLAMP((now - u->closing) / 460000., 0., 1.), p = MIN(1., t / .66);
    int mid = c->h / 2, cover = (int)ceil(mid * p * p * (3. - 2. * p));
    rect(c, 0, 0, c->w, cover, INK);
    rect(c, 0, c->h - cover, c->w, cover, INK);
    if (p >= 1.) {
        rect(c, 0, 0, c->w, c->h, INK);
    }
    double k = t < .66 ? 1. : (1. - t) / .34;
    int length = MAX(1, (int)(c->w * k * k)), left = (c->w - length) / 2;
    if (cover || p >= 1.) {
        g_autoptr(GString) rail = g_string_sized_new(3 * (size_t)length);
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
