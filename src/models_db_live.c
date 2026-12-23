#include "llm.h"
#include "models_db.h"
#include <curl/curl.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MODELS_DEV_DEFAULT_URL "https://models.dev/api.json"
#define MODELS_DEV_TTL_SEC (24 * 60 * 60)
#define MODELS_DEV_COOLDOWN_SEC (10 * 60)
#define MODELS_DEV_MAX_BYTES (32u * 1024u * 1024u)

typedef struct {
    char *id;
    uint32_t context_window;
    uint32_t max_output;
    uint16_t flags;
} LiveEntry;

typedef struct {
    GHashTable *ctx;   // guint value -> guint weight
    GHashTable *out;   // guint value -> guint weight
    GHashTable *flags; // guint value -> guint weight
} LiveStats;

static GRWLock g_live_lock;
static GMutex g_refresh_lock;
static LiveEntry *g_live_entries = NULL;
static size_t g_live_len = 0;
static bool g_live_disk_loaded = false;
static gint64 g_live_fetched_sec = 0;
static char *g_live_etag = NULL;
static bool g_refresh_in_flight = false;
static gint64 g_last_attempt_sec = 0;

static void free_entries(LiveEntry *entries, size_t len) {
    if (!entries) {
        return;
    }
    for (size_t i = 0; i < len; i++) {
        g_free(entries[i].id);
    }
    g_free(entries);
}

static char *cache_file_path(void) {
    const char *xdg = g_getenv("XDG_CACHE_HOME");
    const char *base = (xdg && *xdg) ? xdg : g_get_user_cache_dir();
    return g_build_filename(base, "colosseum", "models-catalog.tsv", NULL);
}

static int cmp_live_entry(const void *a, const void *b) {
    const LiveEntry *ea = a;
    const LiveEntry *eb = b;
    return strcmp(ea->id, eb->id);
}

static const LiveEntry *bsearch_live(const LiveEntry *entries, size_t len, const char *low) {
    size_t lo = 0, hi = len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int cmp = strcmp(low, entries[mid].id);
        if (cmp == 0) {
            return &entries[mid];
        }
        if (cmp < 0) {
            hi = mid;
        } else {
            lo = mid + 1;
        }
    }
    return NULL;
}

static const LiveEntry *lookup_live_with_free_fallback(const LiveEntry *entries, size_t len,
                                                       const char *low) {
    const LiveEntry *e = bsearch_live(entries, len, low);
    if (e) {
        return e;
    }
    const char *base_orig = strrchr(low, '/');
    if (base_orig && base_orig[1]) {
        e = bsearch_live(entries, len, base_orig + 1);
        if (e) {
            return e;
        }
    }
    if (g_str_has_suffix(low, "-free")) {
        g_autofree char *nf = g_strndup(low, strlen(low) - 5);
        e = bsearch_live(entries, len, nf);
        if (e) {
            return e;
        }
        const char *nf_base = strrchr(nf, '/');
        if (nf_base && nf_base[1]) {
            e = bsearch_live(entries, len, nf_base + 1);
            if (e) {
                return e;
            }
        }
    }
    return NULL;
}

static const LiveEntry *lookup_live_variants(const LiveEntry *entries, size_t len,
                                             const char *model_id) {
    if (!entries || len == 0 || !model_id || !*model_id) {
        return NULL;
    }
    g_autofree char *low = g_ascii_strdown(model_id, -1);
    g_strstrip(low);
    const char *norm = low;
    while (*norm == '~') {
        norm++;
    }
    if (!*norm) {
        return NULL;
    }
    const LiveEntry *e = lookup_live_with_free_fallback(entries, len, norm);
    if (e) {
        return e;
    }
    g_autofree char *copy = g_strdup(norm);
    char *colon = strrchr(copy, ':');
    if (colon && colon[1]) {
        *colon = '\0';
        e = lookup_live_with_free_fallback(entries, len, copy);
        if (e) {
            return e;
        }
    }
    return NULL;
}

