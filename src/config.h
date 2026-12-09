#pragma once
#include <glib.h>
#include <stdbool.h>

typedef enum {
    MODEL_SLOT_MAIN = 0,
    MODEL_SLOT_EXPLORE,
    MODEL_SLOT_WORK,
    MODEL_SLOT_REVIEW,
    MODEL_SLOT_TITLE,
    MODEL_SLOT_COUNT
} ModelSlot;

typedef struct {
    char *id;
    char *name;
    char *kind; // "openai" (default) or "gladius"
    char *base_url;
    char *api_key;
    char *model;
    char *model_explore;
    char *model_work;
    char *model_review;
    char *model_title;
    char *gladius_bin;
    char *gladius_account;
    bool gladius_auto_start;
    GPtrArray *recent_models; // char*
} ProviderConfig;

typedef struct ColoConfig {
    char *provider_kind; // "openai" or "gladius" (synced with active provider)
    char *base_url;
    char *api_key;
    char *model;
    char *model_explore;
    char *model_work;
    char *model_review;
    char *model_title;
    char *gladius_bin;
    char *gladius_account;
    bool gladius_auto_start;
    char *effort; // "off", "low", "medium", "high"
    int max_tokens;
    int context_window;
    bool show_thoughts;
    bool thoughts_protocol;
    bool use_primer;
    bool auto_title;
    GPtrArray *recent_models; // char* (synced with active provider)
    GPtrArray *providers;     // ProviderConfig*
    char *active_provider;    // ProviderConfig.id
} ColoConfig;

ColoConfig *config_load(void);
bool config_save(const ColoConfig *cfg, GError **err);
void config_free(ColoConfig *cfg);

ProviderConfig *config_active_provider(ColoConfig *cfg);
ProviderConfig *config_find_provider(ColoConfig *cfg, const char *id);
ProviderConfig *config_upsert_provider(ColoConfig *cfg, const char *id, const char *name,
                                       const char *base_url, const char *api_key,
                                       const char *model);
ProviderConfig *config_upsert_gladius(ColoConfig *cfg, const char *id, const char *name,
                                      const char *base_url, const char *api_key, const char *model,
                                      const char *gladius_bin, const char *gladius_account,
                                      bool auto_start);
bool config_select_provider(ColoConfig *cfg, const char *id);
bool config_delete_provider(ColoConfig *cfg, const char *id);

void config_set_base_url(ColoConfig *cfg, const char *url);
void config_set_api_key(ColoConfig *cfg, const char *key);
void config_set_model(ColoConfig *cfg, const char *model);
const char *config_slot_name(ModelSlot slot);
bool config_parse_model_slot(const char *name, ModelSlot *out);
const char *config_get_slot_model(const ColoConfig *cfg, ModelSlot slot);
bool config_is_oneshot_prepared(const char *model);
bool config_set_slot_model(ColoConfig *cfg, ModelSlot slot, const char *model, char **err_out);
bool config_consume_oneshot_prepared(ColoConfig *cfg, const char *claimed_session_id);
void config_set_gladius_bin(ColoConfig *cfg, const char *bin);
void config_set_gladius_account(ColoConfig *cfg, const char *account);
bool config_set_effort(ColoConfig *cfg, const char *effort);
bool config_is_gladius(const ColoConfig *cfg);
bool config_is_connected(const ColoConfig *cfg);

char *config_chat_url(const ColoConfig *cfg);
char *config_models_url(const ColoConfig *cfg);
char *config_path(void);
