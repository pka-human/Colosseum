#include "ui.h"
#include <cmark.h>
#include <string.h>

// Store style indices, not RGB: cached rows follow live theme previews.
static void append(RichText *r, const char *s, size_t n, int style) {
    if (!n) {
        return;
    }
    guint at = r->styles->len;
    g_string_append_len(r->text, s, (gssize)n);
    g_byte_array_set_size(r->styles, at + (guint)n);
    memset(r->styles->data + at, style, n);
}

static void literal(RichText *r, const char *s, int style) {
    if (s && *s) {
        append(r, s, strlen(s), style);
    }
}

static const char *detect_lang_hint(const char *lang_or_path) {
    if (!lang_or_path || !*lang_or_path) {
        return "";
    }
    const char *base = strrchr(lang_or_path, '/');
    const char *bslash = strrchr(lang_or_path, '\\');
    if (bslash && (!base || bslash > base)) {
        base = bslash;
    }
    base = base ? base + 1 : lang_or_path;
    const char *dot = strrchr(base, '.');
    const char *key = (dot && dot[1]) ? dot + 1 : base;
    if (g_ascii_strcasecmp(key, "lua") == 0) return "lua";
    if (g_ascii_strcasecmp(key, "ini") == 0 || g_ascii_strcasecmp(key, "conf") == 0 ||
        g_ascii_strcasecmp(key, "cfg") == 0) return "ini";
    if (g_ascii_strcasecmp(key, "md") == 0 || g_ascii_strcasecmp(key, "markdown") == 0) return "md";
    if (g_ascii_strcasecmp(key, "html") == 0 || g_ascii_strcasecmp(key, "htm") == 0 ||
        g_ascii_strcasecmp(key, "xml") == 0 || g_ascii_strcasecmp(key, "svg") == 0) return "html";
    if (g_ascii_strcasecmp(key, "css") == 0 || g_ascii_strcasecmp(key, "scss") == 0 ||
        g_ascii_strcasecmp(key, "sass") == 0 || g_ascii_strcasecmp(key, "less") == 0) return "css";
    if (g_ascii_strcasecmp(key, "json") == 0 || g_ascii_strcasecmp(key, "jsonc") == 0) return "json";
    if (g_ascii_strcasecmp(key, "py") == 0 || g_ascii_strcasecmp(key, "python") == 0) return "py";
    if (g_ascii_strcasecmp(key, "sh") == 0 || g_ascii_strcasecmp(key, "bash") == 0 ||
        g_ascii_strcasecmp(key, "zsh") == 0) return "sh";
    return "code";
}

