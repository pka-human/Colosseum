#include "updater.h"
#include "llm.h"
#include <curl/curl.h>
#include <errno.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#ifndef COLOSSEUM_VERSION
#define COLOSSEUM_VERSION "2.1.0"
#endif

#ifdef COLOSSEUM_SERVER_ONLY
#ifdef _WIN32
#define COLO_BIN_NAME "colo-server.exe"
#else
#define COLO_BIN_NAME "colo-server"
#endif
#define COLO_ASSET_IS_SERVER 1
#else
#ifdef _WIN32
#define COLO_BIN_NAME "colo.exe"
#else
#define COLO_BIN_NAME "colo"
#endif
#define COLO_ASSET_IS_SERVER 0
#endif

#define COLOSSEUM_RELEASES_API "https://api.github.com/repos/pka-human/Colosseum/releases/latest"

static GMutex g_upd_lock;
static char **g_saved_argv = NULL;
static int g_saved_argc = 0;
static char *g_saved_cwd = NULL;
static char *g_saved_self_exe = NULL;
static bool g_restart_requested = false;
static char *g_restart_stage_dir = NULL;
static bool g_restart_strip_open = false;
static bool g_restart_is_tui = false;

void updater_set_launch_args(int argc, char **argv) {
    g_mutex_lock(&g_upd_lock);
    g_strfreev(g_saved_argv);
    g_saved_argv = NULL;
    g_saved_argc = 0;
    if (argc > 0 && argv) {
        g_saved_argv = g_new0(char *, (size_t)argc + 1);
        for (int i = 0; i < argc; i++) {
            g_saved_argv[i] = g_strdup(argv[i] ? argv[i] : "");
        }
        g_saved_argc = argc;
    }
    g_free(g_saved_cwd);
    g_saved_cwd = g_get_current_dir();
    if (!g_saved_self_exe) {
        g_mutex_unlock(&g_upd_lock);
        char *exe = updater_self_exe_path();
        g_mutex_lock(&g_upd_lock);
        if (!g_saved_self_exe && exe && *exe) {
            g_saved_self_exe = exe;
        } else {
            g_free(exe);
        }
    }
    g_mutex_unlock(&g_upd_lock);
}

void updater_request_restart(const char *stage_dir, bool strip_open, bool is_tui) {
    g_mutex_lock(&g_upd_lock);
    g_restart_requested = true;
    g_free(g_restart_stage_dir);
    g_restart_stage_dir = g_strdup(stage_dir);
    g_restart_strip_open = strip_open;
    g_restart_is_tui = is_tui;
    g_mutex_unlock(&g_upd_lock);
}

bool updater_take_pending_restart(char **stage_dir_out, bool *strip_open_out, bool *is_tui_out) {
    g_mutex_lock(&g_upd_lock);
    bool req = g_restart_requested;
    if (req) {
        g_restart_requested = false;
        if (stage_dir_out) {
            *stage_dir_out = g_steal_pointer(&g_restart_stage_dir);
        } else {
            g_clear_pointer(&g_restart_stage_dir, g_free);
        }
        if (strip_open_out) {
            *strip_open_out = g_restart_strip_open;
        }
        if (is_tui_out) {
            *is_tui_out = g_restart_is_tui;
        }
    }
    g_mutex_unlock(&g_upd_lock);
    return req;
}

const char *updater_platform_target(void) {
#ifdef _WIN32
    return "windows-x64";
#elif defined(__APPLE__)
#if defined(__aarch64__) || defined(__arm64__)
    return "macos-arm64";
#else
    return "macos-x64";
#endif
#else
#if defined(__aarch64__) || defined(__arm64__)
    return "linux-arm64";
#else
    return "linux-x64";
#endif
#endif
}

const char *updater_state_name(UpdateState state) {
    switch (state) {
    case UPDATE_IDLE:
        return "idle";
    case UPDATE_CHECKING:
        return "checking";
    case UPDATE_AVAILABLE:
        return "available";
    case UPDATE_UP_TO_DATE:
        return "up_to_date";
    case UPDATE_DOWNLOADING:
        return "downloading";
    case UPDATE_VERIFYING:
        return "verifying";
    case UPDATE_INSTALLING:
        return "installing";
    case UPDATE_RESTARTING:
        return "restarting";
    case UPDATE_ERROR:
        return "error";
    }
    return "idle";
}

bool updater_auto_check_disabled(void) {
    const char *v = g_getenv("COLOSSEUM_NO_UPDATE_CHECK");
    return v && (*v == '1' || g_ascii_strcasecmp(v, "true") == 0 ||
                 g_ascii_strcasecmp(v, "yes") == 0);
}

char *updater_sanitize_exe_path(const char *path) {
    if (!path || !*path) {
        return NULL;
    }
    char *out = g_strdup(path);
    const char *del = " (deleted)";
    size_t dlen = strlen(del);
    size_t len = strlen(out);
    while (len > dlen && g_str_has_suffix(out, del)) {
        len -= dlen;
        out[len] = '\0';
    }
    if (!*out) {
        g_free(out);
        return NULL;
    }
    return out;
}

static char *updater_resolve_self_exe(void) {
    g_mutex_lock(&g_upd_lock);
    char *saved = g_saved_self_exe ? updater_sanitize_exe_path(g_saved_self_exe) : NULL;
    char *argv0 = (g_saved_argc > 0 && g_saved_argv && g_saved_argv[0]) ? g_strdup(g_saved_argv[0])
                                                                        : NULL;
    g_mutex_unlock(&g_upd_lock);

#ifdef _WIN32
    if (saved && *saved) {
        g_free(argv0);
        return saved;
    }
    g_free(saved);
    g_free(argv0);
    return updater_self_exe_path();
#else
    if (saved && *saved && access(saved, X_OK) == 0) {
        g_free(argv0);
        return saved;
    }
    char *live = updater_self_exe_path();
    if (live && *live && access(live, X_OK) == 0) {
        g_free(saved);
        g_free(argv0);
        return live;
    }
    if (argv0 && *argv0) {
        char *found = g_path_is_absolute(argv0) ? g_strdup(argv0) : g_find_program_in_path(argv0);
        if (found && access(found, X_OK) == 0) {
            g_free(saved);
            g_free(live);
            g_free(argv0);
            return found;
        }
        g_free(found);
    }
    char *by_name = g_find_program_in_path(COLO_BIN_NAME);
    if (by_name && access(by_name, X_OK) == 0) {
        g_free(saved);
        g_free(live);
        g_free(argv0);
        return by_name;
    }
    g_free(by_name);
    g_free(argv0);
    if (saved && *saved) {
        g_free(live);
        return saved;
    }
    g_free(saved);
    return live;
#endif
}

char *updater_self_exe_path(void) {
#ifdef _WIN32
    wchar_t wbuf[32768];
    DWORD len = GetModuleFileNameW(NULL, wbuf, (DWORD)G_N_ELEMENTS(wbuf));
    if (len == 0 || len >= (DWORD)G_N_ELEMENTS(wbuf)) {
        return NULL;
    }
    wbuf[len] = L'\0';
    return g_utf16_to_utf8(wbuf, (glong)len, NULL, NULL, NULL);
#elif defined(__APPLE__)
    uint32_t sz = 0;
    _NSGetExecutablePath(NULL, &sz);
    if (sz == 0) {
        return NULL;
    }
    g_autofree char *raw = g_malloc(sz + 1);
    if (_NSGetExecutablePath(raw, &sz) != 0) {
        return NULL;
    }
    char resolved[PATH_MAX];
    if (realpath(raw, resolved)) {
        return g_strdup(resolved);
    }
    return g_strdup(raw);
#else
    char buf[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n > 0) {
        buf[n] = '\0';
        // After atomic rename() during in-place self-update on Linux, /proc/self/exe ends with
        // " (deleted)" even though the new binary is now at the original path.
        return updater_sanitize_exe_path(buf);
    }
    return NULL;
#endif
}

