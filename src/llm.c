#include "llm.h"
#include "models_db.h"
#include <curl/curl.h>

extern bool llm_lookup_provider_backend(const char *provider_kind, LlmProviderChatFn *chat_out,
                                        LlmProviderFetchModelsFn *fetch_out, void **userdata_out);
#include <json-glib/json-glib.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#define RETRY_AFTER_MAX_MS 120000

void llm_configure_curl_ssl(void *curl_handle) {
    CURL *curl = (CURL *)curl_handle;
    if (!curl) {
        return;
    }
#ifdef _WIN32
#ifdef CURLSSLOPT_NATIVE_CA
    curl_easy_setopt(curl, CURLOPT_SSL_OPTIONS, (long)CURLSSLOPT_NATIVE_CA);
#endif
    static gsize ca_once = 0;
    static char *ca_path = NULL;
    if (g_once_init_enter(&ca_once)) {
        wchar_t wexe[MAX_PATH * 4];
        DWORD n = GetModuleFileNameW(NULL, wexe, (DWORD)G_N_ELEMENTS(wexe));
        if (n > 0 && n < (DWORD)G_N_ELEMENTS(wexe)) {
            g_autofree char *exe = g_utf16_to_utf8((const gunichar2 *)wexe, -1, NULL, NULL, NULL);
            if (exe) {
                g_autofree char *dir = g_path_get_dirname(exe);
                g_autofree char *cand = g_build_filename(dir, "ca-bundle.crt", NULL);
                if (g_file_test(cand, G_FILE_TEST_IS_REGULAR)) {
                    ca_path = g_steal_pointer(&cand);
                }
            }
        }
        g_once_init_leave(&ca_once, 1);
    }
    if (ca_path) {
        curl_easy_setopt(curl, CURLOPT_CAINFO, ca_path);
    }
#else
    if (!g_getenv("CURL_CA_BUNDLE") && !g_getenv("SSL_CERT_FILE")) {
        static gsize ca_once = 0;
        static char *ca_path = NULL;
        if (g_once_init_enter(&ca_once)) {
            static const char *const sys_cas[] = {
                "/etc/ssl/certs/ca-certificates.crt",
                "/etc/pki/tls/certs/ca-bundle.crt",
                "/etc/ssl/ca-bundle.pem",
                "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",
                "/etc/ssl/cert.pem",
            };
            for (size_t i = 0; i < G_N_ELEMENTS(sys_cas); i++) {
                if (g_file_test(sys_cas[i], G_FILE_TEST_IS_REGULAR)) {
                    ca_path = g_strdup(sys_cas[i]);
                    break;
                }
            }
#ifdef __linux__
            if (!ca_path) {
                char buf[4096];
                ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
                if (n > 0) {
                    buf[n] = '\0';
                    const char *del = " (deleted)";
                    size_t dlen = strlen(del);
                    if ((size_t)n > dlen && g_str_has_suffix(buf, del)) {
                        buf[(size_t)n - dlen] = '\0';
                    }
                    g_autofree char *dir = g_path_get_dirname(buf);
                    g_autofree char *cand = g_build_filename(dir, "ca-bundle.crt", NULL);
                    if (g_file_test(cand, G_FILE_TEST_IS_REGULAR)) {
                        ca_path = g_steal_pointer(&cand);
                    }
                }
            }
#endif
            g_once_init_leave(&ca_once, 1);
        }
        if (ca_path) {
            curl_easy_setopt(curl, CURLOPT_CAINFO, ca_path);
        }
    }
#endif
}

static GMutex g_curl_share_locks[CURL_LOCK_DATA_LAST + 1];
static CURLSH *g_llm_curl_share = NULL;

static void curl_share_lock_cb(CURL *handle, curl_lock_data data, curl_lock_access access,
                               void *userptr) {
    (void)handle;
    (void)access;
    (void)userptr;
    if ((size_t)data < G_N_ELEMENTS(g_curl_share_locks)) {
        g_mutex_lock(&g_curl_share_locks[data]);
    }
}

static void curl_share_unlock_cb(CURL *handle, curl_lock_data data, void *userptr) {
    (void)handle;
    (void)userptr;
    if ((size_t)data < G_N_ELEMENTS(g_curl_share_locks)) {
        g_mutex_unlock(&g_curl_share_locks[data]);
    }
}

void llm_ensure_curl_init(void) {
    static gsize inited = 0;
    if (g_once_init_enter(&inited)) {
        curl_global_init(CURL_GLOBAL_DEFAULT);
        for (size_t i = 0; i < G_N_ELEMENTS(g_curl_share_locks); i++) {
            g_mutex_init(&g_curl_share_locks[i]);
        }
        CURLSH *sh = curl_share_init();
        if (sh) {
            curl_share_setopt(sh, CURLSHOPT_LOCKFUNC, curl_share_lock_cb);
            curl_share_setopt(sh, CURLSHOPT_UNLOCKFUNC, curl_share_unlock_cb);
            curl_share_setopt(sh, CURLSHOPT_SHARE, CURL_LOCK_DATA_CONNECT);
            curl_share_setopt(sh, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
            curl_share_setopt(sh, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
            g_llm_curl_share = sh;
        }
        g_once_init_leave(&inited, 1);
    }
}

static CURLSH *get_llm_curl_share(void) {
    llm_ensure_curl_init();
    return g_llm_curl_share;
}

static char *truncate_utf8(const char *s, size_t max_bytes) {
    if (!s) {
        return g_strdup("");
    }
    g_autofree char *valid = g_utf8_make_valid(s, -1);
    g_strstrip(valid);
    size_t len = strlen(valid);
    if (len <= max_bytes) {
        return g_steal_pointer(&valid);
    }
    const char *p = valid;
    const char *end = valid + max_bytes;
    while (*p && p < end) {
        const char *next = g_utf8_next_char(p);
        if (next > end) {
            break;
        }
        p = next;
    }
    g_autofree char *prefix = g_strndup(valid, (size_t)(p - valid));
    return g_strconcat(prefix, "…", NULL);
}

static const char *json_nonempty_str(JsonObject *obj, const char *member) {
    if (!obj || !json_object_has_member(obj, member) ||
        json_object_get_null_member(obj, member)) {
        return NULL;
    }
    JsonNode *node = json_object_get_member(obj, member);
    if (!node || !JSON_NODE_HOLDS_VALUE(node) ||
        json_node_get_value_type(node) != G_TYPE_STRING) {
        return NULL;
    }
    const char *s = json_node_get_string(node);
    if (!s) {
        return NULL;
    }
    for (const char *p = s; *p; p++) {
        if (!g_ascii_isspace(*p)) {
            return s;
        }
    }
    return NULL;
}

static char *strip_html_error(const char *html) {
    // Prefer <title> if present (e.g. Cloudflare 502 Bad Gateway / 503).
    const char *t_open = NULL;
    g_autofree char *low = g_ascii_strdown(html, -1);
    const char *tpos = strstr(low, "<title");
    if (tpos) {
        const char *gt = strchr(tpos, '>');
        if (gt) {
            t_open = html + (gt - low) + 1;
            const char *tclose = strstr(low + (gt - low) + 1, "</title>");
            if (tclose && (tclose - low) > (gt - low) + 1) {
                g_autofree char *title =
                    g_strndup(t_open, (size_t)((html + (tclose - low)) - t_open));
                g_strstrip(title);
                if (*title) {
                    return truncate_utf8(title, 280);
                }
            }
        }
    }
    GString *out = g_string_new(NULL);
    bool in_tag = false;
    bool prev_space = true;
    for (const char *p = html; *p && out->len < 400; p++) {
        if (*p == '<') {
            in_tag = true;
            continue;
        }
        if (*p == '>') {
            in_tag = false;
            if (!prev_space) {
                g_string_append_c(out, ' ');
                prev_space = true;
            }
            continue;
        }
        if (!in_tag) {
            if (g_ascii_isspace(*p)) {
                if (!prev_space) {
                    g_string_append_c(out, ' ');
                    prev_space = true;
                }
            } else {
                g_string_append_c(out, *p);
                prev_space = false;
            }
        }
    }
    g_autofree char *raw = g_string_free(out, false);
    return truncate_utf8(raw, 280);
}

static bool is_generic_provider_msg(const char *msg) {
    if (!msg || !*msg) {
        return true;
    }
    static const char *const generic[] = {
        "provider returned error", "internal server error", "too many requests",
        "bad request",             "service unavailable",   "rate limit exceeded",
        "rate limited",            "request failed",        "unknown error",
    };
    for (size_t i = 0; i < G_N_ELEMENTS(generic); i++) {
        if (g_ascii_strcasecmp(msg, generic[i]) == 0) {
            return true;
        }
    }
    return false;
}

static char *unwrap_error_raw(const char *raw, int depth) {
    if (!raw || !*raw || depth > 2) {
        return NULL;
    }
    g_autofree char *t = g_strstrip(g_strdup(raw));
    if (!*t) {
        return NULL;
    }
    if (t[0] == '{') {
        g_autoptr(JsonParser) p = json_parser_new();
        if (json_parser_load_from_data(p, t, -1, NULL)) {
            JsonNode *root = json_parser_get_root(p);
            if (root && JSON_NODE_HOLDS_OBJECT(root)) {
                JsonObject *obj = json_node_get_object(root);
                const char *inner = NULL;
                if (json_object_has_member(obj, "error") &&
                    !json_object_get_null_member(obj, "error")) {
                    JsonNode *en = json_object_get_member(obj, "error");
                    if (en && JSON_NODE_HOLDS_OBJECT(en)) {
                        JsonObject *eo = json_node_get_object(en);
                        inner = json_nonempty_str(eo, "message");
                        if ((!inner || is_generic_provider_msg(inner)) &&
                            json_object_has_member(eo, "metadata") &&
                            !json_object_get_null_member(eo, "metadata")) {
                            JsonNode *mn = json_object_get_member(eo, "metadata");
                            if (mn && JSON_NODE_HOLDS_OBJECT(mn)) {
                                JsonObject *mo = json_node_get_object(mn);
                                const char *mraw = json_nonempty_str(mo, "raw");
                                if (mraw) {
                                    char *sub = unwrap_error_raw(mraw, depth + 1);
                                    if (sub) {
                                        return sub;
                                    }
                                }
                                const char *mmsg = json_nonempty_str(mo, "message");
                                if (mmsg && !is_generic_provider_msg(mmsg)) {
                                    return truncate_utf8(mmsg, 300);
                                }
                            }
                        }
                    } else {
                        inner = json_nonempty_str(obj, "error");
                    }
                }
                if (!inner) {
                    inner = json_nonempty_str(obj, "message");
                }
                if (!inner) {
                    inner = json_nonempty_str(obj, "detail");
                }
                if (inner && *inner) {
                    return truncate_utf8(inner, 300);
                }
            }
        }
    }
    return truncate_utf8(t, 300);
}

char *llm_extract_error_message(const char *body) {
    if (!body || !*body) {
        return g_strdup("request failed");
    }
    g_autofree char *trimmed = g_strstrip(g_strdup(body));
    if (!*trimmed) {
        return g_strdup("request failed");
    }
    g_autoptr(JsonParser) parser = json_parser_new();
    if (json_parser_load_from_data(parser, trimmed, -1, NULL)) {
        JsonNode *root = json_parser_get_root(parser);
        if (root && JSON_NODE_HOLDS_OBJECT(root)) {
            JsonObject *obj = json_node_get_object(root);
            const char *msg = NULL;
            const char *meta_raw = NULL;
            const char *meta_msg = NULL;
            if (json_object_has_member(obj, "error") &&
                !json_object_get_null_member(obj, "error")) {
                JsonNode *en = json_object_get_member(obj, "error");
                if (en && JSON_NODE_HOLDS_OBJECT(en)) {
                    JsonObject *eobj = json_node_get_object(en);
                    msg = json_nonempty_str(eobj, "message");
                    if (json_object_has_member(eobj, "metadata") &&
                        !json_object_get_null_member(eobj, "metadata")) {
                        JsonNode *mn = json_object_get_member(eobj, "metadata");
                        if (mn && JSON_NODE_HOLDS_OBJECT(mn)) {
                            JsonObject *mo = json_node_get_object(mn);
                            meta_raw = json_nonempty_str(mo, "raw");
                            meta_msg = json_nonempty_str(mo, "message");
                        }
                    }
                } else {
                    msg = json_nonempty_str(obj, "error");
                }
            }
            if (!msg) {
                msg = json_nonempty_str(obj, "message");
            }
            if (!msg) {
                msg = json_nonempty_str(obj, "Message");
            }
            if (!msg) {
                msg = json_nonempty_str(obj, "detail");
            }
            if (!msg && json_object_has_member(obj, "errors") &&
                !json_object_get_null_member(obj, "errors")) {
                JsonNode *arrn = json_object_get_member(obj, "errors");
                if (arrn && JSON_NODE_HOLDS_ARRAY(arrn)) {
                    JsonArray *arr = json_node_get_array(arrn);
                    if (arr && json_array_get_length(arr) > 0) {
                        JsonNode *first = json_array_get_element(arr, 0);
                        if (first && JSON_NODE_HOLDS_OBJECT(first)) {
                            msg = json_nonempty_str(json_node_get_object(first), "message");
                        }
                    }
                }
            }
            if ((!msg || is_generic_provider_msg(msg)) && meta_raw) {
                char *unwrapped = unwrap_error_raw(meta_raw, 0);
                if (unwrapped && !is_generic_provider_msg(unwrapped)) {
                    return unwrapped;
                }
                g_free(unwrapped);
            }
            if ((!msg || is_generic_provider_msg(msg)) && meta_msg &&
                !is_generic_provider_msg(meta_msg)) {
                return truncate_utf8(meta_msg, 300);
            }
            if (msg) {
                return truncate_utf8(msg, 300);
            }
            if (meta_raw) {
                char *unwrapped = unwrap_error_raw(meta_raw, 0);
                if (unwrapped) {
                    return unwrapped;
                }
            }
        }
    }
    if (g_regex_match_simple("^\\s*(?:<!doctype\\s+html|<html\\b)", trimmed,
                             G_REGEX_CASELESS, 0)) {
        g_autofree char *html_msg = strip_html_error(trimmed);
        if (html_msg && *html_msg) {
            return g_steal_pointer(&html_msg);
        }
    }
    return truncate_utf8(trimmed, 300);
}

static void add_code(GPtrArray *codes, const char *s, bool aws_normalize) {
    if (!s || !*s) {
        return;
    }
    g_autofree char *tmp = g_strdup(s);
    if (aws_normalize) {
        char *colon = strchr(tmp, ':');
        if (colon) {
            *colon = '\0';
        }
        char *hash = strrchr(tmp, '#');
        if (hash) {
            memmove(tmp, hash + 1, strlen(hash + 1) + 1);
        }
    }
    g_strstrip(tmp);
    if (!*tmp) {
        return;
    }
    g_ptr_array_add(codes, g_ascii_strdown(tmp, -1));
}

static void collect_json_codes(GPtrArray *codes, const char *raw) {
    if (!raw || !*raw) {
        return;
    }
    g_autoptr(JsonParser) parser = json_parser_new();
    if (!json_parser_load_from_data(parser, raw, -1, NULL)) {
        return;
    }
    JsonNode *root = json_parser_get_root(parser);
    if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
        return;
    }
    JsonObject *obj = json_node_get_object(root);
    add_code(codes, json_nonempty_str(obj, "code"), true);
    add_code(codes, json_nonempty_str(obj, "__type"), true);
    add_code(codes, json_nonempty_str(obj, "error_type"), false);

    if (json_object_has_member(obj, "error") && !json_object_get_null_member(obj, "error")) {
        JsonNode *en = json_object_get_member(obj, "error");
        if (en && JSON_NODE_HOLDS_OBJECT(en)) {
            JsonObject *err = json_node_get_object(en);
            add_code(codes, json_nonempty_str(err, "code"), false);
            add_code(codes, json_nonempty_str(err, "type"), false);
            add_code(codes, json_nonempty_str(err, "status"), false);
            add_code(codes, json_nonempty_str(err, "error_type"), false);
            if (json_object_has_member(err, "details") &&
                !json_object_get_null_member(err, "details")) {
                JsonNode *dn = json_object_get_member(err, "details");
                if (dn && JSON_NODE_HOLDS_ARRAY(dn)) {
                    JsonArray *arr = json_node_get_array(dn);
                    for (guint i = 0; i < json_array_get_length(arr); i++) {
                        JsonNode *el = json_array_get_element(arr, i);
                        if (el && JSON_NODE_HOLDS_OBJECT(el)) {
                            add_code(codes, json_nonempty_str(json_node_get_object(el), "reason"),
                                     false);
                        }
                    }
                }
            }
            if (json_object_has_member(err, "innererror") &&
                !json_object_get_null_member(err, "innererror")) {
                JsonNode *in = json_object_get_member(err, "innererror");
                if (in && JSON_NODE_HOLDS_OBJECT(in)) {
                    add_code(codes, json_nonempty_str(json_node_get_object(in), "code"), false);
                }
            }
            if (json_object_has_member(err, "metadata") &&
                !json_object_get_null_member(err, "metadata")) {
                JsonNode *mn = json_object_get_member(err, "metadata");
                if (mn && JSON_NODE_HOLDS_OBJECT(mn)) {
                    add_code(codes, json_nonempty_str(json_node_get_object(mn), "error_type"),
                             false);
                }
            }
        }
    }
    if (json_object_has_member(obj, "response") && !json_object_get_null_member(obj, "response")) {
        JsonNode *rn = json_object_get_member(obj, "response");
        if (rn && JSON_NODE_HOLDS_OBJECT(rn)) {
            JsonObject *resp = json_node_get_object(rn);
            add_code(codes, json_nonempty_str(resp, "error_type"), false);
            if (json_object_has_member(resp, "error") &&
                !json_object_get_null_member(resp, "error")) {
                JsonNode *ren = json_object_get_member(resp, "error");
                if (ren && JSON_NODE_HOLDS_OBJECT(ren)) {
                    add_code(codes, json_nonempty_str(json_node_get_object(ren), "code"), false);
                }
            }
        }
    }
    if (json_object_has_member(obj, "exception") &&
        !json_object_get_null_member(obj, "exception")) {
        JsonNode *xn = json_object_get_member(obj, "exception");
        if (xn && JSON_NODE_HOLDS_OBJECT(xn)) {
            add_code(codes, json_nonempty_str(json_node_get_object(xn), "type"), false);
        }
    }
}

static bool has_code(GPtrArray *codes, const char *target) {
    for (guint i = 0; i < codes->len; i++) {
        if (g_str_equal(codes->pdata[i], target)) {
            return true;
        }
    }
    return false;
}

static bool has_code_in(GPtrArray *codes, const char *const *set, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (has_code(codes, set[i])) {
            return true;
        }
    }
    return false;
}

static bool matches_any_ci(const char *text, const char *const *patterns, size_t n) {
    if (!text || !*text) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (g_regex_match_simple(patterns[i], text, G_REGEX_CASELESS, 0)) {
            return true;
        }
    }
    return false;
}