static void syntax_lang(RichText *r, const char *s, const char *lang_or_path) {
    static GRegex *tokens_gen;
    static GRegex *tokens_lua;
    static GRegex *tokens_html;
    static GRegex *tokens_ini;
    static GRegex *tokens_json;
    static GRegex *tokens_md;
    const char *lang = detect_lang_hint(lang_or_path);
    GRegex *re = NULL;
    if (g_str_equal(lang, "lua")) {
        if (!tokens_lua) {
            tokens_lua = g_regex_new(
                "(--\\[\\[(?s:.*?)\\]\\]|--[^\n]*)"
                "|(\"(?:\\\\.|[^\"\\\\\n])*\"|'(?:\\\\.|[^'\\\\\n])*'|\\[\\[(?s:.*?)\\]\\])"
                "|(\\b(?:local|function|return|if|then|else|elseif|end|for|in|do|while|repeat|"
                "until|and|or|not|true|false|nil|break|goto)\\b)"
                "|(\\b(?:0x[[:xdigit:]]+|[0-9]+(?:\\.[0-9]+)?(?:[eE][+-]?[0-9]+)?)\\b)"
                "|(\\b[A-Za-z_]\\w*(?=\\s*[({\"']))"
                "|(\\b[A-Z][A-Za-z_0-9]*\\b)",
                G_REGEX_OPTIMIZE | G_REGEX_MULTILINE, 0, NULL);
        }
        re = tokens_lua;
    } else if (g_str_equal(lang, "ini")) {
        if (!tokens_ini) {
            tokens_ini = g_regex_new(
                "([;#][^\n]*)"
                "|(\"(?:\\\\.|[^\"\\\\\n])*\"|'(?:\\\\.|[^'\\\\\n])*')"
                "|(\\b(?:true|false|yes|no|on|off|null|none)\\b)"
                "|(\\b[0-9]+(?:\\.[0-9]+)?\\b)"
                "|(^[A-Za-z_][A-Za-z0-9_.-]*(?=\\s*=))"
                "|(^\\[[^\\]\n]+\\])",
                G_REGEX_OPTIMIZE | G_REGEX_MULTILINE, 0, NULL);
        }
        re = tokens_ini;
    } else if (g_str_equal(lang, "json")) {
        if (!tokens_json) {
            tokens_json = g_regex_new(
                "(//[^\n]*)"
                "|(\"(?:\\\\.|[^\"\\\\\n])*\"(?!\\s*:))"
                "|(\\b(?:true|false|null)\\b)"
                "|(-?\\b[0-9]+(?:\\.[0-9]+)?(?:[eE][+-]?[0-9]+)?\\b)"
                "|(\"(?:\\\\.|[^\"\\\\\n])*\"(?=\\s*:))"
                "|([\\{\\}\\[\\]])",
                G_REGEX_OPTIMIZE | G_REGEX_MULTILINE, 0, NULL);
        }
        re = tokens_json;
    } else if (g_str_equal(lang, "md")) {
        if (!tokens_md) {
            tokens_md = g_regex_new(
                "(<!--[^\n]*-->)"
                "|(`[^`\n]+`)"
                "|(\\*\\*[^*\n]+\\*\\*)"
                "|(\\b[0-9]+\\b)"
                "|(^[A-Za-z_][A-Za-z0-9_-]*(?=\\s*:)|^\\s*[-*+]\\s)"
                "|(^(?:---|\\.\\.\\.)\\s*$|^#{1,6}\\s[^\n]*)",
                G_REGEX_OPTIMIZE | G_REGEX_MULTILINE, 0, NULL);
        }
        re = tokens_md;
    } else if (g_str_equal(lang, "html")) {
        if (!tokens_html) {
            tokens_html = g_regex_new(
                "(<!--(?s:.*?)-->|/\\*(?s:.*?)\\*/)"
                "|(\"(?:\\\\.|[^\"\\\\\n])*\"|'(?:\\\\.|[^'\\\\\n])*')"
                "|(</?[A-Za-z_][\\w:-]*|/?>|@[A-Za-z-]+)"
                "|(\\b(?:0x[[:xdigit:]]+|[0-9]+(?:\\.[0-9]+)?(?:px|em|rem|%|vh|vw|s|ms)?|#[0-9a-fA-F]{3,8})\\b)"
                "|([A-Za-z_:][\\w:.-]*(?=\\s*[=:]))"
                "|(--[A-Za-z0-9_-]+)",
                G_REGEX_OPTIMIZE | G_REGEX_MULTILINE, 0, NULL);
        }
        re = tokens_html;
    } else {
        if (!tokens_gen) {
            tokens_gen = g_regex_new(
                "(//[^\n]*|#[^\n]*|--\\[\\[(?s:.*?)\\]\\]|--[^\n]*|/\\*(?s:.*?)\\*/)"
                "|(\"(?:\\\\.|[^\"\\\\\n])*\"|'(?:\\\\.|[^'\\\\\n])*'|`(?:\\\\.|[^`\\\\\n])*`)"
                "|(\\b(?:async|await|def|class|import|from|if|else|elseif|elif|for|while|loop|"
                "repeat|until|return|raise|throw|try|catch|finally|assert|in|not|and|or|with|as|"
                "int|long|short|unsigned|signed|double|float|bool|char|const|void|static|extern|"
                "inline|typedef|struct|enum|union|sizeof|let|var|function|export|default|new|"
                "delete|this|self|super|fn|pub|mod|use|impl|trait|match|case|switch|break|"
                "continue|do|then|fi|end|local|select|where|join|order|group|having|limit|insert|"
                "update|create|table|drop|True|False|None|true|false|null|nil|nullptr|NULL|"
                "undefined)\\b|^&[a-z]+)"
                "|(\\b(?:0x[[:xdigit:]]+|[0-9]+(?:\\.[0-9]+)?)\\b)"
                "|(\\b[A-Za-z_]\\w*(?=\\s*\\())"
                "|(\\b[A-Z][A-Za-z_0-9]*\\b)",
                G_REGEX_OPTIMIZE | G_REGEX_MULTILINE, 0, NULL);
        }
        re = tokens_gen;
    }
    const int roles[] = {COMMENT, STRING, KEYWORD, NUMBER, FUNCTION, TYPE};
    int end = 0;
    g_autoptr(GMatchInfo) m = NULL;
    g_regex_match(re, s, 0, &m);
    while (g_match_info_matches(m)) {
        int a, b;
        g_match_info_fetch_pos(m, 0, &a, &b);
        append(r, s + end, (size_t)(a - end), TEXT);
        int role = g_match_info_get_match_count(m) - 2;
        if (role >= 0 && role < (int)G_N_ELEMENTS(roles)) {
            append(r, s + a, (size_t)(b - a), roles[role]);
        } else {
            append(r, s + a, (size_t)(b - a), TEXT);
        }
        end = b;
        g_match_info_next(m, NULL);
    }
    literal(r, s + end, TEXT);
}

