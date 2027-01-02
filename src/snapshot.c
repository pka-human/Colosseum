#include "snapshot.h"
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <windows.h>
#endif

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_BINARY
#define O_BINARY 0
#endif
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif

static bool snap_stat_nofollow(const char *path, gint64 *mtime_out, gint64 *size_out,
                               bool *is_dir_out, bool *is_reg_out, bool *is_link_out);

#define UNDO_MAX_FILE_BYTES (16 * 1024 * 1024)

UndoEntry *undo_entry_new(const char *abs_path, bool existed, const char *backup_path) {
    UndoEntry *e = g_new0(UndoEntry, 1);
    e->abs_path = g_strdup(abs_path);
    e->existed = existed;
    e->backup_path = g_strdup(backup_path);
    return e;
}

void undo_entry_free(gpointer data) {
    UndoEntry *e = data;
    if (!e) {
        return;
    }
    g_free(e->abs_path);
    g_free(e->backup_path);
    g_free(e);
}

static bool copy_file_exact(const char *src, const char *dst) {
    int in_fd = open(src, O_RDONLY | O_CLOEXEC | O_BINARY);
    if (in_fd < 0) {
        return false;
    }
    struct stat st;
    if (fstat(in_fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size > UNDO_MAX_FILE_BYTES) {
        close(in_fd);
        return false;
    }
    g_autofree char *parent = g_path_get_dirname(dst);
    if (g_mkdir_with_parents(parent, 0755) < 0) {
        close(in_fd);
        return false;
    }
    bool dst_is_link = false;
    (void)snap_stat_nofollow(dst, NULL, NULL, NULL, NULL, &dst_is_link);
    if (dst_is_link) {
        unlink(dst);
    }
    int mode = (st.st_mode & 0777) ? (int)(st.st_mode & 0777) : 0644;
    int out_fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC | O_BINARY, mode);
    if (out_fd < 0) {
        close(in_fd);
        return false;
    }
    char buf[16384];
    ssize_t n;
    bool ok = true;
    for (;;) {
        n = read(in_fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            break;
        }
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = write(out_fd, buf + off, (size_t)(n - off));
            if (w < 0 && errno == EINTR) {
                continue;
            }
            if (w <= 0) {
                ok = false;
                break;
            }
            off += w;
        }
        if (!ok) {
            break;
        }
    }
    if (n < 0) {
        ok = false;
    }
    close(in_fd);
    close(out_fd);
    if (!ok) {
        unlink(dst);
    }
    return ok;
}

UndoEntry *undo_capture_file(const char *root_path, int user_turn, const char *abs_path, int seq) {
    if (!root_path || !abs_path || !*abs_path) {
        return NULL;
    }
    gint64 size = 0;
    bool is_reg = false;
    bool is_link = false;
    if (!snap_stat_nofollow(abs_path, NULL, &size, NULL, &is_reg, &is_link)) {
        if (!is_link && errno == ENOENT) {
            return undo_entry_new(abs_path, false, NULL);
        }
        return NULL;
    }
    if (is_link || !is_reg || size > UNDO_MAX_FILE_BYTES) {
        return NULL;
    }
    g_autofree char *ws_hash =
        g_compute_checksum_for_string(G_CHECKSUM_SHA256, root_path ? root_path : ".", -1);
    g_autofree char *ws_tag = g_strndup(ws_hash, 16);
    g_autofree char *turn_dir = g_strdup_printf("turn-%d", MAX(0, user_turn));
    g_autofree char *dir = g_build_filename(g_get_user_state_dir(), "colosseum", "undo", ws_tag,
                                            turn_dir, NULL);
    if (g_mkdir_with_parents(dir, 0700) < 0) {
        return NULL;
    }
    g_autofree char *bak = g_strdup_printf("%s%c%d.bak", dir, G_DIR_SEPARATOR, seq);
    if (!copy_file_exact(abs_path, bak)) {
        return NULL;
    }
    return undo_entry_new(abs_path, true, bak);
}

static void normalize_slashes(char *s) {
    for (char *p = s; p && *p; p++) {
        if (*p == '\\') {
            *p = '/';
        }
    }
}

static void prune_empty_parents_under(const char *root_path, const char *abs_file) {
    if (!root_path || !abs_file) {
        return;
    }
    g_autofree char *root_norm = g_strdup(root_path);
    normalize_slashes(root_norm);
    size_t rlen = strlen(root_norm);
    while (rlen > 1 && root_norm[rlen - 1] == '/') {
        root_norm[--rlen] = '\0';
    }
    g_autofree char *dir = g_path_get_dirname(abs_file);
    normalize_slashes(dir);
    while (dir && *dir && strcmp(dir, "/") != 0 && strcmp(dir, ".") != 0) {
        if (g_str_equal(dir, root_norm)) {
            break;
        }
        // Only prune empty directories strictly inside workspace root (not unrelated system dirs).
        if (strncmp(dir, root_norm, rlen) != 0 || dir[rlen] != '/') {
            break;
        }
        if (strstr(dir, "/.git") || strstr(dir, "/.colosseum")) {
            break;
        }
        if (rmdir(dir) != 0) {
            break;
        }
        char *parent = g_path_get_dirname(dir);
        g_free(dir);
        dir = parent;
    }
}