static bool parse_semver3(const char *s, int *maj, int *min, int *pat, bool *has_pre) {
    if (!s) {
        return false;
    }
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    if (*s == 'v' || *s == 'V') {
        s++;
    }
    if (!g_ascii_isdigit(*s)) {
        return false;
    }
    char *p = NULL;
    long a = strtol(s, &p, 10);
    long b = 0, c = 0;
    if (p && *p == '.') {
        b = strtol(p + 1, &p, 10);
        if (p && *p == '.') {
            c = strtol(p + 1, &p, 10);
        }
    }
    *maj = (int)a;
    *min = (int)b;
    *pat = (int)c;
    *has_pre = (p && *p == '-');
    return true;
}

bool updater_version_is_newer(const char *current, const char *candidate) {
    int cmaj = 0, cmin = 0, cpat = 0;
    int nmaj = 0, nmin = 0, npat = 0;
    bool cpre = false, npre = false;
    if (!parse_semver3(current, &cmaj, &cmin, &cpat, &cpre) ||
        !parse_semver3(candidate, &nmaj, &nmin, &npat, &npre)) {
        return false;
    }
    if (nmaj != cmaj) {
        return nmaj > cmaj;
    }
    if (nmin != cmin) {
        return nmin > cmin;
    }
    if (npat != cpat) {
        return npat > cpat;
    }
    // Same numeric triple: stable release is newer than a pre-release.
    return cpre && !npre;
}

void update_status_clear(UpdateStatus *st) {
    if (!st) {
        return;
    }
    g_clear_pointer(&st->current_version, g_free);
    g_clear_pointer(&st->latest_version, g_free);
    g_clear_pointer(&st->tag_name, g_free);
    g_clear_pointer(&st->release_notes, g_free);
    g_clear_pointer(&st->release_url, g_free);
    g_clear_pointer(&st->asset_name, g_free);
    g_clear_pointer(&st->asset_url, g_free);
    g_clear_pointer(&st->checksums_url, g_free);
    g_clear_pointer(&st->stage_dir, g_free);
    g_clear_pointer(&st->message, g_free);
    st->state = UPDATE_IDLE;
    st->progress_pct = 0;
    st->dismissed = false;
    st->restart_ready = false;
}

UpdateStatus *update_status_copy(const UpdateStatus *src) {
    if (!src) {
        return NULL;
    }
    UpdateStatus *d = g_new0(UpdateStatus, 1);
    d->state = src->state;
    d->current_version = g_strdup(src->current_version);
    d->latest_version = g_strdup(src->latest_version);
    d->tag_name = g_strdup(src->tag_name);
    d->release_notes = g_strdup(src->release_notes);
    d->release_url = g_strdup(src->release_url);
    d->asset_name = g_strdup(src->asset_name);
    d->asset_url = g_strdup(src->asset_url);
    d->checksums_url = g_strdup(src->checksums_url);
    d->stage_dir = g_strdup(src->stage_dir);
    d->message = g_strdup(src->message);
    d->progress_pct = src->progress_pct;
    d->dismissed = src->dismissed;
    d->restart_ready = src->restart_ready;
    return d;
}

void update_status_free(UpdateStatus *st) {
    if (!st) {
        return;
    }
    update_status_clear(st);
    g_free(st);
}

static size_t mem_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    GString *buf = userdata;
    size_t n = size * nmemb;
    if (buf->len + n > 4 * 1024 * 1024) {
        return 0;
    }
    g_string_append_len(buf, ptr, (gssize)n);
    return n;
}

static void rm_tree_local(const char *path) {
    if (!path || !*path) {
        return;
    }
    if (g_file_test(path, G_FILE_TEST_IS_DIR) && !g_file_test(path, G_FILE_TEST_IS_SYMLINK)) {
        GDir *d = g_dir_open(path, 0, NULL);
        if (d) {
            const char *fn;
            while ((fn = g_dir_read_name(d)) != NULL) {
                g_autofree char *child = g_build_filename(path, fn, NULL);
                rm_tree_local(child);
            }
            g_dir_close(d);
        }
        g_rmdir(path);
    } else {
        g_unlink(path);
    }
}

static bool valid_asset_filename(const char *name) {
    if (!name || !*name || strstr(name, "..")) {
        return false;
    }
    for (const char *p = name; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '.' || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

static bool http_get_string(const char *url, long timeout_sec, char **body_out, char **err_out) {
    llm_ensure_curl_init();
    CURL *curl = curl_easy_init();
    if (!curl) {
        if (err_out) {
            *err_out = g_strdup("curl init failed");
        }
        return false;
    }
    llm_configure_curl_ssl(curl);
    const char *env_u = g_getenv("COLOSSEUM_UPDATE_URL");
    const char *allow_protos = (env_u && *env_u) ? "http,https" : "https";
    g_autoptr(GString) buf = g_string_new(NULL);
    g_autofree char *ua = g_strdup_printf("Colosseum/%s", COLOSSEUM_VERSION);
    struct curl_slist *hdrs = NULL;
    hdrs = curl_slist_append(hdrs, "Accept: application/vnd.github+json");
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, ua);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, allow_protos);
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, allow_protos);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 6L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_sec);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, mem_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, buf);
    CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(curl);
    if (rc != CURLE_OK) {
        if (err_out) {
            *err_out = g_strdup_printf("Network error: %s", curl_easy_strerror(rc));
        }
        return false;
    }
    if (status < 200 || status >= 300) {
        if (err_out) {
            *err_out = g_strdup_printf("HTTP %ld checking updates", status);
        }
        return false;
    }
    *body_out = g_string_free(g_steal_pointer(&buf), false);
    return true;
}

static const char *jstr_opt(JsonObject *obj, const char *key) {
    if (!obj || !json_object_has_member(obj, key) || json_object_get_null_member(obj, key)) {
        return NULL;
    }
    JsonNode *n = json_object_get_member(obj, key);
    return (n && JSON_NODE_HOLDS_VALUE(n) && json_node_get_value_type(n) == G_TYPE_STRING)
               ? json_node_get_string(n)
               : NULL;
}

bool updater_check_sync(UpdateStatus *out, char **err_out) {
    if (!out) {
        return false;
    }
    update_status_clear(out);
    out->current_version = g_strdup(COLOSSEUM_VERSION);

    const char *env_url = g_getenv("COLOSSEUM_UPDATE_URL");
    const char *url = (env_url && *env_url) ? env_url : COLOSSEUM_RELEASES_API;

    g_autofree char *raw = NULL;
    g_autofree char *herr = NULL;
    if (!http_get_string(url, 10, &raw, &herr)) {
        out->state = UPDATE_ERROR;
        out->message = g_strdup(herr ? herr : "Update check failed");
        if (err_out) {
            *err_out = g_strdup(out->message);
        }
        return false;
    }

    g_autoptr(JsonParser) parser = json_parser_new();
    g_autoptr(GError) gerr = NULL;
    if (!json_parser_load_from_data(parser, raw, -1, &gerr)) {
        out->state = UPDATE_ERROR;
        out->message =
            g_strdup_printf("Invalid release metadata: %s", gerr ? gerr->message : "parse error");
        if (err_out) {
            *err_out = g_strdup(out->message);
        }
        return false;
    }
    JsonNode *root = json_parser_get_root(parser);
    if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
        out->state = UPDATE_ERROR;
        out->message = g_strdup("Unexpected release response");
        if (err_out) {
            *err_out = g_strdup(out->message);
        }
        return false;
    }
    JsonObject *obj = json_node_get_object(root);
    const char *tag = jstr_opt(obj, "tag_name");
    if (!tag || !*tag) {
        out->state = UPDATE_ERROR;
        out->message = g_strdup("Release metadata missing tag_name");
        if (err_out) {
            *err_out = g_strdup(out->message);
        }
        return false;
    }

    out->tag_name = g_strdup(tag);
    out->latest_version = g_strdup((*tag == 'v' || *tag == 'V') ? tag + 1 : tag);
    out->release_notes = g_strdup(jstr_opt(obj, "body") ? jstr_opt(obj, "body") : "");
    out->release_url = g_strdup(jstr_opt(obj, "html_url")
                                    ? jstr_opt(obj, "html_url")
                                    : "https://github.com/pka-human/Colosseum/releases");

    const char *target = updater_platform_target();
#ifdef _WIN32
    g_autofree char *want_suffix = g_strdup_printf("-%s.zip", target);
#else
    g_autofree char *want_suffix = g_strdup_printf("-%s.tar.gz", target);
