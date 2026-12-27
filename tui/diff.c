#include "ui.h"
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <signal.h>
#include <sys/wait.h>
#endif

// Read only the index, on demand. Never invoke a pager, external diff, textconv or shell.
// Nonblocking reads let the user scroll, resize, or leave while Git is producing the patch.
static void stop_job(DiffJob *d) {
    if (!d->pid) {
        return;
    }
#ifdef _WIN32
    TerminateProcess((HANDLE)d->pid, 1);
    WaitForSingleObject((HANDLE)d->pid, 1000);
#else
    kill(d->pid, SIGKILL);
    while (waitpid(d->pid, NULL, 0) < 0 && errno == EINTR) {
    }
#endif
    close(d->fd);
    g_spawn_close_pid(d->pid);
    d->pid = (GPid)0;
}
void diff_file_info_free(gpointer data) {
    DiffFileInfo *f = data;
    if (!f) {
        return;
    }
    g_free(f->path);
    g_free(f->patch);
    g_free(f);
}

static void diff_flush_file(GPtrArray *out, GString **patch, char **path, int *added,
                            int *removed) {
    if (!*patch || (*patch)->len == 0) {
        return;
    }
    DiffFileInfo *f = g_new0(DiffFileInfo, 1);
    f->path = g_strdup((*path && **path) ? *path : "(workspace diff)");
    f->patch = g_string_free(*patch, false);
    f->added = *added;
    f->removed = *removed;
    g_ptr_array_add(out, f);
    *patch = NULL;
    g_clear_pointer(path, g_free);
    *added = 0;
    *removed = 0;
}

GPtrArray *diff_parse_files(const char *text) {
    GPtrArray *out = g_ptr_array_new_with_free_func(diff_file_info_free);
    if (!text || !*text) {
        return out;
    }
    GString *patch = NULL;
    char *path = NULL;
    int added = 0, removed = 0;
    g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
    for (char **lp = lines; lp && *lp; lp++) {
        const char *line = *lp;
        size_t llen = strlen(line);
        g_autofree char *line_clean = NULL;
        if (llen > 0 && line[llen - 1] == '\r') {
            line_clean = g_strndup(line, llen - 1);
            line = line_clean;
        }
        const char *dm = NULL;
        if (g_str_has_prefix(line, "diff --git a/") && (dm = strstr(line, " b/"))) {
            diff_flush_file(out, &patch, &path, &added, &removed);
            patch = g_string_new(NULL);
            g_free(path);
            path = g_strdup(dm + 3);
        } else if (g_str_has_prefix(line, "+++ ") && !path) {
            const char *p = line + 4;
            if (g_str_has_prefix(p, "b/")) {
                p += 2;
            }
            path = g_strdup(p);
        }
        if (!patch) {
            patch = g_string_new(NULL);
        }
        g_string_append_printf(patch, "%s\n", line);
        if (line[0] == '+' && !g_str_has_prefix(line, "+++")) {
            added++;
        } else if (line[0] == '-' && !g_str_has_prefix(line, "---")) {
            removed++;
        }
    }
    diff_flush_file(out, &patch, &path, &added, &removed);
    if (patch) {
        g_string_free(patch, true);
    }
    g_free(path);
    if (out->len == 0) {
        DiffFileInfo *f = g_new0(DiffFileInfo, 1);
        f->path = g_strdup("(workspace diff)");
        f->patch = g_strdup(text);
        for (const char *p = text; *p; p++) {
            if (*p == '\n' && p[1] == '+' && p[2] != '+') {
                f->added++;
            } else if (*p == '\n' && p[1] == '-' && p[2] != '-') {
                f->removed++;
            }
        }
        g_ptr_array_add(out, f);
    }
    return out;
}

