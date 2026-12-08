#include "tools.h"
#include <curl/curl.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
    char *sha256;
    int step;
} ReadCacheEntry;

typedef struct {
    char *name;
    pid_t pid;
    char *log_path;
    size_t read_offset;
    bool exited;
    int exit_code;
} BgJob;

static void read_cache_free(gpointer data) {
    ReadCacheEntry *e = data;
    g_free(e->sha256);
    g_free(e);
}

static void bg_job_kill_locked(BgJob *j) {
    if (!j || j->exited || j->pid <= 0) {
        return;
    }
    kill(-j->pid, SIGTERM);
    for (int i = 0; i < 10; i++) {
        int st = 0;
        pid_t r = waitpid(j->pid, &st, WNOHANG);
        if (r == j->pid) {
            j->exited = true;
            j->exit_code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
            return;
        }
        g_usleep(20000);
    }
    kill(-j->pid, SIGKILL);
    int st = 0;
    while (waitpid(j->pid, &st, 0) < 0 && errno == EINTR) {
    }
    j->exited = true;
    j->exit_code = -1;
}

static void bg_job_free(gpointer data) {
    BgJob *j = data;
    bg_job_kill_locked(j);
    g_free(j->name);
    g_free(j->log_path);
    g_free(j);
}

void tool_image_free(gpointer data) {
    ToolImage *img = data;
    if (!img) {
        return;
    }
    g_free(img->url);
    g_free(img->detail);
    g_free(img);
}

ToolContext *tool_context_new(int root_fd, const char *root_path) {
    ToolContext *tc = g_new0(ToolContext, 1);
    tc->root_fd = root_fd;
    tc->root_path = g_strdup(root_path ? root_path : ".");
    tc->read_hashes = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    tc->read_ranges = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, read_cache_free);
    tc->bg_jobs = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, bg_job_free);
    tc->pending_images = g_ptr_array_new_with_free_func(tool_image_free);
    return tc;
}

void tool_context_free(ToolContext *tc) {
    if (!tc) {
        return;
    }
    g_hash_table_unref(tc->bg_jobs);
    g_hash_table_unref(tc->read_hashes);
    g_hash_table_unref(tc->read_ranges);
    g_ptr_array_unref(tc->pending_images);
    g_free(tc->root_path);
    g_free(tc);
}

void tool_context_reset_epoch(ToolContext *tc) {
    if (!tc) {
        return;
    }
    g_hash_table_remove_all(tc->read_hashes);
    g_hash_table_remove_all(tc->read_ranges);
}

void tool_context_set_cancel(ToolContext *tc, volatile gint *cancel_flag) {
    if (tc) {
        tc->cancel_flag = cancel_flag;
    }
}

GPtrArray *tool_context_take_images(ToolContext *tc) {
    if (!tc || !tc->pending_images->len) {
        return NULL;
    }
    GPtrArray *out = tc->pending_images;
    tc->pending_images = g_ptr_array_new_with_free_func(tool_image_free);
    return out;
}

static bool is_cancelled(const ToolContext *tc) {
    return tc && tc->cancel_flag && g_atomic_int_get(tc->cancel_flag) != 0;
}

GPtrArray *tools_tokenize(const char *header) {
    GPtrArray *toks = g_ptr_array_new_with_free_func(g_free);
    if (!header) {
        return toks;
    }
    const char *p = header;
    while (*p) {
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (!*p) {
            break;
        }
        GString *tok = g_string_new(NULL);
        bool in_quote = false;
        while (*p && (in_quote || (*p != ' ' && *p != '\t'))) {
            if (*p == '"') {
                in_quote = !in_quote;
                p++;
            } else if (in_quote && *p == '\\' && (p[1] == '"' || p[1] == '\\')) {
                g_string_append_c(tok, p[1]);
                p += 2;
            } else {
                g_string_append_c(tok, *p++);
            }
        }
        g_ptr_array_add(toks, g_string_free(tok, false));
    }
    return toks;
}

char *tools_escape_sigils(const char *text) {
    if (!text || !*text) {
        return g_strdup("");
    }
    GString *out = g_string_sized_new(strlen(text) + 16);
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        const char *bare = p;
        while ((size_t)(bare - p) < len && *bare == '\\') {
            bare++;
        }
        bool esc = false;
        size_t rem = len - (size_t)(bare - p);
        if (rem >= 2 && !memcmp(bare, "§", 2)) {
            esc = true;
        } else if (rem >= 2 && *bare == '&' && g_ascii_isalpha(bare[1])) {
            esc = true;
        }
        if (esc) {
            g_string_append_c(out, '\\');
        }
        g_string_append_len(out, p, (gssize)len);
        if (nl) {
            g_string_append_c(out, '\n');
            p = nl + 1;
        } else {
            break;
        }
    }
    return g_string_free(out, false);
}

static bool hidden_name(const char *part) {
    return !strcmp(part, ".git") || !strcmp(part, ".env") || g_str_has_prefix(part, ".env.");
}

static bool allowed_colosseum_read(const char *sub) {
    return !strcmp(sub, "tmp") || !strcmp(sub, "sketchpad") || !strcmp(sub, "out") ||
           !strcmp(sub, "run") || !strcmp(sub, "skills");
}

static bool allowed_colosseum_write(const char *sub) {
    return !strcmp(sub, "tmp") || !strcmp(sub, "sketchpad");
}

// Normalize and validate a workspace-relative path. Returns canonical relative path or NULL.
static char *validate_rel_path(const ToolContext *tc, const char *raw, bool for_write,
                               bool allow_dot, char **abs_out) {
    if (!raw || !*raw || *raw == '/') {
        return NULL;
    }
    g_auto(GStrv) parts = g_strsplit(raw, "/", -1);
    g_autoptr(GPtrArray) clean = g_ptr_array_new();
    for (int i = 0; parts[i]; i++) {
        if (!*parts[i] || !strcmp(parts[i], ".")) {
            continue;
        }
        if (!strcmp(parts[i], "..")) {
            return NULL;
        }
        g_ptr_array_add(clean, parts[i]);
    }
    if (clean->len == 0) {
        if (!allow_dot || for_write) {
            return NULL;
        }
        if (abs_out) {
            *abs_out = g_strdup(tc->root_path);
        }
        return g_strdup(".");
    }
    for (guint i = 0; i < clean->len; i++) {
        const char *part = clean->pdata[i];
        if (!strcmp(part, ".colosseum")) {
            if (i != 0 || clean->len < 2) {
                return NULL;
            }
            const char *sub = clean->pdata[1];
            if (for_write ? !allowed_colosseum_write(sub) : !allowed_colosseum_read(sub)) {
                return NULL;
            }
            continue;
        }
        if (hidden_name(part)) {
            return NULL;
        }
    }
    GString *rel = g_string_new(NULL);
    for (guint i = 0; i < clean->len; i++) {
        if (i) {
            g_string_append_c(rel, '/');
        }
        g_string_append(rel, (const char *)clean->pdata[i]);
    }
    // Check symlink containment for existing prefixes.
    g_autofree char *full = g_build_filename(tc->root_path, rel->str, NULL);
    struct stat st;
    if (lstat(full, &st) == 0) {
        if (S_ISLNK(st.st_mode)) {
            g_string_free(rel, true);
            return NULL;
        }
        char *resolved = realpath(full, NULL);
        if (!resolved) {
            g_string_free(rel, true);
            return NULL;
        }
        size_t rlen = strlen(tc->root_path);
        bool inside = !strncmp(resolved, tc->root_path, rlen) &&
                      (resolved[rlen] == '\0' || resolved[rlen] == '/');
        free(resolved);
        if (!inside) {
            g_string_free(rel, true);
            return NULL;
        }
    }
    if (abs_out) {
        *abs_out = g_steal_pointer(&full);
    }
    return g_string_free(rel, false);
}