#endif

    if (json_object_has_member(obj, "assets") && !json_object_get_null_member(obj, "assets")) {
        JsonArray *assets = json_object_get_array_member(obj, "assets");
        guint len = assets ? json_array_get_length(assets) : 0;
        for (guint i = 0; i < len; i++) {
            JsonObject *a = json_array_get_object_element(assets, i);
            const char *aname = jstr_opt(a, "name");
            const char *aurl = jstr_opt(a, "browser_download_url");
            if (!aname || !aurl) {
                continue;
            }
            if (g_str_equal(aname, "SHA256SUMS.txt")) {
                g_free(out->checksums_url);
                out->checksums_url = g_strdup(aurl);
            } else if (g_str_has_suffix(aname, want_suffix) && valid_asset_filename(aname)) {
                bool is_srv_asset = g_str_has_prefix(aname, "colosseum-server-");
                if ((COLO_ASSET_IS_SERVER && is_srv_asset) ||
                    (!COLO_ASSET_IS_SERVER && !is_srv_asset && g_str_has_prefix(aname, "colosseum-"))) {
                    g_free(out->asset_name);
                    g_free(out->asset_url);
                    out->asset_name = g_strdup(aname);
                    out->asset_url = g_strdup(aurl);
                }
            }
        }
    }

    if (updater_version_is_newer(out->current_version, out->latest_version)) {
        out->state = UPDATE_AVAILABLE;
        out->message = g_strdup_printf("Colosseum v%s is available (current v%s)",
                                       out->latest_version, out->current_version);
    } else {
        out->state = UPDATE_UP_TO_DATE;
        out->message = g_strdup_printf("You are up to date (v%s)", out->current_version);
    }
    return true;
}

typedef struct {
    FILE *fp;
    GChecksum *sha;
    UpdateProgressCb cb;
    void *userdata;
    int last_pct;
    size_t written;
} DownloadCtx;

static size_t file_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    DownloadCtx *ctx = userdata;
    size_t n = size * nmemb;
    if (ctx->written + n > 256u * 1024u * 1024u) {
        return 0;
    }
    ctx->written += n;
    if (ctx->sha && n > 0) {
        g_checksum_update(ctx->sha, (const guchar *)ptr, (gssize)n);
    }
    return fwrite(ptr, 1, n, ctx->fp);
}

static int download_progress_cb(void *userdata, curl_off_t dltotal, curl_off_t dlnow,
                                curl_off_t ultotal, curl_off_t ulnow) {
    (void)ultotal;
    (void)ulnow;
    DownloadCtx *ctx = userdata;
    if (ctx->cb && dltotal > 0) {
        int pct = (int)CLAMP((dlnow * 100) / dltotal, 0, 100);
        if (pct != ctx->last_pct) {
            ctx->last_pct = pct;
            g_autofree char *msg = g_strdup_printf("Downloading update... %d%%", pct);
            ctx->cb(UPDATE_DOWNLOADING, pct, msg, ctx->userdata);
        }
    }
    return 0;
}

static bool download_archive(const char *url, const char *dst_path, UpdateProgressCb cb,
                             void *userdata, char **sha256_out, char **err_out) {
    FILE *fp = g_fopen(dst_path, "wb");
    if (!fp) {
        if (err_out) {
            *err_out = g_strdup_printf("Cannot open %s for writing: %s", dst_path,
                                       g_strerror(errno));
        }
        return false;
    }
    llm_ensure_curl_init();
    CURL *curl = curl_easy_init();
    if (!curl) {
        fclose(fp);
        if (err_out) {
            *err_out = g_strdup("curl init failed");
        }
        return false;
    }
    llm_configure_curl_ssl(curl);
    const char *env_u = g_getenv("COLOSSEUM_UPDATE_URL");
    const char *allow_protos = (env_u && *env_u) ? "http,https" : "https";
    GChecksum *sha = g_checksum_new(G_CHECKSUM_SHA256);
    DownloadCtx ctx = {.fp = fp, .sha = sha, .cb = cb, .userdata = userdata, .last_pct = -1};
    g_autofree char *ua = g_strdup_printf("Colosseum/%s", COLOSSEUM_VERSION);
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, ua);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, allow_protos);
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, allow_protos);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 8L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 300L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, file_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, download_progress_cb);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &ctx);
    CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);
    fclose(fp);

    if (rc != CURLE_OK || status < 200 || status >= 300) {
        g_checksum_free(sha);
        g_unlink(dst_path);
        if (err_out) {
            *err_out = rc != CURLE_OK
                           ? g_strdup_printf("Download failed: %s", curl_easy_strerror(rc))
                           : g_strdup_printf("Download HTTP %ld", status);
        }
        return false;
    }
    if (sha256_out) {
        *sha256_out = g_strdup(g_checksum_get_string(sha));
    }
    g_checksum_free(sha);
    return true;
}

static bool verify_checksum_from_manifest(const char *checksums_url, const char *asset_name,
                                          const char *actual_sha256, char **err_out) {
    if (!checksums_url || !*checksums_url || !asset_name || !*asset_name || !actual_sha256) {
        if (err_out) {
            *err_out = g_strdup("Release is missing SHA256SUMS.txt checksum manifest");
        }
        return false;
    }
    g_autofree char *body = NULL;
    g_autofree char *dl_err = NULL;
    if (!http_get_string(checksums_url, 15, &body, &dl_err) || !body) {
        if (err_out) {
            *err_out = g_strdup_printf("Failed to download SHA256SUMS.txt: %s",
                                       dl_err ? dl_err : "empty response");
        }
        return false;
    }
    g_auto(GStrv) lines = g_strsplit(body, "\n", -1);
    for (char **p = lines; *p; p++) {
        char *ln = g_strstrip(*p);
        if (!*ln) {
            continue;
        }
        char *sp = ln;
        while (*sp && !g_ascii_isspace(*sp)) {
            sp++;
        }
        if (!*sp) {
            continue;
        }
        g_autofree char *hash = g_strndup(ln, (size_t)(sp - ln));
        while (*sp && g_ascii_isspace(*sp)) {
            sp++;
        }
        if (*sp == '*') {
            sp++;
        }
        if (g_str_has_prefix(sp, "./")) {
            sp += 2;
        }
        if (g_str_equal(sp, asset_name)) {
            if (g_ascii_strcasecmp(hash, actual_sha256) != 0) {
                if (err_out) {
                    *err_out = g_strdup_printf("SHA-256 mismatch for %s (expected %s, got %s)",
                                               asset_name, hash, actual_sha256);
                }
                return false;
            }
            return true;
        }
    }
    if (err_out) {
        *err_out = g_strdup_printf("No SHA-256 entry found for %s in SHA256SUMS.txt", asset_name);
    }
    return false;
}

static char *find_extracted_binary_root(const char *stage_dir, const char *bin_name, int depth) {
    if (depth > 4) {
        return NULL;
    }
    g_autofree char *direct = g_build_filename(stage_dir, bin_name, NULL);
    if (g_file_test(direct, G_FILE_TEST_IS_REGULAR)) {
        return g_strdup(stage_dir);
    }
    GDir *d = g_dir_open(stage_dir, 0, NULL);
    if (!d) {
        return NULL;
    }
    const char *name;
    char *found = NULL;
    while ((name = g_dir_read_name(d)) != NULL) {
        g_autofree char *sub = g_build_filename(stage_dir, name, NULL);
        if (g_file_test(sub, G_FILE_TEST_IS_DIR)) {
            found = find_extracted_binary_root(sub, bin_name, depth + 1);
            if (found) {
                break;
            }
        }
    }
    g_dir_close(d);
    return found;
}

// Release manifest helpers: share/colosseum/manifest.txt lists every file shipped by the
// distribution (relative to the install root, forward slashes). On update, files that were in
// the old manifest but are absent from the new one are deleted from managed directories so
// removed/renamed assets do not linger forever.
static GHashTable *manifest_read_set(const char *manifest_path) {
    g_autofree char *data = NULL;
    if (!manifest_path || !*manifest_path || !g_file_get_contents(manifest_path, &data, NULL, NULL)) {
        return NULL;
    }
    GHashTable *set = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    g_auto(GStrv) lines = g_strsplit(data, "\n", -1);
    for (char **p = lines; *p; p++) {
        char *ln = g_strstrip(*p);
        if (!*ln || ln[0] == '#') {
            continue;
        }
        while (g_str_has_prefix(ln, "./")) {
            ln += 2;
        }
        for (char *q = ln; *q; q++) {
            if (*q == '\\') {
                *q = '/';
            }
        }
        if (ln[0] == '/' || strstr(ln, "..") || g_str_equal(ln, "share/colosseum/manifest.txt")) {
            continue;
        }
        g_hash_table_add(set, g_strdup(ln));
    }
    return set;
}

