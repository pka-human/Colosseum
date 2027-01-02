#include "web_mods.h"
#include "llm.h"
#include <curl/curl.h>
#include <errno.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

static const char *const DEFAULT_MOD_CSS =
    "/* Colosseum Web UI mod styles */\n"
    "/* Available theme tokens: --ink, --panel, --raised, --border, --muted, --text, --accent */\n";

static const char *const DEFAULT_MOD_JS_FMT =
    "// Colosseum Web UI mod (%s)\n"
    "// Loaded as an ES module with window.ColoUI (apiVersion: 1).\n"
    "export default function init(ColoUI) {\n"
    "  // Example: register a slash command\n"
    "  // ColoUI.registerSlashCommand({\n"
    "  //   name: '/hello',\n"
    "  //   hint: 'Say hello from %s',\n"
    "  //   run: () => ColoUI.toast('Hello from %s!', 'ok'),\n"
    "  // });\n"
    "  console.info('[mod:%s] loaded (ColoUI v' + ColoUI.apiVersion + ')');\n"
    "}\n";

static void G_GNUC_PRINTF(3, 4) set_err(char *err, size_t err_size, const char *fmt, ...) {
    if (!err || err_size == 0 || !fmt) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    g_vsnprintf(err, (gulong)err_size, fmt, ap);
    va_end(ap);
}

static const char *web_mods_config_base(void) {
    const char *xdg = g_getenv("XDG_CONFIG_HOME");
    return (xdg && *xdg) ? xdg : g_get_user_config_dir();
}

char *web_mods_user_dir(void) {
    return g_build_filename(web_mods_config_base(), "colosseum", "web-mods", NULL);
}

void web_mod_free(WebMod *m) {
    if (!m) {
        return;
    }
    g_free(m->id);
    g_free(m->name);
    g_free(m->version);
    g_free(m->description);
    g_free(m->dir_path);
    g_free(m->manifest_path);
    g_free(m->error);
    if (m->styles) {
        g_ptr_array_unref(m->styles);
    }
    if (m->scripts) {
        g_ptr_array_unref(m->scripts);
    }
    g_free(m);
}

static void web_mod_destroy_cb(gpointer p) {
    web_mod_free(p);
}

bool web_mod_valid_id(const char *id) {
    if (!id || !*id) {
        return false;
    }
    size_t len = strlen(id);
    if (len < 1 || len > 64) {
        return false;
    }
    unsigned char first = (unsigned char)id[0];
    if (!((first >= 'a' && first <= 'z') || (first >= '0' && first <= '9'))) {
        return false;
    }
    for (size_t i = 1; i < len; i++) {
        unsigned char c = (unsigned char)id[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) {
            return false;
        }
    }
    return true;
}

static char *slugify_mod_id(const char *raw) {
    if (!raw || !*raw) {
        return g_strdup("");
    }
    GString *out = g_string_new(NULL);
    bool prev_dash = false;
    for (const char *p = raw; *p && out->len < 64; p++) {
        unsigned char c = (unsigned char)*p;
        if (c >= 'A' && c <= 'Z') {
            c = (unsigned char)(c - 'A' + 'a');
        }
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-') {
            if (out->len == 0 && (c == '_' || c == '-')) {
                continue;
            }
            g_string_append_c(out, (char)c);
            prev_dash = (c == '-' || c == '_');
        } else if (out->len > 0 && !prev_dash) {
            g_string_append_c(out, '-');
            prev_dash = true;
        }
    }
    while (out->len > 0 && (out->str[out->len - 1] == '-' || out->str[out->len - 1] == '_')) {
        g_string_truncate(out, out->len - 1);
    }
    return g_string_free(out, false);
}

bool web_mod_safe_rel_path(const char *rel) {
    if (!rel || !*rel) {
        return false;
    }
    if (rel[0] == '/' || rel[0] == '\\') {
        return false;
    }
    if (g_ascii_isalpha((guchar)rel[0]) && rel[1] == ':') {
        return false;
    }
    for (const unsigned char *p = (const unsigned char *)rel; *p; p++) {
        if (*p < 0x20 || *p == '\\' || *p == 0x7f) {
            return false;
        }
    }
    g_auto(GStrv) segs = g_strsplit(rel, "/", -1);
    if (!segs || !segs[0]) {
        return false;
    }
    for (int i = 0; segs[i]; i++) {
        if (!segs[i][0] || g_str_equal(segs[i], ".") || g_str_equal(segs[i], "..")) {
            return false;
        }
    }
    return true;
}

static bool path_is_inside_dir(const char *base_dir, const char *candidate) {
    if (!base_dir || !candidate) {
        return false;
    }
    g_autofree char *cbase = g_canonicalize_filename(base_dir, NULL);
    g_autofree char *ccand = g_canonicalize_filename(candidate, NULL);
    if (!cbase || !ccand) {
        return false;
    }
    size_t blen = strlen(cbase);
    while (blen > 1 && (cbase[blen - 1] == '/' || cbase[blen - 1] == '\\')) {
        cbase[--blen] = '\0';
    }
#ifdef _WIN32
    if (g_ascii_strncasecmp(cbase, ccand, blen) != 0) {
        return false;
    }
#else
    if (strncmp(cbase, ccand, blen) != 0) {
        return false;
    }
#endif
    return ccand[blen] == '/' || ccand[blen] == '\\';
}