static bool is_context_overflow_text(const char *text) {
    static const char *const exclusions[] = {
        "^(?:throttling error|service unavailable):",
        "rate[-_\\s]?limit",
        "too many requests",
        "\\brequest size exceeds the limit of\\b",
        "\\brequest bodies must be at most\\b",
        "max[_ ]tokens must be less than",
        "too many tokens(?: per day)?, please wait",
    };
    if (matches_any_ci(text, exclusions, G_N_ELEMENTS(exclusions))) {
        return false;
    }
    static const char *const patterns[] = {
        "prompt is too long",
        "input is too long for (?:the )?(?:requested|selected) model",
        "too large for the model'?s configured input limit",
        "input tokens exceeds? the model'?s? context limit",
        "exceeded this model context window limit",
        "exceeds the context window",
        "exceeds (?:the )?(?:model'?s )?maximum context length",
        "input token count.*exceeds the maximum",
        "number of input tokens exceeds maximum length",
        "tokens in request more than max tokens allowed",
        "maximum prompt length is \\d+",
        "reduce the length of the messages",
        "requested input length \\d+ exceeds maximum input length",
        "maximum context length is \\d+ tokens",
        "exceeds (?:the )?maximum allowed input length",
        "input(?: \\(\\d+ tokens\\))? is longer than the model'?s context length",
        "exceeds the limit of \\d+",
        "exceeds the available context size",
        "greater than the context length",
        "`inputs` tokens \\+ `max_new_tokens` must be <= \\d+",
        "context window exceeds limit",
        "context window exceeded",
        "exceeded model token limit",
        "context[_ ]length[_ ]exceeded",
        "context length is only \\d+ tokens",
        "input length.*exceeds.*context length",
        "prompt (?:too long|exceeds max length|超长)",
        "too large for model with \\d+ maximum context length",
        "prompt has [\\d,]+ tokens?, but the configured context size is [\\d,]+ tokens?",
        "model_context_window_exceeded",
        "range of input length should be",
        "too many tokens",
        "token limit exceeded",
        "^4(?:00|13)\\s*(?:status code)?\\s*\\(no body\\)",
    };
    return matches_any_ci(text, patterns, G_N_ELEMENTS(patterns));
}

static bool is_payload_too_large_text(const char *text) {
    static const char *const patterns[] = {
        "request entity too large",
        "payload too large",
        "request too large",
        "\\bdecoded body exceeds \\d+ bytes\\b",
        "\\brequest bodies must be at most\\b",
        "\\bmessage size \\(\\d+ bytes\\) exceeds [\\d.]+\\s*mb limit\\b",
        "\\brequest body(?: is)? too large\\b",
        "\\brequest size exceeds the limit of\\b",
        "\\bexceeds the body size limit\\b",
        "\\brequest exceeds the maximum (?:size|number of bytes)\\b",
        "\\buse a smaller request size\\b",
    };
    return matches_any_ci(text, patterns, G_N_ELEMENTS(patterns));
}

static bool is_media_limit_text(const char *text) {
    static const char *const patterns[] = {
        "\\btoo many (?:images?|pdfs?|videos?|audios?|media files?)\\b(?!\\s*(?:pages?|tokens?|pixels?|px|bytes?))",
        "\\btoo much media\\b",
        "\\b(?:image|pdf|video|audio) count exceeds (?:the )?(?:max(?:imum)?|limit)\\b",
        "\\brequest contains \\d+ (?:images?|pdfs?|videos?|audios?),?\\s*exceeding (?:the )?(?:max(?:imum)?|limit)\\b",
        "\\b(?:images?|pdfs?|videos?|audios?) exceed(?:s|ed)? the api limit\\b",
        "\\ba request may include (?:one|\\d+) (?:images?|pdfs?|videos?|audios?)\\b",
    };
    return matches_any_ci(text, patterns, G_N_ELEMENTS(patterns));
}

LlmErrorKind llm_classify_error(long http_status, const char *message, const char *raw_body,
                                const char *amzn_errortype, bool *retryable_out) {
    const char *msg = message ? message : "";
    const char *body = raw_body ? raw_body : "";
    g_autoptr(GPtrArray) codes = g_ptr_array_new_with_free_func(g_free);
    collect_json_codes(codes, body);
    collect_json_codes(codes, msg);
    if (amzn_errortype && *amzn_errortype) {
        add_code(codes, amzn_errortype, true);
    }
    // OpenCode Zen gateway prefix: `Provider: [code] message`
    g_autoptr(GRegex) gw_re = g_regex_new("^[^:\\n]+: \\[([A-Za-z0-9_.-]+)\\]", 0, 0, NULL);
    g_autoptr(GMatchInfo) gw_mi = NULL;
    if (gw_re && g_regex_match(gw_re, msg, 0, &gw_mi)) {
        g_autofree char *gcode = g_match_info_fetch(gw_mi, 1);
        add_code(codes, gcode, false);
    }

    g_autofree char *text =
        (*msg && *body) ? g_strdup_printf("%s\n%s", msg, body) : g_strdup(*msg ? msg : body);
    bool client_scoped = (http_status == 0) || (http_status >= 400 && http_status < 500);
    bool is_throttle_code = has_code(codes, "throttlingexception");

    static const char *const media_codes[] = {"too_many_images", "too_many_videos",
                                              "too_many_pdfs", "too_many_audios"};
    static const char *const quota_codes[] = {
        "insufficient_quota", "usage_not_included", "billing_error", "gousagelimiterror",
        "budgetlimiterror", "freeusagelimiterror", "creditlimitexceeded"};
    static const char *const auth_codes[] = {"authentication_error", "permission_error",
                                             "permission_denied", "api_key_invalid"};
    static const char *const server_codes[] = {
        "api_error", "internal_error", "internalserverexception", "modelstreamerrorexception",
        "overloaded_error", "server_error", "server_is_overloaded", "slow_down",
        "serviceunavailableexception"};
    static const char *const invalid_codes[] = {"model_not_found", "invalid_prompt",
                                                "invalid_request", "invalid_request_error",
                                                "validationexception"};
    static const char *const policy_codes[] = {
        "content_filter", "content_moderation", "responsibleaipolicyviolation",
        "content_policy_violation", "image_content_policy_violation", "cyber_policy",
        "refusal", "datainspectionfailed", "moderation_blocked", "safety",
        "prohibited_content", "blocklist", "image_safety", "content_blocked",
        "sensitive_words_detected"};

    LlmErrorKind kind = LLM_ERR_UNKNOWN;
    bool retryable = true;

    bool media_status =
        (http_status == 0 || http_status == 400 || http_status == 413 || http_status == 422);
    if (media_status && !is_throttle_code &&
        (has_code_in(codes, media_codes, G_N_ELEMENTS(media_codes)) || is_media_limit_text(text))) {
        kind = LLM_ERR_MEDIA_LIMIT;
        retryable = false;
    } else if (http_status != 429 && !is_throttle_code &&
               (has_code(codes, "request_too_large") ||
                has_code(codes, "user_request_timeout") || is_payload_too_large_text(text))) {
        kind = LLM_ERR_PAYLOAD_TOO_LARGE;
        retryable = false;
    } else if (client_scoped &&
               (has_code(codes, "context_length_exceeded") ||
                has_code(codes, "model_context_window_exceeded") ||
                (http_status != 429 && !is_throttle_code && is_context_overflow_text(text)))) {
        kind = LLM_ERR_CONTEXT_OVERFLOW;
        retryable = false;
    } else if (http_status == 413) {
        kind = LLM_ERR_PAYLOAD_TOO_LARGE;
        retryable = false;
    } else if (client_scoped && http_status != 429 &&
               g_regex_match_simple("invalid \\W?signature\\W? in \\W?thinking\\W? block", msg,
                                    G_REGEX_CASELESS, 0)) {
        kind = LLM_ERR_INVALID_REQUEST;
        retryable = false;
    } else if (has_code_in(codes, policy_codes, G_N_ELEMENTS(policy_codes)) ||
               (client_scoped &&
                g_regex_match_simple(
                    "violating our usage policy|blocked by content filtering policy|"
                    "content[-_\\s]?policy|rejected (?:as a result of our|by the) safety system|"
                    "detected potentially unsafe or sensitive content|"
                    "rejected in accordance with our terms of use",
                    msg, G_REGEX_CASELESS, 0))) {
        kind = LLM_ERR_CONTENT_POLICY;
        retryable = false;
    } else if (http_status == 402 || has_code_in(codes, quota_codes, G_N_ELEMENTS(quota_codes)) ||
               (http_status == 429 &&
                g_regex_match_simple(
                    "insufficient[-_\\s]?(?:quota|balance)|budget exceeded|usage limit|"
                    "package has expired|plan does not yet include",
                    text, G_REGEX_CASELESS, 0)) ||
               (http_status == 429 &&
                ((g_regex_match_simple("quota[-_\\s]?exceeded", text, G_REGEX_CASELESS, 0) &&
                  !g_regex_match_simple("token_quota_exceeded", text, G_REGEX_CASELESS, 0)) ||
                 (g_regex_match_simple("limit exhausted", text, G_REGEX_CASELESS, 0) &&
                  !g_regex_match_simple("rate[-_\\s]?limit exhausted", text, G_REGEX_CASELESS, 0))))) {
        kind = LLM_ERR_QUOTA;
        retryable = false;
    } else if (http_status == 401 || http_status == 403 ||
               has_code_in(codes, auth_codes, G_N_ELEMENTS(auth_codes)) ||
               (http_status == 400 &&
                g_regex_match_simple("incorrect api key provided", text, G_REGEX_CASELESS, 0))) {
        kind = LLM_ERR_AUTH;
        retryable = false;
    } else {
        bool rate_code = is_throttle_code || has_code(codes, "too_many_requests");
        for (guint i = 0; !rate_code && i < codes->len; i++) {
            if (strstr(codes->pdata[i], "rate_limit")) {
                rate_code = true;
            }
        }
        if (http_status == 429 || rate_code ||
            g_regex_match_simple(
                "rate increased too quickly|rate[-_\\s]?limit|too[_\\s]?many[_\\s]?requests", text,
                G_REGEX_CASELESS, 0)) {
            kind = LLM_ERR_RATE_LIMIT;
            retryable = true;
        } else {
            bool srv_code = has_code_in(codes, server_codes, G_N_ELEMENTS(server_codes));
            for (guint i = 0; !srv_code && i < codes->len; i++) {
                const char *c = codes->pdata[i];
                if (strstr(c, "exhausted") || strstr(c, "unavailable")) {
                    srv_code = true;
                }
            }
            bool no_invalid_code = !has_code_in(codes, invalid_codes, G_N_ELEMENTS(invalid_codes));
            bool srv_text = g_regex_match_simple(
                "\\b(?:try again|(?:please |you can )?retry (?:the |this |your )?request|"
                "try (?:the |this |your )?request again|(?:currently |temporarily )?at capacity|"
                "overloaded|temporarily unavailable|service[-_\\s]?unavailable|"
                "(?:server|internal)[-_\\s]?error|server (?:is )?busy|"
                "provider returned (?:an )?error|resource[-_\\s]?exhausted|"
                "upstream (?:connect|connection|request)|request buffer limit while retrying upstream)\\b",
                text, G_REGEX_CASELESS, 0);
            if (http_status == 408 || http_status == 409 || http_status >= 500 ||
                ((http_status == 0 || http_status < 400) &&
                 ((no_invalid_code && srv_text) || srv_code))) {
                kind = LLM_ERR_SERVER;
                retryable = true;
            } else if (!no_invalid_code || (http_status >= 400 && http_status < 500)) {
                kind = LLM_ERR_INVALID_REQUEST;
                retryable = false;
            }
        }
    }

    if (retryable_out) {
        *retryable_out = retryable;
    }
    return kind;
}

int llm_parse_retry_after_ms(const char *header_name, const char *header_val) {
    if (!header_name || !header_val) {
        return -1;
    }
    g_autofree char *name = g_ascii_strdown(header_name, -1);
    g_autofree char *val = g_strstrip(g_strdup(header_val));
    if (!*val) {
        return -1;
    }
    if (g_str_equal(name, "retry-after-ms")) {
        char *end = NULL;
        gint64 ms = g_ascii_strtoll(val, &end, 10);
        if (end && *end == '\0' && ms >= 0) {
            return (int)MIN(ms, (gint64)RETRY_AFTER_MAX_MS);
        }
        return -1;
    }
    if (g_str_equal(name, "retry-after")) {
        char *end = NULL;
        double secs = g_ascii_strtod(val, &end);
        if (end && *end == '\0' && secs >= 0.0) {
            double ms = secs * 1000.0;
            return (int)MIN(ms, (double)RETRY_AFTER_MAX_MS);
        }
        time_t target = curl_getdate(val, NULL);
        if (target != (time_t)-1) {
            time_t now = time(NULL);
            gint64 diff_ms = (gint64)(target - now) * 1000;
            if (diff_ms < 0) {
                diff_ms = 0;
            }
            return (int)MIN(diff_ms, (gint64)RETRY_AFTER_MAX_MS);
        }
    }
    return -1;
}

static const char *error_kind_label(LlmErrorKind kind) {
    switch (kind) {
    case LLM_ERR_AUTH: return "Auth error";
    case LLM_ERR_QUOTA: return "Quota exceeded";
    case LLM_ERR_CONTENT_POLICY: return "Content policy";
    case LLM_ERR_CONTEXT_OVERFLOW: return "Context too long";
    case LLM_ERR_PAYLOAD_TOO_LARGE: return "Payload too large";
    case LLM_ERR_MEDIA_LIMIT: return "Media limit";
    case LLM_ERR_INVALID_REQUEST: return "Invalid request";
    case LLM_ERR_RATE_LIMIT: return "Rate limited";
    case LLM_ERR_SERVER: return "Server error";
    case LLM_ERR_TRANSPORT: return "Network error";
    case LLM_ERR_CONFIG: return "Configuration error";
    case LLM_ERR_CANCELLED: return "Cancelled";
    case LLM_ERR_NONE:
    case LLM_ERR_UNKNOWN:
    default: return "Provider error";
    }
}

static char *format_http_error(LlmErrorKind kind, long status, const char *msg) {
    const char *lbl = error_kind_label(kind);
    if (status > 0) {
        return g_strdup_printf("%s (HTTP %ld): %s", lbl, status, msg && *msg ? msg : "request failed");
    }
    return g_strdup_printf("%s: %s", lbl, msg && *msg ? msg : "request failed");
}

typedef enum { LLM_PROTO_OPENAI = 0, LLM_PROTO_ANTHROPIC, LLM_PROTO_GOOGLE } LlmProto;

static LlmProto proto_from_cfg(const ColoConfig *cfg) {
    if (config_is_anthropic(cfg)) {
        return LLM_PROTO_ANTHROPIC;
    }
    if (config_is_google(cfg)) {
        return LLM_PROTO_GOOGLE;
    }
    return LLM_PROTO_OPENAI;
}

static bool parse_data_uri(const char *url, char **mime_out, const char **b64_out) {
    if (!url || !g_str_has_prefix(url, "data:")) {
        return false;
    }
    const char *semi = strstr(url + 5, ";base64,");
    if (!semi || semi == url + 5) {
        return false;
    }
    const char *b64 = semi + strlen(";base64,");
    if (!*b64) {
        return false;
    }
    *mime_out = g_strndup(url + 5, (size_t)(semi - (url + 5)));
    *b64_out = b64;
    return true;
}

static char *json_builder_finish_str(JsonBuilder *b) {
    g_autoptr(JsonGenerator) gen = json_generator_new();
    JsonNode *root = json_builder_get_root(b);
    json_generator_set_root(gen, root);
    char *json_str = json_generator_to_data(gen, NULL);
    json_node_unref(root);
    return json_str;
}

static char *build_openai_payload(const ColoConfig *cfg, GPtrArray *messages,
                                  const char *prompt_cache_key, bool send_stream_opts,
                                  bool send_cache_key, bool send_effort,
                                  const char *effort_override, bool send_effort_none,
                                  bool send_disable_reasoning, bool use_max_completion_tokens,
                                  int max_tokens) {
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);

    json_builder_set_member_name(b, "model");
    json_builder_add_string_value(b, cfg->model);

    json_builder_set_member_name(b, "stream");
    json_builder_add_boolean_value(b, TRUE);

    if (max_tokens > 0) {
        json_builder_set_member_name(b, use_max_completion_tokens ? "max_completion_tokens"
                                                                  : "max_tokens");
        json_builder_add_int_value(b, max_tokens);
    }

    const char *eff = (effort_override && *effort_override) ? effort_override : cfg->effort;
    if (send_effort && eff && *eff && !g_str_equal(eff, "off")) {
        json_builder_set_member_name(b, "reasoning_effort");
        json_builder_add_string_value(b, eff);
    } else if (send_effort_none) {
        json_builder_set_member_name(b, "reasoning_effort");
        json_builder_add_string_value(b, "none");
    } else if (send_disable_reasoning) {
        json_builder_set_member_name(b, "reasoning");
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "enabled");
        json_builder_add_boolean_value(b, FALSE);
        json_builder_end_object(b);
    }

    if (send_cache_key && prompt_cache_key && *prompt_cache_key) {
        json_builder_set_member_name(b, "prompt_cache_key");
        json_builder_add_string_value(b, prompt_cache_key);
    }

    if (send_stream_opts) {
        json_builder_set_member_name(b, "stream_options");
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "include_usage");
        json_builder_add_boolean_value(b, TRUE);
        json_builder_end_object(b);
    }

    json_builder_set_member_name(b, "messages");
    json_builder_begin_array(b);
    for (guint i = 0; i < messages->len; i++) {
        const LlmMessage *m = messages->pdata[i];
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "role");
        json_builder_add_string_value(b, m->role);
        json_builder_set_member_name(b, "content");
        if (m->images && m->images->len > 0 && g_str_equal(m->role, "user")) {
            json_builder_begin_array(b);
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "type");
            json_builder_add_string_value(b, "text");
            json_builder_set_member_name(b, "text");
            json_builder_add_string_value(b, m->content ? m->content : "");
            json_builder_end_object(b);
            for (guint j = 0; j < m->images->len; j++) {
                const ToolImage *img = m->images->pdata[j];
                json_builder_begin_object(b);
                json_builder_set_member_name(b, "type");
                json_builder_add_string_value(b, "image_url");
                json_builder_set_member_name(b, "image_url");
                json_builder_begin_object(b);
                json_builder_set_member_name(b, "url");
                json_builder_add_string_value(b, img->url);
                if (img->detail && *img->detail) {
                    json_builder_set_member_name(b, "detail");
                    json_builder_add_string_value(b, img->detail);
                }
                json_builder_end_object(b);
                json_builder_end_object(b);
            }
            json_builder_end_array(b);
        } else {
            json_builder_add_string_value(b, m->content ? m->content : "");
        }
        json_builder_end_object(b);
    }
    json_builder_end_array(b);

    json_builder_end_object(b);
    return json_builder_finish_str(b);
}