static void syntax(RichText *r, const char *s) {
    syntax_lang(r, s, NULL);
}

static void newline(RichText *r, int count) {
    if (!r->text->len) {
        return;
    }
    size_t i = r->text->len;
    while (count && i && r->text->str[i - 1] == '\n') {
        i--;
        count--;
    }
    append(r, "\n\n", (size_t)count, TEXT);
}

// Render inline text with GFM strikethrough (~~text~~) support.
static void append_inline_text(RichText *r, const char *s, int base_style) {
    if (!s || !*s) {
        return;
    }
    const char *p = s;
    while (*p) {
        const char *open = strstr(p, "~~");
        if (!open) {
            literal(r, p, base_style);
            break;
        }
        const char *close = strstr(open + 2, "~~");
        if (!close || close == open + 2) {
            literal(r, p, base_style);
            break;
        }
        append(r, p, (size_t)(open - p), base_style);
        literal(r, "~", MUTED);
        append(r, open + 2, (size_t)(close - (open + 2)), MUTED);
        literal(r, "~", MUTED);
        p = close + 2;
    }
}

static int utf8_display_width(const char *s) {
    int w = 0;
    for (const char *p = s; p && *p; p = g_utf8_next_char(p)) {
        gunichar c = g_utf8_get_char(p);
        if (c == '\t') {
            w += 2;
        } else if (!g_unichar_iszerowidth(c)) {
            w += g_unichar_iswide(c) ? 2 : 1;
        }
    }
    return w;
}

static bool is_table_sep_line(const char *line) {
    const char *p = line;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p != '|' && *p != '-' && *p != ':') {
        return false;
    }
    int dashes = 0, pipes = 0;
    for (; *p; p++) {
        if (*p == '-') {
            dashes++;
        } else if (*p == '|') {
            pipes++;
        } else if (*p != ':' && *p != ' ' && *p != '\t' && *p != '\r') {
            return false;
        }
    }
    return dashes >= 2 && (pipes >= 1 || strchr(line, '|') != NULL);
}

static bool is_table_row_line(const char *line) {
    const char *p = line;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (!*p) {
        return false;
    }
    return strchr(p, '|') != NULL;
}

static GPtrArray *split_table_cells(const char *line) {
    GPtrArray *cells = g_ptr_array_new_with_free_func(g_free);
    g_autofree char *s = g_strstrip(g_strdup(line));
    const char *p = s;
    if (*p == '|') {
        p++;
    }
    size_t len = strlen(p);
    while (len > 0 && p[len - 1] == '|') {
        if (len >= 2 && p[len - 2] == '\\') {
            break;
        }
        len--;
    }
    GString *cur = g_string_new(NULL);
    bool in_code = false;
    for (size_t i = 0; i < len; i++) {
        if (p[i] == '\\' && i + 1 < len && p[i + 1] == '|') {
            g_string_append_c(cur, '|');
            i++;
        } else if (p[i] == '`') {
            in_code = !in_code;
            g_string_append_c(cur, '`');
        } else if (p[i] == '|' && !in_code) {
            g_ptr_array_add(cells, g_strstrip(g_string_free(cur, false)));
            cur = g_string_new(NULL);
        } else {
            g_string_append_c(cur, p[i]);
        }
    }
    g_ptr_array_add(cells, g_strstrip(g_string_free(cur, false)));
    return cells;
}

