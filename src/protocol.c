#include "protocol.h"
#include <string.h>

void tool_image_free(gpointer data) {
    ToolImage *img = data;
    if (!img) {
        return;
    }
    g_free(img->url);
    g_free(img->detail);
    g_free(img);
}

GPtrArray *tools_tokenize(const char *header) {
    GPtrArray *toks = g_ptr_array_new_with_free_func(g_free);
    if (!header) {
        return toks;
    }
    const char *p = header;
    while (*p) {
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (!*p) {
            break;
        }
        GString *tok = g_string_new(NULL);
        bool in_quote = false;
        while (*p && (in_quote || (*p != ' ' && *p != '\t'))) {
            if (*p == '"') {
                in_quote = !in_quote;
                p++;
            } else if (in_quote && *p == '\\' && (p[1] == '"' || p[1] == '\\')) {
                g_string_append_c(tok, p[1]);
                p += 2;
            } else {
                g_string_append_c(tok, *p++);
            }
        }
        g_ptr_array_add(toks, g_string_free(tok, false));
    }
    return toks;
}

char *tools_escape_sigils(const char *text) {
    if (!text || !*text) {
        return g_strdup("");
    }
    GString *out = g_string_sized_new(strlen(text) + 16);
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        const char *bare = p;
        while ((size_t)(bare - p) < len && *bare == '\\') {
            bare++;
        }
        bool esc = false;
        size_t rem = len - (size_t)(bare - p);
        if (rem >= 2 && !memcmp(bare, "§", 2)) {
            esc = true;
        } else if (rem >= 2 && *bare == '&' && g_ascii_isalpha(bare[1])) {
            esc = true;
        }
        if (esc) {
            g_string_append_c(out, '\\');
        }
        g_string_append_len(out, p, (gssize)len);
        if (nl) {
            g_string_append_c(out, '\n');
            p = nl + 1;
        } else {
            break;
        }
    }
    return g_string_free(out, false);
}