static char *build_anthropic_payload(const ColoConfig *cfg, GPtrArray *messages,
                                     bool send_cache_control, bool send_effort,
                                     const char *effort_override, bool use_adaptive,
                                     int max_tokens) {
    g_autoptr(GString) sys = g_string_new(NULL);
    for (guint i = 0; i < messages->len; i++) {
        const LlmMessage *m = messages->pdata[i];
        if (g_str_equal(m->role, "system") && m->content && *m->content) {
            if (sys->len > 0) {
                g_string_append(sys, "\n\n");
            }
            g_string_append(sys, m->content);
        }
    }

    int eff_max = max_tokens > 0 ? max_tokens : 8192;
    int budget = 0;
    const char *adaptive_effort = NULL;
    const char *eff = (effort_override && *effort_override) ? effort_override : cfg->effort;
    if (send_effort && eff && *eff && !g_str_equal(eff, "off")) {
        if (use_adaptive) {
            if (g_str_equal(eff, "minimal")) {
                adaptive_effort = "low";
            } else if (g_str_equal(eff, "low") || g_str_equal(eff, "medium") ||
                       g_str_equal(eff, "high") || g_str_equal(eff, "xhigh") ||
                       g_str_equal(eff, "max")) {
                adaptive_effort = eff;
            } else {
                adaptive_effort = "medium";
            }
            if (eff_max <= 8192 &&
                (g_str_equal(adaptive_effort, "high") || g_str_equal(adaptive_effort, "xhigh") ||
                 g_str_equal(adaptive_effort, "max"))) {
                eff_max = 16384;
            }
        } else {
            if (g_str_equal(eff, "max")) {
                budget = 32768;
            } else if (g_str_equal(eff, "xhigh")) {
                budget = 24576;
            } else if (g_str_equal(eff, "high")) {
                budget = 16384;
            } else if (g_str_equal(eff, "medium")) {
                budget = 8192;
            } else if (g_str_equal(eff, "minimal")) {
                budget = 1024;
            } else {
                budget = 2048;
            }
            if (eff_max <= budget) {
                if (max_tokens > 0 && cfg->max_tokens <= 32768 && max_tokens == cfg->max_tokens) {
                    eff_max = budget + 8192;
                } else {
                    budget = eff_max > 2048 ? eff_max / 2 : 0;
                }
            }
        }
    }

    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);

    json_builder_set_member_name(b, "model");
    json_builder_add_string_value(b, cfg->model);

    json_builder_set_member_name(b, "stream");
    json_builder_add_boolean_value(b, TRUE);

    json_builder_set_member_name(b, "max_tokens");
    json_builder_add_int_value(b, eff_max);

    if (adaptive_effort) {
        json_builder_set_member_name(b, "thinking");
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "type");
        json_builder_add_string_value(b, "adaptive");
        json_builder_end_object(b);
        json_builder_set_member_name(b, "output_config");
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "effort");
        json_builder_add_string_value(b, adaptive_effort);
        json_builder_end_object(b);
    } else if (budget >= 1024) {
        json_builder_set_member_name(b, "thinking");
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "type");
        json_builder_add_string_value(b, "enabled");
        json_builder_set_member_name(b, "budget_tokens");
        json_builder_add_int_value(b, budget);
        json_builder_end_object(b);
    }

    if (sys->len > 0) {
        json_builder_set_member_name(b, "system");
        json_builder_begin_array(b);
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "type");
        json_builder_add_string_value(b, "text");
        json_builder_set_member_name(b, "text");
        json_builder_add_string_value(b, sys->str);
        if (send_cache_control) {
            json_builder_set_member_name(b, "cache_control");
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "type");
            json_builder_add_string_value(b, "ephemeral");
            json_builder_end_object(b);
        }
        json_builder_end_object(b);
        json_builder_end_array(b);
    }

    // Collect non-system indices grouped into alternating user/assistant turns.
    int last_user_idx = -1;
    for (guint i = 0; i < messages->len; i++) {
        const LlmMessage *m = messages->pdata[i];
        if (!g_str_equal(m->role, "system") && !g_str_equal(m->role, "assistant")) {
            last_user_idx = (int)i;
        }
    }

    json_builder_set_member_name(b, "messages");
    json_builder_begin_array(b);
    bool emitted_any = false;
    guint i = 0;
    while (i < messages->len) {
        const LlmMessage *m = messages->pdata[i];
        if (g_str_equal(m->role, "system")) {
            i++;
            continue;
        }
        const char *role = g_str_equal(m->role, "assistant") ? "assistant" : "user";
        if (!emitted_any && g_str_equal(role, "assistant")) {
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "role");
            json_builder_add_string_value(b, "user");
            json_builder_set_member_name(b, "content");
            json_builder_add_string_value(b, "Continue.");
            json_builder_end_object(b);
            emitted_any = true;
        }

        // Group consecutive messages with the same mapped role.
        guint end = i + 1;
        while (end < messages->len) {
            const LlmMessage *nm = messages->pdata[end];
            if (g_str_equal(nm->role, "system")) {
                end++;
                continue;
            }
            const char *nrole = g_str_equal(nm->role, "assistant") ? "assistant" : "user";
            if (!g_str_equal(nrole, role)) {
                break;
            }
            end++;
        }

        bool is_last_user_group = false;
        for (guint k = i; k < end; k++) {
            if ((int)k == last_user_idx) {
                is_last_user_group = true;
            }
        }

        json_builder_begin_object(b);
        json_builder_set_member_name(b, "role");
        json_builder_add_string_value(b, role);
        json_builder_set_member_name(b, "content");
        json_builder_begin_array(b);
        bool added_block = false;
        for (guint k = i; k < end; k++) {
            const LlmMessage *mk = messages->pdata[k];
            if (g_str_equal(mk->role, "system")) {
                continue;
            }
            bool is_final_in_group = true;
            for (guint r = k + 1; r < end; r++) {
                const LlmMessage *mr = messages->pdata[r];
                if (!g_str_equal(mr->role, "system")) {
                    is_final_in_group = false;
                    break;
                }
            }
            bool has_imgs = mk->images && mk->images->len > 0 && g_str_equal(role, "user");
            const char *txt = (mk->content && *mk->content) ? mk->content : (has_imgs ? "" : " ");
            if (*txt || !has_imgs) {
                json_builder_begin_object(b);
                json_builder_set_member_name(b, "type");
                json_builder_add_string_value(b, "text");
                json_builder_set_member_name(b, "text");
                json_builder_add_string_value(b, txt);
                if (send_cache_control && is_last_user_group && is_final_in_group && !has_imgs) {
                    json_builder_set_member_name(b, "cache_control");
                    json_builder_begin_object(b);
                    json_builder_set_member_name(b, "type");
                    json_builder_add_string_value(b, "ephemeral");
                    json_builder_end_object(b);
                }
                json_builder_end_object(b);
                added_block = true;
            }
            if (has_imgs) {
                for (guint j = 0; j < mk->images->len; j++) {
                    const ToolImage *img = mk->images->pdata[j];
                    g_autofree char *mime = NULL;
                    const char *b64 = NULL;
                    json_builder_begin_object(b);
                    json_builder_set_member_name(b, "type");
                    json_builder_add_string_value(b, "image");
                    json_builder_set_member_name(b, "source");
                    json_builder_begin_object(b);
                    if (parse_data_uri(img->url, &mime, &b64)) {
                        json_builder_set_member_name(b, "type");
                        json_builder_add_string_value(b, "base64");
                        json_builder_set_member_name(b, "media_type");
                        json_builder_add_string_value(b, mime);
                        json_builder_set_member_name(b, "data");
                        json_builder_add_string_value(b, b64);
                    } else {
                        json_builder_set_member_name(b, "type");
                        json_builder_add_string_value(b, "url");
                        json_builder_set_member_name(b, "url");
                        json_builder_add_string_value(b, img->url ? img->url : "");
                    }
                    json_builder_end_object(b);
                    if (send_cache_control && is_last_user_group && is_final_in_group &&
                        j + 1 == mk->images->len) {
                        json_builder_set_member_name(b, "cache_control");
                        json_builder_begin_object(b);
                        json_builder_set_member_name(b, "type");
                        json_builder_add_string_value(b, "ephemeral");
                        json_builder_end_object(b);
                    }
                    json_builder_end_object(b);
                    added_block = true;
                }
            }
        }
        if (!added_block) {
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "type");
            json_builder_add_string_value(b, "text");
            json_builder_set_member_name(b, "text");
            json_builder_add_string_value(b, " ");
            json_builder_end_object(b);
        }
        json_builder_end_array(b);
        json_builder_end_object(b);
        emitted_any = true;
        i = end;
    }
    if (!emitted_any) {
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "role");
        json_builder_add_string_value(b, "user");
        json_builder_set_member_name(b, "content");
        json_builder_add_string_value(b, "Hello.");
        json_builder_end_object(b);
    }
    json_builder_end_array(b);
    json_builder_end_object(b);
    return json_builder_finish_str(b);
}

static char *build_google_payload(const ColoConfig *cfg, GPtrArray *messages, bool send_effort,
                                  const char *effort_override, bool use_thinking_level,
                                  int max_tokens) {
    g_autoptr(GString) sys = g_string_new(NULL);
    for (guint i = 0; i < messages->len; i++) {
        const LlmMessage *m = messages->pdata[i];
        if (g_str_equal(m->role, "system") && m->content && *m->content) {
            if (sys->len > 0) {
                g_string_append(sys, "\n\n");
            }
            g_string_append(sys, m->content);
        }
    }

    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);

    if (sys->len > 0) {
        json_builder_set_member_name(b, "systemInstruction");
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "parts");
        json_builder_begin_array(b);
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "text");
        json_builder_add_string_value(b, sys->str);
        json_builder_end_object(b);
        json_builder_end_array(b);
        json_builder_end_object(b);
    }

    json_builder_set_member_name(b, "contents");
    json_builder_begin_array(b);
    bool emitted_any = false;
    guint i = 0;
    while (i < messages->len) {
        const LlmMessage *m = messages->pdata[i];
        if (g_str_equal(m->role, "system")) {
            i++;
            continue;
        }
        const char *role = g_str_equal(m->role, "assistant") ? "model" : "user";
        guint end = i + 1;
        while (end < messages->len) {
            const LlmMessage *nm = messages->pdata[end];
            if (g_str_equal(nm->role, "system")) {
                end++;
                continue;
            }
            const char *nrole = g_str_equal(nm->role, "assistant") ? "model" : "user";
            if (!g_str_equal(nrole, role)) {
                break;
            }
            end++;
        }

        json_builder_begin_object(b);
        json_builder_set_member_name(b, "role");
        json_builder_add_string_value(b, role);
        json_builder_set_member_name(b, "parts");
        json_builder_begin_array(b);
        bool added_part = false;
        for (guint k = i; k < end; k++) {
            const LlmMessage *mk = messages->pdata[k];
            if (g_str_equal(mk->role, "system")) {
                continue;
            }
            if (mk->content && *mk->content) {
                json_builder_begin_object(b);
                json_builder_set_member_name(b, "text");
                json_builder_add_string_value(b, mk->content);
                json_builder_end_object(b);
                added_part = true;
            }
            if (mk->images && mk->images->len > 0 && g_str_equal(role, "user")) {
                for (guint j = 0; j < mk->images->len; j++) {
                    const ToolImage *img = mk->images->pdata[j];
                    g_autofree char *mime = NULL;
                    const char *b64 = NULL;
                    if (parse_data_uri(img->url, &mime, &b64)) {
                        json_builder_begin_object(b);
                        json_builder_set_member_name(b, "inlineData");
                        json_builder_begin_object(b);
                        json_builder_set_member_name(b, "mimeType");
                        json_builder_add_string_value(b, mime);
                        json_builder_set_member_name(b, "data");
                        json_builder_add_string_value(b, b64);
                        json_builder_end_object(b);
                        json_builder_end_object(b);
                        added_part = true;
                    }
                }
            }
        }
        if (!added_part) {
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "text");
            json_builder_add_string_value(b, " ");
            json_builder_end_object(b);
        }
        json_builder_end_array(b);
        json_builder_end_object(b);
        emitted_any = true;
        i = end;
    }
    if (!emitted_any) {
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "role");
        json_builder_add_string_value(b, "user");
        json_builder_set_member_name(b, "parts");
        json_builder_begin_array(b);
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "text");
        json_builder_add_string_value(b, "Hello.");
        json_builder_end_object(b);
        json_builder_end_array(b);
        json_builder_end_object(b);
    }
    json_builder_end_array(b);

    const char *eff = (effort_override && *effort_override) ? effort_override : cfg->effort;
    bool want_thinking = send_effort && eff && *eff && !g_str_equal(eff, "off");
    if (max_tokens > 0 || want_thinking) {
        json_builder_set_member_name(b, "generationConfig");
        json_builder_begin_object(b);
        if (max_tokens > 0) {
            json_builder_set_member_name(b, "maxOutputTokens");
            json_builder_add_int_value(b, max_tokens);
        }
        if (want_thinking) {
            ModelDbEntry db = {0};
            bool has_db = models_db_find(cfg->model, &db);
            json_builder_set_member_name(b, "thinkingConfig");
            json_builder_begin_object(b);
            json_builder_set_member_name(b, "includeThoughts");
            json_builder_add_boolean_value(b, TRUE);
            if (use_thinking_level) {
                const char *lvl = "MEDIUM";
                if (g_str_equal(eff, "minimal")) {
                    lvl = "MINIMAL";
                } else if (g_str_equal(eff, "low")) {
                    lvl = "LOW";
                } else if (g_str_equal(eff, "medium")) {
                    lvl = "MEDIUM";
                } else if (g_str_equal(eff, "xhigh") || g_str_equal(eff, "max")) {
                    bool high_only = has_db && (db.flags & MODEL_FLAG_EFFORT_HIGH) &&
                                     !(db.flags & MODEL_FLAG_EFFORT_XHIGH);
                    lvl = high_only ? "HIGH" : "XHIGH";
                } else {
                    lvl = "HIGH";
                }
                json_builder_set_member_name(b, "thinkingLevel");
                json_builder_add_string_value(b, lvl);
            } else {
                int budget = 8192;
                if (g_str_equal(eff, "max")) {
                    budget = 24576;
                } else if (g_str_equal(eff, "xhigh")) {
                    budget = 20480;
                } else if (g_str_equal(eff, "high")) {
                    budget = 16384;
                } else if (g_str_equal(eff, "medium")) {
                    budget = 8192;
                } else if (g_str_equal(eff, "minimal")) {
                    budget = 1024;
                } else {
                    budget = 2048;
                }
                json_builder_set_member_name(b, "thinkingBudget");
                json_builder_add_int_value(b, budget);
            }
            json_builder_end_object(b);
        }
        json_builder_end_object(b);
    }

    json_builder_end_object(b);
    return json_builder_finish_str(b);
}

static char *build_chat_payload(LlmProto proto, const ColoConfig *cfg, GPtrArray *messages,
                                const char *prompt_cache_key, bool send_stream_opts,
                                bool send_cache_key, bool send_effort,
                                const char *effort_override, bool send_effort_none,
                                bool send_disable_reasoning, bool use_adaptive,
                                bool use_thinking_level, bool use_max_completion_tokens,
                                int max_tokens) {
    if (proto == LLM_PROTO_ANTHROPIC) {
        return build_anthropic_payload(cfg, messages, send_cache_key, send_effort, effort_override,
                                       use_adaptive, max_tokens);
    }
    if (proto == LLM_PROTO_GOOGLE) {
        return build_google_payload(cfg, messages, send_effort, effort_override,
                                    use_thinking_level, max_tokens);
    }
    return build_openai_payload(cfg, messages, prompt_cache_key, send_stream_opts, send_cache_key,
                                send_effort, effort_override, send_effort_none,
                                send_disable_reasoning, use_max_completion_tokens, max_tokens);
}

typedef struct {
    LlmProto proto;
    GString *line_buf;
    GString *raw_error;
    GString *sse_error_raw;
    GString *amzn_errortype;
    GString *content;
    GString *reasoning;
    LlmUsage usage;
    Finish finish;
    long sse_error_status;
    int retry_after_ms;
    bool got_sse;
    bool saw_finish;
    bool saw_done;
    bool next_event_is_error;
    bool cancelled;
    const LlmCallbacks *cb;
} StreamState;

static void parse_usage_obj(JsonObject *u, LlmUsage *out) {
    if (!u) {
        return;
    }
    if (json_object_has_member(u, "prompt_tokens") && !json_object_get_null_member(u, "prompt_tokens")) {
        out->prompt_tokens = (int)json_object_get_int_member(u, "prompt_tokens");
    }
    if (json_object_has_member(u, "completion_tokens") &&
        !json_object_get_null_member(u, "completion_tokens")) {
        out->completion_tokens = (int)json_object_get_int_member(u, "completion_tokens");
    }
    if (json_object_has_member(u, "total_tokens") && !json_object_get_null_member(u, "total_tokens")) {
        out->total_tokens = (int)json_object_get_int_member(u, "total_tokens");
    }
    if (json_object_has_member(u, "prompt_cache_hit_tokens") &&
        !json_object_get_null_member(u, "prompt_cache_hit_tokens")) {
        out->cached_tokens = (int)json_object_get_int_member(u, "prompt_cache_hit_tokens");
    }
    if (json_object_has_member(u, "cache_read_input_tokens") &&
        !json_object_get_null_member(u, "cache_read_input_tokens")) {
        int v = (int)json_object_get_int_member(u, "cache_read_input_tokens");
        if (v > out->cached_tokens) {
            out->cached_tokens = v;
        }
    }
    if (json_object_has_member(u, "prompt_tokens_details") &&
        !json_object_get_null_member(u, "prompt_tokens_details")) {
        JsonObject *d = json_object_get_object_member(u, "prompt_tokens_details");
        if (d && json_object_has_member(d, "cached_tokens") &&
            !json_object_get_null_member(d, "cached_tokens")) {
            int v = (int)json_object_get_int_member(d, "cached_tokens");
            if (v > out->cached_tokens) {
                out->cached_tokens = v;
            }
        }
    }
    if (json_object_has_member(u, "completion_tokens_details") &&
        !json_object_get_null_member(u, "completion_tokens_details")) {
        JsonObject *d = json_object_get_object_member(u, "completion_tokens_details");
        if (d && json_object_has_member(d, "reasoning_tokens") &&
            !json_object_get_null_member(d, "reasoning_tokens")) {
            out->reasoning_tokens = (int)json_object_get_int_member(d, "reasoning_tokens");
        }
    }
}

static Finish map_finish_reason(const char *fr) {
    if (!fr || !*fr) {
        return UNKNOWN;
    }
    if (g_ascii_strcasecmp(fr, "stop") == 0 || g_ascii_strcasecmp(fr, "end_turn") == 0 ||
        g_ascii_strcasecmp(fr, "stop_sequence") == 0 || g_ascii_strcasecmp(fr, "tool_use") == 0) {
        return COMPLETE;
    }
    if (g_ascii_strcasecmp(fr, "length") == 0 || g_ascii_strcasecmp(fr, "max_tokens") == 0) {
        return LENGTH;
    }
    if (g_ascii_strcasecmp(fr, "content_filter") == 0 || g_ascii_strcasecmp(fr, "refusal") == 0 ||
        g_ascii_strcasecmp(fr, "safety") == 0 || g_ascii_strcasecmp(fr, "recitation") == 0 ||
        g_ascii_strcasecmp(fr, "blocklist") == 0 ||
        g_ascii_strcasecmp(fr, "prohibited_content") == 0 || g_ascii_strcasecmp(fr, "spii") == 0) {
        return FILTER;
    }
    return COMPLETE;
}

static void parse_anthropic_usage_obj(JsonObject *u, LlmUsage *out) {
    if (!u) {
        return;
    }
    int base_in = 0, cache_read = 0, cache_create = 0;
    bool got_in = false;
    if (json_object_has_member(u, "input_tokens") && !json_object_get_null_member(u, "input_tokens")) {
        base_in = (int)json_object_get_int_member(u, "input_tokens");
        got_in = true;
    }
    if (json_object_has_member(u, "cache_read_input_tokens") &&
        !json_object_get_null_member(u, "cache_read_input_tokens")) {
        cache_read = (int)json_object_get_int_member(u, "cache_read_input_tokens");
        if (cache_read > out->cached_tokens) {
            out->cached_tokens = cache_read;
        }
        got_in = true;
    }
    if (json_object_has_member(u, "cache_creation_input_tokens") &&
        !json_object_get_null_member(u, "cache_creation_input_tokens")) {
        cache_create = (int)json_object_get_int_member(u, "cache_creation_input_tokens");
        got_in = true;
    }
    if (got_in) {
        out->prompt_tokens = base_in + cache_read + cache_create;
    }
    if (json_object_has_member(u, "output_tokens") &&
        !json_object_get_null_member(u, "output_tokens")) {
        out->completion_tokens = (int)json_object_get_int_member(u, "output_tokens");
    }
    out->total_tokens = out->prompt_tokens + out->completion_tokens;
}

static void parse_google_usage_obj(JsonObject *u, LlmUsage *out) {
    if (!u) {
        return;
    }
    if (json_object_has_member(u, "promptTokenCount") &&
        !json_object_get_null_member(u, "promptTokenCount")) {
        out->prompt_tokens = (int)json_object_get_int_member(u, "promptTokenCount");
    }
    if (json_object_has_member(u, "candidatesTokenCount") &&
        !json_object_get_null_member(u, "candidatesTokenCount")) {
        out->completion_tokens = (int)json_object_get_int_member(u, "candidatesTokenCount");
    }
    if (json_object_has_member(u, "totalTokenCount") &&
        !json_object_get_null_member(u, "totalTokenCount")) {
        out->total_tokens = (int)json_object_get_int_member(u, "totalTokenCount");
    } else {
        out->total_tokens = out->prompt_tokens + out->completion_tokens;
    }
    if (json_object_has_member(u, "cachedContentTokenCount") &&
        !json_object_get_null_member(u, "cachedContentTokenCount")) {
        int v = (int)json_object_get_int_member(u, "cachedContentTokenCount");
        if (v > out->cached_tokens) {
            out->cached_tokens = v;
        }
    }
    if (json_object_has_member(u, "thoughtsTokenCount") &&
        !json_object_get_null_member(u, "thoughtsTokenCount")) {
        out->reasoning_tokens = (int)json_object_get_int_member(u, "thoughtsTokenCount");
    }
}