static char *sha256_file(const char *abs_path) {
    g_autofree char *data = NULL;
    gsize len = 0;
    if (!g_file_get_contents(abs_path, &data, &len, NULL)) {
        return NULL;
    }
    return g_compute_checksum_for_data(G_CHECKSUM_SHA256, (const guchar *)data, len);
}

static void invalidate_ranges_for(ToolContext *tc, const char *rel_path) {
    GHashTableIter it;
    gpointer k, v;
    g_autofree char *prefix = g_strconcat(rel_path, ":", NULL);
    g_hash_table_iter_init(&it, tc->read_ranges);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        if (g_str_has_prefix((const char *)k, prefix)) {
            g_hash_table_iter_remove(&it);
        }
    }
}

static char *do_read(ToolContext *tc, const char *arg, const char **kind) {
    g_autofree char *path = g_strdup(arg ? arg : "");
    unsigned long first = 1, last = 0;
    char *colon = strrchr(path, ':');
    if (colon && g_ascii_isdigit(colon[1])) {
        char *dash = NULL, *end = NULL;
        unsigned long n = strtoul(colon + 1, &dash, 10);
        if (*dash == '-' && g_ascii_isdigit(dash[1])) {
            unsigned long m = strtoul(dash + 1, &end, 10);
            if (!*end && n >= 1 && m >= n) {
                *colon = '\0';
                first = n;
                last = m;
            }
        }
    }
    g_autofree char *abs = NULL;
    g_autofree char *rel = validate_rel_path(tc, path, false, true, &abs);
    if (!rel) {
        *kind = "err";
        return g_strdup_printf("read denied: %s", path);
    }
    struct stat st;
    bool is_reg = stat(abs, &st) == 0 && S_ISREG(st.st_mode);
    g_autofree char *hash = is_reg ? sha256_file(abs) : NULL;
    if (is_reg && hash) {
        g_autofree char *rkey = g_strdup_printf("%s:%lu-%lu", rel, first, last);
        ReadCacheEntry *prev = g_hash_table_lookup(tc->read_ranges, rkey);
        if (prev && g_str_equal(prev->sha256, hash)) {
            tc->unchanged_hits++;
            *kind = "out";
            return g_strdup_printf("read %s: unchanged since step %d", rel, prev->step);
        }
    }
    char *result = workspace_read(tc->root_fd, arg, kind);
    if (g_str_equal(*kind, "out") && is_reg && hash) {
        g_hash_table_insert(tc->read_hashes, g_strdup(rel), g_strdup(hash));
        g_autofree char *rkey = g_strdup_printf("%s:%lu-%lu", rel, first, last);
        ReadCacheEntry *entry = g_new0(ReadCacheEntry, 1);
        entry->sha256 = g_strdup(hash);
        entry->step = tc->step;
        g_hash_table_insert(tc->read_ranges, g_steal_pointer(&rkey), entry);
    }
    return result;
}

static char *do_write(ToolContext *tc, const char *arg, const char *body, const char **kind) {
    g_autofree char *abs = NULL;
    g_autofree char *rel = validate_rel_path(tc, arg, true, false, &abs);
    if (!rel) {
        *kind = "err";
        return g_strdup_printf("write denied: %s", arg ? arg : "");
    }
    struct stat st;
    bool existed = lstat(abs, &st) == 0;
    if (existed) {
        g_autofree char *cur_hash = sha256_file(abs);
        const char *known = g_hash_table_lookup(tc->read_hashes, rel);
        if (!known || !cur_hash || !g_str_equal(known, cur_hash)) {
            *kind = "err";
            return g_strdup_printf("write stale: %s: read it with &read before overwriting", rel);
        }
    }
    char *res = workspace_write(tc->root_fd, rel, body, kind);
    if (g_str_equal(*kind, "out")) {
        g_autofree char *new_hash = sha256_file(abs);
        if (new_hash) {
            g_hash_table_insert(tc->read_hashes, g_strdup(rel), g_strdup(new_hash));
            invalidate_ranges_for(tc, rel);
            ReadCacheEntry *entry = g_new0(ReadCacheEntry, 1);
            entry->sha256 = g_strdup(new_hash);
            entry->step = tc->step;
            g_hash_table_insert(tc->read_ranges, g_strdup_printf("%s:1-0", rel), entry);
        }
    }
    return res;
}

typedef struct {
    GString *search;
    GString *replace;
} EditPair;

static void edit_pair_free(gpointer data) {
    EditPair *p = data;
    g_string_free(p->search, true);
    g_string_free(p->replace, true);
    g_free(p);
}

static size_t count_occurrences(const char *hay, const char *needle) {
    size_t nlen = strlen(needle);
    if (!nlen) {
        return 0;
    }
    size_t count = 0;
    const char *p = hay;
    while ((p = strstr(p, needle)) != NULL) {
        count++;
        p += nlen;
    }
    return count;
}

static char *replace_occurrences(const char *hay, const char *needle, const char *repl,
                                 bool all) {
    size_t nlen = strlen(needle);
    GString *out = g_string_new(NULL);
    const char *p = hay;
    bool replaced = false;
    while (*p) {
        const char *hit = (!replaced || all) ? strstr(p, needle) : NULL;
        if (!hit) {
            g_string_append(out, p);
            break;
        }
        g_string_append_len(out, p, (gssize)(hit - p));
        g_string_append(out, repl);
        p = hit + nlen;
        replaced = true;
    }
    return g_string_free(out, false);
}

