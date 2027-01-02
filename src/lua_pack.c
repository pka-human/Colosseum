#include "lua_pack.h"
#include "llm.h"
#include "tools.h"
#include "win_spawn.h"
#include "workspace.h"
#include <curl/curl.h>
#include <errno.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
#include <math.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#include <process.h>
#include <windows.h>
#define lua_host_pid() ((int)_getpid())
#else
#include <dirent.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#define lua_host_pid() ((int)getpid())
#endif

typedef struct {
    ToolContext *tc;
    const char *root_path;
    const char *pack_dir;
    const char *pack_name;
    gint64 deadline_us;
    volatile gint *cancel_flag;
    bool sandbox_tool;
    bool validate_only;
    bool read_only;
    bool review_mode;
    bool confined;
    bool cancelled;
    bool timed_out;
    bool yielded;
    bool exited;
    int exit_code;
    GString *stdout_buf;
    sqlite3 *mem_db;
} LuaExecCtx;

static void lua_exec_ctx_cleanup(LuaExecCtx *ctx) {
    if (!ctx) {
        return;
    }
    if (ctx->mem_db) {
        sqlite3_close(ctx->mem_db);
        ctx->mem_db = NULL;
    }
}

static const char REG_CTX_KEY = 'C';
static const char REG_JSON_ARRAY_MT[] = "colo.json_array";
static const char LUA_EXIT_SENTINEL[] = "__COLO_LUA_EXIT__";
static const char LUA_YIELD_SENTINEL[] = "__COLO_LUA_YIELD__";
static const char LUA_CANCEL_SENTINEL[] = "__COLO_LUA_CANCEL__";
static const char LUA_TIMEOUT_SENTINEL[] = "__COLO_LUA_TIMEOUT__";

static LuaExecCtx *get_exec_ctx(lua_State *L) {
    lua_pushlightuserdata(L, (void *)&REG_CTX_KEY);
    lua_rawget(L, LUA_REGISTRYINDEX);
    LuaExecCtx *ctx = (LuaExecCtx *)lua_touserdata(L, -1);
    lua_pop(L, 1);
    return ctx;
}

static bool lua_ctx_cancelled(const LuaExecCtx *ctx) {
    return ctx && ctx->cancel_flag && g_atomic_int_get(ctx->cancel_flag) != 0;
}

static bool lua_ctx_yielded(const LuaExecCtx *ctx) {
    return ctx && ctx->sandbox_tool && ctx->tc && ctx->tc->should_yield &&
           ctx->tc->should_yield(ctx->tc->yield_userdata);
}

static void lua_watchdog_hook(lua_State *L, lua_Debug *ar) {
    (void)ar;
    LuaExecCtx *ctx = get_exec_ctx(L);
    if (!ctx) {
        return;
    }
    if (lua_ctx_cancelled(ctx)) {
        ctx->cancelled = true;
        luaL_error(L, "%s", LUA_CANCEL_SENTINEL);
    }
    if (lua_ctx_yielded(ctx)) {
        ctx->yielded = true;
        luaL_error(L, "%s", LUA_YIELD_SENTINEL);
    }
    if (ctx->deadline_us > 0 && g_get_monotonic_time() >= ctx->deadline_us) {
        ctx->timed_out = true;
        luaL_error(L, "%s", LUA_TIMEOUT_SENTINEL);
    }
}

static bool lua_is_blocked_read_path(const LuaExecCtx *ctx, const char *full,
                                     const char **reason_out);
static char *lua_canonical_path(const char *path);

static char *resolve_lua_path(const LuaExecCtx *ctx, const char *p) {
    if (!p || !*p) {
        return lua_canonical_path(ctx && ctx->root_path ? ctx->root_path : ".");
    }
    if (p[0] == '~' && (p[1] == '\0' || p[1] == '/' || p[1] == '\\')) {
        const char *home = g_get_home_dir();
        if (home && *home) {
            g_autofree char *joined = g_strconcat(home, p + 1, NULL);
            return lua_canonical_path(joined);
        }
    }
    if (g_path_is_absolute(p)) {
        return lua_canonical_path(p);
    }
#ifdef _WIN32
    if (g_ascii_isalpha(p[0]) && p[1] == ':') {
        return lua_canonical_path(p);
    }
#endif
    g_autofree char *joined = g_build_filename(ctx && ctx->root_path ? ctx->root_path : ".", p, NULL);
    return lua_canonical_path(joined);
}

// ---------- JSON <-> Lua conversion ----------

static void push_json_node(lua_State *L, JsonNode *node) {
    if (!node || JSON_NODE_HOLDS_NULL(node)) {
        lua_pushnil(L);
        return;
    }
    if (JSON_NODE_HOLDS_VALUE(node)) {
        GType vt = json_node_get_value_type(node);
        if (vt == G_TYPE_BOOLEAN) {
            lua_pushboolean(L, json_node_get_boolean(node) ? 1 : 0);
        } else if (vt == G_TYPE_INT64) {
            lua_pushnumber(L, (lua_Number)json_node_get_int(node));
        } else if (vt == G_TYPE_DOUBLE) {
            lua_pushnumber(L, (lua_Number)json_node_get_double(node));
        } else if (vt == G_TYPE_STRING) {
            const char *s = json_node_get_string(node);
            lua_pushstring(L, s ? s : "");
        } else {
            lua_pushnil(L);
        }
        return;
    }
    if (JSON_NODE_HOLDS_ARRAY(node)) {
        JsonArray *arr = json_node_get_array(node);
        guint n = json_array_get_length(arr);
        lua_createtable(L, (int)n, 0);
        for (guint i = 0; i < n; i++) {
            push_json_node(L, json_array_get_element(arr, i));
            lua_rawseti(L, -2, (int)(i + 1));
        }
        if (n == 0) {
            luaL_getmetatable(L, REG_JSON_ARRAY_MT);
            if (lua_istable(L, -1)) {
                lua_setmetatable(L, -2);
            } else {
                lua_pop(L, 1);
            }
        }
        return;
    }
    if (JSON_NODE_HOLDS_OBJECT(node)) {
        JsonObject *obj = json_node_get_object(node);
        GList *members = json_object_get_members(obj);
        lua_newtable(L);
        for (GList *it = members; it; it = it->next) {
            const char *k = it->data;
            push_json_node(L, json_object_get_member(obj, k));
            lua_setfield(L, -2, k);
        }
        g_list_free(members);
        return;
    }
    lua_pushnil(L);
}

static void lua_to_json_builder(lua_State *L, int idx, JsonBuilder *b, int depth) {
    if (depth > 32) {
        json_builder_add_null_value(b);
        return;
    }
    if (idx < 0) {
        idx = lua_gettop(L) + idx + 1;
    }
    int t = lua_type(L, idx);
    switch (t) {
    case LUA_TNIL:
        json_builder_add_null_value(b);
        return;
    case LUA_TBOOLEAN:
        json_builder_add_boolean_value(b, lua_toboolean(L, idx) != 0);
        return;
    case LUA_TNUMBER: {
        double d = lua_tonumber(L, idx);
        if (!isfinite(d)) {
            json_builder_add_null_value(b);
            return;
        }
        if (d >= (double)G_MININT64 && d < 9223372036854775808.0 && trunc(d) == d) {
            json_builder_add_int_value(b, (gint64)d);
        } else {
            json_builder_add_double_value(b, d);
        }
        return;
    }
    case LUA_TSTRING: {
        size_t len = 0;
        const char *s = lua_tolstring(L, idx, &len);
        g_autofree char *valid = g_utf8_make_valid(s ? s : "", (gssize)len);
        json_builder_add_string_value(b, valid);
        return;
    }
    case LUA_TTABLE: {
        // Detect dense 1..N array vs object
        size_t max_k = 0;
        size_t count = 0;
        bool is_array = true;
        lua_pushnil(L);
        while (lua_next(L, idx) != 0) {
            count++;
            if (lua_type(L, -2) == LUA_TNUMBER) {
                double k = lua_tonumber(L, -2);
                if (isfinite(k) && k >= 1.0 && k <= 9007199254740991.0 && trunc(k) == k) {
                    if ((size_t)k > max_k) {
                        max_k = (size_t)k;
                    }
                } else {
                    is_array = false;
                }
            } else {
                is_array = false;
            }
            lua_pop(L, 1);
        }
        if (count == 0) {
            bool tagged_array = false;
            if (lua_getmetatable(L, idx)) {
                luaL_getmetatable(L, REG_JSON_ARRAY_MT);
                tagged_array = lua_rawequal(L, -1, -2) != 0;
                lua_pop(L, 2);
            }
            if (tagged_array) {
                json_builder_begin_array(b);
                json_builder_end_array(b);
            } else {
                json_builder_begin_object(b);
                json_builder_end_object(b);
            }
            return;
        }
        if (is_array && max_k == count) {
            json_builder_begin_array(b);
            for (size_t i = 1; i <= max_k; i++) {
                lua_rawgeti(L, idx, (int)i);
                lua_to_json_builder(L, -1, b, depth + 1);
                lua_pop(L, 1);
            }
            json_builder_end_array(b);
            return;
        }
        json_builder_begin_object(b);
        lua_pushnil(L);
        while (lua_next(L, idx) != 0) {
            g_autofree char *kstr = NULL;
            if (lua_type(L, -2) == LUA_TSTRING) {
                kstr = g_strdup(lua_tostring(L, -2));
            } else if (lua_type(L, -2) == LUA_TNUMBER) {
                kstr = g_strdup_printf("%g", lua_tonumber(L, -2));
            }
            if (kstr) {
                json_builder_set_member_name(b, kstr);
                lua_to_json_builder(L, -1, b, depth + 1);
            }
            lua_pop(L, 1);
        }
        json_builder_end_object(b);
        return;
    }
    default:
        json_builder_add_null_value(b);
        return;
    }
}

// ---------- `colo.*` Host Library ----------

static int l_colo_ok(lua_State *L) {
    const char *msg = luaL_optstring(L, 1, "");
    lua_createtable(L, 0, 2);
    lua_pushboolean(L, 1);
    lua_setfield(L, -2, "ok");
    lua_pushstring(L, msg);
    lua_setfield(L, -2, "output");
    return 1;
}

static int l_colo_err(lua_State *L) {
    const char *msg = luaL_optstring(L, 1, "error");
    lua_createtable(L, 0, 2);
    lua_pushboolean(L, 0);
    lua_setfield(L, -2, "ok");
    lua_pushstring(L, msg);
    lua_setfield(L, -2, "output");
    return 1;
}

static int l_colo_read(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    if (ctx && ctx->validate_only) {
        lua_pushnil(L);
        lua_pushstring(L, "colo.read is disabled during validation");
        return 2;
    }
    const char *path = luaL_checkstring(L, 1);
    g_autofree char *full = resolve_lua_path(ctx, path);
    if (ctx && ctx->sandbox_tool) {
        const char *deny_reason = NULL;
        if (lua_is_blocked_read_path(ctx, full, &deny_reason)) {
            lua_pushnil(L);
            lua_pushstring(L, deny_reason ? deny_reason : "read denied by workspace policy");
            return 2;
        }
    }
    g_autofree char *contents = NULL;
    gsize len = 0;
    g_autoptr(GError) gerr = NULL;
    if (!g_file_get_contents(full, &contents, &len, &gerr)) {
        lua_pushnil(L);
        lua_pushstring(L, gerr ? gerr->message : "failed to read file");
        return 2;
    }
    lua_pushlstring(L, contents, len);
    return 1;
}

static char *lua_norm_slashes(const char *path) {
    char *s = g_strdup(path ? path : "");
    for (char *p = s; *p; p++) {
        if (*p == '\\') {
            *p = '/';
        }
    }
    return s;
}

