#include "themes.h"
#include <errno.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Palette data includes themes adapted from OpenCode (Copyright (c) 2025 opencode, MIT License)
 * alongside Colosseum signature palettes (MIT License).
 * Order of rgb[19]:
 *   ink, panel, raised, border, muted, text, accent, added, removed,
 *   comment, keyword, function, string, number, type, heading, link, code, emphasis.
 *
 * NOTE: Indices 0..7 preserve the original Colosseum palette order (Aura, Catppuccin, Dracula,
 * Nord, Gruvbox, Tokyo Night, GitHub Light, Solarized) for TUI shortcut & PTY test compatibility. */

const Theme themes[] = {
    {"Aura",
     "aura",
     false,
     {0x0f0f0f, 0x15141b, 0x1d1b26, 0x2d2d2d, 0x6d6d6d, 0xedecee, 0xa277ff, 0x61ffca, 0xff6767,
      0x6d6d6d, 0xf694ff, 0xa277ff, 0x61ffca, 0x9dff65, 0xa277ff, 0xa277ff, 0xf694ff, 0x61ffca,
      0xffca85}},
    {"Catppuccin",
     "catppuccin",
     false,
     {0x1e1e2e, 0x181825, 0x262638, 0x313244, 0x9399b2, 0xcdd6f4, 0x89b4fa, 0xa6e3a1, 0xf38ba8,
      0x9399b2, 0xcba6f7, 0x89b4fa, 0xa6e3a1, 0xfab387, 0xf9e2af, 0xcba6f7, 0x89b4fa, 0xa6e3a1,
      0xf9e2af}},
    {"Dracula",
     "dracula",
     false,
     {0x282a36, 0x21222c, 0x343746, 0x44475a, 0x6272a4, 0xf8f8f2, 0xbd93f9, 0x50fa7b, 0xff5555,
      0x6272a4, 0xff79c6, 0x50fa7b, 0xf1fa8c, 0xbd93f9, 0x8be9fd, 0xbd93f9, 0x8be9fd, 0x50fa7b,
      0xf1fa8c}},
    {"Nord",
     "nord",
     false,
     {0x2e3440, 0x3b4252, 0x434c5e, 0x4c566a, 0x8b95a7, 0xeceff4, 0x88c0d0, 0xa3be8c, 0xbf616a,
      0x8b95a7, 0x81a1c1, 0x88c0d0, 0xa3be8c, 0xb48ead, 0x8fbcbb, 0x88c0d0, 0x81a1c1, 0xa3be8c,
      0xd08770}},
    {"Gruvbox",
     "gruvbox",
     false,
     {0x282828, 0x32302f, 0x3c3836, 0x504945, 0x928374, 0xebdbb2, 0x83a598, 0xb8bb26, 0xfb4934,
      0x928374, 0xfb4934, 0xb8bb26, 0xfabd2f, 0xd3869b, 0x8ec07c, 0x83a598, 0x8ec07c, 0xfabd2f,
      0xd3869b}},
    {"Tokyo Night",
     "tokyo-night",
     false,
     {0x1a1b26, 0x16161e, 0x24283b, 0x3b4261, 0x828bb8, 0xc8d3f5, 0x82aaff, 0x4fd6be, 0xf7768e,
      0x828bb8, 0xc099ff, 0x82aaff, 0xc3e88d, 0xff966c, 0xffc777, 0xc099ff, 0x82aaff, 0xc3e88d,
      0xffc777}},
    {"GitHub Light",
     "github-light",
     true,
     {0xffffff, 0xf6f8fa, 0xeef2f6, 0xd0d7de, 0x57606a, 0x1f2328, 0x0969da, 0x1a7f37, 0xcf222e,
      0x57606a, 0xcf222e, 0x8250df, 0x0969da, 0x1b7c83, 0xbc4c00, 0x0969da, 0x0969da, 0xbf3989,
      0x9a6700}},
    {"Solarized",
     "solarized",
     false,
     {0x002b36, 0x073642, 0x0d424f, 0x1c4e5c, 0x657b83, 0x93a1a1, 0x268bd2, 0x859900, 0xdc322f,
      0x657b83, 0x859900, 0x268bd2, 0x2aa198, 0xd33682, 0xb58900, 0x268bd2, 0x2aa198, 0x859900,
      0xb58900}},
    {"Colosseum",
     "colosseum",
     false,
     {0x0c0b0a, 0x151311, 0x1f1c18, 0x332d25, 0x8a8072, 0xf3ece0, 0xe2b35a, 0x6dd39b, 0xe8685c,
      0x8a8072, 0xe2b35a, 0xf0c97a, 0x89d6a7, 0xd98c5f, 0xc7a36f, 0xf0c97a, 0xe2b35a, 0x7fd4b0,
      0xf5b971}},
    {"Colosseum Marble",
     "colosseum-light",
     true,
     {0xfaf7f2, 0xf2ece2, 0xe8dfd1, 0xd4c8b6, 0x7a6f61, 0x241e18, 0xa66a1e, 0x247a4d, 0xc43b31,
      0x8c7f6f, 0x9b5414, 0x784c18, 0x247a4d, 0xb5531f, 0x8a6426, 0x9b5414, 0xa66a1e, 0x1f6b5c,
      0xa66a1e}},
    {"OpenCode",
     "opencode",
     false,
     {0x0a0a0a, 0x141414, 0x1e1e1e, 0x2e2e2e, 0x808080, 0xeeeeee, 0xfab283, 0x7fd88f, 0xe06c75,
      0x808080, 0xc678dd, 0xfab283, 0x98c379, 0xd19a66, 0xe5c07b, 0xfab283, 0x5c9cf5, 0x7fd88f,
      0xe5c07b}},
    {"Catppuccin Macchiato",
     "catppuccin-macchiato",
     false,
     {0x24273a, 0x1e2030, 0x2b2f45, 0x363a4f, 0x939ab7, 0xcad3f5, 0x8aadf4, 0xa6da95, 0xed8796,
      0x939ab7, 0xc6a0f6, 0x8aadf4, 0xa6da95, 0xf5a97f, 0xeed49f, 0xc6a0f6, 0x8aadf4, 0xa6da95,
      0xeed49f}},
    {"Catppuccin Latte",
     "catppuccin-latte",
     true,
     {0xeff1f5, 0xe6e9ef, 0xdce0e8, 0xbcc0cc, 0x6c6f85, 0x4c4f69, 0x1e66f5, 0x40a02b, 0xd20f39,
      0x7c7f93, 0x8839ef, 0x1e66f5, 0x40a02b, 0xfe640b, 0xdf8e1d, 0x8839ef, 0x1e66f5, 0x179299,
      0xdf8e1d}},
    {"Gruvbox Light",
     "gruvbox-light",
     true,
     {0xfbf1c7, 0xf2e5bc, 0xebdbb2, 0xd5c4a1, 0x7c6f64, 0x3c3836, 0x076678, 0x79740e, 0x9d0006,
      0x928374, 0x9d0006, 0x79740e, 0xb57614, 0x8f3f71, 0x427b58, 0x076678, 0x427b58, 0xaf3a03,
      0x8f3f71}},
    {"One Dark",
     "one-dark",
     false,
     {0x282c34, 0x21252b, 0x2c313c, 0x3e4451, 0x7f848e, 0xabb2bf, 0x61afef, 0x98c379, 0xe06c75,
      0x5c6370, 0xc678dd, 0x61afef, 0x98c379, 0xd19a66, 0xe5c07b, 0x61afef, 0x56b6c2, 0x98c379,
      0xe5c07b}},
    {"Rose Pine",
     "rose-pine",
     false,
     {0x191724, 0x1f1d2e, 0x26233a, 0x403d52, 0x908caa, 0xe0def4, 0xebbcba, 0x9ccfd8, 0xeb6f92,
      0x908caa, 0xc4a7e7, 0xebbcba, 0xf6c177, 0x31748f, 0x9ccfd8, 0xc4a7e7, 0xebbcba, 0x9ccfd8,
      0xf6c177}},
    {"Rose Pine Dawn",
     "rose-pine-dawn",
     true,
     {0xfaf4ed, 0xfffaf3, 0xf2e9e1, 0xdfdad9, 0x797593, 0x575279, 0xd7827e, 0x286983, 0xb4637a,
      0x9893a5, 0x907aa9, 0xd7827e, 0xea9d34, 0x56949f, 0x286983, 0x907aa9, 0x286983, 0x56949f,
      0xea9d34}},
    {"Kanagawa",
     "kanagawa",
     false,
     {0x1f1f28, 0x16161d, 0x2a2a37, 0x363646, 0x727169, 0xdcd7ba, 0x7e9cd8, 0x98bb6c, 0xe82424,
      0x727169, 0x957fb8, 0x7e9cd8, 0x98bb6c, 0xd27e99, 0x7aa89f, 0x7e9cd8, 0x7fb4ca, 0x98bb6c,
      0xe6c384}},
    {"Everforest",
     "everforest",
     false,
     {0x2d353b, 0x272e33, 0x343f44, 0x475258, 0x859289, 0xd3c6aa, 0xa7c080, 0xa7c080, 0xe67e80,
      0x859289, 0xe67e80, 0xa7c080, 0x83c092, 0xd699b6, 0xdbbc7f, 0xa7c080, 0x7fbbb3, 0x83c092,
      0xe69875}},
    {"Monokai",
     "monokai",
     false,
     {0x272822, 0x1e1f1c, 0x34352e, 0x49483e, 0x75715e, 0xf8f8f2, 0x66d9ef, 0xa6e22e, 0xf92672,
      0x75715e, 0xf92672, 0xa6e22e, 0xe6db74, 0xae81ff, 0x66d9ef, 0xa6e22e, 0x66d9ef, 0xe6db74,
      0xfd971f}},
    {"Ayu Dark",
     "ayu-dark",
     false,
     {0x0b0e14, 0x0f131a, 0x151a24, 0x262d3a, 0x636a72, 0xbfbdb6, 0x59c2ff, 0x7fd962, 0xf07178,
      0x626a73, 0xff8f40, 0xffb454, 0xaad94c, 0xd2a6ff, 0x39bae6, 0x59c2ff, 0x39bae6, 0x95e6cb,
      0xffb454}},
    {"Night Owl",
     "night-owl",
     false,
     {0x011627, 0x0b253a, 0x122d42, 0x1d3b53, 0x637777, 0xd6deeb, 0x82aaff, 0x22da6e, 0xef5350,
      0x637777, 0xc792ea, 0x82aaff, 0xecc48d, 0xf78c6c, 0xffcb8b, 0x82aaff, 0x7fdbca, 0xaddb67,
      0xffcb8b}},
    {"Palenight",
     "palenight",
     false,
     {0x292d3e, 0x232736, 0x32374d, 0x444267, 0x676e95, 0xa6accd, 0x82aaff, 0xc3e88d, 0xf07178,
      0x676e95, 0xc792ea, 0x82aaff, 0xc3e88d, 0xf78c6c, 0xffcb6b, 0x82aaff, 0x89ddff, 0xc3e88d,
      0xffcb6b}},
    {"Cobalt2",
     "cobalt2",
     false,
     {0x193549, 0x122738, 0x1f4662, 0x2a5c80, 0x7b96ad, 0xffffff, 0xffc600, 0x3ad900, 0xff628c,
      0x0088ff, 0xff9d00, 0xffc600, 0xa5ff90, 0xff628c, 0x80ffbb, 0xffc600, 0x80fcff, 0x9effff,
      0xff9d00}},
    {"Synthwave84",
     "synthwave84",
     false,
     {0x262335, 0x1e1a2b, 0x322b45, 0x493d66, 0x848bbd, 0xf4eee4, 0xff7edb, 0x72f1b8, 0xfe4450,
      0x848bbd, 0xfede5d, 0x36f9f6, 0xff8b39, 0xf97e72, 0xfe4450, 0xff7edb, 0x36f9f6, 0x72f1b8,
      0xfede5d}},
    {"Vesper",
     "vesper",
     false,
     {0x101010, 0x161616, 0x1f1f1f, 0x2c2c2c, 0x7e7e7e, 0xf5f5f5, 0xffc799, 0x99ffe4, 0xff8080,
      0x7e7e7e, 0xa0a0a0, 0xffc799, 0x99ffe4, 0xffc799, 0xffc799, 0xffc799, 0x99ffe4, 0x99ffe4,
      0xffc799}},
    {"GitHub Dark",
     "github-dark",
     false,
     {0x0d1117, 0x161b22, 0x21262d, 0x30363d, 0x8b949e, 0xe6edf3, 0x58a6ff, 0x3fb950, 0xf85149,
      0x8b949e, 0xff7b72, 0xd2a8ff, 0xa5d6ff, 0x79c0ff, 0xffa657, 0x58a6ff, 0x58a6ff, 0x79c0ff,
      0xd29922}},
    {"Solarized Light",
     "solarized-light",
     true,
     {0xfdf6e3, 0xeee8d5, 0xe4decb, 0xd3cbb7, 0x839496, 0x586e75, 0x268bd2, 0x859900, 0xdc322f,
      0x93a1a1, 0x859900, 0x268bd2, 0x2aa198, 0xd33682, 0xb58900, 0x268bd2, 0x2aa198, 0x859900,
      0xcb4b16}},
    {"Zenburn",
     "zenburn",
     false,
     {0x3f3f3f, 0x353535, 0x494949, 0x5f5f5f, 0x9f9f9f, 0xdcdccc, 0x8cd0d3, 0x7f9f7f, 0xcc9393,
      0x7f9f7f, 0xf0dfaf, 0x93e0e3, 0xcc9393, 0x8cd0d3, 0xdfdfbf, 0xf0dfaf, 0x8cd0d3, 0xbfebbf,
      0xdfaf8f}},
    {"Matrix",
     "matrix",
     false,
     {0x050a05, 0x0a140a, 0x102110, 0x1d3b1d, 0x4d8a4d, 0xc8ffc8, 0x2eff6a, 0x2eff6a, 0xff4d6d,
      0x4d8a4d, 0x5eff8f, 0x2eff6a, 0x9effb5, 0x70ff99, 0x38d96c, 0x2eff6a, 0x5eff8f, 0x9effb5,
      0xb8ff5e}},
};

