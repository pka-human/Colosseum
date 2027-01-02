#pragma once
#include <glib.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    char *id;
    char *name;
    char *version;
    char *description;
    char *dir_path;
    char *manifest_path;
    char *error;
    bool enabled;
    int order;
    GPtrArray *styles;  // char* relative paths
    GPtrArray *scripts; // char* relative paths
} WebMod;

void web_mod_free(WebMod *m);

// Global user-owned directory (<XDG_CONFIG_HOME or user config dir>/colosseum/web-mods).
char *web_mods_user_dir(void);

// Validation helpers.
bool web_mod_valid_id(const char *id);
bool web_mod_safe_rel_path(const char *rel);

// Registry operations.
GPtrArray *web_mods_scan(void); // GPtrArray<WebMod*>, sorted by order asc, id asc
WebMod *web_mods_find(const char *id);

bool web_mods_set_enabled(const char *id, bool enabled, char *err, size_t err_size);
bool web_mods_create(const char *id, const char *name, const char *description,
                     const char *css_or_null, const char *js_or_null, char **out_dir, char *err,
                     size_t err_size);
// Local directory or HTTP(S) URL of a mod.json manifest.
bool web_mods_install(const char *source, char **out_id, char *err, size_t err_size);
bool web_mods_save_file(const char *id, const char *rel_path, const char *content, char *err,
                        size_t err_size);
bool web_mods_read_file(const char *id, const char *rel_path, char **out_data, gsize *out_len,
                        char *err, size_t err_size);
GPtrArray *web_mods_list_files(const char *id); // GPtrArray<char*> relative paths
bool web_mods_delete(const char *id, char *err, size_t err_size);

// Resolve a safe regular file inside <web_mods_dir>/<id>/<rel_path>.
char *web_mods_resolve_asset(const char *id, const char *rel_path, char *err, size_t err_size);