static void handle_anthropic_sse_obj(StreamState *st, JsonObject *obj, const char *raw) {
    const char *type = json_nonempty_str(obj, "type");
    if (!type) {
        return;
    }
    if (g_str_equal(type, "error")) {
        if (st->sse_error_raw->len == 0) {
            g_string_append(st->sse_error_raw, raw);
        }
        return;
    }
    if (g_str_equal(type, "message_start")) {
        if (json_object_has_member(obj, "message") && !json_object_get_null_member(obj, "message")) {
            JsonObject *msg = json_object_get_object_member(obj, "message");
            if (msg && json_object_has_member(msg, "usage") &&
                !json_object_get_null_member(msg, "usage")) {
                parse_anthropic_usage_obj(json_object_get_object_member(msg, "usage"), &st->usage);
            }
        }
        return;
    }
    if (g_str_equal(type, "content_block_delta")) {
        if (json_object_has_member(obj, "delta") && !json_object_get_null_member(obj, "delta")) {
            JsonObject *delta = json_object_get_object_member(obj, "delta");
            const char *dtype = json_nonempty_str(delta, "type");
            if (dtype && g_str_equal(dtype, "text_delta")) {
                if (json_object_has_member(delta, "text") &&
                    !json_object_get_null_member(delta, "text")) {
                    const char *cc = json_object_get_string_member(delta, "text");
                    if (cc && *cc) {
                        size_t clen = strlen(cc);
                        g_string_append_len(st->content, cc, (gssize)clen);
                        if (st->cb && st->cb->on_content) {
                            st->cb->on_content(cc, clen, st->cb->userdata);
                        }
                    }
                }
            } else if (dtype && g_str_equal(dtype, "thinking_delta")) {
                if (json_object_has_member(delta, "thinking") &&
                    !json_object_get_null_member(delta, "thinking")) {
                    const char *rc = json_object_get_string_member(delta, "thinking");
                    if (rc && *rc) {
                        size_t rlen = strlen(rc);
                        g_string_append_len(st->reasoning, rc, (gssize)rlen);
                        if (st->cb && st->cb->on_reasoning) {
                            st->cb->on_reasoning(rc, rlen, st->cb->userdata);
                        }
                    }
                }
            }
        }
        return;
    }
    if (g_str_equal(type, "message_delta")) {
        if (json_object_has_member(obj, "usage") && !json_object_get_null_member(obj, "usage")) {
            parse_anthropic_usage_obj(json_object_get_object_member(obj, "usage"), &st->usage);
        }
        if (json_object_has_member(obj, "delta") && !json_object_get_null_member(obj, "delta")) {
            JsonObject *delta = json_object_get_object_member(obj, "delta");
            const char *sr = json_nonempty_str(delta, "stop_reason");
            if (sr) {
                st->finish = map_finish_reason(sr);
                st->saw_finish = true;
            }
        }
        return;
    }
    if (g_str_equal(type, "message_stop")) {
        st->saw_finish = true;
    }
}

static void handle_google_sse_obj(StreamState *st, JsonObject *obj) {
    if (json_object_has_member(obj, "usageMetadata") &&
        !json_object_get_null_member(obj, "usageMetadata")) {
        parse_google_usage_obj(json_object_get_object_member(obj, "usageMetadata"), &st->usage);
    }
    if (!json_object_has_member(obj, "candidates") ||
        json_object_get_null_member(obj, "candidates")) {
        return;
    }
    JsonArray *cands = json_object_get_array_member(obj, "candidates");
    guint n = json_array_get_length(cands);
    for (guint i = 0; i < n; i++) {
        JsonObject *cand = json_array_get_object_element(cands, i);
        if (!cand) {
            continue;
        }
        if (json_object_has_member(cand, "content") &&
            !json_object_get_null_member(cand, "content")) {
            JsonObject *content = json_object_get_object_member(cand, "content");
            if (content && json_object_has_member(content, "parts") &&
                !json_object_get_null_member(content, "parts")) {
                JsonArray *parts = json_object_get_array_member(content, "parts");
                guint np = json_array_get_length(parts);
                for (guint j = 0; j < np; j++) {
                    JsonObject *part = json_array_get_object_element(parts, j);
                    if (!part || !json_object_has_member(part, "text") ||
                        json_object_get_null_member(part, "text")) {
                        continue;
                    }
                    const char *txt = json_object_get_string_member(part, "text");
                    if (!txt || !*txt) {
                        continue;
                    }
                    bool is_thought = json_object_has_member(part, "thought") &&
                                      !json_object_get_null_member(part, "thought") &&
                                      json_object_get_boolean_member(part, "thought");
                    size_t tlen = strlen(txt);
                    if (is_thought) {
                        g_string_append_len(st->reasoning, txt, (gssize)tlen);
                        if (st->cb && st->cb->on_reasoning) {
                            st->cb->on_reasoning(txt, tlen, st->cb->userdata);
                        }
                    } else {
                        g_string_append_len(st->content, txt, (gssize)tlen);
                        if (st->cb && st->cb->on_content) {
                            st->cb->on_content(txt, tlen, st->cb->userdata);
                        }
                    }
                }
            }
        }
        const char *fr = json_nonempty_str(cand, "finishReason");
        if (fr) {
            st->finish = map_finish_reason(fr);
            st->saw_finish = true;
        }
    }
}

static void handle_sse_json(StreamState *st, const char *data) {
    g_autoptr(JsonParser) parser = json_parser_new();
    if (!json_parser_load_from_data(parser, data, -1, NULL)) {
        return;
    }
    JsonNode *root = json_parser_get_root(parser);
    if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
        return;
    }
    JsonObject *obj = json_node_get_object(root);
    if (st->next_event_is_error ||
        (json_object_has_member(obj, "error") && !json_object_get_null_member(obj, "error"))) {
        if (st->sse_error_raw->len == 0) {
            g_string_append(st->sse_error_raw, data);
        }
        if (json_object_has_member(obj, "error") && !json_object_get_null_member(obj, "error")) {
            JsonNode *en = json_object_get_member(obj, "error");
            if (en && JSON_NODE_HOLDS_OBJECT(en)) {
                JsonObject *eobj = json_node_get_object(en);
                if (json_object_has_member(eobj, "code") &&
                    !json_object_get_null_member(eobj, "code")) {
                    JsonNode *cn = json_object_get_member(eobj, "code");
                    if (cn && JSON_NODE_HOLDS_VALUE(cn) &&
                        json_node_get_value_type(cn) == G_TYPE_INT64) {
                        gint64 code_num = json_node_get_int(cn);
                        if (code_num >= 400 && code_num < 600) {
                            st->sse_error_status = (long)code_num;
                        }
                    }
                }
            }
        }
        return;
    }
    if (st->proto == LLM_PROTO_ANTHROPIC) {
        handle_anthropic_sse_obj(st, obj, data);
        return;
    }
    if (st->proto == LLM_PROTO_GOOGLE) {
        handle_google_sse_obj(st, obj);
        return;
    }
    if (json_object_has_member(obj, "usage") && !json_object_get_null_member(obj, "usage")) {
        parse_usage_obj(json_object_get_object_member(obj, "usage"), &st->usage);
    }
    if (!json_object_has_member(obj, "choices") || json_object_get_null_member(obj, "choices")) {
        return;
    }
    JsonArray *choices = json_object_get_array_member(obj, "choices");
    guint n = json_array_get_length(choices);
    for (guint i = 0; i < n; i++) {
        JsonObject *ch = json_array_get_object_element(choices, i);
        if (!ch) {
            continue;
        }
        if (json_object_has_member(ch, "error") && !json_object_get_null_member(ch, "error")) {
            if (st->sse_error_raw->len == 0) {
                g_string_append(st->sse_error_raw, data);
            }
            return;
        }
        if (json_object_has_member(ch, "delta") && !json_object_get_null_member(ch, "delta")) {
            JsonObject *delta = json_object_get_object_member(ch, "delta");
            const char *rc = NULL;
            if (json_object_has_member(delta, "reasoning_content") &&
                !json_object_get_null_member(delta, "reasoning_content")) {
                rc = json_object_get_string_member(delta, "reasoning_content");
            } else if (json_object_has_member(delta, "reasoning") &&
                       !json_object_get_null_member(delta, "reasoning")) {
                rc = json_object_get_string_member(delta, "reasoning");
            }
            if (rc && *rc) {
                size_t rlen = strlen(rc);
                g_string_append_len(st->reasoning, rc, (gssize)rlen);
                if (st->cb && st->cb->on_reasoning) {
                    st->cb->on_reasoning(rc, rlen, st->cb->userdata);
                }
            }
            if (json_object_has_member(delta, "content") &&
                !json_object_get_null_member(delta, "content")) {
                const char *cc = json_object_get_string_member(delta, "content");
                if (cc && *cc) {
                    size_t clen = strlen(cc);
                    g_string_append_len(st->content, cc, (gssize)clen);
                    if (st->cb && st->cb->on_content) {
                        st->cb->on_content(cc, clen, st->cb->userdata);
                    }
                }
            }
        }
        if (json_object_has_member(ch, "finish_reason") &&
            !json_object_get_null_member(ch, "finish_reason")) {
            const char *fr = json_object_get_string_member(ch, "finish_reason");
            if (fr && *fr) {
                st->finish = map_finish_reason(fr);
                st->saw_finish = true;
            }
        }
    }
}

static void process_sse_line(StreamState *st, char *line) {
    g_strstrip(line);
    if (!*line) {
        st->next_event_is_error = false;
        return;
    }
    if (g_str_has_prefix(line, "event:")) {
        char *ev = line + 6;
        while (*ev == ' ') {
            ev++;
        }
        st->next_event_is_error = g_str_equal(ev, "error");
        return;
    }
    if (g_str_has_prefix(line, "data:")) {
        st->got_sse = true;
        char *data = line + 5;
        while (*data == ' ') {
            data++;
        }
        if (g_str_equal(data, "[DONE]")) {
            st->saw_done = true;
            st->next_event_is_error = false;
            return;
        }
        handle_sse_json(st, data);
        st->next_event_is_error = false;
    }
}

static size_t stream_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    StreamState *st = userdata;
    size_t n = size * nmemb;
    if (st->cb && st->cb->should_cancel && st->cb->should_cancel(st->cb->userdata)) {
        st->cancelled = true;
        return 0;
    }
    if (!st->got_sse) {
        // Buffer non-streaming JSON responses up to 4 MiB; truncate only for error diagnostics.
        const size_t cap = 4u * 1024u * 1024u;
        if (st->raw_error->len < cap) {
            g_string_append_len(st->raw_error, ptr, (gssize)MIN(n, cap - st->raw_error->len));
        }
    } else if (st->raw_error->len < 4096) {
        g_string_append_len(st->raw_error, ptr, (gssize)MIN(n, 4096 - st->raw_error->len));
    }
    g_string_append_len(st->line_buf, ptr, (gssize)n);
    char *nl;
    while ((nl = strchr(st->line_buf->str, '\n')) != NULL) {
        size_t len = (size_t)(nl - st->line_buf->str);
        g_autofree char *line = g_strndup(st->line_buf->str, len);
        g_string_erase(st->line_buf, 0, (gssize)(len + 1));
        process_sse_line(st, line);
    }
    return n;
}

static int stream_xfer_cb(void *userdata, curl_off_t dltotal, curl_off_t dlnow,
                          curl_off_t ultotal, curl_off_t ulnow) {
    (void)dltotal;
    (void)dlnow;
    (void)ultotal;
    (void)ulnow;
    StreamState *st = userdata;
    if (st->cb && st->cb->should_cancel && st->cb->should_cancel(st->cb->userdata)) {
        st->cancelled = true;
        return 1;
    }
    return 0;
}

static size_t stream_header_cb(char *buffer, size_t size, size_t nitems, void *userdata) {
    StreamState *st = userdata;
    size_t total = size * nitems;
    if (total == 0) {
        return 0;
    }
    g_autofree char *line = g_strndup(buffer, total);
    char *colon = strchr(line, ':');
    if (colon) {
        *colon = '\0';
        char *name = g_strstrip(line);
        char *val = g_strstrip(colon + 1);
        if (g_ascii_strcasecmp(name, "retry-after-ms") == 0) {
            int ms = llm_parse_retry_after_ms(name, val);
            if (ms >= 0) {
                st->retry_after_ms = ms;
            }
        } else if (g_ascii_strcasecmp(name, "retry-after") == 0) {
            int ms = llm_parse_retry_after_ms(name, val);
            if (ms >= 0 && st->retry_after_ms < 0) {
                st->retry_after_ms = ms;
            }
        } else if (g_ascii_strcasecmp(name, "x-amzn-errortype") == 0) {
            g_string_assign(st->amzn_errortype, val);
        }
    }
    return total;
}

static bool is_retryable_curl_code(CURLcode rc) {
    switch (rc) {
    case CURLE_UNSUPPORTED_PROTOCOL:
    case CURLE_URL_MALFORMAT:
    case CURLE_SSL_CACERT_BADFILE:
    case CURLE_PEER_FAILED_VERIFICATION:
    case CURLE_SSL_CERTPROBLEM:
    case CURLE_SSL_CIPHER:
        return false;
    default:
        return true;
    }
}

static LlmResponse *run_stream_attempt(LlmProto proto, const ColoConfig *cfg, const char *url,
                                       const char *payload, const LlmCallbacks *cb,
                                       CURLcode *curl_rc_out) {
    CURL *curl = curl_easy_init();
    LlmResponse *resp = g_new0(LlmResponse, 1);
    resp->finish = UNKNOWN;
    resp->retry_after_ms = -1;
    if (curl_rc_out) {
        *curl_rc_out = CURLE_OK;
    }
    if (!curl) {
        resp->error = g_strdup("Failed to initialize libcurl");
        resp->error_kind = LLM_ERR_TRANSPORT;
        resp->finish = STREAM_ERROR;
        return resp;
    }
    llm_configure_curl_ssl(curl);
    CURLSH *sh = get_llm_curl_share();
    if (sh) {
        curl_easy_setopt(curl, CURLOPT_SHARE, sh);
    }
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
#ifdef CURLOPT_TCP_KEEPIDLE
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPIDLE, 30L);
#endif
#ifdef CURLOPT_TCP_KEEPINTVL
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPINTVL, 15L);
#endif
    StreamState st = {
        .proto = proto,
        .line_buf = g_string_new(NULL),
        .raw_error = g_string_new(NULL),
        .sse_error_raw = g_string_new(NULL),
        .amzn_errortype = g_string_new(NULL),
        .content = g_string_new(NULL),
        .reasoning = g_string_new(NULL),
        .finish = UNKNOWN,
        .retry_after_ms = -1,
        .cb = cb,
    };

    struct curl_slist *headers = NULL;
    headers = curl_slist_append(headers, "Content-Type: application/json");
    headers = curl_slist_append(headers, "Accept: text/event-stream");
    g_autofree char *auth = NULL;
    if (proto == LLM_PROTO_ANTHROPIC) {
        headers = curl_slist_append(headers, "anthropic-version: 2023-06-01");
        if (cfg->api_key && *cfg->api_key) {
            auth = g_strdup_printf("x-api-key: %s", cfg->api_key);
            headers = curl_slist_append(headers, auth);
        }
    } else if (proto == LLM_PROTO_GOOGLE) {
        if (cfg->api_key && *cfg->api_key) {
            auth = g_strdup_printf("x-goog-api-key: %s", cfg->api_key);
            headers = curl_slist_append(headers, auth);
        }
    } else if (cfg->api_key && *cfg->api_key) {
        auth = g_strdup_printf("Authorization: Bearer %s", cfg->api_key);
        headers = curl_slist_append(headers, auth);
    }

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    const char *custom_ua = config_effective_user_agent(cfg);
    if (custom_ua && *custom_ua) {
        curl_easy_setopt(curl, CURLOPT_USERAGENT, custom_ua);
    }
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, payload);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)strlen(payload));
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, stream_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &st);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, stream_header_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &st);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, stream_xfer_cb);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &st);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 20L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 180L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    CURLcode rc = curl_easy_perform(curl);
    if (curl_rc_out) {
        *curl_rc_out = rc;
    }
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &resp->http_status);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (!st.cancelled && st.line_buf->len > 0) {
        process_sse_line(&st, st.line_buf->str);
    }

    resp->cancelled = st.cancelled;
    resp->usage = st.usage;
    resp->retry_after_ms = st.retry_after_ms;
    resp->content = g_string_free(st.content, false);
    resp->reasoning = g_string_free(st.reasoning, false);

    if (st.cancelled) {
        resp->finish = STREAM_ERROR;
        resp->error_kind = LLM_ERR_CANCELLED;
        resp->error = g_strdup("Cancelled");
    } else if (rc != CURLE_OK) {
        resp->finish = STREAM_ERROR;
        resp->error_kind = LLM_ERR_TRANSPORT;
        resp->retryable = is_retryable_curl_code(rc);
        resp->error = g_strdup_printf("Network error: %s", curl_easy_strerror(rc));
    } else if (resp->http_status >= 400) {
        resp->finish = STREAM_ERROR;
        if (st.raw_error->len > 4096) {
            g_string_truncate(st.raw_error, 4096);
        }
        resp->raw_error = g_strdup(st.raw_error->str);
        g_autofree char *msg = llm_extract_error_message(st.raw_error->str);
        resp->error_kind = llm_classify_error(resp->http_status, msg, st.raw_error->str,
                                              st.amzn_errortype->str, &resp->retryable);
        resp->error = format_http_error(resp->error_kind, resp->http_status, msg);
    } else if (st.sse_error_raw->len > 0) {
        resp->finish = STREAM_ERROR;
        resp->raw_error = g_strdup(st.sse_error_raw->str);
        g_autofree char *msg = llm_extract_error_message(st.sse_error_raw->str);
        resp->error_kind = llm_classify_error(st.sse_error_status, msg, st.sse_error_raw->str,
                                              st.amzn_errortype->str, &resp->retryable);
        resp->error = format_http_error(resp->error_kind, st.sse_error_status, msg);
    } else if (!st.got_sse && st.raw_error->len > 0) {
        // Fallback: some non-streaming proxies return a single JSON object (or an error body).
        bool handled = false;
        g_autoptr(JsonParser) p = json_parser_new();
        if (json_parser_load_from_data(p, st.raw_error->str, -1, NULL)) {
            JsonNode *root = json_parser_get_root(p);
            if (root && JSON_NODE_HOLDS_OBJECT(root)) {
                JsonObject *obj = json_node_get_object(root);
                if (json_object_has_member(obj, "error") &&
                    !json_object_get_null_member(obj, "error")) {
                    resp->finish = STREAM_ERROR;
                    resp->raw_error = g_strdup(st.raw_error->str);
                    g_autofree char *msg = llm_extract_error_message(st.raw_error->str);
                    resp->error_kind = llm_classify_error(0, msg, st.raw_error->str,
                                                          st.amzn_errortype->str, &resp->retryable);
                    resp->error = format_http_error(resp->error_kind, 0, msg);
                    handled = true;
                } else if (proto == LLM_PROTO_ANTHROPIC && json_object_has_member(obj, "content") &&
                           !json_object_get_null_member(obj, "content")) {
                    if (json_object_has_member(obj, "usage") &&
                        !json_object_get_null_member(obj, "usage")) {
                        parse_anthropic_usage_obj(json_object_get_object_member(obj, "usage"),
                                                  &resp->usage);
                    }
                    JsonArray *arr = json_object_get_array_member(obj, "content");
                    if (arr) {
                        handled = true;
                        g_autoptr(GString) txt = g_string_new(NULL);
                        g_autoptr(GString) th = g_string_new(NULL);
                        for (guint i = 0; i < json_array_get_length(arr); i++) {
                            JsonObject *blk = json_array_get_object_element(arr, i);
                            const char *bt = json_nonempty_str(blk, "type");
                            if (bt && g_str_equal(bt, "text")) {
                                JsonNode *tn = json_object_has_member(blk, "text")
                                                   ? json_object_get_member(blk, "text")
                                                   : NULL;
                                if (tn && JSON_NODE_HOLDS_VALUE(tn) &&
                                    json_node_get_value_type(tn) == G_TYPE_STRING) {
                                    const char *ts = json_node_get_string(tn);
                                    if (ts) {
                                        g_string_append(txt, ts);
                                    }
                                }
                            } else if (bt && g_str_equal(bt, "thinking")) {
                                JsonNode *tn = json_object_has_member(blk, "thinking")
                                                   ? json_object_get_member(blk, "thinking")
                                                   : NULL;
                                if (tn && JSON_NODE_HOLDS_VALUE(tn) &&
                                    json_node_get_value_type(tn) == G_TYPE_STRING) {
                                    const char *ts = json_node_get_string(tn);
                                    if (ts) {
                                        g_string_append(th, ts);
                                    }
                                }
                            }
                        }
                        g_free(resp->content);
                        resp->content = g_strdup(txt->str);
                        g_free(resp->reasoning);
                        resp->reasoning = g_strdup(th->str);
                        if (cb && cb->on_reasoning && *resp->reasoning) {
                            cb->on_reasoning(resp->reasoning, strlen(resp->reasoning), cb->userdata);
                        }
                        if (cb && cb->on_content && *resp->content) {
                            cb->on_content(resp->content, strlen(resp->content), cb->userdata);
                        }
                        const char *sr = json_nonempty_str(obj, "stop_reason");
                        resp->finish = sr ? map_finish_reason(sr) : COMPLETE;
                    }
                } else if (proto == LLM_PROTO_GOOGLE && json_object_has_member(obj, "candidates") &&
                           !json_object_get_null_member(obj, "candidates")) {
                    StreamState tmp = {
                        .proto = LLM_PROTO_GOOGLE,
                        .content = g_string_new(NULL),
                        .reasoning = g_string_new(NULL),
                        .finish = UNKNOWN,
                        .cb = cb,
                    };
                    handle_google_sse_obj(&tmp, obj);
                    g_free(resp->content);
                    resp->content = g_string_free(tmp.content, false);
                    g_free(resp->reasoning);
                    resp->reasoning = g_string_free(tmp.reasoning, false);
                    resp->usage = tmp.usage;
                    resp->finish = tmp.saw_finish ? tmp.finish : COMPLETE;
                    handled = true;
                } else {
                    if (json_object_has_member(obj, "usage") &&
                        !json_object_get_null_member(obj, "usage")) {
                        parse_usage_obj(json_object_get_object_member(obj, "usage"), &resp->usage);
                    }
                    if (json_object_has_member(obj, "choices") &&
                        !json_object_get_null_member(obj, "choices")) {
                        JsonArray *arr = json_object_get_array_member(obj, "choices");
                        if (arr && json_array_get_length(arr) > 0) {
                            handled = true;
                            JsonObject *ch = json_array_get_object_element(arr, 0);
                            if (ch && json_object_has_member(ch, "message") &&
                                !json_object_get_null_member(ch, "message")) {
                                JsonObject *msg = json_object_get_object_member(ch, "message");
                                if (msg && json_object_has_member(msg, "content")) {
                                    JsonNode *cn = json_object_get_member(msg, "content");
                                    if (cn && JSON_NODE_HOLDS_VALUE(cn) &&
                                        json_node_get_value_type(cn) == G_TYPE_STRING) {
                                        const char *cs = json_node_get_string(cn);
                                        if (cs) {
                                            g_free(resp->content);
                                            resp->content = g_strdup(cs);
                                            if (cb && cb->on_content && *resp->content) {
                                                cb->on_content(resp->content, strlen(resp->content),
                                                               cb->userdata);
                                            }
                                        }
                                    }
                                }
                                if (msg && json_object_has_member(msg, "reasoning_content")) {
                                    JsonNode *rn = json_object_get_member(msg, "reasoning_content");
                                    if (rn && JSON_NODE_HOLDS_VALUE(rn) &&
                                        json_node_get_value_type(rn) == G_TYPE_STRING) {
                                        const char *rs = json_node_get_string(rn);
                                        if (rs) {
                                            g_free(resp->reasoning);
                                            resp->reasoning = g_strdup(rs);
                                        }
                                    }
                                }
                            }
                            if (ch && json_object_has_member(ch, "finish_reason") &&
                                !json_object_get_null_member(ch, "finish_reason")) {
                                st.finish = map_finish_reason(
                                    json_object_get_string_member(ch, "finish_reason"));
                                st.saw_finish = true;
                            }
                        }
                    }
                    if (handled) {
                        resp->finish = st.saw_finish ? st.finish : COMPLETE;
                    }
                }
            }
        }
        if (!handled) {
            resp->finish = STREAM_ERROR;
            resp->raw_error = g_strdup(st.raw_error->str);
            g_autofree char *msg = llm_extract_error_message(st.raw_error->str);
            resp->error_kind = llm_classify_error(0, msg, st.raw_error->str,
                                                  st.amzn_errortype->str, &resp->retryable);
            resp->error = format_http_error(resp->error_kind, 0, msg);
        }
    } else if (st.got_sse && !st.saw_finish && (!resp->content || !*resp->content) &&
               (!resp->reasoning || !*resp->reasoning)) {
        resp->finish = STREAM_ERROR;
        resp->error_kind = LLM_ERR_SERVER;
        resp->retryable = true;
        resp->error = g_strdup("Server error: Empty stream closed before completion");
    } else if (st.got_sse && !st.saw_finish && !st.saw_done) {
        resp->finish = STREAM_ERROR;
        resp->error_kind = LLM_ERR_TRANSPORT;
        resp->retryable = true;
        resp->error = g_strdup("Network error: Stream closed before completion");
    } else {
        resp->finish = st.saw_finish ? st.finish : COMPLETE;
    }

    g_string_free(st.line_buf, true);
    g_string_free(st.raw_error, true);
    g_string_free(st.sse_error_raw, true);
    g_string_free(st.amzn_errortype, true);
    return resp;
}