static char *strip_simple_md_for_width(const char *cell) {
    GString *out = g_string_new(NULL);
    for (const char *p = cell; *p; p++) {
        if (*p == '*' || *p == '`' || (*p == '~' && p[1] == '~')) {
            if (*p == '~') {
                p++;
            }
            continue;
        }
        g_string_append_c(out, *p);
    }
    return g_string_free(out, false);
}

static void render_table_block(RichText *r, char **lines, int start, int end) {
    newline(r, 2);
    g_autoptr(GPtrArray) rows = g_ptr_array_new_with_free_func((GDestroyNotify)g_ptr_array_unref);
    g_autoptr(GArray) align = g_array_new(false, true, sizeof(int)); // 0=left, 1=center, 2=right

    g_autoptr(GPtrArray) sep_cells = split_table_cells(lines[start + 1]);
    for (guint c = 0; c < sep_cells->len; c++) {
        const char *sc = sep_cells->pdata[c];
        size_t sl = strlen(sc);
        bool left = sl > 0 && sc[0] == ':';
        bool right = sl > 1 && sc[sl - 1] == ':';
        int a = (left && right) ? 1 : (right ? 2 : 0);
        g_array_append_val(align, a);
    }

    guint ncols = 0;
    for (int i = start; i < end; i++) {
        if (i == start + 1) {
            continue;
        }
        GPtrArray *cells = split_table_cells(lines[i]);
        if (cells->len > ncols) {
            ncols = cells->len;
        }
        g_ptr_array_add(rows, cells);
    }
    if (!ncols) {
        return;
    }

    g_autofree int *widths = g_new0(int, ncols);
    for (guint ri = 0; ri < rows->len; ri++) {
        GPtrArray *cells = rows->pdata[ri];
        for (guint ci = 0; ci < cells->len; ci++) {
            g_autofree char *plain = strip_simple_md_for_width(cells->pdata[ci]);
            int cw = utf8_display_width(plain);
            if (cw > widths[ci]) {
                widths[ci] = MIN(cw, 36);
            }
        }
    }
    for (guint ci = 0; ci < ncols; ci++) {
        if (widths[ci] < 3) {
            widths[ci] = 3;
        }
    }

    for (guint ri = 0; ri < rows->len; ri++) {
        GPtrArray *cells = rows->pdata[ri];
        bool is_hdr = ri == 0;
        for (guint ci = 0; ci < ncols; ci++) {
            const char *raw_cell = ci < cells->len ? (const char *)cells->pdata[ci] : "";
            g_autofree char *plain = strip_simple_md_for_width(raw_cell);
            int cw = utf8_display_width(plain);
            int pad = MAX(0, widths[ci] - cw);
            int al = ci < align->len ? g_array_index(align, int, ci) : 0;
            int lpad = al == 2 ? pad : (al == 1 ? pad / 2 : 0);
            int rpad = pad - lpad;
            if (ci > 0) {
                literal(r, " │ ", BORDER);
            }
            for (int k = 0; k < lpad; k++) {
                literal(r, " ", TEXT);
            }
            literal(r, plain, is_hdr ? (HEADING | 128) : TEXT);
            for (int k = 0; k < rpad; k++) {
                literal(r, " ", TEXT);
            }
        }
        literal(r, "\n", TEXT);
        if (is_hdr) {
            for (guint ci = 0; ci < ncols; ci++) {
                if (ci > 0) {
                    literal(r, "─┼─", BORDER);
                }
                for (int k = 0; k < widths[ci]; k++) {
                    literal(r, "─", BORDER);
                }
            }
            literal(r, "\n", TEXT);
        }
    }
}

