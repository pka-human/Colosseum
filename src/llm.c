#include "llm.h"
#include <curl/curl.h>
#include <json-glib/json-glib.h>
#include <string.h>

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
    g_free(info);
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
    GString *content;
    GString *reasoning;
    LlmUsage usage;
    Finish finish;
    bool got_sse;
    bool saw_finish;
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
        return;
    }
    if (g_str_has_prefix(line, "data:")) {
        st->got_sse = true;
        char *data = line + 5;
        while (*data == ' ') {
            data++;
        }
        if (g_str_equal(data, "[DONE]")) {
            return;
        }
        handle_sse_json(st, data);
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

static LlmResponse *run_stream_attempt(const ColoConfig *cfg, const char *url, const char *payload,
                                       const LlmCallbacks *cb) {
    CURL *curl = curl_easy_init();
    LlmResponse *resp = g_new0(LlmResponse, 1);
    resp->finish = UNKNOWN;
    if (!curl) {
        resp->error = g_strdup("Failed to initialize libcurl");
        resp->finish = STREAM_ERROR;
        return resp;
    }
    StreamState st = {
        .line_buf = g_string_new(NULL),
        .raw_error = g_string_new(NULL),
        .content = g_string_new(NULL),
        .reasoning = g_string_new(NULL),
        .finish = UNKNOWN,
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
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, stream_xfer_cb);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &st);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 20L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 180L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    CURLcode rc = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &resp->http_status);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (st.line_buf->len > 0) {
        process_sse_line(&st, st.line_buf->str);
    }

    resp->cancelled = st.cancelled;
    resp->usage = st.usage;
    resp->content = g_string_free(st.content, false);
    resp->reasoning = g_string_free(st.reasoning, false);

    if (st.cancelled) {
        resp->finish = STREAM_ERROR;
        resp->error = g_strdup("Cancelled");
    } else if (rc != CURLE_OK) {
        resp->finish = STREAM_ERROR;
        resp->error = g_strdup_printf("Network error: %s", curl_easy_strerror(rc));
    } else if (resp->http_status >= 400) {
        resp->finish = STREAM_ERROR;
        g_autofree char *snippet = g_strndup(st.raw_error->str, 400);
        g_strstrip(snippet);
        resp->error = g_strdup_printf("HTTP %ld: %s", resp->http_status,
                                      *snippet ? snippet : "request failed");
    } else if (!st.got_sse && st.raw_error->len > 0) {
        // Fallback: some non-streaming proxies return a single JSON object.
        g_autoptr(JsonParser) p = json_parser_new();
        if (json_parser_load_from_data(p, st.raw_error->str, -1, NULL)) {
            JsonNode *root = json_parser_get_root(p);
            if (root && JSON_NODE_HOLDS_OBJECT(root)) {
                JsonObject *obj = json_node_get_object(root);
                if (json_object_has_member(obj, "usage") &&
                    !json_object_get_null_member(obj, "usage")) {
                    parse_usage_obj(json_object_get_object_member(obj, "usage"), &resp->usage);
                }
                if (json_object_has_member(obj, "choices")) {
                    JsonArray *arr = json_object_get_array_member(obj, "choices");
                    if (arr && json_array_get_length(arr) > 0) {
                        JsonObject *ch = json_array_get_object_element(arr, 0);
                        if (ch && json_object_has_member(ch, "message")) {
                            JsonObject *msg = json_object_get_object_member(ch, "message");
                            if (msg && json_object_has_member(msg, "content") &&
                                !json_object_get_null_member(msg, "content")) {
                                g_free(resp->content);
                                resp->content = g_strdup(json_object_get_string_member(msg, "content"));
                                if (cb && cb->on_content && *resp->content) {
                                    cb->on_content(resp->content, strlen(resp->content),
                                                   cb->userdata);
                                }
                            }
                            if (msg && json_object_has_member(msg, "reasoning_content") &&
                                !json_object_get_null_member(msg, "reasoning_content")) {
                                g_free(resp->reasoning);
                                resp->reasoning =
                                    g_strdup(json_object_get_string_member(msg, "reasoning_content"));
                            }
                        }
                        if (ch && json_object_has_member(ch, "finish_reason") &&
                            !json_object_get_null_member(ch, "finish_reason")) {
                            st.finish =
                                map_finish_reason(json_object_get_string_member(ch, "finish_reason"));
                            st.saw_finish = true;
                        }
                    }
                }
            }
        }
        resp->finish = st.saw_finish ? st.finish : COMPLETE;
    } else {
        resp->finish = st.saw_finish ? st.finish : COMPLETE;
    }

    g_string_free(st.line_buf, true);
    g_string_free(st.raw_error, true);
    return resp;
}