static char *redo_batch_dir(const char *root_path, int batch) {
    g_autofree char *ws_hash =
        g_compute_checksum_for_string(G_CHECKSUM_SHA256, root_path ? root_path : ".", -1);
    g_autofree char *ws_tag = g_strndup(ws_hash, 16);
    g_autofree char *batch_dir = g_strdup_printf("batch-%d", batch);
    return g_build_filename(g_get_user_state_dir(), "colosseum", "redo", ws_tag, batch_dir, NULL);
}

UndoEntry *undo_capture_redo_file(const char *root_path, int redo_batch, const char *abs_path,
                                  int seq) {
    if (!root_path || !abs_path || !*abs_path || redo_batch <= 0) {
        return NULL;
    }
    gint64 size = 0;
    bool is_reg = false;
    bool is_link = false;
    if (!snap_stat_nofollow(abs_path, NULL, &size, NULL, &is_reg, &is_link)) {
        if (!is_link && errno == ENOENT) {
            return undo_entry_new(abs_path, false, NULL);
        }
        return NULL;
    }
    if (is_link || !is_reg || size > UNDO_MAX_FILE_BYTES) {
        return NULL;
    }
    g_autofree char *dir = redo_batch_dir(root_path, redo_batch);
    if (g_mkdir_with_parents(dir, 0700) < 0) {
        return NULL;
    }
    g_autofree char *bak = g_strdup_printf("%s%c%d.bak", dir, G_DIR_SEPARATOR, seq);
    if (!copy_file_exact(abs_path, bak)) {
        return NULL;
    }
    return undo_entry_new(abs_path, true, bak);
}

bool undo_restore_entries_ex(const char *root_path, GPtrArray *entries, bool preserve_backups,
                             int *files_changed) {
    if (files_changed) {
        *files_changed = 0;
    }
    int changed = 0;
    if (entries) {
        for (guint i = entries->len; i > 0; i--) {
            UndoEntry *e = entries->pdata[i - 1];
            if (!e || !e->abs_path || !*e->abs_path) {
                continue;
            }
            if (e->existed) {
                if (e->backup_path && copy_file_exact(e->backup_path, e->abs_path)) {
                    if (!preserve_backups) {
                        unlink(e->backup_path);
                    }
                    changed++;
                }
            } else {
                if (unlink(e->abs_path) == 0) {
                    prune_empty_parents_under(root_path, e->abs_path);
                    changed++;
                }
            }
        }
    }
    if (files_changed) {
        *files_changed = changed;
    }
    return true;
}

void undo_redo_cleanup_batch(const char *root_path, int redo_batch) {
    if (redo_batch <= 0) {
        return;
    }
    g_autofree char *dir = redo_batch_dir(root_path, redo_batch);
    GDir *d = g_dir_open(dir, 0, NULL);
    if (d) {
        const char *name = NULL;
        while ((name = g_dir_read_name(d)) != NULL) {
            g_autofree char *f = g_build_filename(dir, name, NULL);
            g_remove(f);
        }
        g_dir_close(d);
    }
    g_remove(dir);
    g_autofree char *ws_dir = g_path_get_dirname(dir);
    if (ws_dir) {
        rmdir(ws_dir);
    }
}

bool undo_restore_entries(const char *root_path, GPtrArray *entries, GPtrArray **redo_out,
                          int *files_changed) {
    if (files_changed) {
        *files_changed = 0;
    }
    GPtrArray *redo = redo_out ? g_ptr_array_new_with_free_func(undo_entry_free) : NULL;
    int changed = 0;
    int redo_seq = 0;

    if (entries) {
        for (guint i = entries->len; i > 0; i--) {
            UndoEntry *e = entries->pdata[i - 1];
            if (!e || !e->abs_path || !*e->abs_path) {
                continue;
            }
            // Capture current post-turn state for /redo under redo/ (never colliding with undo/turn-0/).
            if (redo) {
                g_autofree char *rdir = redo_batch_dir(root_path, 0);
                UndoEntry *re = NULL;
                gint64 rsize = 0;
                bool ris_reg = false;
                bool ris_link = false;
                errno = 0;
                bool rstat_ok =
                    snap_stat_nofollow(e->abs_path, NULL, &rsize, NULL, &ris_reg, &ris_link);
                if (!rstat_ok) {
                    if (!ris_link && errno == ENOENT) {
                        re = undo_entry_new(e->abs_path, false, NULL);
                    }
                } else if (!ris_link && ris_reg && rsize <= UNDO_MAX_FILE_BYTES &&
                           g_mkdir_with_parents(rdir, 0700) >= 0) {
                    g_autofree char *rbak =
                        g_strdup_printf("%s%c%d.bak", rdir, G_DIR_SEPARATOR, ++redo_seq);
                    if (copy_file_exact(e->abs_path, rbak)) {
                        re = undo_entry_new(e->abs_path, true, rbak);
                    }
                }
                if (re) {
                    g_ptr_array_add(redo, re);
                }
            }
            if (e->existed) {
                if (e->backup_path && copy_file_exact(e->backup_path, e->abs_path)) {
                    unlink(e->backup_path);
                    changed++;
                }
            } else {
                if (unlink(e->abs_path) == 0) {
                    prune_empty_parents_under(root_path, e->abs_path);
                    changed++;
                }
            }
        }
    }
    if (redo_out) {
        *redo_out = redo;
    }
    if (files_changed) {
        *files_changed = changed;
    }
    return true;
}

