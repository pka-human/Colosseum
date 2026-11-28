#include "ui.h"
#include <string.h>

static bool contains(Area a, int x, int y) {
    return x >= a.x && x < a.x + a.w && y >= a.y && y < a.y + a.h;
}
// Left-to-right visual selection, restricted to the pane where the drag began.
static bool span(const TextSelection *s, int y, int *left, int *right) {
    bool reverse = s->y2 < s->y1 || (s->y2 == s->y1 && s->x2 < s->x1);
    int top = MIN(s->y1, s->y2), bottom = MAX(s->y1, s->y2);
    if (y < top || y > bottom) {
        return false;
    }
    *left = y == top ? (reverse ? s->x2 : s->x1) : s->area.x;
    *right = y == bottom ? (reverse ? s->x1 : s->x2) : s->area.x + s->area.w - 1;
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
    if (ot_buffer_lease_get_real_char_size(c->ctx, &snap.lease, 0, &size) == OT_OK) {
        bytes = g_malloc(MAX(1u, size));
        if (ot_buffer_lease_write_resolved_chars(c->ctx, &snap.lease, bytes, size, 0, lengths,
                                                 count, &written) == OT_OK) {
            size_t offset = 0;
            for (int y = 0; y < (int)snap.height; y++) {
                int left = 0, right = -1;
                bool selected = span(&u->selected, y, &left, &right);
                size_t start = text->len;
                for (int x = 0; x < (int)snap.width; x++) {
                    int n = lengths[y * snap.width + x];
                    // Include the whole grapheme when a drag starts on its trailing cell.
                    if (selected && x <= right &&
                        (x >= left || (x + 1 == left && left < (int)snap.width &&
                                       !lengths[y * snap.width + left]))) {
                        g_string_append_len(text, (const char *)bytes + offset, n);
                    }
                    offset += n;
                }
                if (selected) {
                    while (text->len > start && text->str[text->len - 1] == ' ') {
                        g_string_truncate(text, text->len - 1);
                    }
                    if (y < MAX(u->selected.y1, u->selected.y2)) {
                        g_string_append_c(text, '\n');
                    }
                }
            }
        }
    }
    ot_buffer_lease_release(c->ctx, &snap.lease);
    return g_string_free(text, false);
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
void clipboard_tick(UI *u) {
    ot_context *ctx = u->canvas.ctx;
    // On Linux the app owns the selection. A paste from another app requests
    // bytes later, after the write operation itself has already completed.
    if (u->host_clipboard) {
        for (int i = 0; i < 4; i++) {
            u->clipboard_serving = ot_clipboard_service_drain(ctx) == 1;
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
        Area a = u->page != CHAT                    ? u->modal_area
                 : contains(u->ask_area, e.x, e.y)  ? u->ask_area
                 : contains(u->side_area, e.x, e.y) ? u->side_area
                                                    : u->chat_area;
        *s = (TextSelection){.area = a,
                             .x1 = e.x,
                             .x2 = e.x,
                             .y1 = e.y,
                             .y2 = e.y,
                             .pressed = contains(a, e.x, e.y)};
        u->dirty = true;
        return true;
    }
    if (e.action == OT_INPUT_MOUSE_SCROLL) {
        *s = (TextSelection){0};
        return false;
    }
    if (!s->pressed) {
        return true;
    }
    if (e.action != OT_INPUT_MOUSE_DRAG && e.action != OT_INPUT_MOUSE_UP) {
        return true;
    }
    s->x2 = CLAMP(e.x, s->area.x, s->area.x + s->area.w - 1);
    s->y2 = CLAMP(e.y, s->area.y, s->area.y + s->area.h - 1);
    s->dragged |= s->x1 != s->x2 || s->y1 != s->y2;
    u->dirty = true;
    if (e.action == OT_INPUT_MOUSE_UP) {
        s->pressed = false;
        if (!s->dragged) {
            return false; // A plain release activates the original click target.
        }
        g_autofree char *text = selected_text(u);
        *s = (TextSelection){0};
        if (text && *text) {
            g_free(u->clipboard_next);
            u->clipboard_next = g_steal_pointer(&text);
            clipboard_tick(u);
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
    int color = blend(themes[c->theme].rgb[INK], themes[c->theme].rgb[ACCENT], .4);
    for (int y = 0; y < c->h; y++) {
        int left, right;
        if (span(&u->selected, y, &left, &right)) {
            for (int x = MAX(0, left); x <= MIN(right, c->w - 1); x++) {
                uint16_t *cell = bg + 4 * (y * c->w + x);
                cell[0] = (color >> 16) & 255;
                cell[1] = (color >> 8) & 255;
                cell[2] = color & 255;
                cell[3] = 255;
            }
        }
    }
    ot_buffer_lease_release(c->ctx, &snap.lease);
}
