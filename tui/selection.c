#include "ui.h"
#include <string.h>

static bool contains(Area a, int x, int y) {
    return x >= a.x && x < a.x + a.w && y >= a.y && y < a.y + a.h;
}

static const SelectLine *find_select_line_in_area(const UI *u, Area area, int y) {
    if (!u->select_lines) {
        return NULL;
    }
    for (guint i = 0; i < u->select_lines->len; i++) {
        const SelectLine *sl = &g_array_index(u->select_lines, SelectLine, i);
        if (sl->y == y && sl->x_start >= area.x && sl->x_start < area.x + area.w) {
            return sl;
        }
    }
    return NULL;
}

static const SelectLine *find_select_line_at(const UI *u, int x, int y) {
    if (!u->select_lines) {
        return NULL;
    }
    for (guint i = 0; i < u->select_lines->len; i++) {
        const SelectLine *sl = &g_array_index(u->select_lines, SelectLine, i);
        if (sl->y == y && x >= sl->x_start && x <= sl->x_end) {
            return sl;
        }
    }
    return NULL;
}

// Left-to-right visual selection clamped strictly to meaningful selectable content spans.
static bool span(const UI *u, const TextSelection *s, int y, int *left, int *right) {
    bool reverse = s->y2 < s->y1 || (s->y2 == s->y1 && s->x2 < s->x1);
    int top = MIN(s->y1, s->y2), bottom = MAX(s->y1, s->y2);
    if (y < top || y > bottom) {
        return false;
    }
    const SelectLine *sl = find_select_line_in_area(u, s->area, y);
    if (!sl) {
        return false;
    }
    int l = y == top ? (reverse ? s->x2 : s->x1) : sl->x_start;
    int r = y == bottom ? (reverse ? s->x1 : s->x2) : sl->x_end;
    l = MAX(l, sl->x_start);
    r = MIN(r, sl->x_end);
    if (l > r) {
        return false;
    }
    *left = l;
    *right = r;
    return true;
}

static char *selected_text(UI *u) {
    Canvas *c = &u->canvas;
    ot_buffer_lease_snapshot snap = {.struct_size = sizeof snap,
                                     .abi_version = OT_CONTEXT_ABI_VERSION};
    if (ot_buffer_acquire_lease(c->ctx, &c->buffer, &snap) != OT_OK) {
        return NULL;
    }
    uint32_t size = 0, written = 0, count = snap.width * snap.height;
    g_autofree guint8 *lengths = g_malloc(count), *bytes = NULL;
    GString *text = g_string_new(NULL);
    bool have_any = false;
    if (ot_buffer_lease_get_real_char_size(c->ctx, &snap.lease, 0, &size) == OT_OK) {
        bytes = g_malloc(MAX(1u, size));
        if (ot_buffer_lease_write_resolved_chars(c->ctx, &snap.lease, bytes, size, 0, lengths,
                                                 count, &written) == OT_OK) {
            size_t offset = 0;
            for (int y = 0; y < (int)snap.height; y++) {
                int left = 0, right = -1;
                bool selected = span(u, &u->selected, y, &left, &right);
                g_autoptr(GString) line = selected ? g_string_new(NULL) : NULL;
                for (int x = 0; x < (int)snap.width; x++) {
                    int n = lengths[y * snap.width + x];
                    // Include the whole grapheme when a drag starts on its trailing cell.
                    if (selected && x <= right &&
                        (x >= left || (x + 1 == left && left < (int)snap.width &&
                                       !lengths[y * snap.width + left]))) {
                        g_string_append_len(line, (const char *)bytes + offset, n);
                    }
                    offset += n;
                }
                if (selected) {
                    while (line->len > 0 && line->str[line->len - 1] == ' ') {
                        g_string_truncate(line, line->len - 1);
                    }
                    if (have_any) {
                        g_string_append_c(text, '\n');
                    }
                    g_string_append_len(text, line->str, (gssize)line->len);
                    have_any = true;
                }
            }
        }
    }
    ot_buffer_lease_release(c->ctx, &snap.lease);
    while (text->len > 0 && text->str[text->len - 1] == '\n') {
        g_string_truncate(text, text->len - 1);
    }
    size_t lead = 0;
    while (lead < text->len && text->str[lead] == '\n') {
        lead++;
    }
    if (lead) {
        g_string_erase(text, 0, (gssize)lead);
    }
    return g_string_free(text, false);
}

