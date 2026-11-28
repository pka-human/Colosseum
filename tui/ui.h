#pragma once
#include "arena.h"
#include <opentui.h>

enum {
    INK = 0x101b29,
    SLAB = 0x17283a,
    RECESS = 0x20354a,
    EDGE = 0x41566a,
    MUTED = 0x98aab9,
    MARBLE = 0xece7da,
    BRASS = 0xefc589,
    PATINA = 0x98d7d0,
    ROSE = 0xf3a69a
};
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
    GPtrArray *events, *rows;
    char *plan, *todo, *status, *notice, *project;
    int selection, scroll, max_scroll, layout_width, demo_step;
    bool quit, dirty, plan_view, motion, paste_too_large;
    gint64 start, demo_due, flash, palette_opened;
} UI;
typedef struct {
    const char *name, *description;
    bool arg;
} Command;
extern const Command commands[];
int palette(UI *u, int *matches);
void refresh(UI *u);
void submit(UI *u);
void key_event(UI *u, ot_input_event e, const uint8_t *payload);
void demo_tick(UI *u, gint64 now);
void view(UI *u, gint64 now);
void amphitheatre(Canvas *c, int x, int y, int width, int height, double reveal);
void rect(Canvas *c, int x, int y, int w, int h, int color);
void label(Canvas *c, int x, int y, int w, int color, bool bold, const char *text);
int run_tui(Session *session, bool motion);
