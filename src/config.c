#include "config.h"
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *const EFFORTS[] = {"off", "low", "medium", "high"};

char *config_path(void) {
    return g_build_filename(g_get_user_config_dir(), "colosseum", "config.ini", NULL);
}

static char *normalize_base_url(const char *url) {
    if (!url || !*url) {
        return g_strdup("");
    }
    char *s = g_strdup(url);
    g_strstrip(s);
    size_t len = strlen(s);
    while (len > 0 && s[len - 1] == '/') {
        s[--len] = '\0';
    }
    const char *suffix = "/chat/completions";
    size_t slen = strlen(suffix);
    if (len > slen && !strcmp(s + len - slen, suffix)) {
        s[len - slen] = '\0';
    }
    return s;
}

static void provider_free(gpointer data) {
    ProviderConfig *p = data;
    if (!p) {
        return;
    }
    g_free(p->id);
    g_free(p->name);
    g_free(p->base_url);
    g_free(p->api_key);
    g_free(p->model);
    if (p->recent_models) {
        g_ptr_array_unref(p->recent_models);
    }
    g_free(p);
}

static void add_recent_to(GPtrArray *list, const char *model) {
    if (!list || !model || !*model) {
        return;
    }
    for (guint i = 0; i < list->len; i++) {
        if (g_str_equal(list->pdata[i], model)) {
            if (i == 0) {
                return;
            }
            char *existing = g_strdup(list->pdata[i]);
            g_ptr_array_remove_index(list, i);
            g_ptr_array_insert(list, 0, existing);
            return;
        }
    }
    g_ptr_array_insert(list, 0, g_strdup(model));
    while (list->len > 12) {
        g_ptr_array_remove_index(list, list->len - 1);
    }
}

static void load_recent_csv(GPtrArray *list, const char *csv) {
    if (!list || !csv || !*csv) {
        return;
    }
    g_auto(GStrv) parts = g_strsplit(csv, ",", -1);
    for (char **p = parts; *p; p++) {
        char *m = g_strstrip(*p);
        if (!*m) {
            continue;
        }
        bool dup = false;
        for (guint i = 0; i < list->len; i++) {
            if (g_str_equal(list->pdata[i], m)) {
                dup = true;
                break;
            }
        }
        if (!dup && list->len < 12) {
            g_ptr_array_add(list, g_strdup(m));
        }
    }
}

static char *guess_provider_name(const char *url) {
    if (!url || !*url) {
        return g_strdup("Default");
    }
    g_autofree char *low = g_ascii_strdown(url, -1);
    if (strstr(low, "api.openai.com")) {
        return g_strdup("OpenAI");
    }
    if (strstr(low, "openrouter.ai")) {
        return g_strdup("OpenRouter");
    }
    if (strstr(low, "tokenharbor.ai")) {
        return g_strdup("TokenHarbor");
    }
    if (strstr(low, "api.deepseek.com")) {
        return g_strdup("DeepSeek");
    }
    if (strstr(low, "api.groq.com")) {
        return g_strdup("Groq");
    }
    if (strstr(low, "11434")) {
        return g_strdup("Ollama");
    }
    if (strstr(low, "localhost") || strstr(low, "127.0.0.1")) {
        return g_strdup("Local");
    }
    const char *host = strstr(url, "://");
    host = host ? host + 3 : url;
    size_t len = strcspn(host, ":/");
    return len > 0 ? g_strndup(host, len) : g_strdup("Custom");
}

static char *slugify_unique(const ColoConfig *cfg, const char *name) {
    GString *slug = g_string_new(NULL);
    for (const char *p = name ? name : ""; *p && slug->len < 28; p++) {
        if (g_ascii_isalnum(*p)) {
            g_string_append_c(slug, g_ascii_tolower(*p));
        } else if ((*p == ' ' || *p == '-' || *p == '_' || *p == '.') && slug->len > 0 &&
                   slug->str[slug->len - 1] != '-') {
            g_string_append_c(slug, '-');
        }
    }
    while (slug->len > 0 && slug->str[slug->len - 1] == '-') {
        g_string_truncate(slug, slug->len - 1);
    }
    if (!slug->len) {
        g_string_assign(slug, "provider");
    }
    g_autofree char *base = g_string_free(slug, false);
    if (!config_find_provider((ColoConfig *)cfg, base)) {
        return g_strdup(base);
    }
    for (int n = 2; n < 1000; n++) {
        char *cand = g_strdup_printf("%s-%d", base, n);
        if (!config_find_provider((ColoConfig *)cfg, cand)) {
            return cand;
        }
        g_free(cand);
    }
    return g_strdup_printf("%s-x", base);
}