static bool write_catalog_tsv(const char *path, gint64 fetched_sec, const char *etag,
                              const LiveEntry *entries, size_t len, char **err_out) {
    g_autofree char *dir = g_path_get_dirname(path);
    if (!dir || g_mkdir_with_parents(dir, 0700) < 0) {
        if (err_out) {
            *err_out = g_strdup("models.dev cache: failed to create cache directory");
        }
        return false;
    }
    g_autoptr(GString) buf = g_string_sized_new(len * 48 + 128);
    g_string_append_printf(buf, "# schema=%d fetched=%" G_GINT64_FORMAT " etag=%s\n",
                           MODELS_DB_CACHE_SCHEMA, fetched_sec, (etag && *etag) ? etag : "");
    for (size_t i = 0; i < len; i++) {
        g_string_append_printf(buf, "%s\t%u\t%u\t%x\n", entries[i].id,
                               (unsigned)entries[i].context_window,
                               (unsigned)entries[i].max_output, (unsigned)entries[i].flags);
    }
    g_autoptr(GError) gerr = NULL;
    if (!g_file_set_contents_full(path, buf->str, (gssize)buf->len, G_FILE_SET_CONTENTS_CONSISTENT,
                                  0600, &gerr)) {
        if (err_out) {
            *err_out = g_strdup_printf("models.dev cache: failed to write TSV: %s",
                                       gerr ? gerr->message : "unknown error");
        }
        return false;
    }
    return true;
}

static void load_disk_locked(void) {
    if (g_live_disk_loaded) {
        return;
    }
    g_live_disk_loaded = true;
    g_autofree char *path = cache_file_path();
    g_autofree char *data = NULL;
    gsize dlen = 0;
    if (!g_file_get_contents(path, &data, &dlen, NULL) || !data || dlen == 0) {
        return;
    }
    g_autoptr(GArray) arr = g_array_new(FALSE, FALSE, sizeof(LiveEntry));
    bool need_sort = false;
    const char *prev_id = NULL;
    const char *p = data;
    const char *end = data + dlen;
    bool first_line = true;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t llen = nl ? (size_t)(nl - p) : (size_t)(end - p);
        while (llen > 0 && p[llen - 1] == '\r') {
            llen--;
        }
        if (llen > 0) {
            g_autofree char *line = g_strndup(p, llen);
            if (first_line && line[0] == '#') {
                int schema = 0;
                const char *sp = strstr(line, "schema=");
                if (sp) {
                    schema = (int)g_ascii_strtoll(sp + 7, NULL, 10);
                }
                gint64 fetched = 0;
                const char *fp = strstr(line, "fetched=");
                if (fp) {
                    fetched = g_ascii_strtoll(fp + 8, NULL, 10);
                }
                if (schema != MODELS_DB_CACHE_SCHEMA || fetched < models_db_snapshot_sec()) {
                    // Reject incompatible schema or disk cache older than compiled models_db.c;
                    // clear ETag so next refresh downloads fresh JSON instead of getting 304.
                    g_live_fetched_sec = 0;
                    g_clear_pointer(&g_live_etag, g_free);
                    return;
                }
                g_live_fetched_sec = fetched;
                const char *ep = strstr(line, "etag=");
                if (ep) {
                    g_free(g_live_etag);
                    g_live_etag = g_strstrip(g_strdup(ep + 5));
                    if (!*g_live_etag) {
                        g_clear_pointer(&g_live_etag, g_free);
                    }
                }
            } else if (first_line) {
                // Headerless legacy TSV file: ignore and trigger clean refresh.
                g_live_fetched_sec = 0;
                g_clear_pointer(&g_live_etag, g_free);
                return;
            } else if (line[0] != '#') {
                g_auto(GStrv) parts = g_strsplit(line, "\t", 4);
                if (parts && parts[0] && *parts[0] && parts[1] && parts[2] && parts[3]) {
                    guint64 ctx = g_ascii_strtoull(parts[1], NULL, 10);
                    guint64 out_tok = g_ascii_strtoull(parts[2], NULL, 10);
                    guint64 flags = g_ascii_strtoull(parts[3], NULL, 16);
                    if (ctx >= 4096 && ctx <= 20000000) {
                        LiveEntry e = {
                            .id = g_strdup(parts[0]),
                            .context_window = (uint32_t)ctx,
                            .max_output = (uint32_t)MIN(out_tok, 20000000u),
                            .flags = (uint16_t)flags,
                        };
                        if (prev_id && strcmp(prev_id, e.id) > 0) {
                            need_sort = true;
                        }
                        g_array_append_val(arr, e);
                        prev_id = g_array_index(arr, LiveEntry, arr->len - 1).id;
                    }
                }
            }
            first_line = false;
        }
        p = nl ? nl + 1 : end;
    }
    if (arr->len > 0) {
        size_t n = arr->len;
        LiveEntry *entries = (LiveEntry *)(void *)g_array_free(g_steal_pointer(&arr), FALSE);
        if (need_sort) {
            qsort(entries, n, sizeof(LiveEntry), cmp_live_entry);
        }
        free_entries(g_live_entries, g_live_len);
        g_live_entries = entries;
        g_live_len = n;
    }
}