static bool manifest_path_is_managed(const char *rel) {
    if (!rel || !*rel) {
        return false;
    }
    if (g_str_has_prefix(rel, "bin/") || g_str_has_prefix(rel, "lib/") ||
        g_str_has_prefix(rel, "share/colosseum/web/")) {
        return true;
    }
    static const char *const extras[] = {"colo",        "colo.exe",    "colo-server",
                                         "colo-server.exe", "colo.cmd", "colo-web.cmd",
                                         "install.ps1",  "uninstall.ps1", "README.md",
                                         "LICENSE"};
    for (size_t i = 0; i < G_N_ELEMENTS(extras); i++) {
        if (g_str_equal(rel, extras[i])) {
            return true;
        }
    }
    return false;
}

static void manifest_prune_empty_parents(const char *dst_root, const char *file_path) {
    g_autofree char *dir = g_path_get_dirname(file_path);
    size_t root_len = strlen(dst_root);
    while (strlen(dir) > root_len && g_str_has_prefix(dir, dst_root)) {
        g_autofree char *rel = g_strdup(dir + root_len);
        for (char *q = rel; *q; q++) {
            if (*q == '\\') {
                *q = '/';
            }
        }
        char *r = rel;
        while (*r == '/') {
            r++;
        }
        if (!g_str_has_prefix(r, "share/colosseum") && !g_str_has_prefix(r, "bin") &&
            !g_str_has_prefix(r, "lib")) {
            break;
        }
        if (g_rmdir(dir) != 0) {
            break;
        }
        g_autofree char *parent = g_path_get_dirname(dir);
        g_free(dir);
        dir = g_steal_pointer(&parent);
    }
}

static void manifest_prune_stale(const char *dst_root, GHashTable *old_set,
                                 GHashTable *new_set, const char *backup_dir) {
    if (!dst_root || !*dst_root || !old_set || !new_set) {
        return;
    }
    GHashTableIter it;
    gpointer key;
    g_hash_table_iter_init(&it, old_set);
    while (g_hash_table_iter_next(&it, &key, NULL)) {
        const char *rel = key;
        if (new_set && g_hash_table_contains(new_set, rel)) {
            continue;
        }
        if (!manifest_path_is_managed(rel)) {
            continue;
        }
        g_autofree char *full = g_build_filename(dst_root, rel, NULL);
        if (g_file_test(full, G_FILE_TEST_IS_REGULAR) || g_file_test(full, G_FILE_TEST_IS_SYMLINK)) {
            if (g_unlink(full) != 0) {
#ifdef _WIN32
                g_autofree gunichar2 *wfull = g_utf8_to_utf16(full, -1, NULL, NULL, NULL);
                if (wfull) {
                    bool moved = false;
                    if (backup_dir && *backup_dir) {
                        g_autofree char *base = g_path_get_basename(full);
                        g_autofree char *bak = g_build_filename(backup_dir, base, NULL);
                        g_autofree gunichar2 *wbak = g_utf8_to_utf16(bak, -1, NULL, NULL, NULL);
                        if (wbak && MoveFileExW((const wchar_t *)wfull, (const wchar_t *)wbak,
                                                MOVEFILE_REPLACE_EXISTING)) {
                            moved = true;
                        }
                    }
                    if (!moved) {
                        MoveFileExW((const wchar_t *)wfull, NULL, MOVEFILE_DELAY_UNTIL_REBOOT);
                    }
                }
#endif
            }
        }
        manifest_prune_empty_parents(dst_root, full);
    }
    (void)backup_dir;
}

#ifndef _WIN32
static bool copy_file_atomic_unix(const char *src, const char *dst, mode_t mode, char **err_out) {
    g_autofree char *data = NULL;
    gsize len = 0;
    g_autoptr(GError) gerr = NULL;
    if (!g_file_get_contents(src, &data, &len, &gerr)) {
        if (err_out) {
            *err_out = g_strdup(gerr ? gerr->message : "Read failed");
        }
        return false;
    }
    g_autofree char *tmp = g_strdup_printf("%s.colo-new.%d", dst, (int)getpid());
    if (!g_file_set_contents(tmp, data, (gssize)len, &gerr)) {
        g_unlink(tmp);
        if (err_out) {
            *err_out = g_strdup(gerr ? gerr->message : "Write failed");
        }
        return false;
    }
    chmod(tmp, mode & 0777);
    if (rename(tmp, dst) != 0) {
        g_unlink(tmp);
        if (err_out) {
            *err_out = g_strdup_printf("Failed to replace %s: %s", dst, g_strerror(errno));
        }
        return false;
    }
    return true;
}

static bool copy_tree_atomic_unix(const char *src_dir, const char *dst_dir, char **err_out) {
    if (g_mkdir_with_parents(dst_dir, 0755) != 0) {
        if (err_out) {
            *err_out = g_strdup_printf("Cannot create directory %s: %s", dst_dir,
                                       g_strerror(errno));
        }
        return false;
    }
    GDir *d = g_dir_open(src_dir, 0, NULL);
    if (!d) {
        if (err_out) {
            *err_out = g_strdup_printf("Cannot read %s: %s", src_dir, g_strerror(errno));
        }
        return false;
    }
    const char *name;
    bool ok = true;
    g_autofree char *deferred_bin_src = NULL;
    g_autofree char *deferred_bin_dst = NULL;
    mode_t deferred_bin_mode = 0755;
    while (ok && (name = g_dir_read_name(d)) != NULL) {
        g_autofree char *src = g_build_filename(src_dir, name, NULL);
        g_autofree char *dst = g_build_filename(dst_dir, name, NULL);
        struct stat st;
        if (lstat(src, &st) != 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            ok = copy_tree_atomic_unix(src, dst, err_out);
            continue;
        }
        if (S_ISLNK(st.st_mode)) {
            char target[PATH_MAX];
            ssize_t tlen = readlink(src, target, sizeof target - 1);
            if (tlen < 0) {
                if (err_out) {
                    *err_out = g_strdup_printf("Cannot read symlink %s: %s", src, g_strerror(errno));
                }
                ok = false;
                break;
            }
            target[tlen] = '\0';
            if (target[0] == '/' || strstr(target, "..")) {
                if (err_out) {
                    *err_out = g_strdup_printf("Refusing unsafe symlink target in update: %s -> %s",
                                               src, target);
                }
                ok = false;
                break;
            }
            g_autofree char *tmp = g_strdup_printf("%s.colo-new.%d", dst, (int)getpid());
            g_unlink(tmp);
            if (symlink(target, tmp) != 0) {
                if (err_out) {
                    *err_out = g_strdup_printf("Cannot create symlink %s: %s", tmp,
                                               g_strerror(errno));
                }
                ok = false;
                break;
            }
            if (rename(tmp, dst) != 0) {
                g_unlink(tmp);
                if (err_out) {
                    *err_out = g_strdup_printf("Failed to replace symlink %s: %s", dst,
                                               g_strerror(errno));
                }
                ok = false;
                break;
            }
            continue;
        }
        if (!S_ISREG(st.st_mode)) {
            continue;
        }
        // Defer replacing the main executable until all libraries and companion files are in place.
        if (g_str_equal(name, COLO_BIN_NAME)) {
            g_free(deferred_bin_src);
            g_free(deferred_bin_dst);
            deferred_bin_src = g_steal_pointer(&src);
            deferred_bin_dst = g_steal_pointer(&dst);
            deferred_bin_mode = st.st_mode;
            continue;
        }
        ok = copy_file_atomic_unix(src, dst, st.st_mode, err_out);
    }
    g_dir_close(d);
    if (ok && deferred_bin_src && deferred_bin_dst) {
        ok = copy_file_atomic_unix(deferred_bin_src, deferred_bin_dst, deferred_bin_mode, err_out);
    }
    return ok;
}
#endif