static char *lua_canonical_path(const char *path) {
    if (!path || !*path) {
        return g_strdup("");
    }
    g_autofree char *norm = lua_norm_slashes(path);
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

static char *lua_realpath_best_effort(const char *path) {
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
    g_autofree char *u = g_utf16_to_utf8((const gunichar2 *)p, -1, NULL, NULL, NULL);
    return u ? lua_canonical_path(u) : NULL;
#else
    char *rp = realpath(path, NULL);
    if (!rp) {
        return NULL;
    }
    char *c = lua_canonical_path(rp);
    free(rp);
    return c;
#endif
}

static bool lua_path_prefix_inside(const char *root, const char *cand) {
    if (!root || !*root || !cand || !*cand) {
        return false;
    }
    size_t rlen = strlen(root);
    while (rlen > 1 && root[rlen - 1] == '/') {
        rlen--;
    }
#ifdef _WIN32
    if (g_ascii_strncasecmp(root, cand, rlen) != 0) {
        return false;
    }
#else
    if (strncmp(root, cand, rlen) != 0) {
        return false;
    }
#endif
    return cand[rlen] == '\0' || cand[rlen] == '/' || (rlen == 1 && root[0] == '/');
}

static bool lua_path_within_root(const LuaExecCtx *ctx, const char *full) {
    if (!ctx || !ctx->root_path || !*ctx->root_path || !full || !*full) {
        return false;
    }
    g_autofree char *norm_root = lua_canonical_path(ctx->root_path);
    g_autofree char *real_root = lua_realpath_best_effort(norm_root);
    const char *eff_root = real_root ? real_root : norm_root;

    g_autofree char *norm_full = lua_canonical_path(full);
    if (!lua_path_prefix_inside(norm_root, norm_full) &&
        !(real_root && lua_path_prefix_inside(real_root, norm_full))) {
        return false;
    }

    // Walk up to nearest existing ancestor to catch symlink escapes even for non-existent targets.
    g_autofree char *probe = g_strdup(norm_full);
    for (int depth = 0; depth < 64 && probe && *probe; depth++) {
        if (g_file_test(probe, G_FILE_TEST_EXISTS)) {
            g_autofree char *real_probe = lua_realpath_best_effort(probe);
            if (!real_probe || !lua_path_prefix_inside(eff_root, real_probe)) {
                return false;
            }
            return true;
        }
        g_autofree char *parent = g_path_get_dirname(probe);
        if (!parent || g_str_equal(parent, probe)) {
            break;
        }
        g_free(probe);
        probe = g_steal_pointer(&parent);
    }
    return true;
}

static bool lua_is_blocked_read_path(const LuaExecCtx *ctx, const char *full,
                                     const char **reason_out) {
    if (ctx && ctx->confined && !lua_path_within_root(ctx, full)) {
        if (reason_out) *reason_out = "path escapes builder sandbox";
        return true;
    }
    g_autofree char *canon = lua_canonical_path(full);
    g_autofree char *real = lua_realpath_best_effort(canon);
    const char *candidates[2] = {canon, real};
    for (int c = 0; c < 2; c++) {
        if (!candidates[c] || !*candidates[c]) {
            continue;
        }
        g_autofree char *low_full = g_ascii_strdown(candidates[c], -1);
        g_autofree char *base = g_path_get_basename(low_full);
        if (strstr(low_full, "/.git/") || g_str_has_suffix(low_full, "/.git") ||
            g_str_equal(base, ".git")) {
            if (reason_out) *reason_out = "reading inside .git is forbidden";
            return true;
        }
        if (g_str_equal(base, ".env") || g_str_has_prefix(base, ".env.")) {
            if (reason_out) *reason_out = "reading .env files is forbidden";
            return true;
        }
        const char *col = strstr(low_full, "/.colosseum/");
        if (col) {
            bool ok = g_str_has_prefix(col, "/.colosseum/tmp/") ||
                      g_str_has_prefix(col, "/.colosseum/sketchpad/") ||
                      g_str_has_prefix(col, "/.colosseum/out/") ||
                      g_str_has_prefix(col, "/.colosseum/run/") ||
                      g_str_has_prefix(col, "/.colosseum/skills/") ||
                      g_str_has_prefix(col, "/.colosseum/reports/");
            if (!ok) {
                if (reason_out) *reason_out = "reading reserved .colosseum path is forbidden";
                return true;
            }
        } else if (g_str_has_suffix(low_full, "/.colosseum") || g_str_equal(base, ".colosseum")) {
            if (reason_out) *reason_out = "reading reserved .colosseum path is forbidden";
            return true;
        }
    }
    return false;
}

static char *lua_resolve_best_effort_with_tail(const char *norm_full) {
    if (!norm_full || !*norm_full) {
        return NULL;
    }
    char *direct = lua_realpath_best_effort(norm_full);
    if (direct) {
        return direct;
    }
    g_autofree char *probe = g_strdup(norm_full);
    g_autofree char *tail = g_strdup("");
    for (int depth = 0; depth < 32; depth++) {
        g_autofree char *parent = g_path_get_dirname(probe);
        if (!parent || g_str_equal(parent, probe)) {
            break;
        }
        g_autofree char *base = g_path_get_basename(probe);
        g_autofree char *new_tail =
            *tail ? g_strconcat(base, "/", tail, NULL) : g_strdup(base);
        g_autofree char *preal = lua_realpath_best_effort(parent);
        if (preal) {
            g_autofree char *pnorm = lua_canonical_path(preal);
            g_autofree char *combined =
                *new_tail ? g_strconcat(pnorm, "/", new_tail, NULL) : g_strdup(pnorm);
            return lua_canonical_path(combined);
        }
        g_free(tail);
        tail = g_steal_pointer(&new_tail);
        g_free(probe);
        probe = g_steal_pointer(&parent);
    }
    return NULL;
}

static bool lua_path_is_symlink(const char *path) {
    if (!path || !*path) {
        return false;
    }
#ifdef _WIN32
    g_autofree gunichar2 *wp = g_utf8_to_utf16(path, -1, NULL, NULL, NULL);
    if (!wp) {
        return false;
    }
    DWORD attr = GetFileAttributesW((LPCWSTR)wp);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    return g_file_test(path, G_FILE_TEST_IS_SYMLINK);
#endif
}

static bool lua_path_rel_to(const char *full, const char *root, char **rel_out) {
    if (!full || !root || !*root) {
        return false;
    }
    size_t rlen = strlen(root);
    if (rlen > 0 && g_ascii_strncasecmp(full, root, rlen) == 0 &&
        (full[rlen] == '/' || full[rlen] == '\0')) {
        if (rel_out) {
            *rel_out = g_strdup(full[rlen] == '/' ? full + rlen + 1 : "");
        }
        return true;
    }
    return false;
}

static bool lua_is_blocked_write_path(const LuaExecCtx *ctx, const char *full,
                                      const char **reason_out) {
    if (!ctx) {
        return false;
    }
    if (ctx->validate_only) {
        if (reason_out) *reason_out = "writing files is disabled during validation";
        return true;
    }
    if (ctx->read_only) {
        if (reason_out) {
            *reason_out = "read-only subagent cannot write files";
        }
        return true;
    }
    if (ctx->confined && !lua_path_within_root(ctx, full)) {
        if (reason_out) {
            *reason_out = "path escapes builder sandbox";
        }
        return true;
    }
    g_autofree char *norm_full = lua_canonical_path(full);
    if (lua_path_is_symlink(norm_full)) {
        if (reason_out) {
            *reason_out = "writing through symlink target is forbidden";
        }
        return true;
    }
    g_autofree char *real_full = lua_resolve_best_effort_with_tail(norm_full);
    const char *policy_root_raw =
        (ctx->tc && ctx->tc->root_path && *ctx->tc->root_path) ? ctx->tc->root_path
                                                               : (ctx->root_path ? ctx->root_path : ".");
    g_autofree char *norm_root = lua_canonical_path(policy_root_raw);
    g_autofree char *real_root_raw = lua_realpath_best_effort(norm_root);
    g_autofree char *real_root =
        real_root_raw ? lua_canonical_path(real_root_raw) : g_strdup(norm_root);

    const char *candidates[2] = {norm_full, real_full};
    bool in_tmp = true;
    bool in_sketch = true;
    for (int ci = 0; ci < 2; ci++) {
        const char *cp = candidates[ci];
        if (!cp || !*cp) {
            if (ci == 0) {
                in_tmp = false;
                in_sketch = false;
            }
            continue;
        }
        g_autofree char *low_full = g_ascii_strdown(cp, -1);
        g_autofree char *base = g_path_get_basename(cp);
        g_autofree char *low_base = g_ascii_strdown(base ? base : "", -1);
        if (strstr(low_full, "/.git/") || g_str_has_suffix(low_full, "/.git") ||
            g_str_equal(low_base, ".git")) {
            if (reason_out) {
                *reason_out = "writing inside .git is forbidden";
            }
            return true;
        }
        if (g_str_equal(low_base, ".env") || g_str_has_prefix(low_base, ".env.")) {
            if (reason_out) {
                *reason_out = "writing .env files is forbidden";
            }
            return true;
        }
        const char *col = strstr(low_full, "/.colosseum/");
        bool c_tmp = col && g_str_has_prefix(col, "/.colosseum/tmp/");
        bool c_sketch = col && g_str_has_prefix(col, "/.colosseum/sketchpad/");
        if (col && !c_tmp && !c_sketch) {
            if (reason_out) {
                *reason_out = "only .colosseum/tmp/ and .colosseum/sketchpad/ are writable";
            }
            return true;
        }
        if (g_str_has_suffix(low_full, "/.colosseum")) {
            if (reason_out) {
                *reason_out = "reserved .colosseum path is not writable";
            }
            return true;
        }
        g_autofree char *rel_ws = NULL;
        const char *ws_r = (ci == 1) ? real_root : norm_root;
        bool inside_ws = lua_path_rel_to(cp, ws_r, &rel_ws);
        g_autofree char *low_rel = inside_ws && rel_ws ? g_ascii_strdown(rel_ws, -1) : NULL;
        bool rel_in_tmp = low_rel && g_str_has_prefix(low_rel, ".colosseum/tmp/");
        bool rel_in_sketch = low_rel && g_str_has_prefix(low_rel, ".colosseum/sketchpad/");
        if (!rel_in_tmp) {
            in_tmp = false;
        }
        if (!rel_in_sketch) {
            in_sketch = false;
        }
    }
    if (ctx->review_mode && !in_tmp) {
        if (reason_out) {
            *reason_out = "review subagent can only write inside .colosseum/tmp/";
        }
        return true;
    }
    if (ctx->tc && ctx->tc->owns_globs && ctx->tc->owns_globs->len > 0 && !in_tmp && !in_sketch) {
        g_autofree char *rel_lex = NULL;
        if (!lua_path_rel_to(norm_full, norm_root, &rel_lex)) {
            rel_lex = g_strdup(norm_full);
        }
        g_autofree char *rel_real = NULL;
        if (real_full) {
            if (!lua_path_rel_to(real_full, real_root, &rel_real)) {
                rel_real = g_strdup(real_full);
            }
        }
        bool allowed_lex = false;
        bool allowed_real = (rel_real == NULL);
        for (guint i = 0; i < ctx->tc->owns_globs->len; i++) {
            const char *g = ctx->tc->owns_globs->pdata[i];
            if (tools_glob_match(g, rel_lex)) {
                allowed_lex = true;
            }
            if (rel_real && tools_glob_match(g, rel_real)) {
                allowed_real = true;
            }
        }
        if (!allowed_lex || !allowed_real) {
            if (reason_out) {
                *reason_out = "path is outside subagent owns= globs";
            }
            return true;
        }
    }
    return false;
}

static int l_colo_write(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    const char *path = luaL_checkstring(L, 1);
    size_t len = 0;
    const char *data = luaL_checklstring(L, 2, &len);
    g_autofree char *full = resolve_lua_path(ctx, path);
    if (ctx && ctx->sandbox_tool) {
        const char *deny_reason = NULL;
        if (lua_is_blocked_write_path(ctx, full, &deny_reason)) {
            lua_pushnil(L);
            lua_pushstring(L, deny_reason ? deny_reason : "write denied by workspace policy");
            return 2;
        }
        if (ctx->tc && ctx->tc->on_before_mutate && !strstr(full, "/.colosseum/") &&
            !strstr(full, "\\.colosseum\\")) {
            g_autofree char *norm = lua_norm_slashes(full);
            ctx->tc->on_before_mutate(norm, ctx->tc->mutate_userdata);
        }
    }
    if (ctx && ctx->root_path && (strstr(full, "/.colosseum/") || strstr(full, "\\.colosseum\\"))) {
        workspace_ensure_git_exclude(ctx->root_path);
    }
    g_autofree char *dir = g_path_get_dirname(full);
    if (dir && *dir) {
        g_mkdir_with_parents(dir, 0755);
    }
    g_autoptr(GError) gerr = NULL;
    if (!g_file_set_contents(full, data, (gssize)len, &gerr)) {
        lua_pushnil(L);
        lua_pushstring(L, gerr ? gerr->message : "failed to write file");
        return 2;
    }
    if (ctx && ctx->sandbox_tool && ctx->tc && ctx->tc->changed_files) {
        g_autofree char *entry = g_strdup_printf("write %s", path);
        g_ptr_array_add(ctx->tc->changed_files, g_steal_pointer(&entry));
        if (ctx->tc->read_hashes) {
            g_autofree char *hash =
                g_compute_checksum_for_data(G_CHECKSUM_SHA256, (const guchar *)data, len);
            g_autofree char *norm_full = lua_canonical_path(full);
            const char *ws_root_raw =
                (ctx->tc->root_path && *ctx->tc->root_path)
                    ? ctx->tc->root_path
                    : (ctx->root_path ? ctx->root_path : ".");
            g_autofree char *norm_root = lua_canonical_path(ws_root_raw);
            size_t rlen = strlen(norm_root);
            g_autofree char *hkey = NULL;
            if (rlen > 0 && g_ascii_strncasecmp(norm_full, norm_root, rlen) == 0 &&
                norm_full[rlen] == '/') {
                hkey = g_strdup(norm_full + rlen + 1);
            } else {
                hkey = g_strdup(norm_full);
            }
            g_autofree char *rprefix = g_strdup_printf("%s:", hkey);
            if (ctx->tc->hash_lock) {
                g_mutex_lock(ctx->tc->hash_lock);
            }
            g_hash_table_replace(ctx->tc->read_hashes, g_steal_pointer(&hkey),
                                 g_steal_pointer(&hash));
            if (ctx->tc->read_ranges) {
                GHashTableIter rit;
                gpointer rk, rv;
                g_hash_table_iter_init(&rit, ctx->tc->read_ranges);
                while (g_hash_table_iter_next(&rit, &rk, &rv)) {
                    if (g_str_has_prefix((const char *)rk, rprefix)) {
                        g_hash_table_iter_remove(&rit);
                    }
                }
            }
            if (ctx->tc->hash_lock) {
                g_mutex_unlock(ctx->tc->hash_lock);
            }
        }
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int l_colo_exists(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    if (ctx && ctx->validate_only) {
        lua_pushboolean(L, 0);
        return 1;
    }
    const char *path = luaL_checkstring(L, 1);
    g_autofree char *full = resolve_lua_path(ctx, path);
    if (ctx && ctx->confined && !lua_path_within_root(ctx, full)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    lua_pushboolean(L, g_file_test(full, G_FILE_TEST_EXISTS) ? 1 : 0);
    return 1;
}

static int l_colo_list_dir(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    if (ctx && ctx->validate_only) {
        lua_pushnil(L);
        lua_pushstring(L, "colo.list_dir is disabled during validation");
        return 2;
    }
    const char *path = luaL_optstring(L, 1, ".");
    g_autofree char *full = resolve_lua_path(ctx, path);
    if (ctx && ctx->sandbox_tool) {
        const char *deny_reason = NULL;
        if (lua_is_blocked_read_path(ctx, full, &deny_reason)) {
            lua_pushnil(L);
            lua_pushstring(L, deny_reason ? deny_reason : "read denied by workspace policy");
            return 2;
        }
    }
    g_autoptr(GError) gerr = NULL;
    GDir *d = g_dir_open(full, 0, &gerr);
    if (!d) {
        lua_pushnil(L);
        lua_pushstring(L, gerr ? gerr->message : "cannot open directory");
        return 2;
    }
    lua_newtable(L);
    int idx = 1;
    const char *name;
    while ((name = g_dir_read_name(d)) != NULL) {
        lua_pushstring(L, name);
        lua_rawseti(L, -2, idx++);
    }
    g_dir_close(d);
    return 1;
}

static bool is_secret_env_name(const char *key) {
    if (!key || !*key) {
        return false;
    }
    return g_ascii_strcasecmp(key, "OPENAI_API_KEY") == 0 ||
           g_ascii_strcasecmp(key, "COLOSSEUM_API_KEY") == 0 ||
           g_ascii_strcasecmp(key, "ANTHROPIC_API_KEY") == 0 ||
           g_ascii_strcasecmp(key, "GEMINI_API_KEY") == 0 ||
           g_ascii_strcasecmp(key, "GOOGLE_API_KEY") == 0;
}

static char **lua_build_scrubbed_envp(void) {
    g_auto(GStrv) cur = g_get_environ();
    GPtrArray *out = g_ptr_array_new();
    for (char **e = cur; cur && *e; e++) {
        const char *eq = strchr(*e, '=');
        if (eq && eq > *e) {
            g_autofree char *k = g_strndup(*e, (size_t)(eq - *e));
            if (is_secret_env_name(k)) {
                continue;
            }
        }
        g_ptr_array_add(out, g_strdup(*e));
    }
    g_ptr_array_add(out, NULL);
    return (char **)g_ptr_array_free(out, FALSE);
}

static int l_colo_env(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    const char *key = luaL_checkstring(L, 1);
    if (ctx && (ctx->validate_only ||
                (ctx->sandbox_tool && is_secret_env_name(key)) ||
                (ctx->confined && g_ascii_strncasecmp(key, "COLOSSEUM_", 10) == 0))) {
        lua_pushnil(L);
        return 1;
    }
    const char *val = g_getenv(key);
    if (val) {
        lua_pushstring(L, val);
    } else {
        lua_pushnil(L);
    }
    return 1;
}

static int lua_curl_xfer_cb(void *userdata, curl_off_t dltotal, curl_off_t dlnow,
                            curl_off_t ultotal, curl_off_t ulnow) {
    (void)dltotal;
    (void)dlnow;
    (void)ultotal;
    (void)ulnow;
    LuaExecCtx *ctx = userdata;
    if (lua_ctx_cancelled(ctx)) {
        ctx->cancelled = true;
        return 1;
    }
    if (lua_ctx_yielded(ctx)) {
        ctx->yielded = true;
        return 1;
    }
    if (ctx && ctx->deadline_us > 0 && g_get_monotonic_time() >= ctx->deadline_us) {
        ctx->timed_out = true;
        return 1;
    }
    return 0;
}

#ifndef _WIN32
static void lua_posix_setsid_cb(gpointer ud) {
    (void)ud;
    setsid();
}
#endif

static int l_colo_exec(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    if (ctx && (ctx->read_only || ctx->validate_only || ctx->confined)) {
        const char *msg = ctx->validate_only
                              ? "exec denied: disabled during validation"
                              : ctx->confined
                              ? "exec denied: shell commands are disabled in builder sandbox"
                              : "exec denied: read-only subagent cannot run shell commands";
        lua_createtable(L, 0, 5);
        lua_pushinteger(L, -1);
        lua_setfield(L, -2, "exit_code");
        lua_pushboolean(L, 0);
        lua_setfield(L, -2, "ok");
        lua_pushstring(L, msg);
        lua_setfield(L, -2, "output");
        lua_pushstring(L, "");
        lua_setfield(L, -2, "stdout");
        lua_pushstring(L, msg);
        lua_setfield(L, -2, "stderr");
        return 1;
    }
    const char *cmd = luaL_checkstring(L, 1);
    const char *cwd = (ctx && ctx->root_path && *ctx->root_path) ? ctx->root_path : ".";
#ifndef _WIN32
    char *argv[] = {"/bin/sh", "-c", (char *)cmd, NULL};
#endif
    g_autofree char *out = NULL;
    g_autofree char *err = NULL;
    int exit_code = -1;
    bool spawned = false;
    g_autoptr(GError) gerr = NULL;
#ifdef _WIN32
    g_autofree char *werr = NULL;
#endif

    if (ctx && ctx->sandbox_tool) {
        GPid pid = 0;
        gint fd_in = -1, fd_out = -1, fd_err = -1;
        g_auto(GStrv) envp = lua_build_scrubbed_envp();
#ifdef _WIN32
        spawned = win_spawn_cmd_pipes(cwd, cmd, envp, &pid, &fd_in, &fd_out, &fd_err, &werr);
#else
        spawned = g_spawn_async_with_pipes(
            cwd, argv, envp, G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD, lua_posix_setsid_cb,
            NULL, &pid, &fd_in, &fd_out, &fd_err, &gerr);
#endif
        g_clear_pointer(&envp, g_strfreev);
        if (spawned) {
            if (fd_in >= 0) {
                close(fd_in);
            }
            GString *obuf = g_string_new(NULL);
            GString *ebuf = g_string_new(NULL);
            bool done = false;
            while (!done) {
                if (lua_ctx_cancelled(ctx)) {
                    ctx->cancelled = true;
#ifdef _WIN32
                    win_terminate_process_tree((HANDLE)pid);
#else
                    kill(-pid, SIGKILL);
#endif
                    break;
                }
                if (lua_ctx_yielded(ctx)) {
                    ctx->yielded = true;
#ifdef _WIN32
                    win_terminate_process_tree((HANDLE)pid);
#else
                    kill(-pid, SIGKILL);
#endif
                    break;
                }
                if (ctx->deadline_us > 0 && g_get_monotonic_time() >= ctx->deadline_us) {
                    ctx->timed_out = true;
#ifdef _WIN32
                    win_terminate_process_tree((HANDLE)pid);
#else
                    kill(-pid, SIGKILL);
#endif
                    break;
                }
#ifdef _WIN32
                HANDLE ho = fd_out >= 0 ? (HANDLE)_get_osfhandle(fd_out) : INVALID_HANDLE_VALUE;
                HANDLE he = fd_err >= 0 ? (HANDLE)_get_osfhandle(fd_err) : INVALID_HANDLE_VALUE;
                win_drain_pipe(ho, obuf);
                win_drain_pipe(he, ebuf);
                if (WaitForSingleObject((HANDLE)pid, 20) == WAIT_OBJECT_0) {
                    DWORD wcode = 0;
                    GetExitCodeProcess((HANDLE)pid, &wcode);
                    exit_code = (int)wcode;
                    done = true;
                    win_drain_pipe(ho, obuf);
                    win_drain_pipe(he, ebuf);
                }
#else
                struct pollfd pfds[2] = {
                    {.fd = fd_out, .events = POLLIN},
                    {.fd = fd_err, .events = POLLIN},
                };
                int nfd = 0;
                if (fd_out >= 0) pfds[nfd++] = (struct pollfd){.fd = fd_out, .events = POLLIN};
                if (fd_err >= 0) pfds[nfd++] = (struct pollfd){.fd = fd_err, .events = POLLIN};
                if (nfd > 0) {
                    poll(pfds, (nfds_t)nfd, 25);
                } else {
                    g_usleep(25000);
                }
                char tmp[4096];
                for (int k = 0; k < nfd; k++) {
                    if (pfds[k].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) {
                        bool close_fd = (pfds[k].revents & (POLLERR | POLLNVAL)) != 0;
                        if (!close_fd) {
                            ssize_t r = read(pfds[k].fd, tmp, sizeof tmp);
                            if (r > 0) {
                                GString *dst = (pfds[k].fd == fd_out) ? obuf : ebuf;
                                if (dst->len < 512 * 1024) {
                                    g_string_append_len(dst, tmp, (gssize)r);
                                }
                            } else if (r == 0 || errno != EINTR) {
                                close_fd = true;
                            }
                        }
                        if (close_fd) {
                            if (pfds[k].fd == fd_out) {
                                close(fd_out);
                                fd_out = -1;
                            } else {
                                close(fd_err);
                                fd_err = -1;
                            }
                        }
                    }
                }
                int st = 0;
                if (waitpid(pid, &st, WNOHANG) == pid) {
                    exit_code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
                    done = true;
                    // Drain any remaining buffered stdout/stderr from fast commands before closing.
                    int rem_fds[2] = {fd_out, fd_err};
                    GString *rem_bufs[2] = {obuf, ebuf};
                    for (int ri = 0; ri < 2; ri++) {
                        while (rem_fds[ri] >= 0) {
                            struct pollfd rp = {.fd = rem_fds[ri], .events = POLLIN};
                            if (poll(&rp, 1, 0) <= 0 || !(rp.revents & (POLLIN | POLLHUP))) {
                                break;
                            }
                            ssize_t r = read(rem_fds[ri], tmp, sizeof tmp);
                            if (r > 0) {
                                if (rem_bufs[ri]->len < 512 * 1024) {
                                    g_string_append_len(rem_bufs[ri], tmp, (gssize)r);
                                }
                            } else {
                                break;
                            }
                        }
                    }
                }
#endif
            }
            if (fd_out >= 0) close(fd_out);
            if (fd_err >= 0) close(fd_err);
#ifndef _WIN32
            if (!done) {
                int st = 0;
                while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
                }
            }
#endif
            g_spawn_close_pid(pid);
            if (ctx->cancelled || ctx->yielded || ctx->timed_out) {
                g_string_free(obuf, true);
                g_string_free(ebuf, true);
                g_clear_pointer(&out, g_free);
                g_clear_pointer(&err, g_free);
                g_clear_error(&gerr);
                if (ctx->cancelled) {
                    luaL_error(L, "%s", LUA_CANCEL_SENTINEL);
                }
                if (ctx->yielded) {
                    luaL_error(L, "%s", LUA_YIELD_SENTINEL);
                }
                luaL_error(L, "%s", LUA_TIMEOUT_SENTINEL);
            }
            out = g_string_free(obuf, false);
            err = g_string_free(ebuf, false);
        }
    } else {
#ifdef _WIN32
        spawned = win_spawn_cmd_capture(cwd, cmd, NULL, &out, &err, &exit_code, &werr);
        if (!spawned) {
            g_clear_pointer(&out, g_free);
            g_clear_pointer(&err, g_free);
            err = g_steal_pointer(&werr);
        }
#else
        gint status = 0;
        spawned = g_spawn_sync(cwd, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, &out, &err,
                               &status, &gerr);
        if (spawned) {
            g_autoptr(GError) werr = NULL;
            if (g_spawn_check_wait_status(status, &werr)) {
                exit_code = 0;
            } else {
                exit_code = werr ? werr->code : 1;
            }
        }
#endif
    }
    g_autoptr(GString) combined = g_string_new(NULL);
    if (out && *out) {
        g_string_append(combined, out);
    }
    if (err && *err) {
        if (combined->len && combined->str[combined->len - 1] != '\n') {
            g_string_append_c(combined, '\n');
        }
        g_string_append(combined, err);
    }
    if (!spawned && gerr) {
        g_string_append(combined, gerr->message);
    }
#ifdef _WIN32
    if (!spawned && werr) {
        g_string_append(combined, werr);
    }
#endif

    lua_createtable(L, 0, 4);
    lua_pushinteger(L, exit_code);
    lua_setfield(L, -2, "exit_code");
    lua_pushboolean(L, exit_code == 0 ? 1 : 0);
    lua_setfield(L, -2, "ok");
    lua_pushstring(L, combined->str);
    lua_setfield(L, -2, "output");
    lua_pushstring(L, out ? out : "");
    lua_setfield(L, -2, "stdout");
    lua_pushstring(L, err ? err : "");
    lua_setfield(L, -2, "stderr");
    return 1;
}

static size_t lua_curl_write_cb(char *ptr, size_t size, size_t nmemb, void *ud) {
    GString *buf = ud;
    size_t n = size * nmemb;
    if (buf->len + n > 1024 * 1024) {
        n = buf->len < 1024 * 1024 ? (1024 * 1024 - buf->len) : 0;
    }
    if (n > 0) {
        g_string_append_len(buf, ptr, (gssize)n);
    }
    return size * nmemb;
}

static int l_colo_http(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    if (ctx && ctx->validate_only) {
        lua_createtable(L, 0, 3);
        lua_pushinteger(L, 0);
        lua_setfield(L, -2, "status");
        lua_pushboolean(L, 0);
        lua_setfield(L, -2, "ok");
        lua_pushstring(L, "colo.http is disabled during validation");
        lua_setfield(L, -2, "error");
        return 1;
    }
    const char *method = luaL_checkstring(L, 1);
    const char *url = luaL_checkstring(L, 2);
    size_t body_len = 0;
    const char *body = lua_isstring(L, 3) ? lua_tolstring(L, 3, &body_len) : NULL;

    CURL *curl = curl_easy_init();
    if (!curl) {
        lua_createtable(L, 0, 3);
        lua_pushinteger(L, 0);
        lua_setfield(L, -2, "status");
        lua_pushboolean(L, 0);
        lua_setfield(L, -2, "ok");
        lua_pushstring(L, "curl init failed");
        lua_setfield(L, -2, "error");
        return 1;
    }

    llm_configure_curl_ssl(curl);
    g_autoptr(GString) resp = g_string_new(NULL);
    struct curl_slist *hdrs = NULL;
    if (lua_istable(L, 4)) {
        lua_pushnil(L);
        while (lua_next(L, 4) != 0) {
            if (lua_type(L, -2) == LUA_TSTRING && lua_type(L, -1) == LUA_TSTRING) {
                g_autofree char *line =
                    g_strdup_printf("%s: %s", lua_tostring(L, -2), lua_tostring(L, -1));
                hdrs = curl_slist_append(hdrs, line);
            }
            lua_pop(L, 1);
        }
    }

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    // Optional 5th arg: seconds (0 = no limit). Packs are trusted local content.
    long http_timeout = 25;
    if (lua_isnumber(L, 5)) {
        http_timeout = (long)MAX(0, lua_tointeger(L, 5));
    }
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, http_timeout);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, lua_curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, resp);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, lua_curl_xfer_cb);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, ctx);
    if (hdrs) {
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    }
    if (body) {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)body_len);
    }

    CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    if (hdrs) {
        curl_slist_free_all(hdrs);
    }
    curl_easy_cleanup(curl);

    lua_createtable(L, 0, 4);
    lua_pushinteger(L, (lua_Integer)status);
    lua_setfield(L, -2, "status");
    lua_pushboolean(L, (rc == CURLE_OK && status >= 200 && status < 300) ? 1 : 0);
    lua_setfield(L, -2, "ok");
    lua_pushlstring(L, resp->str, resp->len);
    lua_setfield(L, -2, "body");
    if (rc != CURLE_OK) {
        lua_pushstring(L, curl_easy_strerror(rc));
        lua_setfield(L, -2, "error");
    }
    return 1;
}

