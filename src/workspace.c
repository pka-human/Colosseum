#include "workspace.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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

static bool is_abs_path(const char *p) {
    if (!p || !*p) {
        return false;
    }
    if (p[0] == '/' || p[0] == '\\') {
        return true;
    }
#ifdef _WIN32
    if (g_ascii_isalpha(p[0]) && p[1] == ':') {
        return true;
    }
#endif
    return false;
}

#ifdef _WIN32
#define WIN_ROOT_BASE 10000
static GMutex g_win_roots_lock;
static GPtrArray *g_win_roots;

int workspace_open_root(const char *path) {
    if (!path || !*path || !g_file_test(path, G_FILE_TEST_IS_DIR)) {
        errno = ENOTDIR;
        return -1;
    }
    g_mutex_lock(&g_win_roots_lock);
    if (!g_win_roots) {
        g_win_roots = g_ptr_array_new();
    }
    int slot = -1;
    for (guint i = 0; i < g_win_roots->len; i++) {
        if (!g_win_roots->pdata[i]) {
            g_win_roots->pdata[i] = g_strdup(path);
            slot = (int)i;
            break;
        }
    }
    if (slot < 0) {
        slot = (int)g_win_roots->len;
        g_ptr_array_add(g_win_roots, g_strdup(path));
    }
    g_mutex_unlock(&g_win_roots_lock);
    return WIN_ROOT_BASE + slot;
}

void workspace_close_root(int root) {
    if (root < WIN_ROOT_BASE) {
        return;
    }
    guint idx = (guint)(root - WIN_ROOT_BASE);
    g_mutex_lock(&g_win_roots_lock);
    if (g_win_roots && idx < g_win_roots->len && g_win_roots->pdata[idx]) {
        g_free(g_win_roots->pdata[idx]);
        g_win_roots->pdata[idx] = NULL;
    }
    g_mutex_unlock(&g_win_roots_lock);
}

static char *win_resolve_path(int root, const char *expanded) {
    if (is_abs_path(expanded)) {
        return g_strdup(expanded);
    }
    if (root < WIN_ROOT_BASE) {
        errno = EBADF;
        return NULL;
    }
    guint idx = (guint)(root - WIN_ROOT_BASE);
    g_mutex_lock(&g_win_roots_lock);
    const char *base = (g_win_roots && idx < g_win_roots->len) ? g_win_roots->pdata[idx] : NULL;
    char *joined = base ? g_build_filename(base, expanded, NULL) : NULL;
    g_mutex_unlock(&g_win_roots_lock);
    if (!joined) {
        errno = EBADF;
    }
    return joined;
}
#else
static GMutex g_posix_roots_lock;
static GHashTable *g_posix_roots; // GINT_TO_POINTER(fd) -> char* canonical path

int workspace_open_root(const char *path) {
    if (!path || !*path) {
        errno = ENOENT;
        return -1;
    }
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0) {
        char *rp = realpath(path, NULL);
        char *stored = rp ? g_strdup(rp) : g_canonicalize_filename(path, NULL);
        free(rp);
        g_mutex_lock(&g_posix_roots_lock);
        if (!g_posix_roots) {
            g_posix_roots = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
        }
        g_hash_table_replace(g_posix_roots, GINT_TO_POINTER(fd), stored);
        g_mutex_unlock(&g_posix_roots_lock);
    }
    return fd;
}

void workspace_close_root(int root) {
    if (root >= 0) {
        g_mutex_lock(&g_posix_roots_lock);
        if (g_posix_roots) {
            g_hash_table_remove(g_posix_roots, GINT_TO_POINTER(root));
        }
        g_mutex_unlock(&g_posix_roots_lock);
        close(root);
    }
}

static char *posix_resolve_path(int root, const char *expanded) {
    if (is_abs_path(expanded)) {
        return g_strdup(expanded);
    }
    g_mutex_lock(&g_posix_roots_lock);
    const char *base = g_posix_roots ? g_hash_table_lookup(g_posix_roots, GINT_TO_POINTER(root))
                                     : NULL;
    char *joined = base ? g_build_filename(base, expanded, NULL) : NULL;
    g_mutex_unlock(&g_posix_roots_lock);
    return joined ? joined : g_strdup(expanded);
}
#endif