static char *do_edit(ToolContext *tc, const char *arg, const char *body, const char **kind) {
    g_autoptr(GPtrArray) toks = tools_tokenize(arg);
    if (!toks->len) {
        *kind = "err";
        return g_strdup("edit parse: missing path");
    }
    const char *raw_path = toks->pdata[0];
    bool replace_all = false;
    for (guint i = 1; i < toks->len; i++) {
        if (g_str_equal(toks->pdata[i], "all")) {
            replace_all = true;
        }
    }
    g_autofree char *abs = NULL;
    g_autofree char *rel = validate_rel_path(tc, raw_path, true, false, &abs);
    if (!rel) {
        *kind = "err";
        return g_strdup_printf("edit denied: %s", raw_path);
    }
    struct stat st;
    if (lstat(abs, &st) < 0) {
        *kind = "err";
        return g_strdup_printf("edit notfound: %s", rel);
    }
    if (!S_ISREG(st.st_mode)) {
        *kind = "err";
        return g_strdup_printf("edit denied: %s", rel);
    }
    g_autofree char *cur_hash = sha256_file(abs);
    const char *known = g_hash_table_lookup(tc->read_hashes, rel);
    if (!known || !cur_hash || !g_str_equal(known, cur_hash)) {
        *kind = "err";
        return g_strdup_printf("edit stale: %s: read it with &read before editing", rel);
    }

    g_autoptr(GPtrArray) pairs = g_ptr_array_new_with_free_func(edit_pair_free);
    g_auto(GStrv) lines = g_strsplit(body ? body : "", "\n", -1);
    EditPair *cur = NULL;
    int mode = 0; // 1 = search, 2 = replace
    for (char **lp = lines; *lp; lp++) {
        if (g_str_equal(*lp, "&search")) {
            cur = g_new0(EditPair, 1);
            cur->search = g_string_new(NULL);
            cur->replace = g_string_new(NULL);
            g_ptr_array_add(pairs, cur);
            mode = 1;
        } else if (g_str_equal(*lp, "&replace")) {
            if (!cur || mode != 1) {
                *kind = "err";
                return g_strdup("edit parse: &replace without &search");
            }
            mode = 2;
        } else if (cur && mode == 1) {
            if (cur->search->len) {
                g_string_append_c(cur->search, '\n');
            }
            g_string_append(cur->search, *lp);
        } else if (cur && mode == 2) {
            if (cur->replace->len) {
                g_string_append_c(cur->replace, '\n');
            }
            g_string_append(cur->replace, *lp);
        }
    }
    if (!pairs->len || mode != 2) {
        *kind = "err";
        return g_strdup("edit parse: expected &search / &replace pairs");
    }

    g_autofree char *content = NULL;
    gsize content_len = 0;
    if (!g_file_get_contents(abs, &content, &content_len, NULL)) {
        *kind = "err";
        return g_strdup_printf("edit io: %s", rel);
    }
    g_autofree char *updated = g_strdup(content);
    for (guint i = 0; i < pairs->len; i++) {
        EditPair *p = pairs->pdata[i];
        if (!p->search->len) {
            *kind = "err";
            return g_strdup_printf("edit nomatch: pair %u has empty &search", i + 1);
        }
        size_t cnt = count_occurrences(updated, p->search->str);
        if (cnt == 0) {
            *kind = "err";
            return g_strdup_printf("edit nomatch: pair %u not found in %s", i + 1, rel);
        }
        if (cnt > 1 && !replace_all) {
            *kind = "err";
            return g_strdup_printf("edit ambiguous: pair %u matches %zu places in %s", i + 1, cnt,
                                   rel);
        }
        char *next = replace_occurrences(updated, p->search->str, p->replace->str, replace_all);
        g_free(updated);
        updated = next;
    }

    const char *wkind = NULL;
    g_autofree char *wres = workspace_write(tc->root_fd, rel, updated, &wkind);
    if (!g_str_equal(wkind, "out")) {
        *kind = "err";
        return g_strdup_printf("edit io: %s", wres);
    }
    g_autofree char *new_hash = sha256_file(abs);
    if (new_hash) {
        g_hash_table_insert(tc->read_hashes, g_strdup(rel), g_strdup(new_hash));
        // Per v4.1 spec §4.3: invalidate unchanged range cache after edit so explicit &read
        // returns fresh line numbers while stale hash stays current.
        invalidate_ranges_for(tc, rel);
    }
    *kind = "out";
    return g_strdup_printf("edit %s: %u pair%s applied", rel, pairs->len,
                           pairs->len == 1 ? "" : "s");
}

static char *do_patch(ToolContext *tc, const char *arg, const char *body, const char **kind) {
    g_autoptr(GPtrArray) toks = tools_tokenize(arg);
    if (!toks->len) {
        *kind = "err";
        return g_strdup("patch parse: missing path");
    }
    g_autofree char *abs = NULL;
    g_autofree char *rel = validate_rel_path(tc, toks->pdata[0], true, false, &abs);
    if (!rel) {
        *kind = "err";
        return g_strdup_printf("patch denied: %s", (const char *)toks->pdata[0]);
    }
    struct stat st;
    if (lstat(abs, &st) < 0 || !S_ISREG(st.st_mode)) {
        *kind = "err";
        return g_strdup_printf("patch notfound: %s", rel);
    }
    g_autofree char *cur_hash = sha256_file(abs);
    const char *known = g_hash_table_lookup(tc->read_hashes, rel);
    if (!known || !cur_hash || !g_str_equal(known, cur_hash)) {
        *kind = "err";
        return g_strdup_printf("patch stale: %s: read it with &read before patching", rel);
    }
    // Write patch to temp file and run `patch --no-backup-if-mismatch -s -N <abs> <patchfile>`
    g_autofree char *tmp_path = NULL;
    int tfd = g_file_open_tmp("colo-patch-XXXXXX", &tmp_path, NULL);
    if (tfd < 0) {
        *kind = "err";
        return g_strdup("patch io: failed to allocate temp file");
    }
    size_t blen = body ? strlen(body) : 0;
    if (blen) {
        ssize_t ignored = write(tfd, body, blen);
        (void)ignored;
        if (body[blen - 1] != '\n') {
            ignored = write(tfd, "\n", 1);
            (void)ignored;
        }
    }
    close(tfd);
    char *argv[] = {"patch", "--no-backup-if-mismatch", "-s", "-N", abs, tmp_path, NULL};
    g_autofree char *stdout_s = NULL;
    g_autofree char *stderr_s = NULL;
    int exit_status = 0;
    bool spawned = g_spawn_sync(tc->root_path, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL,
                                &stdout_s, &stderr_s, &exit_status, NULL);
    unlink(tmp_path);
    if (!spawned || !WIFEXITED(exit_status) || WEXITSTATUS(exit_status) != 0) {
        *kind = "err";
        const char *msg = (stderr_s && *stderr_s) ? stderr_s : (stdout_s ? stdout_s : "patch failed");
        g_autofree char *clean = g_strstrip(g_strdup(msg));
        return g_strdup_printf("patch failed: %s", clean);
    }
    g_autofree char *new_hash = sha256_file(abs);
    if (new_hash) {
        g_hash_table_insert(tc->read_hashes, g_strdup(rel), g_strdup(new_hash));
        invalidate_ranges_for(tc, rel);
    }
    *kind = "out";
    return g_strdup_printf("patch %s: applied", rel);
}

static bool is_ignored_dir(const char *name) {
    return !strcmp(name, ".git") || !strcmp(name, "node_modules") || !strcmp(name, ".venv") ||
           !strcmp(name, "__pycache__") || !strcmp(name, ".pytest_cache") ||
           !strcmp(name, ".colosseum");
}

