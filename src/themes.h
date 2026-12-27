#pragma once
#include <glib.h>
#include <stdbool.h>

typedef enum {
    INK,
    PANEL,
    RAISED,
    BORDER,
    MUTED,
    TEXT,
    ACCENT,
    ADDED,
    REMOVED,
    COMMENT,
    KEYWORD,
    FUNCTION,
    STRING,
    NUMBER,
    TYPE,
    HEADING,
    LINK,
    CODE,
    EMPHASIS,
    COLOR_COUNT
} Color;

typedef struct {
    const char *name;
    const char *id;
    bool is_light;
    int rgb[COLOR_COUNT];
} Theme;

extern const Theme themes[];
extern const int theme_count;

// Dynamic registry (built-in 0..theme_count-1 + custom themes loaded from disk).
const char *theme_color_key(Color c);
int theme_total_count(void);
const Theme *theme_get(int index);
// Thread-safe snapshot copy of theme metadata (caller frees *name_out/*id_out/*source_out).
bool theme_copy_by_index(int index, Theme *out, char **name_out, char **id_out, char **source_out);
bool theme_is_custom(int index);
const char *theme_source_path(int index);
char *theme_user_dir(void);
char *theme_workspace_dir(const char *workspace_root);
int theme_reload(const char *workspace_root);
bool theme_save_custom(const Theme *t, const char *workspace_root_or_null, char **out_path,
                       char *err, size_t err_size);
bool theme_import_json(const char *json_text, const char *workspace_root_or_null, int *out_index,
                       char *err, size_t err_size);
bool theme_delete_custom(const char *id_or_name, char *err, size_t err_size);
char *theme_export_json(int index);

int theme_find(const char *name_or_id);
int theme_load(void);
int theme_load_or(int fallback);
bool theme_save(int index, GError **error);
int blend(int a, int b, double amount);
