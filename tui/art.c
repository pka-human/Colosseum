#include "ui.h"
#include <math.h>
#include <string.h>

// A pen plot in Braille subcells. The back tiers are drawn first; each nearer
// bay masks the masonry behind it. No font or terminal graphics protocol needed.
typedef struct {
    int w, h;
    guint8 *pixels;
    double cx, cy, rx, ry, tier;
} Plate;
typedef struct {
    double x, y;
} Point;
static Point project(Plate *p, double angle, double height, double radius) {
    return (Point){p->cx + p->rx * cos(angle) * radius,
                   p->cy + p->ry * sin(angle) * radius - height * p->tier};
}
static void stroke(Plate *p, Point a, Point b, int ink) {
    int n = (int)ceil(MAX(fabs(b.x - a.x), fabs(b.y - a.y)));
    for (int i = 0; i <= n; i++) {
        double t = n ? (double)i / n : 0;
        int x = (int)round(a.x + (b.x - a.x) * t), y = (int)round(a.y + (b.y - a.y) * t);
        if (x >= 0 && x < p->w && y >= 0 && y < p->h) {
            p->pixels[y * p->w + x] = ink;
        }
    }
}
static void arc(Plate *p, double a, double b, double z, double r, int ink) {
    Point prev = project(p, a, z, r);
    for (int i = 1; i <= 9; i++) {
        Point next = project(p, a + (b - a) * i / 9, z, r);
        stroke(p, prev, next, ink);
        prev = next;
    }
}
static void bay(Plate *p, int index, int tiers, int pen) {
    const double a = index * G_PI / 16, b = (index + 1) * G_PI / 16;
    for (int i = 0; i <= 32; i++) {
        double t = a + (b - a) * i / 32;
        stroke(p, project(p, t, 0, 1), project(p, t, tiers, 1), 0);
    }
    for (int floor = 0; floor < tiers; floor++) {
        arc(p, a, b, floor, 1, pen);
        Point prev = project(p, a + (b - a) * 0.18, floor + 0.08, 1);
        for (int i = 0; i <= 12; i++) {
            double t = G_PI * i / 12;
            Point next =
                project(p, a + (b - a) * (.5 - .32 * cos(t)), floor + .47 + .33 * sin(t), 1);
            stroke(p, prev, next, pen);
            prev = next;
        }
        stroke(p, prev, project(p, a + (b - a) * .82, floor + .08, 1), pen);
        stroke(p, project(p, a, floor, 1), project(p, a, floor + .86, 1), pen == 3 ? 2 : pen);
    }
    arc(p, a, b, tiers, 1, 3);
    arc(p, a, b, tiers, .94, pen);
    stroke(p, project(p, a, tiers, 1), project(p, a, tiers, .94), 3);
}
void amphitheatre(Canvas *c, int x, int y, int width, int height, double reveal) {
    if (width < 12 || height < 4) {
        return;
    }
    Plate p = {.w = width * 2, .h = height * 4};
    p.cx = (p.w - 1) * .5;
    p.rx = p.w * .47;
    p.ry = p.h * .142;
    p.cy = p.h * .81;
    p.tier = p.h * .205;
    p.pixels = g_malloc0_n(p.w, p.h);
    for (int i = 16; i < 32; i++) {
        bay(&p, i, i < 25 ? 3 : (i < 28 ? 2 : 1), 1);
    }
    for (int r = 5; r <= 8; r++) {
        arc(&p, G_PI, 2 * G_PI, .16, r * .1, 1);
    }
    for (int i = 0; i < 16; i++) {
        bay(&p, i, i < 10 ? 1 : (i < 13 ? 2 : 3), 2);
    }
    const int pens[] = {INK, 0x7297ad, 0xbd966a, BRASS};
    const int dots[4][2] = {{1, 8}, {2, 16}, {4, 32}, {64, 128}};
    for (int row = 0; row < height; row++) {
        g_autoptr(GString) run = g_string_new(NULL);
        int start = 0, previous = -1;
        for (int col = 0; col <= width; col++) {
            int bits = 0, pen = 0;
            if (col < width) {
                for (int dy = 0; dy < 4; dy++) {
                    for (int dx = 0; dx < 2; dx++) {
                        int pixel = p.pixels[(row * 4 + dy) * p.w + col * 2 + dx];
                        if (pixel) {
                            bits |= dots[dy][dx];
                            pen = MAX(pen, pixel);
                        }
                    }
                }
            }
            int color = pens[pen];
            double d = (double)col / width - reveal;
            if (pen && reveal < 1.1) {
                if (d > .06) {
                    color = EDGE;
                } else if (d > -.07) {
                    color = MARBLE;
                }
            }
            if (color != previous || col == width) {
                if (run->len && previous != INK) {
                    label(c, x + start, y + row, col - start, previous, false, run->str);
                }
                g_string_truncate(run, 0);
                previous = color;
                start = col;
            }
            g_string_append_unichar(run, 0x2800 + bits);
        }
    }
    g_free(p.pixels);
}
