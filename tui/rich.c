#include "ui.h"
#include <cmark.h>
#include <string.h>

// Store style indices, not RGB: cached rows follow live theme previews.
static void append(RichText *r, const char *s, size_t n, int style) {
    if (!n) {
        return;
    }
    guint at = r->styles->len;
    g_string_append_len(r->text, s, n);
    g_byte_array_set_size(r->styles, at + n);
    memset(r->styles->data + at, style, n);
}
static void literal(RichText *r, const char *s, int style) {
    append(r, s, strlen(s), style);
}
static void syntax(RichText *r, const char *s) {
    static GRegex *tokens;
    if (!tokens) {
        tokens = g_regex_new("(//[^\n]*|#[^\n]*|/\\*(?s:.*?)\\*/)"
                             "|(\"(?:\\\\.|[^\"\\\\\n])*\"|'(?:\\\\.|[^'\\\\\n])*')"
                             "|(\\b(?:async|await|def|class|import|from|if|else|elif|for|while|"
                             "return|raise|assert|in|not|with|as|int|char|const|void|static|struct|"
                             "let|var|function|export|new|fn|use|match|case|switch|break|continue|"
                             "do|then|fi|True|False|None|true|false|null)\\b|^&[a-z]+)"
                             "|(\\b(?:0x[[:xdigit:]]+|[0-9]+(?:\\.[0-9]+)?)\\b)|(\\b[A-Za-z_]\\w*(?"
                             "=\\s*\\())|(\\b[A-Z][A-Za-z_0-9]*\\b)",
                             G_REGEX_OPTIMIZE | G_REGEX_MULTILINE, 0, NULL);
    }
    const int roles[] = {COMMENT, STRING, KEYWORD, NUMBER, FUNCTION, TYPE};
    int end = 0;
    g_autoptr(GMatchInfo) m = NULL;
    g_regex_match(tokens, s, 0, &m);
    while (g_match_info_matches(m)) {
        int a, b;
        g_match_info_fetch_pos(m, 0, &a, &b);
        append(r, s + end, a - end, TEXT);
        int role = g_match_info_get_match_count(m) - 2;
        append(r, s + a, b - a, roles[role]);
        end = b;
        g_match_info_next(m, NULL);
    }
    literal(r, s + end, TEXT);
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
    append(r, "\n\n", count, TEXT);
}
RichText *rich_text(const char *text, bool markdown) {
    RichText *r = g_new(RichText, 1);
    r->text = g_string_new(NULL);
    r->styles = g_byte_array_new();
    if (!markdown) {
        syntax(r, text);
        return r;
    }
    cmark_node *doc = cmark_parse_document(text, strlen(text), CMARK_OPT_DEFAULT);
    cmark_iter *it = cmark_iter_new(doc);
    cmark_event_type ev;
    int heading = 0, strong = 0, em = 0, link = 0, quote = 0;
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
                literal(r, " (", MUTED);
                literal(r, cmark_node_get_url(n), LINK);
                literal(r, ")", MUTED);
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
            } else {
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
                    literal(r, "• ", ACCENT);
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
                literal(r, "▏ ", ACCENT);
            }
            break;
        case CMARK_NODE_THEMATIC_BREAK:
            newline(r, 1);
            literal(r, "────────", BORDER);
            newline(r, 1);
            break;
        case CMARK_NODE_CODE_BLOCK:
            newline(r, 2);
            syntax(r, cmark_node_get_literal(n));
            newline(r, 2);
            break;
        case CMARK_NODE_CODE:
            literal(r, cmark_node_get_literal(n), CODE);
            break;
        case CMARK_NODE_LINEBREAK:
            literal(r, "\n", TEXT);
            break;
        case CMARK_NODE_SOFTBREAK:
            literal(r, " ", TEXT);
            break;
        case CMARK_NODE_TEXT:
        case CMARK_NODE_HTML_INLINE:
        case CMARK_NODE_HTML_BLOCK:
            literal(r, cmark_node_get_literal(n),
                    (heading ? HEADING
                     : link  ? LINK
                     : em    ? EMPHASIS
                     : quote ? MUTED
                             : TEXT) |
                        ((heading || strong) ? 128 : 0));
            break;
        default:
            break;
        }
    }
    while (r->text->len && r->text->str[r->text->len - 1] == '\n') {
        g_string_truncate(r->text, r->text->len - 1);
    }
    cmark_iter_free(it);
    cmark_node_free(doc);
    return r;
}
void rich_free(RichText *r) {
    g_string_free(r->text, true);
    g_byte_array_unref(r->styles);
    g_free(r);
}
