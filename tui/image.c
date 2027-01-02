#include "ui.h"
#include <glib/gstdio.h>
#include <math.h>
#include <string.h>
#include <sys/stat.h>

#define MAX_IMAGE_FILE_BYTES (16 * 1024 * 1024)
#define MAX_THUMB_W 480u
#define MAX_THUMB_H 300u
#define MAX_LIVE_IMAGES 4u

static void destroy_entry(ot_context *ctx, ImageCacheEntry *e) {
    if (!e) {
        return;
    }
    if (ctx && e->handle.context_id) {
        ot_image_destroy(ctx, &e->handle);
        e->handle = (ot_handle){0};
    }
    g_free(e->path);
    g_free(e);
}

void image_cache_clear(UI *u) {
    if (!u || !u->image_cache) {
        return;
    }
    GHashTableIter it;
    gpointer k, v;
    g_hash_table_iter_init(&it, u->image_cache);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        destroy_entry(u->canvas.ctx, v);
        g_hash_table_iter_steal(&it);
        g_free(k);
    }
}

void image_cache_prune(UI *u) {
    if (!u || !u->image_cache) {
        return;
    }
    // Mark every path visible on the current frame.
    if (u->visible_images) {
        for (guint i = 0; i < u->visible_images->len; i++) {
            VisibleImage *vi = &g_array_index(u->visible_images, VisibleImage, i);
            ImageCacheEntry *e = g_hash_table_lookup(u->image_cache, vi->path);
            if (e) {
                e->seen_frame = u->frame_seq;
            }
        }
    }
    // Immediately destroy and release every cached image that is no longer visible!
    GHashTableIter it;
    gpointer k, v;
    g_hash_table_iter_init(&it, u->image_cache);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        ImageCacheEntry *e = v;
        if (e->seen_frame != u->frame_seq) {
            destroy_entry(u->canvas.ctx, e);
            g_hash_table_iter_steal(&it);
            g_free(k);
        }
    }
}