static bool validate_archive_entries(const char *archive_path, char **err_out) {
    g_autofree char *out = NULL;
    int status = 0;
#ifdef _WIN32
    char *argv[] = {(char *)"tar.exe", (char *)"-tf", (char *)archive_path, NULL};
    if (!g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, &out, NULL, &status,
                      NULL) ||
        status != 0 || !out) {
        g_clear_pointer(&out, g_free);
        // Fallback: validate ZIP entries via PowerShell .NET ZipFile before Expand-Archive.
        g_auto(GStrv) envp = g_get_environ();
        envp = g_environ_setenv(envp, "COLO_ARC", archive_path, TRUE);
        char *ps_argv[] = {
            (char *)"powershell.exe",
            (char *)"-NoProfile",
            (char *)"-NonInteractive",
            (char *)"-Command",
            (char *)"Add-Type -AssemblyName System.IO.Compression.FileSystem; "
                    "$z=[System.IO.Compression.ZipFile]::OpenRead($env:COLO_ARC); "
                    "try { $z.Entries | ForEach-Object { $_.FullName } } finally { $z.Dispose() }",
            NULL,
        };
        if (!g_spawn_sync(NULL, ps_argv, envp, G_SPAWN_SEARCH_PATH, NULL, NULL, &out, NULL,
                          &status, NULL) ||
            status != 0 || !out) {
            if (err_out) {
                *err_out = g_strdup("Failed to inspect update archive entries safely");
            }
            return false;
        }
    }
#else
    char *argv[] = {(char *)"tar", (char *)"-tzvf", (char *)archive_path, NULL};
    if (!g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, &out, NULL, &status,
                      NULL) ||
        status != 0 || !out) {
        if (err_out) {
            *err_out = g_strdup("Failed to inspect update archive entries safely");
        }
        return false;
    }
#endif
    g_auto(GStrv) lines = g_strsplit(out, "\n", -1);
    for (char **p = lines; *p; p++) {
        char *ln = g_strstrip(*p);
        if (!*ln) {
            continue;
        }
#ifndef _WIN32
        // Check symlink/hardlink targets in `tar -tzvf` output ("l..." lines with " -> target").
        if (ln[0] == 'l' || ln[0] == 'h') {
            const char *arrow = strstr(ln, " -> ");
            if (arrow) {
                const char *target = arrow + 4;
                while (*target == ' ' || *target == '\t') {
                    target++;
                }
                if (target[0] == '/' || target[0] == '\\' ||
                    (g_ascii_isalpha((guchar)target[0]) && target[1] == ':')) {
                    if (err_out) {
                        *err_out = g_strdup_printf(
                            "Refusing archive with absolute link target: %s", target);
                    }
                    return false;
                }
                g_auto(GStrv) tsegs = g_strsplit_set(target, "/\\", -1);
                for (int i = 0; tsegs[i]; i++) {
                    if (g_str_equal(tsegs[i], "..")) {
                        if (err_out) {
                            *err_out = g_strdup_printf(
                                "Refusing archive with traversing link target: %s", target);
                        }
                        return false;
                    }
                }
            }
        }
        // Extract entry path (last whitespace-separated token before " -> " if present).
        g_autofree char *copy = g_strdup(ln);
        char *arrow = strstr(copy, " -> ");
        if (arrow) {
            *arrow = '\0';
        }
        char *sp = strrchr(copy, ' ');
        char *entry = sp ? (sp + 1) : copy;
        ln = g_strstrip(entry);
        if (!*ln) {
            continue;
        }
#endif
        if (ln[0] == '/' || ln[0] == '\\' ||
            (g_ascii_isalpha((guchar)ln[0]) && ln[1] == ':')) {
            if (err_out) {
                *err_out = g_strdup_printf("Refusing archive with absolute path: %s", ln);
            }
            return false;
        }
        g_auto(GStrv) segs = g_strsplit_set(ln, "/\\", -1);
        for (int i = 0; segs[i]; i++) {
            if (g_str_equal(segs[i], "..")) {
                if (err_out) {
                    *err_out = g_strdup_printf("Refusing archive with path traversal: %s", ln);
                }
                return false;
            }
        }
    }
    return true;
}

static bool extract_archive(const char *archive_path, const char *extract_dir, char **err_out) {
    if (!validate_archive_entries(archive_path, err_out)) {
        return false;
    }
    if (g_mkdir_with_parents(extract_dir, 0700) != 0) {
        if (err_out) {
            *err_out = g_strdup("Cannot create staging directory");
        }
        return false;
    }
    int status = 0;
    g_autofree char *stderr_s = NULL;
    g_autoptr(GError) gerr = NULL;
#ifdef _WIN32
    char *tar_argv[] = {(char *)"tar.exe", (char *)"-xf", (char *)archive_path, (char *)"-C",
                        (char *)extract_dir, NULL};
    bool ok = g_spawn_sync(NULL, tar_argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, &stderr_s,
                           &status, &gerr);
    if (!ok || status != 0) {
        g_clear_error(&gerr);
        g_clear_pointer(&stderr_s, g_free);
        char **ps_env = g_get_environ();
        ps_env = g_environ_setenv(ps_env, "COLO_ARC", archive_path, TRUE);
        ps_env = g_environ_setenv(ps_env, "COLO_DST", extract_dir, TRUE);
        char *ps_argv[] = {(char *)"powershell.exe", (char *)"-NoProfile", (char *)"-Command",
                           (char *)"Expand-Archive -LiteralPath $env:COLO_ARC -DestinationPath $env:COLO_DST -Force",
                           NULL};
        ok = g_spawn_sync(NULL, ps_argv, ps_env, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, &stderr_s,
                          &status, &gerr);
        g_strfreev(ps_env);
    }
#else
    char *tar_argv[] = {(char *)"tar", (char *)"-xzf", (char *)archive_path, (char *)"-C",
                        (char *)extract_dir, NULL};
    bool ok = g_spawn_sync(NULL, tar_argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, &stderr_s,
                           &status, &gerr);
#endif
    if (!ok || status != 0) {
        if (err_out) {
            *err_out = g_strdup_printf("Archive extraction failed: %s",
                                       (stderr_s && *stderr_s)
                                           ? stderr_s
                                           : (gerr ? gerr->message : "tar error"));
        }
        return false;
    }
    return true;
}

