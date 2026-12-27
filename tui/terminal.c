#include "snapshot.h"
#include "tools.h"
#include "ui.h"
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <poll.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#endif

#define ABI(T) .struct_size = sizeof(T), .abi_version = OT_CONTEXT_ABI_VERSION
static volatile sig_atomic_t stopped, resized;
#ifdef _WIN32
static BOOL WINAPI on_win_ctrl(DWORD ctrl_type) {
    if (ctrl_type == CTRL_CLOSE_EVENT || ctrl_type == CTRL_LOGOFF_EVENT ||
        ctrl_type == CTRL_SHUTDOWN_EVENT || ctrl_type == CTRL_BREAK_EVENT) {
        stopped = 1;
        return TRUE;
    }
    return FALSE;
}
#else
static void on_signal(int sig) {
    if (sig == SIGWINCH) {
        resized = 1;
    } else {
        stopped = 1;
    }
}
#endif
static void color16(uint16_t out[4], int rgb) {
    out[0] = (rgb >> 16) & 255;
    out[1] = (rgb >> 8) & 255;
    out[2] = rgb & 255;
    out[3] = 255;
}
void rect(Canvas *c, int x, int y, int w, int h, int color) {
    rect_rgb(c, x, y, w, h, theme_get(c->theme)->rgb[color]);
}
void rect_rgb(Canvas *c, int x, int y, int w, int h, int rgb) {
    if (c->error || w <= 0 || h <= 0) {
        return;
    }
    ot_buffer_draw_fill r = {.header = {sizeof r, OT_CONTEXT_ABI_VERSION, OT_BUFFER_DRAW_FILL, 0},
                             .x = x,
                             .y = y,
                             .width = w,
                             .height = h};
    color16(r.background, rgb);
    c->error = ot_buffer_draw(c->ctx, &c->buffer, NULL, &r.header, NULL, NULL, 0, NULL, 0);
}
void label(Canvas *c, int x, int y, int w, int color, bool bold, const char *text) {
    label_rgb(c, x, y, w, theme_get(c->theme)->rgb[color], bold, text);
}
void label_rgb(Canvas *c, int x, int y, int w, int color, bool bold, const char *text) {
    if (c->error || w <= 0 || !*text || y < 0 || y >= c->h) {
        return;
    }
    ot_buffer_draw_text_record r = {
        .header = {sizeof r, OT_CONTEXT_ABI_VERSION, OT_BUFFER_DRAW_TEXT, 0},
        .x = x,
        .y = y,
        .max_width = w,
        .attributes = bold ? 1 : 0};
    color16(r.foreground, color);
    // Paths, replies and patch lines can contain terminal controls; draw them as text.
    g_autoptr(GString) safe = NULL;
    const char *end = text + strlen(text);
    for (const char *p = text; p < end;) {
        gunichar ch = g_utf8_get_char_validated(p, end - p);
        if (ch == (gunichar)-1 || ch == (gunichar)-2) {
            if (!safe) {
                safe = g_string_new_len(text, p - text);
            }
            g_string_append(safe, "�");
            p++;
            continue;
        }
        if (g_unichar_iscntrl(ch)) {
            if (!safe) {
                safe = g_string_new_len(text, p - text);
            }
            g_string_append(safe, ch == '\t' ? "  " : "�");
        } else if (safe) {
            g_string_append_unichar(safe, ch);
        }
        p = g_utf8_next_char(p);
        if (p > end) {
            p = end;
        }
    }
    if (safe) {
        text = safe->str;
    }
    size_t len = strlen(text);
    if (len > OT_BUFFER_TEXT_BYTES_MAX) {
        len = OT_BUFFER_TEXT_BYTES_MAX;
        while (len > 0 && ((unsigned char)text[len] & 0xc0) == 0x80) {
            len--;
        }
    }
    if (len == 0) {
        return;
    }
    c->error = ot_buffer_draw(c->ctx, &c->buffer, NULL, &r.header, NULL, (const uint8_t *)text,
                              (uint32_t)len, NULL, 0);
}
static void dimensions(Canvas *c) {
#ifdef _WIN32
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &csbi)) {
        int cols = csbi.srWindow.Right - csbi.srWindow.Left + 1;
        int rows = csbi.srWindow.Bottom - csbi.srWindow.Top + 1;
        c->w = cols > 0 ? MIN(cols, 600) : 80;
        c->h = rows > 0 ? MIN(rows, 300) : 24;
    } else {
        c->w = 80;
        c->h = 24;
    }
    c->px_w = 0;
    c->px_h = 0;
