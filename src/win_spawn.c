#include "win_spawn.h"
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <stdint.h>
#include <wchar.h>
#include <windows.h>

static wchar_t *win_utf8_to_wide_dup(const char *s) {
    if (!s) {
        return NULL;
    }
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) {
        return NULL;
    }
    wchar_t *w = g_new0(wchar_t, (gsize)n);
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

// Build a raw `cmd.exe /d /s /c "<command>"` line for CreateProcessW. `/s` makes cmd.exe strip
// only the outer quotes and run the rest verbatim, so inner quotes reach the child intact.
static wchar_t *win_build_cmd_cmdline(const char *command) {
    wchar_t sysdir[MAX_PATH];
    UINT n = GetSystemDirectoryW(sysdir, G_N_ELEMENTS(sysdir));
    wchar_t exe[MAX_PATH + 16];
    if (n > 0 && n < G_N_ELEMENTS(sysdir)) {
        if (wcschr(sysdir, L' ')) {
            swprintf(exe, G_N_ELEMENTS(exe), L"\"%ls\\cmd.exe\"", sysdir);
        } else {
            swprintf(exe, G_N_ELEMENTS(exe), L"%ls\\cmd.exe", sysdir);
        }
    } else {
        wcscpy(exe, L"cmd.exe");
    }
    g_autofree wchar_t *wcmd = win_utf8_to_wide_dup(command ? command : "");
    if (!wcmd) {
        return NULL;
    }
    static const wchar_t prefix[] = L" /d /s /c \"";
    size_t len = wcslen(exe) + wcslen(prefix) + wcslen(wcmd) + 2;
    wchar_t *full = g_new0(wchar_t, len);
    wcscpy(full, exe);
    wcscat(full, prefix);
    wcscat(full, wcmd);
    wcscat(full, L"\"");
    return full;
}

static int win_env_cmp(gconstpointer a, gconstpointer b) {
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    const char *ea = strchr(sa, '=');
    const char *eb = strchr(sb, '=');
    size_t la = ea ? (size_t)(ea - sa) : strlen(sa);
    size_t lb = eb ? (size_t)(eb - sb) : strlen(sb);
    size_t lm = MIN(la, lb);
    int c = g_ascii_strncasecmp(sa, sb, lm);
    if (c != 0) {
        return c;
    }
    if (la != lb) {
        return la < lb ? -1 : 1;
    }
    return g_ascii_strcasecmp(sa, sb);
}

static wchar_t *win_build_env_block(char **envp) {
    if (!envp) {
        return NULL;
    }
    GPtrArray *pairs = g_ptr_array_new();
    for (char **e = envp; *e; e++) {
        if (**e) {
            g_ptr_array_add(pairs, *e);
        }
    }
    g_ptr_array_sort(pairs, win_env_cmp);
    GArray *wbuf = g_array_new(FALSE, FALSE, sizeof(wchar_t));
    for (guint i = 0; i < pairs->len; i++) {
        const char *pair = pairs->pdata[i];
        int wlen = MultiByteToWideChar(CP_UTF8, 0, pair, -1, NULL, 0);
        if (wlen <= 0) {
            continue;
        }
        guint old_len = wbuf->len;
        g_array_set_size(wbuf, old_len + (guint)wlen);
        MultiByteToWideChar(CP_UTF8, 0, pair, -1, &g_array_index(wbuf, wchar_t, old_len), wlen);
    }
    wchar_t z = 0;
    g_array_append_val(wbuf, z);
    g_array_append_val(wbuf, z);
    g_ptr_array_free(pairs, TRUE);
    return (wchar_t *)(void *)g_array_free(wbuf, FALSE);
}

