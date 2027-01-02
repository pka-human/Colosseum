#include "llm.h"
#include "profile.h"
#include <curl/curl.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

static size_t pack_dl_cb(char *ptr, size_t size, size_t nmemb, void *ud) {
    GString *buf = ud;
    size_t n = size * nmemb;
    if (buf->len + n > 2 * 1024 * 1024) {
        return 0;
    }
    g_string_append_len(buf, ptr, (gssize)n);
    return n;
}

static bool copy_dir_recursive_depth(const char *src_dir, const char *dst_dir, int depth, char *err,
                                     size_t err_size) {
    if (depth > 32) {
        if (err && err_size) {
            snprintf(err, err_size, "addon directory nesting exceeds max depth (32)");
        }
        return false;
    }
    if (g_mkdir_with_parents(dst_dir, 0700) < 0) {
        if (err && err_size) {
            snprintf(err, err_size, "failed to create %s: %s", dst_dir, g_strerror(errno));
        }
        return false;
    }
    g_autoptr(GError) gerr = NULL;
    GDir *d = g_dir_open(src_dir, 0, &gerr);
    if (!d) {
        if (err && err_size) {
            snprintf(err, err_size, "%s", gerr ? gerr->message : "cannot open addon directory");
        }
        return false;
    }
    const char *fn;
    bool ok = true;
    while (ok && (fn = g_dir_read_name(d)) != NULL) {
        if (g_str_equal(fn, ".git")) {
            continue;
        }
        g_autofree char *sp = g_build_filename(src_dir, fn, NULL);
        if (g_file_test(sp, G_FILE_TEST_IS_SYMLINK)) {
            continue;
        }
        g_autofree char *dp = g_build_filename(dst_dir, fn, NULL);
        if (g_file_test(sp, G_FILE_TEST_IS_DIR)) {
            ok = copy_dir_recursive_depth(sp, dp, depth + 1, err, err_size);
        } else if (g_file_test(sp, G_FILE_TEST_IS_REGULAR)) {
            g_autofree char *data = NULL;
            gsize len = 0;
            g_autoptr(GError) ferr = NULL;
            if (!g_file_get_contents(sp, &data, &len, &ferr) ||
                !g_file_set_contents_full(dp, data, (gssize)len, G_FILE_SET_CONTENTS_CONSISTENT,
                                          0600, &ferr)) {
                if (err && err_size) {
                    snprintf(err, err_size, "%s", ferr ? ferr->message : "copy failed");
                }
                ok = false;
            }
        }
    }
    g_dir_close(d);
    return ok;
}

static bool copy_dir_recursive(const char *src_dir, const char *dst_dir, char *err,
                               size_t err_size) {
    g_autofree char *csrc = g_canonicalize_filename(src_dir, NULL);
    g_autofree char *cdst = g_canonicalize_filename(dst_dir, NULL);
    if (csrc && cdst) {
        size_t slen = strlen(csrc);
        bool same_or_inside =
#ifdef _WIN32
            g_ascii_strncasecmp(cdst, csrc, slen) == 0 &&
#else
            strncmp(cdst, csrc, slen) == 0 &&
#endif
            (cdst[slen] == '\0' || cdst[slen] == '/' || cdst[slen] == '\\');
        if (same_or_inside) {
            if (err && err_size) {
                snprintf(err, err_size, "destination directory cannot be inside source directory");
            }
            return false;
        }
    }
    return copy_dir_recursive_depth(src_dir, dst_dir, 0, err, err_size);
}