#else
    struct winsize size = {0};
    ioctl(STDOUT_FILENO, TIOCGWINSZ, &size);
    c->w = size.ws_col ? MIN(size.ws_col, 600) : 80;
    c->h = size.ws_row ? MIN(size.ws_row, 300) : 24;
    c->px_w = size.ws_xpixel;
    c->px_h = size.ws_ypixel;
#endif
}
static ot_status drain(Canvas *c) {
    uint32_t sent;
    ot_status status;
    do {
        status = ot_session_drain_stdout(c->ctx, &c->session, 65536, &sent);
    } while (status == OT_OK && sent);
    return status;
}
static ot_status start(Canvas *c) {
    dimensions(c);
    ot_context_options context = {ABI(ot_context_options), .object_capacity = 64,
                                  .render_cells_max = 180000};
    ot_session_options queue = {ABI(ot_session_options), .chunk_size = 4096, .span_capacity = 2048,
                                .max_bytes = 8 * 1024 * 1024, .control_capacity = 16384};
    ot_session_renderer_options render = {ABI(ot_session_renderer_options), .width = c->w,
                                          .height = c->h};
    ot_buffer_options buffer = {ABI(ot_buffer_options), .width = c->w, .height = c->h,
                                .width_method = OT_WIDTH_METHOD_UNICODE};
    ot_session_terminal_options term = {ABI(ot_session_terminal_options),
                                        .flags = OT_TERMINAL_ALTERNATE_SCREEN |
                                                 OT_TERMINAL_CLEAR_ON_CLOSE | OT_TERMINAL_MOUSE |
                                                 OT_TERMINAL_MOUSE_MOVEMENT,
                                        .kitty_keyboard_flags = OT_KITTY_KEYBOARD_DISAMBIGUATE};
    ot_status err = ot_context_create(&context, &c->ctx);
    if (!err) {
        err = ot_session_create(c->ctx, &queue, &c->session);
    }
    if (!err) {
        err = ot_session_attach_renderer(c->ctx, &c->session, &render);
    }
    if (!err) {
        err = ot_buffer_create(c->ctx, &buffer, &c->buffer);
    }
    if (!err) {
        err = ot_session_setup_terminal(c->ctx, &c->session, &term);
    }
    if (!err) {
        err = ot_session_input_expect(c->ctx, &c->session,
                                      OT_INPUT_EXPECT_REPLIES | OT_INPUT_EXPECT_CURSOR_POSITION);
    }
    if (!err) {
        // Attach a lightweight empty scene root so expanded &look images can draw natively via
        // OpenTUI's OT_IMAGE_PROTOCOL_AUTO (Kitty / Sixel / Unicode half-blocks).
        if (ot_scene_create_node(c->ctx, &c->session, OT_SCENE_ROOT, 1, &c->scene_root) != OT_OK) {
            c->scene_root = (ot_handle){0};
        }
        if (c->px_w > 0 && c->px_h > 0) {
            ot_session_set_image_resolution(c->ctx, &c->session, (uint32_t)c->w, (uint32_t)c->h,
                                            (uint32_t)c->px_w, (uint32_t)c->px_h);
        }
    }
    return err;
}
static void stop(Canvas *c) {
    if (!c->ctx) {
        return;
    }
    if (c->session.context_id) {
        uint32_t state = OT_PUMP_AGAIN;
        while (state != OT_PUMP_CLOSED) {
            if (ot_session_pump_exit(c->ctx, &c->session, &state) != OT_OK || drain(c) != OT_OK) {
                break;
            }
        }
        if (ot_session_destroy(c->ctx, &c->session) != OT_OK) {
            ot_session_cancel(c->ctx, &c->session);
            ot_session_destroy(c->ctx, &c->session);
        }
    }
    ot_context_destroy(c->ctx);
    c->ctx = NULL;
}
static ot_status feed(UI *u, const uint8_t *bytes, size_t len, uint64_t *deadline) {
    Canvas *c = &u->canvas;
    do {
        uint8_t payload[8192];
        ot_input_event events[64];
        ot_input_drain d = {ABI(ot_input_drain)};
        ot_status err =
            ot_session_input_feed(c->ctx, &c->session, bytes, len, g_get_monotonic_time() * 1000,
                                  events, G_N_ELEMENTS(events), payload, sizeof payload, &d);
        if (err) {
            return err;
        }
        for (uint32_t i = 0; i < d.count; i++) {
            ot_input_event e = events[i];
            if (e.kind == OT_INPUT_REPLY && !(e.flags & OT_INPUT_REPLY_FRAGMENT)) {
                ot_session_control_options response = {ABI(ot_session_control_options),
                                                       .kind = OT_CONTROL_CAPABILITY_RESPONSE};
                ot_session_control(c->ctx, &c->session, &response, payload + e.raw_offset,
                                   e.raw_len);
            } else {
                key_event(u, e, payload);
            }
        }
        *deadline = d.deadline_ns;
        if (bytes) {
            bytes += d.consumed;
        }
        len -= d.consumed;
    } while (len);
    return OT_OK;
}
static gint g_tui_gc_running = 0;