static bool err_mentions_ci(const LlmResponse *resp, const char *needle) {
    if (!resp) {
        return false;
    }
    const char *hay1 = resp->error ? resp->error : "";
    const char *hay2 = resp->raw_error ? resp->raw_error : "";
    g_autofree char *l1 = g_ascii_strdown(hay1, -1);
    g_autofree char *l2 = g_ascii_strdown(hay2, -1);
    g_autofree char *ln = g_ascii_strdown(needle, -1);
    return strstr(l1, ln) != NULL || strstr(l2, ln) != NULL;
}

static GMutex g_no_effort_lock;
static GHashTable *g_no_effort_models = NULL;                // "url\nmodel" -> set
static GHashTable *g_no_effort_none_models = NULL;           // "url\nmodel" -> set
static GHashTable *g_no_disable_reasoning_models = NULL;     // "url\nmodel" -> set
static GHashTable *g_anthropic_legacy_thinking_models = NULL;
static GHashTable *g_anthropic_adaptive_thinking_models = NULL;
static GHashTable *g_google_budget_thinking_models = NULL;
static GHashTable *g_google_level_thinking_models = NULL;
static GHashTable *g_openai_max_completion_models = NULL;
static GHashTable *g_openai_legacy_max_tokens_models = NULL;
static GHashTable *g_model_max_tokens_cap = NULL; // "url\nmodel" -> GINT_TO_POINTER(cap)

static int model_max_tokens_cap_get(const char *url, const char *model) {
    if (!url || !model) {
        return 0;
    }
    g_autofree char *key = g_strdup_printf("%s\n%s", url, model);
    g_mutex_lock(&g_no_effort_lock);
    int cap = g_model_max_tokens_cap ? GPOINTER_TO_INT(g_hash_table_lookup(g_model_max_tokens_cap, key)) : 0;
    g_mutex_unlock(&g_no_effort_lock);
    return cap;
}

static void model_max_tokens_cap_set(const char *url, const char *model, int cap) {
    if (!url || !model || cap <= 0) {
        return;
    }
    g_mutex_lock(&g_no_effort_lock);
    if (!g_model_max_tokens_cap) {
        g_model_max_tokens_cap = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    }
    g_autofree char *key = g_strdup_printf("%s\n%s", url, model);
    int existing = GPOINTER_TO_INT(g_hash_table_lookup(g_model_max_tokens_cap, key));
    if (existing == 0 || cap < existing) {
        if (existing != 0 || g_hash_table_size(g_model_max_tokens_cap) < 256) {
            g_hash_table_replace(g_model_max_tokens_cap, g_steal_pointer(&key), GINT_TO_POINTER(cap));
        }
    }
    g_mutex_unlock(&g_no_effort_lock);
}

int llm_effective_max_tokens(const ColoConfig *cfg, const char *url) {
    if (!cfg) {
        return 32768;
    }
    if (cfg->max_tokens_manual && cfg->max_tokens > 0) {
        int target = cfg->max_tokens;
        int cap = model_max_tokens_cap_get(url, cfg->model);
        if (cap > 0 && cap < target) {
            target = cap;
        }
        return target;
    }
    // Preserve explicit small budgets (title gen, aux reader, server limits, custom low caps).
    if (cfg->max_tokens > 0 && cfg->max_tokens < 32768) {
        return cfg->max_tokens;
    }
    int target = 32768;
    if (cfg->max_tokens > 32768) {
        target = cfg->max_tokens;
    } else {
        ModelDbEntry db = {0};
        bool has_db = (cfg->model && *cfg->model) && models_db_find(cfg->model, &db);
        if (has_db && db.max_output > 32768) {
            target = (int)MIN(db.max_output, 131072u);
        } else if (!has_db && cfg->effort && *cfg->effort && !g_str_equal(cfg->effort, "off")) {
            target = 65536;
        }
    }
    int cap = model_max_tokens_cap_get(url, cfg->model);
    if (cap > 0 && cap < target) {
        target = cap;
    }
    return target;
}

static bool proto_cache_has(GHashTable **tbl_p, const char *url, const char *model) {
    if (!tbl_p || !url || !model) {
        return false;
    }
    g_autofree char *key = g_strdup_printf("%s\n%s", url, model);
    g_mutex_lock(&g_no_effort_lock);
    bool found = *tbl_p && g_hash_table_contains(*tbl_p, key);
    g_mutex_unlock(&g_no_effort_lock);
    return found;
}

static void proto_cache_remove(GHashTable **tbl_p, const char *url, const char *model) {
    if (!tbl_p || !url || !model) {
        return;
    }
    g_autofree char *key = g_strdup_printf("%s\n%s", url, model);
    g_mutex_lock(&g_no_effort_lock);
    if (*tbl_p) {
        g_hash_table_remove(*tbl_p, key);
    }
    g_mutex_unlock(&g_no_effort_lock);
}

static void proto_cache_add(GHashTable **tbl_p, const char *url, const char *model) {
    if (!url || !model) {
        return;
    }
    g_mutex_lock(&g_no_effort_lock);
    if (!*tbl_p) {
        *tbl_p = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    }
    if (g_hash_table_size(*tbl_p) < 256) {
        g_hash_table_add(*tbl_p, g_strdup_printf("%s\n%s", url, model));
    }
    g_mutex_unlock(&g_no_effort_lock);
}

static bool is_no_effort_model(const char *url, const char *model) {
    return proto_cache_has(&g_no_effort_models, url, model);
}

static void remember_no_effort_model(const char *url, const char *model) {
    proto_cache_add(&g_no_effort_models, url, model);
}

static bool is_official_openai_url(const char *url) {
    if (!url || !*url) {
        return false;
    }
    g_autofree char *low = g_ascii_strdown(url, -1);
    return strstr(low, "api.openai.com") != NULL;
}

static bool initial_anthropic_adaptive(const char *url, const char *model) {
    if (proto_cache_has(&g_anthropic_adaptive_thinking_models, url, model)) {
        return true;
    }
    if (proto_cache_has(&g_anthropic_legacy_thinking_models, url, model)) {
        return false;
    }
    ModelDbEntry db = {0};
    if (models_db_find(model, &db)) {
        if (db.flags & MODEL_FLAG_ANY_EFFORT) {
            return true;
        }
        if (db.flags & MODEL_FLAG_BUDGET_TOKENS) {
            return false;
        }
    }
    g_autofree char *low = g_ascii_strdown(model ? model : "", -1);
    if (strstr(low, "claude-3") || strstr(low, "claude-4-0") || strstr(low, "claude-4-1") ||
        strstr(low, "claude-4.1") || strstr(low, "claude-4-5") || strstr(low, "claude-4.5") ||
        strstr(low, "claude-4-2025")) {
        return false;
    }
    return true;
}

static bool initial_google_thinking_level(const char *url, const char *model) {
    if (proto_cache_has(&g_google_level_thinking_models, url, model)) {
        return true;
    }
    if (proto_cache_has(&g_google_budget_thinking_models, url, model)) {
        return false;
    }
    ModelDbEntry db = {0};
    if (models_db_find(model, &db)) {
        if (db.flags & MODEL_FLAG_ANY_EFFORT) {
            return true;
        }
        if (db.flags & MODEL_FLAG_BUDGET_TOKENS) {
            return false;
        }
    }
    g_autofree char *low = g_ascii_strdown(model ? model : "", -1);
    if (strstr(low, "gemini-2.") || strstr(low, "gemini-1.")) {
        return false;
    }
    return true;
}

static bool initial_openai_max_completion(const char *url, const char *model) {
    if (proto_cache_has(&g_openai_max_completion_models, url, model)) {
        return true;
    }
    if (proto_cache_has(&g_openai_legacy_max_tokens_models, url, model)) {
        return false;
    }
    if (!is_official_openai_url(url)) {
        return false;
    }
    ModelDbEntry db = {0};
    if (models_db_find(model, &db)) {
        if (db.flags & MODEL_FLAG_NO_REASONING) {
            return false;
        }
        if (db.flags & MODEL_FLAG_REASONING) {
            return true;
        }
    }
    g_autofree char *low = g_ascii_strdown(model ? model : "", -1);
    const char *slash = strrchr(low, '/');
    const char *name = (slash && slash[1]) ? slash + 1 : low;
    return strstr(name, "gpt-5") != NULL || strstr(name, "gpt-6") != NULL ||
           g_str_has_prefix(name, "o1") || g_str_has_prefix(name, "o3") ||
           g_str_has_prefix(name, "o4");
}

static bool err_mentions_effort_or_thinking(const LlmResponse *resp) {
    return err_mentions_ci(resp, "reasoning_effort") || err_mentions_ci(resp, "reasoning") ||
           err_mentions_ci(resp, "thinking") || err_mentions_ci(resp, "think") ||
           err_mentions_ci(resp, "budget_tokens") || err_mentions_ci(resp, "effort");
}

static bool array_has_str_ci(GPtrArray *arr, const char *needle) {
    if (!arr || !needle) {
        return false;
    }
    for (guint i = 0; i < arr->len; i++) {
        if (arr->pdata[i] && g_ascii_strcasecmp(arr->pdata[i], needle) == 0) {
            return true;
        }
    }
    return false;
}

static char *resolve_initial_effort(const ColoConfig *cfg) {
    if (!cfg || !cfg->effort || !*cfg->effort || g_str_equal(cfg->effort, "off")) {
        return NULL;
    }
    g_autoptr(GPtrArray) levels = llm_supported_effort_levels(cfg);
    if (array_has_str_ci(levels, cfg->effort)) {
        return g_strdup(cfg->effort);
    }
    static const char *const fb_max[] = {"xhigh", "high", "medium", "low", NULL};
    static const char *const fb_xhigh[] = {"high", "max", "medium", "low", NULL};
    static const char *const fb_high[] = {"max", "xhigh", "medium", "low", NULL};
    static const char *const fb_medium[] = {"high", "low", "minimal", "max", NULL};
    static const char *const fb_minimal[] = {"low", "medium", "high", NULL};
    static const char *const fb_low[] = {"minimal", "medium", "high", NULL};
    const char *const *cands = NULL;
    if (g_str_equal(cfg->effort, "max")) {
        cands = fb_max;
    } else if (g_str_equal(cfg->effort, "xhigh")) {
        cands = fb_xhigh;
    } else if (g_str_equal(cfg->effort, "high")) {
        cands = fb_high;
    } else if (g_str_equal(cfg->effort, "medium")) {
        cands = fb_medium;
    } else if (g_str_equal(cfg->effort, "minimal")) {
        cands = fb_minimal;
    } else if (g_str_equal(cfg->effort, "low")) {
        cands = fb_low;
    }
    if (cands) {
        for (size_t i = 0; cands[i]; i++) {
            if (array_has_str_ci(levels, cands[i])) {
                return g_strdup(cands[i]);
            }
        }
    }
    return g_strdup(cfg->effort);
}

static const char *downgrade_effort_level(const char *cur) {
    if (!cur) {
        return NULL;
    }
    if (g_str_equal(cur, "max")) {
        return "xhigh";
    }
    if (g_str_equal(cur, "xhigh")) {
        return "high";
    }
    if (g_str_equal(cur, "medium")) {
        return "low";
    }
    if (g_str_equal(cur, "minimal")) {
        return "low";
    }
    return NULL;
}

static bool err_mentions_unknown_field(const LlmResponse *resp) {
    return err_mentions_ci(resp, "unknown") || err_mentions_ci(resp, "unrecognized") ||
           err_mentions_ci(resp, "additional") || err_mentions_ci(resp, "extra") ||
           err_mentions_ci(resp, "does not support") || err_mentions_ci(resp, "not supported") ||
           err_mentions_ci(resp, "unsupported");
}

static bool sleep_cancellable_with_retry_cb(const LlmCallbacks *cb, int attempt, int max_attempts,
                                            int delay_ms, const char *reason) {
    int remaining = delay_ms;
    int last_reported_sec = -1;
    if (cb && cb->on_retry) {
        cb->on_retry(attempt, max_attempts, remaining, reason, cb->userdata);
        last_reported_sec = (remaining + 999) / 1000;
    }
    while (remaining > 0) {
        if (cb && cb->should_cancel && cb->should_cancel(cb->userdata)) {
            return false;
        }
        int slice = MIN(remaining, 50);
        g_usleep((gulong)slice * 1000UL);
        remaining -= slice;
        if (cb && cb->on_retry && remaining > 0) {
            int sec = (remaining + 999) / 1000;
            if (sec != last_reported_sec) {
                last_reported_sec = sec;
                cb->on_retry(attempt, max_attempts, remaining, reason, cb->userdata);
            }
        }
    }
    return !(cb && cb->should_cancel && cb->should_cancel(cb->userdata));
}

static char *format_retry_reason(const LlmResponse *resp) {
    const char *lbl = error_kind_label(resp->error_kind);
    const char *raw = resp->error ? resp->error : "";
    g_autofree char *prefix =
        resp->http_status > 0 ? g_strdup_printf("%s (HTTP %ld): ", lbl, resp->http_status)
                              : g_strdup_printf("%s: ", lbl);
    const char *detail = g_str_has_prefix(raw, prefix) ? raw + strlen(prefix) : raw;
    g_autoptr(GString) clean = g_string_new(NULL);
    bool last_sp = true;
    for (const char *p = detail; *p; p++) {
        if (*p == '\r' || *p == '\n' || *p == '\t' || *p == ' ') {
            if (!last_sp) {
                g_string_append_c(clean, ' ');
                last_sp = true;
            }
        } else {
            g_string_append_c(clean, *p);
            last_sp = false;
        }
    }
    g_strstrip(clean->str);
    clean->len = strlen(clean->str);
    if (clean->len > 0 && g_ascii_strcasecmp(clean->str, "request failed") != 0 &&
        g_ascii_strcasecmp(clean->str, lbl) != 0) {
        g_autofree char *short_d = truncate_utf8(clean->str, 140);
        return resp->http_status > 0
                   ? g_strdup_printf("%s (%ld): %s", lbl, resp->http_status, short_d)
                   : g_strdup_printf("%s: %s", lbl, short_d);
    }
    return resp->http_status > 0 ? g_strdup_printf("%s (%ld)", lbl, resp->http_status)
                                 : g_strdup(lbl);
}