static bool install_addon_internal(ProtocolProfile *p, const char *source_path_or_url,
                                   const char *workspace_root_or_null, bool force_agent,
                                   char **installed_name_out, char *err, size_t err_size) {
    if (!source_path_or_url || !*source_path_or_url) {
        if (err && err_size) {
            snprintf(err, err_size, "missing addon source path or URL");
        }
        return false;
    }
    g_autofree char *src = g_strdup(source_path_or_url);
    g_strstrip(src);
    if (src[0] == '~' && (src[1] == '/' || src[1] == '\\')) {
        const char *home = g_get_home_dir();
        if (home && *home) {
            char *exp = g_strconcat(home, src + 1, NULL);
            g_free(src);
            src = exp;
        }
    }

    // Remote URL download (.lua or .ini)
    if (g_str_has_prefix(src, "http://") || g_str_has_prefix(src, "https://")) {
        CURL *curl = curl_easy_init();
        if (!curl) {
            if (err && err_size) {
                snprintf(err, err_size, "curl init failed");
            }
            return false;
        }
        llm_configure_curl_ssl(curl);
        g_autoptr(GString) buf = g_string_new(NULL);
        curl_easy_setopt(curl, CURLOPT_URL, src);
        curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
        curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
        curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, pack_dl_cb);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, buf);
        CURLcode rc = curl_easy_perform(curl);
        long status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        curl_easy_cleanup(curl);
        if (rc != CURLE_OK || status < 200 || status >= 300) {
            if (err && err_size) {
                snprintf(err, err_size, "failed to download addon (HTTP %ld, %s)", status,
                         curl_easy_strerror(rc));
            }
            return false;
        }
        const char *slash = strrchr(src, '/');
        const char *fname = (slash && slash[1]) ? slash + 1 : "addon.lua";
        return force_agent
                   ? profile_install_agent_content(p, fname, buf->str, workspace_root_or_null,
                                                   installed_name_out, err, err_size)
                   : profile_install_pack_content(p, fname, buf->str, workspace_root_or_null,
                                                  installed_name_out, err, err_size);
    }

    // Local folder addon (must contain pack.lua/pack.ini/agent.lua/agent.ini)
    if (g_file_test(src, G_FILE_TEST_IS_DIR)) {
        ProtocolProfile *probe = profile_new_default();
        guint before_n = probe->packs->len;
        bool valid = profile_load_pack_file(probe, src, err, err_size);
        g_autofree char *pack_name = NULL;
        bool actually_agent = force_agent;
        if (valid && probe->packs->len > before_n) {
            PackInfo *added = probe->packs->pdata[probe->packs->len - 1];
            pack_name = g_strdup(added->name);
            actually_agent = force_agent || added->is_agent;
        }
        profile_free(probe);
        if (!valid || !pack_name) {
            return false;
        }
        g_autofree char *dest_base =
            actually_agent
                ? ((workspace_root_or_null && *workspace_root_or_null)
                       ? profile_workspace_agents_dir(workspace_root_or_null)
                       : profile_agents_dir())
                : ((workspace_root_or_null && *workspace_root_or_null)
                       ? profile_workspace_packs_dir(workspace_root_or_null)
                       : profile_packs_dir());
        g_autofree char *dest_dir = g_build_filename(dest_base, pack_name, NULL);
        if (!copy_dir_recursive(src, dest_dir, err, err_size)) {
            return false;
        }
        if (p && !profile_load_pack_file(p, dest_dir, err, err_size)) {
            return false;
        }
        if (installed_name_out) {
            *installed_name_out = g_steal_pointer(&pack_name);
        }
        return true;
    }

    // Local single file (.lua or .ini)
    if (!g_file_test(src, G_FILE_TEST_IS_REGULAR)) {
        if (err && err_size) {
            snprintf(err, err_size, "addon path not found: %s", src);
        }
        return false;
    }
    g_autofree char *content = NULL;
    g_autoptr(GError) gerr = NULL;
    if (!g_file_get_contents(src, &content, NULL, &gerr)) {
        if (err && err_size) {
            snprintf(err, err_size, "%s", gerr ? gerr->message : "failed to read addon file");
        }
        return false;
    }
    return force_agent
               ? profile_install_agent_content(p, src, content, workspace_root_or_null,
                                               installed_name_out, err, err_size)
               : profile_install_pack_content(p, src, content, workspace_root_or_null,
                                              installed_name_out, err, err_size);
}

bool profile_install_pack_addon(ProtocolProfile *p, const char *source_path_or_url,
                                const char *workspace_root_or_null, char **installed_name_out,
                                char *err, size_t err_size) {
    return install_addon_internal(p, source_path_or_url, workspace_root_or_null, false,
                                  installed_name_out, err, err_size);
}

bool profile_install_agent_addon(ProtocolProfile *p, const char *source_path_or_url,
                                 const char *workspace_root_or_null, char **installed_name_out,
                                 char *err, size_t err_size) {
    return install_addon_internal(p, source_path_or_url, workspace_root_or_null, true,
                                  installed_name_out, err, err_size);
}