static bool is_word_sep(const guint8 *bytes, const guint8 *lengths, const size_t *cell_off,
                        uint32_t width, int y, int x) {
    int n = lengths[y * width + x];
    if (n == 0) {
        return false;
    }
    char ch = (char)bytes[cell_off[x]];
    return ch == ' ' || ch == '\t' || ch == '(' || ch == ')' || ch == '[' || ch == ']' ||
           ch == '{' || ch == '}' || ch == ',' || ch == ';' || ch == '"' || ch == '\'' ||
           ch == '`';
}

static bool expand_click_selection(UI *u, const SelectLine *sl, int click_x, int click_y,
                                   bool whole_line) {
    if (whole_line) {
        u->selected.x1 = sl->x_start;
        u->selected.x2 = sl->x_end;
        u->selected.y1 = u->selected.y2 = click_y;
        return true;
    }
    Canvas *c = &u->canvas;
    ot_buffer_lease_snapshot snap = {.struct_size = sizeof snap,
                                     .abi_version = OT_CONTEXT_ABI_VERSION};
    if (ot_buffer_acquire_lease(c->ctx, &c->buffer, &snap) != OT_OK) {
        return false;
    }
    uint32_t size = 0, written = 0, count = snap.width * snap.height;
    g_autofree guint8 *lengths = g_malloc(count), *bytes = NULL;
    bool ok = false;
    if (click_y >= 0 && click_y < (int)snap.height &&
        ot_buffer_lease_get_real_char_size(c->ctx, &snap.lease, 0, &size) == OT_OK) {
        bytes = g_malloc(MAX(1u, size));
        if (ot_buffer_lease_write_resolved_chars(c->ctx, &snap.lease, bytes, size, 0, lengths,
                                                 count, &written) == OT_OK) {
            size_t row_off = 0;
            for (int y = 0; y < click_y; y++) {
                for (int x = 0; x < (int)snap.width; x++) {
                    row_off += lengths[y * snap.width + x];
                }
            }
            g_autofree size_t *cell_off = g_new0(size_t, snap.width);
            size_t cur = row_off;
            for (int x = 0; x < (int)snap.width; x++) {
                cell_off[x] = cur;
                cur += lengths[click_y * snap.width + x];
            }
            int l = CLAMP(click_x, sl->x_start, sl->x_end);
            int r = l;
            if (!is_word_sep(bytes, lengths, cell_off, snap.width, click_y, l)) {
                while (l > sl->x_start &&
                       !is_word_sep(bytes, lengths, cell_off, snap.width, click_y, l - 1)) {
                    l--;
                }
                while (r < sl->x_end &&
                       !is_word_sep(bytes, lengths, cell_off, snap.width, click_y, r + 1)) {
                    r++;
                }
                u->selected.x1 = l;
                u->selected.x2 = r;
                u->selected.y1 = u->selected.y2 = click_y;
                ok = true;
            }
        }
    }
    ot_buffer_lease_release(c->ctx, &snap.lease);
    return ok;
}

static void copied(UI *u, const char *message) {
    u->copy_message = message;
    u->copied_until = g_get_monotonic_time() + 1800000;
    u->dirty = true;
}

static void terminal_copy(UI *u, const char *text) {
    g_autofree char *encoded = g_base64_encode((const guint8 *)text, strlen(text));
    g_autofree char *packet = g_strdup_printf("\033]52;c;%s\a", encoded);
    bool sent = ot_session_write(u->canvas.ctx, &u->canvas.session, (const uint8_t *)packet,
                                 strlen(packet)) == OT_OK;
    copied(u, sent ? "Sent via OSC 52 (terminal permission required)" : "Clipboard unavailable");
}

void clipboard_copy_text(UI *u, const char *text) {
    if (!text || !*text) {
        return;
    }
    g_free(u->clipboard_next);
    u->clipboard_next = g_strdup(text);
    clipboard_tick(u);
}

static char *fallback_cli_paste(void) {
    const char *const cmds[][5] = {
#ifdef __APPLE__
        {"pbpaste", NULL, NULL, NULL, NULL},
#endif
        {"wl-paste", "--no-newline", NULL, NULL, NULL},
        {"xclip", "-o", "-selection", "clipboard", NULL},
        {"xsel", "-ob", NULL, NULL, NULL},
    };
    for (size_t i = 0; i < G_N_ELEMENTS(cmds); i++) {
        g_autofree char *prog = g_find_program_in_path(cmds[i][0]);
        if (!prog) {
            continue;
        }
        g_autofree char *out = NULL;
        int status = 0;
        if (g_spawn_sync(NULL, (char **)cmds[i], NULL,
                         G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &out, NULL,
                         &status, NULL) &&
            status == 0 && out && *out) {
            return g_steal_pointer(&out);
        }
    }
    return NULL;
}

