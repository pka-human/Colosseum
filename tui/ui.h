#pragma once
#include "arena.h"
#include <opentui.h>

enum {
    INK = 0x0f0f0f,
    PANEL = 0x15141b,
    RAISED = 0x201e29,
    BORDER = 0x2d2d2d,
    MUTED = 0x959099,
    TEXT = 0xedecee,
    PURPLE = 0xa277ff,
    MINT = 0x61ffca,
    RED = 0xff6767
};
typedef enum { CHAT, TODO, ACTIVITY, DIFF } Page;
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
    ot_context *ctx;
    ot_handle session, buffer;
    int w, h;
    ot_status error;
} Canvas;
typedef struct {
    Session *session;
    Canvas canvas;
    GString *input;
    GByteArray *paste;
    size_t cursor;
    GPtrArray *events, *rows, *details, *todo_rows;
    GArray *hits;
    char *todo, *status, *notice, *project;
    Page page;
    DiffJob diff;
    TurnWork *work;
    int detail_turn, chat_scroll, done_count, todo_count, todo_width, active_row;
    int selection, scroll, max_scroll, layout_width, demo_step;
    bool quit, dirty, motion, paste_too_large, orbit_visible;
    gint64 start, demo_due, palette_opened;
} UI;
typedef struct {
    const char *name, *description;
    bool arg;
} Command;
extern const Command commands[];
int palette(UI *u, int *matches);
void refresh(UI *u);
void submit(UI *u);
void open_page(UI *u, Page page, int turn);
void diff_start(DiffJob *d, const char *root);
bool diff_tick(DiffJob *d, gint64 now);
void diff_close(DiffJob *d);
void key_event(UI *u, ot_input_event e, const uint8_t *payload);
void demo_tick(UI *u, gint64 now);
void finish_work(UI *u);
void view(UI *u, gint64 now);
void amphitheatre(Canvas *c, int x, int y, int width, int height, double yaw, bool faint);
void rect(Canvas *c, int x, int y, int w, int h, int color);
void label(Canvas *c, int x, int y, int w, int color, bool bold, const char *text);
int run_tui(Session *session, bool motion);