static char *failure(const char **kind, const char *code, const char *detail) {
    *kind = "err";
    return g_strdup_printf("read %s: %s", code, detail);
}
static bool is_secret_name(const char *part) {
    return g_ascii_strcasecmp(part, ".env") == 0 || g_ascii_strncasecmp(part, ".env.", 5) == 0;
}
static bool is_dir_hidden(const char *part) {
    return g_ascii_strcasecmp(part, ".git") == 0 ||
           g_ascii_strcasecmp(part, ".colosseum") == 0 || is_secret_name(part);
}
static bool allowed_colosseum_read(const char *part) {
    return g_ascii_strcasecmp(part, "tmp") == 0 || g_ascii_strcasecmp(part, "sketchpad") == 0 ||
           g_ascii_strcasecmp(part, "out") == 0 || g_ascii_strcasecmp(part, "run") == 0 ||
           g_ascii_strcasecmp(part, "skills") == 0 || g_ascii_strcasecmp(part, "reports") == 0;
}
static bool allowed_colosseum_write(const char *part) {
    return g_ascii_strcasecmp(part, "tmp") == 0 || g_ascii_strcasecmp(part, "sketchpad") == 0;
}

static char *expand_tilde(const char *path) {
    if (!path) {
        return g_strdup("");
    }
    if (path[0] == '~' && (path[1] == '/' || path[1] == '\\' || path[1] == '\0')) {
        const char *home = g_get_home_dir();
        if (home && *home) {
            return g_strconcat(home, path + 1, NULL);
        }
    }
#ifdef _WIN32
    // Normalize MSYS2 / Git Bash drive paths like `/c/Users/...` -> `C:/Users/...`
    // so &read/&write/&edit agree with MSYS2 bash.exe instead of writing to `C:\c\...`.
    if ((path[0] == '/' || path[0] == '\\') && g_ascii_isalpha(path[1]) &&
        (path[2] == '/' || path[2] == '\\' || path[2] == '\0')) {
        return g_strdup_printf("%c:%s", g_ascii_toupper(path[1]), path[2] ? path + 2 : "/");
    }
    if (g_ascii_isalpha(path[0]) && path[1] == ':') {
        char *out = g_strdup(path);
        out[0] = (char)g_ascii_toupper(out[0]);
        return out;
    }
#endif
    return g_strdup(path);
}

static char *canonicalize_lexical_path(const char *path) {
    if (!path || !*path) {
        return g_strdup("");
    }
    g_autofree char *norm = g_strdup(path);
    for (char *q = norm; *q; q++) {
        if (*q == '\\') {
            *q = '/';
        }
    }
    g_autofree char *prefix = g_strdup("");
    bool is_abs = false;
    const char *rest = norm;
#ifdef _WIN32
    if (g_ascii_isalpha(rest[0]) && rest[1] == ':') {
        g_free(prefix);
        if (rest[2] == '/') {
            prefix = g_strdup_printf("%c:/", g_ascii_toupper(rest[0]));
            is_abs = true;
            rest += 3;
        } else {
            prefix = g_strdup_printf("%c:", g_ascii_toupper(rest[0]));
            rest += 2;
        }
    } else if (rest[0] == '/' && rest[1] == '/') {
        g_free(prefix);
        prefix = g_strdup("//");
        is_abs = true;
        rest += 2;
    } else if (rest[0] == '/') {
        g_free(prefix);
        prefix = g_strdup("/");
        is_abs = true;
        rest += 1;
    }
#else
    if (rest[0] == '/') {
        g_free(prefix);
        prefix = g_strdup("/");
        is_abs = true;
        rest += 1;
    }
#endif
    g_autoptr(GPtrArray) stack = g_ptr_array_new_with_free_func(g_free);
    g_auto(GStrv) parts = g_strsplit(rest, "/", -1);
    for (int i = 0; parts[i]; i++) {
        const char *pt = parts[i];
        if (!*pt || g_str_equal(pt, ".")) {
            continue;
        }
        if (g_str_equal(pt, "..")) {
            if (stack->len > 0 && !g_str_equal(stack->pdata[stack->len - 1], "..")) {
                g_ptr_array_remove_index(stack, stack->len - 1);
            } else if (!is_abs) {
                g_ptr_array_add(stack, g_strdup(".."));
            }
            continue;
        }
        g_ptr_array_add(stack, g_strdup(pt));
    }
    GString *out = g_string_new(prefix);
    for (guint i = 0; i < stack->len; i++) {
        if (i > 0) {
            g_string_append_c(out, '/');
        }
        g_string_append(out, stack->pdata[i]);
    }
    if (out->len == 0) {
        g_string_append_c(out, '.');
    }
    return g_string_free(out, false);
}

