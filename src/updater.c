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
#define COLOSSEUM_VERSION "1.7.3"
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
        const char *del = " (deleted)";
        size_t dlen = strlen(del);
        if ((size_t)n > dlen && g_str_has_suffix(buf, del)) {
            buf[(size_t)n - dlen] = '\0';
        }
        return g_strdup(buf);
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

static bool http_get_string(const char *url, long timeout_sec, char **body_out, char **err_out) {
    CURL *curl = curl_easy_init();
    if (!curl) {
        if (err_out) {
            *err_out = g_strdup("curl init failed");
        }
        return false;
    }
    llm_configure_curl_ssl(curl);
    g_autoptr(GString) buf = g_string_new(NULL);
    g_autofree char *ua = g_strdup_printf("Colosseum/%s", COLOSSEUM_VERSION);
    struct curl_slist *hdrs = NULL;
    hdrs = curl_slist_append(hdrs, "Accept: application/vnd.github+json");
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, ua);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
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
    return json_object_get_string_member(obj, key);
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
            } else if (g_str_has_suffix(aname, want_suffix)) {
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
} DownloadCtx;

static size_t file_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    DownloadCtx *ctx = userdata;
    size_t n = size * nmemb;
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
            g_autofree char *msg = g_strdup_printf("Downloading update… %d%%", pct);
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
    CURL *curl = curl_easy_init();
    if (!curl) {
        fclose(fp);
        if (err_out) {
            *err_out = g_strdup("curl init failed");
        }
        return false;
    }
    llm_configure_curl_ssl(curl);
    GChecksum *sha = g_checksum_new(G_CHECKSUM_SHA256);
    DownloadCtx ctx = {.fp = fp, .sha = sha, .cb = cb, .userdata = userdata, .last_pct = -1};
    g_autofree char *ua = g_strdup_printf("Colosseum/%s", COLOSSEUM_VERSION);
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, ua);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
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
    if (!checksums_url || !*checksums_url || !asset_name || !actual_sha256) {
        return true;
    }
    g_autofree char *body = NULL;
    if (!http_get_string(checksums_url, 15, &body, NULL) || !body) {
        // Non-fatal if SHA256SUMS.txt is absent; only fail on actual mismatch.
        return true;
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
    return true;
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

#ifndef _WIN32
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
        if (!S_ISREG(st.st_mode)) {
            continue;
        }
        g_autofree char *data = NULL;
        gsize len = 0;
        g_autoptr(GError) gerr = NULL;
        if (!g_file_get_contents(src, &data, &len, &gerr)) {
            if (err_out) {
                *err_out = g_strdup(gerr ? gerr->message : "Read failed");
            }
            ok = false;
            break;
        }
        g_autofree char *tmp = g_strdup_printf("%s.colo-new.%d", dst, (int)getpid());
        if (!g_file_set_contents(tmp, data, (gssize)len, &gerr)) {
            g_unlink(tmp);
            if (err_out) {
                *err_out = g_strdup(gerr ? gerr->message : "Write failed");
            }
            ok = false;
            break;
        }
        chmod(tmp, st.st_mode & 0777);
        if (rename(tmp, dst) != 0) {
            g_unlink(tmp);
            if (err_out) {
                *err_out = g_strdup_printf("Failed to replace %s: %s", dst, g_strerror(errno));
            }
            ok = false;
            break;
        }
    }
    g_dir_close(d);
    return ok;
}
#endif