static size_t build_clipboard_mime_request(uint8_t *buf, size_t cap) {
    static const char *const mimes[] = {
        "text/plain;charset=utf-8",
        "text/plain;charset=UTF-8",
        "text/plain",
        "UTF8_STRING",
    };
    uint32_t count = (uint32_t)G_N_ELEMENTS(mimes);
    size_t off = 0;
    if (cap < 4) {
        return 0;
    }
    memcpy(buf + off, &count, 4);
    off += 4;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t len = (uint32_t)strlen(mimes[i]);
        if (off + 4 + len > cap) {
            return 0;
        }
        memcpy(buf + off, &len, 4);
        off += 4;
        memcpy(buf + off, mimes[i], len);
        off += len;
    }
    return off;
}

void clipboard_paste_start(UI *u) {
    if (u->host_clipboard && !u->clipboard_reading) {
        uint8_t req[256];
        size_t req_len = build_clipboard_mime_request(req, sizeof req);
        if (req_len > 0 &&
            ot_clipboard_read_operation_start(u->canvas.ctx, req, (uint32_t)req_len, 0,
                                              MESSAGE_LIMIT, 0, 0, 1000,
                                              &u->clipboard_read_op) == OT_CLIPBOARD_START_OK) {
            u->clipboard_reading = true;
            u->dirty = true;
            return;
        }
    }
    g_autofree char *text = fallback_cli_paste();
    if (text && *text) {
        paste_deliver(u, text, strlen(text));
    }
}

void clipboard_tick(UI *u) {
    ot_context *ctx = u->canvas.ctx;
    if (u->host_clipboard) {
        for (int i = 0; i < 4; i++) {
            u->clipboard_serving = ot_clipboard_service_drain(ctx) == 1;
        }
    }
    if (u->clipboard_reading) {
        uint8_t res = ot_clipboard_operation_poll(ctx, &u->clipboard_read_op);
        if (res != OT_CLIPBOARD_OPERATION_PENDING) {
            if (res == OT_CLIPBOARD_OPERATION_READ) {
                uint32_t dlen = 0;
                if (ot_clipboard_operation_result_data_length(ctx, &u->clipboard_read_op, &dlen) ==
                        OT_CLIPBOARD_COPY_OK &&
                    dlen > 0 && dlen <= MESSAGE_LIMIT) {
                    g_autofree char *buf = g_malloc(dlen + 1);
                    if (ot_clipboard_operation_result_data_copy(
                            ctx, &u->clipboard_read_op, (uint8_t *)buf, dlen) ==
                        OT_CLIPBOARD_COPY_OK) {
                        buf[dlen] = '\0';
                        paste_deliver(u, buf, dlen);
                    }
                }
            } else {
                g_autofree char *fb = fallback_cli_paste();
                if (fb && *fb) {
                    paste_deliver(u, fb, strlen(fb));
                }
            }
            ot_clipboard_operation_destroy(ctx, &u->clipboard_read_op);
            u->clipboard_reading = false;
        }
    }
    if (u->clipboard_text) {
        uint8_t result = ot_clipboard_operation_poll(ctx, &u->clipboard_op);
        if (result == OT_CLIPBOARD_OPERATION_PENDING) {
            return;
        }
        ot_clipboard_operation_destroy(ctx, &u->clipboard_op);
        if (result == OT_CLIPBOARD_OPERATION_WRITTEN) {
            copied(u, "Copied to desktop clipboard");
            u->clipboard_serving = true;
        } else {
            terminal_copy(u, u->clipboard_text);
        }
        g_clear_pointer(&u->clipboard_text, g_free);
    }
    if (!u->clipboard_next) {
        return;
    }
    g_autofree char *text = g_steal_pointer(&u->clipboard_next);
    if (u->host_clipboard &&
        ot_clipboard_write_operation_start(ctx, (const uint8_t *)text, strlen(text), 0, 2000,
                                           &u->clipboard_op) == OT_CLIPBOARD_START_OK) {
        u->clipboard_text = g_steal_pointer(&text);
    } else {
        terminal_copy(u, text);
    }
}

void clipboard_close(UI *u) {
    if (u->host_clipboard) {
        ot_context *ctx = u->canvas.ctx;
        if (u->clipboard_reading) {
            ot_clipboard_operation_cancel(ctx, &u->clipboard_read_op);
            ot_clipboard_operation_destroy(ctx, &u->clipboard_read_op);
            u->clipboard_reading = false;
        }
        ot_clipboard_service_begin_shutdown(ctx);
        while (ot_clipboard_service_poll_shutdown(ctx) == OT_CLIPBOARD_SHUTDOWN_PENDING) {
            ot_clipboard_service_drain(ctx);
            g_usleep(1000);
        }
        if (u->clipboard_text) {
            ot_clipboard_operation_destroy(ctx, &u->clipboard_op);
        }
        ot_clipboard_service_destroy(ctx);
    }
    g_free(u->clipboard_text);
    g_free(u->clipboard_next);
}

