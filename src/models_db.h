#pragma once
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
} ModelDbFlags;

#define MODELS_DB_CACHE_SCHEMA 1

#define MODEL_FLAG_ANY_EFFORT                                                                      \
    (MODEL_FLAG_EFFORT_MINIMAL | MODEL_FLAG_EFFORT_LOW | MODEL_FLAG_EFFORT_MEDIUM |                \
     MODEL_FLAG_EFFORT_HIGH | MODEL_FLAG_EFFORT_XHIGH | MODEL_FLAG_EFFORT_MAX)

typedef struct {
    const char *id;
    uint32_t context_window;
    uint32_t max_output;
    uint16_t flags;
} ModelDbEntry;

// Look up a model in the embedded models.dev-derived catalog.
// Returns NULL when the model is not present. Matching is case-insensitive and supports
// provider-prefixed ids (e.g. "vendor/model"), ":variant" suffixes, and basenames.
const ModelDbEntry *models_db_lookup(const char *model_id);

// Look up a model's context window in the embedded models.dev-derived catalog.
// Returns 0 when the model is not present.
int models_db_context_window(const char *model_id);

// UTC Unix timestamp (seconds) of the compiled models_db.c snapshot date.
int64_t models_db_snapshot_sec(void);

// Thread-safe value-copy lookup checking the live cached models.dev catalog first and falling
// back to the compiled models_db.c snapshot. Sets `out->id = NULL` on live hits.
bool models_db_find(const char *model_id, ModelDbEntry *out);

// Trigger at most one detached background refresh from models.dev/api.json when the disk cache
// is missing/older than 24h or `missing_model_id` is absent from the catalog (10 min cooldown).
// Disabled when COLOSSEUM_NO_MODELS_DEV is "1" or "true".
void models_db_refresh_async(const char *missing_model_id);

// Synchronously fetch, parse, persist, and swap the live models.dev catalog using ETag
// revalidation. When `url` is NULL, uses COLOSSEUM_MODELS_DEV_URL or https://models.dev/api.json.
bool models_db_refresh_sync_url(const char *url, char **err_out);

// Clear the in-memory live catalog and cooldown state (for unit tests verifying disk reload).
void models_db_live_reset_for_test(void);