static bool has_symlink_in_rel_chain(const char *base_dir, const char *rel_path) {
    if (!base_dir || !rel_path) {
        return true;
    }
    if (g_file_test(base_dir, G_FILE_TEST_IS_SYMLINK)) {
        return true;
    }
    g_auto(GStrv) segs = g_strsplit(rel_path, "/", -1);
    g_autofree char *cur = g_strdup(base_dir);
    for (int i = 0; segs && segs[i]; i++) {
        g_autofree char *next = g_build_filename(cur, segs[i], NULL);
        if (g_file_test(next, G_FILE_TEST_IS_SYMLINK)) {
            return true;
        }
        g_free(cur);
        cur = g_steal_pointer(&next);
    }
    return false;
}

static const char *jstr_member(JsonObject *obj, const char *key) {
    if (!obj || !json_object_has_member(obj, key) || json_object_get_null_member(obj, key)) {
        return NULL;
    }
    JsonNode *n = json_object_get_member(obj, key);
    if (n && JSON_NODE_HOLDS_VALUE(n) && json_node_get_value_type(n) == G_TYPE_STRING) {
        return json_node_get_string(n);
    }
    return NULL;
}

static bool parse_rel_string_array(JsonObject *obj, const char *key, GPtrArray *out, char *err,
                                   size_t err_size) {
    if (!obj || !json_object_has_member(obj, key) || json_object_get_null_member(obj, key)) {
        return true;
    }
    JsonNode *n = json_object_get_member(obj, key);
    if (!n || !JSON_NODE_HOLDS_ARRAY(n)) {
        set_err(err, err_size, "Manifest field '%s' must be an array of relative paths", key);
        return false;
    }
    JsonArray *arr = json_node_get_array(n);
    guint len = arr ? json_array_get_length(arr) : 0;
    for (guint i = 0; i < len; i++) {
        JsonNode *el = json_array_get_element(arr, i);
        if (!el || !JSON_NODE_HOLDS_VALUE(el) || json_node_get_value_type(el) != G_TYPE_STRING) {
            set_err(err, err_size, "Manifest field '%s' must contain only strings", key);
            return false;
        }
        const char *val = json_node_get_string(el);
        if (!web_mod_safe_rel_path(val)) {
            set_err(err, err_size, "Unsafe path '%s' in manifest field '%s'", val ? val : "", key);
            return false;
        }
        g_ptr_array_add(out, g_strdup(val));
    }
    return true;
}

static WebMod *load_mod_from_dir(const char *dir_name, const char *dir_path) {
    WebMod *m = g_new0(WebMod, 1);
    m->id = g_strdup(dir_name);
    m->name = g_strdup(dir_name);
    m->version = g_strdup("1.0.0");
    m->description = g_strdup("");
    m->dir_path = g_strdup(dir_path);
    m->manifest_path = g_build_filename(dir_path, "mod.json", NULL);
    m->enabled = true;
    m->order = 100;
    m->styles = g_ptr_array_new_with_free_func(g_free);
    m->scripts = g_ptr_array_new_with_free_func(g_free);

    if (!g_file_test(m->manifest_path, G_FILE_TEST_IS_REGULAR)) {
        m->enabled = false;
        m->error = g_strdup("Missing mod.json");
        return m;
    }

    g_autofree char *raw = NULL;
    gsize raw_len = 0;
    g_autoptr(GError) gerr = NULL;
    if (!g_file_get_contents(m->manifest_path, &raw, &raw_len, &gerr)) {
        m->enabled = false;
        m->error = g_strdup_printf("Failed to read mod.json: %s", gerr ? gerr->message : "error");
        return m;
    }

    g_autoptr(JsonParser) parser = json_parser_new();
    if (!json_parser_load_from_data(parser, raw, (gssize)raw_len, &gerr)) {
        m->enabled = false;
        m->error = g_strdup_printf("Invalid mod.json: %s", gerr ? gerr->message : "parse error");
        return m;
    }
    JsonNode *root = json_parser_get_root(parser);
    if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
        m->enabled = false;
        m->error = g_strdup("Invalid mod.json: root must be a JSON object");
        return m;
    }
    JsonObject *obj = json_node_get_object(root);

    const char *name = jstr_member(obj, "name");
    if (name && *name) {
        g_free(m->name);
        m->name = g_strdup(name);
    }
    const char *version = jstr_member(obj, "version");
    if (version && *version) {
        g_free(m->version);
        m->version = g_strdup(version);
    }
    const char *desc = jstr_member(obj, "description");
    if (desc) {
        g_free(m->description);
        m->description = g_strdup(desc);
    }
    if (json_object_has_member(obj, "enabled") && !json_object_get_null_member(obj, "enabled")) {
        JsonNode *en = json_object_get_member(obj, "enabled");
        if (en && JSON_NODE_HOLDS_VALUE(en) && json_node_get_value_type(en) == G_TYPE_BOOLEAN) {
            m->enabled = json_node_get_boolean(en);
        }
    }
    if (json_object_has_member(obj, "order") && !json_object_get_null_member(obj, "order")) {
        JsonNode *on = json_object_get_member(obj, "order");
        if (on && JSON_NODE_HOLDS_VALUE(on) &&
            (json_node_get_value_type(on) == G_TYPE_INT64 ||
             json_node_get_value_type(on) == G_TYPE_DOUBLE)) {
            m->order = (int)json_node_get_int(on);
        }
    }

    bool has_styles = json_object_has_member(obj, "styles");
    bool has_scripts = json_object_has_member(obj, "scripts");
    char perr[256] = {0};
    if (!parse_rel_string_array(obj, "styles", m->styles, perr, sizeof perr) ||
        !parse_rel_string_array(obj, "scripts", m->scripts, perr, sizeof perr)) {
        m->enabled = false;
        m->error = g_strdup(perr[0] ? perr : "Invalid styles/scripts array in mod.json");
        return m;
    }
    if (!has_styles && !has_scripts) {
        g_autofree char *def_css = g_build_filename(dir_path, "style.css", NULL);
        if (g_file_test(def_css, G_FILE_TEST_IS_REGULAR)) {
            g_ptr_array_add(m->styles, g_strdup("style.css"));
        }
        g_autofree char *def_js = g_build_filename(dir_path, "mod.js", NULL);
        if (g_file_test(def_js, G_FILE_TEST_IS_REGULAR)) {
            g_ptr_array_add(m->scripts, g_strdup("mod.js"));
        }
    }
    return m;
}