static const char *const finishes[] = {"complete", "length", "error", "filter", "unknown"};
const char *finish_name(Finish f) {
    if ((size_t)f >= G_N_ELEMENTS(finishes)) {
        return "unknown";
    }
    return finishes[f];
}
bool finish_parse(const char *s, Finish *f) {
    if (!s || !f) {
        return false;
    }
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
    if (!b) {
        return;
    }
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
bool protocol_line_starts_with_leaked_tool_markup(const char *line) {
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
static const char *validate(const ProtocolProfile *profile, Block *b, int *order) {
    const CommandSpec *spec = profile_find_command(profile, b->name, strlen(b->name));
    if (!spec || !spec->enabled) {
        return "command unavailable in the active profile";
    }
    int grp = (int)spec->group;
    bool lenient = profile->parse_mode == PARSE_LENIENT;
    // Multiple action commands (and multiple statuses/asks) may repeat within their group.
    // In lenient mode, commands with allow_order_flex may appear flexibly before &end.
    if (grp < *order && !(lenient && spec->allow_order_flex)) {
        return "blocks out of order";
    }
    if (grp > *order) {
        *order = grp;
    }
    while (b->body->len && b->body->str[b->body->len - 1] == '\n') {
        g_string_truncate(b->body, b->body->len - 1);
    }
    if (spec->validate_fn) {
        return spec->validate_fn(&b->argument, b->body, lenient);
    }
    return NULL;
}

static char *utf8_preview_dup(const char *s, size_t max_bytes) {
    if (!s) {
        return g_strdup("");
    }
    size_t len = strlen(s);
    if (len <= max_bytes) {
        return g_strdup(s);
    }
    size_t cut = max_bytes;
    while (cut > 0 && (((unsigned char)s[cut]) & 0xC0) == 0x80) {
        cut--;
    }
    return g_strndup(s, cut);
}

Batch *protocol_parse_with_profile(const char *raw, size_t size, Finish finish,
                                   const ProtocolProfile *profile) {
    Batch *b = g_new0(Batch, 1);
    b->blocks = g_ptr_array_new_with_free_func(block_free);
    if (!raw) {
        raw = "";
        size = 0;
    }
    b->kept_bytes = size;
    if (!profile) {
        diagnostic(b, "parse", 1, "missing protocol profile");
        return b;
    }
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
    bool rolled_back_to_end = false;
    guint post_end_start = 0;
    size_t end_offset = b->kept_bytes;
    size_t saved_kept_before_post_end = b->kept_bytes;
    g_autofree char *post_end_preview = NULL;
    Block *current = NULL;
    const CommandSpec *current_spec = NULL;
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
                    current = b->blocks->len > 0 ? b->blocks->pdata[b->blocks->len - 1] : NULL;
                    current_spec = current ? profile_find_command(profile, current->name,
                                                                  strlen(current->name))
                                           : NULL;
                    b->kept_bytes = saved_kept_before_post_end;
                    ended = true;
                    b->trailing_after_end = true;
                    if (!b->trailing_preview && post_end_preview) {
                        b->trailing_preview = g_steal_pointer(&post_end_preview);
                    }
                    cut = false;
                    post_end_active = false;
                    rolled_back_to_end = true;
                    break;
                }
                diagnostic(b, "parse", line, "expected UTF-8 text");
                return b;
            }
            len = (size_t)(invalid - start);
        }
        g_autofree char *text = g_strndup(start, len);
        const CommandSpec *spec = keyword(profile, text);
        bool in_code_body = lenient && current_spec && current_spec->raw_body;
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
                    saved_kept_before_post_end = end_offset;
                    g_free(post_end_preview);
                    post_end_preview = utf8_preview_dup(text, 80);
                    ended = false;
                } else if (post_end_active && spec && spec->enabled &&
                           spec->group != CMD_GROUP_END) {
                    ended = false;
                } else {
                    // Ignore trailing text after &end in lenient mode (commands before &end execute).
                    b->trailing_after_end = true;
                    if (!b->trailing_preview) {
                        b->trailing_preview = utf8_preview_dup(text, 80);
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
                        current = b->blocks->len > 0 ? b->blocks->pdata[b->blocks->len - 1] : NULL;
                        current_spec = current ? profile_find_command(profile, current->name,
                                                                      strlen(current->name))
                                               : NULL;
                        b->kept_bytes = saved_kept_before_post_end;
                        ended = true;
                        b->trailing_after_end = true;
                        if (!b->trailing_preview && post_end_preview) {
                            b->trailing_preview = g_steal_pointer(&post_end_preview);
                        }
                        cut = false;
                        post_end_active = false;
                        rolled_back_to_end = true;
                        break;
                    }
                    diagnostic(b, "parse", line, "&end takes no arguments");
                    return b;
                }
                ended = true;
                end_offset = pos;
                continue;
            }
            current = g_new0(Block, 1);
            current->name = g_intern_string(spec->name);
            current->line = line;
            current->body = g_string_new(NULL);
            current->argument = g_strdup(spec->takes_header ? g_strstrip(tail) : "");
            current_spec = spec;
            if (*tail && !spec->takes_header) {
                g_string_append_printf(current->body, "%s\n", tail);
            }
            g_ptr_array_add(b->blocks, current);
        } else {
            bool in_raw_body = current_spec && current_spec->raw_body;
            if (!in_raw_body && close_spelling(profile, text) && !partial_line) {
                if (post_end_active) {
                    while (b->blocks->len > post_end_start) {
                        g_ptr_array_remove_index(b->blocks, b->blocks->len - 1);
                    }
                    current = b->blocks->len > 0 ? b->blocks->pdata[b->blocks->len - 1] : NULL;
                    current_spec = current ? profile_find_command(profile, current->name,
                                                                  strlen(current->name))
                                           : NULL;
                    b->kept_bytes = saved_kept_before_post_end;
                    ended = true;
                    b->trailing_after_end = true;
                    if (!b->trailing_preview && post_end_preview) {
                        b->trailing_preview = g_steal_pointer(&post_end_preview);
                    }
                    cut = false;
                    post_end_active = false;
                    rolled_back_to_end = true;
                    break;
                }
                diagnostic(b, "parse", line, "possible misspelled command");
                return b;
            }
            if (!in_code_body && !partial_line &&
                protocol_line_starts_with_leaked_tool_markup(text)) {
                if (post_end_active) {
                    while (b->blocks->len > post_end_start) {
                        g_ptr_array_remove_index(b->blocks, b->blocks->len - 1);
                    }
                    current = b->blocks->len > 0 ? b->blocks->pdata[b->blocks->len - 1] : NULL;
                    current_spec = current ? profile_find_command(profile, current->name,
                                                                  strlen(current->name))
                                           : NULL;
                    b->kept_bytes = saved_kept_before_post_end;
                    ended = true;
                    b->trailing_after_end = true;
                    if (!b->trailing_preview && post_end_preview) {
                        b->trailing_preview = g_steal_pointer(&post_end_preview);
                    }
                    cut = false;
                    post_end_active = false;
                    rolled_back_to_end = true;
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
    bool incomplete =
        !rolled_back_to_end && (cut || (finish != COMPLETE && !(finish == UNKNOWN && ended)));
    if (rolled_back_to_end) {
        b->ended = true;
        cut = false;
    }
    if (post_end_active && incomplete) {
        // Continuation after early &end was cut/truncated — safely keep the complete pre-&end batch.
        while (b->blocks->len > post_end_start) {
            g_ptr_array_remove_index(b->blocks, b->blocks->len - 1);
        }
        current = b->blocks->len > 0 ? b->blocks->pdata[b->blocks->len - 1] : NULL;
        current_spec =
            current ? profile_find_command(profile, current->name, strlen(current->name)) : NULL;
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
            if (current_spec && current_spec->partial_preview) {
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
        if (has_nonws) {
            const CommandSpec *term = profile_first_terminal_command(profile);
            g_autofree char *msg =
                term ? g_strdup_printf(
                           "no &command block found (start with &command at column 0, or "
                           "&%s for a reply, ending with &end)",
                           term->name)
                     : g_strdup("no &command block found (start with &command at column 0, "
                                "ending with &end)");
            diagnostic(b, "parse", 1, msg);
        } else {
            diagnostic(b, "parse", 1, "empty message");
        }
        return b;
    }
    // In lenient mode, hoist blocks marked hoist_before_action before the first action.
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
                const CommandSpec *sp =
                    profile_find_command(profile, blk->name, strlen(blk->name));
                if (sp && sp->hoist_before_action) {
                    gpointer moved = g_ptr_array_steal_index(b->blocks, i);
                    g_ptr_array_insert(b->blocks, first_action, moved);
                    first_action++;
                }
            }
        }
    }
    // Singleton blocks: emitting the same one twice in a single message is a protocol violation.
    // Reject the whole batch and let the agent loop report a parse error; repeated violations stop
    // the turn.
    int order = 0;
    GHashTable *seen_singleton = g_hash_table_new(g_str_hash, g_str_equal);
    for (guint i = 0; i < b->blocks->len; i++) {
        Block *block = b->blocks->pdata[i];
        const char *err = validate(profile, block, &order);
        const CommandSpec *sp = profile_find_command(profile, block->name, strlen(block->name));
        bool singleton = sp && sp->singleton;
        g_autofree char *dup = NULL;
        if (!err && singleton && g_hash_table_contains(seen_singleton, block->name)) {
            dup = g_strdup_printf("duplicate &%s: at most one per message", block->name);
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
                b->kept_bytes = saved_kept_before_post_end;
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
