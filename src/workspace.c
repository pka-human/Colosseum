#include "arena.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char *failure(const char **kind, const char *code, const char *detail) {
    *kind = "err";
    return g_strdup_printf("read %s: %s", code, detail);
}
static bool hidden(const char *part) {
    return !strcmp(part, ".git") || !strcmp(part, ".colosseum") || !strcmp(part, ".env") ||
           g_str_has_prefix(part, ".env.");
}
static bool allowed_colosseum_subdir(const char *part) {
    return !strcmp(part, "tmp") || !strcmp(part, "sketchpad");
}
// Pin each directory while descending. A symlink substitution cannot redirect the next open.
static int open_relative(int root, const char *path) {
    if (*path == '/' || !*path) {
        errno = EACCES;
        return -1;
    }
    g_auto(GStrv) parts = g_strsplit(path, "/", -1);
    int fd = openat(root, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    bool in_colosseum = false;
    for (int i = 0; fd >= 0 && parts[i]; i++) {
        const char *part = parts[i];
        if (!*part || !strcmp(part, ".")) {
            continue;
        }
        if (!strcmp(part, "..")) {
            close(fd);
            errno = EACCES;
            return -1;
        }
        if (in_colosseum) {
            // Only .colosseum/tmp and .colosseum/sketchpad are accessible to the agent.
            if (!allowed_colosseum_subdir(part)) {
                close(fd);
                errno = EACCES;
                return -1;
            }
            in_colosseum = false;
        } else if (!strcmp(part, ".colosseum")) {
            if (!parts[i + 1]) {
                close(fd);
                errno = EACCES;
                return -1;
            }
            in_colosseum = true;
        } else if (hidden(part)) {
            close(fd);
            errno = EACCES;
            return -1;
        }
        int next = openat(fd, part,
                          O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC |
                              (parts[i + 1] ? O_DIRECTORY : 0));
        int saved = errno;
        close(fd);
        fd = next;
        errno = saved;
    }
    return fd;
}
static int by_name(gconstpointer a, gconstpointer b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}
static char *directory(int fd, const char *path, const char **kind) {
    DIR *dir = fdopendir(fd);
    if (!dir) {
        close(fd);
        return failure(kind, "io", g_strerror(errno));
    }
    g_autoptr(GPtrArray) entries = g_ptr_array_new_with_free_func(g_free);
    struct dirent *e;
    errno = 0;
    while ((e = readdir(dir))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || hidden(e->d_name)) {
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
    int fd = open_relative(root, path);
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
    const size_t max = 2 * 1024 * 1024;
    g_autoptr(GByteArray) bytes = g_byte_array_new();
    unsigned char buf[8192];
    ssize_t n;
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

char *workspace_write(int root, const char *argument, const char *body, const char **kind) {
    *kind = "out";
    if (!argument || !*argument || *argument == '/') {
        return write_failure(kind, "denied", argument ? argument : "");
    }
    g_auto(GStrv) parts = g_strsplit(argument, "/", -1);
    int last = -1;
    for (int i = 0; parts[i]; i++) {
        if (*parts[i] && strcmp(parts[i], ".")) {
            last = i;
        }
    }
    if (last < 0) {
        return write_failure(kind, "denied", argument);
    }
    int dirfd = openat(root, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dirfd < 0) {
        return write_failure(kind, "io", argument);
    }
    bool in_colosseum = false;
    for (int i = 0; i < last; i++) {
        const char *part = parts[i];
        if (!*part || !strcmp(part, ".")) {
            continue;
        }
        if (!strcmp(part, "..")) {
            close(dirfd);
            return write_failure(kind, "denied", argument);
        }
        if (in_colosseum) {
            if (!allowed_colosseum_subdir(part)) {
                close(dirfd);
                return write_failure(kind, "denied", argument);
            }
            in_colosseum = false;
        } else if (!strcmp(part, ".colosseum")) {
            in_colosseum = true;
        } else if (hidden(part)) {
            close(dirfd);
            return write_failure(kind, "denied", argument);
        }
        if (mkdirat(dirfd, part, 0700) < 0 && errno != EEXIST) {
            close(dirfd);
            return write_failure(kind, "io", argument);
        }
        int next = openat(dirfd, part, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        close(dirfd);
        if (next < 0) {
            return write_failure(kind, "denied", argument);
        }
        dirfd = next;
    }
    const char *leaf = parts[last];
    if (!strcmp(leaf, "..") || in_colosseum || hidden(leaf)) {
        close(dirfd);
        return write_failure(kind, "denied", argument);
    }
    struct stat st;
    bool existed = fstatat(dirfd, leaf, &st, AT_SYMLINK_NOFOLLOW) == 0;
    if (existed && !S_ISREG(st.st_mode)) {
        close(dirfd);
        return write_failure(kind, "denied", argument);
    }
    int fd = openat(dirfd, leaf, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    close(dirfd);
    if (fd < 0) {
        return write_failure(kind, errno == ELOOP || errno == EACCES ? "denied" : "io", argument);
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