const int theme_count = (int)G_N_ELEMENTS(themes);

static const char *const COLOR_KEYS[COLOR_COUNT] = {
    "ink",     "panel",   "raised",   "border", "muted",  "text",   "accent",
    "added",   "removed", "comment",  "keyword","function","string","number",
    "type",    "heading", "link",     "code",   "emphasis"};

const char *theme_color_key(Color c) {
    return (c >= 0 && c < COLOR_COUNT) ? COLOR_KEYS[c] : "";
}

typedef struct {
    Theme theme;
    char *name_buf;
    char *id_buf;
    char *source_path;
} CustomThemeEntry;

static GMutex g_themes_lock;
static GPtrArray *g_custom_themes = NULL;
static char *g_loaded_cfg_base = NULL;
static char *g_loaded_ws_root = NULL;
static bool g_themes_initialized = false;

static void custom_theme_free(gpointer data) {
    CustomThemeEntry *e = data;
    if (!e) {
        return;
    }
    g_free(e->name_buf);
    g_free(e->id_buf);
    g_free(e->source_path);
    g_free(e);
}

int blend(int a, int b, double amount) {
    int result = 0;
    for (int shift = 0; shift <= 16; shift += 8) {
        int from = (a >> shift) & 255, to = (b >> shift) & 255;
        result |= (int)(from + (to - from) * amount) << shift;
    }
    return result;
}