static void ensure_disk_loaded(void) {
    g_rw_lock_reader_lock(&g_live_lock);
    bool loaded = g_live_disk_loaded;
    g_rw_lock_reader_unlock(&g_live_lock);
    if (!loaded) {
        g_rw_lock_writer_lock(&g_live_lock);
        load_disk_locked();
        g_rw_lock_writer_unlock(&g_live_lock);
    }
}

bool models_db_find(const char *model_id, ModelDbEntry *out) {
    if (!model_id || !*model_id) {
        return false;
    }
    ensure_disk_loaded();
    g_rw_lock_reader_lock(&g_live_lock);
    const LiveEntry *live = (g_live_fetched_sec >= models_db_snapshot_sec())
                                ? lookup_live_variants(g_live_entries, g_live_len, model_id)
                                : NULL;
    if (live) {
        if (out) {
            out->id = NULL;
            out->context_window = live->context_window;
            out->max_output = live->max_output;
            out->flags = live->flags;
        }
        g_rw_lock_reader_unlock(&g_live_lock);
        return true;
    }
    g_rw_lock_reader_unlock(&g_live_lock);

    const ModelDbEntry *stat = models_db_lookup(model_id);
    if (stat) {
        if (out) {
            *out = *stat;
        }
        return true;
    }
    return false;
}

static bool is_first_party_provider(const char *id) {
    if (!id) {
        return false;
    }
    static const char *const fp[] = {
        "openai", "anthropic", "google", "deepseek", "xai", "mistral", "qwen", "moonshotai", "zai",
        "subq",
    };
    for (size_t i = 0; i < G_N_ELEMENTS(fp); i++) {
        if (g_ascii_strcasecmp(id, fp[i]) == 0) {
            return true;
        }
    }
    return false;
}

static void live_stats_free(gpointer data) {
    LiveStats *st = data;
    if (!st) {
        return;
    }
    if (st->ctx) g_hash_table_unref(st->ctx);
    if (st->out) g_hash_table_unref(st->out);
    if (st->flags) g_hash_table_unref(st->flags);
    g_free(st);
}

static void bump_weight(GHashTable *map, guint val, guint weight) {
    gpointer k = GUINT_TO_POINTER(val);
    guint cur = GPOINTER_TO_UINT(g_hash_table_lookup(map, k));
    g_hash_table_replace(map, k, GUINT_TO_POINTER(cur + weight));
}

static guint pick_best(GHashTable *map) {
    guint best_val = 0;
    guint best_w = 0;
    bool first = true;
    GHashTableIter it;
    gpointer k, v;
    g_hash_table_iter_init(&it, map);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        guint val = GPOINTER_TO_UINT(k);
        guint w = GPOINTER_TO_UINT(v);
        if (first || w > best_w || (w == best_w && val > best_val)) {
            best_val = val;
            best_w = w;
            first = false;
        }
    }
    return best_val;
}

