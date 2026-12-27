#pragma once
#include <glib.h>
#include <stdbool.h>

#ifdef _WIN32
// Raw cmd.exe spawning helpers for Windows. GLib's g_spawn_* applies MSVCRT argv quoting
// (escaping `"` as `\"`), which cmd.exe does not understand, so commands with quoted
// arguments must be launched via CreateProcessW with a raw `cmd.exe /d /s /c "..."` line.
char *win_find_bash(void);
char *win_find_powershell(void);
char *win_encode_ps_utf16le_b64(const char *script);
char **win_build_scrubbed_env(void);
void win_terminate_process_tree(void *hproc);
void win_drain_pipe(void *h, GString *buf);

bool win_spawn_cmd_pipes(const char *cwd, const char *command, char **envp, GPid *pid_out,
                         int *fd_in_out, int *fd_out_out, int *fd_err_out, char **err_out);
bool win_spawn_cmd_fds(const char *cwd, const char *command, char **envp, int in_fd, int out_fd,
                       int err_fd, GPid *pid_out, char **err_out);
bool win_spawn_cmd_capture(const char *cwd, const char *command, char **envp, char **out,
                           char **err, int *exit_code, char **err_out);
#endif