static void find_walk(const char *abs_dir, const char *rel_prefix, GPatternSpec *spec,
                      bool match_full, bool include_ignored, GPtrArray *results) {
    if (results->len >= 5000) {
        return;
    }
    DIR *d = opendir(abs_dir);
    if (!d) {
        return;
    }
    struct dirent *e;
    while ((e = readdir(d)) != NULL && results->len < 5000) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) {
            continue;
        }
        if (hidden_name(e->d_name)) {
            continue;
        }
        g_autofree char *child_abs = g_build_filename(abs_dir, e->d_name, NULL);
        g_autofree char *child_rel =
            (rel_prefix && *rel_prefix && strcmp(rel_prefix, "."))
                ? g_strdup_printf("%s/%s", rel_prefix, e->d_name)
                : g_strdup(e->d_name);
        struct stat st;
        if (lstat(child_abs, &st) < 0 || S_ISLNK(st.st_mode)) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            if (!include_ignored && is_ignored_dir(e->d_name)) {
                continue;
            }
            find_walk(child_abs, child_rel, spec, match_full, include_ignored, results);
        } else if (S_ISREG(st.st_mode)) {
            const char *target = match_full ? child_rel : e->d_name;
            if (g_pattern_spec_match_string(spec, target)) {
                g_ptr_array_add(results, g_steal_pointer(&child_rel));
            }
        }
    }
    closedir(d);
}

