#include "arena.h"
#include <string.h>

static const char *const finishes[] = {"complete", "length", "error", "filter", "unknown"};
const char *finish_name(Finish f) {
    return finishes[f];
}
bool finish_parse(const char *s, Finish *f) {
    for (size_t i = 0; i < G_N_ELEMENTS(finishes); i++) {
        if (g_str_equal(s, finishes[i])) {
            *f = (Finish)i;
            return true;
        }
    }
    return false;
}
static void block_free(gpointer data) {
    Block *b = data;
    g_free(b->argument);
    g_string_free(b->body, true);
    g_free(b);
}
void batch_free(Batch *b) {
    g_ptr_array_unref(b->blocks);
    g_free(b->issue);
    g_free(b->detail);
    g_free(b->partial);
    g_free(b->trailing_preview);
    g_free(b);
}
static size_t word_length(const char *p) {
    return strcspn(p, " \t");
}
static const CommandSpec *keyword(const ProtocolProfile *profile, const char *p) {
    if (*p != '&') {
        return NULL;
    }
    p++;
    size_t n = word_length(p);
    return profile_find_command(profile, p, n);
}
static bool line_starts_with_leaked_tool_markup(const char *line) {
    if (!line) {
        return false;
    }
    const char *p = line;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p != '<') {
        return false;
    }
    static const char *const prefixes[] = {
        "<\xef\xbd\x9c" "DSML",       // <｜DSML...
        "<\xef\xbd\x9c\xef\xbd\x9c" "DSML", // <｜｜DSML...
        "</\xef\xbd\x9c" "DSML",      // </｜DSML...
        "</\xef\xbd\x9c\xef\xbd\x9c" "DSML", // </｜｜DSML...
        "<|DSML",
        "<||DSML",
        "</|DSML",
        "</||DSML",
        "<\xef\xbd\x9c" "tool\xe2\x96\x81" "call", // <｜tool▁call...
        "<tool_call>",
        "</tool_call>",
        "<|tool_call",
        "<|tool_calls_section_begin|>",
        "<function_calls>",
        "</function_calls>",
        "<invoke name=",
        "</invoke>",
        "<parameter name=",
        "</parameter>",
        "<minimax:tool_call>",
        "<|call:",
        "<tool_use>",
    };
    for (size_t i = 0; i < G_N_ELEMENTS(prefixes); i++) {
        if (g_str_has_prefix(p, prefixes[i])) {
            return true;
        }
    }
    return false;
}

bool protocol_has_leaked_tool_markup(const char *raw) {
    if (!raw || !*raw) {
        return false;
    }
    static const char *const markers[] = {
        "\xef\xbd\x9c" "DSML" "\xef\xbd\x9c",       // matches <｜DSML｜, <｜｜DSML｜｜, </｜DSML｜, </｜｜DSML｜｜
        "|DSML|",                                    // matches <|DSML|, <||DSML||, </|DSML|
        "\xef\xbd\x9c" "tool\xe2\x96\x81" "call",       // DeepSeek V3/R1 <｜tool▁calls▁begin｜> / <｜tool▁call▁begin｜>
        "<tool_call>",
        "</tool_call>",
        "<|tool_call",
        "<|tool_calls_section_begin|>",
        "<function_calls>",
        "</function_calls>",
        "<invoke name=",
        "</invoke>",
        "<minimax:tool_call>",
        "<|call:",
        "<tool_use>",
        "</parameter>",
    };
    for (size_t i = 0; i < G_N_ELEMENTS(markers); i++) {
        if (strstr(raw, markers[i]) != NULL) {
            return true;
        }
    }
    return false;
}

