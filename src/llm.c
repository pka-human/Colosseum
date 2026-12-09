#include "llm.h"
#include "gladius.h"
#include <curl/curl.h>
#include <json-glib/json-glib.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define RETRY_AFTER_MAX_MS 120000

static void ensure_curl_init(void) {
    static gsize inited = 0;
    if (g_once_init_enter(&inited)) {
        curl_global_init(CURL_GLOBAL_DEFAULT);
        g_once_init_leave(&inited, 1);
    }
}

LlmMessage *llm_message_new(const char *role, const char *content) {
    LlmMessage *m = g_new0(LlmMessage, 1);
    m->role = g_strdup(role);
    m->content = g_strdup(content ? content : "");
    return m;
}

void llm_message_free(gpointer data) {
    LlmMessage *m = data;
    if (!m) {
        return;
    }
    g_free(m->role);
    g_free(m->content);
    if (m->images) {
        g_ptr_array_unref(m->images);
    }
    g_free(m);
}

void llm_response_free(LlmResponse *resp) {
    if (!resp) {
        return;
    }
    g_free(resp->content);
    g_free(resp->reasoning);
    g_free(resp->error);
    g_free(resp->raw_error);
    g_free(resp->gladius_session_id);
    g_free(resp->gladius_account_id);
    g_free(resp->gladius_mode);
    g_free(resp->gladius_model_label);
    g_free(resp->gladius_channel);
    g_free(resp->gladius_routed_org);
    g_free(resp->gladius_fallback);
    g_free(resp->gladius_error_code);
    g_free(resp);
}