static void sync_from_active(ColoConfig *cfg) {
    ProviderConfig *p = config_active_provider(cfg);
    g_free(cfg->base_url);
    g_free(cfg->api_key);
    g_free(cfg->model);
    g_ptr_array_set_size(cfg->recent_models, 0);
    if (p) {
        cfg->base_url = g_strdup(p->base_url ? p->base_url : "");
        cfg->api_key = g_strdup(p->api_key ? p->api_key : "");
        cfg->model = g_strdup(p->model ? p->model : "");
        if (p->recent_models) {
            for (guint i = 0; i < p->recent_models->len; i++) {
                g_ptr_array_add(cfg->recent_models, g_strdup(p->recent_models->pdata[i]));
            }
        }
    } else {
        cfg->base_url = g_strdup("");
        cfg->api_key = g_strdup("");
        cfg->model = g_strdup("");
    }
}

ProviderConfig *config_find_provider(ColoConfig *cfg, const char *id) {
    if (!cfg || !id || !*id || !cfg->providers) {
        return NULL;
    }
    for (guint i = 0; i < cfg->providers->len; i++) {
        ProviderConfig *p = cfg->providers->pdata[i];
        if (g_str_equal(p->id, id)) {
            return p;
        }
    }
    return NULL;
}

ProviderConfig *config_active_provider(ColoConfig *cfg) {
    if (!cfg || !cfg->providers || !cfg->providers->len) {
        return NULL;
    }
    ProviderConfig *p = config_find_provider(cfg, cfg->active_provider);
    return p ? p : cfg->providers->pdata[0];
}

ProviderConfig *config_upsert_provider(ColoConfig *cfg, const char *id, const char *name,
                                       const char *base_url, const char *api_key,
                                       const char *model) {
    if (!cfg) {
        return NULL;
    }
    g_autofree char *norm_url = normalize_base_url(base_url);
    g_autofree char *clean_name =
        (name && *name) ? g_strstrip(g_strdup(name)) : guess_provider_name(norm_url);
    ProviderConfig *p = (id && *id) ? config_find_provider(cfg, id) : NULL;
    if (!p) {
        p = g_new0(ProviderConfig, 1);
        p->id = (id && *id) ? g_strdup(id) : slugify_unique(cfg, clean_name);
        p->recent_models = g_ptr_array_new_with_free_func(g_free);
        g_ptr_array_add(cfg->providers, p);
    }
    g_free(p->name);
    p->name = g_strdup(clean_name);
    g_free(p->base_url);
    p->base_url = g_strdup(norm_url);
    g_free(p->api_key);
    p->api_key = g_strdup(api_key ? api_key : "");
    g_strstrip(p->api_key);
    if (model) {
        g_free(p->model);
        p->model = g_strdup(model);
        g_strstrip(p->model);
        if (*p->model) {
            add_recent_to(p->recent_models, p->model);
        }
    } else if (!p->model) {
        p->model = g_strdup("");
    }
    if (!cfg->active_provider || !*cfg->active_provider || g_str_equal(cfg->active_provider, p->id)) {
        g_free(cfg->active_provider);
        cfg->active_provider = g_strdup(p->id);
        sync_from_active(cfg);
    }
    return p;
}

bool config_select_provider(ColoConfig *cfg, const char *id) {
    ProviderConfig *p = config_find_provider(cfg, id);
    if (!p) {
        return false;
    }
    g_free(cfg->active_provider);
    cfg->active_provider = g_strdup(p->id);
    sync_from_active(cfg);
    return true;
}

bool config_delete_provider(ColoConfig *cfg, const char *id) {
    if (!cfg || !id || !*id) {
        return false;
    }
    for (guint i = 0; i < cfg->providers->len; i++) {
        ProviderConfig *p = cfg->providers->pdata[i];
        if (g_str_equal(p->id, id)) {
            bool was_active = cfg->active_provider && g_str_equal(cfg->active_provider, id);
            g_ptr_array_remove_index(cfg->providers, i);
            if (was_active) {
                g_free(cfg->active_provider);
                if (cfg->providers->len > 0) {
                    ProviderConfig *first = cfg->providers->pdata[0];
                    cfg->active_provider = g_strdup(first->id);
                } else {
                    cfg->active_provider = g_strdup("");
                }
                sync_from_active(cfg);
            }
            return true;
        }
    }
    return false;
}

