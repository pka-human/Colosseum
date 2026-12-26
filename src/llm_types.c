#include "llm.h"
#include <string.h>

typedef struct {
    char *provider_kind;
    LlmProviderChatFn chat_fn;
    LlmProviderFetchModelsFn fetch_models_fn;
    void *userdata;
} RegisteredProviderBackend;

static GMutex g_provider_lock;
static GPtrArray *g_provider_backends = NULL;

static void registered_provider_free(gpointer data) {
    RegisteredProviderBackend *b = data;
    if (!b) {
        return;
    }
    g_free(b->provider_kind);
    g_free(b);
}

void llm_register_provider_backend(const char *provider_kind, LlmProviderChatFn chat_fn,
                                   LlmProviderFetchModelsFn fetch_models_fn, void *userdata) {
    if (!provider_kind || !*provider_kind) {
        return;
    }
    g_mutex_lock(&g_provider_lock);
    if (!g_provider_backends) {
        g_provider_backends = g_ptr_array_new_with_free_func(registered_provider_free);
    }
    for (guint i = 0; i < g_provider_backends->len; i++) {
        RegisteredProviderBackend *ex = g_provider_backends->pdata[i];
        if (g_ascii_strcasecmp(ex->provider_kind, provider_kind) == 0) {
            ex->chat_fn = chat_fn;
            ex->fetch_models_fn = fetch_models_fn;
            ex->userdata = userdata;
            g_mutex_unlock(&g_provider_lock);
            return;
        }
    }
    RegisteredProviderBackend *b = g_new0(RegisteredProviderBackend, 1);
    b->provider_kind = g_strdup(provider_kind);
    b->chat_fn = chat_fn;
    b->fetch_models_fn = fetch_models_fn;
    b->userdata = userdata;
    g_ptr_array_add(g_provider_backends, b);
    g_mutex_unlock(&g_provider_lock);
}

bool llm_has_provider_backend(const char *provider_kind) {
    if (!provider_kind || !*provider_kind) {
        return false;
    }
    bool found = false;
    g_mutex_lock(&g_provider_lock);
    if (g_provider_backends) {
        for (guint i = 0; i < g_provider_backends->len; i++) {
            const RegisteredProviderBackend *b = g_provider_backends->pdata[i];
            if (g_ascii_strcasecmp(b->provider_kind, provider_kind) == 0) {
                found = true;
                break;
            }
        }
    }
    g_mutex_unlock(&g_provider_lock);
    return found;
}

bool llm_lookup_provider_backend(const char *provider_kind, LlmProviderChatFn *chat_out,
                                 LlmProviderFetchModelsFn *fetch_out, void **userdata_out) {
    if (chat_out) {
        *chat_out = NULL;
    }
    if (fetch_out) {
        *fetch_out = NULL;
    }
    if (userdata_out) {
        *userdata_out = NULL;
    }
    if (!provider_kind || !*provider_kind) {
        return false;
    }
    bool found = false;
    g_mutex_lock(&g_provider_lock);
    if (g_provider_backends) {
        for (guint i = 0; i < g_provider_backends->len; i++) {
            const RegisteredProviderBackend *b = g_provider_backends->pdata[i];
            if (g_ascii_strcasecmp(b->provider_kind, provider_kind) == 0) {
                if (chat_out) {
                    *chat_out = b->chat_fn;
                }
                if (fetch_out) {
                    *fetch_out = b->fetch_models_fn;
                }
                if (userdata_out) {
                    *userdata_out = b->userdata;
                }
                found = true;
                break;
            }
        }
    }
    g_mutex_unlock(&g_provider_lock);
    return found;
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
    if (resp->provider_meta && resp->provider_meta_free) {
        resp->provider_meta_free(resp->provider_meta);
    }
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
    g_clear_pointer(&info->effort_levels, g_ptr_array_unref);
    g_free(info);
}

int llm_estimate_tokens(const char *text) {
    if (!text || !*text) {
        return 0;
    }
    gint64 ascii = 0, non_ascii = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p;) {
        if (*p < 0x80) {
            ascii++;
            p++;
        } else {
            gunichar c = g_utf8_get_char_validated((const char *)p, -1);
            if (c == (gunichar)-1 || c == (gunichar)-2) {
                non_ascii++;
                p++;
            } else {
                non_ascii++;
                p = (const unsigned char *)g_utf8_next_char((const char *)p);
            }
        }
    }
    // ASCII code/prose averages ~4 bytes/token; non-ASCII is deliberately counted 1:1.
    return (int)((ascii + 3) / 4 + non_ascii + 1);
}