static const char *theme_config_base(void) {
    const char *xdg = g_getenv("XDG_CONFIG_HOME");
    return (xdg && *xdg) ? xdg : g_get_user_config_dir();
}

char *theme_user_dir(void) {
    return g_build_filename(theme_config_base(), "colosseum", "themes", NULL);
}

char *theme_workspace_dir(const char *workspace_root) {
    if (!workspace_root || !*workspace_root) {
        return NULL;
    }
    return g_build_filename(workspace_root, ".colosseum", "themes", NULL);
}

static bool parse_hex_color(const char *s, int *out_rgb) {
    if (!s || !out_rgb) {
        return false;
    }
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    if (*s == '#') {
        s++;
    } else if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
    }
    size_t len = 0;
    while (g_ascii_isxdigit(s[len])) {
        len++;
    }
    if (len == 6) {
        char buf[7];
        memcpy(buf, s, 6);
        buf[6] = '\0';
        *out_rgb = (int)strtol(buf, NULL, 16) & 0xffffff;
        return true;
    }
    if (len == 3) {
        int r = g_ascii_xdigit_value(s[0]);
        int g = g_ascii_xdigit_value(s[1]);
        int b = g_ascii_xdigit_value(s[2]);
        *out_rgb = ((r * 17) << 16) | ((g * 17) << 8) | (b * 17);
        return true;
    }
    return false;
}