static gint compare_mods(gconstpointer a, gconstpointer b) {
    const WebMod *ma = *(const WebMod *const *)a;
    const WebMod *mb = *(const WebMod *const *)b;
    if (ma->order != mb->order) {
        return ma->order < mb->order ? -1 : 1;
    }
    return g_strcmp0(ma->id, mb->id);
}

GPtrArray *web_mods_scan(void) {
    GPtrArray *out = g_ptr_array_new_with_free_func(web_mod_destroy_cb);
    g_autofree char *root = web_mods_user_dir();
    if (!root || !g_file_test(root, G_FILE_TEST_IS_DIR)) {
        return out;
    }
    GDir *d = g_dir_open(root, 0, NULL);
    if (!d) {
        return out;
    }
    const char *name;
    while ((name = g_dir_read_name(d)) != NULL) {
        if (!web_mod_valid_id(name)) {
            continue;
        }
        g_autofree char *sub = g_build_filename(root, name, NULL);
        if (!g_file_test(sub, G_FILE_TEST_IS_DIR) || g_file_test(sub, G_FILE_TEST_IS_SYMLINK)) {
            continue;
        }
        g_ptr_array_add(out, load_mod_from_dir(name, sub));
    }
    g_dir_close(d);
    g_ptr_array_sort(out, compare_mods);
    return out;
}

WebMod *web_mods_find(const char *id) {
    if (!web_mod_valid_id(id)) {
        return NULL;
    }
    g_autofree char *root = web_mods_user_dir();
    g_autofree char *sub = g_build_filename(root, id, NULL);
    if (!g_file_test(sub, G_FILE_TEST_IS_DIR) || g_file_test(sub, G_FILE_TEST_IS_SYMLINK)) {
        return NULL;
    }
    return load_mod_from_dir(id, sub);
}

static char *json_node_to_pretty(JsonNode *root) {
    g_autoptr(JsonGenerator) gen = json_generator_new();
    json_generator_set_pretty(gen, TRUE);
    json_generator_set_indent(gen, 2);
    json_generator_set_root(gen, root);
    gsize len = 0;
    char *txt = json_generator_to_data(gen, &len);
    if (!txt) {
        return NULL;
    }
    if (len == 0 || txt[len - 1] != '\n') {
        char *nl = g_strconcat(txt, "\n", NULL);
        g_free(txt);
        return nl;
    }
    return txt;
}

static bool write_text_atomic(const char *path, const char *content, char *err, size_t err_size) {
    g_autofree char *dir = g_path_get_dirname(path);
    if (g_mkdir_with_parents(dir, 0755) != 0) {
        set_err(err, err_size, "Cannot create directory '%s': %s", dir, g_strerror(errno));
        return false;
    }
    g_autoptr(GError) gerr = NULL;
    if (!g_file_set_contents_full(path, content ? content : "", (gssize)(content ? strlen(content) : 0),
                                  G_FILE_SET_CONTENTS_CONSISTENT, 0644, &gerr)) {
        set_err(err, err_size, "Failed to write '%s': %s", path, gerr ? gerr->message : "error");
        return false;
    }
    return true;
}