static bool win_spawn_cmd_handles(const char *cwd, const char *command, char **envp, HANDLE h_in,
                                  HANDLE h_out, HANDLE h_err, GPid *pid_out, char **err_out) {
    if (err_out) {
        *err_out = NULL;
    }
    g_autofree wchar_t *wcmdline = win_build_cmd_cmdline(command);
    if (!wcmdline) {
        if (err_out) {
            *err_out = g_strdup("failed to encode command line");
        }
        return false;
    }
    g_autofree wchar_t *wcwd = (cwd && *cwd) ? win_utf8_to_wide_dup(cwd) : NULL;
    g_autofree wchar_t *wenv = win_build_env_block(envp);
    STARTUPINFOW si = {0};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = h_in;
    si.hStdOutput = h_out;
    si.hStdError = h_err;
    PROCESS_INFORMATION pi = {0};
    DWORD flags = CREATE_NO_WINDOW | (wenv ? CREATE_UNICODE_ENVIRONMENT : 0);
    if (!CreateProcessW(NULL, wcmdline, NULL, NULL, TRUE, flags, wenv, wcwd, &si, &pi)) {
        DWORD le = GetLastError();
        if (err_out) {
            *err_out =
                g_strdup_printf("CreateProcessW failed: win32 error %lu", (unsigned long)le);
        }
        return false;
    }
    CloseHandle(pi.hThread);
    if (pid_out) {
        *pid_out = (GPid)pi.hProcess;
    } else {
        CloseHandle(pi.hProcess);
    }
    return true;
}

void win_drain_pipe(void *h, GString *buf) {
    HANDLE pipe = (HANDLE)h;
    if (!pipe || pipe == INVALID_HANDLE_VALUE || !buf) {
        return;
    }
    DWORD avail = 0;
    char tmp[4096];
    while (PeekNamedPipe(pipe, NULL, 0, NULL, &avail, NULL) && avail > 0) {
        DWORD got = 0;
        DWORD want = avail > sizeof tmp ? (DWORD)sizeof tmp : avail;
        if (!ReadFile(pipe, tmp, want, &got, NULL) || got == 0) {
            break;
        }
        if (buf->len < 512 * 1024) {
            g_string_append_len(buf, tmp, (gssize)got);
        }
    }
}

bool win_spawn_cmd_pipes(const char *cwd, const char *command, char **envp, GPid *pid_out,
                         int *fd_in_out, int *fd_out_out, int *fd_err_out, char **err_out) {
    if (err_out) *err_out = NULL;
    if (pid_out) *pid_out = NULL;
    if (fd_in_out) *fd_in_out = -1;
    if (fd_out_out) *fd_out_out = -1;
    if (fd_err_out) *fd_err_out = -1;
    SECURITY_ATTRIBUTES sa = {.nLength = sizeof sa, .bInheritHandle = TRUE};
    HANDLE in_r = NULL, in_w = NULL, out_r = NULL, out_w = NULL, err_r = NULL, err_w = NULL;
    if (!CreatePipe(&in_r, &in_w, &sa, 0) || !CreatePipe(&out_r, &out_w, &sa, 0) ||
        !CreatePipe(&err_r, &err_w, &sa, 0)) {
        if (err_out) {
            *err_out = g_strdup_printf("CreatePipe failed: win32 error %lu",
                                       (unsigned long)GetLastError());
        }
        if (in_r) CloseHandle(in_r);
        if (in_w) CloseHandle(in_w);
        if (out_r) CloseHandle(out_r);
        if (out_w) CloseHandle(out_w);
        if (err_r) CloseHandle(err_r);
        if (err_w) CloseHandle(err_w);
        return false;
    }
    SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);
    int fd_in = _open_osfhandle((intptr_t)in_w, _O_WRONLY | _O_BINARY);
    int fd_out = _open_osfhandle((intptr_t)out_r, _O_RDONLY | _O_BINARY);
    int fd_err = _open_osfhandle((intptr_t)err_r, _O_RDONLY | _O_BINARY);
    if (fd_in < 0 || fd_out < 0 || fd_err < 0) {
        if (fd_in >= 0) close(fd_in); else CloseHandle(in_w);
        if (fd_out >= 0) close(fd_out); else CloseHandle(out_r);
        if (fd_err >= 0) close(fd_err); else CloseHandle(err_r);
        CloseHandle(in_r);
        CloseHandle(out_w);
        CloseHandle(err_w);
        if (err_out) {
            *err_out = g_strdup("failed to wrap pipe handles as file descriptors");
        }
        return false;
    }
    GPid pid = NULL;
    bool ok = win_spawn_cmd_handles(cwd, command, envp, in_r, out_w, err_w, &pid, err_out);
    CloseHandle(in_r);
    CloseHandle(out_w);
    CloseHandle(err_w);
    if (!ok) {
        close(fd_in);
        close(fd_out);
        close(fd_err);
        return false;
    }
    if (pid_out) *pid_out = pid; else g_spawn_close_pid(pid);
    if (fd_in_out) *fd_in_out = fd_in; else close(fd_in);
    if (fd_out_out) *fd_out_out = fd_out; else close(fd_out);
    if (fd_err_out) *fd_err_out = fd_err; else close(fd_err);
    return true;
}