static int cmp_str_ptr(gconstpointer a, gconstpointer b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static char *do_find(ToolContext *tc, const char *arg, const char **kind) {
    g_autoptr(GPtrArray) toks = tools_tokenize(arg);
    if (!toks->len) {
        *kind = "err";
        return g_strdup("find parse: missing glob pattern");
    }
    const char *pat = toks->pdata[0];
    const char *in_dir = ".";
    int limit = 100;
    bool include_ignored = false;
    for (guint i = 1; i < toks->len; i++) {
        const char *t = toks->pdata[i];
        if (g_str_has_prefix(t, "in=")) {
            in_dir = t + 3;
        } else if (g_str_has_prefix(t, "n=")) {
            limit = CLAMP(atoi(t + 2), 1, 500);
        } else if (g_str_equal(t, "ignored")) {
            include_ignored = true;
        }
    }
    g_autofree char *abs_base = NULL;
    g_autofree char *rel_base = validate_rel_path(tc, in_dir, false, true, &abs_base);
    if (!rel_base) {
        *kind = "err";
        return g_strdup_printf("find denied: %s", in_dir);
    }
    // Strip leading "**/" for simple filename matching unless pattern contains another '/'.
    const char *eff_pat = g_str_has_prefix(pat, "**/") ? pat + 3 : pat;
    bool match_full = strchr(eff_pat, '/') != NULL;
    GPatternSpec *spec = g_pattern_spec_new(eff_pat);
    g_autoptr(GPtrArray) results = g_ptr_array_new_with_free_func(g_free);
    find_walk(abs_base, rel_base, spec, match_full, include_ignored, results);
    g_pattern_spec_free(spec);
    g_ptr_array_sort(results, cmp_str_ptr);

    GString *out = g_string_new(NULL);
    g_string_append_printf(out, "find %s: %u files", pat, results->len);
    size_t chars = 0;
    guint shown = 0;
    for (guint i = 0; i < results->len && (int)shown < limit && chars < 6000; i++) {
        const char *item = results->pdata[i];
        g_string_append_printf(out, "\n%s", item);
        chars += strlen(item) + 1;
        shown++;
    }
    if (shown < results->len) {
        g_string_append_printf(out, "\n… (%u of %u shown)", shown, results->len);
    }
    *kind = "out";
    return g_string_free(out, false);
}

static char *do_grep(ToolContext *tc, const char *arg, const char *body, const char **kind) {
    g_autoptr(GPtrArray) toks = tools_tokenize(arg);
    if (!toks->len) {
        *kind = "err";
        return g_strdup("grep parse: missing path");
    }
    const char *raw_path = toks->pdata[0];
    g_autofree char *abs = NULL;
    g_autofree char *rel = validate_rel_path(tc, raw_path, false, true, &abs);
    if (!rel) {
        *kind = "err";
        return g_strdup_printf("grep denied: %s", raw_path);
    }
    const char *mode = "lines";
    int limit = 100;
    int ctx = 0;
    const char *glob = NULL;
    bool ci = false, lit = false;
    for (guint i = 1; i < toks->len; i++) {
        const char *t = toks->pdata[i];
        if (g_str_has_prefix(t, "mode=")) {
            mode = t + 5;
        } else if (g_str_has_prefix(t, "n=")) {
            limit = CLAMP(atoi(t + 2), 1, 500);
        } else if (g_str_has_prefix(t, "ctx=")) {
            ctx = CLAMP(atoi(t + 4), 0, 10);
        } else if (g_str_has_prefix(t, "glob=")) {
            glob = t + 5;
        } else if (g_str_equal(t, "ci")) {
            ci = true;
        } else if (g_str_equal(t, "lit")) {
            lit = true;
        }
    }
    g_autofree char *pattern = g_strdup(body ? body : "");
    g_strchomp(pattern);
    if (!*pattern) {
        *kind = "err";
        return g_strdup("grep parse: empty pattern body");
    }

    g_autofree char *rg_path = g_find_program_in_path("rg");
    g_autoptr(GPtrArray) argv = g_ptr_array_new_with_free_func(g_free);
    if (rg_path) {
        g_ptr_array_add(argv, g_strdup(rg_path));
        g_ptr_array_add(argv, g_strdup("--no-heading"));
        g_ptr_array_add(argv, g_strdup("--color=never"));
        g_ptr_array_add(argv, g_strdup("-g"));
        g_ptr_array_add(argv, g_strdup("!.env"));
        g_ptr_array_add(argv, g_strdup("-g"));
        g_ptr_array_add(argv, g_strdup("!.env.*"));
        if (g_str_equal(mode, "files")) {
            g_ptr_array_add(argv, g_strdup("--files-with-matches"));
        } else if (g_str_equal(mode, "count")) {
            g_ptr_array_add(argv, g_strdup("-c"));
        } else {
            g_ptr_array_add(argv, g_strdup("-n"));
            if (ctx > 0) {
                g_ptr_array_add(argv, g_strdup_printf("-C%d", ctx));
            }
        }
        if (ci) {
            g_ptr_array_add(argv, g_strdup("-i"));
        }
        if (lit) {
            g_ptr_array_add(argv, g_strdup("-F"));
        }
        if (glob) {
            g_ptr_array_add(argv, g_strdup("-g"));
            g_ptr_array_add(argv, g_strdup(glob));
        }
        g_ptr_array_add(argv, g_strdup("--"));
        g_ptr_array_add(argv, g_strdup(pattern));
        g_ptr_array_add(argv, g_strdup(rel));
    } else {
        g_ptr_array_add(argv, g_strdup("grep"));
        g_ptr_array_add(argv, g_strdup("-r"));
        g_ptr_array_add(argv, g_strdup("--exclude-dir=.git"));
        g_ptr_array_add(argv, g_strdup("--exclude-dir=.colosseum"));
        g_ptr_array_add(argv, g_strdup("--exclude=.env*"));
        if (g_str_equal(mode, "files")) {
            g_ptr_array_add(argv, g_strdup("-l"));
        } else if (g_str_equal(mode, "count")) {
            g_ptr_array_add(argv, g_strdup("-c"));
        } else {
            g_ptr_array_add(argv, g_strdup("-n"));
        }
        if (ci) {
            g_ptr_array_add(argv, g_strdup("-i"));
        }
        if (lit) {
            g_ptr_array_add(argv, g_strdup("-F"));
        } else {
            g_ptr_array_add(argv, g_strdup("-E"));
        }
        g_ptr_array_add(argv, g_strdup("--"));
        g_ptr_array_add(argv, g_strdup(pattern));
        g_ptr_array_add(argv, g_strdup(rel));
    }
    g_ptr_array_add(argv, NULL);

    g_autofree char *out_s = NULL;
    g_autofree char *err_s = NULL;
    int status = 0;
    if (!g_spawn_sync(tc->root_path, (char **)argv->pdata, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL,
                      &out_s, &err_s, &status, NULL)) {
        *kind = "err";
        return g_strdup("grep io: failed to run grep");
    }
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : 2;
    if (code != 0 && code != 1) {
        *kind = "err";
        g_autofree char *msg = g_strstrip(g_strdup(err_s ? err_s : "grep error"));
        return g_strdup_printf("grep error: %s", msg);
    }

    g_auto(GStrv) lines = g_strsplit(out_s ? out_s : "", "\n", -1);
    guint total = 0;
    for (char **p = lines; *p; p++) {
        if (**p) {
            total++;
        }
    }
    GString *res = g_string_new(NULL);
    g_string_append_printf(res, "grep %s: %u matches", rel, total);
    guint shown = 0;
    size_t chars = 0;
    for (char **p = lines; *p && (int)shown < limit && chars < 8000; p++) {
        if (!**p) {
            continue;
        }
        g_autofree char *line = g_utf8_make_valid(*p, -1);
        if (strlen(line) > 400) {
            line[400] = '\0';
        }
        g_string_append_printf(res, "\n%s", line);
        chars += strlen(line) + 1;
        shown++;
    }
    if (shown < total) {
        g_string_append_printf(res, "\n… (%u of %u matches shown)", shown, total);
    }
    *kind = "out";
    return g_string_free(res, false);
}

static char *do_mv(ToolContext *tc, const char *arg, const char **kind) {
    g_autoptr(GPtrArray) toks = tools_tokenize(arg);
    if (toks->len != 2) {
        *kind = "err";
        return g_strdup("mv parse: expected <src> <dst>");
    }
    g_autofree char *abs_src = NULL;
    g_autofree char *abs_dst = NULL;
    g_autofree char *rel_src = validate_rel_path(tc, toks->pdata[0], true, false, &abs_src);
    g_autofree char *rel_dst = validate_rel_path(tc, toks->pdata[1], true, false, &abs_dst);
    if (!rel_src || !rel_dst) {
        *kind = "err";
        return g_strdup_printf("mv denied: %s -> %s", (const char *)toks->pdata[0],
                               (const char *)toks->pdata[1]);
    }
    struct stat st;
    if (lstat(abs_src, &st) < 0) {
        *kind = "err";
        return g_strdup_printf("mv notfound: %s", rel_src);
    }
    if (lstat(abs_dst, &st) == 0) {
        *kind = "err";
        return g_strdup_printf("mv exists: %s", rel_dst);
    }
    g_autofree char *dst_parent = g_path_get_dirname(abs_dst);
    g_mkdir_with_parents(dst_parent, 0700);
    if (rename(abs_src, abs_dst) < 0) {
        *kind = "err";
        return g_strdup_printf("mv io: %s", g_strerror(errno));
    }
    char *old_hash = g_hash_table_lookup(tc->read_hashes, rel_src);
    if (old_hash) {
        g_hash_table_insert(tc->read_hashes, g_strdup(rel_dst), g_strdup(old_hash));
        g_hash_table_remove(tc->read_hashes, rel_src);
    }
    invalidate_ranges_for(tc, rel_src);
    *kind = "out";
    return g_strdup_printf("mv %s -> %s: ok", rel_src, rel_dst);
}

static char *do_rm(ToolContext *tc, const char *arg, const char **kind) {
    g_autoptr(GPtrArray) toks = tools_tokenize(arg);
    if (toks->len != 1) {
        *kind = "err";
        return g_strdup("rm parse: expected <path>");
    }
    g_autofree char *abs = NULL;
    g_autofree char *rel = validate_rel_path(tc, toks->pdata[0], true, false, &abs);
    if (!rel) {
        *kind = "err";
        return g_strdup_printf("rm denied: %s", (const char *)toks->pdata[0]);
    }
    struct stat st;
    if (lstat(abs, &st) < 0) {
        *kind = "err";
        return g_strdup_printf("rm notfound: %s", rel);
    }
    if (S_ISDIR(st.st_mode)) {
        *kind = "err";
        return g_strdup("rm denied: recursive directory delete is not allowed");
    }
    g_autofree char *trash_dir =
        g_strdup_printf("%s/.colosseum/trash/%d", tc->root_path, tc->step);
    if (g_mkdir_with_parents(trash_dir, 0700) < 0) {
        *kind = "err";
        return g_strdup_printf("rm io: %s", g_strerror(errno));
    }
    g_autofree char *base = g_path_get_basename(rel);
    g_autofree char *dst = g_build_filename(trash_dir, base, NULL);
    if (rename(abs, dst) < 0) {
        *kind = "err";
        return g_strdup_printf("rm io: %s", g_strerror(errno));
    }
    g_hash_table_remove(tc->read_hashes, rel);
    invalidate_ranges_for(tc, rel);
    *kind = "out";
    return g_strdup_printf("rm %s: moved to trash", rel);
}

static void child_setsid(gpointer user_data) {
    (void)user_data;
    setsid();
}

static char *format_bash_output(ToolContext *tc, const char *raw, int max_lines, int max_chars,
                                char **spill_rel_out) {
    *spill_rel_out = NULL;
    g_autofree char *valid = g_utf8_make_valid(raw ? raw : "", -1);
    g_auto(GStrv) lines = g_strsplit(valid, "\n", -1);
    int nlines = (int)g_strv_length(lines);
    if (nlines > 0 && !*lines[nlines - 1]) {
        nlines--;
    }
    bool need_spill = nlines > max_lines || (int)strlen(valid) > max_chars;
    if (!need_spill) {
        return g_strdup(valid);
    }
    g_autofree char *out_dir = g_build_filename(tc->root_path, ".colosseum", "out", NULL);
    if (g_mkdir_with_parents(out_dir, 0700) == 0) {
        g_autofree char *spill_abs =
            g_strdup_printf("%s/%d.log", out_dir, tc->step);
        if (g_file_set_contents(spill_abs, valid, -1, NULL)) {
            *spill_rel_out = g_strdup_printf(".colosseum/out/%d.log", tc->step);
        }
    }
    GString *s = g_string_new(NULL);
    int head = MIN(nlines, max_lines / 2);
    int tail = MIN(nlines - head, max_lines - head);
    for (int i = 0; i < head && (int)s->len < max_chars / 2; i++) {
        g_string_append(s, lines[i]);
        g_string_append_c(s, '\n');
    }
    g_string_append_printf(s, "… [%d lines omitted%s%s]\n", MAX(0, nlines - head - tail),
                           *spill_rel_out ? "; full log: " : "",
                           *spill_rel_out ? *spill_rel_out : "");
    for (int i = nlines - tail; i < nlines && (int)s->len < max_chars; i++) {
        if (i >= head) {
            g_string_append(s, lines[i]);
            g_string_append_c(s, '\n');
        }
    }
    return g_string_free(s, false);
}

static char *do_bash(ToolContext *tc, const char *arg, const char *body, const char **kind) {
    g_autoptr(GPtrArray) toks = tools_tokenize(arg);
    int timeout_sec = 60;
    int max_lines = 200;
    const char *cwd_rel = ".";
    for (guint i = 0; i < toks->len; i++) {
        const char *t = toks->pdata[i];
        if (g_str_has_prefix(t, "cwd=")) {
            cwd_rel = t + 4;
        } else if (g_str_has_prefix(t, "n=")) {
            max_lines = CLAMP(atoi(t + 2), 10, 500);
        } else if (i == 0 && g_ascii_isdigit(*t)) {
            timeout_sec = CLAMP(atoi(t), 1, 600);
        }
    }
    g_autofree char *abs_cwd = NULL;
    g_autofree char *clean_cwd = validate_rel_path(tc, cwd_rel, false, true, &abs_cwd);
    if (!clean_cwd) {
        *kind = "err";
        return g_strdup_printf("bash denied: invalid cwd %s", cwd_rel);
    }

    int pipefd[2];
    if (pipe(pipefd) < 0) {
        *kind = "err";
        return g_strdup_printf("bash io: %s", g_strerror(errno));
    }
    fcntl(pipefd[0], F_SETFD, FD_CLOEXEC);
    fcntl(pipefd[1], F_SETFD, FD_CLOEXEC);

    gint64 t0 = g_get_monotonic_time();
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        *kind = "err";
        return g_strdup_printf("bash io: fork failed: %s", g_strerror(errno));
    }
    if (pid == 0) {
        setsid();
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            close(devnull);
        }
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        close(pipefd[0]);
        close(pipefd[1]);
        if (chdir(abs_cwd) < 0) {
            _exit(127);
        }
        setenv("CI", "1", 1);
        setenv("TERM", "dumb", 1);
        setenv("PAGER", "cat", 1);
        setenv("GIT_TERMINAL_PROMPT", "0", 1);
        execl("/bin/bash", "bash", "-c", body ? body : "", (char *)NULL);
        _exit(127);
    }
    close(pipefd[1]);
    fcntl(pipefd[0], F_SETFL, O_NONBLOCK);

    GString *captured = g_string_new(NULL);
    gint64 deadline = t0 + (gint64)timeout_sec * G_USEC_PER_SEC;
    bool timed_out = false, cancelled = false, child_done = false;
    int status = 0;

    for (;;) {
        char buf[4096];
        ssize_t n;
        while ((n = read(pipefd[0], buf, sizeof buf)) > 0) {
            if (captured->len < 512 * 1024) {
                g_string_append_len(captured, buf, n);
            }
        }
        if (!child_done) {
            pid_t r = waitpid(pid, &status, WNOHANG);
            if (r == pid) {
                child_done = true;
            }
        }
        if (child_done && n == 0) {
            break;
        }
        if (is_cancelled(tc)) {
            cancelled = true;
            kill(-pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            }
            break;
        }
        if (g_get_monotonic_time() >= deadline) {
            timed_out = true;
            kill(-pid, SIGTERM);
            g_usleep(50000);
            kill(-pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            }
            break;
        }
        struct pollfd pfd = {.fd = pipefd[0], .events = POLLIN};
        poll(&pfd, 1, 25);
    }
    close(pipefd[0]);

    double dt = (g_get_monotonic_time() - t0) / 1000000.0;
    g_autofree char *spill = NULL;
    g_autofree char *formatted = format_bash_output(tc, captured->str, max_lines, 12000, &spill);
    g_string_free(captured, true);
    g_strchomp(formatted);

    if (cancelled) {
        *kind = "err";
        return g_strdup_printf("bash cancelled after %.1fs", dt);
    }
    if (timed_out) {
        *kind = "err";
        return *formatted
                   ? g_strdup_printf("bash timeout after %ds\n%s", timeout_sec, formatted)
                   : g_strdup_printf("bash timeout after %ds", timeout_sec);
    }
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    if (code != 0) {
        *kind = "err";
        return *formatted
                   ? g_strdup_printf("bash exit %d (%.1fs)\n%s", code, dt, formatted)
                   : g_strdup_printf("bash exit %d (%.1fs)", code, dt);
    }
    *kind = "out";
    return *formatted ? g_strdup_printf("bash (exit 0, %.1fs)\n%s", dt, formatted)
                      : g_strdup_printf("bash (exit 0, %.1fs)", dt);
}