static char *slugify_theme_id(const char *raw) {
    GString *g = g_string_new(NULL);
    for (const char *p = raw ? raw : ""; *p && g->len < 40; p++) {
        if (g_ascii_isalnum(*p)) {
            g_string_append_c(g, g_ascii_tolower(*p));
        } else if ((*p == ' ' || *p == '-' || *p == '_' || *p == '.') && g->len > 0 &&
                   g->str[g->len - 1] != '-') {
            g_string_append_c(g, '-');
        }
    }
    while (g->len > 0 && g->str[g->len - 1] == '-') {
        g_string_truncate(g, g->len - 1);
    }
    if (!g->len) {
        g_string_assign(g, "custom-theme");
    }
    return g_string_free(g, false);
}

static int find_builtin_by_name_or_id(const char *s) {
    if (!s || !*s) {
        return -1;
    }
    for (int i = 0; i < theme_count; i++) {
        if (g_ascii_strcasecmp(s, themes[i].id) == 0 ||
            g_ascii_strcasecmp(s, themes[i].name) == 0) {
            return i;
        }
    }
    return -1;
}

static void derive_missing_tokens(Theme *t, const bool set_mask[COLOR_COUNT]) {
    // If syntax colors weren't explicitly set, derive harmonious defaults from core palette.
    if (!set_mask[COMMENT]) t->rgb[COMMENT] = t->rgb[MUTED];
    if (!set_mask[KEYWORD]) t->rgb[KEYWORD] = t->rgb[ACCENT];
    if (!set_mask[FUNCTION]) t->rgb[FUNCTION] = t->rgb[ACCENT];
    if (!set_mask[STRING]) t->rgb[STRING] = t->rgb[ADDED];
    if (!set_mask[NUMBER]) t->rgb[NUMBER] = t->rgb[ACCENT];
    if (!set_mask[TYPE]) t->rgb[TYPE] = t->rgb[ACCENT];
    if (!set_mask[HEADING]) t->rgb[HEADING] = t->rgb[ACCENT];
    if (!set_mask[LINK]) t->rgb[LINK] = t->rgb[ADDED];
    if (!set_mask[CODE]) t->rgb[CODE] = t->rgb[ADDED];
    if (!set_mask[EMPHASIS]) t->rgb[EMPHASIS] = t->rgb[ACCENT];
}

static const char *theme_jstr(JsonObject *obj, const char *key) {
    if (!obj || !json_object_has_member(obj, key) || json_object_get_null_member(obj, key)) {
        return NULL;
    }
    JsonNode *n = json_object_get_member(obj, key);
    return (n && JSON_NODE_HOLDS_VALUE(n) && json_node_get_value_type(n) == G_TYPE_STRING)
               ? json_node_get_string(n)
               : NULL;
}

static bool theme_jbool(JsonObject *obj, const char *key, bool def) {
    if (!obj || !json_object_has_member(obj, key) || json_object_get_null_member(obj, key)) {
        return def;
    }
    JsonNode *n = json_object_get_member(obj, key);
    return (n && JSON_NODE_HOLDS_VALUE(n) && json_node_get_value_type(n) == G_TYPE_BOOLEAN)
               ? json_node_get_boolean(n)
               : def;
}