bool selection_mouse(UI *u, ot_input_event e) {
    TextSelection *s = &u->selected;
    if (e.action == OT_INPUT_MOUSE_DOWN && e.code == 0) {
        // Never select through an open overlay (notice / command palette / @mention popup).
        if (u->page == CHAT &&
            (contains(u->notice_area, e.x, e.y) || contains(u->command_items, e.x, e.y))) {
            *s = (TextSelection){0};
            return false;
        }
        // Only start drag selection on meaningful selectable content rows (never UI chrome!).
        const SelectLine *sl = find_select_line_at(u, e.x, e.y);
        if (!sl) {
            *s = (TextSelection){0};
            return false;
        }
        Area a = u->page != CHAT                    ? u->modal_area
                 : contains(u->side_area, e.x, e.y) ? u->side_area
                                                    : u->chat_area;
        if (!contains(a, e.x, e.y)) {
            *s = (TextSelection){0};
            return false;
        }
        gint64 now = g_get_monotonic_time();
        if (now - u->last_click_time < 380000 && abs(e.x - u->last_click_x) <= 1 &&
            e.y == u->last_click_y) {
            u->click_streak = (u->click_streak % 3) + 1;
        } else {
            u->click_streak = 1;
        }
        u->last_click_time = now;
        u->last_click_x = e.x;
        u->last_click_y = e.y;

        *s = (TextSelection){.area = a,
                             .x1 = e.x,
                             .x2 = e.x,
                             .y1 = e.y,
                             .y2 = e.y,
                             .pressed = true};
        if (u->click_streak >= 2 &&
            expand_click_selection(u, sl, e.x, e.y, u->click_streak >= 3)) {
            s->dragged = true;
        }
        u->dirty = true;
        return true;
    }
    if (e.action == OT_INPUT_MOUSE_SCROLL) {
        *s = (TextSelection){0};
        return false;
    }
    if (!s->pressed) {
        return false;
    }
    if (e.action != OT_INPUT_MOUSE_DRAG && e.action != OT_INPUT_MOUSE_UP) {
        return true;
    }
    if (e.action == OT_INPUT_MOUSE_DRAG) {
        s->x2 = CLAMP(e.x, s->area.x, s->area.x + s->area.w - 1);
        s->y2 = CLAMP(e.y, s->area.y, s->area.y + s->area.h - 1);
        s->dragged |= s->x1 != s->x2 || s->y1 != s->y2;
    }
    u->dirty = true;
    if (e.action == OT_INPUT_MOUSE_UP) {
        s->pressed = false;
        if (!s->dragged) {
            return false; // A plain release activates the original click target.
        }
        g_autofree char *text = selected_text(u);
        *s = (TextSelection){0};
        if (text && *text) {
            clipboard_copy_text(u, text);
        }
    }
    return true;
}

void selection_paint(UI *u) {
    if (!u->selected.dragged) {
        return;
    }
    Canvas *c = &u->canvas;
    ot_buffer_lease_snapshot snap = {.struct_size = sizeof snap,
                                     .abi_version = OT_CONTEXT_ABI_VERSION};
    if (ot_buffer_acquire_lease(c->ctx, &c->buffer, &snap) != OT_OK) {
        return;
    }
    uint16_t *bg = (uint16_t *)(uintptr_t)snap.bg_ptr;
    if (!bg || !snap.width || !snap.height) {
        ot_buffer_lease_release(c->ctx, &snap.lease);
        return;
    }
    const Theme *th = theme_get(c->theme);
    int color = blend(th->rgb[INK], th->rgb[ACCENT], .38);
    int sh = (int)snap.height;
    int sw = (int)snap.width;
    for (int y = 0; y < sh; y++) {
        int left, right;
        if (span(u, &u->selected, y, &left, &right)) {
            for (int x = MAX(0, left); x <= MIN(right, sw - 1); x++) {
                uint16_t *cell = bg + 4 * (y * sw + x);
                cell[0] = (color >> 16) & 255;
                cell[1] = (color >> 8) & 255;
                cell[2] = color & 255;
                cell[3] = 255;
            }
        }
    }
    ot_buffer_lease_release(c->ctx, &snap.lease);
}