typedef struct {
    char *path;
    gint64 mtime;
    gint64 size;
    bool deleted;
} SnapFile;

static void snap_file_free(gpointer data) {
    SnapFile *sf = data;
    if (!sf) {
        return;
    }
    g_free(sf->path);
    g_free(sf);
}

static int cmp_snap_file_oldest(gconstpointer a, gconstpointer b) {
    const SnapFile *sa = *(const SnapFile *const *)a;
    const SnapFile *sb = *(const SnapFile *const *)b;
    if (sa->mtime != sb->mtime) {
        return sa->mtime < sb->mtime ? -1 : 1;
    }
    return strcmp(sa->path ? sa->path : "", sb->path ? sb->path : "");
}

static bool snap_stat_nofollow(const char *path, gint64 *mtime_out, gint64 *size_out,
                               bool *is_dir_out, bool *is_reg_out, bool *is_link_out) {
    if (mtime_out) {
        *mtime_out = 0;
    }
    if (size_out) {
        *size_out = 0;
    }
    if (is_dir_out) {
        *is_dir_out = false;
    }
    if (is_reg_out) {
        *is_reg_out = false;
    }
    if (is_link_out) {
        *is_link_out = false;
    }
#ifdef _WIN32
    bool link = false;
    g_autofree gunichar2 *wpath = g_utf8_to_utf16(path, -1, NULL, NULL, NULL);
    if (wpath) {
        DWORD attr = GetFileAttributesW((LPCWSTR)wpath);
        if (attr == INVALID_FILE_ATTRIBUTES) {
            return false;
        }
        link = (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    }
    if (is_link_out) {
        *is_link_out = link;
    }
    GStatBuf st;
    if (g_stat(path, &st) != 0) {
        return false;
    }
    if (mtime_out) {
        *mtime_out = (gint64)st.st_mtime;
    }
    if (size_out) {
        *size_out = (gint64)st.st_size;
    }
    if (is_dir_out) {
        *is_dir_out = !link && S_ISDIR(st.st_mode);
    }
    if (is_reg_out) {
        *is_reg_out = !link && S_ISREG(st.st_mode);
    }
    return true;
#else
    struct stat st;
    if (lstat(path, &st) != 0) {
        return false;
    }
    bool link = S_ISLNK(st.st_mode);
    if (is_link_out) {
        *is_link_out = link;
    }
    if (mtime_out) {
        *mtime_out = (gint64)st.st_mtime;
    }
    if (size_out) {
        *size_out = (gint64)st.st_size;
    }
    if (is_dir_out) {
        *is_dir_out = !link && S_ISDIR(st.st_mode);
    }
    if (is_reg_out) {
        *is_reg_out = !link && S_ISREG(st.st_mode);
    }
    return true;
#endif
}

static void snap_collect_bak_files(const char *dir, GPtrArray *out, int depth) {
    bool is_dir = false;
    bool is_link = false;
    if (!snap_stat_nofollow(dir, NULL, NULL, &is_dir, NULL, &is_link) || !is_dir || is_link ||
        depth >= 6) {
        return;
    }
    GDir *d = g_dir_open(dir, 0, NULL);
    if (!d) {
        return;
    }
    const char *name;
    while ((name = g_dir_read_name(d)) != NULL) {
        g_autofree char *child = g_build_filename(dir, name, NULL);
        gint64 mtime = 0;
        gint64 size = 0;
        bool cis_dir = false;
        bool cis_reg = false;
        bool cis_link = false;
        if (!snap_stat_nofollow(child, &mtime, &size, &cis_dir, &cis_reg, &cis_link)) {
            continue;
        }
        if (cis_link) {
            continue;
        }
        if (cis_dir) {
            snap_collect_bak_files(child, out, depth + 1);
        } else if (cis_reg && g_str_has_suffix(name, ".bak")) {
            SnapFile *sf = g_new0(SnapFile, 1);
            sf->path = g_steal_pointer(&child);
            sf->mtime = mtime;
            sf->size = size > 0 ? size : 0;
            g_ptr_array_add(out, sf);
        }
    }
    g_dir_close(d);
}

static void snap_prune_empty_dirs(const char *dir, int depth, bool remove_self) {
    bool is_dir = false;
    bool is_link = false;
    if (!snap_stat_nofollow(dir, NULL, NULL, &is_dir, NULL, &is_link) || !is_dir || is_link ||
        depth >= 6) {
        return;
    }
    GDir *d = g_dir_open(dir, 0, NULL);
    if (!d) {
        return;
    }
    g_autoptr(GPtrArray) subdirs = g_ptr_array_new_with_free_func(g_free);
    const char *name;
    while ((name = g_dir_read_name(d)) != NULL) {
        g_autofree char *child = g_build_filename(dir, name, NULL);
        bool cis_dir = false;
        bool cis_link = false;
        if (snap_stat_nofollow(child, NULL, NULL, &cis_dir, NULL, &cis_link) && cis_dir &&
            !cis_link) {
            g_ptr_array_add(subdirs, g_steal_pointer(&child));
        }
    }
    g_dir_close(d);

    for (guint i = 0; i < subdirs->len; i++) {
        snap_prune_empty_dirs(subdirs->pdata[i], depth + 1, true);
    }
    if (remove_self) {
        (void)g_rmdir(dir);
    }
}

int undo_cleanup_stale_in_dir(const char *colosseum_state_dir, gint64 max_age_sec,
                              gint64 max_bytes) {
    if (!colosseum_state_dir || !*colosseum_state_dir || (max_age_sec <= 0 && max_bytes <= 0)) {
        return 0;
    }
    static const char *const subdirs[] = {"undo", "redo"};
    g_autoptr(GPtrArray) files = g_ptr_array_new_with_free_func(snap_file_free);
    for (size_t i = 0; i < G_N_ELEMENTS(subdirs); i++) {
        g_autofree char *sub = g_build_filename(colosseum_state_dir, subdirs[i], NULL);
        snap_collect_bak_files(sub, files, 0);
    }

    int removed = 0;
    gint64 now = (gint64)time(NULL);
    if (max_age_sec > 0) {
        gint64 cutoff = now - max_age_sec;
        for (guint i = 0; i < files->len; i++) {
            SnapFile *sf = files->pdata[i];
            if (sf->mtime > 0 && sf->mtime <= cutoff && g_unlink(sf->path) == 0) {
                sf->deleted = true;
                removed++;
            }
        }
    }

    if (max_bytes > 0) {
        gint64 total_bytes = 0;
        for (guint i = 0; i < files->len; i++) {
            SnapFile *sf = files->pdata[i];
            if (!sf->deleted) {
                total_bytes += sf->size;
            }
        }
        if (total_bytes > max_bytes) {
            g_ptr_array_sort(files, cmp_snap_file_oldest);
            for (guint i = 0; i < files->len && total_bytes > max_bytes; i++) {
                SnapFile *sf = files->pdata[i];
                if (sf->deleted) {
                    continue;
                }
                if (g_unlink(sf->path) == 0) {
                    sf->deleted = true;
                    total_bytes -= sf->size;
                    removed++;
                }
            }
        }
    }

    for (size_t i = 0; i < G_N_ELEMENTS(subdirs); i++) {
        g_autofree char *sub = g_build_filename(colosseum_state_dir, subdirs[i], NULL);
        snap_prune_empty_dirs(sub, 0, false);
    }
    return removed;
}

static gint64 snap_env_int64(const char *name, gint64 default_val) {
    const char *env = g_getenv(name);
    if (env && *env) {
        char *end = NULL;
        gint64 parsed = g_ascii_strtoll(env, &end, 10);
        if (end != env && *end == '\0') {
            return parsed;
        }
    }
    return default_val;
}

void undo_cleanup_stale(void) {
    gint64 days = snap_env_int64("COLOSSEUM_UNDO_MAX_AGE_DAYS", 30);
    gint64 mb = snap_env_int64("COLOSSEUM_UNDO_MAX_MB", 512);
    gint64 max_age_sec = days > 0 ? days * 86400 : 0;
    gint64 max_bytes = mb > 0 ? mb * 1024 * 1024 : 0;
    if (max_age_sec <= 0 && max_bytes <= 0) {
        return;
    }
    g_autofree char *state_dir = g_build_filename(g_get_user_state_dir(), "colosseum", NULL);
    (void)undo_cleanup_stale_in_dir(state_dir, max_age_sec, max_bytes);
}