static bool parse_theme_json_text(const char *json_text, const char *fallback_id,
                                  CustomThemeEntry **out_entry, char *err, size_t err_size) {
    g_autoptr(JsonParser) parser = json_parser_new();
    g_autoptr(GError) gerr = NULL;
    if (!json_parser_load_from_data(parser, json_text, -1, &gerr)) {
        if (err && err_size) {
            snprintf(err, err_size, "Invalid theme JSON: %s", gerr ? gerr->message : "parse error");
        }
        return false;
    }
    JsonNode *root = json_parser_get_root(parser);
    if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
        if (err && err_size) {
            g_strlcpy(err, "Theme JSON root must be an object", err_size);
        }
        return false;
    }
    JsonObject *obj = json_node_get_object(root);

    const char *base_name = theme_jstr(obj, "base");
    if (!base_name) {
        base_name = "vesper";
    }
    int base_idx = find_builtin_by_name_or_id(base_name);
    if (base_idx < 0) {
        base_idx = find_builtin_by_name_or_id("vesper");
        if (base_idx < 0) {
            base_idx = 0;
        }
    }

    CustomThemeEntry *ent = g_new0(CustomThemeEntry, 1);
    ent->theme = themes[base_idx];

    const char *name = theme_jstr(obj, "name");
    const char *id = theme_jstr(obj, "id");

    if (!name || !*name) {
        name = (id && *id) ? id : (fallback_id ? fallback_id : "Custom Theme");
    }
    ent->name_buf = g_strdup(name);
    g_strstrip(ent->name_buf);
    if (!*ent->name_buf) {
        g_free(ent->name_buf);
        ent->name_buf = g_strdup("Custom Theme");
    }
    ent->id_buf = slugify_theme_id((id && *id) ? id : ent->name_buf);
    // Avoid colliding with built-in theme IDs unless explicitly prefixed
    if (find_builtin_by_name_or_id(ent->id_buf) >= 0) {
        char *pref = g_strdup_printf("custom-%s", ent->id_buf);
        g_free(ent->id_buf);
        ent->id_buf = pref;
    }
    ent->theme.name = ent->name_buf;
    ent->theme.id = ent->id_buf;

    ent->theme.is_light = theme_jbool(obj, "is_light", ent->theme.is_light);

    JsonObject *colors = obj;
    if (json_object_has_member(obj, "colors") && !json_object_get_null_member(obj, "colors")) {
        JsonNode *cn = json_object_get_member(obj, "colors");
        if (cn && JSON_NODE_HOLDS_OBJECT(cn)) {
            colors = json_node_get_object(cn);
        }
    }
    bool has_base_member = json_object_has_member(obj, "base");
    bool set_mask[COLOR_COUNT] = {0};
    int any_color = 0;
    for (int i = 0; i < COLOR_COUNT; i++) {
        const char *hex = theme_jstr(colors, COLOR_KEYS[i]);
        if (hex) {
            int rgb = 0;
            if (parse_hex_color(hex, &rgb)) {
                ent->theme.rgb[i] = rgb;
                set_mask[i] = true;
                any_color++;
            }
        }
    }
    if (!has_base_member && any_color > 0) {
        derive_missing_tokens(&ent->theme, set_mask);
    }
    // Auto-detect light mode if is_light wasn't specified and ink was specified
    if (!json_object_has_member(obj, "is_light") && set_mask[INK]) {
        int r = (ent->theme.rgb[INK] >> 16) & 255;
        int g = (ent->theme.rgb[INK] >> 8) & 255;
        int b = ent->theme.rgb[INK] & 255;
        ent->theme.is_light = (r * 299 + g * 587 + b * 114) > 128000;
    }

    *out_entry = ent;
    return true;
}

static bool parse_theme_ini_file(const char *path, const char *fallback_id,
                                 CustomThemeEntry **out_entry) {
    g_autoptr(GKeyFile) kf = g_key_file_new();
    if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL)) {
        return false;
    }
    g_autofree char *start_grp =
        g_key_file_has_group(kf, "theme") ? NULL : g_key_file_get_start_group(kf);
    const char *grp = start_grp ? start_grp : (g_key_file_has_group(kf, "theme") ? "theme" : NULL);
    if (!grp) {
        return false;
    }
    g_autofree char *base_name = g_key_file_get_string(kf, grp, "base", NULL);
    int base_idx = find_builtin_by_name_or_id(base_name ? base_name : "vesper");
    if (base_idx < 0) {
        base_idx = 0;
    }
    CustomThemeEntry *ent = g_new0(CustomThemeEntry, 1);
    ent->theme = themes[base_idx];

    g_autofree char *name = g_key_file_get_string(kf, grp, "name", NULL);
    g_autofree char *id = g_key_file_get_string(kf, grp, "id", NULL);
    ent->name_buf = g_strdup((name && *name) ? name : (fallback_id ? fallback_id : "Custom Theme"));
    ent->id_buf = slugify_theme_id((id && *id) ? id : ent->name_buf);
    if (find_builtin_by_name_or_id(ent->id_buf) >= 0) {
        char *pref = g_strdup_printf("custom-%s", ent->id_buf);
        g_free(ent->id_buf);
        ent->id_buf = pref;
    }
    ent->theme.name = ent->name_buf;
    ent->theme.id = ent->id_buf;
    if (g_key_file_has_key(kf, grp, "is_light", NULL)) {
        ent->theme.is_light = g_key_file_get_boolean(kf, grp, "is_light", NULL);
    }

    const char *cgrp = g_key_file_has_group(kf, "colors") ? "colors" : grp;
    bool set_mask[COLOR_COUNT] = {0};
    for (int i = 0; i < COLOR_COUNT; i++) {
        g_autofree char *hex = g_key_file_get_string(kf, cgrp, COLOR_KEYS[i], NULL);
        int rgb = 0;
        if (hex && parse_hex_color(hex, &rgb)) {
            ent->theme.rgb[i] = rgb;
            set_mask[i] = true;
        }
    }
    if (!base_name) {
        derive_missing_tokens(&ent->theme, set_mask);
    }
    *out_entry = ent;
    return true;
}

