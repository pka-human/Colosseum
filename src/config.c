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

static void add_recent_model(ColoConfig *cfg, const char *model) {
    if (!model || !*model) {
        return;
    }
    for (guint i = 0; i < cfg->recent_models->len; i++) {
        if (g_str_equal(cfg->recent_models->pdata[i], model)) {
            if (i == 0) {
                return;
            }
            char *existing = g_strdup(cfg->recent_models->pdata[i]);
            g_ptr_array_remove_index(cfg->recent_models, i);
            g_ptr_array_insert(cfg->recent_models, 0, existing);
            return;
        }
    }
    g_ptr_array_insert(cfg->recent_models, 0, g_strdup(model));
    while (cfg->recent_models->len > 12) {
        g_ptr_array_remove_index(cfg->recent_models, cfg->recent_models->len - 1);
    }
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
    cfg->recent_models = g_ptr_array_new_with_free_func(g_free);

    g_autofree char *path = config_path();
    g_autoptr(GKeyFile) kf = g_key_file_new();
    if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL)) {
        g_autofree char *url = g_key_file_get_string(kf, "provider", "base_url", NULL);
        if (url && *url) {
            config_set_base_url(cfg, url);
        }
        g_autofree char *key = g_key_file_get_string(kf, "provider", "api_key", NULL);
        if (key && *key) {
            config_set_api_key(cfg, key);
        }
        g_autofree char *model = g_key_file_get_string(kf, "provider", "model", NULL);
        if (model && *model) {
            config_set_model(cfg, model);
        }
        g_autofree char *effort = g_key_file_get_string(kf, "provider", "effort", NULL);
        if (effort && *effort) {
            config_set_effort(cfg, effort);
        }
        g_autoptr(GError) err = NULL;
        int mt = g_key_file_get_integer(kf, "provider", "max_tokens", &err);
        if (!err && mt >= 256 && mt <= 262144) {
            cfg->max_tokens = mt;
        }
        g_clear_error(&err);
        int cw = g_key_file_get_integer(kf, "provider", "context_window", &err);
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
        g_autofree char *recent = g_key_file_get_string(kf, "provider", "recent_models", NULL);
        if (recent && *recent) {
            g_auto(GStrv) parts = g_strsplit(recent, ",", -1);
            for (char **p = parts; *p; p++) {
                char *m = g_strstrip(*p);
                if (*m) {
                    bool dup = false;
                    for (guint i = 0; i < cfg->recent_models->len; i++) {
                        if (g_str_equal(cfg->recent_models->pdata[i], m)) {
                            dup = true;
                            break;
                        }
                    }
                    if (!dup && cfg->recent_models->len < 12) {
                        g_ptr_array_add(cfg->recent_models, g_strdup(m));
                    }
                }
            }
        }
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
    g_key_file_set_string(kf, "provider", "base_url", cfg->base_url ? cfg->base_url : "");
    g_key_file_set_string(kf, "provider", "api_key", cfg->api_key ? cfg->api_key : "");
    g_key_file_set_string(kf, "provider", "model", cfg->model ? cfg->model : "");
    g_key_file_set_string(kf, "provider", "effort", cfg->effort ? cfg->effort : "off");
    g_key_file_set_integer(kf, "provider", "max_tokens", cfg->max_tokens);
    g_key_file_set_integer(kf, "provider", "context_window", cfg->context_window);
    g_key_file_set_boolean(kf, "ui", "show_thoughts", cfg->show_thoughts);
    g_key_file_set_boolean(kf, "protocol", "thoughts", cfg->thoughts_protocol);
    g_key_file_set_boolean(kf, "protocol", "primer", cfg->use_primer);

    if (cfg->recent_models && cfg->recent_models->len > 0) {
        g_autoptr(GString) csv = g_string_new(NULL);
        for (guint i = 0; i < cfg->recent_models->len; i++) {
            g_string_append_printf(csv, "%s%s", i ? "," : "",
                                   (const char *)cfg->recent_models->pdata[i]);
        }
        g_key_file_set_string(kf, "provider", "recent_models", csv->str);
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
    if (cfg->recent_models) {
        g_ptr_array_unref(cfg->recent_models);
    }
    g_free(cfg);
}

void config_set_base_url(ColoConfig *cfg, const char *url) {
    g_free(cfg->base_url);
    cfg->base_url = normalize_base_url(url);
}

void config_set_api_key(ColoConfig *cfg, const char *key) {
    g_free(cfg->api_key);
    cfg->api_key = g_strdup(key ? key : "");
    g_strstrip(cfg->api_key);
}

void config_set_model(ColoConfig *cfg, const char *model) {
    g_free(cfg->model);
    cfg->model = g_strdup(model ? model : "");
    g_strstrip(cfg->model);
    if (*cfg->model) {
        add_recent_model(cfg, cfg->model);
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
