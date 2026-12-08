#pragma once
#include "agent.h"
#include "arena.h"
#include "config.h"
#include "llm.h"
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

typedef enum {
    CHAT,
    TODO,
    ACTIVITY,
    DIFF,
    SESSIONS,
    THEMES,
    ASK,
    CONNECT,
    MODELS,
    EFFORT
} Page;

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
typedef struct ModelFetchJob ModelFetchJob;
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
    ColoConfig *config;
    Agent *agent;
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
    char *live_say, *live_reasoning;
    Page page;
    DiffJob diff;
    TurnWork *work;
    bool waiting_ask;
    // /connect modal state
    GString *connect_fields[3]; // 0: base_url, 1: api_key, 2: model
    size_t connect_cursor[3];
    int connect_focus;
    // /model modal state
    GString *model_filter;
    size_t model_filter_cursor;
    GPtrArray *fetched_models;  // LlmModelInfo*
    GPtrArray *filtered_models; // char* (ids shown in modal)
    ModelFetchJob *model_fetch;
    char *model_fetch_error;
    // Question dock
    Event *question;
    int option, checked, ask_index, ask_total, reveal_turn;
    gint64 ask_start, reveal_start, closing;
    gint64 last_type, modal_opened, notice_opened, say_start, anim_last;
    int say_turn;
    double composer_lines, todo_progress;
    bool animating, editing_answer;
    GPtrArray *history;
    int history_index;
    char *history_draft;
    int conversation, anchor_turn, anchor_y, hover_x, hover_y;
    int chat_scroll, done_count, todo_count, chat_width, sidebar_width, active_task;
    int picked, saved_theme, pending_delete;
    int selection, scroll, max_scroll, layout_width;
    bool quit, dirty, motion, paste_too_large, art_moving, sidebar_moving;
    double art_amount, art_angle, sidebar_amount;
    gint64 art_last, palette_opened, title_start;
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
void work_tick(UI *u, gint64 now);
void finish_work(UI *u);
void model_fetch_close(UI *u);
void rebuild_filtered_models(UI *u);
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
int run_tui(Session *session, ColoConfig *config, ProtocolProfile *profile, bool motion);