bool web_mods_set_enabled(const char *id, bool enabled, char *err, size_t err_size) {
    if (!web_mod_valid_id(id)) {
        set_err(err, err_size, "Invalid mod id '%s'", id ? id : "");
        return false;
    }
    g_autofree char *root = web_mods_user_dir();
    g_autofree char *dir = g_build_filename(root, id, NULL);
    g_autofree char *manifest = g_build_filename(dir, "mod.json", NULL);
    if (!g_file_test(dir, G_FILE_TEST_IS_DIR) || g_file_test(dir, G_FILE_TEST_IS_SYMLINK)) {
        set_err(err, err_size, "Mod '%s' not found", id);
        return false;
    }
    if (!g_file_test(manifest, G_FILE_TEST_IS_REGULAR) ||
        g_file_test(manifest, G_FILE_TEST_IS_SYMLINK)) {
        set_err(err, err_size, "Mod '%s' is missing mod.json", id);
        return false;
    }
    g_autofree char *raw = NULL;
    gsize raw_len = 0;
    g_autoptr(GError) gerr = NULL;
    if (!g_file_get_contents(manifest, &raw, &raw_len, &gerr)) {
        set_err(err, err_size, "Failed to read mod.json: %s", gerr ? gerr->message : "error");
        return false;
    }
    g_autoptr(JsonParser) parser = json_parser_new();
    if (!json_parser_load_from_data(parser, raw, (gssize)raw_len, &gerr)) {
        set_err(err, err_size, "Invalid mod.json: %s", gerr ? gerr->message : "parse error");
        return false;
    }
    JsonNode *jroot = json_parser_get_root(parser);
    if (!jroot || !JSON_NODE_HOLDS_OBJECT(jroot)) {
        set_err(err, err_size, "Invalid mod.json: root must be a JSON object");
        return false;
    }
    JsonObject *obj = json_node_get_object(jroot);
    json_object_set_boolean_member(obj, "enabled", enabled);
    g_autofree char *out = json_node_to_pretty(jroot);
    if (!out) {
        set_err(err, err_size, "Failed to serialize mod.json");
        return false;
    }
    return write_text_atomic(manifest, out, err, err_size);
}

bool web_mods_create(const char *id, const char *name, const char *description,
                     const char *css_or_null, const char *js_or_null, char **out_dir, char *err,
                     size_t err_size) {
    if (!web_mod_valid_id(id)) {
        set_err(err, err_size,
                "Invalid mod id '%s' (use 1-64 chars: a-z, 0-9, '-', '_', starting with a-z/0-9)",
                id ? id : "");
        return false;
    }
    g_autofree char *root = web_mods_user_dir();
    if (g_mkdir_with_parents(root, 0755) != 0) {
        set_err(err, err_size, "Cannot create web-mods directory '%s': %s", root,
                g_strerror(errno));
        return false;
    }
    g_autofree char *dir = g_build_filename(root, id, NULL);
    if (g_file_test(dir, G_FILE_TEST_EXISTS)) {
        set_err(err, err_size, "Mod '%s' already exists", id);
        return false;
    }
    if (g_mkdir_with_parents(dir, 0755) != 0) {
        set_err(err, err_size, "Cannot create mod directory '%s': %s", dir, g_strerror(errno));
        return false;
    }

    const char *disp_name = (name && *name) ? name : id;
    const char *desc = description ? description : "";

    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "id");
    json_builder_add_string_value(b, id);
    json_builder_set_member_name(b, "name");
    json_builder_add_string_value(b, disp_name);
    json_builder_set_member_name(b, "version");
    json_builder_add_string_value(b, "1.0.0");
    json_builder_set_member_name(b, "description");
    json_builder_add_string_value(b, desc);
    json_builder_set_member_name(b, "enabled");
    json_builder_add_boolean_value(b, TRUE);
    json_builder_set_member_name(b, "order");
    json_builder_add_int_value(b, 100);
    json_builder_set_member_name(b, "styles");
    json_builder_begin_array(b);
    json_builder_add_string_value(b, "style.css");
    json_builder_end_array(b);
    json_builder_set_member_name(b, "scripts");
    json_builder_begin_array(b);
    json_builder_add_string_value(b, "mod.js");
    json_builder_end_array(b);
    json_builder_end_object(b);

    g_autoptr(JsonNode) mnode = json_builder_get_root(b);
    g_autofree char *manifest_txt = json_node_to_pretty(mnode);
    g_autofree char *manifest_path = g_build_filename(dir, "mod.json", NULL);
    if (!manifest_txt || !write_text_atomic(manifest_path, manifest_txt, err, err_size)) {
        return false;
    }

    g_autofree char *css_path = g_build_filename(dir, "style.css", NULL);
    if (!write_text_atomic(css_path, css_or_null ? css_or_null : DEFAULT_MOD_CSS, err, err_size)) {
        return false;
    }

    g_autofree char *default_js = g_strdup_printf(DEFAULT_MOD_JS_FMT, id, id, disp_name, id);
    g_autofree char *js_path = g_build_filename(dir, "mod.js", NULL);
    if (!write_text_atomic(js_path, js_or_null ? js_or_null : default_js, err, err_size)) {
        return false;
    }

    if (out_dir) {
        *out_dir = g_strdup(dir);
    }
    return true;
}