static gpointer tui_periodic_gc_thread(gpointer data) {
    g_autofree char *ws_path = data;
    tools_cleanup_stale_temp();
    undo_cleanup_stale();
    if (ws_path && *ws_path) {
        tools_cleanup_stale_workspace_tmp(ws_path);
    }
    g_atomic_int_set(&g_tui_gc_running, 0);
    return NULL;
}

static ot_status loop(UI *u) {
    Canvas *c = &u->canvas;
    uint64_t input_deadline = 0;
    gint64 last_tmp_gc_us = g_get_monotonic_time();
    while (!stopped) {
        gint64 now = g_get_monotonic_time();
        if (!u->closing && now - last_tmp_gc_us >= 6LL * 3600 * G_USEC_PER_SEC) {
            last_tmp_gc_us = now;
            if (g_atomic_int_compare_and_exchange(&g_tui_gc_running, 0, 1)) {
                char *ws = (u->session && u->session->path &&
                            (!u->agent || !u->agent->profile || !u->agent->profile->no_workspace))
                               ? g_strdup(u->session->path)
                               : NULL;
                GThread *t = g_thread_try_new("colo-tmp-gc", tui_periodic_gc_thread, ws, NULL);
                if (t) {
                    g_thread_unref(t);
                } else {
                    g_free(ws);
                    g_atomic_int_set(&g_tui_gc_running, 0);
                }
            }
        }
        if (u->quit) {
            if (!u->motion || u->update_restart_now ||
                (u->closing && now - u->closing >= 480000)) {
                break;
            }
            if (!u->closing) {
                u->closing = now;
            }
        }
        ot_session_pump_result result = {ABI(ot_session_pump_result)};
        ot_status err = ot_session_pump(c->ctx, &c->session, now * 1000, 64, &result);
        if (err || (err = drain(c))) {
            return err;
        }
        uint32_t phase;
        if ((err = ot_session_get_terminal_state(c->ctx, &c->session, &phase))) {
            return err;
        }
#ifdef _WIN32
        {
            CONSOLE_SCREEN_BUFFER_INFO csbi;
            if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &csbi)) {
                int cols = csbi.srWindow.Right - csbi.srWindow.Left + 1;
                int rows = csbi.srWindow.Bottom - csbi.srWindow.Top + 1;
                int nw = cols > 0 ? MIN(cols, 600) : 80;
                int nh = rows > 0 ? MIN(rows, 300) : 24;
                if (nw != c->w || nh != c->h) {
                    resized = 1;
                }
            }
        }