ColoConfig *config_load(void) {
    ColoConfig *cfg = g_new0(ColoConfig, 1);
    cfg->base_url = g_strdup("");
    cfg->api_key = g_strdup("");
    cfg->model = g_strdup("");
    cfg->effort = g_strdup("low");
    cfg->max_tokens = 32768;
    cfg->context_window = 128000;
    cfg->show_thoughts = false;
    cfg->thoughts_protocol = false;
    cfg->use_primer = true;
    cfg->auto_title = true;
    cfg->recent_models = g_ptr_array_new_with_free_func(g_free);
    cfg->providers = g_ptr_array_new_with_free_func(provider_free);
    cfg->active_provider = g_strdup("");

    g_autofree char *path = config_path();
    g_autoptr(GKeyFile) kf = g_key_file_new();
    if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL)) {
        // 1. Load named [provider.<id>] sections.
        g_auto(GStrv) groups = g_key_file_get_groups(kf, NULL);
        for (char **g = groups; groups && *g; g++) {
            if (!g_str_has_prefix(*g, "provider.")) {
                continue;
            }
            const char *pid = *g + strlen("provider.");
            if (!*pid) {
                continue;
            }
            g_autofree char *name = g_key_file_get_string(kf, *g, "name", NULL);
            g_autofree char *url = g_key_file_get_string(kf, *g, "base_url", NULL);
            g_autofree char *key = g_key_file_get_string(kf, *g, "api_key", NULL);
            g_autofree char *model = g_key_file_get_string(kf, *g, "model", NULL);
            g_autofree char *recent = g_key_file_get_string(kf, *g, "recent_models", NULL);
            if (!url || !*url) {
                continue;
            }
            ProviderConfig *p = config_upsert_provider(cfg, pid, name, url, key, model ? model : "");
            load_recent_csv(p->recent_models, recent);
        }

        // 2. Active provider from [general] or legacy [provider].
        g_autofree char *act = g_key_file_get_string(kf, "general", "active_provider", NULL);
        if (act && *act && config_find_provider(cfg, act)) {
            config_select_provider(cfg, act);
        } else if (cfg->providers->len > 0) {
            ProviderConfig *first = cfg->providers->pdata[0];
            config_select_provider(cfg, first->id);
        }

        // 3. Legacy single [provider] migration if no [provider.<id>] existed.
        if (cfg->providers->len == 0 && g_key_file_has_group(kf, "provider")) {
            g_autofree char *url = g_key_file_get_string(kf, "provider", "base_url", NULL);
            g_autofree char *key = g_key_file_get_string(kf, "provider", "api_key", NULL);
            g_autofree char *model = g_key_file_get_string(kf, "provider", "model", NULL);
            g_autofree char *recent = g_key_file_get_string(kf, "provider", "recent_models", NULL);
            if ((url && *url) || (key && *key) || (model && *model)) {
                ProviderConfig *p =
                    config_upsert_provider(cfg, NULL, NULL, url ? url : "", key ? key : "",
                                           model ? model : "");
                load_recent_csv(p->recent_models, recent);
                config_select_provider(cfg, p->id);
            }
        }

        // 4. Shared settings (read from [general] with fallback to legacy [provider]).
        const char *sec = g_key_file_has_group(kf, "general") ? "general" : "provider";
        g_autofree char *effort = g_key_file_get_string(kf, sec, "effort", NULL);
        if (!effort) {
            effort = g_key_file_get_string(kf, "provider", "effort", NULL);
        }
        if (effort && *effort) {
            config_set_effort(cfg, effort);
        }
        g_autoptr(GError) err = NULL;
        int mt = g_key_file_get_integer(kf, sec, "max_tokens", &err);
        if (err) {
            g_clear_error(&err);
            mt = g_key_file_get_integer(kf, "provider", "max_tokens", &err);
        }
        if (!err && mt >= 256 && mt <= 262144) {
            cfg->max_tokens = mt;
        }
        g_clear_error(&err);
        int cw = g_key_file_get_integer(kf, sec, "context_window", &err);
        if (err) {
            g_clear_error(&err);
            cw = g_key_file_get_integer(kf, "provider", "context_window", &err);
        }
        if (!err && cw >= 8192 && cw <= 2000000) {
            cfg->context_window = cw;
        }
        g_clear_error(&err);
        bool st = g_key_file_get_boolean(kf, "ui", "show_thoughts", &err);
        if (!err) {
            cfg->show_thoughts = st;
        }
        g_clear_error(&err);
        bool tp = g_key_file_get_boolean(kf, "protocol", "thoughts", &err);
        if (!err) {
            cfg->thoughts_protocol = tp;
        }
        g_clear_error(&err);
        bool up = g_key_file_get_boolean(kf, "protocol", "primer", &err);
        if (!err) {
            cfg->use_primer = up;
        }
        g_clear_error(&err);
        bool at = g_key_file_get_boolean(kf, "ui", "auto_title", &err);
        if (!err) {
            cfg->auto_title = at;
        }
        g_clear_error(&err);
    }

    // Environment overrides if config values are empty.
    if (!*cfg->base_url) {
        const char *env_url = g_getenv("COLOSSEUM_BASE_URL");
        if (!env_url || !*env_url) {
            env_url = g_getenv("OPENAI_BASE_URL");
        }
        if (env_url && *env_url) {
            config_set_base_url(cfg, env_url);
        }
    }
    if (!*cfg->api_key) {
        const char *env_key = g_getenv("COLOSSEUM_API_KEY");
        if (!env_key || !*env_key) {
            env_key = g_getenv("OPENAI_API_KEY");
        }
        if (!env_key || !*env_key) {
            env_key = g_getenv("TOKENHARBOR_API_KEY");
        }
        if (env_key && *env_key) {
            config_set_api_key(cfg, env_key);
        }
    }
    const char *env_model = g_getenv("COLOSSEUM_MODEL");
    if (env_model && *env_model && !*cfg->model) {
        config_set_model(cfg, env_model);
    }
    const char *env_effort = g_getenv("COLOSSEUM_EFFORT");
    if (env_effort && *env_effort) {
        config_set_effort(cfg, env_effort);
    }

    return cfg;
}