static char *resolve_symlink_target_best_effort(const char *path) {
    if (!path || !*path) {
        return NULL;
    }
#ifdef _WIN32
    g_autofree gunichar2 *wp = g_utf8_to_utf16(path, -1, NULL, NULL, NULL);
    if (!wp) {
        return NULL;
    }
    HANDLE h = CreateFileW((LPCWSTR)wp, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        return NULL;
    }
    wchar_t buf[MAX_PATH * 4];
    DWORD n = GetFinalPathNameByHandleW(h, buf, (DWORD)G_N_ELEMENTS(buf), FILE_NAME_NORMALIZED);
    CloseHandle(h);
    if (n == 0 || n >= G_N_ELEMENTS(buf)) {
        return NULL;
    }
    const wchar_t *p = buf;
    if (wcsncmp(p, L"\\\\?\\", 4) == 0 && g_ascii_isalpha((char)p[4]) && p[5] == L':') {
        p += 4;
    }
    return g_utf16_to_utf8((const gunichar2 *)p, -1, NULL, NULL, NULL);
#else
    char *rp = realpath(path, NULL);
    if (!rp) {
        return NULL;
    }
    char *g = g_strdup(rp);
    free(rp);
    return g;
#endif
}

static bool check_path_segments_policy(const char *canon, bool for_write) {
    if (!canon || !*canon) {
        return false;
    }
    g_auto(GStrv) parts = g_strsplit_set(canon, "/\\", -1);
    for (int i = 0; parts[i]; i++) {
        const char *part = parts[i];
        if (!*part || g_str_equal(part, ".")) {
            continue;
        }
#ifdef _WIN32
        if (g_ascii_isalpha(part[0]) && part[1] == ':' && part[2] != '\0') {
            part += 2;
        }
#endif
        if (is_secret_name(part)) {
            return false;
        }
        if (g_ascii_strcasecmp(part, ".git") == 0) {
            return false;
        }
        if (g_ascii_strcasecmp(part, ".colosseum") == 0) {
            const char *sub = parts[i + 1];
            if (!sub || !*sub) {
                return false;
            }
            if (for_write ? !allowed_colosseum_write(sub) : !allowed_colosseum_read(sub)) {
                return false;
            }
        }
    }
    return true;
}