void diff_close(DiffJob *d) {
    stop_job(d);
    if (d->bytes) {
        g_string_free(d->bytes, true);
    }
    g_free(d->text);
    *d = (DiffJob){0};
}
void diff_start(DiffJob *d, const char *root) {
    diff_close(d);
    // Check if HEAD exists so we can show both staged + unstaged edits; fall back to --cached
    // on an unborn branch.
    int head_status = 0;
    char *head_argv[] = {"git", "rev-parse", "--verify", "HEAD", NULL};
    bool has_head =
        g_spawn_sync(root, head_argv, NULL,
                     G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                     NULL, NULL, NULL, NULL, &head_status, NULL) &&
        g_spawn_check_wait_status(head_status, NULL);
    char *args[] = {"git",
                    "--no-pager",
                    "--no-optional-locks",
                    "-c",
                    "core.fsmonitor=false",
                    "diff",
                    has_head ? "HEAD" : "--cached",
                    "--no-ext-diff",
                    "--no-textconv",
                    "--no-color",
                    "--no-renames",
                    "--relative",
                    "--ignore-submodules=all",
                    "--",
                    ".",
                    ":(exclude,glob)**/.env",
                    ":(exclude,glob)**/.env.*",
                    ":(exclude,glob)**/.env/**",
                    ":(exclude,glob)**/.env.*/**",
                    ":(exclude,glob)**/.colosseum/**",
                    NULL};
    // Do not inherit an unrelated GIT_DIR, alternate index, or injected command options.
    g_autofree char *path =
        g_strdup_printf("PATH=%s", g_getenv("PATH") ? g_getenv("PATH") : "/usr/bin:/bin");
#ifdef _WIN32
    const char *null_cfg = "GIT_CONFIG_GLOBAL=NUL";
#else
    const char *null_cfg = "GIT_CONFIG_GLOBAL=/dev/null";
#endif
    char *env[] = {path,
                   "GIT_CONFIG_NOSYSTEM=1",
                   (char *)null_cfg,
                   "GIT_NO_LAZY_FETCH=1",
                   "GIT_TERMINAL_PROMPT=0",
                   "LC_ALL=C",
                   NULL};
    if (!g_spawn_async_with_pipes(root, args, env,
                                  G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD |
                                      G_SPAWN_STDERR_TO_DEV_NULL,
                                  NULL, NULL, &d->pid, NULL, &d->fd, NULL, NULL)) {
        d->text = g_strdup("Git is unavailable. Install Git to inspect staged changes.");
        return;
    }
#ifndef _WIN32
    if (fcntl(d->fd, F_SETFL, O_NONBLOCK) < 0) {
        stop_job(d);
        d->text = g_strdup("Could not read the staged diff.");
        return;
    }
#endif
    d->bytes = g_string_new(NULL);
    d->deadline = g_get_monotonic_time() + 5000000;
}
bool diff_tick(DiffJob *d, gint64 now) {
    if (!d->pid) {
        return false;
    }
    char buf[8192];
    ssize_t n = 0;
#ifdef _WIN32
    HANDLE hpipe = (HANDLE)_get_osfhandle(d->fd);
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(hpipe, NULL, 0, NULL, &avail, NULL)) {
            n = 0;
            break;
        }
        if (avail == 0) {
            n = -1;
            errno = EAGAIN;
            break;
        }
        DWORD to_read = avail < sizeof buf ? avail : (DWORD)sizeof buf;
        n = read(d->fd, buf, (unsigned int)to_read);
        if (n <= 0) {
            break;
        }
        g_string_append_len(d->bytes, buf, n);
        if (d->bytes->len >= MESSAGE_LIMIT) {
            g_string_truncate(d->bytes, MESSAGE_LIMIT);
            g_string_append(d->bytes, "\n… Preview limited to 256 KiB.");
            d->text = g_utf8_make_valid(d->bytes->str, d->bytes->len);
            stop_job(d);
            return true;
        }
    }
#else
    while ((n = read(d->fd, buf, sizeof buf)) > 0) {
        g_string_append_len(d->bytes, buf, n);
        if (d->bytes->len >= MESSAGE_LIMIT) {
            g_string_truncate(d->bytes, MESSAGE_LIMIT);
            g_string_append(d->bytes, "\n… Preview limited to 256 KiB.");
            d->text = g_utf8_make_valid(d->bytes->str, d->bytes->len);
            stop_job(d);
            return true;
        }
    }
#endif
    if (now >= d->deadline) {
        stop_job(d);
        d->text = g_strdup("Git timed out. Reopen this view to retry.");
        return true;
    }
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
#ifdef _WIN32
        if (WaitForSingleObject((HANDLE)d->pid, 0) != WAIT_OBJECT_0) {
            return false;
        }
        // Process exited; drain any remaining bytes before finishing.
        n = 0;
#else
        return false;
#endif
    }
#ifdef _WIN32
    DWORD wait_res = WaitForSingleObject((HANDLE)d->pid, 0);
    if (wait_res != WAIT_OBJECT_0) {
        return false;
    }
    HANDLE hpipe_tail = (HANDLE)_get_osfhandle(d->fd);
    if (hpipe_tail != INVALID_HANDLE_VALUE) {
        for (int tries = 0; tries < 64 && d->bytes->len < 2 * 1024 * 1024; tries++) {
            DWORD avail = 0;
            if (!PeekNamedPipe(hpipe_tail, NULL, 0, NULL, &avail, NULL) || avail == 0) {
                break;
            }
            char tail[4096];
            int want = (int)MIN((size_t)avail, sizeof tail);
            int rn = read(d->fd, tail, (unsigned)want);
            if (rn <= 0) {
                break;
            }
            g_string_append_len(d->bytes, tail, rn);
        }
    }
    DWORD exit_code = 1;
    GetExitCodeProcess((HANDLE)d->pid, &exit_code);
    close(d->fd);
    g_spawn_close_pid(d->pid);
    d->pid = (GPid)0;
    if (n < 0 || exit_code != 0) {
        d->text = g_strdup("Staged diff unavailable. Open a Git workspace to use this view.");
    } else if (!d->bytes->len) {
        d->text = g_strdup("No staged changes in this workspace.");
    } else {
        d->text = g_utf8_make_valid(d->bytes->str, d->bytes->len);
    }
    return true;
#else
    int status = 0;
    pid_t result = waitpid(d->pid, &status, WNOHANG);
    if (!result || (result < 0 && errno == EINTR)) {
        return false;
    }
    close(d->fd);
    g_spawn_close_pid(d->pid);
    d->pid = 0;
    if (n < 0 || result < 0 || !WIFEXITED(status) || WEXITSTATUS(status)) {
        d->text = g_strdup("Staged diff unavailable. Open a Git workspace to use this view.");
    } else if (!d->bytes->len) {
        d->text = g_strdup("No staged changes in this workspace.");
    } else {
        d->text = g_utf8_make_valid(d->bytes->str, d->bytes->len);
    }
    return true;
#endif
}