bool config_save(const ColoConfig *cfg, GError **err) {
    g_autofree char *path = config_path();
    g_autofree char *dir = g_path_get_dirname(path);
    if (g_mkdir_with_parents(dir, 0700) < 0) {
        g_set_error(err, G_FILE_ERROR, g_file_error_from_errno(errno),
                    "Could not create config directory: %s", g_strerror(errno));
        return false;
    }

    g_autoptr(GKeyFile) kf = g_key_file_new();
    g_key_file_set_string(kf, "general", "active_provider",
                          cfg->active_provider ? cfg->active_provider : "");
    g_key_file_set_string(kf, "general", "effort", cfg->effort ? cfg->effort : "low");
    g_key_file_set_integer(kf, "general", "max_tokens", cfg->max_tokens);
    g_key_file_set_integer(kf, "general", "context_window", cfg->context_window);
    g_key_file_set_boolean(kf, "ui", "show_thoughts", cfg->show_thoughts);
    g_key_file_set_boolean(kf, "ui", "auto_title", cfg->auto_title);
    g_key_file_set_boolean(kf, "protocol", "thoughts", cfg->thoughts_protocol);
    g_key_file_set_boolean(kf, "protocol", "primer", cfg->use_primer);

    for (guint i = 0; cfg->providers && i < cfg->providers->len; i++) {
        ProviderConfig *p = cfg->providers->pdata[i];
        g_autofree char *grp = g_strdup_printf("provider.%s", p->id);
        g_key_file_set_string(kf, grp, "name", p->name ? p->name : p->id);
        g_key_file_set_string(kf, grp, "base_url", p->base_url ? p->base_url : "");
        g_key_file_set_string(kf, grp, "api_key", p->api_key ? p->api_key : "");
        g_key_file_set_string(kf, grp, "model", p->model ? p->model : "");
        if (p->recent_models && p->recent_models->len > 0) {
            g_autoptr(GString) csv = g_string_new(NULL);
            for (guint j = 0; j < p->recent_models->len; j++) {
                g_string_append_printf(csv, "%s%s", j ? "," : "",
                                       (const char *)p->recent_models->pdata[j]);
            }
            g_key_file_set_string(kf, grp, "recent_models", csv->str);
        }
    }

    gsize len = 0;
    g_autofree char *data = g_key_file_to_data(kf, &len, err);
    if (!data) {
        return false;
    }

    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        g_set_error(err, G_FILE_ERROR, g_file_error_from_errno(errno),
                    "Could not write config: %s", g_strerror(errno));
        return false;
    }
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w < 0 && errno == EINTR) {
            continue;
        }
        if (w <= 0) {
            int saved = errno;
            close(fd);
            g_set_error(err, G_FILE_ERROR, g_file_error_from_errno(saved),
                        "Could not save config: %s", g_strerror(saved));
            return false;
        }
        off += (size_t)w;
    }
    fchmod(fd, 0600);
    close(fd);
    return true;
}