// Wait on model/timer/subagent events through the owning agent (0 timeout = no deadline).
static int l_colo_wait(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    int timeout_sec = 600;
    bool wait_all = false;
    g_autofree char *from_csv = NULL;
    if (lua_istable(L, 1)) {
        lua_getfield(L, 1, "timeout");
        if (lua_isnumber(L, -1)) {
            timeout_sec = MAX(0, (int)lua_tointeger(L, -1));
        }
        lua_pop(L, 1);
        lua_getfield(L, 1, "all");
        wait_all = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        lua_getfield(L, 1, "from");
        if (lua_isstring(L, -1)) {
            from_csv = g_strdup(lua_tostring(L, -1));
        } else if (lua_istable(L, -1)) {
            GString *csv = g_string_new(NULL);
            size_t n = lua_objlen(L, -1);
            for (size_t i = 1; i <= n; i++) {
                lua_rawgeti(L, -1, (int)i);
                if (lua_isstring(L, -1)) {
                    const char *v = lua_tostring(L, -1);
                    if (v && *v) {
                        g_string_append_printf(csv, "%s%s", csv->len ? "," : "", v);
                    }
                }
                lua_pop(L, 1);
            }
            from_csv = g_string_free(csv, false);
        }
        lua_pop(L, 1);
    } else if (lua_isnumber(L, 1)) {
        timeout_sec = MAX(0, (int)lua_tointeger(L, 1));
    }
    if (!ctx || !ctx->tc || !ctx->tc->on_wait) {
        lua_pushnil(L);
        lua_pushstring(L, "wait is unavailable in this context");
        return 2;
    }
    const char *kind = "out";
    char *text = ctx->tc->on_wait(ctx->tc->wait_userdata, timeout_sec, wait_all, from_csv, &kind);
    lua_createtable(L, 0, 5);
    lua_pushboolean(L, g_strcmp0(kind, "err") != 0);
    lua_setfield(L, -2, "ok");
    lua_pushboolean(L, text && strstr(text, "timeout after") != NULL);
    lua_setfield(L, -2, "timed_out");
    lua_pushboolean(L, text && strstr(text, "interrupted by incoming user message") != NULL);
    lua_setfield(L, -2, "interrupted");
    lua_pushstring(L, text ? text : "");
    lua_setfield(L, -2, "text");
    lua_newtable(L);
    int n = 0;
    if (text) {
        const char *p = strchr(text, '\n');
        while (p && p[1]) {
            p++;
            const char *nl = strchr(p, '\n');
            size_t len = nl ? (size_t)(nl - p) : strlen(p);
            if (!(len >= 6 && g_str_has_prefix(p, "wait: "))) {
                lua_pushlstring(L, p, len);
                lua_rawseti(L, -2, ++n);
            }
            p = nl;
        }
    }
    lua_setfield(L, -2, "events");
    g_free(text);
    return 1;
}

// Convert any Lua value (including bare scalars) into an owned JsonNode.
// JsonBuilder refuses top-level scalars, so wrap the value in a temporary array.
static JsonNode *lua_value_to_json_node(lua_State *L, int idx) {
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_array(b);
    lua_to_json_builder(L, idx, b, 0);
    json_builder_end_array(b);
    g_autoptr(JsonNode) root = json_builder_get_root(b);
    if (!root || !JSON_NODE_HOLDS_ARRAY(root)) {
        return json_node_new(JSON_NODE_NULL);
    }
    JsonArray *arr = json_node_get_array(root);
    if (json_array_get_length(arr) == 0) {
        return json_node_new(JSON_NODE_NULL);
    }
    return json_node_copy(json_array_get_element(arr, 0));
}

static void tag_json_array(lua_State *L, int idx) {
    if (idx < 0) {
        idx = lua_gettop(L) + idx + 1;
    }
    luaL_getmetatable(L, REG_JSON_ARRAY_MT);
    if (lua_istable(L, -1)) {
        lua_setmetatable(L, idx);
    } else {
        lua_pop(L, 1);
    }
}

static int l_colo_json_array(lua_State *L) {
    if (lua_isnoneornil(L, 1)) {
        lua_newtable(L);
    } else {
        luaL_checktype(L, 1, LUA_TTABLE);
        lua_pushvalue(L, 1);
    }
    tag_json_array(L, -1);
    return 1;
}

static int l_colo_json_encode(lua_State *L) {
    g_autoptr(JsonGenerator) gen = json_generator_new();
    g_autoptr(JsonNode) root = lua_value_to_json_node(L, 1);
    bool pretty = false;
    guint indent = 2;
    if (lua_isboolean(L, 2)) {
        pretty = lua_toboolean(L, 2) != 0;
    } else if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "pretty");
        pretty = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        lua_getfield(L, 2, "indent");
        if (lua_isnumber(L, -1)) {
            indent = (guint)CLAMP(lua_tointeger(L, -1), 0, 8);
        }
        lua_pop(L, 1);
    }
    if (pretty) {
        json_generator_set_pretty(gen, TRUE);
        json_generator_set_indent(gen, indent);
    }
    json_generator_set_root(gen, root);
    g_autofree char *s = json_generator_to_data(gen, NULL);
    lua_pushstring(L, s ? s : "null");
    return 1;
}

static GRegexCompileFlags parse_regex_flags(const char *flags) {
    GRegexCompileFlags f = 0;
    for (const char *p = flags ? flags : ""; *p; p++) {
        switch (*p) {
        case 'i':
            f |= G_REGEX_CASELESS;
            break;
        case 'm':
            f |= G_REGEX_MULTILINE;
            break;
        case 's':
            f |= G_REGEX_DOTALL;
            break;
        case 'U':
            f |= G_REGEX_UNGREEDY;
            break;
        case 'u':
            // GLib GRegex is UTF-8/Unicode by default; treat 'u' as a safe no-op.
            break;
        case 'x':
            f |= G_REGEX_EXTENDED;
            break;
        default:
            break;
        }
    }
    return f;
}

static void push_regex_match_table(lua_State *L, GMatchInfo *mi) {
    gint s = 0, e = 0;
    g_match_info_fetch_pos(mi, 0, &s, &e);
    g_autofree char *full = g_match_info_fetch(mi, 0);
    gint cnt = g_match_info_get_match_count(mi);

    lua_createtable(L, 0, 4);
    lua_pushstring(L, full ? full : "");
    lua_setfield(L, -2, "match");
    lua_pushinteger(L, (lua_Integer)(s + 1));
    lua_setfield(L, -2, "start");
    lua_pushinteger(L, (lua_Integer)e);
    lua_setfield(L, -2, "stop");

    lua_createtable(L, cnt > 1 ? cnt - 1 : 0, 0);
    for (gint i = 1; i < cnt; i++) {
        g_autofree char *grp = g_match_info_fetch(mi, i);
        if (grp) {
            lua_pushstring(L, grp);
        } else {
            lua_pushnil(L);
        }
        lua_rawseti(L, -2, i);
    }
    tag_json_array(L, -1);
    lua_setfield(L, -2, "groups");
}

static int l_colo_regex_match(lua_State *L) {
    size_t slen = 0;
    const char *str = luaL_checklstring(L, 1, &slen);
    const char *pat = luaL_checkstring(L, 2);
    const char *flags = luaL_optstring(L, 3, "");

    g_autoptr(GError) gerr = NULL;
    g_autoptr(GRegex) re = g_regex_new(pat, parse_regex_flags(flags), 0, &gerr);
    if (!re) {
        lua_pushnil(L);
        lua_pushstring(L, gerr ? gerr->message : "invalid regex");
        return 2;
    }
    g_autoptr(GMatchInfo) mi = NULL;
    if (!g_regex_match_full(re, str, (gssize)slen, 0, 0, &mi, &gerr)) {
        if (gerr) {
            lua_pushnil(L);
            lua_pushstring(L, gerr->message);
            return 2;
        }
        lua_pushnil(L);
        return 1;
    }
    push_regex_match_table(L, mi);
    return 1;
}

static int l_colo_regex_find_all(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    size_t slen = 0;
    const char *str = luaL_checklstring(L, 1, &slen);
    const char *pat = luaL_checkstring(L, 2);
    const char *flags = luaL_optstring(L, 3, "");

    g_autoptr(GError) gerr = NULL;
    g_autoptr(GRegex) re = g_regex_new(pat, parse_regex_flags(flags), 0, &gerr);
    if (!re) {
        lua_pushnil(L);
        lua_pushstring(L, gerr ? gerr->message : "invalid regex");
        return 2;
    }
    g_autoptr(GMatchInfo) mi = NULL;
    lua_newtable(L);
    tag_json_array(L, -1);
    int idx = 1;
    g_regex_match_full(re, str, (gssize)slen, 0, 0, &mi, &gerr);
    while (mi && g_match_info_matches(mi) && idx <= 50000) {
        if ((idx & 255) == 0) {
            int stop = 0;
            if (lua_ctx_cancelled(ctx)) {
                stop = 1;
            } else if (lua_ctx_yielded(ctx)) {
                stop = 2;
            } else if (ctx && ctx->deadline_us > 0 && g_get_monotonic_time() >= ctx->deadline_us) {
                stop = 3;
            }
            if (stop != 0) {
                g_clear_pointer(&mi, g_match_info_unref);
                g_clear_pointer(&re, g_regex_unref);
                g_clear_error(&gerr);
                if (stop == 1) {
                    ctx->cancelled = true;
                    luaL_error(L, "%s", LUA_CANCEL_SENTINEL);
                }
                if (stop == 2) {
                    ctx->yielded = true;
                    luaL_error(L, "%s", LUA_YIELD_SENTINEL);
                }
                ctx->timed_out = true;
                luaL_error(L, "%s", LUA_TIMEOUT_SENTINEL);
            }
        }
        push_regex_match_table(L, mi);
        lua_rawseti(L, -2, idx++);
        if (!g_match_info_next(mi, &gerr)) {
            break;
        }
    }
    if (gerr) {
        lua_pushnil(L);
        lua_pushstring(L, gerr->message);
        return 2;
    }
    return 1;
}

static int l_colo_regex_replace(lua_State *L) {
    size_t slen = 0;
    const char *str = luaL_checklstring(L, 1, &slen);
    const char *pat = luaL_checkstring(L, 2);
    const char *repl = luaL_checkstring(L, 3);
    const char *flags = luaL_optstring(L, 4, "");

    g_autoptr(GError) gerr = NULL;
    g_autoptr(GRegex) re = g_regex_new(pat, parse_regex_flags(flags), 0, &gerr);
    if (!re) {
        lua_pushnil(L);
        lua_pushstring(L, gerr ? gerr->message : "invalid regex");
        return 2;
    }
    g_autofree char *out = g_regex_replace(re, str, (gssize)slen, 0, repl, 0, &gerr);
    if (!out) {
        lua_pushnil(L);
        lua_pushstring(L, gerr ? gerr->message : "regex replace failed");
        return 2;
    }
    lua_pushstring(L, out);
    return 1;
}

static int l_colo_stat(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    if (ctx && ctx->validate_only) {
        lua_pushnil(L);
        lua_pushstring(L, "colo.stat is disabled during validation");
        return 2;
    }
    const char *path = luaL_checkstring(L, 1);
    g_autofree char *full = resolve_lua_path(ctx, path);
    if (ctx && ctx->confined && !lua_path_within_root(ctx, full)) {
        lua_pushnil(L);
        lua_pushstring(L, "path escapes builder sandbox");
        return 2;
    }
    GStatBuf st;
    lua_createtable(L, 0, 5);
    if (g_stat(full, &st) != 0) {
        lua_pushboolean(L, 0);
        lua_setfield(L, -2, "exists");
        lua_pushboolean(L, 0);
        lua_setfield(L, -2, "is_file");
        lua_pushboolean(L, 0);
        lua_setfield(L, -2, "is_dir");
        lua_pushinteger(L, 0);
        lua_setfield(L, -2, "size");
        lua_pushinteger(L, 0);
        lua_setfield(L, -2, "mtime");
        return 1;
    }
    lua_pushboolean(L, 1);
    lua_setfield(L, -2, "exists");
    lua_pushboolean(L, g_file_test(full, G_FILE_TEST_IS_REGULAR) ? 1 : 0);
    lua_setfield(L, -2, "is_file");
    lua_pushboolean(L, g_file_test(full, G_FILE_TEST_IS_DIR) ? 1 : 0);
    lua_setfield(L, -2, "is_dir");
    lua_pushnumber(L, (lua_Number)st.st_size);
    lua_setfield(L, -2, "size");
    lua_pushnumber(L, (lua_Number)st.st_mtime);
    lua_setfield(L, -2, "mtime");
    return 1;
}

static bool lua_glob_skip_dir(const char *name) {
    if (!name || !*name) {
        return true;
    }
    return g_str_equal(name, ".git") || g_str_equal(name, "node_modules") ||
           g_str_equal(name, ".venv") || g_str_equal(name, "__pycache__") ||
           g_str_equal(name, ".pytest_cache") || g_str_equal(name, ".colosseum") ||
           g_str_equal(name, "build") || g_str_has_prefix(name, "build-") ||
           g_str_equal(name, "dist") || g_str_equal(name, "target");
}

static int lua_glob_check_stop(LuaExecCtx *ctx) {
    if (lua_ctx_cancelled(ctx)) {
        return 1;
    }
    if (lua_ctx_yielded(ctx)) {
        return 2;
    }
    if (ctx && ctx->deadline_us > 0 && g_get_monotonic_time() >= ctx->deadline_us) {
        return 3;
    }
    return 0;
}

static void lua_glob_walk(LuaExecCtx *ctx, const char *abs_dir, const char *rel_prefix,
                          const char *pattern, bool match_full, bool include_ignored,
                          bool include_dirs, int max_results, int max_depth, int depth,
                          GPtrArray *results, int *stop_reason) {
    if (*stop_reason != 0 || depth > max_depth || (int)results->len >= max_results) {
        return;
    }
    int stop = lua_glob_check_stop(ctx);
    if (stop != 0) {
        *stop_reason = stop;
        return;
    }
#ifdef _WIN32
    g_autofree char *search_pat = g_build_filename(abs_dir, "*", NULL);
    g_autofree gunichar2 *wpat = g_utf8_to_utf16(search_pat, -1, NULL, NULL, NULL);
    if (!wpat) {
        return;
    }
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileExW((const wchar_t *)wpat, FindExInfoBasic, &fd,
                                 FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (hf == INVALID_HANDLE_VALUE) {
        return;
    }
    guint seen = 0;
    do {
        if (*stop_reason != 0 || (int)results->len >= max_results) {
            break;
        }
        if ((++seen & 255u) == 0) {
            stop = lua_glob_check_stop(ctx);
            if (stop != 0) {
                *stop_reason = stop;
                break;
            }
        }
        const wchar_t *wname = fd.cFileName;
        if (wname[0] == L'.' &&
            (wname[1] == L'\0' || (wname[1] == L'.' && wname[2] == L'\0'))) {
            continue;
        }
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            continue;
        }
        char ent_buf[1024];
        g_autofree char *ent_heap = NULL;
        const char *ent = ent_buf;
        int n = WideCharToMultiByte(CP_UTF8, 0, wname, -1, ent_buf, (int)sizeof ent_buf, NULL,
                                    NULL);
        if (n <= 0) {
            ent_heap = g_utf16_to_utf8((const gunichar2 *)wname, -1, NULL, NULL, NULL);
            if (!ent_heap) {
                continue;
            }
            ent = ent_heap;
        }
        bool is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (is_dir) {
            if (!include_ignored && lua_glob_skip_dir(ent)) {
                continue;
            }
            if (!include_dirs && depth >= max_depth) {
                continue;
            }
            g_autofree char *child_rel = (rel_prefix && *rel_prefix)
                                             ? g_strdup_printf("%s/%s", rel_prefix, ent)
                                             : g_strdup(ent);
            if (include_dirs) {
                const char *target = match_full ? child_rel : ent;
                if (tools_glob_match(pattern, target)) {
                    g_ptr_array_add(results, g_strconcat(child_rel, "/", NULL));
                }
            }
            if (depth < max_depth && (int)results->len < max_results && *stop_reason == 0) {
                g_autofree char *child_abs = g_build_filename(abs_dir, ent, NULL);
                lua_glob_walk(ctx, child_abs, child_rel, pattern, match_full, include_ignored,
                              include_dirs, max_results, max_depth, depth + 1, results,
                              stop_reason);
            }
        } else {
            if (match_full) {
                g_autofree char *child_rel = (rel_prefix && *rel_prefix)
                                                 ? g_strdup_printf("%s/%s", rel_prefix, ent)
                                                 : g_strdup(ent);
                if (tools_glob_match(pattern, child_rel)) {
                    g_ptr_array_add(results, g_steal_pointer(&child_rel));
                }
            } else if (tools_glob_match(pattern, ent)) {
                char *child_rel = (rel_prefix && *rel_prefix)
                                      ? g_strdup_printf("%s/%s", rel_prefix, ent)
                                      : g_strdup(ent);
                g_ptr_array_add(results, child_rel);
            }
        }
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
#else
    DIR *d = opendir(abs_dir);
    if (!d) {
        return;
    }
    guint seen = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (*stop_reason != 0 || (int)results->len >= max_results) {
            break;
        }
        if ((++seen & 255u) == 0) {
            stop = lua_glob_check_stop(ctx);
            if (stop != 0) {
                *stop_reason = stop;
                break;
            }
        }
        const char *ent = de->d_name;
        if (ent[0] == '.' && (ent[1] == '\0' || (ent[1] == '.' && ent[2] == '\0'))) {
            continue;
        }
        bool is_symlink = false;
        bool is_dir = false;
        bool is_reg = false;
        g_autofree char *child_abs = NULL;
#ifdef DT_UNKNOWN
        if (de->d_type == DT_LNK) {
            is_symlink = true;
        } else if (de->d_type == DT_DIR) {
            is_dir = true;
        } else if (de->d_type == DT_REG) {
            is_reg = true;
        } else if (de->d_type == DT_UNKNOWN)
#endif
        {
            child_abs = g_build_filename(abs_dir, ent, NULL);
            struct stat st;
            if (lstat(child_abs, &st) != 0) {
                continue;
            }
            if (S_ISLNK(st.st_mode)) {
                is_symlink = true;
            } else if (S_ISDIR(st.st_mode)) {
                is_dir = true;
            } else if (S_ISREG(st.st_mode)) {
                is_reg = true;
            }
        }
        if (is_symlink) {
            continue;
        }
        if (is_dir) {
            if (!include_ignored && lua_glob_skip_dir(ent)) {
                continue;
            }
            if (!include_dirs && depth >= max_depth) {
                continue;
            }
            g_autofree char *child_rel = (rel_prefix && *rel_prefix)
                                             ? g_strdup_printf("%s/%s", rel_prefix, ent)
                                             : g_strdup(ent);
            if (include_dirs) {
                const char *target = match_full ? child_rel : ent;
                if (tools_glob_match(pattern, target)) {
                    g_ptr_array_add(results, g_strconcat(child_rel, "/", NULL));
                }
            }
            if (depth < max_depth && (int)results->len < max_results && *stop_reason == 0) {
                if (!child_abs) {
                    child_abs = g_build_filename(abs_dir, ent, NULL);
                }
                lua_glob_walk(ctx, child_abs, child_rel, pattern, match_full, include_ignored,
                              include_dirs, max_results, max_depth, depth + 1, results,
                              stop_reason);
            }
        } else if (is_reg) {
            if (match_full) {
                g_autofree char *child_rel = (rel_prefix && *rel_prefix)
                                                 ? g_strdup_printf("%s/%s", rel_prefix, ent)
                                                 : g_strdup(ent);
                if (tools_glob_match(pattern, child_rel)) {
                    g_ptr_array_add(results, g_steal_pointer(&child_rel));
                }
            } else if (tools_glob_match(pattern, ent)) {
                char *child_rel = (rel_prefix && *rel_prefix)
                                      ? g_strdup_printf("%s/%s", rel_prefix, ent)
                                      : g_strdup(ent);
                g_ptr_array_add(results, child_rel);
            }
        }
    }
    closedir(d);
#endif
}