static char *resolve_image_path(const UI *u, const char *raw) {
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

static ImageCacheEntry *get_or_load_image(UI *u, const char *raw_path) {
    if (!u || !u->image_cache || !u->canvas.ctx || !raw_path || !*raw_path) {
        return NULL;
    }
    ImageCacheEntry *e = g_hash_table_lookup(u->image_cache, raw_path);
    if (e) {
        e->seen_frame = u->frame_seq;
        return e;
    }
    // Cap concurrent live thumbnails strictly to keep memory footprint tiny.
    if (g_hash_table_size(u->image_cache) >= MAX_LIVE_IMAGES) {
        image_cache_prune(u);
        if (g_hash_table_size(u->image_cache) >= MAX_LIVE_IMAGES) {
            return NULL;
        }
    }

    e = g_new0(ImageCacheEntry, 1);
    e->path = g_strdup(raw_path);
    e->seen_frame = u->frame_seq;

    g_autofree char *abs = resolve_image_path(u, raw_path);
    g_autofree char *bytes = NULL;
    gsize len = 0;
    GStatBuf st;
    if (!abs || g_stat(abs, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        st.st_size > MAX_IMAGE_FILE_BYTES ||
        !g_file_get_contents(abs, &bytes, &len, NULL) || len == 0 ||
        len > MAX_IMAGE_FILE_BYTES) {
        e->failed = true;
        g_hash_table_insert(u->image_cache, g_strdup(raw_path), e);
        return e;
    }

    ot_context *ctx = u->canvas.ctx;
    ot_handle raw_handle = {0};
    if (ot_image_decode(ctx, (const uint8_t *)bytes, (uint64_t)len, &raw_handle) != OT_OK) {
        e->failed = true;
        g_hash_table_insert(u->image_cache, g_strdup(raw_path), e);
        return e;
    }

    ot_image_info info = {0};
    if (ot_image_get_info(ctx, &raw_handle, &info) != OT_OK || info.width == 0 ||
        info.height == 0) {
        ot_image_destroy(ctx, &raw_handle);
        e->failed = true;
        g_hash_table_insert(u->image_cache, g_strdup(raw_path), e);
        return e;
    }
    e->orig_w = info.width;
    e->orig_h = info.height;

    // Downscale immediately to a small thumbnail and destroy the full-res original right away!
    double sx = info.width > MAX_THUMB_W ? (double)MAX_THUMB_W / (double)info.width : 1.0;
    double sy = info.height > MAX_THUMB_H ? (double)MAX_THUMB_H / (double)info.height : 1.0;
    double scale = MIN(sx, sy);
    uint32_t tw = MAX(2u, (uint32_t)lround(info.width * scale));
    uint32_t th = MAX(2u, (uint32_t)lround(info.height * scale));

    if (tw < info.width || th < info.height) {
        ot_handle thumb = {0};
        if (ot_image_resize(ctx, &raw_handle, tw, th, OT_IMAGE_FILTER_AREA, &thumb) == OT_OK) {
            ot_image_destroy(ctx, &raw_handle);
            e->handle = thumb;
            e->thumb_w = tw;
            e->thumb_h = th;
        } else {
            e->handle = raw_handle;
            e->thumb_w = info.width;
            e->thumb_h = info.height;
        }
    } else {
        e->handle = raw_handle;
        e->thumb_w = info.width;
        e->thumb_h = info.height;
    }

    g_hash_table_insert(u->image_cache, g_strdup(raw_path), e);
    return e;
}

bool image_draw_visible(UI *u, const ot_scene_frame_request *frame) {
    if (!u || !u->visible_images || !u->visible_images->len || !u->canvas.ctx) {
        return false;
    }
    Canvas *c = &u->canvas;
    bool any_drawn = false;
    for (guint i = 0; i < u->visible_images->len; i++) {
        VisibleImage *vi = &g_array_index(u->visible_images, VisibleImage, i);
        if (vi->w <= 0 || vi->h <= 0 || vi->total_rows <= 0) {
            continue;
        }
        ImageCacheEntry *e = get_or_load_image(u, vi->path);
        if (!e || e->failed || !e->handle.context_id || e->thumb_w == 0 || e->thumb_h == 0) {
            continue;
        }
        // Fit thumbnail width cleanly to aspect ratio (assuming ~1:2 cell width:height unless
        // terminal pixel dimensions are known).
        double cell_aspect = 2.0;
        if (c->px_w > 0 && c->px_h > 0 && c->w > 0 && c->h > 0) {
            double cw = (double)c->px_w / (double)c->w;
            double ch = (double)c->px_h / (double)c->h;
            if (cw > 0.1 && ch > 0.1) {
                cell_aspect = ch / cw;
            }
        }
        double img_ratio = (double)e->thumb_w / (double)e->thumb_h;
        int full_w = CLAMP((int)lround((double)vi->total_rows * cell_aspect * img_ratio), 4, vi->w);

        ot_image_draw_options opts = {
            .struct_size = sizeof opts,
            .abi_version = OT_CONTEXT_ABI_VERSION,
            .protocol = OT_IMAGE_PROTOCOL_AUTO,
            .x = vi->x,
            .y = vi->y,
            .width = (uint32_t)full_w,
            .height = (uint32_t)vi->h,
        };
        // Smooth vertical cropping when image is partially scrolled off the top or bottom edge!
        if (vi->vis_top > 0 || vi->vis_bot < vi->total_rows - 1) {
            uint32_t sy = (uint32_t)((vi->vis_top * (int)e->thumb_h) / vi->total_rows);
            uint32_t sh = (uint32_t)MAX(
                1, ((vi->vis_bot - vi->vis_top + 1) * (int)e->thumb_h) / vi->total_rows);
            if (sy >= e->thumb_h) {
                sy = e->thumb_h - 1;
            }
            if (sy + sh > e->thumb_h) {
                sh = e->thumb_h - sy;
            }
            opts.flags = OT_IMAGE_DRAW_SOURCE_WIDTH | OT_IMAGE_DRAW_SOURCE_HEIGHT;
            opts.source_x = 0;
            opts.source_y = sy;
            opts.source_width = e->thumb_w;
            opts.source_height = MAX(1u, sh);
        }
        uint32_t drawn = 0;
        if (ot_buffer_draw_image(c->ctx, &c->session, frame, &e->handle, &opts, &drawn) == OT_OK &&
            drawn) {
            any_drawn = true;
        }
    }
    return any_drawn;
}
