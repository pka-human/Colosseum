#include "ui.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

// Read only the index, on demand. Never invoke a pager, external diff, textconv or shell.
// Nonblocking reads let the user scroll, resize, or leave while Git is producing the patch.
static void stop_job(DiffJob *d) {
    if (!d->pid) {
        return;
    }
    kill(d->pid, SIGKILL);
    while (waitpid(d->pid, NULL, 0) < 0 && errno == EINTR) {
    }
    close(d->fd);
    g_spawn_close_pid(d->pid);
    d->pid = 0;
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
        WIFEXITED(head_status) && WEXITSTATUS(head_status) == 0;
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
    char *env[] = {path,
                   "GIT_CONFIG_NOSYSTEM=1",
                   "GIT_CONFIG_GLOBAL=/dev/null",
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
    if (fcntl(d->fd, F_SETFL, O_NONBLOCK) < 0) {
        stop_job(d);
        d->text = g_strdup("Could not read the staged diff.");
        return;
    }
    d->bytes = g_string_new(NULL);
    d->deadline = g_get_monotonic_time() + 5000000;
}
bool diff_tick(DiffJob *d, gint64 now) {
    if (!d->pid) {
        return false;
    }
    char buf[8192];
    ssize_t n;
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
    if (now >= d->deadline) {
        stop_job(d);
        d->text = g_strdup("Git timed out. Reopen this view to retry.");
        return true;
    }
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
        return false;
    }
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
}