#endif
        if (resized && phase == OT_TERMINAL_ACTIVE) {
            int old_w = c->w, old_h = c->h;
            dimensions(c);
            err = ot_session_resize_renderer(c->ctx, &c->session, c->w, c->h);
            if (err == OT_OUTPUT_BUSY) {
                c->w = old_w;
                c->h = old_h;
                err = OT_OK;
            } else if (err) {
                return err;
            } else {
                resized = 0;
                u->selected = (TextSelection){0};
                u->grabbing = false;
                if ((err = ot_buffer_resize(c->ctx, &c->buffer, c->w, c->h))) {
                    return err;
                }
                if (c->px_w > 0 && c->px_h > 0) {
                    ot_session_set_image_resolution(c->ctx, &c->session, (uint32_t)c->w,
                                                    (uint32_t)c->h, (uint32_t)c->px_w,
                                                    (uint32_t)c->px_h);
                }
                u->dirty = true;
            }
        }
        if (!u->closing) {
            work_tick(u, now);
        }
        clipboard_tick(u);
        if (u->copied_until && now >= u->copied_until) {
            u->copied_until = 0;
            u->dirty = true;
        }
        if (diff_tick(&u->diff, now)) {
            g_clear_pointer(&u->rows, g_ptr_array_unref);
            u->dirty = true;
        }
        if (studio_tick(u, now)) {
            u->dirty = true;
        }
        bool reveal = u->palette_opened && now < u->palette_opened + 250000;
        bool modal_anim = u->modal_opened && now < u->modal_opened + 220000;
        bool notice_anim = u->notice_opened && now < u->notice_opened + 190000;
        bool moving = u->motion && (u->art_moving || u->sidebar_moving || u->marquee_active ||
                                    u->work || u->model_fetch || u->prepare_work ||
                                    u->gladius_info_job || u->update_work || u->diff.pid ||
                                    studio_is_busy(u) ||
                                    reveal || modal_anim || notice_anim || u->animating ||
                                    u->closing);
        if (phase == OT_TERMINAL_ACTIVE && (u->dirty || moving)) {
            u->frame_seq++;
            if (u->closing) {
                g_array_set_size(u->visible_images, 0);
                exit_frame(u, now);
            } else {
                view(u, now);
            }
            // Immediately free any cached image that scrolled offscreen or was collapsed!
            image_cache_prune(u);
            if (c->error) {
                return c->error;
            }
            uint32_t frame = OT_RENDER_SKIPPED;
            if (c->scene_root.context_id) {
                uint16_t bg[4];
                color16(bg, theme_get(c->theme)->rgb[INK]);
                ot_scene_frame_request fr = {ABI(ot_scene_frame_request)};
                err = ot_scene_paint(c->ctx, &c->session, bg, 0, 0, &fr);
                if (err == OT_OUTPUT_BUSY) {
                    u->dirty = true;
                    err = OT_OK;
                    goto frame_done;
                }
                if (err) {
                    return err;
                }
                if ((err = ot_scene_frame_draw_buffer(c->ctx, &c->session, &fr, &c->buffer, 0, 0))) {
                    ot_scene_frame_cancel(c->ctx, &c->session, fr.frame_id);
                    return err;
                }
                if (!u->closing && u->visible_images->len > 0) {
                    image_draw_visible(u, &fr);
                }
                if ((err = ot_scene_frame_commit(c->ctx, &c->session, &fr, 0, &frame))) {
                    return err;
                }
            } else {
                if ((err = ot_session_draw_buffer(c->ctx, &c->session, &c->buffer, 0, 0))) {
                    return err;
                }
                if ((err = ot_session_render(c->ctx, &c->session, 0, &frame))) {
                    return err;
                }
            }
            if (frame == OT_RENDER_FAILED) {
                return OT_OUTPUT_FAILED;
            }
            u->dirty = frame == OT_RENDER_SKIPPED;
        frame_done:
            ot_session_renderer_state rst = {ABI(ot_session_renderer_state)};
            if (ot_session_get_renderer_state(c->ctx, &c->session, &rst) == OT_OK &&
                rst.image_uploads_pending > 0) {
                u->dirty = true;
            }
            if ((err = drain(c))) {
                return err;
            }
        }
        if (input_deadline && (uint64_t)now * 1000 >= input_deadline) {
            if ((err = feed(u, NULL, 0, &input_deadline))) {
                return err;
            }
            continue;
        }
        int wait = 1000;
        bool sub_working = u->agent && agent_working_subagent_count(u->agent) > 0;
        if (moving || (u->motion && (u->palette_opened == now || u->art_moving)) || u->diff.pid ||
            u->work || sub_working || u->model_fetch || u->prepare_work || u->gladius_info_job ||
            u->update_work || u->title_work) {
            wait = reveal || modal_anim || notice_anim || u->work || sub_working ||
                           (u->art_moving && u->art_amount < 1)
                       ? 16
                       : (u->marquee_active ? 45 : 60);
        }
        if (u->sidebar_moving || u->animating || u->closing) {
            wait = MIN(wait, 16);
        }
        if (u->clipboard_serving) {
            wait = MIN(wait, 16);
        }
        if (u->clipboard_text || u->clipboard_reading) {
            wait = MIN(wait, 4);
        }
        if (u->interrupt_until && u->interrupt_until > now) {
            wait = MIN(wait, MAX(10, (int)((u->interrupt_until - now) / 1000)));
        }
        if (input_deadline) {
            wait = MIN(wait, 20);
        }
        if (phase != OT_TERMINAL_ACTIVE || result.status == OT_PUMP_AGAIN || u->dirty || resized) {
            wait = 1;
        }