static void render_cmark_chunk(RichText *r, const char *text) {
    if (!text || !*text) {
        return;
    }
    cmark_node *doc = cmark_parse_document(text, strlen(text), CMARK_OPT_DEFAULT);
    cmark_iter *it = cmark_iter_new(doc);
    cmark_event_type ev;
    int heading = 0, strong = 0, em = 0, link = 0, quote = 0, image = 0;
    bool list_item_start = false;
    g_autoptr(GArray) lists = g_array_new(false, false, sizeof(int));
    while ((ev = cmark_iter_next(it)) != CMARK_EVENT_DONE) {
        cmark_node *n = cmark_iter_get_node(it);
        bool enter = ev == CMARK_EVENT_ENTER;
        int d = enter ? 1 : -1;
        switch (cmark_node_get_type(n)) {
        case CMARK_NODE_HEADING:
            heading += d;
            newline(r, 2);
            break;
        case CMARK_NODE_STRONG:
            strong += d;
            break;
        case CMARK_NODE_EMPH:
            em += d;
            break;
        case CMARK_NODE_LINK:
            link += d;
            if (!enter) {
                const char *u = cmark_node_get_url(n);
                if (u && *u) {
                    literal(r, " (", MUTED);
                    literal(r, u, LINK);
                    literal(r, ")", MUTED);
                }
            }
            break;
        case CMARK_NODE_IMAGE:
            image += d;
            if (enter) {
                literal(r, "[image: ", MUTED);
            } else {
                const char *u = cmark_node_get_url(n);
                literal(r, "]", MUTED);
                if (u && *u) {
                    literal(r, " (", MUTED);
                    literal(r, u, LINK);
                    literal(r, ")", MUTED);
                }
            }
            break;
        case CMARK_NODE_BLOCK_QUOTE:
            quote += d;
            break;
        case CMARK_NODE_LIST:
            if (enter) {
                int start = cmark_node_get_list_type(n) == CMARK_ORDERED_LIST
                                ? cmark_node_get_list_start(n)
                                : -1;
                g_array_append_val(lists, start);
            } else if (lists->len) {
                g_array_set_size(lists, lists->len - 1);
            }
            break;
        case CMARK_NODE_ITEM:
            if (enter) {
                newline(r, 1);
                for (guint i = 1; i < MIN(lists->len, 12u); i++) {
                    literal(r, "  ", TEXT);
                }
                int *idx = &g_array_index(lists, int, lists->len - 1);
                if (*idx < 0) {
                    // Check if first text begins with a GFM task checkbox ([ ], [x], [~]).
                    cmark_node *fc = cmark_node_first_child(n);
                    cmark_node *ft = fc ? cmark_node_first_child(fc) : NULL;
                    const char *lit = (ft && cmark_node_get_type(ft) == CMARK_NODE_TEXT)
                                          ? cmark_node_get_literal(ft)
                                          : NULL;
                    if (lit && (g_str_has_prefix(lit, "[ ] ") || g_str_has_prefix(lit, "[x] ") ||
                                g_str_has_prefix(lit, "[X] ") || g_str_has_prefix(lit, "[~] "))) {
                        list_item_start = true;
                    } else {
                        literal(r, "• ", ACCENT);
                    }
                } else {
                    g_autofree char *num = g_strdup_printf("%d. ", (*idx)++);
                    literal(r, num, ACCENT);
                }
            }
            break;
        case CMARK_NODE_PARAGRAPH:
            if (!lists->len || (enter && cmark_node_previous(n))) {
                newline(r, 2);
            }
            if (enter && quote) {
                for (int q = 0; q < MIN(quote, 4); q++) {
                    literal(r, "▏ ", ACCENT);
                }
            }
            break;
        case CMARK_NODE_THEMATIC_BREAK:
            newline(r, 1);
            literal(r, "────────────────", BORDER);
            newline(r, 1);
            break;
        case CMARK_NODE_CODE_BLOCK: {
            newline(r, 2);
            const char *info = cmark_node_get_fence_info(n);
            if (info && *info) {
                g_autofree char *lang = g_strstrip(g_strdup(info));
                if (*lang) {
                    literal(r, "┌ ", BORDER);
                    literal(r, lang, MUTED);
                    literal(r, "\n", TEXT);
                }
            }
            const char *code = cmark_node_get_literal(n);
            g_auto(GStrv) clines = g_strsplit(code ? code : "", "\n", -1);
            int ncl = (int)g_strv_length(clines);
            if (ncl > 0 && !*clines[ncl - 1]) {
                ncl--;
            }
            for (int ci = 0; ci < ncl; ci++) {
                literal(r, "│ ", BORDER);
                syntax(r, clines[ci]);
                if (ci + 1 < ncl) {
                    literal(r, "\n", TEXT);
                }
            }
            newline(r, 2);
            break;
        }
        case CMARK_NODE_CODE:
            literal(r, cmark_node_get_literal(n), CODE);
            break;
        case CMARK_NODE_LINEBREAK:
            literal(r, "\n", TEXT);
            if (quote) {
                for (int q = 0; q < MIN(quote, 4); q++) {
                    literal(r, "▏ ", ACCENT);
                }
            }
            break;
        case CMARK_NODE_SOFTBREAK:
            literal(r, " ", TEXT);
            break;
        case CMARK_NODE_TEXT:
        case CMARK_NODE_HTML_INLINE:
        case CMARK_NODE_HTML_BLOCK: {
            const char *lit = cmark_node_get_literal(n);
            if (list_item_start && lit) {
                list_item_start = false;
                if (g_str_has_prefix(lit, "[ ] ")) {
                    literal(r, "○ ", MUTED);
                    lit += 4;
                } else if (g_str_has_prefix(lit, "[x] ") || g_str_has_prefix(lit, "[X] ")) {
                    literal(r, "✓ ", ADDED);
                    lit += 4;
                } else if (g_str_has_prefix(lit, "[~] ")) {
                    literal(r, "◐ ", ACCENT);
                    lit += 4;
                }
            }
            int st = (heading ? HEADING
                      : link  ? LINK
                      : image ? EMPHASIS
                      : em    ? EMPHASIS
                      : quote ? MUTED
                              : TEXT) |
                     ((heading || strong) ? 128 : 0);
            append_inline_text(r, lit, st);
            break;
        }
        default:
            break;
        }
    }
    cmark_iter_free(it);
    cmark_node_free(doc);
}