static bool extract_archive(const char *archive_path, const char *extract_dir, char **err_out) {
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
        g_autofree char *ps_cmd = g_strdup_printf(
            "Expand-Archive -LiteralPath '%s' -DestinationPath '%s' -Force", archive_path,
            extract_dir);
        char *ps_argv[] = {(char *)"powershell.exe", (char *)"-NoProfile", (char *)"-Command",
                           ps_cmd, NULL};
        ok = g_spawn_sync(NULL, ps_argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, &stderr_s,
                          &status, &gerr);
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

    g_autofree char *self_exe = updater_self_exe_path();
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

    g_autofree char *work_dir =
        g_strdup_printf("%s%ccolosseum-update-%d", g_get_tmp_dir(), G_DIR_SEPARATOR, (int)getpid());
    g_mkdir_with_parents(work_dir, 0700);
    g_autofree char *archive_path =
        g_build_filename(work_dir, info->asset_name ? info->asset_name : "update.pkg", NULL);
    g_autofree char *extract_dir = g_build_filename(work_dir, "stage", NULL);

    if (cb) {
        cb(UPDATE_DOWNLOADING, 0, "Downloading release archive…", userdata);
    }
    g_autofree char *actual_sha = NULL;
    if (!download_archive(info->asset_url, archive_path, cb, userdata, &actual_sha, err_out)) {
        return false;
    }

    if (cb) {
        cb(UPDATE_VERIFYING, 100, "Verifying SHA-256 checksum…", userdata);
    }
    if (!verify_checksum_from_manifest(info->checksums_url, info->asset_name, actual_sha,
                                       err_out)) {
        g_unlink(archive_path);
        return false;
    }

    if (cb) {
        cb(UPDATE_INSTALLING, 100, "Extracting update…", userdata);
    }
    if (!extract_archive(archive_path, extract_dir, err_out)) {
        return false;
    }
    g_unlink(archive_path);

#ifdef _WIN32
    g_autofree char *bin_root = find_extracted_binary_root(extract_dir, COLO_BIN_NAME, 0);
    if (!bin_root) {
        if (err_out) {
            *err_out = g_strdup("Extracted update archive is missing " COLO_BIN_NAME);
        }
        return false;
    }
    if (stage_dir_out) {
        *stage_dir_out = g_strdup(work_dir);
    }
    if (cb) {
        cb(UPDATE_RESTARTING, 100, "Update staged — restarting Colosseum…", userdata);
    }
    return true;
#else
    g_autofree char *bin_root = find_extracted_binary_root(extract_dir, COLO_BIN_NAME, 0);
    if (!bin_root) {
        if (err_out) {
            *err_out = g_strdup("Extracted update archive is missing " COLO_BIN_NAME " binary");
        }
        return false;
    }
#ifdef __APPLE__
    char *xargv[] = {(char *)"xattr", (char *)"-dr", (char *)"com.apple.quarantine", bin_root,
                     NULL};
    g_spawn_sync(NULL, xargv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
#endif
    if (cb) {
        cb(UPDATE_INSTALLING, 100, "Installing updated binary…", userdata);
    }
    if (!copy_tree_atomic_unix(bin_root, exe_dir, err_out)) {
        return false;
    }
    g_autofree char *new_colo = g_build_filename(exe_dir, COLO_BIN_NAME, NULL);
    chmod(new_colo, 0755);
    if (stage_dir_out) {
        *stage_dir_out = g_strdup(work_dir);
    }
    if (cb) {
        cb(UPDATE_RESTARTING, 100, "Update installed — restarting Colosseum…", userdata);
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
static char *ps_escape_single(const char *s) {
    GString *out = g_string_new("'");
    for (const char *p = s ? s : ""; *p; p++) {
        if (*p == '\'') {
            g_string_append(out, "''");
        } else {
            g_string_append_c(out, *p);
        }
    }
    g_string_append_c(out, '\'');
    return g_string_free(out, false);
}
#endif

bool updater_execute_restart(const char *stage_dir, bool strip_open, bool is_tui, char **err_out) {
    g_mutex_lock(&g_upd_lock);
    g_autofree char *self_exe = g_saved_self_exe ? g_strdup(g_saved_self_exe) : NULL;
    g_mutex_unlock(&g_upd_lock);
    if (!self_exe || !*self_exe) {
        g_free(self_exe);
        self_exe = updater_self_exe_path();
    }
    if (!self_exe || !*self_exe) {
        if (err_out) {
            *err_out = g_strdup("Cannot resolve executable path for restart");
        }
        return false;
    }
    g_autoptr(GPtrArray) rargs = build_restart_args(self_exe, strip_open);

#ifdef _WIN32
    g_autofree char *exe_dir = g_path_get_dirname(self_exe);
    g_autofree char *extract_dir = g_build_filename(stage_dir ? stage_dir : "", "stage", NULL);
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

    g_autofree char *script_path = g_build_filename(stage_dir, "apply-update.ps1", NULL);
    g_autofree char *q_src_bin = ps_escape_single(src_bin);
    g_autofree char *q_dst_bin = ps_escape_single(exe_dir);
    g_autofree char *q_exe = ps_escape_single(self_exe);
    g_autofree char *q_stage = ps_escape_single(stage_dir);
    g_autofree char *q_cwd = ps_escape_single(g_saved_cwd ? g_saved_cwd : ".");

    GString *arg_arr = g_string_new("@(");
    for (guint i = 1; i < rargs->len; i++) {
        g_autofree char *qa = ps_escape_single(rargs->pdata[i]);
        if (i > 1) {
            g_string_append(arg_arr, ", ");
        }
        g_string_append(arg_arr, qa);
    }
    g_string_append_c(arg_arr, ')');

    GString *ps = g_string_new(NULL);
    g_string_append_printf(
        ps,
        "$ErrorActionPreference = 'SilentlyContinue'\n"
        "$logPath = Join-Path $env:TEMP 'colosseum-update.log'\n"
        "$parentPid = %lu\n"
        "for ($i = 0; $i -lt 120; $i++) {\n"
        "  if (-not (Get-Process -Id $parentPid -ErrorAction SilentlyContinue)) { break }\n"
        "  Start-Sleep -Milliseconds 125\n"
        "}\n"
        "Start-Sleep -Milliseconds 250\n"
        "$srcBin = %s\n"
        "$dstBin = %s\n"
        "$lastErr = ''\n"
        "$copyOk = $false\n"
        "for ($try = 0; $try -lt 30; $try++) {\n"
        "  $failed = $false\n"
        "  Get-ChildItem -LiteralPath $srcBin -File | ForEach-Object {\n"
        "    try {\n"
        "      Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $dstBin $_.Name) -Force -ErrorAction Stop\n"
        "    } catch {\n"
        "      $failed = $true\n"
        "      $lastErr = \"$($_.Name): $($_.Exception.Message)\"\n"
        "    }\n"
        "  }\n"
        "  if (-not $failed) { $copyOk = $true; break }\n"
        "  Start-Sleep -Milliseconds 250\n"
        "}\n"
        "if (-not $copyOk) {\n"
        "  Set-Content -LiteralPath $logPath -Value \"Update copy failed: $lastErr\" -Encoding UTF8\n"
        "}\n",
        (unsigned long)GetCurrentProcessId(), q_src_bin, q_dst_bin);

    if (standard_bin_layout && dst_parent && src_parent) {
        g_autofree char *q_sp = ps_escape_single(src_parent);
        g_autofree char *q_dp = ps_escape_single(dst_parent);
        g_string_append_printf(
            ps,
            "foreach ($f in @('colo.cmd','colo-web.cmd','install.ps1','uninstall.ps1','README.md','LICENSE')) {\n"
            "  $p = Join-Path %s $f\n"
            "  if (Test-Path -LiteralPath $p) { Copy-Item -LiteralPath $p -Destination (Join-Path %s $f) -Force }\n"
            "}\n",
            q_sp, q_dp);
    }

    // Keep Windows Installed Apps DisplayVersion in sync after in-place auto-update.
    g_string_append_printf(
        ps,
        "$regKey = 'HKCU:\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Colosseum'\n"
        "if ($copyOk -and (Test-Path -LiteralPath $regKey)) {\n"
        "  $verOut = (& %s --version 2>$null | Select-Object -First 1)\n"
        "  if ($verOut -match '([0-9]+\\.[0-9]+\\.[0-9]+)') {\n"
        "    $nv = $matches[1]\n"
        "    Set-ItemProperty -LiteralPath $regKey -Name DisplayVersion -Value $nv -ErrorAction SilentlyContinue\n"
        "    Set-ItemProperty -LiteralPath $regKey -Name DisplayName -Value \"Colosseum $nv\" -ErrorAction SilentlyContinue\n"
        "  }\n"
        "}\n",
        q_exe);

    // Determine whether this process is running inside a visible console (e.g., Desktop/Start Menu
    // shortcut, colo-web.cmd, conhost, Windows Terminal, or ConPTY). When it is, inherit the EXACT
    // same console window for the update handoff script and restarted server instead of detaching
    // with CREATE_NO_WINDOW (which closes the console window and leaves the server hidden).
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

    if (inherit_console) {
        g_string_append_printf(
            ps,
            "Write-Host ''\n"
            "Write-Host 'Applying Colosseum update and restarting...' -ForegroundColor DarkYellow\n"
            "Set-Location -LiteralPath %s\n"
            "$argsList = %s\n"
            "& %s @argsList\n"
            "Remove-Item -LiteralPath %s -Recurse -Force -ErrorAction SilentlyContinue\n",
            q_cwd, arg_arr->str, q_exe, q_stage);
    } else {
        g_string_append_printf(
            ps,
            "$argsList = %s\n"
            "try {\n"
            "  if ($argsList.Count -gt 0) {\n"
            "    Start-Process -FilePath %s -ArgumentList $argsList -WorkingDirectory %s -WindowStyle Hidden -ErrorAction Stop\n"
            "  } else {\n"
            "    Start-Process -FilePath %s -WorkingDirectory %s -WindowStyle Hidden -ErrorAction Stop\n"
            "  }\n"
            "} catch {\n"
            "  Add-Content -LiteralPath $logPath -Value \"Restart failed: $($_.Exception.Message)\" -Encoding UTF8\n"
            "}\n"
            "Start-Sleep -Milliseconds 500\n"
            "Remove-Item -LiteralPath %s -Recurse -Force -ErrorAction SilentlyContinue\n",
            arg_arr->str, q_exe, q_cwd, q_exe, q_cwd, q_stage);
    }
    g_string_free(arg_arr, true);

    bool wrote = g_file_set_contents(script_path, ps->str, (gssize)ps->len, NULL);
    g_string_free(ps, true);
    if (!wrote) {
        if (err_out) {
            *err_out = g_strdup("Failed to write Windows update handoff script");
        }
        return false;
    }

    const char *sysroot = g_getenv("SystemRoot");
    g_autofree char *ps_full =
        sysroot ? g_build_filename(sysroot, "System32", "WindowsPowerShell", "v1.0",
                                   "powershell.exe", NULL)
                : NULL;
    const char *ps_exe = (ps_full && g_file_test(ps_full, G_FILE_TEST_IS_REGULAR))
                             ? ps_full
                             : "powershell.exe";
    g_autofree char *cmdline = g_strdup_printf(
        "\"%s\" -NoProfile -ExecutionPolicy Bypass%s -File \"%s\"", ps_exe,
        inherit_console ? "" : " -WindowStyle Hidden", script_path);
    g_autofree gunichar2 *wcmd = g_utf8_to_utf16(cmdline, -1, NULL, NULL, NULL);
    STARTUPINFOW si = {.cb = sizeof si};
    if (!inherit_console) {
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
    }
    PROCESS_INFORMATION pi = {0};
    // Note: CREATE_NO_WINDOW and DETACHED_PROCESS are mutually exclusive in Win32 CreateProcessW!
    // When inherit_console is true, keep flags=0 so the helper & restarted server stay attached
    // to the existing visible console window (and Ctrl+C keeps working cleanly).
    DWORD flags = inherit_console ? 0 : (CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP);
    BOOL ok = CreateProcessW(NULL, (LPWSTR)wcmd, NULL, NULL, inherit_console ? TRUE : FALSE, flags,
                             NULL, NULL, &si, &pi);
    if (!ok) {
        DWORD le = GetLastError();
        if (err_out) {
            *err_out = g_strdup_printf("Failed to launch update helper process (Win32 error %lu)",
                                       (unsigned long)le);
        }
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
#else
    if (stage_dir && *stage_dir) {
        char *rm_argv[] = {(char *)"rm", (char *)"-rf", (char *)stage_dir, NULL};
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