static const char *utf8_tail_slice(const char *s, size_t len, size_t max_bytes) {
    if (!s || len <= max_bytes) {
        return s ? s : "";
    }
    const char *p = s + (len - max_bytes);
    const char *end = s + len;
    while (p < end && (((unsigned char)*p & 0xC0) == 0x80)) {
        p++;
    }
    return p;
}

static bool is_utf8_lead_or_ascii(unsigned char b) {
    return (b & 0xC0) != 0x80;
}

size_t llm_continuation_overlap_len(const char *prev, size_t prev_len,
                                    const char *cont, size_t cont_len) {
    if (!prev || !cont || prev_len == 0 || cont_len == 0) {
        return 0;
    }
    const char *tail = utf8_tail_slice(prev, prev_len, 2048);
    size_t tail_len = (size_t)((prev + prev_len) - tail);
    if (tail_len == 0) {
        return 0;
    }

    size_t max_len = MIN(tail_len, cont_len);
    size_t best = 0;

    for (size_t len = max_len; len >= 2; len--) {
        size_t pos = tail_len - len;
        if (!is_utf8_lead_or_ascii((unsigned char)tail[pos])) {
            continue;
        }
        if (memcmp(tail + pos, cont, len) != 0) {
            continue;
        }
        if (len >= 4) {
            best = len;
            break;
        }
        bool starts_line = (pos == 0 || tail[pos - 1] == '\n');
        bool ends_line = (tail[tail_len - 1] == '\n');
        if (starts_line && ends_line) {
            best = len;
            break;
        }
    }

    if (cont_len > 1 && cont[0] == '\n' && tail[tail_len - 1] != '\n') {
        const char *c2 = cont + 1;
        size_t c2_len = cont_len - 1;
        size_t m2 = MIN(tail_len, c2_len);
        for (size_t len = m2; len >= 8; len--) {
            size_t pos = tail_len - len;
            if (!is_utf8_lead_or_ascii((unsigned char)tail[pos])) {
                continue;
            }
            if (memcmp(tail + pos, c2, len) == 0) {
                if (1 + len > best) {
                    best = 1 + len;
                }
                break;
            }
        }
    }

    return best;
}

typedef struct {
    GString *acc_content;
    GString *acc_reasoning;
    const LlmCallbacks *orig_cb;
    bool is_content_cont;
    bool stitch_done;
    char *prev_tail;
    size_t prev_tail_len;
    GString *overlap_buf;
    bool reasoning_sep_emitted;
} ContStreamBridge;

static bool overlap_can_extend(const char *tail, size_t tail_len, const char *buf, size_t buf_len) {
    if (tail_len == 0 || buf_len == 0) {
        return false;
    }
    if (buf_len < tail_len) {
        for (size_t pos = 0; pos < tail_len - buf_len; pos++) {
            if (!is_utf8_lead_or_ascii((unsigned char)tail[pos])) {
                continue;
            }
            if (memcmp(tail + pos, buf, buf_len) == 0) {
                return true;
            }
        }
    }
    if (buf[0] == '\n' && tail[tail_len - 1] != '\n') {
        const char *b2 = buf + 1;
        size_t b2_len = buf_len - 1;
        if (b2_len == 0) {
            return true;
        }
        if (b2_len < tail_len) {
            for (size_t pos = 0; pos < tail_len - b2_len; pos++) {
                if (!is_utf8_lead_or_ascii((unsigned char)tail[pos])) {
                    continue;
                }
                if (memcmp(tail + pos, b2, b2_len) == 0) {
                    return true;
                }
            }
        }
    }
    return false;
}

static void bridge_emit_content(ContStreamBridge *br, const char *data, size_t len) {
    if (!data || len == 0) {
        return;
    }
    g_string_append_len(br->acc_content, data, (gssize)len);
    if (br->orig_cb && br->orig_cb->on_content) {
        br->orig_cb->on_content(data, len, br->orig_cb->userdata);
    }
}

static void bridge_flush_overlap(ContStreamBridge *br) {
    if (!br || !br->is_content_cont || br->stitch_done) {
        return;
    }
    if (br->overlap_buf && br->overlap_buf->len > 0) {
        size_t skip = llm_continuation_overlap_len(br->prev_tail, br->prev_tail_len,
                                                   br->overlap_buf->str, br->overlap_buf->len);
        if (skip < br->overlap_buf->len) {
            bridge_emit_content(br, br->overlap_buf->str + skip, br->overlap_buf->len - skip);
        }
        g_string_set_size(br->overlap_buf, 0);
    }
    br->stitch_done = true;
}

static void bridge_on_content(const char *delta, size_t len, void *userdata) {
    ContStreamBridge *br = userdata;
    if (!delta || len == 0) {
        return;
    }
    if (!br->is_content_cont || br->stitch_done) {
        bridge_emit_content(br, delta, len);
        return;
    }
    g_string_append_len(br->overlap_buf, delta, (gssize)len);
    if (br->overlap_buf->len < 1024 &&
        overlap_can_extend(br->prev_tail, br->prev_tail_len,
                           br->overlap_buf->str, br->overlap_buf->len)) {
        return;
    }
    bridge_flush_overlap(br);
}

static void bridge_on_reasoning(const char *delta, size_t len, void *userdata) {
    ContStreamBridge *br = userdata;
    if (!delta || len == 0) {
        return;
    }
    if (br->is_content_cont && !br->reasoning_sep_emitted && br->acc_reasoning->len > 0) {
        g_string_append_c(br->acc_reasoning, '\n');
        if (br->orig_cb && br->orig_cb->on_reasoning) {
            br->orig_cb->on_reasoning("\n", 1, br->orig_cb->userdata);
        }
        br->reasoning_sep_emitted = true;
    }
    g_string_append_len(br->acc_reasoning, delta, (gssize)len);
    if (br->orig_cb && br->orig_cb->on_reasoning) {
        br->orig_cb->on_reasoning(delta, len, br->orig_cb->userdata);
    }
}

static void bridge_on_status(const char *status, void *userdata) {
    ContStreamBridge *br = userdata;
    if (br->orig_cb && br->orig_cb->on_status) {
        br->orig_cb->on_status(status, br->orig_cb->userdata);
    }
}

static bool bridge_should_cancel(void *userdata) {
    ContStreamBridge *br = userdata;
    if (br->orig_cb && br->orig_cb->should_cancel) {
        return br->orig_cb->should_cancel(br->orig_cb->userdata);
    }
    return false;
}

static GPtrArray *build_continuation_messages(GPtrArray *orig_msgs, const GString *acc_content,
                                              const GString *acc_reasoning,
                                              GPtrArray **owned_msgs_out,
                                              bool *is_content_mode_out) {
    GPtrArray *cont_msgs = g_ptr_array_new();
    GPtrArray *owned = g_ptr_array_new_with_free_func(llm_message_free);
    *owned_msgs_out = owned;

    for (guint i = 0; orig_msgs && i < orig_msgs->len; i++) {
        g_ptr_array_add(cont_msgs, orig_msgs->pdata[i]);
    }

    if (acc_content && acc_content->len > 0) {
        *is_content_mode_out = true;
        LlmMessage *partial = llm_message_new("assistant", acc_content->str);
        g_ptr_array_add(owned, partial);
        g_ptr_array_add(cont_msgs, partial);

        const char *tail = utf8_tail_slice(acc_content->str, acc_content->len, 240);
        g_autofree char *prompt = g_strdup_printf(
            "[Stream interrupted mid-response. Continue IMMEDIATELY from the exact character where "
            "your previous assistant message stopped. Do NOT repeat any already-emitted text, do "
            "NOT apologize or mention the interruption, and do NOT restart from the beginning. "
            "Your previous message ended right after:]\n<<<\n%s\n>>>",
            tail);
        LlmMessage *cont_user = llm_message_new("user", prompt);
        g_ptr_array_add(owned, cont_user);
        g_ptr_array_add(cont_msgs, cont_user);
        return cont_msgs;
    }

    *is_content_mode_out = false;
    const char *rtail = (acc_reasoning && acc_reasoning->len > 0)
                            ? utf8_tail_slice(acc_reasoning->str, acc_reasoning->len, 12000)
                            : "";
    g_autofree char *note = g_strdup_printf(
        "[The previous stream was interrupted by a network drop while you were reasoning. Below is "
        "the reasoning you already completed. Continue directly from where you left off without "
        "re-deriving these points from scratch, and produce your response:]\n"
        "<prior_reasoning>\n%s\n</prior_reasoning>",
        rtail);

    if (cont_msgs->len > 0) {
        const LlmMessage *orig_last = cont_msgs->pdata[cont_msgs->len - 1];
        if (orig_last && orig_last->role && g_str_equal(orig_last->role, "user")) {
            g_autofree char *merged = (orig_last->content && *orig_last->content)
                                          ? g_strdup_printf("%s\n\n%s", orig_last->content, note)
                                          : g_strdup(note);
            LlmMessage *cloned = llm_message_new("user", merged);
            if (orig_last->images && orig_last->images->len > 0) {
                cloned->images = g_ptr_array_new_with_free_func(tool_image_free);
                for (guint j = 0; j < orig_last->images->len; j++) {
                    const ToolImage *src = orig_last->images->pdata[j];
                    ToolImage *cp = g_new0(ToolImage, 1);
                    cp->url = g_strdup(src->url);
                    cp->detail = g_strdup(src->detail);
                    g_ptr_array_add(cloned->images, cp);
                }
            }
            g_ptr_array_add(owned, cloned);
            cont_msgs->pdata[cont_msgs->len - 1] = cloned;
            return cont_msgs;
        }
    }

    LlmMessage *user_msg = llm_message_new("user", note);
    g_ptr_array_add(owned, user_msg);
    g_ptr_array_add(cont_msgs, user_msg);
    return cont_msgs;
}

static void accumulate_usage(LlmUsage *acc, const LlmUsage *u) {
    if (!acc || !u) {
        return;
    }
    if (acc->prompt_tokens == 0 && u->prompt_tokens > 0) {
        acc->prompt_tokens = u->prompt_tokens;
    }
    if (acc->cached_tokens == 0 && u->cached_tokens > 0) {
        acc->cached_tokens = u->cached_tokens;
    }
    acc->completion_tokens += u->completion_tokens;
    acc->reasoning_tokens += u->reasoning_tokens;
    acc->total_tokens = acc->prompt_tokens + acc->completion_tokens;
}

LlmResponse *llm_chat_stream(const ColoConfig *cfg, GPtrArray *messages,
                             const char *prompt_cache_key, const LlmCallbacks *cb) {
    llm_ensure_curl_init();
    if (cfg && cfg->provider_kind) {
        LlmProviderChatFn custom_chat = NULL;
        void *ud = NULL;
        if (llm_lookup_provider_backend(cfg->provider_kind, &custom_chat, NULL, &ud) &&
            custom_chat) {
            return custom_chat(cfg, messages, prompt_cache_key, cb, ud);
        }
    }
    g_autofree char *url = config_chat_url(cfg);
    if (!url || !cfg->model || !*cfg->model) {
        LlmResponse *r = g_new0(LlmResponse, 1);
        r->finish = STREAM_ERROR;
        r->error_kind = LLM_ERR_CONFIG;
        r->retry_after_ms = -1;
        r->error = g_strdup("Provider or model not configured. Run /connect or /model.");
        return r;
    }

    LlmProto proto = proto_from_cfg(cfg);
    // Wait briefly for initial/missing models.dev metadata before resolving model capabilities.
    models_db_wait_ready_cb(cfg->model, cb ? cb->should_cancel : NULL,
                            cb ? cb->userdata : NULL, 10000);
    if (cb && cb->should_cancel && cb->should_cancel(cb->userdata)) {
        LlmResponse *r = g_new0(LlmResponse, 1);
        r->finish = STREAM_ERROR;
        r->error_kind = LLM_ERR_CANCELLED;
        r->cancelled = true;
        r->retry_after_ms = -1;
        r->error = g_strdup("Cancelled");
        return r;
    }
    bool send_stream_opts = (proto == LLM_PROTO_OPENAI);
    bool send_cache_key = (proto == LLM_PROTO_ANTHROPIC) ||
                          (proto == LLM_PROTO_OPENAI && prompt_cache_key && *prompt_cache_key);
    ModelDbEntry db = {0};
    bool has_db = models_db_find(cfg->model, &db);
    bool force_no_reasoning = has_db && (db.flags & MODEL_FLAG_NO_REASONING);
    bool send_effort = !force_no_reasoning && cfg->effort && *cfg->effort &&
                       !g_str_equal(cfg->effort, "off") && !is_no_effort_model(url, cfg->model);
    g_autofree char *cur_effort = send_effort ? resolve_initial_effort(cfg) : NULL;
    bool send_effort_none = !force_no_reasoning && (proto == LLM_PROTO_OPENAI) && cfg->effort &&
                            g_str_equal(cfg->effort, "off") && has_db &&
                            (db.flags & MODEL_FLAG_EFFORT_NONE) &&
                            !proto_cache_has(&g_no_effort_none_models, url, cfg->model);
    bool send_disable_reasoning = !force_no_reasoning && (proto == LLM_PROTO_OPENAI) &&
                                  !is_official_openai_url(url) && cfg->effort &&
                                  g_str_equal(cfg->effort, "off") && !send_effort_none && has_db &&
                                  (db.flags & MODEL_FLAG_TOGGLE) &&
                                  !proto_cache_has(&g_no_disable_reasoning_models, url, cfg->model);
    bool use_adaptive = (proto == LLM_PROTO_ANTHROPIC) && initial_anthropic_adaptive(url, cfg->model);
    bool use_thinking_level =
        (proto == LLM_PROTO_GOOGLE) && initial_google_thinking_level(url, cfg->model);
    bool use_max_completion_tokens =
        (proto == LLM_PROTO_OPENAI) && initial_openai_max_completion(url, cfg->model);
    int max_tokens = llm_effective_max_tokens(cfg, url);
    bool tried_adaptive_flip = false;
    bool tried_google_flip = false;
    bool tried_max_comp_flip = false;

    int max_retries = 6;
    if (cb && cb->max_retries < 0) {
        max_retries = 0;
    } else if (cb && cb->max_retries > 0) {
        max_retries = cb->max_retries;
    }

    g_autoptr(GString) acc_content = g_string_new(NULL);
    g_autoptr(GString) acc_reasoning = g_string_new(NULL);
    LlmUsage acc_usage = {0};
    bool in_continuation = false;
    bool cont_disabled = false;

    int param_fallbacks = 0;
    int retries = 0;
    int timeouts = 0;
    LlmResponse *resp = NULL;

    for (;;) {
        bool cont_is_content_mode = false;
        GPtrArray *cont_msgs = NULL;
        GPtrArray *owned_msgs = NULL;
        GPtrArray *call_msgs = messages;
        if (in_continuation) {
            cont_msgs = build_continuation_messages(messages, acc_content, acc_reasoning,
                                                    &owned_msgs, &cont_is_content_mode);
            call_msgs = cont_msgs;
        }

        bool call_send_effort = send_effort;
        const char *call_effort = cur_effort;
        if (in_continuation && cont_is_content_mode) {
            if (proto == LLM_PROTO_ANTHROPIC) {
                call_send_effort = false;
            } else if (proto == LLM_PROTO_GOOGLE && send_effort) {
                call_effort = (use_thinking_level && !(has_db && (db.flags & MODEL_FLAG_EFFORT_MINIMAL)))
                                  ? "low"
                                  : "minimal";
            } else if (proto == LLM_PROTO_OPENAI && send_effort) {
                call_effort = (cur_effort && (g_str_equal(cur_effort, "minimal") ||
                                              g_str_equal(cur_effort, "low")))
                                  ? cur_effort
                                  : "low";
            }
        }

        g_autofree char *payload = build_chat_payload(
            proto, cfg, call_msgs, prompt_cache_key, send_stream_opts, send_cache_key,
            call_send_effort, call_effort, send_effort_none, send_disable_reasoning, use_adaptive,
            use_thinking_level, use_max_completion_tokens, max_tokens);
        if (cont_msgs) {
            g_ptr_array_unref(cont_msgs);
        }
        if (owned_msgs) {
            g_ptr_array_unref(owned_msgs);
        }
        if (resp) {
            llm_response_free(resp);
        }

        g_autofree char *prev_tail = NULL;
        size_t prev_tail_len = 0;
        if (in_continuation && cont_is_content_mode && acc_content->len > 0) {
            const char *t = utf8_tail_slice(acc_content->str, acc_content->len, 2048);
            prev_tail_len = (size_t)((acc_content->str + acc_content->len) - t);
            prev_tail = g_strndup(t, prev_tail_len);
        }
        g_autoptr(GString) overlap_buf = g_string_new(NULL);
        ContStreamBridge bridge = {
            .acc_content = acc_content,
            .acc_reasoning = acc_reasoning,
            .orig_cb = cb,
            .is_content_cont = in_continuation && cont_is_content_mode,
            .stitch_done = false,
            .prev_tail = prev_tail,
            .prev_tail_len = prev_tail_len,
            .overlap_buf = overlap_buf,
            .reasoning_sep_emitted = false,
        };
        LlmCallbacks bridge_cb = {
            .on_reasoning = bridge_on_reasoning,
            .on_content = bridge_on_content,
            .on_status = bridge_on_status,
            .should_cancel = bridge_should_cancel,
            .max_retries = cb ? cb->max_retries : 0,
            .userdata = &bridge,
        };

        CURLcode curl_rc = CURLE_OK;
        resp = run_stream_attempt(proto, cfg, url, payload, &bridge_cb, &curl_rc);
        bridge_flush_overlap(&bridge);
        accumulate_usage(&acc_usage, &resp->usage);

        if (!resp->error || resp->cancelled) {
            if (!resp->cancelled &&
                (in_continuation || acc_content->len > 0 || acc_reasoning->len > 0)) {
                g_free(resp->content);
                resp->content = g_strdup(acc_content->str);
                g_free(resp->reasoning);
                resp->reasoning = g_strdup(acc_reasoning->str);
                resp->usage = acc_usage;
            }
            return resp;
        }

        // OpenAI-compatible models that reject reasoning_effort:"none" with HTTP 400/422.
        if (send_effort_none &&
            (resp->http_status == 400 || resp->http_status == 422 ||
             resp->error_kind == LLM_ERR_INVALID_REQUEST) &&
            param_fallbacks < 8) {
            send_effort_none = false;
            proto_cache_add(&g_no_effort_none_models, url, cfg->model);
            param_fallbacks++;
            continue;
        }

        // OpenAI-compatible toggle-reasoning models that reject reasoning:{enabled:false}.
        if (send_disable_reasoning &&
            (resp->http_status == 400 || resp->http_status == 422 ||
             resp->error_kind == LLM_ERR_INVALID_REQUEST) &&
            param_fallbacks < 8) {
            send_disable_reasoning = false;
            proto_cache_add(&g_no_disable_reasoning_models, url, cfg->model);
            param_fallbacks++;
            continue;
        }

        // Targeted HTTP 400/422 fallback for incompatible optional parameters.
        if (resp->error_kind == LLM_ERR_INVALID_REQUEST &&
            (resp->http_status == 400 || resp->http_status == 422) && param_fallbacks < 8) {
            // Anthropic adaptive thinking <-> legacy budget_tokens fallback.
            if (proto == LLM_PROTO_ANTHROPIC && call_send_effort && !tried_adaptive_flip) {
                if (use_adaptive && (err_mentions_ci(resp, "adaptive") ||
                                     err_mentions_ci(resp, "output_config"))) {
                    use_adaptive = false;
                    tried_adaptive_flip = true;
                    proto_cache_remove(&g_anthropic_adaptive_thinking_models, url, cfg->model);
                    proto_cache_add(&g_anthropic_legacy_thinking_models, url, cfg->model);
                    param_fallbacks++;
                    continue;
                }
                if (!use_adaptive && (err_mentions_ci(resp, "budget_tokens") ||
                                      err_mentions_ci(resp, "thinking.type"))) {
                    use_adaptive = true;
                    tried_adaptive_flip = true;
                    proto_cache_remove(&g_anthropic_legacy_thinking_models, url, cfg->model);
                    proto_cache_add(&g_anthropic_adaptive_thinking_models, url, cfg->model);
                    param_fallbacks++;
                    continue;
                }
            }
            // Google Gemini thinkingLevel <-> thinkingBudget fallback.
            if (proto == LLM_PROTO_GOOGLE && call_send_effort && !tried_google_flip) {
                if (use_thinking_level && err_mentions_ci(resp, "thinkingLevel")) {
                    use_thinking_level = false;
                    tried_google_flip = true;
                    proto_cache_remove(&g_google_level_thinking_models, url, cfg->model);
                    proto_cache_add(&g_google_budget_thinking_models, url, cfg->model);
                    param_fallbacks++;
                    continue;
                }
                if (!use_thinking_level && err_mentions_ci(resp, "thinkingBudget")) {
                    use_thinking_level = true;
                    tried_google_flip = true;
                    proto_cache_remove(&g_google_budget_thinking_models, url, cfg->model);
                    proto_cache_add(&g_google_level_thinking_models, url, cfg->model);
                    param_fallbacks++;
                    continue;
                }
            }
            bool looks_like_max_tokens_limit =
                err_mentions_ci(resp, "expected <=") || err_mentions_ci(resp, "less than or equal") ||
                err_mentions_ci(resp, "at most") || err_mentions_ci(resp, "exceeds maximum") ||
                err_mentions_ci(resp, "max_output") || err_mentions_ci(resp, "too large");
            // OpenAI max_completion_tokens <-> max_tokens fallback (only when not a value cap).
            if (proto == LLM_PROTO_OPENAI && !tried_max_comp_flip && !looks_like_max_tokens_limit &&
                err_mentions_ci(resp, "max_completion_tokens")) {
                tried_max_comp_flip = true;
                if (!use_max_completion_tokens) {
                    use_max_completion_tokens = true;
                    proto_cache_remove(&g_openai_legacy_max_tokens_models, url, cfg->model);
                    proto_cache_add(&g_openai_max_completion_models, url, cfg->model);
                } else {
                    use_max_completion_tokens = false;
                    proto_cache_remove(&g_openai_max_completion_models, url, cfg->model);
                    proto_cache_add(&g_openai_legacy_max_tokens_models, url, cfg->model);
                }
                param_fallbacks++;
                continue;
            }
            // Check explicit parameter errors first (e.g. `"model" does not support thinking`)
            // before generic unknown-field fallbacks.
            if (call_send_effort && (err_mentions_effort_or_thinking(resp) ||
                                     (cur_effort && (g_str_equal(cur_effort, "max") ||
                                                     g_str_equal(cur_effort, "xhigh") ||
                                                     g_str_equal(cur_effort, "minimal")) &&
                                      err_mentions_ci(resp, cur_effort)))) {
                const char *down = downgrade_effort_level(cur_effort);
                if (down) {
                    g_free(cur_effort);
                    cur_effort = g_strdup(down);
                    param_fallbacks++;
                    continue;
                }
                send_effort = false;
                remember_no_effort_model(url, cfg->model);
                param_fallbacks++;
                continue;
            }
            if (send_cache_key && (err_mentions_ci(resp, "prompt_cache_key") ||
                                   err_mentions_ci(resp, "cache_control"))) {
                send_cache_key = false;
                param_fallbacks++;
                continue;
            }
            if (send_stream_opts && (err_mentions_ci(resp, "stream_options") ||
                                     err_mentions_ci(resp, "include_usage"))) {
                send_stream_opts = false;
                param_fallbacks++;
                continue;
            }
            if (max_tokens > 8192 &&
                (err_mentions_ci(resp, "max_tokens") ||
                 err_mentions_ci(resp, "max_completion_tokens") ||
                 err_mentions_ci(resp, "max_output") || err_mentions_ci(resp, "output tokens"))) {
                max_tokens = max_tokens > 65536 ? 65536
                             : max_tokens > 32768 ? 32768
                             : max_tokens > 16384 ? 16384
                                                  : 8192;
                model_max_tokens_cap_set(url, cfg->model, max_tokens);
                param_fallbacks++;
                continue;
            }
            if (err_mentions_unknown_field(resp)) {
                if (send_cache_key) {
                    send_cache_key = false;
                    param_fallbacks++;
                    continue;
                }
                if (call_send_effort) {
                    send_effort = false;
                    remember_no_effort_model(url, cfg->model);
                    param_fallbacks++;
                    continue;
                }
                if (send_stream_opts) {
                    send_stream_opts = false;
                    param_fallbacks++;
                    continue;
                }
            }
        }

        // Safety fallback: if a provider rejects the synthetic continuation history itself,
        // disable continuation once and restart the original request cleanly.
        if (in_continuation && !cont_disabled && !resp->retryable &&
            (resp->error_kind == LLM_ERR_INVALID_REQUEST ||
             resp->error_kind == LLM_ERR_CONTEXT_OVERFLOW)) {
            cont_disabled = true;
            in_continuation = false;
            g_string_set_size(acc_content, 0);
            g_string_set_size(acc_reasoning, 0);
            acc_usage = (LlmUsage){0};
            if (cb && cb->on_reset) {
                cb->on_reset("restarting request", cb->userdata);
            }
            continue;
        }

        if (!resp->retryable || retries >= max_retries) {
            break;
        }
        bool is_timeout = (curl_rc == CURLE_OPERATION_TIMEDOUT) || err_mentions_ci(resp, "timed out");
        if (is_timeout) {
            timeouts++;
            if (timeouts > 3) {
                break;
            }
        }

        int shift = MIN(retries, 3);
        int base_ms = MIN(10000, 2000 << shift);
        int jitter_pct = g_random_int_range(85, 116);
        int delay_ms = (base_ms * jitter_pct) / 100;
        if (resp->retry_after_ms > delay_ms) {
            delay_ms = MIN(resp->retry_after_ms, RETRY_AFTER_MAX_MS);
        }
        delay_ms = CLAMP(delay_ms, 500, RETRY_AFTER_MAX_MS);
        retries++;

        bool will_continue = !cont_disabled && (acc_content->len > 0 || acc_reasoning->len >= 64);
        g_autofree char *base_reason = format_retry_reason(resp);
        g_autofree char *reason = will_continue
                                      ? g_strdup_printf("%s (continuing)", base_reason)
                                      : g_steal_pointer(&base_reason);
        if (!sleep_cancellable_with_retry_cb(cb, retries, max_retries, delay_ms, reason)) {
            resp->cancelled = true;
            resp->error_kind = LLM_ERR_CANCELLED;
            g_free(resp->error);
            resp->error = g_strdup("Cancelled");
            return resp;
        }
        if (will_continue) {
            in_continuation = true;
            if (acc_content->len == 0 && acc_reasoning->len >= 64) {
                static const char sep[] = "\n\n[Resuming after stream interruption…]\n\n";
                g_string_append_len(acc_reasoning, sep, (gssize)(sizeof(sep) - 1));
                if (cb && cb->on_reasoning) {
                    cb->on_reasoning(sep, sizeof(sep) - 1, cb->userdata);
                }
            }
        } else {
            bool had_partial = acc_content->len > 0 || acc_reasoning->len > 0;
            g_string_set_size(acc_content, 0);
            g_string_set_size(acc_reasoning, 0);
            acc_usage = (LlmUsage){0};
            in_continuation = false;
            if (had_partial && cb && cb->on_reset) {
                cb->on_reset(reason, cb->userdata);
            }
        }
    }
    return resp;
}

