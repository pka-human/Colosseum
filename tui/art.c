#include "ui.h"
#include <math.h>
#include <stdlib.h>

// A pen plot in Braille subcells. The back tiers are drawn first; each nearer
// bay masks the masonry behind it. No font or terminal graphics protocol needed.
typedef struct {
    int w, h;
    guint8 *pixels;
    double cx, cy, rx, ry, tier, cosine, sine;
} Plate;
typedef struct {
    double x, y;
} Point;
static Point project(Plate *p, double angle, double height, double radius) {
    double x = cos(angle) * radius, z = .78 * sin(angle) * radius;
    return (Point){p->cx + p->rx * (x * p->cosine - z * p->sine),
                   p->cy + p->ry * (x * p->sine + z * p->cosine) - height * p->tier};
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
static int bay_tiers(int index) {
    int n = ((index % 32) + 32) % 32;
    return n < 10 || n >= 28 ? 1 : (n < 13 || n >= 25 ? 2 : 3);
}
static void column(Plate *p, double angle, int tiers, int pen) {
    for (int floor = 0; floor < tiers; floor++) {
        stroke(p, project(p, angle, floor, 1), project(p, angle, floor + .86, 1),
               pen == 3 ? 2 : pen);
    }
    stroke(p, project(p, angle, tiers, 1), project(p, angle, tiers, .94), 3);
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
    }
    arc(p, a, b, tiers, 1, 3);
    arc(p, a, b, tiers, .94, pen);
    // Draw both vertical boundaries: whichever bay is painted later restores
    // the shared pillar, keeping them visible on every side while rotating.
    int edge_left = MAX(tiers, bay_tiers(index - 1));
    int edge_right = MAX(tiers, bay_tiers(index + 1));
    column(p, a, edge_left, pen);
    column(p, b, edge_right, pen);
}
typedef struct {
    int index;
    double depth;
} Bay;
static int depth_order(const void *a, const void *b) {
    const Bay *left = a, *right = b;
    return (left->depth > right->depth) - (left->depth < right->depth);
}
void amphitheatre(Canvas *c, int x, int y, int width, int height, double amount, double angle) {
    if (width < 12 || height < 4) {
        return;
    }
    double ease = amount * amount * (3 - 2 * amount);
    double yaw = .18 + angle - .28 * (1 - ease);
    // Account for real terminal cell aspect ratio (standard 1:2 cell => square Braille subcells).
    double sub_y_scale = 1.0;
    if (c->px_w > 0 && c->px_h > 0 && c->w > 0 && c->h > 0) {
        double cw = (double)c->px_w / (double)c->w;
        double ch = (double)c->px_h / (double)c->h;
        if (cw > 0.1 && ch > 0.1) {
            sub_y_scale = CLAMP(ch / (2.0 * cw), 0.75, 1.35);
        }
    }
    Plate p = {.w = width * 2, .h = height * 4, .cosine = cos(yaw), .sine = sin(yaw)};
    // Uniform aspect-preserving fit: lock rx : ry : tier identically across all window sizes.
    double k_ry = 0.16919 / sub_y_scale;
    double k_tier = 0.24426 / sub_y_scale;
    double max_r_x = (p.w - 2.0) * 0.5;
    double max_r_y = (p.h - 2.0) / (2.0 * k_ry + 3.0 * k_tier);
    double r = 0.96 * MIN(max_r_x, max_r_y);
    p.cx = (p.w - 1) * .5;
    p.rx = r;
    p.ry = r * k_ry;
    p.tier = r * k_tier;
    p.cy = (p.h - 1) * .5 + 1.5 * p.tier;
    p.pixels = g_malloc0_n(p.w, p.h);
    Bay bays[32];
    for (int i = 0; i < 32; i++) {
        double a = (i + .5) * G_PI / 16.;
        bays[i] = (Bay){i, cos(a) * p.sine + .78 * sin(a) * p.cosine};
    }
    qsort(bays, 32, sizeof *bays, depth_order);
    for (int r = 5; r <= 8; r++) {
        arc(&p, 0, G_PI, .16, r * .1, 1);
        arc(&p, G_PI, 2 * G_PI, .16, r * .1, 1);
    }
    for (int i = 0; i < 32; i++) {
        int n = bays[i].index;
        bay(&p, n, bay_tiers(n), bays[i].depth < 0 ? 1 : 2);
    }
    const int *rgb = theme_get(c->theme)->rgb;
    const int stone[] = {0x28242f, 0x372f43, 0x493d59};
    int pens[] = {rgb[INK], 0, 0, 0};
    for (int i = 0; i < 3; i++) {
        int shade = c->theme == 0 ? stone[i] : blend(rgb[INK], rgb[ACCENT], .16 + .12 * i);
        pens[i + 1] = blend(rgb[INK], shade, ease);
    }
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
            if (color != previous || col == width) {
                if (run->len && previous != rgb[INK]) {
                    label_rgb(c, x + start, y + row, col - start, previous, false, run->str);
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