bool updater_prepare_sync(const UpdateStatus *info, UpdateProgressCb cb, void *userdata,
                          char **stage_dir_out, char **err_out) {
    if (!info || !info->asset_url || !*info->asset_url) {
        if (err_out) {
            *err_out = g_strdup_printf("No prebuilt release asset found for platform '%s'",
                                       updater_platform_target());
        }
        return false;
    }

    g_autofree char *self_exe = updater_resolve_self_exe();
    if (!self_exe || !*self_exe) {
        if (err_out) {
            *err_out = g_strdup("Cannot determine current executable path");
        }
        return false;
    }
    g_autofree char *exe_dir = g_path_get_dirname(self_exe);
    if (g_access(exe_dir, W_OK) != 0) {
        if (err_out) {
            *err_out = g_strdup_printf("Install directory '%s' is not writable", exe_dir);
        }
        return false;
    }

    if (!info->asset_name || !valid_asset_filename(info->asset_name)) {
        if (err_out) {
            *err_out = g_strdup("Invalid release asset filename");
        }
        return false;
    }
    g_autofree char *work_dir = g_dir_make_tmp("colosseum-update-XXXXXX", NULL);
    if (!work_dir) {
        if (err_out) {
            *err_out = g_strdup("Cannot create temporary update directory");
        }
        return false;
    }
    g_autofree char *archive_path = g_build_filename(work_dir, info->asset_name, NULL);
    g_autofree char *extract_dir = g_build_filename(work_dir, "stage", NULL);

    if (cb) {
        cb(UPDATE_DOWNLOADING, 0, "Downloading release archive...", userdata);
    }
    g_autofree char *actual_sha = NULL;
    if (!download_archive(info->asset_url, archive_path, cb, userdata, &actual_sha, err_out)) {
        rm_tree_local(work_dir);
        return false;
    }

    if (cb) {
        cb(UPDATE_VERIFYING, 100, "Verifying SHA-256 checksum...", userdata);
    }
    if (!verify_checksum_from_manifest(info->checksums_url, info->asset_name, actual_sha,
                                       err_out)) {
        rm_tree_local(work_dir);
        return false;
    }

    if (cb) {
        cb(UPDATE_INSTALLING, 100, "Extracting update...", userdata);
    }
    if (!extract_archive(archive_path, extract_dir, err_out)) {
        rm_tree_local(work_dir);
        return false;
    }
    g_unlink(archive_path);

#ifdef _WIN32
    g_autofree char *bin_root = find_extracted_binary_root(extract_dir, COLO_BIN_NAME, 0);
    if (!bin_root) {
        if (err_out) {
            *err_out = g_strdup("Extracted update archive is missing " COLO_BIN_NAME);
        }
        rm_tree_local(work_dir);
        return false;
    }
    if (stage_dir_out) {
        *stage_dir_out = g_strdup(work_dir);
    }
    if (cb) {
        cb(UPDATE_RESTARTING, 100, "Update staged - restarting Colosseum...", userdata);
    }
    return true;
#else
    g_autofree char *bin_root = find_extracted_binary_root(extract_dir, COLO_BIN_NAME, 0);
    if (!bin_root) {
        if (err_out) {
            *err_out = g_strdup("Extracted update archive is missing " COLO_BIN_NAME " binary");
        }
        rm_tree_local(work_dir);
        return false;
    }
#ifdef __APPLE__
    char *xargv[] = {(char *)"xattr", (char *)"-dr", (char *)"com.apple.quarantine", bin_root,
                     NULL};
    g_spawn_sync(NULL, xargv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
#endif
    if (cb) {
        cb(UPDATE_INSTALLING, 100, "Installing updated binary...", userdata);
    }
    g_autofree char *old_manifest =
        g_build_filename(exe_dir, "share", "colosseum", "manifest.txt", NULL);
    g_autoptr(GHashTable) old_manifest_set = manifest_read_set(old_manifest);
    if (!copy_tree_atomic_unix(bin_root, exe_dir, err_out)) {
        rm_tree_local(work_dir);
        return false;
    }
    g_autofree char *new_manifest =
        g_build_filename(bin_root, "share", "colosseum", "manifest.txt", NULL);
    g_autoptr(GHashTable) new_manifest_set = manifest_read_set(new_manifest);
    if (old_manifest_set && new_manifest_set) {
        manifest_prune_stale(exe_dir, old_manifest_set, new_manifest_set, NULL);
    }
    g_autofree char *new_colo = g_build_filename(exe_dir, COLO_BIN_NAME, NULL);
    chmod(new_colo, 0755);
    if (stage_dir_out) {
        *stage_dir_out = g_strdup(work_dir);
    }
    if (cb) {
        cb(UPDATE_RESTARTING, 100, "Update installed - restarting Colosseum...", userdata);
    }
    return true;
#endif
}

static GPtrArray *build_restart_args(const char *self_exe, bool strip_open) {
    GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
    g_ptr_array_add(out, g_strdup(self_exe));
    g_mutex_lock(&g_upd_lock);
    for (int i = 1; i < g_saved_argc; i++) {
        const char *a = g_saved_argv[i];
        if (!a) {
            continue;
        }
        if (strip_open) {
            if (i == 1 && g_str_equal(a, "web")) {
                g_ptr_array_add(out, g_strdup("serve"));
                continue;
            }
            if (g_str_equal(a, "--open")) {
                continue;
            }
        }
        g_ptr_array_add(out, g_strdup(a));
    }
    g_mutex_unlock(&g_upd_lock);
    return out;
}

#ifdef _WIN32
static void win_quote_arg(GString *out, const char *arg) {
    if (out->len > 0) {
        g_string_append_c(out, ' ');
    }
    bool need_q = !arg || !*arg || strpbrk(arg, " \t\n\v\"") != NULL;
    if (!need_q) {
        g_string_append(out, arg);
        return;
    }
    g_string_append_c(out, '"');
    for (const char *p = arg ? arg : ""; *p; p++) {
        int bs = 0;
        while (*p == '\\') {
            bs++;
            p++;
        }
        if (*p == '\0') {
            for (int i = 0; i < bs * 2; i++) {
                g_string_append_c(out, '\\');
            }
            break;
        }
        if (*p == '"') {
            for (int i = 0; i < bs * 2 + 1; i++) {
                g_string_append_c(out, '\\');
            }
            g_string_append_c(out, '"');
        } else {
            for (int i = 0; i < bs; i++) {
                g_string_append_c(out, '\\');
            }
            g_string_append_c(out, *p);
        }
    }
    g_string_append_c(out, '"');
}

static void win_delete_dir_recursive_w(const wchar_t *dir) {
    if (!dir || !*dir) {
        return;
    }
    size_t dlen = wcslen(dir);
    g_autofree wchar_t *pat = g_new(wchar_t, dlen + 3);
    swprintf(pat, dlen + 3, L"%ls\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW(pat, &fd);
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
                continue;
            }
            size_t clen = dlen + 1 + wcslen(fd.cFileName) + 1;
            g_autofree wchar_t *child = g_new(wchar_t, clen);
            swprintf(child, clen, L"%ls\\%ls", dir, fd.cFileName);
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                win_delete_dir_recursive_w(child);
            } else {
                SetFileAttributesW(child, FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child);
            }
        } while (FindNextFileW(hf, &fd));
        FindClose(hf);
    }
    SetFileAttributesW(dir, FILE_ATTRIBUTE_NORMAL);
    RemoveDirectoryW(dir);
}

static bool win_copy_tree_files(const char *src_dir, const char *dst_dir) {
    GDir *d = g_dir_open(src_dir, 0, NULL);
    if (!d) {
        return false;
    }
    bool ok = true;
    const char *name;
    while (ok && (name = g_dir_read_name(d)) != NULL) {
        g_autofree char *sp = g_build_filename(src_dir, name, NULL);
        g_autofree char *dp = g_build_filename(dst_dir, name, NULL);
        if (g_file_test(sp, G_FILE_TEST_IS_DIR)) {
            g_autofree gunichar2 *wdp = g_utf8_to_utf16(dp, -1, NULL, NULL, NULL);
            if (wdp) {
                CreateDirectoryW((const wchar_t *)wdp, NULL);
            }
            ok = win_copy_tree_files(sp, dp);
            continue;
        }
        g_autofree gunichar2 *wsp = g_utf8_to_utf16(sp, -1, NULL, NULL, NULL);
        g_autofree gunichar2 *wdp = g_utf8_to_utf16(dp, -1, NULL, NULL, NULL);
        if (!wsp || !wdp || !CopyFileW((const wchar_t *)wsp, (const wchar_t *)wdp, FALSE)) {
            ok = false;
        }
    }
    g_dir_close(d);
    return ok;
}

void updater_cleanup_old_binaries(void) {
    g_autofree char *self_exe = updater_self_exe_path();
    if (!self_exe || !*self_exe) {
        return;
    }
    g_autofree char *exe_dir = g_path_get_dirname(self_exe);
    if (!exe_dir || !*exe_dir) {
        return;
    }
    GDir *d = g_dir_open(exe_dir, 0, NULL);
    if (!d) {
        return;
    }
    const char *name;
    while ((name = g_dir_read_name(d)) != NULL) {
        if (!g_str_has_prefix(name, ".update-old-")) {
            continue;
        }
        g_autofree char *full = g_build_filename(exe_dir, name, NULL);
        g_autofree gunichar2 *wfull = g_utf8_to_utf16(full, -1, NULL, NULL, NULL);
        if (wfull) {
            win_delete_dir_recursive_w((const wchar_t *)wfull);
        }
    }
    g_dir_close(d);
}

static bool win_exe_is_inside_dir(const char *exe_path, const char *install_dir) {
    if (!exe_path || !*exe_path || !install_dir || !*install_dir) {
        return false;
    }
    g_autofree char *ne = g_strdup(exe_path);
    g_autofree char *ni = g_strdup(install_dir);
    for (char *p = ne; *p; p++) {
        if (*p == '\\') *p = '/';
    }
    for (char *p = ni; *p; p++) {
        if (*p == '\\') *p = '/';
    }
    size_t ilen = strlen(ni);
    while (ilen > 1 && ni[ilen - 1] == '/') {
        ni[--ilen] = '\0';
    }
    if (g_ascii_strncasecmp(ne, ni, ilen) != 0) {
        return false;
    }
    return ne[ilen] == '/' || ne[ilen] == '\0';
}