static bool valid_job_name(const char *name) {
    if (!name || !*name || strlen(name) > 40) {
        return false;
    }
    for (const char *p = name; *p; p++) {
        if (!g_ascii_isalnum(*p) && *p != '-' && *p != '_') {
            return false;
        }
    }
    return true;
}

static char *do_bg(ToolContext *tc, const char *arg, const char *body, const char **kind) {
    g_autoptr(GPtrArray) toks = tools_tokenize(arg);
    if (!toks->len || !valid_job_name(toks->pdata[0])) {
        *kind = "err";
        return g_strdup("bg parse: valid alphanumeric job name required");
    }
    const char *name = toks->pdata[0];
    const char *ready = NULL;
    int wait_sec = 0;
    for (guint i = 1; i < toks->len; i++) {
        const char *t = toks->pdata[i];
        if (g_str_has_prefix(t, "ready=")) {
            ready = t + 6;
        } else if (g_str_has_prefix(t, "wait=")) {
            wait_sec = CLAMP(atoi(t + 5), 1, 60);
        }
    }
    if (ready && wait_sec == 0) {
        wait_sec = 10;
    }
    if (g_hash_table_contains(tc->bg_jobs, name)) {
        g_hash_table_remove(tc->bg_jobs, name);
    }
    g_autofree char *run_dir = g_build_filename(tc->root_path, ".colosseum", "run", NULL);
    g_mkdir_with_parents(run_dir, 0700);
    g_autofree char *log_path = g_strdup_printf("%s/%s.log", run_dir, name);
    int logfd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (logfd < 0) {
        *kind = "err";
        return g_strdup_printf("bg io: %s", g_strerror(errno));
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(logfd);
        *kind = "err";
        return g_strdup_printf("bg io: fork failed");
    }
    if (pid == 0) {
        child_setsid(NULL);
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            close(devnull);
        }
        dup2(logfd, STDOUT_FILENO);
        dup2(logfd, STDERR_FILENO);
        close(logfd);
        if (chdir(tc->root_path) < 0) {
            _exit(127);
        }
        setenv("CI", "1", 1);
        setenv("TERM", "dumb", 1);
        execl("/bin/bash", "bash", "-c", body ? body : "", (char *)NULL);
        _exit(127);
    }
    close(logfd);

    BgJob *j = g_new0(BgJob, 1);
    j->name = g_strdup(name);
    j->pid = pid;
    j->log_path = g_strdup(log_path);
    g_hash_table_insert(tc->bg_jobs, g_strdup(name), j);

    bool matched_ready = !ready;
    if (ready && wait_sec > 0) {
        gint64 deadline = g_get_monotonic_time() + (gint64)wait_sec * G_USEC_PER_SEC;
        while (g_get_monotonic_time() < deadline && !is_cancelled(tc)) {
            g_autofree char *data = NULL;
            if (g_file_get_contents(j->log_path, &data, NULL, NULL) && strstr(data, ready)) {
                matched_ready = true;
                break;
            }
            int st = 0;
            if (waitpid(j->pid, &st, WNOHANG) == j->pid) {
                j->exited = true;
                j->exit_code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
                break;
            }
            g_usleep(50000);
        }
    }
    *kind = "out";
    if (j->exited) {
        return g_strdup_printf("bg %s: exited early (code %d); log=.colosseum/run/%s.log", name,
                               j->exit_code, name);
    }
    return g_strdup_printf("bg %s: started (pid %d)%s; log=.colosseum/run/%s.log", name, (int)pid,
                           matched_ready && ready ? " [ready]" : "", name);
}