static size_t mem_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    GString *buf = userdata;
    size_t n = size * nmemb;
    if (buf->len + n > 4 * 1024 * 1024) {
        return 0;
    }
    g_string_append_len(buf, ptr, (gssize)n);
    return n;
}

static int json_int_member_pos(JsonObject *o, const char *name) {
    if (!o || !name || !json_object_has_member(o, name) || json_object_get_null_member(o, name)) {
        return 0;
    }
    JsonNode *n = json_object_get_member(o, name);
    if (!n || !JSON_NODE_HOLDS_VALUE(n)) {
        return 0;
    }
    GType t = json_node_get_value_type(n);
    gint64 v = 0;
    if (t == G_TYPE_INT64) {
        v = json_node_get_int(n);
    } else if (t == G_TYPE_DOUBLE) {
        v = (gint64)json_node_get_double(n);
    } else if (t == G_TYPE_STRING) {
        const char *s = json_node_get_string(n);
        v = s ? g_ascii_strtoll(s, NULL, 10) : 0;
    }
    return (v >= 4096 && v <= 20000000) ? (int)v : 0;
}

static int extract_model_context_window(JsonObject *o) {
    static const char *const keys[] = {
        "context_length",   "context_window", "max_context_length", "max_model_len",
        "max_context_tokens", "inputTokenLimit", "input_token_limit", "max_input_tokens",
    };
    for (size_t i = 0; i < G_N_ELEMENTS(keys); i++) {
        int v = json_int_member_pos(o, keys[i]);
        if (v > 0) {
            return v;
        }
    }
    static const char *const nested[] = {"top_provider", "limits", "limit", "architecture"};
    for (size_t i = 0; i < G_N_ELEMENTS(nested); i++) {
        if (json_object_has_member(o, nested[i]) && !json_object_get_null_member(o, nested[i])) {
            JsonNode *n = json_object_get_member(o, nested[i]);
            if (n && JSON_NODE_HOLDS_OBJECT(n)) {
                JsonObject *sub = json_node_get_object(n);
                int v = json_int_member_pos(sub, "context_length");
                if (!v) {
                    v = json_int_member_pos(sub, "context");
                }
                if (!v) {
                    v = json_int_member_pos(sub, "context_window");
                }
                if (v > 0) {
                    return v;
                }
            }
        }
    }
    return 0;
}

static int extract_model_max_output(JsonObject *o) {
    static const char *const keys[] = {
        "max_completion_tokens", "max_output_tokens", "outputTokenLimit", "output_token_limit",
        "max_tokens",
    };
    for (size_t i = 0; i < G_N_ELEMENTS(keys); i++) {
        int v = json_int_member_pos(o, keys[i]);
        if (v > 0) {
            return v;
        }
    }
    if (json_object_has_member(o, "top_provider") && !json_object_get_null_member(o, "top_provider")) {
        JsonNode *n = json_object_get_member(o, "top_provider");
        if (n && JSON_NODE_HOLDS_OBJECT(n)) {
            return json_int_member_pos(json_node_get_object(n), "max_completion_tokens");
        }
    }
    return 0;
}

static GMutex g_ctx_cache_lock;
static GHashTable *g_ctx_cache = NULL;
static GHashTable *g_ctx_probed_urls = NULL;
static GMutex g_effort_cache_lock;
static GHashTable *g_effort_cache = NULL; // "url|model" -> GPtrArray* (char*)

static char *ctx_cache_key(const char *base_url, const char *model_id) {
    g_autofree char *u = g_ascii_strdown(base_url ? base_url : "", -1);
    g_autofree char *m = g_ascii_strdown(model_id ? model_id : "", -1);
    g_strstrip(u);
    g_strstrip(m);
    return g_strdup_printf("%s|%s", u, m);
}

static bool valid_effort_slug(const char *s) {
    if (!s || !*s || strlen(s) > 16) {
        return false;
    }
    for (const char *p = s; *p; p++) {
        if (!g_ascii_isalnum((guchar)*p) && *p != '-' && *p != '_') {
            return false;
        }
    }
    return true;
}

static void add_unique_effort(GPtrArray *arr, const char *raw) {
    if (!arr || !raw || !*raw) {
        return;
    }
    g_autofree char *low = g_ascii_strdown(raw, -1);
    g_strstrip(low);
    if (g_str_equal(low, "none")) {
        g_free(low);
        low = g_strdup("off");
    }
    if (!valid_effort_slug(low) || array_has_str_ci(arr, low)) {
        return;
    }
    g_ptr_array_add(arr, g_steal_pointer(&low));
}

static GPtrArray *copy_effort_array(GPtrArray *src) {
    GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
    add_unique_effort(out, "off");
    if (src) {
        for (guint i = 0; i < src->len; i++) {
            add_unique_effort(out, src->pdata[i]);
        }
    }
    return out;
}

static GPtrArray *extract_effort_array_from_obj(JsonObject *o) {
    if (!o) {
        return NULL;
    }
    static const char *const keys[] = {
        "reasoning_efforts", "supported_reasoning_efforts", "effort_levels",
        "supported_effort_levels",
    };
    for (size_t i = 0; i < G_N_ELEMENTS(keys); i++) {
        if (json_object_has_member(o, keys[i]) && !json_object_get_null_member(o, keys[i])) {
            JsonNode *n = json_object_get_member(o, keys[i]);
            if (n && JSON_NODE_HOLDS_ARRAY(n)) {
                JsonArray *arr = json_node_get_array(n);
                guint len = arr ? json_array_get_length(arr) : 0;
                if (len > 0) {
                    GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
                    for (guint j = 0; j < len; j++) {
                        JsonNode *el = json_array_get_element(arr, j);
                        if (el && JSON_NODE_HOLDS_VALUE(el) &&
                            json_node_get_value_type(el) == G_TYPE_STRING) {
                            add_unique_effort(out, json_node_get_string(el));
                        }
                    }
                    if (out->len > 0) {
                        return out;
                    }
                    g_ptr_array_unref(out);
                }
            }
        }
    }
    return NULL;
}

static GPtrArray *extract_model_effort_levels(JsonObject *o) {
    GPtrArray *out = extract_effort_array_from_obj(o);
    if (out) {
        return out;
    }
    static const char *const nested[] = {"capabilities", "reasoning", "thinking"};
    for (size_t i = 0; i < G_N_ELEMENTS(nested); i++) {
        if (json_object_has_member(o, nested[i]) && !json_object_get_null_member(o, nested[i])) {
            JsonNode *n = json_object_get_member(o, nested[i]);
            if (n && JSON_NODE_HOLDS_OBJECT(n)) {
                out = extract_effort_array_from_obj(json_node_get_object(n));
                if (out) {
                    return out;
                }
            }
        }
    }
    return NULL;
}

void llm_remember_model_efforts(const char *base_url, const char *model_id, GPtrArray *levels) {
    if (!model_id || !*model_id || !levels || levels->len == 0) {
        return;
    }
    g_mutex_lock(&g_effort_cache_lock);
    if (!g_effort_cache) {
        g_effort_cache =
            g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_ptr_array_unref);
    }
    g_hash_table_replace(g_effort_cache, ctx_cache_key(base_url, model_id),
                         copy_effort_array(levels));
    g_mutex_unlock(&g_effort_cache_lock);
}

GPtrArray *llm_supported_effort_levels(const ColoConfig *cfg) {
    if (cfg && cfg->model && *cfg->model) {
        g_mutex_lock(&g_effort_cache_lock);
        GPtrArray *cached = NULL;
        if (g_effort_cache) {
            g_autofree char *k = ctx_cache_key(cfg->base_url, cfg->model);
            cached = g_hash_table_lookup(g_effort_cache, k);
            if (cached) {
                GPtrArray *copy = copy_effort_array(cached);
                g_mutex_unlock(&g_effort_cache_lock);
                return copy;
            }
        }
        g_mutex_unlock(&g_effort_cache_lock);
    }

    GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
    add_unique_effort(out, "off");

    // 2. Live/offline models.dev capabilities catalog or explicit per-model overrides.
    ModelDbEntry db = {0};
    if (cfg && cfg->model && models_db_find(cfg->model, &db)) {
        if (db.flags & MODEL_FLAG_NO_REASONING) {
            return out;
        }
        if (db.flags & MODEL_FLAG_ANY_EFFORT) {
            if (db.flags & MODEL_FLAG_EFFORT_MINIMAL) add_unique_effort(out, "minimal");
            if (db.flags & MODEL_FLAG_EFFORT_LOW) add_unique_effort(out, "low");
            if (db.flags & MODEL_FLAG_EFFORT_MEDIUM) add_unique_effort(out, "medium");
            if (db.flags & MODEL_FLAG_EFFORT_HIGH) add_unique_effort(out, "high");
            if (db.flags & MODEL_FLAG_EFFORT_XHIGH) add_unique_effort(out, "xhigh");
            if (db.flags & MODEL_FLAG_EFFORT_MAX) add_unique_effort(out, "max");
            return out;
        }
        if (db.flags & MODEL_FLAG_BUDGET_TOKENS) {
            add_unique_effort(out, "low");
            add_unique_effort(out, "medium");
            add_unique_effort(out, "high");
            add_unique_effort(out, "max");
            return out;
        }
    }

    // 3. Forward-compatible family heuristics for brand-new models not yet in models_db.
    LlmProto proto = cfg ? proto_from_cfg(cfg) : LLM_PROTO_OPENAI;
    g_autofree char *low_m = g_ascii_strdown((cfg && cfg->model) ? cfg->model : "", -1);
    bool is_claude = (proto == LLM_PROTO_ANTHROPIC) || strstr(low_m, "claude") != NULL;
    bool is_gemini25 = strstr(low_m, "gemini-2.5") != NULL;
    bool is_gemini = (proto == LLM_PROTO_GOOGLE) || strstr(low_m, "gemini") != NULL;
    bool is_xhigh_openai = strstr(low_m, "gpt-6") != NULL || strstr(low_m, "gpt-5.2") != NULL ||
                           strstr(low_m, "gpt-5.3") != NULL || strstr(low_m, "gpt-5.4") != NULL ||
                           strstr(low_m, "codex") != NULL || strstr(low_m, "o3-pro") != NULL ||
                           strstr(low_m, "gpt-5-pro") != NULL;

    if (is_gemini25) {
        add_unique_effort(out, "low");
        add_unique_effort(out, "medium");
        add_unique_effort(out, "high");
        add_unique_effort(out, "max");
    } else if (is_gemini) {
        add_unique_effort(out, "minimal");
        add_unique_effort(out, "low");
        add_unique_effort(out, "medium");
        add_unique_effort(out, "high");
        add_unique_effort(out, "xhigh");
    } else if (is_claude) {
        add_unique_effort(out, "low");
        add_unique_effort(out, "medium");
        add_unique_effort(out, "high");
        add_unique_effort(out, "xhigh");
        add_unique_effort(out, "max");
    } else if (is_xhigh_openai) {
        add_unique_effort(out, "minimal");
        add_unique_effort(out, "low");
        add_unique_effort(out, "medium");
        add_unique_effort(out, "high");
        add_unique_effort(out, "xhigh");
        add_unique_effort(out, "max");
    } else {
        add_unique_effort(out, "low");
        add_unique_effort(out, "medium");
        add_unique_effort(out, "high");
    }
    return out;
}

const char *llm_effort_description(const char *level) {
    if (!level) {
        return "Reasoning effort level";
    }
    if (g_ascii_strcasecmp(level, "off") == 0 || g_ascii_strcasecmp(level, "none") == 0) {
        return "Disable reasoning effort parameter";
    }
    if (g_ascii_strcasecmp(level, "minimal") == 0) {
        return "Minimal thinking overhead";
    }
    if (g_ascii_strcasecmp(level, "low") == 0) {
        return "Fast, concise reasoning";
    }
    if (g_ascii_strcasecmp(level, "medium") == 0) {
        return "Balanced reasoning depth (recommended)";
    }
    if (g_ascii_strcasecmp(level, "high") == 0) {
        return "Deep reasoning for complex tasks";
    }
    if (g_ascii_strcasecmp(level, "xhigh") == 0) {
        return "Extra-high reasoning budget (auto-downgrades if unsupported)";
    }
    if (g_ascii_strcasecmp(level, "max") == 0) {
        return "Maximum reasoning budget (auto-downgrades if unsupported)";
    }
    return "Provider-specific reasoning effort level";
}