void llm_model_info_free(gpointer data) {
    LlmModelInfo *info = data;
    if (!info) {
        return;
    }
    g_free(info->id);
    g_free(info->label);
    g_free(info->owned_by);
    g_free(info->provider_name);
    g_free(info->model_name);
    g_free(info->session_id);
    g_free(info->account_id);
    g_free(info->channel);
    g_free(info->capabilities);
    g_free(info->sibling_summary);
    g_free(info);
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
            if (json_object_has_member(obj, "error") &&
                !json_object_get_null_member(obj, "error")) {
                JsonNode *en = json_object_get_member(obj, "error");
                if (en && JSON_NODE_HOLDS_OBJECT(en)) {
                    JsonObject *eobj = json_node_get_object(en);
                    msg = json_nonempty_str(eobj, "message");
                    if (!msg && json_object_has_member(eobj, "metadata") &&
                        !json_object_get_null_member(eobj, "metadata")) {
                        JsonNode *mn = json_object_get_member(eobj, "metadata");
                        if (mn && JSON_NODE_HOLDS_OBJECT(mn)) {
                            msg = json_nonempty_str(json_node_get_object(mn), "raw");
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
            if (msg) {
                return truncate_utf8(msg, 300);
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

static char *build_chat_payload(const ColoConfig *cfg, GPtrArray *messages,
                                const char *prompt_cache_key, bool send_stream_opts,
                                bool send_cache_key, bool send_effort, int max_tokens) {
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);

    json_builder_set_member_name(b, "model");
    json_builder_add_string_value(b, cfg->model);

    json_builder_set_member_name(b, "stream");
    json_builder_add_boolean_value(b, TRUE);

    if (max_tokens > 0) {
        json_builder_set_member_name(b, "max_tokens");
        json_builder_add_int_value(b, max_tokens);
    }

    if (send_effort && cfg->effort && *cfg->effort && !g_str_equal(cfg->effort, "off")) {
        json_builder_set_member_name(b, "reasoning_effort");
        json_builder_add_string_value(b, cfg->effort);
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

    g_autoptr(JsonGenerator) gen = json_generator_new();
    JsonNode *root = json_builder_get_root(b);
    json_generator_set_root(gen, root);
    char *json_str = json_generator_to_data(gen, NULL);
    json_node_unref(root);
    return json_str;
}

typedef struct {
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
    if (g_str_equal(fr, "stop") || g_str_equal(fr, "end_turn")) {
        return COMPLETE;
    }
    if (g_str_equal(fr, "length") || g_str_equal(fr, "max_tokens")) {
        return LENGTH;
    }
    if (g_str_equal(fr, "content_filter")) {
        return FILTER;
    }
    return COMPLETE;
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
    if (st->raw_error->len < 4096) {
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

static LlmResponse *run_stream_attempt(const ColoConfig *cfg, const char *url, const char *payload,
                                       const LlmCallbacks *cb, CURLcode *curl_rc_out) {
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
    StreamState st = {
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
    if (cfg->api_key && *cfg->api_key) {
        auth = g_strdup_printf("Authorization: Bearer %s", cfg->api_key);
        headers = curl_slist_append(headers, auth);
    }

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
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

    if (st.line_buf->len > 0) {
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
                                if (msg && json_object_has_member(msg, "content") &&
                                    !json_object_get_null_member(msg, "content")) {
                                    g_free(resp->content);
                                    resp->content =
                                        g_strdup(json_object_get_string_member(msg, "content"));
                                    if (cb && cb->on_content && *resp->content) {
                                        cb->on_content(resp->content, strlen(resp->content),
                                                       cb->userdata);
                                    }
                                }
                                if (msg && json_object_has_member(msg, "reasoning_content") &&
                                    !json_object_get_null_member(msg, "reasoning_content")) {
                                    g_free(resp->reasoning);
                                    resp->reasoning = g_strdup(
                                        json_object_get_string_member(msg, "reasoning_content"));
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
static GHashTable *g_no_effort_models = NULL; // "url\nmodel" -> GINT_TO_POINTER(1)

static bool is_no_effort_model(const char *url, const char *model) {
    if (!url || !model) {
        return false;
    }
    g_autofree char *key = g_strdup_printf("%s\n%s", url, model);
    g_mutex_lock(&g_no_effort_lock);
    bool found = g_no_effort_models && g_hash_table_contains(g_no_effort_models, key);
    g_mutex_unlock(&g_no_effort_lock);
    return found;
}

static void remember_no_effort_model(const char *url, const char *model) {
    if (!url || !model) {
        return;
    }
    g_mutex_lock(&g_no_effort_lock);
    if (!g_no_effort_models) {
        g_no_effort_models = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    }
    if (g_hash_table_size(g_no_effort_models) < 256) {
        g_hash_table_add(g_no_effort_models, g_strdup_printf("%s\n%s", url, model));
    }
    g_mutex_unlock(&g_no_effort_lock);
}

static bool err_mentions_effort_or_thinking(const LlmResponse *resp) {
    return err_mentions_ci(resp, "reasoning_effort") || err_mentions_ci(resp, "reasoning") ||
           err_mentions_ci(resp, "thinking") || err_mentions_ci(resp, "think") ||
           err_mentions_ci(resp, "effort");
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

LlmResponse *llm_chat_stream(const ColoConfig *cfg, GPtrArray *messages,
                             const char *prompt_cache_key, const LlmCallbacks *cb) {
    ensure_curl_init();
    if (config_is_gladius(cfg)) {
        GladiusTurnOpts opts = {
            .is_auxiliary = true,
            .auto_delete = true,
        };
        return gladius_turn_stream(cfg, messages, &opts, cb);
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

    bool send_stream_opts = true;
    bool send_cache_key = prompt_cache_key && *prompt_cache_key;
    bool send_effort = cfg->effort && *cfg->effort && !g_str_equal(cfg->effort, "off") &&
                       !is_no_effort_model(url, cfg->model);
    int max_tokens = cfg->max_tokens > 0 ? cfg->max_tokens : 32768;

    int max_retries = 6;
    if (cb && cb->max_retries < 0) {
        max_retries = 0;
    } else if (cb && cb->max_retries > 0) {
        max_retries = cb->max_retries;
    }

    int param_fallbacks = 0;
    int retries = 0;
    int timeouts = 0;
    LlmResponse *resp = NULL;

    for (;;) {
        g_autofree char *payload = build_chat_payload(
            cfg, messages, prompt_cache_key, send_stream_opts, send_cache_key, send_effort,
            max_tokens);
        if (resp) {
            llm_response_free(resp);
        }
        CURLcode curl_rc = CURLE_OK;
        resp = run_stream_attempt(cfg, url, payload, cb, &curl_rc);
        if (!resp->error || resp->cancelled) {
            return resp;
        }

        // Targeted HTTP 400/422 fallback for incompatible optional OpenAI parameters.
        if (resp->error_kind == LLM_ERR_INVALID_REQUEST &&
            (resp->http_status == 400 || resp->http_status == 422) && param_fallbacks < 5) {
            // Check explicit parameter errors first (e.g. Ollama's `"gemma3:270m" does not
            // support thinking`) before generic unknown-field fallbacks.
            if (send_effort && err_mentions_effort_or_thinking(resp)) {
                send_effort = false;
                remember_no_effort_model(url, cfg->model);
                param_fallbacks++;
                continue;
            }
            if (send_cache_key && err_mentions_ci(resp, "prompt_cache_key")) {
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
                max_tokens = max_tokens > 16384 ? 16384 : 8192;
                param_fallbacks++;
                continue;
            }
            if (err_mentions_unknown_field(resp)) {
                if (send_cache_key) {
                    send_cache_key = false;
                    param_fallbacks++;
                    continue;
                }
                if (send_effort) {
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

        g_autofree char *reason =
            resp->http_status > 0
                ? g_strdup_printf("%s (%ld)", error_kind_label(resp->error_kind), resp->http_status)
                : g_strdup(error_kind_label(resp->error_kind));
        if (!sleep_cancellable_with_retry_cb(cb, retries, max_retries, delay_ms, reason)) {
            resp->cancelled = true;
            resp->error_kind = LLM_ERR_CANCELLED;
            g_free(resp->error);
            resp->error = g_strdup("Cancelled");
            return resp;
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

static int cmp_model_info(gconstpointer a, gconstpointer b) {
    const LlmModelInfo *ma = *(LlmModelInfo *const *)a;
    const LlmModelInfo *mb = *(LlmModelInfo *const *)b;
    return g_ascii_strcasecmp(ma->id, mb->id);
}

bool llm_fetch_models(const ColoConfig *cfg, GPtrArray **models_out, char **err_out) {
    ensure_curl_init();
    *models_out = NULL;
    if (config_is_gladius(cfg)) {
        return gladius_fetch_models(cfg, false, false, models_out, NULL, err_out);
    }
    g_autofree char *url = config_models_url(cfg);
    if (!url) {
        if (err_out) {
            *err_out = g_strdup("No endpoint URL configured. Use /connect first.");
        }
        return false;
    }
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
        g_string_set_size(buf, 0);
        struct curl_slist *headers = NULL;
        headers = curl_slist_append(headers, "Accept: application/json");
        g_autofree char *auth = NULL;
        if (cfg->api_key && *cfg->api_key) {
            auth = g_strdup_printf("Authorization: Bearer %s", cfg->api_key);
            headers = curl_slist_append(headers, auth);
        }
        curl_easy_setopt(curl, CURLOPT_URL, url);
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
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
        const char *id = NULL;
        if (json_object_has_member(o, "id") && !json_object_get_null_member(o, "id")) {
            id = json_object_get_string_member(o, "id");
        } else if (json_object_has_member(o, "name") && !json_object_get_null_member(o, "name")) {
            id = json_object_get_string_member(o, "name");
        }
        if (!id || !*id) {
            continue;
        }
        LlmModelInfo *info = g_new0(LlmModelInfo, 1);
        info->id = g_strdup(id);
        if (json_object_has_member(o, "label") && !json_object_get_null_member(o, "label")) {
            info->label = g_strdup(json_object_get_string_member(o, "label"));
        }
        if (json_object_has_member(o, "owned_by") && !json_object_get_null_member(o, "owned_by")) {
            info->owned_by = g_strdup(json_object_get_string_member(o, "owned_by"));
        }
        g_ptr_array_add(list, info);
    }
    g_ptr_array_sort(list, cmp_model_info);
    *models_out = list;
    return true;
}