RichText *rich_text(const char *text, bool markdown) {
    RichText *r = g_new(RichText, 1);
    r->text = g_string_new(NULL);
    r->styles = g_byte_array_new();
    if (!markdown) {
        syntax(r, text ? text : "");
        return r;
    }

    // Split top-level GFM pipe tables outside fenced code blocks so libcmark renders everything
    // else while tables get crisp column-aligned Unicode rendering.
    g_auto(GStrv) lines = g_strsplit(text ? text : "", "\n", -1);
    int nlines = (int)g_strv_length(lines);
    GString *chunk = g_string_new(NULL);
    bool in_fence = false;
    char fence_ch = 0;
    for (int i = 0; i < nlines; i++) {
        const char *ln = lines[i];
        const char *tr = ln;
        while (*tr == ' ' || *tr == '\t') {
            tr++;
        }
        if (!in_fence && (g_str_has_prefix(tr, "```") || g_str_has_prefix(tr, "~~~"))) {
            in_fence = true;
            fence_ch = tr[0];
        } else if (in_fence && tr[0] == fence_ch && tr[1] == fence_ch && tr[2] == fence_ch) {
            in_fence = false;
        }
        if (!in_fence && i + 1 < nlines && is_table_row_line(ln) && is_table_sep_line(lines[i + 1])) {
            if (chunk->len > 0) {
                render_cmark_chunk(r, chunk->str);
                g_string_set_size(chunk, 0);
            }
            int end = i + 2;
            while (end < nlines && is_table_row_line(lines[end])) {
                end++;
            }
            render_table_block(r, lines, i, end);
            i = end - 1;
            continue;
        }
        g_string_append(chunk, ln);
        if (i + 1 < nlines) {
            g_string_append_c(chunk, '\n');
        }
    }
    if (chunk->len > 0) {
        render_cmark_chunk(r, chunk->str);
    }
    g_string_free(chunk, true);

    while (r->text->len && r->text->str[r->text->len - 1] == '\n') {
        g_string_truncate(r->text, r->text->len - 1);
    }
    g_byte_array_set_size(r->styles, (guint)r->text->len);
    return r;
}

RichText *rich_text_for(const char *text, const char *lang_or_path) {
    RichText *r = g_new(RichText, 1);
    r->text = g_string_new(NULL);
    r->styles = g_byte_array_new();
    syntax_lang(r, text ? text : "", lang_or_path);
    return r;
}

void rich_free(RichText *r) {
    g_string_free(r->text, true);
    g_byte_array_unref(r->styles);
    g_free(r);
}