static uint16_t extract_model_flags(JsonObject *model) {
    uint16_t flags = 0;
    if (json_object_has_member(model, "reasoning") &&
        !json_object_get_null_member(model, "reasoning")) {
        JsonNode *rn = json_object_get_member(model, "reasoning");
        if (JSON_NODE_HOLDS_VALUE(rn) && json_node_get_value_type(rn) == G_TYPE_BOOLEAN &&
            json_node_get_boolean(rn)) {
            flags |= MODEL_FLAG_REASONING;
        }
    }
    if (json_object_has_member(model, "modalities") &&
        JSON_NODE_HOLDS_OBJECT(json_object_get_member(model, "modalities"))) {
        JsonObject *mods = json_object_get_object_member(model, "modalities");
        if (json_object_has_member(mods, "input") &&
            JSON_NODE_HOLDS_ARRAY(json_object_get_member(mods, "input"))) {
            JsonArray *in_arr = json_object_get_array_member(mods, "input");
            for (guint i = 0; in_arr && i < json_array_get_length(in_arr); i++) {
                JsonNode *el = json_array_get_element(in_arr, i);
                if (el && JSON_NODE_HOLDS_VALUE(el) &&
                    json_node_get_value_type(el) == G_TYPE_STRING &&
                    g_ascii_strcasecmp(json_node_get_string(el), "image") == 0) {
                    flags |= MODEL_FLAG_VISION;
                    break;
                }
            }
        }
    }
    if (json_object_has_member(model, "reasoning_options") &&
        JSON_NODE_HOLDS_ARRAY(json_object_get_member(model, "reasoning_options"))) {
        JsonArray *opts = json_object_get_array_member(model, "reasoning_options");
        for (guint i = 0; opts && i < json_array_get_length(opts); i++) {
            JsonNode *on = json_array_get_element(opts, i);
            if (!on || !JSON_NODE_HOLDS_OBJECT(on)) {
                continue;
            }
            JsonObject *oo = json_node_get_object(on);
            if (!json_object_has_member(oo, "type") ||
                json_object_get_null_member(oo, "type")) {
                continue;
            }
            JsonNode *tn = json_object_get_member(oo, "type");
            if (!JSON_NODE_HOLDS_VALUE(tn) || json_node_get_value_type(tn) != G_TYPE_STRING) {
                continue;
            }
            const char *t = json_node_get_string(tn);
            if (g_str_equal(t, "toggle")) {
                flags |= MODEL_FLAG_TOGGLE;
            } else if (g_str_equal(t, "budget_tokens")) {
                flags |= MODEL_FLAG_BUDGET_TOKENS;
            } else if (g_str_equal(t, "effort") && json_object_has_member(oo, "values") &&
                       JSON_NODE_HOLDS_ARRAY(json_object_get_member(oo, "values"))) {
                JsonArray *vals = json_object_get_array_member(oo, "values");
                for (guint j = 0; vals && j < json_array_get_length(vals); j++) {
                    JsonNode *vn = json_array_get_element(vals, j);
                    if (!vn || !JSON_NODE_HOLDS_VALUE(vn) ||
                        json_node_get_value_type(vn) != G_TYPE_STRING) {
                        continue;
                    }
                    g_autofree char *vlow = g_ascii_strdown(json_node_get_string(vn), -1);
                    g_strstrip(vlow);
                    if (g_str_equal(vlow, "none")) flags |= MODEL_FLAG_EFFORT_NONE;
                    else if (g_str_equal(vlow, "minimal")) flags |= MODEL_FLAG_EFFORT_MINIMAL;
                    else if (g_str_equal(vlow, "low")) flags |= MODEL_FLAG_EFFORT_LOW;
                    else if (g_str_equal(vlow, "medium")) flags |= MODEL_FLAG_EFFORT_MEDIUM;
                    else if (g_str_equal(vlow, "high")) flags |= MODEL_FLAG_EFFORT_HIGH;
                    else if (g_str_equal(vlow, "xhigh")) flags |= MODEL_FLAG_EFFORT_XHIGH;
                    else if (g_str_equal(vlow, "max")) flags |= MODEL_FLAG_EFFORT_MAX;
                }
            }
        }
    }
    return flags;
}

static void record_key(GHashTable *stats, const char *raw_key, guint ctx, guint out_tok,
                       uint16_t flags, guint weight) {
    if (!raw_key || !*raw_key) {
        return;
    }
    g_autofree char *key = g_ascii_strdown(raw_key, -1);
    g_strstrip(key);
    if (!*key || strchr(key, '\t') || strchr(key, '\n') || strchr(key, '\r')) {
        return;
    }
    LiveStats *st = g_hash_table_lookup(stats, key);
    if (!st) {
        st = g_new0(LiveStats, 1);
        st->ctx = g_hash_table_new(g_direct_hash, g_direct_equal);
        st->out = g_hash_table_new(g_direct_hash, g_direct_equal);
        st->flags = g_hash_table_new(g_direct_hash, g_direct_equal);
        g_hash_table_replace(stats, g_strdup(key), st);
    }
    bump_weight(st->ctx, ctx, weight);
    if (out_tok > 0 && out_tok <= 20000000u) {
        bump_weight(st->out, out_tok, weight);
    }
    bump_weight(st->flags, (guint)flags, weight);
}