void config_free(ColoConfig *cfg) {
    if (!cfg) {
        return;
    }
    g_free(cfg->base_url);
    g_free(cfg->api_key);
    g_free(cfg->model);
    g_free(cfg->effort);
    g_free(cfg->active_provider);
    if (cfg->recent_models) {
        g_ptr_array_unref(cfg->recent_models);
    }
    if (cfg->providers) {
        g_ptr_array_unref(cfg->providers);
    }
    g_free(cfg);
}

static ProviderConfig *ensure_active_provider(ColoConfig *cfg) {
    ProviderConfig *p = config_active_provider(cfg);
    if (!p) {
        p = config_upsert_provider(cfg, NULL, NULL, cfg->base_url, cfg->api_key, cfg->model);
    }
    return p;
}

void config_set_base_url(ColoConfig *cfg, const char *url) {
    g_free(cfg->base_url);
    cfg->base_url = normalize_base_url(url);
    if (*cfg->base_url) {
        ProviderConfig *p = ensure_active_provider(cfg);
        g_free(p->base_url);
        p->base_url = g_strdup(cfg->base_url);
        if (g_str_equal(p->name, "Default")) {
            g_free(p->name);
            p->name = guess_provider_name(p->base_url);
        }
    }
}

void config_set_api_key(ColoConfig *cfg, const char *key) {
    g_free(cfg->api_key);
    cfg->api_key = g_strdup(key ? key : "");
    g_strstrip(cfg->api_key);
    ProviderConfig *p = config_active_provider(cfg);
    if (p) {
        g_free(p->api_key);
        p->api_key = g_strdup(cfg->api_key);
    }
}

void config_set_model(ColoConfig *cfg, const char *model) {
    g_free(cfg->model);
    cfg->model = g_strdup(model ? model : "");
    g_strstrip(cfg->model);
    if (*cfg->model) {
        add_recent_to(cfg->recent_models, cfg->model);
    }
    ProviderConfig *p = config_active_provider(cfg);
    if (p) {
        g_free(p->model);
        p->model = g_strdup(cfg->model);
        if (*cfg->model) {
            add_recent_to(p->recent_models, cfg->model);
        }
    }
}

bool config_set_effort(ColoConfig *cfg, const char *effort) {
    if (!effort) {
        return false;
    }
    g_autofree char *low = g_ascii_strdown(effort, -1);
    g_strstrip(low);
    if (g_str_equal(low, "none")) {
        g_free(low);
        low = g_strdup("off");
    }
    for (size_t i = 0; i < G_N_ELEMENTS(EFFORTS); i++) {
        if (g_str_equal(low, EFFORTS[i])) {
            g_free(cfg->effort);
            cfg->effort = g_strdup(EFFORTS[i]);
            return true;
        }
    }
    return false;
}

bool config_is_connected(const ColoConfig *cfg) {
    return cfg && cfg->base_url && *cfg->base_url && cfg->model && *cfg->model;
}

char *config_chat_url(const ColoConfig *cfg) {
    if (!cfg || !cfg->base_url || !*cfg->base_url) {
        return NULL;
    }
    return g_strdup_printf("%s/chat/completions", cfg->base_url);
}

char *config_models_url(const ColoConfig *cfg) {
    if (!cfg || !cfg->base_url || !*cfg->base_url) {
        return NULL;
    }
    return g_strdup_printf("%s/models", cfg->base_url);
}