#ifdef _WIN32
        HANDLE h_in = GetStdHandle(STD_INPUT_HANDLE);
        DWORD wr = WaitForSingleObject(h_in, (DWORD)MAX(0, wait));
        if (wr == WAIT_FAILED) {
            return OT_OUTPUT_FAILED;
        }
        if (wr == WAIT_OBJECT_0) {
            // Drain any non-key console events (window resize, focus, menu, key-up, bare modifiers)
            // so ReadFile never blocks waiting for VT bytes when no readable key woke us.
            bool have_key = false;
            for (;;) {
                INPUT_RECORD rec;
                DWORD nrec = 0;
                if (!PeekConsoleInputW(h_in, &rec, 1, &nrec) || nrec == 0) {
                    break;
                }
                if (rec.EventType == KEY_EVENT) {
                    const KEY_EVENT_RECORD *ke = &rec.Event.KeyEvent;
                    bool is_mod = ke->uChar.UnicodeChar == 0 &&
                                  (ke->wVirtualKeyCode == VK_SHIFT ||
                                   ke->wVirtualKeyCode == VK_CONTROL ||
                                   ke->wVirtualKeyCode == VK_MENU ||
                                   ke->wVirtualKeyCode == VK_LWIN ||
                                   ke->wVirtualKeyCode == VK_RWIN ||
                                   ke->wVirtualKeyCode == VK_CAPITAL ||
                                   ke->wVirtualKeyCode == VK_NUMLOCK ||
                                   ke->wVirtualKeyCode == VK_SCROLL);
                    if (ke->bKeyDown && !is_mod) {
                        have_key = true;
                        break;
                    }
                }
                if (rec.EventType == WINDOW_BUFFER_SIZE_EVENT) {
                    resized = 1;
                }
                ReadConsoleInputW(h_in, &rec, 1, &nrec);
            }
            if (have_key) {
                uint8_t buf[4096];
                DWORD got = 0;
                if (!ReadFile(h_in, buf, (DWORD)sizeof buf, &got, NULL) || got == 0) {
                    break;
                }
                if ((err = feed(u, buf, (size_t)got, &input_deadline))) {
                    return err;
                }
            }
        }
#else
        struct pollfd input = {.fd = STDIN_FILENO, .events = POLLIN};
        int n = poll(&input, 1, wait);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 || input.revents & (POLLERR | POLLNVAL)) {
            return OT_OUTPUT_FAILED;
        }
        if (n) {
            uint8_t buf[4096];
            ssize_t got = read(STDIN_FILENO, buf, sizeof buf);
            if (got <= 0) {
                break;
            }
            if ((err = feed(u, buf, (size_t)got, &input_deadline))) {
                return err;
            }
        }