static gint lua_cmp_str_ptr(gconstpointer a, gconstpointer b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static int l_colo_glob(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    if (ctx && ctx->validate_only) {
        lua_pushnil(L);
        lua_pushstring(L, "colo.glob is disabled during validation");
        return 2;
    }
    const char *raw_pat = luaL_checkstring(L, 1);
    const char *dir = ".";
    int opts_idx = 0;
    if (lua_istable(L, 2)) {
        opts_idx = 2;
    } else {
        dir = luaL_optstring(L, 2, ".");
        if (lua_istable(L, 3)) {
            opts_idx = 3;
        }
    }
    bool include_ignored = false;
    bool include_dirs = false;
    int max_results = 2000;
    int max_depth = 32;
    if (opts_idx > 0) {
        lua_getfield(L, opts_idx, "include_ignored");
        include_ignored = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        lua_getfield(L, opts_idx, "dirs");
        include_dirs = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        lua_getfield(L, opts_idx, "max_results");
        if (lua_isnumber(L, -1)) {
            max_results = CLAMP((int)lua_tointeger(L, -1), 1, 20000);
        }
        lua_pop(L, 1);
        lua_getfield(L, opts_idx, "max_depth");
        if (lua_isnumber(L, -1)) {
            max_depth = CLAMP((int)lua_tointeger(L, -1), 0, 64);
        }
        lua_pop(L, 1);
    }

    g_autofree char *pattern = lua_norm_slashes(raw_pat);
    g_autofree char *full_dir = resolve_lua_path(ctx, dir);
    if (ctx && ctx->sandbox_tool) {
        const char *deny_reason = NULL;
        if (lua_is_blocked_read_path(ctx, full_dir, &deny_reason)) {
            lua_pushnil(L);
            lua_pushstring(L, deny_reason ? deny_reason : "read denied by workspace policy");
            return 2;
        }
    }
    if (!g_file_test(full_dir, G_FILE_TEST_IS_DIR)) {
        lua_pushnil(L);
        lua_pushstring(L, "directory not found");
        return 2;
    }
    bool match_full = strchr(pattern, '/') != NULL || strstr(pattern, "**") != NULL;
    g_autoptr(GPtrArray) results = g_ptr_array_new_with_free_func(g_free);
    int stop_reason = 0;
    lua_glob_walk(ctx, full_dir, "", pattern, match_full, include_ignored, include_dirs,
                  max_results, max_depth, 0, results, &stop_reason);
    if (stop_reason != 0) {
        g_clear_pointer(&results, g_ptr_array_unref);
        g_clear_pointer(&full_dir, g_free);
        g_clear_pointer(&pattern, g_free);
        if (stop_reason == 1) {
            ctx->cancelled = true;
            luaL_error(L, "%s", LUA_CANCEL_SENTINEL);
        }
        if (stop_reason == 2) {
            ctx->yielded = true;
            luaL_error(L, "%s", LUA_YIELD_SENTINEL);
        }
        ctx->timed_out = true;
        luaL_error(L, "%s", LUA_TIMEOUT_SENTINEL);
    }
    g_ptr_array_sort(results, lua_cmp_str_ptr);
    lua_createtable(L, (int)results->len, 0);
    for (guint i = 0; i < results->len; i++) {
        lua_pushstring(L, (const char *)results->pdata[i]);
        lua_rawseti(L, -2, (int)(i + 1));
    }
    tag_json_array(L, -1);
    return 1;
}

typedef struct {
    CURL *easy;
    struct curl_slist *hdrs;
    GString *resp;
    char *method;
    char *url;
    char *body;
    size_t body_len;
    long status;
    CURLcode rc;
    bool finished;
} HttpBatchItem;

static void http_batch_item_clear(HttpBatchItem *it) {
    if (!it) {
        return;
    }
    if (it->hdrs) {
        curl_slist_free_all(it->hdrs);
        it->hdrs = NULL;
    }
    if (it->resp) {
        g_string_free(it->resp, true);
        it->resp = NULL;
    }
    g_clear_pointer(&it->method, g_free);
    g_clear_pointer(&it->url, g_free);
    g_clear_pointer(&it->body, g_free);
}

static int l_colo_http_batch(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    if (ctx && ctx->validate_only) {
        lua_pushnil(L);
        lua_pushstring(L, "colo.http_batch is disabled during validation");
        return 2;
    }
    luaL_checktype(L, 1, LUA_TTABLE);
    int n = (int)lua_objlen(L, 1);
    if (n <= 0) {
        lua_newtable(L);
        tag_json_array(L, -1);
        return 1;
    }
    if (n > 32) {
        lua_pushnil(L);
        lua_pushstring(L, "http_batch supports at most 32 requests per call");
        return 2;
    }

    CURLM *multi = curl_multi_init();
    if (!multi) {
        lua_pushnil(L);
        lua_pushstring(L, "curl_multi_init failed");
        return 2;
    }

    HttpBatchItem *items = g_new0(HttpBatchItem, (size_t)n);
    for (int i = 0; i < n; i++) {
        lua_rawgeti(L, 1, i + 1);
        if (!lua_istable(L, -1)) {
            lua_pop(L, 1);
            items[i].rc = CURLE_URL_MALFORMAT;
            items[i].finished = true;
            items[i].resp = g_string_new(NULL);
            continue;
        }
        lua_getfield(L, -1, "method");
        items[i].method = g_strdup(lua_isstring(L, -1) ? lua_tostring(L, -1) : "GET");
        lua_pop(L, 1);

        lua_getfield(L, -1, "url");
        items[i].url = lua_isstring(L, -1) ? g_strdup(lua_tostring(L, -1)) : NULL;
        lua_pop(L, 1);

        lua_getfield(L, -1, "body");
        if (lua_isstring(L, -1)) {
            size_t bl = 0;
            const char *bp = lua_tolstring(L, -1, &bl);
            items[i].body = g_memdup2(bp, bl);
            items[i].body_len = bl;
        }
        lua_pop(L, 1);

        long req_timeout = 25;
        lua_getfield(L, -1, "timeout");
        if (lua_isnumber(L, -1)) {
            req_timeout = (long)MAX(0, lua_tointeger(L, -1));
        }
        lua_pop(L, 1);

        lua_getfield(L, -1, "headers");
        if (lua_istable(L, -1)) {
            lua_pushnil(L);
            while (lua_next(L, -2) != 0) {
                if (lua_type(L, -2) == LUA_TSTRING && lua_type(L, -1) == LUA_TSTRING) {
                    g_autofree char *line =
                        g_strdup_printf("%s: %s", lua_tostring(L, -2), lua_tostring(L, -1));
                    items[i].hdrs = curl_slist_append(items[i].hdrs, line);
                }
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
        lua_pop(L, 1); // pop request table

        items[i].resp = g_string_new(NULL);
        if (!items[i].url || !*items[i].url) {
            items[i].rc = CURLE_URL_MALFORMAT;
            items[i].finished = true;
            continue;
        }

        CURL *easy = curl_easy_init();
        if (!easy) {
            items[i].rc = CURLE_OUT_OF_MEMORY;
            items[i].finished = true;
            continue;
        }
        llm_configure_curl_ssl(easy);
        curl_easy_setopt(easy, CURLOPT_URL, items[i].url);
        curl_easy_setopt(easy, CURLOPT_CUSTOMREQUEST, items[i].method);
        curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(easy, CURLOPT_PROTOCOLS_STR, "http,https");
        curl_easy_setopt(easy, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
        curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(easy, CURLOPT_TIMEOUT, req_timeout);
        curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, lua_curl_write_cb);
        curl_easy_setopt(easy, CURLOPT_WRITEDATA, items[i].resp);
        curl_easy_setopt(easy, CURLOPT_PRIVATE, &items[i]);
        if (items[i].hdrs) {
            curl_easy_setopt(easy, CURLOPT_HTTPHEADER, items[i].hdrs);
        }
        if (items[i].body) {
            curl_easy_setopt(easy, CURLOPT_POSTFIELDS, items[i].body);
            curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE, (long)items[i].body_len);
        }
        items[i].easy = easy;
        curl_multi_add_handle(multi, easy);
    }

    int stop_reason = 0;
    int still_running = 1;
    while (still_running > 0) {
        if (lua_ctx_cancelled(ctx)) {
            stop_reason = 1;
            break;
        }
        if (lua_ctx_yielded(ctx)) {
            stop_reason = 2;
            break;
        }
        if (ctx && ctx->deadline_us > 0 && g_get_monotonic_time() >= ctx->deadline_us) {
            stop_reason = 3;
            break;
        }
        curl_multi_perform(multi, &still_running);
        int msgs_left = 0;
        CURLMsg *msg;
        while ((msg = curl_multi_info_read(multi, &msgs_left)) != NULL) {
            if (msg->msg == CURLMSG_DONE) {
                HttpBatchItem *it = NULL;
                curl_easy_getinfo(msg->easy_handle, CURLINFO_PRIVATE, &it);
                if (it) {
                    it->rc = msg->data.result;
                    curl_easy_getinfo(msg->easy_handle, CURLINFO_RESPONSE_CODE, &it->status);
                    it->finished = true;
                }
            }
        }
        if (still_running > 0) {
            curl_multi_poll(multi, NULL, 0, 50, NULL);
        }
    }

    // Drain any final completed messages and clean up handles before returning/throwing.
    for (int i = 0; i < n; i++) {
        if (items[i].easy) {
            if (!items[i].finished) {
                curl_easy_getinfo(items[i].easy, CURLINFO_RESPONSE_CODE, &items[i].status);
            }
            curl_multi_remove_handle(multi, items[i].easy);
            curl_easy_cleanup(items[i].easy);
            items[i].easy = NULL;
        }
    }
    curl_multi_cleanup(multi);

    if (stop_reason != 0) {
        for (int i = 0; i < n; i++) {
            http_batch_item_clear(&items[i]);
        }
        g_free(items);
        if (stop_reason == 1) {
            ctx->cancelled = true;
            luaL_error(L, "%s", LUA_CANCEL_SENTINEL);
        }
        if (stop_reason == 2) {
            ctx->yielded = true;
            luaL_error(L, "%s", LUA_YIELD_SENTINEL);
        }
        ctx->timed_out = true;
        luaL_error(L, "%s", LUA_TIMEOUT_SENTINEL);
        return 0;
    }

    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) {
        lua_createtable(L, 0, 4);
        lua_pushinteger(L, (lua_Integer)items[i].status);
        lua_setfield(L, -2, "status");
        bool ok = items[i].finished && items[i].rc == CURLE_OK && items[i].status >= 200 &&
                  items[i].status < 300;
        lua_pushboolean(L, ok ? 1 : 0);
        lua_setfield(L, -2, "ok");
        lua_pushlstring(L, items[i].resp ? items[i].resp->str : "",
                        items[i].resp ? items[i].resp->len : 0);
        lua_setfield(L, -2, "body");
        if (items[i].rc != CURLE_OK) {
            lua_pushstring(L, curl_easy_strerror(items[i].rc));
            lua_setfield(L, -2, "error");
        }
        lua_rawseti(L, -2, i + 1);
        http_batch_item_clear(&items[i]);
    }
    tag_json_array(L, -1);
    g_free(items);
    return 1;
}

static int l_colo_base64_encode(lua_State *L) {
    size_t len = 0;
    const char *data = luaL_checklstring(L, 1, &len);
    g_autofree char *enc = g_base64_encode((const guchar *)data, len);
    lua_pushstring(L, enc ? enc : "");
    return 1;
}

static int l_colo_base64_decode(lua_State *L) {
    const char *str = luaL_checkstring(L, 1);
    gsize out_len = 0;
    g_autofree guchar *dec = g_base64_decode(str, &out_len);
    if (!dec) {
        lua_pushnil(L);
        lua_pushstring(L, "invalid base64");
        return 2;
    }
    lua_pushlstring(L, (const char *)dec, out_len);
    return 1;
}

static int l_colo_hash(lua_State *L) {
    const char *algo = luaL_checkstring(L, 1);
    size_t len = 0;
    const char *data = luaL_checklstring(L, 2, &len);
    GChecksumType ct;
    if (g_ascii_strcasecmp(algo, "sha256") == 0) {
        ct = G_CHECKSUM_SHA256;
    } else if (g_ascii_strcasecmp(algo, "sha512") == 0) {
        ct = G_CHECKSUM_SHA512;
    } else if (g_ascii_strcasecmp(algo, "sha384") == 0) {
        ct = G_CHECKSUM_SHA384;
    } else if (g_ascii_strcasecmp(algo, "sha1") == 0) {
        ct = G_CHECKSUM_SHA1;
    } else if (g_ascii_strcasecmp(algo, "md5") == 0) {
        ct = G_CHECKSUM_MD5;
    } else {
        lua_pushnil(L);
        lua_pushstring(L, "unsupported hash algorithm (use sha256, sha512, sha384, sha1, md5)");
        return 2;
    }
    g_autofree char *hex = g_compute_checksum_for_data(ct, (const guchar *)data, len);
    lua_pushstring(L, hex ? hex : "");
    return 1;
}

static int l_colo_now_ms(lua_State *L) {
    lua_pushnumber(L, (lua_Number)(g_get_real_time() / 1000));
    return 1;
}

static int l_colo_sleep_ms(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    gint64 ms = CLAMP((gint64)luaL_checkinteger(L, 1), 0, 300000);
    gint64 end_us = g_get_monotonic_time() + ms * 1000;
    for (;;) {
        if (lua_ctx_cancelled(ctx)) {
            ctx->cancelled = true;
            luaL_error(L, "%s", LUA_CANCEL_SENTINEL);
        }
        if (lua_ctx_yielded(ctx)) {
            ctx->yielded = true;
            luaL_error(L, "%s", LUA_YIELD_SENTINEL);
        }
        if (ctx && ctx->deadline_us > 0 && g_get_monotonic_time() >= ctx->deadline_us) {
            ctx->timed_out = true;
            luaL_error(L, "%s", LUA_TIMEOUT_SENTINEL);
        }
        gint64 rem = end_us - g_get_monotonic_time();
        if (rem <= 0) {
            break;
        }
        g_usleep((gulong)MIN(rem, 20000));
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_sqlite_authorizer_rw(void *ud, int action, const char *arg1, const char *arg2,
                                    const char *dbname, const char *trigger) {
    (void)ud;
    (void)arg1;
    (void)arg2;
    (void)dbname;
    (void)trigger;
    if (action == SQLITE_ATTACH || action == SQLITE_DETACH) {
        return SQLITE_DENY;
    }
    return SQLITE_OK;
}

static int lua_sqlite_authorizer_ro(void *ud, int action, const char *arg1, const char *arg2,
                                    const char *dbname, const char *trigger) {
    (void)ud;
    (void)arg1;
    (void)arg2;
    (void)dbname;
    (void)trigger;
    if (action == SQLITE_ATTACH || action == SQLITE_DETACH) {
        return SQLITE_DENY;
    }
    switch (action) {
    case SQLITE_INSERT:
    case SQLITE_UPDATE:
    case SQLITE_DELETE:
    case SQLITE_CREATE_INDEX:
    case SQLITE_CREATE_TABLE:
    case SQLITE_CREATE_TEMP_INDEX:
    case SQLITE_CREATE_TEMP_TABLE:
    case SQLITE_CREATE_TEMP_TRIGGER:
    case SQLITE_CREATE_TEMP_VIEW:
    case SQLITE_CREATE_TRIGGER:
    case SQLITE_CREATE_VIEW:
    case SQLITE_DROP_INDEX:
    case SQLITE_DROP_TABLE:
    case SQLITE_DROP_TEMP_INDEX:
    case SQLITE_DROP_TEMP_TABLE:
    case SQLITE_DROP_TEMP_TRIGGER:
    case SQLITE_DROP_TEMP_VIEW:
    case SQLITE_DROP_TRIGGER:
    case SQLITE_DROP_VIEW:
    case SQLITE_ALTER_TABLE:
    case SQLITE_CREATE_VTABLE:
    case SQLITE_DROP_VTABLE:
        return SQLITE_DENY;
    default:
        return SQLITE_OK;
    }
}

static int l_colo_sqlite(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    if (ctx && ctx->validate_only) {
        lua_pushnil(L);
        lua_pushstring(L, "colo.sqlite is disabled during validation");
        return 2;
    }
    const char *path = luaL_checkstring(L, 1);
    const char *sql = luaL_checkstring(L, 2);
    bool is_mem = g_str_equal(path, ":memory:");
    g_autofree char *full = is_mem ? g_strdup(":memory:") : resolve_lua_path(ctx, path);

    if (!is_mem && ctx && ctx->confined && !lua_path_within_root(ctx, full)) {
        lua_pushnil(L);
        lua_pushstring(L, "path escapes builder sandbox");
        return 2;
    }

    int open_flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
    if (!is_mem && ctx && ctx->sandbox_tool) {
        if (ctx->read_only) {
            const char *deny_reason = NULL;
            if (lua_is_blocked_read_path(ctx, full, &deny_reason)) {
                lua_pushnil(L);
                lua_pushstring(L, deny_reason ? deny_reason : "read denied by workspace policy");
                return 2;
            }
            open_flags = SQLITE_OPEN_READONLY;
        } else {
            const char *deny_reason = NULL;
            if (lua_is_blocked_write_path(ctx, full, &deny_reason)) {
                lua_pushnil(L);
                lua_pushstring(L, deny_reason ? deny_reason : "write denied by workspace policy");
                return 2;
            }
            if (ctx->tc && ctx->tc->on_before_mutate && !strstr(full, "/.colosseum/") &&
                !strstr(full, "\\.colosseum\\")) {
                g_autofree char *norm = lua_canonical_path(full);
                ctx->tc->on_before_mutate(norm, ctx->tc->mutate_userdata);
            }
        }
    }

    if (!is_mem && (open_flags & SQLITE_OPEN_CREATE)) {
        g_autofree char *dir = g_path_get_dirname(full);
        if (dir && *dir) {
            g_mkdir_with_parents(dir, 0755);
        }
    }

    sqlite3 *db = NULL;
    bool owns_db = true;
    if (is_mem && ctx) {
        if (!ctx->mem_db) {
            int mrc = sqlite3_open_v2(":memory:", &ctx->mem_db,
                                      SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL);
            if (mrc != SQLITE_OK) {
                g_autofree char *msg =
                    g_strdup(ctx->mem_db ? sqlite3_errmsg(ctx->mem_db)
                                         : "failed to open sqlite memory database");
                if (ctx->mem_db) {
                    sqlite3_close(ctx->mem_db);
                    ctx->mem_db = NULL;
                }
                lua_pushnil(L);
                lua_pushstring(L, msg);
                return 2;
            }
            sqlite3_busy_timeout(ctx->mem_db, 3000);
        }
        db = ctx->mem_db;
        owns_db = false;
    } else {
        int rc = sqlite3_open_v2(full, &db, open_flags, NULL);
        if (rc != SQLITE_OK) {
            g_autofree char *msg =
                g_strdup(db ? sqlite3_errmsg(db) : "failed to open sqlite database");
            if (db) {
                sqlite3_close(db);
            }
            lua_pushnil(L);
            lua_pushstring(L, msg);
            return 2;
        }
        sqlite3_busy_timeout(db, 3000);
    }
    if (ctx && ctx->sandbox_tool) {
        // Non-memory DBs opened with SQLITE_OPEN_READONLY already enforce readonly errors in SQLite;
        // deny ATTACH/DETACH everywhere, and deny writes in :memory: when read_only is set.
        sqlite3_set_authorizer(db, (is_mem && ctx->read_only) ? lua_sqlite_authorizer_ro
                                                              : lua_sqlite_authorizer_rw,
                               ctx);
    }

    sqlite3_stmt *stmt = NULL;
    int rc = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK || !stmt) {
        g_autofree char *msg = g_strdup(sqlite3_errmsg(db));
        if (stmt) {
            sqlite3_finalize(stmt);
        }
        if (owns_db) {
            sqlite3_close(db);
        }
        lua_pushnil(L);
        lua_pushstring(L, msg ? msg : "sqlite prepare failed");
        return 2;
    }

    if (lua_istable(L, 3)) {
        int nparams = (int)lua_objlen(L, 3);
        for (int i = 1; i <= nparams; i++) {
            lua_rawgeti(L, 3, i);
            int t = lua_type(L, -1);
            if (t == LUA_TNIL) {
                sqlite3_bind_null(stmt, i);
            } else if (t == LUA_TBOOLEAN) {
                sqlite3_bind_int(stmt, i, lua_toboolean(L, -1) ? 1 : 0);
            } else if (t == LUA_TNUMBER) {
                double d = lua_tonumber(L, -1);
                if (isfinite(d) && d >= (double)G_MININT64 && d < 9223372036854775808.0 &&
                    trunc(d) == d) {
                    sqlite3_bind_int64(stmt, i, (sqlite3_int64)(gint64)d);
                } else {
                    sqlite3_bind_double(stmt, i, d);
                }
            } else if (t == LUA_TSTRING) {
                size_t sl = 0;
                const char *sp = lua_tolstring(L, -1, &sl);
                sqlite3_bind_text(stmt, i, sp, (int)sl, SQLITE_TRANSIENT);
            } else {
                lua_pop(L, 1);
                sqlite3_finalize(stmt);
                if (owns_db) {
                    sqlite3_close(db);
                }
                lua_pushnil(L);
                lua_pushstring(L, "unsupported sqlite parameter type");
                return 2;
            }
            lua_pop(L, 1);
        }
    }

    int ncols = sqlite3_column_count(stmt);
    if (ncols > 0) {
        lua_newtable(L);
        tag_json_array(L, -1);
        int row_idx = 1;
        while (row_idx <= 10000) {
            if ((row_idx & 63) == 0) {
                int stop = 0;
                if (lua_ctx_cancelled(ctx)) {
                    stop = 1;
                } else if (lua_ctx_yielded(ctx)) {
                    stop = 2;
                } else if (ctx && ctx->deadline_us > 0 &&
                           g_get_monotonic_time() >= ctx->deadline_us) {
                    stop = 3;
                }
                if (stop != 0) {
                    sqlite3_finalize(stmt);
                    if (owns_db) {
                        sqlite3_close(db);
                    }
                    g_clear_pointer(&full, g_free);
                    if (stop == 1) {
                        ctx->cancelled = true;
                        luaL_error(L, "%s", LUA_CANCEL_SENTINEL);
                    }
                    if (stop == 2) {
                        ctx->yielded = true;
                        luaL_error(L, "%s", LUA_YIELD_SENTINEL);
                    }
                    ctx->timed_out = true;
                    luaL_error(L, "%s", LUA_TIMEOUT_SENTINEL);
                }
            }
            rc = sqlite3_step(stmt);
            if (rc == SQLITE_DONE) {
                break;
            }
            if (rc != SQLITE_ROW) {
                g_autofree char *msg = g_strdup(sqlite3_errmsg(db));
                sqlite3_finalize(stmt);
                if (owns_db) {
                    sqlite3_close(db);
                }
                lua_pushnil(L);
                lua_pushstring(L, msg ? msg : "sqlite step failed");
                return 2;
            }
            lua_createtable(L, 0, ncols);
            for (int c = 0; c < ncols; c++) {
                const char *cname = sqlite3_column_name(stmt, c);
                int ct = sqlite3_column_type(stmt, c);
                if (ct == SQLITE_NULL) {
                    lua_pushnil(L);
                } else if (ct == SQLITE_INTEGER) {
                    lua_pushnumber(L, (lua_Number)sqlite3_column_int64(stmt, c));
                } else if (ct == SQLITE_FLOAT) {
                    lua_pushnumber(L, (lua_Number)sqlite3_column_double(stmt, c));
                } else if (ct == SQLITE_BLOB) {
                    const void *bp = sqlite3_column_blob(stmt, c);
                    int bl = sqlite3_column_bytes(stmt, c);
                    lua_pushlstring(L, bp ? (const char *)bp : "", (size_t)MAX(0, bl));
                } else {
                    const unsigned char *tp = sqlite3_column_text(stmt, c);
                    int tl = sqlite3_column_bytes(stmt, c);
                    lua_pushlstring(L, tp ? (const char *)tp : "", (size_t)MAX(0, tl));
                }
                lua_setfield(L, -2, cname ? cname : "");
            }
            lua_rawseti(L, -2, row_idx++);
        }
        sqlite3_finalize(stmt);
        if (owns_db) {
            sqlite3_close(db);
        }
        return 1;
    }

    rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
        g_autofree char *msg = g_strdup(sqlite3_errmsg(db));
        sqlite3_finalize(stmt);
        if (owns_db) {
            sqlite3_close(db);
        }
        lua_pushnil(L);
        lua_pushstring(L, msg ? msg : "sqlite execution failed");
        return 2;
    }
    int changes = sqlite3_changes(db);
    sqlite3_int64 last_id = sqlite3_last_insert_rowid(db);
    sqlite3_finalize(stmt);
    if (owns_db) {
        sqlite3_close(db);
    }
    lua_createtable(L, 0, 3);
    lua_pushboolean(L, 1);
    lua_setfield(L, -2, "ok");
    lua_pushinteger(L, (lua_Integer)changes);
    lua_setfield(L, -2, "changes");
    lua_pushnumber(L, (lua_Number)last_id);
    lua_setfield(L, -2, "last_insert_rowid");
    return 1;
}

static int l_colo_json_decode(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    g_autoptr(JsonParser) parser = json_parser_new();
    g_autoptr(GError) gerr = NULL;
    if (!json_parser_load_from_data(parser, s, (gssize)len, &gerr)) {
        lua_pushnil(L);
        lua_pushstring(L, gerr ? gerr->message : "invalid JSON");
        return 2;
    }
    push_json_node(L, json_parser_get_root(parser));
    return 1;
}

static char *pack_state_path(const LuaExecCtx *ctx) {
    const char *pname = (ctx && ctx->pack_name && *ctx->pack_name) ? ctx->pack_name : "default";
    g_autofree char *safe = g_strdup(pname);
    for (char *p = safe; *p; p++) {
        if (!g_ascii_isalnum(*p) && *p != '_' && *p != '-') {
            *p = '_';
        }
    }
    if (ctx && ctx->confined && ctx->root_path && *ctx->root_path) {
        g_autofree char *sdir = g_build_filename(ctx->root_path, ".builder-state", NULL);
        g_mkdir_with_parents(sdir, 0700);
        return g_strdup_printf("%s/%s.json", sdir, safe);
    }
    const char *xdg_state = g_getenv("XDG_STATE_HOME");
    const char *state_base = (xdg_state && *xdg_state) ? xdg_state : g_get_user_state_dir();
    g_autofree char *dir = g_build_filename(state_base, "colosseum", "pack-state", NULL);
    g_mkdir_with_parents(dir, 0700);
    return g_strdup_printf("%s/%s.json", dir, safe);
}

static int l_colo_state_get(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    if (ctx && ctx->validate_only) {
        lua_pushnil(L);
        return 1;
    }
    const char *key = luaL_checkstring(L, 1);
    g_autofree char *path = pack_state_path(ctx);
    g_autofree char *data = NULL;
    gsize len = 0;
    if (!g_file_get_contents(path, &data, &len, NULL) || !data || !len) {
        lua_pushnil(L);
        return 1;
    }
    g_autoptr(JsonParser) parser = json_parser_new();
    if (!json_parser_load_from_data(parser, data, (gssize)len, NULL)) {
        lua_pushnil(L);
        return 1;
    }
    JsonNode *root = json_parser_get_root(parser);
    if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
        lua_pushnil(L);
        return 1;
    }
    JsonObject *obj = json_node_get_object(root);
    if (!json_object_has_member(obj, key)) {
        lua_pushnil(L);
        return 1;
    }
    push_json_node(L, json_object_get_member(obj, key));
    return 1;
}