// Validate path components against internal harness/secret rules after normalizing `..` and symlinks.
static bool check_path_policy(const char *path, bool for_write) {
    if (!path || !*path) {
        return false;
    }
    g_autofree char *canon = canonicalize_lexical_path(path);
    if (!check_path_segments_policy(canon, for_write)) {
        return false;
    }
    g_autofree char *real = resolve_symlink_target_best_effort(path);
    if (real) {
        g_autofree char *real_canon = canonicalize_lexical_path(real);
        if (!check_path_segments_policy(real_canon, for_write)) {
            return false;
        }
    } else {
        // If target doesn't exist yet, resolve deepest existing parent directory and re-append
        // the non-existent tail so symlinked parent directories cannot bypass policy.
        g_autofree char *probe = g_strdup(canon);
        g_autofree char *tail = g_strdup("");
        for (int depth = 0; depth < 32; depth++) {
            g_autofree char *parent = g_path_get_dirname(probe);
            if (!parent || g_str_equal(parent, probe)) {
                break;
            }
            g_autofree char *base = g_path_get_basename(probe);
            g_autofree char *new_tail =
                *tail ? g_strconcat(base, "/", tail, NULL) : g_strdup(base);
            g_autofree char *preal = resolve_symlink_target_best_effort(parent);
            if (preal) {
                g_autofree char *pcanon = canonicalize_lexical_path(preal);
                g_autofree char *combined =
                    *new_tail ? g_strconcat(pcanon, "/", new_tail, NULL) : g_strdup(pcanon);
                g_autofree char *comb_canon = canonicalize_lexical_path(combined);
                if (!check_path_segments_policy(comb_canon, for_write)) {
                    return false;
                }
                break;
            }
            g_free(tail);
            tail = g_steal_pointer(&new_tail);
            g_free(probe);
            probe = g_steal_pointer(&parent);
        }
    }
    return true;
}

static int by_name(gconstpointer a, gconstpointer b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}
static char *read_dir_stream(DIR *dir, const char *path, const char **kind) {
    g_autoptr(GPtrArray) entries = g_ptr_array_new_with_free_func(g_free);
    struct dirent *e;
    errno = 0;
    while ((e = readdir(dir))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || is_dir_hidden(e->d_name)) {
            continue;
        }
        if (entries->len == 10000) {
            closedir(dir);
            return failure(kind, "limit", "directory exceeds 10000 entries");
        }
        g_autofree char *utf = g_utf8_make_valid(e->d_name, -1);
        for (char *p = utf; *p; p++) {
            if ((unsigned char)*p < 32 || *p == 127) {
                *p = '?';
            }
        }
        const char *bare = utf + strspn(utf, "\\");
        g_ptr_array_add(
            entries,
            g_strdup_printf("%s%s", *bare == '&' || g_str_has_prefix(bare, "§") ? "\\" : "", utf));
    }
    int err = errno;
    closedir(dir);
    if (err) {
        return failure(kind, "io", g_strerror(err));
    }
    g_ptr_array_sort(entries, by_name);
    GString *out = g_string_new(NULL);
    g_string_append_printf(out, "read %s: %u entries", path, entries->len);
    for (guint i = 0; i < MIN(entries->len, 100u); i++) {
        g_string_append_printf(out, "\n%s", (char *)entries->pdata[i]);
    }
    if (entries->len > 100) {
        g_string_append(out, "\n… (first 100 entries)");
    }
    return g_string_free(out, false);
}