static void record_key_and_base(GHashTable *stats, GHashTable *seen_keys, const char *k, guint ctx,
                                guint out_tok, uint16_t flags, guint weight) {
    if (!k || !*k) {
        return;
    }
    if (!g_hash_table_contains(seen_keys, k)) {
        g_hash_table_add(seen_keys, g_strdup(k));
        record_key(stats, k, ctx, out_tok, flags, weight);
    }
    const char *slash = strrchr(k, '/');
    if (slash && slash[1] && !g_hash_table_contains(seen_keys, slash + 1)) {
        g_hash_table_add(seen_keys, g_strdup(slash + 1));
        record_key(stats, slash + 1, ctx, out_tok, flags, weight);
    }
}

static bool parse_models_dev_json(const char *json, gsize len, LiveEntry **entries_out,
                                  size_t *len_out, char **err_out) {
    g_autoptr(JsonParser) parser = json_parser_new();
    g_autoptr(GError) jerr = NULL;
    if (!json_parser_load_from_data(parser, json, (gssize)len, &jerr)) {
        if (err_out) {
            *err_out = g_strdup_printf("models.dev JSON parse error: %s",
                                       jerr ? jerr->message : "invalid JSON");
        }
        return false;
    }
    JsonNode *root = json_parser_get_root(parser);
    if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
        if (err_out) {
            *err_out = g_strdup("models.dev JSON root is not an object");
        }
        return false;
    }
    JsonObject *root_obj = json_node_get_object(root);
    g_autoptr(GHashTable) stats =
        g_hash_table_new_full(g_str_hash, g_str_equal, g_free, live_stats_free);
    GList *providers = json_object_get_members(root_obj);
    for (GList *pl = providers; pl; pl = pl->next) {
        const char *prov_id = pl->data;
        JsonNode *pn = json_object_get_member(root_obj, prov_id);
        if (!pn || !JSON_NODE_HOLDS_OBJECT(pn)) {
            continue;
        }
        JsonObject *pobj = json_node_get_object(pn);
        if (!json_object_has_member(pobj, "models") ||
            !JSON_NODE_HOLDS_OBJECT(json_object_get_member(pobj, "models"))) {
            continue;
        }
        JsonObject *models = json_object_get_object_member(pobj, "models");
        guint weight = is_first_party_provider(prov_id) ? 10u : 1u;
        GList *mkeys = json_object_get_members(models);
        for (GList *ml = mkeys; ml; ml = ml->next) {
            const char *mid = ml->data;
            JsonNode *mn = json_object_get_member(models, mid);
            if (!mn || !JSON_NODE_HOLDS_OBJECT(mn)) {
                continue;
            }
            JsonObject *mobj = json_node_get_object(mn);
            if (!json_object_has_member(mobj, "limit") ||
                !JSON_NODE_HOLDS_OBJECT(json_object_get_member(mobj, "limit"))) {
                continue;
            }
            JsonObject *lim = json_object_get_object_member(mobj, "limit");
            if (!json_object_has_member(lim, "context") ||
                json_object_get_null_member(lim, "context")) {
                continue;
            }
            gint64 ctx_raw = json_object_get_int_member(lim, "context");
            if (ctx_raw < 4096 || ctx_raw > 20000000) {
                continue;
            }
            guint out_tok = 0;
            if (json_object_has_member(lim, "output") &&
                !json_object_get_null_member(lim, "output")) {
                gint64 o = json_object_get_int_member(lim, "output");
                if (o > 0 && o <= 20000000) {
                    out_tok = (guint)o;
                }
            }
            uint16_t flags = extract_model_flags(mobj);
            g_autoptr(GHashTable) seen =
                g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
            record_key_and_base(stats, seen, mid, (guint)ctx_raw, out_tok, flags, weight);
            if (json_object_has_member(mobj, "id") && !json_object_get_null_member(mobj, "id")) {
                JsonNode *idn = json_object_get_member(mobj, "id");
                if (JSON_NODE_HOLDS_VALUE(idn) && json_node_get_value_type(idn) == G_TYPE_STRING) {
                    record_key_and_base(stats, seen, json_node_get_string(idn), (guint)ctx_raw,
                                        out_tok, flags, weight);
                }
            }
            if (json_object_has_member(mobj, "canonical_model_id") &&
                !json_object_get_null_member(mobj, "canonical_model_id")) {
                JsonNode *cn = json_object_get_member(mobj, "canonical_model_id");
                if (JSON_NODE_HOLDS_VALUE(cn) && json_node_get_value_type(cn) == G_TYPE_STRING) {
                    record_key_and_base(stats, seen, json_node_get_string(cn), (guint)ctx_raw,
                                        out_tok, flags, weight);
                }
            }
        }
        g_list_free(mkeys);
    }
    g_list_free(providers);

    size_t n = g_hash_table_size(stats);
    if (n == 0) {
        if (err_out) {
            *err_out = g_strdup("models.dev response contained no valid model entries");
        }
        return false;
    }
    LiveEntry *entries = g_new0(LiveEntry, n);
    size_t idx = 0;
    GHashTableIter it;
    gpointer k, v;
    g_hash_table_iter_init(&it, stats);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        LiveStats *st = v;
        entries[idx].id = g_strdup(k);
        entries[idx].context_window = (uint32_t)pick_best(st->ctx);
        entries[idx].max_output = (uint32_t)pick_best(st->out);
        entries[idx].flags = (uint16_t)pick_best(st->flags);
        idx++;
    }
    qsort(entries, n, sizeof(LiveEntry), cmp_live_entry);
    *entries_out = entries;
    *len_out = n;
    return true;
}