void llm_remember_model_context(const char *base_url, const char *model_id, int context_window) {
    if (!model_id || !*model_id || context_window < 4096 || context_window > 20000000) {
        return;
    }
    g_mutex_lock(&g_ctx_cache_lock);
    if (!g_ctx_cache) {
        g_ctx_cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    }
    g_hash_table_replace(g_ctx_cache, ctx_cache_key(base_url, model_id),
                         GINT_TO_POINTER(context_window));
    g_mutex_unlock(&g_ctx_cache_lock);
}

int llm_lookup_model_context(const char *base_url, const char *model_id) {
    if (!model_id || !*model_id) {
        return 0;
    }
    int found = 0;
    g_mutex_lock(&g_ctx_cache_lock);
    if (g_ctx_cache) {
        g_autofree char *k = ctx_cache_key(base_url, model_id);
        gpointer v = g_hash_table_lookup(g_ctx_cache, k);
        if (v) {
            found = GPOINTER_TO_INT(v);
        }
    }
    g_mutex_unlock(&g_ctx_cache_lock);
    return found;
}

    // ASCII code/prose averages ~4 bytes/token; non-ASCII is deliberately counted 1:1.
    // (llm_estimate_tokens moved to llm_types.c)

int llm_infer_context_window(const char *model_id) {
    if (!model_id || !*model_id) {
        return 128000;
    }
    g_autofree char *low = g_ascii_strdown(model_id, -1);
    g_strstrip(low);
    // Strip provider prefix like "openai/gpt-6"
    const char *slash = strrchr(low, '/');
    const char *name = (slash && slash[1]) ? slash + 1 : low;

    // 1. Explicit size tags in model name (e.g. -10m, -4m, -1m, -256k, -128k, -64k, -32k, -16k, -8k)
    static gsize re_sz_once = 0;
    static GRegex *re_sz = NULL;
    if (g_once_init_enter(&re_sz_once)) {
        GRegex *compiled = g_regex_new(
            "(?:^|[-_:@.])(10m|4m|2m|1m|512k|256k|200k|164k|128k|64k|32k|16k|8k)(?:$|[-_:@.])",
            G_REGEX_OPTIMIZE, 0, NULL);
        re_sz = compiled;
        g_once_init_leave(&re_sz_once, 1);
    }
    if (re_sz) {
        g_autoptr(GMatchInfo) mi = NULL;
        if (g_regex_match(re_sz, name, 0, &mi)) {
            g_autofree char *tok = g_match_info_fetch(mi, 1);
            if (tok) {
                if (g_str_equal(tok, "10m")) return 10000000;
                if (g_str_equal(tok, "4m")) return 4194304;
                if (g_str_equal(tok, "2m")) return 2000000;
                if (g_str_equal(tok, "1m")) return 1000000;
                if (g_str_equal(tok, "512k")) return 524288;
                if (g_str_equal(tok, "256k")) return 262144;
                if (g_str_equal(tok, "200k")) return 200000;
                if (g_str_equal(tok, "164k")) return 163840;
                if (g_str_equal(tok, "128k")) return 131072;
                if (g_str_equal(tok, "64k")) return 65536;
                if (g_str_equal(tok, "32k")) return 32768;
                if (g_str_equal(tok, "16k")) return 16384;
                if (g_str_equal(tok, "8k")) return 8192;
            }
        }
    }

    // 2. Live/embedded models.dev catalog (current model metadata; used when the provider's
    //    /models endpoint does not report a context window).
    ModelDbEntry db = {0};
    if (models_db_find(model_id, &db) && db.context_window >= 4096) {
        return (int)db.context_window;
    }

    // 3. Known model families (fallback when not present in the catalog)
    if (strstr(name, "gemini-1.5-pro")) {
        return 2000000;
    }
    if (strstr(name, "gemini-")) {
        return 1000000;
    }
    if (strstr(name, "claude-5") || strstr(name, "claude-4.6") || strstr(name, "claude-4-6") ||
        strstr(name, "claude-4.7") || strstr(name, "claude-4-7") || strstr(name, "claude-4.8") ||
        strstr(name, "claude-4-8")) {
        return 1000000;
    }
    if (strstr(name, "claude-")) {
        return 200000;
    }
    if (strstr(name, "gpt-6")) {
        return 1050000;
    }
    if (strstr(name, "gpt-4.1")) {
        return 1000000;
    }
    if (strstr(name, "gpt-5")) {
        return 400000;
    }
    if (g_str_has_prefix(name, "o1") || g_str_has_prefix(name, "o3") ||
        g_str_has_prefix(name, "o4")) {
        return 200000;
    }
    if (strstr(name, "gpt-4o") || strstr(name, "gpt-4-turbo") || strstr(name, "chatgpt-4o")) {
        return 128000;
    }
    if (strstr(name, "gpt-3.5")) {
        return 16385;
    }
    if (strstr(name, "subq-savant")) {
        return 4194304;
    }
    if (strstr(name, "deepseek-v4") || strstr(name, "deepseek-flash")) {
        return 1048576;
    }
    if (strstr(name, "deepseek-v3.2") || strstr(name, "deepseek-v3.1")) {
        return 163840;
    }
    if (strstr(name, "deepseek")) {
        return 128000;
    }
    if (strstr(name, "kimi-k2") || strstr(name, "grok-4") || strstr(name, "grok-3")) {
        return 256000;
    }
    if (strstr(name, "grok-")) {
        return 131072;
    }
    if (strstr(name, "qwen3") || strstr(name, "qwen-2.5") || strstr(name, "qwen2.5") ||
        strstr(name, "qwq")) {
        return 131072;
    }
    if (strstr(name, "glm-5") || strstr(name, "glm-4.6") || strstr(name, "glm-4.5") ||
        strstr(name, "minimax-m")) {
        return 200000;
    }
    if (strstr(name, "glm-4")) {
        return 128000;
    }
    if (strstr(name, "llama-4") || strstr(name, "llama4")) {
        return 1000000;
    }
    if (strstr(name, "llama-3.1") || strstr(name, "llama-3.2") || strstr(name, "llama-3.3") ||
        strstr(name, "llama3")) {
        return 128000;
    }
    if (strstr(name, "codestral") || strstr(name, "devstral")) {
        return 256000;
    }
    if (strstr(name, "mistral") || strstr(name, "mixtral") || strstr(name, "command-r") ||
        strstr(name, "command-a") || strstr(name, "nova-")) {
        return 128000;
    }
    return 128000;
}

int llm_learn_context_from_error(const char *base_url, const char *model_id, const char *err_text) {
    if (!model_id || !*model_id || !err_text || !*err_text) {
        return 0;
    }
    static const char *const pats[] = {
        "(?:maximum|max)\\s+(?:context|input|prompt)?\\s*(?:length|window|tokens?)\\s*(?:is|of|:|=)?\\s*([0-9][0-9,]{3,8})",
        "context[_\\s]+(?:length|window)\\s*(?:is|of|:|=|\\()?\\s*([0-9][0-9,]{3,8})",
        "limit\\s*(?:is|of|:|\\()?\\s*([0-9][0-9,]{3,8})\\s*tokens?",
        "exceeds\\s+the\\s+maximum\\s+(?:number\\s+of\\s+)?tokens?\\s*\\(?([0-9][0-9,]{3,8})",
    };
    for (size_t i = 0; i < G_N_ELEMENTS(pats); i++) {
        g_autoptr(GRegex) re = g_regex_new(pats[i], G_REGEX_CASELESS, 0, NULL);
        if (!re) {
            continue;
        }
        g_autoptr(GMatchInfo) mi = NULL;
        if (g_regex_match(re, err_text, 0, &mi)) {
            g_autofree char *num = g_match_info_fetch(mi, 1);
            if (num) {
                GString *clean = g_string_new(NULL);
                for (const char *p = num; *p; p++) {
                    if (g_ascii_isdigit((guchar)*p)) {
                        g_string_append_c(clean, *p);
                    }
                }
                gint64 v = g_ascii_strtoll(clean->str, NULL, 10);
                g_string_free(clean, true);
                if (v >= 4096 && v <= 20000000) {
                    llm_remember_model_context(base_url, model_id, (int)v);
                    return (int)v;
                }
            }
        }
    }
    return 0;
}

int llm_effective_context_window(const ColoConfig *cfg, bool *is_auto_out) {
    if (cfg && cfg->context_window_manual && cfg->context_window >= 4096) {
        if (is_auto_out) {
            *is_auto_out = false;
        }
        return cfg->context_window;
    }
    if (is_auto_out) {
        *is_auto_out = true;
    }
    if (!cfg) {
        return 128000;
    }
    int cached = llm_lookup_model_context(cfg->base_url, cfg->model);
    if (cached >= 4096) {
        return cached;
    }
    return llm_infer_context_window(cfg->model);
}

typedef struct {
    ColoConfig *cfg;
} CtxProbeJob;

static bool has_cached_model_efforts(const char *base_url, const char *model_id) {
    if (!model_id || !*model_id) {
        return false;
    }
    bool found = false;
    g_mutex_lock(&g_effort_cache_lock);
    if (g_effort_cache) {
        g_autofree char *k = ctx_cache_key(base_url, model_id);
        found = g_hash_table_contains(g_effort_cache, k);
    }
    g_mutex_unlock(&g_effort_cache_lock);
    return found;
}

static gpointer ctx_probe_thread(gpointer data) {
    CtxProbeJob *job = data;
    GPtrArray *models = NULL;
    if (llm_fetch_models(job->cfg, &models, NULL) && models) {
        g_ptr_array_unref(models);
    }
    if (job->cfg->model && *job->cfg->model) {
        bool have_ctx = llm_lookup_model_context(job->cfg->base_url, job->cfg->model) >= 4096;
        bool have_eff = has_cached_model_efforts(job->cfg->base_url, job->cfg->model);
        if (!have_ctx || !have_eff) {
            models_db_refresh_async(job->cfg->model);
        }
    }
    config_free(job->cfg);
    g_free(job);
    return NULL;
}

void llm_probe_model_context_async(const ColoConfig *cfg) {
    if (!cfg || cfg->context_window_manual || llm_has_provider_backend(cfg->provider_kind) ||
        !config_is_connected(cfg) || !cfg->base_url || !*cfg->base_url) {
        return;
    }
    if (llm_lookup_model_context(cfg->base_url, cfg->model) >= 4096) {
        return;
    }
    g_autofree char *pkey = ctx_cache_key(cfg->base_url, cfg->model);
    g_mutex_lock(&g_ctx_cache_lock);
    if (!g_ctx_probed_urls) {
        g_ctx_probed_urls = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    }
    if (g_hash_table_contains(g_ctx_probed_urls, pkey)) {
        g_mutex_unlock(&g_ctx_cache_lock);
        return;
    }
    g_hash_table_add(g_ctx_probed_urls, g_strdup(pkey));
    g_mutex_unlock(&g_ctx_cache_lock);

    ColoConfig *snap = g_new0(ColoConfig, 1);
    snap->provider_kind = g_strdup(cfg->provider_kind ? cfg->provider_kind : "openai");
    snap->base_url = g_strdup(cfg->base_url);
    snap->api_key = g_strdup(cfg->api_key ? cfg->api_key : "");
    snap->model = g_strdup(cfg->model ? cfg->model : "");
    const char *ua = config_effective_user_agent(cfg);
    snap->user_agent = g_strdup(ua ? ua : "");
    snap->providers = g_ptr_array_new();
    snap->recent_models = g_ptr_array_new_with_free_func(g_free);

    CtxProbeJob *job = g_new0(CtxProbeJob, 1);
    job->cfg = snap;
    GThread *th = g_thread_new("colo-ctx-probe", ctx_probe_thread, job);
    if (th) {
        g_thread_unref(th);
    } else {
        config_free(snap);
        g_free(job);
    }
}

static int cmp_model_info(gconstpointer a, gconstpointer b) {
    const LlmModelInfo *ma = *(LlmModelInfo *const *)a;
    const LlmModelInfo *mb = *(LlmModelInfo *const *)b;
    return g_ascii_strcasecmp(ma->id, mb->id);
}

bool llm_fetch_models(const ColoConfig *cfg, GPtrArray **models_out, char **err_out) {
    llm_ensure_curl_init();
    *models_out = NULL;
    if (cfg && cfg->provider_kind) {
        LlmProviderFetchModelsFn custom_fetch = NULL;
        void *ud = NULL;
        if (llm_lookup_provider_backend(cfg->provider_kind, NULL, &custom_fetch, &ud) &&
            custom_fetch) {
            return custom_fetch(cfg, models_out, err_out, ud);
        }
    }
    g_autofree char *url = config_models_url(cfg);
    if (!url) {
        if (err_out) {
            *err_out = g_strdup("No endpoint URL configured. Use /connect first.");
        }
        return false;
    }
    LlmProto proto = proto_from_cfg(cfg);
    g_autoptr(GString) buf = g_string_new(NULL);
    CURLcode rc = CURLE_OK;
    long status = 0;
    for (int attempt = 0; attempt < 2; attempt++) {
        CURL *curl = curl_easy_init();
        if (!curl) {
            if (err_out) {
                *err_out = g_strdup("Failed to initialize libcurl");
            }
            return false;
        }
        llm_configure_curl_ssl(curl);
        CURLSH *sh = get_llm_curl_share();
        if (sh) {
            curl_easy_setopt(curl, CURLOPT_SHARE, sh);
        }
        g_string_set_size(buf, 0);
        struct curl_slist *headers = NULL;
        headers = curl_slist_append(headers, "Accept: application/json");
        g_autofree char *auth = NULL;
        if (proto == LLM_PROTO_ANTHROPIC) {
            headers = curl_slist_append(headers, "anthropic-version: 2023-06-01");
            if (cfg->api_key && *cfg->api_key) {
                auth = g_strdup_printf("x-api-key: %s", cfg->api_key);
                headers = curl_slist_append(headers, auth);
            }
        } else if (proto == LLM_PROTO_GOOGLE) {
            if (cfg->api_key && *cfg->api_key) {
                auth = g_strdup_printf("x-goog-api-key: %s", cfg->api_key);
                headers = curl_slist_append(headers, auth);
            }
        } else if (cfg->api_key && *cfg->api_key) {
            auth = g_strdup_printf("Authorization: Bearer %s", cfg->api_key);
            headers = curl_slist_append(headers, auth);
        }
        curl_easy_setopt(curl, CURLOPT_URL, url);
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        const char *custom_ua = config_effective_user_agent(cfg);
        if (custom_ua && *custom_ua) {
            curl_easy_setopt(curl, CURLOPT_USERAGENT, custom_ua);
        }
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, mem_write_cb);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, buf);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

        rc = curl_easy_perform(curl);
        status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);

        bool retry_net = (rc != CURLE_OK) && is_retryable_curl_code(rc);
        bool retry_http = (rc == CURLE_OK) && (status == 429 || status >= 500);
        if ((retry_net || retry_http) && attempt == 0) {
            g_usleep(500000UL);
            continue;
        }
        break;
    }

    if (rc != CURLE_OK) {
        if (err_out) {
            *err_out = g_strdup_printf("Could not reach %s: %s", url, curl_easy_strerror(rc));
        }
        return false;
    }
    if (status >= 400) {
        if (err_out) {
            g_autofree char *msg = llm_extract_error_message(buf->str);
            bool dummy = false;
            LlmErrorKind kind = llm_classify_error(status, msg, buf->str, NULL, &dummy);
            *err_out = g_strdup_printf("%s (HTTP %ld from /models): %s", error_kind_label(kind),
                                       status, msg);
        }
        return false;
    }

    g_autoptr(JsonParser) parser = json_parser_new();
    g_autoptr(GError) jerr = NULL;
    if (!json_parser_load_from_data(parser, buf->str, (gssize)buf->len, &jerr)) {
        if (err_out) {
            *err_out = g_strdup_printf("Invalid JSON from /models: %s", jerr->message);
        }
        return false;
    }
    JsonNode *root = json_parser_get_root(parser);
    JsonArray *data = NULL;
    if (root && JSON_NODE_HOLDS_OBJECT(root)) {
        JsonObject *obj = json_node_get_object(root);
        if (json_object_has_member(obj, "data") && !json_object_get_null_member(obj, "data")) {
            data = json_object_get_array_member(obj, "data");
        } else if (json_object_has_member(obj, "models") &&
                   !json_object_get_null_member(obj, "models")) {
            data = json_object_get_array_member(obj, "models");
        }
    } else if (root && JSON_NODE_HOLDS_ARRAY(root)) {
        data = json_node_get_array(root);
    }
    if (!data) {
        if (err_out) {
            *err_out = g_strdup("Endpoint /models returned no model array");
        }
        return false;
    }

    GPtrArray *list = g_ptr_array_new_with_free_func(llm_model_info_free);
    guint len = json_array_get_length(data);
    for (guint i = 0; i < len; i++) {
        JsonNode *elem = json_array_get_element(data, i);
        if (!elem || !JSON_NODE_HOLDS_OBJECT(elem)) {
            continue;
        }
        JsonObject *o = json_node_get_object(elem);
        if (proto == LLM_PROTO_GOOGLE && json_object_has_member(o, "supportedGenerationMethods") &&
            !json_object_get_null_member(o, "supportedGenerationMethods")) {
            JsonArray *methods = json_object_get_array_member(o, "supportedGenerationMethods");
            bool supports_gen = false;
            for (guint j = 0; methods && j < json_array_get_length(methods); j++) {
                const char *m = json_array_get_string_element(methods, j);
                if (m && g_str_equal(m, "generateContent")) {
                    supports_gen = true;
                    break;
                }
            }
            if (!supports_gen) {
                continue;
            }
        }
        const char *id = NULL;
        if (json_object_has_member(o, "id") && !json_object_get_null_member(o, "id")) {
            id = json_object_get_string_member(o, "id");
        } else if (json_object_has_member(o, "name") && !json_object_get_null_member(o, "name")) {
            id = json_object_get_string_member(o, "name");
        }
        if (!id || !*id) {
            continue;
        }
        if (proto == LLM_PROTO_GOOGLE && g_str_has_prefix(id, "models/")) {
            id += 7;
        }
        LlmModelInfo *info = g_new0(LlmModelInfo, 1);
        info->id = g_strdup(id);
        if (json_object_has_member(o, "label") && !json_object_get_null_member(o, "label")) {
            info->label = g_strdup(json_object_get_string_member(o, "label"));
        } else if (json_object_has_member(o, "display_name") &&
                   !json_object_get_null_member(o, "display_name")) {
            info->label = g_strdup(json_object_get_string_member(o, "display_name"));
        } else if (json_object_has_member(o, "displayName") &&
                   !json_object_get_null_member(o, "displayName")) {
            info->label = g_strdup(json_object_get_string_member(o, "displayName"));
        }
        if (json_object_has_member(o, "owned_by") && !json_object_get_null_member(o, "owned_by")) {
            info->owned_by = g_strdup(json_object_get_string_member(o, "owned_by"));
        } else if (proto == LLM_PROTO_ANTHROPIC) {
            info->owned_by = g_strdup("anthropic");
        } else if (proto == LLM_PROTO_GOOGLE) {
            info->owned_by = g_strdup("google");
        }
        info->context_window = extract_model_context_window(o);
        info->max_output_tokens = extract_model_max_output(o);
        info->effort_levels = extract_model_effort_levels(o);
        if (info->context_window >= 4096) {
            llm_remember_model_context(cfg->base_url, info->id, info->context_window);
        }
        if (info->effort_levels && info->effort_levels->len > 0) {
            llm_remember_model_efforts(cfg->base_url, info->id, info->effort_levels);
        }
        g_ptr_array_add(list, info);
    }
    g_ptr_array_sort(list, cmp_model_info);
    *models_out = list;
    return true;
}