static void upsert_custom_entry_locked(CustomThemeEntry *ent) {
    for (guint i = 0; i < g_custom_themes->len; i++) {
        CustomThemeEntry *cur = g_custom_themes->pdata[i];
        if (g_ascii_strcasecmp(cur->id_buf, ent->id_buf) == 0) {
            custom_theme_free(cur);
            g_custom_themes->pdata[i] = ent;
            return;
        }
    }
    g_ptr_array_add(g_custom_themes, ent);
}

static int cmp_str_asc(gconstpointer a, gconstpointer b) {
    return g_ascii_strcasecmp(*(const char *const *)a, *(const char *const *)b);
}

static void scan_themes_dir_locked(const char *dir_path) {
    if (!dir_path || !*dir_path || !g_file_test(dir_path, G_FILE_TEST_IS_DIR)) {
        return;
    }
    GDir *dir = g_dir_open(dir_path, 0, NULL);
    if (!dir) {
        return;
    }
    g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
    const char *fn;
    while ((fn = g_dir_read_name(dir)) != NULL) {
        if (g_str_has_suffix(fn, ".json") || g_str_has_suffix(fn, ".ini")) {
            g_ptr_array_add(names, g_strdup(fn));
        }
    }
    g_dir_close(dir);
    g_ptr_array_sort(names, cmp_str_asc);

    for (guint i = 0; i < names->len; i++) {
        const char *name = names->pdata[i];
        g_autofree char *full = g_build_filename(dir_path, name, NULL);
        g_autofree char *stem = g_strdup(name);
        char *dot = strrchr(stem, '.');
        if (dot) {
            *dot = '\0';
        }
        CustomThemeEntry *ent = NULL;
        if (g_str_has_suffix(name, ".json")) {
            g_autofree char *raw = NULL;
            if (g_file_get_contents(full, &raw, NULL, NULL) &&
                parse_theme_json_text(raw, stem, &ent, NULL, 0)) {
                ent->source_path = g_strdup(full);
                upsert_custom_entry_locked(ent);
            }
        } else if (parse_theme_ini_file(full, stem, &ent)) {
            ent->source_path = g_strdup(full);
            upsert_custom_entry_locked(ent);
        }
    }
}

static void reload_locked(const char *workspace_root) {
    if (!g_custom_themes) {
        g_custom_themes = g_ptr_array_new_with_free_func(custom_theme_free);
    } else {
        g_ptr_array_set_size(g_custom_themes, 0);
    }
    g_free(g_loaded_cfg_base);
    g_loaded_cfg_base = g_strdup(theme_config_base());
    if (workspace_root) {
        g_free(g_loaded_ws_root);
        g_loaded_ws_root = g_strdup(workspace_root);
    }
    g_autofree char *udir = g_build_filename(g_loaded_cfg_base, "colosseum", "themes", NULL);
    scan_themes_dir_locked(udir);
    if (g_loaded_ws_root && *g_loaded_ws_root) {
        g_autofree char *wdir =
            g_build_filename(g_loaded_ws_root, ".colosseum", "themes", NULL);
        scan_themes_dir_locked(wdir);
    }
    g_themes_initialized = true;
}

static void ensure_loaded_locked(void) {
    const char *cur_base = theme_config_base();
    if (!g_themes_initialized || !g_loaded_cfg_base || !g_str_equal(g_loaded_cfg_base, cur_base)) {
        reload_locked(NULL);
    }
}

int theme_reload(const char *workspace_root) {
    g_mutex_lock(&g_themes_lock);
    reload_locked(workspace_root);
    int custom_n = g_custom_themes ? (int)g_custom_themes->len : 0;
    g_mutex_unlock(&g_themes_lock);
    return custom_n;
}

int theme_total_count(void) {
    g_mutex_lock(&g_themes_lock);
    ensure_loaded_locked();
    int total = theme_count + (g_custom_themes ? (int)g_custom_themes->len : 0);
    g_mutex_unlock(&g_themes_lock);
    return total;
}

const Theme *theme_get(int index) {
    if (index >= 0 && index < theme_count) {
        return &themes[index];
    }
    g_mutex_lock(&g_themes_lock);
    ensure_loaded_locked();
    int ci = index - theme_count;
    const Theme *res = &themes[0];
    if (g_custom_themes && ci >= 0 && ci < (int)g_custom_themes->len) {
        CustomThemeEntry *ent = g_custom_themes->pdata[ci];
        res = &ent->theme;
    }
    g_mutex_unlock(&g_themes_lock);
    return res;
}