static bool copy_mod_tree(const char *src_dir, const char *dst_dir, int depth, char *err,
                          size_t err_size) {
    if (depth > 16) {
        set_err(err, err_size, "Mod directory nesting exceeds maximum depth (16)");
        return false;
    }
    if (g_mkdir_with_parents(dst_dir, 0755) != 0) {
        set_err(err, err_size, "Cannot create directory '%s': %s", dst_dir, g_strerror(errno));
        return false;
    }
    GDir *d = g_dir_open(src_dir, 0, NULL);
    if (!d) {
        set_err(err, err_size, "Cannot read directory '%s'", src_dir);
        return false;
    }
    const char *entry;
    bool ok = true;
    while (ok && (entry = g_dir_read_name(d)) != NULL) {
        if (g_str_equal(entry, ".git") || g_str_equal(entry, ".svn") ||
            g_str_equal(entry, ".hg") || g_str_equal(entry, "node_modules")) {
            continue;
        }
        g_autofree char *sp = g_build_filename(src_dir, entry, NULL);
        g_autofree char *dp = g_build_filename(dst_dir, entry, NULL);
        if (g_file_test(sp, G_FILE_TEST_IS_SYMLINK)) {
            continue;
        }
        if (g_file_test(sp, G_FILE_TEST_IS_DIR)) {
            ok = copy_mod_tree(sp, dp, depth + 1, err, err_size);
        } else if (g_file_test(sp, G_FILE_TEST_IS_REGULAR)) {
            g_autofree char *data = NULL;
            gsize len = 0;
            g_autoptr(GError) gerr = NULL;
            if (!g_file_get_contents(sp, &data, &len, &gerr)) {
                set_err(err, err_size, "Failed to read '%s': %s", sp,
                        gerr ? gerr->message : "error");
                ok = false;
                break;
            }
            if (!g_file_set_contents_full(dp, data, (gssize)len, G_FILE_SET_CONTENTS_CONSISTENT,
                                          0644, &gerr)) {
                set_err(err, err_size, "Failed to write '%s': %s", dp,
                        gerr ? gerr->message : "error");
                ok = false;
                break;
            }
        }
    }
    g_dir_close(d);
    return ok;
}

static void rm_tree_no_follow(const char *path) {
    if (!path || !*path) {
        return;
    }
    if (g_file_test(path, G_FILE_TEST_IS_DIR) && !g_file_test(path, G_FILE_TEST_IS_SYMLINK)) {
        GDir *d = g_dir_open(path, 0, NULL);
        if (d) {
            const char *fn;
            while ((fn = g_dir_read_name(d)) != NULL) {
                g_autofree char *child = g_build_filename(path, fn, NULL);
                rm_tree_no_follow(child);
            }
            g_dir_close(d);
        }
        g_rmdir(path);
    } else {
        g_unlink(path);
    }
}

G_DEFINE_AUTOPTR_CLEANUP_FUNC(CURL, curl_easy_cleanup)

typedef struct {
    GString *data;
    gsize remaining;
    gint64 deadline;
} ModDownload;

static size_t mod_download_write(char *ptr, size_t size, size_t count, void *user) {
    ModDownload *dl = user;
    size_t len = size * count;
    if (len > dl->remaining || len > 2 * 1024 * 1024 - dl->data->len) {
        return 0;
    }
    dl->remaining -= len;
    g_string_append_len(dl->data, ptr, (gssize)len);
    return len;
}

static bool mod_download(CURL *curl, ModDownload *dl, const char *url, const char *name,
                         bool *missing, char *err, size_t err_size) {
    gint64 ms = (dl->deadline - g_get_monotonic_time()) / 1000;
    if (!url || ms <= 0) {
        set_err(err, err_size, "%s: %s", name, url ? "Install timed out" : "Invalid URL");
        return false;
    }
    g_string_truncate(dl->data, 0);
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR,
                     g_ascii_strncasecmp(url, "https:", 6) == 0 ? "https" : "http,https");
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, (long)MIN(ms, 20000));
    CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    if (missing && rc == CURLE_OK && status == 404) {
        *missing = true;
        return true;
    }
    if (rc != CURLE_OK || status != 200) {
        set_err(err, err_size, "Failed to download %s (HTTP %ld, %s)", name, status,
                rc == CURLE_WRITE_ERROR ? "mod size limit exceeded" : curl_easy_strerror(rc));
        return false;
    }
    return true;
}

