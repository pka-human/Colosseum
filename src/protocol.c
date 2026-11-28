#include "arena.h"
#include <string.h>

enum { CMD_THOUGHTS, CMD_STATUS, CMD_PLAN, CMD_TODO, CMD_SAY, CMD_READ, CMD_ASK, CMD_END };
static const char *const names[] = {
    "thoughts", "status",   "plan",   "todo",    "say",    "read",  "ask",   "end",
    "skill",    "handover", "find",   "grep",    "write",  "edit",  "patch", "mv",
    "rm",       "bash",     "bg",     "bglog",   "bgkill", "timer", "wait",  "web",
    "fetch",    "sub",      "submsg", "subfree", "report", "look",  "digest"};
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
    g_free(b);
}
static size_t word_length(const char *p) {
    return strcspn(p, " \t");
}
static int keyword(const char *p) {
    if (*p != '&') {
        return -1;
    }
    size_t n = word_length(++p);
    for (size_t i = 0; i < G_N_ELEMENTS(names); i++) {
        if (strlen(names[i]) == n && !memcmp(names[i], p, n)) {
            return (int)i;
        }
    }
    return -1;
}
static bool close_spelling(const char *p) {
    if (*p++ != '&') {
        return false;
    }
    size_t n = word_length(p);
    if (!n || n > 10) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (!g_ascii_isalpha(p[i])) {
            return false;
        }
    }
    for (size_t k = 0; k < G_N_ELEMENTS(names); k++) {
        const char *s = names[k];
        size_t m = strlen(s);
        int row[12];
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
static bool valid_todo(const char *body) {
    g_auto(GStrv) lines = g_strsplit(body, "\n", -1);
    int active = 0;
    for (char **p = lines; *p; p++) {
        if (!**p) {
            continue;
        }
        if (g_str_has_prefix(*p, "[~] ")) {
            active++;
        } else if (!g_str_has_prefix(*p, "[x] ") && !g_str_has_prefix(*p, "[ ] ")) {
            return false;
        }
        if (!(*p)[4]) {
            return false;
        }
    }
    return active <= 1;
}
static const char *validate(Block *b, int *order) {
    int k = 0;
    while (names[k] != b->name) {
        k++;
    }
    if (k > CMD_ASK) {
        return "command unavailable in the local profile";
    }
    if (k < *order) {
        return "blocks out of order";
    }
    *order = k;
    while (b->body->len && b->body->str[b->body->len - 1] == '\n') {
        g_string_truncate(b->body, b->body->len - 1);
    }
    if (k == CMD_STATUS && (!*b->argument || b->body->len)) {
        return "&status takes one line of text";
    }
    if (k == CMD_TODO && !valid_todo(b->body->str)) {
        return "expected [ ], [~], or [x]; only one item may be active";
    }
    if (k == CMD_READ) {
        if (b->body->len || !*b->argument) {
            return "&read takes one path";
        }
        char *arg = b->argument;
        if (*arg == '"') {
            GString *path = g_string_new(NULL);
            for (arg++; *arg && *arg != '"'; arg++) {
                if (*arg == '\\' && (arg[1] == '\\' || arg[1] == '"')) {
                    arg++;
                }
                g_string_append_c(path, *arg);
            }
            bool valid = *arg && !arg[1] && path->len;
            g_free(b->argument);
            b->argument = g_string_free(path, false);
            if (!valid) {
                return "invalid quoted path";
            }
        } else if (strpbrk(arg, " \t\"")) {
            return "enclose paths containing spaces in double quotes";
        }
    }
    if (k == CMD_ASK) {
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

Batch *protocol_parse(const char *raw, size_t size, Finish finish) {
    Batch *b = g_new0(Batch, 1);
    b->blocks = g_ptr_array_new_with_free_func(block_free);
    b->kept_bytes = size;
    if (size > MESSAGE_LIMIT) {
        diagnostic(b, "parse", 1, "message exceeds 256 KiB");
        return b;
    }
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
                diagnostic(b, "parse", line, "expected UTF-8 text");
                return b;
            }
            len = (size_t)(invalid - start);
        }
        g_autofree char *text = g_strndup(start, len);
        int key = keyword(text);
        if (ended && !*text) {
            continue;
        }
        if (ended) {
            diagnostic(b, "parse", line, "unexpected content after &end");
            return b;
        }
        if (key >= 0) {
            char *tail = text + 1 + strlen(names[key]);
            while (*tail == ' ' || *tail == '\t') {
                tail++;
            }
            if (key == CMD_END) {
                if (*tail) {
                    diagnostic(b, "parse", line, "&end takes no arguments");
                    return b;
                }
                ended = true;
                continue;
            }
            current = g_new0(Block, 1);
            current->name = names[key];
            current->line = line;
            current->body = g_string_new(NULL);
            bool takes_header = key == CMD_STATUS || key >= CMD_READ;
            current->argument = g_strdup(takes_header ? g_strstrip(tail) : "");
            if (*tail && !takes_header) {
                g_string_append_printf(current->body, "%s\n", tail);
            }
            g_ptr_array_add(b->blocks, current);
        } else {
            if (close_spelling(text) && !partial_line) {
                diagnostic(b, "parse", line, "possible misspelled command");
                return b;
            }
            if (!current) {
                if (*text && !partial_line) {
                    diagnostic(b, "parse", line, "unexpected text before the first command");
                    return b;
                }
                continue;
            }
            char *content = text;
            const char *bare = text + strspn(text, "\\");
            if (bare != text && (keyword(bare) >= 0 || g_str_has_prefix(bare, "§"))) {
                content++;
            }
            g_string_append_printf(current->body, "%s\n", content);
        }
    }
    if (cut) {
        diagnostic(b, "cut", line + 1, "only the harness may start a § section");
    }
    bool incomplete = cut || (finish != COMPLETE && !(finish == UNKNOWN && ended));
    if (incomplete) {
        const char *last = current ? current->name : "—";
        if (!b->issue) {
            diagnostic(b, "truncated", line, "message did not finish");
        }
        if (current) {
            if (g_str_equal(last, "say") || g_str_equal(last, "status")) {
                const char *fragment = *current->argument ? current->argument : current->body->str;
                b->partial = g_strdup_printf("&%s %s", last, fragment);
                g_strchomp(b->partial);
            }
            char *detail = g_strdup_printf("%s; dropped &%s", b->detail, last);
            g_free(b->detail);
            b->detail = detail;
            g_ptr_array_remove_index(b->blocks, b->blocks->len - 1);
        }
    } else if (!current) {
        diagnostic(b, "parse", 1, "empty message");
        return b;
    }
    int order = 0, questions = 0;
    for (guint i = 0; i < b->blocks->len; i++) {
        Block *block = b->blocks->pdata[i];
        const char *err = validate(block, &order);
        if (block->name == names[CMD_ASK] && ++questions > 4) {
            err = "at most four questions per turn";
        }
        if (err) {
            diagnostic(b, "parse", block->line, err);
            g_clear_pointer(&b->partial, g_free);
            break;
        }
    }
    return b;
}
