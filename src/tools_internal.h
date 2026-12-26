#pragma once
#include "tools.h"

char *tools_exec_read(ToolContext *tc, const char *arg, const char **kind);
char *tools_exec_write(ToolContext *tc, const char *arg, const char *body, const char **kind);
char *tools_exec_edit(ToolContext *tc, const char *arg, const char *body, const char **kind);
char *tools_exec_patch(ToolContext *tc, const char *arg, const char *body, const char **kind);
char *tools_exec_find(ToolContext *tc, const char *arg, const char **kind);
char *tools_exec_grep(ToolContext *tc, const char *arg, const char *body, const char **kind);
char *tools_exec_mv(ToolContext *tc, const char *arg, const char **kind);
char *tools_exec_rm(ToolContext *tc, const char *arg, const char **kind);
char *tools_exec_bash(ToolContext *tc, const char *arg, const char *body, const char **kind);
char *tools_exec_bg(ToolContext *tc, const char *arg, const char *body, const char **kind);
char *tools_exec_bglog(ToolContext *tc, const char *arg, const char **kind);
char *tools_exec_bgkill(ToolContext *tc, const char *arg, const char **kind);
char *tools_exec_look(ToolContext *tc, const char *arg, const char **kind);
char *tools_exec_fetch(ToolContext *tc, const char *arg, const char *body, const char **kind);
char *tools_exec_web(ToolContext *tc, const char *arg, const char **kind);
char *tools_exec_digest(ToolContext *tc, const char *arg, const char *body, const char **kind);
char *tools_exec_skill(ToolContext *tc, const ProtocolProfile *prof, const char *arg,
                       const char **kind);