static bool download_assets(CURL *curl, ModDownload *dl, const char *base, JsonObject *obj,
                            GPtrArray *paths, const char *tmp, char *err, size_t err_size) {
    bool discover =
        !json_object_has_member(obj, "styles") && !json_object_has_member(obj, "scripts");
    if (discover) {
        g_ptr_array_add(paths, g_strdup("style.css"));
        g_ptr_array_add(paths, g_strdup("mod.js"));
    }
    guint entries = paths->len;
    if (!parse_rel_string_array(obj, "assets", paths, err, err_size)) {
        return false;
    }
    if (paths->len > 64) {
        set_err(err, err_size, "Remote mods support at most 64 files");
        return false;
    }
    bool found_entry = false;
    for (guint i = 0; i < paths->len; ++i) {
        const char *rel = paths->pdata[i];
        // Exclude Windows drive/stream syntax and components normalized by Win32.
        if (strlen(rel) > 1024 || strchr(rel, ':') || strstr(rel, "./") || strstr(rel, " /") ||
            g_str_has_suffix(rel, ".") || g_str_has_suffix(rel, " ") ||
            g_ascii_strcasecmp(rel, "mod.json") == 0) {
            set_err(err, err_size, "Unsafe mod asset path '%s'", rel);
            return false;
        }
        g_autofree char *path = g_build_filename(tmp, rel, NULL);
        if (g_file_test(path, G_FILE_TEST_EXISTS)) {
            set_err(err, err_size, "Conflicting asset path '%s'", rel);
            return false;
        }
        g_autofree char *escaped = g_uri_escape_string(rel, "/", FALSE);
        g_autofree char *url = g_uri_resolve_relative(base, escaped, G_URI_FLAGS_ENCODED, NULL);
        bool missing = false;
        if (!mod_download(curl, dl, url, rel, discover && i < entries ? &missing : NULL, err,
                          err_size)) {
            return false;
        }
        if (missing) {
            continue;
        }
        g_autofree char *dir = g_path_get_dirname(path);
        if (g_mkdir_with_parents(dir, 0700) != 0 ||
            !g_file_set_contents(path, dl->data->str, (gssize)dl->data->len, NULL)) {
            set_err(err, err_size, "Failed to write mod asset '%s'", rel);
            return false;
        }
        found_entry |= i < entries;
    }
    if (!found_entry) {
        set_err(err, err_size, "No mod files found; check styles and scripts in mod.json");
    }
    return found_entry;
}

bool web_mods_install(const char *source, char **out_id, char *err, size_t err_size) {
    if (!source || !*source) {
        set_err(err, err_size, "Missing mod directory or manifest URL");
        return false;
    }
    bool remote = g_ascii_strncasecmp(source, "https://", 8) == 0 ||
                  g_ascii_strncasecmp(source, "http://", 7) == 0;
    g_autoptr(CURL) curl = NULL;
    g_autoptr(GString) buffer = NULL;
    ModDownload dl = {.remaining = 8 * 1024 * 1024,
                      .deadline = g_get_monotonic_time() + 60 * G_TIME_SPAN_SECOND};
    g_autofree char *base_url = NULL;
    g_autofree char *raw = NULL;
    gsize raw_len = 0;
    g_autoptr(GError) gerr = NULL;
    if (remote) {
        llm_ensure_curl_init();
        curl = curl_easy_init();
        if (!curl) {
            set_err(err, err_size, "Failed to initialize HTTP client");
            return false;
        }
        buffer = g_string_new(NULL);
        dl.data = buffer;
        llm_configure_curl_ssl(curl);
        curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
        curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, mod_download_write);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &dl);
        if (!mod_download(curl, &dl, source, "mod.json", NULL, err, err_size)) {
            return false;
        }
        char *effective = NULL;
        curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &effective);
        base_url = g_strdup(effective);
        raw_len = buffer->len;
        raw = g_strndup(buffer->str, raw_len);
        if (strlen(raw) != raw_len) {
            set_err(err, err_size, "Invalid mod.json: embedded NUL");
            return false;
        }
    } else {
        g_autofree char *manifest = g_build_filename(source, "mod.json", NULL);
        if (!g_file_test(manifest, G_FILE_TEST_IS_REGULAR) ||
            g_file_test(manifest, G_FILE_TEST_IS_SYMLINK) ||
            !g_file_get_contents(manifest, &raw, &raw_len, &gerr)) {
            set_err(err, err_size, "Failed to read mod.json: %s",
                    gerr ? gerr->message : "missing or symlink");
            return false;
        }
    }
    g_autoptr(JsonParser) parser = json_parser_new();
    if (!json_parser_load_from_data(parser, raw, (gssize)raw_len, &gerr)) {
        set_err(err, err_size, "Invalid mod.json: %s", gerr ? gerr->message : "parse error");
        return false;
    }
    JsonNode *jroot = json_parser_get_root(parser);
    if (!jroot || !JSON_NODE_HOLDS_OBJECT(jroot)) {
        set_err(err, err_size, "Invalid mod.json: root must be a JSON object");
        return false;
    }
    JsonObject *obj = json_node_get_object(jroot);
    const char *raw_id = jstr_member(obj, "id");
    if (remote && !web_mod_valid_id(raw_id)) {
        set_err(err, err_size, "Remote mod.json requires a valid id");
        return false;
    }
    g_autofree char *base = g_path_get_basename(source);
    g_autofree char *slug =
        remote ? g_strdup(raw_id) : slugify_mod_id((raw_id && *raw_id) ? raw_id : base);
    if (!web_mod_valid_id(slug)) {
        set_err(err, err_size, "Could not derive a valid mod id from '%s'",
                (raw_id && *raw_id) ? raw_id : base);
        return false;
    }

    g_autoptr(GPtrArray) paths = g_ptr_array_new_with_free_func(g_free);
    if (!parse_rel_string_array(obj, "styles", paths, err, err_size) ||
        !parse_rel_string_array(obj, "scripts", paths, err, err_size)) {
        return false;
    }

    g_autofree char *root = web_mods_user_dir();
    if (g_mkdir_with_parents(root, 0755) != 0) {
        set_err(err, err_size, "Cannot create web-mods directory '%s': %s", root,
                g_strerror(errno));
        return false;
    }
    g_autofree char *dst = g_build_filename(root, slug, NULL);
    if (!remote && path_is_inside_dir(source, dst)) {
        set_err(err, err_size, "Cannot install mod from '%s' into its own subdirectory", source);
        return false;
    }
    g_autofree char *tmp = g_build_filename(root, ".install-XXXXXX", NULL);
    if (!g_mkdtemp(tmp)) {
        set_err(err, err_size, "Failed to stage mod: %s", g_strerror(errno));
        return false;
    }
    g_autofree char *manifest = g_build_filename(tmp, "mod.json", NULL);
    bool staged = remote ? write_text_atomic(manifest, raw, err, err_size) &&
                               download_assets(curl, &dl, base_url, obj, paths, tmp, err, err_size)
                         : copy_mod_tree(source, tmp, 0, err, err_size);
    if (!staged) {
        rm_tree_no_follow(tmp);
        return false;
    }
    g_autofree char *backup = g_strconcat(tmp, ".old", NULL);
    bool replace = g_file_test(dst, G_FILE_TEST_EXISTS);
    if ((replace && g_rename(dst, backup) != 0) || g_rename(tmp, dst) != 0) {
        set_err(err, err_size, "Failed to install mod into '%s': %s", dst, g_strerror(errno));
        if (replace && g_file_test(backup, G_FILE_TEST_EXISTS)) {
            g_rename(backup, dst);
        }
        rm_tree_no_follow(tmp);
        return false;
    }
    if (replace) {
        rm_tree_no_follow(backup);
    }
    if (out_id) {
        *out_id = g_strdup(slug);
    }
    return true;
}