static int l_colo_state_set(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    if (ctx && ctx->validate_only) {
        lua_pushboolean(L, 0);
        return 1;
    }
    const char *key = luaL_checkstring(L, 1);
    g_autofree char *path = pack_state_path(ctx);

    g_autoptr(JsonParser) parser = json_parser_new();
    JsonObject *obj = NULL;
    g_autofree char *data = NULL;
    gsize len = 0;
    if (g_file_get_contents(path, &data, &len, NULL) && data && len > 0 &&
        json_parser_load_from_data(parser, data, (gssize)len, NULL)) {
        JsonNode *root = json_parser_get_root(parser);
        if (root && JSON_NODE_HOLDS_OBJECT(root)) {
            obj = json_object_ref(json_node_get_object(root));
        }
    }
    if (!obj) {
        obj = json_object_new();
    }

    if (lua_isnoneornil(L, 2)) {
        json_object_remove_member(obj, key);
    } else {
        json_object_set_member(obj, key, lua_value_to_json_node(L, 2));
    }

    JsonNode *out_root = json_node_new(JSON_NODE_OBJECT);
    json_node_take_object(out_root, obj);
    g_autoptr(JsonGenerator) gen = json_generator_new();
    json_generator_set_root(gen, out_root);
    g_autofree char *serialized = json_generator_to_data(gen, NULL);
    json_node_free(out_root);

    bool ok = serialized && g_file_set_contents_full(path, serialized, -1,
                                                     G_FILE_SET_CONTENTS_CONSISTENT, 0600, NULL);
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

static int l_colo_attach_image(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    if (ctx && ctx->validate_only) {
        lua_pushnil(L);
        lua_pushstring(L, "image attachment is disabled during validation");
        return 2;
    }
    const char *src = luaL_checkstring(L, 1);
    const char *detail = lua_isstring(L, 2) ? lua_tostring(L, 2) : NULL;
    if (!ctx || !ctx->tc) {
        lua_pushnil(L);
        lua_pushstring(L, "image attachment unavailable in this context");
        return 2;
    }
    g_autofree char *resolved = NULL;
    const char *target = src;
    if (!g_str_has_prefix(src, "data:image/") && !g_str_has_prefix(src, "https://") &&
        !g_str_has_prefix(src, "http://")) {
        resolved = resolve_lua_path(ctx, src);
        if (ctx->confined && !lua_path_within_root(ctx, resolved)) {
            lua_pushnil(L);
            lua_pushstring(L, "path escapes builder sandbox");
            return 2;
        }
        target = resolved;
    }
    char err[256] = {0};
    if (!tool_context_attach_image(ctx->tc, target, detail, err, sizeof err)) {
        lua_pushnil(L);
        lua_pushstring(L, *err ? err : "failed to attach image");
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int l_colo_attach_image_bytes(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    if (ctx && ctx->validate_only) {
        lua_pushnil(L);
        lua_pushstring(L, "image attachment is disabled during validation");
        return 2;
    }
    size_t len = 0;
    const char *data = luaL_checklstring(L, 1, &len);
    const char *hint = lua_isstring(L, 2) ? lua_tostring(L, 2) : "image/png";
    const char *detail = lua_isstring(L, 3) ? lua_tostring(L, 3) : NULL;
    if (!ctx || !ctx->tc) {
        lua_pushnil(L);
        lua_pushstring(L, "image attachment unavailable in this context");
        return 2;
    }
    char err[256] = {0};
    if (!tool_context_attach_image_bytes(ctx->tc, (const unsigned char *)data, len, hint, detail,
                                         err, sizeof err)) {
        lua_pushnil(L);
        lua_pushstring(L, *err ? err : "failed to attach image bytes");
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

static void register_colo_lib(lua_State *L, LuaExecCtx *ctx) {
    lua_pushlightuserdata(L, (void *)&REG_CTX_KEY);
    lua_pushlightuserdata(L, ctx);
    lua_rawset(L, LUA_REGISTRYINDEX);

    if (luaL_newmetatable(L, REG_JSON_ARRAY_MT)) {
        lua_pop(L, 1);
    } else {
        lua_pop(L, 1);
    }

    static const luaL_Reg funcs[] = {
        {"ok", l_colo_ok},
        {"err", l_colo_err},
        {"read", l_colo_read},
        {"write", l_colo_write},
        {"exists", l_colo_exists},
        {"list_dir", l_colo_list_dir},
        {"stat", l_colo_stat},
        {"glob", l_colo_glob},
        {"env", l_colo_env},
        {"exec", l_colo_exec},
        {"http", l_colo_http},
        {"http_batch", l_colo_http_batch},
        {"wait", l_colo_wait},
        {"json_encode", l_colo_json_encode},
        {"json_decode", l_colo_json_decode},
        {"json_array", l_colo_json_array},
        {"regex_match", l_colo_regex_match},
        {"regex_find_all", l_colo_regex_find_all},
        {"regex_replace", l_colo_regex_replace},
        {"base64_encode", l_colo_base64_encode},
        {"base64_decode", l_colo_base64_decode},
        {"hash", l_colo_hash},
        {"now_ms", l_colo_now_ms},
        {"sleep_ms", l_colo_sleep_ms},
        {"sqlite", l_colo_sqlite},
        {"state_get", l_colo_state_get},
        {"state_set", l_colo_state_set},
        {"attach_image", l_colo_attach_image},
        {"attach_image_bytes", l_colo_attach_image_bytes},
        {NULL, NULL},
    };
    lua_newtable(L);
    for (const luaL_Reg *f = funcs; f->name; f++) {
        lua_pushcfunction(L, f->func);
        lua_setfield(L, -2, f->name);
    }
    lua_setglobal(L, "colo");

    // Prepend addon directory to package.path so folder-based addons can require() sibling modules.
    if (ctx && ctx->pack_dir && *ctx->pack_dir) {
        lua_getglobal(L, "package");
        if (lua_istable(L, -1)) {
            lua_getfield(L, -1, "path");
            const char *old = lua_tostring(L, -1);
            g_autofree char *next = g_strdup_printf("%s/?.lua;%s/?/init.lua;%s", ctx->pack_dir,
                                                    ctx->pack_dir, old ? old : "");
            lua_pop(L, 1);
            lua_pushstring(L, next);
            lua_setfield(L, -2, "path");
        }
        lua_pop(L, 1);
    }
}

static void push_ctx_table(lua_State *L, const CommandSpec *spec, const char *root_path,
                           const char *argument, const char *body) {
    lua_createtable(L, 0, 5);
    lua_pushstring(L, (spec && spec->name) ? spec->name : "");
    lua_setfield(L, -2, "command");
    lua_pushstring(L, (spec && spec->pack_name) ? spec->pack_name : "");
    lua_setfield(L, -2, "pack");
    lua_pushstring(L, argument ? argument : "");
    lua_setfield(L, -2, "arg");
    lua_pushstring(L, body ? body : "");
    lua_setfield(L, -2, "body");
    lua_pushstring(L, root_path ? root_path : ".");
    lua_setfield(L, -2, "root");
}

// ---------- Pack Manifest Loader (*.lua / <dir>/pack.lua) ----------

static char *lua_field_dup_str(lua_State *L, int tbl_idx, const char *field) {
    lua_getfield(L, tbl_idx, field);
    char *out = lua_isstring(L, -1) ? g_strdup(lua_tostring(L, -1)) : NULL;
    lua_pop(L, 1);
    return out;
}

static bool lua_field_bool(lua_State *L, int tbl_idx, const char *field, bool def) {
    lua_getfield(L, tbl_idx, field);
    bool res = lua_isnil(L, -1) ? def : (lua_toboolean(L, -1) != 0);
    lua_pop(L, 1);
    return res;
}

static int lua_field_int(lua_State *L, int tbl_idx, const char *field, int def) {
    lua_getfield(L, tbl_idx, field);
    int res = lua_isnumber(L, -1) ? (int)lua_tointeger(L, -1) : def;
    lua_pop(L, 1);
    return res;
}

static char *lua_field_csv_or_str(lua_State *L, int tbl_idx, const char *field) {
    lua_getfield(L, tbl_idx, field);
    char *out = NULL;
    if (lua_isstring(L, -1)) {
        out = g_strdup(lua_tostring(L, -1));
    } else if (lua_istable(L, -1)) {
        int tidx = lua_gettop(L);
        GString *s = g_string_new(NULL);
        size_t n = lua_objlen(L, tidx);
        for (size_t i = 1; i <= n; i++) {
            lua_rawgeti(L, tidx, (int)i);
            if (lua_isstring(L, -1)) {
                const char *v = lua_tostring(L, -1);
                if (v && *v) {
                    g_string_append_printf(s, "%s%s", s->len ? "," : "", v);
                }
            }
            lua_pop(L, 1);
        }
        out = g_string_free(s, false);
    }
    lua_pop(L, 1);
    return out;
}

static bool lua_field_present(lua_State *L, int tbl_idx, const char *field) {
    lua_getfield(L, tbl_idx, field);
    bool present = !lua_isnil(L, -1);
    lua_pop(L, 1);
    return present;
}

static void register_lua_cmd_from_table(lua_State *L, int cmd_idx, const char *cname,
                                        ProtocolProfile *p, const char *pack_name,
                                        const char *pack_file, bool pack_enabled) {
    if (!cname || !*cname || !profile_valid_slug(cname) || !lua_istable(L, cmd_idx)) {
        return;
    }
    g_autofree char *sig = lua_field_dup_str(L, cmd_idx, "signature");
    g_autofree char *desc = lua_field_dup_str(L, cmd_idx, "description");
    g_autofree char *handler = lua_field_dup_str(L, cmd_idx, "handler");
    g_autofree char *webhook = lua_field_dup_str(L, cmd_idx, "webhook");
    g_autofree char *exec_cmd = lua_field_dup_str(L, cmd_idx, "exec");
    g_autofree char *reply = lua_field_dup_str(L, cmd_idx, "reply");
    bool hdr = lua_field_bool(L, cmd_idx, "header", true);
    bool body = lua_field_bool(L, cmd_idx, "body", false);
    bool en = pack_enabled && lua_field_bool(L, cmd_idx, "enabled", true);
    int timeout = lua_field_int(L, cmd_idx, "timeout", 30);
    if (timeout < 0) {
        timeout = 30; // 0 disables the timeout (trusted addons)
    }
    bool ends_turn = lua_field_bool(L, cmd_idx, "ends_turn", false);
    bool is_terminal = lua_field_bool(L, cmd_idx, "terminal", false);
    bool pauses_turn = lua_field_bool(L, cmd_idx, "pauses_turn", false);
    bool is_passive = lua_field_bool(L, cmd_idx, "passive", false);
    bool is_singleton = lua_field_bool(L, cmd_idx, "singleton", false);
    bool is_raw_body = lua_field_bool(L, cmd_idx, "raw_body", false);
    g_autofree char *effects_csv = lua_field_csv_or_str(L, cmd_idx, "effects");

    CmdTurnRole role = CMD_ROLE_ACTION;
    if (is_terminal) {
        role = CMD_ROLE_TERMINAL;
    } else if (pauses_turn) {
        role = CMD_ROLE_PAUSE;
    } else if (is_passive) {
        role = CMD_ROLE_PASSIVE;
    }
    unsigned eff_flags = profile_parse_effect_flags(effects_csv);

    lua_getfield(L, cmd_idx, "run");
    bool has_run = lua_isfunction(L, -1);
    lua_pop(L, 1);

    CustomCommandHandler hkind = CMD_HANDLER_LUA;
    g_autofree char *target = NULL;
    if (webhook && *webhook) {
        hkind = CMD_HANDLER_WEBHOOK;
        target = g_strdup(webhook);
    } else if (exec_cmd && *exec_cmd) {
        hkind = CMD_HANDLER_EXEC;
        target = g_strdup(exec_cmd);
    } else if (handler && (g_ascii_strcasecmp(handler, "event") == 0 ||
                           g_ascii_strcasecmp(handler, "log") == 0 ||
                           g_ascii_strcasecmp(handler, "none") == 0)) {
        hkind = CMD_HANDLER_EVENT;
        target = g_strdup(reply ? reply : "");
    } else if (handler && g_ascii_strcasecmp(handler, "external") == 0) {
        hkind = CMD_HANDLER_EXTERNAL;
        target = g_strdup("");
    } else if (!has_run) {
        // Scriptless declarative command inside a Lua pack (no run() function required).
        hkind = CMD_HANDLER_EVENT;
        target = g_strdup(reply ? reply : "");
    } else {
        hkind = CMD_HANDLER_LUA;
        target = g_strdup_printf("file:%s#%s", pack_file, cname);
    }
    profile_add_pack_command(p, pack_name, cname, sig, desc, hdr, body, hkind, target, timeout, en);
    profile_set_command_control(p, cname, role, ends_turn, is_singleton, is_raw_body, eff_flags);
}

static bool lua_pack_load_file_impl(ProtocolProfile *p, const char *path, bool validate_only,
                                    char *err, size_t err_size) {
    if (!p || !path || !*path) {
        if (err && err_size) {
            snprintf(err, err_size, "invalid lua pack path");
        }
        return false;
    }
    lua_State *L = luaL_newstate();
    if (!L) {
        if (err && err_size) {
            snprintf(err, err_size, "failed to allocate LuaJIT state");
        }
        return false;
    }
    luaL_openlibs(L);
    g_autofree char *pack_dir = g_path_get_dirname(path);
    LuaExecCtx ctx = {
        .root_path = pack_dir,
        .pack_dir = pack_dir,
        .deadline_us = validate_only ? (g_get_monotonic_time() + 2 * G_USEC_PER_SEC) : 0,
        .cancel_flag = NULL,
        .validate_only = validate_only,
        .sandbox_tool = validate_only,
    };
    register_colo_lib(L, &ctx);
    if (validate_only) {
        const char *strip_globals[] = {"os", "io", "ffi", "debug", "dofile", "loadfile", NULL};
        for (int i = 0; strip_globals[i]; i++) {
            lua_pushnil(L);
            lua_setglobal(L, strip_globals[i]);
        }
        lua_getglobal(L, "package");
        if (lua_istable(L, -1)) {
            lua_pushnil(L);
            lua_setfield(L, -2, "loadlib");
            lua_getfield(L, -1, "loaded");
            if (lua_istable(L, -1)) {
                for (int i = 0; strip_globals[i]; i++) {
                    lua_pushnil(L);
                    lua_setfield(L, -2, strip_globals[i]);
                }
            }
            lua_pop(L, 1);
            lua_getfield(L, -1, "preload");
            if (lua_istable(L, -1)) {
                lua_pushnil(L);
                lua_setfield(L, -2, "ffi");
            }
            lua_pop(L, 1);
            lua_getfield(L, -1, "loaders");
            if (lua_istable(L, -1)) {
                lua_pushnil(L);
                lua_rawseti(L, -2, 3);
                lua_pushnil(L);
                lua_rawseti(L, -2, 4);
            }
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
        lua_pushnil(L);
        lua_setglobal(L, "require");
    }
    lua_sethook(L, lua_watchdog_hook, LUA_MASKCOUNT, 10000);

    if (luaL_loadfile(L, path) != 0 || lua_pcall(L, 0, 1, 0) != 0) {
        const char *lerr = lua_tostring(L, -1);
        if (err && err_size) {
            snprintf(err, err_size, "Lua pack error: %s", lerr ? lerr : "unknown");
        }
        lua_close(L);
        lua_exec_ctx_cleanup(&ctx);
        return false;
    }
    if (!lua_istable(L, -1)) {
        if (err && err_size) {
            snprintf(err, err_size, "Lua pack '%s' must return a manifest table", path);
        }
        lua_close(L);
        lua_exec_ctx_cleanup(&ctx);
        return false;
    }
    int root_idx = lua_gettop(L);

    g_autofree char *name = lua_field_dup_str(L, root_idx, "name");
    if (!name || !*name) {
        g_autofree char *base = g_path_get_basename(path);
        if (g_ascii_strcasecmp(base, "pack.lua") == 0 ||
            g_ascii_strcasecmp(base, "agent.lua") == 0) {
            g_autofree char *pbase = g_path_get_basename(pack_dir);
            g_free(name);
            name = g_strdup(pbase);
        } else {
            char *dot = strrchr(base, '.');
            if (dot) {
                *dot = '\0';
            }
            g_free(name);
            name = g_strdup(base);
        }
    }
    g_strstrip(name);
    if (!profile_valid_slug(name)) {
        if (err && err_size) {
            snprintf(err, err_size, "invalid Lua pack name '%s'", name);
        }
        lua_close(L);
        lua_exec_ctx_cleanup(&ctx);
        return false;
    }
    PackInfo *existing = profile_find_pack(p, name);
    if (existing && existing->builtin) {
        if (err && err_size) {
            snprintf(err, err_size, "Lua pack cannot reuse built-in name '%s'", name);
        }
        lua_close(L);
        lua_exec_ctx_cleanup(&ctx);
        return false;
    }

    g_autofree char *desc = lua_field_dup_str(L, root_idx, "description");
    g_autofree char *instr = NULL;
    bool has_lua_instr = false;
    g_autofree char *p_style = NULL;
    bool has_lua_style = false;
    g_autofree char *p_section = NULL;
    bool has_lua_section = false;
    g_autofree char *p_examples = NULL;
    bool has_lua_example = false;
    bool has_lua_build_prompt = false;

    lua_getfield(L, root_idx, "instructions");
    int t_instr = lua_type(L, -1);
    if (t_instr == LUA_TSTRING) {
        instr = g_strdup(lua_tostring(L, -1));
    } else if (t_instr == LUA_TFUNCTION) {
        has_lua_instr = true;
    } else if (t_instr != LUA_TNIL) {
        if (err && err_size) {
            snprintf(err, err_size, "Lua pack field 'instructions' must be a string or function");
        }
        lua_pop(L, 1);
        lua_close(L);
        lua_exec_ctx_cleanup(&ctx);
        return false;
    }
    lua_pop(L, 1);

    // Top-level examples / example (string or function)
    const char *ex_key = NULL;
    lua_getfield(L, root_idx, "examples");
    if (!lua_isnil(L, -1)) {
        ex_key = "examples";
    } else {
        lua_pop(L, 1);
        lua_getfield(L, root_idx, "example");
        if (!lua_isnil(L, -1)) {
            ex_key = "example";
        }
    }
    if (ex_key) {
        int t_ex = lua_type(L, -1);
        if (t_ex == LUA_TSTRING) {
            p_examples = g_strdup(lua_tostring(L, -1));
        } else if (t_ex == LUA_TFUNCTION) {
            has_lua_example = true;
        } else {
            if (err && err_size) {
                snprintf(err, err_size, "Lua pack field '%s' must be a string or function", ex_key);
            }
            lua_pop(L, 1);
            lua_close(L);
            lua_exec_ctx_cleanup(&ctx);
            return false;
        }
    }
    lua_pop(L, 1);

    // Optional prompt = { style = ..., section = ..., example(s) = ... }
    lua_getfield(L, root_idx, "prompt");
    if (!lua_isnil(L, -1)) {
        if (!lua_istable(L, -1)) {
            if (err && err_size) {
                snprintf(err, err_size, "Lua pack field 'prompt' must be a table");
            }
            lua_pop(L, 1);
            lua_close(L);
            lua_exec_ctx_cleanup(&ctx);
            return false;
        }
        int pt_idx = lua_gettop(L);
        lua_getfield(L, pt_idx, "style");
        int t_st = lua_type(L, -1);
        if (t_st == LUA_TSTRING) {
            p_style = g_strdup(lua_tostring(L, -1));
        } else if (t_st == LUA_TFUNCTION) {
            has_lua_style = true;
        } else if (t_st != LUA_TNIL) {
            if (err && err_size) {
                snprintf(err, err_size,
                         "Lua pack field 'prompt.style' must be a string or function");
            }
            lua_pop(L, 2);
            lua_close(L);
            lua_exec_ctx_cleanup(&ctx);
            return false;
        }
        lua_pop(L, 1);

        lua_getfield(L, pt_idx, "section");
        int t_sec = lua_type(L, -1);
        if (t_sec == LUA_TSTRING) {
            p_section = g_strdup(lua_tostring(L, -1));
        } else if (t_sec == LUA_TFUNCTION) {
            has_lua_section = true;
        } else if (t_sec != LUA_TNIL) {
            if (err && err_size) {
                snprintf(err, err_size,
                         "Lua pack field 'prompt.section' must be a string or function");
            }
            lua_pop(L, 2);
            lua_close(L);
            lua_exec_ctx_cleanup(&ctx);
            return false;
        }
        lua_pop(L, 1);

        const char *pex_key = NULL;
        lua_getfield(L, pt_idx, "examples");
        if (!lua_isnil(L, -1)) {
            pex_key = "prompt.examples";
        } else {
            lua_pop(L, 1);
            lua_getfield(L, pt_idx, "example");
            if (!lua_isnil(L, -1)) {
                pex_key = "prompt.example";
            }
        }
        if (pex_key) {
            int t_pex = lua_type(L, -1);
            g_clear_pointer(&p_examples, g_free);
            has_lua_example = false;
            if (t_pex == LUA_TSTRING) {
                p_examples = g_strdup(lua_tostring(L, -1));
            } else if (t_pex == LUA_TFUNCTION) {
                has_lua_example = true;
            } else {
                if (err && err_size) {
                    snprintf(err, err_size, "Lua pack field '%s' must be a string or function",
                             pex_key);
                }
                lua_pop(L, 2);
                lua_close(L);
                lua_exec_ctx_cleanup(&ctx);
                return false;
            }
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);

    // Optional agent build_prompt(ctx)
    lua_getfield(L, root_idx, "build_prompt");
    int t_bp = lua_type(L, -1);
    if (t_bp == LUA_TFUNCTION) {
        has_lua_build_prompt = true;
    } else if (t_bp != LUA_TNIL) {
        if (err && err_size) {
            snprintf(err, err_size, "Lua pack field 'build_prompt' must be a function");
        }
        lua_pop(L, 1);
        lua_close(L);
        lua_exec_ctx_cleanup(&ctx);
        return false;
    }
    lua_pop(L, 1);

    bool default_agent = profile_path_is_agent_dir(path);
    bool is_agent = lua_field_present(L, root_idx, "agent")
                        ? lua_field_bool(L, root_idx, "agent", default_agent)
                        : default_agent;
    bool enabled = lua_field_present(L, root_idx, "enabled")
                       ? lua_field_bool(L, root_idx, "enabled", !is_agent)
                       : !is_agent;

    PackInfo *pk =
        profile_upsert_custom_pack(p, name, desc ? desc : "", instr ? instr : "", enabled, path);
    if (pk) {
        g_autofree char *aname = lua_field_dup_str(L, root_idx, "agent_name");
        g_autofree char *arole = lua_field_dup_str(L, root_idx, "role");
        g_autofree char *sprompt = lua_field_dup_str(L, root_idx, "system_prompt");
        bool rprompt = lua_field_bool(L, root_idx, "replace_prompt", false);
        bool has_scr = lua_field_present(L, root_idx, "scratch");
        bool scr_en = has_scr ? lua_field_bool(L, root_idx, "scratch", false) : false;
        g_autofree char *ppacks = lua_field_csv_or_str(L, root_idx, "packs");
        g_autofree char *fen = lua_field_csv_or_str(L, root_idx, "enable_packs");
        if (!fen) {
            fen = lua_field_csv_or_str(L, root_idx, "force_enable_packs");
        }
        g_autofree char *fdis = lua_field_csv_or_str(L, root_idx, "disable_packs");
        if (!fdis) {
            fdis = lua_field_csv_or_str(L, root_idx, "force_disable_packs");
        }
        g_autofree char *penable = lua_field_csv_or_str(L, root_idx, "enable");
        g_autofree char *pdisable = lua_field_csv_or_str(L, root_idx, "disable");
        int wake_iv = lua_field_int(L, root_idx, "wake_interval", 0);
        g_autofree char *wprompt = lua_field_dup_str(L, root_idx, "wake_prompt");
        lua_getfield(L, root_idx, "watch");
        bool has_watch = lua_isfunction(L, -1);
        lua_pop(L, 1);
        int watch_iv = lua_field_int(L, root_idx, "watch_interval", has_watch ? 30 : 0);
        profile_set_pack_agent(pk, is_agent, aname, arole, sprompt, rprompt, has_scr, scr_en,
                               ppacks, penable, pdisable, wake_iv, wprompt, has_watch, watch_iv);
        profile_set_pack_forced_packs(pk, fen, fdis);
        g_autofree char *tend_str = lua_field_dup_str(L, root_idx, "turn_end");
        TurnEndPolicy tend_pol = TURN_END_AUTO;
        bool has_tend = tend_str && profile_parse_turn_end(tend_str, &tend_pol);
        bool has_empty_end = lua_field_present(L, root_idx, "allow_empty_end");
        bool empty_end = has_empty_end ? lua_field_bool(L, root_idx, "allow_empty_end", false) : false;
        bool has_nowork = lua_field_present(L, root_idx, "no_workspace");
        bool nowork = has_nowork ? lua_field_bool(L, root_idx, "no_workspace", false) : false;
        profile_set_pack_turn_control(pk, has_tend, tend_pol, has_empty_end, empty_end, has_nowork,
                                      nowork);
        profile_set_pack_prompt(pk, p_style, p_section, p_examples, has_lua_instr, has_lua_style,
                                has_lua_section, has_lua_example, has_lua_build_prompt);
    }
    profile_clear_pack_commands(p, name);
    profile_clear_pack_skills(p, name);

    lua_getfield(L, root_idx, "commands");
    if (lua_istable(L, -1)) {
        int cmds_idx = lua_gettop(L);
        // Support both map form commands = { foo = { ... } } and array form commands = { { name="foo", ... } }
        lua_pushnil(L);
        while (lua_next(L, cmds_idx) != 0) {
            int val_idx = lua_gettop(L);
            if (lua_istable(L, val_idx)) {
                g_autofree char *explicit_name = lua_field_dup_str(L, val_idx, "name");
                const char *cname = explicit_name;
                if ((!cname || !*cname) && lua_type(L, -2) == LUA_TSTRING) {
                    cname = lua_tostring(L, -2);
                }
                if (cname && *cname) {
                    register_lua_cmd_from_table(L, val_idx, cname, p, name, path, enabled);
                }
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    // Optional bundled skills in unified Claude SKILL.md format (YAML frontmatter name:/description:):
    //   skills = { [[---\nname: risk-rules\ndescription: ...\n---\n\n# Guide\n...]] }
    //   skills = { { file = "skills/risk-rules/SKILL.md" } }
    // Also supports keyed forms (legacy & convenience):
    //   skills = { ["risk-rules"] = [[...]] }
    //   skills = { ["risk-rules"] = { summary = "...", body = [[...]] } }
    lua_getfield(L, root_idx, "skills");
    if (lua_istable(L, -1)) {
        int skills_idx = lua_gettop(L);
        lua_pushnil(L);
        while (lua_next(L, skills_idx) != 0) {
            int val_idx = lua_gettop(L);
            int ktype = lua_type(L, -2);
            const char *key_name = (ktype == LUA_TSTRING) ? lua_tostring(L, -2) : NULL;
            if (ktype == LUA_TSTRING || ktype == LUA_TNUMBER) {
                g_autofree char *sum = NULL;
                g_autofree char *sbody = NULL;
                if (lua_isstring(L, val_idx)) {
                    sbody = g_strdup(lua_tostring(L, val_idx));
                } else if (lua_istable(L, val_idx)) {
                    sum = lua_field_dup_str(L, val_idx, "summary");
                    if (!sum) {
                        sum = lua_field_dup_str(L, val_idx, "description");
                    }
                    sbody = lua_field_dup_str(L, val_idx, "body");
                    g_autofree char *sfile = lua_field_dup_str(L, val_idx, "file");
                    if ((!sbody || !*sbody) && sfile && *sfile && !validate_only) {
                        bool bad_rel =
                            g_path_is_absolute(sfile) || sfile[0] == '/' || sfile[0] == '\\' ||
                            (g_ascii_isalpha((guchar)sfile[0]) && sfile[1] == ':') ||
                            strstr(sfile, "..") != NULL;
                        if (!bad_rel) {
                            g_autofree char *fp = g_build_filename(pack_dir, sfile, NULL);
                            g_autofree char *canon_dir = lua_canonical_path(pack_dir);
                            g_autofree char *canon_fp = lua_canonical_path(fp);
                            size_t dlen = canon_dir ? strlen(canon_dir) : 0;
                            if (canon_dir && canon_fp && dlen > 0 &&
                                g_ascii_strncasecmp(canon_fp, canon_dir, dlen) == 0 &&
                                canon_fp[dlen] == '/' && !lua_path_is_symlink(fp)) {
                                g_free(sbody);
                                sbody = NULL;
                                g_file_get_contents(fp, &sbody, NULL, NULL);
                            }
                        }
                    }
                }
                if (sbody && *sbody) {
                    g_autofree char *fm_name = NULL;
                    profile_parse_skill_markdown(sbody, &fm_name, NULL);
                    const char *use_name =
                        (fm_name && *fm_name)
                            ? fm_name
                            : ((key_name && profile_valid_skill_name(key_name)) ? key_name : NULL);
                    if (use_name && *use_name) {
                        profile_add_addon_skill(p, name, use_name, sum ? sum : "", sbody);
                    }
                }
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    lua_close(L);
    lua_exec_ctx_cleanup(&ctx);
    return true;
}

bool lua_pack_load_file(ProtocolProfile *p, const char *path, char *err, size_t err_size) {
    return lua_pack_load_file_impl(p, path, false, err, err_size);
}

bool lua_pack_validate_file(ProtocolProfile *p, const char *path, char *err, size_t err_size) {
    return lua_pack_load_file_impl(p, path, true, err, err_size);
}

bool lua_pack_set_file_enabled(const char *path, bool enabled) {
    if (!path || !*path || !g_str_has_suffix(path, ".lua")) {
        return false;
    }
    g_autofree char *src = NULL;
    if (!g_file_get_contents(path, &src, NULL, NULL) || !src) {
        return false;
    }
    // Search only before any `commands =` block so per-command `enabled = ...` fields are untouched.
    size_t search_len = strlen(src);
    g_autoptr(GRegex) re_cmds = g_regex_new("\\bcommands\\s*=", 0, 0, NULL);
    g_autoptr(GMatchInfo) mi_cmds = NULL;
    if (re_cmds && g_regex_match(re_cmds, src, 0, &mi_cmds)) {
        gint cstart = -1, cend = -1;
        if (g_match_info_fetch_pos(mi_cmds, 0, &cstart, &cend) && cstart >= 0) {
            search_len = (size_t)cstart;
        }
    }
    g_autoptr(GRegex) re_en = g_regex_new("(\\benabled\\s*=\\s*)(true|false)", 0, 0, NULL);
    g_autoptr(GMatchInfo) mi_en = NULL;
    if (re_en && g_regex_match_full(re_en, src, (gssize)search_len, 0, 0, &mi_en, NULL)) {
        gint s1 = -1, e1 = -1, s2 = -1, e2 = -1;
        if (g_match_info_fetch_pos(mi_en, 1, &s1, &e1) &&
            g_match_info_fetch_pos(mi_en, 2, &s2, &e2) && s2 >= 0 && e2 >= s2) {
            g_autoptr(GString) updated = g_string_new_len(src, (gssize)s2);
            g_string_append(updated, enabled ? "true" : "false");
            g_string_append(updated, src + e2);
            return g_file_set_contents_full(path, updated->str, (gssize)updated->len,
                                            G_FILE_SET_CONTENTS_CONSISTENT, 0600, NULL);
        }
    }
    // No top-level `enabled =` found: insert it right after `return {`.
    g_autoptr(GRegex) re_ret = g_regex_new("\\breturn\\s*\\{", 0, 0, NULL);
    g_autoptr(GMatchInfo) mi_ret = NULL;
    if (re_ret && g_regex_match(re_ret, src, 0, &mi_ret)) {
        gint rstart = -1, rend = -1;
        if (g_match_info_fetch_pos(mi_ret, 0, &rstart, &rend) && rend >= 0) {
            g_autoptr(GString) updated = g_string_new_len(src, (gssize)rend);
            g_string_append_printf(updated, "\n  enabled = %s,", enabled ? "true" : "false");
            g_string_append(updated, src + rend);
            return g_file_set_contents_full(path, updated->str, (gssize)updated->len,
                                            G_FILE_SET_CONTENTS_CONSISTENT, 0600, NULL);
        }
    }
    return false;
}

// ---------- Lua Command Execution ----------

static void attach_lua_images_field(lua_State *L, int tbl_idx, LuaExecCtx *ctx) {
    if (!ctx || !ctx->tc) {
        return;
    }
    lua_getfield(L, tbl_idx, "images");
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        return;
    }
    int arr_idx = lua_gettop(L);
    size_t n = MIN(lua_objlen(L, arr_idx), (size_t)4);
    for (size_t i = 1; i <= n; i++) {
        lua_rawgeti(L, arr_idx, (int)i);
        if (lua_isstring(L, -1)) {
            const char *s = lua_tostring(L, -1);
            if (s && *s) {
                g_autofree char *res = NULL;
                const char *tgt = s;
                if (!g_str_has_prefix(s, "data:image/") && !g_str_has_prefix(s, "https://") &&
                    !g_str_has_prefix(s, "http://")) {
                    res = resolve_lua_path(ctx, s);
                    tgt = res;
                }
                tool_context_attach_image(ctx->tc, tgt, NULL, NULL, 0);
            }
        } else if (lua_istable(L, -1)) {
            int item_idx = lua_gettop(L);
            g_autofree char *detail = lua_field_dup_str(L, item_idx, "detail");
            lua_getfield(L, item_idx, "bytes");
            if (lua_isstring(L, -1)) {
                size_t blen = 0;
                const char *bdata = lua_tolstring(L, -1, &blen);
                g_autofree char *mime = lua_field_dup_str(L, item_idx, "mime");
                tool_context_attach_image_bytes(ctx->tc, (const unsigned char *)bdata, blen,
                                                mime ? mime : "image/png", detail, NULL, 0);
                lua_pop(L, 1);
            } else {
                lua_pop(L, 1);
                g_autofree char *url = lua_field_dup_str(L, item_idx, "url");
                if (!url) {
                    url = lua_field_dup_str(L, item_idx, "path");
                }
                if (url && *url) {
                    g_autofree char *res = NULL;
                    const char *tgt = url;
                    if (!g_str_has_prefix(url, "data:image/") &&
                        !g_str_has_prefix(url, "https://") &&
                        !g_str_has_prefix(url, "http://")) {
                        res = resolve_lua_path(ctx, url);
                        tgt = res;
                    }
                    tool_context_attach_image(ctx->tc, tgt, detail, NULL, 0);
                }
            }
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
}

static char *extract_lua_return(lua_State *L, int base_top, const char **kind) {
    int nret = lua_gettop(L) - base_top;
    if (nret <= 0) {
        *kind = "out";
        return g_strdup("");
    }
    int first = base_top + 1;
    // Form 1: colo.ok("...") / colo.err("...") table { ok = bool, output = string, images = {...} }
    if (lua_istable(L, first)) {
        attach_lua_images_field(L, first, get_exec_ctx(L));
        lua_getfield(L, first, "ok");
        bool has_ok = !lua_isnil(L, -1);
        bool ok_val = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);

        lua_getfield(L, first, "output");
        const char *out_s = lua_isstring(L, -1) ? lua_tostring(L, -1) : NULL;
        g_autofree char *out_dup = out_s ? g_strdup(out_s) : NULL;
        lua_pop(L, 1);

        lua_getfield(L, first, "error");
        const char *err_s = lua_isstring(L, -1) ? lua_tostring(L, -1) : NULL;
        g_autofree char *err_dup = err_s ? g_strdup(err_s) : NULL;
        lua_pop(L, 1);

        if (has_ok || out_dup || err_dup) {
            *kind = (has_ok && !ok_val) || (!has_ok && err_dup && !out_dup) ? "err" : "out";
            const char *msg = (((*kind)[0] == 'e') && err_dup) ? err_dup : (out_dup ? out_dup : "");
            return g_strdup(msg);
        }
        // Arbitrary table -> JSON encode for clean output to the agent
        g_autoptr(JsonBuilder) b = json_builder_new();
        lua_to_json_builder(L, first, b, 0);
        g_autoptr(JsonGenerator) gen = json_generator_new();
        g_autoptr(JsonNode) root = json_builder_get_root(b);
        json_generator_set_root(gen, root);
        *kind = "out";
        char *js = json_generator_to_data(gen, NULL);
        return js ? js : g_strdup("{}");
    }
    // Form 2: return false/nil, "error message"
    if (lua_isnil(L, first) || (lua_isboolean(L, first) && !lua_toboolean(L, first))) {
        *kind = "err";
        if (nret >= 2 && lua_isstring(L, first + 1)) {
            return g_strdup(lua_tostring(L, first + 1));
        }
        return g_strdup("command returned error");
    }
    // Form 3: return true, "output"
    if (lua_isboolean(L, first) && lua_toboolean(L, first)) {
        *kind = "out";
        if (nret >= 2 && lua_isstring(L, first + 1)) {
            return g_strdup(lua_tostring(L, first + 1));
        }
        return g_strdup("ok");
    }
    // Form 4: return "output string" (or number)
    *kind = "out";
    size_t len = 0;
    const char *s = lua_tolstring(L, first, &len);
    return s ? g_strndup(s, len) : g_strdup("");
}

char *lua_pack_execute(ToolContext *tc, const CommandSpec *spec, const char *root_path,
                       const char *argument, const char *body, volatile gint *cancel_flag,
                       const char **kind) {
    *kind = "err";
    const char *cname = (spec && spec->name) ? spec->name : "lua";
    const char *target = (spec && spec->handler_target) ? spec->handler_target : "";
    if (!*target) {
        return g_strdup_printf("%s: missing Lua handler script", cname);
    }

    lua_State *L = luaL_newstate();
    if (!L) {
        return g_strdup_printf("%s: failed to create LuaJIT state", cname);
    }
    luaL_openlibs(L);

    g_autofree char *pack_dir = NULL;
    if (g_str_has_prefix(target, "file:")) {
        const char *pstart = target + 5;
        const char *hash = strrchr(pstart, '#');
        g_autofree char *fpath = hash ? g_strndup(pstart, (size_t)(hash - pstart)) : g_strdup(pstart);
        pack_dir = g_path_get_dirname(fpath);
    } else if (g_str_has_prefix(target, "script:")) {
        pack_dir = g_path_get_dirname(target + 7);
    } else {
        pack_dir = g_strdup(root_path ? root_path : ".");
    }

    int timeout_sec = spec ? spec->timeout_sec : 30;
    if (timeout_sec < 0) {
        timeout_sec = 30; // 0 = no deadline for trusted addons
    }
    LuaExecCtx ctx = {
        .tc = tc,
        .root_path = (root_path && *root_path) ? root_path : ".",
        .pack_dir = pack_dir,
        .pack_name = (spec && spec->pack_name) ? spec->pack_name : cname,
        .deadline_us = timeout_sec > 0
                           ? g_get_monotonic_time() + (gint64)timeout_sec * G_USEC_PER_SEC
                           : 0,
        .cancel_flag = cancel_flag,
    };
    register_colo_lib(L, &ctx);
    lua_sethook(L, lua_watchdog_hook, LUA_MASKCOUNT, 10000);

    // Expose global `ctx` for inline chunks and scripts alike.
    push_ctx_table(L, spec, ctx.root_path, argument, body);
    lua_setglobal(L, "ctx");

    g_autofree char *raw_out = NULL;
    const char *res_kind = "err";

    if (g_str_has_prefix(target, "file:")) {
        const char *pstart = target + 5;
        const char *hash = strrchr(pstart, '#');
        g_autofree char *fpath = hash ? g_strndup(pstart, (size_t)(hash - pstart)) : g_strdup(pstart);
        const char *fn_key = (hash && hash[1]) ? hash + 1 : cname;

        if (luaL_loadfile(L, fpath) != 0 || lua_pcall(L, 0, 1, 0) != 0) {
            raw_out = g_strdup_printf("lua error: %s", lua_tostring(L, -1));
            goto finish;
        }
        if (!lua_istable(L, -1)) {
            raw_out = g_strdup("lua pack did not return a table");
            goto finish;
        }
        lua_getfield(L, -1, "commands");
        if (!lua_istable(L, -1)) {
            raw_out = g_strdup("lua pack missing 'commands' table");
            goto finish;
        }
        int cmds_idx = lua_gettop(L);
        bool found_fn = false;
        // Direct lookup commands[fn_key].run
        lua_getfield(L, cmds_idx, fn_key);
        if (lua_istable(L, -1)) {
            lua_getfield(L, -1, "run");
            if (lua_isfunction(L, -1)) {
                found_fn = true;
            } else {
                lua_pop(L, 2);
            }
        } else {
            lua_pop(L, 1);
        }
        // Fallback: array form commands = { { name = fn_key, run = function(ctx) ... end } }
        if (!found_fn) {
            lua_pushnil(L);
            while (lua_next(L, cmds_idx) != 0) {
                if (lua_istable(L, -1)) {
                    g_autofree char *en = lua_field_dup_str(L, -1, "name");
                    if (en && g_str_equal(en, fn_key)) {
                        lua_getfield(L, -1, "run");
                        if (lua_isfunction(L, -1)) {
                            found_fn = true;
                            break;
                        }
                        lua_pop(L, 1);
                    }
                }
                lua_pop(L, 1);
            }
        }
        if (!found_fn) {
            raw_out = g_strdup_printf("lua pack command '%s' missing run(ctx) function", fn_key);
            goto finish;
        }
        int base_top = lua_gettop(L) - 1;
        push_ctx_table(L, spec, ctx.root_path, argument, body);
        if (lua_pcall(L, 1, LUA_MULTRET, 0) != 0) {
            raw_out = g_strdup_printf("lua error: %s", lua_tostring(L, -1));
            res_kind = "err";
            goto finish;
        }
        raw_out = extract_lua_return(L, base_top, &res_kind);
    } else if (g_str_has_prefix(target, "script:")) {
        const char *spath = target + 7;
        int base_top = lua_gettop(L);
        if (luaL_loadfile(L, spath) != 0 || lua_pcall(L, 0, LUA_MULTRET, 0) != 0) {
            raw_out = g_strdup_printf("lua error: %s", lua_tostring(L, -1));
            goto finish;
        }
        if (lua_gettop(L) > base_top && lua_isfunction(L, base_top + 1)) {
            lua_pushvalue(L, base_top + 1);
            push_ctx_table(L, spec, ctx.root_path, argument, body);
            int call_base = lua_gettop(L) - 2;
            if (lua_pcall(L, 1, LUA_MULTRET, 0) != 0) {
                raw_out = g_strdup_printf("lua error: %s", lua_tostring(L, -1));
                res_kind = "err";
                goto finish;
            }
            raw_out = extract_lua_return(L, call_base, &res_kind);
        } else {
            raw_out = extract_lua_return(L, base_top, &res_kind);
        }
    } else {
        // Inline LuaJIT chunk
        int base_top = lua_gettop(L);
        if (luaL_loadbuffer(L, target, strlen(target), cname) != 0 ||
            lua_pcall(L, 0, LUA_MULTRET, 0) != 0) {
            raw_out = g_strdup_printf("lua error: %s", lua_tostring(L, -1));
            goto finish;
        }
        if (lua_gettop(L) > base_top && lua_isfunction(L, base_top + 1)) {
            lua_pushvalue(L, base_top + 1);
            push_ctx_table(L, spec, ctx.root_path, argument, body);
            int call_base = lua_gettop(L) - 2;
            if (lua_pcall(L, 1, LUA_MULTRET, 0) != 0) {
                raw_out = g_strdup_printf("lua error: %s", lua_tostring(L, -1));
                res_kind = "err";
                goto finish;
            }
            raw_out = extract_lua_return(L, call_base, &res_kind);
        } else {
            raw_out = extract_lua_return(L, base_top, &res_kind);
        }
    }

finish:
    lua_close(L);
    lua_exec_ctx_cleanup(&ctx);
    *kind = res_kind;
    g_autofree char *escaped = tools_escape_sigils(raw_out ? raw_out : "");
    if (*escaped) {
        return g_strdup_printf("%s\n%s", cname, escaped);
    }
    return g_strdup_printf("%s ok", cname);
}

char *lua_pack_run_watcher(const char *pack_path, const char *pack_name, const char *root_path,
                           volatile gint *cancel_flag) {
    if (!pack_path || !*pack_path || !g_str_has_suffix(pack_path, ".lua")) {
        return NULL;
    }
    lua_State *L = luaL_newstate();
    if (!L) {
        return NULL;
    }
    luaL_openlibs(L);
    g_autofree char *pack_dir = g_path_get_dirname(pack_path);
    LuaExecCtx ctx = {
        .root_path = (root_path && *root_path) ? root_path : ".",
        .pack_dir = pack_dir,
        .pack_name = (pack_name && *pack_name) ? pack_name : "watch",
        .deadline_us = 0, // trusted local pack; the cancel flag still stops it
        .cancel_flag = cancel_flag,
    };
    register_colo_lib(L, &ctx);
    lua_sethook(L, lua_watchdog_hook, LUA_MASKCOUNT, 10000);

    char *trigger = NULL;
    if (luaL_loadfile(L, pack_path) != 0 || lua_pcall(L, 0, 1, 0) != 0) {
        goto done;
    }
    if (!lua_istable(L, -1)) {
        goto done;
    }
    lua_getfield(L, -1, "watch");
    if (!lua_isfunction(L, -1)) {
        goto done;
    }
    lua_createtable(L, 0, 3);
    lua_pushstring(L, ctx.pack_name);
    lua_setfield(L, -2, "pack");
    lua_pushstring(L, ctx.root_path);
    lua_setfield(L, -2, "root");
    lua_pushnumber(L, (lua_Number)(g_get_real_time() / G_USEC_PER_SEC));
    lua_setfield(L, -2, "now");
    if (lua_pcall(L, 1, 1, 0) != 0) {
        goto done;
    }
    if (lua_isstring(L, -1)) {
        const char *s = lua_tostring(L, -1);
        if (s && *s) {
            trigger = g_strstrip(g_strdup(s));
            if (!*trigger) {
                g_clear_pointer(&trigger, g_free);
            }
        }
    } else if (lua_istable(L, -1)) {
        bool wake = lua_field_bool(L, -1, "wake", true);
        if (wake) {
            g_autofree char *msg = lua_field_dup_str(L, -1, "message");
            if (msg && *msg) {
                trigger = g_strstrip(g_strdup(msg));
                if (!*trigger) {
                    g_clear_pointer(&trigger, g_free);
                }
            }
        }
    }

done:
    lua_close(L);
    lua_exec_ctx_cleanup(&ctx);
    return trigger;
}

// ---------- Built-in `&lua` Runtime Tool ----------

static int l_tool_print(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    if (!ctx || !ctx->stdout_buf) {
        return 0;
    }
    int n = lua_gettop(L);
    lua_getglobal(L, "tostring");
    for (int i = 1; i <= n; i++) {
        lua_pushvalue(L, -1);
        lua_pushvalue(L, i);
        lua_call(L, 1, 1);
        size_t len = 0;
        const char *s = lua_tolstring(L, -1, &len);
        if (i > 1 && ctx->stdout_buf->len < 512 * 1024) {
            g_string_append_c(ctx->stdout_buf, '\t');
        }
        if (s && len > 0 && ctx->stdout_buf->len < 512 * 1024) {
            size_t take = MIN(len, (size_t)(512 * 1024 - ctx->stdout_buf->len));
            g_string_append_len(ctx->stdout_buf, s, (gssize)take);
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    if (ctx->stdout_buf->len < 512 * 1024) {
        g_string_append_c(ctx->stdout_buf, '\n');
    }
    return 0;
}

static int l_tool_os_exit(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    int code = 0;
    if (lua_isboolean(L, 1)) {
        code = lua_toboolean(L, 1) ? 0 : 1;
    } else if (lua_isnumber(L, 1)) {
        code = (int)lua_tointeger(L, 1);
    }
    if (ctx) {
        ctx->exited = true;
        ctx->exit_code = code;
    }
    return luaL_error(L, "%s", LUA_EXIT_SENTINEL);
}

static int l_tool_sandbox_deny(lua_State *L) {
    return luaL_error(L, "operation denied in &lua sandbox (use colo.* helpers)");
}

static int l_tool_policy_io_open(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    int orig_top = lua_gettop(L);
    const char *path = luaL_checkstring(L, 1);
    const char *mode = luaL_optstring(L, 2, "r");
    bool is_write = mode && (strchr(mode, 'w') || strchr(mode, 'a') || strchr(mode, '+'));
    g_autofree char *full = resolve_lua_path(ctx, path);
    if (ctx && ctx->sandbox_tool) {
        const char *deny_reason = NULL;
        if (is_write) {
            if (lua_is_blocked_write_path(ctx, full, &deny_reason)) {
                lua_pushnil(L);
                lua_pushstring(L, deny_reason ? deny_reason : "write denied by workspace policy");
                return 2;
            }
            if (ctx->tc && ctx->tc->on_before_mutate && !strstr(full, "/.colosseum/") &&
                !strstr(full, "\\.colosseum\\")) {
                g_autofree char *norm = lua_canonical_path(full);
                ctx->tc->on_before_mutate(norm, ctx->tc->mutate_userdata);
            }
        } else if (lua_is_blocked_read_path(ctx, full, &deny_reason)) {
            lua_pushnil(L);
            lua_pushstring(L, deny_reason ? deny_reason : "read denied by workspace policy");
            return 2;
        }
    }
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_pushstring(L, full);
    g_clear_pointer(&full, g_free);
    if (orig_top >= 2) {
        lua_pushvalue(L, 2);
        lua_call(L, 2, LUA_MULTRET);
    } else {
        lua_call(L, 1, LUA_MULTRET);
    }
    return lua_gettop(L) - orig_top;
}

static int l_tool_policy_io_input_or_lines(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    if (lua_gettop(L) >= 1 && lua_isstring(L, 1)) {
        const char *path = lua_tostring(L, 1);
        g_autofree char *full = resolve_lua_path(ctx, path);
        if (ctx && ctx->sandbox_tool) {
            const char *deny_reason = NULL;
            if (lua_is_blocked_read_path(ctx, full, &deny_reason)) {
                g_clear_pointer(&full, g_free);
                return luaL_error(L, "%s", deny_reason ? deny_reason : "read denied");
            }
        }
        lua_pushstring(L, full);
        g_clear_pointer(&full, g_free);
        lua_replace(L, 1);
    }
    int nargs = lua_gettop(L);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, nargs, LUA_MULTRET);
    return lua_gettop(L);
}

static int l_tool_policy_loadfile(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    if (lua_gettop(L) < 1 || lua_isnil(L, 1)) {
        lua_pushnil(L);
        lua_pushstring(L, "loadfile from stdin is disabled in &lua sandbox");
        return 2;
    }
    const char *path = luaL_checkstring(L, 1);
    g_autofree char *full = resolve_lua_path(ctx, path);
    if (ctx && ctx->sandbox_tool) {
        const char *deny_reason = NULL;
        if (lua_is_blocked_read_path(ctx, full, &deny_reason)) {
            lua_pushnil(L);
            lua_pushstring(L, deny_reason ? deny_reason : "read denied by workspace policy");
            return 2;
        }
    }
    int orig_top = lua_gettop(L);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_pushstring(L, full);
    g_clear_pointer(&full, g_free);
    for (int i = 2; i <= orig_top; i++) {
        lua_pushvalue(L, i);
    }
    lua_call(L, orig_top, LUA_MULTRET);
    return lua_gettop(L) - orig_top;
}

static int l_tool_policy_dofile(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    if (lua_gettop(L) < 1 || lua_isnil(L, 1)) {
        return luaL_error(L, "dofile from stdin is disabled in &lua sandbox");
    }
    const char *path = luaL_checkstring(L, 1);
    g_autofree char *full = resolve_lua_path(ctx, path);
    if (ctx && ctx->sandbox_tool) {
        const char *deny_reason = NULL;
        if (lua_is_blocked_read_path(ctx, full, &deny_reason)) {
            g_clear_pointer(&full, g_free);
            return luaL_error(L, "%s", deny_reason ? deny_reason : "read denied by workspace policy");
        }
    }
    int orig_top = lua_gettop(L);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_pushstring(L, full);
    g_clear_pointer(&full, g_free);
    lua_call(L, 1, LUA_MULTRET);
    return lua_gettop(L) - orig_top;
}

static int l_tool_io_write(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    if (!ctx || !ctx->stdout_buf) {
        lua_pushboolean(L, 1);
        return 1;
    }
    int n = lua_gettop(L);
    for (int i = 1; i <= n; i++) {
        size_t len = 0;
        const char *s = lua_tolstring(L, i, &len);
        if (s && ctx->stdout_buf->len < 512 * 1024) {
            gsize take = MIN(len, (size_t)(512 * 1024 - ctx->stdout_buf->len));
            g_string_append_len(ctx->stdout_buf, s, (gssize)take);
        }
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int l_tool_io_flush(lua_State *L) {
    lua_pushboolean(L, 1);
    return 1;
}

static int l_tool_policy_lua_loader(lua_State *L) {
    LuaExecCtx *ctx = get_exec_ctx(L);
    const char *modname = luaL_checkstring(L, 1);
    if (g_str_equal(modname, "ffi") || g_str_has_prefix(modname, "ffi.") ||
        g_str_equal(modname, "debug") || g_str_has_prefix(modname, "debug.")) {
        lua_pushstring(L, "\n\tdisabled in &lua sandbox");
        return 1;
    }
    bool raise_err = false;
    bool loaded = false;
    {
        lua_getglobal(L, "package");
        g_autofree char *ppath = NULL;
        if (lua_istable(L, -1)) {
            lua_getfield(L, -1, "path");
            if (lua_isstring(L, -1)) {
                ppath = g_strdup(lua_tostring(L, -1));
            }
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
        if (!ppath || !*ppath) {
            lua_pushstring(L, "\n\tno package.path");
            return 1;
        }
        g_autofree char *relmod = g_strdup(modname);
        for (char *c = relmod; *c; c++) {
            if (*c == '.') {
                *c = '/';
            }
        }
        g_auto(GStrv) tmpls = g_strsplit(ppath, ";", -1);
        g_autoptr(GString) errbuf = g_string_new(NULL);
        for (char **tp = tmpls; tp && *tp; tp++) {
            if (!**tp) {
                continue;
            }
            g_auto(GStrv) parts = g_strsplit(*tp, "?", -1);
            g_autofree char *cand = g_strjoinv(relmod, parts);
            g_autofree char *full = resolve_lua_path(ctx, cand);
            if (!g_file_test(full, G_FILE_TEST_IS_REGULAR)) {
                g_string_append_printf(errbuf, "\n\tno file '%s'", cand);
                continue;
            }
            const char *deny_reason = NULL;
            if (ctx && ctx->sandbox_tool && lua_is_blocked_read_path(ctx, full, &deny_reason)) {
                g_string_append_printf(errbuf, "\n\tblocked '%s': %s", cand,
                                       deny_reason ? deny_reason : "policy");
                continue;
            }
            int rc = luaL_loadfile(L, full);
            if (rc == 0) {
                loaded = true;
                break;
            }
            const char *lerr = lua_tostring(L, -1);
            lua_pushfstring(L, "error loading module '%s' from file '%s':\n\t%s", modname, cand,
                            lerr ? lerr : "syntax error");
            lua_remove(L, -2);
            raise_err = true;
            break;
        }
        if (!loaded && !raise_err) {
            lua_pushstring(L, errbuf->str);
        }
    }
    if (raise_err) {
        return lua_error(L);
    }
    return 1;
}

static void sandbox_lua_tool_state(lua_State *L, bool read_only, const LuaExecCtx *ctx) {
    (void)read_only;
    // Capture print() so output never corrupts TUI or stdio NDJSON.
    lua_pushcfunction(L, l_tool_print);
    lua_setglobal(L, "print");

    // Policy-wrap loadfile and dofile to resolve against root_path and enforce sandbox policy.
    lua_getglobal(L, "loadfile");
    if (lua_isfunction(L, -1)) {
        lua_pushcclosure(L, l_tool_policy_loadfile, 1);
        lua_setglobal(L, "loadfile");
    } else {
        lua_pop(L, 1);
    }
    lua_getglobal(L, "dofile");
    if (lua_isfunction(L, -1)) {
        lua_pushcclosure(L, l_tool_policy_dofile, 1);
        lua_setglobal(L, "dofile");
    } else {
        lua_pop(L, 1);
    }

    // Disable LuaJIT FFI and debug library completely inside the in-process &lua tool.
    lua_pushnil(L);
    lua_setglobal(L, "ffi");
    lua_pushnil(L);
    lua_setglobal(L, "debug");
    lua_getglobal(L, "package");
    if (lua_istable(L, -1)) {
        lua_pushnil(L);
        lua_setfield(L, -2, "loadlib");
        lua_getfield(L, -1, "loaded");
        if (lua_istable(L, -1)) {
            lua_pushnil(L);
            lua_setfield(L, -2, "ffi");
            lua_pushnil(L);
            lua_setfield(L, -2, "debug");
        }
        lua_pop(L, 1);
        lua_getfield(L, -1, "preload");
        if (lua_istable(L, -1)) {
            lua_pushnil(L);
            lua_setfield(L, -2, "ffi");
        }
        lua_pop(L, 1);
        lua_getfield(L, -1, "loaders");
        if (lua_istable(L, -1)) {
            // Policy-wrap the Lua file loader (entry 2) and remove C library loaders (3 and 4).
            lua_pushcfunction(L, l_tool_policy_lua_loader);
            lua_rawseti(L, -2, 2);
            lua_pushnil(L);
            lua_rawseti(L, -2, 3);
            lua_pushnil(L);
            lua_rawseti(L, -2, 4);
        }
        lua_pop(L, 1);
        if (ctx && ctx->confined && ctx->root_path && *ctx->root_path) {
            g_autofree char *norm_r = lua_norm_slashes(ctx->root_path);
            g_autofree char *ppath = g_strdup_printf("%s/?.lua;%s/?/init.lua", norm_r, norm_r);
            lua_pushstring(L, ppath);
            lua_setfield(L, -2, "path");
            lua_pushstring(L, "");
            lua_setfield(L, -2, "cpath");
        }
    }
    lua_pop(L, 1);

    // Override require() to reject ffi and debug.
    const char *req_guard =
        "local _req = require\n"
        "function require(name)\n"
        "  if type(name) == 'string' and (name == 'ffi' or name:match('^ffi%.') or "
        "name == 'debug' or name:match('^debug%.')) then\n"
        "    error('ffi is disabled in &lua for host safety')\n"
        "  end\n"
        "  return _req(name)\n"
        "end\n";
    if (luaL_dostring(L, req_guard) != 0) {
        lua_pop(L, 1);
    }

    // Intercept os.exit and disable raw os.execute/remove/rename/tmpname; route os.getenv through
    // l_colo_env so scrubbed API keys cannot leak.
    lua_getglobal(L, "os");
    if (lua_istable(L, -1)) {
        lua_pushcfunction(L, l_tool_os_exit);
        lua_setfield(L, -2, "exit");
        lua_pushcfunction(L, l_colo_env);
        lua_setfield(L, -2, "getenv");
        lua_pushcfunction(L, l_tool_sandbox_deny);
        lua_setfield(L, -2, "execute");
        lua_pushcfunction(L, l_tool_sandbox_deny);
        lua_setfield(L, -2, "remove");
        lua_pushcfunction(L, l_tool_sandbox_deny);
        lua_setfield(L, -2, "rename");
        lua_pushcfunction(L, l_tool_sandbox_deny);
        lua_setfield(L, -2, "tmpname");
    }
    lua_pop(L, 1);

    // Disable io.output/popen/tmpfile/read/stdhandles, capture io.write/flush, and policy-wrap
    // io.open/input/lines via C upvalues.
    lua_getglobal(L, "io");
    if (lua_istable(L, -1)) {
        lua_pushcfunction(L, l_tool_sandbox_deny);
        lua_setfield(L, -2, "output");
        lua_pushcfunction(L, l_tool_sandbox_deny);
        lua_setfield(L, -2, "popen");
        lua_pushcfunction(L, l_tool_sandbox_deny);
        lua_setfield(L, -2, "tmpfile");
        lua_pushcfunction(L, l_tool_sandbox_deny);
        lua_setfield(L, -2, "read");
        lua_pushcfunction(L, l_tool_io_write);
        lua_setfield(L, -2, "write");
        lua_pushcfunction(L, l_tool_io_flush);
        lua_setfield(L, -2, "flush");
        lua_pushnil(L);
        lua_setfield(L, -2, "stdin");
        lua_pushnil(L);
        lua_setfield(L, -2, "stdout");
        lua_pushnil(L);
        lua_setfield(L, -2, "stderr");

        lua_getfield(L, -1, "open");
        if (lua_isfunction(L, -1)) {
            lua_pushcclosure(L, l_tool_policy_io_open, 1);
            lua_setfield(L, -2, "open");
        } else {
            lua_pop(L, 1);
        }
        lua_getfield(L, -1, "input");
        if (lua_isfunction(L, -1)) {
            lua_pushcclosure(L, l_tool_policy_io_input_or_lines, 1);
            lua_setfield(L, -2, "input");
        } else {
            lua_pop(L, 1);
        }
        lua_getfield(L, -1, "lines");
        if (lua_isfunction(L, -1)) {
            lua_pushcclosure(L, l_tool_policy_io_input_or_lines, 1);
            lua_setfield(L, -2, "lines");
        } else {
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
}

static char *cap_lua_output(const char *raw, int max_lines) {
    if (!raw || !*raw) {
        return g_strdup("");
    }
    g_autofree char *valid = g_utf8_make_valid(raw, -1);
    g_auto(GStrv) lines = g_strsplit(valid, "\n", -1);
    int total = (int)g_strv_length(lines);
    size_t rlen = strlen(valid);
    if (total <= max_lines && rlen <= 12000) {
        return g_strchomp(g_steal_pointer(&valid));
    }
    g_autofree char *out_dir = g_build_filename(g_get_tmp_dir(), "colosseum-out", NULL);
    g_mkdir_with_parents(out_dir, 0700);
    static volatile gint spill_seq = 0;
    gint sid = g_atomic_int_add(&spill_seq, 1) + 1;
    g_autofree char *spill =
        g_strdup_printf("%s%clua-%d-%d.log", out_dir, G_DIR_SEPARATOR, lua_host_pid(), sid);
    g_file_set_contents(spill, valid, (gssize)rlen, NULL);

    GString *g = g_string_new(NULL);
    int kept = 0;
    for (int i = 0; i < total && kept < max_lines && g->len < 11500; i++) {
        if (i == total - 1 && !*lines[i]) {
            continue;
        }
        if (g->len > 0) {
            g_string_append_c(g, '\n');
        }
        g_string_append(g, lines[i]);
        kept++;
    }
    g_string_append_printf(g, "\n... [truncated: %d/%d lines, %zu bytes; full output: %s]", kept,
                           total, rlen, spill);
    return g_string_free(g, false);
}

char *lua_run_tool(ToolContext *tc, const char *argument, const char *body, const char **kind) {
    *kind = "err";
    g_autoptr(GPtrArray) toks = tools_tokenize(argument ? argument : "");
    const char *file_arg = NULL;
    const char *cwd_arg = NULL;
    int timeout_sec = 30;
    int max_lines = 200;
    g_autoptr(GPtrArray) extra_args = g_ptr_array_new();

    for (guint i = 0; i < toks->len; i++) {
        const char *t = toks->pdata[i];
        if (g_str_has_prefix(t, "file=")) {
            file_arg = t + 5;
        } else if (g_str_has_prefix(t, "cwd=")) {
            cwd_arg = t + 4;
        } else if (g_str_has_prefix(t, "timeout=")) {
            timeout_sec = CLAMP(atoi(t + 8), 1, 300);
        } else if (g_str_has_prefix(t, "n=")) {
            max_lines = CLAMP(atoi(t + 2), 10, 500);
        } else if (i == 0 && !strchr(t, '=') && g_str_has_suffix(t, ".lua")) {
            file_arg = t;
        } else if (i == 0 && g_ascii_isdigit(*t)) {
            timeout_sec = CLAMP(atoi(t), 1, 300);
        } else {
            g_ptr_array_add(extra_args, (gpointer)t);
        }
    }

    bool has_body = false;
    for (const char *p = body ? body : ""; *p; p++) {
        if (!g_ascii_isspace((guchar)*p)) {
            has_body = true;
            break;
        }
    }
    if ((!file_arg || !*file_arg) && !has_body) {
        return g_strdup("lua parse: provide inline LuaJIT code in body or pass file=<path.lua>");
    }

    const char *base_root = (tc && tc->root_path && *tc->root_path) ? tc->root_path : ".";
    bool confined = tc ? tc->lua_sandbox_confined : false;
    LuaExecCtx tmp_root_ctx = {.root_path = base_root, .confined = confined, .sandbox_tool = true};
    g_autofree char *eff_root =
        (cwd_arg && *cwd_arg) ? resolve_lua_path(&tmp_root_ctx, cwd_arg) : g_strdup(base_root);
    const char *deny_reason = NULL;
    if (lua_is_blocked_read_path(&tmp_root_ctx, eff_root, &deny_reason)) {
        return g_strdup_printf("lua policy: %s", deny_reason ? deny_reason : "cwd denied");
    }
    if (!g_file_test(eff_root, G_FILE_TEST_IS_DIR)) {
        return g_strdup_printf("lua io: invalid cwd '%s'", cwd_arg ? cwd_arg : eff_root);
    }

    g_autofree char *resolved_file = NULL;
    if (file_arg && *file_arg) {
        LuaExecCtx fctx = {.root_path = eff_root, .confined = confined, .sandbox_tool = true};
        resolved_file = resolve_lua_path(&fctx, file_arg);
        const char *fdeny = NULL;
        if (confined && !lua_path_within_root(&tmp_root_ctx, resolved_file)) {
            return g_strdup("lua policy: file escapes builder sandbox");
        }
        if (lua_is_blocked_read_path(&tmp_root_ctx, resolved_file, &fdeny)) {
            return g_strdup_printf("lua policy: %s", fdeny ? fdeny : "file denied");
        }
        if (!g_file_test(resolved_file, G_FILE_TEST_IS_REGULAR)) {
            return g_strdup_printf("lua io: script not found: %s", file_arg);
        }
    }

    g_autoptr(GString) joined_args = g_string_new(NULL);
    for (guint i = 0; i < extra_args->len; i++) {
        if (i) {
            g_string_append_c(joined_args, ' ');
        }
        g_string_append(joined_args, (const char *)extra_args->pdata[i]);
    }

    lua_State *L = luaL_newstate();
    if (!L) {
        return g_strdup("lua: failed to allocate LuaJIT state");
    }
    luaL_openlibs(L);

    g_autofree char *pack_dir =
        resolved_file ? g_path_get_dirname(resolved_file) : g_strdup(eff_root);
    g_autoptr(GString) stdout_buf = g_string_new(NULL);
    gint64 t0 = g_get_monotonic_time();
    LuaExecCtx ctx = {
        .tc = tc,
        .root_path = eff_root,
        .pack_dir = pack_dir,
        .pack_name = "lua",
        .deadline_us = t0 + (gint64)timeout_sec * G_USEC_PER_SEC,
        .cancel_flag = tc ? tc->cancel_flag : NULL,
        .sandbox_tool = true,
        .read_only = tc ? tc->read_only : false,
        .review_mode = tc ? tc->review_mode : false,
        .confined = confined,
        .stdout_buf = stdout_buf,
    };
    register_colo_lib(L, &ctx);
    sandbox_lua_tool_state(L, ctx.read_only, &ctx);
    lua_sethook(L, lua_watchdog_hook, LUA_MASKCOUNT, 10000);

    CommandSpec dummy_spec = {.name = "lua", .pack_name = "exec"};
    push_ctx_table(L, &dummy_spec, eff_root, joined_args->str, body ? body : "");
    lua_setglobal(L, "ctx");

    lua_createtable(L, (int)extra_args->len, 1);
    lua_pushstring(L, resolved_file ? resolved_file : "lua");
    lua_rawseti(L, -2, 0);
    for (guint i = 0; i < extra_args->len; i++) {
        lua_pushstring(L, (const char *)extra_args->pdata[i]);
        lua_rawseti(L, -2, (int)(i + 1));
    }
    lua_setglobal(L, "arg");

    int base_top = lua_gettop(L);
    int load_rc = resolved_file ? luaL_loadfile(L, resolved_file)
                                : luaL_loadbuffer(L, body, strlen(body), "lua");
    g_autofree char *ret_out = NULL;
    g_autofree char *err_msg = NULL;
    const char *ret_kind = "out";
    bool ok = true;

    if (load_rc != 0) {
        ok = false;
        err_msg = g_strdup(lua_tostring(L, -1));
    } else if (lua_pcall(L, 0, LUA_MULTRET, 0) != 0) {
        const char *lerr = lua_tostring(L, -1);
        if (ctx.exited) {
            ok = (ctx.exit_code == 0);
            if (!ok) {
                err_msg = g_strdup_printf("exit %d", ctx.exit_code);
            }
        } else if (ctx.yielded || (lerr && strstr(lerr, LUA_YIELD_SENTINEL))) {
            ctx.yielded = true;
        } else if (ctx.cancelled || (lerr && strstr(lerr, LUA_CANCEL_SENTINEL))) {
            ctx.cancelled = true;
            ok = false;
        } else if (ctx.timed_out || (lerr && strstr(lerr, LUA_TIMEOUT_SENTINEL))) {
            ctx.timed_out = true;
            ok = false;
        } else {
            ok = false;
            err_msg = g_strdup(lerr ? lerr : "lua error");
        }
    } else {
        if (lua_gettop(L) > base_top) {
            ret_out = extract_lua_return(L, base_top, &ret_kind);
            if (g_strcmp0(ret_kind, "err") == 0) {
                ok = false;
                err_msg = g_steal_pointer(&ret_out);
            }
        }
    }
    lua_close(L);
    lua_exec_ctx_cleanup(&ctx);

    double dt = (g_get_monotonic_time() - t0) / 1000000.0;
    g_autoptr(GString) combined = g_string_new(NULL);
    if (stdout_buf->len > 0) {
        g_string_append(combined, stdout_buf->str);
    }
    if (ret_out && *ret_out) {
        if (combined->len > 0 && combined->str[combined->len - 1] != '\n') {
            g_string_append_c(combined, '\n');
        }
        g_string_append(combined, ret_out);
    }
    g_autofree char *capped = cap_lua_output(combined->str, max_lines);
    g_autofree char *esc = tools_escape_sigils(capped ? capped : "");

    if (ctx.cancelled) {
        *kind = "err";
        return g_strdup_printf("lua cancelled after %.1fs", dt);
    }
    if (ctx.yielded) {
        *kind = "out";
        return *esc ? g_strdup_printf("lua: interrupted by incoming message after %.1fs\n%s", dt,
                                      esc)
                    : g_strdup_printf("lua: interrupted by incoming message after %.1fs", dt);
    }
    if (ctx.timed_out) {
        *kind = "err";
        return *esc ? g_strdup_printf("lua timeout after %ds\n%s", timeout_sec, esc)
                    : g_strdup_printf("lua timeout after %ds", timeout_sec);
    }
    if (!ok) {
        *kind = "err";
        g_autofree char *esc_err = tools_escape_sigils(err_msg ? err_msg : "error");
        if (*esc) {
            return g_strdup_printf("lua error (%.2fs): %s\n%s", dt, esc_err, esc);
        }
        return g_strdup_printf("lua error (%.2fs): %s", dt, esc_err);
    }
    *kind = "out";
    return *esc ? g_strdup_printf("lua (ok, %.2fs)\n%s", dt, esc)
                : g_strdup_printf("lua (ok, %.2fs)", dt);
}

static const char *memo_mode_name(MemoMode m) {
    switch (m) {
    case MEMO_OFF:
        return "off";
    case MEMO_OPTIONAL:
        return "optional";
    case MEMO_REQUIRED:
    default:
        return "required";
    }
}

static void push_profile_sets(lua_State *L, const ProtocolProfile *p, int tbl_idx) {
    lua_newtable(L);
    int packs_set = lua_gettop(L);
    lua_newtable(L);
    int packs_arr = lua_gettop(L);
    int pi = 1;
    for (guint i = 0; p && p->packs && i < p->packs->len; i++) {
        const PackInfo *pk = p->packs->pdata[i];
        if (!pk || !pk->enabled || !pk->name) {
            continue;
        }
        lua_pushboolean(L, 1);
        lua_setfield(L, packs_set, pk->name);
        lua_pushstring(L, pk->name);
        lua_rawseti(L, packs_arr, pi++);
    }
    lua_setfield(L, tbl_idx, "enabled_packs");
    lua_setfield(L, tbl_idx, "packs");

    lua_newtable(L);
    int cmds_set = lua_gettop(L);
    lua_newtable(L);
    int cmds_arr = lua_gettop(L);
    int ci = 1;
    for (guint i = 0; p && p->commands && i < p->commands->len; i++) {
        const CommandSpec *c = p->commands->pdata[i];
        if (!c || !c->enabled || !c->name) {
            continue;
        }
        lua_pushboolean(L, 1);
        lua_setfield(L, cmds_set, c->name);
        lua_pushstring(L, c->name);
        lua_rawseti(L, cmds_arr, ci++);
    }
    lua_setfield(L, tbl_idx, "enabled_commands");
    lua_setfield(L, tbl_idx, "commands");
}

static lua_State *open_prompt_lua_state(const PackInfo *pk, LuaExecCtx *ctx, GString *stdout_buf,
                                        char **pack_dir_out) {
    if (!pk || !pk->source_path || !g_str_has_suffix(pk->source_path, ".lua")) {
        return NULL;
    }
    lua_State *L = luaL_newstate();
    if (!L) {
        return NULL;
    }
    luaL_openlibs(L);
    char *pack_dir = g_path_get_dirname(pk->source_path);
    *pack_dir_out = pack_dir;
    *ctx = (LuaExecCtx){
        .root_path = pack_dir,
        .pack_dir = pack_dir,
        .pack_name = pk->name,
        .deadline_us = g_get_monotonic_time() + 2 * G_USEC_PER_SEC,
        .read_only = true,
        .sandbox_tool = true,
        .stdout_buf = stdout_buf,
    };
    register_colo_lib(L, ctx);
    sandbox_lua_tool_state(L, true, ctx);
    lua_sethook(L, lua_watchdog_hook, LUA_MASKCOUNT, 10000);

    if (luaL_loadfile(L, pk->source_path) != 0 || lua_pcall(L, 0, 1, 0) != 0 || !lua_istable(L, -1)) {
        lua_close(L);
        lua_exec_ctx_cleanup(ctx);
        g_clear_pointer(pack_dir_out, g_free);
        return NULL;
    }
    return L;
}

static char *lua_pack_eval_prompt(const ProtocolProfile *p, const PackInfo *pk,
                                  LuaPackPromptField field) {
    g_autoptr(GString) stdout_buf = g_string_new(NULL);
    g_autofree char *pack_dir = NULL;
    LuaExecCtx ctx = {0};
    lua_State *L = open_prompt_lua_state(pk, &ctx, stdout_buf, &pack_dir);
    if (!L) {
        return NULL;
    }
    int root_idx = lua_gettop(L);
    bool found_fn = false;
    if (field == LUA_PROMPT_INSTRUCTIONS) {
        lua_getfield(L, root_idx, "instructions");
        found_fn = lua_isfunction(L, -1);
    } else if (field == LUA_PROMPT_STYLE || field == LUA_PROMPT_SECTION) {
        lua_getfield(L, root_idx, "prompt");
        if (lua_istable(L, -1)) {
            int pt = lua_gettop(L);
            lua_getfield(L, pt, field == LUA_PROMPT_STYLE ? "style" : "section");
            lua_remove(L, pt);
            found_fn = lua_isfunction(L, -1);
        }
    } else if (field == LUA_PROMPT_EXAMPLE) {
        lua_getfield(L, root_idx, "prompt");
        if (lua_istable(L, -1)) {
            int pt = lua_gettop(L);
            lua_getfield(L, pt, "examples");
            if (lua_isnil(L, -1)) {
                lua_pop(L, 1);
                lua_getfield(L, pt, "example");
            }
            if (lua_isfunction(L, -1)) {
                lua_remove(L, pt);
                found_fn = true;
            } else {
                lua_pop(L, 2);
            }
        } else {
            lua_pop(L, 1);
        }
        if (!found_fn) {
            lua_getfield(L, root_idx, "examples");
            if (lua_isnil(L, -1)) {
                lua_pop(L, 1);
                lua_getfield(L, root_idx, "example");
            }
            found_fn = lua_isfunction(L, -1);
        }
    }

    char *result = NULL;
    if (found_fn) {
        lua_createtable(L, 0, 8);
        int cidx = lua_gettop(L);
        lua_pushstring(L, pk->name ? pk->name : "");
        lua_setfield(L, cidx, "pack");
        lua_pushstring(L, (p && p->active_agent) ? p->active_agent : "coding");
        lua_setfield(L, cidx, "agent");
        lua_pushboolean(L, p && p->no_workspace);
        lua_setfield(L, cidx, "no_workspace");
        lua_pushstring(L, memo_mode_name(p ? p->memo : MEMO_REQUIRED));
        lua_setfield(L, cidx, "memo");
        lua_pushboolean(L, p && p->is_subagent);
        lua_setfield(L, cidx, "is_subagent");
        push_profile_sets(L, p, cidx);
        if (lua_pcall(L, 1, 1, 0) == 0 && lua_type(L, -1) == LUA_TSTRING) {
            result = g_strdup(lua_tostring(L, -1));
        }
    }
    lua_close(L);
    lua_exec_ctx_cleanup(&ctx);
    return result;
}

static char *lua_agent_build_prompt(const ProtocolProfile *p, const PackInfo *agent_pk,
                                    const PromptParts *parts) {
    g_autoptr(GString) stdout_buf = g_string_new(NULL);
    g_autofree char *pack_dir = NULL;
    LuaExecCtx ctx = {0};
    lua_State *L = open_prompt_lua_state(agent_pk, &ctx, stdout_buf, &pack_dir);
    if (!L) {
        return NULL;
    }
    int root_idx = lua_gettop(L);
    lua_getfield(L, root_idx, "build_prompt");
    char *result = NULL;
    if (lua_isfunction(L, -1)) {
        lua_createtable(L, 0, 12);
        int cidx = lua_gettop(L);
        lua_pushstring(L, parts->opening ? parts->opening : "");
        lua_setfield(L, cidx, "opening");
        lua_pushstring(L, parts->identity ? parts->identity : "");
        lua_setfield(L, cidx, "identity");
        lua_pushstring(L, parts->format_rules ? parts->format_rules : "");
        lua_setfield(L, cidx, "format_rules");
        lua_pushstring(L, parts->protocol_rules ? parts->protocol_rules : "");
        lua_setfield(L, cidx, "protocol_rules");
        lua_pushstring(L, parts->protocol ? parts->protocol : "");
        lua_setfield(L, cidx, "protocol");
        lua_pushstring(L, parts->commands ? parts->commands : "");
        lua_setfield(L, cidx, "commands");
        lua_pushstring(L, parts->sections ? parts->sections : "");
        lua_setfield(L, cidx, "sections");
        lua_pushstring(L, parts->examples ? parts->examples : "");
        lua_setfield(L, cidx, "examples");
        lua_pushstring(L, parts->end_of_message ? parts->end_of_message : "");
        lua_setfield(L, cidx, "end_of_message");
        lua_pushstring(L, parts->default_prompt ? parts->default_prompt : "");
        lua_setfield(L, cidx, "default_prompt");

        lua_newtable(L);
        int ps_idx = lua_gettop(L);
        if (parts->pack_sections) {
            GHashTableIter it;
            gpointer k = NULL, v = NULL;
            g_hash_table_iter_init(&it, parts->pack_sections);
            while (g_hash_table_iter_next(&it, &k, &v)) {
                lua_pushstring(L, (const char *)v);
                lua_setfield(L, ps_idx, (const char *)k);
            }
        }
        lua_setfield(L, cidx, "pack_sections");

        lua_createtable(L, 0, 11);
        int midx = lua_gettop(L);
        lua_pushstring(L, (p && p->active_agent) ? p->active_agent : "coding");
        lua_setfield(L, midx, "agent");
        lua_pushstring(L, (p && p->agent_name) ? p->agent_name : "");
        lua_setfield(L, midx, "agent_name");
        lua_pushstring(L, (p && p->role_description) ? p->role_description : "");
        lua_setfield(L, midx, "role");
        lua_pushstring(L, (p && p->custom_system_prompt) ? p->custom_system_prompt : "");
        lua_setfield(L, midx, "system_prompt");
        lua_pushboolean(L, p && p->replace_system_prompt);
        lua_setfield(L, midx, "replace_prompt");
        lua_pushboolean(L, p && p->no_workspace);
        lua_setfield(L, midx, "no_workspace");
        lua_pushstring(L, memo_mode_name(p ? p->memo : MEMO_REQUIRED));
        lua_setfield(L, midx, "memo");
        push_profile_sets(L, p, midx);
        lua_setfield(L, cidx, "meta");

        if (lua_pcall(L, 1, 1, 0) == 0 && lua_type(L, -1) == LUA_TSTRING) {
            result = g_strdup(lua_tostring(L, -1));
        }
    }
    lua_close(L);
    lua_exec_ctx_cleanup(&ctx);
    return result;
}

void lua_pack_register_loader(void) {
    profile_register_lua_loader(lua_pack_load_file, lua_pack_set_file_enabled);
    profile_register_lua_prompt_hooks(lua_pack_eval_prompt, lua_agent_build_prompt);
}