#endif
    }
    return OT_OK;
}
static void clear_visible_image(gpointer data) {
    VisibleImage *vi = data;
    g_free(vi->path);
}
int run_tui(Session *session, ColoConfig *config, ProtocolProfile *profile, bool motion) {
    session->interactive = true;
#ifdef _WIN32
    HANDLE h_in = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE h_out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD orig_in_mode = 0, orig_out_mode = 0;
    if (!GetConsoleMode(h_in, &orig_in_mode) || !GetConsoleMode(h_out, &orig_out_mode)) {
        fputs("The TUI needs a terminal. Use --prompt, --replay FILE, or --help.\n", stderr);
        return 2;
    }
    UINT orig_in_cp = GetConsoleCP();
    UINT orig_out_cp = GetConsoleOutputCP();
    SetConsoleCP(CP_UTF8);
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCtrlHandler(on_win_ctrl, TRUE);
    DWORD raw_in = (orig_in_mode & ~(DWORD)(ENABLE_ECHO_INPUT | ENABLE_LINE_INPUT |
                                            ENABLE_PROCESSED_INPUT | ENABLE_QUICK_EDIT_MODE)) |
                   ENABLE_VIRTUAL_TERMINAL_INPUT | ENABLE_WINDOW_INPUT | ENABLE_EXTENDED_FLAGS;
    DWORD raw_out = orig_out_mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING | DISABLE_NEWLINE_AUTO_RETURN;
    if (!SetConsoleMode(h_in, raw_in) || !SetConsoleMode(h_out, raw_out)) {
        SetConsoleMode(h_in, orig_in_mode);
        SetConsoleMode(h_out, orig_out_mode);
        fputs("Failed to enable Windows virtual terminal console mode.\n", stderr);
        return 1;
    }
#else
    struct termios original, raw;
    if (!isatty(STDOUT_FILENO) || tcgetattr(STDIN_FILENO, &original) < 0) {
        fputs("The TUI needs a terminal. Use --prompt, --replay FILE, or --help.\n", stderr);
        return 2;
    }
    struct sigaction trap = {.sa_handler = on_signal};
    sigemptyset(&trap.sa_mask);
    int signals[] = {SIGTERM, SIGHUP, SIGINT, SIGQUIT, SIGWINCH};
    for (size_t i = 0; i < G_N_ELEMENTS(signals); i++) {
        sigaction(signals[i], &trap, NULL);
    }
    raw = original;
    raw.c_lflag &= ~(ICANON | ECHO | ISIG | IEXTEN);
    raw.c_iflag &= ~(IXON | ICRNL | INLCR | ISTRIP);
    raw.c_oflag &= ~OPOST;
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) < 0) {
        perror("tcsetattr");
        return 1;
    }
#endif
    g_autofree char *name = g_path_get_basename(session->path);
    UI u = {.session = session,
            .config = config,
            .agent = agent_new(session, config, profile),
            .motion = motion,
            .hover_x = -1,
            .hover_y = -1,
            .subagent_detail_idx = -1,
            .input = g_string_new(NULL),
            .custom = g_string_new(NULL),
            .model_filter = g_string_new(NULL),
            .connect_fields = {g_string_new(NULL), g_string_new(NULL), g_string_new(NULL),
                               g_string_new(NULL)},
            .prov_edit_buf = g_string_new(NULL),
            .history = g_ptr_array_new_with_free_func(g_free),
            .paste = g_byte_array_new(),
            .pasted_chunks = g_ptr_array_new_with_free_func(pasted_chunk_free),
            .expanded_cmds = g_hash_table_new(g_direct_hash, g_direct_equal),
            .image_cache = g_hash_table_new(g_str_hash, g_str_equal),
            .visible_images = g_array_new(false, false, sizeof(VisibleImage)),
            .chat_image_paths = g_ptr_array_new_with_free_func(g_free),
            .hits = g_array_new(false, false, sizeof(Hit)),
            .select_lines = g_array_new(false, false, sizeof(SelectLine)),
            .project = g_filename_display_name(name)};
    g_array_set_clear_func(u.visible_images, clear_visible_image);
    u.gladius_available = gladius_is_available(config);
    studio_init(&u);
    theme_reload(session->path);
    u.canvas.theme = u.saved_theme = theme_load();
    refresh(&u);
    ot_status err = start(&u.canvas);
    if (!err) {
        if (!g_getenv("COLOSSEUM_NO_HOST_CLIPBOARD")) {
#if defined(__APPLE__) || defined(_WIN32)
            u.host_clipboard = ot_clipboard_service_create(u.canvas.ctx, 4, 4, NULL, 0) == 0;
#else
            if (g_getenv("WAYLAND_DISPLAY") || g_getenv("WAYLAND_SOCKET") || g_getenv("DISPLAY")) {
                u.host_clipboard = ot_clipboard_service_create(u.canvas.ctx, 4, 4, NULL, 0) == 0;
            }
#endif
        }
        if (!updater_auto_check_disabled()) {
            update_check_start(&u, false);
        }
        err = loop(&u);
    }
    u.quit = true;
    clipboard_close(&u);
    image_cache_clear(&u);
    stop(&u.canvas);