bool web_mods_save_file(const char *id, const char *rel_path, const char *content, char *err,
                        size_t err_size) {
    if (!web_mod_valid_id(id)) {
        set_err(err, err_size, "Invalid mod id '%s'", id ? id : "");
        return false;
    }
    if (!web_mod_safe_rel_path(rel_path)) {
        set_err(err, err_size, "Invalid relative file path '%s'", rel_path ? rel_path : "");
        return false;
    }
    g_autofree char *root = web_mods_user_dir();
    g_autofree char *dir = g_build_filename(root, id, NULL);
    if (!g_file_test(dir, G_FILE_TEST_IS_DIR) || g_file_test(dir, G_FILE_TEST_IS_SYMLINK)) {
        set_err(err, err_size, "Mod '%s' not found", id);
        return false;
    }
    if (has_symlink_in_rel_chain(dir, rel_path)) {
        set_err(err, err_size, "Refusing to write through symlink");
        return false;
    }
    if (g_ascii_strcasecmp(rel_path, "mod.json") == 0) {
        g_autoptr(JsonParser) parser = json_parser_new();
        g_autoptr(GError) gerr = NULL;
        if (!json_parser_load_from_data(parser, content ? content : "", -1, &gerr)) {
            set_err(err, err_size, "Invalid mod.json: %s", gerr ? gerr->message : "parse error");
            return false;
        }
        JsonNode *jroot = json_parser_get_root(parser);
        if (!jroot || !JSON_NODE_HOLDS_OBJECT(jroot)) {
            set_err(err, err_size, "Invalid mod.json: root must be a JSON object");
            return false;
        }
        JsonObject *obj = json_node_get_object(jroot);
        g_autoptr(GPtrArray) tmp_styles = g_ptr_array_new_with_free_func(g_free);
        g_autoptr(GPtrArray) tmp_scripts = g_ptr_array_new_with_free_func(g_free);
        if (!parse_rel_string_array(obj, "styles", tmp_styles, err, err_size) ||
            !parse_rel_string_array(obj, "scripts", tmp_scripts, err, err_size)) {
            return false;
        }
    }
    g_autofree char *full = g_build_filename(dir, rel_path, NULL);
    if (!path_is_inside_dir(dir, full)) {
        set_err(err, err_size, "Path escapes mod directory");
        return false;
    }
    return write_text_atomic(full, content ? content : "", err, err_size);
}