LlmResponse *llm_chat_stream(const ColoConfig *cfg, GPtrArray *messages,
                             const char *prompt_cache_key, const LlmCallbacks *cb) {
    ensure_curl_init();
    g_autofree char *url = config_chat_url(cfg);
    if (!url || !cfg->model || !*cfg->model) {
        LlmResponse *r = g_new0(LlmResponse, 1);
        r->finish = STREAM_ERROR;
        r->error = g_strdup("Provider or model not configured. Run /connect or /model.");
        return r;
    }

    bool send_stream_opts = true;
    bool send_cache_key = prompt_cache_key && *prompt_cache_key;
    bool send_effort = cfg->effort && *cfg->effort && !g_str_equal(cfg->effort, "off");
    int max_tokens = cfg->max_tokens > 0 ? cfg->max_tokens : 32768;

    LlmResponse *resp = NULL;
    for (int attempt = 0; attempt < 5; attempt++) {
        g_autofree char *payload = build_chat_payload(
            cfg, messages, prompt_cache_key, send_stream_opts, send_cache_key, send_effort,
            max_tokens);
        if (resp) {
            llm_response_free(resp);
        }
        resp = run_stream_attempt(cfg, url, payload, cb);
        if (!resp->error || resp->cancelled) {
            return resp;
        }
        if (resp->http_status == 400) {
            // Gracefully strip optional OpenAI extensions that some endpoints reject.
            if (send_cache_key && resp->error && strstr(resp->error, "prompt_cache_key")) {
                send_cache_key = false;
                continue;
            }
            if (send_effort && resp->error &&
                (strstr(resp->error, "reasoning_effort") || strstr(resp->error, "reasoning"))) {
                send_effort = false;
                continue;
            }
            if (send_stream_opts) {
                send_stream_opts = false;
                continue;
            }
            if (send_cache_key) {
                send_cache_key = false;
                continue;
            }
            if (max_tokens > 16384) {
                max_tokens = 16384;
                continue;
            }
            if (send_effort) {
                send_effort = false;
                continue;
            }
        }
        if (resp->http_status == 429 || resp->http_status >= 500) {
            if (attempt < 2) {
                g_usleep((gulong)(attempt + 1) * 1000000UL);
                continue;
            }
        }
        break;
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
    g_autofree char *url = config_models_url(cfg);
    if (!url) {
        if (err_out) {
            *err_out = g_strdup("No endpoint URL configured. Use /connect first.");
        }
        return false;
    }
    CURL *curl = curl_easy_init();
    if (!curl) {
        if (err_out) {
            *err_out = g_strdup("Failed to initialize libcurl");
        }
        return false;
    }
    g_autoptr(GString) buf = g_string_new(NULL);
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

    CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK) {
        if (err_out) {
            *err_out = g_strdup_printf("Could not reach %s: %s", url, curl_easy_strerror(rc));
        }
        return false;
    }
    if (status >= 400) {
        if (err_out) {
            g_autofree char *snip = g_strndup(buf->str, 200);
            g_strstrip(snip);
            *err_out = g_strdup_printf("HTTP %ld from /models: %s", status, snip);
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