#ifndef _WIN32
static int open_path(int root, const char *raw_path) {
    g_autofree char *expanded = expand_tilde(raw_path);
    g_autofree char *policy_path = posix_resolve_path(root, expanded);
    if (!check_path_policy(policy_path, false)) {
        errno = EACCES;
        return -1;
    }
    if (expanded[0] == '/') {
        return open(expanded, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    }
    return openat(root, expanded, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
}

static char *directory(int fd, const char *path, const char **kind) {
    DIR *dir = fdopendir(fd);
    if (!dir) {
        close(fd);
        return failure(kind, "io", g_strerror(errno));
    }
    return read_dir_stream(dir, path, kind);
}
#endif

char *workspace_read(int root, const char *argument, const char **kind) {
    *kind = "out";
    g_autofree char *path = g_strdup(argument);
    unsigned long first = 1, last = G_MAXINT;
    char *colon = strrchr(path, ':');
    if (colon && g_ascii_isdigit(colon[1])) {
        char *dash, *end;
        unsigned long n = strtoul(colon + 1, &dash, 10);
        if (*dash == '-' && g_ascii_isdigit(dash[1])) {
            unsigned long m = strtoul(dash + 1, &end, 10);
            if (!*end) {
                if (!n || m < n || m > G_MAXINT) {
                    return failure(kind, "range", "invalid line range");
                }
                *colon = '\0';
                first = n;
                last = m;
            }
        }
    }
#ifdef _WIN32
    g_autofree char *expanded = expand_tilde(path);
    g_autofree char *full = win_resolve_path(root, expanded);
    if (!full || !check_path_policy(full, false)) {
        return failure(kind, "denied", path);
    }
    struct stat st;
    if (stat(full, &st) < 0) {
        return failure(kind, errno == ENOENT ? "notfound" : "denied", path);
    }
    if (S_ISDIR(st.st_mode)) {
        DIR *dir = opendir(full);
        if (!dir) {
            return failure(kind, "io", g_strerror(errno));
        }
        return read_dir_stream(dir, path, kind);
    }
    if (!S_ISREG(st.st_mode)) {
        return failure(kind, "denied", "expected a regular file or directory");
    }
    int fd = open(full, O_RDONLY | O_BINARY);
    if (fd < 0) {
        return failure(kind, errno == ENOENT ? "notfound" : "denied", path);
    }
#else
    int fd = open_path(root, path);
    if (fd < 0) {
        return failure(kind, errno == ENOENT ? "notfound" : "denied", path);
    }
    struct stat st;
    if (fstat(fd, &st) < 0) {
        close(fd);
        return failure(kind, "io", path);
    }
    if (S_ISDIR(st.st_mode)) {
        return directory(fd, path, kind);
    }
    if (!S_ISREG(st.st_mode)) {
        close(fd);
        return failure(kind, "denied", "expected a regular file or directory");
    }
#endif
    const size_t max = 2 * 1024 * 1024;
    g_autoptr(GByteArray) bytes = g_byte_array_new();
    unsigned char buf[8192];
    ssize_t n = 0;
    while (bytes->len <= max) {
        n = read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            break;
        }
        g_byte_array_append(bytes, buf, (guint)n);
    }
    close(fd);
    if (bytes->len > max) {
        return failure(kind, "limit", "file exceeds 2 MiB");
    }
    if (n < 0) {
        return failure(kind, "io", path);
    }
    if (bytes->len && memchr(bytes->data, 0, bytes->len)) {
        return failure(kind, "binary", path);
    }
    if (bytes->len && !g_utf8_validate((char *)bytes->data, bytes->len, NULL)) {
        return failure(kind, "encoding", path);
    }
    g_byte_array_append(bytes, (const guint8 *)"", 1);
    char *p = (char *)bytes->data;
    GString *out = g_string_new(NULL);
    g_string_append_printf(out, "read %s", path);
    unsigned long line = 0, shown = 0, next = 0;
    size_t characters = 0;
    while (*p) {
        char *end = strchr(p, '\n');
        if (end) {
            *end = 0;
        }
        // CRLF files: keep the line content, not the carriage return.
        size_t plen = strlen(p);
        if (plen && p[plen - 1] == '\r') {
            p[plen - 1] = 0;
        }
        line++;
        if (line >= first && line <= last) {
            glong length = g_utf8_strlen(p, -1);
            size_t display = MIN(length, 2000) + (length > 2000);
            if (!next && (shown == 300 || characters + display > 20000)) {
                next = line;
            }
            if (!next) {
                if (length > 2000) {
                    *g_utf8_offset_to_pointer(p, 2000) = 0;
                }
                g_string_append_printf(out, "\n%lu\t%s%s", line, p, length > 2000 ? "…" : "");
                shown++;
                characters += display;
            }
        }
        if (!end) {
            break;
        }
        p = end + 1;
    }
    g_autofree char *header = g_strdup_printf(" lines=%lu-%lu/%lu", shown ? first : 0,
                                              shown ? first + shown - 1 : 0, line);
    g_string_insert(out, 5 + (gssize)strlen(path), header);
    if (next) {
        g_string_append_printf(out, "\n… next=%lu", next);
    }
    return g_string_free(out, false);
}

static char *write_failure(const char **kind, const char *code, const char *detail) {
    *kind = "err";
    return g_strdup_printf("write %s: %s", code, detail);
}

#ifndef _WIN32
static bool mkdir_parents_at(int root, const char *rel_dir) {
    if (!rel_dir || !*rel_dir || !strcmp(rel_dir, ".")) {
        return true;
    }
    g_auto(GStrv) parts = g_strsplit(rel_dir, "/", -1);
    GString *acc = g_string_new(NULL);
    for (int i = 0; parts[i]; i++) {
        if (!*parts[i] || !strcmp(parts[i], ".")) {
            continue;
        }
        if (acc->len) {
            g_string_append_c(acc, '/');
        }
        g_string_append(acc, parts[i]);
        if (strcmp(parts[i], "..") != 0) {
            if (mkdirat(root, acc->str, 0755) < 0 && errno != EEXIST) {
                g_string_free(acc, true);
                return false;
            }
        }
    }
    g_string_free(acc, true);
    return true;
}
#endif

char *workspace_write(int root, const char *argument, const char *body, const char **kind) {
    *kind = "out";
    g_autofree char *expanded = expand_tilde(argument);
    struct stat st;
    bool existed = false;
    int fd = -1;
#ifdef _WIN32
    g_autofree char *full = win_resolve_path(root, expanded);
    if (!full || !check_path_policy(full, true)) {
        return write_failure(kind, "denied", argument ? argument : "");
    }
    g_autofree char *parent = g_path_get_dirname(full);
    if (g_mkdir_with_parents(parent, 0755) < 0) {
        return write_failure(kind, "io", argument);
    }
    g_autofree gunichar2 *wfull = g_utf8_to_utf16(full, -1, NULL, NULL, NULL);
    if (wfull) {
        DWORD attr = GetFileAttributesW((LPCWSTR)wfull);
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            return write_failure(kind, "denied", argument);
        }
    }
    existed = stat(full, &st) == 0;
    if (existed && !S_ISREG(st.st_mode)) {
        return write_failure(kind, "denied", argument);
    }
    fd = open(full, O_WRONLY | O_CREAT | O_TRUNC | O_BINARY, 0644);
#else
    g_autofree char *policy_path = posix_resolve_path(root, expanded);
    if (!check_path_policy(policy_path, true)) {
        return write_failure(kind, "denied", argument ? argument : "");
    }
    bool is_abs = is_abs_path(expanded);
    g_autofree char *parent = g_path_get_dirname(expanded);
    if (is_abs) {
        if (g_mkdir_with_parents(parent, 0755) < 0) {
            return write_failure(kind, "io", argument);
        }
    } else {
        if (!mkdir_parents_at(root, parent)) {
            return write_failure(kind, "io", argument);
        }
    }
    existed = (is_abs ? lstat(expanded, &st) : fstatat(root, expanded, &st, AT_SYMLINK_NOFOLLOW)) == 0;
    if (existed && !S_ISREG(st.st_mode)) {
        return write_failure(kind, "denied", argument);
    }
    fd = is_abs ? open(expanded, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644)
                : openat(root, expanded, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
#endif
    if (fd < 0) {
        return write_failure(kind, errno == EACCES ? "denied" : "io", argument);
    }
    const char *text = body ? body : "";
    size_t len = strlen(text);
    bool add_nl = len > 0 && text[len - 1] != '\n';
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, text + off, len - off);
        if (w < 0 && errno == EINTR) {
            continue;
        }
        if (w <= 0) {
            close(fd);
            return write_failure(kind, "io", argument);
        }
        off += (size_t)w;
    }
    if (add_nl) {
        if (write(fd, "\n", 1) != 1) {
            close(fd);
            return write_failure(kind, "io", argument);
        }
    }
    close(fd);
    unsigned long lines = 0;
    for (size_t i = 0; i < len; i++) {
        if (text[i] == '\n') {
            lines++;
        }
    }
    if (add_nl) {
        lines++;
    }
    return g_strdup_printf("write %s: %s, %lu lines", argument, existed ? "updated" : "created",
                           lines);
}

