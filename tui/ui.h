#pragma once
#include "arena.h"
#include <opentui.h>

typedef enum {
    INK,
    PANEL,
    RAISED,
    BORDER,
    MUTED,
    TEXT,
    ACCENT,
    ADDED,
    REMOVED,
    COMMENT,
    KEYWORD,
    FUNCTION,
    STRING,
    NUMBER,
    TYPE,
    HEADING,
    LINK,
    CODE,
    EMPHASIS,
    COLOR_COUNT
} Color;
typedef struct {
    GString *text;
    GByteArray *styles;
} RichText;
RichText *rich_text(const char *text, bool markdown);
void rich_free(RichText *r);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(RichText, rich_free)
typedef struct {
    const char *name;
    int rgb[COLOR_COUNT];
} Theme;
extern const Theme themes[];
extern const int theme_count;
int theme_load(void);
bool theme_save(int index, GError **error);
int blend(int a, int b, double amount);
typedef enum { CHAT, TODO, ACTIVITY, DIFF, SESSIONS, THEMES, ASK } Page;
typedef struct {
    int x, y, w, turn;
    Page page;
} Hit;
typedef struct {
    GPid pid;
    int fd;
    gint64 deadline;
    GString *bytes;
    char *text;
} DiffJob;
typedef struct TurnWork TurnWork;
typedef struct {
    const Event *message;
    const char *status;
    int turn, loaded_through;
    guint first, end;
    char *counts;
    gint64 elapsed_us;
    GPtrArray *details;
} ChatEntry;
typedef struct {
    int x, y, w, h;
} Area;
typedef struct {
    Area area;
    int x1, y1, x2, y2;
    bool pressed, dragged;
} TextSelection;
typedef struct {
    ot_context *ctx;
    ot_handle session, buffer;
    int w, h;
    int theme;
    ot_status error;
} Canvas;
typedef struct {
    Session *session;
    const char *model;
    Canvas canvas;
    GString *input, *custom;
    GByteArray *paste;
    size_t cursor, draft_cursor, custom_cursor;
    GPtrArray *events, *rows, *chat_rows, *sessions, *sidebar_rows;
    GArray *hits, *entries;
    Area chat_area, side_area, modal_area, ask_area;
    Area track;
    Area command_items;
    int command_first, command_pressed;
    int thumb_y, thumb_h, grab_offset;
    bool grabbing;
    TextSelection selected;
    gint64 copied_until;
    const char *copy_message;
    bool host_clipboard, clipboard_serving;
    ot_handle clipboard_op;
    char *clipboard_text, *clipboard_next;
    char *todo, *status, *notice, *project, *draft, *title;
    Page page;
    DiffJob diff;
    TurnWork *work;
    Event *question;
    int option, checked, ask_index, ask_total, reveal_turn;
    gint64 ask_start, reveal_start, closing, demo_start;
    bool animating, editing_answer;
    GPtrArray *history;
    int history_index;
    char *history_draft;
    int conversation, anchor_turn, anchor_y, hover_x, hover_y;
    int chat_scroll, done_count, todo_count, chat_width, sidebar_width, active_task, saved_scroll;
    int picked, saved_theme, pending_delete;
    int selection, scroll, max_scroll, layout_width, demo_step;
    bool quit, dirty, motion, paste_too_large, art_moving, sidebar_moving;
    double art_amount, art_angle, sidebar_amount;
    gint64 art_last, demo_due, palette_opened, title_start;
} UI;
typedef struct {
    const char *name, *description;
    bool arg;
} Command;
extern const Command commands[];
int palette(UI *u, int *matches);
void refresh(UI *u);
void chat_project(UI *u, bool same_conversation);
bool toggle_activity(UI *u, int turn, int screen_y);
void submit(UI *u);
void diff_start(DiffJob *d, const char *root);
bool diff_tick(DiffJob *d, gint64 now);
void diff_close(DiffJob *d);
void key_event(UI *u, ot_input_event e, const uint8_t *payload);
void demo_tick(UI *u, gint64 now);
extern const int demo_step_count;
char *demo_diff(int step);
const char *demo_latest(int step, const char *kind);
GPtrArray *demo_events(int step, bool details);
void finish_work(UI *u);
bool selection_mouse(UI *u, ot_input_event e);
void selection_paint(UI *u);
void clipboard_tick(UI *u);
void clipboard_close(UI *u);
void view(UI *u, gint64 now);
void exit_frame(UI *u, gint64 now);
void amphitheatre(Canvas *c, int x, int y, int width, int height, double amount, double angle);
void rect(Canvas *c, int x, int y, int w, int h, int color);
void rect_rgb(Canvas *c, int x, int y, int w, int h, int rgb);
void label(Canvas *c, int x, int y, int w, int color, bool bold, const char *text);
void label_rgb(Canvas *c, int x, int y, int w, int rgb, bool bold, const char *text);
int run_tui(Session *session, bool motion, const char *model);
