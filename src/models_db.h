#pragma once
#include <glib.h>
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    MODEL_FLAG_NONE = 0,
    MODEL_FLAG_REASONING = 1u << 0,
    MODEL_FLAG_EFFORT_NONE = 1u << 1,
    MODEL_FLAG_EFFORT_MINIMAL = 1u << 2,
    MODEL_FLAG_EFFORT_LOW = 1u << 3,
    MODEL_FLAG_EFFORT_MEDIUM = 1u << 4,
    MODEL_FLAG_EFFORT_HIGH = 1u << 5,
    MODEL_FLAG_EFFORT_XHIGH = 1u << 6,
    MODEL_FLAG_EFFORT_MAX = 1u << 7,
    MODEL_FLAG_TOGGLE = 1u << 8,
    MODEL_FLAG_BUDGET_TOKENS = 1u << 9,
    MODEL_FLAG_VISION = 1u << 10,
    MODEL_FLAG_NO_REASONING = 1u << 11,
} ModelDbFlags;

#define MODELS_DB_CACHE_SCHEMA 2

#define MODEL_FLAG_ANY_EFFORT                                                                      \
    (MODEL_FLAG_EFFORT_MINIMAL | MODEL_FLAG_EFFORT_LOW | MODEL_FLAG_EFFORT_MEDIUM |                \
     MODEL_FLAG_EFFORT_HIGH | MODEL_FLAG_EFFORT_XHIGH | MODEL_FLAG_EFFORT_MAX)

typedef struct {
    const char *id;
    uint32_t context_window;
    uint32_t max_output;
    uint16_t flags;
} ModelDbEntry;

// Enable or disable automatic models.dev catalog lookup/fetching.
// Explicit per-model overrides and --models-file continue to apply.
void models_db_set_disabled(bool disabled);

// Returns true when automatic models.dev fetching/cache lookup is disabled
// (via models_db_set_disabled(true) or COLOSSEUM_NO_MODELS_DEV=1/true).
bool models_db_is_disabled(void);

// Load an offline models catalog file (models.dev JSON, flat JSON object, or TSV with optional
// header and hex or comma-separated flag names). Disables remote fetching while active.
// Passing NULL or "" clears the custom file and restores normal cache/live behavior.
bool models_db_set_file(const char *path, char **err_out);

// Parse human-readable override strings into (flags, flag_mask).
// `reasoning`: NULL/""/"auto", "off"/"none", "effort"/"adaptive", "budget"/"budget_tokens", "toggle".
// `efforts`: NULL/"" or CSV of off/none/minimal/low/medium/high/xhigh/max.
// `vision`: -1 unchanged, 0 disable, 1 enable.
bool models_db_parse_override_flags(const char *reasoning, const char *efforts, int vision,
                                    uint16_t *flags_out, uint16_t *mask_out, char **err_out);

// Register or replace an explicit per-model override. Pass NULL or "*" for wildcard fallback.
// Non-zero context_window/max_output override catalog values; flags are masked by flag_mask.
bool models_db_set_override(const char *model_id, uint32_t context_window, uint32_t max_output,
                            uint16_t flags, uint16_t flag_mask);

// Clear all registered per-model overrides.
void models_db_clear_overrides(void);

// Thread-safe value-copy lookup checking per-model overrides overlaid on the live cached or
// offline-file catalog. Sets `out->id = NULL`. Returns true if found in catalog or overrides.
bool models_db_find(const char *model_id, ModelDbEntry *out);

// Look up a model's context window from overrides or the live/offline catalog.
// Returns 0 when not present.
int models_db_context_window(const char *model_id);

// Trigger at most one detached background refresh from models.dev/api.json when the disk cache
// is missing/older than 24h or `missing_model_id` is absent from the catalog (10 min cooldown).
// Disabled when models_db_is_disabled() or a custom --models-file is loaded.
void models_db_refresh_async(const char *missing_model_id);

// Wait (bounded by `timeout_ms`, default 10000 ms if <= 0) for an initial/missing catalog fetch
// before sending a request. Returns immediately when cache already covers `model_id`, when a
// custom file is loaded, when disabled, or when `cancel_flag` is signalled.
bool models_db_wait_ready(const char *model_id, volatile gint *cancel_flag, int timeout_ms);
bool models_db_wait_ready_cb(const char *model_id, bool (*should_cancel)(void *), void *userdata,
                             int timeout_ms);

// Synchronously fetch, parse, persist, and swap the live models.dev catalog using ETag
// revalidation. When `url` is NULL, uses COLOSSEUM_MODELS_DEV_URL or https://models.dev/api.json.
bool models_db_refresh_sync_url(const char *url, char **err_out);

// Clear the in-memory live catalog, overrides, custom file, disabled flag, and cooldown state.
void models_db_live_reset_for_test(void);
