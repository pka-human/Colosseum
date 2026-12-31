#pragma once
#include <glib.h>

// Confined workspace actions. Result body already escapes protocol sigils.
int workspace_open_root(const char *path);
void workspace_close_root(int root);
char *workspace_read(int root, const char *argument, const char **kind);
char *workspace_write(int root, const char *argument, const char *body, const char **kind);
void workspace_ensure_git_exclude(const char *workspace_root);