bool theme_is_custom(int index) {
    return index >= theme_count && index < theme_total_count();
}

const char *theme_source_path(int index) {
    if (index < theme_count) {
        return NULL;
    }
    g_mutex_lock(&g_themes_lock);
    ensure_loaded_locked();
    int ci = index - theme_count;
    const char *p = NULL;
    if (g_custom_themes && ci >= 0 && ci < (int)g_custom_themes->len) {
        CustomThemeEntry *ent = g_custom_themes->pdata[ci];
        p = ent->source_path;
    }
    g_mutex_unlock(&g_themes_lock);
    return p;
}

bool theme_copy_by_index(int index, Theme *out, char **name_out, char **id_out,
                         char **source_out) {
    if (!out) {
        return false;
    }
    if (name_out) *name_out = NULL;
    if (id_out) *id_out = NULL;
    if (source_out) *source_out = NULL;
    if (index >= 0 && index < theme_count) {
        *out = themes[index];
        if (name_out) *name_out = g_strdup(themes[index].name);
        if (id_out) *id_out = g_strdup(themes[index].id);
        out->name = name_out ? *name_out : themes[index].name;
        out->id = id_out ? *id_out : themes[index].id;
        return true;
    }
    g_mutex_lock(&g_themes_lock);
    ensure_loaded_locked();
    int ci = index - theme_count;
    bool found = false;
    if (g_custom_themes && ci >= 0 && ci < (int)g_custom_themes->len) {
        CustomThemeEntry *ent = g_custom_themes->pdata[ci];
        *out = ent->theme;
        if (name_out) *name_out = g_strdup(ent->theme.name ? ent->theme.name : "");
        if (id_out) *id_out = g_strdup(ent->theme.id ? ent->theme.id : "");
        if (source_out) *source_out = g_strdup(ent->source_path ? ent->source_path : "");
        out->name = name_out ? *name_out : "";
        out->id = id_out ? *id_out : "";
        found = true;
    }
    g_mutex_unlock(&g_themes_lock);
    if (!found) {
        *out = themes[0];
        if (name_out) *name_out = g_strdup(themes[0].name);
        if (id_out) *id_out = g_strdup(themes[0].id);
        out->name = name_out ? *name_out : themes[0].name;
        out->id = id_out ? *id_out : themes[0].id;
    }
    return found;
}

char *theme_export_json(int index) {
    Theme snap = {0};
    g_autofree char *tname = NULL;
    g_autofree char *tid = NULL;
    theme_copy_by_index(index, &snap, &tname, &tid, NULL);
    const Theme *t = &snap;
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "name");
    json_builder_add_string_value(b, t->name);
    json_builder_set_member_name(b, "id");
    json_builder_add_string_value(b, t->id);
    json_builder_set_member_name(b, "is_light");
    json_builder_add_boolean_value(b, t->is_light);
    json_builder_set_member_name(b, "colors");
    json_builder_begin_object(b);
    for (int i = 0; i < COLOR_COUNT; i++) {
        char hex[8];
        snprintf(hex, sizeof hex, "#%06x", t->rgb[i] & 0xffffff);
        json_builder_set_member_name(b, COLOR_KEYS[i]);
        json_builder_add_string_value(b, hex);
    }
    json_builder_end_object(b);
    json_builder_end_object(b);

    g_autoptr(JsonGenerator) gen = json_generator_new();
    json_generator_set_pretty(gen, TRUE);
    g_autoptr(JsonNode) root = json_builder_get_root(b);
    json_generator_set_root(gen, root);
    return json_generator_to_data(gen, NULL);
}

bool theme_save_custom(const Theme *t, const char *workspace_root_or_null, char **out_path,
                       char *err, size_t err_size) {
    if (!t || !t->name || !*t->name) {
        if (err && err_size) {
            g_strlcpy(err, "Theme name is required", err_size);
        }
        return false;
    }
    g_autofree char *slug = slugify_theme_id((t->id && *t->id) ? t->id : t->name);
    if (find_builtin_by_name_or_id(slug) >= 0) {
        char *pref = g_strdup_printf("custom-%s", slug);
        g_free(slug);
        slug = pref;
    }
    g_autofree char *dir = (workspace_root_or_null && *workspace_root_or_null)
                               ? theme_workspace_dir(workspace_root_or_null)
                               : theme_user_dir();
    if (!dir || g_mkdir_with_parents(dir, 0700) < 0) {
        if (err && err_size) {
            snprintf(err, err_size, "Failed to create themes directory: %s", g_strerror(errno));
        }
        return false;
    }
    g_autofree char *file = g_strdup_printf("%s/%s.json", dir, slug);

    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "name");
    json_builder_add_string_value(b, t->name);
    json_builder_set_member_name(b, "id");
    json_builder_add_string_value(b, slug);
    json_builder_set_member_name(b, "is_light");
    json_builder_add_boolean_value(b, t->is_light);
    json_builder_set_member_name(b, "colors");
    json_builder_begin_object(b);
    for (int i = 0; i < COLOR_COUNT; i++) {
        char hex[8];
        snprintf(hex, sizeof hex, "#%06x", t->rgb[i] & 0xffffff);
        json_builder_set_member_name(b, COLOR_KEYS[i]);
        json_builder_add_string_value(b, hex);
    }
    json_builder_end_object(b);
    json_builder_end_object(b);

    g_autoptr(JsonGenerator) gen = json_generator_new();
    json_generator_set_pretty(gen, TRUE);
    g_autoptr(JsonNode) root = json_builder_get_root(b);
    json_generator_set_root(gen, root);
    g_autofree char *json = json_generator_to_data(gen, NULL);

    g_autoptr(GError) gerr = NULL;
    if (!g_file_set_contents_full(file, json, -1, G_FILE_SET_CONTENTS_CONSISTENT, 0600, &gerr)) {
        if (err && err_size) {
            g_strlcpy(err, gerr ? gerr->message : "Failed to save theme file", err_size);
        }
        return false;
    }
    if (out_path) {
        *out_path = g_strdup(file);
    }
    theme_reload(workspace_root_or_null);
    return true;
}