bool win_spawn_cmd_fds(const char *cwd, const char *command, char **envp, int in_fd, int out_fd,
                       int err_fd, GPid *pid_out, char **err_out) {
    if (err_out) *err_out = NULL;
    intptr_t ih = in_fd >= 0 ? _get_osfhandle(in_fd) : -1;
    intptr_t oh = out_fd >= 0 ? _get_osfhandle(out_fd) : -1;
    intptr_t eh = err_fd >= 0 ? _get_osfhandle(err_fd) : -1;
    if (oh == -1 || eh == -1) {
        if (err_out) {
            *err_out = g_strdup("invalid stdout/stderr file descriptor");
        }
        return false;
    }
    HANDLE h_in = ih != -1 ? (HANDLE)ih : NULL;
    HANDLE h_out = (HANDLE)oh;
    HANDLE h_err = (HANDLE)eh;
    bool opened_nul = false;
    if (!h_in) {
        SECURITY_ATTRIBUTES sa = {.nLength = sizeof sa, .bInheritHandle = TRUE};
        h_in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h_in == INVALID_HANDLE_VALUE) {
            h_in = NULL;
        } else {
            opened_nul = true;
        }
    }
    if (h_in) SetHandleInformation(h_in, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    SetHandleInformation(h_out, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    if (h_err != h_out) SetHandleInformation(h_err, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    bool ok = win_spawn_cmd_handles(cwd, command, envp, h_in, h_out, h_err, pid_out, err_out);
    if (opened_nul && h_in) {
        CloseHandle(h_in);
    }
    return ok;
}

bool win_spawn_cmd_capture(const char *cwd, const char *command, char **envp, char **out,
                           char **err, int *exit_code, char **err_out) {
    if (out) *out = NULL;
    if (err) *err = NULL;
    if (exit_code) *exit_code = -1;
    GPid pid = NULL;
    int fd_in = -1, fd_out = -1, fd_err = -1;
    if (!win_spawn_cmd_pipes(cwd, command, envp, &pid, &fd_in, &fd_out, &fd_err, err_out)) {
        return false;
    }
    if (fd_in >= 0) {
        close(fd_in);
    }
    GString *obuf = g_string_new(NULL);
    GString *ebuf = g_string_new(NULL);
    HANDLE ho = fd_out >= 0 ? (HANDLE)_get_osfhandle(fd_out) : INVALID_HANDLE_VALUE;
    HANDLE he = fd_err >= 0 ? (HANDLE)_get_osfhandle(fd_err) : INVALID_HANDLE_VALUE;
    bool done = false;
    while (!done) {
        win_drain_pipe(ho, obuf);
        win_drain_pipe(he, ebuf);
        if (WaitForSingleObject((HANDLE)pid, 20) == WAIT_OBJECT_0) {
            DWORD wcode = 0;
            if (GetExitCodeProcess((HANDLE)pid, &wcode) && exit_code) {
                *exit_code = (int)wcode;
            }
            done = true;
        }
    }
    win_drain_pipe(ho, obuf);
    win_drain_pipe(he, ebuf);
    if (fd_out >= 0) close(fd_out);
    if (fd_err >= 0) close(fd_err);
    g_spawn_close_pid(pid);
    if (out) *out = g_string_free(obuf, FALSE); else g_string_free(obuf, TRUE);
    if (err) *err = g_string_free(ebuf, FALSE); else g_string_free(ebuf, TRUE);
    return true;
}

void win_terminate_process_tree(void *hproc) {
    HANDLE h = (HANDLE)hproc;
    if (!h) {
        return;
    }
    DWORD pid = GetProcessId(h);
    if (pid > 0) {
        char cmd[96];
        snprintf(cmd, sizeof cmd, "taskkill /F /T /PID %lu", (unsigned long)pid);
        STARTUPINFOA si = {.cb = sizeof si};
        PROCESS_INFORMATION pi = {0};
        if (CreateProcessA(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
            WaitForSingleObject(pi.hProcess, 1500);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }
    TerminateProcess(h, 1);
    WaitForSingleObject(h, 2000);
}

char **win_build_scrubbed_env(void) {
    static const char *const secrets[] = {"OPENAI_API_KEY", "COLOSSEUM_API_KEY",
                                          "ANTHROPIC_API_KEY", "GEMINI_API_KEY",
                                          "GOOGLE_API_KEY"};
    char **envp = g_get_environ();
    for (size_t i = 0; i < G_N_ELEMENTS(secrets); i++) {
        envp = g_environ_unsetenv(envp, secrets[i]);
    }
    envp = g_environ_setenv(envp, "CI", "1", TRUE);
    envp = g_environ_setenv(envp, "TERM", "dumb", TRUE);
    envp = g_environ_setenv(envp, "PAGER", "cat", TRUE);
    envp = g_environ_setenv(envp, "GIT_TERMINAL_PROMPT", "0", TRUE);
    return envp;
}

char *win_find_bash(void) {
    g_autofree char *found = g_find_program_in_path("bash");
    if (found) {
        g_autofree char *low = g_ascii_strdown(found, -1);
        // Never pick the WSL stub at C:\Windows\System32\bash.exe.
        if (!strstr(low, "\\system32\\") && !strstr(low, "/system32/")) {
            return g_steal_pointer(&found);
        }
    }
    const char *cands[] = {
        "C:/Program Files/Git/bin/bash.exe",
        "C:/Program Files/Git/usr/bin/bash.exe",
        "C:/Program Files (x86)/Git/bin/bash.exe",
        "C:/msys64/usr/bin/bash.exe",
    };
    for (size_t i = 0; i < G_N_ELEMENTS(cands); i++) {
        if (g_file_test(cands[i], G_FILE_TEST_IS_REGULAR)) {
            return g_strdup(cands[i]);
        }
    }
    const char *la = g_getenv("LOCALAPPDATA");
    if (la && *la) {
        g_autofree char *user_git = g_build_filename(la, "Programs", "Git", "bin", "bash.exe", NULL);
        if (g_file_test(user_git, G_FILE_TEST_IS_REGULAR)) {
            return g_steal_pointer(&user_git);
        }
    }
    return NULL;
}

char *win_find_powershell(void) {
    g_autofree char *pwsh = g_find_program_in_path("pwsh");
    if (pwsh) {
        return g_steal_pointer(&pwsh);
    }
    g_autofree char *ps = g_find_program_in_path("powershell");
    if (ps) {
        return g_steal_pointer(&ps);
    }
    const char *sys_ps = "C:/Windows/System32/WindowsPowerShell/v1.0/powershell.exe";
    if (g_file_test(sys_ps, G_FILE_TEST_IS_REGULAR)) {
        return g_strdup(sys_ps);
    }
    return NULL;
}

char *win_encode_ps_utf16le_b64(const char *script) {
    g_autofree char *full = g_strdup_printf(
        "[Console]::OutputEncoding=[System.Text.Encoding]::UTF8;"
        "$OutputEncoding=[System.Text.Encoding]::UTF8;\n%s",
        script ? script : "");
    glong n16 = 0;
    g_autofree gunichar2 *u16 = g_utf8_to_utf16(full, -1, NULL, &n16, NULL);
    if (!u16 || n16 <= 0) {
        return NULL;
    }
    return g_base64_encode((const guchar *)u16, (gsize)n16 * sizeof(gunichar2));
}
#else
// Keep a non-empty translation unit on Unix under -Wpedantic.
typedef int colo_win_spawn_unused_tu;
#endif