static void win_update_uninstall_registry(const char *self_exe) {
    HKEY hk = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Colosseum", 0,
                      KEY_QUERY_VALUE | KEY_SET_VALUE, &hk) != ERROR_SUCCESS) {
        return;
    }
    // Only update DisplayVersion/DisplayName when updating the registered install itself,
    // never when updating a separate portable copy unpacked elsewhere.
    wchar_t wloc[32768];
    DWORD wloc_sz = sizeof wloc;
    DWORD wtype = 0;
    if (RegQueryValueExW(hk, L"InstallLocation", NULL, &wtype, (LPBYTE)wloc, &wloc_sz) !=
            ERROR_SUCCESS ||
        (wtype != REG_SZ && wtype != REG_EXPAND_SZ) || wloc[0] == L'\0') {
        RegCloseKey(hk);
        return;
    }
    wloc[G_N_ELEMENTS(wloc) - 1] = L'\0';
    g_autofree char *loc = g_utf16_to_utf8((const gunichar2 *)wloc, -1, NULL, NULL, NULL);
    if (!loc || !win_exe_is_inside_dir(self_exe, loc)) {
        RegCloseKey(hk);
        return;
    }
    char *argv[] = {(char *)self_exe, (char *)"--version", NULL};
    g_autofree char *out = NULL;
    int status = 0;
    if (g_spawn_sync(NULL, argv, NULL, G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &out, NULL, &status,
                     NULL) &&
        status == 0 && out) {
        g_autoptr(GRegex) re = g_regex_new("([0-9]+\\.[0-9]+\\.[0-9]+)", 0, 0, NULL);
        g_autoptr(GMatchInfo) mi = NULL;
        if (re && g_regex_match(re, out, 0, &mi)) {
            g_autofree char *nv = g_match_info_fetch(mi, 1);
            if (nv && *nv) {
                g_autofree char *dname = g_strdup_printf("Colosseum %s", nv);
                g_autofree gunichar2 *wnv = g_utf8_to_utf16(nv, -1, NULL, NULL, NULL);
                g_autofree gunichar2 *wname = g_utf8_to_utf16(dname, -1, NULL, NULL, NULL);
                if (wnv) {
                    RegSetValueExW(hk, L"DisplayVersion", 0, REG_SZ, (const BYTE *)wnv,
                                   (DWORD)((wcslen((const wchar_t *)wnv) + 1) * sizeof(wchar_t)));
                }
                if (wname) {
                    RegSetValueExW(hk, L"DisplayName", 0, REG_SZ, (const BYTE *)wname,
                                   (DWORD)((wcslen((const wchar_t *)wname) + 1) * sizeof(wchar_t)));
                }
            }
        }
    }
    RegCloseKey(hk);
}

