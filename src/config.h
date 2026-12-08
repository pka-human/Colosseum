#pragma once
#include <glib.h>
#include <stdbool.h>

typedef struct {
    char *base_url;
    char *api_key;
    char *model;
    char *effort; // "off", "low", "medium", "high"
    int max_tokens;
    int context_window;
    bool show_thoughts;
    bool thoughts_protocol;
    bool use_primer;
    GPtrArray *recent_models; // char*
} ColoConfig;

ColoConfig *config_load(void);
bool config_save(const ColoConfig *cfg, GError **err);
void config_free(ColoConfig *cfg);

void config_set_base_url(ColoConfig *cfg, const char *url);
void config_set_api_key(ColoConfig *cfg, const char *key);
void config_set_model(ColoConfig *cfg, const char *model);
bool config_set_effort(ColoConfig *cfg, const char *effort);
bool config_is_connected(const ColoConfig *cfg);

char *config_chat_url(const ColoConfig *cfg);
char *config_models_url(const ColoConfig *cfg);
char *config_path(void);