typedef struct {
    GString *body;
    char *etag;
} FetchBuf;

static size_t fetch_write_cb(char *ptr, size_t size, size_t nmemb, void *ud) {
    FetchBuf *fb = ud;
    size_t n = size * nmemb;
    if (fb->body->len + n > MODELS_DEV_MAX_BYTES) {
        return 0;
    }
    g_string_append_len(fb->body, ptr, (gssize)n);
    return n;
}

static size_t fetch_header_cb(char *buffer, size_t size, size_t nmemb, void *ud) {
    FetchBuf *fb = ud;
    size_t n = size * nmemb;
    if (n > 5 && g_ascii_strncasecmp(buffer, "etag:", 5) == 0) {
        g_autofree char *val = g_strndup(buffer + 5, n - 5);
        g_strstrip(val);
        if (*val && strlen(val) <= 256 && !strchr(val, '\n') && !strchr(val, '\r')) {
            g_free(fb->etag);
            fb->etag = g_steal_pointer(&val);
        }
    }
    return n;
}

bool models_db_refresh_sync_url(const char *url, char **err_out) {
    ensure_disk_loaded();
    g_autofree char *cur_etag = NULL;
    g_rw_lock_reader_lock(&g_live_lock);
    cur_etag = g_strdup(g_live_etag);
    g_rw_lock_reader_unlock(&g_live_lock);

    const char *env_url = g_getenv("COLOSSEUM_MODELS_DEV_URL");
    const char *target = (url && *url) ? url : ((env_url && *env_url) ? env_url : MODELS_DEV_DEFAULT_URL);

    CURL *curl = curl_easy_init();
    if (!curl) {
        if (err_out) {
            *err_out = g_strdup("models.dev refresh: failed to initialize libcurl");
        }
        return false;
    }
    llm_configure_curl_ssl(curl);
    FetchBuf fb = {.body = g_string_new(NULL), .etag = NULL};
    struct curl_slist *headers = NULL;
    headers = curl_slist_append(headers, "Accept: application/json");
    g_autofree char *inm = NULL;
    if (cur_etag && *cur_etag) {
        inm = g_strdup_printf("If-None-Match: %s", cur_etag);
        headers = curl_slist_append(headers, inm);
    }
    curl_easy_setopt(curl, CURLOPT_URL, target);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "Colosseum");
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, fetch_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &fb);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, fetch_header_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &fb);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 8L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    gint64 now_sec = g_get_real_time() / G_USEC_PER_SEC;
    if (rc != CURLE_OK) {
        if (err_out) {
            *err_out = g_strdup_printf("models.dev fetch failed: %s", curl_easy_strerror(rc));
        }
        g_string_free(fb.body, true);
        g_free(fb.etag);
        return false;
    }
    g_autofree char *path = cache_file_path();
    if (status == 304) {
        g_rw_lock_writer_lock(&g_live_lock);
        g_live_fetched_sec = now_sec;
        if (fb.etag && *fb.etag) {
            g_free(g_live_etag);
            g_live_etag = g_steal_pointer(&fb.etag);
        }
        write_catalog_tsv(path, g_live_fetched_sec, g_live_etag, g_live_entries, g_live_len, NULL);
        g_rw_lock_writer_unlock(&g_live_lock);
        g_string_free(fb.body, true);
        g_free(fb.etag);
        return true;
    }
    if (status != 200) {
        if (err_out) {
            *err_out = g_strdup_printf("models.dev fetch returned HTTP %ld", status);
        }
        g_string_free(fb.body, true);
        g_free(fb.etag);
        return false;
    }

    LiveEntry *entries = NULL;
    size_t n = 0;
    bool ok = parse_models_dev_json(fb.body->str, fb.body->len, &entries, &n, err_out);
    g_string_free(fb.body, true);
    if (!ok) {
        g_free(fb.etag);
        return false;
    }
    if (!write_catalog_tsv(path, now_sec, fb.etag, entries, n, err_out)) {
        free_entries(entries, n);
        g_free(fb.etag);
        return false;
    }
    g_rw_lock_writer_lock(&g_live_lock);
    free_entries(g_live_entries, g_live_len);
    g_live_entries = entries;
    g_live_len = n;
    g_live_fetched_sec = now_sec;
    g_free(g_live_etag);
    g_live_etag = g_steal_pointer(&fb.etag);
    g_live_disk_loaded = true;
    g_rw_lock_writer_unlock(&g_live_lock);
    return true;
}