char *web_mods_resolve_asset(const char *id, const char *rel_path, char *err, size_t err_size) {
    if (!web_mod_valid_id(id)) {
        set_err(err, err_size, "Invalid mod id");
        return NULL;
    }
    if (!web_mod_safe_rel_path(rel_path)) {
        set_err(err, err_size, "Invalid asset path");
        return NULL;
    }
    g_autofree char *root = web_mods_user_dir();
    g_autofree char *dir = g_build_filename(root, id, NULL);
    if (!g_file_test(dir, G_FILE_TEST_IS_DIR) || g_file_test(dir, G_FILE_TEST_IS_SYMLINK)) {
        set_err(err, err_size, "Mod not found");
        return NULL;
    }
    if (has_symlink_in_rel_chain(dir, rel_path)) {
        set_err(err, err_size, "Symlinks are not allowed inside mods");
        return NULL;
    }
    g_autofree char *full = g_build_filename(dir, rel_path, NULL);
    if (!path_is_inside_dir(dir, full)) {
        set_err(err, err_size, "Asset path escapes mod directory");
        return NULL;
    }
    if (!g_file_test(full, G_FILE_TEST_IS_REGULAR)) {
        set_err(err, err_size, "Asset not found");
        return NULL;
    }
    return g_steal_pointer(&full);
}

bool web_mods_read_file(const char *id, const char *rel_path, char **out_data, gsize *out_len,
                        char *err, size_t err_size) {
    g_autofree char *full = web_mods_resolve_asset(id, rel_path, err, err_size);
    if (!full) {
        return false;
    }
    g_autoptr(GError) gerr = NULL;
    char *data = NULL;
    gsize len = 0;
    if (!g_file_get_contents(full, &data, &len, &gerr)) {
        set_err(err, err_size, "Failed to read file: %s", gerr ? gerr->message : "error");
        return false;
    }
    if (out_data) {
        *out_data = data;
    } else {
        g_free(data);
    }
    if (out_len) {
        *out_len = len;
    }
    return true;
}

static void list_files_recursive(const char *base_dir, const char *rel_prefix, GPtrArray *out,
                                 int depth) {
    if (depth > 6 || out->len >= 256) {
        return;
    }
    g_autofree char *cur = rel_prefix ? g_build_filename(base_dir, rel_prefix, NULL)
                                      : g_strdup(base_dir);
    GDir *d = g_dir_open(cur, 0, NULL);
    if (!d) {
        return;
    }
    const char *entry;
    while ((entry = g_dir_read_name(d)) != NULL && out->len < 256) {
        if (entry[0] == '.') {
            continue;
        }
        g_autofree char *full = g_build_filename(cur, entry, NULL);
        if (g_file_test(full, G_FILE_TEST_IS_SYMLINK)) {
            continue;
        }
        g_autofree char *rel = rel_prefix ? g_strdup_printf("%s/%s", rel_prefix, entry)
                                          : g_strdup(entry);
        if (g_file_test(full, G_FILE_TEST_IS_DIR)) {
            list_files_recursive(base_dir, rel, out, depth + 1);
        } else if (g_file_test(full, G_FILE_TEST_IS_REGULAR)) {
            g_ptr_array_add(out, g_steal_pointer(&rel));
        }
    }
    g_dir_close(d);
}

static gint compare_str_ptr(gconstpointer a, gconstpointer b) {
    return g_strcmp0(*(const char *const *)a, *(const char *const *)b);
}

GPtrArray *web_mods_list_files(const char *id) {
    GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
    if (!web_mod_valid_id(id)) {
        return out;
    }
    g_autofree char *root = web_mods_user_dir();
    g_autofree char *dir = g_build_filename(root, id, NULL);
    if (!g_file_test(dir, G_FILE_TEST_IS_DIR) || g_file_test(dir, G_FILE_TEST_IS_SYMLINK)) {
        return out;
    }
    list_files_recursive(dir, NULL, out, 0);
    g_ptr_array_sort(out, compare_str_ptr);
    return out;
}

bool web_mods_delete(const char *id, char *err, size_t err_size) {
    if (!web_mod_valid_id(id)) {
        set_err(err, err_size, "Invalid mod id '%s'", id ? id : "");
        return false;
    }
    g_autofree char *root = web_mods_user_dir();
    g_autofree char *dir = g_build_filename(root, id, NULL);
    if (!g_file_test(dir, G_FILE_TEST_EXISTS)) {
        set_err(err, err_size, "Mod '%s' not found", id);
        return false;
    }
    if (!path_is_inside_dir(root, dir)) {
        set_err(err, err_size, "Refusing to delete path outside web-mods directory");
        return false;
    }
    rm_tree_no_follow(dir);
    if (g_file_test(dir, G_FILE_TEST_EXISTS)) {
        set_err(err, err_size, "Failed to remove mod directory '%s'", dir);
        return false;
    }
    return true;
}