bool theme_import_json(const char *json_text, const char *workspace_root_or_null, int *out_index,
                       char *err, size_t err_size) {
    if (!json_text || !*json_text) {
        if (err && err_size) {
            g_strlcpy(err, "Empty theme JSON", err_size);
        }
        return false;
    }
    CustomThemeEntry *ent = NULL;
    if (!parse_theme_json_text(json_text, "imported-theme", &ent, err, err_size)) {
        return false;
    }
    g_autofree char *saved_id = g_strdup(ent->id_buf);
    bool ok = theme_save_custom(&ent->theme, workspace_root_or_null, NULL, err, err_size);
    custom_theme_free(ent);
    if (ok && out_index) {
        *out_index = theme_find(saved_id);
    }
    return ok;
}

bool theme_delete_custom(const char *id_or_name, char *err, size_t err_size) {
    if (!id_or_name || !*id_or_name) {
        if (err && err_size) {
            g_strlcpy(err, "Theme ID required", err_size);
        }
        return false;
    }
    g_mutex_lock(&g_themes_lock);
    ensure_loaded_locked();
    g_autofree char *path_to_del = NULL;
    for (guint i = 0; g_custom_themes && i < g_custom_themes->len; i++) {
        CustomThemeEntry *ent = g_custom_themes->pdata[i];
        if (g_ascii_strcasecmp(id_or_name, ent->id_buf) == 0 ||
            g_ascii_strcasecmp(id_or_name, ent->name_buf) == 0) {
            path_to_del = g_strdup(ent->source_path);
            break;
        }
    }
    g_mutex_unlock(&g_themes_lock);

    if (!path_to_del) {
        if (err && err_size) {
            g_strlcpy(err, "Custom theme not found (built-in themes cannot be deleted)", err_size);
        }
        return false;
    }
    if (g_unlink(path_to_del) != 0) {
        if (err && err_size) {
            snprintf(err, err_size, "Failed to delete theme file: %s", g_strerror(errno));
        }
        return false;
    }
    theme_reload(NULL);
    return true;
}

int theme_find(const char *name_or_id) {
    if (!name_or_id || !*name_or_id) {
        return -1;
    }
    int bi = find_builtin_by_name_or_id(name_or_id);
    if (bi >= 0) {
        return bi;
    }
    g_mutex_lock(&g_themes_lock);
    ensure_loaded_locked();
    int found = -1;
    for (guint i = 0; g_custom_themes && i < g_custom_themes->len; i++) {
        CustomThemeEntry *ent = g_custom_themes->pdata[i];
        if (g_ascii_strcasecmp(name_or_id, ent->id_buf) == 0 ||
            g_ascii_strcasecmp(name_or_id, ent->name_buf) == 0) {
            found = theme_count + (int)i;
            break;
        }
    }
    g_mutex_unlock(&g_themes_lock);
    return found;
}

int theme_load_or(int fallback) {
    int total = theme_total_count();
    g_autofree char *file = g_build_filename(theme_config_base(), "colosseum", "theme", NULL);
    g_autofree char *name = NULL;
    if (g_file_get_contents(file, &name, NULL, NULL)) {
        g_strstrip(name);
        int idx = theme_find(name);
        if (idx >= 0) {
            return idx;
        }
    }
    return (fallback >= 0 && fallback < total) ? fallback : 0;
}

int theme_load(void) {
    int def = theme_find("vesper");
    return theme_load_or(def >= 0 ? def : 0);
}

bool theme_save(int index, GError **error) {
    Theme snap = {0};
    g_autofree char *tname = NULL;
    if (!theme_copy_by_index(index, &snap, &tname, NULL, NULL) || !tname || !*tname) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "Invalid theme index");
        return false;
    }
    g_autofree char *dir = g_build_filename(theme_config_base(), "colosseum", NULL);
    if (g_mkdir_with_parents(dir, 0700) < 0) {
        g_set_error_literal(error, G_FILE_ERROR, g_file_error_from_errno(errno), g_strerror(errno));
        return false;
    }
    g_autofree char *file = g_build_filename(dir, "theme", NULL);
    return g_file_set_contents_full(file, tname, -1, G_FILE_SET_CONTENTS_CONSISTENT, 0600, error);
}