static char *do_bglog(ToolContext *tc, const char *arg, const char **kind) {
    g_autoptr(GPtrArray) toks = tools_tokenize(arg);
    if (!toks->len) {
        *kind = "err";
        return g_strdup("bglog parse: missing job name");
    }
    BgJob *j = g_hash_table_lookup(tc->bg_jobs, toks->pdata[0]);
    if (!j) {
        *kind = "err";
        return g_strdup_printf("bglog notfound: %s", (const char *)toks->pdata[0]);
    }
    int limit = 50;
    bool only_new = false;
    for (guint i = 1; i < toks->len; i++) {
        const char *t = toks->pdata[i];
        if (g_str_has_prefix(t, "n=")) {
            limit = CLAMP(atoi(t + 2), 1, 200);
        } else if (g_str_equal(t, "new")) {
            only_new = true;
        }
    }
    if (!j->exited) {
        int st = 0;
        if (waitpid(j->pid, &st, WNOHANG) == j->pid) {
            j->exited = true;
            j->exit_code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        }
    }
    g_autofree char *data = NULL;
    gsize len = 0;
    if (!g_file_get_contents(j->log_path, &data, &len, NULL)) {
        *kind = "err";
        return g_strdup_printf("bglog io: %s", j->name);
    }
    const char *start = data;
    if (only_new && j->read_offset <= len) {
        start = data + j->read_offset;
    }
    j->read_offset = len;
    g_autofree char *valid = g_utf8_make_valid(start, -1);
    g_auto(GStrv) lines = g_strsplit(valid, "\n", -1);
    int total = (int)g_strv_length(lines);
    int from = MAX(0, total - limit);
    GString *out = g_string_new(NULL);
    g_string_append_printf(out, "bglog %s (%s)", j->name, j->exited ? "exited" : "running");
    size_t chars = 0;
    for (int i = from; i < total && chars < 8000; i++) {
        if (i == total - 1 && !*lines[i]) {
            continue;
        }
        g_string_append_printf(out, "\n%s", lines[i]);
        chars += strlen(lines[i]) + 1;
    }
    *kind = "out";
    return g_string_free(out, false);
}

static char *do_bgkill(ToolContext *tc, const char *arg, const char **kind) {
    g_autoptr(GPtrArray) toks = tools_tokenize(arg);
    if (!toks->len) {
        *kind = "err";
        return g_strdup("bgkill parse: missing job name");
    }
    const char *name = toks->pdata[0];
    if (!g_hash_table_contains(tc->bg_jobs, name)) {
        *kind = "err";
        return g_strdup_printf("bgkill notfound: %s", name);
    }
    g_hash_table_remove(tc->bg_jobs, name);
    *kind = "out";
    return g_strdup_printf("bgkill %s: stopped", name);
}

static const char *detect_image_mime(const char *path, const unsigned char *data, size_t len) {
    if (len >= 8 && !memcmp(data, "\x89PNG\r\n\x1a\n", 8)) {
        return "image/png";
    }
    if (len >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) {
        return "image/jpeg";
    }
    if (len >= 6 && (!memcmp(data, "GIF87a", 6) || !memcmp(data, "GIF89a", 6))) {
        return "image/gif";
    }
    if (len >= 12 && !memcmp(data, "RIFF", 4) && !memcmp(data + 8, "WEBP", 4)) {
        return "image/webp";
    }
    g_autofree char *low = g_ascii_strdown(path, -1);
    if (g_str_has_suffix(low, ".png")) {
        return "image/png";
    }
    if (g_str_has_suffix(low, ".jpg") || g_str_has_suffix(low, ".jpeg")) {
        return "image/jpeg";
    }
    if (g_str_has_suffix(low, ".webp")) {
        return "image/webp";
    }
    if (g_str_has_suffix(low, ".gif")) {
        return "image/gif";
    }
    return NULL;
}

static char *do_look(ToolContext *tc, const char *arg, const char **kind) {
    g_autoptr(GPtrArray) toks = tools_tokenize(arg);
    const char *detail = NULL;
    g_autoptr(GPtrArray) targets = g_ptr_array_new();
    for (guint i = 0; i < toks->len; i++) {
        const char *t = toks->pdata[i];
        if (g_str_has_prefix(t, "detail=")) {
            detail = t + 7;
        } else {
            g_ptr_array_add(targets, (gpointer)t);
        }
    }
    if (!targets->len || targets->len > 4) {
        *kind = "err";
        return g_strdup("look parse: expected 1 to 4 image paths or URLs");
    }
    GString *summary = g_string_new("look attached: ");
    for (guint i = 0; i < targets->len; i++) {
        const char *t = targets->pdata[i];
        if (i) {
            g_string_append(summary, ", ");
        }
        if (g_str_has_prefix(t, "https://") || g_str_has_prefix(t, "http://")) {
            ToolImage *img = g_new0(ToolImage, 1);
            img->url = g_strdup(t);
            img->detail = g_strdup(detail);
            g_ptr_array_add(tc->pending_images, img);
            g_string_append(summary, t);
            continue;
        }
        g_autofree char *abs = NULL;
        g_autofree char *rel = validate_rel_path(tc, t, false, false, &abs);
        if (!rel) {
            g_string_free(summary, true);
            *kind = "err";
            return g_strdup_printf("look denied: %s", t);
        }
        g_autofree char *bytes = NULL;
        gsize len = 0;
        if (!g_file_get_contents(abs, &bytes, &len, NULL)) {
            g_string_free(summary, true);
            *kind = "err";
            return g_strdup_printf("look notfound: %s", rel);
        }
        if (len > 8 * 1024 * 1024) {
            g_string_free(summary, true);
            *kind = "err";
            return g_strdup_printf("look limit: %s exceeds 8 MiB", rel);
        }
        const char *mime = detect_image_mime(rel, (const unsigned char *)bytes, len);
        if (!mime) {
            g_string_free(summary, true);
            *kind = "err";
            return g_strdup_printf("look unsupported: %s is not a PNG/JPEG/GIF/WebP image", rel);
        }
        g_autofree char *b64 = g_base64_encode((const guchar *)bytes, len);
        ToolImage *img = g_new0(ToolImage, 1);
        img->url = g_strdup_printf("data:%s;base64,%s", mime, b64);
        img->detail = g_strdup(detail);
        g_ptr_array_add(tc->pending_images, img);
        g_string_append(summary, rel);
    }
    *kind = "out";
    return g_string_free(summary, false);
}