static bool close_spelling(const ProtocolProfile *profile, const char *p) {
    if (*p++ != '&') {
        return false;
    }
    size_t n = word_length(p);
    if (!n || n > 12) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (!g_ascii_isalpha(p[i])) {
            return false;
        }
    }
    for (guint k = 0; k < profile->commands->len; k++) {
        const CommandSpec *spec = profile->commands->pdata[k];
        const char *s = spec->name;
        size_t m = strlen(s);
        if (m > 12) {
            continue;
        }
        int row[14];
        for (size_t j = 0; j <= m; j++) {
            row[j] = (int)j;
        }
        for (size_t i = 1; i <= n; i++) {
            int prev = row[0];
            row[0] = (int)i;
            for (size_t j = 1; j <= m; j++) {
                int old = row[j];
                row[j] = MIN(MIN(old, row[j - 1]) + 1, prev + (s[j - 1] != p[i - 1]));
                prev = old;
            }
        }
        if (row[m] <= 2) {
            return true;
        }
    }
    return false;
}
static void diagnostic(Batch *b, const char *kind, int line, const char *message) {
    g_free(b->issue);
    g_free(b->detail);
    b->issue = g_strdup(kind);
    b->detail = g_strdup_printf("line %d: %s", line, message);
    if (g_str_equal(kind, "parse")) {
        g_ptr_array_set_size(b->blocks, 0);
    }
}
static bool valid_todo(GString *body, bool lenient) {
    g_auto(GStrv) lines = g_strsplit(body->str, "\n", -1);
    GString *cleaned = lenient ? g_string_new(NULL) : NULL;
    int active = 0;
    for (char **p = lines; *p; p++) {
        char *line = *p;
        if (!*line) {
            if (cleaned) {
                g_string_append_c(cleaned, '\n');
            }
            continue;
        }
        if (lenient && (g_str_has_prefix(line, "- [") || g_str_has_prefix(line, "* ["))) {
            line += 2;
        }
        if (g_str_has_prefix(line, "[~] ")) {
            active++;
        } else if (!g_str_has_prefix(line, "[x] ") && !g_str_has_prefix(line, "[ ] ")) {
            if (cleaned) {
                g_string_free(cleaned, true);
            }
            return false;
        }
        if (!line[4]) {
            if (cleaned) {
                g_string_free(cleaned, true);
            }
            return false;
        }
        if (cleaned) {
            if (cleaned->len) {
                g_string_append_c(cleaned, '\n');
            }
            g_string_append(cleaned, line);
        }
    }
    if (cleaned) {
        g_string_assign(body, cleaned->str);
        g_string_free(cleaned, true);
    }
    return active <= 1;
}
static const char *unquote_single_path(char **arg_ptr, bool allow_unquoted_spaces) {
    char *arg = *arg_ptr;
    if (*arg == '"') {
        GString *path = g_string_new(NULL);
        for (arg++; *arg && *arg != '"'; arg++) {
            if (*arg == '\\' && (arg[1] == '\\' || arg[1] == '"')) {
                arg++;
            }
            g_string_append_c(path, *arg);
        }
        bool valid = *arg && !arg[1] && path->len;
        g_free(*arg_ptr);
        *arg_ptr = g_string_free(path, false);
        if (!valid) {
            return "invalid quoted path";
        }
    } else if (allow_unquoted_spaces) {
        if (strchr(arg, '"') || strchr(arg, '\t')) {
            return "enclose paths containing quotes or tabs in double quotes";
        }
    } else if (strpbrk(arg, " \t\"")) {
        return "enclose paths containing spaces in double quotes";
    }
    return NULL;
}
static const char *validate(const ProtocolProfile *profile, Block *b, int *order) {
    const CommandSpec *spec = profile_find_command(profile, b->name, strlen(b->name));
    if (!spec || !spec->enabled) {
        return "command unavailable in the active profile";
    }
    int grp = (int)spec->group;
    bool lenient = profile->parse_mode == PARSE_LENIENT;
    // Multiple action commands (and multiple statuses/asks) may repeat within their group.
    // In lenient mode, &status and &todo may appear flexibly before &end.
    if (grp < *order && !(lenient && (g_str_equal(spec->name, "status") ||
                                      g_str_equal(spec->name, "todo")))) {
        return "blocks out of order";
    }
    if (grp > *order) {
        *order = grp;
    }
    while (b->body->len && b->body->str[b->body->len - 1] == '\n') {
        g_string_truncate(b->body, b->body->len - 1);
    }
    if (g_str_equal(spec->name, "status") && (!*b->argument || b->body->len)) {
        return "&status takes one line of text";
    }
    if (g_str_equal(spec->name, "todo") && !valid_todo(b->body, lenient)) {
        return "expected [ ], [~], or [x]; only one item may be active";
    }
    if (g_str_equal(spec->name, "read")) {
        if (b->body->len || !*b->argument) {
            return "&read takes one path";
        }
        const char *qerr = unquote_single_path(&b->argument, false);
        if (qerr) {
            return qerr;
        }
    }
    if (g_str_equal(spec->name, "write")) {
        if (!*b->argument) {
            return "&write takes one path";
        }
        const char *qerr = unquote_single_path(&b->argument, lenient);
        if (qerr) {
            return qerr;
        }
    }
    if (g_str_equal(spec->name, "look")) {
        if (!*b->argument) {
            return "&look requires 1 to 4 image paths or URLs";
        }
        // In native vision mode, body is optional (one-line command).
    }
    if (g_str_equal(spec->name, "ask")) {
        g_auto(GStrv) options = g_strsplit(b->body->str, "\n", -1);
        guint count = g_strv_length(options);
        if (!*b->argument || count < 2 || count > 5) {
            return "&ask needs a question and 2–5 options";
        }
        for (guint i = 0; i < count; i++) {
            options[i][strcspn(options[i], "|")] = 0;
            if (!*g_strstrip(options[i])) {
                return "empty &ask option";
            }
        }
    }
    return NULL;
}

