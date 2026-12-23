#pragma once
#include "config.h"
#include "profile.h"
#include <glib.h>
#include <stdbool.h>

typedef enum {
    STUDIO_KIND_PACK = 0,
    STUDIO_KIND_PERSONA,
    STUDIO_KIND_SKILL,
    STUDIO_KIND_MCP
} StudioKind;

typedef struct {
    bool valid;
    char *filename;
    char *name;
    bool is_persona;
    char *error;
    GPtrArray *commands; // char*
    GPtrArray *skills;   // char*
} StudioValidation;

void studio_validation_free(StudioValidation *v);
StudioValidation *studio_validation_copy(const StudioValidation *src);

StudioValidation *studio_validate_draft(StudioKind kind, bool prefer_ini, const char *filename,
                                        const char *code);

char *studio_template_for(StudioKind kind, bool prefer_ini, char **default_filename_out);

typedef struct {
    void (*on_status)(const char *text, void *ud);
    void (*on_draft)(const StudioValidation *v, const char *code, void *ud);
    bool (*should_cancel)(void *ud);
    void *userdata;
} StudioAiCallbacks;

typedef struct {
    bool ok;
    bool waiting_ask;
    char *filename;
    char *code;
    StudioValidation *validation;
    char *message;
    char *ask_question;
    char *ask_body;
    char *error;
} StudioAiResult;

void studio_ai_result_free(StudioAiResult *r);

StudioAiResult *studio_ai_build(const ColoConfig *cfg, const ProtocolProfile *cur_prof,
                                const char *workspace_root, StudioKind kind, bool prefer_ini,
                                const char *filename, const char *current_code, const char *prompt,
                                GPtrArray *history_lines, const StudioAiCallbacks *cb);