static bool win_swap_in_update(const char *src_bin, const char *dst_bin, char **backup_dir_out,
                               char **err_out) {
    g_autofree char *backup_dir =
        g_strdup_printf("%s%c.update-old-%lu", dst_bin, G_DIR_SEPARATOR,
                        (unsigned long)GetCurrentProcessId());
    g_autofree gunichar2 *wbackup = g_utf8_to_utf16(backup_dir, -1, NULL, NULL, NULL);
    if (!wbackup) {
        if (err_out) *err_out = g_strdup("Invalid backup directory path");
        return false;
    }
    win_delete_dir_recursive_w((const wchar_t *)wbackup);
    if (!CreateDirectoryW((const wchar_t *)wbackup, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) {
        if (err_out) {
            *err_out = g_strdup_printf("Cannot create update backup dir (Win32 error %lu)",
                                       (unsigned long)GetLastError());
        }
        return false;
    }

    GDir *d = g_dir_open(src_bin, 0, NULL);
    if (!d) {
        if (err_out) *err_out = g_strdup("Cannot read staged update directory");
        return false;
    }
    g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
    const char *nm;
    while ((nm = g_dir_read_name(d)) != NULL) {
        g_autofree char *sp = g_build_filename(src_bin, nm, NULL);
        if (g_file_test(sp, G_FILE_TEST_IS_REGULAR)) {
            g_ptr_array_add(names, g_strdup(nm));
        }
    }
    g_dir_close(d);

    g_autoptr(GPtrArray) moved = g_ptr_array_new_with_free_func(g_free);
    g_autoptr(GPtrArray) copied = g_ptr_array_new_with_free_func(g_free);
    bool ok = true;
    DWORD last_err = 0;

    // Step 1: Move existing files (including running colo.exe and loaded DLLs) into .update-old-<pid>/.
    // NTFS permits renaming running executables and loaded DLLs on the same volume.
    for (guint i = 0; i < names->len && ok; i++) {
        const char *f = names->pdata[i];
        g_autofree char *dst = g_build_filename(dst_bin, f, NULL);
        if (!g_file_test(dst, G_FILE_TEST_EXISTS)) {
            continue;
        }
        g_autofree char *bak = g_build_filename(backup_dir, f, NULL);
        g_autofree gunichar2 *wdst = g_utf8_to_utf16(dst, -1, NULL, NULL, NULL);
        g_autofree gunichar2 *wbak = g_utf8_to_utf16(bak, -1, NULL, NULL, NULL);
        if (!wdst || !wbak ||
            !MoveFileExW((const wchar_t *)wdst, (const wchar_t *)wbak, MOVEFILE_REPLACE_EXISTING)) {
            last_err = GetLastError();
            ok = false;
            break;
        }
        g_ptr_array_add(moved, g_strdup(f));
    }

    // Step 2: Copy new release files into place.
    for (guint i = 0; i < names->len && ok; i++) {
        const char *f = names->pdata[i];
        g_autofree char *src = g_build_filename(src_bin, f, NULL);
        g_autofree char *dst = g_build_filename(dst_bin, f, NULL);
        g_autofree gunichar2 *wsrc = g_utf8_to_utf16(src, -1, NULL, NULL, NULL);
        g_autofree gunichar2 *wdst = g_utf8_to_utf16(dst, -1, NULL, NULL, NULL);
        if (!wsrc || !wdst || !CopyFileW((const wchar_t *)wsrc, (const wchar_t *)wdst, FALSE)) {
            last_err = GetLastError();
            ok = false;
            break;
        }
        g_ptr_array_add(copied, g_strdup(f));
    }

    if (!ok) {
        // Roll back newly copied files and restore original binaries.
        for (guint i = 0; i < copied->len; i++) {
            g_autofree char *dst = g_build_filename(dst_bin, copied->pdata[i], NULL);
            g_autofree gunichar2 *wdst = g_utf8_to_utf16(dst, -1, NULL, NULL, NULL);
            if (wdst) DeleteFileW((const wchar_t *)wdst);
        }
        for (guint i = 0; i < moved->len; i++) {
            g_autofree char *bak = g_build_filename(backup_dir, moved->pdata[i], NULL);
            g_autofree char *dst = g_build_filename(dst_bin, moved->pdata[i], NULL);
            g_autofree gunichar2 *wbak = g_utf8_to_utf16(bak, -1, NULL, NULL, NULL);
            g_autofree gunichar2 *wdst = g_utf8_to_utf16(dst, -1, NULL, NULL, NULL);
            if (wbak && wdst) {
                MoveFileExW((const wchar_t *)wbak, (const wchar_t *)wdst, MOVEFILE_REPLACE_EXISTING);
            }
        }
        win_delete_dir_recursive_w((const wchar_t *)wbackup);
        if (err_out) {
            *err_out = g_strdup_printf("Failed to swap updated binaries (Win32 error %lu)",
                                       (unsigned long)last_err);
        }
        return false;
    }

    MoveFileExW((const wchar_t *)wbackup, NULL, MOVEFILE_DELAY_UNTIL_REBOOT);
    if (backup_dir_out) {
        *backup_dir_out = g_steal_pointer(&backup_dir);
    }
    return true;
}
#else
void updater_cleanup_old_binaries(void) {}
#endif

bool updater_execute_restart(const char *stage_dir, bool strip_open, bool is_tui, char **err_out) {
    g_autofree char *self_exe = updater_resolve_self_exe();
    if (!self_exe || !*self_exe) {
        if (err_out) {
            *err_out = g_strdup("Cannot resolve executable path for restart");
        }
        return false;
    }
    g_autoptr(GPtrArray) rargs = build_restart_args(self_exe, strip_open);

#ifdef _WIN32
    if (!stage_dir || !*stage_dir) {
        if (err_out) {
            *err_out = g_strdup("Missing update stage directory");
        }
        return false;
    }
    g_autofree char *exe_dir = g_path_get_dirname(self_exe);
    g_autofree char *extract_dir = g_build_filename(stage_dir, "stage", NULL);
    g_autofree char *src_bin = find_extracted_binary_root(extract_dir, COLO_BIN_NAME, 0);
    if (!src_bin) {
        if (err_out) {
            *err_out = g_strdup("Staged " COLO_BIN_NAME " not found");
        }
        return false;
    }
    g_autofree char *src_parent = g_path_get_dirname(src_bin);
    g_autofree char *exe_base = g_path_get_basename(exe_dir);
    bool standard_bin_layout = g_ascii_strcasecmp(exe_base, "bin") == 0;
    g_autofree char *dst_parent = standard_bin_layout ? g_path_get_dirname(exe_dir) : NULL;

    const char *manifest_root = (standard_bin_layout && dst_parent) ? dst_parent : exe_dir;
    g_autofree char *old_manifest =
        g_build_filename(manifest_root, "share", "colosseum", "manifest.txt", NULL);
    g_autoptr(GHashTable) old_manifest_set = manifest_read_set(old_manifest);

    // Swap binaries in place natively using NTFS rename (no PowerShell handoff race!).
    g_autofree char *backup_dir = NULL;
    if (!win_swap_in_update(src_bin, exe_dir, &backup_dir, err_out)) {
        return false;
    }
    // Extras and share/ live at the distribution root: sibling of bin/ in the standard
    // installed layout, or next to the executable in portable layouts. Detect source and
    // destination layouts independently (a portable install may update from a standard archive).
    g_autofree char *src_bin_base = g_path_get_basename(src_bin);
    bool src_bin_layout = g_ascii_strcasecmp(src_bin_base, "bin") == 0;
    g_autofree char *dst_root =
        (standard_bin_layout && dst_parent) ? g_strdup(dst_parent) : g_strdup(exe_dir);
    g_autofree char *src_root =
        (src_bin_layout && src_parent) ? g_strdup(src_parent) : g_strdup(src_bin);
    static const char *const extras[] = {"colo.cmd",    "colo-web.cmd", "install.ps1",
                                         "uninstall.ps1", "README.md",  "LICENSE"};
    for (size_t i = 0; i < G_N_ELEMENTS(extras); i++) {
        g_autofree char *sp = g_build_filename(src_root, extras[i], NULL);
        if (g_file_test(sp, G_FILE_TEST_IS_REGULAR)) {
            g_autofree char *dp = g_build_filename(dst_root, extras[i], NULL);
            g_autofree gunichar2 *wsp = g_utf8_to_utf16(sp, -1, NULL, NULL, NULL);
            g_autofree gunichar2 *wdp = g_utf8_to_utf16(dp, -1, NULL, NULL, NULL);
            if (wsp && wdp) {
                CopyFileW((const wchar_t *)wsp, (const wchar_t *)wdp, FALSE);
            }
        }
    }
    bool share_ok = true;
    g_autofree char *src_share = g_build_filename(src_root, "share", NULL);
    if (g_file_test(src_share, G_FILE_TEST_IS_DIR)) {
        g_autofree char *dst_share = g_build_filename(dst_root, "share", NULL);
        g_autofree gunichar2 *wdst_share = g_utf8_to_utf16(dst_share, -1, NULL, NULL, NULL);
        if (wdst_share) {
            CreateDirectoryW((const wchar_t *)wdst_share, NULL);
        }
        share_ok = win_copy_tree_files(src_share, dst_share);
    }
    g_autofree char *new_manifest =
        g_build_filename(src_root, "share", "colosseum", "manifest.txt", NULL);
    g_autoptr(GHashTable) new_manifest_set = manifest_read_set(new_manifest);
    if (share_ok && old_manifest_set && new_manifest_set) {
        manifest_prune_stale(manifest_root, old_manifest_set, new_manifest_set, backup_dir);
    }
    win_update_uninstall_registry(self_exe);
    if (stage_dir && *stage_dir) {
        g_autofree gunichar2 *wstage = g_utf8_to_utf16(stage_dir, -1, NULL, NULL, NULL);
        if (wstage) {
            win_delete_dir_recursive_w((const wchar_t *)wstage);
        }
    }

    // Build Win32 command line for the updated executable.
    GString *cmd = g_string_new(NULL);
    for (guint i = 0; i < rargs->len; i++) {
        win_quote_arg(cmd, rargs->pdata[i]);
    }
    g_autofree gunichar2 *wcmd = g_utf8_to_utf16(cmd->str, -1, NULL, NULL, NULL);
    g_string_free(cmd, true);
    g_autofree gunichar2 *wcwd =
        (g_saved_cwd && *g_saved_cwd) ? g_utf8_to_utf16(g_saved_cwd, -1, NULL, NULL, NULL) : NULL;

    // Detect whether we live inside a visible console (PowerShell, CMD, Windows Terminal, ConPTY).
    HWND cw = GetConsoleWindow();
    STARTUPINFOW cur_si = {.cb = sizeof cur_si};
    GetStartupInfoW(&cur_si);
    bool explicit_hide =
        (cur_si.dwFlags & STARTF_USESHOWWINDOW) && (cur_si.wShowWindow == SW_HIDE);
    bool in_wt = (g_getenv("WT_SESSION") != NULL);
    DWORD con_mode = 0;
    HANDLE h_out = GetStdHandle(STD_OUTPUT_HANDLE);
    bool has_con_tty = (h_out != NULL && h_out != INVALID_HANDLE_VALUE &&
                        GetConsoleMode(h_out, &con_mode) != 0);
    bool has_visible_console =
        !explicit_hide && (in_wt || has_con_tty || (cw != NULL && IsWindowVisible(cw)));
    bool inherit_console = is_tui || has_visible_console;

    STARTUPINFOW si = {.cb = sizeof si};
    if (!inherit_console) {
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
    }
    PROCESS_INFORMATION pi = {0};
    DWORD flags = inherit_console ? 0 : (CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP);

    if (inherit_console) {
        // Ignore Ctrl+C in the parent proxy so it passes directly to the updated child process.
        SetConsoleCtrlHandler(NULL, TRUE);
    }
    BOOL ok = CreateProcessW(NULL, (LPWSTR)wcmd, NULL, NULL, inherit_console ? TRUE : FALSE, flags,
                             NULL, (LPCWSTR)wcwd, &si, &pi);
    if (!ok) {
        DWORD le = GetLastError();
        if (inherit_console) {
            SetConsoleCtrlHandler(NULL, FALSE);
        }
        if (err_out) {
            *err_out = g_strdup_printf("Failed to launch updated Colosseum (Win32 error %lu)",
                                       (unsigned long)le);
        }
        return false;
    }
    CloseHandle(pi.hThread);

    if (inherit_console) {
        // Mimic POSIX execv(): block until the updated child exits so PowerShell never gets its
        // prompt back early and two colo instances never overlap in the same console!
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD exit_code = 0;
        GetExitCodeProcess(pi.hProcess, &exit_code);
        CloseHandle(pi.hProcess);
        ExitProcess(exit_code);
    }
    CloseHandle(pi.hProcess);
    return true;
#else
    if (stage_dir && *stage_dir) {
        char *rm_argv[] = {(char *)"rm", (char *)"-rf", (char *)"--", (char *)stage_dir, NULL};
        g_spawn_sync(NULL, rm_argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
    }
    if (!is_tui) {
        fprintf(stderr, "\nApplying Colosseum update and restarting...\n");
        fflush(stderr);
        fflush(stdout);
    }
    g_ptr_array_add(rargs, NULL);
    execv(self_exe, (char **)rargs->pdata);
    if (err_out) {
        *err_out = g_strdup_printf("execv(%s) failed: %s", self_exe, g_strerror(errno));
    }
    return false;
#endif
}