static size_t fetch_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    GString *buf = userdata;
    size_t n = size * nmemb;
    if (buf->len >= 256 * 1024) {
        return 0;
    }
    size_t keep = MIN(n, 256 * 1024 - buf->len);
    g_string_append_len(buf, ptr, (gssize)keep);
    return n;
}

static char *strip_html_basic(const char *html) {
    GString *out = g_string_new(NULL);
    bool in_tag = false, skip_block = false, last_space = true;
    for (const char *p = html; *p; p++) {
        if (!in_tag && *p == '<') {
            in_tag = true;
            if (g_ascii_strncasecmp(p, "<script", 7) == 0 ||
                g_ascii_strncasecmp(p, "<style", 6) == 0) {
                skip_block = true;
            } else if (g_ascii_strncasecmp(p, "</script", 8) == 0 ||
                       g_ascii_strncasecmp(p, "</style", 7) == 0) {
                skip_block = false;
            }
            continue;
        }
        if (in_tag) {
            if (*p == '>') {
                in_tag = false;
                if (!last_space && out->len) {
                    g_string_append_c(out, ' ');
                    last_space = true;
                }
            }
            continue;
        }
        if (skip_block) {
            continue;
        }
        if (*p == '\r' || *p == '\n' || *p == '\t' || *p == ' ') {
            if (!last_space && out->len) {
                g_string_append_c(out, *p == '\n' ? '\n' : ' ');
                last_space = true;
            }
        } else {
            g_string_append_c(out, *p);
            last_space = false;
        }
        if (out->len >= 8000) {
            break;
        }
    }
    return g_string_free(out, false);
}

static char *do_fetch(ToolContext *tc, const char *arg, const char **kind) {
    (void)tc;
    g_autoptr(GPtrArray) toks = tools_tokenize(arg);
    if (!toks->len) {
        *kind = "err";
        return g_strdup("fetch parse: missing URL");
    }
    const char *url = toks->pdata[0];
    if (!g_str_has_prefix(url, "https://") && !g_str_has_prefix(url, "http://")) {
        *kind = "err";
        return g_strdup("fetch denied: only http:// and https:// URLs are allowed");
    }
    CURL *curl = curl_easy_init();
    if (!curl) {
        *kind = "err";
        return g_strdup("fetch io: curl init failed");
    }
    g_autoptr(GString) buf = g_string_new(NULL);
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "Colosseum/1.0");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, fetch_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, buf);
    CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    char *ctype = NULL;
    curl_easy_getinfo(curl, CURLINFO_CONTENT_TYPE, &ctype);
    bool is_html = ctype && strstr(ctype, "html") != NULL;
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK && rc != CURLE_WRITE_ERROR) {
        *kind = "err";
        return g_strdup_printf("fetch network: %s", curl_easy_strerror(rc));
    }
    if (status >= 400) {
        *kind = "err";
        return g_strdup_printf("fetch http %ld: %s", status, url);
    }
    g_autofree char *valid = g_utf8_make_valid(buf->str, (gssize)buf->len);
    g_autofree char *text = is_html ? strip_html_basic(valid) : g_strndup(valid, 8000);
    g_strstrip(text);
    *kind = "out";
    return g_strdup_printf("fetch %s (HTTP %ld)\n%s", url, status, text);
}

static char *do_skill(ToolContext *tc, const char *arg, const char **kind) {
    g_autoptr(GPtrArray) toks = tools_tokenize(arg);
    if (!toks->len || !valid_job_name(toks->pdata[0])) {
        *kind = "err";
        return g_strdup("skill parse: invalid skill name");
    }
    const char *name = toks->pdata[0];
    g_autofree char *path =
        g_strdup_printf("%s/.colosseum/skills/%s.md", tc->root_path, name);
    g_autofree char *data = NULL;
    if (!g_file_get_contents(path, &data, NULL, NULL)) {
        *kind = "err";
        return g_strdup_printf("skill notfound: %s", name);
    }
    *kind = "out";
    return g_strdup_printf("skill %s\n%s", name, data);
}

char *tools_list_skills(const char *root_path) {
    g_autofree char *dir_path = g_build_filename(root_path, ".colosseum", "skills", NULL);
    DIR *d = opendir(dir_path);
    if (!d) {
        return NULL;
    }
    GString *out = g_string_new(NULL);
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!g_str_has_suffix(e->d_name, ".md")) {
            continue;
        }
        g_autofree char *name = g_strndup(e->d_name, strlen(e->d_name) - 3);
        g_autofree char *full = g_build_filename(dir_path, e->d_name, NULL);
        g_autofree char *data = NULL;
        const char *desc = "";
        g_autofree char *first_line = NULL;
        if (g_file_get_contents(full, &data, NULL, NULL)) {
            char *nl = strchr(data, '\n');
            first_line = g_strndup(data, nl ? (size_t)(nl - data) : strlen(data));
            desc = g_strstrip(first_line);
            while (*desc == '#' || *desc == ' ') {
                desc++;
            }
        }
        g_string_append_printf(out, "%s%s: %s", out->len ? "\n" : "", name,
                               *desc ? desc : "workspace skill");
    }
    closedir(d);
    if (!out->len) {
        g_string_free(out, true);
        return NULL;
    }
    return g_string_free(out, false);
}

char *tool_execute(ToolContext *tc, const Block *block, const char **kind) {
    tc->step++;
    const char *n = block->name;
    const char *arg = block->argument ? block->argument : "";
    const char *body = block->body ? block->body->str : "";

    if (g_str_equal(n, "read")) {
        return do_read(tc, arg, kind);
    }
    if (g_str_equal(n, "write")) {
        return do_write(tc, arg, body, kind);
    }
    if (g_str_equal(n, "edit")) {
        return do_edit(tc, arg, body, kind);
    }
    if (g_str_equal(n, "patch")) {
        return do_patch(tc, arg, body, kind);
    }
    if (g_str_equal(n, "find")) {
        return do_find(tc, arg, kind);
    }
    if (g_str_equal(n, "grep")) {
        return do_grep(tc, arg, body, kind);
    }
    if (g_str_equal(n, "mv")) {
        return do_mv(tc, arg, kind);
    }
    if (g_str_equal(n, "rm")) {
        return do_rm(tc, arg, kind);
    }
    if (g_str_equal(n, "bash")) {
        return do_bash(tc, arg, body, kind);
    }
    if (g_str_equal(n, "bg")) {
        return do_bg(tc, arg, body, kind);
    }
    if (g_str_equal(n, "bglog")) {
        return do_bglog(tc, arg, kind);
    }
    if (g_str_equal(n, "bgkill")) {
        return do_bgkill(tc, arg, kind);
    }
    if (g_str_equal(n, "look")) {
        return do_look(tc, arg, kind);
    }
    if (g_str_equal(n, "fetch")) {
        return do_fetch(tc, arg, kind);
    }
    if (g_str_equal(n, "skill")) {
        return do_skill(tc, arg, kind);
    }
    *kind = "err";
    return g_strdup_printf("%s unavailable: command is not enabled in this runtime", n);
}