#ifdef _WIN32
    SetConsoleMode(h_in, orig_in_mode);
    SetConsoleMode(h_out, orig_out_mode);
    SetConsoleCP(orig_in_cp);
    SetConsoleOutputCP(orig_out_cp);
    SetConsoleCtrlHandler(on_win_ctrl, FALSE);
#else
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &original);
#endif
    finish_work(&u);
    finish_title_work(&u);
    model_fetch_close(&u);
    prepare_work_close(&u);
    gladius_info_close(&u);
    update_work_close(&u);
    update_status_clear(&u.update_status);
    agent_free(u.agent);
    g_clear_pointer(&u.gladius_status, gladius_status_free);
    g_clear_pointer(&u.gladius_accounts, g_ptr_array_unref);
    g_free(u.gladius_info_error);
    g_free(u.prepare_status);
    g_clear_pointer(&u.prepare_log, g_ptr_array_unref);
    g_ptr_array_unref(u.events);
    diff_close(&u.diff);
    g_clear_pointer(&u.diff_files, g_ptr_array_unref);
    g_free(u.diff_file);
    g_array_unref(u.hits);
    g_array_unref(u.select_lines);
    g_array_unref(u.visible_images);
    g_hash_table_unref(u.image_cache);
    g_ptr_array_unref(u.chat_image_paths);
    g_array_unref(u.entries);
    g_clear_pointer(&u.rows, g_ptr_array_unref);
    g_clear_pointer(&u.chat_rows, g_ptr_array_unref);
    g_clear_pointer(&u.sidebar_rows, g_ptr_array_unref);
    g_clear_pointer(&u.sessions, g_ptr_array_unref);
    g_clear_pointer(&u.subagents, g_ptr_array_unref);
    g_clear_pointer(&u.viewing_subagent_name, g_free);
    g_clear_pointer(&u.subagent_chat, subagent_chat_view_free);
    g_clear_pointer(&u.fetched_models, g_ptr_array_unref);
    g_clear_pointer(&u.filtered_models, g_ptr_array_unref);
    g_clear_pointer(&u.workspace_files, g_ptr_array_unref);
    g_clear_pointer(&u.mention_matches, g_ptr_array_unref);
    g_ptr_array_unref(u.pasted_chunks);
    g_hash_table_unref(u.expanded_cmds);
    g_clear_pointer(&u.redo_entries, g_ptr_array_unref);
    g_free(u.redo_prompt);
    g_string_free(u.input, true);
    g_string_free(u.custom, true);
    g_string_free(u.model_filter, true);
    for (int i = 0; i < 4; i++) {
        g_string_free(u.connect_fields[i], true);
    }
    g_string_free(u.prov_edit_buf, true);
    studio_free(&u);
    g_free(u.connect_edit_id);
    g_free(u.pending_delete_provider);
    g_free(u.pack_detail_name);
    g_byte_array_unref(u.paste);
    g_free(u.todo);
    g_free(u.plan);
    g_free(u.status);
    g_free(u.live_say);
    g_free(u.live_reasoning);
    g_free(u.model_fetch_error);
    g_free(u.project);
    g_free(u.title);
    g_free(u.notice);
    g_free(u.draft);
    g_free(u.history_draft);
    g_ptr_array_unref(u.history);
    if (err) {
        fprintf(stderr, "OpenTUI error: %d\n", err);
    }
    return err ? 1 : 0;
}