Batch *protocol_parse_with_profile(const char *raw, size_t size, Finish finish,
                                   const ProtocolProfile *profile) {
    Batch *b = g_new0(Batch, 1);
    b->blocks = g_ptr_array_new_with_free_func(block_free);
    b->kept_bytes = size;
    if (size > MESSAGE_LIMIT) {
        diagnostic(b, "parse", 1, "message exceeds 256 KiB");
        return b;
    }
    bool lenient = profile->parse_mode == PARSE_LENIENT;
    size_t pos = size >= 3 && !memcmp(raw, "\xef\xbb\xbf", 3) ? 3 : 0;
    // Establish the transcript boundary even if syntax validation fails before the cut.
    for (size_t at = pos; at < size;) {
        if (size - at >= 2 && !memcmp(raw + at, "§", 2)) {
            b->kept_bytes = at;
            break;
        }
        const char *newline = memchr(raw + at, '\n', size - at);
        if (!newline) {
            break;
        }
        at = (size_t)(newline - raw) + 1;
    }
    bool cut = b->kept_bytes < size;
    size = b->kept_bytes;
    bool ended = false;
    bool post_end_active = false;
    guint post_end_start = 0;
    size_t saved_kept_before_post_end = b->kept_bytes;
    g_autofree char *post_end_preview = NULL;
    Block *current = NULL;
    int line = 0;
    while (pos < size) {
        line++;
        const char *start = raw + pos, *nl = memchr(start, '\n', size - pos);
        size_t len = nl ? (size_t)(nl - start) : size - pos;
        bool partial_line = !nl && finish != COMPLETE;
        pos += len + !!nl;
        if (nl && len && start[len - 1] == '\r') {
            len--;
        }
        // A byte-limited source may stop inside a scalar in the last block.
        const char *invalid;
        if (!g_utf8_validate(start, len, &invalid)) {
            if (!partial_line || memchr(start, 0, len) ||
                g_utf8_get_char_validated(invalid, len - (invalid - start)) != (gunichar)-2) {
                if (post_end_active) {
                    while (b->blocks->len > post_end_start) {
                        g_ptr_array_remove_index(b->blocks, b->blocks->len - 1);
                    }
                    b->kept_bytes = saved_kept_before_post_end;
                    ended = true;
                    b->trailing_after_end = true;
                    if (!b->trailing_preview && post_end_preview) {
                        b->trailing_preview = g_steal_pointer(&post_end_preview);
                    }
                    cut = false;
                    post_end_active = false;
                    break;
                }
                diagnostic(b, "parse", line, "expected UTF-8 text");
                return b;
            }
            len = (size_t)(invalid - start);
        }
        g_autofree char *text = g_strndup(start, len);
        const CommandSpec *spec = keyword(profile, text);
        bool in_code_body =
            lenient && current &&
            (g_str_equal(current->name, "write") || g_str_equal(current->name, "edit") ||
             g_str_equal(current->name, "patch") || g_str_equal(current->name, "bash") ||
             g_str_equal(current->name, "bg") || g_str_equal(current->name, "lua") ||
             g_str_equal(current->name, "sub") || g_str_equal(current->name, "submsg"));
        if (in_code_body && spec && !spec->enabled) {
            spec = NULL;
        }
        if (ended && !*text) {
            continue;
        }
        if (ended) {
            if (lenient) {
                if (spec && spec->group == CMD_GROUP_END) {
                    char *end_tail = text + 1 + strlen(spec->name);
                    while (*end_tail == ' ' || *end_tail == '\t') {
                        end_tail++;
                    }
                    if (!*end_tail) {
                        continue;
                    }
                }
                // If another valid enabled command starts after &end in lenient mode, tentatively
                // continue parsing it; if the continuation fails validation/cut/truncation, we roll
                // back to the pre-&end batch cleanly.
                if (spec && spec->enabled && spec->group != CMD_GROUP_END && !post_end_active &&
                    current != NULL) {
                    post_end_active = true;
                    post_end_start = b->blocks->len;
                    saved_kept_before_post_end = b->kept_bytes;
                    g_free(post_end_preview);
                    post_end_preview = g_strndup(text, 80);
                    ended = false;
                } else if (post_end_active && spec && spec->enabled &&
                           spec->group != CMD_GROUP_END) {
                    ended = false;
                } else {
                    // Ignore trailing text after &end in lenient mode (commands before &end execute).
                    b->trailing_after_end = true;
                    if (!b->trailing_preview) {
                        b->trailing_preview = g_strndup(text, 80);
                    }
                    break;
                }
            } else {
                diagnostic(b, "parse", line, "unexpected content after &end");
                return b;
            }
        }
        if (spec) {
            char *tail = text + 1 + strlen(spec->name);
            while (*tail == ' ' || *tail == '\t') {
                tail++;
            }
            if (spec->group == CMD_GROUP_END) {
                if (*tail) {
                    if (post_end_active) {
                        while (b->blocks->len > post_end_start) {
                            g_ptr_array_remove_index(b->blocks, b->blocks->len - 1);
                        }
                        b->kept_bytes = saved_kept_before_post_end;
                        ended = true;
                        b->trailing_after_end = true;
                        if (!b->trailing_preview && post_end_preview) {
                            b->trailing_preview = g_steal_pointer(&post_end_preview);
                        }
                        cut = false;
                        post_end_active = false;
                        break;
                    }
                    diagnostic(b, "parse", line, "&end takes no arguments");
                    return b;
                }
                ended = true;
                continue;
            }
            current = g_new0(Block, 1);
            current->name = g_intern_string(spec->name);
            current->line = line;
            current->body = g_string_new(NULL);
            current->argument = g_strdup(spec->takes_header ? g_strstrip(tail) : "");
            if (*tail && !spec->takes_header) {
                g_string_append_printf(current->body, "%s\n", tail);
            }
            g_ptr_array_add(b->blocks, current);
        } else {
            bool in_edit_marker =
                current && g_str_equal(current->name, "edit") &&
                (g_str_equal(text, "&search") || g_str_equal(text, "&replace"));
            if (!in_edit_marker && !in_code_body && close_spelling(profile, text) && !partial_line) {
                if (post_end_active) {
                    while (b->blocks->len > post_end_start) {
                        g_ptr_array_remove_index(b->blocks, b->blocks->len - 1);
                    }
                    b->kept_bytes = saved_kept_before_post_end;
                    ended = true;
                    b->trailing_after_end = true;
                    if (!b->trailing_preview && post_end_preview) {
                        b->trailing_preview = g_steal_pointer(&post_end_preview);
                    }
                    cut = false;
                    post_end_active = false;
                    break;
                }
                diagnostic(b, "parse", line, "possible misspelled command");
                return b;
            }
            if (!in_code_body && !partial_line && line_starts_with_leaked_tool_markup(text)) {
                if (post_end_active) {
                    while (b->blocks->len > post_end_start) {
                        g_ptr_array_remove_index(b->blocks, b->blocks->len - 1);
                    }
                    b->kept_bytes = saved_kept_before_post_end;
                    ended = true;
                    b->trailing_after_end = true;
                    if (!b->trailing_preview && post_end_preview) {
                        b->trailing_preview = g_steal_pointer(&post_end_preview);
                    }
                    cut = false;
                    post_end_active = false;
                    break;
                }
                diagnostic(b, "parse", line,
                           "native XML/DSML tool-call markup is not supported; use plain-text "
                           "&command blocks at column 0");
                return b;
            }
            if (!current) {
                if (*text && !partial_line && !lenient) {
                    diagnostic(b, "parse", line, "unexpected text before the first command");
                    return b;
                }
                continue;
            }
            char *content = text;
            const char *bare = text + strspn(text, "\\");
            if (bare != text && (keyword(profile, bare) != NULL || g_str_has_prefix(bare, "§"))) {
                content++;
            }
            g_string_append_printf(current->body, "%s\n", content);
        }
    }
    b->ended = ended;
    if (ended && !current) {
        b->only_end = true;
    }
    bool incomplete = cut || (finish != COMPLETE && !(finish == UNKNOWN && ended));
    if (post_end_active && incomplete) {
        // Continuation after early &end was cut/truncated — safely keep the complete pre-&end batch.
        while (b->blocks->len > post_end_start) {
            g_ptr_array_remove_index(b->blocks, b->blocks->len - 1);
        }
        b->kept_bytes = saved_kept_before_post_end;
        b->trailing_after_end = true;
        if (!b->trailing_preview && post_end_preview) {
            b->trailing_preview = g_steal_pointer(&post_end_preview);
        }
        b->ended = true;
        post_end_active = false;
        cut = false;
        incomplete = false;
    }
    if (cut) {
        diagnostic(b, "cut", line + 1, "only the harness may start a § section");
    }
    if (incomplete) {
        const char *last = current ? current->name : "—";
        if (!b->issue) {
            diagnostic(b, "truncated", line, "message did not finish");
        }
        if (current) {
            if (g_str_equal(last, "say") || g_str_equal(last, "final") ||
                g_str_equal(last, "status")) {
                const char *fragment = *current->argument ? current->argument : current->body->str;
                b->partial = g_strdup_printf("&%s %s", last, fragment);
                g_strchomp(b->partial);
            }
            g_autofree char *target =
                *current->argument ? g_strdup_printf("&%s %s", last, current->argument)
                                   : g_strdup_printf("&%s", last);
            char *detail = g_strdup_printf("%s; dropped %s", b->detail, target);
            g_free(b->detail);
            b->detail = detail;
            g_ptr_array_remove_index(b->blocks, b->blocks->len - 1);
        }
    } else if (!current) {
        bool has_nonws = false;
        for (size_t k = 0; k < size; k++) {
            if (!g_ascii_isspace((guchar)raw[k])) {
                has_nonws = true;
                break;
            }
        }
        diagnostic(b, "parse", 1,
                   has_nonws ? "no &command block found (start with &command at column 0, or "
                               "&final for a reply, ending with &end)"
                             : "empty message");
        return b;
    }
    // In lenient mode, hoist &say before first action if placed after actions.
    if (lenient && b->blocks->len > 1) {
        guint hoist_limit = post_end_active ? post_end_start : b->blocks->len;
        int first_action = -1;
        for (guint i = 0; i < hoist_limit; i++) {
            Block *blk = b->blocks->pdata[i];
            const CommandSpec *sp = profile_find_command(profile, blk->name, strlen(blk->name));
            if (sp && sp->group == CMD_GROUP_ACTION) {
                first_action = (int)i;
                break;
            }
        }
        if (first_action >= 0) {
            for (guint i = (guint)first_action + 1; i < hoist_limit; i++) {
                Block *blk = b->blocks->pdata[i];
                if (g_str_equal(blk->name, "say") || g_str_equal(blk->name, "final")) {
                    gpointer moved = g_ptr_array_steal_index(b->blocks, i);
                    g_ptr_array_insert(b->blocks, first_action, moved);
                    first_action++;
                }
            }
        }
    }
    // Singleton user-facing/meta blocks: emitting the same one twice in a single message is a
    // protocol violation (e.g. a model spamming &status repeatedly). Reject the whole batch and
    // let the agent loop report a parse error; repeated violations stop the turn.
    int order = 0;
    GHashTable *seen_singleton = g_hash_table_new(g_str_hash, g_str_equal);
    for (guint i = 0; i < b->blocks->len; i++) {
        Block *block = b->blocks->pdata[i];
        const char *err = validate(profile, block, &order);
        // &say and &ask are intentionally repeatable: &ask powers the multi-question dock
        // ("Question 1 of 2", max 4) and &say can interleave mid-batch notes.
        bool singleton = g_str_equal(block->name, "thoughts") ||
                         g_str_equal(block->name, "status") ||
                         g_str_equal(block->name, "plan") || g_str_equal(block->name, "todo") ||
                         g_str_equal(block->name, "final") || g_str_equal(block->name, "report");
        g_autofree char *dup = NULL;
        if (!err && singleton && g_hash_table_contains(seen_singleton, block->name)) {
            if (g_str_equal(block->name, "status")) {
                dup = g_strdup("duplicate &status: use at most one status block per message");
            } else {
                dup = g_strdup_printf("duplicate &%s: at most one per message", block->name);
            }
            err = dup;
        }
        if (singleton) {
            g_hash_table_add(seen_singleton, (gpointer)block->name);
        }
        if (err) {
            if (post_end_active && i >= post_end_start) {
                while (b->blocks->len > post_end_start) {
                    g_ptr_array_remove_index(b->blocks, b->blocks->len - 1);
                }
                b->trailing_after_end = true;
                if (!b->trailing_preview && post_end_preview) {
                    b->trailing_preview = g_steal_pointer(&post_end_preview);
                }
                b->ended = true;
                post_end_active = false;
                break;
            }
            diagnostic(b, "parse", block->line, err);
            g_clear_pointer(&b->partial, g_free);
            break;
        }
    }
    if (post_end_active && !b->issue && b->blocks->len > post_end_start) {
        b->trailing_after_end = true;
        b->mid_batch_end = true;
        if (!b->trailing_preview && post_end_preview) {
            b->trailing_preview = g_steal_pointer(&post_end_preview);
        }
    }
    g_hash_table_unref(seen_singleton);
    return b;
}

Batch *protocol_parse(const char *raw, size_t size, Finish finish) {
    ProtocolProfile *local = profile_new_local();
    Batch *b = protocol_parse_with_profile(raw, size, finish, local);
    profile_free(local);
    return b;
}