static gpointer refresh_thread_fn(gpointer data) {
    (void)data;
    models_db_refresh_sync_url(NULL, NULL);
    g_mutex_lock(&g_refresh_lock);
    g_refresh_in_flight = false;
    g_mutex_unlock(&g_refresh_lock);
    return NULL;
}

void models_db_refresh_async(const char *missing_model_id) {
    const char *disable = g_getenv("COLOSSEUM_NO_MODELS_DEV");
    if (disable && (g_str_equal(disable, "1") || g_ascii_strcasecmp(disable, "true") == 0)) {
        return;
    }
    ensure_disk_loaded();
    gint64 now_sec = g_get_real_time() / G_USEC_PER_SEC;
    g_rw_lock_reader_lock(&g_live_lock);
    bool stale = (g_live_fetched_sec == 0 || (now_sec - g_live_fetched_sec) >= MODELS_DEV_TTL_SEC);
    g_rw_lock_reader_unlock(&g_live_lock);

    ModelDbEntry tmp;
    bool missing = (missing_model_id && *missing_model_id && !models_db_find(missing_model_id, &tmp));
    if (!stale && !missing) {
        return;
    }
    g_mutex_lock(&g_refresh_lock);
    if (g_refresh_in_flight ||
        (g_last_attempt_sec > 0 && (now_sec - g_last_attempt_sec) < MODELS_DEV_COOLDOWN_SEC)) {
        g_mutex_unlock(&g_refresh_lock);
        return;
    }
    g_refresh_in_flight = true;
    g_last_attempt_sec = now_sec;
    g_mutex_unlock(&g_refresh_lock);

    GThread *th = g_thread_new("colo-models-dev", refresh_thread_fn, NULL);
    if (th) {
        g_thread_unref(th);
    } else {
        g_mutex_lock(&g_refresh_lock);
        g_refresh_in_flight = false;
        g_mutex_unlock(&g_refresh_lock);
    }
}

void models_db_live_reset_for_test(void) {
    g_rw_lock_writer_lock(&g_live_lock);
    free_entries(g_live_entries, g_live_len);
    g_live_entries = NULL;
    g_live_len = 0;
    g_live_disk_loaded = false;
    g_live_fetched_sec = 0;
    g_clear_pointer(&g_live_etag, g_free);
    g_rw_lock_writer_unlock(&g_live_lock);

    g_mutex_lock(&g_refresh_lock);
    g_last_attempt_sec = 0;
    g_refresh_in_flight = false;
    g_mutex_unlock(&g_refresh_lock);
}