static bool matches_exclude_entry(const char *line, const char *rel_dir) {
    // Match rel_dir (without trailing slash) with optional leading/trailing '/'.
    if (!line || !*line || !rel_dir || !*rel_dir) {
        return false;
    }
    if (line[0] == '/') {
        line++;
    }
    size_t rlen = strlen(rel_dir);
    if (strncmp(line, rel_dir, rlen) != 0) {
        return false;
    }
    return line[rlen] == '\0' || (line[rlen] == '/' && line[rlen + 1] == '\0');
}

void workspace_ensure_git_exclude(const char *workspace_root) {
    static GMutex lock;
    static const char *const header = "# Colosseum local scratch (auto-added)";
    static const char *const dirs[] = {".colosseum/tmp", ".colosseum/sketchpad",
                                       ".colosseum/reports"};

    if (!workspace_root || !*workspace_root) {
        return;
    }
    g_autofree char *dot_git = g_build_filename(workspace_root, ".git", NULL);
    g_autofree char *git_dir = NULL;
    if (g_file_test(dot_git, G_FILE_TEST_IS_DIR)) {
        git_dir = g_steal_pointer(&dot_git);
    } else if (g_file_test(dot_git, G_FILE_TEST_IS_REGULAR)) {
        g_autofree char *contents = NULL;
        if (!g_file_get_contents(dot_git, &contents, NULL, NULL) || !contents) {
            return;
        }
        g_auto(GStrv) lines = g_strsplit(contents, "\n", -1);
        for (guint i = 0; lines && lines[i]; i++) {
            char *trimmed = g_strstrip(lines[i]);
            if (g_ascii_strncasecmp(trimmed, "gitdir:", 7) == 0) {
                char *gd = g_strstrip(trimmed + 7);
                if (*gd) {
                    git_dir = is_abs_path(gd) ? g_strdup(gd)
                                              : g_build_filename(workspace_root, gd, NULL);
                }
                break;
            }
        }
        if (!git_dir || !g_file_test(git_dir, G_FILE_TEST_IS_DIR)) {
            return;
        }
    } else {
        return;
    }

    g_mutex_lock(&lock);
    g_autofree char *info_dir = g_build_filename(git_dir, "info", NULL);
    if (g_mkdir_with_parents(info_dir, 0755) != 0) {
        g_mutex_unlock(&lock);
        return;
    }
    g_autofree char *exclude_path = g_build_filename(info_dir, "exclude", NULL);
    g_autofree char *existing = NULL;
    gsize existing_len = 0;
    (void)g_file_get_contents(exclude_path, &existing, &existing_len, NULL);

    bool has_header = false;
    bool has_dir[G_N_ELEMENTS(dirs)] = {false, false, false};
    bool all_excluded = false;
    if (existing && *existing) {
        g_auto(GStrv) lines = g_strsplit(existing, "\n", -1);
        for (guint i = 0; lines && lines[i]; i++) {
            char *trimmed = g_strstrip(lines[i]);
            if (!*trimmed) {
                continue;
            }
            if (strcmp(trimmed, header) == 0) {
                has_header = true;
                continue;
            }
            if (matches_exclude_entry(trimmed, ".colosseum")) {
                all_excluded = true;
                break;
            }
            for (size_t d = 0; d < G_N_ELEMENTS(dirs); d++) {
                if (matches_exclude_entry(trimmed, dirs[d])) {
                    has_dir[d] = true;
                }
            }
        }
    }
    if (all_excluded || (has_dir[0] && has_dir[1] && has_dir[2])) {
        g_mutex_unlock(&lock);
        return;
    }

    g_autoptr(GString) out = g_string_new(existing ? existing : "");
    if (out->len > 0 && out->str[out->len - 1] != '\n') {
        g_string_append_c(out, '\n');
    }
    if (!has_header) {
        g_string_append_printf(out, "%s\n", header);
    }
    for (size_t d = 0; d < G_N_ELEMENTS(dirs); d++) {
        if (!has_dir[d]) {
            g_string_append_printf(out, "%s/\n", dirs[d]);
        }
    }
    (void)g_file_set_contents(exclude_path, out->str, (gssize)out->len, NULL);
    g_mutex_unlock(&lock);
}
